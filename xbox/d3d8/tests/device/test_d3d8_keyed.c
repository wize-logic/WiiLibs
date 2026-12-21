// SPDX-License-Identifier: MIT
// A program keyed by one register (particles: keyed.c): bench_vsh_programs.inc's particles, Halo's billboards' shape
// (v8 a SHORT1 key of a frame, a type and a corner read by a0 from three tables; v0 the place in a cell, colour 0 v9
// faded by the depth), is drawn from each key's affine forms with its position by GX's transform unit, within a
// rounding of the way before (the program run for every vertex); with the switch d3d8particlesold
// (wl_d3d8_set_particles_old) as before, to the bit; a draw of more keys than the tables take is the processor's, as
// before. Drawn by wl/gxsoft.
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
enum { TEX = BASE + 0x60000u, PARTICLES = 200, VERTICES = 4 * PARTICLES, INDICES = 6 * PARTICLES, STRIDE = 8 };
enum { PARTICLE_PROGRAM = 9 }; // (bench_vsh_programs.inc's programs in order: rigid, skinned, reflect, skincube,
                               // posgen, skinlit, rigidlit, skinshiny, envlit, particles)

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

// the particles: each four corners of one place (v0 PBYTE3) and colour (v9 PBYTE3), v8 SHORT1 frame * 256 + type *
// 16 + corner (`spread`: the corner's nibble the particle's too, every vertex a key of its own); a triangle list
static void particles(bool spread) {
    uint32_t p, c, k = 0, va = VB;

    for (p = 0; p < PARTICLES; p++) {
        uint8_t x = (uint8_t)(p * 37u % 251u), y = (uint8_t)(p * 101u % 241u), z = (uint8_t)(p * 13u % 97u);
        uint32_t frame = p % 8u, type = p / 8u % 2u;

        for (c = 0; c < 4; c++, va += STRIDE) {
            uint8_t *v = g_arena + (va - BASE);
            uint32_t key = frame * 256u + type * 16u + c + (spread ? (p % 64u) * 4u * 256u + (p / 64u) * 32u : 0u);

            v[0] = x;
            v[1] = y;
            v[2] = z;
            v[3] = (uint8_t)(120u + p % 100u);
            v[4] = (uint8_t)(200u - p % 90u);
            v[5] = (uint8_t)(90u + p % 60u);
            wl_wr_le16(v + 6, (uint16_t)key);
        }
        {
            const uint16_t a = (uint16_t)(4u * p), quad[6] = {a, (uint16_t)(a + 1u), (uint16_t)(a + 2u), a,
                                                              (uint16_t)(a + 2u), (uint16_t)(a + 3u)};

            for (c = 0; c < 6; c++, k++) {
                wl_wr_le16(g_arena + (IB - BASE) + 2u * k, quad[c]);
            }
        }
    }
}

// c[0..3] the eye's rows (at (0, -10, 1) looking along y, near 0.1, far 100), c[27] its forward, c[28] it, c[30]
// the key's scales, c[31] the cell's size, c[32..35] the corners, c[36..37] the types, c[40..55]
// the frames
static void constants(float turn) {
    const float q = 100.0f / 99.9f, cs = cosf(turn), sn = sinf(turn);
    const float m[4][4] = {{1.5f * cs, 1.5f * sn, 0, 1.5f * 10.0f * sn},
                           {0, 0, 2.0f, -2.0f},
                           {-sn * q, cs * q, 0, (10.0f * cs - 0.1f) * q},
                           {-sn, cs, 0, 10.0f * cs}};
    const float c27[5][4] = {{-sn, cs, 0, 0}, {0, -10, 1, 0}, {-4, 0, 0, 0}, {1.0f / 256.0f, 16, 0, 0}, {8, 8, 2, 0}};
    const float corners[6][4] = {{0, 0, -0.5f, 0}, {1, 0, 0.5f, 0}, {1, 1, 0.5f, 1}, {0, 1, -0.5f, 1},
                                 {1.2f, -0.05f, 2.4f, 3.2f}, {1.0f, -0.03f, 1.6f, 2.0f}};
    const float origin[4] = {-4, 0, 0, 1}, plane[4] = {0.05f, -0.02f, 1.0f, 0.1f};
    float frames[16][4];
    unsigned f;

    for (f = 0; f < 16; f++) {
        frames[f][0] = (float)(f % 4u) * 0.25f;
        frames[f][1] = (float)(f / 4u) * 0.25f;
        frames[f][2] = 0.25f + 0.0625f * (float)(f % 3u);
        frames[f][3] = 0.25f;
    }
    wl_d3d8_set_vertex_shader_constant(g_dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(g_dev, 27, &c27[0][0], 5);
    wl_d3d8_set_vertex_shader_constant(g_dev, 32, &corners[0][0], 6);
    wl_d3d8_set_vertex_shader_constant(g_dev, 40, &frames[0][0], 16);
    wl_d3d8_set_vertex_data(g_dev, 2, origin); // (v2 and v3 not streamed: the cell's origin and ground plane)
    wl_d3d8_set_vertex_data(g_dev, 3, plane);
}

// a device with particles; stage 0 a 16 x 16 texture times colour 0, blended by its alpha
static void begin(void) {
    // v0 PBYTE3, v9 PBYTE3, v8 SHORT1 from stream 0
    static const uint32_t decl[] = {0x20000000u, 0x40340000u | 0, 0x40340000u | 9, 0x40150000u | 8, 0xFFFFFFFFu};
    const uint32_t *function = g_programs;
    WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};
    WlD3d8Image im;
    uint32_t n, i;

    for (n = 0; n < PARTICLE_PROGRAM; n++) {
        function += 1u + 4u * (function[0] >> 16);
    }
    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    (void)wl_d3d8_create(&cfg, &g_dev);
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
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ALPHABLENDENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_SRCBLEND, 0x302u);  // SRCALPHA
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_DESTBLEND, 0x303u); // INVSRCALPHA
    // (a linear A8R8G8B8 16 x 16 texture of stripes)
    for (i = 0; i < 256; i++) {
        wl_wr_le32(g_arena + (TEX - BASE) + i * 4u, 0xC0000000u | ((i * 0x0F1u) & 0x00FFFFu) | (i % 3u) * 0x500000u);
    }
    memset(&im, 0, sizeof im);
    im.key = TEX + 0x8000u;
    im.data_va = TEX;
    im.format = 0x2u << 4 | 0x06u << 8 | 1u << 16 | 4u << 20 | 4u << 24;
    wl_d3d8_set_texture(g_dev, 0, &im);
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 4);   // MODULATE
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG1, 2); // TEXTURE
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG2, 0); // DIFFUSE
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_ALPHAOP, 4);   // MODULATE
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_ALPHAARG1, 2);
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_ALPHAARG2, 0);
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_COLOROP, 1); // DISABLE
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

