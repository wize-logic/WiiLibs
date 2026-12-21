// SPDX-License-Identifier: MIT
// The converted-texture arena watched whole (nv2a_arenaguard.h).
#include "xbox/gpu/nv2a_arenaguard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/fault_note.h"
#include "wl/platform/platform.h"

#define TAG "nv2a"
#define SUMMARY_US 10000000u
#define CASES_LOGGED 4u
#define SLOTS 1024u // (a power of two, the images' table: WL_NV2A_ARENAGUARD_IMAGES)
#define PARTS 8u    // an image's sums: its bytes in as many 32-byte aligned parts, so a finding names where
#define FLUSH_STEP 4096u

_Static_assert(SLOTS == WL_NV2A_ARENAGUARD_IMAGES, "the table holds the images tracked");

typedef struct {
    const uint8_t *image; // NULL: a free slot
    uint32_t bytes;
    uint32_t sum[PARTS];
    uint32_t bound_gpu; // the GPU frame of its last bind
    uint8_t bound;      // bound since its last check (or its making)
    uint8_t ever_bound;
    uint8_t reported; // found changed and told: not again until made again
} Image;

typedef struct {
    const uint8_t *block;
    uint32_t bytes;
} Spare;

static struct {
    bool off, heal_old;
    uint32_t frame_bytes;
    Image slot[SLOTS];
    unsigned count, cursor;
    uint32_t free_spent; // bytes the frees' checks summed in this frame (at most a frame's budget)
    Spare spare[WL_NV2A_ARENAGUARD_SPARES];
    WlNv2aArenaGuardStats stats, logged_at; // (logged_at: the counts at the last summary)
    unsigned changed_logged, in_use_logged, overlap_logged;
    uint64_t next_summary_us;
} g;

void wl_nv2a_arenaguard_set_switches(const char *title_dir) {
    char path[WL_FS_PATH_MAX];

    g.off = false;
    g.heal_old = false;
    if (title_dir != NULL) {
        snprintf(path, sizeof path, "%s/noarenaguard", title_dir);
        g.off = wl_platform_fs_exists(path);
        snprintf(path, sizeof path, "%s/arenahealold", title_dir);
        g.heal_old = wl_platform_fs_exists(path);
    }
#if !defined(__wii__)
    g.off = g.off || getenv("WL_XB_NOARENAGUARD") != NULL;
    g.heal_old = g.heal_old || getenv("WL_XB_ARENAHEALOLD") != NULL;
#endif
    WL_LOG_I(TAG, "arena guard: %s%s",
             g.off ? "off (noarenaguard)"
                   : "on (every image summed whole as the cache wrote it, scrubbed from memory a part a frame)",
             g.off ? "" : g.heal_old ? "; an image found changed kept as it is (arenahealold)"
                                     : "; an image found changed made again at its next use");
}

void wl_nv2a_arenaguard_set_on(bool on) {
    g.off = !on;
}

void wl_nv2a_arenaguard_set_heal_old(bool old) {
    g.heal_old = old;
}

bool wl_nv2a_arenaguard_on(void) {
    return !g.off;
}

void wl_nv2a_arenaguard_set_frame_bytes(uint32_t bytes) {
    g.frame_bytes = bytes;
}

void wl_nv2a_arenaguard_reset(void) {
    bool off = g.off, heal_old = g.heal_old;
    uint32_t frame_bytes = g.frame_bytes;

    memset(&g, 0, sizeof g);
    g.off = off;
    g.heal_old = heal_old;
    g.frame_bytes = frame_bytes;
}

// ---- sums -----------------------------------------------------------------------------------------

// the part `i` of an image of `bytes`: its start and length (32-byte aligned starts; the last takes the rest)
static void part_of(uint32_t bytes, unsigned i, uint32_t *start, uint32_t *length) {
    uint32_t each = (bytes / PARTS) & ~31u, end;

    if (each == 0) {
        each = 32u;
    }
    *start = i * each < bytes ? i * each : bytes;
    end = i == PARTS - 1u ? bytes : (i + 1u) * each;
    end = end < bytes ? end : bytes;
    *length = end > *start ? end - *start : 0u;
}

// a word of an image read in place (the images' bytes are read as words only to be summed, in the host's order)
typedef uint32_t __attribute__((may_alias)) ImageWord;

