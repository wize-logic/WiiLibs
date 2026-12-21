// SPDX-License-Identifier: MIT
// The NV2A backend on GX (xbox/gpu/nv2a_gx.h) drawn by the host's software GX (wl/gxsoft): from push
// buffer to the pixels GX would show. First the console suite (xbox/tests/gpu/suite_nv2a.c, whose
// expectations are the EFB pixels Dolphin produced) run whole on the host; then the frame's clear,
// a textured quad through the combiners' TEV program, the depth test, two combiner stages with
// their constants, alpha blending, a triangle through a program that divides by w, Direct3D's
// culling of screen-space quads, a program whose final product needs every TEV register, and a
// capture replayed to the same pixels (written out for the replay tool's test). Draws from vertex
// arrays through GX's transform unit against the same draws on the processor, within a tolerance,
// and a second pass over them by a program whose colour the processor computes (the transform unit
// still doing its position) passing LEQUAL everywhere; the same draw with its arrays kept for GX to
// read by index (the vertex cache), to the bit, and again after its vertices are rewritten. The
// processor's vertices of draws of two slot sizes in one frame read by index from the ring, as when sent
// whole, to the bit (and with noringfit). A
// projective coordinate whose q varies over a quad, divided at each pixel as the NV2A divides it. A
// 4:3 picture on a 16:9 screen drawn narrow: its draws, clears and queries in its EFB columns, both
// ways of each switch (narrowmid, pillarbox).
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "nv2a_test_util.h"
#include "nv2a_frames.h"
#include "tests/platform/check.h"
#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/gx_ledger.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/host/gx_fifo_check_host.h"
#include "wl/platform/host/gx_host.h"
#include "wl/platform/platform.h"
#include "xbox/gpu/nv2a_capture.h"
#include "xbox/gpu/nv2a_clip.h"
#include "xbox/gpu/nv2a_gx.h"

void wlt_suite_nv2a(void);

static unsigned g_checks, g_failures;

void wlt_check(const char *name, bool ok, const char *detail) {
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("  FAIL %s: %s\n", name, detail != NULL ? detail : "");
    }
}

