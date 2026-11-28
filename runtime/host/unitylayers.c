// unitylayers.c: a question a game's own code may ask libunity through ua_host: does the scene hold a renderer on
// one of these layers? (an internal call, `UaHost::LayersInScene(int mask)`: 1 or 0, registered beside Unity's own
// when libunity registers them; nothing else changes). A game patch asks it before rendering a camera whose culling
// mask names layers that are empty in almost every frame (Enter the Gungeon's Pixelator draws its "Unoccluded"
// layer with a camera of its own after the vignette: ~0.4 - 0.5 ms of the RG34XX-SP's main thread a frame for a
// camera that draws nothing, as Unity 2017.4 culls the whole scene and runs its render loop whatever the mask holds).
//
// How it answers. Unity keeps every active, enabled renderer of the loaded scenes in its RendererScene: an array
// of SceneNodes, which every camera's culling walks; IsNodeVisibleFast's first tests are `cullingMask & (1 <<
// node.layer)` and a renderer in the node (none: never drawn). What scripts draw for one frame (Graphics.DrawMesh)
// are SceneNodes too: in the scene's own list of intermediate renderers, or, drawn for one camera, in that camera's
// list in the IntermediateRendererManager. The answer is 1 when a node with a renderer in any of these has its
// layer in the mask (every camera's list counts, whichever camera asks), or when the scene holds renderers waiting
// to be added (adds made while culling jobs run wait in a list: they count as present), or when anything here is
// not as read: a libunity whose functions do not have the bytes they were read with (the rows below, pmu-dev
// unityhooks) never answers 0 (the call is then not even registered). So 0 means: a camera with that mask would
// cull nothing from the scene or the frame's drawn meshes, as Unity's own culling would find. (What a camera's own
// render adds after the question, as Unity UI's canvases of that camera may, is not seen: a patch asks for a camera
// whose layers hold no such canvas.)
//
// Read in 2017.4.27f1 and 2017.4.40f1 arm64-v8a (the same instructions in both; only the two globals' places
// differ): GetRendererScene() returns the scene; RendererScene::AddRenderer queues the add in the dynamic_array at
// +0x40 (size +0x50; 16-byte entries) while the word at +0xf0 is set (culling jobs running), else appends a
// 40-byte node to the dynamic_array at +0x80 (size +0x90) with the renderer's BaseRenderer at +0x8 and its layer
// (the renderer's virtual GetLayer) at +0x10; RemoveRenderer(int) while +0xf0 is set flags the node (+0x20 bit 29)
// and queues its index at +0x60 (size +0x70): the node keeps its renderer and so still counts as present;
// ApplyPendingAddRemoveNodes empties both queues; IsNodeVisibleFast reads the layer at +0x10 and the renderer at
// +0x8 as above. AddIntermediateRenderer appends a node of the same layout (the IntermediateRenderer at +0x8, its
// layer at +0x10) to the scene's dynamic_array at +0 (size +0x10; RendererScene::ClearIntermediateRenderers clears
// it) or, for a camera, to the IntermediateRenderers that IntermediateRendererManager::GetIntermediateRenderers
// finds or makes in the manager's core::hash_map<int, IntermediateRenderers*> (GetIntermediateRendererManager();
// buckets at +0, mask +8 (the last bucket's index times 8), 24-byte buckets: hash +0 (0xffffffff empty, 0xfffffffe
// erased), the camera's ID +8, the list +0x10; each list a dynamic_array of nodes at its +0, size +0x10). (The
// 32-bit player's rows and layout were removed with armhf: tag last-armhf.)
// Off by default (UA_LAYER_QUERY=1, check or toggle:<n> registers it): unset, a game patch renders as before.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unitylayers.h"
#include "unityhooks.h"

