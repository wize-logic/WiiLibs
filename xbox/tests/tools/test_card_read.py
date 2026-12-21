#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""xbox/tools/card_read.py and xbox/tools/log_diff.py on synthetic cards, logs and DOLs (no game data)."""
import io
import json
import re
import sys
import tempfile
import contextlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "xbox/tools"))
import card_read  # noqa: E402
import log_diff  # noqa: E402

failures = 0


def check(cond, what):
    global failures
    if not cond:
        failures += 1
        print("FAIL: " + what)


def quiet(fn, *args):
    out = io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
        code = fn(*args)
    return code, out.getvalue()


def fake_dol(path: Path, words):
    """A DOL header (a text section at 0x80004000, the entry inside) and the words as strings."""
    head = bytearray(0x100)
    head[0x00:0x04] = (0x100).to_bytes(4, "big")
    head[0x48:0x4C] = (0x80004000).to_bytes(4, "big")
    head[0x90:0x94] = (0x1000).to_bytes(4, "big")
    head[0xE0:0xE4] = (0x80004000).to_bytes(4, "big")
    body = b"\0".join(w.encode() for w in words) + b"\0"
    path.write_bytes(bytes(head) + body + b"\0" * 64)


def meta(path: Path, name, args):
    path.write_text('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<app version="1">\n  <name>%s</name>\n'
                    '  <arguments>\n%s  </arguments>\n</app>\n' % (
                        name, "".join("    <arg>%s</arg>\n" % a.replace("&", "&amp;") for a in args)))


LOG_HEAD = ("[I][VIDEO] 480p NTSC 59.94 Hz, XFB 640x480, EFB 640x480, 16:9, the 4:3 picture at 80..560 of 640\n"
            "[I][play] sets: named {run}_press_NN and {run}_auto_NN (the run's name, run=)\n"
            "[I][xbboot] run options: {files} files, play \"{play}\"\n")


def write_log(path: Path, run, play, body, end=True, files=0):
    text = LOG_HEAD.format(run=run, play=play, files=files)
    text += "".join("[I][xbirq] status: KeTickCount %d ms, host clock %d ms\n" % (t, t) for t in (10000, 20000, 60000))
    text += body
    if end:
        text += ("[I][play] test_input: script finished: quit\n[I][fps] run ended (process exit 0): median 12.5, least "
                 "0.0, most 30.0 (6 windows, 60 s)\n[I][system] leaving (loader)\n")
    path.write_text(text)


def test_builtin_steps():
    src = (ROOT / "xbox/runtime/play.c").read_text()
    m = re.search(r"static const char \*const verbs\[\] = \{(.*?)\};", src, re.S)
    check(m is not None, "play.c's verbs[] found")
    if m:
        verbs = set(re.findall(r'"([a-z]+)"', m.group(1)))
        check(verbs == card_read.BUILTIN_STEPS, "BUILTIN_STEPS is play.c's verbs (differ: %s)" % sorted(
            verbs ^ card_read.BUILTIN_STEPS))


def test_kinds():
    k1 = log_diff.kind_of("W", "xbirq", "fpcatch: pc 800fdc x/0 (fpscr c2000) #3 of 9 here")
    k2 = log_diff.kind_of("W", "xbirq", "fpcatch: pc 81a0d4 x/0 (fpscr e2000) #1 of 12 here")
    check(k1 == k2, "two fpcatch lines at other pcs are one kind: %r %r" % (k1, k2))
    k3 = log_diff.kind_of("I", "play", "auto: set t37_03_auto_01 at 49.0 s since boot")
    k4 = log_diff.kind_of("I", "play", "auto: set auto_02 at 12.5 s since boot")
    check(k3 == k4, "a set's run prefix is dropped: %r %r" % (k3, k4))
    check(log_diff.word_kind("12ms") == "#ms" and log_diff.word_kind("0x8000") == "#"
          and log_diff.word_kind("(3.5s,") == "(#s,", "numbers with units: %s %s %s" % (
              log_diff.word_kind("12ms"), log_diff.word_kind("0x8000"), log_diff.word_kind("(3.5s,")))
    check(log_diff.kind_of("W", "xbthread", "WLPS 1 2 3") == log_diff.PROFILE_KIND, "a profile's sample is its kind")
    check(not log_diff.is_warning(log_diff.PROFILE_KIND), "a profile's sample is not a warning")