void wlt_report(const char *fmt, ...) {
    va_list ap;

    va_start(ap, fmt);
    printf("  ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

// ---- a device over the GX backend over the software GX ---------------------------------------------

static WlNv2aGx *g_gx;
static uint8_t *g_frame;
static uint32_t g_frame_w, g_frame_h;
static unsigned g_frames_seen;
static WlGxSoftDraw g_last_draw;

static void on_frame(void *user, const uint8_t *rgba, uint32_t w, uint32_t h) {
    (void)user;
    free(g_frame);
    g_frame = malloc((size_t)w * h * 4u);
    if (g_frame != NULL) {
        memcpy(g_frame, rgba, (size_t)w * h * 4u);
    }
    g_frame_w = w;
    g_frame_h = h;
    g_frames_seen++;
}

static void on_draw(void *user, const WlGxSoftDraw *d) {
    (void)user;
    g_last_draw = *d;
}

// (the next pixel_device's GX backend never uses the transform unit; on a 16:9 console setting)
static bool g_no_xf, g_no_xf_light, g_wide;
static size_t g_vertex_cache;

static WlNv2a *pixel_device(TGuest *g) {
    WlGxSoftConfig cfg;
    WlNv2aBackend backend;

    memset(&cfg, 0, sizeof cfg);
    cfg.frame = on_frame;
    cfg.draw = on_draw;
    g_frames_seen = 0;
    if (wl_gx_init() != WL_OK || wl_gxsoft_attach(&cfg) != WL_OK) {
        return NULL;
    }
    wl_host_gx_set_widescreen(g_wide);
    {
        WlNv2aGxConfig gcfg;

        memset(&gcfg, 0, sizeof gcfg);
        gcfg.no_xf = g_no_xf;
        gcfg.no_xf_light = g_no_xf_light;
        gcfg.vertices.budget = g_vertex_cache;
        g_gx = wl_nv2a_gx_create(&gcfg);
    }
    if (g_gx == NULL) {
        return NULL;
    }
    wl_nv2a_gx_backend(g_gx, &backend);
    if (t_create(g, &backend) == NULL) {
        return NULL;
    }
    wl_nv2a_gx_attach(g_gx, g->dev);
    t_setup_3d(g);
    f_frame_setup(g);
    return g->dev;
}

static void pixel_done(TGuest *g) {
    wl_nv2a_gx_destroy(g_gx);
    g_gx = NULL;
    t_destroy(g);
    wl_gxsoft_detach();
    wl_host_gx_set_widescreen(false);
    wl_gx_shutdown();
    free(g_frame);
    g_frame = NULL;
}

// an EFB pixel as 0xRRGGBBAA (the frame still open)
static uint32_t pixel(int x, int y) {
    return wl_gx_peek_rgba(x, y);
}

// a pixel of the last frame shown
static uint32_t shown(uint32_t x, uint32_t y) {
    const uint8_t *p;

    if (g_frame == NULL || x >= g_frame_w || y >= g_frame_h) {
        return 0xDEADBEEFu;
    }
    p = g_frame + ((size_t)y * g_frame_w + x) * 4u;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// the colour channels within `slack` (the EFB keeps six bits a channel with a destination alpha)
static int near_rgb(uint32_t got, uint32_t want, int slack) {
    int shift;

    for (shift = 8; shift < 32; shift += 8) {
        int d = (int)((got >> shift) & 0xFFu) - (int)((want >> shift) & 0xFFu);

        if (d > slack || d < -slack) {
            return 0;
        }
    }
    return 1;
}

static void white_texture(TGuest *g) {
    unsigned i;

    for (i = 0; i < 16; i++) {
        t_w32(g, F_TEXTURE + 4 * i, 0xFFFFFFFFu);
    }
}

// ---- tests ----------------------------------------------------------------------------------------

TEST console_suite_on_the_software_gx(void) {
    ASSERT_EQ(WL_OK, wl_gx_init());
    ASSERT_EQ(WL_OK, wl_gxsoft_attach(NULL));
    g_checks = g_failures = 0;
    wlt_suite_nv2a();
    wl_gxsoft_detach();
    wl_gx_shutdown();
    ASSERT(g_checks > 10u);
    ASSERT_EQ(0u, g_failures);
    PASS();
}

TEST textured_quad_through_the_combiners(void) {
    TGuest g;

    ASSERT(pixel_device(&g) != NULL);
    f_program(&g, 0, f_screen_program, 3);
    f_clear(&g, 0xFF204080u);
    // a white quad over (100, 100)-(200, 200): the grey texture times white
    f_quad(&g, 100, 100, 200, 200, 0.5f, 0xFFFFFFFFu);
    t_kick(&g);
    ASSERT(near_rgb(pixel(50, 50), 0x204080FFu, 4));
    ASSERT(near_rgb(pixel(150, 150), 0x808080FFu, 4));
    // the edges: pixel centres on integers in Direct3D, so the quad covers pixels 100..199
    ASSERT(near_rgb(pixel(100, 100), 0x808080FFu, 4));
    ASSERT(near_rgb(pixel(199, 199), 0x808080FFu, 4));
    ASSERT(near_rgb(pixel(200, 150), 0x204080FFu, 4));
    ASSERT(near_rgb(pixel(99, 150), 0x204080FFu, 4));
    // a colour: red times the grey
    f_quad(&g, 300, 100, 400, 200, 0.5f, 0xFF0000FFu);
    t_kick(&g);
    ASSERT(near_rgb(pixel(350, 150), 0x800000FFu, 4));
    // the frame finished: shown
    t_m1(&g, WL_NV2A_K_FLIP_INCREMENT_WRITE, 0);
    t_kick(&g);
    ASSERT_EQ(1u, g_frames_seen);
    ASSERT_EQ(640u, g_frame_w);
    ASSERT_EQ(480u, g_frame_h);
    ASSERT(near_rgb(shown(150, 150), 0x808080FFu, 4));
    ASSERT(near_rgb(shown(350, 150), 0x800000FFu, 4));
    pixel_done(&g);
    PASS();
}

TEST depth_test_keeps_the_nearer(void) {
    TGuest g;

    ASSERT(pixel_device(&g) != NULL);
    f_program(&g, 0, f_screen_program, 3);
    f_clear(&g, 0xFF000000u);
    // red at depth 0.3, then green over it at 0.7 (LEQUAL: behind, not drawn), blue at 0.1 (drawn)
    f_quad(&g, 100, 100, 200, 200, 0.3f, 0xFF0000FFu);
    f_quad(&g, 150, 150, 250, 250, 0.7f, 0xFF00FF00u);
    f_quad(&g, 180, 180, 220, 220, 0.1f, 0xFFFF0000u);
    t_kick(&g);
    ASSERT(near_rgb(pixel(160, 160), 0x800000FFu, 4));
    ASSERT(near_rgb(pixel(240, 240), 0x008000FFu, 4));
    ASSERT(near_rgb(pixel(190, 190), 0x000080FFu, 4));
    pixel_done(&g);
    PASS();
}

// The stencil's second bit (nv2a_stencil.h), as Halo's decals use it: a wall tests bit 0 clear (the layer's, nothing
// marked), a decal on it marks bit 1 under that test without writing depth, the pass over the wall at its depth
// (EQUAL) tests bits 0 and 1 clear, and a draw after it with no test passes EQUAL everywhere on the wall: the
// decal is kept off the pass alone, the depth written back after it.
static void stencil_state(TGuest *g, uint32_t func, uint32_t ref, uint32_t read_mask, uint32_t write_mask,
                          uint32_t zpass) {
    t_m1(g, WL_NV2A_K_SET_STENCIL_TEST_ENABLE, 1);
    t_m1(g, WL_NV2A_K_SET_STENCIL_FUNC, func);
    t_m1(g, WL_NV2A_K_SET_STENCIL_FUNC_REF, ref);
    t_m1(g, WL_NV2A_K_SET_STENCIL_FUNC_MASK, read_mask);
    t_m1(g, WL_NV2A_K_SET_STENCIL_MASK, write_mask);
    t_m1(g, WL_NV2A_K_SET_STENCIL_OP_FAIL, 0x1E00u);
    t_m1(g, WL_NV2A_K_SET_STENCIL_OP_ZFAIL, 0x1E00u);
    t_m1(g, WL_NV2A_K_SET_STENCIL_OP_ZPASS, zpass);
}

TEST a_decal_marked_in_the_stencil_is_kept_off_the_pass_after_it(void) {
    TGuest g;
    WlNv2aGxStats stats;

    ASSERT(pixel_device(&g) != NULL);
    white_texture(&g);
    f_program(&g, 0, f_screen_program, 3);
    f_clear(&g, 0xFF000000u);
    // the wall, red, its depth written; the decal, white, over part of it (REPLACE 2 into bit 1), no depth written
    stencil_state(&g, WL_NV2A_FUNC_EQUAL, 0, 1, 0, 0x1E00u);
    f_quad(&g, 100, 100, 300, 300, 0.5f, 0xFF0000FFu);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_MASK, 0);
    stencil_state(&g, WL_NV2A_FUNC_EQUAL, 2, 1, 2, 0x1E01u);
    f_quad(&g, 150, 150, 200, 200, 0.5f, 0xFFFFFFFFu);
    // the pass, green, at the wall's depth, kept off bit 1
    t_m1(&g, WL_NV2A_K_SET_DEPTH_FUNC, WL_NV2A_FUNC_EQUAL);
    stencil_state(&g, WL_NV2A_FUNC_EQUAL, 0, 3, 0, 0x1E00u);
    f_quad(&g, 100, 100, 300, 300, 0.5f, 0xFF00FF00u);
    t_kick(&g);
    ASSERT(near_rgb(pixel(160, 160), 0xFFFFFFFFu, 4));
    ASSERT(near_rgb(pixel(250, 250), 0x00FF00FFu, 4));
    ASSERT(near_rgb(pixel(120, 160), 0x00FF00FFu, 4));
    // a draw after it, blue at the wall's depth: the depth written back, it passes on the decal too
    t_m1(&g, WL_NV2A_K_SET_STENCIL_TEST_ENABLE, 0);
    f_quad(&g, 140, 140, 180, 180, 0.5f, 0xFFFF0000u);
    t_kick(&g);
    ASSERT(near_rgb(pixel(160, 160), 0x0000FFFFu, 4));
    ASSERT(near_rgb(pixel(145, 145), 0x0000FFFFu, 4));
    ASSERT(near_rgb(pixel(190, 190), 0xFFFFFFFFu, 4));
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(3u, stats.stencil_exact);
    ASSERT_EQ(0u, stats.stencil_ignored);
    ASSERT_EQ(1u, stats.stencil_second_marks);
    ASSERT_EQ(1u, stats.stencil_second_tests);
    ASSERT_EQ(1u, stats.stencil_depth_saves);
    ASSERT_EQ(1u, stats.stencil_depth_restores);
    pixel_done(&g);
    PASS();
}

// an occlusion query (nothing written, pixels counted) counts the pixels that pass the depth test,
// as the NV2A does: a title's lens flares and glows may be scaled by it (Halo's are)
static uint32_t query_quad(TGuest *g, float x0, float y0, float x1, float y1, float z, uint32_t offset) {
    t_m1(g, WL_NV2A_K_SET_COLOR_MASK, 0);
    t_m1(g, WL_NV2A_K_SET_DEPTH_MASK, 0);
    t_m1(g, WL_NV2A_K_CLEAR_REPORT_VALUE, WL_NV2A_REPORT_ZPASS_PIXEL_COUNT);
    t_m1(g, WL_NV2A_K_SET_ZPASS_PIXEL_COUNT_ENABLE, 1);
    f_quad(g, x0, y0, x1, y1, z, 0xFFFFFFFFu);
    t_m1(g, WL_NV2A_K_SET_ZPASS_PIXEL_COUNT_ENABLE, 0);
    t_m1(g, WL_NV2A_K_GET_REPORT, (WL_NV2A_REPORT_ZPASS_PIXEL_COUNT << 24) | offset);
    t_m1(g, WL_NV2A_K_SET_COLOR_MASK, 0x01010101u);
    t_m1(g, WL_NV2A_K_SET_DEPTH_MASK, 1);
    t_kick(g);
    return t_r32(g, offset + 8u);
}

TEST occlusion_queries_count_the_pixels_that_pass_the_depth_test(void) {
    TGuest g;
    uint32_t count;

    ASSERT(pixel_device(&g) != NULL);
    f_program(&g, 0, f_screen_program, 3);
    f_clear(&g, 0xFF000000u);
    // a wall at depth 0.3 over (100, 100)-(200, 200)
    f_quad(&g, 100, 100, 200, 200, 0.3f, 0xFF0000FFu);
    t_kick(&g);
    // behind it: none; in front: all 16 x 16; half beside it (the far depth there): half
    // (a query of more than 64 pixels is read on a grid: whole cells along the diagonal, a few pixels
    // either way)
    ASSERT_EQ(0u, query_quad(&g, 120, 120, 136, 136, 0.5f, 0x21000));
    count = query_quad(&g, 120, 120, 136, 136, 0.1f, 0x21010);
    ASSERT(count >= 240u && count <= 272u);
    count = query_quad(&g, 192, 120, 208, 136, 0.5f, 0x21020);
    ASSERT(count >= 112u && count <= 144u);
    // (a small one exactly: the 2 of its 6 columns beside the wall)
    ASSERT_EQ(12u, query_quad(&g, 196, 120, 202, 126, 0.5f, 0x21030));
    pixel_done(&g);
    PASS();
}

// one frame of a 4:3 picture whose EFB columns start at `base` and are `scale` (3/4 or 1) of the back
// buffer's: a quad, a clear of a part, an occlusion query against a wall, all at their mapped columns,
// and the frame shown in the screen's middle three quarters (with widescreen) or whole
static enum greatest_test_res narrow_frame(bool wide, uint32_t base, float scale) {
    TGuest g;
    uint32_t count;

    g_wide = wide;
    ASSERT(pixel_device(&g) != NULL);
    g_wide = false;
    f_program(&g, 0, f_screen_program, 3);
    f_clear(&g, 0xFF000000u);
    // white times the grey texture over the back buffer's (0, 0)-(64, 64): the EFB's base .. base + 64 scale
    f_quad(&g, 0, 0, 64, 64, 0.5f, 0xFFFFFFFFu);
    t_kick(&g);
    ASSERT(near_rgb(pixel((int)base + 1, 30), 0x808080FFu, 4));
    ASSERT(near_rgb(pixel((int)base + (int)(62.0f * scale), 30), 0x808080FFu, 4));
    ASSERT(near_rgb(pixel((int)base + (int)(66.0f * scale) + 1, 30), 0x000000FFu, 4));
    ASSERT(near_rgb(pixel((int)base + 30, 70), 0x000000FFu, 4));
    if (base != 0u) {
        // (left of the picture: none of its draws or clears)
        ASSERT(!near_rgb(pixel((int)base - 2, 30), 0x808080FFu, 4));
    }
    // a clear of the back buffer's columns 320..400, rows 200..250: the EFB's base + 240 scale ..
    t_m1(&g, WL_NV2A_K_SET_COLOR_CLEAR_VALUE, 0xFFFF0000u);
    t_m1(&g, WL_NV2A_K_SET_CLEAR_RECT_HORIZONTAL, 399u << 16 | 320u);
    t_m1(&g, WL_NV2A_K_SET_CLEAR_RECT_VERTICAL, 249u << 16 | 200u);
    t_m1(&g, WL_NV2A_K_CLEAR_SURFACE, WL_NV2A_CLEAR_COLOR);
    t_kick(&g);
    ASSERT(near_rgb(pixel((int)base + (int)(321.0f * scale), 220), 0xFF0000FFu, 4));
    ASSERT(near_rgb(pixel((int)base + (int)(398.0f * scale), 220), 0xFF0000FFu, 4));
    ASSERT(near_rgb(pixel((int)base + (int)(318.0f * scale), 220), 0x000000FFu, 4));
    ASSERT(near_rgb(pixel((int)base + (int)(402.0f * scale), 220), 0x000000FFu, 4));
    ASSERT(near_rgb(pixel((int)base + (int)(360.0f * scale), 260), 0x000000FFu, 4));
    // a wall at depth 0.3 over the back buffer's (100, 100)-(200, 200): a query behind it passes none
    // (its depth read at the EFB's columns of the picture, not the back buffer's own), one in front all
    f_quad(&g, 100, 100, 200, 200, 0.3f, 0xFF0000FFu);
    t_kick(&g);
    ASSERT_EQ(0u, query_quad(&g, 120, 120, 136, 136, 0.5f, 0x21000));
    count = query_quad(&g, 120, 120, 136, 136, 0.1f, 0x21010);
    ASSERT(count >= 240u && count <= 272u);
    // (a small one exactly: the 2 of its 6 columns beside the wall)
    ASSERT_EQ(12u, query_quad(&g, 196, 120, 202, 126, 0.5f, 0x21030));
    // shown: the picture in the screen's columns 80 .. 560 on 16:9, black beside it
    t_m1(&g, WL_NV2A_K_FLIP_INCREMENT_WRITE, 0);
    t_kick(&g);
    ASSERT_EQ(1u, g_frames_seen);
    ASSERT_EQ(640u, g_frame_w);
    if (wide) {
        ASSERT(near_rgb(shown(80 + 24, 30), 0x808080FFu, 4));
        ASSERT(near_rgb(shown(80 + 270, 220), 0xFF0000FFu, 4));
        ASSERT(near_rgb(shown(40, 30), 0x000000FFu, 4));
        ASSERT(near_rgb(shown(600, 220), 0x000000FFu, 4));
    } else {
        ASSERT(near_rgb(shown(30, 30), 0x808080FFu, 4));
        ASSERT(near_rgb(shown(360, 220), 0xFF0000FFu, 4));
    }
    pixel_done(&g);
    PASS();
}

// a 4:3 picture on a 16:9 console setting drawn narrow (nv2a_gx.c's view_set, clear_rect and
// query_triangle): its draws' viewport and scissor, its clears and its occlusion queries' depth reads
// in the EFB's columns 160 .. 640, the display copy 480 wide into the XFB's column 80; with the switch
// narrowmid in the columns 80 .. 560 (the display copy whole); with the switch pillarbox drawn whole
// and narrowed by a copy at the frame's end; on 4:3, whole. Each shows the same picture.
TEST a_picture_drawn_narrow_lands_in_its_columns(void) {
    WlGxBisect b = *wl_gx_bisect(), saved = b;

    CHECK_CALL(narrow_frame(true, 160u, 0.75f));
    b.narrow_mid = true;
    wl_gx_bisect_set(&b);
    CHECK_CALL(narrow_frame(true, 80u, 0.75f));
    b.narrow_mid = false;
    b.pillarbox = true;
    wl_gx_bisect_set(&b);
    CHECK_CALL(narrow_frame(true, 0u, 1.0f));
    wl_gx_bisect_set(&saved);
    CHECK_CALL(narrow_frame(false, 0u, 1.0f));
    // (the switches off again: narrow as at first)
    CHECK_CALL(narrow_frame(true, 160u, 0.75f));
    PASS();
}

// one widescreen frame of Halo's counter on its weapon: the weapon marking bit 0 over the back buffer's rows
// 100..300, every column; the world nearer (EQUAL 0); the counter, white, over (400, 180)-(440, 220), NOTEQUAL 0
// with the depth test (the world lifted first: stencil_lift's quad over the whole EFB); its EFB columns returned in
// *at (the column where its middle row turns white, -1: none)
static enum greatest_test_res counter_frame(int *at, uint32_t *lifts) {
    TGuest g;
    WlNv2aGxStats stats;
    int x;

    g_wide = true;
    ASSERT(pixel_device(&g) != NULL);
    g_wide = false;
    white_texture(&g);
    f_program(&g, 0, f_screen_program, 3);
    f_clear(&g, 0xFF000000u);
    stencil_state(&g, WL_NV2A_FUNC_ALWAYS, 1, 1, 1, 0x1E01u);
    f_quad(&g, 0, 100, 640, 300, 0.3f, 0xFF0000FFu);
    stencil_state(&g, WL_NV2A_FUNC_EQUAL, 0, 1, 0, 0x1E00u);
    f_quad(&g, 0, 0, 640, 480, 0.2f, 0xFF00FF00u);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_MASK, 0);
    stencil_state(&g, WL_NV2A_FUNC_NOTEQUAL, 0, 1, 0, 0x1E00u);
    f_quad(&g, 400, 180, 440, 220, 0.25f, 0xFFFFFFFFu);
    t_kick(&g);
    *at = -1;
    for (x = 0; x < 640 && *at < 0; x++) {
        *at = near_rgb(pixel(x, 200), 0xFFFFFFFFu, 4) ? x : -1;
    }
    wl_nv2a_gx_stats(g_gx, &stats);
    *lifts = stats.stencil_lifts;
    pixel_done(&g);
    PASS();
}

// The draw the world is lifted for keeps its own viewport: on a 16:9 setting (the picture drawn narrow, in the EFB's
// columns 160..640) the counter's back-buffer column 400 is the EFB's 160 + 400 * 3/4 = 460, not 400 (the lift's
// quad's viewport, the whole EFB: the console's counter element drawn 40-odd pixels left of its display);
// with the switch liftviewold, as before.
TEST the_draw_after_a_lift_keeps_its_viewport(void) {
    int at = -1;
    uint32_t lifts = 0;

    CHECK_CALL(counter_frame(&at, &lifts));
    ASSERT_EQ(1u, lifts);
    ASSERT(at >= 459 && at <= 461);
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_liftview/liftviewold", "", 0));
    wl_nv2a_gx_set_switches("sd:/nv2a_liftview");
    CHECK_CALL(counter_frame(&at, &lifts));
    wl_nv2a_gx_set_switches("sd:/nv2a_ring_none");
    ASSERT_EQ(1u, lifts);
    ASSERT(at >= 399 && at <= 401);
    PASS();
}

// The GX state ledger (wl/platform/gx_ledger.h, the switch gxstate) over the counter's frame: the lift's quad leaves
// nothing the counter's draw, or a draw after it, reads (the viewport and scissor given again); with the switch
// liftviewold the counter's draw reads the lift's viewport and scissor, the leaks the ledger names.
static enum greatest_test_res gxstate_counter(const char *dir, WlGxLedgerStats *st) {
    char line[640];
    int at = -1;
    uint32_t lifts = 0;

    wl_nv2a_gx_set_switches(dir);
    ASSERT(wl_gx_ledger_active);
    CHECK_CALL(counter_frame(&at, &lifts));
    wl_gx_ledger_stats(st);
    (void)wl_gx_ledger_summary(line, sizeof line);
    fprintf(stderr, "gxstate %s: %s\n", dir, line);
    wl_nv2a_gx_set_switches("sd:/nv2a_ring_none");
    ASSERT(!wl_gx_ledger_active);
    ASSERT_EQ(1u, lifts);
    PASS();
}

TEST the_lift_leaves_nothing_the_next_draw_reads(void) {
    WlGxLedgerStats st;

    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_gxstate/gxstate", "", 0));
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_gxstate_old/gxstate", "", 0));
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_gxstate_old/liftviewold", "", 0));
    CHECK_CALL(gxstate_counter("sd:/nv2a_gxstate", &st));
    ASSERT(st.primitives > 0);
    ASSERT(st.helpers[WL_GX_LEDGER_LIFT] == 1u && st.helpers[WL_GX_LEDGER_DEPTH_SAVE] == 1u);
    ASSERT_EQ(0u, st.leaks);
    CHECK_CALL(gxstate_counter("sd:/nv2a_gxstate_old", &st));
    ASSERT_EQ(2u, st.leaks_by_who[WL_GX_LEDGER_LIFT]);
    ASSERT_EQ(1u, st.leaks_by_group[WL_GX_LEDGER_VIEWPORT]);
    ASSERT_EQ(1u, st.leaks_by_group[WL_GX_LEDGER_SCISSOR]);
    PASS();
}

TEST two_combiner_stages_with_their_constants(void) {
    TGuest g;

    ASSERT(pixel_device(&g) != NULL);
    white_texture(&g);
    f_program(&g, 0, f_screen_program, 3);
    f_clear(&g, 0xFF000000u);
    // r1 = t0 * c0 + v0 * c1: white * (255, 128, 0) + grey vertex (128) * (0, 0, 128)
    f_combiner_two_stages(&g, 0xFFFF8000u, 0xFF000080u);
    f_quad(&g, 0, 0, 64, 64, 0.5f, 0xFF808080u);
    t_kick(&g);
    ASSERT(near_rgb(pixel(32, 32), 0xFF8040FFu, 4));
    pixel_done(&g);
    PASS();
}

TEST alpha_blending(void) {
    TGuest g;

    ASSERT(pixel_device(&g) != NULL);
    white_texture(&g);
    f_program(&g, 0, f_screen_program, 3);
    f_clear(&g, 0xFF000000u);
    f_quad(&g, 0, 0, 64, 64, 0.5f, 0xFF0000FFu); // red
    // half-transparent blue over it: src alpha, 1 - src alpha
    t_m1(&g, WL_NV2A_K_SET_BLEND_ENABLE, 1);
    t_m1(&g, WL_NV2A_K_SET_BLEND_FUNC_SFACTOR, WL_NV2A_BLEND_SRC_ALPHA);
    t_m1(&g, WL_NV2A_K_SET_BLEND_FUNC_DFACTOR, WL_NV2A_BLEND_ONE_MINUS_SRC_ALPHA);
    t_m1(&g, WL_NV2A_K_SET_BLEND_EQUATION, WL_NV2A_BLEND_EQ_ADD);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_TEST_ENABLE, 0);
    f_quad(&g, 0, 0, 64, 64, 0.5f, 0x80FF0000u);
    t_kick(&g);
    ASSERT(near_rgb(pixel(32, 32), 0x7F0080FFu, 4));
    pixel_done(&g);
    PASS();
}

