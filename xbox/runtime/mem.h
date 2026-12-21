// SPDX-License-Identifier: MIT
// Guest memory of a recompiled Xbox title: the x86's little-endian bytes behind the generated
// code's XBOX_PTR, the guest-physical page model, the allocators the kernel builds on, and the
// accessors runtime code reads guest memory with.
//
// Addresses. A guest virtual address (VA, what the title's pointers hold) becomes a host
// effective address (EA) by WL_XB_EA: user space 0x0xxxxxxx keeps its value, the contiguous
// window 0x8xxxxxxx and its tiled alias 0xFxxxxxxx (with the devices above 0xFC000000) land at
// 0x1xxxxxxx. The host pointer is the EA plus g_xbox_mem_offset (the base of a 512 MB
// reservation on the host and ppc-be; 0 on the Wii, where the EA is the address the MMU
// translates through the page table).
//
// Pages. Guest RAM is ram_bytes of guest-physical pages (64 MB retail). Every committed user page
// (the XBE image, stacks, NtAllocateVirtualMemory) is backed by a physical page from the same
// allocator the contiguous allocations use, and the window VA 0x80000000|P shows physical page P
// whether it is allocated or not (as the console's RAM does). A host frame backs a physical page
// on its first touch, zero-filled, and both EAs of the page reach the same frame. A user VA that is
// not committed, or a window address past the RAM, faults: a guest crash. Device addresses fault
// too, and are emulated (mmio.h).
//
// Demand paging. Where the frames are fewer than the pages a title touches (the Wii: ~33 MB of
// frames for 64 MB of guest RAM), a page's frame is taken back when none is free: a clock over the
// frames, with the MMU's referenced bits, picks a page not used lately, preferring one with
// nothing to write; a changed page goes to the swap file first, in batches, and comes back from it
// on its next touch. Pinned pages (wl_xb_mem_pin) keep their frames. Any access may fault and wait
// for the swap file, so guest memory is touched only with the guest lock held, pinned pages aside
// (xbox/runtime/README.md, "Demand paging").
//
// All functions here run with the guest lock held (thread.h) unless they say otherwise.
#pragma once

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

// ---- Address transform -------------------------------------------------------------------------

#define WL_XB_EA(va) ((((uint32_t)(va)) & 0x0FFFFFFFu) | ((((uint32_t)(va)) >> 3) & 0x10000000u))
#define WL_XB_EA_SPAN 0x20000000u     // EAs 0..0x1FFFFFFF: the host reservation
#define WL_XB_PAGE 4096u
#define WL_XB_PAGE_SHIFT 12u
#define WL_XB_USER_LIMIT 0x10000000u  // user VAs live below this (above it they alias low EAs)
#define WL_XB_WINDOW 0x80000000u      // VA of physical address 0 (the contiguous window)
#define WL_XB_TILED 0xF0000000u       // the write-combined alias of the window: the same EAs
#define WL_XB_EA_WINDOW 0x10000000u   // EA of physical address 0
#define WL_XB_MMIO_BASE 0xFC000000u   // guest VAs from here up are devices (EA 0x1C000000 up)
#define WL_XB_EA_MMIO 0x1C000000u

#if defined(__wii__)
#define WL_XB_HOST_BASE ((uintptr_t)0)
#else
extern ptrdiff_t g_xbox_mem_offset; // the generated code's name for the host base (regs.c)
#define WL_XB_HOST_BASE ((uintptr_t)g_xbox_mem_offset)
#endif

// The host pointer of a guest VA (no check: the access faults where the guest's would).
static inline void *wl_xb_ptr(uint32_t va) {
    return (void *)(WL_XB_HOST_BASE + (uintptr_t)WL_XB_EA(va));
}
// The host pointer of guest-physical bytes (through the window).
static inline void *wl_xb_phys_ptr(uint32_t phys) {
    return (void *)(WL_XB_HOST_BASE + (uintptr_t)WL_XB_EA_WINDOW + (uintptr_t)phys);
}
// The guest VA an EA came from: user space as it is, the window as 0x80000000|P, devices as
// 0xFC000000 up. (0xF0000000|P aliases the window and is reported as the window.)
uint32_t wl_xb_ea_to_va(uint32_t ea);

// ---- Little-endian accessors for runtime code ------------------------------------------------
// Byte order is the guest's on every host. Unaligned addresses are fine. Never cast guest bytes
// to a host struct: read fields with these.

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define WL_XB_LE16(v) __builtin_bswap16(v)
#define WL_XB_LE32(v) __builtin_bswap32(v)
#define WL_XB_LE64(v) __builtin_bswap64(v)
#else
#define WL_XB_LE16(v) (v)
#define WL_XB_LE32(v) (v)
#define WL_XB_LE64(v) (v)
#endif

