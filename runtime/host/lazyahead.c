// lazyahead.c: what pmu's lazy step took out of a scene's preload list, read ahead (UA_LAZY_AHEAD=<lazysheets.txt>).
//
// The lazy step (setup-rs, convert's lazy.rs) leaves large textures out of the scenes' preload lists, so Unity loads
// one when something first uses it: on the game's main thread, from the APK. The upload is a few ms; the read is
// not: 1 - 2.6 MB at the 23 MB/s of the BattleXP G350's card is a 50 - 150 ms stop in the middle of a fight. With
// `ahead` the step also writes which of them each scene used (<scene file>\t<file>:<offset>:<size>...). When Unity
// starts to read such a scene file (its fseek or lseek to the start of the APK's entry), a thread reads those ranges of the APK
// once: they are then in the kernel's file cache, and the main thread's read finds them there. Clean file
// pages: the kernel takes them back when anything needs the memory. Nothing Unity reads or does changes.
//   Pages read once are the first the kernel gives back, and a boss uses some sheets a minute after its room loaded: in the
// Blasphemous fight that was traced, 20 of the 43 sheets read ahead had to come from the card again. So the thread
// keeps them (UA_LAZY_KEEP=0: not): every 3 s it touches a byte of each page (through a mapping of the APK: the pages count as used)
// and reads again what went, until Unity has read the sheet, 10 minutes passed or newer scenes fill the 64 MB kept;
// with less than 64 MB available it leaves them to the kernel.
//   A scene whose ranges do not fit in the memory available (with 48 MB left over) is not read ahead; one read less
//   than 30 s ago is not read again. "[lazyahead] ..." lines, one a scene.
#define _GNU_SOURCE
#include "lazyahead.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

typedef struct { long long off, size; int done; } la_range;     // done: Unity has read it
typedef struct { long long start; char name[64]; la_range *r; int n; long long total; double last; int told; long long again; } la_scene;
typedef struct { char *name; long long off, size; } la_ent;

static la_scene *g_sc;                          // by start
static int g_nsc;
static int g_fd = -1;
static volatile int g_on;
static int g_trace;                             // UA_LAZY_AHEAD_TRACE=1: the fseeks near a listed file
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
enum { MAXACT = 8 };
static int g_act[MAXACT], g_nact;               // the scenes whose sheets are read and kept, the newest first (g_mu)
static int g_gen;                               // counts the scenes asked for
static const unsigned char *g_map;              // the APK, mapped (UA_LAZY_KEEP), or NULL
#define KEEP_MAX (64LL << 20)

static unsigned rd16(const unsigned char *p) { return p[0] | p[1] << 8; }
static unsigned long rd32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (unsigned long)p[3] << 24; }
static unsigned long long rd64(const unsigned char *p) { return rd32(p) | (unsigned long long)rd32(p + 4) << 32; }
static double la_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static int by_name(const void *a, const void *b) { return strcmp(((const la_ent *)a)->name, ((const la_ent *)b)->name); }
static int by_start(const void *a, const void *b)
{ long long x = ((const la_scene *)a)->start, y = ((const la_scene *)b)->start; return x < y ? -1 : x > y; }

