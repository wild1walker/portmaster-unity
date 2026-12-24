# Profiling on the handheld

Where a game's frame goes, measured on the device itself. The tools, from the cheapest look to a
whole measured session:

| question | tool |
|---|---|
| how fast, how steady | `UA_FPS=<s>` (on by default every 5 s): fps, average / p99 / worst frame, frames over 25 (`UA_FPS_LATE_MS` moves that line, e.g. 33) and 50 ms, Mono collections ([runtime.md](runtime.md)) |
| whether a long frame is Mono compiling, and how much compiling a run does | `UA_JIT_LOG=1\|2`: compiles per long frame, named slow compiles, totals (Unity 2017.x's Mono 2.6 through its legacy profiler API) ([runtime.md](runtime.md)); Mono's ahead-of-time images take most of it away: `UA_MONO_AOT` |
| what one slow frame did | `UA_HITCH_TRACE=<ms>` + `pmu-dev hitchsum`: samples inside frames longer than `<ms>` |
| whether a long frame is the driver making shader programs, and whether Unity's program binary cache is used | `UA_GL_PROGLOG=1` + `pmu-dev hitchsum --glprog`: [below](#shader-programs-compiles-links-and-unitys-binary-cache) |
| where the steady frame goes | `UA_PROF=<hz>` + `pmu-dev profsum`: a sampling profile of UnityMain and the render thread (below) |
| the same, measured and compared across settings | `tools/device/profbench.sh` + `pmu-dev benchsum`: one run per setting with frame rate, clocks, CPU, memory and the profile (below) |
| what a thread waits in right now | `pmu-dev stacks <pid> [thread]` on the device, or `kill -s RTMIN+7 <pid>` (every thread's stack into the log) |
| CPU per thread, clocks, temperatures while playing | `pmu-dev profcpu <pid>` on the device |
| what the GPU does, pass by pass, and what each pass costs | `UA_GL_TRACE=<s>` (+ `UA_GL_TRACE_DRAWS`, `UA_SHADER_DUMP`): below, [GPU, pass by pass](#gpu-pass-by-pass) |
| how many of the sprites' fragments sample only transparent texels | `pmu-dev deadfrags` + `UA_SHADER_OVERRIDE`: [below](#sprites-transparent-texels-kings-pass-2026-10-23) |
| which of the GPU's units a frame or a shader keeps busy (arithmetic, texturing, varyings, tile writes, memory) | `runtime/host/gpucnt` (the Mali's hardware counters; `GPUCNT=1` in a bench run): [below](#gpu-counters-gpucnt) |
| why a thread's code is slow on the CPU (IPC, cache and TLB refills, L2 misses, the A53's load-miss and i-cache stall cycles) | `runtime/host/out/arm64/hwcount` (the CPU's PMU counters on the game's threads; `HWCOUNT=1` in a bench run, `HWCOUNT_ARGS` its options; `hwcount -L` the cache latencies): [arm64-routes.md](arm64-routes.md) |
| what a pass's loads and stores cost the GPU itself | `runtime/host/passbench` on the device: [below](#what-a-pass-costs-on-the-mali-g31-passbench) |
| which passes, loads and stores a frame could do without | `tools/analysis/framegraph.py` on a `UA_GL_TRACE_DRAWS` log; the GL calls a frame makes, by entry point: `UA_GL_REC=census` ([holding the whole frame](#holding-the-whole-frame-ua_gl_rec)) |
| whether the GPU ever waits for work inside the frames | `UA_GPU_IDLE=<s>` ([runtime.md](runtime.md); below, [the handheld around the game](#the-handheld-around-the-game-2026-10-23)) |
| where a port's first-launch setup spends its time, memory and the card's I/O | `tools/device/setupstat.py` beside the setup + `tools/device/setupstat_report.py`, pmu's `PMU_PROF=1` (wall time per stage of each convert step), `tools/device/cardbench.py` (what the card's reads, writes and syncs cost): [rust-setup.md](rust-setup.md#on-the-handheld-time-memory-bad-conditions-2026-11-02) |

Before profiling a game's own code, read what its players have already found:
[porting.md](porting.md#community-performance-mods-and-fixes).

## UA_PROF: the sampling profiler

`runtime/host/prof.c`, off unless `UA_PROF` is set:

| variable | effect |
|---|---|
| `UA_PROF=<hz>` | samples per second and thread while a recording runs (250 - 1000 is useful; 500 gives 10,000 samples in 20 s) |
| `UA_PROF_THREADS=a,b*` | threads by name, a trailing `*` matches a prefix, `@swap` the thread that presents the frames (default `UnityMain,UnityGfxDeviceW,Worker*,ua_glthread`: Unity's render thread is `UnityGfxDeviceWorker`, cut to 15 characters; Unity 2017.x's job workers `Worker Thread`, ua_host's GL thread (`UA_GL_REC=auto`) `ua_glthread`; its job threads are `Job.Worker <n>`: `Job.Worker*`; FMOD's mixer `FMOD*`). `UnityMain` is the thread that runs Unity's frames: the threads it starts carry its name until they set their own, and are left out |
| `UA_PROF_SECS=<s>` | length of a recording (20) |
| `UA_PROF_START=<s>` | one recording `<s>` s after the first frame (default: none until `prof.req`) |
| `touch <root>/prof.req` | start a recording now (looked for every second; a number in it is the length) |
| `UA_PROF_DEPTH=<n>`, `UA_PROF_SCAN=<bytes>` | return addresses kept per sample (32, at most 128) and how much of the stack is scanned for them (16384) |

Each recording becomes `<root>/prof-<n>.txt` and a log line such as `[prof] prof-1.txt: 20.0 s,
UnityMain 10000 samples (running 96%, waiting for a CPU 1%, blocked 3%), ..., 640 frames (32.0 fps)`.

How it samples. A sampler thread (`ua_prof`) wakes `<hz>` times a second and reads each thread's
state from `/proc/self/task/<tid>/stat`:

- **running**: a signal (SIGRTMIN+5) makes the thread record itself in its signal handler, into a
  buffer allocated for the recording: pc, lr and its callers. The callers are unwound exactly as far
  as the code has unwind tables: on 32-bit ARM the EHABI opcodes of `.ARM.exidx`/`.ARM.extab`
  (libunity, Mono's runtime, libc and the GLES driver have them), on AArch64 the frame-pointer
  chain. Mono's JIT code has no such tables: from the first managed frame on, the stack is
  scanned for words that are return addresses (the instruction before them is a call; ARM, Thumb
  and A64 forms), and on 32-bit ARM the unwind starts again, exactly, at the first return address
  into code with tables that was reached by an indirect call (`BLX <register>`: how Mono's runtime
  and Unity's scripting calls enter JIT code; the callee pushed lr at the top of its frame, so the
  caller's sp is the next word). The engine's frames below the scripts are thus unwound too: only
  the managed frames themselves come from the scan, which stops at the thread's start. The handler
  names nothing, takes no lock, allocates nothing, and reads the stack only inside the thread's
  stack mapping. A thread whose previous signal is still pending is counted as **Q**: runnable but
  not on a CPU, or in a long kernel path;
- **blocked**: the thread is left alone (it is not woken, its wait does not return early):
  `/proc/self/task/<tid>/syscall` gives the call it waits in with its sp and pc, and the sampler
  scans its stack from there. Under QEMU that file shows the emulator's registers, so blocked
  samples in the emulated rig carry only the state.

When the recording ends the sampler names the addresses, outside any signal handler: Android
libraries as `module+offset` by the loader's load bias (ELF addresses: the offline tools name them
from Unity's symbol files), glibc libraries (libc, the GLES driver) by `dladdr`'s nearest exported
symbol, and Mono's JIT code by method (`mono_jit_info_table_find` + `mono_method_full_name`, attached
to Mono's root domain meanwhile; the Android players' Mono exports both). It adds each thread's CPU
time over the recording (`schedstat`: on a CPU and waiting for one; utime, stime), the cores'
`/proc/stat` counters and the frame times (every `eglSwapBuffers` and every UnityMain frame), so the
profile can be read against the frame rate.

Cost. Memory: (9 + depth) words a sample, `hz x secs` samples a thread, allocated when a recording
starts and freed when it is written: 500 Hz, 20 s, depth 32 is 1.6 MB a thread. Time: a running
sample is a signal, an unwind through the tables and a scan of at most 16 KB of stack against a
table of the code mappings (a bitmap first, then a binary search); a blocked one is two `pread`s
on the sampler's own core. `runtime/host/test/prof_test.sh` measures what a sampled thread loses
(`test_prof spin`: on an arm64 PC, natively, nothing measurable at 500 or 1000 Hz, within the
2% run-to-run noise); on the device compare `UA_PROF` runs with runs without it (the bench does)
before reading small differences. Nothing runs, and nothing is allocated, while no recording is on.

Limits. The managed frames are a scan, so a stale return address can appear among them, and a
wrong re-start of the unwind is possible ("on the stack" is an upper bound; `pmu-dev profsum --exact`
counts only unwound callers, the profile marks scanned ones `~`, and the summary says how many
samples were unwound and how deep). ua_host and the fake JNI are built with `-funwind-tables`, so
the unwind goes on below Unity's `nativeRender` to the thread's start. A sample taken in a
function's prologue or epilogue can stop the unwind early (the tables describe the body). A sample
in a function without tables (`EXIDX_CANTUNWIND`: glibc's assembly, `syscall`, `memcpy`) is scanned
from its stack pointer, lr naming the caller (until 2026-10-23 such a sample was taken for the
thread's start and kept no callers: a fifth of Hollow Knight's UnityMain samples, every futex wake
among them; the restarts this brought found a stack check that a popped garbage stack pointer
could wrap, now closed). Blocked samples have
only sp and pc (from `/proc`): their callers are always a scan. Mono's trampolines and code it has
no information for are "anonymous code". Libraries the profile names only by exported symbols (a
stripped libc or GLES driver) are named by the nearest exported function, which is often not the
function itself.

Known issue (RG34XX-SP, Hollow Knight, 2026-10-22): with `UA_SWAP_INTERVAL=0 UA_FRAME_RATE=200`
and `UA_PROF` together, the game ended twice: once a scan read past the render thread's stack after
an unwind through Mali's driver (fixed: an unwound stack pointer off the thread's stack ends the
scan), once with glibc's heap check failing after the recording (fixed: the writer's address list
counted pc, lr and the callers but also copied the scanned-frame bitmap, and overran its buffer;
it showed with vsync on too, in the 64-bit build).

## pmu-dev profsum

```sh
pmu-dev profsum prof-1.txt --syms <Unity player>/Variations/mono/Release/Symbols/armeabi-v7a
```

(`pmu player fetch <version> --symbols` downloads Unity's symbol files; `--lib runtime/host/out/ua_host`
names ua_host's own functions: the build strips ua_host, as ports ship it, and keeps the file as
linked beside it as `ua_host.debug`, which the tools read when it is there. The recording itself
names what `dladdr` knows, the exported symbols, which a stripped file keeps. A tool that finds one of
ua_host's own functions by name in the running program, as an emulator plugin counting the
instructions between two calls of `on_swap` does, has to run `ua_host.debug` in its place: it is the
same program, and the stripped one no longer has that name.) For each sampled thread:

- **schedstat** and **state**: the share of the recording on a CPU, waiting for one (a thread that
  waits a lot for a CPU competes with other threads or processes: the bench's "other processes"),
  blocked and in which call (`futex` from a libunity function: waiting for another thread; `ioctl`
  from the GLES driver: the GPU);
- **on a CPU**: how many of the samples were unwound (and the average number of unwound
  callers), then **by module**: Unity's engine, Mono's runtime (GC, JIT, the wrappers that call
  into the engine), managed code (JIT-compiled methods), libc, the GLES driver, ua_host;
- **self**: the function the pc was in; **on the stack**: every function in the sample, once (the
  callers of hot code add up here: the engine's update loop, a camera's render, Physics2D);
- **managed code itself** and **by innermost managed method**: the time of each JIT-compiled method,
  and that method plus the engine and runtime calls it makes (the innermost managed frame of each
  sample): the game's scripts by cost;
- **blocked: who waits**: the call and the first frame outside libc.

`--exact` uses only the unwound callers for "on the stack", the managed methods and `--callers`;
`--frames` gives UnityMain's time on a CPU per frame (a frame that needs more than 16.7 ms misses
the vsync), `--slow 20` limits the tables to samples in frames longer than 20 ms, `--callers
<text>` lists the callers of the functions matching it, `--offsets` keeps offsets in method names.
`--areas` adds UnityMain's frame by area of Unity's player loop, in ms a frame: rendering by camera
stage (offscreen cameras, the cameras' sorting, batching and draw calls, culling, image effects),
scripts by callback (Update, FixedUpdate, LateUpdate, coroutines, OnGUI), physics, animation,
particles, audio, UI; the waits (for the previous frame's present, i.e. the render thread or the
GPU, and for the job threads); and, across those areas, the futex and clock system calls, managed
code, Mono's runtime, memory management, the job system and Physics2D queries. A sample's area is
the first rule one of its unwound frames matches (`AREAS` in pmu-dev profsum; the scanned frames when
none does).

## The device bench

```sh
DEVICE=root@<handheld> SSH_OPTS="-o ControlPath=..." tools/device/profbench.sh <game folder on the handheld> <name> [VAR=value ...]
DEVICE=root@<handheld> tools/device/profbench.sh <game folder on the handheld> --list <file>
```

The game folder is one `tools/device/test.sh` sent before (lib/, APK, OBB, android_package.json,
saves in data/); only `<game folder>/bench/` is written: this checkout's ua_host and
`tools/device/profrun.sh`, and one folder per run. Each run, detached on the handheld:

1. stops EmulationStation (`STOP_ES=0`: leave it), starts the game silent (SDL's dummy audio
   driver and OpenSL ES's `none` output, always: no device and no pipe to `aplay`, also where SDL
   has no dummy driver; `UA_AUDIO` and other audio settings are dropped) with `UA_FPS=1`, and a memory watchdog as uatest.sh's;
   ua_host runs from `bench/`, so with `UA_FLIPBOOK` set the game folder's `uaflipbook.dll` is named
   (`UA_FLIPBOOK_DLL`), as the launcher's ua_host beside it finds it (until 2026-11-16 it was not: runs
   of a folder without that DLL in `bench/` had the flipbook off, `[flipbook] ...: no
   UAFlipbook.Init(string, int): off` in run.log, e.g. Hollow Knight's release checks on the RG34XX-SP);
2. follows `PLAN` to the point to measure: steps separated by `;`: `log:<regex>` (a new log line
   matches, after what the last step matched), `seen:<regex>` (the game logged such a line at any
   time), `steady:<n>` (n one-second windows in a row without a frame over 50 ms), `hitch:<ms>`
   (a frame of at least `<ms>`: a scene load), `sleep:<s>`, `press:<presses>` (UA_INPUT_SCRIPT's
   syntax, through `input.req`), `shot`, `prof:<s>` (with `UA_PROF`: a recording of `<s>` seconds
   starts there, e.g. inside a fight a scripted walk reaches, instead of at the measurement);
3. measures for `MEASURE` seconds (30): the frame rate every second; raw copies of `/proc` and `/sys`
   counters at the start and the end (per-core and per-thread CPU time, memory and swap traffic,
   cpufreq `time_in_state`, devfreq `trans_stat` (the GPU's clock residency, and the memory
   controller's where it has one), governors, temperatures, cooling states, every process's CPU
   time); each core's and the GPU's clock, every thermal zone's temperature and each cooling
   device's state every second (`freq.log`; pmu-dev benchsum's `per second:` line: each zone's range and
   average, the seconds at each GPU clock); with `UA_PROF=<hz>` a profile of the same seconds;
4. stops the game, starts EmulationStation again and writes `result` (`ok`, or where it stopped).

Clocks, governors and thermal settings are read, never written. The results come back to
`$OUT/<name>/` (default `./profbench`), and `pmu-dev benchsum` sums each run up and, with
several, compares them with the first. A list file holds one run per line, `<name> [VAR=value ...]`
in shell quoting, `#` for comments; `PLAN` and `MEASURE` can be set for all runs in the environment.

Reading A/B runs: the handheld drifts (temperature, zram, uptime: Cuphead's numbers fell ~10% over
a long night), so run the baseline first and last and compare runs next to each other; differences
of a few percent need repeats. Settings that change how the game looks or plays are not A/B
candidates for a default ([CONTRIBUTING.md](../CONTRIBUTING.md)); a run without vsync is a
measurement (what the frame costs when it is not paced), not a setting.

A run that stops at a plan step (`hitch:` or `log:` timed out) while the frame rate log shows a
steady 60 fps is a game waiting for the player, not a slow or broken build: look at what the test
copy's own data asks first. Hollow Knight shows its language choice until its PlayerPrefs hold
`GameLangSet` (`StartManager.Start`); a test copy whose `data/shared_prefs/*.prefs` was replaced by
a file without that key sits in `Pre_Menu_Intro` at 60 fps, logs "Couldn't find a UIManager" and
never the menu's lines, whatever ua_host or settings the run has (2026-11-12, G350: two holds of
runs lost to it, first blamed on the stripped ua_host). Keep a known-good copy of the prefs beside
the test copy and check the key before a run (`grep -c GameLangSet data/shared_prefs/*.prefs`).

A test that stops its own processes on a shared handheld finds them through `/proc/<pid>/cmdline` (and the process
group in `/proc/<pid>/stat`, field 5), never through `ps`: Knulli's busybox `ps -ef` cuts the command line at the
terminal's width over adb, so a check by path (`ps -ef | grep <folder>/setup/pmu`) matched nothing while a setup's
patchscript and pmu went on running after the test's hold had ended (2026-11-30: twice, about 10 minutes each, on the
RG34XX-SP while another session's runs were due). A run that cannot finish within one devlock hold does not belong on
a shared handheld in pieces: run it in the container, or ask for a longer hold.
Nor through `pgrep -x ua_host`: muOS's busybox pgrep compares `-x` against the whole argv0, so a game started as
`./ua_host` is invisible to it (2026-11-30: an aborted Cuphead run's game went on after its hold, through another
session's four muOS runs at 0 fps, until the kernel's OOM killer took it). devlock.py's "a game still runs" check and
pmu test's (`GAME_RUNS`, es.sh) read `/proc/*/comm` instead. A `pgrep -f <pattern>` sent over ssh also matches the
remote shell that carries the pattern: write it as `[x]pattern`. Never release a lock by killing the hold: clean up
first, from a trap that also runs when the hold is aborted.

The bench's game writes its log straight into `run.log` on the handheld's card (`>> run.log 2>&1`), so a
log line can stall the frame that writes it while the card is busy: on muOS (Blasphemous, 2026-11-17, with
`UA_PROF` writing its recording at the same time) UnityMain sat 459 ms in `write()` from a Unity log line,
two seconds after a room change. Read such a frame as the bench's: a player's launch sends the same lines
through the launcher's `tee` (`exec > >(tee log.txt) 2>&1`), a pipe of 64 KB that the game never fills
(Blasphemous logs nothing per frame: 27 lines, 3.6 KB a minute over an 18-minute Knulli soak, the most
2.8 KB in one second and 6.4 KB in ten, at room changes), so the card's delay lands on `tee`, not the game.

### Bench pitfalls that skewed a day of numbers (Terraria 1.4.6.1 on .NET 10, 2026-11-30)

Each of these made A/B pairs disagree for reasons outside the change being measured. Check them before chasing a
slow window; they apply to any port, whatever the runtime.

- **Learning runs against reading runs.** A runtime that learns a profile (.NET's TieredPGO writing counts, any
  "learn in sessions 1, 2, 4, ..." scheme) runs the counting copy of the hot code, roughly 2x slower per call, while
  its JIT compiles everything twice. Installing a new test build restarted the session count, so 3 of 4 runs in a
  hold were learning runs: the G350's pirate fight read 44-52 fps in them and 60-61 in reading runs of the same build.
  Run one learning run per new build, then force reading (`TR_PGO=read` in Terraria) for every timed run, and print
  the mode in the log. For players the profile is now learnt by a silent scripted run at setup, never in play.
- **Logins during a run (dArkOS).** Every ssh login on the G350 starts systemd --user, a session dbus and
  mpris-proxy: about 0.75 CPU-seconds in a burst, ~50 ms stutters in the run being measured. Keep one ssh session
  open for the whole run (launch, wait and sample inside it) and never poll, scp or read temperatures from another
  shell while a timed run is going. Device-lock status commands must not touch the handheld during someone's hold.
- **The frontend's memory differs between launches.** EmulationStation on the G350 was ~120 MB at the first launch
  of a hold and ~210 MB from the second on: every later run had ~100 MB less available. Compare A and B in matching
  launch slots (or A B B A); the later slots are what a player coming back from another game gets.
- **Another job's leftovers.** A process left running by another agent's aborted run (313 MB) made four runs read
  0 fps. busybox `pgrep -x` compares the whole argv0, so `./name` was missed: check `/proc/*/comm`, and start every
  timed run with a clean check (available memory over a floor, no game process running).
- **A summary that averaged the wrong windows.** A test script's awk averaged only windows 7 and later and read
  fields by stale positions (RSS printed as "late frames"). Print every window by name instead.
- **Ruled out on muOS's exFAT card:** small file writes (20-200 kB every 2 s, as record files) did not slow 4 kB
  page reads (p99 under 12 ms, no system gaps), so rare whole-system stalls there are not the game's writes.

A driver finding from the same day, for any GLES port on Mali: the first draw of a session into a render target that
keeps its contents (no clear), followed by binding the screen, made the driver do one-time work (70-80 ms of CPU and
~90 faults into libmali, which on Knulli lives on a squashfs): 335-554 ms on the first in-world frame after a cold
boot. Doing one such pass on a 16x16 target during the loading screen moved it there (38-84 ms first frames).

### A JIT runtime's warm-up, moved out of play (Terraria on .NET 10, 2026-11-30)

On a slow handheld a JIT runtime's first seconds in a heavy scene run on its first-tier code while one background
thread recompiles the hot methods: Terraria's medium world read 43-56 fps for ~10 s on the G350 before 60, with the
setup's ReadyToRun code alone at 34-37 fps. What fixed it, in order, each exact (no game code run early):

1. **Learn the profile at setup, never in play.** A silent scripted run right after setup (a throwaway home, world and
   player; the game's own world creation; fights, invasions, a boss, the map) writes the runtime's counts. Play
   sessions only read them. Learning sessions in play had cost 30-40 s of 50-57 fps in every first fight.
2. **Precompile the scene's hot set on the loading screen.** The learning run lists the methods that reached tier 1 in
   its world; setup marks them AggressiveOptimization in the IL (one ImplFlags bit: IL hash, tokens and MVID
   unchanged, so the counts still apply) and compiles those files again ahead of time (the AOT compiler skips such
   methods, so the runtime JITs them). At each world entry 3 threads call RuntimeHelpers.PrepareMethod on the set;
   the load waits for them (it never had to). Checked on .NET 10: a fully optimized compile still reads the static
   profile ("optimized using PGO" with the learnt call count in JitDisasm). Result: 60-61 fps from the first frame,
   ~6 s more loading. Two traps: a marked method is never instrumented (learn on unmarked files), and the runtime
   keeps a file's ahead-of-time code for a marked method (mark the IL before the AOT compile, never the output).
3. **Ruled out:** a higher call-count threshold (the same windows), and drawing hidden frames behind the loading
   screen (it needs every side effect of a frame undone; not exact enough to ship).

## Worked example: Hollow Knight, King's Pass (Unity 6000.0, Mono)

On the RG34XX-SP the game ran King's Pass at 32 - 34 fps (2026-10-22; 33 - 37 with the host's flips:
[what limits it](#what-limits-kings-pass-32-bit-2026-10-23)). The saved game continues from the title
screen with Start Game and the save slot (`a`, the bottom button, confirms: the buttons by position, input.md); the title and the save load
are frames of several seconds, and memory is tight while the save loads (`UA_MEM_MIN=20`):

```sh
export DEVICE=root@<handheld> UA_PAD_NAME='Xbox Wireless Controller' UA_MEM_MIN=20 MEASURE=25
export PLAN='log:find GameCameras; hitch:2500; steady:3; sleep:2; press:0:a; sleep:6; press:0:a; sleep:6; press:0:a; hitch:2000; steady:5; shot'
tools/device/profbench.sh /userdata/uatest/hollowknight --list hk-session.txt
```

(the third press lands while the save loads when the second one already started it; the `shot`
step's screenshot shows that the measurement is King's Pass and not the menu).

`hk-session.txt`, about two and a half minutes a run:

```
# baseline, and the profiler's own cost
base
prof      UA_PROF=500 MEASURE=20
# where the frame goes, including the job threads
prof-all  UA_PROF=250 MEASURE=20 UA_PROF_THREADS='UnityMain,UnityGfxDeviceW,Job.Worker*,FMOD*'
# what the frame costs without the vsync wait (a measurement: tears). Mali's fbdev driver flips at
# the vblank whatever the swap interval: UA_FB_FLIP=mailbox there; UA_SWAP_INTERVAL=0 on SDL displays
novsync   UA_FB_FLIP=mailbox UA_FRAME_RATE=200
novsync-prof UA_FB_FLIP=mailbox UA_FRAME_RATE=200 UA_PROF=500 MEASURE=20
# Mono's JIT: optimizations that keep the program's meaning (no 'unsafe', float32 untouched)
mono-abcrem UA_MONO_OPTIONS=-O=abcrem
mono-ssapre UA_MONO_OPTIONS=-O=abcrem,ssapre
# Unity's job threads and render thread (boot.config switches as command-line arguments)
jobs-2    UA_UNITY_ARGS='-job-worker-count 2'
jobs-1    UA_UNITY_ARGS='-job-worker-count 1'
gfx-st    UA_UNITY_ARGS=-force-gfx-st
# Mono's collector: fewer, larger collections (hitches, not the steady frame rate)
gc-64     UA_GC_BUDGET=64
# FMOD's output reported with 1024 frames a buffer (Unity 6000.0's FMOD then takes its AudioTrack
# output at 24 kHz: another sound, a measurement)
audio-1024     UA_AUDIO_FRAMES=1024
base-end
```

What each answers:

| run | reading |
|---|---|
| `base`, `base-end` | the frame rate before and after; their difference is the drift to allow for |
| `prof` | the profile (`pmu-dev benchsum --syms ...` prints it); fps against `base` is the profiler's cost |
| `prof-all` | whether the job threads have work (the engine's culling, sorting, sprite and particle jobs) or idle while UnityMain works alone |
| `novsync` | the real frame cost: 40 fps unpaced means 25 ms of work, short of 16.7 by 8 ms; 55 means a little work away from 60 |
| `novsync-prof` | the same with the profile, and `--frames`: UnityMain's time per frame |
| `mono-*` | whether JIT code quality matters (only if managed code is a large share of the profile); the log's `[host] mono options` line confirms they were applied |
| `jobs-*`, `gfx-st` | whether fewer threads compete with UnityMain on the four cores (schedstat's wait for a CPU) and what the render thread's hand-off costs; `JobSystem: Creating JobQueue using job-worker-count value <n>` in the log confirms the job count was taken (it is, in the emulated rig: boot.config switches work as `UA_UNITY_ARGS`), and a run without a `UnityGfxDeviceW` thread confirms `-force-gfx-st`. With Unity 2017.4's Android player under ua_host (Enter the Gungeon, 2026-11-16) neither `-force-gfx-st` nor `-force-gfx-direct` takes: both runs keep `UnityGfxDeviceW` (42 threads either way) and Bullet Hell's fps stays inside the noise |
| `gc-64` | collections and their pauses (`gc` in the fps lines); memory: available MB at the end |
| `audio-1024` | what FMOD costs with another output: in Hollow Knight (6000.0) it is not a longer buffer but FMOD's AudioTrack output at 24 kHz (its `FMODAudioDevice` thread 38 % of a core against the mixer's 56 - 57 % at 48 kHz, 2026-10-24) |

Read the profile against what the scene holds: the number of active sprite renderers, cameras,
behaviours with `Update`/`FixedUpdate` (PlayMaker FSMs among them), 2D colliders and rigidbodies,
and the project's fixed timestep (a 50 Hz fixed update runs 1.6 times in a 32 fps frame and less
than once in a 60 fps one). UnityPy reads those from the game's own files (the level file of the
scene and globalgamemanagers); keep such numbers out of this repository like any other game data.

### What limits King's Pass (32-bit, 2026-10-23)

With today's runtime (`UA_GL_DSCLEAR`, host flips) King's Pass runs 36.6 fps on a cool handheld and
33.3 fps once it is warm, and the difference is the GPU's clock, not the main thread:

- **The frame rate follows the Mali's clock.** At 696 MHz (simple_ondemand keeps it there: the GPU
  is busy past the governor's threshold) the scene runs 36.6 fps; when the SoC reaches about 68 C the
  thermal governor caps the GPU at 600 MHz (`thermal-devfreq-0` cooling state 1, `freq.log`'s
  `gpu=600`), after about 20 s of play from a cool start, and the frame rate settles at 33.3 fps (a
  150 s run: 33.1 - 33.4 in every 15 s window, the GPU at 600 MHz 95 % of the time; the CPUs are
  capped at 1416 - 1512 MHz too). Bench runs of 25 s therefore drift with the session's heat: in one
  session the same setting measured 36.6 and 35.0 fps, the GPU at 696 MHz 100 % and 60 % of the
  time. Compare runs only with their `gpu=` residency, or as below without the GPU.
- **UnityMain waits for the GPU.** In the normal frame (30 ms at 33 fps) UnityMain waits 3.4 ms in
  `GfxDeviceClient::WaitForPendingPresent` (the render thread has not presented the previous frame),
  and the render thread spends about 11 ms of its frame blocked inside Mali's driver, in the draws
  of the grab passes' copies and the first draws after a framebuffer change.
- **Without the GPU's work the main thread makes 49 fps.** A measurement, not a setting: every
  fragment shader the scene compiles replaced by one that writes a constant colour (a run with
  `UA_SHADER_DUMP=<dir>`, then `pmu-dev flatshaders <dir> <flat dir>` and runs with
  `UA_SHADER_OVERRIDE=<flat dir>`, a folder outside `bench/`: profrun.sh empties `bench/<run name>`;
  the picture is grey, the draws, passes, blending and every CPU-side step stay). The GPU then idles at 240 MHz and the
  same scene runs **49.1 - 49.6 fps** with UnityMain 95 % on a CPU, 19.3 ms of CPU a frame (24 - 25.5
  ms in the normal frame: the same work, slower; with more fixed steps a frame at 33 fps, the DRAM
  the GPU keeps busy and the warmer CPU). This is the way to measure a main-thread change on this
  scene: with the GPU in the loop its clock decides the result.

UnityMain's frame by area (`pmu-dev profsum --areas`, 500 Hz; the profiler costs about 4 %), normal and
with the GPU's work left out:

| ms a frame | normal (33.3 fps, GPU 600 MHz) | without the GPU's work (47.4 fps) |
|---|---|---|
| render: the cameras (sorting, batching, draw calls of the sprites) | 5.6 | 4.7 |
| render: offscreen camera (the blurred background) | 2.7 | 1.8 |
| render: culling | 1.2 | 1.1 |
| render: image effects (OnRenderImage blits), other | 1.2 | 1.0 |
| scripts: Update (PlayMaker FSMs most of it) | 3.9 | 3.1 |
| scripts: FixedUpdate, LateUpdate, coroutines, OnGUI | 1.9 | 1.1 |
| animation (Animator, Director) | 1.6 | 1.2 |
| physics: 2D step (50 Hz: 1.5 steps a frame at 33 fps, 1.06 at 47) | 1.2 | 0.8 |
| audio (FMOD's update on UnityMain) | 1.3 | 0.9 |
| particles, UI, input, transforms, other player loop | 2.4 | 1.5 |
| not attributed (unwind stopped) | 2.2 | 1.8 |
| wait: the previous frame's present (render thread, GPU) | 3.4 | 0 |
| wait: job threads, other | 0.6 | 0.5 |
| **frame** | **30.0** | **21.1** |
| across the areas: managed code (JIT) | 4.0 | 3.0 |
| job system (scheduling and waking the workers: 1.1 ms of futex wakes) | 3.3 | 2.8 |
| Mono's runtime | 1.7 | 1.3 |
| memory management (Unity's allocators) | 1.5 | 1.2 |
| futex system calls | 1.5 | 1.2 |
| Physics2D queries | 0.9 | 0.7 |
| clock_gettime / gettimeofday system calls | 0.2 | 0.3 |

No single area is large: rendering is a third, the scripts a quarter (managed code 3 - 4 ms, the
rest the engine and Mono calls they make), the job system's wake-ups of its mostly idle workers
about 1 ms. What the runtime and the converted data make Unity do that an Android device would not,
looked for and measured (A/B in one session, each value one run):

| change (layer) | result |
|---|---|
| `clock_gettime` without a system call: the kernel gives 32-bit processes no vDSO, about 6,000 calls a second at 1.1 us each (`UA_FAST_CLOCK=1`, runtime.md) | UnityMain's kernel time -35 to -40 %; without the GPU's work 49.1 / 49.2 fps, without the change 49.2 / 49.1: no gain that can be measured. Option, off |
| Unity's `Process.setThreadPriority` calls applied (render thread -2, background jobs 10: `UA_THREAD_PRIORITY=1`) | 49.4 against 49.1 - 49.6: noise. Option, off |
| Mono's inline limit 40 (`MONO_INLINELIMIT=40`, default 20) | 49.3: noise |
| Mali's submission thread `mali-cmar-backe` at nice -10 (it waits for a CPU as long as it runs, 17 % of the time) | its wait for a CPU 15 -> 6 %; 33.1 fps against 33.4 (GPU at 600 MHz): no gain |
| FMOD's threads on core 0 and every other thread on cores 1 - 3 (`UA_AFFINITY='FMOD*:0 SDLAudio*:0 *:1-3'`; FMOD's mixer runs at nice -19, 57 % of a core, and preempts whatever shares its core) | without the GPU's work 50.8 / 50.9 / 50.6 fps against 49.1 - 49.6 (**+3 %**); only UnityMain kept off core 0: +1.2 %; UnityMain, the render thread and Mali's thread: +2.8 %. In the game itself nothing: King's Pass 33.0 against 33.4, the main menu 43.2 / 43.0 against 42.8 / 43.1, both GPU-bound. Option, off |
| Unity's job threads: `-job-worker-count` 2 / 1 / 0 (`UA_UNITY_ARGS`; the default is 3 on four cores, and their wake-ups cost UnityMain about 1 ms a frame) | 49.5 / 50.0, 49.6 / 48.4 and 46.8 fps against 49.2 / 49.0: none pays here (0 workers: every job on UnityMain, -5 %). In rooms the CPU threads hold (2026-11-04, with `UA_GL_PERSIST` and `UA_GL_ARENA`) one worker does: Greenpath +4 - 8 %, Soul Master +2 - 7 % ([performance.md](performance.md)) |
| `gfx-threading-mode=4` in the converted boot.config (the Mac build's native graphics jobs) | none to make: libunity's `AdjustThreadingModeForAPI` turns any jobs mode into 2 (a render thread) for OpenGL ES, as an Android build gets |
| Earlier (2026-10-22, GPU-bound then too, so read with care): Mono `-O=abcrem`, `-O=abcrem,ssapre`, `UA_GC_BUDGET=64`, `UA_AUDIO_FRAMES=1024` | within noise |

The ceiling this leaves: King's Pass is held by the GPU at 33 fps warm and 37 cool; the main
thread alone would allow about 49 - 51 fps. 60 fps needs the GPU's frame cut by about 45 % at 600
MHz (the grab passes and the 4-pass background blur are its largest pieces: [GPU, pass by
pass](#gpu-pass-by-pass)) and the main thread's by about 15 % (19.3 -> 16.7 ms); neither has a
picture-identical change of that size in sight in the runtime. IL2CPP (the 64-bit build) replaces
the managed code and Mono's runtime (4 - 5.5 ms here) but runs the same engine and the same GPU work
(30.6 - 32.4 fps in King's Pass).


### The handheld around the game (2026-10-23)

What the system around the game costs in King's Pass, both builds (the plan above, 30 s measured,
the GPU at 600 MHz, the SoC at 69 - 73 C), from the bench's counters and `UA_GPU_IDLE`:

| question | measured | reading |
|---|---|---|
| does the GPU wait for work inside a frame (a sync, a readback, the swap, a late submission)? | `UA_GPU_IDLE=5`: 0.08 ms (32-bit) and 0.10 ms (64-bit) of a 31 ms frame, 0.2 - 0.3 %, in every 5 s window; 25 spans (framebuffer changes) a frame. At the title (60 fps) 11 ms of a 17 ms frame, during loads most of it. The same in two GPU-bound URP games: Chapéu de Papel's title 0.11 ms of 28.6 (4 spans a frame), The Third Eye's first scene 0.07 ms of 31.5 (84 spans); Cuphead's title (64-bit, held at 60 fps by vsync, the GPU at 504 MHz) 2.5 ms of 16.9 | no. The render thread's ~11 ms a frame blocked in Mali's driver is the driver holding it back while the GPU is behind, not the GPU waiting for it: there are no bubbles to fill |
| does the presentation add waits (a frame done just after a vblank)? | host flips: the render thread's wait for its next buffer (`gate`) 0.0 ms a frame, 2 frames queued; without vsync (`mailbox`) the same frame rate (runtime.md: Cell Machine 53.6 / 53.4, Chapéu de Papel 36.4 / 36.3) | no: the GPU always has the next frame |
| memory pressure | 64-bit: 48 MB available at the end, 240 MB of swap in use (zram, lz4); in the 44 s measured 28 swap-ins, 1157 swap-outs (26 a second), 36 major faults, kswapd 0.1 % of a core. 32-bit: 76 MB available, 0 swap-ins, 0 swap-outs, 7 major faults | the swapping happens while the save loads; a frame of play pays nothing measurable for it |
| other processes | about 7 % of a core: Mali's job-completion kworkers 6 %, the FUSE daemon of `/userdata` (exFAT) 1 %, schedutil's thread 0.5 %. The bench's own sampling script 2 % | nothing that a game's frame waits for |
| the host's own threads | the UI thread 3 % of a core (its 4 ms poll of SDL and the looper: 270 wake-ups a second), `ua_flip` 1.7 % (nearly all kernel time in the sunxi driver's pan) | small; see the power budget below |
| interrupts, context switches | 8,000 - 9,400 interrupts a second (the timer 1,500 - 2,800, the GPU's job interrupt 1,450, the vblank 60), 15,000 context switches a second (Mali's submission thread 2,200, Unity's three job workers 3,600: they sleep and wake for each job batch, and 50 - 84 % of their time on a CPU is that futex system call) | the job workers' sleep and wake is about 15 % of a core |
| the loader's shims (bionic's pthread, stdio, the softfp thunks), the host's GL wrappers | ua_host's code is 1.1 % of UnityMain's samples, 0.3 % of the render thread's | nothing to gain |

**The GPU's clock is a share of one power budget, and the CPU's busy time takes from it.** The
thermal governor of the RG34XX-SP's kernel is the power allocator (`power_allocator`, read from
`/sys/class/thermal`): on the CPU's thermal zone only, it starts at 60 C (trip 0) and holds the
zone at 70 C (trip 1) with a power budget of 1000 mW (`sustainable_power`) plus a proportional term
(`k_pu` 40, `k_po` 20, no integral or derivative: about 20 mW less per degree over 70 C). Both
cooling devices hang on that zone with the same weight (1024): `thermal-cpufreq-0`, the four
cores' clock, and `thermal-devfreq-0`, the Mali's. Each period the budget is split between them
in proportion to the power each one asks for: the CPU's from the busy time of its cores at their
clock (a nice 19 thread's included), the GPU's from kbase's power model (`mali-simple-power-model`:
dynamic coefficient 750, static 17000) at its utilization; each then gets the highest clock its
share pays for. The GPU's own thermal zone has no cooling device. So once the SoC is warm, a
GPU-bound game's frame rate depends on how busy the CPUs are, whatever they are busy with.

Measured (King's Pass, 32-bit, 300 s from a cool start, the CPU zone at 69 - 74 C once in the
level): with one extra busy loop at nice 19 for 60 s (it takes only the cores' idle time, about one
core of it), the Mali went from 600 to 504 MHz within about 5 s and the frame rate from 33.2 to
27.7 - 28.8 fps (-16 %); when it stopped, 600 MHz and 33.2 fps again within about 5 s. Outside
that minute the GPU stayed at 600 MHz once the first 10 s were over, 696 MHz in 2 of the samples
(696 MHz needs a larger share than the CPUs leave it; the CPUs ran at 1416 - 1512 of their 1704
MHz). A second run, the busy loop on during seconds 60 - 120 and 180 - 240 of 300: the first minute
on, while the SoC still warmed (68 -> 72 C), took the GPU from 696 MHz (38 of the 60 s before) to
600 and the CPUs to 1416 MHz, 35.9 -> 33.1 fps; the second, once warm, 600 -> 504 MHz (56 of its 60
s), 33.3 -> 28.8 fps (-13 %), and 33.2 fps at 600 MHz in the minute after it. The other way,
CPU time taken away (a measurement: FMOD mixing at 12 kHz, `UA_AUDIO_RATE=12000`, which halves its
mixer's CPU time, 56 -> 29 % of a core; the sound is not the game's), two runs of 120 s from 48 C:
the Mali at 696 MHz for all 120 s against 28 s at 48 kHz, **37.5 fps against 34.2 (+9.7 %)**, the
SoC as warm (the CPU zone 69.6 against 69.3 C on average). So CPU time a frame does not need is
GPU clock lost, on every GPU-bound game once warm (about a quarter of a core is the step from
600 to 696 MHz in King's Pass), and a run's frame rate depends on the bench's own CPU time too
(profrun.sh's per-second loops now read with bash's builtins: they started 14 processes a second,
about 3.5 % of a core). It also means a
bench run must start as cool as the one it is compared with (the device lock waits for 50 C):
King's Pass from 47 C ran 34.5 fps, the GPU at 696 MHz 22 of 60 s; the same run from a warm start
at 69 C, 32.3 fps at 600 MHz throughout.

The same in 150 s runs from 48 C (the 32-bit build, silent; pairs interleaved in one hold): as it is, the GPU at 696
MHz 15 and 11 % of the time (capped from the 14th and 16th second), 33.7 and 33.5 fps; FMOD at 24 kHz with 1024-frame
buffers (`UA_AUDIO_RATE`, `UA_AUDIO_FRAMES`; its mixer 56 -> 38 % of a core) 59 %, 35.2 fps; that and one job worker
(`-job-worker-count 1`) 78 and 91 %, 35.7 and 36.0 fps; one job worker alone 21 %, 33.8 fps. Every run ends as warm
(the CPU zone 72 C, the GPU's 68 C, the cpufreq cooling state 3): the budget goes to the GPU, not the heat away.

Where King's Pass's 2.6 cores of CPU time go (32-bit, 60 s; % of a core): UnityMain 83, the render
thread 57, FMOD's mixer 56, Mali's submission thread 17 (+ its job-completion kworkers 6), Unity's
three job workers 21, the host's UI thread 3, `ua_flip` 1.7, Unity's choreographer and background
job threads 3. What of it a frame could do without, measured or read from the profiles:

| CPU time | measured | reading |
|---|---|---|
| Unity's job workers sleeping and waking for each job batch (3,600 wake-ups a second) | `-job-worker-count 2` (`UA_UNITY_ARGS`), two runs from 47 C: 34.9 fps (696 MHz 24 of 60 s) against 34.5 (22 s); the workers' CPU 19 % of a core against 21 %, every core as busy (64 - 68 %) | the job batches' wake-ups move to the remaining workers: about 2 % of a core, within noise. Not taken |
| the host's UI thread: a 4 ms poll of the looper and SDL's events | profiled (1000 Hz, 15 s): 2.9 % of a core, 272 wake-ups a second; 59 % of its CPU time is the sleep's own system call, 25 % SDL 2.32's event pump (udev monitor, the pads), 8 % `poll` | half of it would need half the wake-ups: a longer poll (input up to 4 ms later, not the game as it is) or the pads' events waking it, which SDL does not offer. About 1.5 % of a core, a sixth of the quarter of a core that is one GPU clock step: not done |
| `ua_flip`: the framebuffer pan | 1.7 % of a core, all of it kernel time in the sunxi driver's `FBIOPAN_DISPLAY` (0.5 ms a pan) | the kernel's, a pan a frame |
| FMOD's mixer decoding Vorbis | 40 % of the mixer's samples (2026-10-22 profile, `fmod_tremor_*`): about 22 % of a core. More than a third of it (8 points of a core) was the converter's doing: the 12 atmosphere loops the game keeps loaded from the title on, which it marks DecompressOnLoad and the audio step had switched to CompressedInMemory | measured, and the audio step changed: [below](#fmods-mixer-and-the-audio-step-2026-10-24) |
| FMOD mixing at 48 kHz (`UA_AUDIO_RATE`) for 44.1 kHz clips | the resamplers are 2 - 3 % of the mixer's samples; 44.1 kHz would mix 8 % fewer samples (12 kHz, a measurement: the mixer 56 -> 29 % of a core, +9.7 %, above) | not the same sound (the mix and its effects at another rate, resampled elsewhere): not a default |

### FMOD's mixer and the audio step (2026-10-24)

Unity decodes a clip marked DecompressOnLoad to 16-bit PCM once, when the clip loads, and keeps the
PCM while it stays loaded; a CompressedInMemory clip keeps its Vorbis data, and FMOD's mixer decodes
it every time it plays. The converter's audio step used to switch every DecompressOnLoad Vorbis clip
of 2 s or more to CompressedInMemory (for Cuphead's Devil fight: 53 MiB of PCM in what its scene loads):
the same Vorbis data, decoded while it plays instead of once, the sound unchanged, the mixer's CPU
time not.

**What Hollow Knight holds.** Its data has 1,999 AudioClips: 1,023 CompressedInMemory and 61
Streaming as the game ships them, 915 DecompressOnLoad (506 MiB of PCM), of which the step switched
321 (450 MiB of PCM, 60 MiB of Vorbis; read with UnityPy, every clip's load type, length, rate and
channels). What a scene keeps loaded is its own shared assets file (`sharedassets<n>.assets`: the
assets the build put there are the ones scene n uses) and the assets its PreloadData lists from
other files: King's Pass (`Tutorial_01`) 139 clips, 11.3 MiB of them DecompressOnLoad PCM; the title
132 clips, 41.4 MiB, most of it 12 loops (cave wind, Dirtmouth's winds, rain, a waterfall, the
crystal shimmer, Fog Canyon, the shade's music, Grimm's bat: 29.6 MiB of PCM, 4.1 MiB of Vorbis)
on 14 AudioSources of a prefab in `resources.assets` that the game creates at the title and keeps
from scene to scene.

**What King's Pass decodes** (32-bit, the bench's plan, runs from 48 C; the installed OBB against
copies of it whose AudioClips got their original load type back, the 4 bytes of `m_LoadType` and
the entries' CRCs patched in place, nothing else of the files moved; FMOD's mixer thread from the
bench's per-thread CPU time):

| load types in the OBB | FMOD's mixer, % of a core | available memory in King's Pass (MB, lowest / average over the run) | GPU at 696 MHz, first 45 s |
|---|---|---|---|
| the step's length rule (as installed), 6 runs | 56 - 57 | 55 - 71 / 61 - 76 | 25 - 31 s (45 from a 45 C start) |
| King's Pass's own 11 switched clips back (1 of the 12 resident loops among them) | 56 | 53 / 56 | 30 s |
| 4 of the 12 resident loops back | 55 | 67 / 70 | 31 s |
| 7 of the 12 | 53 | 63 / 64 | 33 s |
| the budgeted step at 16 MiB (7 of the 12) | 54 | 56 / 59 | 40 s |
| the budgeted step at 36 MiB (all 12) | 49 | 46 / 49 | 45 s |
| every clip the step switched back, 3 runs | 48 | 35 / 41 - 55, 60 - 95 MB more in swap | 38 s |

The decoding the step had added is the resident loops: all of them play all the time in every
scene (the game's AudioMixer snapshots set what is heard, so FMOD decodes each one whatever its
level), 8 points of a core, more than a third of the mixer's Vorbis decoding; King's Pass's own
clips are not playing there. The rest of the decoding is the game's own CompressedInMemory clips. The frame rate,
120 s runs from equal 48 C starts, every switched clip back against the length rule: 34.1 -> 34.7
and 34.1 -> 34.5 fps (+1.7 %, +1.1 %), the Mali at 696 MHz 50 and 49 s of the 120 against 28 and
28; that variant swapped while it ran (available memory down to 35 MB, 60 - 95 MB more swap), which
the 36 MiB budget, with the same mixer time, does not (46 MB at the lowest, no swap traffic): 36.9
fps over its first 45 s at 696 MHz throughout (35.0 - 35.5 as installed in the same sessions). The loads do not get longer: the title's 7.9 - 8.1 s
and the save's 3.7 + 5.6 s are the same in every variant (within 0.15 s).

The 64-bit build (`hk64`, two runs of each, 45 s, interleaved): FMOD's mixer 54 - 55 % of a core
as installed, 50 - 51 with the 16 MiB budget, 47 with the 36 MiB one; 34.7 / 34.5 fps (the Mali at
696 MHz 22 / 22 of 45 s), 35.1 / 34.9 (24 / 21 s) and 35.8 / 35.3 (32 / 28 s). Its memory in King's
Pass hardly moves (available 41 - 51 MB as installed, 43 - 47 MB with either budget: the kernel
keeps about 240 - 300 MB of the game in zram either way); the load from the save swaps for 11 - 107
s in every variant (79 and 11 s as installed, the first run of a session the shortest; grab_fetch's
runs of the same data: 11 - 91 s), nothing the variants can be told apart by.

The mixer's profile (32-bit, 250 Hz, 20 s each, `UA_PROF_THREADS='FMOD*'`), as installed and with
the 36 MiB budget: on a CPU 56 and 45 % of the time; Vorbis decoding (`fmod_tremor_*`, the codebook
lookups, `CodecVorbis`) 41 and 32 % of its samples, 23 -> 14 points of a core; Unity's AudioMixer
fader 15 / 17 %, the SFX reverb 12 / 16 %, `FMOD::DSPFilter::read` (the lowpass filters) 14 / 15 %,
flange 4 / 5 %, the resamplers 3 / 3 %, libc's copies 5 / 6 % (the same work, a larger share of
less). What is left to decode is the game's own CompressedInMemory clips (1,023 of them, the
Knight's and the enemies' sounds among them, which it decodes while they play on every platform;
which of them King's Pass plays was not looked up). The rest of the audio path, also measured:

| piece | measured | reading |
|---|---|---|
| ua_host's output: the OpenSL ES shim's buffer queue into SDL (the bench's dummy driver; on the handheld SDL's ALSA driver, into PipeWire's ALSA plugin) | the `SDLAudioP2` thread 0.4 % of a core in King's Pass (125 s); FMOD's stream thread 0.4 % | a copy of each 2 KB buffer, no gain stage at full volume: nothing to take away. PipeWire's own cost needs the card (the runs stay silent): not measured |
| the output rate | ua_host reports 48 kHz (`UA_AUDIO_RATE`), FMOD mixes at it, and Knulli's PipeWire runs its graph at its default 48 kHz (`default.clock.rate`, `allowed-rates` left at `[ 48000 ]`), the H700's codec too | the mix reaches the card with no second resampling; FMOD's resamplers (3 % of the mixer) take the game's 44.1 kHz clips (1,730 of its 1,999) to 48 kHz as on an Android phone with a 48 kHz output. 44.1 kHz would mix the 48 kHz clips and the effects at another rate and leave PipeWire to resample: not the same samples, not done |
| a longer DSP buffer (`UA_AUDIO_FRAMES=1024`) | Unity 6000.0's FMOD then leaves OpenSL ES for its AudioTrack output at 24 kHz (log: `FMODAudioDevice: rate 24000`): 38 % of a core, 37.0 fps over 45 s at 696 MHz throughout | another sound (half the rate), not a buffer: a measurement, and it says the earlier `audio-1024` runs measured that too. A real buffer change (AudioManager's DSP buffer size) is more latency, a feel change: opt-in at most, not built |
| the mixer thread's page faults | blocked in a page fault in 6 - 7 % of its samples | pages it reads that are not resident (swapped out, or file pages); which, not looked into |

**The step now** ([audio.py](../convert/pmunity/audio.py)): a DecompressOnLoad clip stays as the game
has it unless its scene's PCM would pass the port's budget (`audio.pcm_budget_mb`, default 16): per
scene, what it keeps loaded (as above) plus what the first two scenes keep (the start scene and the
title, where games create what they keep from scene to scene: Hollow Knight's loops), all formats
counted; a scene over the budget switches its own long clips first, the largest first, then the
resident ones. Only clips the length rule would switch (Vorbis, 2 s or more) are ever switched, so
the budget never keeps less of the game's choice than the old rule did, and clips no scene uses
(loaded by scripts) keep the length rule. Hollow Knight at 16 MiB: 82 clips switched (302 MiB of
PCM, the Godhome bosses' music and the cutscenes'), King's Pass holding 13.1 MiB; at 36 MiB, 51 clips,
King's Pass 34.7 MiB. Cuphead at 16 MiB: the Devil fight's short clips alone hold 18.9 MiB, so it
keeps the length rule there. `pcm_budget_mb: null` is the length rule alone.

Cuphead's Devil fight (the 64-bit build, the port's test hooks: `CUPHEAD_TEST_LEVEL=Devil`, god
mode, the homing weapon; 45 s from the fight's start, one run each): 59.4 fps, held by vsync with
the Mali at 504 MHz, FMOD's mixer 41 % of a core, 266 MB available; with every clip the step had
switched back (909 clips, 75 of them in the fight's set) 59.5 fps, the mixer 34 %, 243 MB available,
the level's load 2.05 s against 1.95. The fight is not held by the GPU, so the 7 points of a core
are power and heat, not frames; the memory is there for a port that raises the budget (at 32 MiB
the fight would hold 31.8 MiB, 39 of its long clips as the game has them).

### PlayMaker's per-frame work (asmpatch optimizations)

Hollow Knight's enemies, props and much of its game logic are PlayMaker FSMs (Hutong Games'
PlayMaker.dll: 88 in King's Pass's level file, more on the Knight, the HUD and the game's managers,
which stay loaded). In the flat-shader profile above (32-bit,
47.4 fps, UnityMain 95 % on a CPU, 2026-10-23), `PlayMakerFSM.Update` is 7.0 % of UnityMain's
samples on the stack, and two of PlayMaker's own methods are the main thread's largest managed
code: `Fsm.UpdateStateChanges` 2.7 % self (0.52 ms a frame) and `Fsm.UpdateDelayedEvents` 1.0 % self,
2.3 % with the list calls it makes (0.44 ms). Both are bookkeeping that changes nothing in nearly
every call:

- `UpdateStateChanges` runs after every update of every FSM (Update, FixedUpdate, LateUpdate) and
  after each transition, and sets `loopCount = 0` on every state of the FSM (the count behind
  PlayMaker's guard: an FSM entering states `MaxLoopCount` times in one update is disabled with an
  error). Most FSMs did not enter a state since their last update, so the loop stores 0 over 0, one
  `FsmState` object (a cache line) a state: thousands a frame.
- `UpdateDelayedEvents` runs every Update of every FSM: it clears two private work lists and copies
  the FSM's delayed events into one of them, nearly always all three empty.

The idea of rewriting them comes from Clazex's
[HollowKnight.AlreadyEnoughPlayMaker](https://github.com/Clazex/HollowKnight.AlreadyEnoughPlayMaker)
mod (MIT), whose rewrites trade some of PlayMaker's behaviour for speed. Read against the game's
PlayMaker.dll (decompiled locally, nothing of it kept here), each one:

| the mod's rewrite | what it does | behaviour-identical? | here |
|---|---|---|---|
| NoLoopCount | removes the reset loop and the guard (`MaxLoopCount`) | no: an FSM that loops is no longer stopped | not built: with `playmaker-loopcount` the loop runs only after state changes, so leaving out the guard would save next to nothing more |
| BetterDelayedEventUpdate | swaps the lists instead of copying, keeps the unfinished events in a new list | no: a delayed event added while the events are updated lands between the surviving ones instead of after them (their order next frame changes), and one `ClearDelayedEvents` during the update no longer drops the events after the current one; it also allocates two lists a call | `playmaker-delayedevents`: the same saving where it matters (nothing to update), exactly |
| DirectAccessTime | `FsmTime.RealtimeSinceStartup` returns `Time.realtimeSinceStartup`; the `RealtimeBugFix` call in `Fsm.Update` removed | no: PlayMaker's value is the clock minus its value at the last read before the first FSM update (in a player: the first FSM's start, some seconds in), so every absolute value shifts and the float differences round differently | not built: no PlayMaker frame calls the clock in King's Pass's profile (its clock reads there are InControl's) |
| ReplaceForeach | `BroadcastEvent` over `FsmList.ToArray()`, `BroadcastEventToGameObject` over `GetComponents<PlayMakerFSM>()` | no: `GetComponents` also returns disabled FSMs (`FsmList` holds the enabled ones) and in another order; `ToArray` still copies | not built: neither method is on King's Pass's profile |
| InitActionsOnce (off in the mod too) | each action's `Init` once instead of at every call | no: `Init` sets the action's state and FSM each time | not built |

The two in tools/asmpatch (kind optimize, on by default where PlayMaker is found; README.md
"Optimizations" has the full rules and preconditions):

- **`playmaker-loopcount`**: a program-wide change counter that goes up after every write of a loop
  count other than a constant 0 (`FsmState.OnEnter`) and after every store into a state array or
  into `Fsm.states`; each FSM keeps the counter's value at its last whole reset, and
  `UpdateStateChanges` skips the loop while the two agree. Then no state anywhere was entered and no
  state array changed since this FSM's states were all set to 0, so every store the loop would make
  is 0 over 0: the counts, the guard and its error are exactly as before. The patch follows every
  state array through every assembly of the game and is not applied where a use cannot be followed.
- **`playmaker-delayedevents`**: `UpdateDelayedEvents` returns at once when the delayed events and
  both work lists are empty; the original would only have bumped the two private lists' version
  numbers, which nothing reads (the patch checks that nothing but this method and the constructors
  touches those lists).

In Hollow Knight's PlayMaker.dll the first counts at one loop-count write and nine state-array
stores in four methods (constructors, `Reset`, the template copy); Assembly-CSharp only reads state
arrays. The same patches apply to the free corpus's other PlayMaker game (Flowerist's Horror, Unity
6000.4).

**On the handheld** (32-bit, King's Pass, the flat-shader method above: the GPU at 240 MHz 99 - 100
% of every run, UnityMain 95 - 96 % on a CPU; A B A B in one hold, each run from 49 - 50 C, the
original APK against one whose PlayMaker.dll is patched, 2026-10-24):

| run | fps | frames over 25 ms | UnityMain's frame |
|---|---|---|---|
| as it ships | 49.3, 48.9 | 78, 89 | 19.5 ms |
| `playmaker-loopcount` + `playmaker-delayedevents` | 50.5, 50.7 | 63, 47 | 18.9 ms |

**+3.1 %** with the GPU's work left out, 0.6 ms less of the main thread's frame: about what the two
methods cost in the profile (state changes are rare there: `FsmState.OnEnter` is not even 0.05 % of
the samples, so the change counter seldom moves and nearly every reset loop is skipped).

In the game as it is (the same APKs, A B A B from 49 - 50 C, 30 s each, two shots a second apart):

| run | fps | GPU MHz (avg; share at 696) | fps per 100 MHz | UnityMain on a CPU |
|---|---|---|---|---|
| as it ships | 35.3, 33.8 | 665 (68 %), 625 (29 %) | 5.31, 5.41 | 87, 82 % |
| with the optimizations | 35.0, 35.6 | 654 (63 %), 668 (71 %) | 5.35, 5.33 | 84, 86 % |

The GPU holds King's Pass, so the frame rate follows its clock and per MHz nothing moves; the main
thread's 0.6 ms are CPU time the thermal budget can give the GPU (above, "The handheld around the
game"), within these runs' spread. Pictures: of the pixels static in both runs, a run with the
optimizations differs from the first base run on 2.11 % and 1.97 % (99 % of them by 1 - 3 of 255),
the second base run on 2.00 %: the same picture.

The 64-bit build on its Mono route ([mono-arm64.md](mono-arm64.md); the hk64 folder's APK and OBB, the
port's assemblies from `UA_MONO64_MANAGED`, with and without the patched PlayMaker.dll), flat
shaders, A B A B in one hold: **46.3 / 46.3 -> 48.3 / 47.9 fps (+3.9 %)**, UnityMain 95 - 96 % on a CPU
in every run (its frame 20.6 -> 19.8 ms), frames over 25 ms 140 / 158 -> 105 / 115. The IL2CPP build
compiles the patched IL into its code when it is built (`pmu il2cpp --asmpatch`, as the
il2cpp-arm64 route's setup runs asmpatch); Hollow Knight's IL2CPP build was not rebuilt with them
here (about 2 GB of build space and an hour), so the IL2CPP figure is not measured.

Game play with them (the bench's plan: title, the menus, Start Game, the save into King's Pass,
then the Knight walks right into the next screen, jumps, walks back and attacks, six shots): as
before, the tutorial's prompt showing, no exception in the log but the absent store plugins'.

### Where PlayMaker's time goes on the 64-bit build, and `playmaker-delayedquiet` (2026-11-26)

Hollow Knight 64-bit on the RG34XX-SP (muOS), the lockstep record ([lockstep.md](lockstep.md)) replayed with the clock
fixed and no hashing (`UA_LOCKSTEP_HASH=`, `UA_LOCKSTEP_AUDIO=0`, `UA_LOCKSTEP_SETTLE=0`), frame cap off
(`UA_FB_FLIP=mailbox UA_FRAME_RATE=200`), `UA_PROF=500` for 25 s from frame 2000 (King's Pass, about 255 active FSMs),
with `playmaker-loopcount` and `playmaker-delayedevents`: UnityMain 17.0 ms a frame on a CPU (56.6 fps), of it 1.95 ms
under PlayMaker: `PlayMakerFSM.Update` 1.35 ms, `PlayMakerFixedUpdate` 0.43 ms, coroutines and events the rest. About
1.0 - 1.15 ms of it is PlayMaker's own bookkeeping, not actions (all of `FsmState.OnUpdate` with the actions is 0.44 ms),
and it is memory, not instructions: each FSM's `Fsm`, lists and state are cold every frame, and every separate cache
line an FSM's update touches costs about 0.1 ms a frame over all FSMs (`UpdateDelayedEvents`, which returns at once,
spent about 1.1 us a call on its three list reads). So code specialised per FSM (no interpreter dispatch) would gain
little, and `playmaker-idle` gained nothing (its own test reads the same lines and every state); what pays is touching
fewer lines. City of Tears (GPU-bound there, 45.8 fps): 1.46 ms under PlayMaker.

`playmaker-delayedquiet` (asmpatch, opt-in) keeps `UpdateDelayedEvents`' answer in a flag of the `Fsm` itself (rules in
the asmpatch README). A B A B in one hold (the 6000.0 runtime with the cached invoke in all four):

| run | fps | UnityMain on a CPU, ms a frame | under PlayMaker | `UpdateDelayedEvents` self |
|---|---|---|---|---|
| without | 56.6, 56.5 | 16.94, 16.84 | 1.92, 2.00 | 1.5, 1.7 % |
| with | 56.4, 56.3 | 16.54, 16.69 | 1.81, 1.79 | 0.4, 0.4 % |

0.28 ms a frame less on UnityMain (the frame rate in these runs moves within its spread). Lockstep on the record
(`UA_LOCKSTEP_IGNORE=ParticleSystemAutoDestroy,ParticleSystemAutoRecycle,PlayAudioAndRecycle,ObjectPool`): with
against without 5000 of 5000 frames the same, as without against itself.

## Reverse engineering libunity, and what an exact in-memory change can reach

Unity publishes symbol files for its Android players (`pmu player fetch <version> --symbols`:
`Variations/<backend>/Release/Symbols/<abi>/libunity.sym.so`), which name libunity's functions by
`module+offset` in a profile ([pmu-dev profsum](#pmu-dev-profsum)). With them the hot frames above were read
back to the engine code that spends the time, to look for work this platform makes Unity do that a
newer Android device would not and for an exact faster replacement. The finding: the pieces an
in-memory hook can replace *without changing a pixel* are small (about 1 % of UnityMain each), and
the frame the GPU holds does not move. The largest platform cost is the job system's own futex
traffic, 0.8 ms of UnityMain's frame in `FUTEX_WAKE` system calls; an exact hook for it was built and
measured (`UA_FUTEX_SPIN`, [runtime.md](runtime.md)) and did not pay on the four-core handheld, so it
stays an option, off. No decompiled Unity code is kept in this repository; functions are named by
their symbol and described in our own words.

### Where UnityMain's engine time goes (King's Pass, the GPU's work left out)

Read with the flat-shader method ([What limits King's Pass](#what-limits-kings-pass-32-bit-2026-10-23)),
so the GPU clock does not hide a main-thread change, the 32-bit King's Pass frame (47 fps, UnityMain
95 % on a CPU) breaks down inside the engine as (`pmu-dev profsum --exact`, as a call tree from
`PlayerRender` / `ExecutePlayerLoop`, running samples as a share of UnityMain's on-a-CPU time):

- **the job system's scheduling and wake-ups, ~1.3 ms a frame.** `JobQueue::ScheduleGroups` ->
  `ujob_schedule_job_internal` -> `wake_or_exhaust_lane` -> `lane_wake_buddies` ->
  `ujob_lane_t::set_steal_hint_and_wake` -> `UnityClassic::Baselib_SystemFutex_Notify` is 1.0 - 1.1 ms
  of UnityMain alone: a `FUTEX_WAKE` system call each time a job batch is scheduled (culling,
  sprite and particle geometry, the render queue). The three worker threads are mostly idle (a few
  percent of a core each) and spend essentially all of their time asleep in `lane_guts` ->
  `Baselib_SystemFutex_Wait` (in a `prof-all` recording every worker sample was blocked there); each
  batch wakes one. The render thread reaches the same wake when it schedules its geometry jobs.
- **rendering, ~8.6 ms**: `RenderManager::RenderCameras` 6.4, the offscreen (blur) camera 1.8, the
  HUD/IMGUI repaint 0.2. Inside a camera the time is the draw-call build (`ForwardRenderLoopJob`,
  `BatchRenderer::ApplyShaderPass` -> `ShaderLab::Pass::ApplyPass`), the culling-result teardown
  (`RenderNodeQueue::Reset`, a memset of the per-frame node queue), and waits on the geometry jobs
  the camera scheduled (`CompleteFenceInternal` -> `JobQueue::WaitForJobGroupID` -> `ujob_wait_for`,
  which runs a job itself while it waits).
- **scripts, animation, physics, audio** as the area table shows; `MonoBehaviour::CallUpdateMethod`
  calls `MonoBehaviour::IsStateMachineBehaviour` first for every behaviour every frame (0.5 ms,
  through `SerializableManagedRef::GetScriptCache` and a `std::shared_weak_count` lock), and
  `GetCameraTargetRect` asks the display manager for the display's rect on every camera-rect query.

### The job system's futex traffic (`UA_FUTEX_SPIN`, `UA_FUTEX_STATS`)

What the engine does that an Android phone would not is nothing in the arithmetic; it is the round
trips through the kernel. A Baselib worker that runs out of jobs tries ten times to steal one (a few
microseconds, `lane_guts`) and then sleeps in a `FUTEX_WAIT`; here the three workers are so lightly
loaded that they are nearly always asleep, so every batch's wake is a real `FUTEX_WAKE` system call.
(Unity 6000.0 also has a boot option, `job-system-wait-spin-time-ns`, default 20,000: how long a
thread waiting for a job handle spins in `ujob_sleep_state::try_sleep_until_handle_done` before it
sleeps; it applies to the waiting thread, not to the workers' ten tries.)

The engine reaches the kernel futex through one libc import, `syscall`, which the loader resolves
like any other; `runtime/host/futex.c` registers a wrapper for it before the player loads (the
player's own code untouched). `UA_FUTEX_STATS=<s>` counts the waits and wakes per thread.
`UA_FUTEX_SPIN=<us>` makes each `FUTEX_WAIT` watch its word in user space for up to `<us>`
microseconds before it sleeps, and skips a `FUTEX_WAKE` when no thread is asleep in the kernel on
that word; the same spin is given to bionic's `sem_wait` (`runtime/loader/hybris_compat.c`), where
Unity 2017.4's older job queue sleeps (its `PlatformSemaphore` is a POSIX semaphore, bionic's a
futex word).

**Exact by construction.** A futex wait may return early at any time, and every caller re-reads its
own word and loops, so returning from the user-space watch computes nothing different: only the
instant a waiting thread resumes moves (up to `<us>` sooner). A wake is dropped only when there is
provably no kernel waiter: a wait that is about to sleep increments a per-word count, issues a
seq_cst fence and re-reads its word before the system call (returning without entering the kernel if
it already changed); a wake issues a seq_cst fence after the caller's store to the word and then
reads the count. The waiter's word read and the waker's count read are a store-buffering pair that
the two fences forbid both sides of, so a wake is dropped only when the waiter will not sleep.
Operations the skip cannot reason about (bitset waits, PI locks, requeues) turn it off while they
are in the kernel. `runtime/host/test/test_futex.c` and the loader's `test_sem` run a ping-pong and
a producer/consumer semaphore with the spin on and off and assert no wake-up is lost (QEMU cannot
read the timer, so `test_futex` skips there; on the RG34XX-SP it passes with the spin at 0, 20 and
100 us).

**Which versions it covers.** Every Unity Android player imports libc `syscall` and bionic
`sem_post`/`sem_wait` (checked in the players of the handheld benches: 2017.3, 2017.4, 2018.2,
2019.3, 2021.2, 2022.2 and 6000.0, Mono and IL2CPP, armv7 and arm64). The hook sits at that libc/bionic boundary, not inside libunity, so it
needs no Unity symbol and no signature match and cannot mis-target a version it has not seen; on a
kernel or emulator where the ARM generic timer cannot be read from user space (QEMU) it turns
itself off (a probe at start, as `fastclock.c` does) and the calls pass straight through.

**On the handheld (2026-10-23).** King's Pass, 32-bit, the GPU's work left out (flat fragment
shaders, so the GPU idles at 240 MHz in every run: 97 - 100 % of the time; the CPUs at 1512 MHz
throughout), A B A B in one hold, 20 s measured:

| run | fps | frames over 25 ms | Job.Worker 0/1/2 (% of a core, waiting for one) | render thread waiting for a CPU |
|---|---|---|---|---|
| off, `UA_FUTEX_STATS=5` | 48.3 | 97 | 6/12/8 %, 11/8/14 % | 3 % |
| `UA_FUTEX_SPIN=50` (+ stats) | 47.2 | 200 | 13/16/14 %, 13/17/20 % | 9 % |
| off | 48.4 | 120 | 6/12/8 %, 12/7/14 % | 3 % |
| `UA_FUTEX_SPIN=50` | 47.6 | 194 | 13/16/14 %, 14/17/20 % | 10 % |

`UA_FUTEX_STATS` with it off: UnityMain makes about 3,100 `FUTEX_WAKE`s a second (2,500 of them wake
a thread), each 12 - 13 us in the kernel: 37 - 40 ms a second, 0.8 ms of its 21 ms frame, which is
what the profile showed. The render thread makes 1,900 a second (8 - 9 us each), and one worker
wakes the others (1,170 a second, 23 us each). Each worker waits 1,200 - 2,450 times a second and
is asleep 86 - 94 % of the time; its sleeps are spread out: about a third under 50 us, most under
1 ms. The stats themselves cost nothing measurable (48.3 against 48.4).

With `UA_FUTEX_SPIN=50` UnityMain's wake system calls fall to about 2,000 a second (700 - 980 skipped
because the worker was still watching), but each remaining wake takes longer (14 - 30 us: its
target core is busier), so UnityMain's time in wakes does not drop, and each worker spends 56 - 97 ms
a second watching. The four cores are already about 75 % busy (UnityMain, the render thread, FMOD's
mixer at 57 % of a core, Mali's submission thread), so the watching workers take CPU from the render
thread (its wait for a CPU 3 % -> 9 - 10 %) and from Mali's thread (16 % -> 21 - 22 %): **-2 %** and
twice the frames over 25 ms. The sleep histogram says no watch length helps here: one short enough
to cost little catches only the few sleeps under 10 us, and one long enough to catch the 50 us - 1
ms sleeps costs more CPU than the handheld has free. The 12 us each wake costs is spent in the
kernel's wake-up path (Linux 4.9 on the Cortex-A53), which a game process cannot change.
`UA_FUTEX_SPIN` therefore stays an option, off; `UA_FUTEX_STATS`
is the measuring tool. (In the game as it ships the GPU sets the rate, King's Pass at 33 fps warm,
so a main-thread change would not show there either. The 2017.4 `sem_wait` path passes the loader's
tests but has not been benched in a 2017.4 game.)

**In a 2017.4 game on the G350 (Blasphemous, 2026-11-27).** Here the trade is the other way round. UnityMain spent
10 % of its time in `bsem_futex` (bionic `sem_post` waking a sleeping job worker: a third of those inside
`RenderManager::RenderOffscreenCameras`, a tenth of the Director pass), while each of the three workers ran 14 - 19 % of a
core and the render thread 60 %, so the watching has idle cores to spend. A 2.5-minute walk, the steady 220 s
compared, three A/B rounds in alternating order: off 54.45 / 54.40 / 54.35 fps, `UA_FUTEX_SPIN=50` 55.46 / 55.23 /
54.72 (+0.7 fps), 400 54.98 (one round). Blasphemous ships 50 on every device; Enter the Gungeon (2017.4) measured
+0.5 fps with it. On the RG34XX-SP (muOS, H700) the Amanecidas fight, the last 80 s, A B A B: off 52.93 / 52.72, 50 52.99 / 55.12 fps: no cost there. (Blasphemous's "offscreen" cameras are its picture itself: the game camera and the UI camera each draw a 640x360 texture that a third camera puts on the screen.) So: profile first. `bsem_futex` or `syscall` high in UnityMain's self time and idle workers mean
it pays; cores already busy (Hollow Knight above) mean it costs.

### Mono's runtime invoke and thread-local reads (Unity 2017.4, `UA_MONO_INVOKE`, `UA_MONO_TLS`)

Enter the Gungeon's first fight on the RG34XX-SP (the Keep's first enemy room; a fixed floor seed and no
damage to the player, both test-only assembly patches; a scripted route; the mean of the 5 s `[fps]`
windows 44 - 78 s after the route starts; the port's patches and settings: `UA_FUTEX_SPIN=50` and the
templates' four; Knulli with the frame recorder `UA_GL_REC=2`, muOS without it, since without swap it does
not fit; each pair run A B and B A from a cool handheld, 2026-11-08). The main thread is the limit there:
about 22.5 ms on a CPU a frame, waiting on memory (DRAM about 196 ns on both firmwares, so muOS's 1.8 GHz
against Knulli's 1.5 gains little). libunity calls each of the ~1,200 Update/LateUpdate/coroutine steps a
frame through `mono_runtime_invoke`, which takes the domain lock and a hash lookup each time (1.0 ms of the
frame), and every icall wrapper reads its thread's LMF through an unoptimised `mono_get_lmf_addr` and
libhybris's `pthread_getspecific` hook (with `mono_domain_get` and `mono_native_tls_get_value`, about
0.6 ms):

| | Knulli fight fps | muOS fight fps | frames over 33 ms (Knulli / muOS) |
|---|---|---|---|
| neither | 44.44, 44.39 | 45.23, 44.74 | 8, 9 / 6, 12 |
| `UA_MONO_INVOKE` and `UA_MONO_TLS` | 45.96, 45.56 | 45.91, 45.84 | 7, 2 / 9, 12 |

+1.2 - 1.5 fps on Knulli, +0.7 - 1.1 on muOS, the whole route +1.1 - 1.7; the lowest available memory
the same (54 - 58 MB Knulli, 68 - 77 MB muOS); the same four exception lines in every log. The invoke
cache alone gave +0.8 (one order). Both are on by default where libmono matches the checked 2017.4
armeabi-v7a build.

With all of the port's patches and that host (A B order only; the bosses' attack patterns vary from run to
run), fps, p99, frames over 50 ms: the Keep's boss Knulli 48.1 (47.3 ms, 16), muOS 45.6 (47.5 ms, 12); the
Forge's room Knulli 46.2 (32.4 ms, 1), muOS 45.9 (31.8 ms, 1); the High Dragun Knulli 47.0 (65.6 ms, 39), muOS
53.2 (56.6 ms, 30); Bullet Hell's room Knulli 33.7 - 35.0, muOS 34.5 - 34.7. Where Bullet Hell's room spends
UnityMain's ~29 ms (muOS, every Update/LateUpdate and the camera chain's calls timed, instrumented so high):
the game's physics (`PhysicsEngine.LateUpdate`) 5.9 ms with its body sort 1.3, the camera chain 5.4 (the core
sprites' `Camera.Render` 3.3, the background's 0.7, the unoccluded layer's 0.4, the occlusion map 0.3, the
lighting buffer 0.2, blits under 0.1 each), the HUD 1.5 (two managers), 309 sprite animators 1.2, the player 1.8,
the enemies' AI 1.0 + 0.7, the HUD's 246 controls 1.3, pit particles 0.8. No garbage collection in the fight.

The game's physics there, timed loop by loop (`PhysicsEngine.LateUpdate`, muOS): 3.9 ms a frame, of it the first
walk over the bodies 0.95 ms, the movement walk 1.77, the ghost-exception walk 0.27; 1,838 bodies registered,
about 205 active and enabled, about 26 moving. The port's `physics-skip` keeps one bit per list position, set
exactly when the body there is active and enabled (Register, Deregister, the sort and the body's
OnEnable/OnDisable keep it), and three of the walks step from one set bit to the next; their own tests stay,
so a body is processed exactly when it was before and in the same order. Its check build tests every step
against the bodies themselves: Bullet Hell on both handhelds and the Keep's boss, 15.9 million steps over
100 million skipped positions, 0 wrong. (A frame-by-frame rig comparison does not settle a change like this
on a busy floor: two runs of the same build in the emulator part within ~100 frames there, the floor's
asynchronous loads finishing at frames that follow the emulator's speed, even with a fixed game time.)
Then `half-rate`, a change too small to see: the minimap's camera renders every other frame while the map is
the corner minimap (its texture keeps the last one; every frame while the map is open), and the pit
particles are checked against the floor every other frame. A B and B A, Bullet Hell's room:

| | Knulli fps | muOS fps |
|---|---|---|
| the port | 34.01, 34.97 | 35.60, 35.27 |
| + `physics-skip` | 36.14, 36.09 | 36.26, 36.41 |
| + `half-rate` | 36.20, 35.83 (against 35.57, 35.40) | 38.87, 36.99 (against 36.31, 36.56) |

Then `hud-half` (2026-11-10), a change too small to see: dfGUI's managers draw a dirty HUD on even frames only
(a change made on an odd frame shows one frame later; the dirty flag waits for the next even frame, so nothing is
lost; nothing in the game reads the HUD's mesh). The Knulli, Bullet Hell's room, A B and B A: 37.00 -> 40.44 fps
and 35.91 -> 39.81, frames over 33 ms 122 -> 78 and 166 -> 76; muOS 37.00 -> 38.03 and 38.26 -> 38.53. Screenshots of
both builds at the same moment of the route show the same HUD.

Later (2026-11-09) `UA_MONO_TLS` keeps the thread's JIT data and domain in ua_host's own thread-local
variables as well, filled through libmono's `pthread_setspecific` (so no call per icall wrapper at all). At
the port's shipped settings with all its patches, A B and B A: the first fight Knulli 59.29 / 59.34 -> 59.43 /
59.44 fps, muOS 62.90 / 62.86 -> 64.01 / 63.27; Bullet Hell's busiest room (heavy-fight bench) Knulli 34.80 /
33.71 -> 34.81 / 34.99. Two things that did not pay there: Mono's `abcrem` and `sched` optimizations set
before the JIT starts (`mono_set_defaults`): Bullet Hell 35.96 -> 33.83 fps; and a sort walk over only the
bodies registered since the last one (Gungeon's `SortRigidbodies`): 34.71 / 34.71 against 34.71 / 34.54.

The GL thread (`UA_GL_REC=thread`, the render thread's GL calls made on a thread of the host's) in the
same fight, the port's settings otherwise: Knulli 43.51 / 43.33 fps against 44.30 / 44.03 with the frame
recorder (`UA_GL_REC=2`, whose frame graph sinks this game's clear-only passes), lowest available memory
71 - 72 against 52 - 57 MB; muOS 44.20 / 44.44 against 43.94 / 43.93 with neither (memory 61 - 70
against 71 - 77 MB, frames over 50 ms 8 / 7 against 6 / 5). The render thread is not what holds this
game; its port keeps the recorder where there is swap (Knulli) and neither elsewhere.

### Managed code on Unity 2017.x's Mono 2.6: inlining, Mono 5 and native code (Enter the Gungeon, 2026-11-09)

Bullet Hell's busiest room on the RG34XX-SP (Knulli, the port's settings, the heavy-fight bench) at ~33 fps
(`UA_PROF=200`, 20 s): UnityMain is on a CPU 99 % of the time and splits into JIT-compiled methods 41 %, libunity
35 %, ua_host 5 % (three quarters of it the job-wait spin), Mono's trampolines 4 %, libc 4 %, Mono's managed
wrappers 3 % and **libmono's own C code 2.8 %** (`mono_profiler_get_events` 0.3, `mono_runtime_invoke` 0.2,
`mono_runtime_class_init_full` 0.2, the rest thin; no garbage collection in the fight). Unity's 2017.4 ARMv7
libmono is built without optimisation, but a -O2 build of the same runtime would save at most ~1.9 % of the
frame: not built.

**What Mono 2.6's JIT inlines** (its own log, `MONO_VERBOSE_METHOD=<method name>` in the emulated rig:
`INLINE START/END/ABORTED` lines, and the code it emitted as words for `objdump`): leaf methods only, of at
most 20 bytes of IL (`MONO_INLINELIMIT`), without a `throw`, with no call inside that is not inlined too and
with few branches. So in PhysicsEngine.LateUpdate it inlines 48 different callees (getters, setters,
`List<T>.Count`, the Vector2/IntVector2 constructors) and keeps as calls `List<T>[i]` (36 bytes, it throws),
`UnityEngine.Object`'s `if (obj)` and `==` (21 and 61 bytes, branches), `Mathf.Abs`/`Clamp`/`Max`/`Sign`/
`RoundToInt` (they call `Math.*`), `Nullable.Value`, `Transform.position` and `Vector2.zero`.
`MONO_INLINELIMIT=40` adds only more leaves (61 inlined, the method 19.1 -> 20.6 KB; the float rounding at
arguments and results stays as without it) and measured nothing: 34.33 / 34.01 against 34.07 / 35.34 fps.
In the fight those small callees hold about 9 % of UnityMain's samples (`List.get_Item` 2.4, `op_Implicit`
2.1, `op_Equality`/`op_Inequality` 1.3, Mathf/Vector leaves ~1.5).

**asmpatch's `inline`** ([tools/asmpatch/README.md](../tools/asmpatch/README.md#optimizations)) copies them
into the port's listed hot callers (Gungeon: 388 calls in 23 methods, PhysicsEngine.LateUpdate's 129 first).
Exactness, in three steps: the stand-ins of `build.sh test`; a probe of the rounding at call boundaries run on
Mono 2.6 itself in the rig (60 copied calls with float arguments and results, branches, `List.get_Item` in
and out of range, a struct's `this`: the same bits as the calls); and `inline-check` on the handheld, which runs
every copied call's original next to it for a whole bench (84 million comparisons, no mismatch). The first
check build did find a fault: a small callee's `ldloca.s` / `br.s` copied as they were overflow in a large caller
(more than 255 locals, longer branches) and read the wrong local; copied bodies use the long forms. The rig, on
the same game states (Keep route, fixed time step; 67 distinct states identical through frame 541): UnityMain 1 - 3 % fewer instructions. The handheld:

| | runs (fps) | mean |
|---|---|---|
| Bullet Hell busiest, the port's build | 35.00, 34.29, 34.07, 35.34 | 34.68 |
| the same with `inline` | 35.29, 35.76, 35.70 | 35.58 (+2.6 %) |
| the Forge's busiest room | not yet comparable: the bench picked another room in each arm (Forge_Joe_Cool_Room_011, 47.1 fps stock; Forge_Joe_Hot_Fire_002, 41.1 inlined), which depends on timing (a profiled stock run picked Hot_Fire_002 too); to be run with `UA_BENCH_WARP=room:Forge_Joe_Hot_Fire_002` | |

**The .NET 4.x runtime instead** (Unity 2017.4's own MonoBleedingEdge, Mono 5.0, `libmonobdwgc-2.0.so`, the
same libunity): it runs the game (4.x class libraries in `Managed/`, which select nothing but themselves: the
player loads whichever Mono library `lib/` holds), its float32 arithmetic is Mono 2.6's (Unity's build leaves
the `float32` optimisation off, `0x161129ff`; `-O=float32` or `-O=all` would change results), but its class
libraries change the game: `System.Random`'s sequence for a seed (the dungeon generator's `BraveRandom`, loot),
`String.GetHashCode` (a mirrored room seeds `UnityEngine.Random` with its name's hash), the order of equal keys
in sorts (`PhysicsEngine.SortRigidbodies`) and `Hashtable` order. With the first three made Mono 2.6's again, 47
of 47 distinct game states matched through the Keep's generation, and UnityMain's instructions a frame were
the same as Mono 2.6's (+0.5 % in the Keep, +1.5 % fighting). No speed: not pursued.

**Native code for the hot methods** (an IL-to-C translation of a per-game list): hand translations of
PhysicsEngine.LateUpdate's per-body walk and the sprite animator's update, with Mono 2.6's semantics (32-bit
object layouts, null and bounds checks, float64 evaluation rounded at float32 stores, `rem`'s zero check),
compiled with gcc -O2 for ARMv7: 2.4x and 2.0x fewer instructions than Mono 2.6's code on the same inputs (2.8x
with the A53's hardware divide; Mono 2.6 calls a helper for every `/` and `%`). The handheld would see far less:
the main thread waits on memory (DRAM ~195 ns; the misses fall in the engine 54 %, managed code 36 %), and this
game's IL2CPP build, which is exactly a native translation of all of its code, ran 25 % fewer instructions in
the rig but only **+9 % fps** in the same fight (43.2 against 39.9). The generated C would also come from the
game's code, so it could not be shipped: it would be translated and compiled at setup, which needs a C compiler
on the handheld (clang for armhf: 60 - 100 MB). Not pursued: script time on a 1 GB handheld is memory traffic
over many objects, and what lowers it is touching fewer of them (Gungeon's physics-active and sort patches),
plus the small exact codegen wins above.

### A UI drawn again every frame for nothing (dfGUI in Enter the Gungeon, 2026-11-08)

The same fight, per method (a test build timing every Update/LateUpdate with Stopwatch, instrumented, so
the sums run high): the camera chain (`Pixelator.OnRenderImage`) 4.3 ms a frame, the game's physics 2.4,
the HUD's manager 2.3 (its `Render` 2.1, on 93 % of the frames), the 247 HUD controls' Update and LateUpdate
1.5, 351 sprite animators 0.9, the player 1.2. The HUD changes far less often than that: a test build that
prints a stack at every 40th `dfControl.Invalidate`, then one that prints every moved control's name and
position (`OnPositionChanged`), showed what marks it dirty every frame: two controls moving by less than
1e-5 of a unit and back, about twice a frame each: the lines of a hidden credits panel (the panel's layout
writes a position its position round trip reads back one float bit off, and the change re-runs the layout)
and the ammo meter's bottom cap (set by the game's code, then by its own layout). Every frame the whole HUD
was rebuilt to the same mesh.

The port's patch `df-render-skip` (portmaster-gungeon, `patch/Program.cs`) counts a move as a move: when a
manager's only reasons to draw are moves and every control it drew last time has the same
`localToWorldMatrix` (16 floats, exactly) and the manager the same transform, the drawing is left out;
what the drawing makes is the drawn controls' cached render data at their transforms, and that data only
changes through an invalidation that is not a move. A check build of the patch draws anyway where it would
not and compares a hash of what the mesh got (vertices, UVs, colours, triangles, submeshes, materials):
muOS, the whole route: 393 drawings, 5,100 left out, all 5,100 the same. The fight, A B and B A:

| | Knulli fight fps | muOS fight fps | whole route |
|---|---|---|---|
| the port's patches, `UA_MONO_INVOKE`/`UA_MONO_TLS` | 47.04, 46.63 | 46.27, 46.04 | Knulli 49.3, 49.2; muOS 47.6, 47.0 |
| + `df-render-skip` and `df-upload-count` | 49.39, 49.86 | 49.26, 48.70 | Knulli 52.0, 52.0; muOS 50.9, 50.1 |

About +2.4 - 3.2 fps (the main thread about 1.3 ms a frame shorter); the lowest available memory as before.
A UI library that rebuilds its whole mesh on any change (dfGUI, NGUI) is worth this check in any game: a
control that keeps moving by float noise, often a hidden one, costs the full rebuild every frame.

### The game's own options in the same fight (Enter the Gungeon, 2026-11-08)

A test build timing every call in the camera chain found the realtime reflection map (`Pixelator.RenderOptionalMaps`)
at 1.05 ms a frame of the main thread: a whole camera pass of the reflected layer, drawn every frame whether a
reflective floor is on screen or not. The game's Options menu turns Realtime Reflections off whenever Shader
Quality goes to Low, and its reset to defaults on a machine with at most 1536 MB of RAM picks Low lighting, Low
shaders, Low debris and reflections off; the port's setup had written only Low lighting and shaders. Measured
from the port's settings with the HUD patch, A B and B A, the room's content checked on screenshots:

| options file | Knulli fight fps | muOS fight fps |
|---|---|---|
| Low lighting and shaders (the setup's) | 49.57, 49.77 | 48.29, 48.71 |
| + Realtime Reflections off | 53.14, 53.23 | 53.00, 52.39 |
| + Low debris (no shell casings, at most 50 debris pieces, no wall chips from enemy shots) | 54.89 (one order; 53.04 without) | 55.04, 54.57 (52.36, 53.27 without) |

The ports' rule since 2026-11-08 is the game's lowest options with no setup question
([porting.md](porting.md#the-games-own-options-lowest-and-the-games-rules-kept)): Gungeon's port
writes Lighting Low, Shaders Very Low (the Options menu's lowest: one combined post pass instead of
the separate vignette, fade and G-buffer passes, and the camera snapped to the pixel grid), Realtime
Reflections off and Debris Low. Against Low lighting and shaders alone, the same fight (its room
checked on screenshots), A B and B A: Knulli 49.87 / 49.47 -> 58.03 / 58.53 fps; muOS, with the
Wwise fix below, 49.54 / 49.36 -> 59.44 / 59.40, frames over 33 ms 1 / 0, none over 50 ms, the room
entry 52 -> 61 fps.

At the lowest options, what was measured next (Knulli unless said; A B and B A where two numbers):
`UA_FUTEX_SPIN=400` against 50 (the job system's waits watch their word longer, so more wakes go
without a system call; the main thread had ~0.7 ms a frame in futex calls) 58.57 / 58.59 -> 59.07 /
59.07 fps with `UA_FAST_CLOCK=1` in both and 58.41 -> 58.70 without, muOS 59.71 / 60.03 -> 60.64 /
60.16, 1000 us no better than 400 (58.94 / 58.87): the port sets 400 on the H700 only. No gain to
tell apart: `UA_FAST_CLOCK=1` (58.43 -> 58.99, 58.66 -> 58.49), the GL thread against the frame
recorder (57.97 against 58.74), and two more HUD patches (a hidden control's sub-1e-4 moves left out,
which stops the pause menu's credits panel laying its lines out every frame; dfGUI's font walk left
out when no font is dirty): 58.63 / 58.27 against 58.41 / 58.33. The main thread is then about
16.9 ms of the Knulli's frame (Unity's scripts 7 ms, the two camera passes ~3.5, PhysX's step 0.86).

Very Low debris measured 58 fps on both, but it is not the same fight: Very Low also leaves out wall and
surface decorations while the floor is built, which draws the floor's random numbers differently, and the
fixed seed then gave another room content (its screenshots show other decorations and no enemies on screen).
Futex spin 200 us against 50 (`UA_FUTEX_SPIN`, Knulli): 50.04 against 49.70 fps, within the spread. The
game's own physics loops visit all ~855 registered bodies three times a frame, ~600 of them inactive (pooled
projectiles); a fourth loop (trigger exits) touches every body anyway, so skipping inactive ones in the other
three was left unbuilt (estimated under 0.2 ms).

### A UI library's hidden physics bodies (dfGUI in Enter the Gungeon, 2026-11-09)

At the lowest options the Knulli's main thread still spent 0.86 ms a frame in PhysX's step, in a game whose own
physics is managed code (`SpeculativeRigidbody`). A test build counting Unity's bodies every 600 physics steps
found none with `Object.FindObjectsOfType` and 2,100 with `Resources.FindObjectsOfTypeAll`, which also sees hidden
objects: every one kinematic, every one on a dfGUI control, 2,097 - 2,100 of them asleep. `dfControl.OnPositionChanged`
gives a control a hidden Rigidbody (`HideAndDontSave`, kinematic, no gravity, `detectCollisions` off) the first time
it moves after its setup, Unity 4's advice for colliders that move; PhysX 3 (Unity 5 and later) moves a static
collider without a rebuild, and Unity's step visits every body at every fixed step (50 a second here: its body
loop, the sleep checks, kinematic targets, islands).

The port's patch `df-no-body` (portmaster-gungeon, `patch/Program.cs`) leaves the body out; the control's
BoxCollider stays a static collider. Nothing reads those bodies: with detection off they never collide or trigger;
the game's data holds no other Rigidbody, joint or character controller than nine foyer panels saved with this same
body (they keep theirs); dfGUI's hit test is `Collider.Raycast` on each control's own collider, whose pose follows
its transform either way, and dfGUI takes its layer out of every camera's mouse events; iTween's physics moves, the
one code that acts differently on an object with a Rigidbody, are reached only through PlayMaker actions, and none of
the game's 159 FSMs uses one. The rig (the patch and the build without it side by side): body positions identical
over 683 frames. The fight, A B and B A:

| | Knulli fight fps | muOS fight fps |
|---|---|---|
| the port at its lowest options, spin 400 | 58.94, 58.59 | 59.77, 59.67 |
| + `df-no-body` | 59.44, 59.20 | 62.40, 62.17 |

muOS gains more (+2.5 fps) than the Knulli (+0.5 - 0.6). In any game with dfGUI (or another UI library of the
Unity 4 era) count the bodies with `Resources.FindObjectsOfTypeAll(typeof(Rigidbody))`: hidden ones never show in
`FindObjectsOfType` or in the hierarchy.

### How to bench a game's heaviest scenes (Enter the Gungeon, 2026-11-09)

Every fight number above is the Keep's first room: the first floor, a handful of enemies. A game's heaviest
scenes are later floors and bosses, which a scripted walk from the title cannot reach in a repeatable way. The
bench for them is a test build (never shipped) that goes there by the game's own means and puts the player at the
door; the port, its settings and the game's rules are those the player gets.

- **The build.** The setup's own APK (a `tools/port/rehearse.sh` run of the current port: the setup's asmpatch and
  assembly patches, the textures as it converts them) with two test patches on its Assembly-CSharp: the floor seed
  fixed and the player taking no damage (so a fight lasts the measurement), and a small helper written in C#,
  compiled against the game's own assemblies and copied in with Mono.Cecil (type, fields, method bodies; its
  references to the game's types bound to the copy's definitions), called from two places in the game's code.
  Writing the helper in C# instead of emitting IL keeps it readable and lets it use the game's API as the game does.
- **Getting there.** Gungeon's title has Quick Start; the helper replaces the first floor it asks for with the
  bench's (`GameManager.InjectedLevelName`, or `LoadCustomFlowForDebug` for a Boss Rush floor: the High Dragun's is
  one load away), then, 180 frames after the floor shows, puts the player on the floor just inside the chosen room's
  first door (the boss room, or the normal room with the most enemies: the asleep ones it holds and the waves it has
  left, read from the room's own lists, since the room's prototype is let go once the floor is built). The input
  script first walks the player on in, so the room starts as in play: enemies wake, doors seal, a boss's intro runs
  (a warp into the middle of the High Dragun's room never crossed its trigger zone, and the fight never began).
- **The measurement.** Fire held, reload every 2 s, the stick round a small square; the [fps] windows after the
  warp, the first 20 s left out (the walk in, a boss's intro: the Dragun's lasts about 15 s), then 35 s; A B and B A
  as for every other number here; every run from 50 C. A setting with state across launches is reset between runs
  (`UA_JIT_WARM=2`'s list names methods by token: a list from a run of another assembly crashed the next one).
- **The data.** A test folder converted by an older setup is not the port: with Gungeon's readable textures left
  uncompressed (before the setup converted them) Bullet Hell ran out of memory on muOS (47 MB available at the
  floor's load); with the current setup's OBB the lowest was 228 MB.

The four scenes, the port's settings (spin 400, the program cache, the JIT warm-up, the present thread; frame
recorder on the Knulli), fps over the 35 s, p99 and frames over 50 ms:

| scene | Knulli (1.5 GHz) | muOS (1.8 GHz) |
|---|---|---|
| the Keep's boss at the fixed seed (Gatling Gull) | 49.9, 42.9 ms, 12 | 47.7, 44.8 ms, 13 |
| the Forge's busiest room (Forge_Joe_Cool_Room_011) | 40.7, 39.2 ms, 3 | 41.6, 34.8 ms, 1 |
| the High Dragun (Boss Rush, the Forge) | 47.3, 65.6 ms, 35 | 48.6, 65.6 ms, 35 |
| Bullet Hell's busiest room (Hell_Hath_No_Joery_007, 7 enemies and waves) | 24.2 (profiled run) | 24.8, 26.0 |

Bullet Hell's room is the worst by far: UnityMain at 39 ms a frame on muOS, and 2.2 ms of it in one internal call,
`Array.GetLength`, from the goop managers. Each `DeadlyDeadlyGoopManager` walks the chunk flags of the whole floor
every frame (one chunk per 5 x 5 cells: about 4,500 on Bullet Hell's floor) with two `GetLength` calls a chunk in
its loop conditions and index sums; on Mono 2.6 each is a wrapper that saves the frame for the runtime around
libmono's bounds lookup. Two exact patches of the port (portmaster-gungeon `patch/Program.cs`): `goop-dims`, every
`GetLength` in the manager through a two-entry cache of rank-2 arrays and their lengths keyed by the array object
(an array's lengths never change); `goop-scan`, the walk left out while no chunk flag can be set (a field of the
manager turns true wherever a flag can turn true and whenever the walk meets a set flag; the walk starts by
turning it false; with no flag set the walk changes nothing). muOS, Bullet Hell's room, A B and B A:

| | muOS fps | frames over 50 ms |
|---|---|---|
| the port | 24.83, 26.00 | 67, 40 |
| + `goop-dims` | 32.77, 30.50; 32.63, 31.29 | 3, 7; 9, 9 |
| + `goop-scan` | 35.20, 33.90 | 5, 3 |

(each pair one A B and one B A against the row above). The Knulli, the port against both: 22.94 -> 34.07 fps,
frames over 50 ms 128 -> 5; B A 34.06 against 23.43, 7 against 103.

Then the lists. `List<T>.Contains`, `IndexOf` and `Remove` compare through `EqualityComparer<T>.Default`, which
for a `UnityEngine.Object` type calls `Object.Equals(object)` per element (a cast, Unity's `==` on the argument,
then `CompareBaseObjects`, whose answer for two non-null references is `ReferenceEquals`), and Mono's
`Array.IndexOf` adds two bound lookups (internal calls) per call. PoolManager's despawns walk the spawned and
despawned lists of every prefab pool for each bullet: about 1 ms a frame of that room. For a non-null argument
every element's answer is reference equality, so the port's `unity-list-ref` sends the game's 270 such calls to a
helper per type that scans references (the list's own method for a null argument; only for types that neither
override `Equals` nor implement `IEquatable`, nor have a subtype that does). With the goop patches, A B and B A:
muOS 33.00 / 31.81 -> 34.51 / 34.06 fps, Knulli 33.00 / 31.29 -> 33.81 / 32.53; the rig's game state the same over
1,270 frames of the Keep's route (all three patches against the build before them). The same holds in any Unity
2017.4 game on Mono, so it is a candidate for asmpatch.

The other scenes at the port's settings before these patches (fps, p99, frames over 50 ms): muOS the Keep's boss
47.7, 44.8 ms, 13; the Forge's room 41.6, 34.8 ms, 1. Log lines cost little: the game logs "Negative
ActorPathCount!" about 25 times a second in Bullet Hell's room, about 0.02 ms a frame of UnityMain. Next in the
same profile: the game's own physics (`PhysicsEngine.LateUpdate` about 2 ms of its own time with ~1,000 bullets,
the body sort 0.6 ms: `List.Sort` with a delegate whenever a body registers) and the camera chain (3.4 ms).

### A boss's once-a-second search (the High Dragun, Enter the Gungeon, 2026-11-16)

The High Dragun's fight had a stall every second. `DraGunController.Update` looks for the Baby Dragun pet once a
second with `Object.FindObjectOfType<BabyDragunController>()`, and Unity 2017.4 answers that by gathering every
loaded object of the type from all of its objects and sorting them by instance ID: 45 - 60 ms on the RG34XX-SP each
time (a call timer on the game's `FindObjectOfType` calls), about 39 frames over 50 ms in the bench's 35 s. The pet is
rare. The port's `dragun-baby` (exact) counts the `BabyDragunController` objects that have woken (an `Awake` added
to the class adds one, an `OnDestroy` takes it away again) and asks Unity only while the count is above zero; with
none, the answer is null, as Unity's would be: `FindObjectOfType` returns only objects in active GameObjects, each
of which has had its `Awake` (Unity calls it on activation, before anything else in the frame can see the object)
and not yet its `OnDestroy`. The class has no `Awake`, `OnDestroy` or subclass of its own (the patch checks all
three). A check build that asks Unity every time and compares: 60 calls in the fight, 0 wrong. The High Dragun on the Knulli (RG34XX-SP), A B and B A, fps, p99, frames over 50 ms: 47.73 -> 51.19 fps,
76.2 -> 43.4 ms, 40 -> 13; 50.01 -> 51.17 fps, 61.1 -> 39.4 ms, 34 -> 6. The BattleXP G350 (perfmax, ES stopped): 32.94 -> 37.16 fps, 101.8 -> 53.6 ms, 54 -> 26; 34.63 -> 36.76 fps,
87.5 -> 59.9 ms, 50 -> 28. muOS (2026-11-10, one pair): 53.09 -> 53.83 fps, p99 63.0 -> 50.8 ms, frames over 50 ms 38 -> 10.

### The Mines' cart search every 5 s (Enter the Gungeon, 2026-11-28)

The Black Powder Mine's busiest room stalled 200 - 450 ms about every 5 s on both handhelds (BattleXP G350: 21 - 25
frames over 100 ms a minute; muOS: 20 - 23) with no collection and no program link. `UA_STALL_TRACE` showed the game
thread "sleeping" and was no help; `UA_HITCH_TRACE` named it: `RideInCartsBehavior.Update` (enemies that ride carts)
calls `GetAvailableMineCart` every 5 s of game time per enemy (`m_findNewCartTimer = 5`), which is
`RoomHandler.GetComponentsInRoom<MineCartController>()`, which is `Object.FindObjectsOfType<MineCartController>()` and a
room test. Unity 2017.4 answers `FindObjectsOfType` for a script class by collecting every MonoBehaviour of the scene,
sorting them all by instance ID (`std::__introsort_loop<..., CompareInstanceID>`) and keeping the class's
(`MonoScriptManager::FindRuntimeScript` per object): with a floor's thousands of scripts that costs 100 - 300 ms on a
Cortex-A35, whatever the answer (the busiest room had no cart at all).

The port's `cart-list` (gungeonpatch, exact): the carts keep a list (each adds itself first thing in its `Awake` and
takes itself out first thing in its `OnDestroy`; `MineCartController` has no subclass), and `GetAvailableMineCart`
rebuilds `FindObjectsOfType`'s answer from it: the listed carts that are alive and whose GameObject is active in the
hierarchy, in ascending instance ID, then the game's own room test. A check build compares, on every call, the room's
answer and the whole floor's `FindObjectsOfType<MineCartController>()` with the list's, element by element and in
order: 78 calls, 0 differ (the floor's 2 active carts, and 1 listed inactive cart left out as Unity leaves it out).
G350, the Mines' busiest room, warm program cache, A B A B: fps 29.6 / 33.0 / 29.6 / 33.4, p99 151 / 46 / 160 / 46 ms,
frames over 100 ms a minute 22.5 / 0 / 25.5 / 1.3, longest 317 / 85 / 303 / 233 ms; MemAvailable and the pictures
the same. The same pattern (a game singleton's `FindObjectOfType` on a hit, a boss's once-a-second search: the High
Dragun above) is worth looking for in every 2017.x game: a static census of the calls reachable from `Update`, then
`UA_HITCH_TRACE` to see which ones run.

The same frame cost, once a floor: `StickyFrictionManager.Instance` (asked by `HealthHaver.ApplyDamage` on every hit)
calls `FindObjectOfType(typeof(StickyFrictionManager))` while its static is null, i.e. at a floor's first hit, and a
manager is usually alive then (so counting live objects, as dragun-baby does, saves nothing: the port's first version
did that and still asked Unity every time). The port's `sticky-find` answers from the managers' own list instead (an
`Awake` added, `OnDestroy` takes it out): of those alive and active in the hierarchy, the lowest instance ID, which is
what `FindObjectOfType` returns. Check build on muOS: 2 calls with a live manager (the Hollow, Bullet Hell), 0 wrong;
the Hollow's longest frame 151 -> 81 ms.

### dfGUI's per-frame upkeep (Enter the Gungeon, 2026-11-16)

After `hud-half` the HUD still costs every frame: each of its ~246 dfGUI controls has an `Update` and a `LateUpdate`
that Unity calls through its script dispatch (~1.7 us a call on the RG34XX-SP before the method's own work), and the
draw, when it happens, asks the engine the same questions for every drawn control. Five more patches of the port,
pushed together after an A/B of all five (their split is not measured):
- `df-late` (exact): a control's `LateUpdate` only performs its layout when a request is pending (rare); it leaves
  Unity's dispatch, and the controls whose request turns pending are queued and laid out once a frame from the first
  `dfGUIManager.LateUpdate` (a check build that keeps a `LateUpdate` on each control to look for a pending request
  that is not in the queue: CHECK).
- `df-update-half` (a change too small to see): a control's `Update` looks for changes to its own transform; with
  `hud-half` the HUD is drawn on even frames, so the controls now look on even frames too, before that drawing: a
  change made on an odd frame is found one frame later and drawn on the same frame as before.
- `df-update-late` (the same): `dfControl.Update` leaves the dispatch too, called once a frame from the first
  `dfGUIManager.LateUpdate` on dfGUI's own list of enabled controls that have had their `Start` (the six control types
  with an `Update` of their own keep it).
- `df-fields` (exact): `dfReflectionExtensions.GetAllFields(Type)` (every field of a type and its bases, less those
  marked `HideInInspector`, by reflection and LINQ, a new array each call) is computed once per type and kept; every
  caller only reads it (each call's result goes straight into a LINQ call: the patch checks that). Each control
  destroyed in play (the ammo bar's burst, one per shot; the boss bar's sparks) called it from `OnDestroy`. A .NET
  test of both assemblies: the same answers for all 6,420 types.
- `df-draw-compare` (exact): the draw-call test per drawn control skips the texture test where the two materials are
  equal (one live engine object: one main texture; each `mainTexture` read is `Shader.PropertyToID("_MainTex")` and
  `GetTexture`, two internal calls) and answers the shader test at once for one shader object (its test compares
  `Object.name`: two internal calls and two new strings).
Where the HUD's time went with all five (the RG34XX-SP, Bullet Hell's room, every Update/LateUpdate and the HUD's
own calls timed, ms a frame, the timers' own cost included): dfGUIManager.LateUpdate 1.29 (the draw 0.70, on 30 % of
frames; the controls' updates 0.51; the font walk 0.005), GameUIRoot.UpdateScale 0.30 (from Pixelator.CheckSize, every
frame: each HUD controller's sizes set again to the same values), the player's gun panel 0.25 (UpdateGunData) and item
panel 0.13, the three boss bars' LateUpdate 0.12 with no boss. A sixth candidate, the font walk left out while no
font is dirty, measured 0.005 ms: dropped.
Bullet Hell's room (fps, p99, frames over 33 ms), the port before (A) and with the five (B):

| | Knulli (RG34XX-SP) | muOS |
|---|---|---|
| B A | 39.67 (six, with the font walk below), 46.7 ms, 106 against 35.77, 43.9 ms, 190 | 40.09, 37.9 ms, 74 against 40.46, 37.3 ms, 77 |
| A B | 37.10, 42.8 ms, 146 against 39.14, 39.4 ms, 65 | 41.07, 37.9 ms, 72 against 40.31, 38.2 ms, 63 |

The BattleXP G350 (perfmax, ES stopped), A B and B A: 25.46 -> 26.69 and 25.46 -> 26.73 fps, frames over 33 ms 682 -> 631
and 678 -> 634, p99 65.2 -> 60.1 and 61.2 -> 59.4 ms. The Knulli gains 2 - 4 fps and halves its late frames; muOS, at 1.8 GHz against the Knulli's 1.5, does not move (its
frame there waits on something else). Check builds in the Dragun and in Bullet Hell: `df-fields` 5,300 and 5,100
calls, 0 different; `df-draw-compare` 24,000 and 20,000 texture tests, 0 different; `df-late`'s check printed nothing
(it prints every 100 pending layouts: fewer in a fight). A slip worth knowing: inserting several instructions before
`x.Next` with Cecil re-reads `x.Next` after each insert and reverses them; Mono 2.6 then rejects the method at its
first call (`InvalidProgramException`, every frame) while .NET's asmcheck cannot compile it either way (it calls Unity's
internal calls): count the exceptions in a run's log against the base build's.

### A first fight's compiles (Enter the Gungeon, 2026-11-16)

The Keep's boss on a first visit had 13 - 22 frames over 50 ms on the RG34XX-SP (p99 51 - 66 ms). A 500 Hz
`UA_PROF` of the long frames put UnityMain 44 - 46 % inside Mono's JIT, and `UA_JIT_LOG=2` counted about 950
compiles (about 1 s of compiling) after the warp in each heavy fight: the bench warps straight in, so the session's
first fight compiles the game's combat code there (Projectile, Gun, AIActor, debris, colliders), then the boss's own.
`UA_JIT_WARM=2` lists what a session compiled and compiles it ahead at the next launch, and with that list kept the
same fight's p99 went 51.1 -> 40.1 -> 34.8 ms over three runs (frames over 50 ms 13 -> 7 -> 5; muOS 48.0 -> 36.7 ->
36.2 ms). A first visit has no list yet; so the port's setup now writes one (`pmu jitwarm-seed`, from the player's own
assembly, never shipped), and the warm-up compiles on a thread of its own instead of 4 ms slices of UnityMain's
frames (Unity 2017.4's Mono 2.6; [runtime.md](runtime.md), `UA_JIT_WARM`). Which seed: the fight's own compiles
covered by each (of its 912 ms of the game's JIT): every method of the types deriving from BraveBehaviour,
BehaviorBase and Brave.BulletScript.Script (15,232 methods) 617 ms; with every MonoBehaviour (24,537) 757 ms; the
whole assembly (37,450) did not finish compiling ahead before the fight. First visit to the Keep's boss, p99 ms /
frames over 50 ms, both orders:

| | no list | 15,232 (the port's) | 24,537 |
|---|---|---|---|
| RG34XX-SP (Knulli) | 51.6 / 10, 52.2 / 14 | 34.8 / 9, 36.4 / 8 | 41.9 / 10, 41.1 / 11 |
| muOS | 45.9 / 13, 40.4 / 13 | 35.0 / 8, 32.5 / 4 | 33.6 / 6, 36.9 / 9 |
| BattleXP G350 | 88.7 / 36, 111.8 / 36 | 83.4 / 24, 92.8 / 29 | |

The thread compiles about 7,000 of the seed's methods in 11 s on the H700 (the rest the game had compiled already)
and 12,000 in 16.5 s on the G350, all before the first floor; the floor's load takes as long as without; the game
keeps about 10 MB more of compiled code (RSS 624 -> 636 MB on the G350, MemAvailable's lowest 228 -> 216 MB). Static
constructors stay the game's: `UA_JIT_WARM_CHECK=2` logged the same 782 static constructors in the same order in a
cold run and a seeded one, none inside a warm-up compile.

### Three cuts in the picture's own passes (Enter the Gungeon, 2026-11-16)

Pixelator, the game's image effect, renders its passes from `OnRenderImage` every frame. Three exact or
too-small-to-see cuts (portmaster-gungeon patch words):
- `dead-blits` (exact): at Low lighting the light buffers get a black fill that the next draw covers whole: left out.
- `occ-gather` (exact): the occlusion texture (34 x 20 texels, made again when the view crosses a tile) sums a 5 x 5
  neighbourhood of cells per texel, each cell's darkness read through several calls; the sums now read an array of
  the cells copied once per texture (4.1 -> 3.0 ms a call; a check build summed both ways: 120,000 texels, 0 differ).
- `minimap-faded` (too small to see): the corner minimap's camera renders every other frame (`half-rate`) even while
  the minimap is faded out (its quad's `_Fade` at 0, as in a sealed room); now only while it can be seen or is open
  full screen.
Bullet Hell's room, A B and B A, fps / p99 ms / frames over 33 ms: RG34XX-SP (Knulli) 38.79 / 41.1 / 111 -> 41.39 /
37.3 / 58 and 40.06 / 38.0 / 74 -> 41.10 / 40.1 / 60; muOS 41.01 -> 40.79 and 39.16 -> 41.34 (an earlier muOS pair:
40.09 / 38.97 -> 41.77 / 39.99). Screenshots of both builds at the same moments of the route show the same picture
(the minimap faded in the sealed room either way). BattleXP G350 (dArkOS), Bullet Hell A B and B A: 25.93 / 59.1 ms /
71 frames over 50 ms -> 27.46 / 57.0 / 34 and 26.49 / 71.4 / 81 -> 28.41 / 60.3 / 27.

### Mono 2.6's code, all at once (Enter the Gungeon, 2026-11-16)

Four changes to how the game's compiled code runs, each small and spread over every managed frame, measured as a
stack: ua_host's JIT code region (`UA_MONO_CODE`: no long-branch thunks between methods), the CPU's integer divide
(`UA_MONO_DIV`), the dispatch thunk (`UA_MONO_INVOKE`: libunity's calls into scripts in one frame), and asmpatch's
`inline` (the port's list of hot callers gets the small callees Mono 2.6 keeps as calls copied in: `List<T>[i]`,
Unity's null tests, Mathf, Vector2/3). Exactness: asmpatch's `inline-check` ran the copies and the original calls
side by side and compared every result (Knulli 56.0 M + 33.4 M, muOS 53.8 M + 6.2 M, G350 34.8 M compared, 0
differ); the static constructors ran in the same order (791, `UA_JIT_WARM_CHECK=2`); the division hook's unit test
compares it with C's division. Bullet Hell's room, all four against none, A B and B A:

| handheld | without | with | pairs |
|---|---|---|---|
| BattleXP G350 (dArkOS) | 28.97 fps (28.0 - 30.5) | 31.14 (29.6 - 32.8) | 6 + 6 runs, frames over 33 ms 496 -> 392 |
| RG34XX-SP (Knulli) | 40.66 | 42.85 | 4: +0.4, +4.1, +1.7, +2.5 |
| RG34XX-SP (muOS) | 41.40 | 44.40 | 4: +4.7, +2.7, +3.3, +1.3 |

The G350's main thread by module, 100 Hz profiles of one run each: the frame 35.6 -> 31.3 ms; managed code 14.7 ->
12.6, libunity 14.3 -> 12.9 (the invoke path), Mono's runtime 1.4 -> 0.9, anonymous code (thunks) 0.9 -> 0.4. Each
piece alone was inside the noise on the H700 (runtime pieces +2.4 / -1.7 and +1.6 / +0.6; the inliner -1.9 / +1.4 and
+1.0 / +1.9 fps); together they are not.

A second, longer list (15 more callers from a profile of the stack: the depth sort, `b2DynamicTree.Query`'s
`Stack<int>`, `GameManager.Update`, the bullets' updates; 30 callers in all) did not pay on the Knulli: fps against
the first list +0.4, -4.1, -3.4, -0.3 in two orders; UnityMain's managed time inside the run-to-run spread. The port
keeps the first list.

### Pixelator's frame by call site, CPU and GPU (Enter the Gungeon, 2026-11-16)

When a change is worth less than the run-to-run noise of an fps pair (about 1.5 fps on the RG34XX-SP in Bullet
Hell's room), time the code it removes instead. A test-only probe wraps each engine call made from one class
(`Before()` / `After("<caller>@<IL offset>:<callee>")`, a stack of start times so that nested calls time
correctly) and sums calls and ms per call site, every 600 frames. Count UnityMain only: the first version shared
its dictionary with the loading threads and crashed the player at 35 s.

Bullet Hell's room on the RG34XX-SP (Knulli), ms a frame of UnityMain, inclusive:

| Call site in `Pixelator` | ms a frame |
|---|---|
| `RenderGame_Combined` (from `OnRenderImage`) | 4.37 |
| the slave camera, FG layers (core 3, 4: sprites, ~120-150 draws) | 2.54 |
| the slave camera, BG layers (core 1, 2) | 0.66 |
| the slave camera, `Unoccluded` layer (draws nothing in fights) | 0.40 - 0.44 |
| `CheckSize` (mostly `GameUIRoot.UpdateScale`) | 0.18 |
| `RenderGBufferCheap` | 0.16 |
| each `Graphics.Blit` | 0.03 - 0.06 |
| each `RenderTexture.GetTemporary` | 0.02 - 0.04 |
| all `Material.Set*` calls | < 0.05 |

The CPU side of the image effects is the scene's own camera renders; the blits are cheap. The GPU side is the
other way round (`UA_GL_TRACE_GPU=3`, each pass followed by `glFinish`: each includes ~0.3 ms of submission): of
~18-20 ms a frame, the FG scene pass at 480x270 takes 9-10 ms and the one full-screen draw of the vignette, fade
and lighting shader (four textures, a sine and a cosine a pixel) 5.6 ms; the clears 1.1 ms each. So the H700's GPU
is close to a 60 fps frame on its own.

`unoccluded-empty` (portmaster-gungeon, exact): the `Unoccluded` render is left out when `UaHost::LayersInScene`
(runtime.md, `UA_LAYER_QUERY`) says no renderer is on its layer. A check build that rendered anyway and compared
every 30th "empty" answer with the scene's renderers: 0 found where empty (up to 3,600 answers a run, Bullet Hell and
the Keep's boss). By call site: the render's 0.40 ms a frame is gone, the rest of the frame's Pixelator time the
same (0.72 / 0.71 ms outside its camera renders). As fps pairs it is inside the noise (Knulli 40.87 vs 40.43, 39.64
vs 39.31; muOS 44.00 vs 43.34, 42.04 vs 41.10).

### Where a busy 2D frame's draw loop goes (Enter the Gungeon, 2026-11-10)

Bullet Hell's busiest room on the RG34XX-SP (Knulli), the port's settings and patches. UnityMain's native time split
by the sample's own symbol (UA_PROF with the 2017.4.27 libunity symbols; a libc, ua_host or Mono sample counted under
its exact libunity caller), ms a frame of a ~29 ms frame: the draw loop on the main thread (`ForwardShaderRenderLoop`,
`SetShadersMainThread`, `PrepareValueParameters`, ShaderLab sub-program matching, `GfxDeviceClient`) 3.5; the
Update/LateUpdate/coroutine dispatch 2.3; engine calls from scripts 2.0; transforms 1.5; the main thread waiting on
its culling and render-queue jobs 1.4; the render queue (`PrepareMeshRenderNodes`, `ExtractMeshBuffers`, dynamic
batching) 0.8; allocators 0.7; PhysX's step 0.4; culling 0.4. The other three heavy scenes split the same way.

The GL side of the same frames (`UA_GL_REC=census`, then `UA_GL_REC=2 UA_GL_REC_VERBOSE=2@3500` for the frame
graph's passes): about 2,600 GL calls a frame, 162 `glDrawElements` and 128 `glUseProgram` (the program changes on
most draws: sprites of different shaders and atlases interleave in depth order), 68 dynamic-buffer maps (Unity's
dynamic batches), 302 `glUniform4fv`. Eleven passes: the minimap's camera (12 draws, every other frame with the
port's `half-rate`), a clear-only pass of the main camera's source texture (the frame graph sinks it), one blit of
that cleared texture to the window (the last pass covers the window again; the graph cannot prove a draw's
coverage, so it stays: GPU time only), the scene's two cameras into the low-resolution target (116 draws), the
lighting buffer (4 draws), the vignette and fade composite (1), the final target (one blit and the HUD's 8 draws),
the blit to the window. So the main thread spends about 20 us of Unity 2017's loop per draw (SetPass with a program
change, the per-object constants, dynamic batching's vertex copies), and the 3.5 ms is the ~145 draws the picture
needs: drawing in another order to change programs less would change how overlapping transparent sprites mix.

Two cuts that look exact and are not provable: the unoccluded layer's camera (`Pixelator`'s last `Camera.Render`)
draws nothing in these fights, but its CPU cost (~0.3 - 0.4 ms) could only be left out if the layer were known to
be empty beforehand, and objects arrive on that layer from the game's data (prefabs) as well as from code; and
renderers that draw nothing (alpha 0, empty meshes) can only be found per draw.

### UnityMain inside the engine, by caller chain (Enter the Gungeon, 2026-11-13)

The split above by the sample's own symbol, now read by caller chain: `UA_PROF` recordings with only the unwound
(exact) frames (`pmu-dev profsum --exact`, `--callers`, `--within`) and Unity 2017.4.27's symbols, each hot function read
back in the player's libunity.so. Bullet Hell's busiest room, ms a frame (the G350's from gungeon-g350's profile at
the port's settings, scaled to the plain run's 37.6 ms frame):

| bucket | RG34XX-SP (Knulli) | G350 | what it is |
|---|---|---|---|
| draw loop | 3.5 | 5.9 | ~150 draws, a long tail of functions under 0.4 ms each; `GetGfxDevice()` is a `pthread_getspecific` through the PLT on every call (0.25 ms on the G350) |
| behaviour dispatch | 2.3 | 2.8 | `MonoBehaviour::CallUpdateMethod`, `GameObject::IsActive`, `SafeIterator::Next`, the loop: waits on memory (below) |
| engine calls from scripts | 2.0 | 2.6 | each a different engine function; the largest single one is `AddComponent`'s script lookup (below) |
| transforms | 1.5 | 2.3 | `Transform::GetPosition` walks the parent chain on every call (2017.4 keeps no world positions); the matrix inverses |
| job signals and waits | 1.4 | 1.5 | the job queue's semaphores (the G350's kernel gives user space no timer, so ua_host's futex spin is off there and every wake and wait is a system call) |

The same G350 profile three days on (2026-11-16: portmaster-gungeon physics-active with dragun-baby, the HUD upkeep
cuts and the Pixelator cuts, up to 4a7543c; the JIT warm-up thread; 100 Hz `UA_PROF`
in both, ms a frame of UnityMain as recorded, not scaled): the frame 40.3 -> 32.8 ms, plain fps 26.6 -> about 28.3
(the mean of 13 plain Bullet Hell runs of that day, 26.8 - 30.4).

| G350, Bullet Hell's room | 2026-11-13 | 2026-11-16 |
|---|---|---|
| UnityMain's frame (profiled run) | 40.3 | 32.8 |
| managed code (JIT) | 16.0 | 12.7 |
| draw loop on the main thread | 6.3 | 5.4 |
| image effects (`OnRenderImage`: the camera renders inside it) | 5.0 | 4.6 |
| behaviour dispatch | 3.0 | 2.5 |
| engine calls from scripts | 2.8 | 1.7 |
| transforms | 2.4 | 1.8 |
| job signals and waits | 1.6 | 1.7 |
| render queue | 1.3 | 1.0 |
| allocators | 1.2 | 0.8 |
| the GPU's frame (`UA_GL_TRACE_GPU=3`, passes one at a time) | | 13.7 - 15.1 |

The G350's GPU draws the frame in about 14 ms with every pass waited for (the scene 7.1, the vignette 3.4), so its
main thread stays the wall: 60 fps needs UnityMain's 32.8 ms halved, and what is left is spread over many places.

What 2017.4 already does, so there is nothing to gain: every transform setter (`SetPosition`, `SetLocalPosition`,
the rotations, the scale, `SetPositionAndRotation`, `SetLocalEulerAngles`, `SetLocalTRS`) compares the new local value
with the stored one and returns before the change dispatch when they are equal (`hasChanged` is not set either);
engine calls have no thread or serialization checks in the Release player (a null check, the native pointer, the
call); a waiting main thread runs queued jobs itself (`JobQueue::WaitForJobGroup` -> `Exec` / `Steal`), so what it
waits for is a job a worker already took. Small: `DoSendMouseEvents` (0.3 % of UnityMain), `Input.GetAxisRaw` (a
linear walk over every input axis with a hash compare, 0.07 ms a frame).

The cuts, each an opt-in ua_host switch over Unity's own code (runtime.md; rows tie every hook to the bytes it was
read from), each exact by construction:

- **The behaviour loop waits on memory** (`UA_BEH_PREFETCH`). Per behaviour, `CommonUpdate` -> `SafeIterator::Next`
  -> the vtable's `Update` -> `CallUpdateMethod` reads the native object's three or four cache lines (vtable, the
  managed object's handle and the GameObject pointer; the script's method table; the list node; the started byte),
  the GameObject's cached active byte and the managed object's header, and computes nothing: on the in-order
  Cortex-A53 / A35 each first read is a wait for DRAM. ~1,250 behaviours a frame in Bullet Hell (588 Update + 664
  LateUpdate). The hook prefetches, while one behaviour runs, what the next two will read (the node two ahead,
  then its object's lines, then the next one's GameObject and managed object), reading only live list nodes.
- **AddComponent's script lookup** (`UA_SCRIPT_FIND`). `AddComponent<T>()` asks
  `MonoScriptManager::FindRuntimeScript(class)` one to three times; it walks the vector of every MonoScript from
  the start, dereferencing each entry twice through the instance-ID map, until a loaded script of the class. In
  the fights the game adds components while spawning (decals, pooled objects): 0.25 - 0.34 ms a frame on the
  RG34XX-SP, 0.5 - 0.6 on the G350. The hook keeps each class's answer on UnityMain with what it depended on (the
  vector's contents, no MonoScript ended, left the ID map or got a class since) and only for answers whose earlier
  entries are all loaded scripts of other classes; `UA_SCRIPT_FIND=check` compares every kept answer with Unity's
  walk on the handheld.
- **The camera inverses** (`UA_INV_MEMO`, now with 2017.4's `InvertMatrix4x4_Full` and `InvertMatrix4x4_General3D`).
  Scripts' `WorldToScreenPoint` / `ViewportToWorldPoint` invert the same camera matrix each call; both inverses are
  pure functions of their 16 floats, each thread keeps their last results.
- **`Shader.PropertyToID`** (`UA_PROPERTY_ID`): a name's number, once Unity's call gave it, from a table on UnityMain
  instead of Unity's `std::map` of C strings (0.1 ms a frame on the G350).
- **Empty callbacks** (`UA_BEH_EMPTY`): 24 of the game's 752 most-derived update methods are empty (`ret`); a started
  script's call to one is left out once its class is initialized.

Measured (2026-11-16, Bullet Hell's room; `UA_SCRIPT_FIND=1 UA_INV_MEMO=1 UA_PROPERTY_ID=1` against none, the same
ua_host otherwise): a 1 kHz profile pair on the Knulli FindRuntimeScript 0.157 -> 0 ms a frame, the ID-map lookups
0.29 -> 0.15, the inverses 0.157 -> 0.035; `UA_SCRIPT_FIND=check` 5,932 kept answers compared with Unity's walk, 0
wrong. fps, A B then B A: Knulli 39.83 -> 42.34 and 39.96 -> 39.66, muOS 39.80 -> 43.57 and 40.26 -> 40.03: inside
the run-to-run noise in one order. `UA_BEH_PREFETCH` showed nothing in the profile and `UA_BEH_EMPTY` leaves out one
call a frame here. All stay opt-in; the G350 (main-thread bound, 1.4x the Knulli's engine time) decides the port.
The G350, six pairs in both orders (on minus off): +0.3, -1.0, +2.1, +3.3, +1.3, -0.8 fps (mean +0.9, about 1.6 fps
apart run to run): not shown in fps. Measured as CPU time instead (100 Hz UnityMain profiles, two runs each, the Mono stack on): libunity 13.9 -> 13.0 ms a frame, engine calls from scripts 2.15 -> 1.62, transforms 2.08 -> 1.69; `UA_SCRIPT_FIND=check` on the G350 5,804 kept answers, 0 wrong. Enter the Gungeon's port turns the three on (port.env).

### The game's thread waiting for the Wwise player's mix (Enter the Gungeon on muOS, 2026-11-08)

muOS had 3 - 8 frames over 50 ms in the fight where the Knulli had none. A 40 s profile of the frames
over 50 ms (`UA_PROF=200`, `--slow 50`): UnityMain blocked most of them, 69 % of its blocked samples
in a futex inside the Wwise player's `RenderAudio` (the integration calls it once a frame), which
took the player's lock while the output's thread held it for a whole mix (decoding the voices; on
muOS without swap a bank page read back from the card), the rest page faults. RenderAudio now only
tries the lock (a mix in progress means an output reads the mix: there is nothing for it to do), and
nothing the game posts goes through it (events are queued for the next block either way). muOS fight,
A B and B A: frames over 50 ms 0 / 0 against 7 / 6, over 33 ms 2 / 3 against 12 / 10, p99 27.3 / 27.0
against 36.6 / 35.9 ms, 49.2 / 49.1 against 48.4 / 48.9 fps; the room entry 9 - 10 frames over 50 ms
against 22 - 23; the same sound (346 / 352 events, 292 / 298 voices over the route).

### Legacy graphics jobs on OpenGL ES (`UA_GFX_JOBS`)

`AdjustThreadingModeForAPI(mode, renderer, flags)` (6000.0 and later) maps every graphics-jobs mode
(3 ClientWorkerJobs, 4 ClientWorkerNativeJobs, 5 DirectNativeJobs, 6 SplitJobs) to 2 (a plain
render thread) for renderer 11, OpenGL ES 3.x, and only there: OpenGL Core keeps ClientWorkerJobs.
That mode needs no second GL context: `GfxDeviceClient::ExecuteAsync` gives each job a deferred
client device from a pool, the job records into it, and the main command stream carries a command
that makes the render thread play that buffer back. `-force-gfx-jobs legacy` selects mode 3
(`CalculateGfxDeviceThreadingMode`); `UA_GFX_JOBS=legacy` hooks the adjustment (runtime.md) so the
mode stays. In Threaded mode the same `ForwardRenderLoopJob` runs once, on UnityMain, over the
whole render queue (1.9 ms of the main camera, 0.3 ms of the offscreen one in the flat profile
above); with jobs it runs on the workers over the job count's share each. Unity 2021.2 and 2022.2
players have no such function (the check is inlined into `CreateGfxDevice`, and their
`ExecuteAsync` has no ClientWorkerJobs path left), and the 2017.x Android players have no client
`ExecuteAsync`: White Mirror, The Third Eye and Arthur's Nightmare cannot use it.

On the handheld (32-bit King's Pass, flat fragment shaders, the GPU at 240 MHz in every run, each
run from 48 C, one hold, 2026-10-24):

| run | fps | UnityMain on a CPU | render thread | job workers (on a CPU / waiting for one) |
|---|---|---|---|---|
| jobs | 54.2 | 92 % | 68 % | 10 - 19 % / 15 - 30 % |
| as it is | 49.3 | 95 % | 60 % | 7 - 13 % / 8 - 15 % |
| jobs | 54.0 | | | |

(+10 %; a second base run was disturbed by another process on the handheld, 42.3 fps with an
`md5sum` and the exFAT daemon at 15 % of a core each, and is not counted.) The game ran through the
menus, the save load and King's Pass with the hook in every run. Not measured yet: the game with
its own shaders (GPU-bound: the extra worker CPU time takes from the power budget the GPU's clock
shares), the picture (static-frame shots against the plain render thread: a job boundary can split
a sprite batch, which could draw a single sprite with its own matrix instead of CPU-transformed
vertices), the 64-bit build, the URP path (Phasing Gun, 6000.6), a long play. Until then it stays
an option, off.

### What a room's scenery costs (Hollow Knight's Greenpath on the G350, 2026-11-12)

The G350 (RK3326: four Cortex-A35, Mali-G31) walks Greenpath at 33.7 fps warm (the clock between
1008 and 1512 MHz at 76 - 80 C) and at 41.7 from a cool start, with the release's settings. A 40 s
`UA_PROF=100` recording of five threads, read by each thread's own CPU time (`user` + `kernel` in
its schedstat line; the `R` state's share also counts the time a thread waits for a core, and here
that is a lot: the threads are runnable for 3.7 cores' worth and run for 3.07):

| thread | CPU time of the 40 s | a frame | what it does |
|---|---|---|---|
| UnityMain | 34.5 s (86 %) | 25.6 ms | by area below |
| Job.Worker_0 (a 1 GB handheld has one worker) | 22.1 s (55 %) | 16.4 ms | 61 % `ForwardRenderLoopJob` (the sorting, `BatchRenderer::ApplyShaderPass` 22 %, sprite batching, the writes to the render thread's command stream), 20 % futex calls |
| UnityGfxDeviceW (Unity's render thread) | 24.1 s (60 %) | 17.9 ms | libunity 60 % (`GfxDeviceWorker::RunCommand`, `TransformVerticesInnerLoop`, the GLES state appliers), libc 28 %, ua_host 13 % |
| ua_glthread (ua_host's GL thread) | 26.7 s (67 %) | 19.8 ms | Mali's driver 66 %, libc 21 % (copies), ua_host 14 %; 1.9 s of it in the kernel |
| FMOD's mixer | 15.5 s (39 %) | (per second, not per frame) | Vorbis decoding 47 % |

With Mali's own threads and the kernel the four cores are full: every thread waits for a core part
of the time, so a frame is as long as the work, not as long as its slowest thread.

UnityMain's 25.6 ms by area (`pmu-dev profsum --areas`, ms a frame of the 29.6 ms frame):

| area | ms | area | ms |
|---|---|---|---|
| render: cameras (sorting, batching, draw calls) | 5.14 | particles | 0.96 |
| scripts: Update | 3.95 | scripts: coroutines, Invoke | 0.76 |
| not attributed (the unwind stopped) | 2.83 | scripts: OnGUI | 0.70 |
| animation | 2.25 | audio (FMOD update) | 0.65 |
| physics: 2D step | 1.93 | transforms, renderer bounds | 0.64 |
| other player loop | 1.68 | render: other | 0.60 |
| render: image effects | 1.36 | scripts: FixedUpdate | 0.54 |
| wait: job threads | 1.33 | wait: the previous frame presented | 0.40 |
| render: culling | 1.32 | scripts: LateUpdate | 0.39 |
| render: offscreen cameras | 1.19 | UI canvases | 0.32 |

(Across those areas: the job system 6.35 ms, of which UnityMain running the render loop's jobs
itself beside its one worker; managed code 3.30; Mono's runtime 2.56; futex calls 1.77.) Drawing is
9.6 ms of UnityMain (the five `render:` rows), about 12 ms of the worker, and all of the render
thread and of the GL thread: about 60 of the frame's 80 ms of CPU time outside the mixer. What
UnityMain does besides drawing is about 16 ms a frame warm, about 13 ms at the cool clock.

So 60 fps there needs two things at once: UnityMain under 16.7 ms a frame, which at the warm clock
its work besides drawing alone fills, and the four threads' sum under about 55 ms (four cores for
16.7 ms, less the mixer's 6.5 ms and Mali's threads and the kernel), against 80 ms now. No exact
hook gives that (the rows of [What did not pay](#what-did-not-pay-or-is-not-exact) are each within
a few percent). The only lever of that size is drawing less: fewer renderers, i.e. a picture the
game's own lowest options do not offer, which is the port owner's decision and not a default.

`UA_DUMP_OFF_Z=<near>,<far>[,go]` (runtime.md) measures it: the scene's own renderers outside a
band of world depth are turned off, nothing else changes (the game's objects, scripts and
colliders stay; with `,go` the objects are made inactive, to see what their scripts, Animators and
particle systems add). Hollow Knight plays at z 0; Greenpath's bench room has 833 renderers of
its own on the layers only the main camera draws: 226 nearer than z -1 (the black foreground
shapes, which also hide secret rooms: gameplay), 418 in the play plane's band -1 .. 3, 189 behind
z 3 (the background: the waterfalls, the far foliage, the backdrop), 92 of them behind z 10.

In the instruction-counting rig (qemu-arm with the per-thread plugin, Mesa's llvmpipe, 600x400,
the walk's bench stop, frames from 420 to 720 s; million instructions a frame; three job workers,
Unity's default there, where the G350 runs one):

| run | renderers off | UnityMain (median) | render thread | job workers (sum) | llvmpipe's threads |
|---|---|---|---|---|---|
| as it is | 0 | 7.7 | 24.2 | 5.0 | 1839 |
| `-100,3`: the background | 189 | 7.3 | 14.0 | 4.1 | 1018 |
| `-100,3,go`: the same, objects inactive | 189 | 7.3 | 13.6 | 3.7 | 999 |
| `-1,10`: the foreground and the far background | 318 | 7.5 | 14.8 | 3.7 | 1046 |
| `-1,3`: everything but the play plane | 415 | (not marked) | 12.5 | 3.6 | 1022 |

The background alone is nearly the whole of it: Unity's render thread -42 % (in the rig that
thread also runs Mesa's vertex stage and binning, so part of that is the software renderer's, not
Unity's), the workers -18 %, the fill -45 % (llvmpipe's threads: the pixels, which on the handheld
are the GPU's), UnityMain -5 %. Making the objects inactive adds almost nothing: the background is
still art, not scripts. Taking the foreground too adds little, and it is the part a port could not
take. What the rig cannot say is what this is in frames a second on the handheld: its instruction
counts understate work that waits for memory on the A35, its three workers keep the render loop's
jobs off UnityMain (on the G350 UnityMain runs a good part of them), and a traced frame there lasts
2 to 4 s, so time-driven work (the mixer, coroutines on timers) is overweighted. The switch's own
search is a hitch (about 250 million instructions, some 30 frames' worth of UnityMain, every 60 s):
a port that shipped such a cut would do it once, when a scene has loaded.

The same with one job worker (`-job-worker-count 1`, as a 1 GB handheld runs), with a traced frame
(`UA_GL_TRACE`) for the draw calls; every frame has 12 passes (the main scene's pass into 720x450,
five bloom passes at 180x112, the darkness and HUD passes):

| run | renderers off | UnityMain (median) | render thread | the worker | llvmpipe's threads | a frame's draws | vertices | program switches |
|---|---|---|---|---|---|---|---|---|
| as it is | 0 | 9.4 | 21.8 | 4.0 | 1807 | 162 | 17730 | 88 |
| `-100,10`: the far background | 92 | 9.3 | 16.0 | 3.2 | 1115 | 121 | 13180 | 66 |
| `-100,3`: the background | 189 | 8.9 | 13.7 | 3.1 | 1038 | 113 | 10020 | 62 |
| `-1,3`: everything but the play plane | 415 | 8.8 | 11.8 | 2.7 | 944 | 101 | 8375 | 56 |

With one worker UnityMain runs more of the render loop itself (9.4 against 7.7), and the background
is still only 5 % of it; it is 37 % of the render thread, 22 % of the worker, 30 % of the draw calls
and 43 % of the vertices. The 92 renderers behind z 10 are 41 of the 49 draws: mostly large particle
systems and fog sheets (`UA_DUMP_RENDERERS`: `Fungus_Steam` at z 11.9, 59 x 54 units; `far BG` at
z 12.8; `green_fog` sprites at z 13.6, 82 units wide), each a draw of its own with blending, which
is also why the fill falls by 38 % with them alone. Applied to the G350's measured thread times
(render thread and GL thread by the render thread's share, the worker by its own, UnityMain by its
own), the background not drawn would take the frame's thread time from about 91 ms to about 75 ms
and UnityMain from 25.6 to about 23.5 ms: somewhere between +5 % and +25 % in frames a second, the
mid-30s to the low 40s warm. Not 60.

The form of this cut that a port can ship is the hk-blur word `hide`
([tools/asmpatch](../tools/asmpatch/README.md)): `ASMPATCH_HK_BLUR=off,hide` stops the scene camera
at the room's closest blur plane, as the game's own `UpdateCameraClipPlanes` does while its blur is
on, and draws nothing behind it (the camera's clear colour shows there). No object is searched for
or switched off, so there is no hitch and nothing a script could miss. The same room, one worker,
on an install updated to the patch's second stage:

| run | scene camera's planes | UnityMain (median) | render thread | the worker | llvmpipe's threads | a frame's draws | vertices | program switches |
|---|---|---|---|---|---|---|---|---|
| `off` | 10 - 1000 | 9.5 | 22.1 | 4.0 | 1832 | 162 | 17650 | 87 |
| `off,hide` | 10 - 54.9 | 9.2 | 18.3 | 3.5 | 1307 | 131 | 15700 | 69 |

That is 31 draws (19 %), 17 % of the render thread, 12 % of the worker, 29 % of the fill and 3 % of
UnityMain: about half of what the `-100,3` switch takes, because the game puts this room's blur
plane far back (the camera is at z -38.1, so the plane is near z 16.8) and much of what reads as
background (the fog sheets and steam between z 3 and z 14) is in front of it and still drawn. What
goes is the painted far wall, its waterfalls and the far hanging vines: the fog and the light
shafts then stand before black. A cut at the blur plane is the one the game defines itself; a
deeper one (everything behind z 3) needs a plane the port invents, and takes more of the picture.

On the RG34XX-SP (Knulli, the release's 1 GB settings, Greenpath's bench walk, A B A B, 2026-11-12):
`off` 53.1 / 53.1 fps walking (54.0 / 53.6 steady), `off,hide` 55.9 / 55.8 (55.4 / 56.4): +5 %, the
same in both pairs; memory the same (the objects stay loaded).
On the G350 (dArkOS, the same settings, the walk in two holds, the second in reverse order; the
handheld at about 78 C and its clock down to 1140 - 1240 MHz in every run): `off` 32.8 / 31.8 fps
walking (33.7 / 32.3 steady), `off,hide` 35.3 / 35.0 (35.6 / 35.4): +8 to +10 %, at a slightly lower
clock. In the same holds the textures in 6x6 blocks against 4x4 (porting.md, Small handhelds):
33.3 / 32.0 fps with 4x4, the same within the clock's spread, and 32 MB more memory free (254 ->
288 MB at the lowest; the G350 has no swap). A long way from 60: the room's other work stays.

For the handheld: `UA_DUMP_OFF_Z=-100,3` and `ASMPATCH_HK_BLUR=off,hide` against the release's
settings in one hold, each run from a cool start (the clock's fall decides as much as the work:
41.7 against 33.7 fps).

### A long session's memory (Hollow Knight, 2026-11-12)

A tester's RG34XX-SP (Knulli) got laggy after 15 - 20 minutes of play. Long runs with the release's settings, silent,
`UA_FPS=10` (a line every 10 s: fps, Mono's heap, the resident size), profrun's `mem.log` (MemAvailable, swap, rss every
2 s) and `freq.log` (clocks, temperatures), EmulationStation's resident size held by a stand-in process during the run
(a player's launch keeps ES in memory: 154 MB on the Knulli, 67 - 126 on the G350).

**One room, 27 minutes** (Crossroads, walking, attacking and jumping): the RG34XX-SP held 59.6 fps throughout, the game
at 565 MB from minute 4 on, no swap; the G350 fell from 49.8 to 46 fps as it warmed (CPU 1294 -> 1032 MHz at 81 C), the
game at 580 MB. Nothing grows in one room. Hollow Knight keeps Unity's collector off while it plays (its `GCManager`
collects only past clamp(0.121 x RAM, 384, 1024) MB of heap and at every scene load), so `UA_GC_BUDGET`'s collections
come every 6.5 - 8 minutes in one room: 467 - 494 ms frozen on the RG34XX-SP, 610 - 672 on the G350.

**Rooms** (a test aid sent the game from room to room as its doors do, `GameManager.BeginSceneTransition`, 12 s in each:
King's Pass, Dirtmouth, 30 rooms of the Crossroads, 14 of Greenpath; the Knight standing, no deaths): what each room
loads stays. The game unloads unused assets at a room change only after a death, a dream gate or a boss sequence, or
when Unity's own memory passes 2.1 - 2.5 GB, which a 1 GB handheld never reaches. Over the 46 rooms (RG34XX-SP / G350):
the textures Unity holds 375 -> 726 (97 -> 141 M texels), materials 259 -> 2,228, sound clips 277 -> 589
(1,166 -> 3,532 s), Unity's own memory 168 -> 224 MB, the game 531 -> 630 MB / 550 -> 641 MB, MemAvailable down by
122 / 124 MB (to 93 MB on the Knulli: still no swapping, file pages refaulted 75 MB over the run). About 2 - 3 MB a room
change, more where an area begins: a session that explores without dying runs the memory down. asmpatch's
`hk-unload` (`ASMPATCH_HK_UNLOAD=<MB>`, tools/asmpatch/README.md) unloads at a room change while MemAvailable is under that:
at every room change (a limit above what is available) the textures stayed at 313 - 341, materials ~260, clips
263 - 316, the game 548 - 597 MB on the G350 and 574 MB on the Knulli, and each room change took about 1 s longer
(a room every 16.0 -> 17.0 s on the G350, 15.0 -> 16.0 on the Knulli; loads over 300 ms 957 -> 1,713 and 703 -> 1,170 ms median). With a limit,
it unloads only when the memory is short: Hollow Knight's port sets 150 MB on every handheld (2026-11-14). The same tour on the
Knulli with it: 5 of 54 room changes unloaded (at 144 - 149 MB available; those loads 1.1 - 3.9 s of long frames
against a median of 0.73 s), MemAvailable stayed at 143 - 155 MB (93 without), the game ~600 MB instead of 630, the frame
rate minute by minute the same; a City of Tears walk with ~330 MB free never unloaded. (Since 2026-11-13 the port also gives back the other languages' text,
`UA_UNLOAD_ASSETS`: another 113 MB in City of Tears.)

**Unity's incremental collector** (`MONO_GC_PARAMS=incremental=<n>`, what `boot.config`'s `gc-max-time-slice=<n>` starts
Mono with; runtime.md), RG34XX-SP, City of Tears, release settings of 2026-11-13, each run from a cool start:

| | the game's collector off (as released) | incremental, 3 ms |
|---|---|---|
| 17 minutes in one room | 56.6 fps; three collections, 465 - 475 ms each; longest frames 509 / 494 / 489 ms; 15 frames over 33 ms | 55.2 fps; collections every ~2.5 min ending in 52 - 64 ms stops; no frame over 68 ms; 24 over 33 ms |
| Mono's heap, peak | 128 MB | 96 MB |
| the game, peak | 558 MB | 531 MB |
| lowest MemAvailable | 363 MB | 397 MB |
| 150 s runs (A B, B A, then 1 ms against the game's) | 56.7, 57.1, 57.6 fps | 55.0, 55.0; 1 ms 55.9 |
| a scene load (the first, the save's) | 6.1, 4.7 s | 6.8, 5.4 s |

The memory and the freezes go, about 3 % of the frame rate and 0.7 s of each load come instead, whatever the slice (the
write barriers in every compiled method). G350, one room 17 minutes: 63 - 87 ms stops instead of 610 - 672, heap 96 MB
instead of 128, 45.3 against 47.5 fps. Not a default for Hollow Knight while the frame rate is the limit.

### What did not pay, or is not exact

| change (how it would hook) | result |
|---|---|
| Unity's jobs on the main thread (`UA_UNITY_ARGS='-job-worker-count 0'`; Hollow Knight, release 2026.11.09.3 settings, Greenpath walk, 2026-11-09) | RG34XX-SP 51.9 -> 42.3 fps (one worker stays: 1); G350 33.3 -> 33.0 (its limit is the GL thread) |
| Mono's JIT with SSA, bounds-check removal and instruction scheduling (`UA_MONO_OPTIONS=-O=ssa,abcrem,sched`; same runs) | RG34XX-SP 51.2 against 51.9 / 51.2 (no change); G350 33.2 against 33.3 |
| The G350's GL thread in the kernel (`UA_IOCTL_STATS=1`, Greenpath, 2026-11-09): what Mali's `ioctl`s cost | job submits (`0x40108002`) 41 - 44 ms a second (~95 us each, ~14 a frame), memory syncs (`0x4020800f`) 24 - 26 ms (~1 us each, ~73 a frame), memory queries (`0xc0108006`) 7 - 8 ms: 7.5 % of the thread. The rest of its 27 - 29 ms a frame is the driver's own work in user space (draws ~70 us each against ~22 us on the H700): no `ioctl` to save |
| The G350's four cores in Hollow Knight's Greenpath, warm (`UA_PROF=100` on UnityMain, the render thread, the GL thread, the job worker and FMOD's mixer; release settings, 33.7 fps, 2026-11-12): where 60 fps would have to come from | the four cores are full: UnityMain is runnable 94 % of the time, Unity's render thread 83 %, the GL thread 80 %, the one job worker 81 %, FMOD's mixer 34 % (3.7 cores' worth; their own CPU time is 3.07 cores, the rest of that is waiting for a core: [what a room's scenery costs](#what-a-rooms-scenery-costs-hollow-knights-greenpath-on-the-g350-2026-11-12) has the frame by thread and area). UnityMain by module: libunity 65 %, the game's scripts 12 %, libc 12 %, Mono 9 %; 6.4 % is libc `syscall`, all of it futex calls: waking the worker for each batch of jobs (`ujob_lane_t::set_steal_hint_and_wake`), waiting for the present and for job groups. The mixer: 47 % Vorbis decoding (FMOD's Tremor: the music's layers and the area's loops), 18 % the AudioMixer's faders, 10 % its SFX reverb, 6 % a flange; the decoding (16 % of a core) does not shrink with the output rate (`UA_AUDIO_RATE` 24000 -> 16000: no gain). The same walk from a cool start, the clock at its highest, gives 41.7 fps: 60 would need about 40 % of every thread's work gone, which no hook of this kind gives |
| Boehm's unmapping (`GC_FORCE_UNMAP_ON_GCOLLECT=1 GC_UNMAP_THRESHOLD=1`: Unity's Mono, `libmonobdwgc`, 32- and 64-bit, reads both; seen in another Hollow Knight port's launcher; Hollow Knight, RG34XX-SP, City of Tears, 2026-11-12) | the game 588 -> 587 MB, 51.3 -> 51.6 fps: nothing. Hollow Knight keeps the collector off while it plays; the two collections of a run are `UA_GC_BUDGET`'s, both while the room loads (234 and 375 ms), and the heap then stays at 112 MB with about 59 MB in use: its free space is not in whole free blocks that Boehm could hand back |
| `UA_FUTEX_SPIN=50`: workers watch their futex word 50 us before sleeping, wakes with nobody asleep skipped (the libc `syscall` import; exact) | 47.2 / 47.6 fps against 48.3 / 48.4 with the GPU's work left out (-2 %), frames over 25 ms doubled: the watching takes CPU from the render thread and Mali's thread (above). Option, off |
| `InvertMatrix4x4_Full` (self time ~1 % of UnityMain; called per camera from `Camera::ExtractCameraRenderingParams`, image-effect blits, `ScreenPointToRay`) replaced by a NEON inverse, or memoized (it reads only its 16 input floats and writes only its output, no globals or calls) | a rewritten 4x4 inverse reassociates the arithmetic, so it is not bit-identical and cannot be a default (the exactness rule forbids it); a last-inputs memo would be exact but the function is small next to the wake traffic |
| `ShaderVariantAnalytics::...::SumUpVariants*` (editor telemetry summed per draw inside `ShaderLab::Pass::ApplyPass`, ~0.4 % of UnityMain and of the render thread) | computes an internal analytics counter the game never reads; could be no-op'd, but the saving is below the run-to-run noise |
| Holding a repeated engine getter's answer in a local (`transform.position`, `.transform`, `.sharedMaterial` read twice from the same receiver with nothing between that could change it; Enter the Gungeon, 2026-11-10) | a Cecil scan of the game's assembly (a parameterless `UnityEngine` getter called twice on the same `this.field`, local or argument, with no call, no store to the receiver and no branch target between) finds 166 pairs, nearly all in Start, teleports and menus; the ones in per-frame code (the guns' aim and sprite flip, the player's input, the camera's offset, the occlusion update, the sprite Z-depth upkeep) are a few dozen calls a frame, under ~0.05 ms. The engine calls the game's frame spends are one call per object inside its logic, not repeats. A general pass could still do it, but per game it does not pay |
| The game's body sort by a 3-bit key (Enter the Gungeon's `SortRigidbodies`: `List.Sort` with a delegate that reads `CanCarry`, `CanPush` and `CanBePushed` of both bodies, replaced by Mono 2.6's own quicksort over a key per body and a table of the comparison's 64 answers read off its IL: the same comparisons, swaps and order; portmaster-gungeon's `physics-sortkey`, 2026-11-10) | exact: a check build sorted both ways in Bullet Hell's room, 0 of 552,684 positions different; on the Mac 3,360 random lists came out as Mono's own sort with the game's comparison. RG34XX-SP (Knulli), Bullet Hell's room: 40.46; 40.73 against 39.10; 38.13 against 41.17 fps (A B, B A): inside the run-to-run noise of about 1.5 fps. With `physics-sorthash` the sort runs only after a body's flags change, about 0.3 ms a frame there. BattleXP G350 (a check build: 300 sorts, 552,697 bodies, 0 differ): 27.76 vs 27.60, 30.37 vs 28.24, 27.66 vs 28.80 (off / on): noise too. Not shipped. On the 64-bit Mono route it is not even exact: `mono64_classlibs` puts Mono 4.x's class libraries in place of the game's 2.0 ones, and their `List.Sort` is another algorithm (introsort), so the 2.6 quicksort orders equal bodies differently (muOS check build, 2026-12-01: 400 sorts, 691,597 of 773,467 positions differ). An exact rewrite has to copy the sort of the class libraries the port ships |
| A sprite's three reads once per vertex read once per call (Enter the Gungeon's `tk2dBaseSprite.SetPositions`: `transform.rotation`, `lossyScale` and `IsPerpendicular`, whose getter calls `renderer.sharedMaterial`, read in the loop over the sprite's 4 vertices; nothing in the loop can change them; `perp-hoist`, 2026-11-16) | exact: a check build read them again after the loop, 20,000 calls 0 differ (Bullet Hell, Keep boss). A census of engine calls by call site (each call timed, UnityMain only) had blamed the getter: ~450 `sharedMaterial` calls a frame in Bullet Hell's room; but only ~26 of them a frame come from `SetPositions`, the rest from the depth sort of attached sprites (`UpdateZDepthInternal`, ~640 transform reads and writes a frame), whose reads cannot be moved: the child's update between them may rebuild sprites. RG34XX-SP (Knulli) 40.57 -> 42.39, muOS 42.83 vs 42.33 fps: noise. Not shipped |
| An attached sprite's position read once instead of three times (Enter the Gungeon's `tk2dBaseSprite.UpdateZDepthAttached`: `m_transform.position` for its y twice and again in `UpdateZDepthInternal` for its z, nothing between that could move it; `zdepth-pos`, 2026-11-16) | exact: a check build read it again in the twin and compared, 150,000 - 700,000 calls a run, 0 differ (Bullet Hell, Keep boss; Knulli and muOS). About 160 attached sprites a frame in Bullet Hell's room, two engine calls each saved. Knulli 44.23 vs 43.50 and 39.67 vs 40.24, muOS 40.56 -> 43.17 and 41.66 vs 41.31, BattleXP G350 28.67 -> 29.67 and 29.19 vs 28.36 fps (A B, B A): noise. Not shipped |
| The physics step's walk over every body for trigger contacts left out while no body has one (Enter the Gungeon's `PhysicsEngine.LateUpdate`: its last walk loads each body's native pointer and `HasTriggerCollisions`, ~300 bodies, about 0.7 ms a frame on the RG34XX-SP in cache misses (the compiled body's hot instructions, `UA_PROF_CODE_METHOD`); the property's setter counts the set flags; `trig-count`, 2026-11-16) | exact: a check build checked every body whenever the count was 0, none had the flag. But the count is 0 in only 10 % (Bullet Hell) to 15 % (Keep boss) of frames: bodies keep trigger contacts from frame to frame. Not shipped |
| hooking `GfxDeviceGLES` to drop redundant GL state or uniform re-uploads on the render thread | the render thread's time is spent blocked inside Mali's driver (the grab copies and the first draw after a framebuffer change), not in redundant state Unity sends; the driver's buffer handling, not Unity's call count, is the cost ([GPU, pass by pass](#gpu-pass-by-pass)) |
| Unity 2017.4's render thread sleeping instead of spinning in `JobQueue::WaitForJobGroup` (`UA_JOB_SLEEP=1`, or `=yield`: its core given away each empty turn; exact; Enter the Gungeon, muOS, 2026-11-27) | no gain: the floor walk 34.45 / 34.73 -> 32.40 / 32.67 fps with the sleep, 34.41 / 32.28 -> 32.62 / 32.54 with the yield, the dungeon room after it 10.9 / 11.4 -> 11.0 / 11.0 and 12.66 / 12.61 -> 12.69 / 12.61. The spinning thread is not idle: it runs the particle geometry jobs pushed while it waits (~500 a second), which a sleeper leaves to the workers ([the render thread by function](#the-render-thread-by-function-and-what-a-rewrite-of-unitys-part-can-reach-muos-2026-11-27)). Option, off |

## A census across four games: what they share (muOS, 2026-11-26)

One `UA_PROF=500` recording of 20 s per game on the RG34XX-SP (muOS), each port's shipped settings, silent,
threads `UnityMain,UnityGfxDeviceW,Job.Worker*,FMOD*,mali*,AK*,@swap` (2017.4's workers are `Worker Thread`:
add `Worker*`; they show here only in schedstat). Named with Unity's symbol files (6000.0.61f1 and 2017.4.40f1
arm64-v8a, 2017.4.27f1 arm64-v8a from its Android support package); Cuphead's 2017.4.9f1 armeabi-v7a player had no
symbol file at hand, so its engine frames are offsets. Scenes: Hollow Knight 64-bit, the lockstep record replayed
to frame 2000 (King's Pass); Cuphead 32-bit (port 2026.11.01), `CUPHEAD_TEST_LEVEL=FlyingGenie` with godmode;
Enter the Gungeon 64-bit, the Breach standing (the bench APK's warp was not in that install); Blasphemous 64-bit,
`loadnoui D06Z01S01` through its console. Milliseconds a frame on a CPU (samples, so they include a woken
thread's wait for a core at the pc it woke at: `syscall` rows are upper bounds):

| | Hollow Knight | Cuphead | Gungeon (Breach) | Blasphemous |
|---|---|---|---|---|
| fps in the recording | 52.8 | 67.5 | 36.5 | 58.2 (display-held) |
| UnityMain | 16.2 | 10.9 | 13.0 (blocked 46 %: waits for the render thread) | 14.5 |
| render thread | 10.4 | 6.0 | 18.9 (the scene's limit) | 5.5 |
| job workers | 7.1 (one) | 3 x 0.65 | 3 x 6.1 | 3 x 1.9 |
| sound mixer | FMOD 4.0 | FMOD 3.1 | Wwise player 1.1 | FMOD Studio player 2.9 |
| Mali's `mali-cmar-backe` | 3.0 | 1.2 | 3.6 | 2.7 |
| UnityMain by module | libunity 68, managed 18, Mono 5, libc 5 % | 62, 15, 6, 14 % | 46, 24, 4, 13 %, ua_host 10 % | 63, 17, 5, 11 % |

**Shared, ranked by ms a frame and by games** (the verdict is whether an exact cut is plausible):

| # | what | where, ms a frame | games | verdict |
|---|---|---|---|---|
| 1 | job-system futex traffic on UnityMain: wakes when a batch is scheduled, waits in `WaitForJobGroup` (2017.4: `Semaphore::Signal` from `JobQueue::ScheduleGroup` / `KickJobs`, `PlatformSemaphore::WaitForSignal`) | HK 0.45, Cuphead 0.84, Gungeon 1.46 (+0.75 in futex.c's watch, `UA_FUTEX_SPIN=400`), Blasphemous 1.07; profsum's job-system area: HK 0.9, Gungeon 2.0, Blasphemous 3.2 | 4 | the wakes themselves were measured on 6000.0 (no-sleeper wakes skipped, spinning: no gain, above). New: 2017.4 has no worker-count switch, so its three workers were never tried fewer. Built, `UA_JOB_WORKERS` (runtime.md): Gungeon's Breach +13 % (two pairs), Blasphemous unchanged at 60 with UnityMain +1.4 ms. Per game, not a default |
| 2 | 2017.4's render thread spinning in `JobQueue::WaitForJobGroup` (`AtomicStack::Pop`, `AtomicList::Load`) for the dynamic batches' geometry jobs (`DynamicVBO::DrawChunk` -> `PutDynamicVBOGeometryJobFence`) | Gungeon 6 - 7, Blasphemous < 0.3 | 1 (+ any 2017.4 game with big dynamic batches) | the geometry job runs on a worker that waits for a core; fewer workers (#1) is the exact lever; the spin itself is Unity's |
| 3 | the GL arena's index scan for ranged draws (`glarena.c ranged()`, one load an index from the write-combined mapping) | Gungeon render thread 2 - 11, Blasphemous 0.01, HK and Cuphead 0 (no such draws / no arena) | 1 | exact, built: `UA_GL_ARENA_WIDESCAN` 10.7 -> 0.7 ms, 33.5 -> 37.4 fps (runtime.md). Worth a default for every arena port once a pixel run confirms (the ranges are identical, so the calls are) |
| 4 | the render thread's own futex waits for commands (`GfxDeviceWorker::RunExt` -> `Baselib_SystemFutex_Wait`) and `sched_yield` | HK 0.74 + 0.1, Blasphemous 0.44, Gungeon 0.34 | 3 | entry and exit of a sleep, plus the wait for a core after the wake; spinning instead was measured (no gain). Not exact-cuttable |
| 5 | Mono's call path into managed code (`mono_runtime_invoke` / il2cpp bridge, wrappers, `mono_conc_hashtable_lookup`) | HK 0.82 (Mono runtime area), Cuphead 0.60, Gungeon 0.48, Blasphemous 0.76 | 4 | the cached invoke is on (2017.4) and done for 6000.0 (f84757a); what is left is per call, inside Unity's `ScriptingInvocation` |
| 6 | FMOD Ex's per-frame update on UnityMain (`SystemI::UpdateAudibilities`, `DSPI::getCriticalSection`) | HK 0.40 + 0.08; 2017.4 games: in the engine's offsets / not seen above 0.1 | 1 - 2 | `UA_FMOD_ASYNC` measured (no frame gain); the channel walk is FMOD's own |
| 7 | the mixer threads' Vorbis decode and effects | HK FMOD 4.0 (Tremor 1.6, DSPFilter 0.6, fader 0.45, SFX reverb 0.42), Cuphead 3.1 | 2 | on a thread that limits nothing on the H700 (arm64-routes.md: looked at and left) |
| 8 | the behaviour loop (`MonoBehaviour::CallUpdateMethod`, `QueryComponentByType`) | HK 0.19 + 0.08, Gungeon 0.31, Blasphemous 0.41 + 0.16 | 3 | `UA_NATIVE_BEH` (6000.0 only) measured: no gain over the prefetch stubs; for 2017.4 a native loop would need rows and a model of its lists, for ~0.3 ms |
| 9 | Mali's backend thread (`poll`, `ioctl`) | 1.2 - 3.6 | 4 | the driver's; nothing of ours to cut (libmali relayout tried) |
| 10 | managed hot methods per game (PlayMaker's `UpdateStateChanges` / `UpdateDelayedEvents` 0.24 each in HK, Gungeon's `PhysicsEngine.LateUpdate` 0.48, dfGUI 0.44) | per game | 1 each | per game, through asmpatch (PlayMaker done; Gungeon's looked at in its own sections) |

What it says: the work the games share is the engine's own, already measured or cut where an exact hook could
reach it (1, 4 - 9); the two items worth whole milliseconds were Unity 2017.4's job queue and one of our own
layers, and both showed in one game only. The next census steps: a Gungeon fight with the bench APK's warp and a
Cuphead run-and-gun level with 2017.4.9f1's symbols (the job queue's wakes are 0.84 ms of its UnityMain), the
G350 (four slower cores: `UA_JOB_WORKERS` matters most where cores are short), and `Worker*` and `ua_glthread` in
the thread list. Tools: the runner `crun.sh` in /mnt/mmc/uatest/census (each game in its own folder of links to the
set-up copies), pmu-dev profsum `--exact --areas`.

## The render thread by function, and what a rewrite of Unity's part can reach (muOS, 2026-11-27)

The question: which of Unity's own C++ on the render thread (`UnityGfxDeviceW`: command playback, per-draw setup,
uniform and texture binding, buffer uploads, the jobs it waits for) could be replaced by leaner code, exactly.
`UA_PROF=500` recordings of 20 s on the RG34XX-SP (muOS), each port's shipped settings, named with Unity's symbol
files (6000.0.61f1 arm64: profsum.py with `UA_SYMS` set to an `nm -C` listing of it; 2017.4.27f1 arm64: `--syms`
with its symbol folder) and ua_host's own (`--lib ua_host.debug`). Milliseconds a frame on a CPU (self time; one
sample is 2 ms of 20 s).

| | Hollow Knight, King's Pass | Hollow Knight, City of Tears | Enter the Gungeon, a dungeon room with particles |
|---|---|---|---|
| fps in the recording | 52.8 | 43.0 | 12.4 (`UA_GL_ARENA_WIDESCAN=1`) |
| render thread on a CPU | 10.4 ms | 14.9 ms | 42.8 ms |
| by module | Mali's driver 41 %, libunity 28 %, libc 21 %, ua_host 10 % | 40, 31, 16, 13 % | libunity 51 %, driver 27 %, libc 15 %, ua_host 7 % |
| Unity's largest | `GfxDeviceWorker::RunCommand` 0.32, `OverridingParameterPreparer::OnPrepareVector` 0.14, `GLESGpuProgramApplier::ApplyVector` 0.12, `TransformVerticesInnerLoop<false, false, true>` 0.09 | `RunCommand` 0.54, `TransformVerticesInnerLoop` 0.27, `ApplyVector` 0.25, `OnPrepareVector` 0.22, `OnPrepareTexture` 0.16, `SetShaderPropertiesCopied` 0.12 | the job wait 14.9 (`AtomicStack::Pop` 6.3, `AtomicList::Load` 4.8, `JobQueue::WaitForJobGroup` 3.5, `AtomicList::Relax` 0.3), `ParticleGeomInit<false>` 1.2, `RunCommand` 0.7, `ParticleGeomWrite` 0.3, particle sort 0.3 |
| libc and ours | `syscall` (futex) 0.74, `ioctl` 0.28, two libc internals 0.43 (beside glibc's lock code; no symbols), `sched_yield` 0.10 | `syscall` 0.43, `ioctl` 0.30, libc internals 0.6 | `ioctl` 1.9, `bionic_sem_wait`'s watch (`UA_FUTEX_SPIN=400`, the port's H700 setting) 1.2, the arena's `ranged()` 0.6 (about 12 without `WIDESCAN`) |

Inclusive, King's Pass: `GfxDeviceGLES::DrawBufferRanges` 2.25 ms, `GfxFramebufferGLES::MakeCurrentFramebuffer`
1.57 ms (both mostly the driver: a draw, the end of a render pass), the per-draw parameter path
(`ApplyValueParameters`, `PrepareValueParameters`, `PrepareOverridingValues`, `SetTextures`, constant buffers)
about 1 ms. In Hollow Knight the render thread is not the limit (UnityMain is: 16.2 ms in King's Pass), so a cut
there saves CPU and heat, not frames; in Gungeon's scenes it is, or the jobs it waits for are.

**Read and set aside** (each read in the 6000.0.61f1 arm64 code):
- uniforms only when they change: Unity already does it. `GLESGpuProgramApplier::ApplyVector` compares the new
  value with the program's cached copy word by word and returns before `glUniform*` when they are equal.
- the per-renderer property lookup (`OverridingParameterPreparer::OnPrepareVector`): a binary search over the
  sheet's sorted property names, a few loads; the time is the sheet's cache misses, not the search.
- the parameter path as a whole (~1 ms in King's Pass, ~2.5 ms in City of Tears with the driver calls under it):
  no single function over 0.3 ms; a rewrite of the whole per-draw path would have to keep Unity's caches and
  render-pass rules exactly. Not started.
- Unity 2017.4's spin in `JobQueue::WaitForJobGroup` (Gungeon): built as `UA_JOB_SLEEP` (below), measured, no gain.
- dynamic batching's vertex transform on the 64-bit player (`TransformVerticesInnerLoop<false, false, true>`, 0.27 ms
  in City of Tears with its `memmove` calls): `UA_FAST_VERTS` given an arm64-v8a row (runtime.md); `check` 0 of
  20.4 M vertices different, the loop 2.1 -> 1.4 % of the render thread, ~0.1 ms a frame. Exact, below the bar; off.

**Unity 2017.4's job wait (`UA_JOB_SLEEP`, runtime.md).** `WaitForJobGroup` pops and runs queued jobs on any thread;
when the queue's stack is empty only the main thread sleeps (it adds a semaphore to the group with `SignalOnFinish`
and waits on it), every other thread spins with an exclusive load/store pair on the stack and one on the group's
list. Gungeon's render thread waits there for the particle systems' geometry jobs (`DynamicVBO::DrawChunk` ->
`GeometryJobTasks::PutDynamicVBOGeometryJobFence`). The hook runs the same loop in C, call for call through Unity's
own functions, and gives the render thread the main thread's branch (`=1`) or a `sched_yield` in place of the
empty `AtomicList::Relax` (`=yield`); a model of the queue in `test_unityjobs.c` checks that no wake is lost and
that a wait returns only once its group is done. A B A B in one hold (the `crun.sh gu` flow, the same scenes in
every run; fps over the run's seconds 40 - 120, a floor walk, and 125 - 190, a room with particle effects):

| | floor walk | particle room | render thread on a CPU (particle room, of 20 s) |
|---|---|---|---|
| off / `=1` (sleep) | 34.45, 34.73 / 32.40, 32.67 | 10.9, 11.4 / 11.0, 11.0 | 11.8, 11.1 / 8.4, 8.6 s |
| off / `=yield`, both with `UA_GL_ARENA_WIDESCAN=1` | 34.41, 32.28 / 32.62, 32.54 | 12.66, 12.61 / 12.69, 12.61 | 10.6 / 10.7 s |

The spin is not idle time: while it waits the render thread pops and runs the geometry jobs pushed after it began
(`UA_JOB_SLEEP_STATS`: ~2,200 - 2,700 jobs in 5 s with `=yield`, ~60 with the sleep), so the sleeper's jobs wait for
a worker and the frame gets longer; and with the cores ~47 % busy a freed core buys nothing. The room's time is the
particle geometry itself (`ParticleSystemGeometryJob::RenderJob` 30 % of the render thread inclusive, the jobs on
the workers besides) and the wake-ups between the threads (each worker waits for a core ~10 % of the time with the
cores half idle: wake latency). `UA_GL_ARENA_WIDESCAN` is the one that pays there: 11.0 -> 12.6 fps. The bench's
fight (`gurun.sh` replay of the tt_forge record) hardly waits at all (0.1 - 2 ms a second).

## Unity's engine code on UnityMain, by function (2026-11-27)

The 2026-11-26 census named Hollow Knight's engine frames by offset only (its 6000.0.61f1 arm64 symbol table was
not at hand); named now (the arm64-v8a symbol file of 6000.0.61f1, 2017.4.40f1 and 2017.4.27f1), the same
recordings (`UA_PROF=500`, 20 s, muOS RG34XX-SP, each port's settings) and a City of Tears one (the lockstep test
copy with a City of Tears save, the record's input). Self time (the pc in the function), ms a frame of UnityMain:

| scene | UnityMain on a CPU | of it libunity's own code |
|---|---|---|
| Hollow Knight, King's Pass (52.8 fps) | 16.2 | 8.0 |
| Hollow Knight, City of Tears (43.0 fps, the GPU's limit) | 15.6 | 7.8 |
| Blasphemous, `D06Z01S01` (58.2 fps, display-held) | 14.5 | 7.1 |
| Enter the Gungeon, the Breach (36.5 fps) | 13.0 | 4.5 |

The 25 largest, ms a frame (King's Pass | City of Tears | Blasphemous):

| # | King's Pass | City of Tears | Blasphemous |
|---|---|---|---|
| 1 | 0.40  FMOD::SystemI::UpdateAudibilities | 0.41  FMOD::SystemI::UpdateAudibilities | 0.41  MonoBehaviour::CallUpdateMethod |
| 2 | 0.24  PreOrderPlayableTraverser::Traverse | 0.20  PreOrderPlayableTraverser::Traverse | 0.33  UI::RectTransform::UpdateAnchorPositionIfTransformChanged |
| 3 | 0.19  GameObject::QueryComponentByType | 0.20  DoForwardShaderRenderLoop | 0.19  ThreadsafeLinearAllocator::Allocate |
| 4 | 0.15  Box2D::b2DynamicTree::RayCast | 0.17  GameObject::QueryComponentByType | 0.17  Animator::BuildJobs |
| 5 | 0.15  DoForwardShaderRenderLoop | 0.17  DoRenderLoop | 0.16  PreOrderPlayableTraverser::Traverse |
| 6 | 0.13  DoRenderLoop | 0.13  Playable::Handle | 0.16  AnimationPlayable::GetNextCompatibleDescendant |
| 7 | 0.13  Animator::BuildJobs | 0.13  MonoBehaviour::HandleNotifications | 0.16  GameObject::QueryComponentByType |
| 8 | 0.13  ProcessCameraIndexListIsNodeVisibleStep1 | 0.11  Animator::BuildJobs | 0.13  Animator::ApplyOnAnimatorMove |
| 9 | 0.11  Animator::Prepare | 0.11  InputAxis::Update | 0.13  InputAxis::Update |
| 10 | 0.10  Playable::Handle | 0.11  AllocateAndPrepareSpriteRenderingData | 0.13  UI::Populate |
| 11 | 0.10  __aarch64_ldadd4_relax | 0.09  Transform::GetTransformAccess | 0.13  AnimationPlayable::GetApplyMotionX |
| 12 | 0.10  BaseRenderer::FlattenBasicData | 0.09  AnimatorControllerPlayable::GetAnimatorStateInfo | 0.13  Scripting::GetCachedPtrFromScriptingWrapper |
| 13 | 0.10  MonoBehaviour::HandleNotifications | 0.09  InvertMatrix4x4_Full | 0.12  InputManager::GetAxis |
| 14 | 0.10  Transform::GetTransformAccess | 0.09  BaseRenderer::FlattenBasicData | 0.10  GameObject::IsActive |
| 15 | 0.10  Box2D::b2DynamicTree::Query | 0.09  UI::RectTransform::UpdateAnchorPositionIfTransformChanged | 0.10  BaseBehaviourManager::CommonUpdate<BehaviourManager> |
| 16 | 0.10  InputAxis::Update | 0.09  audio::mixer::UpdateAudioMixerMemory | 0.10  ThreadsafeLinearAllocator::Deallocate |
| 17 | 0.08  UI::RectTransform::UpdateAnchorPositionIfTransformChanged | 0.09  __aarch64_ldadd4_relax | 0.09  FindGameObjectsWithTag<dynamic_array<GameObject*, 8ul>> |
| 18 | 0.08  FMOD::DSPI::getCriticalSection | 0.09  ParticleSystem::UpdateManualTransformData | 0.09  Animator::Prepare |
| 19 | 0.08  MonoBehaviour::CallUpdateMethod | 0.08  SpriteRenderer::ScheduleSpriteTilingJobIfNeeded | 0.09  b2DynamicTree::RayCast |
| 20 | 0.08  InvertMatrix4x4_Full | 0.08  PlayableTraverser::GetEffectivePlayState | 0.07  MonoBehaviour::HandleNotifications |
| 21 | 0.06  ParticleSystemRenderer::CalculateWorldMatrixAndBoundsJob | 0.06  DirectorManager::BumpFrameIDs | 0.07  SafeIterator<List<ListNode<Behaviour>>>::Next |
| 22 | 0.06  GameObject::SendMessageAny | 0.06  Animator::Prepare | 0.07  AnimatorControllerPlayable::UpdateGraph |
| 23 | 0.06  PlayableTraverser::GetEffectivePlayState | 0.06  MonoBehaviour::CallUpdateMethod | 0.07  MemoryManager::Allocate |
| 24 | 0.06  Transform::GetPosition | 0.06  Animator::GetAnimatorStateInfo | 0.07  AtomicStack::Pop |
| 25 | 0.06  ParticleSystem::UpdateManualTransformData | 0.06  PrepareMeshRenderNodes<true> | 0.07  GlobalXToTRS |

By area (the same self time, by function name), King's Pass: animation and Director 1.28 (and 0.4 on the job
worker), render preparation, sorting and batch building 1.17, FMOD 0.89, Physics2D 0.60, job-system atomics 0.55,
transforms 0.50, the behaviour loop 0.49, culling 0.42, component lookup and messaging 0.37, particles 0.37,
allocators 0.29, input 0.18. Blasphemous: animation 2.37, the behaviour loop 0.96, allocators 0.55, render 0.54,
UI 0.48, physics 0.41, input 0.32.

What the list says: nothing is large. The largest single function is 0.4 ms (FMOD's audibility pass, which
`UA_FMOD_ASYNC` already takes off UnityMain), the next ones 0.1 - 0.25 ms, and the hot instructions inside them are
the first loads of each object they visit (on the in-order Cortex-A53 a wait for memory): the work is spread over
hundreds of functions that each touch many objects once.

### Calls a frame (`UA_ENGINE_COUNT`)

`UA_ENGINE_COUNT=<s>` counts the calls of about 50 of these functions at their entries (a counter stub, nothing else
changed). King's Pass, a frame: the Director prepares 82 outputs (82 Animators) and traverses 810 playables
(`Playable::Handle` 1,624, `GetEffectivePlayState` 786); `Animator::Prepare` 164 (two passes); culling tests 8,897
scene nodes (`IsNodeVisibleFast`: 4 cameras of about 2,200 nodes); `QueryComponentByType` 893 and
`GetTransformAccess` 847 (mostly a Transform looked up by particles, `AudioSource::CachePositional` and the Animator
pass); `InputAxis::Update` 223 (every input axis every frame); `CallUpdateMethod` 605, `HandleNotifications` 207
(Physics2D's contact messages); 123 sprites' `PrepareRenderingDataIfNeeded`; 4 cameras rendered; 32 anchor walks of
8,632 entries (none with a change bit set). Blasphemous: 74 outputs, 739 playables, 75 Animators'
`ApplyOnAnimatorMove` with 714 `GetApplyMotionX` and 1,126 `GetNextCompatibleDescendant` (a recursive query over each
graph, every frame), `InputAxis::Update` 417, `UI::Populate` 1,042, `ThreadsafeLinearAllocator::Allocate` 1,429,
81 anchor walks of 31,781 entries (none set).

So there is no big redundant pass to cut either: the work is the number of objects, each touched once or twice a
frame. What can be cut exactly is the overhead around each touch (a call a node, a dependent load chain where the
data is in order) and the waits for memory (fetched ahead). Frame-to-frame caching would need an "unchanged"
signal the engine does not give: culling's node array is itself the compact input (checking it costs what testing
it costs), an input axis's update reads the time and the key states (no cheaper test for "nothing changed"), and an
Animator's output depends on its time, weights and state machine every frame; the one structural query that could
be kept (`GetApplyMotionX` in 2017.4, topology only) has no graph version Unity bumps on every change it depends on.

### The rewrites (runtime/host/enginerw.c; runtime.md has the switches)

Each is off by default, keyed by the bytes of the Unity build it was read from (rows), and exact by construction or
checked against Unity's own code on the live game:

- **`UA_ANCHOR_WALK`** (6000.0.61f1, 2017.4.40f1, 2017.4.27f1). `UI::Canvas::UpdateCanvasRectTransform` sets each
  root canvas's anchors and pivot twice a frame; each setter calls `RectTransform::UpdateAnchorPositionIfTransformChanged`,
  which walks the canvas's whole subtree in hierarchy order, one dependent load of the next index at a time, to clear
  a change bit and call `UpdateAnchorPosition` where it is set. In both games no entry had it set (King's Pass: 32
  walks of 8,632 entries a frame; Blasphemous: 81 walks of 31,781). Ours takes Unity's step for every entry with the
  bit set and passes the others by reading the change masks and next indices forward while the entries lie in order
  (as a hierarchy built at load does), without the store of an unchanged word. `=verify` walks every passed stretch
  again Unity's way: 18.8 M entries on the handheld, 0 differ; test_anchorwalk runs a model of Unity's walk on 8,000
  random hierarchies (out-of-order stretches, non-RectTransforms, an `UpdateAnchorPosition` that sets bits further
  on), both layouts: 0 differ (a broken skip: 33,777 failures).
- **`UA_CULL_STEP1`** (6000.0.61f1). `ProcessCameraIndexListIsNodeVisibleStep1`, each camera's first pass over the
  scene's 24-byte nodes (8,897 a frame in King's Pass), called `IsNodeVisibleFast` for every node: the same tests
  (flags, layer mask, renderer, LOD mask) in one loop. Pure; `=verify` runs Unity's too: 29,916 passes, 19.7 M nodes,
  0 lists differ; test_cullstep1 3,000 random lists, 0 differ (a dropped test: 2,628 failures).
- **`UA_DIRECTOR_PREWALK`** (6000.0.61f1, 2017.4.40f1, 2017.4.27f1). The Director's prepare pass traverses each
  Animator's playable graph depth first, a dependent miss a node (82 graphs, 810 nodes a frame in King's Pass). Before
  the pass (6000.0: where `ExecutePrepareFrames` calls `RebuildPrepareFrameJobs`; 2017.4: its entry) the same graphs
  are walked level by level across all graphs at once, each level's lines asked for with `PRFM` before they are read,
  so the misses overlap and Unity's own traversal finds its nodes in the cache. Loads only, through the pointers
  Unity's traversal follows and with its checks (handle versions, the skip flag), bounded (4,096 nodes, 32 levels, 64
  inputs). Stats on the handheld: 82 graphs, 820 nodes, 5 levels a frame.
- **`UA_PREFETCH=...,anim`** (6000.0.61f1 in unityprefetch.c; 2017.4.40f1 and 2017.4.27f1 in enginerw.c).
  `Animator::BuildJobs`' loop over the outputs (164 a frame in King's Pass) at its call of the output's target
  getter: two outputs ahead the output's lines, one ahead its Animator's (read at the getter's offset) and the source
  handle's. test_unityprefetch runs the 6000.0 stub over outputs at every position of lists of 0 to 5 with every
  piece at a page's end.
- **`UA_ENGINE_COUNT`**: the measurement above.

### Measured: no frame-time gain, and why (King's Pass, muOS, 2026-11-27)

A B A in one hold (each run from a cool handheld; UnityMain's and the render thread's CPU time from schedstat
between frames 1,800 and 3,300; `hwcount -g data` on UnityMain for 25 s from frame 1,800; B = `UA_ANCHOR_WALK=1
UA_CULL_STEP1=1 UA_PREFETCH=beh,sprite,cull,play,anim UA_DIRECTOR_PREWALK=1`):

| run | UnityMain ms a frame | render thread ms a frame | `ld_dep_stall` / cycles | L1D refills / 1000 instructions |
|---|---|---|---|---|
| A1 | 17.12 | 10.19 | 56.8 % | 22.7 |
| B1 | 17.28 | 10.22 | 57.2 % | 24.5 |
| A2 | 17.19 | 10.14 | 56.9 % | 23.1 |

Inside the run-to-run spread: nothing gained. Event-sampled profiles say why (`UA_PROF_EVENT=raw:0xe7`, a sample
each 1,000,000 load-miss stall cycles, 20 s; `l2d_cache_refill` every 2,000): UnityMain stalls about 15.3 M cycles
a frame on loads (16,195 samples in A, 16,251 in B), and its L2 refills (about 42,000 a frame: 2.7 MB from DRAM a
frame) account for that at a DRAM miss each. In B the stall samples in the Director's traversal fall from 4.2 % to
0.8 % of UnityMain's and the culling pass's from 1.0 % to 0, but the same misses reappear in the prewalk's and the
rewrites' own code (ua_host 0.6 % -> 7.8 % of the stall samples): the in-order Cortex-A53 has few misses in flight,
so issuing the next level's PRFMs ahead does not overlap them much; the line is still fetched from DRAM, only by
our code instead of Unity's. The stall samples are as flat as the time profile (libunity 69 %, managed 20 %; no
function above 4 %: FMOD's audibility pass). What would move them is fewer lines fetched a frame (objects packed so
a pass reads neighbouring memory, less data per object), not earlier fetches of the same lines.

All the switches stay opt-in (exact, no cost measurable, no gain on Hollow Knight).

Blasphemous (2017.4.40f1, `D06Z01S01`, its release launcher, muOS, A then B in one hold, 20 s profiles at 500 Hz):
`UA_ANCHOR_WALK=1` takes the anchor walk from 2.4 % of UnityMain's samples (Unity's, 0.34 ms a frame) to 1.5 % (ours,
0.21 ms: the same 31,781 entries' masks and next indices are still read, and they miss), and UnityMain from 14.08 to
13.96 ms a frame on a CPU (58.4 and 58.5 fps: the display's 60 holds the frame rate there). About 1 %, one pair; worth a
G350 A/B (that handheld is CPU-bound in Blasphemous), not a default yet.

### Where Unity's objects live (`UA_ALLOC_STATS`, King's Pass, 2026-11-27)

The allocations of a run to the middle of King's Pass (4.8 M) by label and caller: nearly all are temporary (label 1,
the thread's stack allocator `TLSAllocator`; label 2 and 7, `ThreadsafeLinearAllocator`: type trees, vectors and
strings of the load, the culling and render-loop scratch every frame, about 450 a frame in play). The engine's
objects come from `ProduceHelper<T>::Produce` (label 44: MonoBehaviours 320 bytes, GameObjects 112 bytes, ...) on an
allocator of their own (`DualThreadAllocator<DynamicHeapAllocator>`), separate from the default heap that holds
their data (labels 25, 30, 58, 75, 77, 78: Mecanim's value arrays, keyframes, strings, property sheets). So objects
are already apart from data, but within the object heap they lie in creation order: a GameObject next to its
Transform and components, not a pass's objects next to each other (all MonoBehaviours, all SpriteRenderers, all
Animators). A per-kind heap would be routed by the caller (`ProduceHelper<T>::Produce` is one function a type) and
would need an allocator Unity's `GetAllocatorContainingPtr` knows (Unity's `BaseAllocator` interface, registered);
built as `UA_OBJ_HEAPS` (an experiment): four heaps of Unity's own `DualThreadAllocator<DynamicHeapAllocator>` type,
made and registered as Unity makes its CACHEOBJECTS heap, each `Produce<T>`'s allocation routed by kind (behaviours;
GameObjects and Transforms; renderers; Animators, particle systems, audio sources and 2D physics); frees find the
heap by the pointer. King's Pass: 39,785 objects (12.3 MB) made in them, the game runs to the end of the record;
A against B in one hold (schedstat, `hwcount -g data,l2` 25 s from frame 1,800):

| run | UnityMain ms a frame | `ld_dep_stall` / cycles | L2 refills / 1000 cycles | L2 refills / 1000 instructions |
|---|---|---|---|---|
| off | 17.28 | 56.7 % | 2.911 | 19.43 |
| `UA_OBJ_HEAPS=1` | 17.31 | 57.0 % | 2.908 | 19.36 |

No change: the lines a frame fetches are not fewer when each kind's objects lie together. A pass touches one or two
lines of each object it visits whatever its neighbours are, and what it visits a frame (about 42,000 lines) is more
than the shared L2 keeps between frames with the render thread, the job worker, FMOD's mixer and Mali's thread in
it too. Because nothing was gained, its exactness (anything Unity orders by address) was not taken further; it stays
an experiment, off.

### Unity 2017.4's job workers: exact, and per game (2026-11-27)

`UA_JOB_WORKERS` changes how many threads run Unity 2017.x's jobs. Whether it can change what they compute was
read in both 2017.4 players (2017.4.27f1, Enter the Gungeon; 2017.4.40f1, Blasphemous and Cuphead 64-bit; arm64-v8a,
with Unity's symbol files) and then checked on the handheld.

**Where the count reaches the work.** The queue's thread count (`JobQueue` + 32) is read outside the queue only by
`JobSystem::GetJobQueueThreadCount`, `CalculateJobCountWithMinIndicesPerJob` (`min(2t + 2, ceil(n / m), 16)`, 1 when
t is 0), `...MaxWorkerThreads` (that, at most t) and `JobBatchDispatcher` (how many jobs it collects before it wakes
the workers: scheduling only). Their callers are the jobs that split their work by it: scene culling
(`CullDynamicScene`, `ScheduleSceneNodesJobs`, Umbra), culling groups, the render queue's extraction
(`BeginRenderQueueExtraction`, whose `EndRenderQueueExtraction` joins the parts in their index order), light and
shadow-caster culling, the transform change dispatch, skinned mesh bounds, UI geometry, tilemap camera bounds, physics
interpolation poses, the navmesh crowd, motion vectors, and the async texture upload (a job when t >= 1, else inline:
the same upload); in 2017.4.40f1 also `RenderDynamicBatch`, whose vertex budget a geometry job is
`max(32000 / t, 4000)` (2017.4.27f1 batches on the render thread and does not ask). Each splits an index range into
blocks; every output is per element or joined in block order, so a split cannot reorder anything.

**Whole runs cannot show it here.** Two lockstep replays of one record (docs/lockstep.md; the checker runs on the
2017.4 Mono route: record, replay, the state walk and the held loads all work) did not give the same game twice:
Gungeon's state parts at frame 4 (`dfSpriteAnimation`) and its pictures at frame 25 (bench APK, fixed dungeon seed,
the Forge's busiest room, 2,285 frames: 218 the same in place between two default replays); Blasphemous's pictures part
at frame 20 (4,856 frames, New Game to the first level). So `=1` and `=2` replays differing from the default (they do,
as much as two defaults do) says nothing.

**One run, the game standing still.** `UA_LOCKSTEP_FREEZE` (lockstep.md) stops the game's clock at a frame while Unity
still culls, extracts, batches and draws every frame; `UA_FRAME_HASH` (runtime.md) hashes every frame; `UA_JOB_SPLIT`
(runtime.md) makes the split functions answer for other worker counts in turn while the workers stay three:

| scene (RG34XX-SP, muOS) | frames frozen | `UA_JOB_SPLIT` | pictures in the frozen frames | split answers that a count changed |
|---|---|---|---|---|
| Gungeon, Forge, `Forge_Joe_Hot_Fire_005` (busiest), mid-fight | 558 | none | 1 | |
| the same | 558 | `3,1,2:7` (80 switches) | 1 | 506 of 9,095 calls in frames 1,200 - 1,800 (frozen from 1,530) |
| Blasphemous, first level after New Game | 728 | none / `3,1,2:7` | 1 / 1 | 10 in the whole run |
| Blasphemous, `loadnoui D06Z01S01` | 1,574 | `3,1,2:7` | 1 | 19 in the whole run: every split there is the same for 1 - 3 workers |

So a different worker count leaves Gungeon's fight picture exactly as it was, and in Blasphemous the count does not
even change a split (its scenes have too few renderers a block for `ceil(n / m)` to reach 4); only which thread runs a
job changes. Exact by construction for the per-element jobs that draw nothing (transform dispatch, physics poses).

**Speed** (plain runs, the release's settings, the bench APK: fixed seed, no damage; [fps] lines over 40 s of the
route; Blasphemous held at 60 by the display, so its CPU from `UA_PROF=200` schedstat, 20 s in `D06Z01S01`):

| | default (3) | `=1` | `=2` |
|---|---|---|---|
| Gungeon, Forge busiest room | 53.9, 53.9 fps | 55.0, 54.3 | 53.6 |
| Gungeon, Bullet Hell, `Hell_Hath_No_Joery_007` (busiest) | 44.1 | 45.2 | 43.7 |
| Gungeon, the Breach (census, 2026-11-26) | 30.9, 31.2 | 35.0, 35.2 | |
| Blasphemous `D06Z01S01`: UnityMain / render thread / workers, ms of CPU a frame | 13.73 / 4.93 / 3 x 1.92 | 14.10 / 4.83 / 3.51 | 13.67 / 4.74 / 2.37 + 2.47 |
| Blasphemous: all sampled threads, ms of CPU a frame (59.4 - 59.9 fps) | 24.4 | 22.4 | 23.3 |

Verdict: exact for both players. Enter the Gungeon: `UA_JOB_WORKERS=1` is a safe default (+2 - 2.5 % in its heavy
fights, +13 % in the Breach, where the render thread waits on the geometry jobs). Blasphemous: no frame-rate change on
the H700 (held at 60); `=1` saves 2 ms of CPU a frame but adds 0.4 ms to UnityMain, `=2` saves 1.2 ms and leaves
UnityMain as it was: a default only after the G350 (min-spec, four slower cores) shows which.
Cuphead 64-bit (2017.4.40f1) was not profiled: its APK and a trimmed OBB (~950 MB) did not fit the muOS card
(347 - 823 MB free during the work); built on the Mac, waiting for space.

### Cuphead 64-bit (2017.4.40f1, Mono route): a run-and-gun level and a boss (2026-11-27)

The census above had only Cuphead's 32-bit player. Its 64-bit build (Unity 2017.4.40f1's IL2CPP player with Unity's Mono
for aarch64, the RC's route) was packed for the test from an October conversion of the game (`pmu android-data`, the
RC's codepatch and donors). The muOS card had no room for a whole install, so it ran from a test folder of the APK
and the libraries, with the 32-bit install's OBB linked in (the same build id; asset bundles are independent of the
player). A first trimmed OBB missed bundles the title loads (`tex_screen_fx`, an intro's music): the title stalled on a
black screen. The run used `CUPHEAD_TEST_LEVEL` with godmode and homing, `UA_PROF=500` for 20 s from 95 s, and the
default thread list. Names come from the 2017.4.40f1 arm64-v8a symbol file. RG34XX-SP, muOS, silent.

| | FlyingGenie (boss, shmup) | Platforming_Level_1_2 (run-and-gun, running right and firing) |
|---|---|---|
| fps | 57.1 (60 at most) | **40.0** (270 of 800 frames over 25 ms) |
| UnityMain on a CPU | 13.0 ms | 22.3 ms (running 97 % of the time: it holds the frame) |
| render thread | 7.2 ms | 6.6 ms |
| job workers | 3 x 0.83 ms (+3.0 waiting for a core) | 3 x 1.5 ms (+4.0) |
| UnityMain by area, the largest | animation 3.0, present wait 2.5, cameras 1.8, Update 1.7, coroutines 1.2, FixedUpdate 1.2, FMOD 0.8 | animation 5.7, FixedUpdate 3.4, Physics2D step 3.3, Update 2.5, coroutines 2.5, cameras 1.4, FMOD 0.9 |

The run-and-gun level is the one below 60. UnityMain's items there, in ms a frame:

| # | what | ms | exact cut? |
|---|---|---|---|
| 1 | animation: `Animator::UpdateAvatars`, `DirectorManager` (`PreOrderPlayableTraverser::Traverse` 0.33, `Animator::BuildJobs` / `Prepare` 0.2 each, `PlayableOutput::GetSourcePlayable`) | 5.7 | Unity's own walk of the playable graphs; enginerw's `UA_DIRECTOR_PREWALK` and the `anim` prefetch site target it (2017.4 rows exist; measured on Hollow Knight: no gain) |
| 2 | `LevelPlayerMotor.HandleRaycasts` -> `Physics2D.BoxCast`, whose `PhysicsQuery2D::BoxCast` first calls `PhysicsManager2D::SyncTransforms` (`autoSyncTransforms`): `FlagContactsForRecreate` 0.40, `Collider2D::WakeAllBodyContacts` 0.36 | 2.1 (1.7 of it the sync) | the sync applies the colliders that scripts moved since the last one; each rebuild is a real move, but three of its steps walk the whole scene's contacts and fixtures: built, `UA_PHYS2D` (below: the sync ~40 % shorter, FixedUpdate -1.0 - 1.2 ms) |
| 3 | Physics2D step (`b2ContactManager::Collide`, `b2Distance` 0.31) | 3.3 | Box2D's own |
| 4 | job system on UnityMain (`WaitForJobGroup` helping and waiting) | 2.8 | `UA_JOB_WORKERS` (exact, above) changes who runs these jobs: not measured on Cuphead |
| 5 | memory (`UnityDefaultAllocator::AllocationPage` 0.40, `ThreadsafeLinearAllocator`) | 2.1 | the allocator's page lookup; a whole area, not one call site |
| 6 | Mono's call path (`mono_conc_hashtable_lookup`, `il2cpp_method_get_param_count`, `runtime_invoke`) | 1.0 | the 2017.4 cached invoke is already on |
| 7 | behaviour loop (`MonoBehaviour::CallUpdateMethod` 0.25, `GameObject::QueryComponentByType` 0.36, `SendMessageAny` 0.22) | ~0.8 | as the census's item 8 |

No item is both 0.5 ms or more and a small exact cut, so nothing was built. Next steps: `UA_JOB_WORKERS=1` on this level
(item 4, exact), and a profile of where the Physics2D sync's moved colliders come from (item 2). The boss level is
near 60 fps; its UnityMain time is the same kinds of work, smaller.

`UA_JOB_WORKERS` on Cuphead 64-bit (the same setup; `UA_PROF=200`, 20 s from 95 s; A B C A B C runs in one hold,
twice, cooled before each; the first set's FlyingGenie runs were lost to another test's game left running, 480 MB):

| | default (3) | `=1` | `=2` |
|---|---|---|---|
| Platforming_Level_1_2, fps | 44.0, 39.0, 41.2, 40.6 (mean 41.2) | 41.5, 46.0, 38.5, 44.3 (42.6) | 39.6, 40.8, 38.6, 40.1 (39.8) |
| the same, UnityMain ms of CPU a frame | 21.5, 23.0, 22.0, 22.2 | 22.5, 20.9, 23.1, 21.4 | 22.7, 22.6, 23.5, 22.7 |
| FlyingGenie, fps (UnityMain ms) | 58.6 (12.3), 56.7 (12.5) | 57.2 (12.8), 57.2 (12.6) | 58.5 (12.2) |

The run-and-gun level's runs spread by 3 - 7 fps for the same setting: where the scripted run takes the player differs
from run to run, and UnityMain's time follows that. Within that spread `=1` does not differ from the default, and `=2`
is perhaps 1 fps lower. Unlike Gungeon's render thread, the frame here is held by UnityMain's own work, and the jobs
it waits for (2.8 ms) take as long with one worker. The level's culling splits do depend on the count (a third of
its `CalculateJobCount` answers before the freeze). The frozen-picture check (`UA_LOCKSTEP_FREEZE` with
`UA_JOB_SPLIT`) does not apply to Cuphead: its picture keeps changing with the clock stopped (669 different pictures in
1,117 frozen frames, from the film-grain overlay), and no split-dependent answer came while frozen. The exactness
proof for 2017.4.40f1 above covers it (the same player). Verdict: exact, no gain; not a default for Cuphead.

### Cuphead 64-bit: the moved colliders (`UA_PHYS2D`, 2026-11-28)

The run-and-gun level's "BoxCast sync" (item 2 above) broken down (the same profile, 2017.4.40f1 arm64-v8a names, with
`UA_PHYS2D=stats` counting on the same route): `LevelPlayerMotor.HandleRaycasts`' first `Physics2D.BoxCast` a
FixedUpdate runs `PhysicsManager2D::SyncTransforms`, and 76 % of that is `Collider2D::RecreateCollider`: the level's
colliders without a Rigidbody2D (moving platforms, enemies, projectiles) that scripts moved since the last sync are
rebuilt whole, about 60 a frame. Unity already skips a collider whose transform is unchanged (`CompareApproximately` of
the matrix and the scale), so each rebuild is a real move. But three steps of a rebuild walk the whole scene, because
every such collider is on the world's one static ground body:

| step (per rebuild) | what it walks | a frame (60 rebuilds) | share of the sync |
|---|---|---|---|
| `PhysicsManager2D::FlagContactsForRecreate` | every bucket of the contact map (512 - 1,024 buckets of 112 bytes) for the pairs holding the collider | ~30,000 buckets for ~10 hits | 19.6 % |
| `Collider2D::WakeAllBodyContacts` | every contact of the ground body (~100), waking both bodies of each | ~6,000 contacts | 18.2 % |
| `b2Body::DestroyFixture` | the ground body's fixture list from its head to the fixture (~50 steps), then all its contacts | ~3,000 steps + ~6,000 contacts | 7.2 % self |

All three are replaced exactly (runtime.md `UA_PHYS2D`): an index from collider to contact-map buckets (Unity's test
and stores on those buckets only), one wake walk per body per sync (the later ones store what is already there), the
fixture's predecessor kept and a per-fixture contact count that skips the edge walk for a fixture without contacts.
Proof: `UA_PHYS2D=verify` runs Unity's walks beside ours on the live state: on this level and FlyingGenie 0 buckets
missed, 0 stores a skipped wake walk would have made, 0 differences in the unlink or in the contacts destroyed (66
rebuilds a frame: 58 wake walks and 58 contact walks skipped, every unlink from the map); test_unityphys2d drives the
three against models of Unity's code (inserts, erases, grows of the map; walks with contacts removed between them;
fixtures and contacts made and destroyed), the state compared after every step. Lockstep cannot show it on 2017.4
(two default replays already part) and the frozen-picture check does not apply to Cuphead (film grain).

Speed (RG34XX-SP muOS, the census2 route: `CUPHEAD_TEST_LEVEL=Platforming_Level_1_2`, godmode, homing, `UA_PROF=200`
20 s from 95 s, A B A B in one hold, cooled before each run):

| | off | `UA_PHYS2D=1` |
|---|---|---|
| flag + wake only: fps | 40.2, 39.4 | 44.3, 42.3 |
| the same: UnityMain's FixedUpdate, ms a frame | 4.00, 4.02 | 3.06, 2.92 |
| the same: `SyncTransforms` on the stack, ms a frame | 2.8, 2.4 | 1.75, 1.7 |
| all three (the second set): fps | 42.1, 40.7 | 40.6, 42.6 |
| the same: FixedUpdate, ms a frame | 4.10, 4.33 | 3.08, 3.04 |
| the same: `SyncTransforms` on the stack, ms a frame | 3.0, 3.1 | 1.8, 1.8 |
| all four pairs: fps (mean) | 40.6 | 42.5 (+4.6 %) |

UnityMain's FixedUpdate is 1.0 - 1.2 ms a frame shorter in every pair, the sync about 40 % shorter. The run's frame
rate follows where the scripted run takes the player (3 - 7 fps between runs of one setting, above), so one pair can
show nothing (the second set); over four pairs +1.9 fps. `DestroyFixture`'s part is the smallest (its self time 5 % of
the sync -> under 2 %, ~0.1 ms).

**Blasphemous** (the same 2017.4.40f1 player, so the same rows; muOS, its release test install through its own
launcher, New Game, console `invincible` + `loadnoui D06Z01S01`, the busiest room, `UA_PROF=200` 20 s): its colliders
move with Rigidbody2Ds, so it rebuilds almost none (`stats`: 112 syncs a frame, 0 rebuilds in the room, 0.3 a frame
in a few windows of the first level); `verify` 0 missed / changed / differ over the whole run. Its physics step is
0.3 - 0.4 ms. A B A B (off, on): 59.0 / 59.9 / 58.8 / 59.9 fps (the display holds it at 60), UnityMain 13.7 / 13.4 /
13.6 / 13.1 ms of CPU a frame: no loss (the hooks on the sync, AddPair, CreateFixture and the contact destroy cost
nothing measurable).

**G350:** not run. Cuphead 64-bit is not installed there and /roms has 1.5 GB free (its OBB alone is 2 GB);
Blasphemous's install is the Blasphemous chat's test install, its card is exFAT (no symbolic links, so no test folder
of our own beside it without a full copy), and its ua_host predates `UA_PHYS2D`. For Blasphemous the switch does no
work (above).

**The contact reports' allocations (`UA_PHYS2D_POOL`).** The step's other large part is
`PhysicsManager2D::ProcessContacts` (1.6 ms a frame): 26 % the game's own trigger scripts, ~0.3 ms Unity's
`SendMessageAny` dispatch, and ~38 % allocation: every reported contact gets a 416-byte manifold buffer
(`dynamic_array<ContactManifold2D>::reserve(4)`, label 37) that `~dynamic_array<Collision2D>` frees again after the
callbacks, each through Unity's default allocator and its page table. `UA_PHYS2D_POOL` keeps those buffers for reuse
(runtime.md): 120 - 220 a frame reused, 99 % from the pool, ~155 blocks kept; `verify` 0 bad (no hand-out to a
non-empty array, no block given back twice). Three A/B pairs, both sides `UA_PHYS2D=1`:

| | `UA_PHYS2D=1` | + `UA_PHYS2D_POOL=1` |
|---|---|---|
| ProcessContacts, ms a frame | 1.68, 1.60, 1.64 | 1.04, 1.05, 1.02 |
| Physics2D step area, ms a frame | 3.71, 3.76, 3.35 | 2.71, 2.88, 2.93 |
| fps | 40.8, 40.6, 43.5 | 42.3, 44.7, 38.1 |

The 0.6 ms is steady; the fps is within the route's spread. `SendMessageAny`'s dispatch (the component walk and the
script method lookup per message) is Unity's own and stays.

Both switches are on by default since 2026-11-28 on every handheld (docs/porting.md, "Rules for every port"):
exact, verify clean on both 2017.4.40f1 games, no loss on muOS; `=0` turns either off. Not measured on the G350.

**Other players: nothing to cut (2026-11-28).** Hollow Knight (6000.0.61f1 arm64, City of Tears, muOS profile
cot1, 6000.0 symbols): no `RecreateCollider` sample at all (its colliders move with Rigidbody2Ds), the sync 0.2 % of
UnityMain, `PhysicsContacts2D::ProcessContacts` 2.1 % (~0.45 ms) of which the allocations are 6000.0's own
`CollisionAllocator` (2 %): the rest is PlayMaker's collision callbacks and the message dispatch. Enter the Gungeon
(2017.4.27f1 arm64, census gu1, exact unwinding): 2 samples of 9,062 under `SyncTransforms`, none under
`ProcessContacts` or a rebuild (its own physics, SpeculativeRigidbody, does not use Unity's 2D step). So no rows were
added for either player: there is no time to win.

What the sync still costs is Unity's own rebuild (shapes, broad-phase proxies out and in, the fixture's create and
destroy) and the first wake walk of each sync, whose contacts are not in the cache. Making a moved static collider
cheaper than a rebuild (Box2D's MoveProxy) would change the broad-phase tree and so the order queries and contacts come
in: not exact, not built.

### Cuphead 64-bit: what the main thread's "job waits" are (2026-11-28)

The run-and-gun level's 2.8 - 4 ms a frame of `JobQueue::WaitForJobGroup` on UnityMain (exact unwinding, 2017.4.40f1
symbols, muOS, `UA_PROF=200`) is not waiting: in it UnityMain is on a CPU 100 % of the samples, 86.5 % of them
running jobs itself (`JobQueue::Exec`) and 12 % in the system call that wakes the workers; UnityMain is blocked
2.2 % of the whole frame (~0.5 ms). The groups are the animation's: `DirectorManager::ExecutePrepareFrames` (270
samples a run, the playable graphs' prepare jobs) and `Animator::UpdateAvatars` (254: its prepare, animation, root
motion and write steps), then the transform dispatch for renderers and the physics sync (61) and culling / render
queue extraction (47). Each is `ScheduleJobForEachInternal` (one job an element, no worker-count split) followed at
once by the wait, step after step, so the main thread takes most elements before a woken worker gets its CPU: each of
the three workers runs only ~1.3 s of 20 s (6 %) and waits ~3.9 s for a CPU across ~21,000 wakes (~0.18 ms a wake).

Waking them faster does not change it (A B C A B, the same route):

| | default | `UA_FUTEX_SPIN=100` workers only | `UA_FUTEX_SPIN=100` all |
|---|---|---|---|
| fps | 41.7, 44.1 | 42.8, 41.3 | 41.4 |
| UnityMain, ms of CPU a frame | 22.1, 20.9 | 20.7, 21.6 | 21.7 |
| job-system area, ms a frame | 4.34, 3.92 | 4.18, 4.20 | 4.07 |
| the workers' CPU, ms over 20 s | 3,936, 3,778 | 5,370, 5,049 | 5,109 |

The spinning workers burn 1.3 s more and run no larger share of the jobs: each step is too short for a worker to take
much before UnityMain has drained it. Starting a step earlier (before the scripts that may still set the Animators'
parameters, or overlapping two steps) would change what the steps read: not exact, not built. What is left there is
the animation work itself (item 1 above).

**Batching the animation's for-each groups (`UA_JOB_BATCH`, 2026-11-28): no gain.** The three callers
(`Animator::UpdateAvatars`' steps, `Animator::WriteLoop`, `DirectorManager::ExecutePrepareFrames`) hand
`ScheduleJobForEachInternal` one element a job; each element's function (`ProcessAnimationsJob`,
`ProcessRootMotionJob`, `RetargeterJob`, `IKJob` on their own 96-byte AnimatorJob, `WriteJobs` on one list,
`PrepareFrameJobFunc` on one PrepareFrameJob) works on its own element, and Unity already runs the elements in any
order on any thread, so running a contiguous range on one thread is a schedule Unity itself makes (runtime.md
`UA_JOB_BATCH`; census2's `UA_JOB_SPLIT` changes the worker-count answers, not these one-a-job groups). Per frame:
UpdateAvatars ~2 groups of ~62 elements, WriteLoop 1 of ~10, PrepareFrames 1 of ~130. `UA_JOB_BATCH_CHECK`: 9,578
groups batched, 0 elements run twice, 0 not run. A B A B with `UA_JOB_BATCH=4` (the three workers + UnityMain):

| | default | `UA_JOB_BATCH=4` |
|---|---|---|
| fps | 45.0, 42.6 | 40.4, 40.3 |
| UnityMain, ms of CPU a frame | 20.4, 21.4 | 21.5, 21.3 |
| in `WaitForJobGroup`, ms a frame | 3.53, 3.80 | 3.60, 3.40 |

The groups' own overhead (making, pushing and popping ~200 jobs a frame) is not what costs: the elements' work is,
and a whole range left to a late worker waits for it as a single element did. Off, kept as an opt-in measurement.

### Cuphead 64-bit: the animation stage by function (2026-11-28)

The run-and-gun level's animation area (5.7 - 6.1 ms of UnityMain a frame, the largest one; muOS, `UA_PROF=200`,
2017.4.40f1 arm64-v8a symbols, exact unwinding, two default runs of the census2 route merged) as a call tree, ms a
frame:

| stage | ms | inside it |
|---|---|---|
| `Animator::UpdateAvatars` (two calls a frame: the root-motion pass and the animation pass) | 3.25 | jobs run by UnityMain 1.38: root motion 0.83 (`ProcessRootMotionStep` 0.78: the playable graph evaluated for root motion 0.51, `CreateValueArrayMask` 0.09), animation 0.40 (`GetApplyMotionX` 0.18, the graph 0.15), animation events 0.13; `BuildJobs` 0.70 (`Animator::Prepare` 0.18, job arrays' allocations 0.15); `WriteProperties` 0.34 (sprite swaps 0.21, scripts' Awake of instantiated objects 0.07); `ApplyOnAnimatorMove` 0.17; `FireAnimationEvents` 0.12 (the game's event handlers); `ClearFirstEvaluationFlag` 0.10 |
| `DirectorManager::ExecutePrepareFrames` | 1.79 | `PreOrderPlayableTraverser::Traverse` 1.24 (0.49 its own: ~125 graphs, ~1,340 playables a frame by `UA_DIRECTOR_PREWALK=stats`), `AnimatorControllerPlayable::PrepareFrame` 0.55 (the state machines: `EvaluateStateMachine` 0.39, blend trees 0.13, transitions 0.01) |
| `DirectorManager::ProcessPlayStateChanges` | 0.43 | `RebuildStageCallbacks` 0.34: a graph started or stopped (the level's spawned enemies and projectiles) rebuilds every graph's stage lists |
| the rest (`UpdatePlayingGraphs`, `OnSampleTime`) | 0.2 | |

Counted (`UA_ENGINE_COUNT`, the same route): `Animator::Prepare` 250 calls a frame (every Animator output), 85
`ApplyOnAnimatorMove` (the Animators evaluated), `GetApplyMotionX` 355 - 412, `GetNextCompatibleDescendant`
850 - 940, `ThreadsafeLinearAllocator::Allocate` ~1,170.

No hot leaf loop: curve sampling (`ValuesFromClip`, `SampleClip`) is under 0.05 ms, blending under 0.15 ms; the time
is a few hundred small, virtual, pointer-chasing calls over ~85 Animators and ~1,340 playables, each of which does
real work on its own object (times advanced, weights, state machines, the clips' events, the sprite swaps). Unity
already skips a sprite write whose value is unchanged (`SpriteRendererAnimationBinding::SetPPtrValue` compares the
instance id). Rewriting any of these with NEON or another float order has nothing to work on; skipping one needs a
proof that its result is not used or is known. Read for that:

- **`AnimationPlayable::GetApplyMotionX`** (0.18 ms a frame): a walk of the graph under each bound playable, every
  frame, whose answer is known without the walk (below: built, `UA_ANIM_MOTIONX`).
- **The root-motion pass** (0.78 ms): Unity evaluates the graph for root motion for every Animator, then looks at
  the job's flags (`+0x9a`, `+0x9b`) to decide whether to use it. Cuphead's code never asks for root motion
  (`Assembly-CSharp` has no `OnAnimatorMove`, `applyRootMotion` or `get_deltaPosition`), but the pass also updates
  the playables' internal state (`UpdateInternalStateRecursive`, the first-evaluation flags, the clips' previous
  times) that the animation pass reads: not provably dead, not built.
- **The stage-list rebuild** (0.34 ms): an incremental rebuild would have to give the same lists in the same order
  (job and event order) while re-asking every output's stages, the part that costs: not built.
- **The prepare traversal** (1.24 ms) touches each playable's own lines; the earlier prewalk/prefetch work
  (`UA_DIRECTOR_PREWALK`, `UA_PREFETCH` anim) found such walks bound by their misses, not their instructions.

**`UA_ANIM_MOTIONX`.** Every playable vtable of the library was read from its relocations: the `GetApplyMotionX`
slot holds Unity's base function in all nine animation playable kinds except `AnimationMotionXToDeltaPlayable`
(Timeline's, which can answer true); the audio, texture, video, camera, material-effect and generic (script)
playables have unrelated functions there. Every code site that forms one of those vtables' addresses is in their
constructors, `PlayableGraph::ConstructPlayable<Playable>` or the destructors. The base function ORs its compatible
descendants' answers and writes nothing, so while none of those nine constructors has run, every call answers
false. `UA_ANIM_MOTIONX=1` hooks the constructors (a flag set before Unity's code runs, never cleared) and answers
false without the walk while the flag is clear; `check` runs Unity's walk for every call and counts where ours
would differ; `toggle:<n>` alternates. runtime/host/unityanim.c, test_unityanim (a model of the walk: answers, the
flag, check and toggle).

Measured (muOS, one hold, A B A B + check, each run from a cool handheld; the level held to x + right from before it
starts under `CUPHEAD_TEST_DETERMINISTIC=1`, so every run plays the same frames; `UA_PROF=200` 20 s from 95 s; the
8 fixed level frames compared with A1's):

| run | fps (profile window) | UnityMain on a CPU | animation area, ms a frame | `GetApplyMotionX`, ms a frame | level frames equal to A1 |
|---|---|---|---|---|---|
| A1 | 58.3 | 87.7 % | 4.51 | 0.10 | (reference) |
| `UA_ANIM_MOTIONX=1` | 55.1 | 84.9 % | 4.78 | 0 (26 top calls a frame answered) | 8 / 8 |
| A2 | 55.7 | 85.1 % | 4.52 | 0.11 | 8 / 8 |
| `UA_ANIM_MOTIONX=1` | 58.8 | 87.6 % | 4.25 | 0 | 8 / 8 |
| `UA_ANIM_MOTIONX=check` | 54.5 | 84.7 % | 4.83 | 0.11 | 8 / 8 |

`check`: 310 - 330 calls a frame (the recursion included), Unity's walk answered true 0 times, 0 mismatches. The
function's 0.10 - 0.11 ms leaves the profile; the frame rate and the animation area move by more than that between
runs of the same build (the scene here is near the display's 60 and the SoC reached 76 C in each run). On by default
for 2017.4.40f1 arm64-v8a (Cuphead, Blasphemous): exact by the vtable proof, `check` clean, the picture the same,
and its cost cut. Not measured on the G350 (no Cuphead 64-bit install there). What is left of the 5.7 ms is the work
listed in the table above; no other exact cut of 0.2 ms or more was found in it.

**The picture check (2026-11-28).** Cuphead's film grain changes every frame and a run's progress follows the frame
rate, so two runs' frames never matched; `CUPHEAD_TEST_DETERMINISTIC=1` (the port's test hook: game time 1/60 s a
frame, `Random` seeded at each level, the grain restarted) with no input inside the level makes a level replay frame
for frame, and `CUPHEAD_TEST_SHOTS=60,300,...,2100` has Unity save those frames. Two runs of the same build give the
same 8 level frames bit for bit (the menus' frames differ: the menu presses are timed by the clock). Against that
build (main 99bf86f + unityanim, defaults), muOS, Platforming_Level_1_2 standing still:

| build, switches | level frames 60 - 2100 equal to the reference |
|---|---|
| the same build again | 8 / 8 |
| origin/main (the census build) with `UA_ENGINE_COUNT=5 UA_DIRECTOR_PREWALK=stats` | 8 / 8 |
| `UA_ANIM_MOTIONX=1` | 8 / 8 |
| `UA_PHYS2D=0 UA_PHYS2D_POOL=0` | 8 / 8 |
| the release's own `ua_host64` (2026-10-31) on the same data | 8 / 8 |

So no host change between the release and main, the 2D-physics defaults included, changes a pixel there. (Frames
of the route itself, every 5 s by wall clock, from title to the results screen: nothing broken.) A report of
"screen bugs" during these runs was another handheld's test (the Knulli's, whose bundles had been built for the
Mac). Every timed run since carries the 8 fixed frames, compared pixel for pixel against the A run's.

### Cuphead 64-bit on the G350: where the frame goes, and two misses (2026-11-29)

The same 64-bit route as above on the BattleXP G350 (dArkOS, RK3326, 4x A35, Mali-G31, 640x480): census2's APK and
libraries with the RC's main OBB, in a test folder. Every run was launched by EmulationStation (a test entry, so
under dArkOS's own `perfmax performance`), silent, `CUPHEAD_TEST_DETERMINISTIC=1` with the 8 fixed level frames, and
the menu presses driven from the log. Level frames 300 - 900 are the plain window: per-thread CPU from `/proc`,
GPU load each second, the `[fps]` lines. `UA_PROF=200` runs for 20 s from frame 900. origin/main 3480e92.

| | G350 run-and-gun (Platforming_Level_1_2) | G350 boss (FlyingGenie) | muOS, the same deterministic run-and-gun |
|---|---|---|---|
| fps | 37.9 | 36.1 | 58.3 |
| frame p50 / p90, frames over 50 ms | 26.6 / 33.5 ms, 5 | 25.6 / 30.7 ms, 2 | — |
| UnityMain CPU, ms a frame | 20.7 | 12.6 | ~17.5 (on a CPU 87.7 %) |
| render thread, ms a frame | 13.6 | 14.0 | — |
| FMOD mixer / job workers, ms a frame | 16.0 / 4.1 | 11.7 / 4.0 | — |
| GPU load | 59 % | 46 % | — |
| lowest MemAvailable, rss, Mali | 325 MB, 523 MB, 146 MB | 258 MB, 591 MB, 217 MB | — |
| SoC, highest | 80 C | 80.8 C | ~76 C |
| UnityMain's largest areas, ms | animation 5.3, waits 3.9, cameras 3.2, coroutines 3.1, Update 3.0, FixedUpdate 2.8, 2D step 2.4 | waits 11.4, cameras 3.2, animation 3.2 | animation 4.5, Update 1.9, FixedUpdate 1.8, 2D step 1.7 |

Run-and-gun is held by UnityMain. The boss is held by the hand-off: UnityMain waits for the render thread
(`CompleteFenceInternal`, ~2 ms a frame) and the render thread sleeps ~40 % of the time. One item is the G350's own:
the futex wake under `Semaphore::Signal` (`JobQueue::ScheduleGroup` -> `CappedSemaphore::Signal` -> `sem_post`)
costs UnityMain 2.0 ms a frame in run-and-gun and 2.7 ms in the boss. That is 8.5 and 17.7 % of its on-CPU samples;
on muOS it is about 4 %. A CPU-only probe on the G350 measured the waker's cost: 11 us to wake one sleeping thread,
29 - 32 us to wake three.

**Miss: `UA_FUTEX_SPIN=50`.** Run-and-gun 37.9 -> 34.4 fps, boss 36.1 -> 36.6, the frames identical. The watching
workers take cores from UnityMain, the render thread and the mixer, and `Semaphore::Signal`'s share grew.

**Miss: `UA_SEM_WAKE` (one sleeper woken a post).** bionic's `sem_post` (and our copy of it) wakes every thread asleep
on the word, because the word keeps no count of them. `UA_SEM_WAKE` counted the sleepers in sem_t's first reserved
word, so that a post wakes one. It was exact: tokens and results were bionic's, `check` found 0 lost wakeups in about
1 M posts on the G350, and a model test of the job queue's pattern passed. But it gave no gain:

| | off | `UA_SEM_WAKE=1` |
|---|---|---|
| run-and-gun, fps over level frames 300 - 900 | 36.1, 34.8 | 36.0, 34.7 |
| the same, UnityMain ms a frame | 21.8, 23.0 | 22.0, 23.1 |
| boss, fps (`[fps]` lines) | 36.2, 37.0, 37.1 | 36.8, 37.0 |
| `Semaphore::Signal`, share of UnityMain's samples (boss) | 14.9 - 18.1 % | 16.3 - 17.2 % |

Why: Unity's `CappedSemaphore::Signal` already counts its waiting workers and posts once per worker it releases.
bionic's single wake-all became one wake per post: the same threads were woken, in more calls, at the same cost.
The code stays on branch `cupg350` (89955e4), not on main.

**The swap wall and `UA_PRESENT_THREAD=full` (2026-11-29, not a default yet).** In the boss, UnityMain is blocked 40 % of
the time in `GfxDeviceClient::BeginFrame`, waiting for the render thread. The render thread is blocked about 35 % of its
time in `SDL_GL_SwapWindow`, where Mali's GBM driver waits for the GPU (the wall `UA_PRESENT_THREAD` fixed for Hollow
Knight). `CompleteFenceInternal` on UnityMain is a job wait, not this. Cuphead draws at the panel's own 640x480, so it
gets a present thread only with `full` (Unity's frame copied 1:1, nearest). G350, A B and B A, `[fps]` lines over
level frames 300 - 900:

| | off | `UA_PRESENT_THREAD=full` |
|---|---|---|
| boss, fps | 37.0, 37.2 | 46.0, 47.1 |
| boss, frame p50 / p90 | 26.6 / 30.9 ms | 20.8 / 27.5 ms |
| run-and-gun, fps | 35.6, 35.3 | 36.7, 37.1 |
| GPU load | 41 - 51 % | 57 - 71 % |
| Mali memory; lowest MemAvailable | 217 MB; 268 MB (boss) | +10 - 13 MB; about 20 MB lower |

The picture:
- The window shows Unity's frame unchanged: a window screenshot (`wshot`) equals Unity's (`shot`) in every run.
- But Unity's own frames change in run-and-gun: 10 - 68 pixels a frame (at most 0.02 %), each off by 1 in a single
  channel, in 2 - 3 pixel clusters over the game area. SSIM (luma, 7x7) is 0.9999996 - 1.0000000. The change is the
  same in every run.
- Ruled out: the formats (the window's EGL config is RGBA 8888, the present thread's framebuffer a GL_RGBA8 texture,
  neither sRGB) and dithering. `UA_GL_DITHER=0` (branch `cupg350`, a measurement: GL_DITHER off on Unity's contexts)
  leaves the window path's frames as they were, and the present thread's still differ by the same pixels. Which pass
  rounds differently is not found.
- The boss's frames differ from frame 60 under `full`, also with no input at all in the level: a foreground plant
  shows at frame 60 in one and not the other, and the genie's projectiles are elsewhere by frame 600. Off runs with
  input already split into two outcomes the same way. So the level's replay follows wall-clock frame pacing, which
  `CUPHEAD_TEST_DETERMINISTIC` (1/60 s of game time a frame) does not cover. Until the replay is identical under any
  pacing, gameplay identity under `full` is not shown, and it is not a default.

**`full` on the H700 handhelds, and the boss replay's split (2026-11-29).** On the fbdev path no present thread can start,
but until now `UA_PRESENT_THREAD` still put glpresent's GL wrappers in (passing every call through). A first Knulli A/B
read run-and-gun 2 fps lower with them (54.1, 54.2 -> 52.2, 52.0 fps, short windows), so they now go in only where the
SDL path can be taken (runtime.md). With that build (G350 and Knulli, the same APK):

| | off | `UA_PRESENT_THREAD=full` |
|---|---|---|
| G350 boss, fps (p50, frames over 50 ms) | 37.97 (25.8 ms, 2) | 48.30 (20.3 ms, 0) |
| Knulli run-and-gun, frames 300 - 1800, fps (wall time / `[fps]` lines) | 54.97 / 55.13, 54.45 / 52.95 | 56.71 / 53.57, 56.41 / 54.60 |
| Knulli run-and-gun, the 8 level frames | identical | identical to off |

On the Knulli the variable now does nothing (the log says so) and the frames are bit for bit the same. muOS (2026-11-29, one pair, run-and-gun): the same log line, the 8 frames identical, 52.6 -> 53.1 fps (`[fps]` lines). The Cuphead launcher sets `UA_PRESENT_THREAD=full` since portmaster-cuphead 44a9db4. **Open (test quality only):** what splits the boss's off runs into two outcomes. Whatever
the earlier 2 fps was, the build now has nothing there to cost it.

The boss's two outcomes, read again with more runs: every `full` run (eight, with and without input, before and
after the test hook below) is outcome 1, the same as the off runs a1G, a3G, e1G, w2G. Same positions on screen;
the difference is rounding: 1 - 9 % of the pixels by 1, at most 88 pixels a frame by 3 - 11 (the sun's glow ring, one
edge at the genie's turban), SSIM (luma) >= 0.99962. The "third outcome" read earlier came from comparing against
outcome-2 off runs. What splits the off runs is still open; the test hook now counts a level's frames from its
scene's load (portmaster-cuphead `cupg350-hooks` f4fb8e5: the Level appears 0 frames after it, so that was not it).
`UA_ICALL_COUNT` with `UA_ICALL_SHOW` shows the boss reading the engine's clock as `Time.get_realtimeSinceStartup`
about 4 times a frame (the port's test hook and helpers) and `Time.get_unscaledTime` once a frame (caller not yet
known). Reading the port's helpers (Decor, AtlasTrim, BlurIdle) found nothing that draws from `UnityEngine.Random`
or switches a gameplay script: they use the wall clock only to decide when to do their work.

**The picture check on these two levels.** Two things are not deterministic, and the comparison (cupg350's
`piccmp.py`) allows exactly these:
- **Platforming_Level_1_2.** Cuphead stands still in the deterministic hold. The edge of an animated foreground leaf
  over the rock right of the tree hollow (screen box (510,350) - (572,398) at 640x480) has 2 - 6 pixels that differ
  by 1 in about one run in six, also between two runs of the same build. A frame passes if at most 8 pixels differ,
  all inside that box and none by more than 1; anything else fails.
- **FlyingGenie.** The run has two outcomes. Each repeats bit for bit, and runs of the same build land in either
  (switch off: two runs in one, one in the other; on: one in each; `check`: both runs in the second). They part at frame 60
  around the player's plane: the first input seems to reach the level one frame apart. The press log is the same
  in every run. A boss run passes only if it equals one of the two outcomes exactly.

### FMOD's mixer in Cuphead: the SFX reverb (2026-11-29)

On the G350 FMOD's mixer thread took 16.0 ms of CPU a frame in run-and-gun and 11.7 in the boss (42 - 50 % of a core;
muOS 41.6 and 34 %). Whose cost is it? muOS, `UA_PROF=200` on `FMOD*`, `SLES*` and UnityMain, 20 s from level frame
900 of each level (census2's route):

| | run-and-gun | boss |
|---|---|---|
| FMOD's mixer, on a CPU | 41.6 % of a core | 34.3 % |
| ours: the silent output's thread (`SLESNone`), the stream thread | 0.5 - 0.8 %, 3.3 % | the same |
| `ASfxDsp::DoDSPProcessing` (FMOD Ex's I3DL2 reverb: the AudioMixer's "SFX Reverb") | 39.3 % of the mixer's samples | 39.2 % |
| Vorbis decoding (`fmod_tremor_*`, `decode_*`, `CodecVorbis`) | ~20 % | ~13 % |
| `FMOD::DSPFilter::read` itself (the DSP graph's walk: pointer chasing over the units) | 8.9 % | 10.3 % |
| Unity's AudioMixer fader and ducking, FMOD's compressor, flange, EQ, lowpass | 2 - 4 % each | the same |
| the resamplers (`FMOD_Resampler_*`) | 0.7 % | 1.1 % |

So the output path is not the cost (nothing of ours above 1 %), and a native output rate would save at most the
resamplers' 1 % while changing every sample (the mix and its effects run at the output rate). Unity 2017.4 starts
FMOD with `FMOD_INIT_NORMAL` (flags 0: no `VOL0_BECOMES_VIRTUAL`), 48 kHz, linear resampling.

**The reverb.** FMOD's code (read from the 2017.4.40f1 arm64 disassembly) is scalar and keeps each of its 46 delay
indices in the object: per frame each one is loaded, decremented, masked and stored, and every gain and ramp flag is
reloaded per frame and per line; about 700 instructions a frame at an IPC well under 1 on the in-order A35/A53. It adds
+-1e-15 to the input first (denormal guard), so silence going in is not silence inside and no "skip when silent" is
exact. `UA_FMOD_REVERB` (runtime.md) computes the blocks whose parameters did not change (all but the snapshot
transitions' ramps: 28 of ~146,000 in a 17 min run) with the same IEEE operations in the same order: stretches in which
no ring buffer wraps, the state in registers, the eight late lines and the butterfly matrix four lanes at a time
(`x + g*y` and `x - g*y` both made and the lanes chosen), no contraction into fused multiply-adds (FMOD has none),
A53 scheduling.

**Exactness.** (1) A harness maps FMOD's own DoDSPProcessing and BlockProcessInput bytes from libunity.so and runs them
against ours from the same random states (2, 3, 4, 6, 8 channels, in-place buffers, dry 0 and not, channel masks,
the biquad on and off, odd block lengths, buffer wraps, ramp blocks between): 2,280 blocks, 0 bytes different in the
object, any delay line or the output, on the G350 (A35), muOS (A53) and in the arm64 container. (It cannot run on
macOS: FMOD's code uses x18, which Darwin reserves and clears.) (2) In the game, `UA_FMOD_REVERB=check` runs FMOD's
function and ours on every steady block from the same state and compares everything byte for byte: G350, title, slot
select and Platforming_Level_1_2 for 17 minutes (35,145 frames): 146,254 blocks, 0 mismatches. A boss run (FlyingGenie, with 60 s in the pause menu) and a run-and-gun run with a pause: 35,653 and 43,991 more, 0 mismatches; FMOD's own code took the 315 and 313 ramp blocks of their scene loads and pauses. In all 225,898 blocks, 0 mismatches.

**Speed.** The same bench (one reverb, 512-frame stereo blocks): muOS (A53, idle clock) 2,408 -> 820 us a block (2.9x). In the game:

| G350, A B B A, the port's `UA_PRESENT_THREAD=full`, level frames 300 - 1800 | `UA_FMOD_REVERB=0` | ours (default) |
|---|---|---|
| run-and-gun, fps (wall time over the window / `[fps]` lines) | 38.85 / 38.14, 37.31 / 36.78 | 37.67 / 37.80, 37.75 / 37.57 |
| run-and-gun, p50 / p90, frames over 50 ms | 25.0 - 25.9 / 32.6 - 34.2 ms, 4 and 6 | 25.2 - 25.4 / 32.6 ms, 9 and 6 |
| run-and-gun, FMOD's mixer, ms of CPU a frame | 17.4, 18.6 | 14.6, 14.7 |
| boss, fps (wall / `[fps]`) | 47.11 / 47.23, 46.76 / 46.56 | 47.21 / 47.49, 44.04 / 47.26 |
| boss, p50 / p90, frames over 50 ms | 20.4 - 20.8 / 26.1 - 27.0 ms, 4 and 0 | 20.0 - 20.1 / 26.6 - 27.5 ms, 0 and 3 |
| boss, FMOD's mixer, ms of CPU a frame | 11.5, 11.8 | 9.5, 10.1 |
| UnityMain, render thread, memory, temperatures | the same within run to run | the same |
| the 8 level frames | | identical to the A run's in all four (both levels) |

The mixer loses 17 - 19 % of its CPU (2 - 3.5 ms a frame, 5 - 8 % of a core): the reverb's own share, which is in
ua_host now. The frame rate does not move. Run-and-gun is held by UnityMain and the boss by the render thread's
hand-off; neither is waiting for a core the mixer took. On by default: it is exact and it takes CPU and heat off a
power-limited handheld. It is not a frame-rate fix. Not looked at for 6000.0 (Hollow Knight's 64-bit build): it needs
that libunity's own rows, and its FMOD's layout read again.

**What is left in the mixer** (G350, the ours runs): Vorbis decoding (FMOD's Tremor: `decode_map`,
`decode_packed_entry_number`, `mdct_backward`, each 4 - 6 % of the mixer, the rest spread out), the DSP graph's walk
(`DSPFilter::read` 6 %, `DSPConnectionI::mix` 4.5 %), Unity's fader (4.9 %, a gain ramp plus metering) and FMOD's
flange, compressor and EQ (2 - 3 % each). None of them is above a few hundred microseconds a frame, and the reverb's
result says that even a whole millisecond of mixer CPU does not show in these two levels' frame rates.

### The 32-bit-only hooks on the 64-bit players (2026-11-28)

When armhf went (tag `last-armhf`), eight libunity speedups went with it because their rows were only for the ARMv7
players. Before porting any, each was measured on the 64-bit players. The figures are UnityMain milliseconds a frame,
all from muOS profiles at 500 Hz: the census runs (Hollow Knight King's Pass and City of Tears, Gungeon's Breach and four
fights, Blasphemous's first level) and the Cuphead 64-bit runs, with libunity samples named from the symbol lists;
the call counts come from device runs (`UA_ICALL_COUNT`, `UA_MONO64_INVOKE_STATS`).

| 32-bit switch | what it cut | HK 6000.0 | Gungeon 2017.4.27 | Blasphemous 2017.4.40 | Cuphead 2017.4.40 | decision |
|---|---|---|---|---|---|---|
| `UA_SCRIPT_FIND` | `FindRuntimeScript`'s walk | 0 | 0 in five fight profiles | 0 | 0 | not ported: no samples on arm64 |
| `UA_INV_MEMO` | `InvertMatrix4x4_Full` / `General3D` | 0.08 | 0.04 - 0.11 | 0.06 | ~0 | not ported: under 0.1 everywhere (the 32-bit memo kept 74 % of the calls) |
| `UA_PROPERTY_ID` | `Shader.PropertyToID`'s map lookup | ~0 (a span call in 6000) | 0.05 - 0.06 whole call; 31 - 38 calls a frame | ~0 | 0.08 - 0.1 whole call | ported, opt-in: under 0.1 |
| `UA_BEH_EMPTY` | calls of empty Update / LateUpdate / FixedUpdate | (`UA_NATIVE_BEH`) | ~2 a frame (54 of ~41,000 invokes a second in a fight) | — | — | not ported: nothing to leave out |
| `UA_BEH_PREFETCH` | the behaviour loop's misses | on (`UA_PREFETCH` beh) | `CallUpdateMethod` 0.19 - 0.31 self | 0.36 - 0.41 | 0.19 - 0.22 | not ported: prefetches move the misses, they do not remove them (UnityMain census above) |
| `UaHost::LayersInScene` | Gungeon's `unoccluded-empty` camera | — | the camera's render 0.6 ms (below) | — | — | ported, opt-in (2017.4.27f1 and 2017.4.40f1) |

**`UaHost::LayersInScene` on Gungeon's 64-bit player** (bench APK: fixed seed, no damage; the Forge's busiest room,
`gurun.sh`, muOS). Without the call (the 64-bit player until now, and by default) the patch renders the Unoccluded camera every frame:
Mono throws its missing-method error and the patch catches it.

- **Exact.** `UA_LAYER_QUERY=check`: 2,941 questions in the fight, 2,872 of them answered empty (97.7 %). Unity's own
  `IsNodeVisibleFast` found no node in any of those 2,872 (0 wrong), and nothing was kept at 1 needlessly (0 kept). In
  the Breach and menus the layer is occupied: 1 empty answer in 26,983.
- **The skipped renders draw nothing.** In one run with `UA_LOCKSTEP=hash`, `UA_FRAME_HASH` and the game frozen 10 s
  into the fight (`UA_LOCKSTEP_FREEZE`), `UA_LAYER_QUERY=toggle:7` switched every 7 frames between our answers and
  always 1, so the camera rendered in every other block of 7 frames. 1,114 empty answers were given as 1. The 1,846
  frozen frames (1,079 - 2,924) show two pictures, alternating in runs of 7 - 8 and 29 - 32 frames: a blinking element
  on a cycle of about a second. Each run of the long picture spans four or more switches, so the renders the patch
  leaves out change no pixel.
- **Speed**, two A/B pairs: the call itself costs 0.04 ms (`UaHost:LayersInScene` 0.2 %).

| run | fps over the route | UnityMain on a CPU, ms a frame | `Camera.Render` inclusive, ms | `Pixelator.RenderGame_Combined`, ms |
|---|---|---|---|---|
| A1: `UA_LAYER_QUERY=0` (the camera renders) | 50.96 | 19.34 | 4.43 | 5.09 |
| A1: on (the camera is skipped) | 52.76 | 19.16 | 3.83 | 4.50 |
| A2: on | 52.69 | 19.17 | 4.06 | 4.79 |
| A2: `UA_LAYER_QUERY=0` | 52.40 | 18.46 | 4.32 | 5.00 |

The camera renders take 0.26 - 0.60 ms less a frame (0.43 mean; the armhf build measured 0.40 by call site).
UnityMain's total and the frame rate stay inside the runs' spread: +1.8 and +0.3 fps over the route, and the second
pair's UnityMain is 0.7 ms lower with the camera rendering. So the switch is exact but off by default
(`UA_LAYER_QUERY=1`). A gain has to show on the G350, the main-thread-bound one, before it can become a default.

## The wake layer across Unity versions (census, 2026-11-30)

The single exact cuts inside libunity have run out, so the next work rewrites whole layers that every Unity version
shares. The first census looked at how the threads sleep and wake, at the libc boundary our host owns.

**Every version reaches the kernel the same way.** The Android players of 2017.4.40f1, 2018.4.36f1, 2019.4.8f1,
2019.4.40f1, 2020.3.49f1, 2021.3.16f1 and 2022.3.36f1 all import `sem_post` / `sem_wait`, `syscall` (futex),
`pthread_cond_*`, `sched_yield` and `nanosleep`, and so does 6000.0.61f1. Unity 2017.x's job queue sleeps on bionic's
semaphore (`CappedSemaphore::Signal(n)` posts n times; the loader's `sem_*`, runtime/loader/hybris_compat.c). Baselib's
job system (2022.3's and 6000.0's players; 6000.0 read from its disassembly) gives each worker lane a futex word of its
own and wakes a sleeping lane with `FUTEX_WAKE` 1 through the `syscall` import (runtime/host/futex.c's wrapper). Which
primitive each line uses, from the call sites in the armeabi-v7a players' libunity (GNU objdump: calls to the PLT
entries; `syscall` calls whose first argument is 240, `__NR_futex`):

| player | `sem_post` / `sem_wait` call sites | `syscall` call sites (futex) | job threads seen at run time |
|---|---|---|---|
| 2017.4.40f1 | 7 / 6 | 8 (0) | Cuphead: "Worker Thread" x 3 asleep in `sem_wait` |
| 2018.4.36f1 | 4 / 3 | 10 (2) | (not run) |
| 2019.4.8f1, 2019.4.40f1 | 2 / 2 | 14 (6) | (not run) |
| 2020.3.49f1 | 2 / 2 | 14 (4) | (not run) |
| 2021.3.16f1 | 2 / 2 | 18 (7) | (not run) |
| 2022.3 (DFU's arm64 player) | 1 / 1 | 12 | "Job.Worker 0-2" + "Background Job" in futex waits |
| 6000.0.61f1 (Hollow Knight, arm64) | 2 / 2 | 18 | "Job.Worker 0" + "Background Job" in futex waits |

So 2017.4 sleeps its job workers on bionic semaphores only, from 2018.4 Baselib's futex calls appear, and from 2019.4 the
semaphore is down to two call sites; whichever a 2018.4 - 2021.3 game's job queue uses, both paths are ours (the loader's
`sem_*`, futex.c's `syscall`), so a change at this layer reaches every line. Neither
kernel has the syscall trace events (G350 4.4.189, muOS 4.9.170: no `raw_syscalls`), so the census reads per-thread
`/proc` counters (CPU split user/system, context switches, `schedstat`'s wait for a core where the kernel keeps it: muOS
yes, G350 no), every process's CPU (kernel threads too), `UA_FUTEX_STATS` (now with the semaphore's posts, wakes and
sleeps, and the monotonic clock where the G350 cannot read the timer) and `UA_PROF`.

**muOS (RG34XX-SP), one run each:**

| | Cuphead 2017.4.40f1, Platforming_Level_1_2 (55 - 58 fps) | Hollow Knight 6000.0.61f1, the lockstep record's King's Pass (display-held 60) |
|---|---|---|
| UnityMain's wake calls | ~1,300 a second (`sem_post` wake-all), 2.1 threads woken each, 12.6 - 14.7 us | 1,300 - 1,500 `FUTEX_WAKE` 1 a second, 12 - 28 us each; 25 - 35 % woke nobody |
| share of UnityMain in `syscall` (profile) | 4.0 % | 9.2 % |
| the job workers | 3 workers, each asleep ~900 times a second (50 a frame in all); 73 % of their CPU is the futex path; runnable but waiting for a core 20 % of the time (10.5 ms a frame summed) | 1 worker (the port's `-job-worker-count 1`): 850 sleeps a second, 44 % of its CPU in the futex path |
| UnityMain waiting for a core | 7.4 % of its time (1.3 - 1.5 ms a frame) | 2.5 % |

On the G350 the same wakes cost about three times as much: in cupg350's run-and-gun profile (present thread on)
`syscall` is 10.3 % of UnityMain's samples (about 2 - 2.8 ms a frame), the largest self function there. A waker's cost
measured alone (`wb2`, three sleepers on one word, the cores busy): muOS 4.6 us to wake one, 9.8 us for three at once,
13 us for three one at a time; with the sleepers pinned to a core each 3.6 / 7.5 / 9.2 us.

**`UA_SEM_WAKE=handoff` (runtime.md), muOS, A B B A, the deterministic run-and-gun, level frames 300 - 1800:**

| | off | handoff |
|---|---|---|
| fps (wall time over the window) | 56.41, 56.50 | 56.10, 52.84 |
| UnityMain, ms of CPU a frame | 14.90, 14.97 | 14.65, 15.11 |
| the workers: CPU / waiting for a core, ms a frame | 3.45 / 10.45, 3.49 / 10.75 | 4.61 / 5.39, 4.69 / 5.80 |
| posts: the poster woke one / left its wake to one in flight; hand-offs (threads woken) | | 150,338 / 158,260; 78,213 (148,669) |
| lost wakeups (`check` in the tests), the 8 level frames | | 0; identical to the first off run's in every run |

Half of the posts no longer make a system call and the workers wait for a core half as long, but on muOS the frame
rate does not move (the poster's saving there is ~0.3 ms a frame); on the G350 (below) neither. Placing UnityMain on a core of its own with the existing `UA_AFFINITY`
(`UnityMain:3 *:0-2`) did not cut its wait for a core (2.0 / 1.7 against 0.8 / 1.8 ms a frame): threads Unity starts
from UnityMain carry that name until they rename themselves and were put on its core too, so placement has to happen
when a thread is made, not by polling.

**`UA_SEM_WAKE=handoff` on the G350** (Cuphead, the same run-and-gun window, the port's `UA_PRESENT_THREAD=full`; two
holds, A B B and A B: the closing A of the second could not run, EmulationStation did not launch it):

| | off | handoff |
|---|---|---|
| fps (wall time over the window) | 37.45, 39.01 | 37.95, 38.27, 37.34 |
| UnityMain, ms of CPU a frame | 24.46, 23.35 | 23.75, 23.95, 24.29 |
| job workers, ms of CPU a frame | 4.77, 4.55 | 5.67, 5.53, 5.61 |
| UnityMain's sleeps a frame | 5.8, 5.3 | 3.6, 3.5, 3.5 |
| posts that left their wake to one in flight; hand-offs (threads woken) | | about half the posts; 143,000 - 151,000 (274,000 - 288,000) a run |
| the 8 level frames | | identical to the off runs' in every run |

The wakes move (UnityMain sleeps less, the workers pay +0.9 ms), but the frame rate and UnityMain's CPU stay inside the
G350's run-to-run spread (about 1.5 fps and 1 ms): no gain shown, so it stays an option.
(These G350 runs, and the GL thread's below, were polled over a new ssh login every 5 s and sampled Mali's memory with a
`sudo` every second while timed, in A and B runs alike: extra CPU and preemptions in every run, fixed in the scripts
since; the verdicts compare runs that all carried it.)
On the other lines it is inert, as the call sites say: Hollow Knight 6000.0 in game made 23 semaphore posts in a whole
run with it on (no hand-off), DFU's 2022.3 player 484 (no hand-off; its job workers post once a second), both at their
usual frame rates (muOS).

**Placement at a thread's creation (2026-11-30).** `UA_AFFINITY` now gives a new thread the `*` rule at its start and a
named rule only once it renames itself (runtime.md), so only the real UnityMain lands on its core. muOS, the same A B B A:
fps 56.93, 55.37 off against 53.21, 55.68 with `UnityMain:3 *:0-2`; UnityMain's wait for a core 1.18 / 1.67 against
1.93 / 1.74 ms a frame. It does not drop: UnityMain sleeps about six times a frame (its job waits, the frame pacing), and
the wait after each wake-up, plus the handheld's own processes (input, hotkey, audio scripts, kernel workers), is what
`schedstat` counts; our own threads were not what kept it from its core. A tool, not a default.

**`UA_FUTEX_SKIP` in game (Hollow Knight 6000.0, muOS, the City bench of the 64-bit rehearsal's save, `UA_FUTEX_STATS`):**
the render thread's wakes 4,892 -> 1,938 a second (2,965 left out), UnityMain's 3,380 -> 2,298 (1,106 left out), the
threads they woke about the same (913 / 1,009 and 782 / 731 a second), no requeue or PI operation seen (no switch-off),
50 - 52 fps as before. About 4,000 system calls a second fewer, ~0.15 ms of CPU a frame across the two threads: too
little to show in the frame rate here. Its proof, test_futex's stress mode, passed 1 h in the arm64 container (164 M tokens)
and 100 min on the RG34XX-SP in 20-minute holds (five of 44 M tokens each), with no stall; a skip made to
leave out a wake with one sleeper fails it in 3 s. It stays an option: the gain is too small to show.

## The render thread and GL submission: the GL thread on Cuphead (2026-11-30)

Second in the census's ranking of common costs: Unity's render thread, at the GLES boundary every player reaches only
through ua_host's wrappers (glrec.c wraps every GLES 3.2 entry point, from Khronos' headers). On the G350 Cuphead's
render thread spends 15.8 - 16.7 ms a frame, 57.6 % of it inside Mali's driver; Hollow Knight's (6000.0, muOS) 15.5 ms,
38.6 % in the driver; DFU's 2022.3 player 13.7 ms. The redundant-state filter was measured before (`UA_GL_STATE`, exact,
no gain: the driver's cost is in the draw call), so the exact lever left is where the driver calls are made: ua_host's
GL thread (`UA_GL_REC=thread`; `auto` takes it where the present thread runs), Hollow Knight's G350 default, never tried
on Cuphead. On muOS (sanity, run-and-gun): it runs, ~400 calls a frame all held and submitted once at the swap, the 8
level frames identical, Unity's render thread 4.53 -> 1.59 ms with 3.17 ms on the GL thread.

G350, the boss (FlyingGenie, level frames 300 - 1800, about 30 s, `UA_PRESENT_THREAD=full`), A B B A:

| | off | `UA_GL_REC=auto` (the GL thread) |
|---|---|---|
| fps (wall time over the window) | 50.18, 49.02 | 50.22, 51.67 |
| render thread / GL thread, ms of CPU a frame | 15.79 / -, 16.20 / - | 4.25 / 9.57, 4.40 / 9.47 |
| UnityMain, ms of CPU a frame | 14.27, 14.72 | 15.11, 15.13 |
| GPU load (devfreq, each second of the window) | 70 - 99 % at 520 MHz | 64 - 100 % |
| the 8 level frames | | identical to both off runs' |

No gain shown (the lower B run is 0.04 fps above the higher A run; every run has the same 4.8 s stall in the window,
and the steady seconds after it are alike, p50 18.4 - 19.8 ms). With the present thread the boss is held by the GPU, not
the render thread, and run-and-gun by UnityMain (24 ms of CPU a frame), to which the recording adds ~0.6 ms. For
Cuphead on the G350 the layers every Unity version shares in ua_host (wakes, the present thread, the GL thread) are
used up; what is left is UnityMain's own work in run-and-gun and the GPU in the boss.

## Shader programs: compiles, links and Unity's binary cache

```sh
tools/device/profbench.sh <game folder> cold UA_GL_PROGLOG=1     # after emptying <game folder>/data/cache/UnityShaderCache
tools/device/profbench.sh <game folder> warm UA_GL_PROGLOG=1     # the next launch, with the cache the first one filled
pmu-dev hitchsum <run>/run.log --glprog
```

`UA_GL_PROGLOG=1` (runtime/host/glhooks.c) times each `glCompileShader`, `glLinkProgram`,
`glProgramBinary` (with the link status the driver gives the loaded binary) and `glGetProgramBinary`
on the thread that makes it, with the time since the first frame (the clock of the `[hitch]` lines),
and at the first frame logs the driver's program binary formats and whether its EGL has
`EGL_ANDROID_blob_cache`. Nothing else changes. `pmu-dev hitchsum --glprog` puts the calls into the
frames of over 100 ms they ended in.

Unity's GLES backend keeps a program binary cache: a program it links is read back with
`glGetProgramBinary` and written to `<temporaryCachePath>/UnityShaderCache/<hash>`, and the next
time that source is wanted it is loaded with `glProgramBinary` instead of compiled. ua_host gives the player
`data/cache/` as that path ([android-data.md](android-data.md)), so the cache lives next to the
saves, and turns it off only for `UA_SHADER_DUMP` / `UA_SHADER_OVERRIDE` (a dumped or overridden
source must be compiled). Under `UA_GL_REC=2` it stays on: the frame graph keeps each cached binary's
framebuffer-fetch verdict (`data/cache/ua_glrec_fetch.txt`), so it need not see the sources again.

Hollow Knight on the RG34XX-SP (2026-11-02, the 32-bit game set up by `pmu`, the 1 GB options of
its port; the walk-and-attack plan of [compat/games.md](compat/games.md), 40 s measured): the driver
(Mali-G31, r20p0-01rel0) has one program binary format, `0x8f61` (`GL_MALI_PROGRAM_BINARY_ARM`), and
no `EGL_ANDROID_blob_cache`. Two launches of the same save, the first with the cache folder emptied:

| | first launch (no cache) | second launch |
|---|---|---|
| programs made, all on `UnityGfxDeviceW` | 52 compiles 394 ms, 26 links 2,248 ms (the longest 500, 395, 245, 214, 160 ms) | 26 binary loads 105 ms (25 of 0.5 - 1.4 ms, one 86 ms), every one accepted; no compiles |
| the title screen's load (one frame) | 8,295 ms, 214 ms of it programs (7 links) | 7,777 ms, 4.7 ms (7 loads) |
| King's Pass's load (its two longest frames) | 6,418 + 2,120 ms, 1,653 ms of them programs (12 links) | 5,821 + 1,605 ms, 94 ms (11 loads) |
| walking right, attacking and jumping (50 s of frames) | no program made | no program made |
| the cache afterwards | 27 files, 3.5 MB (a `version` file and one per program) | the same 27 files |

A cache from another driver, made by changing each binary's header (the 20 bytes after Mali's
`MPB2` magic: its checksum and build hash) before a third launch: the driver refused all 26 binaries
(link status 0), Unity compiled and linked each program from its source again (52 compiles 750 ms,
26 links 5,247 ms, in the same load frames), read each new binary back for its cache (26
`glGetProgramBinary`), and the game reached King's Pass as usual. A driver update therefore costs one slow launch, not a broken program.

So the cache works under ua_host: a launch after the first loads every program in about 1 % of
the time the first spent compiling and linking it, and all of that work falls inside loading
frames, never in play. The game makes the programs of a scene while it loads it; the walk, with
its slashes, jumps and the first effects of their pools, made none in either launch. The 0.1 - 0.9 s
frames in a player's first fights ([compat/games.md](compat/games.md)) are therefore not shader
compiles: the first instantiations of pooled effects remain the suspects. A ua_host program binary
cache of its own (hooks on `glLinkProgram` / `glProgramBinary`, or `EGL_ANDROID_blob_cache`, which
this driver lacks) would repeat what Unity does; it was not built. What is left on a first launch
is about 2.6 s of driver work spread over the title's and the first level's loads (the cache could
be filled once at the end of a setup instead: not done). The two walks ran at 53.6 and 56.2 fps
(185 and 55 frames over 25 ms): with no program made in either, that is the handheld's state (the
second run had about 270 MB more in swap and 115 MB more memory available), not the cache.

The hitch sampler's own cost: with `UA_HITCH_TRACE=50 UA_HITCH_THREADS=UnityMain,UnityGfxDeviceW`
the same first launch took 1,560, 1,411 and 1,184 ms for the three longest links (500, 395, 245
without it), and the walk began with ten frames of 0.3 - 8.7 s with the CPUs at their lowest clock
and the sampled threads often not answering (samples about 100 ms apart instead of 20; probably
one stopped thread holding what the other waits for). The second launch, sampled the same way,
walked at once. Time program work with `UA_GL_PROGLOG`, not with the sampler, and read a sampled
frame's length only as an upper bound.

### `Shader.WarmupAllShaders()` at a load's black frame: rejected (Enter the Gungeon, 2026-11-28)

A tester's first visit to a room links its programs in the fight (G350: 52 links, 241 ms). The candidate: call
`Shader.WarmupAllShaders()` on the frame whose picture is a floor load's black fade (gungeonpatch's
`GameManager.UaLoadBlack`), from a test-only bench hook. muOS, RC 64-bit, Bullet Hell's busiest room, the program
cache emptied before each run (`data/cache` kept on the computer and put back), `UA_GL_PROGLOG=1`:

| | links in the run | links after the warp (ms) | fight fps | >100 ms a min | longest | lowest MemAvailable | `data/cache` after |
|---|---|---|---|---|---|---|---|
| plain | 285 | 19 (1,191 ms) | 46.3 | 2.6 | 205 ms | 268 MB | 72 MB, 285 programs |
| warm-up at the black frame | 957 | 4 (172 ms) | 43.9 (10 s measured) | 0 | 37 ms | 173 MB | 240 MB, 957 programs |

The call took 59 s on the black frame: Unity 2017.4's GLES warm-up builds every variant of every loaded shader,
not the ones the floor draws (3.4 times the programs), holds about 95 MB more (the driver's programs), and the cache
it writes does not fit a nearly full card. Not adopted; the shipped answer stays the host's program cache
(`UA_GL_PROGCACHE`), which makes a room's links once per handheld. A warm-up limited to the variants a floor draws
would need a per-game list, which a port may not ship (it is derived from the game's data).

### Program binaries across Unity versions (2026-11-30)

Cold launch (the data folder's caches emptied) against warm launches, the RG34XX-SP with muOS, `UA_GL_PROGLOG=1`;
the warm launches once with `UA_GL_PROGCACHE=1` and once with Unity's own cache alone:

| game, Unity | cold: compiles, links | warm, Unity's cache alone: links | warm with `UA_GL_PROGCACHE`: links (from the host's cache) | picture |
|---|---|---|---|---|
| Cuphead, 2017.4 (Mono) | 236 (0.95 s), 118 (5.25 s) | 0 (201 binaries loaded, 0.16 s) | 0 (0) | title frames identical; boss frames depend on where the scripted press lands |
| Hollow Knight, 6000.0 (Mono) | 62 (0.21 s), 32 (1.11 s) | 0 (32 loaded) | 0 (0) | not checked: its lockstep replay is not pixel-repeatable from run to run (warm against warm differs in 8 - 10 % of pixels: particles) |
| Daggerfall Unity, 2022.3 (IL2CPP) | 44 (0.16 s), 22 (0.92 s) | 1 (25 ms) | 0 (1) | identical |
| Enter the Gungeon, 2017.4, the G350's r13p0 driver (above) | | about 150 a launch, 10 s | 0 after the first launches | |

Unity's own cache does its job on these three: a warm launch links nothing, and the host's cache is never asked
(Unity loads its binaries without a link). The host's cache takes what Unity's leaves: a program a launch on
Daggerfall Unity, half of Gungeon's. It costs nothing measurable where it is not used (a cold launch's 118 links in
5,254 ms with it, 5,236 without), so every launcher turns it on (porting.md). Cuphead's title load went from 12.3 s
cold to 5.4 s warm, the rest being the port's own code warm-up.

A cached binary reaches the driver only when its file is whole (runtime.md, `UA_GL_PROGCACHE`). Checked on the
handheld with Daggerfall Unity (Unity's cache removed before each warm launch, so every program came to the host's):
one file's last byte flipped and one cut 100 bytes short gave `checksum does not match` and `length does not match
the file`, both linked from source and stored again, the other 20 loaded; the next launch loaded all 22; the
picture the same in all three. The same on the BattleXP G350 (its Mali-G31 driver r13p0, the H700's r20p0): the two
damaged files caught the same way, 20 then 22 loaded, the pictures identical. Size on the card: a program binary is 8 - 9 KB here, but muOS's exFAT card gives every
file a 128 KB cluster (22 programs: 2.9 MB for each of the two caches; the G350's card 368 KB for the same 22), so a game of a few hundred programs takes tens
of MB a cache; the host's cache stops storing at `UA_GL_PROGCACHE_MB` (128) counted in the card's blocks. A store's write is not the GL thread's any more: in a learning run on muOS (111 programs stored, Cuphead's title)
the files took 4,586 ms to write, one of them 4,523 ms, while reading the binaries back took 1 ms in all; the writes
now go to the host's writer thread (runtime.md).

## GPU, pass by pass

`UA_GL_TRACE=<s>` logs one whole frame every `<s>` seconds ([runtime.md](runtime.md)): its passes
(each `glBindFramebuffer` of a draw framebuffer starts one), per pass the framebuffer and size,
whether it starts with a clear or an invalidate (else a tiler loads the old contents), draws and
vertices (index counts), blits and copies, and the GPU time of each pass (`UA_GL_TRACE_GPU`, default
3: the host waits for the GPU at each pass's end, so passes run one at a time and each carries
about 0.3 ms of submission and start-up on the RG34XX-SP; the frame's first pass also carries the
vsync wait). `UA_GL_TRACE_START=<s>` puts the first traced frame past the menus: a traced frame
is a long one, and a plan's `steady:` step waits for a second without long frames.
`UA_GL_TRACE_DRAWS=<n>` then lists the frame's draws one by one with their programs' source hashes
(the file names `UA_SHADER_DUMP` writes), samplers and textures, and depth, stencil and blend state:
which shader each full-screen pass is, and whether a pass's depth/stencil buffer ever matters; and each draw's vertex,
index and uniform-block buffers with the frame's buffer writes (whether a draw reads the same data every frame). A
dumped shader's uniforms and samplers (`_GrabTexture`, `_Bloom`, `_RgbTex`, ...) name it; the
game's Shader assets (UnityPy: `m_ParsedForm.m_Name`, `m_PropInfo`, the passes' `m_Type`, 2 = a
grab pass) confirm which.

Two things to check before reading a trace: that the frame is the scene meant (a plan's `shot`
step, then look at `shot-<n>.ppm`: a Hollow Knight plan that stopped one press short measured the
main menu for a day), and that the timings come from the clock the game runs at (`freq.log`: the
Mali's governor moves between 600 and 696 MHz).

### Hollow Knight, King's Pass (6000.0, 64-bit)

Reaching it from a cold start takes the menu's own load, then Start Game and the save slot; the
64-bit build reaches the save with 40 - 50 MB of memory available and swaps while it loads (one
load took 30 s), so the bench's memory watchdog line is lowered:

```sh
export DEVICE=adb ARCH=arm64 UA_PAD_NAME='Xbox Wireless Controller' UA_MEM_MIN=20 MEASURE=25
export PLAN='log:find GameCameras; hitch:2500; steady:3; sleep:2; press:0:a; sleep:6; press:0:a; sleep:6; press:0:a; hitch:2000; steady:5; shot'
tools/device/profbench.sh /userdata/uatest/hk64 trace UA_GL_TRACE=4 UA_GL_TRACE_START=90 MEASURE=40
```

(the third press lands while the save loads when the second one already started it). One frame:
24 passes, about 90 draws (`glDrawElements`, two `glDrawElementsBaseVertexOES`), 13,500 indices.
The GPU time per pass, median of 72 traced frames (serialized; each includes about 0.3 ms of
submission and start-up):

| passes | what | ms |
|---|---|---|
| 576x360 x6 | the background layer's camera (7 sprites) into its own target, a two-iteration separable blur (4 passes), the result back into its target | 2.4 + 4.7 + 0.6 |
| 720x480 | two black bars into the window (the picture is 720x450) | 1.0 |
| 720x450 x4 | the scene: clear, the blurred background, ~50 sprites and particles (the game's dynamic batches: 2970 and 3948 indices) | 3.8 + 3.2 + 6.0 + 5.7 |
| 720x450 x3 | between those: three grab passes (blend-mode sprites: screen, overlay, vivid light, each `GrabPass {}`), each a full-screen copy of the scene's colour texture by Unity's internal blit program into another framebuffer | 0.8 + 0.7 + 0.8 |
| 180x112 x5 | bloom: downsample, two blur iterations | 1.9 |
| 720x450 x2 | bloom composite, colour correction (`_RgbTex` curves) | 0.9 + 1.3 |
| 720x450 | brightness/contrast back into the scene's target, then the HUD (14 draws) | 1.5 |
| 720x450 | the result copied into the window | 1.2 |

About 36.6 ms serialized, about 29 ms of GPU work once the per-pass overhead is taken off; the
frame takes 32.7 ms (30.6 fps) and UnityMain is on a CPU 80 % of it: the GPU and the main thread
are both near their limits here. Each grab pass makes the camera leave its framebuffer and come
back: the Mali stores its colour and depth/stencil buffers and loads them again. The depth/stencil
buffer never changes after its clear (the sprites test depth with writes off, the stencil
operations keep), so `UA_GL_DSCLEAR` (runtime/host/glopt.c, on by default) clears it again
instead of loading it: 30.6 -> 32.4 fps (two runs each; the main menu, 6 grab passes a frame,
36.1 -> 38.7; the 32-bit build in King's Pass 31.8 -> 32.5, one run each). Exact: the buffer gets
the values it holds.

What did not pay, or is not exact:

| change | result |
|---|---|
| invalidate the grab copy's target before Unity's blit (it overwrites every pixel; exact) | 36.1 -> 36.2 (menu): the copy's load is not what costs |
| invalidate the depth/stencil buffer when the camera leaves its framebuffer (not exact if the depth texture is read later) | nothing over `UA_GL_DSCLEAR` (38.7 -> 38.6, menu): the stores are cheap, the loads were not |
| no grab copies at all (a measurement: the blend-mode sprites read a stale texture) | menu 36.1 -> 41.4 (+14 %), 41.7 with `UA_GL_DSCLEAR` |
| the blend-mode shaders read the framebuffer instead (`GL_ARM_shader_framebuffer_fetch`, `gl_LastFragColorARM`, through `UA_SHADER_OVERRIDE`) with the grab copies left out | menu 41.8 (+16 % over no change); King's Pass 32.4 -> 35.0 - 35.3 (+8 % over `UA_GL_DSCLEAR`), screenshots that differ no more than two of the same run a second apart. Not exact: sprites of one batch that overlap see each other (with the grab, the picture before the batch), and the fetched colour is mediump. As a data change: `shaders.grab_fetch` ([shaders.md](shaders.md#blend-modes-without-grabpass-copies-grab_fetch-opt-in); `"always"` for this device's ARM-only driver) |
| a window without depth/stencil (an EGL config with none; the two bars write the window's depth, nothing reads it; Android's "Disable Depth and Stencil" player setting does the same) | King's Pass 32.6 -> 32.8 (two runs each): noise |
| GL_EXT_disjoint_timer_query per pass | the driver's answers cannot be right (0 ms for most of the scene's passes): `UA_GL_TRACE_GPU=3` instead |

### Hollow Knight's blur and particles on 1 GB handhelds

Not vanilla: the options here change the picture (never the game play). They were measured for
handhelds with 1 GB of RAM and are now the port's Low picture on every handheld (porting.md, "The Low
picture at launch"). The background blur is the
largest single piece of the GPU frame above (the background camera, its 4-pass blur and the copy
back: 7.7 ms of 29). The game itself has two lighter settings in Options, Video: **Shader Quality**
(`ShaderQuality` in its PlayerPrefs; Medium, the default, blurs in two pass groups of two passes,
Low in one; High turns the background camera off and gives the blur planes their own GrabPass blur
material, `UI/Blur/UIBlur`, the heaviest) and **Particle Effects** (`VidParticles`; Low halves the
emission and the particle count of the systems the developers tagged with `ReduceParticleEffects`).
Two mods go further: Destalta's [NoBlur](https://github.com/Destalta/NoBlur) deactivates every
GameObject named like a blur plane at each scene load, Clazex's
[NoParticles](https://github.com/Clazex/HollowKnight.NoParticles) turns off the emission of nearly
every particle system, with a short list of exceptions for attacks. asmpatch's `hk-blur` (opt-in,
tools/asmpatch/README.md "Reductions") gives the blur's choices at run time,
`ASMPATCH_HK_BLUR=low|half|half,low|off`: the game's own two-pass blur, the background camera and
blur at half resolution (288x180), both, or no background camera and no blur, the blur planes
hidden and the background drawn sharp by the scene's camera (NoBlur's look, without deactivating
GameObjects by name: `LightBlurredBackground` does nothing and `BlurPlane` hides its renderer). A later
word, `off,hide`, also stops the scene's camera at the blur plane ([what a room's scenery
costs](#what-a-rooms-scenery-costs-hollow-knights-greenpath-on-the-g350-2026-11-12)).

**Measured** (King's Pass in game, the 64-bit build on its Mono route with the patched assemblies,
`UA_MONO64_MANAGED`, PlayMaker's optimizations in every run; each run from a cool handheld,
`devlock.py cool`, 30 s measured after the save's load, two shots a second apart; 2026-10-24). The
GPU's clock moves between 600 and 696 MHz in these runs, so the table gives its average and the
frame rate per 100 MHz too, which compares runs only while the GPU holds the frame:

| variant | fps | GPU MHz (avg; share at 696) | fps per 100 MHz | UnityMain on a CPU | resident / available MB | static pixels that differ from the first base run (of them by 1 - 3 of 255; at most) |
|---|---|---|---|---|---|---|
| as it is (two runs) | 34.4, 33.5 | 645 (47 %), 624 (33 %) | 5.33, 5.37 | 87, 85 % | 746 / 42, 734 / 43 | the second base run: 2.8 % (99 %; 35): particles, foliage |
| Shader Quality Low (the game's own setting, through its PlayerPrefs) | 36.4 | 652 (55 %) | 5.58 (+4.5 %) | 90 % | 740 / 43 | 19.2 % (94 %; 100): the background a little less blurred |
| `ASMPATCH_HK_BLUR=low` | 35.8 | 635 (40 %) | 5.64 (+5.4 %) | 88 % | 738 / 45 | 19.2 % (94 %; 20); against the game's own Low 2.0 %, as two base runs: the same picture |
| `ASMPATCH_HK_BLUR=half` | 37.8 | 603 (6 %) | 6.27 (+17 %) | 94 % | 745 / 42 | 31.5 % (81 %; 41): the background more blurred, its shapes softer |
| `ASMPATCH_HK_BLUR=half,low` | 37.6 | 678 (84 %) | 5.55 | 94 % | 742 / 43 | 25.1 % (94 %; 41): nearer the base picture than `half` (fewer passes over the larger texels) |
| `ASMPATCH_HK_BLUR=off` | 40.0 | 657 (59 %) | 6.09 (+14 %) | 90 % | 730 / 46 | 38.8 % (59 %; 32): the background sharp |
| every particle system stopped at the level's start (a measurement, not an option) | 35.1 | 654 (60 %) | 5.37 (+0.4 %) | 82 % | 729 / 43 | 2.0 % |

Reading it. Every blur reduction pays: the game's own Low (two passes) about +5 %, half resolution
or none +10 - 16 % (one run each). From about 38 fps on the main thread holds the frame instead of
the GPU (UnityMain on a CPU 94 % with `half` and `half,low`; the Mali then idles part of the frame
and its clock rises to 696 MHz without the frame rate following), so `half,low` gains no more than
`half`, and `off` (40.0) is close to what this build's main thread allows. In memory none of them
gains much: the blur's own targets are small (the 576x360 colour and 32-bit depth texture and its
three temporary 576x360 targets, about 5 MB, a quarter of it with `half`); the resident size of the
runs spreads by 17 MB (729 - 746) and the available memory stays at 42 - 46 MB, `off` at the top of
both. The choice for a 1 GB handheld is a picture choice: `low` keeps the game's own look (its
Low setting), `half` costs some of the background's shapes, `off` shows a sharp background the
game was not drawn to show. None touches the game play: the blur planes and the background camera
draw scenery behind the level (only `LightBlurredBackground` reads them; nothing else in the game
looks for the `BlurCamera` it makes), and with `off` the Knight walks King's Pass, jumps and walks
back, the background moving with the camera and the tutorial's prompt showing, and the log has no
exception but the absent store plugins' (GOG Galaxy, Steam's ticket library), as every run's.

**Particles cost King's Pass nothing that can be measured**: with every particle system of the
level and of the camera rig stopped and cleared when the level starts (a measurement build, not
kept), 5.37 fps per 100 MHz against 5.33 and 5.37 without. So no particle reduction is built. What
one would take away, read from the game's own data (UnityPy, the level files; names as the game has
them):

| scene | particle systems | tagged `ReduceParticleEffects` (the game's own Low halves them) | what a NoParticles-style switch would also take away |
|---|---|---|---|
| King's Pass (`Tutorial_01`) | 186 | none | the dust that falls from each stalactite before it drops (`Dust Fall`, 8), the doors' and walls' break dust and rocks, the cut grass, the chest's and tablets' glows |
| Forgotten Crossroads (`Crossroads_01`) | 54 | 4: `Particle System dots`, three `wispy smoke` | rocks, grass, `Charge Dust` |
| Hornet (`GG_Hornet_1`) | 10 | 3: `Particle System BG`, `Particle System FG`, `dream_particle_03` | `Attack Pt` (2), `Summon Pt`, `Pt Blast 1`, `Pt Blast 2`: her attacks' effects |
| Mantis Lords (`GG_Mantis_Lords`) | 9 | none | all nine: `Pt Dash`, `Pt Land`, `Attack Pt`, `Pt DU`, `Pt UD`, the lords' dashes, dives and landings |

The mod's exceptions (attacks of a few bosses, by GameObject and scene name) do not cover the
Mantis Lords' or Hornet's effects nor the stalactites' warning dust: such a list is no proof that
the game plays the same. The developers' own tags are the decorative systems (dots, wispy smoke,
background and foreground motes), which their Particle Effects setting already reduces in the
game's menu.

### Hollow Knight's post chain as one pass (fused_post + hk-post)

Opt-in, not exact by a rounding step. The frame ends with three full-screen image effects in a row
(the table above: the bloom composite 0.9 ms, the colour curves 1.3, brightness/contrast 1.5 at
720x450, serialized), each a blit of the one before into a temporary of its own. The converter's
`shaders.fused_post` writes one program that computes all three from the scene, the bloom texture
and the curves texture, rounding between the stages as the 8-bit stores did, and appends it to the
brightness shader as a pass named `PMUNITY_FUSED_POST`
([shaders.md](shaders.md#post-processing-chains-as-one-pass-fused_post-opt-in)); asmpatch's `hk-post`
with `ASMPATCH_HK_POST=fused` makes the three components draw that pass instead of their own
([tools/asmpatch/README.md](../tools/asmpatch/README.md#reductions): the bloom keeps its small blur
passes and skips its composite, the curves skip their blit, the brightness draws the fused pass from
the scene; fused only while all three run in order every frame).

**Measured** (2026-10-25, the 32-bit build, King's Pass, `tools/device/profbench.sh`, 25 s after the
save's load, every run from a cool handheld, two static shots a second apart; the data of the
shipped 1 GB profile with the fused pass added, the APK with the PlayMaker optimizations, `hk-blur`
and `hk-post`; A and B interleaved inside one hold):

| setting | base | `ASMPATCH_HK_POST=fused` |
|---|---|---|
| passes a frame (`UA_GL_TRACE=4`, 12 traced frames each, 600x375 picture in a 600x400 window) | 16 | 14: the two temporaries' passes gone |
| the chain's GPU time, serialized (median) | 0.62 + 0.90 + 1.17 ms (the last with the HUD's 13 draws) | 2.19 ms (one pass with the HUD) |
| the whole frame, serialized (median) | 23.5 ms | 22.7 ms |
| the 1 GB profile (`UA_RENDER_SIZE=600x400 ASMPATCH_HK_BLUR=low UA_GFX_JOBS=legacy`): fps; GPU MHz avg | 52.7 (traced); 683 and 49.4; 598 | 52.7 (traced); 662 and 53.7; 682 |
| UnityMain / render thread on a CPU (those runs) | 92 / 70 %, 91 / 68 % | 90 / 68 %, 87 / 68 % |
| 720x480 with `ASMPATCH_HK_BLUR=low UA_GFX_JOBS=legacy`: fps at 696 MHz | 42.8 | 42.6 |
| 720x480, the game's own blur, no graphics jobs (GPU-bound): fps at 696 MHz | 39.9 | 40.1 |
| static pixels differing from a base run (of them by 1 - 3 of 255; largest), 600x400 | 2.5 % (99.6 %; 22): a second base run | 4.2 - 4.3 % (99.6 %; 24 - 40); two fused runs 1.7 % (40) |

Reading it. The fusion works as designed: `Material.FindPass` finds the appended pass by its
`m_State.m_Name` (the pass count falls, so the name lookup the parked `hk-blur fast` branch also
counts on is confirmed), the picture is the game's within a rounding step (about 2 % more of the
static pixels differ by 1 - 3 than between two base runs; nothing larger than the runs' own
particle noise), and the render thread has a little less to do (70 -> 68 %). But it does not pay
in frames: the Mali-G31's full-screen RGBA8 store and load at this size cost about 0.25 ms each
(the two passes that disappear took 0.62 and 0.90 ms serialized, about 0.3 ms of which is each
pass's submission), while the fused pass costs about 1 ms more than the brightness pass did (three
textures and the three stages' arithmetic per pixel, with the HUD's draws on top), so the GPU frame
loses about 0.5 - 0.8 ms of 23 - 27, within the run-to-run noise even where the GPU holds the frame
(39.9 -> 40.1 at 696 MHz); in the 1 GB profile the main thread holds it (UnityMain 87 - 92 %). It
stays an opt-in that a port may try where a game's chain is longer or its passes larger; it does
not go into Hollow Knight's `[runtime_lowmem]`. Not tried: `quantize: "none"` (fewer operations, a
picture a step or two further from the game's), and the blur drawn twice in one pass from the
parked branch (two more 576x360 passes gone; the same name lookup, the same small store costs, so
the same small gain is to be expected).

### Sprites' transparent texels (King's Pass, 2026-10-23)

A sprite is drawn as a mesh, and the mesh covers texels of alpha 0 too: their fragments are
rasterized, shaded, sample the texture and are blended like the others. Where the texture sample's
alpha is exactly 0 such a fragment cannot change the picture under the scene's blend states: the
`Sprites/Default`-style shaders premultiply in the shader and blend One/OneMinusSrcAlpha (rgb and
alpha 0: dst stays), `tk2d/BlendVertexColor` blends SrcAlpha/OneMinusSrcAlpha, the additive
particles SrcAlpha/One, the blend-mode sprites discard below 0.01; nothing in these passes writes
depth or stencil (the stencil operations keep). (Not every shader: the darkness overlay adds a dither and a cutout term whatever
the texel.) A mesh cut down to the texels that can show would skip those fragments. How many are
there?

**Counted on the handheld.** `pmu-dev deadfrags shaders <dump> <trace run.log> <dir>` turns
every fragment shader of a `UA_GL_TRACE_DRAWS` frame that samples `_MainTex` at a varying into a
counter: each fragment adds one code to red when the sample (the same texture, sampler and UV as
the game's, so the GPU's own bilinear footprint decides) has alpha exactly 0, to green otherwise;
the blend state each is drawn with makes that an exact sum (`1,1-sa` adds; `sa,1-sa` with alpha
1/255 adds one code and keeps the others below 127; `sa,1` adds). The post effects become copies
(`--copy`), the background copy and the darkness overlay add to blue (`--mark`), the HUD's own
shaders write nothing (`--hide`); `pmu-dev deadfrags sum` adds a run's screenshots up. Four shots of the
scene, 64-bit build, the whole 720x450 picture (leaving the HUD's box out, 4 % of it, moves the
shares by 0.1 point):

| fragments of the scene passes | full-screen layers | sampling only alpha 0 |
|---|---|---|
| every sprite, particle and blend-mode sprite | 6.98 | 0.56 (8.0 %) |
| of them `Sprites/Lit` (the material of 2,645 of the level's 2,946 SpriteRenderers: its art) | 3.14 | 0.37 (11.6 %) |
| `tk2d/BlendVertexColor` (the two large batches: the floor's dark fill) | 0.27 | 0.00 |
| the rest: `Sprites/Default`, the knight, particles, the three blend-mode sprites | 3.57 | 0.19 (5.3 %) |
| marked: the blurred background's copy (opaque) and the darkness overlay (full screen) | 2.00 | - |

The background camera's 7 sprites (576x360, blurred afterwards), counted with the blur passes as
copies (`--copy`) and the background copy passing the counts through (hand-written), less the
counts above: 1.44 of its layers, 0.11 of them dead (7.5 %). The counters were in every pixel's
range (at most 6 dead and 17 live fragments a pixel), the four shots agree within 0.2 %.

**Offline, from the converted data** (UnityPy; the King's Pass level's SpriteRenderers use 203
distinct sprites, all of them Unity's Tight meshes, packed into SpriteAtlases; the ASTC pages decoded
exactly in both of the GPU's decode modes, FP16 and UNORM8, a texel counting as transparent only when
both give 0; one mip level, bilinear, clamped): 17.9 % of the meshes' texel area has a bilinear
footprint of four alpha-0 texels. Unity's tight outlines are coarse (a fan of a few large triangles
over the gaps between stalactites, grass blades and leaves), so that area lies inside the outline,
in the gaps. A cut mesh needs a margin (UV interpolation is not exact to the texel, and the hardware
quantizes bilinear weights): with one texel around every texel that can show 15.0 % is left, cutting
at 8x8-texel blocks (a mesh of a sensible vertex count) 7.9 %, dropping only whole triangles that lie
in the dead area 0.1 %. On screen the dead share is smaller than in texel area (11.6 % of the
`Sprites/Lit` fragments): the sprites that cover most of the picture are the large, mostly opaque
layers.

**What it could save.** With every one of those fragment shaders discarding at once (a measurement,
`UA_GL_TRACE=4`), the four scene passes take 6.2 ms instead of 17.7 ms, the background camera's
pass 0.8 instead of 2.3; that run's GPU was at 504 MHz against 696 (less work: the governor clocked
down; the blur passes take 1.37 times as long), so at the same clock about 4.7 and 0.6 ms. The
sprites' fragment work beyond rasterization is thus about 13 ms a frame, 1.85 ms per full-screen
layer in the scene (1.2 per layer of the 576x360 target), and the dead fragments' share of it about
1.05 + 0.13 = 1.2 ms: **about 4 % of the 29 ms GPU frame for a mesh that followed every texel with
no margin at no cost.** Scaled by the offline ratios, a one-texel margin leaves about 1.0 ms (3.4 %),
a mesh cut at 8x8-texel blocks about 0.5 ms (1.7 %); at the warm handheld's 600 MHz cap (33.3 fps)
that is 34.7 and 34.0 fps at best, before the extra triangle edges (along every edge a mesh gains inside
the sprite the 2x2 quads are shaded for both triangles) and vertices are paid for. Below the 5 % worth
building.

**Not built**, for three reasons besides the size:

- *It is not bit-exact.* Unity computes a sprite's UVs at load from its vertex positions (the stored
  UV channel is zeros; `SpriteRenderData::CalculateUVsIfNeeded` -> `RecalculateUVs`: `(pos.xy *
  uvTransform.xz + uvTransform.yw) / texture size`, mirrored inside the atlas rect for flipped
  packing), so new vertices get UVs of the same affine map; but a pixel inside a new, smaller triangle
  interpolates its UV from other vertices than before, which can round differently in the last bits,
  and where that moves a bilinear weight by one step the colour can change by one code (expected, not
  measured: no tightened data was made). Only dropping whole original triangles keeps every remaining
  pixel's interpolation, and that is 0.1 % of the area.
- *The sprites' other uses are safe, the material is not.* Sprite bounds (culling, the sort point)
  come from the sprite's rect and pivot, not its vertices (6000.0's player: `SpriteRenderer::
  GetSpriteBounds` -> `Sprite::GetBounds`, which reads scalar fields only), physics shapes are separate data; but which shader draws
  a sprite is decided at run time (Animator sprite swaps, scripts that set sprites or materials), and
  the rule above holds only for shaders whose output vanishes with the texel's alpha (the darkness
  overlay's does not). A converter step would have to prove that for every material a sprite can be
  drawn with.
- *Vertices cost the main thread.* Unity batches sprites on the CPU (every vertex transformed and
  copied each frame), and King's Pass's main thread alone allows only about 49 fps: a finer mesh moves
  work from the GPU to the next limit.

### Six more GPU-bound games, pass by pass (2026-10-23)

The games of [games.md](compat/games.md#handheld-benches-rg34xx-sp-2026-10-23) that the GPU holds below 60 fps, traced
where their bench plans get (`tools/device/profbench.sh` from a first launch, `data/` cleared; the plans below),
`UA_GL_TRACE=3 UA_GL_TRACE_GPU=3` (8 - 10 traced frames, the median of each pass; each pass carries 0.15 - 0.3 ms of
the serialized timing's start-up, so a frame's sum is above its real GPU time, most where there are many small
passes), then `UA_GL_TRACE_DRAWS=3000` with `UA_SHADER_DUMP` for the draws, their programs and buffers. The GPU ran
at 696 MHz in every run (`freq.log`).

| game | where | plan (`PLAN`) | fps | passes, draws | serialized GPU |
|---|---|---|---|---|---|
| Arthur's Nightmare (2017.3.1f1, built-in forward) | the 3D room after the cutscene | `sleep:25; shot; press:0:ptr=0.87/0.925 0.5:a~0.3; sleep:12; shot; sleep:40; shot` (`UA_POINTER=1`) | 12.9 | 7, 163 | 81.9 ms |
| Phasing Gun (6000.6.2f1, URP 17) | first scene | `sleep:30; shot` | 11.8 | 9, 68 | 88.9 ms |
| The Third Eye (2022.2.15f1, URP 14) | first scene | `sleep:30; shot` (`UA_POINTER=1`) | 31.9 | 35, 342 | 38.4 ms |
| Chapéu de Papel (2022.3.62f3 macOS build, Metal programs, URP 14) | title menu | `sleep:30; shot` | 33.4 - 36.7 | 3, 22 | 26.2 ms |
| White Mirror (2021.2.9f1, URP 12, 2D renderer) | in game (split screen) | `sleep:25; shot; press:0:a~0.3; sleep:15; shot` | 43.1 | 22, 25 | 30.4 ms |
| Cell Machine (2019.3.14f1 Windows build, D3D11 programs, URP 7) | level 1 | `sleep:20; shot; press:0:ptr=0.5/0.595 0.5:a~0.3; sleep:4; shot; press:0:ptr=0.29/0.38 0.5:a~0.3; sleep:8; shot` (`UA_POINTER=1`) | 53.7 | 22, 29 | 23.8 ms |

(Chapéu's title cycles its backgrounds and animates its paper: 33.4 - 36.7 fps between runs of the same build.)

#### Arthur's Nightmare, the 3D room

| passes | what | ms |
|---|---|---|
| 720x480 RGBA8 + depth | the outline effect's source: 10 objects | 1.4 |
| 1024x1024 depth | the spot light's shadow map (14 draws) | 2.8 |
| 720x480, 2x MSAA (`EXT_multisampled_render_to_texture`, RGBA16F; D24S8 renderbuffer) | the camera: each object drawn three times, the base pass (Standard: light probe proxy volume, two reflection probes, occlusion; 8 samplers, ~200 statements) and two additive light passes (the spot light with its shadow map and cookie, ~180 statements; a point light, ~110); 132 draws, 84,000 indices | 65.2 |
| 720x480 RGBA16F | the outline image effect (10 fetches, 130 statements) | 5.0 |
| 720x480, the MSAA target | the effect's result copied back into the camera's target | 4.2 |
| 720x480, 2x MSAA RGBA8 | 2017.3's own back buffer of its MSAA present (msaafix.c): the copy, a stencil clear, the UI (3 quads) | 1.2 |
| 720x480 window | the present blit (the window is loaded first: 2017.3 invalidates nothing) | 1.9 |

#### Phasing Gun, first scene

| passes | what | ms |
|---|---|---|
| 4096x4096 D24, four 2048x2048 cascades | main light shadows: 30 draws of 1,000 indices into 64 MB of depth (4 bytes a texel), written back whole | 17.0 |
| 720x480 RGBA16F + D32S8 | depth and normals prepass (13 draws) | 1.6 |
| 720x480 RGBA8 | SSAO: the occlusion (blue noise, 18 fetches, 485 statements) | 40.3 |
| 720x480 x3 | SSAO's three bilateral blurs (5 fetches, 60 statements each) | 4.7 + 4.6 + 4.2 |
| 720x480 R11G11B10F + D32S8 | the opaque pass: 14 draws of URP Lit (Forward+: a light loop, the reflection probe atlas; 95 texture calls and 1,170 statements in the program) | 13.9 |
| 360x240 | the opaque texture's downsampled copy (nothing in the frame samples it) | 0.7 |
| 720x480 window, 4x MSAA | the final blit, a depth/stencil clear, the UI (5 quads) | 1.5 |

#### The Third Eye, first scene

Two cameras: A renders the room into a 503x288 texture that the UI shows, B is the player's view.

| passes | what | ms |
|---|---|---|
| 1x1 x4 | URP's empty shadow maps (nothing casts shadows), a clear each | 0.2 |
| 503x288 RGBA16F + D32S8 | A: depth and normals prepass (106 draws) | 1.1 |
| 1024x32 RGBA8 | the colour grading LUT ([below](#the-colour-grading-lut-drawn-again-ua_gl_memo)) | 2.4 |
| 503x288 x4 | A: SSAO, the occlusion (14 fetches, 630 statements) and three blurs | 0.6 + 1.9 + 1.9 + 1.8 |
| 503x288 | A: opaque (109 draws, URP Lit with the SSAO texture) | 1.3 |
| 251x144 ... 7x4 x16 | A: bloom (prefilter, six down/blur pairs, five upsamples) | 2.8 |
| 503x288 | A: uber post (bloom, LUT, grain) | 2.5 |
| 720x480 RGBA16F + D32S8 | B: depth and normals prepass (48 draws) | 1.5 |
| 720x480 x4 | B: SSAO, the occlusion and three blurs | 1.1 + 4.3 + 4.3 + 4.0 |
| 720x480, 4x MSAA (`EXT_multisampled_render_to_texture`, R11G11B10F) | B: opaque (50 draws) | 3.6 |
| 720x480 window, 4x MSAA | the final blit, a stencil clear, the UI (A's picture, the crosshair) | 2.1 |

SSAO is 19.7 ms of the 38.4 (both cameras); its blurs cost three to four times its occlusion pass (the occlusion
returns early for most of the dark room's pixels, the blurs do not).

#### Chapéu de Papel, title menu

| passes | what | ms |
|---|---|---|
| 1024x32 RGBA8 | the colour grading LUT ([below](#the-colour-grading-lut-drawn-again-ua_gl_memo)) | 2.7 |
| 720x480 sRGB RGBA8 + D32S8 | the camera's target: cleared, nothing drawn into it (the menu is UI) | 0.2 |
| 720x480 window | the uber post blit of that target, a depth/stencil clear, the UI: a full-screen watercolour background (6 fetches, 54 statements) and about 17 paper-textured images (5 fetches, 84 statements each) | 23.2 |

#### White Mirror, in game

Split screen: two cameras of 720x240 with the same chain.

| passes | what | ms (each camera) |
|---|---|---|
| 1024x32 RGBA16F | the colour grading LUT, drawn by both cameras ([below](#the-colour-grading-lut-drawn-again-ua_gl_memo)) | 2.5 |
| 720x240 R11G11B10F + D32S8 | the camera's target cleared, a 4x4 white light texture (no 2D lights) cleared, the target again (its colour loaded), 3 - 5 sprite draws | 0.4 + 0.1 + 0.9 |
| 360x120, 720x240 x5 | depth of field (Bokeh): downsample, circle of confusion, prefilter, the bokeh blur (a 42-tap loop), postfilter, composite | 0.4 + 0.8 + 0.5 + 5.4 + 0.5 + 0.8 |
| 720x240 of the window | uber post into its half of the window (the window is loaded: no invalidate), then the UI | 2.0 / 3.6 |

#### Cell Machine, level 1

| passes | what | ms |
|---|---|---|
| 1024x32 RGBA8 | the colour grading LUT ([below](#the-colour-grading-lut-drawn-again-ua_gl_memo)) | 2.5 |
| 720x480 R11G11B10F + D24S8 | the scene (4 draws) | 1.0 |
| 360x240 ... 5x3 x19 | bloom | 5.2 (most of it the per-pass start-up) |
| 720x480 window | uber post (lens distortion, chromatic aberration with three distorted samples, bloom, vignette, grain, LUT: 9 fetches, 215 statements), the UI (4 draws) | 14.2 |

#### What the tiler and the driver could do without

Looked for in these traces, with what was found:

| candidate | found |
|---|---|
| multisampled renderbuffers resolved by `glBlitFramebuffer` | none: every MSAA target here (Arthur's 2017.3 camera and back buffer, The Third Eye's camera) is a texture attached with `glFramebufferTexture2DMultisampleEXT`, resolved in tile; the windows of The Third Eye and Phasing Gun are 4x multisampled EGL surfaces (their quality level's MSAA, as the desktop's back buffer), resolved at the swap. No blit in any traced frame |
| Unity's DontCare load actions reaching the driver | they do, from 2019.3 on: URP's passes begin with `glInvalidateFramebuffer` of colour, depth and stencil. 2017.3 (Arthur) invalidates nothing. Loads that remain: White Mirror's camera target re-entered after a pass that only cleared it (twice a frame, 720x240 R11G11B10F), its window halves and Arthur's present blit (the window, 1.4 MB), The Third Eye's SSAO results (R8, a Load action) |
| depth copies | none (URP's depth prepasses write the depth textures directly) |
| redundant clears | none whole; mid-pass depth/stencil clears of the window after the final blit (The Third Eye, Chapéu, Phasing Gun; URP 14 - 17) and of Arthur's targets, which a tiler does as a full-screen write: not timed apart (Phasing Gun's whole window pass, blit, clear and 5 UI quads at 4x MSAA, is 1.5 ms) |
| render targets larger than needed | none provable: Phasing Gun's 4096x4096 shadow atlas is its URP asset's setting, every cascade drawn into |
| passes the window path adds | Arthur (2017.3 with MSAA): its MSAA present path's copy into its own back buffer and the blit into the window, 3.1 ms of 77; the later players draw the last pass straight into the window |
| the same pass drawn again with the same inputs | URP's colour grading LUT, every frame in four of the six: `UA_GL_MEMO`, below |

#### What limits them

Measured per pass (`UA_GL_TRACE=3 UA_GL_MEMO=0`) with two kinds of fragment shaders put in through
`UA_SHADER_OVERRIDE`, made from the run's `UA_SHADER_DUMP` by `pmu-dev flatshaders` (measurements, never
settings: the pictures are wrong): **flat**, every fragment shader writing a constant (what is left is vertex work,
rasterization, blending, the tile loads and stores), and **notex** (`--notex`), every texture lookup replaced by an
expression of its coordinate (the arithmetic stays, the fetches go; Bifrost runs the two side by side, so a pass
that takes as long without its fetches is arithmetic-bound). A notex shader whose branches or loops depend on what it
fetched runs other paths (Phasing Gun's and The Third Eye's SSAO occlusion took 52 and 83 ms): those passes are read
from the flat run and the shader's static counts (lookups and scalar operations of `main()`, counted from the dumped
source). The Third Eye's flat run had the GPU at 336 MHz (the governor's choice for the lighter load): its flat
numbers are halved below to compare at 696.

| game | pass | ms | flat | notex | lookups, scalar ops | limited by |
|---|---|---|---|---|---|---|
| Phasing Gun | shadow atlas (depth only) | 17.0 | 18.5 | 17.1 | - | memory: 64 MB of depth written a frame, ~3.8 GB/s |
| | SSAO occlusion | 40.3 | 0.4 | (other paths) | 18, ~900 | arithmetic (the G31's two cores make about 5.6 G fused multiply-adds a second at 696 MHz: 900 operations over 345,600 pixels is 28 - 56 ms of them, as many fuse or not) |
| | SSAO blurs (3) | 13.5 | 1.2 | 7.3 | 5, ~150 each | half fetches, half arithmetic |
| | opaque, URP Lit Forward+ | 13.9 | 1.5 | 12.6 | 95 (in a light loop), ~1,700 | arithmetic |
| | frame | 88.6 | 24.4 | | | fragment shading 72 % of the GPU's time, the shadow atlas's writes 19 % |
| The Third Eye | LUT | 2.4 | 0.1 | 2.5 | 10, ~500 | arithmetic |
| | SSAO occlusion x2 | 1.8 | 0.6 | (other paths) | 14, ~1,240 | arithmetic, where it does not return early |
| | SSAO blurs x6 | 18.1 | ~1.6 | 12.5 | 5, ~150 each | fetches and arithmetic about evenly |
| | uber post (camera A) | 2.5 | 0.2 | 2.0 | 7, ~300 | arithmetic |
| | opaque passes (4x MSAA in B) | 4.9 | ~3.7 | 6.0 | 7, ~530 | vertex and raster work as much as shading (flat leaves 75 %) |
| | frame | 37.3 | ~13 | | | fragment shading about two thirds |
| Arthur's Nightmare | forward pass, three passes a pixel | 65.2 | 14.4 | 60.0 | 8, ~430 (base); 8, ~320 (spot); 3, ~210 (point) | arithmetic: about 46 ms; fetches ~5; the rest raster, 2x MSAA RGBA16F writes and the additive passes' blending |
| | outline effect | 5.0 | 0.9 | 2.4 | 10, ~260 | fetches and arithmetic about evenly |
| | copy back into the MSAA target | 4.2 | 4.0 | 4.1 | 1, - | the write into a 2x MSAA RGBA16F target, not its shader |
| | frame | 81.7 | 25.6 | 73.1 | | fragment shading 69 % |
| Chapéu de Papel | the UI over the window | 23.2 | | | 5 - 6, 75 - 130 per image | by its counts (not run flat): overdraw of textured full-screen layers, fetches and blending ([shaders.md](shaders.md#what-costs-what-on-a-mali-g31-rg34xx-sp): about 0.7 ms a layer and fetch) |
| White Mirror | bokeh blur x2 | 10.9 | | | 43 (a 42-tap loop), ~60 | by its counts: fetches |
| Cell Machine | uber post | 14.2 | | | 9, ~430, 36 transcendentals | by its counts: arithmetic |

What would pay, from this: in the 3D games, fragment arithmetic, which only fewer or cheaper operations change
(mediump, fewer SSAO samples, lower SSAO or shadow resolution: the game's settings, none of them the same picture);
Phasing Gun's 4096x4096 shadow atlas is a fifth of its frame in memory writes alone (a 2048 atlas would quarter them:
a setting, not the same shadows). The tile loads left in these frames are few and small (above) and the stores are
of targets read later: the exact runtime win in them was the pass drawn again with the same inputs.

#### The colour grading LUT drawn again: `UA_GL_MEMO`

Every URP game with post-processing draws URP's colour grading LUT every frame: a 1024x32 texture (32x32x32 entries),
one full-screen draw of LutBuilderLdr/Hdr (10 fetches, 200 - 420 statements: white balance, channel mixer,
lift/gamma/gain, curves, tonemapping), 2.2 - 2.4 ms of GPU work at 696 MHz; White Mirror's two cameras draw it twice.
Its inputs are the volume settings, which do not change while the camera does not move through volumes: the draw
writes the pixels the texture already holds. `UA_GL_MEMO` (runtime/host/glmemo.c, on by default) leaves such a draw
out. It follows passes that begin by invalidating the only attachment of their framebuffer (a single-sampled texture;
URP's DontCare load action) and keys the pass's first draw: everything its pixels depend on (blending off and no
depth or stencil attachment, so not what is under it): the program, the state that affects rasterization and the
colour write, the uniform values read back, the sampled textures and samplers by a count bumped at every write into
them, the bytes of the uniform blocks and of the vertex and index data, the call's arguments, the target. When the
next such pass comes for that texture, nothing wrote the texture since and the first draw's key is the same byte for
byte, neither the draw nor the pass's invalidate is sent: the texture keeps what the draw would write. The URP
versions draw the LUT three ways, all followed: URP 14's procedural full-screen triangle (The Third Eye, Chapéu),
URP 12's full-screen mesh with its per-draw constants in a uniform buffer (White Mirror: 2021.2 writes them into
a new 656-byte buffer for each such draw), URP 7's blit quad, its vertex and index buffers mapped and written again
every frame (Cell Machine); such buffers are compared by the bytes of a shadow copy (buffers of at most 4 KB and
uniform buffers from their first write, others from their second). White Mirror's depth-of-field
circle-of-confusion pass is left out too: it reads a depth texture its 2D renderer never writes (Unity's default
texture), so it draws the same every frame.

Exactness. By construction the draw is left out only when its target holds its output. `UA_GL_MEMO=check` draws
every draw that would be left out and reads its target back before and after it: The Third Eye 1,092 such draws in
1,200 frames, White Mirror 356 (the in-game frames of a run that check mode's read-backs slow to 12 fps), Chapéu de
Papel 746 in 1,200, Cell Machine 920 in 1,200, and with the final build again 794, 298, 735 and 1,048; every one wrote
the same pixels as the texture held (`0 other ones`). Screenshots of the A/B runs differ only where two baseline runs differ from each other (The
Third Eye: a dithered vignette that changes every frame, 33 - 51 of the 50,400 pixels of the picture's centre by
up to 9/255 in both comparisons; Chapéu: its animated paper).

On the handheld (one session each, off, on, off, on; the GPU at 696 MHz every second):

| game | off | on | the LUT's pass (serialized trace) |
|---|---|---|---|
| The Third Eye | 31.8, 31.8 (steady seconds 32.1) | 33.4, 33.5 (steady 34.5): **+7.5 %** | 2.4 ms |
| Chapéu de Papel | 36.7, 36.4 | 37.2, 39.5: **+5 %** (its animated title varies by more than that from run to run) | 2.7 ms |
| Cell Machine | 53.6, 53.5 (steady 53.8) | 58.5, 58.7 (steady 59.6, the refresh rate): **+11 %** | 2.5 ms |
| White Mirror | 43.1, 43.1 (steady 43.4) | 53.6, 53.6 (steady 53.9): **+24 %**; both cameras' LUT and their depth-of-field circle-of-confusion pass, which reads a depth texture the 2D renderer never writes (Unity's default texture) | 2 x 2.5 + 2 x 0.8 ms |

Every run started at CPU 47 - 48 C and GPU 50 C (`devlock.py cool`; The Third Eye's and Chapéu's before that rule,
at 63 - 67 C, the GPU at 696 MHz every second all the same).

Not left out: a LUT whose volume settings change (a camera moving through volumes, an animated colour adjustment)
gets a new key each frame and is drawn as before; after three keys in a row that do not repeat, keys are made again
only after 4, 8, ... 512 frames (a target that gets new storage, a render texture pool's next one, starts over at
once). The key is read back with about 60 - 100 GL queries on the render thread, once a frame for each such target.

What it costs where nothing is left out: Hollow Knight's King's Pass (32-bit; its passes that begin with an
invalidate are blurs, bloom and grab copies whose inputs change every frame), eight runs interleaved in both orders
(off on off on, on off on off): 35.3 fps without, 35.0 with (the runs' spread is 34.6 - 35.9, the GPU's share at 696
MHz 53 - 80 % from run to run), its render thread 58.8 against 61.3 % of a core. Shadow copies of mapped writes cost it
a tenth of the render thread's time at first (its sprite batches are flushed through mappings, write-combined memory
that is slow to read: 63 -> 73 %, 35.0 -> 34.1 fps): mapped writes are now copied only into small buffers a keyed draw
reads.

## Rendering smaller: the display engine's scaler (`UA_RENDER_SIZE`)

Every game below 60 fps on the handheld is limited by the Mali's fragment work, which falls with the
pixel count. The H700's display engine scales its layers in hardware, so a window smaller than the
panel, shown through it, costs the GPU and the CPUs nothing more. `UA_RENDER_SIZE=<w>x<h>` (or
`UA_RENDER_SCALE`; [runtime.md](runtime.md#a-smaller-window-scaled-by-the-display-engine-ua_render_size))
gives Unity a window of that size and makes the host's pans carry it. Off by default: the picture is
softer, a visual setting (a port for 1 GB devices may choose it with `UA_RENDER_RAM`; what the game
shows and does stays the same, checked below).

### The probe (2026-10-24)

A test program (now `runtime/host/egltest <s> <w>x<h>`) drew a still pattern (four coloured quarters,
a marker near the top left, a 1-pixel white border, a dotted middle line) into a Mali fbdev window,
logged the driver's framebuffer calls, and read what the display engine sent to the panel (its own
capture, `/sys/class/disp/disp/attr/capture_dump`), the layer's state (`attr/sys`) and the
framebuffer's memory; a parent process put the framebuffer back after each case.

| window, pans | the driver | the layer | the panel |
|---|---|---|---|
| 720x480, the driver's | pans 720x480 at y 0 / 480 | `crop[0, 480, 720, 480] frame[0, 0, 720, 480]` | the pattern |
| 540x360, the driver's | draws the window into the top left of each 720x480 buffer, at the framebuffer's pitch (2,880 bytes), the buffers still 480 rows apart; pans 720x480 | `crop[0, 480, 720, 480]` | the pattern at 1:1 in the top left, the buffers' old contents around it |
| 540x360, the pans made with 540x360 | the same | `crop[0, 480, 540, 360] frame[0, 0, 720, 480]` | **the whole pattern over the whole panel**: the border on the panel's edge rows and columns, nothing sheared |
| 600x400, the pans made with 600x400 | the same | `crop[0, 480, 600, 400]` | the same |
| 1280x720, larger than the framebuffer | `eglCreateWindowSurface` fails (`EGL_BAD_NATIVE_WINDOW`) | | |

The scaler's filter, read from the capture: horizontally a 4-tap kernel (a red-to-grey step rings by
a pixel on each side: 255, 106, 52, 64), vertically linear (255, 112, 64). After each case the layer
showed `crop[0, 0, 720, 480]` again.

### On the handheld

`tools/device/profbench.sh`, one hold per game: the panel's size, 600x400 (69 % of the pixels),
540x360 (56 %), the panel's size again, each run from a cool start (CPU and GPU at or under 50 C),
25 s measured. fps, with the seconds at the GPU's 696 / 600 MHz where they were not all at one clock;
GPU memory is the game's pages in `/sys/kernel/debug/mali0/gpu_memory` at the measurement's end.

| game | 720x480 | 600x400 | 540x360 | 720x480 again | GPU memory (MB) | what limits it at 540x360 |
|---|---|---|---|---|---|---|
| Hollow Knight, King's Pass, 64-bit | 33.9 (8 / 17 s) | **40.0** (600 MHz) | **41.1** (600 MHz) | 33.7 (6 / 19 s) | 311.4 -> 306.5, 304.9 | UnityMain: 94 % of a core (82 - 83 % at 720x480), the CPUs at their thermal cap (1512 MHz) |
| Hollow Knight, King's Pass, 32-bit | 35.2 (16 / 9 s) | **40.7** (600 MHz) | **41.7** (2 / 23 s) | 34.7 (13 / 12 s) | 312.0 -> 306.1, 305.6 | UnityMain: 94 - 95 % of a core (84 - 86 % at 720x480) |
| Phasing Gun, first scene | 11.6 (696 MHz) | **15.5** | **18.0** | 11.6 | 106.5 -> 104.1, 102.9 | the GPU (its 4096x4096 shadow atlas does not shrink) |
| The Third Eye, first scene | 34.2 (696 MHz) | **41.1** | **43.4** | 34.2 | 64.1 -> 55.0, 52.0 | the render thread (98 % of a core; 78 % at 720x480) |
| Arthur's Nightmare, the 3D room | 12.9 (696 MHz) | **17.8** | **21.4** | 12.9 | 150.1 -> 146.6, 145.1 | the GPU (its forward pass, three light passes a pixel at 2x MSAA) |
| White Mirror, in game | 53.6 (696 MHz) | **58.6** | **59.3**, the refresh rate (the Mali at 504 MHz) | 53.5 | 94.4 -> 92.2, 90.5 | the refresh rate |
| Chapéu de Papel, title menu | 33.8 (696 MHz) | **40.3** | **50.3** | 38.4 (its animated title varies from run to run) | 116.4 -> 114.8, 114.1 | the GPU (UnityMain 67 % of a core) |

Hollow Knight gets nearly all of it at 600x400: below that the main thread is the limit (the
thermal governor caps the CPUs at 1512 MHz and the Mali at 600 MHz within 20 s of King's Pass, as
before). The games limited by fragment shading alone gain about what the pixel count says: Phasing
Gun +33 / +55 %, Arthur's Nightmare +39 / +67 %, Chapéu 40.3 / 50.3 against 33.8 - 38.4. GPU memory falls by the
screen-sized targets (2 - 12 MB); the process's resident size and the device's available memory
move by less than they do from run to run.

Framing (`tools/analysis/framecmp.py`: `shot` screenshots of the same scene, the panel-size one scaled
by (small / full) x k and compared in the picture's middle 70 % for k = 0.70 - 1.45, and the two side
by side for the HUD): Hollow Knight's King's Pass (both builds), Phasing Gun,
Arthur's Nightmare and White Mirror show the same part of the scene at every size (the least
difference at k = 1.00; a camera that kept its pixels would be at 1.20 and 1.33), their HUDs (Hollow
Knight's masks and soul vessel, Arthur's counter, Phasing Gun's bars, White Mirror's timer) at the
same place and size; what differs is edges (softer) and what moves (particles, the timer; two
panel-size runs differ as much there). Chapéu's menu card is at the same place and size (its
background animates). The Third Eye's first scene is a dark dithered vignette with nothing to line
up (3D, a perspective camera: its framing follows the aspect, which stays the same). None of the
six compared sizes its view by pixels. White Mirror's timer read 9.3 s at the screenshot in the first
panel-size run and 12.2, 12.5 and 12.1 s in the others: when the level starts, not the size.

What the panel shows, for judging the softness: the plans' `cap` step (the display engine's capture,
720x480) at each size, kept with the bench results outside the repository (game pictures are never
in it). The cost model from the survey (GPU frame = fragment work x pixels + a fixed part) holds for
the fragment-bound games; it stops where another limit takes over (Hollow Knight's main thread, The
Third Eye's render thread, White Mirror's refresh rate).

What to choose per port (a proposal; not a default, the user's call): where a game is GPU-bound and
its framing is the same, `UA_RENDER_SIZE=600x400 UA_RENDER_RAM=1024` for the 1 GB handhelds (Hollow
Knight: +16 - 18 %, nearly all there is before its main thread; The Third Eye 41, White Mirror 59;
Hollow Knight moved to 540x360 on 2026-11-04 once its render thread was lighter: its GPU-bound rooms
+3 - 14 %, [compat/games.md](compat/games.md)),
540x360 where the GPU still limits it there (Phasing Gun, Arthur's Nightmare, Chapéu: +31 - 67 %). URP's own render scale (a converter setting) is the alternative for URP games
that keeps their Screen Space Overlay UI at the panel's size.

## GPU counters: gpucnt

`runtime/host/gpucnt` (built with the host programs, static, so the armhf binary runs on both
userlands) reads the Mali's hardware counters through the kernel driver's own reader (kbase's
vinstr interface, `KBASE_IOCTL_HWCNT_READER_SETUP`, present up to UK 11.32; the RG34XX-SP has
11.17): every counter of the front end, the tiler, the L2 / memory system and the shader core,
GPU-wide (every context's work: the game's, and EmulationStation's if it draws), summed over dumps
100 ms apart. Nothing is changed on the handheld.

```sh
gpucnt sample <secs> [ms] [label]      # what the GPU did for <secs>
gpucnt exec <label> <cmd> [args...]    # while <cmd> runs, e.g. one program's shadercheck -t
gpucnt probe                           # the kernel interface (below, "Mesa's Panfrost ...")
```

Each counter is printed with Arm's name for the Mali-G31 (the counter database of Arm's
libGPUCounters, MIT, as copied into Mesa), then the figures Arm derives from them for this GPU: the
share of the shader core's active cycles in which the arithmetic unit issued (`EXEC_INSTR_COUNT`),
the texture unit filtered (`TEX_FILT_NUM_OPERATIONS`), the varying unit interpolated (`VARY_SLOT_32`
+ `VARY_SLOT_16`), the load/store unit worked; per fragment warp (4 pixels on the G31) the core
cycles and those issues; tiles written and eliminated (transaction elimination, the CRC check that
skips a tile write whose contents did not change) and the bytes per written tile; external bus
traffic (beats of the bus width `L2_FEATURES` gives: 128 bits here). In a bench run `GPUCNT=1`
samples the measurement (`profbench.sh` sends `runtime/host/out/gpucnt`, `GPUCNT_BIN` another
build; `<run>/gpucnt.txt`, and `pmu-dev benchsum` prints the derived lines).

Reading the G31's counters (checked with programs of known code, below): `EXEC_INSTR_COUNT` counts
one issue per two tuples of a warp's code (a program of 110 tuples: 54.9 per warp, and 54.9 core
cycles per warp: the core issues two tuples a cycle), `FRAG_WARPS` is quads of pixels, a 32-bit
varying slot is two components (a highp `vec4` is 2 slots, a mediump one 1 16-bit slot).

**What a fragment costs on the G31, with Mali's driver** (`gpucnt exec` around `shadercheck -t` of
synthetic programs, 720x480 blended quads; per warp of 4 pixels; the driver's code read from its
program binary, below):

| fragment shader | driver's code (tuples) | core cycles per warp | arithmetic / varying / texture issue share |
|---|---|---|---|
| constant colour | 4 | 2.1 | 95 / 0 / 0 % |
| one varying: highp `float`, `vec2`, `vec4`, or mediump `vec4` | 2 - 4 (the varying preloaded) | 5.1 - 5.3 | 19 - 39 / 19 - 37 / 0 % |
| a texture at a `vec2` varying | 2 (both preloaded) | 5.2 | 19 / 19 / 38 % |
| two textures at one varying | 7 | 5.5 | 63 / 18 / 72 % |
| two `vec2` varyings | 5 | 9.0 | 28 / 22 / 0 % |
| a sprite: `vec2` uv, `vec4` colour, texture (or the uv in a `vec4`) | 8 | 9.4 (9.3) | 43 / 32 / 21 % |
| five varyings (2, 3, 3, 4, 3 components: Hollow Knight's lit sprites' shape) and a texture | 17 | 14.0 | 61 / 64 / 14 % |
| the same 15 components packed into four `vec4`s | 18 | 12.5 | 72 / 64 / 16 % |
| 16 x (vec4 multiply-add, fract) on one varying | 110 | 54.9 | 100 / 4 / 0 % |

A sprite's fragment is not limited by any one unit: each varying the shader reads costs about 3.5 -
4 cycles a warp, whatever its width and precision, preloaded or not (no unit is busy for that long:
it looks like each message's latency, with few warps in flight to hide it), a second texture at a uv already interpolated about
0.3, arithmetic one cycle per two tuples, and a fragment's fixed part (rasterization, the alpha test
and blend messages, the tile) about 2. That is shaders.md's table (a varying or a texture fetch ~0.3
ms per full-screen layer, precision barely matters) seen from inside: only fewer varyings would make
a sprite cheaper (packing the same values into fewer `vec4`s: -11 % for the lit-sprite shape above;
interpolation is per component, so the values should be the same; not built, not checked on pixels).

## Mesa's Panfrost instead of Mali's driver? (evaluated 2026-10-23: not pursued)

Every Unity game runs on the RG34XX-SP through Arm's 2019 GLES driver (libmali r20p0) and its shader
compiler. Other firmwares for the H700 run Mesa's Panfrost on the upstream `panfrost` kernel driver.
Could Mesa's user-space driver run on this kernel's own driver (Arm's kbase), shipped inside a port
with no kernel or system change, and would it be faster?

**The kernel side** (read on the handheld; `gpucnt probe`). No DRM device at all (`/dev/dri` does not
exist: the display is sunxi's fbdev). `/dev/mali0` is kbase `r20p0-01rel0`, UK interface 11.17 (the
version handshake answers 11.17; `KBASE_IOCTL_GET_DDK_VERSION` `K:r20p0-01rel0(GPL)`), a Job Manager
GPU: Mali-G31 r0p0 (`RAW_GPU_ID` 0x70930000), one shader core, one 64 KB L2 slice with 64-byte lines
and a 128-bit bus (`RAW_L2_FEATURES` 0x07100206), 3 job slots, 8 address spaces, 33-bit GPU VAs,
696 MHz at most. From a user process: the version check, `SET_FLAGS`, the GPU properties and
`JOB_SUBMIT` work as they are (one no-op atom in UK 11.17's 48-byte `base_jd_atom_v2`, its event read
back from the fd 0.03 - 0.04 ms later), the hardware counters too (above); memory once the context
has its tracking page mapped (`BASE_MEM_MAP_TRACKING_HANDLE`; before that `MEM_ALLOC` refuses):
a 32-bit process gets SAME_VA allocations (a cookie, then `mmap` places it, CPU and GPU address
alike); without SAME_VA the GPU address lies above 4 GB, out of a 32-bit `mmap` offset's reach;
`MEM_JIT_INIT` in 11.5's layout is accepted, `MEM_EXEC_INIT` with 1M pages refused (ENOMEM in a
32-bit context). The blob itself draws the window straight into the framebuffer (fb0 exported as a
dma-buf, `FBIOGET_DMABUF`, imported into kbase) and pans to it, which runtime/host/fbdev.c already
takes over.

**Past work.** Icecream95 (a Panfrost developer) wrote a kbase backend for Mesa in 2021-2022, never
merged (his fork on Mesa's GitLab, branches `kbase-shim`, `kbase-g52`, `kbase-t860`, `csf`):
`src/panfrost/base` drives three kbase ABIs from one source (the legacy UK 3 of Midgard kernels, the
JM UK 11 of this one, and CSF), with allocation, dma-buf import, job submission (vertex/tiler and
fragment chains as atoms with order dependencies from an emulated implicit sync), completion events
and a user-space emulation of the DRM sync objects, and Gallium Panfrost patched to open
`/dev/mali0` (the kbase layer itself is 1,570 lines, besides the imported kernel headers and the
Gallium and EGL changes), on Mesa 22.2-devel. Mesa has since gained `pan_kmod` (24.0+: backends
for the `panfrost` and `panthor` kernel drivers), which abstracts device properties, buffer objects
and VMs but not submission or sync: Gallium's JM path (`pan_jm.c`) still calls
`DRM_IOCTL_PANFROST_SUBMIT` and uses DRM sync objects in about 20 places.

**What a port of Mesa 26.2 would need**: a kbase `pan_kmod` backend (properties from
`GET_GPUPROPS`; buffers as kbase allocations behind a handle table; the tiler heap as a
grow-on-fault allocation; dma-buf import; Icecream95's code is the model, its headers are UK 11.35's
and need 11.17's atom), the JM submit and a sync-object emulation in Gallium, device probing without
DRM (the pipe loader and EGL's surfaceless platform look for render nodes), and a window: Mesa has
no fbdev EGL platform, so either Unity gets a pbuffer and the host blits it into an EGLImage of
fb0's dma-buf at each swap (one more full-screen copy pass, about 1 ms on this GPU: Hollow Knight's
own copy into the window is 1.2 ms) or a small fbdev platform in Mesa renders into fb0's buffers
directly. AFBC would be a guess (kbase r20 does not report `AFBC_FEATURES`; Icecream95 assumed it
works). Mesa's Panfrost has what Unity asks of the driver on this GPU (OpenGL ES 3.2 / ESSL 320 on
v6+, ASTC LDR and ETC2, coherent `EXT_shader_framebuffer_fetch`, fence sync, program binaries),
conformant on the Mali-G52 (the same v7 architecture), not certified on the G31. Building it needs
meson, ninja and Mako, which neither this checkout's Docker images nor the Mac have.

**Would it be faster?** Every game below 60 fps here is held by the GPU's fragment work, with the
GPU busy all the frame, so the driver's CPU cost does not decide the frame rate; the GPU's time does.
Which of the GPU's units hold it, with the blob (`GPUCNT=1`, one run each after the lock's cool-down,
2026-10-24):

| | King's Pass (64-bit), 33.7 fps, GPU 600 / 696 MHz 82 / 18 % | Phasing Gun, first scene, 11.7 fps, GPU 696 MHz |
|---|---|---|
| GPU active / shader core active | 99.9 % / 99.3 % of it | 100 % / 79.7 % (the rest: its 2048x2048 shadow map's depth-only pass) |
| issue shares of the core's cycles: arithmetic / texture / varying / load-store | **80.8** / 38.2 / 28.7 / 0.6 % | **67.5** / 11.9 / 2.7 / 7.4 % |
| per frame | 18.3 M core cycles, 2.0 M fragment warps (24 layers of 720x450), 29.5 M tuples | 47.3 M core cycles, 0.6 M warps, 64 M tuples |
| tiles | 20,100 a frame, 28 % eliminated, 991 bytes per written tile | 76,200 a frame (the shadow map's 16,384 among them), 10 % eliminated |
| external memory | 29 MB read, 15 MB written a frame (1.5 GB/s) | 24 MB read, 73 MB written a frame (1.1 GB/s) |

Both frames are arithmetic-heavy (King's Pass's lit and blend-mode sprites, text, bloom; Phasing
Gun's SSAO and lit passes): the arithmetic unit is the busiest unit, so the code a compiler makes
decides much of the frame, and the comparison that matters is Mesa's code against the blob's:

1. *The compilers, shader by shader.* Mesa 26.2.5's Bifrost compiler run offline on the GLSL the
   games compile (`UA_SHADER_DUMP`): Mesa's GLSL front end, NIR and Bifrost back end built without
   meson (the generators run with a small stand-in for Mako), driven the way st/mesa and Gallium
   Panfrost prepare a program for a Mali-G31, printing Mesa's shader-db statistics and code. Against
   it the blob's real code: `glGetProgramBinary` of the same programs on the handheld (its Bifrost
   code is in the binary's `OBJC` chunks; Mesa's own disassembler reads it), and the counters above
   for what the blob's code costs per warp. Hollow Knight's King's Pass, its 25 programs (tuples of
   the fragment shader; the blob's first variant, the one that runs):

   | program (King's Pass) | Mesa | blob | blob, cycles a warp (issue shares: arithmetic / texture / varying) |
   |---|---|---|---|
   | sprites (`Sprites/Default`-style: uv, colour, texture) | 10 tuples, 3 clauses | 8, 2 (varying and texture preloaded) | 8.8 - 9.0 (45 / 22 / 34 %) |
   | additive sprites, particles | 13, 3 | 11, 2 | 8.9 (62 / 22 / 34 %) |
   | `Sprites/Lit` (most of the level's art; both counts with its light-probe branch) | 57, 11 | 51, 9 | not measured (`shadercheck` drew nothing with it until its sampler fix) |
   | background blur passes (5 taps) | 25, 7 | 21, 8 | 20 - 21 |
   | blend-mode sprites (screen, overlay, vivid light) | 31, 25, 31 | 40, 31, 32 | 20.2, 15.8, 16.9 (94 - 99 % arithmetic) |
   | bloom blur (7 taps) | 37, 9 | 38, 12 | 19.5 (97 % arithmetic) |
   | colour correction (`_RgbTex` curves, dependent lookups) | 13, 6 | 9, 5 | 34.7 (13 % arithmetic: latency) |
   | TextMesh Pro text | 74, 14 | 63, 14 | 33.1 (95 % arithmetic) |
   | the other 12 (more sprite shaders, copies, HUD, black bars, brightness, the darkness overlay) | 2 - 25 | 2 - 26: the same or fewer in 11 | |

   The blob's code is as short as Mesa's or shorter for 19 of the 25 programs; it preloads varyings
   and the first texture fetch into registers before the shader starts (v7's message preload) more
   than Mesa does. Mesa's is shorter for six: by 9 and 6 tuples in two of the blend-mode sprites (of
   40 and 31), by one in the third, the two bloom passes and the darkness overlay. The blend-mode
   sprites are arithmetic-bound: if they covered the whole picture once each, Mesa's code would save
   about 0.6 ms of the 29 ms frame, against longer code in the sprites, the lit sprites, the blur and
   the text.
2. *The URP games' programs* (Phasing Gun's 14 and The Third Eye's 17 traced programs; fragment
   tuples, Mesa / blob):

   | program | Mesa | blob | Mesa's code |
   |---|---|---|---|
   | Phasing Gun: URP's SSAO (one full-screen draw, 40 ms of the 89 ms frame) | 698 (100 clauses, half the threads: 29 registers) | 574 (84 clauses) | +22 % |
   | Phasing Gun: SSAO's three blur passes (4.5 ms each; 92 % arithmetic) | 77, 77, 68 | 61, 61, 56 | +21 - 26 % |
   | Phasing Gun: URP's lit shader, two variants (the main pass, 14 ms) | 1,499, 1,480 (24 spills) | 1,192, 1,173 | +26 % |
   | The Third Eye: post-processing (uber pass, colour grading LUT) | 336, 955 | 298, 814 | +13 %, +17 % |
   | The Third Eye: lit shaders | 301, 497, 484 | 259, 388, 367 | +16 - 32 % |
   | the small ones (copies, blits, depth) of both | 5 - 52 | 3 - 43 | about the same |

   On top of the length, Gallium Panfrost pushes only the default uniform block (and its sysvals)
   into the shader core's uniform registers, so URP's uniform blocks (`UnityPerDraw`,
   `UnityPerMaterial`, the lights) are read with memory loads: Mesa's estimate for the lit shader is
   load/store-bound (129 normalized load/store cycles against 54 arithmetic); the blob's lit shader
   has 47 - 59 loads.
3. *Tiles and memory.* The blob writes render targets uncompressed (1,040 bytes per 16x16 RGBA8
   tile in `shadercheck`'s target: no AFBC) and eliminates unchanged tiles (transaction elimination
   is on for textures too). Mesa would use AFBC where the GPU has it; on the G31 that is unknown
   without the kernel's register (kbase r20 does not report it), and the passes' loads and stores
   are Unity's (the same in any driver).

**Verdict.** The kernel interface is reachable and Mesa could be made to run on it, but at the size of
a driver port (a kbase backend, JM submission and sync in Gallium, a window system path), on a GPU
Panfrost is not conformant on, with memory a game like Hollow Knight does not have to spare; and the
measurements point the other way: the GPU-bound frames are arithmetic-heavy (81 % and 68 % of the
shader core's cycles), and the blob's 2019 compiler makes shorter code than Mesa 26.2's for nearly
every program that matters (the sprites by 2 tuples of 8 - 11, the URP passes by 13 - 32 %; Mesa's is
shorter in 6 of Hollow Knight's 25, by more than one tuple in two blend-mode shaders); where a sprite
is not arithmetic-bound its cost is the per-varying cost of the hardware, the same under any driver.
Phasing Gun's SSAO pass, 40 ms of arithmetic-heavy work, would get 22 % more code. Step 3 of the plan
(a prototype on the handheld) was therefore not started.

How these were made (none of it is in this repository): Mesa 26.2.5 from Mesa's GitLab; its code
generators run with a ~300-line stand-in for Mako's template subset they use, bison 3 and flex for
the GLSL parser; about 490 sources compiled with a generated Makefile in the `ua-build-arm64` image;
a small driver program around Mesa's standalone GLSL compiler (with the Bifrost NIR options and
ES 3.x limits) that applies st/mesa's uniform, uniform-block and sampler lowering and Gallium
Panfrost's CSO and variant steps before `pan_shader_compile`, viewport and noperspective sysvals as
constants (Gallium pushes them: free on Bifrost). Its shader-db numbers are an approximation of
Gallium's (no shader keys, no sysval UBO); the counts compared are the code itself. The blob's
programs: `glGetProgramBinary` (format 0x8f61) on the handheld; its `OBJC` chunks hold the Bifrost
code; the first fragment chunk is the one that runs (the counters' issues per warp match its length).

Usable without Mesa: the counter tool above; the varying cost (packing a shader's varyings into
fewer `vec4`s saved 11 % in the synthetic lit-sprite shape; interpolation is per component, so it
should give the same values: not built, not checked on pixels); the blob's environment variables
(its strings) are debugging only in this release build (`MALI_SAVE_FRAMES_TO_FILE`,
`MALI_REPORT_MEM_USAGE`, `MALI_TIMELINE_*`, `MALI_HWC_DUMP_*`, `MALI_PREROTATE`,
`MALI_CROP_RECTANGLE`, `MALI_CONFIG` / `.mali_config` for its debug channels), but for
`MALI_SCHED_RT_THREAD_PRIORITY`, by its name and place a real-time priority for the back-end thread
(not tried: the nice -10 test above showed that thread's priority does not pay in a GPU-bound game).


### Passes left out (glpass.c, glrename.c)

What each candidate could gain was measured first, with a measurement build that leaves the work
out whether or not that is right (King's Pass, the program cache off in every run, the GPU at 600
MHz in all of them, one run each, interleaved):

| left out (a measurement: the picture is wrong) | fps |
|---|---|
| nothing (first and last run) | 32.4, 32.5 |
| the three grab copies (the sprites read a stale grab texture) | 34.6 (+6.7 %) |
| the same with a `glFlush` in their place: the camera still stores its picture and loads it again, as it does when the copies are renamed (below) | 34.8 (+7.4 %) |
| the blur's copy back into the background camera's target (its pass stays: Unity also clears depth/stencil in it) | 32.4 (0) |
| the clear of the 720x450 texture nothing draws into (a pass that only clears) | 32.2 (-0.7 %) |
| the two black bars drawn into the window (their pass) | 32.6 (+0.5 %) |

So a grab copy costs about what its own pass costs, not the camera's store and reload around it,
and the passes that only clear or draw the two bars cost nothing that shows. What each scheme does
per grab (720x450 RGBA8, 1.3 MB):

| | passes | written | read |
|---|---|---|---|
| Unity's copy: the camera stores A; the copy pass loads C, samples A, stores C; the camera's next pass loads A | 2 | 2.6 MB | 3.9 MB |
| renamed: the camera stores A; its next pass, on C's old storage, starts with a texel copy of A | 1 | 1.3 MB | 1.3 MB |

Built ([runtime.md](runtime.md)), both off by default:

- **`UA_GL_SAMECLEAR`** (glpass.c, glopt.c): a clear that writes what the buffer already holds is
  held back (colour) or left out (depth/stencil). Exact by construction; `UA_GL_SAMECLEAR=check` in
  the emulated rig (the 64-bit build to King's Pass): 21,430 such clears, in the menus and in King's
  Pass, made and their image read back before and after: none changed a pixel. On the handheld
  (two runs each, interleaved, each from 50 C; 1,638 clears left out in 2,400 frames): of the
  pixels static within each run, 553 - 1,112 of about 305,000 differ between a run with it and one
  without, as many as between two runs without it (700) or two with it (1,159): the particles and
  plants. Cuphead's title and Petty Puny Planet's planet (59.3 / 59.4 and 59.4 / 59.4 fps without
  / with it) have no such clear. It gains nothing in
  King's Pass (the clear-only pass, above), so it is opt-in; with the rename it also removes the
  blur's copy-back pass, whose only other command is a depth/stencil clear to the values that
  buffer holds.
- **`UA_GL_RENAME`** (glrename.c): the copy's texture name gets the source's storage, the source's
  name the copy's, which gets the picture in the next pass that draws into it (one texelFetch
  triangle in place of the tile load) or never if it is replaced whole first; a draw counts as a
  copy only once measured to be one, on random noise, per set of inputs. In the rig (Mesa's
  llvmpipe) Unity's copies are exact: King's Pass draws 19 passes instead of 24 (with
  `UA_GL_SAMECLEAR`; three grab copies, the copy back and the clear-only pass gone), 5 copies left
  out a frame, and `UA_GL_RENAME=check` compared 135,901 such copies with their source in the game:
  none differed. **On the Mali-G31 none of them is exact**, so nothing is left out (and nothing
  gained: 33.0 / 33.1 fps against 33.7 / 33.5, the GPU at 606 against 617 MHz on average). The probe
  on noise: Unity's grab blit (its fragment stage is `mediump`) differs on 323,978 of 324,000
  pixels, 2 % of the channels by more than 15; the image effects' blit (`highp`, times `_Color`)
  on 206,062 of 207,360, by 1 - 15 (bilinear weights a little off the texel centres). In the game
  the grab copy differs from the picture it copies on 869 - 1,470 of 324,000 pixels by 1 - 3 (and
  the blit gave its source unchanged): the vanilla picture on this device has that in it, so giving
  the sprites the source itself would not be exact. `UA_GL_RENAME=near` (opt-in, **not exact**)
  takes such near copies too. King's Pass with `UA_GL_RENAME=near UA_GL_SAMECLEAR=1`, two runs each,
  interleaved, each from 50 C: **33.3 / 33.9 -> 36.0 / 36.5 fps** (+8 - 10 %; the GPU at 612 / 631
  against 634 / 638 MHz on average, so +4 - 7 % per MHz), 5 copies left out a frame (the three grab
  copies, the copy back, and the brightness pass, which at the game's default brightness is close to
  a copy), every renamed picture given in a pass, no blit. The picture: of the pixels static within
  each run, 8,797 - 9,453 of about 303,000 differ from a run without it, 77 % of them by 1, most of
  the rest by 2 - 3, at most 12 (a blend mode amplifying the grab's difference); two runs without
  it differ on 1,874 (particles). Opt-in, like `shaders.grab_fetch` (+8 %, 1.6 % of the static pixels
  off by 1 - 6), and for the same reason.

Not built:

- **Memoising the background camera and its blur** (about 7.7 ms when its inputs repeat): the
  blurred background (576x360, after the copy back) read back every frame and hashed, in the rig: the
  same as the frame before in 0 of 1,200 frames standing in King's Pass, 0 of 1,200 walking, 4 of
  about 8,000 in the menus. The background layer has particles (its 60-quad particle batch has 354
  or 360 indices from frame to frame even standing): nothing repeats.
  (2026-11-22, from the GL stream instead of a readback, on the handheld at 40 fps: the background camera's
  pass reads the same inputs as the frame before in 52 of 600 frames standing, 1 of 600 walking, 2 of 700 in a
  boss fight; "A cache of a pass's unchanged leading draws" below.)
- **The black bars' pass deferred into the window's copy**: at most what leaving the bars out gives,
  +0.5 %, within noise; doing it exactly would mean recording two draws with all their state and
  vertex data for later.
- **The render thread's waits.** In the 32-bit build's 500 Hz profile (31 fps, symbols named) the
  render thread is blocked 9.6 ms a frame: 6.0 ms in `FrameTimingManager::RenderThreadWaitCallback`
  (Unity's render thread waiting for the GPU to finish an earlier frame) and 2.9 ms in futexes inside
  Mali's driver; on a CPU it spends 18 ms a frame, half of it in the driver. With the GPU at the
  thermal cap 99 - 100 % of the measured time and the per-pass GPU times adding up to the frame,
  these waits are the GPU's backpressure, not stalls that leave it idle: a change of the call
  pattern cannot give the frame more GPU time; only less GPU work can.

## Pictures compared call by call: `glreplay --hash` and `glpixdiff`

To say that another driver (Mesa's Panfrost) or a change in our GL layers draws the same picture, frame
screenshots are too coarse (the game's timing differs from run to run, and a screenshot sees only the end
of a frame). Instead one recorded GL stream is replayed and its pictures read back at fixed points:

1. Record: `UA_GL_REC=census UA_GL_REC_FILE=<file.gz> UA_GL_REC_FILE_PIXELS=1` (every GL call written
   after it ran, texture pixels included; `UA_GL_REC_FILE_FRAMES=<n>` closes it; runtime.md).
2. Replay with hashing: `glreplay <file.gz> --hash <out.txt> [--hash-frames A-B | last:N] [--hash-draws]
   [--hash-dump <dir>]` (runtime/host/glreplay.c with glreplay_hash.c). Each framebuffer's colour
   attachments are read back and hashed (FNV-1a 64) where its pass ends (the game binds another draw
   framebuffer) and the window before each swap; with `--hash-draws` also after every draw and clear.
   A normalized attachment is read as RGBA8, a float one as RGBA32F, an integer one as RGBA32I/UI: what
   every GLES driver must offer, so two drivers' logs compare. Depth and stencil cannot be read in GLES:
   what they decide shows in later colour. A line names the trace's call number, so the same line is the
   same point in both replays. `--hash-dump` writes the 8-bit readbacks as PPM. Hashing costs time:
   never time a `--hash` replay.
3. Compare: `glpixdiff <a.txt> <b.txt> [--all]` (runtime/host/glpixdiff.c): readbacks of each log, those in
   both, those that differ by event, the first difference. A difference at a pass's end means something in
   that pass or before it differs; both replays again with `--hash-frames F-F --hash-draws` give the first
   draw that differs, by its call number in the trace.

`--hash-step N` reads back every Nth frame of the `--hash-frames` range only, `--hash-swap-only` the window
before each swap only (no pass ends): what the player sees, at a fraction of the readbacks. With
`UA_GL_RENAME` and `UA_GL_SAMECLEAR` in its environment (the values ua_host takes), glreplay's calls go
through ua_host's own glrename.c and glpass.c (rename, then pass, then the driver, as in ua_host;
`glrename_frame`/`glpass_frame` at each swap): a trace holds the game's own calls (the recorder sits above
those layers), so one trace replayed without and with them gives the same frames as the game draws them
without and with the option, on the same driver, with no difference of timing between the two
(`picdiff frames`: quality.md, "Picture changes no one sees"). Only the window's readbacks mean anything
then: a renamed texture's storage can owe its picture at a pass's end.
`UA_GL_ARENA=1` (with its `UA_GL_ARENA_*` options) in glreplay's environment puts glarena.c below them, as in
ua_host (rename, pass, arena, the driver; `glarena_frame` at each swap): the same trace replayed with and without the
arena on the handheld's own driver. `--no-finish` lets the GPU fall behind, so the arena's busy paths (invalidating
maps of buffers the GPU may still read, waits) run too. Enter the Gungeon, muOS (2026-11-27): four traces with pixels
(Bullet Hell's busiest room, a median Keep and Forge room, the Breach walked; 3,200 - 3,600 frames each), the last
200 frames hashed at every pass end and swap: 2,000 readbacks a trace, 0 differ with `UA_GL_ARENA=1
UA_GL_ARENA_WIDESCAN=1`, with and without `--no-finish` (Bullet Hell's no-finish replay: 9,959 busy maps, 1,289 waits).
`--frames N` (the trace's frame count, from the recording's log) skips the counting pass, so a trace can be
read from a pipe: `cat trace.gz | ssh <handheld> glreplay /dev/stdin --frames N ...` replays a trace kept on
the Mac (a trace with pixels is 0.5 GB for a few minutes of Hollow Knight, more than a shared card has free),
and `UA_GL_REC_FILE` can be a FIFO the Mac reads over ssh while the game records.

Tested on a fake driver with pixels (test/fake_hash_gl.c; pointer_test.sh, arm64 and armhf): one driver twice
gives no difference; a driver that draws one call otherwise is found at its pass, then named exactly.

**The Mali driver against itself** (2026-11-21): Hollow Knight 64-bit recorded from launch to King's Pass
(`UA_GL_REC=census UA_GL_REC_FILE=... UA_GL_REC_FILE_PIXELS=1`: Knulli 2,435 frames, 2.07 M calls, 119 MB;
muOS 2,492 frames, 2.03 M calls), each trace replayed twice through the handheld's own libmali (r20p0,
pbuffer, EmulationStation stopped) with `--hash --hash-frames last:135` (the scene's last 135 frames: 16
passes and the swap a frame): 2,295 readbacks each, 1,356 (Knulli) and 1,359 (muOS) distinct hashes (the
scene's animation), **0 differ** on either handheld. The driver is deterministic for the same stream, so a
difference between two drivers' replays is the drivers'. Costs: hashing every frame of a whole trace takes
about 15 minutes a replay on the H700 (17 readbacks a frame); `--hash-frames` keeps it to the frames of
interest (the frames before them are replayed without readbacks). A replay holds its measured window in memory
(`--from 0` would hold the whole trace: 690 MB for this one): the default window (the last 300 frames) is the one
to use with `--hash`. Calls the game made on other threads (975 here, Unity's loading threads) are replayed on the
one thread, in the trace's order.


### What a driver tells Unity: `glreplay --info`

`glreplay --info` (no trace) opens the driver as a replay would (`GLREP_EGL`, `GLREP_GLES`, `GLREP_PLATFORM`)
and prints, one item per line, what Unity chooses its GLES path from: EGL's version, vendor, client APIs,
client and display extensions, every EGL config (id, colour, depth, stencil, samples, surface and renderable
types, caveat, visual), the GL vendor, renderer, version and GLSL version, the extensions (in the driver's
order as `gl.ext[i]`, sorted as `gl.ext`), the old extension string, the limits Unity reads and the compressed
texture formats. Two drivers' outputs compare with `diff` (the Mali blob against Mesa: tools/mesa-kbase). It
opens the GPU like any GL program: not on the G350.

`glreplay --check` also names each shader that does not compile, with the driver's log and the source's first
line (a trace made on a GLES 3.2 driver has `#version 320 es` shaders that a 3.1 driver refuses).
`--show A-B` prints the calls A..B (the call numbers `--hash` uses) with their first arguments, and the sources of
each program they use: what a differing draw drew with.

## Holding the whole frame (UA_GL_REC)

The question (2026-10-23): a tiler pays for every pass (a load of each attachment it does not clear
or invalidate first, a store of each at the pass's end) and the driver sees the frame one call at a
time. ua_host sits between Unity and the driver: holding a whole frame's calls until the swap, it
would know, for each pass, what comes after it, and could submit an equivalent stream that is
cheaper: passes whose results are overwritten before anything reads them left out, invalidates
where an attachment is not read again (no store) or not needed at a pass's start (no load), passes
on one framebuffer separated by independent ones submitted next to each other. Measured first from
the traces, then built (`UA_GL_REC`, [runtime.md](runtime.md)) and measured on the handheld. In
short: holding the frame costs nothing that can be measured; the frame graph finds little to change
in these games: White Mirror +2.2 % (two clear-only passes a frame made part of the passes after
them), Hollow Knight and the others nothing. Off by default.

### What the traced frames could give (framegraph.py)

`tools/analysis/framegraph.py <UA_GL_TRACE_DRAWS run.log> --gpu <UA_GL_TRACE_GPU run.log>` reads a
traced frame's passes and draws and lists what a replay could do without changing a pixel: dead
passes; stores nobody needs (an attachment not read before a later whole clear or invalidate in the
frame, or before the swap for the window's depth/stencil); depth/stencil loads a pass does not test
and nothing needs afterwards; passes on one framebuffer with no chain of dependencies through the
passes between them (textures sampled, blit and copy sources, attachments loaded and written). A
texture keeps its contents into the next frame, so only what is overwritten within the frame
counts; a colour load always counts as needed (whether a pass's draws cover every pixel is not in
the trace).

| game (scene, traced on the RG34XX-SP) | passes | what a replay could change |
|---|---|---|
| Hollow Knight (King's Pass, 64-bit) | 24 | the two window passes (the black bars, the final copy) could be one: nothing between them reads the window; the window's depth/stencil is written by the bars, never tested, and loaded by the final pass; one blur target's depth is stored and invalidated by the next pass on it. Nothing is dead: every texture written is read in the frame |
| White Mirror (in game, two cameras) | 22 | one dead pass a frame: a 360x120 copy of the camera's colour that nothing samples (URP's downsampled opaque texture), written again by the second camera before anything reads it (the second copy is read by nothing either, but only the next frame could show that); the camera's target cleared in a pass of its own, then a 4x4 clear on another framebuffer, then the drawing pass on the first: the clear can go into the drawing pass (twice a frame); the second window pass loads the window's depth/stencil without testing it |
| The Third Eye (first scene) | 35 | nothing: URP invalidates every target at its passes' starts; the two cameras' 1x1 depth targets are cleared and sampled (empty shadow maps) |
| Phasing Gun, Chapéu de Papel, Cell Machine, Arthur's Nightmare | 9, 3, 22, 7 | nothing (Chapéu's cleared colour target is sampled by the scene's draws); at most the window's depth/stencil at the frame's end, which the swap discards anyway |
| Cuphead (Forest Follies, 64-bit) | 4 | nothing: the scene, the two film effects, the copy into the window, each read by the next |

These frames' GPU time is shading (Hollow Knight's scene sub-passes, the URP games' SSAO, bloom and
uber passes, Phasing Gun's 2048x2048 shadow map and its screen-space pass), not what a replay can
leave out. The one merge of passes with draws (Hollow Knight's two window passes) is not done here:
it needs the GL state moved with the pass, and it is one game's case.

### What a pass costs on the Mali-G31 (passbench)

`runtime/host/passbench [seconds] [width height] [ballast ms]` (a device check, built with the host;
EmulationStation stopped, as the bench does): frames of 16 passes on offscreen targets of 720x450
(RGBA8, a D24S8 texture), alternating the target measured with a colour-only one cleared and
invalidated, one 16x16 quad each unless the case says otherwise, run back to back (a `glFinish`
every 8 frames) behind a ballast pass of about 4 ms that keeps the GPU busy, so its governor holds
696 MHz; each case's time a frame against the ballast's alone. Read the differences between cases:
the absolute times carry a constant that the frames' mix adds (about 22 ms with any case, not
understood), the same in every case. 2026-10-24, 696 MHz throughout:

| what (8 passes a frame of the target measured) | cost |
|---|---|
| a pass that clears and invalidates its attachments (16 a frame: 8 or 32 make no difference) | nothing measurable on the GPU (its submission, about 25 us of CPU) |
| a colour store of a 720x450 target whose tiles all changed | 0.18 ms (0.56 ns a pixel) |
| a colour load of it (the store then mostly skipped: unchanged tiles are not written) | 0.19 ms |
| a depth/stencil store (the buffer cleared, never written) / its load, tested or not | 0.035 ms / nothing measurable |
| eight quads in one pass instead of eight passes (each with a load and a store) | 1.25 ms less: 0.18 ms a pass |
| a full-screen copy into the target, stored / its output invalidated | 0.30 ms / nothing (the driver skips a pass whose results are all invalidated) |

What a replay can save is therefore colour traffic, about 0.2 ms per 720x450 load or store a frame,
and nearly nothing in depth/stencil (as invalidating Hollow Knight's depth/stencil when its camera
leaves the framebuffer gave nothing over `UA_GL_DSCLEAR`; that `UA_GL_DSCLEAR` itself gained 1.8 ms a
frame is not explained by these loads). A pass whose attachments are all invalidated already costs
nothing. By these costs `framegraph.py` puts White Mirror's changes at about 0.6 ms a frame (2.5 %),
Hollow Knight's at 0.5 ms (0.44 of it the two window passes made one), the others' at 0.03 ms.

### The recorder (UA_GL_REC)

What a frame asks of the driver, `UA_GL_REC=census` (Hollow Knight, King's Pass): about 2,000 GL calls
a frame, the most `glVertexAttribPointer` (282), `glBindTexture` (198), `glBindBuffer` (192),
`glUniform4fv` (153), and 144 each of `glMapBufferRange`, `glFlushMappedBufferRange` and
`glUnmapBuffer`: Unity writes its dynamic geometry through a map of its vertex buffer for nearly
every draw (90 draws; White Mirror: 44 maps for 25 draws). A call that returns something ends what a
recorder can hold, so one that made the maps at once held one draw at a time (150 submissions a
frame, measured: the frame graph then saw single passes); holding the maps too (the game writes host
memory, the flushed ranges go into the real mapping when it is submitted) leaves one held frame a
frame, submitted at the swap: 2,000 calls, 69 KB of commands and 136 KB of data in Hollow Knight,
720 calls in White Mirror. What else ends a held frame: one `glFenceSync` a frame (a wait on a fence
or its deletion needs nothing submitted: a fence is only made once what came before it is in the
driver), texture definitions, shader and program management.

On the RG34XX-SP (Hollow Knight 64-bit, runs one after another from a warm handheld, 2026-10-23; White
Mirror 32-bit, every run from 47 - 48 C, 2026-10-24):

| game, run | fps | GPU clock | render thread (% of a core) | frame graph |
|---|---|---|---|---|
| Hollow Knight, baseline (warm start) | 32.6, 32.8 | 600 MHz 96 - 99 % | 62, 61 | |
| census | 32.5 | 600 MHz 97 % | 63 | |
| recorder, maps made at once (150 submissions a frame) | 32.3 | 600 MHz 95 % | 65 | |
| frame graph, maps made at once | 31.8 | 600 MHz 87 % | 72 | the graph's work 150 times a frame |
| frame graph, maps held (one held frame a frame) | 32.8 | 600 MHz 94 % | 58 | 0.3 ms a frame |
| White Mirror, baseline (cool start) | 42.8, 42.7; 42.7, 42.8 | 696 MHz 99 - 100 % | 40, 41; 40, 40 | |
| frame graph, clear passes not yet sunk (a check too strict, since fixed) | 43.1, 43.0 | 696 MHz 100 % | 40, 40 | 0.17 ms a frame |
| frame graph | 43.7, 43.7 | 696 MHz 100 % | 39, 39 | 0.16 ms a frame |

Holding the whole frame and submitting it at the swap costs nothing that shows: the GPU starts each
frame later, but it is still busy with the one before. In Hollow Knight the frame graph finds every
frame what the trace analysis found: 24 passes, nothing dead, nothing to sink; the window's
depth/stencil invalidated at the end of the bars' pass and at the start and end of the final copy,
a blur target's depth at its end (two end and one start invalidates a frame). They save depth/stencil
traffic, which costs the Mali little (passbench above), and the frame rate does not move. In White
Mirror it sinks the two clear-only passes into the passes that draw on their framebuffer (each
camera's target: a 720x240 store and a load fewer, twice), invalidates four attachments at their
pass's end (three depth/stencil, and the colour of the dead opaque-texture copy, which the driver
then skips: passbench's last line) and two depth/stencil buffers at a pass's start: 42.7 - 42.8 ->
43.7 fps (+2.2 %, two runs each, interleaved, every run from 48 C at 696 MHz throughout); the
invalidates alone gave +0.7 %. The copy is not left out: the game binds a shader storage buffer or
an image, and after that the frame graph leaves no pass out (a draw could write through it); its
invalidated output costs nothing anyway.

Pictures. Of the pixels static in both runs compared (two screenshots a second apart in each run):
Hollow Knight, baseline against the frame graph 0.73 % differ (1 - 2 of 255 for 96 % of them, at most
43), two baseline runs 0.66 % (at most 67), the frame graph against the second baseline 0.55 %: the
same, at the edges of the scene's animated foliage and particles. White Mirror, two baseline runs: 0
and 22 pixels differ; the frame graph against a baseline: 1, 15, 45 and 143 pixels, in the game's
on-screen clock (its digits and their reflection) or within a few levels of 255 beside them: runs that
reach the screenshot at another moment of the game's clock.

Cuphead (Forest Follies, 64-bit, the port's test hooks): 4 passes (the scene, the two film effects,
the copy into the window), nothing to change, and the level runs 55.6 fps with UnityMain 97 % busy:
not GPU-bound.

What did not pay, or was not done:

| change | result |
|---|---|
| holding the frame (`UA_GL_REC=1`), maps made at once | Hollow Knight 32.3 against 32.6 fps, render thread +3 % of a core: no gain possible, a small cost |
| the frame graph's invalidates (depth/stencil at pass ends and starts, a dead colour at its end) | Hollow Knight 32.8 against 32.8, White Mirror 43.0 - 43.1 against 42.7 - 42.8: noise to +0.7 % (the clear-pass sinking is what gives White Mirror its +2.2 %) |
| merging two passes on one framebuffer that have draws (Hollow Knight's two window passes: about 0.4 ms by passbench's costs) | not built: the moved pass needs the GL state of its original place (bindings, uniforms of shared programs, vertex arrays), and it is one game's pattern |
| a default | none: off by default. Exact by construction (the fake driver's tests; pictures within the run-to-run floor), but of the seven games measured one gains (White Mirror +2.2 %), and a wrapper for every GL entry point is a large layer to put in front of every game: a candidate for a default only after the regression rig has run every game with it |

### A cache of a pass's unchanged leading draws (prefixcensus, 2026-11-22: not built)

The idea: within a pass the draws go back to front after the clear. If a pass's first N draws read exactly
what they read a frame before (state, uniforms, vertex and index bytes, textures), the target after draw N holds
the same pixels, so the host could restore a saved copy of the target (one opaque copy) and go on with draw
N + 1: exact by construction, nothing per fragment changes. It pays while the prefix is long and stable.
Measured before building anything, and the answer is no: **in Hollow Knight the stable prefix is 0 - 6 % of a
frame's fragments.**

**The census.** `tools/prefixcensus` (Rust, no dependencies; `docker run --rm -v $PWD:/w ua-rust sh -c 'cp -r
/w/tools/prefixcensus /tmp/p && cd /tmp/p && cargo build --release -q && ./target/release/prefixcensus
/w/<trace.gz>'`) reads a `UA_GL_REC_FILE` trace (pixels not needed) and follows the GL state call by call:
buffers' bytes (data, sub-data, maps), vertex arrays, each program's uniform values and sampler names (from its
sources), texture bindings and a version of each texture's contents (its uploads; for a render target the
operations of the pass that drew it, so a draw that samples a target repeats only if that pass did), the
fixed-function state. Per pass (the operations between two binds of a draw framebuffer, matched to the pass at
the same place in the frame before) every draw, clear and blit is compared twice: *strict*, the bytes of the calls
since the operation before; and *by what it reads* (the program, its uniforms, the textures its samplers reach,
the vertex bytes its indices reach whatever buffer and offset hold them, the state). It reports the leading
operations that repeat, what differs in the first that does not (which uniform and by how much, positions, index
count, a texture's contents), the fragments the repeat stands for, runs that begin at a later restart point (a
whole clear or invalidate, an opaque whole-target draw or blit), and a simulated cache (a snapshot after the
repeated operations once two frames in a row repeat them and they are worth half a target of fragments; restored
while every frame still repeats them; a pass that repeats whole is left out without a copy). Fragments are
estimated, not counted: each draw's triangles through the program's `unity_MatrixVP * unity_ObjectToWorld`, cut to
the view volume, the viewport and the scissor, culled by winding: what is rasterized, before depth, stencil and
discard (King's Pass's scene pass: 8.9 layers; the counters above gave 6.98 + 2.00). `--skip-empty` leaves draws out
that cannot rasterize (every triangle with two identical corners or outside one clip plane); `--dump <frame>`
lists a frame's operations, `--src <program>` a program's sources, `--timeline` one line a frame; `--last`,
`--skip-end` choose the frames.

**Recorded** on the RG34XX-SP (Knulli), 64-bit, the port's settings, `UA_GL_REC=census UA_GL_REC_FILE=...`
(the recording itself slows King's Pass from 53 to 40 fps and the fight from 42 to 24, so two frames are further
apart in the game's time than in play):

| scene (frames compared) | a frame's fragments | in repeated leading operations, strict | by what is read (mean) | frames with >= 25 / 50 / 75 % of their fragments in them | scene pass (720x450): operations, layers, leading operations repeated (median), its fragments | background camera's pass (576x360): the same | the simulated cache |
|---|---|---|---|---|---|---|---|
| King's Pass, standing (600) | 5.93 M | 0 % | 6.4 % | 9 / 0 / 0 % | 52, 8.9, 1 (the clear), 2 % | 8, 1.43, 6, 87 % | 0.31 M fragments a frame (5.2 %) |
| King's Pass, walking left and right (600) | 6.05 M | 0 % | 0.0 % | 0 / 0 / 0 % | 58, 9.4, 1, 0 % | 11, 1.15, 1, 0 % | nothing |
| Hall of Gods, the Gruz Mother fight (700) | 9.32 M | 0 % | 3.1 % | 0 / 0 / 0 % | 68, 10.8, 1, 0 % | 25, 7.35, 1, 16 % | 0.10 M (1.0 %) |

Later restart points add nothing in any scene (the same percentages): no opaque whole-target draw sits inside
the scene passes after their first draw. No repeated draw writes depth or stencil. City of Tears, a bench and a
second room were not recorded: these three decide it.

**Why the prefix ends where it does.**

- *A moving particle batch feeds the scene's first draw.* The scene pass begins with a clear and then the blurred
  background's copy, an opaque full-screen draw. That texture is the end of the background camera's pass and its
  blur, and the background camera's pass has one particle batch (60 quads, the 7th of its 8 operations at King's
  Pass) whose vertex positions differ from the frame before in 479 of 600 frames standing and whose index count
  differs in 69 more. So the scene pass's very first draw reads other pixels in 548 of 600 frames, and everything
  after it is blended over it. (In the other 52 the whole background chain repeats.)
- *Swaying sprites all through the order.* In those 52 frames the scene pass repeats 8 operations (26 % of its
  fragments) and ends at the first sprite of the grass shader, whose vertex shader moves the vertices by
  `sin(_Time.y * _SwaySpeed + ...) * _SwayAmount` (`_SwayAmount` and `_PushAmount` are not 0: it does sway); 11 of
  the pass's 52 operations use it, between the 9th and the 35th, with the large static layers between them. The
  `_Time` uniform is not a stray upload: only the three shaders that read it get it.
- *The arena's camera scrolls.* Gruz Mother's arena is wider than the screen: `unity_MatrixVP` differs from the
  frame before in 547 of 700 frames of the fight (median largest difference 0.11; under 1e-4 in 105 of them, the
  camera easing to rest, which still moves pixels), in 599 of 600 walking. In the fight's 153 still frames the
  background pass repeats 15 of 25 operations, then meets the audience's animated batches (index counts and
  positions change), and the scene pass's first draw, the background copy, differs in 698 of 700 frames; animated
  batches recur every few operations through the rest.
- *Strict comparison never matches.* Byte for byte the call stream differs before the first draw of every pass
  in every frame: Unity takes each frame's dynamic vertex and index buffers from a pool, so the names in
  `glBindBuffer` rotate (and the trace shows a 1,088-byte `glBufferSubData` a draw into a buffer no program
  reads: the shaders declare no uniform block). Only a comparison of what each draw reads finds the repeats above, and that needs the state following
  the census tool does, on the render thread: the bytes of every map kept and hashed (165 - 300 KB a frame).

**What it could give.** The only stable prefix is the background camera's first 6 draws at King's Pass,
standing: 0.23 M fragments a frame restored plus the 9 % of frames in which the whole background chain repeats,
0.31 M in all: at the 5.7 ns a fragment of "Sprites' transparent texels" (1.85 ms a 720x450 layer) 1.8 ms, less a
576x360 copy a frame to restore (0.19 ms by passbench's 0.30 ms per 720x450 copy): about 1.6 ms of an 18.9 ms
frame, in the one scene of the three where UnityMain, not the GPU, is the limit (53 fps; were the GPU alone the
limit, 58 at best). In the fight, where the GPU is the limit: 0.10 M fragments, 0.5 ms of 23.6 ms (42.4 -> 43.3
fps) before the comparison's CPU time on a render thread that already uses 20 M cycles a frame there; walking:
nothing, and the comparison still runs. Not built.

What an implementation would have had to respect, for the record: the snapshot must carry depth and stencil if a
prefix draw writes them or a later draw tests what the prefix wrote (none here: the sprites test depth without
writing, the stencil operations keep); a multisampled target cannot be restored by one copy; a program whose
uniforms change needs no special case (it is simply not a repeat), but a texture written in the frame (an upload,
or a pass that drew it: the grab copies and blur targets) must count as changed unless its own inputs repeated;
saving splits the pass on a tiler (a store and a load of the target, 0.2 ms each at 720x450); and a pass may be
left out whole only if its target still holds its result or every reader of it is left out too.

**The trace writer lost particle buffers' bytes (fixed).** Unity maps a particle system's vertex and index
buffers at the start of the pass, then maps, writes and unmaps the sprite batches' buffers on the same targets,
and only then binds the particle buffers again to flush and unmap them. `UA_GL_REC_FILE`'s writer (glrec.c) and
`glreplay` kept one open map per target, so those late flushes were written without their bytes and replayed
into nothing: in every trace recorded before 2026-11-22 the particle batches have all-zero vertices (degenerate
triangles, no fragments; King's Pass: about four draws a frame, 7,000 flushes in a 3,700-frame trace). The game itself
was never affected (the writer only observes). Both now keep maps by buffer (test_glrec's file scenario holds a
map across another on its target; the replayed bytes are checked in pointer_test.sh's glreplay test). The
replay measurements made before the fix (Mesa against libmali call by call, `--zero-discard`, the Mali against
itself) replayed slightly less GPU work than the game's frame, the same in both arms of each comparison.

## The render thread's draws (drawbench, 2026-11-04)

Where a scene is held by Unity's render thread rather than the GPU (Hollow Knight's Greenpath on the
RG34XX-SP: ~200 draws, ~4,000 GL calls a frame, the render thread ~21 ms of a 26 ms frame, the Mali
driver 40 % of it), what a draw costs the thread is the frame rate. `UA_GL_REC=census` there, per
frame: `glVertexAttribPointer` 700, `glBindBuffer` 480, `glBindTexture` 430, `glUniform4fv` 350,
`glMapBufferRange`, `glFlushMappedBufferRange` and `glUnmapBuffer` 323 each, `glActiveTexture` 260,
`glDrawElements` 198 (+ 11 `glDrawElementsBaseVertexOES`), `glUseProgram` 100, `glTexParameteri` 94.

`runtime/host/drawbench` (`./drawbench [seconds] [draws]`, on the fbdev window as passbench; on muOS
with `LD_LIBRARY_PATH=/lib32:/usr/lib32`) draws a frame of 200 sprite chunks (16 quads each, written
that frame) the way Unity's DynamicVBO does and three other ways, a texture bind and every other draw
a program switch as in the game ("flat": without them). The CPU's time, the GPU's work too small to
matter (muOS, CPU at 1800 MHz):

| geometry | us a draw | flat |
|---|---|---|
| Unity's: two pooled buffers a draw, each mapped (write, invalidate range, explicit flush, unsynchronized), written, flushed, unmapped | 48.8 | 38.6 |
| the same buffers with persistent, coherent storage mapped once (`UA_GL_PERSIST`) | 36.2 | 29.4 |
| one persistent buffer for all of it, each draw at its own offset | 33.5 | 28.7 |
| that, the attribute pointers set once and `glDrawElementsBaseVertex` | 34.3 | 26.8 |
| `persist`'s buffers with a vertex array object each, made once (a bind instead of the pointers) | 40.9 | 29.6 |
| `persist` without the `glDrawElements` (every other call of a draw) | 2.9 | 2.5 |

(The last two from a second session, where `persist` measured 40.1 / 31.2 and the arena 34.8 / 27.8.)

A quarter of a draw's cost is the map, the flush and the unmap; `UA_GL_PERSIST` takes it (Greenpath
37.8 / 37.5 -> 39.2 / 39.2 fps; [runtime.md](runtime.md)). The rest is the draw call itself: the
Mali driver sets nothing up when the state is set (every state call of a draw together 2.5 - 2.9
us) and does all of it in `glDrawElements` (30 - 37 us), so leaving out state calls that change
nothing (`UA_GL_STATE`) or binding prebuilt vertex array objects gains nothing; what a draw reads
does count: a texture bind and a program switch 7 - 10 us at the draw, each buffer object of its
own ~2 us (the arena: `UA_GL_ARENA`, [runtime.md](runtime.md)). Fewer draws would be the next
step, and Unity's are already batched as far as their order allows: Greenpath's alternate between
two atlases with one program, sprite by sprite in depth order (`UA_GL_TRACE_DRAWS`).

What a draw costs grows with what it draws: the same 3,200 quads a frame on the Knulli's Mali-G31
(`./drawbench 2 <draws> <quads a draw>`, `persist`): 200 draws of 16 quads 8.99 ms a frame (44.9 us a
draw), 50 of 64 5.95 ms (119 us), 25 of 128 4.76 ms (190 us): about 24 us a draw and 1.1 us a quad.
So putting draws together saves the fixed part only, ~20 us for each draw that is no longer made.

Draws merged in the held frame (`UA_GL_MERGE`, 2026-11-08): Greenpath's runs of one program's sprites
(their textures and transforms differing) made as one draw each, through twin programs that read the
per-draw values from arrays and the texture from up to four samplers; checked byte for byte against the
game's own draws (muOS 3,531 runs, Knulli 7,763, G350 177: 0 pixels differ). Draws 163 -> 104 a frame
(muOS), 238 -> 138 (G350), and still slower: Knulli 48.2 / 48.2 fps against 51.2 / 50.8 with the
recorder alone and 52.5 / 52.2 as released (the render thread's submission 9.5 -> 12.3 ms a frame, the
scan 2.0 of it); G350 29.2 / 28.9 against 30.5 / 30.0 (its GL thread 29 -> 32.5 ms, the scan 3.2). The
~80 draws left out are worth ~1.8 ms a frame on the H700 by the measure above, and each merged run
costs about as much again (the twin's program bound and unbound, its uniforms, the geometry's pointers
set and set back, the textures of three more units). On the way: rewriting the game's own programs
instead of twins cost every draw (Mali copies a program's whole default uniform block at each draw:
muOS 53.7 -> 49.2 fps with nothing merged), and a one-byte vertex attribute is converted by Mali's
driver on the CPU at every draw (12 % of the G350's GL thread until the selector became a float).
Option, off.

The exact small items together (2026-11-08): `UA_FAST_VERTS=1`, `UA_INV_MEMO=1` and asmpatch's
`playmaker-idle` at once against none of them, on the release settings otherwise (Knulli, A B A B):
Greenpath 51.9 / 52.0 fps against 51.8 / 52.3, City 51.6 (steady; 50.8 with a stall) / 52.1 against
51.9 / 52.0. Each alone was within noise and so are the three stacked: about 0.1 fps. The main thread
and the render thread are both near the frame's length there, so what one of them saves the other
still waits for. All three stay options, off.

What holds Greenpath at 52 on the RG34XX-SP (Knulli, the release's settings, 2026-11-08): all three
at once. The GPU, counted over 40 s of the walk (`gpucnt sample`): active 92 % of its cycles at 554
MHz on average (the governor at its 600 MHz thermal cap most of the walk, 696 now and then), 9.9
million cycles a frame, 97 % of them fragment work (768,000 warps a frame: about 17 layers of the
540x338 picture); during the loading screens it idles at 240 MHz, so a sample that takes them in reads
far lower. The main thread: on a CPU 88 % of the time, 1.5 ms a frame waiting for the previous frame
to be presented; the render thread's GL calls 9.4 - 9.7 ms a frame (`UA_GL_REC=time`) on top of
Unity's own work there. Under half the pixels (`UA_RENDER_SIZE=360x240`, a
measurement) gives 52.0 -> 55.8 fps, not 60: with the GPU's work more than halved, the threads hold
the frame at ~56. So no one change of one of the three shows much; 60 there needs about 15 % off the
GPU's work and about 10 % off each thread together. The frame (`UA_GL_TRACE`): 12 passes, the
darkness cutout camera's (cleared, usually nothing drawn; the scene's darkness sprites read it), two
on the window (the bars at the start, the picture at the end), the scene, five bloom passes at
135x84, two post passes, the HUD over the post result; `glBindFramebuffer` 144 us of the render
thread each (1.7 ms a frame: the driver submits the pass before at the bind).

Thread placement in Greenpath (muOS, `UA_GL_PERSIST=1`, every run from 50 C): the render thread alone
on core 3 and every other thread on cores 0 - 2 (`UA_AFFINITY='UnityGfxDeviceW:3 *:0-2'`) 40.1 /
40.3 fps and no hitch of 100 ms, against 39.0 (a screenshot's 1 s stall in it; ~39.7 without) with
the threads free; the main thread on core 2 as well, 40.6 with three hitches.

## Enter the Gungeon on the BattleXP G350 (RK3326, 2026-11-08)

The min-spec handheld: dArkOS, four Cortex-A35 at 1.5 GHz, a Mali-G31 at 400 MHz (devfreq 400 / 480 /
520; it never left 400 in a fight), libmali r13p0 through SDL's KMSDRM, 640x480, 895 MB, no swap. The
fight is the Knulli's: the Keep's first enemy room, the floor seed fixed and the player taking no
damage (test-only, never shipped), the route through `input.req` after the Keep's music event, average
fps of the [fps] windows of the fight (route + 44 - 78 s) and the room entry before it (+19 - 44 s),
EmulationStation stopped, every run from 50 C.

What it took, in order:

- **A hang at the first load** (3 of 5 launches as installed: no frame for 60 - 300 s, RSS flat at
  ~500 MB). `UA_PROF` with `UA_PROF_START` caught UnityMain at 100 % in `Dictionary.TryGetValue` under
  PlayMaker's `ActionData.GetActionTypeHashCode` while Unity's loading thread ran
  `PlayMakerFSM.OnAfterDeserialize`: two threads had loaded FSMs into PlayMaker's unlocked static
  lookups at once. asmpatch's `playmaker-loadlock` (tools/asmpatch/README.md, "Fixes"): 6 of 6.
- **Memory at the Keep's load:** MemAvailable 43 MB at 120 s and falling (RSS 781 MB), the memory
  watchdog's stop. `/proc/<pid>/smaps` (`pmu-dev memprof`) showed ~490 MB anonymous (Mono's heap
  grows 64 -> 216 MB over the load; `GC_FREE_SPACE_DIVISOR` changes nothing in Unity 2017.4's Boehm)
  and ~270 MB outside smaps (the GBM driver's buffers: VmRSS minus smaps). The game's 157 readable
  textures (180 MB of RGBA32, the textures step leaves readable ones as they are) were held twice:
  pmu's `textures.readable = "release"` (porting.md, "Small handhelds") kept the pixels and cleared the
  flag, all but `occlusion_layer_source`, which the game resizes and fills (released by mistake it
  threw 4,000 `UnityException`s a fight and cost the occlusion). Lowest MemAvailable over a whole run
  since: 95 - 117 MB.
- **The fill:** the port's old fill on handhelds without sunxi's scaler was the game's Uniform Scaling
  (post effects at the panel's size). Now `UA_RENDER_SIZE=480x360` everywhere: the present thread
  scales it to 640x480 in one blit; the 16:9 picture fills the width (640x360).
- **The present thread and the GL thread** (release-time QUALITY Low/Low, before the HUD patch): fight
  29.77 fps with `UA_PRESENT_THREAD=1`, 31.07 with `UA_GL_REC=auto` too (room entry 29.96 -> 30.64,
  about 15 MB more memory).
- **What holds it then:** UnityMain on a CPU 98.6 % of a 20 s profile (33 ms frames), the render
  thread 22 %, `ua_glthread` 39 %, `ua_present` 4 %; the GPU stays at 400 MHz. UnityMain: libunity
  46 %, managed 29 %, libc 12 %, Mono 8 %; `Camera.Render` 17 % inclusive; about 5 % in futex wakes of
  the job workers (ua_host's futex from libunity+0x1db848). One job worker (`-job-worker-count 1`):
  31.01 against 31.40 fps, no gain.
- **The port's lowest settings and the HUD patch** (portmaster-gungeon ba683b7: the HUD drawn again
  only when it can have changed; the settings Low lighting, Very Low shaders, reflections off, Low
  debris; the same room and enemies as before): fight 37.44 / 37.93 fps, room entry 35.98 / 36.26 (a
  rehearsed install, ua_host of 2026-11-08 noon). Very Low debris (a first try) changes the floor's
  generation: the same room with other enemies (38.3 - 38.6).
- **The release candidate set up on the handheld** (portmaster-gungeon 27aebd7, ua_host and pmu of
  main 717884e; the setup 1122 s, the tools' peak 335 MB): **fight 40.13 / 39.11 fps, room entry
  38.88 / 39.72, p99 33 - 35 ms in the fight, lowest MemAvailable 107 - 109 MB**.

Hitches left (the same runs): the room entry has 12 - 18 frames over 50 ms (p99 80 - 118 ms). In
them (`UA_PROF=200` over the entry, `pmu-dev profsum --slow 50`: 20 frames) UnityMain is on a CPU 66 % of
the time, 46 % of that in Mono's runtime: the JIT compiling the enemies' code at its first use
(`BehaviorSpeculator.Update`, `UpdateBehaviors`, `get_LocalDeltaTime`, dfGUI's `get_IsVisible`); the
other 34 % it waits for the render thread, which links 3 GPU programs there (317 ms; `UA_GL_PROGLOG`).
Every launch also linked about 150 programs before the first frame (10 s of the time to the title),
with or without the GL thread, though Unity's binary cache held 258. Why (2026-11-09): `inotify` on
`data/cache/UnityShaderCache` during a launch and the binaries' hashes in `UA_GL_PROGLOG` show Unity 2017.4
reading every cache file but calling `glProgramBinary` for only about half; for the others it compiles and
links the sources again and writes the same bytes back (97 files kept, 29 loaded and still rewritten, 103
never loaded: Unity's own choice before the driver sees them; the 32-bit `readdir` lists the folder whole).
ua_host's `UA_GL_PROGCACHE=1` (runtime.md) caches below it, keyed by the sources, types, attribute
bindings and the driver: links per launch 129 -> 63 -> 15 -> 11 over the first launches (each new program
once), then 0 in a whole fight run (165 from the host's cache, 0.3 s); the launch to the Keep about 13 s
shorter. The same on the RG34XX-SP with muOS (Mali r20p0): 253 links, then 3, then 0. The room entry's
hitches stayed (3 links of 317 ms had been in them; the JIT is the rest): `UA_JIT_WARM=2`, the warm-up of
the methods a run compiled, now on Mono 2.6 too (runtime.md), took them from 16 to 6 - 7 frames over 50
ms (p99 79 - 86 -> 48 - 50 ms, two pairs), 693 methods compiled ahead in 1.7 s over the title and the first
load (1,305 in 2.1 s on muOS). Mono's invoke cache and fast thread-local reads (`UA_MONO_INVOKE`,
`UA_MONO_TLS`, on by default): fight 36.5 fps without, 40.4 with. All of it in the port (portmaster-gungeon
c0da303, with the port's df-no-body patch; the second launch after the install): **fight 42.3 fps, room entry
42.8 (7 frames over 50 ms, p99 44 ms), lowest MemAvailable 198 MB**.

The same port on all three handhelds (portmaster-gungeon c0da303 set up by a rehearsal of its zip, each in a
folder of its own; the Keep's first fight, fixed seed, no damage; the room entry is the 25 s from the corridor
to the first enemies; the first launch fills the host's program cache and the JIT warm-up's list):

| handheld | room entry, frames over 50 ms: first launch -> later launches | room entry p99 | fight | fight p99 |
|---|---|---|---|---|
| RG34XX-SP, Knulli | 11 -> 1, 1 | 48 -> 29, 28 ms | 59.4 fps | 21 ms |
| RG34XX-SP, muOS | 10 -> 3, 2 | 38 -> 28, 25 ms | 62.0 fps | 22 ms |
| BattleXP G350, dArkOS | 15 -> 7, 10, 8 | 86 -> 44, 42, 46 ms | 42.3, 42.1 fps | 31, 30 ms |

What is left on the G350: two frames of about 200 - 230 ms at the corridor's and the enemy room's doors in
every run, in which UnityMain waits for the render thread, the render thread for ua_host's GL thread, and the
GL thread in a futex of the Mali driver (the driver waiting on the GPU or its memory), then a few frames of
50 - 100 ms. `UA_FAST_CLOCK` cannot read the timer's counter on this kernel (no gain, 41.4 against 42.1 fps).
Loads
are long on the A35s: from the launch to the title about 65 s (frames of 9, 34 and 9 s: Unity's asset
loading under PickupObjectDatabase, CPU-bound), Quick Start to the Keep about 45 s (frames up to 10 s
behind the game's loading screen). The setup on the handheld: 1157 s with EmulationStation running (tools'
peak 331 MB, at least 424 MB available).

Memory in the heavy fights (gungeon-main's benches, 2026-11-09: the Forge's busiest room, fixed seed, no damage,
EmulationStation stopped): Mono's heap grows to 264 MB over the Forge's load, in 26 steps, with 21 full
collections of up to 0.97 s (world-stopped marking, `GC_PRINT_STATS=1` in the game's environment; all inside
the loads, none in the fight). Capped at 180 MB (`GC_MAXIMUM_HEAP_SIZE`) the load ends in an
OutOfMemoryException: the live data passes ~176 MB there, so at most ~88 MB of the heap is slack. The rest of
the game's ~750 MB: Unity's own allocations (anonymous memory 500 MB with the heap), the Mali driver's 213 MB
(194 MB of it textures, the ASTC atlases: `mem_profile` of the game's context in the driver's debugfs), files
~35 MB. `UA_GC_GROW=250` (runtime.md; a collection whenever the heap grows during a load with under 250 MB
available): heap 264 -> 224 MB, lowest MemAvailable 82 -> 140 MB, the fight's fps the same (22.4), about 2.7 s
more collection in the floor's load. With 110 MB held by another process (EmulationStation's size in its menu)
the load still runs short (35 MB at the watchdog).

The heavy fights at the clocks a player gets (2026-11-10; portmaster-gungeon 31a5263 with gungeon-main's
physics-skip, half-rate and hud-half, `UA_GC_GROW=250`, EmulationStation stopped; the benches' rooms named,
`UA_BENCH_WARP=room:<name>`, as the busiest pick changed between runs): dArkOS's EmulationStation launches a
port through `sudo perfmax performance` (CPU, GPU and memory controller on their performance governors) and
`sudo perfnorm` after it, which the harness now does the same way (porting.md, RK3326):

| bench | idle governors: fps, p99, frames over 50 ms | perfmax: fps, p99, frames over 50 ms | lowest MemAvailable |
|---|---|---|---|
| the Keep's boss (Gatling Gull) | 27.7, 110 ms, 119 | 36.1, 61 ms, 22 | 235 MB |
| Boss Rush's High Dragun | 32.7, 96 ms, 63 | 34.5, 102 ms, 55 | 208 MB |
| the Forge, Forge_Joe_Hot_Fire_002 | 23.7, 68 ms, 119 | 27.4, 57 ms, 37 | 144 MB |
| Bullet Hell, Hell_Hath_No_Joery_007 | 22.9, 86 ms, 177 | 25.9, 62 ms, 67 | 177 MB |

With 110 MB held by another process (EmulationStation's size in its menu; it gives its memory back under
60 MB available): Bullet Hell fits (lowest 69 MB, fight 27.7 fps); the Forge's load reached 58 MB, where the
stand-in gave its memory back (fight 28.3 fps). A census of the Forge's fight
(`UA_DUMP_TEXTURES`, runtime.md): 632 textures, ~168 MB: the ASTC atlases 106 MB, and ten 960x1080 RGBA
render textures of 40 MB that the Ammonomicon's page renderers hold for the whole run while the book is shut
(`AmmonomiconController.PrecacheAllData`); the CJK font atlases are not loaded in an English game; 4,173
meshes, 457k vertices, all readable.

### The G350's frame by thread and by area of work (Enter the Gungeon, 2026-11-13)

Five fixed scenes at the clocks a player gets (perfmax), EmulationStation stopped, a cool start: one plain run each and
one `UA_PROF=100` run (30 s from 20 s into the fight; the threads' own CPU time from their `/proc` user + kernel ticks;
UnityMain by symbol with Unity 2017.4.27f1's symbol files). The profiler itself costs about 8 % of the frame rate on
the A35s (Bullet Hell 26.57 -> 24.43 fps), so its shares are scaled to the plain run's frame. UnityMain, ms a frame
("libunity" = the engine's own code plus the libc, ua_host and Mono time under an unwound engine caller):

| scene | frame | scripts (JIT code) | libunity | of it: draw loop, behaviour dispatch, icalls, transforms, job semaphores |
|---|---|---|---|---|
| Bullet Hell, Hell_Hath_No_Joery_007 | 37.6 ms (26.6 fps) | 14.9 | 19.9 | 5.9, 2.8, 2.6, 2.3, 1.5 |
| the Forge, Forge_Joe_Hot_Fire_002 | ~33.7 ms* | 12.3 | 18.8 | 5.5, 2.7, 2.5, 1.9, 1.6 |
| the High Dragun | ~28.5 ms* | 8.1 | 18.2 | 5.2, 2.0, 3.4, 1.7, 1.5 |
| the Keep's boss | ~26.1 ms* | 8.6 | 15.6 | 4.8, 2.0, 2.0, 1.5, 1.3 |
| the Keep's first fight | ~20.6 ms* | 6.1 | 13.0 | 4.4, 2.1, 1.0, 1.0, 1.5 |

\* the profile run's frame x 0.92 (Bullet Hell's ratio). What differs from the H700 (the same buckets on an RG34XX-SP
profile of Bullet Hell, 28.6 ms): script code 1.19x slower, the engine 1.41x, most in its pointer-chasing parts (the
draw loop 1.69x, transforms 1.64x, allocators 1.6x), least in the job semaphores (1.07x). libc is 7.5 % of UnityMain
there (the H700: 3.8 %): the G350's kernel does not let user space read the ARM timer, so ua_host's futex spin is off
and every job-system semaphore post and wait is a system call (`bionic_sem_post` 1.1 ms a frame, `bionic_sem_wait`
0.3). UnityMain is never short of a core (waiting for one 0 % of its samples; the four cores are about half busy, 2.0
cores of work): GL thread 26 %, render thread 20 %, the silent sound output 8 %.

Unity 2017.4's job workers are three threads called `Worker Thread` (`UA_PROF_THREADS='...,Worker*'`; the
`Job.Worker*` names are Unity 2018 and later's) plus one more of that name. On the G350 they use 9.7 ms of CPU a frame
in the Forge and 2.6 at the Keep's boss, and 64 % of their time on a CPU is the semaphore: `syscall` from
`bionic_sem_wait` (Forge: 15.7 ms a frame of their samples there against 8.4 ms of jobs, mostly the Forge's particle
systems), the wake-up herd of a post that wakes all three. Unity 2017.4 has no `-job-worker-count` switch (the
library has no such string): the count is chosen where the queue is made, `CreateJobQueue(name, workerName, -1)`,
-1 becoming the big cores less one.

## Where a game's memory goes on a 1 GB handheld (Hollow Knight, 2026-11-12)

Hollow Knight with release 2026.11.12's settings (textures at 0.375 in ASTC 6x6, 16 MiB of a scene's sound decoded),
City of Tears after the bench's walk (the city spot save, right 25 s and left 25 s with attacks and jumps),
EmulationStation stopped.

**How to look.**

- **The kernel's view.** `VmRSS` (`/proc/<pid>/status`) is the process's pages in `/proc/<pid>/smaps` plus the
  Mali driver's pages for it (kbase charges them to the process; smaps does not list them): RG34XX-SP 593 = 481 +
  109 MB, G350 617 = 499 + 119 MB. In smaps the libraries' code (libunity 19 MB, libmali 12 - 17, Mono 6) is clean
  file pages the kernel can drop and read back (on the G350 near the floor it does: hitches); the rest is anonymous.
- **Who mapped it.** `UA_MEM_LEDGER=1` (runtime.md) notes every mmap of the game's Android libraries and reports,
  with the census, what each holds resident (mincore), and glibc's malloc arenas: libunity 239 MB resident (Unity's
  allocators), libmonobdwgc 119 MB (Mono's heap), malloc 78 MB in use with 2.5 MB free in its arenas (nothing to
  gain from malloc's settings), the JIT's code 4 MB. `UA_MEM_LEDGER=2` also follows the libraries' malloc calls.
- **Unity's view.** The census (`UA_DUMP_TEXTURES=req` or `UA_DUMP_MEMORY=req` with the bench's `census` plan step):
  a release player answers the Profiler's totals: Unity allocated 196 MB of 291 MB reserved (the rest are pages its
  allocators keep: about 45 MB of them resident), Mono's heap 112 MB (88 used); textures 79.1 MB by Unity's own
  count (the census's per-texture estimate gives the same), render textures 3.8 MB (six at 540x360), readable
  textures' CPU copies 1.5 MB, meshes 0.3 MB, decoded sound 13 MB.
- **The GPU driver's view.** `/sys/kernel/debug/mali0/gpu_memory`: each context's pages. The G350's kbase (libmali
  r13p0) also has `ctx/<pid>_<n>/mem_profile`, what the userspace driver says each page is for, by channel and size:
  Texture 96 - 99 MB of 118 - 122, Buffer 9 (8 MB of it the port's GL arena, 4.5 used), driver heaps and frame
  memory about 14. The RG34XX-SP's kbase (ukv11.17) has none. Both keep each context's freed pages in a pool (up to
  16384 pages, 64 MB, then the device's) that neither VmRSS nor MemAvailable counts: a driver setting, not the port's.
- **Unity's allocator statistics** (`-log-memory-performance-stats`) print at a clean quit, which the player does
  not reach under ua_host (`UA_QUIT_CLEANUP=1` stops at "Timeout while trying to pause the Unity Engine").
- **Read smaps only at the end.** Reading a big process's smaps holds its memory map: a 5.6 s stall on the G350 in
  the middle of a walk.

**What the textures are.** Two allocations of 17.8 MB and five of 4.46 MB stand out in the G350's profile; the
census names them: TextMeshPro atlases of the languages not played, uncompressed (Alpha8, a byte a texel):
`chinese_body Atlas` and `chinese_trad_body Atlas` (4096x4096), `chinese_body_bold`, `japanese_title`,
`japanese_body`, `korean_body`, `japanese_body_bold` (2048x2048), the Russian ones (2048x1024 and smaller):
55.5 MB of the 79 MB of textures in City of Tears; the room's own art is about 20 MB. The first scene's shared
assets also hold the CJK font files as Font objects with their data (NotoSerifCJKsc-Regular 22.5 MB,
NotoSerifTC-Medium 9.5 MB: the 32 MB fully resident anonymous mapping of both handhelds' smaps). Hollow Knight's
`ChangeFontByLanguage` components (676 in City of Tears) hold every language's font, so every scene with text
reaches them, every scene's PreloadData lists them (Unity loads them again with each scene, also after they were
given back), and the textures step leaves them as they are (`sharp_names`; Alpha8 is a byte a texel already).

**The cut.** The setup's `lazy` step (rust-setup.md) leaves them out of every PreloadData and the ResourceManager's
dependency lists, and `UA_UNLOAD_ASSETS` (runtime.md) gives back what the start loaded (10 - 14 s after the first frame:
the atlases and both fonts; 27 - 39 s: `japanese_body_bold` that the menu loaded); after the next scenes none came
back. A game that shows one (its language's) loads it again at once and keeps it. City of Tears after the walk,
census runs (the room's loads took as long as before: the G350's title 10.3 / 9.9 s, the save 7.4 / 7.3 s):

| | RG34XX-SP, release's data | lazy + unload | G350, release's data | lazy + unload |
|---|---|---|---|---|
| game, VmRSS | 593 MB | 480 MB | 617 MB | 492 MB |
| Mali driver's pages | 109 MB | 52 MB | 119 MB | 60 MB |
| CPU side, smaps | 481 MB | 426 MB | 499 MB | 433 MB |
| lowest MemAvailable | 308 MB | 421 MB | 231 MB | 353 MB |
| Unity allocated (reserved) | 196 (291) MB | 153 (255) MB | 196 (291) MB | 153 (257) MB |
| textures, Unity's count (G350: Mali's Texture channel) | 79.1 MB | 20.9 MB | 98.6 MB | 33.9 MB |

(Mono's heap differed between runs by up to 16 MB resident: about 100 - 110 MB is the change.)

The G350 with `UA_MEM_LEDGER=2`: of glibc's 91 MB (in use and mmapped chunks), Mono's runtime holds 41 MB
(270,000 blocks: metadata and JIT records), libunity 12 MB, the host's libraries (the Mali driver's userspace
part, SDL, ua_host) the rest, about 38 MB.

**What is left.** Unity keeps about 40 MB of freed pages resident in its allocator blocks (allocated 153 MB,
libunity's mappings 195 MB resident): smaller `memorysetup-*` blocks through `UA_BOOT_CONFIG` may give some back
(not measured yet). City of Tears' two 312 s music layers are compressed in memory (about 12 MB) while a third
streams: streaming them would save that, at the risk of the layers drifting apart (the game keeps them in step),
an audible change: not done. The async upload buffer is 4 MB and persistent (`UA_ASYNC_UPLOAD=transient`, not
measured). The Mali driver's own heaps and frame memory (about 18 MB on the G350) and its context pools are the
driver's. Mono's heap (96 - 112 MB) and its runtime's 41 MB of malloc are Mono's side, not looked at here.

### Rewired's per-frame work (Blasphemous, 2026-11-17)

Blasphemous's first level on the RG34XX-SP (Knulli, walking and jumping, 59.5 fps, `UA_PROF=200` for 15 s):
UnityMain is on a CPU 70 % of the time; Rewired (2017.4's `Rewired_Core.dll`, the Unity input source, the
`rewired-android` patch) is on the stack in about 9 % of its samples: `InputManager_Base.DoEarlyUpdate` 8.9 %
(it includes `Update` and `DoUpdate`; nested, so not to be added) and `FixedUpdate` 0.9 %, about 1.5 ms of a
16.7 ms frame. Within it: the keyboard (`ThreadSafeUnityInput/Keyboard.Update`, 132 `Input.GetKey` calls a
frame, and `Keyboard.UpdateData` over its button states) 2.3 %, the mouse (7 `Input.GetButton` and 3
`Input.GetAxisRaw` by name, `mousePosition`, `mousePresent`) 1.0 %, the joystick's axes and buttons by name
1.7 %, controller maps (`MapHelper.GetMaps<T>`, a generic virtual call that Mono 2.6 resolves through
`compile_generic_method` every time) 1.1 %, the rest the players' action evaluation. Rewired monitors the
keyboard and mouse because the game's Rewired data leaves them on for Android. Skipping them is not exact in
general: ua_host can send key events (`UA_KEYMAP`, the on-screen keyboard, Android's Back as Escape) and
pointer motion (`UA_POINTER`), so it would have to be a port's choice tied to those being off, and it is worth
about 0.5 ms a frame. Not done; the G350's budget may make it worth an opt-in later.

## Blasphemous's first level on the BattleXP G350 (2026-11-18)

The release install (rh6: every port optimization, the game's own settings), ES stopped, perfmax, silent, walking
right through D17Z01S01 into D17Z01S02: 57.6 - 59.2 fps, the frame 17.4 ms on average, 16.4 median, 24 - 25 p99;
about 110 of each 5 seconds' 295 frames take longer than 17 ms. 100 Hz `UA_PROF` of 25 s (Unity 2017.4.40f1's
symbols, `pmu-dev profsum --areas`):

| thread | CPU a frame | |
|---|---|---|
| UnityMain | 13.9 ms (80 % of a core; blocked the rest: job fences 2.2 ms, a script's `Thread.Sleep` 0.9) | the wall |
| UnityGfxDeviceW (render thread) | 8.2 ms | half the driver's draw calls; idle a third of the time |
| SLESNone (the silent OpenSL ES output: the FMOD player's mix) | 4.4 ms | its own core |
| Mali's command thread | 2.0 ms | |
| three job workers | 1.2 ms each | mostly idle |

UnityMain by area, ms a frame: animation 3.5 (Animator::UpdateAvatars through the Director: its jobs and the
main thread's wait for them), offscreen cameras 3.3 (the game draws its world and its UI into 640x360 render
textures), scripts' Update 2.8, waiting 2.6 (`CompleteFenceInternal`: job fences, mostly the animation's), UI canvases
1.3 (`RectTransform::UpdateAnchorPositionIfTransformChanged` alone 0.6; the canvases weigh twice their average in
the frames over 18 ms), the cameras' own draw loop 0.7, LateUpdate 0.6. The GPU (`UA_GL_TRACE_GPU=3`, each pass
waited for): 12 - 15 ms a frame in six passes (the scene 5.6, two image effects 1.0 + 2.7, a copy 1.1, the UI 2.1,
the screen 2.3): under the frame, not the wall.

Measured and not paying here (three runs each, interleaved in one hold, fps at 230 - 300 s):
- `UA_FUTEX_SPIN=50` (Unity 2017.4's job semaphores watched before sleeping; on this kernel, which lets user space read
  no timer, the watch counts loops measured at start): 58.64 -> 58.29.
- `UA_BEH_PREFETCH=1 UA_BEH_EMPTY=1 UA_INV_MEMO=1` (rows for 2017.4.40f1 added: the functions' instructions are
  2017.4.27f1's): 58.25 -> 58.12. The update loop is small here: 160 `CallUpdateMethod` calls a frame, 129 of them
  `ObjectEffect.Update` returning at once (0.2 % of UnityMain).
- The game's own V-SYNC option off: 57.28 -> 57.29. With it on, the game's `FpsLimiter.LateUpdate` sleeps the
  frame up to 1/60 s (the 0.9 ms above): it only stretches frames that were early.
- `UA_PRESENT_THREAD=full` (runtime.md).
What is left is the engine's own work on UnityMain (animation, the render-texture cameras, UI canvases).

Where the threads run (`/proc/<pid>/task/*/stat` and `status` at 240 and 270 s): every thread may run on all four
cores (`Cpus_allowed_list` 0-3), each core 50 - 58 % busy; UnityMain 81 % of a core, the render thread 46 %, the FMOD
mix 25 %, Mali's command thread 12 %, each of the three job workers about 6 %. Nothing is pinned and the mixer crowds
nothing out: the workers idle because Unity 2017.4 makes few jobs of the animation update. `Animator::UpdateAvatars`
is UnityMain on a CPU (BuildJobs, the playable graph's traversal, WriteLoop, the temp allocator), and its fences are
UnityMain joining the few jobs it made, most of which it runs itself while it waits. No exact way to spread it.

**The UI's rebuilds** (`tools/analysis/uicensus`, loaded with `UA_PROBE`): 3.7 - 4.1 graphics rebuilt a frame in the
level, none of them a no-op, and the 18 rebuilt most are the Extras menu's skin-selector previews
(`Game UI/Content/UI_EXTRAS/Options/Extras_SkinSelector/Data/<skin>/Skin`), each with an Animator playing the
Penitent's idle by setting `Image.sprite`, about every 4.5 frames each. The Extras menu stays active in the game's one UI
canvas for the whole run, its pages hidden by `CanvasGroup` alpha 0 (`ExtrasMenuWidget.ResetMenus`): every sprite change
rebuilds a mesh nobody sees and batches the whole canvas (4,200 RectTransforms) again. The rest: the fade (`UI_FADE`) and
the loading spinner while they play, the HUD's flasks and health bar when they change. Interleaved in one hold, fps at
230 - 300 s, through a measurement DLL at 215 s:

| | runs | fps |
|---|---|---|
| as shipped | 58.49, 58.41, 58.31 / 58.21, 58.44, 58.38 | 58.37 |
| the 18 previews' Animators off (changes the menu's state: a measurement) | 59.75, 59.81, 59.70 | 59.75 |
| the 18 previews' Images disabled, their Animators running | 59.86, 59.78, 59.78 | 59.81 |

The Images are the cost, not the Animators (true in this light level at 60 fps; where the main thread is full, the Animators count too and have rested as well since 2026-12-23). `asmpatch`'s `blasphemous-skin-idle` (opt-in) disables them while the skin
selector's page is hidden and gives each its enabled state back first thing in `ShowMenu`: the game's code reads and
writes those flags only there or with the page shown, and an Image enabled again rebuilds from the sprite its Animator
set, so every frame shows what the game's shows (the test drives the menu through the stand-in, a locked skin's
exception included: the same frames, 135 -> 40 rebuilds). The GPU gets the same UI: with `UA_GL_TRACE`, the UI
texture's pass is 10 draws of 336 vertices in every traced frame, patched or not (Unity 2017.4 sends nothing of a
renderer under a group at alpha 0). On the G350, the patched `Assembly-CSharp.dll` against the install's own, A P P A A P
in one hold: 58.42, 58.33, 58.49 -> 59.61, 59.86, 59.66 fps (58.41 -> 59.71), the frame 17.07 -> 16.68 ms on average,
its p99 25.1 -> 23.1 ms. The release (rh9: the patch in port.toml's list, set up by its own setup) against itself with `ASMPATCH_BLASPHEMOUS_SKIN_IDLE=off`, A P P A A P: 58.43, 58.09, 57.94 -> 59.64, 59.54, 59.75 fps (58.15 -> 59.64; p99 25.4 -> 23.3 ms); `uicensus` with the patch: 0.15 rebuilds a frame while the level fades in (the fade, the
spinner, the HUD), then none.

**The render-texture cameras** (each camera's main-thread time from `onPreCull` to `onPostRender`, image effects not
included): the world camera (`ProCamera2D/.../Camera`, every layer into the 640x360 `Game Texture`, two
`CustomImageEffect` blits and `CameraTextureHolder`'s copy after it) 2.4 - 2.8 ms a frame, the `UICamera` (layer UI into
the 640x360 `UI Texture`) 0.9 - 1.0 ms, the `Virtual Camera` that puts both on the screen (three quads; its CRT effects
are the game's option, off) 1.0 ms. Each renders once a frame and each picture is used; the two small cameras' cost is
mostly culling every renderer of the scene against their masks (`CullScene`, `GetOrCreateSharedRendererScene`) and the
per-camera setup, and `SmartRectCollider2D` snaps its objects' positions before every camera and puts them back after
(`Camera.onPreCull`/`onPostRender`, the game's own). Nothing there renders a picture twice or for nobody; cutting a
camera's culling would take engine hooks with no exactness argument yet.

## Blasphemous's later areas and bosses through its console (2026-11-20)

`tools/analysis/consolefeed` (loaded with `UA_PROBE=5 UA_PROBE_DLL=<consolefeed.dll>`, a test aid, never in a port) hands
each line of `console.req` in the game's folder to the game's own developer console (Blasphemous:
`ConsoleWidget.Instance.ProcessCommand`, whose `Update` runs in the release player too; only F1 needs a debug build) and
logs the level name whenever it changes (`[feed] <s> s: watch D06Z01S25`), so the `[fps]` lines split by room. A test
plays New Game to the first level with `UA_INPUT_SCRIPT`, then `invincible` and `load <room>` per stop, with walks and
attacks through `input.req`. The boss arenas, from the scenes' `Gameplay.GameControllers.Bosses.*` scripts: Ten Piedad
D01Z04S18, Our Lady of the Charred Visage D02Z03S20, Tres Angustias D03BZ01S01, Quirce D04Z02S22, Exposito D05Z02S14,
Crisanta D06Z01S25, the Pontiff D07Z01S02 / D07Z01S05, Esdras D08Z01S01, D09Z01S03, D17Z01S11, Sierpes D20Z02S08, the
Amanecidas D21Z01S01-04, Isidora D01BZ08S01; D22Z01 is the boss rush's copies.

Test release 2026.11.20, EmulationStation stopped, silent:

- **Ordinary areas** (Knulli, 8 zones' first rooms): 59.5 - 59.7 fps once settled; entering a new zone costs about 8 s at
  ~31 fps (every frame ~30 ms) while the zone's other rooms stream in, then a lock at 60. ua_host 659 -> 692 MB over the
  tour, at least 177 MB available.
- **Boss arenas one after another** keep memory: Knulli 694 -> 822 MB over seven (Ten Piedad, Charred Visage, Tres
  Angustias, Exposito, Crisanta, Esdras, Quirce), the last at 12.7 fps with 2.5 - 5.5 s frames at 56 MB available; the
  G350 684 -> 762 MB over four, then killed by the kernel loading Crisanta's arena.
- **Crisanta's arena alone** from the first level (G350): MemAvailable 206 MB -> killed within 5 s of the load (ua_host
  anon 253 MB + file 564 MB). That jump holds two zones (D17, D06) during the load; a player arrives from her own zone,
  not yet measured.

Scripted tests through the console, lessons (2026-11-24, the 64-bit build on muOS):

- Menus take 35 - 76 s to come up from run to run: a schedule that presses at fixed times misses. Wait for the log
  instead: the title takes its first press only after the game logs `tutorials loaded succesfully` (its spelling), the
  main menu is `[feed] ... watch MainMenu`, and a level any `s: watch D` (a save continues into its own room, not
  always the first level's).
- `load <room>` also opens a debug list of the room's doors that takes the pad; `loadnoui <room>` does not. Tutorial
  pop-ups (a first prayer, a first flask) wait for B.
- Commands sent in the same second, or while the game stalls in a load, overwrite each other if each is written as a
  new `console.req`: append to the file and `mv` it into place.
- The pad's L2 (the prayer) is an axis in Rewired's map; ua_host's scripted `l2` is a key without `AXIS_LTRIGGER`, so the
  game ignores it. A prayer is cast through the game's own animation: `prayer equip PR12 0` (gives, deciphers, equips in
  slot 0, fervour full) then `!call Framework.Managers.Core:Logic:Penitent:Animator:Play AuraTransform` (consolefeed's
  `!call`; calling `PrayerCast.Cast` directly skips the animation). The prayer ids in the data:
  PR01 03 04 05 07 08 09 10 11 12 14 15 16 101 201 202 203.
- `execution y` turns on the game's debug executions, but the enemy must still be stunned in reach: the one room with
  enemies near the start that was tried (D01Z01S03) has shield soldiers on ledges a scripted walk does not reach.

## Blasphemous's slowest rooms: three pieces of Unity's 2D physics (2026-12-23)

Three exact replacements in ua_host for Unity 2017.4.40f1 arm64-v8a, measured together on the BattleXP G350, started
from EmulationStation, same build, order off / on / on / off, boss rush fights with their timer shown:

| fps | off | on | on | off |
|---|---|---|---|---|
| Mother of Mothers, D04Z02S11 | 34.9 | 38.8 | 38.0 | 35.3 |
| Sierpes' arena, D20Z02S08 | 34.9 | 38.1 | 37.8 | 34.5 |
| Amanecida, D22Z01S14 | 45.9 | 45.7 | 48.0 | 45.5 |
| Amanecida, D22Z01S12 | 42.6 | 44.5 | 43.7 | 42.9 |
| Amanecida, D22Z01S13 | 44.8 | 48.2 | 48.3 | 44.3 |

So 3 - 4 fps in the two slow rooms and 1 - 4 in the fights (S14's first pair shows nothing: the fights aren't the same
twice). None of these places reaches 60 fps with them. Memory is level (132 - 139 MB available at the least).

### Blasphemous: the new package (hidden menu, timer, `UA_SEM_WAKE=handoff`)

With the three cuts on in every run, two more things crossed: the package's `Assembly-CSharp.dll` with the skin menu's 18
Animators at rest (`blasphemous-skin-idle`) and the boss rush timer on a canvas of its own (`blasphemous-timer-canvas`)
against the one without them, and `UA_SEM_WAKE=handoff` against off. Order new + handoff, old, old + handoff, new:

| fps | old | old + handoff | new | new + handoff |
|---|---|---|---|---|
| D04Z02S11 | 39.3 | 42.0 | 40.9 | 43.7 |
| D20Z02S08 | 39.8 | 41.0 | 40.6 | 42.5 |
| D22Z01S14 | 48.9 | 49.9 | 51.3 | 51.4 |
| D22Z01S12 | 47.4 | 48.3 | 52.9 | 53.4 |
| D22Z01S13 | 50.6 | 52.6 | 51.3 | 50.3 |

One run a cell, so only the pattern counts: handoff is ahead in 9 of 10 pairs, the package in 9 of 10 (D22Z01S13's new
runs each had a reload in their window). In runs of the two rooms alone handoff gave 40.7 - 40.8 against 39.4 - 40.5, and
`UA_JOB_BATCH=4` and `8` nothing (38.4 - 39.9). On Cuphead handoff showed no gain on this device; here the 2D game's many
short job groups wake the workers far more often, so it is on in the Blasphemous port only.

### Blasphemous: which transforms moved, asked before every ray

`autoSyncTransforms` makes every 2D query ask `TransformChangeDispatch` which transforms changed. Unity answers with jobs:
a block, a job for each range, the workers woken, all waited for, for a hierarchy or two. `UA_CHANGES` does the same walk
as one range on the calling thread when at most 1024 transforms are to be looked through. `verify` in the game: 217,506
lists, 0 different.

### Blasphemous: a ray walks the collider tree twice

`Raycast2DQuery::RunQuery` looks for the colliders the ray starts in (one walk), then casts the ray (a second walk of the
same tree), and cuts each fixture with the ray before it looks at the layer. `UA_RAYS` carries both questions in one walk
and looks at the layer first. D04Z02S11 casts 220 rays a frame (3.9 of 28.5 ms). `verify` in the game: 1,729,577 rays, 0
different.

**A check that compared nothing passes.** The first `verify` run said "0 different" with no ray compared: every ray of the
old API carries a depth filter of -FLT_MAX to FLT_MAX, and rays with a depth filter were left to Unity. Print how many
were compared beside how many differ, and fail the run when the first is 0.

### Blasphemous: a moving polygon collider is cut into shapes again

A `PolygonCollider2D` whose Transform moves is made again at the next sync, and its outline cut into convex shapes by
libtess2, though in its body's space it is the same outline. Sierpes' arena does this 16 times a frame, each time with
the same input (1.9 of 29.6 ms). `UA_POLYS` keeps the shapes of the last 512 outlines. `verify` in the game: 46,373 cuts, 0
different. A `b2PolygonShape` has 8 vertex slots and Unity sets only the first `count`: the rest hold what was in memory
before, and comparing them gives false differences.

### Blasphemous: a search of the scene for one script

`FindObjectOfType<T>()` took 32 - 42 ms on the G350: a dropped frame or two at every heavy hit (`ScreenFreeze` looks for
its manager each time), and dozens of searches at every room load. For a script, Unity lists every MonoBehaviour in memory,
sorts the list by instance id and only then asks each for its class: half the time is the walk over all objects, a third the
sort. `UA_FIND` asks for the class during the walk and sorts what is left. `verify` in the game: 143
searches, 0 different, 28.1 ms by Unity and 14.8 ms by ours (a list of 8323, 39 of them sorted). The existing `UA_ANCHOR_WALK=1` with
`UA_DIRECTOR_PREWALK=1` was tried on the same course (571 M entries walked twice, 0 differ) and gave no frame rate there.

## UnityMain's memory waits on the G350 (Enter the Gungeon, Bullet Hell, 2026-12-01)

What UnityMain's cycles wait for, counted (`hwcount` on UnityMain, the render thread and ua_host's GL thread, 20 s)
and event-sampled (`UA_PROF_EVENT`, 20 s each: `raw:0xe7` load-miss stalls every 400,000, `raw:0x17` L2 refills
every 5,000, `raw:0xe1` i-cache stalls every 400,000), the 64-bit RC on the G350 (Cortex-A35, a 256 KB L2 shared by
the four cores), Bullet Hell's busiest room, ~32 fps. Per frame:

| UnityMain | a frame | share of the cycles |
|---|---|---|
| cycles (user) | 41.4 M (IPC 0.20; the clock averages ~1.23 GHz under the thermal governor) | |
| load-miss stalls (`ld_dep_stall`) | 16.4 M | 40 % |
| i-cache stalls (`ic_dep_stall`) | 10.3 M | 25 % |
| instruction micro-TLB stalls (`iutlb_dep_stall`) | 1.3 M | 3 % |
| address and store interlocks (`agu_dep_stall`, `st_dep_stall`) | 3.2 M | 8 % |
| L1D / L1I / L2 refills | 136 K / 156 K / 172 K | |
| L1D / L1I micro-TLB refills | 20.5 K / 11.0 K | |
| mispredicted branches | 3.5 a 1000 cycles (~3 %) | |

- **Code is about 40 % of UnityMain's DRAM traffic.** The 256 KB L2 cannot hold the frame's code: the i-cache
  stalls (a quarter of the cycles) are spread over libunity (about half), the game's JIT code (a third), Mono's
  trampolines, runtime and libc. One DRAM refill costs about 145 cycles (the stall cycles over the L2 refills).
- **The load-miss stalls**: managed code 46 %, libunity 45 %, Mono's runtime and libc 6 %; very flat. The game's own
  `PhysicsEngine` (LateUpdate, the rigidbody sort, the tree query) is about 15 %; `Camera.Render` (inside
  Pixelator's `OnRenderImage`) 15.5 %; the instance-ID and wrapper lookups (`core::hash_map<int, Object*>::lookup`,
  `GetCachedPtrFromScriptingWrapper`, `ScriptingWrapperFor`, `Object.op_Equality`, `GameObject::IsActive`,
  `QueryComponentByType`) about 6 %; transforms about 3 %; the behaviour dispatch about 4 %.
- **TLBs are small and huge pages are out**: neither handheld's kernel (G350 4.4.189, muOS 4.9.170) has transparent
  huge pages or hugetlbfs (no `/sys/kernel/mm/transparent_hugepage`, no `HugePages` in meminfo).
- **The other threads share the L2**: the GL thread (libmali) takes 139 K L1I and 65 K L2 refills a frame, the render
  thread 29 K L2 refills; how many of UnityMain's misses they cause is not measured.
- **No code layout was on**: the RC's player (2017.4.27f1) has no `UA_RELAYOUT` list (`[relayout] libunity.so: no
  list for build id a024c200...: not laid out`), and one does not pay here (below).

**A code layout list for 2017.4.27f1 does not pay on Bullet Hell.** `relayprof make --split` from five other floors'
time profiles (the Keep's, Mines', Catacombs' and Forge's busiest rooms and the Keep's boss, G350): 1,858 functions,
653 KB, 333 KB of hot pieces (`relayprof check`: 50,776 of 51,248 functions can move; 2017.4.40f1's player 50,923 of
51,258). Bullet Hell, which no recording covers, A B A B in one hold on each handheld (`UA_RELAYOUT=<dir>` against
none; `hwcount` on UnityMain 25 s from 35 s after the warp; fps over 110 s from the warp + 20 s):

| | fps | frames over 50 ms a minute | i-cache stalls a frame | L1I refills | iTLB stalls | load-miss stalls |
|---|---|---|---|---|---|---|
| G350, none | 33.4, 33.2 | 15.7, 23.5 | 8.83, 8.79 M | 148, 145 K | 1.15, 1.17 M | 14.6, 14.7 M |
| G350, the list | 32.4, 32.6 | 18.0, 17.5 | 9.08, 9.06 M | 152, 151 K | 1.04, 1.03 M | 15.3, 15.2 M |
| muOS, none | 48.9, 46.2 | 0.0, 0.9 | 7.57 M (one run) | 152 K | 0.77 M | 19.6 M |
| muOS, the list | 46.3, 46.6 | 1.7, 0.9 | 7.66 M | 152 K | 0.72 M | 19.8 M |

The iTLB stalls fall 6 - 10 %, but the i-cache stalls and L1I refills do not (+1 - 3 %), and fps falls 0.7 fps on the
G350 and about 1 on muOS. A frame's hot engine code here (the list's 653 KB, a third of it hot) is larger than the
G350's whole L2 (256 KB) and the H700's L1I many times over, so putting it together saves pages, not lines; the hot
and cold pieces add far branches. Hollow Knight's list gained on the H700 (route 2 in arm64-routes.md) with a frame
whose engine code is the larger share. Not shipped. (The RC's ua_host predates `UA_PIC`, so these runs carry no
picture check; the frame-rate loss decides it anyway.)

**The game's JIT code is spread thin** (UnityMain's samples in JIT methods, a 200 Hz time profile and the i-cache
stall profile above, the methods' sizes and addresses as the profiler names them): the 90 % hottest JIT code is
349 KB on 281 pages (time samples) or 615 KB on 458 pages (i-cache stall samples), packed it would fill 88 or 154;
all sampled JIT code lies across about 1 GB of address space (Mono's 64 KB code chunks wherever `mmap` puts them).
Open item: laying the hot methods out together. The learning run sees only the title, so a learnt order would miss
the fights; a static order made at setup (the per-frame callbacks and their IL call graph first) is the candidate.
Expected gain small (the TLB side: about 0.2 - 0.5 ms a frame on the G350), so not built.

**A dense instance-ID table (in place of `Object::IDToPointer`'s hash map) does not pay here; parked.** The only part
of the "instance-ID and wrapper lookups" that a side table can replace is `core::hash_map<int, Object*>::lookup`
itself: 0.8 % of UnityMain's time (about 0.27 ms of a 34 ms frame, the 200 Hz profile) and 1.3 % of its load-miss
stalls (muOS 1.1 %). The rest of that group (`GetCachedPtrFromScriptingWrapper`, `ScriptingWrapperFor`,
`Object.op_Equality`, `GameObject::IsActive`, `QueryComponentByType`) reads fields of the managed or native object
directly, and a side table would not remove those misses. Where the lookups come from (load-miss samples): the scripts'
`Renderer.sharedMaterial` (`PPtr<Material>`, about 45 %), `AddComponent`'s `MonoScriptManager::FindRuntimeScript`
(about 10 %), `DelayedCallManager::Update` (8 %), the forward loop's `PPtr<Texture2D>` (6 %). In 2017.4.27f1 one
lookup is a Jenkins hash and a probe into 24-byte nodes. A table indexed by ID would keep the hot materials and
shaders together and might save 0.1 - 0.2 ms a frame. That is below an A/A pair's spread in fps, so only `hwcount`
could show it. The cost is high:
- the table must follow every insert, erase, grow and clear of the map, found by pattern on every version; an
  erase inlined anywhere would leave it stale;
- IDs keep growing with each `Instantiate`, so the table must be paged and must free its pages.

Not built; to be looked at again only if a game shows the lookup above about 3 % of UnityMain.

**Drawing on another core (2017.4, measured, nothing built).** In the same profile, the script-driven
`Camera.Render` calls (Pixelator's `RenderGame_Combined`, two call sites in this mode: about 1.4 and 4.4 ms) cost
5.8 ms a frame:

| Part | ms a frame |
|---|---|
| `ForwardRenderLoopJob` | 2.5 |
| the rest of `DoRender` | 1.0 |
| `CustomCull` | 0.9 |
| render-node extraction (`EndRenderQueueExtraction`) | 0.6 |
| waiting for job groups | 0.8 |
| `SetupRender` | 0.3 |
| clean-up | 0.4 |

Every camera's `ForwardRenderLoopJob` together comes to 2.8 ms; `PlayerRender` in all is 9.8 ms.

Below the engine:
- In 2017.4's player only Vulkan records a job on another thread: `GfxDeviceVK::ExecuteAsync`.
- The base `GfxDevice::ExecuteAsync`, which the threaded GLES client uses, waits on the fence and runs the job inline
  on the calling thread with the main device.
- So moving the job needs a second command stream, spliced in order into the client's one. The engine has none for
  GLES, and building one means a copy of `GfxDeviceClient`, whose layout differs per version.
- The engine already copies material data on write (`Material::UnshareMaterialData` from 40 setters; render nodes
  acquire `SharedMaterialData`).
- Pixelator changes global shader properties right after a `Render` (the reflection flip), so global properties
  would need a snapshot too.

What the game reads back from rendering (`isVisible`, `OnBecameVisible`, `OnWillRenderObject`) is all set by culling
or before drawing, so none of it reads what was drawn; no `ReadPixels`.

**What the JIT code's load-miss stalls are (2017.4's Mono, measured, nothing built).** Method: the hot methods were
compiled again by the same runtime from the port's patched assemblies in the arm64 container
(`MONO_VERBOSE_METHOD=<m> mono --compile <m>`, the `.word` dump through `objdump -b binary -m aarch64`), and sizes
were checked against the profile's `jit` lines (35 of 37 equal). `PhysicsEngine.LateUpdate` differs by 412 bytes,
so only its parts whose sampled offsets line up at one shift were used. Each sampled pc was put against its own
instruction. That covers 4,043 of the 9,636 load-miss samples in JIT code (UnityMain's 21,095), and those 9,636
are about 5.2 ms a frame:
- 72 % stall on a heap load that the very next instruction uses, nearly always a `cbz`/`cbnz` on the loaded field.
- 96 % of those are DRAM misses: at the same pcs, the L2-refill samples give about 150 stall cycles a refill.
  Only about 3 % are L1/L2-hit interlocks.
- Spill reloads cause 2 %. `LateUpdate`'s 4.4 KB frame keeps every value on the stack, but those loads hit.
- Half are first touches of a list element's object inside a loop: `PhysicsEngine`'s rigidbody loops (`if (rb)`
  reads `m_CachedPtr` at +16 and then a flag at +305, about 2,000 misses a frame each), and `SortRigidbodies`.
- 5 % sit on a call right after Mono's explicit null check (`OP_CHECK_THIS` is `ldr x30, [reg]`, and the `bl`
  then writes x30).

Estimates for the G350's Bullet Hell:
- Scheduling inside basic blocks: 0.1 - 0.2 ms. It can only hide the hit interlocks, since the misses are
  consumed after a branch. `-O=sched` and LLVM's code did not move fps earlier.
- Prefetching the next elements' objects in index loops: 0.5 - 0.8 ms, almost all in `PhysicsEngine`.
- `ldr xzr` for the null check (the same fault, no x30 dependency): 0.1 - 0.2 ms.
- `List<T>.get_Item`, which is not inlined because of its `throw`: 2.2 % of UnityMain's time as a call,
  0.2 - 0.4 ms if inlined with the throw kept out of line.

**The null check and `List<T>`'s indexer, measured: no gain** (`UA_MONO_JIT=1`, both choices, runtime.md; the
patched runtime in all runs, the current ua_host, the bench APK in Bullet Hell's busiest room, A B A B in one hold
each). With the switch off, the code is the same as the RC runtime's: the RC's methods were compiled again offline and
compared instruction by instruction, with only the embedded addresses differing. With it on, all 37,784 of
Assembly-CSharp's methods and 20,251 of mscorlib's compile, with the same single failure as without it. The indexer is
inlined at 32 places in `PhysicsEngine.LateUpdate`, and Assembly-CSharp's code is 3 % larger (10.94 -> 11.27 MB).

| | fps | UnityMain instructions a frame | load-miss stalls a frame | pictures (frames 300, 600, 900) |
|---|---|---|---|---|
| G350, off | 31.6, 32.2 | 8.9, 9.0 M | 15.1, 14.9 M | the A runs differ in 53 - 68 % of the pixels (the bench under `UA_PIC` is not repeatable on the G350): no check |
| G350, on | 31.9, 32.7 | 8.6, 8.4 M | 14.3, 14.4 M | |
| muOS, off | 46.1, 48.2 | 8.0, 7.5 M | 19.1, 18.7 M | A1 and A2 the same but 7 pixels in frame 900 |
| muOS, on | 45.6, 46.8 | 8.0, 7.7 M | 20.0, 19.4 M | the same as A1 (B2) and as A2 (B1) |

On the G350 the instructions fall by about 5 % and the load stalls by 3 - 4 %. On muOS neither moves. The frame
rate stays inside the A runs' own spread: +0.4 fps on the G350, -1 fps on muOS. Not turned on.

**Grouping managed objects by type (lever 5), checked, nothing built.**
- Both handhelds randomize the address space (`randomize_va_space` 2: muOS 4.9.170, G350 4.4.189). So the
  collector's heap lies elsewhere in every run, and Mono's address-based identity hashes differ from run to run
  in the unchanged game.
- Two unchanged lockstep runs (`UA_LOCKSTEP=hash`, the bench route, muOS) part at frame 4 (`dfSpriteAnimation`).
  By frame 30, `Time.time` itself differs during the load (3.16 against 3.21 s), and every field that differs is a
  time-derived number (tk2d's `clipTime`, timers, PlayMaker's `StateTime`). The tutorial scene's load also
  finished at frame 267 in one run and 265 in the other. So the game's run-to-run differences come from load
  timing, and an A/A cannot show whether hash order adds any.
- `Dictionary` and `HashSet` iterate in insertion order, so an identity hash changes their buckets only.
  Assembly-CSharp's `Hashtable` uses are keyed by strings (iTween), whose hashes are content-based.
- Gain:
  - The objects of the hot loops are larger than a line: `SpeculativeRigidbody`'s two touched fields (+16, +305)
    lie on two lines wherever it is placed.
  - Grouping by type would help only through the hardware's stride prefetcher, on the same misses the loop
    prefetch targets (about 0.8 ms of stalls). At most about 0.4 ms, and about none once those loops prefetch.
- Memory:
  - Boehm already keeps one size per block. Types of their own need their own object kinds (a handful in
    bdwgc), so only hot types: about 1 - 3 MB for ten (a part-filled 4 KB block each, plus freed slots only that
    type reuses, about 0.8 MB for 2,000 rigidbodies).
  - Every type or call site: about 8 - 15 MB of fragmentation.

**The loop prefetch, built and measured (2026-12-01).** A Mono patch (`tools/mono64/patches/ua-prefetch-2017.4.patch`)
compiles a call to a game assembly's static `UaPrefetch.Line(object, int offset)` to `PRFM PLDL1KEEP` (an immediate
offset when the argument is a constant, else a register), and Enter the Gungeon's `physics-prefetch` (portmaster-gungeon
gungeonpatch) calls it in `PhysicsEngine.LateUpdate`'s four body walks for body i + 6: its +16 line and its
`uaActiveAndEnabled` and `HasTriggerCollisions` lines. The field offsets come at run time from one live body's
field addresses (`ldflda` ... `conv.u`, against `m_CachedPtr` at +16): +385 and +305 on muOS, so the `+305` above is
`HasTriggerCollisions`' backing field. Offline compile in the arm64 container: 12 `prfm` in `LateUpdate`, nothing else
changed. Exact by construction (hints, plus a read of the list's own array below its count). Bullet Hell's busiest
room, the bench APK, one hold each:

| | A (RC h) fps | B (+ prefetch) fps | p50 ms A / B |
|---|---|---|---|
| muOS, A B A B | 49.0, 46.9 | 50.5, 49.6 | 20.2, 21.0 / 19.6, 19.9 |
| G350, A B A B A B | 33.4, 33.8, 33.8 | 33.3, 35.7, 34.3 | 29.3, 29.0, 29.1 / 29.2, 27.5, 28.7 |

About +2 fps on muOS and +0.8 fps (-0.6 ms p50) on the G350, as estimated; shipped in the port. Two things to know
when writing such a patch: a `case` added to `mini-arm64.c`'s code emitter must not sit inside an existing group of
labels (the first build put it between `OP_NOT_NULL` and its no-op `break`: every null check emitted a `prfm`, and
the JIT's length check stopped the runtime on the first method), and the empty managed method keeps the patched
assembly working on any runtime without the patch (Mono inlines it away).

**Not exact or no gain here (2026-12-01).** `b2-stack` (b2DynamicTree's `Stack<int>` as an int array): exact (check
build: 6,000,000 pops, 0 differ) but no frame-rate change on muOS together with the sort key (48.3, 48.5 against
48.1, 48.2 fps). Not shipped.

**The loop prefetch in two more walks (2026-12-01, the RC with physics-prefetch).** A fresh census of UnityMain
(time 200 Hz and `raw:0xe7` load-miss samples, Bullet Hell's busiest room, the bench APK; traced runs, not compared
with clean ones) put the next list walks with first-touch misses at: `PhysicsEngine.SortRigidbodies`' sort-key walk
(it runs whenever a body registered since the last frame, nearly every frame in a bullet fight: 3.3 % of the G350's
time, 5.8 % of its load-miss samples; muOS 2.9 / 4.6 %) and `dfControl.UaRunUpdates`' walk over the active dfGUI
controls (the port's own df-update-late loop: 1.8 / 2.5 %; muOS 3.0 / 3.9 %). Enter the Gungeon's `sort-prefetch` and
`df-prefetch` give each walk the same `UaPrefetch.Line` hints for element i + 6 (the sort key's line; the control's
header, `uaActive`, `isControlInitialized` and `m_transform` lines), offsets from a live element at run time (muOS:
+257/+288, +647/+636/+448). Exact by construction (hints, plus a read of the walk's own array below its bound). One
hold each, A = the RC's bench, B = with the two:

| | A fps | B fps | p50 ms A / B |
|---|---|---|---|
| muOS, A B A B | 49.9, 49.7 | 50.1, 51.2 | 19.7, 20.0 / 19.6, 19.3 |
| G350, A B A B A B | 33.2, 33.6, 33.5 | 34.2, 32.2, 34.7 | 28.9, 29.1, 28.7 / 28.6, 30.0, 28.4 |

About +0.8 fps on muOS and +0.3 on the G350 (inside its spread; no loss), pictures normal: shipped in the port. What
is left above 0.5 ms a frame on the G350 is not a plain list walk: `PhysicsEngine.LateUpdate` itself (15.6 % of the
time, 22 % of the load-miss samples), Pixelator's cameras (20 %), `dfGUIManager.LateUpdate`'s other work (6.4 %),
tk2d's `UpdateZDepth` (4 %: `Transform.position` calls), PathologicalGames' spawn pool (4.3 %: `Despawn`'s
`BroadcastMessage("OnDespawned")` is 40 % of it, `PrefabPool.Contains`' linear search about 0.25 ms) and
`b2DynamicTree.Query` (2 %, its nodes are separate objects; a child prefetch would reach about 0.2 ms).

**Two memory-layout levers, not built.** Hot JIT code packed together: measured before at 0.2 - 0.5 ms a frame (the
TLB side, above) and the learning run sees only the title, so nothing new beats it. Hot fields moved into an object's
first line (Mono's automatic layout): the rigidbody's hot lines (+16, +305, +385) are the ones the loop prefetch now
asks for, so the gain left is DRAM traffic, not stalls; and any change of an instance's size moves Boehm's addresses,
which Mono's identity hashes follow (Dictionary / HashSet buckets), while a lockstep A/A already parts at frame 4 on
load timing (lever 5 above), so exactness could not be shown by a lockstep run. Dropped for the loop prefetch.

## Where the 64-bit RC's memory goes on the G350 (Enter the Gungeon, Bullet Hell, 2026-12-01)

The census (`UA_DUMP_MEMORY`, `UA_MEM_LEDGER=1`, `GC_PRINT_STATS`), the process's smaps and status, Mali's
`gpu_memory`, the bench in Bullet Hell's busiest room (G350; muOS alike):

| what | MB |
|---|---|
| VmRSS | 607 - 690 (smaps' own Rss 461 - 513: Mali's mappings are counted in VmRSS only) |
| glibc malloc (every library) | 224 in use + 64 in mmapped chunks; free in the arenas 0.1 (muOS 267 + 26, free 1.6) |
| of it Unity's malloc (muOS, `UA_MEM_LEDGER=2`) | 169: 230,000 blocks <= 256 bytes 27 MB, 96,000 <= 1 KB 35 MB (116,700 objects: 20,200 GameObjects, 9,400 MeshRenderers, 7,500 tk2dSprites, 4,750 TextAssets) |
| Boehm heap | 187, in use 131 (70 %), free 56 after a collection (play's allowance, divisor 3) |
| Mali (GPU pages) | 138 - 164: Texture2D 80, RenderTextures 12, the rest (buffers, programs) 46 - 72 |
| file pages (code, assemblies, banks) | 26 - 68: they are what the kernel drops when MemAvailable falls (libunity 18.5 -> 5.1 MB, Assembly-CSharp.dll 7.3 -> 0.5 MB in one run at 118 MB available) |

What the usual universal cuts would find here:
- readable textures' CPU copies: none (0 of 489); readable meshes: 1.6 MB (5,845 small meshes);
- decoded audio: no Unity AudioClips (Wwise; its banks are file maps);
- `malloc_trim` / `M_ARENA_MAX`: 0.1 - 1.6 MB free in the arenas;
- the assemblies: on the 64-bit route Mono opens them from the Managed folder as file maps already
  (`UA_MONO_IMAGE_MAP` engages only where Unity hands Mono a copy: 0 `[monoimage]` lines here, muOS A/B no change);
- Boehm's free space: it is play's allowance; a smaller one means more 400 - 500 ms collections.

None has room on this game; nothing built. The leads are Mali's 46 - 72 MB beyond textures and Unity's 169 MB of
small blocks (4,750 TextAssets kept loaded).

## The G350's heat limit and the other threads' CPU (Enter the Gungeon, Bullet Hell, 2026-12-01)

The question: how much does the thermal cap slow UnityMain, and would cutting the other threads' wasted CPU (spinning,
polling, yielding: not their work) let the clock stay higher? Worked out from the runs of the section above (five
plain holds with `hwcount`, SoC 74 - 80 C, 35 - 38 fps, and one `UA_PROF=200` profile of the port's settings: 20 s,
591 frames of 33.8 ms); nothing built, no device run.

**The clock.** The A35's cycle counter stops while a core sleeps, so a thread's cycles over its time on a CPU is the
cluster's clock while it ran: UnityMain 1.21 - 1.22 GHz in user cycles in all five holds, 1.25 GHz with its 2.6 %
kernel time added (the GL thread gives the same 1.25 once its 7 % kernel time is added): 83 % of the 1512 MHz top.
What that costs UnityMain: 65 % of its cycles are memory stalls (load misses 40 %, i-cache 25 %, nearly all DRAM
refills at ~145 cycles, about 118 ns), whose time does not shrink with the clock. At 1512 MHz the other 35 % would
take 0.83x: the frame about 6 % shorter (35 -> ~37 fps; 17 % is the bound if every cycle scaled). Heat is worth ~6 %
here, not the ~20 % of Hollow Knight's cold and warm runs (a different mix of threads and GPU work).

**The other threads, a frame** (the profile; CPU = the thread's user + kernel time over the 591 frames):

| thread | CPU a frame | of a core | spin, poll, yield | the rest |
|---|---|---|---|---|
| render thread (`UnityGfxDeviceW`) | 7.5 ms | 22 % | 1.0 ms: the user-space watch in bionic's `sem_wait` (`UA_FUTEX_SPIN=50`, hybris_compat.c); 0.5 ms in Unity's `ThreadedStreamBuffer::HandleOutOfBufferToReadFrom` | futex system calls 1.0 ms; GLES commands |
| job worker (one: `UA_JOB_WORKERS=1`; the other sleeps) | 9.7 ms | 29 % | 0.9 ms: the same watch | futex calls 1.6 ms; jobs 7.9 ms (particles: `VelocityModule` curves, `SimulateParticles`) |
| `ua_glthread` | 12.8 ms | 38 % | none: it sleeps in `pthread_cond_wait` (glrec.c), as does the present thread (glpresent.c) | Mali's driver 76 %, libc 14 % |
| UnityMain | 33.8 ms | 100 % | at most 0.5 ms (all of ua_host's share) | |
| sound output + the Wwise mixer | | ~6 % | none (paced by the output) | the mix: 5.5 % of a core in Bullet Hell (wwplay's count; the silent runs mix too) |

No thread calls `sched_yield`, and Unity 2017.4's render-thread job spin (#2 of the shared table) does not show with
one worker. All the spinning is about 2.4 ms a frame, 6 - 7 % of one core out of the 2.2 - 2.3 cores the game keeps
busy (the plain holds' `game 219 - 230 %`), and leaving the watch off (`UA_FUTEX_SPIN` unset) turns part of it back
into futex system calls. (The holds' logs say the watch times itself with the timer's counter, so on the G350 as
tested here user space can read it.)

**What a cut could buy.** The CPU's dynamic power goes with the busy cores at the cluster's clock. 7 % of a core is 3 %
of the busy time, so at the same temperature the clock could rise at most 3 % if power went with the clock alone,
about 1 % once the voltage rises with it; at UnityMain's 35 % clock share that is under 1 % fps (0.3 fps). Below the
bar (10 % of a core with an exact cut), so nothing was built. One clock step (4 - 8 %) needs about a third of a core of
real work gone at the same clock, and the frame's real lever stays UnityMain's clock-independent memory stalls
(above). A cheap check left: Gungeon with `UA_FUTEX_SPIN` unset on the G350 (a setting, no build; Blasphemous there:
58.64 -> 58.29 fps with 50).

### A test helper that never ran (2026-12-22)

An A/B of a read-ahead helper on the G350 showed no difference, twice, because its script was empty on the handheld:
`devlock.py <who> -- ssh ... "cat > f" < f` gives the input to the lock's own checks, and the copy gets none. Open the
input inside the held command (`-- bash -c '... "cat > f" < f'`), compare checksums after every copy, and make the
summary fail when the helper's own line is missing from the log. With the helper really running, the main thread's waits
for the card in five boss fights fell from 24 and 23 a run to 13 and 12.

### Hook the call the engine makes (UA_LAZY_AHEAD, 2026-12-23)

The helper above became ua_host's `UA_LAZY_AHEAD`, with a passing unit test, and did nothing in the first packaged build:
it waited for `lseek` to a scene file's first byte. Unity 2017.4 uses `lseek` only at the start, over every local header of
the APK; it reads the files through stdio, `fseek` and `fread`. A seek matched to the 8 KB block instead hit one of those
header walks, in the wrong scene. What settled it: a trace of the real calls on the device, and a run script that fails
when the feature's own log line is missing. The BattleXP G350, the same build, five boss fights a run, on / off / off / on:
8, 27, 24, 9 waits of the main thread for the card (the first run missed one of the fights), room entry and frame rate the same. Compare a new feature with itself
switched off in the same build before believing it.

Two more traps of the same day: a port's `port.env`, `setup.env` and `convert.json` are written from `port.toml` by `pmu port
new --force`; packaging does not do it, and a changed `port.toml` alone ships the old settings. And a scene's preload list can
name far more than the scene uses (`ahead_only`, docs/rust-setup.md).

**Read ahead is not kept.** With the list right and all 44 MB of a boss's sheets read when its room loaded, the main thread
still went to the card for 20 of the 43 sheets, up to a minute later. Pages read once are the first the kernel gives back. The
thread now touches them every 3 s until Unity has read each sheet (`UA_LAZY_KEEP`). G350, off / on in four pairs, hitches in
the Amanecida arena D22Z01S14 after its first 10 s: 18, 12, 20, 8 off, 6, 9, 1, 1 on; the average frame rate is the same.

**Keeping pages costs somebody else theirs.** The first version left the old room's 48 MB to the kernel when the next room
loaded. They had been touched all along, so the kernel gave up the game's code instead: 9 and 10 long frames of the next fight
waited for page faults (0 and 1 without). What is no longer kept is now given back at once (`MADV_DONTNEED`, then
`POSIX_FADV_DONTNEED`: the second does nothing while the pages are mapped).

### Blasphemous: thirteen small cuts, and what is left (2026-12-23)

BattleXP G350, launched from EmulationStation, `UA_PROF`, the same package with and without the patches of
tools/asmpatch (`blasphemous-frame-pace` to `scrollrect-hidden` in its README), two runs each in the order A B C C B A:

| Place | without | ten patches | all thirteen |
|---|---|---|---|
| D20Z02S08 (Sierpes' arena) | 41.4 / 41.1 fps | 49.3 / 49.9 | 50.0 / 49.7 |
| D04Z02S11 | 42.1 / 40.5 | 44.0 / 44.4 | 45.3 / 45.3 |
| D22Z01S14 (Amanecida) | 51.6 / 51.9 | 54.5 / 54.7 | 54.5 / 54.3 |
| D22Z01S12 | 53.0 / 51.0 | 54.5 / 53.2 | 51.6 / 54.3 |
| D22Z01S13 | 53.6 / 51.8 | 55.6 / 52.5 | 53.3 / 55.7 |

None is at 60. Most of the arena's gain is Animators: 172 always animated, 48 in view. What is left is flat. In the arena
about 1 ms a frame is Sierpes herself: 23 polygon colliders without a Rigidbody2D, which Unity makes again, new outline
and all, each time the animation has moved them, twice a frame because one script asks the physics before and one after
that move. `UA_POLYS` does not help: the outlines really are new. In D04Z02S11 the collision rays of the characters are
4 of 22 ms.

**Keeping the sheets lost in the end (`UA_LAZY_KEEP=0` in Blasphemous, 2026-12-24).** The pairs above are one arena, early in a
run. In the last fight of the boss rush's course B1 (D22Z01S16, Laudes; the game at its largest) the 31 MB kept for the
fight were taken from the rest of the game, which then came back from the card page by page. BattleXP G350, two runs each:

| D22Z01S16 | fps | frames over 100 ms | the run's lowest MemAvailable |
|---|---|---|---|
| kept, the assemblies without the thirteen patches | 45.9 / 46.7 | 60 / 68 | 80 / 82 MB |
| kept | 46.6 / 51.9 | 45 / 36 | 98 / 101 MB |
| `UA_LAZY_KEEP=0` | 54.8 / 54.0 | 2 / 19 | 105 / 87 MB |

The course's four other fights ran the same with and without. Test a feature that holds memory in the fight where the
game is largest, not where it was written.
