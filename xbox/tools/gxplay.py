#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The host's side of the console as a GX player (wl_gxplay.dol, xbox/tests/gpu/gxplay_console.c): the card's play list
made from recordings (wl/platform/gx_record.h's .gxf, a title's `do gxfifo <name>`), and each of the console's plays
(sd:/gxplay/out/<name>.gxo) compared with the host's play of the same recording with the same options
(xbox/tools/gxfifo_play --against).

  gxplay.py list --stage DIR [--copy] REC.gxf... [--play NAME:REC:OPTIONS]... [--ladder N] [--plain]
      writes DIR/gxplay/plays.txt (DIR is the SD card's root as staged); with --copy the recordings into
      DIR/gxplay/shots/. Each recording is first checked on the host (gxfifo_play --stream-check: the commands the
      console will send draw what the recording draws); a recording whose check fails is left out. A recording's
      plays: <stem>_full (the whole frame: its picture's copies against the recording's own picture, "the console
      replays what it recorded"), <stem>_sync (a drain after every draw: each draw's GPU time, a hang named by its
      draw), <stem>_inval (the vertex and texture caches invalidated after every memory record: a stale cache shows
      as a difference from _full), and <stem>_s<N> for N at 1/(ladder+1) steps of its draws (the EFB part way, against
      the host's). --plain: _full alone. --play adds a play of chosen options (stop=N leave=LIST only=LIST sync
      inval), e.g. a10_opening_x:shots/a10_opening.gxf:"only=120-140".
  gxplay.py compare --stage DIR --results OUT [--report DIR]
      reads DIR/gxplay/plays.txt, plays each recording on the host with the line's options against OUT/<name>.gxo
      (the card's sd:/gxplay/out), and writes REPORT/summary.txt (a line a play) with REPORT/<name>/ (player.png,
      console.png, play.png, play_diff.png, play_depth.png, gxfifo_play's text).
  gxplay.py selfcheck REC.gxf... [--work DIR]
      the chain on the host alone: each default play's stream checked, then a console's file made as if the
      console's GX drew as the host's (gxfifo_play --fake-console) and compared back: every line identical.

How to read a summary line: "same as recorded" (the console's play of the whole frame gives back the picture the
console recorded: the recording and its replay on the console agree, so a fault in it can be bisected here) or "N px
differ from recorded"; "host: identical" or "host: N px" (the host's GX model against the console's, for the same
commands: where gxsoft is wrong, or the console differs); HUNG draws a-b; LOST (the commands out of step); "gpu X ms"
(sync: the frame's draws' GPU time on the console, the slowest named in REPORT/<name>/play.txt).
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def find_player(given=None):
    """gxfifo_play: --player, $GXFIFO_PLAY, or a host build's under the repository"""
    for c in [given, os.environ.get("GXFIFO_PLAY")]:
        if c:
            return c
    root = HERE.parents[1]
    for b in ["build/host", "build/rel", "build"]:
        p = root / b / "xbox" / "tools" / "gxfifo_play"
        if p.exists():
            return str(p)
    return "gxfifo_play"


def option_flags(options):
    """a play list's options as gxfifo_play's flags (sync, inval and nohold change nothing the host draws)"""
    flags = []
    for w in options:
        if w.startswith("stop="):
            flags += ["--stop", w[5:]]
        elif w.startswith("leave="):
            flags += ["--leave", w[6:]]
        elif w.startswith("only="):
            flags += ["--only", w[5:]]
        elif w in ("sync", "inval", "nohold"):
            pass
        else:
            raise ValueError(f"not an option: {w} (stop=N leave=LIST only=LIST sync inval nohold)")
    return flags


def run(player, args):
    p = subprocess.run([player] + args, capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


def stream_check(player, rec, options=()):
    """(passed, frame draws, the stream line) of gxfifo_play --stream-check"""
    code, out = run(player, [str(rec), "--stream-check"] + option_flags(options))
    m = re.search(r"of (\d+) draws sent", out)
    # (the exit code is the recording's own compare too: a frame the host draws otherwise than the console still has
    # a stream that draws what the recording draws)
    ok = code != 2 and "stream against the recording's play: identical" in out and "alpha differs" not in out
    line = next((ln for ln in out.splitlines() if ln.startswith("stream against")), out.strip()[-200:])
    return ok, int(m.group(1)) if m else 0, line


def default_plays(stem, file, draws, ladder=3, plain=False):
    plays = [(f"{stem}_full", file, [])]
    if plain:
        return plays
    plays += [(f"{stem}_sync", file, ["sync"]), (f"{stem}_inval", file, ["inval"])]
    seen = set()
    for k in range(1, ladder + 1):
        n = max(1, draws * k // (ladder + 1))
        if n < draws and n not in seen:
            seen.add(n)
            plays.append((f"{stem}_s{n}", file, [f"stop={n}"]))
    return plays


def read_list(path):
    plays = []
    for line in Path(path).read_text().splitlines():
        line = line.split("#", 1)[0].split()
        if len(line) >= 2:
            plays.append((line[0], line[1], line[2:]))
    return plays


def cmd_list(a):
    player = find_player(a.player)
    stage = Path(a.stage) / "gxplay"
    stage.mkdir(parents=True, exist_ok=True)
    plays, bad = [], 0
    for rec in a.recordings:
        rec = Path(rec)
        file = f"shots/{rec.name}"
        ok, draws, line = stream_check(player, rec)
        print(f"{rec.name}: {draws} draws; {line}")
        if not ok:
            print(f"{rec.name}: LEFT OUT (the console's commands would not draw what it recorded)")
            bad += 1
            continue
        if a.copy:
            (stage / "shots").mkdir(exist_ok=True)
            shutil.copyfile(rec, stage / file)
        plays += default_plays(rec.stem, file, draws, a.ladder, a.plain)
    for spec in a.play or []:
        name, file, opts = (spec.split(":", 2) + [""])[:3]
        option_flags(opts.split())  # (refused here, not on the card)
        plays.append((name, file, opts.split()))
    names = [p[0] for p in plays]
    if len(set(names)) != len(names):
        sys.exit("two plays of one name")
    text = ["# wl_gxplay.dol's plays (xbox/tools/gxplay.py list): name, recording under sd:/gxplay/, options"]
    text += [" ".join([n, f] + o) for n, f, o in plays]
    (stage / "plays.txt").write_text("\n".join(text) + "\n")
    print(f"wrote {stage / 'plays.txt'}: {len(plays)} plays; the recordings at sd:/gxplay/shots/"
          f"{'' if a.copy else ' (copy them there, or --copy)'}; results at sd:/gxplay/out/<name>.gxo")
    return 1 if bad else 0


def summary_line(name, options, out, code, gxo_found):
    """one play's line from gxfifo_play --against's text"""
    if not gxo_found:
        return f"{name:28} {' '.join(options) or '-':22} NO RESULT (the console wrote no .gxo)"
    info = dict(re.findall(r"^(\w+) (.*)$", out, re.M))
    parts = []
    if info.get("sent") is not None:
        parts.append(f"sent {info.get('sent')}/{info.get('frame_draws', '?')}")
    m = re.search(r"^against recording: (.*)$", out, re.M)
    if m:
        parts.append("same as recorded" if m.group(1).startswith("identical")
                     else re.sub(r" of .*? pixels differ.*", " px differ from recorded", m.group(1)))
    m = re.search(r"^against host(?: \(the EFB\))?: (.*)$", out, re.M)
    if m:
        parts.append("host: identical" if m.group(1).startswith("identical")
                     else "host: " + re.sub(r" of .*? pixels differ \(max (\d+).*", r" px (max \1)", m.group(1)))
    if info.get("hung") == "1":
        parts.append(f"HUNG draws {info.get('hung_draws', '?')}")
    if info.get("lost") == "1":
        parts.append("LOST")
    m = re.search(r"^gpu: (\d+) draws timed, ([\d.]+) ms", out, re.M)
    if m:
        parts.append(f"gpu {m.group(2)} ms")
    if info.get("play_ms"):
        parts.append(f"play {info['play_ms']} ms")
    if "nothing to compare" in out or code == 2:
        parts.append("NOT COMPARED")
    return f"{name:28} {' '.join(options) or '-':22} " + ", ".join(parts)


def compare_one(player, rec, gxo, options, out_dir):
    out_dir.mkdir(parents=True, exist_ok=True)
    if not Path(gxo).exists():
        return None, 2
    code, out = run(player, [str(rec), "--against", str(gxo), "--out", str(out_dir)] + option_flags(options))
    (out_dir / "play.txt").write_text(out)
    return out, code


def cmd_compare(a):
    player = find_player(a.player)
    stage = Path(a.stage) / "gxplay"
    results = Path(a.results)
    report = Path(a.report or (results.parent / "gxplay_report"))
    report.mkdir(parents=True, exist_ok=True)
    lines, worst = [], 0
    for name, file, opts in read_list(stage / "plays.txt"):
        rec = stage / file
        out, code = compare_one(player, rec, results / f"{name}.gxo", opts, report / name)
        lines.append(summary_line(name, opts, out or "", code, out is not None))
        worst = max(worst, code)
    text = "\n".join(lines) + "\n"
    (report / "summary.txt").write_text(text)
    print(text, end="")
    print(f"wrote {report / 'summary.txt'}")
    return worst


def cmd_selfcheck(a):
    player = find_player(a.player)
    work = Path(a.work)
    work.mkdir(parents=True, exist_ok=True)
    fails = 0
    for rec in a.recordings:
        rec = Path(rec)
        ok, draws, line = stream_check(player, rec)
        print(f"{rec.name}: {draws} draws; {line}")
        fails += 0 if ok else 1
        for name, _, opts in default_plays(rec.stem, rec.name, draws, a.ladder):
            ok, _, line = stream_check(player, rec, opts)
            gxo = work / f"{name}.gxo"
            run(player, [str(rec), "--fake-console", str(gxo)] + option_flags(opts))
            out, code = compare_one(player, rec, gxo, opts, work / name)
            s = summary_line(name, opts, out or "", code, out is not None)
            good = ok and ("host: identical" in s)
            fails += 0 if good else 1
            print(f"  {'ok  ' if good else 'FAIL'} {s}  [stream: {'identical' if ok else line}]")
    print("selfcheck:", "all identical" if fails == 0 else f"{fails} FAILED")
    return 1 if fails else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--player", help="gxfifo_play (default: $GXFIFO_PLAY or the host build's)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("list")
    p.add_argument("--stage", required=True)
    p.add_argument("--copy", action="store_true")
    p.add_argument("--play", action="append")
    p.add_argument("--ladder", type=int, default=3)
    p.add_argument("--plain", action="store_true")
    p.add_argument("recordings", nargs="*")
    p = sub.add_parser("compare")
    p.add_argument("--stage", required=True)
    p.add_argument("--results", required=True)
    p.add_argument("--report")
    p = sub.add_parser("selfcheck")
    p.add_argument("--work", default="gxplay_selfcheck")
    p.add_argument("--ladder", type=int, default=3)
    p.add_argument("recordings", nargs="+")
    a = ap.parse_args(argv)
    return {"list": cmd_list, "compare": cmd_compare, "selfcheck": cmd_selfcheck}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
