// SPDX-License-Identifier: MIT
// Vertex arrays a backend has converted for GX to read by index (nv2a_vcache.c): a title's static
// geometry (a level's BSP, drawn in several passes every frame) converted once into big-endian arrays
// GX reads through 16-bit indices (wl_gx_direct_array), so that the processor sends two bytes an
// attribute a vertex instead of fetching, converting and sending the vertex. Kept by what they are
// (the guest-physical address of the attribute's element 0, its stride and format, what it is
// converted as) and the range of elements converted, within a memory budget or an arena of its own:
// the least recently drawn go first, and their memory is given back only once the GPU has finished
// the frame that may still read it (wl_nv2a_vcache_frame_done).
//
// The check, as the texture cache's (nv2a_texcache.h): an array is checked at its first use in each
// frame. With the write watch (the runtime's MMU) an array whose pages were not written since it was
// made is as it was, its source not read; otherwise (no watch, or a capture running) its source is
// hashed. An array found changed is converted again; one found changed twice is geometry the title
// rewrites (a skinned or animated mesh) and is not kept: its draws are sent as before. A source of
// more than one guest page is hashed page by page, so that a watch that fires for a page it shares
// with data the title writes rehashes that page alone (WlNv2aVCacheConfig.whole_hash: all of it).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wl/platform/mem_heap.h"
#include "xbox/gpu/nv2a.h"
#include "xbox/gpu/nv2a_kelvin.h"

enum {
    WL_NV2A_VCACHE_ENTRIES = 512,
    WL_NV2A_VCACHE_BUCKETS = 256,
    WL_NV2A_VCACHE_PENDING = 256,
    // the elements of an array at most (GX's 16-bit indices)
    WL_NV2A_VCACHE_SPAN = 65536
};
// a normal's squared length within this of 1: of unit length (wl_nv2a_vcache_last_unit)
#define WL_NV2A_VCACHE_UNIT 0.02f

// what an attribute is converted as: the position (an F3 array: three big-endian floats), a texture
// coordinate (any format of at most two components, as the fetch widens it: s and t, big-endian
// floats), a colour (any format, as the fetch widens it, as GX's bytes r, g, b, a: nv2a_color.h)
typedef enum {
    WL_NV2A_VCACHE_POSITION = 0,
    WL_NV2A_VCACHE_TEXCOORD,
    WL_NV2A_VCACHE_COLOR,
    WL_NV2A_VCACHE_NORMAL // x, y, z as three big-endian floats (any type, decoded)
} WlNv2aVCacheKind;

typedef struct WlNv2aVCacheConfig {
    // bytes of arrays kept (0: off, nothing kept; with an arena, at most its size)
    size_t budget;
    // an arena the arrays are kept in (the cache's alone); NULL: alloc/release
    void *arena;
    size_t arena_bytes;
    // 32-byte aligned memory the GPU reads, and its release (NULL: aligned_alloc and free)
    void *(*alloc)(void *user, size_t bytes);
    void (*release)(void *user, void *memory);
    // an array written by the processor, to memory before the GPU reads it (the Wii's DCFlushRange;
    // NULL: nothing)
    void (*flush)(void *user, void *memory, size_t bytes);
    // optional: the write watch over guest-physical memory (as WlNv2aTexCacheConfig's)
    uint32_t (*watch)(void *user, uint32_t phys, uint32_t bytes);
    bool (*written)(void *user, uint32_t phys, uint32_t bytes, uint32_t stamp);
    void *user;
    // the frames the GPU may still be drawing behind the one finished (1 under
    // wl_gx_set_frame_overlap; 0: each frame drawn by its end): an array drawn in one of them is
    // neither given back nor rewritten in place until the GPU is past it
    uint8_t gpu_lag;
    // optional: waits until the GPU has drawn everything sent (wl_gx_sync), so that the arrays given
    // back pending go at once when there is no room otherwise (NULL: they wait for the frame's end).
    // False: the wait timed out, and the GPU may still read them: they stay pending (fence_old: freed
    // all the same, as before)
    bool (*gpu_wait)(void);
    // optional, with gpu_lag: the GPU's own frame fence (wl_gx_frame_index, wl_gx_frame_retired), as the
    // texture cache's (nv2a_texcache.h). An array given back while the GPU may read it is freed only once
    // the GPU has retired the frame it was given back in, and an array drawn in a frame the GPU has not
    // retired is neither evicted nor rewritten in place, whatever the frames counted say: a wait for the
    // GPU that timed out (the console's token timeouts) never lets the processor write memory the GPU
    // still reads (RVL SDK GX.pdf 13.6 p145, 13.7.2 p148: indexed data stays until the GP is done with it;
    // 13.6.1 p145: a wait that failed has proved nothing)
    uint32_t (*gpu_frame)(void);
    bool (*gpu_retired)(uint32_t frame);
    // the arrays given back as before fence: freed after any wait for the GPU, timed out or not, and the
    // source not checked again after a wait inside a lookup (the switch "fenceold")
    bool fence_old;
    // a source hashed whole at each check that reads it, never page by page
    bool whole_hash;
} WlNv2aVCacheConfig;

