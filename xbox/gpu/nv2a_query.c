// SPDX-License-Identifier: MIT
// An occlusion query's triangle walked over its cells (nv2a_query.h).
#include "xbox/gpu/nv2a_query.h"

#include <math.h>
#include <string.h>

#include "wl/base/base.h"
#include "wl/platform/fpowner.h"

// a corner the walk can count in whole cells: finite and within WL_NV2A_QUERY_FAR
static bool corner_sane(const float v[3]) {
    return fabsf(v[0]) <= WL_NV2A_QUERY_FAR && fabsf(v[1]) <= WL_NV2A_QUERY_FAR; // (false for a NaN too)
}

static uint32_t bits_of(float v) {
    uint32_t u;
    memcpy(&u, &v, sizeof u);
    return u;
}

// What the walk had when it ended on a fallback (WL_NV2A_QUERY_ABSURD or _OVER), logged once for each: the
// corners as bits, the view, the grid and the bounds, and the FP unit's state (fpowner.h: FPSCR, MSR,
// SPRG2 the thread, SPRG3 the FP unit's owner; zeros off the Wii). A walk that never ended on the console held a
// bound or a step the code cannot make: this says which input or which state was wrong.
static void dump_once(WlNv2aQueryEnd end, const WlNv2aQueryWalk *walk, const float a[3], const float b[3],
                      const float c[3], float step, const float box[4], uint32_t cx0, uint32_t cy0, uint32_t looks,
                      uint32_t most, uint32_t i, uint32_t j) {
    static volatile bool dumped[2];
    uint32_t k = end == WL_NV2A_QUERY_OVER ? 1u : 0u;
    if (dumped[k]) {
        return;
    }
    dumped[k] = true;
    WlFpownerRegs fp;
    wl_fpowner_regs(&fp);
    WL_LOG_W("nv2a", "query %s: corners a %08x %08x %08x b %08x %08x %08x c %08x %08x %08x; view %ux%u, reads %u, "
             "sure %u edge %u; step %08x, box x %08x..%08x y %08x..%08x, first cell %u,%u; looks %u of %u at %u,%u; "
             "FPSCR %08x MSR %08x SPRG2 %08x SPRG3 %08x%s",
             k != 0u ? "over" : "absurd", (unsigned)bits_of(a[0]), (unsigned)bits_of(a[1]), (unsigned)bits_of(a[2]),
             (unsigned)bits_of(b[0]), (unsigned)bits_of(b[1]), (unsigned)bits_of(b[2]), (unsigned)bits_of(c[0]),
             (unsigned)bits_of(c[1]), (unsigned)bits_of(c[2]), (unsigned)walk->view_w, (unsigned)walk->view_h,
             (unsigned)walk->reads, walk->sure ? 1u : 0u, walk->edge ? 1u : 0u, (unsigned)bits_of(step),
             (unsigned)bits_of(box[0]), (unsigned)bits_of(box[1]), (unsigned)bits_of(box[2]), (unsigned)bits_of(box[3]),
             (unsigned)cx0, (unsigned)cy0, (unsigned)looks, (unsigned)most, (unsigned)i, (unsigned)j,
             (unsigned)fp.fpscr, (unsigned)fp.msr, (unsigned)fp.sprg2, (unsigned)fp.sprg3,
             fp.valid ? (fp.msr & WL_MSR_FP) != 0u && fp.sprg2 != fp.sprg3 ? " (FP on, not the owner)" : ""
                      : " (no FP state here)");
}

