// SPDX-License-Identifier: MIT
// Vertex programs' draws (program.c): a position affine in v0 made by GX's transform unit draws what the processor's
// draws (the switch d3d8vshold, wl_d3d8_set_vsh_old), a second pass over the same geometry meets the first's depths
// exactly, a skinned program's position is made by GX's matrix palette (a matrix a node: within GX's rounding of the
// processor's, and to the bit the processor's with the switch d3d8skinold), a draw of more nodes than GX's ten matrices
// in pieces of ten (to the bit its halves drawn as two draws; the processor's with the switch d3d8skintexold), a skinned
// draw's sphere map made by GX from the processor's direction (within GX's rounding of the processor's), colours
// the same at every vertex are made once, and
// a program whose screen-space conversion is not the standard one is left to the processor. Synthetic scenes
// (bench_vsh_programs.inc's programs), drawn by wl/gxsoft.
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

enum { BASE = 0x10000u, ARENA = 0x100000u, W = 640, H = 480, VB = BASE + 0x1000u, IB = BASE + 0x40000u,
       TEX = BASE + 0x60000u };
enum { COLS = 24, ROWS = 18, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32 };

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

static uint8_t *g_arena;
static uint8_t g_frame[W * H * 4], g_before[W * H * 4];
// the nodes the grid's vertices take in turn (v1: 3 k), each its own translation in c[10 + 3 k ..]; g_band: by rows
// instead (row r's node r g_nodes / ROWS: a limb's vertices sharing their nodes)
static unsigned g_nodes = 4;
static bool g_band;
static WlD3d8Device *g_dev;
static WlD3d8VertexShader *g_vs;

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

// the grid of bench_d3d8_vsh.c: v0 FLOAT3 (x -2..2, y -1.5..1.5, z from z0 to z0 + 4 down the rows), v1 FLOAT1 (a
// node's first row), v2 NORMPACKED3 (up), v4 and v5 NORMSHORT2; a triangle list over it
static void grid(float z0) {
    uint32_t r, c, k = 0, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1));
            putf(va + 4, -1.5f + 3.0f * (float)r / (ROWS - 1));
            putf(va + 8, z0 + 4.0f * (float)r / (ROWS - 1));
            putf(va + 12, (float)(3u * (g_band ? r * g_nodes / ROWS : (r * COLS + c) % g_nodes)));
            wl_wr_le32(g_arena + (va + 16 - BASE), 0x1FFu << 11);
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

// c[0..3] a perspective (near 0.1, far 100) turned a little about y and moved by (dx, 0, dz); c[5] the colour; the
// skinned program's light (c[8], c[9]), c[7] (0, 0, 0, 1) and g_nodes nodes' rows (c[10..])
static void constants(float dx, float dz, const float color[4]) {
    const float q = 100.0f / 99.9f, s = 0.2f, k = 0.98f;
    const float m[4][4] = {{k, 0, s, dx}, {0, 1, 0, 0}, {-s * q, 0, k * q, (dz - 0.1f) * q}, {-s, 0, k, dz}};
    const float more[5][4] = {{0, 0, 0, 1}, {0, 0.7f, -0.7f, 0}, {0.8f, 0.8f, 0.7f, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}};
    float nodes[48][4];
    unsigned n;

    wl_d3d8_set_vertex_shader_constant(g_dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(g_dev, 5, color, 1);
    wl_d3d8_set_vertex_shader_constant(g_dev, 7, &more[0][0], 3);
    memset(nodes, 0, sizeof nodes);
    for (n = 0; n < g_nodes && n < 16u; n++) {
        nodes[3 * n][0] = nodes[3 * n + 1][1] = nodes[3 * n + 2][2] = 1.0f;
        nodes[3 * n][3] = 0.01f * (float)n;
        nodes[3 * n + 1][3] = -0.005f * (float)n;
    }
    wl_d3d8_set_vertex_shader_constant(g_dev, 10, &nodes[0][0], 3u * (g_nodes < 16u ? g_nodes : 16u));
}

// a device (the way before with old) with the program (bench_vsh_programs.inc's first, or its second: skinned) set,
// the depth test LESSEQUAL with writes, the back buffer cleared
static void begin(bool old, const uint32_t *function, uint32_t words) {
    static const uint32_t decl[] = {0x20000000u, 0x40320000u | 0, 0x40120000u | 1, 0x40160000u | 2,
                                    0x40210000u | 4, 0x40210000u | 5, 0xFFFFFFFFu};
    WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};

    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    (void)wl_d3d8_create(&cfg, &g_dev);
    wl_d3d8_set_vsh_old(g_dev, old);
    g_vs = NULL;
    (void)wl_d3d8_create_vertex_shader(g_dev, decl, sizeof decl / sizeof decl[0], function, words, &g_vs);
    wl_d3d8_set_vertex_shader(g_dev, g_vs);
    wl_d3d8_set_viewport(g_dev, &vp);
    wl_d3d8_set_stream_source(g_dev, 0, VB, STRIDE);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZWRITEENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZFUNC, 0x203u); // LESSEQUAL
    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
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

