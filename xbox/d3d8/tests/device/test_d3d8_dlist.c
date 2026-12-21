// SPDX-License-Identifier: MIT
// dlist (dlist.c): a draw from the vertex buffers' arrays (vbcache.c: a rigid draw's, a skinned draw's) recorded once
// as a GX display list and called after while its indices, layout and words are unchanged: every frame to the bit the
// frame of every draw's indices read and its primitives sent (the switch d3d8dlistold), the host playing the list as
// GX reads it (gx_direct.h); indices stored into (the write watch) or under a Lock (wl_d3d8_invalidate) drawn at once,
// a Lock that leaves them as they were keeping the list (their bytes' sum);
// lists given up for room when a frame draws others (a region smaller than the default, d3d8_dlist_set_kb) and made
// again after. Synthetic scenes (bench_vsh_programs.inc's rigid program as test_d3d8_vbcache.c's, its skinweights as
// test_d3d8_skinarrays.c's), drawn by wl/gxsoft under the test's write watch.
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
enum { TEX = BASE + 0x60000u, SETS = BASE + 0x70000u, SET_STRIDE = 0x400u };
enum { COLS = 24, ROWS = 18, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32, KEPT = 64 };
enum { FRAMES = 12, ROW_INDICES = (COLS - 1) * 6, SET_DRAWS = 8 };
// (bench_vsh_programs.inc's programs in order: rigid, skinned, reflect, skincube, posgen, skinlit, rigidlit, skinshiny,
// envlit, particles, skinweights, skinsquare)
enum { RIGID = 0, SKINWEIGHTS = 10 };

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

static uint8_t *g_arena;
static uint8_t g_frame[W * H * 4];
static uint8_t g_vertex_arena[256u << 10] __attribute__((aligned(32)));
static uint32_t g_stores; // the test's stores the watch has seen
static WlD3d8Device *g_dev;

// a run's frames and the vertices GX took last in each, as hashes; the pixels lit in each
typedef struct Run {
    uint64_t frame[FRAMES], kept[FRAMES];
    uint32_t lit[FRAMES];
    WlD3d8DrawStats st;
    WlGxDirectStats gx;
} Run;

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

static uint64_t hash(const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    uint64_t h = 0xCBF29CE484222325ull;
    size_t i;

    for (i = 0; i < n; i++) {
        h = (h ^ b[i]) * 0x100000001B3ull;
    }
    return h;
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

// the grid's triangle list (row r's quads at 6 * (COLS - 1) * r), from triangle `turn` of rows [r0, r1) on, at `va`
static void indices_at(uint32_t va, uint32_t r0, uint32_t r1, uint32_t turn) {
    const uint32_t tris = (COLS - 1) * (r1 - r0) * 2u;
    uint32_t t, k = 0;

    for (t = 0; t < tris; t++) {
        const uint32_t at = (t + turn) % tris, q = at / 2u, r = r0 + q / (COLS - 1), c = q % (COLS - 1);
        const uint16_t a = (uint16_t)(r * COLS + c), b = (uint16_t)(a + 1), d = (uint16_t)(a + COLS);
        const uint16_t e = (uint16_t)(d + 1);
        const uint16_t tri[2][3] = {{a, b, d}, {b, e, d}};
        uint32_t i;

        for (i = 0; i < 3; i++, k++) {
            wl_wr_le16(g_arena + (va - BASE) + 2u * k, tri[at & 1u][i]);
        }
    }
}

// test_d3d8_vbcache.c's grid: v0 FLOAT3, v4 and v5 NORMSHORT2
static void rigid_grid(void) {
    uint32_t r, c, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1));
            putf(va + 4, -1.5f + 3.0f * (float)r / (ROWS - 1));
            putf(va + 8, 4.0f + 4.0f * (float)r / (ROWS - 1));
            putf(va + 12, 0.0f);
            wl_wr_le32(g_arena + (va + 16 - BASE), 0x1FFu << 11);
            wl_wr_le16(g_arena + (va + 20 - BASE), (uint16_t)(c * 1000u));
            wl_wr_le16(g_arena + (va + 22 - BASE), (uint16_t)(r * 1000u));
            wl_wr_le16(g_arena + (va + 24 - BASE), (uint16_t)(c * 500u));
            wl_wr_le16(g_arena + (va + 26 - BASE), (uint16_t)(r * 500u));
        }
    }
}

