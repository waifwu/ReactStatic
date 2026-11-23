"""Turn byte surveys (survey_dumps.py --save) into candidate state-set ranges and masks.

A byte is gameplay-state evidence when it changed during battle (dynamic in at least one
survey) and never differed in any usable pair of any survey. Such bytes are merged into
ranges (gap <= --gap bytes); bytes inside a range that differed in some survey become
masks. Regions listed with --exclude (START:LEN, comma-separated) are left out entirely
(render buffers, DirectX/timer state: see tools/stateset/README.md for the evidence).

The output is a draft state-set file (range/mask lines with counts as comments); the
committed tools/stateset/*.txt files are curated from it by hand, with names from the
Ghidra export.

Usage: python3 build_stateset.py survey1.bin [survey2.bin ...] [--exclude A:L,...] [--gap 64]
"""
import argparse
import struct
import sys
from array import array

BASE = 0x476000


def load(path):
    with open(path, "rb") as f:
        size, pairs = struct.unpack("<II", f.read(8))
        dyn = f.read(size)
        diff = array("H")
        diff.frombytes(f.read(2 * size))
    return size, pairs, dyn, diff


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("surveys", nargs="+")
    ap.add_argument("--exclude", default="")
    ap.add_argument("--gap", type=int, default=64)
    ap.add_argument("--min-dynamic", type=int, default=1, help="drop ranges with fewer dynamic bytes")
    args = ap.parse_args()
    data = [load(p) for p in args.surveys]
    size = data[0][0]
    dyn = bytearray(size)
    bad = bytearray(size)
    for s, pairs, d, x in data:
        if s != size:
            sys.exit("surveys of different sizes")
        for i in range(size):
            if d[i]:
                dyn[i] = 1
            if x[i]:
                bad[i] = 1
    excl = bytearray(size)
    for part in args.exclude.split(","):
        if part:
            a, l = (int(v, 0) for v in part.split(":"))
            lo, hi = max(0, a - BASE), min(size, a - BASE + l)
            for i in range(lo, hi):
                excl[i] = 1
    good = [i for i in range(size) if dyn[i] and not bad[i] and not excl[i]]
    ranges = []
    for i in good:
        if ranges and i - ranges[-1][1] <= args.gap:
            ranges[-1][1] = i + 1
        else:
            ranges.append([i, i + 1])
    total = 0
    print(f"# draft from {len(args.surveys)} survey(s); {len(good)} dynamic, never-differing bytes")
    for lo, hi in ranges:
        ndyn = sum(1 for i in range(lo, hi) if dyn[i] and not bad[i])
        if ndyn < args.min_dynamic:
            continue
        lo16, hi16 = lo & ~15, (hi + 15) & ~15
        total += hi16 - lo16
        print(f"range 0x{BASE + lo16:06x} 0x{hi16 - lo16:x}   # {ndyn} dynamic bytes")
        m = None
        for i in range(lo16, hi16):
            if bad[i] and not excl[i]:
                if m and i == m[1]:
                    m[1] = i + 1
                else:
                    if m:
                        print(f"mask 0x{BASE + m[0]:06x} 0x{m[1] - m[0]:x}")
                    m = [i, i + 1]
        if m:
            print(f"mask 0x{BASE + m[0]:06x} 0x{m[1] - m[0]:x}")
    print(f"# total hashed: {total} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