enum { ISA_A64 = 'x' };
enum { R_SCENE, R_ADD, R_REMOVE, R_APPLY, R_VISIBLE, R_IRMGR, R_IRGET, R_IRLOOKUP, R_IRADD, R_IRCLEAR, NROWS };
static const struct uh_row g_rows[][NROWS] = {
    {
        { "2017.4.27f1 arm64-v8a", "GetRendererScene", 0x46ac44, 0xc, ISA_A64, 0x89a3bdda7a466697ull },
        { "2017.4.27f1 arm64-v8a", "RendererScene::AddRenderer", 0x4930bc, 0x13c, ISA_A64, 0x2722fd393204d627ull },
        { "2017.4.27f1 arm64-v8a", "RendererScene::RemoveRenderer", 0x49259c, 0x228, ISA_A64, 0x0da6e04ec0d86a4full },
        { "2017.4.27f1 arm64-v8a", "RendererScene::ApplyPendingAddRemoveNodes", 0x4934e4, 0x150, ISA_A64, 0xa4b3d225fc082bbbull },
        { "2017.4.27f1 arm64-v8a", "IsNodeVisibleFast", 0x4d044c, 0x7c, ISA_A64, 0xee8e81c8cef6433eull },
        { "2017.4.27f1 arm64-v8a", "GetIntermediateRendererManager", 0x627350, 0xc, ISA_A64, 0x4096a08a6e3e4083ull },
        { "2017.4.27f1 arm64-v8a", "IntermediateRendererManager::GetIntermediateRenderers", 0x6275a8, 0xb0, ISA_A64, 0x55e2c0659aadeed6ull },
        { "2017.4.27f1 arm64-v8a", "core::hash_map<int, IntermediateRenderers*>::lookup", 0x633688, 0xec, ISA_A64, 0x03ae1029fe2be59aull },
        { "2017.4.27f1 arm64-v8a", "AddIntermediateRenderer", 0x481df8, 0xdc, ISA_A64, 0x1e0173bd49207825ull },
        { "2017.4.27f1 arm64-v8a", "RendererScene::ClearIntermediateRenderers", 0x492594, 0x8, ISA_A64, 0xcdf7bbaa7a0387f4ull },
    },
    {
        { "2017.4.40f1 arm64-v8a", "GetRendererScene", 0x46b6ec, 0xc, ISA_A64, 0x2a36a56894d7304full },
        { "2017.4.40f1 arm64-v8a", "RendererScene::AddRenderer", 0x493b64, 0x13c, ISA_A64, 0xaae928c1fc9a4e23ull },
        { "2017.4.40f1 arm64-v8a", "RendererScene::RemoveRenderer", 0x493044, 0x228, ISA_A64, 0x84e51a3d08641e57ull },
        { "2017.4.40f1 arm64-v8a", "RendererScene::ApplyPendingAddRemoveNodes", 0x493f8c, 0x150, ISA_A64, 0xfe7030b0583daa3bull },
        { "2017.4.40f1 arm64-v8a", "IsNodeVisibleFast", 0x4d0f30, 0x7c, ISA_A64, 0xee8e81c8cef6433eull },
        { "2017.4.40f1 arm64-v8a", "GetIntermediateRendererManager", 0x626aac, 0xc, ISA_A64, 0xcb1aa8f2afa20cffull },
        { "2017.4.40f1 arm64-v8a", "IntermediateRendererManager::GetIntermediateRenderers", 0x626d04, 0xb0, ISA_A64, 0xc704fc9cfd4154abull },
        { "2017.4.40f1 arm64-v8a", "core::hash_map<int, IntermediateRenderers*>::lookup", 0x632de4, 0xec, ISA_A64, 0x03ae1029fe2be59aull },
        { "2017.4.40f1 arm64-v8a", "AddIntermediateRenderer", 0x4828a0, 0xdc, ISA_A64, 0x7ad509a59942e1a8ull },
        { "2017.4.40f1 arm64-v8a", "RendererScene::ClearIntermediateRenderers", 0x49303c, 0x8, ISA_A64, 0xcdf7bbaa7a0387f4ull },
    },
};
enum { PENDING_COUNT = 0x50, NODES = 0x80, NODE_COUNT = 0x90, DEFERRING = 0xf0, NODE_SIZE = 40, NODE_RENDERER = 8, NODE_LAYER = 0x10,
       IR_NODES = 0x0, IR_COUNT = 0x10,             // IntermediateRenderers: a dynamic_array of SceneNodes (the scene's at +0)
       MGR_BUCKETS = 0x0, MGR_MASK = 0x8, MGR_BUCKET = 24, MGR_VALUE = 0x10 };
typedef void *(*get_scene_fn)(void);
typedef void (*add_icall_fn)(const char *name, const void *fn);
static get_scene_fn g_get_scene, g_get_irmgr;
typedef int (*visible_fn)(const void *node, const void *params);
static visible_fn g_visible;
static const char *g_unity;
static add_icall_fn r_add;
static int g_registered, g_check, g_toggle;
static unsigned long g_asked, g_empty;

