// SPDX-License-Identifier: MIT
// slice: a skinned draw's alpha slice run over its values (program_light.c sl2_build, sl2_chunk: no
// copies, the constants and their signs once a draw, a loop a kernel) gives GX what slice_chunk gave it, to the bit
// (the switch d3d8sliceold: wl_d3d8_set_slice_old). The scene is test_d3d8_litplan.c's (bench_vsh_programs.inc's
// skinpoint, on GX's palette or blended by the processor, two draws whose light moves); its program is made again with
// each instruction's operands negated or its operation another (mov, mul, add, mad, dp3, dph, dp4, min, max, slt, sge),
// and every variant whose slice compiles gives GX the same vertices both ways. The console suite of the paired-single
// kernels (suite_d3d8_slice.c) runs here too, where C is the only way.
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "wl/base/endian.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/platform.h"
#include "xbox/d3d8/d3d8.h"
#include "xbox/d3d8/device/device.h"

void wlt_suite_d3d8_slice(void);
void wlt_check(const char *name, bool ok, const char *detail);
void wlt_report(const char *fmt, ...);

enum { BASE = 0x10000u, ARENA = 0x100000u, W = 640, H = 480, VB = BASE + 0x1000u, IB = BASE + 0x40000u };
enum { COLS = 24, ROWS = 18, VERTICES = COLS * ROWS, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32 };
enum { SKINPOINT = 12, MAX_WORDS = 1 + 4 * 136 }; // (bench_vsh_programs.inc's 13th)
enum { PART = 3 * (COLS - 1) * 6 + 3 }; // (three rows of quads and a triangle: 97 vertices, a chunk of 64 and an odd 33)

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

static uint8_t *g_arena;
static WlD3d8Device *g_dev;
static WlD3d8VertexShader *g_vs;
static uint32_t g_words[MAX_WORDS];
static unsigned g_checks, g_failures;

// two draws: every GX vertex's hash, and the device's statistics
typedef struct Shot {
    uint64_t verts;
    uint32_t vertices;
    WlD3d8DrawStats st;
} Shot;

void wlt_check(const char *name, bool ok, const char *detail) {
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("  FAIL %s: %s\n", name, detail != NULL ? detail : "");
    }
}

void wlt_report(const char *fmt, ...) {
    va_list ap;

    va_start(ap, fmt);
    printf("  ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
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

static uint32_t packed(float x, float y, float z) {
    int32_t a = (int32_t)lroundf(x * 1023.0f), b = (int32_t)lroundf(y * 1023.0f), c = (int32_t)lroundf(z * 511.0f);

    return ((uint32_t)a & 0x7FFu) | ((uint32_t)b & 0x7FFu) << 11 | ((uint32_t)c & 0x3FFu) << 22;
}

// every vertex GX is sent, hashed (its colours: the alpha)
static void hook(void *user, WlGxDirectPrim prim, const WlGxDirectVertex *vertices, uint32_t count) {
    Shot *s = user;
    const uint8_t *b = (const uint8_t *)vertices;
    size_t i;

    (void)prim;
    for (i = 0; i < count * sizeof *vertices; i++) {
        s->verts = (s->verts ^ b[i]) * 0x100000001B3ull;
    }
    s->vertices += count;
}

// test_d3d8_litplan.c's grid: each vertex its own weight (blended by the processor), or 1 (GX's palette)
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

// test_d3d8_litplan.c's constants, the light at x (c11's w and c29 made negative with `flip`: other signs)
static void constants(float light_x, bool flip) {
    const float q = 100.0f / 99.9f, s = 0.2f, kk = 0.98f, f = flip ? -1.0f : 1.0f;
    const float m[4][4] = {{kk, 0, s, 0.3f}, {0, 1, 0, 0}, {-s * q, 0, kk * q, 0.4f * q}, {-s, 0, kk, 0.5f}};
    const float c5[4] = {0.1f, 0.08f, 0.05f, 1.0f}, c7[4] = {0, 0, 0, 1};
    const float c8[2][4] = {{0.3f, -0.5f, 0.8f, 0}, {0.3f, 0.25f, 0.2f, 0}};
    const float c11[4] = {0.2f, 0.1f, 0.0f, 0.5f * f}, c17[4] = {light_x, -0.2f, 5.0f, 0.0f};
    const float c19[4] = {0.6f, 0.5f, 0.4f, 0}, c29[4] = {0, 1.0f * f, 0, 0};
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

// two draws of program g_words (words long) on a device of its own, of `indices` of the grid's: the second with the
// light moved and signs flipped
static void shots(uint32_t words, bool old, bool palette, uint32_t indices, Shot *out) {
    static const uint32_t decl[] = {0x20000000u,     0x40320000u | 0, 0x40220000u | 1, 0x40160000u | 2,
                                    0x40120000u | 3, 0x40210000u | 4, 0xFFFFFFFFu};
    WlD3d8Config cfg;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};
    unsigned d;

    memset(out, 0, sizeof *out);
    out->verts = 0xCBF29CE484222325ull;
    g_arena = calloc(1, ARENA);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_host_gx_direct_hook(hook, out);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    (void)wl_d3d8_create(&cfg, &g_dev);
    wl_d3d8_set_slice_old(old);
    wl_d3d8_set_rigidskin_old(true); // (the exact blend: test_d3d8_litplan.c's)
    g_vs = NULL;
    (void)wl_d3d8_create_vertex_shader(g_dev, decl, sizeof decl / sizeof decl[0], g_words, words, &g_vs);
    wl_d3d8_set_vertex_shader(g_dev, g_vs);
    wl_d3d8_set_viewport(g_dev, &vp);
    wl_d3d8_set_stream_source(g_dev, 0, VB, STRIDE);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG1, 0); // DIFFUSE
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_ALPHAOP, 2);   // SELECTARG1
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_ALPHAARG1, 0); // DIFFUSE
    grid(palette);
    for (d = 0; d < 2; d++) {
        constants(d == 0 ? 0.5f : 0.9f, d == 1);
        wl_d3d8_draw_indexed_vertices(g_dev, 5, indices, IB);
        wl_d3d8_present(g_dev);
    }
    wl_d3d8_draw_stats(g_dev, &out->st);
    wl_d3d8_set_vertex_shader(g_dev, NULL);
    wl_d3d8_delete_vertex_shader(g_dev, g_vs);
    wl_d3d8_destroy(g_dev);
    wl_d3d8_set_slice_old(false);
    wl_d3d8_set_rigidskin_old(false);
    g_dev = NULL;
    wl_host_gx_direct_hook(NULL, NULL);
    wl_gx_shutdown();
    free(g_arena);
    g_arena = NULL;
}

