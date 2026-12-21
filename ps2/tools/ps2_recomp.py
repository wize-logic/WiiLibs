#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Recompiles a PS2 title with WiiLibs' build of ps2-web-recomp: upstream's scripts/port.sh, headless.

A title folder (outside the repository, e.g. ~/ps2-titles/<name>) holds the disc as `disc.iso` (a link
to the image, read in place, never copied) and optionally `disc/` (files already extracted from it:
SYSTEM.CNF, the boot program), `entries.txt` (extra entry points to keep) and `*.pnach` files given
with --pnach. Everything this tool writes goes under --out:

    build/          WiiLibs configured for the title (Release): ps2_eerecomp, ps2_vurecomp, ps2run
    disc/           SYSTEM.CNF and the boot program when the title folder has no disc/ copy
    generated/      eerecomp's C++ (unit_*.cpp, table.cpp, units.hpp) and vurecomp's VU1 programs
    entries.txt     entry points: the title's, then those the exploring runs found
    modules/, overlays/, vu1/, shots/, explore.log, misses.txt, explore.ps2, explore_ram.bin

The steps are port.sh's: read SYSTEM.CNF's BOOT2 program, translate it (with the disc's SNR2 modules and
the code windows the game rewrites), run it headless to find code the static pass missed (adding those
entry points and the windows' images, then translating again, up to --rounds), compile the VU1
programs the runs recorded, and build the runner. Every exploring run records the VU1 programs it meets
uncompiled (PS2_VU_RECORD: each as its 16 KB micro memory, into vu1/, kept across runs); ps2_vurecomp turns
them into generated/vu1_*.cpp, which the title's build compiles (cmake/Ps2Title.cmake, WL_PS2_VU_FLAGS). The
runtime runs a recorded program's C++ and interprets the rest (PS2_VU_INTERPRET=1 on the host, the switch
file `vuinterp` on the Wii: all interpreted), so the presses should reach every scene whose VU1 programs
matter (menus, a fight). --vu-only does that step alone for a generated/ already translated: one recording
run of the presses, then ps2_vurecomp and the build. upstream's scripts (disc.py, windows.py, pnach.py,
gt4_core.py) run from the patched copy in the build tree. No browser build.

    ps2_recomp.py ~/ps2-titles/<name> --out <out> [--frames 3600] [--rounds 8]
                  [--no-explore | --vu-only] [--press F:BUTTON]... [--presses FILE]
                  [--pnach FILE]... [--pnach-section S]
                  [--cxx clang++] [--timeout 1800]

Then: <out>/build/ps2/ps2run <elf> --disc <title>/disc.iso --frames N --frames-dir <dir> --frame-every K.
Exit status: 0 done, 1 a step failed, 2 bad usage.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
WL_ROOT = HERE.parents[1]


class Failure(Exception):
    pass


def log(msg: str) -> None:
    print(msg, flush=True)


def run(cmd: list, *, capture=False, env=None, cwd=None, timeout=None, out_file: Path | None = None,
        check=True) -> subprocess.CompletedProcess:
    cmd = [str(c) for c in cmd]
    if out_file:
        with open(out_file, "wb") as f:
            r = subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, env=env, cwd=cwd, timeout=timeout)
    else:
        r = subprocess.run(cmd, capture_output=capture, text=capture, env=env, cwd=cwd, timeout=timeout)
    if check and r.returncode != 0:
        detail = ""
        if capture:
            detail = "\n" + "\n".join((r.stdout + r.stderr).strip().splitlines()[-30:])
        elif out_file:
            detail = "\n" + "\n".join(out_file.read_text(errors="replace").splitlines()[-30:])
        raise Failure(f"{' '.join(cmd[:3])} ... failed ({r.returncode}){detail}")
    return r


