"""Differential test harness for the mbrecomp lifter.

A test is a *snippet*: a few x86 instructions (Intel syntax, assembled by GNU as) run
for many *inputs* (registers + the data block at DATA). Every snippet runs twice:
  * oracle: natively, as 32-bit x86 in a Windows test program under Wine;
  * lifted: through the real generator path (Discovery -> compute_ret_flags ->
    FuncLifter) to C, compiled with the Makefile's flags and linked with runtime/rt.c.
The results (status, registers, data block) are compared by the snippet's checker.

Data block layout (offsets from DATA, see harness/layout.h):
  0x000 FLAGS_IN   flags loaded by the wrapper's popfd
  0x004 FLAGS_OUT  flags stored by the wrapper's pushfd
  0x008 CW         x87 control word for snippets that load one
  0x010 OPS        integer memory operands (0x10..0x3f)
  0x040 XOUT       x87 stores (0x40..0xff)
  0x100 FPU_IN     fnsave image to frstor from
  0x180 FPU_OUT    fnsave image of the final x87 state
  0x200 STR        string-instruction buffers (0x200..0x5ff)
"""
import collections
import hashlib
import json
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.dirname(HERE)
RECOMP = os.path.dirname(TESTS)
sys.path.insert(0, RECOMP)

import iced_x86 as X  # noqa: E402

from mbrecomp.discover import Discovery  # noqa: E402
from mbrecomp.pe import Section  # noqa: E402
from mbrecomp.__main__ import LiftContext, compute_ret_flags  # noqa: E402
from mbrecomp.lift import FuncLifter  # noqa: E402
from mbrecomp.forms import form_key, flag_consumer_keys  # noqa: E402

TEXT_BASE = 0x00D00000
DATA = 0x00F00000
FLAGS_IN, FLAGS_OUT, CW, OPS, XOUT, FPU_IN, FPU_OUT, STR = (DATA + o for o in (0, 4, 8, 0x10, 0x40, 0x100, 0x180, 0x200))
STACK_INIT = 0x00FC0000 - 0x1000
MAGIC_CASES, MAGIC_RESULT, VERSION = 0x5452424D, 0x5252424D, 1

CF, PF, AF, ZF, SF, DF, OF = 0x1, 0x4, 0x10, 0x40, 0x80, 0x400, 0x800
ARITH = CF | PF | AF | ZF | SF | OF
FLAG_BITS = [(CF, 'CF'), (PF, 'PF'), (AF, 'AF'), (ZF, 'ZF'), (SF, 'SF'), (DF, 'DF'), (OF, 'OF')]
REGS = ['eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi']


def flagstr(v):
    return ''.join(n for b, n in FLAG_BITS if v & b) or '-'


class Input:
    __slots__ = ('regs', 'mem', 'meta')

    def __init__(self, regs, mem, meta=None):
        self.regs = list(regs)
        self.mem = bytearray(mem)
        self.meta = meta or {}


class Result:
    __slots__ = ('status', 'regs', 'mem')

    def __init__(self, status, regs, mem):
        self.status, self.regs, self.mem = status, regs, mem


class Snippet:
    """body: assembly lines. wrap=True adds `push [FLAGS_IN]; popfd` before and
    `pushfd; pop [FLAGS_OUT]; ret` after. `{L}` in the body is a label prefix unique to
    this snippet. check(snippet, input, oracle, lifted) -> None (pass), or
    ('known', class, detail) / ('fail', detail)."""

    def __init__(self, name, group, body, inputs, mem_size=0x40, wrap=True, check=None, tail='', meta=None):
        self.name = name
        self.group = group
        self.body = body if isinstance(body, str) else '\n'.join(body)
        self.inputs = inputs
        self.mem_size = mem_size
        self.wrap = wrap
        self.check = check or check_int
        self.tail = tail          # extra asm after the snippet (callees, tables)
        self.meta = meta or {}
        self.entry = None
        self.funcs = []


