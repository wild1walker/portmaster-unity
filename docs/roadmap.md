# Roadmap: Unity games on PortMaster, as many as possible

Goal: one tool set that ports nearly any Unity game to ARM Linux handhelds through PortMaster,
from whatever build the player owns. Status: Cuphead (Unity 2017.4.9f1, Mono, macOS build, 32-bit
ARM) is the first game done end to end.

## Ways in

| the player owns | how it runs | needs |
|---|---|---|
| macOS / Linux desktop build, Mono | the same Unity version's Android player; desktop data converted (GLCore shaders -> GLES3, textures, settings) | Cuphead (2017.4) done; games of 2017.4 - 2022.3 reach their titles on a handheld, 5.6 - 6000.6 in the emulated rig ([compat](compat/README.md)) |
| Windows desktop build, Mono | as above, but the shaders are Direct3D bytecode (DXBC) only | done in the converter (`pmu convert --steps shaders --set shaders.from=d3d11`, Unity's HLSLcc; 5.6 and 2017.3 - 2022.3): six games of 2018.3 - 2022.3 reach their first screens in the emulated rig; not yet run on a handheld |
| the game's own Android build (APK / OBB / AAB), Mono or IL2CPP | as is, on our runtime (32- or 64-bit): `pmu apk` (docs/apk.md) | runtime coverage of that Unity version's Java side and native imports; 2019.4 - 2022.3 Mono and IL2CPP builds run in the emulated rig, arm64-v8a ones on the 64-bit host; 2020.3 - 2022.3 IL2CPP arm64 builds reach their titles on a handheld |
| desktop build, IL2CPP (GameAssembly) | its code is compiled for x86: not portable this way; the game's own **Linux** build runs under box64 instead ([box64-route.md](box64-route.md)) | menus reached in the emulated rig (IL2CPP 2020.3, 2022.3, Unity 6); not yet run on a handheld |
| macOS build, IL2CPP, with an arm64 slice (Apple silicon builds) | GameAssembly's own arm64 code through a Mach-O loader, in the place of `libil2cpp.so` beside the same version's Android player ([macho-route.md](macho-route.md)) | in progress: Dave the Diver (6000.0.52f1) read and measured, nothing run yet |
| Linux build of a version or with plugins the Android route does not take (5.0 - 5.5, 6000.7+; x86-only FMOD/Wwise/...) | the same: the game's Linux x86_64 build under box64, GL through the player's own OpenGL ES mode (`-force-gles` + glxes), Mesa or gl4es | `pmu route` picks the route; see box64-route.md for what is left |
| desktop build, Mono, 64-bit ARM wanted | the game's assemblies compiled with Unity's IL2CPP for the Android player's arm64-v8a variation | `pmu il2cpp` on the porter's PC/Mac (Unity's il2cpp and libil2cpp of that version, Android NDK parts); AOT limits (no Reflection.Emit); 2018.4 - 2020.3 games reach their titles on a handheld |

Unity ships 64-bit ARM Android players only with IL2CPP (2017.4.16+ and 2018.2+); Mono players
are 32-bit ARM in every version.

## Work items

0. **Fast porting**: a finished port in about 5 hours of agent time, token-efficient ([fast-porting.md](fast-porting.md)).

1. **64-bit runtime** (arm64-v8a players): ELF64/AArch64 relocations (RELA, packed Android
   relocations, RELR), bionic arm64 TLS (stack guard slot at tpidr_el0+0x28), setjmp/longjmp,
   64-bit bionic structure layouts, JNI calls with AAPCS64 (no softfp), a native aarch64 host
   build (the handheld's own 64-bit GLES/SDL2, no 32-bit userland needed).
2. **Version coverage**: Android players of the LTS line (2017.4, 2018.4, 2019.4, 2020.3, 2021.3,
   2022.3): their libraries' imports (`pmu-dev elf-imports`, tools/re/survey_player.sh), the Java classes and natives they
   use (`FJ_DUMP`), the startup order, data paths, the OBB/asset-pack layout; IL2CPP
   (`libil2cpp.so`, `global-metadata.dat`) next to Mono.
   Surveyed statically for the last patch of each line: [compat/README.md](compat/README.md)
   (matrix and the prioritized gap list).
3. **Converter coverage**: shader program blob layouts per version, GraphicsSettings and
   MonoManager per version (the engine-module slot count), compressed builds (`data.unity3d`),
   bundles of all versions, Addressables; DXBC shaders (Windows builds).
4. **IL2CPP pipeline** for Mono desktop games on 64-bit ARM: `pmu il2cpp` (docs/il2cpp.md) compiles a
   Mono game with the exact version's il2cpp and NDK parts on the porter's PC/Mac; 2018.4, 2019.4 and
   2020.3 games reach their titles on the arm64-v8a IL2CPP player in the emulated rig, and a 2017.4
   .NET 3.5 game (NDK r13b, the old Mono's class libraries). Left: 2021.x/2022.x (NDK r21d/r23b), 2017.4's
   FMOD output on the 64-bit player, plugins, a port template for the route (2018.4 - 2020.3 have since
   run on a handheld: compat/README.md).
5. **Test corpus**: games across versions and build types, each with a deterministic smoke test
   (load to the first scene, screenshot) in the emulated rig (`tools/emu`) and on a handheld.
6. **box64 route** for the games above ([box64-route.md](box64-route.md)): `pmu route`,
   `tools/box64` (box64/gl4es builds, glxes, test rig), the `box64` route of `pmu port`
   (launcher, on-device setup with the GLES conversion). Left: a handheld run (GLES mode through
   Westonpack's `crusty_x11egl`), Mono AOT for the JIT's first-use cost, 32-bit x86 builds (box64's
   BOX32 ran a 5.3 game in the rig; box86), Unity 6 / 2023 data in the converter for GLES mode.

Each item keeps the rule the Cuphead port follows: the game looks and plays as the original;
anything that changes that is an option, off by default.

Considered and not taken:

- **A mod loader for IL2CPP Android builds** (MelonLoader's Android bootstrap, "LemonLoader": Bogodroid
  loads it with its dependencies, Android's .NET 8 CoreCLR and dobby, as bionic libraries, and calls the
  bootstrap's `JNI_OnLoad`; only that first step is done there). Ports load no mod loader
  ([porting.md](porting.md#community-performance-mods-and-fixes), rule 4): a community speedup goes in
  as a Cecil patch run at setup on the player's own copy. On top of that CoreCLR and the
  Il2CppInterop assemblies MelonLoader generates (Cpp2IL, the first run) need far more memory than a
  1 GB handheld has. For a game ported by the IL2CPP route ([il2cpp.md](il2cpp.md)) the game's
  assemblies are patched (asmpatch) before the compile, which needs no loader at run time.
