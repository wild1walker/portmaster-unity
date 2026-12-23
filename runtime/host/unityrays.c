// unityrays.c: Unity 2017.4's 2D ray and line casts (Physics2D.Raycast..., Linecast...) in one walk of the collider tree
// (UA_RAYS; docs/runtime.md, docs/profiling.md "Blasphemous: a ray walks the collider tree twice").
//
//   UA_RAYS=1        one walk, the layer looked at before the shape (=0 off)
//   UA_RAYS=verify   Unity's code answers; ours answers too and the two lists are compared byte for byte
//
// What Unity does (2017.4.40f1 arm64-v8a, read): Raycast2DQuery::RunQuery first asks for the colliders the ray starts in
// (OverlapPointAll: the changed transforms synced again, a walk of Box2D's b2DynamicTree with a point), then casts the
// ray (a second walk of the same tree). Each fixture the ray's walk reaches is cut with the ray (b2Shape::RayCast) before
// Raycast2DQuery::ReportFixture looks whether its layer is asked for at all, and each step of both walks goes through a
// function that pushes to the walk's stack. ReportFixture never shortens the ray (it returns 1 or -1), so the walk
// reaches the same fixtures whatever it finds.
//
// Ours: one walk that keeps, for each entry of the stack, which of the two walks would have reached it, with Unity's own
// tests (the same float operations in the same order), children pushed in its order: each query sees its fixtures in the
// order Unity's own walk gives them. A fixture the filter refuses (trigger, ignored collider, layer) is left before its
// shape is looked at: those tests and the shapes' RayCast / TestPoint only read. A collider the ray starts in is already
// listed at fraction 0, which no later hit of it replaces: its shape isn't cut. The hits are built, added and sorted
// with Unity's own functions. The second sync is left out: every caller of RunQuery has just synced and nothing ran since.
// Every query of the old API (Raycast, RaycastNonAlloc, Linecast...) carries a depth filter from -FLT_MAX to FLT_MAX;
// Unity asks each collider's Transform for its z before anything is added. Ours asks it after the shape was hit: the same
// colliders pass, few are asked. Queries with a normal angle filter are Unity's.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("fp-contract=off")         // each product rounded before it is added, as Unity's compiler left them
#endif
#define _GNU_SOURCE
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unityhooks.h"
#include "unityrays.h"

#if defined(__aarch64__) || defined(UNITYRAYS_TEST)
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif
#define P(p, o) (*(uint8_t **)((uint8_t *)(p) + (o)))
#define Q(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define W(p, o) (*(int32_t *)((uint8_t *)(p) + (o)))
#define F(p, o) (*(float *)((uint8_t *)(p) + (o)))
#define B(p, o) (*((uint8_t *)(p) + (o)))

struct v2 { float x, y; };
struct hit { struct v2 centroid, point, normal; float distance, fraction; uint8_t *collider; };     // RaycastHit2D, 40 bytes
struct darray { void *data; uint64_t label, size, cap; };                                           // dynamic_array
struct ray_in { struct v2 p1, p2; float max; };                                                     // b2RayCastInput
struct ray_out { struct v2 normal; float fraction; };                                               // b2RayCastOutput
typedef int (*run_fn)(uint8_t *, unsigned);
typedef unsigned (*shape_ray)(uint8_t *shape, struct ray_out *, const struct ray_in *, const uint8_t *xf, int child);
typedef unsigned (*shape_point)(uint8_t *shape, const uint8_t *xf, const struct v2 *);

static run_fn o_run;
static uint8_t *(*u_settings)(void), *(*u_world)(void);
static void (*u_push)(struct darray *, const struct hit *);
static void (*u_free)(void *, int);
static void (*u_hits_intro)(struct hit *, struct hit *, long, void *), (*u_hits_final)(struct hit *, struct hit *, void *);
static void (*u_cols_intro)(uint8_t **, uint8_t **, long, void *), (*u_cols_final)(uint8_t **, uint8_t **, void *);
static struct v2 *u_zero;
struct pos { float x, y, z, more[3]; };         // (Unity's Vector3f comes back through x8: a C struct has to be this large for that)
static uint8_t *(*u_component)(uint8_t *go, const void *type);
static struct pos (*u_position)(uint8_t *transform);
static const void *u_transform;
static float g_eps = 0x1p-46f;                  // libunity's constant for "no length" (1.4210855e-14)
static int g_mode;                              // 1 on, 2 verify
static uint64_t c_calls, c_ours, c_leaves, c_cut, c_hits, c_checked, c_bad;

