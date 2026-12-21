// SPDX-License-Identifier: MIT
// The converted vertex arrays kept (nv2a_vcache.h): the texture cache's structure (nv2a_texcache.c)
// over arrays: buckets by what an array is, the least recently drawn evicted for room, the evicted
// arrays freed once the GPU has drawn the frame.

#include "xbox/gpu/nv2a_vcache.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/endian.h"
#include "wl/platform/platform.h"
#include "xbox/gpu/nv2a_bufguard.h"
#include "xbox/gpu/nv2a_capture.h"
#include "xbox/gpu/nv2a_color.h"
#include "xbox/gpu/nv2a_geocheck.h"
#include "xbox/gpu/nv2a_texcache.h"

#define TAG "nv2a"

static void *default_alloc(void *user, size_t bytes) {
    (void)user;
    return aligned_alloc(32, (bytes + 31u) & ~(size_t)31u);
}

static void default_release(void *user, void *memory) {
    (void)user;
    free(memory);
}

void wl_nv2a_vcache_init(WlNv2aVCache *cache, const WlNv2aVCacheConfig *cfg) {
    memset(cache, 0, sizeof *cache);
    wl_nv2a_bufguard_reset(); // (no watch of an earlier cache's or ring's)
    if (cfg != NULL) {
        cache->cfg = *cfg;
    }
    if (cache->cfg.alloc == NULL || cache->cfg.release == NULL) {
        cache->cfg.alloc = default_alloc;
        cache->cfg.release = default_release;
    }
    if (cache->cfg.arena != NULL && cache->cfg.arena_bytes >= 4096u) {
        wl_heap_init(&cache->heap, cache->cfg.arena, cache->cfg.arena_bytes, "vertex arrays");
        if (cache->cfg.budget == 0 || cache->cfg.budget > cache->heap.size) {
            cache->cfg.budget = cache->heap.size;
        }
    } else {
        cache->cfg.arena = NULL;
    }
    if (cache->cfg.watch == NULL || cache->cfg.written == NULL) {
        cache->cfg.watch = NULL;
        cache->cfg.written = NULL;
    }
    if (cache->cfg.gpu_frame == NULL || cache->cfg.gpu_retired == NULL || cache->cfg.fence_old) {
        cache->cfg.gpu_frame = NULL;
        cache->cfg.gpu_retired = NULL;
    }
    for (unsigned i = 0; i < WL_NV2A_VCACHE_ENTRIES; i++) {
        cache->entries[i].kind = 0xFFu;
    }
    cache->frame = 1;
    cache->gpu_offset = cache->cfg.gpu_frame != NULL ? cache->cfg.gpu_frame() - cache->frame : 0u;
}

bool wl_nv2a_vcache_on(const WlNv2aVCache *cache) {
    return cache->cfg.budget != 0;
}

uint32_t wl_nv2a_vcache_element_bytes(WlNv2aVCacheKind kind) {
    return kind == WL_NV2A_VCACHE_POSITION || kind == WL_NV2A_VCACHE_NORMAL ? 12u
           : kind == WL_NV2A_VCACHE_TEXCOORD                                ? 8u
                                                                            : 4u;
}

// ---- memory -------------------------------------------------------------------------------------

// an array's memory, in whole 32-byte blocks (as the GPU's buffers are written back)
static size_t padded(size_t bytes) {
    return (bytes + 31u) & ~(size_t)31u;
}

static void *array_alloc(WlNv2aVCache *cache, size_t bytes) {
    if (cache->cfg.arena != NULL) {
        return wl_heap_alloc(&cache->heap, bytes, 32, TAG, 0, 0);
    }
    return cache->cfg.alloc(cache->cfg.user, bytes);
}

static void array_free(WlNv2aVCache *cache, void *array) {
    wl_nv2a_bufguard_freed(array, cache->cfg.gpu_retired); // (nv2a_bufguard.h: its watch ends)
    if (cache->cfg.arena != NULL) {
        wl_heap_free(&cache->heap, array);
    } else {
        cache->cfg.release(cache->cfg.user, array);
    }
}

// Whether the GPU has retired its frame `gpu` (cfg.gpu_retired), each frame asked until it says so: the GPU
// draws its frames in order, so the frames before one retired are too (one read of the token register a
// frame, not one an array)
static bool gpu_retired(WlNv2aVCache *cache, uint32_t gpu) {
    if ((int32_t)(gpu - cache->retired_below) < 0) {
        return true;
    }
    if (!cache->cfg.gpu_retired(gpu)) {
        return false;
    }
    cache->retired_below = gpu + 1u;
    return true;
}

