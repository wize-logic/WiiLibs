// SPDX-License-Identifier: MIT
// skin4: a lit skinned draw's colour 1 and reflection, made by the processor from each vertex's position
// and normal (program_light.c d3d8_skin_eval_words: bench_d3d8_vsh's skinnear, the eye near), copied from an earlier
// frame's draw of the same keys, constants and vertices (skin_memo.c) give GX what d3d8skin4old gives it, to the bit,
// frame after frame: a still draw found again, a moved eye or node not, nor a draw one of whose vertices moved. Drawn by
// wl/gxsoft.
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
enum { SHINY_PROGRAM = 7, FRAMES = 10 }; // (bench_vsh_programs.inc's programs in order)

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

static uint8_t *g_arena;
static WlD3d8Device *g_dev;
static WlD3d8VertexShader *g_vs;

// a frame: its picture's and its GX vertices' hashes
typedef struct Shot {
    uint64_t frame, verts;
} Shot;

static void *arena_ptr(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx;
    if (va < BASE || va - BASE > ARENA || bytes > ARENA - (va - BASE)) {
        return NULL;
    }
    return g_arena + (va - BASE);
}

static uint64_t fnv(const void *p, size_t n) {
    const uint8_t *b = p;
    uint64_t h = 0xCBF29CE484222325ull;
    size_t i;

    for (i = 0; i < n; i++) {
        h = (h ^ b[i]) * 0x100000001B3ull;
    }
    return h;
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

static void open_device(const uint32_t *decl, uint32_t decl_words, bool old) {
    static WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};
    uint32_t words, i;
    const uint32_t *function = program(SHINY_PROGRAM, &words);

    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    (void)wl_d3d8_create(&cfg, &g_dev);
    wl_d3d8_set_skin4_old(old);
    g_vs = NULL;
    (void)wl_d3d8_create_vertex_shader(g_dev, decl, decl_words, function, words, &g_vs);
    wl_d3d8_set_vertex_shader(g_dev, g_vs);
    wl_d3d8_set_viewport(g_dev, &vp);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZWRITEENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZFUNC, 0x203u); // LESSEQUAL
    for (i = 0; i < 1536; i++) {
        // (the textures' texels: a 4 x 4 map, or a cube map's six faces at the same address)
        wl_wr_le32(g_arena + (TEX - BASE) + i * 4u, 0xC0000000u | ((i * 0x0F1u) & 0x00FFFFu) | (i % 3u) * 0x500000u);
    }
}

static void close_device(void) {
    wl_d3d8_set_vertex_shader(g_dev, NULL);
    wl_d3d8_delete_vertex_shader(g_dev, g_vs);
    wl_d3d8_destroy(g_dev);
    wl_d3d8_set_skin4_old(false);
    g_dev = NULL;
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(g_arena);
    g_arena = NULL;
}

// one indexed draw's frame
static void shot(Shot *out) {
    static uint8_t frame[W * H * 4];

    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
    out->verts = fnv(wl_host_gx_direct()->vertices, sizeof wl_host_gx_direct()->vertices) ^
                 fnv(&wl_host_gx_direct()->lighting, sizeof wl_host_gx_direct()->lighting) * 31u;
    wl_d3d8_present(g_dev);
    (void)wl_d3d8_read_frame(g_dev, frame, W, H);
    out->frame = fnv(frame, sizeof frame);
}

// the grid (test_d3d8_vtx2.c's): v0 FLOAT3 (x -2..2, y -1.5..1.5, z 4..8 down the rows, vertex `nudged` moved a
// little), v1 FLOAT1 (a node's first row, 3 k), v2 NORMPACKED3 (up), v4 and v5 NORMSHORT2; a triangle list
static void grid(uint32_t nudged) {
    uint32_t r, c, k = 0, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1) + (r * COLS + c == nudged ? 0.01f : 0.0f));
            putf(va + 4, -1.5f + 3.0f * (float)r / (ROWS - 1));
            putf(va + 8, 4.0f + 4.0f * (float)r / (ROWS - 1));
            putf(va + 12, (float)(3u * ((r * COLS + c) % 4u)));
            wl_wr_le32(g_arena + (va + 16 - BASE), 0x3FFu << 11); // (0, 1, 0)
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

