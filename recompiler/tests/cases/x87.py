"""x87 instructions under every precision control (24, 53, 64 bits) and rounding
control, plus large sweeps of the transcendentals at the precisions the game runs at.

Per-instruction snippets: fninit; fldcw CW; load operands (exact: m32fp/m64fp/ints);
the instruction; fst m32 + fst m64; fnstsw; fnsave. Compared: the m32/m64/integer
stores, the control word, TOP, the condition codes the SDM defines for the instruction,
and every ST(i) the oracle's tag word marks as valid (80-bit, so a double that is off in
the last place shows). Differences are sorted into the classes below; at 24/53-bit
precision with round-to-nearest an unexplained difference is a failure.

Sweeps: one snippet runs an instruction over 128 inputs per execution and stores each
result as m80, m64 and m32; summarize() reports how often and by how much the lifted
results differ at each of the three widths, per instruction and precision.
"""
import math
import os
import struct

from lib.harness import Snippet, DATA, XOUT, FPU_OUT, FLAGS_IN, ARITH, check_int
from lib.fp import (F80, FSave, cw, ulp80, ulp_double, ulp_float, is_nan64, is_nan32, double_bits, f32_bits,
                    bits_double, f80_trunc, f80_round, f80_sign)

CWA = DATA + 0x08
A, B, C = DATA + 0x10, DATA + 0x18, DATA + 0x20
FB = DATA + 0x28           # m32fp copy of b
M80IN = DATA + 0x30
O32, O64, OI16, OI32, OI64, SWO, CWO, O80 = (DATA + o for o in (0x40, 0x48, 0x50, 0x54, 0x58, 0x60, 0x62, 0x64))
MEM = 0x200

PC64 = 'x87: 64-bit precision control approximated by doubles'
RCX = 'x87: rounding control not applied to arithmetic/stores (fist, frndint honour it)'
TRANS = 'x87: transcendental computed with libm in double, x87 keeps 64 bits'
CONST = 'x87: fld constant rounded to double (x87 keeps 64 bits)'
M80 = 'x87: m80 operand rounded to double'
I64 = 'x87: fild m64int above 2^53 rounded to double'
RANGE = 'x87: exponent range (x87 registers keep a 15-bit exponent)'
NAN = 'x87: NaN sign or payload (x86 default NaN is negative, arm64 positive)'
STACK = 'x87: stack overflow/underflow and empty tags not modelled'
DR24 = 'x87: 24-bit precision double rounding of operands wider than 24 bits'
FXAM = 'x87: fxam reports double subnormals as denormal (x87 holds them normalized)'
CW6 = 'x87: control word reserved bits (x87 reads bit 6 as 1, bits 7 and 13-15 as 0)'

FLT_MAX = 3.4028234663852886e38
FLT_MIN = 1.1754943508222875e-38
DBL_MIN = 2.2250738585072014e-308
CC_ALL = 0x4700        # C3 C2 C1 C0

CWS = [(pc, rc) for pc in (24, 53, 64) for rc in range(4)]

SPECIAL = [0.0, -0.0, 1.0, -1.0, 0.5, 1.5, 2.5, -2.5, 3.0, 1 / 3, 0.1, -7.0, 1e-310, -5e-324, DBL_MIN,
           1.7976931348623157e308, -1.7976931348623157e308, math.inf, -math.inf, math.nan, -math.nan,
           4503599627370497.0, 65536.5, 1e20, -1e-20, 2147483647.5, 2147483648.0, -2147483648.5, 32767.5,
           -32768.5, 1e300, 1e-300, FLT_MAX, FLT_MIN, 3.4e38 * 2, 1.4e-45]


def rand_double(rng):
    r = rng.random()
    if r < 0.15:
        return rng.choice(SPECIAL)
    if r < 0.45:     # float-valued (what fld m32fp produces)
        return struct.unpack('<f', struct.pack('<f', rng.uniform(-1, 1) * 2.0 ** rng.randint(-20, 20)))[0]
    if r < 0.55:
        return float(rng.randint(-1000, 1000)) + rng.choice((0, 0.5, 0.25))
    m = rng.getrandbits(52) | (1 << 52)
    return (-1) ** rng.getrandbits(1) * m * 2.0 ** (rng.randint(-40, 40) - 52)


def rand_float(rng):
    return struct.unpack('<f', struct.pack('<f', rand_double(rng) if rng.random() < 0.7 else rng.uniform(-100, 100)))[0]


def fbytes(x):
    try:
        return struct.pack('<f', x)
    except OverflowError:
        return struct.pack('<f', math.copysign(math.inf, x))


# ------------------------------------------------------------------ comparison
def f80_out_of_range(v, pc):
    if not v.is_finite or v.exp == 0 and v.man == 0:
        return False
    x = abs(v.frac())
    lo, hi = (FLT_MIN, FLT_MAX) if pc == 24 else (DBL_MIN, 1.7976931348623157e308)
    return x < lo or x > hi


def value_diff_class(kind, ob, lb, pc):
    """Universal classes for one differing float value (None: not explained)."""
    if kind == 'f80':
        a, b = F80(ob), F80(lb)
        if a.is_nan and b.is_nan:
            return NAN
        if f80_out_of_range(a, pc) or (a.is_finite and not b.is_finite):
            return RANGE
        return None
    if kind == 'f64':
        a, b = struct.unpack('<Q', ob)[0], struct.unpack('<Q', lb)[0]
        if is_nan64(a) and is_nan64(b):
            return NAN
        x, y = bits_double(a), bits_double(b)
        if (x != 0 and abs(x) < DBL_MIN) or (pc == 24 and (abs(x) > FLT_MAX or 0 < abs(x) < FLT_MIN)) or \
                (math.isinf(y) and not math.isinf(x)) or (math.isinf(x) and not math.isinf(y)) or (y == 0 and x != 0):
            return RANGE
        return None
    if kind == 'f32':
        a, b = struct.unpack('<I', ob)[0], struct.unpack('<I', lb)[0]
        if is_nan32(a) and is_nan32(b):
            return NAN
        x, y = struct.unpack('<f', ob)[0], struct.unpack('<f', lb)[0]
        if (x != 0 and abs(x) < FLT_MIN) or math.isinf(x) != math.isinf(y) or (y == 0) != (x == 0):
            return RANGE
        return None
    return None


