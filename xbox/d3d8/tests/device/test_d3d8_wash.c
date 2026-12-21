// SPDX-License-Identifier: MIT
// The device's pixel shaders as xbox/gpu's translation path gives them to psh.h (Halo's a10 drawn
// as the translation path draws it): signed sums made unsigned first (psh_bias.h), a bumped reflection's lookups
// made per vertex, the texture stages' projection. Synthetic scenes and states, drawn by wl/gxsoft.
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
#include "xbox/gpu/psh.h"

enum { BASE = 0x10000u, ARENA = 0x100000u, W = 640, H = 480 };
enum { DEF_TEXTURE_MODES = 54 }; // D3DPIXELSHADERDEF.PSTextureModes (XDK 3911 D3D8Types.h)
enum { VB = BASE + 0x1000u, TEX = BASE + 0x10000u, CUBE = BASE + 0x20000u, CUBE2 = BASE + 0x30000u };

static uint8_t *g_arena;
static uint8_t g_frame[W * H * 4];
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

static void begin(void) {
    WlGxSoftConfig soft;
    WlD3d8Config cfg;

    g_arena = calloc(1, ARENA);
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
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
}

// a swizzled A8R8G8B8 texture of 2 x 2 texels, all `argb`
static void flat_texture(uint32_t va, uint32_t argb, WlD3d8Image *im) {
    unsigned i;

    for (i = 0; i < 4; i++) {
        put32(va + 4u * i, argb);
    }
    memset(im, 0, sizeof *im);
    im->key = va + 0x8000u;
    im->data_va = va;
    im->format = 0x2u << 4 | 0x06u << 8 | 1u << 16 | 1u << 20 | 1u << 24;
}

// a swizzled A8R8G8B8 cube map of 8 x 8 faces, all `argb`
static void cube_texture(uint32_t va, uint32_t argb, WlD3d8Image *im) {
    uint32_t i;

    for (i = 0; i < 6u * 64u; i++) {
        put32(va + i * 4u, argb);
    }
    memset(im, 0, sizeof *im);
    im->key = va + 0x8000u;
    im->data_va = va;
    im->format = 4u | 0x2u << 4 | 0x06u << 8 | 1u << 16 | 3u << 20 | 3u << 24;
}

