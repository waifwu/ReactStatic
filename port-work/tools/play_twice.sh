#!/bin/bash
# Play the replay in the first slot twice with per-frame .data hashing, keeping each
# run's probe output, then compare the two hash streams.
#   tools/play_twice.sh replays/vs00_seed1 [label]
# Extra MBPROBE_* variables in the environment (e.g. MBPROBE_HASH_RANGES) pass through.
# PLAY_SCRIPT selects the playback script (default scripts/play_replay_slot1.txt);
# MBPROBE_HASH defaults to 2 (hash only during playback).
# Results go to <replay folder>/playback_A[_label] and playback_B[_label].
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$HERE/${1:?replay folder, e.g. replays/vs00_seed1}"
GAME="$HERE/prefix/drive_c/Games/MeltyBloodReACT"
SUFFIX="${2:+_$2}"
for run in A B; do
    rm -rf "$GAME/probe_out"
    MBPROBE_INPUT="${PLAY_SCRIPT:-scripts/play_replay_slot1.txt}" MBPROBE_HASH="${MBPROBE_HASH:-2}" "$HERE/run_reference.sh" || true
    WINEPREFIX="$HERE/prefix" /opt/homebrew/bin/wineserver -w
    rm -rf "$DEST/playback_$run$SUFFIX"
    cp -R "$GAME/probe_out" "$DEST/playback_$run$SUFFIX"
    echo "playback $run: $(grep -c . "$DEST/playback_$run/frames.log") frame rows"
done
python3 -I "$HERE/tools/compare_hashes.py" "$DEST/playback_A$SUFFIX/frames.log" "$DEST/playback_B$SUFFIX/frames.log"
