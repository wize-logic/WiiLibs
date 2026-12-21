// SPDX-License-Identifier: MIT
// xbox/gpu/nv2a_stencil.c: the software stencil's test and operations (OpenGL's: the reference and the
// stored value under the read mask, the operations under the write mask, the clear rectangle), the
// layers a title's stencil states fall in (the marked bit learnt from the draws: Halo-shaped states on
// bit 0, a title marking bit 2, the fixed bit 0 of stencilbitold), and the projections and depths of
// the layers (a perspective and an orthographic projection's depths land in the layer's range, in order); the
// plans of a Halo-shaped frame (no-op, exact, never, ignored; the second bit's marks and tests, its depth lost and
// cleared, stencil2old) and the second bit's nudged depths.
#include <math.h>

#include "greatest.h"
#include "xbox/gpu/nv2a_regs.h"
#include "xbox/gpu/nv2a_stencil.h"

enum { KEEP = 0x1E00, REPLACE = 0x1E01, INCR = 0x1E02 };

static void set(WlNv2aKelvin *k, uint32_t method, uint32_t value) {
    k->raw[(method & (WL_NV2A_K_METHODS - 1)) >> 2] = value;
}

static void stencil(WlNv2aKelvin *k, bool on, uint32_t func, uint32_t ref, uint32_t read_mask, uint32_t write_mask,
                    uint32_t zpass) {
    set(k, WL_NV2A_K_SET_STENCIL_TEST_ENABLE, on);
    set(k, WL_NV2A_K_SET_STENCIL_FUNC, func);
    set(k, WL_NV2A_K_SET_STENCIL_FUNC_REF, ref);
    set(k, WL_NV2A_K_SET_STENCIL_FUNC_MASK, read_mask);
    set(k, WL_NV2A_K_SET_STENCIL_MASK, write_mask);
    set(k, WL_NV2A_K_SET_STENCIL_OP_FAIL, KEEP);
    set(k, WL_NV2A_K_SET_STENCIL_OP_ZFAIL, KEEP);
    set(k, WL_NV2A_K_SET_STENCIL_OP_ZPASS, zpass);
}

TEST software_test_and_operations(void) {
    static WlNv2aKelvin k;
    WlNv2aStencilSw s;

    ASSERT_EQ(WL_OK, wl_nv2a_stencil_sw_init(&s, 8, 4));
    // (a clear of x 2..5, y 1..2 to 0x80)
    set(&k, WL_NV2A_K_SET_ZSTENCIL_CLEAR_VALUE, 0xFFFFFF80u);
    set(&k, WL_NV2A_K_SET_CLEAR_RECT_HORIZONTAL, 5u << 16 | 2u);
    set(&k, WL_NV2A_K_SET_CLEAR_RECT_VERTICAL, 2u << 16 | 1u);
    wl_nv2a_stencil_sw_clear(&s, &k);
    ASSERT_EQ(0x80, s.plane[1 * 8 + 2]);
    ASSERT_EQ(0x80, s.plane[2 * 8 + 5]);
    ASSERT_EQ(0, s.plane[1 * 8 + 6]);
    ASSERT_EQ(0, s.plane[0 * 8 + 3]);
    // a first-person model (Halo's): ALWAYS, REPLACE 1 into bit 0 where the depth test passes
    stencil(&k, true, WL_NV2A_FUNC_ALWAYS, 1, 1, 1, REPLACE);
    wl_nv2a_stencil_sw_draw(&s, &k);
    ASSERT(wl_nv2a_stencil_sw_test(&s, 2, 1));
    wl_nv2a_stencil_sw_result(&s, 2, 1, true);
    ASSERT(wl_nv2a_stencil_sw_test(&s, 3, 1));
    wl_nv2a_stencil_sw_result(&s, 3, 1, false);
    ASSERT(wl_nv2a_stencil_sw_test(&s, 0, 0));
    wl_nv2a_stencil_sw_result(&s, 0, 0, true);
    ASSERT_EQ(0x81, s.plane[1 * 8 + 2]); // (bit 7 kept: the write mask)
    ASSERT_EQ(0x80, s.plane[1 * 8 + 3]); // (the depth test failed: KEEP)
    ASSERT_EQ(0x01, s.plane[0]);
    // the world: EQUAL 0 under mask 1
    stencil(&k, true, WL_NV2A_FUNC_EQUAL, 0, 1, 0, KEEP);
    wl_nv2a_stencil_sw_draw(&s, &k);
    ASSERT_FALSE(wl_nv2a_stencil_sw_test(&s, 2, 1));
    ASSERT(wl_nv2a_stencil_sw_test(&s, 3, 1));
    ASSERT_FALSE(wl_nv2a_stencil_sw_test(&s, 0, 0));
    ASSERT_EQ(2, s.rejected);
    // INCR saturates; outside the plane, and with the test off, everything passes
    stencil(&k, true, WL_NV2A_FUNC_ALWAYS, 0, 0xFF, 0xFF, INCR);
    wl_nv2a_stencil_sw_draw(&s, &k);
    s.plane[7] = 0xFF;
    wl_nv2a_stencil_sw_result(&s, 7, 0, true);
    wl_nv2a_stencil_sw_result(&s, 6, 0, true);
    ASSERT_EQ(0xFF, s.plane[7]);
    ASSERT_EQ(0x01, s.plane[6]);
    ASSERT(wl_nv2a_stencil_sw_test(&s, 8, 0));
    stencil(&k, false, WL_NV2A_FUNC_NEVER, 0, 0xFF, 0xFF, INCR);
    wl_nv2a_stencil_sw_draw(&s, &k);
    ASSERT(wl_nv2a_stencil_sw_test(&s, 0, 0));
    wl_nv2a_stencil_sw_free(&s);
    PASS();
}

