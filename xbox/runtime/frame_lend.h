// SPDX-License-Identifier: MIT
// A block of the host's that sits idle most of a run lent to the guest's frames while it is idle, and
// taken back whole when its owner needs it (unlike frame_loan.h's, which gives its frames to the heap
// for good). The first such block is the play harness's shot reserve (play.h: 1800 KB, the console's
// picture's bands and the TV's XFB; a census: 1 picture in a 5-minute stream run, 31 in its
// 26-minute testing run), held out of the frames since 2026-10-27; the flight video's ring showed what
// 2.4 MB fewer frames cost (file pages read back 230 times as often).
//
// The block is one of the paging's frame pools (WlXbMemConfig.frame_pools: the Wii; the host's frames
// are a count), a run [first, first + frames) of paging frames, not the page cache's. wl_xb_lend_start
// takes the run out at once (its frames still free then), so the block starts its owner's; given
// (wl_xb_lend_give) its frames go back to the paging's free ones, and taken (wl_xb_lend_take) they leave
// again as frame_loan.h's do: wl_xb_pg_retire moves the changed pages to other frames (the swap file if
// it must) and drops the clean and zero ones, in pieces of WL_XB_RETIRE_MAX, all or nothing, and no
// translation is left to them (wl_xb_mmu_frames_unmap_all). Both with the guest lock held. A take that
// fails (a page pinned or in I/O in the run, the paging in a swap write) leaves the block lent: the owner
// asks again later.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "wl/base/base.h"

typedef struct {
    uint32_t first, frames; // the run (frames 1..)
    bool lent;              // the run is the paging's now
    bool up;
    uint32_t gives, takes;  // times lent, times taken back
    uint32_t refusals;      // takes that failed (the run still lent)
    uint32_t moved;         // changed pages copied to other frames by the takes
    uint32_t mapped;        // translations found still mapping the run at a take (dropped)
    uint64_t take_us, take_us_max; // the takes' time in all, the longest
} WlXbLend;

// The run taken out of the paging now (the block its owner's); WL_ERR_ARG for an empty run or one past the
// paging's frames, WL_ERR_STATE when its frames could not all be had (a page already in one).
WlResult wl_xb_lend_start(WlXbLend *l, uint32_t first, uint32_t frames);
// The block lent to the paging (nothing when it is lent already or not started).
void wl_xb_lend_give(WlXbLend *l);
// The block taken back: true when it is the owner's (it was, or is now), false when the paging could not
// give the run whole now (it stays lent).
bool wl_xb_lend_take(WlXbLend *l);
