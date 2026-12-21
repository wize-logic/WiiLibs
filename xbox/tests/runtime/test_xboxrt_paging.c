// SPDX-License-Identifier: MIT
// Demand paging of guest memory on the host / ppc-be backend under a frame limit: the Wii's model
// (paging.c's clock and swap file) through SIGSEGV and mprotect. Zero pages give their frames back
// for nothing, changed pages go to the swap file in batches and come back on their next touch,
// clean pages read back cost no write when they go again, changed pages cleared to zero go as zero
// pages, a file read over swapped pages does not read them back first, pages a file read filled
// whole go for nothing and come back from the file until they change or the file does, both EAs of
// a page see one page whatever happened to its frame, discarded pages give back their frames and
// slots and read zero, pinned pages keep theirs, relocations and frees carry the paging state, an
// XBE's sections stay their file's pages (at any offset in it) until they change, accesses across
// two pages and copies between two buffers larger
// than the pool work, a read back gives the guest lock up while the card works (another thread that
// touches the page waits for it), devices still fault, and the write watch sees the stores to a
// range (and only those: not reads, not a swap-out and read back) through either EA. Built twice:
// with a swap file, and without one (WL_XBRT_PAGING_NO_SWAP), where only zero and clean pages give
// frames back and a changed page that needs a frame is a guest crash.
#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "greatest.h"
#include "wl/platform/host/fs_host.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/crash.h"
#include "wl/base/endian.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mem_internal.h"
#include "xbox/runtime/mmio.h"
#include "xbox/runtime/thread.h"
#include "xbox/runtime/xbe.h"

#define FRAMES 64u
#define PAGE WL_XB_PAGE
#define ZFRAMES 16u // the page cache's (WL_XBRT_PAGING_CACHE), beside the pool's FRAMES

static bool g_up;
static char g_dir[256];

