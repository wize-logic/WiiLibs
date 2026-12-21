// SPDX-License-Identifier: MIT
// skinarrays (vbcache.c): a skinned draw of a buffer drawn before is drawn from arrays made once (its words of the
// vertices' inputs alone, each vertex's key and matrix bytes), its plan made from a few stand-in vertices, GX reading
// each vertex's words at its index beside its matrix byte (gx_direct.h's mixed layout): every frame to the bit the
// frame of every vertex fetched, made and sent (the switch d3d8skinarraysold), the nodes moved at each frame; bytes
// stored into the buffer drawn at once; approxskin's two bytes a vertex (a texture matrix's) too, and its buffer made
// once the eye is off it after frames refused for its reflection's words near the eye (skinarrays2). Synthetic scenes
// (bench_vsh_programs.inc's skinweights, as test_d3d8_rigidskin.c's, and skinshiny, bench_d3d8_vsh.c's), drawn by
// wl/gxsoft under the test's write watch.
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
enum { COLS = 24, ROWS = 18, VERTICES = COLS * ROWS, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32, KEPT = 256 };
enum { FRAMES = 4 };
// (bench_vsh_programs.inc's programs in order: rigid, skinned, reflect, skincube, posgen, skinlit, rigidlit, skinshiny,
// envlit, particles, skinweights, skinsquare)
enum { SKINSHINY = 7, SKINWEIGHTS = 10 };

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

static uint8_t *g_arena;
static uint8_t g_frames[2][FRAMES][W * H * 4];
static WlGxDirectVertex g_kept[2][FRAMES][KEPT];
static uint8_t g_vertex_arena[256u << 10] __attribute__((aligned(32)));
static uint32_t g_stores; // the test's stores the watch has seen
static unsigned g_near;   // the first frames whose eye is amid skinshiny's vertices (approxskin's reflection refused)
static WlD3d8Device *g_dev;

static void *arena_ptr(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx;
    if (va < BASE || va - BASE > ARENA || bytes > ARENA - (va - BASE)) {
        return NULL;
    }
    return g_arena + (va - BASE);
}

static uint32_t arena_watch(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx, (void)va, (void)bytes;
    return g_stores + 1u;
}

static bool arena_written(void *ctx, uint32_t va, uint32_t bytes, uint32_t stamp) {
    (void)ctx, (void)va, (void)bytes;
    return stamp != g_stores + 1u;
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

static void indices(void) {
    uint32_t r, c, k = 0;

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

// test_d3d8_rigidskin.c's grid (its weights each vertex's own, snapped by rigidskin): v0 FLOAT3, v1 FLOAT2 (two
// nodes' first rows), v2 NORMPACKED3, v3 FLOAT1 (the first node's weight), v4 NORMSHORT2; `lift` moves row 2 up
static void weights_grid(float lift) {
    uint32_t r, c, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            float a = 2.5f * (float)c / (COLS - 1) - 1.25f, b = 1.6f * (float)r / (ROWS - 1) - 0.8f;
            float n[3] = {sinf(a) * cosf(b), sinf(b), -cosf(a) * cosf(b)};
            uint32_t node = r < ROWS / 2 ? 0u : 1u;

            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1));
            putf(va + 4, -1.5f + 3.0f * (float)r / (ROWS - 1) + (r == 2 ? lift : 0.0f));
            putf(va + 8, 4.0f + 4.0f * (float)r / (ROWS - 1));
            putf(va + 12, (float)(3u * node));
            putf(va + 16, (float)(3u * node + 3u));
            wl_wr_le32(g_arena + (va + 20 - BASE), packed(n[0], n[1], n[2]));
            putf(va + 24, (float)((r * COLS + c) % 37u) / 36.0f);
            wl_wr_le16(g_arena + (va + 28 - BASE), (uint16_t)(c * 1000u));
            wl_wr_le16(g_arena + (va + 30 - BASE), (uint16_t)(r * 1000u));
        }
    }
    indices();
}