class Port:
    def __init__(self, args):
        self.args = args
        self.title = Path(args.title).expanduser().resolve()
        self.out = Path(args.out).expanduser().resolve()
        self.build = self.out / "build"
        self.gen = self.out / "generated"
        self.iso = self.title / "disc.iso"
        self.wl = Path(args.wl_root).resolve()
        if not self.iso.exists():
            raise Failure(f"{self.iso} does not exist (link the disc image there)")
        self.out.mkdir(parents=True, exist_ok=True)
        for d in ("generated", "vu1", "shots"):
            (self.out / d).mkdir(exist_ok=True)
        self.scripts = self.build / "ps2" / "recomp-src" / "scripts"
        self.tools = self.build / "ps2"

    # ------------------------------------------------------------------ build
    def configure(self, generated: bool) -> None:
        cmd = ["cmake", "-S", self.wl, "-B", self.build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
               "-DWL_BUILD_TESTS=OFF", "-DWL_XBOX=OFF",
               f"-DWL_PS2_GENERATED={self.gen if generated else ''}"]
        if self.args.cxx:
            cmd.append(f"-DCMAKE_CXX_COMPILER={self.args.cxx}")
        run(cmd, out_file=self.out / "configure.log")

    def ninja(self, *targets: str) -> None:
        run(["cmake", "--build", self.build, "--target", *targets], out_file=self.out / "build.log")

    def py(self, script: str, *a, capture=True, check=True) -> subprocess.CompletedProcess:
        return run([sys.executable, "-I", self.scripts / script, *a], capture=capture, check=check)

    # ------------------------------------------------------------------ steps
    def disc(self) -> Path:
        log("== [1/6] disc")
        src = self.title / "disc"
        dst = self.out / "disc"
        dst.mkdir(exist_ok=True)
        cnf = src / "SYSTEM.CNF"
        if not cnf.is_file():
            self.py("disc.py", "extract", self.iso, dst, "SYSTEM.CNF")
            cnf = dst / "SYSTEM.CNF"
        m = re.search(r"^BOOT2\s*=\s*(.+?)\s*$", cnf.read_text(errors="replace"), re.M)
        if not m:
            raise Failure("SYSTEM.CNF names no BOOT2 program")
        boot = m.group(1)
        program = boot.split("\\", 1)[-1].split(";", 1)[0]
        if not program:
            raise Failure("SYSTEM.CNF names no BOOT2 program")
        elf = src / program
        if not elf.is_file():
            self.py("disc.py", "extract", self.iso, dst, program)
            elf = dst / program
        log(f"boots {boot}")
        crc = self.py("pnach.py", "crc", elf).stdout.strip()
        log(f"PCSX2 patch files for it end in _{crc}.pnach")
        return elf

    def executable(self, elf: Path) -> tuple[Path, list, list]:
        log("== [2/6] executable")
        core = self.title / "core.elf"
        listing = self.py("disc.py", "list", self.iso).stdout
        if core.is_file():
            elf = core
        elif any(l.split()[3:4] == ["CORE.GT4"] for l in listing.splitlines()):
            self.py("disc.py", "extract", self.iso, self.out / "disc", "CORE.GT4")
            core = self.out / "core.elf"
            self.py("gt4_core.py", self.out / "disc" / "CORE.GT4", core)
            elf = core
        patched = self.out / "patched"
        if patched.exists():
            shutil.rmtree(patched)
        patches_txt = self.out / "patches.txt"
        if patches_txt.exists():
            patches_txt.unlink()
        if self.args.pnach:
            patched.mkdir()
            pn = [str(Path(p).resolve()) for p in self.args.pnach]
            if self.args.pnach_section:
                pn = ["--section", self.args.pnach_section] + pn
            self.py("pnach.py", "apply", elf, patched / elf.name, patches_txt, *pn, capture=False)
            elf = patched / elf.name
        log(str(elf))
        modules = []
        data = elf.read_bytes()
        if b"SNR2" in data or b"xff2" in data:
            self.py("disc.py", "modules", self.iso, self.out / "modules")
            modules = ["--modules", self.out / "modules"]
        overlays = []
        r = self.py("windows.py", "list", elf, check=False)
        windows = r.stdout.strip() if r.returncode == 0 else ""
        if windows:
            (self.out / "overlays").mkdir(exist_ok=True)
            overlays = ["--overlays", self.out / "overlays"]
            log("code windows the game rewrites: " + " ".join(windows.split("\n")))
        return elf, modules, overlays

    def translate(self, elf: Path, modules: list, overlays: list) -> str:
        r = run([self.tools / "ps2_eerecomp", elf, "--entries", self.out / "entries.txt", *modules, *overlays,
                 "--out", self.gen], capture=True)
        last = (r.stdout.strip().splitlines() or [""])[-1]
        log(last)
        return last

    def explore(self, elf: Path, modules: list, overlays: list) -> None:
        log("== [4/6] exploring")
        if self.args.no_explore:
            log("skipped")
            return
        presses = self.presses()
        entries = self.out / "entries.txt"
        for rnd in range(1, self.args.rounds + 1):
            self.build_runner()
            misses = self.out / "misses.txt"
            dump = self.out / "explore_ram.bin"
            for f in (misses, self.out / "explore.ps2", dump):
                if f.exists():
                    f.unlink()
            env = self.record_env(PS2_DUMP=str(dump), PS2_GPU_LOW_POWER="1")
            cmd = [self.tools / "ps2run", elf, "--disc", self.iso, "--misses", misses,
                   "--memcard", self.out / "explore.ps2", "--frames", str(self.args.frames), *presses,
                   "--frames-dir", self.out / "shots", "--frame-every", "300"]
            try:
                run(cmd, env=env, out_file=self.out / "explore.log", timeout=self.args.timeout, check=False)
                timed_out = False
            except subprocess.TimeoutExpired:
                timed_out = True
            captured = 0
            if overlays and dump.exists():
                r = self.py("windows.py", "capture", elf, dump, self.out / "overlays", misses, check=False)
                captured = sum(1 for l in r.stdout.splitlines() if l.startswith("captured"))
            text = (self.out / "explore.log").read_text(errors="replace")
            m = re.search(r"^\[ee\] halted: (.*)$", text, re.M)
            reason = "timed out" if timed_out else (m.group(1) if m else "ran to the end")
            added = add_entries(entries, misses)
            log(f"round {rnd}: {reason}, {added} new entry points, {captured} new window images")
            if not added and not captured:
                break
            self.translate(elf, modules, overlays)
        log(f"frames of the last run are in {self.out / 'shots'}, its log in {self.out / 'explore.log'}")

    def presses(self) -> list:
        """--press, then --presses' file (F:BUTTON words, # comments), else the title folder's presses.txt,
        else start at 300 and cross every 300 frames"""
        words = list(self.args.press or [])
        files = [Path(self.args.presses).expanduser()] if self.args.presses else []
        if not words and not files and (self.title / "presses.txt").is_file():
            files = [self.title / "presses.txt"]
        for f in files:
            for line in f.read_text().splitlines():
                words += line.split("#", 1)[0].split()
        presses = []
        for w in words:
            presses += ["--press", w]
        if not presses:
            presses = ["--press", "300:start"]
            for f in range(600, self.args.frames, 300):
                presses += ["--press", f"{f}:cross"]
        return presses

    def record_env(self, **extra) -> dict:
        """a run that records the VU1 programs it interprets"""
        env = dict(os.environ, PS2_VU_RECORD=str(self.out / "vu1"), **extra)
        env.pop("PS2_VU_INTERPRET", None)
        return env

    def record_vu(self, elf: Path) -> None:
        """--vu-only: one run of the presses with the runner as it is, recording its VU1 programs"""
        log("== [4/6] recording VU1 programs (no exploring)")
        self.build_runner()
        card = self.out / "vu_record.ps2"
        if card.exists():
            card.unlink()
        before = len(list((self.out / "vu1").glob("*.bin")))
        cmd = [self.tools / "ps2run", elf, "--disc", self.iso, "--memcard", card,
               "--frames", str(self.args.frames), *self.presses(),
               "--frames-dir", self.out / "shots", "--frame-every", "300"]
        try:
            run(cmd, env=self.record_env(), out_file=self.out / "vu_record.log", timeout=self.args.timeout,
                check=False)
        except subprocess.TimeoutExpired:
            log("the recording run timed out; the programs met so far are kept")
        after = len(list((self.out / "vu1").glob("*.bin")))
        log(f"{after - before} new VU1 programs recorded ({after} in all), its log in {self.out / 'vu_record.log'}")

    def vu(self) -> None:
        log("== [5/6] vector unit programs")
        if any((self.out / "vu1").glob("*.bin")):
            r = run([self.tools / "ps2_vurecomp", self.out / "vu1", self.gen], capture=True)
            log((r.stdout.strip().splitlines() or [""])[-1])
        else:
            log("none recorded, the runner interprets them")

    def build_runner(self) -> None:
        self.configure(generated=True)
        self.ninja("ps2run")

    def go(self) -> int:
        self.configure(generated=False)
        self.ninja("ps2_eerecomp", "ps2_vurecomp")
        elf = self.disc()
        elf, modules, overlays = self.executable(elf)
        log("== [3/6] machine code to C++")
        entries = self.out / "entries.txt"
        if not entries.exists():
            seed = self.title / "entries.txt"
            entries.write_text(seed.read_text() if seed.is_file() else "")
        if self.args.vu_only:
            if not any(self.gen.glob("*unit_*.cpp")):
                raise Failure(f"--vu-only needs a translated {self.gen} (copy the title's generated/ there)")
            log("translated already (--vu-only)")
            self.record_vu(elf)
        else:
            self.translate(elf, modules, overlays)
            self.explore(elf, modules, overlays)
        self.vu()
        log("== [6/6] build")
        self.build_runner()
        play = f"{self.tools / 'ps2run'} {elf} --disc {self.iso}"
        if (self.out / "patches.txt").exists():
            play += f" --patches {self.out / 'patches.txt'}"
        log(f"Run it headless:  {play} --frames 600 --frames-dir <dir> --frame-every 60")
        return 0


