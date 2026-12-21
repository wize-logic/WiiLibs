// SPDX-License-Identifier: MIT
// tev2 (combine.c): the TEV programs' key kept from lookup to lookup (the pixel shader's words a setter
// changed brought in, device.c's ps_dirty), and the selections a stage does not read made one value in every program.
// Draws of pixel shaders whose constants move between draws (to new values, and back), whose textures change kind,
// another shader set whole, the fixed function between them, drawn with and without (the switch d3d8tev2old): the
// pictures byte for byte the same (wl/gxsoft draws each program as the device made it, so a selection made another
// value draws what it drew), the programs found, made and repeated the same, and the TEV's bytes in the FIFO no more.
// Synthetic scenes.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "wl/base/endian.h"
#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/gx_shadow.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/platform.h"
#include "xbox/d3d8/d3d8.h"
#include "xbox/d3d8/device/d3d8_internal.h"
#include "xbox/d3d8/device/device.h"
#include "xbox/gpu/psh.h"

enum { BASE = 0x10000u, ARENA = 0x100000u, W = 640, H = 480 };
enum { DEF_TEXTURE_MODES = 54 }; // D3DPIXELSHADERDEF.PSTextureModes (XDK 3911 D3D8Types.h)
enum { VB = BASE + 0x1000u, TEX = BASE + 0x10000u };
enum { FVF = 0x004 | 0x040 | 0x080 | 0x100 }; // XYZRHW, DIFFUSE, SPECULAR, TEX1: 32 bytes
enum { QUADS = 40 };

static uint8_t *g_arena;
static uint8_t g_frame[2][W * H * 4];
static WlD3d8Device *g_dev;

static void *arena_ptr(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx;
    if (va < BASE || va - BASE > ARENA || bytes > ARENA - (va - BASE)) {
        return NULL;
    }
    return g_arena + (va - BASE);
}

static void put32(uint32_t va, uint32_t v) {
    wl_wr_le32(g_arena + (va - BASE), v);
}

static void putf(uint32_t va, float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    put32(va, u);
}

static void begin(bool old) {
    WlGxSoftConfig soft;
    WlD3d8Config cfg;

    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    wl_d3d8_set_tev2_old(old);
    (void)wl_d3d8_create(&cfg, &g_dev);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
}

static void end(void) {
    wl_d3d8_destroy(g_dev);
    g_dev = NULL;
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(g_arena);
    g_arena = NULL;
    wl_d3d8_set_tev2_old(false);
}

// a swizzled 2 x 2 A8R8G8B8 texture, every texel `argb`
static void flat_texture(uint32_t va, uint32_t argb, WlD3d8Image *im) {
    uint32_t i;

    for (i = 0; i < 4u; i++) {
        put32(va + 4u * i, argb);
    }
    memset(im, 0, sizeof *im);
    im->key = va + 0x8000u;
    im->data_va = va;
    im->format = 0x2u << 4 | 0x06u << 8 | 1u << 16 | 1u << 20 | 1u << 24;
}

// a DXT3 texture of 4 x 4 texels (one block), every texel R5G6B5 `rgb` with 4-bit alpha `a` (another kind of texture)
static void dxt3_texture(uint32_t va, uint32_t rgb, uint32_t a, WlD3d8Image *im) {
    uint32_t i;

    for (i = 0; i < 8; i++) {
        g_arena[va - BASE + i] = (uint8_t)(a | a << 4);
    }
    put32(va + 8, rgb | rgb << 16);
    put32(va + 12, 0);
    memset(im, 0, sizeof *im);
    im->key = va + 0x8000u;
    im->data_va = va;
    im->format = 0x2u << 4 | 0x0Eu << 8 | 1u << 16 | 2u << 20 | 2u << 24;
}