// test_d3d8_rigidskin.c's constants: a perspective, two lights, three nodes each turned `turn` more than the last
static void weights_constants(float turn) {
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

// bench_d3d8_vsh.c's grid (unit normals): v0 FLOAT3, v1 FLOAT1 (a node's first row of four), v2 NORMPACKED3 (up),
// v4 and v5 NORMSHORT2
static void shiny_grid(float lift) {
    uint32_t r, c, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1));
            putf(va + 4, -1.5f + 3.0f * (float)r / (ROWS - 1) + (r == 2 ? lift : 0.0f));
            putf(va + 8, 4.0f + 4.0f * (float)r / (ROWS - 1));
            putf(va + 12, (float)(3u * ((r * COLS + c) % 4u)));
            wl_wr_le32(g_arena + (va + 16 - BASE), 0x3FFu << 11);
            wl_wr_le16(g_arena + (va + 20 - BASE), (uint16_t)(c * 1000u));
            wl_wr_le16(g_arena + (va + 22 - BASE), (uint16_t)(r * 1000u));
            wl_wr_le16(g_arena + (va + 24 - BASE), (uint16_t)(c * 500u));
            wl_wr_le16(g_arena + (va + 26 - BASE), (uint16_t)(r * 500u));
        }
    }
    indices();
}

// bench_d3d8_vsh.c's skinshiny constants: a perspective, the light, five nodes each moved by `turn`; near: the eye amid
// the vertices
static void shiny_constants(float turn, bool near) {
    const float q = 100.0f / 99.9f;
    const float m[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, q, -q * 0.1f}, {0, 0, 1, 0}};
    const float more[6][4] = {{4, 4, 1, 1}, {0.2f, 0.2f, 0.2f, 1}, {-0.01f, 1.05f, 0, 0}, {0, 0, 0, 1},
                              {0, 0.7f, -0.7f, 0}, {0.8f, 0.8f, 0.7f, 0}};
    const float c25[5][4] = {{0.0f, 0.5f, -60.0f, 2.0f}, {-0.6f, 0.2f, -0.2f, 0}, {0.2f, 0.25f, 0.3f, 0},
                             {0.5f, 0.5f, 0.5f, 0.5f}, {0.75f, 1.0f, 0.4f, 0}};
    const float c45[4] = {0.5f, 0.5f, 0.5f, 0.5f};
    float nodes[15][4];
    unsigned k;

    wl_d3d8_set_vertex_shader_constant(g_dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(g_dev, 4, &more[0][0], 6);
    memset(nodes, 0, sizeof nodes);
    for (k = 0; k < 5; k++) {
        const float t = turn * 0.1f * (float)k;

        nodes[3 * k][0] = nodes[3 * k + 1][1] = cosf(t);
        nodes[3 * k][1] = -sinf(t);
        nodes[3 * k + 1][0] = sinf(t);
        nodes[3 * k + 2][2] = 1.0f;
        nodes[3 * k][3] = 0.01f * (float)k + turn * 0.02f;
    }
    const float eye[4] = {0.0f, 0.0f, 6.0f, 2.0f};

    wl_d3d8_set_vertex_shader_constant(g_dev, 25, &c25[0][0], 5);
    if (near) {
        wl_d3d8_set_vertex_shader_constant(g_dev, 25, eye, 1);
    }
    wl_d3d8_set_vertex_shader_constant(g_dev, 30, &nodes[0][0], 15);
    wl_d3d8_set_vertex_shader_constant(g_dev, 45, c45, 1);
}

