// SPDX-License-Identifier: MIT
// The textures a backend has converted into GX's formats (nv2a_texcache.c), kept by what they are
// (their address, format word, size and, for a P8, palette) and checked against the guest's
// texels: a title rewrites some of its textures in place (a glyph cache) and reuses the memory of
// others. Within a memory budget (or an arena of its own): the least recently drawn go first, and
// their images are given back only once the GPU has finished the frame that may still read them
// (wl_nv2a_texcache_frame_done).
//
// The check. A texture is checked at its first use in each frame; one found changed once is
// checked at every use from then on. With a write watch (the configuration's `watch`/`written`:
// the runtime's MMU, whose changed bits say which guest pages were stored to), a texture whose
// pages were not written since it was made is as it was, without its texels read; one whose pages
// were is made again (unless `plain`: then hashed, and a large one made again; the texels are hashed
// at a conversion only for that). Without a watch, or while a capture runs (it must see
// the texels read), the texels are hashed: a texture of at most WL_NV2A_TEXCACHE_FULL_HASH bytes
// whole, a larger one at spread samples.
//
// Memory. A texture that finds no room even with the images not drawn in the frame given back is
// kept smaller (wl_nv2a_texture_layout_reduced: its largest levels left out, a level at a time, up
// to WL_NV2A_TEXCACHE_REDUCE_MAX) rather than not at all, and made whole again at its first use in
// a later frame (one in WL_NV2A_TEXCACHE_RESTORE_FRAMES) when there is room for it: free memory, or
// the images of textures not drawn for as many frames given back (never one the frames draw now).
//
// Time. With a frame budget (the configuration's `frame_budget`), a frame makes at most that many
// guest bytes of textures at their lookups: a texture new to the cache looked up once the frame
// has made as many is put off (the lookup answers NULL, the backend stands in for it) and kept in a
// short list, made when the processor would only wait for the GPU (wl_nv2a_texcache_work, from the
// backend's end of frame) or else at its first lookup in a later frame, so that a burst of new
// textures (a level's area, a cutscene) is spread over frames instead of stalling one. A texture
// rewritten or kept smaller is never put off (its old image is drawn meanwhile); a capture puts off
// nothing. Nor while the GPU is still drawing the frame before (the GPU's fence, cfg.gpu_retired):
// the frame's end waits for it then anyway, so a texture made meanwhile costs the frame nothing and
// is drawn in it rather than stood in for.
//
// The frame's share (cfg.frame_share, with cfg.clock_us). A frame that lasts long makes more: the
// budget grows to frame_share guest bytes for each millisecond the frame has lasted so far, or the
// frame before it lasted, whichever is longer (the guest's clock: the virtual one in the deterministic
// mode). A level's or a checkpoint's first frames last a second or more of their own (the game's own
// work, the card's reads), and a burst of new textures made in them adds a share of that, not a stall,
// so the level is drawn with its textures from its first frame instead of stand-ins for several; a
// frame of the game's usual length keeps frame_budget. A scene's start (cfg.scene_burst) makes its
// textures whole too: a frame whose textures are mostly new to the cache (WL_NV2A_TEXCACHE_BURST_NEW
// of them at least, one in four of those it looked up: a level's, a snapshot's or a cut's first
// frames, which the deterministic mode's clock does not show long; a frame of play meets a few new at
// most; or, after such a frame, one in four new however few) may make up to half the cache's budget, so
// the frames after it find them kept. A texture put off still is logged with why
// (the frame's bytes made against its allowance, its time and the one before's), a frame's first few.
//
// Waits. A lookup may wait for the GPU (room for an image, an image remade while the GPU reads it),
// and the runtime may give the guest lock up during such a wait (cfg.lock_generation counts the times):
// the other guest threads run meanwhile and may store to the texels that were hashed, or the watch
// armed over, before it. A lookup whose wait gave the lock up reads the texels again (the watch armed
// again first) and hashes what it converts. The work of the GPU's waits (wl_nv2a_texcache_work) is not
// done inside a lookup.
//
// The arena. Images are given from its low end (the smallest free block that fits); the GPU's other
// pictures (wl_nv2a_texcache_spare_alloc) and a large conversion's scratch from its top end, so that
// they do not cut the images' free space in pieces. A debug fill (cfg.fill) writes every freed byte. The arena
// guard (nv2a_arenaguard.h) sums each image as it is written and scrubs them from memory: an image found changed
// behind the cache is made again at its next use (the entry's `damaged`; the switch "arenahealold": not).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wl/platform/mem_heap.h"
#include "xbox/gpu/nv2a.h"
#include "xbox/gpu/nv2a_texture.h"

