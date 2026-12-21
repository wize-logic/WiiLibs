// SPDX-License-Identifier: MIT
// The converted textures kept (nv2a_texcache.h): the structure of OpenCE-Wii's texture manager
// (buckets by address, the least recently drawn evicted for room, the evicted images freed once
// the GPU has drawn the frame), over guest memory read through the device and wl/codec's
// conversions (nv2a_texture.c).

#include "xbox/gpu/nv2a_texcache.h"
#include "xbox/gpu/nv2a_arenaguard.h"
#include "xbox/gpu/nv2a_fallback.h"
#include "xbox/gpu/nv2a_flight.h"

#include <stdlib.h>
#include <string.h>

#include "xbox/gpu/xbox_tex.h"
#include "wl/platform/platform.h"
#include "xbox/gpu/nv2a_capture.h"
#include "xbox/gpu/nv2a_textrace.h"
#include "xbox/gpu/nv2a_texguard.h"
#include "xbox/gpu/nv2a_texverify.h"

#define TAG "nv2a"

static void *default_alloc(void *user, size_t bytes) {
    (void)user;
    return aligned_alloc(32, (bytes + 31u) & ~(size_t)31u);
}

static void default_release(void *user, void *memory) {
    (void)user;
    free(memory);
}

static void fill_flush(void *user, void *memory, size_t bytes) {
    (void)user;
    wl_gpu_buffer_commit(memory, bytes);
}

void wl_nv2a_texcache_init(WlNv2aTexCache *cache, const WlNv2aTexCacheConfig *cfg) {
    memset(cache, 0, sizeof *cache);
    wl_nv2a_texguard_reset();   // (no image of an earlier cache watched)
    wl_nv2a_arenaguard_reset(); // (nor tracked: nv2a_arenaguard.h)
    if (cfg != NULL) {
        cache->cfg = *cfg;
    }
    if (cache->cfg.alloc == NULL || cache->cfg.release == NULL) {
        cache->cfg.alloc = default_alloc;
        cache->cfg.release = default_release;
    }
    if (cache->cfg.arena != NULL && cache->cfg.arena_bytes >= 4096u) {
        wl_heap_init(&cache->heap, cache->cfg.arena, cache->cfg.arena_bytes, "textures");
        cache->heap.best_fit = true; // (a small image does not cut into the gap a large one needs)
        if (cache->cfg.fill) {
            // (the switch "heapfill": a freed image reads WL_HEAP_FREE_FILL, written back for the GPU, so that
            // one sampled after its free shows the fill's colour; man mem/common_heap, MEM_HEAP_OPT_DEBUG_FILL)
            wl_heap_set_fill(&cache->heap, true, fill_flush, NULL);
        }
        if (cache->cfg.budget == 0 || cache->cfg.budget > cache->heap.size) {
            cache->cfg.budget = cache->heap.size;
        }
    } else {
        cache->cfg.arena = NULL;
    }
    if (cache->cfg.budget == 0) {
        cache->cfg.budget = 4u * 1024u * 1024u;
    }
    if (cache->cfg.watch == NULL || cache->cfg.written == NULL) {
        cache->cfg.watch = NULL;
        cache->cfg.written = NULL;
    }
    if (cache->cfg.gpu_frame == NULL || cache->cfg.gpu_retired == NULL) {
        cache->cfg.gpu_frame = NULL;
        cache->cfg.gpu_retired = NULL;
    }
    if (cache->cfg.clock_us == NULL) {
        cache->cfg.frame_share = 0;
    }
    cache->frame_start_us = cache->cfg.frame_share != 0 ? cache->cfg.clock_us() : 0u;
    cache->frame = 1;
    cache->gpu_offset = cache->cfg.gpu_frame != NULL ? cache->cfg.gpu_frame() - cache->frame : 0u;
    wl_xbox_dxt_set_plain(cache->cfg.plain);
    wl_nv2a_texture_set_plain(cache->cfg.plain2);
    wl_xbox_tex_set_plain2(cache->cfg.plain2);
}

// ---- images -------------------------------------------------------------------------------------

// (`top`: from the arena's top end, for memory given back soon or not an image's: wl_heap_alloc_top)
static void *image_alloc_at(WlNv2aTexCache *cache, size_t bytes, bool top) {
    if (cache->cfg.arena != NULL) {
        return top ? wl_heap_alloc_top(&cache->heap, bytes, 32, TAG, 0, 0)
                   : wl_heap_alloc(&cache->heap, bytes, 32, TAG, 0, 0);
    }
    return cache->cfg.alloc(cache->cfg.user, bytes);
}

static void *image_alloc(WlNv2aTexCache *cache, size_t bytes) {
    return image_alloc_at(cache, bytes, false);
}

static void image_free(WlNv2aTexCache *cache, void *image) {
    WL_TEX_TRACE(wl_nv2a_textrace_free(image));
    wl_nv2a_texguard_freed(image); // (nv2a_texguard.h: its memory may hold anything next)
    // (nv2a_arenaguard.h: checked if a draw sampled it since its last check, counted if the GPU may still read it)
    wl_nv2a_arenaguard_freed(image, cache->cfg.coherency_old ? NULL : cache->cfg.gpu_retired);
    if (cache->cfg.arena != NULL) {
        wl_heap_free(&cache->heap, image);
    } else {
        cache->cfg.release(cache->cfg.user, image);
    }
}

static unsigned bucket_of(uint32_t phys, uint32_t format_word) {
    return (unsigned)(((phys >> 5) ^ format_word * 40503u) * 2654435761u >> 24) & (WL_NV2A_TEXCACHE_BUCKETS - 1u);
}

static void unlink_entry(WlNv2aTexCache *cache, WlNv2aTexEntry *e) {
    uint16_t *link = &cache->buckets[bucket_of(e->phys, e->format_word)];
    uint16_t self = (uint16_t)(e - cache->entries + 1);

    while (*link != 0) {
        if (*link == self) {
            *link = e->next;
            return;
        }
        link = &cache->entries[*link - 1].next;
    }
}

static void link_entry(WlNv2aTexCache *cache, WlNv2aTexEntry *e) {
    uint16_t *bucket = &cache->buckets[bucket_of(e->phys, e->format_word)];

    e->next = *bucket;
    *bucket = (uint16_t)(e - cache->entries + 1);
}

// whether the GPU may still read an image drawn in frame `used`: this frame's, or one of the
// gpu_lag frames before it that the GPU may not have finished
static bool gpu_reads(WlNv2aTexCache *cache, uint32_t used) {
    if (used == 0) {
        return false;
    }
    if (used + cache->cfg.gpu_lag >= cache->frame &&
        (used >= cache->waited_frame || cache->waited_frame != cache->frame)) {
        return true;
    }
    // (and, with the GPU's fence, a frame it has not retired: a wait for it that timed out left it behind the
    // frames counted, still sampling what that frame drew)
    if (!cache->cfg.coherency_old && cache->cfg.gpu_retired != NULL &&
        !cache->cfg.gpu_retired(used + cache->gpu_offset)) {
        cache->stats.fence_reads++;
        return true;
    }
    return false;
}

// an image the GPU may still read: given back at the end of the frame the GPU is then past
static bool release_image(WlNv2aTexCache *cache, void *image, bool used_now) {
    if (!used_now) {
        image_free(cache, image);
        return true;
    }
    if (cache->pending_count == WL_NV2A_TEXCACHE_PENDING) {
        return false;
    }
    cache->pending_frame[cache->pending_count] = cache->frame;
    cache->pending_gpu[cache->pending_count] = cache->cfg.gpu_frame != NULL ? cache->cfg.gpu_frame() : 0u;
    cache->pending[cache->pending_count++] = image;
    return true;
}

// Whether pending image `i` may be freed now: given back before frame `before` (the cache's), and,
// with the GPU's fence, in a frame the GPU has retired (a wait that timed out keeps it pending)
static bool pending_done(const WlNv2aTexCache *cache, unsigned i, uint32_t before) {
    return cache->pending_frame[i] < before &&
           (cache->cfg.gpu_retired == NULL || cache->cfg.gpu_retired(cache->pending_gpu[i]));
}

// The pending images pending_done allows freed, the others kept in order
static void free_pending(WlNv2aTexCache *cache, uint32_t before) {
    unsigned i, kept = 0;

    for (i = 0; i < cache->pending_count; i++) {
        if (pending_done(cache, i, before)) {
            image_free(cache, cache->pending[i]);
        } else {
            cache->pending_frame[kept] = cache->pending_frame[i];
            cache->pending_gpu[kept] = cache->pending_gpu[i];
            cache->pending[kept++] = cache->pending[i];
        }
    }
    if (kept != 0 && cache->cfg.gpu_retired != NULL) {
        cache->stats.fence_held += kept;
    }
    cache->pending_count = kept;
}

// No room while frames the GPU may still be drawing hold memory: the GPU waited for (once a frame),
// and the images given back in the frames before this one freed. True when it waited.
static bool wait_for_gpu(WlNv2aTexCache *cache) {
    uint64_t t0;

    if (cache->cfg.gpu_lag == 0 || cache->cfg.gpu_wait == NULL || cache->waited_frame == cache->frame ||
        cache->working) {
        return false;
    }
    t0 = wl_platform_time_us();
    cache->cfg.gpu_wait();
    wl_nv2a_texguard_waited();
    cache->stats.parts.wait_us += wl_platform_time_us() - t0;
    cache->waited_frame = cache->frame;
    cache->stats.gpu_waits++;
    free_pending(cache, cache->frame);
    return true;
}