def test_log_diff(tmp: Path):
    old, new, hist = tmp / "logs40", tmp / "logs41", tmp / "logs39"
    for d in (old, new, hist):
        d.mkdir()
    write_log(hist / "log-00.log", "t39_01", "script:play/a.txt", "[W][gx] seen long ago: 5 draws\n")
    write_log(old / "log-00.log", "t40_01", "script:play/a.txt",
              "[I][nv2a] draws 5\n" * 20 + "[W][gx] old warning 1\n")
    write_log(old / "log-01.log", "t40_02", "script:play/b.txt", "[I][nv2a] other\n")
    write_log(new / "log-00.log", "t41_01", "script:play/a.txt",
              "[I][nv2a] draws 7\n" * 100 + "[W][gx] seen long ago: 9 draws\n" + "[W][gx] brand new: 3 things\n")
    lines, summary = log_diff.compare(old, new, [tmp])
    text = "\n".join(lines)
    check(len(summary["pairs"]) == 1 and summary["pairs"][0]["old"].endswith("log-00.log"), "paired by play setting")
    check("brand new: # things" in text, "the new warning listed")
    p = summary["pairs"][0]
    check(p["never_seen"] == 1 and "brand new" in p["never_seen_kinds"][0],
          "only the warning no earlier card had is never seen: %r" % p.get("never_seen_kinds"))
    check("x5.00" in text, "the rate of 'draws' moved x5: %s" % [l for l in lines if "draws" in l][:2])
    check("old warning" in text, "the gone kind listed")
    check(summary["lone_old"] == ["logs40/log-01.log"], "the old card's unpaired run listed: %r" % summary["lone_old"])


def test_stage_script(tmp: Path):
    s = tmp / "card41_stage.sh"
    s.write_text("""#!/bin/bash
E=/media/sd; H=$E/xbox/halo; V=~/wii
N=$V/c41.dol; F=$V/fps41.dol
app() { local d=$E/apps/wl41_$1 dol=$2; mkdir -p $d; }
PROF='file=profile.txt:seconds 12;after 0;hz 250'
BTN="TAP HOME FOR A SET"
app 01 $N "FRAMES: one; $BTN" run=t41_01 play=script:play/s.txt
app 02 $F "FPS" run=fps41_02 play=script:play/f.txt switch=a,b "$PROF"  # a comment
""")
    card, apps = card_read.apps_from_stage_script(s)
    check(card == "41" and len(apps) == 2, "two apps of card 41: %r %r" % (card, apps))
    if len(apps) == 2:
        check(apps[0].app == "wl41_01" and apps[0].name == "FRAMES: one; TAP HOME FOR A SET", "app 1's name: %r" %
              apps[0].name)
        check(apps[1].dol == str(Path.home() / "wii/fps41.dol"), "app 2's DOL: %r" % apps[1].dol)
        check(apps[1].args == ["run=fps41_02", "play=script:play/f.txt", "switch=a,b",
                               "file=profile.txt:seconds 12;after 0;hz 250"], "app 2's args: %r" % apps[1].args)
        check(apps[1].switches == ["a", "b"] and apps[1].files == ["profile.txt"], "switches and files")


