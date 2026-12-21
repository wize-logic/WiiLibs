#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for xbox/tools/card_compare.py on a synthetic card's results: the console's set-up found (the capture's own,
the file beside the set, the log's [setup] lines, or made from an older log's lines) and given to the replay, the
comparison pixel for pixel at the console's own layout (no resampling: an exact replay differs by nothing), a planted
difference found where it is, bars that are not black compared, not cut away, the refusals (a replay's set-up
mismatch, a replay that does not say its layout, a set-up unknown) and --allow-mismatch, the set's lines (its frame,
why it was taken, its shot), the flight file's faults, a set without a picture, and a replay that fails. The replay is
a stand-in program that draws the scene the console's picture shows into the set-up's columns, as the real one does
with a set-up of 16:9."""

import os
import struct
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
import card_compare  # noqa: E402

# the scene: smooth in u, v (0..1 across the picture), drawn at any width (numpy: the stand-in replay's too)
SCENE = textwrap.dedent("""\
    def scene(width, height):
        u = (np.arange(width) + 0.5) / width
        v = (np.arange(height) + 0.5) / height
        u, v = np.meshgrid(u, v)
        rgb = np.stack([255 * u, 255 * v, 128 + 100 * np.sin(6.0 * u + 3.0 * v)], axis=2)
        return rgb.astype(np.uint8)
""")
exec(SCENE)  # noqa: S102  (scene(): the same code the stand-in replay runs)


def write_bmp(path, rgb):
    height, width, _ = rgb.shape
    pitch = (width * 3 + 3) & ~3
    rows = np.zeros((height, pitch), dtype=np.uint8)
    rows[:, :width * 3] = rgb[::-1, :, ::-1].reshape(height, width * 3)
    body = rows.tobytes()
    head = struct.pack("<2sIHHI", b"BM", 54 + len(body), 0, 0, 54)
    info = struct.pack("<IiiHHIIiiII", 40, width, height, 1, 24, 0, len(body), 2835, 2835, 0, 0)
    path.write_bytes(head + info + body)


FAKE_REPLAY = textwrap.dedent(f"""\
    #!{sys.executable}
    import struct, sys
    from pathlib import Path
    import numpy as np
    sys.path.insert(0, {str(HERE.parents[3] / "tools")!r})
    import png_compare
    cap, out = Path(sys.argv[1]), Path(sys.argv[3])
    args = sys.argv[4:]
    raw = cap.read_bytes()
    setup, where = "", ""
    if "--setup" in args:
        setup = Path(args[args.index("--setup") + 1]).read_text()
        where = "--setup"
    elif raw[:8] == b"WLNV2ACP" and raw[16:17] == b"C":
        size = struct.unpack_from("<I", raw, 17)[0]
        setup = raw[21:21 + size].decode()
        where = "the capture's"
    word = raw.decode(errors="replace").strip() if raw[:8] != b"WLNV2ACP" else "ok"
    if word == "fail":
        print("replay: cannot read the capture")
        sys.exit(3)
{textwrap.indent(SCENE, "    ")}
    x, w, build = 0, 640, "not said"
    for line in setup.splitlines():
        key, _, value = line.partition(" ")
        if key == "picture":
            x, w = int(value.split()[0]), int(value.split()[1])
        elif key == "build":
            build = value
    if setup:
        print(f"setup: {{where}}: build {{build}} (this replay: fake1), wii")
    if word != "nolayout":
        print(f"setup layout: aspect 16:9 picture {{x}} {{w}} 640 narrow 0 0 efb 640 480")
    if word == "mismatch":
        print("setup mismatch: the console drew 16:9, this replay 4:3")
    rgb = np.zeros((480, 640, 3), dtype=np.uint8)
    rgb[:, x:x + w] = scene(w, 480)
    for i in range(2):
        png_compare.write_png(out / f"frame_{{i:04d}}.png", 640, 480, rgb.tobytes())
    print("flip 1: 1 draws")