// MAX (D3DBLENDOP_MAX: each channel the brighter of source and destination, the factors not read), which GX has
// not, in its two passes (nv2a_gx.c blend_max_draw): two quads of one draw overlapping, passed a quad at a time
// (both quads' subtractions first would leave red 0x80 - 0x40 - 0x70, clamped, + 0x40 + 0x70: 0xB0)
TEST blending_by_max_keeps_the_brighter_channel(void) {
    TGuest g;

    ASSERT(pixel_device(&g) != NULL);
    white_texture(&g);
    f_program(&g, 0, f_screen_program, 3);
    f_clear(&g, 0xFF000000u);
    f_quad(&g, 0, 0, 64, 64, 0.5f, 0xFFC02080u); // (r 0x80, g 0x20, b 0xC0)
    t_m1(&g, WL_NV2A_K_SET_BLEND_ENABLE, 1);
    t_m1(&g, WL_NV2A_K_SET_BLEND_FUNC_SFACTOR, WL_NV2A_BLEND_SRC_ALPHA);
    t_m1(&g, WL_NV2A_K_SET_BLEND_FUNC_DFACTOR, WL_NV2A_BLEND_ZERO);
    t_m1(&g, WL_NV2A_K_SET_BLEND_EQUATION, WL_NV2A_BLEND_EQ_MAX);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_TEST_ENABLE, 0);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_QUADS);
    {
        static const float quads[2][4] = {{0, 0, 64, 64}, {0, 0, 32, 64}};
        static const uint32_t colors[2] = {0x40609040u, 0x40E05070u}; // (r 0x40 g 0x90 b 0x60; r 0x70 g 0x50 b 0xE0)
        unsigned q;

        for (q = 0; q < 2; q++) {
            float depth = 0.5f * 16777215.0f;

            f_vertex(&g, quads[q][0], quads[q][1], depth, 1, 0, 0, colors[q]);
            f_vertex(&g, quads[q][2], quads[q][1], depth, 1, 1, 0, colors[q]);
            f_vertex(&g, quads[q][2], quads[q][3], depth, 1, 1, 1, colors[q]);
            f_vertex(&g, quads[q][0], quads[q][3], depth, 1, 0, 1, colors[q]);
        }
    }
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    // (within 16: each pass's write to the RGBA6 EFB is dithered, GX.pdf 11.4, and reads the last's: the overlap's
    // four writes at a place of the pattern that rounds down took red 0x80 to 0x75)
    ASSERT(near_rgb(pixel(48, 32), 0x8090C0FFu, 16));
    ASSERT(near_rgb(pixel(16, 32), 0x8090E0FFu, 16));
    pixel_done(&g);
    PASS();
}

TEST perspective_triangle(void) {
    TGuest g;

    ASSERT(pixel_device(&g) != NULL);
    white_texture(&g);
    f_perspective(&g);
    f_clear(&g, 0xFF000000u);
    // a triangle at w 2..4 around the screen's middle: (0,0,2) the middle, (1,1,4) at (400,180),
    // (-1,1,4) at (240,180)
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(&g, 0, 0, 2, 1, 0, 0, 0xFF00FF00u);
    f_vertex(&g, 1, 1, 4, 1, 1, 0, 0xFF00FF00u);
    f_vertex(&g, -1, 1, 4, 1, 0, 1, 0xFF00FF00u);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT(near_rgb(pixel(320, 200), 0x00FF00FFu, 4));
    ASSERT(near_rgb(pixel(320, 260), 0x000000FFu, 0));
    ASSERT(near_rgb(pixel(420, 200), 0x000000FFu, 0));
    pixel_done(&g);
    PASS();
}

// Direct3D's default culling (D3DCULL_CCW: front faces CW, the back culled) keeps what is wound
// clockwise on the screen: a title's screen-space quads (its logo, its menu) are, and were culled
// when the NV2A's CW was taken as OpenGL's y-up sense.
TEST direct3d_culling_keeps_quads_wound_clockwise_on_the_screen(void) {
    TGuest g;

    ASSERT(pixel_device(&g) != NULL);
    white_texture(&g);
    f_program(&g, 0, f_screen_program, 3);
    f_clear(&g, 0xFF000000u);
    t_m1(&g, WL_NV2A_K_SET_CULL_FACE_ENABLE, 1);
    t_m1(&g, WL_NV2A_K_SET_CULL_FACE, WL_NV2A_CULL_BACK);
    t_m1(&g, WL_NV2A_K_SET_FRONT_FACE, WL_NV2A_FRONT_CW);
    // clockwise on the screen (top left, top right, bottom right, bottom left): drawn
    f_quad(&g, 100, 100, 200, 200, 0.5f, 0xFFFFFFFFu);
    // counter-clockwise: culled
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_QUADS);
    f_vertex(&g, 300, 100, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 300, 200, 0, 1, 0, 1, 0xFFFFFFFFu);
    f_vertex(&g, 400, 200, 0, 1, 1, 1, 0xFFFFFFFFu);
    f_vertex(&g, 400, 100, 0, 1, 1, 0, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT(near_rgb(pixel(150, 150), 0xFFFFFFFFu, 4));
    ASSERT(near_rgb(pixel(350, 150), 0x000000FFu, 0));
    // culling the front instead: the other way round
    f_clear(&g, 0xFF000000u);
    t_m1(&g, WL_NV2A_K_SET_CULL_FACE, WL_NV2A_CULL_FRONT);
    f_quad(&g, 100, 100, 200, 200, 0.5f, 0xFFFFFFFFu);
    t_kick(&g);
    ASSERT(near_rgb(pixel(150, 150), 0x000000FFu, 0));
    pixel_done(&g);
    PASS();
}

// mov oPos, v0; mov oD0, v3; mov oD1, v4; mov oT0, v9 (the end)
static const uint32_t f_two_colours_program[][4] = {
    {0x00000000, 0x0020001B, 0x0836006C, 0x0000F800},
    {0x00000000, 0x0020061B, 0x0836006C, 0x0000F818},
    {0x00000000, 0x0020081B, 0x0836006C, 0x0000F820},
    {0x00000000, 0x0020121B, 0x0836006C, 0x0000F849},
};

// A glow's program, whose final product E*F finds every TEV register holding a live value
// (xbox/tests/gpu/test_xbox_psh.c's a_final_product_with_every_register_held): drawn by its own TEV
// program, not texture 0 times the colour.
TEST a_final_product_with_every_register_held_is_drawn(void) {
    TGuest g;
    WlNv2aGxStats stats;
    unsigned i;

    ASSERT(pixel_device(&g) != NULL);
    // t0 grey (128): r0 = t0^2, r1 = t0^4, E*F = t0^6 (about 4/255)
    for (i = 0; i < 16; i++) {
        t_w32(&g, F_TEXTURE + 4 * i, 0xFF808080u);
    }
    f_program(&g, 0, f_two_colours_program, 4);
    f_clear(&g, 0xFF000000u);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_COLOR_ICW, 0x08080000u);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_COLOR_OCW, 0x000000C0u);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_COLOR_ICW + 4, 0x0C0C0000u);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_COLOR_OCW + 4, 0x000000D0u);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_COLOR_ICW + 8, 0x04082415u);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_COLOR_OCW + 8, 0x00000045u);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_ALPHA_ICW, 0);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_ALPHA_OCW, 0);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_SPECULAR_FOG_CW0, 0x050F0004u);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_SPECULAR_FOG_CW1, 0x0C0D1400u);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_CONTROL, 3);
    // diffuse (64, 128, 255) alpha 255, specular alpha 255 (its colour unread)
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_QUADS);
    for (i = 0; i < 4; i++) {
        float x = (i == 1 || i == 2) ? 64.0f : 0.0f, y = i >= 2 ? 64.0f : 0.0f;

        t_m1(&g, WL_NV2A_K_SET_VERTEX_DATA4UB + 4 * 4, 0xFF000000u);
        f_vertex(&g, x, y, 0.5f * 16777215.0f, 1, x / 64.0f, y / 64.0f, 0xFFFF8040u);
    }
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(0u, stats.programs_unusable);
    // v0 t0 + (1 - v0) v1.a t0^6: (32 + 191 * 4/255, 64 + 127 * 4/255, 128 + 0): about (35, 66, 128)
    ASSERT(near_rgb(pixel(32, 32), 0x234280FFu, 6));
    pixel_done(&g);
    PASS();
}

// A second pass over part of the same geometry (some of the base pass's triangles, the same
// vertices) with the depth test LEQUAL and no depth write, a shadow or a light blended over a base
// pass: on the NV2A its depths equal the base pass's, so it passes everywhere it covers; on GX it
// must too, in every frame. The perspective projection's depth a + b / w was fitted from each
// draw's own vertices, so the two passes' fits differed in their rounding and the second failed
// the test over some or all of the first (a model, Halo's ring, flickered between shadowed and bright).
TEST a_second_pass_over_the_same_geometry_passes_lequal(void) {
    TGuest g;
    unsigned i, pass;
    // (x, y, z) of two triangles reaching far into the distance, w from 1.37 to 61.9: the base
    // pass draws both, the second pass the second
    static const float corners[6][3] = {{-1.73f, -0.61f, 1.37f}, {37.1f, -9.3f, 61.9f}, {-29.3f, 21.7f, 43.3f},
                                        {-29.3f, 21.7f, 43.3f},  {37.1f, -9.3f, 61.9f}, {13.7f, 29.1f, 7.31f}};

    ASSERT(pixel_device(&g) != NULL);
    white_texture(&g);
    // the clip program's transform with Direct3D's depth: z' = A z + B, w = z (near 0.1, far 1000)
    f_perspective(&g);
    f_constant(&g, 98, 0, 0, 1000.0f / 999.9f, -100.0f / 999.9f);
    f_clear(&g, 0xFF000000u);
    for (pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            // blue added over the red where the depth is not greater
            t_m1(&g, WL_NV2A_K_SET_DEPTH_MASK, 0);
            t_m1(&g, WL_NV2A_K_SET_BLEND_ENABLE, 1);
            t_m1(&g, WL_NV2A_K_SET_BLEND_FUNC_SFACTOR, WL_NV2A_BLEND_ONE);
            t_m1(&g, WL_NV2A_K_SET_BLEND_FUNC_DFACTOR, WL_NV2A_BLEND_ONE);
            t_m1(&g, WL_NV2A_K_SET_BLEND_EQUATION, WL_NV2A_BLEND_EQ_ADD);
        }
        t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
        for (i = pass ? 3u : 0u; i < 6u; i++) {
            f_vertex(&g, corners[i][0], corners[i][1], corners[i][2], 1, 0, 0, pass ? 0xFFFF0000u : 0xFF0000FFu);
        }
        t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
        t_kick(&g);
    }
    ASSERT(g_last_draw.pixels > 1000u);
    ASSERT_EQ(0u, g_last_draw.z_failed);
    ASSERT_EQ(g_last_draw.pixels, g_last_draw.written);
    pixel_done(&g);
    PASS();
}

