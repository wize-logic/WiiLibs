#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""xbox/d3d8/tools/xdk_d3d8.py on synthetic inputs: two XDK versions (a COFF archive and a D3D8Types.h each,
built here), their tables (names), their signatures (sigs) and a synthetic XBE matched against them (match):
the version chosen from the XBE's library table, an exact and a fuzzy placement, a copy in game code not
taken, a function a QFE rewrote placed by the data it references, the globals from the relocations, and glue the recompiler's --exclude-manual scan reads as wrappers.
No XDK or game bytes: every byte is made up here."""

import json
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
D3D8 = HERE.parent.parent
TOOL = D3D8 / "tools" / "xdk_d3d8.py"
RECOMP = D3D8.parent / "recomp"

DIR32, REL32 = 0x06, 0x14


def made_up(seed, n):
    """n bytes from a small LCG: no real code, unlikely to repeat elsewhere."""
    out, x = bytearray(), seed * 2654435761 & 0xFFFFFFFF
    for _ in range(n):
        x = (x * 1103515245 + 12345) & 0xFFFFFFFF
        out.append((x >> 16) & 0xFF)
    return out


def coff(sections, symbols):
    """A COFF i386 object. sections: [(name, flags, data, [(off, sym index, type)])];
    symbols: [(name, value, section number, type, class)]."""
    strtab = bytearray(b"\0\0\0\0")
    symtab = bytearray()
    for name, value, sec, typ, cls in symbols:
        nb = name.encode()
        if len(nb) <= 8:
            raw = nb.ljust(8, b"\0")
        else:
            raw = struct.pack("<II", 0, len(strtab))
            strtab += nb + b"\0"
        symtab += raw + struct.pack("<IhHBB", value, sec, typ, cls, 0)
    struct.pack_into("<I", strtab, 0, len(strtab))
    hdr_end = 20 + 40 * len(sections)
    body, heads, pos = bytearray(), bytearray(), hdr_end
    for name, flags, data, relocs in sections:
        dptr = pos + len(body)
        body += data
        rptr = pos + len(body)
        for off, si, typ in relocs:
            body += struct.pack("<IIH", off, si, typ)
        heads += name.encode().ljust(8, b"\0") + struct.pack(
            "<IIIIIIHHI", 0, 0, len(data), dptr, rptr if relocs else 0, 0, len(relocs), 0, flags)
    symptr = hdr_end + len(body)
    head = struct.pack("<HHIIIHH", 0x14C, len(sections), 0, symptr, len(symbols), 0, 0)
    return head + heads + body + symtab + strtab


def archive(members):
    out = bytearray(b"!<arch>\n")
    longnames = bytearray()
    entries = []
    for name, data in members:
        if len(name) > 15:
            entries.append((f"/{len(longnames)}", data))
            longnames += name.encode() + b"/\n"
        else:
            entries.append((name + "/", data))
    allm = [("/", b"\0\0\0\0")] + ([("//", bytes(longnames))] if longnames else []) + entries
    for name, data in allm:
        out += name.encode().ljust(16) + b"0".ljust(12) + b"0".ljust(6) + b"0".ljust(6) + b"644".ljust(8)
        out += str(len(data)).encode().ljust(10) + b"`\n" + data
        if len(data) & 1:
            out += b"\n"
    return bytes(out)


CODE = 0x60000020
RDATA = 0x40000040
FUNC, EXT, STATIC = 0x20, 2, 3


def library(seed):
    """d3d8.lib's stand-in: SetTexture (calls Simple, writes D3D__RenderState+0x1C), Simple (reads the device
    pointer), Clear (long, for the fuzzy pass), a private helper, a 1-byte stub, the encode table, GetLevelDesc, a
    5-byte jump thunk to SetTexture (too short for the placing passes: placed as a thunk) and
    MultiSampleType (writes D3D__RenderState+0x218: the XBE holds it rewritten, as 3925's QFE rewrote 3911's)."""
    st = made_up(seed + 1, 48)
    st[8:12] = struct.pack("<I", 0x1C)       # DIR32 _D3D__RenderState + 0x1C
    st[20:24] = struct.pack("<I", 0)         # REL32 @D3DDevice_SetRenderState_Simple@8
    st[30:34] = struct.pack("<I", 0)         # DIR32 _D3D__TextureState
    simple = made_up(seed + 2, 32)
    simple[4:8] = struct.pack("<I", 0)       # DIR32 g_pDevice
    clear = made_up(seed + 3, 96)
    helper = made_up(seed + 4, 40)
    msaa = made_up(seed + 5, 16)
    msaa[6:10] = struct.pack("<I", 0x218)    # DIR32 _D3D__RenderState + 0x218
    objs = [
        ("obj\\i386\\settex.obj", coff(
            [(".text", CODE, bytes(st), [(8, 1, DIR32), (20, 2, REL32), (30, 3, DIR32)])],
            [("_D3DDevice_SetTexture@8", 0, 1, FUNC, EXT), ("_D3D__RenderState", 0, 0, 0, EXT),
             ("@D3DDevice_SetRenderState_Simple@8", 0, 0, FUNC, EXT), ("_D3D__TextureState", 0, 0, 0, EXT)])),
        ("obj\\i386\\state.obj", coff(
            [(".text", CODE, bytes(simple), [(4, 1, DIR32)]),
             (".rdata", RDATA, struct.pack("<5I", 0x40260, 0x40264, 0x40354, 0x4030C, 0), [])],
            [("@D3DDevice_SetRenderState_Simple@8", 0, 1, FUNC, EXT),
             ("?g_pDevice@D3D@@3PAVCDevice@1@A", 0, 0, 0, EXT),
             ("_D3DSIMPLERENDERSTATEENCODE", 0, 2, 0, EXT)])),
        ("clear.obj", coff(
            [(".text", CODE, bytes(clear), []), (".text", CODE, bytes(helper), []), (".text", CODE, b"\xC3", [])],
            [("_D3DDevice_Clear@24", 0, 1, FUNC, EXT), ("?Helper@D3D@@YGXXZ", 0, 2, FUNC, STATIC),
             ("_D3DDevice_BlockUntilIdle@0", 0, 3, FUNC, EXT)])),
        ("obj\\i386\\thunk.obj", coff(
            [(".text", CODE, b"\xE9\0\0\0\0", [(1, 1, REL32)])],
            [("_D3DTexture_GetLevelDesc@12", 0, 1, FUNC, EXT), ("_D3DDevice_SetTexture@8", 0, 0, FUNC, EXT)])),
        ("obj\\i386\\msaa.obj", coff(
            [(".text", CODE, bytes(msaa), [(6, 1, DIR32)])],
            [("_D3DDevice_SetRenderState_MultiSampleType@4", 0, 1, FUNC, EXT), ("_D3D__RenderState", 0, 0, 0, EXT)])),
    ]
    return archive(objs), {"settex": bytes(st), "simple": bytes(simple), "clear": bytes(clear),
                           "helper": bytes(helper)}


TYPES = """\
typedef enum _D3DRENDERSTATETYPE {
    D3DRS_PS_MIN                    = 0,
    D3DRS_PSALPHAINPUTS0            = 0,
    D3DRS_PSALPHAINPUTS1            = 1,
    D3DRS_PS_MAX                    = 2,
    D3DRS_ZFUNC                     = 2,
    D3DRS_FOGENABLE                 = %d,
    D3DRS_SIMPLE_MAX                = 5,
    D3DRS_POINTSIZE_MAX             = 5,
    D3DRS_DEFERRED_MAX              = 6,
    D3DRS_DONOTCULLUNCOMPRESSED     = 6,
    D3DRS_MAX                       = 7,
    D3DRS_FORCE_DWORD               = 0x7fffffff,
} D3DRENDERSTATETYPE;
typedef enum _D3DTEXTURESTAGESTATETYPE {
    D3DTSS_ADDRESSU              = 0,
    D3DTSS_COLOROP               = 1,
    D3DTSS_DEFERRED_MAX          = 2,
    D3DTSS_MAX                   = 4,
} D3DTEXTURESTAGESTATETYPE;
"""


def xbe(lib_code, d3d8_build, qfe):
    """An XBE: .text (game code holding a copy of Simple), D3D (SetTexture, Simple, Clear with one byte
    changed, the helper, the GetLevelDesc thunk, MultiSampleType rewritten and called from the game), the D3D8 entry of the library version table."""
    base = 0x10000
    text_va, d3d_va = 0x11000, 0x20000
    rs_va, ts_va, dev_va = 0x30000, 0x30200, 0x30400
    game = made_up(99, 0x200)
    game[0x80:0x80 + 32] = lib_code["simple"]
    d3d = bytearray(made_up(77, 0x200))
    st, simple, clear = bytearray(lib_code["settex"]), bytearray(lib_code["simple"]), bytearray(lib_code["clear"])
    st_va, simple_va, clear_va, helper_va = d3d_va, d3d_va + 0x40, d3d_va + 0x80, d3d_va + 0x100
    struct.pack_into("<I", st, 8, rs_va + 0x1C)
    struct.pack_into("<i", st, 20, simple_va - (st_va + 20 + 4))
    struct.pack_into("<I", st, 30, ts_va)
    struct.pack_into("<I", simple, 4, dev_va)
    clear[50] ^= 0x5A  # a QFE's struct offset
    d3d[0x00:0x30] = st
    d3d[0x40:0x60] = simple
    d3d[0x80:0xE0] = clear
    d3d[0x100:0x128] = lib_code["helper"]
    thunk_va = d3d_va + 0x140
    d3d[0x140:0x145] = b"\xE9" + struct.pack("<i", st_va - (thunk_va + 5))
    # (MultiSampleType as a QFE wrote it anew: mov eax,[device]; mov ecx,[esp+4]; mov [RS+0x218],ecx; ret 4)
    msaa_va = d3d_va + 0x180
    d3d[0x180:0x192] = (b"\xA1" + struct.pack("<I", dev_va) + b"\x8B\x4C\x24\x04\x89\x0D"
                        + struct.pack("<I", rs_va + 0x218) + b"\xC2\x04\x00")
    game[0x100] = 0xE8  # the game's call to it
    struct.pack_into("<i", game, 0x101, msaa_va - (text_va + 0x100 + 5))
    struct.pack_into("<I", game, 0x84, dev_va)
    hdr = bytearray(0x1000)
    hdr[0:4] = b"XBEH"
    struct.pack_into("<II", hdr, 0x104, base, 0x1000)
    struct.pack_into("<II", hdr, 0x11C, 2, base + 0x200)
    struct.pack_into("<II", hdr, 0x160, 2, base + 0x380)
    for i, (va, data, raw, name_off, flags) in enumerate(((text_va, game, 0x1000, 0x300, 6),
                                                         (d3d_va, d3d, 0x1200, 0x310, 6))):
        struct.pack_into("<IIIIII", hdr, 0x200 + i * 56, flags, va, len(data), raw, len(data), base + name_off)
    hdr[0x300:0x306] = b".text\0"
    hdr[0x310:0x314] = b"D3D\0"
    hdr[0x380:0x388] = b"XAPILIB\0"
    struct.pack_into("<HHHH", hdr, 0x388, 1, 0, d3d8_build, 0)
    hdr[0x390:0x398] = b"D3D8\0\0\0\0"
    struct.pack_into("<HHHH", hdr, 0x398, 1, 0, d3d8_build, qfe | 0x4000)
    return bytes(hdr) + bytes(game) + bytes(d3d), {"settex": st_va, "simple": simple_va, "clear": clear_va,
                                                    "rs": rs_va, "ts": ts_va, "dev": dev_va, "thunk": thunk_va, "msaa": msaa_va}


def run(*args):
    r = subprocess.run([sys.executable, "-I", str(TOOL)] + [str(a) for a in args], capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"FAIL: {args[0]}: {r.stdout}{r.stderr}")
    return r.stdout


def check(cond, what):
    if not cond:
        sys.exit("FAIL: " + what)


def main():
    with tempfile.TemporaryDirectory() as td:
        t = Path(td)
        xdks, codes = {}, {}
        for build, seed, fog in ((4000, 10, 3), (4100, 20, 4)):
            d = t / f"xdk{build}"
            (d / "LIB").mkdir(parents=True)
            (d / "include").mkdir()
            lib, codes[build] = library(seed)
            (d / "LIB" / "d3d8.lib").write_bytes(lib)
            (d / "include" / "D3D8Types.h").write_text(TYPES % fog)
            xdks[str(build)] = str(d)
        (t / "xdks.json").write_text(json.dumps(xdks))

        # names: the tables, the same files on a rerun
        out = t / "gen"
        run("names", "--xdks", t / "xdks.json", "--out", out)
        check("0 of 7 files changed" in run("names", "--xdks", t / "xdks.json", "--out", out), "names is not stable")
        h = (out / "xdk_names.h").read_text()
        for n in ("WL_D3D8_FN_D3DDevice_BlockUntilIdle,", "WL_D3D8_FN_D3DDevice_SetTexture,",
                  "WL_D3D8_RS_PSALPHAINPUTS0,\n    WL_D3D8_RS_PS_MIN,", "WL_D3D8_TSS_ADDRESSU,"):
            check(n in h, f"xdk_names.h lacks {n!r}")
        check("Helper" not in h and "POINTSIZE_MAX" not in h and "FORCE" not in h, "a name that is not public")
        c = (out / "xdk" / "xdk_4000.c").read_text()
        check("{WL_D3D8_FN_D3DDevice_SetRenderState_Simple, WL_D3D8_FASTCALL, 8}" in c, "Simple's convention")
        check("{WL_D3D8_FN_D3DDevice_Clear, WL_D3D8_STDCALL, 24}" in c, "Clear's convention")
        check("WL_D3D8_RS_PSALPHAINPUTS0, // 0" in c and "WL_D3D8_RS_FOGENABLE, // 3" in c, "4000's states")
        check("WL_D3D8_XDK_NO_NAME, // 5" in c, "the hole of POINTSIZE_MAX")
        check("0x00040260u, 0x00040264u, 0x00040354u, 0x0004030Cu, // 0" in c, "the encode table")
        check(".rs_simple_max = 5," in c and ".tss_deferred_max = 2," in c, "the ranges")
        check("WL_D3D8_RS_FOGENABLE, // 4" in (out / "xdk" / "xdk_4100.c").read_text(), "4100's FOGENABLE")
        check("&wl_d3d8_xdk_4000,\n    &wl_d3d8_xdk_4100," in (out / "xdk" / "xdk_tables.c").read_text(), "the list")

        # sigs
        sig = t / "sigdb"
        run("sigs", "--xdks", t / "xdks.json", "--out", sig)
        db = json.loads((sig / "d3d8_4000.json").read_text())
        st = [f for f in db["funcs"] if [0, "_D3DDevice_SetTexture@8"] in f["names"]][0]
        check(sorted(r[2] for r in st["relocs"]) == ["@D3DDevice_SetRenderState_Simple@8", "_D3D__RenderState",
                                                      "_D3D__TextureState"], "SetTexture's relocations")
        check([8, DIR32, "_D3D__RenderState", 0x1C] in st["relocs"], "the addend")

        # match: D3D8 4050 chooses 4000's signatures
        image, va = xbe(codes[4000], 4050, 3)
        (t / "default.xbe").write_bytes(image)
        res = t / "bind"
        log = run("match", t / "default.xbe", "--sigs", sig, "--out", res)
        m = json.loads((res / "d3d8_map.json").read_text())
        check(m["signatures"] == 4000 and m["d3d8"]["build"] == 4050 and m["d3d8"]["qfe"] == 3, "the version: " + log)
        pub = m["public"]
        check(pub.get(f"0x{va['settex']:08X}") == ["D3DDevice_SetTexture"], f"SetTexture: {pub}")
        check(pub.get(f"0x{va['simple']:08X}") == ["D3DDevice_SetRenderState_Simple"], f"Simple: {pub}")
        check(pub.get(f"0x{va['clear']:08X}") == ["D3DDevice_Clear"], f"Clear (fuzzy): {pub}")
        check(pub.get(f"0x{va['thunk']:08X}") == ["D3DTexture_GetLevelDesc"], f"the thunk: {pub}\n{log}")
        check(pub.get(f"0x{va['msaa']:08X}") == ["D3DDevice_SetRenderState_MultiSampleType"],
              f"MultiSampleType (by the data it references, one version tried): {pub}\n{log}")
        check(len(pub) == 5, f"only five public functions: {pub}")
        fz = [f for f in m["functions"] if "_D3DDevice_Clear@24" in f["names"]][0]
        check(fz["match"] == "fuzzy" and fz["diffs"] == 1, "Clear is fuzzy by one byte")
        check(any("?Helper@D3D@@YGXXZ" in f["names"] for f in m["functions"]), "the helper is placed")
        g = m["globals"]
        check(g["render_state"]["va"] == f"0x{va['rs']:08X}", f"D3D__RenderState: {g}")
        check(g["texture_state"]["va"] == f"0x{va['ts']:08X}", "D3D__TextureState")
        check(g["device"]["va"] == f"0x{va['dev']:08X}", "the device pointer")
        check("dirty_flags" not in g, "no D3D__DirtyFlags in this library")
        bind = (res / "d3d8_bind.c").read_text()
        check("const WlD3d8Binding wl_d3d8_binding = {4050u, 0x%08Xu, 0x%08Xu, 0x00000000u, 0x%08Xu, 0x00000000u, "
              "4000u, 0u, 0u};"
              % (va["rs"], va["ts"], va["dev"]) in bind, "the binding")
        check("uint32_t wl_d3d8_state_block_dirty_va = 0x00000000u;" in bind, "no D3D__StateBlockDirty in this library")
        check(f"void sub_{va['clear']:08X}(void) {{ wl_d3d8_guest_call(WL_D3D8_FN_D3DDevice_Clear, "
              f"sub_{va['clear']:08X}_gen); }}" in bind, "Clear's glue")
        frag = json.loads((res / "d3d8_recomp.json").read_text())
        check(frag["recomp_args"][0] == "--exclude-manual" and len(frag["seed_functions"]) == 5, "the fragment")
        check(sorted(json.loads((res / "d3d8_manual.json").read_text())) == sorted(
            f"0x{va[k]:08X}" for k in ("settex", "simple", "clear", "thunk", "msaa")), "the manual functions")
        # the recompiler reads the glue as five wrappers (it keeps their bodies as sub_X_gen)
        sys.path.insert(0, str(RECOMP))
        from tools.recomp.manual_scan import scan
        skip, wrap, _ref = scan(str(res / "d3d8_bind.c"))
        want = {va[k] for k in ("settex", "simple", "clear", "thunk", "msaa")}
        check(wrap == want and want <= skip, f"manual_scan: skip {skip} wrap {wrap}")

        # a forced version that does not fit matches nothing public
        log = run("match", t / "default.xbe", "--sigs", sig, "--out", t / "bind2", "--version", 4100)
        check(json.loads((t / "bind2" / "d3d8_map.json").read_text())["public"] == {}, "4100 should not match")
    print("ok")


if __name__ == "__main__":
    main()