""")


def log_text(x0, x1, sets, video=True, setup_lines=False):
    lines = ["[I][boot] up"]
    if video:
        lines.append(f"[I][VIDEO] 480p NTSC 59.94 Hz, XFB 640x480, EFB 640x480, line 704 at 8+0, 16:9, the 4:3 picture "
                     f"at {x0}..{x1} of 640")
        lines += ["[I][xbboot] old behaviours in force: oldyield oldvblank",
                  "[I][nv2a] draw path: fifoverify (a cut off)",
                  "[I][xbgpu] textures: 17408 KB in an arena of their own; checked through the write watch",
                  "[I][nv2a] 16:9: the picture drawn into columns 160..640"]
    if setup_lines:
        lines += ["[I][setup] setup 1", "[I][setup] platform wii", "[I][setup] aspect 16:9",
                  f"[I][setup] picture {x0} {x1 - x0} 640", "[I][setup] narrow 160 480",
                  "[I][setup] switches: v:liftviewold madeindex vcache=2048",
                  "[I][setup] 3 switches of the title folder (v: given by switch= or file=); each capture carries this"]
    for i, name in enumerate(sets):
        gx = 100 + 10 * i
        lines += [
            f"[I][play] test_input: capture of 2 frames to sd:/xbox/halo/play/{name}.cap (the picture: the replay's "
            "frame_0001)",
            f"[I][play] auto: set {name} at 20.2 s since boot, frame 252, flip 0, for a geometry fault: output (kind 11) "
            f"at draw {1000 + i}, GX frame {gx - 2} (3 of it since the last look); 0 faults took no set so far",
            f"[I][play] test_input: set {name}: capture from flip 1 (GX frame {gx - 1} next), its frames ended at flips 3"
            f" and 5 (GX frames ended {gx}, {gx + 1}); the picture GX frame {gx}: the replay's frame_0001, the same "
            "frame",
            f"[I][play] test_input: shot sd:/xbox/halo/shots/{name}.bmp (640x480, frame {300 + i}, GX frame {gx}; "
            "written by the writer thread in 96 ms)",
        ]
    return "\n".join(lines) + "\n"


FLIGHT = textwrap.dedent("""\
    # flight auto_01: 2 frames kept
    F 1 gx 2 at 1 ms, 1 us: 3 draws (3 kept, 0 missed), 0 approximated, 0 hidden, 0 with a stand-in; textures 0 made, \
0 evicted, 0 refused, 0 put off (0 events); faults: geometry 2, texture 1, GX rule 0, coherency 0
      D 1000 tri-strip 179 vsh 9d2757d2 psh 97c8e41a t0 3667000/0c#0000 GEOMETRY output
      D 1001 tri-fan 4 vsh af3b677a psh 204254ff t0 306f000/01#7548
      D 1002 tri-fan 4 vsh af3b677a psh 204254ff t0 306f000/01#7548 TEXTURE-FAULT
    F 2 gx 3 at 2 ms, 1 us: 1 draws (1 kept, 0 missed), 0 approximated, 0 hidden, 0 with a stand-in; textures 0 made, \
0 evicted, 0 refused, 0 put off (0 events); faults: geometry 0, texture 0, GX rule 1
    F 3 (open: not ended when the dump began)
    # end
