// SPDX-License-Identifier: MIT
// xbox/gpu/nv2a_gx: the NV2A backend over GX, run on the host's recorder of wl/platform's direct GX
// layer (host/gx_direct_host.h). Synthetic push buffers: a quad in screen space with a texture and
// a combiner program (the vertices as GX gets them, the TEV program applied, the texture bound), a
// draw through a program that divides by w (the perspective projection and (x w, y w, -w)), the
// frame's clear, culling, a stencil draw skipped, and the frame shown when the title finishes it;
// render targets, and a screen blur through the back buffer's depth buffer drawn in one frame. A
// projective coordinate whose q varies sent as (s, t, q) for GX to divide at each pixel. The pixel
// program kept from draw to draw until one of its inputs changes. A texture the guest rewrites drawn
// with its new texels, a stage's GX object kept while its texture is. The camera's depth slope a
// narrow draw borrows, never stale or unchecked.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "nv2a_test_util.h"
#include "nv2a_frames.h"
#include "wl/platform/gx_target.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/host/gx_fifo_check_host.h"
#include "wl/platform/host/gx_host.h"
#include "wl/platform/host/gx_renderer_host.h"
#include "wl/platform/host/tev_host.h"
#include "xbox/gpu/nv2a_gx.h"

static WlNv2aGx *g_gx;

static WlNv2a *gx_device_with(TGuest *g, const WlNv2aGxConfig *cfg) {
    WlNv2aBackend backend;

    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_host_tev_reset();
    wl_host_gx_clear_counters();
    g_gx = wl_nv2a_gx_create(cfg);
    if (g_gx == NULL) {
        return NULL;
    }
    wl_nv2a_gx_backend(g_gx, &backend);
    if (t_create(g, &backend) == NULL) {
        return NULL;
    }
    wl_nv2a_gx_attach(g_gx, g->dev);
    t_setup_3d(g);
    return g->dev;
}

static WlNv2a *gx_device(TGuest *g) {
    return gx_device_with(g, NULL);
}

static void gx_done(TGuest *g) {
    wl_nv2a_gx_destroy(g_gx);
    g_gx = NULL;
    t_destroy(g);
    wl_gx_shutdown();
}

static int near(float a, float b) {
    return fabsf(a - b) < 1e-3f;
}

// A texture stage's alpha kill (XDK 3911 "Alphakill"): TEV stages after the program's make a killed fragment's
// alpha 0 (the texel's alpha compared with 0: GX.pdf 9.5.1 p95), GX's alpha compare discards it (GX.pdf 9.11 p103),
// and the depth is compared after texturing; without an alpha test that fails 0, a stage before them lifts a kept
// fragment's alpha 0 to 1/255. Off again, the program is the combiners' alone
static void kill_quad(TGuest *g) {
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_QUADS);
    f_vertex(g, 100, 100, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(g, 200, 100, 0, 1, 1, 0, 0xFFFFFFFFu);
    f_vertex(g, 200, 200, 0, 1, 1, 1, 0xFFFFFFFFu);
    f_vertex(g, 100, 200, 0, 1, 0, 1, 0xFFFFFFFFu);
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(g);
}

TEST alpha_kill_by_tev_stages_and_the_alpha_compare(void) {
    TGuest g;
    const WlHostGxDirect *d;
    const WlTevStage *last;
    WlNv2aGxStats stats;
    unsigned plain;

    ASSERT(gx_device(&g) != NULL);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    kill_quad(&g);
    d = wl_host_gx_direct();
    ASSERT(wl_host_tev_last() != NULL);
    plain = wl_host_tev_last()->stage_count;
    ASSERT_EQ(WL_GX_ALWAYS, d->alpha_func);
    // the kill on stage 0, no alpha test: the lift, then the kill
    t_m1(&g, WL_NV2A_K_SET_TEXTURE_CONTROL0, 1u << 30 | WL_NV2A_TEXCTL0_ALPHA_KILL);
    kill_quad(&g);
    d = wl_host_gx_direct();
    ASSERT_EQ(plain + 2u, wl_host_tev_last()->stage_count);
    last = &wl_host_tev_last()->stages[plain + 1u];
    ASSERT_EQ(WL_TEV_COMP_A8_GT, last->alpha.op);
    ASSERT_EQ(WL_TEV_CA_TEXA, last->alpha.in[0]);
    ASSERT_EQ(0u, last->texmap);
    ASSERT_EQ(WL_TEV_COMP_A8_EQ, wl_host_tev_last()->stages[plain].alpha.op);
    ASSERT_EQ(WL_GX_GREATER, d->alpha_func);
    ASSERT_EQ(0, d->alpha_ref);
    ASSERT_FALSE(d->z_early);
    // with an alpha test that fails 0 (GREATER 0x40): the kill alone, the title's test
    t_m1(&g, WL_NV2A_K_SET_ALPHA_TEST_ENABLE, 1u);
    t_m1(&g, WL_NV2A_K_SET_ALPHA_FUNC, WL_NV2A_FUNC_NEVER + WL_GX_GREATER);
    t_m1(&g, WL_NV2A_K_SET_ALPHA_REF, 0x40u);
    kill_quad(&g);
    d = wl_host_gx_direct();
    ASSERT_EQ(plain + 1u, wl_host_tev_last()->stage_count);
    ASSERT_EQ(WL_GX_GREATER, d->alpha_func);
    ASSERT_EQ(0x40, d->alpha_ref);
    // off: the combiners' program and the test as they are
    t_m1(&g, WL_NV2A_K_SET_TEXTURE_CONTROL0, 1u << 30);
    t_m1(&g, WL_NV2A_K_SET_ALPHA_TEST_ENABLE, 0u);
    kill_quad(&g);
    d = wl_host_gx_direct();
    ASSERT_EQ(plain, wl_host_tev_last()->stage_count);
    ASSERT_EQ(WL_GX_ALWAYS, d->alpha_func);
    ASSERT(d->z_early);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(2u, stats.alpha_kill_draws);
    ASSERT_EQ(0u, stats.alpha_kill_approximated);
    gx_done(&g);
    PASS();
}