enum {
    WL_NV2A_TEXCACHE_ENTRIES = 512,
    WL_NV2A_TEXCACHE_BUCKETS = 256,
    WL_NV2A_TEXCACHE_PENDING = 256,
    WL_NV2A_TEXCACHE_FULL_HASH = 256 * 1024,
    // textures that found no memory, not tried again in the same frame
    WL_NV2A_TEXCACHE_REFUSED = 16,
    // the decoders' scratch kept between conversions at most (a larger one is had for one)
    WL_NV2A_TEXCACHE_SCRATCH_KEPT = 256 * 1024,
    // a texture kept smaller for want of memory: levels left out at most, and how often it tries
    // to be made whole again
    WL_NV2A_TEXCACHE_REDUCE_MAX = 3,
    WL_NV2A_TEXCACHE_RESTORE_FRAMES = 60,
    // textures put off by the frame budget, kept to be made while the processor waits
    WL_NV2A_TEXCACHE_DEFERRED = 64,
    // of the textures a frame puts off, the ones logged with why (a frame's first)
    WL_NV2A_TEXCACHE_PUT_OFF_LOGGED = 8,
    // a scene's start (cfg.scene_burst): new textures in a frame at least
    WL_NV2A_TEXCACHE_BURST_NEW = 8,
    WL_NV2A_TEXCACHE_EVICTED_KEYS = 256,
    // a texture the watch sees stored to, hashed before it is made again: made again without once
    // its hash has found it changed this many times in a row
    WL_NV2A_TEXCACHE_REHASH_MISSES = 4
};

typedef struct WlNv2aTexCacheConfig {
    // bytes of GX images kept (0: 4 MiB, or the arena's size)
    size_t budget;
    // a light's falloff cube made its lit face (wl_nv2a_texture_spot), for a backend whose texture
    // coordinates read it through wl_nv2a_spot_coordinates (entry->layout.spot); false: every cube
    // map a sphere map
    bool spots;
    // an arena the images are kept in (the cache's alone: a heap of its own over it, so that a
    // texture finds room by evicting others, and nothing else fragments it); NULL: alloc/release
    void *arena;
    size_t arena_bytes;
    // 32-byte aligned memory the GPU reads, and its release (NULL: aligned_alloc and free); the
    // images' without an arena (a backend's other images, render targets, use them either way)
    void *(*alloc)(void *user, size_t bytes);
    void (*release)(void *user, void *memory);
    // an image written by the processor, to memory before the GPU reads it (the Wii's
    // DCFlushRange; NULL: nothing)
    void (*flush)(void *user, void *memory, size_t bytes);
    // optional: the write watch over guest-physical memory. watch() arms it over a range: a stamp
    // (0: the stores to the range cannot be seen); written() says whether part of the range may
    // have been stored to since the stamp was had.
    uint32_t (*watch)(void *user, uint32_t phys, uint32_t bytes);
    bool (*written)(void *user, uint32_t phys, uint32_t bytes, uint32_t stamp);
    void *user;
    // the frames the GPU may still be drawing behind the one finished (1 under
    // wl_gx_set_frame_overlap; 0: each frame drawn by its end): an image drawn in one of them is
    // neither given back nor rewritten in place until the GPU is past it
    uint8_t gpu_lag;
    // optional, with gpu_lag: waits for the GPU to finish what it was given (wl_gx_sync). Called
    // at most once a frame, when an image finds no room while frames the GPU may still be drawing
    // hold the memory (a level's first frames): the images only those frames drew go back then,
    // instead of the new texture being kept smaller.
    void (*gpu_wait)(void);
    // optional, with gpu_lag: the GPU's own frame fence (wl_gx_frame_index, wl_gx_frame_retired).
    // An image given back while the GPU may read it is then freed only once the GPU has retired
    // the frame it was given back in, not merely gpu_lag frames later: a wait for the GPU that
    // timed out (the console's token timeouts) leaves it pending, so a new texture is never made
    // into memory the GPU still samples.
    uint32_t (*gpu_frame)(void);
    bool (*gpu_retired)(uint32_t frame);
    // the GPU's reads ordered as before tex-coherency (the switch "texcacheold"): an image is converted in
    // place when the frames counted (gpu_lag, a wait for the GPU) say the GPU is past it, though the fence
    // (gpu_retired) says it still draws the frame that read it (a wait that timed out), and one the GPU may
    // read is converted in place, for want of room, without waiting for the GPU first
    bool coherency_old;
    // optional: the guest bytes of textures a frame makes at its lookups before new textures are
    // put off to a later frame or the GPU's wait (wl_nv2a_texcache_work); 0: no limit. The texture
    // that crosses it is made whole, so a frame always makes one.
    size_t frame_budget;
    // optional, with frame_budget: the frame's share (above): guest bytes of textures a frame may make
    // for each millisecond it has lasted so far or the frame before it lasted, when that is more than
    // frame_budget (0: frame_budget alone); and the clock the frames are timed by (us; NULL: none, the
    // share then unused)
    size_t frame_share;
    uint64_t (*clock_us)(void);
    // a scene's start (above) makes up to half the budget of new textures (false: frame_budget, or the share)
    bool scene_burst;
    // the checks and conversions as before the cheaper ones (the switch "texplain"): a texture of at most
    // WL_NV2A_TEXCACHE_FULL_HASH bytes hashed under the watch too; wl_xbox_dxt_set_plain(true)
    bool plain;
    // texcache2's changes off (the switch "texplain2"): the conversions as before (wl_nv2a_texture_set_plain,
    // wl_xbox_tex_set_plain2), and a texture the watch saw stored to made again without its texels hashed
    bool plain2;
    // optional: how many times the guest lock was given up during the GPU's waits (the runtime's
    // gx_wait_idle): a lookup whose wait moved it reads its texels again before it converts them
    uint32_t (*lock_generation)(void);
    // the switches: "texbudgetold" (the frame budget puts textures off while the GPU is behind too),
    // "texwaitold" (no texels read again after a wait, and wl_nv2a_texcache_work inside a lookup's
    // wait), "texarenaold" (the GPU's other pictures and the scratch from the arena's low end, as the
    // images), "heapfill" (the arena's freed bytes filled: mem_heap.h's wl_heap_set_fill)
    bool budget_old, waits_old, arena_old, fill;
} WlNv2aTexCacheConfig;