// step k's quad
static void quad(uint32_t k, uint32_t diffuse) {
    float x0 = 12.0f + 78.0f * (float)(k % 8u), y0 = 12.0f + 92.0f * (float)(k / 8u), x1 = x0 + 64.0f, y1 = y0 + 64.0f;
    const float v[4][4] = {{x0, y0, 0, 0}, {x1, y0, 1, 0}, {x0, y1, 0, 1}, {x1, y1, 1, 1}};
    uint32_t va = VB + k * 0x100u, i;

    for (i = 0; i < 4; i++, va += 32u) {
        putf(va, v[i][0]);
        putf(va + 4, v[i][1]);
        putf(va + 8, 0.5f * 16777215.0f);
        putf(va + 12, 1.0f);
        put32(va + 16, diffuse);
        put32(va + 20, 0xFF102030u);
        putf(va + 24, v[i][2]);
        putf(va + 28, v[i][3]);
    }
    wl_d3d8_set_fvf(g_dev, FVF);
    wl_d3d8_draw_vertices_up(g_dev, 6, 4, VB + k * 0x100u, 32);
}

// a: r0 = t0 c0 (its alpha t0's: the alpha reads no constant), r0 = r0 v0; b: r0 = t0 v0, r1 = c1 v1, r0 = r0 + r1
static void shader_a(uint32_t *def) {
    memset(def, 0, 60u * sizeof *def);
    def[WL_XBOX_PSH_COMBINER_COUNT] = 2u;
    def[WL_XBOX_PSH_RGB_INPUTS0] = 0x08010000u;
    def[WL_XBOX_PSH_RGB_INPUTS0 + 1] = 0x0C040000u;
    def[WL_XBOX_PSH_ALPHA_INPUTS0] = 0x18300000u;
    def[WL_XBOX_PSH_ALPHA_INPUTS0 + 1] = 0x1C140000u;
    def[WL_XBOX_PSH_RGB_OUTPUTS0] = def[WL_XBOX_PSH_RGB_OUTPUTS0 + 1] = 0x000000C0u;
    def[WL_XBOX_PSH_ALPHA_OUTPUTS0] = def[WL_XBOX_PSH_ALPHA_OUTPUTS0 + 1] = 0x000000C0u;
    def[WL_XBOX_PSH_CONSTANT0_0] = 0xFF8080FFu;
    def[DEF_TEXTURE_MODES] = 1u;
}
static void shader_b(uint32_t *def) {
    memset(def, 0, 60u * sizeof *def);
    def[WL_XBOX_PSH_COMBINER_COUNT] = 2u;
    def[WL_XBOX_PSH_RGB_INPUTS0] = 0x08040205u;
    def[WL_XBOX_PSH_RGB_INPUTS0 + 1] = 0x0C200D20u;
    def[WL_XBOX_PSH_ALPHA_INPUTS0] = 0x18140000u;
    def[WL_XBOX_PSH_ALPHA_INPUTS0 + 1] = 0x1C300000u;
    def[WL_XBOX_PSH_RGB_OUTPUTS0] = 0x000000CDu;
    def[WL_XBOX_PSH_RGB_OUTPUTS0 + 1] = 0x00000C00u;
    def[WL_XBOX_PSH_ALPHA_OUTPUTS0] = def[WL_XBOX_PSH_ALPHA_OUTPUTS0 + 1] = 0x000000C0u;
    def[WL_XBOX_PSH_CONSTANT1_0] = 0xFF304050u;
    def[DEF_TEXTURE_MODES] = 1u;
}

static void tss(uint32_t stage, WlD3d8Tss t, uint32_t v) {
    wl_d3d8_set_texture_stage_state(g_dev, stage, t, v);
}

static void constant(WlD3d8Rs rs, uint32_t argb) {
    wl_d3d8_set_render_state(g_dev, rs, argb);
}

