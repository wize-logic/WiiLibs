// SPDX-License-Identifier: MIT
// Guest memory on the Wii (mem_internal.h): the Broadway's MMU translates EAs 0x00000000..
// 0x1FFFFFFF (segment registers 0 and 1; libogc keeps 0x80000000 and up for itself, in BATs)
// through a hashed page table that this file fills on demand. A touch of a guest page that has no
// PTE is a DSI (dsi_wii.c); wl_xb_dsi_fast, in exception context, finds the page's physical page
// (user pages through the core's g_xb_va2phys, the window directly), gives it a frame if it has
// none and needs no I/O (a free frame, or one the paging core's clock takes from a clean page;
// zeroed with dcbz), and inserts the PTE. The page table is only a cache of those tables: a full
// PTE group evicts an entry (tlbie), which faults back in on its next use.
//
// Demand paging (paging.c) runs over this MMU: the hardware keeps each PTE's R (referenced) and C
// (changed) bits, which this file harvests into the core's flags whenever a PTE goes (evicted from
// its group, unmapped) and when the clock asks; the clock clears R (and the TLB entry, so the next
// use sets it again). A clean page's PTE is inserted with C clear, so its first store marks it.
// Where a page sits in the table is remembered per page and EA (its PTE group), so the clock finds
// a page's PTEs without hashing.
//
// Device addresses, pages that are not committed, and touches that need the swap file (a page to
// read back, a batch of changed pages to write before a frame is free) go to wl_xb_dsi_slow in
// normal context, through the trampoline: the PowerPC decoder and the device, the paging core's
// slow path (the faulting thread holds the guest lock: it may wait for the SD card), or the crash
// report.
//
// PTE layout and hashing: PowerPC Operating Environment Architecture (Book III), "Hashed Page
// Tables", 32-bit implementations: PTEG = 8 PTEs of two words; word 0 V|VSID|H|API, word 1
// RPN|R|C|WIMG|PP; primary hash = VSID[5:23] ^ page index, secondary = its complement. R and C:
// "Page History Recording" there, and the 750CL user's manual (hardware R/C updates; a store that
// hits a TLB entry with C clear searches the table to set it).
#include <malloc.h>
#include <ogc/cache.h>
#include <ogc/irq.h>
#include <ogc/lwp.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tuxedo/ppc/exception.h>
#include <tuxedo/thread.h>

#include "wl/platform/profile.h"
#include "xbox/runtime/crash.h"
#include "xbox/runtime/dsi_plan.h"
#include "wl/platform/dabr.h"
#include "wl/platform/fpowner.h"
#include "xbox/runtime/frame_loan.h"
#include "xbox/runtime/mem_internal.h"
#include "xbox/runtime/mmio.h"
#include "xbox/runtime/ppc_decode.h"
#include "xbox/runtime/thread.h"
#include "wl/platform/wii/sdk_wii.h"

#define TAG "xbmmu"
#define VSID_BASE 0x00051000u // segment n's VSID is VSID_BASE + n
#define PTE_R 0x100u
#define PTE_C 0x080u
#define PTE_PP_RW 0x002u
#define PTE_PP_RO 0x003u
#define DSISR_NO_PTE 0x40000000u
#define DSISR_PROTECT 0x08000000u // (BM 5.1.7 Table 5-3 p.193: DSISR[4], a page or block protection violation)
#define DSISR_STORE 0x02000000u
#define XB_MSR_EE 0x8000u

void wl_xb_dsi_entry(void);
uint32_t wl_xb_dsi_fast(uint32_t dar, uint32_t dsisr, uint32_t pc, uint32_t xer);
void wl_xb_dsi_slow(void *frame);
uint32_t wl_xb_dsi_device_fast(void *frame);
void wl_xb_mmu_table_set(uint32_t sdr1, uint32_t sr0, uint32_t sr1); // dsi_wii.c: in real mode
PPCExcptHandlerFn g_xb_prev_dsi; // read by dsi_wii.c
// dsi_plan.h's WL_XB_DSI_OLD and WL_XB_DSI_OLD_FP (read by dsi_wii.c's trampoline too)
uint32_t g_xb_dsi_rules;
// wl_xb_mmu_lock's depth: a DSI on guest RAM while it is held is a crash report (the R and C clears
// under it are byte stores the fault's own PTE updates must not run between)
static volatile uint32_t g_mmu_locked;

typedef struct {
    uint32_t first; // the pool's first real page number
    uint32_t pages;
} Pool;

static volatile uint32_t *g_htab;
static uint32_t g_pteg_mask;
static Pool g_pools[WL_XB_MAX_FRAME_POOLS];
// [ram pages] where the page's user / window PTE was put last (+ 1): its group x 8 + its slot when
// the table has at most 4096 groups (g_slot_hint: the slot is read first), else its group
static uint16_t *g_hint[2];
static bool g_slot_hint;
static size_t g_hint_bytes, g_htab_bytes, g_pool_bytes; // what they hold of the heap (the census)
static uint32_t g_faults, g_pte_evictions, g_evict_rr;
// Whether the MMU records R and C in the table (the 750CL does; an emulator might not): measured
// once at init (mmu_selftest). Without R, "used" is a fault: clearing it drops the page's PTEs.
// Without C, every page that gets a PTE counts as changed.
static bool g_hw_ref = true, g_hw_changed = true;

static inline void tlbie(uint32_t ea) {
    __asm__ volatile("tlbie %0; sync" ::"r"(ea) : "memory");
}

static inline uint32_t vsid_of(uint32_t ea) {
    return VSID_BASE + (ea >> 28);
}

static inline volatile uint32_t *pteg(uint32_t hash) {
    return g_htab + ((hash & g_pteg_mask) << 4);
}

static inline uint32_t pte_w0(uint32_t ea, uint32_t h) {
    uint32_t pidx = (ea >> 12) & 0xFFFFu;
    return 0x80000000u | (vsid_of(ea) << 7) | (h << 6) | (pidx >> 10);
}

static inline uint32_t primary_hash(uint32_t ea) {
    return (vsid_of(ea) & 0x7FFFFu) ^ ((ea >> 12) & 0xFFFFu);
}

// The real page number of frame f (1..frames): the pools in order.
static uint32_t rpn_of(uint32_t f) {
    uint32_t i = f - 1u;
    for (uint32_t k = 0; k < WL_XB_MAX_FRAME_POOLS; k++) {
        if (i < g_pools[k].pages) {
            return g_pools[k].first + i;
        }
        i -= g_pools[k].pages;
    }
    return 0;
}

// The physical page behind `ea` (+1), 0 when the EA is not guest RAM a touch may map.
static uint32_t phys_of(uint32_t ea) {
    if (ea < WL_XB_EA_WINDOW) {
        return g_xb_va2phys[ea >> 12];
    }
    uint32_t off = ea - WL_XB_EA_WINDOW;
    return off < (g_xb_ram_pages << 12) ? (off >> 12) + 1u : 0;
}

// The PTE word 0 slot mapping `ea`, or NULL (both groups searched).
static volatile uint32_t *pte_find(uint32_t ea) {
    uint32_t hash = primary_hash(ea);
    for (uint32_t h = 0; h < 2; h++) {
        volatile uint32_t *g = pteg(h ? ~hash : hash);
        uint32_t w0 = pte_w0(ea, h);
        for (uint32_t i = 0; i < 8; i++) {
            if (g[2 * i] == w0) {
                return &g[2 * i];
            }
        }
    }
    return NULL;
}

