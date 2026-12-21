// SPDX-License-Identifier: MIT
// The frame-rate report (fps.h).
#include "xbox/runtime/fps.h"

#include <stdio.h>
#include <string.h>

#include "wl/platform/platform.h"
#include "xbox/runtime/lean.h"

#define TAG "fps"
// (the lean build logs warnings and up once the title runs: its one report a warning there)
#define FPS_LEVEL (WL_XB_LEAN ? WL_LOG_LEVEL_WARN : WL_LOG_LEVEL_INFO)

static struct {
    WlPlatformMutex m;
    volatile bool started;
    bool ended;
    uint64_t start_us;               // the first window's start
    uint64_t window_us;              // the window under way: its start
    uint32_t window_frames;          // and the frames at its start
    uint32_t window_flips;           // and the flips
    uint16_t run[WL_XB_FPS_WINDOWS]; // the counted windows' rates, tenths of a frame a second
    uint16_t run_flips[WL_XB_FPS_WINDOWS]; // and of a flip a second (the line's rate before 2026-10-31)
    uint32_t run_n;
    uint32_t part_from;              // the part's first window in run[]
    uint32_t part;                   // the part's number (0: before a script's first `log`)
    uint64_t part_us;                // its start
    char label[64];
    uint16_t scratch[WL_XB_FPS_WINDOWS];
} F;

uint32_t wl_xb_fps_median(const uint16_t *tenths, uint32_t n, uint16_t *scratch) {
    if (n == 0u) {
        return 0;
    }
    // (an insertion sort: a few hundred windows, once every 10 s)
    for (uint32_t i = 0; i < n; i++) {
        uint16_t v = tenths[i];
        uint32_t j = i;
        while (j > 0u && scratch[j - 1u] > v) {
            scratch[j] = scratch[j - 1u];
            j--;
        }
        scratch[j] = v;
    }
    return scratch[(n - 1u) / 2u];
}

static void range_of(const uint16_t *tenths, uint32_t n, uint32_t *least, uint32_t *most) {
    *least = n != 0u ? 0xFFFFu : 0u;
    *most = 0;
    for (uint32_t i = 0; i < n; i++) {
        *least = tenths[i] < *least ? tenths[i] : *least;
        *most = tenths[i] > *most ? tenths[i] : *most;
    }
}

void wl_xb_fps_start(uint32_t frames, uint32_t flips, uint64_t now_us) {
    if (F.started) {
        return;
    }
    if (wl_platform_mutex_create(&F.m) != WL_OK) {
        WL_LOG_E(TAG, "no mutex: no frame-rate report");
        return;
    }
    F.start_us = F.window_us = F.part_us = now_us;
    F.window_frames = frames;
    F.window_flips = flips;
    F.started = true;
    WL_LOG(FPS_LEVEL, TAG, "on: the title's frames a second (and its flips) over each %u s window, a median by "
           "script part and run",
           (unsigned)(WL_XB_FPS_WINDOW_US / 1000000u));
}

// `n` in `span` us as tenths a second
static uint32_t tenths_of(uint32_t n, uint64_t span) {
    uint32_t tenths = (uint32_t)(((uint64_t)n * 10000000u + span / 2u) / span);
    return tenths > 0xFFFFu ? 0xFFFFu : tenths;
}

// the window under way ended at `now_us` (F.m held): its line, counted when long enough
static void close_window(uint32_t frames, uint32_t flips, uint64_t now_us, bool cut) {
    uint64_t span = now_us - F.window_us;
    uint32_t n = frames - F.window_frames, nf = flips - F.window_flips;
    if (span < 1000000u) {
        // (under a second, a part begun at once after another's start, or the end right after one: not a window)
        F.window_us = now_us;
        F.window_frames = frames;
        F.window_flips = flips;
        return;
    }
    uint32_t tenths = tenths_of(n, span), ftenths = tenths_of(nf, span);
    bool counted = !cut || span >= WL_XB_FPS_MIN_US;
    if (counted && F.run_n < WL_XB_FPS_WINDOWS) {
        F.run_flips[F.run_n] = (uint16_t)ftenths;
        F.run[F.run_n++] = (uint16_t)tenths;
    }
    uint32_t part_n = F.run_n - F.part_from;
    uint32_t part_med = wl_xb_fps_median(&F.run[F.part_from], part_n, F.scratch);
    uint32_t run_med = wl_xb_fps_median(F.run, F.run_n, F.scratch);
    WL_LOG(FPS_LEVEL, TAG, "%u.%u frames a second, %u.%u flips (%u frames, %u flips in %.1f s%s); part %u median "
           "%u.%u (%u windows); run median %u.%u (%u windows)", (unsigned)(tenths / 10u), (unsigned)(tenths % 10u),
           (unsigned)(ftenths / 10u), (unsigned)(ftenths % 10u), (unsigned)n, (unsigned)nf, (double)span / 1e6,
           counted ? "" : ", cut short: not counted", (unsigned)F.part, (unsigned)(part_med / 10u),
           (unsigned)(part_med % 10u), (unsigned)part_n, (unsigned)(run_med / 10u), (unsigned)(run_med % 10u),
           (unsigned)F.run_n);
    F.window_us = now_us;
    F.window_frames = frames;
    F.window_flips = flips;
}

