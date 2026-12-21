// SPDX-License-Identifier: MIT
// The guest memory's tables in the caller's arena (WlXbMemConfig.tables_arena: MEM1 on the Wii)
// and the protection the XDK's Memory Management section gives a page (mem.h): what each PAGE_*
// value lets through, the census of committed pages and requests, the one-shot guard and the
// refused touches counted (the Wii's MMU reports them; here wl_xb_prot_fault is called directly).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/crash.h"
#include "xbox/runtime/mem_internal.h"
#include "xbox/runtime/mmio.h"

#define PAGE WL_XB_PAGE

static uint8_t *g_arena;
static uint32_t g_arena_bytes;

TEST access_of_each_value(void) {
    ASSERT_EQ(WL_XB_ACCESS_RW, wl_xb_prot_access(WL_XB_PROT_READWRITE));
    ASSERT_EQ(WL_XB_ACCESS_RW, wl_xb_prot_access(WL_XB_PROT_EXECUTE_READWRITE));
    ASSERT_EQ(WL_XB_ACCESS_RW, wl_xb_prot_access(WL_XB_PROT_WRITECOPY));
    ASSERT_EQ(WL_XB_ACCESS_RW, wl_xb_prot_access(WL_XB_PROT_READWRITE | WL_XB_PROT_WRITECOMBINE));
    ASSERT_EQ(WL_XB_ACCESS_RO, wl_xb_prot_access(WL_XB_PROT_READONLY));
    ASSERT_EQ(WL_XB_ACCESS_RO, wl_xb_prot_access(WL_XB_PROT_EXECUTE)); // (VirtualProtect: same as READONLY)
    ASSERT_EQ(WL_XB_ACCESS_RO, wl_xb_prot_access(WL_XB_PROT_EXECUTE_READ));
    ASSERT_EQ(WL_XB_ACCESS_RO, wl_xb_prot_access(WL_XB_PROT_READONLY | WL_XB_PROT_NOCACHE));
    ASSERT_EQ(WL_XB_ACCESS_NONE, wl_xb_prot_access(WL_XB_PROT_NOACCESS));
    ASSERT_EQ(WL_XB_ACCESS_GUARD, wl_xb_prot_access(WL_XB_PROT_READWRITE | WL_XB_PROT_GUARD));
    ASSERT_EQ(WL_XB_ACCESS_GUARD, wl_xb_prot_access(WL_XB_PROT_READONLY | WL_XB_PROT_GUARD));
    PASS();
}

TEST tables_in_the_arena(void) {
    WlXbMemConfig cfg;
    wl_xb_mem_config_default(&cfg);
    cfg.ram_bytes = 16u << 20;
    cfg.frame_limit_bytes = 256u * PAGE; // (paging on: its tables too)
    cfg.swap_path = NULL;
    g_arena_bytes = wl_xb_mem_tables_estimate(&cfg, cfg.frame_limit_bytes / PAGE);
    ASSERT(g_arena_bytes > 0);
    g_arena = aligned_alloc(32, g_arena_bytes);
    ASSERT(g_arena != NULL);
    memset(g_arena, 0xA5, g_arena_bytes); // (each table must come out zeroed)
    cfg.tables_arena = g_arena;
    cfg.tables_bytes = g_arena_bytes;
    ASSERT_EQ(WL_OK, wl_xb_mem_init(&cfg));
    ASSERT_EQ(WL_OK, wl_xb_fault_install());
    uint32_t in = 0, outside = 0;
    wl_xb_mem_tables_used(&in, &outside);
    ASSERT_EQ(0u, outside);
    ASSERT(in > 0 && in <= g_arena_bytes);
    ASSERT((uint8_t *)g_xb_va2phys >= g_arena && (uint8_t *)g_xb_va2phys < g_arena + g_arena_bytes);
    ASSERT((uint8_t *)g_xb_pg_flags >= g_arena && (uint8_t *)g_xb_pg_flags < g_arena + g_arena_bytes);
    // the estimate is a bound, not a waste: under a tenth over what the tables took (the host has no
    // PTE hints and, with 1 MB of frames, no page cache)
    fprintf(stderr, "tables: estimate %u, took %u\n", (unsigned)g_arena_bytes, (unsigned)in);
    ASSERT(g_arena_bytes - in < g_arena_bytes / 10u);
    // the tables work: memory is committed, mapped and paged as before
    uint32_t va = 0;
    ASSERT_EQ(WL_OK, wl_xb_va_alloc(&va, 8u * PAGE, 0x00400000u, WL_XB_PROT_READWRITE));
    volatile uint8_t *m = wl_xb_ptr(va);
    for (uint32_t k = 0; k < 8u; k++) {
        ASSERT_EQ(0, m[k * PAGE]); // (zero on commit, XDK VirtualAlloc)
        m[k * PAGE] = (uint8_t)(k + 1u);
    }
    for (uint32_t k = 0; k < 8u; k++) {
        ASSERT_EQ(k + 1u, m[k * PAGE]);
    }
    // a table that does not fit goes to the heap and is counted
    void *big = wl_xb_tables_calloc(g_arena_bytes, 1);
    ASSERT(big != NULL);
    ASSERT((uint8_t *)big < g_arena || (uint8_t *)big >= g_arena + g_arena_bytes);
    wl_xb_mem_tables_used(NULL, &outside);
    ASSERT_EQ(g_arena_bytes, outside);
    PASS();
}

