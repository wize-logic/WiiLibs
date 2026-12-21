// SPDX-License-Identifier: MIT
// rigidskin (program.c rigid_snap): a skinned draw whose vertices each weigh two nodes is drawn as if each vertex
// were of its larger weight's node alone (its weights made 1 and 0: a joint's crease, an approximation judged
// acceptable on the console), so the whole draw is GX's matrix palette, one matrix a vertex, its normal through that
// node's normal matrix: to the bit the draw of the same vertices with the weights so made in the buffer; with the switch
// d3d8rigidskinold (wl_d3d8_set_rigidskin_old) the exact blend (skinkeys' processor's) as before; a weight out of
// [0, 1] leaves the draw exact. Synthetic scenes (bench_vsh_programs.inc's skinweights), drawn by wl/gxsoft.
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
enum { SKINWEIGHTS = 10 };
// the weights the buffer holds: each vertex's own (0..1 across the grid), those made 1 or 0 by the larger, or each
// vertex's own with one of 1.5
enum { OWN, MADE, OUTLIER };

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

static uint8_t *g_arena;
static uint8_t g_frame[W * H * 4], g_before[W * H * 4];
static WlGxDirectVertex g_kept[KEPT], g_kept_before[KEPT];
static WlD3d8Device *g_dev;
static WlD3d8VertexShader *g_vs;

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

// test_d3d8_skinkeys.c's grid: v0 FLOAT3, v1 FLOAT2 (two nodes' first rows: nodes 0 and 1 in the top half, 1 and 2
// below), v2 NORMPACKED3 (a unit normal), v3 FLOAT1 (the first node's weight, 0..1 in 37 steps over and over: as
// `weights` says), v4 NORMSHORT2
static void grid(unsigned weights) {
    uint32_t r, c, k = 0, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            float a = 2.5f * (float)c / (COLS - 1) - 1.25f, b = 1.6f * (float)r / (ROWS - 1) - 0.8f;
            float n[3] = {sinf(a) * cosf(b), sinf(b), -cosf(a) * cosf(b)};
            uint32_t node = r < ROWS / 2 ? 0u : 1u;
            float x = (float)((r * COLS + c) % 37u) / 36.0f; // (37 weights a pair: more keys than the table)

            x = weights == MADE ? (x >= 0.5f ? 1.0f : 0.0f) : weights == OUTLIER && r == 3 && c == 5 ? 1.5f : x;
            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1));
            putf(va + 4, -1.5f + 3.0f * (float)r / (ROWS - 1));
            putf(va + 8, 4.0f + 4.0f * (float)r / (ROWS - 1));
            putf(va + 12, (float)(3u * node));
            putf(va + 16, (float)(3u * node + 3u));
            wl_wr_le32(g_arena + (va + 20 - BASE), packed(n[0], n[1], n[2]));
            putf(va + 24, x);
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