enum { STACK = 256, LEAVES = 256, OVER = 64 };
static long two_log2(uint64_t n) { return 2 * (63 - __builtin_clzl(n)); }

// ContactFilter's depth test, as Unity's compares (a NaN passes inside the range, and not outside it)
static int depth_ok(const uint8_t *q, uint8_t *col)
{
    if (!B(q, 0xa)) return 1;
    const float a = F(q, 0x14), b = F(q, 0x18), lo = a > b ? b : a, hi = a > b ? a : b;
    const float z = u_position(u_component(P(col, 0x30), u_transform)).z;
    return B(q, 0xb) ? z < lo || z > hi : !(z < lo || z > hi);
}

// ours: the number of hits, or -1 with nothing done: a query (or a tree) that's left to Unity
static int cast(uint8_t *q, unsigned force, struct darray *out)
{
    if (B(q, 0xc)) return -1;
    const struct v2 s = { F(q, 0x30), F(q, 0x34) }, e = { F(q, 0x38), F(q, 0x3c) };
    const float ex = e.x - s.x, ey = e.y - s.y, len2 = ex * ex + ey * ey;
    uint8_t *set = u_settings();
    const int points = (force & 1) || B(set, 0x71), rays = len2 > g_eps;
    const int triggers = B(q, 8) && B(set, 0x70), layers = B(q, 9);
    const uint32_t mask = (uint32_t)W(q, 0x10);
    const uint8_t *ignore = P(q, 0x28);
    uint8_t *tree = u_world() + 0x192a0;
    const uint8_t *nodes = P(tree, 8);

    // b2DynamicTree::RayCast's set-up
    float rx = ex, ry = ey, len = sqrtf(len2);
    if (!(len < 0x1p-23f)) { float inv = 1.0f / len; rx = ex * inv; ry = ey * inv; }
    const float vx = -ry, arx = rx > 0.0f ? rx : -rx, ary = ry < 0.0f ? vx : ry;
    const float tx = s.x + ex * 1.0f, ty = s.y + ey * 1.0f;
    const float hix = s.x > tx ? s.x : tx, lox = s.x < tx ? s.x : tx, hiy = s.y > ty ? s.y : ty, loy = s.y < ty ? s.y : ty;

    struct { int32_t node, which; } st[STACK];
    struct { uint8_t *fixture, *collider; int child; } leaf[LEAVES];
    uint8_t *over[OVER];
    int n = 0, nl = 0, no = 0;
    st[n].node = W(tree, 0); st[n++].which = (points ? 1 : 0) | (rays ? 2 : 0);
    while (n > 0) {
        const int32_t id = st[--n].node;
        int which = st[n].which;
        if (id == -1) continue;
        const uint8_t *a = nodes + (int64_t)id * 0x28;
        const float lx = F(a, 0), ly = F(a, 4), ux = F(a, 8), uy = F(a, 0xc);
        if ((which & 1) && (s.x - ux > 0.0f || s.y - uy > 0.0f || lx - s.x > 0.0f || ly - s.y > 0.0f)) which &= ~1;
        if (which & 2) {
            if (lox - ux > 0.0f || loy - uy > 0.0f || lx - hix > 0.0f || ly - hiy > 0.0f) which &= ~2;
            else {
                const float cx = (ux + lx) * 0.5f, hx = (ux - lx) * 0.5f, cy = (uy + ly) * 0.5f, hy = (uy - ly) * 0.5f;
                const float r = ary * hx + arx * hy, d = (s.x - cx) * vx + rx * (s.y - cy), ad = d > 0.0f ? d : -d;
                if (ad - r > 0.0f) which &= ~2;
            }
        }
        if (!which) continue;
        const int32_t c1 = W(a, 0x1c);
        if (c1 != -1) {
            if (n + 2 > STACK) return -1;
            st[n].node = c1; st[n++].which = which;
            st[n].node = W(a, 0x20); st[n++].which = which;
            continue;
        }
        uint8_t *proxy = P(a, 0x10), *fx = P(proxy, 0x10);
        c_leaves++;
        if (B(fx, 0x4a) && !triggers) continue;
        uint8_t *col = P(fx, 0x50);
        if (col == ignore) continue;
        if (layers && !(mask & (1u << (W(P(col, 0x30), 0x58) & 31)))) continue;
        if (which & 1) {
            int i = 0;
            while (i < no && over[i] != col) i++;           // (listed: the same collider, never deeper than itself)
            if (i == no) {
                uint8_t *shape = P(fx, 0x28);
                if ((*(shape_point *)(P(shape, 0) + 0x20))(shape, P(fx, 0x20) + 0xc, &s) & 1 && depth_ok(q, col)) {
                    if (no == OVER) return -1;
                    over[no++] = col;
                }
            }
        }
        if (which & 2) {
            if (nl == LEAVES) return -1;
            leaf[nl].fixture = fx; leaf[nl].collider = col; leaf[nl++].child = W(proxy, 0x18);
        }
    }

    if (no) {
        if (no > 1) { u_cols_intro(over, over + no, two_log2((uint64_t)no), NULL); u_cols_final(over, over + no, NULL); }
        struct hit h = { s, s, *u_zero, 0.0f, 0.0f, NULL };
        if (rays) {
            const float dx = s.x - e.x, dy = s.y - e.y;
            float k = dx * dx + dy * dy;
            if (k != 0.0f) k = 1.0f / sqrtf(k);
            h.normal.x = dx * k; h.normal.y = dy * k;
        }
        for (int i = 0; i < no; i++) { h.collider = over[i]; u_push(out, &h); }
    }
    if (!rays) return (int)out->size;
    const struct ray_in in = { s, e, 1.0f };
    for (int l = 0; l < nl; l++) {
        uint8_t *fx = leaf[l].fixture, *col = leaf[l].collider, *shape = P(fx, 0x28);
        int i = 0;
        while (i < no && over[i] != col) i++;
        if (i < no) continue;
        struct ray_out ro;
        c_cut++;
        if (!((*(shape_ray *)(P(shape, 0) + 0x28))(shape, &ro, &in, P(fx, 0x20) + 0xc, leaf[l].child) & 1)) continue;
        if (!depth_ok(q, col)) continue;
        const float f = ro.fraction, g = 1.0f - f;
        struct hit h;
        h.point.x = g * s.x + f * e.x; h.point.y = g * s.y + f * e.y;
        h.centroid = h.point; h.normal = ro.normal; h.fraction = f; h.distance = 0.0f; h.collider = col;
        if (f > 0.0f) { const float dx = h.point.x - s.x, dy = h.point.y - s.y; h.distance = sqrtf(dx * dx + dy * dy); }
        struct hit *have = out->data;
        uint64_t k = 0;
        while (k < out->size && have[k].collider != col) k++;
        if (k == out->size) u_push(out, &h);
        else if (have[k].fraction > f) have[k] = h;
    }
    if (out->size > 1) {
        struct hit *b = out->data;
        u_hits_intro(b, b + out->size, two_log2(out->size), NULL); u_hits_final(b, b + out->size, NULL);
    }
    return (int)out->size;
}

