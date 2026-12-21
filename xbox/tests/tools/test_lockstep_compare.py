#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for xbox/tools/lockstep_compare.py on synthetic logs (the lines xbox/runtime/lockstep.c writes): two runs that
agree; a region that differs from one frame on, named with its user mapping and its XBE section, the GPU's first
differing flip, the next round's window; a window's first differing page; two dumps' first differing words; the watch's
first differing change; settings that differ said first; a log without points refused."""

import io
import os
import struct
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import lockstep_compare  # noqa: E402

HEADER = ("[I][lockstep] v1 {where} every=30 from={frm} to={to} pages={pages} dump=none watch=0:0 max=4000 gpu=on "
          "ram_pages=16384 region_kb=64 deterministic=1")


def point(p, f, t, all_, gpu, regions, window=False, pages=None, flips=None):
    lines = [f"[I][lockstep] p={p} f={f} vb={f * 2} t={t} all={all_} gpu={gpu} n={len(regions)} pages=3 hashed=9"
             + (" window" if window else "")]
    if regions:
        lines.append(f"[I][lockstep] p={p} r " + " ".join(f"{r:x}={d}" for r, d in regions.items()))
    if flips:
        lines.append(f"[I][lockstep] p={p} g " + " ".join(f"{a}:{b}:{c}" for a, b, c in flips))
    if pages:
        lines.append(f"[I][lockstep] p={p} pg " + " ".join(f"{k:x}={d}" for k, d in pages.items()))
    return lines


def write(dirname, name, lines):
    path = os.path.join(dirname, name)
    Path(path).write_text("\n".join(["[I][xbboot] other lines"] + lines) + "\n")
    return path


def run(argv):
    out = io.StringIO()
    with redirect_stdout(out):
        code = lockstep_compare.main(argv)
    return code, out.getvalue()


def xbe(path):
    """A minimal XBE: base 0x10000, one section ".data" at 0x20000 of 0x10000 bytes."""
    data = bytearray(0x400)
    data[0:4] = b"XBEH"
    struct.pack_into("<I", data, 0x104, 0x10000)
    struct.pack_into("<II", data, 0x11C, 1, 0x10000 + 0x200)
    struct.pack_into("<IIIIII", data, 0x200, 0, 0x20000, 0x10000, 0, 0, 0x10000 + 0x300)
    data[0x300:0x306] = b".data\0"
    Path(path).write_bytes(bytes(data))


class Compare(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.d = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def base(self, where, last_region, flips_b=None, t2=3000):
        lines = [HEADER.format(where=where, frm=1, to=0, pages="all")]
        lines += point(0, 30, 1000, "11111111", "1,100,aaaaaaaa", {0: "00000001", 3: "00000003", 0x10: "00000010"},
                       flips=[(1, 100, "aaaaaaaa")])
        lines.append("[I][lockstep] map 20000:30000:16 400000:100000:32")
        lines.append("[I][lockstep] map end p=0 runs=2")
        lines += point(1, 60, 2000, "22222222", "2,200,bbbbbbbb", {3: "00000033"}, flips=[(2, 200, "bbbbbbbb")])
        lines += point(2, 90, t2, "33333333" if last_region == "00000333" else "44444444",
                       "3,300,cccccccc" if flips_b is None else flips_b,
                       {3: last_region}, flips=[(3, 300, "cccccccc" if flips_b is None else "dddddddd")])
        return lines

    def test_the_same_game(self):
        a = write(self.d, "a.log", self.base("host", "00000333"))
        b = write(self.d, "b.log", self.base("wii", "00000333"))
        code, out = run([a, b])
        self.assertEqual(0, code, out)
        self.assertIn("the same game", out)
        self.assertIn("up to frame 90", out)

    def test_a_region_differs(self):
        a = write(self.d, "a.log", self.base("host", "00000333"))
        b = write(self.d, "b.log", self.base("wii", "00000999", flips_b="3,300,dddddddd", t2=3040))
        x = os.path.join(self.d, "default.xbe")
        xbe(x)
        nxt = os.path.join(self.d, "next.txt")
        code, out = run([a, b, "--xbe", x, "--next", nxt])
        self.assertEqual(1, code, out)
        self.assertIn("FIRST DIFFERENCE at frame 90", out)
        self.assertIn("the last agreeing point: frame 60", out)
        self.assertIn("virtual time 3000 on host, 3040 on wii (+40 ns", out)
        # region 3 = phys 30000-40000, mapped at va 20000 = the .data section
        self.assertIn("region 3: phys 00030000-00040000: va 00020000+10000 [.data+0]", out)
        self.assertIn("1 of 3 regions", out)
        self.assertIn("GPU: flip 3", out)
        self.assertEqual("every=30 from=61 to=90 pages=30000-40000 dump=all\n", Path(nxt).read_text())

    def test_settings_differ(self):
        a = write(self.d, "a.log", self.base("host", "00000333"))
        lines = self.base("wii", "00000333")
        lines[0] = lines[0].replace("every=30", "every=10")
        b = write(self.d, "b.log", lines)
        code, out = run([a, b])
        self.assertIn("WARNING: the settings differ: every=30 on host, every=10 on wii", out)

    def window(self, where, all2, region2, page_digest, word, value=None, fn=0):
        """A window run over frames 61..62 whose frame 62 is the console's own (or the host's), with a dump of page
        30 and, with `value`, the watch's two changes."""
        lines = [HEADER.format(where=where, frm=61, to=62, pages="30000-31000")]
        lines += point(0, 30, 1000, "11111111", "1,100,aaaaaaaa", {3: "00000003"})
        lines.append("[I][lockstep] map 20000:30000:16")
        lines.append("[I][lockstep] map end p=0 runs=1")
        if value is not None:
            lines.append("[I][lockstep] base 1000")
            lines.append("[I][lockstep] watch on f=61 va=80030040 phys=30040 bytes=8 now 0000000000000000")
        lines += point(1, 61, 2000, "22222222", "1,100,aaaaaaaa", {3: "00000004"}, window=True,
                       pages={0x30: "00000aaa"})
        if value is not None:
            lines.append("[I][lockstep] w 0 f=61 t=2100 th=3:main 0100000000000000 from 1100 1210")
            lines.append(f"[I][lockstep] w 1 f=62 t=2500 th=3:main {value} from {fn:x} 1210")
        lines += point(2, 62, 3000, all2, "1,100,aaaaaaaa", {3: region2}, window=True, pages={0x30: page_digest})
        lines.append("[I][lockstep] dump f=62 sd:/xbox/halo/play/lockstep_f62.bin 30000-31000 bytes=4096")
        os.makedirs(os.path.join(self.d, where), exist_ok=True)
        data = bytearray(4096)
        struct.pack_into("<f", data, 0x40, word)
        Path(os.path.join(self.d, where, "lockstep_f62.bin")).write_bytes(bytes(data))
        return write(os.path.join(self.d, where), "log.log", lines)

    def test_dump_folds_the_nan_sign(self):
        """With nan=fold on both sides a word that differs only by the default NaN's sign (0x7FC00000 on the Wii,
        0xFFC00000 on the host) is said apart and not counted; other words still are."""
        logs = []
        for where, nan, other in (("host", 0xFFC00000, 1.0), ("wii", 0x7FC00000, 2.0)):
            log = self.window(where, "33333333" if where == "host" else "77777777", "00000005", "00000bbb", other)
            Path(log).write_text(Path(log).read_text().replace("deterministic=1", "deterministic=1 nan=fold"))
            dump = Path(self.d, where, "lockstep_f62.bin")
            data = bytearray(dump.read_bytes())
            struct.pack_into("<I", data, 0x80, nan)
            dump.write_bytes(bytes(data))
            logs.append(log)
        code, out = run(logs)
        self.assertEqual(1, code, out)
        self.assertIn("dump f=62: 1 words differ only by the default NaN's sign (nan=fold: alike), the first at phys "
                      "00030080", out)
        self.assertIn("DUMP f=62: 1 words of 1024 differ", out)
        self.assertNotIn("the settings differ", out)
        self.assertEqual(0xFFF80000, lockstep_compare.nan_fold(struct.pack("<I", 0x7FF80000), 0))
        self.assertEqual(0x7FC00001, lockstep_compare.nan_fold(struct.pack("<I", 0x7FC00001), 0))

    def test_nan_setting_differs(self):
        a = write(self.d, "a.log", self.base("host", "00000333"))
        lines = self.base("wii", "00000333")
        lines[0] = lines[0] + " nan=fold"
        b = write(self.d, "b.log", lines)
        code, out = run([a, b])
        self.assertIn("WARNING: the settings differ: nan=exact on host, nan=fold on wii", out)

    def test_window_and_dump_give_the_watch(self):
        a = self.window("host", "33333333", "00000005", "00000bbb", 1.0)
        b = self.window("wii", "77777777", "00000007", "00000ccc", 1.0000001)
        code, out = run([a, b])
        self.assertEqual(1, code, out)
        self.assertIn("FIRST DIFFERENCE at frame 62 (point 2); the last agreeing point: frame 61", out)
        self.assertIn("WINDOW: the first frame that differs is 62; 1 of the pages= pages differ:", out)
        self.assertIn("page 30: phys 00030000-00031000: va 00020000+1000", out)
        self.assertIn("DUMP f=62: 1 words of 1024 differ", out)
        self.assertIn("phys 00030040 (va 00020040): 3f800000 / 3f800001  as floats 1 / 1.00000012", out)
        self.assertIn("next round's lockstep: every=30 from=61 to=62 pages=30000-31000 dump=62 watch=80030040:8", out)

    def test_watch_names_the_change(self):
        a = self.window("host", "33333333", "00000005", "00000bbb", 1.0, "0000803f00000000", 0x1100)
        b = self.window("wii", "77777777", "00000007", "00000ccc", 1.0000001, "0100803f00000000", 0x1300)
        code, out = run([a, b])
        self.assertEqual(1, code, out)
        self.assertIn("WATCH: change 1 differs (frame 62 / 62, virtual time 2500 / 2500)", out)
        self.assertIn("host: 0000803f00000000 by thread 3:main in 1100 1210", out)
        self.assertIn("wii: 0100803f00000000 by thread 3:main in 1300 1210", out)
        self.assertIn("the change before (the same on both): 0100000000000000", out)
        self.assertNotIn("next round", out)

    def test_no_points(self):
        a = write(self.d, "a.log", ["[I][xbboot] nothing"])
        code, _ = run([a, a])
        self.assertEqual(2, code)

    def test_summary(self):
        a = write(self.d, "a.log", self.base("host", "00000333"))
        code, out = run(["--summary", a])
        self.assertEqual(0, code)
        self.assertIn("3 points, frames 30..90", out)


if __name__ == "__main__":
    unittest.main()