// test_d3d8_vtx2.c's constants: the eye at (ex, ey, 3), the nodes moved by `move`
static void shiny_constants(float ex, float ey, float move) {
    const float q = 100.0f / 99.9f;
    const float m[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, q, -q * 0.1f}, {0, 0, 1, 0}};
    const float more[6][4] = {{4, 4, 1, 1}, {0.2f, 0.2f, 0.2f, 1}, {-0.01f, 1.05f, 0, 0}, {0, 0, 0, 1},
                              {0, 0.7f, -0.7f, 0}, {0.8f, 0.8f, 0.7f, 0}};
    const float eye22[4] = {0.0f, 0.5f, -1.0f, 1.0f};
    const float c25[5][4] = {{ex, ey, 3.0f, 2.0f}, {-0.6f, 0.2f, -0.2f, 0}, {0.2f, 0.25f, 0.3f, 0},
                             {0.5f, 0.5f, 0.5f, 0.5f}, {0.75f, 1.0f, 0.4f, 0}};
    const float c45[4] = {0.5f, 0.5f, 0.5f, 0.5f};
    float nodes[15][4];
    unsigned k;

    wl_d3d8_set_vertex_shader_constant(g_dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(g_dev, 4, &more[0][0], 6);
    memset(nodes, 0, sizeof nodes);
    for (k = 0; k < 5; k++) {
        nodes[3 * k][0] = nodes[3 * k + 1][1] = nodes[3 * k + 2][2] = 1.0f;
        nodes[3 * k][3] = 0.01f * (float)k;
    }
    wl_d3d8_set_vertex_shader_constant(g_dev, 10, &nodes[0][0], 12);
    wl_d3d8_set_vertex_shader_constant(g_dev, 22, eye22, 1);
    for (k = 0; k < 5; k++) {
        nodes[3 * k][3] = 0.01f * (float)k + move;
        nodes[3 * k + 1][3] = 0.5f * move * (float)k;
    }
    wl_d3d8_set_vertex_shader_constant(g_dev, 25, &c25[0][0], 5);
    wl_d3d8_set_vertex_shader_constant(g_dev, 30, &nodes[0][0], 15);
    wl_d3d8_set_vertex_shader_constant(g_dev, 45, c45, 1);
}

// each frame's eye, nodes' move and the vertex moved (none: ~0u): still (0..3: seen at 0, kept at 1, found at 2 and 3),
// the eye moved (4: not found), back (5..7: frame 1's found again), one vertex moved (8: not found; kept), the nodes
// moved (9)
static const float g_f[FRAMES][3] = {{0.3f, 0.2f, 0.0f}, {0.3f, 0.2f, 0.0f}, {0.3f, 0.2f, 0.0f}, {0.3f, 0.2f, 0.0f},
                                     {0.4f, 0.2f, 0.0f}, {0.3f, 0.2f, 0.0f}, {0.3f, 0.2f, 0.0f}, {0.3f, 0.2f, 0.0f},
                                     {0.3f, 0.2f, 0.0f}, {0.3f, 0.2f, 0.02f}};
static const uint32_t g_nudge[FRAMES] = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, 30u, 30u};

