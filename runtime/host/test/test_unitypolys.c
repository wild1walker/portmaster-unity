// unitypolys.c over a stand-in for PreparePolygonShapes (a fan of shapes from the outline, a pure function of its
// arguments): the same shapes with ours in place, fewer cuts, errors and empty answers never kept, verify seeing a lie.
#include "../unitypolys.c"
#include <assert.h>
static int cuts, lie;
static float radius = 0.01f;
static uint8_t phys[0x30] __attribute__((aligned(8)));
static void *f_alloc(void *b, int n) { assert(b == phys && n == SHAPE); return malloc((size_t)n); }
static uint8_t *f_phys(void) { return phys; }
static void f_reserve(struct darray *d, uint64_t n) { d->data = realloc(d->data, n * 8); d->cap = n; }
static unsigned rnd(void) { static uint32_t s = 7; s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
static unsigned model(struct darray *out, const struct darray *poly, const float *m, const float *off, float tol, int *err)
{
    unsigned made = 0;
    cuts++;
    for (uint64_t i = 0; i < poly->size; i++) {
        const struct darray *p = (const struct darray *)poly->data + i;
        const float *v = p->data;
        for (uint64_t k = 2; k < p->size; k++) {
            if (v[2 * k] == 99.0f) { *err = 2; continue; }      // a shape too small
            float s[SHAPE / 4] = { 0 };
            for (int j = 0; j < 16; j++) s[8 + j] = m[j] * v[(k * 2 + (unsigned)j) % (p->size * 2)] + off[j & 1] + tol;
            memcpy((uint8_t *)s + RADIUS, &radius, 4);
            int32_t nv = 3 + (int32_t)(k % 6);
            memcpy(s + 0x98 / 4, &nv, 4);
            for (int j = nv; j < 8; j++) s[6 + 2 * j] = s[23 + 2 * j] = (float)rnd();    // (what the block held before)
            s[0] = (float)lie;
            if (out->cap < out->size + 1) f_reserve(out, out->size + 1);
            void *b = f_alloc(phys, SHAPE); memcpy(b, s, SHAPE);
            ((void **)out->data)[out->size++] = b; made++;
        }
    }
    return made > 0 ? 0xab01 : 0xab00;           // (only bit 0 counts)
}
static void drop(struct darray *d) { for (uint64_t i = 0; i < d->size; i++) free(((void **)d->data)[i]); free(d->data); }
int main(void)
{
    *(void **)(phys + 0x28) = phys;
    u_alloc = f_alloc; u_iphysics = f_phys; u_reserve = f_reserve; u_radius = &radius; o_prep = model;
    enum { NP = 200 };
    static float pts[NP][3][64]; static struct darray paths[NP][3]; struct darray poly[NP]; static float mat[NP][16], off[NP][2];
    for (int i = 0; i < NP; i++) {
        poly[i] = (struct darray){ paths[i], 6, rnd() % 4, 3 };
        for (int j = 0; j < 3; j++) { paths[i][j] = (struct darray){ pts[i][j], 6, rnd() % 33, 32 }; for (int k = 0; k < 64; k++) pts[i][j][k] = (float)(rnd() % 1000) / 7; }
        if (i % 9 == 0) pts[i][0][4] = 99.0f;
        for (int k = 0; k < 16; k++) mat[i][k] = (float)(rnd() % 100) / 3;
    }
    int calls = 0, mine = 0;
    for (int mode = 1; mode <= 2; mode++) for (int n = 0; n < 40000; n++) {
        int i = (int)(rnd() % NP);
        g_mode = mode;
        if (rnd() % 50 == 0) mat[i][rnd() % 16] += 0.5f;        // it turned, or grew
        if (rnd() % 50 == 0) off[i][rnd() & 1] += 0.5f;
        if (rnd() % 5000 == 0) radius += 0.01f;
        struct darray a = { 0 }, b = { 0 };
        for (int k = (int)(rnd() % 3); k > 0; k--) { f_reserve(&a, a.size + 1); ((void **)a.data)[a.size++] = calloc(1, SHAPE); f_reserve(&b, b.size + 1); ((void **)b.data)[b.size++] = calloc(1, SHAPE); }
        int ea = 5, eb = 5, c0;
        unsigned ra = model(&a, &poly[i], mat[i], off[i], 0.25f, &ea);
        c0 = cuts;
        unsigned rb = prep_hook(&b, &poly[i], mat[i], off[i], 0.25f, &eb);
        calls++; mine += cuts == c0;
        assert((ra & 1) == (rb & 1) && ea == eb && a.size == b.size);
        for (uint64_t k = 0; k < a.size; k++) assert(differs(((void **)a.data)[k], ((void **)b.data)[k]) < 0);
        drop(&a); drop(&b);
    }
    assert(mine > 20000 && !c_bad && c_had > 40000);
    printf("%d outlines, %d without a cut, %llu compared, %llu different\n", calls, mine, (unsigned long long)(c_had - (uint64_t)mine), (unsigned long long)c_bad);
    lie = 1;
    for (int i = 0; i < NP; i++) { struct darray b = { 0 }; int e = 0; prep_hook(&b, &poly[i], mat[i], off[i], 0.25f, &e); drop(&b); }
    assert(c_bad > 20);
    for (int i = 0; i < SLOTS; i++) { free(g_slots[i].in); free(g_slots[i].shapes); }
    puts("test_unitypolys: ok (a wrong answer is seen too)");
}