def check_x87(snip, inp, o, l):
    if o.status != l.status:
        return ('fail', 'status oracle=%d lifted=%d' % (o.status, l.status))
    if o.status:
        return None
    pc, rc = inp.meta['pc'], inp.meta['rc']
    diffs = []    # (label, kind, oracle bytes, lifted bytes)
    for off, kind in snip.meta.get('stores', ()):
        n = {'f32': 4, 'f64': 8, 'f80': 10, 'i16': 2, 'i32': 4, 'i64': 8, 'sw': 2, 'cw': 2}[kind]
        ob, lb = o.mem[off - DATA:off - DATA + n], l.mem[off - DATA:off - DATA + n]
        if kind == 'sw':
            msk = snip.meta.get('cc', 0) | 0x3800
            if (int.from_bytes(ob, 'little') ^ int.from_bytes(lb, 'little')) & msk:
                diffs.append(('fnstsw', 'cc', ob, lb))
        elif ob != lb:
            diffs.append(('store %s @+%#x' % (kind, off - DATA), kind, ob, lb))
    fo, fl = FSave(o.mem[FPU_OUT - DATA:]), FSave(l.mem[FPU_OUT - DATA:])
    if fo.cw != fl.cw:
        diffs.append(('cw', 'cw', fo.cw.to_bytes(2, 'little'), fl.cw.to_bytes(2, 'little')))
    if fo.top != fl.top:
        diffs.append(('TOP', 'top', bytes([fo.top]), bytes([fl.top])))
    for i in range(8):
        if fo.valid(i):
            a = o.mem[FPU_OUT - DATA + 28 + 10 * i:FPU_OUT - DATA + 38 + 10 * i]
            b = l.mem[FPU_OUT - DATA + 28 + 10 * i:FPU_OUT - DATA + 38 + 10 * i]
            if a != b:
                diffs.append(('ST(%d)' % i, 'f80', a, b))
    if snip.meta.get('regs'):
        for i in snip.meta['regs']:
            if o.regs[i] != l.regs[i]:
                diffs.append(('reg%d' % i, 'int', o.regs[i].to_bytes(4, 'little'), l.regs[i].to_bytes(4, 'little')))
    if not diffs:
        return None
    dev = snip.meta['dev'](inp) if snip.meta.get('dev') else None
    if isinstance(dev, tuple):
        dev, nonvalue_ok = dev
    else:
        nonvalue_ok = False
    cls = None
    tol = snip.meta.get('tol')
    for label, kind, ob, lb in diffs:
        if tol is not None and kind == 'f80':
            u = ulp80(F80(ob), F80(lb))
            if u is None or u > tol:
                return ('fail', '%s off by %s ulp(64-bit), tolerance %d: %s' % (label, u, tol, describe(diffs)))
            cls = cls or dev
            continue
        c = value_diff_class(kind, ob, lb, pc) if kind in ('f80', 'f64', 'f32') else None
        if c is None and label.startswith('store f') and rc != 0:
            c = RCX                  # fst m32/m64 rounds by RC on x87, to nearest in the lifter
        if c is None and kind == 'cw' and (int.from_bytes(ob, 'little') & ~0x1F7F) == 0 and \
                ((int.from_bytes(lb, 'little') & 0x1F3F) | 0x40) == int.from_bytes(ob, 'little'):
            c = CW6
        if c is None:
            if dev is None or (kind not in ('f80', 'f64', 'f32', 'i16', 'i32', 'i64') and not nonvalue_ok):
                return ('fail', '%s: %s' % (label, describe(diffs)))
            c = dev
        cls = cls or c
    d = KNOWN_BY_CW.setdefault(cls, {})
    d[(pc, rc)] = d.get((pc, rc), 0) + 1
    return ('known', cls, describe(diffs))


def describe(diffs):
    out = []
    for label, kind, ob, lb in diffs[:3]:
        if kind == 'f80':
            out.append('%s %r / %r' % (label, F80(ob), F80(lb)))
        elif kind == 'f64':
            out.append('%s %r / %r' % (label, struct.unpack('<d', ob)[0], struct.unpack('<d', lb)[0]))
        elif kind == 'f32':
            out.append('%s %r / %r' % (label, struct.unpack('<f', ob)[0], struct.unpack('<f', lb)[0]))
        else:
            out.append('%s %s / %s' % (label, ob[::-1].hex(), lb[::-1].hex()))
    return '; '.join(out)


# ------------------------------------------------------------------ snippet builders
def mk_input(rng, pc, rc, a=None, b=None, c_int=None, m80=None, cwv=None, extra=None):
    m = bytearray(MEM)
    m[0:4] = struct.pack('<I', 0x202)
    m[8:10] = struct.pack('<H', cw(pc, rc) if cwv is None else cwv)
    a = rand_double(rng) if a is None else a
    b = rand_double(rng) if b is None else b
    m[0x10:0x18] = struct.pack('<d', a)
    m[0x18:0x20] = struct.pack('<d', b)
    m[0x28:0x2C] = fbytes(b)
    ci = rng.choice([0, 1, -1, 3, 7, -32768, 32767, 65535, rng.randint(-2 ** 31, 2 ** 31 - 1), rng.randint(-1000, 1000),
                     16777217, -16777219, 2 ** 31 - 1]) if c_int is None else c_int
    m[0x20:0x28] = struct.pack('<q', ci)
    if m80 is not None:
        m[0x30:0x3A] = m80
    from lib.harness import Input
    return Input([0] * 8, m, {'pc': pc, 'rc': rc, 'a': a, 'b': b, 'c': ci, 'show': 'PC%d RC%d a=%r b=%r c=%d' % (pc, rc, a, b, ci)})


MA = 'qword ptr ds:[%#x]' % A
MB64 = 'qword ptr ds:[%#x]' % B
MB32 = 'dword ptr ds:[%#x]' % FB
MC32 = 'dword ptr ds:[%#x]' % C
MC16 = 'word ptr ds:[%#x]' % C
OBS = ['fst dword ptr ds:[%#x]' % O32, 'fst qword ptr ds:[%#x]' % O64]
STORES = [(O32, 'f32'), (O64, 'f64'), (SWO, 'sw')]


def body(setup, op, observe=OBS):
    # fnstsw right after the instruction: the observing stores change C1
    return (['fninit', 'fldcw word ptr ds:[%#x]' % CWA] + setup + op + ['fnstsw word ptr ds:[%#x]' % SWO] + observe +
            ['fnsave ds:[%#x]' % FPU_OUT, 'ret'])


def arith_dev(inp):
    if inp.meta['pc'] == 64:
        return PC64
    if inp.meta['rc'] != 0:
        return RCX
    return None