static inline uint8_t wl_xb_rd8(uint32_t va) {
    return *(const volatile uint8_t *)wl_xb_ptr(va);
}
// An aligned access is one volatile load or store of its width: a device's register (the MMIO
// window faults and is emulated) must see one access, which a memcpy does not promise (the
// compiler may split it into bytes, or newlib's memcpy use string moves the fault decoder refuses).
static inline uint16_t wl_xb_rd16(uint32_t va) {
    uint16_t v;
    if ((va & 1u) == 0) {
        v = *(const volatile uint16_t *)wl_xb_ptr(va);
    } else {
        __builtin_memcpy(&v, wl_xb_ptr(va), 2);
    }
    return WL_XB_LE16(v);
}
static inline uint32_t wl_xb_rd32(uint32_t va) {
    uint32_t v;
    if ((va & 3u) == 0) {
        v = *(const volatile uint32_t *)wl_xb_ptr(va);
    } else {
        __builtin_memcpy(&v, wl_xb_ptr(va), 4);
    }
    return WL_XB_LE32(v);
}
static inline uint64_t wl_xb_rd64(uint32_t va) {
    return (uint64_t)wl_xb_rd32(va) | ((uint64_t)wl_xb_rd32(va + 4u) << 32);
}
static inline void wl_xb_wr8(uint32_t va, uint8_t v) {
    *(volatile uint8_t *)wl_xb_ptr(va) = v;
}
static inline void wl_xb_wr16(uint32_t va, uint16_t v) {
    v = WL_XB_LE16(v);
    if ((va & 1u) == 0) {
        *(volatile uint16_t *)wl_xb_ptr(va) = v;
    } else {
        __builtin_memcpy(wl_xb_ptr(va), &v, 2);
    }
}
static inline void wl_xb_wr32(uint32_t va, uint32_t v) {
    v = WL_XB_LE32(v);
    if ((va & 3u) == 0) {
        *(volatile uint32_t *)wl_xb_ptr(va) = v;
    } else {
        __builtin_memcpy(wl_xb_ptr(va), &v, 4);
    }
}
static inline void wl_xb_wr64(uint32_t va, uint64_t v) {
    wl_xb_wr32(va, (uint32_t)v);
    wl_xb_wr32(va + 4u, (uint32_t)(v >> 32));
}
static inline float wl_xb_rdf(uint32_t va) {
    uint32_t b = wl_xb_rd32(va);
    float f;
    __builtin_memcpy(&f, &b, 4);
    return f;
}
static inline void wl_xb_wrf(uint32_t va, float f) {
    uint32_t b;
    __builtin_memcpy(&b, &f, 4);
    wl_xb_wr32(va, b);
}
// An aligned 32-bit store that another thread may read at the same time (KeTickCount).
static inline void wl_xb_wr32_atomic(uint32_t va, uint32_t v) {
    *(volatile uint32_t *)wl_xb_ptr(va) = WL_XB_LE32(v);
}

// Bytes between host memory and guest memory (memcpy semantics; the ranges may cross pages).
void wl_xb_copy_in(uint32_t va, const void *src, uint32_t n);
void wl_xb_copy_out(void *dst, uint32_t va, uint32_t n);
void wl_xb_fill(uint32_t va, uint8_t byte, uint32_t n);
// Host bytes that may lie in guest memory (a host pointer into it, as a device reads guest memory)
// written to a file through a bounce buffer: with paging, the OS's write of a page without a frame
// fails (EFAULT, or a DMA of the wrong bytes on the Wii) where a load by code faults it in. The
// platform's write status (WL_OK when every byte went).
struct WlPlatformFile;
WlResult wl_xb_file_write(struct WlPlatformFile *file, const void *data, uint32_t bytes);
// File-backed pages. A file read put the bytes of `file` from `offset` on at [va, va + n) (with
// wl_xb_copy_in, just before): each whole page among them remembers its file and offset, so that
// while it stays unchanged its frame goes back with nothing written, and a touch reads it from the
// file again. The caller keeps the file open and its bytes as they are while pages remember them:
// before a write to it, a change of its size or its close (by any handle), wl_xb_file_forget. Only
// with paging and a swap file; bytes past 4 GB are not remembered.
void wl_xb_file_pages(uint32_t va, uint32_t n, struct WlPlatformFile *file, uint64_t offset);
// The pages remembering bytes of `file` in [offset, offset + bytes) forget them (UINT64_MAX: to its
// end): those without a frame are read back from the file first. WL_OK, or the read's failure (the
// page's bytes are lost: logged).
WlResult wl_xb_file_forget(struct WlPlatformFile *file, uint64_t offset, uint64_t bytes);
// A guest NUL-terminated string into `dst` (at most cap - 1 bytes, always terminated); the length
// copied. Stops at the first byte of an address that is not valid guest memory.
uint32_t wl_xb_read_cstr(uint32_t va, char *dst, uint32_t cap);

// Whether [va, va + n) is guest memory a kernel call may touch: committed user pages, or the
// window inside the RAM. (A device range is not.) The kernel checks the buffers it is handed with
// it, so a bad guest pointer is a status code, not a host crash. The common cases are inline, a few
// instructions where it is called: a range inside one user page found committed lately (the kernel
// checks every argument so: 2.4% of Halo's airlock fight on the Wii before the memo), and a range
// inside the RAM's window (a title may keep its objects there, and a level runner check every
// field it reads: 1.4% of d40 in Dolphin as a call). The rest goes to wl_xb_range_ok_slow, the
// whole check, which answers every range alike.
bool wl_xb_range_ok_slow(uint32_t va, uint32_t n);
// (mem.c's: user pages page_ok found committed lately, direct-mapped by page number, the page + 1
// or 0; only a decommit makes a committed page fail, and it empties them. The window's bytes from
// 0x80000000 once guest memory is ready, 0 before.)
#define WL_XB_OK_PAGES 16u
extern uint32_t g_xb_ok_pages[WL_XB_OK_PAGES];
extern uint32_t g_xb_window_bytes;
static inline bool wl_xb_range_ok(uint32_t va, uint32_t n) {
    uint32_t vp = va >> WL_XB_PAGE_SHIFT;
    // n - 1 below the bytes left in va's page: n is not 0, and the range neither wraps nor crosses a page
    if (va < WL_XB_USER_LIMIT && n - 1u < WL_XB_PAGE - (va & (WL_XB_PAGE - 1u)) &&
        g_xb_ok_pages[vp & (WL_XB_OK_PAGES - 1u)] == vp + 1u) {
        return true;
    }
    // va's offset in the window below its RAM's bytes (so va is 0x80000000 up, and guest memory is
    // ready), and n - 1 below the bytes left (n is not 0, and the range ends in that RAM)
    uint32_t off = va - WL_XB_WINDOW;
    if (off < g_xb_window_bytes && n - 1u < g_xb_window_bytes - off) {
        return true;
    }
    return wl_xb_range_ok_slow(va, n);
}

