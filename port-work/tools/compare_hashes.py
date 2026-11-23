"""Compare two mbprobe frames.log files recorded with MBPROBE_HASH=1 or 2.

Each hashed line is: frame elapsed_ms limiter_mode fpu_cw replay_mode h0 .. hN. The
'# pieces:' header gives each hash's start address (MBPROBE_HASH_RANGES); without it,
hN is the Nth 256 KB chunk of .data from 0x476000.

The two runs may reach playback after a different number of frames (menu timing,
background loading), so the hashed rows are aligned first: the offset (within +-300
frames) with the most matching individual hashes wins, smallest shift on ties. The report
then gives, per piece, the share of aligned frames that match and the first frame where
they differ. Pieces that never match are usually volatile memory (timers, the FPS counter,
pointers) to exclude; pieces that match and then start differing mark a real divergence.

Usage: python3 compare_hashes.py run_a/frames.log run_b/frames.log
       python3 compare_hashes.py --states 0,1 [--scenes 1] run_a/frames.log run_b/frames.log
"""
import gzip
import sys

DATA_START = 0x476000
CHUNK = 0x40000


SCENES = None  # set of scene numbers to keep (--scenes); None keeps every hashed row


def load(path):
    """Rows of (frame, hashes) plus the start address of each hashed piece, taken from the
    '# pieces:' header when present (otherwise 256 KB chunks of .data are assumed).
    The first header line names the leading columns; logs from newer probes have a
    'scene' column (byte 0x7cae0c) before the hashes, older ones don't."""
    rows = []
    pieces = None
    lead, scene_col = 5, None
    with (gzip.open(path, "rt") if path.endswith(".gz") else open(path)) as f:
        for line in f:
            if line.startswith("# pieces:"):
                pieces = [int(x, 16) for x in line.split()[2:]] or None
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
            if line.startswith("#"):
                continue
            parts = line.split()
            if len(parts) > lead:
                if SCENES is not None and (scene_col is None or int(parts[scene_col]) not in SCENES):
                    continue
                rows.append((int(parts[0]), tuple(parts[lead:])))
    if rows and not pieces:
        pieces = [DATA_START + c * CHUNK for c in range(len(rows[0][1]))]
    return rows, pieces


def best_offset(a, b, window=600, max_shift=300):
    """Offset k such that a[i] lines up with b[i + k].

    Scored by matching chunk hashes, not whole rows: some chunks (timers, pointers)
    differ on every frame, so whole rows may never match even when the runs agree.
    Ties keep the smallest |k|, so identical-length runs default to 0."""
    ha = [h for _, h in a[:window]]
    hb = [h for _, h in b[:window + max_shift]]
    best = (0, -1)
    for k in sorted(range(-max_shift, max_shift + 1), key=abs):
        score = 0
        for i, h in enumerate(ha):
            j = i + k
            if 0 <= j < len(hb):
                score += sum(1 for x, y in zip(h, hb[j]) if x == y)
        if score > best[1]:
            best = (k, score)
    return best


def main(pa, pb):
    (a, pieces), (b, _) = load(pa), load(pb)
    if not a or not b:
        print("no hashed rows in", pa if not a else pb)
        return 2
    k, score = best_offset(a, b)
    pairs = [(a[i], b[i + k]) for i in range(len(a)) if 0 <= i + k < len(b)]
    print(f"A: {len(a)} hashed rows (frames {a[0][0]}..{a[-1][0]}), B: {len(b)} rows (frames {b[0][0]}..{b[-1][0]})")
    print(f"alignment: A row i = B row i{k:+d} ({score} matching chunk hashes in the first 600 rows)")
    nchunks = len(a[0][1])
    diff_counts = [0] * nchunks
    first_bad = [None] * nchunks
    identical = 0
    for (fa, ha), (fb, hb) in pairs:
        if ha == hb:
            identical += 1
            continue
        for c in range(nchunks):
            if ha[c] != hb[c]:
                diff_counts[c] += 1
                if first_bad[c] is None:
                    first_bad[c] = (fa, fb)
    n = max(1, len(pairs))
    print(f"aligned rows: {len(pairs)}, fully identical rows: {identical} ({100.0 * identical / n:.2f} %)")
    print("per chunk: rows matching, first differing frame (A/B)")
    for c in range(nchunks):
        match = len(pairs) - diff_counts[c]
        where = f"first differs at A {first_bad[c][0]} / B {first_bad[c][1]}" if first_bad[c] else "never differs"
        print(f"  #{c:2d} from 0x{pieces[c]:06x}: {100.0 * match / n:6.2f} %  {where}")
    return 0 if identical == len(pairs) else 1