// The EA a valid PTE in PTEG `index` maps (for its tlbie when it goes).
static uint32_t pte_ea(uint32_t w0, uint32_t index) {
    uint32_t vsid = (w0 >> 7) & 0xFFFFFFu;
    uint32_t h = (w0 >> 6) & 1u;
    uint32_t low = ((h ? ~index : index) ^ vsid) & 0x3FFu;
    uint32_t pidx = ((w0 & 0x3Fu) << 10) | low;
    return ((vsid - VSID_BASE) << 28) | (pidx << 12);
}

static inline uint32_t pteg_index(volatile uint32_t *w0p) {
    return (uint32_t)(w0p - g_htab) >> 4;
}

// Page `p`'s PTE for its user (a = 0) or window (a = 1) EA, or NULL: a valid entry of the group its
// hint names, in that segment, mapping p's frame. (A page has at most one PTE per EA; the hint is
// set at each insert, so a PTE elsewhere cannot exist, and a stale hint finds nothing.) The slot
// the hint names is read first (a PTE never moves): the group is searched only when it holds
// another page's entry now.
static inline bool pte_is(volatile uint32_t *e, uint32_t vsid, uint32_t rpn) {
    uint32_t w0 = e[0];
    return (w0 & 0x80000000u) != 0 && ((w0 >> 7) & 0xFFFFFFu) == vsid && (e[1] & 0xFFFFF000u) == rpn;
}

static __attribute__((noinline)) volatile uint32_t *pte_search(uint32_t group, uint32_t vsid, uint32_t rpn) {
    volatile uint32_t *g = g_htab + (group << 4);
    for (uint32_t i = 0; i < 8; i++) {
        if (pte_is(&g[2 * i], vsid, rpn)) {
            return &g[2 * i];
        }
    }
    return NULL;
}

static inline volatile uint32_t *pte_of(uint32_t p, uint32_t a) {
    uint32_t h = g_hint[a][p];
    uint32_t f = g_xb_pg_frame[p];
    if (h == 0 || f == 0) {
        return NULL;
    }
    uint32_t rpn = rpn_of(f) << 12;
    uint32_t vsid = VSID_BASE + a;
    if (!g_slot_hint) {
        return pte_search(h - 1u, vsid, rpn);
    }
    volatile uint32_t *e = g_htab + ((h - 1u) << 1);
    return pte_is(e, vsid, rpn) ? e : pte_search((h - 1u) >> 3, vsid, rpn);
}

// A valid PTE's R and C bits as page flags (R only when the hardware records it).
static inline uint8_t bits_flags(uint32_t w1) {
    return (uint8_t)(((w1 & PTE_R) != 0 && g_hw_ref ? WL_XB_PG_REF : 0u) | ((w1 & PTE_C) != 0 ? WL_XB_PG_DIRTY : 0u));
}

// A valid PTE's R and C bits into page `p`'s flags; a C bit is a store seen (the write watch).
static inline void take_bits(uint32_t p, uint32_t w1) {
    g_xb_pg_flags[p] |= bits_flags(w1);
    if ((w1 & PTE_C) != 0) {
        wl_xb_pg_stored(p);
    }
}

// A valid PTE's R and C bits into its page's flags.
static void harvest_bits(uint32_t ea, uint32_t w1) {
    uint32_t p1 = phys_of(ea);
    if (p1 != 0) {
        take_bits(p1 - 1u, w1);
    }
}

// The PTE at `w0p` (mapping `ea`) goes: its bits harvested, the entry invalid, the TLB told.
static void pte_drop(volatile uint32_t *w0p, uint32_t ea) {
    harvest_bits(ea, w0p[1]);
    *w0p = 0;
    __asm__ volatile("sync" ::: "memory");
    tlbie(ea);
}

// The hint (g_hint) of a PTE put in slot `i` of group `index`.
static inline uint16_t hint_of(uint32_t index, uint32_t i) {
    return (uint16_t)((g_slot_hint ? (index << 3) | i : index) + 1u);
}

// A PTE for `ea` (page `p`) mapping `frame`, with R and C as `rc` has them (PTE_R, PTE_C) and the
// page protection `pp` (PTE_PP_RW, PTE_PP_RO).
static void pte_insert(uint32_t ea, uint32_t frame, uint32_t p, uint32_t rc, uint32_t pp) {
    uint32_t hash = primary_hash(ea);
    uint32_t w1 = (rpn_of(frame) << 12) | rc | pp;
    uint32_t a = ea >> 28;
    for (uint32_t h = 0; h < 2; h++) {
        uint32_t index = (h ? ~hash : hash) & g_pteg_mask;
        volatile uint32_t *g = pteg(index);
        for (uint32_t i = 0; i < 8; i++) {
            if ((g[2 * i] & 0x80000000u) == 0) {
                g[2 * i + 1] = w1;
                __asm__ volatile("eieio" ::: "memory");
                g[2 * i] = pte_w0(ea, h);
                __asm__ volatile("sync" ::: "memory");
                g_hint[a][p] = hint_of(index, i);
                wl_xb_pg_opened(p);
                return;
            }
        }
    }
    // both groups full: reuse a primary slot
    uint32_t i = g_evict_rr++ & 7u;
    uint32_t index = hash & g_pteg_mask;
    volatile uint32_t *g = pteg(index);
    pte_drop(&g[2 * i], pte_ea(g[2 * i], index));
    g_pte_evictions++;
    g[2 * i + 1] = w1;
    __asm__ volatile("eieio" ::: "memory");
    g[2 * i] = pte_w0(ea, 0);
    __asm__ volatile("sync" ::: "memory");
    g_hint[a][p] = hint_of(index, i);
    wl_xb_pg_opened(p);
}

// The PTE for a touch of page `p` at `ea`: R set (it is being used now), C when the page is known
// changed (no table search for its first store) and no write watch covers it, or the hardware does
// not record C (the page then counts as changed from now on).
static void pte_map(uint32_t ea, uint32_t frame, uint32_t p) {
    if (!g_hw_changed) {
        g_xb_pg_flags[p] |= WL_XB_PG_DIRTY;
    }
    uint8_t fl = g_xb_pg_flags[p];
    bool c = (fl & WL_XB_PG_DIRTY) != 0 && ((fl & WL_XB_PG_WATCH) == 0 || !g_hw_changed);
    // a user page's protection (mem.h): read-only is the PTE's (PP 3: either key reads, neither
    // stores, BM 5.1.4 Table 5-2 p.187 and 5.4.2 p.200); no-access and guard pages reach here only once
    // the DSI path let the touch through (counted), and map read-write
    // (and the window's pages a protect made read-only: contiguous memory)
    uint32_t pp = !g_xb_prot_old && wl_xb_va_access(wl_xb_ea_to_va(ea)) == WL_XB_ACCESS_RO ? PTE_PP_RO : PTE_PP_RW;
    pte_insert(ea & ~(WL_XB_PAGE - 1u), frame, p, PTE_R | (c ? PTE_C : 0u), pp);
    g_xb_pg_flags[p] |= WL_XB_PG_REF;
}

static void zero_frame(uint32_t frame) {
    uint8_t *p = (uint8_t *)(0x80000000u + (rpn_of(frame) << 12));
    for (uint32_t off = 0; off < WL_XB_PAGE; off += 32u) {
        __asm__ volatile("dcbz 0,%0" ::"r"(p + off) : "memory");
    }
}

// ---- The paging core's MMU (exception-safe) ------------------------------------------------------

