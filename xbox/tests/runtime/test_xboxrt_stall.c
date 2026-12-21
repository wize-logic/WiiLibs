// SPDX-License-Identifier: MIT
// xbox/runtime/thread: the stall watch and a host call the lock's holder keeps the lock through. In
// the deterministic mode wl_xb_block_begin gives nothing up (its clock does not see the card), so a
// file's flush of 20-40 s on a busy disk (a checkpoint's copy over savegame.bin, a Z: cache slot's)
// left the watch's looks with no progress and ended a host run with "stall: no scheduling, the lock
// is guest4's". Such a call now counts as the guest moving on (up to WL_XB_HOST_CALL_STALL_MS); with
// the switch "oldstall" the same flush is a stall again. The service thread's 10 s looks are the
// test's calls of wl_xb_thread_stall_check: three looks inside one call stand for a 30 s flush.
#include <stdint.h>

#include "greatest.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/irq.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/thread.h"

static WlXbThread *g_boot;

// The watch alone: three 10 s looks inside a call of 30 s report nothing; the same looks with no
// call report the stall at the second quiet one (20 s); a call past the bound counts as quiet again.
TEST a_host_call_is_progress_for_the_watch(void) {
    WlXbStallWatch w = {0};
    g_xb_compat &= ~WL_XB_COMPAT_OLDSTALL;
    ASSERT_EQ_FMT(0u, wl_xb_stall_watch_look_call(&w, 7u, 0u), "%u");
    for (uint64_t ms = 10000u; ms <= 30000u; ms += 10000u) {
        ASSERT_EQ_FMT(0u, wl_xb_stall_watch_look_call(&w, 7u, ms), "%u");
    }
    // the call over, nothing moving: two quiet looks
    ASSERT_EQ_FMT(0u, wl_xb_stall_watch_look_call(&w, 7u, 0u), "%u");
    ASSERT_EQ_FMT(20u, wl_xb_stall_watch_look_call(&w, 7u, 0u), "%u");
    // a call that lasts past the bound: quiet looks again from there
    WlXbStallWatch v = {0};
    ASSERT_EQ_FMT(0u, wl_xb_stall_watch_look_call(&v, 9u, WL_XB_HOST_CALL_STALL_MS - 1u), "%u");
    ASSERT_EQ_FMT(0u, wl_xb_stall_watch_look_call(&v, 9u, WL_XB_HOST_CALL_STALL_MS), "%u");
    ASSERT_EQ_FMT(20u, wl_xb_stall_watch_look_call(&v, 9u, WL_XB_HOST_CALL_STALL_MS + 10000u), "%u");
    // oldstall: the call is not looked at (wl_xb_stall_watch_look)
    WlXbStallWatch o = {0};
    g_xb_compat |= WL_XB_COMPAT_OLDSTALL;
    ASSERT_EQ_FMT(0u, wl_xb_stall_watch_look_call(&o, 3u, 1000u), "%u");
    ASSERT_EQ_FMT(0u, wl_xb_stall_watch_look_call(&o, 3u, 11000u), "%u");
    ASSERT_EQ_FMT(20u, wl_xb_stall_watch_look_call(&o, 3u, 21000u), "%u");
    g_xb_compat &= ~WL_XB_COMPAT_OLDSTALL;
    PASS();
}

// The service thread's status looks during one flush the holder keeps the lock through, as the
// deterministic mode's file_flush (nt_file.c) and the title's checkpoint copy make it: `looks` looks
// with nothing else moving; the seconds of the first stall line (0: none).
static uint32_t looks_in_a_kept_call(unsigned looks, bool *kept) {
    uint32_t reported = 0;
    // (the watch's state from the looks before: the first look here sees new progress)
    (void)wl_xb_thread_stall_check(0x5A5A0000u);
    WlXbThread *self = wl_xb_block_begin();
    *kept = self == NULL && wl_xb_thread_host_call_ms() != 0u;
    for (unsigned i = 0; i < looks && reported == 0u; i++) {
        reported = wl_xb_thread_stall_check(0u);
    }
    wl_xb_block_end(self);
    return reported;
}