def x87_snip(name, setup, op, rng, n_per_cw=6, dev=arith_dev, observe=OBS, stores=STORES, cc=0, input_fn=None,
             cws=CWS, regs=None, wrap=False, tol=None):
    ins = []
    for pc, rc in cws:
        for _ in range(n_per_cw):
            ins.append(input_fn(rng, pc, rc) if input_fn else mk_input(rng, pc, rc))
    b = body(setup, op, observe)
    if wrap:
        b = b[:-1]
    return Snippet('x87/' + name, 'x87', b, ins, MEM, wrap=wrap, check=check_x87,
                   meta={'stores': stores, 'dev': dev, 'cc': cc, 'regs': regs, 'tol': tol})


# ------------------------------------------------------------------ sweeps
SWEEP_N = 128
SW_IN = DATA + 0x100
SW_OUT = SW_IN + 16 * SWEEP_N
SW_MEM = 0x100 + 16 * SWEEP_N + 24 * SWEEP_N
SWEEP_STATS = {}
KNOWN_BY_CW = {}     # class -> {(pc, rc): inputs}


def sweep_check(snip, inp, o, l):
    if o.status != l.status:
        return ('fail', 'status oracle=%d lifted=%d' % (o.status, l.status))
    st = SWEEP_STATS.setdefault(snip.meta['key'], {'n': 0, 'f80': 0, 'f64': 0, 'f32': 0, 'u64': 0, 'u32': 0,
                                                    'u80': 0.0, 'u80sum': 0.0, 'ex': None, 'trunc': 0, 'round': 0,
                                                    'sign': 0, 'flip_ex': None})
    base = SW_OUT - DATA
    bad = 0
    if snip.meta.get('ftol'):
        st['ftol'] = True
        for k in range(SWEEP_N):
            p = base + 24 * k
            st['n'] += 1
            ob, lb = o.mem[p:p + 18], l.mem[p:p + 18]
            if ob[0:10] != lb[0:10]:
                st['f80'] += 1
            if ob[10:18] != lb[10:18]:
                bad += 1
                st['trunc'] += 1
                if st['flip_ex'] is None:
                    kk = struct.unpack_from('<i', o.mem, SW_IN - DATA + 16 * k)[0]
                    st['flip_ex'] = 'k=%d: x87 %r -> %d, lifted %r -> %d' % (
                        kk, F80(ob[0:10]), struct.unpack('<q', ob[10:18])[0], F80(lb[0:10]), struct.unpack('<q', lb[10:18])[0])
        return ('known', snip.meta['cls'], '%d of %d truncations differ' % (bad, SWEEP_N)) if bad else None
    for k in range(SWEEP_N):
        p = base + 24 * k
        ob, lb = o.mem[p:p + 22], l.mem[p:p + 22]
        st['n'] += 1
        if ob == lb:
            continue
        bad += 1
        a80, b80 = F80(ob[0:10]), F80(lb[0:10])
        if ob[0:10] != lb[0:10]:
            st['f80'] += 1
            u = ulp80(a80, b80)
            if u is not None:
                st['u80'] = max(st['u80'], u)
                st['u80sum'] += u
            # what a truncating (_ftol), rounding (fistp) or sign-testing consumer would see
            ft, fr, fs = f80_trunc(a80) != f80_trunc(b80), f80_round(a80) != f80_round(b80), f80_sign(a80) != f80_sign(b80)
            st['trunc'] += ft
            st['round'] += fr
            st['sign'] += fs
            if (ft or fr or fs) and st['flip_ex'] is None:
                st['flip_ex'] = 'input %s: %r / %r' % (o.mem[SW_IN - DATA + 16 * k:SW_IN - DATA + 16 * k + 16].hex(), a80, b80)
        a64, b64 = struct.unpack('<Q', ob[10:18])[0], struct.unpack('<Q', lb[10:18])[0]
        if a64 != b64 and not (is_nan64(a64) and is_nan64(b64)):
            st['f64'] += 1
            st['u64'] = max(st['u64'], ulp_double(a64, b64))
        a32, b32 = struct.unpack('<I', ob[18:22])[0], struct.unpack('<I', lb[18:22])[0]
        if a32 != b32 and not (is_nan32(a32) and is_nan32(b32)):
            st['f32'] += 1
            st['u32'] = max(st['u32'], ulp_float(a32, b32))
            if st['ex'] is None:
                ins = o.mem[SW_IN - DATA + 16 * k:SW_IN - DATA + 16 * k + 16]
                st['ex'] = 'input %s: m32 %r / %r' % (ins.hex(), struct.unpack('<f', ob[18:22])[0], struct.unpack('<f', lb[18:22])[0])
    if not bad:
        return None
    if snip.meta['exact']:
        return ('fail', '%d of %d results differ' % (bad, SWEEP_N))
    return ('known', snip.meta['cls'], '%d of %d results differ' % (bad, SWEEP_N))


def sweep(name, load, op, gen, pc, rng, n_inputs, exact=False, cls=TRANS):
    lines = ['fninit', 'fldcw word ptr ds:[%#x]' % CWA, 'mov esi, %#x' % SW_IN, 'mov edi, %#x' % SW_OUT,
             'mov ecx, %d' % SWEEP_N, '{L}l:'] + load + op + [
        'fld st(0)', 'fstp tbyte ptr [edi]', 'fst qword ptr [edi+10]', 'fstp dword ptr [edi+18]',
        'add esi, 16', 'add edi, 24', 'dec ecx', 'jnz {L}l', 'ret']
    ins = []
    from lib.harness import Input
    for _ in range(n_inputs):
        m = bytearray(SW_MEM)
        m[0:4] = struct.pack('<I', 0x202)
        m[8:10] = struct.pack('<H', cw(pc, 0))
        for k in range(SWEEP_N):
            m[0x100 + 16 * k:0x100 + 16 * k + 16] = gen(rng)
        ins.append(Input([0] * 8, m, {'pc': pc, 'rc': 0}))
    key = '%s PC%d' % (name, pc)
    return Snippet('x87/sweep %s' % key, 'x87', lines, ins, SW_MEM, wrap=False, check=sweep_check,
                   meta={'key': key, 'exact': exact, 'cls': cls})


def g_f32(fn):
    def g(rng):
        x = fn(rng)
        return fbytes(x) + b'\0' * 12
    return g


def g_2f32(fn):
    def g(rng):
        a, b = fn(rng)
        return fbytes(a) + fbytes(b) + b'\0' * 8
    return g


def g_2f64(fn):
    def g(rng):
        a, b = fn(rng)
        return struct.pack('<dd', a, b)
    return g


