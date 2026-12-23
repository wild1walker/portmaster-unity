// unitychanges.c: Unity 2017.4's lists of changed transforms without the job system when they are short
// (UA_CHANGES; docs/runtime.md, docs/profiling.md "Blasphemous: which transforms moved, asked before every ray").
//
//   UA_CHANGES=1        a short list is collected on the calling thread (=0 off)
//   UA_CHANGES=verify   Unity's code runs; what ours would have done is worked out first and compared with it
//   UA_CHANGES=stats    (a measurement: Unity's code runs) calls, hierarchies and nodes a frame
//   UA_CHANGES_MAX=<n>  short: at most <n> transforms in the hierarchies to look through (default 1024)
//
// What Unity does (2017.4.40f1 arm64-v8a, read): a moved transform's hierarchy is queued in TransformChangeDispatch (this:
// +0 the interests queued by any hierarchy, +8 a dynamic_array of TransformHierarchy*: data +0, size +16; +0xa90 the
// permanent interests). Every query of the 2D physics (PhysicsManager2D::SyncTransforms, autoSyncTransforms) and a
// dozen managers a frame ask it "which transforms changed for these interests, and forget them":
// GetAndClearChangedAsBatchedJobs_Internal(interests, func, data, combine, marker). When a queued hierarchy has one of the
// interests, it allocates a block, splits the queue in up to workers + 1 ranges, makes one job for each (BatchJob: for
// each hierarchy of its range the walk of its nodes in their linked order, func(data, range, accesses, masks, n) for
// every 32 found), wakes the workers, waits for all, closes the holes the ranges left in the queue and frees the block.
// A character that casts a ray, moves and casts again pays for that at each ray, for a hierarchy or two.
//
// Ours: the same walk of the whole queue as one range, on the calling thread: BatchJob's loads and stores in its order,
// then the same end state (interests cleared at +0, on the hierarchies and on the nodes; a hierarchy with nothing left
// queued is out: +0x30 = -1; one with something left keeps its place in the queue and +0x30 its index). One range is a
// split Unity itself makes (one worker thread fewer than two hierarchies: one range); with more, the ranges' results land
// in the caller's array in whichever order the jobs finish (func takes its place with an atomic add), so no caller can
// depend on the order. Only for the three callers whose func does just that (GetAndClearChangedTransforms,
// ...ForMultipleSystems, CheckAndClearChangedForMultipleSystems: by func): the others keep a list for each range.
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unitychanges.h"
#include "unityhooks.h"

#if defined(__aarch64__) || defined(UNITYCHANGES_TEST)
#define P(p, o) (*(uint8_t **)((uint8_t *)(p) + (o)))
#define Q(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define W(p, o) (*(int32_t *)((uint8_t *)(p) + (o)))

struct access { uint8_t *h; int32_t i, pad; };          // TransformAccessReadOnly
typedef void (*change_fn)(void *, unsigned, const struct access *, const uint64_t *, unsigned);
typedef void (*combine_fn)(void *);
typedef void (*batched_fn)(uint8_t *, uint64_t, change_fn, void *, combine_fn, void *);

static batched_fn o_batched;
static int g_mode;                              // 1 on, 2 verify, 3 stats
static uint64_t g_max = 1024;
static uintptr_t g_fn[3];
static uint64_t c_calls, c_short, c_long, c_queued, c_hier, c_nodes, c_checked, c_bad;

// how many transforms the hierarchies with one of the interests hold (Unity's CalcReserveCount), more than g_max: enough
static uint64_t nodes_of(uint8_t *t, uint64_t interests, uint64_t *hier)
{
    uint8_t **q = (uint8_t **)P(t, 8);
    uint64_t n = Q(t, 0x18), sum = 0, hs = 0;
    for (uint64_t i = 0; i < n; i++)
        if (Q(q[i], 0x38) & interests) { hs++; sum += (uint32_t)W(P(q[i], 0x18), 0); if (sum > g_max && g_mode == 1) break; }
    *hier = hs;
    return sum;
}

static void serial(uint8_t *t, uint64_t interests, change_fn func, void *data, combine_fn combine)
{
    uint8_t **q = (uint8_t **)P(t, 8);
    uint64_t n = Q(t, 0x18), permanent = Q(t, 0xa90), kept = 0;
    struct access acc[32];
    uint64_t mask[32];
    unsigned k = 0;
    Q(t, 0) &= ~interests;
    for (uint64_t x = 0; x < n; x++) {
        uint8_t *h = q[x];
        uint64_t left = Q(h, 0x38) & ~permanent;
        if (left & interests) {
            uint64_t *m = (uint64_t *)P(h, 0x60);
            int32_t i = 0;
            do {
                uint64_t v = m[i];
                if (v & interests) {
                    m[i] = v & ~interests;
                    acc[k].h = h; acc[k].i = i; mask[k] = v & interests;
                    if (++k == 32) { func(data, 0, acc, mask, 32); k = 0; }
                }
                i = ((int32_t *)P(h, 0x80))[i];
            } while (i != -1);
            left &= ~interests;
            Q(h, 0x38) = left;
        }
        if (left) { W(h, 0x30) = (int32_t)kept; q[kept++] = h; }
        else W(h, 0x30) = -1;
    }
    if (k) func(data, 0, acc, mask, k);
    Q(t, 0x18) = kept;
    if (combine) combine(data);
}

