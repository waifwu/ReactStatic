"""Checks of the oracle itself (Wine running 32-bit x86 through Rosetta 2), against
answers that do not come from the lifter or from a model of x87:

  * integer results and flags worked out by hand from the SDM definitions;
  * a divide by zero must raise an exception (0xC0000094);
  * 1/3 stored as 80 bits under all three precisions and four rounding modes, against
    hand-derived mantissas (...AAAB, ...A800, AAAAAB...);
  * sqrt(2) and pi (fldpi) to 64 bits under every rounding mode, and fild of 2^63-1
    under 24-bit precision (precision control must not apply to loads and constants);
  * 1 + 2^-60 under each precision (exact at 64, rounds to 1 at 53 and 24).

Only the oracle is checked here; the lifted side is compared in the other groups. The
transcendentals are reported, not checked: fsin(1), fsin(pi as a double), fcos(1),
fpatan(1, 1) and fsin(1) under 24-bit precision are measured against exact values
computed from series, and the classic Intel result for sin(double pi)
(1.2246063538223773e-16, from x87's 66-bit pi; the true value is
1.2246467991473532e-16) tells whether the oracle reproduces Intel's argument reduction.
"""
import struct
from fractions import Fraction

from lib.harness import Snippet, make_input, DATA, XOUT, CF, PF, AF, ZF, SF, OF
from lib.fp import F80, cw, ulp80

RESULTS = {}     # name -> list of (label, oracle F80)


def mem_with(values, size=0x80, flags=0x202):
    m = bytearray(size)
    m[0:4] = struct.pack('<I', flags)
    for off, b in values:
        m[off:off + len(b)] = b
    return m


def check_oracle_int(expect_regs, expect_flags, flag_mask):
    def chk(snip, inp, o, l):
        if o.status != 0:
            return ('fail', 'ORACLE trapped (%08x)' % o.regs[0])
        bad = ['%s=%08x expected %08x' % (n, o.regs[i], v) for n, i, v in expect_regs if o.regs[i] != v]
        f = struct.unpack_from('<I', o.mem, 4)[0]
        if (f ^ expect_flags) & flag_mask:
            bad.append('flags %03x expected %03x (mask %03x)' % (f & flag_mask, expect_flags, flag_mask))
        return ('fail', 'ORACLE ' + '; '.join(bad)) if bad else None
    return chk


def check_oracle_trap(code):
    def chk(snip, inp, o, l):
        if o.status != 1 or o.regs[0] != code:
            return ('fail', 'ORACLE status %d code %08x, expected exception %08x' % (o.status, o.regs[0], code))
        return None
    return chk


def check_oracle_f80(expected_hex):
    """expected_hex: 'eeee:mmmmmmmmmmmmmmmm' per input index (inp.meta['expect'])."""
    def chk(snip, inp, o, l):
        if o.status != 0:
            return ('fail', 'ORACLE trapped')
        got = o.mem[XOUT - DATA:XOUT - DATA + 10]
        v = F80(got)
        RESULTS.setdefault(snip.name, []).append((inp.meta.get('label', ''), v))
        exp = inp.meta.get('expect')
        if exp is None:
            return None
        e, m = exp.split(':')
        if v.exp | (v.sign << 15) != int(e, 16) or v.man != int(m, 16):
            return ('fail', 'ORACLE %04x:%016x expected %s (%s)' % (v.exp | (v.sign << 15), v.man, exp, inp.meta.get('label')))
        return None
    return chk


def exact_sin(x, terms=40):
    s, t = Fraction(0), Fraction(x)
    for k in range(terms):
        s += t
        t = -t * x * x / ((2 * k + 2) * (2 * k + 3))
    return s


def exact_cos(x, terms=40):
    s, t = Fraction(0), Fraction(1)
    for k in range(terms):
        s += t
        t = -t * x * x / ((2 * k + 1) * (2 * k + 2))
    return s


def exact_atan(x, terms=400):
    # atan(1) = pi/4 via Machin, which is all this check needs
    def at(inv):
        s, t, k = Fraction(0), Fraction(1, inv), 0
        while k < terms:
            s += t / (2 * k + 1) * (1 if k % 2 == 0 else -1)
            t /= inv * inv
            k += 1
        return s
    return 4 * at(5) - at(239)


PI = 4 * exact_atan(1)
PI = Fraction(round(PI * 2 ** 300), 2 ** 300)


