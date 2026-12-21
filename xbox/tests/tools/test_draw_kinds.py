#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for xbox/tools/draw_kinds.py on synthetic runs: the kinds and why lines read from a console log, a flight
file's K lines and a replay's output; a console's frames lined up with a replay's by the set's base frame, the same
frames named same and a difference named by its kind and reason; the exit status."""

import io
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import draw_kinds  # noqa: E402

CONSOLE = """[I][play] test_input: set t_01: capture from flip 375 (GX frame 190 next), its frames ended at flips 377 and 379
[I][xbgpu] kinds 188 gx 190: asked 10 drawn 8 exact 7 approx 1 standin 0 hidden 1 counted 1 skipped 0 lost 0
[I][xbgpu] kinds 188 gx 190 why: gx.screen-depth-above 4
[I][xbgpu] kinds 189 gx 191: asked 12 drawn 9 exact 9 approx 0 standin 0 hidden 2 counted 1 skipped 0 lost 0
[I][xbgpu] kinds 189 gx 191 why: texture.palette-rgb5a3 2
"""
REPLAY = """[I][xbgpu] kinds: a line for every frame (drawkinds)
  frame 0 (GX, 640x480) -> out/frame_0000.png
[I][xbgpu] kinds 0 gx 0: asked 10 drawn 8 exact 7 approx 1 standin 0 hidden 1 counted 1 skipped 0 lost 0
[I][xbgpu] kinds 0 gx 0 why: gx.screen-depth-above 4
[I][xbgpu] kinds 1 gx 1: asked 12 drawn 11 exact 11 approx 0 standin 0 hidden 0 counted 1 skipped 0 lost 0
"""
FLIGHT = """# flight t_01: 2 frames kept
F 188 gx 190 at 10 ms, 33000 us: 10 draws (10 kept, 0 missed), 1 approximated, 1 hidden, 0 with a stand-in
K kinds 188 gx 190: asked 10 drawn 8 exact 7 approx 1 standin 0 hidden 1 counted 1 skipped 0 lost 0
"""


class DrawKinds(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        d = Path(self.dir.name)
        self.console, self.replay, self.flight = d / "log-00.log", d / "replay.txt", d / "t_01_flight.txt"
        self.console.write_text(CONSOLE)
        self.replay.write_text(REPLAY)
        self.flight.write_text(FLIGHT)

    def tearDown(self):
        self.dir.cleanup()

    def run_main(self, *args):
        out = io.StringIO()
        with redirect_stdout(out):
            code = draw_kinds.main([str(a) for a in args])
        return code, out.getvalue()

    def test_reads_every_source(self):
        frames = draw_kinds.read_run(self.console)
        self.assertEqual([(188, 190), (189, 191)], [(f.frame, f.gx) for f in frames])
        self.assertEqual(2, frames[1].kinds["hidden"])
        self.assertEqual({"texture.palette-rgb5a3": 2}, frames[1].why)
        self.assertEqual(1, len(draw_kinds.read_run(self.flight)))
        self.assertEqual(10, draw_kinds.read_run(self.flight)[0].kinds["asked"])
        self.assertEqual(2, len(draw_kinds.read_run(self.replay)))

    def test_one_run_sums(self):
        code, out = self.run_main(self.console)
        self.assertEqual(0, code)
        self.assertIn("sum: asked 22 drawn 17", out)
        self.assertIn("why: gx.screen-depth-above 4 texture.palette-rgb5a3 2", out)

    def test_lined_up_by_the_sets_base(self):
        code, out = self.run_main(self.console, "--replay", self.replay, "--set", "t_01")
        self.assertEqual(1, code)
        self.assertIn("gx 190 / replay 0: same", out)
        self.assertIn("gx 191 / replay 1: DIFFERS", out)
        self.assertIn("drawn 9/11", out)
        self.assertIn("hidden 2/0", out)
        self.assertIn("texture.palette-rgb5a3 2/0", out)
        self.assertIn("2 replay frames, 1 differ", out)

    def test_bad_usage(self):
        empty = Path(self.dir.name) / "empty.log"
        empty.write_text("nothing\n")
        self.assertEqual(2, self.run_main(empty)[0])
        self.assertEqual(2, self.run_main(self.console, "--replay", self.replay, "--set", "nope")[0])


if __name__ == "__main__":
    unittest.main()
