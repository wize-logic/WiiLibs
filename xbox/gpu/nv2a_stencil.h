// SPDX-License-Identifier: MIT
// The NV2A's stencil buffer, which GX has not (nv2a_stencil.c), in two parts:
//  - a software stencil for the host's reference pictures (xbox_nv2a_replay --stencil-sw): an 8-bit
//    plane over the EFB's pixels and the NV2A's test and operations (OpenGL's: the test against the
//    reference under the read mask, then the fail, depth-fail or depth-pass operation under the write
//    mask), asked by the host's software GX for each pixel of a draw;
//  - the stencil as GX can give it, by depth, for a title that marks a model's pixels to keep the
//    rest from drawing over them: a draw that marks (the test ALWAYS, REPLACE where it passes the
//    depth test, a reference with bits under the write mask) gives the layer's bit, the lowest it
//    sets; the draws that test that bit EQUAL or NOTEQUAL are kept off the marked pixels or drawn
//    only there. The bit is the state's, learnt from the last draw that marked (until one has, the
//    lowest bit a test reads), with no bit number or title wired in. That bit is then a depth layer:
//    the marking model's pixels drawn at a depth in front of anything else. Each draw is given a
//    depth range: the marking draws and the draws that test the bit set in [0, NEAR_END], every
//    other draw in [WORLD_START, 1]; a draw that tests the bit without the depth test is drawn at
//    one depth with GX's depth test on and no depth writes (the bit clear: LEQUAL at WORLD_START,
//    which the marked layer fails; set: GREATER at WORLD_START, which only that layer passes).
//    Nothing more is drawn, and a frame changes its projection a few more times.
//  - a second bit, by depth too, for a pass at the depth of what is drawn already (its depth test
//    EQUAL) that is kept off the pixels draws before it marked: the marking draws (REPLACE where
//    they pass the depth test, a bit other than the layer's, under a test of the layer's bit) write
//    GX's depth, a step nearer than their own (WL_NV2A_STENCIL_WORLD_MARK), so the EQUAL pass fails
//    there as the NV2A's stencil test does; the back buffer's depth is copied out before the first
//    of them and written back after the last draw that marks or tests that bit
//    (wl_gx_target_depth_save), as the NV2A's draws never wrote it. The bit is learnt from the
//    draws, as the layer's.
//  - a draw that tests the layer's bit set with the depth test (Halo's muzzle flash and ammunition
//    counter, NOTEQUAL 0): on the NV2A it draws where the bit is set and its depth passes, two tests
//    GX's one depth compare cannot give at once in the NEAR layer (it would pass over all the world,
//    whose depths lie behind the layer's). So the world is lifted out of its reach first: the back
//    buffer's depth is copied out (wl_gx_target_depth_save), a quad reads that copy as a texture and,
//    where its depth is the world's (its high byte above 0: WORLD_START and beyond; the layer's lie
//    in [0, NEAR_END], high byte 0), writes a depth the draw's own depth test fails against (0 for
//    LESS, LEQUAL and EQUAL; 1 for GREATER and GEQUAL), its alpha compare dropping the layer's pixels
//    (GX's alpha compare before the depth's: GXSetZCompLoc). The draw is then drawn in the NEAR
//    layer, passing only on the marked pixels its depth passes, as the NV2A's; the depth copied is
//    written back at the first draw that cannot be drawn so (a draw that writes depth stays
//    ignored: its writes would be lost). The draws that test the bit without the depth test, which
//    Halo draws between them (each of its flash's quads drawn twice: on the weapon with the depth
//    test, off it without), are drawn with the world lifted too (wl_nv2a_stencil_under_lift), so a
//    frame's lift is one copy, one quad and one put-back: the marked layer starts NEAR_START, a few
//    steps from 0, so that a constant depth between (LIFT_GAP) tells the lifted world from it.
//  wl_nv2a_stencil_plan sorts each draw: no test, a test that changes nothing (it passes wherever it
//  is asked and writes nothing GX would read: drawn as it is), one that fails everywhere (nothing
//  drawn), one given exactly by the layer and the second bit, and the rest, drawn as if their test
//  passed: the only ones "ignored".
//    Halo, the first title: it clears the stencil with the depth each frame; its first-person model
//    (the weapon and the arms) is drawn first, marking bit 0; almost every later draw tests bit 0
//    EQUAL 0 (the world, its effects and decals: never over the weapon, even where a wall is
//    nearer) and a few NOTEQUAL 0 (the ammunition counter on the weapon); bit 1 is its decals': a
//    decal (multiplied, the depth tested, not written) marks bit 1 under bit 0's test, and the
//    multiplying pass over the level after the decals (its depth test EQUAL) tests bits 0 and 1
//    EQUAL 0, so the decal (a wall's painted number) is not multiplied by it again.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "wl/base/base.h"
#include "wl/platform/platform.h"
#include "xbox/gpu/nv2a_kelvin.h"

