// SPDX-License-Identifier: MIT
// The draw watch (xbox/gpu/nv2a_drawwatch.h): a NaN, an infinity and a far vertex each a fault with its draw; the
// guard band and the eye's back counted alone; the box of made words (perspective and pixels) and of model-space
// words through the matrix; a still draw's one-frame jump and gap found, a moving draw's motion and a whole frame
// drawn otherwise not faults; the arrays' sampled positions; the faults told to the listener; off costs nothing.
#include <math.h>
#include <string.h>

#include "greatest.h"
#include "wl/base/endian.h"
#include "wl/platform/fault_note.h"
#include "xbox/gpu/nv2a_drawwatch.h"

static uint32_t g_heard[WL_FAULT_SOURCES][WL_NV2A_DW_KINDS];
static uint32_t g_heard_draw;

static void on_fault(WlFaultSource source, unsigned kind, uint32_t draw, const char *what) {
    (void)what;
    if ((unsigned)source < WL_FAULT_SOURCES && kind < WL_NV2A_DW_KINDS) {
        g_heard[source][kind]++;
        g_heard_draw = draw;
    }
}

static void start(void) {
    memset(g_heard, 0, sizeof g_heard);
    wl_fault_note_set(on_fault);
    wl_nv2a_drawwatch_start(true);
}

static uint32_t fw(float f) {
    uint32_t w;
    memcpy(&w, &f, 4);
    return w;
}

// a batch of `n` vertices of words (x, y, z) each
static void batch(const float (*v)[3], uint32_t n, bool perspective, const float (*model)[4]) {
    uint32_t words[64][3];
    for (uint32_t i = 0; i < n; i++) {
        words[i][0] = fw(v[i][0]);
        words[i][1] = fw(v[i][1]);
        words[i][2] = fw(v[i][2]);
    }
    WL_NV2A_DRAWWATCH_BATCH(n, words[v_], perspective, model);
}

// a quad drawn in pixels at x, y (w x h), as draw `serial` with vertex program `vsh`
static void quad(uint32_t serial, uint32_t vsh, float x, float y, float w, float h) {
    const float v[4][3] = {{x, y, -0.5f}, {x + w, y, -0.5f}, {x + w, y + h, -0.5f}, {x, y + h, -0.5f}};
    wl_nv2a_drawwatch_draw(serial, 7, 4, vsh, NULL, 640, 480);
    batch(v, 4, false, NULL);
}

TEST nonfinite_and_far_positions_are_faults(void) {
    WlNv2aDrawwatchCounts c;
    start();
    // (perspective words: x w, y w, -w)
    const float ok[3][3] = {{100.0f, 100.0f, -1.0f}, {200.0f, 100.0f, -1.0f}, {150.0f, 300.0f, -2.0f}};
    wl_nv2a_drawwatch_draw(1, 5, 3, 9, NULL, 640, 480);
    batch(ok, 3, true, NULL);
    const float bad[3][3] = {{NAN, 1.0f, -1.0f}, {INFINITY, 1.0f, -1.0f}, {1.0f, 2.0f, -1.0f}};
    wl_nv2a_drawwatch_draw(2, 5, 3, 9, NULL, 640, 480);
    batch(bad, 3, true, NULL);
    const float far[3][3] = {{1.0e6f, 1.0f, -1.0f}, {1.0f, 1.0f, -1.0f}, {2.0f, 2.0f, -1.0f}};
    wl_nv2a_drawwatch_draw(3, 5, 3, 9, NULL, 640, 480);
    batch(far, 3, true, NULL);
    // the guard band (x 1000 past 1.5 surfaces) and the eye's back (w -1) counted alone
    const float edge[3][3] = {{1000.0f, 10.0f, -1.0f}, {5.0f, 5.0f, 1.0f}, {10.0f, 10.0f, -1.0f}};
    wl_nv2a_drawwatch_draw(4, 5, 3, 9, NULL, 640, 480);
    batch(edge, 3, true, NULL);
    wl_nv2a_drawwatch_frame();
    wl_nv2a_drawwatch_counts(&c);
    ASSERT_EQ(1u, c.faults[WL_NV2A_DW_NONFINITE]);
    ASSERT_EQ(2u, c.nonfinite);
    ASSERT_EQ(1u, c.faults[WL_NV2A_DW_FAR]);
    ASSERT_EQ(1u, c.guard);
    ASSERT_EQ(1u, c.behind);
    ASSERT_EQ(12u, c.made);
    ASSERT_EQ(1u, g_heard[WL_FAULT_DRAW][WL_NV2A_DW_NONFINITE]);
    ASSERT_EQ(1u, g_heard[WL_FAULT_DRAW][WL_NV2A_DW_FAR]);
    ASSERT_EQ(3u, g_heard_draw);
    wl_nv2a_drawwatch_start(false);
    PASS();
}

