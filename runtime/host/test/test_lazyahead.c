// lazyahead.c check: a small APK (a scene file, a stored .assets with two sheets, a deflated one) and a list: the ranges
// are found at their places, a seek to the scene file's first byte reads them ahead once (not again within 30 s), any
// other seek does nothing; the sheets are kept (one Unity has read no longer is; one dropped from the file cache is read again); entries that are not in the APK or run past their file are left out, and the seek itself
// always returns what lseek64 returns. Plain C: cc test/test_lazyahead.c -o /tmp/t -lpthread && /tmp/t
#define _GNU_SOURCE
#include <sys/types.h>
#include <unistd.h>
static __thread int t_count_reads; static volatile long long g_read;
static ssize_t my_pread(int fd, void *b, size_t n, off_t o);
#define pread my_pread
#include "../lazyahead.c"
#undef pread
#include <assert.h>
static ssize_t my_pread(int fd, void *b, size_t n, off_t o)
{ ssize_t k = pread(fd, b, n, o); if (g_on && k > 0) __atomic_add_fetch(&g_read, k, __ATOMIC_SEQ_CST); (void)t_count_reads; return k; }

static void put16(FILE *f, unsigned v) { fputc(v & 255, f); fputc(v >> 8 & 255, f); }
static void put32(FILE *f, unsigned long v) { put16(f, v & 0xffff); put16(f, v >> 16 & 0xffff); }
static long entry(FILE *f, FILE *cd, const char *name, unsigned size, unsigned method, unsigned *n)
{
    long off = ftell(f); unsigned nl = (unsigned)strlen(name);
    put32(f, 0x04034b50); put16(f, 20); put16(f, 0); put16(f, method); put32(f, 0); put32(f, 0); put32(f, size); put32(f, size); put16(f, nl); put16(f, 3);
    fwrite(name, 1, nl, f); fwrite("xyz", 1, 3, f);
    long data = ftell(f);
    for (unsigned i = 0; i < size; i++) fputc((int)(i & 255), f);
    put32(cd, 0x02014b50); put16(cd, 20); put16(cd, 20); put16(cd, 0); put16(cd, method); put32(cd, 0); put32(cd, 0); put32(cd, size); put32(cd, size);
    put16(cd, nl); put16(cd, 0); put16(cd, 0); put16(cd, 0); put16(cd, 0); put32(cd, 0); put32(cd, (unsigned long)off);
    fwrite(name, 1, nl, cd); (*n)++;
    return data;
}

static void *so_table(const char *n) { for (const so_shim *t = lazyahead_table(); t->name; t++) if (!strcmp(t->name, n)) return t->fn; return NULL; }

