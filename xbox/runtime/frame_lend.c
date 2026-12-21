// SPDX-License-Identifier: MIT
// A block lent to the guest's frames while it is idle (frame_lend.h).
#include "xbox/runtime/frame_lend.h"

#include "wl/platform/platform.h"
#include "xbox/runtime/frame_loan.h"
#include "xbox/runtime/mem_internal.h"

// the run out of the paging, piece by piece; false (the pieces already out given back) when one fails
static bool retire_run(WlXbLend *l) {
    uint32_t done = 0;
    while (done < l->frames) {
        uint32_t k = l->frames - done < WL_XB_RETIRE_MAX ? l->frames - done : WL_XB_RETIRE_MAX;
        if (!wl_xb_pg_retire(l->first + done, k, &l->moved)) {
            while (done != 0) { // (whole pieces before the one that failed)
                done -= WL_XB_RETIRE_MAX;
                wl_xb_pg_unretire(l->first + done, WL_XB_RETIRE_MAX);
            }
            return false;
        }
        done += k;
    }
    for (done = 0; done < l->frames; done += WL_XB_RETIRE_MAX) {
        uint32_t k = l->frames - done < WL_XB_RETIRE_MAX ? l->frames - done : WL_XB_RETIRE_MAX;
        l->mapped += wl_xb_mmu_frames_unmap_all(l->first + done, k);
    }
    return true;
}

WlResult wl_xb_lend_start(WlXbLend *l, uint32_t first, uint32_t frames) {
    *l = (WlXbLend){0};
    if (frames == 0 || first == 0 || first > g_xb_pg_frames || frames > g_xb_pg_frames - first + 1u) {
        return WL_ERR_ARG;
    }
    l->first = first;
    l->frames = frames;
    l->lent = true; // (the paging's until the run is out)
    if (!retire_run(l)) {
        return WL_ERR_STATE;
    }
    l->lent = false;
    l->moved = 0;
    l->mapped = 0;
    l->up = true;
    return WL_OK;
}

void wl_xb_lend_give(WlXbLend *l) {
    if (!l->up || l->lent) {
        return;
    }
    for (uint32_t done = 0; done < l->frames; done += WL_XB_RETIRE_MAX) {
        uint32_t k = l->frames - done < WL_XB_RETIRE_MAX ? l->frames - done : WL_XB_RETIRE_MAX;
        wl_xb_pg_unretire(l->first + done, k);
    }
    l->lent = true;
    l->gives++;
}

bool wl_xb_lend_take(WlXbLend *l) {
    if (!l->up || !l->lent) {
        return true;
    }
    uint64_t t0 = wl_platform_time_us();
    bool ok = retire_run(l);
    uint64_t us = wl_platform_time_us() - t0;
    l->take_us += us;
    l->take_us_max = us > l->take_us_max ? us : l->take_us_max;
    if (!ok) {
        l->refusals++;
        return false;
    }
    l->lent = false;
    l->takes++;
    return true;
}