// The states of a title that marks bit 0 (Halo's: its first-person model, the world, the ammunition
// counter, bit 1's decal and the pass after it), learnt or fixed alike
static enum greatest_test_res bit0_layers(WlNv2aStencilRule *rule) {
    static WlNv2aKelvin k;

    stencil(&k, false, WL_NV2A_FUNC_ALWAYS, 0, 0xFF, 0xFF, KEEP);
    ASSERT_EQ(WL_NV2A_STENCIL_WORLD, wl_nv2a_stencil_layer(rule, &k, true));
    // (a test before any draw marked: the lowest bit it reads)
    stencil(&k, true, WL_NV2A_FUNC_EQUAL, 0, 1, 0, KEEP);
    ASSERT_EQ(WL_NV2A_STENCIL_WORLD, wl_nv2a_stencil_layer(rule, &k, true));
    ASSERT_EQ(WL_NV2A_STENCIL_OFF_NEAR, wl_nv2a_stencil_layer(rule, &k, false));
    stencil(&k, true, WL_NV2A_FUNC_ALWAYS, 1, 1, 1, REPLACE);
    ASSERT_EQ(WL_NV2A_STENCIL_NEAR, wl_nv2a_stencil_layer(rule, &k, true));
    ASSERT_EQ(1u, rule->bit);
    stencil(&k, true, WL_NV2A_FUNC_EQUAL, 0, 1, 0, KEEP);
    ASSERT_EQ(WL_NV2A_STENCIL_WORLD, wl_nv2a_stencil_layer(rule, &k, true));
    ASSERT_EQ(WL_NV2A_STENCIL_OFF_NEAR, wl_nv2a_stencil_layer(rule, &k, false));
    stencil(&k, true, WL_NV2A_FUNC_NOTEQUAL, 0, 1, 0, KEEP);
    ASSERT_EQ(WL_NV2A_STENCIL_NEAR, wl_nv2a_stencil_layer(rule, &k, true));
    ASSERT_EQ(WL_NV2A_STENCIL_ON_NEAR, wl_nv2a_stencil_layer(rule, &k, false));
    // (bit 1's decal and the pass that tests bits 0 and 1: the world, as if they passed)
    stencil(&k, true, WL_NV2A_FUNC_EQUAL, 2, 1, 2, REPLACE);
    ASSERT_EQ(WL_NV2A_STENCIL_WORLD, wl_nv2a_stencil_layer(rule, &k, true));
    stencil(&k, true, WL_NV2A_FUNC_EQUAL, 0, 3, 0, KEEP);
    ASSERT_EQ(WL_NV2A_STENCIL_WORLD, wl_nv2a_stencil_layer(rule, &k, true));
    ASSERT_EQ(1u, rule->bit);
    PASS();
}

