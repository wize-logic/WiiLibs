// SPDX-License-Identifier: MIT
// The button held for the loader with no play harness (shotkey.h): the hold is seen in the vertical
// blank's interrupt work, with the guest lock held, while a title thread waits for the lock. The exit
// is asked for there and the work lets go of the lock, so the boot thread's wind-down (boot.c) ends
// within its bounds: the process's wait returns, the service thread stops, and the lock comes back to
// the boot thread from the title thread that held it. A console run left from there itself:
// the service thread parked mid-work, the title thread had the lock for good, both waits timed out,
// and the console hung on the way back to the loader. WL_XB_HOMEEXITOLD=1 runs it so (the test fails).
// Built twice: the service thread runs the work (the console's case), or (WL_XB_TEST_EXIT_POLL) the
// title thread's own safe point runs it.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/irq.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/shotkey.h"
#include "xbox/runtime/thread.h"

#if !defined(WL_XB_TEST_EXIT_POLL)
#define WL_XB_TEST_EXIT_POLL 0
#endif

static WlXbThread *g_boot;
static volatile uint32_t g_running, g_handled, g_on_service, g_home;

// the interrupt work: the controllers as input.c reads them each vertical blank, HOME held or not
static void handler(void *user, uint32_t reasons) {
    (void)user;
    (void)reasons;
    WlRawInput raw;
    memset(&raw, 0, sizeof raw);
    raw.remotes[0].connected = true;
    raw.remotes[0].buttons = __atomic_load_n(&g_home, __ATOMIC_SEQ_CST) != 0u ? WL_WM_HOME : 0u;
    WlXbThread *self = wl_xb_current();
    if (self != NULL && self->is_service) {
        __atomic_add_fetch(&g_on_service, 1u, __ATOMIC_SEQ_CST);
    }
    wl_xb_shotkey_input(&raw);
    __atomic_add_fetch(&g_handled, 1u, __ATOMIC_SEQ_CST); // (it came back: nothing parked in there)
}

// a title thread busy in its frame loop: it holds the lock, and lets the queued thread in at its
// yields (the service thread above it, the boot thread at its own priority), or its safe points
static void title(WlXbThread *self, void *user) {
    (void)self;
    (void)user;
    __atomic_store_n(&g_running, 1u, __ATOMIC_SEQ_CST);
    for (;;) {
        if (WL_XB_TEST_EXIT_POLL) {
            wl_xb_safe_point();
        } else {
            wl_xb_yield();
        }
    }
}

static bool until(volatile uint32_t *v, uint32_t value) {
    for (unsigned ms = 0; ms < 10000u; ms++) {
        if (__atomic_load_n(v, __ATOMIC_SEQ_CST) >= value) {
            return true;
        }
        wl_platform_thread_sleep_us(1000);
    }
    return false;
}

TEST the_hold_from_the_interrupt_work_ends_the_title_in_bounds(void) {
    WlXbThread *t = NULL;

    ASSERT_EQ(WL_OK, wl_xb_thread_create_host("title", title, NULL, 0, WL_XB_PRIORITY_NORMAL, &t));
    wl_xb_unlock(g_boot);
    ASSERT(until(&g_running, 1u));
    // HOME down at one vertical blank, still down 2 s later: the hold's exit
    __atomic_store_n(&g_home, 1u, __ATOMIC_SEQ_CST);
    wl_xb_service_raise(WL_XB_SVC_DEVICE);
    ASSERT(until(&g_handled, 1u));
    wl_platform_thread_sleep_ms(WL_XB_SHOTKEY_LEAVE_US / 1000u + 100u);
    wl_xb_service_raise(WL_XB_SVC_DEVICE);
    ASSERT(until(&g_handled, 2u)); // (the work came back from the exit)
    if (!WL_XB_TEST_EXIT_POLL) {
        ASSERT(g_on_service >= 2u); // (the console's case: the service thread ran it)
    }
    ASSERT_EQ(0, wl_xb_process_wait());

    // boot.c's wind-down, with its waits bounded as there
    uint64_t t0 = wl_platform_time_ms();
    ASSERT(wl_xb_service_stop_within(3000));
    uint64_t stop_ms = wl_platform_time_ms() - t0;
    t0 = wl_platform_time_ms();
    ASSERT(wl_xb_lock_within(g_boot, 3000));
    uint64_t lock_ms = wl_platform_time_ms() - t0;
    ASSERT_EQ(g_boot, wl_xb_thread_lock_holder());
    ASSERT(stop_ms < 1000u);
    ASSERT(lock_ms < 1000u);
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    WlXbMemConfig cfg;
    WlXbThreadConfig tcfg;
    WlXbServiceConfig sc;

    GREATEST_MAIN_BEGIN();
    wl_xb_mem_config_default(&cfg);
    wl_xb_thread_config_default(&tcfg);
    wl_xb_service_config_default(&sc);
    sc.vblank = false;
    wl_xb_service_set_handler(handler, NULL);
    const char *old = getenv("WL_XB_HOMEEXITOLD");
    wl_xb_shotkey_home_exit_old(old != NULL && old[0] != '\0' && strcmp(old, "0") != 0);
    if (wl_xb_mem_init(&cfg) != WL_OK || wl_xb_threads_init(&tcfg, &g_boot) != WL_OK ||
        wl_xb_service_start(&sc) != WL_OK) {
        return 2;
    }
    RUN_TEST(the_hold_from_the_interrupt_work_ends_the_title_in_bounds);
    GREATEST_MAIN_END();
}