// The same second pass with draws of six other projections between it and its base pass (the
// sky's, a view model's, another camera's: their depth ranges unlike the base pass's), and drawn
// by another program that computes the same position. A fit kept by recency (four of them) had
// let the base pass's go by then, and the second pass's own fit, from other vertices, differed in
// its rounding; the fit is now kept by the transform it was made for, which the second pass shares.
TEST a_second_pass_after_other_projections_passes_lequal(void) {
    TGuest g;
    unsigned i, other;
    static const float corners[6][3] = {{-1.73f, -0.61f, 1.37f}, {37.1f, -9.3f, 61.9f}, {-29.3f, 21.7f, 43.3f},
                                        {-29.3f, 21.7f, 43.3f},  {37.1f, -9.3f, 61.9f}, {13.7f, 29.1f, 7.31f}};
    // the clip program again with its instructions in another order: the same position
    static const uint32_t clip_again[][4] = {
        {0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000}, // dp4 r12.w, v0, c[3]
        {0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000}, // dp4 r12.z, v0, c[2]
        {0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000}, // dp4 r12.x, v0, c[0]
        {0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000}, // dp4 r12.y, v0, c[1]
        {0x00000000, 0x0600001B, 0x003603FF, 0x10180000}, // ircc r1.x, r12.w
        {0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000}, // mul r12.xyz, r12, r1.x
        {0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000}, // mov r2, c[-37]
        {0x00000000, 0x0087401B, 0xC436186C, 0x9000E800}, // mad oPos.xyz, r12, c[-38], r2
        {0x00000000, 0x0020061B, 0x0836006C, 0x0000F818}, // mov oD0, v3
        {0x00000000, 0x0020121B, 0x0836006C, 0x0000F849}, // mov oT0, v9
    };

    ASSERT(pixel_device(&g) != NULL);
    white_texture(&g);
    f_perspective(&g);
    f_constant(&g, 98, 0, 0, 1000.0f / 999.9f, -100.0f / 999.9f);
    f_clear(&g, 0xFF000000u);
    // the base pass: both triangles, writing depth
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    for (i = 0; i < 6u; i++) {
        f_vertex(&g, corners[i][0], corners[i][1], corners[i][2], 1, 0, 0, 0xFF0000FFu);
    }
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    // six other projections (near 0.2 .. 0.7, far 300 .. 800), a small triangle each at the left,
    // their depth not written
    t_m1(&g, WL_NV2A_K_SET_DEPTH_MASK, 0);
    for (other = 0; other < 6u; other++) {
        float near = 0.2f + 0.1f * (float)other, far = 300.0f + 100.0f * (float)other;

        f_constant(&g, 98, 0, 0, far / (far - near), -near * far / (far - near));
        t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
        f_vertex(&g, -3.0f, -1.0f, 2.0f + (float)other, 1, 0, 0, 0xFF00FF00u);
        f_vertex(&g, -2.0f, 1.0f, 30.0f, 1, 0, 0, 0xFF00FF00u);
        f_vertex(&g, -3.0f, 1.0f, 9.0f, 1, 0, 0, 0xFF00FF00u);
        t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    }
    // the second pass: the base pass's projection again, the other program, blue added where the
    // depth is not greater
    f_constant(&g, 98, 0, 0, 1000.0f / 999.9f, -100.0f / 999.9f);
    f_program(&g, 40, clip_again, 10);
    t_m1(&g, WL_NV2A_K_SET_BLEND_ENABLE, 1);
    t_m1(&g, WL_NV2A_K_SET_BLEND_FUNC_SFACTOR, WL_NV2A_BLEND_ONE);
    t_m1(&g, WL_NV2A_K_SET_BLEND_FUNC_DFACTOR, WL_NV2A_BLEND_ONE);
    t_m1(&g, WL_NV2A_K_SET_BLEND_EQUATION, WL_NV2A_BLEND_EQ_ADD);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    for (i = 3; i < 6u; i++) {
        f_vertex(&g, corners[i][0], corners[i][1], corners[i][2], 1, 0, 0, 0xFFFF0000u);
    }
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT(g_last_draw.pixels > 1000u);
    ASSERT_EQ(0u, g_last_draw.z_failed);
    ASSERT_EQ(g_last_draw.pixels, g_last_draw.written);
    {
        // (by the fit kept for the base pass's transform, which the other program's draw shares)
        bool shared = false;
        WlNv2aGxStats stats;

        ASSERT(wl_nv2a_gx_last_projection(g_gx, NULL, NULL, &shared));
        ASSERT(shared);
        wl_nv2a_gx_stats(g_gx, &stats);
        ASSERT_EQ(8u, stats.perspective_draws);
        ASSERT_EQ(1u, stats.fits_shared);
    }
    pixel_done(&g);
    PASS();
}

// a frame into the back buffer at `color`, shown when finished
static void frame_into(TGuest *g, uint32_t color) {
    t_m1(g, WL_NV2A_K_SET_SURFACE_COLOR_OFFSET, color);
    f_clear(g, 0xFF000000u);
}

static void frame_finished(TGuest *g, uint32_t color) {
    t_m1(g, WL_NV2A_K_FLIP_INCREMENT_WRITE, 0);
    t_kick(g);
    t_mmio(g, WL_NV2A_PCRTC_START, color);
}

// A title that samples a picture it showed (the surface it flipped to, as a linear 640x480
// texture), as a sun glare may read the last frame's alpha (Halo's): on the NV2A that picture is in
// memory, on GX it was only in the EFB. Once a displayed surface is read, each finished back buffer
// is copied into one kept frame at its address, and the next frame samples it.
TEST a_picture_shown_is_sampled_the_next_frame(void) {
    TGuest g;
    WlNv2aGxStats stats;
    unsigned frame;
    enum { F_COLOR2 = 0x180000 };

    ASSERT(pixel_device(&g) != NULL);
    white_texture(&g);
    f_program(&g, 0, f_screen_program, 3);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_TEST_ENABLE, 0);
    // frames into F_COLOR and F_COLOR2 by turns: a quad of the frame's colour at (100, 100), and
    // from the second on a quad at (300, 100) sampling the picture shown before
    for (frame = 0; frame < 4; frame++) {
        uint32_t back = frame & 1u ? (uint32_t)F_COLOR2 : (uint32_t)F_COLOR, shown = back == F_COLOR ? F_COLOR2 : F_COLOR;
        // (ABGR: red, green, blue, red)
        uint32_t colour = frame == 1 ? 0xFF00FF00u : frame == 2 ? 0xFFFF0000u : 0xFF0000FFu;

        frame_into(&g, back);
        f_texture(&g, F_TEXTURE, WL_NV2A_TEX_SZ_A8R8G8B8, 2, 2);
        f_quad(&g, 100, 100, 200, 200, 0.5f, colour);
        if (frame > 0) {
            t_m1(&g, WL_NV2A_K_SET_TEXTURE_OFFSET, shown);
            t_m1(&g, WL_NV2A_K_SET_TEXTURE_FORMAT, 1u | 2u << 4 | (uint32_t)WL_NV2A_TEX_LU_A8R8G8B8 << 8 | 1u << 16);
            t_m1(&g, WL_NV2A_K_SET_TEXTURE_CONTROL1, 2560u << 16);
            t_m1(&g, WL_NV2A_K_SET_TEXTURE_IMAGE_RECT, 640u << 16 | 480u);
            // (a linear texture's coordinates are texels: the quad shows the picture's (100, 100)-(200, 200))
            t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_QUADS);
            f_vertex(&g, 300, 100, 0, 1, 100, 100, 0xFFFFFFFFu);
            f_vertex(&g, 400, 100, 0, 1, 200, 100, 0xFFFFFFFFu);
            f_vertex(&g, 400, 200, 0, 1, 200, 200, 0xFFFFFFFFu);
            f_vertex(&g, 300, 200, 0, 1, 100, 200, 0xFFFFFFFFu);
            t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
        }
        t_kick(&g);
        if (frame == 2) {
            // the third frame (blue) shows the second's green quad (the first, read before any picture
            // was kept, is not looked at)
            ASSERT(near_rgb(pixel(150, 150), 0x0000FFFFu, 4));
            ASSERT(near_rgb(pixel(350, 150), 0x00FF00FFu, 4));
        }
        if (frame == 3) {
            // the fourth the third's blue: the one kept frame moved to the other buffer's address
            ASSERT(near_rgb(pixel(350, 150), 0x0000FFFFu, 4));
        }
        frame_finished(&g, back);
    }
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT(stats.frames_kept >= 2u);
    ASSERT(stats.kept_frame_reads >= 2u);
    ASSERT_EQ(0u, stats.kept_frame_misses);
    pixel_done(&g);
    PASS();
}

typedef struct Sink {
    uint8_t *data;
    size_t size, capacity;
} Sink;

static WlResult sink_write(void *user, const void *data, uint32_t bytes) {
    Sink *s = user;

    if (s->size + bytes > s->capacity) {
        size_t capacity = (s->size + bytes) * 2;
        uint8_t *grown = realloc(s->data, capacity);

        if (grown == NULL) {
            return WL_ERR_NOMEM;
        }
        s->data = grown;
        s->capacity = capacity;
    }
    memcpy(s->data + s->size, data, bytes);
    s->size += bytes;
    return WL_OK;
}

static WlNv2aGx *g_replayed;

static void replay_created(void *user, WlNv2a *dev) {
    (void)user;
    wl_nv2a_gx_attach(g_replayed, dev);
}

// A frame drawn live with a capture running, then the capture replayed through a fresh model, GX
// backend and software GX: the same picture. With WL_NV2A_CAPTURE_OUT set, the capture is written
// there too (the replay tool's test reads it).
TEST capture_replays_to_the_same_pixels(void) {
    TGuest g;
    Sink s;
    WlNv2aCaptureSink sink;
    WlNv2aReplayHooks hooks;
    WlNv2aReplayInfo info;
    WlNv2aBackend backend;
    WlGxSoftConfig cfg;
    uint8_t *live;
    uint32_t w, h;
    const char *out = getenv("WL_NV2A_CAPTURE_OUT");

    memset(&s, 0, sizeof s);
    ASSERT(pixel_device(&g) != NULL);
    f_program(&g, 0, f_screen_program, 3);
    t_kick(&g);
    sink.user = &s;
    sink.write = sink_write;
    ASSERT_EQ(WL_OK, wl_nv2a_capture_begin(g.dev, &sink));
    f_clear(&g, 0xFF102030u);
    f_quad(&g, 10, 10, 300, 200, 0.5f, 0xFF40C0FFu);
    f_combiner_two_stages(&g, 0xFF80FF80u, 0xFF200000u);
    f_quad(&g, 200, 100, 500, 400, 0.4f, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_FLIP_INCREMENT_WRITE, 0);
    t_kick(&g);
    t_mmio(&g, WL_NV2A_PCRTC_START, F_COLOR);
    wl_nv2a_capture_end(g.dev);
    ASSERT_EQ(1u, g_frames_seen);
    ASSERT(g_frame != NULL);
    w = g_frame_w;
    h = g_frame_h;
    live = g_frame;
    g_frame = NULL;
    wl_nv2a_gx_destroy(g_gx);
    g_gx = NULL;
    t_destroy(&g);

    // (a fresh software GX and backend)
    memset(&cfg, 0, sizeof cfg);
    cfg.frame = on_frame;
    g_frames_seen = 0;
    ASSERT_EQ(WL_OK, wl_gxsoft_attach(&cfg));
    g_replayed = wl_nv2a_gx_create(NULL);
    ASSERT(g_replayed != NULL);
    wl_nv2a_gx_backend(g_replayed, &backend);
    memset(&hooks, 0, sizeof hooks);
    hooks.created = replay_created;
    ASSERT_EQ(WL_OK, wl_nv2a_replay(s.data, s.size, &backend, &hooks, &info));
    ASSERT_EQ(1u, g_frames_seen);
    ASSERT(g_frame != NULL);
    ASSERT_EQ(w, g_frame_w);
    ASSERT_EQ(h, g_frame_h);
    ASSERT_EQ(0, memcmp(live, g_frame, (size_t)w * h * 4u));
    ASSERT_EQ(2u, info.stats.draws);
    ASSERT_EQ(1u, info.flips);
    // (what was drawn: the second quad's two stages over the first's texture times colour)
    ASSERT(!near_rgb(shown(250, 150), 0x102030FFu, 8));
    if (out != NULL) {
        FILE *f = fopen(out, "wb");

        ASSERT(f != NULL);
        ASSERT_EQ(s.size, fwrite(s.data, 1, s.size, f));
        fclose(f);
    }
    wl_nv2a_gx_destroy(g_replayed);
    g_replayed = NULL;
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(live);
    free(g_frame);
    g_frame = NULL;
    free(s.data);
    PASS();
}

// ---- the transform unit's draws ----------------------------------------------------------------------

// the clip program with its colour squared: the processor's (not affine), the position the same
static const uint32_t f_clip_program_squared[][4] = {
    {0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000}, // dp4 r12.x, v0, c[0]
    {0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000}, // dp4 r12.y, v0, c[1]
    {0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000}, // dp4 r12.z, v0, c[2]
    {0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000}, // dp4 r12.w, v0, c[3]
    {0x00000000, 0x0600001B, 0x003603FF, 0x10180000}, // ircc r1.x, r12.w
    {0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000}, // mul r12.xyz, r12, r1.x
    {0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000}, // mov r2, c[-37]
    {0x00000000, 0x0087401B, 0xC436186C, 0x9000E800}, // mad oPos.xyz, r12, c[-38], r2
    {0x00000000, 0x0040061B, 0x0836106C, 0x0000F818}, // mul oD0, v3, v3
    {0x00000000, 0x0020121B, 0x0836006C, 0x0000F849}, // mov oT0, v9
};

enum { XF_ARRAY = 0x70000, XF_VERTICES = 12 };