typedef struct WlNv2aTexEntry {
    // what the texture is
    uint32_t phys, format_word, rect_word, palette_phys;
    uint32_t source_bytes;
    uint64_t hash, palette_hash;
    uint8_t mipmaps; // (a request without mip-maps takes it with them, never converting it twice)
    uint8_t signs;   // WlNv2aTexture.signs
    // what it became
    WlNv2aGxLayout layout;
    void *image; // layout.total_bytes: the image, then its alpha (DXT3/5), then its TLUT (P8)
    uint8_t contents, linear, sphere;
    uint16_t width, height; // the guest texture's (a linear one's coordinates are in its texels)
    // bookkeeping
    uint32_t used_frame, checked_frame;
    uint32_t stamp;  // the write watch's over its texels and palette since it was checked (0: none)
    uint32_t serial; // changes when the image is made anew
    uint8_t dynamic; // found changed once: checked at every use
    uint8_t unhashed; // checked by the write watch alone: its texels never hashed (hash 0)
    uint8_t rehashed; // stored to under the watch: `hash` its texels' whole when it was last made
    uint8_t rehash_misses; // of those checks in a row, the ones that found it changed
    uint8_t reduced; // levels left out for want of memory (0: whole)
    uint8_t damaged; // its image found changed behind the cache (nv2a_arenaguard.h): made again at its next use
    uint16_t next;   // in its bucket, + 1
    uint32_t restore_frame; // a reduced one's last try to be made whole
    // the texture guard's (nv2a_texguard.h): the frame + 1 its image was last watched in, and that image
    uint32_t guard_frame;
    const void *guard_image;
} WlNv2aTexEntry;

// The parts of the texture work timed apart (the processor's clock, us): the conversions (where
// the texels are first read when not hashed first: the pages' misses and faults), the hashes of
// texels, finding an image room (evictions, the arena's windows), the waits for the GPU to find
// it, the write watch (arming it, asking it), the reads of guest memory (the window's pointers;
// in a capture's frames the capture's copy of what is read too), and the flushes of the images
// made (DCFlushRange). The rest of the work is the checks themselves (finding the entry, restores,
// the bookkeeping).
typedef struct WlNv2aTexCacheTimes {
    uint64_t convert_us, hash_us, room_us, wait_us, watch_us, read_us, flush_us;
} WlNv2aTexCacheTimes;

