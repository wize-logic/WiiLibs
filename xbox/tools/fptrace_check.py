#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The console's floating point checked against the host's (xbox/gpu/nv2a_fptrace.h, xbox/runtime/fpselftest.h).

    fptrace_check.py build --tree WIILIBS --build HOSTBUILD --out DIR
                           (--natives VSH_NATIVES_C | --title TITLE_DIR) [--plain]
        The checker (xbox/tools/xbox_fptrace_check.c) linked with the title's vertex programs as the Wii runs
        them: the generated C (the Wii build's vsh_natives.c, or made here by xbox_vsh_codegen from the
        title's hdd/vsh_programs.inc and vsh_forms.txt) with its paired singles and fused forms emulated by
        xbox/tests/gpu/vsh_ps_emulate.py: DIR/fptrace_check_ps. --plain: also DIR/fptrace_check_plain, the
        plain C (the interpreter's bits). Nothing of the title is written outside DIR.

    fptrace_check.py check --checker BIN [--lines N] TRACE...
        TRACE: parts (fptrace-NN-PPP.bin) or folders of them; each run (NN) checked as one stream, its parts in
        order. Prints the checker's table for each run and a total: every component the console made against
        the host's, the same bits or how far apart.

    fptrace_check.py selftest-table > xbox/runtime/fpselftest_cases.inc
        The on-console FP self-test's cases and their expected bits, computed here in exact arithmetic.

    fptrace_check.py log LOG...
        The self-test's lines of a console log ("fpself"): its verdicts, and every case that differed checked
        again against the expectations computed here (and the other models: one rounding or two, NI's
        flush, the emulator's estimates).
"""
import argparse
import glob
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode != 0:
        sys.stderr.write("failed: %s\n%s%s" % (" ".join(cmd), r.stdout[-2000:], r.stderr[-2000:]))
        sys.exit(2)
    return r


def cmd_build(a):
    tree, build, out = os.path.abspath(a.tree), os.path.abspath(a.build), os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    natives = a.natives
    if natives is None:
        if a.title is None:
            sys.exit("build: --natives or --title")
        codegen = os.path.join(build, "xbox/tools/xbox_vsh_codegen")
        programs = os.path.join(a.title, "hdd/vsh_programs.inc")
        forms = os.path.join(a.title, "vsh_forms.txt")
        natives = os.path.join(out, "vsh_natives.c")
        cmd = [codegen]
        if os.path.exists(forms):
            cmd += ["--fused", forms]
        run(cmd + ["--accessor", "wl_xb_title_vsh_natives", programs, natives, "wl_xb_vsh_natives"])
    emulated = os.path.join(out, "vsh_emulated.c")
    run([sys.executable, os.path.join(tree, "xbox/tests/gpu/vsh_ps_emulate.py"), natives, emulated])
    libs = [os.path.join(build, p) for p in ("xbox/gpu/libwl_xbox.a", "wl/gfx/libwl_gfx.a", "wl/platform/libwl_platform.a",
                                             "wl/codec/libwl_codec.a", "wl/base/libwl_base.a")]
    flags = ["-I" + tree, "-std=c11", "-O2", "-w", "-ffp-contract=off"]
    checker = os.path.join(tree, "xbox/tools/xbox_fptrace_check.c")
    made = []
    for name, source in (("ps", emulated), ("plain", natives)):
        if name == "plain" and not a.plain:
            continue
        exe = os.path.join(out, "fptrace_check_" + name)
        run(["cc"] + flags + [checker, source, "-o", exe] + libs + ["-lm", "-lpthread"])
        made.append(exe)
    print("\n".join(made))


def runs_of(paths):
    """{run: [parts in order]} from part files and folders"""
    files = []
    for p in paths:
        files += sorted(glob.glob(os.path.join(p, "fptrace-*.bin"))) if os.path.isdir(p) else [p]
    by_run = {}
    for f in files:
        m = re.search(r"fptrace-(\d+)-(\d+)\.bin$", f)
        key = (os.path.dirname(f), m.group(1)) if m else (f, "")
        by_run.setdefault(key, []).append((int(m.group(2)) if m else 0, f))
    return {k: [f for _, f in sorted(v)] for k, v in sorted(by_run.items())}


def cmd_check(a):
    worst = 0
    for (folder, number), parts in runs_of(a.traces).items():
        print("== run %s in %s: %d parts" % (number or "?", folder, len(parts)))
        r = subprocess.run([a.checker, "--lines", str(a.lines)] + parts, capture_output=True, text=True)
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr)
        worst = max(worst, r.returncode)
    return worst


def cmd_table(a):
    import fpselftest_model
    sys.stdout.write(fpselftest_model.table())
    return 0


def cmd_log(a):
    import fpselftest_model
    bad = 0
    for path in a.logs:
        with open(path, errors="replace") as f:
            bad += fpselftest_model.read_log(f, path)
    return 1 if bad else 0


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build")
    b.add_argument("--tree", required=True)
    b.add_argument("--build", required=True)
    b.add_argument("--out", required=True)
    b.add_argument("--natives")
    b.add_argument("--title")
    b.add_argument("--plain", action="store_true")
    c = sub.add_parser("check")
    c.add_argument("--checker", required=True)
    c.add_argument("--lines", type=int, default=64)
    c.add_argument("traces", nargs="+")
    sub.add_parser("selftest-table")
    lg = sub.add_parser("log")
    lg.add_argument("logs", nargs="+")
    a = p.parse_args()
    return {"build": cmd_build, "check": cmd_check, "selftest-table": cmd_table, "log": cmd_log}[a.cmd](a) or 0


if __name__ == "__main__":
    sys.exit(main())