TEST stencil_layers(void) {
    static WlNv2aKelvin k;
    WlNv2aStencilRule learnt = {.bit = 0, .fixed = false}, fixed = {.bit = 0, .fixed = true};

    CHECK_CALL(bit0_layers(&learnt));
    CHECK_CALL(bit0_layers(&fixed));
    // a title that marks bit 2 (REPLACE 4): its tests of bit 2 are the layer's, a test of bit 0 is not
    learnt = (WlNv2aStencilRule){.bit = 0, .fixed = false};
    stencil(&k, true, WL_NV2A_FUNC_ALWAYS, 4, 0xFF, 4, REPLACE);
    ASSERT_EQ(WL_NV2A_STENCIL_NEAR, wl_nv2a_stencil_layer(&learnt, &k, true));
    ASSERT_EQ(4u, learnt.bit);
    stencil(&k, true, WL_NV2A_FUNC_EQUAL, 0, 4, 0, KEEP);
    ASSERT_EQ(WL_NV2A_STENCIL_OFF_NEAR, wl_nv2a_stencil_layer(&learnt, &k, false));
    stencil(&k, true, WL_NV2A_FUNC_EQUAL, 4, 0xFF, 0, KEEP);
    ASSERT_EQ(WL_NV2A_STENCIL_NEAR, wl_nv2a_stencil_layer(&learnt, &k, true));
    stencil(&k, true, WL_NV2A_FUNC_EQUAL, 0, 1, 0, KEEP);
    ASSERT_EQ(WL_NV2A_STENCIL_WORLD, wl_nv2a_stencil_layer(&learnt, &k, false));
    // ...which bit 0 fixed (stencilbitold) does not see: its marks are not bit 0's
    fixed = (WlNv2aStencilRule){.bit = 0, .fixed = true};
    stencil(&k, true, WL_NV2A_FUNC_ALWAYS, 4, 0xFF, 4, REPLACE);
    ASSERT_EQ(WL_NV2A_STENCIL_WORLD, wl_nv2a_stencil_layer(&fixed, &k, true));
    stencil(&k, true, WL_NV2A_FUNC_EQUAL, 0, 4, 0, KEEP);
    ASSERT_EQ(WL_NV2A_STENCIL_WORLD, wl_nv2a_stencil_layer(&fixed, &k, false));
    PASS();
}

// GX's depth 1 + z'/w' of a point at eye depth ze (w' = -ze) through m
static float depth_of(const float m[4][4], float ze) {
    float z = m[2][2] * ze + m[2][3], w = m[3][2] * ze + m[3][3];

    return 1.0f + z / w;
}

// wl_nv2a_stencil_plan over a Halo-shaped frame: each state's kind, layer and second-bit role
static WlNv2aStencilPlan plan_of(WlNv2aStencilRule *rule, WlNv2aKelvin *k, uint32_t func, uint32_t ref, uint32_t read_mask,
                                 uint32_t write_mask, uint32_t zpass, bool depth_test, uint32_t depth_func) {
    stencil(k, true, func, ref, read_mask, write_mask, zpass);
    set(k, WL_NV2A_K_SET_DEPTH_MASK, 1);
    return wl_nv2a_stencil_plan(rule, k, depth_test, depth_func);
}

// a draw that tests bit 0 set with the depth test (func) and writes no depth: the flash
static WlNv2aStencilPlan flash_of(WlNv2aStencilRule *rule, WlNv2aKelvin *k, uint32_t depth_func) {
    stencil(k, true, WL_NV2A_FUNC_NOTEQUAL, 0, 1, 0, KEEP);
    set(k, WL_NV2A_K_SET_DEPTH_MASK, 0);
    return wl_nv2a_stencil_plan(rule, k, true, depth_func);
}

