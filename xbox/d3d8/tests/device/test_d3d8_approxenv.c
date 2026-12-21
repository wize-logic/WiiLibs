// SPDX-License-Identifier: MIT
// A program draw from the vertex buffer's arrays (vbcache.c) with words made once from its vertices (approxenv:
// program.c d3d8_program_cached, d3d8_program_derive): bench_vsh_programs.inc's envlit, Halo's 10c30c53's shape (colour
// 0 lit by GX from the normal v2, its alpha v2's squared length; T1 v5 made of unit length, a cube map's direction no
// constant reaches), is drawn from the arrays from its second frame on, within a rounding of the way before (the
// sphere map's (s, t) the processor's where the way before has GX make it from the direction); with the switch
// d3d8approxenvold (wl_d3d8_set_approxenv_old) it is not kept, as before, to the bit; a normal not of unit length keeps
// it out of the arrays (GX's lighting would make it of unit length), drawn as before. vbroom: the arrays' columns (the
// registers' and the normal's apart, vbcache.c) draw the same frames to the bit as each entry's own block
// (wl_d3d8_set_vbroom_old). Drawn by wl/gxsoft.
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
enum { TEX = BASE + 0x60000u, COLS = 24, ROWS = 18, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32 };
enum { ENVLIT = 8 }; // (bench_vsh_programs.inc's programs in order: rigid, skinned, reflect, skincube, posgen, skinlit,
                     // rigidlit, skinshiny, envlit)

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

static uint8_t *g_arena;
static uint8_t g_frame[W * H * 4], g_before[W * H * 4];
static WlD3d8Device *g_dev;
static WlD3d8VertexShader *g_vs;

static void *arena_ptr(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx;
    if (va < BASE || va - BASE > ARENA || bytes > ARENA - (va - BASE)) {
        return NULL;
    }
    return g_arena + (va - BASE);
}

// the test's write watch: nothing is stored once the grid is made
static uint32_t arena_watch(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx, (void)va, (void)bytes;
    return 1u;
}

