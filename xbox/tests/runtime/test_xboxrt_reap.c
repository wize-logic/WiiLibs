// SPDX-License-Identifier: MIT
// xbox/runtime/thread: what an ended thread gives back, and the FP state a new one starts with.
// - A thread's host stack and condition variable go back once the platform says its host thread has
//   finished (wl_platform_thread_finished), at wl_xb_thread_reap or the next thread's creation; a
//   thread that has passed its last statement but still runs (its host thread not finished) keeps
//   both, however long ago the statement was. With "reapgrace" (the argument `reapgrace`: the
//   switch's file and WL_XB_REAPGRACE) the stack goes back 2 s after the last statement whatever
//   the host thread does, and the condition never: a title that makes threads as it goes runs out
//   of libogc's 64 conditions (the platform's pool limit, wl_platform_os_pool_limit).
// - A new thread's x87 control word is the Xbox kernel's 0x027F (53-bit precision), its status word
//   clear and MXCSR 0x1F80; with "oldx87" (the same argument) the processor's reset, 0x037F and
//   condition codes 0x4000.
// - A thread's TLS is the Xbox's (XAPI's thread start and index, 3911's and 5849's): TlsData at StackBase - (the TLS
//   rounded up to 16, plus 4), its first word (the slot [StackBase + index * 4], index -TlsDataSize / 4) TlsData + 4,
//   the template after it; with "oldtls" (g_xb_compat's WL_XB_COMPAT_OLDTLS) as before: TlsData an area below the
//   slot, the slot holding its address and the template at it.
#include <stdint.h>
#include <string.h>

#include "greatest.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/regs.h"
#include "xbox/runtime/thread.h"

static bool g_old; // the switches reapgrace and oldx87 on
static WlXbThread *g_boot;

// waits up to 10 s for `done(t)`, without the guest lock
static bool wait_for(bool (*done)(WlXbThread *), WlXbThread *t) {
    for (unsigned ms = 0; ms < 10000u; ms++) {
        if (done(t)) {
            return true;
        }
        wl_platform_thread_sleep_us(1000);
    }
    return false;
}

static bool host_finished(WlXbThread *t) {
    return __atomic_load_n(&t->terminated, __ATOMIC_SEQ_CST) && wl_platform_thread_finished(t->host);
}

static bool host_done(WlXbThread *t) {
    return __atomic_load_n(&t->host_done_ms, __ATOMIC_SEQ_CST) != 0;
}

// the end of a thread: its host thread finished, or ("reapgrace": detached, the platform's to ask no
// more) its last statement noted and a moment for the rest
static bool ended(WlXbThread *t) {
    if (!g_old) {
        return wait_for(host_finished, t);
    }
    bool done = wait_for(host_done, t);
    wl_platform_thread_sleep_ms(20);
    return done;
}

// ---- The FP state a new thread starts with ------------------------------------------------------
static volatile uint32_t g_seen_cw, g_seen_cc, g_seen_mxcsr;

static void read_fp(WlXbThread *self, void *user) {
    (void)self;
    (void)user;
    g_seen_cw = g_fp_control_word;
    g_seen_cc = g_fp_cc;
    g_seen_mxcsr = g_mxcsr;
}

TEST a_new_thread_starts_with_the_kernels_fp_state(void) {
    WlXbThread *t = NULL;
    g_seen_cw = g_seen_cc = g_seen_mxcsr = 0xFFFFu;
    ASSERT_EQ(WL_OK, wl_xb_thread_create_host("fp", read_fp, NULL, 4096, WL_XB_PRIORITY_NORMAL, &t));
    wl_xb_unlock(g_boot);
    bool ended = wait_for(host_done, t);
    wl_xb_lock(g_boot);
    ASSERT(ended);
    ASSERT_EQ_FMT(g_old ? 0x037Fu : 0x027Fu, (unsigned)g_seen_cw, "%04x");
    ASSERT_EQ_FMT(g_old ? 0x4000u : 0u, (unsigned)g_seen_cc, "%04x");
    ASSERT_EQ_FMT(0x1F80u, (unsigned)g_seen_mxcsr, "%04x");
    // the boot thread (the title's entry) too: wl_xb_threads_init made it the same way
    ASSERT_EQ_FMT(g_old ? 0x037Fu : 0x027Fu, (unsigned)g_fp_control_word, "%04x");
    PASS();
}

