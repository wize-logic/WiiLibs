// SPDX-License-Identifier: MIT
// The button (xbox/runtime/shotkey.h): which controllers' inputs hold it, the press noted once while it
// is held, the debounce (whole sets 2 s apart) and where each press goes (every press a set, shotkey.h). Host and
// ppc-be.
#include <string.h>

#include "greatest.h"
#include "xbox/runtime/shotkey.h"

TEST held(void) {
    WlRawInput raw;
    memset(&raw, 0, sizeof raw);
    ASSERT_FALSE(wl_xb_shotkey_held(&raw));
    raw.remotes[2].buttons = WL_WM_HOME; // not connected: nothing
    ASSERT_FALSE(wl_xb_shotkey_held(&raw));
    raw.remotes[2].connected = true;
    ASSERT(wl_xb_shotkey_held(&raw));
    raw.remotes[2].buttons = WL_CC_HOME; // the Classic Controller's
    ASSERT(wl_xb_shotkey_held(&raw));
    raw.remotes[2].buttons = WL_WM_A | WL_WM_PLUS | WL_CC_PLUS;
    ASSERT_FALSE(wl_xb_shotkey_held(&raw));
    raw.pads[1].connected = true;
    raw.pads[1].buttons = WL_PAD_Z;
    ASSERT_FALSE(wl_xb_shotkey_held(&raw));
    raw.pads[1].buttons = WL_PAD_START;
    ASSERT_FALSE(wl_xb_shotkey_held(&raw));
    raw.pads[1].buttons = WL_PAD_Z | WL_PAD_START | WL_PAD_A;
    ASSERT(wl_xb_shotkey_held(&raw));
    PASS();
}

TEST gate(void) {
    WlXbShotkeyGate g;
    memset(&g, 0, sizeof g);
    ASSERT(wl_xb_shotkey_gate(&g, 0, false)); // the first, even at time 0
    ASSERT_FALSE(wl_xb_shotkey_gate(&g, 1999999, false));
    ASSERT_FALSE(wl_xb_shotkey_gate(&g, 2500000, true)); // a set being written
    ASSERT(wl_xb_shotkey_gate(&g, 2500000, false));
    ASSERT_FALSE(wl_xb_shotkey_gate(&g, 4400000, false));
    ASSERT(wl_xb_shotkey_gate(&g, 4500000, false));
    PASS();
}

// no harness running: a press is noted, then dropped without a set
TEST hold(void) {
    WlXbShotkeyHold h;
    memset(&h, 0, sizeof h);
    // a tap: a set when let go within 1 s
    ASSERT_EQ(WL_XB_SHOTKEY_NONE, wl_xb_shotkey_hold(&h, true, 100));
    ASSERT_EQ(WL_XB_SHOTKEY_NONE, wl_xb_shotkey_hold(&h, true, 500000));
    ASSERT_EQ(WL_XB_SHOTKEY_TAP, wl_xb_shotkey_hold(&h, false, 900000));
    ASSERT_EQ(WL_XB_SHOTKEY_NONE, wl_xb_shotkey_hold(&h, false, 950000));
    // held 1-2 s: nothing
    ASSERT_EQ(WL_XB_SHOTKEY_NONE, wl_xb_shotkey_hold(&h, true, 3000000));
    ASSERT_EQ(WL_XB_SHOTKEY_NONE, wl_xb_shotkey_hold(&h, true, 4500000));
    ASSERT_EQ(WL_XB_SHOTKEY_NONE, wl_xb_shotkey_hold(&h, false, 4600000));
    // held 2 s: leave, once, and no set when let go
    ASSERT_EQ(WL_XB_SHOTKEY_NONE, wl_xb_shotkey_hold(&h, true, 6000000));
    ASSERT_EQ(WL_XB_SHOTKEY_NONE, wl_xb_shotkey_hold(&h, true, 7999999));
    ASSERT_EQ(WL_XB_SHOTKEY_LEAVE, wl_xb_shotkey_hold(&h, true, 8000000));
    ASSERT_EQ(WL_XB_SHOTKEY_NONE, wl_xb_shotkey_hold(&h, true, 9000000));
    ASSERT_EQ(WL_XB_SHOTKEY_NONE, wl_xb_shotkey_hold(&h, false, 9100000));
    PASS();
}

