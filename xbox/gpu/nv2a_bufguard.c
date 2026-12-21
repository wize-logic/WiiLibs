// SPDX-License-Identifier: MIT
// The memory GX reads by address watched while the GPU may read it (nv2a_bufguard.h).
#include "xbox/gpu/nv2a_bufguard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/fault_note.h"
#include "wl/platform/platform.h"

#define TAG "nv2a"
#define SUMMARY_US 10000000u
#define CASES_LOGGED 4u
#define LINE 32u

typedef struct {
    uintptr_t first;    // the first line's address (32-byte aligned)
    uint32_t lines;     // the lines the range spans
    uint32_t gpu_frame; // the GPU's frame that read it
    uint32_t draw;      // the NV2A draw that handed it to GX (0: not known)
    uint16_t sum[WL_NV2A_BUFGUARD_LINES];
    uint8_t kind, count; // (count: the lines sampled)
} Watch;

static struct {
    bool off;
    Watch watch[WL_NV2A_BUFGUARD_WATCHES];
    unsigned count;
    WlNv2aBufGuardStats stats, logged_at; // (logged_at: the counts at the last summary)
    unsigned changed_logged, unflushed_logged, in_use_logged;
    uint64_t next_summary_us;
} g;

static const char *const k_kind[WL_NV2A_BUFGUARD_KINDS] = {"vertex array", "made ring draw"};

void wl_nv2a_bufguard_set_switches(const char *title_dir) {
    char path[WL_FS_PATH_MAX];

    g.off = false;
    if (title_dir != NULL) {
        snprintf(path, sizeof path, "%s/nobufguard", title_dir);
        g.off = wl_platform_fs_exists(path);
    }
#if !defined(__wii__)
    g.off = g.off || getenv("WL_XB_NOBUFGUARD") != NULL;
#endif
    WL_LOG_I(TAG, "buffer guard: %s",
             g.off ? "off (nobufguard)"
                   : "on (vertex arrays and made ring draws sampled when handed to GX, again once the GPU is past them)");
}

void wl_nv2a_bufguard_set_on(bool on) {
    g.off = !on;
}

bool wl_nv2a_bufguard_on(void) {
    return !g.off;
}

void wl_nv2a_bufguard_reset(void) {
    bool off = g.off;

    memset(&g, 0, sizeof g);
    g.off = off;
}

// the address of the watch's sampled line k: its first, its last and the others spread between
static inline const uint8_t *line_at(const Watch *w, unsigned k) {
    uint32_t n = w->count > 1u ? (uint32_t)((uint64_t)k * (w->lines - 1u) / (w->count - 1u)) : 0u;

    return (const uint8_t *)(w->first + (uintptr_t)n * LINE);
}

// a line's sum (FNV-1a over its words, folded to 16 bits); with `from_memory` the line flushed from the processor's
// cache first, so the read is memory's (as GX reads it; the host has one memory, and its FIFO checker's record of
// what the processor wrote is left as the program made it)
static uint16_t line_sum(const uint8_t *line, bool from_memory) {
    uint32_t words[8], sum = 2166136261u, k;

#if defined(__wii__)
    if (from_memory) {
        wl_gpu_buffer_commit_nosync((void *)(uintptr_t)line, LINE);
    }
#else
    (void)from_memory;
#endif
    memcpy(words, line, sizeof words);
    for (k = 0; k < 8u; k++) {
        sum = (sum ^ words[k]) * 16777619u;
    }
    return (uint16_t)(sum ^ (sum >> 16));
}

static void drop(unsigned i) {
    g.watch[i] = g.watch[--g.count];
}

