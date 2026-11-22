"""Pair the memory dumps of a recording and its playback and classify the differences.

Both runs must use the same dump schedule (gen_match_script.py --emit-playback), so the
k-th dump of each run is taken at the same battle frame. For every 16-bit field that
ever differs, the report gives the player and offset (P1/P2 structures at 0x7bfeec,
0x29c0 bytes each), how many paired dumps differ, the first battle-dump index where it
differs, and the playback-minus-recording deltas:
  - one constant delta: the value is shifted, e.g. an ID allocated in a different order;
  - several deltas: the values really differ.

Usage: python3 analyze_dumps.py recording_dir playback_dir [--base 0x7bfeec] [--stride 0x29c0]
"""
import argparse
import glob
import os
import struct


def dumps(folder, addr):
    files = sorted(glob.glob(os.path.join(folder, "mem_*_%08x.bin" % addr)))
    return [(int(os.path.basename(f).split("_")[1]), open(f, "rb").read()) for f in files]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("recording")
    ap.add_argument("playback")
    ap.add_argument("--base", default="0x7bfeec")
    ap.add_argument("--stride", default="0x29c0")
    ap.add_argument("--schedule", default="0,1,10,20", help="battle frames of the first dumps, for labels")
    args = ap.parse_args()
    base, stride = int(args.base, 0), int(args.stride, 0)
    ra, pb = dumps(args.recording, base), dumps(args.playback, base)
    n = min(len(ra), len(pb))
    print(f"recording: {len(ra)} dumps, playback: {len(pb)} dumps, pairing the first {n}")
    if not n:
        return 2
    size = min(len(ra[0][1]), len(pb[0][1])) // 2 * 2
    fields = {}
    pairs_identical = 0
    for k in range(n):
        a, b = ra[k][1], pb[k][1]
        if a[:size] == b[:size]:
            pairs_identical += 1
            continue
        for off in range(0, size, 2):
            x, y = struct.unpack_from("<H", a, off)[0], struct.unpack_from("<H", b, off)[0]
            if x != y:
                f = fields.setdefault(off, {"count": 0, "first": k, "deltas": {}, "sample": (x, y)})
                f["count"] += 1
                d = (y - x) & 0xFFFF
                f["deltas"][d] = f["deltas"].get(d, 0) + 1
    print(f"identical dump pairs: {pairs_identical} of {n}")
    print(f"16-bit fields that ever differ: {len(fields)}")
    print("  field                     differs   first   deltas (playback - recording)")
    for off in sorted(fields):
        f = fields[off]
        player, rel = divmod(off, stride)
        deltas = sorted(f["deltas"].items(), key=lambda kv: -kv[1])
        shown = ", ".join(f"0x{d:x}x{c}" for d, c in deltas[:4]) + (" ..." if len(deltas) > 4 else "")
        kind = "constant" if len(deltas) == 1 else f"{len(deltas)} deltas"
        print(f"  0x{base + off:06x} P{player + 1} +0x{rel:04x}   {f['count']:4d}/{n}   #{f['first']:<4d}  {kind:10s} {shown}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