// a texture's key among the recent evictions (stats.made_after_evict), never 0, and its slot
static inline uint32_t evicted_key(uint32_t phys, uint32_t format_word) {
    return (phys ^ format_word) | 1u;
}

static inline unsigned evicted_slot(uint32_t phys, uint32_t format_word) {
    return (unsigned)(((phys >> 8) ^ format_word) % WL_NV2A_TEXCACHE_EVICTED_KEYS);
}

static bool evict(WlNv2aTexCache *cache, WlNv2aTexEntry *e) {
    if (e->image != NULL) {
        if (!release_image(cache, e->image, gpu_reads(cache, e->used_frame))) {
            return false;
        }
        WL_TEX_TRACE(wl_nv2a_textrace_evict(e, gpu_reads(cache, e->used_frame)));
        wl_nv2a_flight_texture(WL_NV2A_FLIGHT_EVICT, e); // (nv2a_flight.h)
        cache->stats.bytes -= e->layout.total_bytes;
        unlink_entry(cache, e);
        cache->stats.evicted++;
        cache->evicted_keys[evicted_slot(e->phys, e->format_word)] = evicted_key(e->phys, e->format_word);
    }
    memset(e, 0, sizeof *e);
    return true;
}

void wl_nv2a_texcache_clear(WlNv2aTexCache *cache) {
    unsigned i;

    wl_nv2a_texcache_frame_done(cache);
    wl_nv2a_texverify_window_end(cache); // (the texture checks' summary of the frames since the last)
    WL_TEX_TRACE(wl_tex_trace_event1(WL_TEX_TRACE_CLEAR, 0, 0));
    wl_nv2a_arenaguard_reset(); // (every image given back at once: none counted in use)
    // (the GPU is done with every frame: those kept for a lagging GPU too)
    while (cache->pending_count != 0) {
        image_free(cache, cache->pending[--cache->pending_count]);
    }
    for (i = 0; i < WL_NV2A_TEXCACHE_ENTRIES; i++) {
        if (cache->entries[i].image != NULL) {
            image_free(cache, cache->entries[i].image);
        }
        memset(&cache->entries[i], 0, sizeof cache->entries[i]);
    }
    memset(cache->buckets, 0, sizeof cache->buckets);
    cache->stats.bytes = 0;
    free(cache->scratch);
    cache->scratch = NULL;
    cache->scratch_bytes = 0;
}

// The arena guard found `image`'s bytes changed behind the cache (nv2a_arenaguard.h): its entry made again at its
// next use (lookup), whatever its hash or the write watch say of the guest's texels
static void arena_damaged(void *user, const void *image) {
    WlNv2aTexCache *cache = user;
    unsigned i;

    for (i = 0; i < WL_NV2A_TEXCACHE_ENTRIES; i++) {
        if (cache->entries[i].image == image) {
            cache->entries[i].damaged = 1;
            cache->stats.damaged++;
            return;
        }
    }
}

void wl_nv2a_texcache_frame_done(WlNv2aTexCache *cache) {
    size_t drawn = 0;
    unsigned i, smaller = 0;

    wl_nv2a_texverify_frame(cache); // (the texture checks' summary each 10 s)
    wl_nv2a_texguard_frame(cache->cfg.gpu_retired, wl_platform_time_us()); // (nv2a_texguard.h)
    // (nv2a_arenaguard.h: the scrub's step; an image found changed made again at its next use)
    wl_nv2a_arenaguard_frame(cache->cfg.gpu_retired, arena_damaged, cache, wl_platform_time_us());

    // (the GPU is past the frames gpu_lag before this one: with its fence, once it has retired them)
    free_pending(cache, cache->frame + 1u - cache->cfg.gpu_lag);
    for (i = 0; i < WL_NV2A_TEXCACHE_ENTRIES; i++) {
        if (cache->entries[i].image != NULL && cache->entries[i].used_frame == cache->frame) {
            drawn += cache->entries[i].layout.total_bytes;
            smaller += cache->entries[i].reduced != 0;
        }
    }
    cache->stats.frame_bytes = drawn;
    cache->stats.frame_reduced = smaller;
    if (cache->frame_captured) {
        // (a capture's frame: its work counted apart, its parts taken back out)
        cache->stats.capture_us += cache->frame_us;
        cache->stats.capture_frames++;
        cache->stats.parts = cache->frame_mark;
    } else {
        if (cache->frame_us > cache->stats.worst_frame_us) {
            const WlNv2aTexCacheTimes *now = &cache->stats.parts, *mark = &cache->frame_mark;
            WlNv2aTexCacheTimes *worst = &cache->stats.worst_parts;

            cache->stats.worst_frame_us = cache->frame_us;
            cache->stats.worst_frame_made = (uint32_t)cache->frame_made;
            worst->convert_us = now->convert_us - mark->convert_us;
            worst->hash_us = now->hash_us - mark->hash_us;
            worst->room_us = now->room_us - mark->room_us;
            worst->wait_us = now->wait_us - mark->wait_us;
            worst->watch_us = now->watch_us - mark->watch_us;
            worst->read_us = now->read_us - mark->read_us;
            worst->flush_us = now->flush_us - mark->flush_us;
        }
        cache->stats.frames_over_20ms += cache->frame_us >= 20000u;
        cache->stats.frames_over_50ms += cache->frame_us >= 50000u;
        cache->stats.work_us += cache->frame_us;
    }
    cache->stats.work_made += cache->frame_made;
    if (cache->frame_made > cache->stats.most_made) {
        cache->stats.most_made = cache->frame_made;
    }
    if (cache->cfg.frame_share != 0) {
        // (the frame's share: this frame's length, the next one's allowance at least)
        uint64_t now = cache->cfg.clock_us();

        cache->last_frame_us = now - cache->frame_start_us;
        cache->frame_start_us = now;
    }
    cache->frame_put_off_logged = 0;
    cache->frame_old = 0;
    cache->frame_new = 0;
    cache->last_burst = cache->frame_burst;
    cache->frame_burst = false;
    cache->frame_mark = cache->stats.parts;
    cache->frame_captured = false;
    cache->frame_us = 0;
    cache->frame_made = 0;
    // (those not made while the GPU drew: looked up again in the next frame)
    cache->deferred_count = 0;
    if (cache->frame_deferred) {
        cache->stats.frames_deferred++;
        if (++cache->deferred_run > cache->stats.deferred_run) {
            cache->stats.deferred_run = cache->deferred_run;
        }
    } else {
        cache->deferred_run = 0;
    }
    cache->frame_deferred = false;
    if (drawn > cache->stats.peak_frame_bytes) {
        cache->stats.peak_frame_bytes = drawn;
        memset(cache->stats.peak_by_format, 0, sizeof cache->stats.peak_by_format);
        cache->stats.peak_alpha = 0;
        for (i = 0; i < WL_NV2A_TEXCACHE_ENTRIES; i++) {
            const WlNv2aTexEntry *e = &cache->entries[i];

            if (e->image != NULL && e->used_frame == cache->frame) {
                if ((unsigned)e->layout.format < WL_GXC_FORMAT_COUNT) {
                    cache->stats.peak_by_format[e->layout.format] += e->layout.total_bytes;
                }
                cache->stats.peak_alpha += e->layout.alpha_bytes;
            }
        }
    }
    cache->frame++;
    // (the GPU's frames end with the cache's: wl_nv2a_gx_present ends the GPU's, then this)
    cache->gpu_offset = cache->cfg.gpu_frame != NULL ? cache->cfg.gpu_frame() - cache->frame : 0u;
}

void wl_nv2a_texcache_stats(const WlNv2aTexCache *cache, WlNv2aTexCacheStats *out) {
    *out = cache->stats;
}

bool wl_nv2a_texcache_converted(const WlNv2aTexCache *cache, uint32_t phys, uint32_t bytes) {
    uint64_t end = (uint64_t)phys + bytes;
    bool held = false;
    unsigned i;

    if (cache->cfg.watch == NULL || bytes == 0) {
        return false;
    }
    for (i = 0; i < WL_NV2A_TEXCACHE_ENTRIES; i++) {
        const WlNv2aTexEntry *e = &cache->entries[i];

        // (a texture whose texels overlap the range: the palette's pages are not answered for)
        if (e->image == NULL || e->phys >= end || (uint64_t)e->phys + e->source_bytes <= phys) {
            continue;
        }
        if (e->stamp == 0 || e->reduced != 0 ||
            cache->cfg.written(cache->cfg.user, e->phys, e->source_bytes, e->stamp)) {
            return false; // (its next check, or its being made whole, reads the texels)
        }
        held = true;
    }
    return held;
}

void *wl_nv2a_texcache_spare_alloc(WlNv2aTexCache *cache, size_t bytes) {
    if (cache->cfg.arena == NULL || bytes == 0u) {
        return NULL;
    }
    // (the arena's top end: a render target or park lives long, and in the middle of the images it would
    // cut their free space in two; man mem/exp_heap, "Allocating Memory Blocks from the Top of the Heap
    // Region". The switch "texarenaold": the smallest free block that fits, as an image)
    void *p = image_alloc_at(cache, (bytes + 31u) & ~(size_t)31u, !cache->cfg.arena_old);

    wl_nv2a_arenaguard_spare(p, (bytes + 31u) & ~(size_t)31u); // (nv2a_arenaguard.h: over no image)
    return p;
}

