// SPDX-License-Identifier: MIT
// xbox/runtime's guest memory on the Wii's MMU, as a console program (wl_xboxrt_console.dol, run in
// Dolphin with --mmu): the hashed page table filled by first-touch DSIs, the user and window views
// of one physical page, a pinned contiguous allocation that moves a user page (its frame goes with
// it), PTE groups made to overflow (evictions, and the pages fault back in), device accesses
// emulated through the DSI trampoline and the PowerPC decoder, with live FP state across a thousand
// of them, and demand paging: 12 MB of pages over 8 MB of frames, zero pages giving their frames
// back in the DSI's exception context and, when a card is there for the swap file, changed pages
// written out in batches and read back through the trampoline; and the write watch over the MMU's
// C bits: a store seen (also to a page whose TLB entry had C already: the watch clears it in the
// table and the TLB), reads and a swap-out and read back not. The DSI handler's rules (dsi_plan.h):
// lmw and stmw across a page boundary into untouched pages (the access's width from its
// instruction), and paired-single second halves (f1-f5, f14-f16) kept across a device fault whose
// device model writes those registers (the trampoline's psq_st/psq_l; "olddsifp" loses them on the
// console, where lfd leaves ps1 as the model left it, though not in Dolphin). The floating-point catcher
// (wl/platform/fpcatch.h): inf - inf caught at its instruction, run again with VE off (the default NaN),
// VE back after the trace (a second one caught too); where FP enabled exceptions are not modelled
// nothing is caught ("XBRT skip fpcatch_trap") and the results are the same. Prints "XBRT ok <name>" per check,
// " XBRT FAIL <name>" on a failure, "XBRT skip <name>" for a check that cannot run, and
// "XBRT DONE pass=<n> fail=<n>" at the end.
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "wl/platform/fpcatch.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mmio.h"
#if defined(WL_XBRT_HAVE_FPSELFTEST)
#include "xbox/runtime/fpselftest.h"
#endif

#define TAG "xbrt"
#define DEV_VA 0xFE400000u

static int g_pass, g_fail;

static void check(const char *name, bool ok) {
    if (ok) {
        g_pass++;
        WL_LOG_I(TAG, "XBRT ok %s", name);
    } else {
        g_fail++;
        WL_LOG_E(TAG, " XBRT FAIL %s", name);
    }
}

// volatile: the compiler cannot see that a load from the device's address runs dev_read, so it
// would move the test's own stores to these past the faulting access (and its checks before it)
static volatile uint32_t g_regs[64];
static volatile uint32_t g_reads, g_writes;

static uint32_t dev_read(void *user, uint32_t off, unsigned size) {
    (void)user;
    g_reads++;
    uint32_t w = g_regs[(off >> 2) & 63u];
    uint32_t shift = (off & 3u) * 8u;
    return size == 4 ? w : (w >> shift) & (size == 2 ? 0xFFFFu : 0xFFu);
}

static void dev_write(void *user, uint32_t off, uint32_t v, unsigned size) {
    (void)user;
    g_writes++;
    volatile uint32_t *w = &g_regs[(off >> 2) & 63u];
    uint32_t shift = (off & 3u) * 8u;
    uint32_t mask = size == 4 ? 0xFFFFFFFFu : ((size == 2 ? 0xFFFFu : 0xFFu) << shift);
    *w = (*w & ~mask) | ((v << (size == 4 ? 0 : shift)) & mask);
}

// A device model with FP code: f1-f5 (volatile) and f14-f16 (callee-saved: its prologue keeps their
// doubles with stfd, their second halves not) written with lfs, which fills both halves (BM 2.2.3).
static uint32_t dev_read_fp(void *user, uint32_t off, unsigned size) {
    static const float junk[2] __attribute__((aligned(8))) = {-7.0f, -9.0f};
    __asm__ volatile("lfs 1, 0(%0)\n\tlfs 2, 4(%0)\n\tlfs 3, 0(%0)\n\tlfs 4, 4(%0)\n\tlfs 5, 0(%0)\n\t"
                     "lfs 14, 0(%0)\n\tlfs 15, 4(%0)\n\tlfs 16, 0(%0)"
                     :
                     : "b"(junk)
                     : "fr1", "fr2", "fr3", "fr4", "fr5", "fr14", "fr15", "fr16");
    return dev_read(user, off, size);
}

