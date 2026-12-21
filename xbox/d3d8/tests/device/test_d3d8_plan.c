// SPDX-License-Identifier: MIT
// A vertex program's position plan kept while what it reads is the same (program.c, plan): draws one after the other
// on one device, a constant set between some of them, sent to GX exactly as the way before sends them (the switch
// d3d8planold, wl_d3d8_set_plan_old: every plan made at its draw): each draw's matrices, palette, normal matrices,
// projection and first vertices, and the last picture, the same to the bit. A constant the position reads changed
// between two draws makes the plan again (a rigid program's probes, a skinned program's keys); one set to the value it
// had, or one the position does not read, keeps it; two programs drawn by turns each keep theirs; a skinned draw of
// more matrices than GX's ten, lit by GX in pieces (skinlight), kept and made again. Synthetic scenes
// (bench_vsh_programs.inc's), drawn by wl/gxsoft.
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
enum { COLS = 24, ROWS = 18, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32, KEPT = 256 };
enum { RIGID = 0, SKINNED = 1, SKINLIT = 5 }; // (bench_vsh_programs.inc's programs in order: rigid, skinned, reflect,
                                              // skincube, posgen, skinlit, rigidlit)
enum { NONE = -1000 };

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

static uint8_t *g_arena;
static uint8_t g_frame[W * H * 4];
static WlD3d8Device *g_dev;
// (0: v1 a node's first row, four nodes; else g_keys nodes down the rows, each a matrix of its own)
static unsigned g_keys;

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

// the grid (test_d3d8_lit.c's): v0 FLOAT3, v1 FLOAT1 (a node's first row), v2 NORMPACKED3 (a unit normal), v4 and v5
// NORMSHORT2; a triangle list over it
static void grid(void) {
    uint32_t r, c, k = 0, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            float a = 2.5f * (float)c / (COLS - 1) - 1.25f, b = 1.6f * (float)r / (ROWS - 1) - 0.8f;
            float n[3] = {sinf(a) * cosf(b), sinf(b), -cosf(a) * cosf(b)};

            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1));
            putf(va + 4, -1.5f + 3.0f * (float)r / (ROWS - 1));
            putf(va + 8, 4.0f + 4.0f * (float)r / (ROWS - 1));
            putf(va + 12, (float)(3u * (g_keys != 0 ? r * g_keys / ROWS : (r * COLS + c) % 4u)));
            wl_wr_le32(g_arena + (va + 16 - BASE), packed(n[0], n[1], n[2]));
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