// ---- Set-up ----------------------------------------------------------------------------------

typedef struct {
    void *base;     // 4 KB aligned host memory the Wii's frames come from (cached MEM1 or MEM2)
    uint32_t bytes; // a multiple of 4 KB
} WlXbFramePool;

#define WL_XB_MAX_FRAME_POOLS 4u

typedef struct {
    uint32_t ram_bytes;          // guest-physical RAM: 64 MB (retail), 128 MB (a debug kit); 4 MB steps
    uint32_t reserved_low_bytes; // physical bytes from 0 never handed out (the retail kernel's own
                                 // pages; titles pin buffers right above it): 0x60000 by default
    uint32_t gpu_instance_bytes; // physical bytes at the top kept for MmClaimGpuInstanceMemory: 64 KB
    // Wii only: where the frames come from, and the hashed page table's size (64 KB..1 MB, a power
    // of two; the table is a cache of the page tables here, so a smaller one only costs reloads).
    WlXbFramePool frame_pools[WL_XB_MAX_FRAME_POOLS];
    uint32_t htab_bytes;
    // The host and ppc-be: 0 lets the OS back every page (no paging); otherwise only this many
    // bytes of frames, paged as the Wii pages (the same clock and swap file, through SIGSEGV and
    // mprotect), to run a title or a test at the Wii's size. A multiple of 4 KB, 64 KB at least.
    uint32_t frame_limit_bytes;
    // The swap file changed pages go to when the frames run out: a wl/platform path
    // ("sd:/xbox/<title>/hdd/pagefile.sys"), grown to `swap_bytes` (0: the RAM's size) when it is
    // smaller, and reused. NULL or "": none; then only pages with nothing to write can give their
    // frames back, and when none is left a touch that needs a frame is a guest crash, as before.
    const char *swap_path;
    uint32_t swap_bytes;
    // The compressed page cache's share of the frames, in bytes (paging only): pages that give their
    // frames back with a copy elsewhere (their file, the swap file) are kept packed in it too, so that
    // a touch soon after unpacks them instead of reading the card. At most a quarter of the frames;
    // 0: none (wl_xb_mem_config_default: a console run's 853 frames held 864 hits for 1.15 s of packing,
    // and as the guest's frames they cut evictions by an eighth); WL_XB_PAGE_CACHE_AUTO: a twelfth of a pool
    // of 16 MB or more, none for a smaller one. The host's WL_XB_PAGE_CACHE_KB, when set, overrides it.
    uint32_t page_cache_bytes;
    // Pages converted by a device (wl_xb_phys_converted) go no sooner than others: the clock alone
    // (as before 2026-10-17; the title folder's "notexfirst", WL_XB_TEXFIRST=0 on the host).
    bool converted_ordinary;
    // Of the converted pages, only a file's clean copies go first, as before 2026-11-06, rather than any page not
    // stored to since its conversion (a changed one written out first: paging.c; the title folder's "texfirstold",
    // WL_XB_TEXFIRSTOLD=1 on the host).
    bool texfirst_old;
    // Wii only: a page's PTE is looked for in its whole group, as before 2026-10-18, not first in
    // the slot it was put in (the title folder's "ptescan").
    bool pte_scan;
    // The write watch looks at every page of a range through the MMU, as before 2026-10-19, rather
    // than at the pages' write epochs and only at the pages still mapped (the title folder's
    // "oldwatch", WL_XB_OLDWATCH=1 on the host).
    bool old_watch;
    // Paging: a clean page's packing for the page cache runs where the page goes, inside the MMU
    // lock or the fault's exception context (interrupts off), as before 2026-10-27, rather than
    // after the lock section with interrupts on (the title folder's "packirqoff", WL_XB_PACKIRQOFF=1
    // on the host).
    bool pack_irq_off;
    // Paging: no integrity check (paging.c, "The integrity check": a hash of each page's bytes when it
    // loses its frame, compared with the bytes it gets back and, on the Wii, with its old frame's when
    // that frame is used again; the title folder's "pagecheckoff", WL_XB_PAGECHECKOFF=1 on the host).
    bool page_check_off;
    // Paging: the dirty pages the clock passes unused are written and stay clean, rather than left
    // for when no clean page is found, as before 2026-11-06 (paging.c, "Laundering"; the title
    // folder's "launderold", WL_XB_LAUNDEROLD=1 on the host).
    bool launder_old;
    // Paging: frames leaving the paging (frame_loan.h's wl_xb_pg_retire: the heap's loan, the shot reserve) as
    // before 2026-11-06: a pinned page in the run refuses it, and a try that is refused has taken the frames of
    // the clean pages before the refusal all the same (the title folder's "frameretireold",
    // WL_XB_FRAMERETIREOLD=1 on the host). Since, a try looks first and is refused before any page goes, and a
    // pinned page is moved.
    bool retire_old;
    // Where the guest memory's own tables go (the core's, the paging's, the Wii's PTE hints): an
    // arena of `tables_bytes` the caller had (32-byte aligned; on the Wii, MEM1, the faster memory:
    // RVL Programming Primer 6.1.3 p.89), each table zeroed and taken in turn; what does not fit,
    // and everything when `tables_arena` is NULL, from the heap as before (the title folder's
    // "tablesmem2"). wl_xb_mem_tables_used says what it took.
    void *tables_arena;
    uint32_t tables_bytes;
    // Wii only: the hashed page table's memory (`htab_bytes`, aligned to its size: SDR1's rule), had
    // by the caller (MEM1: each TLB miss's table search reads it); NULL: from the heap.
    void *htab_block;
    // Protection as the XDK's Memory Management section has it (VirtualProtect/VirtualAlloc:
    // PAGE_READONLY stores, PAGE_NOACCESS touches and PAGE_GUARD's one-shot alarm): the Wii's MMU
    // keeps read-only pages read-only, sends no-access and guard pages to the DSI path, and counts
    // each departure (wl_xb_prot_stats); `prot_crash` makes a departure a guest crash report
    // instead of letting the access through. `prot_old`: every page read-write, as before
    // 2026-10-27 (the title folder's "protold"; protection still recorded and counted).
    bool prot_old;
    bool prot_crash;
} WlXbMemConfig;
#define WL_XB_PAGE_CACHE_AUTO 0xFFFFFFFFu

