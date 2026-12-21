// SPDX-License-Identifier: MIT
// Demand paging of guest memory (mem_internal.h): the pool's frames, the clock that takes them
// back and the swap file. Portable: the Wii's MMU backend (mem_wii.c) and the host's simulation of
// it (mem_posix.c with WlXbMemConfig.frame_limit_bytes) run this same code.
//
// A physical page is
//   - zero: no frame and no slot (never touched, freed, or its frame taken back while it was
//     zero); a touch gives it a zeroed frame;
//   - resident: a frame, mapped or not; DIRTY once it changed since its zero fill or its read back
//     (the MMU's C bits, harvested), REF when used since the clock last passed it (R bits);
//   - swapped: no frame, a slot: its bytes are in the swap file, and a touch reads them back;
//   - a file copy: no frame, its bytes are a file's (the slot field's FILE_SLOT bit, the file's
//     index in g_src and its offset in g_foff): a file read into guest memory filled it whole
//     (wl_xb_pg_filed), and a touch reads it from the file again.
// A resident page keeps its slot or its file copy while it stays clean, so its frame goes back for
// nothing; a dirty one gets a new slot when it is written out. A file's copies are forgotten
// (wl_xb_pg_forget) before its bytes change or it is closed: a resident page is marked dirty, a
// page without a frame read back first.
//
// The clock goes round the frames. A pinned page, or one in I/O, is passed by. The page's R bits
// are harvested and cleared, and a page used since the last round is passed too (its second
// chance). A clean page gives its frame back at once, and so does a dirty one found zero again
// (a heap clears its blocks: nothing to write, and its touch zero-fills it; in the exception
// context only one with no copy to forget). Another dirty one is left: in the slow path the
// dirty pages passed are gathered, and when a look finds no clean page they are written in one
// write to consecutive slots and their frames taken (a batch: the SD card is slow at small
// writes). The fault's exception context (the Wii's DSI) only looks a bounded way ahead and never
// writes or reads; a touch that needs I/O goes to the slow path, in normal context with the guest
// lock held. A read back there gives the guest lock up while the card works when the touch is the
// thread's own (wl_xb_pg_touch, not inside a kernel call or a device's emulation): the page is in
// transit meanwhile (below). One made with the lock kept takes the file copies after it at the
// following offsets in the same read (up to RUN pages, with frames had without I/O): a device
// walks a buffer page after page, and the card's time is mostly its seek.
//
// Laundering (since 2026-11-06; "launderold": the dirty pages left as above alone). Left so, a clean
// page goes before any dirty one whatever their use: the dirty pages a title wrote once (its heap,
// the copies of what it loaded) keep their frames for good, and the hand runs past them, clearing
// R bits, ever faster as the clean pages grow few, so that a clean page in use (one read back from
// the swap file) loses its frame before its next use. JSRF's title screen in Dolphin: 9911 frames,
// 3616 pages written once and read back 312 166 times (1500 a second, 2.6 fps), nearly all within
// 1024 evictions of going. Now a look that finds a clean page after passing dirty ones unused writes
// those too (LAUNDER_MIN at least: fewer are left for a later look) and keeps them in their frames,
// clean, their copies in the swap file: the next round
// takes them as it takes any clean page unused since, so a frame goes by its page's use alone (a
// dirty page's a round later). The exception context, which cannot write, stops at the first dirty
// page unused (the hand left there) and leaves the fault to the slow path, which takes that page
// into its batch, when the slow path may take the fault (wl_xb_mmu_fault_may_wait).
//
// The page cache (WlXbMemConfig.page_cache_bytes) is a share of the frames kept out of the pages:
// a page that gives its frame back clean with a copy (its file, a slot: the clock's clean pages, a
// batch's written ones) is packed into it too, and its next touch unpacks it instead of reading the
// card. Most of a level's paging is pages coming back soon after they went (a10's opening at the
// Wii's 24 MB: 89% of the pages read back), and their packed copies take about half a frame.
//
// Converted pages go first (mem.h, wl_xb_phys_converted): a device that keeps a converted copy of
// guest bytes under the write watch (the GPU's textures) reads them again only when its copy is lost
// or they change. They are remembered in a ring in the order they were converted (again: to the
// ring's end), with the write epoch then, and a frame is taken from the oldest still resident and not
// stored to since before the clock looks at all; their R bits are not looked at (the converter's own
// reads set them). A clean one (a file's copy, a slot's, or zero) gives its frame back at once; a
// changed one (a title that loaded its textures and closed the file: the copies forgotten) goes into
// a batch in the slow path, written out before the clock looks (the exception context stops there
// and leaves the fault to the slow path). Until 2026-11-06 ("texfirstold") only a file's clean copies
// went first: JSRF's 14 MB of textures, loaded and changed, kept their frames while the pages in use
// were read back again and again. b30 at the Wii's memory (a census simulated, frames 34.7 MB, the textures' arena 18 MB):
// card reads in play 2288 by the clock alone, 817 this way; with the old arena (15 MB, frames 37.7 MB)
// 1625 by the clock.
//
// The write watch (mem.h, wl_xb_phys_watch) rides on the same C bits: each page has a write epoch,
// set from a global count whenever a store to it is seen (a C bit harvested here or by the backend,
// the host's write fault) or its contents change otherwise (freed: zero; moved). Arming a watch
// harvests and clears the pages' C bits and takes the count as its stamp; a later look harvests
// and clears them again and compares the epochs with the stamp. A watched page's PTE never carries
// C ahead of a store (WL_XB_PG_WATCH), and a swap-out and read back keep its bytes and its epoch.
// A look reads the epochs (a summary word for each 16 pages first) with interrupts on, and asks the
// MMU only about the pages that still have a mapping a store passes unseen (g_xb_pg_open): a page
// whose mappings are all gone faults at its next touch, and a store's fault leaves it mapped again.
// The look takes a watched page's mappings away when they were not used since the last look (the
// Wii: R clear), so the pages nothing touches between draws (textures and arrays the guest made
// once) cost a load or two, and those the guest keeps using are looked at in the MMU as before.
// A look that finds nothing written and leaves every page of its range closed can be kept by the
// caller while the watch's generation stays (g_xb_pg_askgen, mem_internal.h): a store to a closed
// page opens it first, which moves the generation.
//
// Locking: the tables change with the guest lock held, and on the Wii inside wl_xb_mmu_lock
// (interrupts off) for each step, so a DSI on another thread (the service thread's pinned
// KeTickCount, a PTE reload) sees them whole; the I/O runs outside, its pages marked IO. Every
// transfer on the swap file and the files is made under the card's lock (thread.h): the kernel's
// reads, and a read back without the guest lock, may be on the same handle at once.
//
// Interrupts off: the Wii's OS gives an application 100 us at most with interrupts disabled, and no
// long work in that state, so that the audio interrupt and the others are not held off (RVL OS guide
// ch. 7 "Interrupts", p.49 printed; Broadway manual 4.5.5 p.173: an external interrupt waits while
// MSR[EE] is 0). The MMU lock's sections and the fault's exception context are interrupts off, and a
// page's packing for the page cache (page_pack.c, ~42k instructions: 60-120 us on the console) is
// the one long thing that ran there. It runs with interrupts on now: the fault's exception context
// stops its look at the first page whose eviction would pack and leaves the fault to the slow path
// (the clock's hand left at that page, so the slow path takes the same page: the same evictions in
// the same order; only when the slow path may take the fault, the guest lock held and interrupts on
// where it came from: else the page packs there, counted), and the slow path evicts in its lock section and packs after it, from the frame
// no one else can take (no page's, not free), then puts the packed bytes in the cache under the lock
// (z_late). A batch's written pages pack before their lock sections, their frames theirs while they
// are IO. The title folder's "packirqoff" (WlXbMemConfig.pack_irq_off) packs where it did before.
// The backend measures each interrupts-off span of the MMU lock and of the fault's frame look
// (wl_xb_pg_span; the status line's longest span and the count over 100 us).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/fault_note.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/frame_loan.h"
#include "xbox/runtime/mem_internal.h"
#include "xbox/runtime/mmio.h"
#include "xbox/runtime/page_census.h"
#include "xbox/runtime/thread.h"

#define TAG "xbpage"
#define BATCH 32u      // pages a swap write takes at most (128 KB)
#define LAUNDER_MIN 8u // pages a laundering write takes at least (32 KB: the SD card is slow at small writes)
#define FAST_LOOK 256u // frames the exception context's clock looks at before it gives up
#define SLOT_ALIGN 8u  // a batch starts on 8 slots (32 KB) when it can
#define PAGE WL_XB_PAGE
#define FILE_SLOT 0x8000u // in g_xb_pg_slot: a file copy, its source's index + 1 in the low bits
#define SOURCES 32u       // files with copies at once
#define RUN 8u            // file copies a read back with the guest lock kept takes at most (32 KB)
#define CONV_RING 4096u   // converted pages remembered at once (16 MB of them)
#define CONV_LOOK 64u     // ring entries a search for a frame passes at most

uint8_t *g_xb_pg_flags;
uint16_t *g_xb_pg_frame;
uint16_t *g_xb_pg_slot;
uint32_t g_xb_pg_frames;
uint32_t *g_xb_pg_wgen;
uint32_t g_xb_pg_epoch = 1; // (a test may move it to just before its wrap)
uint32_t *g_xb_pg_wsum;
uint32_t *g_xb_pg_open;
uint32_t g_xb_pg_askgen[1u + WL_XB_PG_ASKBITS] = {1u};
static bool g_old_watch; // (WlXbMemConfig.old_watch: every page through the MMU)

static uint16_t *g_owner;  // [frames + 1] the page holding each frame, + 1 (0: free)
static uint16_t *g_free;   // a stack of free frames
static uint32_t g_free_n;
static uint32_t g_hand = 1; // the clock: the next frame it looks at
static uint32_t g_pinned;

static WlPlatformFile *g_swap;
static uint32_t *g_slot_used; // a bit per slot
static uint32_t g_slots, g_slots_used, g_slot_cursor;
static uint8_t *g_io; // BATCH pages: the batch's bytes (guest lock held, or a write's in transit)
static uint8_t *g_in; // RUN pages read back (the card's lock held): the pages after g_io's
static uint16_t g_batch[BATCH];
static uint32_t g_batch_n;
// A batch's write is in transit from its slots' choice to its end (write_end): its pages unmapped,
// marked IO, their frames theirs, g_batch and g_io its own (no batch is gathered, and a read keeps
// to one page, meanwhile). Its writer may give the guest lock up while the card works (as a read
// back does); a thread that meets one of its pages, or needs a frame and finds no clean page, waits
// for `done` and ends the write for it (write_wait). `gen` tells the writer whether it was.
static struct {
    bool active;
    volatile bool done; // (under the card's lock)
    WlResult r;
    uint32_t gen, n, runs;
    uint16_t first[BATCH], len[BATCH]; // the slot runs written
    bool keep;                         // laundered: its pages keep their frames, clean
} g_wr;
static bool g_launder; // laundering (WlXbMemConfig.launder_old clear)
static bool g_retire_old; // WlXbMemConfig.retire_old: a retire evicts as it goes, a pinned page refuses it
static bool g_giving_up; // in wl_xb_block_begin for a read back or a write (the lock holder's)
static uint32_t phys_page(uint32_t va);


static uint32_t *g_foff; // [ram pages] a file copy's offset in its file
// The converted pages, oldest conversion first (g_conv[g_conv_head], g_conv_n of them); a page
// converted again has another entry nearer the end, and only its last entry counts
static uint16_t g_conv[CONV_RING];
static uint32_t g_conv_head, g_conv_n;
static uint8_t *g_conv_count; // [ram pages] each page's entries in the ring; NULL: converted pages are ordinary
static uint32_t g_conv_stamp[CONV_RING]; // the write epoch at each entry's conversion
static bool g_conv_any;        // any page converted goes first, not only a file's clean copy ("texfirstold")
// A diagnostic: the eviction count (its low 16 bits, 0 skipped) when each page last lost its frame, 0
// once it has one again or its contents went (a stamp from 65536 evictions back reads as recent)
static uint16_t *g_evstamp; // [ram pages]
static uint32_t g_evcount;
static uint8_t *g_evwhy;   // [ram pages] how each page last lost its frame (WL_XB_EVICT_*), for its refault
static uint8_t g_evclass;  // the eviction under way's (WL_XB_EVICT_CLOCK unless said)
// A diagnostic (a console run's "struggle": 0 frames free, 70k evictions): the returns by how many evictions
// came between a page's loss and its return, in frames (RET_LIMITS): a clock is close to LRU, so a
// return within d evictions is one a pool larger by d frames would mostly have kept, and a converted
// page back within a few hundred was taken while still in use. By the eviction's kind (the clock and
// the rest, converted first), and the returns by who brought the page back (RET_WHO_*): a guest
// thread's own code, a kernel call, a device's model (the GPU: a texture converted or hashed, a
// vertex array; the APU), a page read ahead with another, a thread that is no guest's (the service
// thread, the play harness), the fault's exception context (the Wii's DSI: a zero page back without
// I/O; who it was is not looked at there, the exception path calls nothing outside the paging).
#define RET_BUCKETS 7u
static const uint16_t RET_LIMITS[RET_BUCKETS - 1u] = {256u, 512u, 1024u, 2048u, 4096u, 8192u}; // (then: more)
enum { RET_WHO_GUEST, RET_WHO_KERNEL, RET_WHO_DEVICE, RET_WHO_AHEAD, RET_WHO_HOST, RET_WHO_FAULT, RET_WHO_KINDS };
static uint32_t g_ret_dist[2][RET_BUCKETS]; // [0] the clock and the other kinds, [1] converted first
static uint32_t g_ret_who[RET_WHO_KINDS];
static bool g_assign_ahead; // (read_ahead's frames: their pages come in with another's)
static uint8_t g_who_now = RET_WHO_FAULT; // who brings the page assign() maps back (the slow path sets it)

// Who brings a page back now (the slow path only: wl_xb_current is not the exception path's)
static __attribute__((noinline)) uint8_t who_now(void) {
    const WlXbThread *cur = wl_xb_current();
    return cur == NULL ? RET_WHO_HOST : g_xb_mmio_depth != 0 ? RET_WHO_DEVICE : cur->kernel_depth != 0 ? RET_WHO_KERNEL : RET_WHO_GUEST;
}
static struct {
    WlPlatformFile *file; // NULL: free
    uint32_t pages;       // file copies of it
    uint64_t lo, hi;      // its bytes they may hold: [lo, hi) (a forget elsewhere looks at no page)
} g_src[SOURCES];

static struct {
    uint32_t evictions, clean_evictions, fast_evictions;
    uint32_t swap_ins, swap_outs, swap_writes, zero_outs, discards;
    uint32_t file_copies, file_evictions, file_ins, file_ahead, file_forgets, file_forget_ins;
    uint64_t read_bytes, write_bytes, io_us, io_held_us;
    uint32_t io_held_max_us, io_unlocked, transit_waits, dev_unlocked;
    uint64_t held_why_us[WL_XB_HELD_KINDS];
    uint32_t held_why_n[WL_XB_HELD_KINDS];
    uint32_t zero_evictions, returns, refaults_swap, refaults_file, refaults_zero, ahead_unused;
    uint32_t refaults_by[WL_XB_EVICT_KINDS];
    uint32_t evicted_by[WL_XB_EVICT_KINDS]; // the evictions by how (a refault's share of its kind)
    uint32_t z_puts, z_raw, z_hits;
    uint32_t z_misses;               // faults on a page with a copy that the cache did not hold (read instead)
    uint32_t z_packs, z_pack_max;    // the packs tried (z_pack), the longest in wl_xb_mmu_ticks
    uint64_t z_pack_ticks;           // their time in all
    uint32_t conv_evictions;
    uint32_t kern_touched;        // pages kernel calls brought in before using them (wl_xb_pg_kernel_touch)
    uint32_t kern_spared;         // pages a kernel call fills whole: not read back (their copies dropped first)
    uint32_t fast_packs, put_off; // packs in the fault's exception context; faults left to the slow path to pack
    uint32_t launders, launder_writes, dirty_put_off; // pages written and kept; their writes; faults left at a dirty page
    uint32_t conv_written; // converted pages (changed, not since their conversion) gathered to be written out
} g_st;

// Clean pages with a copy that give their frames back are packed (z_put) where they go (PACK_HERE:
// the old placement, "packirqoff"), or the fault's exception context stops before such a page
// (PACK_PUT_OFF), or a lock section evicts it and its pack runs after the section (PACK_LATER: z_late).
enum { PACK_HERE, PACK_PUT_OFF, PACK_LATER };
static uint8_t g_pack_base = PACK_LATER; // (the mode outside the fault)
static uint8_t g_pack = PACK_LATER;      // the mode now
static bool g_put_off;                   // the fault's look stopped at a page to pack
static bool g_in_fault;                  // in wl_xb_pg_frame_fast (a pack there is counted)
static struct {
    uint32_t p1, f, slot; // the page evicted (+ 1, 0: none), its frame and its copy
} g_zlate;