// R and/or C (`bits`) cleared in the PTE at `w0p`, whose word 1 read `w1`: a byte store for each
// (dsi_plan.h; BM 5.4.6 p.208: the processor writes R and C with unsynchronised byte stores, so a
// word written back could undo a C it set after the load), or ("dsiold") the word written back.
static inline void pte_clear_bits(volatile uint32_t *w0p, uint32_t w1, uint32_t bits) {
    if ((g_xb_dsi_rules & WL_XB_DSI_OLD) != 0) {
        w0p[1] = w1 & ~bits;
        return;
    }
    wl_xb_pte_clear_rc((volatile uint8_t *)w0p, (bits & PTE_R) != 0, (bits & PTE_C) != 0);
}

void wl_xb_mmu_harvest(uint32_t p, bool clear_ref) {
    bool drop = clear_ref && !g_hw_ref && (g_xb_pg_flags[p] & WL_XB_PG_REF) != 0;
    for (uint32_t a = 0; a < 2u; a++) {
        volatile uint32_t *w0p = pte_of(p, a);
        if (w0p == NULL) {
            continue;
        }
        uint32_t w1 = w0p[1];
        take_bits(p, w1);
        if (drop) {
            // no R from the hardware: "used" is a fault since the last pass, so the PTE goes
            pte_drop(w0p, pte_ea(*w0p, pteg_index(w0p)));
        } else if (clear_ref && g_hw_ref && (w1 & PTE_R) != 0) {
            // R cleared in the table and the TLB entry dropped, so the next use searches the table
            // and sets R again (the hardware only records R on a table search)
            pte_clear_bits(w0p, w1, PTE_R);
            __asm__ volatile("sync" ::: "memory");
            tlbie(pte_ea(*w0p, pteg_index(w0p)));
        }
    }
}

bool wl_xb_mmu_watch(uint32_t p) {
    if (!g_hw_changed) {
        return false;
    }
    for (uint32_t a = 0; a < 2u; a++) {
        volatile uint32_t *w0p = pte_of(p, a);
        if (w0p == NULL) {
            continue;
        }
        uint32_t w1 = w0p[1];
        if ((w1 & PTE_C) != 0) {
            // C taken and cleared in the table, and the TLB entry dropped: the TLB keeps C too, and
            // a store only searches the table to set it when the TLB entry has it clear
            take_bits(p, w1);
            pte_clear_bits(w0p, w1, PTE_C);
            __asm__ volatile("sync" ::: "memory");
            tlbie(pte_ea(*w0p, pteg_index(w0p)));
        }
    }
    return true;
}

uint32_t wl_xb_mmu_look(uint32_t p, bool seal) {
    if (!g_hw_changed) {
        return WL_XB_MMU_BLIND;
    }
    seal = seal && g_hw_ref; // (R tells whether a PTE was used since the last look)
    bool mapped = false;
    for (uint32_t a = 0; a < 2u; a++) {
        volatile uint32_t *w0p = pte_of(p, a);
        if (w0p == NULL) {
            continue;
        }
        uint32_t w1 = w0p[1];
        uint32_t ea = pte_ea(*w0p, pteg_index(w0p));
        if (seal && (w1 & (PTE_R | PTE_C)) == 0) {
            // not used since the last look: the PTE goes, so that the next touch faults (a store
            // then maps the page again with C clear, and the look after sees it)
            *w0p = 0;
            __asm__ volatile("sync" ::: "memory");
            tlbie(ea);
            g_hint[a][p] = 0; // (no table search for it until it is mapped again)
            continue;
        }
        mapped = true;
        uint32_t clear = PTE_C | (seal ? PTE_R : 0u);
        if ((w1 & clear) != 0) {
            // C taken (a store seen) and R (into the clock's flags), both cleared in the table and
            // the TLB entry dropped, so that the next store and the next use set them again
            take_bits(p, w1);
            pte_clear_bits(w0p, w1, clear);
            __asm__ volatile("sync" ::: "memory");
            tlbie(ea);
        }
    }
    return mapped ? 0u : WL_XB_MMU_SEALED;
}

void wl_xb_mmu_unmap(uint32_t p) {
    for (uint32_t a = 0; a < 2u; a++) {
        volatile uint32_t *w0p = pte_of(p, a);
        if (w0p != NULL) {
            pte_drop(w0p, pte_ea(*w0p, pteg_index(w0p)));
        }
        g_hint[a][p] = 0;
    }
}

uint8_t *wl_xb_mmu_frame_ptr(uint32_t p, uint32_t f) {
    (void)p;
    return (uint8_t *)(0x80000000u + (rpn_of(f) << 12)); // the cached BAT view: the same cache lines
}

void wl_xb_mmu_frame_zero(uint32_t p, uint32_t f) {
    (void)p;
    zero_frame(f);
}

void wl_xb_mmu_frame_drop(uint32_t p, uint32_t f) {
    (void)p;
    (void)f; // the frame stays in the pool
}

// The frame (1..frames) of real page `rpn`, 0 when it is none of the pools'.
static uint32_t frame_of_rpn(uint32_t rpn) {
    uint32_t f = 1u;
    for (uint32_t k = 0; k < WL_XB_MAX_FRAME_POOLS; k++) {
        if (rpn - g_pools[k].first < g_pools[k].pages) {
            return f + (rpn - g_pools[k].first);
        }
        f += g_pools[k].pages;
    }
    return 0;
}

uint32_t wl_xb_mmu_frames_unmap_all(uint32_t first, uint32_t count) {
    uint32_t found = 0, groups = g_pteg_mask + 1u;
    uint32_t first_f = 0, first_ea = 0, first_w0 = 0, first_w1 = 0;
    // the page table in pieces of 64 groups (512 PTEs), each with interrupts off: the frames are no page's
    // and in no free stack, so nothing maps them again meanwhile
    for (uint32_t g0 = 0; g_htab != NULL && g0 < groups; g0 += 64u) {
        uint32_t lv = wl_xb_mmu_lock();
        for (uint32_t index = g0; index < g0 + 64u && index < groups; index++) {
            volatile uint32_t *g = g_htab + (index << 4);
            for (uint32_t i = 0; i < 8; i++) {
                uint32_t w0 = g[2 * i];
                if ((w0 & 0x80000000u) == 0) {
                    continue;
                }
                uint32_t f = frame_of_rpn(g[2 * i + 1] >> 12);
                if (f != 0 && f - first < count) {
                    // a stale translation: its bytes are the heap's now, not harvested (no page has the frame)
                    if (found++ == 0) {
                        first_f = f;
                        first_ea = pte_ea(w0, index);
                        first_w0 = w0;
                        first_w1 = g[2 * i + 1];
                    }
                    g[2 * i] = 0;
                    __asm__ volatile("sync" ::: "memory");
                    tlbie(pte_ea(w0, index));
                }
            }
        }
        wl_xb_mmu_unlock(lv);
    }
    // and the whole TLB, whatever a lost PTE left in it: 64 tlbie, one a congruence class (EA bits 14-19; tlbia is
    // illegal on Broadway: BM 5.4.3.2 p.202, Table 5-5 p.195), a sync before (M4) and after (PEM 7.6.3)
    uint32_t lv = wl_xb_mmu_lock();
    __asm__ volatile("sync" ::: "memory");
    for (uint32_t i = 0; i < 64u; i++) {
        __asm__ volatile("tlbie %0" ::"r"(i << 12) : "memory");
    }
    __asm__ volatile("sync" ::: "memory");
    wl_xb_mmu_unlock(lv);
    if (found != 0) {
        WL_LOG_E(TAG, "frames leaving the paging: %u PTEs still mapped them (dropped); the first frame %u at EA %08x "
                 "(PTE %08x %08x)", (unsigned)found, (unsigned)first_f, (unsigned)first_ea, (unsigned)first_w0,
                 (unsigned)first_w1);
    }
    return found;
}

