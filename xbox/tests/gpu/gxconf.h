// SPDX-License-Identifier: MIT
// GX's own arithmetic against wl/gxsoft's: chosen triangles through the GX set-up xbox/gpu/nv2a_gx.c gives its
// draws (the direct layer, projection_load's projection over a 640 x 480 viewport, vertices sent as nv2a_gx sends
// them: (x w, y w, -w) in pixels, or (x, y, depth - 1) for a screen-space draw, F32 positions, the transform
// unit's position matrix for its XF plans), each case's window of the EFB read back pixel by pixel (colour and
// depth) into one file. The same cases run on the console (xbox/tests/gpu/gxconf_console.c: wl_gxconf.dol, its
// file on the SD card) and on the host's software GX (test_xbox_gxconf: the prediction), and
// xbox/tools/gxconf_compare.py says where the two differ, case by case.
//
// What is probed (69 cases): the perspective projection and its depth at near and far ratios, the near and far
// planes, triangles across w = 0 and behind the eye, w = 0 itself, the guard band (+-2 w, GX.pdf 5.3 p36-37) and
// true clipping beyond it up to huge coordinates, slivers to the horizon, the transform unit's position matrix
// against the processor's product (and two LEQUAL passes over one surface, one each way), the fill rule and the
// sample point, a narrow viewport, the colours' interpolation (HW2 errata 1.2), texture coordinates near GX's
// +-64K-texel range and its 128K-texel extent across a primitive (GX.pdf 8.3.4), projected coordinates whose q
// crosses 0 (GPG IV 3.5: the console does not clip s, t, q), the RGBA6 EFB's dither, the cut forms of the cases
// GX's clipper drew otherwise on the console ("<case>_cut": their triangles through nv2a_gx.c's geometry cut first,
// nv2a_clip.h, so that GX clips none of them), where GX's clipper stops being right (a corner at 1e10 .. 1e19 w),
// GX's vertex cache serving a line written again since it was read (gxconf_vcache.c: the made ring's slot 0 and the
// transform unit's flush strip, a recorded slab), and vertices of infinity and NaN (last: they may hang the GPU, and
// the file keeps the cases before them).
//
// The file: a header (big-endian words) "GXCF", version, the platform (WL_GXCONF_*), the EFB's width and
// height, 3 words 0; then one record a case: "CASE", its index, its name (32 bytes, NUL padded), the window
// x, y, w, h and step (every step-th pixel each way), flags (WL_GXCONF_F_*), the clear colour and depth, the
// samples' count n and the count r of the runs they are kept as; then r runs of three words, a count of equal
// samples, their colour 0xRRGGBBAA and depth (24 bits), row by row; at the end "END " and the count of cases. A
// run cut short (a hang) leaves its whole records.
#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    WL_GXCONF_VERSION = 1,
    // the platform the file was made on
    WL_GXCONF_CONSOLE = 1,
    WL_GXCONF_HOST_FLOAT = 2, // wl/gxsoft, its default clip model
    WL_GXCONF_HOST_HW = 3,    // wl/gxsoft, WL_GXSOFT_CLIP_HARDWARE
    // a record's flags
    WL_GXCONF_F_RGBA6 = 1u << 0,   // the EFB was RGBA6_Z24 (else RGB8_Z24)
    WL_GXCONF_F_TIMEOUT = 1u << 1, // the GPU did not finish the case's draws (wl_gx_sync timed out)
    WL_GXCONF_F_RESET = 1u << 8,   // the console's run reset the GPU after an earlier case's timeout
                                   // (gxconf_console.c): GX's state is what the reset left, sent again
};

// One line of the run's log (a case's summary), without its end of line.
typedef void (*WlGxConfLog)(void *user, const char *line);

unsigned wlt_gxconf_count(void);
const char *wlt_gxconf_name(unsigned i);
// Runs the cases [first, first + count) (clipped to the list) with GX ready (wl_gx_init; on the host, the software
// GX attached), each in a frame of its own, writing the file at `path` (NULL: none) and a line a case to `log`
// (NULL: none). The cases run, or -1 when the file cannot be written.
int wlt_gxconf_run(const char *path, unsigned platform, unsigned first, unsigned count, WlGxConfLog log, void *user);