// The interrupts-off spans (wl_xb_pg_span): the longest and those over 100 us, by kind
static struct {
    uint32_t ticks_per_ms, over_ticks;
    uint32_t max[WL_XB_SPAN_KINDS], over[WL_XB_SPAN_KINDS], n[WL_XB_SPAN_KINDS];
} g_span;

// A device whose model may be gated while a fault in its emulation gives the guest lock up (mem.h,
// wl_xb_mem_set_device_gate): the GPU's adapter. Off ("devfaultlock"): the lock kept there, as before.
static bool (*g_gate_begin)(void);
static void (*g_gate_end)(bool given_up);
static bool g_gate_off;

void wl_xb_mem_set_device_gate(bool (*begin)(void), void (*end)(bool given_up)) {
    g_gate_begin = begin;
    g_gate_end = end;
}

void wl_xb_mem_set_device_gate_off(bool off) {
    g_gate_off = off;
}

// The caller's leave to give the guest lock up for a transfer: none (a pin, a forget, a write's
// retry); the thread's own touch (outside a kernel call); a kernel call's touch of its guest bytes
// at a point where the call's state lets the lock go (wl_xb_pg_kernel_touch)
enum { LEAVE_KEEP, LEAVE_OWN, LEAVE_KERNEL };

// The kernel calls' touches give the lock up (wl_xb_pg_kernel_touch); off: "kernfaultlock"
static bool g_kern_touch_off;

// Whether the guest lock may go for a transfer of the faulting thread's (-1), else why it is kept
// (WL_XB_HELD_*): `leave` the caller's (LEAVE_*), `own_kpcr` the transfer would hold the thread's own
// KPCR page in transit. Inside a device's emulation it may go only when its model can be gated
// (*device set: the caller gates it, device_gate, once nothing else keeps the lock); inside a kernel
// call only for the call's own touch (LEAVE_KERNEL).
static int held_why(uint8_t leave, bool own_kpcr, bool *device) {
    WlXbThread *cur = wl_xb_current();
    *device = false;
    if (leave == LEAVE_KEEP) {
        return WL_XB_HELD_CALLER;
    }
    if (g_giving_up) {
        return WL_XB_HELD_NESTED;
    }
    if (cur == NULL) {
        return WL_XB_HELD_KEPT;
    }
    if (cur->kernel_depth != 0 && leave != LEAVE_KERNEL) {
        return WL_XB_HELD_KERNEL;
    }
    if (g_xb_mmio_depth != 0) {
        if (g_gate_off || g_gate_begin == NULL) {
            return WL_XB_HELD_DEVICE;
        }
        *device = true;
    }
    return own_kpcr ? WL_XB_HELD_KPCR : -1;
}

// The guest lock given up for a transfer (wl_xb_block_begin), a device's model gated first when the
// fault is in its emulation (`device`): the thread to give back to wl_xb_block_end, NULL with the lock
// kept (*why then says why).
static WlXbThread *lock_go(bool device, bool *gated, int *why) {
    *gated = false;
    if (device) {
        if (!g_gate_begin()) {
            *why = WL_XB_HELD_DEVICE; // (the GPU's model already gated, held for its own reasons...)
            return NULL;
        }
        *gated = true;
    }
    g_giving_up = true; // (its look at the IRQL reads the KPCR, which may fault: that read keeps the lock)
    WlXbThread *self = wl_xb_block_begin();
    g_giving_up = false;
    if (self == NULL) {
        *why = WL_XB_HELD_KEPT; // (the deterministic mode, a raised IRQL, the service thread)
        if (*gated) {
            *gated = false;
            g_gate_end(false);
        }
    }
    return self;
}

// The lock back after a transfer (lock_go): the device's model open again.
static void lock_back(WlXbThread *self, bool gated) {
    wl_xb_block_end(self);
    if (gated) {
        g_st.dev_unlocked++;
        g_gate_end(true);
    }
}

// The transfers kept inside kernel calls, by the call's ordinal (thunk.c, WlXbThread.kernel_ordinal):
// the first KHELD_CALLS calls met, their time and number, and of those the swap's writes
#define KHELD_CALLS 8u
static struct {
    uint32_t ordinal1; // + 1 (0: free)
    uint32_t n, writes;
    uint64_t us;
} g_kheld[KHELD_CALLS];

static void kheld_count(uint64_t us, bool write) {
    WlXbThread *cur = wl_xb_current();
    uint32_t o1 = cur != NULL ? cur->kernel_ordinal + 1u : 0u;
    for (uint32_t i = 0; i < KHELD_CALLS; i++) {
        if (g_kheld[i].ordinal1 == 0 || g_kheld[i].ordinal1 == o1 || i + 1u == KHELD_CALLS) {
            g_kheld[i].ordinal1 = g_kheld[i].ordinal1 == 0 ? o1 : g_kheld[i].ordinal1; // (the last: the rest)
            g_kheld[i].n++;
            g_kheld[i].writes += write ? 1u : 0u;
            g_kheld[i].us += us;
            return;
        }
    }
}

// A transfer of `us` microseconds ends: its time counted, and with `held` (the
// guest lock kept through it) as time no other thread ran, under `why` (WL_XB_HELD_*).
static void io_done(uint64_t us, bool held, int why, bool write) {
    g_st.io_us += us;
    if (held) {
        why = why >= 0 && why < WL_XB_HELD_KINDS ? why : WL_XB_HELD_KEPT;
        if (why == WL_XB_HELD_KERNEL) {
            kheld_count(us, write);
        }
        g_st.held_why_us[why] += us;
        g_st.held_why_n[why]++;
        g_st.io_held_us += us;
        if (us > g_st.io_held_max_us) {
            g_st.io_held_max_us = (uint32_t)(us > UINT32_MAX ? UINT32_MAX : us);
        }
    } else {
        g_st.io_unlocked++;
    }
}

size_t wl_xb_pg_kernel_held(char *out, size_t cap) {
    size_t len = 0;
    if (cap != 0) {
        out[0] = 0;
    }
    for (uint32_t i = 0; i < KHELD_CALLS && g_kheld[i].ordinal1 != 0 && len + 1u < cap; i++) {
        int w = snprintf(out + len, cap - len, "%s%s%u %u ms (%u, %u writes)", i != 0 ? ", " : "",
                         i + 1u == KHELD_CALLS ? "the rest from " : "", (unsigned)(g_kheld[i].ordinal1 - 1u),
                         (unsigned)(g_kheld[i].us / 1000u), (unsigned)g_kheld[i].n, (unsigned)g_kheld[i].writes);
        if (w < 0) {
            break;
        }
        len += (size_t)w < cap - len ? (size_t)w : cap - len - 1u;
    }
    if (len + 1u < cap && (len != 0 || g_st.kern_touched != 0 || g_st.kern_spared != 0)) {
        int w = snprintf(out + len, cap - len, "%s%u pages brought in by kernel calls before use, the lock free, %u filled whole not read",
                         len != 0 ? "; " : "", (unsigned)g_st.kern_touched, (unsigned)g_st.kern_spared);
        len += w < 0 ? 0u : (size_t)w < cap - len ? (size_t)w : cap - len - 1u;
    }
    return len;
}

size_t wl_xb_pg_returns_text(char *out, size_t cap) {
    static const char *const who[RET_WHO_KINDS] = {"guest", "kernel", "device", "ahead", "no guest", "the fault"};
    size_t len = 0;
    if (cap != 0) {
        out[0] = 0;
    }
    for (uint32_t k = 0; k < 2u && len + 1u < cap; k++) {
        int w = snprintf(out + len, cap - len, "%s", k == 0 ? "clock and the rest" : "; converted first");
        len += w < 0 ? 0u : (size_t)w < cap - len ? (size_t)w : cap - len - 1u;
        for (uint32_t b = 0; b < RET_BUCKETS && len + 1u < cap; b++) {
            w = b + 1u < RET_BUCKETS ? snprintf(out + len, cap - len, " <%u:%u", (unsigned)RET_LIMITS[b], (unsigned)g_ret_dist[k][b])
                                     : snprintf(out + len, cap - len, " more:%u", (unsigned)g_ret_dist[k][b]);
            len += w < 0 ? 0u : (size_t)w < cap - len ? (size_t)w : cap - len - 1u;
        }
    }
    for (uint32_t k = 0; k < RET_WHO_KINDS && len + 1u < cap; k++) {
        int w = snprintf(out + len, cap - len, "%s%s %u", k == 0 ? "; by " : ", ", who[k], (unsigned)g_ret_who[k]);
        len += w < 0 ? 0u : (size_t)w < cap - len ? (size_t)w : cap - len - 1u;
    }
    return len;
}

size_t wl_xb_pg_evictions_text(char *out, size_t cap) {
    static const char *const names[WL_XB_EVICT_KINDS] = {"clock", "converted first", "read ahead unused",
                                                          "written", "zero"};
    size_t len = 0;
    if (cap != 0) {
        out[0] = 0;
    }
    for (uint32_t k = 0; k < WL_XB_EVICT_KINDS && len + 1u < cap; k++) {
        uint32_t e = g_st.evicted_by[k], r = g_st.refaults_by[k];
        int w = snprintf(out + len, cap - len, "%s%s %u (%u%% back)", k != 0 ? ", " : "", names[k], (unsigned)e,
                         e != 0 ? (unsigned)((uint64_t)r * 100u / e) : 0u);
        if (w < 0) {
            break;
        }
        len += (size_t)w < cap - len ? (size_t)w : cap - len - 1u;
    }
    if (len + 1u < cap && g_launder) {
        int w = snprintf(out + len, cap - len, "; laundered %u (in %u writes, kept clean), %u faults left to the slow path at a changed page",
                         (unsigned)g_st.launders, (unsigned)g_st.launder_writes, (unsigned)g_st.dirty_put_off);
        if (w > 0) {
            len += (size_t)w < cap - len ? (size_t)w : cap - len - 1u;
        }
    }
    return len;
}

// ---- Frames (exception-safe)--------------------------------------------------------------------

static uint32_t take_free(void) {
    return g_free_n != 0 ? g_free[--g_free_n] : 0u;
}

static void give_free(uint32_t f) {
    g_owner[f] = 0;
    g_free[g_free_n++] = (uint16_t)f;
}

// ---- The page cache (exception-safe) --------------------------------------------------------------
// Frames kept out of the pages hold a ring of packed pages (page_pack.c): a page that gives its
// frame back clean with a copy elsewhere (its file, the swap file) is packed into it as well, and a
// touch that finds it there unpacks it instead of reading the card. Each entry is a header word
// (the page << 12 | its packed bytes) and the bytes, at a 4-byte boundary, across the frames' ends
// if need be; the oldest go as new ones come. A page's entry stands for its copy: it goes with it
// (copy_drop), and stays while the page is resident and clean (going again costs no packing).

#define ZMAX (PAGE * 3u / 4u) // a page packed larger is not kept (a fourth saved at least)

static uint8_t **g_zmem;       // [g_zframes] the cache's frames
static uint32_t g_zframes;     // 0: no cache
static uint32_t *g_zloc;       // [ram pages] its entry's place in the ring / 4 + 1, 0: none
static uint32_t g_zhead, g_ztail, g_zused; // the ring's next entry, its oldest, its bytes in use
static uint32_t g_zpages;                  // entries that stand for a page
static uint64_t g_zbytes;                  // their packed bytes
static uint8_t g_zpack[ZMAX];              // a page being packed (the MMU lock)
static uint8_t g_zspan[ZMAX];              // a page's entry being unpacked (the guest lock)

static uint32_t z_entry(uint32_t n) {
    return (4u + n + 3u) & ~3u;
}

static uint32_t z_word(uint32_t at) {
    uint32_t w;
    memcpy(&w, g_zmem[at / PAGE] + at % PAGE, 4); // (4-byte aligned: never across a frame)
    return w;
}

// Copies `n` bytes between the ring from `at` and `buf` (`out`: from the ring).
static void z_copy(uint32_t at, uint8_t *buf, uint32_t n, bool out) {
    uint32_t ring = g_zframes * PAGE;
    while (n != 0) {
        at %= ring;
        uint32_t k = PAGE - at % PAGE;
        k = k < n ? k : n;
        uint8_t *z = g_zmem[at / PAGE] + at % PAGE;
        memcpy(out ? buf : z, out ? z : buf, k);
        buf += k;
        at += k;
        n -= k;
    }
}

// Page `p` has no entry from now on (its bytes or its copy changed, or it went).
static void z_forget(uint32_t p) {
    uint32_t loc = g_zframes != 0 ? g_zloc[p] : 0u;
    if (loc != 0) {
        g_zloc[p] = 0;
        g_zpages--;
        g_zbytes -= z_word((loc - 1u) * 4u) & (PAGE - 1u);
    }
}

// Whether page `p`, giving its frame back clean with a copy elsewhere, is to be packed into the
// cache (not: no cache, already in it, or does not pack).
static bool z_wants(uint32_t p) {
    return g_zframes != 0 && g_zloc[p] == 0 && (g_xb_pg_flags[p] & WL_XB_PG_RAW) == 0;
}

// A page's bytes packed into g_zpack (the guest lock, or the MMU lock in the old placement): their
// count, 0 when they do not pack small enough.
static uint32_t z_pack(const uint8_t *bytes) {
    g_st.fast_packs += g_in_fault;
    uint32_t t0 = wl_xb_mmu_ticks();
    uint32_t n = (uint32_t)wl_xb_page_pack(bytes, g_zpack, ZMAX);
    // (its time: two clock reads, the counters' status line and the run's end)
    uint32_t t = wl_xb_mmu_ticks() - t0;
    g_st.z_packs++;
    g_st.z_pack_ticks += t;
    g_st.z_pack_max = t > g_st.z_pack_max ? t : g_st.z_pack_max;
    return n;
}

// Page `p`'s bytes, packed into g_zpack (`n` of them, 0: they did not pack), go into the cache (the
// MMU lock held).
static void z_insert(uint32_t p, uint32_t n) {
    if (n == 0) {
        g_xb_pg_flags[p] |= WL_XB_PG_RAW;
        g_st.z_raw++;
        return;
    }
    uint32_t need = z_entry(n), ring = g_zframes * PAGE;
    while (ring - g_zused < need) {
        // the oldest entry goes
        uint32_t w = z_word(g_ztail);
        uint32_t q = w >> 12;
        if (g_zloc[q] == g_ztail / 4u + 1u) {
            z_forget(q);
        }
        g_zused -= z_entry(w & (PAGE - 1u));
        g_ztail = (g_ztail + z_entry(w & (PAGE - 1u))) % ring;
    }
    uint32_t w = p << 12 | n;
    memcpy(g_zmem[g_zhead / PAGE] + g_zhead % PAGE, &w, 4);
    z_copy(g_zhead + 4u, g_zpack, n, false);
    g_zloc[p] = g_zhead / 4u + 1u;
    g_zhead = (g_zhead + need) % ring;
    g_zused += need;
    g_zpages++;
    g_zbytes += n;
    g_st.z_puts++;
}

// Clean page `p`, whose copy is elsewhere, gives its frame back: its bytes packed into the cache.
static void z_put(uint32_t p, const uint8_t *bytes) {
    if (z_wants(p)) {
        z_insert(p, z_pack(bytes));
    }
}

// The clean page a lock section evicted with its pack put off (PACK_LATER): packed now, with
// interrupts on (its frame is no page's and not free: no one takes it meanwhile, and the page has no
// frame, so its touch waits for the guest lock this thread holds), then put in the cache and its
// frame's bytes let go (the host's) under the lock. Before the frame is used. The guest lock held.
static void z_late(void) {
    if (g_zlate.p1 == 0) {
        return;
    }
    uint32_t q = g_zlate.p1 - 1u, f = g_zlate.f;
    uint32_t n = z_pack(wl_xb_mmu_frame_ptr(q, f));
    uint32_t lv = wl_xb_mmu_lock();
    if (g_xb_pg_frame[q] == 0 && g_xb_pg_slot[q] == g_zlate.slot && z_wants(q)) {
        z_insert(q, n);
    }
    wl_xb_mmu_frame_drop(q, f);
    g_zlate.p1 = 0;
    wl_xb_mmu_unlock(lv);
}

// Whether the fault's look (PACK_PUT_OFF) stops at clean page `q` rather than evict it: it would pack.
// Only when the slow path may take the fault (the guest lock held, interrupts on where it came
// from): else the page packs here, as before (counted in fast_packs).
static bool put_off(uint32_t q) {
    if (g_pack != PACK_PUT_OFF || g_xb_pg_slot[q] == 0 || !z_wants(q) || !wl_xb_mmu_fault_may_wait()) {
        return false;
    }
    g_put_off = true;
    g_st.put_off++;
    return true;
}

// Page `p` stood for in the cache: its packed bytes into g_zspan (MMU lock held); their count.
static uint32_t z_take(uint32_t p) {
    uint32_t at = (g_zloc[p] - 1u) * 4u;
    uint32_t n = z_word(at) & (PAGE - 1u);
    z_copy(at + 4u, g_zspan, n, true);
    return n;
}

