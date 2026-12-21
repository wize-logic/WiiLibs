#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""XAPI's functions the runtime replaces natively, found in a title by the XDK's signatures and bound by address.

Standard library only; run it under `python3 -I`. A sibling of xbox/d3d8/tools/xdk_d3d8.py (whose COFF, archive and
XBE readers it uses). Two commands:

    sigs --xdks XDKS.json --out SIGDIR
        Per version, the code sections of xapilib.lib that define the functions below, with the bytes under
        relocations masked and the relocations' symbol names, as SIGDIR/xapi_<build>.json. XDK bytes: never committed.

    match XBE --sigs SIGDIR --out OUTDIR [--version BUILD]
        Reads the XBE's library version table (XAPILIB's build), chooses the signatures (the newest version at or below
        it, the others after), places each function exactly (relocations masked; one site, its kernel imports the right
        ordinals), reads what the replacement needs from the title's bytes under the relocations (the image's
        _tls_index, the TLS offsets of XapiCurrentFiber and XapiThreadFiberData), and writes OUTDIR/xapi_bind.c (one
        `void sub_X(void)` per bound function, calling xbox/kernel/xapi_fiber.h) and OUTDIR/xapi_manual.json (the title
        config's manual_functions: their bodies are not generated). Nothing is written when no function is found.
        A title's: never committed.

The functions: XAPI's fibers (ConvertThreadToFiber, CreateFiber, SwitchToFiber, DeleteFiber). XAPI's SwitchToFiber
loads esp from the other fiber and returns on its stack, which recompiled code cannot do (its frames are the host's);
xbox/kernel/xapi_fiber.c gives each fiber a host context of its own instead (xbox/runtime/thread.h, "Fibers").
GetCurrentFiber and GetFiberData are macros over the TLS variable XapiCurrentFiber: the title reads it inline, and the
replacement keeps it as XAPI does.
"""

import argparse
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "d3d8" / "tools"))
import xdk_d3d8 as xd  # noqa: E402  (the COFF, archive and XBE readers, Sig)

# The functions, by their decorated names, and the replacement's entry points (xbox/kernel/xapi_fiber.h).
FUNCS = {
    "_ConvertThreadToFiber@4": "wl_xapi_ConvertThreadToFiber",
    "_CreateFiber@12": "wl_xapi_CreateFiber",
    "_SwitchToFiber@4": "wl_xapi_SwitchToFiber",
    "_DeleteFiber@4": "wl_xapi_DeleteFiber",
}
# The kernel imports a function's relocation names, by their ordinals (xbox/kernel/exports.inc).
KERNEL = {"__imp__MmCreateKernelStack@8": 169, "__imp__MmDeleteKernelStack@8": 170}
XBE_KEYS = (0x5B6D40B6, 0xEFB1F152)  # the kernel thunk address's XOR keys: retail, debug


def fail(msg):
    print(f"xdk_xapi: {msg}", file=sys.stderr)
    sys.exit(1)


def cmd_sigs(args):
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    for build, d in xd.load_xdks(args.xdks):
        try:
            lib = xd.find_in(d, "lib", "xapilib.lib")
        except SystemExit:
            continue
        funcs = []
        for member, secs in xd.read_archive(lib):
            for sec in secs:
                if not sec.flags & xd.SCN_CNT_CODE or not sec.data:
                    continue
                names = sorted({(val, name) for name, val, _s, typ, cls in sec.symbols
                                if cls in (2, 3) and (typ & 0xF0) == 0x20})
                if not any(o == 0 and n in FUNCS for o, n in names):
                    continue
                relocs = []
                for off, typ, sym in sec.relocs:
                    w = xd.REL_WIDTH.get(typ)
                    if w is None or off + w > len(sec.data):
                        fail(f"{lib}:{member}: relocation type {typ:#x} at {off}")
                    add = int.from_bytes(sec.data[off:off + w], "little", signed=(typ == xd.REL_REL32))
                    relocs.append([off, typ, sym, add])
                funcs.append({"obj": member, "sec": sec.index, "names": [[o, n] for o, n in names],
                              "code": sec.data.hex(), "relocs": relocs})
        if not funcs:
            continue
        path = out / f"xapi_{build}.json"
        path.write_text(json.dumps({"build": build, "lib": str(lib), "funcs": funcs}, separators=(",", ":")))
        print(f"{build}: {len(funcs)} functions -> {path}")


def kernel_thunks(xbe):
    """{thunk slot VA: ordinal} of the XBE's kernel import table (empty when its address decodes to no section)."""
    raw = struct.unpack_from("<I", xbe.blob, 0x158)[0]
    for key in XBE_KEYS:
        va = raw ^ key
        if xbe.section_of(va) is None:
            continue
        slots = {}
        for i in range(512):
            v = xbe.rd32(va + 4 * i)
            if v is None or v == 0:
                break
            slots[va + 4 * i] = v & 0x7FFFFFFF
        return slots
    return {}


def place(xbe, sg, thunks):
    """The VAs where `sg` matches exactly (relocations masked) and its kernel imports name the right ordinals."""
    execs = [s for s in xbe.sections if s["flags"] & 4]
    a0, alen = sg.anchor
    if alen < xd.ANCHOR_MIN:
        return []
    needle = sg.code[a0:a0 + alen]
    hits = []
    for s in execs:
        data = s["data"]
        p = data.find(needle)
        while p >= 0 and len(hits) < 64:
            start = p - a0
            if start >= 0 and sg.diffs(data, start, 0) == 0:
                va = s["va"] + start
                if all(thunks.get(xbe.rd32(va + off)) == KERNEL[sym]
                       for off, _t, sym, _a in sg.relocs if sym in KERNEL):
                    hits.append(va)
            p = data.find(needle, p + 1)
    return hits


def reloc_value(xbe, sg, va, sym):
    """The title's dword under `sg`'s relocation of `sym` at its site `va` (None: no such relocation)."""
    for off, _typ, s, _add in sg.relocs:
        if s == sym:
            return xbe.rd32(va + off)
    return None


def cmd_match(args):
    xbe = xd.Xbe(args.xbe)
    sigdir = Path(args.sigs)
    files = sorted(sigdir.glob("xapi_*.json"), key=lambda p: int(p.stem.split("_")[1]))
    if not files:
        fail(f"no XAPI signatures in {sigdir} (xdk_xapi.py sigs)")
    lib = next((l for l in xbe.libs if l["name"].upper() == "XAPILIB"), None)
    build = args.version or (lib["build"] if lib else 0)
    builds = [int(p.stem.split("_")[1]) for p in files]
    below = [b for b in builds if b <= build] if build else []
    order = ([max(below)] if below else []) + sorted((b for b in builds if not below or b != max(below)), reverse=True)
    thunks = kernel_thunks(xbe)
    found, used = {}, None
    for b in order:
        for sg in xd.load_sigs(sigdir / f"xapi_{b}.json"):
            name = next((n for o, n in sg.names if o == 0 and n in FUNCS), None)
            if name is None or name in found:
                continue
            hits = place(xbe, sg, thunks)
            if len(hits) == 1:
                found[name] = (hits[0], sg, b)
                used = used or b
        if len(found) == len(FUNCS):
            break
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    for f in ("xapi_bind.c", "xapi_manual.json"):
        (out / f).unlink(missing_ok=True)
    if not found:
        print(f"{xbe.path.name}: XAPILIB {build or '?'}: no fiber function found: nothing bound")
        return 0
    if "_SwitchToFiber@4" not in found:
        print(f"{xbe.path.name}: fiber functions without SwitchToFiber ({', '.join(sorted(found))}): nothing bound")
        return 0
    sw_va, sw, _b = found["_SwitchToFiber@4"]
    tls_index = reloc_value(xbe, sw, sw_va, "__tls_index")
    current = reloc_value(xbe, sw, sw_va, "_XapiCurrentFiber")
    thread_data = 0xFFFFFFFF
    if "_ConvertThreadToFiber@4" in found:
        cv_va, cv, _b = found["_ConvertThreadToFiber@4"]
        v = reloc_value(xbe, cv, cv_va, "_XapiThreadFiberData")
        thread_data = v if v is not None else thread_data
        if reloc_value(xbe, cv, cv_va, "_XapiCurrentFiber") != current:
            fail("ConvertThreadToFiber and SwitchToFiber disagree on XapiCurrentFiber")
    if tls_index is None or current is None:
        fail("SwitchToFiber's signature has no __tls_index or XapiCurrentFiber relocation")
    lines = [
        "// Generated by xbox/tools/xdk_xapi.py match (a title's build only: never commit it).",
        f"// {xbe.path.name}: XAPILIB {build or '?'}; signatures of XDK {used}; {len(found)} fiber functions bound.",
        '#include "xbox/kernel/xapi_fiber.h"',
        "",
        f"static const WlXbXapiFibers xapi = {{{used}u, 0x{tls_index:08X}u, 0x{current:X}u, 0x{thread_data:X}u}};",
        "",
    ]
    manual = {}
    for name in FUNCS:
        if name not in found:
            continue
        va = found[name][0]
        sub = f"sub_{va:08X}"
        manual[f"0x{va:08X}"] = sub
        lines.append(f"void {sub}(void) {{ {FUNCS[name]}(&xapi); }} // {name.lstrip('_').split('@')[0]}")
    (out / "xapi_bind.c").write_text("\n".join(lines) + "\n")
    (out / "xapi_manual.json").write_text(json.dumps(manual, indent=1) + "\n")
    print(f"{xbe.path.name}: XAPILIB {build or '?'}: {len(found)} fiber functions bound (signatures of {used}): "
          + ", ".join(f"{n.lstrip('_').split('@')[0]} 0x{v[0]:08X}" for n, v in found.items()))
    return 0


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("sigs", help="the signature database")
    s.add_argument("--xdks", required=True)
    s.add_argument("--out", required=True)
    s = sub.add_parser("match", help="a title's binding")
    s.add_argument("xbe")
    s.add_argument("--sigs", required=True)
    s.add_argument("--out", required=True)
    s.add_argument("--version", type=int, default=0)
    a = p.parse_args(argv)
    return cmd_sigs(a) if a.cmd == "sigs" else cmd_match(a)


if __name__ == "__main__":
    sys.exit(main() or 0)