// the APK's stored entries under assets/bin/Data/ (the last path component; off: the local header until entry_data)
static la_ent *index_apk(int fd, int *count)
{
    struct stat st;
    unsigned char *cd = NULL, *t = NULL;
    la_ent *v = NULL;
    int nv = 0, cap = 0;
    *count = 0;
    if (fstat(fd, &st) || st.st_size < 22) return NULL;
    long long tail = st.st_size < 65557 ? st.st_size : 65557, eocd = -1;
    t = malloc(tail);
    if (!t || pread(fd, t, tail, st.st_size - tail) != tail) goto out;
    for (long long i = tail - 22; i >= 0; i--) if (rd32(t + i) == 0x06054b50) { eocd = i; break; }
    if (eocd < 0) goto out;
    unsigned long long n = rd16(t + eocd + 10), cdsize = rd32(t + eocd + 12), cdoff = rd32(t + eocd + 16);
    if (eocd >= 20 && rd32(t + eocd - 20) == 0x07064b50) {
        unsigned char z[56];
        if (pread(fd, z, 56, (off_t)rd64(t + eocd - 20 + 8)) == 56 && rd32(z) == 0x06064b50) {
            n = rd64(z + 32); cdsize = rd64(z + 40); cdoff = rd64(z + 48);
        }
    }
    if (!cdsize || cdsize > 256u << 20 || cdoff + cdsize > (unsigned long long)st.st_size) goto out;
    cd = malloc(cdsize);
    if (!cd || pread(fd, cd, cdsize, (off_t)cdoff) != (ssize_t)cdsize) goto out;
    static const char D[] = "assets/bin/Data/";
    for (unsigned long long k = 0, p = 0; k < n && p + 46 <= cdsize && rd32(cd + p) == 0x02014b50; k++) {
        unsigned nl = rd16(cd + p + 28), xl = rd16(cd + p + 30), cl = rd16(cd + p + 32);
        if (p + 46 + nl + xl > cdsize) break;
        const char *nm = (const char *)cd + p + 46;
        long long size = rd32(cd + p + 24), csize = rd32(cd + p + 20), local = rd32(cd + p + 42);
        for (unsigned x = 0; x + 4 <= xl; ) {
            const unsigned char *e = cd + p + 46 + nl + x;
            unsigned id = rd16(e), len = rd16(e + 2), q = 4;
            if (x + 4 + len > xl) break;
            if (id == 1) {
                if (size == 0xffffffffLL && q + 8 <= len + 4u) { size = (long long)rd64(e + q); q += 8; }
                if (csize == 0xffffffffLL && q + 8 <= len + 4u) { q += 8; }
                if (local == 0xffffffffLL && q + 8 <= len + 4u) { local = (long long)rd64(e + q); q += 8; }
            }
            x += 4 + len;
        }
        if (rd16(cd + p + 10) == 0 && nl > sizeof D - 1 && !memcmp(nm, D, sizeof D - 1)
            && !memchr(nm + sizeof D - 1, '/', nl - (sizeof D - 1))) {
            if (nv == cap) {
                la_ent *w = realloc(v, (cap = cap ? cap * 2 : 1024) * sizeof *v);
                if (!w) break;
                v = w;
            }
            v[nv].name = strndup(nm + sizeof D - 1, nl - (sizeof D - 1));
            if (!v[nv].name) break;
            v[nv].off = local; v[nv].size = size; nv++;
        }
        p += 46 + nl + xl + cl;
    }
    qsort(v, nv, sizeof *v, by_name);
out:
    free(t);
    free(cd);
    *count = nv;
    return v;
}

static la_ent *find(la_ent *v, int n, const char *name) { la_ent k = { (char *)name, 0, 0 }; return v ? bsearch(&k, v, n, sizeof *v, by_name) : NULL; }

// where an entry's data starts in the APK (its local header read once), or -1
static long long entry_data(int fd, const la_ent *e)
{
    unsigned char h[30];
    if (pread(fd, h, 30, (off_t)e->off) != 30 || rd32(h) != 0x04034b50) return -1;
    return e->off + 30 + rd16(h + 26) + rd16(h + 28);
}

static int by_off(const void *a, const void *b) { long long x = ((const la_range *)a)->off, y = ((const la_range *)b)->off; return x < y ? -1 : x > y; }