// Fletcher's sum over the words (and the tail's bytes) of [p, p + bytes): a change of any one word shows
static uint32_t sum_of(const uint8_t *p, uint32_t bytes) {
    uint32_t a = 1u, b = 0u, i = 0;

    if (((uintptr_t)p & 3u) == 0) {
        const ImageWord *w = (const ImageWord *)(const void *)p;

        for (; i + 16u <= bytes; i += 16u, w += 4) {
            a += w[0], b += a;
            a += w[1], b += a;
            a += w[2], b += a;
            a += w[3], b += a;
        }
    }
    for (; i < bytes; i++) {
        a += p[i], b += a;
    }
    return a ^ b << 16 ^ b >> 16;
}

// the parts' sums; `from_memory`: each line flushed from the processor's cache first, so that the read is memory's
static void sums_of(const uint8_t *image, uint32_t bytes, bool from_memory, uint32_t out[PARTS]) {
    unsigned i;

    if (from_memory && ((uintptr_t)image & 31u) == 0) { // (the arena's images are 32-byte aligned; a test's may not be)
        uint32_t lines = (bytes + 31u) & ~31u, at;

        for (at = 0; at < lines; at += FLUSH_STEP) {
            uint32_t n = lines - at < FLUSH_STEP ? lines - at : FLUSH_STEP;
            wl_gpu_buffer_commit_nosync((void *)(uintptr_t)(image + at), n);
        }
    }
    for (i = 0; i < PARTS; i++) {
        uint32_t start, length;

        part_of(bytes, i, &start, &length);
        out[i] = sum_of(image + start, length);
    }
}

// ---- the table ------------------------------------------------------------------------------------

static unsigned home_of(const void *image) {
    uintptr_t v = (uintptr_t)image >> 5;
    return (unsigned)((v ^ v >> 11) * 2654435761u >> 8) & (SLOTS - 1u);
}

static Image *find(const void *image) {
    unsigned i = home_of(image), n;

    for (n = 0; n < SLOTS; n++, i = (i + 1u) & (SLOTS - 1u)) {
        if (g.slot[i].image == image) {
            return &g.slot[i];
        }
        if (g.slot[i].image == NULL) {
            return NULL;
        }
    }
    return NULL;
}

static Image *insert(const void *image) {
    unsigned i = home_of(image), n;

    if (g.count >= SLOTS - SLOTS / 8u) { // (a table kept an eighth free: its runs stay short)
        return NULL;
    }
    for (n = 0; n < SLOTS; n++, i = (i + 1u) & (SLOTS - 1u)) {
        if (g.slot[i].image == NULL) {
            g.count++;
            return &g.slot[i];
        }
    }
    return NULL;
}

// a slot emptied, the run after it shifted back so that every image stays reachable from its home
static void erase(Image *s) {
    unsigned hole = (unsigned)(s - g.slot), i = hole, home;

    memset(s, 0, sizeof *s);
    g.count--;
    for (;;) {
        i = (i + 1u) & (SLOTS - 1u);
        if (g.slot[i].image == NULL) {
            return;
        }
        home = home_of(g.slot[i].image);
        // (the image at i may fill the hole when its home is not in (hole, i] cyclically)
        if (((i - home) & (SLOTS - 1u)) >= ((i - hole) & (SLOTS - 1u))) {
            g.slot[hole] = g.slot[i];
            memset(&g.slot[i], 0, sizeof g.slot[i]);
            if (g.cursor == i) {
                g.cursor = hole;
            }
            hole = i;
        }
    }
}

static bool overlaps(const uint8_t *a, uint32_t a_bytes, const uint8_t *b, uint32_t b_bytes) {
    return a < b + b_bytes && b < a + a_bytes;
}

// a block over the bytes of a live image or spare block other than itself: logged, counted
static void overlap_check(const uint8_t *block, uint32_t bytes, const char *what) {
    const void *other = NULL;
    uint32_t other_bytes = 0;
    unsigned i;

    for (i = 0; i < SLOTS && other == NULL; i++) {
        if (g.slot[i].image != NULL && g.slot[i].image != block &&
            overlaps(block, bytes, g.slot[i].image, g.slot[i].bytes)) {
            other = g.slot[i].image, other_bytes = g.slot[i].bytes;
        }
    }
    for (i = 0; i < WL_NV2A_ARENAGUARD_SPARES && other == NULL; i++) {
        if (g.spare[i].block != NULL && g.spare[i].block != block &&
            overlaps(block, bytes, g.spare[i].block, g.spare[i].bytes)) {
            other = g.spare[i].block, other_bytes = g.spare[i].bytes;
        }
    }
    if (other == NULL) {
        return;
    }
    g.stats.overlaps++;
    wl_fault_note(WL_FAULT_COHERENCY, WL_NV2A_ARENAGUARD_FAULT_OVERLAP, 0u, "an arena block over another");
    if (g.overlap_logged++ < CASES_LOGGED) {
        WL_LOG_W(TAG, "arena guard: %s at %p (%u bytes) over a live block at %p (%u bytes)", what, (const void *)block,
                 (unsigned)bytes, other, (unsigned)other_bytes);
    }
}

