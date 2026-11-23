"""Byte-level survey of paired whole-.data dumps from two runs of the same replay.

Each run folder holds mem_<frame>_00476000.bin dumps (dumpmem 0x476000 0x5e841c). Dumps are
paired by battle-frame index: dump k of run A with the dump of run B taken at the same
battle frame, where a battle frame is counted from the first dump (battle frame 0, the
frame the scene byte became 1). --map-b gives B's battle frame for A's when the runs are
offset (e.g. 44:+2,2111:+97 = from A's battle frame 44 on add 2, from 2111 on add 97).

A pair is used only if both dumps hold the same game moment: the P1/P2 structures
(0x7bfeec, 2 x 0x29c0) must be byte-identical outside the allocated-ID masks. Pairs that
fail are listed and skipped.

For every byte of .data the survey records:
  dynamic  the byte took more than one value over run A's dumps
  differs  number of usable pairs where A and B disagree
and prints merged ranges of differing bytes (with a constant-delta test on 16/32-bit
fields: one delta in every differing pair suggests an allocated ID or pointer) and the
nearest named symbol from the Ghidra export (DAT_xxxxxxxx references in all_ft.c).

--by-tick pairs dumps by game moment instead: the (round index, replay tick) of each dump
frame is read from the run's frames.log watch columns w88babc and wa47354 (MBPROBE_WATCH),
and dumps with equal (round, tick > 0) are paired. Use it whenever stalls may have changed
the length of the wall-clock-driven intro fades (FUN_00437250), e.g. with many dumps.

--save FILE writes the per-byte result (two arrays: dynamic flags and differing-pair
counts, plus the number of pairs) as JSON-free binary for tools/build_stateset.py.

Usage: python3 survey_dumps.py RUN_A RUN_B [--map-b 44:+2,...] [--symbols all_ft.c] [--save out.bin]
"""
import argparse
import glob
import os
import re
import struct
import sys
from array import array

BASE = 0x476000
SIZE = 0x5e841c
P_START, P_LEN = 0x7bfeec, 2 * 0x29c0
ID_MASKS = [(0x7c009e, 2), (0x7c01a2, 0x2a), (0x7c2a5e, 2), (0x7c2b62, 0x2a)]


def dumps(folder):
    files = sorted(glob.glob(os.path.join(folder, "mem_*_%08x.bin" % BASE)))
    out = []
    for f in files:
        if os.path.getsize(f) != SIZE:
            continue
        out.append(int(os.path.basename(f).split("_")[1]))
    return out


def load(folder, frame):
    with open(os.path.join(folder, "mem_%06d_%08x.bin" % (frame, BASE)), "rb") as f:
        return f.read()


def players_masked(d):
    p = bytearray(d[P_START - BASE:P_START - BASE + P_LEN])
    for a, n in ID_MASKS:
        o = a - P_START
        p[o:o + n] = bytes(n)
    return bytes(p)


def parse_map(text):
    steps = []
    for part in (text or "").split(","):
        if part:
            at, add = part.split(":")
            steps.append((int(at), int(add)))
    return sorted(steps)


def b_frame(a_rel, steps):
    add = 0
    for at, d in steps:
        if a_rel >= at:
            add = d
    return a_rel + add


def ticks(folder):
    """frame -> (round index, replay tick) from frames.log watch columns."""
    out, cols = {}, None
    with open(os.path.join(folder, "frames.log")) as f:
        for line in f:
            if line.startswith("# frame"):
                names = line[1:].split()
                if "w88babc" in names and "wa47354" in names:
                    cols = (names.index("w88babc"), names.index("wa47354"))
                continue
            if line[0] == "#" or not cols:
                continue
            p = line.split()
            out[int(p[0])] = (int(p[cols[1]]), int(p[cols[0]]))
    return out


def symbols(path):
    if not path or not os.path.exists(path):
        return []
    found = set()
    pat = re.compile(r"DAT_00([0-9a-f]{6})")
    with open(path, errors="replace") as f:
        for line in f:
            for m in pat.finditer(line):
                a = int(m.group(1), 16)
                if BASE <= a < BASE + SIZE:
                    found.add(a)
    return sorted(found)


