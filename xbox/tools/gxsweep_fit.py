#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""GX's exact formulas from the sweeps (xbox/tests/gpu/gxsweep.h): the console's file read against the design.

    gxsweep_fit.py RESULT.bin DESIGN.txt [--host HOST.bin] [--out REPORT.txt] [--only SECTION ...]
    gxsweep_fit.py --selftest HOST.bin DESIGN.txt

RESULT.bin is wl_gxconf_gxsweep.dol's file (sd:/gxconf/gxsweep.bin), or the host's prediction (test_xbox_gxsweep:
gxsweep_hw.bin); DESIGN.txt test_xbox_gxsweep's design file (every draw's state and vertices). --host puts the
host prediction's numbers beside the console's where a section has them. Sections:

  coverage  the coverage model: the subpixel grid the vertices are snapped to (none, 1/4 .. 1/16, floored or
            rounded), the sample point (sx, sy) in 96ths of a pixel, the transform's arithmetic (float32 as GX's
            transform unit is modelled, or exact) and the rule for a sample exactly on an edge (top-left, its
            opposite, both, neither), fitted to edge_slant_x/_y and edge_phase, then the ties of fill_ties and
            the viewports of viewport_frac checked under it; each sweep's misses for the best models and for
            gxsoft's (sample 7/12, no grid, exact, top-left)
  edges     the slanted edges' crossings: for each phase k/96, where the console's edge crosses the sample (from
            the drawn rows), against the phase: the snap's staircase in plain numbers
  depth     depth_ortho and depth_persp: the plane GX draws in each cell against the exact plane through the
            vertices; the depth's sample point and rounding fitted (with and without the coverage's snap); the
            slopes' relative error and the residual, by slope, base and phase set
  xf        depth_xf: the depth of a flat square at 48 w, sent as eye-space positions (the processor's product)
            and through the position matrix, for three cameras; the transform unit's eye-space Z read back
  guard     guard_end and guard_end_y: per band (far end at 1.5 .. 16 w) the colour error's slope along the band,
            red (a clip point half way between steps) against green (on a step): where true clipping starts
  far       clip_far: per band (far end at 3 .. 1e36 w) the drawn edges against the exact ones (pixels missed and
            extra, the edge's deviation at both ends of the screen) and the colours
  near      clip_near: per band (a corner at w -k) the near cut's column against the exact one, the depth and
            colour along the band against the exact depth and HW2 errata 1.2's colours (held, wrapped) and the
            perspective-correct ones
  scissor   the scissor boxes drawn against those asked for

The file it writes (--out, else stdout) is plain text, a FORMULAS block at the end. --selftest: on the host's
prediction the tool must find gxsoft's own formulas (ctest xbox_gxsweep_fit). Needs numpy.
"""
import argparse
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gxconf_compare  # noqa: E402  (the file reader)

F32 = np.float32
ZMAX = 16777215.0
OFF = 342.0
# exact coordinates: units of 1/(96 * 2^14) of a pixel (every float32 below 2048 at 2^-14 and every 96th whole)
U = 96 * 16384


# ---- the design ------------------------------------------------------------------------------------------

class Draw:
    def __init__(self, case, proj, ortho, matrix, vp, sc, blend, tag, verts):
        self.case, self.proj, self.ortho, self.matrix = case, proj, ortho, matrix
        self.vp, self.sc, self.blend, self.verts = vp, sc, blend, verts
        self.tag = {}
        for item in tag.split():
            if "=" in item:
                k, v = item.split("=", 1)
                try:
                    self.tag[k] = float(v) if any(c in v for c in ".e") else int(v)
                except ValueError:
                    self.tag[k] = v


def read_design(path):
    """{case name: [Draw]}"""
    cases, cur, state = {}, None, {}
    with open(path) as f:
        lines = f.read().split("\n")
    i = 0
    while i < len(lines):
        ln = lines[i].split()
        i += 1
        if not ln:
            continue
        t = ln[0]
        if t == "C":
            cur = ln[2]
            cases[cur] = []
        elif t == "P":
            state["proj"] = np.array([float(x) for x in ln[1:17]]).reshape(4, 4)
            state["ortho"] = ln[17] == "1"
        elif t == "M":
            state["matrix"] = None if ln[1] == "-" else np.array([float(x) for x in ln[1:13]]).reshape(3, 4)
        elif t == "VP":
            state["vp"] = [float(x) for x in ln[1:5]]
        elif t == "SC":
            state["sc"] = [int(x) for x in ln[1:5]]
        elif t == "B":
            state["blend"] = int(ln[1])
        elif t == "D":
            n = int(ln[2])
            tag = " ".join(ln[3:])
            verts = []
            for _ in range(n):
                v = lines[i].split()
                i += 1
                verts.append(([float(x) for x in v[1:4]], [int(x) for x in v[4:8]]))
            cases[cur].append(Draw(cur, state["proj"], state["ortho"], state["matrix"], state["vp"], state["sc"],
                                   state["blend"], tag, verts))
    return cases


# ---- the transform -----------------------------------------------------------------------------------------

def clip_f32(d, pos):
    """GX's transform unit as float32: the position matrix (m0 x + m1 y + m2 z + m3, in order), the projection's
    six numbers (perspective: x' = p00 X + p02 Z, y' = p11 Y + p12 Z, z' = p22 Z + p23, w = -Z)"""
    x, y, z = F32(pos[0]), F32(pos[1]), F32(pos[2])
    if d.matrix is not None:
        m = d.matrix.astype(F32)
        e = [((m[r, 0] * x + m[r, 1] * y) + m[r, 2] * z) + m[r, 3] for r in range(3)]
        x, y, z = e
    p = d.proj.astype(F32)
    if d.ortho:
        return (p[0, 0] * x + p[0, 3], p[1, 1] * y + p[1, 3], p[2, 2] * z + p[2, 3], F32(1.0))
    return (p[0, 0] * x + p[0, 2] * z, p[1, 1] * y + p[1, 2] * z, p[2, 2] * z + p[2, 3], -z)


def clip_f64(d, pos):
    x, y, z = (float(pos[0]), float(pos[1]), float(pos[2]))
    if d.matrix is not None:
        m = d.matrix
        x, y, z = [m[r, 0] * x + m[r, 1] * y + m[r, 2] * z + m[r, 3] for r in range(3)]
    p = d.proj
    if d.ortho:
        return (p[0, 0] * x + p[0, 3], p[1, 1] * y + p[1, 3], p[2, 2] * z + p[2, 3], 1.0)
    return (p[0, 0] * x + p[0, 2] * z, p[1, 1] * y + p[1, 2] * z, p[2, 2] * z + p[2, 3], -z)


def viewport_f32(d):
    vx, vy, vw, vh = (F32(v) for v in d.vp)
    half = F32(0.5)
    return (vw * half, (vx + vw * half) + F32(OFF), (-vh) * half, (vy + vh * half) + F32(OFF))


def screen(d, pos, arith="f32"):
    """(x, y, depth) in EFB pixels and 24-bit depth units, w>0 vertices only (None for w <= 0). arith: 'f64'
    exact; 'f32' the transform unit as float32; 'f32rK' the same with x/w and y/w by a 1/w short by 2^-K of
    itself (a reciprocal estimate's error; w 1 too: the console's depth_ortho corners), the depth by float32's"""
    if arith.startswith("f32"):
        with np.errstate(all="ignore"):
            xc, yc, zc, w = clip_f32(d, pos)
            if not w > 0:
                return None
            rw = F32(1.0) / w
            rxy = rw
            if len(arith) > 4:
                rxy = F32(rw * F32(1.0 - 2.0 ** -int(arith[4:])))
            sx, ox, sy, oy = viewport_f32(d)
            xs = (xc * rxy) * sx + ox
            ys = (yc * rxy) * sy + oy
            zs = (zc * rw) * F32(ZMAX) + F32(ZMAX)
        return (float(xs) - OFF, float(ys) - OFF, float(zs))
    xc, yc, zc, w = clip_f64(d, pos)
    if not w > 0:
        return None
    vx, vy, vw, vh = d.vp
    return (vx + vw * 0.5 * (1.0 + xc / w), vy + vh * 0.5 * (1.0 - yc / w), (zc / w) * ZMAX + ZMAX)


def triangles(d):
    v = d.verts
    return [(v[i], v[i + 1], v[i + 2]) for i in range(0, len(v) - 2, 3)]


# ---- the console's picture -------------------------------------------------------------------------------

class Picture:
    def __init__(self, case):
        self.x0, self.y0, self.w, self.h = case.x, case.y, case.w, case.h
        rgba = np.array([s[0] for s in case.samples], dtype=np.uint32).reshape(case.ch, case.cw)
        self.z = np.array([s[1] for s in case.samples], dtype=np.int64).reshape(case.ch, case.cw)
        self.r = (rgba >> 24) & 0xFF
        self.g = (rgba >> 16) & 0xFF
        self.b = (rgba >> 8) & 0xFF
        self.drawn = (self.z != case.clear_z) | ((rgba | 0xFF) != (case.clear | 0xFF))

    def at(self, arr, x0, y0, x1, y1):
        """arr's part over EFB pixels [x0, x1) x [y0, y1), clipped to the window, and its origin"""
        x0, y0 = max(x0, self.x0), max(y0, self.y0)
        x1, y1 = min(x1, self.x0 + self.w), min(y1, self.y0 + self.h)
        if x1 <= x0 or y1 <= y0:
            return None, x0, y0
        return arr[y0 - self.y0:y1 - self.y0, x0 - self.x0:x1 - self.x0], x0, y0


def read_pictures(path):
    _, _, _, cases, _, _ = gxconf_compare.read(path)
    return {name: Picture(c) for name, c in cases.items()}


# ---- the coverage model ------------------------------------------------------------------------------------

class Model:
    """snap: 0 none, else the grid's steps a pixel; mode 'floor' or 'round'; sample (sx, sy) in 96ths; arith 'f32'
    or 'f64'; tie: 'tl' (a sample on a top or left edge is in), 'br' (on a bottom or right one), 'all', 'none'"""

    def __init__(self, snap=0, mode="floor", sx=56, sy=56, arith="f32", tie="tl"):
        self.snap, self.mode, self.sx, self.sy, self.arith, self.tie = snap, mode, sx, sy, arith, tie

    def name(self):
        grid = "no grid" if self.snap == 0 else f"1/{self.snap} {self.mode}"
        return f"sample ({self.sx}/96, {self.sy}/96), {grid}, {self.arith}, ties {self.tie}"

    def key(self):
        return (self.snap, self.mode, self.sx, self.sy, self.arith, self.tie)

    def units(self, v):
        """a screen coordinate (pixels, the 342 offset away) in exact units, snapped"""
        q = int(round((v + OFF) * U))
        if self.snap:
            step = U // self.snap
            q = (q // step) * step if self.mode == "floor" else ((q + step // 2) // step) * step
        return q - int(OFF) * U


GXSOFT = Model(0, "floor", 56, 56, "f64", "tl")
TIE_WORDS = {"tl": "top and left edges", "br": "bottom and right edges", "all": "both", "none": "neither"}


def raster(model, pts, x0, y0, x1, y1, samples=None, axis="x"):
    """the pixels of [x0, x1) x [y0, y1) a screen triangle (three (x, y) pixel pairs) covers under the model; with
    `samples` (96ths), one mask a sample coordinate along `axis` (the other the model's): shape (n, h, w)"""
    vx = [model.units(p[0]) for p in pts]
    vy = [model.units(p[1]) for p in pts]
    ox, oy = x0 * U, y0 * U
    vx = [v - ox for v in vx]
    vy = [v - oy for v in vy]
    single = samples is None
    sam = np.array([model.sx if axis == "x" else model.sy] if single else samples, dtype=np.int64)
    shape = (len(sam), y1 - y0, x1 - x0)
    area = (vx[1] - vx[0]) * (vy[2] - vy[0]) - (vy[1] - vy[0]) * (vx[2] - vx[0])
    if area == 0 or shape[1] <= 0 or shape[2] <= 0:
        out = np.zeros((shape[0], max(shape[1], 0), max(shape[2], 0)), bool)
        return out[0] if single else out
    if area < 0:
        vx[1], vx[2] = vx[2], vx[1]
        vy[1], vy[2] = vy[2], vy[1]
    xs = np.arange(shape[2], dtype=np.int64) * U
    ys = np.arange(shape[1], dtype=np.int64) * U
    if axis == "x":
        px = xs[None, None, :] + sam[:, None, None] * 16384
        py = ys[None, :, None] + model.sy * 16384
    else:
        px = xs[None, None, :] + model.sx * 16384
        py = ys[None, :, None] + sam[:, None, None] * 16384
    inside = np.ones(shape, bool)
    for a, b in ((1, 2), (2, 0), (0, 1)):
        dx, dy = vx[b] - vx[a], vy[b] - vy[a]
        e = dx * (py - vy[a]) - dy * (px - vx[a])
        tl = (dy == 0 and dx > 0) or dy < 0
        if model.tie == "tl":
            ok = (e > 0) | ((e == 0) & tl)
        elif model.tie == "br":
            ok = (e > 0) | ((e == 0) & (not tl))
        elif model.tie == "all":
            ok = e >= 0
        else:
            ok = e > 0
        inside &= ok
    return inside[0] if single else inside


def draw_box(d):
    sx, sy, sw, sh = d.sc
    return sx, sy, min(sx + sw, 640), min(sy + sh, 448)


def predict_cover(model, draws, box_of, cache=None):
    """[(x0, y0, mask)] of each draw's coverage within its box (the union of its triangles)"""
    out = []
    for d in draws:
        x0, y0, x1, y1 = box_of(d)
        mask = np.zeros((max(y1 - y0, 0), max(x1 - x0, 0)), bool)
        for tri in triangles(d):
            pts = [screen(d, v[0], model.arith) for v in tri]
            if any(p is None for p in pts):
                continue
            mask |= raster(model, [(p[0], p[1]) for p in pts], x0, y0, x1, y1)
        out.append((x0, y0, mask))
    return out


def canvas(model, draws, box_of, samples=None, axis="x"):
    """the whole EFB's coverage by the draws (n masks with `samples`)"""
    n = 1 if samples is None else len(samples)
    out = np.zeros((n, 448, 640), bool)
    for d in draws:
        x0, y0, x1, y1 = box_of(d)
        if x1 <= x0 or y1 <= y0:
            continue
        for tri in triangles(d):
            pts = [screen(d, v[0], model.arith) for v in tri]
            if any(p is None for p in pts):
                continue
            m = raster(model, [(p[0], p[1]) for p in pts], x0, y0, x1, y1,
                       np.array([model.sx if axis == "x" else model.sy]) if samples is None else samples, axis)
            out[:, y0:y1, x0:x1] |= m
    return out


def tri_box(d, margin=2):
    xs, ys = [], []
    for v in d.verts:
        s = screen(d, v[0], "f64")
        xs.append(s[0])
        ys.append(s[1])
    sx0, sy0, sx1, sy1 = draw_box(d)
    x0 = max(int(np.floor(min(xs))) - margin, sx0, 0)
    y0 = max(int(np.floor(min(ys))) - margin, sy0, 0)
    x1 = min(int(np.ceil(max(xs))) + margin, sx1)
    y1 = min(int(np.ceil(max(ys))) + margin, sy1)
    return x0, y0, max(x1, x0), max(y1, y0)


def misses(pic, cov, rows=None):
    """(extra, missing): samples of the picture's window (its rows [rows[0], rows[1]) alone, given) the console
    drew and the canvas does not, and the other way; with n canvases, arrays of n"""
    win = cov[:, pic.y0:pic.y0 + pic.h, pic.x0:pic.x0 + pic.w]
    drawn = pic.drawn
    if rows is not None:
        r0, r1 = max(rows[0] - pic.y0, 0), max(rows[1] - pic.y0, 0)
        win, drawn = win[:, r0:r1], drawn[r0:r1]
    extra = (drawn[None] & ~win).sum((1, 2))
    missing = (~drawn[None] & win).sum((1, 2))
    if cov.shape[0] == 1:
        return int(extra[0]), int(missing[0])
    return extra, missing


# ---- the sections --------------------------------------------------------------------------------------------

class Report:
    def __init__(self, out):
        self.out = out
        self.formulas = []

    def say(self, s=""):
        print(s, file=self.out)

    def formula(self, s):
        self.formulas.append(s)


def fit_axis(pics, design, rep, axis, base, snaps):
    """the best sample coordinate and grid along one axis, from the slanted and the phase edges: [(misses,
    Model)] best first"""
    slant = "edge_slant_x" if axis == "x" else "edge_slant_y"
    samples = np.arange(96)
    scores = []
    for snap in snaps:
        for mode in (("floor",) if snap == 0 else ("floor", "round")):
            for arith in ("f32", "f64", "f32r16"):
                m = Model(snap, mode, base.sx, base.sy, arith, base.tie)
                total = np.zeros(96, np.int64)
                for case in (slant, "edge_phase"):
                    e, mi = misses(pics[case], canvas(m, design[case], tri_box, samples, axis))
                    total += e + mi
                for sv in range(96):
                    mm = Model(snap, mode, base.sx, base.sy, arith, base.tie)
                    if axis == "x":
                        mm.sx = sv
                    else:
                        mm.sy = sv
                    scores.append((int(total[sv]), mm))
    scores.sort(key=lambda t: (t[0], t[1].snap, t[1].arith != "f32"))
    return scores


SNAPS = (0, 2, 4, 6, 8, 12, 16, 24, 32, 48, 64, 128)
SNAPS_QUICK = (0, 12, 16)


def section_coverage(pics, design, rep, snaps=SNAPS, rounds=2):
    rep.say("== coverage: the subpixel grid, the sample point, the ties")
    base = Model(0, "floor", 48, 48, "f32", "tl")
    best = {}
    for it in range(rounds):
        for axis in ("x", "y"):
            scores = fit_axis(pics, design, rep, axis, base, snaps)
            best[axis] = scores
            top = scores[0][1]
            if axis == "x":
                base = Model(top.snap, top.mode, top.sx, base.sy, top.arith, base.tie)
            else:
                base = Model(top.snap, top.mode, base.sx, top.sy, top.arith, base.tie)
    for axis in ("x", "y"):
        rep.say(f"  {axis}: the best models over edge_slant_{axis} and edge_phase ({axis} sides), misses:")
        for total, m in best[axis][:6]:
            rep.say(f"    {total:6d}  {m.name()}")
        g = [t for t in best[axis] if t[1].snap == 0 and t[1].arith == "f64" and
             (t[1].sx if axis == "x" else t[1].sy) == 56]
        if g:
            rep.say(f"    {g[0][0]:6d}  gxsoft's (sample 56/96 = 7/12, no grid, exact)")
    # the ties: the four rules under the fitted model, over fill_ties (by colour) and edge_phase
    rep.say("  ties (fill_ties: a pixel red alone, green alone, both, neither against the rule's prediction):")
    tie_scores = []
    for tie in ("tl", "br", "all", "none"):
        m = Model(base.snap, base.mode, base.sx, base.sy, base.arith, tie)
        bad, total_px = fill_ties_misses(pics["fill_ties"], design["fill_ties"], m)
        e, mi = misses(pics["edge_phase"], canvas(m, design["edge_phase"], tri_box))
        tie_scores.append((bad + e + mi, tie, bad, e + mi))
        rep.say(f"    ties {tie:4s}: fill_ties {bad} of {total_px} pixels wrong, edge_phase {e + mi}")
    tie_scores.sort()
    base.tie = tie_scores[0][1]
    gm = GXSOFT
    gbad, _ = fill_ties_misses(pics["fill_ties"], design["fill_ties"], gm)
    rep.say(f"    gxsoft's model: fill_ties {gbad} wrong")
    # the viewport cells under the model
    vp_draws = design["viewport_frac"]
    e, mi = misses(pics["viewport_frac"], canvas(base, vp_draws, draw_box))
    e2, mi2 = misses(pics["viewport_frac"], canvas(gm, vp_draws, draw_box))
    rep.say(f"  viewport_frac (384 viewports at fractional origins and sizes): the model misses {e} extra, {mi} "
            f"missing; gxsoft's {e2} extra, {mi2} missing")
    # the perspective divide: edge_persp under the model with the transform's arithmetic varied
    if "edge_persp" in design and "edge_persp" in pics:
        rep.say("  edge_persp (the parallelograms at w 7, 113, 0.37): misses by the transform's arithmetic "
                "(f32rK: 1/w short by 2^-K of itself)")
        per = []
        for ar in ("f64", "f32", "f32r23", "f32r22", "f32r21", "f32r20", "f32r19", "f32r18", "f32r17", "f32r16",
                   "f32r14", "f32r12"):
            m = Model(base.snap, base.mode, base.sx, base.sy, ar, base.tie)
            bands = []
            for band in range(3):
                draws = [d for d in design["edge_persp"] if d.tag.get("band") == band]
                ex_, mi_ = misses(pics["edge_persp"], canvas(m, draws, tri_box), (8 + 152 * band, 8 + 152 * band + 132))
                bands.append(ex_ + mi_)
            per.append((sum(bands), ar, bands))
            rep.say(f"    {ar:7s} {sum(bands):6d}  (w 7: {bands[0]}, w 113: {bands[1]}, w 0.37: {bands[2]})")
        per.sort()
        rep.formula(f"perspective divide: edge_persp best drawn with the transform as {per[0][1]} ({per[0][0]} misses;"
                    f" f32 exact division {[p[0] for p in per if p[1] == 'f32'][0]})")
    rep.say(f"  FIT: {base.name()}")
    grid = "positions not snapped" if base.snap == 0 else \
        f"positions {'floored' if base.mode == 'floor' else 'rounded'} to 1/{base.snap} pixel"
    rep.formula(f"coverage: a pixel (px, py) is drawn when its sample (px + {base.sx}/96, py + {base.sy}/96) is "
                f"inside the triangle, {grid} (transform in {base.arith}), a sample on an edge going to "
                f"{TIE_WORDS[base.tie]}"
                f"; viewport_frac misses {e + mi}")
    return base


def fill_ties_misses(pic, draws, model):
    """pixels whose red/green counts differ from the model's (each triangle's coverage counted)"""
    bad = total = 0
    for d in draws:
        x0, y0, x1, y1 = tri_box(d, 1)
        tris = triangles(d)
        counts = []
        for tri in tris:
            pts = [screen(d, v[0], model.arith) for v in tri]
            counts.append(raster(model, [(p[0], p[1]) for p in pts], x0, y0, x1, y1).astype(int))
        red, rx, ry = pic.at(pic.r, x0, y0, x1, y1)
        green, _, _ = pic.at(pic.g, x0, y0, x1, y1)
        if red is None:
            continue
        cr = counts[0][ry - y0:ry - y0 + red.shape[0], rx - x0:rx - x0 + red.shape[1]]
        cg = counts[1][ry - y0:ry - y0 + red.shape[0], rx - x0:rx - x0 + red.shape[1]]
        got_r = np.rint(red / 64.0).astype(int)
        got_g = np.rint(green / 64.0).astype(int)
        bad += int(((got_r != cr) | (got_g != cg)).sum())
        total += int(((got_r + got_g + cr + cg) > 0).sum())
    return bad, total


def section_edges(pics, design, rep, model):
    """the slanted edges' crossings in plain numbers"""
    rep.say("== edges: where each slanted edge crosses the sample (96ths of a pixel past the edge's top/left end)")
    for case, axis in (("edge_slant_x", "x"), ("edge_slant_y", "y")):
        pic = pics[case]
        rows = []
        for d in design[case]:
            k = d.tag["k"]
            # (the drawn samples along the line one pixel in from each side, and the line after it: the edge
            # crosses the sample in the first unless it has passed it there already)
            if axis == "x":
                cx = 8 + 6 * k

                def count(c):
                    col, _, _ = pic.at(pic.drawn, c, 8, c + 1, 264)
                    return int(col.sum()) if col is not None else -1
                n_left, n_left2, n_right, n_right2 = count(cx), count(cx + 1), count(cx + 3), count(cx + 4)
                other = model.sy / 96.0
            else:
                x0 = 24 + 320 * (k & 1)
                cy = 4 + 9 * (k >> 1)

                def count(r):
                    row, _, _ = pic.at(pic.drawn, x0, r, x0 + 256, r + 1)
                    return int(row.sum()) if row is not None else -1
                n_left, n_left2, n_right, n_right2 = count(cy), count(cy + 1), count(cy + 3), count(cy + 4)
                other = model.sx / 96.0
            # first side: n = ceil(256 (s - f) - other) drawn; second: 256 - ceil(256 (s - f) - other)
            if n_left > 0:
                cross_l = k + 96.0 * (n_left + other - 0.5) / 256.0
            else:
                cross_l = k - 96.0 + 96.0 * (n_left2 + other - 0.5) / 256.0
            if n_right < 256:
                cross_r = k + 96.0 * (256 - n_right + other - 0.5) / 256.0
            else:
                cross_r = k - 96.0 + 96.0 * (256 - n_right2 + other - 0.5) / 256.0
            rows.append((k, n_left, n_right, cross_l, cross_r))
        rep.say(f"  {case}: k, drawn along the first side's line, along the second's; the sample's place "
                f"(96ths, from the line's whole pixel) the first and second side put it")
        for i in range(0, len(rows), 4):
            rep.say("   " + "   ".join(f"k{r[0]:2d} {r[1]:3d} {r[2]:3d} {r[3]:6.2f} {r[4]:6.2f}"
                                       for r in rows[i:i + 4]))
        # the staircase: the crossing's steps
        cl = np.array([r[3] for r in rows])
        steps = np.diff(cl)
        rep.say(f"  {case}: the first side's crossing moves {np.mean(cl):.2f} +- {np.std(cl):.2f} 96ths over the "
                f"96 phases (no grid: constant; a grid of 1/g: a saw of 96/g); jumps over 2: "
                f"{[int(rows[i + 1][0]) for i in range(len(steps)) if abs(steps[i]) > 2][:24]}")


def section_depth(pics, design, rep, model, host_pics=None):
    rep.say("== depth: the plane GX draws in each cell against the exact plane through the vertices")
    for case in ("depth_ortho", "depth_persp"):
        pic = pics[case]
        cells = []
        for d in design[case]:
            pts = [screen(d, v[0], "f32") for v in d.verts]
            exact = [screen(d, v[0], "f64") for v in d.verts]
            x0, y0, x1, y1 = tri_box(d, 0)
            drawn, gx, gy = pic.at(pic.drawn, x0, y0, x1, y1)
            z, _, _ = pic.at(pic.z, x0, y0, x1, y1)
            if drawn is None:
                continue
            # the interior: drawn with all four neighbours drawn
            inner = drawn.copy()
            inner[1:, :] &= drawn[:-1, :]
            inner[:-1, :] &= drawn[1:, :]
            inner[:, 1:] &= drawn[:, :-1]
            inner[:, :-1] &= drawn[:, 1:]
            inner[0, :] = inner[-1, :] = False
            inner[:, 0] = inner[:, -1] = False
            yy, xx = np.nonzero(inner)
            if len(xx) < 20:
                continue
            px = (xx + gx).astype(float)
            py = (yy + gy).astype(float)
            zz = z[yy, xx].astype(float)
            cells.append((d, pts, exact, px, py, zz))
        if not cells:
            rep.say(f"  {case}: nothing drawn")
            continue
        # the depth's sample point and rounding: the plane through the vertices (as the transform unit makes
        # them: float32, or with 1/w short by 2^-K; snapped to the coverage's grid or not) at (px + a, py + b)
        def score(arith, snapped, rnd, a, b, subset):
            err_all = []
            for d, pts, exact, px, py, zz in subset:
                vp = [screen(d, v[0], arith) for v in d.verts] if arith != "f32" else pts
                pz = plane_eval(model if snapped else None, vp, px[:200] + a / 24.0, py[:200] + b / 24.0)
                pz = np.floor(pz + (0.5 if rnd == "round" else 0.0))
                err_all.append(zz[:200] - pz)
            err = np.concatenate(err_all)
            return (float(np.mean(np.abs(err))), arith, snapped, rnd, a, b, float(err.mean()), float(np.abs(err).max()))

        results = [score("f32", sn, rnd, a, b, cells[::3]) for sn in (False, True) for rnd in ("round", "floor")
                   for a in range(25) for b in range(25)]
        results.sort()
        top = results[0]
        ariths = ("f32", "f32r22", "f32r20", "f32r19", "f32r18", "f32r17", "f32r16", "f32r14")
        results += [score(ar, sn, rnd, a, b, cells[::3]) for ar in ariths[1:] for sn in (False, True)
                    for rnd in ("round", "floor") for a in range(max(top[4] - 2, 0), min(top[4] + 3, 25))
                    for b in range(max(top[5] - 2, 0), min(top[5] + 3, 25))]
        results.sort()
        rep.say(f"  {case}: the best depth models (mean |error| in 24-bit units, over a third of the cells):")
        for r in results[:6]:
            rep.say(f"    {r[0]:9.2f} mean {r[6]:+9.2f} max {r[7]:9.0f}  vertices {r[1]}, "
                    f"{'snapped' if r[2] else 'as sent'}, sample ({r[4]}/24, {r[5]}/24), {r[3]}")
        g = [r for r in results if r[1] == "f32" and not r[2] and r[3] == "round" and r[4] == 14 and r[5] == 14]
        if g:
            rep.say(f"    {g[0][0]:9.2f} mean {g[0][6]:+9.2f} max {g[0][7]:9.0f}  gxsoft's (as sent, 14/24 = 7/12, "
                    f"rounded)")
        best = results[0]
        rep.formula(f"{case}: depth = the plane through the {'snapped' if best[2] else 'sent'} vertices ({best[1]}) at "
                    f"(px + {best[4]}/24, py + {best[5]}/24), {best[3]}ed; mean |error| {best[0]:.2f} "
                    f"(max {best[7]:.0f})")
        # per cell: the console's own plane: its slopes against the exact plane's, its residual, and each vertex's
        # apparent move along the depth's gradient (96ths of a pixel: the vertex where the console's plane, read at
        # the coverage's sample point, takes the vertex's depth)
        rep.say(f"  {case}: per group of cells (tag): the console's slopes dz/dx dz/dy against exact (relative), its "
                f"plane's residual rms, and the vertices' apparent moves along the gradient (96ths of a pixel)")
        groups = {}
        for d, pts, exact, px, py, zz in cells:
            M = np.stack([px, py, np.ones_like(px)], 1)
            co, *_ = np.linalg.lstsq(M, zz, rcond=None)
            res = zz - M @ co
            ex = plane_coef(exact)
            rel = [(co[i] - ex[i]) / abs(ex[i]) if abs(ex[i]) > 1.0 else co[i] - ex[i] for i in (0, 1)]
            grad = float(np.hypot(co[0], co[1]))
            moves = []
            for p in pts:
                at = co[0] * (p[0] - model.sx / 96.0) + co[1] * (p[1] - model.sy / 96.0) + co[2]
                moves.append(96.0 * (at - p[2]) / grad if grad > 64.0 else float("nan"))
            key = tuple((k, d.tag[k]) for k in sorted(d.tag) if k not in ("n", "sweep"))
            groups.setdefault(key, []).append((rel[0], rel[1], float(res.std()), moves, co, ex))
        for key, vals in sorted(groups.items()):
            v = np.array([[a, b, c] for a, b, c, _, _, _ in vals])
            mv = np.array([m for _, _, _, m, _, _ in vals])
            co, ex = vals[0][4], vals[0][5]
            rep.say(f"    {' '.join(f'{k}={x}' for k, x in key):30s} slopes {co[0]:11.3f} {co[1]:11.3f} vs "
                    f"{ex[0]:11.3f} {ex[1]:11.3f}  rel {v[:, 0].mean():+.1e} {v[:, 1].mean():+.1e}  rms "
                    f"{v[:, 2].mean():5.2f}  moves " + " ".join(f"{x:+6.1f}" for x in np.nanmean(mv, 0)))


def plane_coef(pts):
    A = np.array([[p[0], p[1], 1.0] for p in pts])
    zv = np.array([p[2] for p in pts])
    try:
        return np.linalg.solve(A, zv)
    except np.linalg.LinAlgError:
        return np.array([0.0, 0.0, zv.mean()])


def plane_eval(model, pts, x, y):
    if model is not None and model.snap:
        pts = [(model.units(p[0]) / U, model.units(p[1]) / U, p[2]) for p in pts]
    c = plane_coef(pts)
    return c[0] * x + c[1] * y + c[2]


def section_xf(pics, design, rep):
    rep.say("== xf: flat squares at w, eye-space (the processor's product) against the position matrix")
    pic = pics["depth_xf"]
    table = {}
    for d in design["depth_xf"]:
        row, i = d.tag["row"], d.tag["i"]
        ox, oy = 4 + 13 * i, 8 + 20 * row
        z, _, _ = pic.at(pic.z, ox + 5, oy + 5, ox + 6, oy + 6)
        got = int(z[0, 0]) if z is not None else -1
        f32 = screen(d, d.verts[0][0], "f32")[2]
        f64 = screen(d, d.verts[0][0], "f64")[2]
        table[(row, i)] = (d.tag["w"], got, f32, f64)
    names = ["sent (px w, py w, -w)", "camera 1 product", "camera 1 matrix", "camera 2 product", "camera 2 matrix",
             "camera 3 product", "camera 3 matrix"]
    rep.say("  w; then per row: the console's depth at the square's centre, minus the float32 model's, minus "
            "the exact (double) transform's")
    rep.say("  rows: " + "; ".join(f"{r}: {n}" for r, n in enumerate(names)))
    for i in range(48):
        cells = []
        for row in range(7):
            w, got, f32, f64 = table.get((row, i), (0, -1, 0, 0))
            cells.append(f"{got:8d} {got - f32:+7.1f} {got - f64:+7.1f}")
        rep.say(f"  w {table[(0, i)][0]:10.4f} | " + " | ".join(cells))
    for cam in range(3):
        a = np.array([table[(1 + 2 * cam, i)][1] - table[(2 + 2 * cam, i)][1] for i in range(48)])
        rep.say(f"  camera {cam + 1}: matrix - product over the 48 w: mean {-a.mean():+.1f}, max |{np.abs(a).max()}|, "
                f"differ at {int((a != 0).sum())} of 48")
        m32 = np.array([table[(2 + 2 * cam, i)][1] - table[(2 + 2 * cam, i)][2] for i in range(48)])
        rep.formula(f"xf camera {cam + 1}: the matrix's depth minus the processor's product's: mean "
                    f"{-a.mean():+.1f} (max {np.abs(a).max()}); the matrix's against a float32 product: mean "
                    f"{m32.mean():+.1f}, max {np.abs(m32).max():.0f}")


def band_rows(pic, d):
    x0, y0, x1, y1 = draw_box(d)
    return x0, y0, x1, y1


def colour_field(d, x, y):
    """a band's exact screen-linear colours (red, green, blue) at pixel samples (every vertex at w 1)"""
    pts = [screen(d, v[0], "f64") for v in d.verts[:3]]
    cols = [v[1] for v in d.verts[:3]]
    A = np.array([[p[0], p[1], 1.0] for p in pts])
    out = []
    for ch in (0, 1, 2):
        c = np.linalg.solve(A, np.array([float(cc[ch]) for cc in cols]))
        out.append(c[0] * x + c[1] * y + c[2])
    return out


def band_along(d, axis, sx, sy):
    """a sample's way along a band: 0 at its near end (x' or y' -0.98 dir), 1 at the screen's far edge (1 dir)"""
    vx, vy, vw, vh = d.vp
    ndc = (sx - vx) / (vw * 0.5) - 1.0 if axis == "x" else 1.0 - (sy - vy) / (vh * 0.5)
    return (d.tag["dir"] * ndc + 0.98) / 1.98


QUANTIZERS = {
    "round": lambda c: np.floor(c + 0.5),
    "floor": np.floor,
    "1/2": lambda c: np.floor(c * 2 + 0.5) / 2,
    "1/16": lambda c: np.floor(c * 16 + 0.5) / 16,
}


def section_guard(pics, design, rep, model):
    rep.say("== guard: each band's colour error along it (0 at the near end): a clip point's colour rounded bends "
            "it by delta (g + 0.98) / 1.98 at the screen's edge, g the clip plane; red: delta 0.5 for g = 2, "
            "green: 0 for g = 2, blue: 0.5 for g = 4")
    meas = []
    for case, axis in (("guard_end", "x"), ("guard_end_y", "y")):
        pic = pics[case]
        rep.say(f"  {case}: far, dir, far colours; per channel the error's slope (its value at the screen's edge "
                f"less that at the near end)")
        for d in design[case]:
            x0, y0, x1, y1 = draw_box(d)
            dr, gx, gy = pic.at(pic.drawn, x0, y0, x1, y1)
            yy, xx = np.nonzero(dr)
            if len(xx) < 50:
                rep.say(f"    far {d.tag['far']:6g} dir {d.tag['dir']:+d}: {len(xx)} drawn")
                continue
            px, py = xx + gx + model.sx / 96.0, yy + gy + model.sy / 96.0
            exact = colour_field(d, px, py)
            along = band_along(d, axis, px, py)
            A = np.stack([np.ones_like(along), along], 1)
            slopes = []
            for ch, arr in enumerate((pic.r, pic.g, pic.b)):
                got, _, _ = pic.at(arr, x0, y0, x1, y1)
                c, *_ = np.linalg.lstsq(A, got[yy, xx] - exact[ch], rcond=None)
                slopes.append(float(c[1]))
            far_c = d.verts[2][1]
            rep.say(f"    far {d.tag['far']:6g} dir {d.tag['dir']:+d} colours {far_c[0]:3d} {far_c[1]:3d} "
                    f"{far_c[2]:3d}: "
                    f"slopes {slopes[0]:+.3f} {slopes[1]:+.3f} {slopes[2]:+.3f}")
            meas.append((d.tag["far"], far_c[:3], slopes))
    if not meas:
        return
    # the clip plane g and the clip colour's rounding that explain the slopes
    fits = []
    for qname, q in QUANTIZERS.items():
        for g in np.concatenate([np.arange(1.0, 6.0, 0.01), np.arange(6.0, 40.0, 0.25)]):
            err = 0.0
            for far, cols, slopes in meas:
                for ch in range(3):
                    pred = 0.0
                    if far > g:
                        cg = cols[ch] * (g + 0.98) / (far + 0.98)
                        pred = (q(cg) - cg) * 1.98 / (g + 0.98)
                    err += (slopes[ch] - pred) ** 2
            fits.append((err, qname, float(g)))
    none_err = sum(sl ** 2 for _, _, s3 in meas for sl in s3)
    fits.sort()
    rep.say("  the clip plane (g w) and the clip colour's rounding best explaining the slopes (sum of squares):")
    for err, qname, g in fits[:5]:
        rep.say(f"    {err:8.3f}  g {g:5.2f}, the clip colour {qname}")
    rep.say(f"    {none_err:8.3f}  no clipping seen (every slope 0)")
    best = fits[0]
    if best[0] < 0.5 * none_err:
        rep.formula(f"guard band: true clipping at |x'|, |y'| > {best[2]:.2f} w (clip colours {best[1]}); "
                    f"sum of squares {best[0]:.3f} against {none_err:.3f} for none")
    else:
        rep.formula(f"guard band: no clip colour rounding seen (best g {best[2]:.2f} explains {best[0]:.3f} of "
                    f"{none_err:.3f}): clip points' colours keep more than a step's precision, or no clipping")


def edge_lines(mask, gx, gy):
    """per column, the first and last drawn row (EFB rows), NaN where none"""
    any_ = mask.any(0)
    first = np.where(any_, mask.argmax(0), -1)
    last = np.where(any_, mask.shape[0] - 1 - mask[::-1].argmax(0), -1)
    cols = np.arange(mask.shape[1]) + gx
    return cols, np.where(any_, first + gy, np.nan), np.where(any_, last + gy, np.nan)


def raster_float(pts, x0, y0, x1, y1, sx, sy):
    """a screen triangle's coverage in doubles (for corners far beyond any exact grid), samples at (sx, sy), the
    top-left rule"""
    p = [np.array(q, float) for q in pts]
    area = (p[1][0] - p[0][0]) * (p[2][1] - p[0][1]) - (p[1][1] - p[0][1]) * (p[2][0] - p[0][0])
    if area == 0 or not np.isfinite(area):
        return np.zeros((y1 - y0, x1 - x0), bool)
    if area < 0:
        p[1], p[2] = p[2], p[1]
    X, Y = np.meshgrid(np.arange(x0, x1) + sx, np.arange(y0, y1) + sy)
    inside = np.ones(X.shape, bool)
    for a, b in ((1, 2), (2, 0), (0, 1)):
        dx, dy = p[b][0] - p[a][0], p[b][1] - p[a][1]
        n = max(abs(dx), abs(dy))
        # (measured from the end nearer the screen: from a far one, the two products cancel to nothing)
        o = p[a] if abs(p[a][0]) + abs(p[a][1]) <= abs(p[b][0]) + abs(p[b][1]) else p[b]
        e = (dx / n) * (Y - o[1]) - (dy / n) * (X - o[0])
        tl = (dy == 0 and dx > 0) or dy < 0
        inside &= (e > 0) | ((e == 0) & tl)
    return inside


def section_far(pics, design, rep, model):
    rep.say("== far: bands whose far end lies 3 .. 1e36 w away: the drawn edges and colours against the exact ones")
    pic = pics["clip_far"]
    worst = []
    for d in design["clip_far"]:
        x0, y0, x1, y1 = draw_box(d)
        got, gx, gy = pic.at(pic.drawn, x0, y0, x1, y1)
        # the exact band: in double from the clip-space corners (w 1: x/w exact), the model's sample, no grid
        ex = np.zeros(got.shape, bool)
        for tri in triangles(d):
            pts = [screen(d, v[0], "f64") for v in tri]
            ex |= raster_float([(q[0], q[1]) for q in pts], gx, gy, gx + got.shape[1], gy + got.shape[0],
                               model.sx / 96.0, model.sy / 96.0)
        extra = int((got & ~ex).sum())
        missing = int((~got & ex).sum())
        cols, gf, gl = edge_lines(got, gx, gy)
        _, ef, el = edge_lines(ex, gx, gy)
        dev_top = np.nan_to_num(gf - ef)
        dev_bot = np.nan_to_num(gl - el)
        r, _, _ = pic.at(pic.r, x0, y0, x1, y1)
        yy, xx = np.nonzero(got & ex)
        er, eg, eb = colour_field(d, xx + gx + model.sx / 96.0, yy + gy + model.sy / 96.0)
        cerr = r[yy, xx] - er if len(xx) else np.zeros(1)
        rep.say(f"    far {d.tag['far']:8.0e} dir {d.tag['dir']:+d}: extra {extra:5d} missing {missing:5d}; top edge "
                f"off {dev_top[:8].mean():+.1f} (left) {dev_top[-8:].mean():+.1f} (right) rows, bottom "
                f"{dev_bot[:8].mean():+.1f} {dev_bot[-8:].mean():+.1f}; red error mean {cerr.mean():+.1f} max "
                f"{np.abs(cerr).max():.0f}")
        worst.append((d.tag["far"], d.tag["dir"], extra + missing))
    ok = [f for f, s, n in worst if n <= 4]
    bad = [(f, s) for f, s, n in worst if n > 4]
    rep.formula(f"clip_far: bands drawn as exact (<= 4 pixels off): far ends {sorted(set(ok))}; off: {bad}")


def section_near(pics, design, rep, model):
    rep.say("== near: bands across w = 0 (corner C at w -k): the cut, depth and colours against the exact ones")
    pic = pics["clip_near"]
    for d in design["clip_near"]:
        x0, y0, x1, y1 = draw_box(d)
        got, gx, gy = pic.at(pic.drawn, x0, y0, x1, y1)
        z, _, _ = pic.at(pic.z, x0, y0, x1, y1)
        r, _, _ = pic.at(pic.r, x0, y0, x1, y1)
        g, _, _ = pic.at(pic.g, x0, y0, x1, y1)
        clip = [clip_f64(d, v[0]) for v in d.verts]
        cols = [v[1] for v in d.verts]
        mid = got.shape[0] // 2
        xs = np.arange(got.shape[1]) + gx
        sxp = xs + model.sx / 96.0
        syp = np.full_like(sxp, mid + gy + model.sy / 96.0)
        ex = near_exact(d, clip, cols, sxp, syp)
        drawn_mid = got[mid]
        exp_mid = ex["inside"]
        last_got = int(xs[drawn_mid].max()) if drawn_mid.any() else -1
        last_exp = int(xs[exp_mid].max()) if exp_mid.any() else -1
        both = drawn_mid & exp_mid
        dz = (z[mid][both] - ex["depth"][both]) if both.any() else np.zeros(1)
        dr_clamp = (r[mid][both] - ex["red_clamp"][both]) if both.any() else np.zeros(1)
        dr_wrap = (r[mid][both] - ex["red_wrap"][both]) if both.any() else np.zeros(1)
        dr_persp = (r[mid][both] - ex["red_persp"][both]) if both.any() else np.zeros(1)
        dg_clamp = (g[mid][both] - ex["green_clamp"][both]) if both.any() else np.zeros(1)
        rep.say(f"    k {d.tag['k']:8.0e} u {d.tag['u']:6g}: last column {last_got} (exact {last_exp}); drawn "
                f"{int(drawn_mid.sum())} vs {int(exp_mid.sum())}; depth err mean {dz.mean():+9.1f} max "
                f"{np.abs(dz).max():8.0f}; red err held {np.abs(dr_clamp).mean():5.1f} wrapped "
                f"{np.abs(dr_wrap).mean():5.1f} perspective {np.abs(dr_persp).mean():5.1f}; green held "
                f"{np.abs(dg_clamp).mean():5.1f}")
        # the clip point as the hardware made it: the middle row's depth and colours are linear on the screen
        # within a fan triangle; the right-most quarter of the drawn row, extrapolated to the exact cut (x' / w = u)
        cut = d.vp[0] + d.vp[2] * 0.5 * (1.0 + d.tag["u"])
        span = xs[drawn_mid]
        if len(span) >= 16:
            right = drawn_mid & (xs >= span.max() - max(8, (span.max() - span.min()) // 4))
            A = np.stack([sxp[right], np.ones(int(right.sum()))], 1)
            at = []
            for arr in (z[mid], r[mid], g[mid]):
                c, *_ = np.linalg.lstsq(A, arr[right].astype(float), rcond=None)
                at.append(c[0] * cut + c[1])
            e_at = near_exact(d, clip, cols, np.array([cut - 1e-6 * max(1.0, abs(cut))]), syp[:1])
            rep.say(f"        the clip point (x {cut:.6g}): depth {at[0]:+.1f} (exact 0), red {at[1]:.1f} green "
                    f"{at[2]:.1f} (errata held {e_at['red_clamp'][0]:.1f} {e_at['green_clamp'][0]:.1f}, wrapped "
                    f"{e_at['red_wrap'][0]:.1f} {e_at['green_wrap'][0]:.1f})")


def near_exact(d, clip, cols, sx, sy):
    """the exact picture of a triangle across w = 0 along sample points: inside (w >= 0.1 and in the triangle),
    depth, and red/green: HW2 errata 1.2's (the near clip points' colours by its Equation 1, held to 0..255 or
    wrapped, then linear on the screen) and the perspective-correct ones"""
    vx, vy, vw, vh = d.vp
    u = (sx - vx) / (vw * 0.5) - 1.0
    v = 1.0 - (sy - vy) / (vh * 0.5)
    M = np.array([[c[0] for c in clip], [c[1] for c in clip], [c[3] for c in clip]])
    lam = np.linalg.solve(M, np.stack([u, v, np.ones_like(u)]))
    s = lam.sum(0)
    zc = np.array([c[2] for c in clip])
    wv = np.array([c[3] for c in clip])
    inside = np.all(lam >= 0, 0) & (s > 0)
    wpt = 1.0 / np.where(s != 0, s, np.inf)
    inside &= wpt >= 0.1
    depth = (zc @ lam) * ZMAX + ZMAX
    out = {"inside": inside, "depth": depth}
    # the clipped polygon (the near plane z' >= -w, here w >= 0.1) in clip space with errata colours
    poly = [(np.array(clip[i]), np.array(cols[i][:3], float)) for i in range(3)]
    for mode in ("clamp", "wrap"):
        res = []
        for i in range(3):
            a, ca = poly[i]
            b, cb = poly[(i + 1) % 3]
            da, db = a[2] + a[3], b[2] + b[3]
            if da >= 0:
                res.append((a, ca))
            if (da >= 0) != (db >= 0):
                t = da / (da - db)
                p = a + (b - a) * t
                f = 1.0 - t  # (the fraction of the way from b to a: a is v1)
                den = a[3] * f + b[3] * (1.0 - f)
                c = (ca * f * a[3] + cb * (1.0 - f) * b[3]) / den if den != 0 else ca
                c = np.clip(c, 0, 255) if mode == "clamp" else np.mod(np.floor(c + 0.5), 256)
                res.append((p, c))
        # screen-linear colours over the fan
        red = np.zeros_like(sx)
        green = np.zeros_like(sx)
        for j in range(1, len(res) - 1):
            tri = [res[0], res[j], res[j + 1]]
            P = np.array([[t[0][0] / t[0][3], t[0][1] / t[0][3], 1.0] for t in tri])
            try:
                bary = np.linalg.solve(P.T, np.stack([u, v, np.ones_like(u)]))
            except np.linalg.LinAlgError:
                continue
            within = np.all(bary >= -1e-9, 0)
            for ch, arr in ((0, red), (1, green)):
                val = sum(bary[k] * tri[k][1][ch] for k in range(3))
                arr[within] = val[within]
        out["red_" + mode] = red
        out["green_" + mode] = green
    cc = np.array([c[:3] for c in cols], float)
    persp = (cc.T @ lam) / np.where(s != 0, s, np.inf)
    out["red_persp"] = persp[0]
    out["green_persp"] = persp[1]
    return out


def section_scissor(pics, design, rep):
    rep.say("== scissor: the boxes drawn against those asked for")
    pic = pics["scissor"]
    bad = 0
    for d in design["scissor"]:
        sx, sy, sw, sh = d.sc
        n = d.tag["n"]
        ox, oy = 8 + 78 * (n % 8), 8 + 72 * (n // 8)
        got, gx, gy = pic.at(pic.drawn, ox - 2, oy - 2, ox + 74, oy + 70)
        yy, xx = np.nonzero(got)
        box = (int(xx.min() + gx), int(yy.min() + gy), int(xx.max() - xx.min() + 1), int(yy.max() - yy.min() + 1)) \
            if len(xx) else (0, 0, 0, 0)
        if box != (sx, sy, sw, sh) or len(xx) != sw * sh:
            bad += 1
            rep.say(f"    cell {n}: asked {sx},{sy} {sw}x{sh}, drawn {box} ({len(xx)} pixels)")
    rep.say(f"  {48 - bad} of 48 boxes exact")
    rep.formula(f"scissor: {48 - bad} of 48 boxes drawn exactly as asked (left, top, width, height inclusive of "
                f"left/top, exclusive of left + width / top + height)")


SECTIONS = ("coverage", "edges", "depth", "xf", "guard", "far", "near", "scissor")


def analyse(result, design_path, out, only=None, host=None, quick=False):
    pics = read_pictures(result)
    design = read_design(design_path)
    host_pics = read_pictures(host) if host else None
    rep = Report(out)
    want = set(only or SECTIONS)
    model = GXSOFT
    if "coverage" in want:
        model = section_coverage(pics, design, rep, SNAPS_QUICK if quick else SNAPS, 1 if quick else 2)
        rep.say()
    if "edges" in want:
        section_edges(pics, design, rep, model)
        rep.say()
    if "depth" in want:
        section_depth(pics, design, rep, model, host_pics)
        rep.say()
    if "xf" in want:
        section_xf(pics, design, rep)
        rep.say()
    if "guard" in want:
        section_guard(pics, design, rep, model)
        rep.say()
    if "far" in want:
        section_far(pics, design, rep, model)
        rep.say()
    if "near" in want:
        section_near(pics, design, rep, model)
        rep.say()
    if "scissor" in want:
        section_scissor(pics, design, rep)
        rep.say()
    rep.say("== FORMULAS")
    for f in rep.formulas:
        rep.say("  " + f)
    return rep, model


def selftest(host, design_path):
    """gxsoft's own formulas found in its prediction"""
    import io
    buf = io.StringIO()
    rep, model = analyse(host, design_path, buf, only=["coverage", "depth", "xf", "guard", "scissor"], quick=True)
    text = buf.getvalue()
    ok = True

    def need(cond, what):
        nonlocal ok
        print(("ok   " if cond else "FAIL ") + what)
        ok &= bool(cond)

    # gxsoft's console model since zmatch: corners floored to 1/12 pixel, sampled at the pixel's centre,
    # x/w and y/w by a 1/w 2^-16 short (WL_GXSOFT_DIVIDEOLD: float32's); WL_GXSOFT_SAMPLEOLD gives the
    # earlier one (7/12, no grid)
    old = os.environ.get("WL_GXSOFT_SAMPLEOLD") is not None
    short = "f32" if os.environ.get("WL_GXSOFT_DIVIDEOLD") is not None else "f32r16"
    need((model.snap == 0 and model.sx == 56 and model.sy == 56) if old else
         (model.snap == 12 and model.sx == 48 and model.sy == 48),
         f"the coverage fit finds gxsoft's sample point and grid ({model.name()})")
    need(("depth_ortho: depth = the plane through the sent vertices (f32) at (px + 14/24, py + 14/24)" if old else
          f"depth_ortho: depth = the plane through the snapped vertices ({short}) at (px + 12/24, py + 12/24)") in text,
         "the depth fit finds gxsoft's depth sample (orthographic)")
    need("48 of 48 boxes exact" in text, "the scissor boxes as asked")
    need("guard band: no clip colour rounding seen" in text, "no guard band read from gxsoft (it keeps clip colours)")
    if not ok:
        print(text)
    # a made-up console: 1/12 floored grid, sample (1/2, 1/2), ties to the bottom-right, depth at (1/2, 1/2) of the
    # snapped vertices: the fit must find it
    import tempfile
    made = Model(12, "floor", 48, 48, "f32", "br")
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "synthetic.bin")
        synthesize(read_design(design_path), made, path)
        buf = io.StringIO()
        _, got = analyse(path, design_path, buf, only=["coverage", "depth"], quick=True)
        text2 = buf.getvalue()
    need(got.key() == made.key(), f"a made-up console's coverage model found ({got.name()})")
    need("depth_ortho: depth = the plane through the snapped vertices (f32) at (px + 12/24, py + 12/24), "
         "rounded" in text2,
         "a made-up console's depth model found")
    if not ok:
        print(text2)
    return 0 if ok else 1


def synthesize(design, model, path):
    """a gxconf file of the coverage and depth sweeps as `model` draws them (depth: the plane through its snapped
    vertices at its sample point, rounded): the self-test's made-up console"""
    import struct
    names = ["edge_slant_x", "edge_slant_y", "edge_phase", "fill_ties", "depth_ortho", "depth_persp",
             "viewport_frac"]
    with open(path, "wb") as f:
        f.write(struct.pack(">4sIIIIIII", b"GXCF", 1, 1, 640, 448, 0, 0, 0))
        for index, name in enumerate(names):
            rgba = np.full((448, 640), 0x000000FF, np.uint32)
            z = np.full((448, 640), 0xFFFFFF, np.int64)
            for d in design[name]:
                x0, y0, x1, y1 = tri_box(d, 1) if name != "viewport_frac" else draw_box(d)
                for tri in triangles(d):
                    pts = [screen(d, v[0], model.arith) for v in tri]
                    m = raster(model, [(p[0], p[1]) for p in pts], x0, y0, x1, y1)
                    yy, xx = np.nonzero(m)
                    c = tri[0][1]
                    col = np.uint32(c[0] << 24 | c[1] << 16 | c[2] << 8 | c[3])
                    if d.blend:
                        cur = rgba[yy + y0, xx + x0]
                        add = [np.minimum(((cur >> s) & 0xFF) + ((col >> s) & 0xFF), 255) for s in (24, 16, 8)]
                        rgba[yy + y0, xx + x0] = (add[0] << 24 | add[1] << 16 | add[2] << 8 | 0xFF).astype(np.uint32)
                    else:
                        rgba[yy + y0, xx + x0] = col
                    pz = plane_eval(model, pts, xx + x0 + model.sx / 96.0, yy + y0 + model.sy / 96.0)
                    z[yy + y0, xx + x0] = np.clip(np.floor(pz + 0.5), 0, 0xFFFFFF).astype(np.int64)
            flat_c, flat_z = rgba.ravel(), z.ravel()
            change = np.nonzero((flat_c[1:] != flat_c[:-1]) | (flat_z[1:] != flat_z[:-1]))[0] + 1
            starts = np.concatenate([[0], change])
            counts = np.diff(np.concatenate([starts, [flat_c.size]]))
            nm = name.encode().ljust(32, b"\0")
            f.write(struct.pack(">4sI32s10I", b"CASE", index, nm, 0, 0, 640, 448, 1, 0, 0x000000FF, 0xFFFFFF,
                                flat_c.size, len(starts)))
            runs = np.stack([counts, flat_c[starts].astype(np.int64), flat_z[starts]], 1).astype(">u4")
            f.write(runs.tobytes())
        f.write(struct.pack(">4sI", b"END ", len(names)))


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("result")
    ap.add_argument("design")
    ap.add_argument("--host")
    ap.add_argument("--out")
    ap.add_argument("--only", nargs="*", choices=SECTIONS)
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args(argv)
    if a.selftest:
        return selftest(a.result, a.design)
    out = open(a.out, "w") if a.out else sys.stdout
    try:
        analyse(a.result, a.design, out, a.only, a.host)
    finally:
        if a.out:
            out.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
