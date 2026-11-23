#!/bin/bash
# One unattended reference run: clears probe_out, runs run_reference.sh with the MBPROBE_*
# settings in the environment, waits for Wine to exit, and copies probe_out to OUTDIR.
#
#   MBPROBE_INPUT=scripts/foo.txt tools/ref_run.sh OUTDIR
#
# MBREF_HOME (folder holding prefix/ and logs/) is passed through to run_reference.sh.
# MBREF_TIMEOUT (seconds, default 900) kills the run if it hangs.
# Refuses to start while a wineserver is running (another run, or another session's).
# OUTDIR also gets replay_dir.txt: a listing of the prefix's replay/ folder after the run.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
REF="${MBREF_HOME:-$HERE}"
GAME="$REF/prefix/drive_c/Games/MeltyBloodReACT"
OUT="${1:?output folder}"
case "$OUT" in /*) ;; *) OUT="$PWD/$OUT" ;; esac
if pgrep -x wineserver >/dev/null; then
    echo "a wineserver is already running (another reference run?); not starting" >&2
    exit 3
fi
rm -rf "$GAME/probe_out"
start=$(date +%s)
"$HERE/run_reference.sh" &
pid=$!
timeout="${MBREF_TIMEOUT:-900}"
while kill -0 "$pid" 2>/dev/null; do
    if [ $(( $(date +%s) - start )) -gt "$timeout" ]; then
        echo "run exceeded ${timeout}s; killing Wine" >&2
        WINEPREFIX="$REF/prefix" /opt/homebrew/bin/wineserver -k || true
        break
    fi
    sleep 2
done
wait "$pid" || true
WINEPREFIX="$REF/prefix" /opt/homebrew/bin/wineserver -w || true
mkdir -p "$(dirname "$OUT")"
rm -rf "$OUT"
cp -R "$GAME/probe_out" "$OUT"
ls -lT "$GAME/replay" > "$OUT/replay_dir.txt"
rows=$(grep -vc '^#' "$OUT/frames.log" || true)
echo "run done in $(( $(date +%s) - start ))s: $rows frame rows -> $OUT"
tail -n 3 "$OUT/probe.log"
