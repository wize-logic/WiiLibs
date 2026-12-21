// SPDX-License-Identifier: MIT
// A vertex program's colour 0 made by GX's lighting channel (program_light.c, skinlight): a skinned program of Halo's
// way (two nodes blended, the normal by the blend's rows, two lights and a back term) on the matrix palette and a rigid
// one on the transform unit draw within GX's rounding of the processor's colours (the switch d3d8lightold,
// wl_d3d8_set_light_old), each palette slot through its own normal matrix; a blend of two nodes far apart (its normal
// not of unit length) and a normal input not of unit length stay the processor's, to the bit; a skinned draw of more
// matrices than GX's ten (sent in pieces, skintex) lit by GX through each piece's normal matrices. Synthetic scenes
// (bench_vsh_programs.inc's skinlit and rigidlit), drawn by wl/gxsoft.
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
enum { COLS = 24, ROWS = 18, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32, KEPT = 256 };
enum { SKINLIT = 5, RIGIDLIT = 6 }; // (bench_vsh_programs.inc's programs in order: rigid, skinned, reflect, skincube,
                                    // posgen, skinlit, rigidlit)

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

static uint8_t *g_arena;
static uint8_t g_frame[W * H * 4], g_before[W * H * 4];
static WlGxDirectVertex g_kept[KEPT], g_kept_before[KEPT];
static WlD3d8Device *g_dev;
static WlD3d8VertexShader *g_vs;
// (0: v1 a node's first row, four nodes; else g_keys nodes down the rows, v1 the first row of its row's node)
static unsigned g_keys;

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

// the grid: v0 FLOAT3 (x -2..2, y -1.5..1.5, z 4..8 down the rows), v1 FLOAT1 (a node's first row, 3 k, four nodes),
// v2 NORMPACKED3 (a unit normal turning across the grid; times `short_normal` at vertex 100), v4 NORMSHORT2 (the
// base map's coordinates); a triangle list over it
static void grid(float short_normal) {
    uint32_t r, c, k = 0, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            float a = 2.5f * (float)c / (COLS - 1) - 1.25f, b = 1.6f * (float)r / (ROWS - 1) - 0.8f;
            float n[3] = {sinf(a) * cosf(b), sinf(b), -cosf(a) * cosf(b)};
            float s = r * COLS + c == 100u ? short_normal : 1.0f;

            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1));
            putf(va + 4, -1.5f + 3.0f * (float)r / (ROWS - 1));
            putf(va + 8, 4.0f + 4.0f * (float)r / (ROWS - 1));
            putf(va + 12, (float)(3u * (g_keys != 0 ? r * g_keys / ROWS : (r * COLS + c) % 4u)));
            wl_wr_le32(g_arena + (va + 16 - BASE), packed(n[0] * s, n[1] * s, n[2] * s));
            wl_wr_le16(g_arena + (va + 20 - BASE), (uint16_t)(c * 1000u));
            wl_wr_le16(g_arena + (va + 22 - BASE), (uint16_t)(r * 1000u));
            wl_wr_le16(g_arena + (va + 24 - BASE), (uint16_t)(c * 500u));
            wl_wr_le16(g_arena + (va + 26 - BASE), (uint16_t)(r * 500u));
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