// =verify: ours worked out on copies, then Unity's, then the two compared
struct found { uint8_t *h; int32_t i; uint64_t m; };
static struct { change_fn func; void *data; struct found *f; uint64_t cap, n; } v_real;
static void v_func(void *d, unsigned range, const struct access *a, const uint64_t *m, unsigned n)
{
    (void)d;
    uint64_t at = __atomic_fetch_add(&v_real.n, n, __ATOMIC_ACQ_REL);
    for (unsigned i = 0; i < n && at + i < v_real.cap; i++) v_real.f[at + i] = (struct found){ a[i].h, a[i].i, m[i] };
    v_real.func(v_real.data, range, a, m, n);
}
static int by_place(const void *a, const void *b)
{
    const struct found *x = a, *y = b;
    if (x->h != y->h) return x->h < y->h ? -1 : 1;
    return (x->i > y->i) - (x->i < y->i);
}
static void verified(uint8_t *t, uint64_t interests, change_fn func, void *data, combine_fn combine, void *marker, uint64_t nodes)
{
    uint8_t **q = (uint8_t **)P(t, 8);
    uint64_t n = Q(t, 0x18), permanent = Q(t, 0xa90), first = Q(t, 0) & ~interests, bad = 0, kept = 0, nf = 0;
    uint8_t **hs = malloc((n + 1) * sizeof *hs);
    uint64_t *left = malloc((n + 1) * sizeof *left);
    struct found *ours = malloc((nodes + 1) * sizeof *ours);
    v_real.f = malloc((nodes + 1) * sizeof *v_real.f);
    if (!hs || !left || !ours || !v_real.f) abort();
    for (uint64_t x = 0; x < n; x++) {
        uint8_t *h = hs[x] = q[x];
        left[x] = Q(h, 0x38) & ~permanent;
        if (left[x] & interests) {
            int32_t i = 0;
            do {
                uint64_t v = ((uint64_t *)P(h, 0x60))[i];
                if (v & interests) { if (nf < nodes) ours[nf] = (struct found){ h, i, v & interests }; nf++; }
                i = ((int32_t *)P(h, 0x80))[i];
            } while (i != -1);
            left[x] &= ~interests;
        } else left[x] |= Q(h, 0x38) & permanent;   // (left as it is)
    }
    v_real.func = func; v_real.data = data; v_real.cap = nodes; v_real.n = 0;
    // combine is NULL for the three callers; Unity calls it with the data we pass on
    o_batched(t, interests, v_func, data, combine, marker);
    if (nf > nodes || v_real.n != nf) bad++;
    else {
        qsort(ours, nf, sizeof *ours, by_place); qsort(v_real.f, nf, sizeof *ours, by_place);
        for (uint64_t i = 0; i < nf; i++) if (ours[i].h != v_real.f[i].h || ours[i].i != v_real.f[i].i || ours[i].m != v_real.f[i].m) bad++;
    }
    if (Q(t, 0) != first) bad++;
    for (uint64_t x = 0; x < n; x++) {
        uint8_t *h = hs[x];
        if (Q(h, 0x38) != left[x]) bad++;
        if (left[x] & ~permanent) {
            int32_t at = W(h, 0x30);
            if (at < 0 || (uint64_t)at >= Q(t, 0x18) || ((uint8_t **)P(t, 8))[at] != h) bad++;
            kept++;
        } else if (W(h, 0x30) != -1) bad++;
    }
    if (kept != Q(t, 0x18)) bad++;
    c_checked++;
    if (bad) { c_bad++; if (c_bad <= 10) fprintf(stderr, "[unitychanges] MISMATCH: %llu differences (%llu found by Unity, %llu by ours, queue %llu -> %llu, ours %llu)\n",
                                                 (unsigned long long)bad, (unsigned long long)v_real.n, (unsigned long long)nf, (unsigned long long)n,
                                                 (unsigned long long)Q(t, 0x18), (unsigned long long)kept); }
    free(hs); free(left); free(ours); free(v_real.f);
}

