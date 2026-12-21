#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""One SD card's console logs against another's: what kinds of message are new, gone, or come at another rate.

    log_diff.py OLD NEW [--history DIR ...] [--ratio R] [--least N] [--top N]

OLD and NEW are a log (log-NN.log) or a card's results folder (its log-NN.log files, as card_read.py or a person
copied them from the card: <results>/logs<N>). Folders are compared run by run: a run of NEW is paired
with the run of OLD that played the same setting (the log's `run options: ... play "<setting>"` line; the earliest
not yet paired when several did), and the runs left over are listed. Then the whole card against the whole card.

A message's kind is its level, its tag and its text with the numbers taken out (decimal, hexadecimal, with a unit
or a sign: `#`), quoted text as `"…"`, the same word twice in a row once, cut to its first KIND_WORDS words. So
"[W][xbirq] fpcatch: pc 800fdc x/0 (fpscr c2000)" and the same line at another pc are one kind; a set's name loses
its run's prefix (t37_03_auto_01: auto_#), so two cards' sets are one kind. A profile's sample
lines in the log (WLPROF, WLPS: profile.txt's `log 1`) are one kind of their own, not warnings.

For each pair:
- new kinds: in NEW, not in OLD (warnings and errors first, then the most frequent), with NEW's first such line;
- gone kinds: in OLD, not in NEW;
- rate changes: a kind seen in both whose rate (a minute of the run's uptime, from the 10 s status lines'
  "KeTickCount N ms"; per 1000 lines when a log has no uptime) moved by RATIO or more (2 by default), with at
  least LEAST lines (10) on one side;
- with --history: the warnings and errors of NEW that no earlier card's log has (every log-*.log in the folders
  given, NEW's own left out): "never seen before".

Exit status: 0 when the pairs were compared, 2 bad usage or nothing to read.
"""

from __future__ import annotations

import argparse
import re
import sys
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path

KIND_WORDS = 8

LINE_RE = re.compile(r"^\[([A-Z])\]\[([^\]]*)\] ?(.*)$")
QUOTED_RE = re.compile(r'"[^"]*"')
# a whole word that is a number: decimal or hexadecimal (with at least one digit), signed, with a short unit
NUMBER_RE = re.compile(r"^[-+~]?(?:0x)?(?:[0-9a-fA-F]*[0-9][0-9a-fA-F]*|[0-9]+(?:\.[0-9]+)?(?:e[-+]?[0-9]+)?)"
                       r"(?:%|[a-zA-Z]{1,3})?$")
# a set's name carries its run's (run=t37_03: t37_03_auto_01): the set's own part kept, so two cards' sets match
SET_PREFIX_RE = re.compile(r"\b[A-Za-z0-9]+_[0-9]+_((?:press|auto)_[0-9]+)")
UNIT_RE = re.compile(r"[g-zG-Z%][a-zA-Z%]*$")
DIGITS_RE = re.compile(r"[0-9]+(?:\.[0-9]+)?")
EDGE_RE = re.compile(r"^([(\[{<'#=,;:]*)(.*?)([)\]}>',;:.!?]*)$")
UPTIME_RE = re.compile(r"KeTickCount (\d+) ms")
PLAY_RE = re.compile(r'run options: .*play "([^"]*)"')
RUN_RE = re.compile(r"sets: named (\S+?)_press_NN")
FPS_END_RE = re.compile(r"run ended .*\((\d+) windows, (\d+) s\)")
PROFILE_KIND = ("-", "profile", "WLPS/WLPROF (a profile's samples)")
PLAIN_KIND = ("-", "", "(a line without a level and tag)")


def word_kind(word: str) -> str:
    m = EDGE_RE.match(word)
    head, core, tail = m.group(1), m.group(2), m.group(3)
    if core and NUMBER_RE.match(core):
        unit = UNIT_RE.search(core)
        return head + "#" + (unit.group(0) if unit else "") + tail
    return head + DIGITS_RE.sub("#", core) + tail


def kind_of(level: str, tag: str, text: str) -> tuple[str, str, str]:
    """(level, tag, the text's shape) of one line."""
    if text.startswith(("WLPS ", "WLPROF ")):
        return PROFILE_KIND
    words: list[str] = []
    text = SET_PREFIX_RE.sub(r"\1", QUOTED_RE.sub('"…"', text))
    for w in text.split():
        k = word_kind(w)
        if not words or words[-1] != k:
            words.append(k)
        if len(words) >= KIND_WORDS:
            break
    return (level, tag, " ".join(words))


def kind_text(k: tuple[str, str, str]) -> str:
    return "[%s][%s] %s" % k if k[0] != "-" else k[2]


@dataclass
class LogInfo:
    path: Path
    lines: int = 0
    uptime_s: float | None = None
    play: str = ""
    run: str = ""
    kinds: Counter = field(default_factory=Counter)
    first: dict = field(default_factory=dict)  # kind -> its first line

    @property
    def name(self) -> str:
        return "%s/%s" % (self.path.parent.name, self.path.name)

    def rate(self, k) -> float:
        """Lines of kind k a minute of uptime (or per 1000 lines)."""
        n = self.kinds.get(k, 0)
        if self.uptime_s:
            return n * 60.0 / self.uptime_s
        return n * 1000.0 / max(self.lines, 1)

    @property
    def unit(self) -> str:
        return "/min" if self.uptime_s else "/1000 lines"


def read_log(path: Path) -> LogInfo:
    info = LogInfo(path)
    fps_s = None
    with open(path, "r", errors="replace") as f:
        for line in f:
            line = line.rstrip("\r\n")
            if not line:
                continue
            info.lines += 1
            m = LINE_RE.match(line)
            if m:
                level, tag, text = m.groups()
                k = kind_of(level, tag, text)
                if "KeTickCount" in text:
                    u = UPTIME_RE.search(text)
                    if u:
                        info.uptime_s = int(u.group(1)) / 1000.0
                elif not info.play and "run options:" in text:
                    p = PLAY_RE.search(text)
                    info.play = p.group(1) if p else ""
                elif not info.run and "sets: named" in text:
                    r = RUN_RE.search(text)
                    info.run = r.group(1) if r else ""
                elif "run ended" in text:
                    e = FPS_END_RE.search(text)
                    if e:
                        fps_s = float(e.group(2))
            else:
                k = PROFILE_KIND if line.startswith(("WLPS ", "WLPROF ")) else PLAIN_KIND
            info.kinds[k] += 1
            if k not in info.first:
                info.first[k] = line
    if info.uptime_s is None and fps_s:
        info.uptime_s = fps_s
    return info


def log_files(p: Path) -> list[Path]:
    if p.is_dir():
        return sorted(p.glob("log-*.log"))
    return [p] if p.exists() else []


def pair_logs(old: list[LogInfo], new: list[LogInfo]):
    """(pairs, NEW's unpaired, OLD's unpaired): each new run with the earliest old run of the same setting."""
    left = list(old)
    pairs, lone = [], []
    for n in new:
        match = next((o for o in left if o.play and o.play == n.play), None)
        if match is None and len(old) == 1 and len(new) == 1:
            match = old[0]  # two single logs: compared whatever they played
        if match is None:
            lone.append(n)
        else:
            left.remove(match)
            pairs.append((match, n))
    return pairs, lone, left


def merged(infos: list[LogInfo], path: Path) -> LogInfo:
    m = LogInfo(path)
    up = 0.0
    for i in infos:
        m.lines += i.lines
        m.kinds.update(i.kinds)
        for k, line in i.first.items():
            m.first.setdefault(k, line)
        up += i.uptime_s or 0.0
    m.uptime_s = up if all(i.uptime_s for i in infos) and infos else None
    m.play = "the whole card (%d runs)" % len(infos)
    return m


def severity(k) -> int:
    return {"E": 0, "W": 1}.get(k[0], 2)


def is_warning(k) -> bool:
    return k[0] in ("E", "W") and k != PROFILE_KIND


@dataclass
class PairDiff:
    old: LogInfo
    new: LogInfo
    new_kinds: list = field(default_factory=list)
    gone_kinds: list = field(default_factory=list)
    changed: list = field(default_factory=list)   # (kind, old rate, new rate)
    never_seen: list = field(default_factory=list)


def diff_pair(old: LogInfo, new: LogInfo, ratio: float, least: int, history: set | None) -> PairDiff:
    d = PairDiff(old, new)
    d.new_kinds = sorted((k for k in new.kinds if k not in old.kinds), key=lambda k: (severity(k), -new.kinds[k], k))
    d.gone_kinds = sorted((k for k in old.kinds if k not in new.kinds), key=lambda k: (severity(k), -old.kinds[k], k))
    for k in new.kinds:
        if k in old.kinds and max(new.kinds[k], old.kinds[k]) >= least:
            a, b = old.rate(k), new.rate(k)
            if a > 0 and b > 0 and (b / a >= ratio or a / b >= ratio):
                d.changed.append((k, a, b))
    d.changed.sort(key=lambda t: (severity(t[0]), -max(t[1] / t[2], t[2] / t[1])))
    if history is not None:
        d.never_seen = [k for k in d.new_kinds if is_warning(k) and k not in history]
        d.never_seen += sorted((k for k in new.kinds if k in old.kinds and is_warning(k) and k not in history),
                               key=lambda k: (severity(k), -new.kinds[k]))
    return d


def describe(info: LogInfo) -> str:
    up = "%.0f s" % info.uptime_s if info.uptime_s else "no uptime"
    return "%s (%s, %d lines, %s)" % (info.name, info.play or "no play setting", info.lines, up)


def clip(s: str, n: int = 150) -> str:
    return s if len(s) <= n else s[: n - 1] + "…"


def format_pair(d: PairDiff, top: int) -> list[str]:
    out = ["== %s" % describe(d.new), "   against %s" % describe(d.old)]

    def rows(title, kinds, info):
        out.append("%s: %d" % (title, len(kinds)))
        for k in kinds[:top]:
            out.append("  %6d  %7.2f%s  %s" % (info.kinds[k], info.rate(k), info.unit, clip(kind_text(k), 110)))
            out.append("            e.g. %s" % clip(info.first[k], 140))
        if len(kinds) > top:
            out.append("  ... %d more" % (len(kinds) - top))

    if d.never_seen:
        rows("warnings and errors never seen on an earlier card", d.never_seen, d.new)
    rows("new kinds (in the new log, not the old)", d.new_kinds, d.new)
    rows("gone kinds (in the old log, not the new)", d.gone_kinds, d.old)
    out.append("rate changes (x%s or more): %d" % ("%g" % RATIO_SHOWN[0], len(d.changed)))
    for k, a, b in d.changed[:top]:
        out.append("  %7.2f -> %7.2f%s (x%.2f)  %d -> %d  %s" % (a, b, d.new.unit, b / a, d.old.kinds[k], d.new.kinds[k],
                                                               clip(kind_text(k), 100)))
    if len(d.changed) > top:
        out.append("  ... %d more" % (len(d.changed) - top))
    return out


RATIO_SHOWN = [2.0]


def history_kinds(dirs: list[Path], exclude: set) -> tuple[set, int]:
    seen: set = set()
    n = 0
    folders: list[Path] = []
    for d in dirs:
        # a folder of results folders (<results>): each one under it that holds logs
        folders += [d] if log_files(d) or not d.is_dir() else sorted(s for s in d.iterdir() if s.is_dir())
    for d in folders:
        for p in log_files(d):
            if p.resolve() in exclude:
                continue
            n += 1
            for k in read_log(p).kinds:
                if is_warning(k):
                    seen.add(k)
    return seen, n


def compare(old: Path, new: Path, history_dirs: list[Path] | None = None, ratio: float = 2.0, least: int = 10,
            top: int = 12) -> tuple[list[str], dict]:
    """The report's lines and a summary {pairs, new_kinds, never_seen, ...} (card_read.py's)."""
    RATIO_SHOWN[0] = ratio
    olds = [read_log(p) for p in log_files(old)]
    news = [read_log(p) for p in log_files(new)]
    if not olds or not news:
        raise FileNotFoundError("no log in %s" % (old if not olds else new))
    history = None
    nhist = 0
    if history_dirs is not None:
        exclude = {p.resolve() for p in log_files(new)}
        history, nhist = history_kinds(history_dirs, exclude)
    pairs, lone_new, lone_old = pair_logs(olds, news)
    out = ["log_diff: %s (%d logs) against %s (%d logs)%s" % (new, len(news), old, len(olds),
                                                              ", history %d earlier logs" % nhist if history is not None
                                                              else "")]
    summary = {"pairs": [], "never_seen": 0, "new_kinds": 0, "lone_new": [i.name for i in lone_new],
               "lone_old": [i.name for i in lone_old]}
    for o, n in pairs:
        d = diff_pair(o, n, ratio, least, history)
        out += [""] + format_pair(d, top)
        summary["pairs"].append({"new": n.name, "old": o.name, "new_kinds": len(d.new_kinds),
                                 "new_warnings": sum(1 for k in d.new_kinds if is_warning(k)),
                                 "gone_kinds": len(d.gone_kinds), "rate_changes": len(d.changed),
                                 "never_seen": len(d.never_seen),
                                 "never_seen_kinds": [kind_text(k) for k in d.never_seen[:top]]})
    for i in lone_new:
        out += ["", "== %s: no run of the old card played %s" % (describe(i), i.play or "its setting")]
    for i in lone_old:
        out += ["", "== %s (old): no run of the new card played %s" % (describe(i), i.play or "its setting")]
    if len(news) > 1 or len(olds) > 1:
        d = diff_pair(merged(olds, old), merged(news, new), ratio, least, history)
        d.new.path = Path(str(new)) / "*"
        d.old.path = Path(str(old)) / "*"
        out += [""] + format_pair(d, top)
        summary["new_kinds"] = len(d.new_kinds)
        summary["never_seen"] = len(d.never_seen)
        summary["card"] = {"new_kinds": len(d.new_kinds), "new_warnings": sum(1 for k in d.new_kinds if is_warning(k)),
                           "gone_kinds": len(d.gone_kinds), "rate_changes": len(d.changed),
                           "never_seen": len(d.never_seen),
                           "never_seen_kinds": [kind_text(k) for k in d.never_seen[:top]]}
    else:
        p = summary["pairs"][0] if summary["pairs"] else {}
        summary["new_kinds"] = p.get("new_kinds", 0)
        summary["never_seen"] = p.get("never_seen", 0)
        summary["card"] = p
    return out, summary


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("old", type=Path, help="the earlier card's log or results folder")
    ap.add_argument("new", type=Path, help="the later card's log or results folder")
    ap.add_argument("--history", type=Path, nargs="*", help="earlier cards' results folders (warnings never seen)")
    ap.add_argument("--ratio", type=float, default=2.0, help="a rate change this large is listed (2)")
    ap.add_argument("--least", type=int, default=10, help="... with at least this many lines on one side (10)")
    ap.add_argument("--top", type=int, default=12, help="rows of each list (12)")
    a = ap.parse_args(argv)
    if a.ratio <= 1.0:
        ap.error("--ratio must be above 1")
    try:
        lines, _ = compare(a.old, a.new, a.history, a.ratio, a.least, a.top)
    except FileNotFoundError as e:
        print("log_diff: %s" % e, file=sys.stderr)
        return 2
    print("\n".join(lines))
    return 0


if __name__ == "__main__":
    sys.exit(main())
