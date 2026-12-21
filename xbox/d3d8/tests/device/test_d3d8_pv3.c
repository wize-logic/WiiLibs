// SPDX-License-Identifier: MIT
// pv3: the processor's vertex programs' words made with less work a vertex (program.c words_from_outputs:
// a lit draw's normal and alpha a loop for each alpha's kind with the tangent's zeros in the same pass, a volume's
// coordinate with its choices made once, on the console a sphere map's directions by paired singles) give GX what the
// way before gave it, to the bit (the switch d3d8pv3old: wl_d3d8_set_pv3_old), frame after frame: a world's bumped
// wall of Halo's way (bench_vsh_programs.inc's envlit: colour 0 lit by GX, its alpha v2's squared length, T1 a cube
// map's direction, so the binormal's tangent zeros), drawn by the processor each frame (no write watch) with the eye
// moving, a keyed program's particles and a lit skinned draw with the eye near (test_d3d8_vtx2.c's), drawn by
// wl/gxsoft; and the console's paired-single kernels give C's words (d3d8_pv3_check, suite_d3d8_pv3.c).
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

void wlt_suite_d3d8_pv3(void);
void wlt_check(const char *name, bool ok, const char *detail);

static unsigned g_check_failures;

// (tests/console's check, for suite_d3d8_pv3.c on the host: its failures counted)
void wlt_check(const char *name, bool ok, const char *detail) {
    if (!ok) {
        g_check_failures++;
        printf("  FAIL %s: %s\n", name, detail != NULL ? detail : "");
    }
}

enum { BASE = 0x10000u, ARENA = 0x100000u, W = 640, H = 480, VB = BASE + 0x1000u, IB = BASE + 0x40000u };
enum { TEX = BASE + 0x60000u, PARTICLES = 200, P_STRIDE = 8 };
enum { COLS = 24, ROWS = 18, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32 };
enum { SHINY_PROGRAM = 7, ENV_PROGRAM = 8, PARTICLE_PROGRAM = 9, FRAMES = 6 }; // (bench_vsh_programs.inc's programs in order)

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

static void open_device(const uint32_t *decl, uint32_t decl_words, unsigned prog, bool old) {
    static WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};
    uint32_t words, i;
    const uint32_t *function = program(prog, &words);

    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    (void)wl_d3d8_create(&cfg, &g_dev);
    wl_d3d8_set_pv3_old(old);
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
    wl_d3d8_set_pv3_old(false);
    g_dev = NULL;
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(g_arena);
    g_arena = NULL;
}

// one indexed draw's frame
static void shot(uint32_t indices, Shot *out) {
    static uint8_t frame[W * H * 4];

    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    wl_d3d8_draw_indexed_vertices(g_dev, 5, indices, IB);
    out->verts = fnv(wl_host_gx_direct()->vertices, sizeof wl_host_gx_direct()->vertices) ^
                 fnv(&wl_host_gx_direct()->lighting, sizeof wl_host_gx_direct()->lighting) * 31u;
    wl_d3d8_present(g_dev);
    (void)wl_d3d8_read_frame(g_dev, frame, W, H);
    out->frame = fnv(frame, sizeof frame);
}

// ---- particles (test_d3d8_planmemo.c's) ----