// ---- the software stencil (host reference) -------------------------------------------------------

typedef struct WlNv2aStencilSw {
    uint8_t *plane; // width * height values, row by row
    uint32_t width, height;
    // the draw's state (wl_nv2a_stencil_sw_draw)
    bool on;
    uint32_t func, ref, read_mask, write_mask, op_fail, op_zfail, op_zpass;
    // pixels tested, rejected by the test, changed by an operation
    uint64_t tested, rejected, written;
} WlNv2aStencilSw;

// A plane of width by height zeros. WL_ERR_NOMEM without memory.
WlResult wl_nv2a_stencil_sw_init(WlNv2aStencilSw *s, uint32_t width, uint32_t height);
void wl_nv2a_stencil_sw_free(WlNv2aStencilSw *s);
// CLEAR_SURFACE with the stencil flag: the clear value's low byte within the clear rectangle.
void wl_nv2a_stencil_sw_clear(WlNv2aStencilSw *s, const WlNv2aKelvin *k);
// The draw about to be drawn: its test and operations (none when its test is off).
void wl_nv2a_stencil_sw_draw(WlNv2aStencilSw *s, const WlNv2aKelvin *k);
// A pixel's test, ahead of the depth test: false when it fails (its fail operation done).
bool wl_nv2a_stencil_sw_test(WlNv2aStencilSw *s, uint32_t x, uint32_t y);
// What became of a pixel that passed the test: the depth test failed or passed (an alpha test that
// failed asks nothing: the NV2A tests alpha before the stencil).
void wl_nv2a_stencil_sw_result(WlNv2aStencilSw *s, uint32_t x, uint32_t y, bool z_passed);

// ---- the stencil as depth layers on GX -----------------------------------------------------------

typedef enum WlNv2aStencilLayer {
    WL_NV2A_STENCIL_WORLD,     // [WORLD_START, 1]: every draw that is not the marked layer's
    WL_NV2A_STENCIL_NEAR,      // [0, NEAR_END]: marks the layer's bit, or tests it set with the depth test
    WL_NV2A_STENCIL_OFF_NEAR,  // tests the bit clear without the depth test: LEQUAL at WORLD_START
    WL_NV2A_STENCIL_ON_NEAR,   // tests the bit set without the depth test: GREATER at WORLD_START
    WL_NV2A_STENCIL_WORLD_MARK, // WORLD a step nearer, its depth written: marks the second bit
    // OFF_NEAR and ON_NEAR with the world lifted to 0 (WL_NV2A_STENCIL_LIFT_NEAR): at LIFT_GAP, GREATER (the world
    // alone passes) and LESS (the layer alone)
    WL_NV2A_STENCIL_OFF_LIFTED,
    WL_NV2A_STENCIL_ON_LIFTED,
} WlNv2aStencilLayer;

// The layer's bit as the draws so far showed it (wl_nv2a_stencil_layer keeps it)
typedef struct WlNv2aStencilRule {
    uint32_t bit;  // the bit the last marking draw set (a single bit; 0: none has marked yet)
    bool fixed;    // bit 0 whatever the draws mark, as before the rule (the switch stencilbitold)
    // the second bit (wl_nv2a_stencil_plan): the bit the last draw that marked one under a test set (0: none yet)
    uint32_t second;
    bool second_marked; // marked since the last clear, its pixels in GX's depth (wl_nv2a_stencil_second_marked)
    bool second_off;    // the second bit drawn as if its tests passed, as before (the switch stencil2old)
    bool lift_off;      // a test of the layer's bit set with the depth test drawn over the world, as before (flashold)
    uint32_t clear;     // the stencil's value at its last clear (wl_nv2a_stencil_cleared): what a bit no draw wrote reads
    uint32_t unknown;   // bits written since the clear in ways GX does not follow: a test of them is ignored
} WlNv2aStencilRule;

// What a draw's stencil test and writes come to on GX
typedef enum WlNv2aStencilKind {
    WL_NV2A_STENCIL_OFF,     // the test off (no writes either)
    WL_NV2A_STENCIL_NOOP,    // on, passing wherever it is asked, writing nothing GX would read: drawn as it is
    WL_NV2A_STENCIL_NEVER,   // failing everywhere: nothing drawn (its fail operation, if any, unfollowed)
    WL_NV2A_STENCIL_EXACT,   // given exactly: the layer, the second bit
    WL_NV2A_STENCIL_IGNORED, // drawn as if its test passed (or its writes not followed)
} WlNv2aStencilKind;

// What a draw that tests the layer's bit set with the depth test has done to the world's depth first
typedef enum WlNv2aStencilLift {
    WL_NV2A_STENCIL_LIFT_NONE,
    WL_NV2A_STENCIL_LIFT_NEAR, // the world's pixels at depth 0 (its test LESS, LEQUAL or EQUAL)
    WL_NV2A_STENCIL_LIFT_FAR,  // ...at depth 1 (GREATER or GEQUAL)
} WlNv2aStencilLift;