static void batched_hook(uint8_t *t, uint64_t interests, change_fn func, void *data, combine_fn combine, void *marker)
{
    if (!(Q(t, 0) & interests) || !Q(t, 0x18)) { if (combine) combine(data); return; }      // Unity's own early end
    uintptr_t f = (uintptr_t)func;
    if (f != g_fn[0] && f != g_fn[1] && f != g_fn[2]) { o_batched(t, interests, func, data, combine, marker); return; }
    uint64_t hier, nodes = nodes_of(t, interests, &hier);
    c_calls++;
    if (g_mode != 1) { c_queued += Q(t, 0x18); c_hier += hier; c_nodes += nodes; }
    if (nodes > g_max) { c_long++; o_batched(t, interests, func, data, combine, marker); return; }
    c_short++;
    if (g_mode == 1) serial(t, interests, func, data, combine);
    else if (g_mode == 2) verified(t, interests, func, data, combine, marker, nodes);
    else o_batched(t, interests, func, data, combine, marker);
}
#endif

#if defined(__aarch64__) && !defined(UNITYCHANGES_TEST)
enum { R_BATCHED, R_JOB, R_GET, R_MULTI, R_CHECK, NROWS };
static const struct uh_row g_rows[NROWS] = {
    { "2017.4.40f1 arm64-v8a", "TransformChangeDispatch::GetAndClearChangedAsBatchedJobs_Internal", 0x901e08, 0x3a0, 'x', 0x8e6060e756a4a31full },
    { "2017.4.40f1 arm64-v8a", "BatchJob(BatchJobDataSingle*)", 0x9021a8, 0x190, 'x', 0xb56cdd2912e84c23ull },
    { "2017.4.40f1 arm64-v8a", "TransformChangeDispatch::GetAndClearChangedTransforms", 0x8f7d30, 0xdc, 'x', 0x247070e3f5e201c5ull },
    { "2017.4.40f1 arm64-v8a", "TransformChangeDispatch::GetAndClearChangedTransformsForMultipleSystems", 0x9028f8, 0xfc, 'x', 0xf40c7512ea4ff840ull },
    { "2017.4.40f1 arm64-v8a", "TransformChangeDispatch::CheckAndClearChangedForMultipleSystems", 0x902338, 0x58, 'x', 0x969d09bf08720812ull },
};
static int g_match;

void unitychanges_on_load(uintptr_t base, size_t size)
{
    const char *v = getenv("UA_CHANGES"), *m = getenv("UA_CHANGES_MAX");
    int asked = v && *v;
    g_mode = !asked ? 1 : !strcmp(v, "0") ? 0 : !strcmp(v, "verify") ? 2 : !strcmp(v, "stats") ? 3 : 1;
    if (m && *m) g_max = strtoull(m, NULL, 10);
    if (!g_mode) return;
    g_match = 1;
    for (int i = 0; i < NROWS; i++) if (!unityhooks_matches(&g_rows[i], base, size)) g_match = 0;
    if (!g_match && asked) fprintf(stderr, "[unitychanges] UA_CHANGES: this libunity.so is not one whose transform changes were read; left as Unity's\n");
}

void unitychanges_on_load_patch(uintptr_t base, size_t size)
{
    (void)size;
    if (!g_mode || !g_match) return;
    g_fn[0] = base + 0x9028c0; g_fn[1] = base + 0x9029f4; g_fn[2] = base + 0x90237c;
    if (unityhooks_hook(base + g_rows[R_BATCHED].off, 'x', (void *)batched_hook, (void **)&o_batched) != 0) {
        fprintf(stderr, "[unitychanges] UA_CHANGES: hook failed; left as Unity's\n");
        g_mode = 0;
        return;
    }
    fprintf(stderr, "[unitychanges] short lists of changed transforms collected without jobs%s (libunity %s)\n",
            g_mode == 2 ? " (UA_CHANGES=verify: compared only)" : g_mode == 3 ? " (UA_CHANGES=stats: counted only)" : "", g_rows[0].unity);
}

void unitychanges_frame(void)
{
    static unsigned long frames;
    if (g_mode < 2 || !g_match || ++frames % 600) return;
    fprintf(stderr, "[unitychanges] a frame: %.1f lists (%.1f short), %.1f hierarchies queued, %.1f of them asked for, %.1f transforms; %llu compared so far, %llu different\n",
            c_calls / 600.0, c_short / 600.0, c_queued / 600.0, c_hier / 600.0, c_nodes / 600.0, (unsigned long long)c_checked, (unsigned long long)c_bad);
    c_calls = c_short = c_long = c_queued = c_hier = c_nodes = 0;
}
#elif !defined(UNITYCHANGES_TEST)
void unitychanges_on_load(uintptr_t base, size_t size) { (void)base; (void)size; }
void unitychanges_on_load_patch(uintptr_t base, size_t size) { (void)base; (void)size; }
void unitychanges_frame(void) {}
#endif