void wl_nv2a_bufguard_submit(WlNv2aBufGuardKind kind, const void *memory, size_t bytes, uint32_t gpu_frame,
                             uint32_t draw) {
    uintptr_t start = (uintptr_t)memory, end = start + bytes;
    Watch *w;
    unsigned k;
    bool unflushed = false;

    if (g.off || memory == NULL || bytes == 0 || (unsigned)kind >= WL_NV2A_BUFGUARD_KINDS) {
        return;
    }
    if (g.count == WL_NV2A_BUFGUARD_WATCHES) {
        g.stats.lost++;
        return;
    }
    w = &g.watch[g.count++];
    w->first = start & ~(uintptr_t)(LINE - 1u);
    w->lines = (uint32_t)(((end + LINE - 1u) & ~(uintptr_t)(LINE - 1u)) - w->first) / LINE;
    w->count = (uint8_t)(w->lines < WL_NV2A_BUFGUARD_LINES ? w->lines : WL_NV2A_BUFGUARD_LINES);
    w->gpu_frame = gpu_frame;
    w->draw = draw;
    w->kind = (uint8_t)kind;
#if defined(__wii__)
    // (a flush without its sync owed until the next primitive (platform.h) paid before memory is read through the
    // uncached mirror: the lines' write-backs done)
    wl_gpu_buffer_sync();
#endif
    for (k = 0; k < w->count; k++) {
        const uint8_t *line = line_at(w, k);

        w->sum[k] = line_sum(line, false);
        if (!unflushed && wl_gpu_buffer_unflushed(line, LINE) < LINE) {
            unflushed = true;
            if (g.unflushed_logged++ < CASES_LOGGED) {
                const uint32_t *word = (const uint32_t *)(const void *)line;

                WL_LOG_E(TAG,
                         "buffer guard: a %s (%p, %u bytes, GPU frame %u, draw %u) handed to GX with its line +%u not "
                         "in memory (GX reads the old bytes); the line as the processor has it %08x %08x %08x %08x "
                         "%08x %08x %08x %08x",
                         k_kind[kind], memory, (unsigned)bytes, (unsigned)gpu_frame, (unsigned)draw,
                         (unsigned)((uintptr_t)line - start), (unsigned)word[0], (unsigned)word[1], (unsigned)word[2],
                         (unsigned)word[3], (unsigned)word[4], (unsigned)word[5], (unsigned)word[6], (unsigned)word[7]);
            }
        }
    }
    g.stats.watched[kind]++;
    if (unflushed) {
        g.stats.unflushed[kind]++;
        wl_fault_note(WL_FAULT_COHERENCY, WL_NV2A_BUFGUARD_FAULT_UNFLUSHED, draw, "a GX buffer not in memory");
    }
}

// the watch's lines read again from memory: false (counted, told, the first logged) when one changed
static bool check(const Watch *w, const char *when) {
    unsigned k;

    g.stats.checked[w->kind]++;
    for (k = 0; k < w->count; k++) {
        const uint8_t *line = line_at(w, k);

        if (line_sum(line, true) != w->sum[k]) {
            g.stats.changed[w->kind]++;
            wl_fault_note(WL_FAULT_COHERENCY, WL_NV2A_BUFGUARD_FAULT_CHANGED, w->draw,
                          "a GX buffer changed under the GPU");
            if (g.changed_logged++ < CASES_LOGGED) {
                const uint32_t *word = (const uint32_t *)(const void *)line;

                WL_LOG_W(TAG,
                         "buffer guard: a %s (lines %p..+%u, GPU frame %u, draw %u) changed while the GPU could read "
                         "it, not by its owner (seen %s): line +%u now %08x %08x %08x %08x %08x %08x %08x %08x",
                         k_kind[w->kind], (const void *)w->first, (unsigned)(w->lines * LINE), (unsigned)w->gpu_frame,
                         (unsigned)w->draw, when, (unsigned)((uintptr_t)line - w->first), (unsigned)word[0],
                         (unsigned)word[1], (unsigned)word[2], (unsigned)word[3], (unsigned)word[4], (unsigned)word[5],
                         (unsigned)word[6], (unsigned)word[7]);
            }
            return false;
        }
    }
    return true;
}