typedef struct WlNv2aTexCacheStats {
    uint32_t lookups, hits, converted, reconverted, evicted, failed, hashed;
    uint32_t checks;      // lookups that looked at the texture (not its frame's first check again)
    // textures made new that were evicted not long before (one of the last WL_NV2A_TEXCACHE_EVICTED_KEYS
    // evictions' keys: the arena thrashing), and textures made again in place while the GPU may still
    // read their old image (no room beside it: a frame of half-made texels on the console)
    uint32_t made_after_evict, remade_in_use;
    uint32_t damaged; // images the arena guard found changed behind the cache, made again at their next use
    uint32_t rewritten_same; // textures the watch saw stored to whose texels hashed as before (kept)
    uint32_t watched;     // of those, answered by the write watch (unchanged, nothing read)
    uint32_t no_memory;   // of the failures, for want of memory
    uint32_t refused_again; // ...lookups of a texture refused so in their frame
    uint32_t unknown;     // ...a format or size GX cannot take
    uint32_t unreadable;  // ...texels outside guest memory
    uint32_t bad_texels;  // ...a conversion that failed
    uint32_t mip_shared;  // lookups without mip-maps answered by the texture with them
    uint32_t mip_replaced; // textures without mip-maps given back when made with them
    uint32_t reduced;     // textures kept smaller for want of memory (converted or made again so)
    uint32_t restored;    // of those, made whole again later
    uint32_t gpu_waits;   // frames whose images waited for the GPU (cfg.gpu_wait) to find room
    uint32_t fence_held;  // pending images kept past their frame because the GPU had not retired it (cfg.gpu_retired), summed per look
    // images the frames counted said the GPU was past but its fence did not (a wait that timed out): kept for
    // the GPU instead of being converted in place; and the waits for the GPU before an image it may read was
    // converted in place for want of room (cfg.coherency_old off)
    uint32_t fence_reads, in_use_waits;
    uint32_t deferred;    // lookups of a new texture put off by the frame budget (the backend stood in)
    uint32_t made_early;  // of the textures put off, made by wl_nv2a_texcache_work (while the GPU drew)
    uint32_t frames_deferred, deferred_run; // frames that put a texture off, and the most of them in a row
    // lookups past the frame budget let through because the GPU was still drawing the frame before
    uint32_t past_budget;
    // textures made past frame_budget within the frame's share (cfg.frame_share), the most guest bytes a
    // frame made, and the largest allowance a frame's share gave; the put-offs logged (a frame's first
    // WL_NV2A_TEXCACHE_PUT_OFF_LOGGED)
    uint32_t shared;
    uint32_t burst_frames; // frames taken for a scene's start (cfg.scene_burst)
    size_t most_made, largest_allowance;
    uint32_t put_off_logged;
    // lookups that read their texels again after a wait that gave the guest lock up, and
    // wl_nv2a_texcache_work calls refused inside a lookup (a wait's work)
    uint32_t rechecked, work_refused;
    // the texture work of a frame at its lookups (checks, hashes, conversions, and those made while
    // the GPU drew; the processor's clock): the longest, its guest bytes made and its parts, and the
    // frames that took 20 and 50 ms or more. A frame a capture ran in is not one of them (below).
    uint32_t worst_frame_us, worst_frame_made, frames_over_20ms, frames_over_50ms;
    WlNv2aTexCacheTimes worst_parts;
    // all frames' texture work at their lookups (the processor's clock, us), its guest bytes made,
    // and its parts timed apart; the rest is the checks
    uint64_t work_us, work_made;
    WlNv2aTexCacheTimes parts;
    // the frames a capture ran in, kept out of the above: every texture is read whole again and
    // the capture's copy of it written out (to the card on the Wii) inside its lookup, which is
    // the capture's cost, not the textures' (seconds for a screenshot of a level's frame)
    uint64_t capture_us;
    uint32_t capture_frames;
    uint64_t hashed_bytes;
    size_t bytes;         // images kept now
    size_t frame_bytes;   // of those, drawn in the last frame finished
    uint32_t frame_reduced; // textures drawn in the last frame finished kept smaller (detail missing now)
    size_t peak_frame_bytes;
    // the frame with peak_frame_bytes: its bytes by GX format (a C8's TLUT and a DXT3/5's alpha
    // included), and of those a DXT3/5's alpha images
    size_t peak_by_format[WL_GXC_FORMAT_COUNT];
    size_t peak_alpha;
} WlNv2aTexCacheStats;