def pp_only_ranges(path):
    """Ranges tagged [pp] in a state-set file (comment on the range line): state that is
    deterministic between two playbacks but legitimately differs between a recording and
    its playback (e.g. counters that also run during the frames playback inserts)."""
    out = []
    with open(path) as f:
        for line in f:
            body, _, comment = line.partition("#")
            tok = body.split()
            if len(tok) >= 3 and tok[0] == "range" and "[pp]" in comment:
                out.append((int(tok[1], 0), int(tok[2], 0)))
    return out


def collapse(rows, cols):
    """Sequence of distinct states (selected hash columns), with consecutive repeats
    removed, and the frame where each state first appears."""
    seq, frames = [], []
    for frame, h in rows:
        key = tuple(h[c] for c in cols)
        if not seq or seq[-1] != key:
            seq.append(key)
            frames.append(frame)
    return seq, frames


def compare_segments(pa, pb, cols, confirm=30, map_frames=None):
    """Frame-for-frame comparison that tolerates inserted or dropped frames.

    Walks A's frames keeping the current offset (A frame - B frame). While A[f] equals
    B[f - offset] on the chosen pieces, the segment grows. On a mismatch it searches for
    an offset at which the next `confirm` frames all match and starts a new segment
    there; frames where none is found are reported as unmatched. Deterministic runs give
    a few long segments (one per round, separated by loading or transition pauses) and
    unmatched frames only at those pauses."""
    (a, pieces), (b, _) = load(pa), load(pb)
    ra = {f: tuple(h[c] for c in cols) for f, h in a}
    rb = {f: tuple(h[c] for c in cols) for f, h in b}
    fa = sorted(ra)
    if not fa or not rb:
        print("no hashed rows")
        return 2
    bykey = {}
    for g, key in rb.items():
        bykey.setdefault(key, []).append(g)

    def matches(i, off, n):
        return all(fa[k] - off in rb and ra[fa[k]] == rb[fa[k] - off] for k in range(i, min(i + n, len(fa))))

    segments, unmatched = [], []
    off, i, open_seg = None, 0, False
    while i < len(fa):
        f = fa[i]
        if off is not None and f - off in rb and ra[f] == rb[f - off]:
            if open_seg:
                segments[-1][1] = f
            else:
                # matching again at the same offset after unmatched frames: new segment
                segments.append([f, f, off])
                open_seg = True
            i += 1
            continue
        found = None
        # candidate offsets: only those where B has a row equal to A's row f
        cands = sorted({f - g for g in bykey.get(ra[f], ())}, key=lambda o: abs(o - (off if off is not None else 0)))
        for cand in cands:
            if matches(i, cand, confirm):
                found = cand
                break
        if found is None:
            unmatched.append(f)
            open_seg = False
            i += 1
            continue
        off = found
        segments.append([f, f, off])
        open_seg = True
        i += 1
    if map_frames is not None:
        # A battle-relative frames (from A's first row) -> B battle-relative frames, using
        # the offset of the segment that contains them.
        b0 = min(rb)
        out = []
        for rel in map_frames:
            f = fa[0] + rel
            seg = next((sg for sg in segments if sg[0] <= f <= sg[1]), None)
            out.append(f"{rel}:{f - seg[2] - b0}" if seg else f"{rel}:-")
        print("map (A rel:B rel): " + ",".join(out))
    names = ", ".join(f"0x{pieces[c]:06x}" for c in cols)
    matched = len(fa) - len(unmatched)
    print(f"state = pieces {names}; A frames {fa[0]}..{fa[-1]} ({len(fa)} rows)")
    print(f"matched frame for frame: {matched} of {len(fa)} ({100.0 * matched / len(fa):.2f} %) in {len(segments)} segment(s)")
    for s, e, o in segments:
        print(f"  A frames {s}..{e} ({e - s + 1}) = B frames {s - o}..{e - o} (offset {o})")
    if unmatched:
        runs = []
        for f in unmatched:
            if runs and f - runs[-1][1] <= 1:
                runs[-1][1] = f
            else:
                runs.append([f, f])
        print(f"unmatched A frames: {len(unmatched)} in {len(runs)} run(s): "
              + ", ".join(f"{s}..{e}" for s, e in runs[:8]) + (" ..." if len(runs) > 8 else ""))
    return 0