#define MULTIPLE_REGS "r20", "r21", "r22", "r23", "r24", "r25", "r26", "r27", "r28", "r29", "r30", "r31"

// inf - inf, one instruction at the function's address (the catch's site)
double wl_xbrt_fpc_sub(double a, double b);
__asm__(".text\n.globl wl_xbrt_fpc_sub\nwl_xbrt_fpc_sub:\n    fsub 1, 1, 2\n    blr\n");

static void fpcatch_check(void) {
    check("fpcatch_install", wl_fpcatch_install(WL_FPCATCH_VE) == WL_OK);
    wl_fpcatch_thread_arm();
    volatile double inf = __builtin_inf();
    double r[2];
    r[0] = wl_xbrt_fpc_sub(inf, inf);
    r[1] = wl_xbrt_fpc_sub(inf, inf);
    volatile double third = 1.0 / 3.0; // (an operation that is not invalid: not caught)
    (void)third;
    wl_fpcatch_thread_disarm();
    uint64_t b[2];
    memcpy(b, r, sizeof b);
    bool nan_ok = b[0] == 0x7ff8000000000000ull && b[1] == 0x7ff8000000000000ull;
    WlFpcatchStats st;
    wl_fpcatch_stats(&st);
    uint32_t pc = 0, count = 0, kinds = 0;
    (void)wl_fpcatch_site(0, &pc, &count, &kinds);
    wl_fpcatch_log(TAG, true);
    if (st.events == 0) {
        WL_LOG_I(TAG, "XBRT skip fpcatch_trap (no FP enabled exception taken: not modelled here)");
        check("fpcatch_results", nan_ok);
    } else {
        check("fpcatch_trap", nan_ok && st.events == 2u && st.sites == 1u && count == 2u &&
                                  pc == (uint32_t)(uintptr_t)wl_xbrt_fpc_sub && kinds == WL_FPCATCH_K_ISI);
    }
}

#if defined(WL_XBRT_HAVE_FPSELFTEST)
// the FP self-test (xbox/runtime/fpselftest.h) on the Gekko: every case run (the paired singles too), its lines in
// the log for fptrace_check.py log; the verdicts are the console's to give (Dolphin's FPU is not the Gekko's)
static void fpselftest_check(void) {
    WlXbFpSelfTest t;

    (void)wl_xb_fpselftest_run("console", &t);
    WL_LOG_I(TAG, "XBRT fpselftest: %u cases, %u ok, %u another model, %u bound, %u DIFF, %u skipped; routines %u DIFF",
             t.cases, t.ok, t.other_model, t.bound, t.differ, t.skipped, t.routines_differ);
    check("fpselftest_ran", t.cases > 150u && t.skipped == 0u);
}
#endif