bool wl_nv2a_texcache_spare_owns(const WlNv2aTexCache *cache, const void *memory) {
    return memory != NULL && cache->cfg.arena != NULL && wl_heap_owns(&cache->heap, memory);
}

bool wl_nv2a_texcache_spare_free(WlNv2aTexCache *cache, void *memory) {
    if (!wl_nv2a_texcache_spare_owns(cache, memory)) {
        return false;
    }
    wl_nv2a_arenaguard_freed(memory, NULL);
    wl_heap_free(&cache->heap, memory);
    return true;
}

void wl_nv2a_texcache_memory(const WlNv2aTexCache *cache, WlNv2aTexCacheMemory *out) {
    unsigned i;

    memset(out, 0, sizeof *out);
    out->images = cache->stats.bytes;
    out->scratch = cache->scratch_bytes;
    out->fill_broken = cache->cfg.arena != NULL ? cache->heap.fill_broken : 0u;
    if (cache->cfg.arena != NULL) {
        out->arena = cache->heap.size;
        out->arena_used = cache->heap.used;
        out->arena_largest = wl_heap_largest_free(&cache->heap);
        for (i = 0; i < cache->pending_count; i++) {
            out->pending += wl_heap_usable_size(&cache->heap, cache->pending[i]);
        }
    }
}

void wl_nv2a_texcache_kinds(const WlNv2aTexCache *cache, WlNv2aTexCacheKinds *out) {
    unsigned i;

    memset(out, 0, sizeof *out);
    for (i = 0; i < WL_NV2A_TEXCACHE_ENTRIES; i++) {
        const WlNv2aTexEntry *e = &cache->entries[i];
        size_t bytes = e->layout.total_bytes;

        if (e->image == NULL) {
            continue;
        }
        if ((unsigned)e->layout.format < WL_GXC_FORMAT_COUNT) {
            out->by_format[e->layout.format] += bytes;
            out->count_by_format[e->layout.format]++;
        }
        if (e->linear) {
            out->linear += bytes;
        }
        out->source += e->source_bytes;
        if (bytes > out->largest) {
            out->largest = bytes;
        }
    }
}

// ---- the check ----------------------------------------------------------------------------------

static inline uint32_t rotl32(uint32_t v, unsigned n) {
    return (v << n) | (v >> (32u - n));
}

static inline uint32_t load32(const uint8_t *p) {
    uint32_t v;

    memcpy(&v, p, 4);
    return v;
}

// XXH32's rounds (four lanes of 32-bit multiplies: cheap on a 32-bit processor, where FNV-1a's
// 64-bit multiply per byte is not), continued from `h`. In the host's byte order: a hash is only
// compared with one made the same way.
#define P1 2654435761u
#define P2 2246822519u
#define P3 3266489917u
#define P4 668265263u
#define P5 374761393u
static uint64_t hash_update(uint64_t h, const uint8_t *p, size_t bytes) {
    uint32_t seed = (uint32_t)h ^ (uint32_t)(h >> 32);
    uint32_t v1 = seed + P1 + P2, v2 = seed + P2, v3 = seed, v4 = seed - P1, acc;
    const uint8_t *end = p + bytes;

    while ((size_t)(end - p) >= 16u) {
        v1 = rotl32(v1 + load32(p) * P2, 13) * P1;
        v2 = rotl32(v2 + load32(p + 4) * P2, 13) * P1;
        v3 = rotl32(v3 + load32(p + 8) * P2, 13) * P1;
        v4 = rotl32(v4 + load32(p + 12) * P2, 13) * P1;
        p += 16;
    }
    acc = rotl32(v1, 1) + rotl32(v2, 7) + rotl32(v3, 12) + rotl32(v4, 18) + (uint32_t)bytes;
    while ((size_t)(end - p) >= 4u) {
        acc = rotl32(acc + load32(p) * P3, 17) * P4;
        p += 4;
    }
    while (p < end) {
        acc = rotl32(acc + *p++ * P5, 11) * P1;
    }
    acc ^= acc >> 15;
    acc *= P2;
    acc ^= acc >> 13;
    acc *= P3;
    acc ^= acc >> 16;
    return (h << 32 | h >> 32) ^ acc;
}

#define HASH_INIT 0x9E3779B97F4A7C15ull

uint64_t wl_nv2a_texcache_hash(uint64_t hash, const uint8_t *bytes, size_t count) {
    return hash_update(hash, bytes, count);
}

// the texels' hash: a texture of at most WL_NV2A_TEXCACHE_FULL_HASH bytes whole, a larger one the first and
// last 4 KiB and 64 pieces of 256 bytes between
static uint64_t texels_hash(const uint8_t *src, size_t bytes) {
    uint64_t hash = HASH_INIT;

    if (bytes <= WL_NV2A_TEXCACHE_FULL_HASH) {
        hash = hash_update(hash, src, bytes);
    } else {
        size_t step = (bytes - 8192u) / 64u, i;

        wl_nv2a_fb(WL_NV2A_FB_TEX_HASH_SAMPLED); // (a write between the samples not seen)
        hash = hash_update(hash, src, 4096);
        for (i = 0; i < 64; i++) {
            hash = hash_update(hash, src + 4096u + i * step, 256);
        }
        hash = hash_update(hash, src + bytes - 4096u, 4096);
    }
    return hash;
}

static uint64_t hash_texels(WlNv2aTexCache *cache, const uint8_t *src, size_t bytes) {
    uint64_t hash, t0 = wl_platform_time_us();

    cache->stats.hashed++;
    cache->stats.hashed_bytes += bytes <= WL_NV2A_TEXCACHE_FULL_HASH ? bytes : 8192u + 64u * 256u;
    hash = texels_hash(src, bytes);
    cache->stats.parts.hash_us += wl_platform_time_us() - t0;
    return hash;
}

// whether a texture under the watch that it saw stored to is hashed whole before it is made again
// (not under plain or plain2; not one found changed by its hash WL_NV2A_TEXCACHE_REHASH_MISSES times
// in a row: its stores change it)
static bool rehashing(const WlNv2aTexCache *cache, const WlNv2aTexEntry *e) {
    return !cache->cfg.plain && !cache->cfg.plain2 && e->rehash_misses < WL_NV2A_TEXCACHE_REHASH_MISSES;
}

// whether the texture's checks may use the write watch now (a capture must see the texels read)
static bool watching(const WlNv2aTexCache *cache, const WlNv2a *dev) {
    return cache->cfg.watch != NULL && !wl_nv2a_capture_active(dev);
}

// A capture begun: the textures checked before it (in the frame it began in: the cache's frames end
// at the backend's present, not at the flip the capture starts at) are checked again at their next
// use, so the capture reads the texels of every texture its draws read.
static void capture_note(WlNv2aTexCache *cache, const WlNv2a *dev) {
    bool running = wl_nv2a_capture_running(dev);

    if (running && !cache->capturing) {
        unsigned i;

        for (i = 0; i < WL_NV2A_TEXCACHE_ENTRIES; i++) {
            cache->entries[i].checked_frame = 0; // (frames count from 1)
        }
    }
    cache->capturing = running;
}

// The watch armed over the texture's texels and palette (before they are read): its stamp, 0 when
// there is none.
static uint32_t watch_arm(WlNv2aTexCache *cache, const WlNv2aTexture *t) {
    uint32_t stamp, palette_stamp;
    uint64_t t0;

    if (cache->cfg.watch == NULL) {
        return 0;
    }
    t0 = wl_platform_time_us();
    stamp = cache->cfg.watch(cache->cfg.user, t->phys, t->total_bytes);
    if (stamp != 0 && t->palette_entries != 0) {
        palette_stamp = cache->cfg.watch(cache->cfg.user, t->palette_phys, 4u * t->palette_entries);
        // (the earlier stamp: whatever was stored to the texels while the palette's was armed counts)
        stamp = palette_stamp != 0 ? stamp : 0u;
    }
    cache->stats.parts.watch_us += wl_platform_time_us() - t0;
    return stamp;
}

// (its time counted: stats.parts.watch_us)
static bool watch_written(WlNv2aTexCache *cache, const WlNv2aTexEntry *e, const WlNv2aTexture *t) {
    uint64_t t0 = wl_platform_time_us();
    bool written = cache->cfg.written(cache->cfg.user, t->phys, t->total_bytes, e->stamp) ||
                   (t->palette_entries != 0 &&
                    cache->cfg.written(cache->cfg.user, t->palette_phys, 4u * t->palette_entries, e->stamp));

    cache->stats.parts.watch_us += wl_platform_time_us() - t0;
    return written;
}

// The guest's bytes at `phys` (NULL outside its memory), the time counted (stats.parts.read_us: in
// a capture's frame the capture's copy of them too)
static const uint8_t *guest_bytes(WlNv2aTexCache *cache, WlNv2a *dev, uint32_t phys, uint32_t bytes) {
    uint64_t t0 = wl_platform_time_us();
    const uint8_t *p = wl_nv2a_phys(dev, phys, bytes);

    cache->stats.parts.read_us += wl_platform_time_us() - t0;
    return p;
}