static void present(void) {
    wl_d3d8_present(g_dev);
    (void)wl_d3d8_read_frame(g_dev, g_frame, W, H);
}

static uint32_t rigid_words(void) {
    return 1u + 4u * (g_programs[0] >> 16);
}
static const uint32_t *skinned_function(void) {
    return &g_programs[rigid_words()];
}
static uint32_t skinned_words(void) {
    return 1u + 4u * (skinned_function()[0] >> 16);
}

// pixels of g_frame that differ from g_before by more than tol in a channel, and those lit (not the clear's black)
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

static const float k_red[4] = {1.0f, 0.0f, 0.0f, 1.0f}, k_green[4] = {0.0f, 1.0f, 0.0f, 1.0f};

TEST a_rigid_program_on_the_transform_unit_draws_what_the_processor_draws(void) {
    WlD3d8DrawStats st;
    uint32_t lit, off;
    int pass;

    for (pass = 0; pass < 2; pass++) {
        // (the camera away from the model's origin, then at it: the probes' w 0 there)
        float dz = pass == 0 ? 0.5f : 0.0f;

        begin(true, g_programs, rigid_words());
        grid(4.0f);
        constants(0.3f, dz, k_red);
        wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
        present();
        memcpy(g_before, g_frame, sizeof g_frame);
        wl_d3d8_draw_stats(g_dev, &st);
        ASSERT_EQ(0u, st.vsh_xf_draws);
        end();

        begin(false, g_programs, rigid_words());
        grid(4.0f);
        constants(0.3f, dz, k_red);
        wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
        present();
        wl_d3d8_draw_stats(g_dev, &st);
        ASSERT_EQ(1u, st.vsh_draws);
        ASSERT_EQ(1u, st.vsh_xf_draws);
        ASSERT_EQ(1u, st.vsh_probes);
        ASSERT_EQ(1u, st.vsh_once_draws); // (oD0 c[5])
        off = differing(8, &lit);
        // (the transform unit's arithmetic its own: an edge's pixel may move, nothing else)
        if (lit < 20000u || off > lit / 200u) {
            fprintf(stderr, "pass %d: %u of %u lit pixels off\n", pass, (unsigned)off, (unsigned)lit);
            FAIL();
        }
        end();
    }
    PASS();
}