// skinpoint into g_words: its length
static uint32_t skinpoint(void) {
    const uint32_t *p = g_programs;
    unsigned n;

    for (n = 0; n < SKINPOINT; n++) {
        p += 1u + 4u * (p[0] >> 16);
    }
    memcpy(g_words, p, (1u + 4u * (p[0] >> 16)) * sizeof(uint32_t));
    return 1u + 4u * (p[0] >> 16);
}

TEST skinpoint_gives_gx_the_same_both_ways(void) {
    const uint32_t words = skinpoint();
    static Shot a, b;
    unsigned palette;

    for (palette = 0; palette < 2; palette++) {
        shots(words, true, palette != 0, INDICES, &a);
        shots(words, false, palette != 0, INDICES, &b);
        ASSERT_EQ(2u, a.st.lp_slice_draws);
        ASSERT_EQ(0u, a.st.sl2_draws);
        ASSERT_EQ(2u, b.st.lp_slice_draws);
        ASSERT_EQ(2u, b.st.sl2_draws);
        ASSERT_EQ(2u * INDICES, b.vertices);
        ASSERT_EQ(a.vertices, b.vertices);
        ASSERT(a.verts == b.verts);
    }
    PASS();
}

// every instruction of skinpoint with its operands' signs flipped or its operation another: the variants whose slice
// runs over its values give GX the same as slice_chunk (PART of the grid's indices: 97 vertices)
TEST every_variant_gives_gx_the_same_both_ways(void) {
    static const uint8_t macs[] = {1, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12}; // (mov mul add mad dp3 dph dp4 min max slt sge)
    static Shot a, b;
    const uint32_t words = skinpoint(), count = g_words[0] >> 16;
    uint32_t base[MAX_WORDS];
    unsigned i, v, palette, ran = 0, ops = 0;

    memcpy(base, g_words, sizeof base);
    for (i = 0; i < count; i++) {
        uint32_t *in = &base[1u + 4u * i];
        const unsigned mac = in[1] >> 21 & 15u;

        if (mac == 0 || mac == 13u) {
            continue; // (no MAC, or an ARL)
        }
        for (v = 0; v < 5u + sizeof macs; v++) {
            uint32_t *out = &g_words[1u + 4u * i];

            memcpy(g_words, base, sizeof g_words);
            if (v == 0) {
                out[1] ^= 1u << 8; // (a negated)
            } else if (v == 1) {
                out[2] ^= 1u << 25; // (b)
            } else if (v == 2) {
                out[2] ^= 1u << 10; // (c)
            } else if (v == 3) {
                out[1] ^= 1u << 8, out[2] ^= 1u << 25;
            } else if (v == 4) {
                out[1] ^= 1u << 8, out[2] ^= 1u << 10;
            } else if (macs[v - 5u] != mac) {
                out[1] = (out[1] & ~(15u << 21)) | (uint32_t)macs[v - 5u] << 21;
            } else {
                continue;
            }
            for (palette = (i + v) % 2u; palette < 2; palette += 2) { // (on the palette or blended, by turns)
                shots(words, true, palette != 0, PART, &a);
                shots(words, false, palette != 0, PART, &b);
                ASSERT_EQ(0u, a.st.sl2_draws);
                ASSERT_EQ(a.st.lp_slice_draws, b.st.lp_slice_draws);
                ASSERT_EQ(a.vertices, b.vertices);
                if (a.verts != b.verts) {
                    printf("  instruction %u variant %u palette %u: GX's vertices differ\n", i, v, palette);
                }
                ASSERT(a.verts == b.verts);
                ran += b.st.sl2_draws != 0 ? 1u : 0u;
                ops += b.st.sl2_ops;
            }
        }
    }
    printf("  %u variants ran over their values (%u operations)\n", ran, ops);
    ASSERT(ran >= 40u);
    PASS();
}

TEST the_paired_kernels_give_cs_numbers(void) {
    g_checks = g_failures = 0;
    wlt_suite_d3d8_slice();
    ASSERT_EQ(1u, g_checks);
    ASSERT_EQ(0u, g_failures);
    PASS();
}

SUITE(d3d8_slice_suite) {
    RUN_TEST(skinpoint_gives_gx_the_same_both_ways);
    RUN_TEST(every_variant_gives_gx_the_same_both_ways);
    RUN_TEST(the_paired_kernels_give_cs_numbers);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(d3d8_slice_suite);
    GREATEST_MAIN_END();
}