// whether the GPU may still read an array drawn in frame `used`: this frame's, or one of the
// gpu_lag frames before it that the GPU may not have finished; with the GPU's fence, also one it has not
// retired (a wait for it that timed out left it behind the frames counted: RVL SDK GX.pdf 13.6 p145)
static bool gpu_reads(WlNv2aVCache *cache, uint32_t used) {
    if (used == 0) {
        return false;
    }
    if (used + cache->cfg.gpu_lag >= cache->frame) {
        return true;
    }
    if (cache->cfg.gpu_retired != NULL && !gpu_retired(cache, used + cache->gpu_offset)) {
        cache->stats.fence_reads++;
        return true;
    }
    return false;
}

// an array the GPU may still read: given back at the end of the frame the GPU is then past (false:
// no room to remember it)
static bool release_array(WlNv2aVCache *cache, void *array, bool used_now) {
    if (!used_now) {
        array_free(cache, array);
        return true;
    }
    if (cache->pending_count == WL_NV2A_VCACHE_PENDING) {
        return false;
    }
    cache->pending_frame[cache->pending_count] = cache->frame;
    cache->pending_gpu[cache->pending_count] = cache->cfg.gpu_frame != NULL ? cache->cfg.gpu_frame() : 0u;
    cache->pending[cache->pending_count++] = array;
    return true;
}

static unsigned bucket_of(uint32_t phys0, uint32_t stride, unsigned kind) {
    return (unsigned)(((phys0 >> 4) ^ stride * 40503u ^ kind * 977u) * 2654435761u >> 24) &
           (WL_NV2A_VCACHE_BUCKETS - 1u);
}

static void unlink_entry(WlNv2aVCache *cache, WlNv2aVCacheEntry *e) {
    uint16_t *link = &cache->buckets[bucket_of(e->phys0, e->stride, e->kind)];
    uint16_t self = (uint16_t)(e - cache->entries + 1);

    while (*link != 0) {
        if (*link == self) {
            *link = e->next;
            return;
        }
        link = &cache->entries[*link - 1].next;
    }
}

static void link_entry(WlNv2aVCache *cache, WlNv2aVCacheEntry *e) {
    uint16_t *bucket = &cache->buckets[bucket_of(e->phys0, e->stride, e->kind)];

    e->next = *bucket;
    *bucket = (uint16_t)(e - cache->entries + 1);
}

// an entry's array given back (pending while the GPU may read it this frame); false when it cannot
// be yet
static bool drop_array(WlNv2aVCache *cache, WlNv2aVCacheEntry *e) {
    if (e->array == NULL) {
        return true;
    }
    if (!release_array(cache, e->array, gpu_reads(cache, e->used_frame))) {
        return false;
    }
    cache->stats.bytes -= e->bytes;
    e->array = NULL;
    e->bytes = 0;
    free(e->page_hash);
    e->page_hash = NULL;
    e->pages = 0;
    return true;
}

static bool evict(WlNv2aVCache *cache, WlNv2aVCacheEntry *e) {
    if (!drop_array(cache, e)) {
        return false;
    }
    if (e->kind != 0xFFu) {
        unlink_entry(cache, e);
        cache->stats.evicted++;
    }
    memset(e, 0, sizeof *e);
    e->kind = 0xFFu;
    return true;
}

// the least recently drawn entry not drawn in this frame (`spare` aside), or NULL
static WlNv2aVCacheEntry *eviction_candidate(WlNv2aVCache *cache, const WlNv2aVCacheEntry *spare) {
    WlNv2aVCacheEntry *best = NULL;
    unsigned i;

    for (i = 0; i < WL_NV2A_VCACHE_ENTRIES; i++) {
        WlNv2aVCacheEntry *e = &cache->entries[i];

        if (e->kind == 0xFFu || e == spare || e->array == NULL || gpu_reads(cache, e->used_frame)) {
            continue;
        }
        if (best == NULL || e->used_frame < best->used_frame) {
            best = e;
        }
    }
    return best;
}

// No room while arrays given back wait for the GPU to be past them: the GPU waited for, and every one
// of them freed (no draw sent from here on reads one: their entries are gone or moved). A frame that
// meets a model's ranges one by one makes the union of those met so far again at each, the copies
// before it pending (d40's first frame: 500-700 KB pending, 188 lookups failed and their draws sent
// whole). At most VCACHE_WAITS a frame; cfg.gpu_wait NULL: never.
enum { VCACHE_WAITS = 4 };

