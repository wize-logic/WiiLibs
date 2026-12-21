#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Runs a host program (a recompiled title's level run) and ends it when it can no longer get anywhere.

The host's version of dolphin_run.py's --fail and --idle. The program's output goes to --log (or to
stdout). The run ends:
- --fail-grace seconds after a line that matches --fail (by default the runtime's crash, stall and
  freeze reports and a stopped play script; the grace lets the freeze watch's report reach the log);
- when the number --progress captures (by default the play harness's `tick N`) has shown no value
  it had not shown before for --stall seconds: a hang, or a script that no longer moves the game.
  A new value is progress even when it is smaller: the next level's ticks start again near 0 (until
  2026-10-18 only growth counted, and a run that went on into the next level ended as stalled);
- after --limit seconds in all.

Ending is SIGINT to the program's process group, then SIGKILL 10 s later. The last line, in the log
and on stderr, says why the run ended. The exit status is the program's own when it ended itself, 3
after a --fail line, 4 for no progress and 5 at the limit.

--console runs the console's game: the variables in CONSOLE below (the deterministic clock, the Wii's
memory, the Wii's cadence: xbox/README.md, "Comparing a host run with the console") are set for the
program unless the environment already sets them, and the log's first line names them.

usage: host_run.py [--log FILE] [--fail RE] [--progress RE] [--stall S] [--limit S] [--console] -- program args...
"""

import argparse
import os
import re
import signal
import subprocess
import sys
import threading
import time

FAIL = r"freeze: no new frame|stall: no scheduling|GUEST CRASH|script stopped at line|\*\*\* CRASH"
PROGRESS = r"\btick (\d+)"
EXIT_FAIL, EXIT_STALL, EXIT_LIMIT = 3, 4, 5
# what makes a host run the console's game: the virtual clock (two runs the same), the Wii's memory
# (MEM1 + MEM2 less the runtime's: 33 MB of guest frames, a 12 MB heap), and the console's cadence (each
# frame 4 vertical blanks: Halo's 2 ticks a frame, as on the Wii under 15 fps; play.h "cadence")
CONSOLE = {"WL_XB_DETERMINISTIC": "1", "WL_XB_FRAME_MB": "33", "WL_XB_HEAP_MB": "12", "WL_XB_WII_CADENCE": "1"}


class Watch:
    """what the program's lines say so far: the first --fail line's time, and the progress numbers seen
    (a value repeated, or one seen before, is no progress)"""

    def __init__(self, fail: str, progress: str, started: float):
        self.fail = re.compile(fail) if fail else None
        self.progress = re.compile(progress) if progress else None
        self.failed_at = None
        self.fail_line = ""
        self.seen = set()
        self.last = None
        self.moved_at = started
        self.lock = threading.Lock()

    def line(self, text: str, now: float) -> None:
        with self.lock:
            if self.fail is not None and self.failed_at is None and self.fail.search(text):
                self.failed_at = now
                self.fail_line = text.strip()
            if self.progress is not None:
                for match in self.progress.finditer(text):
                    value = int(match.group(1))
                    self.last = value
                    if value not in self.seen:
                        self.seen.add(value)
                        self.moved_at = now

    def verdict(self, now: float, started: float, grace: float, stall: float, limit: float):
        """(exit status, reason) once the run should end, else None"""
        with self.lock:
            if self.failed_at is not None and now - self.failed_at >= grace:
                return EXIT_FAIL, f"failed: {self.fail_line}"
            if self.progress is not None and stall > 0 and now - self.moved_at >= stall:
                return EXIT_STALL, f"no progress for {int(now - self.moved_at)} s (last {self.last})"
            if limit > 0 and now - started >= limit:
                return EXIT_LIMIT, f"limit of {int(limit)} s reached (progress {self.last})"
        return None


def stop(process: subprocess.Popen) -> None:
    for sig, wait in ((signal.SIGINT, 10.0), (signal.SIGKILL, 5.0)):
        try:
            os.killpg(process.pid, sig)
        except ProcessLookupError:
            return
        try:
            process.wait(wait)
            return
        except subprocess.TimeoutExpired:
            continue


def run(command: list, out, fail: str, grace: float, progress: str, stall: float, limit: float,
        env: dict | None = None) -> int:
    started = time.monotonic()
    watch = Watch(fail, progress, started)
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               start_new_session=True, text=True, errors="replace", env=env)

    def pump():
        for text in process.stdout:
            out.write(text)
            out.flush()
            watch.line(text, time.monotonic())

    reader = threading.Thread(target=pump, daemon=True)
    reader.start()
    status, reason = None, ""
    while process.poll() is None:
        ended = watch.verdict(time.monotonic(), started, grace, stall, limit)
        if ended is not None:
            status, reason = ended
            stop(process)
            break
        time.sleep(0.5)
    reader.join(5.0)
    if status is None:
        status = process.wait()
        reason = f"exit {status}"
    note = f"host_run: {reason} after {int(time.monotonic() - started)} s\n"
    out.write(note)
    out.flush()
    if out is not sys.stdout:
        sys.stderr.write(note)
    return status


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--log", help="the program's output goes here (default: stdout)")
    parser.add_argument("--fail", default=FAIL, help="a line matching this ends the run, failed ('' for none)")
    parser.add_argument("--fail-grace", type=float, default=15.0,
                        help="seconds the run goes on after a --fail line (default 15)")
    parser.add_argument("--progress", default=PROGRESS,
                        help="a regular expression whose group 1 is a number that takes new values while the "
                             "run gets somewhere (default: the play harness's 'tick N'; '' for none)")
    parser.add_argument("--stall", type=float, default=300.0,
                        help="end the run when the progress number has shown no new value for this many seconds "
                             "(default 300; 0 never)")
    parser.add_argument("--limit", type=float, default=2700.0,
                        help="the longest a run lasts in seconds (default 2700, 45 min; 0 none)")
    parser.add_argument("--console", action="store_true",
                        help="the console's game: " + " ".join(f"{k}={v}" for k, v in CONSOLE.items()) +
                             " unless the environment sets them")
    parser.add_argument("command", nargs=argparse.REMAINDER, help="-- the program and its arguments")
    args = parser.parse_args(argv)
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        parser.error("no program given")
    env = None
    head = ""
    if args.console:
        env = dict(os.environ)
        for key, value in CONSOLE.items():
            env.setdefault(key, value)
        head = "host_run: the console's game: " + " ".join(f"{k}={env[k]}" for k in CONSOLE) + "\n"
    out = open(args.log, "w", encoding="utf-8") if args.log else sys.stdout
    try:
        out.write(head)
        return run(command, out, args.fail, args.fail_grace, args.progress, args.stall, args.limit, env)
    finally:
        if out is not sys.stdout:
            out.close()


if __name__ == "__main__":
    sys.exit(main())
