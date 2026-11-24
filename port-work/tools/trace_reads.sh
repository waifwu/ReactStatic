#!/bin/bash
# Run the recompiled game (recompiler/out/mbr_native) once per input script, unattended and
# with sound emulated (so sounds and BGM are loaded), and write a file-access trace per run:
#
#   tools/trace_reads.sh OUTDIR [SCRIPT...]       default: every script in scripts/ and scripts/oracle/
#   python3 tools/archive_reads.py OUTDIR/*.trace
#
# A run with the name "idle" is added: no input for 40,000 frames (title, opening movie
# length on the virtual clock, demo matches). Runs go JOBS at a time (default 6) and stop at
# the script's own exit or at MAX_FRAMES (default 60000). OUTDIR gets NAME.trace, NAME.log
# (call log) and NAME.out (the run's summary). Everything in it is derived from the game:
# keep OUTDIR local (runs/ is never committed).
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
REC="$HERE/../recompiler"
EXE="$REC/out/mbr_native"
GAME="${MBREF_HOME:-$HERE}/prefix/drive_c/Games/MeltyBloodReACT"
[ $# -ge 1 ] || { echo "usage: $0 OUTDIR [SCRIPT...]" >&2; exit 2; }
OUT="$(mkdir -p "$1" && cd "$1" && pwd)"; shift
[ -x "$EXE" ] || { echo "build the native game first: (cd ../recompiler && make build -j10)" >&2; exit 1; }
[ -d "$GAME" ] || { echo "game folder not found: $GAME" >&2; exit 1; }
if [ $# -eq 0 ]; then set -- "$HERE"/scripts/*.txt "$HERE"/scripts/oracle/*.txt; fi

run_one() {  # $1 = name, $2 = script or "-" ; $3 = exit frame
    local name="$1" script="$2" exit_at="$3" ov
    [ "$script" = - ] && script=
    ov="$(mktemp -d "${TMPDIR:-/tmp}/mbr_trace_ov.XXXXXX")"
    (
        cd "$REC"
        env MBR_GAME_DIR="$GAME" MBR_OVERLAY="$ov" MBR_LOG="$OUT/$name.log" MBR_HEADLESS=1 \
            MBR_SOUND=1 MBR_OUT="$OUT/$name.frames" MBR_EXIT_AT="$exit_at" \
            MBR_FILE_TRACE="$OUT/$name.trace" ${script:+MBR_INPUT="$script"} "$EXE"
    ) > "$OUT/$name.out" 2>&1 || true
    rm -rf "$ov"
    echo "$name: $(grep -m1 '^stop:' "$OUT/$name.out" || echo 'no stop line')"
}
export -f run_one
export REC EXE GAME OUT
{
    printf 'idle\t-\t40000\n'
    for s in "$@"; do printf '%s\t%s\t%s\n' "$(basename "$s" .txt)" "$(cd "$(dirname "$s")" && pwd)/$(basename "$s")" "${MAX_FRAMES:-60000}"; done
} | tr '\t\n' '\0\0' | xargs -0 -n3 -P "${JOBS:-6}" bash -c 'run_one "$0" "$1" "$2"'
