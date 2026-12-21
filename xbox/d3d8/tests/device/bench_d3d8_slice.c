// SPDX-License-Identifier: MIT
// What a skinned draw's alpha slice costs the device (program_light.c: colour 0's alpha made from the world position
// at each vertex), counted under qemu (tools/qemu_icount.py --functions): test_d3d8_litplan.c's scene (bench_vsh_programs.inc's
// skinpoint, 432 vertices on GX's palette, or blended by the processor), drawn with nothing attached to the host's GX.
//
//     bench_d3d8_slice <draws> [palette|blend] [new|sliceold|litplanold] [move]
//
// sliceold: the slice's operations run as before (wl_d3d8_set_slice_old: slice_chunk's runs over a row's places);
// litplanold: slice_alpha's interpreter, a vertex at a time (wl_d3d8_set_litplan_old). move: the light moved at each
// draw (the slice's constants changed). Prints the draw statistics.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/endian.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/platform.h"
#include "xbox/d3d8/d3d8.h"
#include "xbox/d3d8/device/device.h"

enum { BASE = 0x10000u, ARENA = 0x100000u, VB = BASE + 0x1000u, IB = BASE + 0x40000u };
enum { COLS = 24, ROWS = 18, VERTICES = COLS * ROWS, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32 };
enum { SKINPOINT = 12 }; // (bench_vsh_programs.inc's 13th)

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

static uint8_t *g_arena;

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

// test_d3d8_litplan.c's grid: each vertex its own weight (blended by the processor), or 1 (GX's palette)
static void grid(int palette) {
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

// test_d3d8_litplan.c's constants, the light at x
static void constants(WlD3d8Device *dev, float light_x) {
    const float q = 100.0f / 99.9f, s = 0.2f, kk = 0.98f;
    const float m[4][4] = {{kk, 0, s, 0.3f}, {0, 1, 0, 0}, {-s * q, 0, kk * q, 0.4f * q}, {-s, 0, kk, 0.5f}};
    const float c5[4] = {0.1f, 0.08f, 0.05f, 1.0f}, c7[4] = {0, 0, 0, 1};
    const float c8[2][4] = {{0.3f, -0.5f, 0.8f, 0}, {0.3f, 0.25f, 0.2f, 0}};
    const float c11[4] = {0.2f, 0.1f, 0.0f, 0.5f}, c17[4] = {light_x, -0.2f, 5.0f, 0.0f};
    const float c19[4] = {0.6f, 0.5f, 0.4f, 0}, c29[4] = {0, 1.0f, 0, 0};
    float nodes[9][4];
    unsigned n;

    wl_d3d8_set_vertex_shader_constant(dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(dev, 5, c5, 1);
    wl_d3d8_set_vertex_shader_constant(dev, 7, c7, 1);
    wl_d3d8_set_vertex_shader_constant(dev, 8, &c8[0][0], 2);
    wl_d3d8_set_vertex_shader_constant(dev, 11, c11, 1);
    wl_d3d8_set_vertex_shader_constant(dev, 17, c17, 1);
    wl_d3d8_set_vertex_shader_constant(dev, 19, c19, 1);
    wl_d3d8_set_vertex_shader_constant(dev, 29, c29, 1);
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
    wl_d3d8_set_vertex_shader_constant(dev, 30, &nodes[0][0], 9);
}

int main(int argc, char **argv) {
    static const uint32_t decl[] = {0x20000000u,     0x40320000u | 0, 0x40220000u | 1, 0x40160000u | 2,
                                    0x40120000u | 3, 0x40210000u | 4, 0xFFFFFFFFu};
    const unsigned draws = argc > 1 ? (unsigned)atoi(argv[1]) : 10;
    const int palette = !(argc > 2 && strcmp(argv[2], "blend") == 0);
    const char *sw = argc > 3 ? argv[3] : "new";
    const int move = argc > 4 && strcmp(argv[4], "move") == 0;
    const uint32_t *function = g_programs;
    unsigned n, d;
    uint32_t words;
    WlD3d8Config cfg;
    WlD3d8Device *dev = NULL;
    WlD3d8VertexShader *vs = NULL;
    WlD3d8Viewport vp = {0, 0, 640, 480, 0.0f, 1.0f};
    WlD3d8DrawStats st;

    for (n = 0; n < SKINPOINT; n++) {
        function += 1u + 4u * (function[0] >> 16);
    }
    words = 1u + 4u * (function[0] >> 16);
    g_arena = calloc(1, ARENA);
    if (g_arena == NULL) {
        return 1;
    }
    wl_gx_init();
    wl_host_gx_direct_reset();
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    if (wl_d3d8_create(&cfg, &dev) != WL_OK) {
        return 1;
    }
    wl_d3d8_set_slice_old(strcmp(sw, "sliceold") == 0);   // (the switch d3d8sliceold)
    wl_d3d8_set_litplan_old(strcmp(sw, "litplanold") == 0); // (the switch d3d8litplanold)
    wl_d3d8_set_rigidskin_old(true); // (the exact blend: test_d3d8_litplan.c's)
    if (wl_d3d8_create_vertex_shader(dev, decl, sizeof decl / sizeof decl[0], function, words, &vs) != WL_OK) {
        return 1;
    }
    wl_d3d8_set_vertex_shader(dev, vs);
    wl_d3d8_set_viewport(dev, &vp);
    wl_d3d8_set_stream_source(dev, 0, VB, STRIDE);
    wl_d3d8_set_render_state(dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1
    wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_COLORARG1, 0); // DIFFUSE
    wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_ALPHAOP, 2);   // SELECTARG1
    wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_ALPHAARG1, 0); // DIFFUSE
    grid(palette);
    constants(dev, 0.5f);
    for (d = 0; d < draws; d++) {
        if (move) {
            constants(dev, 0.5f + 0.01f * (float)(d % 32u));
        }
        wl_d3d8_draw_indexed_vertices(dev, 5, INDICES, IB);
        if (d % 100u == 99u) {
            wl_d3d8_present(dev);
        }
    }
    wl_d3d8_present(dev);
    wl_d3d8_draw_stats(dev, &st);
    printf("slice %s %s%s: %u draws, lit by GX %u, alpha slices compiled %u\n", palette ? "palette" : "blend", sw,
           move ? " move" : "", draws, (unsigned)st.lit_draws, (unsigned)st.lp_slice_draws);
    wl_d3d8_set_vertex_shader(dev, NULL);
    wl_d3d8_delete_vertex_shader(dev, vs);
    wl_d3d8_destroy(dev);
    wl_d3d8_set_slice_old(false);
    wl_d3d8_set_litplan_old(false);
    wl_d3d8_set_rigidskin_old(false);
    wl_gx_shutdown();
    free(g_arena);
    return st.lit_draws == draws ? 0 : 1;
}