def test_runs(tmp: Path):
    d = tmp / "runs"
    d.mkdir()
    write_log(d / "log-00.log", "t41_01", "script:play/s.txt", "[I][x] fine\n")
    write_log(d / "log-01.log", "t41_03", "script:play/t.txt", "[E][xbcrash] GUEST CRASH: access\n", end=False)
    write_log(d / "log-02.log", "", "script:play/u.txt",
              "[I][play] test_input: script stopped at line 6 (screen x 600): timed out\n", end=False)
    write_log(d / "log-03.log", "", "script:play/f.txt", "[W][fps] run ended (process exit 0): median 13.7, least 0.0,"
              " most 33.3 (29 windows, 295 s)\n", end=False)
    write_log(d / "log-04.log", "", "script:play/f.txt", "[W][fps] run ended (process exit 0): median 6.4, least 1.5,"
              " most 10.0 frames a second (31 windows, 310 s); flips median 12.9, least 3.0, most 20.1\n", end=False)
    runs = [card_read.read_run(p) for p in sorted(d.glob("log-*.log"))]
    check(runs[3].end.startswith("process exit 0"), "a lean build's log ends at its frame rate's line: %r" % runs[3].end)
    check(runs[4].end.startswith("process exit 0") and runs[4].fps == "median 6.4 frames a second (flips 12.9)",
          "the frame rate's line since 2026-10-31: %r" % runs[4].fps)
    runs = runs[:3]
    check(runs[0].end.startswith("script finished, left") and
          runs[0].fps == "median 12.5 flips a second (old line: about twice the frames)", "a clean end: %r" % runs[0].end)
    check(runs[1].end == "CRASH" and runs[1].guards["crash"] == 1, "a crash: %r" % runs[1].end)
    check(runs[2].end == "SCRIPT STOPPED", "a stopped script: %r" % runs[2].end)
    check(runs[0].uptime_s == 60.0, "the uptime: %r" % runs[0].uptime_s)
    apps = [card_read.App("wl41_01", "01", "", ["run=t41_01", "play=script:play/s.txt"]),
            card_read.App("wl41_02", "02", "", ["run=fps41_02", "play=script:play/f.txt"]),
            card_read.App("wl41_03", "03", "", ["run=t41_03", "play=script:play/t.txt"]),
            card_read.App("wl41_04", "04", "", ["run=t41_04", "play=script:play/u.txt"])]
    lone = card_read.match_apps(runs, apps)
    check(runs[0].app is apps[0] and runs[1].app is apps[2], "matched by the run's name")
    check(runs[2].app is apps[3], "matched by the play setting when the log names no run")
    check([a.app for a in lone] == ["wl41_02"], "the app without a log: %r" % [a.app for a in lone])


def make_card(root: Path, title="halo"):
    t = root / "xbox" / title
    for p in ("maps", "play", "hdd/Z/checkpoints", "logs", "shots"):
        (t / p).mkdir(parents=True, exist_ok=True)
    (t / "default.xbe").write_bytes(b"x")
    (t / "maps/a10.map").write_bytes(b"x")
    (t / "hdd/Z/checkpoints/a10_9.bin").write_bytes(b"x")
    (t / "play/s.txt").write_text("# a script\nscreen main_menu 600\nload levels\\a10\\a10 normal\n"
                                  "do checkpoint a10_9\nrestored\nswitch noxf on\nobjective for 10 300\nquit\n")
    return t