static void particles(unsigned var) {
    uint32_t p, c, k = 0, va = VB;

    for (p = 0; p < PARTICLES; p++) {
        uint8_t x = (uint8_t)(p * 37u % 251u), y = (uint8_t)(p * 101u % 241u), z = (uint8_t)(p * 13u % 97u);
        uint32_t frame = var == 0 ? p % 8u : p % 12u;
        uint32_t type = p / 8u % 2u;

        for (c = 0; c < 4; c++, va += P_STRIDE) {
            uint8_t *v = g_arena + (va - BASE);

            v[0] = x;
            v[1] = y;
            v[2] = z;
            v[3] = (uint8_t)(120u + p % 100u);
            v[4] = (uint8_t)(200u - p % 90u);
            v[5] = (uint8_t)(90u + p % 60u);
            wl_wr_le16(v + 6, (uint16_t)(frame * 256u + type * 16u + c));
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

// test_d3d8_keyed.c's constants, the eye turned by turn and the cell's origin (v2: no stream gives it) at ox
static void particle_constants(float turn, float ox) {
    const float q = 100.0f / 99.9f, cs = cosf(turn), sn = sinf(turn);
    const float m[4][4] = {{1.5f * cs, 1.5f * sn, 0, 1.5f * 10.0f * sn},
                           {0, 0, 2.0f, -2.0f},
                           {-sn * q, cs * q, 0, (10.0f * cs - 0.1f) * q},
                           {-sn, cs, 0, 10.0f * cs}};
    const float c27[5][4] = {{-sn, cs, 0, 0}, {0, -10, 1, 0}, {-4, 0, 0, 0}, {1.0f / 256.0f, 16, 0, 0}, {8, 8, 2, 0}};
    const float corners[6][4] = {{0, 0, -0.5f, 0}, {1, 0, 0.5f, 0}, {1, 1, 0.5f, 1}, {0, 1, -0.5f, 1},
                                 {1.2f, -0.05f, 2.4f, 3.2f}, {1.0f, -0.03f, 1.6f, 2.0f}};
    const float origin[4] = {ox, 0, 0, 1}, plane[4] = {0.05f, -0.02f, 1.0f, 0.1f};
    float frames[16][4];
    unsigned f;

    for (f = 0; f < 16; f++) {
        frames[f][0] = (float)(f % 4u) * 0.25f;
        frames[f][1] = (float)(f / 4u) * 0.25f;
        frames[f][2] = 0.25f + 0.0625f * (float)(f % 3u);
        frames[f][3] = 0.25f;
    }
    wl_d3d8_set_vertex_shader_constant(g_dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(g_dev, 27, &c27[0][0], 5);
    wl_d3d8_set_vertex_shader_constant(g_dev, 32, &corners[0][0], 6);
    wl_d3d8_set_vertex_shader_constant(g_dev, 40, &frames[0][0], 16);
    wl_d3d8_set_vertex_data(g_dev, 2, origin);
    wl_d3d8_set_vertex_data(g_dev, 3, plane);
}

// the frames of the particles on a device of the way before (old) or not: each frame's variant, turn and origin
static void particle_frames(bool old, Shot *shots, WlD3d8DrawStats *st) {
    static const uint32_t decl[] = {0x20000000u, 0x40340000u | 0, 0x40340000u | 9, 0x40150000u | 8, 0xFFFFFFFFu};
    static const struct {
        unsigned var;
        float turn, ox;
    } f[FRAMES] = {{0, 0.0f, -4.0f}, {0, 0.1f, -4.0f}, {0, 0.2f, -3.5f}, {1, 0.2f, -3.5f}, {1, 0.3f, -3.0f},
                   {1, 0.35f, -4.0f}};
    WlD3d8Image im;
    unsigned n;

    open_device(decl, sizeof decl / sizeof decl[0], PARTICLE_PROGRAM, old);
    wl_d3d8_set_stream_source(g_dev, 0, VB, P_STRIDE);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ALPHABLENDENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_SRCBLEND, 0x302u);  // SRCALPHA
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_DESTBLEND, 0x303u); // INVSRCALPHA
    memset(&im, 0, sizeof im);
    im.key = TEX + 0x8000u;
    im.data_va = TEX;
    im.format = 0x2u << 4 | 0x06u << 8 | 1u << 16 | 4u << 20 | 4u << 24;
    wl_d3d8_set_texture(g_dev, 0, &im);
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 4);   // MODULATE
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG1, 2); // TEXTURE
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG2, 0); // DIFFUSE
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_ALPHAOP, 4);   // MODULATE
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_ALPHAARG1, 2);
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_ALPHAARG2, 0);
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_COLOROP, 1); // DISABLE
    for (n = 0; n < FRAMES; n++) {
        if (n == 0 || f[n].var != f[n - 1u].var) {
            particles(f[n].var);
        }
        particle_constants(f[n].turn, f[n].ox);
        shot(6u * PARTICLES, &shots[n]);
    }
    wl_d3d8_draw_stats(g_dev, st);
    close_device();
}