TEST press_without_harness(void) {
    WlRawInput raw;
    memset(&raw, 0, sizeof raw);
    raw.remotes[0].connected = true;
    raw.remotes[0].buttons = WL_WM_HOME;
    wl_xb_shotkey_input(&raw);
    wl_xb_shotkey_input(&raw); // held: the same press
    wl_xb_shotkey_frame();
    ASSERT_EQ(0u, wl_xb_shotkey_presses());
    PASS();
}

TEST autoset_gate(void) {
    static WlXbAutosetGate g;
    uint64_t t = 5000000u;

    memset(&g, 0, sizeof g);
    ASSERT(wl_xb_autoset_gate(&g, t, 7));                                  // the first
    ASSERT(!wl_xb_autoset_gate(&g, t + 1000000u, 8));                      // within 30 s: none
    ASSERT(wl_xb_autoset_gate(&g, t + WL_XB_AUTOSET_GAP_US, 8));           // 30 s on, another kind
    ASSERT(!wl_xb_autoset_gate(&g, t + 2u * WL_XB_AUTOSET_GAP_US, 7));     // the same kind within 5 min
    ASSERT(wl_xb_autoset_gate(&g, t + WL_XB_AUTOSET_KIND_US, 7));          // 5 min on: again
    ASSERT(!wl_xb_autoset_gate(&g, t + 3u * WL_XB_AUTOSET_KIND_US, 7));    // a kind twice in a run at most
    for (unsigned k = 0; k < 20u; k++) {
        (void)wl_xb_autoset_gate(&g, t + WL_XB_AUTOSET_KIND_US + (k + 1u) * WL_XB_AUTOSET_GAP_US, 20u + k);
    }
    ASSERT_EQ(WL_XB_AUTOSET_MAX, g.taken); // ten in a run at most
    ASSERT(!wl_xb_autoset_gate(&g, t + 100u * WL_XB_AUTOSET_KIND_US, 99));
    ASSERT(wl_xb_autoset_gate(&g, 0, WL_XB_AUTOSET_KEYS + 1u) == false); // (a key past the table: folded, still limited)
    PASS();
}

// Every press counts: a burst of 6 presses while a set is written gives 6 sets (none refused): the first whose
// pictures can begin takes them, one waits for them while they cannot, a third gets the flight record alone; and
// "pressold" refuses them as before.
TEST a_burst_while_a_set_is_written_is_six_sets(void) {
    WlXbShotkeyRouter r;
    WlXbPressRoute got[6];
    uint64_t t = 10000000u;
    memset(&r, 0, sizeof r);
    ASSERT_EQ(WL_XB_PRESS_WHOLE, wl_xb_shotkey_route(&r, t, false, true)); // the first: a whole set
    // the burst while it is written: the pictures free at the 1st and the 4th, busy at the others
    static const bool k_pictures[6] = {true, false, false, true, false, false};
    unsigned refused = 0, whole = 0, pictures = 0, queued = 0, flight = 0;
    for (unsigned i = 0; i < 6u; i++) {
        got[i] = wl_xb_shotkey_route(&r, t + 200000u * (i + 1u), true, k_pictures[i] && !r.queued);
        refused += got[i] == WL_XB_PRESS_REFUSED;
        whole += got[i] == WL_XB_PRESS_WHOLE;
        pictures += got[i] == WL_XB_PRESS_PICTURES;
        queued += got[i] == WL_XB_PRESS_QUEUED;
        flight += got[i] == WL_XB_PRESS_FLIGHT;
        if (i == 2u) {
            wl_xb_shotkey_route_begun(&r); // (the one waiting has its pictures by the 4th)
        }
    }
    ASSERT_EQ(0u, refused);
    ASSERT_EQ(0u, whole);
    ASSERT_EQ(WL_XB_PRESS_PICTURES, got[0]);
    ASSERT_EQ(WL_XB_PRESS_QUEUED, got[1]);
    ASSERT_EQ(WL_XB_PRESS_FLIGHT, got[2]); // (one waits already)
    ASSERT_EQ(WL_XB_PRESS_PICTURES, got[3]);
    ASSERT_EQ(WL_XB_PRESS_QUEUED, got[4]);
    ASSERT_EQ(WL_XB_PRESS_FLIGHT, got[5]);
    ASSERT_EQ(6u, pictures + queued + flight);
    // the set written, 2 s on: a whole set again (none waiting)
    wl_xb_shotkey_route_begun(&r);
    ASSERT_EQ(WL_XB_PRESS_PICTURES, wl_xb_shotkey_route(&r, t + 1500000u, false, true)); // (within 2 s: no capture)
    ASSERT_EQ(WL_XB_PRESS_WHOLE, wl_xb_shotkey_route(&r, t + WL_XB_SHOTKEY_GAP_US, false, true));
    // a press waiting holds a whole set back: the next press has the flight record
    ASSERT_EQ(WL_XB_PRESS_QUEUED, wl_xb_shotkey_route(&r, t + 2u * WL_XB_SHOTKEY_GAP_US, true, false));
    ASSERT_EQ(WL_XB_PRESS_FLIGHT, wl_xb_shotkey_route(&r, t + 4u * WL_XB_SHOTKEY_GAP_US, false, true));
    // the badges' colours: one for each kind of set
    ASSERT(wl_xb_shotkey_mark_rgba(WL_XB_PRESS_WHOLE) != wl_xb_shotkey_mark_rgba(WL_XB_PRESS_PICTURES));
    ASSERT(wl_xb_shotkey_mark_rgba(WL_XB_PRESS_PICTURES) == wl_xb_shotkey_mark_rgba(WL_XB_PRESS_QUEUED));
    ASSERT(wl_xb_shotkey_mark_rgba(WL_XB_PRESS_FLIGHT) != wl_xb_shotkey_mark_rgba(WL_XB_PRESS_PICTURES));
    ASSERT_STR_EQ("flight", wl_xb_shotkey_route_name(WL_XB_PRESS_FLIGHT));
    PASS();
}

