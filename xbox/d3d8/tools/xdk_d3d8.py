#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""xbox/d3d8's tool: the XDK versions' Direct3D 8 tables, the library's signatures, a title's binding.

Standard library only; run it under `python3 -I`. Three commands:

    names --xdks XDKS.json [--out DIR]
        From the local XDKs (XDKS.json: {"3911": "<XDK dir holding lib/ and include/>", ...}, kept
        outside the repository) regenerates DIR/xdk_names.h (the union of the versions' names; its
        names must never change) and DIR/xdk/: xdk_<build>.c per version (xdk.h's WlD3d8Xdk: the public
        functions with their conventions and argument bytes, the render-state and texture-stage-state
        numbers mapped onto xdk_names.h, the state ranges, and the library's
        D3DSIMPLERENDERSTATEENCODE as the object that defines it holds it), xdk_tables.c (the list,
        wl_d3d8_xdk_for_build and the lookups), xdk_tables.h and xdk_names.c. Interface facts only
        (names, numbers, conventions): no code or text of an XDK. Rerunning gives identical files.
        DIR is xbox/d3d8 by default.

    sigs --xdks XDKS.json --out SIGDIR
        Per version, every code section of d3d8.lib with the bytes under relocations masked and the
        relocations' symbol names, as SIGDIR/d3d8_<build>.json (xdk-research/library-signatures.md's
        method). XDK bytes: never committed.

    match XBE --sigs SIGDIR --out OUTDIR [--version BUILD]
        Reads the XBE's library version table (D3D8's build and QFE), chooses the signatures (the
        newest version at or below the build; its neighbours too when few functions match), matches
        every code section exactly (relocations masked) and then fuzzily (at most 4 percent of the
        unmasked bytes differ: a QFE's struct offsets), keeps the public D3D8 functions, finds the
        globals (D3D__RenderState, D3D__TextureState, D3D__DirtyFlags, the device pointer, D3D__IndexData) from the
        matched functions' relocations, and writes OUTDIR/d3d8_map.json, d3d8_bind.c (the glue of
        xbox/d3d8/guest.h with the WlD3d8Binding), d3d8_manual.json and d3d8_recomp.json (the title
        config's manual_functions, recomp_args and seed_functions). A title's: never committed.

    match XBE ... [--ltcg OVERRIDES.json]   (a title that links D3D8LTCG)
        D3D8LTCG is Direct3D 8 as IL (every member of d3d8ltcg.lib is an anonymous LTCG object, no
        machine code), compiled with the title: its code is the title's own compiler output, partly
        inlined into the title, with conventions of the compiler's choosing. The exact pass still places
        a few functions and the globals. Then every function of the XBE's D3D section, and every
        function elsewhere that reaches it, is fingerprinted (instructions with registers abstracted;
        immediates, the device structure's offsets and the resolved globals and callees kept) and
        matched against d3d8.lib's of the same build, mutual best by sequence ratio, three rounds (each
        round's placements name the next round's callees). Each placement gets a confidence: high
        (ratio >= 0.85, or >= 0.7 with a margin of 0.2 over the second best), medium (>= 0.6, margin
        0.05), low (not bound). Each placed function's real convention is read from its code: the bytes
        its returns pop, and the registers it reads before writing that every call site sets (callees'
        inputs included, to a fixed point). A public function whose convention is the library's is bound
        as usual; one whose convention differs is bound only through OVERRIDES.json's "conv" (the
        source of each argument: a register, a stack word "s<k>", or a constant "=<n>"), and is listed
        otherwise. D3D internals the title's inlined code calls (MakeRequestedSpace, SetFence, ...) are
        bound to the glue's internal handlers (guest.h wl_d3d8_guest_internal). OVERRIDES.json (the
        title's, never committed) may also give "place": {"0x<va>": "<function>"} for what the
        fingerprints miss and "internal": {"0x<va>": "<handler>"}.
"""

import argparse
import json
import os
import re
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
D3D8_DIR = HERE.parent

# The public classes of the D3D8 API (the names that become WlD3d8Fn).
PUB = re.compile(r'^[_@](D3DDevice|Direct3D|D3DResource|D3DBaseTexture|D3DTexture|D3DCubeTexture|D3DVolumeTexture|'
                 r'D3DVertexBuffer|D3DIndexBuffer|D3DSurface|D3DVolume|D3DPalette|D3DPushBuffer|D3DFixup)_\w+')
DECOR = re.compile(r'^([_@])(\w+?)(?:@(\d+))?$')

# COFF (i386) relocation types and their masked widths.
REL_DIR32, REL_DIR32NB, REL_SECTION, REL_SECREL, REL_REL32 = 0x06, 0x07, 0x0A, 0x0B, 0x14
REL_WIDTH = {REL_DIR32: 4, REL_DIR32NB: 4, REL_SECTION: 2, REL_SECREL: 4, REL_REL32: 4, 0x0D: 1}
SCN_CNT_CODE = 0x20

# The globals a binding needs, by the names each version gives them.
GLOBALS = {
    "render_state": ["_D3D__RenderState"],
    "texture_state": ["_D3D__TextureState"],
    "dirty_flags": ["_D3D__DirtyFlags"],
    "device": ["_D3D__pDevice", "?g_pDevice@D3D@@3PAVCDevice@1@A"],
    "index_data": ["_D3D__IndexData"],
    "state_block_dirty": ["_D3D__StateBlockDirty"],  # (guest_sb.c)
}

FUZZY_MIN = 32       # bytes: shorter functions match only exactly
FUZZY_FRACTION = 0.04
EXACT_MIN = 8        # bytes of a section worth searching for
ANCHOR_MIN = 4       # its longest unmasked run
POOR_MATCH = 0.25    # below this share of its sections of 24 bytes or more, a version's neighbours are tried too

# LTCG: the D3D internals a title's inlined Direct3D calls, and what the glue does for each (guest.h
# WlD3d8Internal): MAKE_SPACE gives the push scratch (the inlined writes before it are read back first),
# FENCE a fence number, DESTROY frees a resource whose last reference the inlined Release dropped (the
# resource in the register the function reads), KEEP_EAX returns eax as it came (a push pointer), NOP
# nothing. Internals not listed run as the title's own code (PixelJar's, which read only the resource).
LTCG_INTERNALS = {
    "?MakeRequestedSpace@D3D@@YGPCKKK@Z": "MAKE_SPACE",
    "?SetFence@D3D@@YGKK@Z": "FENCE",
    "?DestroyResource@D3D@@YGXPAUD3DResource@@@Z": "DESTROY",
    "?CommonSetViewport@D3D@@YIPCKPAVCDevice@1@PCK@Z": "KEEP_EAX",
    "?LazySetState@D3D@@YGXXZ": "NOP",
    "?BlockOnTime@D3D@@YGXKK@Z": "NOP",
    "?BlockOnResource@D3D@@YGXPAUD3DResource@@@Z": "NOP",
    "?BlockOnNonSurfaceResource@D3D@@YGXPAUD3DResource@@@Z": "NOP",
    "?SetTileNoWait@D3D@@YGXKPBU_D3DTILE@@@Z": "NOP",
    "?DestroyTile@CMiniport@D3D@@QAEHKK@Z": "NOP",
    "?CommonSetPassthroughProgram@D3D@@YIXPAVCDevice@1@@Z": "NOP",
}
LTCG_REGS = ["eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"]  # x86's numbering (guest.h's map)
LTCG_DEVICE_BYTES = 0x2800  # the device structure inlined code reads (5849's CDevice: 0x24A0, its zero fill)


def fail(msg):
    sys.exit("xdk_d3d8: " + msg)


# ---------------------------------------------------------------------------------------------------
# COFF archives (d3d8.lib)

class CoffSection:
    __slots__ = ("index", "name", "flags", "data", "relocs", "symbols")


def _cstr(b):
    return b.split(b"\0", 1)[0].decode("latin-1")


def parse_coff(blob, member):
    """One COFF object: its sections (data, relocations) and symbols. None for an import object."""
    if len(blob) < 20:
        return None
    if blob[0:4] == b"\0\0\xff\xff":
        return None  # a short import object
    machine, nsec, _ts, symptr, nsym, opt, _ch = struct.unpack_from("<HHIIIHH", blob, 0)
    if machine != 0x14C:
        return None
    if symptr > len(blob) or nsym > (len(blob) - symptr) // 18 or 20 + opt + nsec * 40 > len(blob):
        fail(f"{member}: a COFF header out of its member")
    strtab = blob[symptr + nsym * 18:]

    def longname(off):
        if off >= len(strtab):
            fail(f"{member}: a name out of the string table")
        return _cstr(strtab[off:])

    syms = []
    i = 0
    while i < nsym:
        raw = blob[symptr + i * 18: symptr + i * 18 + 18]
        if raw[0:4] == b"\0\0\0\0":
            name = longname(struct.unpack_from("<I", raw, 4)[0])
        else:
            name = _cstr(raw[0:8])
        value, secno, typ, cls, naux = struct.unpack_from("<IhHBB", raw, 8)
        syms.append((name, value, secno, typ, cls))
        for _ in range(naux):
            syms.append(None)
        i += 1 + naux
    secs = []
    for s in range(nsec):
        h = 20 + opt + s * 40
        name = blob[h:h + 8]
        name = longname(int(_cstr(name)[1:])) if name[0:1] == b"/" else _cstr(name)
        _vs, _va, size, ptr, rptr, _lp, nrel, _nl, flags = struct.unpack_from("<IIIIIIHHI", blob, h + 8)
        sec = CoffSection()
        sec.index, sec.name, sec.flags = s + 1, name, flags
        if ptr and size:
            if ptr + size > len(blob):
                fail(f"{member}: section {name} out of its member")
            sec.data = blob[ptr:ptr + size]
        else:
            sec.data = b""
        if rptr + nrel * 10 > len(blob):
            fail(f"{member}: relocations out of the member")
        sec.relocs = []
        for r in range(nrel):
            off, si, typ = struct.unpack_from("<IIH", blob, rptr + r * 10)
            if si >= len(syms) or syms[si] is None:
                fail(f"{member}: a relocation's symbol out of the table")
            sec.relocs.append((off, typ, syms[si][0]))
        sec.symbols = []
        secs.append(sec)
    for sym in syms:
        if sym and 0 < sym[2] <= nsec:
            secs[sym[2] - 1].symbols.append(sym)
    return secs


def read_archive(path):
    """[(member name, [CoffSection])] of a COFF archive's objects."""
    blob = Path(path).read_bytes()
    if blob[:8] != b"!<arch>\n":
        fail(f"{path}: not an archive")
    pos, longnames, out = 8, b"", []
    while pos + 60 <= len(blob):
        hdr = blob[pos:pos + 60]
        if hdr[58:60] != b"`\n":
            fail(f"{path}: a bad member header at {pos}")
        name = hdr[0:16].decode("latin-1").rstrip()
        try:
            size = int(hdr[48:58].decode("latin-1").strip())
        except ValueError:
            fail(f"{path}: a bad member size at {pos}")
        data = blob[pos + 60: pos + 60 + size]
        if len(data) != size:
            fail(f"{path}: a member out of the archive at {pos}")
        if name == "//":
            longnames = data
        elif name != "/":
            if name.startswith("/") and name[1:].isdigit():
                off = int(name[1:])
                name = longnames[off:].split(b"\0", 1)[0].split(b"\n", 1)[0].decode("latin-1").rstrip("/")
            else:
                name = name.rstrip("/")
            secs = parse_coff(data, name)
            if secs is not None:
                out.append((name, secs))
        pos += 60 + size + (size & 1)
    return out