// c[0..3] a perspective turned a little about y; c[5] the ambient, c[7] (0, 0, 0, 1), c[8] and c[9] light 0, c[25]
// the eye, c[26] and c[27] light 1, c[28] and c[45] colour 1's, c[29] (the first node's weight, the normal's scale,
// the back term, 0), c[30..44] five nodes' rows: each turned by `turn` radians about y more than the one before
static void constants(float weight, float turn) {
    const float q = 100.0f / 99.9f, s = 0.2f, k = 0.98f;
    const float m[4][4] = {{k, 0, s, 0.3f}, {0, 1, 0, 0}, {-s * q, 0, k * q, 0.4f * q}, {-s, 0, k, 0.5f}};
    const float c5[4] = {0.2f, 0.15f, 0.1f, 1.0f}, c7[4] = {0, 0, 0, 1};
    const float c8[3][4] = {{0.3f, -0.5f, 0.8f, 0}, {0.7f, 0.6f, 0.5f, 0}, {0, 0, 0, 0}};
    const float c25[5][4] = {{0.0f, 0.5f, -1.0f, 1.0f}, {-0.6f, 0.2f, -0.2f, 0}, {0.2f, 0.25f, 0.3f, 0},
                             {0.5f, 0.5f, 0.5f, 0.5f}, {weight, 1.0f, 0.4f, 0}};
    const float c45[4] = {0.5f, 0.5f, 0.5f, 0.5f};
    float nodes[15][4];
    unsigned n;

    wl_d3d8_set_vertex_shader_constant(g_dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(g_dev, 5, c5, 1);
    wl_d3d8_set_vertex_shader_constant(g_dev, 7, c7, 1);
    wl_d3d8_set_vertex_shader_constant(g_dev, 8, &c8[0][0], 2);
    wl_d3d8_set_vertex_shader_constant(g_dev, 25, &c25[0][0], 5);
    wl_d3d8_set_vertex_shader_constant(g_dev, 45, c45, 1);
    memset(nodes, 0, sizeof nodes);
    for (n = 0; n < 5; n++) {
        float t = turn * (float)n;

        nodes[3 * n][0] = cosf(t);
        nodes[3 * n][2] = sinf(t);
        nodes[3 * n + 1][1] = 1.0f;
        nodes[3 * n + 2][0] = -sinf(t);
        nodes[3 * n + 2][2] = cosf(t);
        nodes[3 * n][3] = 0.01f * (float)n;
        nodes[3 * n + 1][3] = -0.005f * (float)n;
    }
    wl_d3d8_set_vertex_shader_constant(g_dev, 30, &nodes[0][0], 15);
    if (g_keys != 0) {
        // (g_keys + 1 nodes from c[30], node n turned 0.15 n about z and moved a little: each a matrix of its own
        // (the first node's weight 1, the next node's rows read times 0); c[45], node 5's first row, colour 1's too)
        float more[3u * 16u][4];

        memset(more, 0, sizeof more);
        for (n = 0; n <= g_keys && n < 16u; n++) {
            float t = 0.15f * (float)n;

            more[3 * n][0] = cosf(t);
            more[3 * n][1] = -sinf(t);
            more[3 * n + 1][0] = sinf(t);
            more[3 * n + 1][1] = cosf(t);
            more[3 * n + 2][2] = 1.0f;
            more[3 * n][3] = 0.01f * (float)n;
            more[3 * n + 1][3] = -0.005f * (float)n;
        }
        wl_d3d8_set_vertex_shader_constant(g_dev, 30, &more[0][0], 3u * (g_keys + 1u));
    }
}

// the program's grid drawn once (old: the switch d3d8lightold) into g_frame, the first vertices GX took into g_kept
static void draw(unsigned which, bool old, float weight, float turn, float short_normal, WlD3d8DrawStats *st) {
    static const uint32_t decl[] = {0x20000000u, 0x40320000u | 0, 0x40120000u | 1, 0x40160000u | 2,
                                    0x40210000u | 4, 0x40210000u | 5, 0xFFFFFFFFu};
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
    wl_d3d8_set_light_old(g_dev, old);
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
    grid(short_normal);
    constants(weight, turn);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
    memcpy(g_kept, wl_host_gx_direct()->vertices, sizeof g_kept);
    wl_d3d8_present(g_dev);
    (void)wl_d3d8_read_frame(g_dev, g_frame, W, H);
    wl_d3d8_draw_stats(g_dev, st);
    wl_d3d8_set_vertex_shader(g_dev, NULL);
    wl_d3d8_delete_vertex_shader(g_dev, g_vs);
    wl_d3d8_destroy(g_dev);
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

// the largest difference of the kept vertices' colour 0 (r, g, b) from g_kept_before's, their alphas the same
static int kept_worst(bool *alpha_same) {
    int worst = 0;
    unsigned i, k;

    *alpha_same = true;
    for (i = 0; i < KEPT; i++) {
        for (k = 0; k < 3; k++) {
            int d = abs((int)g_kept[i].color[0][k] - (int)g_kept_before[i].color[0][k]);

            worst = d > worst ? d : worst;
        }
        *alpha_same = *alpha_same && g_kept[i].color[0][3] == g_kept_before[i].color[0][3];
    }
    return worst;
}

TEST a_skinned_programs_colour_0_lit_by_gx_through_each_slots_normal_matrix(void) {
    WlD3d8DrawStats st;
    uint32_t lit;
    bool alpha_same;
    int worst;

    // (the nodes turned a little from each other, blended 3 to 1: each slot's normal matrix of unit length)
    draw(SKINLIT, true, 0.75f, 0.1f, 1.0f, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    memcpy(g_kept_before, g_kept, sizeof g_kept);
    ASSERT_EQ(0u, st.lit_draws);
    ASSERT_EQ(1u, st.skin_draws);
    draw(SKINLIT, false, 0.75f, 0.1f, 1.0f, &st);
    ASSERT_EQ(1u, st.skin_draws);
    ASSERT_EQ(4u, st.skin_slots);
    ASSERT_EQ(1u, st.lit_draws);
    ASSERT_EQ(1u, st.lit_palette);
    ASSERT_EQ((uint32_t)(COLS * ROWS), st.lit_vertices);
    worst = kept_worst(&alpha_same);
    ASSERT(alpha_same);
    if (worst > 2) {
        fprintf(stderr, "a vertex's colour 0 off by %d\n", worst);
        FAIL();
    }
    // (GX's bytes and sums in 256ths: a channel at most 2 apart, nowhere else)
    ASSERT_EQ(0u, differing(2, &lit));
    ASSERT(lit > 20000u);
    PASS();
}

TEST a_blend_of_nodes_far_apart_stays_the_processors(void) {
    WlD3d8DrawStats st;
    uint32_t lit;

    // (each node a quarter turn from the next, blended half and half: the normal about 0.7 long)
    draw(SKINLIT, true, 0.5f, 1.5707963f, 1.0f, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    draw(SKINLIT, false, 0.5f, 1.5707963f, 1.0f, &st);
    ASSERT_EQ(1u, st.skin_draws);
    ASSERT_EQ(0u, st.lit_draws);
    ASSERT_EQ(1u, st.lit_cpu_matrix);
    ASSERT_EQ(0u, differing(0, &lit));
    ASSERT(lit > 20000u);
    PASS();
}

TEST a_skinned_draw_of_twelve_matrices_lit_by_gx_in_pieces(void) {
    WlD3d8DrawStats st;
    uint32_t lit;
    bool alpha_same;
    int worst;

    // (twelve keys, each its own matrix: more than GX's ten, the draw sent in pieces, each piece's normal matrices
    // loaded with its position matrices, its matrix 0's among them)
    g_keys = 12;
    draw(SKINLIT, true, 1.0f, 0.0f, 1.0f, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    memcpy(g_kept_before, g_kept, sizeof g_kept);
    ASSERT_EQ(0u, st.lit_draws);
    ASSERT_EQ(1u, st.skin_split_draws);
    draw(SKINLIT, false, 1.0f, 0.0f, 1.0f, &st);
    g_keys = 0;
    ASSERT_EQ(1u, st.skin_draws);
    ASSERT_EQ(1u, st.skin_split_draws);
    ASSERT(st.skin_split_pieces > 1u);
    ASSERT_EQ(1u, st.lit_draws);
    ASSERT_EQ(1u, st.lit_palette);
    worst = kept_worst(&alpha_same);
    ASSERT(alpha_same);
    if (worst > 2) {
        fprintf(stderr, "a vertex's colour 0 off by %d\n", worst);
        FAIL();
    }
    ASSERT_EQ(0u, differing(2, &lit));
    ASSERT(lit > 20000u);
    PASS();
}

TEST a_rigid_programs_colour_0_lit_by_gx_its_alpha_each_vertexs(void) {
    WlD3d8DrawStats st;
    uint32_t lit;
    bool alpha_same;
    int worst;

    draw(RIGIDLIT, true, 1.0f, 0.0f, 1.0f, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    memcpy(g_kept_before, g_kept, sizeof g_kept);
    draw(RIGIDLIT, false, 1.0f, 0.0f, 1.0f, &st);
    ASSERT_EQ(1u, st.vsh_xf_draws);
    ASSERT_EQ(1u, st.lit_draws);
    ASSERT_EQ(0u, st.lit_palette);
    worst = kept_worst(&alpha_same);
    ASSERT(alpha_same); // (v4.x's at each vertex)
    if (worst > 2) {
        fprintf(stderr, "a vertex's colour 0 off by %d\n", worst);
        FAIL();
    }
    ASSERT_EQ(0u, differing(2, &lit));
    ASSERT(lit > 20000u);
    // a vertex's normal half as long: the processor's, to the bit
    draw(RIGIDLIT, true, 1.0f, 0.0f, 0.5f, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    draw(RIGIDLIT, false, 1.0f, 0.0f, 0.5f, &st);
    ASSERT_EQ(0u, st.lit_draws);
    ASSERT_EQ(1u, st.lit_cpu_normal);
    ASSERT_EQ(0u, differing(0, &lit));
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_TEST(a_skinned_programs_colour_0_lit_by_gx_through_each_slots_normal_matrix);
    RUN_TEST(a_blend_of_nodes_far_apart_stays_the_processors);
    RUN_TEST(a_skinned_draw_of_twelve_matrices_lit_by_gx_in_pieces);
    RUN_TEST(a_rigid_programs_colour_0_lit_by_gx_its_alpha_each_vertexs);
    GREATEST_MAIN_END();
}
