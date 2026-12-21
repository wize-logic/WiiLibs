#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""One-frame drawing faults in a stream of the console's pictures (shotstream.py's .wlss).

    frame_faults.py FILE.wlss [--range A:B] [--cache F.npz] [--out DIR] [--all] [--dump]

A fault of the kind seen on the console lasts one frame: a floor or wall drawn one flat colour or as streaks (its
texture coordinates collapsed), a surface tinted (olive), a thin dark spike, a small sprite (an ammo digit, the
magazine icon) drawn away from its place. Each 8x8 block of frame i is matched in i-2, i-1, i+1 and i+2 (around no
shift and the camera's likely shifts), and the faults are named from frame i against its neighbours:

- slab: touching blocks unexplained while the neighbours are explained without i (or, against the neighbours
  warped by the camera's and the weapon's motion only, where a frame before and a frame after agree and i does
  not), at least 6 of them with their detail collapsed (flat colour, or streaks one way) where the neighbours'
  match had texture;
- tint: at least 4 touching blocks whose structure matches the neighbours' but whose colour moved one way, with no
  light added (a muzzle flash's light is yellow too, but brightens);
- spike: a thin straight line, at least 35 px long, darker than anything within 2 px in both i-1 and i+1 (pieces
  broken by a flash it crosses joined);
- moved: a small bright mark in i that neither neighbour has near it, and 8-56 px along the row a mark both
  neighbours have and i lacks, the two alike (size, brightness, shape).

Kept out: additive bright effects (they add detail, not collapse it), changes that last several frames (the
neighbours do not explain each other), a frame mostly unexplained (a fast turn or a cut; above a quarter, spikes and
sprites are not judged: an explosion's shards and sparks).

- the report: a line a fault: the frame's number, GX frame, kind, score, its box (x0,y0-x1,y1 in the stream's
  pixels) and why; --all also every slab candidate turned down, --dump all of them as JSON lines;
- --out DIR: a PNG a fault (the frames i-1, i, i+1 side by side, the region boxed) for a person to judge;
- --cache F.npz: the block matches (the slow part, a few minutes for 1500 frames) are saved there and reused.

Needs numpy. Exit status: 0 no fault, 3 faults found, 1 a file that is not a stream, 2 bad usage.
"""

from __future__ import annotations

import argparse
import json
import os
import sys

try:
    import numpy as np
except ImportError:  # pragma: no cover
    np = None

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import shotstream  # noqa: E402

BLOCK = 8            # the matching block, stream pixels
OFFS = (-2, -1, 1, 2)
LOCAL = 4            # local search radius at half size (8 stream pixels)
GLOBAL = 40          # the camera's shift searched up to this at half size

# thresholds (stream pixels, RGB summed: 0..765)
T_BLOCK = 30.0       # a block is unexplained when its best match's mean residual is above this
C_CTX = 0.5          # ... and the neighbours' own residual (without frame i) is below this share of it
T_PIXEL = 60         # a pixel of the region: residual above this
VIEW = 0.75          # a frame this much unexplained is a new view (a fast turn, a cut), not a fault
SMOOTH = 5           # the neighbours' warp: each block's shift the median of this many blocks square
BUSY = 0.25          # ... this much: in flux (an explosion's shards and sparks), not judged for spikes or sprites


def frames_rgb(s: "shotstream.Stream", rng: str | None = None):
    fr = shotstream.select(s, rng, 1)
    if not fr:
        return np.zeros((0, 8, 8, 3), np.uint8), [], []
    h = min(f.height for f in fr) // BLOCK * BLOCK
    w = min(f.width for f in fr) // BLOCK * BLOCK
    a = np.stack([np.frombuffer(shotstream.untile(f), np.uint8).reshape(f.height, f.width, 3)[:h, :w] for f in fr])
    return a, [f.seq for f in fr], [f.gx for f in fr]


def half(a):
    n, h, w, _ = a.shape
    return a.astype(np.float32).reshape(n, h // 2, 2, w // 2, 2, 3).mean(axis=(2, 4))


def global_shifts(a, b, peaks=2, limit=GLOBAL):
    """The camera's likely shifts (dy, dx), b[y + dy, x + dx] ~ a[y, x]: the strongest peaks of the phase
    correlation of the half-size lumas away from no shift (the weapon and the HUD hold still and would win)."""
    la, lb = a.sum(axis=2), b.sum(axis=2)
    h, w = la.shape
    win = np.outer(np.hanning(h), np.hanning(w))
    fa = np.fft.rfft2((la - la.mean()) * win)
    fb = np.fft.rfft2((lb - lb.mean()) * win)
    r = fb * np.conj(fa)
    r /= np.abs(r) + 1e-6
    c = np.fft.fftshift(np.fft.irfft2(r, s=(h, w)))
    cy, cx = h // 2, w // 2
    yy, xx = np.ogrid[:h, :w]
    c[(np.abs(yy - cy) > limit) | (np.abs(xx - cx) > limit)] = -np.inf
    out = []
    for _ in range(peaks + 1):
        c[(np.abs(yy - cy) <= LOCAL) & (np.abs(xx - cx) <= LOCAL)] = -np.inf   # the local search covers these
        for py, px in out:
            c[(np.abs(yy - cy - py) <= LOCAL) & (np.abs(xx - cx - px) <= LOCAL)] = -np.inf
        k = int(np.argmax(c))
        if not np.isfinite(c.flat[k]):
            break
        py, px = np.unravel_index(k, c.shape)
        out.append((int(py - cy), int(px - cx)))
        if len(out) == peaks:
            break
    return out


def block_match(a, b, centres, r=LOCAL, hb=BLOCK // 2):
    """Each hb x hb block of a (half size) matched in b around each centre +-r: (residual, dy, dx) per block."""
    h, w, _ = a.shape
    P = r + GLOBAL + 1
    bp = np.pad(b, ((P, P), (P, P), (0, 0)), mode="edge")
    by, bx = h // hb, w // hb
    best = np.full((by, bx), np.inf, np.float32)
    sy = np.zeros((by, bx), np.int16)
    sx = np.zeros((by, bx), np.int16)
    seen = set()
    near = sorted(((y, x) for y in range(-r, r + 1) for x in range(-r, r + 1)), key=lambda v: abs(v[0]) + abs(v[1]))
    for cy, cx in centres:
        for oy, ox in near:          # nearest first, and a later shift must do better: a flat block stays put
            dy, dx = cy + oy, cx + ox
            if (dy, dx) in seen:
                continue
            seen.add((dy, dx))
            d = np.abs(a - bp[P + dy:P + dy + h, P + dx:P + dx + w]).sum(axis=2)
            e = d.reshape(by, hb, bx, hb).mean(axis=(1, 3))
            m = e < best - 0.5
            best[m] = e[m]
            sy[m] = dy
            sx[m] = dx
    return best, sy, sx


def matches(a, progress=None):
    """For each frame and each of OFFS: the block residuals (stream units) and shifts (stream pixels)."""
    n, h, w, _ = a.shape
    H = half(a)
    by, bx = h // BLOCK, w // BLOCK
    E = np.full((n, len(OFFS), by, bx), np.inf, np.float32)
    SY = np.zeros((n, len(OFFS), by, bx), np.int16)
    SX = np.zeros((n, len(OFFS), by, bx), np.int16)
    for i in range(n):
        for k, o in enumerate(OFFS):
            j = i + o
            if 0 <= j < n:
                e, sy, sx = block_match(H[i], H[j], [(0, 0)] + global_shifts(H[i], H[j]))
                E[i, k], SY[i, k], SX[i, k] = e, sy * 2, sx * 2
        if progress and i % 100 == 0:
            progress(i, n)
    return E, SY, SX


def grow(m, k=1):
    out = m.copy()
    p = np.pad(m, k)
    for dy in range(2 * k + 1):
        for dx in range(2 * k + 1):
            out |= p[dy:dy + m.shape[0], dx:dx + m.shape[1]]
    return out


def maxf(a, k=1):
    p = np.pad(a, k, mode="edge")
    out = a.copy()
    for dy in range(2 * k + 1):
        for dx in range(2 * k + 1):
            np.maximum(out, p[dy:dy + a.shape[0], dx:dx + a.shape[1]], out=out)
    return out


def label(mask):
    """8-connected components of a small boolean map: (labels, count)."""
    lab = np.zeros(mask.shape, np.int32)
    n = 0
    hh, ww = mask.shape
    for y, x in zip(*np.nonzero(mask)):
        if lab[y, x]:
            continue
        n += 1
        st = [(y, x)]
        lab[y, x] = n
        while st:
            cy, cx = st.pop()
            for ny, nx in ((cy - 1, cx), (cy + 1, cx), (cy, cx - 1), (cy, cx + 1),
                           (cy - 1, cx - 1), (cy - 1, cx + 1), (cy + 1, cx - 1), (cy + 1, cx + 1)):
                if 0 <= ny < hh and 0 <= nx < ww and mask[ny, nx] and not lab[ny, nx]:
                    lab[ny, nx] = n
                    st.append((ny, nx))
    return lab, n


def predict(a, i, E, SY, SX, only=None, rigid=False):
    """Frame i as its neighbours' best block matches (refined +-1 at full size), and which neighbour each used;
    only: the one neighbour (an index into OFFS) to take every block from; rigid: each block from no shift or the
    shift most blocks took only (a block free to move explains a sprite away with a neighbouring one)."""
    n, h, w, _ = a.shape
    by, bx = h // BLOCK, w // BLOCK
    ev = np.where(np.isfinite(E[i]), E[i], np.inf)
    kb = np.argmin(ev, axis=0) if only is None else np.full((by, bx), only)
    yy0 = (np.arange(by)[:, None] * BLOCK + np.zeros((1, bx), int))
    xx0 = (np.zeros((by, 1), int) + np.arange(bx)[None, :] * BLOCK)
    iy = np.arange(BLOCK)
    t = a[i].astype(np.int16)
    best = np.full((by, bx), np.inf)
    pred = np.zeros_like(t)
    for k in range(len(OFFS)):
        j = i + OFFS[k]
        if not 0 <= j < n:
            continue
        sel = kb == k
        if not sel.any():
            continue
        src = a[j].astype(np.int16)
        tb = t.reshape(by, BLOCK, bx, BLOCK, 3).transpose(0, 2, 1, 3, 4)
        pb = pred.reshape(by, BLOCK, bx, BLOCK, 3).transpose(0, 2, 1, 3, 4)     # a view: writes land in pred
        # each block's own shift, then the shift most blocks took (a lone block's half-size match can be off)
        vals, cnt = np.unique(np.stack([SY[i, k].ravel(), SX[i, k].ravel()], axis=1), axis=0, return_counts=True)
        my, mx = (int(v) for v in vals[int(np.argmax(cnt))])
        bases = [(np.zeros((by, bx), int), np.zeros((by, bx), int))] if rigid else [(SY[i, k], SX[i, k])]
        bases.append((np.full((by, bx), my), np.full((by, bx), mx)))
        for (base_y, base_x), (ry, rx) in [(b, r) for b in bases for r in
                                           ((0, 0), (-1, 0), (1, 0), (0, -1), (0, 1), (-1, -1), (-1, 1), (1, -1), (1, 1))]:
            ys = np.clip((yy0 + base_y + ry)[:, :, None, None] + iy[None, None, :, None], 0, h - 1)
            xs = np.clip((xx0 + base_x + rx)[:, :, None, None] + iy[None, None, None, :], 0, w - 1)
            p = src[ys, xs]                                                       # by, bx, 8, 8, 3
            e = np.abs(tb - p).sum(axis=(2, 3, 4)).astype(np.float64)
            m = sel & (e < best - 32)
            best[m] = e[m]
            pb[m] = p[m]
    return pred, kb


def context(E, i):
    """The neighbours' own residual without frame i: max over i-1 and i+1, grown by a block."""
    n = E.shape[0]
    parts = []
    if i - 1 >= 0:
        parts.append(np.minimum(np.minimum(E[i - 1, 0], E[i - 1, 1]), E[i - 1, 3]))   # i-3, i-2, i+1
    if i + 1 < n:
        parts.append(np.minimum(np.minimum(E[i + 1, 0], E[i + 1, 2]), E[i + 1, 3]))   # i-1, i+2, i+3
    c = np.maximum.reduce(parts) if parts else np.zeros(E.shape[2:], np.float32)
    return maxf(np.where(np.isfinite(c), c, 1e9), 1)


def block_stats(t, p):
    """Per 8x8 block of frame t and its prediction p (int16 HxWx3): detail across x and y (mean |difference| of
    the RGB sum between neighbouring pixels), the luminance and colour change, saturation, structure correlation."""
    h, w, _ = t.shape
    by, bx = h // BLOCK, w // BLOCK

    def blocks(a):
        return a.reshape(by, BLOCK, bx, BLOCK, *a.shape[2:]).swapaxes(1, 2)   # by, bx, 8, 8, ...

    lt, lp = blocks(t.sum(axis=2).astype(np.float32)), blocks(p.sum(axis=2).astype(np.float32))
    st = {}
    st["tx"] = np.abs(np.diff(lt, axis=3)).mean(axis=(2, 3))
    st["ty"] = np.abs(np.diff(lt, axis=2)).mean(axis=(2, 3))
    st["px"] = np.abs(np.diff(lp, axis=3)).mean(axis=(2, 3))
    st["py"] = np.abs(np.diff(lp, axis=2)).mean(axis=(2, 3))
    tb, pb = blocks(t).astype(np.float32), blocks(p).astype(np.float32)
    d = (tb - pb).mean(axis=(2, 3))                                         # by, bx, 3
    st["dl"] = d.mean(axis=2)
    st["chroma"] = d - st["dl"][..., None]
    st["sat"] = ((tb.max(axis=4) >= 250) | (tb.min(axis=4) >= 215)).mean(axis=(2, 3))
    ct, cp = lt - lt.mean(axis=(2, 3), keepdims=True), lp - lp.mean(axis=(2, 3), keepdims=True)
    den = np.sqrt((ct ** 2).sum(axis=(2, 3)) * (cp ** 2).sum(axis=(2, 3)))
    st["corr"] = np.where(den > 64 * 9, (ct * cp).sum(axis=(2, 3)) / np.maximum(den, 1), 0.0)
    return st


def line_fit(ys, xs):
    """(length, rms width, share within 2 px of the principal line) of a set of pixels."""
    if len(ys) < 3:
        return 0.0, 0.0, 0.0
    pts = np.stack([ys, xs], axis=1).astype(np.float64)
    c = pts - pts.mean(axis=0)
    _, vec = np.linalg.eigh(c.T @ c)
    along, across = c @ vec[:, 1], c @ vec[:, 0]
    return float(along.max() - along.min()), float(np.sqrt((across ** 2).mean())), float((np.abs(across) <= 2).mean())


def describe(t, p, pm, blk, st):
    """The numbers of one region: t the frame, p its prediction, pm the region's pixels, blk its blocks, st the
    frame's block_stats."""
    ys, xs = np.nonzero(pm)
    tv, pv = t[pm].astype(np.float64), p[pm].astype(np.float64)
    sat = st["sat"][blk] > 0.5
    detail_t = st["tx"] + st["ty"]
    detail_p = st["px"] + st["py"]
    lost = ((detail_t < 0.4 * detail_p) & (detail_p >= 12)) | ((st["tx"] < 0.3 * st["px"]) & (st["px"] >= 9))
    lost = lost[blk] & ~sat
    d = (tv - pv).mean(axis=0)
    return {
        "area": int(pm.sum()), "box": [int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1],
        "col": [round(float(v)) for v in tv.mean(axis=0)], "pcol": [round(float(v)) for v in pv.mean(axis=0)],
        "dl": round(float(d.mean()), 1), "up": round(float((tv >= pv - 4).all(axis=1).mean()), 2),
        "sat": round(float(sat.mean()), 2), "lost": int(lost.sum()),
        "dt": round(float(detail_t[blk].mean()), 1), "dp": round(float(detail_p[blk].mean()), 1),
    }


def classify(f, frac):
    """The verdict on one region's numbers: (kind or None, score, why)."""
    if frac > VIEW:
        return None, 0.0, "view"
    if f["lost"] >= 6 and f["sat"] < 0.5:
        return "slab", float(f["lost"]), f"{f['lost']} blocks lost their detail"
    return None, 0.0, "kept"


T_TINT = 15.0        # a tinted block: unexplained above this (a tint moves the colour only a little) ...
TINT_CH = 10.0       # ... its colour moved this far off its luminance's ...
TINT_BLOCKS = 4      # ... the same way in this many touching blocks, its structure kept


def tints(O, ctx, st):
    """Surfaces whose colour moved off without light added (an olive floor): blocks that match the neighbours'
    structure (correlation above 0.6) but not their colour, the chroma moved at least TINT_CH one way, no brighter.
    A muzzle flash's light tints yellow too, but brightens. Returns [(blocks, chroma, block mask)]."""
    ch = st["chroma"]
    chn = np.linalg.norm(ch, axis=2)
    cand = ((O > T_TINT) & (ctx < C_CTX * O) & (st["corr"] > 0.6) & (chn >= TINT_CH)
            & (st["dl"] <= 2) & (st["dl"] >= -40) & (st["sat"] < 0.5))
    if cand.sum() < TINT_BLOCKS:
        return []
    lab, n = label(cand)
    out = []
    for k in range(1, n + 1):
        m = lab == k
        if m.sum() < TINT_BLOCKS:
            continue
        v = ch[m]
        mean = v.mean(axis=0)
        cos = (v @ mean) / np.maximum(np.linalg.norm(v, axis=1) * np.linalg.norm(mean), 1e-6)
        if (cos > 0.8).sum() >= TINT_BLOCKS:
            out.append((int((cos > 0.8).sum()), [round(float(c)) for c in mean], m))
    return out


CELL = 4             # the moved-sprite search's cell, stream pixels
T_SPRITE = 90        # a sprite's pixel: this much brighter (RGB summed) than anything near it in both neighbours
T_DARK = 45          # a spike's pixel: this much darker than anything near it in both neighbours ...
NEAR = 2             # ... near: within this many pixels of where the neighbour's block shift puts it


def median3(m):
    """The 3x3 median of a small integer map (edges repeated)."""
    return median_blocks(m, 3)


def aligned(a, i, k, SY, SX):
    """The luminance of neighbour i+OFFS[k] warped onto frame i by the blocks' shifts, each the median of its 3x3
    blocks' (one block can be fooled by a sprite drawn away from its place; its neighbours are not)."""
    n, h, w, _ = a.shape
    sy = np.kron(median3(SY[i, k]), np.ones((BLOCK, BLOCK), int))
    sx = np.kron(median3(SX[i, k]), np.ones((BLOCK, BLOCK), int))
    yy, xx = np.mgrid[0:h, 0:w]
    return a[i + OFFS[k]].sum(axis=2, dtype=np.int32)[np.clip(yy + sy, 0, h - 1), np.clip(xx + sx, 0, w - 1)]


def news(a, i, SY, SX):
    """Frame i's luminance, the neighbours' (warped onto i), the pixels brighter (added) or darker (dark) than
    anything within NEAR pixels in both i-1 and i+1, the pixels of both neighbours brighter than anything near them
    in i (missing), and those of each neighbour alone (cores)."""
    L = a[i].sum(axis=2, dtype=np.int32)
    N = [aligned(a, i, OFFS.index(o), SY, SX) for o in (-1, 1)]
    hiL, hiN = maxf(L, NEAR), [maxf(v, NEAR) for v in N]
    loN = [-maxf(-v, NEAR) for v in N]
    added = (L > hiN[0] + T_SPRITE) & (L > hiN[1] + T_SPRITE)
    # (the two neighbours' warps may disagree by a pixel, and a digit's stroke is one pixel wide)
    cores = [v > hiL + T_SPRITE for v in N]
    missing = grow(cores[0], 1) & grow(cores[1], 1)
    dark = (L < loN[0] - T_DARK) & (L < loN[1] - T_DARK)
    return L, N, added, missing, dark, cores


def blobs(cnt, lo, iso):
    """Cells with at least lo pixels whose 5x5 cell neighbourhood holds at most iso: small isolated marks."""
    p = np.pad(cnt, 2)
    around = sum(p[dy:dy + cnt.shape[0], dx:dx + cnt.shape[1]] for dy in range(5) for dx in range(5))
    return np.argwhere((cnt >= lo) & (around <= iso))


def mark_window(L, mask, y0, x0, size=12):
    """The mark in a size x size window at (y0, x0): its centroid (absolute) and bounding box height and width."""
    m = mask[y0:y0 + size, x0:x0 + size]
    ys, xs = np.nonzero(m)
    return (y0 + ys.mean(), x0 + xs.mean()), int(ys.max() - ys.min() + 1), int(xs.max() - xs.min() + 1), len(ys)


def same_shape(A, ca, B, cb, hh, ww):
    """The normalised correlation of two luminance images in hh x ww windows centred on ca and cb, at the best of
    +-1 pixel."""
    h, w = A.shape
    best = -1.0
    ya, xa = int(round(ca[0])) - hh // 2, int(round(ca[1])) - ww // 2
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            yb, xb = int(round(cb[0])) - hh // 2 + dy, int(round(cb[1])) - ww // 2 + dx
            if min(ya, xa, yb, xb) < 0 or max(ya, yb) + hh > h or max(xa, xb) + ww > w:
                continue
            p = A[ya:ya + hh, xa:xa + ww].astype(np.float64)
            q = B[yb:yb + hh, xb:xb + ww].astype(np.float64)
            p, q = p - p.mean(), q - q.mean()
            den = np.sqrt((p * p).sum() * (q * q).sum())
            if den > 0:
                best = max(best, float((p * q).sum() / den))
    return best


def moved_sprites(L, N, added, missing, cores):
    """A small bright sprite that frames i-1 and i+1 both draw at one place and frame i draws elsewhere nearby: an
    added mark in i next to a missing one, the two alike (the same shape, as bright, standing out alike). cores: the
    missing pixels in each neighbour (missing is their union grown by a pixel). Returns (score, added (x, y),
    missing (x, y), the marks' shape correlation) or None."""
    h, w = L.shape
    if not added.any() or not missing.any():
        return None
    cy, cx = h // CELL, w // CELL
    ca = added[:cy * CELL, :cx * CELL].reshape(cy, CELL, cx, CELL).sum(axis=(1, 3))
    cm = missing[:cy * CELL, :cx * CELL].reshape(cy, CELL, cx, CELL).sum(axis=(1, 3))
    best = None
    for ay, ax in blobs(ca, 3, 40):
        for my, mx in blobs(cm, 3, 80):
            if abs(my - ay) > 2 or not 2 <= abs(mx - ax) <= 14:
                continue
            y0a, x0a, y0m, x0m = ay * CELL - 4, ax * CELL - 4, my * CELL - 4, mx * CELL - 4
            if min(y0a, x0a, y0m, x0m) < 0 or max(y0a, y0m) + 12 > h or max(x0a, x0m) + 12 > w:
                continue
            if not all(c[y0m:y0m + 12, x0m:x0m + 12].any() for c in cores):
                continue
            pa = L[y0a:y0a + 12, x0a:x0a + 12]
            am = added[y0a:y0a + 12, x0a:x0a + 12]
            mm = missing[y0m:y0m + 12, x0m:x0m + 12]
            # as bright as the missing mark in both neighbours (their peaks: missing is grown), and standing out of
            # its surroundings in i as that mark stands out of its own in the neighbours
            bright_a = float(pa[am].max())
            bright_m = [float(v[y0m:y0m + 12, x0m:x0m + 12][mm].max()) for v in N]
            ratio = min(min(bright_a, b) / max(bright_a, b, 1.0) for b in bright_m)
            stand_a = bright_a - float(np.median(pa))
            stand_m = min(b - float(np.median(v[y0m:y0m + 12, x0m:x0m + 12])) for b, v in zip(bright_m, N))
            if ratio < 0.7 or stand_a < T_SPRITE or stand_m < T_SPRITE:
                continue
            # the same shape: like bounding boxes, and the luminance around each mark alike
            (cya, hha, wwa, na) = mark_window(L, added, y0a, x0a)
            shapes = []
            for c, v in zip(cores, N):
                cym, hhm, wwm, nm = mark_window(v, c, y0m, x0m)
                if abs(hha - hhm) > 2 or abs(wwa - wwm) > 2 or not 0.5 <= na / nm <= 2:
                    shapes.append(-1.0)
                    continue
                shapes.append(same_shape(L, cya, v, cym, max(hha, hhm) + 2, max(wwa, wwm) + 2))
            corr = float(np.mean(shapes))
            if corr < 0.5 or min(shapes) < 0.3:
                continue
            score = float(na + ca[ay, ax] + cm[my, mx])
            if best is None or score > best[0]:
                best = (score, (int(ax * CELL + 2), int(ay * CELL + 2)), (int(mx * CELL + 2), int(my * CELL + 2)),
                        round(corr, 2))
    return best


def ridges(L):
    """Pixels on a thin dark line: darker than the pixels two steps away on both sides, in one of four directions."""
    P = np.pad(L, 2, mode="edge")
    h, w = L.shape
    best = np.full(L.shape, -10 ** 6, np.int32)
    for dy, dx in ((0, 2), (2, 0), (2, 2), (2, -2)):
        a = P[2 + dy:2 + dy + h, 2 + dx:2 + dx + w]
        b = P[2 - dy:2 - dy + h, 2 - dx:2 - dx + w]
        np.maximum(best, np.minimum(a, b) - L, out=best)
    return best > T_DARK


SPIKE_LEN = 35       # a spike: a dark line at least this long (stream pixels) ...
SPIKE_WID = 2.5      # ... this thin (rms across) ...
SPIKE_IN = 0.8       # ... with this share of its pixels within 2 px of one straight line


def spikes(L, dark):
    """Thin straight dark lines in frame i that its neighbours have nowhere near: [(length, width, inline share,
    box)]. A line broken where it crosses something bright (a muzzle flash) is joined from its straight pieces."""
    ridge = ridges(L) & dark
    if ridge.sum() < 20 or ridge.sum() > 4000:
        return []
    lab, n = label(grow(ridge, 1))
    segs = []
    for k in range(1, n + 1):
        ys, xs = np.nonzero((lab == k) & ridge)
        if len(ys) < 6:
            continue
        pts = np.stack([ys, xs], axis=1).astype(np.float64)
        c = pts.mean(axis=0)
        _, vec = np.linalg.eigh((pts - c).T @ (pts - c))
        d = vec[:, 1]
        length, width, inline = line_fit(ys, xs)
        if length >= 6 and width <= SPIKE_WID and inline >= SPIKE_IN:
            segs.append((ys, xs, c, d))
    # join pieces on one line: directions within 12 degrees, each centre within 3 px of the other's line, the gap
    # between them along it under 40 px
    parent = list(range(len(segs)))

    def root(k):
        while parent[k] != k:
            parent[k] = parent[parent[k]]
            k = parent[k]
        return k

    for p in range(len(segs)):
        for q in range(p + 1, len(segs)):
            (yp, xp, cp, dp), (yq, xq, cq, dq) = segs[p], segs[q]
            if abs(float(dp @ dq)) < np.cos(np.radians(12)):
                continue
            off = cq - cp
            perp = abs(off[0] * dp[1] - off[1] * dp[0])
            perq = abs(-off[0] * dq[1] + off[1] * dq[0])
            if max(perp, perq) > 3:
                continue
            ap = (np.stack([yp, xp], 1) - cp) @ dp
            aq = (np.stack([yq, xq], 1) - cp) @ dp
            gap = max(aq.min() - ap.max(), ap.min() - aq.max(), 0.0)
            if gap < 40:
                parent[root(q)] = root(p)
    groups = {}
    for k in range(len(segs)):
        groups.setdefault(root(k), []).append(k)
    out = []
    for ks in groups.values():
        ys = np.concatenate([segs[k][0] for k in ks])
        xs = np.concatenate([segs[k][1] for k in ks])
        if len(ys) < 20:
            continue
        length, width, inline = line_fit(ys, xs)
        if length < SPIKE_LEN or width > SPIKE_WID or inline < SPIKE_IN:
            continue
        out.append((length, width, inline, [int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1]))
    return out


def median_blocks(m, k):
    """The k x k median of a small integer map (edges repeated)."""
    r = k // 2
    p = np.pad(m, r, mode="edge")
    st = np.stack([p[dy:dy + m.shape[0], dx:dx + m.shape[1]] for dy in range(k) for dx in range(k)])
    return np.median(st, axis=0).astype(int)


def warp(a, i, k, SY, SX, med=SMOOTH):
    """Neighbour i+OFFS[k] (RGB) warped onto frame i by its blocks' shifts, each the median of the med x med blocks
    around it: the camera's and the weapon's motion, which a fault's region cannot pull to explain itself away."""
    n, h, w, _ = a.shape
    sy = np.kron(median_blocks(SY[i, k], med), np.ones((BLOCK, BLOCK), int))
    sx = np.kron(median_blocks(SX[i, k], med), np.ones((BLOCK, BLOCK), int))
    yy, xx = np.mgrid[0:h, 0:w]
    return a[i + OFFS[k]][np.clip(yy + sy, 0, h - 1), np.clip(xx + sx, 0, w - 1)].astype(np.int16)


def block_res(x, y, r=2):
    """Per block, the mean |x - y| (RGB summed) at the best shift of y within +-r pixels."""
    h, w, _ = x.shape
    yp = np.pad(y, ((r, r), (r, r), (0, 0)), mode="edge")
    best = None
    for dy in range(-r, r + 1):
        for dx in range(-r, r + 1):
            d = np.abs(x - yp[r + dy:r + dy + h, r + dx:r + dx + w]).sum(axis=2)
            e = d.reshape(h // BLOCK, BLOCK, w // BLOCK, BLOCK).mean(axis=(1, 3))
            best = e if best is None else np.minimum(best, e)
    return best


def two_sided(a, i, SY, SX):
    """Frame i against i-2, i-1, i+1 and i+2 warped onto it: the blocks' residual against the nearest of them (D),
    the residual between an earlier and a later one (Dpn: low where some frame before and some frame after agree;
    the pairs skip i's neighbours when those have faults of their own), and the prediction from the nearest."""
    n = a.shape[0]
    t = a[i].astype(np.int16)
    P, R = {}, {}
    for o in OFFS:
        if 0 <= i + o < n:
            P[o] = warp(a, i, OFFS.index(o), SY, SX)
            R[o] = block_res(t, P[o], 1)
    D = np.minimum.reduce(list(R.values()))
    pairs = [block_res(P[p], P[q], 1) for p in (-1, -2) for q in (1, 2) if p in P and q in P]
    Dpn = np.minimum.reduce(pairs) if pairs else np.zeros_like(D)
    pred = np.zeros_like(t)
    best = np.full(D.shape, np.inf)
    for o, r in R.items():
        m = r < best
        best[m] = r[m]
        pred[np.kron(m, np.ones((BLOCK, BLOCK), bool))] = P[o][np.kron(m, np.ones((BLOCK, BLOCK), bool))]
    return D, Dpn, pred


def scan(a, seqs, gxs, E, SY, SX, keep_all=False):
    """Every region of every frame with its verdict."""
    n, h, w, _ = a.shape
    O = np.where(np.isfinite(E), E, np.inf).min(axis=1)
    out = []
    for i in range(1, n - 1):
        unexpl = O[i] > T_BLOCK
        frac = float(unexpl.mean())
        ctx = context(E, i)
        pred, _ = predict(a, i, E, SY, SX)
        t = a[i].astype(np.int16)
        if frac <= BUSY:
            L, N, added, missing, dark, cores = news(a, i, SY, SX)
            mv = moved_sprites(L, N, added, missing, cores)
            if mv:
                (ax, ay), (mx, my) = mv[1], mv[2]
                out.append({"seq": seqs[i], "gx": gxs[i], "kind": "moved", "score": mv[0],
                            "why": f"a sprite at {mx},{my} in the neighbours drawn at {ax},{ay} (shape {mv[3]})",
                            "frac": round(frac, 2), "blocks": 0, "area": 0,
                            "box": [min(ax, mx) - 6, min(ay, my) - 6, max(ax, mx) + 6, max(ay, my) + 6]})
            for length, width, inline, box in spikes(L, dark):
                out.append({"seq": seqs[i], "gx": gxs[i], "kind": "spike", "score": round(length / 10, 1),
                            "why": f"a dark line {length:.0f} px long, {width:.1f} px wide ({inline:.0%} on the line)",
                            "frac": round(frac, 2), "blocks": 0, "area": 0, "box": box})
        if frac > VIEW:
            continue
        # the slabs and tints, judged twice: against the neighbours' blocks free to move (a block unexplained by
        # any of i-2..i+2 while i-1 and i+1 are explained without i), and against the neighbours warped by the
        # camera's and the weapon's motion only (what a frame before and a frame after agree on and i not: a flat
        # region the free blocks explain away with some other flat region)
        D, Dpn, pred2 = two_sided(a, i, SY, SX)
        ways = [((O[i] > T_BLOCK) & (ctx < C_CTX * O[i]), O[i], ctx, pred), ((D > T_BLOCK) & (Dpn < C_CTX * D), D, Dpn, pred2)]
        tinted = np.zeros(D.shape, bool)
        slabbed = np.zeros(D.shape, bool)
        for U, res, cx_, pr in ways:
            st = block_stats(t, pr)
            for nb, chroma, m in tints(res, cx_, st):
                if (m & tinted).any():
                    continue
                tinted |= m
                ys, xs = np.nonzero(m)
                out.append({"seq": seqs[i], "gx": gxs[i], "kind": "tint", "score": float(nb),
                            "why": f"{nb} blocks' colour moved {chroma} (RGB, luminance kept)", "frac": round(frac, 2),
                            "blocks": nb, "area": nb * BLOCK * BLOCK,
                            "box": [int(xs.min()) * BLOCK, int(ys.min()) * BLOCK, int(xs.max() + 1) * BLOCK,
                                    int(ys.max() + 1) * BLOCK]})
            if not U.any():
                continue
            r = np.abs(t - pr).sum(axis=2)
            lab, nl = label(U)
            for k in range(1, nl + 1):
                blk = lab == k
                pm = np.kron(blk, np.ones((BLOCK, BLOCK), bool)) & (r > T_PIXEL)
                if pm.sum() < 20:
                    continue
                f = describe(t, pr, pm, blk, st)
                kind, score, why = classify(f, frac)
                if kind and (blk & slabbed).any():
                    continue
                if kind:
                    slabbed |= blk
                if kind or keep_all:
                    out.append({"seq": seqs[i], "gx": gxs[i], "kind": kind, "score": round(score, 1), "why": why,
                                "frac": round(frac, 2), "blocks": int(blk.sum()), **f})
    return out


def write_picture(path, a, i, box):
    """Frames i-1, i (the region boxed in red) and i+1 side by side, twice the size."""
    n, h, w, _ = a.shape
    x0, y0, x1, y1 = (max(0, box[0] - 1), max(0, box[1] - 1), min(w - 1, box[2]), min(h - 1, box[3]))
    mid = a[i].copy()
    for y in (y0, y1):
        mid[y, x0:x1 + 1] = (255, 0, 0)
    for x in (x0, x1):
        mid[y0:y1 + 1, x] = (255, 0, 0)
    gap = np.full((h, 4, 3), 255, np.uint8)
    img = np.concatenate([a[max(i - 1, 0)], gap, mid, gap, a[min(i + 1, n - 1)]], axis=1).repeat(2, 0).repeat(2, 1)
    shotstream.write_png(path, img.shape[1], img.shape[0], np.ascontiguousarray(img).tobytes())


def load_or_match(a, cache, progress=None):
    if cache and os.path.exists(cache):
        z = np.load(cache)
        if z["E"].shape[0] == a.shape[0]:
            return z["E"], z["SY"], z["SX"]
    E, SY, SX = matches(a, progress)
    if cache:
        np.savez_compressed(cache, E=E, SY=SY, SX=SX)
    return E, SY, SX


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("file")
    ap.add_argument("--range")
    ap.add_argument("--cache")
    ap.add_argument("--out")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--dump", action="store_true")
    ap.add_argument("--debug", type=int, metavar="SEQ")
    a = ap.parse_args(argv)
    if np is None:
        print("frame_faults: needs numpy", file=sys.stderr)
        return 2
    try:
        with open(a.file, "rb") as f:
            s = shotstream.parse(f.read())
    except (OSError, shotstream.StreamError) as e:
        print(f"frame_faults: {a.file}: {e}", file=sys.stderr)
        return 1
    rgb, seqs, gxs = frames_rgb(s, a.range)
    E, SY, SX = load_or_match(rgb, a.cache, lambda i, n: print(f"  matching {i}/{n}", file=sys.stderr))
    if a.debug is not None:
        i = seqs.index(a.debug)
        pred, _ = predict(rgb, i, E, SY, SX)
        t = rgb[i].astype(np.int16)
        r = np.clip(np.abs(t - pred).sum(axis=2), 0, 255).astype(np.uint8)
        O = np.where(np.isfinite(E), E, np.inf).min(axis=1)
        U = (O[i] > T_BLOCK) & (context(E, i) < C_CTX * O[i])
        um = np.kron(U, np.ones((BLOCK, BLOCK), bool))
        img = np.concatenate([rgb[i - 1], rgb[i], pred.astype(np.uint8), rgb[i + 1],
                              np.stack([r, r * um, r * 0], axis=2).astype(np.uint8)], axis=1)
        path = os.path.join(a.out or ".", f"debug_{a.debug}.png")
        shotstream.write_png(path, img.shape[1], img.shape[0], np.ascontiguousarray(img).tobytes())
        print(path)
        return 0
    found = scan(rgb, seqs, gxs, E, SY, SX, keep_all=a.all or a.dump)
    for f in found:
        if a.dump:
            print(json.dumps(f))
        else:
            x0, y0, x1, y1 = f["box"]
            extra = (f" colour {f['col']} where the neighbours show {f['pcol']}, detail {f['dt']} vs {f['dp']}"
                     if "col" in f else "")
            print(f"{f['seq']:6d} gx {f['gx']:6d} {f['kind'] or '-':6s} {f['score']:6.1f} box {x0},{y0}-{x1},{y1}: "
                  f"{f['why']}{extra}")
    if a.out:
        os.makedirs(a.out, exist_ok=True)
        for f in found:
            if f["kind"]:
                write_picture(os.path.join(a.out, f"{s.name or 'stream'}_{f['seq']:05d}_{f['kind']}.png"),
                              rgb, seqs.index(f["seq"]), f["box"])
    nf = sum(1 for f in found if f["kind"])
    print(f"{s.name}: {len(seqs)} frames, {nf} faults in {len({f['seq'] for f in found if f['kind']})} frames")
    return 3 if nf else 0


if __name__ == "__main__":
    sys.exit(main())