static int run_hook(uint8_t *q, unsigned force)
{
    struct darray *out = (struct darray *)P(q, 0x40);
    c_calls++;
    if (g_mode == 1) {
        int r = out->size ? -1 : cast(q, force, out);
        return r >= 0 ? r : o_run(q, force);
    }
    struct darray ours = { NULL, 1, 0, 0 };
    int r = out->size ? -1 : cast(q, force, &ours), u = o_run(q, force);
    if (r >= 0) {
        c_ours++; c_checked++; c_hits += (uint64_t)r;
        if (r != u || (r && memcmp(ours.data, out->data, (size_t)r * sizeof(struct hit)))) {
            if (++c_bad <= 10) {
                fprintf(stderr, "[unityrays] MISMATCH: %d hits by Unity, %d by ours; (%g %g) - (%g %g) layers %x\n", u, r, F(q, 0x30), F(q, 0x34), F(q, 0x38), F(q, 0x3c), (unsigned)W(q, 0x10));
                for (int i = 0; i < u && i < 4; i++) { struct hit *h = (struct hit *)out->data + i; fprintf(stderr, "[unityrays]   Unity %d: %p fraction %a point %a %a\n", i, (void *)h->collider, h->fraction, h->point.x, h->point.y); }
                for (int i = 0; i < r && i < 4; i++) { struct hit *h = (struct hit *)ours.data + i; fprintf(stderr, "[unityrays]   ours  %d: %p fraction %a point %a %a\n", i, (void *)h->collider, h->fraction, h->point.x, h->point.y); }
            }
        }
    }
    if (ours.data && !(ours.cap >> 63)) u_free(ours.data, (int)ours.label);
    return u;
}
#endif