TEST a_still_draws_one_frame_jump_is_a_fault(void) {
    WlNv2aDrawwatchCounts c;
    start();
    // frame 0, 1 (the digit 26 pixels left), 2: a still draw (vsh 1), a moving one (vsh 2, 30 pixels a frame), and
    // two alike (vsh 3, told apart by their order)
    const float jump[3] = {0.0f, -26.0f, 0.0f};
    for (unsigned f = 0; f < 3u; f++) {
        quad(10u * f + 1u, 1, 300.0f + jump[f], 400.0f, 12.0f, 16.0f);
        quad(10u * f + 2u, 2, 100.0f + 30.0f * (float)f, 100.0f, 50.0f, 50.0f);
        quad(10u * f + 3u, 3, 20.0f, 20.0f, 8.0f, 8.0f);
        quad(10u * f + 4u, 3, 40.0f, 20.0f, 8.0f, 8.0f);
        wl_nv2a_drawwatch_frame();
    }
    wl_nv2a_drawwatch_counts(&c);
    ASSERT_EQ(1u, c.faults[WL_NV2A_DW_JUMP]);
    ASSERT_EQ(11u, g_heard_draw); // (the middle frame's draw)
    ASSERT_EQ(4u, c.compared);
    ASSERT_EQ(3u, c.still);
    ASSERT_EQ(0u, c.moved); // (the moving one between its neighbours)
    // the moving one turning back for a frame (a camera turn): counted, not a fault
    quad(41, 1, 300.0f, 400.0f, 12.0f, 16.0f);
    quad(42, 2, 100.0f, 100.0f, 50.0f, 50.0f);
    wl_nv2a_drawwatch_frame();
    quad(51, 1, 300.0f, 400.0f, 12.0f, 16.0f);
    quad(52, 2, 190.0f, 100.0f, 50.0f, 50.0f);
    wl_nv2a_drawwatch_frame();
    wl_nv2a_drawwatch_counts(&c);
    ASSERT_EQ(1u, c.faults[WL_NV2A_DW_JUMP]);
    ASSERT(c.moved >= 1u);
    wl_nv2a_drawwatch_start(false);
    PASS();
}

TEST two_alike_in_another_order_are_no_jump(void) {
    WlNv2aDrawwatchCounts c;
    start();
    for (unsigned f = 0; f < 3u; f++) {
        float a = f == 1u ? 40.0f : 20.0f, b = f == 1u ? 20.0f : 40.0f; // (frame 1 draws them the other way round)
        quad(10u * f + 1u, 3, a, 20.0f, 8.0f, 8.0f);
        quad(10u * f + 2u, 3, b, 20.0f, 8.0f, 8.0f);
        wl_nv2a_drawwatch_frame();
    }
    wl_nv2a_drawwatch_counts(&c);
    ASSERT_EQ(0u, c.faults[WL_NV2A_DW_JUMP]);
    ASSERT_EQ(2u, c.reordered);
    wl_nv2a_drawwatch_start(false);
    PASS();
}