def public_functions(objs):
    """{name: (conv, arg bytes)} of the archive's public D3D8 functions (nm's T symbols)."""
    fl = {}
    for _member, secs in objs:
        for sec in secs:
            if not sec.flags & SCN_CNT_CODE:
                continue
            for name, _v, _s, _t, cls in sec.symbols:
                if cls != 2 or not PUB.match(name):
                    continue
                m = DECOR.match(name)
                if not m:
                    continue
                conv = "fastcall" if m.group(1) == "@" else ("stdcall" if m.group(3) is not None else "cdecl")
                fl[m.group(2)] = (conv, int(m.group(3) or 0))
    return fl


def find_data_symbol(objs, symbol, size):
    """The bytes of an external data symbol's definition, from the object that defines it."""
    for member, secs in objs:
        for sec in secs:
            for name, value, _s, _t, cls in sec.symbols:
                if name == symbol and cls == 2:
                    if sec.flags & SCN_CNT_CODE:
                        fail(f"{member}: {symbol} is code")
                    if any(value <= off < value + size for off, _t, _n in sec.relocs):
                        fail(f"{member}: {symbol} holds relocations")
                    if value + size > len(sec.data):
                        fail(f"{member}: {symbol} is shorter than {size} bytes")
                    return sec.data[value:value + size], member
    return None, None


# ---------------------------------------------------------------------------------------------------
# The XDKs

def find_in(xdk_dir, sub, name):
    d = Path(xdk_dir)
    for s in d.iterdir():
        if s.is_dir() and s.name.lower() == sub:
            for f in s.iterdir():
                if f.name.lower() == name.lower():
                    return f
    fail(f"missing {sub}/{name} in {xdk_dir}")


def load_xdks(path):
    try:
        cfg = json.loads(Path(path).read_text())
    except (OSError, ValueError) as e:
        fail(f"{path}: {e}")
    return sorted((int(b), Path(d)) for b, d in cfg.items())


def header_enum(text, prefix):
    """[(number, name)] of an enum's decimal members, the seed's rule (no *_MAX, no FORCE_*)."""
    r = []
    for m in re.finditer(r'^\s*' + prefix + r'(\w+)\s*=\s*(\d+)', text, re.M):
        n = m.group(1)
        if n.endswith("_MAX") or n in ("MAX", "FORCE_DWORD") or n.startswith("FORCE"):
            continue
        r.append((int(m.group(2)), n))
    return r


def header_value(text, name):
    m = re.search(r'^\s*' + name + r'\s*=\s*(\d+)', text, re.M)
    return int(m.group(1)) if m else None


def union(seqs):
    out = []
    for seq in seqs:
        prev = None
        for n in seq:
            if n not in out:
                out.insert(out.index(prev) + 1 if prev in out else len(out), n)
            prev = n
    return out


def read_version(build, xdk_dir):
    objs = read_archive(find_in(xdk_dir, "lib", "d3d8.lib"))
    text = find_in(xdk_dir, "include", "D3D8Types.h").read_text(errors="replace")
    rs_all, tss_all = header_enum(text, "D3DRS_"), header_enum(text, "D3DTSS_")

    def first_values(pairs):
        seen = {}
        for v, n in pairs:
            seen.setdefault(n, v)
        return sorted((v, n) for n, v in seen.items())

    v = {"build": build, "funcs": public_functions(objs), "rs_pairs": first_values(rs_all),
         "tss_pairs": first_values(tss_all), "rs_text": rs_all, "tss_text": tss_all}
    v["rs_max"] = header_value(text, "D3DRS_MAX")
    v["ps_max"] = header_value(text, "D3DRS_PS_MAX") or 0
    v["simple_max"] = header_value(text, "D3DRS_SIMPLE_MAX")
    v["deferred_max"] = header_value(text, "D3DRS_DEFERRED_MAX")
    v["tss_max"] = header_value(text, "D3DTSS_MAX")
    v["tss_deferred_max"] = header_value(text, "D3DTSS_DEFERRED_MAX") or 0
    for k in ("rs_max", "simple_max", "deferred_max", "tss_max"):
        if v[k] is None:
            fail(f"XDK {build}: no {k} in D3D8Types.h")
    enc, member = find_data_symbol(objs, "_D3DSIMPLERENDERSTATEENCODE", v["simple_max"] * 4)
    v["simple_encode"] = list(struct.unpack(f"<{v['simple_max']}I", enc)) if enc else None
    v["simple_encode_obj"] = member
    return v


# ---------------------------------------------------------------------------------------------------
# names: the tables

NAMES_HEAD = """\
// SPDX-License-Identifier: MIT
// xbox/d3d8: the names every XDK's Direct3D 8 uses, as one list (the replacement's own numbering).
// Generated by xbox/d3d8/tools/xdk_d3d8.py names from the XDKs' D3D8 library (its public functions:
// D3DDevice_*, Direct3D_*, D3DResource_* and the other resource classes) and D3D8Types.h
// (D3DRENDERSTATETYPE, D3DTEXTURESTAGESTATETYPE), XDK {first} to {last}: the union over the versions, the
// functions sorted by name, the states in their enums' order. Each version's own numbers and calling
// conventions map onto these in xdk/xdk_<build>.c. Do not edit by hand.
#ifndef WL_XBOX_D3D8_XDK_NAMES_H
#define WL_XBOX_D3D8_XDK_NAMES_H

#ifdef __cplusplus
extern "C" {{
#endif

"""

NAMES_TAIL = """\
// Their names, for logs (xdk/xdk_names.c).
extern const char *const wl_d3d8_fn_names[WL_D3D8_FN_COUNT];
extern const char *const wl_d3d8_rs_names[WL_D3D8_RS_COUNT];
extern const char *const wl_d3d8_tss_names[WL_D3D8_TSS_COUNT];

#ifdef __cplusplus
}
#endif

#endif
"""

GEN = "Generated by xbox/d3d8/tools/xdk_d3d8.py names; do not edit by hand."


def enum_block(tname, prefix, names):
    lines = [f"typedef enum {tname} {{"] + [f"    {prefix}{n}," for n in names] + [f"    {prefix}COUNT", f"}} {tname};", ""]
    return "\n".join(lines) + "\n"


def gen_names_h(vers, F, R, T):
    return (NAMES_HEAD.format(first=vers[0]["build"], last=vers[-1]["build"])
            + enum_block("WlD3d8Fn", "WL_D3D8_FN_", F) + enum_block("WlD3d8Rs", "WL_D3D8_RS_", R)
            + enum_block("WlD3d8Tss", "WL_D3D8_TSS_", T) + NAMES_TAIL)


def gen_names_c(F, R, T):
    out = ["// SPDX-License-Identifier: MIT",
           "// xbox/d3d8: the names of xdk_names.h's functions and states, for logs. " + GEN,
           '#include "xbox/d3d8/xdk_names.h"', ""]
    for arr, count, items, pre in (("wl_d3d8_fn_names", "WL_D3D8_FN_COUNT", F, ""),
                                   ("wl_d3d8_rs_names", "WL_D3D8_RS_COUNT", R, "D3DRS_"),
                                   ("wl_d3d8_tss_names", "WL_D3D8_TSS_COUNT", T, "D3DTSS_")):
        out.append(f"const char *const {arr}[{count}] = {{")
        out += [f'    "{pre}{n}",' for n in items]
        out += ["};", ""]
    return "\n".join(out)


def state_map(pairs_text, count, names, prefix, build, what):
    """[count] of the replacement's names (C enumerators), "WL_D3D8_XDK_NO_NAME" for the holes."""
    m = [None] * count
    first = {}
    for v, n in pairs_text:
        first.setdefault(n, v)
    for v, n in pairs_text:
        if n not in names or first[n] != v:
            continue  # a name the union left out (none today)
        if v >= count:
            fail(f"XDK {build}: {what} {n} = {v} is past its MAX {count}")
        # Two names for one number (PS_MIN, a range marker, shares 0 with PSALPHAINPUTS0): the one first in
        # xdk_names.h's order, the state itself.
        if m[v] is None or names.index(n) < names.index(m[v]):
            m[v] = n
    return [prefix + x if x else "WL_D3D8_XDK_NO_NAME" for x in m]


def gen_version_c(v, R, T):
    b = v["build"]
    conv = {"cdecl": "WL_D3D8_CDECL", "stdcall": "WL_D3D8_STDCALL", "fastcall": "WL_D3D8_FASTCALL"}
    out = ["// SPDX-License-Identifier: MIT",
           f"// xbox/d3d8: XDK {b}'s Direct3D 8 (xbox/d3d8/xdk.h). {GEN}",
           f"// From XDK {b}'s d3d8.lib (its public functions' decorated names"
           + ("; D3DSIMPLERENDERSTATEENCODE's values, from " + v["simple_encode_obj"] if v["simple_encode"] else "")
           + ") and D3D8Types.h", "// (D3DRENDERSTATETYPE, D3DTEXTURESTAGESTATETYPE and their *_MAX markers).",
           '#include "xdk_tables.h"', ""]
    funcs = sorted(v["funcs"].items(), key=lambda kv: v["fn_index"][kv[0]])
    out.append(f"static const WlD3d8XdkFunc funcs[{len(funcs)}] = {{")
    for name, (c, n) in funcs:
        if n > 255:
            fail(f"XDK {b}: {name} pops {n} bytes")
        out.append(f"    {{WL_D3D8_FN_{name}, {conv[c]}, {n}}},")
    out += ["};", ""]
    rs = state_map(v["rs_text"], v["rs_max"], R, "WL_D3D8_RS_", b, "D3DRS")
    tss = state_map(v["tss_text"], v["tss_max"], T, "WL_D3D8_TSS_", b, "D3DTSS")
    for arr, items in (("rs", rs), ("tss", tss)):
        out.append(f"static const uint16_t {arr}[{len(items)}] = {{")
        out += [f"    {x}, // {i}" for i, x in enumerate(items)]
        out += ["};", ""]
    if v["simple_encode"]:
        enc = v["simple_encode"]
        out.append(f"static const uint32_t simple_encode[{len(enc)}] = {{")
        for i in range(0, len(enc), 4):
            out.append("    " + " ".join(f"0x{x:08X}u," for x in enc[i:i + 4]) + f" // {i}")
        out += ["};", ""]
    out += [f"const WlD3d8Xdk wl_d3d8_xdk_{b} = {{",
            f"    .build = {b},",
            "    .func_count = sizeof funcs / sizeof funcs[0],",
            "    .funcs = funcs,",
            f"    .rs_count = {v['rs_max']},",
            "    .rs = rs,",
            f"    .rs_ps_max = {v['ps_max']},",
            f"    .rs_simple_max = {v['simple_max']},",
            f"    .rs_deferred_max = {v['deferred_max']},",
            f"    .tss_count = {v['tss_max']},",
            "    .tss = tss,",
            f"    .tss_deferred_max = {v['tss_deferred_max']},",
            "    .simple_encode = " + ("simple_encode," if v["simple_encode"] else "0,"),
            "};", ""]
    return "\n".join(out)


