// futex.c's unit test: the syscall wrapper the Android libraries get, used the way Unity's Baselib
// uses futexes (a word, FUTEX_WAIT_PRIVATE while it holds a value, FUTEX_WAKE_PRIVATE after a store),
// with and without UA_FUTEX_SPIN: no wake-up may be lost (each scenario must finish; an alarm ends
// a hang), and a wake with nobody asleep in the kernel makes no system call.
//   test_futex <spin us> [stats s] [skip] [stress <seconds>]
// stress (UA_FUTEX_SKIP's proof): 8 consumers and 4 producers on 4 counting words, waits untimed and timed (1 ms)
// at random, SIGUSR1 to random consumers of words 2-3 every ~200 us (EINTR), for <seconds>; a lost wake-up is a token left in a
// word while its consumers sleep untimed: progress is watched every 50 ms and 3 s without any while tokens wait is a
// FAIL. Before it, a store-buffering litmus test of the fences the skip relies on (1,000,000 rounds).
#define _GNU_SOURCE
#include <errno.h>
#include <linux/futex.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include "../futex.h"

static long (*sc)(long, ...);

static void wait_while(atomic_int *w, int v) { sc(SYS_futex, w, FUTEX_WAIT_PRIVATE, v, NULL, 0, 0); }

// --- stress: words used as Baselib's semaphores, every wait and wake through the wrapper
#define SW 4
#define SC 8
#define SP 4
static atomic_int sw_word[SW];
static atomic_long sw_taken, sw_made, sw_wtaken[SW];
static atomic_int sw_stop;
static pthread_t sw_cons[SC];
static void sw_usr1(int s) { (void)s; }
static void *sw_consumer(void *arg)
{
    unsigned seed = (unsigned)(intptr_t)arg * 2654435761u + 1;
    // words 0 and 1: one consumer each (a skipped wake there leaves its only sleeper asleep); 2 and 3: three each
    int k = (intptr_t)arg < 2 ? (int)(intptr_t)arg : 2 + (int)((intptr_t)arg % 2);
    atomic_int *w = &sw_word[k];
    while (!atomic_load(&sw_stop)) {
        int v = atomic_load(w);
        if (v > 0) { if (atomic_compare_exchange_weak(w, &v, v - 1)) { atomic_fetch_add(&sw_taken, 1); atomic_fetch_add(&sw_wtaken[k], 1); } continue; }
        // (words 0 and 1: untimed waits only, so a lost wake-up there cannot be hidden by a timed one)
        if (k >= 2 && rand_r(&seed) % 4 == 0) {
            struct timespec t = { 0, 1000000 };
            sc(SYS_futex, w, FUTEX_WAIT_PRIVATE, 0, &t, 0, 0);
        } else sc(SYS_futex, w, FUTEX_WAIT_PRIVATE, 0, NULL, 0, 0);
    }
    return NULL;
}
static void *sw_producer(void *arg)
{
    unsigned seed = (unsigned)(intptr_t)arg * 977u + 7;
    while (!atomic_load(&sw_stop)) {
        atomic_int *w = &sw_word[rand_r(&seed) % SW];
        int n = 1 + rand_r(&seed) % 3;
        for (int k = 0; k < n; k++) { atomic_fetch_add(w, 1); atomic_fetch_add(&sw_made, 1); sc(SYS_futex, w, FUTEX_WAKE_PRIVATE, 1, NULL, 0, 0); }
        // keep the words near 0 so the consumers sleep a lot: wait while this word still has tokens (bounded)
        for (int k = 0; k < 2000 && atomic_load(w) > 2; k++) sched_yield();
        if (rand_r(&seed) % 8 == 0) { struct timespec d = { 0, (rand_r(&seed) % 300) * 1000 }; nanosleep(&d, NULL); }
    }
    return NULL;
}
static void *sw_signaler(void *arg)
{
    (void)arg;
    unsigned seed = 12345;
    while (!atomic_load(&sw_stop)) {
        // (the consumers of words 2 and 3 only: a signal ends a wait, which would hide a lost wake-up on 0 and 1)
        pthread_kill(sw_cons[2 + rand_r(&seed) % (SC - 2)], SIGUSR1);
        struct timespec d = { 0, 200000 };
        nanosleep(&d, NULL);
    }
    return NULL;
}
// the fences the skip relies on, as a litmus test: W stores the word, fences, reads the count; T raises the count,
// fences, reads the word; "both read the old value" must never happen
static atomic_int lt_word, lt_count, lt_go, lt_done;
static int lt_w_saw, lt_t_saw;
static void *lt_waker(void *a)
{
    (void)a;
    for (int i = 1; i <= 1000000; i++) {
        while (atomic_load_explicit(&lt_go, memory_order_acquire) != i) ;
        atomic_store_explicit(&lt_word, i, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        lt_w_saw = atomic_load_explicit(&lt_count, memory_order_relaxed);
        atomic_fetch_add_explicit(&lt_done, 1, memory_order_release);
    }
    return NULL;
}
static long litmus(void)
{
    pthread_t t;
    long bad = 0;
    pthread_create(&t, NULL, lt_waker, NULL);
    for (int i = 1; i <= 1000000; i++) {
        atomic_store(&lt_count, 0);
        atomic_store(&lt_done, 0);
        atomic_store_explicit(&lt_go, i, memory_order_release);
        atomic_fetch_add_explicit(&lt_count, 1, memory_order_seq_cst);   // the waiter's count
        atomic_thread_fence(memory_order_seq_cst);
        lt_t_saw = atomic_load_explicit(&lt_word, memory_order_relaxed);
        while (!atomic_load_explicit(&lt_done, memory_order_acquire)) ;
        if (lt_w_saw == 0 && lt_t_saw != i) bad++;                       // both missed: a lost wake-up
    }
    pthread_join(t, NULL);
    return bad;
}
static int stress(int secs)
{
    long bad = litmus();
    printf("litmus: 1000000 store-buffering rounds, %ld with both sides missing the other's store\n", bad);
    if (bad) { printf("FAIL: litmus\n"); return 1; }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = sw_usr1;                 // (no SA_RESTART: waits return EINTR)
    sigaction(SIGUSR1, &sa, NULL);
    alarm(0);
    pthread_t pr[SP], sg;
    for (intptr_t i = 0; i < SC; i++) pthread_create(&sw_cons[i], NULL, sw_consumer, (void *)i);
    for (intptr_t i = 0; i < SP; i++) pthread_create(&pr[i], NULL, sw_producer, (void *)i);
    pthread_create(&sg, NULL, sw_signaler, NULL);
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    long last[SW]; double still[SW]; int fail = 0, ticks = 0;
    for (int k = 0; k < SW; k++) { last[k] = -1; still[k] = 0; }
    for (;;) {
        struct timespec d = { 0, 50000000 }, n;
        nanosleep(&d, NULL);
        clock_gettime(CLOCK_MONOTONIC, &n);
        double el = (n.tv_sec - t0.tv_sec) + (n.tv_nsec - t0.tv_nsec) / 1e9;
        long tk = atomic_load(&sw_taken);
        for (int k = 0; k < SW; k++) {
            long wk = atomic_load(&sw_wtaken[k]);
            if (wk == last[k] && atomic_load(&sw_word[k]) > 0) still[k] += 0.05; else still[k] = 0;
            last[k] = wk;
            if (still[k] >= 3.0) { printf("FAIL: word %d: a token waited 3 s while its consumers slept (lost wake-up) at %.0f s\n", k, el); fail = 1; }
        }
        if (fail) { fflush(stdout); _exit(1); }   // (a consumer that lost its wake-up would hang the joins)
        if (++ticks % 200 == 0) { printf("stress: %.0f s, %ld made, %ld taken\n", el, atomic_load(&sw_made), tk); fflush(stdout); }
        if (el >= secs) break;
    }
    atomic_store(&sw_stop, 1);
    // (the shutdown's wakes bypass the wrapper)
    for (int k = 0; k < SW; k++) { atomic_fetch_add(&sw_word[k], 1 << 20); syscall(SYS_futex, &sw_word[k], FUTEX_WAKE_PRIVATE, 1 << 30, NULL, 0, 0); }
    for (int i = 0; i < SC; i++) pthread_join(sw_cons[i], NULL);
    for (int i = 0; i < SP; i++) pthread_join(pr[i], NULL);
    pthread_join(sg, NULL);
    if (fail) return 1;
    printf("stress: %d s, %ld tokens made, %ld taken, no stall\nPASS (stress)\n", secs, atomic_load(&sw_made), atomic_load(&sw_taken));
    return 0;
}
static void wake(atomic_int *w, int n) { sc(SYS_futex, w, FUTEX_WAKE_PRIVATE, n, NULL, 0, 0); }

// 1. ping-pong: two threads hand a turn back and forth, each sleeping on its own word
#define ROUNDS 20000
static atomic_int turn[2];
static void *pong(void *arg)
{
    int me = (int)(intptr_t)arg, other = !me;
    for (int i = 0; i < ROUNDS; i++) {
        while (!atomic_load(&turn[me])) wait_while(&turn[me], 0);
        atomic_store(&turn[me], 0);
        atomic_store(&turn[other], 1);
        wake(&turn[other], 1);
    }
    return NULL;
}

// 2. a counting semaphore, as Baselib's: producers add and wake one, consumers take or sleep at 0
#define ITEMS 40000
#define NP 3
#define NC 3
static atomic_int sem, taken, produced;
static void *producer(void *arg)
{
    unsigned seed = (unsigned)(intptr_t)arg;
    for (int i = 0; i < ITEMS / NP; i++) {
        atomic_fetch_add(&sem, 1);
        atomic_fetch_add(&produced, 1);
        wake(&sem, 1);
        if (rand_r(&seed) % 64 == 0) { struct timespec d = { 0, (rand_r(&seed) % 200) * 1000 }; nanosleep(&d, NULL); }
    }
    return NULL;
}
static void *consumer(void *arg)
{
    (void)arg;
    for (;;) {
        int v = atomic_load(&sem);
        if (v > 0) {
            if (atomic_compare_exchange_weak(&sem, &v, v - 1)) {
                if (atomic_fetch_add(&taken, 1) + 1 >= (ITEMS / NP) * NP) {
                    // the last item: let the other consumers out
                    atomic_store(&sem, -1000000);
                    wake(&sem, 1 << 30);
                    return NULL;
                }
            }
            continue;
        }
        if (v < 0) return NULL;
        wait_while(&sem, 0);
    }
}

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void on_alarm(int s) { (void)s; static const char m[] = "FAIL: a scenario hung (lost wake-up)\n"; (void)!write(2, m, sizeof m - 1); _exit(1); }

int main(int argc, char **argv)
{
    char spin[16];
    snprintf(spin, sizeof spin, "%d", argc > 1 ? atoi(argv[1]) : 0);
    setenv("UA_FUTEX_SPIN", spin, 1);
    setenv("UA_FUTEX_STATS", argc > 2 ? argv[2] : "1", 1);
    if (argc > 3 && !strcmp(argv[3], "skip")) setenv("UA_FUTEX_SKIP", "1", 1);   // UA_FUTEX_SKIP: empty wakes left out
    const so_shim *t = futex_table();
    if (!t[0].name || strcmp(t[0].name, "syscall")) {
        // a kernel that does not let user space read the generic timer: futex.c stays off there
        printf("SKIP: no wrapper (the ARM timer is not readable here; run this on the handheld)\n");
        return 0;
    }
    sc = (long (*)(long, ...))t[0].fn;
    signal(SIGALRM, on_alarm);
    alarm(120);
    if (argc > 5 && !strcmp(argv[4], "stress")) return stress(atoi(argv[5]));

    // a wake with nobody waiting: with the spin it makes no system call (returns 0 either way)
    atomic_int lone = 0;
    long r = sc(SYS_futex, &lone, FUTEX_WAKE_PRIVATE, 1, NULL, 0, 0);
    if (r != 0) { printf("FAIL: lone wake returned %ld\n", r); return 1; }
    // a wait on a value the word does not hold returns at once (EAGAIN)
    r = sc(SYS_futex, &lone, FUTEX_WAIT_PRIVATE, 5, NULL, 0, 0);
    if (r != -1 || errno != EAGAIN) { printf("FAIL: wait on a changed word: %ld errno %d\n", r, errno); return 1; }
    // other system calls pass through
    if (sc(SYS_getpid) != getpid()) { printf("FAIL: getpid through the wrapper\n"); return 1; }

    double t0 = now();
    pthread_t a, b;
    atomic_store(&turn[0], 1);
    pthread_create(&a, NULL, pong, (void *)0);
    pthread_create(&b, NULL, pong, (void *)1);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    double t1 = now();
    printf("ping-pong: %d rounds in %.3f s (%.1f us a hand-over)\n", ROUNDS, t1 - t0, (t1 - t0) * 1e6 / ROUNDS / 2);

    pthread_t p[NP], c[NC];
    for (int i = 0; i < NC; i++) pthread_create(&c[i], NULL, consumer, NULL);
    for (int i = 0; i < NP; i++) pthread_create(&p[i], NULL, producer, (void *)(intptr_t)(i + 1));
    for (int i = 0; i < NP; i++) pthread_join(p[i], NULL);
    for (int i = 0; i < NC; i++) pthread_join(c[i], NULL);
    double t2 = now();
    int want = (ITEMS / NP) * NP;
    if (atomic_load(&taken) != want || atomic_load(&produced) != want) {
        printf("FAIL: semaphore: %d produced, %d taken, %d wanted\n", atomic_load(&produced), atomic_load(&taken), want);
        return 1;
    }
    printf("semaphore: %d items through %d producers and %d consumers in %.3f s\n", want, NP, NC, t2 - t1);
    printf("PASS (UA_FUTEX_SPIN=%s%s)\n", spin, getenv("UA_FUTEX_SKIP") ? ", UA_FUTEX_SKIP=1" : "");
    return 0;
}
