// um_format (MediaFormat), the frame pool and logging.
#define _GNU_SOURCE
#include "um_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void um_log(const char *fmt, ...)
{
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof b - 2) n = sizeof b - 2;
    b[n++] = '\n';
    if (um_tracing()) {             /* traced runs: each line with its time (CLOCK_MONOTONIC ms) */
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        fprintf(stderr, "[media] %lld.%03ld ", (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000, ts.tv_nsec / 1000 % 1000);
    } else
        fputs("[media] ", stderr);
    fwrite(b, 1, n, stderr);
}

int um_tracing(void)
{
    static int t = -1;
    if (t < 0) { const char *e = getenv("UM_TRACE"); t = e && *e && *e != '0'; }
    return t;
}

/* ---- format ----------------------------------------------------------------------------------- */
typedef struct {
    char *key;
    int type;
    union { int32_t i; int64_t j; float f; } v;
    void *p;            /* string (NUL-terminated) or buffer */
    size_t n;
} entry;

struct um_format {
    int n, cap;
    entry *e;
};

um_format *um_format_new(void) { return calloc(1, sizeof(um_format)); }

static void entry_clear(entry *e) { free(e->p); e->p = NULL; e->n = 0; }

void um_format_free(um_format *f)
{
    if (!f) return;
    for (int i = 0; i < f->n; i++) { free(f->e[i].key); entry_clear(&f->e[i]); }
    free(f->e);
    free(f);
}

static entry *find(const um_format *f, const char *key)
{
    if (!f || !key) return NULL;
    for (int i = 0; i < f->n; i++)
        if (!strcmp(f->e[i].key, key)) return &f->e[i];
    return NULL;
}

static entry *slot(um_format *f, const char *key)
{
    entry *e = find(f, key);
    if (e) { entry_clear(e); return e; }
    if (f->n == f->cap) {
        int nc = f->cap ? f->cap * 2 : 16;
        entry *ne = realloc(f->e, nc * sizeof *ne);
        if (!ne) return NULL;
        f->e = ne; f->cap = nc;
    }
    e = &f->e[f->n++];
    memset(e, 0, sizeof *e);
    e->key = strdup(key);
    return e;
}

um_format *um_format_copy(const um_format *f)
{
    um_format *c = um_format_new();
    if (!f || !c) return c;
    for (int i = 0; i < f->n; i++) {
        const entry *s = &f->e[i];
        switch (s->type) {
        case UM_INT32: um_format_set_int32(c, s->key, s->v.i); break;
        case UM_INT64: um_format_set_int64(c, s->key, s->v.j); break;
        case UM_FLOAT: um_format_set_float(c, s->key, s->v.f); break;
        case UM_STRING: um_format_set_string(c, s->key, s->p); break;
        case UM_BUFFER: um_format_set_buffer(c, s->key, s->p, s->n); break;
        }
    }
    return c;
}

void um_format_set_int32(um_format *f, const char *key, int32_t v) { entry *e = slot(f, key); if (e) { e->type = UM_INT32; e->v.i = v; } }
void um_format_set_int64(um_format *f, const char *key, int64_t v) { entry *e = slot(f, key); if (e) { e->type = UM_INT64; e->v.j = v; } }
void um_format_set_float(um_format *f, const char *key, float v) { entry *e = slot(f, key); if (e) { e->type = UM_FLOAT; e->v.f = v; } }
void um_format_set_string(um_format *f, const char *key, const char *v)
{
    entry *e = slot(f, key);
    if (!e) return;
    e->type = UM_STRING;
    e->p = strdup(v ? v : "");
    e->n = strlen(e->p);
}
void um_format_set_buffer(um_format *f, const char *key, const void *data, size_t size)
{
    entry *e = slot(f, key);
    if (!e) return;
    e->type = UM_BUFFER;
    e->p = malloc(size ? size : 1);
    if (e->p && size) memcpy(e->p, data, size);
    e->n = size;
}
void um_format_remove(um_format *f, const char *key)
{
    entry *e = find(f, key);
    if (!e) return;
    free(e->key);
    entry_clear(e);
    int i = e - f->e;
    memmove(&f->e[i], &f->e[i + 1], (f->n - i - 1) * sizeof *e);
    f->n--;
}
int um_format_type(const um_format *f, const char *key) { entry *e = find(f, key); return e ? e->type : UM_NONE; }
int um_format_get_int32(const um_format *f, const char *key, int32_t *out)
{
    entry *e = find(f, key);
    if (!e || e->type != UM_INT32) return 0;
    if (out) *out = e->v.i;
    return 1;
}
int um_format_get_int64(const um_format *f, const char *key, int64_t *out)
{
    entry *e = find(f, key);
    if (!e || e->type != UM_INT64) return 0;
    if (out) *out = e->v.j;
    return 1;
}
int um_format_get_float(const um_format *f, const char *key, float *out)
{
    entry *e = find(f, key);
    if (!e || e->type != UM_FLOAT) return 0;
    if (out) *out = e->v.f;
    return 1;
}
const char *um_format_get_string(const um_format *f, const char *key)
{
    entry *e = find(f, key);
    return e && e->type == UM_STRING ? e->p : NULL;
}
const void *um_format_get_buffer(const um_format *f, const char *key, size_t *size)
{
    entry *e = find(f, key);
    if (!e || e->type != UM_BUFFER) return NULL;
    if (size) *size = e->n;
    return e->p;
}
int um_format_count(const um_format *f) { return f ? f->n : 0; }
const char *um_format_key(const um_format *f, int i) { return f && i >= 0 && i < f->n ? f->e[i].key : NULL; }

