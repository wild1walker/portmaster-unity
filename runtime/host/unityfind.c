// unityfind.c: Unity 2017.4's Object.FindObjectsOfType without sorting every script in the game (UA_FIND;
// docs/runtime.md, docs/profiling.md "Blasphemous: a search of the scene for one script").
//
//   UA_FIND=1        the objects that cannot be in the answer are left out before the list is sorted (=0 off)
//   UA_FIND=verify   every search is made twice, ours and Unity's, and the two managed arrays compared (and timed)
//
// What Unity does (2017.4.40f1 arm64-v8a, read): Scripting::FindObjectsOfType(System.Type, mode) (FindObjectOfType too)
// has Object::FindObjectsOfType(Unity::Type, list, sorted) walk Object::ms_IDToPointer, the hash map of every object there is
// (slots of 24 bytes: hash, id, Object* at +0x10; a hash of 0xfffffffe or more: an empty slot), and list the ones of
// the native type, which for a script is MonoBehaviour: every script component and ScriptableObject in memory. It sorts them by
// instance id and only then, for each: left out when the object is an asset (+0xc bit 15; not in mode 2) or not active
// (mode 1), or when the class of its managed object is not the one asked for or derived from it. Thousands sorted for one.
//
// Ours: the same walk (a slot's object fetched a few slots ahead: the walk's cost is its cache misses), in which an object
// that has a managed object already is asked for its class, and is not listed when Unity would leave it out for that; assets are not
// listed when the mode leaves them out. Then the sort, and Unity's own loop over what is left: it decides about everything listed, so
// objects without a managed object yet, activity and hidden types are Unity's as before. Ids are unique: the order is the same.
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "unityfind.h"
#include "unityhooks.h"

#if defined(__aarch64__) || defined(UNITYFIND_TEST)
#define P(p, o) (*(uint8_t **)((uint8_t *)(p) + (o)))
#define Q(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define U(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))

typedef void *(*find_fn)(void *systype, int mode);
typedef void (*list_fn)(const uint8_t *type, uint8_t *list, int sorted);
static find_fn o_find;
static list_fn o_list;
static struct {
    void *(*class_of_type)(void *);             // scripting_class_from_systemtypeinstance
    void *(*class_of)(void *);                  // scripting_object_get_class
    int (*subclass)(void *, void *);            // scripting_class_is_subclass_of
    void (*push)(uint8_t *, uint8_t **);        // dynamic_array<Object*>::push_back
    void *(**target)(uint64_t);                 // the GC handle's object
    uint8_t **map;                              // Object::ms_IDToPointer
    const uint8_t *monob;                       // MonoBehaviour's Unity::Type
} u;
static int g_mode;                              // 1 on, 2 verify
static __thread struct { void *klass; int mode, on; } t_ask;
static uint64_t c_calls, c_bad, c_seen, c_listed;
static double c_ours, c_unity;

static int by_id(const void *a, const void *b)
{
    int32_t x = (int32_t)U(*(uint8_t *const *)a, 8), y = (int32_t)U(*(uint8_t *const *)b, 8);
    return (x > y) - (x < y);
}

// the managed object it has (ScriptingWrapperFor's first half; the second makes one), or NULL
static void *managed(uint8_t *o)
{
    if (U(o, 0x20) == 2) return P(o, 0x28);
    uint64_t h = Q(o, 0x18);
    return h == ~0ull ? NULL : (*u.target)(h);
}

static void list_hook(const uint8_t *type, uint8_t *list, int sorted)
{
    if (!t_ask.on || !type || !(sorted & 1) || Q(list, 0x10)) { o_list(type, list, sorted); return; }
    t_ask.on = 0;
    void *want = t_ask.klass, *yes = NULL, *no[8] = { 0 };
    int all = t_ask.mode == 2;
    uint8_t *map = *u.map;
    uint32_t first = U(type, 0x30), count = U(type, 0x34), mfirst = U(u.monob, 0x30), mcount = U(u.monob, 0x34);
    uint8_t *s = P(map, 0), *end = s + (uint64_t)U(map, 8) * 3 + 0x18;
    for (; s < end; s += 0x18) {
        uint8_t *a = s + 0x18 * 10;
        if (a < end && U(a, 0) < 0xfffffffeu) __builtin_prefetch(P(a, 0x10));
        if (U(s, 0) >= 0xfffffffeu) continue;
        uint8_t *o = P(s, 0x10);
        uint32_t f = U(o, 0xc), ty = f >> 21;
        if (ty - first >= count) continue;
        c_seen++;
        if (!all && (f & 0x8000)) continue;
        void *m;
        if (ty - mfirst < mcount && (m = managed(o))) {
            void *k = u.class_of(m);
            if (k != yes) {
                unsigned at = ((uintptr_t)k >> 5) & 7;
                if (k == no[at]) continue;
                if (!(u.subclass(k, want) & 1)) { no[at] = k; continue; }
                yes = k;
            }
        }
        u.push(list, &o);
    }
    c_listed += Q(list, 0x10);
    if (Q(list, 0x10) > 1) qsort(P(list, 0), Q(list, 0x10), 8, by_id);
}

static void *ours(void *systype, int mode)
{
    t_ask.klass = systype ? u.class_of_type(systype) : NULL;
    t_ask.mode = mode;
    t_ask.on = t_ask.klass != NULL;
    void *r = o_find(systype, mode);
    t_ask.on = 0;
    return r;
}

static double ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