// The defaults above (no frame pools: the Wii's caller adds them).
void wl_xb_mem_config_default(WlXbMemConfig *cfg);

// An upper bound of what wl_xb_mem_init takes for its tables (WlXbMemConfig.tables_arena) with
// `cfg`'s RAM size and at most `frames` frames; and, after it, what they took of the arena and
// what went to the heap instead.
uint32_t wl_xb_mem_tables_estimate(const WlXbMemConfig *cfg, uint32_t frames);
void wl_xb_mem_tables_used(uint32_t *in_arena, uint32_t *outside);

// Reserves the address space (host, ppc-be) or programs the MMU (the Wii: page table, segment
// registers 0 and 1, the DSI handler), and sets g_xbox_mem_offset. Once per process.
// WL_ERR_STATE when already up, WL_ERR_ARG for a bad configuration, WL_ERR_NOMEM when the
// reservation or the table cannot be had, WL_ERR_UNSUPPORTED where neither backend exists.
WlResult wl_xb_mem_init(const WlXbMemConfig *cfg);
bool wl_xb_mem_ready(void);
uint32_t wl_xb_ram_bytes(void);

// ---- Physical pages --------------------------------------------------------------------------

// Contiguous physical bytes inside [lowest, highest] (inclusive, as MmAllocateContiguousMemoryEx
// takes them), aligned to `align` (0 or a power of two, at least a page), searched from the top
// down as the console's allocator does. A range that only user pages occupy is had anyway: the
// user pages move elsewhere (their contents and VAs stay; MmGetPhysicalAddress changes), which
// is what lets a title pin a buffer at a fixed physical address after its image is loaded. The
// memory is zero. `*out` is the physical address. WL_ERR_NOMEM when it cannot be had.
WlResult wl_xb_phys_alloc(uint32_t bytes, uint32_t lowest, uint32_t highest, uint32_t align, uint32_t *out);
// Frees an allocation by its first physical address (the size is remembered). WL_ERR_ARG when
// `phys` does not start one.
WlResult wl_xb_phys_free(uint32_t phys);
// Locks (or unlocks) the physical page at `phys` (MmLockUnlockBufferPages, MmLockUnlockPhysicalPage):
// a page with locks is never moved to make room for a contiguous allocation. Counted, up to 65535
// (DirectSound locks its buffers' pages often); a freed page loses its locks.
WlResult wl_xb_phys_lock(uint32_t phys, bool lock);
uint32_t wl_xb_phys_lock_count(uint32_t phys);
// The size of the allocation starting at `phys`, 0 when none does.
uint32_t wl_xb_phys_size(uint32_t phys);
// Physical pages in use (all kinds) and free.
void wl_xb_phys_usage(uint32_t *used_pages, uint32_t *free_pages);

// ---- User virtual memory (below WL_XB_USER_LIMIT) --------------------------------------------