void wl_xb_mmu_frame_move(uint32_t from, uint32_t to, uint32_t f) {
    (void)from;
    (void)to;
    (void)f; // frames are not tied to pages here
}

void wl_xb_mmu_pinned(uint32_t p) {
    (void)p; // a resident page's PTE is put back by the fast path, without I/O
}

void wl_xb_mmu_census_close(uint32_t p) {
    (void)p; // (the census sees the host's faults only)
}

// (the outermost section's interrupts-off span measured: paging.c, wl_xb_pg_span)
static uint32_t g_lock_tb;
static inline uint32_t tb_now(void) {
    uint32_t t;
    __asm__ volatile("mftb %0" : "=r"(t));
    return t;
}

extern uint32_t __ppc_excpt_buf[]; // (the exception in hand's SRR0, SRR1: dsi_wii.c)
// wl_xb_lock_held as the fault path may ask it: thread.c's g_ready_init and g_cur loaded by absolute address (no
// r2/r13: the interrupted code's are used as they are), the running thread from SPRG2 as libogc's LWP_GetSelf
// (lwpc_thread.c: ~KThreadGetSelf, tuxedo/thread.h) without the call
uint32_t wl_xb_mmu_ticks(void) {
    return tb_now();
}

bool wl_xb_mmu_fault_may_wait(void) {
    if ((__ppc_excpt_buf[1] & 0x8000u) == 0) {
        return false;
    }
    uint32_t ready, self;
    WlXbThread *holder;
    __asm__ volatile("lis %0, wl_xb_ready_init_word@ha\n\tlbz %0, wl_xb_ready_init_word@l(%0)" : "=b"(ready));
    if (ready == 0) {
        return true;
    }
    __asm__ volatile("lis %0, wl_xb_lock_holder_word@ha\n\tlwz %0, wl_xb_lock_holder_word@l(%0)" : "=b"(holder));
    __asm__ volatile("mfspr %0, 274" : "=r"(self)); // SPRG2
    return holder != NULL && holder->host_tid == ~self;
}

uint32_t wl_xb_mmu_lock(void) {
    uint32_t level = wl_sdk_os_irq_off();
    g_mmu_locked++;
    g_lock_tb = level != 0 ? tb_now() : g_lock_tb;
    return level;
}

void wl_xb_mmu_unlock(uint32_t level) {
    g_mmu_locked--;
    if (level != 0) {
        wl_xb_pg_span(tb_now() - g_lock_tb, WL_XB_SPAN_LOCK);
    }
    wl_sdk_os_irq_restore(level);
}

void wl_xb_dsi_set_rules(uint32_t rules) {
    g_xb_dsi_rules = rules;
    if (rules != 0) {
        WL_LOG_I(TAG, "%s%s", (rules & WL_XB_DSI_OLD) ? "dsiold: the DSI handler's old rules (8 bytes mapped, a retry "
                 "that changes nothing retried, R and C cleared by words, SDR1 set with translation on) " : "",
                 (rules & WL_XB_DSI_OLD_FP) ? "olddsifp: the DSI slow path keeps f0-f13 as doubles only" : "");
    }
}

// ---- The DSI handler -----------------------------------------------------------------------------

// 1: mapped now, 2: already mapped, 0: the slow path (not guest RAM, or it needs I/O). `keep` (a
// page + 1) is not to lose its frame.
static uint32_t map_page(uint32_t ea, uint32_t keep) {
    uint32_t p1 = phys_of(ea);
    if (p1 == 0) {
        return 0;
    }
    uint32_t p = p1 - 1u;
    uint32_t a = ea >> 28;
    if ((g_xb_pg_flags[p] & WL_XB_PG_IO) != 0) {
        return 0;
    }
    uint32_t frame = g_xb_pg_frame[p];
    if (frame != 0 && pte_of(p, a) != NULL) {
        return 2;
    }
    if (frame == 0) {
        if (g_xb_pg_slot[p] != 0) {
            return 0; // in the swap file
        }
        uint32_t t0 = tb_now();
        frame = wl_xb_pg_frame_fast(p, keep);
        if (frame != 0) {
            zero_frame(frame);
        }
        wl_xb_pg_span(tb_now() - t0, WL_XB_SPAN_FAULT);
        if (frame == 0) {
            return 0; // nothing free and no clean page at hand: the slow path writes a batch
        }
    }
    pte_map(ea, frame, p);
    g_faults++;
    return 1;
}

// The slow path's frame (dsi_wii.c's offsets): `verdict` the fast path's answer (WL_XB_DSI_SLOW,
// _IDLE, _LOCKED), the trampoline's f0-f31 as doubles and as pairs of singles (psq_st: the paired
// singles' second halves, BM 2.2.3 p.82-83; "olddsifp": f0-f13 as doubles only).
typedef struct {
    uint32_t back, verdict, pad[2];
    uint32_t gpr[32];
    uint32_t pc, msr, cr, lr, ctr, xer, dar, dsisr;
    uint64_t fpscr;
    double fpr[32];
    float ps[32][2];
} DsiFrame;
_Static_assert(offsetof(DsiFrame, verdict) == 0x004 && offsetof(DsiFrame, pc) == 0x090 &&
                   offsetof(DsiFrame, fpscr) == 0x0b0 && offsetof(DsiFrame, fpr) == 0x0b8 &&
                   offsetof(DsiFrame, ps) == 0x1b8 && sizeof(DsiFrame) <= 0x2c0,
               "dsi_wii.c's frame offsets");

// ---- Mirrored device pages (mmio.h) --------------------------------------------------------------
// A mirrored page is a page of the heap (cached MEM1 or MEM2) behind a read-only PTE (PP 3) at the
// device's EA, put in on the first read like any page's: a read is a load, a store faults with
// DSISR's protection bit and goes to the slow path's device call. The PTE may be evicted like any
// (its bits name no guest page: nothing harvested); the next read puts it back. Only when the MMU
// keeps a store out of a read-only page (the probe, once): an MMU that does not (an emulator's)
// would let the guest's store land in the page instead of the device.
static struct {
    uint32_t ea, rpn;
} g_mirror_pte[WL_XB_MIRROR_PAGES];
static volatile uint32_t g_mirror_ptes;
static volatile uint32_t g_probe_ea, g_probe_hit;
static int g_mmu_protects = -1; // -1: not probed yet

static void mirror_pte_insert(uint32_t ea, uint32_t rpn) {
    uint32_t hash = primary_hash(ea);
    uint32_t w1 = (rpn << 12) | PTE_R | PTE_PP_RO;
    for (uint32_t h = 0; h < 2; h++) {
        volatile uint32_t *g = pteg((h ? ~hash : hash) & g_pteg_mask);
        for (uint32_t i = 0; i < 8; i++) {
            if ((g[2 * i] & 0x80000000u) == 0) {
                g[2 * i + 1] = w1;
                __asm__ volatile("eieio" ::: "memory");
                g[2 * i] = pte_w0(ea, h);
                __asm__ volatile("sync" ::: "memory");
                return;
            }
        }
    }
    uint32_t i = g_evict_rr++ & 7u;
    uint32_t index = hash & g_pteg_mask;
    volatile uint32_t *g = pteg(index);
    pte_drop(&g[2 * i], pte_ea(g[2 * i], index));
    g_pte_evictions++;
    g[2 * i + 1] = w1;
    __asm__ volatile("eieio" ::: "memory");
    g[2 * i] = pte_w0(ea, 0);
    __asm__ volatile("sync" ::: "memory");
}

