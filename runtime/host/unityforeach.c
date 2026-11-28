// unityforeach.c: Unity 2017.4's animation for-each jobs in batches (UA_JOB_BATCH; docs/runtime.md, docs/profiling.md
// "Cuphead 64-bit: what the main thread's job waits are").
//
//   UA_JOB_BATCH=<k>         the animation's ScheduleJobForEachInternal groups of more than <k> elements scheduled as
//                            <k> jobs of contiguous elements each (default off; e.g. 4 = the three workers + UnityMain)
//   UA_JOB_BATCH_CHECK=1     each element's index is counted when it runs: every element of every batched group must
//                            run exactly once (`[unityforeach] ... elements ran twice / not at all` every 600 frames)
//   UA_JOB_BATCH_STATS=1     groups and elements a frame, by caller
//
// What Unity does (2017.4.40f1 arm64-v8a, read): ScheduleJobForEachInternal(fence, func, data, n, combine, priority)
// waits for the fence's previous group, then JobQueue::ScheduleJobsForEach makes a group of n jobs, job i calling
// func(data, i), and wakes the workers; combine(data), when given, runs after the n. Animator::UpdateAvatars (its
// prepare / animation / root motion / retarget / IK steps: one element an AnimatorJob, 96 bytes, of its own Animator),
// Animator::WriteLoop (one element a list of AnimatorJobs) and DirectorManager::ExecutePrepareFrames (one element a
// PrepareFrameJob, its own graphs) call it and wait for the group at once. Unity runs the n jobs in any order on any of
// its threads at once (each worker and UnityMain take whichever is next), so an element's job cannot depend on another's
// running before, after or beside it; a schedule where one thread runs elements i..j one after another in index order
// is one of the schedules Unity itself makes (UnityMain draining the group alone, as it mostly does here).
// Ours: for those three callers only (by the return address), a group of n > k elements is scheduled as k jobs (Unity's
// own ScheduleJobsForEach, the same fence, priority and wake), job j calling func(data, i) for the j-th contiguous
// range of indices, every index once, unchanged; the combine step calls Unity's combine (when there is one) and frees
// the batch's record. Fewer jobs to create, push, pop and wake for; the same calls on the same data.
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unityforeach.h"
#include "unityhooks.h"

enum { ISA_A64 = 'x' };
#define row uh_row

#if defined(__aarch64__)
enum { R_SJFEI, R_UPDAV, R_WRITELOOP, R_PREPFRAMES, NROWS };
static const struct row g_rows[NROWS] = {
    { "2017.4.40f1 arm64-v8a", "ScheduleJobForEachInternal", 0x6efb00, 0x94, ISA_A64, 0x7432202a672a0047ull },
    { "2017.4.40f1 arm64-v8a", "Animator::UpdateAvatars", 0x3e0300, 0x654, ISA_A64, 0xf2d055b04d3fad31ull },
    { "2017.4.40f1 arm64-v8a", "Animator::WriteLoop", 0x3e14d4, 0x54, ISA_A64, 0x92d6d11e2e4374c0ull },
    { "2017.4.40f1 arm64-v8a", "DirectorManager::ExecutePrepareFrames", 0x504a0c, 0x24c, ISA_A64, 0x9fdd8d42324456c5ull },
};

typedef void (*elem_fn)(void *, unsigned);
typedef void (*comb_fn)(void *);
static void (*o_sjfei)(void *, elem_fn, void *, int, comb_fn, int);
static int g_k, g_check, g_stats;
static uintptr_t g_lo[3], g_hi[3];

struct batch { elem_fn fn; void *data; comb_fn comb; unsigned n, chunk; uint32_t *ran; };
static uint64_t c_groups[3], c_elems[3], c_batched, c_twice, c_missed;

static void batch_job(void *p, unsigned j)
{
    struct batch *b = p;
    unsigned lo = j * b->chunk, hi = lo + b->chunk;
    if (hi > b->n) hi = b->n;
    for (unsigned i = lo; i < hi; i++) {
        if (b->ran) __atomic_add_fetch(&b->ran[i], 1, __ATOMIC_RELAXED);
        b->fn(b->data, i);
    }
}

