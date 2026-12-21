// SPDX-License-Identifier: MIT
// xbox/gpu/nv2a_fallback: each draw the title asks for classified once by what the GX backend did with it (drawn,
// skipped by reason, lost), frame by frame, the kinds adding up to the draws asked; the fallbacks' counters taken
// on their paths and named in the frame's "why" line; the flight record's K line; the kinds off with nokinds.
// Synthetic push buffers on the host's recorder of wl/platform's direct GX layer.
#include <stdio.h>
#include <string.h>

#include "greatest.h"
#include "nv2a_test_util.h"
#include "nv2a_frames.h"
#include "wl/platform/gx_fallback.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/host/gx_host.h"
#include "wl/platform/host/tev_host.h"
#include "xbox/gpu/nv2a_fallback.h"
#include "xbox/gpu/nv2a_flight.h"
#include "xbox/gpu/nv2a_gx.h"

static WlNv2aGx *g_gx;

static WlNv2a *device(TGuest *g) {
    WlNv2aBackend backend;

    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_host_tev_reset();
    wl_host_gx_clear_counters();
    wl_nv2a_fb_reset();
    wl_nv2a_kinds_setup(false, false);
    g_gx = wl_nv2a_gx_create(NULL);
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

static void done(TGuest *g) {
    wl_nv2a_gx_destroy(g_gx);
    g_gx = NULL;
    t_destroy(g);
    wl_gx_shutdown();
}

static void triangle(TGuest *g) {
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, WL_NV2A_PRIM_TRIANGLES);
    f_vertex(g, 0, 0, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(g, 10, 0, 0, 1, 0, 0, 0xFFFFFFFFu);
    f_vertex(g, 0, 10, 0, 1, 0, 0, 0xFFFFFFFFu);
    t_m1(g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(g);
}

static void frame_end(TGuest *g) {
    t_m1(g, WL_NV2A_K_FLIP_INCREMENT_WRITE, 0);
    t_kick(g);
}

TEST every_draw_has_one_kind_and_they_add_up(void) {
    TGuest g;
    uint32_t k[WL_NV2A_KINDS];
    char line[512];

    ASSERT(device(&g) != NULL);
    ASSERT(wl_nv2a_kinds_on);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    triangle(&g); // drawn
    triangle(&g); // drawn
    // writes nothing and counts nothing: skipped, unwritten
    t_m1(&g, WL_NV2A_K_SET_COLOR_MASK, 0);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_MASK, 0);
    triangle(&g);
    // with the stencil test, writing the stencil alone: skipped, stencil-only
    t_m1(&g, WL_NV2A_K_SET_STENCIL_TEST_ENABLE, 1);
    triangle(&g);
    t_m1(&g, WL_NV2A_K_SET_STENCIL_TEST_ENABLE, 0);
    t_m1(&g, WL_NV2A_K_SET_COLOR_MASK, 0x01010101u);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_MASK, 1);
    frame_end(&g);
    wl_nv2a_kinds_last(k);
    ASSERT_EQ(4u, k[WL_NV2A_KIND_ASKED]);
    ASSERT_EQ(2u, k[WL_NV2A_KIND_DRAWN]);
    ASSERT_EQ(2u, k[WL_NV2A_KIND_EXACT] + k[WL_NV2A_KIND_APPROX]);
    ASSERT_EQ(2u, k[WL_NV2A_KIND_SKIPPED]);
    ASSERT_EQ(1u, k[WL_NV2A_KIND_SKIP_UNWRITTEN]);
    ASSERT_EQ(1u, k[WL_NV2A_KIND_SKIP_STENCIL_ONLY]);
    ASSERT_EQ(0u, k[WL_NV2A_KIND_LOST]);
    ASSERT_EQ(k[WL_NV2A_KIND_ASKED], k[WL_NV2A_KIND_DRAWN] + k[WL_NV2A_KIND_HIDDEN] + k[WL_NV2A_KIND_COUNTED] +
                                         k[WL_NV2A_KIND_SKIPPED] + k[WL_NV2A_KIND_LOST]);
    // the lines the log and the replay write
    (void)wl_nv2a_kinds_line(0, line, sizeof line);
    ASSERT(strstr(line, "kinds 0 gx ") == line);
    ASSERT(strstr(line, " asked 4 drawn 2 ") != NULL);
    ASSERT(strstr(line, " skipped 2 lost 0") != NULL);
    (void)wl_nv2a_kinds_line(1, line, sizeof line);
    ASSERT(strstr(line, " why: stencil-only 1 unwritten 1") != NULL);
    // the next frame counts from 0, the totals go on
    triangle(&g);
    frame_end(&g);
    wl_nv2a_kinds_last(k);
    ASSERT_EQ(1u, k[WL_NV2A_KIND_ASKED]);
    ASSERT_EQ(1u, k[WL_NV2A_KIND_DRAWN]);
    wl_nv2a_kinds_totals(k);
    ASSERT_EQ(5u, k[WL_NV2A_KIND_ASKED]);
    done(&g);
    PASS();
}

