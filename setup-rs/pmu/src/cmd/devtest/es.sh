#!/bin/bash
# pmu test's EmulationStation launch on dArkOS (the BattleXP G350; setup-rs/pmu/src/cmd/test/es.sh):
#   es.sh <test root> prep | start | launch | busy | uptime | undo
# A run goes through ES as a player's does (`sudo perfmax ... ; <rom>; sudo perfnorm`: dArkOS's own
# governors; never run here by hand). prep: one test entry "/roms/ports/0 pmu test.sh" that runs
# <root>/target, ES started in the Ports list (two es_settings.cfg lines, only when they are not there),
# volume 0; what it changed is written to <root>/es/ for undo. start: ES restarted once for the hold (the
# cursor on the first entry). launch: one A (no ES restart: as gap64's 18 launches without a hang did;
# a restart for every run hung the G350 twice at the third launch), then which entry ES launched
# (LAUNCH-OK only for ours; a wrong launch is never killed: its launcher ends and ES runs perfnorm).
# busy: whether an ES launch still runs. undo: exactly what prep changed, back.
R=$1; B=$R/es; ES=/home/ark/.emulationstation; E="/roms/ports/0 pmu test.sh"
pl() { ps -eo args | grep -E '^sh -c -- sudo [p]erfmax' | head -1; }
case $2 in
prep)
  [ -e "$B/prepped" ] && { echo PREP-DONE; exit 0; }
  for d in /proc/[0-9]*; do read -r c < $d/comm 2>/dev/null || continue; case $c in ua_host|ua_host64) echo "PREP-BUSY: a game is running"; exit 1;; esac; done
  mkdir -p "$B" || exit 1
  cp -p $ES/es_settings.cfg "$B/es_settings.cfg" || exit 1
  amixer sget Playback | grep -o -m1 'Front Left: [0-9]*' | awk '{print $3}' > "$B/volume"
  if ! grep -q StartupSystem $ES/es_settings.cfg; then
    sudo systemctl stop emulationstation; sleep 3
    printf '%s\n' '<string name="StartupSystem" value="ports" />' '<bool name="StartupOnGameList" value="true" />' >> $ES/es_settings.cfg
    : > "$B/added-settings"
  fi
  printf '%s\n' '#!/bin/bash' '# pmu test entry (removed by pmu test at the end of its hold)' "exec /bin/bash \"\$(cat $R/target)\"" > "$E"
  chmod +x "$E"; amixer -q sset Playback 0; : > "$B/prepped"; sync
  [ -e "$B/added-settings" ] && echo ADDED-SETTINGS; echo PREP-DONE ;;
start)
  p=$(pl); [ -n "$p" ] && { echo "START-BUSY: $p"; exit 4; }
  sudo systemctl restart emulationstation; sleep 25
  ps -eo args | grep -q '[e]mulationstation/emulationstation$' && echo ES-UP || { echo ES-DOWN; exit 5; } ;;
launch)
  p=$(pl); [ -n "$p" ] && { echo "LAUNCH-BUSY: $p"; exit 4; }
  ps -eo args | grep -q '[e]mulationstation/emulationstation$' || { echo LAUNCH-NO-ES; exit 5; }
  sudo evemu-event /dev/input/event2 --type EV_KEY --code 305 --value 1 --sync; sleep 0.15
  sudo evemu-event /dev/input/event2 --type EV_KEY --code 305 --value 0 --sync
  for i in 1 2 3 4 5 6 7 8 9 10; do sleep 1; p=$(pl); [ -n "$p" ] && break; done
  case "$p" in *'/roms/ports/0\ pmu\ test.sh;'*) echo LAUNCH-OK ;; '') echo LAUNCH-NONE; exit 3 ;; *) echo "LAUNCH-WRONG: $p"; exit 2 ;; esac ;;
busy) [ -n "$(pl)" ] && echo ES-BUSY || echo ES-IDLE ;;
uptime) awk '{print int($1)}' /proc/uptime ;;
temp) echo $(( $(cat /sys/class/thermal/thermal_zone0/temp) / 1000 )) $(( $(cat /sys/class/thermal/thermal_zone1/temp) / 1000 )) ;;
undo)
  # (only what prep wrote down: without its record, es_settings.cfg is left as it is, since others'
  # tools add the same two lines)
  [ -e "$B/prepped" ] || [ -e "$E" ] || { echo UNDONE; exit 0; }
  [ -n "$(pl)" ] && { echo "UNDO-BUSY: an ES launch runs"; exit 1; }
  rm -f "$E"
  if [ -e "$B/added-settings" ] && [ -s "$B/es_settings.cfg" ]; then
    sudo systemctl stop emulationstation; sleep 3
    cp -p "$B/es_settings.cfg" $ES/es_settings.cfg
  elif [ ! -e "$B/prepped" ]; then echo "ES-SETTINGS-LEFT: no record of prep (lost to a restart?): es_settings.cfg not changed"; fi
  [ -s "$B/volume" ] && amixer -q sset Playback "$(cat "$B/volume")"
  sudo systemctl restart emulationstation; sleep 20
  ps -eo args | grep -q '[e]mulationstation/emulationstation$' && echo ES-UP
  rm -rf "$B"; sync; echo UNDONE ;;
esac
