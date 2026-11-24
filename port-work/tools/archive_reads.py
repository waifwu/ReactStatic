#!/usr/bin/env python3
"""Which parts of the game files a run reads.

Input: one or more file-access traces from the recompiled build (MBR_FILE_TRACE=path, see
recompiler/runtime/hle_kernel32.c). Each read or file-mapping view of a .p archive is mapped
onto the archive's decoded table, so the report says, per archive, which entries were read.
Several traces are merged, so the report covers every scenario given.

  archive_reads.py                                  static: what each archive can ever serve
  archive_reads.py TRACE [TRACE...]                 plus what the runs read
  archive_reads.py --list data01.p TRACE...         plus every entry of data01.p read
  archive_reads.py --unread data02.p TRACE...       plus every reachable entry never read
  archive_reads.py --shadow                         base-game entry names that ReACT archives
                                                    also contain
  archive_reads.py --json OUT.json TRACE...         machine-readable result

"Reachable" follows the game's lookup order (see MAIN_ORDER below): an entry is reachable
unless an archive searched before it holds the same name. A read outside the reachable set
is printed as OUTSIDE; it would mean the lookup model is wrong.

--game and --base name the ReACT and base-game folders (default: the Phase 0 prefix).
Archive names come from the game data: keep any output in local folders, never commit it.
"""
import argparse
import bisect
import collections
import json
import os
import struct
import sys

K = 0xE3DF59AC
HERE = os.path.dirname(os.path.abspath(__file__))
GAMES = os.path.join(HERE, '..', 'prefix', 'drive_c', 'Games')
BASE_ARCHIVES = ['data00.p', 'data01.p', 'data02.p', 'data03.p']
REACT_ARCHIVES = ['10.p', '00ft.p', '07.p', '00.p', '01.p', '02.p', '03.p', '04.p', '05.p', '06.p']


def list_p(path):
    """Entries of a .p archive as (name, offset, size), in table order (Appendix B)."""
    with open(path, 'rb') as f:
        hdr = f.read(8)
        count = struct.unpack_from('<I', hdr, 4)[0] ^ K
        tbl = f.read(count * 0x44)
    out = []
    for i in range(count):
        e = tbl[i * 0x44:(i + 1) * 0x44]
        name = bytes(b ^ ((i * j * 3 + 0x3D) & 0xFF) for j, b in enumerate(e[:0x3B])).split(b'\0')[0]
        out.append((name.decode('cp932', 'replace'), struct.unpack_from('<I', e, 0x3C)[0],
                    struct.unpack_from('<I', e, 0x40)[0] ^ K))
    return out, 8 + count * 0x44


class Archive:
    def __init__(self, name, path, group):
        self.name, self.path, self.group = name, path, group
        self.size = os.path.getsize(path)
        self.entries, self.table_end = list_p(path)
        order = sorted(range(len(self.entries)), key=lambda i: self.entries[i][1])
        self.starts = [self.entries[i][1] for i in order]
        self.order = order
        self.ranges = []        # (start, end) byte ranges read, merged at the end
        self.opens = 0

    def entries_in(self, start, end):
        """Indices of entries overlapping [start, end)."""
        k = max(bisect.bisect_right(self.starts, start) - 1, 0)
        hit = []
        while k < len(self.order):
            i = self.order[k]
            _, off, size = self.entries[i]
            if off >= end:
                break
            if off + size > start and size > 0:
                hit.append(i)
            k += 1
        return hit


def merged(ranges):
    out = []
    for s, e in sorted(ranges):
        if out and s <= out[-1][1]:
            out[-1][1] = max(out[-1][1], e)
        else:
            out.append([s, e])
    return out


def load_archives(game, base):
    arcs = {}
    for n in BASE_ARCHIVES:
        p = os.path.join(base, n)
        if os.path.exists(p):
            arcs[n] = Archive(n, p, 'base')
    for n in REACT_ARCHIVES:
        p = os.path.join(game, n)
        if os.path.exists(p):
            arcs[n] = Archive(n, p, 'react')
    return arcs


def key_of(guest_path):
    return guest_path.replace('/', '\\').split('\\')[-1].lower()