// ---- skinnear (bench_d3d8_vsh.c's skinnear) ----

// the grid: v0 FLOAT3 (x -2..2, y -1.5..1.5, z 4..8 down the rows), v1 FLOAT1 (a node's first row, 3 k), v2
// NORMPACKED3 (up), v4 and v5 NORMSHORT2; a triangle list
static void grid(void) {
    uint32_t r, c, k = 0, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1));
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

// bench_d3d8_vsh.c's constants (four nodes) with skinnear's: the eye at (ex, ey, 3) among the grid's directions, its
// w the reflection's 2; the nodes moved by `move`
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

static void shiny_frames(bool old, Shot *shots, WlD3d8DrawStats *st) {
    // v0 FLOAT3, v1 FLOAT1, v2 NORMPACKED3, v4 NORMSHORT2, v5 NORMSHORT2 from stream 0
    static const uint32_t decl[] = {0x20000000u,     0x40320000u | 0, 0x40120000u | 1, 0x40160000u | 2,
                                    0x40210000u | 4, 0x40210000u | 5, 0xFFFFFFFFu};
    static const float f[FRAMES][3] = {{0.3f, 0.2f, 0.0f},  {0.4f, 0.2f, 0.0f},   {0.4f, 0.1f, 0.02f},
                                       {0.0f, 0.0f, 0.05f}, {-0.3f, 0.3f, 0.05f}, {-0.5f, 0.4f, 0.1f}};
    WlD3d8Image im, cm;
    unsigned n, s;

    open_device(decl, sizeof decl / sizeof decl[0], SHINY_PROGRAM, old);
    grid();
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
        shiny_constants(f[n][0], f[n][1], f[n][2]);
        shot(INDICES, &shots[n]);
    }
    wl_d3d8_draw_stats(g_dev, st);
    close_device();
}

// envlit's constants (bench_d3d8_vsh.c's): c[0..21] constants()'s, the camera moved by (ex / 2, ey / 4), c[25] the
// eye at (ex, ey, ez), c[26..29] the light's and colour 1's, c[30..44] five nodes, c[45]
static void env_constants(float ex, float ey, float ez) {
    const float q = 100.0f / 99.9f;
    const float m[4][4] = {{1, 0, 0, 0.5f * ex}, {0, 1, 0, 0.25f * ey}, {0, 0, q, -q * 0.1f}, {0, 0, 1, 0}};
    const float more[6][4] = {{4, 4, 1, 1}, {0.2f, 0.2f, 0.2f, 1}, {-0.01f, 1.05f, 0, 0}, {0, 0, 0, 1},
                              {0, 0.7f, -0.7f, 0}, {0.8f, 0.8f, 0.7f, 0}};
    const float eye22[4] = {0.0f, 0.5f, -1.0f, 1.0f};
    const float c25[5][4] = {{ex, ey, ez, 1.0f}, {-0.6f, 0.2f, -0.2f, 0}, {0.2f, 0.25f, 0.3f, 0},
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
    wl_d3d8_set_vertex_shader_constant(g_dev, 25, &c25[0][0], 5);
    wl_d3d8_set_vertex_shader_constant(g_dev, 30, &nodes[0][0], 15);
    wl_d3d8_set_vertex_shader_constant(g_dev, 45, c45, 1);
}

static void env_frames(bool old, Shot *shots, WlD3d8DrawStats *st) {
    static const uint32_t decl[] = {0x20000000u,     0x40320000u | 0, 0x40120000u | 1, 0x40160000u | 2,
                                    0x40210000u | 4, 0x40210000u | 5, 0xFFFFFFFFu};
    static const float e[FRAMES][3] = {{0.0f, 0.5f, -1.0f}, {0.2f, 0.5f, -1.0f}, {0.2f, 0.3f, -2.0f},
                                       {-0.4f, 0.1f, -0.5f}, {0.6f, -0.2f, 1.0f}, {0.0f, 0.0f, -6.0f}};
    WlD3d8Image im, cm;
    unsigned n, s;

    open_device(decl, sizeof decl / sizeof decl[0], ENV_PROGRAM, old);
    grid();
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
        wl_d3d8_set_texture_stage_state(g_dev, s, WL_D3D8_TSS_COLORARG2, s == 0 ? 0u : 1u);
        wl_d3d8_set_texture_stage_state(g_dev, s, WL_D3D8_TSS_TEXCOORDINDEX, s);
    }
    for (n = 0; n < FRAMES; n++) {
        env_constants(e[n][0], e[n][1], e[n][2]);
        shot(INDICES, &shots[n]);
    }
    wl_d3d8_draw_stats(g_dev, st);
    close_device();
}

