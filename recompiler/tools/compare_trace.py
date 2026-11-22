#!/usr/bin/env python3
"""Compare the recompiled build's HLE call log with a Wine +relay trace.

    compare_trace.py WINE_RELAY_LOG HLE_LOG [--until DirectDrawCreateEx] [--out report.txt]

Both logs are reduced to the API calls made *from the game's code* (Wine: `Call ...
ret=XXXXXXXX` with the return address inside the exe's .text; HLE: every `Call` line
except COM methods, which +relay does not log) plus the messages delivered to the
game's window procedure, up to and including the first call of --until. The two
sequences are aligned by call name, then matched calls are compared argument by
argument and by return value.

Wine forwards some kernel32 heap functions to ntdll; names are normalised so that
`ntdll.RtlAllocateHeap` compares equal to `KERNEL32.HeapAlloc`. The report never
copies string arguments from the Wine log (they can contain local environment
variables and paths); it only says whether they differ.
"""
import argparse
import difflib
import re
import sys
from collections import Counter, defaultdict

TEXT_LO, TEXT_HI = 0x401000, 0x473000
# functions without a return value: Wine's EAX after them is whatever was left there
VOID = {'kernel32.getstartupinfoa', 'kernel32.getsysteminfo', 'kernel32.globalmemorystatus',
        'kernel32.getlocaltime', 'kernel32.getsystemtime', 'ole32.couninitialize', 'kernel32.outputdebugstringa',
        'kernel32.sleep', 'kernel32.exitprocess', 'kernel32.setlasterror'}
WINE_ALIASES = {
    'ntdll.rtlallocateheap': 'kernel32.heapalloc', 'ntdll.rtlfreeheap': 'kernel32.heapfree',
    'ntdll.rtlsizeheap': 'kernel32.heapsize', 'ntdll.rtlreallocateheap': 'kernel32.heaprealloc',
    'combase.cocreateinstance': 'ole32.cocreateinstance', 'combase.couninitialize': 'ole32.couninitialize',
    'combase.coinitialize': 'ole32.coinitialize',
}
CALL_RE = re.compile(r'(?:^|:)Call ([A-Za-z0-9_]+)\.([A-Za-z0-9_]+)\((.*)\) ret=([0-9a-f]{8})\s*$')
RET_RE = re.compile(r'(?:^|:)Ret  ([A-Za-z0-9_]+)\.([A-Za-z0-9_]+)\(\) retval=([0-9a-f]{8}) ret=([0-9a-f]{8})')
WP_RE = re.compile(r'Call (window|dialog) proc ([0-9A-Fa-f]{8}) \(hwnd=([0-9A-Fa-f]+),msg=([A-Za-z0-9_]+),wp=([0-9a-f]{8}),lp=([0-9a-f]{8})\)')
WPRET_RE = re.compile(r'Ret  (window|dialog) proc ([0-9A-Fa-f]{8}) \(hwnd=([0-9A-Fa-f]+),msg=([A-Za-z0-9_]+),.*retval=([0-9a-f]{8})')


def split_args(s):
    """Split a relay argument list, keeping quoted strings intact."""
    out, cur, q, esc = [], '', False, False
    for ch in s:
        if esc:
            cur += ch
            esc = False
            continue
        if ch == '\\' and q:
            cur += ch
            esc = True
            continue
        if ch == '"':
            q = not q
        if ch == ',' and not q:
            out.append(cur)
            cur = ''
            continue
        cur += ch
    if cur or out:
        out.append(cur)
    return out


class Ev:
    __slots__ = ('key', 'name', 'args', 'ret', 'retval', 'line', 'kind', 'in_cb')

    def __init__(self, kind, key, name, args, ret, line):
        self.kind, self.key, self.name, self.args, self.ret, self.line = kind, key, name, args, ret, line
        self.retval = None
        self.in_cb = False


