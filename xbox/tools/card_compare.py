#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A card's pictures judged against its captures: each set's replay, made in the console's set-up, beside the console's
picture of the same frame, pixel for pixel at the console's own layout.

    card_compare.py RESULTS --replay PATH/xbox_nv2a_replay [--out DIR] [--sets a,b] [--jobs N] [--reuse]
                    [--allow-mismatch]

RESULTS is an SD card's results folder as read back from the card (card_read.py's logs<N>): the logs
(log-NN.log), the sets' captures, flight files and set-ups (play/<set>.cap, play/<set>_flight.txt,
play/<set>_setup.txt) and the console's pictures (shots/<set>.bmp). A set is a capture with the console's picture of
the same name (press_NN, auto_NN, <run>_auto_NN, ...); a capture without a picture is listed, not compared.

For each set:
- the console's set-up (xbox/runtime/setup.h: the video mode, 16:9 and the EFB's columns, the TV's filter, the build,
  the switches, the memory): the capture's own (nv2a_capture.h's 'C' record, which the replay applies by itself),
  else the one written beside the set (play/<set>_setup.txt), else one made from the log that made the set (a card
  before captures carried it: its [VIDEO] line, "16:9: the picture drawn into columns", the switches its lines name,
  the arenas), given to the replay with --setup;
- the replay: `xbox_nv2a_replay <set>.cap --png-gx <out>/<set> [--setup FILE]`; its frame_0001 is the frame the
  console's picture shows (the log's "set <set>: ... the picture GX frame N: the replay's frame_0001, the same frame");
- REFUSED, not compared, when the replay did not draw in the console's set-up: a "setup mismatch:" line of the replay's
  (another aspect, EFB, picture's columns or narrow columns, a switch it could not give), a replay that does not say
  its layout ("setup layout:", a replay older than set-ups), the console's set-up unknown (no capture's, no file, no
  [VIDEO] line), or the replay's frame not the size of the console's picture. --allow-mismatch compares anyway, and
  the table says so;
- the comparison, at the console's layout (no resampling, so a draw moved by a few pixels shows as moved): within
  the 4:3 picture's columns (the set-up's "picture": 80..560 of 640 at 16:9), the pixels whose largest channel
  difference (red, green, blue) is above 8 and above 32, the largest, the bounds of those above 32 (in the console
  picture's columns and rows) and the worst cell of a 4x3 grid; the bars beside the picture compared too (the
  brightest pixel of each picture's bars, and how many differ by more than 32); and "view", the correlation of the
  two pictures' brightness over a 32x24 grid (1: the same view; well below 1: another frame);
- a picture, <out>/<set>_side.png: the console's, the replay's and the console's darkened with the pixels above 8
  marked yellow and above 32 red, each its whole width;
- the set's faults: why it was taken (the log's "auto: set <set> ... for a <kind> fault: ..."), the flight file's
  frames' fault counts summed (geometry, texture, GX rule, coherency) and its draws marked GEOMETRY or TEXTURE-FAULT;
- the builds: the console's (its set-up's "build") and the replay's.

The table goes to <out>/card_compare.txt and to the standard output (<out>: RESULTS/compare by default).
Exit status: 0 when every set was compared, 1 when a replay failed or a set was refused, 2 bad usage.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import os
import re
import struct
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
BAR_LEVEL = 8  # a bar's pixels at most this bright in every channel: black
SETUP_MAX = 16 * 1024  # nv2a_capture.h's WL_NV2A_SETUP_MAX