// ---- The integrity check (exception-safe) -------------------------------------------------------
// Whether the pager gives every page back the bytes it had (on the console: a lightmap texel read all zero
// in guest memory on the Wii alone, and the console drew other texels than the replay of the same
// commands). A page that loses its frame with its bytes kept elsewhere (a clean page: its file, its
// swap slot, the page cache, or zero; a page written to the swap file; a changed page found zero)
// has its bytes hashed at that moment, after its unmap (no store reaches them from then on), and
// the bytes it gets back (a zero fill, an unpack, a read of the swap file or its file, a read ahead)
// are hashed and compared with it. A store the C bits missed (the page went clean after all), a
// copy that is not the page's (a slot written over, a file changed under its copies, an unpack to
// other bytes, a read into another page's frame) all differ there. On the Wii a frame keeps its
// bytes after its page went (the host's frames are the pages' own memory): the frame's hash is kept
// with it and compared when the frame is used again (handed to a page, or leaving the paging), so
// that a store after the unmap (a stale TLB entry or PTE, a writer outside the MMU: a DMA, the
// paging's own BAT view) differs too, and so does a page dropped as zero that was not zero by then.
// A batch's pages are hashed as they are copied for the card, and their frames again when the
// write is over. Each difference is kept (the page, how it went and came back, how many evictions
// ago, its copy, the thread) and logged at the next status (wl_xb_pg_check_report: at most CK_RECS
// a time, then a count), and told to the flight recorder (fault_note.h: a coherency fault, kind 1
// for bytes back wrong, 2 for a frame changed after its page went), which keeps it with its frame
// and takes an automatic set. Cost: a 4 KB hash (2 integer operations a word, integer only: the
// DSI fast path's rule) at each eviction, each return and each frame used again; tables of 7 bytes
// a page and 6 a frame. Off: "pagecheckoff" (WlXbMemConfig.page_check_off).
#define CK_RECS 8u // differences kept between two reports

static bool g_ck_on;
static bool g_ck_frames_real;  // frames hold bytes of their own (the Wii): the reuse check runs
static uint32_t *g_ck_hash;    // [ram pages] the page's bytes when it lost its frame (g_ck_went set)
static uint16_t *g_ck_stamp;   // [ram pages] the eviction count then (low 16 bits)
static uint8_t *g_ck_went;     // [ram pages] 1: the hash stands for the bytes the page is to get back
static uint32_t *g_ck_fhash;   // [frames + 1] the frame's bytes when its page went ...
static uint16_t *g_ck_fpage;   // [frames + 1] ... that page + 1 (0: the frame's bytes are no one's)
static uint32_t g_ck_zero;     // a zero page's hash
static uint32_t g_ck_bhash[BATCH]; // a batch's pages as copied for the card (g_io)
static struct {
    uint32_t hashed;
    uint32_t compared[WL_XB_CHECK_KINDS], bad[WL_XB_CHECK_KINDS];
    uint32_t unshown, unnoted[2]; // (differences not yet told: bytes back wrong, a frame changed after)
} g_ck;
typedef struct {
    uint32_t p, f, want, got, ago, slot, foff, other, zeros, w[4];
    uint32_t thread; // the thread's id + 1 (0: none known, or in the fault's exception context)
    char name[16];   // its name
    uint8_t how, why, in_fault;
} CkRec;
static CkRec g_ck_rec[CK_RECS];
static uint32_t g_ck_rec_n;
static volatile bool g_ck_spin; // (the host's: its MMU lock is none, and a read's check runs without the guest lock)
static const char *const g_ck_names[WL_XB_CHECK_KINDS] = {"zero fill", "page cache", "swap file", "file",
                                                           "read ahead", "frame used again", "written"};

// A page's bytes hashed: four lanes of a rotate and an xor or add (a word changed anywhere changes
// its lane; integer only), mixed.
static uint32_t ck_hash(const uint8_t *bytes) {
    const uint32_t *w = (const uint32_t *)(const void *)bytes;
    uint32_t a = 0x9E3779B9u, b = 0x85EBCA6Bu, c = 0xC2B2AE35u, d = 0x27D4EB2Fu;
    for (uint32_t i = 0; i < PAGE / 4u; i += 4u) {
        a = ((a << 5) | (a >> 27)) ^ w[i];
        b = ((b << 7) | (b >> 25)) + w[i + 1];
        c = ((c << 11) | (c >> 21)) ^ w[i + 2];
        d = ((d << 13) | (d >> 19)) + w[i + 3];
    }
    uint32_t h = a ^ ((b << 8) | (b >> 24)) ^ ((c << 16) | (c >> 16)) ^ ((d << 24) | (d >> 8));
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    return h ^ (h >> 16);
}

// A difference: kept for the report (the MMU lock: any thread, or the fault's exception context), to be
// told to the flight recorder (ck_flush: not from the exception context, which calls nothing through a
// register). `cur` the thread (NULL: none known).
static void ck_bad(uint32_t p, uint32_t f, uint32_t want, uint32_t got, uint8_t how, uint32_t other, WlXbThread *cur) {
    const uint8_t *bytes = f != 0 ? wl_xb_mmu_frame_ptr(p, f) : NULL;
    uint32_t lv = wl_xb_mmu_lock();
    while (__atomic_test_and_set(&g_ck_spin, __ATOMIC_ACQUIRE)) {
    }
    g_ck.bad[how]++;
    if (g_ck_rec_n < CK_RECS) {
        CkRec *r = &g_ck_rec[g_ck_rec_n++];
        memset(r, 0, sizeof *r);
        r->p = p;
        r->f = f;
        r->want = want;
        r->got = got;
        r->ago = (uint16_t)((uint16_t)g_evcount - g_ck_stamp[p]);
        r->slot = g_xb_pg_slot[p];
        r->foff = g_foff[p];
        r->other = other;
        r->thread = cur != NULL ? cur->id + 1u : 0u;
        if (cur != NULL) {
            memcpy(r->name, cur->name, sizeof r->name - 1u);
        }
        r->how = how;
        r->why = g_evwhy != NULL ? g_evwhy[p] : 0xFFu;
        r->in_fault = g_in_fault;
        for (uint32_t i = 0; bytes != NULL && i < PAGE / 4u; i++) {
            uint32_t v;
            memcpy(&v, bytes + i * 4u, 4);
            r->zeros += v == 0;
            if (i < 4u) {
                r->w[i] = v;
            }
        }
    } else {
        g_ck.unshown++;
    }
    g_ck.unnoted[how == WL_XB_CHECK_REUSED || how == WL_XB_CHECK_WRITTEN]++;
    __atomic_clear(&g_ck_spin, __ATOMIC_RELEASE);
    wl_xb_mmu_unlock(lv);
}

// The differences found since the last call told to the flight recorder (fault_note.h: it keeps each
// with its frame and takes an automatic set). Not from the exception context; at the end of each slow
// path's touch and write, and at the report.
static __attribute__((noinline)) void ck_flush(void) {
    if ((g_ck.unnoted[0] | g_ck.unnoted[1]) == 0) {
        return;
    }
    uint32_t lv = wl_xb_mmu_lock();
    while (__atomic_test_and_set(&g_ck_spin, __ATOMIC_ACQUIRE)) {
    }
    uint32_t n[2] = {g_ck.unnoted[0], g_ck.unnoted[1]};
    g_ck.unnoted[0] = g_ck.unnoted[1] = 0;
    __atomic_clear(&g_ck_spin, __ATOMIC_RELEASE);
    wl_xb_mmu_unlock(lv);
    for (uint32_t k = 0; k < 2u; k++) {
        for (uint32_t i = 0; i < n[k]; i++) {
            wl_fault_note(WL_FAULT_COHERENCY, k + 1u, 0,
                          k != 0 ? "page frame changed after its page went" : "page back with other bytes");
        }
    }
}

// Page `p` lost frame `f` (its bytes still there) with bytes of hash `h`: what it is to get back.
static void ck_went(uint32_t p, uint32_t f, uint32_t h) {
    g_ck_hash[p] = h;
    g_ck_went[p] = 1;
    g_ck_stamp[p] = (uint16_t)g_evcount;
    g_ck.hashed++;
    if (g_ck_frames_real) {
        g_ck_fhash[f] = h;
        g_ck_fpage[f] = (uint16_t)(p + 1u);
    }
}

// Page `p` (frame `f`) got its bytes back, of hash `got`, by `how` (WL_XB_CHECK_*), for thread `cur`.
static void ck_back(uint32_t p, uint32_t f, uint32_t got, uint8_t how, WlXbThread *cur) {
    if (!g_ck_on || g_ck_went[p] == 0) {
        return;
    }
    g_ck_went[p] = 0;
    g_ck.compared[how]++;
    if (got != g_ck_hash[p]) {
        ck_bad(p, f, g_ck_hash[p], got, how, 0, cur);
    }
}

// The same, the bytes hashed from the frame (only when there is something to compare).
static void ck_back_frame(uint32_t p, uint32_t f, uint8_t how, WlXbThread *cur) {
    if (g_ck_on && g_ck_went[p] != 0) {
        ck_back(p, f, ck_hash(wl_xb_mmu_frame_ptr(p, f)), how, cur);
    }
}

// Page `p`'s bytes changed without a frame (dropped: it reads zero now, or another page's came):
// nothing to compare.
static void ck_drop(uint32_t p) {
    if (g_ck_on) {
        g_ck_went[p] = 0;
    }
}

// Frame `f` is to be used again (by page `p` + 1, 0: leaving the paging) or written over: the bytes
// it kept since its page went compared with that page's.
static void ck_reuse(uint32_t f, uint32_t p1) {
    uint32_t q1 = g_ck_on && g_ck_frames_real ? g_ck_fpage[f] : 0u;
    if (q1 == 0) {
        return;
    }
    g_ck_fpage[f] = 0;
    g_ck.compared[WL_XB_CHECK_REUSED]++;
    uint32_t got = ck_hash(wl_xb_mmu_frame_ptr(q1 - 1u, f));
    if (got != g_ck_fhash[f]) {
        ck_bad(q1 - 1u, f, g_ck_fhash[f], got, WL_XB_CHECK_REUSED, p1, NULL); // (exception-safe: no thread)
    }
}

// The user VA of page p (0: none; a page of the window: 0x80000000 | its address). For a report.
static uint32_t ck_va(uint32_t p) {
    for (uint32_t vp = 0; g_xb_va2phys != NULL && vp < (WL_XB_USER_LIMIT >> WL_XB_PAGE_SHIFT); vp++) {
        if (g_xb_va2phys[vp] == p + 1u) {
            return vp << WL_XB_PAGE_SHIFT;
        }
    }
    return WL_XB_WINDOW | (p << WL_XB_PAGE_SHIFT);
}

void wl_xb_pg_check_report(void) {
    if (!g_ck_on) {
        return;
    }
    CkRec recs[CK_RECS];
    uint32_t lv = wl_xb_mmu_lock();
    while (__atomic_test_and_set(&g_ck_spin, __ATOMIC_ACQUIRE)) {
    }
    uint32_t n = g_ck_rec_n, unshown = g_ck.unshown;
    memcpy(recs, g_ck_rec, n * sizeof *recs);
    g_ck_rec_n = 0;
    g_ck.unshown = 0;
    uint32_t c[WL_XB_CHECK_KINDS], b[WL_XB_CHECK_KINDS], bad = 0;
    for (uint32_t k = 0; k < WL_XB_CHECK_KINDS; k++) {
        c[k] = g_ck.compared[k];
        b[k] = g_ck.bad[k];
        bad += b[k];
    }
    uint32_t hashed = g_ck.hashed;
    __atomic_clear(&g_ck_spin, __ATOMIC_RELEASE);
    wl_xb_mmu_unlock(lv);
    ck_flush(); // (those found in the fault's exception context)
    // (two lines: the Wii's log cuts a long one)
    WL_LOG_I(TAG, "status: page check: %u pages hashed going; back %u zero fill, %u page cache, %u swap file, %u file, "
             "%u read ahead; %u frames used again, %u written",
             (unsigned)hashed, (unsigned)c[0], (unsigned)c[1], (unsigned)c[2], (unsigned)c[3], (unsigned)c[4],
             (unsigned)c[5], (unsigned)c[6]);
    WL_LOG_I(TAG, "status: page check: %u bad (zero fill %u, page cache %u, swap file %u, file %u, read ahead %u, "
             "frame used again %u, written %u)",
             (unsigned)bad, (unsigned)b[0], (unsigned)b[1], (unsigned)b[2], (unsigned)b[3], (unsigned)b[4],
             (unsigned)b[5], (unsigned)b[6]);
    static const char *const why[WL_XB_EVICT_KINDS] = {"the clock", "converted first", "read ahead unused",
                                                       "written", "zero"};
    for (uint32_t i = 0; i < n; i++) {
        const CkRec *r = &recs[i];
        bool file = (r->slot & FILE_SLOT) != 0;
        WL_LOG_E(TAG, "page check: BAD page %u (phys 0x%08x, va 0x%08x) by %s: went by %s %u evictions before, "
                 "frame %u%s, copy %s %u at 0x%x; hash %08x, not %08x; %u of 1024 words zero, first %08x %08x %08x "
                 "%08x; thread %u %s%s",
                 (unsigned)r->p, (unsigned)(r->p << WL_XB_PAGE_SHIFT), (unsigned)ck_va(r->p), g_ck_names[r->how],
                 r->why < WL_XB_EVICT_KINDS ? why[r->why] : "?", (unsigned)r->ago, (unsigned)r->f,
                 r->other != 0 ? " (handed to another page)" : "", file ? "file" : r->slot != 0 ? "slot" : "none",
                 (unsigned)(file ? (r->slot & ~FILE_SLOT) - 1u : r->slot != 0 ? r->slot - 1u : 0u),
                 (unsigned)(file ? r->foff : 0u), (unsigned)r->got, (unsigned)r->want, (unsigned)r->zeros,
                 (unsigned)r->w[0], (unsigned)r->w[1], (unsigned)r->w[2], (unsigned)r->w[3],
                 (unsigned)(r->thread != 0 ? r->thread - 1u : 0u), r->name,
                 r->in_fault ? " (the fault's exception context)" : r->thread == 0 ? " (none)" : "");
    }
    if (unshown != 0) {
        WL_LOG_E(TAG, "page check: %u more BAD pages not shown", (unsigned)unshown);
    }
}

// Page `p` lost its frame (its contents kept: a copy, or zero).
static void stamp_evicted(uint32_t p) {
    wl_xb_census_io(WL_XB_CIO_EVICT, p, false);
    uint16_t st = (uint16_t)++g_evcount;
    g_evstamp[p] = st != 0 ? st : 1u;
    if (g_evwhy != NULL) {
        g_evwhy[p] = g_evclass;
    }
    if (g_evclass < WL_XB_EVICT_KINDS) {
        g_st.evicted_by[g_evclass]++;
    }
}

static void assign(uint32_t f, uint32_t p) {
    ck_reuse(f, p + 1u); // (before its new bytes)
    g_owner[f] = (uint16_t)(p + 1u);
    g_xb_pg_frame[p] = (uint16_t)f;
    uint16_t st = g_evstamp[p];
    if (st != 0) {
        // back after losing its frame: a refault when that was within a pool's worth of evictions
        g_evstamp[p] = 0;
        g_st.returns++;
        uint16_t dist = (uint16_t)((uint16_t)g_evcount - st);
        uint32_t b = 0;
        while (b < RET_BUCKETS - 1u && dist >= RET_LIMITS[b]) {
            b++;
        }
        g_ret_dist[g_evwhy != NULL && g_evwhy[p] == WL_XB_EVICT_CONVERTED ? 1 : 0][b]++;
        g_ret_who[g_assign_ahead ? RET_WHO_AHEAD : g_who_now]++;
        if (dist < g_xb_pg_frames) {
            uint16_t s = g_xb_pg_slot[p];
            if (g_evwhy != NULL && g_evwhy[p] < WL_XB_EVICT_KINDS) {
                g_st.refaults_by[g_evwhy[p]]++;
            }
            if (s == 0) {
                g_st.refaults_zero++;
            } else if ((s & FILE_SLOT) != 0) {
                g_st.refaults_file++;
            } else {
                g_st.refaults_swap++;
            }
        }
    }
}