// an image made, flushed for the GPU (cfg.flush), the time counted (stats.parts.flush_us)
static void flush_image(WlNv2aTexCache *cache, void *image, size_t bytes) {
    uint64_t t0;

    // (nv2a_texguard.h: the cache's own write, counted when the GPU's fence has not retired the frame that bound it)
    wl_nv2a_texguard_written(image, bytes, cache->cfg.coherency_old ? NULL : cache->cfg.gpu_retired);
    wl_nv2a_arenaguard_made(image, bytes); // (nv2a_arenaguard.h: summed whole as written)
    if (cache->cfg.flush == NULL) {
        return;
    }
    t0 = wl_platform_time_us();
    cache->cfg.flush(cache->cfg.user, image, bytes);
    cache->stats.parts.flush_us += wl_platform_time_us() - t0;
}

// Whether the entry's texels may have been stored to since it was checked: the watch's answer,
// without reading them (false without one).
static bool written_since(WlNv2aTexCache *cache, const WlNv2aTexEntry *e) {
    return e->stamp != 0 && cache->cfg.written != NULL &&
           cache->cfg.written(cache->cfg.user, e->phys, e->source_bytes, e->stamp);
}

void wl_nv2a_texcache_guest_changed(const WlNv2aTexCache *cache, WlNv2a *dev, const WlNv2aTexture *t,
                                    const WlNv2aTexEntry *e, int8_t out[3]) {
    const uint8_t *src = wl_nv2a_phys(dev, t->phys, t->total_bytes);
    const uint8_t *palette = t->palette_entries != 0 ? wl_nv2a_phys(dev, t->palette_phys, 4u * t->palette_entries)
                                                     : NULL;

    out[0] = out[1] = out[2] = -1;
    if (src != NULL && !e->unhashed) {
        // (as the entry's hash was made: its texels whole when rehashed, else as hash_texels takes them)
        uint64_t now = e->rehashed ? hash_update(HASH_INIT, src, t->total_bytes) : texels_hash(src, t->total_bytes);

        out[0] = now != e->hash ? 1 : 0;
    }
    if (palette != NULL) {
        out[1] = hash_update(HASH_INIT, palette, 4u * t->palette_entries) != e->palette_hash ? 1 : 0;
    }
    if (e->stamp != 0 && cache->cfg.written != NULL) {
        out[2] = cache->cfg.written(cache->cfg.user, t->phys, t->total_bytes, e->stamp) ||
                         (t->palette_entries != 0 &&
                          cache->cfg.written(cache->cfg.user, t->palette_phys, 4u * t->palette_entries, e->stamp))
                     ? 1
                     : 0;
    }
}

// ---- entries ------------------------------------------------------------------------------------

// The image rectangle only sizes a linear texture: a swizzled one's register may hold anything (the
// last linear texture's), and is no part of what it is.
static uint32_t rect_of(const WlNv2aTexture *t) {
    return t->linear ? t->rect_word : 0u;
}

static WlNv2aTexEntry *find_exact(WlNv2aTexCache *cache, const WlNv2aTexture *t, bool mipmaps) {
    uint16_t link = cache->buckets[bucket_of(t->phys, t->format_word)];

    while (link != 0) {
        WlNv2aTexEntry *e = &cache->entries[link - 1];

        if (e->phys == t->phys && e->format_word == t->format_word && e->rect_word == rect_of(t) &&
            e->palette_phys == t->palette_phys && e->signs == t->signs && e->mipmaps == (uint8_t)mipmaps) {
            return e;
        }
        link = e->next;
    }
    return NULL;
}

// The texture's entry: without mip-maps, the one with them if there is no other (GX samples its
// first level alone with a filter that takes no mip-map, wl_nv2a_gx's gx_min_filter)
static WlNv2aTexEntry *find(WlNv2aTexCache *cache, const WlNv2aTexture *t, bool mipmaps) {
    WlNv2aTexEntry *e = find_exact(cache, t, mipmaps);

    if (e == NULL && !mipmaps && (e = find_exact(cache, t, true)) != NULL) {
        cache->stats.mip_shared++;
    }
    return e;
}

// the least recently drawn entry with an image, other than `keep`; with `idle`, only one not drawn
// in this frame (whose image goes back at once)
static WlNv2aTexEntry *oldest(WlNv2aTexCache *cache, const WlNv2aTexEntry *keep, bool idle) {
    WlNv2aTexEntry *found = NULL;
    unsigned i;

    for (i = 0; i < WL_NV2A_TEXCACHE_ENTRIES; i++) {
        WlNv2aTexEntry *e = &cache->entries[i];

        if (e->image != NULL && e != keep && (!idle || !gpu_reads(cache, e->used_frame)) &&
            (found == NULL || e->used_frame < found->used_frame)) {
            found = e;
        }
    }
    return found;
}

// a slot for a new entry: a free one, else the least recently drawn (evicted)
static WlNv2aTexEntry *victim(WlNv2aTexCache *cache) {
    WlNv2aTexEntry *e;
    unsigned i;

    for (i = 0; i < WL_NV2A_TEXCACHE_ENTRIES; i++) {
        if (cache->entries[i].image == NULL) {
            return &cache->entries[i];
        }
    }
    e = oldest(cache, NULL, false);
    return e != NULL && evict(cache, e) ? e : NULL;
}

// room for `bytes` more: the least recently drawn go (in an arena only those not drawn in this
// frame: an image drawn in it is only given back at its end, so evicting it makes no room now). An
// arena whose budget is its size needs none of this: its heap says when there is no room, and
// image_for then empties the window that makes it (evicting by age here would throw away images
// wherever they lie first).
static void make_room(WlNv2aTexCache *cache, size_t bytes, const WlNv2aTexEntry *keep) {
    if (cache->cfg.arena != NULL && cache->cfg.budget >= cache->heap.size) {
        return;
    }
    while (cache->stats.bytes + bytes > cache->cfg.budget) {
        WlNv2aTexEntry *e = oldest(cache, keep, cache->cfg.arena != NULL);

        if (e == NULL || !evict(cache, e)) {
            return;
        }
    }
}

// ---- room in the arena --------------------------------------------------------------------------
//
// The arena's free memory is in pieces between the images kept, and a large image may find no piece
// its size while the pieces add up to far more. Evicting the least recently drawn until it fits
// throws away textures wherever they lie, most of them nowhere near a gap they would widen, and
// often all of them without making the room. Instead the arena's blocks are looked at in address
// order: a run of blocks that may go (the images not drawn in this frame) with the free pieces
// around them is a window, and the window wide enough for the image whose newest image was drawn
// longest ago (then: with the fewest bytes) is emptied. Blocks that may not go (an image drawn in
// this frame, one evicted in it and waiting for its end, the one being made) bound the windows.

typedef struct {
    uint32_t start, end; // the block, header included, as offsets in the arena
    uint32_t used_frame;
    uint16_t entry;      // + 1; 0: a block that may not go
} ArenaBlock;

typedef struct {
    WlNv2aTexCache *cache;
    const WlNv2aTexEntry *keep;
    ArenaBlock *blocks;
    unsigned count, cap;
    const uint16_t *by_image; // entries with an image in the arena, by the image's address
    unsigned images, next;
} ArenaWalk;

static bool arena_block(void *user, const WlHeapLive *live) {
    ArenaWalk *w = user;
    WlNv2aTexCache *cache = w->cache;
    const uint8_t *base = cache->heap.base;
    ArenaBlock *b;

    if (w->count == w->cap) {
        return false;
    }
    b = &w->blocks[w->count++];
    b->start = (uint32_t)((const uint8_t *)live->ptr - base) - WL_HEAP_GRANULE;
    b->end = (uint32_t)((const uint8_t *)live->ptr - base) + (uint32_t)wl_heap_usable_size(&cache->heap, live->ptr);
    b->entry = 0;
    b->used_frame = 0;
    // (both in address order: the entries' images are met as the walk passes them)
    while (w->next < w->images && (const uint8_t *)cache->entries[w->by_image[w->next]].image < (const uint8_t *)live->ptr) {
        w->next++;
    }
    if (w->next < w->images && cache->entries[w->by_image[w->next]].image == live->ptr) {
        const WlNv2aTexEntry *e = &cache->entries[w->by_image[w->next]];

        if (e != w->keep && !gpu_reads(cache, e->used_frame)) {
            b->entry = (uint16_t)(w->by_image[w->next] + 1u);
            // (one whose texels were stored to since it was checked goes as if never drawn: its next
            // use reads them again whether it is kept or not, while evicting one whose texels are as
            // they were has its next use read them again only to make the same image)
            b->used_frame = written_since(cache, e) ? 0u : e->used_frame;
        }
    }
    return true;
}

static void sort_images(WlNv2aTexCache *cache, uint16_t *list, unsigned n) {
    unsigned i, j;

    // (insertion sort: a few hundred entries, met when an image finds no room)
    for (i = 1; i < n; i++) {
        uint16_t v = list[i];
        const uint8_t *image = cache->entries[v].image;

        for (j = i; j > 0 && (const uint8_t *)cache->entries[list[j - 1]].image > image; j--) {
            list[j] = list[j - 1];
        }
        list[j] = v;
    }
}