// Halo's blur of the screen (xbox/tests/gpu/test_xbox_psh_bias.c's): ((t0 - 1/2) + (t1 - 1/2)) / 2, the same of t2
// and t3, their mean, plus 1/2 through half biases GX's clamped registers lose (a flat grey without psh_bias.h)
TEST signed_sums_made_unsigned_first(void) {
    WlD3d8Image im;
    WlD3d8DrawStats st;
    uint32_t def[60], s;
    const uint8_t *p;

    begin();
    flat_texture(TEX, 0xFF303030u, &im);
    for (s = 0; s < 4; s++) {
        wl_d3d8_set_texture(g_dev, s, &im);
    }
    memset(def, 0, sizeof def);
    def[WL_XBOX_PSH_COMBINER_COUNT] = 0x00011004u;
    def[WL_XBOX_PSH_RGB_INPUTS0 + 0] = 0x88208920u;
    def[WL_XBOX_PSH_RGB_INPUTS0 + 1] = 0x8a208b20u;
    def[WL_XBOX_PSH_RGB_INPUTS0 + 2] = 0xcc20cd20u;
    def[WL_XBOX_PSH_RGB_INPUTS0 + 3] = 0xcc20a020u;
    def[WL_XBOX_PSH_RGB_OUTPUTS0 + 0] = 0x00030c00u;
    def[WL_XBOX_PSH_RGB_OUTPUTS0 + 1] = 0x00030d00u;
    def[WL_XBOX_PSH_RGB_OUTPUTS0 + 2] = 0x00030c00u;
    def[WL_XBOX_PSH_RGB_OUTPUTS0 + 3] = 0x00000c00u;
    def[WL_XBOX_PSH_FINAL_INPUTS_ABCD] = 0x0000000cu;
    def[DEF_TEXTURE_MODES] = 0x01u | 0x01u << 5 | 0x01u << 10 | 0x01u << 15;
    wl_d3d8_set_pixel_shader(g_dev, def, 60);
    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    {
        static const float uv[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
        static const float xy[4][2] = {{100, 100}, {200, 100}, {100, 200}, {200, 200}};
        uint32_t va = VB, k;

        for (k = 0; k < 4; k++, va += 28u) {
            putf(va, xy[k][0]);
            putf(va + 4, xy[k][1]);
            putf(va + 8, 0.5f * 16777215.0f);
            putf(va + 12, 1.0f);
            put32(va + 16, 0xFFFFFFFFu);
            putf(va + 20, uv[k][0]);
            putf(va + 24, uv[k][1]);
        }
        wl_d3d8_set_fvf(g_dev, 0x004 | 0x040 | 0x100);
        wl_d3d8_draw_vertices_up(g_dev, 6, 4, VB, 28);
    }
    wl_d3d8_present(g_dev);
    ASSERT_EQ(WL_OK, wl_d3d8_read_frame(g_dev, g_frame, W, H));
    wl_d3d8_draw_stats(g_dev, &st);
    ASSERT_EQ(1u, st.ps_unbiased);
    // the mean of four equal taps: the texel itself
    p = g_frame + ((size_t)150 * W + 150) * 4u;
    ASSERT_IN_RANGE(0x30, p[0], 3);
    ASSERT_IN_RANGE(0x30, p[1], 3);
    ASSERT_IN_RANGE(0x30, p[2], 3);
    end();
    PASS();
}

// texture modes 01 11 0B 0C (Halo's environment specular): stage 3's cube map read at R's sphere-map coordinate
// (D3D8_DEP_REFLECT), not as 0; and R the eye's reflection about the flat normal's N
TEST a_bumped_reflection_made_per_vertex(void) {
    WlD3d8Image flat, cube, cube2;
    D3d8Combine comb;
    WlD3d8DrawStats st;
    uint32_t def[60];
    const float rows[4][4] = {{0, 0, 0, 0}, {0, 0, 0, 0.25f}, {0, 0, 0, -0.5f}, {0, 0, 2.0f, 0.75f}};
    float n[3], r[3];

    begin();
    flat_texture(TEX, 0xFF8080FFu, &flat);
    cube_texture(CUBE, 0xFF808080u, &cube);
    cube_texture(CUBE2, 0xFFFF0000u, &cube2);
    wl_d3d8_set_texture(g_dev, 0, &flat);
    wl_d3d8_set_texture(g_dev, 2, &cube);
    wl_d3d8_set_texture(g_dev, 3, &cube2);
    memset(def, 0, sizeof def);
    // one combiner, r0 = t3 times 1; the final combiner's D r0
    def[WL_XBOX_PSH_COMBINER_COUNT] = 0x00000001u;
    def[WL_XBOX_PSH_RGB_INPUTS0] = 0x0b200000u;
    def[WL_XBOX_PSH_RGB_OUTPUTS0] = 0x000000c0u;
    def[WL_XBOX_PSH_FINAL_INPUTS_ABCD] = 0x0000000cu;
    def[WL_XBOX_PSH_FINAL_INPUTS_EFG] = 0x00001c00u;
    def[DEF_TEXTURE_MODES] = 0x01u | 0x11u << 5 | 0x0Bu << 10 | 0x0Cu << 15;
    wl_d3d8_set_pixel_shader(g_dev, def, 60);
    ASSERT(d3d8_combine(g_dev, false, &comb));
    ASSERT((comb.dependent & D3D8_DEP_REFLECT) != 0);
    ASSERT((comb.texcoords & 8u) != 0);
    wl_d3d8_draw_stats(g_dev, &st);
    ASSERT_EQ(1u, st.ps_dependent);
    // N = the rows' z (0, 0, 2), E their w (0.25, -0.5, 0.75): R = 2 N (N.E) / (N.N) - E = (-0.25, 0.5, 0.75)
    d3d8_dependent_vectors(rows, n, r);
    ASSERT_IN_RANGE(2.0f, n[2], 1e-6f);
    ASSERT_IN_RANGE(-0.25f, r[0], 1e-6f);
    ASSERT_IN_RANGE(0.5f, r[1], 1e-6f);
    ASSERT_IN_RANGE(0.75f, r[2], 1e-6f);
    end();
    PASS();
}

// a pixel shader's PROJECT2D and PROJECT3D stages divide by q, CUBEMAP's and the others do not; without one the
// fixed function's 2D textures do
TEST the_projective_stages(void) {
    D3d8Combine comb;
    uint32_t def[60];

    begin();
    memset(&comb, 0, sizeof comb);
    memset(def, 0, sizeof def);
    def[WL_XBOX_PSH_COMBINER_COUNT] = 1u;
    def[DEF_TEXTURE_MODES] = 0x01u | 0x02u << 5 | 0x03u << 10 | 0x11u << 15;
    wl_d3d8_set_pixel_shader(g_dev, def, 60);
    ASSERT_EQ(3u, d3d8_projective_stages(g_dev, &comb));
    wl_d3d8_set_pixel_shader(g_dev, NULL, 0);
    comb.x.sphere = 2u;
    ASSERT_EQ(0xDu, d3d8_projective_stages(g_dev, &comb));
    end();
    PASS();
}

// a fixed-function stage that reads D3DTA_TEXTURE where it has no texture passes CURRENT on (the XDK's
// LazySetCombiners), its operation dropped; the switch d3d8nulltexold reads it as 1, as before
TEST a_stage_of_no_texture_passes_current_on(void) {
    WlD3d8Image flat;
    D3d8Combine comb;
    const WlTevStage *s1;

    begin();
    flat_texture(TEX, 0xFF8080FFu, &flat);
    wl_d3d8_set_texture(g_dev, 0, &flat);
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 4);   // MODULATE(TEXTURE, DIFFUSE)
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_COLOROP, 2);   // SELECTARG1(TEXTURE): no texture
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_COLORARG1, 2);
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_ALPHAOP, 2);
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_ALPHAARG1, 2);
    ASSERT(d3d8_combine(g_dev, false, &comb));
    ASSERT(comb.tev.stage_count >= 2u);
    s1 = &comb.tev.stages[1];
    ASSERT_EQ(WL_TEV_CC_CPREV, s1->color.in[0]);
    ASSERT_EQ(WL_TEV_CA_APREV, s1->alpha.in[0]);
    end();
    wl_d3d8_set_nulltex_old(true);
    begin();
    flat_texture(TEX, 0xFF8080FFu, &flat);
    wl_d3d8_set_texture(g_dev, 0, &flat);
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 4);
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_COLOROP, 2);
    wl_d3d8_set_texture_stage_state(g_dev, 1, WL_D3D8_TSS_COLORARG1, 2);
    ASSERT(d3d8_combine(g_dev, false, &comb));
    ASSERT_EQ(WL_TEV_CC_ONE, comb.tev.stages[1].color.in[0]);
    end();
    wl_d3d8_set_nulltex_old(false);
    PASS();
}

SUITE(d3d8_wash) {
    RUN_TEST(signed_sums_made_unsigned_first);
    RUN_TEST(a_bumped_reflection_made_per_vertex);
    RUN_TEST(the_projective_stages);
    RUN_TEST(a_stage_of_no_texture_passes_current_on);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(d3d8_wash);
    GREATEST_MAIN_END();
}
