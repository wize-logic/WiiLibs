// SPDX-License-Identifier: MIT
// What a vertex program's draw costs the device, counted under qemu (tools/qemu_icount.py --per): Halo-shaped
// indexed draws (a triangle list of 2346 references to 432 vertices, as a10's world draws of a few hundred
// vertices), their vertices fetched from a stream in Halo's formats, three textures sampled and the vertex fog on,
// drawn with nothing attached to the host's GX (the device's own work alone).
//
//     bench_d3d8_vsh <draws> <rigid|objects|skinned|cube|static|reflect|skincube|posgen|skin12|skinlit|skinmove|envlit|
//          skinshiny|particles|skinkeys|skinnear|point|skinwide>
//         [old|vsh2old|drawold|vbcacheold|skinold|vsh3old|skintexold|lightold|gxshadowold|fetchcacheold|planold|
//          approxenvold|approxskinold|spheremapold|particlesold|skinkeysold|rigidskinold|skinarraysold|combine3old|
//          fetch3old|planmemoold|dlistold|vtx2old|fetchexpold|refsold|drawoh3old|pv3old|vbroomold|sphere2old|
//          skin3old|draw4old|plan3old|gxmatold|skin4old|words2old] [watch]
//         [skinarraysold]
//
// rigid: one program and one transform for every draw (the world's: GX's transform unit takes the position, the
// probes made once); objects: the transform changed at each draw (each model's: the probes made again); skinned: a
// node's rows by v1's index (a character's: the position GX's matrix palette's, four nodes); cube: rigid with stage 1's texture a
// cube map (its coordinate a direction, the sphere map's per vertex: texture_cube.c). old: the way before (wl_d3d8_set_vsh_old:
// interpreted, every output, the position the processor's). The programs (bench_vsh_programs.inc) are compiled ahead
// of time as a title's are (xbox_vsh_codegen --accessor wl_xb_title_vsh_natives). vsh2old: the GX vertices through the
// processor's vertices, every coordinate its (wl_d3d8_set_vsh2_old). drawold: the indices and the
// integers' conversions of before (wl_d3d8_set_draw_old). static: rigid with the fog off under a write watch that sees
// no store (a static mesh: nothing of its vertices the processor's, drawn from the vertex buffer's arrays by index from
// its second draw, vbcache.c); vbcacheold: the way before (wl_d3d8_set_vbcache(dev, 0)). skinold: a skinned program's position the
// processor's (wl_d3d8_set_skin_old). reflect: a bumped reflection's (Halo's environment specular, texture modes 01 11 0B 0C:
// stage 3's cube map at the eye's reflection about the tangent frame's normal, stage 2's normalization cube map in colour
// 1, made per vertex); skincube: skinned with stage 1 a cube map at the eye's reflection about the node's normal (the
// sphere map's coordinate the processor's: GX's matrix palette) and colour 1 per vertex (a shiny character's); posgen:
// T0 an affine function of v0 (GX's texgen from the position), T1 v4, the fog off, the colours once; vsh3old: its vertices the way before (wl_d3d8_set_vsh3_old). skin12:
// skinned with twelve nodes by rows (more matrices than GX's ten: the palette in pieces); skintexold: a skinned draw's
// sphere maps and its draws of more than ten matrices the processor's (wl_d3d8_set_skintex_old).
// skinlit: a character's of Halo's way (two nodes blended, the normal by the blend's rows, two lights and a back term in
// colour 0, colour 1 the eye's dot product with the normal; the normals of unit length): colour 0 GX's lighting's
// through the matrix palette's normal matrices (program_light.c); lightold: the processor's (wl_d3d8_set_light_old).
// A fourth argument "watch": any mode under the still write watch (its vertex buffer's converted inputs kept,
// fetchcache.c); fetchcacheold: the way before (wl_d3d8_set_fetchcache(dev, 0)).
// skinmove: skinned with the transform changed at each draw (every key probed again); planold: the position plans made
// at each draw as before (wl_d3d8_set_plan_old: one program's probes, every skinned key probed). envlit: a world's
// bumped wall of Halo's way (Halo's 10c30c53: colour 0 lit by GX, its alpha v2's squared length, T1 a cube map's
// direction no constant reaches) under the still write watch: drawn from the vertex buffer's arrays, those words made
// once into them (approxenv: program.c d3d8_program_derive); approxenvold: the way before (wl_d3d8_set_approxenv_old).
// skinshiny: skinlit's with colour 1 the eye's highlight and T1 the eye's reflection about the normal (stage 1 a cube
// map), the eye far from the draw: both GX's (approxskin, program_light.c), the program not run (the fog off, stage 1
// the cube map times colour 1, two stages); approxskinold: the processor's (wl_d3d8_set_approxskin_old). reflect with
// "watch": drawn from the vertex buffer's arrays, stage 3's coordinate by GX's texgen from the normal in the camera's
// sphere map (spheremap: program.c, texture_cube.c); spheremapold: the processor's (wl_d3d8_set_spheremap_old).
// particles: Halo's billboards' shape (bd61d04d's: a30's grass), 285 quads of a cell (1140 vertices, v0 and v9 PBYTE3,
// v8 a SHORT1 key of 16 frames and 4 corners read by a0), one stage, the fog off: made from each key's affine forms,
// the position GX's (keyed.c); particlesold: the program run for every vertex (wl_d3d8_set_particles_old).
// skinkeys: a limb of Halo's way (cfc6f3a4's: two nodes by v1's indices, each vertex its own weight v3.x: 128 keys of
// four node pairs, more than the palette's table), lit, the fog off: blended by the processor from each pair's rows,
// colour 0 GX's (program.c skin_blend_plan); skinkeysold: the processor's (wl_d3d8_set_skinkeys_old). Prints the draw
// statistics. By default (rigidskin) every vertex is made its larger weight's node's: the plain palette; rigidskinold:
// the blend as above (wl_d3d8_set_rigidskin_old). A skinned mode with "watch": from its second draw the buffer's
// arrays (skinarrays, vbcache.c: its stand-ins alone fetched and planned, each vertex's matrix byte and indices sent);
// skinarraysold: every vertex fetched, made and sent (wl_d3d8_set_skinarrays_old). combine3old: every stage's texture
// looked up at each draw (wl_d3d8_set_combine3_old, set before the device is made). fetch3old: the fetch and the kept
// conversions as before (wl_d3d8_set_fetch3_old). planmemoold: the draws' plans made as before
// (wl_d3d8_set_planmemo_old); a 5th argument skinarraysold: a skinned mode under the watch, every vertex planned.
// A draw from the arrays (rigid or skinned) from the third on: its display list called (dlist.c: its indices not read,
// its primitives recorded once); dlistold: every draw's indices read and its primitives sent (wl_d3d8_set_dlist_old).
// fetchexpold: the floats' fetch and the kept copies as before (wl_d3d8_set_fetchexp_old).
// pv3old: the per-vertex words with the work a vertex of before (wl_d3d8_set_pv3_old).
// refsold: a draw's words by reference through the pipe a vertex an iteration, as before (gx_direct.h's
// WlGxBisect.refs_old; counted under WL_XB_GXSTUB=count, the console's loops).
// vbroomold: the vertex buffers' arrays each entry's own block, as before (wl_d3d8_set_vbroom_old; by default a rigid
// draw's register words are columns of their own, vbcache.c).
// point: a world's surface lit by a point light of Halo's way (6c936ba4's: T1 and T3 cube maps' directions and T2 a
// volume's coordinate made of v0, v1, v2, v5 and the light's constants) under the still write watch, the fog off, a
// frame presented every 100 draws: drawn from the vertex buffer's arrays from the frame after its constants were first
// seen, those coordinates made once for them (sphere2: program.c); sphere2old: the processor's at each vertex
// (wl_d3d8_set_sphere2_old). Count it from the second hundred draws on (--base "... 200" ... 400).
// skinwide: skinkeys' limb with v1.x 60 values (3 k + a hundredth j: a0 the same node k of four), 20 of them at both
// weights, so 80 keys once the weights are snapped (Halo's first-person arms': more than D3D8_SKIN_KEYS_OLD, more than
// 48 pairs to blend, five matrices): GX's matrix palette (skin3); skin3old: the processor's whole program, as before
// (wl_d3d8_set_skin3_old).
// BENCH_INDICES=<n> (draw4): each draw the mesh's first n indices alone (138: one row of quads, 48 vertices: a30's
// small draws), so that a draw's fixed cost shows; draw4old: the draws' paths as before (wl_d3d8_set_draw4_old).
// plan3old: a skinned draw's keys' rows found and probed as before (wl_d3d8_set_plan3_old; skinmove makes every key at
// every draw, as Halo's constants make most of them).
// gxmatold: GX's matrices and projection compared and kept, the display lists recorded and the divisions as before
// (wl_d3d8_set_gxmat_old).
// BENCH_SKIN4=still|move (skin4): a frame presented after every draw, skinnear's eye where it was (still: from the third
// draw on, the colour 1 and reflections copied from the frame before's, skin_memo.c) or moved at every draw (move: made,
// as a moving character's are, the memo's hashes their cost alone); skin4old: made at every draw, as before
// (wl_d3d8_set_skin4_old).
// words2old: a bumped reflection's words a vertex at a time on the console and two floats as fetched put one at a time,
// as before (wl_d3d8_set_words2_old).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/endian.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/gx_shadow.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/platform.h"
#include "xbox/d3d8/d3d8.h"
#include "xbox/d3d8/device/device.h"
#include "xbox/gpu/psh.h"