# ------------------------------------------------------------------ input helpers
EDGE32 = [0, 1, 2, 3, 0x7F, 0x80, 0xFF, 0x100, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000,
          0x80000001, 0xFFFFFFFF, 0xFFFFFFFE, 0xFFFFFF80, 0xFFFFFF7F, 0xFFFF8000, 0xFFFF7FFF, 0x55555555,
          0xAAAAAAAA, 0x0000000F, 0x00000010]


def rand_val(rng, edge_p=0.5):
    """A 32-bit value; with probability edge_p an edge value in one of the byte lanes."""
    r = rng.getrandbits(32)
    if rng.random() >= edge_p:
        return r
    e = rng.choice(EDGE32)
    lane = rng.choice((0, 0, 1, 2))
    if lane == 0:
        return e
    if lane == 1:                       # edge in the low byte, random upper bits
        return (r & 0xFFFFFF00) | (e & 0xFF)
    if lane == 2:                       # edge in the low word
        return (r & 0xFFFF0000) | (e & 0xFFFF)
    return (r & 0xFFFF00FF) | ((e & 0xFF) << 8)   # edge in the high byte (ah..)


def rand_flags(rng, df=False):
    f = 0x202 | (rng.getrandbits(12) & ARITH)
    if df:
        f |= DF
    return f


def make_input(rng, mem_size=0x40, regs=None, flags=None, mem=None, meta=None):
    rv = [rand_val(rng) for _ in range(8)] if regs is None else list(regs)
    m = bytearray(rng.getrandbits(8) for _ in range(mem_size)) if mem is None else bytearray(mem)
    m[0:4] = struct.pack('<I', rand_flags(rng) if flags is None else flags)
    m[4:8] = b'\0\0\0\0'
    return Input(rv, m, meta)


# ------------------------------------------------------------------ checkers
def regs_diff(o, l, skip=()):
    return ['%s %08x/%08x' % (REGS[i], o.regs[i], l.regs[i]) for i in range(8)
            if i not in skip and o.regs[i] != l.regs[i]]


def check_int(snip, inp, o, l, mem_skip=None):
    """Registers and the data block must match; FLAGS_OUT only in the flags that are
    defined (inp.meta['defined'], default all arithmetic flags) plus DF."""
    if o.status != l.status:
        return ('fail', 'status oracle=%d lifted=%d%s' % (o.status, l.status,
                                                         ' (exception %08x)' % o.regs[0] if o.status == 1 else ''))
    if o.status != 0:
        return None
    bad = regs_diff(o, l)
    defined = inp.meta.get('defined', ARITH) | DF
    if snip.wrap:
        fo = struct.unpack_from('<I', o.mem, 4)[0]
        fl = struct.unpack_from('<I', l.mem, 4)[0]
        if (fo ^ fl) & defined:
            bad.append('flags %s/%s (compared %s)' % (flagstr(fo & defined), flagstr(fl & defined), flagstr(defined)))
    lo = 8 if snip.wrap else 0
    for i in range(lo, len(o.mem)):
        if mem_skip and i in mem_skip:
            continue
        if o.mem[i] != l.mem[i]:
            j = i
            while j < len(o.mem) and o.mem[j] != l.mem[j]:
                j += 1
            bad.append('mem+%#x %s/%s' % (i, o.mem[i:j].hex(), l.mem[i:j].hex()))
            break
    return ('fail', '; '.join(bad)) if bad else None


