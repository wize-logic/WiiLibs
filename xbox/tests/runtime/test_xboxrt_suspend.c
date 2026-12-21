// SPDX-License-Identifier: MIT
// xbox/runtime/thread: SuspendThread on a running guest thread. A thread that suspends itself waits, the guest lock
// given up, until a resume makes its count 0 (JSRF's workers end each round so; DOA3's spinner is suspended by its
// main thread); one suspended by another while it is in the ready queue leaves the queue until its resume (it does not
// get the lock meanwhile); one suspended while it waits stops when its wait ends, until its resume.
#include <stdint.h>
#include <string.h>

#include "greatest.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/thread.h"

static WlXbThread *g_boot;
static volatile uint32_t g_step[3];

// the boot thread gives the lock up until `*word` is `want` (or 10 s pass): the other threads run meanwhile
static bool run_others_until(volatile uint32_t *word, uint32_t want) {
    for (unsigned i = 0; i < 2000u; i++) {
        if (__atomic_load_n(word, __ATOMIC_SEQ_CST) == want) {
            return true;
        }
        (void)wl_xb_wait(g_boot, 5);
    }
    return false;
}

// the boot thread gives the lock up for about `ms`
static void run_others_for(uint32_t ms) {
    for (uint32_t i = 0; i < ms / 5u; i++) {
        (void)wl_xb_wait(g_boot, 5);
    }
}

static void self_suspender(WlXbThread *self, void *user) {
    (void)user;
    __atomic_store_n(&g_step[0], 1u, __ATOMIC_SEQ_CST);
    uint32_t before = wl_xb_thread_suspend(self); // waits here until resumed
    __atomic_store_n(&g_step[0], before == 0u ? 2u : 99u, __ATOMIC_SEQ_CST);
}

TEST a_thread_that_suspends_itself_waits_until_resumed(void) {
    WlXbThread *t = NULL;
    ASSERT_EQ(WL_OK, wl_xb_thread_create_host("self", self_suspender, NULL, 0, WL_XB_PRIORITY_NORMAL, &t));
    ASSERT(run_others_until(&g_step[0], 1u));
    run_others_for(100);
    ASSERT_EQ(1u, g_step[0]); // (suspended: it does not go on)
    ASSERT_EQ(1u, t->suspend_count);
    ASSERT(t->suspend_waiting);
    ASSERT_EQ(1u, wl_xb_thread_resume(t));
    ASSERT(run_others_until(&g_step[0], 2u));
    ASSERT_EQ(0u, t->suspend_count);
    PASS();
}

static volatile uint32_t g_spins, g_stop;

// counts while it has the lock, giving it up to the boot thread when that is ready (it is queued again then)
static void spinner(WlXbThread *self, void *user) {
    (void)self;
    (void)user;
    __atomic_store_n(&g_step[1], 1u, __ATOMIC_SEQ_CST);
    while (!__atomic_load_n(&g_stop, __ATOMIC_SEQ_CST)) {
        __atomic_add_fetch(&g_spins, 1u, __ATOMIC_SEQ_CST);
        wl_xb_yield();
    }
    __atomic_store_n(&g_step[1], 2u, __ATOMIC_SEQ_CST);
}

TEST a_ready_thread_another_suspends_leaves_the_queue_until_resumed(void) {
    WlXbThread *t = NULL;
    ASSERT_EQ(WL_OK, wl_xb_thread_create_host("spinner", spinner, NULL, 0, WL_XB_PRIORITY_NORMAL, &t));
    ASSERT(run_others_until(&g_step[1], 1u));
    // (the boot thread back from its wait: the spinner gave it the lock at its yield and is queued again)
    ASSERT(t->ready && t->running_guest);
    ASSERT_EQ(0u, wl_xb_thread_suspend(t));
    ASSERT(t->suspend_held);
    ASSERT(!t->ready);
    uint32_t spins = g_spins;
    run_others_for(100);
    ASSERT_EQ(spins, g_spins); // (out of the queue: never handed the lock)
    ASSERT_EQ(1u, wl_xb_thread_resume(t));
    ASSERT(!t->suspend_held);
    run_others_for(20);
    ASSERT(g_spins > spins);
    __atomic_store_n(&g_stop, 1u, __ATOMIC_SEQ_CST);
    ASSERT(run_others_until(&g_step[1], 2u));
    PASS();
}

static void waiter(WlXbThread *self, void *user) {
    (void)user;
    __atomic_store_n(&g_step[2], 1u, __ATOMIC_SEQ_CST);
    (void)wl_xb_wait(self, WL_WAIT_FOREVER); // suspended meanwhile: it stops when this wait ends
    __atomic_store_n(&g_step[2], 2u, __ATOMIC_SEQ_CST);
}

TEST a_waiting_thread_another_suspends_stops_when_its_wait_ends(void) {
    WlXbThread *t = NULL;
    ASSERT_EQ(WL_OK, wl_xb_thread_create_host("waiter", waiter, NULL, 0, WL_XB_PRIORITY_NORMAL, &t));
    ASSERT(run_others_until(&g_step[2], 1u));
    ASSERT_EQ(0u, wl_xb_thread_suspend(t));
    wl_xb_wake(t);
    run_others_for(100);
    ASSERT_EQ(1u, g_step[2]); // (back from its wait, then stopped)
    ASSERT(t->suspend_waiting);
    ASSERT_EQ(1u, wl_xb_thread_resume(t));
    ASSERT(run_others_until(&g_step[2], 2u));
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
    RUN_TEST(a_thread_that_suspends_itself_waits_until_resumed);
    RUN_TEST(a_ready_thread_another_suspends_leaves_the_queue_until_resumed);
    RUN_TEST(a_waiting_thread_another_suspends_stops_when_its_wait_ends);
    GREATEST_MAIN_END();
}