static int load(const char *list, int fd)
{
    FILE *f = fopen(list, "r");
    if (!f) { fprintf(stderr, "[lazyahead] no %s: off\n", list); return 0; }
    int ne = 0, lost = 0;
    la_ent *ents = index_apk(fd, &ne);
    char *line = NULL; size_t cap = 0;
    la_ent *last = NULL; long long last_data = -1;
    while (getline(&line, &cap, f) > 0) {
        char *save = NULL, *p = strtok_r(line, "\t\r\n", &save);
        la_ent *se = p ? find(ents, ne, p) : NULL;
        long long start = se ? entry_data(fd, se) : -1;
        if (start < 0) { if (p) lost++; continue; }
        la_scene s = { .start = start, .last = -1e9 };
        snprintf(s.name, sizeof s.name, "%s", p);
        while ((p = strtok_r(NULL, "\t\r\n", &save))) {
            char *b = strrchr(p, ':'), *a = NULL;
            if (b) { *b = 0; a = strrchr(p, ':'); }
            if (!a) continue;
            *a = 0;
            long long off = atoll(a + 1), size = atoll(b + 1);
            if (!last || strcmp(last->name, p)) { last = find(ents, ne, p); last_data = last ? entry_data(fd, last) : -1; }
            if (last_data < 0 || off < 0 || size <= 0 || off + size > last->size) { lost++; continue; }
            la_range *r = realloc(s.r, (s.n + 1) * sizeof *r);
            if (!r) break;
            s.r = r; r[s.n].off = last_data + off; r[s.n].size = size; r[s.n].done = 0; s.n++; s.total += size;
        }
        if (!s.n) continue;
        qsort(s.r, s.n, sizeof *s.r, by_off);
        la_scene *v = realloc(g_sc, (g_nsc + 1) * sizeof *v);
        if (!v) { free(s.r); break; }
        g_sc = v; g_sc[g_nsc++] = s;
    }
    free(line);
    fclose(f);
    for (int i = 0; i < ne; i++) free(ents[i].name);
    free(ents);
    if (g_nsc) qsort(g_sc, g_nsc, sizeof *g_sc, by_start);
    fprintf(stderr, "[lazyahead] %d scenes with sheets to read ahead%s\n", g_nsc, g_nsc ? "" : ": off");
    if (lost) fprintf(stderr, "[lazyahead] %d entries of the list are not in the APK as it is now\n", lost);
    return g_nsc;
}

static long long available(void)
{
    char l[128]; long long kb = -1;
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return -1;
    while (fgets(l, sizeof l, f)) if (sscanf(l, "MemAvailable: %lld kB", &kb) == 1) break;
    fclose(f);
    return kb < 0 ? -1 : kb << 10;
}

// One pass over the scene's sheets that Unity has not read yet: what is not in the file cache is read, the rest touched.
// 0 when another scene was asked for meanwhile (its sheets first; this one goes on after it)
static int pass(la_scene *s, char *buf, size_t cap, int gen)
{
    double t = la_now();
    long long done = 0;
    unsigned sum = 0;
    for (int i = 0; i < s->n; i++) {
        long long o = s->r[i].off, end = o + s->r[i].size;
        while (o < end && !__atomic_load_n(&s->r[i].done, __ATOMIC_RELAXED)) {
            long long k = end - o < (long long)cap ? end - o : (long long)cap, from = o & ~4095LL;
            int in = 0;
            if (g_map && s->told) {
                unsigned char v[(256 << 10) / 4096 + 1];
                size_t np = (size_t)((o + k - from + 4095) / 4096);
                in = !mincore((void *)(g_map + from), (size_t)(o + k - from), v);
                for (size_t x = 0; in && x < np; x++) in = v[x] & 1;
            }
            if (!in) {
                if ((k = pread(g_fd, buf, (size_t)k, (off_t)o)) <= 0) break;
                done += k;
            }
            if (g_map) for (long long q = from; q < o + k; q += 4096) sum += *(volatile const unsigned char *)(g_map + q);
            o += k;
            if (__atomic_load_n(&g_gen, __ATOMIC_RELAXED) != gen) return 0;
        }
    }
    (void)sum;
    if (!s->told) fprintf(stderr, "[lazyahead] %s: %.1f MB of %.1f in %.1f s\n", s->name, done / 1e6, s->total / 1e6, la_now() - t);
    else s->again += done;
    s->told = 1;
    return 1;
}