// PAGE_* values (XDK Memory Management, VirtualAlloc/VirtualProtect): READONLY, EXECUTE and
// EXECUTE_READ let reads through and make a store an access violation; NOACCESS refuses every
// touch; GUARD, a modifier, raises STATUS_GUARD_PAGE at the first touch and goes, leaving the
// protection under it (not with NOACCESS); NOCACHE and WRITECOMBINE are caching modifiers (the
// Wii's guest RAM is cached whatever they say). The window (contiguous memory) keeps PAGE_READONLY
// (recorded per physical page; the old protection a protect returns stays PAGE_READWRITE) and
// nothing else.
#define WL_XB_PROT_NOACCESS 0x01u
#define WL_XB_PROT_READONLY 0x02u
#define WL_XB_PROT_READWRITE 0x04u
#define WL_XB_PROT_WRITECOPY 0x08u
#define WL_XB_PROT_EXECUTE 0x10u
#define WL_XB_PROT_EXECUTE_READ 0x20u
#define WL_XB_PROT_EXECUTE_READWRITE 0x40u
#define WL_XB_PROT_EXECUTE_WRITECOPY 0x80u
#define WL_XB_PROT_GUARD 0x100u
#define WL_XB_PROT_NOCACHE 0x200u
#define WL_XB_PROT_WRITECOMBINE 0x400u

// What a protection value lets through.
typedef enum {
    WL_XB_ACCESS_RW = 0, // reads and stores
    WL_XB_ACCESS_RO,     // reads; a store is an access violation
    WL_XB_ACCESS_NONE,   // nothing: any touch is an access violation
    WL_XB_ACCESS_GUARD,  // the first touch raises STATUS_GUARD_PAGE (then the protection under it)
} WlXbAccess;

static inline WlXbAccess wl_xb_prot_access(uint32_t protect) {
    if ((protect & WL_XB_PROT_GUARD) != 0) {
        return WL_XB_ACCESS_GUARD;
    }
    uint32_t base = protect & 0xFFu;
    if (base == WL_XB_PROT_NOACCESS) {
        return WL_XB_ACCESS_NONE;
    }
    return base == WL_XB_PROT_READONLY || base == WL_XB_PROT_EXECUTE || base == WL_XB_PROT_EXECUTE_READ
               ? WL_XB_ACCESS_RO
               : WL_XB_ACCESS_RW;
}

// The protection census: committed user pages by what their protection lets through and by caching
// modifier (now), the requests that asked for something other than read-write (commits and
// protects of user pages; protects of the window, which stays read-write), and the touches the
// Wii's MMU caught (stores to read-only pages, touches of no-access pages, guard pages' first
// touches), the first WL_XB_PROT_FIRSTS of them recorded.
#define WL_XB_PROT_FIRSTS 4u
typedef struct {
    uint32_t ro_pages, none_pages, guard_pages, nocache_pages, wc_pages, window_ro_pages;
    uint32_t requests, window_requests;
    uint32_t ro_stores, none_touches, guard_hits;
    uint32_t firsts;
    struct {
        uint32_t va, pc;
        uint8_t access; // WlXbAccess
        bool store;
    } first[WL_XB_PROT_FIRSTS];
} WlXbProtStats;
void wl_xb_prot_stats(WlXbProtStats *out);
// The census in one line ("protection: ..."): the irq service's status, once a minute.
void wl_xb_prot_log(void);
#define WL_XB_VA_GRANULE 0x10000u          // reservations start on 64 KB

// Reserves [*va, *va + bytes) (page granular; `*va` 0: the lowest free 64 KB-aligned range from
// `lowest_va` up, written back). WL_ERR_RANGE when a fixed range is taken or out of user space,
// WL_ERR_NOMEM when no free range is big enough.
WlResult wl_xb_va_reserve(uint32_t *va, uint32_t bytes, uint32_t lowest_va, uint32_t protect);
// Commits the pages of [va, va + bytes) inside a reservation (each gets a physical page; already
// committed ones keep theirs). New pages are zero. WL_ERR_RANGE outside a reservation,
// WL_ERR_NOMEM when the RAM is exhausted (what was committed stays).
WlResult wl_xb_va_commit(uint32_t va, uint32_t bytes, uint32_t protect);
// Decommits pages (their physical pages are freed; the range stays reserved).
WlResult wl_xb_va_decommit(uint32_t va, uint32_t bytes);
// Releases the reservation that starts at `va` (decommitting what is committed). `*bytes` gets
// its size. WL_ERR_RANGE when no reservation starts there.
WlResult wl_xb_va_release(uint32_t va, uint32_t *bytes);
// Reserve and commit in one: what loaders and stacks want. `*va` as in wl_xb_va_reserve.
WlResult wl_xb_va_alloc(uint32_t *va, uint32_t bytes, uint32_t lowest_va, uint32_t protect);

typedef struct {
    uint32_t base;            // the page's region: a run of pages in the same state
    uint32_t size;
    uint32_t allocation_base; // the reservation's start (0 when free)
    uint32_t allocation_protect;
    uint32_t protect;         // of the committed pages; 0 when not committed
    uint32_t state;           // 0x1000 committed, 0x2000 reserved, 0x10000 free (MEM_*)
} WlXbVaInfo;
// What NtQueryVirtualMemory reports for `va` (user space; window and device VAs too, as committed
// or free). WL_ERR_RANGE above the user limit when it is not the window.
WlResult wl_xb_va_query(uint32_t va, WlXbVaInfo *out);
// Records a protection for committed pages (MmSetAddressProtect; the mapping stays read-write).
WlResult wl_xb_va_protect(uint32_t va, uint32_t bytes, uint32_t protect, uint32_t *old_protect);

// The physical address behind a VA (MmGetPhysicalAddress): a window or tiled VA by its offset, a
// committed user VA through its page. false (and 0) when it has none.
bool wl_xb_va_to_phys(uint32_t va, uint32_t *phys);

