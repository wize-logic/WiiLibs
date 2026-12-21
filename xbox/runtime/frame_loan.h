// SPDX-License-Identifier: MIT
// Guest frames lent by the host's heap: memory the host side keeps free for its peaks (boot.c's
// keep_free_bytes) serves as guest frames while it is idle, and goes back to the heap, a piece at
// a time, when an allocation would fail (the platform's reclaimer, wl/platform/mem_census.h).
//
// The loan is a run of the paging's frames, [first, first + frames), backed by one block of the
// heap's (the Wii: a pool of its own, wl_xb_mem_init's WlXbMemConfig.frame_pools; the host: the top
// of the frame limit, the heap's cap standing for the block). Its frames are given back from the
// run's end: the pages in them go to other frames (a changed page is copied into one the paging
// frees as it would for a fault, writing to the swap file if it must) or give their frames up as
// the clock would have them, and `give` then hands the run's tail to the heap (the Wii: the block
// shrunk in place, its tail freed; the host: the cap grown). Pieces of LOAN_STEP frames, enough for
// the request.
//
// The reclaimer gives back only on a thread that holds the guest lock (the paging's tables are
// changed under it), and not inside the paging's own I/O; a failure elsewhere fails as it did.
// Frames given back stay the heap's for the rest of the run.
//
// The heap's floor (mem_census.h, since 2026-10-27): a console run's heap fell to 358 KB free (largest
// 148 KB) with 3.3 MB still lent, for the reclaimer gave only when an allocation failed on a thread
// with the guest lock: the SD card's buffer, asked on the log's writer, failed four times. The loan
// now gives back ahead, whatever thread will ask next: every WL_XB_FLOOR_EVERY vertical blanks (a
// hook of the service's, the guest lock held) the heap is looked at, and while it has less than
// WL_HEAP_FLOOR_FREE free or no piece of WL_HEAP_FLOOR_LARGEST, the reclaimer gives what it lacks.
#pragma once

#include "wl/base/base.h"

#define WL_XB_LOAN_STEP 64u        // frames given back at least (256 KB)
#define WL_XB_RETIRE_MAX 256u      // frames wl_xb_pg_retire takes at most at once

// The loan's run now holds its first `frames_left` frames: the rest goes to the heap.
typedef void (*WlXbLoanGiveFn)(void *user, uint32_t frames_left);

// Starts the loan (after wl_xb_mem_init, with paging) and registers the reclaimer; `first` 0: the
// paging's last `frames` frames (the host, whose frames are a count). WL_ERR_ARG when
// the run is not all paging frames (the page cache's are not), WL_ERR_UNSUPPORTED when the
// platform's allocator does not call a reclaimer (nothing registered: the caller frees the block).
WlResult wl_xb_loan_start(uint32_t first, uint32_t frames, WlXbLoanGiveFn give, void *user);
// The reclaimer itself (what wl_xb_loan_start registers; for a test to call).
size_t wl_xb_loan_reclaim(void *user, size_t want);

// The floor on (the default from wl_xb_loan_start) or off (the title folder's "loanlazy",
// WL_XB_LOANLAZY on the host: given back only when an allocation fails, as before).
#define WL_XB_FLOOR_EVERY 15u // vertical blanks between looks (a quarter second)
void wl_xb_loan_floor(bool on);
// The floor's vertical-blank hook (the guest lock held; for a test to call): looks every
// WL_XB_FLOOR_EVERY calls, while the floor is on; and (since 2026-10-27) at the next call
// after a large allocation's nudge, or after a look that was under the floor and got nothing (a
// "dry" one) while frames are still lent.
void wl_xb_loan_floor_vblank(void *user);
// The floor (the default): a look under it asks for WL_HEAP_FLOOR_MARGIN more, the
// overflow's kept blocks count as free, nudges and dry looks bring the next look forward
// (mem_census.h), and the start gives WL_XB_LOAN_AHEAD back at once; old (the title folder's
// "floorold", WL_XB_FLOOROLD on the host; set before wl_xb_loan_start): the first floor, a look every
// WL_XB_FLOOR_EVERY vertical blanks asking for the floor alone, nothing given ahead.
void wl_xb_loan_floor_old(bool old);
// What wl_xb_loan_start gives back at once (the floor on, not old): the host side's boot, which takes
// it within seconds, before the service's first look (on the console: 2048 KB given by its first census, two of
// the pieces as allocations failed, one look at 170 KB free).
#define WL_XB_LOAN_AHEAD ((uint32_t)2048u << 10)

typedef struct {
    uint32_t lent;      // frames lent at the start
    uint32_t left;      // frames still lent
    uint32_t gives;     // pieces given back
    uint32_t refusals;  // reclaims that gave nothing (no guest lock, the paging busy, a page held)
    uint32_t moved;     // changed pages copied to other frames
    uint32_t mapped;    // PTEs found still mapping a frame given back (dropped; the paging should leave 0)
    uint32_t early;     // the floor's looks before the WL_XB_FLOOR_EVERY-th vertical blank (a nudge, a dry look)
    uint32_t ahead;     // bytes given at the start (WL_XB_LOAN_AHEAD)
} WlXbLoanStats;
void wl_xb_loan_stats(WlXbLoanStats *out);

// The paging's part (paging.c; the guest lock held): frames [first, first + count) leave the
// paging for good, count <= WL_XB_RETIRE_MAX. All or nothing: false, with none retired, when a page
// in them is in I/O, a frame is in a fault's hands, the paging is in the middle of a swap write, or no
// other frame can be had (and, with WlXbMemConfig.retire_old, a page is pinned); those first three are
// looked for before any page loses its frame. `moved` (may be NULL) counts the pages copied (changed
// ones, pinned ones).
bool wl_xb_pg_retire(uint32_t first, uint32_t count, uint32_t *moved);
// Frames [first, first + count) that wl_xb_pg_retire took out, back in the paging (free, the guest lock held;
// count <= WL_XB_RETIRE_MAX): the play harness's shot reserve lent again while it is idle (play.h). Only frames
// retired and not given to anyone since: a frame given twice would be two pages'.
void wl_xb_pg_unretire(uint32_t first, uint32_t count);

#if defined(__wii__)
// The backend's part (mem_wii.c): `bytes` of its pools went back to the heap (the census's frames).
void wl_xb_backend_frames_given(uint32_t bytes);
#endif
