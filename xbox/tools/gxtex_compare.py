#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The console's texture unit and EFB copies against the host's software GX (xbox/tests/gpu/gxconf_tex.h).

    gxtex_compare.py CONSOLE.bin HOST.bin [--png DIR] [--case NAME ...] [--show N]

CONSOLE.bin is wl_gxconf_gxtex.dol's file (sd:/gxconf/gxtex.bin), HOST.bin test_xbox_gxconf_tex's prediction
(gxtex_host.bin), both gxconf.h's format (read by gxconf_compare.py). Every case is compared exactly: each sample's
four channels and depth (an EFB case), each byte (a copy's case). For each case: the samples that differ, the
largest channel difference, and the first --show (default 3) that differ; then what the case measures, decoded:
- lod_* sweeps: each band's level of detail in sixteenths (the red of the level texture, 36 L + 2.25 f), the
  console's and the host's, for the bands that differ, and whether the console's bands are flat (one value a band);
- lin_frac_s / lin_frac_t: the bilinear fraction (0..128) each pixel got, where it differs, and the console's
  sample point (the pixel at which the fraction is 0);
- copyz_*: the Z copy predicted from the console's own depths (the copyz_pattern record) by the SDK's rules, so a
  difference in the depth itself (gxsoft's) is told apart from one in the copy;
- bytes cases: the first bytes that differ, as offsets in the copy.
--png DIR writes gxconf_compare.py's four-panel picture of each EFB case that differs. Exit 0 when every case is
the same, 1 when one differs, 2 on a bad file.

--selftest HOST: the tool's own check over the host's prediction (ctest): the file against itself is the same, its
lod sweeps decode to levels of detail that grow down the sweep, its copies hold their byte counts.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gxconf_compare as gc  # noqa: E402

F_BYTES = 4
ROW = 16  # a bytes record's samples a row


def is_bytes(case):
    return bool(case.flags & F_BYTES)


def case_bytes(case):
    out = bytearray()
    for rgba, _ in case.samples:
        out += bytes(((rgba >> 24) & 0xFF, (rgba >> 16) & 0xFF, (rgba >> 8) & 0xFF))
    return bytes(out)


def channels(v):
    return ((v >> 24) & 0xFF, (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF)


def compare(con, host):
    """(differing samples, largest channel difference, largest depth difference, first differences)"""
    differ, cmax, zmax, first = 0, 0, 0, []
    for i, ((ca, za), (ha, zh)) in enumerate(zip(con.samples, host.samples)):
        if ca == ha and za == zh:
            continue
        differ += 1
        cmax = max(cmax, max(abs(a - b) for a, b in zip(channels(ca), channels(ha))))
        zmax = max(zmax, abs(za - zh))
        if len(first) < 16:
            first.append((i, ca, za, ha, zh))
    return differ, cmax, zmax, first


def lod16(case, band):
    """band `band`'s level of detail in sixteenths, at its middle (column 16, its second row)"""
    i = (4 * band + 1) * case.cw + 16
    if i >= len(case.samples):
        return None
    return ((case.samples[i][0] >> 24) * 16 + 18) // 36


def band_flat(case, band):
    rows = range(4 * band, min(4 * band + 4, case.ch))
    values = {case.samples[r * case.cw + x][0] for r in rows for x in range(case.cw)}
    return len(values) == 1


def decode_lod(con, host, out):
    bands = con.ch // 4
    rows, rough = [], 0
    for b in range(bands):
        lc, lh = lod16(con, b), lod16(host, b)
        if not band_flat(con, b):
            rough += 1
        if lc != lh:
            rows.append(f"{b}:{fmt16(lc)}/{fmt16(lh)}")
    if rows:
        print(f"     level of detail (band: console/host, L.sixteenths) {' '.join(rows[:24])}"
              f"{' ...' if len(rows) > 24 else ''}", file=out)
    print(f"     {bands - len(rows)} of {bands} bands at the host's level; {rough} console bands not flat", file=out)


def fmt16(v):
    return "?" if v is None else f"{v // 16}.{v % 16:02d}"


def decode_frac(con, host, along_s, out):
    """the fraction each pixel got: the red (s) or green (t) of the bars texture is 255 f / 128 between texels"""
    n = con.cw if along_s else con.ch
    shift = 24 if along_s else 16

    def fracs(case):
        f = []
        for k in range(n):
            i = k if along_s else k * case.cw
            v = (case.samples[i][0] >> shift) & 0xFF
            f.append(v)
        return f

    fc, fh = fracs(con), fracs(host)
    diff = [k for k in range(n) if fc[k] != fh[k]]
    # (the red rises from 0 at the first texel's middle: the pixel where it first leaves 0 says the sample point)
    first_c = next((k for k, v in enumerate(fc) if v != 0), None)
    first_h = next((k for k, v in enumerate(fh) if v != 0), None)
    print(f"     {len(diff)} of {n} pixels differ; first nonzero at pixel {first_c} (console), {first_h} (host); "
          f"console values at 60..68: {fc[60:69]}, host {fh[60:69]}", file=out)


def z_from_pattern(pattern, w, h):
    """the console's depth at (x, y) of the 16 x 8 depth pattern"""
    return [[pattern.samples[y * pattern.cw + x][1] for x in range(w)] for y in range(h)]


def tile_put(fmt_bits, buf, w, x, y, code):
    """gxconf_tex.c's texel_put for 4, 8, 16 and 32 (RGBA8) bit layouts"""
    if fmt_bits == 4:
        bw, bh, bb = 8, 8, 32
    elif fmt_bits == 8:
        bw, bh, bb = 8, 4, 32
    elif fmt_bits == 16:
        bw, bh, bb = 4, 4, 32
    else:
        bw, bh, bb = 4, 4, 64
    base = ((y // bh) * ((w + bw - 1) // bw) + x // bw) * bb
    i = (y % bh) * bw + x % bw
    if fmt_bits == 4:
        b = buf[base + i // 2]
        buf[base + i // 2] = (b & 0xF0) | (code & 15) if i & 1 else (b & 0x0F) | ((code & 15) << 4)
    elif fmt_bits == 8:
        buf[base + i] = code & 0xFF
    elif fmt_bits == 16:
        buf[base + 2 * i] = (code >> 8) & 0xFF
        buf[base + 2 * i + 1] = code & 0xFF
    else:
        buf[base + 2 * i] = code & 0xFF
        buf[base + 2 * i + 1] = (code >> 24) & 0xFF
        buf[base + 32 + 2 * i] = (code >> 16) & 0xFF
        buf[base + 32 + 2 * i + 1] = (code >> 8) & 0xFF


# the Z copies by the SDK's rules (GX.pdf 8.4, Table 8-4, Note 2): bits, layout, code from the depth z
Z_RULES = {
    "copyz_z24x8": (32, lambda z: ((z >> 16) & 0xFF) << 24 | ((z >> 8) & 0xFF) << 16 | (z & 0xFF) << 8 | 0xFF),
    "copyz_z16": (16, lambda z: ((z >> 8) & 0xFF) << 8 | ((z >> 16) & 0xFF)),
    "copyz_z16l": (16, lambda z: (z & 0xFF) << 8 | ((z >> 8) & 0xFF)),
    "copyz_z8": (8, lambda z: z >> 16),
    "copyz_z8m": (8, lambda z: (z >> 8) & 0xFF),
    "copyz_z8l": (8, lambda z: z & 0xFF),
    "copyz_z4": (4, lambda z: z >> 20),
}


def decode_z(name, con, con_cases, out):
    pattern = con_cases.get("copyz_pattern")
    if pattern is None or name not in Z_RULES:
        return
    bits, rule = Z_RULES[name]
    z = z_from_pattern(pattern, 16, 8)
    size = {4: 64, 8: 128, 16: 256, 32: 512}[bits]
    pred = bytearray(size)
    for y in range(8):
        for x in range(16):
            tile_put(bits, pred, 16, x, y, rule(z[y][x]))
    got = case_bytes(con)[:size]
    bad = [i for i in range(size) if got[i] != pred[i]]
    alt = ""
    if bits == 16 and bad:
        # (the other byte order: Note 2's reversal not made)
        swapped = bytearray(size)
        for i in range(0, size, 2):
            swapped[i], swapped[i + 1] = pred[i + 1], pred[i]
        alt = f"; in the other byte order {sum(1 for i in range(size) if got[i] != swapped[i])} differ"
    print(f"     from the console's own depths (copyz_pattern) by Table 8-4: {len(bad)} of {size} bytes differ{alt}"
          f"{'; first at ' + str(bad[:4]) if bad else ''}", file=out)


def report(con_file, host_file, names, show, png_dir, out=sys.stdout):
    cp, _, _, ccases, corder, cended = con_file
    hp, _, _, hcases, horder, _ = host_file
    print(f"console file: {gc.PLATFORMS.get(cp, cp)}, {len(corder)} cases{'' if cended else ' (cut short: a hang?)'}; "
          f"host file: {gc.PLATFORMS.get(hp, hp)}, {len(horder)} cases", file=out)
    differ = 0
    for name in horder:
        if names and name not in names:
            continue
        host, con = hcases[name], ccases.get(name)
        if con is None:
            print(f"{host.index:2d} {name:20s} NOT RUN on the console (the file ends before it)", file=out)
            differ += 1
            continue
        if (con.x, con.y, con.w, con.h, con.step) != (host.x, host.y, host.w, host.h, host.step):
            print(f"{host.index:2d} {name:20s} WINDOWS DIFFER (not the same cases)", file=out)
            differ += 1
            continue
        n, cmax, zmax, first = compare(con, host)
        timeout = (" GPU TIMEOUT" if con.flags & gc.F_TIMEOUT else "") + \
            (" AFTER A GPU RESET" if con.flags & gc.F_RESET else "")
        unit = "bytes-samples" if is_bytes(host) else "samples"
        verdict = "same" if n == 0 else "DIFFERS"
        print(f"{host.index:2d} {name:20s} {verdict:7s}{timeout} {n} of {len(host.samples)} {unit} differ; channel max "
              f"{cmax}, depth max {zmax}", file=out)
        if n:
            differ += 1
            for i, ca, za, ha, zh in first[:show]:
                if is_bytes(host):
                    print(f"     bytes {3 * i}..{3 * i + 2}: console {ca >> 8:06x}, host {ha >> 8:06x}", file=out)
                else:
                    px, py = con.pixel(i)
                    print(f"     ({px:3d}, {py:3d}) console {ca:08x} z {za:06x}, host {ha:08x} z {zh:06x}", file=out)
            if png_dir and not is_bytes(host):
                os.makedirs(png_dir, exist_ok=True)
                r = gc.compare_case(con, host, 0, 0)
                gc.picture(os.path.join(png_dir, f"{host.index:02d}_{name}.png"), con, host, r)
        if name.startswith("lod_") and name not in ("lod_persp", "lod_magmin"):
            if n:
                decode_lod(con, host, out)
        elif name in ("lin_frac_s", "lin_frac_t") and n:
            decode_frac(con, host, name == "lin_frac_s", out)
        elif name.startswith("copyz_") and name != "copyz_pattern":
            decode_z(name, con, ccases, out)
    print(f"{differ} of {len(horder)} cases differ", file=out)
    return differ


def selftest(path):
    import io
    host = gc.read(path)
    quiet = io.StringIO()
    if report(host, host, None, 0, None, quiet) != 0:
        print("selftest: the file against itself differs")
        return 1
    cases = host[3]
    for name in ("lod_iso", "lod_aniso", "lod_rot", "lod_fine", "lod_edge_iso"):
        c = cases[name]
        lods = [lod16(c, b) for b in range(c.ch // 4)]
        # (a band may read one sixteenth below the one before: corners snapped to GX's 1/12 pixel move a quad's
        # derivatives by a step, gxsoft's console model since zmatch; the console's bands say whether GX does)
        if None in lods or any(b < a - 1 for a, b in zip(lods, lods[1:])) or lods[-1] <= lods[0]:
            print(f"selftest: {name}'s levels of detail do not grow: {lods}")
            return 1
    for name, size in (("copy_rgba8", 512), ("copy_r4", 64), ("copyz_z24x8", 512), ("disp_gamma10", 256)):
        c = cases[name]
        if len(c.samples) != (((size + 2) // 3 + ROW - 1) // ROW) * ROW or not any(case_bytes(c)[:size]):
            print(f"selftest: {name} does not hold its {size} bytes")
            return 1
    # the Z rules over the host's own depths give the host's Z copies
    for name in Z_RULES:
        buf = io.StringIO()
        decode_z(name, cases[name], cases, buf)
        if " 0 of " not in buf.getvalue():
            print(f"selftest: {name}: {buf.getvalue().strip()}")
            return 1
    print(f"selftest: {len(host[4])} cases, the same against itself, the decoders agree")
    return 0


def main(argv):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("console")
    p.add_argument("host", nargs="?")
    p.add_argument("--png", metavar="DIR")
    p.add_argument("--case", action="append", metavar="NAME")
    p.add_argument("--show", type=int, default=3)
    p.add_argument("--selftest", action="store_true")
    a = p.parse_args(argv)
    try:
        if a.selftest:
            return selftest(a.console)
        if a.host is None:
            p.error("HOST.bin is needed")
        con, host = gc.read(a.console), gc.read(a.host)
    except (OSError, ValueError) as e:
        print(f"gxtex_compare: {e}", file=sys.stderr)
        return 2
    return 1 if report(con, host, a.case, a.show, a.png) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