// FRAMES frames of the scene (old: the switch d3d8skinarraysold), the nodes moved at each; `store`: the buffer stored
// into before frame `store` (the watch sees it); each frame's picture and first vertices into g_frames[run],
// g_kept[run]; the statistics at the end
static void frames(unsigned scene, bool old, unsigned run, unsigned store, WlD3d8DrawStats *st) {
    static const uint32_t wdecl[] = {0x20000000u,      0x40320000u | 0, 0x40220000u | 1, 0x40160000u | 2,
                                     0x40120000u | 3, 0x40210000u | 4, 0xFFFFFFFFu};
    static const uint32_t sdecl[] = {0x20000000u,     0x40320000u | 0, 0x40120000u | 1, 0x40160000u | 2,
                                     0x40210000u | 4, 0x40210000u | 5, 0xFFFFFFFFu};
    const bool shiny = scene == SKINSHINY;
    WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};
    WlD3d8VertexShader *vs = NULL;
    WlD3d8Image im;
    uint32_t words, f, s;
    const uint32_t *function = program(scene, &words);

    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    cfg.mem.watch = arena_watch;
    cfg.mem.written = arena_written;
    cfg.vertex_arena = g_vertex_arena;
    cfg.vertex_arena_bytes = sizeof g_vertex_arena;
    (void)wl_d3d8_create(&cfg, &g_dev);
    wl_d3d8_set_skinarrays_old(old);
    (void)wl_d3d8_create_vertex_shader(g_dev, shiny ? sdecl : wdecl, shiny ? 7u : 7u, function, words, &vs);
    wl_d3d8_set_vertex_shader(g_dev, vs);
    wl_d3d8_set_viewport(g_dev, &vp);
    wl_d3d8_set_stream_source(g_dev, 0, VB, STRIDE);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZWRITEENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZFUNC, 0x203u); // LESSEQUAL
    if (shiny) {
        // (bench_d3d8_vsh.c's skinshiny stages: 4 x 4 A8R8G8B8 textures, stage 1 a cube map times colour 1)
        memset(&im, 0, sizeof im);
        im.key = 0x5000u;
        im.data_va = TEX;
        im.format = 0x2u << 4 | 0x06u << 8 | 1u << 16 | 2u << 20 | 2u << 24;
        for (s = 0; s < 0x600u; s++) {
            g_arena[TEX - BASE + s] = (uint8_t)(s * 37u);
        }
        for (s = 0; s < 2; s++) {
            WlD3d8Image cm = im;

            cm.key = 0x5001u;
            cm.format |= 1u << 2;
            wl_d3d8_set_texture(g_dev, s, s == 1 ? &cm : &im);
            wl_d3d8_set_texture_stage_state(g_dev, s, WL_D3D8_TSS_COLOROP, 4);   // MODULATE
            wl_d3d8_set_texture_stage_state(g_dev, s, WL_D3D8_TSS_COLORARG1, 2); // TEXTURE
            wl_d3d8_set_texture_stage_state(g_dev, s, WL_D3D8_TSS_COLORARG2, s == 0 ? 0u : 4u);
            wl_d3d8_set_texture_stage_state(g_dev, s, WL_D3D8_TSS_TEXCOORDINDEX, s);
        }
        wl_d3d8_set_texture_stage_state(g_dev, 2, WL_D3D8_TSS_COLOROP, 1); // DISABLE
    } else {
        wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1
        wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG1, 0); // DIFFUSE
    }
    if (shiny) {
        shiny_grid(0.0f);
    } else {
        weights_grid(0.0f);
    }
    for (f = 0; f < FRAMES; f++) {
        if (f == store && store != 0) {
            g_stores++; // (the buffer's row 2 moved: the watch sees it)
            if (shiny) {
                shiny_grid(0.25f);
            } else {
                weights_grid(0.25f);
            }
        }
        wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
        if (shiny) {
            shiny_constants(0.1f * (float)f, f < g_near);
        } else {
            weights_constants(0.1f + 0.05f * (float)f);
        }
        wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
        memcpy(g_kept[run][f], wl_host_gx_direct()->vertices, sizeof g_kept[run][f]);
        wl_d3d8_present(g_dev);
        (void)wl_d3d8_read_frame(g_dev, g_frames[run][f], W, H);
    }
    wl_d3d8_draw_stats(g_dev, st);
    wl_d3d8_set_vertex_shader(g_dev, NULL);
    wl_d3d8_delete_vertex_shader(g_dev, vs);
    wl_d3d8_destroy(g_dev);
    wl_d3d8_set_skinarrays_old(false);
    g_dev = NULL;
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(g_arena);
    g_arena = NULL;
}

static uint32_t lit_pixels(const uint8_t *frame) {
    uint32_t i, lit = 0;

    for (i = 0; i < (uint32_t)W * H; i++) {
        lit += (frame[4 * i] | frame[4 * i + 1] | frame[4 * i + 2]) != 0 ? 1u : 0u;
    }
    return lit;
}

