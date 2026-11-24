#!/usr/bin/env python3
"""Row-for-row comparison of two frames.log files from the same script and clock.

compare_hashes.py aligns runs that reach a scene at different frames. This is the
stricter check for two builds of the port (native and wasm) run with the same input
script, MBR_EPOCH and files: every frame must agree in every column except the
elapsed milliseconds (column 2, wall time).

  frames_equal.py A/frames.log B/frames.log

Prints the number of frames compared and matching, the first differing frame with the
names of the columns that differ, and per-column mismatch counts. Exit status 0 only
when every frame matches and both logs have the same number of frames.
"""
import sys


def load(path):
    header, pieces, rows = [], [], []
    with open(path) as f:
        for line in f:
            if line.startswith('# pieces:'):
                pieces = line.split()[2:]
            elif line.startswith('#'):
                header = line[1:].split()
            elif line.strip():
                rows.append(line.split())
    return header, pieces, rows


def column_names(header, pieces, width):
    fixed = []
    for h in header:
        if h.startswith('['):
            break
        fixed.append(h)
    names = fixed + ['hash ' + p for p in pieces]
    return names + ['col%d' % i for i in range(len(names), width)]


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    ha, pa, a = load(sys.argv[1])
    hb, pb, b = load(sys.argv[2])
    if pa != pb:
        print('note: the two logs hash different pieces (%d vs %d)' % (len(pa), len(pb)))
    n = min(len(a), len(b))
    width = max((len(r) for r in a[:n] + b[:n]), default=0)
    names = column_names(ha, pa, width)
    same = 0
    first = None
    per_col = {}
    hashed = hashed_same = 0
    nfixed = len(names) - len(pa)
    for i in range(n):
        ra, rb = a[i], b[i]
        diff = [k for k in range(max(len(ra), len(rb)))
                if k != 1 and (k >= len(ra) or k >= len(rb) or ra[k] != rb[k])]
        if len(ra) > nfixed or len(rb) > nfixed:
            hashed += 1
            hashed_same += not diff
        if not diff:
            same += 1
            continue
        if first is None:
            first = (ra[0], rb[0], diff)
        for k in diff:
            per_col[k] = per_col.get(k, 0) + 1
    print('frames: %d in A, %d in B; compared %d' % (len(a), len(b), n))
    print('identical rows (all columns but elapsed_ms): %d of %d' % (same, n))
    print('rows with state hashes: %d, identical: %d' % (hashed, hashed_same))
    if first:
        fa, fb, diff = first
        print('first difference at row frame A=%s B=%s in: %s' % (fa, fb, ', '.join(names[k] if k < len(names) else 'col%d' % k for k in diff[:12])))
        for k in sorted(per_col, key=lambda k: -per_col[k])[:20]:
            print('  %-24s differs on %d rows' % (names[k] if k < len(names) else 'col%d' % k, per_col[k]))
    ok = same == n and len(a) == len(b)
    print('RESULT: %s' % ('identical' if ok else 'DIFFERENT'))
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
