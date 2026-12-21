// SPDX-License-Identifier: MIT
// approxskin: a skinned program of Halo's way whose colour 0 GX lights (program_light.c) has its colour 1
// (the eye's highlight) lit by GX along the eye's direction from the draw and its cube map's coordinate (the eye's
// reflection about the normal) made by GX's texgen from the normal through a texture matrix for each palette matrix,
// the program not run: within an approximation's distance of the processor's exact colours and coordinates (the
// switch d3d8approxskinold, to the bit as the lit draw before) for an eye far from the draw; an eye that sees the draw
// spread wide stays the processor's, to the bit. Synthetic scenes (bench_vsh_programs.inc's skinshiny), drawn by
// wl/gxsoft.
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
enum { TEX = BASE + 0x60000u };
enum { COLS = 24, ROWS = 18, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32 };
enum { SKINSHINY = 7 }; // (bench_vsh_programs.inc's programs in order: rigid, skinned, reflect, skincube, posgen,
                        // skinlit, rigidlit, skinshiny, envlit)

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

static uint8_t *g_arena;
static uint8_t g_frame[W * H * 4], g_before[W * H * 4];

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

static uint32_t packed(float x, float y, float z) {
    int32_t a = (int32_t)lroundf(x * 1023.0f), b = (int32_t)lroundf(y * 1023.0f), c = (int32_t)lroundf(z * 511.0f);

    return ((uint32_t)a & 0x7FFu) | ((uint32_t)b & 0x7FFu) << 11 | ((uint32_t)c & 0x3FFu) << 22;
}

// test_d3d8_lit.c's grid: v0 FLOAT3 (x -2..2, y -1.5..1.5, z 4..8 down the rows), v1 FLOAT1 (a node's first row by
// the vertex's column, four nodes), v2 NORMPACKED3 (a unit normal turning across the grid, toward -z), v4 NORMSHORT2
// (the normals: about -z (0), +z (1) or +x (2))
static int g_facing;

static void grid(void) {
    uint32_t r, c, k = 0, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            float a = 2.5f * (float)c / (COLS - 1) - 1.25f, b = 1.6f * (float)r / (ROWS - 1) - 0.8f;

            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1));
            putf(va + 4, -1.5f + 3.0f * (float)r / (ROWS - 1));
            putf(va + 8, 4.0f + 4.0f * (float)r / (ROWS - 1));
            putf(va + 12, (float)(3u * (c * 4u / COLS)));
            const float n[3] = {sinf(a) * cosf(b), sinf(b), (g_facing == 1 ? 1.0f : -1.0f) * cosf(a) * cosf(b)};

            wl_wr_le32(g_arena + (va + 16 - BASE),
                       g_facing == 2 ? packed(cosf(a) * cosf(b), n[1], sinf(a) * cosf(b)) : packed(n[0], n[1], n[2]));
            wl_wr_le16(g_arena + (va + 20 - BASE), (uint16_t)(c * 1000u));
            wl_wr_le16(g_arena + (va + 22 - BASE), (uint16_t)(r * 1000u));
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