// The title says the bytes of [va, va + bytes) are dead (a buffer it will write again before it reads
// it, or never read): each whole page in it gives back its frame and its swap slot or file copy and
// reads zero from now on (a page that only zero is in costs nothing until it is written), so an
// eviction never writes it to the swap file. Window and user VAs; pinned and locked pages are left
// alone. `*held` (may be NULL) gets the pages that had a frame or a copy. WL_ERR_RANGE when the
// range wraps.
WlResult wl_xb_va_discard(uint32_t va, uint32_t bytes, uint32_t *held);

// ---- Pinned pages ------------------------------------------------------------------------------
// A pinned page gets its frame now and keeps it: the clock passes it by. For guest memory touched
// where a fault could not wait for the swap file: by a host thread without the guest lock (the
// service thread's KeTickCount), by a DMA, by code that must not fault. Pins do not nest; freeing
// the memory unpins it. WL_ERR_RANGE when part of the range is not guest RAM, WL_ERR_NOMEM when no
// frame can be had for it (a pin may not take more than half the frames).
WlResult wl_xb_mem_pin(uint32_t va, uint32_t bytes);
void wl_xb_mem_unpin(uint32_t va, uint32_t bytes);
// Whether the page of `va` has a frame now (diagnostics and tests; false for anything else).
bool wl_xb_mem_resident(uint32_t va);
// Copies `bytes` guest bytes at `va` (within one page) when its page is resident and not in swap
// I/O, without faulting: false otherwise. Diagnostics may call it without the guest lock (the
// freeze watch on the service thread); the bytes are the guest's (little-endian).
bool wl_xb_mem_peek(uint32_t va, void *dst, uint32_t bytes);

// ---- Write watch ---------------------------------------------------------------------------------
// Whether guest memory was written since a moment, from the MMU's changed bits rather than its
// bytes: for a cache of things made from guest memory (the GPU's converted textures), which then
// need not read or hash memory that did not change. Page granular (a store anywhere in a page
// counts), and a page freed or moved counts as written. Only where the guest is paged (the Wii's
// MMU with C bits; the host and ppc-be with a frame limit): elsewhere there is no stamp, and the
// caller compares the bytes.
// Arms the watch over guest-physical [phys, phys + bytes): a stamp (nonzero) for
// wl_xb_phys_written, or 0 when the stores to part of it cannot be seen. Touches no guest memory.
uint32_t wl_xb_phys_watch(uint32_t phys, uint32_t bytes);
// Whether part of [phys, phys + bytes) may have been written since `stamp` was had (true for 0).
bool wl_xb_phys_written(uint32_t phys, uint32_t bytes, uint32_t stamp);
// The same over [va, va + bytes) for a VA at or above WL_XB_USER_LIMIT, in one call: as wl_xb_phys_written at
// wl_xb_va_to_phys(va) when both ends are in one window region and the bytes between are its physical bytes, else
// true (as for a range that is not one physical range). For a VA below WL_XB_USER_LIMIT: true.
bool wl_xb_window_written(uint32_t va, uint32_t bytes, uint32_t stamp);
// Answers kept: a cache that asks about the same range and stamp at every use (the GPU's every draw) keeps a "not
// written" while the watch's generation stays for the range, and asks again only once it moved. The generation moves
// for a page when the page, left by a look with no mapping that lets a store through unseen, gets one, is freed or
// moved, when arming brings its old epoch up, and when a user VA it backed is given other pages; a few to a few dozen
// times a frame, where the device asks some thousands. The _kept looks answer as the others, and on a false answer
// set *kept to the generation it holds at (nonzero) and *bits to the range's region bits (32 bits, each for every
// 32nd 128 KB region of physical memory), or *kept 0 when it cannot be kept (a page of the range still has a mapping
// a store passes unseen; the generation moved during the look). wl_xb_watch_gen: the generation's 33 words (read them
// atomically; they only count up), NULL when no answer is kept (not paged, the title folder's "oldwatch"). An
// answer kept at generation k holds while word 0 reads k, and also while no word 1 + b of its bits reads past k
// (int32_t difference): word 0 read first (acquire), it then holds at word 0's value.
const uint32_t *wl_xb_watch_gen(void);
bool wl_xb_phys_written_kept(uint32_t phys, uint32_t bytes, uint32_t stamp, uint32_t *kept, uint32_t *bits);
bool wl_xb_window_written_kept(uint32_t va, uint32_t bytes, uint32_t stamp, uint32_t *kept, uint32_t *bits);
// [phys, phys + bytes) was just converted into a copy of the device's own (a texture under the
// watch): where the guest is paged, its pages are the first to give their frames back while they are
// not stored to (read again only when the copy is lost or they change; "texfirstold": only those that
// are clean copies of a file, read again from the file). Touches no guest memory.
void wl_xb_phys_converted(uint32_t phys, uint32_t bytes);

// ---- Diagnostics -------------------------------------------------------------------------------

// Why a paging transfer kept the guest lock (WlXbMemStats.io_held_why_*): inside a kernel call; inside a
// device's emulation whose model cannot be gated (wl_xb_mem_set_device_gate); the thread's own KPCR page;
// inside another give-up's own look at the IRQL; every transit record taken; the thread could not give it
// up (the deterministic mode, a raised IRQL, the service thread); the caller keeps it (a pin, a forget, a
// write's retry)
enum {
    WL_XB_HELD_KERNEL,
    WL_XB_HELD_DEVICE,
    WL_XB_HELD_KPCR,
    WL_XB_HELD_NESTED,
    WL_XB_HELD_TRANSITS,
    WL_XB_HELD_KEPT,
    WL_XB_HELD_CALLER,
    WL_XB_HELD_KINDS
};