enum { BASE = 0x10000u, ARENA = 0x100000u, VB = BASE + 0x1000u, IB = BASE + 0x40000u, TEX = BASE + 0x60000u };
enum { COLS = 24, ROWS = 18, VERTICES = COLS * ROWS, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32 };
enum { QUADS = 285, P_STRIDE = 8 }; // (particles)

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

static uint8_t *g_arena;
// the skinned grid's nodes (skin12: twelve, by rows)
static unsigned g_nodes = 4;
static bool g_wide; // (skinwide: v1.x 40 values of four nodes)

static void *arena_ptr(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx;
    if (va < BASE || va - BASE > ARENA || bytes > ARENA - (va - BASE)) {
        return NULL;
    }
    return g_arena + (va - BASE);
}

// (static's write watch: nothing is ever stored)
static uint32_t still_watch(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx, (void)va, (void)bytes;
    return 1u;
}

static bool still_written(void *ctx, uint32_t va, uint32_t bytes, uint32_t stamp) {
    (void)ctx, (void)va, (void)bytes, (void)stamp;
    return false;
}

static void putf(uint32_t va, float f) {
    uint32_t u;

    memcpy(&u, &f, sizeof u);
    wl_wr_le32(g_arena + (va - BASE), u);
}

// the grid: v0 FLOAT3 (x -2..2, y -1.5..1.5, z 4..8 down the rows: w varies), v1 FLOAT1 (a node's first row, 3 k),
// v2 NORMPACKED3 (up), v4 NORMSHORT2 (the base map's coordinates), v5 NORMSHORT2 (the lightmap's)
static void grid(bool unit) {
    uint32_t r, c, k = 0, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1));
            putf(va + 4, -1.5f + 3.0f * (float)r / (ROWS - 1));
            putf(va + 8, 4.0f + 4.0f * (float)r / (ROWS - 1));
            putf(va + 12, g_wide ? (float)(3u * ((r * COLS + c) % 60u % 4u)) + 0.01f * (float)((r * COLS + c) % 60u / 4u)
                                 : (float)(3u * (g_nodes > 4u ? r * g_nodes / ROWS : (r * COLS + c) % 4u)));
            wl_wr_le32(g_arena + (va + 16 - BASE), (unit ? 0x3FFu : 0x1FFu) << 11); // (0, 1, 0), or (0, 1/2, 0)
            wl_wr_le16(g_arena + (va + 20 - BASE), (uint16_t)(c * 1000u));
            wl_wr_le16(g_arena + (va + 22 - BASE), (uint16_t)(r * 1000u));
            wl_wr_le16(g_arena + (va + 24 - BASE), (uint16_t)(c * 500u));
            wl_wr_le16(g_arena + (va + 26 - BASE), (uint16_t)(r * 500u));
            // (skinkeys: v3.x, the first node's weight; skinwide: the pairs from 20 on one corner each)
            putf(va + 28, g_wide && (r * COLS + c) % 60u >= 20u ? ((r * COLS + c) % 2u != 0 ? 0.9f : 0.1f)
                                                                 : (float)((r * 7u + c) % 32u) / 31.0f);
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

