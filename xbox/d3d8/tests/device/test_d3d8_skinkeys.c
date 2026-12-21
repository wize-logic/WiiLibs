// SPDX-License-Identifier: MIT
// A skinned draw of more keys than the matrix palette's table (program.c skin_blend_plan, skinkeys): Halo's way of
// weighting each vertex between two nodes by its own weight makes a limb's keys its weights. Such a draw's position is
// blended by the processor from each node pair's rows (probed at the weights 0 and 1), GX's palette one matrix, its
// colour 0 lit by GX from each vertex's blended normal: within GX's rounding of the processor's; with the switch
// d3d8skinkeysold (wl_d3d8_set_skinkeys_old) the processor's, to the bit as a skinned program's with d3d8skinold; a
// position not affine in the weight (the weight squared) stays the processor's; a blend of nodes apart (its normal
// shorter) is lit by GX from the normal made of unit length (an approximation), of nodes far apart (shorter than
// D3D8_SKW_LIT_LOOSE allows) by the processor; an orthographic draw (a shadow's) is blended too. Synthetic scenes (bench_vsh_programs.inc's skinweights and
// skinsquare), drawn by wl/gxsoft.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "wl/base/endian.h"
#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/platform.h"
#include "xbox/d3d8/d3d8.h"
#include "xbox/d3d8/device/device.h"

enum { BASE = 0x10000u, ARENA = 0x100000u, W = 640, H = 480, VB = BASE + 0x1000u, IB = BASE + 0x40000u };
enum { COLS = 24, ROWS = 18, VERTICES = COLS * ROWS, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32, KEPT = 256 };
// (bench_vsh_programs.inc's programs in order: rigid, skinned, reflect, skincube, posgen, skinlit, rigidlit, skinshiny,
// envlit, particles, skinweights, skinsquare)
enum { SKINWEIGHTS = 10, SKINSQUARE = 11 };
enum { NEW, KEYSOLD, SKINOLD };

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

static uint8_t *g_arena;
static uint8_t g_frame[W * H * 4], g_before[W * H * 4];
static WlGxDirectVertex g_kept[KEPT], g_kept_before[KEPT];
static WlD3d8Device *g_dev;
static WlD3d8VertexShader *g_vs;
static bool g_ortho; // (c[0..3] an orthographic projection, a shadow's into its texture: w 1 at every vertex)

static void *arena_ptr(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx;
    if (va < BASE || va - BASE > ARENA || bytes > ARENA - (va - BASE)) {
        return NULL;
    }
    return g_arena + (va - BASE);
}

static void putf(uint32_t va, float f) {
    uint32_t u;

    memcpy(&u, &f, sizeof u);
    wl_wr_le32(g_arena + (va - BASE), u);
}

static const uint32_t *program(unsigned n, uint32_t *words) {
    const uint32_t *p = g_programs;

    while (n-- > 0) {
        p += 1u + 4u * (p[0] >> 16);
    }
    *words = 1u + 4u * (p[0] >> 16);
    return p;
}

static uint32_t packed(float x, float y, float z) {
    int32_t a = (int32_t)lroundf(x * 1023.0f), b = (int32_t)lroundf(y * 1023.0f), c = (int32_t)lroundf(z * 511.0f);

    return ((uint32_t)a & 0x7FFu) | ((uint32_t)b & 0x7FFu) << 11 | ((uint32_t)c & 0x3FFu) << 22;
}

// the grid: v0 FLOAT3 (x -2..2, y -1.5..1.5, z 4..8 down the rows), v1 FLOAT2 (two nodes' first rows: nodes 0 and 1
// in the top half, 1 and 2 below), v2 NORMPACKED3 (a unit normal turning across the grid), v3 FLOAT1 (each vertex's
// own weight of the first node, 0..1 across the grid: 432 keys of two pairs), v4 NORMSHORT2; a triangle list over it
static void grid(void) {
    uint32_t r, c, k = 0, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            float a = 2.5f * (float)c / (COLS - 1) - 1.25f, b = 1.6f * (float)r / (ROWS - 1) - 0.8f;
            float n[3] = {sinf(a) * cosf(b), sinf(b), -cosf(a) * cosf(b)};
            uint32_t node = r < ROWS / 2 ? 0u : 1u;

            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1));
            putf(va + 4, -1.5f + 3.0f * (float)r / (ROWS - 1));
            putf(va + 8, 4.0f + 4.0f * (float)r / (ROWS - 1));
            putf(va + 12, (float)(3u * node));
            putf(va + 16, (float)(3u * node + 3u));
            wl_wr_le32(g_arena + (va + 20 - BASE), packed(n[0], n[1], n[2]));
            putf(va + 24, (float)(r * COLS + c) / (float)(VERTICES - 1));
            wl_wr_le16(g_arena + (va + 28 - BASE), (uint16_t)(c * 1000u));
            wl_wr_le16(g_arena + (va + 30 - BASE), (uint16_t)(r * 1000u));
        }
    }
    for (r = 0; r + 1 < ROWS; r++) {
        for (c = 0; c + 1 < COLS; c++) {
            uint16_t a = (uint16_t)(r * COLS + c), b = (uint16_t)(a + 1), d = (uint16_t)(a + COLS), e = (uint16_t)(d + 1);
            const uint16_t tri[6] = {a, b, d, b, e, d};
            uint32_t i;

            for (i = 0; i < 6; i++, k++) {
                wl_wr_le16(g_arena + (IB - BASE) + 2u * k, tri[i]);
            }
        }
    }
}

