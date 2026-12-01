# Fast porting: a finished port in about 5 hours

Goal (2026-11-29): an LLM agent takes a new Unity game to a finished port — every rule in
[porting.md](porting.md#rules-for-every-port) met, tested on the handhelds — in about 5 hours of
wall clock and a small token budget, not weeks.

**Done means a perfect port:** 60 fps with no stutters on a 1 GB R36S-class handheld (the BattleXP
G350, RK3326, dArkOS: the minimum target), plus every rule above. A port that runs but misses 60 or
stutters there is not done. Stutters are measured, not judged by eye: frames over 50 ms and
p90 frame time in every timed run (`UA_FPS`), across the game's heaviest scenes and a long session.

## Where the time goes today

Cuphead, Hollow Knight, Enter the Gungeon, Blasphemous and Terraria each took weeks of agent time.
Most of it was not new work:

| cost | why | fix below |
|---|---|---|
| reading | the docs are 1.9 MB (about 500k tokens); an agent reads large parts to find the one rule or fix it needs | 1, 3 |
| rediscovering fixes | the same failures came back port after port (bundles built for another platform, `._` files in tar archives, a game waiting on Steam, magenta shaders, a stuck device poll) and each was found again from logs | 2 |
| writing device scripts | every port and helper wrote its own run, copy, poll and summary scripts (gurun.sh, run-g.sh, kn-hkrun.sh, ...) and repeated their bugs (no timeouts, wrong ssh key, no picture check) | 4 |
| long outputs | full logs, profiles and reports pasted into the conversation | 5 |
| picture proof | each port built its own deterministic replay (Cuphead's TestHooks) or had none | 6 |
| waiting | serial device holds, one variant per hold | 4 (one hold runs every variant) |

## The plan

1. **One page to start from: `docs/llm-port.md`** (under 300 lines). The fixed sequence of steps with
   the exact command for each, what "done" means at each step (an exit status or a line in a log),
   and a "read this only if you see that" index into the long docs by anchor. An agent reads this
   page and nothing else unless a step fails.
2. **`pmu diagnose <log|port dir>`: known failures as data.** A table of signatures (log lines,
   exit codes, file states) → cause → the fix or the switch that fixes it → doc anchor, kept in
   the repo (`docs/compat/symptoms.toml`). Every port's lessons go in as rows (one row per fix,
   added in the same push as the fix). `diagnose` prints the matching rows, 1-3 lines each.
3. **`pmu port auto <game> [--device ...]`: the whole pipeline, resumable.** check → new → donors →
   package → rehearsal (container/emulated rig) → device smoke test, with every step cached by its
   inputs. It stops at the first failure with one verdict line, the `diagnose` rows that match and
   the step's own short log. It runs again from the step that failed.
4. **`pmu test <port> --device g350|muos|knulli`: one device harness for every port.** devlock
   (others first when they have priority), copies at a modest rate into the device's own test folder,
   launches through the firmware's own menu path, a timeout on every wait, records everything at
   once (picture, fps with p50/p90, frames over 50 ms, per-thread CPU, memory, temperatures, log
   scan), runs every queued variant in one hold (A B B A), puts the device back, deletes its copy.
   No address, key or lock path is built in: PMU_DEVLOCK names the lock script, PMU_TEST_G350 /
   PMU_TEST_MUOS (user@host[:port]; unset: ssh config's `g350` / `muos` host) and PMU_TEST_KEY the
   handhelds (pmu.sh passes them on).
   Output: one summary table.
5. **Short output by default.** `--brief` on every pmu command (at most ~20 lines: verdict, numbers,
   the next command); full logs stay in files and are named, not printed.
6. **A generic picture check in the runtime.** Fixed time step and fixed-frame shots for any Unity game
   from `ua_host` (no game code), plus a pixel compare with masks for known animated spots and the
   game's own outcomes; `pmu test` uses it on every run.
7. **Measure it.** A fresh agent ports an untested game from the free-game corpus with only
   `llm-port.md`; record wall clock, tokens and every stop. Each stop becomes a `symptoms.toml` row or
   a pmu fix, and the run is repeated on the next game. Target: 5 hours to a perfect port (60 fps, no stutters on the G350).

8. **Fixes flow back by default.** Anyone porting with these tools sends what their agent finds
   upstream: `pmu contribute` turns a fix or a new failure (a `symptoms.toml` row, a pmu change, a
   doc line) that portmaster-unity does not have yet into a pull request on its repository (a fork
   and branch through `gh`, the repo's PR template, tests run first). `llm-port.md` tells agents to do
   this for every new fix as part of the port, not afterwards. Before anything is posted the agent
   shows its user the PR and asks once, since it goes out under their GitHub account. A PR carries
   no game or Unity files, no personal data, no logs with paths or names; `contribute` strips them
   and refuses a diff that has them. `diagnose` first: a fix already in the table is not sent again.

   Design of `pmu contribute [--repo <portmaster-unity checkout>] [--title T] [--yes-from-user]`
   (Rust, setup-rs/pmu/src/cmd/contribute.rs; built 2026-11-29):
   - **Collect**: the working tree's changes against `origin/main` (`git diff` and the untracked
     files that `git status` lists, in the checkout only); it never stages files outside the repo.
   - **Known already**: each new `symptoms.toml` row's examples run through `diagnose`'s Matcher
     against main's table; a row whose examples main already matches stops it, naming the row
     that has it (remove the copy).
   - **Refuse** (exit 1, naming each file and line; nothing is written): Unity or game files by type
     and by header (`.assets`, `.resS`, `.resource`, `.bundle`, `.unity3d`, `.apk`, `.obb`, `.dll`,
     `.so`, `.pck`, `.bank`, `.wem`, any file with a UnityFS / serialized-file / ELF / PE / zip
     header, any file over 1 MB); personal data in added lines: `/Users/<name>`, `/home/<name>`,
     `C:\Users\`, the computer's own user and host names, e-mail addresses other than
     `users.noreply.github.com`, IP addresses and serial numbers, `ssh`/`adb` targets; log excerpts
     outside `symptoms.toml`'s `example` lines.
   - **Check**: the row tests (`cargo test -p pmu --bin pmu diagnose`) and the tests of the crates
     the diff touches, through `setup-rs/tools/rs.sh`; a failure stops it.
   - **Prepare**: a branch `contrib/<first row id>` with one commit (the user's git identity, no
     tool lines), and the PR text from the repository's template: the rows (id, cause, fix), the
     files, the test results. It prints the title, the body and the file list, and stops there
     (exit 0, "not posted: show this to the user").
   - **Post**: only when run again with `--yes-from-user` (which the agent passes only after its
     user said yes in the chat): `gh repo fork --remote`, `git push` of the branch to the fork,
     `gh pr create --base main --title ... --body-file ...`; it prints the PR's URL. Never a force
     push, never to `main`.

Order: 1 and 2 first (cheap, they pay on every port at once), then 4 (most device time), then 3, 5,
6, then 7 on a new game after each step.

Status (2026-11-29): 1, 2 and 4 (`pmu test`) done, and 8's `pmu contribute`: [llm-port.md](llm-port.md) and `pmu diagnose` with
[compat/symptoms.toml](compat/symptoms.toml) (54 rows, each with a sample line its tests match).
`pmu test`'s first G350 hold (2026-11-29, the 2017.4.40f1 donor's pong through `pmu apk`, 45 s runs
launched by EmulationStation): A1 59.6 fps (p90 16.8 ms), B1 60.2, the 30 s screenshots of A1 and B1
pixel-identical; the handheld restarted during B2, which lost B1's unsynced log tail, so run.sh now
syncs before its end marker, es.sh syncs its state, and `pmu test` stops a hold whose handheld's
uptime went back (and undoes its ES settings from its own record).
The second hold (pong again, screenshots only in the warm-up): A1 and B1 60.3 fps, p90 16.8 ms, no
frame over 50 ms, pictures the same as A1's; the G350 restarted during B2 again (as in the first
hold), so on the G350 the third EmulationStation launch of a hold has now restarted the handheld
twice. Both hangs came 4 s after the second run's game ended, when the third run restarted ES
(gap64hunt's synced logger; nothing in the kernel log, no persistent journal or pstore). With gap64's
pattern (ES started once a hold, one A a run, perfnorm plus 20 s between runs) the third hold ran
A1 B1 B2 A2 whole: 60.2 - 60.3 fps, p90 16.8 ms, 0 frames over 50 ms, every picture the same as A1's,
the copy deleted and ES put back.
Two rules of that pattern matter to any G350 script, not only pmu test's: an A pressed within seconds of the
previous run's game ending started nothing (`LAUNCH-NONE`, the third launch of a hold whose script went on as soon
as ES was idle, 2026-11-30), and an A on ES's screensaver (about 5 idle minutes) launches the game the screensaver
shows; so wait for perfnorm plus 20 s, and never let ES sit idle past ~4.5 minutes before a run.
(A correction, 2026-11-30: that "pong" was the plain 2017.4.40f1 donor, donor/out, whose scene is Unity's default
skybox with no Pong script; the pong build is donor/out-pong. Its identical pictures were of a still scene.)
muOS and Knulli (the same pong, A B B A, 45 s runs, both on the first try, no change needed): muOS
(RG34XX-SP, ssh -p 2222, its game mode) 106.4 - 106.5 fps, p90 10.7 ms; Knulli (adb, EmulationStation
stopped for each run and started again) 59.6 fps, p50 16.8 ms, p90 17.8 - 18.1 ms (its panel's own
59.5 Hz); 0 frames over 50 ms and every picture the same as A1's on both; copies deleted, the frontends
back.

### `pmu port auto` end to end (item 3, 2026-11-29/30)

A free corpus game, Unsung Warriors (Linux, Unity 2017.4.40f1, Mono, Rewired, an intro video; 269 MB),
with the 2017.4.40f1 donors (mono-arm64 route), `pmu port auto <game> --donors <dir> --device <d>`:

| step | first run (nothing built) | second run (`--from check`) | after a stop (cached) |
|---|---|---|---|
| pmu's own build (pmu.sh) | 1.7 min | 81 s | 8.3 min (the disk shared by three builds) |
| check | 16 s | 4 s | skipped |
| new | 2 s | 2 s | skipped |
| donors | 0 s | 0 s | skipped |
| package | 2 min 5 s (the 64-bit Mono built) | 32 s | skipped |
| rehearsal (setup + 300 s in the arm64 rig: the title menu) | 8 min | 11 min | skipped |
| the five cached steps together | | | 41 - 49 s |
| device smoke test (muOS: copy 204 MB, two 60 s runs) | | | 3 min 40 s |

Every stop it hit, none of them the port's: (1) the G350 held by Terraria's agent for over 20 min and
the session's login ending; (2) muOS, Knulli and the G350 all off the Mac's link (pmu test now says
"the handheld does not answer" before queueing for a lock); (3) Docker Desktop failing mid-rehearsal (a
bus error in its own database; restarted by hand); (4) Docker's disk image on a spinning USB drive at
its seek limit with three containers (a 16-minute link of pmu's tests); (5) the G350 held by Terraria
again for 43 min, so the smoke test went to muOS. Each run went on from where it stopped. The muOS
smoke test: 59.9 fps (the game paces itself at 60), 5 frames over 50 ms in the first seconds after the
warm-up, and the log scan matched `stack-trace-every-log` (the game logs with script stack traces: the
settings step's `stack_trace_types`), the kind of finding the smoke test is for. The G350 smoke test (2026-11-30, in a 25-minute gap Terraria's agent left; the cache skipped every
step but the device's): 57.4 fps (57.3 / 57.6), p50 16.6 ms, p90 17.0-17.1 ms, but 6 frames over 50 ms in
two 60 s runs (worst 5 s window p90 42.4 ms), so **below the bar: not a perfect port yet**. The CPU is
not what holds it (UnityMain 33-34 %, the render thread 28-32 % of a core): the frame time is steady
between hitches. The log scan matched `stack-trace-every-log` again. Next: the fixes `diagnose` names
applied by `port auto` (here `stack_trace_types`), then the same run; and a picture check for any game
(item 6): this run had none to compare (no deterministic replay or fixed-frame shots for this game).

### Known fixes made by `port auto` itself (2026-11-30)

`port auto` scans the rehearsal's and the device's logs with `diagnose`'s table after each passes; a row marked
`auto = true` (with `apply = "toml:<table>.<key> = <value>"`) is made in `port.toml` (a comment above the key names the
row and its doc), recorded in `.auto/applied.log`, and the steps that key reaches run again: `new` and `package`, the
rehearsal (or, when only `[runtime]`/`[runtime_low]`/`[runtime_lowmem]` changed, port.env copied into the rehearsal's
install), then the device. Marked so far: `stack-trace-every-log` (`[convert.settings] stack_trace_types`, only the
log's text changes) and `streaming-assets-system-io` (`android_data.streaming_assets = "both"`, the game's own files
where it reads them). Not marked: `mouse-current-null` (`UA_POINTER=1` draws a cursor: a picture change the porter
decides). A fix is made once; a key `port.toml` sets inline or by dotted keys is refused (set it by hand); at most
three rounds a run.

### Stutters with their causes (item 2, 2026-11-30)

Every frame over 50 ms now gets a `[hitch]` line from ua_host (frames.c; `UA_HITCH_CAUSES=0` turns it off) with what
changed over that frame's last two swaps, from counters it keeps every frame (a `getrusage`, two per-thread CPU clocks,
a few atomics): UnityMain's and the render thread's CPU time, Mono's collections (IL2CPP: a heap that shrank), the
game's log messages, shader compiles / program links / binary loads with their milliseconds (counted at the bottom of
the GL layers, glhooks.c), the last `SceneManager.LoadScene(Async)` (its internal call counted, lockstep.c), blocks
read from storage, page faults and preemptions. `pmu test` reads them back for the measured window, names each one's
cause (the first that holds: shader compile, GC, scene load, file I/O, log writes, main thread work, render thread
work, CPU taken by others, a wait; the game's own log lines before it, Unity's unload after a scene load or stack
traces, count too), and prints per variant `stutters: <n> frames over 50 ms: <cause> <n> (worst <ms>), ...; next:
<what to try first>`; `--full` lists each one. Nothing is game-specific: the counters come from the loader's GL and
log shims, the kernel and Unity's own internal calls.

### A picture check for any Unity game (item 6, 2026-11-30)

`UA_PIC=<frames>` (lockstep.c, frames.c) fixes the game's clock the way the lockstep checker does, but through Unity's
own internal calls, so Mono and IL2CPP players alike, no game code: `Time.captureDeltaTime` 1/60 (`captureFramerate`
before 2019.2; set again whenever a frame finds it changed), `Random.InitState(1)` at the first draw (every `Random`
internal call that draws is wrapped: the donor's pong serves in its first `Start`, before any frame hook), Unity's own
clock on UnityMain, `realtimeSinceStartup` and the unscaled getters (and Mono's clocks) from the frame count, scene
loads held to the frame, the loading threads settled, the silent sound paced, and UnityMain waiting after each frame
until the render thread has shown it. The game's frames `<frames>` (Unity's own `Time.frameCount`, not the frames
presented: while the player starts and loads its first scene the count stays 0, and that took 63 frames in one run and
65 in the next) are saved as `pic-<frame>.ppm`, each the swap after the frame before it was shown; 30 frames after the
last one the clock is let go: the capture step back to 0, no more waits, every
clock going on from the virtual time at the real rate (no jump), and `UA_PIC_DONE` written. `pmu test` sets it on every
run of a game without pictures of its own (`--pic 300,600,900` by default), starts the measured part only after the
let-go (run.sh waits for it; the [fps] window it falls in is left out; a run that never let go is dropped), and
compares the shots with the first A run's outside the spots where the A runs themselves differ (dilated by 2 pixels:
a video or particles the fixed clock does not reach); a shot the A runs differ in by more than a quarter is
"unstable" and not compared. `UA_PIC_TEST_PIXEL=<x>x<y>` draws one magenta pixel into every frame (the check must catch
it); `UA_LOCKSTEP_CLOCK=0 UA_LOCKSTEP_UNITY_CLOCK=0` takes the same shots on the real clock (a control).

Proof on Knulli (2026-11-30): the donors' pong (tools/donor's Pong.cs: `Time.deltaTime` moves the ball, `Random.Range`
serves it) of three Unity lines, IL2CPP arm64 through `pmu apk`, `pmu test --variant T:UA_PIC_TEST_PIXEL=320x240
--variant R:UA_LOCKSTEP_CLOCK=0,UA_LOCKSTEP_UNITY_CLOCK=0`, 50 s runs, A1 T1 R1 R2 T2 A2 in one hold each:

| Unity | A1 vs A2 (frames 300, 600, 900) | T (one magenta pixel) | R (the real clock) | timed after the let-go |
|---|---|---|---|---|
| 2017.4.40f1 | the same, all 3 | caught in all 3 shots of both runs: 1 pixel, box (320,240) | 50 - 643 pixels differ | 59.6 fps on its 59.6 Hz panel, p90 17.7 ms, 0 frames over 50 ms |
| 2021.3.20f1 | the same, all 3 | the same: 1 pixel each | 1362 - 2689 pixels | 30.0 fps (the APK's own Android pacing) |
| 6000.0.61f1 | the same, all 3 | the same: 1 pixel each | 993 - 2698 pixels | 30.0 fps (the same) |

Three things had to be found on the way, each a cause of A runs 1-2 frames apart (0.2 % of the pixels): the game's
first `Random` draw comes in its first scene's `Start`, before any after-frame hook (seeded at the first draw now);
the frames presented before Unity's `Time.frameCount` starts differ between runs (63, 65; 120 on 2017.4: shots by
`frameCount` now); and the render thread runs 1-3 frames behind UnityMain by a count that also differs (UnityMain waits
before each shot until every frame given is shown). The baseline masks stay for what the clock cannot reach (a video,
particles); on these three nothing needed one.

`UA_PIC` (like `UA_LOCKSTEP*`, `UA_FRAME_HASH*` and `UA_INPUT_MONKEY*`) fixes the game's clock and seeds its `Random`
(or presses the pad), so it never reaches a player: only `pmu test`'s run.sh sets it, for one run; `port new` refuses it in `[runtime*]` and in a question's `env`,
`port package` refuses a port folder whose port.env, answers.env or launcher sets one, every launcher template unsets
them after sourcing port.env and answers.env, and `port auto`'s `apply` refuses one (crates/port config.rs
`TEST_ONLY_ENV`; tests: port's `check_switches_never_in_a_port`, pmu's `auto_rows_apply_parse`).

### Unsung Warriors again, with all three (2026-11-30)

`pmu port auto <game> --device muos --secs 150 --pic 600,1500,2100` (the game's frames 600, 1500 and 2100: the intro
video, then the title twice). The rehearsal's run.log matched `stack-trace-every-log` (the intro video's warnings with
script stack traces); port auto set `[convert.settings] stack_trace_types` in port.toml itself, ran new, package and
the rehearsal again (16 min in all), and the next log had no script stack frame (6 before, 0 after). The row's
signature first matched the `(Filename: ... Line: n)` line every native warning prints with or without a trace, so
port auto reported it "still in the log" after its fix: it now matches the script frames themselves.

muOS (RG34XX-SP), two 150 s runs: the fixed clock let go at the game's frame 2130 (48 s after the start: about 15 s of
start-up and load, the intro video, the title), then **60.0 fps, 0 frames over 50 ms** at the title in both runs;
p50 18.5, p90 20.1 ms: ua_host paces the flips at 60 on that panel, so a frame shows for one or two panel periods, and the
verdict now allows one panel period of jitter for paced flips (it said "below" before). Which panel rate: muOS drives
the RG34XX-SP's panel at 107.5 Hz (sunxi's `/sys/class/disp/disp/attr/sys` says `fps:107.5`; its mode's timings say
59.968; Knulli runs the same panel at 59.8: the firmware's display setting, not the handheld). The paced line's
`refresh 69.8 Hz` was ua_host's running mean of the flips, still on its way down from the mode's 60 when pacing began;
it now logs the 10th percentile of the last 64 back-to-back flips (a flip is never sooner than one refresh). pmu test
reads the rate from each run's own log: the paced line's rate for the frame rate and its `refresh` for the jitter,
else `refresh <Hz> measured from the flips`, else the mode's. The stutters before the let-go, as `[hitch]` names them: the first scene's load 5.0 s (main
3.8 s on a CPU, a collection, 15 programs linked in 418 ms, 5.9 MB read), the video's start 92-129 ms (shaders 51-56 ms,
render thread), 118 ms in the video (main 29, render 41 ms: waiting, 91 preemptions: the decoder's threads), 82 ms at
the title's start (main thread work 86 ms), and the picture check's own shots (120-131 ms each, in the warm-up).
Picture: frame 600 (the intro video) differs between the A runs in 2.2 %, frames 1500 and 2100 (the title) in 18 %:
the snowflakes and the swaying trees at its edges (particle systems' own random seeds, or an animation on unscaled
time: what the fixed clock does not reach), masked; the logo, mountains, buttons and text are compared strictly.
Found since in the emulated rig (two runs of the same install, shots at the game's frames 9000 and 10000, the title):
libunity draws the C library's `rand()` (76 - 83 times by the title, `srand` 3 times), whose state the GL driver and
SDL share: under `UA_PIC` the players' libraries now get a `rand`/`srand` of their own, seeded from `UA_LOCKSTEP_SEED`.
That was not what moved the title: still 13 % differs, the snowflakes and the trees' sway, because the intro video
plays on the real clock (the decoders' threads and the video's own timing), so the title scene starts at another of the
game's frames each run and everything on it is that many frames on. But it is not a frame offset either: with
one run's shot at the game's frame 9000 against another run's shots at 8990 - 9010, the closest is the same frame 9000
(9.8 % apart; 12 - 16 % for the others), so the trees' sway and the snow are timed by something the fixed clock does not
reach, on the same frame. Tried, no change: waiting after each frame for the media core's decoders (`um-video`,
`um-audio`) as for the loading threads (13-14 %, 7 s more of waits); 100,000 free clock reads a frame instead of 2,000
before the virtual clock moves on (13.8 - 14.8 %). Unsung's title is no scene load of its own (no `LoadScene` is asked for
after the start). Open: what times that title's trees and snow (a clock read off UnityMain, a particle system's own
seed); until it is found, those shots stay masked where the A runs differ, reported per shot.

What still stands between it and the perfect bar: the G350 (its smoke test before: 57.4 fps, the hitches in the intro
video, which VP8-decodes 1920x1080 slower than real time there: `this decoder cannot go faster`), and play itself: the
smoke test sits at the title (no input script yet reaches a level), so the heaviest scenes and a 30-minute session are
not measured.

Into play with the seeded monkey (muOS, 2026-11-30): `pmu test <install> --device muos --monkey 1 --record --secs 420
--pic 600,1500,2100` (ua_host of 76b3b25 through `--ua-host`), A1 and A2 in one hold. The monkey pressed from the let-go
on (about 200 presses each run, the same ones: both runs' main-thread spike came at the game's frame 4364 / 4365), and
after 165 - 168 s the game quit itself (`nativeRender returned false`: its menu's Quit, reached by the d-pad and A), so
no level was reached: Unsung's way in goes through a profile with a name (the on-screen keyboard), which random presses
do not make. What the menus cost: 59.6 fps (59.2, 60.0), p90 19.6 ms, 5 frames over 50 ms in play: a 1.57 s stall and
two of 55 - 60 ms with 300 - 1700 preemptions (another process had the CPU; a frontend or a sync during the run), two of
70 - 78 ms of main-thread work at the same menu step in both runs; 0 load stalls (no scene load was asked for). Each
run's input record (`A1-input.rec`, 409 lines) replays its presses at the same game frames (`--replay`). For a game
like this the way in is a person's: `pmu test --record` while they play to the first level once, then `--replay` on
every run; the monkey alone suits games whose menus lead into play without typing (and it can quit a game whose menu
offers it).

The same soak on the G350 (2026-11-30, when Terraria left it free; ES started once, A1 and A2 in one hold): the same
presses, the game quit itself from its menu after 182 - 185 s again. In the menus: **54.7 fps (54.8, 54.6), p90 18.8 ms,
worst window 24.0 ms, 7 frames over 50 ms in play**: five of 52 - 54 ms with 29 - 126 preemptions (another process had
the CPU), two of 77 - 85 ms of main-thread work at the same menu step as on muOS (the game's frames 4360 - 4362 in both
runs), 0 load stalls; so below the bar, in the menus already. Picture: the intro video's shot (frame 600) unstable, 72 %
apart between the runs; the title's 15 % masked.

### Device contact during a run (2026-11-30)

`pmu test` looked for a run's end marker with an ssh command every 5 s while the run was timed, and on dArkOS every ssh
login starts systemd --user, a session D-Bus and mpris-proxy. Measured on the G350 (/proc/stat every 0.5 s on the
handheld, each contact marked with its uptime; ES idle):

| 7 s window | busy jiffies (4 cores) | share of 4 cores |
|---|---|---|
| quiet | 83 | 2.9 % |
| 3 fresh logins | 254 | 9.4 % (about 57 jiffies, 0.57 CPU-seconds, a login) |
| quiet, one master connection open | 79 | 2.7 % |
| 7 commands over that connection (ControlMaster) | 101 | 3.7 % (about 3.6 jiffies a command) |

A command over an open master is no new login (no new systemd --user, D-Bus or mpris-proxy; their counts stayed 1).
So `pmu test` now makes no contact while a run is timed (it leaves a started run alone for its length and its stop,
then looks for the marker), and keeps one ssh connection for the hold (`ControlMaster`, a socket of its own,
`PMU_TEST_MUX=0` for none, closed at the hold's end). ES's launch, the shots and the samplers were already on the
handheld (run.sh, es.sh) with no login. Every G350 number `pmu test` measured before this commit had about 12 logins a
minute in its window: the pong holds of 2026-11-29 (still 60 fps, p90 16.8 ms: a light game rode it out), Unsung
Warriors' smoke test (57.4 fps, 6 frames over 50 ms) and its monkey soak (54.7 fps, 7 frames over 50 ms, five of them
"CPU taken by other threads or processes"); the soak was run again with the fix, the same ua_host and presses:

| Unsung Warriors' menus, G350, 2 x 420 s | polled every 5 s | no contact, one connection |
|---|---|---|
| fps | 54.7 (54.8, 54.6) | 55.7 (55.9, 55.6) |
| p90 / worst window | 18.8 / 24.0 ms | 18.4 / 18.7 ms |
| frames over 50 ms in play | 7: five "CPU taken" (52 - 54 ms, 29 - 126 preemptions), two main-thread | 2: the main-thread step at the game's frame 4359 / 4363 (81 ms each) |

The five went with the logins. A run is now left alone for its whole length even when the game quits early (179 s here):
a hold takes that much longer. muOS's and Knulli's numbers
had the same polling, over muOS's ssh (no systemd --user there) and Knulli's adb, not measured.

### Unsung Warriors: open items (2026-11-30)

- The 81 ms main-thread spike at one menu step (the game's frames 4359 - 4363 in every run, muOS and G350): not yet
  traced (`UA_HITCH_TRACE=50` + `pmu-dev hitchsum`, `UA_JIT_WARM=1` for a first-time compile).
- The G350's menu frames take about 18 ms (p50 17.9, 55.7 fps): the menu screen itself is over the 60 fps budget there;
  not yet split into CPU and GPU (profiling.md, "the device bench").
- Gameplay needs a recorded way in: the monkey cannot type the profile name and quits through the menu's Quit; a person
  plays to the first level once with `pmu test --record`, then `--replay` on every run, for the heaviest scenes and a
  30-minute session.
- The 1080p VP8 intro video decodes slower than real time on the G350 (`this decoder cannot go faster`, p90 42 ms
  during it): a stutter in the intro, and the fixed-frame shot taken during it unstable.
- The title's trees and snow are timed by something the fixed clock does not reach (15 - 18 % of the title masked).

