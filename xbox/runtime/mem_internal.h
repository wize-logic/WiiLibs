// SPDX-License-Identifier: MIT
// Between the portable guest memory core (mem.c), the demand paging core (paging.c) and the
// backends: mem_posix.c (host and ppc-be: a shared memory object mapped twice into a PROT_NONE
// reservation, paged by hand through mprotect when a frame limit is set) and mem_wii.c (the
// Broadway's hashed page table, filled on first touch by the DSI handler).
#pragma once

#include "xbox/runtime/mem.h"

// The page tables the core keeps (and the Wii's DSI handler reads in exception context).
extern uint32_t g_xb_ram_pages;      // physical pages
extern uint16_t *g_xb_va2phys;      // [WL_XB_USER_LIMIT / 4 KB]: user page -> physical page + 1 (0: none)

// The guest memory's tables (mem.c, paging.c, the backends): `n` zeroed elements of `size` bytes
// from WlXbMemConfig.tables_arena while it has room (32-byte steps), else from the heap (calloc).
// Never freed (the tables live as long as the process). NULL when neither has the memory.
void *wl_xb_tables_calloc(size_t n, size_t size);

// What a user page's protection lets through (mem.h's protection notes; exception-safe: one load
// of the core's table). A VA that is not a committed user page is WL_XB_ACCESS_RW (the window,
// the devices: their own rules).
WlXbAccess wl_xb_va_access(uint32_t va);
// A touch of user page `va` its protection refuses (the Wii's DSI paths, exception-safe: no lock,
// no log): counted and its first few recorded (wl_xb_prot_stats); a guard page loses its guard
// (the XDK's one-shot alarm). True: the access goes through (counted only); false: the caller
// reports the guest crash (WlXbMemConfig.prot_crash).
bool wl_xb_prot_fault(uint32_t va, bool store, uint32_t pc);
// WlXbMemConfig.prot_old and prot_crash as wl_xb_mem_init took them.
extern bool g_xb_prot_old, g_xb_prot_crash;

// Backend operations. Pages are 4 KB; `phys` arguments are page numbers.
// Reserves the EA span and maps the window over all of the RAM; writes the host base. A backend
// that pages (the Wii; the host with a frame limit) starts the paging core (wl_xb_pg_init) first.
WlResult wl_xb_backend_init(const WlXbMemConfig *cfg, uintptr_t *base_out);
// Maps `pages` user pages from `va` to the consecutive physical pages from `phys`.
void wl_xb_backend_map_user(uint32_t va, uint32_t phys, uint32_t pages);
// Takes user pages out of the address space (accesses fault again).
void wl_xb_backend_unmap_user(uint32_t va, uint32_t pages);
// The contents of physical pages are no longer wanted: they read as zero from now on.
void wl_xb_backend_release_phys(uint32_t phys, uint32_t pages);
// The user page at `va` moves from physical page `from` to `to` (contents kept).
void wl_xb_backend_move_phys(uint32_t from, uint32_t to, uint32_t va);
// Frames (host memory behind physical pages), faults resolved, page table entries reused.
void wl_xb_backend_stats(uint32_t *frames, uint32_t *faults, uint32_t *pte_evictions);
// The host memory the backend holds on the heap: its tables, and the frames behind the guest's pages
// when they come from the heap (the Wii's pools; the host maps its RAM object instead: 0).
void wl_xb_backend_host_bytes(size_t *tables, size_t *frames);
// The calling host thread as the fault backend names it (the host: its pthread_t; the Wii: its LWP).
uintptr_t wl_xb_backend_thread_handle(void);
// Logs where the host thread `handle` is running: on the host a signal makes it log its PC and the
// translated functions there; on the Wii the sampling profiler takes 0.2 s of whatever runs, the holder, the first few times in a run. A diagnostic for
// a thread that keeps the guest lock: called with 0 afterwards, while the caller still waits and
// once it is done, to log what was gathered.
void wl_xb_backend_probe(uintptr_t handle);
// A device page the guest reads without a fault (mmio.h's mirrors): `ea` (a device EA, page aligned)
// mapped read-only (or, `readable` false, not at all: a check's faults) over a page of host memory,
// whose read-write alias is returned (NULL when none is left or the backend cannot). A store to it
// faults as before. At most WL_XB_MIRROR_PAGES in a run.
#define WL_XB_MIRROR_PAGES 4u
uint8_t *wl_xb_backend_mirror(uint32_t ea, bool readable);
#if !defined(__wii__)
// The host's fault on guest RAM under a frame limit (fault_posix.c asks first): WL_OK when the page
// is open now (the access runs again); WL_ERR_UNSUPPORTED when the EA is not paged guest RAM (no
// frame limit, a hole, a device: the handler's other cases); WL_ERR_DENIED for a thread without
// the guest lock that would have to wait for the swap file; else what wl_xb_pg_fault failed with.
WlResult wl_xb_backend_page_fault(uint32_t ea);
#endif