#if defined(__aarch64__) && !defined(UNITYRAYS_TEST)
#define T(name, off, size, fnv) { "2017.4.40f1 arm64-v8a", name, off, size, 'x', fnv }
static const struct uh_row g_rows[] = {
#include "unityrays_rows.h"
};
static int g_match;

void unityrays_on_load(uintptr_t base, size_t size)
{
    const char *v = getenv("UA_RAYS");
    int asked = v && *v;
    g_mode = !asked ? 1 : !strcmp(v, "0") ? 0 : !strcmp(v, "verify") ? 2 : 1;
    if (!g_mode) return;
    g_match = 1;
    for (size_t i = 0; i < sizeof g_rows / sizeof *g_rows; i++) if (!unityhooks_matches(&g_rows[i], base, size)) g_match = 0;
    if (!g_match && asked) fprintf(stderr, "[unityrays] UA_RAYS: this libunity.so is not one whose 2D ray casts were read; left as Unity's\n");
}

void unityrays_on_load_patch(uintptr_t base, size_t size)
{
    (void)size;
    if (!g_mode || !g_match) return;
    u_settings = (void *)(base + 0x2b8af4); u_world = (void *)(base + 0x2b5800); u_push = (void *)(base + 0x29ce0c); u_free = (void *)(base + 0x3ca64c);
    u_hits_intro = (void *)(base + 0x2a4354); u_hits_final = (void *)(base + 0x2a44a8);
    u_cols_intro = (void *)(base + 0x2a61cc); u_cols_final = (void *)(base + 0x2a62c8);
    u_zero = (void *)(base + 0x12ba18c);
    u_component = (void *)(base + 0x45875c); u_position = (void *)(base + 0x8f80ec); u_transform = (void *)(base + 0x11ea328);
    memcpy(&g_eps, (void *)(base + 0xf15178), 4);
    if (unityhooks_hook(base + g_rows[0].off, 'x', (void *)run_hook, (void **)&o_run) != 0) {
        fprintf(stderr, "[unityrays] UA_RAYS: hook failed; left as Unity's\n");
        g_mode = 0;
        return;
    }
    fprintf(stderr, "[unityrays] 2D rays in one walk of the collider tree%s (libunity %s)\n", g_mode == 2 ? " (UA_RAYS=verify: compared only)" : "", g_rows[0].unity);
}

void unityrays_frame(void)
{
    static unsigned long frames;
    if (g_mode != 2 || !g_match || ++frames % 600) return;
    fprintf(stderr, "[unityrays] a frame: %.1f rays (%.1f ours), %.1f fixtures reached, %.1f cut, %.1f hits; %llu compared so far, %llu different\n",
            c_calls / 600.0, c_ours / 600.0, c_leaves / 600.0, c_cut / 600.0, c_hits / 600.0, (unsigned long long)c_checked, (unsigned long long)c_bad);
    c_calls = c_ours = c_leaves = c_cut = c_hits = 0;
}
#elif !defined(UNITYRAYS_TEST)
void unityrays_on_load(uintptr_t base, size_t size) { (void)base; (void)size; }
void unityrays_on_load_patch(uintptr_t base, size_t size) { (void)base; (void)size; }
void unityrays_frame(void) {}
#endif