def angle(rng):
    r = rng.random()
    if r < 0.6:
        return rng.uniform(-2 * math.pi, 2 * math.pi)
    if r < 0.75:
        return rng.randint(-720, 720) * (math.pi / 180)
    if r < 0.85:
        return rng.uniform(-1000, 1000)
    return rng.uniform(-1e-3, 1e-3) * 10 ** -rng.randint(0, 6)


def pair_atan(rng):
    r = rng.random()
    if r < 0.1:
        return rng.choice([(0.0, 1.0), (1.0, 0.0), (0.0, -1.0), (-1.0, 0.0), (0.0, 0.0), (1.0, 1.0), (-0.0, -1.0)])
    return rng.uniform(-1000, 1000) * 10 ** -rng.randint(0, 3), rng.uniform(-1000, 1000) * 10 ** -rng.randint(0, 3)


def positive(rng):
    return rng.uniform(0.5, 1.0) * 2.0 ** rng.randint(-30, 30)


def f2xm1_arg(rng):
    if rng.random() < 0.6:
        return rng.uniform(-1, 1)
    return (-1) ** rng.getrandbits(1) * 10 ** rng.uniform(-18, -3)


def scale_pair(rng):
    x = rand_double(rng) if rng.random() < 0.5 else rng.uniform(-10, 10)
    s = float(rng.randint(-70, 70)) if rng.random() < 0.7 else rng.uniform(-70, 70)
    return x, s


def pow_pair(rng):
    return rng.uniform(0.01, 100), rng.uniform(-4, 4)