def make(rng):
    S = []
    # --- integer known answers: (body, regs in, expected regs, expected flags, compared flags)
    ints = [
        ('add al, 1 (0x7f)', 'add al, 1', {0: 0x7F}, [('eax', 0, 0x80)], OF | SF | AF, CF | PF | AF | ZF | SF | OF),
        ('sub eax, 1 (0)', 'sub eax, 1', {0: 0}, [('eax', 0, 0xFFFFFFFF)], CF | PF | AF | SF, CF | PF | AF | ZF | SF | OF),
        ('shl eax, 1 (0x80000000)', 'shl eax, 1', {0: 0x80000000}, [('eax', 0, 0)], CF | PF | ZF | OF, CF | PF | ZF | SF | OF),
        ('rcr eax, 1 (1, CF=1)', 'stc\nrcr eax, 1', {0: 1}, [('eax', 0, 0x80000000)], CF | OF, CF | OF),
        ('mul ebx (ffffffff^2)', 'mul ebx', {0: 0xFFFFFFFF, 3: 0xFFFFFFFF}, [('eax', 0, 1), ('edx', 2, 0xFFFFFFFE)], CF | OF, CF | OF),
        ('idiv ebx (-7/2)', 'idiv ebx', {0: 0xFFFFFFF9, 2: 0xFFFFFFFF, 3: 2}, [('eax', 0, 0xFFFFFFFD), ('edx', 2, 0xFFFFFFFF)], 0, 0),
        ('sar eax, 31 (0x80000000)', 'sar eax, 31', {0: 0x80000000}, [('eax', 0, 0xFFFFFFFF)], PF | SF, CF | PF | ZF | SF),
        ('neg eax (0x80000000)', 'neg eax', {0: 0x80000000}, [('eax', 0, 0x80000000)], CF | PF | SF | OF, CF | PF | AF | ZF | SF | OF),
        ('inc al keeps CF', 'stc\ninc al', {0: 0xFF}, [('eax', 0, 0)], CF | PF | AF | ZF, CF | PF | AF | ZF | SF | OF),
    ]
    for name, body, regs, er, ef, fm in ints:
        r = [0] * 8
        for i, v in regs.items():
            r[i] = v
        S.append(Snippet('oracle/' + name, 'oracle', body, [make_input(rng, 0x40, regs=r, flags=0x202)],
                         check=check_oracle_int(er, ef, fm)))
    S.append(Snippet('oracle/div by zero traps', 'oracle', 'div ebx', [make_input(rng, 0x40, regs=[1, 0, 0, 0, 0, 0, 0, 0])],
                     check=check_oracle_trap(0xC0000094)))
    # --- 1/3 under every PC and RC (hand-derived mantissas)
    third = {(64, 0): 'AAAAAAAAAAAAAAAB', (64, 1): 'AAAAAAAAAAAAAAAA', (64, 2): 'AAAAAAAAAAAAAAAB', (64, 3): 'AAAAAAAAAAAAAAAA',
             (53, 0): 'AAAAAAAAAAAAA800', (53, 1): 'AAAAAAAAAAAAA800', (53, 2): 'AAAAAAAAAAAAB000', (53, 3): 'AAAAAAAAAAAAA800',
             (24, 0): 'AAAAAB0000000000', (24, 1): 'AAAAAA0000000000', (24, 2): 'AAAAAB0000000000', (24, 3): 'AAAAAA0000000000'}
    ins = []
    for (pc, rc), m in sorted(third.items()):
        ins.append(make_input(rng, 0x80, flags=0x202, mem=mem_with([(8, struct.pack('<H', cw(pc, rc))),
                                                                    (0x10, struct.pack('<d', 3.0))]),
                              meta={'expect': '3FFD:' + m, 'label': 'PC%d RC%d' % (pc, rc)}))
    S.append(Snippet('oracle/1/3 per precision and rounding', 'oracle',
                     'fninit\nfldcw word ptr ds:[%#x]\nfld1\nfld qword ptr ds:[%#x]\nfdivp st(1), st\nfstp tbyte ptr ds:[%#x]\nret'
                     % (DATA + 8, DATA + 0x10, XOUT), ins, 0x80, wrap=False, check=check_oracle_f80(None)))
    # --- sqrt(2) at PC64 per RC; fldpi per RC and PC (PC must not matter)
    sq = {0: 'B504F333F9DE6484', 1: 'B504F333F9DE6484', 2: 'B504F333F9DE6485', 3: 'B504F333F9DE6484'}
    ins = [make_input(rng, 0x80, flags=0x202, mem=mem_with([(8, struct.pack('<H', cw(64, rc))), (0x10, struct.pack('<d', 2.0))]),
                      meta={'expect': '3FFF:' + m, 'label': 'RC%d' % rc}) for rc, m in sq.items()]
    S.append(Snippet('oracle/sqrt(2) at 64-bit precision', 'oracle',
                     'fninit\nfldcw word ptr ds:[%#x]\nfld qword ptr ds:[%#x]\nfsqrt\nfstp tbyte ptr ds:[%#x]\nret'
                     % (DATA + 8, DATA + 0x10, XOUT), ins, 0x80, wrap=False, check=check_oracle_f80(None)))
    pi = {0: 'C90FDAA22168C235', 1: 'C90FDAA22168C234', 2: 'C90FDAA22168C235', 3: 'C90FDAA22168C234'}
    ins = [make_input(rng, 0x80, flags=0x202, mem=mem_with([(8, struct.pack('<H', cw(pc, rc)))]),
                      meta={'expect': '4000:' + m, 'label': 'PC%d RC%d' % (pc, rc)}) for rc, m in pi.items() for pc in (24, 53, 64)]
    S.append(Snippet('oracle/fldpi per rounding (any precision)', 'oracle',
                     'fninit\nfldcw word ptr ds:[%#x]\nfldpi\nfstp tbyte ptr ds:[%#x]\nret' % (DATA + 8, XOUT),
                     ins, 0x80, wrap=False, check=check_oracle_f80(None)))
    ins = [make_input(rng, 0x80, flags=0x202, mem=mem_with([(8, struct.pack('<H', cw(pc, 0))), (0x10, struct.pack('<q', 2**63 - 1))]),
                      meta={'expect': '403D:FFFFFFFFFFFFFFFE', 'label': 'PC%d' % pc}) for pc in (24, 53, 64)]
    S.append(Snippet('oracle/fild m64 2^63-1 (precision control does not apply)', 'oracle',
                     'fninit\nfldcw word ptr ds:[%#x]\nfild qword ptr ds:[%#x]\nfstp tbyte ptr ds:[%#x]\nret' % (DATA + 8, DATA + 0x10, XOUT),
                     ins, 0x80, wrap=False, check=check_oracle_f80(None)))
    tiny = {64: '8000000000000008', 53: '8000000000000000', 24: '8000000000000000'}
    ins = [make_input(rng, 0x80, flags=0x202, mem=mem_with([(8, struct.pack('<H', cw(pc, 0))), (0x10, struct.pack('<d', 2.0 ** -60))]),
                      meta={'expect': '3FFF:' + m, 'label': 'PC%d' % pc}) for pc, m in tiny.items()]
    S.append(Snippet('oracle/1 + 2^-60 per precision', 'oracle',
                     'fninit\nfldcw word ptr ds:[%#x]\nfld1\nfadd qword ptr ds:[%#x]\nfstp tbyte ptr ds:[%#x]\nret' % (DATA + 8, DATA + 0x10, XOUT),
                     ins, 0x80, wrap=False, check=check_oracle_f80(None)))
    # --- transcendentals: measured, not checked
    pid = 3.141592653589793
    for name, op, x, pc in (('fsin(1)', 'fsin', 1.0, 64), ('fsin(1) at PC24', 'fsin', 1.0, 24), ('fcos(1)', 'fcos', 1.0, 64),
                            ('fsin(double pi)', 'fsin', pid, 64), ('fsin(1e10)', 'fsin', 1e10, 64)):
        S.append(Snippet('oracle/info %s' % name, 'oracle',
                         'fninit\nfldcw word ptr ds:[%#x]\nfld qword ptr ds:[%#x]\n%s\nfstp tbyte ptr ds:[%#x]\nret' % (DATA + 8, DATA + 0x10, op, XOUT),
                         [make_input(rng, 0x80, flags=0x202, mem=mem_with([(8, struct.pack('<H', cw(pc, 0))), (0x10, struct.pack('<d', x))]),
                                     meta={'label': name, 'x': x, 'op': op})], 0x80, wrap=False, check=check_oracle_f80(None)))
    S.append(Snippet('oracle/info fpatan(1,1)', 'oracle',
                     'fninit\nfldcw word ptr ds:[%#x]\nfld1\nfld1\nfpatan\nfstp tbyte ptr ds:[%#x]\nret' % (DATA + 8, XOUT),
                     [make_input(rng, 0x80, flags=0x202, mem=mem_with([(8, struct.pack('<H', cw(64, 0)))]), meta={'label': 'atan(1)'})],
                     0x80, wrap=False, check=check_oracle_f80(None)))
    return S