VIDEO_RE = re.compile(r"\[VIDEO\] (.*EFB (\d+)x(\d+).*)$")
PILLAR_RE = re.compile(r"the 4:3 picture at (\d+)\.\.(\d+) of (\d+)")
NARROW_RE = re.compile(r"16:9: the picture drawn into columns (\d+)\.\.(\d+)")
CUT_OFF_RE = re.compile(r"\] draw path: (\S+) \(a cut off\)")
IN_FORCE_RE = re.compile(r"\] (?:old behaviours in force|GX the old ways|GX texture flush):((?: \S+)+)")
MADE_INDEX_RE = re.compile(r"\] made vertices: .*on \(madeindex\)")
TEXTURES_RE = re.compile(r"\] textures: (\d+) KB in an arena of their own")
VCACHE_RE = re.compile(r"\] vertex arrays: (\d+) KB in an arena of their own")
NATIVES_RE = re.compile(r"\] (\d+) vertex programs compiled ahead of time")
TV_RE = re.compile(r"copy filter (\d+(?:,\d+){6})")
CAPTURE_RE = re.compile(r"test_input: capture of \d+ frames to \S*/play/([\w.-]+)\.cap")
SET_RE = re.compile(r"test_input: set ([\w.-]+): capture from .*the picture GX frame (\d+): (.*)$")
AUTO_RE = re.compile(r"auto: set ([\w.-]+) at .* for an? (.*?) fault: (\S+) \(kind \d+\) at draw (\d+), GX frame (\d+)")
SHOT_RE = re.compile(r"test_input: shot \S*/shots/([\w.-]+)\.bmp \((\d+)x(\d+), frame (\d+)(?:, GX frame (\d+))?")
FRAME_FAULTS_RE = re.compile(r"faults: geometry (\d+), texture (\d+), GX rule (\d+)(?:, coherency (\d+))?")
DRAW_FAULT_RE = re.compile(r"^\s*D (\d+) \S+ \d+ vsh (\S+) psh (\S+).*?(GEOMETRY [\w,]+|TEXTURE-FAULT)")
LAYOUT_RE = re.compile(r"^setup layout: aspect (\S+) picture (\d+) (\d+) (\d+) narrow (\d+) (\d+) efb (\d+) (\d+)")
MISMATCH_RE = re.compile(r"^setup mismatch: (.*)$")
BUILD_RE = re.compile(r"^setup: .*: build (\S+) \(this replay: (\S+)\)")


@dataclass
class Setup:
    """the console's set-up (xbox/runtime/setup.h's keys) as far as the comparison needs it"""
    text: str = ""
    source: str = ""  # "the capture's", "beside the set", "from the log ..."; "" unknown
    picture: tuple[int, int, int] | None = None  # (x, width, framebuffer's width)
    efb: tuple[int, int] | None = None
    build: str = ""


@dataclass
class SetInfo:
    name: str
    cap: Path | None = None
    shot: Path | None = None
    flight: Path | None = None
    setup_file: Path | None = None
    log: Path | None = None
    log_setup: str = ""  # the set-up made from its log
    verdict: str = "not logged (a card before the set's frame line)"
    trigger: str = ""
    shot_note: str = ""


@dataclass
class Result:
    name: str
    ok: bool
    note: str = ""
    refused: str = ""
    over: tuple[float, float] = (0.0, 0.0)
    largest: int = 0
    bounds: str = ""
    worst: str = ""
    grid: list[float] = field(default_factory=list)
    view: float = 0.0
    columns: str = ""
    bars: str = ""
    setup: str = ""
    builds: str = ""
    side: Path | None = None


# ---- the set-up ------------------------------------------------------------------------------------------------


def parse_setup(text: str, source: str) -> Setup:
    s = Setup(text=text, source=source)
    disp = None
    for line in text.splitlines():
        key, _, value = line.partition(" ")
        if key == "picture":
            v = value.split()
            if len(v) == 3:
                s.picture = (int(v[0]), int(v[1]), int(v[2]))
        elif key == "display":
            v = value.split()
            if len(v) >= 2:
                disp = (int(v[0]), int(v[1]))
        elif key == "build":
            s.build = value.strip()
    s.efb = disp
    return s


def capture_setup(path: Path) -> str:
    """the set-up a capture carries (nv2a_capture.h's 'C' record after the 16-byte header), "" for none"""
    try:
        with path.open("rb") as f:
            head = f.read(21 + SETUP_MAX)
    except OSError:
        return ""
    if len(head) < 21 or head[:8] != b"WLNV2ACP" or struct.unpack_from("<I", head, 8)[0] < 3 or head[16:17] != b"C":
        return ""
    size = struct.unpack_from("<I", head, 17)[0]
    return head[21:21 + size].decode("utf-8", "replace") if size <= len(head) - 21 else ""


SETUP_LINE_RE = re.compile(r"^\[I\]\[setup\] (.*)$")