// windows [from, from + n) of the run: the frames' median and range, then the flips'
static void summary(const char *what, uint32_t from, uint32_t n, uint64_t span_us) {
    if (n == 0u) {
        WL_LOG(FPS_LEVEL, TAG, "%s: no window counted (%.1f s)", what, (double)span_us / 1e6);
        return;
    }
    uint32_t med = wl_xb_fps_median(&F.run[from], n, F.scratch), least, most;
    range_of(&F.run[from], n, &least, &most);
    uint32_t fmed = wl_xb_fps_median(&F.run_flips[from], n, F.scratch), fleast, fmost;
    range_of(&F.run_flips[from], n, &fleast, &fmost);
    WL_LOG(FPS_LEVEL, TAG, "%s: median %u.%u, least %u.%u, most %u.%u frames a second (%u windows, %u s); flips "
           "median %u.%u, least %u.%u, most %u.%u", what, (unsigned)(med / 10u), (unsigned)(med % 10u),
           (unsigned)(least / 10u), (unsigned)(least % 10u), (unsigned)(most / 10u), (unsigned)(most % 10u),
           (unsigned)n, (unsigned)(span_us / 1000000u), (unsigned)(fmed / 10u), (unsigned)(fmed % 10u),
           (unsigned)(fleast / 10u), (unsigned)(fleast % 10u), (unsigned)(fmost / 10u), (unsigned)(fmost % 10u));
}

void wl_xb_fps_poll(uint32_t frames, uint32_t flips, uint64_t now_us) {
    if (!F.started) {
        return;
    }
    wl_platform_mutex_lock(F.m);
    if (!F.ended && now_us - F.window_us >= WL_XB_FPS_WINDOW_US) {
        close_window(frames, flips, now_us, false);
    }
    wl_platform_mutex_unlock(F.m);
}

void wl_xb_fps_mark(const char *label, uint32_t frames, uint32_t flips, uint64_t now_us) {
    if (!F.started) {
        return;
    }
    wl_platform_mutex_lock(F.m);
    if (!F.ended) {
        close_window(frames, flips, now_us, true);
        char what[96];
        snprintf(what, sizeof what, "part %u \"%s\" ended", (unsigned)F.part, F.label);
        summary(what, F.part_from, F.run_n - F.part_from, now_us - F.part_us);
        F.part++;
        F.part_from = F.run_n;
        F.part_us = now_us;
        snprintf(F.label, sizeof F.label, "%s", label != NULL ? label : "");
        WL_LOG(FPS_LEVEL, TAG, "part %u \"%s\" begins at %.1f s", (unsigned)F.part, F.label,
               (double)(now_us - F.start_us) / 1e6);
    }
    wl_platform_mutex_unlock(F.m);
}

void wl_xb_fps_end(const char *why, uint32_t frames, uint32_t flips, uint64_t now_us) {
    if (!F.started) {
        return;
    }
    wl_platform_mutex_lock(F.m);
    if (!F.ended) {
        close_window(frames, flips, now_us, true);
        char what[96];
        snprintf(what, sizeof what, "part %u \"%s\" ended", (unsigned)F.part, F.label);
        summary(what, F.part_from, F.run_n - F.part_from, now_us - F.part_us);
        snprintf(what, sizeof what, "run ended (%s)", why != NULL ? why : "?");
        summary(what, 0, F.run_n, now_us - F.start_us);
        F.ended = true;
    }
    wl_platform_mutex_unlock(F.m);
}