def gen_tables_h(vers):
    out = ["// SPDX-License-Identifier: MIT",
           f"// xbox/d3d8: the version tables' declarations, inside wl_xbox_d3d8_xdk. {GEN}",
           "#ifndef WL_XBOX_D3D8_XDK_TABLES_H", "#define WL_XBOX_D3D8_XDK_TABLES_H", "",
           '#include "xbox/d3d8/xdk.h"', "",
           "// A version's state number that has no name in xdk_names.h (a hole of its enum).",
           "#define WL_D3D8_XDK_NO_NAME 0xFFFFu", ""]
    out += [f"extern const WlD3d8Xdk wl_d3d8_xdk_{v['build']};" for v in vers]
    out += ["", "#endif", ""]
    return "\n".join(out)


TABLES_C = """\
// SPDX-License-Identifier: MIT
// xbox/d3d8: the XDK versions' tables and their lookups (xbox/d3d8/xdk.h). {gen}
#include "xdk_tables.h"

#include <stddef.h>

const WlD3d8Xdk *const wl_d3d8_xdks[] = {{
{list}
}};
const unsigned wl_d3d8_xdk_count = sizeof wl_d3d8_xdks / sizeof wl_d3d8_xdks[0];

const WlD3d8Xdk *wl_d3d8_xdk_for_build(unsigned build) {{
    for (unsigned i = wl_d3d8_xdk_count; i-- > 0;) {{
        if (wl_d3d8_xdks[i]->build <= build) {{
            return wl_d3d8_xdks[i];
        }}
    }}
    return NULL;
}}

const WlD3d8XdkFunc *wl_d3d8_xdk_func(const WlD3d8Xdk *xdk, WlD3d8Fn fn) {{
    if (xdk == NULL) {{
        return NULL;
    }}
    unsigned lo = 0, hi = xdk->func_count;
    while (lo < hi) {{
        unsigned mid = lo + (hi - lo) / 2;
        if (xdk->funcs[mid].fn < (unsigned)fn) {{
            lo = mid + 1;
        }} else {{
            hi = mid;
        }}
    }}
    return lo < xdk->func_count && xdk->funcs[lo].fn == (unsigned)fn ? &xdk->funcs[lo] : NULL;
}}

int wl_d3d8_xdk_rs(const WlD3d8Xdk *xdk, uint32_t version_rs) {{
    if (xdk == NULL || version_rs >= xdk->rs_count || xdk->rs[version_rs] == WL_D3D8_XDK_NO_NAME) {{
        return -1;
    }}
    return xdk->rs[version_rs];
}}

int wl_d3d8_xdk_tss(const WlD3d8Xdk *xdk, uint32_t version_tss) {{
    if (xdk == NULL || version_tss >= xdk->tss_count || xdk->tss[version_tss] == WL_D3D8_XDK_NO_NAME) {{
        return -1;
    }}
    return xdk->tss[version_tss];
}}
"""

CMAKE = """\
# SPDX-License-Identifier: MIT
# wl_xbox_d3d8_xdk: what differs between XDK versions of Direct3D 8 (xbox/d3d8/xdk.h), one table per version,
# generated by xbox/d3d8/tools/xdk_d3d8.py names (do not edit the .c files by hand).
add_library(wl_xbox_d3d8_xdk STATIC
{sources})
wl_target_defaults(wl_xbox_d3d8_xdk)
target_include_directories(wl_xbox_d3d8_xdk PUBLIC ${{PROJECT_SOURCE_DIR}})
add_library(WiiLibs::xbox_d3d8_xdk ALIAS wl_xbox_d3d8_xdk)
"""


def write_if_changed(path, text):
    path = Path(path)
    if path.exists() and path.read_text() == text:
        return False
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)
    return True


def cmd_names(args):
    vers = [read_version(b, d) for b, d in load_xdks(args.xdks)]
    F = sorted(set().union(*(v["funcs"] for v in vers)))
    R = union([[n for _, n in v["rs_pairs"]] for v in vers])
    T = union([[n for _, n in v["tss_pairs"]] for v in vers])
    out = Path(args.out)
    fidx = {n: i for i, n in enumerate(F)}
    files = {out / "xdk_names.h": gen_names_h(vers, F, R, T),
             out / "xdk" / "xdk_names.c": gen_names_c(F, R, T),
             out / "xdk" / "xdk_tables.h": gen_tables_h(vers),
             out / "xdk" / "xdk_tables.c": TABLES_C.format(
                 gen=GEN, list="\n".join(f"    &wl_d3d8_xdk_{v['build']}," for v in vers))}
    sources = ["xdk_names.c", "xdk_tables.c"]
    for v in vers:
        v["fn_index"] = fidx
        files[out / "xdk" / f"xdk_{v['build']}.c"] = gen_version_c(v, R, T)
        sources.append(f"xdk_{v['build']}.c")
    files[out / "xdk" / "CMakeLists.txt"] = CMAKE.format(sources="".join(f"    {s}\n" for s in sources))
    changed = [str(p) for p, t in files.items() if write_if_changed(p, t)]
    print(f"{len(vers)} versions, {len(F)} functions, {len(R)} render states, {len(T)} texture stage states; "
          f"{len(changed)} of {len(files)} files changed")
    for v in vers:
        print(f"  {v['build']}: {len(v['funcs'])} functions, RS {v['rs_max']} (ps {v['ps_max']}, simple "
              f"{v['simple_max']}, deferred {v['deferred_max']}), TSS {v['tss_max']} (deferred "
              f"{v['tss_deferred_max']}), encode {'yes' if v['simple_encode'] else 'no'}")
    for p in changed:
        print("  wrote", p)


# ---------------------------------------------------------------------------------------------------
# sigs: the library's code with relocations masked

def cmd_sigs(args):
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    for build, d in load_xdks(args.xdks):
        lib = find_in(d, "lib", "d3d8.lib")
        funcs = []
        for member, secs in read_archive(lib):
            for sec in secs:
                if not sec.flags & SCN_CNT_CODE or not sec.data:
                    continue
                names = sorted({(val, name) for name, val, _s, typ, cls in sec.symbols
                                if cls in (2, 3) and (typ & 0xF0) == 0x20})
                if not names:
                    continue
                relocs = []
                for off, typ, sym in sec.relocs:
                    w = REL_WIDTH.get(typ)
                    if w is None:
                        fail(f"{lib}:{member}: relocation type {typ:#x}")
                    if off + w > len(sec.data):
                        fail(f"{lib}:{member}: a relocation past its section")
                    add = int.from_bytes(sec.data[off:off + w], "little", signed=(typ == REL_REL32))
                    relocs.append([off, typ, sym, add])
                funcs.append({"obj": member, "sec": sec.index, "names": [[o, n] for o, n in names],
                              "code": sec.data.hex(), "relocs": relocs})
        path = out / f"d3d8_{build}.json"
        path.write_text(json.dumps({"build": build, "lib": str(lib), "funcs": funcs}, separators=(",", ":")))
        print(f"{build}: {len(funcs)} code sections, {sum(len(f['code']) // 2 for f in funcs)} bytes -> {path}")


# ---------------------------------------------------------------------------------------------------
# match: a title's XBE

class Xbe:
    def __init__(self, path):
        self.path = Path(path)
        b = self.path.read_bytes()
        self.blob = b
        if len(b) < 0x178 or b[0:4] != b"XBEH":
            fail(f"{path}: not an XBE")
        self.base, hdr_size = struct.unpack_from("<II", b, 0x104)
        if hdr_size > len(b):
            fail(f"{path}: headers past the file")
        nsec, sec_va = struct.unpack_from("<II", b, 0x11C)
        nlib, lib_va = struct.unpack_from("<II", b, 0x160)
        self.sections = []
        so = self._hdr(sec_va, nsec * 56)
        for i in range(nsec):
            flags, va, vsize, raw, rsize, name_va = struct.unpack_from("<IIIIII", b, so + i * 56)
            name = _cstr(b[self._hdr(name_va, 1):self._hdr(name_va, 1) + 16])
            if raw + rsize > len(b):
                fail(f"{path}: section {name} past the file")
            data = b[raw:raw + min(rsize, vsize)]
            self.sections.append({"name": name, "flags": flags, "va": va, "size": vsize, "data": data})
        self.libs = []
        lo = self._hdr(lib_va, nlib * 16) if nlib else 0
        for i in range(nlib):
            name = _cstr(b[lo + i * 16: lo + i * 16 + 8])
            major, minor, build, flags = struct.unpack_from("<HHHH", b, lo + i * 16 + 8)
            self.libs.append({"name": name, "version": f"{major}.{minor}.{build}", "build": build,
                              "qfe": flags & 0x1FFF, "debug": bool(flags & 0x8000)})

    def _hdr(self, va, n):
        off = va - self.base
        if va < self.base or off + n > len(self.blob):
            fail(f"{self.path}: a header address {va:#x} past the headers")
        return off

    def section_of(self, va):
        for s in self.sections:
            if s["va"] <= va < s["va"] + len(s["data"]):
                return s
        return None

    def rd32(self, va):
        s = self.section_of(va)
        if s is None or va + 4 > s["va"] + len(s["data"]):
            return None
        return struct.unpack_from("<I", s["data"], va - s["va"])[0]


class Sig:
    __slots__ = ("idx", "names", "obj", "code", "mask", "relocs", "size", "unmasked", "anchor", "public")

    def __init__(self, idx, f):
        self.idx = idx
        self.obj = f["obj"]
        self.names = [(o, n) for o, n in f["names"]]
        self.code = bytes.fromhex(f["code"])
        self.size = len(self.code)
        mask = bytearray(b"\1" * self.size)
        self.relocs = []
        for off, typ, sym, add in f["relocs"]:
            w = REL_WIDTH.get(typ, 4)
            mask[off:off + w] = b"\0" * min(w, self.size - off)
            self.relocs.append((off, typ, sym, add))
        self.mask = bytes(mask)
        self.unmasked = sum(self.mask)
        best, cur, start = (0, 0), 0, 0
        for i, m in enumerate(self.mask + b"\0"):
            if m:
                if cur == 0:
                    start = i
                cur += 1
            else:
                if cur > best[1]:
                    best = (start, cur)
                cur = 0
        self.anchor = best
        self.public = []
        for o, n in self.names:
            m = DECOR.match(n)
            if o == 0 and PUB.match(n) and m:
                self.public.append(m.group(2))

    def diffs(self, data, pos, limit):
        """Unmasked bytes that differ at data[pos:], stopping past limit."""
        if pos < 0 or pos + self.size > len(data):
            return limit + 1
        n = 0
        code, mask = self.code, self.mask
        for i in range(self.size):
            if mask[i] and data[pos + i] != code[i]:
                n += 1
                if n > limit:
                    break
        return n