def summarize(sel):
    out = []
    for s, o, l in sel:
        if not s.name.startswith('oracle/info'):
            continue
        inp = s.inputs[0]
        v = F80(o[0].mem[XOUT - DATA:XOUT - DATA + 10])
        if 'atan' in s.name:
            exact = PI / 4
        else:
            x = Fraction(inp.meta['x'])
            if x > 1000:          # sin(1e10): reduce exactly with a long pi series
                k = (x / (2 * PI)).__floor__()
                x = x - 2 * PI * k
            exact = exact_sin(x) if inp.meta['op'] == 'fsin' else exact_cos(x)
        from lib.fp import round_frac
        ex = round_frac(exact, 64, -16382, 0)
        d = abs(v.frac() - ex) / (abs(ex) / 2 ** 63)
        out.append('  %-24s oracle %s; correctly rounded %r; difference %.3g ulp(64-bit)%s' % (
            s.name[len('oracle/info '):], v, float(ex), float(d),
            '' if 'double pi' not in s.name else
            ' -> %s' % ('Intel-style 66-bit pi reduction (1.2246063538223773e-16)'
                        if abs(float(v.frac()) - 1.2246063538223773e-16) < 1e-25 else
                        'NOT the Intel result 1.2246063538223773e-16')))
    return out