def setup_from_setup_lines(lines: list[str]) -> str:
    """the set-up the log's "[setup]" lines say (xbox/runtime/setup.c's log_text: one key a line, the switches
    several to a line as NAME[=TEXT], "v:" before one given by switch= or file=)"""
    out = ["# from the console's log, its [setup] lines"]
    for line in lines:
        m = SETUP_LINE_RE.match(line)
        if not m:
            continue
        text = m.group(1)
        if text.startswith("switches:"):
            for token in text[len("switches:"):].split():
                virt = token.startswith("v:")
                name, _, value = token[2 if virt else 0:].partition("=")
                out.append(f"switch {name} {'virtual' if virt else 'file'}{' ' + value if value else ''}")
        elif re.match(r"^[a-z_]+ ", text) and not re.match(r"^\d", text):
            out.append(text)
    return "\n".join(out) + "\n" if len(out) > 2 else ""


def setup_from_log(lines: list[str]) -> str:
    """a set-up made from a log of a card before captures carried theirs: what its lines say, in setup.h's keys"""
    said = setup_from_setup_lines(lines)
    if said:
        return said
    out = ["# made by card_compare.py from the console's log (a card before captures carried their set-up)",
           "setup 1", "platform wii"]
    switches: list[str] = []
    gx: dict[str, str] = {}
    flags: list[str] = []
    video = narrow = tv = None
    for line in lines:
        m = VIDEO_RE.search(line)
        if m and video is None:
            video = m
            continue
        m = NARROW_RE.search(line)
        if m:
            narrow = (int(m.group(1)), int(m.group(2)))
            continue
        m = CUT_OFF_RE.search(line)
        if m:
            switches.append(m.group(1))
            continue
        m = IN_FORCE_RE.search(line)
        if m:
            switches += [n for n in m.group(1).split() if n != "none"]
            continue
        if MADE_INDEX_RE.search(line):
            switches.append("madeindex")
            continue
        for regex, key in ((TEXTURES_RE, "textures_kb"), (VCACHE_RE, "vcache_kb"), (NATIVES_RE, "natives")):
            m = regex.search(line)
            if m:
                gx[key] = m.group(1)
        m = TV_RE.search(line)
        if m and tv is None:
            tv = m.group(1)
        for text, key in (("frames not overlapped", "overlap=0"), ("GX's transform unit not used", "no_xf=1"),
                          ("GX's transform unit lights no colour", "no_xf_light=1"),
                          ("GX's transform unit lights no skinned model", "no_xf_skin=1")):
            if text in line:
                flags.append(key)
    if video is None:
        return ""
    w, h = int(video.group(2)), int(video.group(3))
    text = video.group(1)
    out.append(f"video {text}")
    out.append(f"display {w} {h} {h} 59940 {1 if 'p ' in text.split(',')[0] else 0} 0")
    p = PILLAR_RE.search(text)
    wide = "16:9" in text
    out.append(f"aspect {'16:9' if wide else '4:3'}")
    out.append(f"widescreen {'pillarbox' if p else 'stretch' if wide else 'none'}")
    if p:
        out.append(f"picture {p.group(1)} {int(p.group(2)) - int(p.group(1))} {p.group(3)}")
    else:
        out.append(f"picture 0 {w} {w}")
    out.append(f"narrow {narrow[0]} {narrow[1] - narrow[0]}" if narrow else "narrow none")
    if tv:
        out.append(f"tv_filter {tv} 0")
    seen = set()
    for n in switches:
        if n not in seen:
            seen.add(n)
            out.append(f"switch {n} file")
    # (the frames overlapped and GX's transform unit used unless a line says otherwise)
    for key in ("overlap=1", "no_xf=0", "no_xf_light=0", "no_xf_skin=0"):
        if not any(f.split("=")[0] == key.split("=")[0] for f in flags):
            flags.append(key)
    out.append("gx " + " ".join([f"{k}={v}" for k, v in gx.items()] + flags))
    return "\n".join(out) + "\n"


# ---- the log and the files ------------------------------------------------------------------------------------


def log_order(path: Path) -> tuple[int, str]:
    m = re.search(r"(\d+)", path.stem)
    return (int(m.group(1)) if m else -1, path.name)