TEST a_second_pass_meets_the_first_ones_depths(void) {
    WlD3d8DrawStats st;
    uint32_t i, red = 0, green = 0;

    // the base pass red with depth writes, a second pass of the same geometry green, LESSEQUAL, no writes (another
    // program's draw of the same transform: a lightmap's over a base map's): green wherever the first drew
    begin(false, g_programs, rigid_words());
    grid(4.0f);
    constants(0.3f, 0.5f, k_red);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZWRITEENABLE, 0);
    constants(0.3f, 0.5f, k_green);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
    present();
    for (i = 0; i < (uint32_t)W * H; i++) {
        red += g_frame[4 * i] > 128u ? 1u : 0u;
        green += g_frame[4 * i + 1] > 128u ? 1u : 0u;
    }
    wl_d3d8_draw_stats(g_dev, &st);
    ASSERT_EQ(2u, st.vsh_xf_draws);
    ASSERT_EQ(1u, st.vsh_probes); // (the colour's constant is not the position's: the probes kept)
    if (red != 0 || green < 20000u) {
        fprintf(stderr, "red %u green %u\n", (unsigned)red, (unsigned)green);
        FAIL();
    }
    end();
    PASS();
}

// the skinned program's grid drawn once (the way before with old; skin_old: the switch d3d8skinold) into g_frame
static void skinned_draw(bool old, bool skin_old, WlD3d8DrawStats *st) {
    begin(old, skinned_function(), skinned_words());
    wl_d3d8_set_skin_old(g_dev, skin_old);
    grid(4.0f);
    constants(0.3f, 0.5f, k_red);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
    present();
    wl_d3d8_draw_stats(g_dev, st);
    end();
}

TEST a_skinned_program_on_the_matrix_palette_draws_what_the_processor_draws(void) {
    WlD3d8DrawStats st;
    uint32_t lit, off;

    g_nodes = 4;
    g_band = false;
    skinned_draw(true, false, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    ASSERT_EQ(0u, st.skin_draws);
    skinned_draw(false, false, &st);
    ASSERT_EQ(1u, st.vsh_draws);
    ASSERT_EQ(1u, st.vsh_xf_draws);
    ASSERT_EQ(1u, st.skin_draws);
    ASSERT_EQ(4u, st.skin_keys);  // (a node each)
    ASSERT_EQ(4u, st.skin_slots); // (four matrices: each node's translation its own)
    ASSERT_EQ((uint32_t)(COLS * ROWS), st.skin_vertices);
    off = differing(8, &lit);
    // (the transform unit's arithmetic its own: an edge's pixel may move, nothing else)
    if (lit < 20000u || off > lit / 200u) {
        fprintf(stderr, "%u of %u lit pixels off\n", (unsigned)off, (unsigned)lit);
        FAIL();
    }
    // the switch d3d8skinold: the processor's position, to the bit the way before's
    skinned_draw(false, true, &st);
    ASSERT_EQ(0u, st.vsh_xf_draws);
    ASSERT_EQ(0u, st.skin_draws);
    ASSERT_EQ(1u, st.vsh_cpu_shape);
    ASSERT_EQ(0u, differing(0, &lit));
    ASSERT(lit > 20000u);
    PASS();
}

TEST more_nodes_than_gx_has_matrices_go_on_the_palette_in_pieces(void) {
    WlD3d8DrawStats st;
    uint32_t lit, off;

    // twelve nodes in turn (every triangle three of them: the most pieces), against the processor's
    g_nodes = 12;
    skinned_draw(true, false, &st);
    memcpy(g_before, g_frame, sizeof g_frame);
    skinned_draw(false, false, &st);
    ASSERT_EQ(1u, st.skin_draws);
    ASSERT_EQ(1u, st.skin_split_draws);
    ASSERT_EQ(12u, st.skin_slots);
    ASSERT(st.skin_split_pieces > 1u);
    ASSERT_EQ(0u, st.skin_cpu_slots);
    off = differing(8, &lit);
    // (GX's arithmetic: an edge's pixel may move, nothing else)
    if (lit < 20000u || off > lit / 200u) {
        fprintf(stderr, "%u of %u lit pixels off\n", (unsigned)off, (unsigned)lit);
        FAIL();
    }
    // the switch d3d8skintexold: the processor's, to the bit
    wl_d3d8_set_skintex_old(true);
    skinned_draw(false, false, &st);
    wl_d3d8_set_skintex_old(false);
    ASSERT_EQ(0u, st.skin_draws);
    ASSERT_EQ(1u, st.skin_cpu_slots);
    ASSERT_EQ((uint32_t)(COLS * ROWS), st.skin_cpu_vertices);
    ASSERT_EQ(0u, differing(0, &lit));
    ASSERT(lit > 20000u);
    g_nodes = 4;
    PASS();
}

// the grid as one triangle strip (each row pair's, joined by two repeated references: four triangles of no area),
// `lead` references of the first repeated before it (one: every triangle's winding turned), drawn with culling `cull`
// (the way before with old) into g_frame; its references
enum { STRIP_IB = BASE + 0x50000u };
static uint32_t strip_draw(bool old, uint32_t lead, uint32_t cull, WlD3d8DrawStats *st) {
    uint32_t r, c, k = 0, i;

    begin(old, skinned_function(), skinned_words());
    grid(4.0f);
    for (i = 0; i < lead; i++) {
        wl_wr_le16(g_arena + (STRIP_IB - BASE) + 2u * k++, 0);
    }
    for (r = 0; r + 1 < ROWS; r++) {
        if (r > 0) {
            wl_wr_le16(g_arena + (STRIP_IB - BASE) + 2u * k++, (uint16_t)(r * COLS + COLS - 1));
            wl_wr_le16(g_arena + (STRIP_IB - BASE) + 2u * k++, (uint16_t)(r * COLS));
        }
        for (c = 0; c < COLS; c++) {
            wl_wr_le16(g_arena + (STRIP_IB - BASE) + 2u * k++, (uint16_t)(r * COLS + c));
            wl_wr_le16(g_arena + (STRIP_IB - BASE) + 2u * k++, (uint16_t)((r + 1) * COLS + c));
        }
    }
    constants(0.3f, 0.5f, k_red);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, cull);
    wl_d3d8_draw_indexed_vertices(g_dev, 6, k, STRIP_IB);
    present();
    wl_d3d8_draw_stats(g_dev, st);
    end();
    return k;
}