// what can be drawn with the world lifted: the lift's own draws, the bit's tests without the depth test (their layers'
// lifted forms when the world is at 0), nothing else
TEST draws_under_a_lift(void) {
    WlNv2aStencilPlan p = {WL_NV2A_STENCIL_NEAR, WL_NV2A_STENCIL_EXACT, false, false, WL_NV2A_STENCIL_LIFT_NEAR};
    WlGxCompare func;
    uint32_t gap = (uint32_t)(WL_NV2A_STENCIL_LIFT_GAP * 16777215.0f + 0.5f);
    uint32_t near = (uint32_t)(WL_NV2A_STENCIL_NEAR_START * 16777215.0f + 0.5f);

    ASSERT(wl_nv2a_stencil_under_lift(&p, WL_NV2A_STENCIL_LIFT_NEAR));
    ASSERT_EQ(WL_NV2A_STENCIL_NEAR, p.layer);
    ASSERT_FALSE(wl_nv2a_stencil_under_lift(&p, WL_NV2A_STENCIL_LIFT_FAR));
    p.lift = WL_NV2A_STENCIL_LIFT_NONE;
    p.layer = WL_NV2A_STENCIL_OFF_NEAR;
    ASSERT(wl_nv2a_stencil_under_lift(&p, WL_NV2A_STENCIL_LIFT_NEAR));
    ASSERT_EQ(WL_NV2A_STENCIL_OFF_LIFTED, p.layer);
    p.layer = WL_NV2A_STENCIL_ON_NEAR;
    ASSERT(wl_nv2a_stencil_under_lift(&p, WL_NV2A_STENCIL_LIFT_NEAR));
    ASSERT_EQ(WL_NV2A_STENCIL_ON_LIFTED, p.layer);
    p.layer = WL_NV2A_STENCIL_OFF_NEAR;
    ASSERT(wl_nv2a_stencil_under_lift(&p, WL_NV2A_STENCIL_LIFT_FAR));
    ASSERT_EQ(WL_NV2A_STENCIL_OFF_NEAR, p.layer);
    p.layer = WL_NV2A_STENCIL_WORLD;
    ASSERT_FALSE(wl_nv2a_stencil_under_lift(&p, WL_NV2A_STENCIL_LIFT_NEAR));
    p.layer = WL_NV2A_STENCIL_NEAR; // (a mark writes depth)
    ASSERT_FALSE(wl_nv2a_stencil_under_lift(&p, WL_NV2A_STENCIL_LIFT_NEAR));
    p.layer = WL_NV2A_STENCIL_OFF_NEAR;
    p.second_test = true;
    ASSERT_FALSE(wl_nv2a_stencil_under_lift(&p, WL_NV2A_STENCIL_LIFT_NEAR));
    // the depths in GX's 24 bits: the world lifted to 0, below the gap, below the marked layer
    ASSERT_EQ(0u, (uint32_t)(wl_nv2a_stencil_lift_depth(WL_NV2A_STENCIL_LIFT_NEAR) * 16777215.0f));
    ASSERT_EQ(16777215u, (uint32_t)(wl_nv2a_stencil_lift_depth(WL_NV2A_STENCIL_LIFT_FAR) * 16777215.0f));
    ASSERT(0u < gap && gap + 4u <= near);
    ASSERT_IN_RANGE(WL_NV2A_STENCIL_LIFT_GAP, wl_nv2a_stencil_depth(WL_NV2A_STENCIL_OFF_LIFTED, 0.7f), 1e-9f);
    ASSERT(wl_nv2a_stencil_zmode(WL_NV2A_STENCIL_OFF_LIFTED, &func));
    ASSERT_EQ(WL_GX_GREATER, func); // (the gap above the lifted world alone)
    ASSERT(wl_nv2a_stencil_zmode(WL_NV2A_STENCIL_ON_LIFTED, &func));
    ASSERT_EQ(WL_GX_LESS, func); // (the gap below the marked layer alone)
    // the lift's alpha compare: the world's depths have a high byte above it, the marked layer's (but its far end) not
    ASSERT(((uint32_t)(WL_NV2A_STENCIL_WORLD_START * 16777215.0f + 0.5f) >> 16) > WL_NV2A_STENCIL_LIFT_HIGH);
    ASSERT_EQ(WL_NV2A_STENCIL_LIFT_HIGH, (uint32_t)(WL_NV2A_STENCIL_NEAR_END * 0.999f * 16777215.0f) >> 16);
    PASS();
}

