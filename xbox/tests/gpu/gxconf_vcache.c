// SPDX-License-Identifier: MIT
// GX's vertex cache and the made ring (gxconf_vcache.h): a recorded gxfifo_10 slab as conformance cases. GX reads an
// indexed attribute through its vertex cache (32-byte lines, kept until replaced or GX_InvVtxCache), which the
// host's software GX does not have: a line GX read, written again by the processor and read again with no
// invalidate in between, is drawn as it was on the console and as it is now on the host. nv2a_gx.c's made ring
// relies on a lap of the ring evicting every line (made_place), but the transform unit's flush strip
// (gx_direct_wii.c: eight vertices of index 0 before many primitives) kept slot 0's lines the most recently used:
// each lap's first draw read vertex 0 as the last lap left it.
//
// The four cases, each a triangle from one array of 80-byte slots (the ring's stride of the slab's draw), screen
// space through the orthographic projection, its last corner written again between two draws:
//   vcache_stale: the flush strip reads slot 0 (an old corner), slot 0 is written again (the new corner), the
//     triangle 0, 1, 2 is drawn: the console's from the old corner, the host's from the new;
//   vcache_stale_inv: the same with GX_InvVtxCache before the triangle (wl_gx_direct_arrays_changed): both the new;
//   vcache_lap_slot0: the ring's lap, as before the fix (the switch ringzeroold): the old triangle 0, 1, 2 drawn
//     off the window, then a strip of 512 other lines (16 KB, twice GX's vertex cache: the lap's reads), the flush
//     strip between each 64 of them as before primitives; the corners written again and the triangle drawn: the
//     strips kept slot 0's lines, so the console draws the old corner;
//   vcache_lap_reserved: the same with the ring's reserve (MADE_RESERVE): slot 0 zero and never written, the
//     triangle at slots 2, 3, 4 (past the reserve's 128 bytes): the lap evicted them, both draw the new corners.
#include "xbox/tests/gpu/gxconf_vcache.h"

#include <stdlib.h>
#include <string.h>

#include "wl/base/endian.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/platform.h"
#include "wl/platform/tev.h"
#include "xbox/gpu/nv2a_gx.h"

enum {
    STRIDE = 80,      // the slab draw's slot (gxfifo_10 draw 167)
    SLOTS = 8,        // the case's array: the strip's slot 0 and the triangle's
    LAP_LINES = 512,  // the lap's other lines: 16 KB of 32-byte elements
    LAP_EVERY = 64,   // a flush strip each so many of them
    RESERVE_SLOT = 2  // the first slot past the ring's reserve of 128 bytes at this stride
};

static uint8_t *g_slots, *g_lap;

static bool arrays(void) {
    if (g_slots == NULL) {
        g_slots = aligned_alloc(32, SLOTS * STRIDE);
        g_lap = aligned_alloc(32, LAP_LINES * 32u);
    }
    return g_slots != NULL && g_lap != NULL;
}

// a slot's position: pixel (x, y) at depth 0.5, (x, y, d - 1) as the orthographic draws send it (big-endian floats)
static void slot(unsigned i, float x, float y) {
    uint8_t *p = g_slots + i * STRIDE;
    const float v[3] = {x, y, -0.5f};
    unsigned k;

    for (k = 0; k < 3u; k++) {
        uint32_t w;

        memcpy(&w, &v[k], 4);
        wl_wr_be32(p + 4u * k, w);
    }
}

static void commit(uint8_t *memory, size_t bytes) {
    wl_gpu_buffer_commit(memory, bytes);
}

// gxconf.c's state for a draw over the 640 x 480 picture (setup's: depth written, test always, the vertex colour),
// the orthographic projection, and a layout of the position by index and colour 0 sent
static void setup(void) {
    WlGxDirectLayout l;
    WlTevProgram tev;
    float m[4][4];

    wl_gx_direct_begin();
    wl_gx_direct_viewport(0.0f, 0.0f, 640.0f, 480.0f);
    wl_gx_direct_scissor(0, 0, 640, 480);
    wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    wl_gx_direct_zmode(true, WL_GX_ALWAYS, true);
    wl_gx_direct_zcompare_early(true);
    wl_gx_direct_alpha_compare(WL_GX_ALWAYS, 0);
    wl_gx_direct_color_update(true, true);
    wl_gx_direct_cull(WL_GX_CULL_NONE);
    memset(&l, 0, sizeof l);
    l.colors = 1;
    l.indexed = 1u << WL_GX_DIRECT_ARRAY_POSITION;
    wl_gx_direct_layout(&l);
    wl_tev_recipe(&tev, WL_GX_RECIPE_VERTEX_COLOR);
    wl_tev_apply_unchecked(&tev);
    wl_nv2a_gx_projection_matrix(false, false, 0.0f, 0.0f, 0.0f, 640.0f, 480.0f, m);
    wl_gx_direct_projection((const float (*)[4])m, true);
}