# ------------------------------------------------------------------ program build
class FakePE:
    """Just enough of mbrecomp.pe.PEImage for Discovery and LiftContext."""

    def __init__(self, base, code, entry):
        self.path = '<tests>'
        self.sha256 = hashlib.sha256(code).hexdigest()
        self.image_base = base
        self.entry = entry
        self.size_of_image = len(code)
        self.image = bytearray(code)
        self.sections = [Section('.text', base, len(code), 0, len(code), 0x60000020)]
        self.imports = []

    def contains(self, va, n=1):
        return self.image_base <= va and va + n <= self.image_base + self.size_of_image

    def u8(self, va):
        return self.image[va - self.image_base]

    def u32(self, va):
        if not self.contains(va, 4):
            return 0
        return struct.unpack_from('<I', self.image, va - self.image_base)[0]

    def bytes_at(self, va, n):
        o = va - self.image_base
        return bytes(self.image[o:o + n])

    def section_of(self, va):
        return self.sections[0] if self.contains(va) else None

    @property
    def text(self):
        return self.sections[0]

    def in_text(self, va):
        return self.contains(va)


def game_exe():
    """The user's mbr.exe, found like ../Makefile finds it (or GAME_DIR); None if absent."""
    cands = [os.path.join(RECOMP, '..', 'port-work', 'prefix', 'drive_c', 'Games', 'MeltyBloodReACT', 'mbr.exe'),
             os.path.join(RECOMP, '..', '..', '..', '..', 'port-work', 'prefix', 'drive_c', 'Games',
                          'MeltyBloodReACT', 'mbr.exe')]
    if os.environ.get('GAME_DIR'):
        cands.insert(0, os.path.join(os.environ['GAME_DIR'], 'mbr.exe'))
    for c in cands:
        if os.path.exists(c):
            return os.path.abspath(c)
    return None


def run(cmd, **kw):
    p = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if p.returncode != 0:
        raise RuntimeError('command failed (%d): %s\n%s%s' % (p.returncode, ' '.join(cmd), p.stdout[-3000:], p.stderr[-3000:]))
    return p


def assemble(snippets, work):
    """Assemble and link all snippets at TEXT_BASE; returns (code bytes, symbol table)."""
    lines = ['.intel_syntax noprefix', '.text']
    for i, s in enumerate(snippets):
        L = '.Ls%d_' % i
        body = s.body.replace('{L}', L)
        tail = s.tail.replace('{L}', L)
        lines.append('.balign 16, 0xcc')
        lines.append('.globl snip_%d' % i)
        lines.append('snip_%d:' % i)
        if s.wrap:
            lines.append('  push dword ptr ds:[%#x]' % FLAGS_IN)
            lines.append('  popfd')
        lines.extend('  ' + ln.strip() if not ln.strip().endswith(':') else ln.strip() for ln in body.split('\n') if ln.strip())
        if s.wrap:
            lines.append('  pushfd')
            lines.append('  pop dword ptr ds:[%#x]' % FLAGS_OUT)
            lines.append('  ret')
        if tail:
            lines.append('.balign 16, 0xcc')
            lines.extend(ln.strip() for ln in tail.split('\n') if ln.strip())
    src = os.path.join(work, 'snippets.s')
    with open(src, 'w') as f:
        f.write('\n'.join(lines) + '\n')
    obj = os.path.join(work, 'snippets.o')
    exe = os.path.join(work, 'snippets.exe')
    binf = os.path.join(work, 'snippets.bin')
    run(['i686-w64-mingw32-as', '--32', '-o', obj, src])
    run(['i686-w64-mingw32-ld', '-m', 'i386pe', '--image-base=%#x' % (TEXT_BASE - 0x1000),
         '--section-alignment=0x1000', '--file-alignment=0x200', '-e', 'snip_0', '-o', exe, obj])
    run(['i686-w64-mingw32-objcopy', '-O', 'binary', '-j', '.text', exe, binf])
    syms = {}
    for ln in run(['i686-w64-mingw32-nm', exe]).stdout.split('\n'):
        p = ln.split()
        if len(p) == 3:
            syms[p[2]] = int(p[0], 16)
    code = open(binf, 'rb').read()
    for i, s in enumerate(snippets):
        s.entry = syms['snip_%d' % i]
    return code, syms