def own_section(name):
    return name.upper().startswith("D3D") and not name.upper().startswith("D3DX")


def match_version(xbe, sigs):
    """{sig idx: (va, diffs)} of the sigs placed in the XBE, the exact then the fuzzy pass."""
    execs = [s for s in xbe.sections if s["flags"] & 4]
    own = [s for s in execs if own_section(s["name"])]
    sites = {}
    for sg in sigs:
        if sg.size < EXACT_MIN or sg.anchor[1] < ANCHOR_MIN:
            continue
        a0, alen = sg.anchor
        needle = sg.code[a0:a0 + alen]
        hits = []
        for s in execs:
            data = s["data"]
            p = data.find(needle)
            while p >= 0 and len(hits) < 64:
                start = p - a0
                if start >= 0 and sg.diffs(data, start, 0) == 0:
                    hits.append(s["va"] + start)
                p = data.find(needle, p + 1)
        if hits:
            sites[sg.idx] = hits
    # The site filter (library-signatures.md): in the library's own section, long enough and not too many
    # sites, or very few; outside it (a header's inline function the title's code holds, or an XBE without the
    # section) at most 3, and there only where its relocations agree with what the own section placed.
    own_kept, out_kept = {}, {}
    for idx, hits in sites.items():
        sg = sigs[idx]
        inown = [h for h in hits if own_section(xbe.section_of(h)["name"])]
        if inown:
            if (sg.size >= 24 and len(inown) <= 12) or len(inown) <= 3:
                own_kept[idx] = inown
        elif len(hits) <= 3:
            out_kept[idx] = hits
    placed = {idx: (h[0], 0) for idx, h in own_kept.items() if len(h) == 1}
    if not own:
        placed.update({idx: (h[0], 0) for idx, h in out_kept.items() if len(h) == 1})
    # Several sites, or outside the section: choose by the relocations that agree with what is placed.
    for kept, need_agree in ((own_kept, False), (out_kept, bool(own))):
        for _round in range(3):
            symva = resolve_symbols(xbe, sigs, placed)
            ranges = sorted((va, va + sigs[i].size) for i, (va, _d) in placed.items())
            for idx, hits in kept.items():
                if idx in placed:
                    continue
                hits = [h for h in hits if not inside(ranges, h)]
                scores = sorted(((reloc_score(xbe, sigs[idx], h, symva), h) for h in hits), reverse=True)
                if not scores or (len(scores) > 1 and scores[0][0] == scores[1][0]):
                    continue
                (agree, disagree), h = scores[0]
                if disagree == 0 and (agree > 0 or (len(scores) == 1 and not need_agree)):
                    placed[idx] = (h, 0)
    # Fuzzy: the unplaced sections of FUZZY_MIN bytes or more, in the library's own section only.
    taken = sorted((va, va + sigs[i].size) for i, (va, _d) in placed.items())
    for sg in sigs:
        if sg.idx in placed or sg.size < FUZZY_MIN or sg.unmasked < FUZZY_MIN // 2:
            continue
        limit = int(sg.unmasked * FUZZY_FRACTION)
        best = []
        for s in own:
            data = s["data"]
            votes = {}
            for o in range(0, sg.size - 8, 8):
                if sum(sg.mask[o:o + 8]) != 8:
                    continue
                needle = sg.code[o:o + 8]
                p = data.find(needle)
                n = 0
                while p >= 0 and n < 16:
                    votes[p - o] = votes.get(p - o, 0) + 1
                    p = data.find(needle, p + 1)
                    n += 1
            for start, nv in votes.items():
                if nv < 2 or start < 0:
                    continue
                va = s["va"] + start
                if overlaps(taken, va, va + sg.size):
                    continue
                d = sg.diffs(data, start, limit)
                if d <= limit:
                    best.append((d, va))
        best.sort()
        if best and (len(best) == 1 or best[0][0] < best[1][0]):
            placed[sg.idx] = (best[0][1], best[0][0])
            taken.append((best[0][1], best[0][1] + sg.size))
            taken.sort()
    # A section placed inside a longer one is a coincidence of a few bytes (an inline function's copy).
    spans = sorted((va, va + sigs[i].size) for i, (va, _d) in placed.items())
    return {i: p for i, p in placed.items() if not inside(spans, p[0])}


def inside(ranges, va):
    return any(a < va < b for a, b in ranges)


def overlaps(ranges, a, b):
    return any(x < b and a < y for x, y in ranges)


def reloc_target(xbe, typ, site, add):
    v = xbe.rd32(site)
    if v is None:
        return None
    if typ == REL_DIR32:
        return (v - add) & 0xFFFFFFFF
    if typ == REL_REL32:
        if v & 0x80000000:
            v -= 1 << 32
        return (site + 4 + v - add) & 0xFFFFFFFF
    return None


def resolve_symbols(xbe, sigs, placed):
    """{symbol: {va: votes}} from the placed sections' names and their relocations."""
    votes = {}
    for idx, (va, _d) in placed.items():
        sg = sigs[idx]
        for o, n in sg.names:
            votes.setdefault(n, {}).setdefault(va + o, 0)
            votes[n][va + o] += 100
        for off, typ, sym, add in sg.relocs:
            t = reloc_target(xbe, typ, va + off, add)
            if t is not None and not sym.startswith("$") and not sym.startswith("."):
                votes.setdefault(sym, {}).setdefault(t, 0)
                votes[sym][t] += 1
    return votes


def best_vote(d):
    return max(d.items(), key=lambda kv: (kv[1], -kv[0])) if d else (None, 0)


def reloc_score(xbe, sg, site, symva):
    """(agree, disagree): the section's relocations at site that reach (or miss) what is known of their symbols."""
    agree = disagree = 0
    for off, typ, sym, add in sg.relocs:
        if sym not in symva:
            continue
        t = reloc_target(xbe, typ, site + off, add)
        known, _n = best_vote(symva[sym])
        if t is None:
            continue
        if t == known:
            agree += 1
        else:
            disagree += 1
    return agree - disagree, disagree


def load_sigs(path):
    try:
        d = json.loads(Path(path).read_text())
    except (OSError, ValueError) as e:
        fail(f"{path}: {e}")
    # One function in several objects (a header's inline function each object holds): one signature.
    seen, funcs = set(), []
    for f in d["funcs"]:
        key = (f["code"], json.dumps(f["relocs"]), json.dumps(f["names"]))
        if key not in seen:
            seen.add(key)
            funcs.append(f)
    return [Sig(i, f) for i, f in enumerate(funcs)]


# ---------------------------------------------------------------------------------------------------
# match, LTCG: Direct3D compiled into the title (D3D8LTCG)

_LTCG_REG = re.compile(r"\b(e?[abcd]x|e?[sd]i|e?[sb]p|[abcd][lh]|st\(\d\)|xmm\d|mm\d)\b")
_LTCG_NUM = re.compile(r"0x[0-9a-f]+|\b\d+\b")
_LTCG_FULL = {"al": "eax", "ah": "eax", "ax": "eax", "eax": "eax", "cl": "ecx", "ch": "ecx", "cx": "ecx",
              "ecx": "ecx", "dl": "edx", "dh": "edx", "dx": "edx", "edx": "edx", "bl": "ebx", "bh": "ebx",
              "bx": "ebx", "ebx": "ebx", "si": "esi", "esi": "esi", "di": "edi", "edi": "edi", "bp": "ebp",
              "ebp": "ebp"}


def _capstone():
    try:
        import capstone
    except ImportError:
        import site  # (python3 -I leaves out the user's site-packages, where pip install --user puts it)
        sys.path.append(site.getusersitepackages())
        try:
            import capstone
        except ImportError:
            fail("an LTCG title needs capstone (pip install capstone), as the recompiler does")
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = True
    return capstone, md


def ltcg_tokens(md, code, base, sym_for):
    """A function's fingerprint: one token per instruction, registers abstracted, numbers under 1 MB kept,
    symbols by name (sym_for(field address, value, instruction) -> name or None), local branches bare."""
    toks = []
    for ins in md.disasm(code, base):
        mn, b = ins.mnemonic, ins.bytes
        name = None
        for k in range(1, len(b) - 3):
            name = sym_for(ins.address + k, struct.unpack_from("<I", b, k)[0], ins)
            if name:
                break
        if mn == "call" or mn.startswith("j"):
            if name:
                toks.append(f"{mn} {name}")
            elif mn == "call":
                toks.append("call ?")
            elif ins.op_str.startswith("0x"):
                toks.append(mn)
            else:
                toks.append(f"{mn} {_LTCG_REG.sub('r', ins.op_str)}")
            continue
        o = _LTCG_REG.sub("r", ins.op_str)
        if name:
            o = _LTCG_NUM.sub(lambda m: m.group(0) if int(m.group(0), 0) < 0x10000 else name, o)
        else:
            o = _LTCG_NUM.sub(lambda m: m.group(0) if int(m.group(0), 0) < 0x100000 else "K", o)
        toks.append(f"{mn} {o}")
    return toks


def ltcg_starts(xbe):
    """Function starts: code after int3 padding on 16 bytes, and every call's target."""
    starts = set()
    execs = [s for s in xbe.sections if s["flags"] & 4]
    for s in execs:
        b = s["data"]
        for i in range(16, len(b), 16):
            if b[i - 1] == 0xCC and b[i] != 0xCC:
                starts.add(s["va"] + i)
        for i in range(len(b) - 5):
            if b[i] == 0xE8:
                t = (s["va"] + i + 5 + struct.unpack_from("<i", b, i + 1)[0]) & 0xFFFFFFFF
                ts = xbe.section_of(t)
                if ts is not None and ts["flags"] & 4:
                    starts.add(t)
    return sorted(starts)


def ltcg_extent(xbe, starts, va, maxlen=4096):
    import bisect
    i = bisect.bisect_right(starts, va)
    s = xbe.section_of(va)
    end = min(starts[i] if i < len(starts) else va + maxlen, va + maxlen, s["va"] + len(s["data"]))
    return s["data"][va - s["va"]:end - s["va"]].rstrip(b"\xcc")


