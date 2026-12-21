#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""xbox/tools/xdk_xapi.py's match on synthetic inputs: a signature file of two made-up functions named as XAPI's
SwitchToFiber and DeleteFiber (relocations to _tls_index, XapiCurrentFiber and the kernel's MmDeleteKernelStack) and an
XBE that holds SwitchToFiber once and DeleteFiber twice, one copy calling another kernel function: the binding has the
one SwitchToFiber, the DeleteFiber whose import is ordinal 170, the TLS values read under the relocations, and the
manual list naming both. No XDK or game bytes: every byte is made up here."""

import json
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
TOOL = HERE.parent.parent / "tools" / "xdk_xapi.py"
DIR32, SECREL = 0x06, 0x0B


def made_up(seed, n):
    out, x = bytearray(), seed * 2654435761 & 0xFFFFFFFF
    for _ in range(n):
        x = (x * 1103515245 + 12345) & 0xFFFFFFFF
        out.append((x >> 16) & 0xFF)
    return out


def sig(name, code, relocs):
    return {"obj": "fiber.obj", "sec": 1, "names": [[0, name]], "code": bytes(code).hex(),
            "relocs": [[off, typ, sym, 0] for off, typ, sym in relocs]}


def main():
    switch = made_up(1, 48)
    delete = made_up(2, 24)
    for off in (2, 33):
        switch[off:off + 4] = b"\0\0\0\0"
    delete[12:16] = b"\0\0\0\0"
    sigs = {"build": 3911, "lib": "made up", "funcs": [
        sig("_SwitchToFiber@4", switch, [(2, DIR32, "__tls_index"), (33, SECREL, "_XapiCurrentFiber")]),
        sig("_DeleteFiber@4", delete, [(12, DIR32, "__imp__MmDeleteKernelStack@8")]),
    ]}
    base, text_va, thunk_va = 0x10000, 0x11000, 0x12000
    text = bytearray(made_up(9, 0x200))
    sw = bytearray(switch)
    struct.pack_into("<I", sw, 2, 0x13000)   # _tls_index's VA
    struct.pack_into("<I", sw, 33, 0x24)     # XapiCurrentFiber's TLS offset
    text[0x10:0x10 + len(sw)] = sw
    good, bad = bytearray(delete), bytearray(delete)
    struct.pack_into("<I", good, 12, thunk_va + 4)  # ordinal 170
    struct.pack_into("<I", bad, 12, thunk_va)       # ordinal 169: another function's copy
    text[0x80:0x80 + len(bad)] = bad
    text[0x100:0x100 + len(good)] = good
    thunks = struct.pack("<III", 0x80000000 | 169, 0x80000000 | 170, 0)
    hdr = bytearray(0x1000)
    hdr[0:4] = b"XBEH"
    struct.pack_into("<II", hdr, 0x104, base, 0x1000)
    struct.pack_into("<II", hdr, 0x11C, 2, base + 0x200)
    struct.pack_into("<I", hdr, 0x158, thunk_va ^ 0x5B6D40B6)
    struct.pack_into("<II", hdr, 0x160, 1, base + 0x380)
    struct.pack_into("<IIIIII", hdr, 0x200, 6, text_va, len(text), 0x1000, len(text), base + 0x300)
    struct.pack_into("<IIIIII", hdr, 0x238, 0, thunk_va, len(thunks), 0x1400, len(thunks), base + 0x310)
    hdr[0x300:0x306] = b".text\0"
    hdr[0x310:0x317] = b".rdata\0"
    hdr[0x380:0x388] = b"XAPILIB\0"
    struct.pack_into("<HHHH", hdr, 0x388, 1, 0, 3911, 1)
    blob = bytearray(0x1600)
    blob[0:0x1000] = hdr
    blob[0x1000:0x1000 + len(text)] = text
    blob[0x1400:0x1400 + len(thunks)] = thunks
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "sigs").mkdir()
        (d / "sigs" / "xapi_3911.json").write_text(json.dumps(sigs))
        (d / "default.xbe").write_bytes(blob)
        r = subprocess.run([sys.executable, "-I", str(TOOL), "match", str(d / "default.xbe"), "--sigs",
                            str(d / "sigs"), "--out", str(d / "out")], capture_output=True, text=True)
        assert r.returncode == 0, r.stderr
        bind = (d / "out" / "xapi_bind.c").read_text()
        manual = json.loads((d / "out" / "xapi_manual.json").read_text())
        sw_va, del_va = text_va + 0x10, text_va + 0x100
        assert manual == {f"0x{sw_va:08X}": f"sub_{sw_va:08X}", f"0x{del_va:08X}": f"sub_{del_va:08X}"}, manual
        assert "{3911u, 0x00013000u, 0x24u, 0xFFFFFFFFu}" in bind, bind
        assert f"void sub_{sw_va:08X}(void) {{ wl_xapi_SwitchToFiber(&xapi); }}" in bind, bind
        assert f"void sub_{del_va:08X}(void) {{ wl_xapi_DeleteFiber(&xapi); }}" in bind, bind
        # no SwitchToFiber in the image: nothing bound, nothing written
        text[0x10:0x10 + len(sw)] = made_up(5, len(sw))
        blob[0x1000:0x1000 + len(text)] = text
        (d / "default.xbe").write_bytes(blob)
        r = subprocess.run([sys.executable, "-I", str(TOOL), "match", str(d / "default.xbe"), "--sigs",
                            str(d / "sigs"), "--out", str(d / "out")], capture_output=True, text=True)
        assert r.returncode == 0 and "nothing bound" in r.stdout, r.stdout + r.stderr
        assert not (d / "out" / "xapi_bind.c").exists()
    print("test_xdk_xapi: ok")


if __name__ == "__main__":
    main()