static void batch_combine(void *p)
{
    struct batch *b = p;
    if (b->comb) b->comb(b->data);
    if (b->ran) {
        for (unsigned i = 0; i < b->n; i++) {
            if (b->ran[i] > 1) __atomic_add_fetch(&c_twice, 1, __ATOMIC_RELAXED);
            if (!b->ran[i]) __atomic_add_fetch(&c_missed, 1, __ATOMIC_RELAXED);
        }
        free(b->ran);
    }
    free(b);
}

static void sjfei_hook(void *fence, elem_fn fn, void *data, int n, comb_fn comb, int prio)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0);
    int who = -1;
    for (int i = 0; i < 3; i++) if (lr >= g_lo[i] && lr < g_hi[i]) who = i;
    if (who < 0) { o_sjfei(fence, fn, data, n, comb, prio); return; }
    if (g_stats) { __atomic_add_fetch(&c_groups[who], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&c_elems[who], (uint64_t)(n > 0 ? n : 0), __ATOMIC_RELAXED); }
    struct batch *b;
    if (g_k <= 0 || n <= g_k || !(b = malloc(sizeof *b))) { o_sjfei(fence, fn, data, n, comb, prio); return; }
    b->fn = fn; b->data = data; b->comb = comb; b->n = (unsigned)n;
    b->chunk = ((unsigned)n + (unsigned)g_k - 1) / (unsigned)g_k;
    b->ran = g_check ? calloc((size_t)n, sizeof *b->ran) : NULL;
    unsigned jobs = ((unsigned)n + b->chunk - 1) / b->chunk;
    __atomic_add_fetch(&c_batched, 1, __ATOMIC_RELAXED);
    o_sjfei(fence, batch_job, b, (int)jobs, batch_combine, prio);
}

void unityforeach_on_load(uintptr_t base, size_t size)
{
    const char *v = getenv("UA_JOB_BATCH"), *c = getenv("UA_JOB_BATCH_CHECK"), *s = getenv("UA_JOB_BATCH_STATS");
    g_k = v && *v ? atoi(v) : 0;
    g_check = c && *c && strcmp(c, "0");
    g_stats = s && *s && strcmp(s, "0");
    if (g_k <= 0 && !g_stats) return;
    for (int i = 0; i < NROWS; i++)
        if (!unityhooks_matches(&g_rows[i], base, size)) {
            fprintf(stderr, "[unityforeach] UA_JOB_BATCH: this libunity.so is not one whose job scheduling was read; left as Unity's\n");
            g_k = 0; g_stats = 0;
            return;
        }
    for (int i = 0; i < 3; i++) { g_lo[i] = base + g_rows[R_UPDAV + i].off; g_hi[i] = g_lo[i] + g_rows[R_UPDAV + i].size; }
    if (unityhooks_hook(base + g_rows[R_SJFEI].off, ISA_A64, (void *)sjfei_hook, (void **)&o_sjfei) != 0) {
        fprintf(stderr, "[unityforeach] UA_JOB_BATCH: hook failed; left as Unity's\n");
        g_k = 0; g_stats = 0;
        return;
    }
    fprintf(stderr, "[unityforeach] UA_JOB_BATCH=%d%s: the animation's for-each groups in batches (libunity %s)\n", g_k,
            g_check ? " (each element counted)" : "", g_rows[0].unity);
}

void unityforeach_frame(void)
{
    static unsigned long frames;
    if (g_k <= 0 && !g_stats) return;
    if (++frames % 600) return;
    fprintf(stderr, "[unityforeach] a frame: UpdateAvatars %.1f groups %.1f elements, WriteLoop %.1f / %.1f, PrepareFrames %.1f / %.1f; "
            "%llu groups batched so far, %llu elements ran twice, %llu not at all\n",
            c_groups[0] / 600.0, c_elems[0] / 600.0, c_groups[1] / 600.0, c_elems[1] / 600.0, c_groups[2] / 600.0, c_elems[2] / 600.0,
            (unsigned long long)c_batched, (unsigned long long)c_twice, (unsigned long long)c_missed);
    memset(c_groups, 0, sizeof c_groups); memset(c_elems, 0, sizeof c_elems);
}
#else
void unityforeach_on_load(uintptr_t base, size_t size) { (void)base; (void)size; }
void unityforeach_frame(void) {}
#endif