// A wait that timed out frees none of them (GX.pdf 13.6.1 p145: the SDK has no "timed out, so done"), and
// no other wait is tried in the frame: the lookup fails, its draw sent as before (fence_old: all freed).
static bool wait_for_gpu(WlNv2aVCache *cache) {
    bool done;

    // (an arena's room alone: a budget counts the arrays kept, not those pending)
    if (cache->cfg.gpu_wait == NULL || cache->cfg.arena == NULL || cache->pending_count == 0 ||
        cache->waits_frame >= VCACHE_WAITS) {
        return false;
    }
    done = cache->cfg.gpu_wait();
    cache->waits_frame++;
    cache->stats.gpu_waits++;
    if (!done) {
        cache->stats.wait_timeouts++;
        if (!cache->cfg.fence_old) {
            cache->waits_frame = VCACHE_WAITS;
            return false;
        }
        cache->stats.wait_reused += cache->pending_count;
    } else {
        wl_nv2a_bufguard_idle(); // (nv2a_bufguard.h: the GPU done with everything sent)
    }
    while (cache->pending_count != 0) {
        array_free(cache, cache->pending[--cache->pending_count]);
    }
    return true;
}

// memory for an array of `bytes`, the least recently drawn evicted for it (within the budget), the
// GPU waited for when what it may still read holds the room (wait_for_gpu)
static void *room(WlNv2aVCache *cache, size_t bytes, const WlNv2aVCacheEntry *spare) {
    for (;;) {
        void *array = NULL;
        WlNv2aVCacheEntry *victim;

        if (cache->stats.bytes + bytes <= cache->cfg.budget) {
            array = array_alloc(cache, bytes);
            if (array != NULL) {
                return array;
            }
        }
        victim = eviction_candidate(cache, spare);
        if (victim == NULL || !evict(cache, victim)) {
            if (!wait_for_gpu(cache)) {
                return NULL;
            }
        }
    }
}

static WlNv2aVCacheEntry *free_entry(WlNv2aVCache *cache, const WlNv2aVCacheEntry *spare) {
    WlNv2aVCacheEntry *victim = NULL;
    unsigned i;

    for (i = 0; i < WL_NV2A_VCACHE_ENTRIES; i++) {
        WlNv2aVCacheEntry *e = &cache->entries[i];

        if (e->kind == 0xFFu) {
            return e;
        }
        // (a refused one's place, the least recently met, before an array's)
        if (e != spare && e->array == NULL && (victim == NULL || e->used_frame < victim->used_frame)) {
            victim = e;
        }
    }
    if (victim == NULL) {
        victim = eviction_candidate(cache, spare);
    }
    return victim != NULL && evict(cache, victim) ? victim : NULL;
}

void wl_nv2a_vcache_clear(WlNv2aVCache *cache) {
    unsigned i;

    wl_nv2a_vcache_frame_done(cache);
    // (the GPU is done with every frame: those kept for a lagging GPU too; every watch of nv2a_bufguard.h ended)
    wl_nv2a_bufguard_idle();
    while (cache->pending_count != 0) {
        array_free(cache, cache->pending[--cache->pending_count]);
    }
    for (i = 0; i < WL_NV2A_VCACHE_ENTRIES; i++) {
        if (cache->entries[i].array != NULL) {
            array_free(cache, cache->entries[i].array);
        }
        free(cache->entries[i].page_hash);
        memset(&cache->entries[i], 0, sizeof cache->entries[i]);
        cache->entries[i].kind = 0xFFu;
    }
    memset(cache->buckets, 0, sizeof cache->buckets);
    cache->stats.bytes = 0;
    cache->last_position = NULL;
}

