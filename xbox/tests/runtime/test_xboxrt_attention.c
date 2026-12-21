// SPDX-License-Identifier: MIT
// xbox/runtime/thread: the safe point's clear of the attention against an enqueue's raise, on the
// host's processors (thread.h, wl_xb_attention_clear).
// - The litmus: the holder clears the attention and reads the ready queue; a waker writes the queue
//   and raises the attention. Without a fence after the clear, the clear can land after the raise
//   with the queue read before the write (a load passing an older store: Intel SDM vol. 3A 8.2.3.4):
//   the attention down with a thread queued, the wake-up lost. Counted over many rounds with the
//   clear unfenced (the switch "oldattn"; a count, not checked: how often depends on the machine) and
//   fenced (none, checked).
// - The heal: a raise lost while the service thread waits for the lock comes back within its 500 ms
//   round, so a holder that only polls memory runs a safe point again; with "oldattn" it does not.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "greatest.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/irq.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/thread.h"

static WlXbThread *g_boot;

// ---- The litmus ----------------------------------------------------------------------------------

static volatile uint32_t g_go, g_done;  // the round the two threads run; how many have finished it
static volatile uintptr_t g_queue;      // the ready queue's head, as enqueue writes it
static uintptr_t g_seen[2];             // what the holder read, by round's parity
static bool g_fenced;
static uint32_t g_rounds;

static void wait_go(uint32_t round) {
    while (__atomic_load_n(&g_go, __ATOMIC_ACQUIRE) != round) {
    }
}

static void *holder_side(void *arg) {
    (void)arg;
    for (uint32_t r = 1; r <= g_rounds; r++) {
        wait_go(r);
        wl_xb_attention_clear(g_fenced);    // the safe point's clear
        g_seen[r & 1u] = g_queue;           // yield_if_due's read of g_ready
        __atomic_add_fetch(&g_done, 1u, __ATOMIC_RELEASE);
    }
    return NULL;
}

static void *waker_side(void *arg) {
    (void)arg;
    for (uint32_t r = 1; r <= g_rounds; r++) {
        wait_go(r);
        g_queue = (uintptr_t)r;             // enqueue's write of g_ready
        if (g_fenced) {
            __atomic_thread_fence(__ATOMIC_RELEASE);
        }
        g_xb_attention = 1;                 // and its raise
        __atomic_add_fetch(&g_done, 1u, __ATOMIC_RELEASE);
    }
    return NULL;
}

// Rounds of the pattern; the ones that ended with the attention down and the queue read empty.
static uint32_t lost_wakeups(uint32_t rounds, bool fenced) {
    static uint8_t stacks[2][65536] __attribute__((aligned(32)));
    WlPlatformThread h, w;
    uint32_t lost = 0;

    g_rounds = rounds;
    g_fenced = fenced;
    g_go = 0;
    g_done = 0;
    if (wl_platform_thread_create(&h, holder_side, NULL, stacks[0], sizeof stacks[0], WL_THREAD_PRIO_MAIN) != WL_OK ||
        wl_platform_thread_create(&w, waker_side, NULL, stacks[1], sizeof stacks[1], WL_THREAD_PRIO_MAIN) != WL_OK) {
        return UINT32_MAX;
    }
    for (uint32_t r = 1; r <= rounds; r++) {
        g_queue = 0;
        g_xb_attention = 1; // (a raise from before: the holder's safe point was called for it)
        __atomic_store_n(&g_done, 0u, __ATOMIC_SEQ_CST);
        __atomic_store_n(&g_go, r, __ATOMIC_RELEASE);
        while (__atomic_load_n(&g_done, __ATOMIC_ACQUIRE) != 2u) {
        }
        if (g_xb_attention == 0u && g_seen[r & 1u] == 0u) {
            lost++;
        }
    }
    (void)wl_platform_thread_join(h, NULL);
    (void)wl_platform_thread_join(w, NULL);
    g_xb_attention = 1;
    return lost;
}