TEST a_split_strip_keeps_its_windings(void) {
    WlD3d8DrawStats st;
    uint32_t lit, off, lead, cull, drawn;

    // twelve nodes by rows, the strip culled: its pieces begun at an even triangle and (one reference before it) at an
    // odd one each wound as the strip's (an odd piece led by its first vertex twice), against the processor's
    g_nodes = 12;
    g_band = true;
    for (lead = 0; lead < 2; lead++) {
        for (cull = 0x900u, drawn = 0; cull <= 0x901u; cull++) { // (CW, CCW: the one that draws the grid)
            strip_draw(true, lead, cull, &st);
            (void)differing(0, &lit);
            if (lit < 20000u) {
                continue;
            }
            drawn++;
            memcpy(g_before, g_frame, sizeof g_frame);
            strip_draw(false, lead, cull, &st);
            ASSERT_EQ(1u, st.skin_split_draws);
            ASSERT(st.skin_split_pieces >= 2u);
            off = differing(8, &lit);
            if (lit < 20000u || off > lit / 200u) {
                fprintf(stderr, "lead %u cull %u: %u of %u lit pixels off\n", (unsigned)lead, (unsigned)cull,
                        (unsigned)off, (unsigned)lit);
                FAIL();
            }
        }
        ASSERT_EQ(1u, drawn);
    }
    g_band = false;
    g_nodes = 4;
    PASS();
}

TEST a_split_draw_draws_what_its_halves_draw(void) {
    WlD3d8DrawStats st;
    uint32_t lit, half = (ROWS - 1) / 2u * (COLS - 1) * 6u;

    // twelve nodes by rows: the rows' first half seven of them and the second six, each half on the palette whole; the
    // whole draw's pieces (ten matrices, then the rest) the same triangles through the same matrices: to the bit
    g_nodes = 12;
    g_band = true;
    begin(false, skinned_function(), skinned_words());
    grid(4.0f);
    constants(0.3f, 0.5f, k_red);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, half, IB);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES - half, IB + 2u * half);
    present();
    wl_d3d8_draw_stats(g_dev, &st);
    end();
    ASSERT_EQ(2u, st.skin_draws);
    ASSERT_EQ(0u, st.skin_split_draws);
    memcpy(g_before, g_frame, sizeof g_frame);
    skinned_draw(false, false, &st);
    g_band = false;
    g_nodes = 4;
    ASSERT_EQ(1u, st.skin_draws);
    ASSERT_EQ(1u, st.skin_split_draws);
    ASSERT_EQ(2u, st.skin_split_pieces);
    ASSERT_EQ(0u, differing(0, &lit));
    ASSERT(lit > 20000u);
    PASS();
}

