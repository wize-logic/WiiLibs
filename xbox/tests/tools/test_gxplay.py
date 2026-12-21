#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for xbox/tools/gxplay.py: the play list's options as gxfifo_play's flags, a recording's default plays, a
summary line read from gxfifo_play's text (a hang, a loss, the GPU's times); and, given gxfifo_play (argv[1]), the
chain over a synthetic recording (a triangle drawn through the transform unit, then the picture's band copy): the
play list made, a console's files made as the host's GX draws, compared back identical."""

import io
import struct
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import gxplay  # noqa: E402

PLAYER = sys.argv.pop(1) if len(sys.argv) > 1 and Path(sys.argv[1]).exists() else None
BAND = 0x00100000


def be32(v):
    return struct.pack(">I", v & 0xFFFFFFFF)


def bp(reg, v):
    return b"\x61" + be32(reg << 24 | (v & 0xFFFFFF))


def cp(reg, v):
    return b"\x08" + bytes([reg]) + be32(v)


def xf(address, v):
    return b"\x10" + be32(address) + be32(v)


def xff(address, f):
    return xf(address, struct.unpack(">I", struct.pack(">f", f))[0])


def record(tag, payload):
    return tag.encode() + struct.pack("<I", len(payload)) + payload


def recording():
    """xbox/tests/gpu/test_gxfifo_player.c's frame as a file: an empty register file, the state as commands"""
    c = cp(0x50, 1 << 9 | 1 << 13) + cp(0x60, 0) + cp(0x70, 1 | 4 << 1 | 5 << 14 | 1 << 30) + cp(0x80, 1 << 31)
    c += cp(0x90, 0) + xf(0x1008, 1) + xf(0x1009, 1) + xf(0x103F, 0) + xf(0x100E, 1) + xf(0x1010, 1) + xf(0x1018, 0)
    c += b"".join(xff(k, 1.0 if k % 5 == 0 else 0.0) for k in range(12))
    for a, f in [(0x1020, 2 / 640), (0x1021, -1), (0x1022, -2 / 480), (0x1023, 1), (0x1024, 0), (0x1025, -0.5)]:
        c += xff(a, f)
    c += xf(0x1026, 1)
    for a, f in [(0x101A, 320), (0x101B, -240), (0x101C, 16777215), (0x101D, 662), (0x101E, 582), (0x101F, 16777215)]:
        c += xff(a, f)
    c += bp(0x00, 1 << 4) + bp(0x28, 0) + bp(0xC0, 10 | 15 << 4 | 15 << 8 | 15 << 12 | 1 << 19)
    c += bp(0xC1, 5 << 4 | 7 << 7 | 7 << 10 | 7 << 13 | 1 << 19) + bp(0xF6, 4) + bp(0xF7, 2 | 3 << 2)
    c += bp(0x20, 342 | 342 << 12) + bp(0x21, (479 + 342) | (639 + 342) << 12) + bp(0x40, 0)
    c += bp(0x41, 1 << 3 | 1 << 4) + bp(0xF3, 7 << 16 | 7 << 19) + bp(0x43, 0) + bp(0x4F, 0x00FF) + bp(0x50, 0)
    for tri in ([(100, 100), (300, 100), (100, 300)], [(400, 300), (600, 300), (400, 450)]):
        c += b"\x90" + struct.pack(">H", 3)
        for x, y in tri:
            c += struct.pack(">fff", x, y, 0.0) + be32(0x00FF00FF)
    c += bp(0x49, 0) + bp(0x4A, 639 | 479 << 10) + bp(0x4B, BAND >> 5) + bp(0x4D, 320) + bp(0x52, 6 << 4)
    f = b"WLGXFIFO" + struct.pack("<I", 1)
    f += record("I", b"frame 7\nfb_width 640\nefb_height 480\nband_rows 480\n")
    f += record("S", struct.pack("<III", 0, 0, 0))
    f += record("B", struct.pack("<III", 1, 480, BAND))
    f += record("C", c) + record("E", bytes(24))
    return f


class Pure(unittest.TestCase):
    def test_flags(self):
        self.assertEqual(gxplay.option_flags(["stop=4", "leave=1,3-5", "sync", "inval"]),
                         ["--stop", "4", "--leave", "1,3-5"])
        self.assertEqual(gxplay.option_flags(["only=2"]), ["--only", "2"])
        with self.assertRaises(ValueError):
            gxplay.option_flags(["fast"])

    def test_default_plays(self):
        plays = gxplay.default_plays("a10", "shots/a10.gxf", 277)
        self.assertEqual([p[0] for p in plays], ["a10_full", "a10_sync", "a10_inval", "a10_s69", "a10_s138",
                                                 "a10_s207"])
        self.assertEqual(plays[3][2], ["stop=69"])
        self.assertEqual([p[0] for p in gxplay.default_plays("m", "m.gxf", 2)], ["m_full", "m_sync", "m_inval",
                                                                                  "m_s1"])
        self.assertEqual(len(gxplay.default_plays("m", "m.gxf", 50, plain=True)), 1)

    def test_summary(self):
        text = ("name a10_sync\nsent 277\nframe_draws 277\nhung 0\nlost 0\nplay_ms 812\n"
                "gpu: 277 draws timed, 31.250 ms in all; slowest: 51 (op 0x97, 1707 vertices) 900 us;\n"
                "against recording: identical (480 x 480)\nagainst host: 12 of 480 x 480 pixels differ (max 9, mean "
                "0.1), box 1,1-2,2\n")
        s = gxplay.summary_line("a10_sync", ["sync"], text, 0, True)
        self.assertIn("sent 277/277", s)
        self.assertIn("same as recorded", s)
        self.assertIn("host: 12 px (max 9)", s)
        self.assertIn("gpu 31.250 ms", s)
        s = gxplay.summary_line("x", [], "sent 40\nframe_draws 277\nhung 1\nhung_draws 40-40\nlost 0\n", 2, True)
        self.assertIn("HUNG draws 40-40", s)
        self.assertIn("NOT COMPARED", s)
        self.assertIn("NO RESULT", gxplay.summary_line("y", [], "", 2, False))


@unittest.skipIf(PLAYER is None, "no gxfifo_play given")
class Chain(unittest.TestCase):
    def test_list_and_compare(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            rec = d / "tri.gxf"
            rec.write_bytes(recording())
            with redirect_stdout(io.StringIO()) as out:
                self.assertEqual(0, gxplay.main(["--player", PLAYER, "selfcheck", "--work", str(d / "w"),
                                                 str(rec)]), out.getvalue())
                self.assertEqual(0, gxplay.main(["--player", PLAYER, "list", "--stage", str(d / "sd"), "--copy",
                                                 "--play", "tri_x:shots/tri.gxf:only=1", str(rec)]))
            plays = gxplay.read_list(d / "sd" / "gxplay" / "plays.txt")
            self.assertEqual([p[0] for p in plays], ["tri_full", "tri_sync", "tri_inval", "tri_s1", "tri_x"])
            self.assertTrue((d / "sd" / "gxplay" / "shots" / "tri.gxf").exists())
            res = d / "out"
            res.mkdir()
            for name, file, opts in plays:
                gxplay.run(PLAYER, [str(d / "sd" / "gxplay" / file), "--fake-console", str(res / f"{name}.gxo")]
                           + gxplay.option_flags(opts))
            with redirect_stdout(io.StringIO()):
                code = gxplay.main(["--player", PLAYER, "compare", "--stage", str(d / "sd"), "--results",
                                    str(res), "--report", str(d / "rep")])
            summary = (d / "rep" / "summary.txt").read_text().splitlines()
            self.assertEqual(0, code, summary)
            self.assertEqual(5, len(summary))
            for line in summary:
                self.assertIn("host: identical", line)
            self.assertTrue((d / "rep" / "tri_full" / "play.png").exists())


if __name__ == "__main__":
    unittest.main()
