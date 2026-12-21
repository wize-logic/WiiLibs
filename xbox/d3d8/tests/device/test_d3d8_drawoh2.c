// SPDX-License-Identifier: MIT
// drawoh2: a draw's words sent by reference (wl_gx_direct_vertices_refs, its references made relative only where the
// vertices' numbers are needed) and program.c's per-vertex loops with their choices made once a draw give GX what the
// way before gave it, to the bit (the switch d3d8drawoh2old: wl_d3d8_set_drawoh2_old): every primitive's vertices as
// GX took them, and the picture, for a lit skinned program (bench_vsh_programs.inc's skinpoint: blended by the
// processor, or on GX's palette) drawn as a list from index 0 and as strips and fans whose smallest index is not 0.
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
enum { COLS = 24, ROWS = 18, VERTICES = COLS * ROWS, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32 };
enum { SKINPOINT = 12 }; // (bench_vsh_programs.inc's 13th: test_d3d8_skinrest.c's)
// (the strips' and the fan's indices after the list's: a strip of rows 5 and 6, a fan about vertex 8 COLS + 7)
enum { STRIP = IB + 2u * INDICES, STRIP_N = 2 * COLS, FAN = STRIP + 2u * STRIP_N, FAN_N = 10 };

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

// what GX took: a digest of every primitive's kind, count and vertices, and how many vertices
typedef struct Shot {
    uint8_t frame[W * H * 4];
    uint64_t digest;
    uint32_t vertices, prims;
    WlD3d8DrawStats st;
} Shot;

// a scene: the point light's place and the third node's turn
typedef struct Scene {
    float light_x, turn;
} Scene;

static uint8_t *g_arena;
static WlD3d8Device *g_dev;
static WlD3d8VertexShader *g_vs;
static Shot g_a, g_b;
static Shot *g_into;

static void digest(uint64_t *h, const void *p, size_t bytes) {
    const uint8_t *b = (const uint8_t *)p;
    size_t i;

    for (i = 0; i < bytes; i++) {
        *h = (*h ^ b[i]) * 1099511628211ull;
    }
}

static void take(void *user, WlGxDirectPrim prim, const WlGxDirectVertex *vertices, uint32_t count) {
    uint32_t p = (uint32_t)prim;

    (void)user;
    if (g_into != NULL) {
        digest(&g_into->digest, &p, sizeof p);
        digest(&g_into->digest, &count, sizeof count);
        digest(&g_into->digest, vertices, (size_t)count * sizeof *vertices);
        g_into->vertices += count;
        g_into->prims++;
    }
}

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

// the strip (rows 5 and 6, alternating) and the fan (about 8 COLS + 7: its ring of neighbours), after the list's
static void strips(void) {
    static const int ring[FAN_N - 1][2] = {{-1, -1}, {0, -1}, {1, -1}, {1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}};
    uint32_t c, k;

    for (c = 0; c < COLS; c++) {
        wl_wr_le16(g_arena + (STRIP - BASE) + 4u * c, (uint16_t)(5u * COLS + c));
        wl_wr_le16(g_arena + (STRIP - BASE) + 4u * c + 2u, (uint16_t)(6u * COLS + c));
    }
    wl_wr_le16(g_arena + (FAN - BASE), (uint16_t)(8u * COLS + 7u));
    for (k = 0; k + 1u < FAN_N; k++) {
        wl_wr_le16(g_arena + (FAN - BASE) + 2u * (k + 1u),
                   (uint16_t)((8 + ring[k][1]) * COLS + 7 + ring[k][0]));
    }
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
    wl_d3d8_set_drawoh2_old(old);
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
    strips();
    wl_host_gx_direct_hook(take, NULL);
}

// the scene's draws on the open device (the strip, the fan, the strip again as a quad strip, the list), what GX
// took of them and the picture
static void shot(const Scene *sc, Shot *out) {
    memset(out, 0, sizeof *out);
    out->digest = 1469598103934665603ull;
    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    constants(sc);
    g_into = out;
    // (the strips and the fan first: no draw's words before theirs in the scratch where a wrong reference would land)
    wl_d3d8_draw_indexed_vertices(g_dev, 6, STRIP_N, STRIP);
    wl_d3d8_draw_indexed_vertices(g_dev, 7, FAN_N, FAN);
    wl_d3d8_draw_indexed_vertices(g_dev, 9, STRIP_N, STRIP);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
    g_into = NULL;
    wl_d3d8_present(g_dev);
    (void)wl_d3d8_read_frame(g_dev, out->frame, W, H);
    wl_d3d8_draw_stats(g_dev, &out->st);
}

static void close_device(void) {
    wl_host_gx_direct_hook(NULL, NULL);
    wl_d3d8_set_vertex_shader(g_dev, NULL);
    wl_d3d8_delete_vertex_shader(g_dev, g_vs);
    wl_d3d8_destroy(g_dev);
    wl_d3d8_set_drawoh2_old(false);
    g_dev = NULL;
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(g_arena);
    g_arena = NULL;
}

TEST the_draws_give_gx_what_the_way_before_gave_it(void) {
    static const Scene scenes[2] = {{0.5f, 0.0f}, {-1.5f, 0.3f}};
    unsigned palette, s;

    for (palette = 0; palette < 2; palette++) {
        for (s = 0; s < 2; s++) {
            open_device(true, palette != 0);
            shot(&scenes[s], &g_a);
            close_device();
            open_device(false, palette != 0);
            shot(&scenes[s], &g_b);
            close_device();
            // (every draw a program's, colour 0 lit by GX; GX took the list's triangles and the others')
            ASSERT_EQ(4u, g_b.st.vsh_draws);
            ASSERT_EQ(4u, g_b.st.lit_draws);
            ASSERT(g_b.vertices >= (uint32_t)INDICES + STRIP_N + FAN_N);
            ASSERT_EQ_FMT(g_a.vertices, g_b.vertices, "%u");
            ASSERT_EQ_FMT(g_a.prims, g_b.prims, "%u");
            ASSERT_EQ_FMT((unsigned long long)g_a.digest, (unsigned long long)g_b.digest, "%llx");
            ASSERT(memcmp(g_a.frame, g_b.frame, sizeof g_a.frame) == 0);
        }
    }
    PASS();
}

SUITE(drawoh2) {
    RUN_TEST(the_draws_give_gx_what_the_way_before_gave_it);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(drawoh2);
    GREATEST_MAIN_END();
}