static int has(const la_scene *s, const la_range *r)
{
    for (int i = 0; i < s->n; i++) if (s->r[i].off == r->off) return 1;
    return 0;
}

// A scene that is no longer kept: its sheets that no kept scene (act) has are given back at once. Their pages were
// touched all along, so the kernel would rather give up the game's code, just when the next room loads
static void drop(la_scene *s, const int *act, int n)
{
    int read = 0;
    for (int i = 0; g_map && i < s->n; i++) {
        int in = 0;
        for (int k = 0; k < n && !in; k++) in = has(&g_sc[act[k]], &s->r[i]);
        long long a = (s->r[i].off + 4095) & ~4095LL, b = (s->r[i].off + s->r[i].size) & ~4095LL;
        if (in || b <= a) continue;
        madvise((void *)(g_map + a), (size_t)(b - a), MADV_DONTNEED);
        posix_fadvise(g_fd, (off_t)a, (off_t)(b - a), POSIX_FADV_DONTNEED);
    }
    for (int i = 0; i < s->n; i++) read += s->r[i].done;
    if (g_map) fprintf(stderr, "[lazyahead] %s: no longer kept (%d of %d sheets used, %.1f MB read again)\n", s->name, read, s->n, s->again / 1e6);
}

static void *la_main(void *arg)
{
    (void)arg;
    pthread_setname_np(pthread_self(), "ua_lazyahead");
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
    static char buf[256 << 10];
    int seen = 0;
    for (;;) {
        int act[MAXACT], n = 0, gen;
        pthread_mutex_lock(&g_mu);
        if (seen == g_gen) {
            if (g_map && g_nact) {
                struct timespec w;
                clock_gettime(CLOCK_REALTIME, &w); w.tv_sec += 3;
                pthread_cond_timedwait(&g_cv, &g_mu, &w);
            } else while (seen == g_gen) pthread_cond_wait(&g_cv, &g_mu);
        }
        gen = seen = g_gen;
        long long kept = 0, a = available();
        double t = la_now();
        for (int i = 0; i < g_nact; i++) {
            la_scene *s = &g_sc[g_act[i]];
            long long left = 0;
            for (int k = 0; k < s->n; k++) if (!s->r[k].done) left += s->r[k].size;
            int fits = s->told || a < 0 || a >= left + (48LL << 20);
            if (!fits) fprintf(stderr, "[lazyahead] %s: %lld MB not read ahead (%lld MB available)\n", s->name, left >> 20, a >> 20);
            else if (left && t - s->last < 600 && (!n || kept + left <= KEEP_MAX)) { act[n] = g_act[i]; n++; kept += left; continue; }
            else if (s->told) drop(s, act, n);
        }
        memcpy(g_act, act, sizeof act[0] * (size_t)n);
        __atomic_store_n(&g_nact, n, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&g_mu);
        for (int i = 0; i < n; i++) {
            la_scene *s = &g_sc[act[i]];
            if (s->told && a >= 0 && a < KEEP_MAX) continue;
            if (!pass(s, buf, sizeof buf, gen)) break;
        }
        if (!g_map) {
            pthread_mutex_lock(&g_mu);
            if (gen == g_gen) g_nact = 0;
            pthread_mutex_unlock(&g_mu);
        }
    }
    return NULL;
}

// Unity is about to read at `pos`: a sheet that is kept? It has its own copy then (its reads are of 8 KB blocks: the
// first starts up to one before the sheet)
static void used(long long pos)
{
    int n = __atomic_load_n(&g_nact, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n && i < MAXACT; i++) {
        la_scene *s = &g_sc[__atomic_load_n(&g_act[i], __ATOMIC_RELAXED)];
        int lo = 0, hi = s->n;
        while (lo < hi) { int m = (lo + hi) / 2; if (s->r[m].off + s->r[m].size <= pos) lo = m + 1; else hi = m; }
        if (lo < s->n && pos >= s->r[lo].off - 8192) __atomic_store_n(&s->r[lo].done, 1, __ATOMIC_RELAXED);
    }
}

