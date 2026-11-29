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
   Output: one summary table.
5. **Short output by default.** `--brief` on every pmu command (at most ~20 lines: verdict, numbers,
   the next command); full logs stay in files and are named, not printed.
6. **A generic picture check in the runtime.** Fixed time step and fixed-frame shots for any Unity game
   from `ua_host` (no game code), plus a pixel compare with masks for known animated spots and the
   game's own outcomes; `pmu test` uses it on every run.
7. **Measure it.** A fresh agent ports an untested game from the free-game corpus with only
   `llm-port.md`; record wall clock, tokens and every stop. Each stop becomes a `symptoms.toml` row or
   a pmu fix, and the run is repeated on the next game. Target: 5 hours to a perfect port (60 fps, no stutters on the G350).

Order: 1 and 2 first (cheap, they pay on every port at once), then 4 (most device time), then 3, 5,
6, then 7 on a new game after each step.