// Exception context: the mirrored page's PTE for a read at `ea` (1), or 0 (not a mirrored page).
static uint32_t mirror_map(uint32_t ea) {
    uint32_t page = ea & ~(WL_XB_PAGE - 1u);
    for (uint32_t i = 0, n = g_mirror_ptes; i < n; i++) {
        if (g_mirror_pte[i].ea == page) {
            mirror_pte_insert(page, g_mirror_pte[i].rpn);
            g_faults++;
            return 1;
        }
    }
    return 0;
}

// Whether a store to a read-only PTE faults: the page `ea` (the first mirror, its bytes at `rpn`)
// mapped read-only, a word read and stored back unchanged, the store's DSI caught by the slow path
// (g_probe_ea) and skipped. An MMU that lets it through wrote the same word: nothing changed.
static bool mmu_protects(uint32_t ea, uint32_t rpn) {
    uint32_t level = IRQ_Disable();
    mirror_pte_insert(ea, rpn);
    tlbie(ea);
    g_probe_hit = 0;
    g_probe_ea = ea;
    __asm__ volatile("sync" ::: "memory");
    volatile uint32_t *word = (volatile uint32_t *)(uintptr_t)ea;
    uint32_t v = *word;
    *word = v;
    __asm__ volatile("sync" ::: "memory");
    g_probe_ea = 0;
    volatile uint32_t *w0p = pte_find(ea);
    if (w0p != NULL) {
        *w0p = 0;
        __asm__ volatile("sync" ::: "memory");
        tlbie(ea);
    }
    IRQ_Restore(level);
    return g_probe_hit != 0;
}

uint8_t *wl_xb_backend_mirror(uint32_t ea, bool readable) {
    if (g_htab == NULL || ea < WL_XB_EA_MMIO || ea >= WL_XB_EA_SPAN || (ea & (WL_XB_PAGE - 1u)) != 0 ||
        g_mirror_ptes == WL_XB_MIRROR_PAGES) {
        return NULL;
    }
    uint8_t *page = memalign(WL_XB_PAGE, WL_XB_PAGE);
    if (page == NULL) {
        return NULL;
    }
    memset(page, 0, WL_XB_PAGE);
    uint32_t rpn = (uint32_t)((uintptr_t)page - 0x80000000u) >> 12;
    if (readable && g_mmu_protects < 0) {
        g_mmu_protects = mmu_protects(ea, rpn) ? 1 : 0;
        WL_LOG_I(TAG, "the MMU %s: device pages mirrored %s", g_mmu_protects ? "keeps stores out of read-only pages" :
                 "lets a store into a read-only page (an emulator's)",
                 g_mmu_protects ? "for reading (a read is a load)" : "unmapped (a read faults, answered at once from the page)");
    }
    if (readable && g_mmu_protects == 1) {
        uint32_t n = g_mirror_ptes;
        g_mirror_pte[n].ea = ea;
        g_mirror_pte[n].rpn = rpn;
        __asm__ volatile("sync" ::: "memory");
        g_mirror_ptes = n + 1u;
    }
    return page;
}

// Exception context (the slow path's entry, before the trampoline): a device access a mirrored page
// answers without its device (mmio.h's wl_xb_mmio_fast_*): the frame's registers and pc updated
// and 1; else 0 and the slow path goes on. Integers only: no FP, no locks, no calls out of mmio.c
// and ppc_decode.c's exception-safe parts.
uint32_t wl_xb_dsi_device_fast(void *frame) {
    DsiFrame *f = frame;
    uint32_t ea = f->dar;
    if (ea < WL_XB_EA_MMIO || ea >= WL_XB_EA_SPAN || ea == g_probe_ea) {
        return 0;
    }
    WlXbPpcAccess a;
    if (wl_xb_ppc_decode(*(const uint32_t *)f->pc, &a) != WL_XB_PPC_OK) {
        return 0;
    }
    if (!wl_xb_ppc_fast(&a, f->gpr, wl_xb_ppc_ea(&a, f->gpr), wl_xb_ea_to_va(ea))) {
        return 0;
    }
    f->pc += 4u;
    return 1;
}

// The faulting instruction at `pc` when pc is the program's code (cached MEM1 or MEM2, under libogc's
// BATs: its load cannot fault), else 0 (dsi_plan.h's width for an unknown instruction).
static inline uint32_t insn_at(uint32_t pc) {
    uint32_t seg = pc >> 28;
    return (seg == 8u || seg == 9u) && (pc & 3u) == 0 ? *(const uint32_t *)(uintptr_t)pc : 0u;
}

// The last byte the access faulting at `dar` may reach (dsi_plan.h): its instruction's width, or
// 8 bytes ("dsiold").
static inline uint32_t access_last(uint32_t dar, uint32_t pc, uint32_t xer) {
    bool old = (g_xb_dsi_rules & WL_XB_DSI_OLD) != 0;
    return wl_xb_dsi_last(dar, old ? 0u : insn_at(pc), xer, old);
}

// Whether a touch of user EA `ea` with no PTE may be mapped as its protection says (exception
// context): a no-access page refuses any touch and a guard page raises its alarm (XDK Memory
// Management, VirtualProtect: PAGE_NOACCESS, PAGE_GUARD); counted, and let through unless
// "protcrash" (wl_xb_prot_fault). A read-only page maps (its PTE refuses stores).
static bool prot_lets(uint32_t ea, uint32_t dsisr, uint32_t pc) {
    if (ea >= WL_XB_EA_WINDOW) {
        return true; // (the window: read-only at most, its PTE's)
    }
    WlXbAccess a = wl_xb_va_access(ea);
    return a == WL_XB_ACCESS_RW || a == WL_XB_ACCESS_RO || wl_xb_prot_fault(ea, (dsisr & DSISR_STORE) != 0, pc);
}

// A store refused by a read-only PTE at user EA `dar` (exception context): 1, the PTE read-write
// now (the store runs again and the hardware sets C as for any store: a refused store set neither
// R nor C, and nothing else writes this PTE with interrupts off); 0: the slow path's crash report
// ("protcrash", or a protection fault on a PTE this file did not make read-only).
static uint32_t prot_store(uint32_t dar, uint32_t pc) {
    uint32_t va = wl_xb_ea_to_va(dar);
    if (wl_xb_va_access(va) == WL_XB_ACCESS_RO && !wl_xb_prot_fault(va, true, pc)) {
        return 0;
    }
    uint32_t ea = dar & ~(WL_XB_PAGE - 1u);
    volatile uint32_t *w0 = pte_find(ea);
    if (w0 == NULL || (w0[1] & 3u) != PTE_PP_RO) {
        return 0; // (not a read-only PTE of ours: the slow path's report)
    }
    w0[1] = (w0[1] & ~3u) | PTE_PP_RW;
    __asm__ volatile("sync" ::: "memory");
    tlbie(ea);
    return 1;
}