// test_d3d8_skinarrays.c's weights grid: v0 FLOAT3, v1 FLOAT2 (two nodes' first rows), v2 NORMPACKED3, v3 FLOAT1 (the
// first node's weight), v4 NORMSHORT2
static void weights_grid(void) {
    uint32_t r, c, va = VB;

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
            putf(va + 24, (float)((r * COLS + c) % 37u) / 36.0f);
            wl_wr_le16(g_arena + (va + 28 - BASE), (uint16_t)(c * 1000u));
            wl_wr_le16(g_arena + (va + 30 - BASE), (uint16_t)(r * 1000u));
        }
    }
}

// the rigid scene's constants (test_d3d8_vbcache.c's: a perspective turned a little more at each frame, the detail
// scale, the colour)
static void rigid_constants(unsigned f) {
    const float q = 100.0f / 99.9f, s = 0.2f + 0.01f * (float)f, k = 0.98f, dx = 0.3f, dz = 0.5f;
    const float m[4][4] = {{k, 0, s, dx}, {0, 1, 0, 0}, {-s * q, 0, k * q, (dz - 0.1f) * q}, {-s, 0, k, dz}};
    const float more[4][4] = {{2, 2, 1, 1}, {1, 1, 1, 1}, {0, 0, 0, 0}, {0, 0, 0, 1}};

    wl_d3d8_set_vertex_shader_constant(g_dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(g_dev, 4, &more[0][0], 4);
}

// test_d3d8_skinarrays.c's weights constants: a perspective, two lights, three nodes each turned `turn` more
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

typedef void (*FrameDraws)(unsigned f);

// FRAMES frames of `scene` drawn by `draws` (the switch d3d8dlistold `old`) into *r
static void frames(unsigned scene, bool old, FrameDraws draws, Run *r) {
    static const uint32_t rdecl[] = {0x20000000u,     0x40320000u | 0, 0x40120000u | 1, 0x40160000u | 2,
                                     0x40210000u | 4, 0x40210000u | 5, 0xFFFFFFFFu};
    static const uint32_t wdecl[] = {0x20000000u,     0x40320000u | 0, 0x40220000u | 1, 0x40160000u | 2,
                                     0x40120000u | 3, 0x40210000u | 4, 0xFFFFFFFFu};
    const bool rigid = scene == RIGID;
    WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};
    WlD3d8VertexShader *vs = NULL;
    WlD3d8Image im;
    uint32_t words, f, s, i;
    const uint32_t *function = program(scene, &words);

    memset(r, 0, sizeof *r);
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
    wl_d3d8_set_dlist_old(old);
    (void)wl_d3d8_create(&cfg, &g_dev);
    (void)wl_d3d8_create_vertex_shader(g_dev, rigid ? rdecl : wdecl, 7u, function, words, &vs);
    wl_d3d8_set_vertex_shader(g_dev, vs);
    wl_d3d8_set_viewport(g_dev, &vp);
    wl_d3d8_set_stream_source(g_dev, 0, VB, STRIDE);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZWRITEENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZFUNC, 0x203u); // LESSEQUAL
    if (rigid) {
        // (test_d3d8_vbcache.c's 4 x 4 A8R8G8B8 checker on stages 0..2, each times the one before)
        for (i = 0; i < 16; i++) {
            wl_wr_le32(g_arena + (TEX - BASE) + 4u * i, 0xFF000000u | (i * 0x0F3355u & 0xFFFFFFu) | 0x202020u);
        }
        memset(&im, 0, sizeof im);
        im.key = 0x5000u;
        im.data_va = TEX;
        im.format = 0x2u << 4 | 0x06u << 8 | 1u << 16 | 2u << 20 | 2u << 24;
        for (s = 0; s < 3; s++) {
            wl_d3d8_set_texture(g_dev, s, &im);
            wl_d3d8_set_texture_stage_state(g_dev, s, WL_D3D8_TSS_COLOROP, 4);   // MODULATE
            wl_d3d8_set_texture_stage_state(g_dev, s, WL_D3D8_TSS_COLORARG1, 2); // TEXTURE
            wl_d3d8_set_texture_stage_state(g_dev, s, WL_D3D8_TSS_COLORARG2, s == 0 ? 0u : 1u); // DIFFUSE, CURRENT
            wl_d3d8_set_texture_stage_state(g_dev, s, WL_D3D8_TSS_TEXCOORDINDEX, s);
        }
        rigid_grid();
    } else {
        wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1
        wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG1, 0); // DIFFUSE
        weights_grid();
    }
    indices_at(IB, 0, ROWS - 1, 0);
    for (f = 0; f < FRAMES; f++) {
        wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
        if (rigid) {
            rigid_constants(f);
        } else {
            weights_constants(0.1f + 0.05f * (float)f);
        }
        draws(f);
        r->kept[f] = hash(wl_host_gx_direct()->vertices, KEPT * sizeof(WlGxDirectVertex));
        wl_d3d8_present(g_dev);
        (void)wl_d3d8_read_frame(g_dev, g_frame, W, H);
        r->frame[f] = hash(g_frame, sizeof g_frame);
        for (i = 0; i < (uint32_t)W * H; i++) {
            r->lit[f] += (g_frame[4 * i] | g_frame[4 * i + 1] | g_frame[4 * i + 2]) != 0 ? 1u : 0u;
        }
    }
    wl_d3d8_draw_stats(g_dev, &r->st);
    wl_gx_direct_stats(&r->gx);
    wl_d3d8_set_vertex_shader(g_dev, NULL);
    wl_d3d8_delete_vertex_shader(g_dev, vs);
    wl_d3d8_destroy(g_dev);
    wl_d3d8_set_dlist_old(false);
    g_dev = NULL;
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(g_arena);
    g_arena = NULL;
}

