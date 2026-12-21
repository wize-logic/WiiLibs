// SPDX-License-Identifier: MIT
// spheremap: a bumped reflection (Halo's environment specular: stage 3's cube map at the eye's reflection
// about the tangent frame's normal) drawn from the vertex buffer's arrays, its coordinate made by GX's texgen from the
// normal into the cube map's sphere map made again in the camera's frame (texture_cube.c), the processor running
// nothing at a vertex: within an approximation's distance of the processor's exact reflection (the switch
// d3d8spheremapold) for an eye far behind the camera (the infinite viewer the approximation takes); the camera's map
// made again only when the camera turns; the conversion of the sphere map itself, in the cube's own frame, the picture
// it came from. Synthetic scenes (bench_vsh_programs.inc's reflect), drawn by wl/gxsoft.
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
#include "xbox/d3d8/device/d3d8_internal.h"
#include "xbox/d3d8/device/device.h"

enum { BASE = 0x10000u, ARENA = 0x100000u, W = 640, H = 480, VB = BASE + 0x1000u, IB = BASE + 0x40000u };
enum { TEX = BASE + 0x60000u };
enum { COLS = 24, ROWS = 18, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32 };
enum { REFLECT = 2 }; // (bench_vsh_programs.inc's programs in order: rigid, skinned, reflect, ...)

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

// the test's write watch: nothing is stored once the grid is made
static uint32_t arena_watch(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx, (void)va, (void)bytes;
    return 1u;
}

static bool arena_written(void *ctx, uint32_t va, uint32_t bytes, uint32_t stamp) {
    (void)ctx, (void)va, (void)bytes, (void)stamp;
    return false;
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
// grid, toward the camera's -z), v4 and v5 NORMSHORT2
static void grid(void) {
    uint32_t r, c, k = 0, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            float a = 1.6f * (float)c / (COLS - 1) - 0.8f, b = 1.2f * (float)r / (ROWS - 1) - 0.6f;

            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1));
            putf(va + 4, -1.5f + 3.0f * (float)r / (ROWS - 1));
            putf(va + 8, 4.0f + 4.0f * (float)r / (ROWS - 1));
            putf(va + 12, 0.0f);
            wl_wr_le32(g_arena + (va + 16 - BASE), packed(sinf(a) * cosf(b), sinf(b), -cosf(a) * cosf(b)));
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

// c[0..3] a perspective (near 0.1, far 100) turned `turn` radians about y, c[4] the bump map's scale, c[5] colour 0,
// c[22] the eye, `eye_z` along the camera's -z
static void constants(WlD3d8Device *dev, float turn, float eye_z) {
    const float q = 100.0f / 99.9f, cs = cosf(turn), sn = sinf(turn);
    const float m[4][4] = {{cs, 0, -sn, 0}, {0, 1, 0, 0}, {sn * q, 0, cs * q, -q * 0.1f}, {sn, 0, cs, 0}};
    const float c4[2][4] = {{1, 1, 1, 1}, {1, 1, 1, 1}};
    const float eye[4] = {-sn * eye_z, 0.0f, -cs * eye_z, 1.0f};

    wl_d3d8_set_vertex_shader_constant(dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(dev, 4, &c4[0][0], 2);
    wl_d3d8_set_vertex_shader_constant(dev, 22, eye, 1);
}

static WlD3d8Device *g_dev;
static WlD3d8VertexShader *g_vs;

// a device drawing the reflect program's grid: stages 2 and 3 a cube map of 8 x 8 faces (one colour a face, a ramp
// across each), the pixel shader's r0 = t3 times t2 (stage 2's the normalization cube map, made per vertex as colour 1),
// the final combiner's D r0
static void open_device(bool old) {
    static const uint32_t decl[] = {0x20000000u, 0x40320000u | 0, 0x40120000u | 1, 0x40160000u | 2,
                                    0x40210000u | 4, 0x40210000u | 5, 0xFFFFFFFFu};
    static const uint32_t face[6] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFF00u, 0xFF00FFFFu, 0xFFFF00FFu};
    const uint32_t *function = g_programs;
    static WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};
    WlD3d8Image im;
    uint32_t def[60], n, i;

    for (n = 0; n < REFLECT; n++) {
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
    wl_d3d8_set_spheremap_old(old);
    (void)wl_d3d8_create_vertex_shader(g_dev, decl, sizeof decl / sizeof decl[0], function,
                                       1u + 4u * (function[0] >> 16), &g_vs);
    wl_d3d8_set_vertex_shader(g_dev, g_vs);
    wl_d3d8_set_viewport(g_dev, &vp);
    wl_d3d8_set_stream_source(g_dev, 0, VB, STRIDE);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    for (n = 0; n < 6; n++) {
        for (i = 0; i < 64; i++) {
            wl_wr_le32(g_arena + (TEX - BASE) + n * 256u + i * 4u, (face[n] & 0xFFC0C0C0u) | (i * 0x010101u & 0x3F3F3Fu));
        }
    }
    memset(&im, 0, sizeof im);
    im.key = TEX + 0x8000u;
    im.data_va = TEX;
    im.format = 4u | 0x2u << 4 | 0x06u << 8 | 1u << 16 | 3u << 20 | 3u << 24;
    wl_d3d8_set_texture(g_dev, 2, &im);
    wl_d3d8_set_texture(g_dev, 3, &im);
    memset(def, 0, sizeof def);
    def[WL_XBOX_PSH_COMBINER_COUNT] = 0x00000001u;
    def[WL_XBOX_PSH_RGB_INPUTS0] = 0x0b0a0000u;
    def[WL_XBOX_PSH_RGB_OUTPUTS0] = 0x000000c0u;
    def[WL_XBOX_PSH_FINAL_INPUTS_ABCD] = 0x0000000cu;
    def[WL_XBOX_PSH_FINAL_INPUTS_EFG] = 0x00001c00u;
    def[54] = 0x01u | 0x11u << 5 | 0x0Bu << 10 | 0x0Cu << 15; // (PSTextureModes)
    wl_d3d8_set_pixel_shader(g_dev, def, 60);
    grid();
}

