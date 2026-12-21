# SPDX-License-Identifier: MIT
"""The on-console FP self-test's expectations (xbox/runtime/fpselftest.h), computed in exact arithmetic
(fractions) as the Broadway manual gives each instruction (IBM's Broadway RISC Microprocessor User's Manual):
IEEE 754 round to nearest even for the arithmetic, a single-precision result rounded once (fmadds: "the
result is rounded to single-precision", the product not rounded first), psq_st's "round toward zero" and its
saturation, +Inf and a NaN with a 0 sign bit to the type's largest, -Inf and a NaN with a 1 to its least
(p108), psq_l's I * 2^-S, the estimates "correct to a precision of one part in 4096".

Each case carries up to two other models it may match instead, named in the console's line, so a
difference says what the Gekko does: two roundings (the product rounded to single first, as two
instructions; or the sum rounded to double, then to single), FPSCR[NI]'s flush of a denormal result to
zero, a double stored by stfs rounded rather than cut, and the host emulator's estimate
(xbox/tests/gpu/vsh_ps_emulate.py's emu_frsqrte, which came from Dolphin and is not yet console truth).

    fptrace_check.py selftest-table > xbox/runtime/fpselftest_cases.inc
"""
import math
import random
import re
import struct
from fractions import Fraction

# ---- formats ------------------------------------------------------------------------------------------------------

F32, F64 = (24, -126, 128), (53, -1022, 1024)  # (precision, the least normal exponent, the overflow exponent)
QNAN64 = 0x7FF8000000000000


def d2b(x):
    return struct.unpack("<Q", struct.pack("<d", x))[0]


def b2d(b):
    return struct.unpack("<d", struct.pack("<Q", b))[0]