TEST protection_counted(void) {
    WlXbProtStats st;
    wl_xb_prot_stats(&st);
    uint32_t requests0 = st.requests;
    uint32_t va = 0;
    ASSERT_EQ(WL_OK, wl_xb_va_alloc(&va, 4u * PAGE, 0x00800000u, WL_XB_PROT_READWRITE));
    ASSERT_EQ(WL_XB_ACCESS_RW, wl_xb_va_access(va));

    // VirtualProtect: committed pages only, and none changed when one is not (the range runs past the
    // allocation's committed pages into its reserved tail? here: one page past the end)
    uint32_t old = 0;
    ASSERT_EQ(WL_ERR_RANGE, wl_xb_va_protect(va + 3u * PAGE, 2u * PAGE, WL_XB_PROT_READONLY, &old));
    ASSERT_EQ(WL_XB_ACCESS_RW, wl_xb_va_access(va + 3u * PAGE));

    ASSERT_EQ(WL_OK, wl_xb_va_protect(va, PAGE, WL_XB_PROT_READONLY, &old));
    ASSERT_EQ(WL_XB_PROT_READWRITE, old);
    ASSERT_EQ(WL_OK, wl_xb_va_protect(va + PAGE, PAGE, WL_XB_PROT_NOACCESS, &old));
    ASSERT_EQ(WL_OK, wl_xb_va_protect(va + 2u * PAGE, PAGE, WL_XB_PROT_READWRITE | WL_XB_PROT_GUARD, &old));
    ASSERT_EQ(WL_OK, wl_xb_va_protect(va + 3u * PAGE, PAGE, WL_XB_PROT_READWRITE | WL_XB_PROT_WRITECOMBINE, &old));
    ASSERT_EQ(WL_XB_ACCESS_RO, wl_xb_va_access(va));
    ASSERT_EQ(WL_XB_ACCESS_NONE, wl_xb_va_access(va + PAGE));
    ASSERT_EQ(WL_XB_ACCESS_GUARD, wl_xb_va_access(va + 2u * PAGE));
    ASSERT_EQ(WL_XB_ACCESS_RW, wl_xb_va_access(va + 3u * PAGE));
    ASSERT_EQ(WL_XB_ACCESS_RW, wl_xb_va_access(0x80001000u)); // (the window: read-write)
    // the window's read-only pages are recorded (both aliases), what is read back stays read-write
    ASSERT_EQ(WL_OK, wl_xb_va_protect(0x80010000u, PAGE, WL_XB_PROT_READONLY, &old));
    ASSERT_EQ(WL_XB_PROT_READWRITE, old);
    ASSERT_EQ(WL_XB_ACCESS_RO, wl_xb_va_access(0x80010000u));
    ASSERT_EQ(WL_XB_ACCESS_RO, wl_xb_va_access(0xF0010FFFu));
    ASSERT_EQ(WL_XB_ACCESS_RW, wl_xb_va_access(0x80011000u));

    wl_xb_prot_stats(&st);
    ASSERT_EQ(requests0 + 4u, st.requests);
    ASSERT_EQ(1u, st.window_requests);
    ASSERT_EQ(1u, st.ro_pages);
    ASSERT_EQ(1u, st.none_pages);
    ASSERT_EQ(1u, st.guard_pages);
    ASSERT_EQ(1u, st.wc_pages);
    ASSERT_EQ(1u, st.window_ro_pages);
    ASSERT(wl_xb_prot_fault(0x80010004u, true, 0x2000u)); // (a store there: counted below)
    ASSERT_EQ(WL_OK, wl_xb_va_protect(0x80010000u, PAGE, WL_XB_PROT_READWRITE, &old));
    ASSERT_EQ(WL_XB_ACCESS_RW, wl_xb_va_access(0x80010000u));

    // the touches the Wii's MMU refuses: a read of the read-only page is none of them
    ASSERT(wl_xb_prot_fault(va, false, 0x1000u));
    ASSERT(wl_xb_prot_fault(va, true, 0x1004u));
    ASSERT(wl_xb_prot_fault(va + PAGE, false, 0x1008u));
    ASSERT(wl_xb_prot_fault(va + 2u * PAGE, false, 0x100Cu));
    // the guard is one-shot: gone, the protection under it stays
    ASSERT_EQ(WL_XB_ACCESS_RW, wl_xb_va_access(va + 2u * PAGE));
    ASSERT(wl_xb_prot_fault(va + 2u * PAGE, true, 0x1010u)); // (nothing refused now)
    wl_xb_prot_stats(&st);
    ASSERT_EQ(2u, st.ro_stores);
    ASSERT_EQ(1u, st.none_touches);
    ASSERT_EQ(1u, st.guard_hits);
    ASSERT_EQ(0u, st.guard_pages);
    ASSERT_EQ(4u, st.firsts);
    ASSERT_EQ(0x80010004u, st.first[0].va);
    ASSERT_EQ(va, st.first[1].va);
    ASSERT_EQ(0x1004u, st.first[1].pc);
    ASSERT(st.first[1].store);
    ASSERT_EQ(WL_XB_ACCESS_GUARD, st.first[3].access);

    // a decommit forgets the protection; a commit sets it again
    ASSERT_EQ(WL_OK, wl_xb_va_decommit(va + PAGE, PAGE));
    ASSERT_EQ(WL_XB_ACCESS_RW, wl_xb_va_access(va + PAGE));
    ASSERT_EQ(WL_OK, wl_xb_va_commit(va + PAGE, PAGE, WL_XB_PROT_READONLY));
    ASSERT_EQ(WL_XB_ACCESS_RO, wl_xb_va_access(va + PAGE));
    wl_xb_prot_log();

    // the host's mapping stays read-write: the page's bytes are still the guest's to write
    volatile uint8_t *m = wl_xb_ptr(va);
    m[0] = 42;
    ASSERT_EQ(42, m[0]);
    PASS();
}

SUITE(mem_tables) {
    RUN_TEST(access_of_each_value);
    RUN_TEST(tables_in_the_arena);
    RUN_TEST(protection_counted);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(mem_tables);
    GREATEST_MAIN_END();
}
