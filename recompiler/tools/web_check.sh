#!/bin/bash
# Checks the wasm build in a browser against the native build, run for run:
#
#   tools/web_check.sh BROWSER [MODE] [extra webrun.mjs options, e.g. --headless]
#       BROWSER  chrome | firefox | safari       MODE  jspi (default) | asyncify
#
# Run from recompiler/, after `make build`, `make wasm` (or wasm-all) and
# `node tools/webrun.mjs import --browser BROWSER`.
#
#   title   start-up to frame 1300: frame dumps at 60..1200 and two captures of the canvas
#   rec5    port-work/scripts/vs_com_record5.txt: a whole VS COM match, win screen, SAVE
#           REPLAY, with the oracle's full state set hashed every frame
#   play5   port-work/scripts/play_replay_slot5.txt: playback of the reference-recorded
#           replay VS04, hashed as the reference playback was
#   snd5    the rec5 script with sound on (MBR_SOUND=1): the mixed output (MBR_SOUND_CAPTURE)
#           and sound.log must be identical to native byte for byte, frames.log row for row
#
# All runs are unpaced on the virtual clock with MBR_EPOCH pinned, so native and browser
# runs must agree frame for frame. Native baselines go to out/check/native (made once;
# delete the folder to redo them), browser results to out/webrun/check-*.
set -u
browser=${1:?browser: chrome, firefox or safari}
mode=${2:-jspi}
shift; [ $# -gt 0 ] && shift
extra=("$@")
R=../port-work
EPOCH=1795000000
RANGES=0x7bfeec:0x29c0,0x7c28ac:0x29c0
MASK=0x7c009e:2,0x7c01a2:0x2a,0x7c2a5e:2,0x7c2b62:0x2a
DUMPS=60,180,300,600,900,1200
GAME=${GAME_DIR:-$(ls -d ../port-work/prefix/drive_c/Games/MeltyBloodReACT ../../../../port-work/prefix/drive_c/Games/MeltyBloodReACT 2>/dev/null | head -1)}
[ -f "$GAME/mbr.exe" ] || { echo "game folder not found: set GAME_DIR"; exit 2; }

native() { # name, VAR=VALUE...
    local name=$1; shift
    local d=out/check/native/$name
    [ -f "$d/frames/frames.log" ] && return
    rm -rf "$d"; mkdir -p "$d"
    env MBR_GAME_DIR="$GAME" MBR_DRIVE_C="$GAME/../.." MBR_OVERLAY="$d/overlay" MBR_LOG="$d/hle.log" MBR_OUT="$d/frames" \
        MBR_HEADLESS=1 MBR_EPOCH=$EPOCH "$@" out/mbr_native > "$d/stderr.txt" 2>&1 || echo "native $name failed: $(head -1 "$d/stderr.txt")"
}
echo "== native baselines"
native title MBR_EXIT_AT=1300 MBR_DUMP_AT=$DUMPS &
native rec5 MBR_INPUT=$R/scripts/vs_com_record5.txt MBR_HASH=3 MBR_STATESET=$R/tools/stateset/stateset.txt MBR_WATCH=0x88babc:4,0xa47354:1 &
native play5 MBR_INPUT=$R/scripts/play_replay_slot5.txt MBR_HASH=3 MBR_HASH_RANGES=$RANGES MBR_HASH_MASK=$MASK &
native snd5 MBR_INPUT=$R/scripts/vs_com_record5.txt MBR_HASH=3 MBR_STATESET=$R/tools/stateset/stateset.txt MBR_WATCH=0x88babc:4,0xa47354:1 \
    MBR_SOUND=1 MBR_SOUND_CAPTURE=out/check/native/snd5/capture.wav MBR_SOUND_LOG=1 &
wait
for n in title rec5 play5 snd5; do echo "  $n: $(head -1 out/check/native/$n/stderr.txt)"; done

web() { # name, webrun options...
    local name=$1; shift
    node tools/webrun.mjs run --browser "$browser" --mode "$mode" --name "check-$browser-$mode-$name" --env MBR_EPOCH=$EPOCH "$@" ${extra[@]+"${extra[@]}"} | sed -n '2,$p' | grep -v '^results in' | sed 's/^/  /'
}
W=out/webrun/check-$browser-$mode
echo "== title in $browser ($mode)"
web title --env MBR_EXIT_AT=1300 --env MBR_DUMP_AT=$DUMPS --env MBR_CANVAS_AT=300,1200
for f in 000060 000180 000300 000600 000900 001200; do
    echo "  frame $f vs native: $(out/mbr_native --imgdiff out/check/native/title/frames/frame_$f.png $W-title/frames/frame_$f.png | grep -E 'pixels differing|cannot' | sed 's/^ *//')"
done
for f in 000300 001200; do
    echo "  canvas $f vs its frame dump: $(out/mbr_native --imgdiff $W-title/frames/frame_$f.png $W-title/frames/canvas_$f.png | grep -E 'pixels differing|cannot' | sed 's/^ *//')"
done
echo "  frames.log vs native: $(python3 tools/frames_equal.py out/check/native/title/frames/frames.log $W-title/frames/frames.log | sed -n '2p;$p' | tr '\n' ' ')"

echo "== scripted match (rec5) in $browser ($mode)"
web rec5 --input $R/scripts/vs_com_record5.txt --stateset $R/tools/stateset/stateset.txt --env MBR_HASH=3 --env MBR_WATCH=0x88babc:4,0xa47354:1
python3 tools/frames_equal.py out/check/native/rec5/frames/frames.log $W-rec5/frames/frames.log | sed 's/^/  /'

echo "== replay VS04 (play5) in $browser ($mode)"
web play5 --input $R/scripts/play_replay_slot5.txt --env MBR_HASH=3 --env MBR_HASH_RANGES=$RANGES --env MBR_HASH_MASK=$MASK
python3 tools/frames_equal.py out/check/native/play5/frames/frames.log $W-play5/frames/frames.log | sed 's/^/  /'
echo "  against the reference playback (port-work/replays/vs04_seed5/playback_A):"
python3 $R/tools/compare_hashes.py --segments 0,1 --scenes 1 $R/replays/vs04_seed5/playback_A/frames.log $W-play5/frames/frames.log | tail -5 | sed 's/^/    /'

echo "== scripted match with sound on (snd5) in $browser ($mode)"
web snd5 --input $R/scripts/vs_com_record5.txt --stateset $R/tools/stateset/stateset.txt --env MBR_HASH=3 --env MBR_WATCH=0x88babc:4,0xa47354:1 \
    --env MBR_SOUND=1 --env MBR_SOUND_CAPTURE=/out/capture.wav --env MBR_SOUND_LOG=1
python3 tools/frames_equal.py out/check/native/snd5/frames/frames.log $W-snd5/frames/frames.log | sed 's/^/  /'
if cmp -s out/check/native/snd5/capture.wav $W-snd5/capture.wav; then echo "  capture: identical ($(wc -c < $W-snd5/capture.wav | tr -d ' ') bytes)"; else echo "  capture: DIFFERENT"; fi
if cmp -s out/check/native/snd5/frames/sound.log $W-snd5/frames/sound.log; then echo "  sound.log: identical"; else echo "  sound.log: DIFFERENT"; fi