static void *find_hook(void *systype, int mode)
{
    c_calls++;
    if (g_mode == 1) return ours(systype, mode);
    // (whichever is second finds the objects in the CPU's cache: the order alternates)
    void *a, *b;
    double t0 = ms(), t1, t2;
    if (c_calls & 1) { a = ours(systype, mode); t1 = ms(); b = o_find(systype, mode); t2 = ms(); c_ours += t1 - t0; c_unity += t2 - t1; }
    else { b = o_find(systype, mode); t1 = ms(); a = ours(systype, mode); t2 = ms(); c_unity += t1 - t0; c_ours += t2 - t1; }
    // a managed array: its class at +0, the length at +0x18, the elements from +0x20
    int bad = !a != !b;
    if (a && b) bad = P(a, 0) != P(b, 0) || Q(a, 0x18) != Q(b, 0x18) || memcmp((uint8_t *)a + 0x20, (uint8_t *)b + 0x20, Q(a, 0x18) * 8);
    if (bad && ++c_bad <= 10)
        fprintf(stderr, "[unityfind] MISMATCH: %llu objects by Unity, %llu by ours, mode %d\n", b ? (unsigned long long)Q(b, 0x18) : 0ull,
                a ? (unsigned long long)Q(a, 0x18) : 0ull, mode);
    return b;
}
#endif

#if defined(__aarch64__) && !defined(UNITYFIND_TEST)
enum { R_FIND, R_LIST, R_WRAP, R_CLASS, R_SUB, R_PUSH, R_FROM, NROWS };
static const struct uh_row g_rows[NROWS] = {
    { "2017.4.40f1 arm64-v8a", "Scripting::FindObjectsOfType", 0x880d94, 0x37c, 'x', 0x7fa598a24829d908ull },
    { "2017.4.40f1 arm64-v8a", "Object::FindObjectsOfType", 0x456f94, 0x12c, 'x', 0xb9de3b8d2a12148ull },
    { "2017.4.40f1 arm64-v8a", "Scripting::ScriptingWrapperFor", 0x87912c, 0xcc, 'x', 0x3a6434f6a0c5c5afull },
    { "2017.4.40f1 arm64-v8a", "scripting_object_get_class", 0x88792c, 0x10, 'x', 0x7c9cc890b43594e0ull },
    { "2017.4.40f1 arm64-v8a", "scripting_class_is_subclass_of", 0x8874e0, 0x14, 'x', 0x30712cbd2710ac73ull },
    { "2017.4.40f1 arm64-v8a", "dynamic_array<Object*>::push_back", 0x446550, 0x68, 'x', 0x3bc9707869418eb8ull },
    { "2017.4.40f1 arm64-v8a", "scripting_class_from_systemtypeinstance", 0x8877d4, 0x2c, 'x', 0xff66110340a0501full },
};
static int g_match;

void unityfind_on_load(uintptr_t base, size_t size)
{
    const char *v = getenv("UA_FIND");
    int asked = v && *v;
    g_mode = !asked ? 1 : !strcmp(v, "0") ? 0 : !strcmp(v, "verify") ? 2 : 1;
    if (!g_mode) return;
    g_match = 1;
    for (int i = 0; i < NROWS; i++) if (!unityhooks_matches(&g_rows[i], base, size)) g_match = 0;
    if (!g_match && asked) fprintf(stderr, "[unityfind] UA_FIND: this libunity.so is not one whose FindObjectsOfType was read; left as Unity's\n");
}

void unityfind_on_load_patch(uintptr_t base, size_t size)
{
    (void)size;
    if (!g_mode || !g_match) return;
    u.class_of_type = (void *(*)(void *))(base + g_rows[R_FROM].off);
    u.class_of = (void *(*)(void *))(base + g_rows[R_CLASS].off);
    u.subclass = (int (*)(void *, void *))(base + g_rows[R_SUB].off);
    u.push = (void (*)(uint8_t *, uint8_t **))(base + g_rows[R_PUSH].off);
    u.target = (void *(**)(uint64_t))(base + 0x12bd7a0);
    u.map = (uint8_t **)(base + 0x1293908);
    u.monob = (const uint8_t *)(base + 0x11ea3c8);
    // the inner one first: with it alone nothing changes (nobody asks)
    if (unityhooks_hook(base + g_rows[R_LIST].off, 'x', (void *)list_hook, (void **)&o_list) != 0 ||
        unityhooks_hook(base + g_rows[R_FIND].off, 'x', (void *)find_hook, (void **)&o_find) != 0) {
        fprintf(stderr, "[unityfind] UA_FIND: hook failed; left as Unity's\n");
        g_mode = 0;
        return;
    }
    fprintf(stderr, "[unityfind] FindObjectsOfType asks for the class before it sorts%s (libunity %s)\n",
            g_mode == 2 ? " (UA_FIND=verify: both, compared)" : "", g_rows[0].unity);
}

void unityfind_frame(void)
{
    static unsigned long frames;
    static uint64_t last;
    if (g_mode != 2 || !g_match || ++frames % 600 || c_calls == last) return;
    last = c_calls;
    fprintf(stderr, "[unityfind] so far %llu searches, %llu different; one: %.2f ms by Unity, %.2f ms by ours, %.0f objects of the type, %.0f sorted\n",
            (unsigned long long)c_calls, (unsigned long long)c_bad, c_unity / c_calls, c_ours / c_calls, (double)c_seen / c_calls, (double)c_listed / c_calls);
}
#elif !defined(UNITYFIND_TEST)
void unityfind_on_load(uintptr_t base, size_t size) { (void)base; (void)size; }
void unityfind_on_load_patch(uintptr_t base, size_t size) { (void)base; (void)size; }
void unityfind_frame(void) {}
#endif
