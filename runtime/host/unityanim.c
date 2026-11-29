// unityanim.c: Unity 2017.4's animation without a walk whose answer is known (UA_ANIM_MOTIONX; docs/runtime.md,
// docs/profiling.md "Cuphead 64-bit: the animation stage by function").
//
//   UA_ANIM_MOTIONX=1|check|toggle:<n>|0   (1 by default where the rows match: 2017.4.40f1 arm64-v8a; 0 off)
//        1        AnimationPlayable::GetApplyMotionX answers false at once while no playable of a kind whose answer can
//                 be true has ever been made (below); after one is made, Unity's own walk for the rest of the run
//        check    Unity's walk answers every call; each call is also counted where ours would have answered, and a
//                 true from Unity there is a mismatch (`[unityanim]` lines every 600 frames; must stay 0)
//        toggle:<n> ours and Unity's in turn, <n> frames each (an A/B inside one run, and for UA_FRAME_HASH)
//
// What Unity does (2017.4.40f1 arm64-v8a, read). Each frame Animator::ProcessAnimationsStep asks every bound
// playable's animation playable (output weight > 0) GetApplyMotionX (its vtable slot +0x118) and ANDs the answer
// into the job's flag at +0x9d; Animator::SetupPlayableConstant asks it when a graph's topology changes.
// AnimationPlayable::GetApplyMotionX(this): r = false; for each input i of this, d = GetNextCompatibleDescendant(i)
// (loads only: the input's playable, passing through those with +0x60 set); when d, r |= d->GetApplyMotionX();
// return r. It reads the graph and writes nothing. Every playable vtable of the library was read from its
// relocations: the slot holds AnimationPlayable::GetApplyMotionX in the vtables of AnimationClipPlayable,
// AnimationLayerMixerPlayable, AnimationMixerPlayable, AnimationStateMachineMixerPlayable,
// AnimatorControllerPlayable, AnimationOffsetPlayable, AnimationPosePlayable and AnimationPlayable;
// AnimationMotionXToDeltaPlayable has its own (Timeline's motion-X playable: it can answer true), and the
// audio, texture, video, camera, material-effect and generic (script) playables have unrelated functions in that
// slot. Those last nine kinds get their vtable only in their constructors (every code site forming those vtable
// addresses was listed from the disassembly: their constructors, PlayableGraph::ConstructPlayable<Playable>, and the
// destructors that restore base vtables while an object dies). So: while none of those constructors has ever run,
// every live playable is of a kind whose slot is Unity's base function, and by induction over the graph (inputs are
// playables of the same graph) every call returns false, the answer ours gives without the walk. The constructors
// are hooked (a flag set before Unity's own code runs, never cleared); with the flag set every call goes to Unity's
// walk. Nothing else changes: the walk's loads are skipped, its result is the same.
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unityanim.h"
#include "unityhooks.h"

enum { ISA_A64 = 'x' };
#define row uh_row

#if defined(__aarch64__)
enum { R_MOTIONX, R_MXD, R_AUDIOCLIP, R_AUDIOMIX, R_TEXMIX, R_TEX, R_VIDEO, R_CAMERA, R_MATFX, R_GENERIC, NROWS };
static const struct row g_rows[NROWS] = {
    { "2017.4.40f1 arm64-v8a", "AnimationPlayable::GetApplyMotionX", 0x43917c, 0x74, ISA_A64, 0x7e0d79e2db7a043aull },
    { "2017.4.40f1 arm64-v8a", "AnimationMotionXToDeltaPlayable::AnimationMotionXToDeltaPlayable", 0x433944, 0x8c, ISA_A64, 0xf008f24b06af89a6ull },
    { "2017.4.40f1 arm64-v8a", "AudioClipPlayable::AudioClipPlayable", 0x245b34, 0x5c, ISA_A64, 0x3f9897bab652f6efull },
    { "2017.4.40f1 arm64-v8a", "AudioMixerPlayable::AudioMixerPlayable", 0x246d60, 0x48, ISA_A64, 0xbdf2cbc46086b991ull },
    { "2017.4.40f1 arm64-v8a", "TextureMixerPlayable::TextureMixerPlayable", 0x677784, 0x38, ISA_A64, 0x7b2347d4c70c6776ull },
    { "2017.4.40f1 arm64-v8a", "TexturePlayable::TexturePlayable", 0x6777bc, 0x38, ISA_A64, 0xdc6d0722b24a8d38ull },
    { "2017.4.40f1 arm64-v8a", "VideoClipPlayable::VideoClipPlayable", 0x99ad34, 0x84, ISA_A64, 0x97035401fb93be11ull },
    { "2017.4.40f1 arm64-v8a", "CameraPlayable::CameraPlayable", 0x9ae620, 0x38, ISA_A64, 0xf95e73e29cf5c3f4ull },
    { "2017.4.40f1 arm64-v8a", "MaterialEffectPlayable::MaterialEffectPlayable", 0x9c1ecc, 0x3c, ISA_A64, 0xd05e3be38f6ff085ull },
    { "2017.4.40f1 arm64-v8a", "PlayableGraph::ConstructPlayable<Playable>", 0x5080f8, 0xb4, ISA_A64, 0x0a0116d13b96b73eull },
};

