// unitylayers.c's unit test: UaHost::LayersInScene over a stand-in for Unity 2017.4's arm64 RendererScene as its
// code was read (40-byte nodes, the renderer at +0x8, the layer at +0x10; the node array at +0x80, its size at
// +0x90, the pending adds' size at +0x50, the culling-jobs word at +0xf0): 0 only when no node with a renderer
// has its layer in the mask and nothing is pending; 1 for every case it cannot know (no scene, a deferred add, a
// size without an array, a layer past 31, a libunity of another build); the frame's drawn meshes (the scene's
// intermediate renderers at +0, size +0x10; every camera's list in the manager's hash map) count like nodes; the internal call registered once, after
// Unity's first, only when the rows matched, through il2cpp_add_internal_call (the Mono route bridge) or
// mono_add_internal_call, whichever libunity looks up first. Run by unityhooks_test.sh.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../unitylayers.c"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static int g_rows_match = 1, g_match_player = -1;
int unityhooks_matches(const struct uh_row *r, uintptr_t base, size_t size)
{
    (void)base; (void)size;
    if (g_match_player >= 0) return r >= g_rows[g_match_player] && r < g_rows[g_match_player] + NROWS;
    return g_rows_match;
}

static uint8_t scene[0x100];
static uint8_t nodes[8][NODE_SIZE];
static int renderer_obj;
static uint8_t mgr[16], buckets[4][MGR_BUCKET], irnodes[2][NODE_SIZE], cam_list[0x40];
static void *fake_scene(void) { return scene; }
static void *fake_mgr(void) { return mgr; }
static void *no_scene(void) { return NULL; }
static void set32(void *p, uint32_t v) { memcpy(p, &v, 4); }
static void set64(void *p, uint64_t v) { memcpy(p, &v, 8); }
static void node(int i, int has_renderer, uint32_t layer)
{
    memset(nodes[i], 0xa5, NODE_SIZE);                      // the node's other words: anything
    void *r = has_renderer ? (void *)&renderer_obj : NULL;
    memcpy(nodes[i] + NODE_RENDERER, &r, sizeof r);
    set32(nodes[i] + NODE_LAYER, layer);
    set32(nodes[i] + 0x20, 0);                              // no LOD, not pending removal
}
static void use(int count)
{
    memset(scene, 0, sizeof scene);
    const void *a = nodes; memcpy(scene + NODES, &a, sizeof a);
    set64(scene + NODE_COUNT, (uint64_t)count);
    set32(scene + NODE_COUNT + 8, 0xffffffffu);              // (the array's capacity word after the size: not read)
}

static void mgr_empty(void)
{
    memset(buckets, 0xff, sizeof buckets);                  // every bucket empty
    const void *b = buckets; memcpy(mgr + MGR_BUCKETS, &b, sizeof b);
    set32(mgr + MGR_MASK, 3 * 8);
}
static void irnode(uint8_t *n, uint32_t layer)
{
    memset(n, 0x5a, NODE_SIZE);
    void *r = &renderer_obj; memcpy(n + NODE_RENDERER, &r, sizeof r); set32(n + NODE_LAYER, layer); set32(n + 0x20, 0);
}
static void list(uint8_t *l, uint8_t *nodes_, uint64_t n) { memset(l, 0, 0x40); memcpy(l + IR_NODES, &nodes_, sizeof nodes_); set64(l + IR_COUNT, n); }

static int model_visible(const void *n_, const void *p_)
{
    const uint8_t *n = n_, *p = p_; uint32_t layer, mask, flags; uint64_t sm, nm; const void *r;
    memcpy(&layer, n + NODE_LAYER, 4); memcpy(&mask, p + 0xc4, 4);
    if (!((1u << (layer & 31)) & mask)) return 0;
    memcpy(&nm, n, 8); memcpy(&sm, p + 0xc8, 8); if (!(nm & sm)) return 0;
    memcpy(&r, n + NODE_RENDERER, 8); if (!r) return 0;
    memcpy(&flags, n + 0x20, 4); if (flags & (1u << 29)) return 0;
    return 1;                                                 // (no LOD bits in these nodes)
}

static const char *icalls[8]; static int nicalls;
static void f_add(const char *name, const void *fn) { (void)fn; if (nicalls < 8) icalls[nicalls] = name; nicalls++; }

