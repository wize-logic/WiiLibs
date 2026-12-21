#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""check_separation.py against synthetic archives: kept-apart libraries pass, and each rule's break is named.

    test_check_separation.py CC AR NM
"""
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import check_separation  # noqa: E402

CC, AR, NM = sys.argv[1:4] if len(sys.argv) >= 4 else ("cc", "ar", "nm")


def lib(d, name, members):
    """an archive of objects compiled from {object name: C source}"""
    objs = []
    for obj, src in members.items():
        c = d / (obj + ".c")
        c.write_text(src)
        o = d / (obj + ".c.o")
        subprocess.run([CC, "-c", "-O0", "-o", str(o), str(c)], check=True)
        objs.append(str(o))
    a = d / name
    subprocess.run([AR, "rcs", str(a)] + objs, check=True)
    return str(a)


def run(d, replacement_src, xbox_extra="", runtime_src="void boot(void) {}\n"):
    xbox = lib(d, "libwl_xbox.a", {
        "psh": "int wl_xbox_psh_translate(int x) { return x; }\n",
        "nv2a_kelvin": "int wl_nv2a_kelvin_push(int x) { return x; }\n" + xbox_extra,
    })
    gx = lib(d, "libwl_xbox_gx.a", {"nv2a_gx": "int wl_nv2a_gx_draw(int x) { return x; }\n"})
    rep = lib(d, "libwl_xbox_d3d8.a", {"device": replacement_src})
    rt = lib(d, "libwl_xboxrt_boot.a", {"boot": runtime_src})
    return check_separation.main(["--nm", NM, "--converters", xbox, "--model-gx", gx,
                                  "--replacement", rep, "--runtime", rt])


def main():
    fails = 0

    def expect(what, got, want):
        nonlocal fails
        ok = got == want
        fails += not ok
        print(f"{'ok' if ok else 'FAIL'}: {what} (exit {got}, want {want})")

    ok_device = ("int wl_xbox_psh_translate(int);\n"
                 "int wl_d3d8_draw(int x) { return wl_xbox_psh_translate(x); }\n")
    hook = ("int wl_d3d8_guest_enable(int) __attribute__((weak));\n"
            "int boot(void) { return wl_d3d8_guest_enable ? wl_d3d8_guest_enable(1) : 0; }\n")
    with tempfile.TemporaryDirectory() as t:
        expect("apart: the converters used, the boot hook weak", run(Path(t), ok_device, runtime_src=hook), 0)
    with tempfile.TemporaryDirectory() as t:
        expect("1: the replacement calls the NV2A model",
               run(Path(t), "int wl_nv2a_kelvin_push(int);\nint wl_d3d8_draw(int x) { return wl_nv2a_kelvin_push(x); }\n"), 1)
    with tempfile.TemporaryDirectory() as t:
        expect("1: the replacement calls the NV2A's GX backend",
               run(Path(t), "int wl_nv2a_gx_draw(int);\nint wl_d3d8_draw(int x) { return wl_nv2a_gx_draw(x); }\n"), 1)
    with tempfile.TemporaryDirectory() as t:
        expect("2: the translation path calls the replacement",
               run(Path(t), ok_device, xbox_extra="int wl_d3d8_draw(int);\nint wl_nv2a_flush(void) { return wl_d3d8_draw(0); }\n"), 1)
    with tempfile.TemporaryDirectory() as t:
        expect("3: the runtime calls the replacement strongly",
               run(Path(t), ok_device, runtime_src="int wl_d3d8_draw(int);\nint boot(void) { return wl_d3d8_draw(1); }\n"), 1)
    with tempfile.TemporaryDirectory() as t:
        expect("3: a weak reference that is not the boot hook",
               run(Path(t), ok_device, runtime_src="int wl_d3d8_draw(int) __attribute__((weak));\n"
                                                  "int boot(void) { return wl_d3d8_draw ? wl_d3d8_draw(1) : 0; }\n"), 1)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