def find_sets(results: Path, only: set[str] | None) -> list[SetInfo]:
    play, shots = results / "play", results / "shots"
    names: set[str] = set()
    if play.is_dir():
        names |= {p.stem for p in play.glob("*.cap")}
    # (a picture of a set's name without its capture: listed too)
    if shots.is_dir():
        names |= {p.stem for p in shots.glob("*.bmp") if (play / f"{p.stem}.cap").exists() or
                  re.search(r"(?:^|_)(press|auto)_\d+$", p.stem)}  # (<run>_auto_NN too)
    if only:
        names &= only
    sets = {n: SetInfo(n) for n in names}
    for s in sets.values():
        cap, shot, flight = play / f"{s.name}.cap", shots / f"{s.name}.bmp", play / f"{s.name}_flight.txt"
        setup = play / f"{s.name}_setup.txt"
        s.cap = cap if cap.exists() else None
        s.shot = shot if shot.exists() else None
        s.flight = flight if flight.exists() else None
        s.setup_file = setup if setup.exists() else None
    # the logs, oldest first: a later run's lines about a set win (its files overwrote the earlier run's)
    card_setup = ""
    for log in sorted(results.glob("log-*.log"), key=log_order):
        lines = log.read_text(errors="replace").splitlines()
        log_setup = setup_from_log(lines)
        card_setup = log_setup or card_setup
        for line in lines:
            m = CAPTURE_RE.search(line)
            if m and m.group(1) in sets:
                s = sets[m.group(1)]
                s.log, s.log_setup = log, log_setup
                s.verdict = SetInfo.verdict
                s.trigger, s.shot_note = "", ""
                continue
            m = SET_RE.search(line)
            if m and m.group(1) in sets:
                s = sets[m.group(1)]
                s.verdict = f"GX frame {m.group(2)}: {m.group(3).strip()}"
                continue
            m = AUTO_RE.search(line)
            if m and m.group(1) in sets:
                sets[m.group(1)].trigger = f"{m.group(2)} {m.group(3)} at draw {m.group(4)}, GX frame {m.group(5)}"
                continue
            m = SHOT_RE.search(line)
            if m and m.group(1) in sets:
                gx = f", GX frame {m.group(5)}" if m.group(5) else ""
                sets[m.group(1)].shot_note = f"{m.group(2)}x{m.group(3)}, frame {m.group(4)}{gx}"
    for s in sets.values():
        if s.log is None and card_setup:
            # (no log line names the set (a line lost): the card's last log's)
            s.log_setup = card_setup.replace("# made by", "# (no log names the set: the card's last log) made by", 1)
    return [sets[n] for n in sorted(sets)]


def console_setup(s: SetInfo, out: Path) -> tuple[Setup, Path | None]:
    """the console's set-up for the set and the file to give the replay (None: the capture's own, the replay takes it)"""
    own = capture_setup(s.cap) if s.cap else ""
    if own:
        return parse_setup(own, "the capture's"), None
    if s.setup_file is not None:
        return parse_setup(s.setup_file.read_text(errors="replace"), f"beside the set ({s.setup_file.name})"), \
            s.setup_file
    if s.log_setup:
        path = out / f"{s.name}_setup.txt"
        path.write_text(s.log_setup)
        log = s.log.name if s.log else "the card's last log"
        return parse_setup(s.log_setup, f"from {log} (a card before captures carried it)"), path
    return Setup(), None


def flight_faults(path: Path | None, limit: int = 4) -> tuple[str, list[str]]:
    """(the frames' fault counts summed, the first draws marked with a fault)"""
    if path is None:
        return "no flight file", []
    sums = [0, 0, 0, 0]
    frames = 0
    draws: list[str] = []
    marked = 0
    with path.open(errors="replace") as f:
        for line in f:
            if line.startswith("F "):
                m = FRAME_FAULTS_RE.search(line)
                if m:
                    frames += 1
                    for i in range(4):
                        sums[i] += int(m.group(i + 1) or 0)
            elif line.lstrip().startswith("D "):
                m = DRAW_FAULT_RE.search(line)
                if m:
                    marked += 1
                    if len(draws) < limit:
                        draws.append(f"draw {m.group(1)} vsh {m.group(2)} psh {m.group(3)}: {m.group(4)}")
    text = (f"{frames} frames: geometry {sums[0]}, texture {sums[1]}, GX rule {sums[2]}, coherency {sums[3]}; "
            f"{marked} draws marked")
    return text, draws


# ---- the pictures ----------------------------------------------------------------------------------------------