void wl_nv2a_vcache_frame_done(WlNv2aVCache *cache) {
    size_t drawn = 0;
    unsigned i, kept = 0;

    // (the GPU is past the frames gpu_lag before this one: with its fence, once it has retired them)
    for (i = 0; i < cache->pending_count; i++) {
        if (cache->pending_frame[i] + cache->cfg.gpu_lag <= cache->frame &&
            (cache->cfg.gpu_retired == NULL || gpu_retired(cache, cache->pending_gpu[i]))) {
            array_free(cache, cache->pending[i]);
        } else {
            cache->pending_frame[kept] = cache->pending_frame[i];
            cache->pending_gpu[kept] = cache->pending_gpu[i];
            cache->pending[kept++] = cache->pending[i];
        }
    }
    if (cache->cfg.gpu_retired != NULL) {
        for (i = 0; i < kept; i++) {
            cache->stats.fence_held += cache->pending_frame[i] + cache->cfg.gpu_lag <= cache->frame;
        }
    }
    cache->pending_count = kept;
    for (i = 0; i < WL_NV2A_VCACHE_ENTRIES; i++) {
        const WlNv2aVCacheEntry *e = &cache->entries[i];

        if (e->kind != 0xFFu && e->array != NULL && e->used_frame == cache->frame) {
            drawn += e->bytes;
        }
    }
    cache->waits_frame = 0;
    // (nv2a_bufguard.h: the arrays and the made ring's draws the GPU retired sampled again)
    wl_nv2a_bufguard_frame(cache->cfg.gpu_retired, wl_platform_time_us());
    cache->stats.frame_bytes = drawn;
    if (drawn > cache->stats.peak_frame_bytes) {
        cache->stats.peak_frame_bytes = drawn;
    }
    cache->frame++;
    if (cache->cfg.gpu_frame != NULL) {
        // (the frames the GPU's fence counts kept beside the cache's: a frame ended elsewhere moves the
        // cache's frames later on the fence's count, which asks about a later frame than the one drawn)
        uint32_t offset = cache->cfg.gpu_frame() - cache->frame;

        cache->gpu_offset = (int32_t)(offset - cache->gpu_offset) > 0 ? offset : cache->gpu_offset;
    }
}

void wl_nv2a_vcache_stats(const WlNv2aVCache *cache, WlNv2aVCacheStats *out) {
    *out = cache->stats;
}

bool wl_nv2a_vcache_last_unit(const WlNv2aVCache *cache) {
    return !cache->last_nonunit;
}

bool wl_nv2a_vcache_box(const WlNv2aVCache *cache, const void *positions, float lo[3], float hi[3]) {
    const WlNv2aVCacheEntry *e = cache->last_position;
    const uint8_t *p = positions;

    if (e == NULL || e->kind != WL_NV2A_VCACHE_POSITION || !e->boxed || e->array == NULL ||
        p < (const uint8_t *)e->array || p >= (const uint8_t *)e->array + (size_t)e->count * 12u) {
        return false;
    }
    memcpy(lo, e->box, 3u * sizeof *lo);
    memcpy(hi, e->box + 3, 3u * sizeof *hi);
    return true;
}

bool wl_nv2a_vcache_made(WlNv2aVCache *cache) {
    bool made = cache->made;

    cache->made = false;
    return made;
}

// ---- the arrays ---------------------------------------------------------------------------------

// the guest-physical range an entry's elements are read from
static uint32_t source_phys(const WlNv2aVCacheEntry *e) {
    return e->phys0 + e->first * e->stride;
}

static uint32_t source_bytes(const WlNv2aVCacheEntry *e) {
    return (e->count - 1u) * e->stride + wl_nv2a_attrib_bytes(e->type, e->size);
}

static bool watching(const WlNv2aVCache *cache, const WlNv2a *dev) {
    return cache->cfg.watch != NULL && !wl_nv2a_capture_active(dev);
}

