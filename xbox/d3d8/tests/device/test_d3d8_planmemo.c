// SPDX-License-Identifier: MIT
// planmemo: the draws' plans made with less work (program.c, program_light.c, keyed.c) give GX what the
// way before gave it, to the bit (the switch d3d8planmemoold: wl_d3d8_set_planmemo_old), frame after frame on one
// device under a write watch: a keyed program's probes kept across draws while its keys' words, their count and the
// registers no stream gives move between them; a skinned program's per-vertex work (its weights' check and snap, its
// keys and slots, its normals' check) kept by the draw's source while its buffer is unchanged, made again once it is
// rewritten; the alpha slice compiled once while the light and the bones move. bench_vsh_programs.inc's particles and
// skinpoint, drawn by wl/gxsoft.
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
enum { TEX = BASE + 0x60000u, PARTICLES = 200, P_STRIDE = 8 };
enum { COLS = 24, ROWS = 18, VERTICES = COLS * ROWS, INDICES = (COLS - 1) * (ROWS - 1) * 6, STRIDE = 32 };
enum { PARTICLE_PROGRAM = 9, SKINPOINT = 12, FRAMES = 8 }; // (bench_vsh_programs.inc's programs in order)

static const uint32_t g_programs[] = {
#include "bench_vsh_programs.inc"
};

static uint8_t *g_arena;
static WlD3d8Device *g_dev;
static WlD3d8VertexShader *g_vs;
static uint32_t g_gen = 1; // (the write watch: moved by each write of the buffers)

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

static uint32_t watch(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx, (void)va, (void)bytes;
    return g_gen;
}

static bool written(void *ctx, uint32_t va, uint32_t bytes, uint32_t stamp) {
    (void)ctx, (void)va, (void)bytes;
    return stamp != g_gen;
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
    uint32_t words;
    const uint32_t *function = program(prog, &words);

    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    cfg.mem.watch = watch;
    cfg.mem.written = written;
    (void)wl_d3d8_create(&cfg, &g_dev);
    wl_d3d8_set_planmemo_old(old);
    wl_d3d8_set_skinarrays_old(true); // (every vertex planned: not the arrays' stand-ins)
    g_vs = NULL;
    (void)wl_d3d8_create_vertex_shader(g_dev, decl, decl_words, function, words, &g_vs);
    wl_d3d8_set_vertex_shader(g_dev, g_vs);
    wl_d3d8_set_viewport(g_dev, &vp);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZWRITEENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZFUNC, 0x203u); // LESSEQUAL
}

static void close_device(void) {
    wl_d3d8_set_vertex_shader(g_dev, NULL);
    wl_d3d8_delete_vertex_shader(g_dev, g_vs);
    wl_d3d8_destroy(g_dev);
    wl_d3d8_set_planmemo_old(false);
    wl_d3d8_set_skinarrays_old(false);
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

// ---- particles (test_d3d8_keyed.c's) ----

// the particles of variant `var`: each four corners of one place (v0 PBYTE3) and colour (v9 PBYTE3), v8 SHORT1 frame *
// 256 + type * 16 + corner, the frames of variant 0 p % 8 (64 keys), 1 the first half's moved (the same keys, in
// another order: each key's first vertex's words moved), 2 p % 4 (32 keys), 3 p % 12 (96 keys); a triangle list
static void particles(unsigned var) {
    uint32_t p, c, k = 0, va = VB;

    for (p = 0; p < PARTICLES; p++) {
        uint8_t x = (uint8_t)(p * 37u % 251u), y = (uint8_t)(p * 101u % 241u), z = (uint8_t)(p * 13u % 97u);
        uint32_t frame = var == 0 ? p % 8u : var == 1 ? (p < 100u ? (p + 3u) % 8u : p % 8u) : var == 2 ? p % 4u : p % 12u;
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
    g_gen++;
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
    } f[FRAMES] = {{0, 0.0f, -4.0f}, {0, 0.1f, -4.0f}, {0, 0.2f, -4.0f}, {1, 0.2f, -3.5f},
                   {1, 0.25f, -3.5f}, {1, 0.3f, -3.0f}, {2, 0.3f, -3.0f}, {3, 0.35f, -4.0f}};
    WlD3d8Image im;
    unsigned n, i;

    open_device(decl, sizeof decl / sizeof decl[0], PARTICLE_PROGRAM, old);
    wl_d3d8_set_stream_source(g_dev, 0, VB, P_STRIDE);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ALPHABLENDENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_SRCBLEND, 0x302u);  // SRCALPHA
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_DESTBLEND, 0x303u); // INVSRCALPHA
    for (i = 0; i < 256; i++) {
        wl_wr_le32(g_arena + (TEX - BASE) + i * 4u, 0xC0000000u | ((i * 0x0F1u) & 0x00FFFFu) | (i % 3u) * 0x500000u);
    }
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

// ---- skinpoint (test_d3d8_litplan.c's) ----

static uint32_t packed(float x, float y, float z) {
    int32_t a = (int32_t)lroundf(x * 1023.0f), b = (int32_t)lroundf(y * 1023.0f), c = (int32_t)lroundf(z * 511.0f);

    return ((uint32_t)a & 0x7FFu) | ((uint32_t)b & 0x7FFu) << 11 | ((uint32_t)c & 0x3FFu) << 22;
}

