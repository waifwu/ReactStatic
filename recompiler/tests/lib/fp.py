"""x87 value helpers: 80-bit extended decode/encode, fnsave images, exact distances.

Values are handled as exact rationals (fractions.Fraction) or as (sign, mantissa,
exponent) integers, never through host floats, so a measurement never adds rounding of
its own.
"""
import math
import struct
from fractions import Fraction

PC_BITS = {0: 24, 2: 53, 3: 64}
RC_NAMES = {0: 'nearest', 1: 'down', 2: 'up', 3: 'chop'}


def cw(pc, rc):
    """Control word with all exceptions masked."""
    return 0x007F | ({24: 0, 53: 2, 64: 3}[pc] << 8) | (rc << 10)


class F80:
    __slots__ = ('sign', 'exp', 'man')

    def __init__(self, b):
        self.man = int.from_bytes(b[0:8], 'little')
        se = int.from_bytes(b[8:10], 'little')
        self.sign = se >> 15
        self.exp = se & 0x7FFF

    @property
    def is_nan(self):
        return self.exp == 0x7FFF and (self.man & 0x7FFFFFFFFFFFFFFF) != 0

    @property
    def is_inf(self):
        return self.exp == 0x7FFF and (self.man & 0x7FFFFFFFFFFFFFFF) == 0

    @property
    def is_finite(self):
        return self.exp != 0x7FFF

    def frac(self):
        """Exact value (finite only)."""
        e = (self.exp if self.exp else 1) - 16383 - 63
        v = Fraction(self.man) * (Fraction(2) ** e)
        return -v if self.sign else v

    def __repr__(self):
        if self.is_nan:
            return '%sNaN(%016x)' % ('-' if self.sign else '+', self.man)
        if self.is_inf:
            return '-inf' if self.sign else '+inf'
        try:
            return '%r[%04x:%016x]' % (float(self.frac()), self.exp | (self.sign << 15), self.man)
        except OverflowError:
            return '%s2^%d[%04x:%016x]' % ('-' if self.sign else '', self.exp - 16383, self.exp | (self.sign << 15), self.man)


def ulp80(a, b):
    """Distance between two finite extended values in units of the 64-bit mantissa's last
    place at the larger magnitude (None if either is not finite)."""
    if not (a.is_finite and b.is_finite):
        return None
    fa, fb = a.frac(), b.frac()
    if fa == fb:
        return 0
    m = max(abs(fa), abs(fb))
    e = m.numerator.bit_length() - m.denominator.bit_length()
    if Fraction(2) ** e > m:
        e -= 1
    while Fraction(2) ** (e + 1) <= m:
        e += 1
    unit = Fraction(2) ** (max(e, -16382) - 63)
    return float(abs(fa - fb) / unit)


def round_frac(v, mant_bits, emin, rc):
    """Round an exact rational to a binary format with mant_bits significant bits and
    minimum normal exponent emin (subnormals below), with x87 rounding control rc.
    Returns the rounded Fraction, or +-inf on overflow handled by the caller."""
    if v == 0:
        return v
    s = -1 if v < 0 else 1
    a = abs(v)
    e = a.numerator.bit_length() - a.denominator.bit_length()
    if Fraction(2) ** e > a:
        e -= 1
    while Fraction(2) ** (e + 1) <= a:
        e += 1
    q = max(e, emin) - (mant_bits - 1)
    unit = Fraction(2) ** q
    n = a / unit
    lo = math.floor(n)
    rem = n - lo
    if rem == 0:
        r = lo
    elif rc == 0:
        r = lo + 1 if rem > Fraction(1, 2) or (rem == Fraction(1, 2) and lo % 2 == 1) else lo
    elif rc == 3:
        r = lo
    elif rc == 1:                       # toward -inf
        r = lo if s > 0 else lo + 1
    else:                               # toward +inf
        r = lo + 1 if s > 0 else lo
    return s * r * unit


def frac_to_double_bits(v, rc=0):
    """Round an exact rational to IEEE double (bits), x87 rounding control rc."""
    r = round_frac(v, 53, -1022, rc)
    if abs(r) >= Fraction(2) ** 1024:
        inf_ok = rc == 0 or (rc == 2 and r > 0) or (rc == 1 and r < 0)
        if inf_ok:
            return 0x7FF0000000000000 | (0x8000000000000000 if r < 0 else 0)
        mx = struct.unpack('<Q', struct.pack('<d', 1.7976931348623157e308))[0]
        return mx | (0x8000000000000000 if r < 0 else 0)
    return struct.unpack('<Q', struct.pack('<d', float(r)))[0]


def double_bits(x):
    return struct.unpack('<Q', struct.pack('<d', x))[0]


def bits_double(b):
    return struct.unpack('<d', struct.pack('<Q', b))[0]


def f32_bits(x):
    return struct.unpack('<I', struct.pack('<f', x))[0]


def ulp_double(a_bits, b_bits):
    """Distance in doubles between two double bit patterns (same-sign ordering)."""
    def key(b):
        return -(b & 0x7FFFFFFFFFFFFFFF) if b >> 63 else b
    return abs(key(a_bits) - key(b_bits))


def ulp_float(a_bits, b_bits):
    def key(b):
        return -(b & 0x7FFFFFFF) if b >> 31 else b
    return abs(key(a_bits) - key(b_bits))


def is_nan64(b):
    return (b >> 52) & 0x7FF == 0x7FF and b & 0xFFFFFFFFFFFFF


def is_nan32(b):
    return (b >> 23) & 0xFF == 0xFF and b & 0x7FFFFF


class FSave:
    """A 108-byte fnsave image (32-bit protected mode layout)."""

    def __init__(self, b):
        self.cw, self.sw, self.tw = (struct.unpack_from('<H', b, o)[0] for o in (0, 4, 8))
        self.top = (self.sw >> 11) & 7
        self.st = [F80(b[28 + 10 * i:38 + 10 * i]) for i in range(8)]

    def valid(self, i):
        """ST(i) is not tagged empty."""
        phys = (self.top + i) & 7
        return ((self.tw >> (2 * phys)) & 3) != 3

    def depth(self):
        return sum(1 for i in range(8) if self.valid(i))


def f80_trunc(v):
    """Integer part toward zero of a finite extended value (None if not finite)."""
    if not v.is_finite:
        return None
    sh = (v.exp if v.exp else 1) - 16383 - 63
    n = v.man << sh if sh >= 0 else v.man >> -sh
    return -n if v.sign else n


def f80_round(v):
    """Nearest integer, ties to even (None if not finite)."""
    if not v.is_finite:
        return None
    sh = (v.exp if v.exp else 1) - 16383 - 63
    if sh >= 0:
        n = v.man << sh
    else:
        k = -sh
        n = v.man >> k
        rem = v.man & ((1 << k) - 1) if k < 200 else v.man
        half = 1 << (k - 1) if k < 200 else None
        if half is not None and (rem > half or (rem == half and n & 1)):
            n += 1
    return -n if v.sign else n


def f80_sign(v):
    if v.is_nan:
        return 2
    if v.exp == 0 and v.man == 0:
        return 0
    return -1 if v.sign else 1
