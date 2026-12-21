#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""xbox/d3d8/tools/d3d8conf_compare.py on synthetic pictures (no console's): a console folder against a host one,
a picture the same, one within the threshold, one beyond it, versions that disagree, a scene not run, a FAIL
line, a corrupt file (refused before anything is made from it) and the diff picture.

    test_d3d8conf_compare.py TOOL"""

import struct
import subprocess
import sys
import tempfile
from pathlib import Path

W, H = 16, 8


def fnv(rgb):
    h = 2166136261
    for b in rgb:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def picture(path, rgb):
    path.write_bytes(struct.pack("<4sIII", b"D3C1", W, H, fnv(rgb)) + bytes(rgb))


def base():
    return bytearray((x * 13 + y * 7 + c * 50) & 0xFF for y in range(H) for x in range(W) for c in range(3))


def run(tool, *args):
    p = subprocess.run([sys.executable, "-I", str(tool), *map(str, args)], capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


def row(out, build, scene):
    """the fields of the compare's line for build and scene ([] when none)"""
    for line in out.splitlines():
        f = line.split()
        if f[:2] == [str(build), scene]:
            return f
    return []


def check(cond, what, out):
    if not cond:
        print(f"FAIL: {what}\n{out}")
        sys.exit(1)


def main():
    tool = Path(sys.argv[1])
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        con, host, diff = tmp / "console", tmp / "host", tmp / "diff"
        con.mkdir()
        host.mkdir()
        picture(host / "host_clear.bin", base())
        picture(host / "host_fan.bin", base())
        picture(con / "3911_clear.bin", base())
        near = base()
        near[3 * 5] = (near[3 * 5] + 3) & 0xFF
        picture(con / "4361_clear.bin", near)
        far = base()
        far[3 * (W * 2 + 4) + 1] ^= 0x80
        picture(con / "3911_fan.bin", far)
        (con / "console_index.txt").write_text("3911 clear 0 ok\n4361 clear 0 ok\n3911 fan 0 ok\n5849 fan 0 FAIL\n")
        code, out = run(tool, con, host, "--diff", diff)
        check(code == 1, "a picture beyond the threshold fails the compare", out)
        check(row(out, 3911, "clear")[2:6] == ["same", "0", "0", "0"], "the same picture", out)
        check(row(out, 4361, "clear")[2:6] == ["within", "1", "0", "3"], "a picture within", out)
        check(row(out, 3911, "fan")[2:6] == ["BEYOND", "1", "1", "128"] and "first (4,2)" in out,
              "a picture beyond, where", out)
        check(row(out, 5849, "fan")[2:4] == ["NOT", "RUN"], "a scene without its file", out)
        check("versions differ on the console in clear" in out, "versions that disagree", out)
        check((diff / "3911_fan_diff.png").is_file() and not (diff / "4361_clear_diff.png").exists(),
              "the diff picture of the picture beyond only", out)
        # within everywhere, every line ok: 0
        (con / "3911_fan.bin").unlink()
        (con / "4361_clear.bin").unlink()
        (con / "console_index.txt").write_text("3911 clear 0 ok\n")
        code, out = run(tool, con, host)
        check(code == 0, "all the same", out)
        # a FAIL line fails even when the picture is the same
        (con / "console_index.txt").write_text("3911 clear 0 FAIL\n")
        code, out = run(tool, con, host)
        check(code == 1 and "the console logged FAIL" in out, "a FAIL line", out)
        # a corrupt file: refused (2), its sizes checked first
        (con / "4361_clear.bin").write_bytes(struct.pack("<4sIII", b"D3C1", 100000, 100000, 0) + b"\0" * 30)
        code, out = run(tool, con, host)
        check(code == 2 and "not a d3d8conf picture" in out, "a corrupt header", out)
        (con / "4361_clear.bin").write_bytes(struct.pack("<4sIII", b"D3C1", W, H, 1) + bytes(base()))
        code, out = run(tool, con, host)
        check(code == 2 and "hash" in out, "pixels unlike their hash", out)
    print("ok")


if __name__ == "__main__":
    main()