// the constants of bench_d3d8_vsh.c and test_d3d8_lit.c together: c[0..3] a perspective turned a little about y,
// c[4] the detail scale, c[5] the ambient, c[6] the fog's, c[7] (0, 0, 0, 1), c[8] and c[9] light 0, c[10..21] four
// nodes' rows (skinned), c[22] and c[25] the eye, c[26..29] and c[45] skinlit's lights and colour 1, c[30..44] five
// nodes' rows (skinlit; g_keys + 1 nodes turned about z with g_keys)
static void constants(void) {
    const float q = 100.0f / 99.9f, s = 0.2f, k = 0.98f;
    const float m[4][4] = {{k, 0, s, 0.3f}, {0, 1, 0, 0}, {-s * q, 0, k * q, 0.4f * q}, {-s, 0, k, 0.5f}};
    const float more[6][4] = {{4, 4, 1, 1}, {0.2f, 0.15f, 0.1f, 1}, {-0.01f, 1.05f, 0, 0}, {0, 0, 0, 1},
                              {0.3f, -0.5f, 0.8f, 0}, {0.7f, 0.6f, 0.5f, 0}};
    const float c22[4] = {0.0f, 0.5f, -1.0f, 1.0f};
    const float c25[5][4] = {{0.0f, 0.5f, -1.0f, 1.0f}, {-0.6f, 0.2f, -0.2f, 0}, {0.2f, 0.25f, 0.3f, 0},
                             {0.5f, 0.5f, 0.5f, 0.5f}, {0.75f, 1.0f, 0.4f, 0}};
    const float c45[4] = {0.5f, 0.5f, 0.5f, 0.5f};
    float nodes[3u * 16u][4];
    unsigned n, count = g_keys != 0 ? g_keys + 1u : 5u;

    wl_d3d8_set_vertex_shader_constant(g_dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(g_dev, 4, &more[0][0], 6);
    wl_d3d8_set_vertex_shader_constant(g_dev, 22, c22, 1);
    wl_d3d8_set_vertex_shader_constant(g_dev, 25, &c25[0][0], 5);
    wl_d3d8_set_vertex_shader_constant(g_dev, 45, c45, 1);
    memset(nodes, 0, sizeof nodes);
    for (n = 0; n < count && n < 16u; n++) {
        float t = 0.1f * (float)n;

        nodes[3 * n][0] = cosf(t);
        nodes[3 * n][1] = g_keys != 0 ? -sinf(t) : 0.0f;
        nodes[3 * n][2] = g_keys != 0 ? 0.0f : sinf(t);
        nodes[3 * n + 1][0] = g_keys != 0 ? sinf(t) : 0.0f;
        nodes[3 * n + 1][1] = g_keys != 0 ? cosf(t) : 1.0f;
        nodes[3 * n + 2][0] = g_keys != 0 ? 0.0f : -sinf(t);
        nodes[3 * n + 2][2] = g_keys != 0 ? 1.0f : cosf(t);
        nodes[3 * n][3] = 0.01f * (float)n;
        nodes[3 * n + 1][3] = -0.005f * (float)n;
    }
    wl_d3d8_set_vertex_shader_constant(g_dev, 10, &nodes[0][0], 12);
    wl_d3d8_set_vertex_shader_constant(g_dev, 30, &nodes[0][0], 3u * count);
}

// a draw: the program (an index into the run's two) and the constant c[reg] set to v before it (NONE: none)
typedef struct Step {
    unsigned prog;
    int reg;
    float v[4];
} Step;

static uint64_t fnv(uint64_t h, const void *p, size_t bytes) {
    const uint8_t *b = (const uint8_t *)p;
    size_t i;

    for (i = 0; i < bytes; i++) {
        h = (h ^ b[i]) * 1099511628211ull;
    }
    return h;
}

// what GX holds after a draw: its position matrix, palette, normal matrices, projection and first vertices
static uint64_t gx_digest(uint64_t h) {
    const WlHostGxDirect *g = wl_host_gx_direct();
    unsigned i;

    h = fnv(h, g->position_matrix, sizeof g->position_matrix);
    h = fnv(h, g->palette, sizeof g->palette);
    h = fnv(h, g->normals, sizeof g->normals);
    h = fnv(h, g->projection, sizeof g->projection);
    h = fnv(h, &g->orthographic, sizeof g->orthographic);
    for (i = 0; i < KEPT; i++) {
        const WlGxDirectVertex *v = &g->vertices[i];

        h = fnv(h, v->position, sizeof v->position);
        h = fnv(h, v->color, sizeof v->color);
        h = fnv(h, v->texcoord, sizeof v->texcoord);
        h = fnv(h, v->texcoord_q, sizeof v->texcoord_q);
        h = fnv(h, v->normal, sizeof v->normal);
        h = fnv(h, &v->matrix, sizeof v->matrix);
    }
    return h;
}

// the steps drawn on one device (old: the switch d3d8planold) with programs a and b: the digest of GX after each
// draw and of the last picture
static uint64_t run(unsigned a, unsigned b, bool old, const Step *steps, unsigned n, WlD3d8DrawStats *st) {
    static const uint32_t decl[] = {0x20000000u, 0x40320000u | 0, 0x40120000u | 1, 0x40160000u | 2,
                                    0x40210000u | 4, 0x40210000u | 5, 0xFFFFFFFFu};
    WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};
    WlD3d8VertexShader *vs[2] = {NULL, NULL};
    uint64_t h = 1469598103934665603ull;
    uint32_t words;
    unsigned i;

    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    (void)wl_d3d8_create(&cfg, &g_dev);
    wl_d3d8_set_plan_old(g_dev, old);
    for (i = 0; i < 2; i++) {
        const uint32_t *function = program(i == 0 ? a : b, &words);

        (void)wl_d3d8_create_vertex_shader(g_dev, decl, sizeof decl / sizeof decl[0], function, words, &vs[i]);
    }
    wl_d3d8_set_viewport(g_dev, &vp);
    wl_d3d8_set_stream_source(g_dev, 0, VB, STRIDE);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZWRITEENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZFUNC, 0x203u); // LESSEQUAL
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG1, 0); // DIFFUSE
    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    grid();
    constants();
    for (i = 0; i < n; i++) {
        if (steps[i].reg != NONE) {
            wl_d3d8_set_vertex_shader_constant(g_dev, steps[i].reg, steps[i].v, 1);
        }
        wl_d3d8_set_vertex_shader(g_dev, vs[steps[i].prog]);
        wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
        h = gx_digest(h);
    }
    wl_d3d8_present(g_dev);
    (void)wl_d3d8_read_frame(g_dev, g_frame, W, H);
    h = fnv(h, g_frame, sizeof g_frame);
    wl_d3d8_draw_stats(g_dev, st);
    wl_d3d8_set_vertex_shader(g_dev, NULL);
    for (i = 0; i < 2; i++) {
        wl_d3d8_delete_vertex_shader(g_dev, vs[i]);
    }
    wl_d3d8_destroy(g_dev);
    g_dev = NULL;
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(g_arena);
    g_arena = NULL;
    return h;
}

