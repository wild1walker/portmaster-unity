// unitypolys.c: Unity 2017.4's polygon colliders built again from shapes it cut before (UA_POLYS; docs/runtime.md,
// docs/profiling.md "Blasphemous: a moving polygon collider is cut into shapes again").
//
//   UA_POLYS=1        remembered shapes (=0 off, =stats counted too)
//   UA_POLYS=verify   Unity's code answers; where ours would have, its shapes are compared (every byte Unity sets)
//
// A PolygonCollider2D whose Transform moves is made again at the next SyncTransforms: its fixtures are dropped and its
// outline cut into convex shapes (libtess2: PreparePolygonShapes). The outline is taken in its body's space, so a
// collider that moves with its body (or only had its hierarchy marked as changed) is cut from the same points each time.
// PreparePolygonShapes reads its arguments (paths, matrix, offset, tolerance) and one global (the polygon radius), and
// adds b2PolygonShapes made with Box2D's block allocator: this keeps the arguments and the shapes' bytes of the last
// ones, and for arguments equal byte for byte it makes the shapes from the bytes kept. Fixtures are still dropped and
// made by Unity. An answer that set the collider's error, or added nothing, isn't kept.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unityhooks.h"
#include "unitypolys.h"

#if defined(__aarch64__) || defined(UNITYPOLYS_TEST)
enum { SHAPE = 160, RADIUS = 0xc, SLOTS = 512, MAXIN = 4096, MAXSHAPES = 64 };
struct darray { void *data; uint64_t label, size, cap; };                       // dynamic_array
struct slot { uint64_t hash; uint8_t *in, *shapes; uint32_t inlen, n; };
typedef unsigned (*prep_fn)(struct darray *, const struct darray *, const float *, const float *, float, int *);
static prep_fn o_prep;
static void *(*u_alloc)(void *, int);
static uint8_t *(*u_iphysics)(void);
static void (*u_reserve)(struct darray *, uint64_t);
static const float *u_radius;
static int g_mode;                              // 1 on, 2 verify, 3 stats
static struct slot g_slots[SLOTS];
static uint64_t c_calls, c_had, c_bad, c_kept;

static uint32_t key(uint8_t *k, const struct darray *poly, const float *m, const float *off, float tol)
{
    uint32_t n = 0;
    memcpy(k, m, 64); memcpy(k + 64, off, 8); memcpy(k + 72, &tol, 4); memcpy(k + 76, u_radius, 4);
    n = 80;
    const struct darray *path = poly->data;
    for (uint64_t i = 0; i < (uint32_t)poly->size; i++) {
        const uint64_t bytes = path[i].size * 8;
        if (bytes > MAXIN || n + 8 + bytes > MAXIN) return 0;
        memcpy(k + n, &path[i].size, 8);
        if (bytes) memcpy(k + n + 8, path[i].data, bytes);
        n += 8 + (uint32_t)bytes;
    }
    return n;
}

static void keep(struct slot *s, uint64_t h, const uint8_t *k, uint32_t len, const struct darray *out, uint64_t from)
{
    const uint64_t n = out->size - from;
    free(s->in); free(s->shapes);
    memset(s, 0, sizeof *s);
    if (!n || n > MAXSHAPES) return;
    s->in = malloc(len); s->shapes = malloc(n * SHAPE);
    if (!s->in || !s->shapes) { free(s->in); free(s->shapes); memset(s, 0, sizeof *s); return; }
    memcpy(s->in, k, len);
    for (uint64_t i = 0; i < n; i++) memcpy(s->shapes + i * SHAPE, ((void **)out->data)[from + i], SHAPE);
    s->hash = h; s->inlen = len; s->n = (uint32_t)n;
    c_kept++;
}

// b2PolygonShape: vertices and normals have room for 8, of which count are set (the rest is what the block held before,
// and nothing reads it). The first byte that differs, -1 when equal
static int differs(const uint8_t *a, const uint8_t *b)
{
    int32_t n;
    memcpy(&n, a + 0x98, 4);
    for (int i = 0; i < 0x9c; i++) {
        if ((i >= 0x18 + n * 8 && i < 0x58) || (i >= 0x58 + n * 8 && i < 0x98)) continue;
        if (a[i] != b[i]) return i;
    }
    return -1;
}

