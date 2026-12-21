// SPDX-License-Identifier: MIT
// The cost of a fault that takes a clean page's frame (paging.c), for tools/qemu_icount.py on ppc-be:
//   bench_pg_fault <faults> old|new|newfast
// Sets up 256 frames, a page cache of 16, and three times as many pages as frames, written (half of
// each page random words: they pack to about half a page) and read back once, so the frames hold
// clean pages with copies in the swap file and mostly no entry in the cache. Then <faults> zero pages
// each get a frame as the Wii's DSI fast path asks for one (wl_xb_pg_frame_fast, then the frame's
// zeroing) after 32 such faults to warm the clock:
//   old      the pack inside the fault ("packirqoff"): what ran with interrupts off before;
//   new      the fault stops at the page to pack and the slow path (wl_xb_pg_touch) takes the frame
//            and packs it with interrupts on: the whole cost now;
//   newfast  the fault's part alone (the slow path skipped: the look stops at the same page each
//            time): what runs with interrupts off now.
// The cost per fault is the difference of two counts:
//   qemu_icount.py --per 100 --base "./bench_pg_fault 20 old" ./bench_pg_fault 120 old
// (WL_XB_PAGECHECKOFF=1: without the pager's integrity check; the difference is the check's cost.)
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "wl/platform/host/fs_host.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mmio.h"
#include "xbox/runtime/mem_internal.h"

#define FRAMES 256u
#define ZFRAMES 16u
#define PAGE WL_XB_PAGE

static uint32_t word(uint32_t i, uint32_t off) {
    return (i * 0x85EBCA6Bu) ^ (off * 0xC2B2AE35u) ^ 0x9E3779B1u;
}

int main(int argc, char **argv) {
    uint32_t faults = argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 0) : 100u;
    const char *mode = argc > 2 ? argv[2] : "new";
    char dir[256];
    const char *tmp = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/wl_bench_pg_fault_XXXXXX", tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp");
    if (mkdtemp(dir) == NULL) {
        return 2;
    }
    wl_host_fs_set_root(WL_DEVICE_SD, dir);
    wl_platform_fs_mount(WL_DEVICE_SD);
    WlXbMemConfig cfg;
    wl_xb_mem_config_default(&cfg);
    cfg.ram_bytes = 16u << 20;
    cfg.frame_limit_bytes = (FRAMES + ZFRAMES) * PAGE;
    cfg.page_cache_bytes = ZFRAMES * PAGE;
    cfg.swap_path = "sd:/pagefile.sys";
    cfg.pack_irq_off = strcmp(mode, "old") == 0;
    cfg.page_check_off = getenv("WL_XB_PAGECHECKOFF") != NULL; // (the integrity check's cost: with and without)
    bool fast_only = strcmp(mode, "newfast") == 0;
    int rc = 2;
    uint32_t va = 0, n = 3u * FRAMES;
    if (wl_xb_mem_init(&cfg) != WL_OK || wl_xb_fault_install() != WL_OK ||
        wl_xb_va_alloc(&va, n * PAGE, 0x00400000u, WL_XB_PROT_READWRITE) != WL_OK) {
        fprintf(stderr, "bench_pg_fault: no guest memory\n");
        goto out;
    }
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t off = 0; off < PAGE / 2u; off += 4u) {
            wl_xb_wr32(va + i * PAGE + off, word(i, off));
        }
    }
    uint32_t sum = 0;
    for (uint32_t i = 0; i < n; i++) {
        sum += wl_xb_rd32(va + i * PAGE + 64u); // read back: clean, a copy in the swap file
    }
    // zero pages nothing maps, high in guest RAM (never touched: no frame, no slot)
    uint32_t p = g_xb_ram_pages / 2u, got = 0, deferred = 0;
    for (uint32_t k = 0; k < 32u + faults; k++, p++) {
        uint32_t lv = wl_xb_mmu_lock();
        uint32_t f = wl_xb_pg_frame_fast(p, 0);
        if (f != 0) {
            wl_xb_mmu_frame_zero(p, f);
        }
        wl_xb_mmu_unlock(lv);
        if (f != 0) {
            got++;
        } else if (!fast_only || k < 32u) {
            deferred++;
            if (wl_xb_pg_touch(p, 0) != WL_OK) {
                fprintf(stderr, "bench_pg_fault: no frame for page %u\n", (unsigned)p);
                goto out;
            }
        }
    }
    WlXbMemStats st;
    wl_xb_mem_stats(&st);
    printf("bench_pg_fault %s: %u faults, %u in the fast path, %u slow; packs %u (%u in the fault), %u put off; "
           "evictions %u (%u fast) [%x]\n",
           mode, (unsigned)faults, (unsigned)got, (unsigned)deferred, (unsigned)st.zcache_puts, (unsigned)st.fast_packs,
           (unsigned)st.packs_put_off, (unsigned)st.evictions, (unsigned)st.fast_evictions, (unsigned)sum);
    rc = 0;
out: {
    char path[300];
    snprintf(path, sizeof path, "%s/pagefile.sys", dir);
    unlink(path);
    rmdir(dir);
}
    return rc;
}
