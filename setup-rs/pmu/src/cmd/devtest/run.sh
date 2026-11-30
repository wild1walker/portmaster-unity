#!/bin/bash
# pmu test's device side (setup-rs/pmu/src/cmd/test/run.sh, sent with every hold):
#   run.sh <test root> <run name> <seconds> <window start s>
# Runs <root>/game/ua_host on <root>/game for <seconds>, silent, with the variables in
# <root>/env/<run name>.env, and writes into <root>/out/:
#   <name>.log   the runtime's and Unity's log ([fps] lines every 5 s), then how the run ended
#   <name>.samp  every second: t cpu_khz temp0 temp1 mem_available_mb rss_mb gpu_load
#   <name>.thr   each thread's CPU ticks at the window's start (A) and at the end (B): "A|B uptime tid ticks name"
#   <name>-shot-<n>.ppm / <name>-<shots>  the run's pictures (shot.req, UA_FRAME_HASH_SHOTS, the game's own)
#   <name>.end   written last, whatever happened (pmu test waits for it)
# A memory watchdog stops the game (its own PID only) under 45 MB available. Nothing else is touched.
R=$1; N=$2; SECS=${3:-60}; WIN=${4:-10}
G=$R/game; O=$R/out; mkdir -p "$O"; rm -f "$O/$N".*
# (synced before the end marker: a handheld that hangs or restarts later keeps this run's files whole)
trap 'echo "[pmutest] $N end" >> "$O/$N.log"; sync; : > "$O/$N.end"; sync' EXIT
cd "$G" || exit 1
rm -f shot-*.ppm wshot-*.ppm shot.req input.req frames.txt
unset UA_AUDIO AUDIODEV ANDROID_SLES_PIPE_CMD
export SDL_AUDIODRIVER=dummy ANDROID_SLES_OUTPUT=none UA_FPS=5
# (the port's own settings first, as its launcher reads them; then the run's variant)
set -a; [ -f "$G/port.env" ] && . "$G/port.env"; [ -f "$G/answers.env" ] && . "$G/answers.env"; set +a
[ -f "$R/env/$N.env" ] && while IFS= read -r kv; do [ -n "$kv" ] && export "$kv"; done < "$R/env/$N.env"
export UA_FPS=5 SDL_AUDIODRIVER=dummy ANDROID_SLES_OUTPUT=none   # (silent whatever the variant says)
{ echo "[pmutest] $N start $(date +%T) secs $SECS window $WIN"; env | grep -E '^(UA_|SDL_|GC_|MONO_|ANDROID_)' | sort; } > "$O/$N.log"
GL=$(ls /sys/class/devfreq/*/load 2>/dev/null | grep -iE 'gpu|mali|ff400000' | head -1)
mem() { awk -v k="$1:" '$1 == k {print int($2 / 1024)}' "${2:-/proc/meminfo}"; }
temp() { cat /sys/class/thermal/thermal_zone$1/temp 2>/dev/null || echo 0; }
snap() { local u; u=$(awk '{print $1}' /proc/uptime)
  for s in /proc/$pid/task/*/stat; do local l; l=$(cat "$s" 2>/dev/null) || continue; local cm=${l#*(}; cm=${cm%)*}; local rest=${l##*) }
    echo "$1 $u $(basename "$(dirname "$s")") $(echo "$rest" | awk '{print $12+$13}') ${cm// /_}"; done >> "$O/$N.thr"; }
setsid ./ua_host "$G" >> "$O/$N.log" 2>&1 < /dev/null &
pid=$!
t=0; : > "$O/$N.thr"
while kill -0 $pid 2>/dev/null && [ $t -lt "$SECS" ]; do
  a=$(mem MemAvailable)
  echo "$t $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq 2>/dev/null || echo 0) $(temp 0) $(temp 1) ${a:-0} $(mem VmRSS /proc/$pid/status) $(cut -d@ -f1 "${GL:-/nonexistent}" 2>/dev/null || echo -)" >> "$O/$N.samp"
  [ $t = "$WIN" ] && snap A
  if [ "${a:-999}" -lt 45 ]; then echo "[pmutest] LOW MEMORY at $t s ($a MB available): stopping the game" >> "$O/$N.log"; kill -KILL $pid; break; fi
  for s in ${PMU_SHOT_SECS:-}; do [ "$s" = $t ] && touch shot.req; done
  sleep 1; t=$((t + 1))
done
if kill -0 $pid 2>/dev/null; then
  snap B
  echo "[pmutest] ran the full $SECS s: stopping the game" >> "$O/$N.log"
  kill -TERM $pid; sleep 4; kill -0 $pid 2>/dev/null && kill -KILL $pid
else
  echo "[pmutest] the game exited on its own after $t s" >> "$O/$N.log"
fi
{ wait $pid; } 2>/dev/null; echo "exit $?" >> "$O/$N.log"
for s in shot-*.ppm wshot-*.ppm frames.txt; do [ -f "$s" ] && mv "$s" "$O/$N-$s"; done
for g in ${PMU_SHOTS_GLOB:-}; do for f in $g; do [ -f "$f" ] && mv "$f" "$O/$N-$(basename "$f")"; done; done