int main(void)
{
    setenv("UA_LAYER_QUERY", "1", 1);
    // another build of libunity: no scene function, every question answered 1, the call never registered
    g_rows_match = 0;
    unitylayers_on_load(0x1000, 0x1000000);
    CHECK(!g_get_scene, "rows of another build gave a scene function");
    CHECK(layers_in_scene(1 << 23) == 1, "no scene function: must answer 1");
    void *f = unitylayers_dlsym_hook("il2cpp_add_internal_call", (void *)f_add);
    ((add_icall_fn)f)("UnityEngine.Object::Destroy", NULL);
    CHECK(nicalls == 1, "registered without the rows: %d calls", nicalls);
    // each player's rows alone
    g_match_player = 1; unitylayers_on_load(0x1000, 0x1000000);
    CHECK(g_get_scene == (get_scene_fn)(uintptr_t)(0x1000 + 0x46b6ec) && !strcmp(g_unity, "2017.4.40f1 arm64-v8a"), "2017.4.40f1's rows");
    g_get_scene = NULL; g_match_player = 0; unitylayers_on_load(0x1000, 0x1000000);
    CHECK(g_get_scene == (get_scene_fn)(uintptr_t)(0x1000 + 0x46ac44) && !strcmp(g_unity, "2017.4.27f1 arm64-v8a"), "2017.4.27f1's rows");
    g_match_player = -1;

    // this build: the scene stand-in
    g_get_scene = fake_scene; g_get_irmgr = fake_mgr; mgr_empty();
    node(0, 1, 0); node(1, 1, 5); node(2, 0, 23); node(3, 1, 8);
    use(4);
    CHECK(layers_in_scene(1 << 23) == 0, "only a node without a renderer on layer 23: must be empty");
    CHECK(layers_in_scene(1 << 5) == 1, "a renderer on layer 5");
    CHECK(layers_in_scene((1 << 23) | (1 << 8)) == 1, "a renderer on layer 8 of the mask");
    CHECK(layers_in_scene(0) == 0, "an empty mask: nothing to find");
    CHECK(layers_in_scene(-1) == 1, "every layer");
    CHECK(layers_in_scene(1 << 31) == 0, "layer 31 (the sign bit of the mask): empty");
    node(3, 1, 31); use(4);
    CHECK(layers_in_scene(1 << 31) == 1, "a renderer on layer 31");
    use(0);
    CHECK(layers_in_scene(-1) == 0, "no nodes: empty");
    node(0, 1, 23); use(1);
    CHECK(layers_in_scene(1 << 23) == 1, "a renderer on layer 23");
    node(0, 1, 40); use(1);
    CHECK(layers_in_scene(1 << 8) == 1, "a layer past 31: must answer 1");
    node(0, 1, 0); use(1);
    set64(scene + PENDING_COUNT, 1);
    CHECK(layers_in_scene(1 << 23) == 1, "an add pending: must answer 1");
    use(1); set64(scene + PENDING_COUNT, 1ull << 32);
    CHECK(layers_in_scene(1 << 23) == 1, "a pending size in the upper word: must answer 1");
    use(1); set32(scene + DEFERRING, 1);
    CHECK(layers_in_scene(1 << 23) == 1, "adds deferred: must answer 1");
    use(1); set64(scene + NODE_COUNT, 1ull << 32); memset(scene + NODES, 0, sizeof(void *));
    CHECK(layers_in_scene(1 << 23) == 1, "a size (upper word) without an array: must answer 1");
    use(3); memset(scene + NODES, 0, sizeof(void *));
    CHECK(layers_in_scene(1 << 23) == 1, "a size without an array: must answer 1");
    // the frame's drawn meshes: the scene's intermediate renderers (+0) and the cameras' lists
    node(0, 1, 0); use(1);
    irnode(irnodes[0], 23); list(scene, irnodes[0], 1);
    CHECK(layers_in_scene(1 << 23) == 1, "a mesh drawn for the frame on layer 23 (the scene's list)");
    CHECK(layers_in_scene(1 << 5) == 0, "the drawn mesh is on 23 only");
    use(1); mgr_empty();
    irnode(irnodes[1], 23); list(cam_list, irnodes[1], 1);
    set32(buckets[2], 0x1234560u); { void *l = cam_list; memcpy(buckets[2] + MGR_VALUE, &l, sizeof l); }
    CHECK(layers_in_scene(1 << 23) == 1, "a mesh drawn for one camera on layer 23");
    set32(buckets[2], 0xfffffffeu);
    CHECK(layers_in_scene(1 << 23) == 0, "an erased bucket's list: not looked at");
    set32(buckets[2], 0xfffffffcu);
    CHECK(layers_in_scene(1 << 23) == 1, "a real hash 0xfffffffc: its list counts");
    list(cam_list, NULL, 2);
    CHECK(layers_in_scene(1 << 23) == 1, "a camera's list with a size and no array: must answer 1");
    list(cam_list, irnodes[1], 0);
    CHECK(layers_in_scene(1 << 23) == 0, "an empty camera list");
    memset(buckets[2] + MGR_VALUE, 0, 8);
    CHECK(layers_in_scene(1 << 23) == 0, "a bucket without a list");
    mgr_empty(); set32(mgr + MGR_MASK, 13);
    CHECK(layers_in_scene(1 << 23) == 1, "a mask that is not a multiple of 8: must answer 1");
    mgr_empty(); memset(mgr + MGR_BUCKETS, 0, 8);
    CHECK(layers_in_scene(1 << 23) == 1, "no buckets: must answer 1");
    mgr_empty();
    g_get_irmgr = no_scene;
    CHECK(layers_in_scene(1 << 23) == 1, "no manager: must answer 1");
    g_get_irmgr = fake_mgr;
    g_get_scene = no_scene;
    CHECK(layers_in_scene(1 << 23) == 1, "no scene: must answer 1");

    // check mode: Unity's test (a model of IsNodeVisibleFast as read: layer bit, scene bits, renderer, bit 29, LOD)
    // must find nothing wherever ours answers 0; toggle mode gives 1 every other block of frames
    g_get_scene = fake_scene; g_get_irmgr = fake_mgr; mgr_empty(); g_visible = model_visible; g_check = 1;
    node(0, 1, 0); node(1, 0, 23); node(2, 1, 9); use(3);
    for (int mask = 0; mask < 32; mask++) layers_in_scene(1 << mask);
    irnode(irnodes[0], 23); list(scene, irnodes[0], 1);
    for (int mask = 0; mask < 32; mask++) layers_in_scene(1 << mask);
    CHECK(g_wrong == 0, "check: %lu empty answers where the model finds a node", g_wrong);
    use(3); set32(nodes[2] + 0x20, 1u << 29);              // node 2 pending removal: ours keeps it present
    CHECK(layers_in_scene(1 << 9) == 1 && g_kept >= 1, "check: a node pending removal kept at 1 (%lu)", g_kept);
    g_check = 0; set32(nodes[2] + 0x20, 0);
    g_toggle = 2; g_registered = 1; g_forced = 0; use(3);
    int seen0 = 0, seen1 = 0;
    for (int f = 0; f < 8; f++) { if (layers_in_scene(1 << 23)) seen1++; else seen0++; unitylayers_frame(); }
    CHECK(seen0 == 4 && seen1 == 4 && g_forced_n == 4, "toggle:2: %d empty, %d forced (%lu)", seen0, seen1, g_forced_n);
    g_toggle = 0; g_forced = 0;

    // registration: once, after Unity's own first call, only with the scene function
    g_get_scene = fake_scene; nicalls = 0; g_registered = 0; r_add = NULL;
    f = unitylayers_dlsym_hook("il2cpp_add_internal_call", (void *)f_add);
    CHECK(f == (void *)w_add, "il2cpp_add_internal_call not wrapped");
    CHECK(unitylayers_dlsym_hook("il2cpp_add_internal_call", f) == f, "wrapped twice");
    CHECK(unitylayers_dlsym_hook("mono_add_internal_call", (void *)f_add) == (void *)f_add, "a second registration path wrapped");
    CHECK(unitylayers_dlsym_hook("il2cpp_runtime_invoke", (void *)f_add) == (void *)f_add, "another symbol changed");
    ((add_icall_fn)f)("UnityEngine.Object::Destroy", NULL);
    ((add_icall_fn)f)("UnityEngine.Object::Instantiate", NULL);
    CHECK(nicalls == 3, "%d calls registered, want 3", nicalls);
    CHECK(nicalls >= 2 && !strcmp(icalls[1], "UaHost::LayersInScene"), "LayersInScene not registered after Unity's first");
    // the 32-bit-era path: mono_add_internal_call alone
    nicalls = 0; g_registered = 0; r_add = NULL;
    f = unitylayers_dlsym_hook("mono_add_internal_call", (void *)f_add);
    ((add_icall_fn)f)("UnityEngine.Object::Destroy", NULL);
    CHECK(nicalls == 2 && !strcmp(icalls[1], "UaHost::LayersInScene"), "mono_add_internal_call: not registered");

    if (fails) { printf("unitylayers: %d FAILED\n", fails); return 1; }
    printf("unitylayers: OK (%lu questions, %lu answered empty)\n", g_asked, g_empty);
    return 0;
}