// twelve vertices of four triangles reaching from w 1.4 to 60 (position F3, colour D3DCOLOR in input
// `colour`, texture coordinate F2: 24 bytes a vertex), drawn from the arrays
static void xf_arrays_colour(TGuest *g, unsigned colour) {
    static const float corners[XF_VERTICES][3] = {
        {-1.73f, -0.61f, 1.37f}, {37.1f, -9.3f, 59.9f},  {-29.3f, 21.7f, 43.3f}, {-29.3f, 21.7f, 43.3f},
        {37.1f, -9.3f, 59.9f},   {13.7f, 29.1f, 7.31f},  {-3.1f, -2.2f, 2.5f},   {4.4f, -2.9f, 5.1f},
        {0.3f, 3.3f, 3.9f},      {-7.1f, 1.9f, 9.2f},    {-2.2f, -5.5f, 4.0f},   {-1.1f, 0.7f, 1.9f}};
    unsigned v;

    for (v = 0; v < XF_VERTICES; v++) {
        uint32_t at = XF_ARRAY + 24u * v;

        t_w32(g, at, t_f(corners[v][0]));
        t_w32(g, at + 4, t_f(corners[v][1]));
        t_w32(g, at + 8, t_f(corners[v][2]));
        t_w32(g, at + 12, 0xFF000000u | (v * 20u) << 16 | (255u - v * 20u) << 8 | 0x60u);
        t_w32(g, at + 16, t_f((float)(v % 3) * 0.5f));
        t_w32(g, at + 20, t_f((float)(v % 2)));
    }
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_FORMAT, 24u << 8 | 3u << 4 | WL_NV2A_VTX_F);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET, XF_ARRAY);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_FORMAT + 4 * colour, 24u << 8 | 4u << 4 | WL_NV2A_VTX_UB_D3D);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET + 4 * colour, XF_ARRAY + 12);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_FORMAT + 4 * 9, 24u << 8 | 2u << 4 | WL_NV2A_VTX_F);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET + 4 * 9, XF_ARRAY + 16);
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    t_m1(g, WL_NV2A_K_DRAW_ARRAYS, (uint32_t)(XF_VERTICES - 1) << 24);
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, 0);
}

static void xf_arrays(TGuest *g) {
    xf_arrays_colour(g, 3);
}

// the EFB after the arrays' draw, with or without the transform unit; a second pass by the squared
// program (depth mask off, LEQUAL) when asked, which must pass wherever it draws
static int xf_frame(uint32_t *efb, bool no_xf, bool second_pass, WlNv2aGxStats *stats) {
    TGuest g;
    int x, y;

    g_no_xf = no_xf;
    if (pixel_device(&g) == NULL) {
        g_no_xf = false;
        return 0;
    }
    g_no_xf = false;
    f_perspective(&g);
    f_constant(&g, 98, 0, 0, 1000.0f / 999.9f, -100.0f / 999.9f);
    f_clear(&g, 0xFF000000u);
    xf_arrays(&g);
    t_kick(&g);
    if (second_pass) {
        f_program(&g, 8, f_clip_program_squared, 10);
        t_m1(&g, WL_NV2A_K_SET_DEPTH_MASK, 0);
        t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
        t_m1(&g, WL_NV2A_K_DRAW_ARRAYS, (uint32_t)(XF_VERTICES - 1) << 24);
        t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
        t_kick(&g);
    }
    for (y = 0; y < 480; y++) {
        for (x = 0; x < 640; x++) {
            efb[y * 640 + x] = pixel(x, y);
        }
    }
    wl_nv2a_gx_stats(g_gx, stats);
    pixel_done(&g);
    return 1;
}

TEST arrays_through_the_transform_unit_land_as_on_the_processor(void) {
    static uint32_t cpu[640 * 480], xf[640 * 480];
    WlNv2aGxStats cpu_stats, xf_stats;
    unsigned i, covered = 0, beyond = 0;

    ASSERT(xf_frame(cpu, true, false, &cpu_stats));
    ASSERT(xf_frame(xf, false, false, &xf_stats));
    ASSERT_EQ(0u, cpu_stats.xf_draws);
    // (position, colour passed, coordinate passed: all of it the transform unit's)
    ASSERT_EQ(1u, xf_stats.xf_draws);
    for (i = 0; i < 640u * 480u; i++) {
        if ((cpu[i] & 0xFFFFFF00u) != 0) {
            covered++;
        }
        if (!near_rgb(cpu[i], xf[i], 8)) {
            beyond++;
        }
    }
    ASSERT(covered > 20000u);
    // (the edges' pixels may fall the other way)
    ASSERTm("pixels beyond the tolerance", beyond * 200u < covered);
    PASS();
}

// the EFB after the arrays' four triangles by the squared program (the processor's: perspective colours, which
// the clip cuts where GX's screen-space ones stray) over a grey clear, the depth test off: `tri` < 4 that
// triangle alone, unblended (after the arrays' draw cleared); 4 all four blended by MAX (nv2a_gx.c blend_max_draw,
// two passes a triangle); 5 all four unblended
static int max_clip_frame(uint32_t *efb, const char *dir, unsigned tri, WlNv2aClipCounts *counts,
                          WlNv2aGxStats *stats) {
    TGuest g;
    int x, y;

    wl_nv2a_gx_set_switches(dir);
    g_no_xf = true; // (the processor's transform: GX's own clips its position)
    if (pixel_device(&g) == NULL) {
        g_no_xf = false;
        return 0;
    }
    g_no_xf = false;
    f_perspective(&g);
    f_constant(&g, 98, 0, 0, 1000.0f / 999.9f, -100.0f / 999.9f);
    f_program(&g, 8, f_clip_program_squared, 10);
    f_clear(&g, 0xFF707070u);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_TEST_ENABLE, 0);
    t_m1(&g, WL_NV2A_K_SET_BLEND_ENABLE, tri == 4u ? 1u : 0u);
    t_m1(&g, WL_NV2A_K_SET_BLEND_FUNC_SFACTOR, WL_NV2A_BLEND_ONE);
    t_m1(&g, WL_NV2A_K_SET_BLEND_FUNC_DFACTOR, WL_NV2A_BLEND_ONE);
    t_m1(&g, WL_NV2A_K_SET_BLEND_EQUATION, WL_NV2A_BLEND_EQ_MAX);
    xf_arrays(&g);
    if (tri < 4u) {
        // (the arrays' draw again as one triangle of them over the clear)
        f_clear(&g, 0xFF000000u);
        t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
        t_m1(&g, WL_NV2A_K_DRAW_ARRAYS, 2u << 24 | 3u * tri);
        t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    }
    t_kick(&g);
    for (y = 0; y < 480; y++) {
        for (x = 0; x < 640; x++) {
            efb[y * 640 + x] = pixel(x, y);
        }
    }
    *counts = *wl_nv2a_gx_clip_counts(g_gx);
    wl_nv2a_gx_stats(g_gx, stats);
    pixel_done(&g);
    wl_nv2a_gx_set_switches("sd:/nv2a_maxclip_none");
    return 1;
}

// a MAX draw that the clip cuts (nv2a_gx.c clip_plan; clipold leaves it whole) is still drawn by two passes a triangle, each pass's cut
// tail too: the picture is each channel's maximum of the clear and the triangles drawn alone, and the clip looks at
// each triangle once, as the draw unblended does
TEST a_max_draw_cut_by_the_clip_keeps_the_brighter_channel(void) {
    static const char *const dirs[2] = {"sd:/nv2a_maxclip_none", "sd:/nv2a_maxclip_cut"};
    static uint32_t got[640 * 480], alone[4][640 * 480];
    WlNv2aClipCounts counts, one_pass;
    WlNv2aGxStats stats;
    unsigned d, t, i, c, covered, beyond;

    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_maxclip_none/clipold", "", 0)); // (the cut is the default)
    for (d = 0; d < 2; d++) {
        for (t = 0; t < 4; t++) {
            ASSERT(max_clip_frame(alone[t], dirs[d], t, &counts, &stats));
        }
        ASSERT(max_clip_frame(got, dirs[d], 5, &one_pass, &stats));
        ASSERT(max_clip_frame(got, dirs[d], 4, &counts, &stats));
        ASSERT_EQ(1u, stats.blend_max_split);
        ASSERT_EQ(4u, stats.blend_max_pieces);
        // (a draw a triangle, each looked at once: the second passes not counted)
        ASSERT_EQ(4u, counts.draws);
        ASSERT_EQ(4u, one_pass.triangles);
        ASSERT_EQ(one_pass.triangles, counts.triangles);
        ASSERT(d == 0 ? counts.cut_draws == 0 : counts.cut_draws != 0);
        for (i = 0, covered = 0, beyond = 0; i < 640u * 480u; i++) {
            uint32_t want = 0x717171FFu; // (the clear's 0x70 as RGBA6 keeps it)
            unsigned under = 0;

            for (t = 0; t < 4; t++) {
                uint32_t s = alone[t][i];

                if ((s & 0x0000FF00u) == 0) {
                    continue; // (the triangle not here: its blue, 0x60 squared, is everywhere it is)
                }
                under++;
                for (c = 8; c < 32; c += 8) {
                    if (((s >> c) & 0xFFu) > ((want >> c) & 0xFFu)) {
                        want = (want & ~(0xFFu << c)) | (s & (0xFFu << c));
                    }
                }
            }
            covered += under != 0 ? 1u : 0u;
            // (at RGBA6 a pass's subtraction may take a step more than its addition gives back: a step for each
            // triangle over the pixel, test_xbox_nv2a_blend)
            beyond += near_rgb(got[i], want, 4 * (int)(under > 0 ? under : 1u)) ? 0u : 1u;
        }
        ASSERT(covered > 20000u);
        ASSERT_EQ(0u, beyond);
    }
    PASS();
}

// the clip program with its colour a directional light's: r, g, b = dot(v9, c[12]), a = dot(v9, -c[10])
// (v9's z 0 and w 1, as a coordinate of two floats is fetched)
static const uint32_t f_clip_program_lit[][4] = {
    {0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000}, // dp4 r12.x, v0, c[0]
    {0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000}, // dp4 r12.y, v0, c[1]
    {0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000}, // dp4 r12.z, v0, c[2]
    {0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000}, // dp4 r12.w, v0, c[3]
    {0x00000000, 0x0600001B, 0x003603FF, 0x10180000}, // ircc r1.x, r12.w
    {0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000}, // mul r12.xyz, r12, r1.x
    {0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000}, // mov r2, c[-37]
    {0x00000000, 0x0087401B, 0xC436186C, 0x9000E800}, // mad oPos.xyz, r12, c[-38], r2
    {0x00000000, 0x00AD921B, 0x0836186C, 0x0000E818}, // dp3 oD0.xyz, v9, c[12]
    {0x00000000, 0x00AD521B, 0x0A36186C, 0x00001818}, // dp3 oD0.w, v9, -c[10]
    {0x00000000, 0x0020121B, 0x0836006C, 0x0000F849}, // mov oT0, v9
};

// the EFB after the arrays' draw by the lit program, with or without the transform unit (or its
// lighting); `unit`: v9, the lit input, of unit length at each vertex (else the arrays' coordinates, of
// lengths 0 to 1.1); `dir` a title folder of switches (NULL: none)
static int xf_lit_frame(uint32_t *efb, bool no_xf, bool no_light, bool unit, const char *dir, WlNv2aGxStats *stats) {
    TGuest g;
    int x, y;
    unsigned v;

    wl_nv2a_gx_set_switches(dir != NULL ? dir : "sd:/nv2a_lit_none");
    g_no_xf = no_xf;
    g_no_xf_light = no_light;
    if (pixel_device(&g) == NULL) {
        g_no_xf = g_no_xf_light = false;
        return 0;
    }
    g_no_xf = g_no_xf_light = false;
    f_perspective(&g);
    f_program(&g, 8, f_clip_program_lit, 11);
    f_constant(&g, 106, -0.6f, -0.3f, 0.5f, 0.0f);
    f_constant(&g, 108, 0.5f, 0.25f, 0.0f, 0.0f);
    f_clear(&g, 0x00000000u);
    xf_arrays(&g);
    for (v = 0; unit && v < XF_VERTICES; v++) {
        float a = 0.37f + 0.53f * (float)v;

        t_w32(&g, XF_ARRAY + 24u * v + 16u, t_f(cosf(a)));
        t_w32(&g, XF_ARRAY + 24u * v + 20u, t_f(sinf(a)));
    }
    t_kick(&g);
    for (y = 0; y < 480; y++) {
        for (x = 0; x < 640; x++) {
            efb[y * 640 + x] = pixel(x, y);
        }
    }
    wl_nv2a_gx_stats(g_gx, stats);
    pixel_done(&g);
    wl_nv2a_gx_set_switches("sd:/nv2a_lit_none");
    return 1;
}

// the pixels of `b` beyond the tolerance from `a`'s (colour and alpha), and those `a` covers
static unsigned lit_beyond(const uint32_t *a, const uint32_t *b, unsigned *covered) {
    unsigned i, beyond = 0;

    *covered = 0;
    for (i = 0; i < 640u * 480u; i++) {
        if ((a[i] & 0xFFFFFF00u) != 0) {
            ++*covered;
        }
        // (the alpha too: within the EFB's six bits)
        if (!near_rgb(a[i], b[i], 8) || abs((int)(a[i] & 0xFFu) - (int)(b[i] & 0xFFu)) > 8) {
            beyond++;
        }
    }
    return beyond;
}

