// SPDX-License-Identifier: MIT
// xbox/gpu/nv2a_geocheck: the geometry's checks, each fault planted and found by kind (the GX backend on the
// host's recorder, every draw, batch and lookup sampled): the begin/end rules (a primitive the NV2A has not, a
// begin inside a begin, a vertex outside, a list's vertices left over, too few for one primitive), an index
// outside the draw's bounds, an array past its vertex DMA's limit and one outside guest RAM, a constant the
// program reads NaN, an input NaN, a program's position NaN, a screen-space vertex far outside the viewport, a
// made vertex GX reads that is not the vertex made again, a kept vertex array gone stale; and clean frames with
// no fault at all.
#include <math.h>
#include <string.h>

#include "greatest.h"
#include "nv2a_test_util.h"
#include "nv2a_frames.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/host/gx_host.h"
#include "wl/platform/host/tev_host.h"
#include "xbox/gpu/nv2a_geocheck.h"
#include "xbox/gpu/nv2a_gx.h"
#include "xbox/gpu/nv2a_vcache.h"

static WlNv2aGx *g_gx;

static WlNv2a *gx_device(TGuest *g) {
    WlNv2aBackend backend;

    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_host_tev_reset();
    wl_host_gx_clear_counters();
    g_gx = wl_nv2a_gx_create(NULL);
    if (g_gx == NULL) {
        return NULL;
    }
    wl_nv2a_gx_backend(g_gx, &backend);
    if (t_create(g, &backend) == NULL) {
        return NULL;
    }
    wl_nv2a_gx_attach(g_gx, g->dev);
    t_setup_3d(g);
    f_frame_setup(g);
    // (every draw, batch and lookup checked)
    wl_nv2a_geocheck_reset(true, 1);
    return g->dev;
}

static void gx_done(TGuest *g) {
    wl_nv2a_gx_destroy(g_gx);
    g_gx = NULL;
    t_destroy(g);
    wl_gx_shutdown();
}

static uint32_t faults(WlNv2aGeoKind kind) {
    WlNv2aGeoCounts c;

    wl_nv2a_geocheck_counts(&c);
    return c.faults[kind];
}

static uint32_t all_faults(void) {
    WlNv2aGeoCounts c;
    uint32_t total = 0;
    unsigned kind;

    wl_nv2a_geocheck_counts(&c);
    for (kind = 0; kind < WL_NV2A_GEO_KINDS; kind++) {
        total += c.faults[kind];
    }
    return total;
}

static void triangle(TGuest *g, float z) {
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(g, 0, 0, z, 1, 0, 0, 0xFF0000FFu);
    f_vertex(g, 1, 1, z * 2, 1, 1, 0, 0xFF0000FFu);
    f_vertex(g, -1, 1, z * 2, 1, 0, 1, 0xFF0000FFu);
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, 0);
}

TEST clean_draws_have_no_fault(void) {
    TGuest g;
    WlNv2aGeoCounts c;

    ASSERT(gx_device(&g) != NULL);
    f_program(&g, 0, f_screen_program, 3);
    f_quad(&g, 100, 100, 200, 200, 0.5f, 0xFF00FF00u);
    f_perspective(&g);
    triangle(&g, 2);
    t_kick(&g);
    wl_nv2a_geocheck_counts(&c);
    ASSERT_EQ(2u, c.draws);
    ASSERT_EQ(2u, c.sampled_draws);
    ASSERT(c.vertices_run >= 4u);
    ASSERT(c.made_compared >= 2u);
    ASSERT(c.made_positions >= 7u);
    ASSERT(c.constant_checks >= 2u);
    ASSERT_EQ(0u, all_faults());
    gx_done(&g);
    PASS();
}

