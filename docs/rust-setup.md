# The setup's tools in Rust (setup-rs)

Since 2026-11-27 portmaster-unity has no Python: `pmu` (setup-rs: one static aarch64 musl binary) is
the setup's tool on the handheld and the porter's on the computer (`setup-rs/tools/pmu.sh` runs it in
Docker there: "The port packager" below), and crates/devtools' `pmu-dev` holds the developer's tools
that were Python scripts (profiling summaries, generators, device-side monitors: "pmu-dev" below).
The Python converter it was ported from (`convert/pmunity`, run as `pmu <command>` with
PortMaster's `python_3.11` and UnityPy, Pillow, lz4, texture2ddecoder, astc_encoder, guided_astc) is
gone; its last commit is 2147a04 (`git show 2147a04:convert/pmunity/<file>`). What this page says of
the Python is that record: the parity each command was ported to and tested against, the golden
files (pmu/tests/golden/) frozen from runs at that parity.

## The rule: byte-identical

For the same inputs and options, `pmu <command>` writes the same files, byte for byte, as
`pmu <command>` at the commit it was ported from. That is what every change is
tested against (below); a difference is a bug, unless it is in a log line. Where the Python output
comes from a native library (texture decoding, ASTC encoding, image scaling), port or vendor that
library's own code rather than writing a lookalike.

## The commands (what the setups run)

From Cuphead's setups (`pm/cuphead/cuphead/setup/patchscript`, `setup64/patchscript`,
`setup/dlcscript`, `setup/resume.txt`) and its launcher:

| command | Python | what it does |
|---|---|---|
| `macpkg <root> <pkg>...` | macpkg.py | unpacks macOS installers (xar; Payload or GOG's Scripts/payload; gzip, bzip2, pbzx/xz, cpio odc/newc); exit 3 when one is incomplete |
| `zip-extract <zip> <dir>` | (`python -m zipfile -e`) | the setup's own zips, unpacked by the launcher before the first setup |
| `player donor <unity> <dir> --apk <apk>... [--backend il2cpp --abi arm64-v8a --managed]` | player.py | Unity's Android player out of the donor APKs (small games built with that Unity version, shipped in the release: docs/porting.md, section 5); what every port's setup runs, nothing downloaded |
| `convert <data dir> --config <json> [--plugin <py>] [--steps a,b] [--set k=v]...` | job.py and the steps: shaders/, settings.py, textures.py (astc_guide.py), audio.py; the plugin animclips.py (portmaster-cuphead/convert) | in place, with the journal `.pmunity.json` (an interrupted run continues) |
| `android-data --src --pkg --out --name --package ... --pack all` | android_data.py (streaming.py, plugins.py, retarget.py, typetrees.py, video.py, unity_version.py) | the APK and OBB(s) the player reads; exit 4 (NO_SPACE) when the card is too full |
| `version <data>` | unity_version.py | the data's Unity version, "(supported)" or "(not supported)" |
| `unpack <data> [--out DIR] [--remove]` | unpack.py | a compressed build's data.unity3d unpacked into its files (unityfs::unpack) |
| `player fetch <version> <dir> [--backend --abi --installer FILE\|URL --symbols --symbols-only --managed]`, `player url <version>` | player.py, nsis.py | the porter's computer only (symbols, by-hand work; no setup runs it: the handheld never downloads Unity's player): Unity's Android player from Unity's installer: its NSIS header and the files wanted read with HTTPS range requests (pkgzip's http.rs on rustls, the system's CA certificates: `$SSL_CERT_FILE`, `$SSL_CERT_DIR`, else the usual bundle files; `https_proxy`), or from a local copy; the installer's URL from Unity's release API |
| `winbcl <data> <dir> [--version --installer --donor APK --player --no-facades --json]` | winbcl.py | Unity's class libraries a build lacks for the Android player (a Windows build's unityjit-linux twins, facades such as netstandard.dll): in a setup from the port's Mono donor (`--donor`, nothing downloaded; what the donor does not carry is named, `not_in_donor`), on the porter's computer also from Unity's Windows editor installer the same way as `player fetch` |
| `patch-obb new\|ggm\|pack\|check` | patch_obb.py | an add-on's bundles (the DLC added later) as a patch OBB; `check` exits 3 on an incomplete copy |
| `route <path> [--json \| --env] [--launcher OUT.sh [--port NAME] [--title TEXT] [--template FILE]]` | route.py | which way a game fits a handheld, and why (crates/check `route.rs`): each build under the path (its executables' and player's headers and strings, the data's version and build target, the plugins), the android and box64 verdicts, as the report or as JSON; `--env`: the box64 route's game.env (the first build with a Linux x86-64 executable: its folder, executable, data folder, Unity version, backend and GL mode), what the box64 port's setup writes; `--launcher`: the box64 route's launcher for the game |
| `apk <inputs> <dir> --target T --json` | apk.py | the apk route: a game's own Android build (an APK with the OBBs beside it, split APKs, XAPK and APKS zips, an App Bundle rebuilt into one APK) laid out for ua_host: the ABI's libraries, the APK (split asset packs merged into it), the OBBs under the player's names, android_package.json; the refusals with the Python's messages (`pmu apk: refused: ...`). `--il2cpp --on-device`: a Mono build (armeabi-v7a only) compiled for the arm64 IL2CPP player on the handheld (apk.py's il2cpp_stub, il2cpp_build on crates/il2cpp, il2cpp_apk: the APK with IL2CPP's metadata); `--il2cpp` without `--on-device` (Docker, a PC): status 2 |
| `wwise <banks> <out> [--check] [--wwise-lib PATH]` | (none: Rust only, 2026-11-02) | a Wwise game's soundbanks (bank version 128) into the data of ua_host's Wwise player ([wwise-player.md](wwise-player.md)): per bank `<Bank>.uaww.json` and `<Bank>.uaww.pak`, the media read and written one at a time (DATA is never held in memory); status 3 for another bank version |
| `fmod <banks> <out> [--check] [--fmod-lib PATH]` | (none: Rust only, 2026-11-16) | an FMOD Studio game's banks (format 0x67, FMOD 1.10) into the data of ua_host's FMOD player ([fmod-player.md](fmod-player.md)): per bank `<Bank>.uafm.json` and `<Bank>.uafm.pak` (FMOD's Vorbis rebuilt as Ogg Vorbis with the setup headers of the game's own `libfmod.so`); status 3 for another format |
| `il2cpp <data> <out> --on-device ...`, `il2cpp fetch <version> [--on-device]` | il2cpp.py, il2cpp_device.py, il2cpp_bee.py, il2cpp_mix.py | the il2cpp-arm64 route's build on the handheld: Unity's IL2CPP and player by range reads, Debian's compilers and Microsoft's .NET (pinned by sha256), UnityLinker, il2cpp, the C++ build (Bee's graph from 2021.2), libil2cpp.so and Data/Managed (below, "`pmu il2cpp`"); the Docker route of a porter's PC (no `--on-device`) stays with the Python: status 2 |
| `video <game dir> [--config <convert.json>] [--set KEY=VALUE]...` | (pmu's own, no Python) | convert's `video` step on a game set up before it existed (the android template's `setup/update` runs it), in place: the resource files of its APK and OBBs that hold WebM clips, with their asset files, taken out, the step run on them, and each changed file written back over its entry (stored, the same length: nothing else moves; every file checked before any is written, a stopped run writes them again); below, "`video`" |
| `arch-check <release zip \| folder> [--list]` | (pmu's own, no Python) | an aarch64-only release checked (crates/pkgzip `arch.rs`; docs/arm64.md, "Shipping aarch64 only"): no 32-bit ARM (`EM_ARM`) ELF file anywhere, the donor APKs' and OBBs' entries included, and the 64-bit route's pieces there for aarch64 (setup.env's `PORT_ROUTE` mono-arm64 or il2cpp-arm64, `ua_host`, `setup/pmu`, `setup/mono64/<line>/`, the IL2CPP arm64 donor's player, the Mono donor's engine assemblies); exit 1 with each problem on stderr. `--list`: every ELF file and its machine. `tools/port/rehearse.sh` runs it with `REHEARSE_AARCH64_ONLY=1` |
| `apk-asmpatch <apk> <work dir> <asmpatch command>` | (pmu's own, no Python) | tools/asmpatch on a game set up already (the android template's `setup/update` runs it with `setup.env`'s `ASMPATCH`): the APK's `assets/bin/Data/Managed/*.dll` taken out, the command run on them, and what it wrote that differs put back after the APK's end (central directory and end record written again after it; the old bytes stay as they were, `<apk>.put` holds the old length while it writes, synced with its folder before the APK grows, and a stopped run is cut back to it); an APK whose assemblies have every patch is left alone, an IL2CPP build has none |

The setup's `codepatch` (.NET) and `CupheadPort.dll` stay as they are.

## The port packager: `pmu port new`, `pmu port package`

On the porter's computer, not the handheld: crates/port is `port.py`'s `port new` and `port
package` (and what they call: the route hooks' `port_new` of route.py's box64 part, il2cpp.py,
mono64.py and apk.py, route.py's `port_package`), the same arguments as `pmu port
new|package`. They read the same inputs (port.toml or a .json config, `setup-rs/templates/<route>/`
with its route.json and templates, the runtime's builds, the donors) and write the same files:
port.build.json, port.json, setup.env, port.env, the rendered templates, gameinfo.xml,
testing_thread.txt and `.port_files` byte for byte (dicts in the Python's insertion order, JSON
as `json.dumps` writes it, TOML read as tomllib reads it), and the release zip with the Python's
entries, order, modes, fixed times and versions (deflated at level 9 with zlib's own deflate, libz-sys's copy, as crates/apk; the aarch64-only
release's donor APKs written again as zipfile writes them). Every release is aarch64 only
(docs/arm64.md, "Shipping aarch64 only"; the old `[port] aarch64_only` switch is dropped): the android route's port takes the mono-arm64 route, the release
drops armhf build outputs and the donors' 32-bit players, and the zip is checked with the same scan
as `pmu arch-check` (crates/pkgzip `arch.rs`). `player.mono64_classlibs` (a .NET 3.5 game of 2017.4 on Mono's 4.x
class libraries: `setup/mono64/<line>/classlibs/` and `etc/`), `files.own` (files `port new` leaves as
the porter made them) and the relayout lists beside every 64-bit ua_host are there too; `port new
--data` sets `mono64_classlibs` from the check, so with `pmu port new` port.toml names it.

```bash
pmu port new mygame --out mygame                  # mygame/port.toml is used (or --config FILE)
pmu port package mygame --donors donors --pmu tools/port/out/pmu --submission
```

(Tested in setup-rs's image, `tools/rs.sh <worktree> cargo build -p pmu`; the crate is plain Rust
on pkgzip, libz-sys (zlib, static) and libc.)

On the porter's computer pmu runs through `setup-rs/tools/pmu.sh <pmu command> [args...]` (a port's
`package.sh` calls `pmu.sh port package`): the setup's static pmu (tools/port/out/pmu, built by
build_pmu.sh when missing or older than setup-rs's sources, and renamed into place, never copied over: a
`pmu.sh port auto` that rebuilt it once ended another `pmu.sh test` of the same checkout mid-hold with no summary,
2026-11-30; `PMU_BIN` another linux-arm64 build) in an arm64 container started with `--init` (stopping
pmu.sh stops pmu: as the container's PID 1 it ignored the SIGTERM, and a stopped `port auto` stayed queued for a handheld) that sees the checkout, the current folder, every path in the arguments and the
folders `DONORS`, `PMU_DIR`, `PMUNITY_MONO64_WORK`, `BOX64_OUT`, `NUGET_PACKAGES`, `OUT` and
`PMU_MOUNTS` name, each at its own path. What pmu runs for a build runs outside the container, on
the computer, as the Python packager ran it there: the runtime's and tools' build scripts (Docker),
the port's `build.commands` (e.g. a .NET build of its own code), asmpatch's build and survey (the
computer's .NET 8 SDK: `DOTNET`, else `dotnet` on PATH or ~/.dotnet/dotnet). pkgzip's `host.rs` (crates/port re-exports it)
does it: with `$PMU_HOST_EXEC` (a folder both see) each such command is written there as a shell
script (its folder, its environment changes, its arguments; stdin closed), pmu.sh's loop runs it in
the folder pmu was started in and writes its exit status back (the output goes to the terminal, or
is kept for the commands whose output pmu reads), and pmu waits for it; without `$PMU_HOST_EXEC`
the commands run where pmu runs. `crates/port/tests/host.rs` runs requests through pmu.sh's loop
(`pmu.sh --serve <dir>`). `pmu slim-donor <apk> [out]` is package's slim_donor by itself (a port's
own packaging script: Cuphead's). asmpatch and a port's assembly patches go that way too, from
android-data and from `pmu il2cpp` (the container has no .NET: a Mac `dotnet` run in it is
`[Errno 8] Exec format error`).

Docker Desktop's shared folders on macOS answer a hard link of a **symlink** (Linux's `link`, which does
not follow it) with EIO after macOS has made the link, to the file the symlink names. A fallback copy
into that path then opens the source itself and cuts it to nothing: on 2026-11-27 the regression run
(its views are symlinks into the corpus) emptied 156 files of two corpus games that way. android-data
links with `AT_SYMLINK_FOLLOW` (Python's `os.link`), every link-else-copy removes whatever a failed
link left before copying, and the copy helpers (android-data's `copyfile`, il2cpp's `copyfile` and
`copy2`) remove a path that is already there instead of writing into it: an output can be a hard link
to the game's file (android-data's linked tree, mix's trees, a rerun) or a symlink.

The templates, the converter it ships for ports pmu does not cover, `LICENSE` and `THIRD_PARTY.md`
come from the checkout: `$PMUNITY_REPO`, else the first folder above the program (or the working
folder) with `setup-rs/templates`. `port new --data <game>` starts from the
check of the game (below), as the Python's; hook modules named in `$PMUNITY_PORT_HOOKS` are not run
(pmu stops, status 1), and `port shot` is gone (the screenshot is ua_host's `shot.req` frame:
tools/device/drive.sh). `made_by` in
port.build.json stays `pmu port new`, so either packs what the other made.

## The check: `pmu port check`, `pmu port new --data`, `pmu port routes`, `pmu route`

crates/check is port.py's `check` with the parts of route.py, plugins.py and streaming.py it calls
(their `port_check` hooks, in the Python's order), on the readers the setup's tools already have:
androiddata's `clrmeta` (the names an assembly defines and references: input stacks, text input,
video, P/Invoke modules, services), unityfs (player and build settings, the scripts scenes use,
texture formats, the StreamingAssets bundles' shaders and textures; a compressed build's
globalgamemanagers out of data.unity3d, only the blocks it spans), androiddata's `video` (clip
codecs), `winbcl`, `android_data::scripting_runtime`, il2cpp's `mix`, the apk crate's dry run (an
Android build), wwise's codebook finder. The report is the Python's dict, keys in its order
(`port::val`), so `--json` is the same document and the printed report the same text; `port new
--data` hands it to crates/port (`new_with`), which takes the title, route, Unity version and the
suggested config from it, writes `[controls]` drafted from asmpatch's survey, port.build.json's
`check`, and says what port.toml lacks of the suggestions. asmpatch's survey is run as the Python
runs it (`--asmpatch CMD`, `$PMUNITY_ASMPATCH`, tools/asmpatch/out, built with the .NET 8 SDK when
missing; `--asmpatch none`: no survey).

Where the outputs can differ from the Python's, by design: a file that cannot be read is named
with pmu's reason, not a Python exception's name (`globalgamemanagers: not read (...)`, an
unreadable assembly past the PE and CLI headers, a bundle UnityPy cannot open); the Python lists a
game's video types (`code.video`) in a set's order, which changes from run to run, pmu sorted; the
codebook count of a Wwise library is taken over the whole file (the Python: its read-only data).

`pmu/tests/check_parity.rs` is the bar, as port_parity is the packager's: made-up games (ELF, PE
and Mach-O headers, assemblies of metadata only, plugins, soundbanks, a stand-in for asmpatch with
a survey, and with `$PMU_TPK` serialized files and bundles written from the class database's trees:
crates/convert/tests/madeup) checked by the Python and by pmu at the same paths: exit status,
stdout, stderr and every file `port new --data` leaves. The same cases are frozen in
`pmu/tests/golden/check.txt` (test `check_golden`, no Python; written 2026-11-22 from a run whose
every output was the Python's; `PMU_CHECK_BLESS=1` writes it again; without `$PMU_TPK` the cases
that read objects are left out). Several builds below one folder are reported in their folders'
name order, on both sides: until 2026-11-25 the walk went down the sub-folders in the order the
file system lists them, and `check_golden` passed only where that was the golden file's order.

```bash
setup-rs/tools/rs.sh <worktree> cargo test -p pmu --test check_parity -- --nocapture   # (pmu's side; the Python's retired)
```

## The setup templates' tests

`pmu/tests/setup_templates.rs` runs the templates as a handheld does (test_port.py's setup tests,
in Rust): a port made by `pmu port new --data` from a made-up game and installed as
`ports/mygame`, its `setup/patchscript` run by bash with a stand-in for `setup/pmu` (a script that
logs each command and makes what the setup reads next), for PortMaster's 7-Zip, `sync` (which notes
what is on the card at each sync, and can cut the power) and `df`; the launcher on a stand-in
PortMaster. Every route's patchscript: a relative start with `GAMEDIR=.` and an absolute one (#20
and the guard against running itself again for ever), hooks without `.sh` (#19); the android,
mono-arm64, il2cpp-arm64 and box64 setups from a folder, a zip, a `.tar.gz` (a damaged one too),
macOS installers, a compressed build; a missing donor, another Unity version, a conversion stopped
by the kernel, a full card, progress files that cannot be written or came back empty, the order of
the setup's end and a power cut after its mark; the launcher of a game not set up, or set up with
the setup's files still there. The apk route's setup runs the real pmu on made-up APKs
(crates/apk/tests/made). They need bash, gunzip and tar; no Python.

The parity check, `pmu/tests/port_parity.rs`, runs the Python and pmu one after the other at the
same paths on synthetic ports (every route, `aarch64_only`, Windows/Direct3D 11, Vulkan with a
Python plugin, asmpatch, box64, the apk route's three player layouts, error cases) and compares the
exit status, stdout, stderr's last line, every file left (bytes and modes) and the zips entry by
entry, then `dump_toml` on the same config for three routes. It needs a Python 3.11+ with
`convert/requirements.txt` in a scratch venv (never in the repository); in the image, whose pip
has no TLS, the wheels come from the host (`pip download --platform manylinux2014_aarch64
--python-version 3.11 --only-binary=:all:`; UnityPy 1.25.4 has no Linux aarch64 wheel and the
image no Python headers: its sdist built without the optional UnityPyBoost extension, which the
packager never imports):

```bash
PMU_PARITY_PYTHON=<venv>/bin/python setup-rs/tools/rs.sh <worktree> cargo test -p pmu --test port_parity -- --nocapture
```

The same cases are kept as a golden file, `pmu/tests/golden/port.txt` (test `port_golden`, no Python): each
command's exit status, stdout and stderr's last line, every file left (mode, size, a digest of its bytes,
and of a zip's entries) and the three port.toml texts. It was written (2026-11-21) from a run whose every
output was byte for byte the Python packager's, so the bar stays when the Python is gone; its inputs are
made up in the test (no game or Unity data). A deliberate change of the templates or the packager changes
it: `PMU_PARITY_DIR=1` keeps the outputs and `port.txt.new` to look at, `PMU_PORT_BLESS=1 cargo test -p pmu
--test port_parity port_golden` writes it again.

A change of a launcher template changes both golden files, `check.txt` (the launcher `port new`
writes) and `port.txt` (every packaged launcher and the zips holding one): a745e4a's three lines (the
check's switches unset, 254 bytes) left `check_golden` and `port_golden` failing on main for an
afternoon (2026-11-30), because only pmu's unit tests had been run. So before pushing a change to
`setup-rs/templates/`, run the whole `cargo test -p pmu` (its unit tests and the integration tests:
check_parity, port_parity, convert_golden, setup_templates), look at what changed (every launcher the
same number of bytes longer, nothing else), and write both again in the same commit:

```bash
PMU_CHECK_BLESS=1 PMU_TPK=<class database> setup-rs/tools/rs.sh <worktree> cargo test -p pmu --test check_parity check_golden
PMU_PORT_BLESS=1 setup-rs/tools/rs.sh <worktree> cargo test -p pmu --test port_parity port_golden
```

rs.sh passes the `*_BLESS` switches into the container (before 2026-11-30 it did not, and a bless run
only failed again). Write golden files in the container's own `/tmp`, never in a folder mounted from
the Mac: Docker's mounts of macOS disks report every file as mode 755, which `port.txt` records (its
setup files showed 644 -> 755, a difference only the mount made).

## The setups that run pmu

Cuphead's (portmaster-cuphead) and those `pmu port new` writes for the android, mono-arm64,
il2cpp-arm64, box64 and apk routes: their patchscript runs `setup/pmu` when
the release has it (`pm() { "$S/pmu" "$@"; }`; the install step reads the report's scripting
runtime with sed, the apk route's setup apk.json's fields with sed), else the setup's Python.
`pmu port package` ships pmu (`setup-rs/tools/build_pmu.sh`: the binary and the licence texts
of what is compiled into it) when it runs every command of the port's setup (`port.py`'s
`pmu_covers`: no Python converter plugin of the porter's), else the
converter and the Python as before. The default convert config of `port new` (shaders, settings,
audio, quality; compute shaders on), a Windows build's (`from: ["d3d11"]`, the release's pmhlslcc
beside pmu), a Vulkan-only build's (`from: ["vulkan"]`, the release's pmspirvcross), `grab_fetch`
a Metal-only macOS build's (`from: ["metal"]`), `grab_fetch`, `fused_post` and JSON converter
plugins ([plugins.md](plugins.md#converter-plugins-a-ports-own-conversion-steps)) run on pmu.
Hollow Knight's whole setup (the player, winbcl, convert with grab_fetch, android-data with the
video shader and asmpatch) runs on pmu and gives the Python's APK and OBB, byte for byte. Metal
was compared on four free macOS games of 2020.3 - 6000.3 (below) before `metal` went into
`PMU_SHADER_SOURCES` (2026-11-02).

## What each setup runs on the handheld

The commands every setup template (`setup-rs/templates/<route>/patchscript`) and
Cuphead's setups run on the handheld, and which run on pmu (2026-11-02). Besides these the setups
use the system's shell tools (sed, awk, find, sha256sum, df), PortMaster's 7-Zip for archives,
curl or wget for Unity's whole installer when range reads fail, and a port's own hooks
(`setup/hooks/<point>`, which may call `pm` too).

| setup | command (Python module) | on pmu |
|---|---|---|
| android (macOS, Linux and Windows builds) | `macpkg` (macpkg.py), `unpack <data> --remove`, `version`, `player donor`, `winbcl --donor` | yes |
| | `convert <data> --config convert.json [--plugin P] [--set k=v]`: shaders from OpenGL Core, Direct3D 11 (Windows builds, with `setup/pmhlslcc`) or Vulkan (with `setup/pmspirvcross`), compute kernels, grab_fetch, fused_post; settings, audio, quality, textures; the plugin animclips | yes |
| | the same with shaders from Metal (metal.py), Vulkan programs of Unity 6000.6's typed layout, or a JSON converter plugin (edits.py) | yes (2026-11-02) |
| | the same with a porter's Python converter plugin | no: status 2, the release ships the Python |
| | `android-data ... --consume-src --verify-bundles 2 --pack all` (with asmpatch, StreamingAssets modes, `--managed-file`) | yes |
| mono-arm64 | the android route's commands, with `player donor --managed` (an IL2CPP and a Mono donor) and `android-data --mono64` | yes (the template ran the Python before 2026-11-02; it now takes pmu when the release has it) |
| android, mono-arm64, il2cpp-arm64 (a Wwise game, `wwise.banks`) | `wwise <data>/<banks> <port>/wwise --wwise-lib <data>/Plugins` (crates/wwise): the soundbanks for ua_host's Wwise player, the Vorbis codebooks read from the game's Wwise library | yes (Rust only; without pmu in the release the step is skipped: the game stays silent) |
| il2cpp-arm64 | `macpkg`, `unpack`, `version`, `convert` | yes (as the android route) |
| | `il2cpp <data> <out> --on-device --abi arm64-v8a ...` (il2cpp.py, il2cpp_device.py, il2cpp_bee.py, il2cpp_mix.py): Unity's IL2CPP and player by range reads, Debian's compilers and .NET from Microsoft (pinned by checksum), then UnityLinker, il2cpp and the C++ build: the one setup step that still downloads (no donor carries Unity's IL2CPP tools) | yes (crates/il2cpp, 2026-11-02; the template ran the Python before) |
| | `android-data --il2cpp <dir> ... --consume-src --verify-bundles 2 --pack all` | yes |
| apk | `apk <inputs> <dir> --target T --json` (apk.py) | yes (2026-11-02) |
| | with `player.il2cpp`: `apk ... --il2cpp --on-device` (the IL2CPP build above, on a system without a 32-bit userland) | yes (crates/apk's il2cpp.rs on crates/il2cpp, 2026-11-02; the release shipped the Python before) |
| | apk.json's fields read into shell variables | sed (before 2026-11-02 a `"$PY" -c` one-liner) |
| box64 | `route <gamedata> --env` (route.py: the Linux x86-64 build found, its Unity version, backend and GL mode) | yes (the template ran the Python before 2026-11-02) |
| | `convert <data> --config gles.json` (shaders, settings) | yes |
| Cuphead (portmaster-cuphead: `setup/patchscript`, `setup64/patchscript`, `setup/dlcscript`, `setup/resume.txt`, the launcher) | `zip-extract`, `macpkg`, `patch-obb check / new / ggm / pack`, `player donor` (mono armv7; il2cpp arm64 `--managed`), `convert --plugin animclips` (the DLC: `--steps shaders,textures,audio`), `journal-files`, `android-data` (64-bit: `--mono64`) | yes: the release ships no Python (its `codepatch` is .NET) |

So the android, mono-arm64, il2cpp-arm64, box64 and apk routes' releases ship pmu and no Python
unless the port brings a Python converter plugin of its own (a JSON one runs on pmu): what is left,
and why, is at the end of this page.

## Layout

```
setup-rs/
  Cargo.toml          the workspace (members: pmu and each crate)
  pmu/                the binary: src/main.rs, src/cmd/<command>.rs (one module a command)
  crates/<name>/      libraries, one owner each while the port is under way
  vendor/<name>/      C/C++ taken from the libraries the Python uses, with their licence files
  tests/golden/       golden-test scripts (run Python and pmu on the same data, compare)
  fuzz/               fuzz targets (cargo-fuzz, a workspace of its own) and their made-up seeds
  tools/rs.sh         builds and tests in the arm64 Rust image
```

Crates while the port is under way (each is built and tested on its own branch, then merged):

| crate | owns |
|---|---|
| `pkgzip` | xar, cpio, pbzx; zip reading and extraction; the aligned STORE zip writer and its check (android_data `_write_zip`, `verify_zip`); `macpkg`, `zip-extract`, `player donor` |
| `unityfs` | UnityFS bundles (LZ4, LZ4HC, LZMA blocks), serialized files, type trees (the files' own, and the class database the Python takes from UnityPy/TPK), objects as typed value trees; reading and writing them as the Python does |
| `texcodec` | texture decoding, scaling, ASTC encoding with the guide; textures.py's work on one texture as a pure function |
| `shaderx` | shader blobs (shaders/blob.py) and the GLSL rewriting the convert step does (shaders/convert.py, glsl.py, step.py and what they call), as pure functions; Unity's binding info (dxbc.py's Bindings), Direct3D 11 (dxbc.py, with pmhlslcc), Vulkan (vulkan.py, spirv.py, with pmspirvcross), Metal (metal.py), grab_fetch and fused_post programs |
| `convert` | `pmu convert` (on unityfs, shaderx, texcodec): __main__.py's convert path, job.py (the in-place run and its journal), the steps shaders (step.py's files and summary; on the Shader objects: Direct3D 11, Vulkan and Metal sources, compute shaders, grab_fetch, fused_post), settings, audio, quality (with monotree.rs), textures (textures.py's Unity-file layer), Cuphead's plugin step animclips and JSON plugins' field edits (edits.py) |
| `androiddata` | `android-data` and `patch-obb pack` (android_data.py and what it uses on a setup's path: clrmeta.py, plugins.py, retarget.py, typetrees.py, streaming.py, unity_version.py), on `unityfs` and `pkgzip` |
| `apk` | `apk` (apk.py): manifests (binary AXML, an App Bundle's protobuf XML), the ABI choice, OBBs, PlayerSettings on `unityfs`, zips read with `pkgzip` and written as zipfile writes them (deflate: zlib's own, `libz-sys`'s bundled copy) |
| `wwise` | `pmu wwise` (no Python twin): soundbanks of version 128 (BKHD, DIDX, DATA located, HIRC read object by object, each to its exact size, STMG), Wwise Vorbis rebuilt as Ogg Vorbis with ww2ogg-rs (`vendor/ww2ogg`, BSD-3-Clause, without its built-in codebooks) and the codebooks found in the game's own Wwise library (`codebooks.rs`), its pages packed to 4 KB (`ogg.rs`), IMA ADPCM and PCM copied, the json of docs/wwise-player.md; `--check` decodes every Vorbis packet with lewton and resolves every event |
| `il2cpp` | `il2cpp --on-device` and `il2cpp fetch` (il2cpp.py's toolchain and build, il2cpp_device.py, il2cpp_bee.py, il2cpp_mix.py, il2cpp_device_lock.py), on `pkgzip` (range reads, NSIS), `androiddata` (.NET metadata, versions, JSON) and `unityfs` (MonoManager's assembly list) |
| `port` | `pmu port new` and `pmu port package` (port.py's packager, above): the config (DEFAULTS, merge, the resolved config, validate, port.toml written back), tomllib's and json's reading and writing as Python does them (`val.rs`, `toml.rs`, `pyjson.rs`), the templates, the route hooks, the release zip as zipfile writes it (`zipw.rs`), the setup's Python bundle's licences (`tar.rs`), on `pkgzip` |
| `video` | the `video` step's work on one clip (pmu's own: there is no Python step): WebM read and written (EBML; SeekHead, Cues and Void left out), VP8 decoded and encoded by libvpx (vendor/libvpx: Debian 12's libvpx 1.12.0 source, the VP8 encoder and decoder configured for arm64 with NEON, compiled in by build.rs through csrc/vpx_capi.c; other architectures build without it), a 2x2 box downscale |

Later (on top of `unityfs`): `android-data`, `patch-obb pack`.

`crates/wwise`'s tests (`cargo test -p wwise`) run `pmu wwise`'s code on made-up banks written in
the test (`tests/madeup.rs`: every object type, ADPCM, PCM and streamed media, an object that does
not read, another bank version); on a game's banks, `pmu wwise <banks> <out> --check` decodes every
Vorbis stream (lewton) and resolves every event (docs/wwise-player.md has Enter the Gungeon's
numbers).

### `pmu convert`

The same command line as `pmu convert` (argparse's rules), the same files, journal
(`.pmunity.json`, json.dump's text) and log lines (timings apart), the same exit statuses (0; 1
with sys.exit's message or the error's; 2 for bad arguments; 3 when the card is too full). Either
implementation continues the other's journal. Two differences, both outside the bytes compared:
the Python writes the journal's `audio.switch` in its set's hash order (it changes from run to
run; pmu writes the files in order), and where the Python prints a traceback pmu prints the
error's message. Anything not ported stops the run with status 2 and says so, after the steps
before it have journaled their files, so a setup can run the Python on the same folder to finish:
Python plugins other than animclips. `grab_fetch`
(and `grab_fetch_names`) is ported: shaderx's `grabfetch` checks and rewrites a program as
grabfetch.py does (its symbolic evaluation with exact rationals), the convert crate edits the
Shader object (Hollow Knight's port sets `"always"`). `shaders.dead_varyings` (off by default) is
pmu's own, a rewrite the Python does not have (it ignores the key): vertex outputs no fragment
stage reads made plain globals ([shaders.md](shaders.md#vertex-outputs-no-fragment-stage-reads-dead_varyings-pmu-opt-in)).
The textures step is textures.py's
Unity-file layer in `convert` with texcodec as its per-texture codec (`steps::textures::Codec`;
the made-up tests also run it with a stand-in).

Compute shaders (`shaders.compute`, on by default) are ported: shaderx's `glsl::kernel_to_es`
(glsl.kernel_to_es: GLSL 4.20 / 4.30 compute kernels to GLSL ES 3.10, the format of a write-only
image taken from the Vulkan variant's SPIR-V) and the convert crate's `steps/compute.rs`
(compute.py's add_gles3 on the ComputeShader object: the GLES3 variant copied from the GLCore one,
its level, where Unity puts it). The `quality` step is ported (`steps/quality.rs`, quality.py: the
QualitySettings caps and the journal's `quality_caps`, lights, the Standard shaders' LOD-150
SubShader, URP's assets, SSAO and post components) with monotree.py as `monotree.rs` (MonoBehaviour
type trees from the game's assemblies, on androiddata's clrmeta) and typetrees.py's fixed trees
from androiddata. UnityPy reads a `vector<UInt8>` such as a pass's `m_Platforms` (2020.1+) as a
list where unityfs keeps bytes: the shaders step, grab_fetch and android-data's video shader take
both (before 2026-11-02 pmu stopped on 2020.3 - 2022.3 data with "m_Platforms: not a list of
integers", and its video shader kept the pass's old platforms there).

`fused_post` is ported: shaderx's `fusedpost` writes a chain's fused program (fusedpost.py's
Fragment, fuse_fragment, fuse_program) and the convert crate's `steps/fusedpost.rs` appends the
pass to the chain's last shader. Both it and Direct3D 11 need Unity's binding info: shaderx's
`bindings` reads and writes an entry's binding info (dxbc.py's Bindings: constant buffers,
members, textures, constant buffer bindings, inline samplers; 2021.2+ with the parameter entry)
and gives a GL program the binding info Unity's GL compiler would (dxbc.gl_bindings). Shaders from
Direct3D 11 (`from: ["d3d11"]`, Windows builds) are ported: shaderx's `dxbc` (the DXBC container,
its SHDR/SHEX declarations and constant buffer reads, the RDEF chunk rebuilt from the binding info,
pmhlslcc as a server process, the GLSL as Unity stores a GL program of the version) and the convert
crate's `steps/d3d11.rs` (convert.add_gles3_d3d11 and dxbc.with_common / check_parsed_form on the
Shader object). The setup gives pmu the release's `setup/pmhlslcc` through `$PMHLSLCC`, as it
gives the Python. Unity 6000.6's typed binding info (dxbc.py's `typed`: each binding an (encoded
data, slot) pair, lists by kind) is read and written by `bindings::Bindings::parse_typed`,
`entry_bindings_typed` and `gl_bindings_as` (the Vulkan path is the only one that asks for it).

Shaders from Vulkan (`from: ["vulkan"]`, Vulkan-only builds such as HDRP's Linux ones) are ported:
shaderx's `spirv` (SPIR-V modules as spirv.py reads and edits them: names, decorations, types,
the entry point) and `vulkan` (vulkan.py: the entry's stage modules decoded from SMOL-V and given
the names Unity's GL programs have, pmspirvcross as a server process, its GLSL made Unity's GL form: constant buffers flattened or kept as blocks, samplers and
their units, input and output locations, the uv origin of full-screen passes, the ES check), and
the convert crate's `steps/vulkan.rs` (add_gles3_vulkan: the programs stored by the data's Unity
version, the shared parameters put back into the Vulkan entries; 6000.6's in its typed layout, by
its names). The setup gives pmu `setup/pmspirvcross` through `$PMSPIRVCROSS`.

Shaders from Metal (`from: ["metal"]`, macOS builds without OpenGL Core: Unity 2020.3 and later)
are ported: shaderx's `metal` reads the MSL Unity writes as metal.py does (tokens, the
`__METAL_VERSION__` blocks left out, expressions with their types, statements, the entry's
buffers, textures, stage_in structs and function constants) and writes HLSLcc's GL form of the
program; the convert crate's `steps/metal.rs` pairs the vertex and fragment subprograms as Direct3D
11's are paired and stores the programs with `steps/d3d11.rs`'s code (shared: `store`,
`restore_common` by platform). Unity 2017.4's Metal entries do not parse in either implementation
(both stop with status 1: "shader program entry ... does not match its layout", Cuphead's and the
2017.4 players' built-in resources). `cargo test -p shaderx --test metal` compares
the translator with the Python on 17 hand-written cases (`tests/metal_golden.json`, written by
`tests/golden/metal_golden.py` from convert/tests/test_metal.py's MSL and variants of it); on
games, the Python comparison on games (below: four macOS builds of 2020.3 - 6000.3, the same files). pmu's own
(2026-11-09): Unity 6's `if (has_vrr_api) { ... }` blocks, which metal.py stops at, are skipped
when they do not translate (they never run); `metal_unity6_vrr` checks that the golden program
comes out byte for byte with such a block in it ([shaders.md](shaders.md#macos-builds-metal-programs-msl)). Also pmu's own: GLES3 compute variants from Metal kernels (`translate_kernel`, `steps/compute.rs`'s `add_gles3_metal`; `metal_kernel`: a hand-written kernel's GLSL, which links on Mesa; [shaders.md](shaders.md#metal-kernels-macos-builds-pmu-2026-11-09)).

Player builds keep no type trees in their files: pmu reads them with UnityPy's class database
(lzma.tpk), embedded when the binary is built with `PMU_TPK=<lzma.tpk>`, else from `$PMU_TPK` at
run time (without either, the first such file stops the run, status 1, saying so).

Where pmu differs from the Python on purpose (2026-11-02, [below](#on-the-handheld-time-memory-bad-conditions-2026-11-02)):
the journal is written fewer times (a file a step leaves as it is is marked with the next write;
the files and the final journal are the same, a killed run looks at a few files again); a second
`convert` (or `android-data`) on a folder another one is working on stops at once, status 1; a card
that fills up while a file is written ends with status 3 (`android-data`: 4) and says so, where the
Python's write raises (status 1); I/O and decoding errors name the file and the texture.
Since 2026-11-19 the textures step's bundles and the shaders and audio steps' files are committed
in batches (`Job::write_deferred`: written to `.pmunity-work/commit/`, synced on a thread while the
step goes on, renamed together through `pending`, marked in order; a killed run converts a batch
not yet in place again, the files and the final journal the same; [setup-speed.md](setup-speed.md#the-textures-steps-cpu-and-its-commits-2026-11-19)).
Since 2026-11-21 two more dot files stand beside the journal while a conversion is under way, both best
effort (without them a run does the work again) and neither listed by a step or packed:
`.pmunity-exact.json`, what the `exact_shaders` walk found, read by a run that goes on instead of walking
again, and `.pmunity-texmemo`, the converted textures of the big file being converted
(`textures.checkpoint_mb`, 64: files with at least that many MB of textures; `null` for none), removed
when the file is in place ([setup-speed.md](setup-speed.md#a-setup-stopped-often-now-goes-on-2026-11-21)).
`PMU_PROF=1` prints each step's wall time by stage on stderr (the textures step also the bands'
decoding and resampling CPU, `decode-cpu` / `resize-cpu`, and its main thread's `wait` for the
workers); `PMU_TEXTURE_POOL_MB` sets (0: no) the memory the textures step's workers may hold.

**Sprites of a texture in another file.** The textures step ends with a pass over the plain files
(the Python and pmu alike) for the sprites and atlas entries whose texture is in another file (a
PPtr with `m_FileID` > 0, through the file's externals: the file of that name in the same folder).
They follow a texture scaled there as a file's own do (`fix_references`); before, they kept their
full-size rectangles and were drawn from the wrong part of the scaled sheet (a 2017.4 game with a
sheet's sprites spread over several `sharedassets` files: 351 sprites in 10 files). Such a file is
written and marked (`textures-refs`) by `write_once`: the journal names the written file (`once`)
before it is put in place and the next start finishes it, because the values are scaled in place
and a setup started again must never scale them twice. Not covered: a sprite in one bundle of a
texture in another bundle.
The pass reads the sizes from the journal's `scaled`, so a plain file's sizes are in the journal on the
card before the file is put in place (with `pending` when it has a stream; a write of the journal for a
file alone): a run killed between a file's rename and its mark finds it converted, with nothing left to
scale and so no sizes of its own, and the sprites of other files still follow it. With a checkpoint
(`checkpoint_mb`) the sizes come from the textures taken from it as from those encoded. Test:
`textures_stopped_with_sprites_in_another_file` (stopped at each texture, twice, the sheet's file in place
and not marked, run again when done: every file and the journal as an uninterrupted run's).

**Bundles with several serialized files** (scene bundles: `BuildPlayer-<scene>` and its
`.sharedAssets`) are pmu's own (2026-11-02): the Python's Loaded opens one serialized file a
bundle, so its shaders, textures and edits steps leave such a bundle as it is ("expected one
serialized file in the bundle, found 2"), and Enter the Gungeon's title and Breach drew magenta.
unityfs's `DataFile` opens every serialized file of a bundle when a step asks
(`Options::all_serialized`): `sf` is one of them, `select(k)` makes the k-th `sf`, `file_of(id)`
follows a PPtr's file id to another serialized file of the bundle (the external path's last part,
without regard to case: Unity writes it in lower case), and writing saves the files that changed
(the others and the other nodes keep their bytes; packed as a one-file bundle is). The shaders step
converts each file's shaders and compute shaders (a fused_post chain may span them); the textures
step each file's textures into a stream of its own, then the sprites and atlases of all of them,
a PPtr into another file followed, and journals the scaled sizes under `<file>:<serialized file>`;
a bundle whose files share a stream one of them would replace is left as it is. JSON plugins'
edits reach every file. A bundle a step leaves (no serialized file, a node that is not one,
files sharing a stream) and a file under StreamingAssets that looks like a Unity bundle of another
kind are listed as `<step>: WARNING: ...` at the end of the step's summary. Without a Python
reference for such a bundle, it is checked against the Python's conversion of its serialized files
taken out of it as plain files (`tests/golden/scene_bundles.py`), and everything else stays the
Python's byte for byte: `tests/golden/convert_madeup.sh` runs its cases without the made-up data's
scene bundle and then `scenes` (pmu's bundle against that reference, every other file against the
`cuphead` case's); on Enter the Gungeon (the retired `tools/regress/pmu_pair.py`, the port's config) the 3
scene bundles with shaders are the only files that differ from the Python's, and their 8
serialized files are the reference's; the retired `regress.py pmu` on the six corpus games on this machine
(none has a scene bundle): every converted file the Python's, as before. `cargo test -p convert
--test scenes` covers the steps on
made-up scene bundles (the same bytes as the same shaders and textures elsewhere, a sprite in the
scene following its texture in the shared assets, edits, the bundles left) and `cargo test -p
unityfs` the opening, selecting, saving and inlining.

`pmu journal-files <data>/.pmunity.json` prints the files the journal's steps have finished (0
when there is none), as resume.txt's `journal_files` does with Python, for the setup's loop that
reruns a conversion the kernel killed.

Plugins: a JSON plugin (`--plugin <file>.json`: field edits, `steps/edits.rs`, the Python's
edits.py) runs on pmu; pmu has Cuphead's plugin step built in, by the file's name: `--plugin
<path>/animclips.py` (the path need not exist) or `--plugin animclips` is portmaster-cuphead's
convert/animclips.py. Any other plugin stops with status 2.

Tests: `cargo test -p convert` (with `PMU_TPK` set to UnityPy's lzma.tpk) runs the job on made-up
data (crates/convert/tests/madeup: Unity 2017.4 files written from the class database's type
trees, bundles laid out as Unity writes them). `tests/golden/convert_madeup.sh <dir>` runs the
Python and pmu on copies of that data, case by case (Cuphead's arguments, reruns, a run continued
by the other implementation, the textures step unscaled (strips), in search mode, with an ASTC guide
the Python makes for the data (astc_guide.py: numpy, fetched with curl when the image has none),
options, errors), and compares statuses, output and trees (`PMU=<the musl build>` tests the binary
a setup ships);
`tests/golden/convert.sh <dir> [rs|rs-py|py-rs|both]` does it on Cuphead's data from
`$PMU_TEST_DATA` with the setup's arguments, against `converted-fast`.

### `video`

pmu's own step (convert's `video`, crates/video; no Python counterpart): a game's VP8 clips
(WebM, a Linux build's VideoClips) taller than `max_height` are halved until they are not (2x2
means) and encoded again with libvpx: constant quality `cq_level` (10) under `max_kbps`, speed
`cpu_used` (4), key frames where the clip had them, no look-ahead, four token partitions. Each new
clip is smaller and goes where the old one was in its resource file, the rest of that place
zeroed, so no other object of the file moves; the VideoClip gets its new `m_ExternalResources.m_Size`,
`Width` and `Height`, spliced into its asset file in place (its numbers keep their width). `mode`:
`auto` (default: where MemTotal is at most `ram_mb`, 1024), `on`, `off`. A resource file and its
asset files are committed together and journalled together. Clips of other codecs and clips in
bundles stay as they are.

Why: Hollow Knight's cinematics are 1920x1080 VP8 at 25 - 30 fps. On an H700 (Cortex-A53) the
media core's libvpx decodes such a frame in 31 ms alone and ~40 ms in the game, so with the player
waiting for every picture they played in slow motion against their music. Halved (960x540) they
are a quarter of the decoding and look the same on a 720x480 panel: the prologue's luma 56.6 dB
on average against the original halved the same way (45.2 dB at the worst frame); with ua_host's
display rate while a video plays (`UA_VIDEO_RATE`, [runtime.md](runtime.md)) the cinematic shows
its 30 pictures a second apart from the game's own loading frames (muOS, 2026-11-02).

On the handheld (muOS, H700, 2026-11-02): Hollow Knight's 14 clips over 720 lines (9,116 frames,
84.2 MB) in 578 s, about 63 ms a frame, 43.9 MB after; its two 720p clips are left as they are.

`pmu video <game dir> [--config <convert.json>] [--set KEY=VALUE]...` runs the step on a game set
up before it existed (with the port's convert config: only when its steps name `video`, with its
`video` settings; the mode is checked before anything is read): the
resource files of its APK and OBBs (assets/bin/Data/*.resource) that hold WebM clips are taken out
with their asset files and globalgamemanagers into `<game dir>/.pmunity-video`, the step runs on
them, and each file it changed is written back over its APK or OBB entry (stored and of the same
length: `pkgzip::zip::Archive::overwrite_stored`, its CRC-32 in the local header and the central
directory). Every file is checked against its entry before any is written; the changed files wait
marked ready until all are written back, so a run that is stopped writes them again (the mark is
synced to the card, with its folder, before the first entry is written: a run after a power cut
never takes the clips again from an APK or OBB that is part written). An entry is
looked through, taken out and written back a piece at a time (`Archive::reader`, `copy_entry`,
`overwrite_stored_from`), never whole in memory: a game's resource files, its music too, can be
hundreds of MB. On the muOS
test copy of Hollow Knight: 6 files written back after the step, the APK and OBB whole (`unzip -t`),
a second run finds nothing to do (48 s of reading the resource files).

### `lazy`

pmu's own step (convert's `lazy`, no Python counterpart): the objects named in `names` (`"<m_Name>|<m_Name>..."`,
exact; Texture2D, Font and TextAsset objects are looked up by the name at the start of their bytes, without reading
them whole) are left out of every scene's PreloadData and of the ResourceManager's dependency lists
(globalgamemanagers). Each entry for one of them is replaced by a copy of an entry its list's owner loads anyway (the
scene's first other entry; a resource's own PPtr for its dependencies), so no list, object or file changes length;
a list with nothing else in it loses the entries. A file is journalled when its lists are done. A name the data
does not have is logged.

Why: a scene's PreloadData lists everything its objects reach, and Unity loads what it lists with every scene,
also what was given back since. Hollow Knight keeps every language's TextMeshPro atlases (uncompressed Alpha8,
4096x4096 for the two Chinese ones) and the CJK font files (32 MB of TTF data) in its first scene's shared assets,
reached from every text object: about 87 MB in every language and loaded again with every room. Out of the lists,
Unity loads such an asset when something uses it (a reference dereferenced), and ua_host's `UA_UNLOAD_ASSETS`
(runtime.md) gives back what the first scenes loaded ([profiling.md](profiling.md#where-a-games-memory-goes-on-a-1-gb-handheld-hollow-knight-2026-11-12)).
`ahead = true` also writes `lazysheets.txt` into the data folder: for each scene file whose preload list lost objects, one
line of `<file>:<offset>:<size>` (the objects' own bytes, or the `.resS` range a texture streams from), without those more
than a quarter of the scenes name. A scene whose list holds more than it uses (one arena, one list for each of its bosses)
gets the names it does use: `[convert.lazy.ahead_only]`, `<scene name> = "<name>|<name>"`; one with more than
`ahead_max_mb` (64) is left out and named in the log. Look at the sizes in the setup's log before a release: Blasphemous's
ten Amanecida rooms each listed the same 162 sheets, 184 MB, of which a fight uses 31 - 50. ua_host's `UA_LAZY_AHEAD` reads those ranges while the scene loads (docs/runtime.md).

`cargo test -p convert --test lazy` (with `PMU_TPK`): made-up files, the lists' entries replaced, the files' sizes
the same, a second run without changes.

`pmu lazy <game dir> [--config <convert.json>] [--set lazy.names=...]` runs the step on a game set up before it
existed (a port's setup/update, once: Hollow Knight's notes `convert=lazy` in its setup mark after it), in place:
with the port's convert config only when its steps name `lazy`. The serialized files of the APK and OBBs
(`assets/bin/Data/*.assets`, `globalgamemanagers`) are taken out one at a time into `<game dir>/.pmunity-lazy`
twice (the named objects found, then each file edited), each changed file kept there; marked ready, they are
written over their entries as `pmu video` writes its clips (stored, the same length, the CRC-32 in both headers;
`Archive::overwrite_stored_from`), so a run stopped before the mark starts again and one stopped after writes them
all again. The work folder holds at most the changed files and one file being read: Hollow Knight's 499 changed
serialized files are 233 MB (the update step asks for 500 MB free). The mark is a promise that every kept file is
whole on the card, so it is written only after each kept file and the folder are synced, and is synced itself
(2026-11-19, `mark_ready`; a test watches the order). Before, nothing was synced: on exFAT the APK's first sync
can put the folder's entries (the files' sizes, the mark) on the card before the kept files' data, and a rerun after
a power cut would trust the mark and write blocks that never reached the card into the APK.

An edited file is the original's bytes with each edited object's new bytes spliced in at its own offset, not
unityfs's `write_to`: the writer lays a file out again (its own padding and alignment), and on Hollow Knight's
sharedassets104 that came to 35552 bytes for an original of 35545, so a same-length entry overwrite would have
refused the install. The edit keeps every object's length, so the splice keeps the file's; an object whose length
changed stops the run with the game left as it was. Checked on a full copy of Hollow Knight's data (386 MB, 504
serialized files): the 499 changed entries byte-identical to the step's reference output, `unzip -t` clean, the
other entries untouched, a second run changes nothing (0 entries found to replace). On a BattleXP G350 (dArkOS) the installed
1.9 GB APK took 1 min 58 s (a second run 52 s, nothing to change), every changed byte the reference's.

### `fmodcatalogs`

pmu's own step (convert's `fmodcatalogs`, for Blasphemous and asmpatch's `blasphemous-catalogs`): what
`Resources.LoadAll<Framework.Audio.FMODAudioCatalog>("FMODCatalogs/Enemies")` returns, in its order, with each
catalog's `Owner` class, written to `fmodcatalogs.txt` in the data folder (`android_data.data_path` puts it in
`Game_Data/` beside the APK, where the patched game reads it). After the header `# pmu fmodcatalogs 1`, one line a
catalog: `<container path> TAB <owner's namespace.class, or ->`. The order is the ResourceManager's container
(globalgamemanagers), whose keys Unity keeps sorted (a map): the entries under the path, each a prefab's root
GameObject whose FMODAudioCatalog component is read from its bytes (no type trees in a player's data) in the order
the class declares its fields (m_GameObject, m_Enabled, m_Script, m_Name, AssociatedCatalog, HasAssociatedCatalog,
Owner; the patch checks that order in the game's assembly), the owner's class from its MonoScript. Anything it
cannot be sure of (keys out of order, a key that starts with the path without being under it, two catalogs on a
GameObject or one in a child, an owner without its script, an owner that is not a component) writes no list, and
the patched game then loads them all at startup as the original does. A missing object behind `Owner` is `-`
(Unity's null). Blasphemous (Steam, Linux, 2017.4.40f1): 66 catalogs, 59 with an owner, 52 owner classes, in 0.7 s;
the same lines as an independent UnityPy read. The unit tests (`cargo test -p convert --lib fmodcatalogs`) cover
the field reader and the path range.

### `shadertrim`: programs the handheld never runs, out of every shader

Each asset bundle carries its own copy of every shader its materials use, and Unity keeps a loaded shader's whole
GLES3 blob decompressed and its parsed form (every platform's subprograms, their keywords) in memory: Bomb Rush
Cyberfunk's first level loads 22 copies of Standard, 3.5 MB each (88 MB of 158 MB of shaders on the 1 GB G350, the
census of a development player, below). The step, over the data and every bundle:
- `platforms` (default true): the platforms other than GLES3 dropped where the shader has GLES3 programs (the setup
  made them from D3D11 or OpenGL Core; the handheld's player reads only GLES3), with their subprograms out of the
  parsed form (a tier's parameter indices cut at the same places). Exact.
- `standard_lod300` (default true): the Standard shaders' LOD-150 SubShader (one with ForwardBase, ForwardAdd and
  ShadowCaster passes) put first, as the quality profile's `standard_lod150` does in the main data, and every
  SubShader of LOD 300 or more taken out with its GLES3 entries, the others renumbered: a SubShader after one that
  runs is never picked. The picture is the quality profile's (quality.md).
- `unused_terrain` (default true): Unity's terrain shaders (`Nature/Terrain/*`, `Hidden/TerrainEngine/*`) that
  nothing can draw with lose their SubShaders and GLES3 programs. Only a Terrain component draws with a shader no
  Material names, so with a Terrain anywhere in the data or the bundles nothing changes. Otherwise a terrain shader
  stays when a Material names it, when a shader drawn with reaches it as its fallback or a UsePass (Unity takes a
  missing pass such as the ShadowCaster from the fallback; every non-terrain shader counts as drawn with), or when
  a managed assembly names it (`Shader.Find`, UTF-16 strings). A shader's Dependency tags (AddPassShader,
  BaseMapShader, BillboardShader, Details0...) are what a Terrain draws with, so they are not followed. A file or a
  Material it cannot read keeps them all. Bomb Rush Cyberfunk's minimap bundle carries the terrain set because one
  material (City2MapMat) uses Nature/Terrain/Standard on a mesh: that one and its fallback Nature/Terrain/Diffuse
  stay, 10 go (about 25 MB of the first level's shaders on the G350).
Bomb Rush: 594 shaders, compressed blobs 30.6 -> 9.6 MB; in the first level shaders 157.8 -> 105.3 MB and Unity's
allocations 542 -> 489 MB (development player census), the level drawn as before. A ShaderLab pass's LightMode tag is
in its state's tag list (`m_State.m_Tags`, names upper case); the pass's own `m_Tags` list is there too and is often
empty.

**Measuring a 3D game's native memory.** A release player answers Unity's totals but not per object. A development
donor (tools/donor/build.sh with `DONOR_DEV=1`: `donor-<version>-il2cpp-arm64-dev.apk`, never shipped) answers
`Profiler.GetRuntimeMemorySizeLong`: its `libunity.so` in place of the install's in an emulated-rig copy (the Mono
bridge answers the development player's IL2CPP profiler calls with nothing), and the census (`UA_DUMP_MEMORY`) gives
each class's bytes and a `[dump] big <class> <MB> <name>` line for every object of 1 MB or more. Bomb Rush's first
level: Shader 158 MB, Texture2D 135, AnimationClip 133, Mesh 129.

### `shadowmask`: one-channel shadowmasks as R8 (exact)

Baked shadowmask lightmaps (Unity names them `Lightmap-<n>_comp_shadowmask`) are often stored as ARGB4444, two
bytes a texel, although a scene with one mixed light keeps its occlusion in one channel (its occlusion mask channel
0, red). Shaders read a shadowmask only as `dot(mask, unity_OcclusionMaskSelector)` (the selector one-hot on the
light's channel; a deferred pass copies it to a G-buffer target that deferred lighting reads the same way), so a
texture whose alpha, green and blue are 0 in every texel of every mip is the same as R8 (red n: n/15 in 4 bits,
n*17/255 = n/15 in 8): the step converts those, texel by texel, every mip, and leaves any other one as it is
(logged). `names` (a regex on m_Name, default `_comp_shadowmask$`). Checked for Bomb Rush Cyberfunk on the
converted shaders: all 1,246 programs that sample `unity_ShadowMask` use it in that dot or copy it to the G-buffer.
Bomb Rush: 13 shadowmasks 346.7 -> 173.3 MB, the first level's textures 142.7 -> 116 MB. `pmu-dev census3d
--bytes` prints each big ARGB4444 texture's channel ranges (the check before turning the step on).

### `exact_shaders` and `exactindex`: palette textures

Some shaders read a texel as data, not as a colour: Blasphemous's `Maikel/MaikelSpriteMasterShader` with the
keyword `PALETTE_ON` takes the blue channel as the x of a 256x1 palette (`_PaletteTex`, the skins) and outputs
that colour, with the texel's alpha; red and green never reach the picture. ASTC (or a scale) changes blue values,
another palette entry comes out, and the Penitent had magenta and cyan pixels. Two settings of the textures step
and one step after it (crates/convert/src/steps/exactindex.rs):

```toml
[convert.textures]
exact_shaders = "^Maikel/MaikelSpriteMasterShader"   # the shaders' names (a regular expression)
exact_keywords = "PALETTE_ON"                         # the keywords a material must have, all of them
exact_index = "blue"                                  # step exactindex: one byte a texel where provably exact
exact_index_skip = "^ReplicateSprite$"                # scripts that copy a renderer's sprite elsewhere
exact_index_skip_dormant = true                       # ... unless they copy only to renderers that never draw
# exact_names = "..."                                 # textures kept by name (a script's own use)
# steps = [..., "textures", "exactindex", ...]
```

**What the palette programs sample** (the textures step leaves those as the game has them): the materials of
those shaders with those keywords, their own textures, the sprite of every SpriteRenderer drawn with one, and
the sprites the clips of the Animators above such a renderer set on it. A clip names its target by the CRC-32 of
the GameObject's path below the Animator (`genericBindings[].path`; "" for the Animator's own); a clip whose sprite
curves name a palette renderer's path counts. Blasphemous: 109 textures (the Penitent's animations, every
execution as the Penitent's renderer draws it, a few props), 547 MB as RGBA32. (A first version took every clip of
every Animator above such a renderer: 137 textures, 1,032 MB, executions drawn through other materials among them.)

**exactindex** stores those it can prove are drawn only through those programs as R8: the index, transparent texels
at a reserved index K that no opaque texel of them uses (Blasphemous: 1). The programs of those keywords get, after
their own `V = texture(_MainTex, uv).wxyz;` (checked: one such line, V.y and V.z written before anything reads
them, writes inside a block not counted), the line

```text
if (V.x == 1.0 && V.z == 0.0 && V.w == 0.0) { V.w = V.y; V.x = (V.y == K) ? 0.0 : 1.0; }
```

An R8 texel samples as (r, 0, 0, 1); an RGBA32 texel reads as before unless it is (r, 0, 0, 1) with r > 0, which
the step checks for in every RGBA32 texture those programs sample (one there stops the step: everything stays as it
is). Proven, or left as the game has it:
- every use of every sprite of the texture goes through such a renderer: a renderer of another material, a clip
  whose sprite curves name several paths (or another object curve), a script of `exact_index_skip` on the
  renderer or above it, any other object that names the sprite, the texture, a clip that sets it or a controller
  that holds that clip (a MonoBehaviour field read with its class's layout, monotree.rs; a UI Image; a particle
  system; the ResourceManager's container, where Resources.Load finds it) keep it as it is. A raw PPtr match in an
  object whose layout is not known counts as a use (PlayMakerFSM's serialized actions: some textures of
  `sharedassets11` stay RGBA32 for that);
- point filtering, one mip, inline pixels, alpha 0 or 255 only (a texture with other alpha values stays RGBA32: a
  two-byte (index, alpha) form would sample as (r, g, 0, 1), and Blasphemous's RGBA32 palette textures have texels
  like (255, 204, 0, 255) that a test for it would take);
- every texel reads back as the shader read it (index where the alpha is not 0, the alpha).

**`exact_index_skip_dormant`** (the porter vouches for the game's code): a script of `exact_index_skip` does not
count when, read with its class's layout (monotree.rs), it names only its own GameObject and renderer and other
SpriteRenderers, and each of those copy targets is dormant: its GameObject inactive (`m_IsActive` 0), no clip with a
curve on a GameObject at any path that can name it (every suffix of its path: an Animator anywhere above), and
nothing that names it, its Transform, its renderer or a script on it or below it, except its own hierarchy and the
copying script (a raw match where the layout is not known counts). A dormant renderer's own sprite is no use either.
What the data cannot show: code that finds an object by name or walks a hierarchy; the porter reads the game's code
first. Blasphemous: `ReplicateSprite` on the Penitent's Body copies to `SwordMask` and `SwordEffectRenderer`, both
inactive in his prefab, named by nothing but their own `GhostTrailGenerator` (the decompiled code names neither):
81 textures as R8 instead of 24, 476 -> 119 MB; the render check below: 3,240 pairs (81 textures, 24 programs, 14 palettes, three vertex colours) and 40 for the one palette texture left RGBA32 (soft alpha), every byte the same.

The plan (textures, K) goes into the journal with the textures step, so a setup that stops goes on with the same
one. Blasphemous: 24 textures to R8 (399 -> 100 MB: the TPO-recolour executions, the Penitent's respawn, lever and
chest animations); the Penitent's own sprites stay RGBA32, because `ReplicateSprite` copies them every frame to two
renderers whose shaders (`Maikel/StencilMaskSword`, `Maikel/StencilMaskedSwordEffect`) compare their colour with a
target colour and read their alpha.

**Checked by rendering.** Each rewritten program, the original program beside it, through Mesa (llvmpipe, GLES 3.2,
surfaceless EGL), one fragment a texel: every R8 texture with the new program against its RGBA32 original with the
old one, and three RGBA32 textures the programs still sample (the Penitent's idle and dodge, the Extras menu's skin
preview) with both programs: all 24 programs (the 8 PALETTE_ON variants of each of the three shaders) with the
default palette and white, the first with all 14 palettes and two more vertex colours; 1,080 pairs, every byte the
same (a control: the R8 texture through the old program differs in 1,572,860 bytes of 2,097,152). The harness:
tools/analysis/glcmp (`docker build -t pmu-glcmp tools/analysis/glcmp`; `prep.py` writes the programs, textures and
palettes from a conversion before and after the step with UnityPy; `run.sh` renders and compares in the container).

### `pmu il2cpp`

`pmu il2cpp <data> <out> --on-device [--abi --home --pkg --jobs --keep-cpp --strip --unity
--managed-file --asmpatch --assembly-patch NAME COMMAND --streaming-assets --data-path --link-xml
--dry-run --toolchain]` and `pmu il2cpp fetch <version> [--on-device ...]` are crates/il2cpp:
il2cpp.py's toolchain and build (`tools.rs`, `build.rs`), il2cpp_device.py (`device.rs`: the tool
folder from Debian's packages (ar, data.tar.xz, `tar.rs`) and Microsoft's .NET tarball, pinned
by `lock.rs`, a copy of il2cpp_device_lock.py that a test checks; `native.rs`: the steps, the
compile scheduler, the wrappers' scripts), il2cpp_bee.py (`bee.rs`), il2cpp_mix.py (`mix.rs`),
the range reads of `fetch.rs` (pkgzip's HTTP client and NSIS reader; NDK zip members) and
tools/il2cpp/ndk-clang.sh built in (`src/ndk-clang.sh`, checked against the repository's by a
test). The build runs the same programs (UnityLinker, il2cpp, clang/lld 14 through the wrappers)
with the same command lines, environment and folders as the Python; what pmu writes itself (the
fetched parts, the tool folder and its wrappers, the staged assemblies, link.xml files, Bee's
written and copied files, the step records `.done-*` and `pmunity-done.jsonl`, il2cpp.json) is
written as the Python writes it, so either one continues the other's interrupted
build. The Docker route (no `--on-device`) stays with the Python (status 2).

`android-data --il2cpp <out>` is androiddata's: IL2CPP's Managed/ (Metadata, Resources, etc)
instead of the assemblies, the assembly list checked against il2cpp.json's, the build's versions
and StreamingAssets / data-path patches checked (il2cpp_mismatch, il2cpp_folder_patches), Unity
2020.x's `buildDate` in boot.config and 2021.x+'s `unity_app_guid` from the metadata's sha256,
`abi` in android_package.json, one APK when the data fits.

Compared with the Python (2026-11-02), in the `ua-rust` image (arm64, natively, as on the
handheld; 8 CPUs, 4 GB): `tests/golden/il2cpp_device.sh <data> <scratch> py1|rs1|py2 [options]`
runs one build at the same paths (`--keep-cpp`, so the generated C++ and the objects are kept)
and records every file left (sha256, mode) and the text the build writes;
`tests/golden/il2cpp_compare.py <a> <b> --noise <c>` compares two runs, where <c> is a second run
of the Python: what differs between two Python runs differs from build to build anyway (il2cpp's
cached objects are named by hashes of what they are built from, so they are compared by their
source, from cc.log). `KILL_AT=<n>` kills a build, every process of it, after n compiles, and
`RESUME=1` runs the next one on what it left.
`tests/golden/il2cpp_android_data.sh` runs android-data --il2cpp by both on copies of the data.
The reference Python needs OpenSSL 1.1 (handhelds have it, the image has not: `PY_SSL_LIB`).

Results (2026-11-02; every run with the setup's options, `--streaming-assets obb`):

| data | what it takes through | result |
|---|---|---|
| a 2018.4.36f1 Linux game (.NET 4.x), `--dry-run` | Unity's editor parts (il2cpp, the unityaot class libraries), NDK r16b and the IL2CPP player by range reads; UnityLinker's and il2cpp's command lines | the home's 4345 files the same, the messages and command lines the same |
| the same, the whole build | UnityLinker.exe on Mono, il2cpp.exe on .NET 8, il2cpp's own builder given its turns by the scheduler (677 compiles); the tool folder (37 Debian packages, .NET) | 5757 of 5773 files the same: the tool folder, Unity's parts, the staged assemblies, the 286 MiB of C++, global-metadata.dat, 676 of the 677 objects; libil2cpp.so of the same size. The 16 others differ between two Python runs too: UnityLinker's output (each assembly's MVID), the object of libil2cpp's Runtime.cpp (`__DATE__`, `__TIME__`) and what is linked from it, il2cpp.log's timings, cc.log's response-file name, il2cpp.json's times and memory |
| the same, killed (every process, as a power cut) after 300 compiles by one implementation and run again by the other, both ways | `.done-*`, il2cpp's object cache | "UnityLinker: done before", "il2cpp: C++ written before", "(279 / 289 done before)"; every file as a fresh build's (but for the build-to-build ones) |
| the same, `PMUNITY_IL2CPP_SCHED=0` | the job slots instead of the scheduler | the same |
| Cuphead (macOS, 2017.4.9f1, built with 2017.4.40f1's IL2CPP; .NET 3.5, the "unity" profile) | 2017.x's UnityLinker with its link.xml, Mono's class libraries, NDK r13b, MonoManager's assembly list (unityfs), 752 compiles | 4561 of 4618 files the same (451 MiB of C++, the metadata); the 57 others differ between two Python runs too (the 50 linked assemblies' MVIDs, Runtime.cpp's object, ...) |
| a 2020.3.49f1 Linux game (incremental GC) | a self-contained .NET Core il2cpp (deps.json), baselib.a, `--jobs`, the time slice, NDK r19 | 5403 of 5428 files the same; the 25 others differ between two Python runs too: 2020.3's il2cpp writes seven of its metadata tables, and so global-metadata.dat, in another order each run, and their objects with them |
| a 2022.3.36f1 Linux game (URP) | Bee's graph (780 commands; WriteFile payloads, copies), `--allowed-assembly`, NDK r23b | 6176 of 6183 files the same (libil2cpp.so too); the 7 others differ between two Python runs too (Runtime.cpp's object, Bee's own trace, the logs, the done records of what links it) |
| the same, killed after 250 compiles by pmu and finished by the Python | Bee's pmunity-done.jsonl | "553 commands (227 done before)": every file as a fresh build's (and the compiles cut short's `.o.tmp`) |
| `il2cpp fetch 6000.0.58f2 --on-device` | a mixed build's toolchain: Unity 6's editor parts, the converter (2022.3.62f3) and its compat check, the mixed folder, NDK r23b and its API 23 libraries, the tool folder | the 6856 files and the printed JSON the same |
| `android-data --il2cpp` on the builds of 2018.4, 2020.3 (boot.config's buildDate), 2022.3 (unity_app_guid) | the setup's arguments, `--consume-src --pack all` | status, every file (189, 183, 203: the APK, android_package.json, the report, what is left of the data) and the state the same |
| `apk <apk> --target arm64 --il2cpp --on-device` (the apk route's `player.il2cpp`) on two free Mono APKs (armeabi-v7a only): a 2022.3.23f1 card game (Bee, unity_app_guid) and a 2019.4.18f1 action game | apk.py's il2cpp_stub (the assemblies, boot.config, ScriptingAssemblies.json out of the APK), the build with the data's version and MonoManager's list, il2cpp_apk (base.apk without lib/, the assemblies and the signature, with IL2CPP's Managed/ stored and aligned), lib/ from the IL2CPP player | 5786 of 5794 and 5021 of 5032 files the same, base.apk among them (and libil2cpp.so for the 2022.3 game); the others differ between two Python runs too (Runtime.cpp's object and what is linked from it, the logs, android_package.json's `build_seconds`) |
| the 2018.4 game through the route on pmu alone | `il2cpp --on-device`, `convert` (shaders, settings), `android-data --il2cpp`, then the arm64 rig (tools/emu) | its title menu ("Scripting Backend 'il2cpp', CPU 'arm64-v8a'"), no exception |

pmu is not faster at this: the time is UnityLinker's, il2cpp's and the compilers' (the same programs);
what pmu saves is the setup's Python (its unpacking and its memory beside the compilers). Not run on
a handheld yet (the builds are an hour or more on a Cortex-A53).

## Building and testing

The image `ua-rust` (arm64 Debian bookworm) has Rust 1.88 with the `aarch64-unknown-linux-musl`
target, armhf glibc (for `pmu-dev elf-imports`) and no Python (images built before 2026-11-27 had the
reference Python at `/opt/py` and `/opt/pylibs`). Its recipe is `setup-rs/docker/Dockerfile`, then `Dockerfile.gcc10` on
top of it (the commands and the file it takes, which is not in the repository, are in its first
lines). A release's pmu embeds one file of that image, UnityPy's class database
(`/opt/unitypy/lzma.tpk`, `$PMU_TPK` in the image), so the same image gives the same binary. On Apple silicon it runs natively. Builds, the crate cache, the test data and the scratch folder
live in Docker volumes (bind mounts of the host's disks are slow; a build's output is copied out
with `docker cp` or a `cat` from the container when needed): `pmu-target` for the builds
(`RS_TARGET_VOLUME`; a few GB, `/target/<worktree's name>` in it) and `pmu-cargo` for the crate
cache (`RS_CARGO_VOLUME`), shared by every worktree; `RS_IMAGE` another image (default `ua-rust`); `RS_MEM` (1g; `build_pmu.sh` 3g) and
`RS_JOBS` (2) size the container. Docker keeps its volumes in its disk image on the computer's
own disk, which grows with every worktree's build (a few GB each) and does not shrink by itself:
where that disk is short, `RS_TARGET_VOLUME` can be an absolute folder on another disk (Docker
mounts it instead of the volume; slower, and builds stay whole, as incremental ones are off). `build_pmu.sh` copies setup-rs to `$TMPDIR` (default `/tmp`)
first, so the binary names no checkout's folders.

**On an x86-64 host** `build_pmu.sh` builds in `ua-rust-cross` (`setup-rs/docker/Dockerfile.cross`,
on top of `ua-rust`, whose class database it copies): amd64 Debian bookworm with Rust 1.88.0 and the
same compilers as Debian cross compilers (GCC 12.2 for C, the bullseye GCC 10.2.1 for the
astc-encoder and crunch C++, binutils 2.40, musl 1.2.3), in the volume `pmu-target-cross` with all
cores. Nothing runs emulated: a clean build takes about 10 minutes where `ua-rust` under QEMU takes two
hours or more. Compared with `ua-rust`'s build of the same commit, every C and C++ object has the same
code and data (the C objects' `.comment` names the cross package, `12.2.0-14` against
`12.2.0-14+deb12u1`). The binaries are not byte-identical: Cargo hashes the host (`rustc -vV`) into
each crate's metadata, which is in every mangled symbol name, so the Rust code is laid out
differently. What they make is the same: a whole convert (shaders, settings, audio, quality,
textures) of a Unity 2018.4 game's data with each, all 155 files byte-identical (sha256).
`PMU_IMAGE=ua-rust` builds emulated as before. The tests still run in `ua-rust` (`rs.sh`; they run
the reference Python).

```bash
RS_ROOT=<the shared setup's folder> setup-rs/tools/rs.sh <worktree> cargo test
RS_ROOT=... setup-rs/tools/rs.sh <worktree> cargo build --release --target aarch64-unknown-linux-musl
```

The musl build links with the image's gcc and musl-tools (`aarch64-linux-musl-gcc` for the C
parts the crates build): no cross linker is needed on an arm64 host.

Golden tests read real game data from `$PMU_TEST_DATA` (never committed, never named in the
repository by its path): `Cuphead.app` (GOG, with the DLC), `pkg/` (GOG's installers),
`converted-fast/` (the Python's `convert` output for that game, fast quality), `donor/` (the donor
APKs), `guides/` (ASTC guides), `cuphead/` (`cuphead.json`, `animclips.py`, `dlc_bundles.txt`). They
are mounted read-only: a test that changes files works on its own copy in a scratch folder. Unit
tests use small made-up data built in the test (no Unity or game files in the repository).

`pmu android-data` makes the video shader as video.py does (Hidden/VideoDecodeAndroid from the
data's Hidden/VideoDecode, the game's clips sniffed for BT.601 or BT.709; the GLSL is
`crates/androiddata/src/video_decode_android.shader`, a copy of the Python's); a bundle with
several serialized files and streamed textures (`--inline-textures`: the Python's in-memory path)
is inlined as the Python inlines it, one texture at a time (2026-11-02; before, status 2:
`tests/golden/inline_scenes.sh` compares the two on made-up scene bundles). A serialized file too
big for one archive with its textures inlined keeps its `.resS`, split into parts that fit one (`crates/androiddata/src/ress_split.rs`; the Python stops at
packing there): [android-data.md](android-data.md), section 4. `cargo test -p androiddata` (with
`PMU_TPK`) runs that on made-up 2021.3 data (`tests/ress_split.rs`): the parts, the rewritten
streams, the archives within a lowered limit, every texture read back from them. The test-only
knobs `PMU_ZIP_LIMIT` and `PMU_RESS_SPLIT` (same page) make it happen on small data.

`androiddata`'s golden test, `tests/golden/android_data.sh <scratch> [mini32 mini64 obb video space 32 64]`,
runs the Python and pmu with the setups' exact invocations on copies of `converted-fast` (the whole
game, or a part of it for the mini cases) and compares status, the output folder, every archive's
entries and the data `--consume-src` leaves.

`pmu apk` (crates/apk) is apk.py's import: the zips it writes (split asset packs merged into one
APK, an App Bundle rebuilt) are zipfile's, entry by entry (the local header written again with the
CRC and sizes, stored data aligned by the zipalign-style extra field), deflated with zlib's own
deflate at its default level (`libz-sys` built with its bundled zlib: Python's zipfile compresses
with the system's zlib, and zlib-rs, which pkgzip reads with, gives other bytes); PlayerSettings,
BuildSettings and MonoManager are read with unityfs and UnityPy's class database (a stored entry in
place, a compressed one in memory, as the Python holds it). `cargo test -p apk` (with `PMU_TPK`)
runs it on made-up builds (binary and protobuf manifests written in the test); the golden test runs
both implementations case by case and compared status, stdout, stderr and every output file (retired
with the Python: `git show 2147a04:setup-rs/tests/golden/apk_golden.py`).

`shaderx`'s golden data comes from the reference Python: `tests/golden/shaderx_golden.py <data>
<config.json> <out> [--converted <converted data>]` runs the shaders step's own code on every Shader
and saves inputs, outputs and every program translation to `<out>`; then
`rs.sh <worktree> env SHADERX_GOLDEN=<out> cargo test --release -p shaderx` compares them.

texcodec's golden tests take their data from the Python, run in the same image:
`tests/golden/textures_golden.py dump <data> <config.json> <dir> [--set textures.k=v] [--range a:b]`
runs the textures step's own per-texture code and writes each texture's fields, raw pixels and
result to `<dir>`; `TEXCODEC_GOLDEN=<dir> cargo test -p texcodec --release --test golden` checks
texcodec against it (same decisions, same bytes). `tests/golden/texcodec_fuzz.py <dir>` and
`TEXCODEC_FUZZ=<dir> ... --test libs` do the same for the libraries on made-up images (every
format, resize boxes, every ASTC preset and tier, other block sizes). Run them for the musl target
too (`--target aarch64-unknown-linux-musl`): the shipped binary has musl's libm.

`unityfs`'s golden test runs the crate (its example `golden`) and the Python (pmunity with UnityPy)
over every Unity file of a data folder and compares what each reads and writes: every object's
value tree and its bytes written back, the file saved unchanged, after an edit, and (a bundle) with
its textures inlined, every block decompressed and compressed again, the platform patched in place:

```bash
RS_ROOT=... setup-rs/tools/rs.sh <worktree> sh tests/golden/unityfs.sh "$PMU_TEST_DATA/Cuphead.app/Contents/Resources/Data" <scratch>/out
```

A build folder in a Docker volume (`RS_MOUNTS="$RS_MOUNTS <volume>:/rt"`, `CARGO_TARGET_DIR=/rt`)
builds far faster than one on a shared host folder.

## Compared with the Python on games (history)

Retired with the Python (2026-11-27; the tools are in git history before it, e.g. `git show
2147a04:tools/regress/pmu_pair.py`): the record below is what made pmu the setup's only converter.
`regress.py pmu` ran each game of
the regression list through the android route's commands twice, by the Python and by pmu, in the
`ua-rust` image, on two copies of the data at the same path, and compares exit statuses, every file
(size and SHA-256), the archives' entries and the journal. `--builtin` does the same on the desktop
player's built-in resources (`unity default resources`: Unity's own shaders and compute shaders for
every platform), `--set`, `--steps` and `--convert-only` pick what convert does, and
`tools/regress/pmu_pair.py` runs one data folder or a subset of its files. Differences that are not
failures: the journal's `audio.switch` order, a traceback against pmu's message, android-data's
state file's source mtimes and log lines (timings taken out; `make_android_data.log` still differs
beyond its timings, as a note).

Results on 2026-11-02 (branch rust-cover). Most of the list's corpus games are no longer on this
machine; these are what it had: six corpus games with Linux builds (unsung-warriors 2017.4,
loco-motive 2018.4, buggish 2019.4, tom-city 2020.3, hook-game 2021.3, tiny-kingdom 2022.3),
Cuphead (macOS, 2017.4), Hollow Knight (Linux, 6000.0) and Unity 2017.4.9's Windows player. Every
run below gave the same files on both sides.

| what | data | result |
|---|---|---|
| a port's whole setup: convert with `port new`'s config and the check's suggestions, then `android-data --consume-src --verify-bundles 2 --pack all` with the player pmu fetched | the six corpus games | the same APK and OBBs for five; unsung-warriors: the Python stopped in android-data (a realtime GI file read twice, its NEON twin, with `--consume-src`) where pmu, fixed for it, finishes; without `--consume-src` the same |
| the quality step (`quality.profile=handheld`) | the six | the same (tiny-kingdom: URP's assets edited through monotree.rs; the others: QualitySettings caps) |
| compute shaders and every GLES3 program rebuilt from OpenGL Core (`replace`) | the built-in resources of the six, Cuphead and Hollow Knight | the same (5 - 6 shaders and 1 - 7 compute shaders each; Hollow Knight: 3 of 7 compute shaders, 50 kernels) |
| Direct3D 11 (`from: ["d3d11"]`) | the built-in resources of the six, Hollow Knight and the Windows player | the same (5 - 6 shaders, 15 - 19 programs each) |
| Vulkan (`from: ["vulkan"]`) | the built-in resources of the six and Hollow Knight; the six games' own shaders; Hollow Knight's own (resources.assets, sharedassets0, the built-in extra) | the same (the games: 36 - 87 shaders, 156 - 2556 programs each; Hollow Knight 160 shaders, 759 programs) |
| `fused_post` (with `grab_fetch: "always"` and the quality step) | Hollow Knight's resources.assets | the same: a three-shader chain fused (rgba8), a two-shader chain, chains left as they are |
| Metal (`from: ["metal"]`) | the built-in resources of the five games of 2018.4 - 2022.3 and Hollow Knight | the same (19 - 23 programs each, every layout of the GL programs: 2018, 2019, 2020.1+, 2021.2+ with parameter entries); unsung-warriors' and Cuphead's (2017.4): both stop the same way |
| `route --env` | 16 paths (each Linux build, its data folder and executable, the folders above up to the whole corpus, Hollow Knight, Cuphead's app, missing folders) and 16 made-up builds | the same output and exit status in all 64 runs (with `--env` and `--env --json`) |

Then on 2026-11-02 (branch rust-apk), with free games downloaded for it (itch.io; deleted after):

| what | data | result |
|---|---|---|
| Metal, the games' own shaders (`--set 'shaders.from=["metal"]' --convert-only`: port new's steps and the check's suggestions) | four Metal-only macOS builds: 2020.3.49, 2021.3.16 (URP), 2022.3.4 (URP), 6000.3.11 | the same files (184, 318, 220 and 1342 programs; the SubShaders left out the same: MSL with `base_vertex`, writable textures, device buffers, multisampled arrays) |
| | a 6000.6.5 macOS build | both stop the same way in the shaders step (writing a Shader object: the Python's struct.error, pmu's "data: -1 out of range"): 6000.6's Metal entries are a gap of the Python's too |
| Vulkan of 6000.6's typed layout (`--set 'shaders.from=["vulkan"]' --convert-only`, and `--builtin`) | two 6000.6 Linux builds (6000.6.2, 6000.6.5) | the same files: the games' own shaders (97 shaders, 526 programs; 85, 701) and their players' built-in resources (5 shaders, 14 programs each); pmu stopped with status 2 before |
| a JSON converter plugin (`pmu_pair.py --plugin`: QualitySettings, AudioManager, Light, Camera and Material fields) | three corpus games (2018.4, 2020.3, 2022.3) | the same files (26 objects edited in the 2020.3 game); the 2022.3 game: both stop with the same message (a field its Materials do not have) |
| `apk` (`tests/golden/apk_golden.py`, the musl build) | 71 made-up builds (79 since `--il2cpp --on-device` is ported: its dry run, its refusals before the build: 2017.3, 2017.4 before .16, 6000.3, an IL2CPP build with only armeabi-v7a, no assemblies; 79 of 79 the same); four free games' APKs (2019.4 and 2022.3 Mono armv7, 2021.3 and 2022.3 IL2CPP), each as it is and laid out again from its own files as split APKs, an XAPK, an APKS, an App Bundle and an APK with its data in an OBB | 107 of 107 the same: exit status, stdout, stderr, every output file (base.apk merged or rebuilt, lib/, OBBs, android_package.json) |

## Porter plugins without Python

A port's converter plugin in Python (a file with `STEPS = {name: function(job)}`, run in the
converter's process with the job's API) cannot run on pmu. (Since 2026-11-27 the Python is retired: what
follows about it is how the two were checked against each other.) Two ways keep such a port's release free
of the Python ([plugins.md](plugins.md#converter-plugins-a-ports-own-conversion-steps)):

- A JSON plugin (2026-11-02): named steps of field edits (a glob over the data files, the class,
  a glob over m_Name, field paths and values), which pmu (`crates/convert/src/steps/edits.rs`) and
  the Python (`convert/pmunity/edits.py`, plugged into `--plugin` by the file's `.json`) run the
  same way, with the same messages; `pmu_covers` counts it as pmu's. Nothing of the porter's runs,
  so nothing needs a sandbox or a protocol. Checked with `tests/golden/convert_madeup.sh` (the
  `edits` cases) and the retired `pmu_pair.py --plugin` (above). MonoBehaviours are refused (their fields
  need the game's assemblies' type trees, which neither implementation gives a plugin).
- A step built into pmu, chosen by the file's name (`--plugin <dir>/animclips.py` or `--plugin
  animclips`; `plugin()` in `crates/convert/src/steps/mod.rs`, `PMU_PLUGINS` in port.py):
  Cuphead's animclips. The plugin's step is ported into `crates/convert/src/steps/<name>.rs`,
  checked against the plugin on the game's data (then `pmu_pair.py --plugin <file>`, retired), its name added
  to `plugin()` and `PMU_PLUGINS`. Built-ins are matched by the file's name only: a porter's own
  plugin called `animclips.py` would run Cuphead's step, so a new plugin needs a name of its own.

A porter's program speaking a JSON protocol with pmu was the other design looked at: it would
need the job's API (files, objects, type trees, the journal) as a protocol, a program the
handheld can run, and the porter's code run by the setup; field edits cover what the ports seen
change, with none of that. This repository has no converter plugins of its own (animclips lives
in portmaster-cuphead and is built in).

## What is left, and why

- `il2cpp` and `apk --il2cpp` without `--on-device` (the Docker route of a porter's PC:
  tools/il2cpp/root.sh's folders in a stock container): status 2. pmu is for the handheld; a PC
  runs the Python.
- Unity 2023.1 - 6000.2's mixed builds (crates/il2cpp's mix.rs) are compared on `il2cpp fetch` (the
  converter, the mixed folder, NDK r23b's API 23 libraries) but not on a whole build: no Mono game
  of those versions was on this machine.
- A porter's Python converter plugin (above): the release ships the Python; a JSON plugin or a
  built-in step avoids it. Such a release's converter also leaves scene bundles as they are (the
  Python opens one serialized file a bundle): `port check` says so for a game that has them.
- The quality step still looks at no StreamingAssets bundle (scenes, lights and URP data there
  keep the game's quality; it says so in its summary), scene bundles included.
- `tests/golden/scene_bundles.py`'s reference needs serialized files that carry their Unity
  version (taken out of the bundle, a file without one does not open as a plain file: the 6000.x
  Addressables bundles of shaders.md); Gungeon's (2017.4) and the made-up ones do.
- Metal entries of Unity 6000.6: the Python stops on them too (a 6000.6.5 macOS build: both
  stop in the shaders step, status 1), so there is nothing to compare yet.
- The comparison itself: the corpus games of the regression list that are gone from this machine
  (Windows builds through Direct3D 11, more macOS and Unity 6 games, compressed builds, Vulkan-only
  ones) are where a divergence would show next.

## Fuzzing

What pmu reads comes from a download or an SD card: a damaged or hostile file must end in an
error and the command's exit status, never a panic, a hang, the end of the stack or an
allocation the file asks for. `setup-rs/fuzz/` (cargo-fuzz, libFuzzer; a workspace of its own,
outside the setup's builds and tests) has a target for each parser of untrusted bytes:

| target | reads |
|---|---|
| `zip` | the end record, central directory, local headers and data (stored, deflate, bzip2, LZMA); `zip-extract` |
| `nsis` | an NSIS installer: first header, script header (LZMA, deflate, Unity 6's chunks), entries, strings, files |
| `macpkg` | a .pkg: the xar header and TOC, each file's data, `macpkg` unpacking it |
| `cpio` | odc and newc archives |
| `pbzx` | pbzx, gzip, xar's zlib and bzip2, xz and .lzma chunks (the first byte picks one) |
| `http` | an HTTP response (status, 1xx, headers, chunked or sized body) and a redirect's URL |
| `bundle` | a UnityFS bundle: header, blocks info, blocks, nodes, unpacking, the bundle opened, its objects read and written back, inlined |
| `bundle_tools` | `unpack`'s data.unity3d reader and android-data's platform patching in place |
| `serialized` | a serialized file: header, metadata, type trees, every object read (the file's trees, else the class database's) and saved |
| `typetree` | a type tree (blob or old format) and an object read and written with it, managed references included |
| `texture`, `texture_encode` | a texture's fields and data decoded, scaled, prepared; small ones encoded to ASTC (search and guided) |
| `glsl`, `grabfetch` | a program through the GLSL ES rewriting; grab_fetch's check and rewrite |
| `shader_blob` | a Shader's blob fields: LZ4 blocks, entry tables, entries, written back |
| `clrmeta` | a game's managed DLL as android-data reads its .NET metadata |
| `journal` | `.pmunity.json` and the JSON pmu reads (convert's and android-data's), `journal-files`, a job resumed on it |
| `args` | command lines: pmu's argparse rules (cmd/argp.rs), `convert`'s and `android-data`'s |

The seeds are made up: `cargo run --example seeds <corpus>` (with `PMU_TPK`) writes them,
archives, installers and streams built there and Unity files from the convert tests' made-up
data. Corpora and crash files stay out of the repository (`fuzz/.gitignore`). In the image
(Rust 1.88, stable: `RUSTC_BOOTSTRAP=1` for the sanitizer; cargo-fuzz 0.12.0, the last that
builds with 1.88, `cargo install cargo-fuzz@0.12.0 --locked`), from `setup-rs/fuzz`:

```bash
export RUSTC_BOOTSTRAP=1 RUSTFLAGS=-Cdebuginfo=line-tables-only
cargo fuzz build -a --strip-dead-code
cargo fuzz run -a --strip-dead-code nsis <corpus>/nsis -- -max_total_time=600 -rss_limit_mb=1024 \
  -malloc_limit_mb=512 -max_len=32768
```

`-a` keeps the overflow checks; `-malloc_limit_mb=512` makes any allocation a small input
asks for past half the handhelds' memory a finding. The image has no llvm-symbolizer:
`ASAN_OPTIONS=symbolize=0` and `addr2line -f -C -i -e <target> <offsets>` name the frames.

What the targets found (each fixed with a regression test of made-up bytes):

- Sizes and counts allocated before they were checked: unityfs's `read_vec` (a blocks info or
  an object of up to 4 GB), the blocks and nodes counts, LZ4 sizes past what a block can make
  (255 bytes a byte), LZMA blocks' room, unpack's and the platform patch's blocks; shaderx's
  LZ4 size; texcodec's pixels for a texture whose fields say 2^20 x 2^20 (the data is checked
  to hold the image first, as the whole decode checks it); `Bundle::unpack`'s 1 MB buffer a
  node (4 MB in all now); the .NET reader's row counts and android-data's stream reads.
- Integer overflow on a file's numbers: zip64 header offsets, NSIS's entry size, string table
  and data length (Python's integers: negative where the Python's are), xar's data ends,
  negative bundle node offsets, a node offset wrapping around, unpack's file ranges, a bundle's
  size field, texture sizes, Shader blob offsets, slices of i64::MIN, a .NET section offset
  near 4 GB and row counts of 2^32 - 1, a BC7 endpoint of 8 bits (`u8 >> 8`; the bytes are
  Pillow's).
- Panics on short or odd data: an NSIS solid header chunk cut short, a Shader platform with no
  segments, an LZ4 match of offset 0 in the platform patch.
- Recursion: type trees nested deeper than 256 (the old format's levels, a managed reference of
  its own class) and JSON nested deeper than 500 (a damaged journal counts as damaged) are
  errors; an object is read into at most a million values and 16 for each of its bytes (two
  billion empty structs, a million elements of structs nested around nothing).
- Decompression bombs and dictionaries: an LZMA dictionary a file asks for is allocated up to
  256 MB (exact for any smaller output); an NSIS file or script header up to 1 GB (Unity 6's
  chunks 2 MB each); a pbzx chunk up to 64 MB (Apple's are 16); a xar TOC up to 64 MB; a cpio
  name up to 256 KB.
- HTTP (by review, then its target): bodies past the request's range (and 64 KB) or 64 MB, lines
  past 64 KB and more than 100 headers (http.client's limits) are errors, not allocations.

None of this changes what a well-formed file gives (the bounds are far above what real data
needs): a limit reached is an error with its message, the command's status 1 (pkgzip's, unityfs's,
texcodec's and shaderx's errors as before; a damaged journal is status 5).

## On the handheld: time, memory, bad conditions (2026-11-02)

Hollow Knight's whole setup (the release's patchscript; GOG's Linux installer in `gamedata/`, Unity's
player placed beforehand: the handheld had no network) on the RG34XX-SP (4x Cortex-A53 at 1.5 GHz,
1 GB, Knulli; the card's `/userdata` is exFAT through FUSE, 87-91 % full), measured with
`tools/device/setupstat.py` beside it (every 2 s: the cores, memory, the card's I/O, the FUSE
daemon, each tool's CPU, memory and I/O; `setupstat_report.py` sums it up) and `PMU_PROF=1` (pmu's
wall time per stage on stderr, after each convert step). Main's pmu (8195e6c), then this branch's
twice (before and after its last two changes) on fresh copies of the game, the same card, each phase
started cool (CPU and GPU <= 50 C); the stock clocks and governors (the step's heat lowers the CPU's
clock: up to 75 C):

| step | main | branch, first | branch | what limits it (main) |
|---|---|---|---|---|
| unpacking (PortMaster's 7-Zip, not pmu) | 481 s | 483 s | 483 s | the card: 4.9 GB written at 10.7 MB/s, 0.24 cores busy |
| `player fetch` (the arm64 container, the network) | 13.6 s, 0.6 s CPU, 34 MB | | | 151 range requests for 13.3 MB |
| `winbcl` | 0.8 s | | | (nothing to do for this game) |
| convert: shaders | 138 s | 35.6 s | 36.4 s | pmu 0.08 cores busy: for each of the 1005 files a journal write with its two syncs (78 ms) and a scratch folder made and removed (14 ms) |
| convert: settings, audio | 11.9 s | 11.8 s | 11.0 s | |
| convert: textures | 1575 s | 1439 s | **1359 s** (pmu 2.5 cores busy) | 2.1 of 4 cores busy (1.9 with the steps before): the encoder's slowest thread on each small texture, reads waited for (~10-16 MB/s), the syncs of each converted file |
| convert | **1725 s** | 1486 s | **1407 s** (-18 %) | |
| convert, peak RSS; MemAvailable's low | 169 MB; 582 MB | 252 MB; 503 MB | 222 MB; 529 MB | |
| android-data | 777 s, 265 MB (asmpatch, a child: 256 MB) | 779 s | (as first) | the card: placing reads 3.0 GB and writes 2.5 GB (the inlined files), packing reads and writes 4.0 GB at 9.8 MB/s each, the card 90 % busy; pmu 0.16 cores |
| installing | 8 s | 7 s | | |
| **the setup** | **49.9 min** | **46.0 min** | **44.6 min** (-11 %; packing and installing as first) | |

(The 47-minute run of 2026-11-01 was main's pmu on the same card, less full: 86 %.) "Branch,
first": all but the last two changes below (the strips on the workers, the read-ahead's
order): it read 2.4 GB more than main (6.4 GB), the next textures' streams again after one left out.
android-data is the same code in both. The APK and OBB of main and branch: the same bytes (sha256
18182a99... and 88323ed0..., also those of the 47-minute run of 2026-11-01); every file of the data
folder after converting (1747 files: serialized files, streams, the journal) the same, with both
branch builds.

**The card** (`tools/device/cardbench.py`, through the FUSE mount):

| what | cost |
|---|---|
| a random read of 4 / 16 / 64 / 256 / 1024 KiB | 0.9 / 1.5 / 5.4 / 28.7 / 64.9 ms |
| a sequential read in 1 MiB reads | 20.7 MiB/s |
| a journal write as convert's (80 KiB, fsync, rename, the folder synced) | 78 ms (1.1 ms without the syncs) |
| two folders made and removed | 13.6 ms |
| 100 MiB written (32 KiB to 4 MiB writes) | 54-145 MiB/s into the page cache, 17-18 MiB/s with the fsync |

So the setup's time on the card goes to its syncs (each one waits for all the card's dirty data
and a flush) and to moving bytes at ~10-20 MB/s; the CPU waits whenever a step reads, syncs or
writes on its own thread.

### What changed (byte-identical)

| change | where | what it saves |
|---|---|---|
| the marks of files a step leaves as they were go to the journal with the next changed file's mark, at the step's end, or 2 s after the last write (`mark_unchanged`, `flush`); a run killed before such a write looks at those files again and leaves them again | convert `job.rs`, shaders and textures steps | ~2 x 1000 journal writes (78 ms each) |
| one scratch folder a step, made when something spills into it, emptied after each file (`work_dir_lazy`, `drop_spill`); the textures step's stream file made with its first blob | convert | 2 x 1005 folders made and removed, ~600 empty files |
| commit's last journal write (the end of `pending`) merged with the file's mark (`commit_then_mark`) | textures step | one journal write (2 syncs) a converted file |
| the next 8 textures' objects read early, their streams read in order by a reader thread, up to 32 MB ahead (in the textures' order: one read out of turn made the step read the next ones again, 2.4 GB more on Hollow Knight in the first try) | textures step `Streams` | the main thread's waits for the card (~10-16 MB/s for a texture's read) |
| a file's textures converted on workers, one per core, each with its own encoder on one core: those under 1 Mpix (new size) whole, a big single-level texture kept at its size a strip (512K pixels) each; their turns finished in the file's order (the stream, the objects, the totals as one texture at a time makes them); other big textures (mip levels, scaled) alone on every core, as before; what the workers' turns hold together is kept under a quarter of MemAvailable (at most 160 MB; a cgroup's limit counts) | textures step `Turns`, `Pool`; texcodec `strips`, `strip` | the encoder's barriers on each texture (its slowest thread), its threads started for each, the main thread's own work between textures |
| converted files written by a thread of their own (`unityfs::bgwrite::BgWriter`), the new stream synced every 16 MB as it is written | unityfs, textures step, android-data's inlining | the waits of write() for the card; the sync before the rename waits for the last part only |
| an archive's entries read three 1 MiB chunks ahead while written | pkgzip `write_zip` | read and write in turn |
| android-data's state written at most every 2 s while files are consumed (a consumed file is told by its source gone and its copy there, as before) | android-data | ~1240 writes of a growing JSON |

On a part of the game on the handheld (globalgamemanagers, resources and sharedassets 0-19, 771 MB,
`convert` as the setup runs it, `PMU_PROF=1`), every converted file and the journal the same:

| | main | lazy journal + read-ahead + pool | + strips on the pool, read-ahead in order, synced on the way |
|---|---|---|---|
| wall | 307.7 s | 281.5 s | **253.2 s** (-18 %) |
| CPU (user + system) | 705 s (2.3 cores) | 733 s | 720 s (2.8 cores) |
| the main thread waiting for texture reads | 47.8 s | 21.6 s | 27.0 s |
| ... for its syncs before the renames | 16.7 s | 20.1 s | 11.1 s |
| ... for journal writes | 4.7 s | 4.2 s | 2.8 s |
| peak RSS | 75 MB | 159 MB | 158 MB |

(The journal, scratch folders and a texture read ahead alone, without workers: 304.7 s.) The rest of the time
is the encoder: astc-encoder's search on the blocks the guided encoder leaves to it (12 % of
Hollow Knight's blocks) and the guided pass itself, at ~2.8 of the 4 cores; what keeps the fourth
idle is the main thread's work at each file's start (its tables, the first textures' reads) and the
card's writes when a file is committed.

What did not pay or was not done: the encoder itself (astc-encoder's NEON build) is the CPU, and
its blocks decide the bytes: a faster build (`-mtune=cortex-a53`, clang) would have to be checked
block by block against GCC 10's; a deeper pipeline across files (the next file's reads while this
one's last textures are encoded) would hide the few seconds at each file's start.

### Same output

- Hollow Knight on the handheld, the whole setup with main and with the branch: the APK and OBB
  sha256 the same; after converting (before packing), every file of the data folder (1747 files:
  serialized files, streams, the journal) the same, with both branch builds.
- The part of the game above on the handheld, converted by main, by the branch, and by the branch
  without workers (`PMU_TEXTURE_POOL_MB=0`): every file and the journal the same.
- In the arm64 container (Docker, 4 CPUs, 1 GB): the same part of Hollow Knight with its Managed,
  Plugins and the rest of the data folder through convert and android-data as the setup runs them
  (`--consume-src --pack all`, asmpatch): every converted file, the APK, OBB, tree and report the
  same (the state file holds the run's mtimes: it differs between any two runs, main's too); a
  Cuphead sample (ten atlas bundles, `resources.assets`, `sharedassets1`, Cuphead's config, guided
  ASTC): every file and the guided blocks' counts the same.
- `cargo test --workspace` (the textures step with workers on made-up data, the folder lock,
  BgWriter's writes, seeks and errors); `tests/golden/convert_madeup.sh` (pmu against the Python,
  every case); `tests/golden/android_data.sh` mini32 and space (pmu against the Python).

### Bad conditions

What each does with this branch's pmu, tested on the handheld (part of the game) and in the arm64
container (Docker, `--memory` without swap, a tmpfs as the card), next to main's:

| condition | what happens |
|---|---|
| convert killed (-9) at any point, then run again | goes on from the journal: the files done are skipped, a file cut short is done again from its source (its new files are in `.pmunity-work` until renamed together through `pending`). Container: killed at 7 points in a row (1-23 s), then to the end: every converted file and the journal as an uninterrupted run's. Handheld, the part of the game: killed 40 s into a run (31 files journaled) and 130 s into the next (33: inside resources.assets), then run to the end (a second launch refused meanwhile): every file and the journal as an uninterrupted run's. A run killed again and again inside one big file (resources.assets: 20 s in the container, ~3 min on the handheld) never got past it: the journal moves a file at a time. Since 2026-11-21 a big file's converted textures are kept as they are finished (`textures.checkpoint_mb`), and the `exact_shaders` index too: a run that goes on encodes only what the stopped one had not, and writes the same file ([setup-speed.md](setup-speed.md#a-setup-stopped-often-now-goes-on-2026-11-21)) |
| android-data killed (-9) at any point, then run again | placing goes on from its state and `--consume-src`'s files already moved; an archive cut short (`<name>.tmp`) is written again. Container, killed at 0.5-5 s: the APK, OBB and tree the same; the report lists only what the last run placed |
| the power cut while android-data `--consume-src` runs | a file's new copy is synced to the card (the file, then its folder's entry) before the file it was made from is removed or replaced, a file changed in place before it gets its name in the output, and the state is written only after a sync of the card (`syncfs`), itself synced before its rename: a rerun trusts "its source gone, its copy there". Not proven by a pulled card (tests: unityfs `syncs_a_file_and_a_folder`, pkgzip and androiddata's own); the bytes written are the same. Not covered: the end of a `.resS` split (the source cut down to its first part once the other parts are on the card) is not one step |
| the power cut while unpack runs (a compressed build's data.unity3d) | each file is synced under its `.tmp` name before its rename, and the folders after the renames, before the archive is removed: a rerun finds every unpacked file whole, or `data.unity3d` still there, which the setups then unpack again (2026-11-12: they unpacked only where `globalgamemanagers` was missing, and kept an archive an unpack cut off left beside its first files, which the player reads first) |
| unpack stopped part way, then run again (a setup paused for another device user, the battery, the power button) | goes on where it was. Each file is renamed from `<name>.tmp` as soon as it is written and synced, so a stopped unpack keeps what it finished. Before the first file, unpack writes and syncs a marker `.pmu-unpack` holding the archive's size and modification time. A fresh start (no marker for this archive) first removes whatever lies under the table's names, such as an older copy of the game, so any file found under its name later was written under this marker. No clock is trusted: R36S-class handhelds such as the G350 have no RTC, and their date can go back across a reboot. On a rerun with the same marker, a file is skipped only if it has no `.tmp` and its length is the archive table's; a file cut short or a `.tmp` left over is written again. A different archive (a newer copy of the game) gets a new marker, and nothing is skipped. The marker is removed after the last file and its folders are synced; the `data.unity3d` removal stays last. Before this, a G350 setup paused inside unpack started its 7.6 minutes again on every resume (2026-11-19). Test: `unpack_resumes`, where the resumed output is byte-identical to an unpack in one go. |
| a card too full | convert: status 3 before a file is begun (`need_space`, "ERROR: not enough free space to convert <file>: N MB free, M MB needed"); the textures step counts its scratch file of saved objects too (`objects.spill`: the textures' objects past `spill_mb` at their size now, an estimate), 2026-11-19: before, a card with room for the new file but not for that one gave ENOSPC part way through, also status 3, nothing lost); android-data: status 4 before the archives (`pack: the APK and OBB need ... free N GiB more on the card`; it keeps 200 MB spare for what the setup writes after them, the player's libraries copied into the port: 1 GiB until 2026-11-21, which turned away cards with room for the game; from Ronax's Broforce port). New: a card that fills up while a file is written (another program writing; an estimate short; android-data's placing, which has no check of its own) gives the same statuses, with the file and "the card is full: free some space on it, then launch again" (`.../.pmunity-work/textures/stream.new: No space left on device`, `.../resources.assets.tmp`); main: status 1 and `No space left on device (os error 28)` without the file (the Python: a traceback). After space is freed the run goes on and the files come out the same (container: convert's every file and journal) |
| low memory | the arm64 container at 600 and 650 MB without swap: convert and android-data of the part of the game pass, the same files. At 450 MB android-data is killed while asmpatch (a .NET process, 236 MB anonymous) runs beside pmu (138 MB). On the handheld: convert's peak RSS 222 MB (main 169 MB: the workers' encoders, a context a tier, ~3.5 MB apiece, and their textures), MemAvailable at least 529 MB while converting (main 582 MB); android-data 265 MB with asmpatch's 256 MB as both, MemAvailable at least 489 MB |
| a second launch while one runs | convert and android-data lock the data folder (`flock` on the folder itself: no file is made, and the lock goes with the process when it is killed): the second stops at once, status 1, "<folder>: another pmu convert is converting this folder (a setup still running?): wait for it to end, then launch again". Main ran both, each undoing the other's files. On the handheld (exFAT through FUSE: the kernel's own locks, which the FUSE daemon need not know of) the second stopped at once, the first ran on |
| the open-file limit | a port's setup inherits the soft `RLIMIT_NOFILE` of whatever started it: on dArkOS (BattleXP G350, the R36S family) EmulationStation's is 1024 (hard 524288; an SSH login has the same), so no step may hold 1024 files open at once. pmu's unpack held every file of a compressed build open until all were written: Blasphemous's data.unity3d (3,944 files) stopped there, "No file descriptors available (os error 24)" (2026-11-18, the G350; Knulli and the rehearsal container have high limits, so it never showed). Fixed (adf709c): a file is open only while its bytes come by. `tools/port/rehearse.sh` gives the container 1024 (`REHEARSE_NOFILE`): rh9's whole setup passes under it. Sampled on the G350 every second: pmu held at most 16 files open while unpacking. |
| a handheld's memory, no swap | the BattleXP G350 (dArkOS) has 895 MB and no swap: its setup has about 800 MB with EmulationStation stopped and about 700 MB with it running. Blasphemous's setup (2026-11-18) was killed there in the textures step: the exact_shaders walk kept every candidate sprite sheet's pixels together (its peak 629 MB), and the converted textures' inline image data of resources.assets (534 MB of ASTC) waited in memory until the file was written (pmu at 825 MB anonymous when the kernel killed it). The rehearsal container (1 GB and 1 GB of swap) only got slower. Now the walk reads each candidate's pixels twice, one texture at a time (peak 410 MB), and a file's saved object bytes past `spill_mb` (64 MB) wait in a scratch file (`SerializedFile::spill_saved`): the textures step passes with 700 MB and no swap, its peak 588 MB, every file byte-identical to the old pmu's (all 3,945, `diff -r`). `tools/port/rehearse.sh`'s `REHEARSE_MEM=800m` (no swap) rehearses a G350 |
| a handheld's memory with its frontend running (2026-11-19) | EmulationStation takes 60 - 110 MB of the G350's MemAvailable, and players start the setup from it: about 600 MB is left. Measured in the arm64 container at 600 MB without swap (`tools/port/rehearse.sh` with `REHEARSE_MEMLOG=1`: every process's memory twice a second, and the peaks of each step; `tools/port/memlog.py`), and with pmu alone on the same files. What held the memory, and the exact cuts: (1) the textures step read an inline texture's object and then copied its pixels out of it, so resources.assets's 4000x6720 sheet (107 MB of RGBA32) was held twice while it was converted; now the pixels are taken out of the object (`std::mem::take`). (2) Reading an object made a second copy of its biggest byte array (the object's bytes, then the value's), for a moment 2 x 107 MB; now `SerializedFile::read_typetree_owned` moves the first byte array of at least 1 MB out of the bytes it read (`value::read_object_owned`; the same value: unityfs test `owned_read_moves_the_big_byte_array`). The textures step, the exact_shaders walk's pixel checks and the exactindex step read this way. (3) The textures read 8 objects ahead, and an inline texture's object holds its pixels; now they read at most 16 MB of objects ahead, and always the next one. (4) The exact_shaders walk kept, for each GameObject, its scripts' names as strings; now it keeps one flag, whether exact_index_skip names one of them. (5) `pmu fmod` held a bank's whole pak of Ogg samples beside the bank; now each sample goes to `<Bank>.uafm.pak` as it is made. On Blasphemous at 600 MB: the textures step on resources.assets with the walk peaks at 378 MB, was 481 MB (the walk alone: 294 MB, was 410 MB); `pmu fmod` peaks at 163 MB, was 313 MB. Every output is the same: resources.assets, the journal and the files left unchanged against main's pmu; the 16 FMOD files against main's (sha256). The whole setup (the release package, rh9) then passes at 600 MB with no restart: the container's anonymous memory at most 381 MB; pmu 375 MB in the textures step, 159 MB in the FMOD step, 4 MB unpacking; asmpatch 374 MB while the game is packed, now the biggest beside the textures step. asmpatch's heap is live data (Mono.Cecil holding every game assembly), not garbage: `DOTNET_GCHeapHardLimit` of 160 MB aborts it, `DOTNET_GCgen0size` 4 MB changes nothing (376 MB), `DOTNET_GCConserveMemory=7` without the concurrent GC is worse (493 MB); a cut there means loading fewer assemblies at once. .NET's GC fits itself to the container, though: asmpatch alone peaks at 369 MB in 450 MB and 330 MB in 400 MB, the same DLLs. The textures step on resources.assets (the walk included) passes at 450 MB (peak 369 MB) and at 400 MB (375 MB), the same bytes. The whole convert of the rehearsal at 600 MB against main's pmu (in a Docker volume, the same convert.json): all 4,066 files of the data folder and the journal the same (sha256). Main's pmu peaked at 590 MB in the same pipeline. The whole setup also passes at 450 MB (`REHEARSE_MEM=450m`, no restart, the convert's 4,066 files again the same): the anonymous peak of each step: textures 414 MB (pmu), packing 350 MB (asmpatch 342 MB), video 182 MB, the FMOD step 161 MB, exactindex 145 MB, every other step under 50 MB. Below that, the textures step's biggest file is the limit: resources.assets's 4000x6720 sheet is held whole (107 MB of RGBA32) while its strips are encoded, beside the saved objects kept in memory (`spill_mb`, 64 MB) and the workers' turns (a quarter of MemAvailable). |
| the textures step's commits and memory (2026-11-19, [setup-speed.md](setup-speed.md#the-textures-steps-cpu-and-its-commits-2026-11-19)) | A bundle's new stream (at most 32 MB) and, while the bundle is packed, its new serialized file (when the nodes as they are now are at most `spill_mb`) stay in memory instead of scratch files: on Cuphead's sample pmu's peak 121-123 -> 151-153 MB on the RG34XX-SP, its writes 283 -> 89 MB; plain files (Blasphemous, Hollow Knight) as before (Blasphemous's `resources.assets` at 600 MB without swap: peak 363 -> 362 MB, the same files). Deferred commits (`write_deferred`) keep at most 16 files / 64 MB beside the files they replace on the card: the textures step's free-space check counts them. Killed (-9) eight times in a row and run again: every file and the journal as an uninterrupted run's |
| a damaged journal (empty after a restart) | status 5 and the message, as before |
| a read-only data folder | status 1, "<folder>/.pmunity.json.tmp: Permission denied (os error 13)" (main named no file) |
| a missing data folder | status 1, "<folder>: no globalgamemanagers, mainData or data.unity3d (not a Unity data folder?)" |
| a missing or cut stream file | status 1 with the file ("<...>/sharedassets10.assets.resS: No such file or directory") or the texture ("resources.assets: texture ui_0003_ps4_controller_image_osx (path id 305): not enough image data"); main named neither |
| a cut serialized file | status 1, "<file>: not a serialized file" |
| an installer cut short | Hollow Knight's Linux installer is unpacked by PortMaster's 7-Zip (the patchscript: "Could not unpack ..."); `macpkg` on Cuphead's add-on cut at 150 MB: status 3, "dlc_cut.pkg is incomplete: 150000000 of 1650520319 bytes (a download or copy that stopped early); download or copy it again", as documented; `zip-extract` on a zip cut in half or garbage: status 1, "zipfile.BadZipFile: File is not a zip file" |

patchlog.txt gets these lines as pmu prints them (the patchscript tees both streams).

### What is left

- **android-data writes every inlined file twice** (into the tree, then into the archive): 2.5 GB
  written and read again on the card, ~4 of its 13 minutes. Streaming them into the archives
  (their sizes from a dry run, the tree left out) changes what the command leaves (the tree), so it
  would be an option the setup asks for, and its resume would keep the sources until the archive
  is written.
- **Unpacking** (8 min) is the card's write speed for 4.9 GB (7-Zip, not pmu); reading the game's
  files from the installer's zip in place would save it.
- **The textures step** is the encoder's CPU now (astc-encoder at medium on the blocks guided
  encoding leaves to it, and the guided pass), at ~2.8 of the 4 cores; the rest goes at each file's
  start (its tables, its first textures' reads: the next file is not read ahead) and to the card
  when a file is committed. A faster build of the encoder (`-mtune=cortex-a53`, clang) needs every
  block checked against GCC 10's.
- **Memory**: the workers' encoders keep their contexts (~3.5 MB a tier and core) for the step;
  the peak rose from 169 to 222 MB on Hollow Knight (MemAvailable at least 529 MB on the 1 GB handheld).
- A kill during one big file loses that file's work (~2-3 min for `resources.assets` on the
  handheld): the journal moves a file at a time.
- **Every step opens every data file's header again** (follow-up, parked 2026-11-18). A rehearsal of Blasphemous
  (3,947 data files) with `PMU_PROF` (rehearse.sh passes it) counts the opens a step: shaders 3,946, quality 3,947,
  audio 1,973, video 3,955, lazy 4,775, textures 12,476 (the exact-shaders analysis included). Most of these only
  look at the object table to find the classes the step reads. One census a convert makes (each file's classes,
  externals and the names of its named objects, invalidated for a file when a step writes it) and passes to the
  steps would leave each step opening only the files it changes or reads objects from; the same output, which
  the byte-identical bar checks. In Docker on the Mac each open costs 5 - 20 ms through the drive's file sharing
  (Blasphemous's lazy first pass: 8 - 13 s of Unity-file checks, 18 - 22 s of opens, 28 - 30 s of 2,768 name
  reads); on a handheld's card it is about a millisecond, so this matters less there than a rehearsal's times
  suggest: measure on the handheld before building it. Whole setup: rh5 1,314 s, rh8 1,367 s (rehearsal, quiet Mac).

## Rules

- Byte-identical outputs (above). Exit statuses and the files a command leaves are part of it.
- No game files, no Unity files, and nothing derived from them in the repository.
- No local paths, user names or host names in the repository: test data comes from `$PMU_TEST_DATA`.
- Vendored code keeps its licence (`vendor/<name>/LICENSE*`), listed in THIRD_PARTY.md.
- Memory: the handhelds have 1 GB. Stream big files; never hold a whole bundle or OBB in memory
  when the Python does not.
- Dependencies: few and plain (crates with no build-time network or system libraries).