// A clean page `q` not used lately gives frame `f` back (q is unmapped).
static void evict_clean(uint32_t q, uint32_t f) {
    if (g_ck_on) {
        ck_went(q, f, ck_hash(wl_xb_mmu_frame_ptr(q, f)));
    }
    bool later = false;
    if (g_xb_pg_slot[q] != 0) {
        if (g_pack == PACK_LATER && g_zlate.p1 == 0 && z_wants(q)) {
            g_zlate.p1 = q + 1u; // packed after the lock section (z_late), its bytes kept till then
            g_zlate.f = f;
            g_zlate.slot = g_xb_pg_slot[q];
            later = true;
        } else {
            z_put(q, wl_xb_mmu_frame_ptr(q, f)); // (before the host's frame drop lets its bytes go)
        }
    }
    g_xb_pg_frame[q] = 0;
    g_owner[f] = 0;
    g_xb_pg_flags[q] &= (uint8_t)~WL_XB_PG_REF;
    if (!later) {
        wl_xb_mmu_frame_drop(q, f);
    }
    uint8_t cls = g_evclass;
    if ((g_xb_pg_flags[q] & WL_XB_PG_AHEAD) != 0) {
        g_evclass = WL_XB_EVICT_AHEAD;
    }
    stamp_evicted(q);
    g_evclass = cls;
    g_st.evictions++;
    g_st.clean_evictions++;
    if ((g_xb_pg_flags[q] & WL_XB_PG_AHEAD) != 0) {
        g_xb_pg_flags[q] &= (uint8_t)~WL_XB_PG_AHEAD;
        g_st.ahead_unused++;
        wl_xb_census_io(WL_XB_CIO_AHEAD_UNUSED, q, false);
    }
    if ((g_xb_pg_slot[q] & FILE_SLOT) != 0) {
        g_st.file_evictions++;
    } else if (g_xb_pg_slot[q] == 0) {
        g_st.zero_evictions++;
    }
}

// Whether a page's bytes are all zero (a frame: page aligned).
static bool page_is_zero(const uint8_t *bytes) {
    const uint64_t *w = (const uint64_t *)(const void *)bytes;
    uint64_t any = 0;
    for (uint32_t i = 0; i < PAGE / 8u; i += 4u) {
        any |= w[i] | w[i + 1] | w[i + 2] | w[i + 3];
        if (any != 0) {
            return false;
        }
    }
    return true;
}

static void copy_drop(uint32_t p);

// A changed page `q` (unmapped) found zero gives frame `f` back: a zero page again, with its
// write epoch as it is (its bytes are).
static void evict_zero(uint32_t q, uint32_t f) {
    copy_drop(q); // (stale)
    if (g_ck_on) {
        ck_went(q, f, g_ck_zero); // (found zero after its unmap: the frame's reuse looks again)
    }
    g_xb_pg_frame[q] = 0;
    g_owner[f] = 0;
    g_xb_pg_flags[q] &= (uint8_t)~(WL_XB_PG_DIRTY | WL_XB_PG_REF | WL_XB_PG_AHEAD);
    wl_xb_mmu_frame_drop(q, f);
    uint8_t cls = g_evclass;
    g_evclass = WL_XB_EVICT_ZERO;
    stamp_evicted(q);
    g_evclass = cls;
    g_st.evictions++;
    g_st.zero_outs++;
}

// One step of the clock, at frame g_hand. Returns the frame a clean page, or a changed page found
// zero, gave back, or 0. With `collect`, an unused dirty page is unmapped, marked IO and added to
// g_batch (while it has room).
static uint32_t clock_step(uint32_t keep, bool collect) {
    uint32_t f = g_hand;
    g_hand = f >= g_xb_pg_frames ? 1u : f + 1u;
    uint32_t q1 = g_owner[f];
    if (q1 == 0 || q1 == keep) {
        return 0;
    }
    uint32_t q = q1 - 1u;
    if ((g_xb_pg_flags[q] & (WL_XB_PG_PINNED | WL_XB_PG_IO)) != 0) {
        return 0;
    }
    wl_xb_mmu_harvest(q, true);
    uint8_t fl = g_xb_pg_flags[q];
    if ((fl & WL_XB_PG_REF) != 0) {
        g_xb_pg_flags[q] = (uint8_t)(fl & ~(WL_XB_PG_REF | WL_XB_PG_AHEAD)); // its second chance
        return 0;
    }
    if ((fl & WL_XB_PG_DIRTY) != 0) {
        // changed, but zero again (cleared, as a heap's fresh blocks are): goes as a zero page, with
        // nothing to write or read back (the exception context: only a page with no copy to forget)
        if ((collect || g_xb_pg_slot[q] == 0) && page_is_zero(wl_xb_mmu_frame_ptr(q, f))) {
            wl_xb_mmu_unmap(q);
            if (!page_is_zero(wl_xb_mmu_frame_ptr(q, f))) {
                return 0; // stored to before the unmap (left unmapped: its next touch maps it again)
            }
            evict_zero(q, f);
            return f;
        }
        if (collect && g_batch_n < BATCH) {
            wl_xb_mmu_unmap(q);
            g_xb_pg_flags[q] |= WL_XB_PG_IO;
            g_batch[g_batch_n++] = (uint16_t)q;
        } else if (!collect && g_launder && g_in_fault && !g_wr.active && wl_xb_mmu_fault_may_wait()) {
            // laundering: the slow path writes it (the hand left here, its R bit cleared)
            g_put_off = true;
            g_hand = f;
            g_st.dirty_put_off++;
        }
        return 0;
    }
    if (put_off(q)) {
        g_hand = f; // (the slow path's look starts at this page)
        return 0;
    }
    wl_xb_mmu_unmap(q);
    if ((g_xb_pg_flags[q] & WL_XB_PG_DIRTY) != 0) {
        return 0; // changed after all (the unmap harvested a C bit): left for a write
    }
    evict_clean(q, f);
    return f;
}

// The oldest entry of the converted ring leaves it: its page when that was the page's last entry
// and the page is still marked converted (the mark goes), else WL_XB_PG_NO_PAGE.
static uint32_t conv_pop(uint32_t *stamp) {
    uint32_t q = g_conv[g_conv_head];
    *stamp = g_conv_stamp[g_conv_head];
    g_conv_head = (g_conv_head + 1u) % CONV_RING;
    g_conv_n--;
    if (--g_conv_count[q] != 0 || (g_xb_pg_flags[q] & WL_XB_PG_CONV) == 0) {
        return WL_XB_PG_NO_PAGE;
    }
    g_xb_pg_flags[q] &= (uint8_t)~WL_XB_PG_CONV;
    return q;
}

// conv_pop undone: page q back at the ring's head as it was, for the slow path's look.
static void conv_unpop(uint32_t q) {
    g_conv_head = (g_conv_head + CONV_RING - 1u) % CONV_RING;
    g_conv_n++;
    g_conv_count[q]++;
    g_xb_pg_flags[q] |= WL_XB_PG_CONV;
}

// A frame from the oldest converted page still resident and a clean file copy (not `keep` - 1,
// pinned or in I/O), or 0 (exception-safe). With g_conv_any, any converted page not stored to since
// its conversion: a clean one gives its frame back (its copy or its zeros stand for it); a dirty one
// goes into the batch with `collect` (the slow path writes it out), else the look stops there (the
// entry back at the head) and leaves it to the slow path when that may take the fault.
static uint32_t conv_take(uint32_t keep, bool collect) {
    for (uint32_t n = 0; n < CONV_LOOK && g_conv_n != 0; n++) {
        uint32_t stamp = 0;
        uint32_t q = conv_pop(&stamp);
        if (q == WL_XB_PG_NO_PAGE) {
            continue;
        }
        uint32_t f = g_xb_pg_frame[q];
        bool file = (g_xb_pg_slot[q] & FILE_SLOT) != 0;
        if (f == 0 || q + 1u == keep || (!file && !g_conv_any) ||
            (g_xb_pg_flags[q] & (WL_XB_PG_PINNED | WL_XB_PG_IO)) != 0) {
            continue;
        }
        wl_xb_mmu_harvest(q, false);
        if (!file) {
            // stored to since: the device's copy no longer stands for it (an ordinary page again); a stamp too
            // old to compare counts as stored to
            if ((g_xb_pg_flags[q] & WL_XB_PG_WATCH) == 0 || (uint32_t)(g_xb_pg_epoch - stamp) >= WL_XB_PG_EPOCH_WINDOW ||
                (int32_t)(g_xb_pg_wgen[q] - stamp) > 0) {
                continue;
            }
            if ((g_xb_pg_flags[q] & WL_XB_PG_DIRTY) != 0) {
                if (collect && g_batch_n < BATCH) {
                    wl_xb_mmu_unmap(q);
                    g_xb_pg_flags[q] |= WL_XB_PG_IO;
                    g_batch[g_batch_n++] = (uint16_t)q;
                    g_st.conv_written++;
                    continue;
                }
                if (!collect && g_in_fault && !g_wr.active && wl_xb_mmu_fault_may_wait()) {
                    conv_unpop(q);
                    g_put_off = true;
                    return 0;
                }
                if (!collect) {
                    continue; // (no slow path to write it: an ordinary page)
                }
                conv_unpop(q); // (the batch is full: for the next look)
                return 0;
            }
        } else if ((g_xb_pg_flags[q] & WL_XB_PG_DIRTY) != 0) {
            continue;
        }
        if (put_off(q)) {
            conv_unpop(q);
            return 0;
        }
        wl_xb_mmu_unmap(q);
        if ((g_xb_pg_flags[q] & WL_XB_PG_DIRTY) != 0) {
            continue; // changed after all (the unmap harvested a C bit): the clock's
        }
        g_evclass = WL_XB_EVICT_CONVERTED;
        evict_clean(q, f);
        g_evclass = WL_XB_EVICT_CLOCK;
        g_st.conv_evictions++;
        return f;
    }
    return 0;
}

// A frame for page `p` without I/O: a free one, a converted page's, or a clean page's the clock
// finds within FAST_LOOK frames (the MMU lock held, or the fault's exception context); 0: none, or
// the look stopped at a page to pack (PACK_PUT_OFF).
static uint32_t frame_near(uint32_t p, uint32_t keep, uint32_t *evicted) {
    g_put_off = false;
    uint32_t f = take_free();
    if (f == 0 && g_conv_n != 0) {
        f = conv_take(keep, false);
        *evicted += f != 0;
    }
    for (uint32_t n = 0; f == 0 && !g_put_off && n < FAST_LOOK; n++) {
        f = clock_step(keep, false);
        *evicted += f != 0;
    }
    if (f != 0) {
        assign(f, p);
    }
    return f;
}

uint32_t wl_xb_pg_frame_fast(uint32_t p, uint32_t keep) {
    uint8_t mode = g_pack; // (the fault may come between a slow path's lock sections)
    g_pack = g_pack_base == PACK_HERE ? PACK_HERE : PACK_PUT_OFF;
    g_in_fault = true;
    uint32_t f = frame_near(p, keep, &g_st.fast_evictions);
    if (f != 0 && g_xb_pg_slot[p] == 0) {
        ck_back(p, f, g_ck_zero, WL_XB_CHECK_ZERO, NULL); // (the caller zero-fills it)
    }
    g_in_fault = false;
    g_pack = mode;
    return f;
}

void wl_xb_pg_span_clock(uint32_t ticks_per_ms) {
    g_span.ticks_per_ms = ticks_per_ms;
    g_span.over_ticks = ticks_per_ms / 10u; // 100 us
}

void wl_xb_pg_span(uint32_t ticks, uint32_t kind) {
    g_span.n[kind]++;
    if (ticks > g_span.max[kind]) {
        g_span.max[kind] = ticks;
    }
    g_span.over[kind] += ticks > g_span.over_ticks;
}

// ---- The swap file ------------------------------------------------------------------------------

static bool slot_is_used(uint32_t s) {
    return (g_slot_used[s >> 5] >> (s & 31u)) & 1u;
}

static void slot_free(uint32_t s) {
    g_slot_used[s >> 5] &= ~(1u << (s & 31u));
    g_slots_used--;
}

// Page `p` forgets its copy: its slot, or its file's bytes. Lock held.
static void copy_drop(uint32_t p) {
    z_forget(p);
    g_xb_pg_flags[p] &= (uint8_t)~WL_XB_PG_RAW;
    uint32_t s = g_xb_pg_slot[p];
    if (s == 0) {
        return;
    }
    if ((s & FILE_SLOT) != 0) {
        g_src[(s & ~FILE_SLOT) - 1u].pages--;
    } else {
        slot_free(s - 1u);
    }
    g_xb_pg_slot[p] = 0;
}

// Takes the free slots from `s` on, at most `want`; how many.
static uint32_t slot_take(uint32_t s, uint32_t want) {
    uint32_t len = 0;
    while (len < want && s + len < g_slots && !slot_is_used(s + len)) {
        g_slot_used[(s + len) >> 5] |= 1u << ((s + len) & 31u);
        len++;
    }
    g_slots_used += len;
    g_slot_cursor = s + len >= g_slots ? 0 : s + len;
    return len;
}

// A run of free slots, at most `want` long, taken: its length (0: the file is full), its first slot
// in `*first`. From the cursor on, wrapping once; first at a free group of SLOT_ALIGN slots (32 KB:
// an SD card's FAT cluster, so that a batch's write goes to the card whole rather than through the
// file system's cache), else at the first free slot.
static uint32_t slot_run(uint32_t want, uint32_t *first) {
    uint32_t groups = g_slots / SLOT_ALIGN;
    uint32_t need = want < SLOT_ALIGN ? want : SLOT_ALIGN;
    for (uint32_t n = 0, s = g_slot_cursor & ~(SLOT_ALIGN - 1u); n < groups; n++, s += SLOT_ALIGN) {
        if (s >= groups * SLOT_ALIGN) {
            s = 0;
        }
        uint32_t k = 0;
        while (k < need && !slot_is_used(s + k)) {
            k++;
        }
        if (k == need) {
            *first = s;
            return slot_take(s, want);
        }
    }
    for (uint32_t scanned = 0, s = g_slot_cursor; scanned < g_slots; scanned++, s = s + 1u >= g_slots ? 0 : s + 1u) {
        if ((s & 31u) == 0 && g_slot_used[s >> 5] == 0xFFFFFFFFu && scanned + 32u <= g_slots) {
            scanned += 31u; // a full word
            s += 31u;
            continue;
        }
        if (slot_is_used(s)) {
            continue;
        }
        *first = s;
        return slot_take(s, want);
    }
    return 0;
}

// The gathered pages from `from` on stay resident (dirty, unmapped: they fault back in cheaply).
static void batch_abandon(uint32_t from) {
    uint32_t lv = wl_xb_mmu_lock();
    for (uint32_t i = from; i < g_batch_n; i++) {
        g_xb_pg_flags[g_batch[i]] &= (uint8_t)~WL_XB_PG_IO;
    }
    g_batch_n = from;
    wl_xb_mmu_unlock(lv);
}

