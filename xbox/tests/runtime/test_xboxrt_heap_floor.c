// SPDX-License-Identifier: MIT
// The heap's floor (mem_census.h) with the loan's frames (frame_loan.h), on the host's simulation of
// the Wii's paging and the heap's cap standing for the Wii's heap: the vertical blank's hook looks
// every WL_XB_FLOOR_EVERY calls and gets frames back before any allocation fails, the guest's bytes
// kept; above the floor it gives nothing; "loanlazy" (the floor off) gives only when one fails. Now
// a look under the floor gives the margin too, so a dip the margin holds stays above the
// floor; the spare memory counts as free; a nudge brings the next look forward ("floorold": not).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "greatest.h"
#include "wl/platform/host/fs_host.h"
#include "wl/platform/mem_census.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/frame_loan.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mmio.h"

#define FRAMES 2048u // the paging's (8 MB)
#define PAGE WL_XB_PAGE
#define LENT 1920u // the loan's (7.5 MB): the paging's last frames

static bool g_up;
static char g_dir[256];

static void up(void) {
    if (g_up) {
        return;
    }
    const char *tmp = getenv("TMPDIR");
    snprintf(g_dir, sizeof g_dir, "%s/wl_xbrt_floor_XXXXXX", tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp");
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

static uint32_t word(uint32_t seed, uint32_t i) {
    return (seed * 0x9E3779B1u) ^ (i * 0x85EBCA6Bu) ^ 1u;
}

static void fill(uint32_t va, uint32_t pages, uint32_t seed) {
    for (uint32_t i = 0; i < pages; i++) {
        wl_xb_wr32(va + i * PAGE, word(seed, i));
    }
}

static bool check(uint32_t va, uint32_t pages, uint32_t seed) {
    for (uint32_t i = 0; i < pages; i++) {
        if (wl_xb_rd32(va + i * PAGE) != word(seed, i)) {
            return false;
        }
    }
    return true;
}

static uint32_t g_va; // (the guest's pages, filled by the first test)
static volatile uint32_t g_left_now = LENT; // (volatile: written inside malloc, which -O3 takes to write nothing)
static volatile size_t g_given;

static void give(void *user, uint32_t left) {
    (void)user;
    size_t bytes = (size_t)(g_left_now - left) * PAGE;
    g_left_now = left;
    g_given += bytes;
    (void)wl_platform_heap_cap_add(bytes);
}

// the hook's looks: `n` vertical blanks
static void vblanks(uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        wl_xb_loan_floor_vblank(NULL);
    }
}

static size_t free_now(void) {
    WlPlatformHeapInfo h;
    wl_platform_heap_info(&h);
    return h.free_total;
}

TEST the_floor_gives_back_ahead(void) {
    up();
    ASSERT(g_up);
    if (wl_platform_heap_cap(1u << 30) != WL_OK) {
        SKIPm("no heap cap here (a static link)");
    }
    uint32_t va = 0;
    ASSERT_EQ(WL_OK, wl_xb_va_alloc(&va, FRAMES * PAGE, 0x00400000u, WL_XB_PROT_READWRITE));
    g_va = va;
    fill(va, FRAMES, 7u);
    ASSERT_EQ(WL_OK, wl_xb_loan_start(0, LENT, give, NULL));
    // the start gives the host side's boot back at once (WL_XB_LOAN_AHEAD)
    WlXbLoanStats ls;
    wl_xb_loan_stats(&ls);
    ASSERT_EQ(WL_XB_LOAN_AHEAD, ls.ahead);
    ASSERT_EQ((size_t)WL_XB_LOAN_AHEAD, g_given);
    ASSERT_EQ(LENT - WL_XB_LOAN_AHEAD / PAGE, ls.left);
    g_given = 0;
    wl_xb_loan_floor_old(true); // ("floorold": the floor alone, the earlier rule)
    WlHeapFloorStats st;
    wl_platform_heap_floor_stats(&st);
    ASSERT_EQ(WL_HEAP_FLOOR_FREE, st.free_bytes); // on from the start
    ASSERT_EQ(WL_HEAP_FLOOR_LARGEST, st.largest);
    // a heap of 128 KB from here on, its floor 512 KB over what glibc's arena holds free now (the host's
    // free figure counts it: mem_census.h)
    ASSERT_EQ(WL_OK, wl_platform_heap_cap(128u << 10));
    size_t floor = free_now() - (128u << 10) + (512u << 10);
    wl_platform_heap_set_floor(floor, 0);
    // a look only every WL_XB_FLOOR_EVERY vertical blanks
    vblanks(WL_XB_FLOOR_EVERY - 1u);
    ASSERT_EQ(0u, g_given);
    vblanks(1u);
    // 384 KB short: 448 KB in whole steps of 256 KB
    ASSERT_EQ((size_t)512u << 10, g_given);
    ASSERT(free_now() >= floor);
    // above it: the looks give nothing
    vblanks(4u * WL_XB_FLOOR_EVERY);
    ASSERT_EQ((size_t)512u << 10, g_given);
    // 400 KB taken (more than the cap had before the look): no allocation fails, the next look gives again
    void *volatile b = malloc(400u << 10);
    ASSERT(b != NULL);
    memset(b, 1, 400u << 10);
    WlPlatformHeapInfo h;
    wl_platform_heap_info(&h);
    ASSERT_EQ(0u, h.cap_refused);
    vblanks(WL_XB_FLOOR_EVERY);
    ASSERT_EQ((size_t)1024u << 10, g_given);
    ASSERT(free_now() >= floor);
    wl_platform_heap_floor_stats(&st);
    ASSERT_EQ(2u, st.gives);
    ASSERT_EQ((size_t)1024u << 10, st.given);
    ASSERT(st.checks >= 6u);
    wl_xb_loan_stats(&ls);
    ASSERT_EQ(LENT - WL_XB_LOAN_AHEAD / PAGE - 256u, ls.left);
    ASSERT_EQ(0u, ls.mapped); // (no translation left to a frame given back)
    ASSERT(check(va, FRAMES, 7u)); // the guest's bytes kept
    char line[200];
    wl_heap_floor_text(line, sizeof line);
    ASSERT(strstr(line, "1024 KB given back in 2") != NULL); // (the start's piece is not the floor's)
    wl_heap_floor_window_text(line, sizeof line);
    ASSERT_STR_EQ("", line); // (the earlier floor: its one line alone)
    free(b);
    PASS();
}

static volatile size_t g_spare;
static void spare(size_t *bytes, size_t *largest) {
    *bytes = g_spare;
    *largest = g_spare;
}

TEST the_margin_holds_the_dips(void) {
    up();
    ASSERT(g_up);
    if (wl_platform_heap_cap(1u << 30) != WL_OK) {
        SKIPm("no heap cap here (a static link)");
    }
    wl_xb_loan_floor_old(false); // the default
    WlXbLoanStats ls0, ls;
    wl_xb_loan_stats(&ls0);
    ASSERT(ls0.left >= 1024u);
    size_t given0 = g_given;
    WlHeapFloorStats st0, st;
    wl_platform_heap_floor_stats(&st0);
    // as above: 384 KB short of the floor
    ASSERT_EQ(WL_OK, wl_platform_heap_cap(128u << 10));
    size_t floor = free_now() - (128u << 10) + (512u << 10);
    wl_platform_heap_set_floor(floor, 0);
    vblanks(WL_XB_FLOOR_EVERY);
    // the floor and the margin: 384 + 768 + 64 KB, in whole steps of 256 KB
    ASSERT_EQ((size_t)1280u << 10, g_given - given0);
    ASSERT(free_now() >= floor + WL_HEAP_FLOOR_MARGIN);
    // a dip of 600 KB (a capture's streams and copies): the floor holds; the nudged look at the next
    // vertical blank gives the margin back
    void *volatile b = malloc(600u << 10);
    ASSERT(b != NULL);
    memset(b, 3, 600u << 10);
    ASSERT(free_now() >= floor);
    vblanks(1u); // no nudge: no look
    wl_xb_loan_stats(&ls);
    ASSERT_EQ(ls0.early, ls.early);
    ASSERT_EQ((size_t)1280u << 10, g_given - given0);
    wl_platform_heap_floor_nudge(); // (the Wii's wrap: an allocation of 64 KB or more)
    vblanks(1u);
    wl_xb_loan_stats(&ls);
    ASSERT_EQ(ls0.early + 1u, ls.early); // the next vertical blank looked
    ASSERT(g_given - given0 > ((size_t)1280u << 10));
    ASSERT(free_now() >= floor + WL_HEAP_FLOOR_MARGIN);
    wl_platform_heap_floor_stats(&st);
    ASSERT_EQ(st0.under + 1u, st.under); // (the first look alone was under the floor itself)
    ASSERT_EQ(st0.dry, st.dry);
    // 600 KB more, with 600 KB of spare memory (the kept blocks) counted as free: in the margin still
    char line[200];
    wl_heap_floor_window_text(line, sizeof line); // (a census: the window begun again)
    size_t given1 = g_given;
    g_spare = 600u << 10;
    wl_platform_heap_set_spare(spare);
    void *volatile c = malloc(600u << 10);
    ASSERT(c != NULL);
    memset(c, 4, 600u << 10);
    wl_platform_heap_floor_nudge();
    vblanks(1u);
    ASSERT_EQ(given1, g_given);
    WlHeapFloorWindow w;
    wl_platform_heap_floor_window(&w);
    ASSERT(w.spare_counted);
    ASSERT_EQ((size_t)600u << 10, w.spare_bytes);
    ASSERT(w.least_counted >= floor + WL_HEAP_FLOOR_MARGIN);
    ASSERT(w.least_free < floor + WL_HEAP_FLOOR_MARGIN); // (without the kept blocks: in the margin)
    // the spare memory gone: the nudged look gives back to the margin again
    g_spare = 0;
    wl_platform_heap_floor_nudge();
    vblanks(1u);
    ASSERT(g_given > given1);
    ASSERT(free_now() >= floor + WL_HEAP_FLOOR_MARGIN);
    wl_heap_floor_window_text(line, sizeof line);
    ASSERT(strstr(line, "floor window: margin 768 KB, kept counted") != NULL);
    ASSERT(strstr(line, " 0 under;") != NULL);
    wl_platform_heap_floor_window(&w);
    ASSERT_EQ(0u, w.checks); // (the window begun again)
    ASSERT(check(g_va, FRAMES, 7u)); // the guest's bytes kept
    wl_platform_heap_set_spare(NULL);
    free(c);
    free(b);
    PASS();
}

TEST loanlazy_gives_only_when_one_fails(void) {
    up();
    ASSERT(g_up);
    if (wl_platform_heap_cap(1u << 30) != WL_OK) {
        SKIPm("no heap cap here (a static link)");
    }
    WlXbLoanStats ls;
    wl_xb_loan_stats(&ls);
    ASSERT(ls.left >= 128u);
    wl_xb_loan_floor(false); // "loanlazy"
    WlHeapFloorStats st;
    wl_platform_heap_floor_stats(&st);
    ASSERT_EQ(0u, st.free_bytes);
    ASSERT_EQ(WL_OK, wl_platform_heap_cap(64u << 10));
    size_t before = g_given;
    vblanks(8u * WL_XB_FLOOR_EVERY);
    ASSERT_EQ(before, g_given); // no look
    // past the cap: the reclaimer as before (volatile: -O3 drops a malloc whose block is not used)
    void *volatile b = malloc(200u << 10);
    ASSERT(b != NULL);
    memset(b, 2, 200u << 10);
    ASSERT(g_given > before);
    free(b);
    wl_xb_loan_floor(true);
    wl_platform_heap_floor_stats(&st);
    ASSERT_EQ(WL_HEAP_FLOOR_FREE, st.free_bytes);
    wl_xb_loan_floor(false);
    (void)wl_platform_heap_cap(0);
    (void)wl_platform_heap_set_reclaim(NULL, NULL);
    PASS();
}

SUITE(heap_floor) {
    RUN_TEST(the_floor_gives_back_ahead);
    RUN_TEST(the_margin_holds_the_dips);
    RUN_TEST(loanlazy_gives_only_when_one_fails);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(heap_floor);
    cleanup();
    GREATEST_MAIN_END();
}