// c[0..3] a perspective turned a little about y; c[5] the ambient, c[7] (0, 0, 0, 1), c[8] and c[9] light 0, c[26]
// and c[27] light 1, c[29] (0, the normal's scale 1, the back term, 0), c[30..38] three nodes' rows, each turned by
// `turn` radians about z (the eye's axis: the grid stays in view) more than the one before
static void constants(float turn) {
    const float q = 100.0f / 99.9f, s = 0.2f, k = 0.98f;
    const float m[4][4] = {{k, 0, s, 0.3f}, {0, 1, 0, 0}, {-s * q, 0, k * q, 0.4f * q}, {-s, 0, k, 0.5f}};
    const float o[4][4] = {{0.4f, 0, 0.05f, 0.1f}, {0, 0.5f, 0, 0}, {0, 0, 0.05f, 0.4f}, {0, 0, 0, 1.0f}};
    const float c5[4] = {0.2f, 0.15f, 0.1f, 1.0f}, c7[4] = {0, 0, 0, 1};
    const float c8[2][4] = {{0.3f, -0.5f, 0.8f, 0}, {0.7f, 0.6f, 0.5f, 0}};
    const float c26[4][4] = {{-0.6f, 0.2f, -0.2f, 0}, {0.2f, 0.25f, 0.3f, 0}, {0.5f, 0.5f, 0.5f, 0.5f}, {0, 1.0f, 0.4f, 0}};
    float nodes[9][4];
    unsigned n;

    wl_d3d8_set_vertex_shader_constant(g_dev, 0, g_ortho ? &o[0][0] : &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(g_dev, 5, c5, 1);
    wl_d3d8_set_vertex_shader_constant(g_dev, 7, c7, 1);
    wl_d3d8_set_vertex_shader_constant(g_dev, 8, &c8[0][0], 2);
    wl_d3d8_set_vertex_shader_constant(g_dev, 26, &c26[0][0], 4);
    memset(nodes, 0, sizeof nodes);
    for (n = 0; n < 3; n++) {
        float t = turn * (float)n;

        nodes[3 * n][0] = cosf(t);
        nodes[3 * n][1] = -sinf(t);
        nodes[3 * n + 1][0] = sinf(t);
        nodes[3 * n + 1][1] = cosf(t);
        nodes[3 * n + 2][2] = 1.0f;
        nodes[3 * n][3] = 0.05f * (float)n;
        nodes[3 * n + 1][3] = -0.03f * (float)n;
    }
    wl_d3d8_set_vertex_shader_constant(g_dev, 30, &nodes[0][0], 9);
}

// the program's grid drawn once (mode: NEW, KEYSOLD the switch d3d8skinkeysold, SKINOLD d3d8skinold) into g_frame,
// the first vertices GX took into g_kept
static void draw(unsigned which, unsigned mode, float turn, WlD3d8DrawStats *st) {
    static const uint32_t decl[] = {0x20000000u,      0x40320000u | 0, 0x40220000u | 1, 0x40160000u | 2,
                                    0x40120000u | 3, 0x40210000u | 4, 0xFFFFFFFFu};
    WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};
    uint32_t words;
    const uint32_t *function = program(which, &words);

    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    (void)wl_d3d8_create(&cfg, &g_dev);
    wl_d3d8_set_skinkeys_old(mode == KEYSOLD);
    wl_d3d8_set_rigidskin_old(true); // (the exact blend: rigidskin's approximation test_d3d8_rigidskin's)
    wl_d3d8_set_skin_old(g_dev, mode == SKINOLD);
    g_vs = NULL;
    (void)wl_d3d8_create_vertex_shader(g_dev, decl, sizeof decl / sizeof decl[0], function, words, &g_vs);
    wl_d3d8_set_vertex_shader(g_dev, g_vs);
    wl_d3d8_set_viewport(g_dev, &vp);
    wl_d3d8_set_stream_source(g_dev, 0, VB, STRIDE);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZWRITEENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZFUNC, 0x203u); // LESSEQUAL
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG1, 0); // DIFFUSE
    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    grid();
    constants(turn);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
    memcpy(g_kept, wl_host_gx_direct()->vertices, sizeof g_kept);
    wl_d3d8_present(g_dev);
    (void)wl_d3d8_read_frame(g_dev, g_frame, W, H);
    wl_d3d8_draw_stats(g_dev, st);
    wl_d3d8_set_vertex_shader(g_dev, NULL);
    wl_d3d8_delete_vertex_shader(g_dev, g_vs);
    wl_d3d8_destroy(g_dev);
    wl_d3d8_set_skinkeys_old(false);
    wl_d3d8_set_rigidskin_old(false);
    g_dev = NULL;
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(g_arena);
    g_arena = NULL;
}