// ---- the hooks ------------------------------------------------------------------------------------

void wl_nv2a_arenaguard_made(const void *image, size_t bytes) {
    Image *s;

    if (g.off || image == NULL || bytes == 0u || bytes > UINT32_MAX) {
        return;
    }
    s = find(image);
    if (s == NULL) {
        s = insert(image);
        if (s == NULL) {
            g.stats.untracked++;
            return;
        }
    } else if (s->bytes != (uint32_t)bytes) {
        // (the same address made with another size: only through a free the guard did not see)
        memset(s, 0, sizeof *s);
    }
    overlap_check(image, (uint32_t)bytes, "an image made");
    s->image = image;
    s->bytes = (uint32_t)bytes;
    sums_of(image, s->bytes, false, s->sum);
    s->bound = 0;
    s->reported = 0;
    g.stats.made++;
    g.stats.made_kb += (uint32_t)((bytes + 1023u) >> 10);
}

void wl_nv2a_arenaguard_bound(const void *image, uint32_t gpu_frame) {
    Image *s;

    if (g.off || image == NULL || (s = find(image)) == NULL) {
        return;
    }
    s->bound_gpu = gpu_frame;
    s->bound = 1;
    s->ever_bound = 1;
}

// `s` summed again from memory against what the cache wrote; true when it differs (counted, logged, told)
static bool check(Image *s, const char *when, void (*damaged)(void *user, const void *image), void *user) {
    uint32_t now[PARTS], parts = 0;
    unsigned i, first = PARTS;

    sums_of(s->image, s->bytes, true, now);
    g.stats.checked++;
    g.stats.checked_kb += (s->bytes + 1023u) >> 10;
    g.stats.bound_checked += s->bound;
    for (i = 0; i < PARTS; i++) {
        if (now[i] != s->sum[i]) {
            parts |= 1u << i;
            first = first < i ? first : i;
        }
    }
    if (parts == 0) {
        s->bound = 0;
        return false;
    }
    if (!s->reported) {
        uint32_t start, length;

        g.stats.changed++;
        g.stats.changed_bound += s->bound;
        wl_fault_note(WL_FAULT_COHERENCY, WL_NV2A_ARENAGUARD_FAULT_CHANGED, 0u, "an arena image changed");
        part_of(s->bytes, first, &start, &length);
        if (g.changed_logged++ < CASES_LOGGED) {
            WL_LOG_W(TAG,
                     "arena guard: an image (%p, %u bytes%s, last bound in GPU frame %u) changed behind the cache "
                     "(%s): parts %02x of 8, the first at +%u (%u bytes)",
                     (const void *)s->image, (unsigned)s->bytes, s->bound ? ", bound since its last check" : "",
                     (unsigned)s->bound_gpu, when, (unsigned)parts, (unsigned)start, (unsigned)length);
        }
        if (damaged != NULL && !g.heal_old) {
            damaged(user, s->image);
            g.stats.healed++;
        }
        s->reported = 1;
    }
    s->bound = 0;
    return true;
}

