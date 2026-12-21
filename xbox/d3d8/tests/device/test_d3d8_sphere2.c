// SPDX-License-Identifier: MIT
// sphere2: a program draw whose coordinates read constants too (Halo's 6c936ba4's shape, a point light:
// T1 the light's vector c[17] - v0 turned by c[21..23] into a gel's cube map, T2 that vector times -c[17].w plus
// c[18].w into a volume (its slice by the vertices' mean r), T3 the vector in the tangent frame v3, v2, v1 into a
// cube map) is drawn from the vertex buffer's arrays with those coordinates made once for the constants (program.c
// d3d8_program_cached, kept by their hash), from the frame after its constants were first seen: within a rounding of
// the way before (the sphere maps' (s, t) the processor's where GX made them from the direction), the volume's slice
// the same; two lights' passes over one buffer each keep their own words; a light whose constants move at every frame
// is never asked for; the switch d3d8sphere2old (wl_d3d8_set_sphere2_old) keeps the way before to the bit. Drawn by
// wl/gxsoft.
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
enum { TEX = BASE + 0x60000u, VOL = BASE + 0x70000u, COLS = 24, ROWS = 18, INDICES = (COLS - 1) * (ROWS - 1) * 6 };
enum { STRIDE = 56 };

// the point light (assembled by xbox/tests/gpu/vsh_programs.py's assemble)
static const uint32_t g_program[] = {
    0x00132078,
    /* dp4 r12.x, v0, c[0] */
    0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000,
    /* dp4 r12.y, v0, c[1] */
    0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000,
    /* dp4 r12.z, v0, c[2] */
    0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000,
    /* dp4 r12.w, v0, c[3] */
    0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000,
    /* add r4.xyz, c[17], -v0 */
    0x00000000, 0x006E201B, 0x0C36046C, 0x2E400000,
    /* mov r4.w, c[18].w */
    0x00000000, 0x002E40FF, 0x0C36006C, 0x01400000,
    /* mov oD0, c[5] */
    0x00000000, 0x002CA01B, 0x0C36006C, 0x0000F818,
    /* mov oT0.xy, v4 */
    0x00000000, 0x0020081B, 0x0836006C, 0x0000C848,
    /* dp3 oT1.x, r4, c[21] */
    0x00000000, 0x00AEA01B, 0x4436186C, 0x00008850,
    /* dp3 oT1.y, r4, c[22] */
    0x00000000, 0x00AEC01B, 0x4436186C, 0x00004850,
    /* dp3 oT1.z, r4, c[23] */
    0x00000000, 0x00AEE01B, 0x4436186C, 0x00002850,
    /* mad oT2.xyz, r4, -c[17].w, r4.w */
    0x00000000, 0x008E201B, 0x47FE1BFD, 0x1000E858,
    /* dp3 oT3.x, r4, v3 */
    0x00000000, 0x00A0061B, 0x4436106C, 0x00008860,
    /* dp3 oT3.y, r4, v2 */
    0x00000000, 0x00A0041B, 0x4436106C, 0x00004860,
    /* dp3 oT3.z, r4, v1 */
    0x00000000, 0x00A0021B, 0x4436106C, 0x00002860,
    /* ircc r1.x, r12.w */
    0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
    /* mul r12.xyz, r12, r1.x */
    0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
    /* mov r2, c[-37] */
    0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
    /* mad oPos.xyz, r12, c[-38], r2 */
    0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
};

static uint8_t *g_arena;
static uint8_t g_frame[W * H * 4], g_before[W * H * 4];
static WlD3d8Device *g_dev;
static WlD3d8VertexShader *g_vs;

static void *arena_ptr(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx;
    if (va < BASE || va - BASE > ARENA || bytes > ARENA - (va - BASE)) {
        return NULL;
    }
    return g_arena + (va - BASE);
}

// the test's write watch: nothing is stored once the grid is made
static uint32_t arena_watch(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx, (void)va, (void)bytes;
    return 1u;
}

static bool arena_written(void *ctx, uint32_t va, uint32_t bytes, uint32_t stamp) {
    (void)ctx, (void)va, (void)bytes;
    return stamp != 1u;
}

static void putf(uint32_t va, float f) {
    uint32_t u;

    memcpy(&u, &f, sizeof u);
    wl_wr_le32(g_arena + (va - BASE), u);
}

