#!/bin/bash
# build.sh <editor> <MonoArmv7|Il2cppArm64> <out dir>: a donor APK from Unity's editor (Unity.app on
# macOS) in batch mode: a one-scene game of pong whose APK carries that Unity version's Android player
# (`pmu player donor` reads it), written as donor-<version>-mono-armv7.apk or
# donor-<version>-il2cpp-arm64.apk (DONOR_DEV=1: a development player, ...-dev.apk, a measurement donor never
# shipped: its Profiler answers per-object memory for ua_host's census), the names a port's setup reads (the Mono one for its engine assemblies:
# Unity's Android Mono players are armv7 only; Il2cppArmv7 went with armhf, tag last-armhf). Every port of the
# mono-arm64 route ships these (the handheld never downloads Unity's player): `pmu port check` and
# `port new` name the ones a port needs, `port package --donors <out dir>` ships them (docs/porting.md,
# section 5, "Donors"). The editor: get-editor.sh <version> <dir> (unpacked from Unity's installers, no
# Hub), or one the Unity Hub installed.
# Needs the editor's Android Build Support, a licence (Unity Personal is enough: Unity_lic.ulf in
# /Library/Application Support/Unity; nothing here signs in) and the Android tools the editor builds with:
#   SDK   an Android SDK (2017.4: tools r25.2.5, build-tools 28.0.3, platforms;android-28; 2018.4: the same
#         with SDK tools 26.1.1 or newer, since it refuses r25.2.5 and tries to update the SDK it is given; 2021.3 and
#         Unity 6: the sub-modules Unity's release API lists for the version; 2021.3.27f1: SDK tools
#         26.1.1, platform-tools 30.0.4, build-tools 30.0.2, platforms android-29 and android-30;
#         Unity 6: build-tools, platform-tools, platforms, cmdline-tools, and cmake/3.22.1, which
#         Unity 6 checks for every Android build)
#   JDK   a JDK home (2017.4 and 2021.3: JDK 8, the 8u172 x86-64 build Unity lists for its Intel and
#         Apple-silicon editors alike; Unity 6: the OpenJDK 17 its release API lists)
#   NDK   for Il2cppArm64: the NDK the editor asks for (2017.4: r13b; 2018.4: r16b); 2021.3 and
#         Unity 6 ask for one for every build, Mono too ("Android NDK not found"; 2021.3.27f1: r21d,
#         6000.0: r27c, in <editor>/PlaybackEngines/AndroidPlayer/NDK)
# 6000.0.61f1 (2026-11-06): its MonoArmv7 donor's player (`pmu player donor`) is the one Unity's
# installer gives, file for file (75 files, same SHA-256). 2021.3.27f1 (2026-11-09, the
# Apple-silicon editor): 70 files; libunity.so and libmain.so are the installer's. Its Il2cppArmv7
# donor (6 minutes with NDK r21d): `player donor --backend il2cpp --abi armeabi-v7a` gives
# libunity.so and libmain.so, both the installer's.
# 2018.4.30f1 (2026-11-19, the Windows editor, this project in batch mode): its MonoArmv7 donor's player
# is the installer's: libmain.so, libunity.so, libmonobdwgc-2.0.so and the default resources (the .NET 4.x
# runtime: no libmono.so, which a 2018.x game on the .NET 3.5 runtime needs).
# A newly unpacked editor's first launch can sit for minutes with no CPU and no log while macOS
# verifies the bundle (`log show`: "ASP: Security policy would not allow process", a
# CoreServicesUIAgent progress window): wait, do not kill and relaunch it.
# adb: setting the SDK makes the editor scan for devices, and it kills every running adb whose file
# is not <SDK>/platform-tools/adb as written, symlinks not followed (UnityEditor.Android's
# GetKnownTargets: "terminated due to being run from another SDK"; 2021.3, Unity 6), then starts
# its own server. Every handheld on adb loses its connection, and runs on them break. So this stops
# while such an adb runs: build when nobody uses adb, or give SDK the SDK that the running server
# comes from. ADB_KILL_OK=1 builds anyway.
set -euo pipefail
export TZ=UTC     # (the APK's file times: UTC, not the porter's local time)
ED=${1:?usage: build.sh <editor> <MonoArmv7|Il2cppArm64> <out dir>}; WHAT=${2:?}; OUT=${3:?}
HERE=$(cd "$(dirname "$0")" && pwd)
mine="$(cd "${SDK:?set SDK}/platform-tools" 2>/dev/null && pwd -L)/adb"
for pid in $(pgrep -x adb || true); do
  if [ -e "/proc/$pid/exe" ]; then f=$(readlink "/proc/$pid/exe" || true)
  else f=$(lsof -a -p "$pid" -d txt -Fn 2>/dev/null | sed -n 's/^n//p' | head -1); fi
  [ -n "$f" ] && [ "$f" != "$mine" ] || continue
  [ "${ADB_KILL_OK:-0}" = 1 ] && { echo "warning: the editor will kill adb $pid ($f)" >&2; continue; }
  echo "adb $pid runs from $f, not $mine: the editor would kill it (and every adb connection)." >&2
  echo "Build when nobody uses adb, or with SDK=<the SDK of $f>; ADB_KILL_OK=1 builds anyway." >&2
  exit 2
done
# the editor's project in a temporary folder ($TMPDIR: on macOS the system disk; with its Library and
# the build's files 0.8 - 1.4 GB in the builds measured): removed at the end, kept when the editor
# fails (its path is printed; the whole build.log is in it)
P=$(mktemp -d)/donor; trap 'rm -rf "$(dirname "$P")"' EXIT
mkdir -p "$P/Assets"; cp -R "$HERE/Assets/Editor" "$HERE/Assets/Scripts" "$P/Assets/"
BIN="$ED/Contents/MacOS/Unity"; [ -x "$BIN" ] || BIN="$ED"
if [ -n "${NDK:-}" ] && command -v defaults >/dev/null; then
    defaults write com.unity3d.UnityEditor5.x AndroidNdkRoot -string "$NDK"
    defaults write com.unity3d.UnityEditor5.x AndroidNdkRootR16b -string "$NDK"     # (2018.x reads this one)
fi
DONOR_SDK=${SDK:?set SDK} DONOR_JDK=${JDK:?set JDK} DONOR_NDK=${NDK:-} DONOR_DEV=${DONOR_DEV:-0} \
  "$BIN" -batchmode -nographics -quit -projectPath "$P" -executeMethod "DonorBuild.$WHAT" -logFile "$P/build.log" \
  || { tail -40 "$P/build.log"; trap - EXIT; echo "the editor's project, with its whole build.log: $P" >&2; exit 1; }
mkdir -p "$OUT"; cp "$P"/out/*.apk "$OUT/"; ls -la "$OUT"