// pixels of g_frame that differ from g_before by more than tol in a channel, and those lit (not the clear's black)
static uint32_t differing(int tol, uint32_t *lit) {
    uint32_t i, n = 0;

    *lit = 0;
    for (i = 0; i < (uint32_t)W * H; i++) {
        int k, worst = 0;

        for (k = 0; k < 3; k++) {
            int d = abs((int)g_frame[4 * i + (uint32_t)k] - (int)g_before[4 * i + (uint32_t)k]);

            worst = d > worst ? d : worst;
        }
        n += worst > tol ? 1u : 0u;
        *lit += (g_frame[4 * i] | g_frame[4 * i + 1] | g_frame[4 * i + 2]) != 0 ? 1u : 0u;
    }
    return n;
}

// the largest difference of the kept vertices' colour 0 (r, g, b) and position (in pixels) from g_kept_before's
static int kept_worst(float *moved) {
    int worst = 0;
    unsigned i, k;

    *moved = 0.0f;
    for (i = 0; i < KEPT; i++) {
        for (k = 0; k < 3; k++) {
            int d = abs((int)g_kept[i].color[0][k] - (int)g_kept_before[i].color[0][k]);

            worst = d > worst ? d : worst;
        }
        for (k = 0; k < 2; k++) {
            float d = fabsf(g_kept[i].position[k] - g_kept_before[i].position[k]);

            *moved = d > *moved ? d : *moved;
        }
    }
    return worst;
}

