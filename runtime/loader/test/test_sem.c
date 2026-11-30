// Bionic-layout semaphores from bionic_compat_table(): zeroed word = value 0, post/wait across
// threads, trywait, timedwait timeout. Build and run: ../build.sh test.
#include "../so_loader.h"
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sched.h>
#include <stdlib.h>
#include <unistd.h>

static int (*s_init)(void *, int, unsigned), (*s_post)(void *), (*s_wait)(void *), (*s_try)(void *),
           (*s_timed)(void *, const struct timespec *), (*s_get)(void *, int *);
static void *find(const char *n)
{
    for (const so_shim *s = bionic_compat_table(); s->name; s++) if (!strcmp(s->name, n)) return s->fn;
    return NULL;
}
static uint32_t sem;          /* never sem_init'ed: zeroed, like Mono's */
static int got;
static void *consumer(void *a) { (void)a; for (int i = 0; i < 100000; i++) { s_wait(&sem); __atomic_add_fetch(&got, 1, __ATOMIC_SEQ_CST); } return NULL; }
/* Unity 2017.4's job queue pattern (UA_SEM_WAKE: one sleeper woken a post): three workers sleep on one
 * semaphore, the main thread releases 1 - 3 at a time, sometimes after they went to sleep, sometimes while they
 * still run; every token must be taken (a lost wakeup leaves one in the word while workers sleep: the wait for
 * them times out). Mixed with sem_trywait and sem_timedwait takers. */
#define BURST_TOKENS 300000
static uint32_t bsem[4];      /* 16 bytes, as bionic's arm64 sem_t */
static int bgot;
static void *bworker(void *a)
{
    long k = (long)a; unsigned n = 0;
    for (;;) {
        if (k == 2 && (++n & 7) == 0) { if (s_try(bsem) != 0) { sched_yield(); continue; } }
        else if (k == 1 && (n++ & 3) == 0) {
            struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 2000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
            if (s_timed(bsem, &ts) != 0) continue;
        } else s_wait(bsem);
        if (__atomic_add_fetch(&bgot, 1, __ATOMIC_SEQ_CST) > BURST_TOKENS) return NULL;
    }
}
void bionic_sem_wake_stats(unsigned long long *, unsigned long long *, unsigned long long *);
static double tnow(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(void)
{
    s_init = find("sem_init"); s_post = find("sem_post"); s_wait = find("sem_wait");
    s_try = find("sem_trywait"); s_timed = find("sem_timedwait"); s_get = find("sem_getvalue");
    int v = -5, fail = 0;
    s_get(&sem, &v); if (v != 0) { printf("FAIL zero value %d\n", v); fail++; }
    if (s_try(&sem) != -1 || errno != EAGAIN) { printf("FAIL trywait on 0\n"); fail++; }
    pthread_t t[2];
    pthread_create(&t[0], NULL, consumer, NULL); pthread_create(&t[1], NULL, consumer, NULL);
    for (int i = 0; i < 200000; i++) s_post(&sem);
    pthread_join(t[0], NULL); pthread_join(t[1], NULL);
    if (got != 200000) { printf("FAIL got %d\n", got); fail++; }
    s_get(&sem, &v); if (v != 0) { printf("FAIL value after %d\n", v); fail++; }
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 50000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
    if (s_timed(&sem, &ts) != -1 || errno != ETIMEDOUT) { printf("FAIL timedwait timeout\n"); fail++; }
    s_init(&sem, 0, 3); s_get(&sem, &v); if (v != 3 || s_timed(&sem, &ts) != 0) { printf("FAIL init 3\n"); fail++; }
    s_init(bsem, 0, 0);
    pthread_t b[3];
    for (long i = 0; i < 3; i++) pthread_create(&b[i], NULL, bworker, (void *)i);
    unsigned r = 12345; int posted = 0;
    while (posted < BURST_TOKENS) {
        r = r * 1103515245 + 12345;
        int n = 1 + (int)((r >> 16) % 3);
        for (int i = 0; i < n && posted < BURST_TOKENS; i++, posted++) s_post(bsem);
        if (((r >> 8) & 15) == 0) usleep(30); else if (((r >> 8) & 3) == 0) sched_yield();
    }
    double t0 = tnow();
    while (__atomic_load_n(&bgot, __ATOMIC_SEQ_CST) < BURST_TOKENS && tnow() - t0 < 10) usleep(1000);
    int left = __atomic_load_n(&bgot, __ATOMIC_SEQ_CST);
    if (left < BURST_TOKENS) { s_get(bsem, &v); printf("FAIL bursts: %d of %d tokens taken after 10 s, %d left in the word (a lost wakeup)\n", left, BURST_TOKENS, v); fail++; }
    for (int i = 0; i < 3; i++) s_post(bsem);
    for (int i = 0; i < 3; i++) pthread_join(b[i], NULL);
    unsigned long long w1, lost, tmo; bionic_sem_wake_stats(&w1, &lost, &tmo);
    if (lost) { printf("FAIL check: %llu lost wakeups\n", lost); fail++; }
    printf("sem (UA_SEM_WAKE=%s): %llu single wakes, check timeouts %llu, lost %llu\n", getenv("UA_SEM_WAKE") ? getenv("UA_SEM_WAKE") : "unset", w1, tmo, lost);
    printf(fail ? "sem: %d FAILED\n" : "sem: ok\n", fail);
    return fail != 0;
}