void wl_nv2a_arenaguard_freed(const void *image, bool (*retired)(uint32_t gpu_frame)) {
    Image *s;
    unsigned i;

    if (g.off || image == NULL) {
        return;
    }
    for (i = 0; i < WL_NV2A_ARENAGUARD_SPARES; i++) {
        if (g.spare[i].block == image) {
            g.spare[i].block = NULL;
            g.spare[i].bytes = 0;
            return;
        }
    }
    if ((s = find(image)) == NULL) {
        return;
    }
    g.stats.freed++;
    if (s->bound) {
        // (a burst of evictions, a level's start, checks a frame's budget; the rest given back unchecked)
        if (g.free_spent < (g.frame_bytes != 0 ? g.frame_bytes : WL_NV2A_ARENAGUARD_FRAME_BYTES)) {
            g.free_spent += s->bytes;
            (void)check(s, "found as it was given back", NULL, NULL);
        } else {
            g.stats.freed_unchecked++;
        }
    }
    if (s->ever_bound && retired != NULL && !retired(s->bound_gpu)) {
        g.stats.freed_in_use++;
        wl_fault_note(WL_FAULT_COHERENCY, WL_NV2A_ARENAGUARD_FAULT_IN_USE, 0u, "an arena image freed in use");
        if (g.in_use_logged++ < CASES_LOGGED) {
            WL_LOG_W(TAG,
                     "arena guard: an image (%p, %u bytes) given back while the GPU may read it (last bound in GPU "
                     "frame %u, not retired)",
                     (const void *)s->image, (unsigned)s->bytes, (unsigned)s->bound_gpu);
        }
    }
    erase(s);
}

void wl_nv2a_arenaguard_spare(const void *block, size_t bytes) {
    unsigned i;

    if (g.off || block == NULL || bytes == 0u || bytes > UINT32_MAX) {
        return;
    }
    overlap_check(block, (uint32_t)bytes, "a spare block had");
    for (i = 0; i < WL_NV2A_ARENAGUARD_SPARES; i++) {
        if (g.spare[i].block == NULL || g.spare[i].block == block) {
            g.spare[i].block = block;
            g.spare[i].bytes = (uint32_t)bytes;
            return;
        }
    }
}

void wl_nv2a_arenaguard_frame(bool (*retired)(uint32_t gpu_frame), void (*damaged)(void *user, const void *image),
                              void *user, uint64_t now_us) {
    uint32_t budget = g.frame_bytes != 0 ? g.frame_bytes : WL_NV2A_ARENAGUARD_FRAME_BYTES, spent = 0;
    unsigned n;

    if (g.off) {
        return;
    }
    g.free_spent = 0;
    for (n = 0; n < SLOTS && g.count != 0 && spent < budget; n++) {
        Image *s = &g.slot[g.cursor];

        if (s->image != NULL) {
            if (s->bound && retired != NULL && !retired(s->bound_gpu)) {
                g.stats.waits++; // (a draw of a frame the GPU still draws may read it: checked on a later lap)
            } else {
                (void)check(s, "the scrub", damaged, user);
                spent += s->bytes;
            }
        }
        if (++g.cursor == SLOTS) {
            g.cursor = 0;
            g.stats.laps++;
        }
    }
    if (now_us < g.next_summary_us || (g.stats.made == g.logged_at.made && g.stats.checked == g.logged_at.checked)) {
        return;
    }
    g.next_summary_us = now_us + SUMMARY_US;
    WL_LOG_I(TAG,
             "arena guard: %u images made (%u KB), %u checked from memory (%u KB; %u bound since their last), %u laps: "
             "%u changed behind the cache (%u bound since their last check; %u to be made again), %u given back "
             "(%u while the GPU may read them, %u bound since their last check not checked), %u overlaps; %u tracked "
             "now, %u not tracked (table full)",
             (unsigned)(g.stats.made - g.logged_at.made), (unsigned)(g.stats.made_kb - g.logged_at.made_kb),
             (unsigned)(g.stats.checked - g.logged_at.checked), (unsigned)(g.stats.checked_kb - g.logged_at.checked_kb),
             (unsigned)(g.stats.bound_checked - g.logged_at.bound_checked),
             (unsigned)(g.stats.laps - g.logged_at.laps), (unsigned)(g.stats.changed - g.logged_at.changed),
             (unsigned)(g.stats.changed_bound - g.logged_at.changed_bound),
             (unsigned)(g.stats.healed - g.logged_at.healed), (unsigned)(g.stats.freed - g.logged_at.freed),
             (unsigned)(g.stats.freed_in_use - g.logged_at.freed_in_use),
             (unsigned)(g.stats.freed_unchecked - g.logged_at.freed_unchecked),
             (unsigned)(g.stats.overlaps - g.logged_at.overlaps), g.count,
             (unsigned)(g.stats.untracked - g.logged_at.untracked));
    g.logged_at = g.stats;
}

void wl_nv2a_arenaguard_stats(WlNv2aArenaGuardStats *out) {
    *out = g.stats;
}