// the grid: v0 FLOAT3 (x -2..2, y -1.5..1.5, z 4..8 down the rows), v1 the normal, v2 the binormal, v3 the tangent
// (FLOAT3 each, a frame turning across the grid), v4 FLOAT2; a triangle list over it
static void grid(void) {
    uint32_t r, c, k = 0, va = VB;

    for (r = 0; r < ROWS; r++) {
        for (c = 0; c < COLS; c++, va += STRIDE) {
            const float a = 1.2f * (float)c / (COLS - 1) - 0.6f, b = 0.8f * (float)r / (ROWS - 1) - 0.4f;
            const float n[3] = {sinf(a) * cosf(b), sinf(b), -cosf(a) * cosf(b)};
            const float t[3] = {cosf(a), 0.0f, sinf(a)};
            const float bn[3] = {n[1] * t[2] - n[2] * t[1], n[2] * t[0] - n[0] * t[2], n[0] * t[1] - n[1] * t[0]};
            uint32_t i;

            putf(va, -2.0f + 4.0f * (float)c / (COLS - 1));
            putf(va + 4, -1.5f + 3.0f * (float)r / (ROWS - 1));
            putf(va + 8, 4.0f + 4.0f * (float)r / (ROWS - 1));
            for (i = 0; i < 3; i++) {
                putf(va + 12 + 4 * i, n[i]);
                putf(va + 24 + 4 * i, bn[i]);
                putf(va + 36 + 4 * i, t[i]);
            }
            putf(va + 48, (float)c / (COLS - 1));
            putf(va + 52, (float)r / (ROWS - 1));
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

// c[0..3] a perspective turned a little about y; c[5] colour 0; c[17] the light (x, y, z, its fall-off), c[18].w the
// volume's r at the light; c[21..23] the gel's turn
static void constants(float light_x) {
    const float q = 100.0f / 99.9f, s = 0.2f, k = 0.98f;
    const float m[4][4] = {{k, 0, s, 0.3f}, {0, 1, 0, 0}, {-s * q, 0, k * q, 0.4f * q}, {-s, 0, k, 0.5f}};
    const float c5[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    const float c17[2][4] = {{light_x, 0.4f, 5.0f, 0.12f}, {0.0f, 0.0f, 0.0f, 0.5f}};
    const float c21[3][4] = {{0.8f, 0.0f, -0.6f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.6f, 0.0f, 0.8f, 0.0f}};

    wl_d3d8_set_vertex_shader_constant(g_dev, 0, &m[0][0], 4);
    wl_d3d8_set_vertex_shader_constant(g_dev, 5, c5, 1);
    wl_d3d8_set_vertex_shader_constant(g_dev, 17, &c17[0][0], 2);
    wl_d3d8_set_vertex_shader_constant(g_dev, 21, &c21[0][0], 3);
}

// texel (x, y, z) of a w x h x d volume at its 3D Morton index (test_d3d8_device2.c's)
static uint32_t morton3(uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t h, uint32_t d) {
    uint32_t i = 0, bit = 0, sx = 1, sy = 1, sz = 1;

    while (sx < w || sy < h || sz < d) {
        if (sx < w) {
            i |= (x & 1u) << bit++;
            x >>= 1;
            sx <<= 1;
        }
        if (sy < h) {
            i |= (y & 1u) << bit++;
            y >>= 1;
            sy <<= 1;
        }
        if (sz < d) {
            i |= (z & 1u) << bit++;
            z >>= 1;
            sz <<= 1;
        }
    }
    return i;
}

// a device with the point light, the arrays' budget `kb` (0: off), the test's write watch; stage 0 colour 0, stages 1
// and 3 cube maps (one colour a face, test_d3d8_approxenv.c's), stage 2 a volume of four slices, each its colour,
// each modulating
static void begin(uint32_t kb) {
    static const uint32_t decl[] = {0x20000000u, 0x40320000u | 0, 0x40320000u | 1, 0x40320000u | 2, 0x40320000u | 3,
                                    0x40220000u | 4, 0xFFFFFFFFu};
    static const uint32_t face[6] = {0xFFFF8080u, 0xFF80FF80u, 0xFF8080FFu, 0xFFFFFF80u, 0xFF80FFFFu, 0xFFFF80FFu};
    static const uint32_t slice[4] = {0xFFFF4040u, 0xFF40FF40u, 0xFF4040FFu, 0xFFFFFFFFu};
    WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Viewport vp = {0, 0, W, H, 0.0f, 1.0f};
    WlD3d8Image im;
    uint32_t n, i, x, y, z;

    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    cfg.mem.watch = arena_watch;
    cfg.mem.written = arena_written;
    (void)wl_d3d8_create(&cfg, &g_dev);
    wl_d3d8_set_vbcache(g_dev, kb);
    g_vs = NULL;
    (void)wl_d3d8_create_vertex_shader(g_dev, decl, sizeof decl / sizeof decl[0], g_program,
                                       (uint32_t)(sizeof g_program / sizeof g_program[0]), &g_vs);
    wl_d3d8_set_vertex_shader(g_dev, g_vs);
    wl_d3d8_set_viewport(g_dev, &vp);
    wl_d3d8_set_stream_source(g_dev, 0, VB, STRIDE);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZWRITEENABLE, 1);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ZFUNC, 0x203u); // LESSEQUAL
    // (a swizzled A8R8G8B8 cube map of 8 x 8 faces)
    for (n = 0; n < 6; n++) {
        for (i = 0; i < 64; i++) {
            wl_wr_le32(g_arena + (TEX - BASE) + n * 256u + i * 4u, (face[n] & 0xFFE0E0E0u) | (i * 0x010101u & 0x1F1F1Fu));
        }
    }
    memset(&im, 0, sizeof im);
    im.key = TEX + 0x8000u;
    im.data_va = TEX;
    im.format = 4u | 0x2u << 4 | 0x06u << 8 | 1u << 16 | 3u << 20 | 3u << 24;
    wl_d3d8_set_texture(g_dev, 1, &im);
    wl_d3d8_set_texture(g_dev, 3, &im);
    // (an 8 x 4 x 4 volume, each slice its colour)
    for (z = 0; z < 4; z++) {
        for (y = 0; y < 4; y++) {
            for (x = 0; x < 8; x++) {
                wl_wr_le32(g_arena + (VOL - BASE) + morton3(x, y, z, 8, 4, 4) * 4u, slice[z]);
            }
        }
    }
    memset(&im, 0, sizeof im);
    im.key = VOL + 0x8000u;
    im.data_va = VOL;
    im.format = 0x3u << 4 | 0x06u << 8 | 1u << 16 | 3u << 20 | 2u << 24 | 2u << 28;
    wl_d3d8_set_texture(g_dev, 2, &im);
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG1, 0); // DIFFUSE
    for (n = 1; n < 4; n++) {
        wl_d3d8_set_texture_stage_state(g_dev, n, WL_D3D8_TSS_COLOROP, 4);   // MODULATE
        wl_d3d8_set_texture_stage_state(g_dev, n, WL_D3D8_TSS_COLORARG1, 2); // TEXTURE
        wl_d3d8_set_texture_stage_state(g_dev, n, WL_D3D8_TSS_COLORARG2, 1); // CURRENT
        wl_d3d8_set_texture_stage_state(g_dev, n, WL_D3D8_TSS_TEXCOORDINDEX, n);
    }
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

// a frame of the grid lit by the lights at light_x[0..lights-1] (each a pass, added) into g_frame
static void frame(const float *light_x, uint32_t lights) {
    uint32_t k;

    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    for (k = 0; k < lights; k++) {
        constants(light_x[k]);
        wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_ALPHABLENDENABLE, k > 0 ? 1u : 0u);
        wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_SRCBLEND, 2u);  // ONE
        wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_DESTBLEND, 2u); // ONE
        wl_d3d8_draw_indexed_vertices(g_dev, 5, INDICES, IB);
    }
    wl_d3d8_present(g_dev);
    (void)wl_d3d8_read_frame(g_dev, g_frame, W, H);
}

