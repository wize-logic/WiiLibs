#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The console's transform unit against the SDK's model, case by case and variant by variant (xbox/tests/gpu/gxxf.h).

    gxxf_compare.py CONSOLE.bin DIR [--case NAME ...] [--colour N] [--depth N] [--show N]

CONSOLE.bin is wl_gxconf_gxxf.dol's file (sd:/gxconf/gxxf.bin), DIR the folder of test_xbox_gxxf's predictions
(gxxf_v0.bin .. gxxf_v7.bin: one a variant of the model, WLT_XF_V_* bits: INTEGER the lit channel in integers as
GX.pdf Eq. 6-6 writes it, LIGHT20 the lights' parameters in 20-bit floats, PAIRWISE a matrix row's dot product
summed in pairs). Both files are gxconf.h's: each case a grid of points, one sample a point (its cell i, j at EFB
pixel 64 + 8 i, 32 + 8 j). For each case: the variants that match it best (fewest samples drawn by one side only,
then fewest colours beyond --colour, default 0, then fewest depths beyond --depth, default 0, in 24-bit units),
whether the variants differ at all in that case, and against the best variant the counts and the first --show
(default 4) samples that differ, decoded: the depth as the eye-space z the orthographic readout maps to it
(z' = depth / (2^24 - 1) - 1), the colour as it is (a channel's readout) and, in a case that reads texture
coordinates, as 256 s and 256 t (red the texel floor(256 s), blue the bilinear fraction of 256 s, green
floor(256 t)). A point the model has no prediction for (drawn magenta: a texture coordinate not finite or beyond
GX's +-64K texels) is counted, not compared. At the end, for each variant, the cases it matches. A case the console did not finish (its GPU
timed out) or did not reach (the file ends before it: a hang) is said so. Exit 0 when one variant matches every
case, 1 when none does, 2 on a bad file.

--selftest DIR: the tool's own check over the predictions (ctest): v0 against itself is the same in every case,
and v0 against v1 (INTEGER) differs in lit_matamb, where v1's file is matched best by v1.
"""
import argparse
import io
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gxconf_compare import F_RESET, F_TIMEOUT, read  # noqa: E402

VARIANTS = 8
BITS = ("INTEGER", "LIGHT20", "PAIRWISE")
FILE_PLATFORM = 0x100
CONSOLE_PLATFORM = 1
DEPTH_ONE = (1 << 24) - 1
# a point the model gives no prediction (a texture coordinate not finite or beyond GX's +-64K texels): magenta
NO_PREDICTION = 0xFF00FFFF
# the cases that read texture coordinates (WLT_RO_TEX0 + n) in some or all of their points
TEXCOORD_CASES = {"tex_mtx", "nrm_formats", "tex_formats", "index", "tg_normalize", "tg_mtx2x4", "tg_mtx3x4",
                  "tg_post", "tg_sphere", "tg_emboss", "tg_srtg", "tg_inputs", "tg_q", "nan_tex"}


def variant_name(v):
    names = [b for i, b in enumerate(BITS) if v & (1 << i)]
    return f"v{v} ({'+'.join(names) if names else 'float'})"


def channels(rgba):
    return [(rgba >> s) & 0xFF for s in (24, 16, 8, 0)]


def compare(con, pred, colour_tol, depth_tol):
    """the numbers of one case against one prediction: a dict"""
    r = {"con_only": 0, "pred_only": 0, "colour": 0, "depth": 0, "colour_max": 0, "depth_max": 0, "first": [],
         "unpredicted": 0}
    for i, ((ca, za), (pa, zp)) in enumerate(zip(con.samples, pred.samples)):
        dc, dp = con.drawn(i), pred.drawn(i)
        bad = False
        if dp and pa == NO_PREDICTION:
            r["unpredicted"] += 1
        elif dc and dp:
            d = max(abs(a - b) for a, b in zip(channels(ca), channels(pa)))
            dz = abs(za - zp)
            r["colour_max"] = max(r["colour_max"], d)
            r["depth_max"] = max(r["depth_max"], dz)
            if d > colour_tol:
                r["colour"] += 1
                bad = True
            if dz > depth_tol:
                r["depth"] += 1
                bad = True
        elif dc:
            r["con_only"] += 1
            bad = True
        elif dp:
            r["pred_only"] += 1
            bad = True
        if bad and len(r["first"]) < 64:
            r["first"].append(i)
    r["score"] = (r["con_only"] + r["pred_only"], r["colour"], r["depth"])
    r["same"] = r["score"] == (0, 0, 0)
    return r


def texcoord(rgba):
    """(256 s mod 256, 256 t mod 256) from the readout's two maps"""
    red, green, blue, _ = channels(rgba)
    f = blue / 255.0 if red % 2 == 0 else 1.0 - blue / 255.0
    return red + f, green


def describe(case, i, rgba, z):
    if not case.drawn(i):
        return "not drawn"
    s = f"{rgba:08x} depth {z:06x} (z' {z / DEPTH_ONE - 1.0:+.7f})"
    if case.name in TEXCOORD_CASES:
        s256, t256 = texcoord(rgba)
        s += f" 256s~{s256:.2f} 256t~{t256}"
    return s