def ltcg_calls_into(xbe, lo, hi):
    """{target: [call sites]} of the calls from outside [lo, hi) to inside it."""
    out = {}
    for s in xbe.sections:
        if not s["flags"] & 4:
            continue
        b = s["data"]
        for i in range(len(b) - 5):
            if b[i] == 0xE8:
                site = s["va"] + i
                t = (site + 5 + struct.unpack_from("<i", b, i + 1)[0]) & 0xFFFFFFFF
                if lo <= t < hi and not lo <= site < hi:
                    out.setdefault(t, []).append(site)
    return out


def ltcg_shape(capstone, md, code, va, inputs_of, pops_of=None):
    """(pops, input registers): the bytes the returns reachable from the entry pop (a switch's table after the
    code is not code), and the registers some path reads before writing them (a callee-saved register's push
    saves it; a push of eax, ecx or edx among the first instructions makes room; a callee's inputs,
    inputs_of(target), are read at its call, which writes eax, ecx and edx). A jump out of the function is a
    tail call: it pops what its target pops (pops_of(target), a list) and reads its inputs."""
    x86 = capstone.x86
    insns, succ = {}, {}
    tails = {}  # a tail call's address -> its target
    work = [va]
    while work:
        a = work.pop()
        while va <= a < va + len(code) and a not in insns:
            ins = next(md.disasm(code[a - va:a - va + 16], a, 1), None)
            if ins is None:
                break
            insns[a] = ins
            mn = ins.mnemonic
            nxt = [] if mn in ("ret", "retn", "jmp") else [a + ins.size]
            if mn.startswith("j"):
                op = ins.operands[0] if ins.operands else None
                if op is not None and op.type == x86.X86_OP_IMM and va <= (op.imm & 0xFFFFFFFF) < va + len(code):
                    nxt.append(op.imm & 0xFFFFFFFF)
                    work.append(op.imm & 0xFFFFFFFF)
                elif mn == "jmp" and pops_of is not None and op is not None and op.type == x86.X86_OP_IMM:
                    tails[a] = op.imm & 0xFFFFFFFF
            succ[a] = nxt
            if mn in ("ret", "retn", "jmp"):
                break
            a += ins.size
    pops = {(i.operands[0].imm if i.operands else 0) for i in insns.values() if i.mnemonic in ("ret", "retn")}
    for t in tails.values():
        pops |= set(pops_of(t))
    order = sorted(insns)
    first = set(order[:3])
    use, defs = {}, {}
    for a, ins in insns.items():
        mn = ins.mnemonic
        rd, wr = ins.regs_access()
        rd = {_LTCG_FULL.get(ins.reg_name(r)) for r in rd} - {None}
        wr = {_LTCG_FULL.get(ins.reg_name(r)) for r in wr} - {None}
        if mn == "push" and ins.operands[0].type == x86.X86_OP_REG:
            r = _LTCG_FULL.get(ins.reg_name(ins.operands[0].reg))
            if r in ("ebx", "esi", "edi", "ebp") or a in first:
                rd = set()
        if mn in ("xor", "sub", "sbb") and len(ins.operands) == 2 and ins.operands[0].type == x86.X86_OP_REG and \
                ins.operands[1].type == x86.X86_OP_REG and ins.operands[0].reg == ins.operands[1].reg:
            rd = set()
        if mn == "call":
            rd = set()
            if ins.operands and ins.operands[0].type == x86.X86_OP_IMM:
                rd = set(inputs_of(ins.operands[0].imm & 0xFFFFFFFF))
            wr = {"eax", "ecx", "edx"}
        elif a in tails:
            rd, wr = set(inputs_of(tails[a])), set()
        use[a], defs[a] = rd, wr
    # forward: the registers written on every path to each instruction (meet: intersection)
    allr = frozenset(("eax", "ecx", "edx", "ebx", "esi", "edi", "ebp"))
    if va not in insns:
        return sorted(pops), []
    state = {va: frozenset()}
    work = [va]
    while work:
        a = work.pop()
        out = state[a] | defs[a]
        for n in succ.get(a, []):
            if n not in insns:
                continue
            old = state.get(n, allr)
            new = old & out
            if n not in state or new != old:
                state[n] = new
                work.append(n)
    reads = []
    for a in order:
        if a in state:
            for r in sorted(use[a] - state[a]):
                if r not in reads:
                    reads.append(r)
    return sorted(pops), reads


def ltcg_device_bytes(xbe, device_va):
    """The device structure's size as the title's code clears it (NGB's is 0x24A0 bytes, past the 0x2000
    the glue gives by default): the static structure D3D__pDevice is set to (mov dword ptr [pDevice], imm32), and
    the dwords a rep stosd clears from it (mov ecx, n near mov edi, structure). 0: not found."""
    pat = b"\xC7\x05" + struct.pack("<I", device_va)
    statics, best = set(), 0
    for s in xbe.sections:
        if s["flags"] & 4:
            b, i = s["data"], s["data"].find(pat)
            while i >= 0:
                statics.add(struct.unpack_from("<I", b, i + 6)[0])
                i = b.find(pat, i + 1)
    for dev in statics:
        if not any(s["va"] <= dev < s["va"] + s["size"] for s in xbe.sections):
            continue
        mov_edi = b"\xBF" + struct.pack("<I", dev)
        for s in xbe.sections:
            if not s["flags"] & 4:
                continue
            b, i = s["data"], s["data"].find(mov_edi)
            while i >= 0:
                w = b[max(0, i - 12):i + 18]
                j = w.find(b"\xB9")
                if b"\xF3\xAB" in w and j >= 0 and j + 5 <= len(w):
                    n = struct.unpack_from("<I", w, j + 1)[0]
                    if n < 0x10000:
                        best = max(best, 4 * n)
                i = b.find(mov_edi, i + 1)
    return best


_LTCG_STORE = re.compile(r"^dword ptr \[(0x[0-9a-f]+|\d+)\], ")


def ltcg_rs_stores(md, code, base, rel, span):
    """The byte offsets into D3D__RenderState a function stores a dword at, absolute addresses only: the library's
    (rel: its relocations, the offset the field's addend) or the title's (span: the array's [lo, hi))."""
    out = set()
    for ins in md.disasm(code, base):
        if ins.mnemonic != "mov":
            continue
        m = _LTCG_STORE.match(ins.op_str)
        if m is None:
            continue
        if rel is not None:
            for k in range(ins.address, ins.address + ins.size - 3):
                if rel.get(k) == "_D3D__RenderState":
                    out.add(struct.unpack_from("<I", code, k)[0])
        else:
            v = int(m.group(1), 0)
            if span[0] <= v < span[1]:
                out.add(v - span[0])
    return frozenset(out)


def ltcg_set_before(md, xbe, starts, site):
    """The registers the code before a call site writes since the last branch or call (its argument setup)."""
    import bisect
    k = bisect.bisect_right(starts, site) - 1
    fstart = starts[k] if k >= 0 else site - 64
    if site - fstart > 0x4000:
        fstart = site - 0x40
    s = xbe.section_of(fstart)
    if s is None or xbe.section_of(site) is not s:
        return set()
    code = s["data"][fstart - s["va"]:site - s["va"]]
    wset = set()
    for ins in md.disasm(code, fstart):
        mn = ins.mnemonic
        if mn == "call" or mn.startswith("j") or mn in ("ret", "retn"):
            wset = set()
            continue
        _rd, wr = ins.regs_access()
        wset |= {_LTCG_FULL.get(ins.reg_name(r)) for r in wr} - {None}
    return wset


def ltcg_lib(path):
    """d3d8.lib's code sections (the signature file): [{name, code, rel}]; one per code."""
    try:
        d = json.loads(Path(path).read_text())
    except (OSError, ValueError) as e:
        fail(f"{path}: {e}")
    funcs, seen = [], set()
    for f in d["funcs"]:
        if f["code"] in seen or len(f["code"]) < 16:
            continue
        seen.add(f["code"])
        funcs.append({"name": f["names"][0][1] if f["names"] else "?", "code": bytes.fromhex(f["code"]),
                      "rel": {off: sym for off, _t, sym, _a in f["relocs"]}})
    return funcs


def ltcg_place(xbe, lib, names, cands, starts):
    """{va: placement} by fingerprints: mutual best over three rounds, names (va -> symbol) growing."""
    import difflib
    from collections import Counter
    _cs, md = _capstone()
    md.detail = False

    def lib_sym(rel):
        def f(addr, _val, _ins):
            s = rel.get(addr)
            return None if s is None else ("LOCAL" if s[:1] in "$." else s)
        return f
    lfp = [ltcg_tokens(md, f["code"], 0, lib_sym(f["rel"])) for f in lib]
    lbag = [Counter(t) for t in lfp]

    def xbe_sym(addr, val, ins):
        b = ins.bytes
        if b[0] in (0xE8, 0xE9) and addr == ins.address + 1:
            return names.get((ins.address + len(b) + struct.unpack_from("<i", b, 1)[0]) & 0xFFFFFFFF)
        return names.get(val)
    result = {}
    for _round in range(3):
        best = {}
        cfp = {}
        for va in cands:
            toks = ltcg_tokens(md, ltcg_extent(xbe, starts, va), va, xbe_sym)
            if len(toks) < 3:
                continue
            cfp[va] = toks
            bag = Counter(toks)
            scored = sorted(((sum((bag & lb).values()) / sum((bag | lb).values()), i) for i, lb in enumerate(lbag)),
                            reverse=True)[:6]
            top = sorted(((difflib.SequenceMatcher(None, toks, lfp[i], autojunk=False).ratio(), i)
                          for _j, i in scored), reverse=True)
            best[va] = top
        by_lib = {}
        for va, top in best.items():
            r, i = top[0]
            if i not in by_lib or by_lib[i][0] < r:
                by_lib[i] = (r, va)
        result = {}
        for i, (r, va) in by_lib.items():
            second = best[va][1][0] if len(best[va]) > 1 else 0.0
            margin = r - second
            conf = "high" if r >= 0.85 or (r >= 0.7 and margin >= 0.2) else \
                ("medium" if r >= 0.6 and margin >= 0.05 else "low")
            result[va] = {"name": lib[i]["name"], "ratio": round(r, 3), "second": round(second, 3),
                          "confidence": conf, "tokens": len(cfp[va])}
            if conf != "low":
                names.setdefault(va, lib[i]["name"])
    return result