// a colour that is a directional light's dot product with an input of unit length lit by GX from it as a
// normal (each part its own light, the colour's scale below the alpha's): the processor's colours. The host's GX
// makes the transformed normal of unit length before it lights, as the console's does (GX.pdf 5.1 p34, 6.3 p44)
TEST a_light_dot_product_is_lit_by_the_transform_unit_as_on_the_processor(void) {
    static uint32_t cpu[640 * 480], xf[640 * 480];
    WlNv2aGxStats cpu_stats, xf_stats;
    unsigned covered, beyond;

    ASSERT(xf_lit_frame(cpu, false, true, true, NULL, &cpu_stats));
    ASSERT(xf_lit_frame(xf, false, false, true, NULL, &xf_stats));
    ASSERT_EQ(0u, cpu_stats.xf_draws);
    ASSERT_EQ(1u, cpu_stats.xf_position_draws);
    ASSERT_EQ(1u, xf_stats.xf_draws);
    ASSERT_EQ(1u, xf_stats.xf_lit_draws);
    ASSERT_EQ(0u, xf_stats.xf_lit_nonunit);
    beyond = lit_beyond(cpu, xf, &covered);
    ASSERT(covered > 20000u);
    ASSERTm("pixels beyond the tolerance", beyond * 200u < covered);
    PASS();
}

// The same dot product with an input of lengths 0 to 1.1: GX's lighting would make it of unit length, so the
// colour is the processor's (the position still the transform unit's), and the picture the processor's. With
// xfnormold, as before: lit by GX with the scale in the normal matrix, which the console loses (pixels apart)
TEST a_light_dot_product_of_an_input_not_of_unit_length_is_left_to_the_processor(void) {
    static uint32_t cpu[640 * 480], xf[640 * 480], old[640 * 480];
    WlNv2aGxStats cpu_stats, xf_stats, old_stats;
    unsigned covered, beyond, beyond_old;

    ASSERT(xf_lit_frame(cpu, false, true, false, NULL, &cpu_stats));
    ASSERT(xf_lit_frame(xf, false, false, false, NULL, &xf_stats));
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_lit_old/xfnormold", "", 0));
    ASSERT(xf_lit_frame(old, false, false, false, "sd:/nv2a_lit_old", &old_stats));
    ASSERT_EQ(0u, xf_stats.xf_lit_draws);
    ASSERT(xf_stats.xf_lit_nonunit >= 1u);
    ASSERT_EQ(1u, xf_stats.xf_position_draws);
    ASSERT_EQ(1u, old_stats.xf_lit_draws);
    ASSERT_EQ(0u, old_stats.xf_lit_nonunit);
    beyond = lit_beyond(cpu, xf, &covered);
    ASSERT(covered > 20000u);
    ASSERTm("pixels beyond the tolerance", beyond * 200u < covered);
    beyond_old = lit_beyond(cpu, old, &covered);
    ASSERTm("the old lighting matched the processor's", beyond_old * 20u > covered);
    PASS();
}

// mov oPos.xyw, v0; mov oPos.z, c[0]: screen space at one depth for every vertex
static const uint32_t f_screen_program_flat[][4] = {
    {0x00000000, 0x0020001B, 0x0836006C, 0x0000D800}, // mov oPos.xyw, v0
    {0x00000000, 0x002C001B, 0x0C36006C, 0x00002800}, // mov oPos.z, c[0]
    {0x00000000, 0x0020061B, 0x0836006C, 0x0000F818}, // mov oD0, v3
    {0x00000000, 0x0020121B, 0x0836006C, 0x0000F849}, // mov oT0, v9
};

// the EFB after two screen-space triangles from the arrays (the arrays' layout), one across depth 0
// and one beyond the depth range, by the screen program (each vertex's depth its own) or the flat
// one at a depth beyond the range, with or without the transform unit
static int xf_screen_frame(uint32_t *efb, bool no_xf, bool flat, WlNv2aGxStats *stats) {
    static const float corners[6][3] = {{100.0f, 100.0f, -4.0e6f}, {300.0f, 100.0f, 8.0e6f}, {100.0f, 300.0f, 8.0e6f},
                                        {350.0f, 100.0f, 2.0e7f},  {550.0f, 100.0f, 2.0e7f}, {350.0f, 300.0f, 2.0e7f}};
    TGuest g;
    unsigned v;
    int x, y;

    g_no_xf = no_xf;
    if (pixel_device(&g) == NULL) {
        g_no_xf = false;
        return 0;
    }
    g_no_xf = false;
    if (flat) {
        f_program(&g, 8, f_screen_program_flat, 4);
        f_constant(&g, 96, 0, 0, 2.0e7f, 0);
    } else {
        f_program(&g, 8, f_screen_program, 3);
    }
    f_clear(&g, 0xFF000000u);
    for (v = 0; v < 6; v++) {
        uint32_t at = XF_ARRAY + 24u * v;

        t_w32(&g, at, t_f(corners[v][0]));
        t_w32(&g, at + 4, t_f(corners[v][1]));
        t_w32(&g, at + 8, t_f(corners[v][2]));
        t_w32(&g, at + 12, 0xFF40C080u);
        t_w32(&g, at + 16, t_f(0.0f));
        t_w32(&g, at + 20, t_f(0.0f));
    }
    t_m1(&g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_FORMAT, 24u << 8 | 3u << 4 | WL_NV2A_VTX_F);
    t_m1(&g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET, XF_ARRAY);
    t_m1(&g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_FORMAT + 4 * 3, 24u << 8 | 4u << 4 | WL_NV2A_VTX_UB_D3D);
    t_m1(&g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET + 4 * 3, XF_ARRAY + 12);
    t_m1(&g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_FORMAT + 4 * 9, 24u << 8 | 2u << 4 | WL_NV2A_VTX_F);
    t_m1(&g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET + 4 * 9, XF_ARRAY + 16);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    t_m1(&g, WL_NV2A_K_DRAW_ARRAYS, 5u << 24);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    for (y = 0; y < 480; y++) {
        for (x = 0; x < 640; x++) {
            efb[y * 640 + x] = pixel(x, y);
        }
    }
    wl_nv2a_gx_stats(g_gx, stats);
    pixel_done(&g);
    return 1;
}

// a screen-space draw's depth clamped to the range as the processor clamps it, never clipped by GX:
// a depth that varies with the position left to the processor, one the same at every vertex
// clamped in the transform unit's matrix
TEST screen_space_depths_beyond_the_range_are_clamped_on_the_transform_unit_too(void) {
    static uint32_t cpu[640 * 480], xf[640 * 480];
    WlNv2aGxStats cpu_stats, xf_stats;
    unsigned i, covered, beyond, pass;

    for (pass = 0; pass < 2; pass++) {
        ASSERT(xf_screen_frame(cpu, true, pass == 1, &cpu_stats));
        ASSERT(xf_screen_frame(xf, false, pass == 1, &xf_stats));
        ASSERT_EQ(0u, cpu_stats.xf_draws);
        ASSERT_EQ(pass == 1 ? 1u : 0u, xf_stats.xf_draws);
        covered = beyond = 0;
        for (i = 0; i < 640u * 480u; i++) {
            if ((cpu[i] & 0xFFFFFF00u) != 0) {
                covered++;
            }
            if (!near_rgb(cpu[i], xf[i], 8)) {
                beyond++;
            }
        }
        // (both triangles whole: 2 x 200 x 200 / 2)
        ASSERT(covered > 39000u);
        ASSERTm("pixels beyond the tolerance", beyond * 200u < covered);
    }
    PASS();
}

TEST a_second_pass_by_the_processor_passes_over_the_transform_units_depths(void) {
    static uint32_t efb[640 * 480];
    WlNv2aGxStats stats;
    uint32_t cpu_failed, cpu_pixels, xf_failed, xf_pixels;

    // (the triangles cover each other: where a nearer one is, the farther fails on the processor too)
    ASSERT(xf_frame(efb, true, true, &stats));
    cpu_failed = g_last_draw.z_failed;
    cpu_pixels = g_last_draw.pixels;
    ASSERT(xf_frame(efb, false, true, &stats));
    xf_failed = g_last_draw.z_failed;
    xf_pixels = g_last_draw.pixels;
    ASSERT_EQ(1u, stats.xf_draws);
    ASSERT_EQ(1u, stats.xf_position_draws);
    ASSERT(xf_pixels > 20000u);
    // (the pass over the transform unit's depths fails where the processor's does, and nowhere else
    // but at the edges)
    ASSERT((xf_failed > cpu_failed ? xf_failed - cpu_failed : cpu_failed - xf_failed) * 200u < cpu_pixels);
    ASSERT((xf_pixels > cpu_pixels ? xf_pixels - cpu_pixels : cpu_pixels - xf_pixels) * 200u < cpu_pixels);
    PASS();
}

// the arrays' draw twice in a frame, the second time after the guest rewrote a vertex, each with or
// without the vertex cache: the EFB after each
static int xf_cached_frames(uint32_t *first, uint32_t *second, size_t cache, WlNv2aGxStats *stats,
                            WlNv2aVCacheStats *vstats) {
    TGuest g;
    int x, y;

    g_vertex_cache = cache;
    if (pixel_device(&g) == NULL) {
        g_vertex_cache = 0;
        return 0;
    }
    g_vertex_cache = 0;
    f_perspective(&g);
    f_constant(&g, 98, 0, 0, 1000.0f / 999.9f, -100.0f / 999.9f);
    f_clear(&g, 0xFF000000u);
    xf_arrays(&g);
    t_kick(&g);
    for (y = 0; y < 480; y++) {
        for (x = 0; x < 640; x++) {
            first[y * 640 + x] = pixel(x, y);
        }
    }
    // (the next frame: a corner moved, a colour changed; the cache checks the arrays again)
    wl_nv2a_gx_present(g_gx);
    f_clear(&g, 0xFF000000u);
    t_w32(&g, XF_ARRAY + 24u * 5u, t_f(19.5f));
    t_w32(&g, XF_ARRAY + 24u * 7u + 12u, 0xFF20C040u);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    t_m1(&g, WL_NV2A_K_DRAW_ARRAYS, (uint32_t)(XF_VERTICES - 1) << 24);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    for (y = 0; y < 480; y++) {
        for (x = 0; x < 640; x++) {
            second[y * 640 + x] = pixel(x, y);
        }
    }
    wl_nv2a_gx_stats(g_gx, stats);
    wl_nv2a_vcache_stats(wl_nv2a_gx_vertex_cache(g_gx), vstats);
    pixel_done(&g);
    return 1;
}

TEST arrays_kept_for_gx_to_index_draw_to_the_bit(void) {
    static uint32_t sent[2][640 * 480], kept[2][640 * 480];
    WlNv2aGxStats sent_stats, kept_stats;
    WlNv2aVCacheStats sent_vstats, kept_vstats;

    ASSERT(xf_cached_frames(sent[0], sent[1], 0, &sent_stats, &sent_vstats));
    ASSERT(xf_cached_frames(kept[0], kept[1], 64u * 1024u, &kept_stats, &kept_vstats));
    ASSERT_EQ(0u, sent_stats.indexed_draws);
    ASSERT_EQ(2u, sent_stats.xf_draws);
    // (position, colour and coordinate all from arrays: each frame's draw sent as indices)
    ASSERT_EQ(2u, kept_stats.indexed_draws);
    ASSERT_EQ(2u * XF_VERTICES, kept_stats.indexed_vertices);
    ASSERT_EQ(3u, kept_vstats.converted);
    ASSERT_EQ(3u, kept_vstats.checks);
    ASSERT(kept_vstats.reconverted >= 2u);
    ASSERT_MEM_EQ(sent[0], kept[0], sizeof sent[0]);
    ASSERT_MEM_EQ(sent[1], kept[1], sizeof sent[1]);
    ASSERT(memcmp(sent[0], sent[1], sizeof sent[0]) != 0);
    PASS();
}

// ---- the colours' slots ----------------------------------------------------------------------------------

// the clip program with a constant diffuse and a specular from the arrays: oD0 = v3 (no array: the current
// value), oD1 = v4
static const uint32_t f_clip_program_specular[][4] = {
    {0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000}, // dp4 r12.x, v0, c[0]
    {0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000}, // dp4 r12.y, v0, c[1]
    {0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000}, // dp4 r12.z, v0, c[2]
    {0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000}, // dp4 r12.w, v0, c[3]
    {0x00000000, 0x0600001B, 0x003603FF, 0x10180000}, // ircc r1.x, r12.w
    {0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000}, // mul r12.xyz, r12, r1.x
    {0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000}, // mov r2, c[-37]
    {0x00000000, 0x0087401B, 0xC436186C, 0x9000E800}, // mad oPos.xyz, r12, c[-38], r2
    {0x00000000, 0x0020061B, 0x0836006C, 0x0000F818}, // mov oD0, v3
    {0x00000000, 0x0020081B, 0x0836006C, 0x0000F820}, // mov oD1, v4
    {0x00000000, 0x0020121B, 0x0836006C, 0x0000F849}, // mov oT0, v9
};

