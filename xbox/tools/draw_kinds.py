#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A run's draws by kind frame by frame, and two runs' lined up (xbox/gpu/nv2a_fallback.h's "kinds" lines).

    draw_kinds.py RUN [--frames A..B]
    draw_kinds.py CONSOLE --replay REPLAY [--set NAME | --offset N] [--frames A..B]

RUN, CONSOLE and REPLAY are each a console's log (log-NN.log), a host run's log, a flight file (<set>_flight.txt:
its K lines) or a replay's output (xbox_nv2a_replay ... --png-gx DIR > out 2>&1). Their lines:

    kinds F gx G: asked A drawn D exact E approx P standin S hidden H counted C skipped K lost L
    kinds F gx G why: <reason> N ...      (the frame's skips by reason, and every fallback that moved in it)
    K kinds F gx G: ...                   (a flight file's frame)

F is the GX backend's frame (from 0 in each run), G GX's frame index (wl_gx_frame_index of the frame ended: the
console's set lines' "GX frame", the stream's frame).

With one run: a table of its frames (the kinds, then the why line's reasons), and the sums.

With --replay: each replay frame k beside the console's frame of GX index base + k, where base is
- --set NAME: the console log's "set NAME: capture from flip .. (GX frame N next)" line's N (the capture's first
  frame: the replay's frame_0000, as card_compare.py's "the replay's frame_0001" is GX frame N + 1);
- --offset N: given;
- otherwise the console's first frame.
A row per frame pair: the two kinds side by side and each count that differs, then the reasons that differ (a
fallback taken on one side alone, or a different number of times). A replay draws the console's commands with the
host's GX layer: the same counts mean the GPU path took the same ways on both; a difference names the frame and
the kind (a draw hidden on the console for a texture the host made, a skip one side took).

Exit status: 0 when every frame pair is the same (or one run), 1 when a pair differs, 2 bad usage or no frames.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

KINDS_RE = re.compile(r"kinds (\d+) gx (\d+)(:| why:)(.*)$")
SET_RE = re.compile(r"set ([\w.-]+): capture from flip \d+ \(GX frame (\d+) next\)")
PAIR_RE = re.compile(r"([a-z][\w.-]*) (\d+)")
MAIN = ("asked", "drawn", "exact", "approx", "standin", "hidden", "counted", "skipped", "lost")


class Frame:
    def __init__(self, frame: int, gx: int) -> None:
        self.frame, self.gx = frame, gx
        self.kinds: dict[str, int] = {}
        self.why: dict[str, int] = {}


def read_run(path: Path) -> list[Frame]:
    """The frames of a log, flight file or replay output, in order (a frame logged twice: the last kept)."""
    frames: dict[tuple[int, int], Frame] = {}
    order: list[tuple[int, int]] = []
    with open(path, errors="replace") as f:
        for line in f:
            m = KINDS_RE.search(line)
            if not m:
                continue
            key = (int(m.group(1)), int(m.group(2)))
            fr = frames.get(key)
            if fr is None:
                fr = frames[key] = Frame(*key)
                order.append(key)
            pairs = {name: int(n) for name, n in PAIR_RE.findall(m.group(4))}
            if m.group(3) == ":":
                for name, n in pairs.items():
                    (fr.kinds if name in MAIN else fr.why)[name] = n
            else:
                fr.why.update(pairs)
    return [frames[k] for k in order]


def set_base(path: Path, name: str) -> int | None:
    with open(path, errors="replace") as f:
        for line in f:
            m = SET_RE.search(line)
            if m and m.group(1) == name:
                return int(m.group(2))
    return None


def frame_range(text: str | None) -> tuple[int, int] | None:
    if not text:
        return None
    a, _, b = text.partition("..")
    return int(a), int(b or a)


def kinds_text(fr: Frame | None) -> str:
    if fr is None:
        return "(none)"
    return " ".join(f"{k} {fr.kinds.get(k, 0)}" for k in MAIN)


def one_run(frames: list[Frame], window: tuple[int, int] | None) -> int:
    sums: dict[str, int] = {}
    whys: dict[str, int] = {}
    for fr in frames:
        if window and not window[0] <= fr.gx <= window[1]:
            continue
        why = " ".join(f"{k} {v}" for k, v in sorted(fr.why.items()))
        print(f"frame {fr.frame} gx {fr.gx}: {kinds_text(fr)}" + (f"; why: {why}" if why else ""))
        for k, v in fr.kinds.items():
            sums[k] = sums.get(k, 0) + v
        for k, v in fr.why.items():
            whys[k] = whys.get(k, 0) + v
    print("sum: " + " ".join(f"{k} {sums.get(k, 0)}" for k in MAIN))
    if whys:
        print("why: " + " ".join(f"{k} {v}" for k, v in sorted(whys.items(), key=lambda kv: -kv[1])))
    return 0


def lined_up(console: list[Frame], replay: list[Frame], base: int, window: tuple[int, int] | None) -> int:
    by_gx = {fr.gx: fr for fr in console}
    differ = 0
    print(f"replay frame k beside the console's GX frame {base} + k")
    for k, rf in enumerate(replay):
        gx = base + k
        if window and not window[0] <= gx <= window[1]:
            continue
        cf = by_gx.get(gx)
        kinds = [n for n in MAIN if cf is None or cf.kinds.get(n, 0) != rf.kinds.get(n, 0)]
        names = sorted(set(cf.why if cf else {}) | set(rf.why))
        why = [f"{n} {cf.why.get(n, 0) if cf else '-'}/{rf.why.get(n, 0)}" for n in names
               if cf is None or cf.why.get(n, 0) != rf.why.get(n, 0)]
        same = not kinds and not why
        differ += 0 if same else 1
        print(f"gx {gx} / replay {rf.frame}: {'same' if same else 'DIFFERS'}")
        print(f"  console: {kinds_text(cf)}")
        print(f"  replay:  {kinds_text(rf)}")
        if kinds and cf is not None:
            print("  kinds that differ (console/replay): " +
                  ", ".join(f"{n} {cf.kinds.get(n, 0)}/{rf.kinds.get(n, 0)}" for n in kinds))
        if why:
            print("  reasons that differ (console/replay): " + ", ".join(why))
    print(f"{len(replay)} replay frames, {differ} differ")
    return 1 if differ else 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("run", type=Path, help="a log, flight file or replay output (the console's, with --replay)")
    ap.add_argument("--replay", type=Path, help="a replay's output to line up with RUN")
    ap.add_argument("--set", help="the set whose capture the replay drew (its base GX frame from RUN's set line)")
    ap.add_argument("--offset", type=int, help="the console's GX frame of the replay's frame 0")
    ap.add_argument("--frames", help="GX frames A..B alone")
    args = ap.parse_args(argv)
    run = read_run(args.run)
    window = frame_range(args.frames)
    if not run:
        print(f"{args.run}: no kinds lines (a run before nv2a_fallback.h, or nokinds)", file=sys.stderr)
        return 2
    if args.replay is None:
        return one_run(run, window)
    replay = read_run(args.replay)
    if not replay:
        print(f"{args.replay}: no kinds lines", file=sys.stderr)
        return 2
    if args.offset is not None:
        base = args.offset
    elif args.set:
        found = set_base(args.run, args.set)
        if found is None:
            print(f"{args.run}: no line 'set {args.set}: capture from flip .. (GX frame N next)'", file=sys.stderr)
            return 2
        base = found
    else:
        base = run[0].gx
    return lined_up(run, replay, base, window)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