char *um_format_to_string(const um_format *f)
{
    size_t cap = 256, len = 0;
    char *s = malloc(cap);
    if (!s) return NULL;
    len += snprintf(s, cap, "{");
    for (int i = 0; f && i < f->n; i++) {
        char v[128];
        const entry *e = &f->e[i];
        switch (e->type) {
        case UM_INT32: snprintf(v, sizeof v, "%d", e->v.i); break;
        case UM_INT64: snprintf(v, sizeof v, "%lld", (long long)e->v.j); break;
        case UM_FLOAT: snprintf(v, sizeof v, "%g", e->v.f); break;
        case UM_STRING: snprintf(v, sizeof v, "%s", (char *)e->p); break;
        default: snprintf(v, sizeof v, "java.nio.HeapByteBuffer[pos=0 lim=%zu cap=%zu]", e->n, e->n); break;
        }
        size_t need = len + strlen(e->key) + strlen(v) + 8;
        if (need > cap) {
            while (need > cap) cap *= 2;
            char *ns = realloc(s, cap);
            if (!ns) { free(s); return NULL; }
            s = ns;
        }
        len += snprintf(s + len, cap - len, "%s%s=%s", i ? ", " : "", e->key, v);
    }
    if (len + 2 > cap) { char *ns = realloc(s, len + 2); if (!ns) { free(s); return NULL; } s = ns; }
    s[len++] = '}'; s[len] = 0;
    return s;
}

/* ---- frames ------------------------------------------------------------------------------------ */
static pthread_mutex_t pool_mu = PTHREAD_MUTEX_INITIALIZER;
static um_frame *pool;
static int pool_n;
static int pool_users;      /* video codecs and surfaces alive */
static int pool_idle;       /* no decoder has asked for a picture since a stream ended: nothing is kept */
#define POOL_MAX 8

/* a video codec or surface made (+1) or freed (-1): when the last one goes, the pool's pictures
   go too (a 1080p clip's are 3.1 MB each, up to POOL_MAX of them: kept, they would sit unused
   through the game that follows a cinematic) */
void um_frame_pool_use(int d)
{
    um_frame *drop = NULL;
    pthread_mutex_lock(&pool_mu);
    pool_users += d;
    if (pool_users <= 0) { pool_users = 0; drop = pool; pool = NULL; pool_n = 0; }
    pthread_mutex_unlock(&pool_mu);
    while (drop) { um_frame *n = drop->next; free(drop->data); free(drop); drop = n; }
}

/* a video stream reached its end, or its codec was stopped: the pooled pictures go, and so do the
   ones given back from now on, until a decoder asks for a picture again. A game that keeps its
   video player after a cinematic (a 2017.4 game's intro: its player lives on through the first area) would
   otherwise hold up to POOL_MAX pictures of the clip's size, unused (1080p: 3.1 MB each) */
void um_frame_pool_idle(void)
{
    um_frame *drop;
    int n = 0; size_t bytes = 0;
    pthread_mutex_lock(&pool_mu);
    drop = pool; pool = NULL; pool_n = 0; pool_idle = 1;
    pthread_mutex_unlock(&pool_mu);
    while (drop) { um_frame *nx = drop->next; n++; bytes += drop->cap; free(drop->data); free(drop); drop = nx; }
    if (n) UM_TRACE("frames: %d pooled pictures freed at the end of a stream (%.1f MB)", n, bytes / 1048576.0);
}

int um_frame_pool_count(void)
{
    pthread_mutex_lock(&pool_mu);
    int n = pool_n;
    pthread_mutex_unlock(&pool_mu);
    return n;
}

um_frame *um_frame_get(int width, int height)
{
    int pw = (width + 1) & ~1, ph = (height + 1) & ~1;
    size_t need = (size_t)pw * (ph + ph / 2);
    um_frame *f = NULL;
    pthread_mutex_lock(&pool_mu);
    pool_idle = 0;
    for (um_frame **pp = &pool; *pp; pp = &(*pp)->next)
        if ((*pp)->cap >= need && (*pp)->cap <= need + need / 4) { f = *pp; *pp = f->next; pool_n--; break; }
    pthread_mutex_unlock(&pool_mu);
    if (!f) {
        f = calloc(1, sizeof *f);
        if (!f) return NULL;
        f->data = malloc(need);
        if (!f->data) { free(f); return NULL; }
        f->cap = need;
    }
    f->next = NULL;
    f->width = width; f->height = height; f->pw = pw; f->ph = ph;
    f->pts_us = 0;
    f->dmabuf_fd = -1; f->release = NULL; f->rel = NULL;
    return f;
}

