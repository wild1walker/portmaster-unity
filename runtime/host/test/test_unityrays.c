// unityrays.c on made-up collider trees: ours against Unity's two walks (OverlapPointAll, then b2World::RayCast with
// ReportFixture after the shape's cut), written from the same reading. Native:
// cc -fsanitize=address,undefined -DUNITYRAYS_TEST -I. test/test_unityrays.c -lm && ./a.out
#include "../unityrays.c"
#include <assert.h>
static uint8_t settings[0x80], world[0x192a0 + 0x20];
static uint8_t *f_settings(void) { return settings; }
static uint8_t *f_world(void) { return world; }
static unsigned rnd(void) { static uint32_t s = 99; s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
static float fr(float r) { return ((float)(rnd() % 20001) - 10000) * r / 10000; }
static void f_push(struct darray *d, const struct hit *h)
{
    d->data = realloc(d->data, (d->size + 1) * sizeof *h);
    ((struct hit *)d->data)[d->size++] = *h;
}
static void f_free(void *p, int l) { (void)l; free(p); }
static void none_h(struct hit *a, struct hit *b, long d, void *c) { (void)a; (void)b; (void)c; assert(d >= 2); }
static void sort_h(struct hit *a, struct hit *b, void *c)
{
    (void)c;
    for (struct hit *i = a + 1; i < b; i++) { struct hit h = *i, *j = i; while (j > a && h.fraction < j[-1].fraction) { *j = j[-1]; j--; } *j = h; }
}
static void none_c(uint8_t **a, uint8_t **b, long d, void *c) { (void)a; (void)b; (void)d; (void)c; }
static void sort_c(uint8_t **a, uint8_t **b, void *c)
{
    (void)c;
    for (uint8_t **i = a + 1; i < b; i++) { uint8_t *h = *i, **j = i; while (j > a && B(h, 0x60) < B(j[-1], 0x60)) { *j = j[-1]; j--; } *j = h; }
}
// a shape: a box (lower, upper at +0x10), the slab test
static unsigned box_ray(uint8_t *s, struct ray_out *o, const struct ray_in *in, const uint8_t *xf, int child)
{
    (void)child;
    float t0 = 0, t1 = in->max, nx = 0, ny = 0;
    for (int k = 0; k < 2; k++) {
        float p = k ? in->p1.y - F(xf, 4) : in->p1.x - F(xf, 0), d = k ? in->p2.y - in->p1.y : in->p2.x - in->p1.x, lo = F(s, 0x10 + 4 * k), hi = F(s, 0x18 + 4 * k);
        if (fabsf(d) < 1e-9f) { if (p < lo || p > hi) return 0; continue; }
        float a = (lo - p) / d, b = (hi - p) / d, sg = -1;
        if (a > b) { float x = a; a = b; b = x; sg = 1; }
        if (a > t0) { t0 = a; nx = k ? 0 : sg; ny = k ? sg : 0; }
        if (b < t1) t1 = b;
        if (t0 > t1) return 0;
    }
    if (nx == 0 && ny == 0) return 0;
    o->normal.x = nx; o->normal.y = ny; o->fraction = t0;
    return 0xff01;                              // (only bit 0 counts)
}
static unsigned box_point(uint8_t *s, const uint8_t *xf, const struct v2 *p)
{
    float x = p->x - F(xf, 0), y = p->y - F(xf, 4);
    return x >= F(s, 0x10) && x <= F(s, 0x18) && y >= F(s, 0x14) && y <= F(s, 0x1c);
}
static uint8_t *f_component(uint8_t *go, const void *t) { assert(t == world); return go; }
static struct pos f_position(uint8_t *t) { struct pos p = { .z = F(t, 0x50) }; return p; }
static int bad_depth(uint8_t *q, uint8_t *c)            // Unity's branch-free form, by flags
{
    if (!B(q, 0xa)) return 0;
    float a = F(q, 0x14), b = F(q, 0x18), z = F(P(c, 0x30), 0x50), lo = a > b ? b : a, hi = a > b ? a : b;
    int mi = z < lo, pl = !mi, gt = z > hi, le = !gt;
    return B(q, 0xb) == 0 ? mi | gt : pl & le;
}
static void *vt[8] = { [4] = (void *)box_point, [5] = (void *)box_ray };

static int g_break;
static int unity(uint8_t *q, unsigned force)
{
    struct darray *out = (struct darray *)P(q, 0x40);
    uint8_t *tree = world + 0x192a0, *nodes = P(tree, 8);
    struct v2 s = { F(q, 0x30), F(q, 0x34) }, e = { F(q, 0x38), F(q, 0x3c) };
    float len2 = (e.x - s.x) * (e.x - s.x) + (e.y - s.y) * (e.y - s.y);
    int st[1024], n;
    if ((force & 1) || settings[0x71]) {
        uint8_t *l[1024]; int k = 0;
        for (n = 0, st[n++] = W(tree, 0); n;) {
            int id = st[--n]; if (id == -1) continue;
            uint8_t *a = nodes + id * 0x28;
            if (s.x - F(a, 8) > 0 || s.y - F(a, 12) > 0 || F(a, 0) - s.x > 0 || F(a, 4) - s.y > 0) continue;
            if (W(a, 0x1c) != -1) { st[n++] = W(a, 0x1c); st[n++] = W(a, 0x20); continue; }
            uint8_t *fx = P(P(a, 0x10), 0x10), *c = P(fx, 0x50);
            if (B(fx, 0x4a) && !(B(q, 8) && settings[0x70])) continue;
            if (c == P(q, 0x28)) continue;
            if (B(q, 9) && !((1u << W(P(c, 0x30), 0x58)) & (uint32_t)W(q, 0x10))) continue;
            if (bad_depth(q, c)) continue;
            int i = 0; while (i < k && l[i] != c) i++;
            if (i < k) continue;
            if (box_point(P(fx, 0x28), P(fx, 0x20) + 0xc, &s)) l[k++] = c;
        }
        if (k > 1) sort_c(l, l + k, NULL);
        struct hit h = { s, s, { 0, 0 }, 0, 0, NULL };
        if (len2 > g_eps) { float dx = s.x - e.x, dy = s.y - e.y, m = dx * dx + dy * dy; if (m != 0) m = 1 / sqrtf(m); h.normal.x = dx * m; h.normal.y = dy * m; }
        for (int i = 0; i < k; i++) { h.collider = l[i]; f_push(out, &h); }
    }
    if (len2 > g_eps) {
        struct ray_in in = { s, e, 1 };
        float dx = e.x - s.x, dy = e.y - s.y, len = sqrtf(dx * dx + dy * dy), rx = dx, ry = dy;
        if (!(len < 0x1p-23f)) { float inv = 1 / len; rx = dx * inv; ry = dy * inv; }
        float ex = s.x + dx, ey = s.y + dy;
        for (n = 0, st[n++] = W(tree, 0); n;) {
            int id = st[--n]; if (id == -1) continue;
            uint8_t *a = nodes + id * 0x28; float lx = F(a, 0), ly = F(a, 4), ux = F(a, 8), uy = F(a, 12);
            if (fminf(s.x, ex) - ux > 0 || fminf(s.y, ey) - uy > 0 || lx - fmaxf(s.x, ex) > 0 || ly - fmaxf(s.y, ey) > 0) continue;
            float hx = (ux - lx) * .5f, hy = (uy - ly) * .5f, r1 = fabsf(ry) * hx, r2 = fabsf(rx) * hy, d1 = (s.x - (ux + lx) * .5f) * -ry, d2 = rx * (s.y - (uy + ly) * .5f), r = r1 + r2, d = d1 + d2;
            if (fabsf(d) - r > 0) continue;
            if (W(a, 0x1c) != -1) { st[n++] = W(a, 0x1c); st[n++] = W(a, 0x20); continue; }
            uint8_t *fx = P(P(a, 0x10), 0x10), *c = P(fx, 0x50);
            struct ray_out o;
            if (!(box_ray(P(fx, 0x28), &o, &in, P(fx, 0x20) + 0xc, 0) & 1)) continue;
            float f = o.fraction, g = 1 - f, ax = g * s.x, bx = f * e.x, ay = g * s.y, by = f * e.y;
            if (B(fx, 0x4a) && !(B(q, 8) && settings[0x70])) continue;
            if (c == P(q, 0x28)) continue;
            if (B(q, 9) && !((1u << W(P(c, 0x30), 0x58)) & (uint32_t)W(q, 0x10))) continue;
            if (bad_depth(q, c)) continue;
            struct hit h = { { ax + bx, ay + by }, { ax + bx, ay + by }, o.normal, 0, f, c };
            float px = h.point.x - s.x, py = h.point.y - s.y, qx = px * px, qy = py * py;
            if (f > 0) h.distance = sqrtf(qx + qy);
            struct hit *v = out->data; uint64_t k = 0;
            while (k < out->size && v[k].collider != c) k++;
            if (k == out->size) f_push(out, &h); else if (v[k].fraction > f) v[k] = h;
        }
        if (out->size > 1) sort_h(out->data, (struct hit *)out->data + out->size, NULL);
    }
    if (g_break && out->size) ((struct hit *)out->data)->fraction += 1;
    return (int)out->size;
}

enum { NF = 120 };
static int build(uint8_t *nodes, int *ids, int n, int *free_node)       // a tree over the leaves ids[0..n)
{
    if (n == 1) return ids[0];
    int m = 1 + (int)(rnd() % (unsigned)(n - 1)), a = build(nodes, ids, m, free_node), b = build(nodes, ids + m, n - m, free_node), k = (*free_node)++;
    uint8_t *x = nodes + k * 0x28, *p = nodes + a * 0x28, *q = nodes + b * 0x28;
    F(x, 0) = fminf(F(p, 0), F(q, 0)); F(x, 4) = fminf(F(p, 4), F(q, 4)); F(x, 8) = fmaxf(F(p, 8), F(q, 8)); F(x, 12) = fmaxf(F(p, 12), F(q, 12));
    W(x, 0x1c) = a; W(x, 0x20) = b;
    return k;
}
int main(void)
{
    static struct v2 zero;
    u_settings = f_settings; u_world = f_world; u_push = f_push; u_free = f_free; u_zero = &zero; u_component = f_component; u_position = f_position; u_transform = world;
    u_hits_intro = none_h; u_hits_final = sort_h; u_cols_intro = none_c; u_cols_final = sort_c; o_run = unity;
    static uint8_t nodes[2 * NF * 0x28] __attribute__((aligned(8))), body[NF][0x40] __attribute__((aligned(8))), shape[NF][0x20] __attribute__((aligned(8)));
    static uint8_t fx[NF][0x60] __attribute__((aligned(8))), proxy[NF][0x20] __attribute__((aligned(8))), col[NF][0x68] __attribute__((aligned(8))), go[NF][0x60] __attribute__((aligned(8)));
    uint64_t own = 0;
    for (int round = 0; round < 400; round++) {
        int nf = 1 + (int)(rnd() % NF), ids[NF];
        for (int i = 0; i < nf; i++) {
            float w = 0.1f + fabsf(fr(rnd() % 8 ? 1 : 12)), h = 0.1f + fabsf(fr(rnd() % 8 ? 1 : 12)), x = fr(20), y = fr(20);
            F(body[i], 0xc) = x; F(body[i], 0x10) = y;
            P(shape[i], 0) = (uint8_t *)vt; F(shape[i], 0x10) = -w; F(shape[i], 0x14) = -h; F(shape[i], 0x18) = w; F(shape[i], 0x1c) = h;
            int c = i && rnd() % 4 == 0 ? i - 1 : i;    // (some colliders have more than one shape)
            P(fx[i], 0x20) = body[i]; P(fx[i], 0x28) = shape[i]; B(fx[i], 0x4a) = rnd() % 5 == 0; P(fx[i], 0x50) = col[c];
            P(col[i], 0x30) = go[i]; B(col[i], 0x60) = (uint8_t)(rnd() % 3); W(go[i], 0x58) = (int)(rnd() % 6); F(go[i], 0x50) = rnd() % 40 ? fr(5) : rnd() % 2 ? NAN : INFINITY;
            P(proxy[i], 0x10) = fx[i]; W(proxy[i], 0x18) = 0;
            uint8_t *n = nodes + i * 0x28;
            F(n, 0) = x - w - 0.1f; F(n, 4) = y - h - 0.1f; F(n, 8) = x + w + 0.1f; F(n, 12) = y + h + 0.1f;
            P(n, 0x10) = proxy[i]; W(n, 0x1c) = W(n, 0x20) = -1; ids[i] = i;
        }
        int next = nf, root = rnd() % 50 ? build(nodes, ids, nf, &next) : -1;
        W(world + 0x192a0, 0) = root; P(world + 0x192a0, 8) = nodes;
        for (int k = 0; k < 400; k++) {
            uint8_t q[0x48] __attribute__((aligned(8))) = { 0 };
            struct darray out = { NULL, 1, 0, 0 };
            settings[0x70] = rnd() % 4 != 0; settings[0x71] = rnd() % 4 != 0;
            B(q, 8) = rnd() % 3 != 0; B(q, 9) = rnd() % 4 != 0; W(q, 0x10) = (int)(rnd() & 63);
            if (rnd() % 3 == 0) P(q, 0x28) = col[rnd() % (unsigned)nf];
            F(q, 0x30) = fr(20); F(q, 0x34) = fr(20); F(q, 0x38) = F(q, 0x30) + (rnd() % 3 ? 0 : fr(9)); F(q, 0x3c) = F(q, 0x34) + (rnd() % 7 ? fr(9) : 0);
            P(q, 0x40) = (uint8_t *)&out;
            switch (rnd() % 4) {
            case 0: break;
            case 1: B(q, 0xa) = 1; F(q, 0x14) = fr(5); F(q, 0x18) = fr(5); B(q, 0xb) = rnd() & 1; break;
            default: B(q, 0xa) = 1; F(q, 0x14) = -3.4028235e38f; F(q, 0x18) = 3.4028235e38f;   // the old API's
            }
            if (rnd() % 40 == 0) B(q, 0xc) = 1;         // a normal angle: left to Unity
            g_mode = 2;
            run_hook(q, rnd() & 1);
            free(out.data);
        }
    }
    own = c_checked;
    printf("%llu rays compared, %llu different, %llu hits\n", (unsigned long long)own, (unsigned long long)c_bad, (unsigned long long)c_hits);
    assert(own > 100000 && c_hits > 40000 && !c_bad);
    g_break = 1;
    uint64_t before = c_bad;
    W(world + 0x192a0, 0) = 0;
    uint8_t q[0x48] __attribute__((aligned(8))) = { 0 }; struct darray out = { NULL, 1, 0, 0 };
    settings[0x71] = 1; settings[0x70] = 1; B(q, 8) = 1; F(q, 0x30) = F(body[0], 0xc); F(q, 0x34) = F(body[0], 0x10); F(q, 0x38) = F(q, 0x30) + 1; F(q, 0x3c) = F(q, 0x34); P(q, 0x40) = (uint8_t *)&out;
    run_hook(q, 0); free(out.data);
    assert(c_bad == before + 1);
    puts("ok (a wrong answer is seen too)");
}
