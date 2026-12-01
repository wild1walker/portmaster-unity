# Porting a new game: the fixed sequence (start here)

This page is the whole procedure for taking a new Unity game to a PortMaster release with today's
tools. Read it, run the steps in order, and open a long doc only when a step fails and the index at
the end (or `pmu diagnose`) points there. The plan behind it: [fast-porting.md](fast-porting.md).

**Done means a perfect port: 60 fps with no stutters on the BattleXP G350** (RK3326, 1 GB, no swap,
dArkOS: the R36S class, the minimum target), with every rule below met. Stutters are measured, not
judged by eye: in every timed run `UA_FPS=5` logs each window's frames over 50 ms (`hitch`) and its
`p50 <ms> p90 <ms>`; done is 60 fps and 0 frames over 50 ms in play (how 60 fps is read: p90 under 18 ms, an allowance for
vsync's jitter: a steady 60 measures 16.8 - 16.9 ms there, a missed vsync 33 ms), across the
game's heaviest scenes and a long session (30 min or more). A port that runs but misses 60 or stutters
there is not done: the steps end with that check (step 7), and only a port that passes it is published (step 8; step 9
runs alongside every fix).

## Rules (every port, every handheld)

From [porting.md](porting.md#rules-for-every-port), condensed. A port that breaks one is not done.

1. **64-bit only.** aarch64 binaries only; no armhf file in the release (`port package` stops on one).
2. **Every speedup on by default on every device.** `[runtime]` and `[runtime_low]` hold the gains;
   `[runtime_lowmem]` only what trades something away to fit in memory. Never gate a gain on RAM,
   screen or device name.
3. **The game's lowest graphics options** at first start, the game's own rules kept
   ([porting.md](porting.md#the-games-own-options-lowest-and-the-games-rules-kept)); the setup never
   offers a heavier picture ([quality.md](quality.md#in-a-port)).
4. **Game play never changes.** No change to timing, logic, difficulty, controls or saves.
5. **Picture changes only if invisible**, proven with frames and a metric (SSIM >= 0.99, nothing a
   person would see; [quality.md](quality.md#picture-changes-no-one-sees-2026-11-27)). When in doubt, off.
6. **Nothing of the game, Unity or middleware is shipped.** The setup reads it from the player's own
   files on the handheld (the port's repository holds no game or Unity files).
7. **Donors, never Wi-Fi.** Unity's player comes from the donor APKs the porter builds and the release
   ships ([porting.md](porting.md#5-donors-build-unitys-player-for-the-port)); the handheld downloads nothing.
8. **No DRM bypass.** Never strip or bypass DRM or ownership checks; stubs answer honestly ("no Steam").
   A game that refuses to run without its store client is a stop: report it, use a DRM-free build.
9. **Buttons by position.** Change the prompts' letters only, never the control scheme or the
   firmware's map ([input.md](input.md#buttons-by-position)).
10. **Every fix adds a row to [compat/symptoms.toml](compat/symptoms.toml)** in the same push, and
    every new fix goes upstream as a pull request, with the user's yes first (step 9).

## Setup (once per computer)

```sh
cd <portmaster-unity checkout>
alias pmu="$PWD/setup-rs/tools/pmu.sh"   # pmu (static aarch64) in Docker, the named folders mounted
runtime/build.sh                         # ua_host (runtime/host/out/arm64/ua_host)
```

Also needed: Docker; the .NET 8 SDK on the computer (`dotnet` on PATH, or `DOTNET=`) for asmpatch's
survey; PortMaster's `7zzs.aarch64` (from PortMaster-GUI's release zip) for the rehearsal.
Done: `pmu port routes` exits 0 and lists `mono-arm64` and `il2cpp-arm64` with `templates`.

The game as a folder: a desktop build (folder with the executable and `<Game>_Data`), a macOS
`<Game>.app`, or the game's Android build (`.apk` + `.obb`, `.xapk`, `.apks`, `.aab`). GOG Linux
installer: `7zz x -tzip <installer>.sh -o<dir>`, the game is `<dir>/data/noarch/game` (never run the
installer). GOG macOS `.pkg`: `pmu macpkg <dir> <installer>.pkg`. Keep the installer itself for the
rehearsal and the handheld: the setup takes it as it is.

## The steps

Steps 1-6 in one command, cached and resumable (run it again after a fix: it skips the steps whose
inputs did not change and goes on from the one that failed):

```sh
PM_7ZZ=<7zzs.aarch64> PMU_ENV=PM_7ZZ pmu port auto <game> --name <name> --out <port repo> \
  --donors donors [--device g350 --who <you>] [--answers "ID=value ..."] [--emu-secs 300] [--secs 60] [--pic F,F,...]
```

Known fixes are made on the way: when the rehearsal's or the device's logs match a
[symptoms.toml](compat/symptoms.toml) row marked `auto` (a port.toml key that keeps the game play the same,
changes no picture visibly and asks for no heavier picture, such as `stack_trace_types`), port auto sets it in
`port.toml` with a comment naming the row, prints `applied <row>: ...`, logs it in `.auto/applied.log` and runs the
steps the key reaches again (new, package, the rehearsal unless only `[runtime]` changed, the device). A row still
seen with its key in place is reported, not made again. Rows without `auto` stay yours to decide (`pmu diagnose`).
Done: exit 0 and `port auto: <name> done: <zip>`. On a failure it prints one line
`port auto: <step> failed: <why>`, the symptoms.toml rows the step's logs match, the step's last lines
and its log (`<port repo>/.auto/<step>.log`); fix that, run it again (`--from <step>` redoes a step and
those after it). The steps one by one, when a step needs a closer look:

Each step: the command, then what "done" means. On anything else run
`pmu diagnose <log file | port dir>` (step 0 below) before reading any doc.

### 0. Diagnose (whenever a step fails)

```sh
pmu diagnose <log file | port folder | rehearsal work dir>
```

Matches the known failures of [compat/symptoms.toml](compat/symptoms.toml) against the log lines
(a folder: every `*.log`, `*.txt` and `*.out` file in it, and its file names) and prints each matching
row in 1-3 lines: the cause, the fix (a command, switch or config key) and the doc anchor. Exit 0
always; "no known symptom" means the failure is new: fix it, then add its row.

### 1. Check the game

```sh
pmu port check <game>            # [--json] [--asmpatch CMD|none] [--no-scan]
```

Done: exit 0 (a route fits; 1 = no route: the report says why). Note from the report: the Unity
version, the backend, the recommended route (normally `mono-arm64` for Mono games, `il2cpp-arm64`
or `apk` otherwise), the donors to build, the input stacks and the suggested config values
(`UA_DPAD_STICK`, `UA_POINTER`, `android_data.streaming_assets`, the textures step).
Read more only if: no route ([porting.md](porting.md#2-routes)), a Unity version outside 5.6 - 6000.6
([compat/README.md](compat/README.md#matrix)).

### 2. Make the port folder

```sh
pmu port new <name> --data <game> --out <port repo>     # [--route R] [--title T] [--player PKG] [--force]
$EDITOR <port repo>/port.toml                            # title, porter, controls, keys, questions
pmu port new <name> --data <game> --out <port repo>     # again: regenerate from port.toml
```

Done: exit 0, and the output names the donors (`player.donors` in port.toml). `--force` only when
the folder is not an empty clone. Edit the sources (`port.toml`, the hooks `[files] hooks` names),
never the generated files: the next `port new` overwrites them.
Read more only if: a key is unclear ([porting.md](porting.md#porttoml)), 1 GB handhelds
([porting.md](porting.md#small-handhelds-1-gb)), the pad or menus ([input.md](input.md#handhelds-without-sticks),
[input.md](input.md#pointer-mode)).

### 3. Build the donors (a Mac)

```sh
tools/donor/get-editor.sh <version> editors/<version>                       # the editor + Android Build Support, no Hub
SDK=<android sdk> JDK=<jdk home> [NDK=<ndk>] tools/donor/build.sh editors/<version>/Unity.app MonoArmv7 donors
SDK=... JDK=... NDK=... tools/donor/build.sh editors/<version>/Unity.app Il2cppArm64 donors   # mono-arm64 route
```

Done: `donors/donor-<version>-mono-armv7.apk` (and `-il2cpp-arm64.apk`) exist, exit 0. Needs
`/Library/Application Support/Unity/Unity_lic.ulf` (Unity Personal; the tools never sign in).
`build.sh` stops while another adb server runs (Unity kills it, and every handheld on adb drops):
build when nobody uses adb. A new editor's first launch can sit minutes with no CPU (macOS checking
the bundle): wait, never relaunch.
Read more only if: the editor fails (its `build.log`; the SDK/JDK/NDK per version in
[porting.md](porting.md#5-donors-build-unitys-player-for-the-port)).

### 4. Package

```sh
pmu port package <port repo> --donors donors [--submission]     # or: DONORS=donors <port repo>/package.sh
```

Done: exit 0, the lines `aarch64 only: no armhf file in the release` and
`built <port repo>/out/<name>.zip (<n> MB): unzip it into the handheld's ports folder`. A `warning: ... is older than ...` line means a build
in the checkout is stale: rebuild with the command it names and package again. The list of what a
submission lacks does not stop the build; clear it before step 8.
Read more only if: [porting.md](porting.md#6-package).

### 5. Rehearse (the setup and the game, on the Mac)

```sh
PM_7ZZ=<7zzs.aarch64> REHEARSE_AARCH64_ONLY=1 REHEARSE_NET=none \
  tools/port/rehearse.sh <port repo>/out/<name>.zip <game folder or installer> work/<name> 300
```

`ANSWERS="ID=value ..."` answers the port's questions (answer for a 1 GB handheld: the container's
`/proc/meminfo` shows the Mac's memory). `REHEARSE_MEMLOG=1` records the setup's peak memory.
Done: exit 0, the line `setup: <n> s; launcher log: ...`, no `PATCH_FAIL_MSG` in
`work/<name>/roms/ports/<name>/patchlog.txt`, then the emulated run: `work/<name>/shots.png` shows the
game past its splash and the `sound:` line is not "none" (for a game with sound). The launcher's
`libSDL2-2.0.so.0` missing (exit 127) after the setup is expected in the container.
The game's log: `work/<name>/emuroot/run.log`. A run prints nothing until it ends; stop one with
`REHEARSE_NAME`/`EMU_NAME` and `docker kill`. `EMU_ONLY=1` reruns the game without the setup.
`REHEARSE_OVER=<earlier work dir>` rehearses an update over an older release's install.
Read more only if: [porting.md](porting.md#7-rehearsal); input scripts for the rig
([runtime.md](runtime.md#host-switches-environment), `UA_INPUT_SCRIPT`).

### 6. On a device

```sh
pmu test work/<name>/roms/ports/<name> --device g350 --who <you> [--variant B:UA_X=1] [--secs 120]
#   --device muos | knulli; --shots 30,60 (screenshots) or --shots-glob '<the game's fixed-frame shots>'
```

`pmu test` takes the device's lock (the shared devlock.py; Terraria's agents first), copies the folder
(the rehearsal's installed port: `lib/`, the APK, `ua_host`) at a modest rate into the device's
`uatest/<you>/`, runs every variant from a cool handheld in the order A B B A (the G350 through
EmulationStation's own launch, muOS in its game mode, Knulli with EmulationStation stopped; silent),
puts back what it changed and deletes the copy; it makes no contact with the handheld while a run is timed (an ssh
login on dArkOS is 0.57 CPU-seconds: a script of your own must not poll either) and keeps one ssh connection a hold.
Each run records the picture (against the first A
run's: a run whose picture differs is dropped), the `[fps]` windows, each thread's CPU, memory,
temperatures and the log's known failures. The picture of a game with no replay of its own (no `--shots`,
`--shots-glob`): ua_host's `UA_PIC` fixes the game's clock until frames 300, 600 and 900 are shown and saved
(`--pic F,...`), then lets it go and the timed part starts; spots where the A runs themselves differ (a video,
particles) are masked, a shot they mostly differ in is "unstable" and not compared. Every frame over 50 ms
gets its cause from ua_host's `[hitch]` line (GC, scene load, shader compile, file I/O, log writes, main or
render thread work, a wait): the summary's `stutters:` line per variant, `--full` each one. Done: exit 0 and the summary table: one row per variant
(fps, p50, p90, frames over 50 ms, memory, temperature, top threads, picture, log), then the verdict
against the panel's own refresh (read from the run: fps within 1 %, p90 under 1.08 frame periods, at
least period + 1.5 ms, 0 frames over 50 ms; on the G350 that is the 60 fps bar); `--full` adds every run. The files stay in `--out` (`summary.txt`,
`res/out/<run>.log`). Proven on all three handhelds with a test game (2026-11-29). Then the release itself through the firmware: unzip it into `ports/`, launch
from the menu, check the setup's progress screen, the questions, a setup with the network off, the
pad, sound, saves and the exit hotkey ([porting.md](porting.md#8-on-a-device)).
Read more only if: speed ([performance.md](performance.md), [profiling.md](profiling.md#the-device-bench)),
memory on 1 GB ([performance.md](performance.md#2-memory-first-on-1-gb)), hitches
([performance.md](performance.md#3-hitches)).

### 7. Done: 60 fps, no stutters on the G350

`pmu test <port> --device g350` (launched through its own menu with its own profile, never retuned:
no governor, clock or zram changes), with the port's defaults unchanged (the same profile as every
device), driven into each scene with a recorded way in (`pmu test --record` once while a person plays to the level, or
`--monkey <seed> --record` until a seed reaches one: random presses cannot type a profile name and can pick a menu's
Quit; then `--replay <the run's input.rec>` on every run), the seeded monkey itself for
soaks (`--monkey <seed> --secs 1800`), `--env UA_INPUT_SCRIPT=...` or the game's own test hooks:

- the game's heaviest scenes (the busiest rooms, the boss fights, the biggest effects; how to find
  and reach them: [profiling.md](profiling.md#the-device-bench),
  [performance.md](performance.md#1-measure-on-the-handheld-in-the-games-heaviest-places)), each run
  A B B A against the last passing build;
- one long session (30 min or more, room changes, deaths and loads), for memory growth and
  late hitches.

Done: every window 60 fps (p90 under 18 ms, the jitter allowance) and 0 frames over 50 ms in play. **Loads are counted
apart:** a frame over 50 ms whose `[hitch]` line shows a `SceneManager.LoadScene(Async)` within the 2 s before it (the
scene's first frames) or Unity's unload of the last scene's assets in its log is a load stall; pmu test reports them as
`loads: <n> frames > 50 ms, <ms> in all, the longest <ms>` beside the bar, which counts only the rest (`>50ms` and
`loads` columns; `stutters in play:` and `load stalls (not play):` lines). A frame whose picture is unchanged or black is
not yet told apart (that needs a readback in the frame), so a stall behind a still loading screen with no scene load in
its last 2 s counts as play until it is; the picture the same as the baseline (frame hash / picdiff), no OOM, nothing new in
the log. Not done: find the cost and cut it exactly (game play never changes): hitches
([performance.md](performance.md#3-hitches), `UA_HITCH_TRACE=50` + `pmu-dev hitchsum`), CPU or GPU
bound ([performance.md](performance.md#5-frame-rate-gpu-bound-or-cpu-bound-per-scene),
[profiling.md](profiling.md#ua_prof-the-sampling-profiler)), memory
([porting.md](porting.md#small-handhelds-1-gb)), the G350's own limits
([porting.md](porting.md#rk3326-handhelds-darkos-arkos-the-r36s-family-the-battlexp-g350)), and
what earlier ports did there ([profiling.md](profiling.md#enter-the-gungeon-on-the-battlexp-g350-rk3326-2026-11-08),
[profiling.md](profiling.md#blasphemouss-first-level-on-the-battlexp-g350-2026-11-18)). Then step 4 again.

### 8. Publish

Commit the port repository (no game or Unity files: `port new`'s `.gitignore`), update the game's row
in [compat/games.md](compat/games.md), add a [compat/symptoms.toml](compat/symptoms.toml) row for every
fix, and only after step 7 passes, for PortMaster: `pmu port package <port repo> --donors donors --submission`
([porting.md](porting.md#12-submitting-to-portmaster)).

### 9. Send every new fix upstream (required, as you go)

For every fix or new failure you found that `pmu diagnose` and these docs do not have yet, prepare a
pull request to portmaster-unity in the same session, not afterwards:

1. `pmu diagnose <the log>` first: a row that already matches means the fix is known: send nothing.
2. In a portmaster-unity branch: the `symptoms.toml` row (with its sample line), the fix itself (pmu,
   runtime, templates), and one doc line at the anchor the row names.
3. Run the tests the change touches (setup-rs: `setup-rs/tools/rs.sh <worktree> cargo test -p pmu`).
4. Check the diff: no game or Unity files (assets, bundles, DLLs, APKs, donors), no personal data
   (home paths, user names, e-mail addresses, device addresses), no logs with paths or names. Sample
   lines are cut down to the part the signature needs, with paths made up (`/x/...`).
5. **Show your user the PR (title, body, the diff's file list) and ask once before posting**: it goes
   out under their GitHub account. Only on their yes: `gh pr create` from a fork branch (a branch of
   the repository itself when the user owns it). On a no, keep the branch and say where it is.

`pmu contribute` does steps 2-5 for you: run it in the portmaster-unity checkout that holds the
change. It refuses a diff with game/Unity files or personal data (exit 1, each file and line named)
and a row the table already has, runs the tests, makes the branch `contrib/<row id>` (your checkout
and its branch untouched) and prints the PR; after the user's yes, `pmu contribute --yes-from-user`
pushes the branch and runs `gh pr create`. It works from a git worktree too (the tested tree and its
results are kept in the repository's git config, `pmu.contributeTested`; the body goes to `gh` as
text). Its tests build pmu in Docker in a target folder per checkout: in a new worktree the first run
compiles everything, which took over 25 minutes on a Mac whose Docker disk is a spinning drive, with
no output meanwhile. Give that run time (or run `setup-rs/tools/rs.sh <worktree> cargo test -p pmu`
first); a run stopped by a timeout leaves its test container running, and the next run is warm.
Proven end to end on 2026-11-30: test PR #33 on portmaster-unity (one row, one commit, the user's
noreply identity), closed unmerged.

## Read this only if you see that

| you see | read |
|---|---|
| `pmu diagnose` matched a row | its `doc` anchor only |
| a game script needs a change (a hang, a wait, a missing API) | [porting.md](porting.md#10-what-may-need-a-games-own-code), [runtime.md](runtime.md#waits-the-games-own-code-can-leave-hanging) |
| a desktop API answers wrong on the player (command line, temp path, resolutions) | [runtime.md](runtime.md#what-a-desktop-game-sees) |
| black screen, display path, window size | [runtime.md](runtime.md#display) |
| a host switch (`UA_*`) and what it does | [runtime.md](runtime.md#host-switches-environment) |
| magenta / black objects, shaders not linking | [shaders.md](shaders.md#what-the-converter-does), [shaders.md](shaders.md#checking-a-conversion) |
| Windows-only game (D3D11), Vulkan-only, macOS Metal shaders | [shaders.md](shaders.md#windows-builds-direct3d-11-programs), [shaders.md](shaders.md#vulkan-only-builds-vulkan-programs-spir-v), [shaders.md](shaders.md#macos-builds-metal-programs-msl) |
| data the player refuses (version, platform, GI, assemblies) | [android-data.md](android-data.md#2-platform-differences), [android-data.md](android-data.md#4-unity-versions-56---60006), [android-data.md](android-data.md#3-managed-assemblies) |
| the game reads StreamingAssets or its data folder with System.IO | [android-data.md](android-data.md#6-streamingassets-files-the-game-reads-saves) |
| saves (where, moving them) | [android-data.md](android-data.md#saves) |
| no pad, wrong buttons, menus need a mouse, text fields | [input.md](input.md#what-the-game-reads), [input.md](input.md#pointer-mode), [input.md](input.md#the-on-screen-keyboard) |
| a control sticks, is missed or comes late | [input.md](input.md#a-control-that-sticks-is-missed-or-comes-late) |
| Mono game on the 64-bit player (the `mono-arm64` route) | [mono-arm64.md](mono-arm64.md#as-a-port---route-mono-arm64) |
| .NET 3.5 game on that route | [mono-arm64.md](mono-arm64.md#a-net-35-game-on-the-4x-class-libraries-cuphead) |
| IL2CPP compile (route `il2cpp-arm64`, `pmu il2cpp`) | [il2cpp.md](il2cpp.md#in-a-ports-setup), [il2cpp.md](il2cpp.md#when-memory-runs-out) |
| FMOD, Wwise, Steam, GOG Galaxy, HTTPS | [plugins.md](plugins.md#fmod), [plugins.md](plugins.md#wwise), [plugins.md](plugins.md#other-sdks), [plugins.md](plugins.md#https) |
| the setup is slow on the handheld | [setup-speed.md](setup-speed.md#where-a-setups-hour-goes-today-2026-11-26) |
| the setup is killed, stopped, out of room, or resumed | [rust-setup.md](rust-setup.md#bad-conditions), [setup-speed.md](setup-speed.md#a-setup-stopped-often-now-goes-on-2026-11-21) |
| frame rate, hot functions, a profile | [profiling.md](profiling.md#ua_prof-the-sampling-profiler), [profiling.md](profiling.md#pmu-dev-profsum) |
| GPU-bound scenes | [profiling.md](profiling.md#gpu-pass-by-pass), [shaders.md](shaders.md#what-costs-what-on-a-mali-g31-rg34xx-sp) |
| memory on a 1 GB handheld | [profiling.md](profiling.md#where-a-games-memory-goes-on-a-1-gb-handheld-hollow-knight-2026-11-12), [porting.md](porting.md#small-handhelds-1-gb) |
| under 60 fps or stutters on the G350 (the done check) | [porting.md](porting.md#rk3326-handhelds-darkos-arkos-the-r36s-family-the-battlexp-g350), [porting.md](porting.md#small-handhelds-1-gb), [profiling.md](profiling.md#the-device-bench), [profiling.md](profiling.md#enter-the-gungeon-on-the-battlexp-g350-rk3326-2026-11-08), [profiling.md](profiling.md#blasphemouss-later-areas-and-bosses-through-its-console-2026-11-20) |
| hitches (frames over 50 ms) | [performance.md](performance.md#3-hitches), [profiling.md](profiling.md#where-a-games-memory-goes-on-a-1-gb-handheld-hollow-knight-2026-11-12) |
| proving a picture change is invisible | [quality.md](quality.md#picture-changes-no-one-sees-2026-11-27), [lockstep.md](lockstep.md#use) |
| a game's own code patch (asmpatch) or community mod | [porting.md](porting.md#a-ports-own-assembly-patch), [porting.md](porting.md#community-performance-mods-and-fixes) |
| a game's own conversion step | [plugins.md](plugins.md#converter-plugins-a-ports-own-conversion-steps) |
| what a Unity version's player needs | [compat/README.md](compat/README.md#matrix), the `compat/unity-<version>.md` page |
| has a similar game been ported | [compat/games.md](compat/games.md#full-ports) |
| building or testing pmu itself | [rust-setup.md](rust-setup.md#building-and-testing) |
| the game's own Android build (`apk` route) | [apk.md](apk.md) |