static bool arena_written(void *ctx, uint32_t va, uint32_t bytes, uint32_t stamp) {
    (void)ctx, (void)va, (void)bytes;
    return stamp != 1u;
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

// the grid: v0 FLOAT3 (x -2..2, y -1.5..1.5, z 4..8 down the rows), v2 NORMPACKED3 (a unit normal turning across the
// grid; times `short_normal` at vertex 100), v4 NORMSHORT2, v5 FLOAT3 (a direction turning the other way, twice unit
// length); a triangle list over it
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
            wl_wr_le32(g_arena + (va + 12 - BASE), packed(n[0] * s, n[1] * s, n[2] * s));
            wl_wr_le16(g_arena + (va + 16 - BASE), (uint16_t)(c * 1000u));
            wl_wr_le16(g_arena + (va + 18 - BASE), (uint16_t)(r * 1000u));
            putf(va + 20, -2.0f * sinf(2.0f * a) * cosf(b));
            putf(va + 24, 2.0f * sinf(1.5f * b));
            putf(va + 28, 2.0f * cosf(2.0f * a) * cosf(b));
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

// c[0..3] a perspective turned a little about y; c[5] the ambient, c[8] and c[9] light 0, c[26] and c[27] light 1,
// c[29].y the normal's scale (test_d3d8_lit.c's)
static void constants(void) {
    const float q = 100.0f / 99.9f, s = 0.2f, k = 0.98f;
    const float m[4][4] = {{k, 0, s, 0.3f}, {0, 1, 0, 0}, {-s * q, 0, k * q, 0.4f * q}, {-s, 0, k, 0.5f}};
    const float c5[4] = {0.2f, 0.15f, 0.1f, 1.0f};
    const float c8[2][4] = {{0.3f, -0.5f, 0.8f, 0}, {0.7f, 0.6f, 0.5f, 0}};
    const float c26[4][4] = {{-0.6f, 0.2f, -0.2f, 0}, {0.2f, 0.25f, 0.3f, 0}, {0, 0, 0, 0}, {1.0f, 1.0f, 0, 0}};

    wl_d3d8_set_vertex_shader_constant(g_dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(g_dev, 5, c5, 1);
    wl_d3d8_set_vertex_shader_constant(g_dev, 8, &c8[0][0], 2);
    wl_d3d8_set_vertex_shader_constant(g_dev, 26, &c26[0][0], 4);
}

// a device with envlit, the arrays' budget `kb` (0: off), the test's write watch; stage 0 colour 0, stage 1 a cube map
// of one colour a face (test_d3d8_vsh.c's) times it
static void begin(uint32_t kb) {
    static const uint32_t decl[] = {0x20000000u, 0x40320000u | 0, 0x40160000u | 2, 0x40210000u | 4, 0x40320000u | 5,
                                    0xFFFFFFFFu};
    static const uint32_t face[6] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFF00u, 0xFF00FFFFu, 0xFFFF00FFu};
    const uint32_t *function = g_programs;
    WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};
    WlD3d8Image im;
    uint32_t n, i;

    for (n = 0; n < ENVLIT; n++) {
        function += 1u + 4u * (function[0] >> 16);
    }
    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    cfg.mem.watch = arena_watch;
    cfg.mem.written = arena_written;
    (void)wl_d3d8_create(&cfg, &g_dev);
    wl_d3d8_set_vbcache(g_dev, kb);
    g_vs = NULL;
    (void)wl_d3d8_create_vertex_shader(g_dev, decl, sizeof decl / sizeof decl[0], function, 1u + 4u * (function[0] >> 16),
                                       &g_vs);
    wl_d3d8_set_vertex_shader(g_dev, g_vs);
    wl_d3d8_set_viewport(g_dev, &vp);
    wl_d3d8_set_stream_source(g_dev, 0, VB, STRIDE);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZWRITEENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZFUNC, 0x203u); // LESSEQUAL
    // (a swizzled A8R8G8B8 cube map of 8 x 8 faces)
    for (n = 0; n < 6; n++) {
        for (i = 0; i < 64; i++) {
            wl_wr_le32(g_arena + (TEX - BASE) + n * 256u + i * 4u, (face[n] & 0xFFC0C0C0u) | (i * 0x010101u & 0x3F3F3Fu));
        }
    }
    memset(&im, 0, sizeof im);
    im.key = TEX + 0x8000u;
    im.data_va = TEX;
    im.format = 4u | 0x2u << 4 | 0x06u << 8 | 1u << 16 | 3u << 20 | 3u << 24;
    wl_d3d8_set_texture(g_dev, 1, &im);
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG1, 0); // DIFFUSE
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_COLOROP, 4);   // MODULATE
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_COLORARG1, 2); // TEXTURE
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_COLORARG2, 1); // CURRENT
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_TEXCOORDINDEX, 1);
    wl_d3d8_set_texture_stage_state(g_dev, 2, WL_D3D8_TSS_COLOROP, 1); // DISABLE
}

static void end(void) {
    wl_d3d8_set_vertex_shader(g_dev, NULL);
    wl_d3d8_delete_vertex_shader(g_dev, g_vs);
    wl_d3d8_destroy(g_dev);
    g_dev = NULL;
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(g_arena);
    g_arena = NULL;
}

// a frame of the grid into g_frame
static void frame(void) {
    constants();
    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
    wl_d3d8_present(g_dev);
    (void)wl_d3d8_read_frame(g_dev, g_frame, W, H);
}

// pixels of g_frame that differ from g_before by more than tol in a channel, and those lit (not the clear's black)
static uint32_t differing(int tol, uint32_t *lit) {
    uint32_t i, n = 0, c;

    *lit = 0;
    for (i = 0; i < (uint32_t)W * H; i++) {
        for (c = 0; c < 3 && abs((int)g_frame[4 * i + c] - (int)g_before[4 * i + c]) <= tol; c++) {
        }
        n += c < 3 ? 1u : 0u;
        *lit += (g_frame[4 * i] | g_frame[4 * i + 1] | g_frame[4 * i + 2]) != 0 ? 1u : 0u;
    }
    return n;
}

// the way before's picture (the arrays off) into g_before
static void before(float short_normal) {
    begin(0);
    grid(short_normal);
    frame();
    memcpy(g_before, g_frame, sizeof g_frame);
    end();
}