// ---- The TLS ------------------------------------------------------------------------------------
static void does_nothing(WlXbThread *self, void *user) {
    (void)self;
    (void)user;
}

TEST a_threads_tls_is_laid_out_as_the_xboxs(void) {
    for (int old = 0; old < 2; old++) {
        uint32_t tmpl = 0;
        ASSERT_EQ(WL_OK, wl_xb_va_alloc(&tmpl, WL_XB_PAGE, 0x00100000u, WL_XB_PROT_READWRITE));
        for (uint32_t i = 0; i < 8u; i++) {
            wl_xb_wr8(tmpl + i, (uint8_t)(0xA0u + i));
        }
        // 8 bytes of data and 140 of zero fill: 148, 160 rounded, TlsDataSize 164 (Burnout 3's 144 the same way)
        wl_xb_thread_set_tls_template(tmpl, 8u, 140u);
        uint32_t compat = g_xb_compat;
        g_xb_compat = old ? (compat | WL_XB_COMPAT_OLDTLS) : (compat & ~WL_XB_COMPAT_OLDTLS);
        WlXbThread *t = NULL;
        WlResult r = wl_xb_thread_create_host("tls", does_nothing, NULL, 4096, WL_XB_PRIORITY_NORMAL, &t);
        g_xb_compat = compat;
        wl_xb_thread_set_tls_template(0, 0, 0);
        ASSERT_EQ(WL_OK, r);
        uint32_t top = t->stack_top, slot = top - 164u; // [StackBase + index * 4], the index -41
        ASSERT_EQ_FMT(top, wl_xb_rd32(t->kthread + 0x1Cu), "%08x");
        uint32_t tls_data = wl_xb_rd32(t->kthread + 0x28u);
        uint32_t data = wl_xb_rd32(slot); // what the compiler's TLS access adds the variable's offset to
        if (!old) {
            ASSERT_EQ_FMT(slot, tls_data, "%08x");
            ASSERT_EQ_FMT(slot + 4u, data, "%08x");
        } else {
            ASSERT_EQ_FMT(tls_data, data, "%08x");
            ASSERT(tls_data + 148u <= slot);
        }
        for (uint32_t i = 0; i < 148u; i++) {
            ASSERT_EQ_FMT(i < 8u ? 0xA0u + i : 0u, (unsigned)wl_xb_rd8(data + i), "%02x");
        }
        wl_xb_unlock(g_boot);
        bool ended = wait_for(host_done, t);
        wl_xb_lock(g_boot);
        ASSERT(ended);
    }
    PASS();
}

// ---- A thread past its last statement whose host thread still runs ------------------------------
static WlPlatformSemaphore g_at_end, g_go;

// stands for a thread whose last statement ran (terminated, its time noted 3 s ago) and whose host
// thread a higher priority keeps from its end: it waits on `g_go` before it returns
static void lingers(WlXbThread *self, void *user) {
    (void)user;
    __atomic_store_n(&self->terminated, true, __ATOMIC_SEQ_CST);
    __atomic_store_n(&self->host_done_ms, ((uint32_t)wl_platform_time_ms() - 3000u) | 1u, __ATOMIC_SEQ_CST);
    wl_platform_sem_post(g_at_end);
    wl_platform_sem_wait(g_go);
}

static uint32_t conds_ours(void) {
    WlPlatformPool pools[WL_POOL_COUNT];
    wl_platform_os_pools(pools);
    return pools[WL_POOL_COND].ours;
}