typedef struct WlNv2aVCacheEntry {
    // what the array is: its element 0's guest-physical address (an address the attribute's offset
    // and stride make: the array may start at a later element), stride, format and kind
    uint32_t phys0, stride;
    uint8_t type, size, kind;
    // which of its elements are converted: [first, first + count)
    uint32_t first, count;
    // what they became (count elements of the kind's size), and the source's hash: whole, or each of
    // its guest pages' (page_hash: `pages` of them, the first the page of the source's start; NULL:
    // one page, or whole_hash)
    void *array;
    uint32_t bytes;
    uint64_t hash;
    uint64_t *page_hash;
    uint32_t pages;
    // bookkeeping
    uint32_t used_frame, checked_frame;
    uint32_t guarded_frame; // the frame it was last watched in (nv2a_bufguard.h)
    uint32_t stamp;   // the write watch's over the source since it was checked (0: none)
    uint8_t changes;  // times found changed (2: rewritten geometry, not kept: array NULL)
    uint8_t nonunit;  // a normal array with an element not of unit length (|x^2 + y^2 + z^2 - 1| > WL_NV2A_VCACHE_UNIT)
    uint8_t boxed;    // a position array whose elements are all finite: box holds their box (wl_nv2a_vcache_box)
    uint16_t next;    // in its bucket, + 1
    // a position array's box, made at its conversion: each axis's least element (0..2), then its greatest (3..5)
    float box[6];
} WlNv2aVCacheEntry;

typedef struct WlNv2aVCacheStats {
    uint32_t lookups, hits, converted, reconverted, refused, evicted, failed;
    uint32_t checks, watched, hashed; // checks (an array's first use in a frame), by the watch, hashed
    uint32_t page_checks;             // checks that hashed the pages the watch found written alone
    uint64_t hashed_bytes, converted_elements;
    uint32_t gpu_waits;               // the GPU waited for to free pending arrays (cfg.gpu_wait)
    // of those, the waits that timed out (the pending arrays kept, or with fence_old freed: wait_reused of
    // them); the pending arrays kept past their frame because the GPU had not retired it, summed per look;
    // the arrays the frames counted said the GPU was past but its fence did not (kept, not evicted or
    // rewritten); the lookups whose source was checked again after a wait inside them (the guest lock given
    // up meanwhile on the Wii: the source may have been written between its check and its conversion)
    uint32_t wait_timeouts, wait_reused, fence_held, fence_reads, rechecked;
    size_t bytes, peak_bytes;         // arrays kept now, at most
    size_t frame_bytes, peak_frame_bytes; // of those, drawn in the last frame finished, at most
} WlNv2aVCacheStats;