TEST a_draw_of_more_keys_than_the_table_is_blended_by_the_processor_and_lit_by_gx(void) {
    WlD3d8DrawStats st;
    uint32_t lit;
    float moved;
    int worst;

    // (the nodes turned a little from each other: every blend's normal of unit length)
    draw(SKINWEIGHTS, KEYSOLD, 0.1f, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    memcpy(g_kept_before, g_kept, sizeof g_kept);
    ASSERT_EQ(1u, st.skin_cpu_keys);
    ASSERT_EQ(0u, st.skw_wide_draws);
    ASSERT_EQ(1u, st.skw_draws[WL_D3D8_SKW_KEYS]);
    ASSERT_EQ((uint32_t)VERTICES, st.skw_vertices[WL_D3D8_SKW_KEYS]);
    draw(SKINWEIGHTS, NEW, 0.1f, &st);
    ASSERT_EQ(0u, st.skin_cpu_keys);
    ASSERT_EQ(1u, st.skw_wide_draws);
    ASSERT_EQ(2u, st.skw_wide_pairs);
    ASSERT_EQ(1u, st.skin_draws);
    ASSERT_EQ(1u, st.skin_slots);
    ASSERT_EQ(1u, st.lit_draws);
    ASSERT_EQ(1u, st.skw_draws[WL_D3D8_SKW_GX]);
    worst = kept_worst(&moved);
    if (worst > 2 || moved > 0.01f) {
        fprintf(stderr, "a vertex's colour 0 off by %d, its position by %g pixels\n", worst, (double)moved);
        FAIL();
    }
    // (GX's bytes and sums in 256ths: a channel at most 2 apart, but for a few edge pixels the rounding moved)
    ASSERT(differing(2, &lit) < 50u);
    ASSERT(lit > 20000u);
    PASS();
}

TEST the_switch_leaves_it_the_processors_as_a_skinned_programs_without_the_palette(void) {
    WlD3d8DrawStats st;
    uint32_t lit;

    draw(SKINWEIGHTS, SKINOLD, 0.1f, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    ASSERT_EQ(0u, st.skin_draws);
    draw(SKINWEIGHTS, KEYSOLD, 0.1f, &st);
    ASSERT_EQ(0u, st.skin_draws);
    ASSERT_EQ(0u, differing(0, &lit));
    ASSERT(lit > 20000u);
    PASS();
}

TEST a_position_not_affine_in_the_weight_stays_the_processors(void) {
    WlD3d8DrawStats st;
    uint32_t lit;

    draw(SKINSQUARE, KEYSOLD, 0.1f, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    draw(SKINSQUARE, NEW, 0.1f, &st);
    ASSERT_EQ(0u, st.skw_wide_draws);
    ASSERT_EQ(1u, st.skw_wide_cpu_check);
    ASSERT_EQ(1u, st.skin_cpu_keys);
    ASSERT_EQ(0u, differing(0, &lit));
    ASSERT(lit > 20000u);
    PASS();
}

TEST a_blend_of_nodes_apart_lit_by_gx_from_the_normal_made_of_unit_length(void) {
    WlD3d8DrawStats st;
    uint32_t lit;
    float moved;
    int worst;

    // (each node 0.6 radians from the next: a half and half blend's normal about 0.955 long, which GX makes 1: the
    // approximation, a diffuse term at most about 1 / 0.955 of the program's)
    draw(SKINWEIGHTS, KEYSOLD, 0.6f, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    memcpy(g_kept_before, g_kept, sizeof g_kept);
    ASSERT_EQ(0u, st.lit_draws);
    draw(SKINWEIGHTS, NEW, 0.6f, &st);
    ASSERT_EQ(1u, st.skw_wide_draws);
    ASSERT_EQ(1u, st.lit_draws);
    ASSERT_EQ(1u, st.skw_lit_approx);
    worst = kept_worst(&moved);
    if (worst > 12 || moved > 0.01f) {
        fprintf(stderr, "a vertex's colour 0 off by %d, its position by %g pixels\n", worst, (double)moved);
        FAIL();
    }
    ASSERT(differing(12, &lit) == 0u);
    ASSERT(lit > 20000u);
    PASS();
}

TEST a_blend_of_nodes_far_apart_keeps_its_colour_the_processors(void) {
    WlD3d8DrawStats st;
    uint32_t lit;
    float moved;
    int worst;

    // (each node 1.5 radians from the next: a half and half blend's normal about 0.73 long)
    draw(SKINWEIGHTS, KEYSOLD, 1.5f, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    memcpy(g_kept_before, g_kept, sizeof g_kept);
    draw(SKINWEIGHTS, NEW, 1.5f, &st);
    ASSERT_EQ(1u, st.skw_wide_draws);
    ASSERT_EQ(0u, st.lit_draws);
    ASSERT_EQ(1u, st.skw_lit_refused);
    ASSERT_EQ(1u, st.skw_draws[WL_D3D8_SKW_LIT_MATRIX]);
    worst = kept_worst(&moved);
    if (worst != 0 || moved > 0.01f) {
        fprintf(stderr, "a vertex's colour 0 off by %d, its position by %g pixels\n", worst, (double)moved);
        FAIL();
    }
    ASSERT(differing(2, &lit) < 50u);
    ASSERT(lit > 2000u);
    PASS();
}

TEST an_orthographic_draw_is_blended_too(void) {
    WlD3d8DrawStats st;
    uint32_t lit;
    float moved;

    g_ortho = true;
    draw(SKINWEIGHTS, KEYSOLD, 0.1f, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    memcpy(g_kept_before, g_kept, sizeof g_kept);
    draw(SKINWEIGHTS, NEW, 0.1f, &st);
    g_ortho = false;
    ASSERT_EQ(1u, st.skw_wide_draws);
    ASSERT_EQ(1u, st.skin_ortho);
    (void)kept_worst(&moved);
    if (moved > 0.01f) {
        fprintf(stderr, "a vertex's position off by %g pixels\n", (double)moved);
        FAIL();
    }
    ASSERT(differing(2, &lit) < 50u);
    ASSERT(lit > 20000u);
    PASS();
}

SUITE(skinkeys) {
    RUN_TEST(a_draw_of_more_keys_than_the_table_is_blended_by_the_processor_and_lit_by_gx);
    RUN_TEST(the_switch_leaves_it_the_processors_as_a_skinned_programs_without_the_palette);
    RUN_TEST(a_position_not_affine_in_the_weight_stays_the_processors);
    RUN_TEST(a_blend_of_nodes_apart_lit_by_gx_from_the_normal_made_of_unit_length);
    RUN_TEST(a_blend_of_nodes_far_apart_keeps_its_colour_the_processors);
    RUN_TEST(an_orthographic_draw_is_blended_too);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(skinkeys);
    GREATEST_MAIN_END();
}