TEST the_fenced_clear_loses_no_wakeup(void) {
    uint32_t rounds = 200000u;
    const char *env = getenv("WL_XB_TEST_LITMUS_ROUNDS");
    if (env != NULL) {
        rounds = (uint32_t)strtoul(env, NULL, 10);
    }
    uint32_t unfenced = lost_wakeups(rounds, false);
    uint32_t fenced = lost_wakeups(rounds, true);
    printf("attention litmus: %u rounds, %u wake-ups lost unfenced (oldattn), %u fenced\n", (unsigned)rounds,
           (unsigned)unfenced, (unsigned)fenced);
    ASSERT(unfenced != UINT32_MAX);
    ASSERT_EQ_FMT(0u, fenced, "%u");
    PASS();
}

// ---- The heal ------------------------------------------------------------------------------------

static volatile uint32_t g_handled;

static void handler(void *user, uint32_t reasons) {
    (void)user;
    (void)reasons;
    __atomic_add_fetch(&g_handled, 1u, __ATOMIC_SEQ_CST);
}

static bool service_queued(void) {
    for (unsigned ms = 0; ms < 10000u; ms++) {
        WlXbThread *head = wl_xb_thread_ready_head();
        if (head != NULL && head->is_service) {
            return true;
        }
        wl_platform_thread_sleep_us(1000);
    }
    return false;
}

// Interrupt work raised while the boot thread holds the lock; the service thread queues for it and
// its raise is then lost (cleared by hand). The holder polls memory, a safe point only when the
// attention is up, for `ms` at most: the ms until it ran one (UINT32_MAX: none).
static uint32_t ms_to_a_safe_point(bool old, uint32_t ms) {
    if (old) {
        g_xb_compat |= WL_XB_COMPAT_OLDATTN;
    } else {
        g_xb_compat &= ~WL_XB_COMPAT_OLDATTN;
    }
    wl_xb_service_raise(WL_XB_SVC_DEVICE);
    if (!service_queued()) {
        return UINT32_MAX - 1u;
    }
    wl_platform_thread_sleep_us(5000); // (its enqueue's raise is in)
    g_xb_attention = 0;                // lost
    uint64_t t0 = wl_platform_time_ms();
    for (;;) {
        uint64_t spent = wl_platform_time_ms() - t0;
        if (g_xb_attention != 0u) {
            wl_xb_safe_point();
            return (uint32_t)spent;
        }
        if (spent >= ms) {
            return UINT32_MAX;
        }
        wl_platform_thread_sleep_us(200);
    }
}

TEST a_lost_raise_heals_within_the_service_round(void) {
    WlXbThreadStats before, after;
    uint32_t handled = g_handled;

    // oldattn: the holder polls on and never looks (the "held off ... 0 safe points" of the host runs)
    ASSERT_EQ(UINT32_MAX, ms_to_a_safe_point(true, 1500u));
    ASSERT_EQ(handled, g_handled);
    wl_xb_safe_point(); // (its poll runs the work: the service thread goes back unqueued)
    ASSERT_EQ(handled + 1u, g_handled);
    ASSERT(wl_xb_thread_ready_head() == NULL);

    // the fix: the service thread raises it again at its next round
    wl_xb_thread_stats(&before);
    uint32_t ms = ms_to_a_safe_point(false, 3000u);
    wl_xb_thread_stats(&after);
    ASSERT(ms <= 1000u);
    ASSERT(after.attention_raises > before.attention_raises);
    ASSERT_EQ(handled + 2u, g_handled);
    ASSERT_EQ(g_boot, wl_xb_thread_lock_holder());
    g_xb_compat &= ~WL_XB_COMPAT_OLDATTN;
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
    if (wl_xb_mem_init(&cfg) != WL_OK || wl_xb_threads_init(&tcfg, &g_boot) != WL_OK) {
        return 2;
    }
    RUN_TEST(the_fenced_clear_loses_no_wakeup); // (before the service thread: nothing else raises)
    if (wl_xb_service_start(&sc) != WL_OK) {
        return 2;
    }
    RUN_TEST(a_lost_raise_heals_within_the_service_round);
    GREATEST_MAIN_END();
}
