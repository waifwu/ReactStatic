#!/bin/bash
# Record one oracle replay and verify it: record (hashing the state set while recording),
# make sure the replay landed in its slot, play it back at the recording's FPU precision
# and at the other one, and compare each playback with the recording frame for frame.
#
#   tools/oracle_replay.sh NAME SLOT [gen_match_script.py options...]
#   e.g. tools/oracle_replay.sh vs07_human3 7 --mode human --rounds p1,p2,both --seed 8
#
# Environment:
#   MBREF_HOME     folder with prefix/ (see run_reference.sh); runs go to $MBREF_HOME/runs/NAME/
#   STATESET       state-set file (default tools/stateset/stateset.txt)
#   REC_FPU        precision while recording: 53 (default, Wine's behaviour) or 24
#   PAGES          set to 0x1000 to also write pages.log in every run (large, local only)
#   SKIP_RECORD=1  reuse an existing recording in runs/NAME/recording
# Results: runs/NAME/{recording,play53,play24}/ and runs/NAME/compare_*.txt. Archive the
# small files into replays/NAME/ with tools/archive_replay.sh.
set -uo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
REF="${MBREF_HOME:-$HERE}"
NAME="${1:?name}"; SLOT="${2:?slot}"; shift 2
GAME="$REF/prefix/drive_c/Games/MeltyBloodReACT"
OUT="$REF/runs/$NAME"
STATESET="${STATESET:-tools/stateset/stateset.txt}"
REC_FPU="${REC_FPU:-53}"
mkdir -p "$OUT" "$HERE/scripts/oracle"
cd "$HERE"
REC_SCRIPT="scripts/oracle/rec_$NAME.txt"
PLAY_SCRIPT="scripts/oracle/play_slot$(printf %02d "$SLOT").txt"
python3 tools/gen_match_script.py "$REC_SCRIPT" --save --slot "$SLOT" "$@" \
    --emit-playback "$PLAY_SCRIPT" | sed 's/^/gen: /'
fpu_env() {  # $1 = 24 or 53
    if [ "$1" = 24 ]; then echo 24; else echo ""; fi
}
run() {  # $1 = output folder, $2 = input script, $3 = precision
    MBPROBE_HASH=3 MBPROBE_STATESET="$STATESET" MBPROBE_INPUT="$2" MBPROBE_FPU_PC="$(fpu_env "$3")" \
    MBPROBE_PAGES="${PAGES:-}" MBPROBE_WATCH="0x88babc:4,0xa47354:1,0x9e0d94:1,0x952238:1" \
    MBREF_TIMEOUT=1500 "$HERE/tools/ref_run.sh" "$1"
}
slot_file="$GAME/replay/vs$(printf %02d "$SLOT")_0.rpd"
if ls "$GAME/replay/"_?.rpd >/dev/null 2>&1; then
    echo "replay/ holds unsaved temporaries (_N.rpd); they would shift the load list. Remove them first." >&2
    exit 2
fi
if [ -z "${SKIP_RECORD:-}" ]; then
    rm -f "$GAME/replay/vs$(printf %02d "$SLOT")"_*.rpd
    run "$OUT/recording" "$REC_SCRIPT" "$REC_FPU"
    cp "$REC_SCRIPT" "$OUT/recording/"
    if [ ! -f "$slot_file" ]; then
        # The save failed (e.g. the win screen timed out): the round files are still the
        # temporaries _N.rpd until the next match starts. They play back from any slot.
        # Move, don't copy: while temporaries exist the load list shows them as an extra
        # first entry, which shifts every slot down by one.
        echo "slot file missing; rescuing temporaries into slot $SLOT"
        for f in "$GAME/replay/"_?.rpd; do
            n="${f##*/_}"; mv "$f" "$GAME/replay/vs$(printf %02d "$SLOT")_$n"
        done
        echo rescued > "$OUT/recording/RESCUED"
    fi
    cp -p "$GAME/replay/vs$(printf %02d "$SLOT")"_*.rpd "$OUT/recording/" 2>/dev/null
fi
other=$([ "$REC_FPU" = 24 ] && echo 53 || echo 24)
for p in "$REC_FPU" "$other"; do
    run "$OUT/play$p" "$PLAY_SCRIPT" "$p"
    {
        echo "# recording (FPU $REC_FPU-bit) vs playback (FPU $p-bit), state set $STATESET"
        python3 tools/compare_hashes.py --segments all --tier rp --stateset "$STATESET" --scenes 1 "$OUT/recording/frames.log" "$OUT/play$p/frames.log"
    } > "$OUT/compare_rec_vs_play$p.txt" 2>&1
    cat "$OUT/compare_rec_vs_play$p.txt"
done
{
    echo "# playback FPU 53-bit vs playback FPU 24-bit, state set $STATESET"
    python3 tools/compare_hashes.py --segments all --scenes 1 "$OUT/play53/frames.log" "$OUT/play24/frames.log"
} > "$OUT/compare_play53_vs_play24.txt" 2>&1
cat "$OUT/compare_play53_vs_play24.txt"