def read_traces(paths, arcs):
    other = collections.defaultdict(lambda: collections.Counter())  # non-archive files: kind -> count
    frames = {}
    for tp in paths:
        last = 0
        with open(tp, encoding='latin-1') as f:
            for line in f:
                parts = line.rstrip('\n').split('\t')
                if len(parts) < 4:
                    continue
                frame, kind, gpath = int(parts[0]), parts[1], parts[2]
                last = max(last, frame)
                k = key_of(gpath)
                a = arcs.get(k)
                if kind in ('read', 'view'):
                    off, n = int(parts[3]), int(parts[4])
                    if a is not None:
                        if n and kind == 'view':
                            # MapViewOfFile offsets are multiples of 64 KB, so a view of one
                            # entry (a BGM track, FUN_0041a1a0) starts up to 64 KB early, in the
                            # previous entry. Credit the entry holding the view's last byte.
                            hit = a.entries_in(off + n - 1, off + n)
                            start = max(off, a.entries[hit[0]][1]) if hit else off
                            a.ranges.append((start, off + n))
                        elif n:
                            a.ranges.append((off, off + n))
                    else:
                        other[gpath.lower()][kind + '_bytes'] += n
                elif kind == 'open':
                    if a is not None and parts[4] == 'ok':
                        a.opens += 1
                    elif a is None:
                        other[gpath.lower()]['open_' + parts[4].split('=')[0]] += 1
                elif kind == 'attr':
                    other[gpath.lower()]['attr_' + parts[3]] += 1
                elif kind == 'find':
                    other[gpath.lower()]['find'] += 1
        frames[tp] = last
    return other, frames


def analyse(a):
    rs = merged(a.ranges)
    read_bytes = sum(e - s for s, e in rs)
    touched = set()
    for s, e in rs:
        touched.update(a.entries_in(max(s, a.table_end), e) if e > a.table_end else [])
    table_read = any(s < a.table_end for s, _ in rs)
    return rs, read_bytes, touched, table_read


# The game's two archive tables and the order it searches them (FUN_0043db20 registers them):
#  - the general table at 0x9e1418, 15 slots of 0x11c bytes, searched from slot 0 up by
#    FUN_00407800, FUN_00438ca0 and FUN_00438cd0; the first slot holding the name wins.
#    Slots: 1 00ft.p, 2 07.p, 3-9 00.p-06.p, 11 data02.p, 12 data01.p (0, 10, 13, 14 unused);
#  - the BGM table at 0x7bf138, 5 slots, searched only by FUN_00453c20 for ".\bgm\%02d.mp3":
#    slot 2 10.p, slot 4 data00.p.
# FUN_0042da10 compares the request's last path component with the entry name, ignoring case.
# data03.p and MBOP.mpg are only checked with GetFileAttributesA (FUN_00445e20), never opened
# as archives.
MAIN_ORDER = ['00ft.p', '07.p', '00.p', '01.p', '02.p', '03.p', '04.p', '05.p', '06.p', 'data02.p', 'data01.p']
BGM_ORDER = ['10.p', 'data00.p']


def reachable(arcs):
    """Per archive, the set of entry indices a lookup can ever return."""
    out = {n: set() for n in arcs}
    for order, ok in ((MAIN_ORDER, lambda k: True),
                      (BGM_ORDER, lambda k: len(k) >= 6 and k[:-4].isdigit() and k.endswith('.MP3'))):
        seen = set()
        for n in order:
            a = arcs.get(n)
            if not a:
                continue
            for i, (nm, _, _) in enumerate(a.entries):
                k = nm.upper()
                if ok(k) and k not in seen:
                    out[n].add(i)
            # A zero-size entry does not hide later ones in the general table: FUN_00407800,
            # FUN_00438ca0 and FUN_00438cd0 go on searching when the size or bytes read is 0.
            # (None of the 14 archives has one; this keeps the model faithful.)
            seen.update(nm.upper() for nm, _, size in a.entries if size or order is BGM_ORDER)
    return out