TEST skinned_frames_from_arrays_as_every_vertex_sent(void) {
    WlD3d8DrawStats on, off;
    unsigned f;

    frames(SKINWEIGHTS, true, 0, 0, &off);
    frames(SKINWEIGHTS, false, 1, 0, &on);
    ASSERT_EQ(0u, off.ska_draws);
    ASSERT_EQ((uint32_t)FRAMES, on.skin_draws);
    ASSERT_EQ(1u, on.ska_seen);  // (frame 0: first seen)
    ASSERT_EQ(1u, on.ska_made);  // (frame 1: made from its words, drawn from them)
    ASSERT_EQ((uint32_t)FRAMES - 1u, on.ska_draws);
    ASSERT_EQ(0u, on.ska_missed + on.ska_refused);
    ASSERT_EQ((uint32_t)(FRAMES - 1) * VERTICES, on.ska_vertices);
    ASSERT_EQ((uint32_t)(FRAMES - 1) * INDICES, on.ska_refs);
    ASSERT(on.ska_standins > 0u && on.ska_standins < (uint32_t)VERTICES / 4u); // (frames 2 and 3's stand-ins alone)
    for (f = 0; f < FRAMES; f++) {
        ASSERT_EQ(0, memcmp(g_kept[0][f], g_kept[1][f], sizeof g_kept[0][f]));
        ASSERT_EQ(0, memcmp(g_frames[0][f], g_frames[1][f], sizeof g_frames[0][f]));
        ASSERT(lit_pixels(g_frames[1][f]) > 20000u);
    }
    // (the nodes moved: the frames differ from one another)
    ASSERT(memcmp(g_frames[1][1], g_frames[1][3], sizeof g_frames[1][1]) != 0);
    PASS();
}

TEST bytes_stored_into_a_skinned_buffer_are_drawn_at_once(void) {
    WlD3d8DrawStats on, off;
    unsigned f;

    frames(SKINWEIGHTS, true, 0, 2, &off);
    frames(SKINWEIGHTS, false, 1, 2, &on);
    ASSERT_EQ(2u, on.ska_made);  // (frame 1; frame 2 found it changed, drawn as before; made again at frame 3)
    ASSERT(on.vbc_changed >= 1u);
    for (f = 0; f < FRAMES; f++) {
        ASSERT_EQ(0, memcmp(g_kept[0][f], g_kept[1][f], sizeof g_kept[0][f]));
        ASSERT_EQ(0, memcmp(g_frames[0][f], g_frames[1][f], sizeof g_frames[0][f]));
    }
    ASSERT(memcmp(g_frames[1][1], g_frames[1][2], sizeof g_frames[1][1]) != 0);
    PASS();
}

TEST approxskins_texture_matrix_byte_beside_the_arrays(void) {
    WlD3d8DrawStats on, off;
    unsigned f;

    frames(SKINSHINY, true, 0, 0, &off);
    frames(SKINSHINY, false, 1, 0, &on);
    ASSERT_EQ(0u, off.ska_draws);
    ASSERT_EQ((uint32_t)FRAMES, on.approx_tex_draws); // (the reflection GX's: two matrix bytes a vertex)
    ASSERT_EQ(1u, on.ska_made);
    ASSERT_EQ((uint32_t)FRAMES - 1u, on.ska_draws);
    ASSERT_EQ(0u, on.ska_missed + on.ska_refused);
    for (f = 0; f < FRAMES; f++) {
        ASSERT_EQ(0, memcmp(g_kept[0][f], g_kept[1][f], sizeof g_kept[0][f]));
        ASSERT_EQ(0, memcmp(g_frames[0][f], g_frames[1][f], sizeof g_frames[0][f]));
        ASSERT(lit_pixels(g_frames[1][f]) > 20000u);
    }
    PASS();
}

TEST a_buffer_refused_near_the_eye_is_made_further_off(void) {
    WlD3d8DrawStats on, off;
    unsigned f;

    g_near = 2; // (frame 0 seen, frame 1 refused for its sphere words, frame 2 made, frame 3 drawn from the arrays)
    frames(SKINSHINY, true, 0, 0, &off);
    frames(SKINSHINY, false, 1, 0, &on);
    g_near = 0;
    ASSERT_EQ(2u, on.approx_tex_draws); // (the reflection GX's at frames 2 and 3 alone)
    ASSERT_EQ(1u, on.ska_refused);
    ASSERT_EQ(1u, on.ska_made);
    ASSERT_EQ(2u, on.ska_draws);
    for (f = 0; f < FRAMES; f++) {
        ASSERT_EQ(0, memcmp(g_kept[0][f], g_kept[1][f], sizeof g_kept[0][f]));
        ASSERT_EQ(0, memcmp(g_frames[0][f], g_frames[1][f], sizeof g_frames[0][f]));
    }
    PASS();
}

SUITE(skinarrays) {
    RUN_TEST(skinned_frames_from_arrays_as_every_vertex_sent);
    RUN_TEST(bytes_stored_into_a_skinned_buffer_are_drawn_at_once);
    RUN_TEST(approxskins_texture_matrix_byte_beside_the_arrays);
    RUN_TEST(a_buffer_refused_near_the_eye_is_made_further_off);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(skinarrays);
    GREATEST_MAIN_END();
}