// The write in transit is over (guest lock held): its pages give their frames back, clean with their
// copies in the swap file, except page `keep_p` - 1 (0: none: one a thread waited for), kept resident
// and clean. After a failure they all stay resident and changed, without a copy.
static void write_end(uint32_t keep_p) {
    uint32_t n = g_wr.n, out = 0, kept = 0;
    bool keep = g_wr.keep;
    g_wr.active = false;
    g_wr.keep = false;
    if (g_wr.r == WL_OK) {
        g_st.swap_writes += g_wr.runs;
        g_st.write_bytes += (uint64_t)n * PAGE;
        for (uint32_t i = 0, k = 0; i < g_wr.runs; i++) {
            for (uint32_t j = 0; j < g_wr.len[i]; j++, k++) {
                wl_xb_census_io(WL_XB_CIO_SWAP_OUT, g_batch[k], j == 0);
            }
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t p = g_batch[i];
        // packed before the lock section (its frame is its own while it is IO): interrupts on
        bool early = g_pack_base != PACK_HERE && g_wr.r == WL_OK && p + 1u != keep_p && !keep && z_wants(p);
        uint32_t zn = early ? z_pack(wl_xb_mmu_frame_ptr(p, g_xb_pg_frame[p])) : 0u;
        uint32_t lv = wl_xb_mmu_lock();
        if (g_wr.r != WL_OK) {
            copy_drop(p);
            g_xb_pg_flags[p] &= (uint8_t)~WL_XB_PG_IO; // (still DIRTY)
        } else if (p + 1u == keep_p) {
            g_xb_pg_flags[p] = (uint8_t)((g_xb_pg_flags[p] & ~(WL_XB_PG_IO | WL_XB_PG_DIRTY)) | WL_XB_PG_REF);
        } else if (keep) {
            // laundered: clean in its frame, its copy in the swap file (unmapped: its next touch maps it)
            g_xb_pg_flags[p] &= (uint8_t)~(WL_XB_PG_IO | WL_XB_PG_DIRTY);
            kept++;
        } else {
            uint32_t f = g_xb_pg_frame[p];
            if (!early) {
                z_put(p, wl_xb_mmu_frame_ptr(p, f)); // (clean now, its copy in the swap file)
            } else if (z_wants(p)) {
                z_insert(p, zn);
            }
            if (g_ck_on) {
                // the frame as it went to the card (unmapped and IO since: no store reaches it)
                uint32_t h = ck_hash(wl_xb_mmu_frame_ptr(p, f));
                g_ck.compared[WL_XB_CHECK_WRITTEN]++;
                if (h != g_ck_bhash[i]) {
                    ck_bad(p, f, g_ck_bhash[i], h, WL_XB_CHECK_WRITTEN, 0, wl_xb_current());
                }
                ck_went(p, f, g_ck_bhash[i]);
            }
            g_xb_pg_frame[p] = 0;
            g_xb_pg_flags[p] &= (uint8_t)~(WL_XB_PG_IO | WL_XB_PG_DIRTY | WL_XB_PG_REF);
            give_free(f);
            wl_xb_mmu_frame_drop(p, f);
            g_evclass = WL_XB_EVICT_WRITTEN;
            stamp_evicted(p);
            g_evclass = WL_XB_EVICT_CLOCK;
            out++;
        }
        wl_xb_mmu_unlock(lv);
    }
    g_st.swap_outs += out;
    g_st.evictions += out;
    g_st.launders += kept;
    g_st.launder_writes += kept != 0;
    g_batch_n = 0;
    ck_flush();
}

// Waits for the write in transit and ends it, the guest lock kept (its writer needs only the card's
// lock, and the one waiting may be a DPC), keeping page `keep_p` - 1 resident (0: none).
static WlResult write_wait(uint32_t keep_p) {
    for (;;) {
        wl_xb_card_lock();
        bool done = g_wr.done;
        wl_xb_card_unlock();
        if (done) {
            break;
        }
        wl_platform_thread_sleep_ms(1); // its writer has not reached the card yet
    }
    g_st.transit_waits++;
    WlResult r = g_wr.r;
    write_end(keep_p);
    return r != WL_OK ? WL_ERR_IO : WL_OK;
}

// Whether page p is one the write in transit has.
static bool in_write(uint32_t p) {
    for (uint32_t i = 0; g_wr.active && i < g_wr.n; i++) {
        if (g_batch[i] == p) {
            return true;
        }
    }
    return false;
}

// Writes the gathered dirty pages (unmapped, marked IO) to consecutive slots and takes their
// frames. Lock not held. With `leave` (LEAVE_*) the guest lock is given up while the card works (the write
// in transit meanwhile), as a read back's is, under its conditions (fault) and one more: the lock is
// kept when the thread's own KPCR page is in the batch or has no frame (wl_xb_block_begin reads the
// IRQL there, and a fault there would wait for this write, which comes only after it).
static WlResult batch_write(uint8_t leave) {
    bool device = false;
    int why = held_why(leave, false, &device);
    uint32_t kp1 = why < 0 ? phys_page(wl_xb_current()->kpcr) : 0u;
    uint32_t n = 0, zeroed = 0;
    for (uint32_t i = 0; i < g_batch_n; i++) {
        uint32_t p = g_batch[i];
        const uint8_t *bytes = wl_xb_mmu_frame_ptr(p, g_xb_pg_frame[p]);
        uint32_t lv = wl_xb_mmu_lock();
        copy_drop(p); // its old copy is stale
        if (page_is_zero(bytes)) {
            // zero again (cleared after a store): a zero page, with nothing to write or read back;
            // its bytes and its write epoch stay as they are
            uint32_t f = g_xb_pg_frame[p];
            if (g_ck_on) {
                ck_went(p, f, g_ck_zero);
            }
            g_xb_pg_frame[p] = 0;
            g_xb_pg_flags[p] &= (uint8_t)~(WL_XB_PG_IO | WL_XB_PG_DIRTY | WL_XB_PG_REF);
            give_free(f);
            wl_xb_mmu_frame_drop(p, f);
            g_evclass = WL_XB_EVICT_ZERO;
            stamp_evicted(p);
            g_evclass = WL_XB_EVICT_CLOCK;
            wl_xb_mmu_unlock(lv);
            zeroed++;
            continue;
        }
        wl_xb_mmu_unlock(lv);
        memcpy(g_io + n * PAGE, bytes, PAGE);
        if (g_ck_on) {
            g_ck_bhash[n] = ck_hash(g_io + n * PAGE); // (the bytes the card gets)
        }
        g_batch[n++] = (uint16_t)p;
    }
    g_batch_n = n;
    g_st.zero_outs += zeroed;
    g_st.evictions += zeroed;
    // the slots, chosen before the card works (their table is the guest lock's)
    uint32_t done = 0, runs = 0;
    while (done < n) {
        uint32_t first = 0;
        uint32_t lv = wl_xb_mmu_lock();
        uint32_t len = slot_run(n - done, &first);
        for (uint32_t k = 0; k < len; k++) {
            g_xb_pg_slot[g_batch[done + k]] = (uint16_t)(first + k + 1u);
        }
        wl_xb_mmu_unlock(lv);
        if (len == 0) {
            WL_LOG_E(TAG, "the swap file is full (%u pages)", (unsigned)g_slots);
            batch_abandon(done); // what is written goes; the rest stays resident
            n = done;
            break;
        }
        g_wr.first[runs] = (uint16_t)first;
        g_wr.len[runs++] = (uint16_t)len;
        done += len;
    }
    if (n == 0) {
        g_batch_n = 0;
        return zeroed != 0 ? WL_OK : WL_ERR_NOMEM;
    }
    if (why < 0 && (kp1 == 0 || g_xb_pg_frame[kp1 - 1u] == 0 || (g_xb_pg_flags[kp1 - 1u] & WL_XB_PG_IO) != 0)) {
        why = WL_XB_HELD_KPCR;
    }
    g_wr.active = true;
    g_wr.done = false;
    g_wr.r = WL_OK;
    g_wr.n = n;
    g_wr.runs = runs;
    uint32_t gen = ++g_wr.gen;
    WlXbThread *self = NULL;
    bool gated = false;
    if (why < 0) {
        self = lock_go(device, &gated, &why); // (NULL: the lock kept: the deterministic mode, a raised IRQL)
    }
    uint64_t t0 = wl_platform_time_us(); // (a wait for the card counts: with the lock kept, it was held)
    WlResult r = WL_OK;
    for (uint32_t i = 0, at = 0; i < runs && r == WL_OK; at += g_wr.len[i++]) {
        // (another thread's read back, or the kernel's I/O, may be on the card outside the guest lock)
        wl_xb_card_lock();
        r = wl_platform_fs_write_at(g_swap, (uint64_t)g_wr.first[i] * PAGE, g_io + at * PAGE,
                                    (uint32_t)g_wr.len[i] * PAGE);
        if (r != WL_OK || i + 1u == runs) {
            g_wr.r = r;
            g_wr.done = true;
        }
        wl_xb_card_unlock();
    }
    uint64_t t9 = wl_platform_time_us();
    lock_back(self, gated);
    io_done(t9 - t0, self == NULL, why, true);
    if (r != WL_OK) {
        WL_LOG_E(TAG, "swap file write of %u pages: %s", (unsigned)n, wl_result_name(r));
    }
    if (g_wr.active && g_wr.gen == gen) {
        write_end(0); // (else a thread that met one of its pages, or needed a frame, ended it)
    }
    return r != WL_OK ? WL_ERR_IO : WL_OK;
}

// A frame for the slow path: a free one, a clean page's, or a batch written out (the guest lock
// given up meanwhile by `leave`: LEAVE_*). Lock not held. With a write in transit (another thread's, the
// lock given up) no batch is gathered: a clean page, else a wait for that write's frames.
static WlResult frame_slow(uint32_t keep, uint8_t leave, uint32_t *out) {
    for (uint32_t tries = 0; tries < 8u; tries++) {
        bool collect = g_swap != NULL && !g_wr.active;
        uint32_t lv = wl_xb_mmu_lock();
        uint32_t f = take_free();
        if (f == 0 && g_conv_n != 0) {
            f = conv_take(keep, collect);
        }
        wl_xb_mmu_unlock(lv);
        z_late();
        if (collect && g_batch_n != 0) {
            // converted pages gathered (dirty, not stored to since): written out, their frames free, before the
            // clock looks
            WlResult wr = batch_write(tries < 4u ? leave : (uint8_t)LEAVE_KEEP);
            if (f != 0) {
                *out = f;
                return WL_OK;
            }
            if (wr != WL_OK) {
                *out = 0;
                return wr;
            }
            continue;
        }
        // two rounds clear every R bit and come back to the pages not used since
        for (uint32_t n = 0; f == 0 && n < 2u * g_xb_pg_frames + 2u; n++) {
            lv = wl_xb_mmu_lock();
            f = clock_step(keep, collect);
            wl_xb_mmu_unlock(lv);
            z_late();
            if (collect && g_batch_n == BATCH) {
                break;
            }
        }
        if (f != 0) {
            if (collect && g_launder && g_batch_n >= LAUNDER_MIN) {
                // laundering: the dirty pages passed unused are written too, and keep their frames
                // clean (a failure leaves them dirty; the frame had stands either way)
                g_wr.keep = true;
                (void)batch_write(tries < 4u ? leave : (uint8_t)LEAVE_KEEP);
                if (!g_wr.active) {
                    g_wr.keep = false; // (ended, or never begun: nothing to write)
                }
            } else if (collect) {
                batch_abandon(0); // a clean page was had: nothing written
            }
            *out = f;
            return WL_OK;
        }
        WlResult r = WL_ERR_NOMEM;
        if (g_wr.active) {
            r = write_wait(0); // its frames come free
        } else if (g_batch_n != 0) {
            r = batch_write(tries < 4u ? leave : (uint8_t)LEAVE_KEEP); // (then the lock kept: the frames are this thread's)
        }
        if (r != WL_OK) {
            *out = 0;
            return r;
        }
        // (the frames written out are free now, or went to other threads while the lock was given
        // up: again)
    }
    *out = 0;
    return WL_ERR_NOMEM;
}

// A page read back with the guest lock given up (wl_xb_pg_touch) is in transit: unmapped, marked
// IO, its frame its own. Its record is taken and freed by its reader with the guest lock held;
// `done` and `r` are set under the card's lock once its bytes are in the frame. Another thread that
// meets the page (a touch, a free, a move, a pin, a forget: the guest lock held) waits for `done`
// and ends the read for it (transit_wait): the page is read once and its frame handed out once.
#define TRANSITS 8u // pages in transit at once (a thread each); with none free the lock is kept
static struct {
    uint32_t p1;        // the page + 1, 0: free
    uint32_t run, step; // with the pages read ahead in the same read (a device's fault): p + k step, k < run
    bool ended;         // its flags are a read page's (by its reader or a waiter)
    volatile bool done; // (under the card's lock)
    WlResult r;
} g_transit[TRANSITS];

// The physical page under guest VA `va`, + 1 (0: none): user space through its table, the window
// and its tiled alias as they are.
static uint32_t phys_page(uint32_t va) {
    if (va < WL_XB_USER_LIMIT) {
        return g_xb_va2phys != NULL ? g_xb_va2phys[va >> WL_XB_PAGE_SHIFT] : 0u;
    }
    uint32_t base = va >= WL_XB_TILED ? WL_XB_TILED : WL_XB_WINDOW;
    uint32_t p = (va - base) >> WL_XB_PAGE_SHIFT;
    return va >= WL_XB_WINDOW && p < g_xb_ram_pages ? p + 1u : 0u;
}

static uint32_t transit_of(uint32_t p) {
    for (uint32_t t = 0; t < TRANSITS; t++) {
        if (g_transit[t].p1 == 0 || g_transit[t].ended) {
            continue;
        }
        for (uint32_t k = 0, lead = g_transit[t].p1 - 1u; k < g_transit[t].run; k++) {
            if (lead + k * g_transit[t].step == p) {
                return t + 1u;
            }
        }
    }
    return 0;
}

// Page p's read is over: its flags as a page just read (left as they are after a failure: a crash).
static void read_end(uint32_t p, WlResult r) {
    if (r != WL_OK) {
        return;
    }
    uint32_t lv = wl_xb_mmu_lock();
    g_xb_pg_flags[p] =
        (uint8_t)((g_xb_pg_flags[p] & ~(WL_XB_PG_IO | WL_XB_PG_DIRTY)) | WL_XB_PG_REF);
    wl_xb_mmu_unlock(lv);
}

// A read of page p and the run - 1 pages after it at p + k step is over (read_end), by its reader or
// a thread that met one of them in transit: the pages read ahead are clean and not used yet (the
// clock's first choice if they stay so); after a failure they go back to their file.
static void run_end(uint32_t p, uint32_t run, uint32_t step, WlResult r) {
    read_end(p, r);
    if (run <= 1u) {
        return;
    }
    uint32_t lv = wl_xb_mmu_lock();
    for (uint32_t k = 1; k < run; k++) {
        uint32_t q = p + k * step;
        g_xb_pg_flags[q] &= (uint8_t)~(WL_XB_PG_IO | WL_XB_PG_DIRTY | WL_XB_PG_REF);
        g_xb_pg_flags[q] |= WL_XB_PG_AHEAD;
        if (r != WL_OK) {
            uint32_t fq = g_xb_pg_frame[q];
            g_xb_pg_frame[q] = 0;
            give_free(fq);
            wl_xb_mmu_frame_drop(q, fq);
        }
    }
    wl_xb_mmu_unlock(lv);
}

// Waits for transit record t1 - 1's read and ends it, the guest lock kept: its reader needs only
// the card's lock (and the one waiting may be a DPC, which cannot give the guest lock up).
static WlResult transit_wait(uint32_t t1) {
    uint32_t t = t1 - 1u;
    for (;;) {
        wl_xb_card_lock();
        bool done = g_transit[t].done;
        wl_xb_card_unlock();
        if (done) {
            break;
        }
        wl_platform_thread_sleep_ms(1); // its reader has not reached the card yet
    }
    g_st.transit_waits++;
    if (!g_transit[t].ended) {
        g_transit[t].ended = true;
        run_end(g_transit[t].p1 - 1u, g_transit[t].run, g_transit[t].step, g_transit[t].r);
    }
    return g_transit[t].r != WL_OK ? WL_ERR_IO : WL_OK;
}

// A page in transit (read back, or in a write) is waited for (guest lock held): its tables are the
// lock's again, and it is resident.
static WlResult settle(uint32_t p) {
    if ((g_xb_pg_flags[p] & WL_XB_PG_IO) == 0) {
        return WL_OK;
    }
    uint32_t t1 = transit_of(p);
    if (t1 != 0) {
        return transit_wait(t1);
    }
    return in_write(p) ? write_wait(p + 1u) : WL_ERR_STATE; // (written out: kept resident, clean)
}

// The file copies after page p (slot `slot`) at the following offsets, at pages p + step, p +
// 2 step, ...: given frames had without I/O and marked IO, up to RUN pages with p. Returns the
// run's length (1: p alone). Guest lock held.
static uint32_t read_ahead(uint32_t p, uint32_t slot, uint32_t step, uint32_t keep) {
    uint32_t run = 1;
    while (run < RUN) {
        uint32_t q = p + run * step;
        if (q >= g_xb_ram_pages || g_xb_pg_slot[q] != slot || g_foff[q] != g_foff[p] + run * PAGE ||
            g_xb_pg_frame[q] != 0 || (g_xb_pg_flags[q] & (WL_XB_PG_IO | WL_XB_PG_PINNED)) != 0) {
            break;
        }
        uint32_t lv = wl_xb_mmu_lock();
        uint32_t evicted = 0;
        g_assign_ahead = true;
        uint32_t fq = frame_near(q, keep, &evicted);
        g_assign_ahead = false;
        if (fq != 0) {
            g_xb_pg_flags[q] |= WL_XB_PG_IO;
        }
        wl_xb_mmu_unlock(lv);
        z_late(); // (before the frame is read into)
        if (fq == 0) {
            break;
        }
        run++;
    }
    return run;
}

static WlResult fault(uint32_t p, uint32_t keep, uint8_t leave) {
    if (g_xb_pg_frames == 0 || p >= g_xb_ram_pages) {
        return WL_ERR_STATE;
    }
    if ((g_xb_pg_flags[p] & WL_XB_PG_IO) != 0) {
        return settle(p); // another thread reads it back
    }
    if (g_xb_pg_frame[p] != 0) {
        return WL_OK;
    }
    uint32_t f = 0;
    WlResult r = frame_slow(keep, leave, &f);
    if (r != WL_OK) {
        return r;
    }
    uint32_t lv = wl_xb_mmu_lock();
    if (g_xb_pg_frame[p] != 0 || (g_xb_pg_flags[p] & WL_XB_PG_IO) != 0) {
        // brought in by another thread while a write gave the lock up (or in transit now)
        give_free(f);
        wl_xb_mmu_unlock(lv);
        return settle(p);
    }
    g_who_now = who_now();
    assign(f, p);
    g_who_now = RET_WHO_FAULT;
    uint32_t slot = g_xb_pg_slot[p];
    if (slot != 0) {
        g_xb_pg_flags[p] |= WL_XB_PG_IO;
    }
    // in the page cache: its entry copied out here (an eviction in exception context may write over
    // it), unpacked below with the frame the page's own while it is IO
    uint32_t zn = slot != 0 && g_zframes != 0 && g_zloc[p] != 0 ? z_take(p) : 0u;
    wl_xb_mmu_unlock(lv);
    if (slot == 0) {
        wl_xb_mmu_frame_zero(p, f);
        ck_back(p, f, g_ck_zero, WL_XB_CHECK_ZERO, wl_xb_current());
        read_end(p, WL_OK);
        return WL_OK;
    }
    if (zn != 0) {
        if (wl_xb_page_unpack(g_zspan, zn, wl_xb_mmu_frame_ptr(p, f))) {
            ck_back_frame(p, f, WL_XB_CHECK_CACHE, wl_xb_current());
            g_st.z_hits++;
            wl_xb_census_io(WL_XB_CIO_ZHIT, p, false);
            read_end(p, WL_OK);
            return WL_OK;
        }
        WL_LOG_E(TAG, "page %u's entry in the page cache does not unpack: read instead", (unsigned)p);
        lv = wl_xb_mmu_lock();
        z_forget(p);
        wl_xb_mmu_unlock(lv);
    }
    g_st.z_misses += g_zframes != 0;
    bool file = (slot & FILE_SLOT) != 0;
    WlPlatformFile *from = file ? g_src[(slot & ~FILE_SLOT) - 1u].file : g_swap;
    uint64_t at = file ? g_foff[p] : (uint64_t)(slot - 1u) * PAGE;
    // the card's work without the guest lock where it can be given up: the others run meanwhile
    // (not inside a kernel call: its C code expects the lock throughout; inside a device's emulation
    // only when its model can be gated meanwhile: wl_xb_mem_set_device_gate)
    // (nor for the thread's own KPCR page: wl_xb_block_begin reads the IRQL there, and with the page
    // in transit that read would wait for its own read, which comes only after it: a hang with the
    // lock held, seen when a thread's first look at its KPCR came after that page went to swap)
    bool device = false;
    WlXbThread *cur = wl_xb_current();
    int why = held_why(leave, cur != NULL && phys_page(cur->kpcr) == p + 1u, &device);
    uint32_t t1 = 0;
    for (uint32_t t = 0; why < 0 && t1 == 0 && t < TRANSITS; t++) {
        if (g_transit[t].p1 == 0) {
            t1 = t + 1u;
        }
    }
    if (why < 0 && t1 == 0) {
        why = WL_XB_HELD_TRANSITS;
    }
    // With the lock kept (a device's or the kernel's own access: the NV2A walks a buffer page after
    // page), the file copies after it at the following offsets come in the same read, as far as
    // frames are at hand without I/O: the card's time is mostly its seek, not its bytes. So too for a
    // device's fault that gives the lock up (the pages read ahead in transit with it).
    // (the pages above it, or below it: a buffer's pages may come in either order)
    // (before the lock goes for a device: its pages read ahead are in transit with it; else after,
    // when it was kept: the deterministic mode reads as it did)
    uint32_t run = 1, step = 1;
    bool ahead = t1 == 0 || device || leave == LEAVE_KERNEL; // (a kernel call's buffer: as a device's)
    for (uint32_t dir = 0; ahead && file && !g_wr.active && run == 1u && dir < 2u; dir++) {
        step = dir == 0 ? 1u : (uint32_t)-1;
        run = read_ahead(p, slot, step, keep);
    }
    WlXbThread *self = NULL;
    bool gated = false;
    if (t1 != 0) {
        g_transit[t1 - 1u].p1 = p + 1u;
        g_transit[t1 - 1u].run = run;
        g_transit[t1 - 1u].step = step;
        g_transit[t1 - 1u].ended = false;
        g_transit[t1 - 1u].done = false;
        self = lock_go(device, &gated, &why);
        if (self == NULL) {
            g_transit[t1 - 1u].p1 = 0; // the lock kept (the deterministic mode, a raised IRQL)
            t1 = 0;
        }
    }
    for (uint32_t dir = 0; !ahead && t1 == 0 && file && !g_wr.active && run == 1u && dir < 2u; dir++) {
        step = dir == 0 ? 1u : (uint32_t)-1;
        run = read_ahead(p, slot, step, keep);
    }
    // the card's lock: the kernel may read the same handle outside the guest lock, and g_in is one
    // (RUN pages: the reader's while it holds the card's lock, the guest lock given up or not)
    uint8_t *buf = g_in;
    uint64_t t0 =
        wl_platform_time_us(); // (a wait for the card counts: with the lock kept, it was held)
    wl_xb_card_lock();
    r = wl_platform_fs_read_at(from, at, buf, run * PAGE);
    uint64_t t9 = wl_platform_time_us();
    if (r == WL_OK) {
        // (its frames: no one else's while they are IO)
        for (uint32_t k = 0; k < run; k++) {
            uint32_t q = p + k * step;
            memcpy(wl_xb_mmu_frame_ptr(q, g_xb_pg_frame[q]), buf + k * PAGE, PAGE);
            // (before `done`: the pages are this read's until a waiter ends it)
            ck_back_frame(q, g_xb_pg_frame[q], k != 0 ? WL_XB_CHECK_AHEAD : file ? WL_XB_CHECK_FILE : WL_XB_CHECK_SWAP,
                          cur);
        }
    }
    if (t1 != 0) {
        g_transit[t1 - 1u].r = r;
        g_transit[t1 - 1u].done = true;
    }
    wl_xb_card_unlock();
    lock_back(self, gated);
    io_done(t9 - t0, self == NULL, why, false);
    if (r != WL_OK) {
        if (file) {
            WL_LOG_E(TAG, "file read of page %u (at %u): %s", (unsigned)p, (unsigned)at,
                     wl_result_name(r));
        } else {
            WL_LOG_E(TAG, "swap file read of slot %u: %s", (unsigned)(slot - 1u),
                     wl_result_name(r));
        }
    } else if (file) {
        g_st.file_ins++;
        g_st.file_ahead += run - 1u;
        wl_xb_census_io(WL_XB_CIO_FILE_IN, p, true);
        for (uint32_t k = 1; k < run; k++) {
            wl_xb_census_io(WL_XB_CIO_AHEAD, p + k * step, false);
        }
    } else {
        g_st.swap_ins++;
        g_st.read_bytes += PAGE;
        wl_xb_census_io(WL_XB_CIO_SWAP_IN, p, true);
    }
    if (t1 != 0) {
        if (!g_transit[t1 - 1u].ended) {
            g_transit[t1 - 1u].ended = true;
            run_end(p, run, step, r);
        }
        g_transit[t1 - 1u].p1 = 0;
    } else {
        run_end(p, run, step, r);
    }
    return r != WL_OK ? WL_ERR_IO : WL_OK;
}

WlResult wl_xb_pg_fault(uint32_t p, uint32_t keep) {
    WlResult r = fault(p, keep, LEAVE_KEEP);
    ck_flush();
    return r;
}

WlResult wl_xb_pg_touch(uint32_t p, uint32_t keep) {
    WlResult r = fault(p, keep, LEAVE_OWN);
    ck_flush();
    return r;
}

void wl_xb_mem_set_kernel_touch_off(bool off) {
    g_kern_touch_off = off;
}

void wl_xb_mem_set_retire_old(bool old) {
    g_retire_old = old;
}

uint32_t wl_xb_pg_kernel_touch(uint32_t va, uint32_t n, bool fills) {
    WlXbThread *cur = wl_xb_current();
    if (g_xb_pg_frames == 0 || n == 0 || g_kern_touch_off || wl_xb_deterministic() || cur == NULL ||
        cur->kernel_depth == 0 || (uint64_t)va + n > 0x100000000ull) {
        return 0; // (the deterministic mode: its faults come where they did, the lock kept)
    }
    uint32_t first = va & ~(PAGE - 1u), last = (va + n - 1u) & ~(PAGE - 1u), brought = 0;
    for (uint64_t a = first; a <= last; a += PAGE) {
        bool whole = a >= va && a + PAGE <= (uint64_t)va + n;
        uint32_t p1 = phys_page((uint32_t)a);
        if (p1 == 0 || g_xb_pg_frame[p1 - 1u] != 0 || (g_xb_pg_flags[p1 - 1u] & WL_XB_PG_IO) != 0 ||
            g_xb_pg_slot[p1 - 1u] == 0) {
            continue; // (resident; in transit; zero: its touch reads nothing)
        }
        if (fills && whole) {
            // overwritten whole: its copy goes now, and its touch zero-fills it (the call's own copies
            // may split it, and each would read it back for the bytes the next one writes)
            wl_xb_pg_discard(p1 - 1u, 1);
            g_st.kern_spared++;
            continue;
        }
        if (fault(p1 - 1u, 0, LEAVE_KERNEL) != WL_OK) {
            break; // (its access faults as before, and reports)
        }
        g_st.kern_touched++;
        brought++;
    }
    ck_flush();
    return brought;
}

// ---- Bookkeeping ---------------------------------------------------------------------------------
// ---------------------------------------------------------------------------------

void wl_xb_pg_release(uint32_t p, uint32_t pages) {
    if (g_xb_pg_frames == 0) {
        return;
    }
    for (uint32_t k = p; k < p + pages && k < g_xb_ram_pages; k++) {
        (void)settle(k); // a read back of it ends first (its frame goes with it)
        uint32_t lv = wl_xb_mmu_lock();
        uint32_t f = g_xb_pg_frame[k];
        if (f != 0) {
            wl_xb_mmu_unmap(k);
            g_xb_pg_frame[k] = 0;
            give_free(f);
            wl_xb_mmu_frame_drop(k, f);
        }
        copy_drop(k);
        ck_drop(k);
        if ((g_xb_pg_flags[k] & WL_XB_PG_PINNED) != 0) {
            g_pinned--;
        }
        g_xb_pg_flags[k] = 0;
        g_evstamp[k] = 0;
        wl_xb_pg_wrote(k); // (zero from now on)
        wl_xb_mmu_unlock(lv);
    }
}

void wl_xb_pg_discard(uint32_t p, uint32_t pages) {
    if (g_xb_pg_frames == 0) {
        return;
    }
    for (uint32_t k = p; k < p + pages && k < g_xb_ram_pages; k++) {
        uint32_t lv = wl_xb_mmu_lock();
        if (g_xb_pg_frame[k] == 0 && g_xb_pg_slot[k] != 0 && (g_xb_pg_flags[k] & WL_XB_PG_IO) == 0) {
            copy_drop(k);
            ck_drop(k);
            wl_xb_pg_wrote(k); // (zero until the caller's stores)
            g_st.discards++;
            g_evstamp[k] = 0;
        }
        wl_xb_mmu_unlock(lv);
    }
}

void wl_xb_pg_move(uint32_t from, uint32_t to) {
    if (g_xb_pg_frames == 0) {
        return;
    }
    wl_xb_pg_release(to, 1); // a free page touched through the window may hold a frame
    (void)settle(from);
    uint32_t lv = wl_xb_mmu_lock();
    z_forget(from); // (its entry's header names it)
    wl_xb_mmu_unmap(from);
    g_evstamp[to] = g_evstamp[from];
    g_evstamp[from] = 0;
    if (g_evwhy != NULL) {
        g_evwhy[to] = g_evwhy[from];
    }
    uint32_t f = g_xb_pg_frame[from];
    if (f != 0) {
        wl_xb_mmu_frame_move(from, to, f);
        g_xb_pg_frame[from] = 0;
        assign(f, to);
    }
    g_xb_pg_slot[to] = g_xb_pg_slot[from];
    g_xb_pg_slot[from] = 0;
    if (g_ck_on) {
        g_ck_went[to] = g_ck_went[from]; // (its bytes go with it)
        g_ck_hash[to] = g_ck_hash[from];
        g_ck_stamp[to] = g_ck_stamp[from];
        g_ck_went[from] = 0;
    }
    g_foff[to] = g_foff[from];
    g_xb_pg_flags[to] = (uint8_t)(g_xb_pg_flags[from] & ~WL_XB_PG_CONV); // (the ring names `from`)
    g_xb_pg_flags[from] = 0;
    wl_xb_pg_wrote(from);
    wl_xb_pg_wrote(to);
    if ((g_xb_pg_flags[to] & WL_XB_PG_PINNED) != 0) {
        wl_xb_mmu_pinned(to);
    }
    wl_xb_mmu_unlock(lv);
}

// ---- File copies ---------------------------------------------------------------------------------

uint32_t wl_xb_pg_source(WlPlatformFile *file) {
    if (g_xb_pg_frames == 0 || g_swap == NULL || file == NULL) {
        return 0; // (without a swap file nothing could be read back when a file's copies are forgotten)
    }
    uint32_t free_at = 0;
    for (uint32_t i = 0; i < SOURCES; i++) {
        if (g_src[i].file == file) {
            return i + 1u;
        }
        if (free_at == 0 && (g_src[i].file == NULL || g_src[i].pages == 0)) {
            free_at = i + 1u;
        }
    }
    if (free_at != 0) {
        g_src[free_at - 1u].file = file;
        g_src[free_at - 1u].lo = UINT64_MAX;
        g_src[free_at - 1u].hi = 0;
    }
    return free_at;
}

void wl_xb_pg_filed(uint32_t p, uint32_t source, uint32_t offset) {
    if (g_xb_pg_frames == 0 || p >= g_xb_ram_pages || source == 0 || source > SOURCES) {
        return;
    }
    uint32_t lv = wl_xb_mmu_lock();
    uint8_t fl = g_xb_pg_flags[p];
    // a pinned page's stores are not seen; a zero page (no frame, no slot) stays one
    if ((fl & (WL_XB_PG_PINNED | WL_XB_PG_IO)) == 0 && (g_xb_pg_frame[p] != 0 || g_xb_pg_slot[p] != 0)) {
        if (g_xb_pg_frame[p] != 0) {
            wl_xb_mmu_unmap(p); // the copy's stores harvested; the next store is seen
        }
        copy_drop(p);
        g_xb_pg_flags[p] &= (uint8_t)~(WL_XB_PG_DIRTY | WL_XB_PG_CONV); // (new bytes: not converted yet)
        g_xb_pg_slot[p] = (uint16_t)(FILE_SLOT | source);
        g_foff[p] = offset;
        g_src[source - 1u].pages++;
        if (offset < g_src[source - 1u].lo) {
            g_src[source - 1u].lo = offset;
        }
        if (offset + (uint64_t)PAGE > g_src[source - 1u].hi) {
            g_src[source - 1u].hi = offset + (uint64_t)PAGE;
        }
        g_st.file_copies++;
    }
    wl_xb_mmu_unlock(lv);
}

WlResult wl_xb_pg_forget(WlPlatformFile *file, uint64_t offset, uint64_t bytes) {
    if (g_xb_pg_frames == 0 || file == NULL) {
        return WL_OK;
    }
    uint32_t i = 0;
    while (i < SOURCES && g_src[i].file != file) {
        i++;
    }
    if (i == SOURCES) {
        return WL_OK;
    }
    uint64_t end = bytes > UINT64_MAX - offset ? UINT64_MAX : offset + bytes;
    bool all = offset == 0 && end == UINT64_MAX;
    if (g_src[i].pages == 0 || end <= g_src[i].lo || offset >= g_src[i].hi) {
        if (all) {
            g_src[i].file = NULL;
        }
        return WL_OK;
    }
    uint16_t want = (uint16_t)(FILE_SLOT | (i + 1u));
    WlResult r = WL_OK;
    for (uint32_t k = 0; k < g_xb_ram_pages && g_src[i].pages != 0; k++) {
        if (g_xb_pg_slot[k] != want || g_foff[k] + (uint64_t)PAGE <= offset || g_foff[k] >= end) {
            continue;
        }
        if (settle(k) != WL_OK) { // read back by another thread: its read ends first
            r = WL_ERR_IO;
        }
        if (g_xb_pg_frame[k] == 0) {
            // read back from the file while it still holds the bytes (the clock may take another of
            // its pages meanwhile: one after k is met later, one before it was dirty already)
            r = wl_xb_pg_fault(k, 0);
            if (r != WL_OK) {
                WL_LOG_E(TAG, "page %u lost with its file's copy: %s", (unsigned)k, wl_result_name(r));
            } else {
                g_st.file_forget_ins++;
            }
        }
        uint32_t lv = wl_xb_mmu_lock();
        copy_drop(k);
        g_xb_pg_flags[k] |= WL_XB_PG_DIRTY; // written to the swap file when it goes
        wl_xb_mmu_unlock(lv);
        g_st.file_forgets++;
        wl_xb_census_io(WL_XB_CIO_FORGET, k, false);
    }
    if (all && g_src[i].pages == 0) {
        g_src[i].file = NULL; // (the file may be closed and its handle reused)
    }
    return r;
}

WlResult wl_xb_pg_pin(uint32_t p, bool pin) {
    if (g_xb_pg_frames == 0) {
        return WL_OK; // the OS keeps every page
    }
    if (p >= g_xb_ram_pages) {
        return WL_ERR_RANGE;
    }
    bool pinned = (g_xb_pg_flags[p] & WL_XB_PG_PINNED) != 0;
    if (!pin) {
        if (pinned) {
            uint32_t lv = wl_xb_mmu_lock();
            // its changes were not watched while pinned (the host maps it writable): written out
            // when it goes
            g_xb_pg_flags[p] = (uint8_t)((g_xb_pg_flags[p] & ~WL_XB_PG_PINNED) | WL_XB_PG_DIRTY);
            g_pinned--;
            wl_xb_mmu_unlock(lv);
        }
        return WL_OK;
    }
    if (pinned) {
        return WL_OK;
    }
    if (g_pinned + 1u > g_xb_pg_frames / 2u) {
        return WL_ERR_NOMEM;
    }
    WlResult r = wl_xb_pg_fault(p, 0);
    if (r != WL_OK) {
        return r;
    }
    uint32_t lv = wl_xb_mmu_lock();
    g_xb_pg_flags[p] |= WL_XB_PG_PINNED;
    g_pinned++;
    wl_xb_mmu_pinned(p);
    wl_xb_mmu_unlock(lv);
    return WL_OK;
}

uint32_t wl_xb_pg_watch(uint32_t p, uint32_t pages) {
    if (g_xb_pg_frames == 0 || pages == 0 || p >= g_xb_ram_pages || pages > g_xb_ram_pages - p) {
        return 0;
    }
    bool seen = true;
    uint32_t lv = wl_xb_mmu_lock();
    for (uint32_t k = p; k < p + pages; k++) {
        g_xb_pg_flags[k] |= WL_XB_PG_WATCH;
        seen = wl_xb_mmu_watch(k) && seen;
        if ((uint32_t)(g_xb_pg_epoch - g_xb_pg_wgen[k]) >= WL_XB_PG_EPOCH_WINDOW) {
            g_xb_pg_wgen[k] = g_xb_pg_epoch; // too old to compare across the wrap: the present
            g_xb_pg_wsum[k >> WL_XB_PG_WSUM_SHIFT] = g_xb_pg_epoch; // (still no older than its pages' epochs)
            wl_xb_pg_askgen_move(k); // (an older stamp's answer may change: none kept)
        } else if ((uint32_t)(g_xb_pg_epoch - g_xb_pg_wsum[k >> WL_XB_PG_WSUM_SHIFT]) >= WL_XB_PG_EPOCH_WINDOW) {
            g_xb_pg_wsum[k >> WL_XB_PG_WSUM_SHIFT] = g_xb_pg_epoch; // (too old to compare: the present)
        }
    }
    uint32_t stamp = g_xb_pg_epoch;
    wl_xb_mmu_unlock(lv);
    return seen ? stamp : 0u;
}

void wl_xb_pg_converted(uint32_t p, uint32_t pages) {
    if (g_xb_pg_frames == 0 || g_conv_count == NULL || pages == 0 || p >= g_xb_ram_pages || pages > g_xb_ram_pages - p) {
        return;
    }
    uint32_t lv = wl_xb_mmu_lock();
    for (uint32_t k = p; k < p + pages; k++) {
        if ((!g_conv_any && (g_xb_pg_slot[k] & FILE_SLOT) == 0) || g_conv_count[k] == UINT8_MAX) {
            continue; // ("texfirstold": only a file's copies go first, the card has them)
        }
        if (g_conv_n == CONV_RING) {
            uint32_t gone;
            (void)conv_pop(&gone); // the oldest is forgotten: an ordinary page again
        }
        g_xb_pg_flags[k] |= WL_XB_PG_CONV;
        g_conv[(g_conv_head + g_conv_n) % CONV_RING] = (uint16_t)k;
        g_conv_stamp[(g_conv_head + g_conv_n) % CONV_RING] = g_xb_pg_epoch;
        g_conv_n++;
        g_conv_count[k]++;
    }
    wl_xb_mmu_unlock(lv);
}

// (as before 2026-10-19: every page's mappings looked at, the MMU lock held throughout)
static __attribute__((noinline)) bool written_old(uint32_t p, uint32_t pages, uint32_t stamp) {
    uint32_t lv = wl_xb_mmu_lock();
    bool written = (uint32_t)(g_xb_pg_epoch - stamp) >= WL_XB_PG_EPOCH_WINDOW; // too old: may have been
    for (uint32_t k = p; k < p + pages && !written; k++) {
        g_xb_pg_flags[k] |= WL_XB_PG_WATCH; // (a page freed since lost it)
        written = !wl_xb_mmu_watch(k) || (int32_t)(g_xb_pg_wgen[k] - stamp) > 0;
    }
    wl_xb_mmu_unlock(lv);
    return written;
}

// Whether a page of [p, end) has a write epoch after `stamp`: the summaries of their runs of 16
// pages, and a run's pages only when its summary is newer.
static bool epochs_after(uint32_t p, uint32_t end, uint32_t stamp) {
    const uint32_t sh = WL_XB_PG_WSUM_SHIFT;
    for (uint32_t g = p >> sh, last = (end - 1u) >> sh; g <= last; g++) {
        if ((int32_t)(g_xb_pg_wsum[g] - stamp) > 0) {
            uint32_t k = g << sh > p ? g << sh : p, stop = (g + 1u) << sh < end ? (g + 1u) << sh : end;
            for (; k < stop; k++) {
                if ((int32_t)(g_xb_pg_wgen[k] - stamp) > 0) {
                    return true;
                }
            }
        }
    }
    return false;
}

// The open pages `bits` of word `w` of g_xb_pg_open looked at in the MMU, the lock held for the
// word (at most 32 looks): their C bits harvested into their epochs, the mappings not used since the
// last look gone.
static __attribute__((noinline)) bool open_written(uint32_t w, uint32_t bits, uint32_t stamp) {
    bool written = false;
    uint32_t lv = wl_xb_mmu_lock();
    while (bits != 0 && !written) {
        uint32_t b = (uint32_t)__builtin_ctz(bits), k = (w << 5) | b;
        bits &= bits - 1u;
        g_xb_pg_flags[k] |= WL_XB_PG_WATCH; // (a page freed since lost it)
        uint32_t r = wl_xb_mmu_look(k, (g_xb_pg_flags[k] & WL_XB_PG_PINNED) == 0);
        if ((r & WL_XB_MMU_SEALED) != 0) {
            g_xb_pg_open[w] &= ~(1u << b);
        }
        written = (r & WL_XB_MMU_BLIND) != 0 || (int32_t)(g_xb_pg_wgen[k] - stamp) > 0;
    }
    wl_xb_mmu_unlock(lv);
    return written;
}

// The look (wl_xb_pg_written), and with `kept` (not NULL, 0 on entry) whether its "not written"
// holds while the generation stays for its pages (mem_internal.h, g_xb_pg_askgen): the generation
// read before the first open bit and again after the last, every page's bit clear at the end. A page
// whose bit was clear when its word was read and is set by the end was opened in between: the
// generation moved.
static inline __attribute__((always_inline)) bool written_look(uint32_t p, uint32_t pages, uint32_t stamp, uint32_t *kept) {
    if (stamp == 0 || g_xb_pg_frames == 0 || pages == 0 || p >= g_xb_ram_pages || pages > g_xb_ram_pages - p) {
        return true;
    }
    if (g_old_watch) {
        return written_old(p, pages, stamp);
    }
    if ((uint32_t)(g_xb_pg_epoch - stamp) >= WL_XB_PG_EPOCH_WINDOW) {
        return true; // too old: may have been
    }
    uint32_t gen = 0;
    bool open_left = false;
    if (kept != NULL) {
        gen = __atomic_load_n(&g_xb_pg_askgen[0], __ATOMIC_RELAXED);
        __atomic_signal_fence(__ATOMIC_ACQUIRE); // (the generation before the bits)
    }
    // One pass, 32 pages (a word of g_xb_pg_open) at a time, with interrupts on: the word, then its
    // pages' epochs (a store seen already answers), then the MMU for its pages still open. A page
    // closed when its bit is read was closed by a look that found no mapping left, after taking
    // every store before it into the epochs, and has had none since (a store faults and maps it
    // again, which sets the bit), so its epoch read after the bit is all there is to know; an open
    // page is looked at in the MMU, the lock held. A fault meanwhile only adds sightings and bits.
    const uint32_t end = p + pages;
    for (uint32_t w = p >> 5, last = (end - 1u) >> 5; w <= last; w++) {
        uint32_t lo = w << 5 > p ? w << 5 : p, hi = (w + 1u) << 5 < end ? (w + 1u) << 5 : end;
        uint32_t bits = __atomic_load_n(&g_xb_pg_open[w], __ATOMIC_RELAXED);
        __atomic_signal_fence(__ATOMIC_ACQUIRE); // (the bit before the epochs; one core, or the guest lock)
        if (epochs_after(lo, hi, stamp)) {
            return true;
        }
        bits &= ~0u << (lo & 31u);
        if ((hi & 31u) != 0) {
            bits &= ~(~0u << (hi & 31u));
        }
        if (bits != 0) {
            if (open_written(w, bits, stamp)) {
                return true;
            }
            if (kept != NULL) {
                open_left = open_left || (__atomic_load_n(&g_xb_pg_open[w], __ATOMIC_RELAXED) & bits) != 0;
            }
        }
    }
    if (kept != NULL && !open_left) {
        __atomic_signal_fence(__ATOMIC_ACQUIRE); // (the bits before the generation)
        *kept = __atomic_load_n(&g_xb_pg_askgen[0], __ATOMIC_RELAXED) == gen ? gen : 0u;
    }
    return false;
}

bool wl_xb_pg_written(uint32_t p, uint32_t pages, uint32_t stamp) {
    return written_look(p, pages, stamp, NULL);
}

bool wl_xb_pg_written_kept(uint32_t p, uint32_t pages, uint32_t stamp, uint32_t *kept, uint32_t *bits) {
    *kept = 0;
    *bits = 0;
    bool w = written_look(p, pages, stamp, kept);
    if (*kept != 0) {
        *bits = wl_xb_pg_askbits(p, pages);
    }
    return w;
}

const uint32_t *wl_xb_pg_gen(void) {
    return g_xb_pg_frames != 0 && !g_old_watch ? g_xb_pg_askgen : NULL;
}

void wl_xb_pg_zero_census(uint32_t *dirty_zero, uint32_t *clean_zero) {
    *dirty_zero = *clean_zero = 0;
    for (uint32_t f = 1; f <= g_xb_pg_frames; f++) {
        uint32_t q1 = g_owner[f];
        if (q1 == 0 || (g_xb_pg_flags[q1 - 1u] & WL_XB_PG_IO) != 0) {
            continue;
        }
        uint32_t q = q1 - 1u;
        bool dirty = (g_xb_pg_flags[q] & WL_XB_PG_DIRTY) != 0;
        if ((dirty || g_xb_pg_slot[q] == 0) && page_is_zero(wl_xb_mmu_frame_ptr(q, f))) {
            *(dirty ? dirty_zero : clean_zero) += 1u;
        }
    }
}

void wl_xb_pg_stats(WlXbMemStats *out) {
    out->frames_total = g_xb_pg_frames;
    out->frames_free = g_free_n;
    out->pinned_pages = g_pinned;
    out->evictions = g_st.evictions;
    out->clean_evictions = g_st.clean_evictions;
    out->fast_evictions = g_st.fast_evictions;
    out->swap_ins = g_st.swap_ins;
    out->swap_outs = g_st.swap_outs;
    out->swap_writes = g_st.swap_writes;
    out->zero_outs = g_st.zero_outs;
    out->swap_ins_spared = g_st.discards;
    out->file_copies = g_st.file_copies;
    out->file_evictions = g_st.file_evictions;
    out->converted_evictions = g_st.conv_evictions;
    out->file_ins = g_st.file_ins;
    out->file_ahead = g_st.file_ahead;
    out->file_forgets = g_st.file_forgets;
    out->file_forget_ins = g_st.file_forget_ins;
    out->swap_read_bytes = g_st.read_bytes;
    out->swap_write_bytes = g_st.write_bytes;
    out->swap_us = g_st.io_us;
    out->io_held_us = g_st.io_held_us;
    out->io_held_max_us = g_st.io_held_max_us;
    out->io_unlocked = g_st.io_unlocked;
    out->transit_waits = g_st.transit_waits;
    out->io_device_given_up = g_st.dev_unlocked;
    for (uint32_t k = 0; k < WL_XB_HELD_KINDS; k++) {
        out->io_held_why_us[k] = g_st.held_why_us[k];
        out->io_held_why_n[k] = g_st.held_why_n[k];
    }
    out->swap_slots = g_slots;
    out->swap_slots_used = g_slots_used;
    out->zero_evictions = g_st.zero_evictions;
    out->returns = g_st.returns;
    out->refaults_swap = g_st.refaults_swap;
    for (uint32_t k = 0; k < WL_XB_EVICT_KINDS; k++) {
        out->refaults_by[k] = g_st.refaults_by[k];
    }
    out->refaults_file = g_st.refaults_file;
    out->refaults_zero = g_st.refaults_zero;
    out->ahead_unused = g_st.ahead_unused;
    out->zcache_frames = g_zframes;
    out->zcache_puts = g_st.z_puts;
    out->zcache_raw = g_st.z_raw;
    out->zcache_hits = g_st.z_hits;
    out->zcache_misses = g_st.z_misses;
    out->zcache_packs = g_st.z_packs;
    {
        uint32_t per_ms = g_span.ticks_per_ms;
        out->zcache_pack_us = per_ms != 0 ? g_st.z_pack_ticks * 1000u / per_ms : 0u;
        out->zcache_pack_max_us = per_ms != 0 ? (uint32_t)((uint64_t)g_st.z_pack_max * 1000u / per_ms) : 0u;
    }
    out->zcache_pages = g_zpages;
    out->zcache_bytes = g_zbytes;
    out->fast_packs = g_st.fast_packs;
    out->packs_put_off = g_st.put_off;
    for (uint32_t k = 0; k < WL_XB_SPAN_KINDS; k++) {
        uint32_t per_ms = g_span.ticks_per_ms;
        out->irq_off_max_us[k] = per_ms != 0 ? (uint32_t)((uint64_t)g_span.max[k] * 1000u / per_ms) : 0u;
        out->irq_off_over[k] = g_span.over[k];
        out->irq_off_spans[k] = g_span.n[k];
    }
    out->check_hashed = g_ck.hashed;
    for (uint32_t k = 0; k < WL_XB_CHECK_KINDS; k++) {
        out->check_compared[k] = g_ck.compared[k];
        out->check_bad[k] = g_ck.bad[k];
    }
    out->resident_dirty = out->resident_file = 0;
    for (uint32_t f = 1; f <= g_xb_pg_frames; f++) {
        uint32_t q1 = g_owner[f];
        if (q1 != 0) {
            out->resident_dirty += (g_xb_pg_flags[q1 - 1u] & WL_XB_PG_DIRTY) != 0;
            out->resident_file += (g_xb_pg_slot[q1 - 1u] & FILE_SLOT) != 0;
        }
    }
}

// ---- Frames leaving the paging (frame_loan.h) ----------------------------------------------------
// A retired frame is no page's and not in the free stack: nothing finds it again (the clock passes a
// frame without a page). A changed page in the run is moved to a frame had as a fault has one, and so
// is a pinned one (since 2026-11-06; "frameretireold": a pinned page refuses the run). A try looks at the run
// first and is refused before any page loses its frame when a page of it is in I/O or a frame of it is in
// a fault's hands (a refusal later, for want of a frame, still costs the pages taken before it).

static bool retiring(uint32_t f, uint32_t first, uint32_t count) {
    return f >= first && f - first < count;
}

// Frame `f` taken out of the free stack, if it is there.
static bool free_take(uint32_t f) {
    for (uint32_t i = 0; i < g_free_n; i++) {
        if (g_free[i] == f) {
            g_free[i] = g_free[--g_free_n];
            return true;
        }
    }
    return false;
}

// The tries (wl_xb_pg_retire_text): refused before anything (the paging busy, a page of the run in I/O, a frame
// of it in a fault's hands), at a pinned page ("frameretireold"), or for want of a frame for a changed page; the pages
// that lost their frames to a try refused after them; the pinned pages moved.
enum { RT_BUSY, RT_IO, RT_HANDS, RT_PINNED, RT_NOFRAME, RT_KINDS };
static struct {
    uint32_t tries, done, frames, refused[RT_KINDS], lost, pins_moved;
} g_rt;

// What would refuse the run [first, first + count) now (RT_IO, RT_HANDS), RT_KINDS when nothing: a look that
// changes nothing, the MMU lock held. A frame without a page is free or in a fault's hands (had, not yet given):
// the free stack holds as many of the run's as it has frames without a page, or one is a fault's.
static uint32_t retire_look(uint32_t first, uint32_t count) {
    uint32_t holes = 0, free_in = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t q1 = g_owner[first + i];
        if (q1 == 0) {
            holes++;
        } else if ((g_xb_pg_flags[q1 - 1u] & WL_XB_PG_IO) != 0) {
            return RT_IO;
        }
    }
    for (uint32_t j = 0; j < g_free_n && free_in < holes; j++) {
        free_in += retiring(g_free[j], first, count) ? 1u : 0u;
    }
    return free_in == holes ? (uint32_t)RT_KINDS : (uint32_t)RT_HANDS;
}

