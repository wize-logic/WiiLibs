#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A stream of the console's pictures (the play steps `stream on [<name>]` / `stream off`) into PNGs.

    shotstream.py FILE.wlss [--out DIR] [--range A:B] [--every K] [--sheet N] [--info]

FILE is shots/<name>.wlss from the title folder (xbox/runtime/shotstream.h): every frame the console presented while
the stream was on, box-filtered by GX's EFB copy to half size (320x240), as GX's RGB565 tiles, each with a header (its
number among the frames presented since `stream on`, the play harness's frame, the GX frame, the guest GPU's flip,
the frames dropped before it, its time). A gap in the numbers is a frame dropped: the SD card's writer still had every
slot. A file cut short (the run crashed, the card pulled) is read up to its last whole frame.

The flight video's files (xbox/runtime/flightvideo.h: shots/<set>_fv.wlss, <run>_fv_NN.wlss) are read the same way:
the last frames the TV showed whole (the XFB's 4:2:2, 640x480), each header also saying its number among the frames
presented and when it reached the screen and for how many retraces (0: never shown, a frame dropped).

- PNGs: DIR/<name>_<number>.png (DIR: FILE's name without .wlss), and DIR/index.txt, a line a frame: number, frame,
  GX frame, flip, time (ms), dropped so far;
- --range A:B: the frames numbered A to B (either may be left out); --every K: one frame in K;
- --sheet N: contact sheets of N frames each instead (DIR/<name>_sheet_<first>.png), a grid of the frames each with
  its number and GX frame written under it, a dropped frame's place left dark red;
- --info: the file's numbers only (frames, gaps, the end record).

Exit status: 0, 1 for a file that is not a stream, 2 bad usage.
"""

from __future__ import annotations

import argparse
import math
import os
import struct
import sys
import zlib

FILE_HEAD = 64
FRAME_HEAD = 64
FORMAT_RGB565 = 1
FORMAT_YUYV = 2

try:  # (numpy only makes it faster)
    import numpy as _np
except ImportError:  # pragma: no cover
    _np = None


class StreamError(Exception):
    pass


class Frame:
    __slots__ = ("width", "height", "seq", "frame", "gx", "flip", "dropped", "time_us", "fmt", "pixels",
                 "queued", "shown", "retraces", "present")

    def __init__(self, width, height, seq, frame, gx, flip, dropped, time_us, fmt, pixels, extra=(0, 0, 0, 0)):
        self.width, self.height, self.seq, self.frame, self.gx = width, height, seq, frame, gx
        self.flip, self.dropped, self.time_us, self.fmt, self.pixels = flip, dropped, time_us, fmt, pixels
        # (the flight video's: the retrace at its present, the one it reached the screen at, the retraces shown, its
        # number among the frames presented; 0 in a stream)
        self.queued, self.shown, self.retraces, self.present = extra


class Stream:
    def __init__(self):
        self.name = ""
        self.slots = 0
        self.start_us = 0
        self.frames: list[Frame] = []
        self.end: dict | None = None
        self.truncated = False


def parse(data: bytes) -> Stream:
    if len(data) < FILE_HEAD or data[:4] != b"WLSS":
        raise StreamError("not a picture stream (no WLSS header)")
    version, head, frame_head, fmt, slots, start = struct.unpack_from("<IIIIIQ", data, 4)
    if version != 1 or head < FILE_HEAD or frame_head < FRAME_HEAD:
        raise StreamError(f"unknown stream version {version} (header {head}, frame header {frame_head})")
    s = Stream()
    s.name = data[32:64].split(b"\0", 1)[0].decode("ascii", "replace")
    s.slots = slots
    s.start_us = start
    at = head
    while at + 4 <= len(data):
        tag = data[at:at + 4]
        if tag == b"WLSE":
            if at + 24 <= len(data):
                p, t, d, w, f = struct.unpack_from("<IIIII", data, at + 4)
                s.end = {"presented": p, "taken": t, "dropped": d, "written": w, "failed": f}
            break
        if tag != b"WLSF" or at + frame_head > len(data):
            s.truncated = True
            break
        w, h, nbytes, seq, frame, gx, flip, dropped, t_us, ffmt = struct.unpack_from("<HHIIIIIIQI", data, at + 4)
        if at + frame_head + nbytes > len(data):
            s.truncated = True
            break
        if (ffmt != FORMAT_RGB565 or nbytes < rgb565_bytes(w, h)) and (ffmt != FORMAT_YUYV or nbytes < w * h * 2):
            raise StreamError(f"frame {seq}: format {ffmt}, {nbytes} bytes for {w}x{h}")
        extra = struct.unpack_from("<IIII", data, at + 44)
        s.frames.append(Frame(w, h, seq, frame, gx, flip, dropped, t_us, ffmt,
                              data[at + frame_head:at + frame_head + nbytes], extra))
        at += frame_head + nbytes
    if s.end is None:
        s.truncated = True
    return s


def rgb565_bytes(w: int, h: int) -> int:
    return ((w + 3) // 4) * ((h + 3) // 4) * 32


def yuyv_rgb(fr: Frame) -> bytes:
    """The XFB's 4:2:2 (Y0 Cb Y1 Cr each two pixels) to RGB rows, as wl/platform/xfb.c's wl_xfb_decode_line."""
    w, h = fr.width, fr.height
    if _np is not None:
        v = _np.frombuffer(fr.pixels, dtype=_np.uint8, count=w * h * 2).reshape(h, w // 2, 4).astype(_np.int32)
        y = _np.empty((h, w), _np.int32)
        y[:, 0::2] = v[:, :, 0]
        y[:, 1::2] = v[:, :, 2]
        d = _np.repeat(v[:, :, 1] - 128, 2, axis=1)
        e = _np.repeat(v[:, :, 3] - 128, 2, axis=1)
        c = 298 * (y - 16)
        rgb = _np.stack([(c + 409 * e + 128) >> 8, (c - 100 * d - 208 * e + 128) >> 8, (c + 516 * d + 128) >> 8],
                        axis=-1)
        return _np.clip(rgb, 0, 255).astype(_np.uint8).tobytes()
    out = bytearray(w * h * 3)
    px = fr.pixels
    for yy in range(h):
        for x in range(w):
            q = (yy * w + (x & ~1)) * 2
            c = 298 * (px[q + (x & 1) * 2] - 16)
            d, e = px[q + 1] - 128, px[q + 3] - 128
            o = (yy * w + x) * 3
            out[o] = max(0, min(255, (c + 409 * e + 128) >> 8))
            out[o + 1] = max(0, min(255, (c - 100 * d - 208 * e + 128) >> 8))
            out[o + 2] = max(0, min(255, (c + 516 * d + 128) >> 8))
    return bytes(out)


def untile(fr: Frame) -> bytes:
    """A frame's pixels to RGB rows: GX's RGB565 tiles (4x4 pixels, big-endian u16s), or the XFB's 4:2:2."""
    if fr.fmt == FORMAT_YUYV:
        return yuyv_rgb(fr)
    w, h = fr.width, fr.height
    tx = (w + 3) // 4
    ty = (h + 3) // 4
    if _np is not None:
        v = _np.frombuffer(fr.pixels, dtype=">u2", count=tx * ty * 16).reshape(ty, tx, 4, 4)
        v = v.transpose(0, 2, 1, 3).reshape(ty * 4, tx * 4)[:h, :w].astype(_np.uint32)
        r = (v >> 11) & 31
        g = (v >> 5) & 63
        b = v & 31
        rgb = _np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], axis=-1)
        return rgb.astype(_np.uint8).tobytes()
    out = bytearray(w * h * 3)
    px = fr.pixels
    for y in range(h):
        for x in range(w):
            i = (((y >> 2) * tx + (x >> 2)) * 16 + (y & 3) * 4 + (x & 3)) * 2
            v = (px[i] << 8) | px[i + 1]
            r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
            o = (y * w + x) * 3
            out[o] = (r << 3) | (r >> 2)
            out[o + 1] = (g << 2) | (g >> 4)
            out[o + 2] = (b << 3) | (b >> 2)
    return bytes(out)