// The run: two shaders whose constants move (to values seen before too), textures of two kinds, the fixed function
static void run(void) {
    static const uint32_t c0[5] = {0xFFFF8040u, 0xFF40FF80u, 0xFF8040FFu, 0xFFFF8040u, 0xFF202020u};
    WlD3d8Image red, green, dxt;
    uint32_t a[60], b[60], k = 0, i;
    const uint32_t white = 0xFFFFFFFFu;

    flat_texture(TEX, 0xFFFF0000u, &red);
    flat_texture(TEX + 0x100u, 0xFF80FF80u, &green);
    dxt3_texture(TEX + 0x400u, 0x001Fu, 0x8u, &dxt);
    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    tss(0, WL_D3D8_TSS_ALPHAOP, D3D8_TOP_SELECTARG1);
    tss(0, WL_D3D8_TSS_ALPHAARG1, D3D8_TA_TEXTURE);
    tss(1, WL_D3D8_TSS_COLOROP, D3D8_TOP_DISABLE);
    tss(1, WL_D3D8_TSS_ALPHAOP, D3D8_TOP_DISABLE);
    wl_d3d8_set_texture(g_dev, 0, &red);
    shader_a(a);
    shader_b(b);
    wl_d3d8_set_pixel_shader(g_dev, a, 60);
    quad(k++, white);
    for (i = 0; i < 10u; i++) {
        constant(WL_D3D8_RS_PSCONSTANT0_0, c0[i % 5u]); // (a word changed: to a new value, or one seen before)
        quad(k++, i & 1u ? white : 0xFF808080u);
    }
    constant(WL_D3D8_RS_PSCONSTANT0_0, c0[1]); // (changed and changed back before the draw)
    constant(WL_D3D8_RS_PSCONSTANT0_0, c0[4]);
    quad(k++, white);
    wl_d3d8_set_texture(g_dev, 0, &dxt); // (the textures' kinds: the key's head)
    quad(k++, white);
    constant(WL_D3D8_RS_PSCONSTANT0_0, c0[2]);
    quad(k++, white);
    wl_d3d8_set_texture(g_dev, 0, &green);
    quad(k++, white);
    // ---- another shader set whole, its constant moved, then the first again
    for (i = 0; i < 6u; i++) {
        wl_d3d8_set_pixel_shader(g_dev, i & 1u ? a : b, 60);
        constant(WL_D3D8_RS_PSCONSTANT1_0, 0xFF000000u | 0x00203040u * (i + 1u));
        quad(k++, 0xFFC0C0C0u);
    }
    // ---- the fixed function between, then a pixel shader again (its key made whole)
    wl_d3d8_set_pixel_shader(g_dev, NULL, 0);
    tss(0, WL_D3D8_TSS_COLOROP, D3D8_TOP_MODULATE);
    tss(0, WL_D3D8_TSS_COLORARG1, D3D8_TA_TEXTURE);
    tss(0, WL_D3D8_TSS_COLORARG2, D3D8_TA_DIFFUSE);
    quad(k++, 0xFF808080u);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_TEXTUREFACTOR, 0xFF00FF00u);
    tss(0, WL_D3D8_TSS_COLORARG2, D3D8_TA_TFACTOR);
    quad(k++, white);
    constant(WL_D3D8_RS_PSCONSTANT0_0, c0[0]); // (a pixel shader's word set while the fixed function draws)
    wl_d3d8_set_pixel_shader(g_dev, a, 60);
    quad(k++, white);
    constant(WL_D3D8_RS_PSCONSTANT0_0, c0[3]);
    quad(k++, white);
    for (i = 0; k < QUADS; i++) {
        constant(WL_D3D8_RS_PSCONSTANT0_0, c0[(i * 3u) % 5u]);
        wl_d3d8_set_texture(g_dev, 0, i % 3u == 0 ? &dxt : &red);
        quad(k++, white);
    }
}