TEST pressold_refuses_while_written_as_before(void) {
    WlXbShotkeyRouter r;
    memset(&r, 0, sizeof r);
    r.old = true;
    ASSERT_EQ(WL_XB_PRESS_WHOLE, wl_xb_shotkey_route(&r, 0, false, true));
    for (unsigned i = 0; i < 6u; i++) {
        ASSERT_EQ(WL_XB_PRESS_REFUSED, wl_xb_shotkey_route(&r, 300000u * (i + 1u), true, true));
    }
    ASSERT_EQ(WL_XB_PRESS_REFUSED, wl_xb_shotkey_route(&r, 1900000u, false, true)); // (2 s apart)
    ASSERT_EQ(WL_XB_PRESS_WHOLE, wl_xb_shotkey_route(&r, 2000000u, false, true));
    PASS();
}

// every set named after the run (run=): two apps of one SD card both wrote auto_01..04 over each other
TEST sets_named_by_the_run(void) {
    char name[64];

    wl_xb_shotkey_run_name("t36_03");
    wl_xb_shotkey_set_name(name, sizeof name, "auto", 1);
    ASSERT_STR_EQ("t36_03_auto_01", name);
    wl_xb_shotkey_set_name(name, sizeof name, "press", 123);
    ASSERT_STR_EQ("t36_03_press_123", name);
    wl_xb_shotkey_run_name("a b/c"); // (a file name's characters alone)
    wl_xb_shotkey_set_name(name, sizeof name, "press", 7);
    ASSERT_STR_EQ("a_b_c_press_07", name);
    wl_xb_shotkey_run_name("abcdefghijklmnopqrstuvwxyz0123456789"); // (24 characters at most)
    wl_xb_shotkey_set_name(name, sizeof name, "auto", 2);
    ASSERT_STR_EQ("abcdefghijklmnopqrstuvwx_auto_02", name);
    wl_xb_shotkey_run_name(NULL);
    wl_xb_shotkey_set_name(name, sizeof name, "auto", 3);
    ASSERT_STR_EQ("auto_03", name);
    wl_xb_shotkey_run_name("");
    wl_xb_shotkey_set_name(name, sizeof name, "press", 1);
    ASSERT_STR_EQ("press_01", name);
    PASS();
}

SUITE(shotkey) {
    RUN_TEST(sets_named_by_the_run);
    RUN_TEST(held);
    RUN_TEST(gate);
    RUN_TEST(hold);
    RUN_TEST(press_without_harness);
    RUN_TEST(autoset_gate);
    RUN_TEST(a_burst_while_a_set_is_written_is_six_sets);
    RUN_TEST(pressold_refuses_while_written_as_before);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(shotkey);
    GREATEST_MAIN_END();
}