// the particles: QUADS quads, each four corners of one place in the cell (v0 PBYTE3) and colour (v9 PBYTE3), v8 a
// SHORT1 frame * 256 + corner (16 frames); a triangle list
static void quads(void) {
    uint32_t p, c, k = 0, va = VB;

    for (p = 0; p < QUADS; p++) {
        for (c = 0; c < 4; c++, va += P_STRIDE) {
            uint8_t *v = g_arena + (va - BASE);

            v[0] = (uint8_t)(p * 37u % 251u);
            v[1] = (uint8_t)(p * 101u % 241u);
            v[2] = (uint8_t)(p * 13u % 97u);
            v[3] = (uint8_t)(120u + p % 100u);
            v[4] = (uint8_t)(200u - p % 90u);
            v[5] = (uint8_t)(90u + p % 60u);
            wl_wr_le16(v + 6, (uint16_t)(p % 16u * 256u + c));
        }
        {
            const uint16_t a = (uint16_t)(4u * p), quad[6] = {a, (uint16_t)(a + 1u), (uint16_t)(a + 2u), a,
                                                              (uint16_t)(a + 2u), (uint16_t)(a + 3u)};

            for (c = 0; c < 6; c++, k++) {
                wl_wr_le16(g_arena + (IB - BASE) + 2u * k, quad[c]);
            }
        }
    }
}