TEST plans_of_a_frame(void) {
    static WlNv2aKelvin k;
    WlNv2aStencilRule rule = {.bit = 0, .fixed = false};
    WlNv2aStencilPlan p;
    const uint32_t LEQ = WL_NV2A_FUNC_LEQUAL, EQ = WL_NV2A_FUNC_EQUAL;

    set(&k, WL_NV2A_K_SET_ZSTENCIL_CLEAR_VALUE, 0xFFFFFF00u);
    wl_nv2a_stencil_cleared(&rule, &k);
    // the test off; ALWAYS writing nothing: no effect
    stencil(&k, false, WL_NV2A_FUNC_ALWAYS, 0, 0xFF, 0xFF, KEEP);
    ASSERT_EQ(WL_NV2A_STENCIL_OFF, wl_nv2a_stencil_plan(&rule, &k, true, LEQ).kind);
    p = plan_of(&rule, &k, WL_NV2A_FUNC_ALWAYS, 0, 0xFF, 0, KEEP, true, LEQ);
    ASSERT_EQ(WL_NV2A_STENCIL_NOOP, p.kind);
    ASSERT_EQ(WL_NV2A_STENCIL_WORLD, p.layer);
    // the first-person model marks bit 0; the world tests it clear, with and without the depth test
    p = plan_of(&rule, &k, WL_NV2A_FUNC_ALWAYS, 1, 1, 1, REPLACE, true, LEQ);
    ASSERT_EQ(WL_NV2A_STENCIL_EXACT, p.kind);
    ASSERT_EQ(WL_NV2A_STENCIL_NEAR, p.layer);
    p = plan_of(&rule, &k, EQ, 0, 1, 0, KEEP, true, LEQ);
    ASSERT_EQ(WL_NV2A_STENCIL_EXACT, p.kind);
    ASSERT_EQ(WL_NV2A_STENCIL_WORLD, p.layer);
    p = plan_of(&rule, &k, EQ, 0, 1, 0, KEEP, false, LEQ);
    ASSERT_EQ(WL_NV2A_STENCIL_EXACT, p.kind);
    ASSERT_EQ(WL_NV2A_STENCIL_OFF_NEAR, p.layer);
    // the ammunition counter: bit 0 set without the depth test exact; with it, writing depth, drawn over the world too
    // (ignored); writing none, the world lifted out of its reach first (lifted to 0 for LEQUAL, to 1 for GREATER)
    p = plan_of(&rule, &k, WL_NV2A_FUNC_NOTEQUAL, 0, 1, 0, KEEP, false, LEQ);
    ASSERT_EQ(WL_NV2A_STENCIL_EXACT, p.kind);
    ASSERT_EQ(WL_NV2A_STENCIL_ON_NEAR, p.layer);
    ASSERT_EQ(WL_NV2A_STENCIL_LIFT_NONE, p.lift);
    p = plan_of(&rule, &k, WL_NV2A_FUNC_NOTEQUAL, 0, 1, 0, KEEP, true, LEQ);
    ASSERT_EQ(WL_NV2A_STENCIL_IGNORED, p.kind);
    ASSERT_EQ(WL_NV2A_STENCIL_NEAR, p.layer);
    ASSERT_EQ(WL_NV2A_STENCIL_LIFT_NONE, p.lift);
    p = flash_of(&rule, &k, LEQ);
    ASSERT_EQ(WL_NV2A_STENCIL_EXACT, p.kind);
    ASSERT_EQ(WL_NV2A_STENCIL_NEAR, p.layer);
    ASSERT_EQ(WL_NV2A_STENCIL_LIFT_NEAR, p.lift);
    ASSERT_EQ(WL_NV2A_STENCIL_LIFT_NEAR, flash_of(&rule, &k, WL_NV2A_FUNC_LESS).lift);
    ASSERT_EQ(WL_NV2A_STENCIL_LIFT_NEAR, flash_of(&rule, &k, EQ).lift);
    ASSERT_EQ(WL_NV2A_STENCIL_LIFT_FAR, flash_of(&rule, &k, WL_NV2A_FUNC_GREATER).lift);
    ASSERT_EQ(WL_NV2A_STENCIL_LIFT_FAR, flash_of(&rule, &k, WL_NV2A_FUNC_GEQUAL).lift);
    p = flash_of(&rule, &k, WL_NV2A_FUNC_ALWAYS); // (no one depth fails it)
    ASSERT_EQ(WL_NV2A_STENCIL_IGNORED, p.kind);
    ASSERT_EQ(WL_NV2A_STENCIL_LIFT_NONE, p.lift);
    rule.lift_off = true; // (flashold)
    p = flash_of(&rule, &k, LEQ);
    ASSERT_EQ(WL_NV2A_STENCIL_IGNORED, p.kind);
    ASSERT_EQ(WL_NV2A_STENCIL_LIFT_NONE, p.lift);
    rule.lift_off = false;
    // bit 1 before any mark: read as the clear's 0 (a test of it set fails everywhere)
    p = plan_of(&rule, &k, EQ, 0, 3, 0, KEEP, true, EQ);
    ASSERT_EQ(WL_NV2A_STENCIL_EXACT, p.kind);
    ASSERT_FALSE(p.second_test);
    ASSERT_EQ(WL_NV2A_STENCIL_NEVER, plan_of(&rule, &k, EQ, 2, 3, 0, KEEP, true, EQ).kind);
    // a decal marks bit 1 under bit 0's test; the pass at the depth drawn tests both clear
    p = plan_of(&rule, &k, EQ, 2, 1, 2, REPLACE, true, LEQ);
    ASSERT_EQ(WL_NV2A_STENCIL_EXACT, p.kind);
    ASSERT(p.second_mark);
    ASSERT_EQ(WL_NV2A_STENCIL_WORLD_MARK, p.layer);
    ASSERT_EQ(2u, rule.second);
    wl_nv2a_stencil_second_marked(&rule, true);
    p = plan_of(&rule, &k, EQ, 0, 3, 0, KEEP, true, EQ);
    ASSERT_EQ(WL_NV2A_STENCIL_EXACT, p.kind);
    ASSERT(p.second_test);
    ASSERT_EQ(WL_NV2A_STENCIL_WORLD, p.layer);
    // ...but not with a depth test other than EQUAL, nor a test of bit 1 set
    ASSERT_EQ(WL_NV2A_STENCIL_IGNORED, plan_of(&rule, &k, EQ, 0, 3, 0, KEEP, true, LEQ).kind);
    ASSERT_EQ(WL_NV2A_STENCIL_IGNORED, plan_of(&rule, &k, EQ, 2, 3, 0, KEEP, true, EQ).kind);
    // the depth written back: bit 1 unknown until the clear
    wl_nv2a_stencil_second_lost(&rule);
    ASSERT_EQ(WL_NV2A_STENCIL_IGNORED, plan_of(&rule, &k, EQ, 0, 3, 0, KEEP, true, EQ).kind);
    wl_nv2a_stencil_cleared(&rule, &k);
    ASSERT_EQ(WL_NV2A_STENCIL_EXACT, plan_of(&rule, &k, EQ, 0, 3, 0, KEEP, true, EQ).kind);
    // a mark with no depth saved (no memory): its tests ignored
    (void)plan_of(&rule, &k, EQ, 2, 1, 2, REPLACE, true, LEQ);
    wl_nv2a_stencil_second_marked(&rule, false);
    ASSERT_EQ(WL_NV2A_STENCIL_IGNORED, plan_of(&rule, &k, EQ, 0, 3, 0, KEEP, true, EQ).kind);
    // an operation GX does not follow (INCR into bit 2): ignored, and so are tests of bit 2 until the clear
    wl_nv2a_stencil_cleared(&rule, &k);
    ASSERT_EQ(WL_NV2A_STENCIL_IGNORED, plan_of(&rule, &k, WL_NV2A_FUNC_ALWAYS, 0, 0, 4, INCR, true, LEQ).kind);
    ASSERT_EQ(WL_NV2A_STENCIL_IGNORED, plan_of(&rule, &k, EQ, 0, 5, 0, KEEP, true, LEQ).kind);
    ASSERT_EQ(WL_NV2A_STENCIL_EXACT, plan_of(&rule, &k, EQ, 0, 1, 0, KEEP, true, LEQ).kind);
    // stencil2old: the second bit's marks and tests as before (drawn as if they passed, ignored)
    wl_nv2a_stencil_cleared(&rule, &k);
    rule.second_off = true;
    p = plan_of(&rule, &k, EQ, 2, 1, 2, REPLACE, true, LEQ);
    ASSERT_EQ(WL_NV2A_STENCIL_IGNORED, p.kind);
    ASSERT_FALSE(p.second_mark);
    ASSERT_EQ(WL_NV2A_STENCIL_WORLD, p.layer);
    ASSERT_EQ(WL_NV2A_STENCIL_IGNORED, plan_of(&rule, &k, EQ, 0, 3, 0, KEEP, true, EQ).kind);
    PASS();
}

