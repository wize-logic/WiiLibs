#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The console's Direct3D 8 conformance pictures against the host's, scene by scene and version by version
(xbox/d3d8/tests/conformance/d3d8conf.h).

    d3d8conf_compare.py CONSOLE HOST [--threshold N] [--diff DIR]

CONSOLE is the folder wl_d3d8_conformance.dol wrote (sd:/d3d8conf: <build>_<scene>.bin, console_index.txt), HOST
the one `test_d3d8_conformance --out HOST` wrote (host_<scene>.bin, the same for every version since the host
test proves it; a <build>_<scene>.bin there is taken first). For each console picture: the pixels whose
channels differ at all and those beyond the threshold in any channel (red, green, blue; 0..255, default 8 as
tools/png_compare.py's), the largest difference and the differing pixels' bounds; and whether the console's
versions agree among themselves (the same hash). A scene of console_index.txt without its file is NOT RUN; one the
console logged FAIL is said so. --diff DIR writes <build>_<scene>_diff.png for each picture beyond the threshold
(black: the same, grey: within, red: beyond).

Where the console and gxsoft are known to round differently, the note says so: DXT1's third and fourth colours
(GX's CMPR blends 5/8 : 3/8, as wl/gxsoft does, not S3TC's 2/3 : 1/3: the host and the console agree, the Xbox
would not), the fog (GX's fog arithmetic: a few steps), blending and modulation (GX's 8-bit products: 1 step).
A 16:9 console draws the 4:3 picture narrow and reads it back from its own columns: run it at 4:3.

Exit 0 when every picture is within the threshold and every console line ok, 1 when one is not, 2 on a bad file
or bad usage. Files are checked against their header before anything is made from them.
"""
import argparse
import struct
import sys
import zlib
from pathlib import Path

MAGIC = b"D3C1"
HEAD = 16
MAX_SIDE = 4096
NOTES = {
    "textured_quad": "DXT1 colours 2 and 3: GX CMPR 5/8:3/8 (host and console alike); modulation 1 step",
    "depth_blend_fog": "GX fog arithmetic: a few steps; blending 1 step",
    "vertex_program_ps": "the combiners' 8-bit products: 1 step",
    "inline_states": "blending: 1 step",
    "rhw_triangles": "colour interpolation: 1 step",
}


class BadFile(Exception):
    pass


def read_picture(path):
    """(width, height, hash, rgb bytes) of a .bin, checked against its header"""
    size = path.stat().st_size
    if size < HEAD or size > HEAD + 3 * MAX_SIDE * MAX_SIDE:
        raise BadFile(f"{path}: {size} bytes")
    data = path.read_bytes()
    magic, w, h, digest = struct.unpack("<4sIII", data[:HEAD])
    if magic != MAGIC or not (0 < w <= MAX_SIDE and 0 < h <= MAX_SIDE) or len(data) != HEAD + 3 * w * h:
        raise BadFile(f"{path}: not a d3d8conf picture ({magic!r}, {w} x {h}, {len(data)} bytes)")
    return w, h, digest, data[HEAD:]


def fnv(rgb):
    h = 2166136261
    for b in rgb:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def read_index(path):
    """{(build, scene): (hash, status)} of an index file (absent: {})"""
    out = {}
    if not path.is_file():
        return out
    if path.stat().st_size > 1 << 20:
        raise BadFile(f"{path}: too long for an index")
    for line in path.read_text(errors="replace").splitlines():
        f = line.split()
        if len(f) == 4 and f[0].isdigit():
            out[(int(f[0]), f[1])] = (f[2], f[3])
    return out


def write_png(path, w, h, rgb):
    raw = b"".join(b"\0" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)

    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def compare(a, b, w, threshold, want_diff):
    """(differing pixels, beyond, largest, bounds or None, first (x, y, a, b) beyond, diff picture or None)"""
    if a == b:
        return 0, 0, 0, None, None, None
    n = len(a) // 3
    differ = beyond = largest = 0
    x0 = y0 = 1 << 30
    x1 = y1 = -1
    first = None
    diff = bytearray(len(a)) if want_diff else None
    for i in range(n):
        p = 3 * i
        if a[p:p + 3] == b[p:p + 3]:
            continue
        d = max(abs(a[p] - b[p]), abs(a[p + 1] - b[p + 1]), abs(a[p + 2] - b[p + 2]))
        differ += 1
        largest = max(largest, d)
        x, y = i % w, i // w
        x0, y0, x1, y1 = min(x0, x), min(y0, y), max(x1, x), max(y1, y)
        if d > threshold:
            beyond += 1
            if first is None:
                first = (x, y, a[p:p + 3].hex(), b[p:p + 3].hex())
        if diff is not None:
            diff[p:p + 3] = b"\xff\x00\x00" if d > threshold else bytes((min(255, 64 + 16 * d),) * 3)
    return differ, beyond, largest, (x0, y0, x1, y1), first, diff


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("console", type=Path)
    ap.add_argument("host", type=Path)
    ap.add_argument("--threshold", type=int, default=8, help="a channel difference counted beyond (default 8)")
    ap.add_argument("--diff", type=Path, help="write each picture beyond the threshold's differences here")
    args = ap.parse_args(argv)
    if not args.console.is_dir() or not args.host.is_dir():
        print("d3d8conf_compare: CONSOLE and HOST are folders", file=sys.stderr)
        return 2
    if args.diff:
        args.diff.mkdir(parents=True, exist_ok=True)
    try:
        index = read_index(args.console / "console_index.txt")
        pictures = {}
        for p in sorted(args.console.glob("*_*.bin")):
            build, _, scene = p.stem.partition("_")
            if build.isdigit():
                pictures[(int(build), scene)] = p
        keys = sorted(set(pictures) | set(index))
        if not keys:
            print(f"d3d8conf_compare: no pictures in {args.console}", file=sys.stderr)
            return 2
        host_cache, bad, by_scene = {}, 0, {}
        print(f"{'build':>5} {'scene':<18} {'result':<9} {'differ':>7} {'beyond':>7} {'max':>4}  bounds / first beyond / note")
        for build, scene in keys:
            status = index.get((build, scene), ("", "?"))[1]
            path = pictures.get((build, scene))
            if path is None:
                print(f"{build:>5} {scene:<18} NOT RUN")
                bad += 1
                continue
            w, h, digest, rgb = read_picture(path)
            if fnv(rgb) != digest:
                raise BadFile(f"{path}: its pixels do not match its header's hash")
            by_scene.setdefault(scene, {}).setdefault(digest, []).append(build)
            ref = args.host / f"{build}_{scene}.bin"
            if not ref.is_file():
                ref = args.host / f"host_{scene}.bin"
            if not ref.is_file():
                print(f"{build:>5} {scene:<18} NO HOST   (no {ref.name} in {args.host})")
                bad += 1
                continue
            if ref not in host_cache:
                host_cache[ref] = read_picture(ref)
            hw, hh, _, href = host_cache[ref]
            if (hw, hh) != (w, h):
                print(f"{build:>5} {scene:<18} SIZE      console {w} x {h}, host {hw} x {hh}")
                bad += 1
                continue
            differ, beyond, largest, bounds, first, diff = compare(rgb, href, w, args.threshold, args.diff is not None)
            ok = beyond == 0 and status != "FAIL"
            result = "same" if differ == 0 else "within" if beyond == 0 else "BEYOND"
            if status == "FAIL":
                result += "*"
            detail = []
            if bounds:
                detail.append(f"({bounds[0]},{bounds[1]})-({bounds[2]},{bounds[3]})")
            if first:
                detail.append(f"first ({first[0]},{first[1]}) console {first[2]} host {first[3]}")
            if differ and scene in NOTES:
                detail.append(NOTES[scene])
            if status == "FAIL":
                detail.append("the console logged FAIL")
            print(f"{build:>5} {scene:<18} {result:<9} {differ:>7} {beyond:>7} {largest:>4}  {'; '.join(detail)}")
            if diff is not None and beyond:
                write_png(args.diff / f"{build}_{scene}_diff.png", w, h, bytes(diff))
            bad += 0 if ok else 1
        for scene, hashes in sorted(by_scene.items()):
            if len(hashes) > 1:
                groups = "; ".join(f"{d:08x}: {' '.join(map(str, sorted(b)))}" for d, b in hashes.items())
                print(f"versions differ on the console in {scene}: {groups}")
                bad += 1
        print(f"{len(keys)} pictures, {bad} not as the host's (threshold {args.threshold})")
        return 0 if bad == 0 else 1
    except BadFile as e:
        print(f"d3d8conf_compare: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