TEST screen_space_quad_with_texture_and_combiners(void) {
    TGuest g;
    const WlHostGxDirect *d;
    WlNv2aGxStats stats;
    ASSERT(gx_device(&g) != NULL);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    // a clear of everything (the frame's start: GX's own clear), then the quad
    t_m1(&g, WL_NV2A_K_SET_COLOR_CLEAR_VALUE, 0xFF204080u);
    t_m1(&g, WL_NV2A_K_SET_ZSTENCIL_CLEAR_VALUE, 0xFFFFFF00u);
    t_m1(&g, WL_NV2A_K_SET_CLEAR_RECT_HORIZONTAL, 639u << 16);
    t_m1(&g, WL_NV2A_K_SET_CLEAR_RECT_VERTICAL, 479u << 16);
    t_m1(&g, WL_NV2A_K_CLEAR_SURFACE, WL_NV2A_CLEAR_COLOR | WL_NV2A_CLEAR_Z | WL_NV2A_CLEAR_STENCIL);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_QUADS);
    f_vertex(&g, 100, 100, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 200, 100, 0, 1, 1, 0, 0xFFFFFFFFu);
    f_vertex(&g, 200, 200, 0, 1, 1, 1, 0xFFFFFFFFu);
    f_vertex(&g, 100, 200, 0, 1, 0, 1, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);

    d = wl_host_gx_direct();
    ASSERT_EQ(WL_GX_DIRECT_QUADS, d->prim);
    ASSERT_EQ(4u, d->count);
    // positions in the hardware's pixels as the viewport offset puts them (nothing added: g_pixel_half); depth 0
    // sent as z - 1
    ASSERT(near(d->vertices[0].position[0], 100.0f));
    ASSERT(near(d->vertices[2].position[1], 200.0f));
    ASSERT(near(d->vertices[0].position[2], -1.0f));
    ASSERT_EQ(255, d->vertices[1].color[0][0]);
    ASSERT(near(d->vertices[2].texcoord[0][0], 1.0f));
    ASSERT(near(d->vertices[3].texcoord[0][1], 1.0f));
    ASSERT(d->orthographic);
    ASSERT(near(d->projection[0][0], 2.0f / 640.0f));
    // the combiners' program on the TEV, reading texture 0 and colour 0; the texture on map 0
    ASSERT(wl_host_tev_last() != NULL);
    ASSERT(wl_host_tev_last()->stage_count >= 1);
    ASSERT(d->textures[0] != NULL);
    ASSERT_EQ(4u, d->textures[0]->width);
    ASSERT(d->layout.texcoords & 1u);
    // (q 1 at every vertex: divided at the vertices, nothing projected)
    ASSERT_EQ(0u, d->layout.texcoords_projected);
    ASSERT(d->layout.colors >= 1);
    ASSERT(d->z_test);
    ASSERT_EQ(WL_GX_LEQUAL, d->z_func);
    // the frame's first full clear was GX's own (no quad), with its colour
    ASSERT_EQ(0x204080FFu, wl_host_gx_state()->clear_rgba);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(1u, stats.draws);
    ASSERT_EQ(0u, stats.quad_clears);
    ASSERT_EQ(0u, stats.programs_unusable);
    // the title finishes the frame: shown
    ASSERT_EQ(0u, wl_host_gx_state()->end_frames);
    t_m1(&g, WL_NV2A_K_FLIP_INCREMENT_WRITE, 0);
    t_kick(&g);
    ASSERT_EQ(1u, wl_host_gx_state()->end_frames);
    gx_done(&g);
    PASS();
}

// an immediate vertex with a four-component coordinate (s, t, 0, q)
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
    t_word(g, t_f(0.0f));
    t_word(g, t_f(1.0f));
}

TEST a_projective_coordinate_whose_q_varies_is_sent_undivided(void) {
    TGuest g;
    const WlHostGxDirect *d;
    WlNv2aGxStats stats;

    ASSERT(gx_device(&g) != NULL);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    projective_vertex(&g, 100, 100, 0, 0.5f, 1);
    projective_vertex(&g, 300, 100, 2, 1, 2);
    projective_vertex(&g, 300, 200, 3, 3, 4);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    d = wl_host_gx_direct();
    ASSERT_EQ(3u, d->count);
    // (the coordinate GX's normal: s, t and q as the program left them, after the position)
    ASSERT_EQ(1u, d->layout.texcoords_projected);
    ASSERT_EQ(0u, d->layout.texcoords & 1u);
    ASSERT(near(d->vertices[1].texcoord[0][0], 2.0f));
    ASSERT(near(d->vertices[1].texcoord[0][1], 1.0f));
    ASSERT(near(d->vertices[1].texcoord_q[0], 2.0f));
    ASSERT(near(d->vertices[2].texcoord_q[0], 4.0f));
    ASSERT_EQ(255, d->vertices[2].color[0][0]);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(1u, stats.projected_draws);
    gx_done(&g);
    PASS();
}

