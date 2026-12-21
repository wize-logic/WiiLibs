#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The PS2 side's smoke test (ps2/tests/CMakeLists.txt): a synthetic EE program through the whole chain.

    ps2_smoke.py mkelf <smoke.o> <smoke.elf>
        wraps the assembled object's .text (no relocations: the program is position-independent)
        into an EE executable loaded at 0x00100000, without a linker
    ps2_smoke.py gen <ps2_eerecomp> <smoke.elf> <dir>
        recompiles it into <dir> and writes <dir>/smoke_units.cpp, one file that includes every unit,
        so the build names a single source whatever eerecomp splits the program into
    ps2_smoke.py check <runner> <smoke.elf> [--emulator qemu-ppc]
        runs the recompiled program headless and checks it reached Exit and left the expected words
        at 0x00200000 (smoke.S says what each is)
"""

from __future__ import annotations

import re
import struct
import subprocess
import sys
from pathlib import Path

LOAD = 0x00100000
EXPECTED = [0x37, 0x6E, 0x00005678, 0x00001234, 0x000000AB, 0xAB000000, 0x00001234, 0]


def text_of(obj: bytes) -> tuple[bytes, int]:
    """(.text, e_flags) of a little-endian ELF32 MIPS relocatable; refuses one with relocations."""
    if obj[:6] != b"\x7fELF\x01\x01" or len(obj) < 52:
        raise SystemExit("not a little-endian ELF32 object")
    (e_type, e_machine, _v, _entry, _phoff, shoff, flags, _eh, _phe, _phn, shentsize, shnum,
     shstrndx) = struct.unpack_from("<HHIIIIIHHHHHH", obj, 16)
    if e_machine != 8 or shentsize != 40 or shoff + shnum * 40 > len(obj) or shstrndx >= shnum:
        raise SystemExit("not a MIPS object")
    secs = [struct.unpack_from("<10I", obj, shoff + 40 * i) for i in range(shnum)]
    stro = secs[shstrndx][4]

    def name(s):
        end = obj.index(b"\0", stro + s[0])
        return obj[stro + s[0]:end].decode()
    text = None
    for s in secs:
        n = name(s)
        if n in (".rel.text", ".rela.text") and s[5]:
            raise SystemExit("the program has relocations: keep it position-independent")
        if n == ".text":
            if s[4] + s[5] > len(obj):
                raise SystemExit("bad .text")
            text = obj[s[4]:s[4] + s[5]]
    if not text:
        raise SystemExit("no .text")
    return text, flags


def mkelf(obj_path: str, out_path: str) -> None:
    text, flags = text_of(Path(obj_path).read_bytes())
    off = 0x100
    data = bytearray(off + len(text))
    data[:7] = b"\x7fELF\x01\x01\x01"
    struct.pack_into("<HHIIIIIHHHHHH", data, 16, 2, 8, 1, LOAD, 52, 0, flags, 52, 32, 1, 40, 0, 0)
    struct.pack_into("<8I", data, 52, 1, off, LOAD, LOAD, len(text), len(text), 5, 16)
    data[off:] = text
    Path(out_path).write_bytes(bytes(data))


def gen(recomp: str, elf: str, out: str) -> None:
    d = Path(out)
    d.mkdir(parents=True, exist_ok=True)
    for f in d.glob("*.cpp"):
        f.unlink()
    r = subprocess.run([recomp, elf, "--out", str(d)], capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(f"eerecomp failed:\n{r.stdout}{r.stderr}")
    units = sorted(f.name for f in d.glob("*.cpp"))
    if not units:
        raise SystemExit("eerecomp wrote no units")
    (d / "smoke_units.cpp").write_text("".join(f'#include "{u}"\n' for u in units))


def check(runner: str, elf: str, emulator: str | None) -> int:
    cmd = ([emulator] if emulator else []) + [runner, elf, "--frames", "120"]
    env = {"PS2_PEEK": "200000,20", "PATH": "/usr/bin:/bin"}
    r = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=300)
    out = r.stdout + r.stderr
    words = []
    for m in re.finditer(r"^\[peek\] ([0-9A-F]{8}):((?: [0-9A-F]{8})+)$", out, re.M):
        words += [int(w, 16) for w in m.group(2).split()]
    ok = True
    if "[ee] halted: Exit" not in out:
        print("the program did not reach Exit")
        ok = False
    if words != EXPECTED:
        print("words at 0x00200000: " + " ".join("%08X" % w for w in words))
        print("expected:            " + " ".join("%08X" % w for w in EXPECTED))
        ok = False
    if not ok:
        print("runner output (tail):\n" + "\n".join(out.splitlines()[-30:]))
        return 1
    print("smoke program ran to Exit with the expected memory")
    return 0


def main(argv: list[str]) -> int:
    if len(argv) >= 3 and argv[0] == "mkelf":
        mkelf(argv[1], argv[2])
        return 0
    if len(argv) >= 4 and argv[0] == "gen":
        gen(argv[1], argv[2], argv[3])
        return 0
    if len(argv) >= 3 and argv[0] == "check":
        emu = argv[argv.index("--emulator") + 1] if "--emulator" in argv else None
        return check(argv[1], argv[2], emu)
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