void unitylayers_on_load(uintptr_t base, size_t size)
{
    const char *e = getenv("UA_LAYER_QUERY");
    if (!e || (strcmp(e, "1") && strcmp(e, "check") && strncmp(e, "toggle:", 7))) return;   // (off by default)
    for (size_t p = 0; p < sizeof g_rows / sizeof *g_rows; p++) {
        int ok = 1;
        for (size_t i = 0; i < NROWS && ok; i++) ok = unityhooks_matches(&g_rows[p][i], base, size);
        if (!ok) continue;
        g_get_scene = (get_scene_fn)(base + g_rows[p][R_SCENE].off);
        g_get_irmgr = (get_scene_fn)(base + g_rows[p][R_IRMGR].off);
        g_unity = g_rows[p][R_SCENE].unity;
        g_visible = (visible_fn)(base + g_rows[p][R_VISIBLE].off);
        g_check = e && !strcmp(e, "check");
        g_toggle = e && !strncmp(e, "toggle:", 7) ? atoi(e + 7) : 0;
        return;
    }
}

// 1 when a node of an array of SceneNodes (data, size) has a renderer on a layer of mask, or when it cannot be known
static int nodes_on(const uint8_t *node, uint64_t count, int mask)
{
    if (count && !node) return 1;
    for (uint64_t i = 0; i < count; i++, node += NODE_SIZE) {
        if (!*(const void *const *)(node + NODE_RENDERER)) continue;
        uint32_t layer = *(const uint32_t *)(node + NODE_LAYER);
        if (layer > 31 || ((uint32_t)mask >> layer & 1)) return 1;      // (a layer past 31 is not as read: present)
    }
    return 0;
}
static int list_on(const uint8_t *ir, int mask)
{
    return ir && nodes_on(*(const uint8_t *const *)(ir + IR_NODES), *(const uint64_t *)(ir + IR_COUNT), mask);
}
// 1 when a renderer of the scene (s: RendererScene) or one drawn for a frame (Graphics.DrawMesh: the scene's
// intermediate renderers, and every camera's own in the manager m) is on a layer of mask, or when it cannot be known;
// 0 when none is
int unitylayers_answer(const uint8_t *s, const uint8_t *m, int mask)
{
    if (!s || !m) return 1;
    if (*(const uint32_t *)(s + DEFERRING) || *(const uint64_t *)(s + PENDING_COUNT)) return 1;
    if (nodes_on(*(const uint8_t *const *)(s + NODES), *(const uint64_t *)(s + NODE_COUNT), mask)) return 1;
    if (list_on(s, mask)) return 1;                                     // the scene's own intermediate renderers (+0)
    const uint8_t *b = *(const uint8_t *const *)(m + MGR_BUCKETS);
    uint32_t bmask = *(const uint32_t *)(m + MGR_MASK);
    if (!b || bmask % 8 || bmask > (1u << 20) * 8) return 1;          // (not as read)
    for (uint32_t i = 0; i <= bmask / 8; i++) {
        const uint8_t *e = b + (size_t)i * MGR_BUCKET;
        uint32_t h = *(const uint32_t *)e;
        if (h == 0xffffffffu || h == 0xfffffffeu) continue;            // empty, erased
        if (list_on(*(const uint8_t *const *)(e + MGR_VALUE), mask)) return 1;
    }
    return 0;
}