// the skincube program (bench_vsh_programs.inc's fourth: skinned, T1 the eye's reflection about the node's normal) with
// stage 1 a cube map of one colour a face, its colour drawn alone (skintex_old: the switch d3d8skintexold) into g_frame
static void skincube_draw(bool old, bool skintex_old, WlD3d8DrawStats *st) {
    static const uint32_t face[6] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFF00u, 0xFF00FFFFu, 0xFFFF00FFu};
    static const float extra[4] = {4.0f, 4.0f, 2.0f, 1.0f}, eye[4] = {0.0f, -2.0f, 6.0f, 1.0f};
    const uint32_t *f = skinned_function() + skinned_words(), *cube = f + 1u + 4u * (f[0] >> 16);
    WlD3d8Image im;
    uint32_t k, i;

    g_nodes = 4; // (another test's FAIL may have left them)
    g_band = false;
    begin(old, cube, 1u + 4u * (cube[0] >> 16));
    wl_d3d8_set_skintex_old(skintex_old);
    grid(4.0f);
    constants(0.3f, 0.5f, k_red);
    wl_d3d8_set_vertex_shader_constant(g_dev, 4, extra, 1);
    wl_d3d8_set_vertex_shader_constant(g_dev, 22, eye, 1);
    // (a swizzled A8R8G8B8 cube map of 8 x 8 faces: test_d3d8_device2.c's)
    for (k = 0; k < 6; k++) {
        for (i = 0; i < 64; i++) {
            wl_wr_le32(g_arena + (TEX - BASE) + k * 256u + i * 4u, (face[k] & 0xFFC0C0C0u) | (i * 0x010101u & 0x3F3F3Fu));
        }
    }
    memset(&im, 0, sizeof im);
    im.key = TEX + 0x8000u;
    im.data_va = TEX;
    im.format = 4u | 0x2u << 4 | 0x06u << 8 | 1u << 16 | 3u << 20 | 3u << 24;
    wl_d3d8_set_texture(g_dev, 1, &im);
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG1, 0); // DIFFUSE
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_COLORARG1, 2); // TEXTURE
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_TEXCOORDINDEX, 1);
    wl_d3d8_set_texture_stage_state(g_dev, 2, WL_D3D8_TSS_COLOROP, 1); // DISABLE
    wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
    present();
    wl_d3d8_draw_stats(g_dev, st);
    end();
    wl_d3d8_set_skintex_old(false);
}

TEST a_palette_draws_sphere_map_made_by_gx(void) {
    WlD3d8DrawStats st;
    uint32_t lit, off;

    // the processor's (s, t) on the palette (the switch d3d8skintexold), against GX's from the processor's direction
    skincube_draw(false, true, &st);
    ASSERT_EQ(1u, st.skin_draws);
    ASSERT_EQ(0u, st.skin_sphere_xf);
    memcpy(g_before, g_frame, sizeof g_frame);
    skincube_draw(false, false, &st);
    ASSERT_EQ(1u, st.skin_draws);
    ASSERT_EQ(1u, st.skin_sphere_xf);
    off = differing(8, &lit);
    // (GX's sphere map within its rounding of the processor's: a face's edge may move a pixel)
    if (lit < 20000u || off > lit / 200u) {
        fprintf(stderr, "%u of %u lit pixels off\n", (unsigned)off, (unsigned)lit);
        FAIL();
    }
    // (and the processor's whole draw, the way before the palette: the same faces)
    skincube_draw(true, false, &st);
    ASSERT_EQ(0u, st.skin_draws);
    off = differing(8, &lit);
    if (lit < 20000u || off > lit / 200u) {
        fprintf(stderr, "processor's: %u of %u lit pixels off\n", (unsigned)off, (unsigned)lit);
        FAIL();
    }
    PASS();
}