// Exception context: no locks, no FP, no guest memory, no I/O. `pc` and `xer` the interrupted
// code's (the instruction's width, and lswx/stswx's count). 1: retry, 2: the previous handler's,
// else the slow path's (WL_XB_DSI_SLOW, WL_XB_DSI_IDLE, WL_XB_DSI_LOCKED, kept in its frame).
uint32_t wl_xb_dsi_fast(uint32_t dar, uint32_t dsisr, uint32_t pc, uint32_t xer) {
    if ((dsisr & WL_DABR_DSISR_MATCH) != 0 && wl_dabr_dsi(dar, dsisr, pc)) {
        return 1; // (the data address breakpoint's, dabr.h: recorded and disarmed, the access runs again)
    }
    if (dar >= WL_XB_EA_SPAN) {
        return 2;
    }
    if ((dsisr & DSISR_NO_PTE) == 0) {
        // a store to a read-only user page (its PTE's PP 3): counted, then its PTE read-write until it
        // goes (the access runs again); "protcrash": the slow path's crash report
        if ((dsisr & (DSISR_PROTECT | DSISR_STORE)) == (DSISR_PROTECT | DSISR_STORE) && dar < WL_XB_EA_MMIO &&
            !g_xb_prot_old) {
            return prot_store(dar, pc);
        }
        return 0;
    }
    if (dar >= WL_XB_EA_MMIO) {
        // a device: a read of a mirrored page gets its read-only PTE (mmio.h); the rest is the slow
        // path's (where a mirrored read or a kept store may still be answered at once)
        return (dsisr & DSISR_STORE) == 0 && g_mirror_ptes != 0 ? mirror_map(dar) : 0u;
    }
    bool old = (g_xb_dsi_rules & WL_XB_DSI_OLD) != 0;
    if (g_mmu_locked != 0 && !old) {
        return WL_XB_DSI_LOCKED; // (the slow path's report: nothing mapped under the lock)
    }
    // the access's pages: DAR's, and the next one when its width runs into it (dsi_plan.h)
    uint32_t page[2];
    uint32_t last = access_last(dar, pc, xer);
    bool cross = wl_xb_dsi_pages(dar, last, WL_XB_EA_SPAN, page) == 2u;
    if (!g_xb_prot_old && (!prot_lets(dar, dsisr, pc) || (cross && !prot_lets(last, dsisr, pc)))) {
        return 0; // ("protcrash": the slow path's crash report)
    }
    uint32_t a = map_page(dar, cross ? phys_of(last) : 0u);
    uint32_t b = cross ? map_page(last, phys_of(dar)) : 0u;
    return wl_xb_dsi_verdict(cross, a, b, old);
}


// The slow path for guest RAM: page `ea`'s contents into a frame (paging.c, which may give the
// guest lock up while the card works), then its PTE. Normal context, the guest lock held.
static WlResult page_in(uint32_t ea, uint32_t keep) {
    uint32_t p1 = phys_of(ea);
    if (p1 == 0) {
        return WL_ERR_RANGE;
    }
    uint32_t p = p1 - 1u;
    WlResult r = wl_xb_pg_touch(p, keep);
    if (r != WL_OK) {
        return r;
    }
    if (phys_of(ea) != p1) {
        return WL_OK; // freed or moved while the card worked without the lock: the access runs
                      // again
    }
    uint32_t level = IRQ_Disable();
    if (g_xb_pg_frame[p] != 0 && pte_of(p, ea >> 28) == NULL) {
        pte_map(ea, g_xb_pg_frame[p], p);
        g_faults++;
    }
    g_xb_pg_flags[p] |= WL_XB_PG_REF;
    IRQ_Restore(level);
    return WL_OK;
}

static const char *paging_failure(WlResult r) {
    switch (r) {
    case WL_ERR_NOMEM: return "guest RAM: no frame left (every frame pinned or changed, and no swap file to write to)";
    case WL_ERR_IO: return "guest RAM: the swap file failed";
    case WL_ERR_STATE: return "guest RAM: a fault inside the paging code (a page in I/O touched)";
    default: return "access to guest memory that is not there";
    }
}

// Whether guest page `p1` (+ 1) has its frame and its PTE for `ea`'s EA.
static bool page_mapped(uint32_t p1, uint32_t ea) {
    return p1 != 0 && g_xb_pg_frame[p1 - 1u] != 0 && pte_of(p1 - 1u, ea >> 28) != NULL;
}

static void dsi_slow(void *frame) {
    DsiFrame *f = frame;
    uint32_t ea = f->dar;
    if (ea == g_probe_ea && ea != 0) {
        g_probe_hit = 1; // (mmu_protects: the store to the read-only page faulted)
        f->pc += 4u;
        return;
    }
    uint32_t va = wl_xb_ea_to_va(ea);
    bool store = (f->dsisr & DSISR_STORE) != 0;
    const char *what = NULL;
    if (va >= WL_XB_MMIO_BASE && wl_xb_mmio_find(va) != NULL) {
        uint32_t insn = *(const uint32_t *)f->pc;
        WlXbPpcAccess a;
        WlXbPpcDecode d = wl_xb_ppc_decode(insn, &a);
        if (d == WL_XB_PPC_OK) {
            uint32_t acc = wl_xb_ppc_ea(&a, f->gpr);
            if (wl_xb_ppc_emulate(&a, f->gpr, acc, va)) {
                f->pc += 4u;
                wl_xb_device_safe_point(); // normal context (the trampoline): interrupt work, a waiting thread
                return;
            }
            what = "no device at the address";
        } else {
            what = d == WL_XB_PPC_REFUSED ? a.name : "not a load or store";
        }
        WlXbCrash c = {"device access the decoder cannot emulate", what, va, ea, f->pc, store};
        wl_xb_crash(&c);
    }
    if (va < WL_XB_MMIO_BASE && phys_of(ea) != 0) {
        if (f->verdict == WL_XB_DSI_LOCKED) {
            WlXbCrash c = {"guest RAM touched inside the MMU lock (wl_xb_mmu_lock): a fault there would change the page "
                           "table under an R or C update", NULL, va, ea, f->pc, store};
            wl_xb_crash(&c);
        }
        WlXbAccess acc = !g_xb_prot_old ? wl_xb_va_access(va) : WL_XB_ACCESS_RW;
        if (g_xb_prot_crash && (acc == WL_XB_ACCESS_NONE || acc == WL_XB_ACCESS_GUARD || (acc == WL_XB_ACCESS_RO && store))) {
            // ("protcrash": what the Xbox raises here, an access violation or STATUS_GUARD_PAGE, has no
            // handler to go to: the title's structured exception handling is not dispatched)
            WlXbCrash c = {acc == WL_XB_ACCESS_GUARD ? "guest RAM: a guard page's first touch (PAGE_GUARD: STATUS_GUARD_PAGE)"
                           : acc == WL_XB_ACCESS_NONE ? "guest RAM: an access violation (a PAGE_NOACCESS page)"
                                                       : "guest RAM: an access violation (a store to a PAGE_READONLY page)",
                           NULL, va, ea, f->pc, store};
            wl_xb_crash(&c);
        }
        if ((f->dsisr & DSISR_NO_PTE) == 0) {
            WlXbCrash c = {"guest RAM: a DSI that is not a missing PTE", NULL, va, ea, f->pc, store};
            wl_xb_crash(&c);
        }
        if (!wl_xb_lock_held()) {
            WlXbCrash c = {"guest RAM touched without the guest lock needs the swap file (pin it: wl_xb_mem_pin)", NULL,
                           va, ea, f->pc, store};
            wl_xb_crash(&c);
        }
        if ((f->msr & XB_MSR_EE) == 0) {
            WlXbCrash c = {"guest RAM touched with interrupts off needs the swap file", NULL, va, ea, f->pc, store};
            wl_xb_crash(&c);
        }
        // (as the fast path: the access may run into the next page; when that one is not guest RAM,
        // the access only ran into it if the first page was mapped already)
        uint32_t page[2];
        uint32_t last = access_last(ea, f->pc, f->xer);
        bool cross = wl_xb_dsi_pages(ea, last, WL_XB_EA_SPAN, page) == 2u;
        uint32_t pa = phys_of(ea), pb = cross ? phys_of(last) : 0u;
        bool was_mapped = page_mapped(pa, ea);
        if ((g_xb_dsi_rules & WL_XB_DSI_OLD) == 0 && was_mapped && (!cross || page_mapped(pb, last))) {
            if (f->verdict == WL_XB_DSI_IDLE) {
                // the fast path found every page mapped, and nothing has changed since: the
                // hardware's table search did not find PTEs this file believes are there, or the
                // access reaches a page its width does not say. A retry would fault again forever.
                static char detail[96];
                uint32_t insn = insn_at(f->pc);
                snprintf(detail, sizeof detail, "insn %08x (%u bytes), DSISR %08x: the retry would fault again",
                         (unsigned)insn, (unsigned)(last - ea + 1u), (unsigned)f->dsisr);
                WlXbCrash c = {"guest RAM: a DSI on pages that are mapped", detail, va, ea, f->pc, store};
                wl_xb_crash(&c);
            }
            return; // mapped since the fault (another thread ran in the trampoline): the access runs again
        }
        WlResult r = page_in(ea, pb);
        if (r == WL_OK && cross) {
            r = pb != 0 ? page_in(last, pa) : was_mapped ? WL_ERR_RANGE : WL_OK;
        }
        if (r == WL_OK) {
            return; // the access runs again
        }
        WlXbCrash c = {paging_failure(r), NULL, va, ea, f->pc, store};
        wl_xb_crash(&c);
    }
    const char *reason = va >= WL_XB_MMIO_BASE ? "access to an address no device claims" : "access to guest memory that is not there";
    WlXbCrash c = {reason, NULL, va, ea, f->pc, store};
    wl_xb_crash(&c);
}