// How a page lost its frame (WlXbMemStats.refaults_by): the clock took it clean; it was a converted page
// taken first (wl_xb_phys_converted); it was read ahead and never used; it was written to the swap file;
// it was found zero
enum { WL_XB_EVICT_CLOCK, WL_XB_EVICT_CONVERTED, WL_XB_EVICT_AHEAD, WL_XB_EVICT_WRITTEN, WL_XB_EVICT_ZERO, WL_XB_EVICT_KINDS };

// What the integrity check compared (WlXbMemStats.check_*): a page's bytes back by a zero fill, an unpack
// from the page cache, a read of the swap file, of its file, of its file as a page read ahead; a frame's
// bytes when it was used again after its page went (the Wii); a batch's page after its write (the frame
// against the bytes written)
enum {
    WL_XB_CHECK_ZERO,
    WL_XB_CHECK_CACHE,
    WL_XB_CHECK_SWAP,
    WL_XB_CHECK_FILE,
    WL_XB_CHECK_AHEAD,
    WL_XB_CHECK_REUSED,
    WL_XB_CHECK_WRITTEN,
    WL_XB_CHECK_KINDS
};

typedef struct {
    uint32_t ram_pages, used_pages;
    uint32_t user_pages, contig_pages, frames; // frames: physical pages with host memory behind them
    uint32_t relocations;                      // user pages moved for a pinned contiguous allocation
    uint32_t faults_resolved;                  // first touches (the Wii, or paging) / 0 (the OS does it)
    uint32_t pte_evictions;                    // page table entries reused (the Wii's hashed table)
    // Demand paging (0 where the OS backs every page)
    uint32_t frames_total, frames_free;        // the pool
    uint32_t pinned_pages;
    uint32_t evictions;                        // frames taken back from a page for another
    uint32_t clean_evictions;                  // of those, with nothing to write (zero, or in the swap file)
    uint32_t fast_evictions;                   // of those, in the fault's exception context (the Wii)
    uint32_t swap_ins, swap_outs, swap_writes; // pages read back, pages written, write calls (batches)
    uint32_t zero_outs;                        // evictions of changed pages found zero: nothing written
    uint32_t swap_ins_spared;                  // swapped pages a file read overwrote whole: not read back
    uint32_t file_copies;                      // pages a file read filled whole, kept as the file's copy
    uint32_t file_evictions;                   // of the clean evictions, file copies: nothing written
    uint32_t converted_evictions;              // of those, converted pages taken before the clock (wl_xb_phys_converted)
    uint32_t file_ins;                         // file copies read back from their file (reads)
    uint32_t file_ahead;                       // copies after them that came in the same read
    uint32_t file_forgets, file_forget_ins;    // copies forgotten (the file changed or closed); read back first
    uint64_t swap_read_bytes, swap_write_bytes;
    uint64_t swap_us;                          // time spent in paging's I/O (swap file and file copies)
    uint64_t io_held_us;                       // of it, with the guest lock held (no other thread ran)
    uint32_t io_held_max_us;                   // the longest such stretch
    uint32_t io_unlocked;                      // transfers made with the guest lock given up
    uint32_t transit_waits;                    // of those, pages another thread met and waited for
    // The transfers made with the lock held, by why it was kept (WL_XB_HELD_*): their time, their number
    uint64_t io_held_why_us[WL_XB_HELD_KINDS];
    uint32_t io_held_why_n[WL_XB_HELD_KINDS];
    uint32_t io_device_given_up;               // of the unlocked transfers, a device's (its model gated: mem.h)
    uint32_t swap_slots, swap_slots_used;      // the swap file's pages
    uint32_t zero_evictions;                   // of the clean evictions, pages with no copy: zero
    // Pages given a frame again after their frame was taken back (a diagnostic: how much of the
    // paging is the pool's size): in all, and those within one pool's worth of evictions of losing it
    // (refaults), by what their touch read: the swap file, their file, nothing (zero)
    uint32_t returns;
    uint32_t refaults_swap, refaults_file, refaults_zero;
    uint32_t ahead_unused;                     // pages read ahead that went again without being used
    // The refaults by how the page had lost its frame (WL_XB_EVICT_*)
    uint32_t refaults_by[WL_XB_EVICT_KINDS];
    uint32_t resident_dirty, resident_file;    // pages with frames now: changed; clean file copies
    // The compressed page cache (0 frames: none): its frames, the pages packed into it, those that
    // did not pack small enough (not tried again until they change), the touches it served (no read),
    // and its packed pages now and their bytes
    uint32_t zcache_frames, zcache_puts, zcache_raw, zcache_hits, zcache_pages;
    uint64_t zcache_bytes;
    // ... the faults on a page with a copy it did not hold (read from the swap file or the page's file instead; 0
    // with no cache), the packs tried (puts + raw, and those whose page went meanwhile), their time in all and the
    // longest (the backend's clock: the Wii's time base, the host's microseconds)
    uint32_t zcache_misses, zcache_packs, zcache_pack_max_us;
    uint64_t zcache_pack_us;
    uint32_t fast_packs;    // of the puts, packed in the fault's exception context (only "packirqoff")
    uint32_t packs_put_off; // faults the exception context left to the slow path for a page to pack
    // Interrupts-off spans the backend measured (the Wii; 0 elsewhere), by kind (WL_XB_SPAN_*): the
    // longest, those over the OS's 100 us, and all of them
    uint32_t irq_off_max_us[2], irq_off_over[2], irq_off_spans[2];
    // The integrity check (paging.c; 0 with "pagecheckoff"): pages hashed as they lost their frames;
    // by how a page's bytes came back or a frame was looked at again (WL_XB_CHECK_*), those compared
    // and those that differed
    uint32_t check_hashed;
    uint32_t check_compared[WL_XB_CHECK_KINDS], check_bad[WL_XB_CHECK_KINDS];
} WlXbMemStats;
void wl_xb_mem_stats(WlXbMemStats *out);