typedef struct WlNv2aVCache {
    WlNv2aVCacheConfig cfg;
    WlNv2aVCacheEntry entries[WL_NV2A_VCACHE_ENTRIES];
    uint16_t buckets[WL_NV2A_VCACHE_BUCKETS];
    void *pending[WL_NV2A_VCACHE_PENDING];
    uint32_t pending_frame[WL_NV2A_VCACHE_PENDING]; // the frame each was given back in
    unsigned pending_count;
    unsigned waits_frame; // cfg.gpu_wait's calls in this frame
    uint32_t pending_gpu[WL_NV2A_VCACHE_PENDING]; // ...and the GPU's frame then (cfg.gpu_frame)
    uint32_t gpu_offset;     // cfg.gpu_frame() - frame: a frame of the cache's as the GPU's fence counts it
    uint32_t retired_below;  // the GPU's frames below this one known retired (each asked once)
    WlHeap heap; // over the arena, when there is one
    uint32_t frame;
    bool made;      // an array made since wl_nv2a_vcache_made last said so
    bool last_nonunit; // the array the last wl_nv2a_vcache_get returned has a normal not of unit length
    // the entry the last lookup of a position array that found one answered from (wl_nv2a_vcache_box)
    const WlNv2aVCacheEntry *last_position;
    bool capturing; // a capture ran at the last lookup
    uint32_t geo_sample; // the lookups since the last the geometry check compared (nv2a_geocheck.h)
    WlNv2aVCacheStats stats;
} WlNv2aVCache;

void wl_nv2a_vcache_init(WlNv2aVCache *cache, const WlNv2aVCacheConfig *cfg);
// every array given back (the GPU must be done with them)
void wl_nv2a_vcache_clear(WlNv2aVCache *cache);
// whether arrays are kept at all (a budget)
bool wl_nv2a_vcache_on(const WlNv2aVCache *cache);
// The array of `attrib` (a draw's, from arrays: its data and phys index `first`'s) converted as `kind`
// covering elements first .. last (the draw's least and greatest index): the address of element
// `first`'s conversion, which the draw's indices less `first` reach; NULL when it cannot be kept (no
// memory, a span beyond 16-bit indices, a format the kind does not take, rewritten geometry).
const void *wl_nv2a_vcache_get(WlNv2aVCache *cache, WlNv2a *dev, const WlNv2aAttrib *attrib, uint32_t first,
                               uint32_t last, WlNv2aVCacheKind kind);
// the bytes of an element of a kind
uint32_t wl_nv2a_vcache_element_bytes(WlNv2aVCacheKind kind);
// whether an array was made (converted, or memory reused) since the last call: GX's vertex cache must
// then be emptied (wl_gx_direct_arrays_changed)
bool wl_nv2a_vcache_made(WlNv2aVCache *cache);
// whether every normal of the array the last wl_nv2a_vcache_get returned is of unit length (within
// WL_NV2A_VCACHE_UNIT of 1 squared): GX's lighting makes the transformed normal of unit length before it lights
// (RVL SDK GX.pdf 5.1 p34, 6.3 p44), so it lights only such normals as the Xbox's dot product does
bool wl_nv2a_vcache_last_unit(const WlNv2aVCache *cache);
// The box of every element of the position array the last wl_nv2a_vcache_get of a position returned `positions`
// from (each axis's least in lo, greatest in hi; lookups of other kinds since do not matter), made once when it was
// converted: it holds every element a draw of it names. False when `positions` is not within that array, or an
// element is NaN or infinite.
bool wl_nv2a_vcache_box(const WlNv2aVCache *cache, const void *positions, float lo[3], float hi[3]);
// The GPU has drawn the frame: the arrays evicted during it go.
void wl_nv2a_vcache_frame_done(WlNv2aVCache *cache);
void wl_nv2a_vcache_stats(const WlNv2aVCache *cache, WlNv2aVCacheStats *out);