int main(void) {
    wl_platform_system_init();
    wl_platform_log_init(NULL);
    WL_LOG_I(TAG, "XBRT START xbox/runtime on the MMU");
    // no wl_mem_init: its default would claim the regions malloc gives the frame pool from
    const uint32_t pool_bytes = 8u << 20;
    void *pool = memalign(WL_XB_PAGE, pool_bytes);
    check("frame_pool", pool != NULL);
    WlXbMemConfig cfg;
    wl_xb_mem_config_default(&cfg);
    cfg.htab_bytes = 64u << 10; // the smallest table: 1024 PTE groups
    cfg.frame_pools[0].base = pool;
    cfg.frame_pools[0].bytes = pool_bytes;
    // the paging checks' swap file, when there is a card (Dolphin's virtual one)
    bool card = wl_platform_fs_mount(WL_DEVICE_SD) == WL_OK;
    cfg.swap_path = card ? "sd:/wl_xboxrt_pagefile.sys" : NULL;
    cfg.swap_bytes = 16u << 20;
    WlResult r = wl_xb_mem_init(&cfg);
    check("mem_init", r == WL_OK);
    if (r != WL_OK) {
        WL_LOG_I(TAG, "XBRT DONE pass=%d fail=%d", g_pass, g_fail + 1);
        for (;;) {
            wl_platform_thread_sleep_ms(1000);
        }
    }

    // lazy commit: committed pages take no frame until touched
    WlXbMemStats st0, st1;
    uint32_t va = 0;
    check("commit", wl_xb_va_alloc(&va, 64u * WL_XB_PAGE, 0x00400000u, WL_XB_PROT_READWRITE) == WL_OK);
    wl_xb_mem_stats(&st0);
    check("lazy_before_touch", st0.frames == 0);
    for (uint32_t i = 0; i < 64; i++) {
        wl_xb_wr32(va + i * WL_XB_PAGE + 8u, 0xA0000000u | i); // a first touch: a DSI resolved in place
    }
    wl_xb_mem_stats(&st1);
    check("lazy_frames_on_touch", st1.frames == 64u && st1.faults_resolved >= 64u);
    bool same = true;
    for (uint32_t i = 0; i < 64; i++) {
        uint32_t phys = 0;
        same &= wl_xb_va_to_phys(va + i * WL_XB_PAGE, &phys);
        same &= wl_xb_rd32(WL_XB_WINDOW | (phys + 8u)) == (0xA0000000u | i); // the window: the same frame
        same &= wl_xb_rd32(va + i * WL_XB_PAGE + 8u) == (0xA0000000u | i);
    }
    check("user_and_window_alias", same);
    uint8_t b[4];
    wl_xb_copy_out(b, va + 8u, 4);
    check("little_endian_bytes", b[0] == 0x00 && b[3] == 0xA0);
    // a misaligned access across two pages
    wl_xb_wr32(va + WL_XB_PAGE - 2u, 0x11223344u);
    check("across_pages", wl_xb_rd32(va + WL_XB_PAGE - 2u) == 0x11223344u);
    // stmw of r20-r31 (48 bytes) from 8 bytes below a page boundary, both pages untouched; then lmw
    // the same way from two more untouched pages (zeros). The old rule mapped 8 bytes from DAR.
    {
        static const uint32_t words[12] = {0x01010101u, 0x02020202u, 0x03030303u, 0x04040404u, 0x05050505u, 0x06060606u,
                                           0x07070707u, 0x08080808u, 0x09090909u, 0x0A0A0A0Au, 0x0B0B0B0Bu, 0x0C0C0C0Cu};
        uint32_t mva = 0, back[12];
        WlXbMemStats sm0, sm1;
        check("multiple_commit", wl_xb_va_alloc(&mva, 4u * WL_XB_PAGE, 0x00800000u, WL_XB_PROT_READWRITE) == WL_OK);
        wl_xb_mem_stats(&sm0);
        volatile uint32_t *mp = wl_xb_ptr(mva + WL_XB_PAGE - 8u);
        const volatile uint32_t *lp = wl_xb_ptr(mva + 3u * WL_XB_PAGE - 8u);
        __asm__ volatile("lmw 20, 0(%0)\n\tstmw 20, 0(%1)" : : "b"(words), "b"(mp) : MULTIPLE_REGS, "memory");
        bool stored = true;
        for (uint32_t i = 0; i < 12u; i++) {
            stored &= mp[i] == words[i];
        }
        memset(back, 0xFF, sizeof back);
        __asm__ volatile("lmw 20, 0(%0)\n\tstmw 20, 0(%1)" : : "b"(lp), "b"(back) : MULTIPLE_REGS, "memory");
        bool loaded = true;
        for (uint32_t i = 0; i < 12u; i++) {
            loaded &= back[i] == 0;
        }
        wl_xb_mem_stats(&sm1);
        check("stmw_across_pages", stored && sm1.faults_resolved - sm0.faults_resolved >= 2u);
        check("lmw_across_pages", loaded && sm1.faults_resolved - sm0.faults_resolved >= 4u);
        wl_xb_va_release(mva, NULL);
    }

    // a pinned contiguous allocation over a user page: the page moves, its contents stay
    uint32_t p0 = 0, got = 0, p1 = 0;
    wl_xb_va_to_phys(va, &p0);
    p0 &= ~(WL_XB_PAGE - 1u);
    check("pin_over_user_page", wl_xb_phys_alloc(WL_XB_PAGE, p0, p0 + WL_XB_PAGE - 1u, 0, &got) == WL_OK && got == p0);
    wl_xb_va_to_phys(va, &p1);
    check("relocated_keeps_contents", (p1 & ~(WL_XB_PAGE - 1u)) != p0 && wl_xb_rd32(va + 8u) == 0xA0000000u &&
                                          wl_xb_rd32(WL_XB_WINDOW | ((p1 & ~(WL_XB_PAGE - 1u)) + 8u)) == 0xA0000000u);
    check("pinned_page_clean", wl_xb_rd32(WL_XB_WINDOW | (p0 + 8u)) == 0);

    // 24 pages 4 MB apart share their PTE groups (16 entries): some must be evicted and come back
    uint32_t far = 0x01000000u;
    check("sparse_reserve", wl_xb_va_reserve(&far, 24u * 0x00400000u, 0, WL_XB_PROT_READWRITE) == WL_OK);
    bool ok = true;
    for (uint32_t i = 0; i < 24; i++) {
        ok &= wl_xb_va_commit(far + i * 0x00400000u, WL_XB_PAGE, WL_XB_PROT_READWRITE) == WL_OK;
        wl_xb_wr32(far + i * 0x00400000u, 0xE0000000u | i);
    }
    for (uint32_t round = 0; round < 3; round++) {
        for (uint32_t i = 0; i < 24; i++) {
            ok &= wl_xb_rd32(far + i * 0x00400000u) == (0xE0000000u | i);
        }
    }
    WlXbMemStats st2;
    wl_xb_mem_stats(&st2);
    check("evictions_refault", ok && st2.pte_evictions > 0);

    // devices: the DSI slow path, the trampoline, the decoder
    WlXbDevice dev = {"fake", DEV_VA, 0x1000u, dev_read, dev_write, NULL};
    check("mmio_register", wl_xb_mmio_register(&dev) == WL_OK);
    g_regs[1] = 0x89ABCDEFu;
    check("mmio_read32", wl_xb_rd32(DEV_VA + 4u) == 0x89ABCDEFu);
    check("mmio_read16", wl_xb_rd16(DEV_VA + 4u) == 0xCDEFu);
    check("mmio_read8", wl_xb_rd8(DEV_VA + 6u) == 0xABu);
    wl_xb_wr32(DEV_VA + 8u, 0x01020304u);
    check("mmio_write32", g_regs[2] == 0x01020304u);
    wl_xb_wr16(DEV_VA + 0xEu, 0xAA55u);
    check("mmio_write16", g_regs[3] == 0xAA550000u);
    uint32_t v = 0;
    uint32_t ea = WL_XB_EA(DEV_VA + 4u);
    __asm__ volatile("lwbrx %0,0,%1" : "=r"(v) : "r"(ea) : "memory");
    check("mmio_lwbrx", v == 0x89ABCDEFu);
    __asm__ volatile("lwz %0,0(%1)" : "=r"(v) : "b"(ea) : "memory");
    check("mmio_lwz", v == 0xEFCDAB89u);
    uint32_t upd = WL_XB_EA(DEV_VA);
    __asm__ volatile("lwzu %0,4(%1)" : "=r"(v), "+b"(upd) : : "memory");
    check("mmio_lwzu", v == 0xEFCDAB89u && upd == WL_XB_EA(DEV_VA + 4u));
    __asm__ volatile("stwbrx %0,0,%1" : : "r"(0xCAFEF00Du), "r"(WL_XB_EA(DEV_VA + 0x10u)) : "memory");
    check("mmio_stwbrx", g_regs[4] == 0xCAFEF00Du);
    double acc = 1.0;
    uint32_t before = g_reads;
    for (int i = 0; i < 1000; i++) {
        acc = acc * 1.0001 + (double)(wl_xb_rd32(DEV_VA + 4u) & 1u);
    }
    check("mmio_fp_state", g_reads - before == 1000u && acc > 1000.0 && acc < 1200.0);
    // paired singles across a device fault: f1-f5 and f14-f16 loaded as pairs, a device read through
    // the trampoline whose model writes them (dev_read_fp), the pairs stored and compared
    {
        WlXbDevice fpdev = {"fakefp", DEV_VA + 0x20000u, 0x1000u, dev_read_fp, dev_write, NULL};
        static const float pairs[16] __attribute__((aligned(8))) = {1.5f,  2.5f,  3.5f,  4.5f,  5.5f,  6.5f,  7.5f,  8.5f,
                                                                    9.5f, 10.5f, 11.5f, 12.5f, 13.5f, 14.5f, 15.5f, 16.5f};
        static float out[16] __attribute__((aligned(8)));
        check("fpdev_register", wl_xb_mmio_register(&fpdev) == WL_OK);
        uint32_t fea = WL_XB_EA(DEV_VA + 0x20004u), fv = 0;
        before = g_reads;
        __asm__ volatile("psq_l 1, 0(%[k]), 0, 0\n\tpsq_l 2, 8(%[k]), 0, 0\n\tpsq_l 3, 16(%[k]), 0, 0\n\t"
                         "psq_l 4, 24(%[k]), 0, 0\n\tpsq_l 5, 32(%[k]), 0, 0\n\tpsq_l 14, 40(%[k]), 0, 0\n\t"
                         "psq_l 15, 48(%[k]), 0, 0\n\tpsq_l 16, 56(%[k]), 0, 0\n\t"
                         "lwbrx %[v], 0, %[ea]\n\t"
                         "psq_st 1, 0(%[o]), 0, 0\n\tpsq_st 2, 8(%[o]), 0, 0\n\tpsq_st 3, 16(%[o]), 0, 0\n\t"
                         "psq_st 4, 24(%[o]), 0, 0\n\tpsq_st 5, 32(%[o]), 0, 0\n\tpsq_st 14, 40(%[o]), 0, 0\n\t"
                         "psq_st 15, 48(%[o]), 0, 0\n\tpsq_st 16, 56(%[o]), 0, 0"
                         : [v] "=&r"(fv)
                         : [k] "b"(pairs), [o] "b"(out), [ea] "r"(fea)
                         : "fr1", "fr2", "fr3", "fr4", "fr5", "fr14", "fr15", "fr16", "memory");
        bool kept = g_reads - before == 1u && fv == 0x89ABCDEFu;
        for (unsigned i = 0; i < 16u; i++) {
            kept &= out[i] == pairs[i];
        }
        if (!kept) {
            WL_LOG_I(TAG, "XBRT slow_fp_pairs: f1 (%g, %g) f14 (%g, %g), read %08x", (double)out[0], (double)out[1],
                     (double)out[10], (double)out[11], (unsigned)fv);
        }
        check("slow_fp_pairs", kept);
    }
    // a mirrored page (mmio.h): reads from the copy (a load through a read-only PTE where the MMU keeps
    // stores out of one, else the DSI answered in exception context), a write the device's, a kept
    // store (the flush form) answered in the handler, FP state kept over a thousand of them
    WlXbDevice dev2 = {"fake2", DEV_VA + 0x10000u, 0x1000u, dev_read, dev_write, NULL};
    static WlXbMmioFastStore kept;
    kept.offset = 0x14u;
    kept.keep = ~0x10000u;
    kept.model = (uint32_t *)&g_regs[5];
    check("mirror_register", wl_xb_mmio_register(&dev2) == WL_OK);
    g_regs[6] = 0x13572468u;
    g_regs[5] = 0x3u;
    wl_xb_mmio_set_mirrors(true, false);
    check("mirror_map", wl_xb_mmio_mirror(DEV_VA + 0x10000u, &kept, 1u) == WL_OK);
    before = g_reads;
    uint32_t mea = WL_XB_EA(DEV_VA + 0x10018u);
    __asm__ volatile("lwbrx %0,0,%1" : "=r"(v) : "r"(mea) : "memory");
    check("mirror_lwbrx", v == 0x13572468u);
    __asm__ volatile("lwz %0,0(%1)" : "=r"(v) : "b"(mea) : "memory");
    check("mirror_lwz", v == 0x68245713u);
    check("mirror_read16", wl_xb_rd16(DEV_VA + 0x1001Au) == 0x1357u);
    check("mirror_no_device_read", g_reads == before);
    wl_xb_wr32(DEV_VA + 0x10018u, 0x0BADBEEFu);
    check("mirror_write", g_regs[6] == 0x0BADBEEFu && wl_xb_rd32(DEV_VA + 0x10018u) == 0x0BADBEEFu);
    volatile uint32_t *kp = wl_xb_ptr(DEV_VA + 0x10014u);
    *kp = *kp | WL_XB_LE32(0x10000u); // the kick's flush: or-in, then poll
    check("mirror_kept_store", g_regs[5] == 0x3u && WL_XB_LE32(*kp) == 0x3u);
    acc = 1.0;
    for (int i = 0; i < 1000; i++) {
        acc = acc * 1.0001 + (double)(wl_xb_rd32(DEV_VA + 0x10018u) & 1u);
    }
    check("mirror_fp_state", acc > 1000.0 && acc < 1200.0 && g_reads == before);
    WlXbMmioStats ms;
    wl_xb_mmio_stats(&ms);
    WL_LOG_I(TAG, "XBRT frames %u, faults %u, PTE evictions %u, device reads %u writes %u", (unsigned)st2.frames,
             (unsigned)st2.faults_resolved, (unsigned)st2.pte_evictions, (unsigned)ms.reads, (unsigned)ms.writes);

    // demand paging: 12 MB of pages over the 8 MB of frames
    const uint32_t many = 3072u;
    uint32_t big = 0;
    check("paging_commit", wl_xb_va_alloc(&big, many * WL_XB_PAGE, 0x02000000u, WL_XB_PROT_READWRITE) == WL_OK);
    WlXbMemStats pg0, pg1, pg2;
    wl_xb_mem_stats(&pg0);
    bool zero = true;
    for (uint32_t i = 0; i < many; i++) {
        zero &= wl_xb_rd32(big + i * WL_XB_PAGE + 0x40u) == 0; // read, never written
    }
    wl_xb_mem_stats(&pg1);
    // zero pages give their frames back in the DSI's exception context, with nothing to write
    check("paging_zero_pages", zero && pg1.frames <= pg1.frames_total && pg1.fast_evictions > pg0.fast_evictions &&
                                   pg1.clean_evictions - pg0.clean_evictions >= many - pg1.frames_total);
    if (pg1.swap_slots == 0) {
        WL_LOG_I(TAG, "XBRT skip paging_swap (no card for the swap file)");
    } else {
        // changed pages: written out in batches (the trampoline: the DSI's slow path) and read back
        for (uint32_t i = 0; i < many; i++) {
            wl_xb_wr32(big + i * WL_XB_PAGE + 0x80u, 0xB0000000u ^ (i * 0x9E3779B1u));
            wl_xb_wr32(big + i * WL_XB_PAGE + 0xF00u, i);
        }
        bool same_pages = true;
        double facc = 1.0;
        for (uint32_t round = 0; round < 2; round++) {
            for (uint32_t i = 0; i < many; i++) {
                same_pages &= wl_xb_rd32(big + i * WL_XB_PAGE + 0x80u) == (0xB0000000u ^ (i * 0x9E3779B1u));
                same_pages &= wl_xb_rd32(big + i * WL_XB_PAGE + 0xF00u) == i;
                facc = facc * 1.0001 + 1.0; // live FP state across the swap-ins
            }
        }
        uint32_t phys = 0;
        same_pages &= wl_xb_va_to_phys(big + 5u * WL_XB_PAGE, &phys) &&
                      wl_xb_rd32(WL_XB_WINDOW | (phys + 0xF00u)) == 5u; // the window sees the page read back
        wl_xb_mem_stats(&pg2);
        check("paging_swap", same_pages && pg2.swap_outs > pg1.swap_outs && pg2.swap_ins > pg1.swap_ins &&
                                 pg2.swap_writes - pg1.swap_writes < (pg2.swap_outs - pg1.swap_outs) / 4u);
        check("paging_fp_state", facc > 6000.0 && facc < 20000.0);
        // the integrity check (paging.c): every page back with the bytes it went with, every frame used
        // again with the bytes its page left in it
        uint32_t ck_bad = 0;
        for (uint32_t k = 0; k < WL_XB_CHECK_KINDS; k++) {
            ck_bad += pg2.check_bad[k];
        }
        wl_xb_pg_check_report();
        check("page_check", ck_bad == 0 && pg2.check_hashed > pg1.check_hashed &&
                                pg2.check_compared[WL_XB_CHECK_SWAP] + pg2.check_compared[WL_XB_CHECK_CACHE] > 0 &&
                                pg2.check_compared[WL_XB_CHECK_REUSED] > 0);
        WL_LOG_I(TAG, "XBRT paging: %u evictions (%u clean, %u fast), %u swap-ins, %u swap-outs in %u writes, %u ms of I/O",
                 (unsigned)pg2.evictions, (unsigned)pg2.clean_evictions, (unsigned)pg2.fast_evictions, (unsigned)pg2.swap_ins,
                 (unsigned)pg2.swap_outs, (unsigned)pg2.swap_writes, (unsigned)(pg2.swap_us / 1000u));
    }

    // the write watch: four pages stored to first (their PTEs and TLB entries have C), then watched
    uint32_t wphys = 0;
    check("watch_alloc", wl_xb_phys_alloc(4u * WL_XB_PAGE, 0, 0xFFFFFFFFu, 0, &wphys) == WL_OK);
    const uint32_t w = WL_XB_WINDOW | wphys;
    for (uint32_t i = 0; i < 4u; i++) {
        wl_xb_wr32(w + i * WL_XB_PAGE, 0xD0000000u | i);
    }
    uint32_t stamp = wl_xb_phys_watch(wphys, 4u * WL_XB_PAGE);
    bool reads = stamp != 0;
    for (uint32_t i = 0; i < 4u; i++) {
        reads &= wl_xb_rd32(w + i * WL_XB_PAGE) == (0xD0000000u | i);
    }
    check("watch_armed", stamp != 0);
    check("watch_reads_unseen", reads && !wl_xb_phys_written(wphys, 4u * WL_XB_PAGE, stamp));
    wl_xb_wr32(w + 2u * WL_XB_PAGE + 8u, 1u);
    check("watch_store_seen", wl_xb_phys_written(wphys + 2u * WL_XB_PAGE, WL_XB_PAGE, stamp) &&
                                  !wl_xb_phys_written(wphys, 2u * WL_XB_PAGE, stamp) &&
                                  !wl_xb_phys_written(wphys + 3u * WL_XB_PAGE, WL_XB_PAGE, stamp));
    // armed again over a page just stored to, and stored to once more (the TLB entry had C)
    stamp = wl_xb_phys_watch(wphys, 4u * WL_XB_PAGE);
    bool quiet = !wl_xb_phys_written(wphys, 4u * WL_XB_PAGE, stamp);
    wl_xb_wr32(w + 2u * WL_XB_PAGE + 12u, 2u);
    check("watch_store_again", quiet && wl_xb_phys_written(wphys + 2u * WL_XB_PAGE, WL_XB_PAGE, stamp));
    // a user page stored to through its user EA, watched by its physical page
    uint32_t uphys = 0;
    wl_xb_wr32(big + 0x10u, 3u);
    bool user_ok = wl_xb_va_to_phys(big, &uphys);
    stamp = wl_xb_phys_watch(uphys, WL_XB_PAGE);
    user_ok &= !wl_xb_phys_written(uphys, WL_XB_PAGE, stamp);
    wl_xb_wr32(big + 0x14u, 4u);
    check("watch_user_ea", user_ok && wl_xb_phys_written(uphys, WL_XB_PAGE, stamp));
    // looks with nothing used between them take the PTEs away (R clear): a store then faults the
    // page back in and is still seen, through the window and through the user EA, and a read is not
    stamp = wl_xb_phys_watch(wphys, 4u * WL_XB_PAGE);
    bool sealed = true;
    for (uint32_t i = 0; i < 3u; i++) {
        sealed &= !wl_xb_phys_written(wphys, 4u * WL_XB_PAGE, stamp);
    }
    sealed &= wl_xb_rd32(w + 3u * WL_XB_PAGE) == (0xD0000000u | 3u) && !wl_xb_phys_written(wphys, 4u * WL_XB_PAGE, stamp);
    wl_xb_wr32(w + WL_XB_PAGE + 16u, 6u);
    check("watch_sealed_store", sealed && wl_xb_phys_written(wphys + WL_XB_PAGE, WL_XB_PAGE, stamp) &&
                                    !wl_xb_phys_written(wphys + 2u * WL_XB_PAGE, 2u * WL_XB_PAGE, stamp));
    stamp = wl_xb_phys_watch(uphys, WL_XB_PAGE);
    sealed = !wl_xb_phys_written(uphys, WL_XB_PAGE, stamp) && !wl_xb_phys_written(uphys, WL_XB_PAGE, stamp);
    wl_xb_wr32(big + 0x18u, 7u);
    check("watch_sealed_user_ea", sealed && wl_xb_phys_written(uphys, WL_XB_PAGE, stamp));
    if (pg1.swap_slots != 0) {
        // out to the swap file and read back, the pages unchanged: no store; a store before the
        // swap-out, seen after it
        stamp = wl_xb_phys_watch(wphys, 4u * WL_XB_PAGE);
        wl_xb_wr32(w + WL_XB_PAGE + 8u, 5u);
        for (uint32_t i = 0; i < many; i++) {
            wl_xb_wr32(big + i * WL_XB_PAGE + 0x80u, i);
        }
        bool out = !wl_xb_mem_resident(w) && !wl_xb_mem_resident(w + WL_XB_PAGE);
        bool back = wl_xb_rd32(w) == 0xD0000000u && wl_xb_rd32(w + WL_XB_PAGE + 8u) == 5u;
        WL_LOG_I(TAG, "XBRT watch_swap: the watched pages %s", out ? "went to the swap file" : "stayed resident");
        check("watch_swap", back && !wl_xb_phys_written(wphys, WL_XB_PAGE, stamp) &&
                                wl_xb_phys_written(wphys + WL_XB_PAGE, WL_XB_PAGE, stamp));
    } else {
        WL_LOG_I(TAG, "XBRT skip watch_swap (no card for the swap file)");
    }
    stamp = wl_xb_phys_watch(wphys, 4u * WL_XB_PAGE);
    check("watch_free", wl_xb_phys_free(wphys) == WL_OK && wl_xb_phys_written(wphys, WL_XB_PAGE, stamp));
    check("paging_release", wl_xb_va_release(big, NULL) == WL_OK);
    fpcatch_check();
#if defined(WL_XBRT_HAVE_FPSELFTEST)
    fpselftest_check();
#endif
    WL_LOG_I(TAG, "XBRT DONE pass=%d fail=%d", g_pass, g_fail);
    for (;;) {
        wl_platform_thread_sleep_ms(1000);
    }
}
