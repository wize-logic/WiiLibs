// SPDX-License-Identifier: MIT
// The texture images watched while the GPU may read them (nv2a_texguard.h).
#include "xbox/gpu/nv2a_texguard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/platform.h"

#define TAG "nv2a"
#define SUMMARY_US 10000000u
#define CASES_LOGGED 4u

typedef struct {
    const uint8_t *image;
    uint32_t bytes, sum, gpu_frame;
} Watch;

static struct {
    bool off;
    Watch watch[WL_NV2A_TEXGUARD_IMAGES];
    unsigned count;
    WlNv2aTexGuardStats stats, logged_at; // (logged_at: the counts at the last summary)
    unsigned changed_logged, in_use_logged;
    uint64_t next_summary_us;
} g;

void wl_nv2a_texguard_set_switches(const char *title_dir) {
    char path[WL_FS_PATH_MAX];

    g.off = false;
    if (title_dir != NULL) {
        snprintf(path, sizeof path, "%s/notexguard", title_dir);
        g.off = wl_platform_fs_exists(path);
    }
#if !defined(__wii__)
    g.off = g.off || getenv("WL_XB_NOTEXGUARD") != NULL;
#endif
    WL_LOG_I(TAG, "texture guard: %s", g.off ? "off (notexguard)"
                                             : "on (bound images sampled, again once the GPU retired their frame)");
}

void wl_nv2a_texguard_set_on(bool on) {
    g.off = !on;
}

bool wl_nv2a_texguard_on(void) {
    return !g.off;
}

void wl_nv2a_texguard_reset(void) {
    bool off = g.off;

    memset(&g, 0, sizeof g);
    g.off = off;
}

// the sum of WL_NV2A_TEXGUARD_LINES lines spread over the image and its last (FNV-1a over their words); with
// `from_memory` each line flushed from the processor's cache first, so the read is memory's
static uint32_t sample(const uint8_t *image, uint32_t bytes, bool from_memory) {
    uint32_t lines = bytes >> 5, step, line, sum = 2166136261u, k;

    if (lines == 0) {
        return 0;
    }
    step = lines > WL_NV2A_TEXGUARD_LINES ? lines / WL_NV2A_TEXGUARD_LINES : 1u;
    for (line = 0;; line += step) {
        uint32_t words[8];

        line = line < lines ? line : lines - 1u;
        if (from_memory && ((uintptr_t)image & 31u) == 0) { // (GX's images are 32-byte aligned; a test's malloc may not be)
            wl_gpu_buffer_commit_nosync((void *)(uintptr_t)(image + ((size_t)line << 5)), 32u);
        }
        memcpy(words, image + ((size_t)line << 5), sizeof words);
        for (k = 0; k < 8u; k++) {
            sum = (sum ^ words[k]) * 16777619u;
        }
        if (line == lines - 1u) {
            break;
        }
    }
    return sum;
}

static void drop(unsigned i) {
    g.watch[i] = g.watch[--g.count];
}

void wl_nv2a_texguard_bind(const void *image, size_t bytes, uint32_t gpu_frame) {
    Watch *w;

    if (g.off || image == NULL || bytes < 32u) {
        return;
    }
    if (g.count == WL_NV2A_TEXGUARD_IMAGES) {
        g.stats.lost++;
        return;
    }
    w = &g.watch[g.count++];
    w->image = image;
    w->bytes = (uint32_t)bytes;
    w->gpu_frame = gpu_frame;
    w->sum = sample(image, w->bytes, false);
    g.stats.watched++;
}

void wl_nv2a_texguard_written(const void *image, size_t bytes, bool (*retired)(uint32_t gpu_frame)) {
    const uint8_t *start = image, *end = start + bytes;
    unsigned i;

    for (i = 0; i < g.count;) {
        Watch *w = &g.watch[i];

        if (w->image < end && start < w->image + w->bytes) {
            g.stats.rewritten++;
            if (retired != NULL && !retired(w->gpu_frame)) {
                g.stats.in_use++;
                if (g.in_use_logged++ < CASES_LOGGED) {
                    WL_LOG_W(TAG,
                             "texture guard: an image (%p, %u bytes, bound in GPU frame %u) rewritten while the GPU "
                             "may read it (%p, %u bytes written)",
                             (const void *)w->image, (unsigned)w->bytes, (unsigned)w->gpu_frame, image,
                             (unsigned)bytes);
                }
            }
            drop(i);
            continue;
        }
        i++;
    }
}

void wl_nv2a_texguard_freed(const void *image) {
    unsigned i;

    for (i = 0; i < g.count;) {
        if (g.watch[i].image == image) {
            drop(i);
            continue;
        }
        i++;
    }
}

void wl_nv2a_texguard_waited(void) {
    if (g.count != 0) {
        g.stats.waits++;
    }
    g.count = 0;
}

void wl_nv2a_texguard_frame(bool (*retired)(uint32_t gpu_frame), uint64_t now_us) {
    unsigned i;

    for (i = 0; i < g.count;) {
        Watch *w = &g.watch[i];

        if (retired != NULL && !retired(w->gpu_frame)) {
            i++;
            continue;
        }
        g.stats.checked++;
        if (sample(w->image, w->bytes, true) != w->sum) {
            g.stats.changed++;
            if (g.changed_logged++ < CASES_LOGGED) {
                WL_LOG_W(TAG,
                         "texture guard: an image (%p, %u bytes, bound in GPU frame %u) changed while the GPU could "
                         "read it, not by the texture cache",
                         (const void *)w->image, (unsigned)w->bytes, (unsigned)w->gpu_frame);
            }
        }
        drop(i);
    }
    if (now_us < g.next_summary_us || g.stats.watched == g.logged_at.watched) {
        return;
    }
    g.next_summary_us = now_us + SUMMARY_US;
    WL_LOG_I(TAG,
             "texture guard: %u images watched, %u checked once the GPU retired their frame: %u changed under the "
             "GPU; %u rewritten by the cache, %u of them while the GPU may read them; %u not watched (table full), "
             "%u waits",
             (unsigned)(g.stats.watched - g.logged_at.watched), (unsigned)(g.stats.checked - g.logged_at.checked),
             (unsigned)(g.stats.changed - g.logged_at.changed), (unsigned)(g.stats.rewritten - g.logged_at.rewritten),
             (unsigned)(g.stats.in_use - g.logged_at.in_use), (unsigned)(g.stats.lost - g.logged_at.lost),
             (unsigned)(g.stats.waits - g.logged_at.waits));
    g.logged_at = g.stats;
}

void wl_nv2a_texguard_stats(WlNv2aTexGuardStats *out) {
    *out = g.stats;
}