// Unity put a file position at `pos`: the start of a listed scene file's data?
//   (Unity 2017.4: at the start it walks every entry's local header with lseek, which never lands on an entry's data;
//   the files are then read through stdio, fseek and fread)
static void at(long long pos, int how)
{
    int lo = 0, hi = g_nsc;
    while (lo < hi) { int m = (lo + hi) / 2; if (g_sc[m].start < pos) lo = m + 1; else hi = m; }
    if (g_trace && how) {
        if (lo < g_nsc && g_sc[lo].start - pos < 16384) fprintf(stderr, "[lazyahead] fseek: %lld before %s\n", g_sc[lo].start - pos, g_sc[lo].name);
        else if (lo && pos - g_sc[lo - 1].start < 16384) fprintf(stderr, "[lazyahead] fseek: %lld into %s\n", pos - g_sc[lo - 1].start, g_sc[lo - 1].name);
    }
    if (g_map && how) used(pos);
    if (lo == g_nsc || g_sc[lo].start != pos) return;
    double t = la_now();
    pthread_mutex_lock(&g_mu);
    if (t - g_sc[lo].last > 30) {
        int k = 0, act[MAXACT] = { lo };
        for (int i = 0; i < g_nact && k < MAXACT - 1; i++) if (g_act[i] != lo) act[++k] = g_act[i];
        memcpy(g_act, act, sizeof act);
        __atomic_store_n(&g_nact, k + 1, __ATOMIC_RELEASE);
        for (int i = 0; i < g_sc[lo].n; i++) g_sc[lo].r[i].done = 0;
        g_sc[lo].last = t; g_sc[lo].told = 0; g_sc[lo].again = 0;
        __atomic_add_fetch(&g_gen, 1, __ATOMIC_RELAXED);
        pthread_cond_signal(&g_cv);
    }
    pthread_mutex_unlock(&g_mu);
}

static off64_t la_lseek64(int fd, off64_t off, int whence)
{
    off64_t r = lseek64(fd, off, whence);
    if (g_on && r > 0) at(r, 0);
    return r;
}

static int la_fseek(FILE *f, long off, int whence)
{
    int r = fseek(f, off, whence);
    if (g_on && !r && whence == SEEK_SET && off > 0) at(off, 1);
    return r;
}

void lazyahead_start(const char *apk)
{
    const char *e = getenv("UA_LAZY_AHEAD");
    if (!e || !*e || !strcmp(e, "0") || !apk) return;
    g_trace = getenv("UA_LAZY_AHEAD_TRACE") != NULL;
    g_fd = open(apk, O_RDONLY | O_CLOEXEC);
    if (g_fd < 0) return;
    const char *keep = getenv("UA_LAZY_KEEP");
    struct stat st;
    if (!(keep && !strcmp(keep, "0")) && !fstat(g_fd, &st)) {
        void *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, g_fd, 0);
        if (m != MAP_FAILED) { madvise(m, (size_t)st.st_size, MADV_RANDOM); g_map = m; }
    }
    pthread_t t;
    if (!load(e, g_fd) || pthread_create(&t, NULL, la_main, NULL)) { close(g_fd); g_fd = -1; return; }
    pthread_detach(t);
    __atomic_store_n(&g_on, 1, __ATOMIC_RELEASE);
}

const so_shim *lazyahead_table(void)
{
    // (64-bit: off_t is off64_t, bionic's and glibc's the same)
    static const so_shim T[] = { { "lseek64", (void *)la_lseek64 }, { "lseek", (void *)la_lseek64 },
                                { "fseek", (void *)la_fseek }, { "fseeko", (void *)la_fseek }, { NULL, NULL } }, none[] = { { NULL, NULL } };
    const char *e = getenv("UA_LAZY_AHEAD");
    return e && *e && strcmp(e, "0") ? T : none;
}