// the elements converted from `src` (element `first`'s attribute) into `array`, as the fetch makes
// them (wl_nv2a_attrib_decode), to the bit
static void convert(WlNv2aVCache *cache, WlNv2aVCacheEntry *e, const uint8_t *src, void *array) {
    uint8_t *out = array;
    uint32_t i;

    // (nv2a_bufguard.h: the cache's own write, counted when the GPU's fence has not retired the frame that drew what
    // the memory held)
    wl_nv2a_bufguard_reuse(array, padded(e->bytes), cache->cfg.gpu_retired);
    e->nonunit = 0;
    e->boxed = 0;
    if (e->kind == WL_NV2A_VCACHE_POSITION) {
        // (and the elements' box, for the clip guard's look at a draw of it: wl_nv2a_vcache_box)
        float box[6] = {INFINITY, INFINITY, INFINITY, -INFINITY, -INFINITY, -INFINITY};
        bool finite = true;

        for (i = 0; i < e->count; i++, src += e->stride, out += 12) {
            uint32_t w[3] = {wl_rd_le32(src), wl_rd_le32(src + 4), wl_rd_le32(src + 8)};
            float f[3];
            unsigned k;

            wl_wr_be32(out, w[0]);
            wl_wr_be32(out + 4, w[1]);
            wl_wr_be32(out + 8, w[2]);
            memcpy(f, w, sizeof f);
            for (k = 0; k < 3u; k++) {
                finite = finite && fabsf(f[k]) <= 3.4028235e38f;
                box[k] = f[k] < box[k] ? f[k] : box[k];
                box[3 + k] = f[k] > box[3 + k] ? f[k] : box[3 + k];
            }
        }
        memcpy(e->box, box, sizeof box);
        e->boxed = finite && e->count != 0 ? 1u : 0u;
    } else if (e->kind == WL_NV2A_VCACHE_COLOR) {
        for (i = 0; i < e->count; i++, src += e->stride, out += 4) {
            float value[4];

            wl_nv2a_attrib_decode(e->type, e->size, src, value);
            wl_wr_be32(out, wl_nv2a_color_word(value));
        }
    } else if (e->kind == WL_NV2A_VCACHE_NORMAL) {
        for (i = 0; i < e->count; i++, src += e->stride, out += 12) {
            float value[4];
            uint32_t bits[3];

            wl_nv2a_attrib_decode(e->type, e->size, src, value);
            // (GX's lighting makes a normal of unit length before it lights: one that is not, noted)
            if (fabsf(value[0] * value[0] + value[1] * value[1] + value[2] * value[2] - 1.0f) > WL_NV2A_VCACHE_UNIT) {
                e->nonunit = 1;
            }
            memcpy(bits, value, sizeof bits);
            wl_wr_be32(out, bits[0]);
            wl_wr_be32(out + 4, bits[1]);
            wl_wr_be32(out + 8, bits[2]);
        }
    } else {
        for (i = 0; i < e->count; i++, src += e->stride, out += 8) {
            float value[4];
            uint32_t bits[2];

            wl_nv2a_attrib_decode(e->type, e->size, src, value);
            memcpy(bits, value, sizeof bits);
            wl_wr_be32(out, bits[0]);
            wl_wr_be32(out + 4, bits[1]);
        }
    }
    if (cache->cfg.flush != NULL) {
        cache->cfg.flush(cache->cfg.user, array, padded(e->bytes));
    }
    cache->stats.converted_elements += e->count;
    cache->made = true;
}

static uint64_t hash_source(WlNv2aVCache *cache, const uint8_t *src, uint32_t bytes) {
    cache->stats.hashed++;
    cache->stats.hashed_bytes += bytes;
    return wl_nv2a_texcache_hash(0x9E3779B97F4A7C15ull, src, bytes);
}

// ---- the source page by page --------------------------------------------------------------------
enum { VCACHE_PAGE = 4096u };

// the guest pages the entry's source spans
static uint32_t source_pages(const WlNv2aVCacheEntry *e) {
    uint32_t phys = source_phys(e);

    return (phys + source_bytes(e) - 1u) / VCACHE_PAGE - phys / VCACHE_PAGE + 1u;
}

// the part of the source in its page k: its offset in the source and its bytes
static uint32_t page_part(const WlNv2aVCacheEntry *e, uint32_t k, uint32_t *bytes) {
    uint32_t phys = source_phys(e), end = phys + source_bytes(e);
    uint32_t from = (phys / VCACHE_PAGE + k) * VCACHE_PAGE, to = from + VCACHE_PAGE;

    from = from > phys ? from : phys;
    to = to < end ? to : end;
    *bytes = to - from;
    return from - phys;
}

static uint64_t hash_page(WlNv2aVCache *cache, const WlNv2aVCacheEntry *e, const uint8_t *src, uint32_t k) {
    uint32_t bytes, at = page_part(e, k, &bytes);

    return hash_source(cache, src + at, bytes);
}

// every page's hash, into a new table (NULL: no memory)
static uint64_t *hash_pages(WlNv2aVCache *cache, const WlNv2aVCacheEntry *e, const uint8_t *src) {
    uint64_t *pages = malloc((size_t)e->pages * sizeof *pages);
    uint32_t k;

    for (k = 0; pages != NULL && k < e->pages; k++) {
        pages[k] = hash_page(cache, e, src, k);
    }
    return pages;
}

// whether the source's page k was written since `stamp`
static bool page_written(WlNv2aVCache *cache, const WlNv2aVCacheEntry *e, uint32_t k, uint32_t stamp) {
    uint32_t bytes, at = page_part(e, k, &bytes);

    return cache->cfg.written(cache->cfg.user, source_phys(e) + at, bytes, stamp);
}