static int g_mode;                      // 0 off, 1 ours, 2 check, 3 toggle
static int g_toggle_n, g_ours_now = 1;
static int g_matched;
static int g_other;                     // a playable whose GetApplyMotionX slot is not Unity's base function was made
static int (*o_motionx)(void *);
typedef void *(*ctor_fn)(void *, int);
static ctor_fn o_ctor[NROWS];
static unsigned long c_calls, c_ours, c_unity_true, c_mismatch, c_frame;

static int motionx_hook(void *self)
{
    int other = __atomic_load_n(&g_other, __ATOMIC_ACQUIRE);
    __atomic_add_fetch(&c_calls, 1, __ATOMIC_RELAXED);
    if (g_mode == 2) {                                   // check: Unity answers; ours is compared
        int r = o_motionx(self) & 1;
        if (r) __atomic_add_fetch(&c_unity_true, 1, __ATOMIC_RELAXED);
        if (!other) {
            __atomic_add_fetch(&c_ours, 1, __ATOMIC_RELAXED);
            if (r) __atomic_add_fetch(&c_mismatch, 1, __ATOMIC_RELAXED);
        }
        return r;
    }
    if (!other && (g_mode == 1 || __atomic_load_n(&g_ours_now, __ATOMIC_RELAXED))) {
        __atomic_add_fetch(&c_ours, 1, __ATOMIC_RELAXED);
        return 0;
    }
    return o_motionx(self);
}

// the nine constructors: the flag first, then Unity's constructor (each takes this and a DirectorPlayerType)
#define CTOR(k) static void *ctor_##k(void *self, int t) { __atomic_store_n(&g_other, 1, __ATOMIC_RELEASE); return o_ctor[k](self, t); }
CTOR(R_MXD) CTOR(R_AUDIOCLIP) CTOR(R_AUDIOMIX) CTOR(R_TEXMIX) CTOR(R_TEX) CTOR(R_VIDEO) CTOR(R_CAMERA) CTOR(R_MATFX) CTOR(R_GENERIC)
static void *const g_ctor_hooks[NROWS] = {
    [R_MXD] = (void *)ctor_R_MXD, [R_AUDIOCLIP] = (void *)ctor_R_AUDIOCLIP, [R_AUDIOMIX] = (void *)ctor_R_AUDIOMIX,
    [R_TEXMIX] = (void *)ctor_R_TEXMIX, [R_TEX] = (void *)ctor_R_TEX, [R_VIDEO] = (void *)ctor_R_VIDEO,
    [R_CAMERA] = (void *)ctor_R_CAMERA, [R_MATFX] = (void *)ctor_R_MATFX, [R_GENERIC] = (void *)ctor_R_GENERIC,
};

