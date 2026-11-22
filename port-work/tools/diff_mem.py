"""Byte-diff two probe memory dumps (mem_<frame>_<addr>.bin from the `dumpmem` action).

Prints the differing byte ranges, with offsets relative to the dump start and, when the
dump covers the player structures (0x7bfeec, 0x29c0 bytes each), the player number and
offset inside that player's structure.

Usage: python3 diff_mem.py a.bin b.bin [--base 0x7bfeec] [--stride 0x29c0]
"""
import argparse


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--base", default="0x7bfeec")
    ap.add_argument("--stride", default="0x29c0")
    ap.add_argument("--gap", type=int, default=4, help="merge differing bytes closer than this")
    args = ap.parse_args()
    base, stride = int(args.base, 0), int(args.stride, 0)
    a, b = open(args.a, "rb").read(), open(args.b, "rb").read()
    n = min(len(a), len(b))
    diffs = [i for i in range(n) if a[i] != b[i]]
    print(f"{n} bytes compared, {len(diffs)} differ ({100.0 * len(diffs) / max(1, n):.2f} %)")
    ranges = []
    for i in diffs:
        if ranges and i - ranges[-1][1] <= args.gap:
            ranges[-1][1] = i
        else:
            ranges.append([i, i])
    for lo, hi in ranges:
        addr = base + lo
        player, off = divmod(lo, stride)
        av = a[lo:hi + 1].hex()
        bv = b[lo:hi + 1].hex()
        if len(av) > 48:
            av, bv = av[:48] + "...", bv[:48] + "..."
        print(f"  0x{addr:06x} (P{player + 1} +0x{off:04x}) len {hi - lo + 1:4d}: {av}  vs  {bv}")


if __name__ == "__main__":
    main()