// Whether the entry's source is as it was converted; the entry checked (its watch armed again). An
// entry hashed page by page rehashes the pages the watch found written, and when one of them changed
// (or there is no watch to say which) all of them, into a new table (*pages_out) that is its own
// once it is converted again.
static bool unchanged(WlNv2aVCache *cache, WlNv2a *dev, WlNv2aVCacheEntry *e, const uint8_t **src_out,
                      uint64_t *hash_out, uint64_t **pages_out) {
    uint32_t phys = source_phys(e), bytes = source_bytes(e), before = e->stamp;
    const uint8_t *src;
    uint64_t hash;

    cache->stats.checks++;
    *pages_out = NULL;
    if (e->stamp != 0 && watching(cache, dev) && !cache->cfg.written(cache->cfg.user, phys, bytes, e->stamp)) {
        cache->stats.watched++;
        return true;
    }
    src = wl_nv2a_phys(dev, phys, bytes);
    if (src == NULL) {
        return false;
    }
    // (the watch armed before the source is read: a store from here on is seen at the next check)
    e->stamp = watching(cache, dev) ? cache->cfg.watch(cache->cfg.user, phys, bytes) : 0u;
    *src_out = src;
    if (e->page_hash != NULL) {
        uint64_t *pages;
        uint32_t k;
        bool same = true;

        if (before != 0 && watching(cache, dev)) {
            // (the pages written since the last check alone, the others as they were)
            for (k = 0; k < e->pages; k++) {
                if (page_written(cache, e, k, before) && hash_page(cache, e, src, k) != e->page_hash[k]) {
                    break;
                }
            }
            if (k == e->pages) {
                cache->stats.page_checks++;
                return true;
            }
        }
        pages = hash_pages(cache, e, src);
        if (pages != NULL) {
            for (k = 0; k < e->pages; k++) {
                same = same && pages[k] == e->page_hash[k];
            }
            if (same) {
                free(pages);
                return true;
            }
            *pages_out = pages;
            return false;
        }
        // (no memory for a new table: hashed whole from here on, found changed now)
        free(e->page_hash);
        e->page_hash = NULL;
        e->pages = 0;
        *hash_out = hash_source(cache, src, bytes);
        return false;
    }
    hash = hash_source(cache, src, bytes);
    *hash_out = hash;
    return hash == e->hash;
}

// The entry's source looked at again after a wait inside its lookup: the watch armed again, then the hash
// (or each page's) of the bytes as they are now, which the conversion that follows reads.
static void recheck(WlNv2aVCache *cache, WlNv2a *dev, WlNv2aVCacheEntry *e, const uint8_t *src, uint64_t *hash_out,
                    uint64_t **pages_out) {
    cache->stats.rechecked++;
    e->stamp = watching(cache, dev) ? cache->cfg.watch(cache->cfg.user, source_phys(e), source_bytes(e)) : 0u;
    free(*pages_out);
    *pages_out = e->page_hash != NULL ? hash_pages(cache, e, src) : NULL;
    if (*pages_out == NULL) {
        // (hashed whole: no table, or no memory for a new one)
        free(e->page_hash);
        e->page_hash = NULL;
        e->pages = 0;
        *hash_out = hash_source(cache, src, source_bytes(e));
    }
}

// A capture begun: the arrays checked before it are checked again at their next use, so the capture
// reads every array its draws read (as the texture cache does).
static void capture_note(WlNv2aVCache *cache, const WlNv2a *dev) {
    bool running = wl_nv2a_capture_running(dev);

    if (running && !cache->capturing) {
        unsigned i;

        for (i = 0; i < WL_NV2A_VCACHE_ENTRIES; i++) {
            cache->entries[i].checked_frame = 0; // (frames count from 1)
        }
    }
    cache->capturing = running;
}

// a new entry for [first, first + count) of the array, converted
static WlNv2aVCacheEntry *make(WlNv2aVCache *cache, WlNv2a *dev, const WlNv2aVCacheEntry *key, uint32_t first,
                               uint32_t count, const WlNv2aVCacheEntry *spare) {
    WlNv2aVCacheEntry *e = free_entry(cache, spare);
    const uint8_t *src;

    if (e == NULL) {
        return NULL;
    }
    *e = *key;
    e->first = first;
    e->count = count;
    e->bytes = (uint32_t)padded(count * wl_nv2a_vcache_element_bytes((WlNv2aVCacheKind)key->kind));
    src = wl_nv2a_phys(dev, source_phys(e), source_bytes(e));
    e->array = src != NULL ? room(cache, padded(e->bytes), spare) : NULL;
    if (e->array == NULL) {
        memset(e, 0, sizeof *e);
        e->kind = 0xFFu;
        return NULL;
    }
    e->stamp = watching(cache, dev) ? cache->cfg.watch(cache->cfg.user, source_phys(e), source_bytes(e)) : 0u;
    e->pages = cache->cfg.whole_hash ? 1u : source_pages(e);
    e->page_hash = e->pages > 1u ? hash_pages(cache, e, src) : NULL;
    if (e->page_hash == NULL) {
        e->pages = 0;
        e->hash = hash_source(cache, src, source_bytes(e));
    }
    e->checked_frame = cache->frame;
    convert(cache, e, src, e->array);
    cache->stats.bytes += e->bytes;
    if (cache->stats.bytes > cache->stats.peak_bytes) {
        cache->stats.peak_bytes = cache->stats.bytes;
    }
    cache->stats.converted++;
    link_entry(cache, e);
    return e;
}

