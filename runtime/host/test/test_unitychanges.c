// unitychanges.c on made-up queues: ours against Unity's split in ranges (written from the same reading), through
// the comparison UA_CHANGES=verify makes. Native: cc -fsanitize=address,undefined -DUNITYCHANGES_TEST -I. test/test_unitychanges.c && ./a.out
#include "../unitychanges.c"
#include <assert.h>
static uint8_t disp[0xb00];
static int g_break;
static unsigned rnd(void) { static uint32_t s = 12345; s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
static void fake_batched(uint8_t *t, uint64_t in, change_fn f, void *d, combine_fn c, void *mk)
{
    (void)mk;
    uint8_t **q = (uint8_t **)P(t, 8);
    uint64_t n = Q(t, 0x18), perm = Q(t, 0xa90), kept = 0;
    for (int r = 3; r >= 0; r--)                    // the ranges end in any order
        for (uint64_t x = n * r / 4; x < n * (r + 1) / 4; x++) {
            uint8_t *h = q[x]; uint64_t left = Q(h, 0x38) & ~perm;
            if (left & in) {
                for (int i = 0; i != -1; i = ((int32_t *)P(h, 0x80))[i]) {
                    uint64_t *m = (uint64_t *)P(h, 0x60) + i, v = *m & in;
                    struct access a = { h, i, 0 };
                    if (v) { *m &= ~in; f(d, r, &a, &v, 1); }
                }
                Q(h, 0x38) = left &= ~in;
            }
            W(h, 0x30) = left ? -2 : -1;
        }
    for (uint64_t x = 0; x < n; x++) if (W(q[x], 0x30) == -2) { uint8_t *h = q[x]; q[kept++] = h; }
    for (uint64_t x = 0; x < kept; x++) W(q[x], 0x30) = (int32_t)x;
    if (g_break == 1 && n) Q(q[0], 0x38) ^= 4;
    Q(t, 0) &= ~in; Q(t, 0x18) = kept;
    if (c) c(d);
}
static unsigned got;
static void count(void *d, unsigned r, const struct access *a, const uint64_t *m, unsigned n) { (void)d; (void)r; for (unsigned i = 0; i < n; i++) got += (unsigned)(a[i].i + (int)m[i]); }
int main(void)
{
    g_fn[0] = (uintptr_t)count;
    uint8_t *hs[64], *q[64];
    for (int i = 0; i < 64; i++) {
        hs[i] = calloc(1, 0x100); int n = 1 + (int)(rnd() % (i % 5 ? 20 : 300));
        int32_t *cnt = malloc(4), *next = malloc(4 * (size_t)n); *cnt = n;
        P(hs[i], 0x18) = (void *)cnt; P(hs[i], 0x60) = calloc((size_t)n, 8); P(hs[i], 0x80) = (void *)next;
        for (int k = 0; k < n; k++) next[k] = k + 1 < n ? k + 1 : -1;
        W(hs[i], 0x30) = -1;
    }
    P(disp, 8) = (void *)q; Q(disp, 0xa90) = 1ull << 40;
    for (int round = 0; round < 60000; round++) {
        int moves = (int)(rnd() % 6);
        while (moves--) {
            uint8_t *h = hs[rnd() % 64]; uint64_t b = 1ull << (rnd() % 8);
            if (rnd() % 16 == 0) b |= 1ull << 40;
            ((uint64_t *)P(h, 0x60))[rnd() % (unsigned)W(P(h, 0x18), 0)] |= b;
            Q(h, 0x38) |= b; Q(disp, 0) |= b;
            if (W(h, 0x30) == -1) { W(h, 0x30) = (int32_t)Q(disp, 0x18); q[Q(disp, 0x18)++] = h; }
        }
        g_mode = round & 1 ? 1 : 2;
        o_batched = fake_batched;
        uint64_t in = 1ull << (rnd() % 8); if (rnd() % 2) in |= 1ull << (rnd() % 8);
        batched_hook(disp, in, count, NULL, NULL, NULL);
        for (uint64_t x = 0; x < Q(disp, 0x18); x++) assert(W(q[x], 0x30) == (int32_t)x);
        assert(!(Q(disp, 0) & in));
    }
    printf("%llu lists compared, %llu different, %llu long, %u\n", (unsigned long long)c_checked, (unsigned long long)c_bad, (unsigned long long)c_long, got);
    assert(c_checked > 5000 && !c_bad);
    g_break = 1; g_mode = 2; Q(hs[0], 0x38) |= 1; *(uint64_t *)P(hs[0], 0x60) |= 1; Q(disp, 0) |= 1;
    if (W(hs[0], 0x30) == -1) { W(hs[0], 0x30) = (int32_t)Q(disp, 0x18); q[Q(disp, 0x18)++] = hs[0]; }
    batched_hook(disp, 1, count, NULL, NULL, NULL);
    assert(c_bad == 1);
    puts("ok (a broken state is seen too)");
}