def shadow_report(arcs):
    where = collections.defaultdict(list)
    for a in arcs.values():
        for nm, _, _ in a.entries:
            where[nm.lower()].append(a.name)
    for n in BASE_ARCHIVES:
        a = arcs.get(n)
        if not a:
            continue
        tot = sum(s for _, _, s in a.entries)
        sh = [(nm, s) for nm, _, s in a.entries if len(where[nm.lower()]) > 1]
        print(f'{n}: {len(a.entries)} entries, {tot:,} B; '
              f'{len(sh)} names ({sum(s for _, s in sh):,} B) also in a ReACT archive')
        c = collections.Counter(tuple(x for x in where[nm.lower()] if x != n) for nm, _ in sh)
        for others, cnt in c.most_common():
            print(f'    {cnt:5} also in {", ".join(others)}')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('traces', nargs='*')
    ap.add_argument('--game', default=os.path.join(GAMES, 'MeltyBloodReACT'))
    ap.add_argument('--base', default=os.path.join(GAMES, 'MeltyBlood'))
    ap.add_argument('--list', action='append', default=[], metavar='ARCHIVE', help='list entries read')
    ap.add_argument('--unread', action='append', default=[], metavar='ARCHIVE',
                    help='list reachable entries never read')
    ap.add_argument('--shadow', action='store_true', help='static name overlap, base game vs ReACT')
    ap.add_argument('--json', metavar='OUT')
    args = ap.parse_args()
    arcs = load_archives(args.game, args.base)
    reach = reachable(arcs)
    if args.shadow:
        shadow_report(arcs)
        print()
    other, frames = read_traces(args.traces, arcs)
    if args.traces:
        print(f'{len(args.traces)} trace(s); latest file access at frame {max(frames.values()):,}')
    print(f'{"archive":9} {"group":5} {"size":>13} {"reachable entries":>18} {"reachable bytes":>15}'
          + (f' {"read entries":>12} {"read bytes":>13} {"outside":>7}' if args.traces else ''))
    result = {'traces': {os.path.basename(t): f for t, f in frames.items()}, 'archives': {}}
    tot = collections.Counter()
    for n in BASE_ARCHIVES + REACT_ARCHIVES:
        a = arcs.get(n)
        if not a:
            continue
        rs, rb, touched, table_read = analyse(a)
        rbytes = sum(a.entries[i][2] for i in reach[n])
        need = sum(a.entries[i][2] for i in touched)
        outside = touched - reach[n]
        tot['size'] += a.size
        tot['reach'] += rbytes
        tot['need'] += need
        tot['outside'] += len(outside)
        line = f'{n:9} {a.group:5} {a.size:13,} {len(reach[n]):8}/{len(a.entries):<9} {rbytes:15,}'
        if args.traces:
            line += f' {len(touched):12} {need:13,} {len(outside):7}'
        print(line)
        result['archives'][n] = {
            'group': a.group, 'size': a.size, 'opens': a.opens, 'bytes_read': rb, 'table_read': table_read,
            'entries': len(a.entries), 'reachable': sorted(a.entries[i][0] for i in reach[n]),
            'reachable_bytes': rbytes, 'entries_read': sorted(a.entries[i][0] for i in touched),
            'entry_bytes_read': need, 'read_outside_reachable': sorted(a.entries[i][0] for i in outside)}
        for i in sorted(range(len(a.entries)), key=lambda i: a.entries[i][1]):
            nm, off, size = a.entries[i]
            if (i in touched and n in args.list) or (i in reach[n] and i not in touched and n in args.unread) \
                    or i in outside:
                tag = 'OUTSIDE' if i in outside else 'read' if i in touched else 'unread'
                print(f'    {tag:7} {off:#011x} {size:11,} {nm}')
    line = f'{"total":9} {"":5} {tot["size"]:13,} {"":18} {tot["reach"]:15,}'
    if args.traces:
        line += f' {"":12} {tot["need"]:13,} {tot["outside"]:7}'
    print(line)
    if other:
        print('other files:')
        replay = collections.Counter()
        for p, c in sorted(other.items()):
            if p.startswith('.\\replay\\'):
                replay.update(c)
                replay['paths'] += 1
                continue
            print(f'    {p}: ' + ', '.join(f'{k} {v:,}' for k, v in sorted(c.items())))
        if replay:
            print('    .\\replay\\* (all slots): ' + ', '.join(f'{k} {v:,}' for k, v in sorted(replay.items())))
    result['other'] = {p: dict(c) for p, c in other.items()}
    if args.json:
        with open(args.json, 'w') as f:
            json.dump(result, f, indent=1, ensure_ascii=False)


if __name__ == '__main__':
    sys.exit(main())