TEST the_kept_key_finds_and_draws_what_the_whole_key_does(void) {
    WlD3d8DrawStats on, off;
    uint64_t fifo_on[WL_GX_FIFO_KINDS], fifo_off[WL_GX_FIFO_KINDS], at[WL_GX_FIFO_KINDS];

    wl_gx_shadow_fifo_counts(at); // (the counts are since the start: each run's own taken)
    begin(true);
    run();
    wl_d3d8_present(g_dev);
    ASSERT_EQ(WL_OK, wl_d3d8_read_frame(g_dev, g_frame[0], W, H));
    wl_d3d8_draw_stats(g_dev, &off);
    wl_gx_shadow_fifo_counts(fifo_off);
    fifo_off[WL_GX_FIFO_TEV] -= at[WL_GX_FIFO_TEV];
    at[WL_GX_FIFO_TEV] += fifo_off[WL_GX_FIFO_TEV];
    end();
    begin(false);
    run();
    wl_d3d8_present(g_dev);
    ASSERT_EQ(WL_OK, wl_d3d8_read_frame(g_dev, g_frame[1], W, H));
    wl_d3d8_draw_stats(g_dev, &on);
    wl_gx_shadow_fifo_counts(fifo_on);
    fifo_on[WL_GX_FIFO_TEV] -= at[WL_GX_FIFO_TEV];
    end();
    fprintf(stderr, "programs found %u, made %u, repeated %u (as before %u, %u, %u); TEV bytes %lu (as before %lu)\n",
            (unsigned)on.state_found, (unsigned)on.state_made, (unsigned)on.state_repeated, (unsigned)off.state_found,
            (unsigned)off.state_made, (unsigned)off.state_repeated, (unsigned long)fifo_on[WL_GX_FIFO_TEV],
            (unsigned long)fifo_off[WL_GX_FIFO_TEV]);
    ASSERT_MEM_EQ(g_frame[0], g_frame[1], sizeof g_frame[0]);
    ASSERT_EQ(off.state_found, on.state_found);
    ASSERT_EQ(off.state_made, on.state_made);
    ASSERT_EQ(off.state_repeated, on.state_repeated);
    ASSERT_EQ(off.ps_draws, on.ps_draws);
    ASSERT(on.state_found > 20u); // (the run's lookups found kept programs: the kept key's path taken)
    ASSERT(fifo_on[WL_GX_FIFO_TEV] <= fifo_off[WL_GX_FIFO_TEV]);
    PASS();
}

// A program's selections a stage does not read: KSEL_1 and swap table 0 where no input reads them, the others as made
TEST the_selections_not_read_are_made_one_value(void) {
    WlTevProgram p;
    WlTevStage *s;

    wl_tev_program_init(&p);
    s = wl_tev_add_stage(&p); // (reads KONST in its colour half, the texel, not the rasterised colour)
    wl_tev_stage_order(s, 0, 0, WL_TEV_CH_COLOR0A0);
    s->kcsel = 0x0C;
    s->kasel = 0x1C;
    s->ras_swap = 2;
    s->tex_swap = 1;
    wl_tev_stage_color(s, WL_TEV_CC_TEXC, WL_TEV_CC_KONST, WL_TEV_CC_HALF, WL_TEV_CC_ZERO, WL_TEV_ADD, WL_TEV_BIAS_ZERO,
                       WL_TEV_SCALE_1, true, WL_TEV_PREV);
    wl_tev_stage_alpha(s, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_APREV, WL_TEV_ADD, WL_TEV_BIAS_ZERO,
                       WL_TEV_SCALE_1, true, WL_TEV_PREV);
    d3d8_tev2_canon(&p);
    ASSERT_EQ(0x0C, p.stages[0].kcsel);
    ASSERT_EQ(WL_TEV_KSEL_1, p.stages[0].kasel);
    ASSERT_EQ(0, p.stages[0].ras_swap);
    ASSERT_EQ(1, p.stages[0].tex_swap);
    PASS();
}

SUITE(d3d8_tev2) {
    RUN_TEST(the_kept_key_finds_and_draws_what_the_whole_key_does);
    RUN_TEST(the_selections_not_read_are_made_one_value);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(d3d8_tev2);
    GREATEST_MAIN_END();
}