// the second bit's marks: a step nearer than the world, above the marked layer
TEST second_mark_depths(void) {
    float world = wl_nv2a_stencil_depth(WL_NV2A_STENCIL_WORLD, 0.25f);
    float mark = wl_nv2a_stencil_depth(WL_NV2A_STENCIL_WORLD_MARK, 0.25f);
    uint32_t w24 = (uint32_t)(world * 16777215.0f + 0.5f), m24 = (uint32_t)(mark * 16777215.0f + 0.5f);

    ASSERT(m24 < w24 && w24 - m24 >= 8u);
    ASSERT(wl_nv2a_stencil_depth(WL_NV2A_STENCIL_WORLD_MARK, 0.0f) > WL_NV2A_STENCIL_NEAR_END);
    PASS();
}

TEST layer_projections(void) {
    static const WlNv2aStencilLayer layers[] = {WL_NV2A_STENCIL_WORLD, WL_NV2A_STENCIL_NEAR};
    WlGxCompare func;
    unsigned i;

    for (i = 0; i < 2; i++) {
        // (a perspective projection whose depth runs 0..1 from ze -1 to -100)
        float m[4][4] = {{0}}, n = 1.0f, f = 100.0f, lo, hi, d1, d2, d3;

        m[2][2] = -n / (f - n);
        m[2][3] = -f * n / (f - n);
        m[3][2] = -1.0f;
        ASSERT_IN_RANGE(0.0f, depth_of((const float (*)[4])m, -1.0f), 1e-5f);
        ASSERT_IN_RANGE(1.0f, depth_of((const float (*)[4])m, -100.0f), 1e-5f);
        wl_nv2a_stencil_project(layers[i], m);
        lo = layers[i] == WL_NV2A_STENCIL_NEAR ? WL_NV2A_STENCIL_NEAR_START : WL_NV2A_STENCIL_WORLD_START;
        hi = layers[i] == WL_NV2A_STENCIL_NEAR ? WL_NV2A_STENCIL_NEAR_END : 1.0f;
        d1 = depth_of((const float (*)[4])m, -1.0f);
        d2 = depth_of((const float (*)[4])m, -10.0f);
        d3 = depth_of((const float (*)[4])m, -100.0f);
        ASSERT_IN_RANGE(lo, d1, 1e-5f);
        ASSERT_IN_RANGE(hi, d3, 1e-5f);
        ASSERT(d1 < d2 && d2 < d3);
        ASSERT_IN_RANGE(wl_nv2a_stencil_depth(layers[i], 0.5f), lo + (hi - lo) * 0.5f, 1e-6f);
        ASSERT_FALSE(wl_nv2a_stencil_zmode(layers[i], &func));
    }
    {
        // (an orthographic one, w' 1: a draw without the depth test at WORLD_START whatever its z)
        float m[4][4] = {{0}};

        m[2][2] = 0.5f;
        m[2][3] = -0.5f;
        m[3][3] = 1.0f;
        wl_nv2a_stencil_project(WL_NV2A_STENCIL_OFF_NEAR, m);
        ASSERT_IN_RANGE(WL_NV2A_STENCIL_WORLD_START, 1.0f + m[2][2] * -0.3f + m[2][3], 1e-6f);
        ASSERT_IN_RANGE(WL_NV2A_STENCIL_WORLD_START, 1.0f + m[2][2] * 0.7f + m[2][3], 1e-6f);
    }
    ASSERT(wl_nv2a_stencil_zmode(WL_NV2A_STENCIL_OFF_NEAR, &func));
    ASSERT_EQ(WL_GX_LEQUAL, func);
    ASSERT(wl_nv2a_stencil_zmode(WL_NV2A_STENCIL_ON_NEAR, &func));
    ASSERT_EQ(WL_GX_GREATER, func);
    // (the layers do not meet in GX's 24 bits)
    ASSERT((uint32_t)(WL_NV2A_STENCIL_NEAR_END * 16777215.0f + 0.5f) <
           (uint32_t)(WL_NV2A_STENCIL_WORLD_START * 16777215.0f + 0.5f));
    PASS();
}

SUITE(stencil_suite) {
    RUN_TEST(software_test_and_operations);
    RUN_TEST(stencil_layers);
    RUN_TEST(layer_projections);
    RUN_TEST(plans_of_a_frame);
    RUN_TEST(second_mark_depths);
    RUN_TEST(draws_under_a_lift);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(stencil_suite);
    GREATEST_MAIN_END();
}
