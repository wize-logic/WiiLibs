// SPDX-License-Identifier: MIT
// litplan: a skinned draw's per-vertex passes made fewer (program.c blend_words_one, program_light.c
// blend_normals_one, the alpha slice compiled: slice_compile) give GX what the passes before gave it, to the bit (the
// switch d3d8litplanold: wl_d3d8_set_litplan_old), and nothing of one draw's lighting or blend is taken by the next:
// a light or a bone moved between two draws draws what a device drawing it first draws. Synthetic scenes
// (bench_vsh_programs.inc's skinpoint: point-lit, an alpha of the world position; blended by the processor, or on
// GX's palette), drawn by wl/gxsoft.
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
enum { SKINPOINT = 12 }; // (bench_vsh_programs.inc's 13th: test_d3d8_skinrest.c's)

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

// a draw's picture and what GX took of it
typedef struct Shot {
    uint8_t frame[W * H * 4];
    WlGxDirectVertex kept[KEPT];
    WlGxDirectLighting lighting;
    WlD3d8DrawStats st;
} Shot;

// a scene: the point light's place and the third node's turn
typedef struct Scene {
    float light_x, turn;
} Scene;

static uint8_t *g_arena;
static WlD3d8Device *g_dev;
static WlD3d8VertexShader *g_vs;
static Shot g_a, g_b, g_c;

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

// test_d3d8_skinrest.c's grid: each vertex its own weight (blended by the processor), or 1 (GX's palette)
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

// test_d3d8_skinrest.c's constants (k 0, the light's colour 0.6 0.5 0.4), the light at x, the nodes turned by turn
static void constants(const Scene *sc) {
    const float q = 100.0f / 99.9f, s = 0.2f, kk = 0.98f;
    const float m[4][4] = {{kk, 0, s, 0.3f}, {0, 1, 0, 0}, {-s * q, 0, kk * q, 0.4f * q}, {-s, 0, kk, 0.5f}};
    const float c5[4] = {0.1f, 0.08f, 0.05f, 1.0f}, c7[4] = {0, 0, 0, 1};
    const float c8[2][4] = {{0.3f, -0.5f, 0.8f, 0}, {0.3f, 0.25f, 0.2f, 0}};
    const float c11[4] = {0.2f, 0.1f, 0.0f, 0.5f}, c17[4] = {sc->light_x, -0.2f, 5.0f, 0.0f};
    const float c19[4] = {0.6f, 0.5f, 0.4f, 0}, c29[4] = {0, 1.0f, 0, 0};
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
        float t = 0.1f * (float)n + (n == 1 ? sc->turn : 0.0f);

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

static void open_device(bool old, bool palette) {
    static const uint32_t decl[] = {0x20000000u,     0x40320000u | 0, 0x40220000u | 1, 0x40160000u | 2,
                                    0x40120000u | 3, 0x40210000u | 4, 0xFFFFFFFFu};
    static WlGxSoftConfig soft;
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
    wl_d3d8_set_litplan_old(old);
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
    grid(palette);
}

// one draw of the scene on the open device (its stats the draw's own: the device's since the last minus before)
static void shot(const Scene *sc, Shot *out) {
    WlD3d8DrawStats before;

    wl_d3d8_draw_stats(g_dev, &before);
    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    constants(sc);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
    memcpy(out->kept, wl_host_gx_direct()->vertices, sizeof out->kept);
    out->lighting = wl_host_gx_direct()->lighting;
    wl_d3d8_present(g_dev);
    (void)wl_d3d8_read_frame(g_dev, out->frame, W, H);
    wl_d3d8_draw_stats(g_dev, &out->st);
    out->st.lit_draws -= before.lit_draws;
    out->st.lp_one_draws -= before.lp_one_draws;
    out->st.lp_slice_draws -= before.lp_slice_draws;
}

static void close_device(void) {
    wl_d3d8_set_vertex_shader(g_dev, NULL);
    wl_d3d8_delete_vertex_shader(g_dev, g_vs);
    wl_d3d8_destroy(g_dev);
    wl_d3d8_set_litplan_old(false);
    wl_d3d8_set_rigidskin_old(false);
    g_dev = NULL;
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(g_arena);
    g_arena = NULL;
}

static bool same_shot(const Shot *a, const Shot *b) {
    return memcmp(a->frame, b->frame, sizeof a->frame) == 0 && memcmp(a->kept, b->kept, sizeof a->kept) == 0 &&
           memcmp(&a->lighting, &b->lighting, sizeof a->lighting) == 0;
}

static uint32_t lit_pixels(const Shot *s) {
    uint32_t i, n = 0;

    for (i = 0; i < (uint32_t)W * H; i++) {
        n += (s->frame[4 * i] | s->frame[4 * i + 1] | s->frame[4 * i + 2]) != 0 ? 1u : 0u;
    }
    return n;
}

TEST the_fewer_passes_give_gx_what_the_passes_before_gave_it(void) {
    static const Scene sc = {0.5f, 0.0f};
    unsigned palette;

    for (palette = 0; palette < 2; palette++) {
        open_device(true, palette != 0);
        shot(&sc, &g_a);
        close_device();
        open_device(false, palette != 0);
        shot(&sc, &g_b);
        close_device();
        ASSERT_EQ(1u, g_a.st.lit_draws);
        ASSERT_EQ(1u, g_b.st.lit_draws);
        ASSERT_EQ(0u, g_a.st.lp_one_draws);
        ASSERT_EQ(0u, g_a.st.lp_slice_draws);
        ASSERT_EQ(palette != 0 ? 0u : 1u, g_b.st.lp_one_draws); // (blended by the processor: one pass)
        ASSERT_EQ(1u, g_b.st.lp_slice_draws);
        ASSERT(lit_pixels(&g_b) > 20000u);
        ASSERT(same_shot(&g_a, &g_b));
    }
    PASS();
}

// two draws on one device, the second moved (sc1), against a device drawing sc1 first: the same to the bit, and not
// the first draw's
static enum greatest_test_res moved_between_draws(const Scene *sc0, const Scene *sc1) {
    unsigned palette, old;

    for (old = 0; old < 2; old++) {
        for (palette = 0; palette < 2; palette++) {
            open_device(old != 0, palette != 0);
            shot(sc0, &g_a);
            shot(sc1, &g_b);
            close_device();
            open_device(old != 0, palette != 0);
            shot(sc1, &g_c);
            close_device();
            ASSERT_EQ(1u, g_b.st.lit_draws);
            ASSERT(same_shot(&g_b, &g_c));
            ASSERT(memcmp(g_a.frame, g_b.frame, sizeof g_a.frame) != 0);
        }
    }
    PASS();
}

TEST a_light_moved_between_two_draws_is_not_taken_from_the_first(void) {
    static const Scene a = {0.5f, 0.0f}, b = {-1.5f, 0.0f};

    CHECK_CALL(moved_between_draws(&a, &b));
    PASS();
}

TEST a_bone_moved_between_two_draws_is_not_taken_from_the_first(void) {
    static const Scene a = {0.5f, 0.0f}, b = {0.5f, 0.3f};

    CHECK_CALL(moved_between_draws(&a, &b));
    PASS();
}

SUITE(litplan) {
    RUN_TEST(the_fewer_passes_give_gx_what_the_passes_before_gave_it);
    RUN_TEST(a_light_moved_between_two_draws_is_not_taken_from_the_first);
    RUN_TEST(a_bone_moved_between_two_draws_is_not_taken_from_the_first);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(litplan);
    GREATEST_MAIN_END();
}