// test_d3d8_skinkeys.c's constants: a perspective, two lights, three nodes each turned `turn` radians about z more
// than the one before
static void constants(float turn) {
    const float q = 100.0f / 99.9f, s = 0.2f, k = 0.98f;
    const float m[4][4] = {{k, 0, s, 0.3f}, {0, 1, 0, 0}, {-s * q, 0, k * q, 0.4f * q}, {-s, 0, k, 0.5f}};
    const float c5[4] = {0.2f, 0.15f, 0.1f, 1.0f}, c7[4] = {0, 0, 0, 1};
    const float c8[2][4] = {{0.3f, -0.5f, 0.8f, 0}, {0.7f, 0.6f, 0.5f, 0}};
    const float c26[4][4] = {{-0.6f, 0.2f, -0.2f, 0}, {0.2f, 0.25f, 0.3f, 0}, {0.5f, 0.5f, 0.5f, 0.5f}, {0, 1.0f, 0.4f, 0}};
    float nodes[9][4];
    unsigned n;

    wl_d3d8_set_vertex_shader_constant(g_dev, 0, &m[0][0], 4);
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

// the grid drawn once (old: the switch d3d8rigidskinold) into g_frame, the first vertices GX took into g_kept
static bool g_keys48; // (skin3: the keys' table of 48 for the rigidskin draw too, wl_d3d8_set_skin3_old)

static void draw(unsigned weights, bool old, float turn, WlD3d8DrawStats *st) {
    static const uint32_t decl[] = {0x20000000u,      0x40320000u | 0, 0x40220000u | 1, 0x40160000u | 2,
                                    0x40120000u | 3, 0x40210000u | 4, 0xFFFFFFFFu};
    WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};
    uint32_t words;
    const uint32_t *function = program(SKINWEIGHTS, &words);

    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    (void)wl_d3d8_create(&cfg, &g_dev);
    wl_d3d8_set_rigidskin_old(old);
    wl_d3d8_set_skin3_old(old || g_keys48); // (skin3: the blend's 74 keys fit 96; the blend is 48's beyond)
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
    grid(weights);
    constants(turn);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
    memcpy(g_kept, wl_host_gx_direct()->vertices, sizeof g_kept);
    wl_d3d8_present(g_dev);
    (void)wl_d3d8_read_frame(g_dev, g_frame, W, H);
    wl_d3d8_draw_stats(g_dev, st);
    wl_d3d8_set_vertex_shader(g_dev, NULL);
    wl_d3d8_delete_vertex_shader(g_dev, g_vs);
    wl_d3d8_destroy(g_dev);
    wl_d3d8_set_rigidskin_old(false);
    wl_d3d8_set_skin3_old(false);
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

TEST each_vertex_takes_its_larger_weights_node_on_gxs_palette(void) {
    WlD3d8DrawStats st;
    uint32_t lit;

    // (the weights made 1 and 0 in the buffer: the draw rigid already, each key a node pair and a node)
    draw(MADE, false, 0.1f, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    memcpy(g_kept_before, g_kept, sizeof g_kept);
    ASSERT_EQ(1u, st.skin_draws);
    ASSERT_EQ(0u, st.rs_moved);
    draw(OWN, false, 0.1f, &st);
    ASSERT_EQ(1u, st.rs_draws);
    ASSERT_EQ((uint32_t)VERTICES, st.rs_vertices);
    ASSERT(st.rs_moved > (uint32_t)VERTICES / 2u);
    ASSERT_EQ(0u, st.rs_refused);
    // (no blend: the palette's keys each pair's node, three matrices, lit by GX, nothing of the program run)
    ASSERT_EQ(1u, st.skin_draws);
    ASSERT_EQ(0u, st.skw_wide_draws);
    ASSERT_EQ(0u, st.skin_cpu_keys);
    ASSERT(st.skin_keys <= 4u);
    ASSERT_EQ(3u, st.skin_slots);
    ASSERT_EQ(1u, st.lit_draws);
    ASSERT_EQ(1u, st.skw_draws[WL_D3D8_SKW_GX]);
    // (to the bit the rigid draw's)
    ASSERT_EQ(0, memcmp(g_kept, g_kept_before, sizeof g_kept));
    ASSERT_EQ(0u, differing(0, &lit));
    ASSERT(lit > 20000u);
    PASS();
}

TEST the_switch_keeps_the_exact_blend(void) {
    WlD3d8DrawStats st;
    uint32_t lit;

    draw(MADE, false, 0.3f, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    draw(OWN, true, 0.3f, &st);
    ASSERT_EQ(0u, st.rs_draws);
    ASSERT_EQ(1u, st.skw_wide_draws); // (skinkeys' blend: the processor's position from each pair's rows)
    ASSERT_EQ(1u, st.skin_slots);
    // (the joints' crease: the rigid draw's differs where the weights were between)
    ASSERT(differing(8, &lit) > 1000u);
    ASSERT(lit > 20000u);
    draw(OWN, false, 0.3f, &st);
    ASSERT_EQ(0u, differing(0, &lit));
    PASS();
}

TEST a_weight_out_of_the_unit_range_leaves_the_draw_exact(void) {
    WlD3d8DrawStats st;
    uint32_t lit;

    g_keys48 = true; // (the blend's 74 keys: more than 48)
    draw(OUTLIER, true, 0.1f, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    draw(OUTLIER, false, 0.1f, &st);
    g_keys48 = false;
    ASSERT_EQ(0u, st.rs_draws);
    ASSERT_EQ(1u, st.rs_refused);
    ASSERT_EQ(1u, st.skw_wide_draws);
    ASSERT_EQ(0u, differing(0, &lit));
    ASSERT(lit > 20000u);
    PASS();
}

SUITE(rigidskin) {
    RUN_TEST(each_vertex_takes_its_larger_weights_node_on_gxs_palette);
    RUN_TEST(the_switch_keeps_the_exact_blend);
    RUN_TEST(a_weight_out_of_the_unit_range_leaves_the_draw_exact);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(rigidskin);
    GREATEST_MAIN_END();
}