static Shot g_old[FRAMES], g_new[FRAMES];
static WlD3d8DrawStats g_st_old, g_st_new;

static enum greatest_test_res same_frames(void) {
    unsigned n;

    for (n = 0; n < FRAMES; n++) {
        ASSERT_EQ_FMT((unsigned long long)g_old[n].verts, (unsigned long long)g_new[n].verts, "%llx");
        ASSERT_EQ_FMT((unsigned long long)g_old[n].frame, (unsigned long long)g_new[n].frame, "%llx");
        ASSERT(n == 0 || g_new[n].frame != g_new[n - 1u].frame); // (each frame its own picture)
    }
    PASS();
}

TEST keyed_words_made_straight_give_gx_what_the_way_before_gave_it(void) {
    particle_frames(true, g_old, &g_st_old);
    particle_frames(false, g_new, &g_st_new);
    ASSERT_EQ(FRAMES, g_st_new.keyed_draws); // (every draw keyed: d3d8_keyed_words's)
    ASSERT_EQ(g_st_old.keyed_draws, g_st_new.keyed_draws);
    CHECK_CALL(same_frames());
    PASS();
}

TEST skin_eval_words_made_straight_give_gx_what_the_way_before_gave_it(void) {
    shiny_frames(true, g_old, &g_st_old);
    shiny_frames(false, g_new, &g_st_new);
    ASSERT_EQ_FMT((unsigned)FRAMES, (unsigned)g_st_new.skw_eval_draws, "%u"); // (colour 1 and the reflection the processor's at every draw)
    ASSERT_EQ(g_st_old.skw_eval_draws, g_st_new.skw_eval_draws);
    CHECK_CALL(same_frames());
    PASS();
}

TEST lit_words_by_kind_give_gx_what_the_way_before_gave_it(void) {
    env_frames(true, g_old, &g_st_old);
    env_frames(false, g_new, &g_st_new);
    ASSERT_EQ_FMT((unsigned)FRAMES, (unsigned)g_st_new.lit_draws, "%u"); // (colour 0 GX's lighting's at every draw)
    ASSERT_EQ(g_st_old.lit_draws, g_st_new.lit_draws);
    ASSERT(g_st_new.vsh2_sphere_xf > 0); // (T1's direction sent for GX's sphere map: the tangent's zeros)
    CHECK_CALL(same_frames());
    PASS();
}

TEST paired_kernels_give_c_words(void) {
    wlt_suite_d3d8_pv3();
    ASSERT_EQ(0u, g_check_failures);
    ASSERT_EQ(0u, d3d8_pv3_check(64));
    PASS();
}

SUITE(pv3) {
    RUN_TEST(lit_words_by_kind_give_gx_what_the_way_before_gave_it);
    RUN_TEST(paired_kernels_give_c_words);
    RUN_TEST(keyed_words_made_straight_give_gx_what_the_way_before_gave_it);
    RUN_TEST(skin_eval_words_made_straight_give_gx_what_the_way_before_gave_it);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(pv3);
    GREATEST_MAIN_END();
}