// the begin/end rules: XDK 3911's D3DPRIMITIVETYPE counts (a triangle list 3n vertices, a line list 2n), what
// the NV2A takes between SET_BEGIN_END's begin and its end
TEST begin_end_faults_by_kind(void) {
    TGuest g;

    ASSERT(gx_device(&g) != NULL);
    f_perspective(&g);
    // four vertices of a triangle list: one left over
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(&g, 0, 0, 2, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 1, 1, 4, 1, 1, 0, 0xFFFFFFFFu);
    f_vertex(&g, -1, 1, 4, 1, 0, 1, 0xFFFFFFFFu);
    f_vertex(&g, -1, -1, 4, 1, 0, 1, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_PRIM_PARTIAL));
    // one vertex of a line list: no line
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_LINES);
    f_vertex(&g, 0, 0, 2, 1, 0, 0, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_PRIM_SHORT));
    // a vertex outside any begin/end
    f_vertex(&g, 0, 0, 2, 1, 0, 0, 0xFFFFFFFFu);
    t_kick(&g);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_PRIM_OUTSIDE));
    // a begin inside a begin
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_PRIM_NESTED));
    // a primitive the NV2A has not
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 12);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_PRIM_UNKNOWN));
    // a strip of any count past its first is whole
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLE_STRIP);
    f_vertex(&g, 0, 0, 2, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 1, 1, 4, 1, 1, 0, 0xFFFFFFFFu);
    f_vertex(&g, -1, 1, 4, 1, 0, 1, 0xFFFFFFFFu);
    f_vertex(&g, -1, -1, 4, 1, 0, 1, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT_EQ(5u, all_faults());
    gx_done(&g);
    PASS();
}

// a constant the program reads NaN: the constant counted when it is loaded and drawn with, the program's clip
// position NaN, and the made position GX would read NaN
TEST a_nan_constant_its_position_and_the_made_words(void) {
    TGuest g;

    ASSERT(gx_device(&g) != NULL);
    f_perspective(&g);
    f_constant(&g, 97, 0, NAN, 0, 0);
    triangle(&g, 2);
    t_kick(&g);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_CONSTANT));
    ASSERT(faults(WL_NV2A_GEO_OUTPUT) >= 1u);
    ASSERT(faults(WL_NV2A_GEO_MADE_POSITION) >= 1u);
    gx_done(&g);
    PASS();
}

// a program reading by a0: the rows its a0 range reaches checked (wl_xbox_vsh_a0_range), not every row. a0 from
// c[10].x = 3, so c[a0 + 20] reaches c[23] alone: a NaN in c[40] is no fault, one in c[23] is
static const uint32_t k_relative_program[][4] = {
    {0x00000000, 0x01AD4000, 0x0C36006C, 0x00000000}, // arl a0.x, c[10].x
    {0x00000000, 0x00EC001B, 0x0836186C, 0x0000F800}, // dp4 oPos, v0, c[0]
    {0x00000000, 0x002E801B, 0x0C36006C, 0x0000F81A}, // mov oD0, c[a0+20]
    {0x00000000, 0x0020121B, 0x0836006C, 0x0000F849}, // mov oT0, v9
};

TEST a_relative_program_checks_the_rows_a0_reaches(void) {
    TGuest g;
    WlNv2aGeoCounts c;

    ASSERT(gx_device(&g) != NULL);
    f_program(&g, 8, k_relative_program, 4);
    f_constant(&g, 96, 0.001f, 0.001f, 0.001f, 0.0f);
    f_constant(&g, 96 + 10, 3.0f, 0.0f, 0.0f, 0.0f);
    f_constant(&g, 96 + 23, 0.5f, 0.5f, 0.5f, 1.0f);
    f_constant(&g, 96 + 40, 0.0f, NAN, 0.0f, 0.0f);
    triangle(&g, 2);
    t_kick(&g);
    ASSERT_EQ(0u, faults(WL_NV2A_GEO_CONSTANT));
    wl_nv2a_geocheck_counts(&c);
    ASSERT(c.a0_bounded >= 1u);
    ASSERT_EQ(0u, c.a0_unbounded);
    f_constant(&g, 96 + 23, 0.5f, 0.5f, NAN, 1.0f);
    triangle(&g, 2);
    t_kick(&g);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_CONSTANT));
    gx_done(&g);
    PASS();
}

