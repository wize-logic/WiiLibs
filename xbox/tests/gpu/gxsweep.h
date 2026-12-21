// SPDX-License-Identifier: MIT
// GX's exact formulas by sweeps (xbox/tests/gpu/gxsweep.c): the cases of gxconf.h's file and console driver
// (wl_gxconf_gxsweep.dol: gxconf_console.c with gxsweep.c in place of gxconf.c), each a few hundred tiny draws
// whose parameters run over a range, so that what the console's EFB holds can be turned into the formula GX
// uses (xbox/tools/gxsweep_fit.py):
//   edge_slant_x, edge_slant_y  edges leaning one pixel over 256 rows (columns) at 96 phases of a pixel: where
//                               each crosses a pixel's sample, to 1/256 of a pixel (the subpixel grid the
//                               vertices are snapped to, its rounding, the sample point)
//   edge_phase                  upright and level edges at the 96 phases: the threshold and its tie on each side
//   edge_persp                  edge_slant_x's edges in perspective at w 7, 113, 0.37: the perspective divide's
//                               arithmetic where a position meets the grid
//   fill_ties                   two triangles (red and green, added) sharing an edge through chosen subpixel
//                               points at 12 slopes: which one a pixel exactly on the edge goes to
//   depth_ortho, depth_persp    depth planes of chosen slopes, bases, vertex phases and w: the plane GX
//                               interpolates against the exact one (the depth's sample point, its slopes'
//                               precision, the vertices' snapping, the perspective divide)
//   depth_xf                    flat quads at 48 w from 0.11 to 1e4, sent as the processor's eye-space product
//                               and through the transform unit's position matrix (three matrices): the depth
//                               each way gives
//   guard_end, guard_end_y      bands whose far ends sit at x' (y') 1.25 .. 32 w, their colours chosen so that a
//                               clip point at 2 w (red; blue: at 4 w) lands half way between two colour steps,
//                               green on a step: where true clipping starts (the guard band's end)
//   clip_far                    the same bands out to 1e36 w: how the clipper's points go wrong with distance
//   clip_near                   bands across w = 0 (a corner behind the eye at w -1e-4 .. -1e6) whose near cut
//                               lands mid-screen, beyond the guard band or far beyond: the cut, its depth and
//                               its colours (HW2 errata 1.2)
//   viewport_frac, scissor      viewports at fractional origins and sizes, scissor boxes of chosen sizes
// Each band and each viewport cell is fenced by its own scissor box. The host side, test_xbox_gxsweep, writes
// gxsoft's prediction and a design file (wlt_gxsweep_design): every draw's state and vertices, in text, which
// the fitting tool reads with the console's file.
#pragma once

#include <stdio.h>

// Every draw of the next wlt_gxconf_run is written to `f` (NULL: none): "C <case> <name>", the state lines
// "P <16 floats> <orthographic>", "M <12 floats>" or "M -", "VP x y w h", "SC x y w h", "B <blend>", then
// "D <prim> <n> <tag>" and n lines "V x y z r g b a s t q" (floats as %.9g, which hold a float exactly).
void wlt_gxsweep_design(FILE *f);