// a frame of the particles into g_frame
static void frame(float turn) {
    constants(turn);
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

// the way before's picture (the switch on) into g_before
static void before(bool spread, float turn) {
    wl_d3d8_set_particles_old(true);
    begin();
    particles(spread);
    frame(turn);
    memcpy(g_before, g_frame, sizeof g_frame);
    end();
    wl_d3d8_set_particles_old(false);
}

TEST a_keyed_draw_is_made_from_each_keys_affine_forms(void) {
    WlD3d8DrawStats st;
    uint32_t lit, f, near;
    const float turns[3] = {0.0f, 0.3f, -0.45f};

    for (f = 0; f < 3; f++) {
        before(false, turns[f]);
        begin();
        particles(false);
        frame(turns[f]);
        // (the positions GX's of the affine forms': a pixel here and there along an edge)
        near = differing(2, &lit);
        ASSERT(lit > 4000u);
        if (near > lit / 100u) {
            fprintf(stderr, "turn %g: %u of %u pixels differ\n", (double)turns[f], (unsigned)near, (unsigned)lit);
            FAIL();
        }
        wl_d3d8_draw_stats(g_dev, &st);
        ASSERT_EQ(1u, st.keyed_draws);
        ASSERT_EQ((uint32_t)VERTICES, st.keyed_vertices);
        ASSERT_EQ(64u, st.keyed_keys); // (8 frames, 2 types, 4 corners)
        ASSERT_EQ(0u, st.keyed_cpu_many + st.keyed_cpu_check);
        end();
    }
    PASS();
}

TEST the_switch_keeps_the_draw_as_before(void) {
    WlD3d8DrawStats st;
    uint32_t lit;

    before(false, 0.3f);
    wl_d3d8_set_particles_old(true);
    begin();
    particles(false);
    frame(0.3f);
    ASSERT_EQ(0u, differing(0, &lit));
    ASSERT(lit > 4000u);
    wl_d3d8_draw_stats(g_dev, &st);
    ASSERT_EQ(0u, st.keyed_draws);
    end();
    wl_d3d8_set_particles_old(false);
    PASS();
}

TEST a_draw_of_too_many_keys_is_the_processors(void) {
    WlD3d8DrawStats st;
    uint32_t lit;

    before(true, 0.3f);
    begin();
    particles(true);
    frame(0.3f);
    ASSERT_EQ(0u, differing(0, &lit)); // (as before, to the bit)
    wl_d3d8_draw_stats(g_dev, &st);
    ASSERT_EQ(0u, st.keyed_draws);
    ASSERT_EQ(1u, st.keyed_cpu_many);
    end();
    PASS();
}

SUITE(d3d8_keyed) {
    RUN_TEST(a_keyed_draw_is_made_from_each_keys_affine_forms);
    RUN_TEST(the_switch_keeps_the_draw_as_before);
    RUN_TEST(a_draw_of_too_many_keys_is_the_processors);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(d3d8_keyed);
    GREATEST_MAIN_END();
}