static void draw_whole(unsigned f) {
    (void)f;
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
}

static bool g_lock; // (draw_changed) the indices' store made known by a Lock, else seen by the watch

// the whole grid, its indices' second half made the first's again before frame 6's draw (another picture)
static void draw_changed(unsigned f) {
    if (f == 6) {
        indices_at(IB + INDICES, 0, (ROWS - 1) / 2, 0);
        if (g_lock) {
            wl_d3d8_invalidate(g_dev, IB, 2u * INDICES);
        } else {
            g_stores++;
        }
    }
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
}

// the whole grid, its indices locked before frame 6's draw and left as they were (the list kept: their bytes the same)
static void draw_locked_same(unsigned f) {
    if (f == 6) {
        wl_d3d8_invalidate(g_dev, IB, 2u * INDICES);
    }
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
}

// two sets of SET_DRAWS draws of the grid's first row (each its own indices, the row's triangles from another on):
// frames 0-3 the first, 4-7 the second, 8- the first again
static void draw_sets(unsigned f) {
    const uint32_t set = f >= 4u && f < 8u ? 1u : 0u;
    uint32_t k;

    if (f == 0) {
        for (k = 0; k < 2u * SET_DRAWS; k++) {
            indices_at(SETS + k * SET_STRIDE, 0, 1, 3u * k);
        }
    }
    for (k = 0; k < SET_DRAWS; k++) {
        wl_d3d8_draw_indexed_vertices(g_dev, 5, ROW_INDICES, SETS + (set * SET_DRAWS + k) * SET_STRIDE);
    }
}

static enum greatest_test_res same_frames(const Run *a, const Run *b) {
    unsigned f;

    for (f = 0; f < FRAMES; f++) {
        ASSERT_EQ_FMT((unsigned long long)a->frame[f], (unsigned long long)b->frame[f], "%llx");
        ASSERT_EQ_FMT((unsigned long long)a->kept[f], (unsigned long long)b->kept[f], "%llx");
        ASSERT(b->lit[f] > 1000u);
    }
    PASS();
}

static Run g_off, g_on;

TEST rigid_draws_called_as_lists_draw_as_sent(void) {
    frames(RIGID, true, draw_whole, &g_off);
    frames(RIGID, false, draw_whole, &g_on);
    CHECK_CALL(same_frames(&g_off, &g_on));
    ASSERT_EQ(0u, g_off.st.dl_calls + g_off.st.dl_made + g_off.st.dl_entries + g_off.gx.list_calls);
    // (frame 0 the buffer seen, frame 1 drawn from its arrays (the indices' entry made), frame 2 its list made and
    // called, then called)
    ASSERT_EQ((uint32_t)FRAMES - 1u, g_on.st.vbc_draws);
    ASSERT_EQ(1u, g_on.st.dl_entries);
    ASSERT_EQ(1u, g_on.st.dl_made);
    ASSERT_EQ((uint32_t)FRAMES - 2u, g_on.st.dl_known);
    ASSERT_EQ((uint32_t)FRAMES - 2u, g_on.st.dl_calls);
    ASSERT_EQ(((uint32_t)FRAMES - 2u) * INDICES, g_on.st.dl_call_vertices);
    ASSERT_EQ(g_on.st.dl_calls, g_on.gx.list_calls);
    ASSERT_EQ(1u, g_on.gx.lists_made);
    ASSERT_EQ(0u, g_on.st.dl_failed + g_on.st.dl_nomem + g_on.st.dl_refused + g_on.gx.lists_failed);
    ASSERT_EQ(g_off.st.vbc_refs, g_on.st.vbc_refs); // (the references counted as sent)
    ASSERT(g_on.frame[1] != g_on.frame[5]);         // (the perspective turned: the frames differ)
    PASS();
}

