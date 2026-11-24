#!/bin/bash
# Controller checks, native (recompiler/PROGRESS-gamepads.md, "Verification"). Run from recompiler/
# after `make build`. Each run is unpaced on the virtual clock with MBR_EPOCH pinned:
#
#   kbd0   port-work/scripts/vs_com_record5.txt as is, no joysticks (what web_check.sh runs)
#   kbd2   the same keyboard script with two idle virtual joysticks (MBR_PADS=2)
#   pad2   the same inputs on scripted controller 1 (tools/pad_script.py), two joysticks
#
# kbd0 must equal a baseline from before this work when given (BASE=path/to/frames.log), and
# kbd2 and pad2 must equal each other row for row (full state set, every frame).
set -u
R=../port-work
EPOCH=1795000000
GAME=${GAME_DIR:-$(ls -d ../port-work/prefix/drive_c/Games/MeltyBloodReACT ../../../../port-work/prefix/drive_c/Games/MeltyBloodReACT 2>/dev/null | head -1)}
O=out/pads
mkdir -p $O
python3 tools/pad_script.py $R/scripts/vs_com_record5.txt $O/rec5_pad.txt > /dev/null
run() { # name, VAR=VALUE...
    local name=$1; shift
    local d=$O/$name
    rm -rf "$d"; mkdir -p "$d"
    env MBR_GAME_DIR="$GAME" MBR_DRIVE_C="$GAME/../.." MBR_OVERLAY="$d/overlay" MBR_LOG="$d/hle.log" MBR_OUT="$d/frames" \
        MBR_HEADLESS=1 MBR_EPOCH=$EPOCH MBR_HASH=3 MBR_STATESET=$R/tools/stateset/stateset.txt MBR_WATCH=0x88babc:4,0xa47354:1 \
        "$@" out/mbr_native > "$d/stderr.txt" 2>&1 || echo "$name failed: $(head -1 "$d/stderr.txt")"
}
run kbd0 MBR_INPUT=$R/scripts/vs_com_record5.txt &
run kbd2 MBR_INPUT=$R/scripts/vs_com_record5.txt MBR_PADS=2 &
run pad2 MBR_INPUT=$O/rec5_pad.txt MBR_LOG_PADS=1 &
wait
for n in kbd0 kbd2 pad2; do echo "$n: $(head -2 $O/$n/stderr.txt | tr '\n' ' ')"; done
if [ -n "${BASE:-}" ]; then echo "kbd0 vs baseline:"; python3 tools/frames_equal.py "$BASE" $O/kbd0/frames/frames.log | sed 's/^/  /'; fi
echo "kbd2 vs kbd0:"; python3 tools/frames_equal.py $O/kbd0/frames/frames.log $O/kbd2/frames/frames.log | sed 's/^/  /'
echo "pad2 vs kbd2:"; python3 tools/frames_equal.py $O/kbd2/frames/frames.log $O/pad2/frames/frames.log | sed 's/^/  /'