def load(dirpath):
    preds = []
    for v in range(VARIANTS):
        path = os.path.join(dirpath, f"gxxf_v{v}.bin")
        f = read(path)
        if f[0] != FILE_PLATFORM + v:
            raise ValueError(f"{path}: platform word {f[0]:#x}, not {FILE_PLATFORM + v:#x}")
        preds.append(f)
    return preds


def report(con_file, preds, names, colour_tol, depth_tol, show, out):
    """the number of variants that match every case (all of them over cases both have)"""
    _, _, _, ccases, corder, ended = con_file
    porder = preds[0][4]
    matched = [[] for _ in range(VARIANTS)]
    total = 0
    for name in porder:
        if names and name not in names:
            continue
        if name not in ccases:
            print(f"{name}: NOT REACHED (the console's file ends before it)", file=out)
            continue
        total += 1
        con = ccases[name]
        rs = [compare(con, p[3][name], colour_tol, depth_tol) for p in preds]
        best = min(r["score"] for r in rs)
        winners = [v for v in range(VARIANTS) if rs[v]["score"] == best]
        one_answer = all(p[3][name].samples == preds[0][3][name].samples for p in preds)
        for v in range(VARIANTS):
            if rs[v]["same"]:
                matched[v].append(name)
        r = rs[winners[0]]
        tag = "SAME" if r["same"] else "DIFFERS"
        flag = (", GPU TIMEOUT" if con.flags & F_TIMEOUT else "") + \
            (", AFTER A GPU RESET" if con.flags & F_RESET else "")
        which = "every variant (the model has one answer)" if one_answer else \
            ", ".join(variant_name(v) for v in winners)
        unpredicted = f" ({r['unpredicted']} points without a prediction)" if r["unpredicted"] else ""
        print(f"{name}: {tag}{flag}: best {which}{unpredicted}", file=out)
        if not r["same"]:
            print(f"    {r['con_only']} drawn by the console alone, {r['pred_only']} by the model alone, "
                  f"{r['colour']} colours (max {r['colour_max']}), {r['depth']} depths (max {r['depth_max']}) "
                  f"differ of {len(con.samples)}", file=out)
            pred = preds[winners[0]][3][name]
            for i in r["first"][:show]:
                (ca, za), (pa, zp) = con.samples[i], pred.samples[i]
                x, y = con.pixel(i)
                print(f"    cell {i % con.cw},{i // con.cw} (pixel {x},{y})", file=out)
                print(f"      console {describe(con, i, ca, za)}", file=out)
                print(f"      model   {describe(pred, i, pa, zp)}", file=out)
    print(f"{total} cases read{'' if ended else ' (the file has no end: the run stopped)'}", file=out)
    full = 0
    for v in range(VARIANTS):
        print(f"  {variant_name(v)}: {len(matched[v])} of {total} cases the same", file=out)
        full += 1 if total and len(matched[v]) == total else 0
    return full


def selftest(dirpath):
    preds = load(dirpath)
    quiet = io.StringIO()
    v0 = preds[0]
    # v0 against itself (its file as the console's): every case the same, v0 among the best everywhere
    for name in v0[4]:
        r = compare(v0[3][name], v0[3][name], 0, 0)
        if not r["same"]:
            print(f"selftest: v0 against itself differs in {name}")
            return 1
    if report(v0, preds, None, 0, 0, 0, quiet) == 0:
        print("selftest: no variant matches v0's own file in every case")
        return 1
    r = compare(v0[3]["lit_matamb"], preds[1][3]["lit_matamb"], 0, 0)
    if r["same"]:
        print("selftest: v0 and v1 (INTEGER) are the same in lit_matamb")
        return 1
    v1 = preds[1]
    rs = [compare(v1[3]["lit_matamb"], p[3]["lit_matamb"], 0, 0) for p in preds]
    if not rs[1]["same"] or rs[0]["same"]:
        print("selftest: v1's lit_matamb is not matched by v1 alone among v0 and v1")
        return 1
    distinct = sum(1 for name in v0[4] if any(p[3][name].samples != v0[3][name].samples for p in preds))
    print(f"selftest: {len(v0[4])} cases, {distinct} of them differ between the variants; "
          f"v0 and v1 differ in lit_matamb in {r['colour'] + r['depth'] + r['con_only'] + r['pred_only']} samples")
    return 0


def main(argv):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("console", nargs="?")
    p.add_argument("dir")
    p.add_argument("--case", action="append", metavar="NAME")
    p.add_argument("--colour", type=int, default=0, help="colour tolerance (default 0)")
    p.add_argument("--depth", type=int, default=0, help="depth tolerance in 24-bit units (default 0)")
    p.add_argument("--show", type=int, default=4)
    p.add_argument("--selftest", action="store_true")
    a = p.parse_args(argv)
    try:
        if a.selftest:
            return selftest(a.dir)
        if a.console is None:
            p.error("the console's file is needed")
        con, preds = read(a.console), load(a.dir)
        if con[0] != CONSOLE_PLATFORM:
            print(f"gxxf_compare: {a.console}: platform word {con[0]:#x}: not the console's", file=sys.stderr)
    except (OSError, ValueError, struct.error) as e:
        print(f"gxxf_compare: {e}", file=sys.stderr)
        return 2
    return 0 if report(con, preds, a.case, a.colour, a.depth, a.show, sys.stdout) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