// The slow path, then the FP unit's probes in the faulting thread (wl/platform/fpowner.h): "fpguard"'s
// sentinel at most once a frame (33 ms) on this stack, the one a query walk ran on (a device write
// that kicked the pusher), off by default; and the owner rule at its end (MSR[FP] on means this thread owns
// the unit), a compare until it fires.
void wl_xb_dsi_slow(void *frame) {
    dsi_slow(frame);
    if (wl_fpguard_on() && wl_fpguard_due((uint32_t)wl_platform_time_us(), 33333u)) {
        (void)wl_fpguard_run(WL_FPOWNER_SITE_DSI, 200u);
    }
    wl_fpowner_check(WL_FPOWNER_SITE_DSI);
}

// ---- Set-up and the core's backend operations ----------------------------------------------------

// Whether the MMU records R and C in the page table: physical page 0 (the retail kernel's reserved
// low pages, which nothing here uses) gets a frame and a PTE with both clear, is read, then
// written, and the PTE looked at after each. The 750CL records both; an MMU that does not (an
// emulator's) gets the fallbacks (g_hw_ref, g_hw_changed) rather than pages lost as clean.
static void mmu_selftest(void) {
    const uint32_t ea = WL_XB_EA_WINDOW;
    uint32_t level = IRQ_Disable();
    uint32_t f = wl_xb_pg_frame_fast(0, 0);
    if (f == 0) {
        IRQ_Restore(level);
        return;
    }
    zero_frame(f);
    pte_insert(ea, f, 0, 0, PTE_PP_RW);
    tlbie(ea);
    volatile uint32_t *word = (volatile uint32_t *)(uintptr_t)ea;
    (void)*word;
    __asm__ volatile("sync" ::: "memory");
    volatile uint32_t *w0p = pte_of(0, 1);
    bool r = w0p != NULL && (w0p[1] & PTE_R) != 0;
    *word = 0;
    __asm__ volatile("sync" ::: "memory");
    bool c = w0p != NULL && (w0p[1] & PTE_C) != 0;
    IRQ_Restore(level);
    wl_xb_pg_release(0, 1);
    g_hw_ref = r;
    g_hw_changed = c;
    if (r && c) {
        WL_LOG_I(TAG, "the MMU records R and C in the page table: the clock uses them");
    } else {
        WL_LOG_W(TAG, "the MMU records R: %s, C: %s; %s%s", r ? "yes" : "no", c ? "yes" : "no",
                 r ? "" : "a page's use is its fault (the clock drops its PTEs); ",
                 c ? "" : "every page mapped counts as changed (written out when it goes)");
    }
}

WlResult wl_xb_backend_init(const WlXbMemConfig *cfg, uintptr_t *base_out) {
    uint32_t htab = cfg->htab_bytes;
    if (htab < (64u << 10) || htab > (1u << 20) || (htab & (htab - 1u)) != 0) {
        return WL_ERR_ARG;
    }
    uint32_t total = 0;
    for (uint32_t i = 0, n = 0; i < WL_XB_MAX_FRAME_POOLS; i++) {
        const WlXbFramePool *p = &cfg->frame_pools[i];
        if (p->bytes == 0) {
            continue;
        }
        uintptr_t b = (uintptr_t)p->base;
        if ((b & (WL_XB_PAGE - 1u)) != 0 || (p->bytes & (WL_XB_PAGE - 1u)) != 0 || b < 0x80000000u || b >= 0xC0000000u) {
            return WL_ERR_ARG; // cached MEM1 or MEM2, page aligned
        }
        g_pools[n].first = (uint32_t)(b - 0x80000000u) >> 12;
        g_pools[n].pages = p->bytes >> 12;
        n++;
        total += p->bytes;
    }
    if (total == 0 || (total >> 12) > 0xFFFFu) {
        return WL_ERR_ARG;
    }
    uint32_t pages = cfg->ram_bytes >> 12;
    g_hint[0] = wl_xb_tables_calloc(pages, sizeof *g_hint[0]);
    g_hint[1] = wl_xb_tables_calloc(pages, sizeof *g_hint[1]);
    // (the caller's block when it has one: MEM1, where each TLB miss's table search is faster)
    void *t = cfg->htab_block != NULL && ((uintptr_t)cfg->htab_block & (htab - 1u)) == 0 ? cfg->htab_block
                                                                                         : memalign(htab, htab);
    if (g_hint[0] == NULL || g_hint[1] == NULL || t == NULL) {
        return WL_ERR_NOMEM;
    }
    WlResult r = wl_xb_pg_init(cfg, total >> 12);
    if (r != WL_OK) {
        return r;
    }
    wl_xb_pg_span_clock(wl_profile_timebase_hz() / 1000u);
    memset(t, 0, htab);
    DCFlushRange(t, htab);
    g_htab = t;
    g_hint_bytes = 2u * pages * sizeof *g_hint[0];
    g_htab_bytes = htab;
    g_pool_bytes = total;
    g_pteg_mask = (htab >> 6) - 1u; // PTEGs of 64 bytes
    g_slot_hint = !cfg->pte_scan && (g_pteg_mask + 1u) * 8u <= 0xFFFFu;
    uint32_t sdr1 = ((uint32_t)(uintptr_t)t - 0x80000000u) | ((htab >> 16) - 1u);

    uint32_t level = IRQ_Disable();
    // segments 0 and 1: T=0, Ks=Kp=1 (PP=2 lets either key read and write)
    const uint32_t sr0 = 0x60000000u | VSID_BASE, sr1 = 0x60000000u | (VSID_BASE + 1u);
    if ((g_xb_dsi_rules & WL_XB_DSI_OLD) == 0) {
        // in real mode: SDR1 must not change with MSR[IR] or [DR] set, a sync before it, and a
        // context-synchronising instruction before and after mtsr (PEM 2.3.17, Tables 2-19 and 2-20
        // p.2-37/2-38; GE #3: isync after mtsr); then the TLB's 64 sets (BM 5.4.3.2 p.202)
        wl_xb_mmu_table_set(sdr1, sr0, sr1);
    } else {
        __asm__ volatile("mtsrin %0,%1" ::"r"(sr0), "r"(0u));
        __asm__ volatile("mtsrin %0,%1" ::"r"(sr1), "r"(1u << 28));
        __asm__ volatile("mtsdr1 %0; isync" ::"r"(sdr1) : "memory");
        for (uint32_t i = 0; i < 64; i++) {
            tlbie(i << 12); // the TLB's 64 sets
        }
    }
    g_xb_prev_dsi = PPCExcptGetHandler(PPC_EXCPT_DSI);
    PPCExcptSetHandler(PPC_EXCPT_DSI, wl_xb_dsi_entry);
    IRQ_Restore(level);
    WL_LOG_I(TAG, "page table %u KB at %p, frames %u KB in pools", (unsigned)(htab >> 10), t, (unsigned)(total >> 10));
    mmu_selftest();
    *base_out = 0;
    return WL_OK;
}

