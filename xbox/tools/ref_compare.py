#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Captures drawn by an independent reference and by WiiLibs' GX path, compared: what we approximate or miss, as numbers.

    ref_compare.py CAPTURE|RESULTS ... --ref PATH/refrender --replay PATH/xbox_nv2a_replay [--out DIR]
                   [--attribute] [--frame N] [--top N] [--chunk N] [--jobs N] [--reuse]

The reference is refrender (kept outside the repository: it is GPL): xemu's own NV2A
(its PFIFO pusher, its PGRAPH and its OpenGL renderer, headless on Mesa's llvmpipe) run on a capture
(xbox/gpu/nv2a_capture.h). It shares no code with WiiLibs: it reads the capture by its layout and draws the push
buffers as an Xbox emulator does, so what it shows is what Halo asked the NV2A for, drawn by a renderer that is
not ours. Ours is `xbox_nv2a_replay --png-gx` (the GX backend over the host's software GX, wl/gxsoft).

Each argument is a capture or an SD card's results folder (its play/*.cap). For each capture (its set: the file's name):
- both renderers' frames, <out>/<set>/ref and <out>/<set>/gx (frame_NNNN.png: the n-th frame a flip shows; the two
  count frames alike), their logs (ref/summary.txt: xemu's draws and clears, which must equal the model's; gx.log:
  the replay's -v, each draw described);
- for each frame both have: the pixels whose largest channel difference is above 8 and above 32, the mean difference,
  the largest, the PSNR, and the share above 32 in each cell of a 4x3 grid (the worst named);
- <out>/<set>_side.png for the last frame compared: the reference, ours, and the reference darkened with the pixels
  above 8 marked yellow and above 32 red;
- with --attribute, the frame's differences put on the draws that made them: both renderers draw the frame again,
  the reference giving its target after each draw (--draws A:B) and ours its EFB (--efb-after N: the same draw
  numbers, counted from 0 in the capture); a draw's new differences are the pixels above 32 after it that were not
  before it, and those it took away; the --top N draws by new differences are listed with what the replay said of
  them (the draw line: program, combiners, textures, raster state; psh's approximations; what GX covered). Only
  draws into a target of the shown surface's size are counted (Halo draws its scene into one buffer and copies it into
  the shown one: both are drawn in GX's EFB), each target's differences kept apart; a draw into a texture target
  shows later, through the draws that read it. The frames go through <out>/<set>/attr a --chunk at a time (64 draws at most: the replay takes 64 --efb-after)
  and are deleted.

The table goes to <out>/ref_compare.txt and the standard output; the attribution to <out>/<set>_draws.txt.
Exit status: 0 when every capture was drawn by both, 1 when one failed, 2 bad usage.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import png_compare  # noqa: E402  (read_picture, write_png)

try:
    import numpy as np
except ImportError:  # pragma: no cover
    np = None

THRESHOLDS = (8, 32)
GRID = (4, 3)

REF_FRAME_RE = re.compile(r"^frame (\d+): flip \d+, (\d+) draws \((\d+) in all\), (\d+) clears; shown ([0-9a-f]+)")
REF_TOTAL_RE = re.compile(r"^xemu: (\d+) draws, (\d+) clears, (\d+) frames")
REF_COVER_RE = re.compile(r"^coverage: .*; (\d+) draws read a texture")
REF_DRAW_RE = re.compile(r"^draw (\d+) target ([0-9a-f]+) (\d+)x(\d+) frame (\d+)(?: prim (\d+) ([\w-]+) (\d+))?")
GX_MODEL_RE = re.compile(r"^\s+(\d+) draws, \d+ vertices, (\d+) clears, (\d+) frames")
GX_DRAW_RE = re.compile(r"^  draw (\d+): (.*)$")
GX_COUNT_RE = re.compile(r"^[a-z-]+ x(\d+)")
GX_FLIP_RE = re.compile(r"^flip \d+: (\d+) draws")


@dataclass
class FrameResult:
    index: int
    over: dict[int, float]
    mean: float
    largest: int
    psnr: float
    cells: list[float]


@dataclass
class SetResult:
    name: str
    capture: Path
    ok: bool = True
    error: str = ""
    ref_draws: int = -1
    ref_clears: int = -1
    gx_draws: int = -1
    gx_clears: int = -1
    ref_frames: int = 0
    gx_frames: int = 0
    uncovered: int = 0
    aligned: str = ""
    frames: list[FrameResult] = field(default_factory=list)
    attribution: list[str] = field(default_factory=list)


def run(cmd: list[str], log: Path, env: dict | None = None) -> int:
    with open(log, "w") as f:
        return subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, env=env).returncode


def ref_env() -> dict:
    env = dict(os.environ)
    env.setdefault("LIBGL_ALWAYS_SOFTWARE", "1")
    env.setdefault("GALLIUM_DRIVER", "llvmpipe")
    env.setdefault("EGL_PLATFORM", "surfaceless")
    return env


def load(path: Path) -> "np.ndarray":
    w, h, c, px = png_compare.read_picture(path)
    return np.frombuffer(px, dtype=np.uint8).reshape(h, w, c)[:, :, :3].astype(np.int16)


def frames_in(folder: Path) -> list[Path]:
    return sorted(folder.glob("frame_*.png"))


def compare_frames(ref: "np.ndarray", gx: "np.ndarray", index: int) -> FrameResult:
    h = min(ref.shape[0], gx.shape[0])
    w = min(ref.shape[1], gx.shape[1])
    d = np.abs(ref[:h, :w] - gx[:h, :w]).max(axis=2)
    mse = float((np.abs(ref[:h, :w] - gx[:h, :w]).astype(np.float64) ** 2).mean())
    cells = []
    for r in range(GRID[1]):
        for c in range(GRID[0]):
            cell = d[r * h // GRID[1]:(r + 1) * h // GRID[1], c * w // GRID[0]:(c + 1) * w // GRID[0]]
            cells.append(100.0 * float((cell > THRESHOLDS[1]).mean()))
    return FrameResult(index, {t: 100.0 * float((d > t).mean()) for t in THRESHOLDS}, float(d.mean()), int(d.max()),
                       99.0 if mse == 0 else 10.0 * float(np.log10(255.0 * 255.0 / mse)), cells)


def side_picture(ref: "np.ndarray", gx: "np.ndarray", path: Path) -> None:
    h = min(ref.shape[0], gx.shape[0])
    w = min(ref.shape[1], gx.shape[1])
    a, b = ref[:h, :w], gx[:h, :w]
    d = np.abs(a - b).max(axis=2)
    marked = (a // 3).astype(np.int16)
    marked[d > THRESHOLDS[0]] = (255, 255, 0)
    marked[d > THRESHOLDS[1]] = (255, 0, 0)
    out = np.concatenate([a, b, marked], axis=1).clip(0, 255).astype(np.uint8)
    png_compare.write_png(path, out.shape[1], out.shape[0], out.tobytes())


def read_ref_summary(folder: Path, result: SetResult) -> list[tuple[int, int, str]]:
    """(frame, draws in all at its flip, the shown surface) for each frame of the reference"""
    frames = []
    text = (folder / "summary.txt").read_text(errors="replace") if (folder / "summary.txt").exists() else ""
    for line in text.splitlines():
        m = REF_FRAME_RE.match(line)
        if m:
            frames.append((int(m.group(1)), int(m.group(3)), m.group(5)))
        m = REF_TOTAL_RE.match(line)
        if m:
            result.ref_draws, result.ref_clears = int(m.group(1)), int(m.group(2))
        m = REF_COVER_RE.match(line)
        if m:
            result.uncovered = int(m.group(1))
    return frames


def read_gx_log(log: Path, result: SetResult) -> dict[int, list[str]]:
    """each draw's lines in the replay's -v (by its number counted from 0 in the capture)"""
    draws: dict[int, list[str]] = {}
    first = None
    current = None
    for line in log.read_text(errors="replace").splitlines():
        m = GX_MODEL_RE.match(line)
        if m:
            result.gx_draws, result.gx_clears = int(m.group(1)), int(m.group(2))
        m = GX_DRAW_RE.match(line)
        if m:
            serial = int(m.group(1))
            if first is None:
                first = serial
            current = serial - first
            draws[current] = [m.group(2)]
            continue
        if line.startswith("flip ") or line.startswith("  frame ") or not line.startswith("    "):
            current = None if not line.startswith("[") else current
            continue
        if current is not None:
            draws[current].append(line.strip())
    return draws


def describe(lines: list[str]) -> str:
    """a draw's replay lines, the parts that say what it is and what GX made of it"""
    head = lines[0] if lines else "(not in the replay's log)"
    notes = [ln for ln in lines[1:] if ln.startswith("psh:") or "approx" in ln or "not drawn" in ln or
             "skipped" in ln or "hidden" in ln or "stand-in" in ln]
    gx = [ln for ln in lines[1:] if ln.startswith("gx ")]
    written = sum(int(m.group(1)) for ln in gx for m in [re.search(r"(\d+) written", ln)] if m)
    return head + (" || " + "; ".join(notes) if notes else "") + " || gx: %d primitives, %d pixels written" % (
        len(gx), written)


def read_ref_draws(path: Path) -> list[tuple[int, int, str, int, bool, tuple[int, int]]]:
    """the reference's draws: (index, colour target, kind, count, a texture not in the capture, the target's size)"""
    draws = []
    for line in path.read_text().splitlines():
        m = REF_DRAW_RE.match(line)
        if m:
            draws.append((int(m.group(1)), int(m.group(2), 16), m.group(7) or "", int(m.group(8) or -1),
                          line.endswith(" uncovered"), (int(m.group(3)), int(m.group(4)))))
    return draws


def align(ref: list[tuple[int, int, str, int, bool]], gx: dict[int, list[str]]) -> tuple[dict[int, tuple[int, int]], str]:
    """the replay's draws for each of the reference's: the same draw, or the model's pieces of one (WiiLibs' model
    splits a long index run into batches: two draws where the title made one, their counts adding up); the two
    lists walked by their vertex counts until they no longer agree"""
    counts = []
    for n in range(len(gx)):
        m = GX_COUNT_RE.match(gx[n][0]) if n in gx and gx[n] else None
        counts.append(int(m.group(1)) if m else -1)
    mapping: dict[int, tuple[int, int]] = {}
    i = j = split = 0
    while i < len(ref) and j < len(counts):
        kind, want = ref[i][2], ref[i][3]
        if want < 0 or kind == "inline-words" or counts[j] == want:
            mapping[ref[i][0]] = (j, j)
            i, j = i + 1, j + 1
            continue
        if kind == "empty":
            i += 1
            continue
        k, total = j, 0
        while k < len(counts) and total < want and counts[k] >= 0:
            total += counts[k]
            k += 1
        if total != want:
            return mapping, "aligned up to the reference's draw %d (ours %d): %s %d against %d" % (
                ref[i][0], j, kind, want, counts[j])
        mapping[ref[i][0]] = (j, k - 1)
        split += k - j - 1
        i, j = i + 1, k
    return mapping, "aligned%s" % (" (%d more in ours: index runs the model split)" % split if split else "")


def attribute(result: SetResult, args, out: Path, frame: int, ref_frames: list[tuple[int, int, str]],
              gx_draws: dict[int, list[str]]) -> None:
    first = 0 if frame == 0 else ref_frames[frame - 1][1]
    last = ref_frames[frame][1] - 1
    shown = int(ref_frames[frame][2], 16)
    ref = read_ref_draws(out / "ref" / "draws.txt")
    targets = {d[0]: d[1] for d in ref}
    sizes = {d[0]: d[5] for d in ref}
    uncovered = {d[0] for d in ref if d[4]}
    mapping, _ = align(ref, gx_draws)
    # the draws compared: those into a target of the shown surface's size (the title may draw its scene into one
    # buffer and copy it into the shown one: both are drawn in GX's EFB, as the reference's targets are)
    size = next((sizes[n] for n in range(last, first - 1, -1) if targets.get(n) == shown), None)
    counted = lambda n: n in mapping and size is not None and sizes.get(n) == size and targets.get(n, 0) != 0
    work = out / "attr"
    rows = []
    prevs: dict[int, "np.ndarray"] = {}
    h = w = 1
    for a in range(first, last + 1, args.chunk):
        b = min(last, a + args.chunk - 1)
        if work.exists():
            shutil.rmtree(work)
        (work / "ref").mkdir(parents=True)
        (work / "gx").mkdir(parents=True)
        run([args.ref, str(result.capture), "--out", str(work / "ref"), "--draws", "%d:%d" % (a, b)],
            work / "ref.log", ref_env())
        cmd = [args.replay, str(result.capture)]
        for n in range(a, b + 1):
            if counted(n):
                cmd += ["--efb-after", str(mapping[n][1]), str(work / "gx")]
        run(cmd, work / "gx.log")
        for n in range(a, b + 1):
            if not counted(n):
                continue
            rp = work / "ref" / ("draw_%05d.png" % n)
            gp = work / "gx" / ("efb_after_%d.png" % mapping[n][1])
            if not rp.exists() or not gp.exists():
                continue
            r, g = load(rp), load(gp)
            h, w = min(r.shape[0], g.shape[0]), min(r.shape[1], g.shape[1])
            now = np.abs(r[:h, :w] - g[:h, :w]).max(axis=2) > THRESHOLDS[1]
            prev = prevs.get(targets[n])
            new = int((now & ~prev).sum()) if prev is not None else int(now.sum())
            gone = int((prev & ~now).sum()) if prev is not None else 0
            rows.append((n, new, gone, int(now.sum()), targets[n]))
            prevs[targets[n]] = now
    if work.exists():
        shutil.rmtree(work)
    rows_sorted = sorted(rows, key=lambda r: -r[1])
    total = h * w
    end = int(prevs[shown].sum()) if shown in prevs else 0
    lines = ["%s frame %d: %d draws compared (draws %d..%d into %s); the shown surface %08x differs above %d at the "
             "end in %d pixels (%.2f%%)" % (result.name, frame, len(rows), first, last,
                                            ", ".join("%08x" % t for t in sorted(prevs)), shown, THRESHOLDS[1], end,
                                            100.0 * end / total)]
    lines.append("  draw   new  taken  after  target    what (the replay's -v: the draw; psh's notes; GX)")
    for n, new, gone, after, target in rows_sorted[:args.top]:
        if new == 0:
            break
        g0, g1 = mapping[n]
        what = describe(gx_draws.get(g0, []))
        if g1 != g0:
            what += " (ours: draws %d..%d, the model's pieces of it)" % (g0, g1)
        elif g0 != n:
            what += " (ours: draw %d)" % g0
        if n in uncovered:
            what += " [the reference read a texture the capture does not hold]"
        lines.append("  %5d %6d %6d %6d  %08x  %s" % (n, new, gone, after, target, what))
    result.attribution = lines
    (out.parent / ("%s_draws.txt" % result.name)).write_text("\n".join(lines) + "\n" + "\n".join(
        "draw %d new %d taken %d after %d target %08x" % r for r in rows) + "\n")


def one_set(capture: Path, args) -> SetResult:
    # (an SD card's capture is named by its results folder too: <results>/play/airlock_90s.cap is <results>_airlock_90s)
    name = capture.stem if capture.parent.name != "play" else "%s_%s" % (capture.parent.parent.name, capture.stem)
    result = SetResult(name, capture)
    out = args.out / name
    (out / "ref").mkdir(parents=True, exist_ok=True)
    (out / "gx").mkdir(parents=True, exist_ok=True)
    fresh = lambda folder: (args.reuse and frames_in(folder) and
                            frames_in(folder)[0].stat().st_mtime > capture.stat().st_mtime)
    if not fresh(out / "ref"):
        if run([args.ref, str(capture), "--out", str(out / "ref")], out / "ref.log", ref_env()) != 0:
            result.ok, result.error = False, "refrender failed (%s)" % (out / "ref.log")
    if not fresh(out / "gx") or not (out / "gx.log").exists():
        if run([args.replay, str(capture), "-v", "--png-gx", str(out / "gx")], out / "gx.log") != 0:
            result.ok, result.error = False, "xbox_nv2a_replay failed (%s)" % (out / "gx.log")
    if not result.ok:
        return result
    ref_frames = read_ref_summary(out / "ref", result)
    gx_draws = read_gx_log(out / "gx.log", result)
    _, result.aligned = align(read_ref_draws(out / "ref" / "draws.txt"), gx_draws)
    rf, gf = frames_in(out / "ref"), frames_in(out / "gx")
    result.ref_frames, result.gx_frames = len(rf), len(gf)
    for i in range(min(len(rf), len(gf))):
        result.frames.append(compare_frames(load(rf[i]), load(gf[i]), i))
    if result.frames:
        last = result.frames[-1].index
        side_picture(load(rf[last]), load(gf[last]), args.out / ("%s_side.png" % name))
        if args.attribute:
            frame = args.frame if args.frame is not None and args.frame < len(result.frames) else last
            attribute(result, args, out, frame, ref_frames, gx_draws)
    return result


def table(results: list[SetResult]) -> list[str]:
    cells = ["top left", "top left-middle", "top right-middle", "top right", "middle left", "middle left-middle",
             "middle right-middle", "middle right", "bottom left", "bottom left-middle", "bottom right-middle",
             "bottom right"]
    lines = ["set                frame  >8      >32     mean   largest  PSNR   worst cell (>32)            draws ref/gx  clears ref/gx",
             "-----------------  -----  ------  ------  -----  -------  -----  --------------------------  ------------  ------------"]
    for r in results:
        if not r.ok:
            lines.append("%-17s  %s" % (r.name, r.error))
            continue
        counts = "%d/%d%s" % (r.ref_draws, r.gx_draws, "" if r.ref_draws == r.gx_draws else
                              " split" if r.aligned.startswith("aligned") else " DIFFER")
        clears = "%d/%d%s" % (r.ref_clears, r.gx_clears, "" if r.ref_clears == r.gx_clears else " DIFFER")
        for f in r.frames:
            worst = max(range(len(f.cells)), key=lambda i: f.cells[i])
            lines.append("%-17s  %5d  %5.2f%%  %5.2f%%  %5.2f  %7d  %5.1f  %-26s  %-12s  %s" % (
                r.name, f.index, f.over[8], f.over[32], f.mean, f.largest, f.psnr,
                "%s %.1f%%" % (cells[worst], f.cells[worst]), counts, clears))
        if r.aligned != "aligned":
            lines.append("%-17s  draws: %s" % (r.name, r.aligned))
        if r.ref_frames != r.gx_frames:
            lines.append("%-17s  frames: reference %d, ours %d (compared the first %d)" % (
                r.name, r.ref_frames, r.gx_frames, len(r.frames)))
        if r.uncovered:
            lines.append("%-17s  %d draws of the reference read texture pages the capture does not hold" % (
                r.name, r.uncovered))
    return lines


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("inputs", nargs="+", type=Path, help="captures, or card results folders (their play/*.cap)")
    ap.add_argument("--ref", required=True, help="the refrender program")
    ap.add_argument("--replay", required=True, help="the xbox_nv2a_replay program")
    ap.add_argument("--out", type=Path, default=Path("ref_compare"), help="where everything goes")
    ap.add_argument("--attribute", action="store_true", help="put a frame's differences on its draws")
    ap.add_argument("--frame", type=int, help="the frame attributed (default the last both have)")
    ap.add_argument("--top", type=int, default=25, help="draws listed by --attribute (default 25)")
    ap.add_argument("--chunk", type=int, default=64, help="draws drawn again at a time by --attribute (at most 64)")
    ap.add_argument("--jobs", type=int, default=2, help="captures at once (default 2)")
    ap.add_argument("--reuse", action="store_true", help="keep frames newer than their capture")
    args = ap.parse_args()
    args.chunk = max(1, min(64, args.chunk))
    if np is None:
        print("ref_compare: needs numpy", file=sys.stderr)
        return 2
    captures: list[Path] = []
    for p in args.inputs:
        captures += sorted((p / "play").glob("*.cap")) if p.is_dir() else [p]
    if not captures:
        print("ref_compare: no captures", file=sys.stderr)
        return 2
    args.out.mkdir(parents=True, exist_ok=True)
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        results = list(pool.map(lambda c: one_set(c, args), captures))
    lines = table(results)
    for r in results:
        if r.attribution:
            lines.append("")
            lines += r.attribution
    (args.out / "ref_compare.txt").write_text("\n".join(lines) + "\n")
    print("\n".join(lines))
    return 0 if all(r.ok for r in results) else 1


if __name__ == "__main__":
    sys.exit(main())