// depth_check: a perspective draw's fit compared with its program's depth at each vertex
TEST depth_check_compares_the_fit_with_the_program(void) {
    TGuest g;
    WlNv2aGxConfig cfg;
    WlNv2aGxDepthCheck c;

    memset(&cfg, 0, sizeof cfg);
    cfg.depth_check = true;
    ASSERT(gx_device_with(&g, &cfg) != NULL);
    f_frame_setup(&g);
    f_perspective(&g);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(&g, 0, 0, 2, 1, 0, 0, 0xFF0000FFu);
    f_vertex(&g, 1, 1, 4, 1, 1, 0, 0xFF0000FFu);
    f_vertex(&g, -1, 1, 4, 1, 0, 1, 0xFF0000FFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT(wl_nv2a_gx_last_depth_check(g_gx, &c));
    ASSERT(c.perspective);
    ASSERT(c.made);
    ASSERT_EQ(3u, c.checked);
    ASSERT(c.nearer * 16777216.0f <= 8.0f);
    ASSERT(c.farther * 16777216.0f <= 8.0f);
    gx_done(&g);
    // (off by default: nothing checked)
    ASSERT(gx_device(&g) != NULL);
    f_frame_setup(&g);
    f_perspective(&g);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(&g, 0, 0, 2, 1, 0, 0, 0xFF0000FFu);
    f_vertex(&g, 1, 1, 4, 1, 1, 0, 0xFF0000FFu);
    f_vertex(&g, -1, 1, 4, 1, 0, 1, 0xFF0000FFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT_FALSE(wl_nv2a_gx_last_depth_check(g_gx, &c));
    gx_done(&g);
    PASS();
}

TEST perspective_draws_send_x_w_y_w_minus_w(void) {
    TGuest g;
    const WlHostGxDirect *d;
    ASSERT(gx_device(&g) != NULL);
    f_frame_setup(&g);
    f_perspective(&g);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(&g, 0, 0, 2, 1, 0, 0, 0xFF0000FFu);
    f_vertex(&g, 1, 1, 4, 1, 1, 0, 0xFF0000FFu);
    f_vertex(&g, -1, 1, 4, 1, 0, 1, 0xFF0000FFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    d = wl_host_gx_direct();
    ASSERT_EQ(WL_GX_DIRECT_TRIANGLES, d->prim);
    ASSERT_FALSE(d->orthographic);
    // (0, 0, 2): clip (0, 0, 1, 2), the screen's middle; sent as pixels times w, -w
    ASSERT(near(d->vertices[0].position[2], -2.0f));
    ASSERT(near(d->vertices[0].position[0] / 2.0f, 320.0f));
    ASSERT(near(d->vertices[0].position[1] / 2.0f, 240.0f));
    // (1, 1, 4): clip (1, 1, 2, 4), at (400, 180)
    ASSERT(near(d->vertices[1].position[0] / 4.0f, 400.0f));
    ASSERT(near(d->vertices[1].position[1] / 4.0f, 180.0f));
    ASSERT_EQ(255, d->vertices[1].color[0][0]);
    // the projection maps (X, Y, -w) back to the screen: x' = 2/W X + Z
    ASSERT(near(d->projection[0][0], 2.0f / 640.0f));
    ASSERT(near(d->projection[0][2], 1.0f));
    ASSERT(near(d->projection[3][2], -1.0f));
    {
        WlNv2aGxStats stats;
        wl_nv2a_gx_stats(g_gx, &stats);
        ASSERT_EQ(1u, stats.perspective_draws);
    }
    gx_done(&g);
    PASS();
}

static void perspective_triangle(TGuest *g) {
    f_perspective(g);
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(g, 0, 0, 2, 1, 0, 0, 0xFF0000FFu);
    f_vertex(g, 1, 1, 4, 1, 1, 0, 0xFF0000FFu);
    f_vertex(g, -1, 1, 4, 1, 0, 1, 0xFF0000FFu);
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(g);
}

// What a capture carries of the backend (WlNv2aBackend's state_save, state_load): the fits kept for the
// transforms, so a replay's first draw of a transform the run had seen shares the run's fit rather than
// making its own; the bytes the same when saved again; another build's (a wrong size) refused
TEST the_backends_fits_go_with_a_capture(void) {
    TGuest g;
    WlNv2aBackend backend;
    WlNv2aGxStats stats;
    uint8_t *saved, *again;
    uint32_t bytes;

    ASSERT(gx_device(&g) != NULL);
    f_frame_setup(&g);
    perspective_triangle(&g);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(1u, stats.fits_made);
    wl_nv2a_gx_backend(g_gx, &backend);
    ASSERT(backend.state_save != NULL && backend.state_load != NULL);
    bytes = backend.state_save(backend.user, NULL, 0);
    ASSERT(bytes > 0u);
    saved = malloc(bytes);
    again = malloc(bytes);
    ASSERT(saved != NULL && again != NULL);
    ASSERT_EQ(bytes, backend.state_save(backend.user, saved, bytes));
    ASSERT_EQ(0u, backend.state_save(backend.user, saved, bytes - 4u)); // (too small: nothing)
    ASSERT_EQ(bytes, backend.state_save(backend.user, saved, bytes));
    gx_done(&g);

    // a fresh backend makes the fit again...
    ASSERT(gx_device(&g) != NULL);
    f_frame_setup(&g);
    perspective_triangle(&g);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(1u, stats.fits_made);
    gx_done(&g);
    // ...one given the state shares it
    ASSERT(gx_device(&g) != NULL);
    wl_nv2a_gx_backend(g_gx, &backend);
    ASSERT_FALSE(backend.state_load(backend.user, saved, bytes - 4u));
    ASSERT(backend.state_load(backend.user, saved, bytes));
    ASSERT_EQ(bytes, backend.state_save(backend.user, again, bytes));
    ASSERT_MEM_EQ(saved, again, bytes);
    f_frame_setup(&g);
    perspective_triangle(&g);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(0u, stats.fits_made);
    ASSERT_EQ(1u, stats.fits_shared);
    gx_done(&g);
    // (not this build's: its header refused, the backend as it was)
    saved[0] ^= 0xFFu;
    ASSERT(gx_device(&g) != NULL);
    wl_nv2a_gx_backend(g_gx, &backend);
    ASSERT_FALSE(backend.state_load(backend.user, saved, bytes));
    gx_done(&g);
    free(saved);
    free(again);
    PASS();
}

TEST culling_by_the_nv2a_rule_and_stencil_skipped(void) {
    TGuest g;
    const WlHostGxDirect *d;
    WlNv2aGxStats stats;
    ASSERT(gx_device(&g) != NULL);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    // front faces CW (clockwise as the screen shows it: positive area in its y-down coordinates,
    // Direct3D's D3DCULL_CCW), back faces culled: the negative-area ones (the host's measure reads
    // 0: GX_CULL_FRONT culls positive area, so GX_CULL_BACK the negative)
    t_m1(&g, WL_NV2A_K_SET_CULL_FACE_ENABLE, 1);
    t_m1(&g, WL_NV2A_K_SET_CULL_FACE, WL_NV2A_CULL_BACK);
    t_m1(&g, WL_NV2A_K_SET_FRONT_FACE, WL_NV2A_FRONT_CW);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(&g, 0, 0, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 10, 0, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 0, 10, 0, 1, 0, 0, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    d = wl_host_gx_direct();
    ASSERT_EQ(WL_GX_CULL_BACK, d->cull);
    t_m1(&g, WL_NV2A_K_SET_FRONT_FACE, WL_NV2A_FRONT_CCW);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(&g, 0, 0, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 10, 0, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 0, 10, 0, 1, 0, 0, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT_EQ(WL_GX_CULL_FRONT, d->cull);
    // a draw with a stencil test GX has no form of (bit 0 set with the depth test: nv2a_stencil.h) that writes
    // colour: drawn as if the test passed
    t_m1(&g, WL_NV2A_K_SET_STENCIL_TEST_ENABLE, 1);
    t_m1(&g, WL_NV2A_K_SET_STENCIL_FUNC, WL_NV2A_FUNC_NOTEQUAL);
    t_m1(&g, WL_NV2A_K_SET_STENCIL_FUNC_REF, 0);
    t_m1(&g, WL_NV2A_K_SET_STENCIL_FUNC_MASK, 1);
    t_m1(&g, WL_NV2A_K_SET_COLOR_MASK, 0x01010101u);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_MASK, 1);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(&g, 0, 0, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 10, 0, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 0, 10, 0, 1, 0, 0, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(3u, stats.draws);
    ASSERT_EQ(1u, stats.stencil_ignored);
    ASSERT_EQ(0u, stats.stencil_skipped);
    // one that writes only the stencil (no colour, no depth): skipped
    t_m1(&g, WL_NV2A_K_SET_COLOR_MASK, 0);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_MASK, 0);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(&g, 0, 0, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 10, 0, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 0, 10, 0, 1, 0, 0, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(3u, stats.draws);
    ASSERT_EQ(1u, stats.stencil_skipped);
    gx_done(&g);
    PASS();
}

TEST partial_clears_are_quads_and_render_targets_take_the_efb(void) {
    TGuest g;
    WlNv2aGxStats stats;
    WlGxTargetStats targets;
    ASSERT(gx_device(&g) != NULL);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    wl_gx_target_stats(&targets, true);
    // a clear of a part: a quad
    t_m1(&g, WL_NV2A_K_SET_COLOR_CLEAR_VALUE, 0xFF000000u);
    t_m1(&g, WL_NV2A_K_SET_CLEAR_RECT_HORIZONTAL, 99u << 16 | 10u);
    t_m1(&g, WL_NV2A_K_SET_CLEAR_RECT_VERTICAL, 99u << 16 | 10u);
    t_m1(&g, WL_NV2A_K_CLEAR_SURFACE, WL_NV2A_CLEAR_COLOR);
    t_kick(&g);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(1u, stats.quad_clears);
    // a clear of the alpha alone (before a fog pass, as Halo's): a quad of the clear's colour that
    // writes the alpha and leaves the colour
    t_m1(&g, WL_NV2A_K_SET_COLOR_CLEAR_VALUE, 0x40102030u);
    t_m1(&g, WL_NV2A_K_CLEAR_SURFACE, WL_NV2A_CLEAR_A);
    t_kick(&g);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(2u, stats.quad_clears);
    {
        const WlHostGxDirect *d = wl_host_gx_direct();
        ASSERT_EQ(WL_GX_DIRECT_TRIANGLES, d->prim);
        ASSERT_EQ(6u, d->count);
        ASSERT(!d->color_update);
        ASSERT(d->alpha_update);
        ASSERT_EQ(WL_GX_BM_NONE, d->blend_mode);
        ASSERT(!d->z_write);
        ASSERT(near(d->vertices[0].position[0], 10.0f));
        ASSERT(near(d->vertices[5].position[1], 100.0f));
        ASSERT_EQ(0x10, d->vertices[0].color[0][0]);
        ASSERT_EQ(0x40, d->vertices[0].color[0][3]);
    }
    // a 128x128 swizzled surface at 0x70000: a render target, its texture then read from the image
    t_m1(&g, WL_NV2A_K_SET_SURFACE_FORMAT,
         WL_NV2A_SURFACE_COLOR_A8R8G8B8 | WL_NV2A_SURFACE_TYPE_SWIZZLE << 8 | 7u << 16 | 7u << 24);
    t_m1(&g, WL_NV2A_K_SET_SURFACE_CLIP_HORIZONTAL, 128u << 16);
    t_m1(&g, WL_NV2A_K_SET_SURFACE_CLIP_VERTICAL, 128u << 16);
    t_m1(&g, WL_NV2A_K_SET_SURFACE_COLOR_OFFSET, 0x70000);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(&g, 0, 0, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 10, 0, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 0, 10, 0, 1, 0, 0, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    // back to the screen, sampling the target's address
    t_m1(&g, WL_NV2A_K_SET_SURFACE_FORMAT,
         WL_NV2A_SURFACE_COLOR_A8R8G8B8 | WL_NV2A_SURFACE_ZETA_Z24S8 << 4 | WL_NV2A_SURFACE_TYPE_PITCH << 8);
    t_m1(&g, WL_NV2A_K_SET_SURFACE_CLIP_HORIZONTAL, 640u << 16);
    t_m1(&g, WL_NV2A_K_SET_SURFACE_CLIP_VERTICAL, 480u << 16);
    t_m1(&g, WL_NV2A_K_SET_SURFACE_COLOR_OFFSET, 0x100000);
    t_m1(&g, WL_NV2A_K_SET_TEXTURE_OFFSET, 0x70000);
    t_m1(&g, WL_NV2A_K_SET_TEXTURE_FORMAT,
         1u | 2u << 4 | (uint32_t)WL_NV2A_TEX_SZ_A8R8G8B8 << 8 | 1u << 16 | 7u << 20 | 7u << 24);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(&g, 0, 0, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 10, 0, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(&g, 0, 10, 0, 1, 0, 0, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(1u, stats.target_draws);
    wl_gx_target_stats(&targets, false);
    ASSERT_EQ(1u, targets.resolves);
    // the texture at the target's address is the target's image (128x128 RGBA8), not converted (the
    // one converted is the grey texture the target's draw read)
    ASSERT(wl_host_gx_direct()->textures[0] != NULL);
    ASSERT_EQ(128u, wl_host_gx_direct()->textures[0]->width);
    {
        WlNv2aTexCacheStats ts;
        wl_nv2a_texcache_stats(wl_nv2a_gx_textures(g_gx), &ts);
        ASSERT_EQ(1u, ts.converted);
    }
    gx_done(&g);
    PASS();
}

// the colour surface 640x480 at `color` (with the back buffer's depth buffer, or none), and a
// texture: the 640x480 linear picture at `texture`
static void blur_pass(TGuest *g, uint32_t color, bool zeta, uint32_t texture) {
    t_m1(g, WL_NV2A_K_SET_SURFACE_FORMAT,
         WL_NV2A_SURFACE_COLOR_A8R8G8B8 | (zeta ? WL_NV2A_SURFACE_ZETA_Z24S8 << 4 : 0u) |
             WL_NV2A_SURFACE_TYPE_PITCH << 8);
    t_m1(g, WL_NV2A_K_SET_SURFACE_COLOR_OFFSET, color);
    t_m1(g, WL_NV2A_K_SET_DEPTH_TEST_ENABLE, zeta ? 1u : 0u);
    t_m1(g, WL_NV2A_K_SET_TEXTURE_OFFSET, texture);
    t_m1(g, WL_NV2A_K_SET_TEXTURE_FORMAT,
         1u | 2u << 4 | (uint32_t)WL_NV2A_TEX_LU_A8R8G8B8 << 8 | 1u << 16);
    t_m1(g, WL_NV2A_K_SET_TEXTURE_CONTROL1, 2560u << 16);
    t_m1(g, WL_NV2A_K_SET_TEXTURE_IMAGE_RECT, 640u << 16 | 480u);
    f_quad(g, 0, 0, 640, 480, 0, 0xFFFFFFFFu);
    t_kick(g);
}

// A blur of the screen (Halo's): the picture drawn, then read as a texture into a surface of the
// screen's size at the back buffer's depth buffer, which is read back into the picture. That
// surface is a render target, not another back buffer (each pass was shown as a frame of its own:
// the flashes of a fade with the blur on), and the picture the first pass reads is the one being
// drawn (its colour parked), not one shown before or the guest's memory.
TEST a_blur_through_the_depth_buffer_is_drawn_in_one_frame(void) {
    TGuest g;
    WlNv2aGxStats stats;
    WlGxTargetStats targets;
    WlNv2aTexCacheStats ts;
    uint32_t w = 0, h = 0, converted;
    ASSERT(gx_device(&g) != NULL);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    wl_gx_target_stats(&targets, true);
    // the picture, with the depth buffer at F_ZETA
    f_clear(&g, 0xFF000000u);
    f_quad(&g, 10, 10, 100, 100, 0.5f, 0xFFFFFFFFu);
    t_kick(&g);
    wl_nv2a_texcache_stats(wl_nv2a_gx_textures(g_gx), &ts);
    converted = ts.converted;
    // the first pass: the picture into the depth buffer's memory
    blur_pass(&g, F_ZETA, false, F_COLOR);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(0u, stats.frames);
    ASSERT_EQ(1u, stats.target_draws);
    ASSERT(wl_gx_target_parked_colour(&w, &h) != NULL);
    ASSERT_EQ(640u, w);
    ASSERT_EQ(480u, h);
    ASSERT(wl_host_gx_direct()->textures[0] != NULL);
    ASSERT_EQ(640u, wl_host_gx_direct()->textures[0]->width);
    ASSERT_EQ((unsigned)WL_GX_TEX_RGBA8, wl_host_gx_direct()->textures[0]->format);
    wl_nv2a_texcache_stats(wl_nv2a_gx_textures(g_gx), &ts);
    ASSERT_EQ(converted, ts.converted);
    // the second: back into the picture, from the target
    blur_pass(&g, F_COLOR, true, F_ZETA);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(0u, stats.frames);
    wl_gx_target_stats(&targets, false);
    ASSERT_EQ(1u, targets.resolves);
    ASSERT_EQ(640u, wl_host_gx_direct()->textures[0]->width);
    wl_nv2a_texcache_stats(wl_nv2a_gx_textures(g_gx), &ts);
    ASSERT_EQ(converted, ts.converted);
    gx_done(&g);
    PASS();
}

// The picture drawn, then a target of a quarter of the screen that takes the EFB with a clear (not known then
// to read the picture: no draw) and reads the picture into itself, the first blur of its size. Returns the
// draw's reads that no park served and the targets that took the EFB again.
static void quarter_blur(TGuest *g, WlNv2aGxStats *stats) {
    f_frame_setup(g);
    f_program(g, 0, f_screen_program, 3);
    f_clear(g, 0xFF000000u);
    f_quad(g, 10, 10, 100, 100, 0.5f, 0xFFFFFFFFu);
    t_kick(g);
    t_m1(g, WL_NV2A_K_SET_SURFACE_FORMAT, WL_NV2A_SURFACE_COLOR_A8R8G8B8 | WL_NV2A_SURFACE_TYPE_PITCH << 8);
    t_m1(g, WL_NV2A_K_SET_SURFACE_CLIP_HORIZONTAL, 320u << 16);
    t_m1(g, WL_NV2A_K_SET_SURFACE_CLIP_VERTICAL, 240u << 16);
    t_m1(g, WL_NV2A_K_SET_SURFACE_PITCH, 1280u << 16 | 1280u);
    t_m1(g, WL_NV2A_K_SET_SURFACE_COLOR_OFFSET, 0x300000);
    t_m1(g, WL_NV2A_K_SET_DEPTH_TEST_ENABLE, 0);
    t_m1(g, WL_NV2A_K_SET_COLOR_CLEAR_VALUE, 0xFF204060u);
    t_m1(g, WL_NV2A_K_SET_CLEAR_RECT_HORIZONTAL, 319u << 16);
    t_m1(g, WL_NV2A_K_SET_CLEAR_RECT_VERTICAL, 239u << 16);
    t_m1(g, WL_NV2A_K_CLEAR_SURFACE, WL_NV2A_CLEAR_COLOR);
    t_m1(g, WL_NV2A_K_SET_TEXTURE_OFFSET, F_COLOR);
    t_m1(g, WL_NV2A_K_SET_TEXTURE_FORMAT, 1u | 2u << 4 | (uint32_t)WL_NV2A_TEX_LU_A8R8G8B8 << 8 | 1u << 16);
    t_m1(g, WL_NV2A_K_SET_TEXTURE_CONTROL1, 2560u << 16);
    t_m1(g, WL_NV2A_K_SET_TEXTURE_IMAGE_RECT, 640u << 16 | 480u);
    f_quad(g, 0, 0, 320, 240, 0, 0xFFFFFFFFu);
    t_kick(g);
    wl_nv2a_gx_stats(g_gx, stats);
}

// A blur target that first takes the EFB with a clear reads the picture at its first draw all the same: the
// EFB taken again at that draw, the picture parked whole (not from its next park on, which left the first
// blur of each size without it for a frame), its clear made again; with the switch noparkretake, unread.
TEST a_target_that_took_the_efb_with_a_clear_reads_the_picture_at_once(void) {
    TGuest g;
    WlNv2aGxStats stats;
    WlGxTargetStats targets;
    uint32_t w = 0, h = 0, clears;

    ASSERT(gx_device(&g) != NULL);
    wl_gx_target_stats(&targets, true);
    quarter_blur(&g, &stats);
    ASSERT_EQ(1u, stats.picture_retakes);
    ASSERT_EQ(0u, stats.screen_reads_unserved);
    ASSERT_EQ(0u, stats.frames);
    ASSERT(wl_gx_target_parked_colour(&w, &h) != NULL);
    ASSERT_EQ(640u, w);
    ASSERT_EQ(480u, h);
    ASSERT(wl_host_gx_direct()->textures[0] != NULL);
    ASSERT_EQ(640u, wl_host_gx_direct()->textures[0]->width);
    // (the target resolved once, as it gave the EFB back; its clear made again)
    wl_gx_target_stats(&targets, false);
    ASSERT_EQ(1u, targets.resolves);
    clears = targets.clears;
    gx_done(&g);

    // the switch noparkretake (a file in the title's folder, here a virtual one): the draw reads no picture
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/nv2a_gx_retake/noparkretake", "", 0));
    wl_nv2a_gx_set_switches("sd:/nv2a_gx_retake");
    ASSERT(gx_device(&g) != NULL);
    wl_gx_target_stats(&targets, true);
    quarter_blur(&g, &stats);
    wl_nv2a_gx_set_switches("sd:/nv2a_gx_none");
    ASSERT_EQ(0u, stats.picture_retakes);
    ASSERT_EQ(1u, stats.screen_reads_unserved);
    wl_gx_target_stats(&targets, false);
    ASSERT_EQ(0u, targets.resolves);
    ASSERT_EQ(clears, targets.clears + 1u);
    gx_done(&g);
    PASS();
}

// a write watch that sees the stores a test says were made: to [g_stored_phys, + g_stored_bytes)
static uint32_t g_watch_stamp, g_stored_phys, g_stored_bytes;

static uint32_t fake_watch(void *user, uint32_t phys, uint32_t bytes) {
    (void)user;
    (void)phys;
    (void)bytes;
    return ++g_watch_stamp;
}

static bool fake_written(void *user, uint32_t phys, uint32_t bytes, uint32_t stamp) {
    (void)user;
    (void)stamp;
    return g_stored_bytes != 0 && phys < g_stored_phys + g_stored_bytes &&
           g_stored_phys < phys + bytes;
}

// a triangle into the 128x128 swizzled A8R8G8B8 surface at 0x70000 (a render target), then the
// back buffer again, its texture stage 0 at 0x70000 in `format` (128x128 swizzled)
static void target_then_screen(TGuest *g, uint32_t format) {
    t_m1(g, WL_NV2A_K_SET_SURFACE_FORMAT,
         WL_NV2A_SURFACE_COLOR_A8R8G8B8 | WL_NV2A_SURFACE_TYPE_SWIZZLE << 8 | 7u << 16 | 7u << 24);
    t_m1(g, WL_NV2A_K_SET_SURFACE_CLIP_HORIZONTAL, 128u << 16);
    t_m1(g, WL_NV2A_K_SET_SURFACE_CLIP_VERTICAL, 128u << 16);
    t_m1(g, WL_NV2A_K_SET_SURFACE_COLOR_OFFSET, 0x70000);
    f_quad(g, 0, 0, 10, 10, 0, 0xFFFFFFFFu);
    t_m1(g, WL_NV2A_K_SET_SURFACE_FORMAT,
         WL_NV2A_SURFACE_COLOR_A8R8G8B8 | WL_NV2A_SURFACE_ZETA_Z24S8 << 4 | WL_NV2A_SURFACE_TYPE_PITCH << 8);
    t_m1(g, WL_NV2A_K_SET_SURFACE_CLIP_HORIZONTAL, 640u << 16);
    t_m1(g, WL_NV2A_K_SET_SURFACE_CLIP_VERTICAL, 480u << 16);
    t_m1(g, WL_NV2A_K_SET_SURFACE_COLOR_OFFSET, F_COLOR);
    f_texture(g, 0x70000, format, 7, 7);
    f_quad(g, 0, 0, 10, 10, 0, 0xFFFFFFFFu);
    t_kick(g);
}

// another draw sampling stage 0 again (its texture's offset changed and put back, so the stages
// are bound anew, as at a frame's start)
static void screen_again(TGuest *g, uint32_t format) {
    t_m1(g, WL_NV2A_K_SET_TEXTURE_OFFSET, F_TEXTURE);
    f_texture(g, 0x70000, format, 7, 7);
    f_quad(g, 20, 20, 30, 30, 0, 0xFFFFFFFFu);
    t_kick(g);
}

// A render target's memory the guest then fills itself (a streamed bitmap, a glyph cache in a
// surface's old memory): with a write watch, the stores make the guest's texels the texture's
// again; until then the target's image is.
TEST a_target_the_guest_stores_to_reads_as_the_guests_texels(void) {
    TGuest g;
    WlNv2aGxConfig cfg;
    WlNv2aGxStats stats;
    WlNv2aTexCacheStats ts;
    uint32_t converted, i;

    memset(&cfg, 0, sizeof cfg);
    cfg.textures.watch = fake_watch;
    cfg.textures.written = fake_written;
    g_stored_bytes = 0;
    ASSERT(gx_device_with(&g, &cfg) != NULL);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    // (the grey texture the target's draw reads is converted, the target's is its image)
    target_then_screen(&g, WL_NV2A_TEX_SZ_A8R8G8B8);
    wl_nv2a_texcache_stats(wl_nv2a_gx_textures(g_gx), &ts);
    converted = ts.converted;
    ASSERT_EQ(128u, wl_host_gx_direct()->textures[0]->width);
    screen_again(&g, WL_NV2A_TEX_SZ_A8R8G8B8);
    wl_nv2a_texcache_stats(wl_nv2a_gx_textures(g_gx), &ts);
    ASSERT_EQ(converted, ts.converted);
    // the guest's stores over part of it
    for (i = 0; i < 64; i++) {
        t_w32(&g, 0x70000 + 4 * i, 0xFF00FF00u);
    }
    g_stored_phys = 0x70000;
    g_stored_bytes = 256;
    screen_again(&g, WL_NV2A_TEX_SZ_A8R8G8B8);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(1u, stats.targets_written);
    wl_nv2a_texcache_stats(wl_nv2a_gx_textures(g_gx), &ts);
    ASSERT_EQ(converted + 1u, ts.converted);
    // drawn again: the target's image again
    g_stored_bytes = 0;
    target_then_screen(&g, WL_NV2A_TEX_SZ_A8R8G8B8);
    wl_nv2a_texcache_stats(wl_nv2a_gx_textures(g_gx), &ts);
    ASSERT_EQ(converted + 1u, ts.converted);
    // a texture of another texel size at its address is not its image
    screen_again(&g, WL_NV2A_TEX_SZ_R5G6B5);
    wl_nv2a_texcache_stats(wl_nv2a_gx_textures(g_gx), &ts);
    ASSERT_EQ(converted + 2u, ts.converted);
    gx_done(&g);
    PASS();
}

// a quad sampling F_TEXTURE (its offset sent again: the stages bound anew), in the frame open
static void texture_quad(TGuest *g, float x) {
    t_m1(g, WL_NV2A_K_SET_TEXTURE_OFFSET, F_TEXTURE2);
    f_texture(g, F_TEXTURE, WL_NV2A_TEX_SZ_A8R8G8B8, 2, 2);
    f_quad(g, x, 0, x + 10, 10, 0, 0xFFFFFFFFu);
    t_kick(g);
}

// the red of the first texel of map 0's image (RGBA8's tiles: A and R pairs first)
static uint8_t map0_red(void) {
    const uint8_t *image = wl_host_gx_tex_image(wl_host_gx_direct()->textures[0]);

    return image != NULL ? image[1] : 0u;
}

static void texture_stored(TGuest *g, uint32_t argb) {
    unsigned i;

    for (i = 0; i < 16; i++) {
        t_w32(g, F_TEXTURE + 4 * i, argb);
    }
    g_stored_phys = F_TEXTURE;
    g_stored_bytes = 64;
}

static void frame_shown(TGuest *g) {
    t_m1(g, WL_NV2A_K_FLIP_INCREMENT_WRITE, 0);
    t_kick(g);
    g_stored_bytes = 0;
}

// A texture the guest rewrites (a glyph cache): with a write watch, checked at its first use in
// each frame, and once found changed at every use, so a store between two draws of one frame is
// drawn by the second. A stage bound again to a texture as it was keeps its GX object (not made
// again), and keeps it also when the texels are made again where they were (GX's texture cache
// emptied instead); one made again into a new image (the old one still read by the frame's draws)
// gets a new object.
TEST a_texture_the_guest_rewrites_is_drawn_with_its_new_texels(void) {
    TGuest g;
    WlNv2aGxConfig cfg;
    WlNv2aGxStats stats;
    const void *image;
    uint32_t kept, invalidates;

    memset(&cfg, 0, sizeof cfg);
    cfg.textures.watch = fake_watch;
    cfg.textures.written = fake_written;
    g_stored_bytes = 0;
    ASSERT(gx_device_with(&g, &cfg) != NULL);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    texture_quad(&g, 0);
    ASSERT_EQ(0x80u, map0_red());
    image = wl_host_gx_tex_image(wl_host_gx_direct()->textures[0]);
    wl_nv2a_gx_stats(g_gx, &stats);
    kept = stats.texture_objects_kept;
    texture_quad(&g, 20);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(kept + 1u, stats.texture_objects_kept);
    // stored to after its first use in the frame: drawn as it was until the next frame
    texture_stored(&g, 0xFFFF0000u);
    frame_shown(&g);
    g_stored_bytes = 64;
    invalidates = wl_host_gx_direct()->invalidates;
    texture_quad(&g, 0);
    // (made again where it was: the same image and object, GX's texture cache emptied)
    ASSERT_EQ(0xFFu, map0_red());
    ASSERT_EQ(image, wl_host_gx_tex_image(wl_host_gx_direct()->textures[0]));
    ASSERT(wl_host_gx_direct()->invalidates > invalidates);
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(kept + 2u, stats.texture_objects_kept);
    // found changed once: checked at every use, a store between two draws of a frame drawn
    texture_stored(&g, 0xFF400000u);
    texture_quad(&g, 20);
    ASSERT_EQ(0x40u, map0_red());
    ASSERT(wl_host_gx_tex_image(wl_host_gx_direct()->textures[0]) != image);
    // and not made again while nothing is stored
    g_stored_bytes = 0;
    image = wl_host_gx_tex_image(wl_host_gx_direct()->textures[0]);
    wl_nv2a_gx_stats(g_gx, &stats);
    kept = stats.texture_objects_kept;
    texture_quad(&g, 40);
    ASSERT_EQ(0x40u, map0_red());
    ASSERT_EQ(image, wl_host_gx_tex_image(wl_host_gx_direct()->textures[0]));
    wl_nv2a_gx_stats(g_gx, &stats);
    ASSERT_EQ(kept + 1u, stats.texture_objects_kept);
    gx_done(&g);
    PASS();
}

// whether the last draw's pixel program reads a texture's alpha
static bool program_reads_texture_alpha(void) {
    bool used = false;
    const WlXboxPshProgram *p = wl_nv2a_gx_last_program(g_gx, &used);
    unsigned i, j;

    for (i = 0; p != NULL && i < p->tev.stage_count; i++) {
        for (j = 0; j < 4; j++) {
            if (p->tev.stages[i].alpha.in[j] == WL_TEV_CA_TEXA ||
                p->tev.stages[i].color.in[j] == WL_TEV_CC_TEXA) {
                return true;
            }
        }
    }
    return false;
}

// A target's image read through an X8R8G8B8 texture has 1 for its alpha (the NV2A's), not the
// EFB's alpha; through an A8R8G8B8 one, the image's alpha.
TEST a_target_read_as_x8r8g8b8_has_no_alpha(void) {
    TGuest g;

    ASSERT(gx_device(&g) != NULL);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    target_then_screen(&g, WL_NV2A_TEX_SZ_A8R8G8B8);
    ASSERT(program_reads_texture_alpha());
    screen_again(&g, WL_NV2A_TEX_SZ_X8R8G8B8);
    ASSERT_FALSE(program_reads_texture_alpha());
    ASSERT_EQ(128u, wl_host_gx_direct()->textures[0]->width);
    gx_done(&g);
    PASS();
}

// a draw's pixel program, made again (a lookup and the TEV applied) only when what it is made from
// changed: kept through a change of blending and of a texture read as the last was; made for each
// change of a combiner, a constant, the fog, a texture read otherwise (colour alone)
static uint32_t g_applies, g_kept;

static int pixel_program_made(TGuest *g) {
    WlNv2aGxStats stats;
    uint32_t applies;
    int made;

    f_quad(g, 20, 20, 30, 30, 0, 0xFFFFFFFFu);
    t_kick(g);
    wl_nv2a_gx_stats(g_gx, &stats);
    applies = wl_host_tev_applies();
    made = applies != g_applies ? 1 : stats.combiners_kept != g_kept ? 0 : -1;
    g_applies = applies;
    g_kept = stats.combiners_kept;
    return made;
}

TEST the_pixel_program_is_made_again_only_when_its_inputs_change(void) {
    TGuest g;
    const WlXboxPshProgram *program;
    bool used;

    ASSERT(gx_device(&g) != NULL);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    f_combiner_two_stages(&g, 0x80402010u, 0x10101010u);
    g_applies = 0;
    g_kept = 0;
    ASSERT_EQ(1, pixel_program_made(&g));
    ASSERT_EQ(0, pixel_program_made(&g));
    t_m1(&g, WL_NV2A_K_SET_BLEND_ENABLE, 1);
    ASSERT_EQ(0, pixel_program_made(&g));
    // another texture of the same format: bound, the program kept
    t_m1(&g, WL_NV2A_K_SET_TEXTURE_OFFSET, F_TEXTURE + 0x1000u);
    ASSERT_EQ(0, pixel_program_made(&g));
    program = wl_nv2a_gx_last_program(g_gx, &used);
    ASSERT(program != NULL && used);
    t_m1(&g, WL_NV2A_K_SET_COMBINER_FACTOR0, 0x80402011u);
    ASSERT_EQ(1, pixel_program_made(&g));
    t_m1(&g, WL_NV2A_K_SET_COMBINER_COLOR_ICW + 4, 0x0C200403u);
    ASSERT_EQ(1, pixel_program_made(&g));
    t_m1(&g, WL_NV2A_K_SET_FOG_ENABLE, 1);
    ASSERT_EQ(1, pixel_program_made(&g));
    t_m1(&g, WL_NV2A_K_SET_FOG_COLOR, 0x00102030u);
    ASSERT_EQ(1, pixel_program_made(&g));
    t_m1(&g, WL_NV2A_K_SET_TEXTURE_FORMAT,
         1u | 2u << 4 | WL_NV2A_TEX_SZ_Y8 << 8 | 1u << 16 | 2u << 20 | 2u << 24);
    ASSERT_EQ(1, pixel_program_made(&g));
    ASSERT_EQ(0, pixel_program_made(&g));
    gx_done(&g);
    PASS();
}

// The camera's depth slope a draw borrows when its vertices span too little depth to set one (a10's
// captain): kept only from a fit that holds for vertices spread in depth (never the canonical
// points' alone, nor vertices at one depth), and taken only in the frame it was kept in or the next,
// in its target and depth range, and only when it holds for the draw's vertices within 512 of the depth's steps.
static void slope_points(float near_w, float far_w, float a, float b, float *inverse_w, float *depth) {
    unsigned i;

    for (i = 0; i < 6u; i++) {
        float w = near_w + (far_w - near_w) * (float)i / 5.0f;

        inverse_w[i] = 1.0f / w;
        depth[i] = a + b * inverse_w[i];
    }
}

TEST a_stale_or_unchecked_camera_slope_is_not_taken(void) {
    // the camera: near 0.1, far 1000
    const float A = 1000.0f / 999.9f, B = -100.0f / 999.9f, depth_max = 16777215.0f;
    float wide_w[6], wide_d[6], narrow_w[6], narrow_d[6], a = 0.0f, b = 0.0f;
    WlNv2aGxSlope slope;

    memset(&slope, 0, sizeof slope);
    slope_points(2.0f, 200.0f, A, B, wide_w, wide_d);
    // (a skinned model's head: w 50 .. 50.004, a small depth offset of its own)
    slope_points(50.0f, 50.004f, A + 1.0e-6f, B, narrow_w, narrow_d);
    // a fit of the canonical points alone (no vertex), of vertices at one depth, or one that misses
    // its vertices: not kept
    ASSERT_FALSE(wl_nv2a_gx_slope_keep(&slope, A, B, wide_w, wide_d, 0, depth_max, 7, 0x1000u));
    ASSERT_FALSE(wl_nv2a_gx_slope_keep(&slope, A, 0.5f * B, narrow_w, narrow_d, 6, depth_max, 7, 0x1000u));
    ASSERT_FALSE(wl_nv2a_gx_slope_keep(&slope, A + 1.0e-4f, B, wide_w, wide_d, 6, depth_max, 7, 0x1000u));
    ASSERT_FALSE(slope.known);
    ASSERT_FALSE(wl_nv2a_gx_slope_offset(&slope, narrow_w, narrow_d, 6, depth_max, 7, 0x1000u, &a, &b));
    // the camera's fit over vertices spread in depth: kept, and taken by the narrow draw
    ASSERT(wl_nv2a_gx_slope_keep(&slope, A, B, wide_w, wide_d, 6, depth_max, 7, 0x1000u));
    ASSERT(wl_nv2a_gx_slope_offset(&slope, narrow_w, narrow_d, 6, depth_max, 7, 0x1000u, &a, &b));
    ASSERT_EQ(B, b);
    ASSERT(fabsf(a - (A + 1.0e-6f)) < 1.0e-6f);
    // in the next frame (before the camera's first fit in it) still taken; a frame later, in another
    // target, or with another depth range: stale, not taken
    ASSERT(wl_nv2a_gx_slope_offset(&slope, narrow_w, narrow_d, 6, depth_max, 8, 0x1000u, &a, &b));
    ASSERT_FALSE(wl_nv2a_gx_slope_offset(&slope, narrow_w, narrow_d, 6, depth_max, 9, 0x1000u, &a, &b));
    ASSERT_FALSE(wl_nv2a_gx_slope_offset(&slope, narrow_w, narrow_d, 6, depth_max, 7, 0x2000u, &a, &b));
    ASSERT_FALSE(wl_nv2a_gx_slope_offset(&slope, narrow_w, narrow_d, 6, 65535.0f, 7, 0x1000u, &a, &b));
    // no vertex, or vertices of another projection that it misses by more than 512 steps: not taken
    ASSERT_FALSE(wl_nv2a_gx_slope_offset(&slope, narrow_w, narrow_d, 0, depth_max, 7, 0x1000u, &a, &b));
    slope_points(40.0f, 50.0f, A, 2.0f * B, narrow_w, narrow_d);
    ASSERT_FALSE(wl_nv2a_gx_slope_offset(&slope, narrow_w, narrow_d, 6, depth_max, 7, 0x1000u, &a, &b));
    PASS();
}

// the approximated draws' reasons, the most first, as the status line and the replay give them
TEST the_approximations_are_named_by_count(void) {
    static WlNv2aGxStats stats;
    char out[160];
    unsigned length;

    memset(&stats, 0, sizeof stats);
    wl_nv2a_gx_approx_top(&stats, 3, out, sizeof out);
    ASSERT_STR_EQ("none", out);
    stats.approx_why[WL_XBOX_PSH_APPROX_DOT_REGISTER] = 5;
    stats.approx_why[WL_NV2A_GX_APPROX_BLEND_MINMAX] = 7;
    stats.approx_why[WL_XBOX_PSH_APPROX_SIGNED_CLAMPED] = 3;
    length = wl_nv2a_gx_approx_top(&stats, 2, out, sizeof out);
    ASSERT_STR_EQ("7 blending by min or max, 5 a dot product of a register", out);
    ASSERT_EQ((unsigned)strlen(out), length);
    wl_nv2a_gx_approx_top(&stats, WL_NV2A_GX_APPROX_WHYS, out, sizeof out);
    ASSERT_STR_EQ("7 blending by min or max, 5 a dot product of a register, 3 a signed value clamped to 0", out);
    // (cut short, terminated)
    length = wl_nv2a_gx_approx_top(&stats, 3, out, 12);
    ASSERT_EQ(11u, length);
    ASSERT_EQ(11u, (unsigned)strlen(out));
    ASSERT_STR_EQ("combiners beyond GX", wl_nv2a_gx_approx_name(WL_NV2A_GX_APPROX_BEYOND));
    ASSERT_STR_EQ("?", wl_nv2a_gx_approx_name(WL_NV2A_GX_APPROX_WHYS));
    PASS();
}

SUITE(gx_suite) {
    RUN_TEST(screen_space_quad_with_texture_and_combiners);
    RUN_TEST(alpha_kill_by_tev_stages_and_the_alpha_compare);
    RUN_TEST(a_projective_coordinate_whose_q_varies_is_sent_undivided);
    RUN_TEST(perspective_draws_send_x_w_y_w_minus_w);
    RUN_TEST(the_backends_fits_go_with_a_capture);
    RUN_TEST(depth_check_compares_the_fit_with_the_program);
    RUN_TEST(culling_by_the_nv2a_rule_and_stencil_skipped);
    RUN_TEST(partial_clears_are_quads_and_render_targets_take_the_efb);
    RUN_TEST(a_blur_through_the_depth_buffer_is_drawn_in_one_frame);
    RUN_TEST(a_target_that_took_the_efb_with_a_clear_reads_the_picture_at_once);
    RUN_TEST(a_target_the_guest_stores_to_reads_as_the_guests_texels);
    RUN_TEST(a_texture_the_guest_rewrites_is_drawn_with_its_new_texels);
    RUN_TEST(a_target_read_as_x8r8g8b8_has_no_alpha);
    RUN_TEST(the_pixel_program_is_made_again_only_when_its_inputs_change);
    RUN_TEST(a_stale_or_unchecked_camera_slope_is_not_taken);
    RUN_TEST(the_approximations_are_named_by_count);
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
    RUN_SUITE(gx_suite);
    RUN_TEST(the_fifo_reads_as_gx_reads_it);
    GREATEST_MAIN_END();
}
