#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The console's GX against the host's software GX, case by case (xbox/tests/gpu/gxconf.h).

    gxconf_compare.py CONSOLE.bin HOST.bin [--png DIR] [--case NAME ...] [--colour N] [--depth N] [--show N]

CONSOLE.bin is wl_gxconf.dol's file (sd:/gxconf/console.bin), HOST.bin test_xbox_gxconf's prediction
(gxconf_float.bin: gxsoft's default clip model, gxconf_hw.bin: its console model), both made from the same cases.
For each case: the samples drawn by both, by the console alone and by the host alone (a sample is drawn when its
colour or depth is not the clear's); over those drawn by both, the colours' largest difference and how many differ
by more than --colour (default 2, 10 for an RGBA6 case: six bits and the dither), the depths' (24-bit units)
largest difference, its mean and how many differ by more than --depth (default 2); and the first --show (default 3)
samples that differ, with their pixel. A case the console did not finish (its GPU timed out) or did not reach (the
file ends before it: a hang) is said so. --png DIR writes, for each case that differs (--png-all: each), a
picture of four panels: the console's colours, the host's, where they differ (red: the console alone drew, blue:
the host alone, yellow: the colour differs, magenta: the depth differs) and the depth difference (grey 128 the
same, lighter: the console farther). Exit 0 when every case is the same within the tolerances, 1 when one
differs, 2 on a bad file.

--selftest A B: the tool's own check over two host predictions (ctest): A against itself is the same everywhere,
and A against B differs in the colours of a perspective triangle and not in its coverage or depth.
"""
import argparse
import os
import struct
import sys
import zlib

MAGIC = b"GXCF"
PLATFORMS = {1: "console", 2: "host (gxsoft, default clip model)", 3: "host (gxsoft, console clip model)"}
F_RGBA6 = 1
F_TIMEOUT = 2
F_RESET = 256


class Case:
    def __init__(self, index, name, x, y, w, h, step, flags, clear, clear_z, samples):
        self.index, self.name = index, name
        self.x, self.y, self.w, self.h, self.step = x, y, w, h, step
        self.flags, self.clear, self.clear_z = flags, clear, clear_z
        self.samples = samples  # [(rgba, z)] row by row
        self.cw = (w + step - 1) // step
        self.ch = (h + step - 1) // step

    def drawn(self, i):
        rgba, z = self.samples[i]
        return (rgba | 0xFF) != (self.clear | 0xFF) or z != self.clear_z

    def pixel(self, i):
        return self.x + (i % self.cw) * self.step, self.y + (i // self.cw) * self.step


def read(path):
    """(platform, efb_w, efb_h, {name: Case}, order, ended)"""
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 32 or data[:4] != MAGIC:
        raise ValueError(f"{path}: not a gxconf file")
    _, version, platform, efb_w, efb_h = struct.unpack(">4sIIII", data[:20])
    if version != 1:
        raise ValueError(f"{path}: version {version}, not 1")
    at, cases, order, ended = 32, {}, [], False
    while at + 8 <= len(data):
        tag = data[at:at + 4]
        if tag == b"END ":
            ended = True
            break
        if tag != b"CASE" or at + 80 > len(data):
            break
        words = struct.unpack(">4sI32s10I", data[at:at + 80])
        index, name = words[1], words[2].rstrip(b"\0").decode("ascii", "replace")
        x, y, w, h, step, flags, clear, clear_z, n, runs = words[3:]
        at += 80
        if at + 12 * runs > len(data):
            break
        samples = []
        for r in range(runs):
            count, rgba, z = struct.unpack_from(">III", data, at + 12 * r)
            if count > n - len(samples):  # a corrupt count would build a list of billions (WSL's OOM, 2026-10-31)
                raise ValueError(f"{path}: case {name}: run {r} claims {count} samples, more than the record's {n}")
            samples.extend([(rgba, z)] * count)
        at += 12 * runs
        if len(samples) != n:
            raise ValueError(f"{path}: case {name}: {len(samples)} samples, the record says {n}")
        cases[name] = Case(index, name, x, y, w, h, step, flags, clear, clear_z, samples)
        order.append(name)
    return platform, efb_w, efb_h, cases, order, ended


def channel_delta(a, b):
    return max(abs(((a >> s) & 0xFF) - ((b >> s) & 0xFF)) for s in (24, 16, 8))


def compare_case(con, host, colour_tol, depth_tol):
    """the numbers of one case: a dict"""
    r = {"both": 0, "console_only": 0, "host_only": 0, "colour_max": 0, "colour_over": 0, "depth_max": 0,
         "depth_sum": 0, "depth_over": 0, "first": [], "map": []}
    tol = colour_tol if colour_tol is not None else (10 if con.flags & F_RGBA6 else 2)
    for i, ((ca, za), (ha, zh)) in enumerate(zip(con.samples, host.samples)):
        dc, dh = con.drawn(i), host.drawn(i)
        kind = 0
        if dc and dh:
            r["both"] += 1
            d = channel_delta(ca, ha)
            dz = za - zh
            r["colour_max"] = max(r["colour_max"], d)
            r["depth_max"] = max(r["depth_max"], abs(dz))
            r["depth_sum"] += dz
            if d > tol:
                r["colour_over"] += 1
                kind = 3
            if abs(dz) > depth_tol:
                r["depth_over"] += 1
                kind = 4 if kind == 0 else kind
        elif dc:
            r["console_only"] += 1
            kind = 1
        elif dh:
            r["host_only"] += 1
            kind = 2
        if kind != 0 and len(r["first"]) < 64:
            r["first"].append((i, kind, ca, za, ha, zh))
        r["map"].append(kind)
    r["same"] = r["console_only"] == 0 and r["host_only"] == 0 and r["colour_over"] == 0 and r["depth_over"] == 0
    r["tol"] = tol
    return r


def png(path, w, h, rows):
    """an RGB PNG of h rows of w (r, g, b) tuples"""
    raw = b"".join(b"\0" + bytes(c for px in row for c in px) for row in rows)

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def picture(path, con, host, r):
    cw, ch, gap = con.cw, con.ch, 4
    colours = {0: (0, 0, 0), 1: (255, 40, 40), 2: (60, 90, 255), 3: (255, 220, 0), 4: (255, 0, 255)}
    rows = []
    for y in range(ch):
        row = []
        for panel in range(4):
            for x in range(cw):
                i = y * cw + x
                if panel == 0:
                    v = con.samples[i][0]
                    row.append((v >> 24, (v >> 16) & 0xFF, (v >> 8) & 0xFF))
                elif panel == 1:
                    v = host.samples[i][0]
                    row.append((v >> 24, (v >> 16) & 0xFF, (v >> 8) & 0xFF))
                elif panel == 2:
                    row.append(colours[r["map"][i]])
                else:
                    if con.drawn(i) and host.drawn(i):
                        dz = con.samples[i][1] - host.samples[i][1]
                        g = max(0, min(255, 128 + dz * 8))
                        row.append((g, g, g))
                    else:
                        row.append((0, 40, 0))
            if panel < 3:
                row.extend([(255, 255, 255)] * gap)
        rows.append(row)
    png(path, 4 * cw + 3 * gap, ch, rows)


KINDS = {1: "console alone drew", 2: "host alone drew", 3: "colour differs", 4: "depth differs"}


def report(con_file, host_file, names, colour_tol, depth_tol, show, png_dir, out=sys.stdout, png_all=False):
    cp, cew, ceh, ccases, corder, cended = con_file
    hp, hew, heh, hcases, horder, hended = host_file
    print(f"console file: {PLATFORMS.get(cp, cp)}, {len(corder)} cases{'' if cended else ' (cut short: a hang?)'}; "
          f"host file: {PLATFORMS.get(hp, hp)}, {len(horder)} cases", file=out)
    differ = 0
    for name in horder:
        if names and name not in names:
            continue
        host = hcases[name]
        con = ccases.get(name)
        if con is None:
            print(f"{host.index:2d} {name:24s} NOT RUN on the console (passed over, or the file ends before it)",
                  file=out)
            differ += 1
            continue
        if (con.x, con.y, con.w, con.h, con.step) != (host.x, host.y, host.w, host.h, host.step):
            print(f"{host.index:2d} {name:24s} WINDOWS DIFFER (not the same cases)", file=out)
            differ += 1
            continue
        r = compare_case(con, host, colour_tol, depth_tol)
        mean = r["depth_sum"] / r["both"] if r["both"] else 0.0
        verdict = "same" if r["same"] else "DIFFERS"
        timeout = (" GPU TIMEOUT" if con.flags & F_TIMEOUT else "") + \
            (" AFTER A GPU RESET" if con.flags & F_RESET else "")
        print(f"{host.index:2d} {name:24s} {verdict:7s}{timeout} drawn both {r['both']}, console alone "
              f"{r['console_only']}, host alone {r['host_only']}; colour max {r['colour_max']} "
              f"({r['colour_over']} > {r['tol']}); depth max {r['depth_max']} mean {mean:+.2f} "
              f"({r['depth_over']} > {depth_tol})", file=out)
        if not r["same"]:
            differ += 1
            for i, kind, ca, za, ha, zh in r["first"][:show]:
                px, py = con.pixel(i)
                print(f"     ({px:3d}, {py:3d}) {KINDS[kind]}: console {ca:08x} z {za:06x}, host {ha:08x} z {zh:06x}",
                      file=out)
        if png_dir and (not r["same"] or png_all):
            os.makedirs(png_dir, exist_ok=True)
            picture(os.path.join(png_dir, f"{host.index:02d}_{name}.png"), con, host, r)
    for name in corder:
        if name not in hcases:
            print(f"   {name:24s} on the console only (the host's cases differ)", file=out)
    print(f"{differ} of {len(horder)} cases differ", file=out)
    return differ


def selftest(a_path, b_path):
    import io
    a, b = read(a_path), read(b_path)
    quiet = io.StringIO()
    if report(a, a, None, None, 0, 0, None, quiet) != 0:
        print("selftest: a file against itself differs")
        return 1
    ca, cb = a[3]["tri_depth_colour"], b[3]["tri_depth_colour"]
    r = compare_case(ca, cb, None, 0)
    if not (r["colour_over"] > 0 and r["console_only"] == 0 and r["host_only"] == 0 and r["depth_over"] == 0):
        print(f"selftest: tri_depth_colour between the models: {r['colour_over']} colours, {r['console_only']} + "
              f"{r['host_only']} coverage, {r['depth_over']} depths differ")
        return 1
    r = compare_case(a[3]["tri_basic"], b[3]["tri_basic"], None, 0)
    if not r["same"]:
        print("selftest: tri_basic (one w) differs between the models")
        return 1
    print(f"selftest: {len(a[4])} cases, the models differ in {report(a, b, None, None, 2, 0, None, quiet)}")
    return 0


def main(argv):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("console")
    p.add_argument("host")
    p.add_argument("--png", metavar="DIR")
    p.add_argument("--png-all", action="store_true", help="a picture of every case, the same or not")
    p.add_argument("--case", action="append", metavar="NAME")
    p.add_argument("--colour", type=int, help="colour tolerance (default 2; 10 for an RGBA6 case)")
    p.add_argument("--depth", type=int, default=2, help="depth tolerance in 24-bit units (default 2)")
    p.add_argument("--show", type=int, default=3)
    p.add_argument("--selftest", action="store_true")
    a = p.parse_args(argv)
    try:
        if a.selftest:
            return selftest(a.console, a.host)
        con, host = read(a.console), read(a.host)
    except (OSError, ValueError, struct.error) as e:
        print(f"gxconf_compare: {e}", file=sys.stderr)
        return 2
    return 1 if report(con, host, a.case, a.colour, a.depth, a.show, a.png, sys.stdout, a.png_all) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