um_frame *um_frame_dmabuf(int width, int height, int fd, uint32_t fourcc, const uint32_t offset[2],
                          const uint32_t pitch[2], int bt709, void (*release)(void *rel), void *rel)
{
    um_frame *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->width = width; f->height = height; f->pw = (width + 1) & ~1; f->ph = (height + 1) & ~1;
    f->dmabuf_fd = fd; f->fourcc = fourcc; f->bt709 = bt709;
    f->offset[0] = offset[0]; f->offset[1] = offset[1]; f->pitch[0] = pitch[0]; f->pitch[1] = pitch[1];
    f->release = release; f->rel = rel;
    return f;
}

static int zc_state = -1;       /* -1 not read, 0 off, 1 on */
int um_zerocopy(void)
{
    int z = __atomic_load_n(&zc_state, __ATOMIC_ACQUIRE);
    if (z < 0) {
        const char *e = getenv("UM_ZEROCOPY");
        z = e && *e == '1';
        int want = -1;
        __atomic_compare_exchange_n(&zc_state, &want, z, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        z = __atomic_load_n(&zc_state, __ATOMIC_ACQUIRE);
        if (z) um_log("video: zero-copy pictures (the hardware decoder's dma-buf imported into EGL; UM_ZEROCOPY=0: copies)");
    }
    return z;
}
void um_zerocopy_off(const char *why)
{
    if (__atomic_exchange_n(&zc_state, 0, __ATOMIC_ACQ_REL) != 0) um_log("video: zero-copy off (%s): pictures are copied", why);
}

void um_frame_put(um_frame *f)
{
    if (!f) return;
    if (f->dmabuf_fd >= 0 || f->release) {
        if (f->release) f->release(f->rel);
        free(f);
        return;
    }
    pthread_mutex_lock(&pool_mu);
    if (pool_idle) ;                                    /* freed below */
    else if (pool_n < POOL_MAX) { f->next = pool; pool = f; pool_n++; f = NULL; }
    else {
        /* drop the oldest-sized ones first: a size change leaves frames nobody asks for */
        um_frame **pp = &pool;
        while ((*pp)->next) pp = &(*pp)->next;
        um_frame *last = *pp; *pp = NULL;
        f->next = pool; pool = f; f = last;
    }
    pthread_mutex_unlock(&pool_mu);
    if (f) { free(f->data); free(f); }
}

void um_frame_fill(um_frame *f, const uint8_t *y, int ys, const uint8_t *u, int us, const uint8_t *v, int vs)
{
    int w = f->width, h = f->height, pw = f->pw, ph = f->ph, cw = pw / 2, ch = ph / 2;
    int sw = (w + 1) / 2, sh = (h + 1) / 2;         /* chroma size of the source */
    uint8_t *d = f->data;
    for (int r = 0; r < ph; r++) {
        const uint8_t *s = y + (size_t)(r < h ? r : h - 1) * ys;
        memcpy(d, s, w);
        if (pw > w) memset(d + w, d[w - 1], pw - w);
        d += pw;
    }
    for (int r = 0; r < ch; r++) {
        int sr = r < sh ? r : sh - 1;
        memcpy(d, u + (size_t)sr * us, sw);
        if (cw > sw) memset(d + sw, d[sw - 1], cw - sw);
        memcpy(d + cw, v + (size_t)sr * vs, sw);
        if (cw > sw) memset(d + cw + sw, d[cw + sw - 1], cw - sw);
        d += pw;
    }
}

void um_frame_fill_nv12(um_frame *f, const uint8_t *y, int ys, const uint8_t *uv, int uvs)
{
    int w = f->width, h = f->height, pw = f->pw, ph = f->ph, cw = pw / 2, ch = ph / 2;
    int sw = (w + 1) / 2, sh = (h + 1) / 2;
    uint8_t *d = f->data;
    for (int r = 0; r < ph; r++) {
        const uint8_t *s = y + (size_t)(r < h ? r : h - 1) * ys;
        memcpy(d, s, w);
        if (pw > w) memset(d + w, d[w - 1], pw - w);
        d += pw;
    }
    for (int r = 0; r < ch; r++) {
        const uint8_t *s = uv + (size_t)(r < sh ? r : sh - 1) * uvs;
        uint8_t *u = d, *v = d + cw;
        for (int x = 0; x < sw; x++) { u[x] = s[2 * x]; v[x] = s[2 * x + 1]; }
        if (cw > sw) { memset(u + sw, u[sw - 1], cw - sw); memset(v + sw, v[sw - 1], cw - sw); }
        d += pw;
    }
}
