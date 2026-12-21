#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for xbox/tools/ref_compare.py with stand-ins for both renderers: the reference (refrender's outputs:
summary.txt, draws.txt, frame_NNNN.png, draw_NNNNN.png) and the replay (its -v log, --png-gx frames, --efb-after
EFBs taller than the frame). The scene is three draws into the shown surface and one into a texture target; ours
draws the second differently in a block (a planted difference). Checked: the table's numbers for the planted block,
the draw counts agreeing, the side picture, and the attribution naming the second draw (with what the replay said of
it) and nothing else, the texture target's draw left out."""

import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

HERE = Path(__file__).resolve()
sys.path.insert(0, str(HERE.parents[2] / "tools"))
sys.path.insert(0, str(HERE.parents[3] / "tools"))
try:
    import numpy as np
except ImportError:
    print("numpy not found: skipped")
    sys.exit(77)
import png_compare  # noqa: E402
import ref_compare  # noqa: E402

W, H, EFB_H = 64, 48, 52
COMMON = textwrap.dedent("""\
    import sys
    from pathlib import Path
    sys.path.insert(0, %r)
    import numpy as np
    import png_compare
    W, H, EFB_H = 64, 48, 52

    def frame_after(n, ours):
        # draw 0 fills the left half grey, draw 1 a block (ours brighter), draw 2 (a texture target's) nothing here,
        # draw 3 a stripe at the bottom
        rgb = np.zeros((H, W, 3), dtype=np.uint8)
        if n >= 0:
            rgb[:, :W // 2] = 100
        if n >= 1:
            rgb[8:24, 8:24] = (200, 50, 50) if not ours else (250, 120, 50)
        if n >= 3:
            rgb[40:44, :] = (10, 200, 10)
        return rgb

    def save(path, rgb):
        png_compare.write_png(Path(path), rgb.shape[1], rgb.shape[0], rgb.tobytes())
""") % str(HERE.parents[3] / "tools")

REF = COMMON + textwrap.dedent("""\
    args = sys.argv[1:]
    out = Path(args[args.index("--out") + 1])
    out.mkdir(parents=True, exist_ok=True)
    first, last = 1, 0
    if "--draws" in args:
        first, last = map(int, args[args.index("--draws") + 1].split(":"))
    targets = {0: "01000000", 1: "01000000", 2: "02000000", 3: "01000000"}
    (out / "draws.txt").write_text("".join("draw %d target %s %dx%d frame 0\\n" % (n, t, W, H) for n, t in targets.items()))
    for n in range(first, last + 1):
        save(out / ("draw_%05d.png" % n), frame_after(n, False))
    save(out / "frame_0000.png", frame_after(3, False))
    (out / "summary.txt").write_text(
        "frame 0: flip 2, 4 draws (4 in all), 1 clears; shown 01000000: surface 01000000 64x48\\n"
        "xemu: 4 draws, 1 clears, 1 frames; fifo at the end: get 0 put 0\\n"
        "coverage: 4 texture bindings checked; 0 draws read a texture or palette with pages the capture never gave\\n")
""")

REPLAY = COMMON + textwrap.dedent("""\
    args = sys.argv[1:]
    print("flip 0: 0 draws, 0 vertices, 0 clears so far; digest 0")
    for n in range(4):
        print("  draw %d: tri-strip x4 | program 1 at 0 (0000000%d) | combiners 1" % (1000 + n, n))
        if n == 1:
            print("    psh: 3 stages, approximated (a planted reason)")
        print("    gx %d: 2 triangles (0 culled, 0 clipped), 256 pixels, 256 written in (8, 8)-(24, 24)" % n)
    print("flip 1: 4 draws, 16 vertices, 1 clears so far; digest 0")
    print("model: 1 kicks, 10 words, 10 methods (0 not handled), 0 jumps, 0 calls, 0 pusher errors")
    print("       4 draws, 16 vertices, 1 clears, 1 frames, 2 flips; 0 semaphores")
    if "--png-gx" in args:
        out = Path(args[args.index("--png-gx") + 1])
        out.mkdir(parents=True, exist_ok=True)
        save(out / "frame_0000.png", frame_after(3, True))
    i = 0
    while "--efb-after" in args[i:]:
        i = args.index("--efb-after", i)
        n, folder = int(args[i + 1]), Path(args[i + 2])
        efb = np.zeros((EFB_H, W, 3), dtype=np.uint8)
        efb[:H] = frame_after(n, True)
        save(folder / ("efb_after_%d.png" % n), efb)
        i += 3
""")