TEST skinned_draws_called_as_lists_draw_as_sent(void) {
    frames(SKINWEIGHTS, true, draw_whole, &g_off);
    frames(SKINWEIGHTS, false, draw_whole, &g_on);
    CHECK_CALL(same_frames(&g_off, &g_on));
    ASSERT_EQ(0u, g_off.st.dl_calls + g_off.gx.list_calls);
    ASSERT_EQ((uint32_t)FRAMES - 1u, g_on.st.ska_draws);
    ASSERT_EQ(1u, g_on.st.dl_entries);
    ASSERT_EQ(1u, g_on.st.dl_made);
    ASSERT_EQ((uint32_t)FRAMES - 2u, g_on.st.dl_calls);
    ASSERT_EQ(g_on.st.dl_calls, g_on.gx.list_calls);
    ASSERT_EQ(0u, g_on.st.dl_failed + g_on.st.dl_nomem + g_on.st.dl_refused + g_on.gx.lists_failed);
    ASSERT_EQ(g_off.st.ska_refs, g_on.st.ska_refs);
    ASSERT(g_on.frame[1] != g_on.frame[5]); // (the nodes moved)
    PASS();
}

static enum greatest_test_res changed_indices_drawn(bool lock) {
    g_lock = lock;
    frames(RIGID, true, draw_changed, &g_off);
    frames(RIGID, false, draw_changed, &g_on);
    g_lock = false;
    CHECK_CALL(same_frames(&g_off, &g_on));
    ASSERT(g_on.lit[6] + 1000u < g_on.lit[5]); // (half the grid drawn twice: fewer pixels lit)
    ASSERT_EQ(1u, g_on.st.dl_written);
    ASSERT(g_on.st.dl_made >= 2u); // (made again from the new indices)
    ASSERT(g_on.st.dl_calls >= (uint32_t)FRAMES - 6u);
    PASS();
}

TEST indices_stored_into_are_drawn_at_once(void) {
    CHECK_CALL(changed_indices_drawn(false));
    PASS();
}

TEST indices_under_a_lock_are_drawn_at_once(void) {
    CHECK_CALL(changed_indices_drawn(true));
    PASS();
}

TEST indices_locked_and_left_as_they_were_keep_their_list(void) {
    frames(RIGID, true, draw_locked_same, &g_off);
    frames(RIGID, false, draw_locked_same, &g_on);
    CHECK_CALL(same_frames(&g_off, &g_on));
    ASSERT_EQ(1u, g_on.st.dl_same);
    ASSERT_EQ(0u, g_on.st.dl_written);
    ASSERT_EQ(1u, g_on.st.dl_made);
    ASSERT_EQ((uint32_t)FRAMES - 2u, g_on.st.dl_calls);
    PASS();
}

TEST lists_given_up_for_room_are_made_again(void) {
    d3d8_dlist_set_kb(12u);
    frames(RIGID, true, draw_sets, &g_off);
    frames(RIGID, false, draw_sets, &g_on);
    d3d8_dlist_set_kb(0);
    CHECK_CALL(same_frames(&g_off, &g_on));
    ASSERT_EQ(2u * SET_DRAWS, g_on.st.dl_entries);
    // (the first set's lists, the second's in their place at frame 5, none at frame 8 while the second's are the last
    // frame's (drawn as before, no room), the first's again at frame 9 in the second's place)
    ASSERT_EQ(3u * SET_DRAWS, g_on.st.dl_made);
    ASSERT_EQ((uint32_t)SET_DRAWS, g_on.st.dl_nomem);
    ASSERT(g_on.st.dl_calls > 6u * SET_DRAWS);
    ASSERT(g_on.st.dl_made_kb > 12u); // (more than the region holds)
    ASSERT_EQ(0u, g_on.st.dl_failed + g_on.gx.lists_failed);
    PASS();
}

SUITE(d3d8_dlist) {
    RUN_TEST(rigid_draws_called_as_lists_draw_as_sent);
    RUN_TEST(skinned_draws_called_as_lists_draw_as_sent);
    RUN_TEST(indices_stored_into_are_drawn_at_once);
    RUN_TEST(indices_under_a_lock_are_drawn_at_once);
    RUN_TEST(indices_locked_and_left_as_they_were_keep_their_list);
    RUN_TEST(lists_given_up_for_room_are_made_again);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(d3d8_dlist);
    GREATEST_MAIN_END();
}