// a primitive of `n` vertices at indices from[0..n) (from NULL: all `index`), each the colour rgba
static void indexed(WlGxDirectPrim prim, const uint16_t *from, uint16_t index, unsigned n, uint32_t rgba) {
    unsigned i;

    wl_gx_direct_primitive_begin(prim, n);
    for (i = 0; i < n; i++) {
        wl_gx_direct_vertex_index(from != NULL ? from[i] : index, &rgba, 1);
    }
    wl_gx_direct_primitive_end();
}

// the transform unit's flush strip as gx_direct_wii.c sends it: eight vertices, every indexed attribute index 0
static void flush_strip(void) {
    indexed(WL_GX_DIRECT_TRIANGLE_STRIP, NULL, 0, 8, 0xFFFFFFFFu);
}

// GX past everything sent (its reads of the slots done) before the processor writes them again
static void gx_past(void) {
    (void)wl_gx_fence_wait(wl_gx_fence());
}

// the stale case and its invalidated form
static void stale(bool invalidate) {
    static const uint16_t tri[3] = {0, 1, 2};

    if (!arrays()) {
        return;
    }
    setup();
    memset(g_slots, 0, SLOTS * STRIDE);
    slot(0, 600.0f, 40.0f); // (the old corner)
    slot(1, 340.0f, 120.0f);
    slot(2, 120.0f, 400.0f);
    commit(g_slots, SLOTS * STRIDE);
    wl_gx_direct_arrays_changed(); // (no line of an earlier case's left in GX's cache)
    wl_gx_direct_array(WL_GX_DIRECT_ARRAY_POSITION, g_slots, STRIDE);
    flush_strip();
    gx_past();
    slot(0, 120.0f, 120.0f); // (the new corner)
    commit(g_slots, SLOTS * STRIDE);
    if (invalidate) {
        wl_gx_direct_arrays_changed();
    }
    indexed(WL_GX_DIRECT_TRIANGLES, tri, 0, 3, 0x00FF00FFu);
}

void wlt_gxconf_vcache_stale(void) {
    stale(false);
}

void wlt_gxconf_vcache_stale_inv(void) {
    stale(true);
}

// the lap: the triangle at slots first .. first + 2 drawn off the window, 512 other lines read with the flush
// strip among them, the triangle's corners written again on the window and it drawn
static void lap(unsigned first) {
    static uint16_t lines[LAP_EVERY];
    const uint16_t tri[3] = {(uint16_t)first, (uint16_t)(first + 1u), (uint16_t)(first + 2u)};
    unsigned i, k;

    if (!arrays()) {
        return;
    }
    setup();
    memset(g_slots, 0, SLOTS * STRIDE);
    slot(first, -200.0f, -200.0f); // (the old triangle, off the window)
    slot(first + 1u, -150.0f, -200.0f);
    slot(first + 2u, -200.0f, -150.0f);
    commit(g_slots, SLOTS * STRIDE);
    // (the lap's other lines: every element the same point, nothing drawn)
    for (i = 0; i < LAP_LINES; i++) {
        uint8_t *p = g_lap + 32u * i;

        memset(p, 0, 32);
        wl_wr_be32(p, 0xC3480000u);     // -200.0f
        wl_wr_be32(p + 4, 0xC3480000u); // -200.0f
        wl_wr_be32(p + 8, 0xBF000000u); // -0.5f
    }
    commit(g_lap, LAP_LINES * 32u);
    wl_gx_direct_arrays_changed(); // (no line of an earlier case's left in GX's cache)
    wl_gx_direct_array(WL_GX_DIRECT_ARRAY_POSITION, g_slots, STRIDE);
    flush_strip();
    indexed(WL_GX_DIRECT_TRIANGLES, tri, 0, 3, 0xFF0000FFu);
    for (i = 0; i < LAP_LINES; i += LAP_EVERY) {
        wl_gx_direct_array(WL_GX_DIRECT_ARRAY_POSITION, g_lap, 32);
        for (k = 0; k < LAP_EVERY; k++) {
            lines[k] = (uint16_t)(i + k);
        }
        indexed(WL_GX_DIRECT_TRIANGLE_STRIP, lines, 0, LAP_EVERY, 0xFF0000FFu);
        wl_gx_direct_array(WL_GX_DIRECT_ARRAY_POSITION, g_slots, STRIDE);
        flush_strip();
    }
    gx_past();
    slot(first, 120.0f, 120.0f);
    slot(first + 1u, 340.0f, 120.0f);
    slot(first + 2u, 120.0f, 400.0f);
    commit(g_slots, SLOTS * STRIDE);
    flush_strip();
    indexed(WL_GX_DIRECT_TRIANGLES, tri, 0, 3, 0x00FF00FFu);
}

void wlt_gxconf_vcache_lap_slot0(void) {
    lap(0);
}

void wlt_gxconf_vcache_lap_reserved(void) {
    lap(RESERVE_SLOT);
}