// Empties the best window for an image of `bytes`; false when no window is wide enough.
static bool arena_make_room(WlNv2aTexCache *cache, size_t bytes, const WlNv2aTexEntry *keep) {
    ArenaBlock blocks[WL_NV2A_TEXCACHE_ENTRIES + 16];
    uint16_t by_image[WL_NV2A_TEXCACHE_ENTRIES];
    ArenaWalk w;
    size_t need = ((bytes + WL_HEAP_GRANULE - 1u) & ~(size_t)(WL_HEAP_GRANULE - 1u)) + WL_HEAP_GRANULE;
    unsigned i, j, best_i = 0, best_j = 0, images = 0;
    bool found = false;
    uint32_t best_frame = 0;
    size_t best_bytes = 0;

    if (need > cache->heap.size) {
        return false;
    }
    for (i = 0; i < WL_NV2A_TEXCACHE_ENTRIES; i++) {
        if (cache->entries[i].image != NULL && wl_heap_owns(&cache->heap, cache->entries[i].image)) {
            by_image[images++] = (uint16_t)i;
        }
    }
    sort_images(cache, by_image, images);
    memset(&w, 0, sizeof w);
    w.cache = cache;
    w.keep = keep;
    w.blocks = blocks;
    w.cap = sizeof blocks / sizeof blocks[0];
    w.by_image = by_image;
    w.images = images;
    wl_heap_walk_live(&cache->heap, arena_block, &w);
    if (w.count == w.cap) {
        return false; // (more blocks than an arena of images holds: not ours to judge)
    }
    // windows [i, j] of blocks that may go: from the end of the block before i to the start of the
    // one after j
    for (i = 0; i < w.count; i++) {
        uint32_t newest = 0;
        size_t evicted = 0;
        size_t from = i > 0 ? blocks[i - 1].end : 0;

        if (blocks[i].entry == 0) {
            continue;
        }
        for (j = i; j < w.count && blocks[j].entry != 0; j++) {
            size_t to = j + 1 < w.count ? blocks[j + 1].start : cache->heap.size;

            newest = blocks[j].used_frame > newest ? blocks[j].used_frame : newest;
            evicted += blocks[j].end - blocks[j].start;
            if (found && newest > best_frame) {
                break; // (only worse from here)
            }
            if (to - from >= need) {
                if (!found || newest < best_frame || (newest == best_frame && evicted < best_bytes)) {
                    found = true;
                    best_i = i;
                    best_j = j;
                    best_frame = newest;
                    best_bytes = evicted;
                }
                break;
            }
        }
    }
    if (!found) {
        return false;
    }
    for (i = best_i; i <= best_j; i++) {
        evict(cache, &cache->entries[blocks[i].entry - 1u]);
    }
    return true;
}

// An image of `bytes`: when the memory has no room, entries not drawn in this frame give theirs back
// until it has (an image drawn in this frame is only given back at its end): in an arena those of
// the window arena_make_room finds, elsewhere the least recently drawn. NULL when even that does not
// make room.
static void *image_for_untimed(WlNv2aTexCache *cache, size_t bytes, const WlNv2aTexEntry *keep, bool top) {
    void *image = image_alloc_at(cache, bytes, top);

    if (image == NULL && wait_for_gpu(cache)) {
        image = image_alloc_at(cache, bytes, top);
    }
    if (image == NULL && cache->cfg.arena != NULL) {
        if (arena_make_room(cache, bytes, keep)) {
            image = image_alloc_at(cache, bytes, top);
        }
        return image;
    }
    while (image == NULL) {
        WlNv2aTexEntry *e = oldest(cache, keep, true);

        if (e == NULL) {
            return NULL;
        }
        evict(cache, e);
        image = image_alloc(cache, bytes);
    }
    return image;
}

// image_for_untimed, its time counted (stats.parts.room_us; a wait for the GPU in it in wait_us)
static void *image_for_at(WlNv2aTexCache *cache, size_t bytes, const WlNv2aTexEntry *keep, bool top) {
    uint64_t t0 = wl_platform_time_us(), waited = cache->stats.parts.wait_us;
    void *image = image_for_untimed(cache, bytes, keep, top);

    cache->stats.parts.room_us += wl_platform_time_us() - t0 - (cache->stats.parts.wait_us - waited);
    return image;
}

static void *image_for(WlNv2aTexCache *cache, size_t bytes, const WlNv2aTexEntry *keep) {
    return image_for_at(cache, bytes, keep, false);
}

// a texture that found no memory in this frame: not tried again before the next one
static bool refused_now(const WlNv2aTexCache *cache, const WlNv2aTexture *t) {
    unsigned i;

    for (i = 0; i < WL_NV2A_TEXCACHE_REFUSED; i++) {
        if (cache->refused[i].frame == cache->frame && cache->refused[i].phys == t->phys &&
            cache->refused[i].format_word == t->format_word && cache->refused[i].rect_word == rect_of(t)) {
            return true;
        }
    }
    return false;
}

static void refuse(WlNv2aTexCache *cache, const WlNv2aTexture *t, size_t bytes) {
    unsigned i = cache->refused_next++ % WL_NV2A_TEXCACHE_REFUSED;

    cache->refused[i].phys = t->phys;
    cache->refused[i].format_word = t->format_word;
    cache->refused[i].rect_word = rect_of(t);
    cache->refused[i].frame = cache->frame;
    cache->stats.no_memory++;
    WL_TEX_TRACE(wl_nv2a_textrace_texture(WL_TEX_TRACE_REFUSED, t, bytes));
    // (logged now and then: a texture refused once is refused in every frame it is drawn)
    if (cache->refused_logged == 0 || cache->frame - cache->refused_logged >= 600u) {
        cache->refused_logged = cache->frame;
        WL_LOG_W(TAG, "no memory for a texture of %u bytes (%08x, %ux%u%s, format %08x; %u kept; %u refused so far)",
                 (unsigned)bytes, (unsigned)t->phys, (unsigned)t->width, (unsigned)t->height,
                 t->linear ? " linear" : "", (unsigned)t->format_word, (unsigned)cache->stats.bytes,
                 (unsigned)cache->stats.no_memory);
    }
}

static bool scratch_for(WlNv2aTexCache *cache, size_t bytes) {
    void *grown;

    if (bytes <= cache->scratch_bytes) {
        return true;
    }
    grown = realloc(cache->scratch, bytes);
    if (grown == NULL) {
        return false;
    }
    cache->scratch = grown;
    cache->scratch_bytes = bytes;
    return true;
}

// The decoders' scratch for one conversion: the cache's own, grown as needed up to
// WL_NV2A_TEXCACHE_SCRATCH_KEPT and kept; a larger one (a big texture GX has no codec for, a cube
// map made a sphere: megabytes) is had for the conversion alone, from the arena like an image (the
// textures not drawn in this frame making room) or else the heap, and given back right after, so
// that the heap does not keep the largest scratch ever wanted.
static void *scratch_take(WlNv2aTexCache *cache, size_t bytes, const WlNv2aTexEntry *keep) {
    void *p;

    if (bytes <= WL_NV2A_TEXCACHE_SCRATCH_KEPT) {
        return scratch_for(cache, bytes) ? cache->scratch : NULL;
    }
    // (from the arena's top end, given back right after: the images' free space below it stays whole; the
    // switch "texarenaold": from its low end)
    p = cache->cfg.arena != NULL ? image_for_at(cache, bytes, keep, !cache->cfg.arena_old) : NULL;
    wl_nv2a_arenaguard_spare(p, bytes); // (nv2a_arenaguard.h: over no image; given back through image_free)
    return p != NULL ? p : malloc(bytes);
}

static void scratch_give(WlNv2aTexCache *cache, void *p) {
    if (p == NULL || p == cache->scratch) {
        return;
    }
    if (cache->cfg.arena != NULL && wl_heap_owns(&cache->heap, p)) {
        image_free(cache, p);
    } else {
        free(p);
    }
}

// Whether a wait in this lookup gave the guest lock up (cfg.lock_generation moved since its texels were read)
static bool lock_given_up(const WlNv2aTexCache *cache) {
    return cache->cfg.lock_generation != NULL && !cache->cfg.waits_old &&
           cache->cfg.lock_generation() != cache->lookup_gen;
}

// The guest lock given up during a wait in this lookup: the other guest threads ran, and may have stored
// to the texels (and palette) since they were hashed or the watch was armed over them, so what would be
// converted is not what was checked (alloc-lifetime gap 3: GX.pdf 13.6 p145 keeps the GPU's reads safe,
// not the copy's source). The texels read again (their pointers too), the watch armed again before they
// are read, and the entry's hash made again of the bytes converted. False when they are no longer readable.
static bool read_again(WlNv2aTexCache *cache, WlNv2a *dev, WlNv2aTexEntry *e, const WlNv2aTexture *t,
                       const uint8_t **src, const uint8_t **palette) {
    uint32_t stamp = 0;

    cache->stats.rechecked++;
    cache->lookup_gen = cache->cfg.lock_generation();
    if (e->stamp != 0 && watching(cache, dev)) {
        stamp = watch_arm(cache, t);
    }
    *src = guest_bytes(cache, dev, t->phys, t->total_bytes);
    *palette = t->palette_entries != 0 ? guest_bytes(cache, dev, t->palette_phys, 4u * t->palette_entries) : NULL;
    if (*src == NULL) {
        return false;
    }
    e->palette_hash = *palette != NULL ? hash_update(HASH_INIT, *palette, 4u * t->palette_entries) : 0u;
    if (e->rehashed) {
        uint64_t t0 = wl_platform_time_us();

        e->hash = hash_update(HASH_INIT, *src, t->total_bytes); // (as its rehash made it: the texels whole)
        cache->stats.parts.hash_us += wl_platform_time_us() - t0;
        cache->stats.hashed++;
        cache->stats.hashed_bytes += t->total_bytes;
    } else if (!e->unhashed) {
        e->hash = hash_texels(cache, *src, t->total_bytes);
    }
    e->stamp = stamp;
    return true;
}