// pixels of g_frame that differ from g_before by more than tol in a channel, and those lit (not the clear's black)
static uint32_t differing(int tol, uint32_t *lit) {
    uint32_t i, n = 0, c;

    *lit = 0;
    for (i = 0; i < (uint32_t)W * H; i++) {
        for (c = 0; c < 3 && abs((int)g_frame[4 * i + c] - (int)g_before[4 * i + c]) <= tol; c++) {
        }
        n += c < 3 ? 1u : 0u;
        *lit += (g_frame[4 * i] | g_frame[4 * i + 1] | g_frame[4 * i + 2]) != 0 ? 1u : 0u;
    }
    return n;
}

// the way before's picture (the switch on) into g_before
static void before(const float *light_x, uint32_t lights) {
    wl_d3d8_set_sphere2_old(true);
    begin(256u);
    grid();
    frame(light_x, lights);
    memcpy(g_before, g_frame, sizeof g_frame);
    end();
    wl_d3d8_set_sphere2_old(false);
}

// the frame's pixels within a rounding of the way before's (a sphere map's (s, t) the processor's or GX's from the
// direction: a pixel here and there across a face's edge; the volume's slice the same, else every pixel differs)
static bool near_before(uint32_t f) {
    uint32_t lit, near = differing(2, &lit);

    if (lit < 20000u || near > lit / 200u) {
        fprintf(stderr, "frame %u: %u of %u pixels differ\n", (unsigned)f, (unsigned)near, (unsigned)lit);
        return false;
    }
    return true;
}