class RefCompareTest(unittest.TestCase):
    def test_planted_difference(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            (tmp / "ref.py").write_text(REF)
            (tmp / "replay.py").write_text(REPLAY)
            for name in ("ref", "replay"):
                exe = tmp / name
                exe.write_text("#!/bin/sh\nexec %s %s \"$@\"\n" % (sys.executable, tmp / (name + ".py")))
                exe.chmod(0o755)
            cap = tmp / "play" / "set_a.cap"
            cap.parent.mkdir()
            cap.write_bytes(b"WLNV2ACP")
            out = tmp / "out"
            r = subprocess.run([sys.executable, str(HERE.parents[2] / "tools" / "ref_compare.py"), str(cap), "--ref",
                                str(tmp / "ref"), "--replay", str(tmp / "replay"), "--out", str(out), "--attribute",
                                "--chunk", "2"], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            table = (out / "ref_compare.txt").read_text()
            # the block: 16x16 of 64x48 differ by 70 in green (above 32)
            share = 100.0 * 16 * 16 / (W * H)
            row = [ln for ln in table.splitlines() if ln.startswith("tmp") or ln.startswith(cap.parent.parent.name)]
            self.assertTrue(row, table)
            self.assertEqual(row[0].split()[2:4], ["%.2f%%" % share] * 2, row[0])
            self.assertIn("4/4", row[0])
            self.assertNotIn("DIFFER", table)
            self.assertTrue((out / ("%s_set_a_side.png" % cap.parent.parent.name)).exists())
            # the attribution: draw 1 made all of it, with the replay's psh note; draw 2 (a texture target's) left out
            attr = table.split("frame 0: ", 1)[1]
            self.assertIn("the shown surface 01000000 differs above 32 at the end in 256 pixels", attr)
            lines = [ln for ln in attr.splitlines() if ln.startswith("  ") and ln.strip()[:1].isdigit()]
            self.assertTrue(all("01000000" not in ln or ln.split()[0] == "1" for ln in lines), attr)
            self.assertTrue(lines[0].split()[0] == "1" and lines[0].split()[1] == str(16 * 16), lines[0])
            self.assertIn("a planted reason", lines[0])
            self.assertFalse((out / ("%s_set_a" % cap.parent.parent.name) / "attr").exists())

    def test_align_split_draws(self):
        # the model splits an index run of 8514 into 8190 and 324: two of ours for one of the reference's
        ref = [(0, 1, "elements", 10, False, (1, 1)), (1, 1, "elements", 8514, False, (1, 1)), (2, 1, "empty", 0, False, (1, 1)),
               (3, 1, "immediate", 4, False, (1, 1))]
        gx = {0: ["triangles x10 arrays"], 1: ["triangles x8190 arrays"], 2: ["triangles x324 arrays"],
              3: ["tri-fan x4 immediate"]}
        mapping, note = ref_compare.align(ref, gx)
        self.assertEqual(mapping, {0: (0, 0), 1: (1, 2), 3: (3, 3)})
        self.assertIn("1 more in ours", note)
        gx[2] = ["triangles x300 arrays"]
        mapping, note = ref_compare.align(ref, gx)
        self.assertEqual(mapping, {0: (0, 0)})
        self.assertIn("up to the reference's draw 1", note)

    def test_frame_numbers(self):
        a = np.zeros((10, 10, 3), dtype=np.int16)
        b = a.copy()
        b[0:5, 0:2] = 40
        f = ref_compare.compare_frames(a, b, 0)
        self.assertAlmostEqual(f.over[32], 10.0)
        self.assertEqual(f.largest, 40)
        self.assertGreater(f.cells[0], 0.0)


if __name__ == "__main__":
    unittest.main()