// the EFB after the arrays' draw by the specular program (the combiner's output the specular colour v1, the
// alpha the diffuse's), with or without the transform unit, through the vertex cache (an indexed draw: its
// constant diffuse in GX's channel register); `dir` a title folder of switches (NULL: none)
static int specular_frame(uint32_t *efb, bool no_xf, const char *dir, WlNv2aGxStats *stats,
                          uint32_t *color1_alone) {
    TGuest g;
    int x, y;

    wl_nv2a_gx_set_switches(dir != NULL ? dir : "sd:/nv2a_colour_none");
    wl_host_gx_fifo_check_reset();
    g_no_xf = no_xf;
    g_vertex_cache = 64u * 1024u;
    if (pixel_device(&g) == NULL) {
        g_no_xf = false;
        g_vertex_cache = 0;
        return 0;
    }
    g_no_xf = false;
    g_vertex_cache = 0;
    f_perspective(&g);
    f_program(&g, 8, f_clip_program_specular, 11);
    f_constant(&g, 98, 0, 0, 1000.0f / 999.9f, -100.0f / 999.9f);
    f_clear(&g, 0xFF000000u);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_COLOR_ICW, 0x05200000u);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_COLOR_OCW, 0x000000C0u);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_ALPHA_ICW, 0x14300000u);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_ALPHA_OCW, 0x000000C0u);
    t_m1(&g, WL_NV2A_K_SET_VERTEX_DATA4UB + 4 * 3, 0xFF303030u);
    xf_arrays_colour(&g, 4);
    t_kick(&g);
    for (y = 0; y < 480; y++) {
        for (x = 0; x < 640; x++) {
            efb[y * 640 + x] = pixel(x, y);
        }
    }
    wl_nv2a_gx_stats(g_gx, stats);
    *color1_alone = wl_host_gx_fifo_check_result()->color1_alone;
    pixel_done(&g);
    wl_nv2a_gx_set_switches("sd:/nv2a_colour_none");
    return 1;
}

// A constant diffuse and a specular from the arrays drawn by index on GX's transform unit: the diffuse in
// GX's channel register (nocolorreg's cut), the specular sent with each vertex. The console's transform unit
// takes a vertex's colours by count, so colour 1 sent alone would be colour 0 and channel 1 would read a colour
// no vertex sends (black: a dead Elite's body, d40's door frames on the console); colour 0 is sent with each vertex
// then, and the picture is the processor's. With colorslotold the old layout, black, and the FIFO check's rule
// counts it.
TEST a_specular_colour_from_the_arrays_reaches_its_channel(void) {
    static uint32_t cpu[640 * 480], xf[640 * 480], old[640 * 480];
    WlNv2aGxStats cpu_stats, xf_stats, old_stats;
    uint32_t cpu_alone, xf_alone, old_alone;
    unsigned i, covered = 0, beyond = 0, black = 0;

    ASSERT(specular_frame(cpu, true, NULL, &cpu_stats, &cpu_alone));
    ASSERT(specular_frame(xf, false, NULL, &xf_stats, &xf_alone));
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_colour_old/colorslotold", "", 0));
    ASSERT(specular_frame(old, false, "sd:/nv2a_colour_old", &old_stats, &old_alone));
    ASSERT_EQ(1u, xf_stats.xf_draws);
    ASSERT_EQ(1u, xf_stats.indexed_draws);
    ASSERT_EQ(1u, xf_stats.color_slot_draws);
    ASSERT_EQ(0u, xf_alone);
    ASSERT_EQ(1u, old_stats.indexed_draws);
    ASSERT_EQ(0u, old_stats.color_slot_draws);
    ASSERT(old_alone != 0u);
    for (i = 0; i < 640u * 480u; i++) {
        if ((cpu[i] & 0xFFFFFF00u) != 0) {
            covered++;
            black += (old[i] & 0xFFFFFF00u) == 0 ? 1u : 0u;
        }
        if (!near_rgb(cpu[i], xf[i], 8)) {
            beyond++;
        }
    }
    ASSERT(covered > 20000u);
    ASSERTm("pixels beyond the tolerance", beyond * 200u < covered);
    // (the old layout: channel 1 reads no vertex's colour)
    ASSERTm("the old layout drew its specular", black * 2u > covered);
    PASS();
}

// ---- the made vertices' ring ---------------------------------------------------------------------------

// one combiner stage r0 = v0 (A = v0, B = 1), the final combiner's output r0: no texture coordinate sent
static void colour_only_combiner(TGuest *g) {
    t_m1(g, WL_NV2A_K_SET_COMBINER_COLOR_ICW, 0x04200000u);
    t_m1(g, WL_NV2A_K_SET_COMBINER_COLOR_OCW, 0x000000C0u);
    t_m1(g, WL_NV2A_K_SET_COMBINER_ALPHA_ICW, 0x14300000u);
    t_m1(g, WL_NV2A_K_SET_COMBINER_ALPHA_OCW, 0x000000C0u);
}

static void indexed_triangles(TGuest *g, const uint16_t *indices, unsigned count) {
    unsigned i;

    t_m1(g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    for (i = 0; i + 1u < count; i += 2u) {
        t_m1(g, WL_NV2A_K_ARRAY_ELEMENT16, (uint32_t)indices[i + 1u] << 16 | indices[i]);
    }
    if (i < count) {
        t_m1(g, WL_NV2A_K_ARRAY_ELEMENT32, indices[i]);
    }
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, 0);
}

// One frame of three indexed draws whose vertices the processor makes into the ring GX reads by index
// (made_begin), of two slot sizes (made_stride): the arrays' draw (colour and coordinate, with room for
// its q: 7 words a vertex), the same vertices by other indices with the colour alone (4 words), and
// again with the coordinate. Its EFB, each draw's slot stride (the position array's, as GX was given
// it) and the stats; `dir` a title folder of switches (NULL: none).
static int ring_frame(uint32_t *efb, const char *dir, uint32_t strides[3], WlNv2aGxStats *stats) {
    static const uint16_t colour_alone[] = {6, 7, 8, 7, 8, 9, 9, 10, 11, 0, 1, 2};
    static const uint16_t coordinate[] = {3, 4, 5, 0, 1, 2, 5, 4, 3};
    TGuest g;
    int x, y;

    wl_nv2a_gx_set_switches(dir != NULL ? dir : "sd:/nv2a_ring_none");
    g_no_xf = true;
    if (pixel_device(&g) == NULL) {
        g_no_xf = false;
        return 0;
    }
    g_no_xf = false;
    f_perspective(&g);
    f_constant(&g, 98, 0, 0, 1000.0f / 999.9f, -100.0f / 999.9f);
    f_clear(&g, 0xFF000000u);
    xf_arrays(&g);
    t_kick(&g);
    strides[0] = wl_host_gx_direct()->array_strides[WL_GX_DIRECT_ARRAY_POSITION];
    colour_only_combiner(&g);
    indexed_triangles(&g, colour_alone, sizeof colour_alone / sizeof colour_alone[0]);
    t_kick(&g);
    strides[1] = wl_host_gx_direct()->array_strides[WL_GX_DIRECT_ARRAY_POSITION];
    f_combiner_texture_times_colour(&g);
    indexed_triangles(&g, coordinate, sizeof coordinate / sizeof coordinate[0]);
    t_kick(&g);
    strides[2] = wl_host_gx_direct()->array_strides[WL_GX_DIRECT_ARRAY_POSITION];
    for (y = 0; y < 480; y++) {
        for (x = 0; x < 640; x++) {
            efb[y * 640 + x] = pixel(x, y);
        }
    }
    wl_nv2a_gx_stats(g_gx, stats);
    pixel_done(&g);
    wl_nv2a_gx_set_switches("sd:/nv2a_ring_none");
    return 1;
}

// Slots as long as each draw's words: a draw of 28-byte slots, one of 16, one of 28 again in one frame,
// each indexing its own slots (the slot numbered from the ring's start at the draw's stride), drawn as
// the same draws sent whole (nomadeindex) draw them, to the bit; and with the switch noringfit, every slot
// a PackedVertex's 88 bytes, the same picture.
TEST made_slots_of_each_draws_size_index_right(void) {
    static uint32_t fit[640 * 480], whole[640 * 480], wide[640 * 480];
    uint32_t fit_strides[3], whole_strides[3], wide_strides[3];
    WlNv2aGxStats fit_stats, whole_stats, wide_stats;
    unsigned i, covered = 0;

    // (the ring on with the switch madeindex alone, which nomadeindex overrules)
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_ring_fit/madeindex", "", 0));
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_ring_whole/madeindex", "", 0));
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_ring_whole/nomadeindex", "", 0));
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_ring_wide/madeindex", "", 0));
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_ring_wide/noringfit", "", 0));
    ASSERT(ring_frame(fit, "sd:/nv2a_ring_fit", fit_strides, &fit_stats));
    ASSERT(ring_frame(whole, "sd:/nv2a_ring_whole", whole_strides, &whole_stats));
    ASSERT(ring_frame(wide, "sd:/nv2a_ring_wide", wide_strides, &wide_stats));
    ASSERT_EQ(3u, fit_stats.made_draws);
    ASSERT_EQ(0u, fit_stats.made_unmatched);
    ASSERT_EQ(0u, whole_stats.made_draws);
    ASSERT_EQ(3u, wide_stats.made_draws);
    // (the slots: the draws' words; 88 bytes with noringfit)
    ASSERT_EQ(28u, fit_strides[0]);
    ASSERT_EQ(16u, fit_strides[1]);
    ASSERT_EQ(28u, fit_strides[2]);
    for (i = 0; i < 3u; i++) {
        ASSERT_EQ(88u, wide_strides[i]);
    }
    for (i = 0; i < 640u * 480u; i++) {
        covered += (whole[i] & 0xFFFFFF00u) != 0 ? 1u : 0u;
    }
    ASSERT(covered > 20000u);
    ASSERT_MEM_EQm("ring fitted against sent whole", whole, fit, sizeof fit);
    ASSERT_MEM_EQm("noringfit against sent whole", whole, wide, sizeof wide);
    PASS();
}

// One frame of 200 small indexed draws made into the ring (its laps: test_xbox_nv2a_ring): its EFB and stats; `dir`
// a title folder of switches (NULL: none)
static int ring_reserve_frame(uint32_t *efb, const char *dir, WlNv2aGxStats *stats) {
    static const uint16_t colour_alone[] = {6, 7, 8, 7, 8, 9, 9, 10, 11, 0, 1, 2};
    TGuest g;
    int x, y;
    unsigned d;

    wl_nv2a_gx_set_switches(dir != NULL ? dir : "sd:/nv2a_ring_none");
    g_no_xf = true;
    if (pixel_device(&g) == NULL) {
        g_no_xf = false;
        return 0;
    }
    g_no_xf = false;
    f_perspective(&g);
    f_constant(&g, 98, 0, 0, 1000.0f / 999.9f, -100.0f / 999.9f);
    f_clear(&g, 0xFF000000u);
    xf_arrays(&g);
    t_kick(&g);
    colour_only_combiner(&g);
    for (d = 0; d < 200u; d++) {
        indexed_triangles(&g, colour_alone, sizeof colour_alone / sizeof colour_alone[0]);
        if (d % 50u == 49u) {
            t_kick(&g);
        }
    }
    t_kick(&g);
    for (y = 0; y < 480; y++) {
        for (x = 0; x < 640; x++) {
            efb[y * 640 + x] = pixel(x, y);
        }
    }
    wl_nv2a_gx_stats(g_gx, stats);
    pixel_done(&g);
    wl_nv2a_gx_set_switches("sd:/nv2a_ring_none");
    return 1;
}

// The ring's first bytes (MADE_RESERVE) are never a slot's: the transform unit's flush strip reads index 0 there
// before many primitives on the console, which keeps those lines in GX's vertex cache, so a slot there written
// again a lap later was drawn stale (a recorded gxfifo_10 slab). No draw's slots are placed in them (nor a lap's:
// test_xbox_nv2a_ring), the picture the same as with the switch ringzeroold, whose first slot is slot 0.
TEST made_ring_leaves_the_flush_strips_lines_alone(void) {
    static uint32_t fixed[640 * 480], old[640 * 480];
    WlNv2aGxStats fixed_stats, old_stats;

    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_ring_zero/madeindex", "", 0));
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_ring_zero_old/madeindex", "", 0));
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_ring_zero_old/ringzeroold", "", 0));
    ASSERT(ring_reserve_frame(fixed, "sd:/nv2a_ring_zero", &fixed_stats));
    ASSERT(ring_reserve_frame(old, "sd:/nv2a_ring_zero_old", &old_stats));
    ASSERT(fixed_stats.made_draws >= 200u);
    ASSERT_EQ(old_stats.made_draws, fixed_stats.made_draws);
    ASSERT_EQ(0u, fixed_stats.made_in_reserve);
    // (the old way: the first draw at slot 0)
    ASSERT(old_stats.made_in_reserve >= 1u);
    ASSERT_MEM_EQm("ring with its reserve against ringzeroold", old, fixed, sizeof fixed);
    PASS();
}

// an immediate vertex with a four-component coordinate (s, t, r, q) and a white colour
static void projective_vertex(TGuest *g, float x, float y, float s, float t, float q) {
    t_method(g, WL_NV2A_K_SET_VERTEX_DATA4F_M + 16 * 9, 4);
    t_word(g, t_f(s));
    t_word(g, t_f(t));
    t_word(g, t_f(0.0f));
    t_word(g, t_f(q));
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA4UB + 4 * 3, 0xFFFFFFFFu);
    t_method(g, WL_NV2A_K_SET_VERTEX_DATA4F_M, 4);
    t_word(g, t_f(x));
    t_word(g, t_f(y));
    t_word(g, t_f(0.5f * 16777215.0f));
    t_word(g, t_f(1.0f));
}

