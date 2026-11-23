#!/bin/bash
# Phase 0 reference run of MELTY BLOOD ReACT (English v2.0) under Game Porting Toolkit Wine.
#
#   ./run_reference.sh                       # play normally (probe installed, launcher auto-confirmed)
#   MBPROBE_DUMP_AT=60,600 MBPROBE_EXIT_AT=900 ./run_reference.sh   # unattended capture
#   MBPROBE_INPUT=scripts/menu_explore.txt ./run_reference.sh       # scripted keyboard input
#
# MBPROBE_INPUT and MBPROBE_STATESET may be normal Mac paths (relative to this folder or
# absolute); they are converted to Wine's Z:\ form here.
#
# MBREF_HOME is the folder holding prefix/ and logs/ (default: this folder). A git
# worktree has no prefix of its own, so run from a worktree with
#   MBREF_HOME=/path/to/main/checkout/port-work ./run_reference.sh
# Scripts and the probe DLL (tools/mbprobe/dinput8.dll) are still taken from this folder. Script format: see scripts/*.txt and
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
REF="${MBREF_HOME:-$HERE}"
GAME="$REF/prefix/drive_c/Games/MeltyBloodReACT"
WINE=/opt/homebrew/bin/wine64
[ -x "$WINE" ] || { echo "Game Porting Toolkit wine64 not found at $WINE" >&2; exit 1; }
[ -d "$GAME" ] || { echo "game folder not found: $GAME (set MBREF_HOME?)" >&2; exit 1; }
cp "$HERE/tools/mbprobe/dinput8.dll" "$GAME/dinput8.dll"
to_wine_path() {  # $1 = variable name; a Mac path in it becomes Z:\...
    local val="${!1:-}"
    if [ -n "$val" ] && [[ "$val" != [A-Za-z]:\\* ]]; then
        local file
        case "$val" in /*) file="$val" ;; *) file="$HERE/$val" ;; esac
        [ -f "$file" ] || { echo "$1 file not found: $file" >&2; exit 1; }
        export "$1=Z:$(printf '%s' "$file" | tr '/' '\\')"
    fi
}
to_wine_path MBPROBE_INPUT
to_wine_path MBPROBE_STATESET
mkdir -p "$REF/logs"
cd "$GAME"
export WINEPREFIX="$REF/prefix"
export WINEDLLOVERRIDES="winecoreaudio.drv=d;dinput8=n,b"
export WINEDEBUG="${WINEDEBUG:-err+all,-coreaudio}"
exec "$WINE" mbr.exe > "$REF/logs/reference_$(date +%Y%m%d_%H%M%S).log" 2>&1