// a screen-space vertex a million pixels out (a shard's corner): the program's run and the made words both
TEST a_far_screen_vertex_is_a_shard(void) {
    TGuest g;

    ASSERT(gx_device(&g) != NULL);
    f_program(&g, 0, f_screen_program, 3);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(&g, 100, 100, 1000, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 1.0e6f, 100, 1000, 1, 1, 0, 0xFFFFFFFFu);
    f_vertex(&g, 100, 200, 1000, 1, 0, 1, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_FAR));
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_MADE_POSITION));
    ASSERT_EQ(0u, faults(WL_NV2A_GEO_OUTPUT));
    gx_done(&g);
    PASS();
}

TEST a_nan_input_is_found_in_the_vertex(void) {
    TGuest g;

    ASSERT(gx_device(&g) != NULL);
    f_program(&g, 0, f_screen_program, 3);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(&g, 100, 100, 1000, 1, NAN, 0, 0xFFFFFFFFu);
    f_vertex(&g, 200, 100, 1000, 1, 1, 0, 0xFFFFFFFFu);
    f_vertex(&g, 100, 200, 1000, 1, 0, 1, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_INPUT));
    gx_done(&g);
    PASS();
}

// a made vertex GX reads changed after it was made (a slot written over, a fused form gone wrong): its words
// against the vertex made again from the guest's bytes
static void bump_x(uint32_t *words, unsigned count) {
    float x;

    (void)count;
    memcpy(&x, &words[0], sizeof x);
    x += 100.0f;
    memcpy(&words[0], &x, sizeof x);
}

TEST a_made_vertex_not_the_vertex_made_again(void) {
    TGuest g;
    WlNv2aGeoCounts c;

    ASSERT(gx_device(&g) != NULL);
    f_perspective(&g);
    wl_nv2a_geocheck_made_hook = bump_x;
    triangle(&g, 2);
    t_kick(&g);
    wl_nv2a_geocheck_made_hook = NULL;
    wl_nv2a_geocheck_counts(&c);
    ASSERT_EQ(1u, c.made_compared);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_MADE));
    triangle(&g, 2);
    t_kick(&g);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_MADE));
    gx_done(&g);
    PASS();
}

// ---- a draw GX's transform unit makes (its inputs sent as words: the vertex cache off) ---------------------
// the clip program with its coordinate moved and scaled: oT0 = v9 * c[4] + c[5], affine in v9, which the
// transform unit makes with a stage matrix from the s, t sent as they are
static const uint32_t g_clip_texture_matrix[][4] = {
    {0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000}, // dp4 r12.x, v0, c[0]
    {0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000}, // dp4 r12.y, v0, c[1]
    {0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000}, // dp4 r12.z, v0, c[2]
    {0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000}, // dp4 r12.w, v0, c[3]
    {0x00000000, 0x0600001B, 0x003603FF, 0x10180000}, // ircc r1.x, r12.w
    {0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000}, // mul r12.xyz, r12, r1.x
    {0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000}, // mov r2, c[-37]
    {0x00000000, 0x0087401B, 0xC436186C, 0x9000E800}, // mad oPos.xyz, r12, c[-38], r2
    {0x00000000, 0x0020061B, 0x0836006C, 0x0000F818}, // mov oD0, v3
    {0x00000000, 0x002CA01B, 0x0C36006C, 0x0F300000}, // mov r3, c[5]
    {0x00000000, 0x008C921B, 0x0836186C, 0xD000F849}, // mad oT0, v9, c[4], r3
};

enum { XF_ARRAY = 0x70000, XF_VERTICES = 6 };