bool wl_xb_pg_retire(uint32_t first, uint32_t count, uint32_t *moved) {
    if (count == 0 || count > WL_XB_RETIRE_MAX || first == 0 || first > g_xb_pg_frames ||
        count > g_xb_pg_frames - first + 1u) {
        return false;
    }
    g_rt.tries++;
    if (g_wr.active || g_batch_n != 0 || g_giving_up) {
        g_rt.refused[RT_BUSY]++;
        return false;
    }
    if (!g_retire_old) {
        // looked at first: a try refused takes nothing. Before 2026-11-06 ("frameretireold") the clean pages before
        // the refusal had lost their frames already, and the frames went back free, to be had first by the
        // next faults: on JSRF's title screen in Dolphin the heap's floor looked every vertical blank (the
        // loan's last 1024 KB never given), and each try took ~20 frames from pages in use: 519 161 evictions,
        // 99% of them back within 512 evictions, 3-9 fps
        uint32_t lv = wl_xb_mmu_lock();
        uint32_t why = retire_look(first, count);
        wl_xb_mmu_unlock(lv);
        if (why != RT_KINDS) {
            g_rt.refused[why]++;
            return false;
        }
    }
    bool out[WL_XB_RETIRE_MAX] = {false}; // the run's frames out of the paging so far
    uint32_t n_moved = 0, gone = 0;
    uint32_t why = RT_KINDS;
    bool ok = true;
    for (uint32_t i = 0; i < count && ok; i++) {
        uint32_t f = first + i;
        if (out[i]) {
            continue;
        }
        uint32_t lv = wl_xb_mmu_lock();
        uint32_t q1 = g_owner[f];
        if (q1 == 0) {
            ok = free_take(f); // else in a fault's hands: had, not yet given
            why = ok ? why : (uint32_t)RT_HANDS;
            out[i] = ok;
            wl_xb_mmu_unlock(lv);
            continue;
        }
        uint32_t q = q1 - 1u;
        uint8_t fl = g_xb_pg_flags[q];
        if ((fl & WL_XB_PG_IO) != 0 || ((fl & WL_XB_PG_PINNED) != 0 && g_retire_old)) {
            wl_xb_mmu_unlock(lv);
            why = (fl & WL_XB_PG_IO) != 0 ? (uint32_t)RT_IO : (uint32_t)RT_PINNED;
            ok = false;
            break;
        }
        // a pinned page (KeTickCount's, which the service thread writes without the guest lock) keeps a frame:
        // moved as a changed page is, its PTE put back by its next touch without I/O
        if ((fl & WL_XB_PG_PINNED) == 0) {
            wl_xb_mmu_unmap(q);
            if ((g_xb_pg_flags[q] & WL_XB_PG_DIRTY) == 0) {
                evict_clean(q, f); // its copy (file, slot) or its zeros stand for it
                out[i] = true;
                gone++;
            } else if (page_is_zero(wl_xb_mmu_frame_ptr(q, f))) {
                evict_zero(q, f);
                out[i] = true;
                gone++;
            }
        }
        wl_xb_mmu_unlock(lv);
        z_late(); // (before the frame leaves)
        if (out[i]) {
            continue;
        }
        // a changed page: another frame for it, outside the run (one of the run's that the search
        // frees on the way is out too)
        uint32_t g = 0;
        while (ok && g == 0) {
            ok = frame_slow(q1, false, &g) == WL_OK && g != 0;
            if (ok && retiring(g, first, count)) {
                out[g - first] = true;
                g = 0;
            }
        }
        if (!ok) {
            why = RT_NOFRAME;
            break;
        }
        lv = wl_xb_mmu_lock();
        uint8_t now = g_xb_pg_flags[q];
        if (g_xb_pg_frame[q] == f && (now & WL_XB_PG_IO) == 0 && ((now & WL_XB_PG_PINNED) == 0 || !g_retire_old)) {
            wl_xb_mmu_unmap(q); // (mapped again by a touch meanwhile)
            uint8_t *from = wl_xb_mmu_frame_ptr(q, f), *to = wl_xb_mmu_frame_ptr(q, g);
            ck_reuse(g, q1); // (before its new bytes)
            if (from != to) {
                memcpy(to, from, PAGE); // (the host's frames are the pages': nothing to copy)
            }
            g_owner[f] = 0;
            g_owner[g] = (uint16_t)q1;
            g_xb_pg_frame[q] = (uint16_t)g;
            n_moved++;
            if ((now & WL_XB_PG_PINNED) != 0) {
                wl_xb_mmu_pinned(q); // (the host opens it for good again; the Wii's next touch maps it)
                g_rt.pins_moved++;
            }
        } else if (g_xb_pg_frame[q] != f) {
            give_free(g); // (it went meanwhile: f is free or another's, looked at again)
            i--;
            wl_xb_mmu_unlock(lv);
            continue;
        } else {
            give_free(g);
            ok = false;
        }
        out[i] = ok;
        wl_xb_mmu_unlock(lv);
    }
    if (!ok) {
        uint32_t lv = wl_xb_mmu_lock();
        for (uint32_t i = 0; i < count; i++) {
            if (out[i]) {
                give_free(first + i);
            }
        }
        wl_xb_mmu_unlock(lv);
        g_rt.refused[why < RT_KINDS ? why : (uint32_t)RT_NOFRAME]++;
        g_rt.lost += gone;
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        ck_reuse(first + i, 0); // (the bytes they kept since their pages went, as they leave)
    }
    ck_flush();
    if (moved != NULL) {
        *moved += n_moved;
    }
    g_rt.done++;
    g_rt.frames += count;
    return true;
}