def ltcg_match(args, xbe, d3d, sigdir):
    """The binding of a title that links D3D8LTCG (the module docstring's match, LTCG)."""
    capstone, md = _capstone()
    over = {}
    if args.ltcg:
        try:
            over = json.loads(Path(args.ltcg).read_text())
        except (OSError, ValueError) as e:
            fail(f"{args.ltcg}: {e}")
    have = sorted(int(m.group(1)) for p in Path(sigdir).glob("d3d8_*.json")
                  for m in [re.match(r"d3d8_(\d+)\.json$", p.name)] if m)
    below = [b for b in have if b <= d3d["build"]]
    if not below:
        fail(f"{sigdir}: no signatures at or below {d3d['build']}")
    ver = args.version or below[-1]
    sig_path = Path(sigdir) / f"d3d8_{ver}.json"
    sigs = load_sigs(sig_path)
    exact = match_version(xbe, sigs)
    symva = resolve_symbols(xbe, sigs, exact)
    globals_ = {}
    for key, gnames in GLOBALS.items():
        for n in gnames:
            if n in symva:
                va, votes = best_vote(symva[n])
                globals_[key] = {"symbol": n, "va": va, "votes": votes}
                break
    names = {}
    for n, d in symva.items():
        va, _v = best_vote(d)
        names.setdefault(va, n)
    secs = [s for s in xbe.sections if own_section(s["name"]) and s["flags"] & 4]
    if not secs:
        fail(f"{xbe.path}: no D3D section: the LTCG mode looks for Direct3D's code there")
    d3s = secs[0]
    lo, hi = d3s["va"], d3s["va"] + len(d3s["data"])
    starts = ltcg_starts(xbe)
    calls = ltcg_calls_into(xbe, lo, hi)
    # the candidates: every start in the section, and every function outside it that calls into it or
    # holds an address of its data (the section's tail past its code: D3D's globals)
    import bisect
    cands = {v for v in starts if lo <= v < hi}
    for sites in calls.values():
        for site in sites:
            k = bisect.bisect_right(starts, site) - 1
            if k >= 0:
                cands.add(starts[k])
    for s in xbe.sections:
        if not s["flags"] & 4 or s is d3s:
            continue
        b = s["data"]
        for i in range(len(b) - 4):
            v = struct.unpack_from("<I", b, i)[0]
            if hi <= v < d3s["va"] + d3s["size"]:
                k = bisect.bisect_right(starts, s["va"] + i) - 1
                if k >= 0:
                    cands.add(starts[k])
    lib = ltcg_lib(sig_path)
    placed = ltcg_place(xbe, lib, names, sorted(cands), starts)
    for idx, (va, d) in exact.items():  # (the byte pass's, which the fingerprints' names started from)
        first = [n for o, n in sigs[idx].names if o == 0]
        if first:
            placed[va] = {"name": first[0], "ratio": 1.0, "second": 0.0, "confidence": "exact" if d == 0 else "high",
                          "tokens": 0}
    deco = {}  # a public function's name -> the library's decorated one (its convention and argument bytes)
    for sg in sigs:
        for _o, n in sg.names:
            m = DECOR.match(n)
            if m and PUB.match(n):
                deco.setdefault(m.group(2), n)
    # a render state's setter is named by the words of D3D__RenderState it stores, where exactly one of
    # the library's setters stores those (the fingerprints confuse the siblings: one SetRenderState_X is much like
    # the next, and a misnamed one would set another state)
    rs = globals_.get("render_state")
    if rs is not None:
        lib_rs = {}
        for f in lib:
            if "SetRenderState_" in f["name"]:
                st = ltcg_rs_stores(md, f["code"], 0, f["rel"], None)
                if st:
                    lib_rs.setdefault(st, []).append(f["name"])
        for t in sorted(calls):
            p = placed.get(t)
            if p is not None and (p["confidence"] == "exact" or
                                  p["confidence"] != "low" and "SetRenderState_" not in p["name"]):
                continue
            st = ltcg_rs_stores(md, ltcg_extent(xbe, starts, t), t, None, (rs["va"], rs["va"] + 4 * 256))
            cand = lib_rs.get(st, []) if st else []
            if len(cand) == 1 and (p is None or p["name"] != cand[0]):
                placed[t] = {"name": cand[0], "ratio": p["ratio"] if p else 0.0, "second": 0.0, "confidence": "state",
                             "tokens": 0, "was": p["name"] if p else None}
                names[t] = cand[0]
    for k, v in over.get("place", {}).items():
        v = deco.get(v, v)
        placed[int(k, 16)] = {"name": v, "ratio": 1.0, "second": 0.0, "confidence": "override", "tokens": 0}
        names[int(k, 16)] = v
    # the real conventions: the callees' inputs first (a fixed point over the placed functions and targets)
    shapes = {}
    todo = sorted(set(placed) | set(calls))
    for _round in range(4):
        changed = False
        for va in todo:
            sh = ltcg_shape(capstone, md, ltcg_extent(xbe, starts, va), va,
                            lambda t: shapes.get(t, ([], []))[1], lambda t: shapes.get(t, ([], []))[0])
            if shapes.get(va) != sh:
                shapes[va] = sh
                changed = True
        if not changed:
            break
    set_by = {}
    for t, sites in calls.items():
        common = None
        for site in sites[:16]:
            w = ltcg_set_before(md, xbe, starts, site)
            common = w if common is None else common & w
        set_by[t] = common or set()

    fn_names = known_fn_names()
    conv_over = over.get("conv", {})
    int_over = {int(k, 16): v for k, v in over.get("internal", {}).items()}
    own_over = set(over.get("own", []))  # public functions left to the title's own code (no device: tables, the AV pack)
    bind, custom, internals, unplaced, own = [], [], [], [], []
    for t in sorted(calls):
        p = placed.get(t)
        pops, ins_ = shapes.get(t, ([], []))
        regs = [r for r in ins_ if r in set_by.get(t, set())]
        entry = {"va": f"0x{t:08X}", "calls": len(calls[t]), "pops": pops, "regs": regs}
        if t in int_over or (p and p["name"] in LTCG_INTERNALS and p["confidence"] != "low"):
            what = int_over.get(t) or LTCG_INTERNALS[p["name"]]
            internals.append(dict(entry, regs=ins_, name=p["name"] if p else "?", handler=what,
                                  confidence=p["confidence"] if p else "override"))
            continue
        if p is None or p["confidence"] == "low":
            unplaced.append(dict(entry, guess=p))
            continue
        if p["name"] in own_over or DECOR.match(p["name"]) and DECOR.match(p["name"]).group(2) in own_over:
            own.append(dict(entry, name=p["name"], confidence=p["confidence"], override=True))
            continue
        m = DECOR.match(p["name"])
        pub = m.group(2) if m and PUB.match(p["name"]) else (p["name"] if p["name"] in fn_names else None)
        if pub is None or pub not in fn_names:
            own.append(dict(entry, name=p["name"], confidence=p["confidence"]))
            continue
        fast = p["name"].startswith("@")
        nbytes = int(m.group(3) or 0) if m and m.group(3) else 0
        std_regs = ["ecx", "edx"][:min(2, nbytes // 4)] if fast else []
        std_pop = nbytes - (min(8, nbytes) if fast else 0)
        e = dict(entry, name=pub, confidence=p["confidence"], ratio=p["ratio"], second=p["second"],
                 library=("fastcall" if fast else "stdcall") + f" {nbytes}")
        if pub in conv_over:
            custom.append(dict(e, args=conv_over[pub]["args"], pop=conv_over[pub]["pop"], bound=True))
        elif pops == [std_pop] and all(r in std_regs for r in regs):
            # (an input no call site sets just before the call is reported: a register read before written
            # on some path that is not an argument, a frame pointer's, a misread)
            e["unset_inputs"] = [r for r in ins_ if r not in std_regs]
            bind.append(e)
        else:
            custom.append(dict(e, bound=False))
    # "both" names functions whose device state the inlined code reads: the title's own code runs, then the
    # glue's (wl_d3d8_guest_call_both); a function bound by the library's convention gets that convention's map
    both = set(over.get("both", []))
    for e in [e for e in bind if e["name"] in both]:
        bind.remove(e)
        kind, nbytes = e["library"].split()
        n = int(nbytes) // 4
        srcs = (["ecx", "edx"][:n] + [f"s{k}" for k in range(max(0, n - 2))]) if kind == "fastcall" else \
            [f"s{k}" for k in range(n)]
        custom.append(dict(e, args=srcs, pop=max(0, int(nbytes) - (8 if kind == "fastcall" else 0)), bound=True))
    for e in custom:
        if e["name"] in both:
            e["both"] = True
    # the bound public functions the title calls only from inside the section are not needed: its calls are
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    g = {k: v["va"] for k, v in globals_.items()}
    seeds = sorted(set(calls) | set(placed))
    m_json = {"xbe": str(xbe.path), "d3d8": d3d, "libraries": xbe.libs, "signatures": ver, "mode": "ltcg",
              "section": {"name": d3s["name"], "va": f"0x{lo:08X}", "code_end": f"0x{hi:08X}"},
              "globals": {k: dict(v, va=f"0x{v['va']:08X}") for k, v in globals_.items()},
              "bound": bind, "custom": custom, "internal": internals, "own_code": own, "unplaced": unplaced,
              "placed": {f"0x{va:08X}": p for va, p in sorted(placed.items())},
              "shapes": {f"0x{va:08X}": {"pops": s[0], "inputs": s[1]} for va, s in sorted(shapes.items())}}
    # the device structure the inlined code reads: as the title clears its own, at least the default
    dev_seen = ltcg_device_bytes(xbe, g["device"]) if "device" in g else 0
    dev_bytes = int(over["device_bytes"], 0) if "device_bytes" in over else \
        max(LTCG_DEVICE_BYTES, (dev_seen + 0xFF) & ~0xFF)
    m_json["device_bytes"] = {"used": f"0x{dev_bytes:X}", "seen": f"0x{dev_seen:X}"}
    (out / "d3d8_map.json").write_text(json.dumps(m_json, indent=1) + "\n")
    lines = ["// Generated by xbox/d3d8/tools/xdk_d3d8.py match, LTCG (a title's build only: never commit it).",
             f"// {xbe.path.name}: D3D8LTCG {d3d['version']} QFE {d3d['qfe']}; fingerprints of XDK {ver}'s d3d8.lib; "
             f"{len(bind)} public functions bound, {sum(1 for c in custom if c['bound'])} by an argument map, "
             f"{len(internals)} internals.",
             '#include "xbox/d3d8/guest.h"', "",
             "const WlD3d8Binding wl_d3d8_binding = {"  # (by name: the fields after index_data grow)
             f".build = {d3d['build']}u, .render_state_va = 0x{g.get('render_state', 0):08X}u, "
             f".texture_state_va = 0x{g.get('texture_state', 0):08X}u, "
             f".dirty_flags_va = 0x{g.get('dirty_flags', 0):08X}u, .device_va = 0x{g.get('device', 0):08X}u, "
             f".index_data_va = 0x{g.get('index_data', 0):08X}u, .flags = WL_D3D8_BIND_LTCG, "
             f".device_bytes = 0x{dev_bytes:X}u}};", ""]
    wrapped = []
    for e in bind:
        va = int(e["va"], 16)
        wrapped.append(va)
        lines += [f"extern void sub_{va:08X}_gen(void); // {e['confidence']} ({e['ratio']})",
                  f"void sub_{va:08X}(void) {{ wl_d3d8_guest_call_ltcg(WL_D3D8_FN_{e['name']}, sub_{va:08X}_gen); }}"]
    for e in custom:
        if not e["bound"]:
            continue
        va = int(e["va"], 16)
        wrapped.append(va)
        src, val = [], []
        for a in e["args"]:
            if a in LTCG_REGS:
                src.append(LTCG_REGS.index(a))
                val.append(0)
            elif a.startswith("s") and a[1:].isdigit():
                src.append(8 + int(a[1:]))
                val.append(0)
            elif a.startswith("="):
                src.append(0xFF)
                val.append(int(a[1:], 0) & 0xFFFFFFFF)
            else:
                fail(f"{args.ltcg}: {e['name']}: an argument's source {a!r} (a register, s<k> or =<n>)")
        lines += [f"extern void sub_{va:08X}_gen(void); // {e['confidence']} ({e['ratio']}), its own convention",
                  f"static const WlD3d8ArgMap a_{va:08X} = {{{e['pop']}u, {len(src)}u, "
                  f"{{{', '.join(str(s) for s in src)}}}, {{{', '.join(f'0x{v:X}u' for v in val)}}}}};",
                  f"void sub_{va:08X}(void) {{ wl_d3d8_guest_call_{'both' if e.get('both') else 'args'}"
                  f"(WL_D3D8_FN_{e['name']}, sub_{va:08X}_gen, &a_{va:08X}); }}"]
    for e in internals:
        va = int(e["va"], 16)
        wrapped.append(va)
        reg = next((LTCG_REGS.index(r) for r in e["regs"]), 0)
        pop = e["pops"][0] if len(e["pops"]) == 1 else 0
        lines += [f"extern void sub_{va:08X}_gen(void); // {e['name']} ({e['confidence']})",
                  f"void sub_{va:08X}(void) {{ wl_d3d8_guest_internal(WL_D3D8_INT_{e['handler']}, {pop}u, {reg}u, "
                  f"sub_{va:08X}_gen); }}"]
    (out / "d3d8_bind.c").write_text("\n".join(lines) + "\n")
    wrapped.sort()
    bind_c = out / "d3d8_bind.c"
    (out / "d3d8_manual.json").write_text(json.dumps({f"0x{va:08X}": f"sub_{va:08X}" for va in wrapped}, indent=1)
                                          + "\n")
    frag = {"manual_functions": "d3d8_manual.json", "recomp_args": ["--exclude-manual", str(bind_c.resolve())],
            "seed_functions": [f"0x{va:08X}" for va in seeds]}
    (out / "d3d8_recomp.json").write_text(json.dumps(frag, indent=1) + "\n")
    print(f"D3D8LTCG {d3d['version']} QFE {d3d['qfe']}: fingerprints of {ver}: "
          f"{sum(1 for p in placed.values() if p['confidence'] != 'low')} functions placed "
          f"({sum(1 for p in placed.values() if p['confidence'] == 'high')} high), {len(calls)} called by the title")
    print(f"  {len(bind)} public bound, {sum(1 for c in custom if c['bound'])} bound by an argument map, "
          f"{sum(1 for c in custom if not c['bound'])} with their own convention unbound, {len(internals)} internals, "
          f"{len(own)} run as the title's code, {len(unplaced)} unplaced")
    for c in custom:
        if not c["bound"]:
            print(f"  own convention, unbound: {c['va']} {c['name']} (pops {c['pops']}, registers {c['regs']}; "
                  f"the library's {c['library']})")
    for u in unplaced:
        gs = f" (best guess {u['guess']['name']} {u['guess']['ratio']})" if u["guess"] else ""
        print(f"  unplaced, called by the title {u['calls']} times: {u['va']}{gs}")
    for k in GLOBALS:
        print(f"  {k}: " + (f"{globals_[k]['symbol']} = 0x{globals_[k]['va']:08X}" if k in globals_ else "not found"))
    for va, p in sorted(placed.items()):
        if p["confidence"] == "state":
            print(f"  named by the render state it stores: 0x{va:08X} {p['name']} (the fingerprints': {p['was']})")
    print(f"  the device structure: 0x{dev_bytes:X} bytes (the title clears 0x{dev_seen:X})")


def known_fn_names():
    text = (D3D8_DIR / "xdk_names.h").read_text()
    block = text.split("typedef enum WlD3d8Fn {", 1)[1].split("} WlD3d8Fn;", 1)[0]
    return set(re.findall(r"WL_D3D8_FN_(\w+),", block)) - {"COUNT"}


def neighbour_entries(best, tried, entries):
    """[(version, (sig, va))]: the public functions the other versions tried placed exactly where the best version
    placed nothing (a build between two XDKs holds some functions as the older one has them, some as the newer: JSRF's
    4134 has 3911's Direct3D_CreateDevice and 4361's Swap). Kept only where the function is called as the best
    version's library calls it (the same decorated name) or that library has no such function, its name is not
    placed already, and its bytes overlap nothing placed."""
    decorated = {}
    for sg in best["sigs"]:
        for o, n in sg.names:
            m = DECOR.match(n)
            if o == 0 and PUB.match(n) and m:
                decorated[m.group(2)] = n
    named = {n for sg, _va, _d in entries for n in sg.public}
    spans = sorted((va, va + sg.size) for sg, va, _d in entries)
    out = []
    for t in sorted((t for t in tried if t is not best), key=lambda t: -t["fraction"]):
        for idx, (va, d) in sorted(t["map"].items(), key=lambda kv: kv[1][0]):
            sg = t["sigs"][idx]
            if d != 0 or not sg.public or any(n in named for n in sg.public):
                continue
            if any(decorated.get(DECOR.match(n).group(2), n) != n for o, n in sg.names
                   if o == 0 and PUB.match(n) and DECOR.match(n)):
                continue
            if overlaps(spans, va, va + sg.size):
                continue
            out.append((t["version"], (sg, va)))
            named.update(sg.public)
            spans.append((va, va + sg.size))
            spans.sort()
    return out


ANCHORED_FRACTION = 0.10  # the anchored pass's fuzzy limit: its relocations must all reach what is placed


def anchored_entries(xbe, tried, entries, symva, thunks_only=False):
    """[(version, (sig, va, diffs))]: the public functions still unplaced that their relocations place, in the
    library's own section. A jump thunk (a section of at most 16 bytes that is a jmp to one symbol: a C++ wrapper
    the linker kept, D3DTexture_GetLevelDesc's jmp to PixelJar::Get2DSurfaceDesc) at the one site whose jmp reaches
    that symbol's placed address; a longer section where at most ANCHORED_FRACTION of its unmasked bytes differ (a
    QFE between two XDKs moved more of its structure offsets than the fuzzy pass allows) and every relocation whose
    symbol is placed reaches it, at least one does, and no other site fits as well. Identical code is identical
    behaviour, so two names that fit one site are both bound there. A thunk's target must be a placed section's own
    name (its votes 100 or more), not where a relocation of another section reaches. A section placed inside the
    longer one is a coincidence of a few bytes, as in match_version (cmd_match drops it). `thunks_only`: the jump
    thunks alone (a title of one XDK, whose own signatures fit, still has its thunks unplaced: they are
    under the placing passes' 24 bytes; Midnight Club 3's GetLevelDesc ran as translated code on the replacement's
    texture)."""
    execs = [s for s in xbe.sections if s["flags"] & 4]
    own = [s for s in execs if own_section(s["name"])]
    named = {n for sg, _va, _d in entries for n in sg.public}
    spans = sorted((va, va + sg.size) for sg, va, _d in entries)
    thunk_sites = {}
    out = []
    for t in sorted(tried, key=lambda t: -t["fraction"]):
        for sg in t["sigs"]:
            if not sg.public or any(n in named for n in sg.public):
                continue
            rel = [(off, typ, sym, add) for off, typ, sym, add in sg.relocs if sym in symva]
            if (sg.size <= 16 and sg.code[:1] == b"\xe9" and len(sg.relocs) == 1 and rel
                    and rel[0][0] == 1 and rel[0][1] == REL_REL32):
                want, votes = best_vote(symva[rel[0][2]])
                if votes < 100:  # (the jmp's target must be a placed section's own name, not a relocation's guess)
                    continue
                hits = []
                for s in own:
                    data = s["data"]
                    p = data.find(b"\xe9")
                    while p >= 0:
                        va = s["va"] + p
                        if (sg.diffs(data, p, 0) == 0 and reloc_target(xbe, REL_REL32, va + 1, rel[0][3]) == want
                                and (va in thunk_sites or not overlaps(spans, va, va + sg.size))):
                            hits.append(va)
                        p = data.find(b"\xe9", p + 1)
                if len(hits) == 1:
                    va = hits[0]
                    out.append((t["version"], (sg, va, 0)))
                    named.update(sg.public)
                    if va not in thunk_sites:
                        thunk_sites[va] = sg
                        spans.append((va, va + sg.size))
                        spans.sort()
                continue
            if thunks_only or sg.size < FUZZY_MIN or sg.unmasked < FUZZY_MIN // 2 or not rel:
                continue
            limit = int(sg.unmasked * ANCHORED_FRACTION)
            best = []
            for s in own:
                data = s["data"]
                votes = {}
                for o in range(0, sg.size - 8, 2):
                    if sum(sg.mask[o:o + 8]) != 8:
                        continue
                    needle = sg.code[o:o + 8]
                    p = data.find(needle)
                    n = 0
                    while p >= 0 and n < 16:
                        votes[p - o] = votes.get(p - o, 0) + 1
                        p = data.find(needle, p + 1)
                        n += 1
                for start, nv in votes.items():
                    va = s["va"] + start
                    if start < 0 or overlaps([(a, b) for a, b in spans if not (va < a and b <= va + sg.size)], va,
                                             va + sg.size):  # (one vote: the relocations decide)
                        continue
                    d = sg.diffs(data, start, limit)
                    if d <= limit:
                        agree, disagree = reloc_score(xbe, sg, va, symva)
                        if disagree == 0 and agree > 0:
                            best.append((d, va))
            best.sort()
            if best and (len(best) == 1 or best[0][0] < best[1][0]):
                d, va = best[0]
                out.append((t["version"], (sg, va, d)))
                named.update(sg.public)
                spans.append((va, va + sg.size))
                spans.sort()
    return out


REF_REGION = 1024  # bytes of a call target's code the references pass reads at most


def referenced_entries(xbe, tried, entries, symva):
    """[(version, (sig, va, 0))]: the title's calls into the library's own section that reach no placed function,
    placed by the data they reference. The target (a call rel32 from the title's code, 16-byte aligned as the
    library's functions are) holds, up to the next placed function or target, every address a public section's
    relocations reach with an offset (D3D__TextureState + 4 x D3DTSS_TEXCOORDINDEX: a field, not the array's start);
    bound when that is the only unplaced public function that fits the target and the target the only one it fits
    (JSRF's 4134 SetTextureState_TexCoordIndex was rewritten from 3911's and again for 4361's)."""
    own = [s for s in xbe.sections if (s["flags"] & 4) and own_section(s["name"])]
    if not own:
        return []
    named = {n for sg, _va, _d in entries for n in sg.public}
    starts = {va for _sg, va, _d in entries}
    targets = set()
    for s in xbe.sections:
        if not (s["flags"] & 4) or own_section(s["name"]):
            continue
        data = s["data"]
        p = data.find(b"\xe8")
        while 0 <= p <= len(data) - 5:
            t = (s["va"] + p + 5 + struct.unpack_from("<i", data, p + 1)[0]) & 0xFFFFFFFF
            if t % 16 == 0 and any(o["va"] <= t < o["va"] + len(o["data"]) for o in own):
                targets.add(t)
            p = data.find(b"\xe8", p + 1)
    cands = sorted(t for t in targets if t not in starts)
    bounds = sorted(starts | targets)
    words = {}
    for t in cands:
        s = xbe.section_of(t)
        end = min([b for b in bounds if b > t] + [t + REF_REGION, s["va"] + len(s["data"])])
        region = s["data"][t - s["va"]:end - s["va"]]
        words[t] = {struct.unpack_from("<I", region, i)[0] for i in range(len(region) - 3)}
    fits = {}  # target -> [(version, sig)]
    for t in sorted(tried, key=lambda t: -t["fraction"]):
        for sg in t["sigs"]:
            if not sg.public or any(n in named for n in sg.public):
                continue
            need = set()
            for _off, typ, sym, add in sg.relocs:
                if typ == REL_DIR32 and add != 0 and sym in symva:
                    va, _n = best_vote(symva[sym])
                    need.add((va + add) & 0xFFFFFFFF)
            if not need:
                continue
            hit = [c for c in cands if need <= words[c]]
            if len(hit) == 1:
                fits.setdefault(hit[0], []).append((t["version"], sg))
    out = []
    for c, f in sorted(fits.items()):
        names = {n for _v, sg in f for n in sg.public}
        if len(names) == 1 and not names & named:
            out.append((f[0][0], (f[0][1], c, 0)))
            named.update(names)
    return out


def cmd_match(args):
    xbe = Xbe(args.xbe)
    d3d = [lib for lib in xbe.libs if lib["name"].upper() == "D3D8"]
    ltcg = [lib for lib in xbe.libs if lib["name"].upper() == "D3D8LTCG"]
    if not d3d and ltcg:
        ltcg_match(args, xbe, ltcg[0], args.sigs)
        return
    if not d3d:
        fail(f"{args.xbe}: no D3D8 in its library version table")
    d3d = d3d[0]
    have = sorted(int(m.group(1)) for p in Path(args.sigs).glob("d3d8_*.json")
                  for m in [re.match(r"d3d8_(\d+)\.json$", p.name)] if m)
    if not have:
        fail(f"{args.sigs}: no d3d8_<build>.json")
    if args.version:
        order = [args.version]
    else:
        below = [b for b in have if b <= d3d["build"]]
        first = below[-1] if below else have[0]
        i = have.index(first)
        order = [first] + [have[j] for j in (i - 1, i + 1) if 0 <= j < len(have)]
    tried = []
    for k, ver in enumerate(order):
        sigs = load_sigs(Path(args.sigs) / f"d3d8_{ver}.json")
        placed = match_version(xbe, sigs)
        searchable = sum(1 for s in sigs if s.size >= 24)
        found = sum(1 for i in placed if sigs[i].size >= 24)
        tried.append({"version": ver, "placed": len(placed), "fraction": round(found / max(1, searchable), 3),
                      "sigs": sigs, "map": placed})
        print(f"version {ver}: {len(placed)} sections placed "
              f"({sum(1 for v in placed.values() if v[1])} fuzzy), {found}/{searchable} of 24 bytes or more")
        if k == 0 and tried[0]["fraction"] >= POOR_MATCH:
            break
    best = max(tried, key=lambda t: (t["fraction"], t["version"] == order[0]))
    sigs, placed, ver = best["sigs"], best["map"], best["version"]
    if ver != order[0]:
        print(f"warning: the signatures of {ver} match better than {order[0]}'s", file=sys.stderr)
    entries = [(sigs[idx], va, d) for idx, (va, d) in placed.items()]
    added = neighbour_entries(best, tried, entries)
    if added:
        print(f"{len(added)} more sections placed exactly by the neighbours' signatures "
              f"({', '.join(sorted(set(str(v) for v, _sg in added)))})")
        entries += [(sg, va, 0) for _v, (sg, va) in added]

    fn_names = known_fn_names()
    symva = resolve_symbols(xbe, sigs, placed)
    if len(tried) > 1:  # (a build its own version's signatures fit poorly; a good fit is kept as it was)
        anchored = anchored_entries(xbe, tried, entries, symva)
        if anchored:
            print(f"{len(anchored)} more public functions placed by their relocations")
            entries += [e for _v, e in anchored]
            spans = sorted((va, va + sg.size) for sg, va, _d in entries)
            entries = [e for e in entries if not inside(spans, e[1])]
    else:  # (the jump thunks, exact by construction: their target placed, their one site)
        thunks = anchored_entries(xbe, tried, entries, symva, thunks_only=True)
        if thunks:
            print(f"{len(thunks)} more public functions placed as jump thunks "
                  f"({', '.join(sorted(n for _v, e in thunks for n in e[0].public))})")
            entries += [e for _v, e in thunks]
    # (every title, a good fit too: a QFE rewrote a few functions its version's signatures then miss, 3925's
    # SetRenderState_MultiSampleType in Halo and DOA3, which the game's own code would run on the replacement's device)
    referenced = referenced_entries(xbe, tried, entries, symva)
    if referenced:
        print(f"{len(referenced)} more public functions placed by the data they reference "
              f"({', '.join(sorted(n for _v, e in referenced for n in e[0].public))})")
        entries += [e for _v, e in referenced]
    globals_ = {}
    for key, names in GLOBALS.items():
        for n in names:
            if n in symva:
                va, votes = best_vote(symva[n])
                globals_[key] = {"symbol": n, "va": va, "votes": votes,
                                 "others": {f"0x{a:08X}": c for a, c in symva[n].items() if a != va}}
                break
    funcs, public = [], {}
    for sg, va, d in sorted(entries, key=lambda e: e[1]):
        funcs.append({"va": f"0x{va:08X}", "size": sg.size, "obj": sg.obj, "names": [n for _o, n in sg.names],
                      "diffs": d, "match": "fuzzy" if d else "exact"})
        for name in sg.public:
            if name in fn_names:
                public.setdefault(va, []).append(name)
    # A public function placed at two sites is not bound (it cannot be told which is the title's).
    seen = {}
    for va, names in public.items():
        for n in names:
            seen.setdefault(n, []).append(va)
    dup = {n for n, v in seen.items() if len(v) > 1}
    bind = {va: sorted(set(n for n in names if n not in dup)) for va, names in public.items()}
    bind = {va: n for va, n in bind.items() if n}

    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    g = {k: v["va"] for k, v in globals_.items()}
    m = {"xbe": str(xbe.path), "d3d8": d3d, "libraries": xbe.libs, "signatures": ver,
         "tried": [{k: t[k] for k in ("version", "placed", "fraction")} for t in tried],
         "globals": {k: dict(v, va=f"0x{v['va']:08X}") for k, v in globals_.items()},
         "symbols": {n: f"0x{best_vote(v)[0]:08X}" for n, v in sorted(symva.items())},
         "public": {f"0x{va:08X}": n for va, n in sorted(bind.items())},
         "public_ambiguous": sorted(dup), "functions": funcs}
    (out / "d3d8_map.json").write_text(json.dumps(m, indent=1) + "\n")
    lines = ["// Generated by xbox/d3d8/tools/xdk_d3d8.py match (a title's build only: never commit it).",
             f"// {xbe.path.name}: D3D8 {d3d['version']} QFE {d3d['qfe']}; signatures of XDK {ver}; "
             f"{len(bind)} public functions bound.",
             '#include "xbox/d3d8/guest.h"', "",
             "const WlD3d8Binding wl_d3d8_binding = {"
             f"{d3d['build']}u, 0x{g.get('render_state', 0):08X}u, 0x{g.get('texture_state', 0):08X}u, "
             f"0x{g.get('dirty_flags', 0):08X}u, 0x{g.get('device', 0):08X}u, 0x{g.get('index_data', 0):08X}u, "
             f"{ver}u, 0u, 0u}};",  # (table_build: the signatures' XDK; flags, device_bytes: none)
             # (D3D__StateBlockDirty for the state blocks, guest_sb.c; a global of its own, not a field)
             f"uint32_t wl_d3d8_state_block_dirty_va = 0x{g.get('state_block_dirty', 0):08X}u;", ""]
    for va, names in sorted(bind.items()):
        also = f" // also {', '.join(names[1:])}" if len(names) > 1 else ""
        lines += [f"extern void sub_{va:08X}_gen(void);",
                  f"void sub_{va:08X}(void) {{ wl_d3d8_guest_call(WL_D3D8_FN_{names[0]}, sub_{va:08X}_gen); }}{also}"]
    bind_c = out / "d3d8_bind.c"
    bind_c.write_text("\n".join(lines) + "\n")
    manual = {f"0x{va:08X}": f"sub_{va:08X}" for va in sorted(bind)}
    (out / "d3d8_manual.json").write_text(json.dumps(manual, indent=1) + "\n")
    frag = {"manual_functions": "d3d8_manual.json",
            "recomp_args": ["--exclude-manual", str(bind_c.resolve())],
            "seed_functions": [f"0x{va:08X}" for va in sorted(bind)]}
    (out / "d3d8_recomp.json").write_text(json.dumps(frag, indent=1) + "\n")
    nfuzzy = sum(1 for f in funcs if f["diffs"])
    print(f"D3D8 {d3d['version']} QFE {d3d['qfe']}: signatures {ver}, {len(funcs)} functions placed ({nfuzzy} fuzzy), "
          f"{len(bind)} public bound, {len(dup)} public ambiguous")
    for k in GLOBALS:
        if k in globals_:
            print(f"  {k}: {globals_[k]['symbol']} = 0x{globals_[k]['va']:08X} ({globals_[k]['votes']} votes)")
        else:
            print(f"  {k}: not found")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("names", help="regenerate xdk_names.h and xdk/")
    p.add_argument("--xdks", required=True)
    p.add_argument("--out", default=str(D3D8_DIR))
    p = sub.add_parser("sigs", help="the signature database")
    p.add_argument("--xdks", required=True)
    p.add_argument("--out", required=True)
    p = sub.add_parser("match", help="a title's binding")
    p.add_argument("xbe")
    p.add_argument("--sigs", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--version", type=int, default=0)
    p.add_argument("--ltcg", default="", help="an LTCG title's overrides (places, argument maps, internals)")
    args = ap.parse_args(argv)
    {"names": cmd_names, "sigs": cmd_sigs, "match": cmd_match}[args.cmd](args)


if __name__ == "__main__":
    main()
