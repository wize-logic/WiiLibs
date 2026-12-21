#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The console's GX pixel pipeline against the host's software GX, slot by slot (xbox/tests/gpu/gxconf_tev.h).

    gxconf_tev_compare.py CONSOLE.bin HOST.bin LABELS.txt [--case NAME ...] [--show N] [--depth N] [--png DIR]
                          [--csv FILE]

CONSOLE.bin is wl_gxconf_tev.dol's file (sd:/gxconf/tev.bin), HOST.bin and LABELS.txt test_xbox_gxconf_tev's
prediction and the slots' labels (gxconf_tev.bin, gxconf_tev_labels.txt in its build folder). The pixel pipeline's
numbers are exact, so is the comparison: a pixel differs when any of its four channels does (the alpha as the
case's peeks read it) or its depth by more than --depth (default 0). For each case the slots that differ, each with
its label (what it draws), how many of its pixels differ and the first --show (default 4) of them: the slot's
column x (the swept input, 0..255) and line (and the texel row it read: the line's value), the console's and the
host's colour and depth. --csv FILE writes every differing pixel (case, slot, x, line, row value, console rgba and
z, host rgba and z) for fitting a rule; --png DIR a picture of each differing case (gxconf_compare.py's four
panels). Exit 0 when every slot is the same, 1 when one differs, 2 on a bad file.

--selftest PREDICTION LABELS: the tool's own check (ctest): the prediction against itself is the same, and one
planted change is found in its slot alone.
"""
import argparse
import copy
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gxconf_compare  # noqa: E402


class Slot:
    def __init__(self, case, index, x, y, w, h, rows, what):
        self.case, self.index, self.x, self.y, self.w, self.h = case, index, x, y, w, h
        self.rows, self.what = rows, what


def read_labels(path):
    """{case: [Slot]}"""
    slots = {}
    with open(path, encoding="ascii", errors="replace") as f:
        for line in f:
            line = line.rstrip("\n")
            if " | " not in line:
                continue
            head, what = line.split(" | ", 1)
            parts = head.split()
            if len(parts) != 7:
                continue
            case, index, x, y, w, h, rows = parts
            values = [] if rows == "-" else [int(v) for v in rows.split(",")]
            slots.setdefault(case, []).append(Slot(case, int(index), int(x), int(y), int(w), int(h), values, what))
    return slots


def slot_of(slots, px, py):
    for s in slots:
        if s.x <= px < s.x + s.w and s.y <= py < s.y + s.h:
            return s
    return None


def compare(con, host, slots, depth_tol):
    """{slot index or None: [(px, py, ca, za, ha, zh)]}"""
    out = {}
    for i, ((ca, za), (ha, zh)) in enumerate(zip(con.samples, host.samples)):
        if ca == ha and abs(za - zh) <= depth_tol:
            continue
        px, py = con.pixel(i)
        s = slot_of(slots, px, py)
        out.setdefault(s.index if s is not None else None, []).append((px, py, ca, za, ha, zh))
    return out


def report(con_file, host_file, labels, names, show, depth_tol, png_dir=None, csv=None, out=sys.stdout):
    _, _, _, ccases, corder, cended = con_file
    _, _, _, hcases, horder, _ = host_file
    print(f"console: {len(corder)} cases{'' if cended else ' (cut short: a hang?)'}; host: {len(horder)} cases",
          file=out)
    differ = 0
    for name in horder:
        if names and name not in names:
            continue
        host, con = hcases[name], ccases.get(name)
        if con is None:
            print(f"{host.index:2d} {name:20s} NOT RUN on the console", file=out)
            differ += 1
            continue
        if (con.x, con.y, con.w, con.h, con.step) != (host.x, host.y, host.w, host.h, host.step):
            print(f"{host.index:2d} {name:20s} WINDOWS DIFFER (not the same cases)", file=out)
            differ += 1
            continue
        slots = labels.get(name, [])
        by_slot = compare(con, host, slots, depth_tol)
        timeout = " GPU TIMEOUT" if con.flags & gxconf_compare.F_TIMEOUT else ""
        timeout += " AFTER A GPU RESET" if con.flags & gxconf_compare.F_RESET else ""
        pixels = sum(len(v) for v in by_slot.values())
        verdict = "same" if not by_slot else "DIFFERS"
        print(f"{host.index:2d} {name:20s} {verdict:7s}{timeout} {len(by_slot)} of {len(slots)} slots differ, "
              f"{pixels} of {len(host.samples)} pixels", file=out)
        if not by_slot:
            continue
        differ += 1
        for index in sorted(by_slot, key=lambda k: -1 if k is None else k):
            diffs = by_slot[index]
            s = next((t for t in slots if t.index == index), None)
            what = s.what if s is not None else "(outside every slot)"
            print(f"    slot {index}: {len(diffs)} pixels: {what}", file=out)
            for px, py, ca, za, ha, zh in diffs[:show]:
                x, line = (px - s.x, py - s.y) if s is not None else (px, py)
                row = f" row {s.rows[line]}" if s is not None and line < len(s.rows) else ""
                print(f"        x {x:3d} line {line:2d}{row}: console {ca:08x} z {za:06x}, host {ha:08x} z {zh:06x}",
                      file=out)
            if csv is not None:
                for px, py, ca, za, ha, zh in diffs:
                    x, line = (px - s.x, py - s.y) if s is not None else (px, py)
                    row = s.rows[line] if s is not None and line < len(s.rows) else -1
                    csv.write(f"{name},{index},{x},{line},{row},{ca:08x},{za:06x},{ha:08x},{zh:06x}\n")
        if png_dir:
            os.makedirs(png_dir, exist_ok=True)
            r = gxconf_compare.compare_case(con, host, 0, depth_tol)
            gxconf_compare.picture(os.path.join(png_dir, f"{host.index:02d}_{name}.png"), con, host, r)
    print(f"{differ} of {len(horder)} cases differ", file=out)
    return differ


def selftest(pred_path, labels_path):
    import io
    pred, labels = gxconf_compare.read(pred_path), read_labels(labels_path)
    quiet = io.StringIO()
    if not labels.get("tev_lerp"):
        print("selftest: no labels for tev_lerp")
        return 1
    if report(pred, pred, labels, None, 0, 0, out=quiet) != 0:
        print("selftest: the prediction against itself differs")
        return 1
    planted = copy.deepcopy(pred)
    case = planted[3]["tev_lerp"]
    slot = next(s for s in labels["tev_lerp"] if s.index == 5)
    i = (slot.y + 3) * case.cw + slot.x + 17
    rgba, z = case.samples[i]
    case.samples[i] = (rgba ^ 0x01000000, z)
    by_slot = compare(case, pred[3]["tev_lerp"], labels["tev_lerp"], 0)
    if list(by_slot) != [5] or len(by_slot[5]) != 1 or by_slot[5][0][:2] != (slot.x + 17, slot.y + 3):
        print(f"selftest: the planted change was found as {by_slot}")
        return 1
    print(f"selftest: {len(pred[4])} cases, {sum(len(v) for v in labels.values())} slots; the planted change found")
    return 0


def main(argv):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("console")
    p.add_argument("host")
    p.add_argument("labels", nargs="?")
    p.add_argument("--case", action="append", metavar="NAME")
    p.add_argument("--show", type=int, default=4)
    p.add_argument("--depth", type=int, default=0, help="depth tolerance in 24-bit units (default 0)")
    p.add_argument("--png", metavar="DIR")
    p.add_argument("--csv", metavar="FILE")
    p.add_argument("--selftest", action="store_true")
    a = p.parse_args(argv)
    try:
        if a.selftest:
            return selftest(a.console, a.host)
        if a.labels is None:
            p.error("LABELS is needed")
        con, host, labels = gxconf_compare.read(a.console), gxconf_compare.read(a.host), read_labels(a.labels)
    except (OSError, ValueError) as e:
        print(f"gxconf_tev_compare: {e}", file=sys.stderr)
        return 2
    csv = open(a.csv, "w", encoding="ascii") if a.csv else None
    try:
        if csv is not None:
            csv.write("case,slot,x,line,row,console_rgba,console_z,host_rgba,host_z\n")
        return 1 if report(con, host, labels, a.case, a.show, a.depth, a.png, csv) else 0
    finally:
        if csv is not None:
            csv.close()


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