// the entry's image made from the texels (its layout already set), read again when a wait on the way
// gave the guest lock up (read_again)
static bool convert(WlNv2aTexCache *cache, WlNv2a *dev, WlNv2aTexEntry *e, const WlNv2aTexture *t,
                    const uint8_t *src, const uint8_t *palette) {
    size_t scratch_bytes = wl_nv2a_texture_scratch_bytes(t, &e->layout);
    void *scratch = NULL;
    uint64_t t0;
    bool done;

    if (scratch_bytes != 0 && (scratch = scratch_take(cache, scratch_bytes, e)) == NULL) {
        return false;
    }
    if (lock_given_up(cache) && !read_again(cache, dev, e, t, &src, &palette)) {
        scratch_give(cache, scratch);
        return false;
    }
    // (a cube map: a light's falloff made its face, where the backend reads it so, else its
    // sphere map)
    t0 = wl_platform_time_us();
    done = wl_nv2a_texture_convert_cube(t, &e->layout, cache->cfg.spots, src, palette, e->image, scratch);
    cache->stats.parts.convert_us += wl_platform_time_us() - t0;
    scratch_give(cache, scratch);
    if (!done) {
        return false;
    }
    wl_nv2a_texture_note(t, &e->layout, palette); // (its fallbacks: nv2a_fallback.h)
    flush_image(cache, e->image, e->layout.total_bytes);
    e->serial = ++cache->serial;
    e->damaged = 0;
    WL_TEX_TRACE(wl_nv2a_textrace_made(e));
    wl_nv2a_flight_texture(WL_NV2A_FLIGHT_MADE, e); // (nv2a_flight.h)
    wl_nv2a_texverify_made(t, e); // (its layout against GX's rules)
    return true;
}

// Room for a texture kept smaller to be made whole: free memory, else the images of textures not
// drawn for WL_NV2A_TEXCACHE_RESTORE_FRAMES frames given back (the least recently drawn first),
// never one the frames draw now. NULL when even that does not make room.
static void *image_stale(WlNv2aTexCache *cache, size_t bytes, const WlNv2aTexEntry *keep) {
    void *image = image_alloc(cache, bytes);

    while (image == NULL) {
        WlNv2aTexEntry *e = oldest(cache, keep, true);

        if (e == NULL || cache->frame - e->used_frame < WL_NV2A_TEXCACHE_RESTORE_FRAMES || !evict(cache, e)) {
            return NULL;
        }
        image = image_alloc(cache, bytes);
    }
    return image;
}

// Whether image_stale has an image to give back for room (one not drawn for
// WL_NV2A_TEXCACHE_RESTORE_FRAMES).
static bool stale_image(WlNv2aTexCache *cache, const WlNv2aTexEntry *keep) {
    const WlNv2aTexEntry *e = oldest(cache, keep, true);

    return e != NULL && cache->frame - e->used_frame >= WL_NV2A_TEXCACHE_RESTORE_FRAMES;
}

// ---- the frame budget -----------------------------------------------------------------------------

// Whether the GPU is still drawing the frame before this one (its fence: gx_wii.c's frame end waits for
// that frame before it ends this one, under frame overlap): the processor's work until the GPU is past it
// costs the frame nothing, it would wait for the GPU then anyway. Never without the fence, or with
// "texbudgetold".
static bool gpu_behind(const WlNv2aTexCache *cache) {
    uint32_t now;

    if (cache->cfg.budget_old || cache->cfg.gpu_lag == 0 || cache->cfg.gpu_frame == NULL) {
        return false;
    }
    now = cache->cfg.gpu_frame();
    return now != 0u && !cache->cfg.gpu_retired(now - 1u);
}

// the frame's lengths for its share (cfg.frame_share): so far, and the frame before's (us)
static uint64_t frame_elapsed_us(const WlNv2aTexCache *cache) {
    return cache->cfg.clock_us() - cache->frame_start_us;
}

// The guest bytes of new textures the frame may make at its lookups: frame_budget, half the budget at a
// scene's start (cfg.scene_burst), or its share when that is more (frame_share bytes for each millisecond
// of the frame so far or of the frame before, the longer; at most 64 s counted)
static size_t frame_allowance(WlNv2aTexCache *cache, uint64_t *elapsed_us) {
    uint64_t longest, share;
    size_t allowance = cache->cfg.frame_budget;

    *elapsed_us = 0;
    if (cache->cfg.scene_burst && !cache->frame_burst &&
        (cache->frame_new >= WL_NV2A_TEXCACHE_BURST_NEW || cache->last_burst) &&
        cache->frame_new * 4u >= cache->frame_new + cache->frame_old) {
        // (a scene's start, or the frame after one: its textures largely new; the frame stays one to its end)
        cache->frame_burst = true;
        cache->stats.burst_frames++;
    }
    if (cache->frame_burst && cache->cfg.budget / 2u > allowance) {
        allowance = cache->cfg.budget / 2u;
    }
    if (cache->cfg.frame_share == 0) {
        return allowance;
    }
    *elapsed_us = frame_elapsed_us(cache);
    longest = *elapsed_us > cache->last_frame_us ? *elapsed_us : cache->last_frame_us;
    if (longest > 64000000u) {
        longest = 64000000u;
    }
    share = longest / 1000u * (uint64_t)cache->cfg.frame_share;
    return share > allowance ? (size_t)share : allowance;
}

// whether the frame has made its budget of textures (never while a capture runs: it must see every
// texture its draws read, nor in wl_nv2a_texcache_work, nor while the GPU is behind: gpu_behind), and
// its share (frame_allowance)
static bool over_budget(WlNv2aTexCache *cache, const WlNv2a *dev, size_t *allowance, uint64_t *elapsed_us) {
    *allowance = cache->cfg.frame_budget;
    *elapsed_us = 0;
    if (cache->cfg.frame_budget == 0 || cache->frame_made < cache->cfg.frame_budget || cache->working ||
        wl_nv2a_capture_active(dev)) {
        return false;
    }
    if (gpu_behind(cache)) {
        cache->stats.past_budget++; // (made now and drawn in this frame, not stood in for)
        return false;
    }
    *allowance = frame_allowance(cache, elapsed_us);
    if (*allowance > cache->stats.largest_allowance) {
        cache->stats.largest_allowance = *allowance;
    }
    if (cache->frame_made < *allowance) {
        cache->stats.shared++; // (a long frame: made now, a share of its length)
        return false;
    }
    return true;
}

// a texture put off logged with why (a frame's first WL_NV2A_TEXCACHE_PUT_OFF_LOGGED)
static void put_off_note(WlNv2aTexCache *cache, const WlNv2aTexture *t, size_t allowance, uint64_t elapsed_us) {
    if (cache->frame_put_off_logged >= WL_NV2A_TEXCACHE_PUT_OFF_LOGGED) {
        return;
    }
    cache->frame_put_off_logged++;
    cache->stats.put_off_logged++;
    WL_LOG_I(TAG,
             "texture put off (stood in for or its draw hidden): %ux%u format %02x, %u levels, %u KB at %08x; the "
             "frame %u made %u KB of its %u KB (%u ms in, the frame before %u ms; %u of its %u textures new)",
             (unsigned)t->width, (unsigned)t->height, (unsigned)t->color, (unsigned)t->levels,
             (unsigned)((t->total_bytes + 1023u) >> 10), (unsigned)t->phys, (unsigned)cache->frame,
             (unsigned)(cache->frame_made >> 10), (unsigned)(allowance >> 10), (unsigned)(elapsed_us / 1000u),
             (unsigned)(cache->last_frame_us / 1000u), cache->frame_new, cache->frame_new + cache->frame_old);
}

// a new texture put off to wl_nv2a_texcache_work (once: its other lookups in the frame find it listed)
static void defer(WlNv2aTexCache *cache, const WlNv2aTexture *t, bool mipmaps, size_t allowance,
                  uint64_t elapsed_us) {
    unsigned i;

    cache->stats.deferred++;
    WL_TEX_TRACE(wl_nv2a_textrace_texture(WL_TEX_TRACE_PUT_OFF, t, 0));
    cache->frame_deferred = true;
    for (i = 0; i < cache->deferred_count; i++) {
        const WlNv2aTexture *d = &cache->deferred[i].texture;

        if (d->phys == t->phys && d->format_word == t->format_word && rect_of(d) == rect_of(t) &&
            d->palette_phys == t->palette_phys && d->signs == t->signs) {
            cache->deferred[i].mipmaps = cache->deferred[i].mipmaps || mipmaps;
            return;
        }
    }
    cache->frame_new++;
    put_off_note(cache, t, allowance, elapsed_us);
    wl_nv2a_fb_n(WL_NV2A_FB_TEX_DEFER_FULL, cache->deferred_count >= WL_NV2A_TEXCACHE_DEFERRED);
    if (cache->deferred_count < WL_NV2A_TEXCACHE_DEFERRED) {
        cache->deferred[cache->deferred_count].texture = *t;
        cache->deferred[cache->deferred_count].mipmaps = mipmaps;
        cache->deferred_count++;
    }
}