def test_check(tmp: Path):
    root = tmp / "card"
    t = make_card(root)
    words = ["xbboot", "objective", "restored", "checkpoint", "switch", "noxf", "nomadeindex", "%s/profile.txt",
             "main_menu"]
    for nn, args, w in (("01", ["run=t41_01", "play=script:play/s.txt", "switch=nomadeindex",
                                "file=profile.txt:seconds 12;hz 250"], words),
                        ("02", ["run=fps41_02", "play=script:play/s.txt"], words),
                        ("03", ["out=sd:/gxconf/console.bin", "first=0"], ["gxconf"])):  # another console program
        d = root / "apps" / ("wl41_" + nn)
        d.mkdir(parents=True)
        fake_dol(d / "boot.dol", w)
        meta(d / "meta.xml", "Run 41 test " + nn, args)
    man = tmp / "m.json"
    ns = lambda **k: type("A", (), dict(dict(root=str(root), card="41", title="halo", title_dir=None, play=None,  # noqa
                                             hdd=None, maps=None, manifest=str(man)), **k))
    code, out = quiet(card_read.cmd_check, ns())
    check(code == 0, "a right card passes: %s" % out)
    check("wl41_03: not a title's DOL" in out, "another program's app is not judged as a title's: %s" % out)
    m = json.loads(man.read_text()) if man.exists() else {}
    check(m.get("card") == "41" and len(m.get("apps", [])) == 3 and m["apps"][0]["steps"] == 7 and
          len(m["apps"][0]["dol_sha256"]) == 64 and "play/s.txt" in m.get("staged", {}), "the manifest: %r" % m)
    # every kind of wrong
    (t / "play/bad.txt").write_text("frobnicate 3\ndo teleport x\nswitch nosuch on\nload levels\\b30\\b30\n"
                                    "do checkpoint gone\nrepeat 2\nwait 1\n")
    meta(root / "apps/wl41_02/meta.xml", "x", ["run=t41_01", "play=script:play/bad.txt", "switch=nomadeindx",
                                               "net=1.2.3.4:5"])
    (root / "apps/wl40_03").mkdir()
    code, out = quiet(card_read.cmd_check, ns(manifest=None))
    for want in ("'frobnicate' is not a step", "'teleport' is not a word", "switch 'nosuch'", "maps/b30.map",
                 "checkpoints/gone.bin", "repeat without its end", "does not end with quit", "switch 'nomadeindx'",
                 "'net=1.2.3.4:5' is not", "run=t41_01 again", "run=t41_01 is not <letters>41_02",
                 "an app of card 40"):
        check(want in out, "refused: %s\n%s" % (want, out))
    check(code == 1, "a wrong card is refused (exit 1)")


def test_output_names():
    check(card_read.output_run("t43_26_profile2.txt") == "t43_26" and card_read.output_run("profile2.txt") == "",
          "a profile's run from its name, none in the old name")
    check(card_read.output_run("t43_26_freeze1.txt") == "t43_26", "the freeze's profile")
    check(card_read.output_run("t43_26_textrace-4.txt") == "t43_26" and card_read.is_textrace("textrace-4.txt") and
          card_read.is_textrace("t43_26_textrace-4.txt") and not card_read.is_textrace("textrace.txt"),
          "a texture trace's, old and new")
    check(card_read.PROFILE_NAME_RE.match("profile.txt") is None, "profile.txt is the switch, not a dump")


