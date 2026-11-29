# The handheld quality profile

A desktop build keeps the quality its PC players chose: most often the Ultra or High level of its
QualitySettings, a URP asset made for a desktop GPU (4096x4096 shadow atlases, 4x MSAA, SSAO at
full resolution with a three-pass blur), the Standard shader's desktop SubShader. An Android build
of the same project would have started from Unity's Android defaults (the Medium level: one pixel
light, hard shadows, no MSAA) and a mobile URP asset. On a handheld (the RG34XX-SP: a single-core
Mali-G31, every game below 60 fps GPU-bound) the converter's `quality` step makes the picture cheaper
by default, the way such a build would, and leaves the game play as it is. Since 2026-11-08 that is
the profile on every handheld, not only those with 1 GB of RAM, and no setup question offers the PC
picture (the ports' rule: [porting.md](porting.md#the-games-own-options-lowest-and-the-games-rules-kept)).

    pmu convert <data> --config game.json        # with "steps": [..., "quality"]
    "quality": {"profile": "auto"}                             # auto (default) | handheld | full

The rule it follows (the user's, 2026-10-24, the lowest picture on every handheld since 2026-11-08):
the sacrifices may be visual, never game play. So it never changes timing, physics, scripts or what the player is told, and nothing the
player needs to see may disappear:

- no LOD bias or maximum LOD level (a LODGroup's last, culled transition would come earlier), no
  layer cull distances, no shadow distance (shadows keep showing where things are, also far away);
- shadows stay on where they are, made cheaper (a smaller map, hard instead of soft);
- lights stay lights: point lights beyond the per-pixel budget are lit per vertex (or by spherical
  harmonics past four), as Unity's forward path does for any light over its budget; spot lights and
  lights with shadows or a cookie stay per pixel (they are made Important), since a light without a
  cone or a shadow would light what the player should not see;
- post effects that the game's own code or its animations drive (a damage flash in a chromatic
  aberration, a focus pull in depth of field) are left as they are, with the volumes they are in;
- no shader variant the build stripped is ever asked for: a setting is changed only where the
  converted data has the variant it needs (the converter knows every program's keywords), so Unity
  never falls back to another variant. Changes that keep the keywords (downsampling, a blur that is
  another pass of the same shader, shadow resolution, a uniform) are always safe.

## What it changes

| | what | where | condition |
|---|---|---|---|
| built-in | pixel lights per object at most 1 (`pixelLightCount`); Auto spot lights and lights with shadows or a cookie Important | QualitySettings (every level), the scenes' and prefabs' Light components | ForwardBase passes with `VERTEXLIGHT_ON` variants in the data |
| built-in | soft shadows hard (`shadows` 2 -> 1) | QualitySettings | every `SHADOWS_SOFT` variant has its hard twin |
| built-in | shadow resolution at most Medium (`shadowResolution`, lights' own), cascades at most 2 | QualitySettings, Light components (the data's and, since 2026-11-28, those in asset bundles under StreamingAssets: a stage's scene bundle holds its sun) | (no variant changes from 4 to 2 cascades) |
| built-in | MSAA off, anisotropic filtering per texture (not forced), soft particles off | QualitySettings | |
| built-in | the Standard shaders' LOD-150 SubShader first (below) | Shader (`Standard`, `Standard (Specular setup)`, `Standard (Roughness setup)`, `Autodesk Interactive`) | forward rendering (no deferred tier or camera); that SubShader has GLES3 programs for its forward, forward-add and shadow passes |
| URP | MSAA off (`m_MSAA` 1), shadow atlases at most 2048 (main and additional lights), soft shadow quality Low (URP 14+) | UniversalRenderPipelineAsset (every one in the data) | soft shadow quality: where it is a uniform, or `_SHADOWS_SOFT_LOW` variants exist |
| URP | SSAO downsampled, its blur Kawase (one pass), the fewest samples a compiled variant has (URP 14+; URP 10 - 12: at most 4) | the SSAO renderer feature's settings | the Kawase pass, and for the sample count every keyword set the current one is compiled with |
| URP | chromatic aberration, lens distortion and motion blur off (film grain stays: one fetch in the uber pass, and it dithers dark gradients that band without it) | volume profiles' components | the game's code and animations do not drive volumes; not for an IL2CPP build (its code is native: whether it drives volumes cannot be read) |
| opt-in | HDR targets R11G11B10 instead of FP16 (`hdr_format`) | GraphicsSettings tiers | an image effect that keeps data in the alpha channel breaks |
| opt-in | URP render scale (`render_scale`, e.g. 0.75) | UniversalRenderPipelineAsset | |

Each item can be switched off in the config (`quality.<item>`; `null` or `false`): `pixel_lights`,
`shadow_resolution`, `hard_shadows`, `shadow_cascades`, `msaa`, `anisotropic`, `soft_particles`,
`standard_lod150`, `urp_shadow_resolution`, `urp_soft_shadows`, `ssao`, `post` (a list of component
names); `ram_mb` (unset) makes `auto` the handheld profile only where MemTotal is at most that many
MB (a 1 GB handheld has 900 - 1000 MB, a 2 GB one about 1900): for a port whose game was measured to
keep its frame rate with its own picture on bigger handhelds. The step logs each change, and each thing it found and left alone, with why
(`quality: kept: ...`).

### The Standard shader's LOD-150 SubShader

Unity's `Standard.shader` (its built-in shader source is MIT licensed) has two SubShaders: LOD 300
(`#pragma target 3.0`) and LOD 150 (`#pragma target 2.0`, `skip_variants SHADOWS_SOFT
DIRLIGHTMAP_COMBINED`). Below shader target 3.0 `UnityPBSLighting.cginc` takes `BRDF3_Unity_PBS`
(a lookup-texture specular), and `UnityStandardConfig.cginc` turns off box projection, reflection
probe blending, detail normal maps and parallax: Unity's mobile class of Standard, which a desktop
build compiles too and never uses, since Unity takes the first SubShader the GPU runs. The step
moves the LOD-150 SubShader first (the programs are referenced by blob index, so the order is free);
it has no deferred pass, so only for forward rendering. What changes: the specular response, no
box-projected or blended reflections, no parallax or detail normals, hard spot and point shadows.

### URP's assets: type trees from the game's assemblies

URP's settings are MonoBehaviours (ScriptableObjects), whose fields a desktop build's files carry
without type trees. `monotree.py` builds them from the class metadata in the game's own `Managed/`
assemblies (pure Python, `clrmeta.py`), by Unity's serialization rules (public or `[SerializeField]`
instance fields that are not readonly or `[NonSerialized]`, base classes first; primitives, strings,
enums as their underlying type, UnityEngine.Object references as PPtrs, Unity's value types,
`[Serializable]` classes and structs inline, arrays and `List<T>`, generic field types from 2020.1;
1- and 2-byte fields, strings and arrays padded to 4 bytes). A tree is used only when it reads its
object's bytes exactly, every one of them, and the object is written back with that same tree, so a
rule it gets wrong shows up as an object left alone, never as a wrong edit. Not built:
`[SerializeReference]` fields and the native classes with layouts of their own (AnimationCurve,
Gradient, GUIStyle): those objects are left alone (none of the ones the profile edits has them).

Checked on the five URP games of the benches below (Unity 2019.3 - 6000.6; `tests/test_quality.py`'s
opt-in corpus test): 4,516 of their 4,524 MonoBehaviours read exactly (the other 8 have AnimationCurve
or `[SerializeReference]` fields), and where TypeTreeGeneratorAPI (K0lb's, MIT; a Mac-side check,
not a dependency) reads them too the values are the same, but for what that package misreads: its
MonoBehaviour base reads `m_Script` from the wrong offset, and it reads a `List<string>` as one
string (URP 17's `SerializedDictionary` keys, a dialogue box's lines, FMOD's platform properties,
an options stepper's options).

### IL2CPP builds: type trees from the build's metadata

An IL2CPP build has no `Managed/` assemblies: its classes are in
`il2cpp_data/Metadata/global-metadata.dat` (names, type definitions, fields, nested types, generic
parameters, custom attribute data), and the types its fields have are a table in the game's binary
(`GameAssembly`). androiddata's `il2cppmeta` reads both and makes each image an assembly in memory
(clrmeta's synthetic assemblies: TypeDef, Field with its signature, NestedClass, GenericParam,
TypeRef / AssemblyRef / TypeSpec, the fields' custom attributes as CustomAttribute rows), and monotree
builds its trees from those as from a Mono build's files, by the same rules and with the same check
(a tree is used only when it reads its object's bytes exactly). Layouts as Il2CppDumper (MIT) reads
them; [il2cpp_dumper](https://github.com/rodroidmods/il2cpp-dumper-rs) (Rust) was looked at and not
used (its licence reads GPL-3.0 and MIT in two places). Read: metadata version 31 (Unity 2022.3 -
6000.0); a 64-bit Mach-O (macOS GameAssembly.dylib: a universal file's arm64 slice, else x86_64;
classic dyld info) or a 64-bit little-endian ELF (Linux GameAssembly.so, Android's libil2cpp.so;
aarch64 or x86_64; its RELATIVE relocations are the pointers it holds). The metadata registration
is the `g_MetadataRegistration` symbol where the binary keeps it, else found in its data segments
(Il2CppDumper's search: the words that count the field offset tables and the type sizes, both the
metadata's type count), and it must name as many of those as the metadata has types. Not read yet:
other metadata versions, PE (`GameAssembly.dll`), 32-bit binaries, packed relocations, chained
fixups: the step then keeps those objects ("IL2CPP types not read: ..."). The post effects stay in
an IL2CPP build (table above).

Checked against the assemblies an IL2CPP build was made from (convert's opt-in test
`il2cpp_trees_match_assemblies`, `PMU_MONOTREE_CROSS=<Managed>:<metadata>:<binary>[:<assembly>]`):
Hollow Knight's own IL2CPP build (Unity 6000.0.61f1's player, metadata 31, a stripped arm64
libil2cpp.so) against its linked assemblies: every class's tree the same, node for node:
Assembly-CSharp 3,381 classes (167,720 nodes; 34 refused by both), Assembly-CSharp-firstpass 83,
UnityEngine.UI 200, PlayMaker 145.

Dave the Diver (6000.0.52f1, IL2CPP, URP 17; 2026-11-09): its 8 URP assets and 3 volume components
in `globalgamemanagers.assets` were "not read" before; now all read exactly: 2x MSAA off in the two
assets that had it (JDLCRenderPipelineAsset, UniversalRP-HighQuality), soft shadow quality to Low in
all 8 (High or Medium before); its default profile's motion blur, chromatic aberration and lens
distortion stay (IL2CPP). Its URP runtime image as an assembly: 560 types, 3,591 fields. None of its
3,967 bundles holds a URP asset's type tree (one holds a renderer data's).

## At run time: ua_host keeps the caps

A game that sets quality itself while it runs (an options menu: `QualitySettings.antiAliasing = 4`)
would undo the caps. The step writes the QualitySettings caps it applied into the conversion's
journal, android-data copies them into `android_package.json` (`"quality": "msaa=0,pixel_lights=1,..."`),
and ua_host wraps those setters and getters as libunity registers them (runtime/host/quality.c, as
framerate.c does for the frame rate): Unity gets min(the game's value, the cap), the game reads back
the value it set. After each frame the values Unity holds are checked again, since a quality level
change (`SetQualityLevel`) sets them without setter calls. `UA_QUALITY=off` turns the run-time caps
off (the data keeps what the setup chose), `UA_QUALITY=<caps>` sets others ([runtime.md](runtime.md)).
A game reads back its levels' values as the profile left them, and the values it sets as it set them.

## In a port

`port new` puts the step into `convert.steps` with `profile = "auto"`: the handheld profile on every
handheld. It asks no question (until 2026-11-08 a `PICTURE` question offered the PC picture; a port
that still has one in its `port.toml` should drop it). A porter who measured that bigger handhelds keep
their frame rate with the game's own picture sets `quality.ram_mb`.

## Measured on the handheld

The six GPU-bound games of [games.md](compat/games.md#handheld-benches-rg34xx-sp-2026-10-23), each
folder packed as before (the same converter, the same `ua_host`), its APK once as it was and once
with the step's output in it; the bench plans of profiling.md's
[six games](profiling.md#six-more-gpu-bound-games-pass-by-pass-2026-10-23), from a first launch,
every run from a cool start (CPU and GPU at most 50 C), the two kinds interleaved in one hold.
What the step changed in each:

| game | changed |
|---|---|
| Arthur's Nightmare (2017.3, built-in forward) | Ultra (the current level): 4 -> 1 pixel lights (27 point lights, no shadows, lit per vertex; the spot light, with soft shadows, made Important), soft -> hard shadows, shadow resolution High -> Medium, 4 -> 2 cascades, 2x MSAA off, anisotropic per texture, soft particles off; the same caps on the other levels; `Standard`'s LOD-150 SubShader first |
| Phasing Gun (6000.6, URP 17) | the URP asset: main light shadow atlas 4096 -> 2048 (four cascades of 1024), soft shadow quality High -> Low; SSAO downsampled, bilateral blur (3 passes) -> Kawase (1); the samples stay Medium (the only count compiled); motion blur, chromatic aberration and lens distortion off (all at intensity 0 already: no visible change); anisotropic per texture |
| The Third Eye (2022.2, URP 14) | High Fidelity's asset: 4x MSAA off, shadow atlases 4096 -> 2048 (nothing casts shadows there), soft shadow quality Medium -> Low; its SSAO downsampled, Kawase blur, samples High -> Low with normals rebuilt from depth (the Balanced asset's variant, compiled); QualitySettings 4x MSAA off |
| White Mirror (2021.2, URP 12, 2D) | 2x MSAA off (asset, QualitySettings). Its post effects stay: its code drives depth of field and chromatic aberration (a VolumeController), and Cinemachine's volume settings are in its scenes |
| Cell Machine (2019.3, URP 7) | chromatic aberration and lens distortion off (its two volume profiles) |
| Chapéu de Papel (2022.3, URP 14) | soft shadow quality Medium -> Low; QualitySettings shadow caps (URP ignores them). Its post effects stay: its code drives volumes |

Frame rates (fps over the measured seconds, the runs in the order they ran; the GPU at 696 MHz in
99 - 100 % of every run's seconds unless noted):

| game | where | as the PC build has it | handheld profile | memory (the game's resident set, MemAvailable at the end) |
|---|---|---|---|---|
| Arthur's Nightmare | the 3D room | 12.9, 12.9 | **42.4, 42.3 (+229 %)**; frames over 50 ms 448 / 432 -> 3 / 2 in 35 s | 258 / 261 -> 250 / 252 MB; 641 / 639 -> 650 / 647 MB |
| Phasing Gun | first scene | 11.8, 11.7 | **31.9, 31.9 (+171 %)** | 284 / 288 -> 238 / 236 MB (the 4096x4096 shadow atlas, 64 MB, is 16 MB at 2048); 620 / 616 -> 661 / 659 MB |
| The Third Eye | first scene | 34.2, 34.2 | **50.3, 50.8 (+48 %)** with film grain off too (the first build of the profile); the main thread is the limit then (UnityMain 94 % of a core, from 65 %), and the GPU governor runs the Mali at 420 - 504 MHz in 90 % of the seconds (696 MHz in every second before) | 264 / 267 -> 253 / 255 MB; 633 / 630 -> 640 / 632 MB |

Arthur's Nightmare item by item (one run each, the GPU at 696 MHz in 99 - 100 % of the seconds): the
Standard shader's LOD-150 SubShader alone 23.0 fps; everything but it 23.1; everything but the pixel
light cap 33.5 (the room keeps its dark look: the point lights stay per pixel); all of it 42.4. Its
traced frame (`UA_GL_TRACE_GPU=3`, serialized): 81.7 -> 26.2 ms of GPU work; the forward pass 65.2 ->
15.9 ms (132 -> 104 draws: no additive pass for the point lights), the spot light's shadow map 1024
-> 512 (2.8 -> 1.3 ms), the copy back into the camera's target 4.2 -> 2.0 ms (no 2x MSAA RGBA16F
target), and 2017.3's MSAA present path gone (7 -> 6 passes).

The pictures (static-frame shots of the same plan, judged by eye; these changes are visual by
design, never claimed identical):

- **Phasing Gun**: the same picture; no pixel of the first scene differs by more than 11/255 (the
  far shadows' edges a little coarser).
- **Arthur's Nightmare**: the title the same; the 3D room lit differently. The 27 point lights, lit
  per vertex, spread their light over whole wall polygons (Unity's vertex attenuation is softer than
  its per-pixel falloff): the back wall and the door show where the PC picture is dark; the
  flashlight (the spot light, per pixel), the outlines of the objects to collect and the HUD are as
  before. The biggest look change of the profile: `pixel_lights = null` keeps the per-pixel point
  lights (33.5 fps instead of 42.4, above).
- **The Third Eye**: the dark room the same but for its vignette, whose 8-bit steps showed as a hard
  ellipse once film grain was off in the first build; film grain is now kept by default (its
  frame rate with grain kept was not measured again).

Not measured (stopped to save device time): White Mirror, Cell Machine (already at the 60 fps
refresh rate with `UA_GL_MEMO`), Chapéu de Papel (its frame is UI overdraw: nothing of the profile
applies), the single items of the URP games, URP render scale against ua_host's display scaling,
and the run-time caps of quality.c on the handheld (unit-tested: `runtime/host/test/test_quality.c`).
None of the six games calls a QualitySettings setter (their assemblies reference none).

Lights in asset bundles (2026-11-28): the quality step caps the lights in every asset bundle under StreamingAssets
to the shadow resolution cap only; their URP data and cameras are still not looked at. A bundle light's render mode is
NOT changed: Enter the Gungeon's Breach "FACE COOKIE" spot light went Auto -> Important under the data's rule and lit
30.5 % of the room's pixels differently (max 107), since an Auto light at the game's own pixel light count can be the
one that was per vertex. (The data's rule, an Auto spot, shadowed or cookie light made Important where the pixel light
count is lowered, stays for the data's lights.)
How that was seen: inside one muOS run, the frame frozen (`UA_LOCKSTEP=hash` with `UA_LOCKSTEP_FREEZE=<file>`,
`UA_LOCKSTEP_SETTLE=0`), screenshots with a test-only bench hook switching `light_edit`'s rule on and off for every
loaded light (`Resources.FindObjectsOfTypeAll<Light>`): frozen frames with the same setting 0 pixels apart, the toggle
46,870 of 153,600 in the Breach and 0 in the Keep's busiest room (its 5 changed spot lights not drawn). Gungeon's
replays are not deterministic (lockstep.md), so a picture change of one setting is checked this way, within a run.
With the shadow resolution cap only, no Gungeon bundle light changes (none has its own resolution over Medium): the
set-up install is byte for byte RC f's in every bundle.
Bomb Rush Cyberfunk's prelude and square suns had their own Very High resolution over the capped quality level: a
4096x2048 shadow map of 48 MB on the 1 GB G350 (render textures in the first level 57 -> 12 MB).

What did not go in: realtime reflection probes off (a mirror can show the player things), LOD bias
(moves the culled transition), shadow distance, Bokeh depth of field to Gaussian (another focus;
White Mirror's game code drives its depth of field), bloom quality (no game here had it on where
it mattered).

## Picture changes no one sees (2026-11-27)

The rule for every Unity port since 2026-11-26: a picture change is allowed when a person cannot see it on the
handheld (3.5 - 4 inch, 640x480 / 720x480); the game play never changes. Candidates are the options that
were off only because they are not exact. Bar per option: the same frames with and without it, several
scenes per game; per frame PSNR, SSIM, the largest difference and the pixels off by more than 8 of 255; the
worst frame and its worst region looked at side by side; SSIM >= 0.99 and nothing a person would see; when
in doubt it stays off; then the gain measured on muOS.

How the frames are made: one GL trace with pixels (`UA_GL_REC=census UA_GL_REC_FILE_PIXELS=1`, the clock
fixed by `UA_LOCKSTEP=hash`) replayed twice through the handheld's own Mali (`glreplay --hash-swap-only
--hash-step N --hash-dump`), once plain and once through ua_host's own layers (`UA_GL_RENAME=near
UA_GL_SAMECLEAR=1` in glreplay's environment: profiling.md, "Pictures compared call by call"); the window
before each swap compared with `picdiff frames` (setup-rs/crates/picdiff). The Mali replays one trace
the same every time (0 differences, above), so every difference is the option's. Textures: the textures
step run on the Hollow Knight sample (80 textures) at each setting with `PMU_CPU_DUMP` (each level as given
and as its ASTC decodes), compared with `picdiff tex` (per texture against the source and against today's
setting, the worst 6x6 block, crops of the worst ones).

| option | gain | worst measured | verdict |
|---|---|---|---|
| `UA_GL_RENAME=near` + `UA_GL_SAMECLEAR=1` | none in the game today (below) | the picture, replayed: City of Tears 49 frames, SSIM >= 0.99994, at most 6 of 255, 0 pixels over 8; King's Pass 24 frames (2700 - 3295), SSIM >= 0.99994, at most 6, 0 over 8; Gruz Mother (Hall of Gods) 24 frames in the fight (3700 - 4295), SSIM >= 0.99988, at most 9, at most 2 pixels over 8 in a frame, 10 % of the pixels off by 1 - 6; side by side, also 4x: not visible. One copy left out a frame (the brightness pass: the grab copies are gone with `grab_fetch`, the blur's copy back with `ASMPATCH_HK_BLUR=off`) | **stays off**: the picture passes, the game does not gain (below) |
| textures `quality = "fast"` (instead of medium) | texture time -33 % (setup-speed.md) | against medium: all texels 34.21 -> 33.68 dB; 65 of 80 textures lose in their worst 1 % of blocks (by 0.73 dB on average, at most 3.7 dB); 38 of 80 under SSIM 0.99 against medium (lowest 0.963); worst blocks from about 30 dB to 14 - 20 dB: a 6x6 block of the wrong alpha sticking out of a sprite's edge, a light streak broken into blocks | fails: stays medium |
| textures `tiers` (#29's medium tiers) | texture time -25 % (setup-speed.md) | all texels 34.21 -> 34.17 dB; 29 textures lose in their worst 1 % (0.31 dB on average, at most 1.7); 18 of 80 under SSIM 0.99 against medium (lowest 0.957); worst blocks 23 - 28 dB -> 14 - 20 dB, the same kind of block errors in light streaks | fails: stays off |
| `shaders.grab_fetch` | King's Pass +8 % (+11 % passes) | not measured here: Hollow Knight already ships it (`"always"`, the port's own decision); it needs two converted data sets to compare | open |

Why `UA_GL_RENAME=near` stays off although its picture passes (muOS, Hollow Knight 64-bit with the port's settings,
King's Pass, A B A B from 50 C, fps from 50 s on):

- With the port's `UA_GL_REC=auto` it is not in the call path at all: the recorder is put together first and turns
  itself off at the first swap where no present thread runs (the fbdev handhelds), and while it is on, ua_host
  leaves `UA_GPU_IDLE`, `UA_GL_RENAME` and `UA_GL_SAMECLEAR` out ("[host] UA_GL_REC is on: ..."). 55.35 / 55.38 fps
  without, 55.51 / 56.60 with: 0 copies left out. (A change that decides `auto` before the layers are put
  together, from the display path, is in /Volumes/Unity3/work/nearpic/glrec-auto-early.patch, not committed.)
- With `UA_GL_REC=0` in both runs: 57.61 / 57.16 fps without; with it, in the game (the port's `UA_GL_ARENA`,
  `UA_GL_SPEC`, `UA_GLES_POOL` under it) the probe of the brightness pass found it "close to a copy" 138 times
  in a row and never left it out: King's Pass at 5 fps (each probe reads back). The replay, with the driver
  right under it, settles after three probes; in the game something under it (or the draw's inputs) makes the
  same draw new every time. Not followed further: King's Pass is at 57 - 60 fps without it, and one pass is all
  it could leave out. (The other run with it, 60.00 fps, never left the title: its heap stayed at 96 MB; not a
  result.)

So: the picture bar is met, but there is nothing to gain and a stall to fix first; it stays opt-in.

Pictures (Mac work drive, not in the repository): /Volumes/Unity3/work/nearpic/cmp/{city,kp,gg}/worst-frame.png and
worst-crop.png; /Volumes/Unity3/work/nearpic/cmp/tex-fast/crops/, tex-tiers/crops/ (source | medium | the
option, 8x), the tables cmp/tex-*/tex.tsv.

## Scale and block at equal memory (2026-11-28)

The question: at the textures' memory a port has today, is another pair of scale and ASTC footprint a better
picture, chosen per game or per texture at setup? The Mali-G31 (H700, RK3326) samples ETC1/ETC2/EAC and ASTC
LDR only, so the bits on the GPU stay ASTC; what can change is the size a texture is scaled to and its block.

Two facts frame it:

- **Unity has square ASTC footprints only** (TextureFormat 48 - 59: 4x4, 5x5, 6x6, 8x8, 10x10, 12x12, RGB and
  RGBA). 5x4, 6x5, 8x5 and 8x6 exist in GL but no Unity build can name them, so they are not candidates.
- **Every ASTC block is 128 bits.** At the same bytes two settings have the same number of blocks, so the grid
  of blocks on the screen is the same (Cuphead's 4x4 at 0.375 and 8x8 at 0.75 both draw a block over ~7 screen
  pixels). What differs is only how much of the source a block keeps, and how far the texture is scaled away
  from the size the screen draws it at.

How it was measured: `texcodec/examples/rdsweep.rs` (developer tool, not in the setup). Each texture of a
sample, decoded at its full size (`PMU_CPU_DUMP` of a textures run at scale 1), is scaled as the step scales it,
encoded as the step encodes it (guided, the port's quality), decoded, and brought to the size the screen draws
it at (`view`: screen pixels per source texel; Lanczos down with mipmaps, bilinear up, `RD_NOMIPS=1` bilinear
also down for a port with `mips = "drop"`); then compared over grey with the source brought to the same size.
PSNR over all screen pixels, SSIM (luma, 8x8 windows), the mean over textures of the worst 8x8 screen tile.
`view` is from the game's own data: Hollow Knight's camera (orthographic size 8.71, 64 pixels a unit) shows
1115 texels a screen height and the port draws 360 lines: 0.33; Cuphead's cameras (3.6 at 100 a unit, or 360
at 1) show 720 texels a height, drawn at 480: 0.67.

**Hollow Knight** (the 80-texture sample, medium, mips kept; bytes of the first levels):

| setting | bytes | view 0.33: PSNR | SSIM | worst tile | view 0.44: PSNR | SSIM |
|---|---|---|---|---|---|---|
| 0.25 @ 4x4 | 6.07 MB | 30.04 | 0.9677 | 27.3 | 28.55 | 0.9535 |
| 0.3125 @ 5x5 | 6.04 MB | 32.53 | 0.9822 | 28.1 | 30.56 | 0.9719 |
| **0.375 @ 6x6 (today)** | 6.04 MB | **36.94** | **0.9938** | 30.4 | 32.11 | 0.9807 |
| 0.5 @ 8x8 | 6.02 MB | 36.63 | 0.9932 | 30.0 | 34.77 | 0.9893 |
| 0.625 @ 10x10 | 6.02 MB | 36.53 | 0.9930 | 29.5 | 34.85 | 0.9895 |
| 0.75 @ 12x12 | 6.02 MB | 36.18 | 0.9924 | 29.1 | 34.58 | 0.9888 |
| 0.375 @ 4x4 (before 11-12) | 13.57 MB | 42.58 | 0.9981 | 36.5 | 33.39 | 0.9859 |
| 0.75 @ 6x6 | 24.07 MB | 46.70 | 0.9992 | 39.7 | 44.95 | 0.9988 |
| 1.0 @ 8x8 | 24.07 MB | 46.65 | 0.9993 | 40.5 | 44.89 | 0.9989 |

At the screen Hollow Knight draws, today's 0.375 @ 6x6 is the best of the equal-memory settings; 8x8 at 0.5 is
0.3 dB behind. Full size at 8x8 or 0.75 at 6x6 are better pictures (+9.7 dB) but four times the memory, not an
equal-memory choice. (Were the world drawn at 480 lines, 0.5 @ 8x8 would win by 2.7 dB.)

**Cuphead** (38 textures, every fifth of the sample's 193 without the text ones, fast, no mipmaps as the port
ships them):

| setting | bytes | view 0.67: PSNR | SSIM | worst tile | view 0.53 | view 0.44 | view 0.33 | view 0.25 |
|---|---|---|---|---|---|---|---|---|
| **0.375 @ 4x4 (today)** | 9.16 MB | 29.95 | 0.9669 | 28.3 | 31.25 | 32.89 | 36.80 | **39.78** |
| 0.46875 @ 5x5 | 9.16 MB | 31.82 | 0.9773 | 30.3 | 33.56 | 35.57 | **38.37** | 36.01 |
| 0.5625 @ 6x6 | 9.16 MB | 33.32 | 0.9822 | 31.5 | 35.19 | **36.92** | 37.03 | 33.96 |
| **0.75 @ 8x8** | 9.15 MB | 34.52 | **0.9843** | **32.6** | **35.80** | 36.23 | 34.51 | 29.38 |
| 0.9375 @ 10x10 | 9.15 MB | **34.62** | 0.9839 | 32.1 | 35.42 | 35.29 | 33.40 | 30.81 |
| 0.375 @ 6x6 (rejected as "messy") | 4.07 MB | 29.25 | 0.9581 | 27.8 | 30.34 | 31.64 | 34.43 | 36.54 |
| 0.5625 @ 8x8 | 5.15 MB | 31.38 | 0.9713 | 29.6 | 32.66 | | | |
| 0.75 @ 10x10 | 5.90 MB | 32.34 | 0.9753 | 30.4 | 33.45 | | | |

At the screen Cuphead draws (0.67) its textures are magnified 1.8x today: 0.75 @ 8x8 is +4.6 dB (SSIM 0.967 ->
0.984, the worst tile +4.3 dB) at the same memory, and 0.5625 @ 8x8 is still +1.4 dB at 56 % of it. The 6x6 at
0.375 its player rejected measures worse than today's 4x4 (-0.7 dB), as he saw. Which setting wins moves with
`view` (the table's right side): the scale that wins is the one nearest the screen's texel density, the block
then follows from the memory; without mipmaps a texture much bigger than the screen draws it aliases (0.75 @ 8x8
at view 0.25: 29.4 dB).

**Per texture (a rate-distortion chooser): not worth building.** The best per-texture pick over the
equal-memory set at the same total bytes (a Lagrangian over every texture's measured error, an upper bound for
any chooser) beats the best single setting by 0.04 dB (Hollow Knight, 0.33: 36.98 against 36.94), 0.07 (0.44),
0.01 - 0.02 (Cuphead, every view). The per-texture difference that matters is the screen density each texture is
drawn at (a full-screen overlay is drawn at 0.7 in Cuphead, a far background smaller), which the pixels do not
tell at setup. So the choice is one pair per game: scale nearest the screen density, block from the memory.

Encode time (Cuphead sample, Mac, arm64 container, the textures step alone): 0.375 @ 4x4 9.4 s (23.8 s with
another session's builds running), 0.5625 @ 8x8 23.5 s, 0.75 @ 8x8 46.2 / 49.5 s, 0.9375 @ 10x10 60.8 s. The
4x4 blocks are a third written by the guided pass (fitted 29.9 %), which fits 4x4 only; 8x8 at 0.75 encodes four
times the texels through astc-encoder: about 2 - 5x the step's time.

On the handheld (Knulli RG34XX-SP, 64-bit build, 2026-11-28): Cuphead's Forest Follies with its three atlas bundles
(`atlas_platformingforestlevel`, `atlas_forest_common`, `atlas_player`) converted from the Mac data at A = 0.375 @ 4x4
and B = 0.75 @ 8x8 (the port's other settings), each put into a copy of the installed main OBB; R = the installed
release. One hold, R A B A B, each run cooled to 50 C, deterministic (`CUPHEAD_TEST_DETERMINISTIC=1`, seed 1), god
mode, right + shoot for 45 s, a 30 s measure (profrun.sh), Unity's own level shots at frames 120 and 300 compared
with `picdiff frames` against R:

| run | fps | frames over 50 ms | level load | rss | Mali pages | lowest MemAvailable | hottest | picture against R (level shots) |
|---|---|---|---|---|---|---|---|---|
| R (release) | 59.54 | 0 | 6006 ms | 515 MB | 152 MB | 413 MB | 63 C | - |
| A1 | 59.54 | 0 | 5860 ms | 486 MB | 131 MB | 445 MB | 63 C | SSIM 0.9981, 52.5 dB, max 30 |
| B1 | 59.54 | 0 | 5894 ms | 487 MB | 132 MB | 449 MB | 65 C | SSIM 0.9824 - 0.9837, 42.0 - 42.2 dB, max 62: sharper outlines, no broken blocks |
| A2 | 59.54 | 0 | 5880 ms | 487 MB | 133 MB | 449 MB | 64 C | as A1 |
| B2 | 59.54 | 0 | 5896 ms | 486 MB | 132 MB | 455 MB | 65 C | as B1 |

The same frame rate (the scene runs at the panel's 60 here; the GPU's clock stayed at 420 MHz in every run), the same
memory, a level load 0.5 % longer (within the runs' spread). The installed release holds 21 MB more of Mali pages than
A at the "same" settings: the release's atlases were converted with other settings than the sample's config here
(not followed).

The same check on a boss, Djimmi (`FlyingGenie`, its 196 MB background atlas and the plane's: five bundles), R A B A B:

| run | fps | frames over 50 ms | level load | rss | Mali pages | lowest MemAvailable | picture against R (level shots f240, f480) |
|---|---|---|---|---|---|---|---|
| R (release) | 59.55 | 0 | 6715 ms | 588 MB | 214 MB | 342 MB | - |
| A1 / A2 | 59.54 / 59.55 | 0 / 0 | 6653 / 5896 ms | 567 / 561 MB | 194 / 193 MB | 372 / 379 MB | SSIM 0.9977 / 0.9958, 49.1 / 46.2 dB |
| B1 / B2 | 59.54 / 59.54 | 0 / 0 | 5889 / 5885 ms | 563 / 567 MB | 194 / 194 MB | 372 / 381 MB | SSIM 0.9821 / 0.9744, 37.1 / 35.2 dB: sharper outlines and teeth, no broken blocks |

The Knulli's H700 keeps this boss at the panel's 60 too, so the GPU's share is not visible there; the G350 is where
it would be (not run: Cuphead was never installed there and is parked, below).

**Parked on setup time.** The texture step on the BattleXP G350 (the min-spec handheld; Cuphead's 118 MB sample,
`pmu convert --steps textures`, A B C A B C each from 50 C; over ssh, so under the idle governors: the ratios count):
A = 0.375 @ 4x4 with the fast guide 61.4 / 61.9 s, B = 0.75 @ 8x8 303.4 / 311.7 s (5.0x), C = 0.5625 @ 8x8 216.1 /
221.1 s (3.5x; the guide is made for 4x4, so B and C have none: a guide of their own saves about 30 %, as it does for
Hollow Knight's 6x6, which still leaves them at 3.4x and 2.4x). Cuphead's whole texture step is 49 minutes on the
RG34XX-SP, so either would add more than an hour to a setup whose goal is about 10 minutes. Cuphead stays at
0.375 @ 4x4; the choice is made again when the encoder's cost per texel falls (a direct fit of more block kinds:
setup-speed.md).

A first try loaded nothing: bundles converted from the Mac's data say build target 2 (macOS) in their serialized
files, and the Android player refuses them ("The AssetBundle 'atlas_player' can't be loaded because it was not built
with the right version or build target", then a NullReferenceException in AssetBundleLoader; the game sat on its
start screens). A bundle put into an Android port by hand needs android-data's platform patch
(`unityfs::platform::patch_bundle_platform(path, 13)`, android-data.md), as the setup does. The helper also reads
`animclips.txt` beside the OBB (`UA_OBB_DIR`).

Pictures (Mac work drive, not in the repository): /Volumes/Unity3/work/texfmt/shots-cup/<texture>__0.667.ppm
(source | 0.375 @ 4x4 | 0.75 @ 8x8 | 0.5625 @ 8x8, on the screen's size over grey); the handheld runs and their level shots /Volumes/Unity3/work/texfmt/kn/ab1/ (pic/cmp-*/worst-crop.png); the tables
/Volumes/Unity3/work/texfmt/{hk-med,cup-sub-nomips,cup-sub-v667}.tsv, summaries *-agg*.txt.
