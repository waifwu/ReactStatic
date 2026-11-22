#!/bin/bash
# Phase 0 reference run of MELTY BLOOD ReACT (English v2.0) under Game Porting Toolkit Wine.
#
#   ./run_reference.sh                       # play normally (probe installed, launcher auto-confirmed)
#   MBPROBE_DUMP_AT=60,600 MBPROBE_EXIT_AT=900 ./run_reference.sh   # unattended capture
#   MBPROBE_INPUT=scripts/menu_explore.txt ./run_reference.sh       # scripted keyboard input
#
# MBPROBE_INPUT may be a normal Mac path (relative to this folder or absolute); it is
# converted to Wine's Z:\ form here. Script format: see scripts/*.txt and
# load_input_script() in tools/mbprobe/mbprobe.c.
#
# Probe settings (MBPROBE_*) are documented at the top of tools/mbprobe/mbprobe.c.
# Output: prefix/drive_c/Games/MeltyBloodReACT/probe_out/{probe.log,frames.log,frame_*.bmp}
#
# Why the overrides:
#   winecoreaudio.drv=d  GPTK 1.1's 32-bit-on-64-bit layer asserts (alloc_pages_vprot) when
#                        CoreAudio starts its native thread, so audio is disabled. The game
#                        then shows "Sound card not found." which the probe answers with OK.
#   dinput8=n,b          load tools/mbprobe's dinput8.dll from the game folder first.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
GAME="$HERE/prefix/drive_c/Games/MeltyBloodReACT"
WINE=/opt/homebrew/bin/wine64
[ -x "$WINE" ] || { echo "Game Porting Toolkit wine64 not found at $WINE" >&2; exit 1; }
cp "$HERE/tools/mbprobe/dinput8.dll" "$GAME/dinput8.dll"
if [ -n "${MBPROBE_INPUT:-}" ] && [[ "$MBPROBE_INPUT" != [A-Za-z]:\\* ]]; then
    case "$MBPROBE_INPUT" in /*) script="$MBPROBE_INPUT" ;; *) script="$HERE/$MBPROBE_INPUT" ;; esac
    [ -f "$script" ] || { echo "input script not found: $script" >&2; exit 1; }
    export MBPROBE_INPUT="Z:$(printf '%s' "$script" | tr '/' '\\')"
fi
mkdir -p "$HERE/logs"
cd "$GAME"
export WINEPREFIX="$HERE/prefix"
export WINEDLLOVERRIDES="winecoreaudio.drv=d;dinput8=n,b"
export WINEDEBUG="${WINEDEBUG:-err+all,-coreaudio}"
exec "$WINE" mbr.exe > "$HERE/logs/reference_$(date +%Y%m%d_%H%M%S).log" 2>&1