void unityanim_on_load(uintptr_t base, size_t size)
{
    const char *v = getenv("UA_ANIM_MOTIONX");
    if (!v || !*v) v = "1";                              // (on by default: exact, see above; =0 off)
    if (!strcmp(v, "0")) return;
    if (!strcmp(v, "1")) g_mode = 1;
    else if (!strcmp(v, "check")) g_mode = 2;
    else if (!strncmp(v, "toggle:", 7) && atoi(v + 7) > 0) { g_mode = 3; g_toggle_n = atoi(v + 7); }
    else { fprintf(stderr, "[unityanim] UA_ANIM_MOTIONX=%s: not 1, check or toggle:<n>; off\n", v); return; }
    for (int i = 0; i < NROWS; i++)
        if (!unityhooks_matches(&g_rows[i], base, size)) {
            if (getenv("UA_ANIM_MOTIONX"))           // (a library of another version: silent unless asked for)
                fprintf(stderr, "[unityanim] UA_ANIM_MOTIONX: this libunity.so is not one whose playables were read (%s); left as Unity's\n",
                        g_rows[i].func);
            g_mode = 0;
            return;
        }
    g_matched = 1;
}

// after the other hooks (UA_ENGINE_COUNT counts GetApplyMotionX's calls at the same entry: one or the other)
void unityanim_on_load_patch(uintptr_t base, size_t size)
{
    (void)size;
    if (!g_matched) return;
    const char *ec = getenv("UA_ENGINE_COUNT");
    if (ec && *ec && strcmp(ec, "0")) {
        fprintf(stderr, "[unityanim] UA_ANIM_MOTIONX: off while UA_ENGINE_COUNT counts the same function\n");
        g_mode = 0;
        return;
    }
    // the constructors first: a playable made after this point is seen before any answer of ours depends on it
    for (int i = R_MXD; i < NROWS; i++)
        if (unityhooks_hook(base + g_rows[i].off, ISA_A64, g_ctor_hooks[i], (void **)&o_ctor[i]) != 0) {
            // a constructor we cannot watch: answers stay Unity's (the flag set, never cleared)
            __atomic_store_n(&g_other, 1, __ATOMIC_RELEASE);
            fprintf(stderr, "[unityanim] UA_ANIM_MOTIONX: hook of %s failed; Unity's walk stays\n", g_rows[i].func);
        }
    if (unityhooks_hook(base + g_rows[R_MOTIONX].off, ISA_A64, (void *)motionx_hook, (void **)&o_motionx) != 0) {
        fprintf(stderr, "[unityanim] UA_ANIM_MOTIONX: hook failed; left as Unity's\n");
        g_mode = 0;
        return;
    }
    fprintf(stderr, "[unityanim] UA_ANIM_MOTIONX=%s: GetApplyMotionX answered without its walk while no motion-X, audio, texture, "
            "video, camera, material-effect or script playable was made (libunity %s)\n",
            g_mode == 1 ? "1" : g_mode == 2 ? "check" : "toggle", g_rows[0].unity);
}

void unityanim_frame(void)
{
    if (!g_mode) return;
    c_frame++;
    if (g_mode == 3 && c_frame % (unsigned long)g_toggle_n == 0)
        __atomic_store_n(&g_ours_now, !g_ours_now, __ATOMIC_RELAXED);
    if (c_frame % 600) return;
    unsigned long calls = __atomic_exchange_n(&c_calls, 0, __ATOMIC_RELAXED), ours = __atomic_exchange_n(&c_ours, 0, __ATOMIC_RELAXED);
    fprintf(stderr, "[unityanim] frame %lu: GetApplyMotionX %.1f calls a frame, %.1f answered by ours; %s",
            c_frame, calls / 600.0, ours / 600.0, __atomic_load_n(&g_other, __ATOMIC_ACQUIRE) ? "a playable of another kind was made (Unity's walk)" : "only base-function playables made");
    if (g_mode == 2) fprintf(stderr, "; check: Unity answered true %lu times in all, %lu mismatches", c_unity_true, c_mismatch);
    fprintf(stderr, "\n");
}
#else
void unityanim_on_load(uintptr_t base, size_t size) { (void)base; (void)size; }
void unityanim_on_load_patch(uintptr_t base, size_t size) { (void)base; (void)size; }
void unityanim_frame(void) {}
#endif