TEST a_projective_coordinate_is_divided_at_each_pixel(void) {
    TGuest g;
    WlNv2aGxStats stats;
    unsigned x, y;

    ASSERT(pixel_device(&g) != NULL);
    // the 4x4 texture's columns 0 and 1 black, 2 and 3 white (swizzled: x's bits at 0 and 2)
    for (y = 0; y < 4; y++) {
        for (x = 0; x < 4; x++) {
            unsigned at = (x & 1u) | (y & 1u) << 1 | (x & 2u) << 1 | (y & 2u) << 2;

            t_w32(&g, F_TEXTURE + 4 * at, x >= 2 ? 0xFFFFFFFFu : 0xFF000000u);
        }
    }
    f_program(&g, 0, f_screen_program, 3);
    f_clear(&g, 0xFF204080u);
    // over (100, 100)-(300, 200): (s, q) from (0, 1) at the left to (2, 2) at the right, t / q 0.5.
    // At a fraction f across, s / q is 2f / (1 + f): 0.5, the white's first column, at f = 1/3; a
    // division at the vertices would put it at f = 0.5
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_QUADS);
    projective_vertex(&g, 100, 100, 0, 0.5f, 1);
    projective_vertex(&g, 300, 100, 2, 1, 2);
    projective_vertex(&g, 300, 200, 2, 1, 2);
    projective_vertex(&g, 100, 200, 0, 0.5f, 1);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    // f = 0.3 black, f = 0.37 and 0.45 white (the vertices' division: black there), f = 0.95 white
    ASSERT(near_rgb(pixel(160, 150), 0x000000FFu, 4));
    ASSERT(near_rgb(pixel(174, 150), 0xFFFFFFFFu, 4));
    ASSERT(near_rgb(pixel(190, 150), 0xFFFFFFFFu, 4));
    ASSERT(near_rgb(pixel(290, 150), 0xFFFFFFFFu, 4));
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(1u, stats.projected_draws);
    // the same with q 2 at every vertex: divided at the vertices, as before (s / q from 0 to 1)
    f_clear(&g, 0xFF204080u);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_QUADS);
    projective_vertex(&g, 100, 100, 0, 1, 2);
    projective_vertex(&g, 300, 100, 2, 1, 2);
    projective_vertex(&g, 300, 200, 2, 1, 2);
    projective_vertex(&g, 100, 200, 0, 1, 2);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT(near_rgb(pixel(190, 150), 0x000000FFu, 4));
    ASSERT(near_rgb(pixel(210, 150), 0xFFFFFFFFu, 4));
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(1u, stats.projected_draws);
    pixel_done(&g);
    PASS();
}

// ---- a pass over a depth written, its transform's fit moved between them (fit-reuse) ---------------------

enum { REFIT_ARRAY = 0x78000, REFIT_VERTICES = 6 };

// a triangle drawn twice (six vertices) at x = s z, w = z from 1.2 to 5 (position F3, colour D3DCOLOR, texture
// coordinate F2: 24 bytes a vertex) at REFIT_ARRAY + `at`, s from s0 to s1 (the nearest and the farthest vertex
// at s0 and halfway, the third at s1)
static void refit_arrays(TGuest *g, uint32_t at, float s0, float s1) {
    static const float zs[3] = {1.2f, 5.0f, 3.1f}, ys[3] = {-0.9f, -3.5f, 2.6f}, ss[3] = {0.0f, 0.5f, 1.0f};
    unsigned v;

    for (v = 0; v < REFIT_VERTICES; v++) {
        uint32_t a = REFIT_ARRAY + at + 24u * v;
        float x = (s0 + (s1 - s0) * ss[v % 3u]) * zs[v % 3u];

        t_w32(g, a, t_f(x));
        t_w32(g, a + 4, t_f(ys[v % 3u]));
        t_w32(g, a + 8, t_f(zs[v % 3u]));
        t_w32(g, a + 12, 0xFF0000FFu);
        t_w32(g, a + 16, 0);
        t_w32(g, a + 20, 0);
    }
}

static void refit_draw(TGuest *g, uint32_t at) {
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_FORMAT, 24u << 8 | 3u << 4 | WL_NV2A_VTX_F);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET, REFIT_ARRAY + at);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_FORMAT + 4 * 3, 24u << 8 | 4u << 4 | WL_NV2A_VTX_UB_D3D);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET + 4 * 3, REFIT_ARRAY + at + 12);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_FORMAT + 4 * 9, 24u << 8 | 2u << 4 | WL_NV2A_VTX_F);
    t_m1(g, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET + 4 * 9, REFIT_ARRAY + at + 16);
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    t_m1(g, WL_NV2A_K_DRAW_ARRAYS, (uint32_t)(REFIT_VERTICES - 1) << 24);
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, 0);
}

// The white ship (press_14 on the console) in five draws: a draw of another transform keeps the camera's slope; then
// four of one transform whose depth is not a + b / w alone (its z leans with x: z' = K x + A z + B), each of
// its draws' vertices at nearly one x / z: the first fitted with the camera's slope (spanning too little, a
// narrow fit), the base pass (writing the depth) within NARROW_TOLERANCE of it, a draw 1.5 tolerances off it,
// and a pass over the base pass's vertices by another program computing the same position (z EQUAL, no depth
// write, blue added). The third draw makes the fit again (its own, exact) and the pass's transform shares that
// one: before fit-reuse the pass failed z over all of its pixels; now it takes the base pass's fit, its vertices'
// and transform's (fit_writer_pass)
static int refit_frame(const char *dir, WlNv2aGxStats *stats, WlGxSoftDraw *pass) {
    // the clip program with its instructions in another order: the same position
    static const uint32_t clip_again[][4] = {
        {0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000}, // dp4 r12.w, v0, c[3]
        {0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000}, // dp4 r12.z, v0, c[2]
        {0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000}, // dp4 r12.x, v0, c[0]
        {0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000}, // dp4 r12.y, v0, c[1]
        {0x00000000, 0x0600001B, 0x003603FF, 0x10180000}, // ircc r1.x, r12.w
        {0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000}, // mul r12.xyz, r12, r1.x
        {0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000}, // mov r2, c[-37]
        {0x00000000, 0x0087401B, 0xC436186C, 0x9000E800}, // mad oPos.xyz, r12, c[-38], r2
        {0x00000000, 0x0020061B, 0x0836006C, 0x0000F818}, // mov oD0, v3
        {0x00000000, 0x0020121B, 0x0836006C, 0x0000F849}, // mov oT0, v9
    };
    // (the depth's lean K x / z over the draws' x / z: NARROW_TOLERANCE, 512 steps of 2^24, a 0.305 of x / z)
    const float k = 1.0e-4f, narrow = 512.0f / 16777216.0f / k;
    TGuest g;

    wl_nv2a_gx_set_switches(dir);
    if (pixel_device(&g) == NULL) {
        wl_nv2a_gx_set_switches("sd:/nv2a_refit_none");
        return 0;
    }
    white_texture(&g);
    f_perspective(&g);
    f_clear(&g, 0xFF000000u);
    refit_arrays(&g, 0xC00, -0.5f, -0.4f);
    refit_arrays(&g, 0, 0.1f, 0.1f + 0.1f * narrow);
    refit_arrays(&g, 0x400, 0.1f + 0.65f * narrow, 0.1f + 0.95f * narrow);
    refit_arrays(&g, 0x800, 0.1f + 1.55f * narrow, 0.1f + 1.55f * narrow);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_TEST_ENABLE, 1);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_FUNC, WL_NV2A_FUNC_LEQUAL);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_MASK, 0);
    // (near 0.1, far 100; the camera's slope from a draw of the transform without the lean)
    f_constant(&g, 98, 0, 0, 100.0f / 99.9f, -10.0f / 99.9f);
    refit_draw(&g, 0xC00);
    f_constant(&g, 98, k, 0, 100.0f / 99.9f, -10.0f / 99.9f);
    refit_draw(&g, 0);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_MASK, 1);
    refit_draw(&g, 0x400);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_MASK, 0);
    refit_draw(&g, 0x800);
    f_program(&g, 40, clip_again, 10);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_FUNC, WL_NV2A_FUNC_EQUAL);
    t_m1(&g, WL_NV2A_K_SET_BLEND_ENABLE, 1);
    t_m1(&g, WL_NV2A_K_SET_BLEND_FUNC_SFACTOR, WL_NV2A_BLEND_ONE);
    t_m1(&g, WL_NV2A_K_SET_BLEND_FUNC_DFACTOR, WL_NV2A_BLEND_ONE);
    t_m1(&g, WL_NV2A_K_SET_BLEND_EQUATION, WL_NV2A_BLEND_EQ_ADD);
    refit_draw(&g, 0x400);
    t_kick(&g);
    *pass = g_last_draw;
    wl_nv2a_gx_stats(g_gx, stats);
    pixel_done(&g);
    wl_nv2a_gx_set_switches("sd:/nv2a_refit_none");
    return 1;
}

TEST a_pass_over_a_depth_written_keeps_its_fit_when_the_transform_is_fitted_again(void) {
    WlNv2aGxStats stats, old_stats;
    WlGxSoftDraw pass, old_pass;

    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_refit_old/fitreuseold", "", 0));
    ASSERT(refit_frame("sd:/nv2a_refit_old", &old_stats, &old_pass));
    ASSERT(refit_frame("sd:/nv2a_refit_none", &stats, &pass));
    // (fitreuseold, as before: the pass drawn with the fit made again, failing z all over)
    ASSERT(old_pass.pixels > 2000u);
    ASSERT(old_pass.z_failed * 10u > old_pass.pixels * 9u);
    ASSERT_EQ(1u, old_stats.fits_writer);
    ASSERT_EQ(1u, old_stats.fits_writer_differ);
    ASSERT_EQ(0u, old_stats.fits_pass_alone);
    ASSERT_EQ(3u, old_stats.fits_made);
    // now: the pass meets the depth written everywhere, the fits made as before (counted the same)
    ASSERT_EQ(old_pass.pixels, pass.pixels);
    ASSERT_EQ(0u, pass.z_failed);
    ASSERT_EQ(pass.pixels, pass.written);
    ASSERT_EQ(1u, stats.fits_writer);
    ASSERT_EQ(1u, stats.fits_writer_differ);
    ASSERT_EQ(0u, stats.fits_pass_alone);
    ASSERT_EQ(3u, stats.fits_made);
    ASSERT_EQ(old_stats.fits_shared, stats.fits_shared);
    PASS();
}

SUITE(pixels_suite) {
    RUN_TEST(console_suite_on_the_software_gx);
    RUN_TEST(textured_quad_through_the_combiners);
    RUN_TEST(depth_test_keeps_the_nearer);
    RUN_TEST(occlusion_queries_count_the_pixels_that_pass_the_depth_test);
    RUN_TEST(two_combiner_stages_with_their_constants);
    RUN_TEST(alpha_blending);
    RUN_TEST(blending_by_max_keeps_the_brighter_channel);
    RUN_TEST(a_max_draw_cut_by_the_clip_keeps_the_brighter_channel);
    RUN_TEST(perspective_triangle);
    RUN_TEST(direct3d_culling_keeps_quads_wound_clockwise_on_the_screen);
    RUN_TEST(a_final_product_with_every_register_held_is_drawn);
    RUN_TEST(a_second_pass_over_the_same_geometry_passes_lequal);
    RUN_TEST(a_second_pass_after_other_projections_passes_lequal);
    RUN_TEST(a_pass_over_a_depth_written_keeps_its_fit_when_the_transform_is_fitted_again);
    RUN_TEST(a_picture_shown_is_sampled_the_next_frame);
    RUN_TEST(capture_replays_to_the_same_pixels);
    RUN_TEST(arrays_through_the_transform_unit_land_as_on_the_processor);
    RUN_TEST(a_light_dot_product_is_lit_by_the_transform_unit_as_on_the_processor);
    RUN_TEST(a_light_dot_product_of_an_input_not_of_unit_length_is_left_to_the_processor);
    RUN_TEST(screen_space_depths_beyond_the_range_are_clamped_on_the_transform_unit_too);
    RUN_TEST(a_second_pass_by_the_processor_passes_over_the_transform_units_depths);
    RUN_TEST(arrays_kept_for_gx_to_index_draw_to_the_bit);
    RUN_TEST(a_specular_colour_from_the_arrays_reaches_its_channel);
    RUN_TEST(made_slots_of_each_draws_size_index_right);
    RUN_TEST(made_ring_leaves_the_flush_strips_lines_alone);
    RUN_TEST(a_projective_coordinate_is_divided_at_each_pixel);
    RUN_TEST(a_picture_drawn_narrow_lands_in_its_columns);
    RUN_TEST(the_draw_after_a_lift_keeps_its_viewport);
    RUN_TEST(the_lift_leaves_nothing_the_next_draw_reads);
    RUN_TEST(a_decal_marked_in_the_stencil_is_kept_off_the_pass_after_it);
}

// (last) every primitive the suite sent, read back from the FIFO writer's bytes as GX's command processor
// reads them (host/gx_fifo_check_host.h): no desync, no vertex read otherwise than the host drew it
TEST the_fifo_reads_as_gx_reads_it(void) {
    const WlGxFifoCheck *r = wl_host_gx_fifo_check_result();

    if (r->desyncs + r->mismatches != 0) {
        fprintf(stderr, "FIFO check: %u desyncs, %u primitives read otherwise; the first: %s\n", (unsigned)r->desyncs,
                (unsigned)r->mismatches, r->first);
    }
    ASSERT(r->primitives != 0);
    ASSERT_EQ(0u, r->desyncs);
    ASSERT_EQ(0u, r->mismatches);
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    wl_host_gx_fifo_check(true);
    RUN_SUITE(pixels_suite);
    RUN_TEST(the_fifo_reads_as_gx_reads_it);
    GREATEST_MAIN_END();
}