void wl_xb_backend_map_user(uint32_t va, uint32_t phys, uint32_t pages) {
    (void)va;
    (void)phys;
    (void)pages; // the first touch maps
}

void wl_xb_backend_unmap_user(uint32_t va, uint32_t pages) {
    uint32_t level = IRQ_Disable();
    for (uint32_t k = 0; k < pages; k++) {
        uint32_t ea = va + (k << 12);
        volatile uint32_t *w0 = pte_find(ea);
        if (w0 != NULL) {
            pte_drop(w0, ea);
        }
    }
    IRQ_Restore(level);
}

void wl_xb_backend_release_phys(uint32_t phys, uint32_t pages) {
    wl_xb_pg_release(phys, pages); // frames back to the pool: the pages fault in zero again
}

void wl_xb_backend_move_phys(uint32_t from, uint32_t to, uint32_t va) {
    (void)va; // the user page's PTE is dropped with the rest and faults back in through its new page
    wl_xb_pg_move(from, to);
}

void wl_xb_backend_stats(uint32_t *frames, uint32_t *faults, uint32_t *pte_evictions) {
    *frames = 0; // the paging core's count (mem.c)
    *faults = g_faults;
    *pte_evictions = g_pte_evictions;
}

// (the thread as the sampling profiler records it, KThreadGetSelf: wii/profile_wii.c, so the probe can
// tell the holder's samples from the others')
uintptr_t wl_xb_backend_thread_handle(void) {
    return (uintptr_t)KThreadGetSelf(); // (never 0)
}

// The probe: another LWP's context is not reachable, so the sampling profiler samples whichever thread
// runs while the service thread waits: 0.2 s at 500 Hz, then the samples into the log (tools/wl_profile.py
// <elf> <log> reads them). Before them a line counts the holder's samples: the holder running (a loop
// without safe points) or waiting with the lock held, while the others or the idle thread ran (a console run:
// 96 of 100 in libogc's idle thread, the holder in a card write). The first PROBES of a run only; nothing
// is allocated before the first.
enum { PROBES = 4u, PROBE_SAMPLES = 100u, PROBE_DEPTH = 12u };
static WlProfileRing g_probe_ring;
static uint32_t *g_probe_store, g_probes;
static uintptr_t g_probe_holder;
static bool g_probe_on;

static void probe_line(void *user, const char *line) {
    (void)user;
    WL_LOG_W("xbthread", "%s", line);
}

// The probe's samples by thread: the holder's, and of the others the thread seen most and where it was
static void probe_summary(void) {
    uint32_t held = 0, top_count = 0, top_thread = 0, top_pc = 0;
    const uint32_t n = g_probe_ring.count;

    for (uint32_t i = 0; i < n; i++) {
        const uint32_t *s = wl_profile_ring_get(&g_probe_ring, i);
        uint32_t same = 0;

        if (s[1] == (uint32_t)g_probe_holder) {
            held++;
            continue;
        }
        for (uint32_t j = 0; j < n; j++) {
            same += wl_profile_ring_get(&g_probe_ring, j)[1] == s[1];
        }
        if (same > top_count) {
            top_count = same;
            top_thread = s[1];
            top_pc = s[2];
        }
    }
    WL_LOG_W("xbthread",
             "probe %u: %u samples of %u: %u in the holder (thread %08x), %u in others (most: thread %08x, %u, at "
             "%08x): the holder %s",
             (unsigned)g_probes, (unsigned)n, (unsigned)g_probe_ring.total, (unsigned)held, (unsigned)g_probe_holder,
             (unsigned)(n - held), (unsigned)top_thread, (unsigned)top_count, (unsigned)top_pc,
             n == 0 ? "was not sampled" : held * 2u >= n ? "ran" : "waited with the lock held");
}

void wl_xb_backend_probe(uintptr_t handle) {
    if (g_probe_on) {
        if (g_probe_ring.count < PROBE_SAMPLES && wl_profile_running()) {
            return; // still sampling
        }
        wl_profile_stop();
        g_probe_on = false;
        probe_summary();
        WlProfileDumpInfo info = {500u, 0u, 0u, "while interrupts are held off: every thread, the holder's by the probe line"};
        (void)wl_profile_dump(&g_probe_ring, &info, probe_line, NULL);
        return;
    }
    if (handle == 0 || g_probes >= PROBES) {
        return;
    }
    g_probe_holder = handle;
    if (g_probe_store == NULL) {
        g_probe_store = malloc(PROBE_SAMPLES * (WL_PROFILE_HEADER_WORDS + PROBE_DEPTH) * sizeof(uint32_t));
        if (g_probe_store == NULL) {
            return;
        }
    }
    if (wl_profile_ring_init(&g_probe_ring, g_probe_store, PROBE_SAMPLES * (WL_PROFILE_HEADER_WORDS + PROBE_DEPTH),
                             PROBE_DEPTH, WL_PROFILE_STOP_WHEN_FULL) == WL_OK &&
        wl_profile_start(&g_probe_ring, 500u) == WL_OK) { // (not while profile.txt's profile runs)
        g_probe_on = true;
        g_probes++;
    }
}

WlResult wl_xb_fault_install(void) {
    wl_dabr_set_handler(true); // (wl_xb_dsi_fast takes the data address breakpoint's DSI: dabr.h)
    return WL_OK; // the DSI handler is part of wl_xb_backend_init
}

void wl_xb_backend_frames_given(uint32_t bytes) {
    g_pool_bytes = g_pool_bytes > bytes ? g_pool_bytes - bytes : 0;
}

void wl_xb_backend_host_bytes(size_t *tables, size_t *frames) {
    *tables = g_hint_bytes + g_htab_bytes;
    *frames = g_pool_bytes;
}