typedef struct WlNv2aTexCache {
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexEntry entries[WL_NV2A_TEXCACHE_ENTRIES];
    uint16_t buckets[WL_NV2A_TEXCACHE_BUCKETS];
    void *pending[WL_NV2A_TEXCACHE_PENDING];
    uint32_t pending_frame[WL_NV2A_TEXCACHE_PENDING]; // the frame each was given back in
    uint32_t pending_gpu[WL_NV2A_TEXCACHE_PENDING];   // ...and the GPU's frame then (cfg.gpu_frame)
    unsigned pending_count;
    WlHeap heap; // over the arena, when there is one
    struct {
        uint32_t phys, format_word, rect_word, frame;
    } refused[WL_NV2A_TEXCACHE_REFUSED];
    unsigned refused_next;
    uint32_t refused_logged;
    // the keys (phys ^ format word) of recent evictions, by their low bits (stats.made_after_evict)
    uint32_t evicted_keys[WL_NV2A_TEXCACHE_EVICTED_KEYS];
    uint32_t unknown_logged[8]; // the format codes logged as unknown (a bit each)
    uint32_t frame, serial;
    uint32_t waited_frame; // the frame cfg.gpu_wait was last called in (the GPU past every frame before it)
    uint32_t gpu_offset;   // cfg.gpu_frame() - frame: a frame of the cache's as the GPU's fence counts it
    bool capturing; // a capture ran at the last lookup
    WlNv2aTexCacheStats stats;
    // the frame budget's: guest bytes made in this frame, the texture work's time, and the textures
    // put off (made by wl_nv2a_texcache_work, or forgotten at the frame's end)
    size_t frame_made;
    uint32_t frame_us;
    bool frame_captured; // a capture ran in this frame (its work is counted apart)
    WlNv2aTexCacheTimes frame_mark; // stats.parts at the frame's start
    struct {
        WlNv2aTexture texture;
        bool mipmaps;
    } deferred[WL_NV2A_TEXCACHE_DEFERRED];
    unsigned deferred_count;
    bool frame_deferred;  // a texture put off in this frame
    uint32_t deferred_run; // frames in a row that put one off, this one's before it
    // the frame's share's: the clock (cfg.clock_us) at this frame's start, the frame before's length (us),
    // and the textures this frame put off that were logged
    uint64_t frame_start_us;
    uint64_t last_frame_us;
    unsigned frame_put_off_logged;
    // the frame's textures so far: those it looked up kept (its first check of each) and those new to the
    // cache (made, or put off: each once)
    unsigned frame_old, frame_new;
    bool frame_burst, last_burst; // this frame is a scene's start (cfg.scene_burst), and the frame before was
    bool working; // in wl_nv2a_texcache_work: nothing put off, and no wait for the GPU
    bool in_lookup; // in a lookup (wl_nv2a_texcache_work then does nothing)
    uint32_t lookup_gen; // cfg.lock_generation() when the lookup's texels were read
    // the decoders' scratch (grown as needed)
    void *scratch;
    size_t scratch_bytes;
} WlNv2aTexCache;

// An empty cache (the caller's: it is large) with its configuration (NULL: the defaults).
// the hash the texels are checked by (XXH32's rounds, in the host's byte order), continued from
// `hash`: the vertex cache's too
uint64_t wl_nv2a_texcache_hash(uint64_t hash, const uint8_t *bytes, size_t count);
void wl_nv2a_texcache_init(WlNv2aTexCache *cache, const WlNv2aTexCacheConfig *cfg);
// Gives every image back (the GPU must be done with them).
void wl_nv2a_texcache_clear(WlNv2aTexCache *cache);
// The GX image of a texture, converted now if it is not kept or its texels changed (*made true
// then), reading its texels through wl_nv2a_phys. NULL when it cannot be shown (its memory not in
// guest RAM, a format or size GX has not, no memory).
const WlNv2aTexEntry *wl_nv2a_texcache_get(WlNv2aTexCache *cache, WlNv2a *dev, const WlNv2aTexture *texture,
                                           bool mipmaps, bool *made);