def parse(path, source, until, thread='0024'):
    evs = []
    stack = []
    with open(path, errors='replace') as f:
        for ln, line in enumerate(f, 1):
            if source == 'wine' and line[:5] != thread + ':' and not line.startswith('Call window proc'):
                if 'Call window proc' not in line:
                    continue
            m = WP_RE.search(line)
            if m:
                if source == 'wine' and m.group(2).upper() != '0045D380':
                    continue
                key = 'wndproc:' + m.group(4)
                e = Ev('wndproc', key, '%s proc %s %s' % (m.group(1), m.group(2), m.group(4)),
                       [m.group(3), m.group(5), m.group(6)], None, ln)
                e.in_cb = any(x.kind == 'wndproc' for x in stack)
                evs.append(e)
                stack.append(e)
                continue
            m = WPRET_RE.search(line)
            if m:
                for e in reversed(stack):
                    if e.kind == 'wndproc' and e.key == 'wndproc:' + m.group(4) and e.retval is None:
                        e.retval = m.group(5)
                        stack.remove(e)
                        break
                continue
            m = CALL_RE.search(line)
            if m:
                dll, fn, args, ret = m.group(1), m.group(2), m.group(3), int(m.group(4), 16)
                if dll == 'COM':
                    continue
                if source == 'wine' and not (TEXT_LO <= ret < TEXT_HI):
                    continue
                key = (dll + '.' + fn).lower()
                key = WINE_ALIASES.get(key, key)
                e = Ev('call', key, dll + '.' + fn, split_args(args), ret, ln)
                if key == 'kernel32.heapalloc' and len(e.args) == 3:
                    e.key = key + ':size=' + e.args[2].strip()   # align allocations by size too
                e.in_cb = any(x.kind == 'wndproc' for x in stack)
                evs.append(e)
                stack.append(e)
                if fn == until:
                    break
                continue
            m = RET_RE.search(line)
            if m:
                key = WINE_ALIASES.get((m.group(1) + '.' + m.group(2)).lower(), (m.group(1) + '.' + m.group(2)).lower())
                ret = int(m.group(4), 16)
                for e in reversed(stack):
                    if e.kind == 'call' and e.key.split(':')[0] == key and e.ret == ret and e.retval is None:
                        e.retval = m.group(3)
                        stack.remove(e)
                        break
    return evs


def arg_value(a):
    a = a.strip()
    hexpart = a.split(' ', 1)[0]
    rest = a[len(hexpart):].strip()
    return hexpart, rest


def same_string(a, b):
    """Equal up to the shorter of the two (each side truncates long strings differently)."""
    def body(x):
        x = x[2:] if x.startswith('L"') else x[1:]
        if x.endswith('"...'):
            return x[:-4], True
        return (x[:-1] if x.endswith('"') else x), False
    (x, xt), (y, yt) = body(a), body(b)
    if xt or yt:
        n = min(len(x), len(y))
        return x[:n] == y[:n]
    return x == y


