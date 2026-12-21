#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The lockstep compare's two logs lined up (xbox/runtime/lockstep.h): where the console's game stopped being the host's.

    lockstep_compare.py HOST_LOG WII_LOG [--xbe default.xbe] [--host-elf ELF] [--wii-elf ELF]
                        [--host-dir DIR] [--wii-dir DIR] [--next FILE] [--regions N]
    lockstep_compare.py --summary LOG

The two logs are of the same play script run in the deterministic mode with the same `lockstep` settings: the host's
(`WL_XB_DETERMINISTIC=1 WL_XB_LOCKSTEP='...'`, or the title folder's files) and the Wii's (`switch=deterministic`
`file=lockstep:...` in the Wii app's arguments). Their "[lockstep]" lines may sit anywhere in a longer log.

What it says, in order:
- the set-ups: both deterministic, the same settings and RAM (a difference is said first: the digests cannot agree);
- the points: lined up by the harness's frame; the first frame whose virtual time, RAM digest or GPU digest differs,
  the last frame that agreed before it, and from there on how many 64 KB regions differ at each point (a few lines);
- the regions that differ at that first frame (both sides' digests rebuilt from the regions' changes), each with its
  physical range, the user addresses mapped onto it (the log's `map` lines) and, with --xbe, the XBE section there;
- the GPU: the first flip whose running digest of the pusher's words differs (the GPU frame whose commands differ);
- in a window (`from=`/`to=`): the first frame and the pages whose digests differ there;
- the dumps (`dump=`) found in both folders (--host-dir, --wii-dir; the logs' own folders and their play/ by default):
  the first bytes that differ, as words and as floats, with their addresses;
- the watch (`watch=`): the two sequences of changes lined up, the first that differs (its value, its virtual time),
  with the functions the host's and the Wii's stacks were in, from --host-elf and --wii-elf (wl_profile.py's symbols);
- the next round's `lockstep` text (also into --next): a window over the frames between the last agreeing point and
  the first differing one, the first differing regions as `pages=` and a dump of each window frame; after a window, a
  watch on the first differing word.

Exit status: 0 when the two runs agree everywhere they both reached, 1 when they differ, 2 bad usage or logs without
lockstep lines.
"""

from __future__ import annotations

import argparse
import os
import re
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path

LINE_RE = re.compile(r"\[lockstep\] (.*)$")
POINT_RE = re.compile(r"^p=(\d+) f=(\d+) vb=(\d+) t=(\d+) all=([0-9a-f]{8}) gpu=(\S+) n=(\d+) pages=(\d+) hashed=(\d+)( window)?")
LIST_RE = re.compile(r"^p=(\d+) (r|g|pg) (.*)$")
REGION_SHIFT = 16
PAGE_SHIFT = 12


@dataclass
class Point:
    index: int
    frame: int
    vblank: int
    t: int
    all: str
    gpu: str
    changed: int
    window: bool
    regions: dict[int, str] = field(default_factory=dict)  # changed since the last point
    pages: dict[int, str] = field(default_factory=dict)    # the window's changed pages
    flips: list[tuple[int, int, str]] = field(default_factory=list)


@dataclass
class Change:
    n: int
    frame: int
    t: int
    thread: str
    value: str
    chain: list[int]


@dataclass
class Log:
    path: str
    header: dict[str, str] = field(default_factory=dict)
    where: str = ""
    points: list[Point] = field(default_factory=list)
    maps: list[tuple[int, list[tuple[int, int, int]]]] = field(default_factory=list)  # (point, runs)
    base: int | None = None
    watch_on: str = ""
    changes: list[Change] = field(default_factory=list)
    watch_off: str = ""
    dumps: dict[int, tuple[str, list[tuple[int, int]]]] = field(default_factory=dict)
    warnings: list[str] = field(default_factory=list)
    ref_lines: list[str] = field(default_factory=list)  # the run's own compare with the host's (ref=)


def parse_log(path: str) -> Log:
    log = Log(path)
    by_index: dict[int, Point] = {}
    map_runs: list[tuple[int, int, int]] = []
    with open(path, "r", errors="replace") as stream:
        for raw in stream:
            m = LINE_RE.search(raw.rstrip("\n"))
            if not m:
                continue
            text = m.group(1)
            if text.startswith("v1 "):
                words = text.split()
                log.where = words[1]
                log.header = dict(w.split("=", 1) for w in words[2:] if "=" in w)
                continue
            pm = POINT_RE.match(text)
            if pm:
                p = Point(int(pm.group(1)), int(pm.group(2)), int(pm.group(3)), int(pm.group(4)), pm.group(5),
                          pm.group(6), int(pm.group(7)), pm.group(10) is not None)
                log.points.append(p)
                by_index[p.index] = p
                continue
            lm = LIST_RE.match(text)
            if lm:
                p = by_index.get(int(lm.group(1)))
                if p is None:
                    continue
                for item in lm.group(3).split():
                    if lm.group(2) == "g":
                        parts = item.split(":")
                        if len(parts) == 3:
                            p.flips.append((int(parts[0]), int(parts[1]), parts[2]))
                        continue
                    if "=" not in item:
                        continue
                    k, v = item.split("=", 1)
                    (p.regions if lm.group(2) == "r" else p.pages)[int(k, 16)] = v
                continue
            if text.startswith("map end "):
                pm2 = re.search(r"p=(\d+)", text)
                log.maps.append((int(pm2.group(1)) if pm2 else 0, map_runs))
                map_runs = []
                continue
            if text.startswith("map"):
                for item in text.split()[1:]:
                    va, phys, n = item.split(":")
                    map_runs.append((int(va, 16), int(phys, 16), int(n)))
                continue
            if text.startswith("base "):
                log.base = int(text.split()[1], 16)
                continue
            if text.startswith("watch on "):
                log.watch_on = text
                continue
            if text.startswith("watch off "):
                log.watch_off = text
                continue
            wm = re.match(r"^w (\d+) f=(\d+) t=(\d+) th=(\S+) ([0-9a-f]+) from((?: [0-9a-f]+)*)", text)
            if wm:
                log.changes.append(Change(int(wm.group(1)), int(wm.group(2)), int(wm.group(3)), wm.group(4),
                                          wm.group(5), [int(a, 16) for a in wm.group(6).split()]))
                continue
            dm = re.match(r"^dump f=(\d+) (\S+) (\S+) bytes=(\d+)", text)
            if dm:
                ranges = []
                for r in dm.group(3).split(","):
                    lo, hi = r.split("-")
                    ranges.append((int(lo, 16), int(hi, 16)))
                log.dumps[int(dm.group(1))] = (dm.group(2), ranges)
                continue
            if text.startswith("ref: "):
                log.ref_lines.append(text)
                continue
            if text.startswith("not the deterministic") or text.startswith("off:"):
                log.warnings.append(text)
    return log


# ---- naming memory ------------------------------------------------------------------------------------------------

def xbe_sections(path: str) -> list[tuple[int, int, str]]:
    """(va, vsize, name) of an XBE's sections, from its headers."""
    data = Path(path).read_bytes()
    if data[:4] != b"XBEH":
        return []
    base = struct.unpack_from("<I", data, 0x104)[0]
    count, headers = struct.unpack_from("<II", data, 0x11C)
    out = []
    for i in range(count):
        off = headers - base + i * 56
        if off + 56 > len(data):
            break
        _flags, va, vsize, _raw, _rsize, name_va = struct.unpack_from("<IIIIII", data, off)
        name_off = name_va - base
        name = data[name_off:data.index(b"\0", name_off)].decode("latin-1") if 0 <= name_off < len(data) else "?"
        out.append((va, vsize, name))
    return out


class Namer:
    def __init__(self, log: Log, sections: list[tuple[int, int, str]]):
        self.log = log
        self.sections = sections

    def runs_at(self, point: int) -> list[tuple[int, int, int]]:
        runs: list[tuple[int, int, int]] = []
        for p, r in self.log.maps:
            if p <= point:
                runs = r
        return runs

    def vas(self, point: int, lo: int, hi: int) -> list[tuple[int, int]]:
        """User VA ranges mapped onto physical [lo, hi) at a point."""
        out = []
        for va, phys, n in self.runs_at(point):
            a, b = max(lo, phys), min(hi, phys + (n << PAGE_SHIFT))
            if a < b:
                out.append((va + a - phys, b - a))
        return out

    def section(self, va: int) -> str:
        for sva, size, name in self.sections:
            if sva <= va < sva + size:
                return f"{name}+{va - sva:x}"
        return ""

    def name(self, point: int, lo: int, hi: int) -> str:
        vas = self.vas(point, lo, hi)
        if not vas:
            return f"phys {lo:08x}-{hi:08x} (window 0x{0x80000000 + lo:08x}: no user mapping)"
        parts = []
        for va, n in vas[:4]:
            sec = self.section(va)
            parts.append(f"va {va:08x}+{n:x}" + (f" [{sec}]" if sec else ""))
        more = f" (+{len(vas) - 4} more runs)" if len(vas) > 4 else ""
        return f"phys {lo:08x}-{hi:08x}: " + ", ".join(parts) + more


# ---- the compare --------------------------------------------------------------------------------------------------

@dataclass
class Options:
    symbols: tuple = (None, None)   # wl_profile.Symbols of the host's and the Wii's ELF
    anchors: tuple = (None, None)   # wl_xb_lockstep_frame's address in each ELF
    dirs: tuple = (None, None)      # where the dumps are
    top: int = 12


@dataclass
class Result:
    differ: bool = False
    lines: list[str] = field(default_factory=list)
    next_text: str = ""
    window_first: int | None = None
    window_pages: list[int] = field(default_factory=list)

    def say(self, text: str = "") -> None:
        self.lines.append(text)


def states(log: Log) -> dict[int, dict[int, str]]:
    """Each point's whole region state (by frame), rebuilt from the changes."""
    out: dict[int, dict[int, str]] = {}
    cur: dict[int, str] = {}
    for p in log.points:
        cur = dict(cur)
        cur.update(p.regions)
        out[p.frame] = cur
    return out


def compare_setups(a: Log, b: Log, res: Result) -> None:
    for log in (a, b):
        if log.header.get("deterministic") != "1":
            res.say(f"WARNING: {log.path} was not a deterministic run: its digests are its own")
        for w in log.warnings:
            res.say(f"WARNING: {log.path}: {w}")
    for key in ("every", "from", "to", "pages", "ram_pages", "region_kb", "gpu", "watch", "nan"):
        dflt = "exact" if key == "nan" else None  # (a log from before nanexact: its digests exact)
        if a.header.get(key, dflt) != b.header.get(key, dflt):
            res.say(f"WARNING: the settings differ: {key}={a.header.get(key, dflt)} on {a.where or 'A'}, "
                    f"{key}={b.header.get(key, dflt)} on {b.where or 'B'}")


def first_flip(a: Point | None, b: Point | None, a_log: Log, b_log: Log, upto: int) -> str:
    fa = [f for p in a_log.points if p.frame <= upto for f in p.flips]
    fb = [f for p in b_log.points if p.frame <= upto for f in p.flips]
    db = {f[0]: f for f in fb}
    for f in fa:
        g = db.get(f[0])
        if g is not None and g != f:
            words = "the same words" if g[1] == f[1] else f"{f[1]} words here, {g[1]} there"
            return f"flip {f[0]}: the pusher's words differ by then ({words}; digests {f[2]} / {g[2]})"
    return ""


def compare(a: Log, b: Log, namer_a: Namer, opts: Options) -> Result:
    top = opts.top
    res = Result()
    an, bn = a.where or "A", b.where or "B"
    compare_setups(a, b, res)
    for log in (a, b):
        for text in log.ref_lines:
            res.say(f"{log.where or log.path}'s own compare with the host as it went: {text}")
            m = re.search(r"the next run's settings .*?: (.*)$", text)
            if m:
                res.say(f"  the host's run of those settings (for its dumps, to compare with this log): "
                        f"WL_XB_LOCKSTEP='{m.group(1).strip()}'")
    fa = {p.frame: p for p in a.points}
    fb = {p.frame: p for p in b.points}
    common = sorted(set(fa) & set(fb))
    res.say(f"points: {len(a.points)} on {an} (to frame {a.points[-1].frame if a.points else 0}), {len(b.points)} on "
            f"{bn} (to frame {b.points[-1].frame if b.points else 0}), {len(common)} at the same frames")
    if not common:
        res.differ = True
        res.say("no point at a common frame: nothing to compare")
        return res
    sa, sb = states(a), states(b)
    first = None
    last_good = None
    for f in common:
        pa, pb = fa[f], fb[f]
        if pa.t != pb.t or pa.all != pb.all or pa.gpu != pb.gpu:
            first = f
            break
        last_good = f
    if first is None:
        res.say(f"the same game: every common point agrees (time, RAM, GPU) up to frame {common[-1]}")
        window_compare(a, b, res, namer_a)
        dumps_compare(a, b, res, namer_a, opts)
        watch_compare(a, b, res, opts)
        return res
    res.differ = True
    pa, pb = fa[first], fb[first]
    res.say(f"FIRST DIFFERENCE at frame {first} (point {pa.index}); the last agreeing point: "
            f"{'frame ' + str(last_good) if last_good is not None else 'none'}")
    what = []
    if pa.t != pb.t:
        what.append(f"virtual time {pa.t} on {an}, {pb.t} on {bn} ({pb.t - pa.t:+d} ns: another path through the "
                    "code by then)")
    if pa.all != pb.all:
        what.append(f"RAM digest {pa.all} / {pb.all}")
    if pa.gpu != pb.gpu:
        what.append(f"GPU (flips,words,digest) {pa.gpu} / {pb.gpu}")
    for w in what:
        res.say(f"  {w}")
    ra, rb = sa[first], sb[first]
    diff = sorted(r for r in set(ra) | set(rb) if ra.get(r) != rb.get(r))
    if diff:
        res.say(f"  {len(diff)} of {len(ra)} regions (64 KB) differ:")
        for r in diff[:top]:
            lo, hi = r << REGION_SHIFT, (r + 1) << REGION_SHIFT
            res.say(f"    region {r:x}: {namer_a.name(pa.index, lo, hi)}")
        if len(diff) > top:
            res.say(f"    ... {len(diff) - top} more")
    flip = first_flip(pa, pb, a, b, first)
    if flip:
        res.say(f"  GPU: {flip}")
    # how it spreads
    later = [f for f in common if f > first][:6]
    if later:
        spread = []
        for f in later:
            n = sum(1 for r in set(sa[f]) | set(sb[f]) if sa[f].get(r) != sb[f].get(r))
            spread.append(f"f{f}:{n}")
        res.say("  regions differing after it: " + " ".join(spread))
    window_compare(a, b, res, namer_a)
    words = dumps_compare(a, b, res, namer_a, opts)
    watched = watch_compare(a, b, res, opts)
    res.next_text = next_round(a, first, last_good, pa.window and pb.window, diff, words, watched)
    return res


def next_round(a: Log, first: int, last_good: int | None, in_window: bool, diff: list[int],
               words: dict[int, list[int]], watched: bool) -> str:
    """The next run's settings: a window over the frames that hold the parting, then the bytes of its first frame's
    regions, then a watch on its first differing word; nothing once a watch has named the change."""
    every = a.header.get("every", "30")
    regions = ",".join(f"{r << REGION_SHIFT:x}-{(r + 1) << REGION_SHIFT:x}" for r in diff[:4])
    if watched:
        return ""
    if not in_window:
        lo = (last_good + 1) if last_good is not None else max(1, first - int(every or 30) + 1)
        return f"every={every} from={lo} to={first}" + (f" pages={regions} dump=all" if regions else "")
    start = last_good if last_good is not None else first
    here = words.get(first, [])
    near = [w for w in here if (w >> REGION_SHIFT) in diff] or here
    if near:
        page = near[0] & ~0xFFF
        return f"every={every} from={start} to={first} pages={page:x}-{page + 0x1000:x} dump={first} " \
               f"watch={0x80000000 + (near[0] & ~7):x}:8"
    return f"every={every} from={start} to={first}" + (f" pages={regions} dump={first}" if regions else "")


def page_ranges(log: Log) -> list[tuple[int, int]] | None:
    """The physical ranges a log's page lines cover (`pages=`; None: all)."""
    text = log.header.get("pages", "all")
    if text == "all":
        return None
    out = []
    for r in text.split(","):
        lo, hi = r.split("-")
        out.append((int(lo, 16), int(hi, 16)))
    return out


def in_ranges(ranges: list[tuple[int, int]] | None, page: int) -> bool:
    return ranges is None or any(lo <= page << PAGE_SHIFT < hi for lo, hi in ranges)


def window_compare(a: Log, b: Log, res: Result, namer: Namer) -> None:
    wa = [p for p in a.points if p.window]
    wb = {p.frame: p for p in b.points if p.window}
    if not wa or not wb:
        return
    ra, rb = page_ranges(a), page_ranges(b)  # (only the pages both logs list are compared)
    for pa in wa:
        pb = wb.get(pa.frame)
        if pb is None:
            continue
        pages = sorted(k for k in set(pa.pages) | set(pb.pages)
                       if in_ranges(ra, k) and in_ranges(rb, k) and pa.pages.get(k) != pb.pages.get(k))
        if pages or pa.t != pb.t or pa.all != pb.all:
            res.differ = True
            res.say(f"WINDOW: the first frame that differs is {pa.frame}" +
                    (f" (virtual time {pa.t} / {pb.t})" if pa.t != pb.t else "") +
                    (f"; {len(pages)} of the pages= pages differ:" if pages else "; none of the pages= pages differ"))
            for k in pages[:12]:
                lo = k << PAGE_SHIFT
                res.say(f"    page {k:x}: {namer.name(pa.index, lo, lo + (1 << PAGE_SHIFT))}"
                        f" ({pa.pages.get(k, 'unchanged')} / {pb.pages.get(k, 'unchanged')})")
            if len(pages) > 12:
                res.say(f"    ... {len(pages) - 12} more pages")
            res.window_first = pa.frame
            res.window_pages = pages
            return
    res.say(f"window: frames {wa[0].frame}..{wa[-1].frame} agree page for page")


def find_dump(log: Log, path: str, extra: str | None) -> str | None:
    name = os.path.basename(path.replace("\\", "/"))
    here = os.path.dirname(os.path.abspath(log.path))
    for d in ([extra] if extra else []) + [here, os.path.join(here, "play"), os.path.join(here, "..", "play")]:
        cand = os.path.join(d, name)
        if os.path.exists(cand):
            return cand
    return path if os.path.exists(path) else None


def nan_fold(data: bytes, i: int) -> int:
    """The little-endian word at i as the digests take it with nan=fold: 0x7FC00000 as 0xFFC00000 and
    0x7FF80000 as 0xFFF80000 (the default NaN's two signs alike; lockstep.h's wl_xb_lockstep_nan_fold)."""
    w = struct.unpack_from("<I", data, i)[0]
    return w | 0x80000000 if w in (0x7FC00000, 0x7FF80000) else w


def dumps_compare(a: Log, b: Log, res: Result, namer: Namer, opts: Options) -> dict[int, list[int]]:
    """Each dump frame's differing words (their physical addresses), said for the first few frames that differ."""
    dirs = opts.dirs
    frames = sorted(set(a.dumps) & set(b.dumps))
    fold = a.header.get("nan") == "fold" and b.header.get("nan") == "fold"
    out: dict[int, list[int]] = {}
    same = []
    for f in frames:
        pa, ra = a.dumps[f]
        pb, rb = b.dumps[f]
        fa, fb = find_dump(a, pa, dirs[0]), find_dump(b, pb, dirs[1])
        if fa is None or fb is None or ra != rb:
            res.say(f"dump f={f}: " + ("the ranges differ" if ra != rb else f"not found ({pa if fa is None else pb})"))
            continue
        da, db = Path(fa).read_bytes(), Path(fb).read_bytes()
        offs, at = [], 0
        for lo, hi in ra:
            offs.append((at, lo, hi))
            at += hi - lo
        diffs = [i for i in range(0, min(len(da), len(db)) - 3, 4) if da[i:i + 4] != db[i:i + 4]]
        if fold:
            # nan=fold: the default NaN's two signs alike, as the digests take them (lockstep.h, nanexact)
            nan_only = [i for i in diffs if nan_fold(da, i) == nan_fold(db, i)]
            if nan_only:
                res.say(f"dump f={f}: {len(nan_only)} words differ only by the default NaN's sign (nan=fold: "
                        f"alike), the first at phys "
                        f"{next(lo + nan_only[0] - o for o, lo, hi in offs if o <= nan_only[0] < o + hi - lo):08x}")
                skip = set(nan_only)
                diffs = [i for i in diffs if i not in skip]
        if not diffs:
            same.append(f)
            continue
        res.differ = True
        phys_of = [next(lo + i - o for o, lo, hi in offs if o <= i < o + hi - lo) for i in diffs]
        out[f] = phys_of
        if len(out) > 3:
            continue  # (the first frames that differ are said; later ones only spread it)
        if same:
            res.say(f"dumps the same: frames {same[0]}..{same[-1]} ({len(same)})")
            same = []
        res.say(f"DUMP f={f}: {len(diffs)} words of {len(da) // 4} differ; the first:")
        for i, phys in list(zip(diffs, phys_of))[:12]:
            wa, wb = struct.unpack_from("<I", da, i)[0], struct.unpack_from("<I", db, i)[0]
            fa_, fb_ = struct.unpack_from("<f", da, i)[0], struct.unpack_from("<f", db, i)[0]
            vas = namer.vas(len(a.points), phys, phys + 4)
            where = f"va {vas[0][0]:08x}" if vas else f"window {0x80000000 + phys:08x}"
            res.say(f"    phys {phys:08x} ({where}): {wa:08x} / {wb:08x}  as floats {fa_:.9g} / {fb_:.9g}")
    if same:
        res.say(f"dumps the same: frames {same[0]}..{same[-1]} ({len(same)})")
    if len(out) > 3:
        res.say(f"... {len(out) - 3} more dump frames differ")
    return out


def symbolize(chain: list[int], symbols, base: int | None, anchor: int | None) -> str:
    if symbols is None:
        return " ".join(f"{x:x}" for x in chain[:6])
    shift = (base - anchor) if base is not None and anchor is not None else 0
    names = []
    for x in chain:
        name = symbols.lookup(x - shift - 1)
        if not names or names[-1] != name:
            names.append(name)
    return " < ".join(names[:6])


def watch_compare(a: Log, b: Log, res: Result, opts: Options) -> bool:
    """The two watches' changes lined up: True when one differs (it is named)."""
    if not a.changes and not b.changes:
        return False
    syms, anchors = opts.symbols, opts.anchors
    n = min(len(a.changes), len(b.changes))
    for i in range(n):
        ca, cb = a.changes[i], b.changes[i]
        if ca.value != cb.value or ca.t != cb.t:
            res.differ = True
            res.say(f"WATCH: change {i} differs (frame {ca.frame} / {cb.frame}, virtual time {ca.t} / {cb.t}):")
            res.say(f"    {a.where}: {ca.value} by thread {ca.thread} in {symbolize(ca.chain, syms[0], a.base, anchors[0])}")
            res.say(f"    {b.where}: {cb.value} by thread {cb.thread} in {symbolize(cb.chain, syms[1], b.base, anchors[1])}")
            if i > 0:
                p = a.changes[i - 1]
                res.say(f"    the change before (the same on both): {p.value} in {symbolize(p.chain, syms[0], a.base, anchors[0])}")
            return True
    if len(a.changes) != len(b.changes):
        res.differ = True
        res.say(f"WATCH: the first {n} changes agree; {len(a.changes)} on {a.where}, {len(b.changes)} on {b.where}; "
                "the first that one side alone made:")
        (log, sym, anchor) = (a, syms[0], anchors[0]) if len(a.changes) > n else (b, syms[1], anchors[1])
        c = log.changes[n]
        res.say(f"    {log.where} ({log.path}): change {n} at frame {c.frame}, virtual time {c.t}: {c.value} by thread "
                f"{c.thread} in {symbolize(c.chain, sym, log.base, anchor)}")
        return True
    res.say(f"watch: all {n} changes agree")
    return False


def summary(log: Log) -> list[str]:
    out = [f"{log.path}: {log.where or '?'} {' '.join(f'{k}={v}' for k, v in log.header.items())}",
           f"  {len(log.points)} points, frames {log.points[0].frame}..{log.points[-1].frame}" if log.points else "  no points"]
    if log.points:
        changed = [p.changed for p in log.points[1:]]
        if changed:
            out.append(f"  regions changed per point: median {sorted(changed)[len(changed) // 2]}, most {max(changed)}")
        out.append(f"  last: f={log.points[-1].frame} t={log.points[-1].t} all={log.points[-1].all} gpu={log.points[-1].gpu}")
    if log.changes:
        out.append(f"  watch: {len(log.changes)} changes logged ({log.watch_off})")
    for f, (p, r) in sorted(log.dumps.items()):
        out.append(f"  dump f={f}: {p}")
    return out


def write_ref(log: Log, path: str) -> int:
    """The host's points for a console run's `ref=`: "P <frame> <ns> <all> <gpu>" and the regions each changed."""
    with open(path, "w") as out:
        out.write("LSREF 1 " + " ".join(f"{k}={v}" for k, v in log.header.items()) + "\n")
        for p in log.points:
            out.write(f"P {p.frame} {p.t} {p.all} {p.gpu}\n")
            items = [f"{r:x}={d}" for r, d in p.regions.items()]
            for i in range(0, len(items), 40):
                out.write(" ".join(items[i:i + 40]) + "\n")
    return len(log.points)


def load_symbols(elf: str | None):
    if not elf:
        return None, None
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
    import wl_profile  # noqa: E402
    symbols = wl_profile.Symbols.from_elf(elf)
    anchor = None
    for start, name in zip(symbols.starts, symbols.names):
        if name == "wl_xb_lockstep_frame":
            anchor = start
    return symbols, anchor


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("logs", nargs="*")
    ap.add_argument("--summary", metavar="LOG")
    ap.add_argument("--xbe")
    ap.add_argument("--host-elf")
    ap.add_argument("--wii-elf")
    ap.add_argument("--host-dir")
    ap.add_argument("--wii-dir")
    ap.add_argument("--next", metavar="FILE")
    ap.add_argument("--regions", type=int, default=12, help="regions named at the first difference (12)")
    ap.add_argument("--ref", metavar="LOG", help="write the host's points of LOG for a console run's ref= (into -o)")
    ap.add_argument("-o", "--out", metavar="FILE", help="--ref's file (default lockstep_ref.txt)")
    args = ap.parse_args(argv)
    if args.ref:
        log = parse_log(args.ref)
        if not log.points:
            print(f"{args.ref}: no lockstep points", file=sys.stderr)
            return 2
        out = args.out or "lockstep_ref.txt"
        n = write_ref(log, out)
        print(f"{out}: {n} points of {log.where} (frames {log.points[0].frame}..{log.points[-1].frame}), "
              f"{os.path.getsize(out)} bytes")
        return 0
    if args.summary:
        log = parse_log(args.summary)
        print("\n".join(summary(log)))
        return 0 if log.points else 2
    if len(args.logs) != 2:
        ap.print_usage(sys.stderr)
        return 2
    a, b = parse_log(args.logs[0]), parse_log(args.logs[1])
    for log in (a, b):
        if not log.points:
            print(f"{log.path}: no lockstep points", file=sys.stderr)
            return 2
    sections = xbe_sections(args.xbe) if args.xbe else []
    sa, aa = load_symbols(args.host_elf)
    sb, ab = load_symbols(args.wii_elf)
    opts = Options((sa, sb), (aa, ab), (args.host_dir, args.wii_dir), args.regions)
    res = compare(a, b, Namer(a, sections), opts)
    print("\n".join(res.lines))
    if res.next_text:
        print(f"next round's lockstep: {res.next_text}")
        if args.next:
            Path(args.next).write_text(res.next_text + "\n")
    return 1 if res.differ else 0


if __name__ == "__main__":
    sys.exit(main())
