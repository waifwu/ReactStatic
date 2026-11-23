"""Classify every hashed piece of two runs of the same replay (page-level state survey).

Input: two frames.log files hashed with the same MBPROBE_HASH_RANGES pieces, typically
all of .data in 4 KB pages (MBPROBE_HASH_RANGES=0x476000:0x5e841c:0x1000), from a
recording and its playback or from two playbacks.

1. The runs are aligned frame for frame on reference pieces that are known to be
   deterministic (by default the pages holding the masked P1/P2 structures), with the
   same segment walk as compare_hashes.py --segments. Only battle frames (scene 1) are
   used unless --scenes says otherwise.
2. Every piece is then compared on the aligned frame pairs and classified:
     static     one value on every battle frame of both runs (no evidence either way)
     match      changes during battle, and equal on every aligned pair
     mostly     changes, equal on >= 99 % of aligned pairs (first mismatches listed)
     differs    equal on fewer than 99 % of pairs
   plus how many distinct values it took in run A (a page that changes on every frame
   and matches is strong evidence; one that changes twice is weak).

Output: one line per non-static piece, then a summary; --tsv writes a machine-readable
table for further merging (classify_merge in stateset tooling).

Usage: python3 classify_pieces.py A/frames.log B/frames.log [--ref 0x7bf000,0x7c0000,...]
                                  [--scenes 1] [--tsv out.tsv]
"""
import argparse
import gzip
import sys
from array import array


def load(path, scenes):
    pieces, lead, scene_col = None, 5, None
    frames, cols = [], None
    with (gzip.open(path, "rt") if path.endswith(".gz") else open(path)) as f:
        for line in f:
            if line.startswith("# pieces:"):
                pieces = [int(x, 16) for x in line.split()[2:]]
                cols = [array("Q") for _ in pieces]
                continue
            if line.startswith("# frame"):
                names = []
                for tok in line[1:].split():
                    if tok.startswith("["):
                        break
                    names.append(tok)
                lead = len(names)
                scene_col = names.index("scene") if "scene" in names else None
                continue
            if line[0] == "#":
                continue
            parts = line.split()
            if len(parts) <= lead:
                continue
            if scenes is not None and (scene_col is None or int(parts[scene_col]) not in scenes):
                continue
            frames.append(int(parts[0]))
            for c, h in enumerate(parts[lead:lead + len(pieces)]):
                cols[c].append(int(h, 16))
    return frames, pieces, cols


def segments(fa, fb, keya, keyb, confirm=30):
    """Same walk as compare_hashes.compare_segments: returns {A row index: B row index}."""
    rb = {}
    for j, f in enumerate(fb):
        rb[f] = j
    bykey = {}
    for j, key in enumerate(keyb):
        bykey.setdefault(key, []).append(j)

    def ok(i, off):
        j = rb.get(fa[i] - off)
        return j is not None and keya[i] == keyb[j]

    pairs, off, i, segs, unmatched, open_seg = {}, None, 0, [], 0, False
    while i < len(fa):
        if off is not None and ok(i, off):
            pairs[i] = rb[fa[i] - off]
            if open_seg:
                segs[-1][1] = fa[i]
            else:
                segs.append([fa[i], fa[i], off])
                open_seg = True
            i += 1
            continue
        found = None
        cands = sorted({fa[i] - fb[j] for j in bykey.get(keya[i], ())}, key=lambda o: abs(o - (off or 0)))
        for cand in cands:
            if all(ok(k, cand) for k in range(i, min(i + confirm, len(fa)))):
                found = cand
                break
        if found is None:
            unmatched += 1
            open_seg = False
            i += 1
            continue
        off = found
        open_seg = True
        segs.append([fa[i], fa[i], off])
        pairs[i] = rb[fa[i] - off]
        i += 1
    return pairs, segs, unmatched


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--ref", default="", help="comma-separated start addresses of the reference pieces "
                    "(default: the pieces overlapping the P1/P2 structures 0x7bfeec..0x7c526c)")
    ap.add_argument("--scenes", default="1")
    ap.add_argument("--tsv", default="")
    ap.add_argument("--all", action="store_true", help="also list static pieces")
    ap.add_argument("--by-index", action="store_true",
                    help="pair rows by index from the first battle frame (control: two different replays)")
    args = ap.parse_args()
    scenes = {int(x) for x in args.scenes.split(",")} if args.scenes else None
    fa, pieces, ca = load(args.a, scenes)
    fb, pieces_b, cb = load(args.b, scenes)
    if pieces != pieces_b:
        sys.exit("the two logs hash different pieces")
    if not fa or not fb:
        sys.exit("no rows")
    if args.ref:
        ref = [pieces.index(int(x, 16)) for x in args.ref.split(",")]
    else:
        ends = [pieces[i + 1] if i + 1 < len(pieces) else pieces[i] + 0x1000 for i in range(len(pieces))]
        ref = [i for i, p in enumerate(pieces) if p < 0x7c526c and ends[i] > 0x7bfeec]
    keya = [tuple(ca[c][i] for c in ref) for i in range(len(fa))]
    keyb = [tuple(cb[c][j] for c in ref) for j in range(len(fb))]
    if args.by_index:
        # control mode for two different replays: pair rows by their index from the
        # first battle frame, without any search for an alignment
        pairs = {i: i for i in range(min(len(fa), len(fb)))}
        segs, unmatched = [[fa[0], fa[len(pairs) - 1], fa[0] - fb[0]]], len(fa) - len(pairs)
    else:
        pairs, segs, unmatched = segments(fa, fb, keya, keyb)
    print(f"A {len(fa)} rows, B {len(fb)} rows; reference pieces: " + ", ".join(f"0x{pieces[c]:06x}" for c in ref))
    print(f"alignment: {len(pairs)} of {len(fa)} A rows paired in {len(segs)} segment(s), {unmatched} unmatched")
    for s, e, o in segs:
        print(f"  A frames {s}..{e} = B frames {s - o}..{e - o} (offset {o})")
    rows = []
    counts = {}
    for c, p in enumerate(pieces):
        va, vb = ca[c], cb[c]
        distinct_a = len(set(va))
        static = distinct_a == 1 and len(set(vb)) == 1 and va[0] == vb[0]
        bad = [i for i, j in pairs.items() if va[i] != vb[j]]
        n = max(1, len(pairs))
        share = 100.0 * (len(pairs) - len(bad)) / n
        if static:
            cls = "static"
        elif not bad:
            cls = "match"
        elif share >= 99.0:
            cls = "mostly"
        else:
            cls = "differs"
        counts[cls] = counts.get(cls, 0) + 1
        first = fa[min(bad)] if bad else None
        rows.append((p, cls, distinct_a, len(set(vb)), share, first, len(bad)))
    print("piece      class    distinct(A/B)  equal%   first differing A frame (count)")
    for p, cls, da, db, share, first, nbad in rows:
        if cls == "static" and not args.all:
            continue
        where = f"{first} ({nbad})" if first is not None else "-"
        print(f"0x{p:06x}  {cls:8s} {da:6d}/{db:<6d}  {share:6.2f}   {where}")
    print("summary: " + ", ".join(f"{k} {v}" for k, v in sorted(counts.items())))
    if args.tsv:
        with open(args.tsv, "w") as f:
            f.write("piece\tclass\tdistinct_a\tdistinct_b\tequal_pct\tfirst_bad\tn_bad\n")
            for p, cls, da, db, share, first, nbad in rows:
                f.write(f"0x{p:06x}\t{cls}\t{da}\t{db}\t{share:.3f}\t{first if first is not None else ''}\t{nbad}\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