TEST fallbacks_are_counted_on_their_paths_and_named_in_the_frame(void) {
    TGuest g;
    char line[512];
    uint32_t before;

    ASSERT(device(&g) != NULL);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    // a colour mask with red alone: GX writes red, green and blue together
    t_m1(&g, WL_NV2A_K_SET_COLOR_MASK, 0x01010000u);
    triangle(&g);
    ASSERT_EQ(1u, wl_nv2a_fb_counts[WL_NV2A_FB_GX_COLOR_MASK_PART]);
    t_m1(&g, WL_NV2A_K_SET_COLOR_MASK, 0x01010101u);
    // flat shading, which GX has not
    t_m1(&g, WL_NV2A_K_SET_SHADE_MODEL, WL_NV2A_SHADE_FLAT);
    triangle(&g);
    ASSERT_EQ(1u, wl_nv2a_fb_counts[WL_NV2A_FB_STATE_FLAT_SHADE]);
    t_m1(&g, WL_NV2A_K_SET_SHADE_MODEL, WL_NV2A_SHADE_SMOOTH);
    // a begin of no NV2A primitive: its begin/end dropped (no draw asked)
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0x7Fu);
    t_m1(&g, WL_NV2A_K_SET_BEGIN_END, 0);
    t_kick(&g);
    ASSERT_EQ(1u, wl_nv2a_fb_counts[WL_NV2A_FB_KELVIN_PRIMITIVE]);
    frame_end(&g);
    (void)wl_nv2a_kinds_line(1, line, sizeof line);
    ASSERT(strstr(line, "gx.color-mask-part 1") != NULL);
    ASSERT(strstr(line, "state.flat-shade 1") != NULL);
    // wl/platform's counters in the same line: a primitive the direct layer refuses (no vertices)
    before = wl_gx_fb_counts[WL_GX_FB_DIRECT_DRAW_REFUSED];
    wl_gx_direct_primitive_begin(WL_GX_DIRECT_TRIANGLES, 0);
    ASSERT_EQ(before + 1u, wl_gx_fb_counts[WL_GX_FB_DIRECT_DRAW_REFUSED]);
    triangle(&g);
    frame_end(&g);
    (void)wl_nv2a_kinds_line(1, line, sizeof line);
    ASSERT(strstr(line, "gx.direct-draw-refused 1") != NULL);
    done(&g);
    PASS();
}

TEST the_flight_record_keeps_each_frames_kinds(void) {
    TGuest g;
    const WlNv2aFlightFrame *f;

    wl_nv2a_flight_start(256, false);
    ASSERT(device(&g) != NULL);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    triangle(&g);
    t_m1(&g, WL_NV2A_K_SET_COLOR_MASK, 0);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_MASK, 0);
    triangle(&g);
    frame_end(&g);
    ASSERT(wl_nv2a_flight_frames_kept() >= 1u);
    f = wl_nv2a_flight_frame_at(wl_nv2a_flight_frames_kept() - 1u);
    ASSERT_EQ(2u, f->kinds[WL_NV2A_KIND_ASKED]);
    ASSERT_EQ(1u, f->kinds[WL_NV2A_KIND_DRAWN]);
    ASSERT_EQ(1u, f->kinds[WL_NV2A_KIND_SKIP_UNWRITTEN]);
    done(&g);
    wl_nv2a_flight_stop();
    PASS();
}

TEST nokinds_leaves_the_draws_unclassified_and_the_counters_on(void) {
    TGuest g;
    uint32_t k[WL_NV2A_KINDS];

    ASSERT(device(&g) != NULL);
    wl_nv2a_kinds_setup(false, true);
    ASSERT_FALSE(wl_nv2a_kinds_on);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    t_m1(&g, WL_NV2A_K_SET_COLOR_MASK, 0x01010000u);
    triangle(&g);
    frame_end(&g);
    wl_nv2a_kinds_totals(k);
    ASSERT_EQ(0u, k[WL_NV2A_KIND_ASKED]);
    ASSERT_EQ(1u, wl_nv2a_fb_counts[WL_NV2A_FB_GX_COLOR_MASK_PART]);
    wl_nv2a_kinds_setup(false, false);
    done(&g);
    PASS();
}

SUITE(fallback_suite) {
    RUN_TEST(every_draw_has_one_kind_and_they_add_up);
    RUN_TEST(fallbacks_are_counted_on_their_paths_and_named_in_the_frame);
    RUN_TEST(the_flight_record_keeps_each_frames_kinds);
    RUN_TEST(nokinds_leaves_the_draws_unclassified_and_the_counters_on);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(fallback_suite);
    GREATEST_MAIN_END();
}