// test_d3d8_lit.c's constants (the nodes turned 0.1 about y from each other, blended 3 to 1), the eye c[25] at `eye`
// (its w the reflection's 2), colour 1's c[28] = k and c[45] = a
static void constants(WlD3d8Device *dev, const float eye[3], const float k[4], const float a[4]) {
    const float q = 100.0f / 99.9f, s = 0.2f, kk = 0.98f;
    const float m[4][4] = {{kk, 0, s, 0.3f}, {0, 1, 0, 0}, {-s * q, 0, kk * q, 0.4f * q}, {-s, 0, kk, 0.5f}};
    const float c5[4] = {0.2f, 0.15f, 0.1f, 1.0f}, c7[4] = {0, 0, 0, 1};
    const float c8[2][4] = {{0.3f, -0.5f, 0.8f, 0}, {0.7f, 0.6f, 0.5f, 0}};
    const float c25[5][4] = {{eye[0], eye[1], eye[2], 2.0f}, {-0.6f, 0.2f, -0.2f, 0}, {0.2f, 0.25f, 0.3f, 0},
                             {k[0], k[1], k[2], k[3]}, {0.75f, 1.0f, 0.4f, 0}};
    float nodes[15][4];
    unsigned n;

    wl_d3d8_set_vertex_shader_constant(dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(dev, 5, c5, 1);
    wl_d3d8_set_vertex_shader_constant(dev, 7, c7, 1);
    wl_d3d8_set_vertex_shader_constant(dev, 8, &c8[0][0], 2);
    wl_d3d8_set_vertex_shader_constant(dev, 25, &c25[0][0], 5);
    wl_d3d8_set_vertex_shader_constant(dev, 45, a, 1);
    memset(nodes, 0, sizeof nodes);
    for (n = 0; n < 5; n++) {
        float t = 0.1f * (float)n;

        nodes[3 * n][0] = cosf(t);
        nodes[3 * n][2] = sinf(t);
        nodes[3 * n + 1][1] = 1.0f;
        nodes[3 * n + 2][0] = -sinf(t);
        nodes[3 * n + 2][2] = cosf(t);
        nodes[3 * n][3] = 0.01f * (float)n;
        nodes[3 * n + 1][3] = -0.005f * (float)n;
    }
    wl_d3d8_set_vertex_shader_constant(dev, 30, &nodes[0][0], 15);
}

// skinshiny's grid drawn once into g_frame (old: the switch d3d8approxskinold): colour 1 alone (cube false), or
// stage 1's cube map (one colour a face, a ramp across each) at T1 alone (cube true)
static void draw(bool old, bool cube, const float eye[3], const float k[4], const float a[4], WlD3d8DrawStats *st) {
    static const uint32_t decl[] = {0x20000000u, 0x40320000u | 0, 0x40120000u | 1, 0x40160000u | 2,
                                    0x40210000u | 4, 0xFFFFFFFFu};
    static const uint32_t face[6] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFF00u, 0xFF00FFFFu, 0xFFFF00FFu};
    const uint32_t *function = g_programs;
    WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Device *dev = NULL;
    WlD3d8VertexShader *vs = NULL;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};
    WlD3d8Image im;
    uint32_t n, i;

    for (n = 0; n < SKINSHINY; n++) {
        function += 1u + 4u * (function[0] >> 16);
    }
    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    (void)wl_d3d8_create(&cfg, &dev);
    wl_d3d8_set_approxskin_old(old);
    (void)wl_d3d8_create_vertex_shader(dev, decl, sizeof decl / sizeof decl[0], function, 1u + 4u * (function[0] >> 16),
                                       &vs);
    wl_d3d8_set_vertex_shader(dev, vs);
    wl_d3d8_set_viewport(dev, &vp);
    wl_d3d8_set_stream_source(dev, 0, VB, STRIDE);
    wl_d3d8_set_render_state(dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_render_state(dev, WL_D3D8_RS_ZENABLE, 1);
    wl_d3d8_set_render_state(dev, WL_D3D8_RS_ZWRITEENABLE, 1);
    wl_d3d8_set_render_state(dev, WL_D3D8_RS_ZFUNC, 0x203u); // LESSEQUAL
    if (cube) {
        // (a swizzled A8R8G8B8 cube map of 8 x 8 faces: test_d3d8_vsh.c's)
        for (n = 0; n < 6; n++) {
            for (i = 0; i < 64; i++) {
                wl_wr_le32(g_arena + (TEX - BASE) + n * 256u + i * 4u, (face[n] & 0xFFC0C0C0u) | (i * 0x010101u & 0x3F3F3Fu));
            }
        }
        memset(&im, 0, sizeof im);
        im.key = TEX + 0x8000u;
        im.data_va = TEX;
        im.format = 4u | 0x2u << 4 | 0x06u << 8 | 1u << 16 | 3u << 20 | 3u << 24;
        wl_d3d8_set_texture(dev, 1, &im);
        wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1
        wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_COLORARG1, 0); // DIFFUSE
        wl_d3d8_set_texture_stage_state(dev, 1, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1
        wl_d3d8_set_texture_stage_state(dev, 1, WL_D3D8_TSS_COLORARG1, 2); // TEXTURE
        wl_d3d8_set_texture_stage_state(dev, 1, WL_D3D8_TSS_TEXCOORDINDEX, 1);
        wl_d3d8_set_texture_stage_state(dev, 2, WL_D3D8_TSS_COLOROP, 1); // DISABLE
    } else {
        wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1
        wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_COLORARG1, 4); // SPECULAR
        wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_ALPHAOP, 2);   // SELECTARG1
        wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_ALPHAARG1, 4); // SPECULAR
        // (each argument read: none the diffuse, one colour channel a stage)
        wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_COLORARG0, 4);
        wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_COLORARG2, 4);
        wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_ALPHAARG0, 4);
        wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_ALPHAARG2, 4);
        wl_d3d8_set_texture_stage_state(dev, 1, WL_D3D8_TSS_COLOROP, 1);   // DISABLE
    }
    wl_d3d8_clear(dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    grid();
    constants(dev, eye, k, a);
    wl_d3d8_draw_indexed_vertices(dev, 5, INDICES, IB);
    wl_d3d8_present(dev);
    (void)wl_d3d8_read_frame(dev, g_frame, W, H);
    wl_d3d8_draw_stats(dev, st);
    wl_d3d8_set_vertex_shader(dev, NULL);
    wl_d3d8_delete_vertex_shader(dev, vs);
    wl_d3d8_destroy(dev);
    wl_d3d8_set_approxskin_old(false);
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(g_arena);
    g_arena = NULL;
}