float wl_nv2a_query_walk(const WlNv2aQueryWalk *walk, const float a[3], const float b[3], const float c[3],
                         WlNv2aQueryCell cell, void *user, bool *coarse, WlNv2aQueryEnd *end) {
    float area = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]), passed = 0.0f, step = 1.0f;
    float x0 = fminf(a[0], fminf(b[0], c[0])), x1 = fmaxf(a[0], fmaxf(b[0], c[0]));
    float y0 = fminf(a[1], fminf(b[1], c[1])), y1 = fmaxf(a[1], fmaxf(b[1], c[1]));
    // (the cells looked at, at most: the grid's `reads` over the bounds and a row and a column of rounding)
    uint32_t looks = 0, most = walk->reads + 2u * WL_NV2A_QUERY_SPAN + 2u, istep, cx0, cy0, i, j;

    *end = WL_NV2A_QUERY_COUNTED;
    if (!corner_sane(a) || !corner_sane(b) || !corner_sane(c)) {
        const float box[4] = {x0, x1, y0, y1};
        *end = WL_NV2A_QUERY_ABSURD;
        dump_once(*end, walk, a, b, c, step, box, 0, 0, 0, most, 0, 0);
        return 0.0f;
    }
    if (!(fabsf(area) > 0.0f)) {
        return 0.0f;
    }
    if (!walk->sure) {
        // (cells of step by step pixels: no more than `reads` over the triangle's bounds, the view's or not)
        while ((x1 - x0) * (y1 - y0) / (step * step) > (float)walk->reads && step < (float)WL_NV2A_QUERY_STEP_MAX) {
            step *= 2.0f;
        }
    }
    x0 = fmaxf(x0, 0.0f);
    y0 = fmaxf(y0, 0.0f);
    if (walk->edge) {
        // (the cells within the view alone, as the NV2A counts the pixels it draws: one past its right or bottom
        // edge read outside the EFB and the whole query fell back to its area, a flare at the edge seen through a
        // wall; queryedgeold, nv2a_fallback.h)
        x1 = fminf(x1, (float)walk->view_w);
        y1 = fminf(y1, (float)walk->view_h);
    }
    if (walk->sure) {
        // (the cells over the part within the view: a glow half off the screen read as finely as one inside it)
        while ((x1 - x0) * (y1 - y0) / (step * step) > (float)walk->reads && step < (float)WL_NV2A_QUERY_STEP_MAX) {
            step *= 2.0f;
        }
    }
    *coarse = *coarse || step > 1.0f;
    if (!(x0 < x1) || !(y0 < y1)) {
        return 0.0f; // (no cell: wholly left of, above or past the view)
    }
    // (the first cell's column and row: x0, y0 within 0..WL_NV2A_QUERY_FAR, so whole numbers a float holds)
    istep = (uint32_t)step;
    cx0 = (uint32_t)floorf(x0 / step);
    cy0 = (uint32_t)floorf(y0 / step);
    for (j = 0; j < WL_NV2A_QUERY_SPAN; j++) {
        uint32_t row = cy0 + j;
        float y = (float)row * step + 0.5f * step;

        if (!(y < y1) || (walk->edge && (uint64_t)row * istep >= walk->view_h)) {
            break;
        }
        for (i = 0; i < WL_NV2A_QUERY_SPAN; i++) {
            uint32_t column = cx0 + i;
            float x = (float)column * step + 0.5f * step;
            // (barycentric weights of the cell's centre, nudged off the edges two triangles of a quad
            // share, so that a centre on one counts once: inside when all three are >= 0)
            float sx = x + 1.0f / 64.0f, sy = y + 1.0f / 128.0f;
            float wa, wb, wc, depth;
            int r;

            if (!(x < x1) || (walk->edge && (uint64_t)column * istep >= walk->view_w)) {
                break;
            }
            if (++looks > most) {
                const float box[4] = {x0, x1, y0, y1};
                *end = WL_NV2A_QUERY_OVER;
                dump_once(*end, walk, a, b, c, step, box, cx0, cy0, looks, most, i, j);
                return 0.0f;
            }
            wa = ((b[0] - sx) * (c[1] - sy) - (c[0] - sx) * (b[1] - sy)) / area;
            wb = ((c[0] - sx) * (a[1] - sy) - (a[0] - sx) * (c[1] - sy)) / area;
            wc = 1.0f - wa - wb;
            if (wa < 0.0f || wb < 0.0f || wc < 0.0f) {
                continue;
            }
            depth = wa * a[2] + wb * b[2] + wc * c[2];
            if (depth != depth) {
                continue; // (a corner's depth not a number, or infinite against a weight of 0: passes nothing)
            }
            depth = depth < 0.0f ? 0.0f : depth > 1.0f ? 1.0f : depth;
            r = cell(user, x, y, depth);
            if (r < 0) {
                *end = WL_NV2A_QUERY_UNREADABLE;
                return 0.0f;
            }
            if (r > 0) {
                passed += step * step;
            }
        }
    }
    return passed;
}