def lift_program(code, snippets, work):
    """Discovery + lifting exactly as the generator does, for the test program."""
    pe = FakePE(TEXT_BASE, code, snippets[0].entry)
    disc = Discovery(pe, log=lambda s: None)
    disc.run({s.entry: 'test snippet' for s in snippets})
    funcs = disc.funcs
    entries = sorted(funcs)
    ctx = LiftContext(pe, disc, set(entries))
    ret_flags = compute_ret_flags(ctx, funcs, entries)
    out = ['/* Generated by tests/lib/harness.py from the test snippets (original code). */',
           '#include "rt.h"', '#include "gen.h"', '']
    unsupported, warnings = [], []
    consumers = collections.Counter()
    for e in entries:
        fl = FuncLifter(ctx, funcs[e])
        out.append(fl.lift())
        consumers.update(k for _, k in flag_consumer_keys(fl))
        unsupported += [(e,) + u for u in fl.unsupported]
        warnings += ['%#x: %s' % (e, w) for w in fl.warnings]
    with open(os.path.join(work, 'funcs.c'), 'w') as f:
        f.write('\n'.join(out))
    gen_h = ['#pragma once'] + ['void f_%06x(void);' % e for e in entries]
    with open(os.path.join(work, 'gen.h'), 'w') as f:
        f.write('\n'.join(gen_h) + '\n')
    tl = ['#include "rt.h"', '#include "gen.h"', 'const GuestFunc g_guest_funcs[] = {']
    tl += ['    { 0x%xu, f_%06x },' % (e, e) for e in entries]
    tl += ['};', 'const size_t g_guest_func_count = %d;' % len(entries)]
    with open(os.path.join(work, 'tables.c'), 'w') as f:
        f.write('\n'.join(tl) + '\n')
    # which functions belong to which snippet, and the forms they contain
    forms = collections.Counter()
    for e in entries:
        for a, ins in funcs[e].insns.items():
            forms[form_key(ins)] += 1
    by_entry = {s.entry: s for s in snippets}
    for e in entries:
        if e in by_entry:
            by_entry[e].funcs.append(e)
    return dict(funcs=funcs, entries=entries, ret_flags=ret_flags, unsupported=unsupported,
                warnings=warnings, forms=forms, consumers=consumers)


def write_cases(code, snippets, path):
    parts = [struct.pack('<4I', MAGIC_CASES, VERSION, TEXT_BASE, len(code)), code, b'\0' * ((-len(code)) % 4),
             struct.pack('<I', len(snippets))]
    for s in snippets:
        parts.append(struct.pack('<3I', s.entry, len(s.inputs), s.mem_size))
        for inp in s.inputs:
            assert len(inp.mem) == s.mem_size, s.name
            parts.append(struct.pack('<8I', *[r & 0xFFFFFFFF for r in inp.regs]))
            parts.append(bytes(inp.mem))
    data = b''.join(parts)
    with open(path, 'wb') as f:
        f.write(data)
    return data


def read_results(path, snippets):
    data = open(path, 'rb').read()
    magic, ver, n = struct.unpack_from('<3I', data, 0)
    if magic != MAGIC_RESULT or ver != VERSION or n != len(snippets):
        raise RuntimeError('bad result file %s' % path)
    off = 12
    res = []
    for s in snippets:
        entry, nin, msz = struct.unpack_from('<3I', data, off)
        off += 12
        if entry != s.entry or nin != len(s.inputs) or msz != s.mem_size:
            raise RuntimeError('result file %s does not match snippet %s' % (path, s.name))
        rs = []
        for _ in range(nin):
            st = struct.unpack_from('<I', data, off)[0]
            regs = list(struct.unpack_from('<8I', data, off + 4))
            mem = data[off + 36:off + 36 + msz]
            off += 36 + msz
            rs.append(Result(st, regs, mem))
        res.append(rs)
    return res