size_t wl_xb_pg_retire_text(char *out, size_t cap) {
    if (cap == 0) {
        return 0;
    }
    out[0] = 0;
    if (g_rt.tries == 0) {
        return 0;
    }
    int w = snprintf(out, cap,
                     "tries %u, done %u (%u frames); refused: busy %u, in I/O %u, a fault's frame %u, pinned %u, no "
                     "frame %u; %u pages evicted by refused tries, %u pinned pages moved",
                     (unsigned)g_rt.tries, (unsigned)g_rt.done, (unsigned)g_rt.frames, (unsigned)g_rt.refused[RT_BUSY],
                     (unsigned)g_rt.refused[RT_IO], (unsigned)g_rt.refused[RT_HANDS],
                     (unsigned)g_rt.refused[RT_PINNED], (unsigned)g_rt.refused[RT_NOFRAME], (unsigned)g_rt.lost,
                     (unsigned)g_rt.pins_moved);
    return w < 0 ? 0u : (size_t)w < cap ? (size_t)w : cap - 1u;
}

void wl_xb_pg_unretire(uint32_t first, uint32_t count) {
    if (count == 0 || count > WL_XB_RETIRE_MAX || first == 0 || first > g_xb_pg_frames ||
        count > g_xb_pg_frames - first + 1u) {
        return;
    }
    uint32_t lv = wl_xb_mmu_lock();
    for (uint32_t i = count; i != 0; i--) {
        give_free(first + i - 1u); // (the run's first frame taken first, as at the start)
    }
    wl_xb_mmu_unlock(lv);
}