def test_read_and_analyse(tmp: Path):
    card = tmp / "sd"
    t = make_card(card)
    d = card / "apps/wl41_01"
    d.mkdir(parents=True)
    fake_dol(d / "boot.dol", ["objective"])
    meta(d / "meta.xml", "Run 41 test 01", ["run=t41_01", "play=script:play/s.txt"])
    d2 = card / "apps/wl41_02"
    d2.mkdir(parents=True)
    fake_dol(d2 / "boot.dol", ["objective"])
    meta(d2 / "meta.xml", "Run 41 test 02", ["run=fps41_02", "play=script:play/f.txt"])
    (t / "play/bench.cap").write_bytes(b"c" * 1000)
    (card / "wl_card.json").write_text(json.dumps({"card": "41", "apps": [], "staged": {"play/bench.cap": 1000,
                                                                                        "play/s.txt": 99}}))
    write_log(t / "logs/log-00.log", "t41_01", "script:play/s.txt", "[W][gx] a warning: 3\n")
    (t / "play/t41_01_auto_01.cap").write_bytes(b"k" * 300)
    (t / "shots/a41_a.wlss").write_bytes(b"not a stream")
    (t / "textrace-3.txt").write_text("# textrace 3 wii\n")
    (t / "profile1.txt").write_text("nothing\n")
    # (now a run's outputs carry its run= name)
    (t / "t41_01_textrace-0.txt").write_text("# textrace 0 wii\n")
    (t / "t41_01_profile1.txt").write_text("nothing\n")
    (t / "t41_01_freeze1.txt").write_text("nothing\n")
    (t / "maps/a10.map").write_bytes(b"m")
    (t / "newkind").mkdir()
    (t / "newkind/x.bin").write_bytes(b"n")
    (card / "gxconf/logs").mkdir(parents=True)
    (card / "gxconf/console.bin").write_bytes(b"GXCF")
    (card / "gxconf/logs/log-00.log").write_text("[I][gxconf] done\n")
    prev = tmp / "logs40"
    prev.mkdir()
    write_log(prev / "log-00.log", "t40_01", "script:play/s.txt", "[I][gx] fine\n")
    out = tmp / "logs41"
    code, text = quiet(card_read.main, ["read", str(card), str(out), "--no-frames", "--no-compare", "--jobs", "2"])
    check((out / "log-00.log").exists() and (out / "play/t41_01_auto_01.cap").exists() and
          (out / "textrace/textrace-3.txt").exists() and (out / "profile1.txt").exists() and
          (out / "apps/wl41_01/meta.xml").exists() and (out / "wl_card.json").exists() and
          (out / "newkind/x.bin").exists() and (out / "shots/a41_a.wlss").exists() and
          (out / "gxconf/console.bin").exists() and (out / "gxconf/logs/log-00.log").exists(), "the copy's layout")
    check((out / "textrace/t41_01_textrace-0.txt").exists() and (out / "t41_01_profile1.txt").exists() and
          (out / "t41_01_freeze1.txt").exists(), "a run's named outputs copied as the old names are")
    check(not (out / "play/bench.cap").exists(), "a staged capture is left on the card")
    check((out / "play/s.txt").exists(), "the scripts are copied")
    check(not (out / "maps").exists() and not (out / "hdd").exists() and not (out / "default.xbe").exists(),
          "no game data copied")
    copied = (out / "copied.txt").read_text()
    check(card_read.sha256_file(t / "logs/log-00.log") in copied and "apps/wl41_01/boot.dol  -" in copied,
          "copied.txt holds the log's hash and the DOL's")
    check("does not know: newkind/" in text, "an unknown folder is said")
    rep = (out / "read/report.txt").read_text() if (out / "read/report.txt").exists() else ""
    check("NO LOG for wl41_02" in rep, "the app without a log is said:\n" + rep)
    check("against logs40" in rep, "log_diff against the card before by number")
    check(re.search(r"frame_faults\s+a41_a.wlss\s+skipped", rep) is not None, "frame_faults skipped (--no-frames)")
    check(re.search(r"card_report\s+log-00.log\s+skipped\s+no ELF", rep) is not None, "card_report needs an ELF")
    for name in ("profile1.txt", "t41_01_profile1.txt", "t41_01_freeze1.txt"):
        check(re.search(r"wl_profile\s+%s\s+skipped" % re.escape(name), rep) is not None,
              "wl_profile reads %s (old and new names):\n%s" % (name, rep))
    check(code == 1, "an app without a log makes exit 1")
    code, _ = quiet(card_read.main, ["read", str(card), str(out)])
    check(code == 2, "a read into a folder with logs is refused")
    for p in (t / "logs/log-00.log", t / "play/s.txt"):
        check(p.exists(), "the card is left as it was: %s" % p)


def main():
    with tempfile.TemporaryDirectory() as tmpd:
        tmp = Path(tmpd)
        test_builtin_steps()
        test_kinds()
        test_output_names()
        for i, fn in enumerate((test_log_diff, test_stage_script, test_runs, test_check, test_read_and_analyse)):
            sub = tmp / str(i)
            sub.mkdir()
            fn(sub)
    print("test_card_read: %s" % ("ok" if failures == 0 else "%d failures" % failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