static unsigned prep_hook(struct darray *out, const struct darray *poly, const float *m, const float *off, float tol, int *err)
{
    uint8_t k[MAXIN] __attribute__((aligned(8)));
    const uint32_t len = key(k, poly, m, off, tol);
    c_calls++;
    if (!len) return o_prep(out, poly, m, off, tol, err);
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < len; i += 4) { uint32_t w; memcpy(&w, k + i, 4); h = (h ^ w) * 0x100000001b3ull; h ^= h >> 29; }
    struct slot *s = &g_slots[h % SLOTS];
    const int had = s->in && s->hash == h && s->inlen == len && !memcmp(s->in, k, len);
    const uint64_t from = out->size;
    if (had) c_had++;
    if (had && g_mode != 2) {
        if ((out->cap & (UINT64_MAX >> 1)) < from + s->n) u_reserve(out, from + s->n);
        out->size = from + s->n;
        void *blocks = *(void **)(u_iphysics() + 0x28);
        for (uint32_t i = 0; i < s->n; i++) {
            void *b = u_alloc(blocks, SHAPE);
            memcpy(b, s->shapes + i * SHAPE, SHAPE);
            ((void **)out->data)[from + i] = b;
        }
        return 1;
    }
    const int before = *err;
    *err = 0x5afe;                              // (Unity's only writes it)
    const unsigned r = o_prep(out, poly, m, off, tol, err);
    const int clean = *err == 0x5afe;
    if (clean) *err = before;
    if (had) {
        int bad = !clean || !(r & 1) || out->size != from + s->n, at = -1;
        for (uint32_t i = 0; !bad && i < s->n; i++) bad = (at = differs(s->shapes + i * SHAPE, ((void **)out->data)[from + i])) >= 0;
        if (bad && ++c_bad <= 10) fprintf(stderr, "[unitypolys] MISMATCH: %u shapes kept, Unity made %llu, byte %d\n", s->n, (unsigned long long)(out->size - from), at);
    } else if (clean && (r & 1)) keep(s, h, k, len, out, from);
    return r;
}
#endif

#if defined(__aarch64__) && !defined(UNITYPOLYS_TEST)
static const struct uh_row g_rows[] = {
    { "2017.4.40f1 arm64-v8a", "PolygonCollider2D::PreparePolygonShapes", 0x2b72a8, 0x3f0, 'x', 0x09b3ea4a4414fd9aull },
    { "2017.4.40f1 arm64-v8a", "PolygonCollider2D::PrepareShapes", 0x2b945c, 0x190, 'x', 0x3c367ca28e2fd910ull },
    { "2017.4.40f1 arm64-v8a", "PolygonCollider2D::TransformPoints", 0x2b9314, 0x148, 'x', 0x1ec26ce52f47ff3dull },
    { "2017.4.40f1 arm64-v8a", "PolygonCollider2D::ValidatePolygonShape", 0x2b2758, 0x25c, 'x', 0xd4b4e2fdf22fb75aull },
    { "2017.4.40f1 arm64-v8a", "b2PolygonShape::Set", 0x1d24d0, 0x530, 'x', 0x3b245ba1a21c514dull },
    { "2017.4.40f1 arm64-v8a", "dynamic_array<b2Shape*>::reserve", 0x2bf60c, 0xac, 'x', 0x73ae95b5abaefa44ull },
};
static int g_match;

void unitypolys_on_load(uintptr_t base, size_t size)
{
    const char *v = getenv("UA_POLYS");
    int asked = v && *v;
    g_mode = !asked ? 1 : !strcmp(v, "0") ? 0 : !strcmp(v, "verify") ? 2 : !strcmp(v, "stats") ? 3 : 1;
    if (!g_mode) return;
    g_match = 1;
    for (size_t i = 0; i < sizeof g_rows / sizeof *g_rows; i++) if (!unityhooks_matches(&g_rows[i], base, size)) g_match = 0;
    if (!g_match && asked) fprintf(stderr, "[unitypolys] UA_POLYS: this libunity.so is not one whose polygon colliders were read; left as Unity's\n");
}

void unitypolys_on_load_patch(uintptr_t base, size_t size)
{
    (void)size;
    if (!g_mode || !g_match) return;
    u_alloc = (void *)(base + 0x1d31b0); u_iphysics = (void *)(base + 0x6ee988); u_reserve = (void *)(base + 0x2bf60c); u_radius = (void *)(base + 0x11ea6d8);
    if (unityhooks_hook(base + g_rows[0].off, 'x', (void *)prep_hook, (void **)&o_prep) != 0) {
        fprintf(stderr, "[unitypolys] UA_POLYS: hook failed; left as Unity's\n");
        g_mode = 0;
        return;
    }
    fprintf(stderr, "[unitypolys] polygon colliders made again from the shapes cut before%s (libunity %s)\n", g_mode == 2 ? " (UA_POLYS=verify: compared only)" : "", g_rows[0].unity);
}

void unitypolys_frame(void)
{
    static unsigned long frames;
    if (g_mode < 2 || !g_match || ++frames % 600) return;
    fprintf(stderr, "[unitypolys] a frame: %.2f outlines; so far %llu had before, %llu different, %llu kept\n", c_calls / 600.0, (unsigned long long)c_had, (unsigned long long)c_bad, (unsigned long long)c_kept);
    c_calls = 0;
}
#elif !defined(UNITYPOLYS_TEST)
void unitypolys_on_load(uintptr_t base, size_t size) { (void)base; (void)size; }
void unitypolys_on_load_patch(uintptr_t base, size_t size) { (void)base; (void)size; }
void unitypolys_frame(void) {}
#endif