TEST a_flush_the_holder_keeps_the_lock_through_is_no_stall(void) {
    ASSERT(wl_xb_deterministic());
    ASSERT_EQ(g_boot, wl_xb_thread_lock_holder());
    WlXbThreadStats before, after;
    bool kept = false;

    // the fix: a 30 s flush (three looks) and a 110 s one (eleven) report nothing
    g_xb_compat &= ~WL_XB_COMPAT_OLDSTALL;
    wl_xb_thread_stats(&before);
    ASSERT_EQ_FMT(0u, looks_in_a_kept_call(3u, &kept), "%u");
    ASSERT(kept);
    ASSERT_EQ_FMT(0u, (unsigned)wl_xb_thread_host_call_ms(), "%u"); // (the end closed it)
    wl_xb_thread_stats(&after);
    ASSERT_EQ_FMT(before.kept_calls + 2u, after.kept_calls, "%u");
    ASSERT_EQ_FMT(0u, looks_in_a_kept_call(11u, &kept), "%u");
    // nested calls (a page-in in the middle of a kernel call's I/O): open until the outer one ends
    WlXbThread *outer = wl_xb_block_begin();
    WlXbThread *inner = wl_xb_block_begin();
    ASSERT(outer == NULL && inner == NULL);
    wl_xb_block_end(inner);
    ASSERT(wl_xb_thread_host_call_ms() != 0u);
    wl_xb_block_end(outer);
    ASSERT_EQ_FMT(0u, (unsigned)wl_xb_thread_host_call_ms(), "%u");
    // with no call at all the watch still reports a guest that does nothing (20 s)
    (void)wl_xb_thread_stall_check(0x5A5B0000u);
    ASSERT_EQ_FMT(0u, wl_xb_thread_stall_check(0u), "%u"); // (moved: the count without the 0x5A5B0000)
    ASSERT_EQ_FMT(0u, wl_xb_thread_stall_check(0u), "%u");
    ASSERT_EQ_FMT(20u, wl_xb_thread_stall_check(0u), "%u");

    // oldstall: the same 30 s flush is the stall line of the cadence run (20 s)
    g_xb_compat |= WL_XB_COMPAT_OLDSTALL;
    ASSERT_EQ_FMT(20u, looks_in_a_kept_call(3u, &kept), "%u");
    ASSERT_FALSE(kept); // (no call recorded)
    g_xb_compat &= ~WL_XB_COMPAT_OLDSTALL;
    PASS();
}

// The freeze watch's looks (10 s apart): a title with no new frame for 30 s is reported once; while
// a thread has been in host I/O for 20 s or more (a flush on a busy disk) the report is put off, said
// once, and comes when the I/O is over with still no frame, or at the bound; "oldstall" reports at 30 s.
TEST a_long_host_io_puts_the_freeze_report_off(void) {
    g_xb_compat &= ~WL_XB_COMPAT_OLDSTALL;
    WlXbFreezeWatch w = {0};
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&w, 5u, 0u)); // (a new flip)
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&w, 5u, 0u));
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&w, 5u, 0u));
    ASSERT_EQ(WL_XB_FREEZE_REPORT, wl_xb_freeze_watch_look(&w, 5u, 0u)); // 30 s
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&w, 5u, 0u));   // once a freeze
    // a frame again, then 30 s without one while a thread flushes for 25 s, 35 s, then the flush over
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&w, 6u, 0u));
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&w, 6u, 5000u));
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&w, 6u, 15000u));
    ASSERT_EQ(WL_XB_FREEZE_PUT_OFF, wl_xb_freeze_watch_look(&w, 6u, 25000u));
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&w, 6u, 35000u));
    ASSERT_EQ(WL_XB_FREEZE_REPORT, wl_xb_freeze_watch_look(&w, 6u, 0u)); // over, and still no frame
    // the flush over and frames again: nothing reported
    WlXbFreezeWatch v = {0};
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&v, 9u, 0u));
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&v, 9u, 10000u));
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&v, 9u, 20000u));
    ASSERT_EQ(WL_XB_FREEZE_PUT_OFF, wl_xb_freeze_watch_look(&v, 9u, 30000u));
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&v, 10u, 0u));
    // an I/O past the bound is a freeze
    WlXbFreezeWatch b = {0};
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&b, 3u, 0u));
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&b, 3u, WL_XB_HOST_CALL_STALL_MS));
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&b, 3u, WL_XB_HOST_CALL_STALL_MS));
    ASSERT_EQ(WL_XB_FREEZE_REPORT, wl_xb_freeze_watch_look(&b, 3u, WL_XB_HOST_CALL_STALL_MS));
    // oldstall: the I/O is not looked at
    g_xb_compat |= WL_XB_COMPAT_OLDSTALL;
    WlXbFreezeWatch o = {0};
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&o, 4u, 0u));
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&o, 4u, 25000u));
    ASSERT_EQ(WL_XB_FREEZE_NONE, wl_xb_freeze_watch_look(&o, 4u, 25000u));
    ASSERT_EQ(WL_XB_FREEZE_REPORT, wl_xb_freeze_watch_look(&o, 4u, 25000u));
    g_xb_compat &= ~WL_XB_COMPAT_OLDSTALL;
    // what the watch reads: a host call the holder keeps the lock through (the deterministic mode's)
    const char *who = NULL;
    ASSERT_EQ_FMT(0u, (unsigned)wl_xb_thread_host_io_ms(&who), "%u");
    WlXbThread *self = wl_xb_block_begin();
    ASSERT(self == NULL);
    ASSERT(wl_xb_thread_host_io_ms(&who) != 0u);
    ASSERT(who != NULL);
    ASSERT_STR_EQ(g_boot->name, who);
    wl_xb_block_end(self);
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    WlXbMemConfig cfg;
    WlXbThreadConfig tcfg;

    GREATEST_MAIN_BEGIN();
    wl_xb_mem_config_default(&cfg);
    wl_xb_thread_config_default(&tcfg);
    tcfg.deterministic = true;
    if (wl_xb_mem_init(&cfg) != WL_OK || wl_xb_threads_init(&tcfg, &g_boot) != WL_OK) {
        return 2;
    }
    RUN_TEST(a_host_call_is_progress_for_the_watch);
    RUN_TEST(a_flush_the_holder_keeps_the_lock_through_is_no_stall);
    RUN_TEST(a_long_host_io_puts_the_freeze_report_off);
    GREATEST_MAIN_END();
}