// two triangles from the arrays (position F3, colour D3DCOLOR, coordinate F2: 24 bytes a vertex) by the
// program above
static void xf_draw(TGuest *g) {
    static const float corners[XF_VERTICES][3] = {{-1.7f, -0.6f, 1.4f}, {3.1f, -0.9f, 5.9f}, {-2.9f, 2.1f, 4.3f},
                                                  {-3.1f, -2.2f, 2.5f}, {4.4f, -2.9f, 5.1f}, {0.3f, 3.3f, 3.9f}};
    unsigned v;

    f_perspective(g);
    f_program(g, 8, g_clip_texture_matrix, 11);
    f_constant(g, 100, 2.0f, -3.0f, 0.0f, 0.0f);
    f_constant(g, 101, 0.25f, 0.5f, 0.0f, 1.0f);
    for (v = 0; v < XF_VERTICES; v++) {
        uint32_t at = XF_ARRAY + 24u * v;

        t_w32(g, at, t_f(corners[v][0]));
        t_w32(g, at + 4, t_f(corners[v][1]));
        t_w32(g, at + 8, t_f(corners[v][2]));
        t_w32(g, at + 12, 0xFF000000u | (v * 40u) << 16 | (255u - v * 40u) << 8 | 0x60u);
        t_w32(g, at + 16, t_f((float)(v % 3) * 0.5f));
        t_w32(g, at + 20, t_f((float)(v % 2) + 0.125f));
    }
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_FORMAT, 24u << 8 | 3u << 4 | WL_NV2A_VTX_F);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET, XF_ARRAY);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_FORMAT + 4 * 3, 24u << 8 | 4u << 4 | WL_NV2A_VTX_UB_D3D);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET + 4 * 3, XF_ARRAY + 12);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_FORMAT + 4 * 9, 24u << 8 | 2u << 4 | WL_NV2A_VTX_F);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET + 4 * 9, XF_ARRAY + 16);
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    t_m1(g, WL_NV2A_K_DRAW_ARRAYS, (uint32_t)(XF_VERTICES - 1) << 24);
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(g);
}

// the made vertex's coordinate word changed (its s: word 4, after the position and the colour)
static void bump_s(uint32_t *words, unsigned count) {
    float s;

    (void)count;
    memcpy(&s, &words[4], sizeof s);
    s += 100.0f;
    memcpy(&words[4], &s, sizeof s);
}

// A draw the transform unit makes sends its inputs as they are, not the program's coordinates: no fault (the
// check once compared the s, t sent with the program's, "made 2383" on the console with the vertex cache off). A
// word changed after it was made is found against the inputs (made) and in what the unit makes of it (made_xf);
// the position alone against the inputs only (the coordinate's source is v9)
TEST a_transform_unit_draw_against_its_inputs_and_matrices(void) {
    TGuest g;
    WlNv2aGeoCounts c;
    WlNv2aGxStats gs;

    ASSERT(gx_device(&g) != NULL);
    xf_draw(&g);
    wl_nv2a_gx_stats(g_gx, &gs);
    ASSERT_EQ(1u, gs.xf_why_draws[WL_NV2A_GX_XF_SENT_SOURCE]);
    wl_nv2a_geocheck_counts(&c);
    ASSERT_EQ(1u, c.made_xf_compared);
    ASSERT_EQ(c.made_compared, c.made_xf_compared);
    ASSERT_EQ(0u, all_faults());
    wl_nv2a_geocheck_made_hook = bump_s;
    xf_draw(&g);
    wl_nv2a_geocheck_made_hook = bump_x;
    xf_draw(&g);
    wl_nv2a_geocheck_made_hook = NULL;
    ASSERT_EQ(2u, faults(WL_NV2A_GEO_MADE));
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_MADE_XF));
    gx_done(&g);
    PASS();
}