// A texture kept smaller for want of memory, as it was: made whole again when there is room for it
// (image_stale; with its smaller image given back first when only that may make the room, and put
// back as it was where it does not: copied, its texels not read again), tried at its first use in a frame (the GPU has finished with the
// smaller image) once in WL_NV2A_TEXCACHE_RESTORE_FRAMES. `src` and `palette` its guest bytes when
// they were read (NULL: read now). *made true when its image was made anew; false when the entry
// is gone (no memory even for the smaller image again, or bad texels). One the GPU may still read
// (`drawn_now`: in a frame it has not finished, as every frame's texture is under frame overlap) is
// made whole only beside its smaller image, which goes back once the GPU is past it.
static bool restore(WlNv2aTexCache *cache, WlNv2a *dev, WlNv2aTexEntry *e, const WlNv2aTexture *t, bool drawn_now,
                    const uint8_t *src, const uint8_t *palette, bool *made) {
    WlNv2aGxLayout whole, small = e->layout;
    void *image;
    uint64_t t0, elapsed_us;
    size_t allowance;

    if (e->reduced == 0 || cache->frame - e->restore_frame < WL_NV2A_TEXCACHE_RESTORE_FRAMES ||
        over_budget(cache, dev, &allowance, &elapsed_us)) {
        return true; // (the frame budget spent: tried at a later frame's first use)
    }
    e->restore_frame = cache->frame;
    if (!wl_nv2a_texture_layout(t, e->mipmaps != 0, &whole)) {
        return true;
    }
    if (cache->cfg.arena != NULL && !drawn_now) {
        // (no room even with the smaller image given back: the whole image's block would take the
        // smaller one's and both its neighbours', at most the largest free block each. Kept as it is,
        // without the texels read again only to make the smaller image anew where it was)
        size_t room = wl_heap_usable_size(&cache->heap, e->image) + 2u * wl_heap_largest_free(&cache->heap);
        if (whole.total_bytes > room && !stale_image(cache, e)) {
            return true;
        }
    }
    if (src == NULL) {
        src = guest_bytes(cache, dev, t->phys, t->total_bytes);
        palette = t->palette_entries != 0 ? guest_bytes(cache, dev, t->palette_phys, 4u * t->palette_entries) : NULL;
        if (src == NULL) {
            return true;
        }
    }
    t0 = wl_platform_time_us();
    image = image_stale(cache, whole.total_bytes, e);
    cache->stats.parts.room_us += wl_platform_time_us() - t0;
    if (drawn_now) {
        // (the smaller image kept for the GPU: no room beside it, or no place to keep it, and the
        // texture stays smaller until the next try)
        if (image == NULL) {
            return true;
        }
        if (!release_image(cache, e->image, true)) {
            image_free(cache, image);
            return true;
        }
        e->image = NULL;
    }
    if (made != NULL) {
        *made = true; // (from here on its image is made anew, or it is gone)
    }
    if (drawn_now) {
        // (given back above)
    } else if (image != NULL) {
        image_free(cache, e->image);
    } else {
        // (the smaller image beside the room: given back, and put back if the whole one still
        // finds none: from a copy kept in the scratch when it fits there, else made again)
        bool aside = small.total_bytes <= WL_NV2A_TEXCACHE_SCRATCH_KEPT && scratch_for(cache, small.total_bytes);
        if (aside) {
            memcpy(cache->scratch, e->image, small.total_bytes);
        }
        image_free(cache, e->image);
        image = image_alloc(cache, whole.total_bytes);
        if (image == NULL) {
            image = image_alloc(cache, small.total_bytes);
            e->image = image;
            if (image != NULL && aside) {
                memcpy(image, cache->scratch, small.total_bytes);
                flush_image(cache, image, small.total_bytes);
                return true;
            }
            if (image == NULL || !convert(cache, dev, e, t, src, palette)) {
                if (image != NULL) {
                    image_free(cache, image);
                }
                e->image = NULL;
                cache->stats.bytes -= small.total_bytes;
                unlink_entry(cache, e);
                memset(e, 0, sizeof *e);
                return false;
            }
            return true;
        }
    }
    e->image = image;
    e->layout = whole;
    cache->stats.bytes += whole.total_bytes - small.total_bytes;
    if (!convert(cache, dev, e, t, src, palette)) {
        image_free(cache, image);
        cache->stats.bytes -= whole.total_bytes;
        unlink_entry(cache, e);
        memset(e, 0, sizeof *e);
        return false;
    }
    e->reduced = 0;
    cache->stats.restored++;
    cache->frame_made += t->total_bytes;
    return true;
}

// a texture GX cannot take: counted, its format code logged once
static void unknown_note(WlNv2aTexCache *cache, const WlNv2aTexture *t) {
    uint32_t bit = 1u << (t->color & 31u);

    cache->stats.unknown++;
    if (!(cache->unknown_logged[t->color >> 5] & bit)) {
        cache->unknown_logged[t->color >> 5] |= bit;
        WL_LOG_W(TAG, "a texture GX cannot take: format %02x (%s), %ux%u, %u levels", (unsigned)t->color,
                 t->known ? "a size beyond GX" : "not known", (unsigned)t->width, (unsigned)t->height,
                 (unsigned)t->levels);
    }
}