def write_png(path: str, w: int, h: int, rgb: bytes) -> None:
    raw = bytearray()
    stride = w * 3
    for y in range(h):
        raw.append(0)
        raw += rgb[y * stride:(y + 1) * stride]

    def chunk(kind: bytes, body: bytes) -> bytes:
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(bytes(raw), 6)))
        f.write(chunk(b"IEND", b""))


# a 3x5 font for the sheets' labels: digits, a space, '/', 'g', 'x'
FONT = {
    "0": "111101101101111", "1": "010110010010111", "2": "111001111100111", "3": "111001111001111",
    "4": "101101111001001", "5": "111100111001111", "6": "111100111101111", "7": "111001001001001",
    "8": "111101111101111", "9": "111101111001111", " ": "000000000000000", "/": "001001010100100",
    "g": "011101011001110", "x": "000101010101000",
}


def draw_text(img: bytearray, iw: int, x0: int, y0: int, text: str, scale: int = 2) -> None:
    for k, ch in enumerate(text):
        bits = FONT.get(ch, FONT[" "])
        for i, bit in enumerate(bits):
            if bit != "1":
                continue
            cx, cy = x0 + (k * 4 + i % 3) * scale, y0 + (i // 3) * scale
            for dy in range(scale):
                for dx in range(scale):
                    o = ((cy + dy) * iw + cx + dx) * 3
                    if 0 <= o < len(img) - 2:
                        img[o:o + 3] = b"\xff\xff\xff"


def select(s: Stream, rng: str | None, every: int) -> list[Frame]:
    a, b = 0, None
    if rng:
        lo, _, hi = rng.partition(":")
        a = int(lo) if lo else 0
        b = int(hi) if hi else None
    out = [f for f in s.frames if f.seq >= a and (b is None or f.seq <= b)]
    return out[::max(1, every)]


def sheets(s: Stream, frames: list[Frame], n: int, out_dir: str) -> list[str]:
    """Contact sheets of n frame numbers each (the dropped ones' places dark red), in their numbering."""
    if not frames:
        return []
    by_seq = {f.seq: f for f in frames}
    w = max(f.width for f in frames)
    h = max(f.height for f in frames)
    cols = math.ceil(math.sqrt(n))
    rows = math.ceil(n / cols)
    label = 14
    tw, th = w + 4, h + label + 4
    paths = []
    first, last = frames[0].seq, frames[-1].seq
    for base in range(first, last + 1, n):
        iw, ih = cols * tw, rows * th
        img = bytearray(iw * ih * 3)
        for k in range(n):
            seq = base + k
            if seq > last:
                break
            x0, y0 = (k % cols) * tw + 2, (k // cols) * th + 2
            fr = by_seq.get(seq)
            if fr is None:
                for y in range(h):
                    o = ((y0 + y) * iw + x0) * 3
                    img[o:o + w * 3] = b"\x40\x00\x00" * w
                draw_text(img, iw, x0 + 2, y0 + h + 2, f"{seq}")
                continue
            rgb = untile(fr)
            for y in range(fr.height):
                o = ((y0 + y) * iw + x0) * 3
                img[o:o + fr.width * 3] = rgb[y * fr.width * 3:(y + 1) * fr.width * 3]
            draw_text(img, iw, x0 + 2, y0 + h + 2, f"{seq} gx{fr.gx}")
        path = os.path.join(out_dir, f"{s.name or 'stream'}_sheet_{base:05d}.png")
        write_png(path, iw, ih, bytes(img))
        paths.append(path)
    return paths


def info(s: Stream) -> str:
    seqs = [f.seq for f in s.frames]
    gaps = sum(1 for a, b in zip(seqs, seqs[1:]) if b != a + 1)
    missing = (seqs[-1] - seqs[0] + 1 - len(seqs)) if seqs else 0
    lines = [f"stream {s.name}: {len(s.frames)} frames, numbers {seqs[0] if seqs else '-'}..{seqs[-1] if seqs else '-'}"
             f", {missing} missing in {gaps} gaps, {s.slots} slots"]
    if s.frames:
        span = (s.frames[-1].time_us - s.frames[0].time_us) / 1e6
        gx = s.frames[-1].gx - s.frames[0].gx + 1
        lines.append(f"  GX frames {s.frames[0].gx}..{s.frames[-1].gx} ({gx}), {span:.1f} s"
                     + (f", {len(s.frames) / span:.1f} frames a second kept" if span > 0 else ""))
    if s.frames and s.frames[0].fmt == FORMAT_YUYV:
        shown = [f for f in s.frames if f.shown]
        lines.append(f"  the flight video's: {s.frames[0].width}x{s.frames[0].height} whole, presented "
                     f"{s.frames[0].present}..{s.frames[-1].present}, {len(shown)} shown "
                     f"({', '.join(str(f.retraces) for f in s.frames)} retraces each), "
                     f"{len(s.frames) - len(shown)} never shown")
    if s.end:
        e = s.end
        lines.append(f"  end: {e['presented']} presented, {e['taken']} taken, {e['dropped']} dropped, "
                     f"{e['written']} written, {e['failed']} failed")
    if s.truncated:
        lines.append("  the file ends early (no end record): read up to its last whole frame")
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("file")
    ap.add_argument("--out")
    ap.add_argument("--range")
    ap.add_argument("--every", type=int, default=1)
    ap.add_argument("--sheet", type=int, default=0, metavar="N")
    ap.add_argument("--info", action="store_true")
    a = ap.parse_args(argv)
    if a.sheet < 0 or a.every < 1:
        ap.error("--sheet and --every take a positive count")
    try:
        with open(a.file, "rb") as f:
            s = parse(f.read())
    except (OSError, StreamError) as e:
        print(f"shotstream: {a.file}: {e}", file=sys.stderr)
        return 1
    print(info(s))
    if a.info:
        return 0
    out = a.out or os.path.splitext(a.file)[0]
    os.makedirs(out, exist_ok=True)
    frames = select(s, a.range, a.every)
    if a.sheet:
        paths = sheets(s, frames, a.sheet, out)
        print(f"{len(paths)} sheets in {out}")
        return 0
    with open(os.path.join(out, "index.txt"), "w") as idx:
        idx.write("# number frame gx_frame flip time_ms dropped_so_far [present queued_retrace shown_retrace "
                  "retraces_shown]\n")
        for fr in frames:
            write_png(os.path.join(out, f"{s.name or 'stream'}_{fr.seq:05d}.png"), fr.width, fr.height, untile(fr))
            tail = f" {fr.present} {fr.queued} {fr.shown} {fr.retraces}" if fr.fmt == FORMAT_YUYV else ""
            idx.write(f"{fr.seq} {fr.frame} {fr.gx} {fr.flip} {fr.time_us / 1000:.1f} {fr.dropped}{tail}\n")
    print(f"{len(frames)} pictures in {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