// arrays: one past its vertex DMA's limit (DMA B, the notifiers' page: 0x8000, limit 0xFFF), one outside the
// guest's RAM (its current value read)
TEST arrays_past_their_limit_or_outside_ram(void) {
    TGuest g;
    unsigned i;

    ASSERT(gx_device(&g) != NULL);
    f_perspective(&g);
    for (i = 0; i < 3; i++) {
        t_w32(&g, 0x8FF0u + 12u * i, t_f(i == 1 ? 1.0f : 0.0f));
        t_w32(&g, 0x8FF4u + 12u * i, t_f(i == 2 ? 1.0f : 0.0f));
        t_w32(&g, 0x8FF8u + 12u * i, t_f(2.0f));
    }
    t_m1(&g, WL_NV2A_K_SET_CONTEXT_DMA_VERTEX_B, 0xD0000001u);
    t_m1(&g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_FORMAT, 12u << 8 | 3u << 4 | WL_NV2A_VTX_F);
    t_m1(&g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET, 0x80000000u | 0xFF0u);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    t_m1(&g, WL_NV2A_K_DRAW_ARRAYS, (2u << 24) | 0u);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_ARRAY_LIMIT));
    ASSERT_EQ(0u, faults(WL_NV2A_GEO_ARRAY_MISSING));
    // (DMA A over RAM, 4 MiB, which the device mirrors: an array running past its end, counted as missing alone)
    t_m1(&g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET, T_RAM - 16u);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    t_m1(&g, WL_NV2A_K_DRAW_ARRAYS, (2u << 24) | 0u);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_ARRAY_MISSING));
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_ARRAY_LIMIT));
    gx_done(&g);
    PASS();
}

// an index outside the bounds the fetch takes the arrays from (the bounds kept while the indices came)
TEST an_index_outside_the_draws_bounds(void) {
    static WlNv2aKelvin k;
    static const uint32_t indices[] = {5, 9, 2};
    WlNv2aDraw draw;

    memset(&k, 0, sizeof k);
    memset(&draw, 0, sizeof draw);
    wl_nv2a_geocheck_reset(true, 1);
    draw.primitive = WL_NV2A_PRIM_TRIANGLES;
    draw.source = WL_NV2A_SOURCE_ARRAYS;
    draw.count = 3;
    draw.indices = indices;
    draw.index_base = 3;
    draw.index_last = 9;
    wl_nv2a_geocheck_draw(NULL, &k, &draw);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_INDEX_BOUNDS));
    draw.index_base = 2;
    wl_nv2a_geocheck_draw(NULL, &k, &draw);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_INDEX_BOUNDS));
    PASS();
}

// a vertex array kept for GX whose source the guest rewrote within the frame (no write watch: checked once a
// frame), against its bytes converted again; and one kept right
TEST a_kept_array_gone_stale(void) {
    TGuest g;
    WlNv2aVCache *cache = calloc(1, sizeof *cache);
    WlNv2aVCacheConfig cfg;
    WlNv2aAttrib a;
    WlNv2aGeoCounts c;
    unsigned v;

    ASSERT(cache != NULL && t_create(&g, NULL) != NULL);
    wl_nv2a_geocheck_reset(true, 1);
    for (v = 0; v < 16; v++) {
        t_w32(&g, 0x20000u + 12u * v, t_f((float)v));
        t_w32(&g, 0x20004u + 12u * v, t_f(1.0f));
        t_w32(&g, 0x20008u + 12u * v, t_f(-1.0f));
    }
    memset(&cfg, 0, sizeof cfg);
    cfg.budget = 1u << 20;
    wl_nv2a_vcache_init(cache, &cfg);
    memset(&a, 0, sizeof a);
    a.phys = 0x20000u;
    a.data = g.ram + a.phys;
    a.stride = 12;
    a.type = WL_NV2A_VTX_F;
    a.size = 3;
    ASSERT(wl_nv2a_vcache_get(cache, g.dev, &a, 0, 15, WL_NV2A_VCACHE_POSITION) != NULL);
    ASSERT_EQ(0u, all_faults());
    t_w32(&g, 0x20000u + 12u * 15u, t_f(99.0f));
    ASSERT(wl_nv2a_vcache_get(cache, g.dev, &a, 0, 15, WL_NV2A_VCACHE_POSITION) != NULL);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_VCACHE));
    wl_nv2a_geocheck_counts(&c);
    ASSERT(c.vcache_compared >= 6u);
    // (the next frame's check finds the source changed and converts it again)
    wl_nv2a_vcache_frame_done(cache);
    ASSERT(wl_nv2a_vcache_get(cache, g.dev, &a, 0, 15, WL_NV2A_VCACHE_POSITION) != NULL);
    ASSERT_EQ(1u, faults(WL_NV2A_GEO_VCACHE));
    wl_nv2a_vcache_clear(cache);
    free(cache);
    t_destroy(&g);
    PASS();
}