def classify(v):
    try:
        x = int(v, 16)
    except ValueError:
        return 'text'
    if 0x00030000 <= x < 0x00130000:
        return 'stack'
    if TEXT_LO <= x < 0xA63000 or 0x400000 <= x < TEXT_LO:
        return 'image'
    return 'value'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('wine')
    ap.add_argument('hle')
    ap.add_argument('--until', default='DirectDrawCreateEx')
    ap.add_argument('--out')
    a = ap.parse_args()
    W = parse(a.wine, 'wine', a.until)
    H = parse(a.hle, 'hle', a.until)
    out = []
    p = out.append
    p('Wine relay calls from the game (up to the first %s): %d' % (a.until, len(W)))
    p('Recompiled-build HLE calls (same span, COM methods excluded): %d' % len(H))
    wk = [e.key for e in W]
    hk = [e.key for e in H]
    sm = difflib.SequenceMatcher(None, wk, hk, autojunk=False)
    matched = sum(b.size for b in sm.get_matching_blocks())
    p('Calls aligned by name: %d' % matched)
    p('Last call: Wine %s from %s, recompiled %s from %s' % (
        W[-1].name if W else '-', '%08x' % W[-1].ret if W and W[-1].ret else '-',
        H[-1].name if H else '-', '%08x' % H[-1].ret if H and H[-1].ret else '-'))
    p('')
    p('== Sequence differences (calls present on one side only) ==')
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag == 'equal':
            continue
        if i2 > i1:
            c = Counter(W[i].name for i in range(i1, i2))
            p('  only in Wine (log lines %d-%d): %s' % (W[i1].line, W[i2 - 1].line,
                                                      ', '.join('%s x%d' % kv if kv[1] > 1 else kv[0] for kv in c.items())))
        if j2 > j1:
            c = Counter(H[j].name for j in range(j1, j2))
            rets = sorted({'%08x' % H[j].ret for j in range(j1, j2) if H[j].ret})
            p('  only in recompiled run: %s%s' % (', '.join('%s x%d' % kv if kv[1] > 1 else kv[0] for kv in c.items()),
                                                  ('  [called from %s]' % ', '.join(rets[:6])) if rets else ''))
    p('')
    p('== Differences in aligned calls ==')
    cats = defaultdict(Counter)
    residual = []
    same_ret_site = 0
    total_aligned_calls = 0
    wenv = next((e.retval for e in W if e.key == 'kernel32.getenvironmentstringsw'), None)
    henv = next((e.retval for e in H if e.key == 'kernel32.getenvironmentstringsw'), None)
    HANDLE_FUNCS = {'kernel32.readfile', 'kernel32.getfilesize', 'kernel32.closehandle', 'kernel32.setfilepointer',
                    'kernel32.writefile', 'kernel32.releasemutex'}

    def why(w, h, what, x, y):
        """Known cause of a difference, or None."""
        try:
            xi, yi = int(x, 16), int(y, 16)
        except ValueError:
            xi = yi = None
        base = w.key.split(':')[0]
        if base == 'kernel32.widechartomultibyte' and w.args and len(w.args) > 2:
            src_w, src_h = arg_value(w.args[2])[0], arg_value(h.args[2])[0]
            if wenv and henv and src_w == wenv and src_h == henv:
                return 'environment block (Wine: the real environment; HLE: 3 variables)'
            if 0xA545A0 <= int(src_w, 16) < 0xA54700:
                return 'time-zone names (HLE reports UTC with empty names)'
        if base in ('kernel32.getenvironmentstringsw', 'kernel32.freeenvironmentstringsw', 'kernel32.getcommandlinea'):
            return 'HLE-owned guest data at a different address'
        if xi is not None and yi is not None:
            if xi < 0x10000 and yi < 0x10000 and (base == 'kernel32.createfilea' and what == 'retval' or
                                                   base in HANDLE_FUNCS and what == 'arg 0'):
                return 'file handle numbering (Wine had other handles open)'
            if 0x00380000 <= yi < 0x00400000 and base == 'kernel32.getprocaddress':
                return 'GetProcAddress: HLE thunk vs Wine DLL address'
            if (0x02000000 <= xi < 0x04000000 or xi == 0x024E0000) and (0x00E00000 <= yi < 0x20000000):
                return 'heap address or heap handle'
            if classify(x) == 'stack' and classify(y) == 'stack' and w.kind == 'wndproc':
                return 'message struct built on the stack by CreateWindowExA (Wine uses more stack)'
            if classify(x) == 'stack' and classify(y) == 'stack' and h.in_cb:
                return 'stack pointer inside a window/dialog callback (Wine uses more stack)'
            if classify(x) == 'stack' and classify(y) == 'stack' and base in (
                    'ddraw.directdrawcreate', 'ddraw.directdrawcreateex', 'ole32.cocreateinstance',
                    'kernel32.getsysteminfo', 'kernel32.globalmemorystatus', 'user32.setwindowtexta'):
                return 'stack pointer inside the dialog procedure (Wine runs it deeper in DialogBoxParamA)'
        return None

    for blk in sm.get_matching_blocks():
        for k in range(blk.size):
            w, h = W[blk.a + k], H[blk.b + k]
            if w.kind == 'call':
                total_aligned_calls += 1
                if w.ret == h.ret:
                    same_ret_site += 1
                else:
                    residual.append('%s: call site %08x vs %08x' % (w.name, w.ret, h.ret))
            if len(w.args) != len(h.args):
                residual.append('%s: argument count %d vs %d' % (w.name, len(w.args), len(h.args)))
                continue
            items = []
            for i, (x, y) in enumerate(zip(w.args, h.args)):
                xv, xs = arg_value(x)
                yv, ys = arg_value(y)
                if xv.lower() != yv.lower():
                    items.append(('arg %d' % i, xv, yv))
                elif xs and ys and not same_string(xs, ys):
                    items.append(('arg %d string' % i, 'text', 'text'))
            if w.retval is not None and h.retval is not None and w.retval != h.retval and w.key.split(':')[0] not in VOID:
                items.append(('retval', w.retval, h.retval))
            for what, x, y in items:
                c = why(w, h, what, x, y)
                if c:
                    cats[c][w.key.split(':')[0]] += 1
                else:
                    residual.append('%s (Wine log line %d): %s %s vs %s' % (w.name, w.line, what, x, y))
    p('aligned API calls made from the same call site: %d of %d' % (same_ret_site, total_aligned_calls))
    p('explained differences:')
    for c in sorted(cats):
        p('  %s: %d (%s)' % (c, sum(cats[c].values()), ', '.join('%s x%d' % kv for kv in sorted(cats[c].items()))))
    p('unexplained differences: %d' % len(residual))
    for r in residual:
        p('  ' + r)
    text = '\n'.join(out) + '\n'
    if a.out:
        open(a.out, 'w').write(text)
    sys.stdout.write(text)


if __name__ == '__main__':
    main()