int main(void)
{
    char apk[] = "/tmp/la_apk_XXXXXX", lst[] = "/tmp/la_lst_XXXXXX";
    FILE *f = fdopen(mkstemp(apk), "wb"), *cd = tmpfile(), *l = fdopen(mkstemp(lst), "w");
    unsigned n = 0;
    fwrite("pad", 1, 3, f);
    entry(f, cd, "assets/bin/Data/first.assets", 20000, 0, &n);
    long s7 = entry(f, cd, "assets/bin/Data/sharedassets7.assets", 5000, 0, &n);
    long res = entry(f, cd, "assets/bin/Data/resources.assets", 900000, 0, &n);
    entry(f, cd, "assets/bin/Data/packed.assets", 5000, 8, &n);
    entry(f, cd, "assets/bin/Data/Managed/sharedassets8.assets", 5000, 0, &n);
    long s9 = entry(f, cd, "assets/bin/Data/sharedassets9.assets", 5000, 0, &n);
    long cdoff = ftell(f), cds = ftell(cd); rewind(cd);
    for (int c; (c = fgetc(cd)) != EOF; ) fputc(c, f);
    put32(f, 0x06054b50); put16(f, 0); put16(f, 0); put16(f, n); put16(f, n); put32(f, cds); put32(f, cdoff); put16(f, 0); fclose(f);
    fprintf(l, "sharedassets7.assets\tresources.assets:500000:300000\tresources.assets:100:70000\tresources.assets:899999:2\tpacked.assets:0:10\tgone.assets:0:10\tjunk\n"
               "sharedassets8.assets\tresources.assets:1:1\nsharedassets9.assets\tgone.assets:0:9\n");
    fclose(l);
    setenv("UA_LAZY_AHEAD", "0", 1); assert(!lazyahead_table()[0].name); lazyahead_start(apk); assert(!g_on);
    setenv("UA_LAZY_AHEAD", "/nonexistent", 1); lazyahead_start(apk); assert(!g_on);
    setenv("UA_LAZY_AHEAD", lst, 1); lazyahead_start(apk); assert(g_on);
    assert(g_nsc == 1 && g_sc[0].n == 2 && g_sc[0].start == s7 && g_sc[0].total == 370000);
    assert(g_sc[0].r[0].off == res + 100 && g_sc[0].r[0].size == 70000 && g_sc[0].r[1].off == res + 500000);
    int fd = open(apk, O_RDONLY);
    off64_t (*seek)(int, off64_t, int) = (off64_t (*)(int, off64_t, int))lazyahead_table()[0].fn;
    assert(seek(fd, s7 + 1, SEEK_SET) == s7 + 1 && seek(fd, s9, SEEK_SET) == s9 && seek(fd, 0, SEEK_SET) == 0 && seek(-1, s7, SEEK_SET) == -1);
    usleep(200000); assert(g_read == 0);
    // (Unity 2017.4 reads through stdio)
    int (*fsk)(FILE *, long, int) = (int (*)(FILE *, long, int))so_table("fseek");
    FILE *af = fopen(apk, "rb"); char b4[4];
    assert(fsk(af, s7 / 8192 * 8192, SEEK_SET) == 0 && fsk(af, 10, SEEK_CUR) == 0); usleep(100000); assert(g_read == 0);
    assert(fsk(af, s7, SEEK_SET) == 0 && ftell(af) == s7 && fread(b4, 1, 4, af) == 4 && !memcmp(b4, "\0\1\2\3", 4) && fsk(af, -1, SEEK_SET) != 0);
    for (int i = 0; i < 100 && g_read < 370000; i++) usleep(20000);
    assert(g_read == 370000);
    seek(fd, s7, SEEK_SET); usleep(200000); assert(g_read == 370000);
    // kept: a sheet Unity reads (its block starts before it) is left out from then on; pages that went are read again
    assert(g_map && g_nact == 1 && !g_sc[0].r[0].done && !g_sc[0].r[1].done);
    assert(fsk(af, res + 100 - 90, SEEK_SET) == 0 && g_sc[0].r[0].done && !g_sc[0].r[1].done);
    assert(fsk(af, res + 200000, SEEK_SET) == 0 && !g_sc[0].r[1].done);
    if (getuid() == 0) { FILE *dc; sync(); madvise((void *)g_map, (size_t)lseek(fd, 0, SEEK_END), MADV_DONTNEED); posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED); dc = fopen("/proc/sys/vm/drop_caches", "w"); if (dc) { fputs("1", dc); fclose(dc); } }
    usleep(7000000);
    printf("read again after the cache was dropped: %lld bytes\n", g_read - 370000);
    if (getuid() == 0) assert(g_read - 370000 >= 300000);
    assert(g_read - 370000 <= 2 * 300000 && g_sc[0].again == g_read - 370000 && g_nact == 1);
    assert(fsk(af, res + 500000 + 299999, SEEK_SET) == 0 && g_sc[0].r[1].done);
    usleep(3500000); assert(g_nact == 0);       // all read: nothing left to keep
    { unsigned char v[1]; long pg = (res + 500000 + 100000) & ~4095L; assert(!mincore((void *)(g_map + pg), 4096, v)); printf("given back: %s\n", v[0] & 1 ? "no" : "yes"); if (getuid() == 0) assert(!(v[0] & 1)); }
    unlink(apk); unlink(lst);
    printf("lazyahead: ok\n");
    return 0;
}