# ------------------------------------------------------------------ the tests
def make(rng):
    S = []
    deep = int(os.environ.get('MBR_TEST_DEEP', '0') or 0)
    # --- binary arithmetic, every operand form
    for op in ('fadd', 'fsub', 'fsubr', 'fmul', 'fdiv', 'fdivr'):
        S.append(x87_snip('%s m64fp' % op, ['fld ' + MA], ['%s %s' % (op, MB64)], rng))
        S.append(x87_snip('%s m32fp' % op, ['fld ' + MA], ['%s %s' % (op, MB32)], rng))
        S.append(x87_snip('%s st0,sti' % op, ['fld ' + MA, 'fld ' + MB64], ['%s st, st(1)' % op], rng))
        S.append(x87_snip('%s sti,st0' % op, ['fld ' + MA, 'fld ' + MB64], ['%s st(1), st' % op], rng))
        S.append(x87_snip('%sp sti,st0' % op, ['fld ' + MA, 'fld ' + MB64], ['%sp st(1), st' % op], rng))
        S.append(x87_snip('%sp st2,st0' % op, ['fld1', 'fld ' + MA, 'fld ' + MB64], ['%sp st(2), st' % op], rng, n_per_cw=3))
        S.append(x87_snip('%s st0,st0' % op, ['fld ' + MA], ['%s st, st(0)' % op], rng, n_per_cw=3))
        iop = 'fi' + op[1:]
        S.append(x87_snip('%s m32int' % iop, ['fld ' + MA], ['%s %s' % (iop, MC32)], rng))
        S.append(x87_snip('%s m16int' % iop, ['fld ' + MA], ['%s %s' % (iop, MC16)], rng, n_per_cw=3))
    S.append(x87_snip('fsqrt', ['fld ' + MA], ['fsqrt'], rng, n_per_cw=8))
    S.append(x87_snip('fsqrt of m32fp', ['fld ' + MB32], ['fsqrt'], rng, n_per_cw=8))
    # chained arithmetic: values that only exist in registers (results wider than the operands)
    S.append(x87_snip('chain mul-add-div', ['fld ' + MA, 'fmul ' + MB64, 'fadd ' + MA, 'fdiv ' + MB32], [], rng))
    S.append(x87_snip('chain x*y+z with st ops', ['fld ' + MA, 'fld ' + MB64, 'fld st(1)', 'fmul st, st(1)'],
                      ['faddp st(2), st', 'fdivp st(1), st'], rng))
    # --- sign, abs, round, integer stores and loads
    S.append(x87_snip('fchs', ['fld ' + MA], ['fchs'], rng, dev=None))
    S.append(x87_snip('fabs', ['fld ' + MA], ['fabs'], rng, dev=None))

    def round_input(rng, pc, rc):
        a = rng.choice([0.5, 1.5, 2.5, -0.5, -1.5, -2.5, 0.49999999999999994, 2 ** 52 + 0.5 - 0.5, -3.75, 1e10 + 0.5,
                        2147483647.5, -2147483648.5, 32767.5, -32768.5, 32768.0, 2 ** 63, -2 ** 63, 1e19, math.nan,
                        math.inf, rng.uniform(-1e6, 1e6), rng.uniform(-40000, 40000), rng.uniform(-3, 3)])
        return mk_input(rng, pc, rc, a=a)
    S.append(x87_snip('frndint', ['fld ' + MA], ['frndint'], rng, n_per_cw=10, dev=None, input_fn=round_input))
    for w, kind, off in (('word', 'i16', OI16), ('dword', 'i32', OI32), ('qword', 'i64', OI64)):
        S.append(x87_snip('fistp m%sint' % {'word': 16, 'dword': 32, 'qword': 64}[w], ['fld ' + MA],
                          ['fistp %s ptr ds:[%#x]' % (w, off)], rng, n_per_cw=10, dev=None, observe=[],
                          stores=[(off, kind), (SWO, 'sw')], input_fn=round_input))
        if w != 'qword':
            S.append(x87_snip('fist m%sint' % {'word': 16, 'dword': 32}[w], ['fld ' + MA],
                              ['fist %s ptr ds:[%#x]' % (w, off)], rng, n_per_cw=6, dev=None,
                              stores=STORES + [(off, kind)], input_fn=round_input))
    S.append(x87_snip('ftol idiom (fnstcw; or ah,0xc; fldcw; fistp m64; fldcw)', ['fld ' + MA],
                      ['sub esp, 16', 'fnstcw word ptr [esp]', 'mov ax, word ptr [esp]', 'or ah, 0xc',
                       'mov word ptr [esp+2], ax', 'fldcw word ptr [esp+2]', 'fistp qword ptr [esp+4]',
                       'fldcw word ptr [esp]', 'mov eax, [esp+4]', 'mov edx, [esp+8]', 'add esp, 16'],
                      rng, n_per_cw=8, dev=None, observe=[], stores=[(SWO, 'sw')], input_fn=round_input, regs=(0, 2)))
    S.append(x87_snip('fild m16int', [], ['fild ' + MC16], rng, dev=None))
    S.append(x87_snip('fild m32int', [], ['fild ' + MC32], rng, dev=None))

    def i64_input(rng, pc, rc):
        c = rng.choice([rng.getrandbits(32), rng.getrandbits(53), -rng.getrandbits(53), rng.getrandbits(63),
                        -rng.getrandbits(63), 2 ** 63 - 1, -2 ** 63, 2 ** 53 + 1])
        return mk_input(rng, pc, rc, c_int=c)
    S.append(x87_snip('fild m64int', [], ['fild qword ptr ds:[%#x]' % C], rng, n_per_cw=8, input_fn=i64_input,
                      dev=lambda inp: I64 if abs(inp.meta['c']) > 2 ** 53 else None))
    S.append(x87_snip('fild m64int u32 idiom then fmul', ['mov eax, dword ptr ds:[%#x]' % C, 'sub esp, 8',
                                                         'mov [esp], eax', 'mov dword ptr [esp+4], 0', 'fild qword ptr [esp]',
                                                         'add esp, 8'], ['fmul ' + MB32], rng))
    # --- loads, stores, register moves
    S.append(x87_snip('fld m32fp', [], ['fld ' + MB32], rng, dev=None))
    S.append(x87_snip('fld m64fp', [], ['fld ' + MA], rng, dev=None))

    def m80_input(rng, pc, rc):
        man = rng.getrandbits(64) | (1 << 63)
        if rng.random() < 0.4:           # representable as a double: must load exactly
            man &= ~0x7FF
        e = rng.randint(16383 - 40, 16383 + 40)
        inp = mk_input(rng, pc, rc, m80=man.to_bytes(8, 'little') + (e | (rng.getrandbits(1) << 15)).to_bytes(2, 'little'))
        inp.meta['m80_wide'] = bool(man & 0x7FF)
        return inp
    S.append(x87_snip('fld m80fp', [], ['fld tbyte ptr ds:[%#x]' % M80IN], rng, n_per_cw=6,
                      input_fn=m80_input, dev=lambda inp: M80 if inp.meta['m80_wide'] else None))
    S.append(x87_snip('fld m64fp; fstp m80fp; fld m80fp', ['fld ' + MA], ['fstp tbyte ptr ds:[%#x]' % O80,
                                                                         'fld tbyte ptr ds:[%#x]' % O80],
                      rng, dev=None, stores=STORES + [(O80, 'f80')]))
    S.append(x87_snip('fst m32fp from m64fp', ['fld ' + MA], [], rng, dev=lambda inp: RCX if inp.meta['rc'] else None))
    S.append(x87_snip('fstp m32fp/m64fp', ['fld ' + MA, 'fld ' + MB64], ['fstp dword ptr ds:[%#x]' % O32,
                                                                        'fstp qword ptr ds:[%#x]' % O64], rng,
                      observe=[], dev=lambda inp: RCX if inp.meta['rc'] else None))
    S.append(x87_snip('fld st0 / fld sti / fstp sti / fstp st0', ['fld ' + MA, 'fld ' + MB64, 'fld1'],
                      ['fld st(0)', 'fld st(2)', 'fstp st(3)', 'fstp st(0)', 'fadd st, st(1)'], rng))
    S.append(x87_snip('fxch chain', ['fld ' + MA, 'fld ' + MB64, 'fld1', 'fldz'],
                      ['fxch st(1)', 'fxch st(3)', 'fsub st, st(2)', 'fxch', 'fxch st(2)'], rng))
    S.append(x87_snip('fst sti', ['fld ' + MA, 'fld ' + MB64], ['fst st(1)'], rng, dev=None))
    # --- constants
    for k in ('fld1', 'fldz', 'fldpi', 'fldl2e', 'fldl2t', 'fldlg2', 'fldln2'):
        S.append(x87_snip(k, [], [k], rng, n_per_cw=1,
                          dev=None if k in ('fld1', 'fldz') else (lambda inp: CONST)))
    S.append(x87_snip('fldpi then fmul m32fp', ['fld ' + MB32], ['fldpi', 'fmulp st(1), st'], rng, n_per_cw=8,
                      dev=lambda inp: CONST))
    # --- compares (all condition codes defined; C1 = 0)
    def eq_input(rng, pc, rc):
        inp = mk_input(rng, pc, rc)
        if rng.random() < 0.4:
            a = inp.meta['a']
            inp.mem[0x18:0x20] = struct.pack('<d', a)
            inp.mem[0x28:0x2C] = fbytes(a)
            inp.meta['b'] = a
        return inp
    for name, setup, op in (('fcom m32fp', ['fld ' + MA], ['fcom ' + MB32]), ('fcom m64fp', ['fld ' + MA], ['fcom ' + MB64]),
                            ('fcomp m32fp', ['fld ' + MA], ['fcomp ' + MB32]), ('fcomp m64fp', ['fld ' + MA], ['fcomp ' + MB64]),
                            ('fcom st0,sti', ['fld ' + MB64, 'fld ' + MA], ['fcom st(1)']),
                            ('fcomp st0,sti', ['fld ' + MB64, 'fld ' + MA], ['fcomp st(1)']),
                            ('fcompp', ['fld ' + MB64, 'fld ' + MA], ['fcompp']),
                            ('fucom st0,sti', ['fld ' + MB64, 'fld ' + MA], ['fucom st(1)']),
                            ('fucomp st0,sti', ['fld ' + MB64, 'fld ' + MA], ['fucomp st(1)']),
                            ('fucompp', ['fld ' + MB64, 'fld ' + MA], ['fucompp']),
                            ('ficom m32int', ['fld ' + MA], ['ficom ' + MC32]), ('ficomp m16int', ['fld ' + MA], ['ficomp ' + MC16]),
                            ('ftst', ['fld ' + MA], ['ftst'])):
        S.append(x87_snip(name, setup, op, rng, dev=None, cc=CC_ALL, input_fn=eq_input,
                          observe=[] if 'p' in name.split()[0][4:] or name.endswith('pp') else OBS))
    def fxam_input(rng, pc, rc):
        return mk_input(rng, pc, rc, a=rng.choice([rand_double(rng), 1e-310, -5e-324, -0.0, math.inf, -math.nan, 1.0]))
    S.append(x87_snip('fxam', ['fld ' + MA], ['fxam'], rng, n_per_cw=4, cc=CC_ALL, input_fn=fxam_input,
                      dev=lambda inp: (FXAM, True) if inp.meta['a'] != 0 and abs(inp.meta['a']) < DBL_MIN else None))
    S.append(x87_snip('fxam empty register', [], ['fxam'], rng, n_per_cw=1, cc=CC_ALL, observe=[],
                      dev=lambda inp: (STACK, True)))
    # comparison idioms the game uses after fnstsw: test ah,0x41 / 1 / 0x40 / 5, sahf + jcc
    idioms = [('fcomp m32fp; fnstsw ax; test ah,0x41', ['fld ' + MA, 'fcomp ' + MB32, 'fnstsw ax', 'test ah, 0x41']),
              ('fcomp m64fp; fnstsw ax; test ah,1', ['fld ' + MA, 'fcomp ' + MB64, 'fnstsw ax', 'test ah, 1']),
              ('fcomp m32fp; fnstsw ax; test ah,0x40', ['fld ' + MA, 'fcomp ' + MB32, 'fnstsw ax', 'test ah, 0x40']),
              ('fcomp m32fp; fnstsw ax; test ah,5', ['fld ' + MA, 'fcomp ' + MB32, 'fnstsw ax', 'test ah, 5']),
              ('fcompp; fnstsw ax; sahf', ['fld ' + MB64, 'fld ' + MA, 'fcompp', 'fnstsw ax', 'sahf']),
              ('fcom st1; fnstsw ax; sahf', ['fld ' + MB64, 'fld ' + MA, 'fcom st(1)', 'fnstsw ax', 'sahf', 'fstp st(0)', 'fstp st(0)']),
              ('ftst; fnstsw ax; test ah,0x41', ['fld ' + MA, 'ftst', 'fnstsw ax', 'test ah, 0x41', 'fstp st(0)'])]
    for name, seq in idioms:
        for cc in (['e', 'ne', 'p', 'np'] if 'test' in name else ['a', 'ae', 'b', 'be', 'e', 'ne', 'p', 'np']):
            ins = [eq_input(rng, pc, rc) for pc, rc in ((53, 0), (24, 0), (64, 0)) for _ in range(12)]
            for inp in ins:
                inp.mem[0:4] = struct.pack('<I', 0x202 | (rng.getrandbits(12) & ARITH))
            S.append(Snippet('x87/idiom %s; j%s' % (name, cc), 'x87',
                             ['fninit', 'fldcw word ptr ds:[%#x]' % CWA] + seq +
                             ['j%s {L}t' % cc, 'mov edi, 1', 'jmp {L}e', '{L}t:', 'mov edi, 2', '{L}e:', 'fninit',
                              'and eax, 0xffff4700'],     # keep C0-C3 of the status word in ax
                             ins, MEM, check=lambda s, i, o, l: check_int(s, i, o, l)))
            for inp in ins:
                inp.meta['defined'] = 0x45 if 'sahf' in name else ARITH & ~0x10   # sahf: CF PF ZF from C0 C2 C3
    # --- control and status words, state
    def cw_input(rng, pc, rc):
        return mk_input(rng, pc, rc, cwv=rng.choice([0x027F, 0x037F, 0x007F, 0x0C7F, 0x0E3F, 0x1372, 0x023F, 0x0000, 0xFFFF]))
    S.append(x87_snip('fldcw/fnstcw', [], ['fnstcw word ptr ds:[%#x]' % CWO], rng, n_per_cw=1, dev=None, observe=[],
                      stores=[(CWO, 'cw')], input_fn=cw_input, cws=[(53, 0)] * 9))
    S.append(x87_snip('fnclex / fninit / wait', ['fld ' + MA], ['wait', 'fnclex', 'fld1', 'fninit', 'fld ' + MB64], rng,
                      dev=None))
    S.append(x87_snip('fnstsw r16 after fcom', ['fld ' + MA], ['fcom ' + MB64, 'fnstsw ax', 'and eax, 0x4700'], rng, dev=None,
                      regs=(0,), input_fn=eq_input))
    S.append(x87_snip('fincstp / fdecstp / ffree', ['fld ' + MA, 'fld ' + MB64], ['fincstp', 'fdecstp', 'ffree st(3)'], rng,
                      dev=None))
    S.append(x87_snip('fnsave / frstor round trip', ['fld ' + MA, 'fld ' + MB64],
                      ['fnsave ds:[%#x]' % (DATA + 0x100), 'fld1', 'fld1', 'frstor ds:[%#x]' % (DATA + 0x100), 'faddp st(1), st'],
                      rng))
    S.append(x87_snip('fnsave tag word', ['fld ' + MA, 'fldz'], ['fnsave ds:[%#x]' % (DATA + 0x100),
                                                                 'mov ax, word ptr ds:[%#x]' % (DATA + 0x108),
                                                                 'frstor ds:[%#x]' % (DATA + 0x100)],
                      rng, n_per_cw=1, regs=(0,), dev=lambda inp: (STACK, True)))
    S.append(x87_snip('stack overflow (9 pushes)', [], ['fld1'] * 8 + ['fld ' + MA], rng, n_per_cw=1,
                      dev=lambda inp: (STACK, True)))
    S.append(x87_snip('stack underflow (fadd on empty)', [], ['fadd st, st(1)'], rng, n_per_cw=1,
                      dev=lambda inp: (STACK, True)))
    # --- transcendentals, single shots under every control word
    trans = lambda inp: (TRANS, True)  # noqa: E731
    S.append(x87_snip('fsin', ['fld ' + MA], ['fsin'], rng, dev=trans, cc=0x0400))
    S.append(x87_snip('fcos', ['fld ' + MA], ['fcos'], rng, dev=trans, cc=0x0400))
    S.append(x87_snip('fptan', ['fld ' + MA], ['fptan'], rng, dev=trans, cc=0x0400))
    S.append(x87_snip('fpatan', ['fld ' + MA, 'fld ' + MB64], ['fpatan'], rng, dev=trans))
    S.append(x87_snip('fyl2x', ['fld ' + MB64, 'fld ' + MA], ['fyl2x'], rng, dev=trans))
    S.append(x87_snip('f2xm1', ['fld ' + MA], ['f2xm1'], rng, dev=trans,
                      input_fn=lambda rng, pc, rc: mk_input(rng, pc, rc, a=f2xm1_arg(rng))))
    S.append(x87_snip('fscale', ['fld ' + MB64, 'fld ' + MA], ['fscale'], rng,
                      input_fn=lambda rng, pc, rc: mk_input(rng, pc, rc, *scale_pair(rng)), dev=trans))
    S.append(x87_snip('fprem', ['fld ' + MB64, 'fld ' + MA], ['fprem'], rng, dev=trans, cc=0x0400))
    S.append(x87_snip('fsin then fmul m32fp', ['fld ' + MA], ['fsin', 'fmul ' + MB32], rng, dev=trans,
                      input_fn=lambda rng, pc, rc: mk_input(rng, pc, rc, a=angle(rng))))
    # --- precision control must not round transcendental results (SDM vol. 1 8.1.5.2: it applies to
    #     add/sub/mul/div/sqrt only). Within 2^12 ulp(64-bit) ~ 2^-51 relative: libm's error, not float's.
    def tr_in(lo, hi, two=False):
        def f(rng, pc, rc):
            a = (-1) ** rng.getrandbits(1) * rng.uniform(lo, hi)
            b = (-1) ** rng.getrandbits(1) * rng.uniform(lo, hi) if two else rng.uniform(-4, 4)
            return mk_input(rng, pc, rc, a=a, b=b)
        return f
    game_cws = [(24, 0), (53, 0)]
    for name, setup, op, fn in (('fsin', ['fld ' + MA], ['fsin'], tr_in(1e-3, 1.5)),
                                ('fcos', ['fld ' + MA], ['fcos'], tr_in(1e-3, 1.5)),
                                ('fptan', ['fld ' + MA], ['fptan'], tr_in(1e-3, 1.2)),
                                ('fpatan', ['fld ' + MA, 'fld ' + MB64], ['fpatan'], tr_in(1e-3, 1e3, True)),
                                ('fyl2x', ['fld ' + MB64, 'fld ' + MA], ['fyl2x'],
                                 lambda rng, pc, rc: mk_input(rng, pc, rc, a=rng.uniform(0.5, 1e6), b=rng.uniform(-4, 4)))):
        S.append(x87_snip('precision control does not round %s' % name, setup, op, rng, n_per_cw=24, cws=game_cws,
                          input_fn=fn, dev=lambda inp: TRANS, tol=1 << 12, observe=[], stores=[(SWO, 'sw')]))
    S.append(x87_snip('precision control does not round fscale', ['fld ' + MB64, 'fld ' + MA], ['fscale'], rng,
                      n_per_cw=24, cws=game_cws, dev=lambda inp: TRANS, tol=0, observe=[], stores=[(SWO, 'sw')],
                      input_fn=lambda rng, pc, rc: mk_input(rng, pc, rc, a=rng.uniform(-1e3, 1e3),
                                                            b=float(rng.randint(-60, 60)))))
    # --- f2xm1 keeps full relative accuracy for small |x| (x87 computes 2^x - 1 directly)
    S.append(x87_snip('f2xm1 relative accuracy', ['fld ' + MA], ['f2xm1'], rng, n_per_cw=48, cws=game_cws,
                      input_fn=lambda rng, pc, rc: mk_input(rng, pc, rc, a=f2xm1_arg(rng)), dev=lambda inp: TRANS,
                      tol=1 << 13, observe=[], stores=[(SWO, 'sw')]))
    # --- 24-bit double rounding: operands wider than 24 bits, constructed ties
    def dr_input(rng, pc, rc):
        k = rng.randint(1, 1000)
        a = 1.0 + 2.0 ** -24 * (2 * rng.randint(0, 2 ** 20) + 1)
        return mk_input(rng, 24, 0, a=a, b=(2.0 ** -60) * rng.choice((1, -1)) * k)
    S.append(x87_snip('pc24 double rounding: fadd m64fp', ['fld ' + MA], ['fadd ' + MB64], rng, n_per_cw=1,
                      input_fn=dr_input, cws=[(24, 0)] * 64, dev=lambda inp: DR24))
    # --- sweeps at the game's precisions
    n_sw = 64 * (deep or 1)
    n_tr = 256 * (deep or 1)
    for pc in (53, 24, 64):
        nt = n_tr if pc != 64 else n_sw
        S.append(sweep('fsin m32fp', ['fld dword ptr [esi]'], ['fsin'], g_f32(angle), pc, rng, nt))
        S.append(sweep('fcos m32fp', ['fld dword ptr [esi]'], ['fcos'], g_f32(angle), pc, rng, nt))
        S.append(sweep('fptan m32fp', ['fld dword ptr [esi]'], ['fptan', 'fstp st(0)'], g_f32(angle), pc, rng, n_sw))
        S.append(sweep('fpatan m32fp', ['fld dword ptr [esi]', 'fld dword ptr [esi+4]'], ['fpatan'], g_2f32(pair_atan), pc,
                       rng, nt))
        S.append(sweep('fsin m32fp * m32fp', ['fld dword ptr [esi]'], ['fsin', 'fmul dword ptr [esi+4]'],
                       g_2f32(lambda r: (angle(r), r.uniform(-500, 500))), pc, rng, nt))
        S.append(sweep('fcos m32fp * m32fp', ['fld dword ptr [esi]'], ['fcos', 'fmul dword ptr [esi+4]'],
                       g_2f32(lambda r: (angle(r), r.uniform(-500, 500))), pc, rng, nt))
        S.append(sweep('fsqrt m32fp', ['fld dword ptr [esi]'], ['fsqrt'], g_f32(positive), pc, rng, n_sw, exact=pc != 64,
                       cls=PC64))
        S.append(sweep('fyl2x m64fp', ['fld qword ptr [esi+8]', 'fld qword ptr [esi]'], ['fyl2x'],
                       g_2f64(lambda r: (positive(r), r.uniform(-4, 4))), pc, rng, n_sw))
        S.append(sweep('f2xm1 m64fp', ['fld qword ptr [esi]'], ['f2xm1'], g_2f64(lambda r: (f2xm1_arg(r), 0.0)), pc, rng, n_sw))
        S.append(sweep('fscale m64fp', ['fld qword ptr [esi+8]', 'fld qword ptr [esi]'], ['fscale', 'fstp st(1)'],
                       g_2f64(scale_pair), pc, rng, n_sw))
        S.append(sweep('pow x^y (fyl2x f2xm1 fscale)', ['fld qword ptr [esi+8]', 'fld qword ptr [esi]'],
                       ['fyl2x', 'fld st(0)', 'frndint', 'fsub st(1), st', 'fxch st(1)', 'f2xm1', 'fld1', 'faddp st(1), st',
                        'fscale', 'fstp st(1)'], g_2f64(pow_pair), pc, rng, n_sw))
        # structured angles where exact-integer results arise: degrees and 2*pi*k/2^n, computed in a
        # register (fild k; fmul m64 step) or loaded as m32, times integer radii (fimul)
        def deg(r):
            if r.random() < 0.5:
                k, step = r.randint(-720, 720), math.pi / 180
            else:
                n = r.choice((6, 8, 10, 12, 16))
                k, step = r.randrange(0, 1 << n), 2 * math.pi / (1 << n)
            return struct.pack('<iid', k, r.randint(1, 1000), step)

        def deg32(r):
            k, rad, step = struct.unpack('<iid', deg(r))
            return fbytes(k * step) + struct.pack('<i', rad) + b'\0' * 8
        for opn in ('fsin', 'fcos'):
            S.append(sweep('%s(k*step) * int r' % opn, ['fild dword ptr [esi]', 'fmul qword ptr [esi+8]'],
                           [opn, 'fimul dword ptr [esi+4]'], deg, pc, rng, nt))
            S.append(sweep('%s(m32 angle) * int r' % opn, ['fld dword ptr [esi]'], [opn, 'fimul dword ptr [esi+4]'],
                           deg32, pc, rng, nt))
    S += game_shape_sweeps(rng)
    return S


