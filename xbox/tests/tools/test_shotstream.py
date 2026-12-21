#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for xbox/tools/shotstream.py on a synthetic stream (xbox/runtime/shotstream.h's file): the headers, GX's
RGB565 tiles untiled (with and without numpy), a gap from a dropped frame, a file cut short, the PNGs and their
index, the contact sheets and the command line."""

import os
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import shotstream  # noqa: E402

W, H = 16, 8


def tiles(w, h, colour_at):
    """GX's RGB565 tiles of a picture whose pixel (x, y) is colour_at(x, y), a 16-bit value."""
    out = bytearray()
    for ty in range((h + 3) // 4):
        for tx in range((w + 3) // 4):
            for p in range(16):
                x, y = tx * 4 + p % 4, ty * 4 + p // 4
                out += struct.pack(">H", colour_at(x, y) if x < w and y < h else 0)
    return bytes(out)


def file_head(name="t", slots=8):
    h = bytearray(64)
    h[0:4] = b"WLSS"
    struct.pack_into("<IIIIIQ", h, 4, 1, 64, 64, 1, slots, 123456)
    h[32:32 + len(name)] = name.encode()
    return bytes(h)


def frame(seq, gx, px, dropped=0, w=W, h=H):
    hd = bytearray(64)
    hd[0:4] = b"WLSF"
    struct.pack_into("<HHIIIIIIQI", hd, 4, w, h, len(px), seq, 100 + seq, gx, 7, dropped, seq * 66000, 1)
    return bytes(hd) + px


def end(presented, taken, dropped, written):
    e = bytearray(64)
    e[0:4] = b"WLSE"
    struct.pack_into("<IIIII", e, 4, presented, taken, dropped, written, 0)
    return bytes(e)


def read_png(path):
    data = Path(path).read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    at, w, h, idat = 8, 0, 0, b""
    while at < len(data):
        n = struct.unpack_from(">I", data, at)[0]
        kind = data[at + 4:at + 8]
        body = data[at + 8:at + 8 + n]
        if kind == b"IHDR":
            w, h = struct.unpack_from(">II", body)
        elif kind == b"IDAT":
            idat += body
        at += 12 + n
    raw = zlib.decompress(idat)
    rows = [raw[y * (w * 3 + 1) + 1:(y + 1) * (w * 3 + 1)] for y in range(h)]
    return w, h, rows


# red ramps across, green down, blue on odd pixels
def colour(x, y):
    return (x * 2 & 31) << 11 | (y * 8 & 63) << 5 | (31 if (x + y) % 2 else 0)


def expect_rgb(x, y):
    v = colour(x, y)
    r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
    return (r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)


class ShotStreamTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name
        px = tiles(W, H, colour)
        # frames 0, 1, 3 (2 dropped), the end record
        self.data = file_head() + frame(0, 50, px) + frame(1, 51, px) + frame(3, 53, px, dropped=1) + end(4, 3, 1, 3)
        self.path = os.path.join(self.dir, "t.wlss")
        Path(self.path).write_bytes(self.data)

    def tearDown(self):
        self.tmp.cleanup()

    def test_parse(self):
        s = shotstream.parse(self.data)
        self.assertEqual("t", s.name)
        self.assertEqual(8, s.slots)
        self.assertEqual([0, 1, 3], [f.seq for f in s.frames])
        self.assertEqual([50, 51, 53], [f.gx for f in s.frames])
        self.assertEqual(1, s.frames[2].dropped)
        self.assertEqual(103, s.frames[2].frame)
        self.assertEqual({"presented": 4, "taken": 3, "dropped": 1, "written": 3, "failed": 0}, s.end)
        self.assertFalse(s.truncated)
        self.assertIn("1 missing in 1 gaps", shotstream.info(s))

    def test_not_a_stream(self):
        with self.assertRaises(shotstream.StreamError):
            shotstream.parse(b"BM" + bytes(100))

    def test_cut_short(self):
        s = shotstream.parse(self.data[:64 + 2 * (64 + len(tiles(W, H, colour))) + 100])
        self.assertEqual([0, 1], [f.seq for f in s.frames])
        self.assertTrue(s.truncated)
        self.assertIn("ends early", shotstream.info(s))

    def check_untile(self):
        s = shotstream.parse(self.data)
        rgb = shotstream.untile(s.frames[0])
        for y in range(H):
            for x in range(W):
                o = (y * W + x) * 3
                self.assertEqual(expect_rgb(x, y), tuple(rgb[o:o + 3]), (x, y))

    def test_untile(self):
        self.check_untile()

    def test_untile_without_numpy(self):
        saved = shotstream._np
        shotstream._np = None
        try:
            self.check_untile()
        finally:
            shotstream._np = saved

    def check_flight_video(self):
        # (the flight video's dump: format 2, the XFB's 4:2:2, the frames' present and screen times after 44)
        w, h = 4, 2
        px = bytes([235, 128, 16, 128] * 2 + [81, 90, 81, 240] * 2)  # (white, black; red twice)
        data = bytearray(file_head("fv", 2))
        struct.pack_into("<I", data, 16, 2)
        for i in range(2):
            hd = bytearray(64)
            hd[0:4] = b"WLSF"
            struct.pack_into("<HHIIIIIIQI", hd, 4, w, h, len(px), i, 40 + i, 30 + i, 0, 0, 0, 2)
            struct.pack_into("<IIII", hd, 44, 100 + i, 0 if i else 102, 0 if i else 2, 40 + i)
            data += hd + px
        data += end(2, 2, 0, 2)
        s = shotstream.parse(bytes(data))
        self.assertEqual(2, len(s.frames))
        f0, f1 = s.frames
        self.assertEqual((40, 100, 102, 2), (f0.present, f0.queued, f0.shown, f0.retraces))
        self.assertEqual(0, f1.shown)
        rgb = shotstream.untile(f0)
        self.assertEqual(w * h * 3, len(rgb))
        self.assertEqual((255, 255, 255), tuple(rgb[0:3]))
        self.assertEqual((0, 0, 0), tuple(rgb[3:6]))
        r, g, b = rgb[12:15]
        self.assertTrue(r > 240 and g < 10 and b < 10, (r, g, b))
        self.assertIn("never shown", shotstream.info(s))

    def test_flight_video(self):
        self.check_flight_video()

    def test_flight_video_without_numpy(self):
        saved = shotstream._np
        shotstream._np = None
        try:
            self.check_flight_video()
        finally:
            shotstream._np = saved

    def test_pngs_and_index(self):
        out = os.path.join(self.dir, "out")
        self.assertEqual(0, shotstream.main([self.path, "--out", out]))
        w, h, rows = read_png(os.path.join(out, "t_00003.png"))
        self.assertEqual((W, H), (w, h))
        self.assertEqual(expect_rgb(5, 6), tuple(rows[6][15:18]))
        index = Path(out, "index.txt").read_text().splitlines()
        self.assertEqual("3 103 53 7 198.0 1", index[3])
        self.assertEqual(3, len([n for n in os.listdir(out) if n.endswith(".png")]))

    def test_range_and_every(self):
        out = os.path.join(self.dir, "r")
        self.assertEqual(0, shotstream.main([self.path, "--out", out, "--range", "1:"]))
        self.assertEqual(["t_00001.png", "t_00003.png"], sorted(n for n in os.listdir(out) if n.endswith(".png")))

    def test_sheet(self):
        out = os.path.join(self.dir, "s")
        self.assertEqual(0, shotstream.main([self.path, "--out", out, "--sheet", "4"]))
        w, h, rows = read_png(os.path.join(out, "t_sheet_00000.png"))
        # 2x2 tiles of (W+4) x (H+14+4): frame 0 top left, frame 2 (dropped) dark red bottom left
        self.assertEqual((2 * (W + 4), 2 * (H + 18)), (w, h))
        self.assertEqual(expect_rgb(0, 0), tuple(rows[2][6:9]))
        self.assertEqual((0x40, 0, 0), tuple(rows[H + 18 + 2][6:9]))
        # a label under each frame: white pixels in its strip
        self.assertIn(b"\xff\xff\xff", rows[2 + H + 3])

    def test_bad_file_exit_status(self):
        bad = os.path.join(self.dir, "bad.wlss")
        Path(bad).write_bytes(b"nothing")
        self.assertEqual(1, shotstream.main([bad, "--info"]))


if __name__ == "__main__":
    unittest.main()