// A device whose model may be left with the guest lock given up while a fault in it reads a page back
// (the GPU: the others' accesses that would enter the model wait or queue, as for GX's waits). `begin`
// is called holding the lock, inside the device's emulation: true when the model is now gated (the
// lock may go); `end(given_up)` once the lock is back (or was kept after all). NULL: none. Off: the
// switch "devfaultlock" (wl_xb_mem_set_device_gate_off; WL_XB_DEVFAULTLOCK on the host).
void wl_xb_mem_set_device_gate(bool (*begin)(void), void (*end)(bool given_up));
void wl_xb_mem_set_device_gate_off(bool off);
// The paging transfers kept inside kernel calls, by the call's ordinal (the first 8 met, the last
// standing for the rest): "<ordinal> <ms> ms (<transfers>, <of them swap writes>)", comma separated,
// into `out`; its length.
size_t wl_xb_pg_kernel_held(char *out, size_t cap);
// A kernel call's guest bytes [va, va + n) brought in before the call uses them, the guest lock given
// up while the card works as for the thread's own touch (the page in transit meanwhile, others waiting
// on it): for a point of the call where its state lets the lock go (its own state not yet read, or
// already given up for the card). `fills`: the call overwrites the bytes (a file read): the pages they
// cover whole are not read back but drop their copies now (the call's own copies may split a page). Nothing in the deterministic mode, outside a kernel call, or with the switch
// "kernfaultlock" (wl_xb_mem_set_kernel_touch_off; WL_XB_KERNFAULTLOCK on the host): the call's
// accesses fault with the lock kept, as before. The pages brought in (a page may go again before the
// access: it then faults as before).
uint32_t wl_xb_pg_kernel_touch(uint32_t va, uint32_t n, bool fills);
// The evictions by how the page lost its frame (WL_XB_EVICT_*) and the share of each that came back
// within a pool's worth of evictions (a refault): "<how> <evictions> (<n>% back)", comma separated.
size_t wl_xb_pg_evictions_text(char *out, size_t cap);
// Every page given a frame again after it lost one (its return, a refault or not), since the start:
// by the evictions between the loss and the return, in frames (a pool larger by that many would have
// kept most of them: the clock is close to LRU), for the clock's and the other kinds' evictions and for
// the converted pages taken first; then by who brought it back (a guest thread's own code, a kernel call,
// a device's model, a read ahead, no guest thread holding the lock):
// "clock and the rest <256:n <512:n ... more:n; converted first ...; by guest n, kernel n, device n, ...".
size_t wl_xb_pg_returns_text(char *out, size_t cap);
// The frames taken out of the paging (wl_xb_pg_retire: the heap's loan given back, the shot reserve), since
// the start: "tries n, done n (n frames); refused: busy n, in I/O n, a fault's frame n, pinned n, no frame n;
// n pages evicted by refused tries, n pinned pages moved". Empty when nothing was tried.
size_t wl_xb_pg_retire_text(char *out, size_t cap);
// WlXbMemConfig.retire_old from now on (a test of the old rule's refusals; the guest lock held).
void wl_xb_mem_set_retire_old(bool old);
// The integrity check's status (paging.c): the line "status: page check: ..." and one line for each
// page found wrong since the last call (at most 8, then a count). The service thread's status, every
// 10 s (irq.c); nothing with the check off.
void wl_xb_pg_check_report(void);
void wl_xb_mem_set_kernel_touch_off(bool off);

// Watches the paging rate; the service thread calls it about once a second (lock not held). A
// swap-in rate above `swap_ins_per_s` (0: 128 a second, half a megabyte) is logged as thrashing,
// at most every 10 s.
void wl_xb_mem_watch(uint32_t swap_ins_per_s);
// WL_XB_PAGING_LOG set (a measuring aid): the paging counters in one line (the play harness, at each step).
void wl_xb_mem_counters_log(void);
// The compressed page cache's counters in one line (nothing without demand paging): its frames and what it holds,
// the hits and misses, the packs (put, raw) and their time in all and the longest:
//   <when>page cache 843 frames, holds 1650 pages (2900 KB): 3072 hits, 10657 misses; 51268 packs (48000 put,
//   3268 raw) in 2300 ms, longest 140 us
// `st`: the stats (NULL: read now); `when`: the line's start ("status: " every 10 s, irq.c; "at the run's end: "
// at the process's exit, thread.c). Info level.
void wl_xb_mem_page_cache_log(const WlXbMemStats *st, const char *when);

#ifdef __cplusplus
}
#endif