def game_shape_sweeps(rng):
    """int(A * sin(k * step)) exactly as mbr.exe computes it at its nine fsin -> _ftol sites
    (fild k; fmul m32 step; fsin; fmul m64 A; _ftol), for every k in [-65536, 65536). The step
    (0x473348) and amplitudes (0x473350/58/70, 0x473408/10) are read from the user's exe at run
    time, so nothing derived from the game is stored in the tests; skipped without the exe."""
    from lib.harness import game_exe, Input
    exe = game_exe()
    if not exe:
        return []
    sys_path_added = False
    from mbrecomp.pe import load_pe
    pe = load_pe(exe)
    step = pe.bytes_at(0x473348, 4)
    amps = [(a, pe.bytes_at(a, 8)) for a in (0x473350, 0x473358, 0x473370, 0x473408, 0x473410)]
    out = []
    for pc in (53, 24):
        for addr, amp in amps:
            lines = ['fninit', 'fldcw word ptr ds:[%#x]' % CWA, 'mov esi, %#x' % SW_IN, 'mov edi, %#x' % SW_OUT,
                     'mov ecx, %d' % SWEEP_N, '{L}l:', 'fild dword ptr [esi]', 'fmul dword ptr ds:[%#x]' % (DATA + 0x10),
                     'fsin', 'fmul qword ptr ds:[%#x]' % (DATA + 0x18), 'fld st(0)', 'fstp tbyte ptr [edi]',
                     # _ftol: truncate through fistp under round-toward-zero
                     'fnstcw word ptr ds:[%#x]' % (DATA + 0x20), 'mov ax, word ptr ds:[%#x]' % (DATA + 0x20), 'or ah, 0xc',
                     'mov word ptr ds:[%#x], ax' % (DATA + 0x22), 'fldcw word ptr ds:[%#x]' % (DATA + 0x22),
                     'fistp qword ptr [edi+10]', 'fldcw word ptr ds:[%#x]' % (DATA + 0x20),
                     'add esi, 16', 'add edi, 24', 'dec ecx', 'jnz {L}l', 'ret']
            ins = []
            for base in range(-65536, 65536, SWEEP_N):
                m = bytearray(SW_MEM)
                m[0:4] = struct.pack('<I', 0x202)
                m[8:10] = struct.pack('<H', cw(pc, 0))
                m[0x10:0x14] = step
                m[0x18:0x20] = amp
                for j in range(SWEEP_N):
                    m[0x100 + 16 * j:0x104 + 16 * j] = struct.pack('<i', base + j)
                ins.append(Input([0] * 8, m, {'pc': pc, 'rc': 0}))
            key = 'game int(A*sin(k*step)) A@%#x PC%d' % (addr, pc)
            out.append(Snippet('x87/sweep %s' % key, 'x87', lines, ins, SW_MEM, wrap=False, check=sweep_check,
                               meta={'key': key, 'exact': False, 'cls': TRANS, 'ftol': True}))
    return out


