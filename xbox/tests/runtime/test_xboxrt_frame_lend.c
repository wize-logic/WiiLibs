// SPDX-License-Identifier: MIT
// A block lent to the guest's frames while it is idle (frame_lend.h), on the host's simulation of the Wii's
// paging: the run starts out of the paging, lent its frames hold pages, taken back the guest's bytes are kept
// (changed pages moved, clean and zero ones dropped) and the paging goes on without it, again and again; under
// the old rule ("frameretireold") a page pinned in the run makes a take fail whole (a run of two pieces gives its
// first back) and the run stays lent; since 2026-11-06 the pinned page moves out and the take goes through.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "greatest.h"
#include "wl/platform/host/fs_host.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/frame_lend.h"
#include "xbox/runtime/frame_loan.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mem_internal.h"
#include "xbox/runtime/mmio.h"

#define FRAMES 640u // the paging's (2.5 MB)
#define PAGE WL_XB_PAGE
#define RUN_FIRST 321u
#define RUN 300u // (two pieces of WL_XB_RETIRE_MAX at most)

static bool g_up;
static char g_dir[256];

static void up(void) {
    if (g_up) {
        return;
    }
    const char *tmp = getenv("TMPDIR");
    snprintf(g_dir, sizeof g_dir, "%s/wl_xbrt_lend_XXXXXX", tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp");
    if (mkdtemp(g_dir) == NULL) {
        return;
    }
    wl_host_fs_set_root(WL_DEVICE_SD, g_dir);
    wl_platform_fs_mount(WL_DEVICE_SD);
    WlXbMemConfig cfg;
    wl_xb_mem_config_default(&cfg);
    cfg.ram_bytes = 16u << 20;
    cfg.frame_limit_bytes = FRAMES * PAGE;
    cfg.page_cache_bytes = 0;
    cfg.swap_path = "sd:/pagefile.sys";
    if (wl_xb_mem_init(&cfg) == WL_OK && wl_xb_fault_install() == WL_OK) {
        g_up = true;
    }
}

static void cleanup(void) {
    char path[300];
    snprintf(path, sizeof path, "%s/pagefile.sys", g_dir);
    unlink(path);
    rmdir(g_dir);
}

static WlXbMemStats stats(void) {
    WlXbMemStats st;
    wl_xb_mem_stats(&st);
    return st;
}

static uint32_t word(uint32_t seed, uint32_t i, uint32_t off) {
    return (seed * 0x9E3779B1u) ^ (i * 0x85EBCA6Bu) ^ (off * 0xC2B2AE35u) ^ 1u; // never zero together
}

static void fill(uint32_t va, uint32_t pages, uint32_t seed) {
    for (uint32_t i = 0; i < pages; i++) {
        for (uint32_t off = 0; off < PAGE; off += 512u) {
            wl_xb_wr32(va + i * PAGE + off, word(seed, i, off));
        }
    }
}

static bool check(uint32_t va, uint32_t pages, uint32_t seed) {
    for (uint32_t i = 0; i < pages; i++) {
        for (uint32_t off = 0; off < PAGE; off += 512u) {
            if (wl_xb_rd32(va + i * PAGE + off) != word(seed, i, off)) {
                fprintf(stderr, "page %u +0x%x: 0x%08x, not 0x%08x\n", (unsigned)i, (unsigned)off,
                        (unsigned)wl_xb_rd32(va + i * PAGE + off), (unsigned)word(seed, i, off));
                return false;
            }
        }
    }
    return true;
}

static uint32_t alloc(uint32_t pages) {
    uint32_t va = 0;
    return wl_xb_va_alloc(&va, pages * PAGE, 0x00400000u, WL_XB_PROT_READWRITE) == WL_OK ? va : 0u;
}

// the frame holding the page at `va` (0: none now)
static uint32_t frame_of(uint32_t va) {
    uint32_t phys = 0;
    return wl_xb_va_to_phys(va, &phys) ? g_xb_pg_frame[phys >> WL_XB_PAGE_SHIFT] : 0u;
}

static WlXbLend g_lend;
static uint32_t g_va; // FRAMES pages, all changed
static uint32_t g_seed = 1;

TEST the_run_starts_out_of_the_paging(void) {
    up();
    ASSERT(g_up);
    ASSERT_EQ(WL_ERR_ARG, wl_xb_lend_start(&g_lend, 0u, 4u));
    ASSERT_EQ(WL_ERR_ARG, wl_xb_lend_start(&g_lend, RUN_FIRST, FRAMES));
    ASSERT_EQ(WL_OK, wl_xb_lend_start(&g_lend, RUN_FIRST, RUN));
    ASSERT_FALSE(g_lend.lent);
    ASSERT_EQ(FRAMES - RUN, stats().frames_free);
    ASSERT(wl_xb_lend_take(&g_lend)); // (the owner's already)
    // a page for every frame: those left hold them (but the few the paging keeps free), the rest wait in the swap file
    g_va = alloc(FRAMES);
    ASSERT(g_va != 0);
    fill(g_va, FRAMES, g_seed);
    ASSERT(stats().frames_free < 64u); // (the paging's few kept free)
    for (uint32_t i = 0; i < FRAMES; i++) {
        uint32_t f = frame_of(g_va + i * PAGE);
        ASSERT(f < RUN_FIRST || f >= RUN_FIRST + RUN);
    }
    ASSERT(check(g_va, FRAMES, g_seed));
    PASS();
}

TEST lent_and_taken_back_with_the_bytes_kept(void) {
    up();
    ASSERT(g_up);
    for (uint32_t round = 0; round < 3u; round++) {
        uint32_t free_before = stats().frames_free;
        wl_xb_lend_give(&g_lend);
        ASSERT(g_lend.lent);
        ASSERT_EQ(free_before + RUN, stats().frames_free);
        // the run's frames fill with changed pages, and some with zero ones
        g_seed++;
        fill(g_va, FRAMES, g_seed);
        uint32_t in_run = 0;
        for (uint32_t i = 0; i < FRAMES; i++) {
            uint32_t f = frame_of(g_va + i * PAGE);
            in_run += f >= RUN_FIRST && f < RUN_FIRST + RUN ? 1u : 0u;
        }
        ASSERT(in_run > RUN / 2u);
        uint32_t moved = g_lend.moved;
        ASSERT(wl_xb_lend_take(&g_lend));
        ASSERT_FALSE(g_lend.lent);
        ASSERT(g_lend.moved > moved);
        ASSERT_EQ(round + 1u, g_lend.takes);
        for (uint32_t i = 0; i < FRAMES; i++) {
            uint32_t f = frame_of(g_va + i * PAGE);
            ASSERT(f < RUN_FIRST || f >= RUN_FIRST + RUN);
        }
        ASSERT(check(g_va, FRAMES, g_seed));
        // the paging goes on in the frames left
        g_seed++;
        fill(g_va, FRAMES, g_seed);
        ASSERT(check(g_va, FRAMES, g_seed));
        for (uint32_t i = 0; i < FRAMES; i++) {
            uint32_t f = frame_of(g_va + i * PAGE);
            ASSERT(f < RUN_FIRST || f >= RUN_FIRST + RUN);
        }
    }
    ASSERT_EQ(3u, g_lend.gives);
    ASSERT_EQ(0u, g_lend.refusals);
    PASS();
}

TEST a_held_page_in_the_run_fails_the_take_whole(void) {
    up();
    ASSERT(g_up);
    wl_xb_lend_give(&g_lend);
    g_seed++;
    fill(g_va, FRAMES, g_seed);
    // a page in the run's second piece held in place
    uint32_t held = 0;
    for (uint32_t i = 0; i < FRAMES && held == 0; i++) {
        uint32_t f = frame_of(g_va + i * PAGE);
        if (f >= RUN_FIRST + WL_XB_RETIRE_MAX && f < RUN_FIRST + RUN) {
            held = g_va + i * PAGE;
        }
    }
    ASSERT(held != 0);
    ASSERT_EQ(WL_OK, wl_xb_mem_pin(held, 4u));
    wl_xb_mem_set_retire_old(true); // (the old rule: a pinned page refuses the run; since 2026-11-06 it moves)
    bool taken = wl_xb_lend_take(&g_lend);
    wl_xb_mem_set_retire_old(false);
    ASSERT_FALSE(taken);
    ASSERT(g_lend.lent);
    ASSERT_EQ(1u, g_lend.refusals);
    // the first piece given back: the paging still has every frame (as many pages as frames fit at once)
    g_seed++;
    fill(g_va, FRAMES, g_seed);
    ASSERT(check(g_va, FRAMES, g_seed));
    uint32_t in_first = 0;
    for (uint32_t i = 0; i < FRAMES; i++) {
        uint32_t f = frame_of(g_va + i * PAGE);
        in_first += f >= RUN_FIRST && f < RUN_FIRST + WL_XB_RETIRE_MAX ? 1u : 0u;
    }
    ASSERT(in_first > 0u);
    // the rule since: the pinned page moves out of the run and the take goes through
    ASSERT(wl_xb_lend_take(&g_lend));
    ASSERT_FALSE(g_lend.lent);
    uint32_t f = frame_of(held);
    ASSERT(f != 0 && (f < RUN_FIRST || f >= RUN_FIRST + RUN));
    ASSERT(check(g_va, FRAMES, g_seed));
    wl_xb_mem_unpin(held, 4u);
    wl_xb_lend_give(&g_lend);
    ASSERT(wl_xb_lend_take(&g_lend));
    ASSERT_FALSE(g_lend.lent);
    ASSERT(check(g_va, FRAMES, g_seed));
    PASS();
}

SUITE(frame_lend) {
    RUN_TEST(the_run_starts_out_of_the_paging);
    RUN_TEST(lent_and_taken_back_with_the_bytes_kept);
    RUN_TEST(a_held_page_in_the_run_fails_the_take_whole);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(frame_lend);
    cleanup();
    GREATEST_MAIN_END();
}
