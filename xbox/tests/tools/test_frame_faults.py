#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for xbox/tools/frame_faults.py on synthetic streams: a textured scene the camera pans over, a weapon and an
ammo counter that hold still, and one planted fault a stream (a flat slab, a streaked slab, a tinted floor, a thin dark
spike, a digit drawn away from its place) found in its frame and only there; a clean stream, a muzzle flash, an effect
that lasts several frames and a fast turn found clean. Skipped without numpy."""

import io
import os
import struct
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
try:
    import numpy as np
except ImportError:  # pragma: no cover
    print("numpy not found: skipped")
    sys.exit(77)
import frame_faults  # noqa: E402
import shotstream  # noqa: E402

W = H = 96
N = 12
K = 6              # the frame a fault is planted in

DIGIT = {"1": ["01", "11", "01", "01", "01", "01"], "4": ["101", "101", "111", "001", "001", "001"]}


def world(seed=1, size=320):
    """A wall's texture: smoothed noise in a few colours with panel lines, bigger than a frame."""
    rng = np.random.default_rng(seed)
    n = rng.integers(0, 256, (size, size)).astype(np.float64)
    for _ in range(4):
        n = (n + np.roll(n, 1, 0) + np.roll(n, -1, 0) + np.roll(n, 1, 1) + np.roll(n, -1, 1)) / 5
    n = (n - n.mean()) * 3 + 120
    img = np.stack([n * 0.95, n, n * 0.9], axis=2)
    img[::24, :, :] *= 0.5
    img[:, ::32, :] *= 0.6
    img[size // 2:, :, 2] *= 0.8
    return np.clip(img, 0, 255)


def draw_digits(f, x, y, text, colour=(60, 200, 230)):
    for k, ch in enumerate(text):
        for r, row in enumerate(DIGIT[ch]):
            for c, bit in enumerate(row):
                if bit == "1":
                    f[y + r, x + k * 6 + c] = colour


def scene(n=N, pan=(1, 2), jump=None):
    """n frames over the world, the camera moving pan (dy, dx) a frame; jump: (frame, dy, dx) one frame off."""
    wd = world()
    out = []
    for i in range(n):
        y0, x0 = 40 + i * pan[0], 40 + i * pan[1]
        if jump and i == jump[0]:
            y0, x0 = y0 + jump[1], x0 + jump[2]
        f = wd[y0:y0 + H, x0:x0 + W].copy()
        f[56:, 40:] = (30, 32, 34)                     # the weapon, still
        draw_digits(f, 72, 66, "14")                   # its ammo counter
        out.append(f)
    return out


def rgb565_tiles(f):
    f = np.clip(f, 0, 255).astype(np.uint16)
    v = ((f[..., 0] >> 3) << 11) | ((f[..., 1] >> 2) << 5) | (f[..., 2] >> 3)
    t = v.reshape(H // 4, 4, W // 4, 4).transpose(0, 2, 1, 3)
    return t.astype(">u2").tobytes()


def stream_bytes(frames, name="t"):
    hd = bytearray(64)
    hd[0:4] = b"WLSS"
    struct.pack_into("<IIIIIQ", hd, 4, 1, 64, 64, 1, 8, 0)
    hd[32:32 + len(name)] = name.encode()
    out = bytes(hd)
    for i, f in enumerate(frames):
        px = rgb565_tiles(f)
        fh = bytearray(64)
        fh[0:4] = b"WLSF"
        struct.pack_into("<HHIIIIIIQI", fh, 4, W, H, len(px), i, 100 + i, 1000 + i, i, 0, i * 100000, 1)
        out += bytes(fh) + px
    e = bytearray(64)
    e[0:4] = b"WLSE"
    struct.pack_into("<IIIII", e, 4, len(frames), len(frames), 0, len(frames), 0)
    return out + bytes(e)


def run(frames):
    s = shotstream.parse(stream_bytes(frames))
    rgb, seqs, gxs = frame_faults.frames_rgb(s)
    E, SY, SX = frame_faults.matches(rgb)
    return frame_faults.scan(rgb, seqs, gxs, E, SY, SX)


class FrameFaults(unittest.TestCase):
    def found(self, frames):
        return {(f["seq"], f["kind"]) for f in run(frames)}

    def test_clean(self):
        self.assertEqual(self.found(scene()), set())

    def test_flat_slab(self):
        fr = scene()
        fr[K][4:52, 4:60] = (70, 66, 64)                # a floor drawn one grey
        self.assertEqual(self.found(fr), {(K, "slab")})

    def test_streaked_slab(self):
        fr = scene()
        rows = fr[K][4:52, 30:31].copy()                 # texture coordinates varying with y only
        fr[K][4:52, 4:60] = rows
        self.assertEqual(self.found(fr), {(K, "slab")})

    def test_tint(self):
        fr = scene()
        fr[K][4:52, 4:60] = fr[K][4:52, 4:60] * (1.0, 1.0, 0.45) + (8, 8, 0)    # the floor turned olive
        self.assertEqual(self.found(fr), {(K, "tint")})

    def test_spike(self):
        fr = scene()
        for k in range(70):                              # a thin dark line across the floor
            y, x = 4 + k * 0.6, 2 + k * 0.8
            fr[K][int(y), int(x)] = (10, 12, 30)
        self.assertEqual(self.found(fr), {(K, "spike")})

    def test_moved_digit(self):
        fr = scene()
        fr[K][66:72, 72:76] = (30, 32, 34)              # the "1" gone from its place ...
        draw_digits(fr[K], 56, 66, "1")                 # ... and drawn 16 px to the left
        self.assertEqual(self.found(fr), {(K, "moved")})

    def test_flash_and_lasting_effect(self):
        fr = scene()
        yy, xx = np.mgrid[0:H, 0:W]
        glow = np.clip(1 - np.hypot(yy - 50, xx - 60) / 22, 0, 1)[..., None]
        fr[K] = np.clip(fr[K] + glow * (200, 160, 60), 0, 255)                   # a muzzle flash, one frame
        for i in range(2, 9):                                                    # a grey cloud for seven frames
            fr[i][4:40, 4:40] = (90, 90, 92)
        self.assertEqual(self.found(fr), set())

    def test_fast_turn(self):
        self.assertEqual(self.found(scene(jump=(K, 0, 24))), set())

    def test_command_line(self):
        fr = scene()
        fr[K][4:52, 4:60] = (70, 66, 64)
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "s.wlss")
            Path(p).write_bytes(stream_bytes(fr))
            cache = os.path.join(d, "m.npz")
            buf = io.StringIO()
            with redirect_stdout(buf):
                st = frame_faults.main([p, "--cache", cache, "--out", d])
            self.assertEqual(st, 3)
            self.assertIn(" slab ", buf.getvalue())
            self.assertTrue(os.path.exists(cache))
            self.assertTrue(any(n.endswith(".png") for n in os.listdir(d)))
            with redirect_stdout(io.StringIO()):
                self.assertEqual(frame_faults.main([p, "--cache", cache, "--range", "0:4"]), 0)
            Path(p).write_bytes(b"nope")
            with redirect_stdout(io.StringIO()):
                self.assertEqual(frame_faults.main([p]), 1)


if __name__ == "__main__":
    unittest.main()