def f2b(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def b2f(b):
    return struct.unpack("<f", struct.pack("<I", b))[0]


def s2d(bits32):
    """a single's bits as the double an FPR holds (exact, a NaN's payload kept in its high bits)"""
    sign = bits32 >> 31
    e = (bits32 >> 23) & 0xFF
    m = bits32 & 0x7FFFFF
    if e == 0xFF:
        return (sign << 63) | (0x7FF << 52) | (m << 29)
    return d2b(b2f(bits32))


def d2s_cut(bits64):
    """a double's single as stfs writes a value in single range: its mantissa cut (no rounding)"""
    sign = bits64 >> 63
    e = (bits64 >> 52) & 0x7FF
    if e == 0x7FF:
        return (sign << 31) | (0xFF << 23) | ((bits64 >> 29) & 0x7FFFFF)
    if e == 0 and (bits64 & ((1 << 52) - 1)) == 0:
        return sign << 31
    assert 897 <= e <= 1150, "stfs of a value out of the single's normal range"
    return (sign << 31) | ((e - 896) << 23) | ((bits64 >> 29) & 0x7FFFFF)


class V:
    """a value: a Fraction with its sign (for zeros), an infinity, or a NaN (its double bits)"""

    def __init__(self, kind, q=Fraction(0), neg=False, nan=0):
        self.kind, self.q, self.neg, self.nan = kind, q, neg, nan

    @staticmethod
    def of(bits64):
        sign = bits64 >> 63
        e = (bits64 >> 52) & 0x7FF
        m = bits64 & ((1 << 52) - 1)
        if e == 0x7FF:
            return V("nan", nan=bits64) if m else V("inf", neg=bool(sign))
        q = Fraction(m, 1 << 52) * Fraction(2) ** -1022 if e == 0 else Fraction((1 << 52) | m, 1 << 52) * Fraction(2) ** (e - 1023)
        return V("num", -q if sign else q, bool(sign))

    def is_zero(self):
        return self.kind == "num" and self.q == 0


def round_to(q, fmt, mode="near"):
    """the Fraction q rounded to the format: (sign, 'num', Fraction) or 'inf'; mode near (even), zero"""
    p, emin, emax = fmt
    neg = q < 0
    a = -q if neg else q
    if a == 0:
        return neg, "num", Fraction(0)
    e = math.floor(math.log2(a.numerator) - math.log2(a.denominator))
    while Fraction(2) ** e > a:
        e -= 1
    while Fraction(2) ** (e + 1) <= a:
        e += 1
    e = max(e, emin)
    ulp = Fraction(2) ** (e - p + 1)
    n = a / ulp
    whole = n.numerator // n.denominator
    rest = n - whole
    if mode == "near" and (rest > Fraction(1, 2) or (rest == Fraction(1, 2) and whole % 2 == 1)):
        whole += 1
    r = whole * ulp
    if r >= Fraction(2) ** emax:
        if mode == "zero":
            r = (Fraction(2) ** emax) - Fraction(2) ** (emax - p)
        else:
            return neg, "inf", None
    return neg, "num", r


def bits_of(neg, kind, r, fmt):
    """a rounded result's double bits (fmt F32: the single's value held as a double)"""
    if kind == "inf":
        return (int(neg) << 63) | (0x7FF << 52)
    if r == 0:
        return int(neg) << 63
    x = float(r) if fmt == F64 else float(r)  # (exact: r is representable)
    assert Fraction(x) == r
    return d2b(-x if neg else x)


def quiet(nan_bits):
    return nan_bits | (1 << 51)


def nan_single(nan_bits):
    """a NaN result of a single-precision instruction: its payload cut to the single's"""
    return nan_bits & ~((1 << 29) - 1)


def arith(op, a, b, c=None, fmt=F64):
    """op on V operands: 'add' a+b, 'sub' a-b, 'mul' a*c, 'div' a/b, 'madd' a*c+b, 'msub' a*c-b; IEEE's
    special cases; the result's double bits under round to nearest"""
    ops = {"add": (a, b), "sub": (a, b), "div": (a, b), "mul": (a, c), "madd": (a, b, c), "msub": (a, b, c)}[op]
    for v in ops:  # (the first NaN of frA, frB, frC, quieted)
        if v.kind == "nan":
            r = quiet(v.nan)
            return nan_single(r) if fmt == F32 else r
    if op in ("mul", "madd", "msub"):
        if (a.kind == "inf" and c.is_zero()) or (c.kind == "inf" and a.is_zero()):
            return QNAN64
        if a.kind == "inf" or c.kind == "inf":
            p = V("inf", neg=a.neg ^ c.neg)
        else:
            p = V("num", a.q * c.q, a.neg ^ c.neg)
        if op == "mul":
            if p.kind == "inf":
                return (int(p.neg) << 63) | (0x7FF << 52)
            return bits_of(*round_to(p.q, fmt), fmt) if p.q != 0 else int(p.neg) << 63
        addend = b if op == "madd" else V(b.kind, -b.q, not b.neg, b.nan)
        return add_values(p, addend, fmt)
    if op == "div":
        if (a.kind == "inf" and b.kind == "inf") or (a.is_zero() and b.is_zero()):
            return QNAN64
        if a.kind == "inf":
            return (int(a.neg ^ b.neg) << 63) | (0x7FF << 52)
        if b.kind == "inf":
            return int(a.neg ^ b.neg) << 63
        if b.is_zero():
            return (int(a.neg ^ b.neg) << 63) | (0x7FF << 52)
        return bits_of(*round_to(a.q / b.q, fmt), fmt) if a.q != 0 else int(a.neg ^ b.neg) << 63
    addend = b if op == "add" else V(b.kind, -b.q, not b.neg, b.nan)
    return add_values(a, addend, fmt)


def add_values(x, y, fmt):
    if x.kind == "inf" and y.kind == "inf":
        return QNAN64 if x.neg != y.neg else (int(x.neg) << 63) | (0x7FF << 52)
    if x.kind == "inf" or y.kind == "inf":
        z = x if x.kind == "inf" else y
        return (int(z.neg) << 63) | (0x7FF << 52)
    s = x.q + y.q
    if s == 0:
        # (exact zero: -0 only when both are -0, under round to nearest)
        return (1 << 63) if (x.neg and y.neg and x.q == 0 and y.q == 0) else 0
    return bits_of(*round_to(s, fmt), fmt)


def flush(bits64, fmt=F32):
    """FPSCR[NI]'s flush: a result below the format's normal range made a zero of its sign"""
    v = V.of(bits64)
    if v.kind == "num" and v.q != 0 and abs(v.q) < Fraction(2) ** fmt[1]:
        return bits64 & (1 << 63)
    return bits64


def is_denormal_single(bits64):
    v = V.of(bits64)
    return v.kind == "num" and v.q != 0 and abs(v.q) < Fraction(2) ** -126


# ---- the estimates: the emulator's frsqrte (vsh_ps_emulate.py's emu_frsqrte, ported) ---------------------------------

RSQRTE_BASE = [0x1a7e800, 0x17cb800, 0x1552800, 0x130c000, 0x10f2000, 0x0eff000, 0x0d2e000, 0x0b7c000,
               0x09e5000, 0x0867000, 0x06ff000, 0x05ab800, 0x046a000, 0x0339800, 0x0218800, 0x0105800,
               0x3ffa000, 0x3c29000, 0x38aa000, 0x3572000, 0x3279000, 0x2fb7000, 0x2d26000, 0x2ac0000,
               0x2881000, 0x2665000, 0x2468000, 0x2287000, 0x20c1000, 0x1f12000, 0x1d79000, 0x1bf4000]
RSQRTE_DEC = [0x568, 0x4f3, 0x48d, 0x435, 0x3e7, 0x3a2, 0x365, 0x32e, 0x2fc, 0x2d0, 0x2a8, 0x283, 0x261, 0x243, 0x226,
              0x20b, 0x7a4, 0x700, 0x670, 0x5f2, 0x584, 0x524, 0x4cc, 0x47e, 0x43a, 0x3fa, 0x3c2, 0x38e, 0x35e, 0x332,
              0x30a, 0x2e6]


def emu_frsqrte(bits64):
    """the emulator's frsqrte of a positive normal double (its bits)"""
    integral = bits64
    mantissa = integral & ((1 << 52) - 1)
    exponent = integral & (0x7FF << 52)
    low = exponent & (1 << 52)
    exponent = ((0x3FF << 52) - ((exponent - (0x3FE << 52)) // 2)) & (0x7FF << 52)
    i = (low | mantissa) >> 37
    return exponent | ((RSQRTE_BASE[i // 2048] - RSQRTE_DEC[i // 2048] * (i % 2048)) << 26)


def exact_double(fn, bits64):
    return d2b(fn(b2d(bits64)))


# ---- the cases ------------------------------------------------------------------------------------------------------

ALT = {"none": 0, "mul_add": 1, "double_fma": 2, "ni_flush": 3, "stfs_round": 4, "emulator": 5, "ps1_kept": 6,
       "exact": 7, "frc_round": 8}
# flags: an estimate (EST: the manual's 1/4096 decides when the bits are not expect's); the low 32 bits only
# (LOW32: fctiw's word); the Wii alone (PS: paired singles, psq; skipped elsewhere); observe (OBS: no
# expectation, the bits logged)
FLAGS = {"EST": 1, "LOW32": 2, "PS": 4, "OBS": 8}


class Case:
    def __init__(self, op, a=0, b=0, c=0, expect=0, alts=(), flags=(), why=""):
        self.op, self.a, self.b, self.c, self.expect = op, a, b, c, expect
        self.alts = [(k, v) for k, v in alts if v != expect][:2]
        self.flags, self.why = flags, why


def sv(x):
    """a single's value as the double an FPR holds: from a float or a bits int"""
    return s2d(x if isinstance(x, int) else f2b(x))


def pair(x0, x1):
    """a pair of singles' bits (ps0 high, ps1 low)"""
    b = lambda x: x if isinstance(x, int) else f2b(x)
    return (b(x0) << 32) | b(x1)


def single_result(op, a, b, c=0):
    """a single-precision op's result bits (as the FPR's double) and its other models"""
    va, vb, vc = V.of(a), V.of(b), V.of(c)
    expect = arith(op, va, vb, vc, F32)
    alts = []
    if op in ("madd", "msub"):
        product = arith("mul", va, vb, vc, F32)
        alts.append(("mul_add", arith("add" if op == "madd" else "sub", V.of(product), vb, None, F32)))
        twice = arith(op, va, vb, vc, F64)
        alts.append(("double_fma", arith("add", V.of(twice), V.of(0), None, F32)))
    if is_denormal_single(expect):
        alts.insert(0, ("ni_flush", flush(expect)))
    return expect, alts


def scalar_cases(rng):
    cases = []
    f = lambda op, x, y, z=0.0, why="": cases.append(scalar(op, sv(x), sv(y), sv(z), why))
    # plain sums, products and quotients, signs, zeros
    f("fadds", 1.0, 2.0)
    f("fadds", -0.0, -0.0, why="-0 + -0")
    f("fadds", -0.0, 0.0, why="-0 + +0")
    f("fsubs", 1.0, 1.0, why="x - x: +0")
    f("fmuls", -0.0, 5.0, why="-0 * x")
    f("fmuls", 3.0e38, 10.0, why="overflow")
    f("fmuls", 1.0e-30, 1.0e-30, why="underflow to 0")
    f("fdivs", 1.0, 3.0)
    f("fdivs", 1.0, 0.0, why="1/0")
    f("fdivs", 0.0, 0.0, why="0/0: the default NaN")
    f("fmuls", 0.0, math.inf, why="0 * inf: the default NaN")
    f("fadds", math.inf, -math.inf, why="inf - inf")
    f("fadds", 0x7FC12345, 1.0, why="a quiet NaN's payload kept")
    # denormals: results and operands (NI's flush shows)
    f("fmuls", 2.0 ** -70, 2.0 ** -70, why="a denormal product")
    f("fsubs", 1.5 * 2.0 ** -126, 2.0 ** -126, why="a denormal difference")
    f("fmuls", 0x00000001, 2.0 ** 30, why="a denormal operand")
    f("fadds", 0x00400000, 0x00400000, why="denormal + denormal: the least normal")
    # fused multiply-adds: cases where one rounding and two differ
    picked = 0
    while picked < 6:
        x, y, z = (b2f(f2b(rng.uniform(-4, 4) * 2.0 ** rng.randint(-3, 3))) for _ in range(3))
        expect, alts = single_result("madd", sv(x), sv(y), sv(z))  # (x * z + y, as f("fmadds", x, z, y))
        if dict(alts).get("mul_add", expect) != expect:
            picked += 1
            f("fmadds", x, z, y, why="one rounding, not the product's first")
    # (two roundings through a double differ only next to a single's tie: (1 + k 2^-12)^2 is one for k odd, and a
    # tiny addend moves the exact sum off it, which a double's rounding puts back)
    picked = 0
    for k in range(1, 64, 2):
        for tiny in (2.0 ** -80, -(2.0 ** -80)):
            x = 1.0 + k * 2.0 ** -12
            expect, alts = single_result("madd", sv(x), sv(tiny), sv(x))
            if picked < 6 and dict(alts).get("double_fma", expect) != expect:
                picked += 1
                f("fmadds", x, x, tiny, why="next to a tie: one rounding, not two through a double (k %d)" % k)
    f("fmadds", 1.0 + 2.0 ** -23, 1.0 - 2.0 ** -23, -1.0, why="(1+e)(1-e) - 1: the product's low bits")
    f("fmsubs", 1.0 + 2.0 ** -12, 1.0 + 2.0 ** -12, 1.0 + 2.0 ** -11, why="x*x - y: cancellation")
    f("fnmadds", 1.5, 2.0, 0.25)
    f("fnmsubs", 1.5, 2.0, 0.25)
    f("fmadds", 3.0e38, 10.0, -3.0e38, why="an intermediate beyond single range")
    # a single op given a double frC (not a single's value: the manual leaves it to the implementation): observed,
    # the full double's product rounded once, or frC rounded to a single first
    for x, y in ((1.0 + 2.0 ** -23, 1.0 + 2.0 ** -30 + 2.0 ** -40), (3.0, 1.0 / 3.0)):
        a, c = sv(x), d2b(y)
        exact = arith("mul", V.of(a), V.of(0), V.of(c), F32)
        c_single = bits_of(*round_to(Fraction(y), F32), F32)
        cases.append(Case("fmuls", a, 0, c, exact, [("frc_round", arith("mul", V.of(a), V.of(0), V.of(c_single), F32))],
                          flags=("OBS",), why="fmuls with a double frC %r" % y))
    # doubles
    cases.append(Case("fmul", d2b(1.0 / 3.0), d2b(3.0), d2b(3.0),
                      arith("mul", V.of(d2b(1.0 / 3.0)), V.of(0), V.of(d2b(3.0)), F64)))
    cases.append(Case("fmadd", d2b(1.0 + 2.0 ** -52), d2b(-1.0), d2b(1.0 - 2.0 ** -52),
                      arith("madd", V.of(d2b(1.0 + 2.0 ** -52)), V.of(d2b(-1.0)), V.of(d2b(1.0 - 2.0 ** -52)), F64),
                      why="a double fma's one rounding"))
    # frsp: double to single
    for x, why in ((1.0 + 2.0 ** -24, "a tie to even (down)"), (1.0 + 3 * 2.0 ** -24, "a tie to even (up)"),
                   (1.0 + 2.0 ** -24 + 2.0 ** -40, "above the tie"), (3.5e38, "beyond the single range"),
                   (1.0e-40, "a denormal single"), (1.0e-50, "below the denormals"),
                   (0.1, "0.1"), (-1.0e300, "a huge negative")):
        b = d2b(x)
        expect = bits_of(*round_to(Fraction(x), F32), F32) if math.isfinite(x) else b
        alts = [("ni_flush", flush(expect))] if is_denormal_single(expect) else []
        cases.append(Case("frsp", 0, b, 0, expect, alts, why=why))
    # fctiwz / fctiw: the word
    for x in (2.5, -2.5, -0.5, 3.0e9, -3.0e9, 2147483647.0, -2147483648.0, math.nan, math.inf, 0.99999994):
        b = d2b(x) if not math.isnan(x) else QNAN64
        cases.append(Case("fctiwz", 0, b, 0, ctiw(x, trunc=True), flags=("LOW32",), why="fctiwz %r" % x))
    for x in (2.5, 3.5, -2.5, 0.5, 1.5):
        cases.append(Case("fctiw", 0, d2b(x), 0, ctiw(x, trunc=False), flags=("LOW32",), why="fctiw %r (RN 0)" % x))
    # fsel: a >= 0 ? c : b
    for x in (1.0, -0.0, -1.0, math.nan):
        a = d2b(x) if not math.isnan(x) else QNAN64
        cases.append(Case("fsel", a, d2b(2.0), d2b(3.0), d2b(2.0 if (math.isnan(x) or x < 0) else 3.0),
                          why="fsel %r: a >= 0 ? c : b" % x))
    # stfs of a double not a single: the mantissa cut
    for x in (1.0 + 2.0 ** -24 + 2.0 ** -30, 0.1, -1.0 / 3.0, 1.0e30 / 3.0):
        b = d2b(x)
        rounded = bits_of(*round_to(Fraction(x), F32), F32)
        cut = d2s_cut(b)
        alts = [("stfs_round", to_single_bits(rounded))]
        cases.append(Case("stfs", b, 0, 0, cut, alts, why="stfs of the double %r" % x))
    # the estimates: within 1/4096 (the manual), the emulator's bits for frsqrte
    for x in (1.0, 2.0, 3.0, 0.25, 10.0, 1.0e-3, 1.5e20, 7.0e-30, 0.7071):
        b = d2b(x)
        exact = exact_double(lambda v: 1.0 / math.sqrt(v), b)
        cases.append(Case("frsqrte", 0, b, 0, emu_frsqrte(b), [("exact", exact)], flags=("EST",),
                          why="frsqrte %r (the emulator's estimate)" % x))
    for x, r in ((0.0, d2b(math.inf)), (-0.0, d2b(-math.inf)), (math.inf, 0)):
        cases.append(Case("frsqrte", 0, d2b(x), 0, r, why="frsqrte %r" % x))
    cases.append(Case("frsqrte", 0, d2b(-1.0), 0, QNAN64, why="frsqrte -1: the default NaN"))
    for x in (1.0, 3.0, 0.1, 1.0e30, -7.5, 2.0 ** -100):
        b = sv(x)
        expect = bits_of(*round_to(1 / Fraction(b2d(b)), F32), F32)
        cases.append(Case("fres", 0, b, 0, expect, flags=("EST",), why="fres %r" % x))
    for x, r in ((0.0, d2b(math.inf)), (-0.0, d2b(-math.inf)), (math.inf, 0), (-math.inf, 1 << 63)):
        cases.append(Case("fres", 0, d2b(x), 0, r, why="fres %r" % x))
    # a scalar op in paired-single mode writes ps1 too (the manual's fadds: frD(ps1) <- frD(ps0))
    cases.append(Case("fadds_ps1", pair(1.0, 7.0), pair(2.0, 9.0), 0, pair(3.0, 3.0), [("ps1_kept", pair(3.0, 7.0))],
                      flags=("PS",), why="fadds' ps1 is its ps0"))
    cases.append(Case("fmadds_ps1", pair(1.5, 7.0), pair(0.5, 9.0), pair(2.0, 5.0), pair(3.5, 3.5),
                      [("ps1_kept", pair(3.5, 7.0))], flags=("PS",), why="fmadds' ps1 is its ps0"))
    return cases


def to_single_bits(bits64):
    """a double holding a single value: the single's bits"""
    return f2b(b2d(bits64)) if V.of(bits64).kind != "nan" else d2s_cut(bits64)


def ctiw(x, trunc):
    if math.isnan(x):
        return 0x80000000
    if x >= 2147483647.5 or (trunc and x >= 2147483648.0):
        return 0x7FFFFFFF
    if x <= -2147483648.5 or (trunc and x <= -2147483649.0):
        return 0x80000000
    q = Fraction(x)
    if trunc:
        n = int(q)
    else:
        n = math.floor(q)
        rest = q - n
        if rest > Fraction(1, 2) or (rest == Fraction(1, 2) and n % 2 == 1):
            n += 1
    if n > 2147483647:
        return 0x7FFFFFFF
    if n < -2147483648:
        return 0x80000000
    return n & 0xFFFFFFFF


SCALAR_OPS = {"fadds": "add", "fsubs": "sub", "fmuls": "mul", "fdivs": "div", "fmadds": "madd", "fmsubs": "msub",
              "fnmadds": "madd", "fnmsubs": "msub"}


def negate(bits64):
    return bits64 if V.of(bits64).kind == "nan" else bits64 ^ (1 << 63)


def scalar(op, a, b, c, why):
    """an A-form single op: fadds a, b; fmuls a, c (the arguments' b); fmadds a, c, b: frA * frC + frB"""
    kind = SCALAR_OPS[op]
    if kind == "mul":
        a_, b_, c_ = a, 0, b  # (fmuls frD, frA, frC: the second value is C)
    elif kind in ("madd", "msub"):
        a_, b_, c_ = a, c, b  # (f(op, A, C, B): A * C + B)
    else:
        a_, b_, c_ = a, b, 0
    expect, alts = single_result(kind, a_, b_, c_)
    if op.startswith("fn"):
        expect = negate(expect)
        alts = [(k, negate(v)) for k, v in alts]
    return Case(op, a_, b_, c_, expect, alts, why=why)


# ---- paired singles and the quantized loads and stores (the Wii alone) ------------------------------------------------

def lane(op, a, b, c):
    """a lane's single op on singles' bits: its result bits (single) and its models"""
    expect, alts = single_result(op, s2d(a), s2d(b), s2d(c))
    return to_single_bits(expect), [(k, to_single_bits(v)) for k, v in alts]


def ps_case(op, a, b, c, why=""):
    a0, a1, b0, b1, c0, c1 = a >> 32, a & 0xFFFFFFFF, b >> 32, b & 0xFFFFFFFF, c >> 32, c & 0xFFFFFFFF
    alts0 = alts1 = []
    if op in ("ps_add", "ps_sub", "ps_div"):
        k = op[3:]
        r0, alts0 = lane(k, a0, b0, 0)
        r1, alts1 = lane(k, a1, b1, 0)
    elif op == "ps_mul":
        r0, alts0 = lane("mul", a0, 0, c0)
        r1, alts1 = lane("mul", a1, 0, c1)
    elif op in ("ps_madd", "ps_msub", "ps_nmadd", "ps_nmsub"):
        k = "madd" if op in ("ps_madd", "ps_nmadd") else "msub"
        r0, alts0 = lane(k, a0, b0, c0)
        r1, alts1 = lane(k, a1, b1, c1)
        if op.startswith("ps_n"):
            neg32 = lambda v: v if (v & 0x7FFFFFFF) > 0x7F800000 else v ^ 0x80000000
            r0, r1 = neg32(r0), neg32(r1)
            alts0 = [(k_, neg32(v)) for k_, v in alts0]
            alts1 = [(k_, neg32(v)) for k_, v in alts1]
    elif op in ("ps_madds0", "ps_madds1"):
        cc = c0 if op.endswith("0") else c1
        r0, alts0 = lane("madd", a0, b0, cc)
        r1, alts1 = lane("madd", a1, b1, cc)
    elif op in ("ps_muls0", "ps_muls1"):
        cc = c0 if op.endswith("0") else c1
        r0, alts0 = lane("mul", a0, 0, cc)
        r1, alts1 = lane("mul", a1, 0, cc)
    elif op == "ps_sum0":
        r0, alts0 = lane("add", a0, b1, 0)
        r1 = c1
    elif op == "ps_sum1":
        r0 = c0
        r1, alts1 = lane("add", a0, b1, 0)
    elif op == "ps_sel":
        sel = lambda x, y, z: y if not ((x & 0x7FFFFFFF) > 0x7F800000) and (b2f(x) >= 0.0) else z
        r0, r1 = sel(a0, c0, b0), sel(a1, c1, b1)
    else:
        raise ValueError(op)
    expect = (r0 << 32) | r1
    alts = []
    for k in ("ni_flush", "mul_add", "double_fma"):
        v0 = dict(alts0).get(k, r0)
        v1 = dict(alts1).get(k, r1)
        if (v0 << 32 | v1) != expect:
            alts.append((k, (v0 << 32) | v1))
    return Case(op, a, b, c, expect, alts, flags=("PS",), why=why)


def gqr_store(type_, scale):
    return ((scale & 0x3F) << 8) | (type_ & 7)


def gqr_load(type_, scale):
    return ((scale & 0x3F) << 24) | ((type_ & 7) << 16)


QTYPES = {4: (0, 255), 5: (0, 65535), 6: (-128, 127), 7: (-32768, 32767)}


def quantize(bits32, type_, scale):
    """psq_st's integer (the manual, p108): F * 2^S rounded toward zero, saturated; +Inf/+NaN the most,
    -Inf/-NaN the least"""
    lo, hi = QTYPES[type_]
    e = (bits32 >> 23) & 0xFF
    neg = bits32 >> 31
    if e == 0xFF:
        return lo if neg else hi
    s = scale - 64 if scale >= 32 else scale
    q = Fraction(b2f(bits32)) * Fraction(2) ** s
    n = int(q)  # (toward zero)
    return max(lo, min(hi, n))


def psq_st_case(x0, x1, type_, scale, why):
    a = pair(x0, x1)
    i0, i1 = quantize(a >> 32, type_, scale), quantize(a & 0xFFFFFFFF, type_, scale)
    expect = ((i0 & 0xFFFFFFFF) << 32) | (i1 & 0xFFFFFFFF)
    alts = []
    # (the emulator's u8: a NaN 0; and rounding to nearest instead of toward zero)
    if type_ == 4:
        nz = lambda bits, i: 0 if (bits & 0x7FFFFFFF) > 0x7F800000 else i
        alt = ((nz(a >> 32, i0) & 0xFFFFFFFF) << 32) | (nz(a & 0xFFFFFFFF, i1) & 0xFFFFFFFF)
        alts.append(("emulator", alt))
    return Case("psq_st", a, 0, gqr_store(type_, scale), expect, alts, flags=("PS",), why=why)


def psq_l_case(raw, type_, scale, why):
    """raw: the memory's bytes as an int (big-endian, the size of two of the type)"""
    size = {4: 1, 5: 2, 6: 1, 7: 2}[type_]
    ints = []
    for k in range(2):
        v = (raw >> (8 * size * (1 - k))) & ((1 << (8 * size)) - 1)
        if type_ in (6, 7) and v >> (8 * size - 1):
            v -= 1 << (8 * size)
        ints.append(v)
    s = scale - 64 if scale >= 32 else scale
    vals = [bits_of(*round_to(Fraction(i) * Fraction(2) ** -s, F32), F32) if i else 0 for i in ints]
    expect = (to_single_bits(vals[0]) << 32) | to_single_bits(vals[1])
    return Case("psq_l", raw, 0, gqr_load(type_, scale), expect, flags=("PS",), why=why)


def ps_cases(rng):
    cases = []
    p = lambda op, a, b=(0.0, 0.0), c=(0.0, 0.0), why="": cases.append(ps_case(op, pair(*a), pair(*b), pair(*c), why))
    p("ps_add", (1.0, -0.0), (2.0, -0.0), why="ps_add, -0 + -0 in ps1")
    p("ps_sub", (1.0, 3.0e38), (1.0, -3.0e38), why="x - x, overflow")
    p("ps_mul", (2.0 ** -70, 3.0), c=(2.0 ** -70, 0x7FC00001), why="a denormal product, a NaN")
    p("ps_div", (1.0, 0.0), (3.0, 0.0), why="1/3, 0/0")
    picked = 0
    while picked < 8:
        v = [b2f(f2b(rng.uniform(-4, 4) * 2.0 ** rng.randint(-3, 3))) for _ in range(6)]
        case = ps_case("ps_madd", pair(v[0], v[1]), pair(v[2], v[3]), pair(v[4], v[5]))
        if case.alts:
            cases.append(Case(case.op, case.a, case.b, case.c, case.expect, case.alts, ("PS",),
                              "ps_madd: one rounding, not two"))
            picked += 1
    p("ps_msub", (1.0 + 2.0 ** -12, 1.5), (1.0 + 2.0 ** -11, 0.25), (1.0 + 2.0 ** -12, 2.0), why="ps_msub")
    p("ps_nmadd", (1.5, -1.5), (0.25, 0.25), (2.0, 2.0))
    p("ps_nmsub", (1.5, -1.5), (0.25, 0.25), (2.0, 2.0))
    p("ps_madds0", (1.0 + 2.0 ** -23, 3.0), (-1.0, 1.0), (1.0 - 2.0 ** -23, 99.0), why="ps_madds0: c's ps0 both")
    p("ps_madds1", (1.0, 3.0), (0.5, 1.0), (99.0, 2.0), why="ps_madds1: c's ps1 both")
    p("ps_muls0", (3.0, 5.0), c=(2.0, 99.0))
    p("ps_muls1", (3.0, 5.0), c=(99.0, 2.0))
    p("ps_sum0", (1.0, 99.0), (98.0, 2.0), (97.0, 7.0), why="ps_sum0: a0 + b1, c1")
    p("ps_sum1", (1.0, 99.0), (98.0, 2.0), (7.0, 97.0), why="ps_sum1: c0, a0 + b1")
    p("ps_sel", (-0.0, -1.0), (5.0, 6.0), (7.0, 8.0), why="ps_sel: -0 >= 0")
    p("ps_sel", (0x7FC00000, 1.0), (5.0, 6.0), (7.0, 8.0), why="ps_sel: a NaN fails")
    # estimates of pairs
    for a in ((1.0, 2.0), (3.0, 0.1), (1.0e30, 7.0e-30)):
        b = pair(*a)
        e0 = f2b(1.0 / b2f(b >> 32))
        e1 = f2b(1.0 / b2f(b & 0xFFFFFFFF))
        cases.append(Case("ps_res", 0, b, 0, (e0 << 32) | e1, flags=("PS", "EST"), why="ps_res %r" % (a,)))
        r0 = to_single_bits(emu_frsqrte(s2d(b >> 32)))
        r1 = to_single_bits(emu_frsqrte(s2d(b & 0xFFFFFFFF)))
        cases.append(Case("ps_rsqrte", 0, b, 0, (r0 << 32) | r1, flags=("PS", "EST"),
                          why="ps_rsqrte %r (the emulator's estimate, as a single)" % (a,)))
    # the quantized stores: every type, scales, rounding toward zero, saturation, NaNs and infinities
    for type_ in (4, 5, 6, 7):
        name = {4: "u8", 5: "u16", 6: "s8", 7: "s16"}[type_]
        cases.append(psq_st_case(1.75, -1.75, type_, 0, "%s: 1.75, -1.75 toward zero" % name))
        cases.append(psq_st_case(254.99, 255.5, type_, 0, "%s: 254.99, 255.5" % name))
        cases.append(psq_st_case(1.0e9, -1.0e9, type_, 0, "%s: saturated" % name))
        cases.append(psq_st_case(math.inf, -math.inf, type_, 0, "%s: +inf, -inf" % name))
        cases.append(psq_st_case(0x7FC00000, 0xFFC00000, type_, 0, "%s: +NaN, -NaN" % name))
        cases.append(psq_st_case(-0.0, 2.0 ** -130, type_, 0, "%s: -0, a denormal" % name))
        cases.append(psq_st_case(0.5, 0.999, type_, 8, "%s: scale 8 (x 256)" % name))
        cases.append(psq_st_case(300.0, -300.0, type_, 63, "%s: scale -1 (/ 2)" % name))
        cases.append(psq_st_case(1.0 / 32767.0, 0.75, type_, 15, "%s: scale 15" % name))
    for type_, raw, why in ((4, 0xFF80, "u8 255, 128"), (6, 0xFF80, "s8 -1, -128"), (5, 0xFFFF8000, "u16"),
                            (7, 0xFFFF8000, "s16 -1, -32768"), (7, 0x7FFF0001, "s16 32767, 1")):
        for scale in (0, 7, 15, 63, 32):
            cases.append(psq_l_case(raw, type_, scale, "psq_l %s, scale %d" % (why, scale)))
    return cases


def all_cases():
    rng = random.Random(0x5EED)
    return scalar_cases(rng) + ps_cases(rng)


OPS = ["fadds", "fsubs", "fmuls", "fdivs", "fmadds", "fmsubs", "fnmadds", "fnmsubs", "fmul", "fmadd", "frsp",
       "fctiwz", "fctiw", "fsel", "stfs", "frsqrte", "fres", "fadds_ps1", "fmadds_ps1", "ps_add", "ps_sub", "ps_mul",
       "ps_div", "ps_madd", "ps_msub", "ps_nmadd", "ps_nmsub", "ps_madds0", "ps_madds1", "ps_muls0", "ps_muls1",
       "ps_sum0", "ps_sum1", "ps_sel", "ps_res", "ps_rsqrte", "psq_st", "psq_l"]


def table():
    out = ["/* SPDX-License-Identifier: MIT */",
           "/* The FP self-test's cases (fpselftest.c), made by xbox/tools/fptrace_check.py selftest-table",
           "   (xbox/tools/fpselftest_model.py: exact arithmetic, the Broadway manual's rules): do not edit.",
           "   With FPST_OPS(X) defined: the ops, X(NAME, \"name\"); else the cases,",
           "   {op, flags, a, b, c, expect, {alt kinds}, {alts}, why}. */",
           "#if defined(FPST_WANT_OPS)"]
    out += ['X(%s, "%s")' % (op.upper(), op) for op in OPS]
    out.append("#elif defined(FPST_WANT_ALTS)")
    out += ['X(%s, "%s")' % (k.upper(), k) for k, _ in sorted(ALT.items(), key=lambda kv: kv[1])]
    out.append("#else")
    for c in all_cases():
        flags = " | ".join("FPST_" + f for f in c.flags) or "0"
        kinds = [k for k, _ in c.alts] + ["none"] * (2 - len(c.alts))
        alts = [v for _, v in c.alts] + [0] * (2 - len(c.alts))
        out.append('{FPST_OP_%s, %s, 0x%016xull, 0x%016xull, 0x%016xull, 0x%016xull, {FPST_ALT_%s, FPST_ALT_%s}, '
                   '{0x%016xull, 0x%016xull}, "%s"},' % (c.op.upper(), flags, c.a, c.b, c.c, c.expect,
                                                          kinds[0].upper(), kinds[1].upper(), alts[0], alts[1],
                                                          c.why.replace('"', "'")))
    out.append("#endif")
    return "\n".join(out) + "\n"


# ---- reading a console log -------------------------------------------------------------------------------------------

LINE = re.compile(r"fpself (\S+) case (\d+) (\S+) a=([0-9a-f]+) b=([0-9a-f]+) c=([0-9a-f]+) -> ([0-9a-f]+): (\S+)")
SUMMARY = re.compile(r"fpself (\S+): .*")


def read_log(f, path):
    """the self-test's lines of a log checked again here: the number of cases whose bits match no model"""
    cases = all_cases()
    bad = 0
    for line in f:
        m = LINE.search(line)
        if m:
            where, i, op, a, b, c, got, verdict = m.groups()
            i, got = int(i), int(got, 16)
            case = cases[i] if i < len(cases) else None
            if case is None or case.op != op:
                print("%s: case %d (%s) not this table's (an older DOL?)" % (path, i, op))
                continue
            models = ["expect"] * (got == case.expect) + [k for k, v in case.alts if v == got]
            print("%s %s case %d %s (%s): console %016x, expected %016x%s -> %s" % (
                path, where, i, op, case.why, got, case.expect,
                "".join(", %s %016x" % (k, v) for k, v in case.alts), ", ".join(models) or "NO MODEL"))
            bad += not models and "EST" not in case.flags and "OBS" not in case.flags
            continue
        m = SUMMARY.search(line)
        if m and " case " not in line:
            print("%s: %s" % (path, line.strip()[line.find("fpself"):]))
    return bad