def nearest(syms, addr):
    import bisect
    i = bisect.bisect_right(syms, addr) - 1
    if i < 0:
        return "-"
    s = syms[i]
    return f"DAT_{s:08x}" + (f"+0x{addr - s:x}" if addr != s else "")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--map-b", default="")
    ap.add_argument("--symbols", default="")
    ap.add_argument("--save", default="")
    ap.add_argument("--by-tick", action="store_true", help="pair dumps by (round, replay tick) from frames.log")
    ap.add_argument("--gap", type=int, default=8, help="merge differing bytes closer than this")
    ap.add_argument("--max-ranges", type=int, default=400)
    args = ap.parse_args()
    fa, fb = dumps(args.a), dumps(args.b)
    if not fa or not fb:
        sys.exit("no whole-.data dumps")
    a0, b0 = fa[0], fb[0]
    steps = parse_map(args.map_b)
    setb = set(fb)
    pairs, skipped = [], []
    if args.by_tick:
        ta, tb = ticks(args.a), ticks(args.b)
        byt = {}
        for g in fb:
            if g in tb and tb[g][1] > 0:
                byt.setdefault(tb[g], g)
        for f in fa:
            if f in ta and ta[f] in byt:
                pairs.append((f, byt[ta[f]]))
        a0, b0 = 0, 0
    else:
      for f in fa:
        rel = f - a0
        g = b0 + b_frame(rel, steps)
        if g in setb:
            pairs.append((f, g))
    print(f"A: {len(fa)} dumps (battle frame 0 = {a0}), B: {len(fb)} dumps (battle frame 0 = {b0}); "
          f"{len(pairs)} candidate pairs")
    dyn = bytearray(SIZE)
    diff = array("H", bytes(2 * SIZE))
    first_a = None
    deltas16 = {}
    used = 0
    for f, g in pairs:
        da, db = load(args.a, f), load(args.b, g)
        if players_masked(da) != players_masked(db):
            skipped.append((f - a0, g - b0))
            continue
        used += 1
        if first_a is None:
            first_a = da
        else:
            # dynamic: differs from run A's first usable dump
            x = int.from_bytes(first_a, "little") ^ int.from_bytes(da, "little")
            if x:
                xb = x.to_bytes(SIZE, "little")
                for m in re.finditer(rb"[^\x00]+", xb):
                    for i in range(m.start(), m.end()):
                        dyn[i] = 1
        x = int.from_bytes(da, "little") ^ int.from_bytes(db, "little")
        if x:
            xb = x.to_bytes(SIZE, "little")
            for m in re.finditer(rb"[^\x00]+", xb):
                for i in range(m.start(), m.end()):
                    diff[i] += 1
                # constant-delta bookkeeping per aligned 16-bit word
                for w in range(m.start() & ~1, m.end(), 2):
                    va = struct.unpack_from("<H", da, w)[0]
                    vb = struct.unpack_from("<H", db, w)[0]
                    if va != vb:
                        deltas16.setdefault(w, set()).add((vb - va) & 0xFFFF)
    print(f"usable pairs (players identical outside the ID masks): {used}; skipped: {len(skipped)}"
          + (" " + ", ".join(f"A+{x}/B+{y}" for x, y in skipped[:10]) if skipped else ""))
    syms = symbols(args.symbols)
    ranges = []
    i = 0
    while i < SIZE:
        if diff[i]:
            j = i
            last = i
            while j < SIZE and j - last <= args.gap:
                if diff[j]:
                    last = j
                j += 1
            ranges.append((i, last + 1))
            i = last + 1
        else:
            i += 1
    print(f"differing bytes: {sum(1 for v in diff if v)} in {len(ranges)} range(s) (gap {args.gap}); "
          f"dynamic bytes in A: {sum(dyn)}")
    print("start      len    pairs-differing  delta16        dynamic  symbol")
    for s, e in ranges[:args.max_ranges]:
        mx = max(diff[s:e])
        ds = set()
        for w in range(s & ~1, e, 2):
            ds |= deltas16.get(w, set())
        dkind = ("1 delta" if len(ds) == 1 else f"{len(ds)} deltas") if ds else "-"
        dn = sum(dyn[s:e])
        print(f"0x{BASE + s:06x}  {e - s:5d}  {mx:3d}/{used:<3d}          {dkind:13s}  {dn:5d}    {nearest(syms, BASE + s)}")
    if len(ranges) > args.max_ranges:
        print(f"... {len(ranges) - args.max_ranges} more ranges")
    if args.save:
        with open(args.save, "wb") as f:
            f.write(struct.pack("<II", SIZE, used))
            f.write(bytes(dyn))
            f.write(diff.tobytes())
        print("saved", args.save)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