typedef struct WlNv2aStencilPlan {
    WlNv2aStencilLayer layer; // the depth layer (WORLD_MARK for a second mark)
    WlNv2aStencilKind kind;
    bool second_mark;         // marks the second bit: GX's depth written a step nearer, the depth saved first
    bool second_test;         // tests the second bit clear: its depth test EQUAL fails on the marked pixels
    WlNv2aStencilLift lift;   // tests the layer's bit set with the depth test: the world lifted out of its reach first
} WlNv2aStencilPlan;

// The layers' depths, of GX's 0..1 (the marked layer's 2^16 steps of the 24 bits, from 16 steps)
#define WL_NV2A_STENCIL_NEAR_START (16.0f / 16777216.0f)
#define WL_NV2A_STENCIL_NEAR_END (1.0f / 256.0f)
#define WL_NV2A_STENCIL_LIFT_GAP (8.0f / 16777216.0f)
#define WL_NV2A_STENCIL_WORLD_START (1.0f / 256.0f + 1.0f / 65536.0f)
// The second bit's marks: their depths this much nearer (16 of the 24 bits' steps; far less than the gap between the
// layers, 256 steps), so a pass at the depth drawn (EQUAL) fails where they marked
#define WL_NV2A_STENCIL_MARK_NUDGE (16.0f / 16777216.0f)
// The lift's alpha compare: a copied depth whose high byte (the copy's red) is above this is the world's
// (WORLD_START is 0x010100 of the 24 bits, the layer's depths below NEAR_END's 0x010000: only the layer's very end,
// its far plane, would read as the world's)
#define WL_NV2A_STENCIL_LIFT_HIGH 0u

// The layer of a draw by its stencil state (the depth test's state given: whether it is on); a
// marking draw sets rule->bit.
WlNv2aStencilLayer wl_nv2a_stencil_layer(WlNv2aStencilRule *rule, const WlNv2aKelvin *k, bool depth_test);
// A draw's plan by its stencil state, the depth test's state given (whether it is on, and its NV2A function); the
// layer's bit and the second bit learnt as wl_nv2a_stencil_layer learns the layer's. A second mark is EXACT only
// once its caller has the depth saved: wl_nv2a_stencil_second_marked(rule, saved) after each.
WlNv2aStencilPlan wl_nv2a_stencil_plan(WlNv2aStencilRule *rule, const WlNv2aKelvin *k, bool depth_test,
                                       uint32_t depth_func);
// After a second mark: `saved`, its pixels are in GX's depth (the depth saved before it); false, the bit is not
// followed until the next clear (its tests ignored).
void wl_nv2a_stencil_second_marked(WlNv2aStencilRule *rule, bool saved);
// The saved depth written back (the second bit's pixels gone from GX's depth): its tests ignored until the next clear.
void wl_nv2a_stencil_second_lost(WlNv2aStencilRule *rule);
// CLEAR_SURFACE with the stencil flag: every bit the clear value's again.
void wl_nv2a_stencil_cleared(WlNv2aStencilRule *rule, const WlNv2aKelvin *k);

// The depth a lift writes over the world's pixels (GX's 0..1)
float wl_nv2a_stencil_lift_depth(WlNv2aStencilLift lift);
// Whether a draw's plan can be drawn with the world lifted by `lift` (its layer then the lifted form, OFF_LIFTED or
// ON_LIFTED): the lift's own draws, and those that test the layer's bit without the depth test. false: the depth is
// to be put back first.
bool wl_nv2a_stencil_under_lift(WlNv2aStencilPlan *plan, WlNv2aStencilLift lift);
// For a host check that counts each draw's pixels (xbox/tests/gpu/nv2a_stencil_oracle.c): called with true before a
// lift's quad and false after it, whose pixels are not the draw's. NULL (the default) on the console.
extern void (*wl_nv2a_stencil_lift_note)(void *user, bool drawing);
extern void *wl_nv2a_stencil_lift_note_user;

// GX's projection m (its rows: z' and w') remapped so the depth 1 + z'/w' it gives lands in the
// layer's range (a constant depth for the OFF_NEAR and ON_NEAR layers).
void wl_nv2a_stencil_project(WlNv2aStencilLayer layer, float m[4][4]);
// A depth of GX's 0..1 as the layer's projection gives it (an occlusion query's, counted against the
// EFB's depth on the processor).
float wl_nv2a_stencil_depth(WlNv2aStencilLayer layer, float d);
// The depth test a layer without the NV2A's depth test is drawn with (true: GX's test on with func,
// no writes); false for the others, whose depth test is the draw's own.
bool wl_nv2a_stencil_zmode(WlNv2aStencilLayer layer, WlGxCompare *func);
