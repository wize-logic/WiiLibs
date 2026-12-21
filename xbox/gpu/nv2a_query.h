// SPDX-License-Identifier: MIT
// An occlusion query's triangle walked over its cells (nv2a_query.c; nv2a_gx.c's query_triangle reads the EFB's
// depth at each cell inside it): the cells' centres, the grid's step and the bounds, in whole cells.
//
// The walk is bounded whatever the triangle: a console run (a10, 2026-10-31) held the guest lock 13 minutes with every
// sample of the holder in query_triangle's row loop, outside the triangle. That loop ran in floats (x += step,
// while x < x1): a bound past 2^24 (x + 1 == x there) never ends it. Now the cells are counted in integers within
// the view (and WL_NV2A_QUERY_SPAN of them a row or column at most), the cells looked at are at most `reads` +
// 2 WL_NV2A_QUERY_SPAN + 2 (more than any triangle's grid makes: its bounds hold `reads` cells, and the
// rounding a row and a column), and a corner not a number, infinite or beyond WL_NV2A_QUERY_FAR pixels is
// answered at once. For every triangle within those the cells and their centres are the float loop's.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// a corner beyond this many pixels from the origin (x or y) is not a query's: a float's integers end at 2^24
#define WL_NV2A_QUERY_FAR 16777216.0f
// the cells a row or column holds at most, and the step's largest (a grid cell this wide is past every view)
#define WL_NV2A_QUERY_SPAN 4096u
#define WL_NV2A_QUERY_STEP_MAX 65536u

typedef struct WlNv2aQueryWalk {
    uint32_t view_w, view_h; // the view (the EFB's pixels the draw covers)
    uint32_t reads;          // the grid's cells over the triangle's bounds at most (QUERY_READS, QUERY_READS_FINE)
    bool sure;               // the grid over the bounds within the view (querysureold: over the whole bounds)
    bool edge;               // the cells within the view alone (queryedgeold: past its right and bottom edges too)
} WlNv2aQueryWalk;

typedef enum WlNv2aQueryEnd {
    WL_NV2A_QUERY_COUNTED = 0, // the cells walked: the pixels that passed
    WL_NV2A_QUERY_UNREADABLE,  // a cell's depth could not be read (the cell function's -1)
    WL_NV2A_QUERY_ABSURD,      // a corner not a number, infinite or beyond WL_NV2A_QUERY_FAR: none counted
    WL_NV2A_QUERY_OVER         // the walk looked at more cells than any grid makes (a bound wrong): stopped
} WlNv2aQueryEnd;

// One cell inside the triangle: its centre (x, y, EFB pixels) and the triangle's depth there (0..1, a NaN
// passes nothing and is not asked). 1: it passed; 0: it did not; -1: the EFB cannot be read (the walk ends).
typedef int (*WlNv2aQueryCell)(void *user, float x, float y, float depth);

// The triangle a, b, c (EFB x, y; GX's depth 0..1) over cells of step by step pixels (a power of two: no more
// than walk->reads over its bounds), each centre inside it asked of `cell` and counting step * step pixels when
// it passed. The centres are nudged off the edges two triangles of a quad share, so one on such an edge counts
// once. *coarse set when the step is above a pixel. *end says how it ended; the pixels counted (0 unless
// WL_NV2A_QUERY_COUNTED).
float wl_nv2a_query_walk(const WlNv2aQueryWalk *walk, const float a[3], const float b[3], const float c[3],
                         WlNv2aQueryCell cell, void *user, bool *coarse, WlNv2aQueryEnd *end);

#ifdef __cplusplus
}
#endif