TEST a_skinned_draw_after_a_constant_moved_makes_its_keys_again(void) {
    // (drawn again unchanged: kept; a node's row moved: its keys made again; set to the value it has: kept; the
    // projection's row moved: made again; a constant the position does not read (the detail scale): made again too,
    // the generation moved)
    static const Step steps[] = {{0, NONE, {0}},
                                 {0, NONE, {0}},
                                 {0, 11, {0.0f, 1.0f, 0.0f, 0.02f}},
                                 {0, 11, {0.0f, 1.0f, 0.0f, 0.02f}},
                                 {0, 0, {0.98f, 0.0f, 0.2f, 0.31f}},
                                 {0, 4, {3.0f, 3.0f, 1.0f, 1.0f}},
                                 {0, NONE, {0}}};
    const unsigned n = sizeof steps / sizeof steps[0];
    WlD3d8DrawStats old, st;
    uint64_t want = run(SKINNED, RIGID, true, steps, n, &old), got = run(SKINNED, RIGID, false, steps, n, &st);

    ASSERT_EQ(n, old.skin_draws);
    ASSERT_EQ(0u, old.plan_keys_made + old.plan_keys_kept);
    ASSERT_EQ(want, got); // (GX sent the same as the way before: no plan shared across a moved constant)
    ASSERT_EQ(n, st.skin_draws);
    ASSERT_EQ(old.skin_keys, st.skin_keys);
    ASSERT_EQ(old.skin_slots, st.skin_slots);
    // (four keys a draw: made at draws 1, 3, 5 and 6, kept at 2, 4 and 7)
    ASSERT_EQ(16u, st.plan_keys_made);
    ASSERT_EQ(12u, st.plan_keys_kept);
    ASSERT_EQ(3u, st.plan_skin_kept);
    PASS();
}

