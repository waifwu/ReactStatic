#!/usr/bin/env bash
# Prepare your own MELTY BLOOD ReACT files for the browser import page.
# (BROWSER_PORT_PLAN.md Appendix A, as a runnable script.)
#
# What it does: unpacks the ReACT disc image, its LHA self-extracting
# installer, the English v2.0 patch, and the base MELTY BLOOD disc image, into
# two folders you then pick on the import page:
#     $OUT/react   mbr.exe (English v2.0), 00.p-07.p, 00ft.p, 10.p, replay/
#     $OUT/mb      data00.p-data03.p, MBOP.mpg
# Nothing is downloaded and nothing leaves your machine.
#
# Prerequisites (macOS):
#   - bsdtar: built in (/usr/bin/bsdtar). It reads ISO 9660 and LHA.
#   - 7zz:    brew install sevenzip   (for the .7z images and the NSIS patch)
#   - dd, shasum, stat: built in.
#   - about 3.5 GB of free space in $OUT while it runs (2.1 GB when done).
# On Linux use `7zz` or `7z` from p7zip and libarchive's bsdtar; replace
# `stat -f %z` below with `stat -c %s`.
#
# Inputs: your collection folder, laid out as
#   "$SRC/2 MELTY BLOOD ReACT Final Tuned/MELTY_BLOOD_REACT.ISO.7z"
#   "$SRC/2 MELTY BLOOD ReACT Final Tuned/MELTY BLOOD ReACT English v2.0 [mirror moon].exe"
#   "$SRC/1 MELTY BLOOD/MELTY_BLOOD.ISO.7z"
# If yours differ, set REACT_7Z, PATCH_EXE and MB_7Z instead.
#
# Usage:
#   SRC="/path/to/collection" OUT="/path/to/empty/folder" bash web/tools/extract.sh
#   or: bash web/tools/extract.sh "/path/to/collection" "/path/to/empty/folder"
#
# The script ends by checking every file's size, and mbr.exe's SHA-256,
# against the same manifest the import page uses.

set -euo pipefail

SRC="${1:-${SRC:-}}"
OUT="${2:-${OUT:-}}"
: "${SRC:?set SRC to your collection folder (or pass it as the first argument)}"
: "${OUT:?set OUT to an empty working folder (or pass it as the second argument)}"
REACT_7Z="${REACT_7Z:-$SRC/2 MELTY BLOOD ReACT Final Tuned/MELTY_BLOOD_REACT.ISO.7z}"
PATCH_EXE="${PATCH_EXE:-$SRC/2 MELTY BLOOD ReACT Final Tuned/MELTY BLOOD ReACT English v2.0 [mirror moon].exe}"
MB_7Z="${MB_7Z:-$SRC/1 MELTY BLOOD/MELTY_BLOOD.ISO.7z}"

for tool in 7zz bsdtar dd shasum; do
  command -v "$tool" >/dev/null || { echo "missing tool: $tool (see the prerequisites at the top of this script)" >&2; exit 1; }
done
for f in "$REACT_7Z" "$PATCH_EXE" "$MB_7Z"; do
  [ -f "$f" ] || { echo "input not found: $f" >&2; exit 1; }
done
if [ -d "$OUT" ] && [ -n "$(ls -A "$OUT" 2>/dev/null)" ]; then
  echo "OUT must be empty or not exist yet: $OUT" >&2; exit 1
fi

mkdir -p "$OUT/tmp" "$OUT/react" "$OUT/mb"
trap 'rm -rf "$OUT/tmp"' EXIT

echo "1/3 ReACT disc: 7z -> ISO -> LHA self-extractor -> files"
7zz x "$REACT_7Z" -o"$OUT/tmp" -y >/dev/null
bsdtar -xf "$OUT/tmp/MELTY_BLOOD_REACT.ISO" -C "$OUT/tmp" "MeltyBlood ReACT SetUP.EXE"
# The installer is a self-extracting LHA archive. The archive itself starts at
# offset 0x9A00 = 77 * 512 bytes (the first "-lh5-" header is at 0x9A02).
dd if="$OUT/tmp/MeltyBlood ReACT SetUP.EXE" of="$OUT/tmp/react.lzh" bs=512 skip=77 2>/dev/null
# Member names are Shift-JIS. Converting them matters: macOS refuses one of the
# manual's file names otherwise, and bsdtar (and so this script) aborts.
bsdtar --options hdrcharset=CP932 -xf "$OUT/tmp/react.lzh" -C "$OUT/react"
# The original installer creates an empty replay folder, and the game cannot
# create it itself (plan §2.6). The browser port pre-creates it too.
mkdir -p "$OUT/react/replay"
rm -f "$OUT/tmp/MELTY_BLOOD_REACT.ISO" "$OUT/tmp/react.lzh" "$OUT/tmp/MeltyBlood ReACT SetUP.EXE"

echo "2/3 English v2.0 patch (NSIS): replaces mbr.exe and 05.p, adds 00ft.p and 07.p"
7zz x "$PATCH_EXE" -o"$OUT/react" mbr.exe 00ft.p 07.p 05.p Readme.txt -y >/dev/null

echo "3/3 base MELTY BLOOD disc (ReACT reads its data)"
7zz x "$MB_7Z" -o"$OUT/tmp" -y >/dev/null
# 7zz reports a "Headers Error" on this ISO; bsdtar reads it cleanly.
bsdtar -xf "$OUT/tmp/MELTY_BLOOD.ISO" -C "$OUT/mb" --strip-components 1 \
  MeltyBlood/data00.p MeltyBlood/data01.p MeltyBlood/data02.p MeltyBlood/data03.p MeltyBlood/MBOP.mpg

echo "checking sizes (BROWSER_PORT_PLAN.md §1.2) and the mbr.exe hash"
fail=0
check() { # folder name bytes
  local f="$OUT/$1/$2" got
  if [ ! -f "$f" ]; then echo "  MISSING $1/$2"; fail=1; return; fi
  got=$(stat -f %z "$f" 2>/dev/null || stat -c %s "$f")
  if [ "$got" != "$3" ]; then echo "  WRONG SIZE $1/$2: expected $3, found $got"; fail=1; else echo "  ok $1/$2 $got"; fi
}
check react mbr.exe 585728
check react 00.p 112813273
check react 01.p 371600936
check react 02.p 287670272
check react 03.p 11107326
check react 04.p 3927204
check react 05.p 711140
check react 06.p 217595162
check react 10.p 78988531
check react 00ft.p 99030468
check react 07.p 264607397
check mb data00.p 142109890
check mb data01.p 221368791
check mb data02.p 59938295
check mb data03.p 138797062
check mb MBOP.mpg 42405892
want=2dbfbf2fc32042cce18208c77373e716eebaca7dd487337f773972116691a9aa
got=$(shasum -a 256 "$OUT/react/mbr.exe" | cut -d' ' -f1)
if [ "$got" != "$want" ]; then echo "  WRONG mbr.exe SHA-256: expected $want, found $got"; fail=1; else echo "  ok mbr.exe SHA-256"; fi

if [ "$fail" != 0 ]; then echo "some files are wrong; see above" >&2; exit 1; fi
echo
echo "Done. On the import page, pick these two folders (or their parent):"
echo "  $OUT/react"
echo "  $OUT/mb"
echo "For a full check including the archive tables and every hash:"
echo "  node web/tools/check-real.mjs \"$OUT\""