""")


class CardCompareTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        root = Path(cls.tmp.name)
        cls.replay = root / "fake_replay"
        cls.replay.write_text(FAKE_REPLAY)
        cls.replay.chmod(0o755)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def card(self, name, x0, x1, shots, caps=None, bars=0, block=None, **log):
        """a results folder: the console's pictures in columns x0..x1 (the scene at that width), bars of `bars`"""
        res = Path(self.tmp.name) / name
        (res / "play").mkdir(parents=True)
        (res / "shots").mkdir()
        caps = caps or {}
        names = sorted(set(shots) | set(caps))
        (res / "log-00.log").write_text(log_text(x0, x1, names, **log))
        for n in names:
            cap = caps.get(n, "ok")
            (res / "play" / f"{n}.cap").write_bytes(cap if isinstance(cap, bytes) else cap.encode())
        (res / "play" / f"{names[0]}_flight.txt").write_text(FLIGHT)
        rgb = np.full((480, 640, 3), bars, dtype=np.uint8)
        rgb[:, x0:x1] = scene(x1 - x0, 480)
        if block:
            rgb[block[1]:block[3], block[0]:block[2]] = 255
        for n in shots:
            write_bmp(res / "shots" / f"{n}.bmp", rgb)
        return res

    @staticmethod
    def console_picture(x0, x1):
        rgb = np.zeros((480, 640, 3), dtype=np.uint8)
        rgb[:, x0:x1] = scene(x1 - x0, 480)
        return rgb

    def run_tool(self, res, *extra):
        out = res / "out"
        rc = card_compare.main([str(res), "--replay", str(self.replay), "--out", str(out), *extra])
        return rc, (out / "card_compare.txt").read_text(), out

    def row(self, text, name):
        return next(line for line in text.splitlines() if line.startswith(name + " "))

    def test_setup_made_from_the_log_and_compared_pixel_for_pixel(self):
        # (a layout other than the usual 80..560: the set-up made from the log, the replay draws into it, and the
        # pictures agree exactly: nothing resampled)
        res = self.card("narrow", 100, 540, ["auto_01"])
        rc, text, out = self.run_tool(res)
        self.assertEqual(rc, 0, text)
        cells = self.row(text, "auto_01").split()
        self.assertEqual(cells[1:4], ["0.00%", "0.00%", "0"], text)
        self.assertIn("ok", cells)
        self.assertIn("columns 100..540 of 640 (the console's own layout, pixel for pixel)", text)
        self.assertIn("set-up: from log-00.log (a card before captures carried it)", text)
        self.assertIn("bars: the console's brightest 0, the replay's 0; 0 pixels differ", text)
        setup = (out / "auto_01_setup.txt").read_text()
        for line in ("picture 100 440 640", "narrow 160 480", "aspect 16:9", "widescreen pillarbox",
                     "switch oldyield file", "switch fifoverify file", "display 640 480 480 59940 1 0"):
            self.assertIn(line + "\n", setup)
        self.assertIn("textures_kb=17408", setup)
        self.assertIn("overlap=1", setup)
        replay_log = (out / "auto_01.log").read_text()
        self.assertIn("setup: --setup: build not said", replay_log)
        w, h, _, _ = card_compare.png_compare.read_png(out / "auto_01_side.png")
        self.assertEqual((w, h), (3 * 640, 480))
        # the set's lines and its flight file
        self.assertIn("the picture GX frame 100: the replay's frame_0001, the same frame", text)
        self.assertIn("taken for: geometry output at draw 1000, GX frame 98", text)
        self.assertIn("640x480, frame 300, GX frame 100", text)
        self.assertIn("2 frames: geometry 2, texture 1, GX rule 1, coherency 0; 2 draws marked", text)
        self.assertIn("draw 1000 vsh 9d2757d2 psh 97c8e41a: GEOMETRY output", text)
        self.assertIn("draw 1002 vsh af3b677a psh 204254ff: TEXTURE-FAULT", text)

    def test_a_planted_difference_found_where_it_is(self):
        res = self.card("block", 80, 560, ["press_01"], block=(200, 120, 240, 150))
        rc, text, _ = self.run_tool(res)
        self.assertEqual(rc, 0, text)
        row = self.row(text, "press_01")
        share = 100.0 * 40 * 30 / (480 * 480)
        self.assertAlmostEqual(float(row.split()[2].rstrip("%")), share, delta=0.01)
        self.assertAlmostEqual(float(row.split()[1].rstrip("%")), share, delta=0.01)  # (>8: exactly the block)
        self.assertIn("x 200..239 y 120..149", row)
        self.assertIn("top left-middle", row)

    def test_bars_not_black_are_compared(self):
        res = self.card("bars", 80, 560, ["auto_01"], bars=60)
        rc, text, _ = self.run_tool(res)
        self.assertEqual(rc, 0, text)
        self.assertIn(f"bars: the console's brightest 60, the replay's 0; {160 * 480} pixels differ by more than 32 "
                      "(NOT black)", text)
        self.assertIn("columns 80..560 of 640", text)

    def test_the_captures_own_setup_wins(self):
        setup = b"build abc123\nsetup 1\naspect 16:9\npicture 100 440 640\n"
        cap = b"WLNV2ACP" + struct.pack("<II", 3, 64 << 20) + b"C" + struct.pack("<I", len(setup)) + setup + b"E"
        res = self.card("own", 100, 540, [], caps={"auto_01": cap}, video=False)
        write_bmp(res / "shots" / "auto_01.bmp", self.console_picture(100, 540))
        rc, text, out = self.run_tool(res)
        self.assertEqual(rc, 0, text)
        self.assertIn("set-up: the capture's; builds: the console's abc123, the replay's fake1", text)
        self.assertFalse((out / "auto_01_setup.txt").exists())
        self.assertIn("setup: the capture's: build abc123", (out / "auto_01.log").read_text())
        self.assertEqual(self.row(text, "auto_01").split()[2], "0.00%")

    def test_the_setup_beside_the_set_then_the_logs_setup_lines(self):
        res = self.card("beside", 100, 540, ["auto_01", "auto_02"], video=False, setup_lines=True)
        (res / "play" / "auto_01_setup.txt").write_text("setup 1\nbuild beside1\npicture 100 440 640\n")
        rc, text, out = self.run_tool(res)
        self.assertEqual(rc, 0, text)
        self.assertIn("set-up: beside the set (auto_01_setup.txt); builds: the console's beside1", text)
        self.assertIn("set-up: from log-00.log", text)
        made = (out / "auto_02_setup.txt").read_text()
        for line in ("picture 100 440 640", "narrow 160 480", "switch liftviewold virtual", "switch madeindex file",
                     "switch vcache file 2048"):
            self.assertIn(line + "\n", made)
        self.assertNotIn("switches of the title folder", made)

    def test_refusals(self):
        res = self.card("refuse", 80, 560, ["auto_01", "auto_02"], caps={"auto_01": "mismatch", "auto_02": "nolayout"})
        rc, text, _ = self.run_tool(res)
        self.assertEqual(rc, 1, text)
        self.assertRegex(self.row(text, "auto_01"), r"refused: the console drew 16:9, this replay 4:3 .* REFUSED")
        self.assertRegex(self.row(text, "auto_02"), r"refused: the replay does not say the layout it drew")
        self.assertNotIn("auto_01_side.png", text)
        rc, text, _ = self.run_tool(res, "--allow-mismatch")
        self.assertEqual(rc, 0, text)  # (compared anyway, each said)
        self.assertRegex(self.row(text, "auto_01"), r"0\.00% .* MISMATCH")
        self.assertRegex(self.row(text, "auto_02"), r"0\.00% .* MISMATCH")
        self.assertIn("set-up MISMATCH, compared anyway (--allow-mismatch): the console drew 16:9, this replay 4:3", text)
        # no set-up at all: no capture's, no file, no [VIDEO] line
        res = self.card("unknown", 80, 560, ["auto_01"], video=False)
        rc, text, _ = self.run_tool(res)
        self.assertEqual(rc, 1, text)
        self.assertIn("refused: the console's set-up is unknown", text)

    def test_no_picture_and_a_failed_replay(self):
        res = self.card("mixed", 80, 560, ["press_01"], caps={"press_02": "ok", "press_03": "fail"})
        os.remove(res / "shots" / "press_01.bmp")
        (res / "shots" / "press_03.bmp").write_bytes((res / "play" / "press_01.cap").read_bytes())  # (not read)
        rc, text, _ = self.run_tool(res, "--sets", "press_01,press_02,press_03", "--jobs", "2")
        self.assertEqual(rc, 1, text)
        self.assertRegex(text, r"press_01 .*no console picture")
        self.assertRegex(text, r"press_03 .*the replay failed \(exit 3")

    def test_bad_usage(self):
        self.assertEqual(card_compare.main([str(Path(self.tmp.name) / "none"), "--replay", str(self.replay)]), 2)
        res = self.card("usage", 80, 560, ["auto_01"])
        self.assertEqual(card_compare.main([str(res), "--replay", str(res / "log-00.log")]), 2)

    def test_command_line(self):
        res = self.card("cli", 80, 560, ["auto_01"])
        tool = HERE.parents[2] / "tools" / "card_compare.py"
        p = subprocess.run([sys.executable, str(tool), str(res), "--replay", str(self.replay), "--out",
                            str(res / "o")], capture_output=True, text=True, check=False)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertIn("card_compare: 1 sets", p.stdout)


if __name__ == "__main__":
    unittest.main()