// A frame is drawn and the GPU has finished it: the images evicted during it are given back,
// and the next frame checks each texture again.
void wl_nv2a_texcache_frame_done(WlNv2aTexCache *cache);
void wl_nv2a_texcache_stats(const WlNv2aTexCache *cache, WlNv2aTexCacheStats *out);
// Makes the next texture the frame budget put off in this frame (between lookups, before
// wl_nv2a_texcache_frame_done: the backend calls it while it waits for the GPU at the frame's end).
// *made true when it made an image (the GPU's texture cache must be invalidated before the next
// draw). Returns whether more are left.
bool wl_nv2a_texcache_work(WlNv2aTexCache *cache, WlNv2a *dev, bool *made);
// Whether guest-physical [phys, phys + bytes) is converted and unchanged: the texels of a texture
// the cache keeps lie on part of it, and every texture kept whose texels lie on part of it is
// under the write watch with no store to its pages since it was checked (and is not kept smaller,
// which is made whole from its texels). Such bytes are not read by the cache again until they are
// stored to or the texture is evicted: a pager may let them go (and read them back when the
// watch's stores, or an eviction's conversion, need them). False without a watch. Asked between
// lookups (the GPU's thread, or under its lock); it walks every entry.
bool wl_nv2a_texcache_converted(const WlNv2aTexCache *cache, uint32_t phys, uint32_t bytes);

// For the checks of nv2a_texverify.h: whether the entry's guest bytes changed since the cache last looked at
// them (made them, or found them as they were), `t` the texture it was looked up as: out[0] its texels by
// the entry's hash (1 changed, 0 the same, -1 not hashed: the write watch alone checks it), out[1] its
// palette by its hash (-1 without one), out[2] the write watch since its last check (1 stored to, 0 not,
// -1 none armed). Reads the texels through wl_nv2a_phys (not counted in the stats).
void wl_nv2a_texcache_guest_changed(const WlNv2aTexCache *cache, WlNv2a *dev, const WlNv2aTexture *t,
                                    const WlNv2aTexEntry *e, int8_t out[3]);

// The memory the cache holds, for a census of the host's heap.
typedef struct WlNv2aTexCacheMemory {
    size_t images;        // the images kept (stats.bytes)
    size_t pending;       // images evicted in this frame, given back at its end
    size_t scratch;       // the decoders' scratch (of the heap)
    size_t arena;         // the arena's bytes (0: the images are the heap's)
    size_t arena_used;    // of those, in blocks (headers included)
    size_t arena_largest; // its largest free block (the largest image that fits without evicting)
    uint32_t fill_broken; // with cfg.fill: blocks found written after their free (mem_heap.h)
} WlNv2aTexCacheMemory;
void wl_nv2a_texcache_memory(const WlNv2aTexCache *cache, WlNv2aTexCacheMemory *out);

// Memory for the GPU's other pictures (render targets, the back buffer's park) from a free piece of
// the arena (its top end: wl_heap_alloc_top, unless cfg.arena_old), 32-aligned, no image evicted for
// it: NULL without an arena or a free piece that large.
// The piece stays the caller's until wl_nv2a_texcache_spare_free (an image that wants room later
// goes around it). The arena is the GPU thread's, as the cache's other calls.
void *wl_nv2a_texcache_spare_alloc(WlNv2aTexCache *cache, size_t bytes);
// Whether `memory` is a piece of the arena (wl_nv2a_texcache_spare_alloc's).
bool wl_nv2a_texcache_spare_owns(const WlNv2aTexCache *cache, const void *memory);
// Gives a piece back; false (nothing done) when `memory` is not the arena's: the caller frees it.
bool wl_nv2a_texcache_spare_free(WlNv2aTexCache *cache, void *memory);

// What the images kept are, for a census of the arena: bytes and count by GX format (a C8's TLUT
// and a DXT3/5's alpha included), the bytes of linear textures (pictures of the screen's size
// among them), the guest's bytes they were made from, and the largest image.
typedef struct WlNv2aTexCacheKinds {
    size_t by_format[WL_GXC_FORMAT_COUNT];
    uint32_t count_by_format[WL_GXC_FORMAT_COUNT];
    size_t linear, source, largest;
} WlNv2aTexCacheKinds;
void wl_nv2a_texcache_kinds(const WlNv2aTexCache *cache, WlNv2aTexCacheKinds *out);