TEST a_still_draw_missing_for_one_frame_is_a_gap(void) {
    WlNv2aDrawwatchCounts c;
    start();
    for (unsigned f = 0; f < 3u; f++) {
        quad(10u * f + 1u, 1, 300.0f, 400.0f, 12.0f, 16.0f);
        if (f != 1u) {
            quad(10u * f + 2u, 2, 100.0f, 100.0f, 50.0f, 50.0f);
        } else {
            wl_nv2a_drawwatch_draw(10u * f + 2u, 7, 4, 2, NULL, 640, 480); // (drawn without a box: hidden)
        }
        if (f != 1u) {
            quad(10u * f + 3u, 4, 10.0f, 10.0f, 5.0f, 5.0f); // (not drawn in frame 1 at all: the gap)
        }
        wl_nv2a_drawwatch_frame();
    }
    wl_nv2a_drawwatch_counts(&c);
    ASSERT_EQ(1u, c.faults[WL_NV2A_DW_GAP]);
    ASSERT_EQ(1u, c.boxless);
    // a frame drawn otherwise (every still draw missing but one): counted, no fault
    for (unsigned f = 0; f < 3u; f++) {
        for (unsigned d = 0; d < 8u; d++) {
            if (f != 1u || d == 0u) {
                quad(100u * f + d, 10u + d, 10.0f * (float)d, 10.0f, 5.0f, 5.0f);
            }
        }
        wl_nv2a_drawwatch_frame();
    }
    wl_nv2a_drawwatch_counts(&c);
    ASSERT_EQ(1u, c.faults[WL_NV2A_DW_GAP]);
    ASSERT_EQ(1u, c.mass_gaps);
    wl_nv2a_drawwatch_start(false);
    PASS();
}

// a draw that takes turns between two textures (a target drawn into one frame and read the next): each frame misses
// the other texture's draw at the same box, which is no gap
TEST a_draw_taking_turns_between_textures_is_no_gap(void) {
    WlNv2aDrawwatchCounts c;
    WlNv2aTexEntry tex[2];
    memset(tex, 0, sizeof tex);
    tex[0].phys = 0x1000u;
    tex[1].phys = 0x2000u;
    start();
    for (unsigned f = 0; f < 4u; f++) {
        const WlNv2aTexEntry *entries[WL_NV2A_TEXTURES] = {&tex[f & 1u]};
        const float v[4][3] = {{0.0f, 0.0f, -0.5f}, {64.0f, 0.0f, -0.5f}, {64.0f, 64.0f, -0.5f}, {0.0f, 64.0f, -0.5f}};
        quad(10u * f + 1u, 1, 300.0f, 400.0f, 12.0f, 16.0f);
        wl_nv2a_drawwatch_draw(10u * f + 2u, 7, 4, 5, entries, 640, 480);
        batch(v, 4, false, NULL);
        wl_nv2a_drawwatch_frame();
    }
    wl_nv2a_drawwatch_counts(&c);
    ASSERT_EQ(0u, c.faults[WL_NV2A_DW_GAP]);
    ASSERT_EQ(2u, c.alternated);
    wl_nv2a_drawwatch_start(false);
    PASS();
}

TEST model_space_and_sampled_arrays_through_the_matrix(void) {
    WlNv2aDrawwatchCounts c;
    start();
    // the matrix: x 2 + 10, y 3 + 20, z as it is (pixels)
    const float m[3][4] = {{2, 0, 0, 10}, {0, 3, 0, 20}, {0, 0, 1, 0}};
    const float v[2][3] = {{1.0f, 1.0f, -0.5f}, {NAN, 0.0f, 0.0f}};
    wl_nv2a_drawwatch_draw(1, 5, 2, 1, NULL, 640, 480);
    batch(v, 2, false, m);
    // an array of 20 positions, big-endian floats, drawn by index: 8 sampled
    uint8_t arr[20 * 12];
    uint32_t idx[20];
    for (uint32_t i = 0; i < 20u; i++) {
        wl_wr_be32(arr + i * 12u, fw((float)i));
        wl_wr_be32(arr + i * 12u + 4u, fw(5.0f));
        wl_wr_be32(arr + i * 12u + 8u, fw(-0.5f));
        idx[i] = 100u + (19u - i);
    }
    wl_nv2a_drawwatch_draw(2, 5, 20, 1, NULL, 640, 480);
    wl_nv2a_drawwatch_indexed(arr, idx, 100u, 20u, m, false);
    wl_nv2a_drawwatch_frame();
    wl_nv2a_drawwatch_counts(&c);
    ASSERT_EQ(2u, c.model);
    ASSERT_EQ(8u, c.sampled);
    ASSERT_EQ(1u, c.faults[WL_NV2A_DW_NONFINITE]);
    ASSERT_EQ(1u, g_heard_draw);
    wl_nv2a_drawwatch_start(false);
    PASS();
}