// UA_LAYER_QUERY=check: every question also answered by Unity's own IsNodeVisibleFast over every node of the three
// kinds of lists (a culling parameter block with the camera's mask, every scene bit and no LOD: a node with LOD bits
// counts as visible when its layer and renderer pass, as ours does), and the two compared: `wrong` an empty answer
// (0) where Unity's test finds a node it would draw (must stay 0), `kept` a 1 where it finds none (ours is
// conservative: a pending add, a node pending removal, a scene bit). UA_LAYER_QUERY=toggle:<n> (a check that CHANGES
// what the patch does): every <n> frames the answers switch between ours and always 1 (the camera renders), so with
// the game standing still (UA_LOCKSTEP_FREEZE) and UA_FRAME_HASH a skipped render that drew anything shows as a
// picture that changes at a switch; the renders that ran though the answer was 0 are counted.
static int g_forced;
static unsigned long g_wrong, g_kept, g_forced_n, g_frame;
static uint8_t g_params[0x240];
enum { P_MASK = 0xc4, P_SCENEMASK = 0xc8 };
static unsigned long unity_count(const uint8_t *node, uint64_t count, int mask)
{
    unsigned long n = 0;
    if (!node) return 0;
    *(uint32_t *)(g_params + P_MASK) = (uint32_t)mask;
    *(uint64_t *)(g_params + P_SCENEMASK) = ~0ull;
    for (uint64_t i = 0; i < count; i++, node += NODE_SIZE) {
        uint32_t lod = *(const uint32_t *)(node + 0x20) & 0xfffffff;
        if (lod) {                                   // (LOD-culled nodes: Unity's test needs the camera's LOD data)
            if (*(const void *const *)(node + NODE_RENDERER) && *(const uint32_t *)(node + NODE_LAYER) <= 31 &&
                ((uint32_t)mask >> *(const uint32_t *)(node + NODE_LAYER) & 1)) n++;
        } else if (g_visible(node, g_params)) n++;
    }
    return n;
}
static unsigned long unity_all(const uint8_t *s, const uint8_t *m, int mask)
{
    unsigned long n = unity_count(*(const uint8_t *const *)(s + NODES), *(const uint64_t *)(s + NODE_COUNT), mask);
    n += unity_count(*(const uint8_t *const *)(s + IR_NODES), *(const uint64_t *)(s + IR_COUNT), mask);
    const uint8_t *b = *(const uint8_t *const *)(m + MGR_BUCKETS);
    uint32_t bmask = *(const uint32_t *)(m + MGR_MASK);
    if (b && !(bmask % 8) && bmask <= (1u << 20) * 8)
        for (uint32_t i = 0; i <= bmask / 8; i++) {
            const uint8_t *e = b + (size_t)i * MGR_BUCKET, *l;
            uint32_t h = *(const uint32_t *)e;
            if (h == 0xffffffffu || h == 0xfffffffeu || !(l = *(const uint8_t *const *)(e + MGR_VALUE))) continue;
            n += unity_count(*(const uint8_t *const *)(l + IR_NODES), *(const uint64_t *)(l + IR_COUNT), mask);
        }
    return n;
}

static int layers_in_scene(int mask)
{
    g_asked++;
    if (!g_get_scene) return 1;
    const uint8_t *s = g_get_scene(), *m = g_get_irmgr();
    int r = unitylayers_answer(s, m, mask);
    if (!r) g_empty++;
    if (g_check && s && m) {
        unsigned long v = unity_all(s, m, mask);
        if (!r && v) g_wrong++;
        if (r && !v) g_kept++;
    }
    if (g_toggle && g_forced && !r) { g_forced_n++; return 1; }
    return r;
}

static void w_add(const char *name, const void *fn)
{
    r_add(name, fn);
    if (!g_registered && g_get_scene) {
        g_registered = 1;
        r_add("UaHost::LayersInScene", (const void *)layers_in_scene);
        fprintf(stderr, "[unitylayers] UaHost::LayersInScene registered (libunity %s)\n", g_unity);
    }
}

void *unitylayers_dlsym_hook(const char *symbol, void *found)
{
    if (!found || found == (void *)w_add) return found;
    if (strcmp(symbol, "il2cpp_add_internal_call") && strcmp(symbol, "mono_add_internal_call")) return found;
    if (r_add) return found;                       // (one registration path: the first one libunity looks up)
    r_add = (add_icall_fn)found;
    return (void *)w_add;
}

void unitylayers_frame(void)
{
    if (!g_registered) return;
    g_frame++;
    if (g_toggle > 0 && g_frame % (unsigned long)g_toggle == 0) g_forced = !g_forced;
    if (g_frame % (g_check || g_toggle ? 600 : 1800)) return;
    fprintf(stderr, "[unitylayers] frame %lu: %lu questions, %lu answered empty", g_frame, g_asked, g_empty);
    if (g_check) fprintf(stderr, "; check: %lu empty answers where Unity's test finds a node (wrong), %lu kept at 1 with none", g_wrong, g_kept);
    if (g_toggle) fprintf(stderr, "; toggle:%d: %lu empty answers given as 1 (the camera rendered)", g_toggle, g_forced_n);
    fprintf(stderr, "\n");
}