static void shiny_frames(bool old, Shot *shots, WlD3d8DrawStats *st) {
    // v0 FLOAT3, v1 FLOAT1, v2 NORMPACKED3, v4 NORMSHORT2, v5 NORMSHORT2 from stream 0
    static const uint32_t decl[] = {0x20000000u,     0x40320000u | 0, 0x40120000u | 1, 0x40160000u | 2,
                                    0x40210000u | 4, 0x40210000u | 5, 0xFFFFFFFFu};
    WlD3d8Image im, cm;
    unsigned n, s;

    open_device(decl, sizeof decl / sizeof decl[0], old);
    wl_d3d8_set_stream_source(g_dev, 0, VB, STRIDE);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_FOGENABLE, 0);
    memset(&im, 0, sizeof im);
    im.key = 0x5000u;
    im.data_va = TEX;
    im.format = 0x2u << 4 | 0x06u << 8 | 1u << 16 | 2u << 20 | 2u << 24;
    cm = im;
    cm.key = 0x5001u;
    cm.format |= 1u << 2; // (a cube map: six 4 x 4 faces one after the other)
    for (s = 0; s < 3; s++) {
        wl_d3d8_set_texture(g_dev, s, s == 1 ? &cm : &im);
        wl_d3d8_set_texture_stage_state(g_dev, s, WL_D3D8_TSS_COLOROP, 4);   // MODULATE
        wl_d3d8_set_texture_stage_state(g_dev, s, WL_D3D8_TSS_COLORARG1, 2); // TEXTURE
        // DIFFUSE, then stage 1 SPECULAR (colour 1 read)
        wl_d3d8_set_texture_stage_state(g_dev, s, WL_D3D8_TSS_COLORARG2, s == 0 ? 0u : s == 1 ? 4u : 1u);
        wl_d3d8_set_texture_stage_state(g_dev, s, WL_D3D8_TSS_TEXCOORDINDEX, s);
    }
    wl_d3d8_set_texture_stage_state(g_dev, 2, WL_D3D8_TSS_COLOROP, 1); // DISABLE
    for (n = 0; n < FRAMES; n++) {
        grid(g_nudge[n]);
        shiny_constants(g_f[n][0], g_f[n][1], g_f[n][2]);
        shot(&shots[n]);
    }
    wl_d3d8_draw_stats(g_dev, st);
    close_device();
}

TEST kept_skin_eval_words_give_gx_what_the_words_made_at_every_draw_give_it(void) {
    static Shot old[FRAMES], new[FRAMES];
    WlD3d8DrawStats st_old, st_new;
    unsigned n;

    shiny_frames(true, old, &st_old);
    shiny_frames(false, new, &st_new);
    ASSERT_EQ_FMT((unsigned)FRAMES, (unsigned)st_new.skw_eval_draws, "%u"); // (colour 1 and the reflection the processor's)
    ASSERT_EQ(st_old.skw_eval_draws, st_new.skw_eval_draws);
    ASSERT_EQ_FMT(0u, (unsigned)st_old.skin4_hit_draws, "%u");
    ASSERT_EQ_FMT(5u, (unsigned)st_new.skin4_hit_draws, "%u"); // (frames 2, 3, 5, 6 and 7)
    ASSERT_EQ_FMT(5u * (unsigned)(ROWS * COLS), (unsigned)st_new.skin4_hit_vertices, "%u");
    ASSERT_EQ_FMT(2u, (unsigned)st_new.skin4_kept_draws, "%u"); // (frame 1, and 8: its keys and constants seen before)
    for (n = 0; n < FRAMES; n++) {
        ASSERT_EQ_FMT((unsigned long long)old[n].verts, (unsigned long long)new[n].verts, "%llx");
        ASSERT_EQ_FMT((unsigned long long)old[n].frame, (unsigned long long)new[n].frame, "%llx");
    }
    // (the frames still, the eye, a vertex and the nodes moved)
    ASSERT_EQ_FMT((unsigned long long)old[1].verts, (unsigned long long)old[3].verts, "%llx");
    ASSERT(old[4].verts != old[3].verts);
    ASSERT(old[8].frame != old[7].frame);
    ASSERT(old[9].verts != old[8].verts);
    PASS();
}

SUITE(skin4) {
    RUN_TEST(kept_skin_eval_words_give_gx_what_the_words_made_at_every_draw_give_it);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(skin4);
    GREATEST_MAIN_END();
}