// (nv2a_geocheck.h, a sampled lookup) the draw's first, last and middle elements of the array GX is to read
// against the guest's bytes converted again by the geometry check's own decoder: a difference is an array kept
// stale (the guest wrote its source unseen) or converted wrong
static void geo_check(WlNv2a *dev, const WlNv2aVCacheEntry *e, uint32_t first, uint32_t last) {
    const uint32_t picks[3] = {first, last, first + (last - first) / 2u};
    const uint32_t esize = wl_nv2a_vcache_element_bytes((WlNv2aVCacheKind)e->kind);
    const uint32_t bytes = wl_nv2a_attrib_bytes(e->type, e->size);
    unsigned n, w;

    for (n = 0; n < 3; n++) {
        uint32_t i = picks[n], phys = e->phys0 + i * e->stride, want[3], words = esize / 4u;
        const uint8_t *src = wl_nv2a_phys(dev, phys, bytes);
        const uint8_t *got = (const uint8_t *)e->array + (size_t)(i - e->first) * esize;
        float value[4];

        if (src == NULL || (n != 0 && i == picks[n - 1u])) {
            continue;
        }
        wl_nv2a_geocheck_decode(e->type, e->size, src, value);
        if (e->kind == WL_NV2A_VCACHE_COLOR) {
            want[0] = wl_nv2a_color_word(value);
        } else {
            memcpy(want, value, 4u * words);
        }
        for (w = 0; w < words; w++) {
            if (wl_rd_be32(got + 4u * w) != want[w]) {
                wl_nv2a_geocheck_fault(WL_NV2A_GEO_VCACHE, 0, i,
                                       "kept array (kind %u, format %u.%u, stride %u) at %08x: word %u %08x, the guest's "
                                       "%08x (checked in frame %u, now %u, changes %u)",
                                       (unsigned)e->kind, (unsigned)e->type, (unsigned)e->size, (unsigned)e->stride,
                                       (unsigned)phys, w, (unsigned)wl_rd_be32(got + 4u * w), (unsigned)want[w],
                                       (unsigned)e->checked_frame, (unsigned)e->used_frame, (unsigned)e->changes);
                break;
            }
        }
        wl_nv2a_geocheck_compared(0, 0, 1);
    }
}