// a lookup that checks the texture (`e` its entry, NULL: none), and makes it when it must
static const WlNv2aTexEntry *lookup(WlNv2aTexCache *cache, WlNv2a *dev, const WlNv2aTexture *t, bool mipmaps,
                                   WlNv2aTexEntry *e, bool *made) {
    const uint8_t *src, *palette = NULL;
    uint64_t hash = 0, palette_hash = 0;
    uint32_t stamp;
    WlNv2aGxLayout layout;
    bool large;
    uint32_t reduced;
    uint64_t t0, elapsed_us;
    size_t allowance;

    cache->stats.checks++;
    if (e != NULL && !cache->working) {
        cache->frame_old += e->checked_frame != cache->frame;
    }
    if (e != NULL && e->stamp != 0 && !e->damaged && watching(cache, dev) && !watch_written(cache, e, t)) {
        // no store to its pages since it was checked: as it was
        if (!restore(cache, dev, e, t, gpu_reads(cache, e->used_frame), NULL, NULL, made)) {
            cache->stats.no_memory++, cache->stats.failed++;
            return NULL;
        }
        e->checked_frame = cache->frame;
        e->used_frame = cache->frame;
        cache->stats.hits++;
        cache->stats.watched++;
        return e;
    }
    if (e == NULL && refused_now(cache, t)) {
        cache->stats.refused_again++;
        cache->stats.failed++;
        return NULL;
    }
    if (e == NULL && over_budget(cache, dev, &allowance, &elapsed_us)) {
        // (the frame has made its textures: this one is made while the GPU draws, or in a later frame;
        // meanwhile the texture without mip-maps, if it is kept, rather than a stand-in)
        defer(cache, t, mipmaps, allowance, elapsed_us);
        e = mipmaps ? find_exact(cache, t, false) : NULL;
        if (e != NULL && e->checked_frame == cache->frame && !e->dynamic) {
            e->used_frame = cache->frame;
            return e;
        }
        return NULL;
    }
    if (e == NULL && !cache->working) {
        cache->frame_new++; // (made now)
    }
    src = guest_bytes(cache, dev, t->phys, t->total_bytes);
    if (src == NULL) {
        cache->stats.unreadable++;
        cache->stats.failed++;
        return NULL;
    }
    if (t->palette_entries != 0) {
        palette = guest_bytes(cache, dev, t->palette_phys, 4u * t->palette_entries);
        if (palette != NULL) {
            palette_hash = hash_update(HASH_INIT, palette, 4u * t->palette_entries);
        }
    }
    if (e != NULL) {
        bool drawn_now = gpu_reads(cache, e->used_frame);
        // (one never hashed, checked with the texels read (a capture's): unchanged when the watch
        // has seen no store since it was made, and hashed now)
        bool unchanged = e->unhashed && e->stamp != 0 && cache->cfg.written != NULL && !watch_written(cache, e, t);

        // (the watch armed before the texels are read: a store from here on is seen at the next
        // check; a texture under the watch is not hashed (unless plain: a large one), a store to
        // its pages has it made again)
        stamp = watching(cache, dev) ? watch_arm(cache, t) : 0u;
        large = stamp != 0 && (t->total_bytes > WL_NV2A_TEXCACHE_FULL_HASH || !cache->cfg.plain);

        e->checked_frame = cache->frame;
        e->used_frame = cache->frame;
        e->stamp = stamp;
        if (!large) {
            hash = hash_texels(cache, src, t->total_bytes);
            if (unchanged) {
                e->hash = hash;
                e->palette_hash = palette_hash;
            }
            e->unhashed = 0;
            if (e->hash == hash && e->palette_hash == palette_hash && !e->damaged) {
                if (!restore(cache, dev, e, t, drawn_now, src, palette, made)) {
                    cache->stats.no_memory++, cache->stats.failed++;
                    return NULL;
                }
                cache->stats.hits++;
                return e;
            }
        }
        if (large && rehashing(cache, e)) {
            // (a texture the watch saw stored to: its texels hashed whole, and kept as it was when
            // they hash as at its last making (the stores were to its neighbours on its pages, or
            // wrote what was there); one found changed WL_NV2A_TEXCACHE_REHASH_MISSES times in a row
            // is made again without)
            bool same;

            t0 = wl_platform_time_us();
            hash = hash_update(HASH_INIT, src, t->total_bytes);
            cache->stats.parts.hash_us += wl_platform_time_us() - t0;
            cache->stats.hashed++;
            cache->stats.hashed_bytes += t->total_bytes;
            same = e->rehashed && e->hash == hash && e->palette_hash == palette_hash && !e->damaged;
            e->rehash_misses = (uint8_t)(same ? 0u : e->rehashed ? e->rehash_misses + 1u : 0u);
            if (same) {
                if (!restore(cache, dev, e, t, drawn_now, src, palette, made)) {
                    cache->stats.no_memory++, cache->stats.failed++;
                    return NULL;
                }
                cache->stats.hits++;
                cache->stats.rewritten_same++;
                return e;
            }
            e->hash = hash;
            e->palette_hash = palette_hash;
            e->rehashed = 1;
            e->unhashed = 0;
        } else {
            // rewritten since: made again, in place when the GPU cannot be reading it yet
            e->hash = hash;
            e->palette_hash = palette_hash;
            e->unhashed = (uint8_t)(large && !cache->cfg.plain);
            e->rehashed = 0;
        }
        e->dynamic = 1;
        if (drawn_now) {
            // (the GPU may read the old image in this frame: a new one, the old given back at its end)
            void *image = image_for(cache, e->layout.total_bytes, e);

            if (image == NULL || !release_image(cache, e->image, true)) {
                if (image != NULL) {
                    image_free(cache, image);
                }
                // (no room to keep the old image for the GPU: converted where it is, once the GPU has done
                // with what it was given, which reads it: else the draws already given sample it half made)
                image = NULL;
            }
            if (image != NULL) {
                e->image = image;
            } else {
                cache->stats.remade_in_use++;
                if (!cache->cfg.coherency_old && cache->cfg.gpu_wait != NULL && !cache->working) {
                    t0 = wl_platform_time_us();
                    cache->cfg.gpu_wait();
                    wl_nv2a_texguard_waited();
                    cache->stats.parts.wait_us += wl_platform_time_us() - t0;
                    cache->stats.in_use_waits++;
                }
            }
        }
        if (!convert(cache, dev, e, t, src, palette)) {
            evict(cache, e);
            cache->stats.bad_texels++;
            cache->stats.failed++;
            return NULL;
        }
        cache->stats.reconverted++;
        cache->frame_made += t->total_bytes;
        if (made != NULL) {
            *made = true;
        }
        return e;
    }
    if (!t->known || !wl_nv2a_texture_layout(t, mipmaps, &layout)) {
        unknown_note(cache, t);
        cache->stats.failed++;
        return NULL;
    }
    t0 = wl_platform_time_us();
    make_room(cache, layout.total_bytes, NULL);
    cache->stats.parts.room_us += wl_platform_time_us() - t0;
    e = victim(cache);
    if (e == NULL) {
        cache->stats.no_memory++;
        cache->stats.failed++;
        return NULL;
    }
    e->image = image_for(cache, layout.total_bytes, NULL);
    e->reduced = 0;
    for (reduced = 1; e->image == NULL && reduced <= WL_NV2A_TEXCACHE_REDUCE_MAX; reduced++) {
        // (no room even with the images not drawn in this frame given back: kept smaller)
        WlNv2aGxLayout smaller;

        if (!wl_nv2a_texture_layout_reduced(t, mipmaps, reduced, &smaller)) {
            break;
        }
        e->image = image_for(cache, smaller.total_bytes, NULL);
        if (e->image != NULL) {
            layout = smaller;
            e->reduced = (uint8_t)reduced;
            e->restore_frame = cache->frame;
            cache->stats.reduced++;
        }
    }
    if (e->image == NULL) {
        refuse(cache, t, layout.total_bytes);
        cache->stats.failed++;
        return NULL;
    }
    stamp = watching(cache, dev) ? watch_arm(cache, t) : 0u;
    large = stamp != 0 && (t->total_bytes > WL_NV2A_TEXCACHE_FULL_HASH || !cache->cfg.plain);
    if (!large) {
        hash = hash_texels(cache, src, t->total_bytes);
    }
    e->phys = t->phys;
    e->format_word = t->format_word;
    e->rect_word = rect_of(t);
    e->palette_phys = t->palette_phys;
    e->source_bytes = t->total_bytes;
    e->hash = hash;
    e->palette_hash = palette_hash;
    e->mipmaps = (uint8_t)mipmaps;
    e->signs = t->signs;
    e->layout = layout;
    e->contents = t->contents;
    e->linear = t->linear;
    e->sphere = layout.sphere;
    e->width = (uint16_t)t->width;
    e->height = (uint16_t)t->height;
    e->used_frame = e->checked_frame = cache->frame;
    e->stamp = stamp;
    e->dynamic = 0;
    e->unhashed = (uint8_t)(large && !cache->cfg.plain);
    e->rehashed = 0;
    e->rehash_misses = 0;
    if (!convert(cache, dev, e, t, src, palette)) {
        image_free(cache, e->image);
        memset(e, 0, sizeof *e);
        cache->stats.bad_texels++;
        cache->stats.failed++;
        return NULL;
    }
    link_entry(cache, e);
    cache->stats.bytes += layout.total_bytes;
    cache->stats.converted++;
    {
        unsigned slot = evicted_slot(t->phys, t->format_word);

        if (cache->evicted_keys[slot] == evicted_key(t->phys, t->format_word)) {
            cache->evicted_keys[slot] = 0;
            cache->stats.made_after_evict++;
        }
    }
    cache->frame_made += t->total_bytes;
    if (mipmaps) {
        // (the texture without mip-maps, not drawn in this frame, given back: this one answers for it)
        WlNv2aTexEntry *plain = find_exact(cache, t, false);

        if (plain != NULL && plain->used_frame != cache->frame && evict(cache, plain)) {
            cache->stats.mip_replaced++;
        }
    }
    if (made != NULL) {
        *made = true;
    }
    return e;
}

const WlNv2aTexEntry *wl_nv2a_texcache_get(WlNv2aTexCache *cache, WlNv2a *dev, const WlNv2aTexture *t,
                                           bool mipmaps, bool *made) {
    const WlNv2aTexEntry *found;
    WlNv2aTexEntry *e;
    uint64_t t0;

    if (made != NULL) {
        *made = false;
    }
    cache->stats.lookups++;
    mipmaps = mipmaps && t->levels > 1; // (one level: the same image either way)
    capture_note(cache, dev);
    cache->frame_captured = cache->frame_captured || cache->capturing;
    e = find(cache, t, mipmaps);
    if (e != NULL && e->checked_frame == cache->frame && !e->dynamic && !e->damaged) {
        e->used_frame = cache->frame;
        cache->stats.hits++;
        found = e;
    } else {
        // (a check: the frame's texture work timed; the guest lock's generation as its texels are read)
        t0 = wl_platform_time_us();
        cache->in_lookup = true;
        cache->lookup_gen = cache->cfg.lock_generation != NULL ? cache->cfg.lock_generation() : 0u;
        found = lookup(cache, dev, t, mipmaps, e, made);
        cache->in_lookup = false;
        cache->frame_us += (uint32_t)(wl_platform_time_us() - t0);
    }
    if (found != NULL && found->image != NULL && (wl_nv2a_texguard_on() || wl_nv2a_arenaguard_on()) &&
        (found->guard_frame != cache->frame + 1u || found->guard_image != found->image)) {
        // (the image watched while the GPU may read it, once a frame: nv2a_texguard.h, nv2a_arenaguard.h)
        uint32_t gpu_frame = cache->cfg.gpu_frame != NULL ? cache->cfg.gpu_frame() : cache->frame;

        e = &cache->entries[found - cache->entries];
        e->guard_frame = cache->frame + 1u;
        e->guard_image = e->image;
        if (wl_nv2a_texguard_on()) {
            wl_nv2a_texguard_bind(e->image, e->layout.total_bytes, gpu_frame);
        }
        wl_nv2a_arenaguard_bound(e->image, gpu_frame);
    }
    return found;
}

bool wl_nv2a_texcache_work(WlNv2aTexCache *cache, WlNv2a *dev, bool *made) {
    bool mipmaps;
    WlNv2aTexture t;

    *made = false;
    if (cache->deferred_count == 0) {
        return false;
    }
    if (cache->in_lookup && !cache->cfg.waits_old) {
        // (a wait inside a lookup, whose entry, victim slot or room it would take: the next wait's work)
        cache->stats.work_refused++;
        return false;
    }
    // (in the order the frame's draws wanted them)
    t = cache->deferred[0].texture;
    mipmaps = cache->deferred[0].mipmaps && t.levels > 1;
    cache->deferred_count--;
    memmove(&cache->deferred[0], &cache->deferred[1], cache->deferred_count * sizeof cache->deferred[0]);
    if (find(cache, &t, mipmaps) == NULL) {
        uint64_t t0 = wl_platform_time_us();
        bool got;

        // (the frame's texture work too, though the GPU draws meanwhile: its parts are counted)
        bool outer = cache->in_lookup;

        cache->working = true;
        cache->in_lookup = true;
        cache->lookup_gen = cache->cfg.lock_generation != NULL ? cache->cfg.lock_generation() : 0u;
        got = lookup(cache, dev, &t, mipmaps, NULL, made) != NULL;
        cache->in_lookup = outer;
        cache->working = false;
        cache->frame_us += (uint32_t)(wl_platform_time_us() - t0);
        cache->stats.made_early += got && *made;
    }
    return cache->deferred_count != 0;
}
