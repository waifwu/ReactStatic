#!/bin/bash
# Copy the committable part of an oracle run (tools/oracle_replay.sh) into replays/NAME/:
# the .rpd files, the input scripts, each run's frames.log (gzipped), and the comparison results.
# Never copies pages.log, memory dumps, screenshots, probe.log or replay_dir.txt (they are
# large, game-derived, or record local paths; see .gitignore and plan §9).
#
#   tools/archive_replay.sh NAME
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
REF="${MBREF_HOME:-$HERE}"
NAME="${1:?name}"
SRC="$REF/runs/$NAME"
DST="$HERE/replays/$NAME"
[ -d "$SRC" ] || { echo "no runs/$NAME" >&2; exit 1; }
mkdir -p "$DST"
cp -p "$SRC"/recording/*.rpd "$DST/" 2>/dev/null || true
for run in recording play53 play24; do
    [ -f "$SRC/$run/frames.log" ] || continue
    mkdir -p "$DST/$run"
    gzip -9 -c "$SRC/$run/frames.log" > "$DST/$run/frames.log.gz"
    cp -p "$SRC/$run"/*.txt "$DST/$run/" 2>/dev/null || true
    rm -f "$DST/$run/replay_dir.txt"
done
[ -f "$SRC/recording/RESCUED" ] && cp -p "$SRC/recording/RESCUED" "$DST/recording/"
cp -p "$SRC"/compare_*.txt "$DST/" 2>/dev/null || true
du -sh "$DST"