static void up(void) {
    if (g_up) {
        return;
    }
    const char *tmp = getenv("TMPDIR");
    snprintf(g_dir, sizeof g_dir, "%s/wl_xbrt_paging_XXXXXX", tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp");
    if (mkdtemp(g_dir) == NULL) {
        return;
    }
    wl_host_fs_set_root(WL_DEVICE_SD, g_dir);
    wl_platform_fs_mount(WL_DEVICE_SD);
    WlXbMemConfig cfg;
    wl_xb_mem_config_default(&cfg);
    cfg.ram_bytes = 16u << 20;
    cfg.frame_limit_bytes = FRAMES * PAGE;
#if defined(WL_XBRT_PAGING_CACHE)
    cfg.frame_limit_bytes += ZFRAMES * PAGE; // (the pool keeps its FRAMES)
    cfg.page_cache_bytes = ZFRAMES * PAGE;
#endif
#if defined(WL_XBRT_PAGING_PACKOLD)
    cfg.pack_irq_off = true; // (packirqoff: the old placement)
#endif
#if defined(WL_XBRT_PAGING_NO_SWAP)
    cfg.swap_path = NULL;
#else
    cfg.swap_path = "sd:/pagefile.sys";
#endif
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

// Pages back from the swap file: read, or unpacked from the page cache.
#define IN(st) ((st).swap_ins + (st).zcache_hits)

static WlXbMemStats stats(void) {
    WlXbMemStats st;
    wl_xb_mem_stats(&st);
    return st;
}

// A word that tells page `i` of a pattern apart at offset `off`.
static uint32_t word(uint32_t seed, uint32_t i, uint32_t off) {
    return (seed * 0x9E3779B1u) ^ (i * 0x85EBCA6Bu) ^ (off * 0xC2B2AE35u);
}

WL_UNUSED static void fill(uint32_t va, uint32_t pages, uint32_t seed) {
    for (uint32_t i = 0; i < pages; i++) {
        for (uint32_t off = 0; off < PAGE; off += 1024u) {
            wl_xb_wr32(va + i * PAGE + off, word(seed, i, off));
        }
    }
}

WL_UNUSED static bool check(uint32_t va, uint32_t pages, uint32_t seed) {
    for (uint32_t i = 0; i < pages; i++) {
        for (uint32_t off = 0; off < PAGE; off += 1024u) {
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

TEST paging_is_on(void) {
    up();
    ASSERT(g_up);
    WlXbMemStats st = stats();
    ASSERT_EQ(FRAMES, st.frames_total);
#if defined(WL_XBRT_PAGING_NO_SWAP)
    ASSERT_EQ(0u, st.swap_slots);
#else
    ASSERT_EQ((16u << 20) / PAGE, st.swap_slots);
#endif
    PASS();
}

TEST zero_pages_go_for_nothing(void) {
    up();
    uint32_t va = alloc(4u * FRAMES);
    ASSERT(va != 0);
    WlXbMemStats a = stats();
    for (uint32_t i = 0; i < 4u * FRAMES; i++) {
        ASSERT_EQ(0u, wl_xb_rd32(va + i * PAGE + 64u)); // read, never written: nothing to keep
    }
    WlXbMemStats b = stats();
    ASSERT(b.frames <= FRAMES);
    ASSERT(b.evictions - a.evictions >= 3u * FRAMES - 8u);
    ASSERT_EQ(b.evictions - a.evictions, b.clean_evictions - a.clean_evictions);
    ASSERT(b.fast_evictions - a.fast_evictions >= FRAMES); // the exception-safe path's (the Wii's DSI)
    ASSERT_EQ(a.swap_outs, b.swap_outs);
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    PASS();
}

TEST stores_are_watched(void) {
    up();
    uint32_t phys = 0;
    ASSERT_EQ(WL_OK, wl_xb_phys_alloc(4u * PAGE, 0, 0xFFFFFFFFu, 0, &phys));
    const uint32_t w = WL_XB_WINDOW | phys;
    fill(w, 4, 9);
    uint32_t stamp = wl_xb_phys_watch(phys, 4u * PAGE);
    ASSERT(stamp != 0);
    ASSERT_FALSE(wl_xb_phys_written(phys, 4u * PAGE, stamp));
    ASSERT(check(w, 4, 9)); // reads are not stores
    ASSERT_FALSE(wl_xb_phys_written(phys, 4u * PAGE, stamp));
    wl_xb_wr32(w + 2u * PAGE + 8u, 1u);
    ASSERT(wl_xb_phys_written(phys, 4u * PAGE, stamp));
    ASSERT_FALSE(wl_xb_phys_written(phys, 2u * PAGE, stamp)); // page granular
    ASSERT(wl_xb_phys_written(phys + 2u * PAGE + 100u, 4u, stamp));
    ASSERT(wl_xb_phys_written(phys, 4u * PAGE, 0)); // no stamp: written
    // armed again: nothing until the next store, which a page written before still shows
    stamp = wl_xb_phys_watch(phys, 4u * PAGE);
    ASSERT_FALSE(wl_xb_phys_written(phys, 4u * PAGE, stamp));
    wl_xb_wr32(w + 2u * PAGE + 12u, 2u);
    ASSERT(wl_xb_phys_written(phys + 2u * PAGE, PAGE, stamp));
    // and once looked at, a store after the look is still seen
    stamp = wl_xb_phys_watch(phys, 4u * PAGE);
    ASSERT_FALSE(wl_xb_phys_written(phys, 4u * PAGE, stamp));
    wl_xb_wr32(w + 3u * PAGE + 8u, 3u);
    ASSERT(wl_xb_phys_written(phys, 4u * PAGE, stamp));
    wl_xb_wr32(w + 3u * PAGE + 12u, 4u);
    ASSERT(wl_xb_phys_written(phys + 3u * PAGE, 4u, stamp));
    // a user page, stored to through its user EA, watched through its physical address
    uint32_t va = alloc(1), uphys = 0;
    ASSERT(va != 0);
    ASSERT(wl_xb_va_to_phys(va, &uphys));
    wl_xb_wr32(va, 5u);
    stamp = wl_xb_phys_watch(uphys, PAGE);
    ASSERT_EQ(5u, wl_xb_rd32(WL_XB_WINDOW | uphys));
    ASSERT_FALSE(wl_xb_phys_written(uphys, PAGE, stamp));
    wl_xb_wr32(va + 4u, 6u);
    ASSERT(wl_xb_phys_written(uphys, PAGE, stamp));
#if !defined(WL_XBRT_PAGING_NO_SWAP)
    {
        // out to the swap file and read back: no store
        stamp = wl_xb_phys_watch(phys, 4u * PAGE);
        const uint32_t n = 3u * FRAMES;
        uint32_t junk = alloc(n);
        ASSERT(junk != 0);
        fill(junk, n, 10);
        ASSERT_FALSE(wl_xb_mem_resident(w));
        ASSERT(check(w, 4, 9));
        ASSERT_FALSE(wl_xb_phys_written(phys, 4u * PAGE, stamp));
        // a store, then out to the swap file before the look: seen
        wl_xb_wr32(w + PAGE + 8u, 7u);
        fill(junk, n, 11);
        ASSERT_FALSE(wl_xb_mem_resident(w + PAGE));
        ASSERT(wl_xb_phys_written(phys + PAGE, PAGE, stamp));
        ASSERT_FALSE(wl_xb_phys_written(phys, PAGE, stamp));
        ASSERT_EQ(7u, wl_xb_rd32(w + PAGE + 8u));
        ASSERT_EQ(WL_OK, wl_xb_va_release(junk, NULL));
    }
#endif
    // a pinned page: the host keeps it open for writing, so it cannot be watched
    ASSERT_EQ(WL_OK, wl_xb_mem_pin(va, 4u));
    ASSERT_EQ(0u, wl_xb_phys_watch(uphys, PAGE));
    wl_xb_mem_unpin(va, 4u);
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    // freed: its bytes are zero now, which counts as written
    stamp = wl_xb_phys_watch(phys, 4u * PAGE);
    ASSERT(stamp != 0);
    ASSERT_EQ(WL_OK, wl_xb_phys_free(phys));
    ASSERT(wl_xb_phys_written(phys, PAGE, stamp));
    // outside the RAM: no watch
    ASSERT_EQ(0u, wl_xb_phys_watch(16u << 20, PAGE));
    ASSERT(wl_xb_phys_written(16u << 20, PAGE, 1u));
    PASS();
}

// The epoch is 32 bits and wraps: a store just after the wrap is still seen by a watch armed just
// before it, and a watch older than the comparison's window counts as written.
TEST watch_survives_the_epoch_wrap(void) {
    up();
    uint32_t phys = 0;
    ASSERT_EQ(WL_OK, wl_xb_phys_alloc(2u * PAGE, 0, 0xFFFFFFFFu, 0, &phys));
    const uint32_t w = WL_XB_WINDOW | phys;
    fill(w, 2, 11);
    g_xb_pg_epoch = 0xFFFFFFF0u;
    uint32_t stamp = wl_xb_phys_watch(phys, 2u * PAGE);
    ASSERT(stamp >= 0xFFFFFFF0u);
    ASSERT_FALSE(wl_xb_phys_written(phys, 2u * PAGE, stamp));
    for (uint32_t i = 0; i < 40u; i++) { // past the wrap: stores to the second page, one watch
        wl_xb_wr32(w + PAGE + 4u * i, i);
        ASSERT(wl_xb_phys_written(phys + PAGE, PAGE, stamp));
        (void)wl_xb_phys_watch(phys + PAGE, PAGE); // re-armed: the epoch moves on
    }
    ASSERT(g_xb_pg_epoch < 0x1000u); // wrapped
    ASSERT_FALSE(wl_xb_phys_written(phys, PAGE, stamp)); // the first page: not stored to
    uint32_t now = wl_xb_phys_watch(phys, 2u * PAGE);
    ASSERT_FALSE(wl_xb_phys_written(phys, 2u * PAGE, now));
    wl_xb_wr32(w + 8u, 7u);
    ASSERT(wl_xb_phys_written(phys, PAGE, now));
    // a stamp from more than the window ago: written, whatever the pages say
    ASSERT(wl_xb_phys_written(phys + PAGE, PAGE, now - WL_XB_PG_EPOCH_WINDOW));
    ASSERT_EQ(WL_OK, wl_xb_phys_free(phys));
    PASS();
}

// The look answers from the pages' epochs and their summaries, the MMU asked only about the pages
// still open: against a model (a store's time against a watch's), over watches of random parts of
// a range that crosses summary words, with stores, reads, looks and arms mixed; and a look leaves
// the pages it found unchanged closed.
TEST watch_looks_agree_with_a_model(void) {
    up();
    enum { N = 20, WATCHES = 6 };
    uint32_t phys = 0;
    ASSERT_EQ(WL_OK, wl_xb_phys_alloc(N * PAGE, 0, 0xFFFFFFFFu, 0, &phys));
    const uint32_t w = WL_XB_WINDOW | phys, p0 = phys >> 12;
    fill(w, N, 12);
    uint32_t t = 1, stored[N] = {0}, first[WATCHES], count[WATCHES], armed[WATCHES], stamp[WATCHES];
    uint32_t x = 99u, looks = 0, written = 0;
    for (uint32_t i = 0; i < WATCHES; i++) {
        first[i] = (i * 7u) % N;
        count[i] = 1u + (i * 5u) % (N - first[i]);
        armed[i] = t++;
        stamp[i] = wl_xb_phys_watch(phys + first[i] * PAGE, count[i] * PAGE);
        ASSERT(stamp[i] != 0);
    }
    for (uint32_t step = 0; step < 3000u; step++) {
        x = x * 1664525u + 1013904223u;
        uint32_t i = (x >> 8) % WATCHES, k = (x >> 16) % N;
        switch ((x >> 28) & 3u) {
        case 0: // a store
            wl_xb_wr32(w + k * PAGE + ((x >> 4) & 0xFFCu), step);
            stored[k] = t++;
            break;
        case 1: // a read
            (void)wl_xb_rd32(w + k * PAGE);
            break;
        case 2: { // a look
            bool model = false;
            for (uint32_t j = first[i]; j < first[i] + count[i]; j++) {
                model |= stored[j] > armed[i];
            }
            bool got = wl_xb_phys_written(phys + first[i] * PAGE + 8u, count[i] * PAGE - 16u, stamp[i]);
            ASSERT_EQ(model, got);
            looks++;
            written += got ? 1u : 0u;
            if (!got) {
                for (uint32_t j = first[i]; j < first[i] + count[i]; j++) {
                    ASSERT_EQ(0u, g_xb_pg_open[(p0 + j) >> 5] & (1u << ((p0 + j) & 31u)));
                }
            }
            break;
        }
        default: // armed again over a new part
            first[i] = k;
            count[i] = 1u + (x >> 4) % (N - k);
            armed[i] = t++;
            stamp[i] = wl_xb_phys_watch(phys + first[i] * PAGE, count[i] * PAGE);
            ASSERT(stamp[i] != 0);
        }
    }
    ASSERT(looks > 500u && written > 50u && written < looks - 50u);
    ASSERT_EQ(WL_OK, wl_xb_phys_free(phys));
    PASS();
}

// Whether an answer kept at *k over region bits `bits` holds now (mem.h, wl_xb_watch_gen: as the device's
// d3d8_watch_kept), *k moved up to the generation when it held through moves elsewhere
static bool kept_holds(const uint32_t *gen, uint32_t *k, uint32_t bits) {
    if (*k == 0) {
        return false;
    }
    uint32_t g = __atomic_load_n(&gen[0], __ATOMIC_ACQUIRE);
    if (g == *k) {
        return true;
    }
    for (; bits != 0; bits &= bits - 1u) {
        if ((int32_t)(__atomic_load_n(&gen[1u + (uint32_t)__builtin_ctz(bits)], __ATOMIC_RELAXED) - *k) > 0) {
            return false;
        }
    }
    *k = g;
    return true;
}

// Answers kept (mem.h, wl_xb_watch_gen): the same mix as above over two or three 128 KB regions (frames for all of
// it without a swap file), each watch keeping its "not written" while the generation stands for its regions; a kept
// answer always agrees with the model and with a whole look, the looks that keep one leave their pages closed, and
// reads move nothing.
TEST watch_kept_answers_agree_with_a_model(void) {
    up();
    enum { N = 40, WATCHES = 8 };
    const uint32_t *gen = wl_xb_watch_gen();
    ASSERT(gen != NULL);
    uint32_t phys = 0;
    ASSERT_EQ(WL_OK, wl_xb_phys_alloc(N * PAGE, 0, 0xFFFFFFFFu, 0, &phys));
    const uint32_t w = WL_XB_WINDOW | phys, p0 = phys >> 12;
    for (uint32_t j = 0; j < N; j++) {
        wl_xb_wr32(w + j * PAGE, j); // (each page made: a frame of its own)
    }
    uint32_t t = 1, stored[N] = {0}, first[WATCHES], count[WATCHES], armed[WATCHES], stamp[WATCHES];
    uint32_t kept[WATCHES] = {0}, bits[WATCHES] = {0};
    uint32_t x = 7u, looks = 0, hits = 0, held = 0, written = 0;
    for (uint32_t i = 0; i < WATCHES; i++) {
        first[i] = (i * 19u) % N;
        count[i] = 1u + (i * 5u) % 12u;
        count[i] = first[i] + count[i] > N ? N - first[i] : count[i];
        armed[i] = t++;
        stamp[i] = wl_xb_phys_watch(phys + first[i] * PAGE, count[i] * PAGE);
        ASSERT(stamp[i] != 0);
    }
    for (uint32_t step = 0; step < 6000u; step++) {
        x = x * 1664525u + 1013904223u;
        uint32_t i = (x >> 8) % WATCHES, k = (x >> 16) % N;
        uint32_t op = (x >> 28) & 15u; // (looks the most: 0 a store, 1-2 a read, 3-13 a look, 14-15 an arm)
        if (op == 0u) {
            wl_xb_wr32(w + k * PAGE + ((x >> 4) & 0xFFCu), step);
            stored[k] = t++;
        } else if (op <= 2u) {
            uint32_t g = gen[0];
            (void)wl_xb_rd32(w + k * PAGE);
            ASSERT_EQ(g, gen[0]); // (a read opens no page for writing)
        } else if (op <= 13u) {
            bool model = false;
            for (uint32_t j = first[i]; j < first[i] + count[i]; j++) {
                model |= stored[j] > armed[i];
            }
            const uint32_t at = phys + first[i] * PAGE + 8u, bytes = count[i] * PAGE - 16u;
            looks++;
            uint32_t was = kept[i];
            if (kept_holds(gen, &kept[i], bits[i])) {
                hits++;
                held += was != gen[0] ? 1u : 0u; // (held through moves of other regions' pages)
                ASSERT_FALSE(model);
                ASSERT_FALSE(wl_xb_phys_written(at, bytes, stamp[i]));
                ASSERT(kept_holds(gen, &kept[i], bits[i])); // (the whole look of closed pages changes nothing)
                continue;
            }
            uint32_t k2 = 0, b2 = 0;
            bool got = wl_xb_phys_written_kept(at, bytes, stamp[i], &k2, &b2);
            ASSERT_EQ(model, got);
            written += got ? 1u : 0u;
            if (got) {
                ASSERT_EQ(0u, k2);
            } else {
                ASSERT(k2 != 0 && k2 == gen[0]); // (the host's look closes every page it looks at)
                for (uint32_t j = first[i]; j < first[i] + count[i]; j++) {
                    ASSERT_EQ(0u, g_xb_pg_open[(p0 + j) >> 5] & (1u << ((p0 + j) & 31u)));
                    ASSERT(b2 & wl_xb_pg_askbit(p0 + j));
                }
            }
            kept[i] = k2;
            bits[i] = b2;
        } else {
            first[i] = k;
            count[i] = 1u + (x >> 4) % 12u;
            count[i] = first[i] + count[i] > N ? N - first[i] : count[i];
            armed[i] = t++;
            stamp[i] = wl_xb_phys_watch(phys + first[i] * PAGE, count[i] * PAGE);
            kept[i] = 0;
            ASSERT(stamp[i] != 0);
        }
    }
    ASSERT(looks > 3000u && hits > 1000u && held > 200u && written > 300u);
    ASSERT_EQ(WL_OK, wl_xb_phys_free(phys));
    PASS();
}

// The region bits: a range's regions (every 32nd 128 KB region one bit), all 32 for a range of 31 regions or more.
TEST watch_region_bits(void) {
    ASSERT_EQ(1u, wl_xb_pg_askbits(0, 1));
    ASSERT_EQ(1u, wl_xb_pg_askbits(0, 32));
    ASSERT_EQ(3u, wl_xb_pg_askbits(31, 2));
    ASSERT_EQ(1u << 5, wl_xb_pg_askbits(5u * 32u + 7u, 20));
    ASSERT_EQ(1u << 5, wl_xb_pg_askbits(37u * 32u, 32)); // (region 37: bit 5)
    ASSERT_EQ(0x80000001u, wl_xb_pg_askbits(31u * 32u + 31u, 2)); // (regions 31 and 32: around the word)
    ASSERT_EQ(0xC0000003u, wl_xb_pg_askbits(30u * 32u, 4u * 32u));
    ASSERT_EQ(0x7FFFFFFFu, wl_xb_pg_askbits(0, 31u * 32u));
    ASSERT_EQ(0xFFFFFFFFu, wl_xb_pg_askbits(0, 31u * 32u + 1u));
    ASSERT_EQ(0xFFFFFFFFu, wl_xb_pg_askbits(100, 4096));
    for (uint32_t p = 0; p < 2048u; p += 13u) {
        for (uint32_t n = 1; n < 1200u; n += 37u) {
            uint32_t want = 0;
            for (uint32_t q = p; q < p + n; q++) {
                want |= wl_xb_pg_askbit(q);
            }
            uint32_t got = wl_xb_pg_askbits(p, n);
            ASSERT_EQ(0u, want & ~got); // (never fewer bits than its pages')
            ASSERT(got == want || got == 0xFFFFFFFFu);
        }
    }
    PASS();
}

// What moves the generation besides a store: a page freed, a user VA's pages given back, arming that brings an old
// page's epoch up; a move for pages of other regions leaves an answer kept, one of its own regions does not.
TEST watch_generation_moves(void) {
    up();
    const uint32_t *gen = wl_xb_watch_gen();
    ASSERT(gen != NULL);
    uint32_t phys = 0, k = 0, kb = 0;
    ASSERT_EQ(WL_OK, wl_xb_phys_alloc(2u * PAGE, 0, 0xFFFFFFFFu, 0, &phys));
    fill(WL_XB_WINDOW | phys, 2, 14);
    uint32_t stamp = wl_xb_phys_watch(phys, 2u * PAGE);
    ASSERT_FALSE(wl_xb_phys_written_kept(phys, 2u * PAGE, stamp, &k, &kb));
    ASSERT(k != 0 && k == gen[0]);
    ASSERT_EQ(wl_xb_pg_askbits(phys >> 12, 2u), kb); // (the range's pages' regions)
    ASSERT(check(WL_XB_WINDOW | phys, 2, 14));
    ASSERT_EQ(k, gen[0]);
    // through the window VA: the same answer, the same generation and bits
    uint32_t k2 = 0, b2 = 0;
    ASSERT_FALSE(wl_xb_window_written_kept(WL_XB_WINDOW | phys, 2u * PAGE, stamp, &k2, &b2));
    ASSERT_EQ(k, k2);
    ASSERT_EQ(kb, b2);
    ASSERT(wl_xb_window_written_kept(0x10000u, PAGE, stamp, &k2, &b2)); // (a user VA: not the window's)
    ASSERT_EQ(0u, k2);
    // a store to a page two regions on moves the generation, not for this answer's regions; one in them does
    {
        uint32_t far = 0;
        ASSERT_EQ(WL_OK, wl_xb_phys_alloc(66u * PAGE, 0, 0xFFFFFFFFu, 0, &far));
        const uint32_t a = far >> 12, c = a + 64u; // (two regions apart: other bits)
        ASSERT_EQ(0u, wl_xb_pg_askbit(a) & wl_xb_pg_askbit(c));
        wl_xb_wr32(WL_XB_WINDOW | far, 16u); // (three pages made: frames for them without a swap file)
        wl_xb_wr32(WL_XB_WINDOW | (far + PAGE), 17u);
        wl_xb_wr32(WL_XB_WINDOW | (far + 64u * PAGE), 18u);
        uint32_t sa = wl_xb_phys_watch(far, PAGE), sc = wl_xb_phys_watch(far + 64u * PAGE, PAGE), ka = 0, ba = 0;
        ASSERT_FALSE(wl_xb_phys_written_kept(far, PAGE, sa, &ka, &ba));
        ASSERT_FALSE(wl_xb_phys_written(far + 64u * PAGE, PAGE, sc)); // (closed: its next store moves the generation)
        ASSERT_EQ(wl_xb_pg_askbit(a), ba);
        uint32_t g0 = gen[0];
        wl_xb_wr32(WL_XB_WINDOW | (far + 64u * PAGE), 1u);
        ASSERT(gen[0] != g0);
        ASSERT(kept_holds(gen, &ka, ba));
        ASSERT_EQ(gen[0], ka); // (now kept at the generation)
        ASSERT(wl_xb_phys_written(far + 64u * PAGE, PAGE, sc));
        ASSERT_FALSE(wl_xb_phys_written(far, PAGE, sa));
        uint32_t sb = wl_xb_phys_watch(far + PAGE, PAGE); // (the next page, of the same region: closed)
        ASSERT_FALSE(wl_xb_phys_written(far + PAGE, PAGE, sb));
        ASSERT(kept_holds(gen, &ka, ba));
        wl_xb_wr32(WL_XB_WINDOW | (far + PAGE + 8u), 2u);
        ASSERT_FALSE(kept_holds(gen, &ka, ba));
        ASSERT_FALSE(wl_xb_phys_written(far, PAGE, sa)); // (the answer itself: still not written)
        ASSERT_EQ(WL_OK, wl_xb_phys_free(far));
    }
    // arming that brings an older page's epoch up (the stamp of before may now see it newer)
    uint32_t q = 0;
    ASSERT_EQ(WL_OK, wl_xb_phys_alloc(PAGE, 0, 0xFFFFFFFFu, 0, &q));
    fill(WL_XB_WINDOW | q, 1, 15);
    uint32_t qs = wl_xb_phys_watch(q, PAGE), qk = 0, qb = 0;
    ASSERT_FALSE(wl_xb_phys_written_kept(q, PAGE, qs, &qk, &qb));
    ASSERT(qk != 0 && qk == gen[0]);
    g_xb_pg_epoch += WL_XB_PG_EPOCH_WINDOW; // (as after a quarter of the count's sightings)
    (void)wl_xb_phys_watch(q, PAGE);
    ASSERT_FALSE(kept_holds(gen, &qk, qb));
    g_xb_pg_epoch -= WL_XB_PG_EPOCH_WINDOW;
    // freed: zero now, which counts as written
    stamp = wl_xb_phys_watch(phys, 2u * PAGE);
    ASSERT_FALSE(wl_xb_phys_written_kept(phys, 2u * PAGE, stamp, &k, &kb));
    ASSERT(k != 0);
    ASSERT_EQ(WL_OK, wl_xb_phys_free(phys));
    ASSERT_FALSE(kept_holds(gen, &k, kb));
    ASSERT(wl_xb_phys_written_kept(phys, PAGE, stamp, &k, &kb));
    ASSERT_EQ(0u, k);
    ASSERT_EQ(WL_OK, wl_xb_phys_free(q));
    // a user VA given back (its VA may get other pages)
    uint32_t va = alloc(1), uphys = 0;
    ASSERT(va != 0 && wl_xb_va_to_phys(va, &uphys));
    wl_xb_wr32(va, 5u);
    stamp = wl_xb_phys_watch(uphys, PAGE);
    ASSERT_FALSE(wl_xb_phys_written_kept(uphys, PAGE, stamp, &k, &kb));
    ASSERT(k != 0 && k == gen[0]);
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    ASSERT_FALSE(kept_holds(gen, &k, kb));
    // no stamp, outside the RAM: written, nothing kept
    ASSERT(wl_xb_phys_written_kept(uphys, PAGE, 0, &k, &kb));
    ASSERT_EQ(0u, k);
    ASSERT(wl_xb_phys_written_kept(16u << 20, PAGE, 1u, &k, &kb));
    ASSERT_EQ(0u, k);
    PASS();
}

// The freeze watch's reads (wl_xb_mem_peek, without the guest lock): a resident page's bytes, and
// nothing (no fault, no swap-in) for a page swapped out or in swap I/O.
TEST peeks_never_fault(void) {
    up();
    const uint32_t n = 4u;
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    fill(va, n, 9);
    uint8_t b[4];
    for (uint32_t i = 0; i < n; i++) {
        ASSERT(wl_xb_mem_peek(va + i * PAGE + 1024u, b, 4));
        ASSERT_EQ_FMT(word(9, i, 1024u), wl_rd_le32(b), "%08x");
    }
    ASSERT(!wl_xb_mem_peek(va + PAGE - 2u, b, 4)); // across two pages: refused
    uint32_t phys = 0;
    ASSERT(wl_xb_va_to_phys(va, &phys));
    uint32_t p = phys >> WL_XB_PAGE_SHIFT;
    g_xb_pg_flags[p] |= WL_XB_PG_IO; // as while its frame is written to the swap file
    ASSERT(!wl_xb_mem_peek(va, b, 4));
    g_xb_pg_flags[p] &= (uint8_t)~WL_XB_PG_IO;
    ASSERT(wl_xb_mem_peek(va, b, 4));
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
#if !defined(WL_XBRT_PAGING_NO_SWAP)
    // more pages than frames: the ones swapped out read as nothing, and the peeks bring none back
    const uint32_t m = 4u * FRAMES;
    va = alloc(m);
    ASSERT(va != 0);
    fill(va, m, 10);
    WlXbMemStats a = stats();
    uint32_t seen = 0;
    for (uint32_t i = 0; i < m; i++) {
        bool res = wl_xb_mem_resident(va + i * PAGE);
        bool ok = wl_xb_mem_peek(va + i * PAGE, b, 4);
        ASSERT_EQ(res, ok);
        if (ok) {
            ASSERT_EQ_FMT(word(10, i, 0), wl_rd_le32(b), "%08x");
            seen++;
        }
    }
    WlXbMemStats c = stats();
    ASSERT_EQ(a.swap_ins, c.swap_ins);
    ASSERT(seen > 0 && seen <= FRAMES);
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
#endif
    PASS();
}

#if !defined(WL_XBRT_PAGING_NO_SWAP)

TEST changed_pages_swap_out_and_back(void) {
    up();
    const uint32_t n = 8u * FRAMES;
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    WlXbMemStats a = stats();
    fill(va, n, 1);
    ASSERT(check(va, n, 1));
    ASSERT(check(va, n, 1));
    WlXbMemStats b = stats();
    ASSERT(b.frames <= FRAMES);
    ASSERT(b.swap_outs - a.swap_outs >= n - FRAMES);
    ASSERT(IN(b) - IN(a) >= n - FRAMES);
#if defined(WL_XBRT_PAGING_CACHE)
    ASSERT(b.zcache_hits - a.zcache_hits >= n - FRAMES - ZFRAMES); // most from the cache
    ASSERT(b.zcache_pages != 0);
#endif
    ASSERT(b.swap_writes - a.swap_writes < (b.swap_outs - a.swap_outs) / 4u); // batched
    ASSERT_EQ((uint64_t)(b.swap_outs - a.swap_outs) * PAGE, b.swap_write_bytes - a.swap_write_bytes);
    ASSERT_EQ((uint64_t)(b.swap_ins - a.swap_ins) * PAGE, b.swap_read_bytes - a.swap_read_bytes);
    ASSERT(b.swap_slots_used >= n - FRAMES);
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    WlXbMemStats c = stats();
    ASSERT(c.swap_slots_used + n - FRAMES <= b.swap_slots_used + FRAMES); // the slots came back
    PASS();
}

// Pages read back clean (copies in the swap file, and in the page cache when there is one), then
// changed: their next return brings the new bytes, never the old copy's; and once more after that.
TEST changed_pages_never_come_back_stale(void) {
    up();
    const uint32_t n = 3u * FRAMES;
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    fill(va, n, 40);
    ASSERT(check(va, n, 40));
    ASSERT(check(va, n, 40)); // clean copies, gone and back
    for (uint32_t i = 0; i < n; i += 2u) {
        wl_xb_wr32(va + i * PAGE + 2048u, 0x5EED0000u + i); // every other page changed (not zero)
    }
    for (uint32_t round = 0; round < 2u; round++) {
        for (uint32_t i = 0; i < n; i++) {
            ASSERT_EQ_FMT(i % 2u == 0 ? 0x5EED0000u + i : word(40, i, 2048u), wl_xb_rd32(va + i * PAGE + 2048u), "%08x");
            ASSERT_EQ_FMT(word(40, i, 1024u), wl_xb_rd32(va + i * PAGE + 1024u), "%08x");
        }
    }
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    PASS();
}

TEST clean_pages_read_back_go_for_nothing(void) {
    up();
    const uint32_t n = 6u * FRAMES;
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    fill(va, n, 2);
    ASSERT(check(va, n, 2)); // every page read back once: clean copies of their slots
    WlXbMemStats a = stats();
    ASSERT(check(va, n, 2)); // only clean pages to take frames from: no write
    WlXbMemStats b = stats();
    ASSERT_EQ(a.swap_outs, b.swap_outs);
    ASSERT(IN(b) - IN(a) >= n - FRAMES);
    ASSERT(b.clean_evictions - a.clean_evictions >= n - FRAMES);
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    PASS();
}

// Laundering (paging.c): clean pages in use (read back from the swap file) keep their frames while
// pages changed once and not used since go, written out first: the clock takes frames by use, not by
// whether a page is clean ("launderold" before: the clean pages went first, each fault, and were
// read back again and again while the changed ones kept their frames).
TEST clean_pages_in_use_outlive_cold_changed_ones(void) {
    up();
    const uint32_t hot = FRAMES / 4u, cold = FRAMES, stream = 4u * FRAMES;
    uint32_t h = alloc(hot), c = alloc(cold), s = alloc(stream);
    ASSERT(h != 0 && c != 0 && s != 0);
    fill(h, hot, 11);
    fill(c, cold, 12);         // the hot set written out for these, which fill the frames changed
    ASSERT(check(h, hot, 11)); // read back: clean copies of their slots
    WlXbMemStats a = stats();
    for (uint32_t i = 0; i < stream; i++) {
        wl_xb_wr32(s + i * PAGE, i + 1u); // a new page each turn: a frame asked for
        for (uint32_t k = 0; k < hot; k++) {
            (void)wl_xb_rd32(h + k * PAGE); // the hot set used every turn
        }
    }
    WlXbMemStats b = stats();
    // the hot set kept its frames: read back 9-19 times in 256 turns (launderold: 101-114)
    ASSERT_LT(IN(b) - IN(a), 2u * hot);
    ASSERT(check(h, hot, 11));
    ASSERT(check(c, cold, 12));
    for (uint32_t i = 0; i < stream; i++) {
        ASSERT_EQ(i + 1u, wl_xb_rd32(s + i * PAGE));
    }
    ASSERT_EQ(WL_OK, wl_xb_va_release(h, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(c, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(s, NULL));
    PASS();
}

#if defined(WL_XBRT_PAGING_CACHE)
// A page half random words (packs to about half a page: a few fit the cache), half zero.
static void fill_half(uint32_t va, uint32_t pages, uint32_t seed) {
    for (uint32_t i = 0; i < pages; i++) {
        for (uint32_t off = 0; off < PAGE / 2u; off += 4u) {
            wl_xb_wr32(va + i * PAGE + off, word(seed, i, off));
        }
    }
}

// The page cache's packing never runs in the fault's exception context (interrupts off: the OS's
// 100 us), unless "packirqoff": a fault whose look meets a clean page to pack leaves it to the slow
// path, which evicts the same page and packs it after its lock section; the bytes all come back.
TEST packs_wait_for_interrupts_on(void) {
    up();
    const uint32_t n = 3u * FRAMES;
    uint32_t va = alloc(n), fresh = alloc(FRAMES);
    ASSERT(va != 0 && fresh != 0);
    fill_half(va, n, 7);
    for (uint32_t i = 0; i < n; i++) {
        ASSERT_EQ_FMT(word(7, i, 1020u), wl_xb_rd32(va + i * PAGE + 1020u), "%08x"); // clean copies now
    }
    WlXbMemStats a = stats();
    for (uint32_t i = 0; i < FRAMES; i++) {
        wl_xb_wr32(fresh + i * PAGE, i + 1u); // zero pages: frames through the fault, from clean pages
    }
    WlXbMemStats b = stats();
    ASSERT(b.zcache_puts - a.zcache_puts >= FRAMES / 2u); // the clean pages that went were packed
#if defined(WL_XBRT_PAGING_PACKOLD)
    ASSERT(b.fast_packs - a.fast_packs >= FRAMES / 2u); // in the fault, as before
    ASSERT_EQ(0u, b.packs_put_off - a.packs_put_off);
#else
    ASSERT_EQ(0u, b.fast_packs); // never in the fault
    ASSERT(b.packs_put_off - a.packs_put_off >= FRAMES / 2u);
#endif
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t off = 0; off < PAGE / 2u; off += 256u) {
            ASSERT_EQ_FMT(word(7, i, off), wl_xb_rd32(va + i * PAGE + off), "%08x");
        }
    }
    for (uint32_t i = 0; i < FRAMES; i++) {
        ASSERT_EQ(i + 1u, wl_xb_rd32(fresh + i * PAGE));
    }
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(fresh, NULL));
    PASS();
}
#endif

TEST both_eas_see_one_page(void) {
    up();
    const uint32_t n = 4u * FRAMES;
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    fill(va, n, 3);
    // through the window, after most of them went to the swap file
    for (uint32_t i = 0; i < n; i++) {
        uint32_t phys = 0;
        ASSERT(wl_xb_va_to_phys(va + i * PAGE, &phys));
        ASSERT_EQ(word(3, i, 1024u), wl_xb_rd32(WL_XB_WINDOW | (phys + 1024u)));
        wl_xb_wr32(WL_XB_TILED | (phys + 2048u), 0xA5000000u | i); // and back the other way
    }
    for (uint32_t i = 0; i < n; i++) {
        ASSERT_EQ(0xA5000000u | i, wl_xb_rd32(va + i * PAGE + 2048u));
        ASSERT_EQ(word(3, i, 3072u), wl_xb_rd32(va + i * PAGE + 3072u));
    }
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    PASS();
}

TEST pinned_pages_keep_their_frames(void) {
    up();
    uint32_t pin = alloc(2);
    ASSERT(pin != 0);
    ASSERT_EQ(WL_OK, wl_xb_mem_pin(pin, PAGE + 8u)); // two pages
    ASSERT(wl_xb_mem_resident(pin) && wl_xb_mem_resident(pin + PAGE));
    ASSERT_EQ(2u, stats().pinned_pages);
    wl_xb_wr32(pin + 16u, 0x5EED0001u);
    const uint32_t n = 4u * FRAMES;
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    fill(va, n, 4);
    ASSERT(wl_xb_mem_resident(pin) && wl_xb_mem_resident(pin + PAGE));
    ASSERT(check(va, n, 4));
    ASSERT(wl_xb_mem_resident(pin));
    ASSERT_EQ(0x5EED0001u, wl_xb_rd32(pin + 16u));
    // the window of a pinned page is open too (a host thread may write it without the lock)
    uint32_t phys = 0;
    ASSERT(wl_xb_va_to_phys(pin, &phys));
    ASSERT_EQ(0x5EED0001u, wl_xb_rd32(WL_XB_WINDOW | (phys + 16u)));
    // at most half the frames
    uint32_t big = alloc(FRAMES);
    ASSERT(big != 0);
    ASSERT_EQ(WL_ERR_NOMEM, wl_xb_mem_pin(big, FRAMES * PAGE));
    wl_xb_mem_unpin(big, FRAMES * PAGE);
    wl_xb_mem_unpin(pin, 2u * PAGE);
    ASSERT_EQ(0u, stats().pinned_pages);
    ASSERT(check(va, n, 4)); // the unpinned pages may go now, their bytes kept
    ASSERT_EQ(0x5EED0001u, wl_xb_rd32(pin + 16u));
    ASSERT_EQ(WL_ERR_RANGE, wl_xb_mem_pin(0x0F000000u, 4)); // not committed
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(big, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(pin, NULL));
    PASS();
}

TEST relocation_carries_swapped_pages(void) {
    up();
    uint32_t va = alloc(1);
    ASSERT(va != 0);
    wl_xb_wr32(va + 0x100u, 0xCAFEF00Du);
    uint32_t p0 = 0;
    ASSERT(wl_xb_va_to_phys(va, &p0));
    // pushed out to the swap file
    const uint32_t n = 3u * FRAMES;
    uint32_t junk = alloc(n);
    ASSERT(junk != 0);
    fill(junk, n, 5);
    ASSERT(!wl_xb_mem_resident(va));
    // a pinned range over its physical page: the page moves, its slot with it
    uint32_t got = 0;
    ASSERT_EQ(WL_OK, wl_xb_phys_alloc(PAGE, p0, p0 + PAGE - 1u, 0, &got));
    ASSERT_EQ_FMT(p0, got, "%x");
    uint32_t p1 = 0;
    ASSERT(wl_xb_va_to_phys(va, &p1));
    ASSERT(p1 != p0);
    ASSERT_EQ_FMT(0xCAFEF00Du, wl_xb_rd32(va + 0x100u), "%08x");
    ASSERT_EQ_FMT(0xCAFEF00Du, wl_xb_rd32(WL_XB_WINDOW | (p1 + 0x100u)), "%08x");
    ASSERT_EQ_FMT(0u, wl_xb_rd32(WL_XB_WINDOW | (p0 + 0x100u)), "%08x"); // the pinned page is clean
    // and a resident one moves too
    wl_xb_wr32(va + 0x200u, 0x12345678u);
    ASSERT(wl_xb_mem_resident(va));
    uint32_t got2 = 0;
    ASSERT_EQ(WL_OK, wl_xb_phys_alloc(PAGE, p1, p1 + PAGE - 1u, 0, &got2));
    ASSERT_EQ_FMT(0x12345678u, wl_xb_rd32(va + 0x200u), "%08x");
    ASSERT_EQ_FMT(0xCAFEF00Du, wl_xb_rd32(va + 0x100u), "%08x");
    ASSERT(check(junk, n, 5));
    ASSERT_EQ(WL_OK, wl_xb_phys_free(got));
    ASSERT_EQ(WL_OK, wl_xb_phys_free(got2));
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(junk, NULL));
    PASS();
}

TEST freed_pages_come_back_zero(void) {
    up();
    const uint32_t n = 3u * FRAMES;
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    fill(va, n, 6);
    WlXbMemStats a = stats();
    ASSERT_EQ(WL_OK, wl_xb_va_decommit(va, n * PAGE));
    WlXbMemStats b = stats();
    ASSERT(b.swap_slots_used + (n - FRAMES) <= a.swap_slots_used + 8u);
    ASSERT(b.frames_free > a.frames_free);
    ASSERT_EQ(WL_OK, wl_xb_va_commit(va, n * PAGE, WL_XB_PROT_READWRITE));
    for (uint32_t i = 0; i < n; i++) {
        ASSERT_EQ(0u, wl_xb_rd32(va + i * PAGE));
    }
    // contiguous memory too
    uint32_t phys = 0;
    ASSERT_EQ(WL_OK, wl_xb_phys_alloc(n * PAGE, 0, 0xFFFFFFFFu, 0, &phys));
    fill(WL_XB_WINDOW | phys, n, 7);
    ASSERT(check(WL_XB_WINDOW | phys, n, 7));
    ASSERT_EQ(WL_OK, wl_xb_phys_free(phys));
    ASSERT_EQ(0u, wl_xb_rd32(WL_XB_WINDOW | (phys + PAGE)));
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    PASS();
}

TEST discarded_pages_cost_nothing(void) {
    up();
    const uint32_t n = 3u * FRAMES;
    uint32_t phys = 0;
    ASSERT_EQ(WL_OK, wl_xb_phys_alloc(n * PAGE, 0, 0xFFFFFFFFu, 0, &phys));
    uint32_t va = WL_XB_WINDOW | phys;
    fill(va, n, 11); // changed pages, most of them in the swap file now
    WlXbMemStats a = stats();
    uint32_t held = 0;
    ASSERT_EQ(WL_OK, wl_xb_va_discard(va + PAGE / 2u, (n - 1u) * PAGE + PAGE / 2u, &held)); // not the first page
    ASSERT_EQ(n - 1u, held);
    WlXbMemStats b = stats();
    ASSERT(b.swap_slots_used + (n - FRAMES) <= a.swap_slots_used + 8u); // the slots came back
    ASSERT(b.frames_free > a.frames_free);
    ASSERT(check(va, 1, 11));
    for (uint32_t i = 1; i < n; i++) {
        ASSERT_EQ(0u, wl_xb_rd32(va + i * PAGE + 4u * i));
    }
    WlXbMemStats c = stats();
    ASSERT(c.swap_ins <= b.swap_ins + 1u); // nothing read back (the first page at most)
    uint32_t other = alloc(2u * FRAMES); // the discarded pages go again: nothing to write for them
    ASSERT(other != 0);
    fill(other, 2u * FRAMES, 12);
    WlXbMemStats d = stats();
    ASSERT(d.swap_outs - c.swap_outs <= 2u * FRAMES); // only the new pages' own
    ASSERT_EQ(WL_ERR_RANGE, wl_xb_va_discard(0xFFFFF000u, 0x2000u, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(other, NULL));
    ASSERT_EQ(WL_OK, wl_xb_phys_free(phys));
    PASS();
}

TEST cleared_pages_go_out_as_zero(void) {
    up();
    const uint32_t n = 3u * FRAMES;
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    WlXbMemStats a = stats();
    for (uint32_t i = 0; i < n; i++) {
        wl_xb_wr32(va + i * PAGE + 128u, 0x5A5A5A5Au); // changed, then zero again
        wl_xb_wr32(va + i * PAGE + 128u, 0u);
    }
    WlXbMemStats b = stats();
    ASSERT(b.zero_outs - a.zero_outs >= n - FRAMES - 8u); // their frames back with nothing written
    for (uint32_t i = 0; i < n; i++) {
        ASSERT_EQ(0u, wl_xb_rd32(va + i * PAGE + 128u));
    }
    WlXbMemStats c = stats();
    ASSERT_EQ(b.swap_ins, c.swap_ins); // nothing to read back either
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    PASS();
}

// Changed pages cleared again and then left alone go when the clock comes round, with nothing
// written, rather than keeping their frames while clean pages are taken (by the exception-safe
// path too: no batch is needed), and come back zero.
TEST cold_cleared_pages_give_their_frames_back(void) {
    up();
    const uint32_t z = FRAMES / 2u, n = 4u * FRAMES;
    uint32_t zva = alloc(z), rva = alloc(n);
    ASSERT(zva != 0 && rva != 0);
    for (uint32_t i = 0; i < z; i++) {
        wl_xb_wr32(zva + i * PAGE + 256u, 0xA5A5A5A5u); // changed, then zero again: resident and dirty
        wl_xb_wr32(zva + i * PAGE + 256u, 0u);
    }
    WlXbMemStats a = stats();
    for (uint32_t i = 0; i < n; i++) {
        ASSERT_EQ(0u, wl_xb_rd32(rva + i * PAGE + 64u)); // only clean pages to take besides them
    }
    WlXbMemStats b = stats();
    ASSERT(b.zero_outs - a.zero_outs >= z - 8u); // gone with nothing written
    ASSERT_EQ(a.swap_outs, b.swap_outs);
    ASSERT(b.fast_evictions - a.fast_evictions >= z - 8u);
    for (uint32_t i = 0; i < z; i++) {
        ASSERT_EQ(0u, wl_xb_rd32(zva + i * PAGE + 256u));
    }
    WlXbMemStats c = stats();
    ASSERT_EQ(b.swap_ins, c.swap_ins); // nothing to read back
    ASSERT(c.returns - b.returns >= z - 8u); // back after losing their frames (the refault count)
    ASSERT_EQ(WL_OK, wl_xb_va_release(zva, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(rva, NULL));
    PASS();
}

TEST file_reads_spare_swap_ins(void) {
    up();
    const uint32_t n = 2u * FRAMES;
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    fill(va, n, 8); // the first pages are in the swap file now
    static uint8_t src[4u * PAGE];
    for (uint32_t i = 0; i < sizeof src; i++) {
        src[i] = (uint8_t)(i * 7u + 1u);
    }
    // whole pages: not read back; the partial pages at either end keep their other bytes
    WlXbMemStats a = stats();
    wl_xb_copy_in(va + 100u, src, 3u * PAGE);
    WlXbMemStats b = stats();
    ASSERT_EQ(2u, b.swap_ins_spared - a.swap_ins_spared);
    ASSERT_EQ(2u, IN(b) - IN(a));
    static uint8_t got[3u * PAGE];
    wl_xb_copy_out(got, va + 100u, sizeof got);
    ASSERT_MEM_EQ(src, got, sizeof got);
    ASSERT_EQ(word(8, 0, 0), wl_xb_rd32(va));
    ASSERT_EQ(word(8, 3, 1024), wl_xb_rd32(va + 3u * PAGE + 1024u));
    for (uint32_t i = 4; i < n; i++) { // the rest of the buffer as it was
        ASSERT_EQ(word(8, i, 2048), wl_xb_rd32(va + i * PAGE + 2048u));
    }
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    PASS();
}

#if !defined(WL_XBRT_PAGING_NO_SWAP)
// A file of `pages` pages of pattern `seed` as the guest reads it (little-endian words), open
// read-write.
// With g_noise, the bytes around the pattern's words are noise: pages that do not pack small (the
// page cache keeps none of them, so their touches read the card).
static bool g_noise;

static WlPlatformFile *pattern_file(const char *path, uint32_t pages, uint32_t seed) {
    WlPlatformFile *f = NULL;
    if (wl_platform_fs_open(path, WL_FILE_READ_WRITE, &f) != WL_OK) {
        return NULL;
    }
    static uint8_t page[PAGE];
    for (uint32_t i = 0; i < pages; i++) {
        memset(page, 0, sizeof page);
        for (uint32_t off = 0; g_noise && off < PAGE; off += 4u) {
            wl_wr_le32(page + off, word(seed + 1000u, i, off) * 0x2545F491u);
        }
        for (uint32_t off = 0; off < PAGE; off += 1024u) {
            wl_wr_le32(page + off, word(seed, i, off));
        }
        if (wl_platform_fs_write_at(f, (uint64_t)i * PAGE, page, PAGE) != WL_OK) {
            wl_platform_fs_close(f);
            return NULL;
        }
    }
    return f;
}

// A file read as the kernel's: `pages` pages of `f` from page `at` to `va` in 64 KB chunks, then
// the whole pages remember the file.
static void file_read(uint32_t va, WlPlatformFile *f, uint32_t at, uint32_t pages) {
    static uint8_t buf[16u * PAGE];
    for (uint32_t i = 0; i < pages; i += 16u) {
        uint32_t k = pages - i < 16u ? pages - i : 16u;
        if (wl_platform_fs_read_at(f, (uint64_t)(at + i) * PAGE, buf, k * PAGE) == WL_OK) {
            wl_xb_copy_in(va + i * PAGE, buf, k * PAGE);
        }
    }
    wl_xb_file_pages(va, pages * PAGE, f, (uint64_t)at * PAGE);
}

TEST file_pages_need_no_swap_out(void) {
    up();
    const uint32_t n = 2u * FRAMES;
    WlPlatformFile *f = pattern_file("sd:/filed.bin", n, 21);
    ASSERT(f != NULL);
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    WlXbMemStats a = stats();
    file_read(va, f, 0, n); // (pages taken back during the read are written out, then forget it)
    WlXbMemStats b = stats();
    ASSERT_EQ(n, b.file_copies - a.file_copies);
    // twice the pool read twice: each page comes back from the file and goes with nothing written
    ASSERT(check(va, n, 21));
    ASSERT(check(va, n, 21));
    WlXbMemStats c = stats();
    ASSERT_EQ(0u, c.swap_outs - b.swap_outs);
    ASSERT_EQ(0u, c.swap_ins - b.swap_ins);
    ASSERT((c.file_ins + c.file_ahead + c.zcache_hits) - (b.file_ins + b.file_ahead + b.zcache_hits) >= n);
    ASSERT(c.file_ahead > b.file_ahead); // read in order: the pages after each come in its read
    ASSERT(c.file_evictions - b.file_evictions >= n);
    // a read over pages that went: not read back from the file to be overwritten
    file_read(va, f, 0, n);
    WlXbMemStats d = stats();
    ASSERT_EQ(c.file_ins, d.file_ins);
    ASSERT_EQ(c.file_ahead, d.file_ahead);
    ASSERT(check(va, n, 21));
    // freed: the file's pages are gone with the memory, nothing is left to forget
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    WlXbMemStats e = stats();
    ASSERT_EQ(WL_OK, wl_xb_file_forget(f, 0, UINT64_MAX));
    WlXbMemStats g = stats();
    ASSERT_EQ(e.file_forgets, g.file_forgets);
    wl_platform_fs_close(f);
    wl_platform_fs_remove("sd:/filed.bin");
    PASS();
}

// Pages a device converted (wl_xb_phys_converted: the GPU's textures) give their frames back before
// the clock's choice, used lately or not, while they are clean copies of their file.
TEST converted_pages_go_first(void) {
    up();
    const uint32_t n = 16u;
    WlPlatformFile *f = pattern_file("sd:/converted.bin", n, 23);
    ASSERT(f != NULL);
    uint32_t va = alloc(n), other = alloc(FRAMES);
    ASSERT(va != 0 && other != 0);
    file_read(va, f, 0, n);
    ASSERT(check(va, n, 23)); // (used: the clock would pass them by once)
    for (uint32_t i = 0; i < n; i++) {
        uint32_t phys = 0;
        ASSERT(wl_xb_va_to_phys(va + i * PAGE, &phys));
        wl_xb_phys_converted(phys, PAGE);
    }
    wl_xb_wr32(va + 3u * PAGE + 8u, 0xC0FFEEu); // changed: an ordinary page again
    WlXbMemStats a = stats();
    fill(other, FRAMES, 24); // a pool's worth of new pages
    WlXbMemStats b = stats();
    ASSERT_EQ(n - 1u, b.converted_evictions - a.converted_evictions);
    // they come back from their file
    ASSERT_EQ(0xC0FFEEu, wl_xb_rd32(va + 3u * PAGE + 8u));
    wl_xb_wr32(va + 3u * PAGE + 8u, word(23, 3, 8)); // (back to the pattern for the check)
    ASSERT(check(va, n, 23));
    // their returns counted by the evictions between (a pool's worth at most: under 8192 here), and by who
    // (no guest thread holds the lock in this test: "no guest")
    char text[256];
    ASSERT(wl_xb_pg_returns_text(text, sizeof text) != 0);
    const char *conv = strstr(text, "; converted first");
    ASSERT(conv != NULL);
    unsigned d[7] = {0}, who = 0;
    ASSERT_EQ(7, sscanf(conv, "; converted first <256:%u <512:%u <1024:%u <2048:%u <4096:%u <8192:%u more:%u", &d[0],
                        &d[1], &d[2], &d[3], &d[4], &d[5], &d[6]));
    ASSERT(d[0] + d[1] + d[2] + d[3] + d[4] + d[5] >= n - 1u);
    const char *by = strstr(text, ", no guest ");
    ASSERT(by != NULL && sscanf(by, ", no guest %u", &who) == 1 && who >= n - 1u);
    ASSERT(check(other, FRAMES, 24));
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(other, NULL));
    ASSERT_EQ(WL_OK, wl_xb_file_forget(f, 0, UINT64_MAX));
    wl_platform_fs_close(f);
    wl_platform_fs_remove("sd:/converted.bin");
    PASS();
}

// Converted pages that are not a file's copies (a title's loaded textures, its file closed: changed pages) go first
// too, written out, while they are not stored to since their conversion; one stored to since is an ordinary page
// ("texfirstold": a file's clean copies alone).
TEST changed_converted_pages_go_first(void) {
    up();
    const uint32_t n = 16u;
    uint32_t va = alloc(n), other = alloc(FRAMES);
    ASSERT(va != 0 && other != 0);
    fill(va, n, 25); // changed pages, no copy
    for (uint32_t i = 0; i < n; i++) {
        uint32_t phys = 0;
        ASSERT(wl_xb_va_to_phys(va + i * PAGE, &phys));
        ASSERT(wl_xb_phys_watch(phys, PAGE) != 0); // (a texture's: under the watch)
        wl_xb_phys_converted(phys, PAGE);
    }
    wl_xb_wr32(va + 5u * PAGE + 8u, 0xC0FFEEu); // stored to since: an ordinary page again
    WlXbMemStats a = stats();
    const uint32_t more = a.frames_free + n - 1u; // the free frames, then as many as were converted unstored
    ASSERT(more <= FRAMES);
    fill(other, more, 26); // the converted pages give their frames first, written out
    WlXbMemStats b = stats();
    ASSERT_EQ(n - 1u, b.swap_outs - a.swap_outs);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t phys = 0;
        ASSERT(wl_xb_va_to_phys(va + i * PAGE, &phys));
        if (i != 5u) {
            ASSERT_EQ_FMT(0u, (unsigned)g_xb_pg_frame[phys >> WL_XB_PAGE_SHIFT], "%u"); // (just written: not the clock's)
        }
    }
    ASSERT_EQ(0xC0FFEEu, wl_xb_rd32(va + 5u * PAGE + 8u));
    wl_xb_wr32(va + 5u * PAGE + 8u, word(25, 5, 8)); // (back to the pattern for the check)
    ASSERT(check(va, n, 25));
    ASSERT(check(other, more, 26));
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(other, NULL));
    PASS();
}

TEST file_pages_forget_their_file(void) {
    up();
    const uint32_t n = 2u * FRAMES, half = FRAMES;
    WlPlatformFile *f = pattern_file("sd:/forget.bin", n, 22);
    ASSERT(f != NULL);
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    file_read(va, f, 0, n);
    // a store: that page is no longer the file's (written to the swap file if it goes)
    wl_xb_wr32(va + 5u * PAGE + 8u, 0xC0FFEEu);
    ASSERT(check(va, n, 22)); // (every page taken back once)
    WlXbMemStats b = stats();
    ASSERT_EQ(0xC0FFEEu, wl_xb_rd32(va + 5u * PAGE + 8u));
    // its first half written over: forgotten first, the guest keeps the bytes it read
    ASSERT_EQ(WL_OK, wl_xb_file_forget(f, 0, (uint64_t)half * PAGE));
    WlXbMemStats c = stats();
    ASSERT(c.file_forgets - b.file_forgets >= half - 1u);
    ASSERT(c.file_forget_ins > b.file_forget_ins);
    static uint8_t page[PAGE];
    memset(page, 0x5A, sizeof page);
    for (uint32_t i = 0; i < half; i++) {
        ASSERT_EQ(WL_OK, wl_platform_fs_write_at(f, (uint64_t)i * PAGE, page, PAGE));
    }
    ASSERT(check(va, n, 22));
    ASSERT_EQ(0xC0FFEEu, wl_xb_rd32(va + 5u * PAGE + 8u));
    // a forget of a range that starts inside a page takes that page too
    ASSERT_EQ(WL_OK, wl_xb_file_forget(f, (uint64_t)(half + 3u) * PAGE + 100u, 1));
    WlXbMemStats d = stats();
    ASSERT_EQ(1u, d.file_forgets - c.file_forgets);
    // cut short past the half and three pages: what it held stays
    ASSERT_EQ(WL_OK, wl_xb_file_forget(f, (uint64_t)(half + 4u) * PAGE, UINT64_MAX));
    ASSERT_EQ(WL_OK, wl_platform_fs_truncate(f, (uint64_t)(half + 4u) * PAGE));
    ASSERT(check(va, n, 22));
    // closed (and gone): every page forgotten, none reads from it again
    ASSERT_EQ(WL_OK, wl_xb_file_forget(f, 0, UINT64_MAX));
    wl_platform_fs_close(f);
    wl_platform_fs_remove("sd:/forget.bin");
    WlXbMemStats e = stats();
    ASSERT(check(va, n, 22));
    ASSERT(check(va, n, 22));
    ASSERT_EQ(0xC0FFEEu, wl_xb_rd32(va + 5u * PAGE + 8u));
    WlXbMemStats g = stats();
    ASSERT_EQ(e.file_ins, g.file_ins);
    ASSERT(IN(g) > IN(e));
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    PASS();
}

static WlResult xbe_read(void *user, uint32_t offset, void *dst, uint32_t n) {
    return wl_platform_fs_read_at(user, offset, dst, n);
}

// Whether the guest page at `va` holds the file's bytes at `at`.
static bool page_is_file(uint32_t va, WlPlatformFile *f, uint64_t at) {
    static uint8_t want[PAGE], got[PAGE];
    if (wl_platform_fs_read_at(f, at, want, PAGE) != WL_OK) {
        return false;
    }
    wl_xb_copy_out(got, va, PAGE);
    return memcmp(want, got, PAGE) == 0;
}

TEST xbe_sections_stay_file_pages(void) {
    up();
    // an image larger than the pool: a section aligned in the file and in memory, and one whose
    // address is not page-aligned (its whole pages lie at offsets inside the file's pages), with
    // a zero tail
    const uint32_t base = 0x00010000u, text = 64u, data = 32u;
    WlPlatformFile *f = pattern_file("sd:/image.xbe", 1u + text + data + 1u, 23);
    ASSERT(f != NULL);
    static WlXbe x;
    memset(&x, 0, sizeof x);
    x.base = base;
    x.headers_size = 0x800u;
    x.image_size = (2u + text + data + 3u) * PAGE;
    x.section_count = 2;
    snprintf(x.sections[0].name, sizeof x.sections[0].name, ".text");
    x.sections[0].flags = WL_XBE_SEC_EXECUTABLE;
    x.sections[0].va = base + PAGE;
    x.sections[0].vsize = x.sections[0].raw_size = text * PAGE;
    x.sections[0].raw_offset = PAGE;
    snprintf(x.sections[1].name, sizeof x.sections[1].name, ".data");
    x.sections[1].flags = WL_XBE_SEC_WRITABLE;
    x.sections[1].va = base + (1u + text) * PAGE + 0x800u;
    x.sections[1].raw_size = data * PAGE;
    x.sections[1].vsize = (data + 2u) * PAGE;
    x.sections[1].raw_offset = (1u + text) * PAGE;
    WlXbMemStats a = stats();
    ASSERT_EQ(WL_OK, wl_xbe_load_backed(&x, xbe_read, f, f));
    WlXbMemStats b = stats();
    // every whole page of the sections' bytes: .text's 64, .data's 31 (its first and last are shared)
    ASSERT_EQ(text + data - 1u, b.file_copies - a.file_copies);
    const uint32_t d0 = x.sections[1].va + 0x800u;
    const uint64_t o0 = x.sections[1].raw_offset + 0x800u;
    // the pool read through twice: each page comes back from the file and goes with nothing written
    for (uint32_t pass = 0; pass < 2u; pass++) {
        for (uint32_t i = 0; i < text; i++) {
            ASSERT(page_is_file(x.sections[0].va + i * PAGE, f, PAGE + (uint64_t)i * PAGE));
        }
        for (uint32_t i = 0; i + 1u < data; i++) {
            ASSERT(page_is_file(d0 + i * PAGE, f, o0 + (uint64_t)i * PAGE));
        }
    }
    WlXbMemStats c = stats();
    ASSERT_EQ(0u, c.swap_outs - b.swap_outs);
    ASSERT_EQ(0u, c.swap_ins - b.swap_ins);
    ASSERT((c.file_ins + c.file_ahead) - (b.file_ins + b.file_ahead) >= text + data - 1u - FRAMES);
    ASSERT(c.file_evictions > b.file_evictions);
    ASSERT_EQ(0u, wl_xb_rd32(x.sections[1].va + (data + 1u) * PAGE)); // the zero tail
    // a store (a title patch, a thunk): that page is no longer the file's, and keeps its bytes
    wl_xb_wr32(x.sections[0].va + 7u * PAGE + 12u, 0xC0DEu);
    wl_xb_wr32(d0 + 3u * PAGE + 4u, 0xDA7Au);
    for (uint32_t pass = 0; pass < 2u; pass++) {
        for (uint32_t i = 0; i < text; i++) {
            ASSERT_EQ(i == 7u, !page_is_file(x.sections[0].va + i * PAGE, f, PAGE + (uint64_t)i * PAGE));
        }
        for (uint32_t i = 0; i + 1u < data; i++) {
            ASSERT_EQ(i == 3u, !page_is_file(d0 + i * PAGE, f, o0 + (uint64_t)i * PAGE));
        }
    }
    ASSERT_EQ(0xC0DEu, wl_xb_rd32(x.sections[0].va + 7u * PAGE + 12u));
    ASSERT_EQ(0xDA7Au, wl_xb_rd32(d0 + 3u * PAGE + 4u));
    ASSERT_EQ(WL_OK, wl_xb_va_release(base, NULL));
    ASSERT_EQ(WL_OK, wl_xb_file_forget(f, 0, UINT64_MAX));
    wl_platform_fs_close(f);
    wl_platform_fs_remove("sd:/image.xbe");
    PASS();
}
#endif

TEST across_pages_and_big_copies(void) {
    up();
    const uint32_t n = 2u * FRAMES; // each buffer twice the pool
    uint32_t a = alloc(n), b = alloc(n);
    ASSERT(a != 0 && b != 0);
    fill(a, n, 8);
    for (uint32_t i = 1; i < n; i += 7u) {
        wl_xb_wr64(a + i * PAGE - 4u, 0x0102030405060708ull ^ i); // across two pages
    }
    // the host's own memcpy between two guest buffers, each larger than the frames
    memcpy(wl_xb_ptr(b), wl_xb_ptr(a), n * PAGE);
    for (uint32_t i = 1; i < n; i += 7u) {
        ASSERT_EQ(0x0102030405060708ull ^ i, wl_xb_rd64(b + i * PAGE - 4u));
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t off = (i % 7u == 1u) ? 1024u : 0u; // (the words the 64-bit stores did not cover)
        ASSERT_EQ(word(8, i, off), wl_xb_rd32(b + i * PAGE + off));
    }
    ASSERT(memcmp(wl_xb_ptr(a), wl_xb_ptr(b), n * PAGE) == 0);
    ASSERT_EQ(WL_OK, wl_xb_va_release(a, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(b, NULL));
    PASS();
}

// A file written straight from guest memory (the GPU capture's blocks), its pages swapped out: the
// bytes go through a bounce buffer, as the OS's write of a page without a frame fails instead of
// faulting it in.
TEST files_written_from_paged_out_memory(void) {
    up();
    const uint32_t n = 2u * FRAMES;
    uint32_t a = alloc(n);
    ASSERT(a != 0);
    fill(a, n, 9);
    ASSERT(!wl_xb_mem_resident(a)); // the first pages went to the swap file for the last ones
    WlPlatformFile *f = NULL;
    ASSERT_EQ(WL_OK, wl_platform_fs_open("sd:/capture.bin", WL_FILE_WRITE_NEW, &f));
    ASSERT_EQ(WL_OK, wl_xb_file_write(f, wl_xb_ptr(a), n * PAGE));
    uint32_t host_word = 0x5A5AA5A5u;
    ASSERT_EQ(WL_OK, wl_xb_file_write(f, &host_word, 4)); // host memory as it is
    wl_platform_fs_close(f);
    char path[300];
    snprintf(path, sizeof path, "%s/capture.bin", g_dir);
    FILE *h = fopen(path, "rb");
    ASSERT(h != NULL);
    uint8_t buf[PAGE];
    bool same = true;
    for (uint32_t i = 0; i < n && same; i++) {
        same = fread(buf, 1, PAGE, h) == PAGE;
        for (uint32_t off = 0; same && off < PAGE; off += 1024u) {
            same = wl_rd_le32(buf + off) == word(9, i, off);
        }
    }
    uint32_t tail = 0;
    same = same && fread(&tail, 1, 4, h) == 4 && tail == host_word;
    fclose(h);
    unlink(path);
    ASSERT(same);
    ASSERT_EQ(WL_OK, wl_xb_va_release(a, NULL));
    PASS();
}

// A thread's read back of a page gives the guest lock up while the card works (a real Wii's card
// held every thread, the vertical blank and the audio off for seconds while a10's opening cutscene
// paged its map in): here another host thread holds the card for 150 ms while the boot thread
// touches a page that went back to its file. A second guest thread runs meanwhile and touches the
// same page: it waits for that read rather than reading it again or taking its frame.
static volatile uint32_t g_card_state, g_go, g_seen_card, g_toucher_ok, g_toucher_done;
static uint32_t g_touch_va, g_touch_want;
static _Alignas(32) uint8_t g_card_stack[64 * 1024];

static void *card_holder(void *arg) {
    (void)arg;
    wl_xb_card_lock();
    g_card_state = 1;
    wl_platform_thread_sleep_ms(150);
    g_card_state = 2;
    wl_xb_card_unlock();
    return NULL;
}

static void toucher(WlXbThread *self, void *user) {
    (void)user;
    while (g_go == 0) {
        (void)wl_xb_wait(self, 1);
    }
    g_seen_card = g_card_state; // 1: it ran while the boot thread waited for the card
    g_toucher_ok = wl_xb_rd32(g_touch_va) == g_touch_want ? 1u : 0u;
    g_toucher_done = 1;
}

TEST read_back_gives_the_lock_up(void) {
    up();
    WlXbThread *boot = NULL;
    WlXbThreadConfig tc;
    wl_xb_thread_config_default(&tc);
    ASSERT_EQ(WL_OK, wl_xb_threads_init(&tc, &boot));
    ASSERT_EQ(WL_OK, wl_xb_thread_setup_guest(boot, 0x10000u, 0, 0, 0));
    const uint32_t n = 2u * FRAMES;
    g_noise = true; // (a read of the card, with a page cache too)
    WlPlatformFile *f = pattern_file("sd:/transit.bin", n, 33);
    g_noise = false;
    ASSERT(f != NULL);
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    file_read(va, f, 0, n);
    ASSERT(check(va, n, 33)); // the first pages went back to the file for the last ones
    ASSERT(!wl_xb_mem_resident(va));
    WlXbThread *t = NULL;
    ASSERT_EQ(WL_OK, wl_xb_thread_create_host("toucher", toucher, NULL, 0x4000u,
                                              WL_XB_PRIORITY_NORMAL, &t));
    g_touch_va = va;
    g_touch_want = word(33, 0, 0);
    WlPlatformThread holder;
    ASSERT_EQ(WL_OK, wl_platform_thread_create(&holder, card_holder, NULL, g_card_stack,
                                               sizeof g_card_stack, WL_THREAD_PRIO_MAIN));
    while (g_card_state == 0) {
        wl_platform_thread_sleep_ms(1);
    }
    WlXbMemStats a = stats();
    g_go = 1;
    uint32_t got =
        wl_xb_rd32(va); // read back from the file: the lock given up while the card is held
    WlXbMemStats b = stats();
    ASSERT_EQ_FMT(g_touch_want, got, "%08x");
    ASSERT_EQ_FMT(2u, g_card_state, "%u"); // the read waited for the card
    uint64_t t0 = wl_platform_time_us();
    while (g_toucher_done == 0 && wl_platform_time_us() - t0 < 3000000u) {
        (void)wl_xb_wait(boot, 1);
    }
    ASSERT_EQ_FMT(1u, (unsigned)g_toucher_done, "%u");
    ASSERT_EQ_FMT(1u, (unsigned)g_seen_card, "%u"); // the other thread ran meanwhile
    ASSERT_EQ_FMT(1u, (unsigned)g_toucher_ok, "%u");
    ASSERT_EQ_FMT(1u, b.file_ins - a.file_ins, "%u");           // read once
    ASSERT_EQ_FMT(1u, b.transit_waits - a.transit_waits, "%u"); // the other thread waited for it
    ASSERT(b.io_unlocked > a.io_unlocked);
    ASSERT_EQ(b.io_held_us, a.io_held_us);
    ASSERT(check(va, n, 33));
    (void)wl_platform_thread_join(holder, NULL);
    wl_platform_fs_close(f);
    wl_platform_fs_remove("sd:/transit.bin");
    PASS();
}

// A fault inside a device's emulation (the NV2A walks a vertex or texture buffer) reads its page and the
// file copies after it in one read; with the device's model gated meanwhile (wl_xb_mem_set_device_gate:
// the GPU's adapter) it gives the guest lock up for the card as a thread's own touch does, the pages read
// ahead in transit with it: a second guest thread that touches one of those waits for that read rather
// than reading it again. With the gate off ("devfaultlock") the lock is kept, counted as the device's.
static uint32_t g_gate_begins, g_gate_ends, g_gate_given;
static volatile uint32_t g_go2;

static bool gate_begin(void) {
    g_gate_begins++;
    return true;
}

static void gate_end(bool given_up) {
    g_gate_ends++;
    g_gate_given += given_up ? 1u : 0u;
}

static void toucher2(WlXbThread *self, void *user) {
    (void)user;
    while (g_go2 == 0) {
        (void)wl_xb_wait(self, 1);
    }
    g_seen_card = g_card_state;
    g_toucher_ok = wl_xb_rd32(g_touch_va) == g_touch_want ? 1u : 0u;
    g_toucher_done = 1;
}

TEST device_faults_give_the_lock_up(void) {
    up(); // (after read_back_gives_the_lock_up: the boot thread is a guest thread holding the lock)
    const uint32_t n = 2u * FRAMES;
    g_noise = true;
    WlPlatformFile *f = pattern_file("sd:/device.bin", n, 35);
    g_noise = false;
    ASSERT(f != NULL);
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    file_read(va, f, 0, n);
    ASSERT(check(va, n, 35));
    ASSERT(!wl_xb_mem_resident(va) && !wl_xb_mem_resident(va + PAGE));
    wl_xb_mem_set_device_gate(gate_begin, gate_end);
    g_card_state = 0;
    g_seen_card = 0;
    g_toucher_ok = 0;
    g_toucher_done = 0;
    g_touch_va = va + PAGE; // (a page read ahead with the first)
    g_touch_want = word(35, 1, 0);
    WlXbThread *t = NULL;
    ASSERT_EQ(WL_OK, wl_xb_thread_create_host("toucher2", toucher2, NULL, 0x4000u, WL_XB_PRIORITY_NORMAL, &t));
    WlPlatformThread holder;
    ASSERT_EQ(WL_OK, wl_platform_thread_create(&holder, card_holder, NULL, g_card_stack, sizeof g_card_stack,
                                               WL_THREAD_PRIO_MAIN));
    while (g_card_state == 0) {
        wl_platform_thread_sleep_ms(1);
    }
    WlXbMemStats a = stats();
    g_go2 = 1;
    g_xb_mmio_depth++; // inside a device's emulation
    uint32_t got = wl_xb_rd32(va);
    g_xb_mmio_depth--;
    WlXbMemStats b = stats();
    ASSERT_EQ_FMT(word(35, 0, 0), got, "%08x");
    ASSERT_EQ_FMT(2u, g_card_state, "%u");
    uint64_t t0 = wl_platform_time_us();
    while (g_toucher_done == 0 && wl_platform_time_us() - t0 < 3000000u) {
        (void)wl_xb_wait(wl_xb_current(), 1);
    }
    ASSERT_EQ_FMT(1u, (unsigned)g_toucher_done, "%u");
    ASSERT_EQ_FMT(1u, (unsigned)g_seen_card, "%u"); // the other thread ran meanwhile
    ASSERT_EQ_FMT(1u, (unsigned)g_toucher_ok, "%u");
    ASSERT_EQ_FMT(1u, b.file_ins - a.file_ins, "%u"); // one read
    ASSERT(b.file_ahead > a.file_ahead);              // with the pages after it
    ASSERT_EQ_FMT(1u, b.transit_waits - a.transit_waits, "%u");
    ASSERT_EQ_FMT(1u, b.io_device_given_up - a.io_device_given_up, "%u");
    ASSERT_EQ_FMT(1u, g_gate_begins, "%u");
    ASSERT_EQ_FMT(1u, g_gate_ends, "%u");
    ASSERT_EQ_FMT(1u, g_gate_given, "%u");
    ASSERT_EQ(b.io_held_us, a.io_held_us);
    ASSERT_EQ(0u, g_xb_mmio_depth);
    (void)wl_platform_thread_join(holder, NULL);
    ASSERT(check(va, n, 35)); // (the first pages went back for the last ones again)
    // the switch off: the lock kept, the gate not asked, counted as the device's
    ASSERT(!wl_xb_mem_resident(va));
    wl_xb_mem_set_device_gate_off(true);
    WlXbMemStats c = stats();
    g_xb_mmio_depth++;
    got = wl_xb_rd32(va);
    g_xb_mmio_depth--;
    WlXbMemStats d = stats();
    wl_xb_mem_set_device_gate_off(false);
    ASSERT_EQ_FMT(word(35, 0, 0), got, "%08x");
    ASSERT_EQ_FMT(1u, g_gate_begins, "%u");
    ASSERT_EQ(c.io_unlocked, d.io_unlocked);
    ASSERT_EQ_FMT(1u, d.io_held_why_n[WL_XB_HELD_DEVICE] - c.io_held_why_n[WL_XB_HELD_DEVICE], "%u");
    wl_xb_mem_set_device_gate(NULL, NULL);
    ASSERT(check(va, n, 35));
    wl_platform_fs_close(f);
    wl_platform_fs_remove("sd:/device.bin");
    PASS();
}

// A kernel call's own access to a page without its frame reads it back with the guest lock kept (its
// C code expects the lock throughout), counted as the kernel's. The call's touch of its bytes first
// (wl_xb_pg_kernel_touch, at a point where its state lets the lock go) gives the lock up while the
// card works, as a thread's own touch does; a read's touch of bytes it fills drops the copies of the
// pages it covers whole rather than reading them. Outside a kernel call, or with "kernfaultlock":
// nothing.
TEST kernel_touches_give_the_lock_up(void) {
    up(); // (after read_back_gives_the_lock_up: the boot thread is a guest thread holding the lock)
    const uint32_t n = 2u * FRAMES;
    g_noise = true; // (no page cache: the card's)
    WlPlatformFile *f = pattern_file("sd:/kernel.bin", n, 37);
    g_noise = false;
    ASSERT(f != NULL);
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    file_read(va, f, 0, n);
    for (uint32_t i = 0; i < 52u; i++) {
        ASSERT(!wl_xb_mem_resident(va + i * PAGE)); // (the last FRAMES pages have the frames)
    }
    WlXbThread *self = wl_xb_current();
    ASSERT(self != NULL);
    // outside a kernel call: nothing (the thread's own touch is the fault's)
    ASSERT_EQ_FMT(0u, wl_xb_pg_kernel_touch(va + 20u * PAGE, PAGE, false), "%u");
    self->kernel_depth++;
    WlXbMemStats a = stats();
    uint32_t got = wl_xb_rd32(va); // the call's own access: the lock kept
    WlXbMemStats b = stats();
    ASSERT_EQ_FMT(word(37, 0, 0), got, "%08x");
    ASSERT_EQ_FMT(1u, b.io_held_why_n[WL_XB_HELD_KERNEL] - a.io_held_why_n[WL_XB_HELD_KERNEL], "%u");
    ASSERT_EQ(a.io_unlocked, b.io_unlocked);
    // its touch of a read's bytes (page 20 partly, 21 whole, 22 partly): the lock given up for page 20
    // (the pages after it read ahead with it)
    WlXbMemStats c = stats();
    uint32_t brought = wl_xb_pg_kernel_touch(va + 20u * PAGE + 100u, 2u * PAGE, true);
    WlXbMemStats d = stats();
    ASSERT(brought >= 1u);
    ASSERT(wl_xb_mem_resident(va + 20u * PAGE) && wl_xb_mem_resident(va + 22u * PAGE));
    ASSERT_EQ(c.io_held_why_n[WL_XB_HELD_KERNEL], d.io_held_why_n[WL_XB_HELD_KERNEL]);
    // (its give-up's own look at the IRQL may fault on the KPCR's page: that one is counted as nested)
    ASSERT(d.io_unlocked > c.io_unlocked);
    ASSERT_EQ_FMT(word(37, 20, 0), wl_xb_rd32(va + 20u * PAGE), "%08x");
    ASSERT_EQ_FMT(word(37, 22, 1024u), wl_xb_rd32(va + 22u * PAGE + 1024u), "%08x");
    // a page the read fills whole: its copy dropped, not read (zero until the call's copy)
    WlXbMemStats e = stats();
    ASSERT_EQ_FMT(0u, wl_xb_pg_kernel_touch(va + 40u * PAGE, PAGE, true), "%u");
    ASSERT_EQ_FMT(0u, wl_xb_rd32(va + 40u * PAGE + 1024u), "%08x");
    WlXbMemStats g = stats();
    ASSERT_EQ(e.file_ins, g.file_ins);
    ASSERT_EQ(e.io_unlocked, g.io_unlocked);
    // the switch: nothing, the call's access as before
    wl_xb_mem_set_kernel_touch_off(true);
    ASSERT_EQ_FMT(0u, wl_xb_pg_kernel_touch(va + 50u * PAGE + 100u, 8u, false), "%u");
    wl_xb_mem_set_kernel_touch_off(false);
    ASSERT(!wl_xb_mem_resident(va + 50u * PAGE));
    self->kernel_depth--;
    char text[256];
    ASSERT(wl_xb_pg_kernel_held(text, sizeof text) != 0);
    ASSERT(strstr(text, "pages brought in by kernel calls") != NULL);
    ASSERT(wl_xb_pg_evictions_text(text, sizeof text) != 0 && strstr(text, "clock ") == text);
    wl_platform_fs_close(f);
    wl_platform_fs_remove("sd:/kernel.bin");
    PASS();
}

#else // no swap file

static sigjmp_buf g_crash_jmp;
static WlXbCrash g_crash;

static void crash_stop(const WlXbCrash *c) {
    g_crash = *c;
    siglongjmp(g_crash_jmp, 1);
}

TEST changed_pages_need_a_swap_file(void) {
    up();
    const uint32_t n = 2u * FRAMES;
    uint32_t va = alloc(n);
    ASSERT(va != 0);
    wl_xb_crash_set_stop(crash_stop);
    memset(&g_crash, 0, sizeof g_crash);
    volatile uint32_t reached = 0;
    if (sigsetjmp(g_crash_jmp, 1) == 0) {
        for (uint32_t i = 0; i < n; i++) {
            wl_xb_wr32(va + i * PAGE, i + 1u);
            reached = i + 1u;
        }
        FAILm("every page got a frame");
    }
    ASSERT(reached >= FRAMES - 4u && reached <= FRAMES);
    ASSERT(g_crash.reason != NULL && strstr(g_crash.reason, "no frame left") != NULL);
    wl_xb_crash_set_stop(NULL);
    PASS();
}

#endif

// ---- The integrity check (paging.c) --------------------------------------------------------------
#if !defined(WL_XBRT_PAGING_NO_SWAP)

static uint32_t check_bad(const WlXbMemStats *st) {
    uint32_t n = 0;
    for (uint32_t k = 0; k < WL_XB_CHECK_KINDS; k++) {
        n += st->check_bad[k];
    }
    return n;
}

// The bad pages the tests before found (none; the injections below add theirs)
static uint32_t g_bad_before;

// Every way a page came back in the tests before was compared with its bytes as it went: zero fills,
// the swap file (or the page cache), files and pages read ahead; none differed.
TEST every_page_came_back_right(void) {
    up();
    WlXbMemStats st = stats();
    wl_xb_pg_check_report();
    ASSERT(st.check_hashed > 0);
    ASSERT(st.check_compared[WL_XB_CHECK_ZERO] > 0);
#if defined(WL_XBRT_PAGING_CACHE)
    ASSERT(st.check_compared[WL_XB_CHECK_CACHE] > 0);
#else
    ASSERT(st.check_compared[WL_XB_CHECK_SWAP] > 0);
#endif
    ASSERT(st.check_compared[WL_XB_CHECK_FILE] > 0);
    ASSERT(st.check_compared[WL_XB_CHECK_AHEAD] > 0);
    ASSERT(st.check_compared[WL_XB_CHECK_WRITTEN] > 0);
    ASSERT_EQ_FMT(0u, check_bad(&st), "%u");
    g_bad_before = check_bad(&st);
    PASS();
}

// Several guest threads write and check their own pages (each write a new generation of the page's
// words) over three times the pool, while a device's model reads a file's pages (its faults give the
// lock up, the model gated as the GPU's adapter gates it) and another host thread keeps taking the card
// (so that each transfer made without the guest lock lasts, and the others run meanwhile): no thread
// ever reads a word it did not write last, and the check finds no page back wrong.
#define STRESS_THREADS 4u
typedef struct {
    uint32_t va, pages, seed, iters;
    volatile uint32_t done, wrong;
} StressWorker;
static volatile uint32_t g_stress_stop, g_stress_card_runs;
static uint32_t g_stress_dev_va, g_stress_dev_pages;
static volatile uint32_t g_stress_dev_done, g_stress_dev_wrong, g_stress_dev_reads;
static uint32_t g_stress_depth; // the device's emulation depth while its model is gated (nv2a_adapter.c's way)
static uint32_t g_stress_gates;

#define STRESS_ZERO 0x80000000u // a generation that cleared its page (all zero)

static uint32_t stress_word(uint32_t seed, uint32_t page, uint32_t gen, uint32_t off) {
    return gen == 0 || (gen & STRESS_ZERO) != 0 ? 0u : word(seed + gen * 7919u, page, off) | 1u;
}

static void stress_worker(WlXbThread *self, void *user) {
    StressWorker *w = user;
    uint32_t *gen = calloc(w->pages, sizeof *gen); // the generation each page has (host memory)
    uint32_t x = w->seed * 2654435761u + 1u;
    for (uint32_t it = 0; gen != NULL && it < w->iters; it++) {
        x = x * 1664525u + 1013904223u;
        uint32_t i = (x >> 8) % w->pages, va = w->va + i * PAGE;
        for (uint32_t off = 0; off < PAGE; off += 512u) {
            if (wl_xb_rd32(va + off) != stress_word(w->seed, i, gen[i], off)) {
                w->wrong++;
            }
        }
        // the next generation (never one the page had), or one in 16 times the page cleared (a heap's
        // freed block: it goes as a zero page)
        gen[i] = ((gen[i] & ~STRESS_ZERO) + 1u) | ((x & 0xF0000u) == 0 ? STRESS_ZERO : 0u);
        for (uint32_t off = 0; off < PAGE; off += 512u) {
            wl_xb_wr32(va + off, stress_word(w->seed, i, gen[i], off));
        }
        if ((it & 7u) == 7u) {
            (void)wl_xb_wait(self, 1); // (the others' turn)
        }
    }
    for (uint32_t i = 0; gen != NULL && i < w->pages; i++) {
        for (uint32_t off = 0; off < PAGE; off += 512u) {
            if (wl_xb_rd32(w->va + i * PAGE + off) != stress_word(w->seed, i, gen[i], off)) {
                w->wrong++;
            }
        }
    }
    free(gen);
    w->done = 1;
}

static bool stress_gate_begin(void) {
    g_stress_gates++;
    g_stress_depth = g_xb_mmio_depth;
    g_xb_mmio_depth = 0; // (the others' faults may give the lock up meanwhile)
    return true;
}

static void stress_gate_end(bool given_up) {
    (void)given_up;
    g_xb_mmio_depth = g_stress_depth;
}

static void stress_device(WlXbThread *self, void *user) {
    (void)user;
    uint32_t x = 12345u;
    while (g_stress_stop == 0) {
        x = x * 1664525u + 1013904223u;
        uint32_t i = (x >> 8) % g_stress_dev_pages;
        g_xb_mmio_depth++; // inside the device's emulation: the GPU model walks a texture
        for (uint32_t k = 0; k < 4u && i + k < g_stress_dev_pages; k++) {
            uint32_t got = wl_xb_rd32(g_stress_dev_va + (i + k) * PAGE + 1024u);
            if (got != word(52, i + k, 1024u)) {
                g_stress_dev_wrong++;
            }
            g_stress_dev_reads++;
        }
        g_xb_mmio_depth--;
        (void)wl_xb_wait(self, 1);
    }
    g_stress_dev_done = 1;
}

static _Alignas(32) uint8_t g_stress_card_stack[64 * 1024];

static void *stress_card(void *arg) {
    (void)arg;
    while (g_stress_stop == 0) {
        wl_xb_card_lock(); // (a transfer without the guest lock waits for it: the others run meanwhile)
        wl_platform_thread_sleep_ms(1);
        wl_xb_card_unlock();
        g_stress_card_runs++;
        wl_platform_thread_sleep_ms(1);
    }
    return NULL;
}

TEST pages_stay_right_under_threads(void) {
    up(); // (after read_back_gives_the_lock_up: the boot thread is a guest thread holding the lock)
    const uint32_t per = (3u * FRAMES) / STRESS_THREADS;
    g_noise = true; // (pages that pack poorly: the card's, with a page cache too)
    g_stress_dev_pages = FRAMES;
    WlPlatformFile *f = pattern_file("sd:/stress.bin", g_stress_dev_pages, 52);
    g_noise = false;
    ASSERT(f != NULL);
    g_stress_dev_va = alloc(g_stress_dev_pages);
    ASSERT(g_stress_dev_va != 0);
    file_read(g_stress_dev_va, f, 0, g_stress_dev_pages);
    static StressWorker w[STRESS_THREADS];
    for (uint32_t t = 0; t < STRESS_THREADS; t++) {
        w[t] = (StressWorker){.va = alloc(per), .pages = per, .seed = 60u + t, .iters = 1500u};
        ASSERT(w[t].va != 0);
    }
    WlXbMemStats a = stats();
    wl_xb_mem_set_device_gate(stress_gate_begin, stress_gate_end);
    g_stress_stop = 0;
    WlPlatformThread card;
    ASSERT_EQ(WL_OK, wl_platform_thread_create(&card, stress_card, NULL, g_stress_card_stack,
                                               sizeof g_stress_card_stack, WL_THREAD_PRIO_MAIN));
    for (uint32_t t = 0; t < STRESS_THREADS; t++) {
        WlXbThread *th = NULL;
        ASSERT_EQ(WL_OK, wl_xb_thread_create_host("stress", stress_worker, &w[t], 0x4000u, WL_XB_PRIORITY_NORMAL, &th));
    }
    WlXbThread *dev = NULL;
    ASSERT_EQ(WL_OK, wl_xb_thread_create_host("stress-dev", stress_device, NULL, 0x4000u, WL_XB_PRIORITY_NORMAL, &dev));
    uint64_t t0 = wl_platform_time_us();
    for (;;) {
        uint32_t done = 0;
        for (uint32_t t = 0; t < STRESS_THREADS; t++) {
            done += w[t].done;
        }
        if (done == STRESS_THREADS || wl_platform_time_us() - t0 > 60000000u) {
            break;
        }
        (void)wl_xb_wait(wl_xb_current(), 5);
    }
    g_stress_stop = 1;
    while (g_stress_dev_done == 0 && wl_platform_time_us() - t0 < 70000000u) {
        (void)wl_xb_wait(wl_xb_current(), 5);
    }
    (void)wl_platform_thread_join(card, NULL);
    wl_xb_mem_set_device_gate(NULL, NULL);
    WlXbMemStats b = stats();
    wl_xb_pg_check_report();
    for (uint32_t t = 0; t < STRESS_THREADS; t++) {
        ASSERT_EQ_FMT(1u, (unsigned)w[t].done, "%u");
        ASSERT_EQ_FMT(0u, (unsigned)w[t].wrong, "%u");
        ASSERT_EQ(WL_OK, wl_xb_va_release(w[t].va, NULL));
    }
    ASSERT_EQ_FMT(1u, (unsigned)g_stress_dev_done, "%u");
    ASSERT_EQ_FMT(0u, (unsigned)g_stress_dev_wrong, "%u");
    ASSERT(g_stress_dev_reads > 0);
    ASSERT(g_stress_card_runs > 0);
    ASSERT(b.io_unlocked > a.io_unlocked);           // transfers made without the guest lock
    ASSERT(b.transit_waits >= a.transit_waits);
    ASSERT(b.check_compared[WL_XB_CHECK_FILE] + b.check_compared[WL_XB_CHECK_AHEAD] >
           a.check_compared[WL_XB_CHECK_FILE] + a.check_compared[WL_XB_CHECK_AHEAD]);
    ASSERT(b.check_hashed - a.check_hashed > 3u * FRAMES);
    ASSERT_EQ_FMT(g_bad_before, check_bad(&b), "%u");
    fprintf(stderr, "stress: %u pages hashed, %u unlocked transfers, %u waits, %u gates, %u device reads\n",
            (unsigned)(b.check_hashed - a.check_hashed), (unsigned)(b.io_unlocked - a.io_unlocked),
            (unsigned)(b.transit_waits - a.transit_waits), (unsigned)g_stress_gates, (unsigned)g_stress_dev_reads);
    ASSERT_EQ(WL_OK, wl_xb_va_release(g_stress_dev_va, NULL));
    wl_platform_fs_close(f);
    wl_platform_fs_remove("sd:/stress.bin");
    PASS();
}

// The check sees what it is for: a store the C bits missed (made here through the runtime's own view
// of the page, which no fault sees: the page stays clean) is lost when the page goes clean and comes
// back from its copy, and the check says so, for a page whose copy is its file, a swap slot, and a page
// with no copy (it comes back zero). (Without the page cache: a clean page's entry there is packed from
// its frame as it goes, the unseen store with it.)
#if !defined(WL_XBRT_PAGING_CACHE)
static uint32_t phys_of_va(uint32_t va) {
    return g_xb_va2phys[va >> WL_XB_PAGE_SHIFT] - 1u;
}

static void store_unseen(uint32_t va, uint32_t value) {
    uint32_t p = phys_of_va(va);
    uint8_t *frame = wl_xb_mmu_frame_ptr(p, g_xb_pg_frame[p]);
    wl_wr_le32(frame + (va & (PAGE - 1u)), value);
}

TEST lost_stores_are_caught(void) {
    up();
    const uint32_t n = 3u * FRAMES;
    // a file copy
    WlPlatformFile *f = pattern_file("sd:/lost.bin", 1, 70);
    ASSERT(f != NULL);
    uint32_t fva = alloc(1);
    ASSERT(fva != 0);
    file_read(fva, f, 0, 1);
    // a page of the swap file, read back clean
    uint32_t sva = alloc(1);
    ASSERT(sva != 0);
    wl_xb_wr32(sva, 0x51A70001u);
    // a zero page touched by a read (clean, no copy)
    uint32_t zva = alloc(1);
    ASSERT(zva != 0);
    uint32_t big = alloc(n);
    ASSERT(big != 0);
    fill(big, n, 71); // (the swap page goes out)
    ASSERT_EQ_FMT(word(70, 0, 0), wl_xb_rd32(fva), "%08x");
    ASSERT_EQ_FMT(0x51A70001u, wl_xb_rd32(sva), "%08x"); // back, clean
    ASSERT_EQ(0u, wl_xb_rd32(zva));
    WlXbMemStats a = stats();
    store_unseen(fva + 8u, 0xBADF11E0u);
    store_unseen(sva + 8u, 0xBAD5A400u);
    store_unseen(zva + 8u, 0xBAD2E400u);
    ASSERT(check(big, n, 71)); // (all three go clean)
    ASSERT(!wl_xb_mem_resident(fva) && !wl_xb_mem_resident(sva) && !wl_xb_mem_resident(zva));
    ASSERT_EQ_FMT(0u, wl_xb_rd32(fva + 8u), "%08x"); // the stores are lost: the copies' bytes
    ASSERT_EQ_FMT(0u, wl_xb_rd32(sva + 8u), "%08x");
    ASSERT_EQ_FMT(0u, wl_xb_rd32(zva + 8u), "%08x");
    WlXbMemStats b = stats();
    wl_xb_pg_check_report(); // (the three BAD lines)
    ASSERT_EQ_FMT(1u, b.check_bad[WL_XB_CHECK_FILE] - a.check_bad[WL_XB_CHECK_FILE], "%u");
    ASSERT_EQ_FMT(1u, b.check_bad[WL_XB_CHECK_SWAP] - a.check_bad[WL_XB_CHECK_SWAP], "%u");
    ASSERT_EQ_FMT(1u, b.check_bad[WL_XB_CHECK_ZERO] - a.check_bad[WL_XB_CHECK_ZERO], "%u");
    ASSERT_EQ_FMT(3u, check_bad(&b) - check_bad(&a), "%u");
    ASSERT_EQ(WL_OK, wl_xb_va_release(big, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(fva, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(sva, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(zva, NULL));
    wl_platform_fs_close(f);
    wl_platform_fs_remove("sd:/lost.bin");
    PASS();
}

// A swap slot written over behind the pager's back (another writer of the swap file, a slot handed out
// twice): the page comes back with the slot's bytes, and the check says so.
TEST overwritten_slots_are_caught(void) {
    up();
    const uint32_t n = 3u * FRAMES;
    uint32_t va = alloc(1);
    ASSERT(va != 0);
    wl_xb_wr32(va, 0x0510A000u);
    uint32_t big = alloc(n);
    ASSERT(big != 0);
    fill(big, n, 72); // (the page goes to the swap file)
    uint32_t p = phys_of_va(va);
    ASSERT(!wl_xb_mem_resident(va));
    uint32_t slot = g_xb_pg_slot[p];
    ASSERT(slot != 0 && (slot & 0x8000u) == 0);
    WlPlatformFile *sw = NULL;
    ASSERT_EQ(WL_OK, wl_platform_fs_open("sd:/pagefile.sys", WL_FILE_READ_WRITE, &sw));
    uint8_t junk[16];
    memset(junk, 0xA5, sizeof junk);
    ASSERT_EQ(WL_OK, wl_platform_fs_write_at(sw, (uint64_t)(slot - 1u) * PAGE + 64u, junk, sizeof junk));
    wl_platform_fs_close(sw);
    WlXbMemStats a = stats();
    ASSERT_EQ_FMT(0xA5A5A5A5u, wl_xb_rd32(va + 64u), "%08x");
    WlXbMemStats b = stats();
    wl_xb_pg_check_report();
    ASSERT_EQ_FMT(1u, b.check_bad[WL_XB_CHECK_SWAP] - a.check_bad[WL_XB_CHECK_SWAP], "%u");
    ASSERT_EQ(WL_OK, wl_xb_va_release(big, NULL));
    ASSERT_EQ(WL_OK, wl_xb_va_release(va, NULL));
    PASS();
}
#endif
#endif

SUITE(paging) {
    RUN_TEST(paging_is_on);
    RUN_TEST(zero_pages_go_for_nothing);
    RUN_TEST(stores_are_watched);
    RUN_TEST(peeks_never_fault);
    RUN_TEST(watch_survives_the_epoch_wrap);
    RUN_TEST(watch_looks_agree_with_a_model);
    RUN_TEST(watch_kept_answers_agree_with_a_model);
    RUN_TEST(watch_region_bits);
    RUN_TEST(watch_generation_moves);
#if !defined(WL_XBRT_PAGING_NO_SWAP)
    RUN_TEST(changed_pages_swap_out_and_back);
    RUN_TEST(clean_pages_read_back_go_for_nothing);
    RUN_TEST(clean_pages_in_use_outlive_cold_changed_ones);
    RUN_TEST(changed_pages_never_come_back_stale);
#if defined(WL_XBRT_PAGING_CACHE)
    RUN_TEST(packs_wait_for_interrupts_on);
#endif
    RUN_TEST(both_eas_see_one_page);
    RUN_TEST(pinned_pages_keep_their_frames);
    RUN_TEST(relocation_carries_swapped_pages);
    RUN_TEST(freed_pages_come_back_zero);
    RUN_TEST(discarded_pages_cost_nothing);
    RUN_TEST(cleared_pages_go_out_as_zero);
    RUN_TEST(cold_cleared_pages_give_their_frames_back);
    RUN_TEST(file_reads_spare_swap_ins);
    RUN_TEST(file_pages_need_no_swap_out);
    RUN_TEST(file_pages_forget_their_file);
    RUN_TEST(converted_pages_go_first);
    RUN_TEST(changed_converted_pages_go_first);
    RUN_TEST(xbe_sections_stay_file_pages);
    RUN_TEST(across_pages_and_big_copies);
    RUN_TEST(files_written_from_paged_out_memory);
    RUN_TEST(read_back_gives_the_lock_up); // (last: the boot thread becomes a guest thread)
    RUN_TEST(device_faults_give_the_lock_up); // (after it: its guest threads)
    RUN_TEST(kernel_touches_give_the_lock_up);
    RUN_TEST(every_page_came_back_right); // (after all the others: their pages compared)
    RUN_TEST(pages_stay_right_under_threads);
#if !defined(WL_XBRT_PAGING_CACHE)
    RUN_TEST(lost_stores_are_caught); // (last: the faults it makes)
    RUN_TEST(overwritten_slots_are_caught);
#endif
#else
    RUN_TEST(changed_pages_need_a_swap_file);
#endif
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(paging);
    cleanup();
    GREATEST_MAIN_END();
}
