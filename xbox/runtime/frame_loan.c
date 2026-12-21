// SPDX-License-Identifier: MIT
// Guest frames lent by the host's heap (frame_loan.h).
#include "xbox/runtime/frame_loan.h"

#include "wl/platform/mem_census.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/irq.h"
#include "xbox/runtime/mem_internal.h"
#include "xbox/runtime/thread.h"

#define TAG "xbloan"

static struct {
    uint32_t first;  // the run's first frame
    uint32_t left;   // frames still lent: [first, first + left)
    WlXbLoanGiveFn give;
    void *user;
    WlXbLoanStats st;
    bool floor_off;    // "loanlazy"
    bool floor_old;    // "floorold": the first floor (no margin, the kept blocks not counted, no nudges)
    bool hooked;       // the vertical blank's hook added
    bool again;        // the last look was under the floor and could not reach it: look at the next one
    uint32_t vblanks;  // the hook's calls since the last look
} g_loan;

static size_t give_back(uint32_t need);

void wl_xb_loan_floor(bool on) {
    g_loan.floor_off = !on;
    if (on && g_loan.give != NULL) {
        wl_platform_heap_set_floor(WL_HEAP_FLOOR_FREE, WL_HEAP_FLOOR_LARGEST);
    } else {
        wl_platform_heap_set_floor(0, 0);
    }
    wl_xb_loan_floor_old(g_loan.floor_old);
}

void wl_xb_loan_floor_old(bool old) {
    g_loan.floor_old = old;
    g_loan.again = false;
    wl_platform_heap_set_floor_margin(old ? 0u : WL_HEAP_FLOOR_MARGIN);
    wl_platform_heap_floor_spare_counted(!old);
}

void wl_xb_loan_floor_vblank(void *user) {
    (void)user;
    if (g_loan.floor_off) {
        return;
    }
    bool due = ++g_loan.vblanks >= WL_XB_FLOOR_EVERY;
    if (!g_loan.floor_old && !due) {
        // a large allocation since (the nudge, taken either way), or the last look short of the floor
        // with frames still lent: this vertical blank's look
        bool nudged = wl_platform_heap_floor_take_nudge();
        if (!nudged && !(g_loan.again && g_loan.left != 0u)) {
            return;
        }
        g_loan.st.early++;
    } else if (!due) {
        return;
    } else if (!g_loan.floor_old) {
        (void)wl_platform_heap_floor_take_nudge(); // (this look serves it)
    }
    g_loan.vblanks = 0;
    WlHeapFloorStats before, after;
    wl_platform_heap_floor_stats(&before);
    (void)wl_platform_heap_floor_check(); // (the reclaimer below gives, the guest lock held)
    wl_platform_heap_floor_stats(&after);
    // under and nothing given (the paging busy, a page held): again at the next vertical blank
    g_loan.again = after.dry != before.dry;
}

WlResult wl_xb_loan_start(uint32_t first, uint32_t frames, WlXbLoanGiveFn give, void *user) {
    if (first == 0 && frames <= g_xb_pg_frames) {
        first = g_xb_pg_frames - frames + 1u;
    }
    if (frames == 0 || give == NULL || first == 0 || first > g_xb_pg_frames || frames > g_xb_pg_frames - first + 1u) {
        return WL_ERR_ARG;
    }
    if (!wl_platform_heap_reclaims()) {
        return WL_ERR_UNSUPPORTED;
    }
    g_loan.first = first;
    g_loan.left = frames;
    g_loan.give = give;
    g_loan.user = user;
    g_loan.st.lent = g_loan.st.left = frames;
    (void)wl_platform_heap_set_reclaim(wl_xb_loan_reclaim, NULL);
    wl_xb_loan_floor(!g_loan.floor_off);
    // the host side's boot, given ahead (before any thread: the paging is the caller's alone)
    if (!g_loan.floor_old && !g_loan.floor_off) {
        g_loan.st.ahead = (uint32_t)give_back(WL_XB_LOAN_AHEAD / WL_XB_PAGE);
    }
    if (!g_loan.hooked) {
        g_loan.hooked = wl_xb_service_add_vblank_hook(wl_xb_loan_floor_vblank, NULL) == WL_OK;
        if (!g_loan.hooked) {
            WL_LOG_W(TAG, "the heap's floor: no vertical blank's hook left (given back only when an allocation fails)");
        }
    }
    return WL_OK;
}

// `need` frames (at most what is lent) from the run's tail to the heap; the bytes given
static size_t give_back(uint32_t need) {
    need = need < g_loan.left ? need : g_loan.left;
    uint32_t done = 0;
    while (done < need) {
        uint32_t k = need - done < WL_XB_RETIRE_MAX ? need - done : WL_XB_RETIRE_MAX;
        uint32_t end = g_loan.left - done; // the run's tail first: [end - k, end)
        if (!wl_xb_pg_retire(g_loan.first + end - k, k, &g_loan.st.moved)) {
            break;
        }
        // no translation left to them once the heap has them (a TARGETVERIFY catch on the console lay in a render
        // target made in former loan memory): the page table searched whole, the TLB invalidated
        g_loan.st.mapped += wl_xb_mmu_frames_unmap_all(g_loan.first + end - k, k);
        done += k;
    }
    if (done == 0) {
        g_loan.st.refusals++;
        return 0;
    }
    g_loan.left -= done;
    g_loan.st.left = g_loan.left;
    g_loan.st.gives++;
    g_loan.give(g_loan.user, g_loan.left);
    return (size_t)done * WL_XB_PAGE;
}

size_t wl_xb_loan_reclaim(void *user, size_t want) {
    (void)user;
    if (g_loan.left == 0) {
        return 0;
    }
    if (!wl_xb_lock_held()) {
        g_loan.st.refusals++;
        return 0;
    }
    // what was asked and a little more (the allocator's headers, an alignment), in whole steps
    size_t pages = (want + (64u << 10) + WL_XB_PAGE - 1u) / WL_XB_PAGE;
    uint32_t need = pages > g_loan.left ? g_loan.left : (uint32_t)pages;
    need = (need + WL_XB_LOAN_STEP - 1u) / WL_XB_LOAN_STEP * WL_XB_LOAN_STEP;
    return give_back(need);
}

void wl_xb_loan_stats(WlXbLoanStats *out) {
    *out = g_loan.st;
}