def token(t: str) -> str:
    name, _, at = t.rpartition(":")
    return (name + ":" if name else "") + "%x" % int(at, 16)


def add_entries(entries: Path, misses: Path) -> int:
    """Append the misses not yet in entries (port.sh's inline step); returns how many."""
    known = {token(t) for t in entries.read_text().split()} if entries.exists() else set()
    found = [token(t) for t in misses.read_text().split()] if misses.exists() else []
    new = sorted({t for t in found if t not in known})
    with open(entries, "a") as out:
        for t in new:
            out.write(t + "\n")
    return len(new)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog="\n".join(__doc__.splitlines()[1:]))
    ap.add_argument("title", help="the title folder (disc.iso, optional disc/ and entries.txt)")
    ap.add_argument("--out", required=True, help="where everything is written (a scratch folder)")
    ap.add_argument("--wl-root", default=str(WL_ROOT), help="WiiLibs working tree")
    ap.add_argument("--frames", type=int, default=3600, help="frames per exploring run (default 3600)")
    ap.add_argument("--rounds", type=int, default=8, help="exploring runs at most (default 8)")
    ap.add_argument("--no-explore", action="store_true", help="translate and build without running the game")
    ap.add_argument("--press", action="append", help="F:BUTTON input for the exploring runs, repeatable")
    ap.add_argument("--presses", help="a file of F:BUTTON inputs (blank-separated, # comments); default: the "
                    "title folder's presses.txt when no --press is given")
    ap.add_argument("--vu-only", action="store_true", help="generated/ is translated already: record the VU1 "
                    "programs over one run of the presses, compile them and build")
    ap.add_argument("--pnach", action="append", help="a PCSX2 patch file, repeatable")
    ap.add_argument("--pnach-section", help="also apply the patches under [S] in those files")
    ap.add_argument("--cxx", help="the C++ compiler (default: CMake's choice)")
    ap.add_argument("--timeout", type=int, default=1800, help="seconds an exploring run may take (default 1800)")
    args = ap.parse_args(argv)
    if args.vu_only and args.no_explore:
        ap.error("--vu-only and --no-explore exclude each other")
    try:
        return Port(args).go()
    except Failure as e:
        print(f"ps2_recomp: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
