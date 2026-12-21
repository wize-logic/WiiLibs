// SPDX-License-Identifier: MIT
// xbox/runtime/thread: fibers (thread.h, "Fibers"; XAPI's are xbox/kernel/xapi_fiber.c). A switch keeps each
// fiber's guest registers, a made fiber's first turn starts it with the switcher's registers, the guest lock stays
// with the thread (no hand-off counted), a parked or never started fiber is destroyed, and a made fiber whose start
// returns ends its guest thread from the thread's own host thread (its exit lands where it always did).
#include <stdint.h>
#include <string.h>

#include "greatest.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/regs.h"
#include "xbox/runtime/thread.h"

static WlXbThread *g_boot;
static WlXbFiber *g_root, *g_a;
static uint32_t g_seen[8];
static uint32_t g_turns;

// fiber A: sees the switcher's registers, sets its own, switches back; twice
static void fiber_a(WlXbFiber *self, void *user) {
    (void)user;
    WL_ASSERT(wl_xb_fiber_current() == self);
    g_seen[g_turns++] = g_ebx;  // the root's (its first turn)
    g_ebx = 0xA1u;
    wl_xb_fiber_switch(g_root);
    g_seen[g_turns++] = g_ebx;  // its own again
    g_ebx = 0xA2u;
    wl_xb_fiber_switch(g_root);
    g_seen[g_turns++] = 0xDEADu; // (destroyed while parked: never back here)
}

TEST a_switch_keeps_each_fibers_registers_and_the_lock(void) {
    WlXbThreadStats before, after;
    g_root = wl_xb_fiber_root();
    ASSERT(g_root != NULL);
    ASSERT_EQ(g_root, wl_xb_fiber_root());
    ASSERT_EQ(g_root, wl_xb_fiber_current());
    g_a = wl_xb_fiber_make(fiber_a, NULL, 64u << 10);
    ASSERT(g_a != NULL);
    uint32_t switches = wl_xb_fiber_switches();
    wl_xb_thread_stats(&before);
    g_ebx = 0x11u;
    wl_xb_fiber_switch(g_a);
    ASSERT_EQ(g_root, wl_xb_fiber_current());
    ASSERT_EQ(0x11u, g_ebx);     // the root's, kept
    ASSERT_EQ(1u, g_turns);
    ASSERT_EQ(0x11u, g_seen[0]); // A started with the switcher's
    ASSERT(wl_xb_lock_held());   // (the host thread that runs is the holder again)
    g_ebx = 0x12u;
    wl_xb_fiber_switch(g_a);
    ASSERT_EQ(0x12u, g_ebx);
    ASSERT_EQ(2u, g_turns);
    ASSERT_EQ(0xA1u, g_seen[1]); // A's own
    wl_xb_thread_stats(&after);
    ASSERT_EQ(before.handoffs, after.handoffs); // the guest lock never moved
    ASSERT_EQ(switches + 4u, wl_xb_fiber_switches());
    // the running fiber and the root are not destroyed; the parked A is, and one never started
    ASSERT(!wl_xb_fiber_destroy(g_root));
    ASSERT(wl_xb_fiber_destroy(g_a));
    WlXbFiber *never = wl_xb_fiber_make(fiber_a, NULL, 0);
    ASSERT(never != NULL);
    ASSERT(wl_xb_fiber_destroy(never));
    ASSERT_EQ(2u, g_turns);
    PASS();
}

// a guest thread (a host one) that makes a fiber and switches to it; the fiber's start returns: the thread ends
static volatile uint32_t g_ended_step;

static void ending_fiber(WlXbFiber *self, void *user) {
    (void)self;
    (void)user;
    __atomic_store_n(&g_ended_step, 2u, __ATOMIC_SEQ_CST);
}

static void fiber_thread(WlXbThread *t, void *user) {
    (void)t;
    (void)user;
    WlXbFiber *root = wl_xb_fiber_root();
    WlXbFiber *f = wl_xb_fiber_make(ending_fiber, NULL, 0);
    if (root == NULL || f == NULL) {
        return;
    }
    __atomic_store_n(&g_ended_step, 1u, __ATOMIC_SEQ_CST);
    wl_xb_fiber_switch(f);
    __atomic_store_n(&g_ended_step, 99u, __ATOMIC_SEQ_CST); // (the thread ended in the switch: never here)
}

TEST a_fiber_whose_start_returns_ends_its_thread(void) {
    WlXbThread *t = NULL;
    ASSERT_EQ(WL_OK, wl_xb_thread_create_host("fibers", fiber_thread, NULL, 0, WL_XB_PRIORITY_NORMAL, &t));
    for (unsigned i = 0; i < 2000u && !__atomic_load_n(&t->terminated, __ATOMIC_SEQ_CST); i++) {
        (void)wl_xb_wait(g_boot, 5);
    }
    ASSERT(t->terminated);
    ASSERT_EQ(2u, g_ended_step);
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    WlXbMemConfig cfg;
    WlXbThreadConfig tcfg;
    wl_xb_mem_config_default(&cfg);
    wl_xb_thread_config_default(&tcfg);
    if (wl_xb_mem_init(&cfg) != WL_OK || wl_xb_threads_init(&tcfg, &g_boot) != WL_OK) {
        return 1;
    }
    GREATEST_MAIN_BEGIN();
    RUN_TEST(a_switch_keeps_each_fibers_registers_and_the_lock);
    RUN_TEST(a_fiber_whose_start_returns_ends_its_thread);
    GREATEST_MAIN_END();
}