# ------------------------------------------------------------------ toolchains
def makefile_flags():
    """COMMON / GENFLAGS / RTFLAGS from ../Makefile, so the tests compile lifted code
    exactly as the real build does."""
    text = open(os.path.join(RECOMP, 'Makefile')).read().replace('\\\n', ' ')
    v = {}
    for name in ('COMMON', 'GENFLAGS', 'RTFLAGS'):
        m = re.search(r'^%s\s*:=(.*)$' % name, text, re.M)
        v[name] = m.group(1).strip()
    def expand(s):
        s = s.replace('$(COMMON)', v['COMMON']).replace('$(EXTRA_CFLAGS)', os.environ.get('EXTRA_CFLAGS', ''))
        s = s.replace('-I$(OUT)/gen', '').replace('-Iruntime', '')
        return [t for t in s.split() if '$(' not in t]    # e.g. $(SDL_CFLAGS): not needed for rt.c
    return expand(v['GENFLAGS']), expand(v['RTFLAGS'])


def build_lifted(work):
    genflags, rtflags = makefile_flags()
    inc = ['-I' + os.path.join(RECOMP, 'runtime'), '-I' + work, '-I' + os.path.join(TESTS, 'harness')]
    cc = os.environ.get('CC', 'clang')
    objs = []
    for src, flags, extra in ((os.path.join(work, 'funcs.c'), genflags, []),
                              (os.path.join(work, 'tables.c'), genflags, []),
                              (os.path.join(RECOMP, 'runtime', 'rt.c'), rtflags, ['-Dmain=rt_main_unused']),
                              (os.path.join(TESTS, 'harness', 'lifted_main.c'), rtflags, [])):
        obj = os.path.join(work, os.path.basename(src) + '.o')
        run([cc] + flags + extra + inc + ['-c', src, '-o', obj])
        objs.append(obj)
    exe = os.path.join(work, 'lifted')
    run([cc, '-o', exe] + objs + ['-lm'])
    return exe, genflags


def build_oracle(work):
    h = os.path.join(TESTS, 'harness')
    srcs = [os.path.join(h, 'oracle.c'), os.path.join(h, 'oracle_stub.S'), os.path.join(h, 'layout.h')]
    key = hashlib.sha256(b''.join(open(p, 'rb').read() for p in srcs)).hexdigest()[:16]
    exe = os.path.join(work, 'oracle_%s.exe' % key)
    if not os.path.exists(exe):
        run(['i686-w64-mingw32-gcc', '-O2', '-std=gnu11', '-I' + h, '-o', exe, srcs[0], srcs[1],
             '-Wl,--image-base=0x10000000', '-static'])
    return exe, key


def wine_prefix():
    p = os.environ.get('MBR_TEST_WINEPREFIX') or os.path.join(tempfile.gettempdir(), 'mbr-lifter-tests-wineprefix')
    if os.path.abspath(p).replace('\\', '/').rstrip('/').endswith('port-work/prefix'):
        raise RuntimeError('refusing to use the reference Wine prefix for tests')
    return p


def run_oracle(exe, cases_path, out_path):
    env = dict(os.environ, WINEPREFIX=wine_prefix(), WINEDEBUG='-all')
    wine = os.environ.get('WINE', shutil.which('wine64') or shutil.which('wine') or 'wine64')
    with open(cases_path, 'rb') as fi, open(out_path, 'wb') as fo:
        p = subprocess.run([wine, exe], stdin=fi, stdout=fo, stderr=subprocess.PIPE, env=env,
                           cwd=tempfile.gettempdir(), timeout=1800)
    if p.returncode != 0:
        raise RuntimeError('oracle failed (%d): %s' % (p.returncode, p.stderr.decode(errors='replace')[-2000:]))


def run_lifted(exe, cases_path, out_path, log_path):
    with open(cases_path, 'rb') as fi, open(out_path, 'wb') as fo:
        p = subprocess.run([exe, log_path], stdin=fi, stdout=fo, stderr=subprocess.PIPE, timeout=1800)
    if p.returncode != 0:
        raise RuntimeError('lifted runner failed (%d): %s' % (p.returncode, p.stderr.decode(errors='replace')[-2000:]))