def summarize(sel):
    out = []
    if KNOWN_BY_CW:
        out.append('  known x87 deviations by control word (inputs): game words are PC53/RC0 (Wine, 0x027F) and PC24/RC0')
        out.append('  (Windows Direct3D 7 without FPUPRESERVE, 0x007F)')
        for cls in sorted(KNOWN_BY_CW):
            d = KNOWN_BY_CW[cls]
            game = d.get((53, 0), 0) + d.get((24, 0), 0)
            out.append('    %-78s PC53/RC0 %4d  PC24/RC0 %4d  other %5d' % (cls, d.get((53, 0), 0), d.get((24, 0), 0),
                                                                          sum(d.values()) - game))
        out.append('')
    if not SWEEP_STATS:
        return out
    out += ['  %-34s %8s %9s %24s %30s  %s' % ('sweep (instruction, precision)', 'values', 'm80 diff', 'm64 diff: rate, max ulp',
                                              'm32 diff: rate, max ulp, 95% bound', 'flips: trunc round sign')]
    for key in sorted(SWEEP_STATS):
        st = SWEEP_STATS[key]
        n = st['n']
        if not n:
            continue
        b32 = (3.0 / n) if st['f32'] == 0 else None
        if st.get('ftol'):
            out.append('  %-34s %8d %8.2f%% %24s %30s  %5d   (truncated results that differ; 95%% bound %s)' % (
                key, n, 100.0 * st['f80'] / n, 'n/a', 'n/a', st['trunc'],
                '< %.4f%%' % (300.0 / n) if st['trunc'] == 0 else '%.4f%%' % (100.0 * st['trunc'] / n)))
            continue
        out.append('  %-34s %8d %8.2f%% %15.4f%% %6d %15.5f%% %3d %-9s  %5d %5d %5d' % (
            key, n, 100.0 * st['f80'] / n, 100.0 * st['f64'] / n, st['u64'], 100.0 * st['f32'] / n, st['u32'],
            ('< %.4f%%' % (100 * b32)) if b32 is not None else '', st['trunc'], st['round'], st['sign']))
    out.append('  (m80 diff: lifted 80-bit result != oracle; max m80 distance in 64-bit-mantissa ulps:')
    out.append('   ' + ', '.join('%s %.3g' % (k, SWEEP_STATS[k]['u80']) for k in sorted(SWEEP_STATS)) + ')')
    ex = [(k, SWEEP_STATS[k]['ex']) for k in sorted(SWEEP_STATS) if SWEEP_STATS[k]['ex']]
    for k, e in ex[:12]:
        out.append('  first m32 difference, %s: %s' % (k, e))
    for k in sorted(SWEEP_STATS):
        if SWEEP_STATS[k]['flip_ex']:
            out.append('  first integer/sign flip, %s: %s' % (k, SWEEP_STATS[k]['flip_ex']))
    return out