def to_array(path: Path):
    w, h, c, px = png_compare.read_picture(path)
    return np.frombuffer(px, dtype=np.uint8).reshape(h, w, c)[:, :, :3].astype(np.float32)


def area_weights(src: int, dst: int):
    """(dst x src) the share of each source pixel in each destination pixel, a box filter"""
    w = np.zeros((dst, src), dtype=np.float32)
    scale = src / dst
    for i in range(dst):
        a, b = i * scale, (i + 1) * scale
        for j in range(int(a), min(src, int(np.ceil(b)))):
            w[i, j] = min(b, j + 1) - max(a, j)
        w[i] /= w[i].sum()
    return w


def resample(img, width: int, height: int):
    h, w, _ = img.shape
    out = img
    if w != width:
        out = np.einsum("xw,hwc->hxc", area_weights(w, width), out)
    if h != height:
        out = np.einsum("yh,hxc->yxc", area_weights(h, height), out)
    return out


def view_correlation(a, b) -> float:
    """the correlation of the two pictures' brightness over a 32x24 grid (png_compare --regions' measure): 1 the
    same view however bright either is, near 0 another place (a picture of another frame). A summary of the view
    only: the comparison itself is pixel for pixel."""
    luma = np.array([0.299, 0.587, 0.114], dtype=np.float32)
    ga = (resample(a, 32, 24) @ luma).ravel()
    gb = (resample(b, 32, 24) @ luma).ravel()
    va, vb = ga - ga.mean(), gb - gb.mean()
    den = float(np.sqrt((va * va).sum() * (vb * vb).sum()))
    return float((va * vb).sum()) / den if den > 0.0 else (1.0 if not va.any() and not vb.any() else 0.0)


def run_replay(s: SetInfo, out: Path, replay: str, reuse: bool, setup_path: Path | None) -> tuple[int, Path, Path]:
    frames = out / s.name
    frame1 = frames / "frame_0001.png"
    log = out / f"{s.name}.log"
    newest = max(s.cap.stat().st_mtime, setup_path.stat().st_mtime if setup_path else 0.0)
    if reuse and frame1.exists() and log.exists() and frame1.stat().st_mtime >= newest:
        return 0, frame1, log
    frames.mkdir(parents=True, exist_ok=True)
    for old in frames.glob("frame_*.png"):
        old.unlink()
    cmd = [replay, str(s.cap), "--png-gx", str(frames)]
    if setup_path is not None:
        cmd += ["--setup", str(setup_path)]
    with log.open("w") as f:
        try:
            rc = subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, timeout=600).returncode
        except subprocess.TimeoutExpired:
            return -1, frame1, log
    return rc, frame1, log


