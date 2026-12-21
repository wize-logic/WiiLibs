#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""xbox/tools/fptrace_check.py and fpselftest_model.py: the self-test's table is the one the model makes now
(xbox/runtime/fpselftest_cases.inc), the model's exact arithmetic on known cases (a tie to even, one rounding
against two, psq_st's toward zero and saturation, the default NaN), and a console log's lines read back against
the expectations and their other models."""
import io
import os
import sys
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "xbox", "tools"))
import fpselftest_model as m  # noqa: E402


class Table(unittest.TestCase):
    def test_current(self):
        with open(os.path.join(ROOT, "xbox", "runtime", "fpselftest_cases.inc")) as f:
            self.assertEqual(f.read(), m.table(), "fptrace_check.py selftest-table > xbox/runtime/fpselftest_cases.inc")


class Model(unittest.TestCase):
    def test_arithmetic(self):
        one = m.d2b(1.0)
        self.assertEqual(m.d2b(3.0), m.arith("add", m.V.of(one), m.V.of(m.d2b(2.0)), None, m.F32))
        self.assertEqual(m.QNAN64, m.arith("div", m.V.of(0), m.V.of(0), None, m.F32))
        # (frsp's tie to even: 1 + 2^-24 is half way between 1 and its neighbour)
        self.assertEqual(one, m.bits_of(*m.round_to(m.Fraction(1) + m.Fraction(1, 1 << 24), m.F32), m.F32))

    def test_fma_models(self):
        x = m.sv(1.0 + 2.0 ** -12)
        expect, alts = m.single_result("madd", x, m.sv(2.0 ** -80), x)
        alts = dict(alts)
        self.assertNotEqual(expect, alts["double_fma"])
        self.assertNotEqual(expect, alts["mul_add"])

    def test_quantize(self):
        self.assertEqual(1, m.quantize(m.f2b(1.75), 4, 0))
        self.assertEqual(0, m.quantize(m.f2b(-1.75), 4, 0))
        self.assertEqual(-1, m.quantize(m.f2b(-1.75), 6, 0))
        self.assertEqual(255, m.quantize(0x7FC00000, 4, 0))
        self.assertEqual(-32768, m.quantize(0xFFC00000, 7, 0))
        self.assertEqual(150, m.quantize(m.f2b(300.0), 4, 63))
        self.assertEqual(255, m.quantize(m.f2b(0.999), 4, 8))


class Log(unittest.TestCase):
    def test_read_back(self):
        cases = m.all_cases()
        i = next(n for n, c in enumerate(cases) if dict(c.alts).get("mul_add") is not None and c.op == "fmadds")
        c = cases[i]
        alt = dict(c.alts)["mul_add"]
        line = "[I][fpself] fpself gpu case %d %s a=%016x b=%016x c=%016x -> %016x: mul_add (expect %016x) x\n" % (
            i, c.op, c.a, c.b, c.c, alt, c.expect)
        out = io.StringIO()
        saved, sys.stdout = sys.stdout, out
        try:
            bad = m.read_log(io.StringIO(line), "log")
        finally:
            sys.stdout = saved
        self.assertEqual(0, bad)
        self.assertIn("-> mul_add", out.getvalue())
        line = line.replace("-> %016x" % alt, "-> %016x" % (alt ^ 1))
        sys.stdout = io.StringIO()
        try:
            bad = m.read_log(io.StringIO(line), "log")
        finally:
            sys.stdout = saved
        self.assertEqual(1, bad)


if __name__ == "__main__":
    unittest.main()
