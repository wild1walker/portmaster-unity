// unityfind.c over a model of Unity 2017.4's object map and Scripting::FindObjectsOfType: the same managed arrays with ours
// in place for every kind of object, mode and class; far fewer objects sorted; verify seeing a lie.
#include "../unityfind.c"
#include <assert.h>
struct klass { struct klass *parent; };
struct type { uint8_t pad[0x30]; uint32_t first, count; };
struct obj { uint8_t vt[8]; int32_t id; uint32_t flags; uint8_t pad[8]; uint64_t handle; int32_t kind, pad2; void *cached; int active; };
struct list { uint8_t *data; uint64_t label, size, cap; };
struct mobj { struct klass *k; };
static struct type t_any = { { 0 }, 1, 50 }, t_mono = { { 0 }, 10, 5 }, t_go = { { 0 }, 3, 1 };
static struct klass k_base, k_a = { &k_base }, k_b = { &k_a }, k_c = { &k_base }, k_go, *const K[4] = { &k_base, &k_a, &k_b, &k_c };
static struct mobj *handles[70000];
static uint8_t *map_p;
static long sorted_n, lie;
static unsigned rnd(void) { static uint32_t s = 11; s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
static void *f_from(void *t) { return t; }
static void *f_class(void *m) { return ((struct mobj *)m)->k; }
static int f_sub(void *k, void *w) { if (lie) return 0x100; for (struct klass *c = k; c; c = c->parent) if (c == w) return 0x101; return 0x100; }
static void f_push(uint8_t *l, uint8_t **o)
{
    struct list *d = (struct list *)l;
    if (d->size == d->cap) { d->cap = d->cap ? d->cap * 2 : 8; d->data = realloc(d->data, d->cap * 8); }
    ((uint8_t **)d->data)[d->size++] = *o;
}
static void *f_target(uint64_t h) { return handles[h]; }
static void *(*target_p)(uint64_t) = f_target;
static void m_list(const uint8_t *type, uint8_t *list, int sorted)
{
    uint8_t *s = P(map_p, 0), *end = s + (uint64_t)U(map_p, 8) * 3 + 0x18;
    const struct type *t = (const struct type *)type;
    for (; s < end; s += 0x18) if (U(s, 0) < 0xfffffffeu && (U(P(s, 0x10), 0xc) >> 21) - t->first < t->count) f_push(list, (uint8_t **)(s + 0x10));
    struct list *d = (struct list *)list;
    if (sorted & 1) { sorted_n += (long)d->size; if (d->size) qsort(d->data, d->size, 8, by_id); }
}
static void *m_find(void *k, int mode)
{
    struct list l = { 0 };
    const struct type *t = k == &k_go ? &t_go : &t_mono;
    if (!k) return NULL;
    list_hook((const uint8_t *)t, (uint8_t *)&l, 1);
    uint64_t *a = calloc(4 + l.size, 8), n = 0;
    a[0] = (uint64_t)k;
    for (uint64_t i = 0; i < l.size; i++) {
        struct obj *o = ((struct obj **)l.data)[i];
        if (mode != 2 && (o->flags & 0x8000)) continue;
        if (mode == 1 && !o->active) continue;
        struct mobj *m = o->kind == 2 ? o->cached : o->handle == ~0ull ? NULL : handles[o->handle];
        if (!m) { if (o->id % 3) continue; m = o->cached = malloc(sizeof *m); m->k = K[(unsigned)o->id % 4]; o->kind = 2; }    // one is made

        long was = lie; lie = 0;
        int in = f_sub(m->k, k) & 1;
        lie = was;
        if (in) a[4 + n++] = (uint64_t)m;
    }
    a[3] = n;
    free(l.data);
    return a;
}
int main(void)
{
    u.class_of_type = f_from; u.class_of = f_class; u.subclass = f_sub; u.push = f_push; u.target = &target_p; u.map = &map_p; u.monob = (uint8_t *)&t_mono;
    o_list = m_list; o_find = m_find; g_mode = 2;
    (void)t_any;
    for (int round = 0; round < 60; round++) {
        uint32_t slots = 8u << (round % 12);
        uint8_t *map = calloc(1, 16), *s = calloc(slots, 0x18);
        P(map, 0) = s; U(map, 8) = (slots - 1) * 8; map_p = map;
        for (uint32_t i = 0; i < slots; i++) {
            uint8_t *e = s + 0x18 * i;
            if (rnd() % 4 == 0) { U(e, 0) = 0xfffffffeu + rnd() % 2; P(e, 0x10) = (uint8_t *)8; continue; }     // never touched
            struct obj *o = calloc(1, sizeof *o);
            U(e, 0) = rnd() & 0x7ffffffc;
            o->id = (int32_t)((rnd() % 2 ? 1 : -1) * (int32_t)(i * 7 + rnd() % 7 + 1));
            o->flags = (1 + rnd() % 20) << 21 | (rnd() % 5 == 0 ? 0x8000 : 0);
            o->active = rnd() % 3 != 0; o->kind = (int)(rnd() % 3); o->handle = ~0ull;
            struct mobj *m = malloc(sizeof *m);
            uint32_t ty = o->flags >> 21;
            m->k = ty == 3 ? &k_go : K[rnd() % 4];
            if (rnd() % 6) { if (o->kind == 2) o->cached = m; else { o->handle = i; handles[i] = m; } }
            P(e, 0x10) = (uint8_t *)o;
        }
        for (int mode = 0; mode < 3; mode++) for (int k = 0; k < 6; k++) find_hook(k == 4 ? &k_go : k == 5 ? NULL : K[k], mode);
        assert(!c_bad);
    }
    assert(c_calls == 60 * 18 && c_listed * 3 < c_seen * 2);
    struct list l = { 0 };                      // nobody asked by class: Unity's own
    long before = sorted_n;
    list_hook((uint8_t *)&t_mono, (uint8_t *)&l, 1);
    assert(sorted_n > before && l.size);
    printf("unityfind: %llu searches the same, %.0f objects of the type a search, %.0f sorted\n", (unsigned long long)c_calls, (double)c_seen / c_calls, (double)c_listed / c_calls);
    lie = 1;
    find_hook(&k_a, 2);
    assert(c_bad == 1);
    puts("unityfind: ok");
    return 0;
}