// the position to the screen by c[30] and c[31], not SetViewport's c[-38] and c[-37] (assembled by
// xbox/tests/gpu/vsh_programs.py's assemble)
static const uint32_t g_own_viewport[] = {
    0x00092078u,
    0x00000000u, 0x00EC001Bu, 0x0836186Cu, 0x08C00000u, // dp4 r12.x, v0, c[0]
    0x00000000u, 0x00EC201Bu, 0x0836186Cu, 0x04C00000u, // dp4 r12.y, v0, c[1]
    0x00000000u, 0x00EC401Bu, 0x0836186Cu, 0x02C00000u, // dp4 r12.z, v0, c[2]
    0x00000000u, 0x00EC601Bu, 0x0836186Cu, 0x01C00000u, // dp4 r12.w, v0, c[3]
    0x00000000u, 0x0600001Bu, 0x003603FFu, 0x10180000u, // ircc r1.x, r12.w
    0x00000000u, 0x0040001Bu, 0xC400286Cu, 0x0EC00000u, // mul r12.xyz, r12, r1.x
    0x00000000u, 0x002FE01Bu, 0x0C36006Cu, 0x0F200000u, // mov r2, c[31]
    0x00000000u, 0x008FC01Bu, 0xC436186Cu, 0x9000E800u, // mad oPos.xyz, r12, c[30], r2
    0x00000000u, 0x002CA01Bu, 0x0C36006Cu, 0x0000F819u, // mov oD0, c[5] (the last)
};

TEST another_screen_space_conversion_is_left_to_the_processor(void) {
    // a quarter of the screen's scale and offset in c[30] and c[31]: the probes find the conversion not the
    // standard one, and the processor draws it as before (to the bit)
    static const float view[2][4] = {{160.0f, -120.0f, 16777215.0f, 0.0f}, {160.5f, 120.5f, 0.0f, 0.0f}};
    WlD3d8DrawStats st;
    uint32_t lit;
    int old;

    for (old = 1; old >= 0; old--) {
        begin(old != 0, g_own_viewport, sizeof g_own_viewport / sizeof g_own_viewport[0]);
        grid(4.0f);
        constants(0.3f, 0.5f, k_red);
        wl_d3d8_set_vertex_shader_constant(g_dev, 30, &view[0][0], 2);
        wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
        present();
        wl_d3d8_draw_stats(g_dev, &st);
        ASSERT_EQ(0u, st.vsh_xf_draws);
        if (old) {
            memcpy(g_before, g_frame, sizeof g_frame);
        } else {
            ASSERT_EQ(1u, st.vsh_cpu_probe);
            ASSERT_EQ(0u, differing(0, &lit));
            ASSERT(lit > 5000u);
        }
        end();
    }
    PASS();
}

SUITE(d3d8_vsh) {
    RUN_TEST(a_rigid_program_on_the_transform_unit_draws_what_the_processor_draws);
    RUN_TEST(a_second_pass_meets_the_first_ones_depths);
    RUN_TEST(a_skinned_program_on_the_matrix_palette_draws_what_the_processor_draws);
    RUN_TEST(more_nodes_than_gx_has_matrices_go_on_the_palette_in_pieces);
    RUN_TEST(a_split_draw_draws_what_its_halves_draw);
    RUN_TEST(a_split_strip_keeps_its_windings);
    RUN_TEST(a_palette_draws_sphere_map_made_by_gx);
    RUN_TEST(another_screen_space_conversion_is_left_to_the_processor);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(d3d8_vsh);
    GREATEST_MAIN_END();
}