TEST a_point_lights_draw_is_drawn_from_arrays_once_its_constants_repeat(void) {
    static const float light[1] = {0.5f};
    WlD3d8DrawStats st;
    uint32_t f;

    before(light, 1);
    begin(256u);
    grid();
    for (f = 0; f < 5; f++) {
        frame(light, 1);
        ASSERT(near_before(f));
    }
    wl_d3d8_draw_stats(g_dev, &st);
    ASSERT_EQ(1u, st.s2_unseen); // (frame 0: its constants first seen)
    ASSERT_EQ(4u, st.s2_asked);  // (frame 1: the arrays' entry first seen, made at frame 2)
    ASSERT_EQ(1u, st.vbc_made);
    ASSERT_EQ(3u, st.s2_draws);
    ASSERT_EQ(3u * (uint32_t)(ROWS * COLS), st.s2_vertices);
    end();
    PASS();
}

TEST two_lights_passes_over_one_buffer_keep_their_own_words(void) {
    static const float lights[2] = {-1.5f, 1.5f};
    WlD3d8DrawStats st;
    uint32_t f;

    before(lights, 2);
    begin(256u);
    grid();
    for (f = 0; f < 5; f++) {
        frame(lights, 2);
        ASSERT(near_before(f));
    }
    wl_d3d8_draw_stats(g_dev, &st);
    ASSERT_EQ(2u, st.vbc_made);
    ASSERT_EQ(6u, st.s2_draws);
    end();
    PASS();
}

TEST a_light_that_moves_at_every_frame_is_never_asked_for(void) {
    static uint8_t before_frames[4][W * H * 4];
    WlD3d8DrawStats st;
    uint32_t f, lit;
    float light[4];

    for (f = 0; f < 4; f++) {
        light[f] = 0.5f + 0.05f * (float)f;
    }
    wl_d3d8_set_sphere2_old(true);
    begin(256u);
    grid();
    for (f = 0; f < 4; f++) {
        frame(&light[f], 1);
        memcpy(before_frames[f], g_frame, sizeof g_frame);
    }
    end();
    wl_d3d8_set_sphere2_old(false);
    begin(256u);
    grid();
    for (f = 0; f < 4; f++) {
        frame(&light[f], 1);
        memcpy(g_before, before_frames[f], sizeof g_before);
        ASSERT_EQ(0u, differing(0, &lit)); // (made by the processor: as before to the bit)
    }
    wl_d3d8_draw_stats(g_dev, &st);
    ASSERT_EQ(0u, st.s2_asked);
    ASSERT_EQ(4u, st.s2_unseen);
    ASSERT_EQ(0u, st.s2_draws);
    end();
    PASS();
}

TEST the_switch_keeps_such_a_draw_as_before(void) {
    static const float light[1] = {0.5f};
    WlD3d8DrawStats st;
    uint32_t lit, f;

    before(light, 1);
    wl_d3d8_set_sphere2_old(true);
    begin(256u);
    grid();
    for (f = 0; f < 4; f++) {
        frame(light, 1);
        ASSERT_EQ(0u, differing(0, &lit));
    }
    wl_d3d8_draw_stats(g_dev, &st);
    ASSERT_EQ(0u, st.s2_asked);
    ASSERT_EQ(0u, st.s2_draws);
    ASSERT_EQ(0u, st.vbc_draws);
    end();
    wl_d3d8_set_sphere2_old(false);
    PASS();
}

SUITE(d3d8_sphere2) {
    RUN_TEST(a_point_lights_draw_is_drawn_from_arrays_once_its_constants_repeat);
    RUN_TEST(two_lights_passes_over_one_buffer_keep_their_own_words);
    RUN_TEST(a_light_that_moves_at_every_frame_is_never_asked_for);
    RUN_TEST(the_switch_keeps_such_a_draw_as_before);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(d3d8_sphere2);
    GREATEST_MAIN_END();
}