// ---- Demand paging (paging.c) ------------------------------------------------------------------
// Per physical page the core keeps its frame (an index into the pool, 1..frames; 0: none), its
// swap slot and its flags; the backend's MMU keeps the mappings and knows where a frame's bytes
// are. A page with neither a frame nor a slot is zero.

#define WL_XB_PG_REF 0x01u    // used since the clock last passed it (the MMU's R bits harvested in)
#define WL_XB_PG_DIRTY 0x02u  // changed since its zero fill or its last copy in the swap file (C bits)
#define WL_XB_PG_PINNED 0x04u // never gives its frame back
#define WL_XB_PG_IO 0x08u     // its frame is being filled or written out: neither mapped nor taken
#define WL_XB_PG_WATCH 0x10u  // a write watch covers it (wl_xb_pg_watch): its mappings see every store
                              // (the Wii: a PTE never carries C ahead of a store)
#define WL_XB_PG_AHEAD 0x20u  // read ahead with another page and not used since (a diagnostic)
#define WL_XB_PG_RAW 0x40u    // its copy did not pack small enough for the page cache: not tried again until it changes
#define WL_XB_PG_CONV 0x80u   // its bytes were converted (a texture) since it was last filled (wl_xb_pg_converted)

extern uint8_t *g_xb_pg_flags;  // [ram pages]
extern uint16_t *g_xb_pg_frame; // [ram pages] 1..frames, 0: none
extern uint16_t *g_xb_pg_slot;  // [ram pages] swap slot + 1 (below 0x8000), a file copy (0x8000 set), 0: none
extern uint32_t g_xb_pg_frames; // frames in the pool; 0: paging is off (the OS backs every page)
// The write watch: each page's write epoch, the epoch a store to it (a C bit harvested, the host's
// write fault: watched pages only) or a change of its contents (freed, moved) was last seen at; the
// epoch counts up with each such sighting (0 skipped: no stamp). A watch's stamp is the epoch when
// it was armed. The count wraps, so epochs compare by their difference: a watch older than
// WL_XB_PG_EPOCH_WINDOW sightings is taken as written, and arming one brings older page epochs
// up to the present.
extern uint32_t *g_xb_pg_wgen;  // [ram pages]
extern uint32_t g_xb_pg_epoch;
#define WL_XB_PG_EPOCH_WINDOW 0x40000000u
// The look's summaries (wl_xb_pg_written): for each run of 16 pages, an epoch no older than any of
// their write epochs (the last sighting among them), so a run with nothing newer than a stamp is
// one load; and a bit for each page that has a mapping through which a store may pass unseen until
// the backend is asked (wl_xb_mmu_look: the Wii's PTEs, the host's pages open for writing), set by
// the backend as it maps the page (wl_xb_pg_opened) and cleared by the look once none is left. A
// page without the bit faults at its next touch, so its write epoch is all a look needs.
#define WL_XB_PG_WSUM_SHIFT 4u     // (16 pages a summary word)
extern uint32_t *g_xb_pg_wsum; // [ram pages >> WL_XB_PG_WSUM_SHIFT, rounded up]
extern uint32_t *g_xb_pg_open; // [(ram pages + 31) / 32] bit p % 32 of word p / 32
// The watch's generation (mem.h, wl_xb_watch_gen): moves for a page when the page, its bit above
// clear (no mapping lets a store through unseen), gets the bit or is seen written (freed, moved),
// when arming brings its epoch up, and when a user VA it backed is given other pages. A look that
// answers "not written" with every page of its range's bit clear, the generation the same from its
// start to its end, therefore answers the same until the generation moves for one of its pages: a
// store to one of them must first map it (the bit set from clear: a move), and nothing else changes
// their epochs without a move. A store seen on a page with the bit set (a C bit harvested, the
// host's page closed) does not move it: that page had the bit set since its last look, so no answer
// kept covers it. Word 0 counts the moves (0 is never kept); word 1 + b is no older than the last
// move for a page of region bit b (wl_xb_pg_askbit: 128 KB regions, every 32nd one a bit), so that an
// answer over regions no move touched holds on (mem.h). Written before word 0 publishes the move,
// both atomically (the host's fault of a thread without the guest lock).
#define WL_XB_PG_ASKBITS 32u
#define WL_XB_PG_ASKSHIFT 5u // (pages a region: 1 << 5)
extern uint32_t g_xb_pg_askgen[1u + WL_XB_PG_ASKBITS];
static inline uint32_t wl_xb_pg_askbit(uint32_t p) {
    return 1u << ((p >> WL_XB_PG_ASKSHIFT) & (WL_XB_PG_ASKBITS - 1u));
}
// The region bits of pages [p, p + pages), pages > 0
static inline uint32_t wl_xb_pg_askbits(uint32_t p, uint32_t pages) {
    uint32_t r0 = p >> WL_XB_PG_ASKSHIFT, r1 = (p + pages - 1u) >> WL_XB_PG_ASKSHIFT;
    if (r1 - r0 >= WL_XB_PG_ASKBITS - 1u) {
        return 0xFFFFFFFFu;
    }
    uint32_t a = r0 & (WL_XB_PG_ASKBITS - 1u), n = r1 - r0 + 1u; // (n bits from a, around the word)
    uint32_t run = n == 32u ? 0xFFFFFFFFu : (1u << n) - 1u;
    return (run << a) | (a != 0 ? run >> (32u - a) : 0u);
}
static inline void wl_xb_pg_askgen_move_bits(uint32_t bits) {
    uint32_t g = __atomic_load_n(&g_xb_pg_askgen[0], __ATOMIC_RELAXED);
    do {
        for (uint32_t m = bits; m != 0; m &= m - 1u) {
            uint32_t *w = &g_xb_pg_askgen[1u + (uint32_t)__builtin_ctz(m)];
            uint32_t old = __atomic_load_n(w, __ATOMIC_RELAXED);
            while ((int32_t)(g + 1u - old) > 0 &&
                   !__atomic_compare_exchange_n(w, &old, g + 1u, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            }
        }
    } while (!__atomic_compare_exchange_n(&g_xb_pg_askgen[0], &g, g + 1u, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
}
static inline void wl_xb_pg_askgen_move(uint32_t p) {
    wl_xb_pg_askgen_move_bits(wl_xb_pg_askbit(p));
}

// Page `p` was seen written (exception-safe; the MMU lock or exception context).
static inline void wl_xb_pg_wrote(uint32_t p) {
    if (++g_xb_pg_epoch == 0) {
        g_xb_pg_epoch = 1;
    }
    g_xb_pg_wgen[p] = g_xb_pg_epoch;
    g_xb_pg_wsum[p >> WL_XB_PG_WSUM_SHIFT] = g_xb_pg_epoch;
    if (g_xb_pg_open == NULL || (g_xb_pg_open[p >> 5] & (1u << (p & 31u))) == 0) {
        wl_xb_pg_askgen_move(p); // (not through a mapping a look left open: the generation moves)
    }
}

// Page `p` got a mapping that lets stores through unseen (exception-safe; the MMU lock or exception
// context). Nothing before the core's start.
static inline void wl_xb_pg_opened(uint32_t p) {
    if (g_xb_pg_open != NULL) {
        uint32_t bit = 1u << (p & 31u);
        if ((g_xb_pg_open[p >> 5] & bit) == 0) {
            g_xb_pg_open[p >> 5] |= bit;
            wl_xb_pg_askgen_move(p); // (a page a look had closed, or never opened: answers kept go)
        }
    }
}

// A store to page `p` was seen: only a watched page's matters (fewer sightings, a slower wrap).
static inline void wl_xb_pg_stored(uint32_t p) {
    if ((g_xb_pg_flags[p] & WL_XB_PG_WATCH) != 0) {
        wl_xb_pg_wrote(p);
    }
}

// The paging core's tables on the heap, in bytes (0 while it is off).
size_t wl_xb_pg_host_bytes(void);
// Starts the core over `frames` frames (at most 65535) and opens the swap file the configuration
// names. Once, from the backend's init.
WlResult wl_xb_pg_init(const WlXbMemConfig *cfg, uint32_t frames);
// Exception-safe (the Wii's DSI handler: no locks, no I/O, no FP): a frame for page `p`, which has
// none and no slot: a free one, or one a clean page not used lately gives back (a short look of the
// clock). Its bytes are not set. `keep` (a page + 1, or 0) is not taken. 0 when neither is at hand.
uint32_t wl_xb_pg_frame_fast(uint32_t p, uint32_t keep);
// Normal context, the guest lock held: page `p` gets a frame with its contents (zero, or read back
// from the swap file or its file), writing changed pages out first when it must; not mapped. WL_OK,
// WL_ERR_NOMEM (every frame is pinned, or changed with no swap file to write it to), WL_ERR_IO (the
// swap file or the file failed), WL_ERR_STATE (the page is in a batch's write: a fault inside the
// paging code). A page another thread reads back (wl_xb_pg_touch) is waited for. The guest lock is
// kept throughout (the kernel's callers: a pin, a forget).
WlResult wl_xb_pg_fault(uint32_t p, uint32_t keep);
// The same for a thread's own touch of the page (the Wii's DSI, the host's fault): a read back
// gives the guest lock up while the card works (wl_xb_block_begin), as a thread waits in its I/O, so
// the tables may have changed when it returns (the caller looks at its EA again). The page is in
// transit meanwhile: IO, its frame its own, and a thread that meets it waits for the read.
WlResult wl_xb_pg_touch(uint32_t p, uint32_t keep);
// The pages' contents are no longer wanted: unmapped, frames and slots back, flags cleared.
void wl_xb_pg_release(uint32_t p, uint32_t pages);
// The pages' bytes are about to be overwritten whole (a file read into them): a swapped page forgets
// its copy in the swap file, so that the touch that follows zero-fills it instead of reading it back.
// Resident pages are left as they are.
void wl_xb_pg_discard(uint32_t p, uint32_t pages);
// File copies (mem.h, wl_xb_file_pages): the source number of an open file (1..; 0: none to spare, or
// no swap file to read its pages back into when they are forgotten).
uint32_t wl_xb_pg_source(struct WlPlatformFile *file);
// Page `p` holds the bytes of `source` from `offset` on, just copied there whole: while it stays
// clean its frame goes back with nothing written and a touch reads it from the file. Normal context,
// lock held.
void wl_xb_pg_filed(uint32_t p, uint32_t source, uint32_t offset);
// The pages holding bytes of `file` in [offset, offset + bytes) forget it: those without a frame are
// read back first (I/O), all of them are dirty. The whole file (0, UINT64_MAX): its source is free.
WlResult wl_xb_pg_forget(struct WlPlatformFile *file, uint64_t offset, uint64_t bytes);
// The user page in physical page `from` moves to physical page `to` (free): its frame, slot and
// flags go with it. Both are unmapped.
void wl_xb_pg_move(uint32_t from, uint32_t to);
// Pins (with a frame now: normal context, lock held) or unpins page `p`.
WlResult wl_xb_pg_pin(uint32_t p, bool pin);
// A diagnostic (it reads every frame): the resident pages whose bytes are all zero, changed and not.
void wl_xb_pg_zero_census(uint32_t *dirty_zero, uint32_t *clean_zero);
// The paging fields of the statistics.
void wl_xb_pg_stats(WlXbMemStats *out);
// The write watch over pages [p, p + pages) (mem.h, wl_xb_phys_watch): armed, its stamp (0 when the
// MMU cannot see the stores to one of them); whether one was written since `stamp` (re-armed as it
// is looked at). Lock held; no I/O, the pages are not touched.
uint32_t wl_xb_pg_watch(uint32_t p, uint32_t pages);
bool wl_xb_pg_written(uint32_t p, uint32_t pages, uint32_t stamp);
// The same, and on a false answer *kept the generation it holds at and *bits the range's region
// bits (mem.h, wl_xb_phys_written_kept), *kept 0 when it is not kept (a page of the range left open,
// the generation moved during the look, "oldwatch").
bool wl_xb_pg_written_kept(uint32_t p, uint32_t pages, uint32_t stamp, uint32_t *kept, uint32_t *bits);
// The generation's words when answers are kept (paging on, not "oldwatch"), else NULL.
const uint32_t *wl_xb_pg_gen(void);
// Pages [p, p + pages) were converted (mem.h, wl_xb_phys_converted): the clean file copies among them
// give their frames back first, oldest conversion first. Lock held; no I/O.
void wl_xb_pg_converted(uint32_t p, uint32_t pages);

// A page packed small (page_pack.c): its 4 KB in at most `cap` bytes of `dst`, their count (0: it
// does not fit); unpacked back into 4 KB (false: the bytes are not a packed page). One packer at a
// time (the MMU lock: its table is static); exception-safe.
size_t wl_xb_page_pack(const uint8_t *src, uint8_t *dst, size_t cap);
bool wl_xb_page_unpack(const uint8_t *src, size_t n, uint8_t *dst);

// The backend's MMU, for the core. On the Wii they run in exception context too: no locks, no I/O.
// The R and C bits of `p`'s live mappings into its flags (WL_XB_PG_REF, WL_XB_PG_DIRTY); with
// `clear_ref`, the mappings' R bits cleared too, so that the next use sets them again.
void wl_xb_mmu_harvest(uint32_t p, bool clear_ref);
// Every mapping of `p` gone (both EAs), its R and C bits harvested into its flags first.
void wl_xb_mmu_unmap(uint32_t p);
// The host pointer of frame `f`, which page `p` holds. With WL_XB_PG_NO_PAGE (once, at the paging
// core's start: frames it keeps out of the pages, for the page cache): the frame's own memory (the
// Wii's pools), or memory set aside for it where frames are tied to pages (the host).
uint8_t *wl_xb_mmu_frame_ptr(uint32_t p, uint32_t f);
#define WL_XB_PG_NO_PAGE 0xFFFFFFFFu
// Frame `f` was given to page `p` with nothing in it yet: zero it.
void wl_xb_mmu_frame_zero(uint32_t p, uint32_t f);
// Page `p` gives frame `f` back (unmapped): the host memory behind it may go.
void wl_xb_mmu_frame_drop(uint32_t p, uint32_t f);
// Frames [first, first + count) leave the paging for good (frame_loan.h, after wl_xb_pg_retire): the Wii's page
// table searched whole for a PTE still mapping one (dropped, and logged: the paging should have left none) and the
// TLB invalidated whole. Returns the PTEs found (0 on the host, whose frames are its pages').
uint32_t wl_xb_mmu_frames_unmap_all(uint32_t first, uint32_t count);
// Frame `f` goes from page `from` to page `to`, both unmapped (wl_xb_pg_move): a backend whose
// frames are tied to pages (the host's) moves the bytes.
void wl_xb_mmu_frame_move(uint32_t from, uint32_t to, uint32_t f);
// Page `p`'s stores from now on are seen: a C bit its mappings have is harvested (the page seen
// written: wl_xb_pg_wrote) and cleared, so that the next store sets it again. false when the MMU
// cannot see the page's stores (no C bits; the host keeps a pinned page open).
bool wl_xb_mmu_watch(uint32_t p);
// The write watch's look at page `p` (wl_xb_pg_written), the MMU lock held: as wl_xb_mmu_watch, a C
// bit harvested (wl_xb_pg_wrote) and cleared; WL_XB_MMU_BLIND when its stores cannot be seen, and
// WL_XB_MMU_SEALED when no mapping of it is left that lets a store through unseen (its next touch
// faults). With `seal`, a mapping not used since the last look may go (the Wii: a PTE with R clear;
// R cleared on the others, so that the next look sees whether they were used).
#define WL_XB_MMU_BLIND 0x1u
#define WL_XB_MMU_SEALED 0x2u
uint32_t wl_xb_mmu_look(uint32_t p, bool seal);
// Page `p` was pinned and has its frame: map it wherever a fault must not be needed (the host maps
// both EAs read-write; the Wii's fast path maps a resident page without I/O, so nothing).
void wl_xb_mmu_pinned(uint32_t p);
// The page census (page_census.h): `p`'s EAs closed so that its next touch faults again, its flags left
// alone (a backend that cannot: nothing).
void wl_xb_mmu_census_close(uint32_t p);
// Keeps the fault path of another thread out of the core's tables for a few lines (the Wii:
// interrupts off; the host: nothing, only the guest lock's holder faults on pages that are not
// pinned, and pinned pages stay mapped).
uint32_t wl_xb_mmu_lock(void);
void wl_xb_mmu_unlock(uint32_t level);
// The interrupts-off span meter (the Wii's backend): spans of the MMU lock (the outermost section)
// and of the fault's frame look in exception context, in time-base ticks (wl_xb_pg_span_clock: the
// ticks a millisecond, once). The longest and those over 100 us go to WlXbMemStats. Interrupts off.
#define WL_XB_SPAN_LOCK 0u
#define WL_XB_SPAN_FAULT 1u
#define WL_XB_SPAN_KINDS 2u
void wl_xb_pg_span_clock(uint32_t ticks_per_ms);
// The backend's clock in the span meter's ticks (the Wii: the time base's low word; the host: microseconds), for
// the page cache's pack time. Integer only, any context (the fault's exception context packs).
uint32_t wl_xb_mmu_ticks(void);
// In the fault's exception context: whether the slow path may take this fault (the interrupted
// code holds the guest lock and had interrupts on: wl_xb_dsi_slow's conditions). The host: true
// (its fault handler gets there only with the lock).
bool wl_xb_mmu_fault_may_wait(void);
void wl_xb_pg_span(uint32_t ticks, uint32_t kind);
