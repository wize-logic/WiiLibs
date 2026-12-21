// SPDX-License-Identifier: MIT
// GX's pixel pipeline against wl/gxsoft's (xbox/tests/gpu/gxconf_tev.c): the TEV (every op, bias, scale and clamp,
// the konst selections, the swap tables, the registers' 11 signed bits between stages and into the pixel engine),
// the alpha compare (one test and two with each logic), blending (every factor pair, subtract, the sixteen logic
// ops), the destination alpha, the colour and alpha updates, the dither of an RGBA6 EFB, the depth compare
// (every function, early and late, the update) and fog (each function, perspective and orthographic, the range
// adjustment). The cases implement gxconf.h's interface (the same file format, the same console driver
// gxconf_console.c) as wl_gxconf_tev.dol on the console and test_xbox_gxconf_tev's prediction on the host;
// xbox/tools/gxconf_tev_compare.py compares the two slot by slot.
//
// Each case draws up to 112 slots: rectangles of the EFB 256 pixels wide (two to a row: x 0 and 256) and 8 or 16
// lines high, each with its own state, read back whole (the window 512 wide from the EFB's top left, every
// pixel). Most slots' inputs are a texture's texels, one to a pixel: texel (x, y) of the 256 x 256 RGBA8 sweep is
// (x, y, 255 - x, 255 - y), a slot's pixel column x reading texel column x and its line r texel row rows[r] (the
// slot's list of values), so a slot sweeps one input over 0..255 against a list of another's.
#pragma once

#include <stdbool.h>

// Each slot's description, said through the run's log as "GXTEV SLOT <case> <slot> <x> <y> <w> <h> <rows> |
// <what>" (rows: the texel rows of its lines, comma-separated, or "-"), when on (the host's prediction writes
// them into the labels file the comparison reads). Off by default (the console's log stays short).
void wlt_gxconf_tev_labels(bool on);
