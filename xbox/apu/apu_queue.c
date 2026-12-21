// SPDX-License-Identifier: MIT
// How deep the APU's frames are kept queued ahead of a threaded output (apu.h,
// WlXboxApuQueue): deeper after the output ran dry, back to the base after a calm spell.
#include "xbox/apu/apu.h"

void wl_xbox_apu_queue_init(WlXboxApuQueue *q, uint32_t base, uint32_t max) {
    q->base = base;
    q->max = max > base ? max : base;
    q->target = base;
    q->deepest = base;
    q->calm_made = 0;
    q->deeper = 0;
}

uint32_t wl_xbox_apu_queue_want(WlXboxApuQueue *q, uint32_t queued, bool dry) {
    if (dry) {
        q->calm_made = 0;
        if (q->target < q->max) {
            const uint32_t room = q->max - q->target;
            q->target += room < WL_XBOX_APU_QUEUE_DEEPER ? room : WL_XBOX_APU_QUEUE_DEEPER;
            q->deeper++;
            q->deepest = q->target > q->deepest ? q->target : q->deepest;
        }
    }
    return queued < q->target ? q->target - queued : 0u;
}

void wl_xbox_apu_queue_made(WlXboxApuQueue *q, uint32_t frames) {
    if (q->target == q->base) {
        return;
    }
    q->calm_made += frames;
    if (q->calm_made >= WL_XBOX_APU_QUEUE_CALM) {
        q->calm_made = 0;
        const uint32_t over = q->target - q->base;
        q->target -= over < WL_XBOX_APU_QUEUE_BACK ? over : WL_XBOX_APU_QUEUE_BACK;
    }
}