TEST a_lit_draw_with_a_cube_maps_direction_is_drawn_from_arrays(void) {
    WlD3d8DrawStats st;
    uint32_t lit, f, near;

    before(1.0f);
    begin(256u);
    grid(1.0f);
    for (f = 0; f < 4; f++) {
        frame();
        // (the colours GX's lighting's either way; a sphere map's (s, t) the processor's or GX's from the direction:
        // a pixel here and there across a face's edge)
        near = differing(2, &lit);
        ASSERT(lit > 20000u);
        if (near > lit / 200u) {
            fprintf(stderr, "frame %u: %u of %u pixels differ\n", (unsigned)f, (unsigned)near, (unsigned)lit);
            FAIL();
        }
    }
    wl_d3d8_draw_stats(g_dev, &st);
    ASSERT_EQ(1u, st.vbc_made);
    ASSERT_EQ(3u, st.vbc_draws);
    ASSERT_EQ(3u, st.env_draws);
    ASSERT_EQ(3u, st.env_lit);
    ASSERT_EQ(3u * (uint32_t)(ROWS * COLS), st.env_vertices);
    ASSERT_EQ(0u, st.env_refused);
    end();
    PASS();
}

TEST the_switch_keeps_such_a_draw_as_before(void) {
    WlD3d8DrawStats st;
    uint32_t lit, f;

    before(1.0f);
    wl_d3d8_set_approxenv_old(true);
    begin(256u);
    grid(1.0f);
    for (f = 0; f < 3; f++) {
        frame();
        ASSERT_EQ(0u, differing(0, &lit));
    }
    wl_d3d8_draw_stats(g_dev, &st);
    ASSERT_EQ(0u, st.vbc_draws);
    ASSERT_EQ(0u, st.env_draws);
    end();
    wl_d3d8_set_approxenv_old(false);
    PASS();
}

TEST a_normal_not_of_unit_length_keeps_it_out_of_the_arrays(void) {
    WlD3d8DrawStats st;
    uint32_t lit, f;

    before(0.5f);
    begin(256u);
    grid(0.5f);
    for (f = 0; f < 3; f++) {
        frame();
        ASSERT_EQ(0u, differing(0, &lit)); // (lit by the processor, as before)
    }
    wl_d3d8_draw_stats(g_dev, &st);
    ASSERT_EQ(0u, st.vbc_draws);
    ASSERT_EQ(1u, st.env_refused);
    end();
    PASS();
}

// vbroom: v0 and the normal v2 as columns, colour 0 and the coordinates the entry's own: the frames of the arrays each
// entry's own block (d3d8vbroomold) to the bit
TEST the_columns_draw_what_an_entrys_own_block_draws(void) {
    static uint8_t own[W * H * 4];
    WlD3d8DrawStats st;
    uint32_t lit, f, pass;

    for (pass = 0; pass < 2; pass++) {
        wl_d3d8_set_vbroom_old(pass == 0);
        begin(256u);
        grid(1.0f);
        for (f = 0; f < 3; f++) {
            frame();
        }
        if (pass == 0) {
            memcpy(own, g_frame, sizeof own);
        } else {
            memcpy(g_before, own, sizeof g_before);
            ASSERT_EQ(0u, differing(0, &lit));
            ASSERT(lit > 20000u);
        }
        wl_d3d8_draw_stats(g_dev, &st);
        ASSERT_EQ(2u, st.env_draws);
        ASSERT_EQ(pass == 0 ? 0u : 2u, st.vbr_col_made); // (v0 and the normal v2: the coordinates derived words)
        end();
    }
    wl_d3d8_set_vbroom_old(false);
    PASS();
}

SUITE(d3d8_approxenv) {
    RUN_TEST(a_lit_draw_with_a_cube_maps_direction_is_drawn_from_arrays);
    RUN_TEST(the_switch_keeps_such_a_draw_as_before);
    RUN_TEST(a_normal_not_of_unit_length_keeps_it_out_of_the_arrays);
    RUN_TEST(the_columns_draw_what_an_entrys_own_block_draws);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(d3d8_approxenv);
    GREATEST_MAIN_END();
}