// the second conversion agrees with the fetch's own (wl_nv2a_attrib_decode) on every format, to the bit
TEST the_second_decoder_agrees_with_the_fetch(void) {
    static const uint8_t types[] = {WL_NV2A_VTX_UB_D3D, WL_NV2A_VTX_S1, WL_NV2A_VTX_F, WL_NV2A_VTX_UB_OGL,
                                    WL_NV2A_VTX_S32K, WL_NV2A_VTX_CMP};
    uint8_t data[16];
    unsigned t, size, seed = 12345u, round, i;

    for (round = 0; round < 200; round++) {
        for (i = 0; i < sizeof data; i++) {
            seed = seed * 1103515245u + 12345u;
            data[i] = (uint8_t)(seed >> 16);
        }
        // (floats kept finite: a NaN's bits compare unequal as floats)
        for (i = 3; i < sizeof data; i += 4) {
            data[i] &= 0x7Fu;
            data[i] = data[i] > 0x7Eu ? 0x7Eu : data[i];
        }
        for (t = 0; t < sizeof types; t++) {
            for (size = 1; size <= 7; size++) {
                float a[4], b[4];

                if (wl_nv2a_attrib_bytes(types[t], (uint8_t)size) == 0 || (size > 4 && types[t] != WL_NV2A_VTX_F) ||
                    (size > 4 && size < 7)) {
                    continue;
                }
                wl_nv2a_attrib_decode(types[t], (uint8_t)size, data, a);
                wl_nv2a_geocheck_decode(types[t], (uint8_t)size, data, b);
                ASSERT_MEM_EQ(a, b, sizeof a);
            }
        }
    }
    ASSERT(wl_nv2a_geocheck_words_near(0x3F800000u, 0x3F800001u));
    ASSERT(wl_nv2a_geocheck_words_near(0xFF8040C0u, 0xFE8142C1u));
    ASSERT_FALSE(wl_nv2a_geocheck_words_near(0x3F800000u, 0x40000000u));
    PASS();
}

TEST off_counts_nothing(void) {
    TGuest g;
    WlNv2aGeoCounts c;

    ASSERT(gx_device(&g) != NULL);
    wl_nv2a_geocheck_reset(false, 1);
    f_perspective(&g);
    f_constant(&g, 97, 0, NAN, 0, 0);
    triangle(&g, 2);
    t_kick(&g);
    wl_nv2a_geocheck_counts(&c);
    ASSERT_EQ(0u, c.draws);
    ASSERT_EQ(0u, all_faults());
    wl_nv2a_geocheck_reset(true, 0);
    gx_done(&g);
    PASS();
}

SUITE(geocheck_suite) {
    RUN_TEST(clean_draws_have_no_fault);
    RUN_TEST(begin_end_faults_by_kind);
    RUN_TEST(a_nan_constant_its_position_and_the_made_words);
    RUN_TEST(a_relative_program_checks_the_rows_a0_reaches);
    RUN_TEST(a_far_screen_vertex_is_a_shard);
    RUN_TEST(a_nan_input_is_found_in_the_vertex);
    RUN_TEST(a_made_vertex_not_the_vertex_made_again);
    RUN_TEST(a_transform_unit_draw_against_its_inputs_and_matrices);
    RUN_TEST(arrays_past_their_limit_or_outside_ram);
    RUN_TEST(an_index_outside_the_draws_bounds);
    RUN_TEST(a_kept_array_gone_stale);
    RUN_TEST(the_second_decoder_agrees_with_the_fetch);
    RUN_TEST(off_counts_nothing);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(geocheck_suite);
    GREATEST_MAIN_END();
}