// ---- Set-up ------------------------------------------------------------------------------------

static void swap_open(const WlXbMemConfig *cfg) {
    if (cfg->swap_path == NULL || cfg->swap_path[0] == '\0') {
        WL_LOG_W(TAG, "no swap file: only pages with nothing to write give their frames back");
        return;
    }
    uint32_t bytes = cfg->swap_bytes != 0 ? cfg->swap_bytes : cfg->ram_bytes;
    bytes &= ~(PAGE - 1u);
    g_slots = bytes / PAGE;
    if (g_slots > FILE_SLOT - 1u) {
        g_slots = FILE_SLOT - 1u; // slot + 1 is 15 bits (FILE_SLOT marks a file copy)
    }
    g_slot_used = calloc((g_slots + 31u) / 32u, sizeof *g_slot_used);
    g_io = aligned_alloc(64, (BATCH + RUN) * PAGE);
    g_in = g_io != NULL ? g_io + BATCH * PAGE : NULL;
    WlPlatformFile *f = NULL;
    WlResult r = g_slot_used != NULL && g_io != NULL ? wl_platform_fs_open(cfg->swap_path, WL_FILE_READ_WRITE, &f)
                                                     : WL_ERR_NOMEM;
    uint64_t have = r == WL_OK ? wl_platform_fs_size(f) : 0;
    if (r == WL_OK && have < (uint64_t)g_slots * PAGE) {
        // grown once and kept: the card allocates the clusters now, not in the middle of a game
        WL_LOG_I(TAG, "making the swap file %s: %u MB", cfg->swap_path, (unsigned)((g_slots * PAGE) >> 20));
        uint64_t t0 = wl_platform_time_us();
        r = wl_platform_fs_truncate(f, (uint64_t)g_slots * PAGE);
        WL_LOG_I(TAG, "  in %u ms", (unsigned)((wl_platform_time_us() - t0) / 1000u));
    }
    if (r != WL_OK) {
        WL_LOG_W(TAG, "swap file %s: %s; only pages with nothing to write give their frames back", cfg->swap_path,
                 wl_result_name(r));
        if (f != NULL) {
            wl_platform_fs_close(f);
        }
        g_slots = 0;
        return;
    }
    g_swap = f;
    WL_LOG_I(TAG, "swap file %s: %u pages", cfg->swap_path, (unsigned)g_slots);
}

size_t wl_xb_pg_host_bytes(void) {
    if (g_xb_pg_frames == 0) {
        return 0;
    }
    size_t pages = g_xb_ram_pages;
    return (((pages - 1u) >> WL_XB_PG_WSUM_SHIFT) + 1u) * sizeof *g_xb_pg_wsum + (pages + 31u) / 32u * sizeof *g_xb_pg_open +
           pages * (sizeof *g_xb_pg_flags + sizeof *g_xb_pg_frame + sizeof *g_xb_pg_slot + sizeof *g_xb_pg_wgen +
                    sizeof *g_foff + sizeof *g_evstamp + (g_conv_count != NULL ? sizeof *g_conv_count : 0u)) +
           (g_xb_pg_frames + 1u) * sizeof *g_owner + g_xb_pg_frames * sizeof *g_free +
           (g_slot_used != NULL ? (g_slots + 31u) / 32u * sizeof *g_slot_used : 0u) +
           (g_io != NULL ? (BATCH + 1u) * PAGE : 0u) +
           (g_zframes != 0 ? pages * sizeof *g_zloc + g_zframes * sizeof *g_zmem : 0u) +
           (g_ck_on ? pages * (sizeof *g_ck_hash + sizeof *g_ck_stamp + sizeof *g_ck_went) : 0u) +
           (g_ck_fhash != NULL ? (g_xb_pg_frames + g_zframes + 1u) * (sizeof *g_ck_fhash + sizeof *g_ck_fpage) : 0u);
}

// The integrity check's tables (none with "pagecheckoff", or when they cannot be had: logged).
static void ck_init(const WlXbMemConfig *cfg, uint32_t pages, uint32_t frames) {
    if (cfg->page_check_off) {
        WL_LOG_I(TAG, "page check off (pagecheckoff)");
        return;
    }
    g_ck_hash = wl_xb_tables_calloc(pages, sizeof *g_ck_hash);
    g_ck_stamp = wl_xb_tables_calloc(pages, sizeof *g_ck_stamp);
    g_ck_went = wl_xb_tables_calloc(pages, sizeof *g_ck_went);
    // a frame's bytes are its own when two pages see the same bytes through it (the Wii's BAT view);
    // the host's frames are the pages' own memory, which a frame's drop lets go
    g_ck_frames_real = frames >= 1u && wl_xb_mmu_frame_ptr(0, 1) == wl_xb_mmu_frame_ptr(1, 1);
    if (g_ck_frames_real) {
        g_ck_fhash = wl_xb_tables_calloc(frames + 1u, sizeof *g_ck_fhash);
        g_ck_fpage = wl_xb_tables_calloc(frames + 1u, sizeof *g_ck_fpage);
    }
    uint8_t *zero = calloc(1, PAGE);
    if (g_ck_hash == NULL || g_ck_stamp == NULL || g_ck_went == NULL || zero == NULL ||
        (g_ck_frames_real && (g_ck_fhash == NULL || g_ck_fpage == NULL))) {
        WL_LOG_W(TAG, "page check: no memory for its tables: off");
        g_ck_frames_real = false;
        free(zero);
        return;
    }
    g_ck_zero = ck_hash(zero);
    free(zero);
    g_ck_on = true;
    WL_LOG_I(TAG, "page check on: each page hashed as it goes and compared as it comes back%s",
             g_ck_frames_real ? ", each frame as it is used again" : "");
}

WlResult wl_xb_pg_init(const WlXbMemConfig *cfg, uint32_t frames) {
    if (g_xb_pg_frames != 0 || frames == 0 || frames > 0xFFFFu) {
        return WL_ERR_ARG;
    }
    uint32_t pages = cfg->ram_bytes >> WL_XB_PAGE_SHIFT;
    g_xb_pg_flags = wl_xb_tables_calloc(pages, 1);
    g_xb_pg_frame = wl_xb_tables_calloc(pages, sizeof *g_xb_pg_frame);
    g_xb_pg_slot = wl_xb_tables_calloc(pages, sizeof *g_xb_pg_slot);
    g_owner = wl_xb_tables_calloc(frames + 1u, sizeof *g_owner);
    g_free = wl_xb_tables_calloc(frames, sizeof *g_free);
    g_xb_pg_wgen = wl_xb_tables_calloc(pages, sizeof *g_xb_pg_wgen);
    g_foff = wl_xb_tables_calloc(pages, sizeof *g_foff);
    g_evstamp = wl_xb_tables_calloc(pages, sizeof *g_evstamp);
    g_evwhy = wl_xb_tables_calloc(pages, sizeof *g_evwhy); // (a diagnostic: none, no counts)
    g_xb_pg_wsum = wl_xb_tables_calloc(((pages - 1u) >> WL_XB_PG_WSUM_SHIFT) + 1u, sizeof *g_xb_pg_wsum);
    uint32_t *open = wl_xb_tables_calloc((pages + 31u) / 32u, sizeof *g_xb_pg_open);
    if (g_xb_pg_wsum == NULL || open == NULL || g_evstamp == NULL || g_xb_pg_flags == NULL || g_xb_pg_frame == NULL || g_xb_pg_slot == NULL || g_owner == NULL || g_free == NULL ||
        g_xb_pg_wgen == NULL || g_foff == NULL) {
        return WL_ERR_NOMEM;
    }
    // (every page counts as mapped until its first look: what the backend mapped before the core
    // started is not known here)
    memset(open, 0xFF, (pages + 31u) / 32u * sizeof *open);
    g_xb_pg_open = open;
    g_old_watch = cfg->old_watch;
    g_pack_base = g_pack = cfg->pack_irq_off ? PACK_HERE : PACK_LATER;
    g_launder = !cfg->launder_old;
    g_retire_old = cfg->retire_old;
    memset(&g_rt, 0, sizeof g_rt);
    g_conv_any = !cfg->texfirst_old;
    if (!cfg->converted_ordinary) {
        g_conv_count = wl_xb_tables_calloc(pages, sizeof *g_conv_count);
        if (g_conv_count == NULL) {
            return WL_ERR_NOMEM;
        }
    }
    // the page cache's share: the last frames
    uint32_t zbytes = cfg->page_cache_bytes;
    const char *env = getenv("WL_XB_PAGE_CACHE_KB");
    if (env != NULL && env[0] != '\0') {
        zbytes = (uint32_t)strtoul(env, NULL, 10) << 10;
    }
    uint32_t z = zbytes == WL_XB_PAGE_CACHE_AUTO ? (frames >= (16u << 20) / PAGE ? frames / 12u : 0u) : zbytes / PAGE;
    z = z < frames / 4u ? z : frames / 4u;
    if (z != 0) {
        g_zmem = calloc(z, sizeof *g_zmem);
        g_zloc = wl_xb_tables_calloc(pages, sizeof *g_zloc);
        for (uint32_t i = 0; g_zmem != NULL && i < z; i++) {
            g_zmem[i] = wl_xb_mmu_frame_ptr(WL_XB_PG_NO_PAGE, frames - z + 1u + i);
            if (g_zmem[i] == NULL) {
                free(g_zmem);
                g_zmem = NULL;
            }
        }
        if (g_zmem == NULL || g_zloc == NULL) {
            return WL_ERR_NOMEM;
        }
        g_zframes = z;
        frames -= z;
    }
    for (uint32_t f = frames; f >= 1u; f--) {
        g_free[g_free_n++] = (uint16_t)f; // frame 1 comes first
    }
    ck_init(cfg, pages, frames + z);
    swap_open(cfg);
    g_xb_pg_frames = frames;
    WL_LOG_I(TAG, "demand paging over %u frames (%u KB), a page cache of %u KB", (unsigned)frames,
             (unsigned)(frames * (PAGE >> 10)), (unsigned)(z * (PAGE >> 10)));
    return WL_OK;
}
