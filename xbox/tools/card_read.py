#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""An SD card read whole in one command: everything its runs left copied off, every tool run over it, one report.

    card_read.py read CARD OUT [--title halo] [options]     copy the card into OUT, then analyse OUT
    card_read.py analyse RESULTS [--out DIR] [options]      analyse a results folder already copied
    card_read.py check ROOT [--card N] [...]                 a card's (or a staging plan's) apps judged: refuse a wrong one

CARD is the SD card's root. OUT is the card's new results folder (logs<N>, by the card's number); it must
not hold a log yet. Nothing is written to the card.

The copy (read): the title folder's run outputs into the layout card_compare.py and the earlier cards' folders use:
- xbox/<title>/logs/*        -> OUT/ (log-NN.log)
- xbox/<title>/shots/**      -> OUT/shots/ (pictures, the TV's, streams .wlss, flights)
- xbox/<title>/play/**       -> OUT/play/ (sets' captures and flight files, dumps, the scripts); a file the staging
                                put there (the manifest's `staged` list, same name and size, not a .txt) is left
- xbox/<title>/textrace-*    -> OUT/textrace/ (<run>_textrace-* too)
- any other file of the title folder (profile<N>.txt, <run>_profile<N>.txt, pacing, ...) -> OUT/, any
  other folder -> OUT/<folder>/ (listed
  as new: a kind of output this reader does not know yet); never maps/, bink/, hdd/, default.xbe
- the card's root: wl_card.json (the staging's manifest), wl_pipeline.txt -> OUT/; gxconf/ (the
  GX conformance test's, wl_gxconf.dol: console.bin and its logs) -> OUT/gxconf/; each app's meta.xml ->
  OUT/apps/<app>/meta.xml, its boot.dol's SHA-256 noted (not copied)
Each file is hashed as it is copied and its copy checked; OUT/copied.txt lists them ("sha256 size card-path
out-path"): a staging helper can refuse to wipe a card whose logs are in no results folder's copied.txt.

The analysis (read and analyse) writes OUT/read/ (or --out) and its report.txt:
- the apps: from the manifest, else the apps' meta.xml, else the staging script (--stage); each matched to its log (the log's "sets: named <run>_"
  line, else its play setting and order), with how its run ended (script finished, stopped, a crash, a freeze, a
  stall, cut off: no "leaving" line), its length and the frame rate's median, with the form of the line it was read
  from (frames a second, the line since 2026-10-31; or flips a second, the line before it: Halo flips twice a frame,
  so that median is about twice the pictures a second); an app without a log is said;
- card_report.py for each log (the app's ELF: the manifest's, the DOL's beside it, or --elf), with the run's own
  profiles when their names carry its run= (<run>_profile<N>.txt);
- wl_profile.py for each profile<N>.txt and freeze<N>.txt (<run>_profile<N>.txt: with that run's ELF);
- frame_faults.py on every stream (shots/*.wlss): the faults by kind;
- card_compare.py over the sets (needs the replay program: --replay, $WL_REPLAY, or <tree>/build/host/...);
- tex_trace.py --flagged on every texture trace: the flags summed;
- fptrace_check.py (the FP self-test's "fpself" lines: `log`; its traces fptrace-*.bin: `check` with --fpcheck),
  lockstep_compare.py (a log with "[lockstep]" lines against --host-log, the same script's deterministic host run;
  without it, the log's --summary)
  and gxconf_compare.py (gxconf/console.bin against --gxconf-host, else the host build's gxconf_hw.bin) when this
  tree has them and the card has their input;
- log_diff.py against the card before (--prev, else the results folder before this one by its number), with the
  warnings no earlier card ever had (every earlier results folder beside it).
A tool that is missing or has no input is listed as skipped, with why; a tool that fails, as failed. Exit status: 0
read and analysed, 1 a tool failed or an app has no log, 2 bad usage or a refused copy.

The check (check): every app under ROOT/apps named wl<N>_<NN> (two digits from 01 on, none of another card), its
meta.xml readable, its boot.dol a DOL; its arguments only run=, play=, switch=, file=; run= unique and of the form
<letters><N>_<NN>; play=script:<file> a script of at most 1024 steps whose every step is the harness's or a word the
DOL holds (a title's action, predicate or long step), `switch <name> on|off` and switch=/file= names the DOL holds,
the levels it loads and the checkpoints it restores on the card; at most 80 files. --manifest FILE writes the
apps found (with each DOL's SHA-256 and ELF) as JSON. Exit status: 0 the apps are right, 1 refused (each reason
printed), 2 bad usage.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import datetime
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))
import log_diff  # noqa: E402

# ---- the card's layout ------------------------------------------------------------------------------------------

GAME_DATA = {"maps", "bink", "hdd", "default.xbe"}  # the title folder's read-only data and the private hard disk
KNOWN_DIRS = {"logs", "shots", "play"}
ROOT_OUTPUTS = ("gxconf", "gxplay")  # the card root's folders other programs write (wl_gxconf*.dol: sd:/gxconf/; wl_gxplay.dol: sd:/gxplay/)
MANIFEST = "wl_card.json"
COPIED = "copied.txt"
STEP_LIMIT = 1024          # play.c's steps a script
VIRTUAL_FILES = 80         # runopts.h: WL_FS_VIRTUAL_MAX
OPTION_KEYS = ("run=", "play=", "switch=", "file=")
TITLE_RUNTIME_WORD = "xbboot"  # the boot code's log tag: a DOL that holds it is a recompiled title's (runopts.h)

# the play harness's own steps (play.c's verbs; test_card_read.py checks the list against play.c)
BUILTIN_STEPS = {
    "bot", "cadence", "capture", "checkpoint", "connect", "disconnect", "do", "down", "dump", "end", "focus",
    "frames", "hold", "load", "look", "memory", "peek", "play", "player", "press", "quit", "release", "repeat",
    "screen", "screenshot", "select", "shot", "stick", "stream", "ticks", "trigger", "until", "up", "vblanks", "wait",
    "log",
}

# a title's steps that name a file the card must hold: (step's words regex, path under the title folder)
TITLE_FILES = {
    "halo": [
        (re.compile(r"^(?:do\s+)?load\s+(?:\S*\\)?([A-Za-z0-9_]+)\b"), "maps/{0}.map"),
        (re.compile(r"^do\s+checkpoint\s+(\S+)"), "hdd/Z/checkpoints/{0}.bin"),
    ],
}

# how a run ended: (state, regex), the first found wins (in this order)
END_STATES = [
    ("CRASH", re.compile(r"GUEST CRASH|\*\*\* CRASH")),
    ("FREEZE", re.compile(r"freeze: no new frame")),
    ("STALL", re.compile(r"stall: no scheduling")),
    ("GPU HANG", re.compile(r"\[GXHANG\] the GPU has read no command")),
    ("SCRIPT STOPPED", re.compile(r"script stopped at line")),
]
GUARDS = {
    "crash": re.compile(r"GUEST CRASH|\*\*\* CRASH"),
    "freeze": re.compile(r"freeze: no new frame"),
    "stall": re.compile(r"stall: no scheduling"),
    "GPU hang": re.compile(r"\[GXHANG\] the GPU has read no command"),
    "held off": re.compile(r"interrupts held off for"),
    "not an action": re.compile(r"not an action"),
    "errors": re.compile(r"^\[E\]"),
    "warnings": re.compile(r"^\[W\]"),
}


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def copy_hashed(src: Path, dst: Path) -> tuple[str, int]:
    """Copies src to dst, hashing as it reads; the copy is read back and checked. (sha256, size)."""
    dst.parent.mkdir(parents=True, exist_ok=True)
    h = hashlib.sha256()
    n = 0
    with open(src, "rb") as fi, open(dst, "wb") as fo:
        for chunk in iter(lambda: fi.read(1 << 20), b""):
            h.update(chunk)
            fo.write(chunk)
            n += len(chunk)
    digest = h.hexdigest()
    if dst.stat().st_size != n or sha256_file(dst) != digest:
        raise OSError("the copy of %s differs from what was read" % src)
    try:
        shutil.copystat(src, dst)
    except OSError:
        pass
    return digest, n


# ---- the apps ---------------------------------------------------------------------------------------------------

@dataclass
class App:
    app: str                      # wl37_01
    number: str = ""              # 01
    name: str = ""
    args: list = field(default_factory=list)
    dol: str | None = None        # the DOL's source (manifest, staging script) or the card's boot.dol
    elf: str | None = None
    dol_sha256: str | None = None

    def opt(self, key: str) -> str | None:
        return next((a[len(key):] for a in self.args if a.startswith(key)), None)

    @property
    def run(self) -> str:
        return self.opt("run=") or ""

    @property
    def play(self) -> str:
        return self.opt("play=") or ""

    @property
    def switches(self) -> list:
        out = []
        for a in self.args:
            if a.startswith("switch="):
                out += [s for s in a[7:].split(",") if s]
        return out

    @property
    def files(self) -> list:
        return [a[5:].split(":", 1)[0] for a in self.args if a.startswith("file=")]

    def to_json(self) -> dict:
        return {"app": self.app, "number": self.number, "name": self.name, "args": self.args, "dol": self.dol,
                "elf": self.elf, "dol_sha256": self.dol_sha256, "run": self.run, "play": self.play}


def app_number(app: str) -> str:
    m = re.match(r"^wl\w*?_(\d+)$", app)
    return m.group(1) if m else ""


def read_meta(path: Path) -> tuple[str, list]:
    """(name, arguments) of a Homebrew Channel meta.xml."""
    root = ET.parse(path).getroot()
    name = (root.findtext("name") or "").strip()
    args = [(a.text or "").strip() for a in root.findall("./arguments/arg")]
    return name, args


def elf_beside(dol: str | None) -> str | None:
    if not dol:
        return None
    e = Path(dol).with_suffix(".elf")
    return str(e) if e.exists() else None


def apps_from_manifest(path: Path) -> list[App]:
    m = json.loads(path.read_text())
    out = []
    for a in m.get("apps", []):
        out.append(App(a["app"], a.get("number") or app_number(a["app"]), a.get("name", ""), list(a.get("args", [])),
                       a.get("dol"), a.get("elf"), a.get("dol_sha256")))
    return out


def apps_from_metas(apps_dir: Path) -> list[App]:
    out = []
    for d in sorted(apps_dir.glob("wl*")):
        meta = d / "meta.xml"
        if d.is_dir() and meta.exists():
            name, args = read_meta(meta)
            out.append(App(d.name, app_number(d.name), name, args))
    return out


# a staging script's words: '...' kept as is, "..." and bare words with $VAR / ${VAR} expanded, ~ at a word's start
WORD_RE = re.compile(r"""'([^']*)'|"((?:[^"\\]|\\.)*)"|([^\s'"]+)""")
VAR_RE = re.compile(r"\$\{([A-Za-z_][A-Za-z0-9_]*)\}|\$([A-Za-z_][A-Za-z0-9_]*)")


def shell_words(line: str, env: dict) -> list[str] | None:
    """The words of one simple shell line (no command substitution: None)."""
    if "$(" in line or "`" in line:
        return None
    words, cur, last_end = [], None, None
    for m in WORD_RE.finditer(line):
        if m.group(0).startswith("#") and (cur is None or m.start() != last_end):
            break
        if m.group(1) is not None:
            piece = m.group(1)
        else:
            raw = m.group(2) if m.group(2) is not None else m.group(3)
            piece = VAR_RE.sub(lambda v: env.get(v.group(1) or v.group(2), ""), raw)
            if m.group(3) is not None and piece.startswith("~"):
                piece = str(Path.home()) + piece[1:]
        if cur is not None and m.start() == last_end:
            cur += piece
            words[-1] = cur
        else:
            cur = piece
            words.append(cur)
        last_end = m.end()
    return words


def split_unquoted(line: str, sep: str) -> list[str]:
    """line split at each sep outside quotes."""
    out, cur, q = [], "", None
    for ch in line:
        if q:
            q = None if ch == q else q
        elif ch in "'\"":
            q = ch
        elif ch == sep:
            out.append(cur)
            cur = ""
            continue
        cur += ch
    return out + [cur]


def apps_from_stage_script(path: Path) -> tuple[str, list[App]]:
    """(card, apps) from a cardN_stage.sh: its plain assignments and its `app NN DOL TITLE ARGS...` lines (read, not
    run)."""
    text = path.read_text(errors="replace")
    env = {"HOME": str(Path.home())}
    prefix = None
    m = re.search(r"apps/wl([A-Za-z0-9]+)_\$1", text)
    if m:
        prefix = m.group(1)
    apps = []
    for raw in text.split("\n"):
        line = raw.strip()
        parts = [p.strip() for p in split_unquoted(line, ";")]
        if parts and all(re.match(r"^[A-Za-z_][A-Za-z0-9_]*=", p) for p in parts if p):
            for p in parts:
                if not p:
                    continue
                k, v = p.split("=", 1)
                w = shell_words(v, env)
                if w is not None:
                    env[k] = w[0] if w else ""
            continue
        if line.startswith("app ") and not line.startswith("app()"):
            w = shell_words(line, env)
            if w is None or len(w) < 4:
                continue
            number, dol, name, args = w[1], w[2], w[3], w[4:]
            app = "wl%s_%s" % (prefix or "", number)
            apps.append(App(app, number, name, args, dol, elf_beside(dol)))
    return prefix or "", apps


# ---- the logs ---------------------------------------------------------------------------------------------------

@dataclass
class Run:
    log: Path
    lines: int = 0
    run: str = ""
    play: str = ""
    files: int | None = None
    uptime_s: float | None = None
    end: str = "cut off (no \"leaving\" line)"
    end_line: str = ""
    fps: str = ""
    fps_line: str = ""
    guards: dict = field(default_factory=dict)
    app: App | None = None
    fpself: int = 0
    lockstep: int = 0


RUN_OPTIONS_RE = re.compile(r'run options: (\d+) files, play "([^"]*)"')
SETS_RE = re.compile(r"sets: named (\S+?)_press_NN")
# A run's outputs carry its run= name ("<run>_profile1.txt", "<run>_textrace-0.txt": play.h,
# wl_xb_play_run_name); an older run has them without it ("profile1.txt"). Both are read.
PROFILE_NAME_RE = re.compile(r"^(?:(?P<run>.+)_)?(?P<kind>profile|freeze)(?P<n>\d+)\.txt$")
TEXTRACE_NAME_RE = re.compile(r"^(?:(?P<run>.+)_)?textrace-(?P<n>\d+)\.txt$")


def output_run(name: str) -> str:
    """The run= name an output's file name begins with ("" for an older run's: no prefix)."""
    m = PROFILE_NAME_RE.match(name) or TEXTRACE_NAME_RE.match(name)
    return (m.group("run") or "") if m else ""


def is_textrace(name: str) -> bool:
    return TEXTRACE_NAME_RE.match(name) is not None
FPS_RE = re.compile(r"\[fps\] run ended \(([^)]*)\): (median [0-9.]+)")
# the line since 2026-10-31: the frames' median, then the flips' ("...frames a second (...); flips median 12.9, ...")
FPS_FLIPS_RE = re.compile(r"; flips median ([0-9.]+)")


def fps_of(line: str) -> str:
    """The frame rate's median from a "[fps] run ended" line, with its form: "median 6.4 frames a second (flips
    12.9)" from the line since 2026-10-31, "median 12.9 flips a second (old line: about twice the frames)" from the
    one before it."""
    m = FPS_RE.search(line)
    if not m:
        return line
    if "frames a second" in line:
        f = FPS_FLIPS_RE.search(line)
        return "%s frames a second%s" % (m.group(2), " (flips %s)" % f.group(1) if f else "")
    return "%s flips a second (old line: about twice the frames)" % m.group(2)


def read_run(log: Path) -> Run:
    r = Run(log, guards={k: 0 for k in GUARDS})
    state = None
    finished = None
    left = False
    with open(log, "r", errors="replace") as f:
        for line in f:
            line = line.rstrip("\r\n")
            r.lines += 1
            for k, rx in GUARDS.items():
                if rx.search(line):
                    r.guards[k] += 1
            if state is None:
                for s, rx in END_STATES:
                    if rx.search(line):
                        state = (s, line)
                        break
            if "KeTickCount" in line:
                u = log_diff.UPTIME_RE.search(line)
                if u:
                    r.uptime_s = int(u.group(1)) / 1000.0
            elif "run options:" in line and not r.play:
                m = RUN_OPTIONS_RE.search(line)
                if m:
                    r.files, r.play = int(m.group(1)), m.group(2)
            elif "sets: named" in line and not r.run:
                m = SETS_RE.search(line)
                if m:
                    r.run = m.group(1)
            elif "script finished" in line:
                finished = line
            elif "leaving (" in line:
                left = True
            elif "[fps] run ended" in line:
                r.fps = fps_of(line)
                r.fps_line = line
            if "fpself" in line:
                r.fpself += 1
            if "[lockstep]" in line:
                r.lockstep += 1
    if state is not None:
        r.end, r.end_line = state
    elif finished:
        r.end, r.end_line = ("script finished" + (", left for the loader" if left else ", never left (no \"leaving\")"),
                             finished)
    elif r.fps and "(process exit 0)" in r.fps_line:
        # the lean build logs its frame rate's end and little else (no "script finished", no "leaving")
        r.end, r.end_line = "process exit 0 (the frame-rate report's last line; a lean build's log)", r.fps_line
    elif left:
        r.end = "left for the loader, no \"script finished\""
    return r


def match_apps(runs: list[Run], apps: list[App]) -> list[App]:
    """Gives each run its app; the apps without a run."""
    free = list(apps)
    for r in runs:
        a = next((a for a in free if r.run and a.run == r.run), None)
        if a is None:
            a = next((a for a in free if a.play and a.play == r.play and not (r.run and a.run and a.run != r.run)), None)
        if a is not None:
            free.remove(a)
            r.app = a
    return free


# ---- the tools --------------------------------------------------------------------------------------------------

@dataclass
class Step:
    tool: str
    target: str
    status: str = "skipped"          # ok, found (ran, findings), failed, skipped
    why: str = ""
    summary: list = field(default_factory=list)
    detail: str = ""                  # the full output's file, relative to the analysis folder


def run_tool(cmd: list[str], out_file: Path, timeout: int, cwd: Path | None = None) -> tuple[int, str]:
    out_file.parent.mkdir(parents=True, exist_ok=True)
    try:
        with open(out_file, "w") as f:
            p = subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, timeout=timeout, cwd=cwd)
        code = p.returncode
    except subprocess.TimeoutExpired:
        code = -1
        with open(out_file, "a") as f:
            f.write("\ncard_read: timed out after %d s\n" % timeout)
    except OSError as e:
        code = -2
        with open(out_file, "a") as f:
            f.write("\ncard_read: %s\n" % e)
    return code, out_file.read_text(errors="replace")


def tail(text: str, n: int) -> list[str]:
    return [l for l in text.rstrip("\n").split("\n")[-n:]]


class Analysis:
    def __init__(self, results: Path, out: Path, a):
        self.r = results
        self.o = out
        self.a = a
        self.steps: list[Step] = []
        self.runs: list[Run] = []
        self.apps: list[App] = []
        self.apps_from = ""
        self.lone_apps: list[App] = []
        self.diff_summary: dict | None = None
        self.prev: Path | None = None
        self.card = ""

    # -- inputs
    def find_apps(self):
        a = self.a
        man = self.r / MANIFEST
        m = re.match(r"^logs(\d+[a-z]*)$", self.r.name)
        self.card = m.group(1) if m else ""
        if man.exists() and apps_from_manifest(man):
            self.apps, self.apps_from = apps_from_manifest(man), str(man)
            try:
                self.card = str(json.loads(man.read_text()).get("card", self.card))
            except ValueError:
                pass
        elif (self.r / "apps").is_dir() and apps_from_metas(self.r / "apps"):
            self.apps, self.apps_from = apps_from_metas(self.r / "apps"), str(self.r / "apps")
        else:
            stage = Path(a.stage) if a.stage else None
            if stage is not None and stage.exists():
                prefix, self.apps = apps_from_stage_script(stage)
                self.card = prefix or self.card
                self.apps_from = str(stage)
        if a.elf:
            for app in self.apps:
                app.elf = app.elf or a.elf

    def elf_for(self, run: Run) -> str | None:
        if run.app is not None and run.app.elf and Path(run.app.elf).exists():
            return run.app.elf
        if run.app is not None and run.app.dol:
            e = elf_beside(run.app.dol)
            if e:
                return e
        return self.a.elf

    def elf_for_output(self, name: str) -> str | None:
        """The ELF of the run an output's name says (<run>_profile1.txt: its log's run, else its app's), or None."""
        run = output_run(name)
        if not run:
            return None
        r = next((r for r in self.runs if r.run == run), None)
        if r is not None and self.elf_for(r):
            return self.elf_for(r)
        app = next((a for a in self.apps if a.run == run), None)
        if app is not None and app.elf and Path(app.elf).exists():
            return app.elf
        if app is not None and app.dol:
            return elf_beside(app.dol)
        return None

    def tool(self, *names: str) -> Path | None:
        for n in names:
            for base in (HERE, REPO / "tools"):
                p = base / n
                if p.exists():
                    return p
        return None

    def replay_program(self) -> str | None:
        for c in (self.a.replay, os.environ.get("WL_REPLAY"), str(REPO / "build/host/xbox/tools/xbox_nv2a_replay")):
            if c and Path(c).exists() and os.access(c, os.X_OK):
                return c
        return None

    # -- the plan: (step, command, output file, timeout, parser)
    def plan(self):
        py = sys.executable
        jobs = []
        logs = [r.log for r in self.runs]
        rel = lambda p: os.path.relpath(p, self.o)  # noqa: E731
        # the profile dumps (profile.txt itself is the switch, not a dump) and the freeze's: <run>_profile<N>.txt,
        # <run>_freeze<N>.txt, profile<N>.txt and freeze<N>.txt before
        profiles = sorted((p for p in self.r.glob("*.txt") if PROFILE_NAME_RE.match(p.name)),
                          key=lambda p: (output_run(p.name), PROFILE_NAME_RE.match(p.name).group("kind") != "profile",
                                         int(PROFILE_NAME_RE.match(p.name).group("n"))))

        # card_report: one a log
        cr = self.tool("card_report.py")
        for run in self.runs:
            s = Step("card_report", run.log.name)
            elf = self.elf_for(run)
            if cr is None:
                s.why = "not in this tree"
            elif elf is None:
                s.why = "no ELF for this run (the manifest's, the DOL's beside it, or --elf)"
            else:
                out = self.o / "card_report" / (run.log.stem + ".txt")
                s.detail = rel(out)
                # (the run's own profiles beside its log when they carry its name; card_report matches each window
                # to the file its log line names. Old names: the log alone, as before)
                own = [str(p) for p in profiles if run.run and output_run(p.name) == run.run and
                       PROFILE_NAME_RE.match(p.name).group("kind") == "profile"]
                jobs.append((s, [py, str(cr), elf, str(run.log)] + own, out, 900, self.parse_card_report))
            self.steps.append(s)

        # wl_profile: every dump, with its run's ELF when its name says the run (else the first run's)
        wp = self.tool("wl_profile.py")
        elf_any = next((self.elf_for(r) for r in self.runs if self.elf_for(r)), self.a.elf)
        for p in profiles:
            s = Step("wl_profile", p.name)
            elf = self.elf_for_output(p.name) or elf_any
            if wp is None:
                s.why = "not in this tree"
            elif elf is None:
                s.why = "no ELF (--elf)"
            else:
                out = self.o / "profiles" / (p.stem + ".txt")
                s.detail = rel(out)
                jobs.append((s, [py, str(wp), elf, str(p), "--top", "25"], out, 900, self.parse_head(12)))
            self.steps.append(s)

        # frame_faults: every stream
        ff = self.tool("frame_faults.py")
        streams = sorted((self.r / "shots").glob("*.wlss")) if (self.r / "shots").is_dir() else []
        for st in streams:
            s = Step("frame_faults", st.name)
            if ff is None:
                s.why = "not in this tree"
            elif self.a.no_frames:
                s.why = "--no-frames"
            else:
                d = self.o / "ff"
                out = d / (st.stem + ".txt")
                s.detail = rel(out)
                cmd = [py, str(ff), str(st), "--cache", str(d / (st.stem + ".npz")), "--out", str(d / ("pics_" + st.stem))]
                jobs.append((s, cmd, out, 7200, self.parse_frame_faults))
            self.steps.append(s)
        if not streams:
            self.steps.append(Step("frame_faults", "streams", "skipped", "no stream (shots/*.wlss) on this card"))

        # card_compare: the sets
        cc = self.tool("card_compare.py")
        caps = sorted((self.r / "play").glob("*.cap")) if (self.r / "play").is_dir() else []
        sets = [c for c in caps if (self.r / "shots" / (c.stem + ".bmp")).exists()]
        s = Step("card_compare", "%d sets" % len(sets))
        replay = self.replay_program()
        if cc is None:
            s.why = "not in this tree"
        elif not sets:
            s.why = "no set (play/<set>.cap with shots/<set>.bmp)"
        elif replay is None:
            s.why = "no replay program (--replay, $WL_REPLAY, or a host build at %s)" % (REPO / "build/host")
        elif self.a.no_compare:
            s.why = "--no-compare"
        else:
            out = self.o / "compare" / "card_compare.out"
            s.detail = rel(self.o / "compare" / "card_compare.txt")
            jobs.append((s, [py, str(cc), str(self.r), "--replay", replay, "--out", str(self.o / "compare"),
                             "--jobs", str(max(1, self.a.jobs // 2))], out, 7200, self.parse_card_compare))
        self.steps.append(s)

        # tex_trace: every texture trace, flags summed
        tt = self.tool("tex_trace.py")
        traces = sorted([p for d in (self.r / "textrace", self.r) if d.is_dir() for p in d.glob("*textrace-*.txt")
                         if is_textrace(p.name)],
                        key=lambda p: (output_run(p.name), int(TEXTRACE_NAME_RE.match(p.name).group("n"))))
        if traces:
            s = Step("tex_trace", "%d traces" % len(traces))
            if tt is None:
                s.why = "not in this tree"
            else:
                s.detail = rel(self.o / "textrace")
                self.textrace = (s, traces)
                for t in traces:
                    out = self.o / "textrace" / (t.stem + ".txt")
                    jobs.append((Step("tex_trace", t.name), [py, str(tt), "--flagged", str(t)], out, 600,
                                 self.parse_tex_trace))
            self.steps.append(s)

        # fptrace_check: the self-test's log lines; the traces with a checker
        fp = self.tool("fptrace_check.py")
        fp_logs = [r.log for r in self.runs if r.fpself]
        fp_parts = sorted(self.r.rglob("fptrace-*.bin"))
        if fp_logs or fp_parts:
            if fp is None:
                self.steps.append(Step("fptrace_check", "logs and traces", "skipped",
                                       "not in this tree (%d logs with fpself lines, %d traces)" % (len(fp_logs),
                                                                                                 len(fp_parts))))
            else:
                if fp_logs:
                    s = Step("fptrace_check", "log (%d)" % len(fp_logs))
                    out = self.o / "fptrace" / "log.txt"
                    s.detail = rel(out)
                    jobs.append((s, [py, str(fp), "log"] + [str(p) for p in fp_logs], out, 900, self.parse_tail(12)))
                    self.steps.append(s)
                if fp_parts:
                    s = Step("fptrace_check", "check (%d parts)" % len(fp_parts))
                    if not self.a.fpcheck:
                        s.why = "no checker (--fpcheck: fptrace_check.py build makes it)"
                    else:
                        out = self.o / "fptrace" / "check.txt"
                        s.detail = rel(out)
                        jobs.append((s, [py, str(fp), "check", "--checker", self.a.fpcheck] + [str(p) for p in fp_parts],
                                     out, 3600, self.parse_tail(12)))
                    self.steps.append(s)

        # lockstep_compare: the Wii's digests against the host's
        # (lockstep_compare.py HOST_LOG WII_LOG: the first frame, region and GPU frame that differ, the next round's
        # settings; without the host's log, --summary of each Wii log)
        lc = self.tool("lockstep_compare.py")
        for run in [r for r in self.runs if r.lockstep]:
            s = Step("lockstep_compare", run.log.name)
            out = self.o / "lockstep" / (run.log.stem + ".txt")
            if lc is None:
                s.why = "not in this tree"
            elif not self.a.host_log:
                s.detail = rel(out)
                s.why = "the Wii's side alone (--host-log: the same script's deterministic host run)"
                jobs.append((s, [py, str(lc), "--summary", str(run.log)], out, 600, self.parse_tail(10)))
            else:
                s.detail = rel(out)
                cmd = [py, str(lc), self.a.host_log, str(run.log), "--wii-dir", str(self.r),
                       "--next", str(self.o / "lockstep" / (run.log.stem + "_next.txt"))]
                elf = self.elf_for(run)
                cmd += ["--wii-elf", elf] if elf else []
                jobs.append((s, cmd, out, 1800, self.parse_tail(15)))
            self.steps.append(s)

        # the GX conformance test (wl_gxconf.dol: sd:/gxconf/console.bin) against the host's prediction
        gc = self.tool("gxconf_compare.py")
        console = self.r / "gxconf" / "console.bin"
        if console.exists():
            s = Step("gxconf_compare", "gxconf/console.bin")
            host = self.a.gxconf_host or str(REPO / "build/host/xbox/tests/gpu/gxconf_hw.bin")
            if gc is None:
                s.why = "not in this tree"
            elif not Path(host).exists():
                s.why = "no host prediction (--gxconf-host: test_xbox_gxconf's gxconf_hw.bin)"
            else:
                out = self.o / "gxconf" / "compare.txt"
                s.detail = rel(out)
                jobs.append((s, [py, str(gc), str(console), host, "--png", str(self.o / "gxconf")], out, 1800,
                             self.parse_tail(15)))
            self.steps.append(s)
        return jobs

    # -- parsers: (step, exit code, text) -> fills the step
    def parse_card_report(self, s, code, text):
        lines = text.split("\n")
        s.status = "ok" if code == 0 else "failed"
        keep = [l for l in lines[1:6] if l.strip()]
        s.summary = keep[:1] + [l for l in lines if l.startswith(("guards:", "GPU hangs:", "GPU token"))][:3]

    def parse_head(self, n):
        def f(s, code, text):
            s.status = "ok" if code == 0 else "failed"
            s.summary = [l for l in text.split("\n") if l.strip()][:n] if code == 0 else tail(text, 6)
        return f

    def parse_tail(self, n):
        def f(s, code, text):
            s.status = "ok" if code == 0 else ("found" if code in (1, 3) and text.strip() else "failed")
            s.summary = tail(text, n)
        return f

    def parse_frame_faults(self, s, code, text):
        kinds: dict = {}
        total = None
        for l in text.split("\n"):
            w = l.split()
            if len(w) >= 5 and w[0].isdigit() and w[1] == "gx" and w[2].lstrip("-").isdigit():
                kinds[w[3]] = kinds.get(w[3], 0) + 1
            m = re.match(r"^(\S+): (\d+) frames, (\d+) faults in (\d+) frames", l)
            if m:
                total = l
        if code in (0, 3) and total:
            s.status = "found" if code == 3 else "ok"
            s.summary = [total + ("; " + ", ".join("%s %d" % kv for kv in sorted(kinds.items())) if kinds else "")]
        else:
            s.status = "failed"
            s.summary = tail(text, 4)

    def parse_card_compare(self, s, code, text):
        lines = text.split("\n")
        table = []
        on = False
        for l in lines:
            if l.startswith("set "):
                on = True
            if on:
                if not l.strip():
                    break
                table.append(l)
        s.status = "ok" if code == 0 else "failed"
        s.summary = (lines[:1] + table) if table else tail(text, 6)

    def parse_tex_trace(self, s, code, text):
        s.status = "ok" if code == 0 else "failed"
        flags: dict = {}
        for l in text.split("\n"):
            if l.startswith("flags over the whole trace:"):
                body = l.split(":", 1)[1].strip()
                if body != "none":
                    for part in body.split(","):
                        k, _, n = part.strip().rpartition(" ")
                        if n.isdigit():
                            flags[k] = flags.get(k, 0) + int(n)
        s.summary = [flags]

    # -- run it all
    def run(self) -> int:
        self.o.mkdir(parents=True, exist_ok=True)
        self.find_apps()
        self.runs = [read_run(p) for p in sorted(self.r.glob("log-*.log"))]
        self.lone_apps = match_apps(self.runs, self.apps)
        self.textrace = None
        jobs = self.plan()
        with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, self.a.jobs)) as pool:
            futs = {pool.submit(run_tool, cmd, out, t): (s, parse) for s, cmd, out, t, parse in jobs}
            for fu in concurrent.futures.as_completed(futs):
                s, parse = futs[fu]
                code, text = fu.result()
                parse(s, code, text)
                if s.status == "failed" and not s.why:
                    s.why = "exit status %d" % code
        if self.textrace is not None:
            s, traces = self.textrace
            flags: dict = {}
            failed = 0
            for st, *_ in [j for j in jobs if j[0].tool == "tex_trace" and j[0] is not s]:
                if st.status == "failed":
                    failed += 1
                for k, n in (st.summary[0] if st.summary and isinstance(st.summary[0], dict) else {}).items():
                    flags[k] = flags.get(k, 0) + n
            s.status = "failed" if failed else ("found" if flags else "ok")
            s.why = "%d traces failed" % failed if failed else ""
            s.summary = ["flags over %d traces: %s" % (len(traces), ", ".join("%s %d" % kv for kv in sorted(flags.items()))
                                                        or "none")]
        self.log_diff()
        report = self.report()
        (self.o / "report.txt").write_text("\n".join(report) + "\n")
        print("\n".join(report))
        failed = [s for s in self.steps if s.status == "failed"]
        return 1 if failed or self.lone_apps else 0

    def log_diff(self):
        s = Step("log_diff", "")
        earlier = self.earlier_folders()
        prev = Path(self.a.prev) if self.a.prev else (earlier[-1] if earlier else None)
        if prev is None or not prev.exists():
            s.why = "no earlier card's folder (--prev)"
            self.steps.append(s)
            return
        self.prev = Path(prev)
        s.target = "against %s" % self.prev.name
        history = earlier
        try:
            lines, summary = log_diff.compare(self.prev, self.r, history if history else None)
        except FileNotFoundError as e:
            s.status, s.why = "failed", str(e)
            self.steps.append(s)
            return
        out = self.o / "log_diff.txt"
        out.write_text("\n".join(lines) + "\n")
        s.detail = os.path.relpath(out, self.o)
        c = summary.get("card") or {}
        s.status = "found" if c.get("never_seen") else "ok"
        s.summary = ["%d new kinds (%d warnings or errors), %d gone, %d rates moved x2; %d warnings never seen on an "
                     "earlier card (%d folders)" % (c.get("new_kinds", 0), c.get("new_warnings", 0),
                                                     c.get("gone_kinds", 0), c.get("rate_changes", 0),
                                                     c.get("never_seen", 0), len(history))]
        s.summary += ["  never seen: " + k for k in c.get("never_seen_kinds", [])[:6]]
        if summary.get("lone_new"):
            s.summary.append("  runs with no counterpart on %s: %s" % (self.prev.name, ", ".join(summary["lone_new"])))
        self.diff_summary = summary
        self.steps.append(s)

    def earlier_folders(self) -> list[Path]:
        """The results folders beside this one with a lower card number (logs<N> by N, then the letters after it)."""
        def key(p: Path):
            m = re.match(r"^logs(\d+)([a-z]*)$", p.name)
            return (int(m.group(1)), m.group(2)) if m else None
        me = key(self.r)
        if me is None:
            return []
        out = [p for p in self.r.parent.iterdir() if p.is_dir() and key(p) is not None and key(p) < me
               and any(p.glob("log-*.log"))]
        return sorted(out, key=key)

    # -- the report
    def verdict(self) -> list[str]:
        v = []
        clean = [r for r in self.runs if r.end.startswith(("script finished, left", "process exit 0"))]
        v.append("runs: %d logs for %d apps; %d ended as their script said (script finished and back to the loader, or a lean build's process exit 0)" % (
            len(self.runs), len(self.apps), len(clean)))
        for r in self.runs:
            if r not in clean:
                v.append("  %s %s: %s" % (r.log.name, r.app.app if r.app else "", r.end))
            elif r.guards["crash"] or r.guards["freeze"] or r.guards["stall"] or r.guards["GPU hang"]:
                v.append("  %s: crash %d, freeze %d, stall %d, GPU hang %d" % (
                    r.log.name, r.guards["crash"], r.guards["freeze"], r.guards["stall"], r.guards["GPU hang"]))
        for app in self.lone_apps:
            v.append("  NO LOG for %s (%s)" % (app.app, app.run or app.play))
        ff = [s for s in self.steps if s.tool == "frame_faults" and s.status in ("ok", "found")]
        if ff:
            short = []
            for s in ff:
                m = re.match(r"^(\S+): (\d+) frames, (\d+) faults in (\d+) frames", s.summary[0] if s.summary else "")
                short.append("%s %s in %s of %s" % m.group(1, 3, 4, 2) if m else s.target)
            v.append("frame faults (faults in frames of frames): " + ", ".join(short))
        for s in self.steps:
            if s.tool == "card_compare" and s.status == "ok":
                rows = [l for l in s.summary if re.match(r"^\S+\s+[0-9.]+%", l)]
                notsame = [l.split()[0] for l in rows if " NOT " in l]
                worst = sorted(rows, key=lambda l: -float(l.split()[2].rstrip("%")))[:3]
                v.append("sets compared: %d%s; most pixels above 32: %s" % (
                    len(rows), ", NOT the same frame: " + ", ".join(notsame) if notsame else "",
                    ", ".join("%s %s" % (l.split()[0], l.split()[2]) for l in worst) or "none"))
            if s.tool in ("tex_trace", "log_diff") and s.status in ("ok", "found") and s.summary and \
                    not is_textrace(s.target):
                v.append("%s: %s" % (s.tool, s.summary[0]))
        bad = [s for s in self.steps if s.status == "failed"]
        skipped = sorted({s.tool for s in self.steps if s.status == "skipped"})
        v.append("tools: %d ran, %d failed%s%s" % (
            sum(1 for s in self.steps if s.status in ("ok", "found")), len(bad),
            " (" + ", ".join("%s %s" % (s.tool, s.target) for s in bad[:6]) + ")" if bad else "",
            "; skipped: " + ", ".join(skipped) if skipped else ""))
        return v

    def report(self) -> list[str]:
        L = ["card_read: %s%s, analysed %s into %s" % (self.r, " (card %s)" % self.card if self.card else "",
                                                     datetime.datetime.now().strftime("%Y-%m-%d %H:%M"), self.o)]
        if getattr(self.a, "copy_lines", None):
            L += self.a.copy_lines
        L += ["", "== the verdict"] + self.verdict()
        L += ["", "== the runs (apps from %s)" % (self.apps_from or "nowhere: no manifest, meta.xml or staging script")]
        for r in self.runs:
            app = r.app
            who = "%s (%s)" % (app.app, app.run or "no run=") if app else "no app matched"
            up = "%.0f s" % r.uptime_s if r.uptime_s else "no uptime"
            L.append("%s: %s, %s, %s: %s%s" % (r.log.name, who, r.play or "no play setting", up, r.end,
                                                ", fps " + r.fps if r.fps else ""))
            if r.end_line and not r.end.startswith("script finished"):
                L.append("    " + log_diff.clip(r.end_line, 150))
            g = r.guards
            L.append("    %d lines; crash %d, freeze %d, stall %d, GPU hang %d, held off %d, not an action %d; "
                     "%d errors, %d warnings" % (r.lines, g["crash"], g["freeze"], g["stall"], g["GPU hang"],
                                                 g["held off"], g["not an action"], g["errors"], g["warnings"]))
            if app is not None and app.switches:
                L.append("    switches: " + ",".join(app.switches))
        for app in self.lone_apps:
            L.append("NO LOG: %s (%s, %s): not run, or its log lost" % (app.app, app.run or "no run=", app.play))
        order = ["card_report", "wl_profile", "frame_faults", "card_compare", "tex_trace", "fptrace_check",
                 "lockstep_compare", "gxconf_compare", "log_diff"]
        shown = [s for s in self.steps if not (s.tool == "tex_trace" and is_textrace(s.target))]
        L += ["", "== the tools"]
        for t in order:
            for s in [s for s in shown if s.tool == t]:
                head = "%-16s %-28s %-7s" % (s.tool, log_diff.clip(s.target, 28), s.status)
                L.append(head + ("  " + s.why if s.why else "") + ("  -> " + s.detail if s.detail and s.status != "skipped"
                                                                    else ""))
                for line in s.summary:
                    if isinstance(line, str):
                        L.append("    " + line)
        return L


# ---- read: the card copied ----------------------------------------------------------------------------------------

def plan_copy(card: Path, title: str, staged: dict) -> tuple[list, list, list]:
    """(copies (src, out-relative dst, kind), DOLs (app, path), notes)."""
    tdir = card / "xbox" / title
    copies, dols, notes = [], [], []
    if not tdir.is_dir():
        raise FileNotFoundError("no title folder %s" % tdir)
    for p in sorted(tdir.iterdir()):
        name = p.name
        if name in GAME_DATA:
            continue
        if p.is_dir():
            for f in sorted(x for x in p.rglob("*") if x.is_file()):
                rel = f.relative_to(p)
                if name == "logs":
                    copies.append((f, str(rel), "log" if f.suffix == ".log" else "logs"))
                elif name == "play":
                    st = staged.get("play/" + str(rel))
                    if st is not None and f.suffix != ".txt" and st == f.stat().st_size:
                        continue  # put there by the staging
                    copies.append((f, "play/" + str(rel), "play"))
                elif name == "shots":
                    copies.append((f, "shots/" + str(rel), "shots"))
                else:
                    copies.append((f, name + "/" + str(rel), "new: " + name + "/"))
            if name not in KNOWN_DIRS:
                notes.append("a folder this reader does not know: %s/ (copied as it is)" % name)
        elif p.is_file():
            if is_textrace(name):
                copies.append((p, "textrace/" + name, "textrace"))
            else:
                copies.append((p, name, "title folder"))
    for name in (MANIFEST, "wl_pipeline.txt"):
        if (card / name).is_file():
            copies.append((card / name, name, "card"))
    for name in ROOT_OUTPUTS:
        d = card / name
        if d.is_dir():
            copies += [(f, "%s/%s" % (name, f.relative_to(d)), name + "/") for f in sorted(d.rglob("*")) if f.is_file()]
    apps = card / "apps"
    if apps.is_dir():
        for d in sorted(apps.iterdir()):
            if d.is_dir() and (d.name.startswith("wl") or d.name == title):
                if (d / "meta.xml").is_file():
                    copies.append((d / "meta.xml", "apps/%s/meta.xml" % d.name, "app"))
                if (d / "boot.dol").is_file():
                    dols.append((d.name, d / "boot.dol"))
    return copies, dols, notes


def read_card(card: Path, out: Path, title: str) -> list[str]:
    """Copies the card's results into out; the report's copy lines."""
    staged: dict = {}
    man = card / MANIFEST
    if man.is_file():
        try:
            staged = json.loads(man.read_text()).get("staged", {})
        except ValueError:
            staged = {}
    copies, dols, notes = plan_copy(card, title, staged)
    out.mkdir(parents=True, exist_ok=True)
    rows, kinds = [], {}
    for src, dst, kind in copies:
        digest, n = copy_hashed(src, out / dst)
        rows.append("%s  %d  %s  %s" % (digest, n, src.relative_to(card), dst))
        k = kinds.setdefault(kind, [0, 0])
        k[0] += 1
        k[1] += n
    for app, dol in dols:
        rows.append("%s  %d  %s  -" % (sha256_file(dol), dol.stat().st_size, dol.relative_to(card)))
    (out / COPIED).write_text("\n".join(rows) + "\n")
    lines = ["copied from %s: %d files, %.1f MB (each checked); %s" % (
        card, len(copies), sum(k[1] for k in kinds.values()) / 1e6,
        ", ".join("%s %d (%.1f MB)" % (k, v[0], v[1] / 1e6) for k, v in sorted(kinds.items())))]
    lines += ["  " + n for n in notes]
    if not staged:
        lines.append("  no manifest on the card (%s): the staged captures were copied too" % MANIFEST)
    return lines


# ---- check: a card's apps judged ----------------------------------------------------------------------------------

def dol_words(path: Path) -> set:
    """The words of a DOL's (or ELF's) printable strings: the names its code compares with."""
    data = path.read_bytes()
    words: set = set()
    for m in re.finditer(rb"[\x20-\x7e]{3,}", data):
        for w in re.split(rb"[^A-Za-z0-9_.\-]+", m.group(0)):
            if w:
                words.add(w.decode("ascii"))
    return words


def is_dol(path: Path) -> bool:
    try:
        with open(path, "rb") as f:
            head = f.read(0x100)
    except OSError:
        return False
    if len(head) < 0x100:
        return False
    entry = int.from_bytes(head[0xE0:0xE4], "big")
    text0 = int.from_bytes(head[0x48:0x4C], "big")
    return 0x80000000 <= entry < 0x81800000 and 0x80000000 <= text0 < 0x81800000


def script_steps(path: Path) -> list[tuple[int, str]]:
    out = []
    for i, line in enumerate(path.read_text(errors="replace").split("\n"), 1):
        s = line.strip()
        if s and not s.startswith("#"):
            out.append((i, s))
    return out


def check_script(path: Path, words: set, title: str, title_dir: Path, hdd: Path, maps: Path) -> tuple[list, list, int]:
    """(refusals, warnings, steps) of one play script."""
    bad, warn = [], []
    steps = script_steps(path)
    if len(steps) > STEP_LIMIT:
        bad.append("%s: %d steps, over %d" % (path.name, len(steps), STEP_LIMIT))
    depth = 0
    for n, s in steps:
        body = re.sub(r"\s+#.*$", "", s)
        body = re.sub(r"^\d+:\s*", "", body)  # "<n>: <step>"
        w = body.split()
        verb = w[0]
        where = "%s:%d (%s)" % (path.name, n, log_diff.clip(body, 60))
        if verb == "repeat":
            depth += 1
        elif verb == "end":
            depth -= 1
            if depth < 0:
                bad.append("%s: an end without its repeat" % where)
                depth = 0
        if verb not in BUILTIN_STEPS and verb not in words:
            bad.append("%s: %r is not a step of the harness or a word of the DOL" % (where, verb))
        if verb in ("do", "until") and len(w) >= 2 and w[1] not in words:
            bad.append("%s: %r is not a word of the DOL (the title registers no such %s)" % (
                where, w[1], "action" if verb == "do" else "predicate"))
        if verb == "switch":
            if len(w) != 3 or w[2] not in ("on", "off"):
                bad.append("%s: not switch <name> on|off" % where)
            elif w[1] not in words:
                bad.append("%s: switch %r is not a word of the DOL" % (where, w[1]))
        for rx, tmpl in TITLE_FILES.get(title, []):
            m = rx.match(body)
            if m:
                rel = tmpl.format(*m.groups())
                top, _, rest = rel.partition("/")
                target = {"hdd": hdd, "maps": maps}.get(top, title_dir / top) / rest
                if not target.exists():
                    bad.append("%s: needs %s, not there" % (where, target))
    if depth:
        bad.append("%s: %d repeat without its end" % (path.name, depth))
    if steps and steps[-1][1].split()[0] != "quit":
        warn.append("%s: does not end with quit (the run will not return to the Homebrew Channel by itself)" % path.name)
    return bad, warn, len(steps)


def check_card(root: Path, card: str | None, title: str, play: Path, hdd: Path, maps: Path,
               title_dir: Path) -> tuple[list, list, list[App], dict]:
    """(refusals, warnings, apps, scripts' step counts)."""
    bad, warn = [], []
    apps_dir = root / "apps"
    dirs = sorted(d for d in apps_dir.glob("wl*") if d.is_dir()) if apps_dir.is_dir() else []
    if not dirs:
        return ["no app wl*_NN under %s" % apps_dir], warn, [], {}
    apps: list[App] = []
    runs: dict = {}
    steps: dict = {}
    numbers = []
    for d in dirs:
        m = re.match(r"^wl([A-Za-z0-9]+)_(\d{2})$", d.name)
        if not m:
            bad.append("%s: not named wl<card>_<NN>" % d.name)
            continue
        if card is None:
            card = m.group(1)
        if m.group(1) != card:
            bad.append("%s: an app of card %s on card %s" % (d.name, m.group(1), card))
            continue
        numbers.append(int(m.group(2)))
        meta, dol = d / "meta.xml", d / "boot.dol"
        try:
            name, args = read_meta(meta)
        except (OSError, ET.ParseError) as e:
            bad.append("%s: meta.xml unreadable (%s)" % (d.name, e))
            continue
        app = App(d.name, m.group(2), name, args, str(dol.resolve()) if dol.exists() else None)
        apps.append(app)
        if not dol.exists() or not is_dol(dol):
            bad.append("%s: boot.dol missing or not a DOL" % d.name)
            continue
        app.dol_sha256 = sha256_file(dol)
        app.elf = elf_beside(str(dol.resolve()))
        words = dol_words(dol)
        if TITLE_RUNTIME_WORD not in words:
            # another console program (wl_gxconf.dol: out=, first=, count=): its arguments are its own
            warn.append("%s: not a title's DOL (no %r): its arguments not judged" % (d.name, TITLE_RUNTIME_WORD))
            continue
        for a in args:
            if not a.startswith(OPTION_KEYS):
                bad.append("%s: argument %r is not run=, play=, switch= or file=" % (d.name, log_diff.clip(a, 60)))
        for key in ("run=", "play="):
            if sum(1 for a in args if a.startswith(key)) != 1:
                bad.append("%s: %s given %d times (once)" % (d.name, key, sum(1 for a in args if a.startswith(key))))
        run = app.run
        if run and not re.match(r"^[a-z]+%s_%s$" % (re.escape(card), m.group(2)), run):
            bad.append("%s: run=%s is not <letters>%s_%s" % (d.name, run, card, m.group(2)))
        if run in runs:
            bad.append("%s: run=%s again (%s has it)" % (d.name, run, runs[run]))
        runs[run] = d.name
        for s in app.switches:
            n = s.split("=", 1)[0]
            if n not in words:
                bad.append("%s: switch %r is not a word of its DOL (misspelt, or not in this build)" % (d.name, n))
        for f in app.files:
            if f not in words and f.split(".")[0] not in words:
                bad.append("%s: file=%s is not a word of its DOL" % (d.name, f))
        nfiles = len(app.switches) + len(app.files)
        if nfiles > VIRTUAL_FILES:
            bad.append("%s: %d switches and files, over %d" % (d.name, nfiles, VIRTUAL_FILES))
        play_set = app.play
        if play_set.startswith("script:"):
            rel = play_set[7:]
            sp = (play / rel[5:]) if rel.startswith("play/") else title_dir / rel
            if not sp.is_file():
                bad.append("%s: no script %s" % (d.name, sp))
            else:
                b, w, n = check_script(sp, words, title, title_dir, hdd, maps)
                bad += ["%s: %s" % (d.name, x) for x in b]
                warn += ["%s: %s" % (d.name, x) for x in w]
                steps[d.name] = n
        elif play_set.startswith("replay:"):
            cap = play_set[7:].split()[0]
            cp = (play / cap[5:]) if cap.startswith("play/") else title_dir / cap
            if not cp.is_file():
                bad.append("%s: no capture %s" % (d.name, cp))
        elif play_set and not re.match(r"^(bot:|look:|free$)", play_set):
            bad.append("%s: play=%s is not script:, replay:, bot:, look: or free" % (d.name, play_set))
        if not name:
            warn.append("%s: meta.xml has no name" % d.name)
    if numbers and sorted(numbers) != list(range(1, len(numbers) + 1)):
        bad.append("the apps are not numbered 01..%02d without a gap: %s" % (len(numbers), sorted(numbers)))
    return bad, warn, apps, steps


def cmd_check(a) -> int:
    root = Path(a.root)
    tdir = Path(a.title_dir) if a.title_dir else root / "xbox" / a.title
    play = Path(a.play) if a.play else tdir / "play"
    hdd = Path(a.hdd) if a.hdd else tdir / "hdd"
    maps = Path(a.maps) if a.maps else tdir / "maps"
    bad, warn, apps, steps = check_card(root, a.card, a.title, play, hdd, maps, tdir)
    for app in apps:
        print("%s: run=%s play=%s switches %d files %d%s" % (app.app, app.run, app.play, len(app.switches),
                                                          len(app.files), ", %d steps" % steps[app.app]
                                                          if app.app in steps else ""))
    for w in warn:
        print("warning: " + w)
    for b in bad:
        print("REFUSED: " + b)
    if a.manifest and not bad:
        staged = {}
        if play.is_dir():
            staged = {"play/" + str(p.relative_to(play)): p.stat().st_size for p in sorted(play.rglob("*")) if p.is_file()}
        card = apps[0].app[2:].split("_")[0] if apps else a.card
        m = {"card": card, "title": a.title, "staged_at": datetime.datetime.now().isoformat(timespec="seconds"),
             "apps": [dict(x.to_json(), steps=steps.get(x.app)) for x in apps], "staged": staged}
        Path(a.manifest).write_text(json.dumps(m, indent=1) + "\n")
        print("manifest: %s" % a.manifest)
    print("%s: %d apps, %d refusals, %d warnings" % (root, len(apps), len(bad), len(warn)))
    return 1 if bad else 0


# ---- the command line -----------------------------------------------------------------------------------------------

def add_analysis_options(p):
    p.add_argument("--elf", help="the ELF of every run that the manifest or the DOLs do not name")
    p.add_argument("--stage", help="the staging script whose app lines name the apps (no manifest or meta.xml)")
    p.add_argument("--prev", help="the card before's results folder (default: the one before by number)")
    p.add_argument("--replay", help="the xbox_nv2a_replay program (card_compare)")
    p.add_argument("--fpcheck", help="fptrace_check's checker program (fptrace_check.py build)")
    p.add_argument("--host-log", help="the host run's log for lockstep_compare")
    p.add_argument("--gxconf-host", help="the host's prediction for gxconf_compare (default the host build's "
                                         "xbox/tests/gpu/gxconf_hw.bin)")
    p.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 2), help="tools at once")
    p.add_argument("--no-frames", action="store_true", help="frame_faults left out (the slow part)")
    p.add_argument("--no-compare", action="store_true", help="card_compare left out")


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("read", help="copy a card into a results folder, then analyse it")
    r.add_argument("card", help="the SD card's root")
    r.add_argument("out", help="the new results folder")
    r.add_argument("--title", default="halo")
    add_analysis_options(r)
    an = sub.add_parser("analyse", help="analyse a results folder")
    an.add_argument("results")
    an.add_argument("--out", help="where the report goes (default RESULTS/read)")
    add_analysis_options(an)
    c = sub.add_parser("check", help="judge a card's (or a plan's) apps")
    c.add_argument("root", help="the card's root, or a plan folder laid out as one (apps/wl<N>_<NN>/)")
    c.add_argument("--card", help="the card's number (default: the first app's)")
    c.add_argument("--title", default="halo")
    c.add_argument("--title-dir", help="the title folder (default ROOT/xbox/<title>)")
    c.add_argument("--play", help="the scripts' folder (default the title folder's play/)")
    c.add_argument("--hdd", help="the hard disk folder (default the title folder's hdd/)")
    c.add_argument("--maps", help="the maps folder (default the title folder's maps/)")
    c.add_argument("--manifest", help="write the apps found as JSON here (when none is refused)")
    a = ap.parse_args(argv)

    if a.cmd == "check":
        return cmd_check(a)
    if a.cmd == "read":
        card, out = Path(a.card), Path(a.out)
        if out.exists() and any(out.glob("log-*.log")):
            print("card_read: %s already holds logs: a new folder for a new card" % out, file=sys.stderr)
            return 2
        if not (card / "xbox" / a.title).is_dir():
            print("card_read: %s has no xbox/%s: not the title's card" % (card, a.title), file=sys.stderr)
            return 2
        try:
            a.copy_lines = read_card(card, out, a.title)
        except (OSError, FileNotFoundError) as e:
            print("card_read: the copy failed: %s" % e, file=sys.stderr)
            return 2
        results, dest = out, out / "read"
    else:
        results = Path(a.results)
        if not results.is_dir():
            print("card_read: no folder %s" % results, file=sys.stderr)
            return 2
        dest = Path(a.out) if a.out else results / "read"
        a.copy_lines = None
    return Analysis(results.resolve(), dest.resolve(), a).run()


if __name__ == "__main__":
    sys.exit(main())