const void *wl_nv2a_vcache_get(WlNv2aVCache *cache, WlNv2a *dev, const WlNv2aAttrib *attrib, uint32_t first,
                               uint32_t last, WlNv2aVCacheKind kind) {
    WlNv2aVCacheEntry key, *e = NULL, *near = NULL;
    uint32_t esize = wl_nv2a_vcache_element_bytes(kind);
    uint16_t link;

    if (!wl_nv2a_vcache_on(cache) || attrib->data == NULL || last < first) {
        return NULL;
    }
    cache->stats.lookups++;
    capture_note(cache, dev);
    if ((kind == WL_NV2A_VCACHE_POSITION && (attrib->type != WL_NV2A_VTX_F || attrib->size != 3)) ||
        (kind == WL_NV2A_VCACHE_TEXCOORD && (attrib->size == 0 || attrib->size > 2)) ||
        wl_nv2a_attrib_bytes(attrib->type, attrib->size) == 0 || last - first >= WL_NV2A_VCACHE_SPAN) {
        cache->stats.refused++;
        return NULL;
    }
    memset(&key, 0, sizeof key);
    key.phys0 = attrib->phys - first * attrib->stride;
    key.stride = attrib->stride;
    key.type = attrib->type;
    key.size = attrib->size;
    key.kind = (uint8_t)kind;
    for (link = cache->buckets[bucket_of(key.phys0, key.stride, key.kind)]; link != 0;
         link = cache->entries[link - 1].next) {
        WlNv2aVCacheEntry *c = &cache->entries[link - 1];

        if (c->phys0 != key.phys0 || c->stride != key.stride || c->type != key.type || c->size != key.size ||
            c->kind != key.kind) {
            continue;
        }
        if (c->changes >= 2) {
            // (rewritten geometry: sent as before)
            c->used_frame = cache->frame;
            cache->stats.refused++;
            return NULL;
        }
        if (c->array != NULL && c->first <= first && last < c->first + c->count) {
            e = c;
            break;
        }
        if (c->array != NULL) {
            near = c;
        }
    }
    if (e == NULL && near != NULL) {
        // (the array met with another range: one entry over both, when 16-bit indices reach)
        uint32_t lo = near->first < first ? near->first : first;
        uint32_t hi = near->first + near->count - 1u > last ? near->first + near->count - 1u : last;

        if (hi - lo < WL_NV2A_VCACHE_SPAN) {
            if (!gpu_reads(cache, near->used_frame)) {
                // (not read by the GPU now: its memory free for the one over both)
                evict(cache, near);
                e = make(cache, dev, &key, lo, hi - lo + 1u, NULL);
            } else {
                e = make(cache, dev, &key, lo, hi - lo + 1u, near);
                if (e != NULL) {
                    evict(cache, near);
                }
            }
        }
    }
    if (e == NULL) {
        e = make(cache, dev, &key, first, last - first + 1u, NULL);
        if (e == NULL) {
            cache->stats.failed++;
            return NULL;
        }
    } else if (e->checked_frame != cache->frame || (e->stamp != 0 && watching(cache, dev))) {
        // (checked once a frame, and under the write watch at every use, which costs a page's look:
        // an array the guest writes again within a frame, a ring of quads drawn range by range, is
        // otherwise drawn as it was at the frame's first check, a30's decals lost)
        const uint8_t *src = NULL;
        uint64_t hash = 0, *pages = NULL;

        if (!unchanged(cache, dev, e, &src, &hash, &pages)) {
            if (src == NULL || ++e->changes >= 2) {
                free(pages);
                // (rewritten twice, or no longer guest RAM: not kept)
                drop_array(cache, e);
                e->changes = 2;
                e->used_frame = cache->frame;
                cache->stats.refused++;
                return NULL;
            }
            if (gpu_reads(cache, e->used_frame)) {
                // (the GPU may still read the old one: the new one elsewhere)
                uint32_t waits = cache->stats.gpu_waits;
                void *array = room(cache, padded(e->bytes), e);

                if (array == NULL || !release_array(cache, e->array, true)) {
                    if (array != NULL) {
                        array_free(cache, array);
                    }
                    // (its array the old contents still: the watch armed by the check forgotten, so
                    // the next check hashes the source again and finds it changed, not "unwritten")
                    e->stamp = 0;
                    free(pages);
                    cache->stats.failed++;
                    return NULL;
                }
                e->array = array;
                if (cache->stats.gpu_waits != waits && !cache->cfg.fence_old) {
                    // (room waited for the GPU, and on the Wii gave the guest lock up meanwhile
                    // (nv2a_adapter.c's gx_wait_idle): the source checked again, its watch armed
                    // before it is read, so the hash kept is of the bytes converted)
                    recheck(cache, dev, e, src, &hash, &pages);
                }
            }
            if (pages != NULL) {
                free(e->page_hash);
                e->page_hash = pages;
            } else {
                e->hash = hash;
            }
            convert(cache, e, src, e->array);
            cache->stats.reconverted++;
        }
        e->checked_frame = cache->frame;
    }
    e->used_frame = cache->frame;
    if (e->guarded_frame != cache->frame && wl_nv2a_bufguard_on()) {
        // (watched while the GPU may read it, once a frame: nv2a_bufguard.h)
        e->guarded_frame = cache->frame;
        wl_nv2a_bufguard_submit(WL_NV2A_BUFGUARD_ARRAY, e->array, e->bytes,
                                cache->cfg.gpu_frame != NULL ? cache->cfg.gpu_frame() : 0u, 0u);
    }
    cache->stats.hits++;
    cache->last_nonunit = e->nonunit != 0;
    cache->last_position = kind == WL_NV2A_VCACHE_POSITION ? e : cache->last_position;
    if (wl_nv2a_geocheck_sample(&cache->geo_sample)) {
        geo_check(dev, e, first, last);
    }
    return (const uint8_t *)e->array + (size_t)(first - e->first) * esize;
}