// the grid: each vertex its own weight (variant 0; variant 1 its complement), snapped to its larger node's by
// rigidskin, or one weight out of [0, 1] (variant 2: the draw left exact, blended)
static void grid(unsigned var) {
    uint32_t r, c, k = 0, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            float a = 2.5f * (float)c / (COLS - 1) - 1.25f, b = 1.6f * (float)r / (ROWS - 1) - 0.8f;
            float n[3] = {sinf(a) * cosf(b), sinf(b), -cosf(a) * cosf(b)};
            uint32_t node = r < ROWS / 2 ? 0u : 1u;
            float w = (float)(r * COLS + c) / (float)(VERTICES - 1);

            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1));
            putf(va + 4, -1.5f + 3.0f * (float)r / (ROWS - 1));
            putf(va + 8, 4.0f + 4.0f * (float)r / (ROWS - 1));
            putf(va + 12, (float)(3u * node));
            putf(va + 16, (float)(3u * node + 3u));
            wl_wr_le32(g_arena + (va + 20 - BASE), packed(n[0], n[1], n[2]));
            putf(va + 24, var == 1 ? 1.0f - w : var == 2 && r == 3 && c == 5 ? 1.25f : w);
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
    g_gen++;
}

// test_d3d8_litplan.c's constants (k 0, the light's colour 0.6 0.5 0.4), the light at x, the second node turned
static void skin_constants(float light_x, float turn) {
    const float q = 100.0f / 99.9f, s = 0.2f, kk = 0.98f;
    const float m[4][4] = {{kk, 0, s, 0.3f}, {0, 1, 0, 0}, {-s * q, 0, kk * q, 0.4f * q}, {-s, 0, kk, 0.5f}};
    const float c5[4] = {0.1f, 0.08f, 0.05f, 1.0f}, c7[4] = {0, 0, 0, 1};
    const float c8[2][4] = {{0.3f, -0.5f, 0.8f, 0}, {0.3f, 0.25f, 0.2f, 0}};
    const float c11[4] = {0.2f, 0.1f, 0.0f, 0.5f}, c17[4] = {light_x, -0.2f, 5.0f, 0.0f};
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
        float t = 0.1f * (float)n + (n == 1 ? turn : 0.0f);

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

static void skin_frames(bool old, Shot *shots, WlD3d8DrawStats *st) {
    static const uint32_t decl[] = {0x20000000u,     0x40320000u | 0, 0x40220000u | 1, 0x40160000u | 2,
                                    0x40120000u | 3, 0x40210000u | 4, 0xFFFFFFFFu};
    static const struct {
        unsigned var;
        float light_x, turn;
    } f[FRAMES] = {{0, 0.5f, 0.0f}, {0, -1.5f, 0.0f}, {0, -1.5f, 0.3f}, {1, 0.5f, 0.3f},
                   {1, -1.0f, 0.1f}, {1, -0.5f, 0.1f}, {2, 0.5f, 0.1f}, {2, 0.5f, 0.2f}};
    unsigned n;

    open_device(decl, sizeof decl / sizeof decl[0], SKINPOINT, old);
    wl_d3d8_set_stream_source(g_dev, 0, VB, STRIDE);
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG1, 0); // DIFFUSE
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_ALPHAOP, 2);   // SELECTARG1
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_ALPHAARG1, 0); // DIFFUSE
    for (n = 0; n < FRAMES; n++) {
        if (n == 0 || f[n].var != f[n - 1u].var) {
            grid(f[n].var);
        }
        skin_constants(f[n].light_x, f[n].turn);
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

TEST keyed_probes_kept_across_draws_give_gx_what_the_way_before_gave_it(void) {
    particle_frames(true, g_old, &g_st_old);
    particle_frames(false, g_new, &g_st_new);
    ASSERT_EQ((uint32_t)FRAMES, g_st_new.keyed_draws);
    ASSERT_EQ(g_st_old.keyed_draws, g_st_new.keyed_draws);
    ASSERT_EQ(g_st_old.keyed_keys, g_st_new.keyed_keys);
    ASSERT_EQ(0u, g_st_old.pm_kept_draws);
    ASSERT_EQ(2u, g_st_new.pm_kept_draws); // (variants 0's and 1's third frames: seen, kept, then found)
    CHECK_CALL(same_frames());
    PASS();
}

TEST skinned_work_kept_by_its_source_gives_gx_what_the_way_before_gave_it(void) {
    skin_frames(true, g_old, &g_st_old);
    skin_frames(false, g_new, &g_st_new);
    ASSERT_EQ(g_st_old.skin_draws, g_st_new.skin_draws);
    ASSERT_EQ(g_st_old.lit_draws, g_st_new.lit_draws);
    ASSERT_EQ(g_st_old.lp_slice_draws, g_st_new.lp_slice_draws);
    ASSERT_EQ(g_st_old.rs_draws, g_st_new.rs_draws);
    ASSERT_EQ(g_st_old.rs_moved, g_st_new.rs_moved);
    ASSERT_EQ(g_st_old.rs_refused, g_st_new.rs_refused);
    ASSERT_EQ(2u, g_st_new.rs_refused); // (variant 2: a weight out of range)
    ASSERT_EQ(0u, g_st_old.pm_kept_draws);
    ASSERT_EQ(2u, g_st_new.pm_kept_draws); // (variants 0's and 1's third frames)
    ASSERT(g_st_new.lp_slice_draws >= 4u);
    CHECK_CALL(same_frames());
    PASS();
}

SUITE(planmemo) {
    RUN_TEST(keyed_probes_kept_across_draws_give_gx_what_the_way_before_gave_it);
    RUN_TEST(skinned_work_kept_by_its_source_gives_gx_what_the_way_before_gave_it);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(planmemo);
    GREATEST_MAIN_END();
}