// the particles' constants (test_d3d8_keyed.c's): c[0..3] the eye's rows (at (0, -10, 1) looking along y), c[27] its
// forward, c[28] it, c[29] the cell's origin, c[30] the key's scales, c[31] the cell's size, c[32..35] the corners,
// c[36..37] the types, c[40..55] the frames
static void quad_constants(WlD3d8Device *dev) {
    const float q = 100.0f / 99.9f;
    const float m[4][4] = {{1.5f, 0, 0, 0}, {0, 0, 2.0f, -2.0f}, {0, q, 0, (10.0f - 0.1f) * q}, {0, 1, 0, 10.0f}};
    const float c27[11][4] = {{0, 1, 0, 0},           {0, -10, 1, 0},         {-4, 0, 0, 0},
                              {1.0f / 256.0f, 16, 0, 0}, {8, 8, 2, 0},        {0, 0, -0.5f, 0},
                              {1, 0, 0.5f, 0},        {1, 1, 0.5f, 1},        {0, 1, -0.5f, 1},
                              {1.2f, -0.05f, 2.4f, 3.2f}, {1.0f, -0.03f, 1.6f, 2.0f}};
    const float origin[4] = {-4, 0, 0, 1}, plane[4] = {0.05f, -0.02f, 1.0f, 0.1f};
    float frames[16][4];
    unsigned f;

    for (f = 0; f < 16; f++) {
        frames[f][0] = (float)(f % 4u) * 0.25f;
        frames[f][1] = (float)(f / 4u) * 0.25f;
        frames[f][2] = 0.25f + 0.0625f * (float)(f % 3u);
        frames[f][3] = 0.25f;
    }
    wl_d3d8_set_vertex_shader_constant(dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(dev, 27, &c27[0][0], 11);
    wl_d3d8_set_vertex_shader_constant(dev, 40, &frames[0][0], 16);
    wl_d3d8_set_vertex_data(dev, 2, origin); // (v2 and v3 not streamed: the cell's origin and ground plane)
    wl_d3d8_set_vertex_data(dev, 3, plane);
}

// c[0..3] a perspective (near 0.1, far 100) of a camera moved by `shift`; c[4] the detail scale, c[5] the ambient,
// c[6] the fog's (scale, offset), c[7] (0, 0, 0, 1), c[8] the light's direction, c[9] its colour, c[10..21] four
// nodes' rows, c[22] the eye
static void constants(WlD3d8Device *dev, float shift) {
    const float q = 100.0f / 99.9f;
    const float m[4][4] = {{1, 0, 0, shift}, {0, 1, 0, 0}, {0, 0, q, -q * 0.1f}, {0, 0, 1, 0}};
    const float more[6][4] = {{4, 4, 1, 1}, {0.2f, 0.2f, 0.2f, 1}, {-0.01f, 1.05f, 0, 0}, {0, 0, 0, 1},
                              {0, 0.7f, -0.7f, 0}, {0.8f, 0.8f, 0.7f, 0}};
    float nodes[36][4];
    unsigned k;

    wl_d3d8_set_vertex_shader_constant(dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(dev, 4, &more[0][0], 6);
    memset(nodes, 0, sizeof nodes);
    for (k = 0; k < g_nodes; k++) {
        nodes[3 * k][0] = nodes[3 * k + 1][1] = nodes[3 * k + 2][2] = 1.0f;
        nodes[3 * k][3] = 0.01f * (float)k;
    }
    wl_d3d8_set_vertex_shader_constant(dev, 10, &nodes[0][0], 3u * g_nodes);
    if (g_nodes <= 4u) {
        const float eye[4] = {shift, 0.5f, -1.0f, 1.0f};

        wl_d3d8_set_vertex_shader_constant(dev, 22, eye, 1);
    }
}

int main(int argc, char **argv) {
    // v0 FLOAT3, v1 FLOAT1, v2 NORMPACKED3, v4 NORMSHORT2, v5 NORMSHORT2 from stream 0
    static const uint32_t decl[] = {0x20000000u, 0x40320000u | 0, 0x40120000u | 1, 0x40160000u | 2,
                                    0x40210000u | 4, 0x40210000u | 5, 0xFFFFFFFFu};
    // (skinkeys: v3 FLOAT1 too, the weight)
    static const uint32_t kdecl[] = {0x20000000u,     0x40320000u | 0, 0x40120000u | 1, 0x40160000u | 2,
                                     0x40210000u | 4, 0x40210000u | 5, 0x40120000u | 3, 0xFFFFFFFFu};
    // (particles: v0 PBYTE3, v9 PBYTE3, v8 SHORT1)
    static const uint32_t pdecl[] = {0x20000000u, 0x40340000u | 0, 0x40340000u | 9, 0x40150000u | 8, 0xFFFFFFFFu};
    unsigned draws = argc > 1 ? (unsigned)atoi(argv[1]) : 10, d, s;
    const char *mode = argc > 2 ? argv[2] : "rigid";
    bool old = argc > 3 && strcmp(argv[3], "old") == 0, skinned = strcmp(mode, "skinned") == 0;
    bool vsh2_old = argc > 3 && strcmp(argv[3], "vsh2old") == 0;
    bool objects = strcmp(mode, "objects") == 0, cube = strcmp(mode, "cube") == 0, still = strcmp(mode, "static") == 0;
    bool reflect = strcmp(mode, "reflect") == 0, skincube = strcmp(mode, "skincube") == 0;
    bool posgen = strcmp(mode, "posgen") == 0, skin12 = strcmp(mode, "skin12") == 0, skinlit = strcmp(mode, "skinlit") == 0;
    bool skinmove = strcmp(mode, "skinmove") == 0; // (plan: skinned, the constants moved at each draw)
    bool envlit = strcmp(mode, "envlit") == 0;
    bool skinshiny = strcmp(mode, "skinshiny") == 0;
    // (vtx2: skinshiny's with the eye near the draw: colour 1 and T1 refused by approxskin, made by d3d8_skin_eval)
    const bool skinnear = strcmp(mode, "skinnear") == 0;
    bool parts = strcmp(mode, "particles") == 0;
    bool keys = strcmp(mode, "skinkeys") == 0;
    const bool point = strcmp(mode, "point") == 0; // (sphere2)
    g_wide = strcmp(mode, "skinwide") == 0;
    keys = keys || g_wide;
    skinshiny = skinshiny || skinnear;
    // (the programs one after the other: rigid, skinned, reflect, skincube, posgen, skinlit, rigidlit, skinshiny,
    // envlit)
    const uint32_t *rigid = g_programs, *skin = rigid + 1u + 4u * (rigid[0] >> 16), *refl = skin + 1u + 4u * (skin[0] >> 16);
    const uint32_t *shiny = refl + 1u + 4u * (refl[0] >> 16), *plane = shiny + 1u + 4u * (shiny[0] >> 16);
    const uint32_t *lit = plane + 1u + 4u * (plane[0] >> 16), *rigidlit = lit + 1u + 4u * (lit[0] >> 16);
    const uint32_t *shiny2 = rigidlit + 1u + 4u * (rigidlit[0] >> 16), *env = shiny2 + 1u + 4u * (shiny2[0] >> 16);
    const uint32_t *part = env + 1u + 4u * (env[0] >> 16), *weights = part + 1u + 4u * (part[0] >> 16);
    skinned = skinned || skinmove;
    // (sphere2: point, the last of the programs)
    const uint32_t *pt = g_programs;
    while (pt + 1u + 4u * (pt[0] >> 16) < g_programs + sizeof g_programs / sizeof g_programs[0]) {
        pt += 1u + 4u * (pt[0] >> 16);
    }
    const uint32_t *function = skinned || skin12 ? skin : reflect ? refl : skincube ? shiny : posgen ? plane
                               : skinlit ? lit : skinshiny ? shiny2 : envlit ? env : parts ? part : keys ? weights
                               : point ? pt : rigid;
    const uint32_t words = 1u + 4u * (function[0] >> 16);
    WlD3d8Config cfg;
    WlD3d8Device *dev = NULL;
    WlD3d8VertexShader *vs = NULL;
    WlD3d8Viewport vp = {0, 0, 640, 480, 0.0f, 1.0f};
    WlD3d8Image im;
    WlD3d8DrawStats st;

    g_arena = calloc(1, ARENA);
    if (g_arena == NULL) {
        return 1;
    }
    wl_gx_init();
    wl_host_gx_direct_reset();
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    if (still || envlit || point || (argc > 4 && strcmp(argv[4], "watch") == 0)) { // (fetchcache: a watch for any mode)
        cfg.mem.watch = still_watch;
        cfg.mem.written = still_written;
    }
    wl_d3d8_set_combine3_old(argc > 3 && strcmp(argv[3], "combine3old") == 0); // (the switch d3d8combine3old)
    if (wl_d3d8_create(&cfg, &dev) != WL_OK) {
        return 1;
    }
    if (argc > 3 && strcmp(argv[3], "vbcacheold") == 0) {
        wl_d3d8_set_vbcache(dev, 0);
    }
    if (argc > 3 && strcmp(argv[3], "fetchcacheold") == 0) {
        wl_d3d8_set_fetchcache(dev, 0); // (the switch d3d8fetchcacheold)
    }
    wl_d3d8_set_vsh_old(dev, old);
    wl_d3d8_set_draw_old(argc > 3 && strcmp(argv[3], "drawold") == 0); // (the switch d3d8drawold)
    wl_d3d8_set_vsh2_old(dev, vsh2_old);
    wl_d3d8_set_skin_old(dev, argc > 3 && strcmp(argv[3], "skinold") == 0); // (the switch d3d8skinold)
    wl_d3d8_set_vsh3_old(dev, argc > 3 && strcmp(argv[3], "vsh3old") == 0); // (the switch d3d8vsh3old)
    wl_gx_shadow_set_old(argc > 3 && strcmp(argv[3], "gxshadowold") == 0); // (the switch gxshadowold)
    wl_d3d8_set_skintex_old(argc > 3 && strcmp(argv[3], "skintexold") == 0); // (the switch d3d8skintexold)
    wl_d3d8_set_light_old(dev, argc > 3 && strcmp(argv[3], "lightold") == 0); // (the switch d3d8lightold)
    wl_d3d8_set_plan_old(dev, argc > 3 && strcmp(argv[3], "planold") == 0); // (the switch d3d8planold)
    wl_d3d8_set_approxenv_old(argc > 3 && strcmp(argv[3], "approxenvold") == 0); // (the switch d3d8approxenvold)
    wl_d3d8_set_approxskin_old(argc > 3 && strcmp(argv[3], "approxskinold") == 0); // (the switch d3d8approxskinold)
    wl_d3d8_set_spheremap_old(argc > 3 && strcmp(argv[3], "spheremapold") == 0); // (the switch d3d8spheremapold)
    wl_d3d8_set_particles_old(argc > 3 && strcmp(argv[3], "particlesold") == 0); // (the switch d3d8particlesold)
    wl_d3d8_set_skinkeys_old(argc > 3 && strcmp(argv[3], "skinkeysold") == 0); // (the switch d3d8skinkeysold)
    wl_d3d8_set_litplan_old(argc > 3 && strcmp(argv[3], "litplanold") == 0); // (the switch d3d8litplanold)
    wl_d3d8_set_drawoh2_old(argc > 3 && strcmp(argv[3], "drawoh2old") == 0); // (the switch d3d8drawoh2old)
    wl_d3d8_set_rigidskin_old(argc > 3 && strcmp(argv[3], "rigidskinold") == 0); // (the switch d3d8rigidskinold)
    wl_d3d8_set_skinarrays_old(argc > 3 && strcmp(argv[3], "skinarraysold") == 0); // (the switch d3d8skinarraysold)
    wl_d3d8_set_fetch3_old(argc > 3 && strcmp(argv[3], "fetch3old") == 0); // (the switch d3d8fetch3old)
    wl_d3d8_set_planmemo_old(argc > 3 && strcmp(argv[3], "planmemoold") == 0); // (the switch d3d8planmemoold)
    wl_d3d8_set_vtx2_old(argc > 3 && strcmp(argv[3], "vtx2old") == 0); // (the switch d3d8vtx2old)
    wl_d3d8_set_fetchexp_old(argc > 3 && strcmp(argv[3], "fetchexpold") == 0); // (the switch d3d8fetchexpold)
    if (argc > 5 && strcmp(argv[5], "skinarraysold") == 0) {
        wl_d3d8_set_skinarrays_old(true); // (planmemo2: a skinned mode under the watch, every vertex planned)
    }
    wl_d3d8_set_dlist_old(argc > 3 && strcmp(argv[3], "dlistold") == 0); // (the switch d3d8dlistold)
    if (argc > 3 && strcmp(argv[3], "refsold") == 0) { // (the switch d3d8refsold: gx_direct.h's WlGxBisect.refs_old)
        WlGxBisect refs_old = *wl_gx_bisect();

        refs_old.refs_old = true;
        wl_gx_bisect_set(&refs_old);
    }
    wl_d3d8_set_drawoh3_old(argc > 3 && strcmp(argv[3], "drawoh3old") == 0); // (the switch d3d8drawoh3old)
    wl_d3d8_set_pv3_old(argc > 3 && strcmp(argv[3], "pv3old") == 0); // (the switch d3d8pv3old)
    wl_d3d8_set_vbroom_old(argc > 3 && strcmp(argv[3], "vbroomold") == 0); // (the switch d3d8vbroomold)
    wl_d3d8_set_sphere2_old(argc > 3 && strcmp(argv[3], "sphere2old") == 0); // (the switch d3d8sphere2old)
    wl_d3d8_set_skin3_old(argc > 3 && strcmp(argv[3], "skin3old") == 0);   // (the switch d3d8skin3old)
    wl_d3d8_set_draw4_old(argc > 3 && strcmp(argv[3], "draw4old") == 0); // (the switch d3d8draw4old)
    wl_d3d8_set_plan3_old(argc > 3 && strcmp(argv[3], "plan3old") == 0); // (the switch d3d8plan3old)
    wl_d3d8_set_gxmat_old(argc > 3 && strcmp(argv[3], "gxmatold") == 0); // (the switch d3d8gxmatold)
    wl_d3d8_set_skin4_old(argc > 3 && strcmp(argv[3], "skin4old") == 0); // (the switch d3d8skin4old)
    wl_d3d8_set_words2_old(argc > 3 && strcmp(argv[3], "words2old") == 0); // (the switch d3d8words2old)
    g_nodes = skin12 ? 12u : 4u;
    if (wl_d3d8_create_vertex_shader(dev, parts ? pdecl : keys ? kdecl : decl,
                                     parts ? sizeof pdecl / sizeof pdecl[0]
                                           : keys ? sizeof kdecl / sizeof kdecl[0] : sizeof decl / sizeof decl[0],
                                     function, words, &vs) != WL_OK) {
        return 1;
    }
    if (parts) {
        quads();
    } else {
        grid(skinlit || envlit || skinshiny || keys);
    }
    wl_d3d8_set_vertex_shader(dev, vs);
    wl_d3d8_set_viewport(dev, &vp);
    constants(dev, 0.0f);
    if (parts) {
        quad_constants(dev);
    }
    if (skinlit || envlit || skinshiny || keys) {
        // c[25] the eye (skinshiny's far from the draw, its w the reflection's 2), c[26] and c[27] light 1, c[28] and
        // c[45] colour 1's, c[29] (the first node's weight, the normal's scale, the back term), c[30..44] five nodes
        // (the identity, each moved)
        const float c25[5][4] = {{skinnear ? 0.3f : 0.0f, skinnear ? 0.2f : 0.5f, skinnear ? 3.0f : skinshiny ? -60.0f : -1.0f, skinshiny ? 2.0f : 1.0f}, {-0.6f, 0.2f, -0.2f, 0}, {0.2f, 0.25f, 0.3f, 0},
                                 {0.5f, 0.5f, 0.5f, 0.5f}, {0.75f, 1.0f, 0.4f, 0}};
        const float c45[4] = {0.5f, 0.5f, 0.5f, 0.5f};
        float nodes[15][4];
        unsigned k;

        memset(nodes, 0, sizeof nodes);
        for (k = 0; k < 5; k++) {
            nodes[3 * k][0] = nodes[3 * k + 1][1] = nodes[3 * k + 2][2] = 1.0f;
            nodes[3 * k][3] = 0.01f * (float)k;
        }
        wl_d3d8_set_vertex_shader_constant(dev, 25, &c25[0][0], 5);
        wl_d3d8_set_vertex_shader_constant(dev, 30, &nodes[0][0], 15);
        wl_d3d8_set_vertex_shader_constant(dev, 45, c45, 1);
    }
    if (point) {
        // (sphere2: c[50] the light and its fall-off, c[51].w the volume's r at it, c[52..54] the gel's turn)
        const float c50[5][4] = {{0.5f, 0.4f, 5.0f, 0.12f}, {0.0f, 0.0f, 0.0f, 0.5f}, {0.8f, 0.0f, -0.6f, 0.0f},
                                 {0.0f, 1.0f, 0.0f, 0.0f}, {0.6f, 0.0f, 0.8f, 0.0f}};

        wl_d3d8_set_vertex_shader_constant(dev, 50, &c50[0][0], 5);
    }
    wl_d3d8_set_stream_source(dev, 0, VB, parts ? P_STRIDE : STRIDE);
    wl_d3d8_set_render_state(dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_render_state(dev, WL_D3D8_RS_FOGENABLE, still || posgen || skinshiny || parts || keys || point ? 0u : 1u);
    // three stages each a 4 x 4 A8R8G8B8 texture times the current
    memset(&im, 0, sizeof im);
    im.key = 0x5000u;
    im.data_va = TEX;
    im.format = 0x2u << 4 | 0x06u << 8 | 1u << 16 | 2u << 20 | 2u << 24;
    for (s = 0; s < 3; s++) {
        WlD3d8Image cm = im;

        // (a cube map: six 4 x 4 faces one after the other, 128-byte aligned, at the same address)
        cm.key = 0x5001u;
        cm.format |= 1u << 2;
        wl_d3d8_set_texture(dev, s, (cube || skincube || envlit || skinshiny) && s == 1 ? &cm : &im);
        wl_d3d8_set_texture_stage_state(dev, s, WL_D3D8_TSS_COLOROP, 4);   // MODULATE
        wl_d3d8_set_texture_stage_state(dev, s, WL_D3D8_TSS_COLORARG1, 2); // TEXTURE
        // DIFFUSE, CURRENT (skinshiny's stage 1 SPECULAR: colour 1 read; its stage 2 off, T2 not written)
        wl_d3d8_set_texture_stage_state(dev, s, WL_D3D8_TSS_COLORARG2, s == 0 ? 0u : skinshiny && s == 1 ? 4u : 1u);
        wl_d3d8_set_texture_stage_state(dev, s, WL_D3D8_TSS_TEXCOORDINDEX, s);
    }
    if (skinshiny) {
        wl_d3d8_set_texture_stage_state(dev, 2, WL_D3D8_TSS_COLOROP, 1); // DISABLE
    }
    if (point) {
        // (sphere2: stages 1 and 3 cube maps, stage 2 a 4 x 4 x 4 volume at the same address)
        WlD3d8Image cm = im, vol = im;

        cm.key = 0x5001u;
        cm.format |= 1u << 2;
        vol.key = 0x5002u;
        vol.format = (vol.format & ~0xF0u) | 0x3u << 4 | 2u << 28;
        wl_d3d8_set_texture(dev, 1, &cm);
        wl_d3d8_set_texture(dev, 2, &vol);
        wl_d3d8_set_texture(dev, 3, &cm);
        wl_d3d8_set_texture_stage_state(dev, 3, WL_D3D8_TSS_COLOROP, 4);   // MODULATE
        wl_d3d8_set_texture_stage_state(dev, 3, WL_D3D8_TSS_COLORARG1, 2); // TEXTURE
        wl_d3d8_set_texture_stage_state(dev, 3, WL_D3D8_TSS_COLORARG2, 1); // CURRENT
        wl_d3d8_set_texture_stage_state(dev, 3, WL_D3D8_TSS_TEXCOORDINDEX, 3);
    }
    if (parts) {
        wl_d3d8_set_texture_stage_state(dev, 1, WL_D3D8_TSS_COLOROP, 1); // DISABLE (one stage: T0)
    }
    if (reflect) {
        // stage 0 the bump map, 2 and 3 cube maps; one combiner, r0 = t3 times t2 (the normalization cube map's
        // lookup then colour 1), the final combiner's D r0 (test_d3d8_wash.c's, t2 read)
        uint32_t def[60];
        WlD3d8Image cm = im;

        cm.key = 0x5001u;
        cm.format |= 1u << 2;
        wl_d3d8_set_texture(dev, 2, &cm);
        wl_d3d8_set_texture(dev, 3, &cm);
        memset(def, 0, sizeof def);
        def[WL_XBOX_PSH_COMBINER_COUNT] = 0x00000001u;
        def[WL_XBOX_PSH_RGB_INPUTS0] = 0x0b0a0000u;
        def[WL_XBOX_PSH_RGB_OUTPUTS0] = 0x000000c0u;
        def[WL_XBOX_PSH_FINAL_INPUTS_ABCD] = 0x0000000cu;
        def[WL_XBOX_PSH_FINAL_INPUTS_EFG] = 0x00001c00u;
        def[54] = 0x01u | 0x11u << 5 | 0x0Bu << 10 | 0x0Cu << 15; // (PSTextureModes)
        wl_d3d8_set_pixel_shader(dev, def, 60);
    }
    const char *bench_indices = getenv("BENCH_INDICES");
    const unsigned count = bench_indices != NULL && atoi(bench_indices) > 0 && (unsigned)atoi(bench_indices) < INDICES
                               ? (unsigned)atoi(bench_indices) / 3u * 3u
                               : INDICES;
    const char *bench_skin4 = getenv("BENCH_SKIN4");
    const unsigned skin4 = bench_skin4 == NULL ? 0u : strcmp(bench_skin4, "still") == 0 ? 1u
                           : strcmp(bench_skin4, "move") == 0 ? 2u : 0u;

    for (d = 0; d < draws; d++) {
        if (objects || skinmove) {
            constants(dev, 0.001f * (float)(d % 64u));
        }
        if (skin4 == 2u) {
            const float eye[4] = {0.3f + 0.001f * (float)(d % 64u), 0.2f, 3.0f, 2.0f}; // (skinnear's c25, moved)

            wl_d3d8_set_vertex_shader_constant(dev, 25, eye, 1);
        }
        wl_d3d8_draw_indexed_vertices(dev, 5, parts ? 6u * QUADS : count, IB);
        if (skin4 != 0u || d % 100u == 99u) {
            wl_d3d8_present(dev);
        }
    }
    wl_d3d8_present(dev);
    wl_d3d8_draw_stats(dev, &st);
    printf("%s%s: %u draws, %u of a program (%u compiled ahead of time, %u on the transform unit, %u probed), "
           "%u vertices run; words %u, texgen %u (coordinates %u, sent %u); from arrays %u (made %u); matrix palette %u"
           " (matrices %u, split %u in %u pieces); dependent %u, GX sphere maps %u (palette %u), texgen from the position %u;"
           " colour 0 lit by GX %u; with words made into the arrays %u; colour 1 by GX %u, reflections by GX %u, not run %u;"
           " reflections from the camera's sphere map %u (maps made %u); keyed %u (keys %u, probe vertices %u);"
           " blended %u (pairs %u, probe vertices %u), the processor's by keys %u; skinned from arrays %u (made %u,"
           " missed %u, refused %u); display lists made %u, called %u\n",
           mode,
           old ? " old" : vsh2_old ? " vsh2old" : "", draws, (unsigned)st.vsh_draws, (unsigned)st.vsh_native_draws,
           (unsigned)st.vsh_xf_draws, (unsigned)st.vsh_probes, (unsigned)st.vsh_vertices, (unsigned)st.vsh2_words,
           (unsigned)st.vsh2_tg_draws, (unsigned)st.vsh2_tg_stages, (unsigned)st.vsh2_tg_sent, (unsigned)st.vbc_draws,
           (unsigned)st.vbc_made, (unsigned)st.skin_draws, (unsigned)st.skin_slots, (unsigned)st.skin_split_draws,
           (unsigned)st.skin_split_pieces, (unsigned)st.ps_dependent, (unsigned)st.vsh2_sphere_xf, (unsigned)st.skin_sphere_xf,
           (unsigned)st.vsh3_tg_position_draws, (unsigned)st.lit_draws, (unsigned)st.env_draws,
           (unsigned)st.approx_d1_draws, (unsigned)st.approx_tex_draws, (unsigned)st.approx_norun_draws,
           (unsigned)st.sm_draws, (unsigned)st.sm_made, (unsigned)st.keyed_draws, (unsigned)st.keyed_keys,
           (unsigned)st.keyed_probes, (unsigned)st.skw_wide_draws, (unsigned)st.skw_wide_pairs,
           (unsigned)st.skw_wide_probes, (unsigned)st.skin_cpu_keys, (unsigned)st.ska_draws, (unsigned)st.ska_made,
           (unsigned)st.ska_missed, (unsigned)st.ska_refused, (unsigned)st.dl_made, (unsigned)st.dl_calls);
    wl_d3d8_set_vertex_shader(dev, NULL);
    wl_d3d8_delete_vertex_shader(dev, vs);
    wl_d3d8_destroy(dev);
    wl_gx_shutdown();
    free(g_arena);
    return st.vsh_draws + st.vbc_draws == draws || old ? 0 : 1;
}
