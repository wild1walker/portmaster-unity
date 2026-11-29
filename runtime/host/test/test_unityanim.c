// test_unityanim.c: unityanim.c's UA_ANIM_MOTIONX over a model of Unity 2017.4's AnimationPlayable::GetApplyMotionX
// (the base function's walk over a playable graph, and one kind whose answer can be true). The hooks are stand-ins:
// unityhooks_hook hands back the model's functions as the originals and the test calls the hooks as Unity's vtable
// slots would. Checked: mode 1 answers as the model while only base-function kinds were made; after a constructor of
// another kind ran, every answer is the model's (true where the motion-X kind is below); check mode returns the
// model's answers and counts a mismatch only where ours would have answered differently; toggle alternates.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../unityhooks.h"
static void *g_hook_to[16];
static void *g_hook_fn[16];
static int g_nhooks;
int unityhooks_matches(const struct uh_row *r, uintptr_t base, size_t size) { (void)r; (void)base; (void)size; return 1; }
int unityhooks_jump(uintptr_t fn, char isa, void *to) { (void)fn; (void)isa; (void)to; return 0; }
// the model: node kinds, inputs; the "original" GetApplyMotionX walks it, calling the slot (the hook) for children
struct node { int kind; int n; struct node *in[4]; };       // kind 0 base function, 1 motion-X (answers true)
static int (*slot)(void *);                                 // what the vtable slot points at (our hook once made)
static unsigned long g_walks;
static int model_motionx(void *p)
{
    struct node *s = p;
    g_walks++;
    if (s->kind == 1) return 1;
    int r = 0;
    for (int i = 0; i < s->n; i++) if (s->in[i]) r |= slot(s->in[i]);
    return r;
}
static void *model_ctor(void *self, int t) { (void)t; return self; }
static uintptr_t g_base;
int unityhooks_hook(uintptr_t fn, char isa, void *to, void **orig)
{
    (void)isa;
    g_hook_fn[g_nhooks] = (void *)fn; g_hook_to[g_nhooks++] = to;
    *orig = fn == g_base + 0x43917c ? (void *)model_motionx : (void *)model_ctor;
    return 0;
}
#include "../unityanim.c"

static void *hook_for(uintptr_t off)
{
    for (int i = 0; i < g_nhooks; i++) if ((uintptr_t)g_hook_fn[i] == g_base + off) return g_hook_to[i];
    return NULL;
}
static void reset(const char *mode)
{
    g_nhooks = 0; g_mode = 0; g_matched = 0; g_other = 0; g_ours_now = 1; c_frame = 0;
    c_calls = c_ours = c_unity_true = c_mismatch = 0;
    setenv("UA_ANIM_MOTIONX", mode, 1);
    unsetenv("UA_ENGINE_COUNT");
    g_base = 0x100000;
    unityanim_on_load(g_base, 0x2000000);
    unityanim_on_load_patch(g_base, 0x2000000);
    slot = hook_for(0x43917c);
    assert(slot);
}

int main(void)
{
    // a controller-like graph: root -> layer mixer -> state mixer -> three clips; a second with a motion-X node
    struct node c1 = { 0, 0, { 0 } }, c2 = c1, c3 = c1, mx = { 1, 0, { 0 } };
    struct node sm = { 0, 3, { &c1, &c2, &c3 } }, lm = { 0, 1, { &sm } }, root = { 0, 1, { &lm } };
    struct node sm2 = { 0, 2, { &c1, &mx } }, root2 = { 0, 1, { &sm2 } };

    reset("1");
    g_walks = 0;
    assert(slot(&root) == 0 && g_walks == 0);            // ours: no walk
    void *(*mk)(void *, int) = hook_for(0x433944);       // the motion-X constructor runs
    assert(mk);
    mk(&mx, 0);
    assert(g_other == 1);
    assert(slot(&root) == 0 && g_walks > 0);              // Unity's walk from now on
    assert(slot(&root2) == 1);

    reset("check");                                       // Unity answers; ours compared
    g_walks = 0;
    assert(slot(&root) == 0 && g_walks > 0 && c_mismatch == 0);
    assert(slot(&root2) == 1 && c_mismatch > 0);          // a true where ours (no constructor seen) says false
    unsigned long m = c_mismatch;
    ((void *(*)(void *, int))hook_for(0x5080f8))(&c1, 0); // a script playable made: ours no longer answers
    assert(slot(&root2) == 1 && c_mismatch == m);

    reset("toggle:2");
    g_walks = 0;
    assert(slot(&root) == 0 && g_walks == 0);
    unityanim_frame(); unityanim_frame();                 // two frames: Unity's turn
    assert(slot(&root) == 0 && g_walks > 0);
    unsigned long w = g_walks;
    unityanim_frame(); unityanim_frame();                 // ours again
    assert(slot(&root) == 0 && g_walks == w);

    unsetenv("UA_ANIM_MOTIONX");                          // unset: on (the default)
    g_nhooks = 0; g_mode = 0; g_matched = 0; g_other = 0;
    unityanim_on_load(g_base, 0x2000000); unityanim_on_load_patch(g_base, 0x2000000);
    assert(g_mode == 1 && hook_for(0x43917c));
    printf("test_unityanim: ok\n");
    return 0;
}