def compare_states(pa, pb, cols):
    """Timing-independent check: loading pauses and transitions only repeat the same state,
    so deterministic runs give identical sequences of distinct states."""
    (a, pieces), (b, _) = load(pa), load(pb)
    sa, fa = collapse(a, cols)
    sb, fb = collapse(b, cols)
    names = ", ".join(f"0x{pieces[c]:06x}" for c in cols)
    print(f"state = pieces {names}")
    print(f"A: {len(a)} frames -> {len(sa)} distinct states; B: {len(b)} frames -> {len(sb)} distinct states")
    n = min(len(sa), len(sb))
    for i in range(n):
        if sa[i] != sb[i]:
            print(f"sequences diverge at state {i}: A frame {fa[i]}, B frame {fb[i]}")
            print(f"  (identical for the first {i} states, A frames {fa[0]}..{fa[i - 1] if i else fa[0]})")
            return 1
    if len(sa) != len(sb):
        print(f"identical for {n} states, then one run has {abs(len(sa) - len(sb))} extra states (ran longer)")
        return 1
    print(f"identical: all {n} distinct states match in order (A frames {fa[0]}..{fa[-1]}, B frames {fb[0]}..{fb[-1]})")
    return 0


if __name__ == "__main__":
    import argparse
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--states", help="compare sequences of distinct states over these piece indexes, e.g. 0,1")
    ap.add_argument("--scenes", help="only use frames whose scene byte (0x7cae0c) is in this list, e.g. 1")
    ap.add_argument("--per-piece", action="store_true",
                    help="run the distinct-state comparison on every piece separately (one line each)")
    ap.add_argument("--stateset", help="state-set file (for --tier)")
    ap.add_argument("--drop", help="with --segments all: also leave out these pieces (start addresses, e.g. 0x789cf0)")
    ap.add_argument("--tier", choices=["pp", "rp"], default="pp",
                    help="with --segments all: rp leaves out ranges tagged [pp] in --stateset "
                         "(use for recording vs playback; pp = every piece, for playback vs playback)")
    ap.add_argument("--map", help="with --segments: comma-separated frames counted from A's first row; "
                    "prints the matching frames counted from B's first row")
    ap.add_argument("--segments", help="frame-for-frame comparison over these piece indexes ('all' = every "
                    "hashed piece), tolerating "
                    "inserted/dropped frames (reports matching segments and their offsets)")
    args = ap.parse_args()
    if args.scenes:
        SCENES = {int(x) for x in args.scenes.split(",")}
    if args.segments:
        mp = [int(x) for x in args.map.split(",")] if args.map else None
        if args.segments == "all":
            pieces = load(args.a)[1] or []
            cols = list(range(len(pieces)))
            if args.tier == "rp":
                if not args.stateset:
                    sys.exit("--tier rp needs --stateset")
                skip = pp_only_ranges(args.stateset)
                dropped = [c for c in cols if any(s <= pieces[c] < s + n for s, n in skip)]
                cols = [c for c in cols if c not in dropped]
                print("tier rp: leaving out [pp] pieces " + ", ".join(f"0x{pieces[c]:06x}" for c in dropped))
            if args.drop:
                drop = {int(x, 16) for x in args.drop.split(",")}
                cols = [c for c in cols if pieces[c] not in drop]
                print("also leaving out (--drop): " + ", ".join(f"0x{x:06x}" for x in sorted(drop)))
        else:
            cols = [int(x) for x in args.segments.split(",")]
        sys.exit(compare_segments(args.a, args.b, cols, map_frames=mp))
    if args.per_piece:
        (ra, pieces), (rb, _) = load(args.a), load(args.b)
        same = 0
        for c in range(len(pieces)):
            sa, fa = collapse(ra, [c])
            sb, fb = collapse(rb, [c])
            i = next((k for k in range(min(len(sa), len(sb))) if sa[k] != sb[k]), None)
            if i is None and len(sa) == len(sb):
                same += 1
                verdict = "identical"
            elif i is None:
                verdict = f"same prefix, lengths {len(sa)} vs {len(sb)}"
            else:
                verdict = f"diverges at state {i} (A frame {fa[i]}, B frame {fb[i]})"
            print(f"  piece #{c:3d} 0x{pieces[c]:06x}: {len(sa):5d} / {len(sb):5d} states, {verdict}")
        print(f"{same} of {len(pieces)} pieces identical")
        sys.exit(0 if same == len(pieces) else 1)
    if args.states:
        sys.exit(compare_states(args.a, args.b, [int(x) for x in args.states.split(",")]))
    sys.exit(main(args.a, args.b))