TEST a_stack_goes_back_only_once_its_host_thread_has_finished(void) {
    WlXbThread *t = NULL;
    ASSERT_EQ(WL_OK, wl_platform_sem_create(&g_at_end, 0, 1));
    ASSERT_EQ(WL_OK, wl_platform_sem_create(&g_go, 0, 1));
    (void)wl_xb_thread_reap(); // (the thread before's: the creation below would reap it)
    uint32_t conds_before = conds_ours();
    ASSERT_EQ(WL_OK, wl_xb_thread_create_host("lingers", lingers, NULL, 4096, WL_XB_PRIORITY_NORMAL, &t));
    ASSERT_EQ(conds_before + 1u, conds_ours());
    wl_xb_unlock(g_boot);
    wl_platform_sem_wait(g_at_end);
    // its last statement 3 s ago, its host thread not finished
    ASSERT_FALSE(wl_platform_thread_finished(t->host));
    uint32_t freed = wl_xb_thread_reap();
    if (g_old) {
        // the timer's reap: the stack is given back under a thread still on it (on the console)
        ASSERT_EQ(1u, freed);
        ASSERT_EQ(NULL, t->host_stack);
    } else {
        ASSERT_EQ(0u, freed);
        ASSERT(t->host_stack != NULL);
        ASSERT(t->cond.id != 0u);
    }
    __atomic_store_n(&t->host_done_ms, 0u, __ATOMIC_SEQ_CST); // (its end notes it again)
    wl_platform_sem_post(g_go);
    bool finished = ended(t);
    wl_xb_lock(g_boot);
    ASSERT(finished);
    freed = wl_xb_thread_reap();
    if (g_old) {
        ASSERT_EQ(0u, freed);
        ASSERT(t->cond.id != 0u); // never given back
        ASSERT_EQ(conds_before + 1u, conds_ours());
    } else {
        ASSERT_EQ(1u, freed);
        ASSERT_EQ(NULL, t->host_stack);
        ASSERT_EQ(0u, t->cond.id);
        ASSERT_EQ(conds_before, conds_ours());
        ASSERT_FALSE(t->host_joinable);
        // a wake or a resume of the ended thread signals nothing
        wl_xb_wake(t);
        ASSERT_EQ(0u, wl_xb_thread_resume(t));
    }
    wl_platform_sem_destroy(g_go);
    wl_platform_sem_destroy(g_at_end);
    PASS();
}

// ---- Threads made as a title goes: the condition pool -------------------------------------------
static void quick(WlXbThread *self, void *user) {
    (void)self;
    (void)user;
}

TEST threads_made_one_after_another_do_not_run_out_of_conditions(void) {
    // the pool held to 8 more than in use now: 24 threads one after another need 24 conditions in
    // all, one at a time once each goes back
    WlPlatformPool pools[WL_POOL_COUNT];
    wl_platform_os_pools(pools);
    wl_platform_os_pool_limit(WL_POOL_COND, pools[WL_POOL_COND].used + 8u);
    uint32_t made = 0;
    WlResult r = WL_OK;
    for (; made < 24u; made++) {
        WlXbThread *t = NULL;
        r = wl_xb_thread_create_host("quick", quick, NULL, 4096, WL_XB_PRIORITY_NORMAL, &t);
        if (r != WL_OK) {
            break;
        }
        wl_xb_unlock(g_boot);
        bool finished = ended(t);
        wl_xb_lock(g_boot);
        ASSERT(finished);
    }
    WlPlatformPool after[WL_POOL_COUNT];
    wl_platform_os_pools(after);
    wl_platform_os_pool_limit(WL_POOL_COND, 0);
    if (g_old) {
        // each thread kept its condition: the ninth found the pool full
        ASSERT_EQ(8u, made);
        ASSERT(r != WL_OK);
        ASSERT(after[WL_POOL_COND].refused > pools[WL_POOL_COND].refused);
    } else {
        ASSERT_EQ(24u, made);
        ASSERT_EQ(pools[WL_POOL_COND].refused, after[WL_POOL_COND].refused);
        ASSERT(after[WL_POOL_COND].used <= pools[WL_POOL_COND].used + 1u); // (the last one's, until a reap)
    }
    PASS();
}

TEST set_up(void) {
    WlXbMemConfig cfg;
    WlXbThreadConfig tcfg;
    wl_xb_mem_config_default(&cfg);
    wl_xb_thread_config_default(&tcfg);
    ASSERT_FALSE(tcfg.reap_grace); // (the defaults: the new behaviours)
    ASSERT_FALSE(tcfg.x87_old);
    tcfg.reap_grace = g_old;
    tcfg.x87_old = g_old;
    ASSERT_EQ(WL_OK, wl_xb_mem_init(&cfg));
    ASSERT_EQ(WL_OK, wl_xb_threads_init(&tcfg, &g_boot));
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "reapgrace") == 0) {
        g_old = true;
        argv[1] = argv[0];
        argc--;
        argv++;
    }
    GREATEST_MAIN_BEGIN();
    RUN_TEST(set_up);
    RUN_TEST(a_new_thread_starts_with_the_kernels_fp_state);
    RUN_TEST(a_threads_tls_is_laid_out_as_the_xboxs);
    RUN_TEST(a_stack_goes_back_only_once_its_host_thread_has_finished);
    RUN_TEST(threads_made_one_after_another_do_not_run_out_of_conditions);
    GREATEST_MAIN_END();
}
