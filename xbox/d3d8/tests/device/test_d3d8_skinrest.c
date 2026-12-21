// SPDX-License-Identifier: MIT
// A skinned program's colour 0 of a point light (program_light.c point_term, eye_plan, skinrest): Halo's characters
// lit by c[color] max(1 - k d^2, 0) clamp(n . unit(c[position] - P), 0, 1) beside lights at infinity are lit by GX's
// point light in GX's eye space (the palette's matrices times K^-1, the projection times K), its distance attenuation
// GX's 1 / (k0 + k1 d + k2 d^2) the nearest to Halo's (within 0.17 of the light's colour); a point light of no
// attenuation (k 0) or of colour 0 within GX's rounding; colour 0's alpha made by the processor from each vertex's world
// position (alpha_slice). With the switch d3d8skinrestold (wl_d3d8_set_skinrest_old) the processor's, as before.
// Synthetic scenes (bench_vsh_programs.inc's skinpoint), drawn by wl/gxsoft.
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
// envlit, particles, skinweights, skinsquare, skinpoint)
enum { SKINPOINT = 12 };
enum { NEW, OLD };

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

// the grid: v0 FLOAT3 (x -2..2, y -1.5..1.5, z 4..8 down the rows), v1 FLOAT2 (two nodes' first rows), v2 NORMPACKED3
// (a unit normal turning across the grid), v3 FLOAT1 (each vertex's own weight of the first node, 0..1 across the
// grid: many keys, blended by the processor; or 1 at every vertex (palette): two keys, GX's palette), v4 NORMSHORT2
static void grid(bool palette) {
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
            putf(va + 24, palette ? 1.0f : (float)(r * COLS + c) / (float)(VERTICES - 1));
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

// c[0..3] a perspective turned a little about y; c[5] the ambient, c[7] (0, 0, 0, 1), c[8] and c[9] the light at
// infinity, c[11] the alpha's plane, c[17] the point light (its position, k), c[19] its colour, c[29] (0, 1, 0, 0),
// c[30..38] three nodes' rows, each turned by 0.1 radians about z more than the one before
static void constants(float k, const float color[3]) {
    const float q = 100.0f / 99.9f, s = 0.2f, kk = 0.98f;
    const float m[4][4] = {{kk, 0, s, 0.3f}, {0, 1, 0, 0}, {-s * q, 0, kk * q, 0.4f * q}, {-s, 0, kk, 0.5f}};
    const float c5[4] = {0.1f, 0.08f, 0.05f, 1.0f}, c7[4] = {0, 0, 0, 1};
    const float c8[2][4] = {{0.3f, -0.5f, 0.8f, 0}, {0.3f, 0.25f, 0.2f, 0}};
    const float c11[4] = {0.2f, 0.1f, 0.0f, 0.5f}, c17[4] = {0.5f, -0.2f, 5.0f, k};
    const float c19[4] = {color[0], color[1], color[2], 0}, c29[4] = {0, 1.0f, 0, 0};
    float nodes[9][4];
    unsigned n;

    wl_d3d8_set_vertex_shader_constant(g_dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(g_dev, 5, c5, 1);
    wl_d3d8_set_vertex_shader_constant(g_dev, 7, c7, 1);
    wl_d3d8_set_vertex_shader_constant(g_dev, 8, &c8[0][0], 2);
    wl_d3d8_set_vertex_shader_constant(g_dev, 11, c11, 1);
    wl_d3d8_set_vertex_shader_constant(g_dev, 17, c17, 1);
    wl_d3d8_set_vertex_shader_constant(g_dev, 19, c19, 1);
    wl_d3d8_set_vertex_shader_constant(g_dev, 29, c29, 1);
    memset(nodes, 0, sizeof nodes);
    for (n = 0; n < 3; n++) {
        float t = 0.1f * (float)n;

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

// the grid drawn once (mode: NEW, OLD the switch d3d8skinrestold) into g_frame, the first vertices GX took into
// g_kept
static void draw(unsigned mode, bool palette, float k, const float color[3], WlD3d8DrawStats *st) {
    static const uint32_t decl[] = {0x20000000u,      0x40320000u | 0, 0x40220000u | 1, 0x40160000u | 2,
                                    0x40120000u | 3, 0x40210000u | 4, 0xFFFFFFFFu};
    WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};
    uint32_t words;
    const uint32_t *function = program(SKINPOINT, &words);

    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    (void)wl_d3d8_create(&cfg, &g_dev);
    wl_d3d8_set_skinrest_old(mode == OLD);
    wl_d3d8_set_rigidskin_old(true); // (the exact blend: rigidskin's approximation test_d3d8_rigidskin's)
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
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_ALPHAOP, 2);   // SELECTARG1
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_ALPHAARG1, 0); // DIFFUSE
    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    grid(palette);
    constants(k, color);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
    memcpy(g_kept, wl_host_gx_direct()->vertices, sizeof g_kept);
    wl_d3d8_present(g_dev);
    (void)wl_d3d8_read_frame(g_dev, g_frame, W, H);
    wl_d3d8_draw_stats(g_dev, st);
    wl_d3d8_set_vertex_shader(g_dev, NULL);
    wl_d3d8_delete_vertex_shader(g_dev, g_vs);
    wl_d3d8_destroy(g_dev);
    wl_d3d8_set_skinrest_old(false);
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

// the largest difference of the kept vertices' colour 0 (r, g, b: *rgb; a: *alpha) and position (in pixels) from
// g_kept_before's
static void kept_worst(int *rgb, int *alpha, float *moved) {
    unsigned i, k;

    *rgb = *alpha = 0;
    *moved = 0.0f;
    for (i = 0; i < KEPT; i++) {
        for (k = 0; k < 4; k++) {
            int d = abs((int)g_kept[i].color[0][k] - (int)g_kept_before[i].color[0][k]);

            if (k < 3) {
                *rgb = d > *rgb ? d : *rgb;
            } else {
                *alpha = d > *alpha ? d : *alpha;
            }
        }
    }
    (void)moved;
}

// the old and new draws of a scene: the processor's, then GX's (*st the new's), the kept vertices' worst differences
static void pair(bool palette, float k, const float color[3], WlD3d8DrawStats *old, WlD3d8DrawStats *st, int *rgb,
                 int *alpha) {
    float moved;

    draw(OLD, palette, k, color, old);
    memcpy(g_before, g_frame, sizeof g_frame);
    memcpy(g_kept_before, g_kept, sizeof g_kept);
    draw(NEW, palette, k, color, st);
    kept_worst(rgb, alpha, &moved);
}

TEST a_point_light_without_attenuation_is_lit_by_gx_in_its_eye_space(void) {
    static const float color[3] = {0.6f, 0.5f, 0.4f};
    WlD3d8DrawStats old, st;
    uint32_t lit;
    int rgb, alpha;
    unsigned palette;

    for (palette = 0; palette < 2; palette++) {
        // (k 0: GX's attenuation 1 exactly; the light's direction from each vertex's eye-space position)
        pair(palette != 0, 0.0f, color, &old, &st, &rgb, &alpha);
        ASSERT_EQ(0u, old.skr_point_draws);
        ASSERT_EQ(0u, old.lit_draws);
        ASSERT_EQ(1u, st.skr_point_draws);
        ASSERT_EQ(1u, st.skr_point_lights);
        ASSERT_EQ(1u, st.skr_slice_draws);
        ASSERT_EQ(1u, st.lit_draws);
        ASSERT_EQ(palette != 0 ? 0u : 1u, st.skw_wide_draws); // (the processor's blend, or GX's palette)
        ASSERT_EQ(1u, st.skw_draws[WL_D3D8_SKW_GX]);
        ASSERT(rgb <= 3);   // (GX's rounding of the sum, the normal made of unit length)
        ASSERT(alpha <= 1); // (the alpha the program's, by its own instructions)
        ASSERT(differing(4, &lit) <= (uint32_t)W * H / 500u);
        ASSERT(lit > 20000u);
    }
    PASS();
}

TEST a_point_light_s_attenuation_is_gx_s_nearest_to_halo_s(void) {
    static const float color[3] = {0.6f, 0.5f, 0.4f};
    WlD3d8DrawStats old, st;
    int rgb, alpha;

    // (k 0.25: Halo's light ends 2 from it; GX's within 0.171 of its colour, 0.6 the largest: 26 of 255)
    pair(false, 0.25f, color, &old, &st, &rgb, &alpha);
    ASSERT_EQ(1u, st.skr_point_draws);
    ASSERT(rgb >= 4); // (not Halo's curve)
    ASSERT(rgb <= 26 + 3);
    ASSERT(alpha <= 1);
    PASS();
}

TEST a_point_light_of_colour_0_is_left_out(void) {
    static const float black[3] = {0.0f, 0.0f, 0.0f};
    WlD3d8DrawStats old, st;
    int rgb, alpha;

    pair(true, 0.25f, black, &old, &st, &rgb, &alpha);
    ASSERT_EQ(0u, st.skr_point_draws);
    ASSERT_EQ(0u, st.skr_point_lights);
    ASSERT_EQ(1u, st.lit_draws);
    ASSERT(rgb <= 2);
    ASSERT(alpha <= 1);
    PASS();
}

SUITE(skinrest) {
    RUN_TEST(a_point_light_without_attenuation_is_lit_by_gx_in_its_eye_space);
    RUN_TEST(a_point_light_s_attenuation_is_gx_s_nearest_to_halo_s);
    RUN_TEST(a_point_light_of_colour_0_is_left_out);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(skinrest);
    GREATEST_MAIN_END();
}
