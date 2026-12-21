#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A big recompiled title's cold code in MEM2 (the Wii): the plan before the link, the split after it.

MEM1 holds 24 MB, and a recompiled title's DOL fills it: Midnight Club 3's 15.8 MB of recompiled code left
3.8 MB of MEM1 after its image, below what the runtime's start needs (wl_mem's 4 MB floor and its heaps), and
it stopped at wl_mem_init. The title's code units past a budget are linked into MEM2 instead (at its bottom,
0x90002000, inside the first 16 MB the SDK lets code run from: OS guide 3.5), and read from a file at boot
(wl/platform's wl_platform_mem2_code_load). The hot unit (tu/recomp_tu_hot.c), the dispatch and stub units,
and every unit holding a function of the hot layout (WL_XBOX_HOT_LAYOUT) stay in MEM1; the numbered units
move from the last one down until the recompiled code left in MEM1 fits the budget.

    plan   (the link's PRE_LINK step) reads the code units' objects and writes the linker script's fragment
           (xbox/cmake/XboxTitle.cmake INCLUDEs it before .init): nothing when the code fits the budget, else
           the output section .wl_mem2 with the moved units' .text and the MEM2 arena's new start.
    split  (POST_BUILD) makes the DOL: elf2dol on the ELF without .wl_mem2, the code's CRC-32 written into
           the DOL's wl_mem2_code_stamp, and <title>.mem2 (a 32-byte header: "WLM2", 1, the address, the size,
           the CRC, all big-endian; then the code). Without .wl_mem2: elf2dol alone, as ogc_create_dol.
           Either way one line names the layout: where MEM1's image ends and what is left of it.

    xbox_mem2_code.py plan --out mem2_code.ld --budget-mb 12 --name mc3dub [--hot-layout F] <objects>...
    xbox_mem2_code.py split --elf mc3dub.elf --dol mc3dub.dol --mem2 mc3dub.mem2 --elf2dol elf2dol \\
        --objcopy powerpc-eabi-objcopy --name mc3dub
"""
import argparse
import os
import re
import struct
import subprocess
import sys
import zlib

MEM2_CODE_BASE = 0x90002000  # (rvl.ld's __Arena2Lo: libogc's MEM2 arena starts there)
MEM2_CODE_LIMIT = 0x91000000  # the SDK's OSEnableCodeExecOnMEM2Lo16MB
MEM1_END = 0x81800000
MAGIC = 0x574C4D32  # "WLM2"
UNIT = re.compile(r"recomp_tu_(\d+)(\.c)?\.(obj|o)$")
FUNC = re.compile(r"^[A-Za-z_.$][A-Za-z0-9_.$]*$")


class Elf:
    """The section headers and symbols of a 32-bit big-endian ELF (an object or the linked program)."""

    def __init__(self, path):
        with open(path, "rb") as f:
            self.data = f.read()
        d = self.data
        if len(d) < 52 or d[:4] != b"\x7fELF" or d[4] != 1 or d[5] != 2:
            raise ValueError(f"{path}: not a 32-bit big-endian ELF")
        shoff, = struct.unpack_from(">I", d, 32)
        shentsize, shnum, shstrndx = struct.unpack_from(">HHH", d, 46)
        if shentsize < 40 or shoff + shnum * shentsize > len(d) or shstrndx >= shnum:
            raise ValueError(f"{path}: section headers out of the file")
        self.sections = []
        for i in range(shnum):
            name, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack_from(
                ">10I", d, shoff + i * shentsize)
            self.sections.append({"name_off": name, "type": typ, "flags": flags, "addr": addr, "off": off,
                                  "size": size, "link": link, "entsize": entsize})
        strtab = self.sections[shstrndx]
        for s in self.sections:
            s["name"] = self._str(strtab, s["name_off"])

    def _str(self, tab, off):
        start = tab["off"] + off
        if off >= tab["size"] or start >= len(self.data):
            return ""
        end = self.data.find(b"\0", start, tab["off"] + tab["size"])
        return self.data[start:end if end >= 0 else start].decode("latin-1")

    def section(self, name):
        for s in self.sections:
            if s["name"] == name:
                return s
        return None

    def bytes_of(self, s):
        if s["type"] == 8:  # SHT_NOBITS
            return b""
        if s["off"] + s["size"] > len(self.data):
            raise ValueError(f"section {s['name']} out of the file")
        return self.data[s["off"]:s["off"] + s["size"]]

    def symbol(self, wanted):
        for s in self.sections:
            if s["type"] != 2 or s["entsize"] < 16 or s["link"] >= len(self.sections):
                continue
            names = self.sections[s["link"]]
            for i in range(s["size"] // 16):
                at = s["off"] + i * 16
                if at + 16 > len(self.data):
                    break
                name, value, size, info, other, shndx = struct.unpack_from(">IIIBBH", self.data, at)
                if self._str(names, name) == wanted:
                    return value, size
        return None


def text_bytes(obj):
    """An object's code: its .text and .text.* sections, as the link places them (each aligned)."""
    total = 0
    for s in Elf(obj).sections:
        if s["name"] == ".text" or s["name"].startswith(".text."):
            total += s["size"]
    return total


def text_names(obj):
    return {s["name"][6:] for s in Elf(obj).sections if s["name"].startswith(".text.")}


def hot_names(path):
    names = set()
    if not path:
        return names
    with open(path, encoding="utf-8") as f:
        for line in f:
            for w in line.split("#", 1)[0].split():
                if FUNC.match(w):
                    names.add(w)
    return names


def write_if_changed(path, text):
    try:
        with open(path, encoding="utf-8") as f:
            if f.read() == text:
                return
    except FileNotFoundError:
        pass
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def cmd_plan(a):
    budget = int(float(a.budget_mb) * 1024 * 1024)
    units, other = [], 0
    for obj in a.objects:
        m = UNIT.search(os.path.basename(obj))
        n = text_bytes(obj)
        if m:
            units.append((int(m.group(1)), obj, n))
        else:
            other += n
    units.sort()
    total = other + sum(n for _, _, n in units)
    hot = hot_names(a.hot_layout)
    moved, left = [], total
    if budget > 0 and total > budget:
        for index, obj, n in reversed(units):
            if left <= budget:
                break
            if n == 0 or (hot and hot & text_names(obj)):
                continue
            moved.append((index, obj, n))
            left -= n
    moved.sort()
    kb = lambda v: (v + 1023) // 1024
    if not moved:
        why = "off: WL_XBOX_MEM1_RECOMP_MB 0" if budget <= 0 else f"within the budget of {kb(budget)} KB"
        text = f"/* xbox_mem2_code.py: {a.name}'s recompiled code, {kb(total)} KB, all in MEM1 ({why}) */\n"
        print(f"{a.name}: recompiled code {kb(total)} KB, all in MEM1 ({why})")
    else:
        rules = "".join(f"\t\t*/{os.path.basename(obj)}(.text .text.*)\n" for _, obj, _ in moved)
        text = (f"/* xbox_mem2_code.py: {len(moved)} of {a.name}'s {len(units)} code units in MEM2 "
                f"({kb(total - left)} KB; {kb(left)} KB left in MEM1, the budget {kb(budget)} KB) */\n"
                "\t__wl_mem1_dot = .;\n"
                f"\t.wl_mem2 0x{MEM2_CODE_BASE:08x} : {{\n"
                "\t\t__wl_mem2_code_start = .;\n"
                f"{rules}"
                "\t\t. = ALIGN(32);\n"
                "\t\t__wl_mem2_code_end = .;\n"
                "\t} :mem2\n"
                "\t__Arena2Lo = __wl_mem2_code_end;\n"
                f"\tASSERT(__wl_mem2_code_end <= 0x{MEM2_CODE_LIMIT:08x}, \"MEM2's code is past the 16 MB the SDK lets "
                "code run from: keep more in MEM1 (raise WL_XBOX_MEM1_RECOMP_MB)\")\n"
                "\t. = __wl_mem1_dot;\n")
        print(f"{a.name}: recompiled code {kb(total)} KB over the MEM1 budget of {kb(budget)} KB: units "
              f"{', '.join(str(i) for i, _, _ in moved)} ({kb(total - left)} KB) linked into MEM2 at "
              f"0x{MEM2_CODE_BASE:08x}, {kb(left)} KB left in MEM1")
    write_if_changed(a.out, text)
    return 0


def dol_layout(path):
    with open(path, "rb") as f:
        h = f.read(0x100)
    if len(h) < 0x100:
        raise ValueError(f"{path}: not a DOL")
    offs = struct.unpack_from(">18I", h, 0)
    addrs = struct.unpack_from(">18I", h, 72)
    sizes = struct.unpack_from(">18I", h, 144)
    bss, bss_size = struct.unpack_from(">II", h, 216)
    secs = [(o, a, s) for o, a, s in zip(offs, addrs, sizes) if s]
    return secs, bss, bss_size


def cmd_split(a):
    elf = Elf(a.elf)
    code = elf.section(".wl_mem2")
    if code is not None and code["size"] == 0:
        code = None
    src = a.elf
    tmp = a.dol + ".elf.tmp"
    if code is not None:
        subprocess.run([a.objcopy, "-R", ".wl_mem2", a.elf, tmp], check=True)
        src = tmp
    try:
        subprocess.run([a.elf2dol, src, a.dol], check=True, stdout=subprocess.DEVNULL)
    finally:
        if src == tmp and os.path.exists(tmp):
            os.remove(tmp)
    secs, bss, bss_size = dol_layout(a.dol)
    end = max([a_ + s for _, a_, s in secs] + [bss + bss_size])
    for _, addr, size in secs:
        if addr < 0x80000000 or addr + size > MEM1_END:
            raise SystemExit(f"{a.dol}: a section at 0x{addr:08x}+{size} outside MEM1")
    free_kb = (MEM1_END - end) // 1024 if end < MEM1_END else 0
    if code is None:
        if os.path.exists(a.mem2):
            os.remove(a.mem2)  # (an earlier build's: it belongs to no DOL now)
        print(f"{a.name}: MEM1's image ends at 0x{end:08x}, {free_kb} KB of MEM1 after it; no code in MEM2")
        return 0
    data = elf.bytes_of(code)
    if code["addr"] != MEM2_CODE_BASE or code["addr"] + len(data) > MEM2_CODE_LIMIT or len(data) % 32:
        raise SystemExit(f"{a.elf}: .wl_mem2 at 0x{code['addr']:08x}+{len(data)} is not the plan's")
    crc = zlib.crc32(data) & 0xFFFFFFFF
    stamp = elf.symbol("wl_mem2_code_stamp")
    if stamp is None:
        raise SystemExit(f"{a.elf}: no wl_mem2_code_stamp (wl/platform/wii/mem_wii.c) to write the CRC into")
    at = None
    for off, addr, size in secs:
        if addr <= stamp[0] and stamp[0] + 8 <= addr + size:
            at = off + stamp[0] - addr
    with open(a.dol, "r+b") as f:
        if at is None:
            raise SystemExit(f"{a.dol}: wl_mem2_code_stamp (0x{stamp[0]:08x}) is in no section")
        f.seek(at)
        magic, _ = struct.unpack(">II", f.read(8))
        if magic != MAGIC:
            raise SystemExit(f"{a.dol}: wl_mem2_code_stamp at 0x{stamp[0]:08x} does not hold the magic")
        f.seek(at + 4)
        f.write(struct.pack(">I", crc))
    with open(a.mem2, "wb") as f:
        f.write(struct.pack(">8I", MAGIC, 1, code["addr"], len(data), crc, 0, 0, 0))
        f.write(data)
    print(f"{a.name}: MEM1's image ends at 0x{end:08x}, {free_kb} KB of MEM1 after it; code in MEM2 "
          f"0x{code['addr']:08x}-0x{code['addr'] + len(data):08x} ({len(data) // 1024} KB, CRC {crc:08x}) in "
          f"{os.path.basename(a.mem2)}: stage it beside the DOL as <dol name>.mem2 or in the title folder as boot.mem2")
    return 0


def main(argv):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    pl = sub.add_parser("plan")
    pl.add_argument("--out", required=True)
    pl.add_argument("--budget-mb", required=True, help="recompiled code kept in MEM1 (0: all of it, the switch off)")
    pl.add_argument("--name", default="title")
    pl.add_argument("--hot-layout", default="")
    pl.add_argument("objects", nargs="*")
    sp = sub.add_parser("split")
    for k in ("elf", "dol", "mem2", "elf2dol", "objcopy"):
        sp.add_argument("--" + k, required=True)
    sp.add_argument("--name", default="title")
    a = p.parse_args(argv)
    return cmd_plan(a) if a.cmd == "plan" else cmd_split(a)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