TEST a_rigid_draw_after_a_constant_its_position_reads_moved_probes_again(void) {
    // (unchanged: kept by the generation; the detail scale moved (not read by the position): kept by the rows
    // compared; the projection's row moved: probed again; moved back: probed again)
    static const Step steps[] = {{0, NONE, {0}},
                                 {0, NONE, {0}},
                                 {0, 4, {3.0f, 3.0f, 1.0f, 1.0f}},
                                 {0, 0, {0.98f, 0.0f, 0.2f, 0.31f}},
                                 {0, 0, {0.98f, 0.0f, 0.2f, 0.3f}},
                                 {0, NONE, {0}}};
    const unsigned n = sizeof steps / sizeof steps[0];
    WlD3d8DrawStats old, st;
    uint64_t want = run(RIGID, SKINNED, true, steps, n, &old), got = run(RIGID, SKINNED, false, steps, n, &st);

    ASSERT_EQ(n, old.vsh_xf_draws);
    ASSERT_EQ(3u, old.vsh_probes);
    ASSERT_EQ(want, got); // (GX sent the same as the way before: no plan shared across a moved constant)
    ASSERT_EQ(n, st.vsh_xf_draws);
    ASSERT_EQ(3u, st.vsh_probes);
    ASSERT_EQ(2u, st.plan_probes_same);
    ASSERT_EQ(1u, st.plan_probes_compared);
    PASS();
}

TEST two_programs_drawn_by_turns_each_keep_their_plan(void) {
    // (rigid and skinned by turns, nothing moved: each program's plan kept; then a node's row moved: the skinned keys
    // made again, the rigid probes kept by their rows compared)
    static const Step steps[] = {{0, NONE, {0}}, {1, NONE, {0}}, {0, NONE, {0}}, {1, NONE, {0}},
                                 {0, NONE, {0}}, {1, 12, {0.0f, 0.0f, 1.0f, 0.01f}}, {0, NONE, {0}}, {1, NONE, {0}}};
    const unsigned n = sizeof steps / sizeof steps[0];
    WlD3d8DrawStats old, st;
    uint64_t want = run(RIGID, SKINNED, true, steps, n, &old), got = run(RIGID, SKINNED, false, steps, n, &st);

    ASSERT_EQ(4u, old.skin_draws);
    ASSERT_EQ(8u, old.vsh_xf_draws);
    ASSERT_EQ(want, got); // (GX sent the same as the way before: no plan shared across a moved constant)
    ASSERT_EQ(1u, st.vsh_probes);
    ASSERT_EQ(2u, st.plan_probes_same);
    ASSERT_EQ(1u, st.plan_probes_compared);
    ASSERT_EQ(8u, st.plan_keys_made);
    ASSERT_EQ(8u, st.plan_keys_kept);
    PASS();
}

TEST a_lit_draw_of_twelve_matrices_kept_and_made_again(void) {
    // (twelve keys, each its own matrix: sent in pieces, each piece's normal matrices loaded with its position
    // matrices; drawn again unchanged: every key kept; a node moved: made again)
    static const Step steps[] = {{0, NONE, {0}},
                                 {0, NONE, {0}},
                                 {0, 33, {0.99500417f, -0.09983342f, 0.0f, 0.03f}},
                                 {0, NONE, {0}}};
    const unsigned n = sizeof steps / sizeof steps[0];
    WlD3d8DrawStats old, st;
    uint64_t want, got;

    g_keys = 12;
    want = run(SKINLIT, RIGID, true, steps, n, &old);
    got = run(SKINLIT, RIGID, false, steps, n, &st);
    g_keys = 0;
    ASSERT_EQ(n, old.skin_split_draws);
    ASSERT_EQ(n, old.lit_draws);
    ASSERT_EQ(want, got); // (GX sent the same as the way before: no plan shared across a moved constant)
    ASSERT_EQ(n, st.skin_split_draws);
    ASSERT_EQ(n, st.lit_draws);
    ASSERT_EQ(old.skin_split_pieces, st.skin_split_pieces);
    ASSERT_EQ(2u * 12u, st.plan_keys_made);
    ASSERT_EQ(2u * 12u, st.plan_keys_kept);
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_TEST(a_skinned_draw_after_a_constant_moved_makes_its_keys_again);
    RUN_TEST(a_rigid_draw_after_a_constant_its_position_reads_moved_probes_again);
    RUN_TEST(two_programs_drawn_by_turns_each_keep_their_plan);
    RUN_TEST(a_lit_draw_of_twelve_matrices_kept_and_made_again);
    GREATEST_MAIN_END();
}