def compare_set(s: SetInfo, out: Path, replay: str, reuse: bool, allow_mismatch: bool) -> Result:
    if s.cap is None:
        return Result(s.name, True, "no capture")
    if s.shot is None:
        return Result(s.name, True, "no console picture (the log: shot not written)")
    setup, setup_path = console_setup(s, out)
    if not setup.source:
        return Result(s.name, False, refused="the console's set-up is unknown (no capture's, no <set>_setup.txt, no "
                                             "[VIDEO] line in its log)")
    rc, frame1, log = run_replay(s, out, replay, reuse, setup_path)
    if rc == -1:
        return Result(s.name, False, f"the replay ran past 600 s ({log})")
    if rc != 0 or not frame1.exists():
        return Result(s.name, False, f"the replay failed (exit {rc}, {log})")
    layout = None
    mismatches: list[str] = []
    builds = f"the console's {setup.build or 'not said'}"
    for line in log.read_text(errors="replace").splitlines():
        m = LAYOUT_RE.match(line)
        if m:
            layout = m
        m = MISMATCH_RE.match(line)
        if m:
            mismatches.append(m.group(1))
        m = BUILD_RE.match(line)
        if m:
            builds = f"the console's {setup.build or m.group(1)}, the replay's {m.group(2)}"
    console = to_array(s.shot)
    rep = to_array(frame1)
    refusals = list(mismatches)
    if layout is None:
        refusals.append("the replay does not say the layout it drew (a replay older than set-ups)")
    if console.shape != rep.shape:
        refusals.append(f"the console's picture is {console.shape[1]}x{console.shape[0]}, the replay's "
                        f"{rep.shape[1]}x{rep.shape[0]}")
    if layout is not None and setup.picture is not None:
        got = (int(layout.group(2)), int(layout.group(3)), int(layout.group(4)))
        if got != setup.picture:
            refusals.append(f"the console's picture at {setup.picture[0]}..{setup.picture[0] + setup.picture[1]} of "
                            f"{setup.picture[2]}, the replay's at {got[0]}..{got[0] + got[1]} of {got[2]}")
    setup_note = f"{setup.source}"
    if refusals and not (allow_mismatch and console.shape == rep.shape):
        return Result(s.name, False, refused="; ".join(refusals), setup=setup_note, builds=builds)
    compared_anyway = "; ".join(refusals)
    h, w, _ = console.shape
    x0, pw, _ = setup.picture if setup.picture is not None else (0, w, w)
    x0, x1 = max(0, min(x0, w)), max(0, min(x0 + pw, w))
    con, rpl = console[:, x0:x1], rep[:, x0:x1]
    diff = np.abs(con - rpl).max(axis=2)
    view = view_correlation(con, rpl)
    total = diff.size
    over = tuple(100.0 * float((diff > t).sum()) / total for t in THRESHOLDS)
    hot = diff > THRESHOLDS[1]
    bounds = "none"
    if hot.any():
        ys, xs = np.nonzero(hot)
        bounds = f"x {x0 + xs.min()}..{x0 + xs.max()} y {ys.min()}..{ys.max()}"
    cols, rows = GRID
    grid = []
    for gy in range(rows):
        for gx in range(cols):
            cell = hot[gy * hot.shape[0] // rows:(gy + 1) * hot.shape[0] // rows,
                       gx * hot.shape[1] // cols:(gx + 1) * hot.shape[1] // cols]
            grid.append(100.0 * float(cell.mean()) if cell.size else 0.0)
    k = max(range(len(grid)), key=grid.__getitem__)
    names_y, names_x = ("top", "middle", "bottom"), ("left", "left-middle", "right-middle", "right")
    worst = f"{names_y[k // cols] if rows == 3 else k // cols} {names_x[k % cols] if cols == 4 else k % cols} " \
            f"{grid[k]:.1f}%"
    # (the bars beside the picture: compared too, not cut away)
    bars = "none (the picture is the whole width)"
    if (x0, x1) != (0, w):
        cb = np.concatenate([console[:, :x0], console[:, x1:]], axis=1)
        rb = np.concatenate([rep[:, :x0], rep[:, x1:]], axis=1)
        bdiff = int((np.abs(cb - rb).max(axis=2) > THRESHOLDS[1]).sum())
        bars = (f"the console's brightest {int(cb.max())}, the replay's {int(rb.max())}; {bdiff} pixels differ by more "
                f"than {THRESHOLDS[1]}{' (NOT black)' if max(cb.max(), rb.max()) > BAR_LEVEL else ''}")
    # the picture: console | replay | console darkened, the differences marked; the whole width
    whole = np.abs(console - rep).max(axis=2)
    marked = console * 0.35
    marked[whole > THRESHOLDS[0]] = (255, 220, 0)
    marked[whole > THRESHOLDS[1]] = (255, 0, 0)
    side = np.concatenate([console, rep, marked], axis=1)
    side = np.clip(side + 0.5, 0, 255).astype(np.uint8)
    path = out / f"{s.name}_side.png"
    png_compare.write_png(path, side.shape[1], side.shape[0], side.tobytes())
    columns = f"columns {x0}..{x1} of {w} (the console's own layout, pixel for pixel)"
    return Result(s.name, True, "", compared_anyway, over, int(diff.max()), bounds, worst, grid, view, columns, bars,
                  setup_note, builds, path)


# ---- the table -------------------------------------------------------------------------------------------------


def table(sets: list[SetInfo], results: dict[str, Result], replay: str) -> list[str]:
    head = ["set", f">{THRESHOLDS[0]}", f">{THRESHOLDS[1]}", "largest", f"where >{THRESHOLDS[1]} (bounds; worst cell)",
            "view", "frame", "set-up", "faults (flight: geometry/texture/GX rule/coherency; draws marked)"]
    rows = []
    for s in sets:
        r = results[s.name]
        faults, _ = flight_faults(s.flight)
        same = "same" if "the same frame" in s.verdict else ("?" if s.verdict.startswith("not logged") else "NOT")
        state = "REFUSED" if r.refused and not r.columns else ("MISMATCH" if r.refused else ("ok" if r.columns else "-"))
        if r.note or (r.refused and not r.columns):
            rows.append([s.name, "-", "-", "-", r.note or f"refused: {r.refused}", "-", same, state, faults])
        else:
            rows.append([s.name, f"{r.over[0]:.2f}%", f"{r.over[1]:.2f}%", str(r.largest), f"{r.bounds}; {r.worst}",
                         f"{r.view:.2f}", same, state, faults])
    widths = [max(len(head[i]), *(len(row[i]) for row in rows)) if rows else len(head[i]) for i in range(len(head))]
    out = [f"card_compare: {len(sets)} sets, the replay {replay}", ""]
    out.append("  ".join(h.ljust(w) for h, w in zip(head, widths)).rstrip())
    out.append("  ".join("-" * w for w in widths))
    out += ["  ".join(c.ljust(w) for c, w in zip(row, widths)).rstrip() for row in rows]
    out.append("")
    for s in sets:
        r = results[s.name]
        faults, draws = flight_faults(s.flight)
        out.append(f"{s.name}: {s.log.name if s.log else 'no log names it'}; the picture {s.verdict}")
        if s.shot_note:
            out.append(f"  the console's picture: {s.shot_note}")
        if s.trigger:
            out.append(f"  taken for: {s.trigger}")
        if r.setup:
            out.append(f"  set-up: {r.setup}; builds: {r.builds}")
        if r.refused:
            out.append(f"  {'REFUSED' if not r.columns else 'set-up MISMATCH, compared anyway (--allow-mismatch)'}: "
                       f"{r.refused}")
        if r.columns:
            out.append(f"  layout: {r.columns}")
            out.append(f"  bars: {r.bars}")
        if r.grid:
            cols = GRID[0]
            cells = " / ".join(" ".join(f"{v:4.1f}" for v in r.grid[i:i + cols]) for i in range(0, len(r.grid), cols))
            out.append(f"  >{THRESHOLDS[1]} by cell ({GRID[0]}x{GRID[1]}, %, rows top to bottom): {cells}")
        if r.side:
            out.append(f"  side by side: {r.side}")
        out.append(f"  flight: {faults}")
        out += [f"    {d}" for d in draws]
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("results", type=Path, help="the card's results folder (log-NN.log, play/, shots/)")
    ap.add_argument("--replay", required=True, help="the xbox_nv2a_replay program")
    ap.add_argument("--out", type=Path, help="where the replays, pictures and table go (default RESULTS/compare)")
    ap.add_argument("--sets", help="only these sets (comma-separated names)")
    ap.add_argument("--jobs", type=int, default=4, help="replays at once (default 4)")
    ap.add_argument("--reuse", action="store_true", help="keep a replay's frames newer than its capture and set-up")
    ap.add_argument("--allow-mismatch", action="store_true",
                    help="compare a set whose replay was not drawn in the console's set-up (said in the table)")
    args = ap.parse_args(argv)
    if np is None:
        print("card_compare: needs numpy", file=sys.stderr)
        return 2
    if not args.results.is_dir():
        print(f"card_compare: {args.results}: not a folder", file=sys.stderr)
        return 2
    if not (os.path.isfile(args.replay) and os.access(args.replay, os.X_OK)):
        print(f"card_compare: {args.replay}: not a program", file=sys.stderr)
        return 2
    out = args.out or args.results / "compare"
    out.mkdir(parents=True, exist_ok=True)
    only = set(args.sets.split(",")) if args.sets else None
    sets = find_sets(args.results, only)
    if not sets:
        print(f"card_compare: {args.results}: no sets", file=sys.stderr)
        return 2
    with concurrent.futures.ThreadPoolExecutor(max(1, args.jobs)) as pool:
        futures = {s.name: pool.submit(compare_set, s, out, args.replay, args.reuse, args.allow_mismatch)
                   for s in sets}
        results = {n: f.result() for n, f in futures.items()}
    lines = table(sets, results, args.replay)
    (out / "card_compare.txt").write_text("\n".join(lines) + "\n")
    print("\n".join(lines))
    return 0 if all(r.ok for r in results.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