static void draw(float turn, float eye_z) {
    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    constants(g_dev, turn, eye_z);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
    wl_d3d8_present(g_dev);
}

static void close_device(WlD3d8DrawStats *st) {
    (void)wl_d3d8_read_frame(g_dev, g_frame, W, H);
    wl_d3d8_draw_stats(g_dev, st);
    wl_d3d8_set_vertex_shader(g_dev, NULL);
    wl_d3d8_delete_vertex_shader(g_dev, g_vs);
    wl_d3d8_destroy(g_dev);
    wl_d3d8_set_spheremap_old(false);
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(g_arena);
    g_arena = NULL;
}

// pixels of g_frame that differ from g_before by more than tol in a channel, those lit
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

TEST the_reflection_by_gx_from_the_normal_for_a_far_eye(void) {
    WlD3d8DrawStats st;
    uint32_t lit, off, n;

    open_device(true);
    for (n = 0; n < 3; n++) {
        draw(0.3f, 4000.0f);
    }
    close_device(&st);
    memcpy(g_before, g_frame, sizeof g_frame);
    ASSERT_EQ(0u, st.sm_draws);
    open_device(false);
    for (n = 0; n < 3; n++) {
        draw(0.3f, 4000.0f);
    }
    close_device(&st);
    // (from the arrays from the second draw on; one map made)
    ASSERT(st.sm_draws >= 1u);
    ASSERT_EQ(1u, st.sm_made);
    // (approximate: the same face nearly everywhere, a face's colour 192 from another's; the camera's map a resampling
    // of the cube's sphere map, nearest texel)
    off = differing(96, &lit);
    fprintf(stderr, "spheremap, far eye: %u of %u lit pixels of another face, %u off by more than 24\n", (unsigned)off,
            (unsigned)lit, (unsigned)differing(24, &lit));
    ASSERT(lit > 20000u);
    ASSERT(off < lit / 50u);
    PASS();
}

TEST the_camera_map_made_again_only_when_the_camera_turns(void) {
    WlD3d8DrawStats st;
    uint32_t n;

    open_device(false);
    for (n = 0; n < 6; n++) {
        draw(0.3f + 0.01f * (float)n, 10.0f); // (turned 0.05 radians in all: under 4 degrees)
    }
    wl_d3d8_draw_stats(g_dev, &st);
    ASSERT_EQ(1u, st.sm_made);
    draw(0.5f, 10.0f); // (11 degrees from the map's frame)
    close_device(&st);
    ASSERT_EQ(2u, st.sm_made);
    ASSERT(st.sm_draws >= 6u);
    PASS();
}

TEST the_camera_map_in_the_cubes_frame_is_the_cubes_sphere_map(void) {
    enum { S = 64 };
    static const float q[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    static uint8_t in[S * S * 4], out[S * S * 4];
    uint32_t i, same = 0;

    for (i = 0; i < sizeof in; i++) {
        in[i] = (uint8_t)(i * 2654435761u >> 24);
    }
    d3d8_spheremap_make(in, S, q, out, S);
    for (i = 0; i < sizeof in; i += 2) {
        // (a texel's A and R, or its G and B)
        same += in[i] == out[i] && in[i + 1] == out[i + 1] ? 1u : 0u;
    }
    // (inside the disc each texel its own; outside it the rim's, as the cube's sphere map made them)
    fprintf(stderr, "spheremap in the cube's frame: %u of %u texel halves the same\n", (unsigned)same,
            (unsigned)(sizeof in / 2));
    ASSERT(same > (uint32_t)(sizeof in / 2) * 3u / 4u);
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_TEST(the_reflection_by_gx_from_the_normal_for_a_far_eye);
    RUN_TEST(the_camera_map_made_again_only_when_the_camera_turns);
    RUN_TEST(the_camera_map_in_the_cubes_frame_is_the_cubes_sphere_map);
    GREATEST_MAIN_END();
}