// pixels of g_frame that differ from g_before by more than tol in a channel, those lit, the largest difference
static uint32_t differing(int tol, uint32_t *lit, int *worst_all) {
    uint32_t i, n = 0;

    *lit = 0;
    *worst_all = 0;
    for (i = 0; i < (uint32_t)W * H; i++) {
        int k, worst = 0;

        for (k = 0; k < 3; k++) {
            int d = abs((int)g_frame[4 * i + (uint32_t)k] - (int)g_before[4 * i + (uint32_t)k]);

            worst = d > worst ? d : worst;
        }
        n += worst > tol ? 1u : 0u;
        *worst_all = worst > *worst_all ? worst : *worst_all;
        *lit += (g_frame[4 * i] | g_frame[4 * i + 1] | g_frame[4 * i + 2]) != 0 ? 1u : 0u;
    }
    return n;
}

static const float k_far[3] = {0.4f, 0.8f, -60.0f}, k_k[4] = {0.5f, 0.45f, 0.4f, 0.5f}, k_a[4] = {0.3f, 0.3f, 0.35f, 0.5f};

TEST colour_1_lit_by_gx_along_the_eyes_direction(void) {
    WlD3d8DrawStats st;
    uint32_t lit, off;
    int worst;

    draw(true, false, k_far, k_k, k_a, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    ASSERT_EQ(1u, st.lit_draws);
    ASSERT_EQ(0u, st.approx_d1_draws);
    draw(false, false, k_far, k_k, k_a, &st);
    ASSERT_EQ(1u, st.lit_draws);
    ASSERT_EQ(1u, st.approx_d1_draws);
    ASSERT_EQ(1u, st.approx_norun_draws); // (nothing of the program at any vertex)
    // (the eye's direction one for the draw, 60 away: a few levels; GX's bytes)
    off = differing(4, &lit, &worst);
    fprintf(stderr, "colour 1: %u of %u lit pixels off by more than 4, the largest %d\n", (unsigned)off, (unsigned)lit,
            worst);
    ASSERT(lit > 20000u);
    ASSERT(worst <= 12);
    ASSERT(off < lit / 5u);
    // (c[k] below 0: the light the other way)
    {
        const float k_neg[4] = {-0.4f, -0.4f, -0.2f, 0.0f}, a1[4] = {1.0f, 0.98f, 0.98f, 1.0f};

        draw(true, false, k_far, k_neg, a1, &st);
        memcpy(g_before, g_frame, sizeof g_frame);
        draw(false, false, k_far, k_neg, a1, &st);
        ASSERT_EQ(1u, st.approx_d1_draws);
        off = differing(4, &lit, &worst);
        fprintf(stderr, "colour 1 (c[k] < 0): %u of %u off by more than 4, the largest %d\n", (unsigned)off,
                (unsigned)lit, worst);
        ASSERT(worst <= 12);
        ASSERT(off < lit / 5u);
    }
    PASS();
}

TEST the_reflections_sphere_map_by_gx_from_the_normal(void) {
    // (the normals toward +x and an eye far along it, as a character's seen level: the reflections about the
    // sphere map's middle ring, never near its rim's -z)
    static const float side[3] = {60.0f, 8.0f, 10.0f};
    WlD3d8DrawStats st;
    uint32_t lit, off;
    int worst;

    g_facing = 2;
    draw(true, true, side, k_k, k_a, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    ASSERT_EQ(0u, st.approx_tex_draws);
    draw(false, true, side, k_k, k_a, &st);
    g_facing = 0;
    ASSERT_EQ(1u, st.approx_tex_draws);
    ASSERT_EQ(1u, st.approx_norun_draws);
    // (approximate: the same face over most of the draw, a face's colour 192 from another's; the ramps across each
    // face, a texel's 4 levels, as near as the coordinates)
    off = differing(96, &lit, &worst);
    fprintf(stderr, "reflection: %u of %u lit pixels of another face, %u off by more than 24\n", (unsigned)off,
            (unsigned)lit, (unsigned)differing(24, &lit, &worst));
    ASSERT(lit > 20000u);
    ASSERT(off < lit / 4u); // (the coordinate's error about 0.06 of the map's width: fit.py's, for a cube map of six
                            // faces of one colour each about 1 in 5 pixels near an edge)
    PASS();
}

TEST the_reflection_exact_where_the_eye_looks_down_z(void) {
    // (the normals toward +z and the eye far along it: the classic sphere map from the normal, the processor's to
    // within GX's rounding)
    static const float above[3] = {0.0f, 0.0f, 4000.0f};
    WlD3d8DrawStats st;
    uint32_t lit, off;
    int worst;

    g_facing = 1;
    draw(true, true, above, k_k, k_a, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    draw(false, true, above, k_k, k_a, &st);
    g_facing = 0;
    ASSERT_EQ(1u, st.approx_tex_draws);
    off = differing(8, &lit, &worst);
    fprintf(stderr, "reflection down z: %u of %u lit pixels off by more than 8, the largest %d\n", (unsigned)off,
            (unsigned)lit, worst);
    ASSERT(lit > 20000u);
    ASSERT(off < lit / 50u); // (a face's edge may move a pixel: the processor's normal of a blend not of unit length)
    PASS();
}

TEST an_eye_that_sees_the_draw_spread_wide_stays_the_processors(void) {
    static const float near[3] = {0.0f, 0.0f, 2.5f};
    WlD3d8DrawStats st;
    uint32_t lit;
    int worst;

    draw(true, true, near, k_k, k_a, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    draw(false, true, near, k_k, k_a, &st);
    ASSERT_EQ(0u, st.approx_tex_draws);
    ASSERT_EQ(1u, st.approx_cpu_near);
    ASSERT_EQ(1u, st.skw_eval_draws); // (skinkeys: made by the processor from the position and normal, not run)
    ASSERT_EQ(0u, differing(0, &lit, &worst));
    ASSERT(lit > 20000u);
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_TEST(colour_1_lit_by_gx_along_the_eyes_direction);
    RUN_TEST(the_reflections_sphere_map_by_gx_from_the_normal);
    RUN_TEST(the_reflection_exact_where_the_eye_looks_down_z);
    RUN_TEST(an_eye_that_sees_the_draw_spread_wide_stays_the_processors);
    GREATEST_MAIN_END();
}