// a batch of 40 pixel positions (x 10 + i, y 10 + i % 3), the one at `far_at` 1e6 to the right
static void forty(uint32_t serial, uint32_t far_at) {
    float v[40][3];
    for (uint32_t i = 0; i < 40u; i++) {
        v[i][0] = i == far_at ? 1.0e6f : 10.0f + (float)i;
        v[i][1] = 10.0f + (float)(i % 3u);
        v[i][2] = 0.5f;
    }
    wl_nv2a_drawwatch_draw(serial, 5, 40, 3, NULL, 640, 480);
    batch((const float (*)[3])v, 40, false, NULL);
}

TEST a_batch_is_sampled_unless_every_vertex_is_asked(void) {
    WlNv2aDrawwatchCounts c;
    // sampled (the default): 40 vertices a step of 5 apart, 0 .. 35 and the last, 39: the far one at 3 unseen, the
    // one at 39 seen
    wl_nv2a_drawwatch_every = false;
    start();
    forty(1, 3);
    forty(2, 39);
    wl_nv2a_drawwatch_frame();
    wl_nv2a_drawwatch_counts(&c);
    ASSERT_EQ(18u, c.made);
    ASSERT_EQ(62u, c.unseen);
    ASSERT_EQ(1u, c.faults[WL_NV2A_DW_FAR]);
    ASSERT_EQ(2u, g_heard_draw);
    wl_nv2a_drawwatch_start(false);
    // every vertex ("drawwatchfull"): both far ones
    wl_nv2a_drawwatch_every = true;
    start();
    forty(1, 3);
    forty(2, 39);
    wl_nv2a_drawwatch_frame();
    wl_nv2a_drawwatch_counts(&c);
    ASSERT_EQ(80u, c.made);
    ASSERT_EQ(0u, c.unseen);
    ASSERT_EQ(2u, c.faults[WL_NV2A_DW_FAR]);
    wl_nv2a_drawwatch_start(false);
    wl_nv2a_drawwatch_every = false;
    PASS();
}

TEST a_sampled_still_draw_keeps_its_box(void) {
    WlNv2aDrawwatchCounts c;
    // the same 40-vertex draw three frames running, sampled: the same samples, the same box, no jump
    wl_nv2a_drawwatch_every = false;
    start();
    for (unsigned f = 0; f < 4u; f++) {
        forty(f + 1u, 99);
        wl_nv2a_drawwatch_frame();
    }
    wl_nv2a_drawwatch_counts(&c);
    ASSERT_EQ(2u, c.compared);
    ASSERT_EQ(2u, c.still);
    ASSERT_EQ(0u, c.faults[WL_NV2A_DW_JUMP]);
    wl_nv2a_drawwatch_start(false);
    PASS();
}

TEST off_looks_at_nothing(void) {
    WlNv2aDrawwatchCounts c;
    wl_nv2a_drawwatch_start(false);
    const float bad[1][3] = {{NAN, 0.0f, 0.0f}};
    batch(bad, 1, false, NULL);
    wl_nv2a_drawwatch_counts(&c);
    ASSERT_EQ(0u, c.made);
    ASSERT_FALSE(wl_nv2a_drawwatch_on);
    PASS();
}

SUITE(drawwatch) {
    RUN_TEST(nonfinite_and_far_positions_are_faults);
    RUN_TEST(a_still_draws_one_frame_jump_is_a_fault);
    RUN_TEST(two_alike_in_another_order_are_no_jump);
    RUN_TEST(a_still_draw_missing_for_one_frame_is_a_gap);
    RUN_TEST(a_draw_taking_turns_between_textures_is_no_gap);
    RUN_TEST(model_space_and_sampled_arrays_through_the_matrix);
    RUN_TEST(a_batch_is_sampled_unless_every_vertex_is_asked);
    RUN_TEST(a_sampled_still_draw_keeps_its_box);
    RUN_TEST(off_looks_at_nothing);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(drawwatch);
    GREATEST_MAIN_END();
}
