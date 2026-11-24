#!/bin/bash
# The launcher reference runs of recompiler/PROGRESS-settings.md: the original under Wine and
# the native port, each started without config files (or from an earlier case's) with the
# same launcher clicks, to frame 3. Each case keeps app.cfg, cfg.cfg and frames.log.
#
#   port-work/tools/launcher_runs.sh wine   WORK      # needs Game Porting Toolkit wine64
#   port-work/tools/launcher_runs.sh native WORK      # needs recompiler/out/mbr_native
#
# WORK is a scratch folder (keep it outside the repository: everything in it is derived from
# the game). The Wine runs use a private prefix WORK/wpfx, made on first use with
# `wineboot -u` (Mono and Gecko disabled: nothing is downloaded), so the shared prefix's
# game folder and its cfg files are never touched; its Games/ folders link to the installed
# files (MBREF_GAME, MBREF_BASE; default the Phase 0 install) minus cfg files and logs. The
# native runs use the same kind of link farm, WORK/ngame, because the overlay would
# otherwise fall back to the installed folder's cfg files. Results: WORK/wruns/<case>,
# WORK/nruns/<case>; compare with
#   node web/tools/check-settings-files.mjs WORK/wruns     (and WORK/nruns)
set -u
mode=${1:?wine or native}; WORK=${2:?work folder}
HERE="$(cd "$(dirname "$0")" && pwd)"; REPO="$(cd "$HERE/../.." && pwd)"
INST="$(ls -d "$REPO/port-work/prefix/drive_c/Games" "$REPO/../../../port-work/prefix/drive_c/Games" 2>/dev/null | head -1)"
GAME=${MBREF_GAME:-$INST/MeltyBloodReACT}; BASE=${MBREF_BASE:-$INST/MeltyBlood}
[ -f "$GAME/mbr.exe" ] || { echo "game folder not found: set MBREF_GAME"; exit 2; }
mkdir -p "$WORK"; WORK="$(cd "$WORK" && pwd)"

farm() { # $1 = drive_c folder to fill
    local D="$1/Games"; mkdir -p "$D/MeltyBloodReACT/replay"; ln -sfn "$BASE" "$D/MeltyBlood"
    for f in "$GAME"/*; do
        case "$(basename "$f")" in app.cfg|cfg.cfg|_ex.cfg|Debug.txt|dinput8.dll|probe_*|replay|_Path.dat) ;;
        *) ln -sfn "$f" "$D/MeltyBloodReACT/$(basename "$f")" ;; esac
    done
    cp "$GAME/_Path.dat" "$D/MeltyBloodReACT/"
}

WATCH=0x476a14:4,0xa47148:4,0xa4714c:4,0xa47170:4
# name | from case ('' = no files) | launcher clicks | detail clicks | game speed
CASES='base||||
win32||1002,1004||
keep32|win32|0||
det32|||1041,1044,1052,1046,1048,1050|
det16|||1040,1043,1051,1045,1047,1049|
evasion|||1053|
detdefault|||1042|
speed90||||90
speed90_next|speed90|0||
speed0||||0
speed5000||||5000'

if [ "$mode" = wine ]; then
    WINE=/opt/homebrew/bin/wine64
    export WINEPREFIX="$WORK/wpfx" WINEDEBUG="err+all,-coreaudio"
    if [ ! -d "$WINEPREFIX/drive_c" ]; then
        WINEDLLOVERRIDES="mscoree,mshtml=;winecoreaudio.drv=d" "$WINE" wineboot -u > "$WORK/wineboot.log" 2>&1
        farm "$WINEPREFIX/drive_c"
    fi
    G="$WINEPREFIX/drive_c/Games/MeltyBloodReACT"
    cp "$REPO/port-work/tools/mbprobe/dinput8.dll" "$G/" || { echo "build the probe first (port-work/README.md)"; exit 2; }
    export WINEDLLOVERRIDES="winecoreaudio.drv=d;dinput8=n,b"
    while IFS='|' read -r name from l d sp; do
        OUT="$WORK/wruns/$name"; rm -rf "$OUT"; mkdir -p "$OUT"
        rm -f "$G/app.cfg" "$G/cfg.cfg" "$G/_ex.cfg"; rm -rf "$G/probe_out"
        [ -n "$from" ] && cp "$WORK/wruns/$from/app.cfg" "$WORK/wruns/$from/cfg.cfg" "$G/"
        (cd "$G" && MBPROBE_EXIT_AT=3 MBPROBE_WATCH=$WATCH MBPROBE_LAUNCHER=$l MBPROBE_DETAIL=$d \
            MBPROBE_DETAIL_SPEED=${sp:--1} "$WINE" mbr.exe > "$OUT/wine.log" 2>&1)
        cp "$G/app.cfg" "$G/cfg.cfg" "$G/probe_out/frames.log" "$OUT/" 2>/dev/null
        echo "$name: $(ls "$OUT" | tr '\n' ' ')"
    done <<< "$CASES"
else
    [ -d "$WORK/ngame/drive_c" ] || farm "$WORK/ngame/drive_c"
    G="$WORK/ngame/drive_c/Games/MeltyBloodReACT"
    while IFS='|' read -r name from l d sp; do
        OUT="$WORK/nruns/$name"; rm -rf "$OUT"; mkdir -p "$OUT/overlay"
        [ -n "$from" ] && cp "$WORK/nruns/$from/app.cfg" "$WORK/nruns/$from/cfg.cfg" "$OUT/overlay/"
        env MBR_GAME_DIR="$G" MBR_DRIVE_C="$G/../.." MBR_OVERLAY="$OUT/overlay" MBR_LOG="$OUT/hle.log" MBR_OUT="$OUT" \
            MBR_HEADLESS=1 MBR_EXIT_AT=3 MBR_WATCH=$WATCH MBR_LAUNCHER=$l MBR_LAUNCHER_DETAIL=$d MBR_GAME_SPEED=$sp \
            "$REPO/recompiler/out/mbr_native" > "$OUT/stdout.txt" 2>&1
        cp "$OUT/overlay/app.cfg" "$OUT/overlay/cfg.cfg" "$OUT/" 2>/dev/null
        echo "$name: $(tail -1 "$OUT/stdout.txt")"
    done <<< "$CASES"
fi