// the watches over [start, end) ended by their owner, who is to write or free the memory (`bytes` of it, 0: freed)
static void owner_ends(const void *memory, uintptr_t start, uintptr_t end, size_t bytes,
                       bool (*retired)(uint32_t gpu_frame)) {
    unsigned i;

    for (i = 0; i < g.count;) {
        Watch *w = &g.watch[i];

        if (w->first < end && start < w->first + (uintptr_t)w->lines * LINE) {
            g.stats.reused[w->kind]++;
            if (retired != NULL && !retired(w->gpu_frame)) {
                g.stats.in_use[w->kind]++;
                wl_fault_note(WL_FAULT_COHERENCY, WL_NV2A_BUFGUARD_FAULT_IN_USE, w->draw,
                              "a GX buffer rewritten in use");
                if (g.in_use_logged++ < CASES_LOGGED) {
                    WL_LOG_W(TAG,
                             "buffer guard: a %s (lines %p..+%u, GPU frame %u, draw %u) rewritten by its owner while "
                             "the GPU may read it (%p, %u bytes written)",
                             k_kind[w->kind], (const void *)w->first, (unsigned)(w->lines * LINE),
                             (unsigned)w->gpu_frame, (unsigned)w->draw, memory, (unsigned)bytes);
                }
            }
            (void)check(w, bytes != 0 ? "at its owner's next write" : "as its owner freed it");
            drop(i);
            continue;
        }
        i++;
    }
}

void wl_nv2a_bufguard_reuse(const void *memory, size_t bytes, bool (*retired)(uint32_t gpu_frame)) {
    if (g.count != 0 && memory != NULL && bytes != 0) {
        owner_ends(memory, (uintptr_t)memory, (uintptr_t)memory + bytes, bytes, retired);
    }
}

void wl_nv2a_bufguard_freed(const void *memory, bool (*retired)(uint32_t gpu_frame)) {
    if (g.count != 0 && memory != NULL) {
        owner_ends(memory, (uintptr_t)memory, (uintptr_t)memory + 1u, 0, retired);
    }
}

void wl_nv2a_bufguard_idle(void) {
    if (g.count == 0) {
        return;
    }
    g.stats.idles++;
    while (g.count != 0) {
        (void)check(&g.watch[g.count - 1u], "after a wait for the GPU");
        g.count--;
    }
}

void wl_nv2a_bufguard_frame(bool (*retired)(uint32_t gpu_frame), uint64_t now_us) {
    const WlNv2aBufGuardStats *s = &g.stats, *l = &g.logged_at;
    uint32_t asked = 0;
    bool asked_any = false, answer = false;
    unsigned i;

    for (i = 0; i < g.count;) {
        Watch *w = &g.watch[i];

        // (each frame asked once: the watches of a frame or two share it, and on the console each answer is a read
        // of the GPU's token register)
        if (retired != NULL && (!asked_any || w->gpu_frame != asked)) {
            asked_any = true;
            asked = w->gpu_frame;
            answer = retired(asked);
        }
        if (retired != NULL && !answer) {
            i++;
            continue;
        }
        (void)check(w, "once the GPU retired its frame");
        drop(i);
    }
    if (now_us < g.next_summary_us ||
        s->watched[0] + s->watched[1] + s->lost == l->watched[0] + l->watched[1] + l->lost) {
        return;
    }
    g.next_summary_us = now_us + SUMMARY_US;
    WL_LOG_I(TAG,
             "buffer guard: vertex arrays %u watched (%u not in memory), %u checked once the GPU was past them: %u "
             "changed under the GPU, %u rewritten by the cache (%u while the GPU may read them); made ring draws %u "
             "watched (%u not in memory), %u checked: %u changed under the GPU, %u chunks' slots entered again; %u not "
             "watched (table full), %u waits",
             (unsigned)(s->watched[0] - l->watched[0]), (unsigned)(s->unflushed[0] - l->unflushed[0]),
             (unsigned)(s->checked[0] - l->checked[0]), (unsigned)(s->changed[0] - l->changed[0]),
             (unsigned)(s->reused[0] - l->reused[0]), (unsigned)(s->in_use[0] - l->in_use[0]),
             (unsigned)(s->watched[1] - l->watched[1]), (unsigned)(s->unflushed[1] - l->unflushed[1]),
             (unsigned)(s->checked[1] - l->checked[1]), (unsigned)(s->changed[1] - l->changed[1]),
             (unsigned)(s->reused[1] - l->reused[1]), (unsigned)(s->lost - l->lost), (unsigned)(s->idles - l->idles));
    g.logged_at = g.stats;
}

void wl_nv2a_bufguard_stats(WlNv2aBufGuardStats *out) {
    *out = g.stats;
}
