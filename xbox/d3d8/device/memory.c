// SPDX-License-Identifier: MIT
// xbox/d3d8/device: the device's memory. What GX reads (the textures' copies, the render targets' pictures, the
// back buffer's park) and the draws' scratch come from the arena the runtime hands the device (WlD3d8Config.arena:
// the textures' arena xbox/gpu's model would have had), or from the heap without one. The arena's pieces are
// recorded beside it (never inside: GX copies into the pieces), by offset; textures and targets are had from its
// bottom, scratch and temporaries from its top, so the long-lived pieces and the short-lived ones do not
// fragment each other. When a piece does not fit, the textures not drawn this frame are given back, the least
// recently used first, then those drawn earlier in this frame, never one the draw being made uses (texture.c
// d3d8_textures_evict).
//
// GX draws from its FIFO behind the processor: "All the indexed data and texture data that the CPU provides must
// remain available until the GP has read it" (RVL SDK GX.pdf 13.6 p145). So a piece GX may still read (a texture's
// copy and its TLUT, a target's picture) is not given back when the device lets it go but retired (d3d8_mem_retire):
// kept, behind a draw-sync token sent after every draw so far (wl_gx_fence, GX.pdf 13.6.2 p145-146), until GX is past
// the token, then given back. A texture made again within a frame (Halo's font cache, between two strings) or
// released by the title waits for nothing; an ask for room waits for GX only when nothing else is free. Without the
// retire (wl_d3d8_set_retire off: the title switch "d3d8retireold") the callers wait for GX (wl_gx_sync) before they
// give a piece back, the way before. The draws' scratch is the processor's alone: GX is sent the vertices in the FIFO
// (GX_DIRECT; GX.pdf E.3.2.2 p185), never an array in memory. A piece given back and taken again for GX invalidates
// GX's texture cache before it is drawn from, as its tags may still name the address ("A new texture is copied into
// the memory occupied by a previously used texture": GX.pdf 8.7 p83); the texels themselves are flushed from the
// processor's data cache by their maker (wl_gpu_buffer_commit: DCFlushRange, GX.pdf E.3.2 p184).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/mem_census.h"
#include "xbox/d3d8/device/d3d8_internal.h"

// ---- the arena -------------------------------------------------------------------------------------

void d3d8_arena_init(D3d8Arena *a, void *base, uint32_t bytes, D3d8Block *blocks, uint32_t cap) {
    uintptr_t b = (uintptr_t)base, aligned = (b + (D3D8_MEM_ALIGN - 1u)) & ~(uintptr_t)(D3D8_MEM_ALIGN - 1u);

    memset(a, 0, sizeof *a);
    if (base == NULL || blocks == NULL || cap == 0 || bytes < aligned - b + D3D8_MEM_ALIGN) {
        return;
    }
    a->base = (uint8_t *)aligned;
    a->bytes = (uint32_t)((bytes - (aligned - b)) & ~(uint32_t)(D3D8_MEM_ALIGN - 1u));
    a->blocks = blocks;
    a->cap = cap;
}

static uint32_t gap_end(const D3d8Arena *a, uint32_t i) { // the gap before block i (i == count: the last gap)
    return i < a->count ? a->blocks[i].off : a->bytes;
}

static uint32_t gap_start(const D3d8Arena *a, uint32_t i) {
    return i == 0 ? 0u : a->blocks[i - 1u].off + a->blocks[i - 1u].bytes;
}

void *d3d8_arena_alloc(D3d8Arena *a, uint32_t bytes, bool high) {
    uint32_t n = (bytes + (D3D8_MEM_ALIGN - 1u)) & ~(uint32_t)(D3D8_MEM_ALIGN - 1u), i, k, off = 0;
    bool found = false;

    if (a->base == NULL || bytes == 0 || n < bytes || n > a->bytes || a->count >= a->cap) {
        return NULL;
    }
    for (k = 0; k <= a->count; k++) {
        // (gap i: from the bottom first, or from the top)
        i = high ? a->count - k : k;
        if (gap_end(a, i) - gap_start(a, i) >= n) {
            off = high ? gap_end(a, i) - n : gap_start(a, i);
            found = true;
            break;
        }
    }
    if (!found) {
        return NULL;
    }
    memmove(&a->blocks[i + 1u], &a->blocks[i], (a->count - i) * sizeof *a->blocks);
    a->blocks[i].off = off;
    a->blocks[i].bytes = n;
    a->count++;
    a->used += n;
    a->peak = a->used > a->peak ? a->used : a->peak;
    return a->base + off;
}

bool d3d8_arena_owns(const D3d8Arena *a, const void *p) {
    return a->base != NULL && (const uint8_t *)p >= a->base && (const uint8_t *)p < a->base + a->bytes;
}

// the piece at p's offset: its index, or a->count when the arena gave none there
static uint32_t arena_find(const D3d8Arena *a, const void *p);

uint32_t d3d8_arena_piece(const D3d8Arena *a, const void *p) {
    return p != NULL && d3d8_arena_owns(a, p) ? arena_find(a, p) : a->count;
}

uint32_t d3d8_arena_gap_start(const D3d8Arena *a, uint32_t i) {
    return gap_start(a, i);
}

uint32_t d3d8_arena_gap_end(const D3d8Arena *a, uint32_t i) {
    return gap_end(a, i);
}

static uint32_t arena_find(const D3d8Arena *a, const void *p) {
    uint32_t off = (uint32_t)((const uint8_t *)p - a->base), lo = 0, hi = a->count;

    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;

        if (a->blocks[mid].off < off) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return lo < a->count && a->blocks[lo].off == off ? lo : a->count;
}

uint32_t d3d8_arena_size(const D3d8Arena *a, const void *p) {
    uint32_t i;

    if (p == NULL || !d3d8_arena_owns(a, p)) {
        return 0;
    }
    i = arena_find(a, p);
    return i < a->count ? a->blocks[i].bytes : 0u;
}

bool d3d8_arena_free(D3d8Arena *a, const void *p) {
    uint32_t lo;

    if (p == NULL || !d3d8_arena_owns(a, p)) {
        return false;
    }
    lo = arena_find(a, p);
    if (lo == a->count) {
        return true; // (the arena's, but not a piece it gave: ignored)
    }
    a->used -= a->blocks[lo].bytes;
    memmove(&a->blocks[lo], &a->blocks[lo + 1u], (a->count - lo - 1u) * sizeof *a->blocks);
    a->count--;
    return true;
}

uint32_t d3d8_arena_largest(const D3d8Arena *a) {
    uint32_t i, best = 0;

    if (a->base == NULL) {
        return 0;
    }
    for (i = 0; i <= a->count; i++) {
        uint32_t g = gap_end(a, i) - gap_start(a, i);

        best = g > best ? g : best;
    }
    return best;
}

// ---- memory GX may still read ---------------------------------------------------------------------------

// more pieces or bytes than this kept at once: logged once, counted at each crossing
enum { RETIRE_MANY = 128, RETIRE_MANY_BYTES = 4u << 20 };

bool d3d8_retiring(const WlD3d8Device *dev) {
    return !dev->memory.retire_off;
}

static void give_back(WlD3d8Device *dev, void *p, bool gx_read) {
    dev->memory.reused |= gx_read; // (its address may be in GX's texture cache: d3d8_mem_get)
    if (!d3d8_arena_free(&dev->memory.arena, p)) {
        free(p);
    }
}

static void retired_pop(WlD3d8Device *dev, bool release) {
    D3d8Memory *m = &dev->memory;
    D3d8Retired *r = &m->retired[m->retired_head];

    if (release) {
        give_back(dev, r->p, true);
    }
    m->retired_bytes -= r->bytes;
    m->retired_head = (m->retired_head + 1u) % D3D8_RETIRE_CAP;
    m->retired_count--;
}

bool d3d8_retired_release(WlD3d8Device *dev, bool all) {
    D3d8Memory *m = &dev->memory;

    if (all && m->retired_count != 0) {
        // (the newest token passed, every older one has: GX reads its FIFO in order)
        const D3d8Retired *newest = &m->retired[(m->retired_head + m->retired_count - 1u) % D3D8_RETIRE_CAP];

        if (!d3d8_fence_wait(dev, WL_D3D8_WAIT_ROOM, newest->fence)) {
            return false; // (GX.pdf 13.6.1 p145: a wait may fail, which proves nothing: all kept)
        }
    }
    while (m->retired_count != 0 && (all || wl_gx_fence_passed(m->retired[m->retired_head].fence))) {
        retired_pop(dev, true);
    }
    return true;
}

void d3d8_mem_retire(WlD3d8Device *dev, void *p, uint32_t last_frame) {
    D3d8Memory *m = &dev->memory;
    D3d8Retired *r;
    uint32_t fence;

    if (p == NULL) {
        return;
    }
    if (m->retire_off || m->idle || (last_frame != D3D8_USED_NOW && wl_gx_frame_retired(last_frame))) {
        give_back(dev, p, true); // (GX was waited for, or has finished the frame that last drew from it)
        return;
    }
    if (m->retired_count == D3D8_RETIRE_CAP) {
        // (the ring full: the oldest waited for; after a wait that failed it is kept for good, never reused early)
        m->retire_waits++;
        if (d3d8_fence_wait(dev, WL_D3D8_WAIT_RETIRE, m->retired[m->retired_head].fence)) {
            retired_pop(dev, true);
        } else {
            if (m->retire_kept++ == 0) {
                WL_LOG_W(D3D8_TAG, "memory: GX did not get past a piece it may read (%u bytes): kept for good; logged once",
                         (unsigned)m->retired[m->retired_head].bytes);
            }
            retired_pop(dev, false);
        }
    }
    fence = wl_gx_fence();
    if (fence == 0) {
        give_back(dev, p, true); // (GX not running: nothing of its is queued)
        return;
    }
    r = &m->retired[(m->retired_head + m->retired_count) % D3D8_RETIRE_CAP];
    r->p = p;
    r->fence = fence;
    r->bytes = d3d8_arena_size(&m->arena, p);
    m->retired_count++;
    m->retired_bytes += r->bytes;
    m->retired_total++;
    m->retired_peak = m->retired_count > m->retired_peak ? m->retired_count : m->retired_peak;
    m->retired_peak_bytes = m->retired_bytes > m->retired_peak_bytes ? m->retired_bytes : m->retired_peak_bytes;
    if (m->retired_count == RETIRE_MANY ||
        (m->retired_bytes >= RETIRE_MANY_BYTES && m->retired_bytes - r->bytes < RETIRE_MANY_BYTES)) {
        m->retire_many++;
        if (!m->logged_many) {
            m->logged_many = true;
            WL_LOG_I(D3D8_TAG, "memory: %u pieces (%u KB) kept until GX is past them, at frame %u draw %u; logged once"
                     " (counted: WlD3d8MemoryStats.retired_peak)", (unsigned)m->retired_count,
                     (unsigned)(m->retired_bytes >> 10), (unsigned)dev->frame, (unsigned)dev->stats.draws);
        }
    }
}

void wl_d3d8_set_retire(WlD3d8Device *dev, bool on) {
    if (dev == NULL) {
        return;
    }
    if (!on && dev->memory.retired_count != 0) {
        (void)d3d8_sync(dev, WL_D3D8_WAIT_RETIRE);
        while (dev->memory.retired_count != 0) {
            retired_pop(dev, true);
        }
    }
    dev->memory.retire_off = !on;
}

// ---- the device's memory -----------------------------------------------------------------------------

static void *heap_get(size_t bytes) {
    return aligned_alloc(D3D8_MEM_ALIGN, (bytes + (D3D8_MEM_ALIGN - 1u)) & ~(size_t)(D3D8_MEM_ALIGN - 1u));
}

static void *piece_get(D3d8Memory *m, size_t bytes, bool high) {
    return m->arena.base != NULL ? d3d8_arena_alloc(&m->arena, (uint32_t)bytes, high) : heap_get(bytes);
}

static void *readdress(WlD3d8Device *dev, void *p, size_t bytes);

// The way before the retire: GX waited for (once) before textures are given back for room
static void *mem_get_old(WlD3d8Device *dev, size_t bytes, bool high) {
    D3d8Memory *m = &dev->memory;
    bool synced = false;
    void *p;

    for (;;) {
        p = piece_get(m, bytes, high);
        if (p != NULL) {
            break;
        }
        if (!synced) {
            (void)d3d8_sync(dev, WL_D3D8_WAIT_ROOM); // (the GPU done with the copies before they go)
            synced = true;
        }
        if (d3d8_lent_back(dev)) {
            continue; // (vbmem: the vertex caches' lent pieces before any texture, vbcache.c)
        }
        if (!d3d8_textures_evict(dev)) {
            if (d3d8_vbcache_evict(dev)) {
                continue; // (every other texture given back: the vertex buffers' arrays' region, vbcache.c)
            }
            m->failed++;
            return NULL;
        }
    }
    if (!high && m->again && !m->same_address) {
        p = readdress(dev, p, bytes);
    }
    if (synced) {
        // (a texture made next may be given a freed copy's memory: GX's texture cache and the maps' shadow must not
        // take it for the one that was there)
        wl_gx_direct_texture_invalidate();
    }
    return p;
}

// ---- a texture's copies made again ------------------------------------------------------------------------------
// Halo's font cache is written a glyph at a time between the draws of a string, so its copy is made again many times
// a frame, each into memory of its own (the old one retired). Given back once GX is past it, the old copy's piece is
// the one the next ask finds first: the copies took turns at two addresses. GX's own texture cache is invalidated at
// each (texture.c), but an emulator's knows a texture by its address and a hash of a sample of its texels (Dolphin's
// by default: 128 eight-byte words of a 32 KB texture, one every 256 bytes) and kept the copy of two glyphs before
// when the two glyphs written since missed every sample: in a10's cryo room "Re ei e" for "Reveille", ten of
// thirty copies of the cache never shown (each the same as the one two before at its samples, at its address).
// So for D3D8_OLD_COPY_FRAMES frames, longer than such a cache keeps a texture not drawn (Dolphin: 64 frames),
// a copy made again (or the first copy of such a texture after it was given back for room) is not given an address
// a copy made again had; another free piece is taken (no texture is given back for it), and when there is none the
// old address is (counted: readdress_kept). The console's GX is not concerned (its cache is invalidated); this only
// keeps an emulator's picture true.
enum { D3D8_OLD_COPY_FRAMES = 96 };

void d3d8_mem_old_copy(WlD3d8Device *dev, const void *p, uint32_t data_va) {
    D3d8Memory *m = &dev->memory;

    if (p == NULL || m->same_address) {
        return;
    }
    m->old_copies[m->old_head].p = p;
    m->old_copies[m->old_head].data_va = data_va;
    m->old_copies[m->old_head].frame = dev->frame;
    m->old_head = (m->old_head + 1u) % D3D8_OLD_COPIES;
}

bool d3d8_mem_had_copies(const WlD3d8Device *dev, uint32_t data_va) {
    const D3d8Memory *m = &dev->memory;
    unsigned i;

    for (i = 0; i < D3D8_OLD_COPIES && !m->same_address; i++) {
        if (m->old_copies[i].p != NULL && m->old_copies[i].data_va == data_va &&
            dev->frame - m->old_copies[i].frame < D3D8_OLD_COPY_FRAMES) {
            return true;
        }
    }
    return false;
}

static bool old_copy(const WlD3d8Device *dev, const void *p) {
    const D3d8Memory *m = &dev->memory;
    unsigned i;

    for (i = 0; i < D3D8_OLD_COPIES; i++) {
        if (m->old_copies[i].p == p && p != NULL && dev->frame - m->old_copies[i].frame < D3D8_OLD_COPY_FRAMES) {
            return true;
        }
    }
    return false;
}

// p (just taken for a copy made again) or, when p is an old copy's address, another free piece
static void *readdress(WlD3d8Device *dev, void *p, size_t bytes) {
    D3d8Memory *m = &dev->memory;
    void *held[D3D8_OLD_COPIES]; // (each a different old copy's address: there are no more)
    unsigned n = 0, i, first = 0;

    while (p != NULL && n < D3D8_OLD_COPIES && old_copy(dev, p)) {
        held[n++] = p;
        p = piece_get(m, bytes, false); // (free memory only: nothing given back for this)
    }
    if (n == 0) {
        return p;
    }
    if (p == NULL || old_copy(dev, p)) {
        if (p != NULL) {
            give_back(dev, p, false);
        }
        p = held[0]; // (no other piece free: the old address after all)
        first = 1;
        m->readdress_kept++;
    } else {
        m->readdressed += n;
    }
    for (i = first; i < n; i++) {
        give_back(dev, held[i], false); // (never GX's this time: taken and given back at once)
    }
    return p;
}

void wl_d3d8_set_new_address(WlD3d8Device *dev, bool on) {
    if (dev != NULL) {
        dev->memory.same_address = !on;
        memset(dev->memory.old_copies, 0, sizeof dev->memory.old_copies);
    }
}

void *d3d8_mem_get(WlD3d8Device *dev, size_t bytes, bool high) {
    D3d8Memory *m = &dev->memory;
    bool waited = false;
    void *p;

    if (bytes == 0 || bytes > 0xFFFFFFE0u) {
        return NULL;
    }
    if (m->retire_off) {
        return mem_get_old(dev, bytes, high);
    }
    if (m->retired_count != 0) {
        (void)d3d8_retired_release(dev, false); // (those GX is past)
    }
    m->behind = false;
    for (;;) {
        p = piece_get(m, bytes, high);
        if (p != NULL) {
            break;
        }
        if (d3d8_lent_back(dev)) {
            continue; // (vbmem: the vertex caches' lent pieces before any texture, retired for the wait below: vbcache.c)
        }
        if (m->retired_count != 0 && !waited) {
            // (no room: GX waited for once, everything retired given back, and the textures given back after it
            // given back at once, GX having nothing left to read)
            m->retire_waits++;
            waited = true;
            m->idle = d3d8_retired_release(dev, true);
            continue;
        }
        if (!d3d8_textures_evict_room(dev, (uint32_t)bytes) && !d3d8_textures_evict(dev)) {
            if (d3d8_vbcache_evict(dev)) {
                continue; // (every other texture given back: the vertex buffers' arrays' region, vbcache.c)
            }
            m->failed++;
            m->behind = waited && !m->idle; // (after a wait that failed, what was given back stays retired)
            break;
        }
    }
    m->idle = false;
    if (p != NULL && !high && m->again && !m->same_address) {
        p = readdress(dev, p, bytes);
    }
    if (p != NULL && !high && m->reused) {
        // (memory given back and taken again for GX: its texture cache may hold the old texels at the address)
        wl_gx_direct_texture_invalidate();
        m->reused = false;
    }
    return p;
}

void *d3d8_mem_get_free(WlD3d8Device *dev, size_t bytes, bool high) {
    D3d8Memory *m = &dev->memory;

    if (bytes == 0 || bytes > 0xFFFFFFE0u) {
        return NULL;
    }
    if (m->retired_count != 0 && !m->retire_off) {
        (void)d3d8_retired_release(dev, false); // (those GX is past)
    }
    return piece_get(m, bytes, high);
}

void d3d8_mem_put(WlD3d8Device *dev, void *p) {
    if (p != NULL) {
        give_back(dev, p, false); // (scratch, or a piece GX never had: GX's are retired)
    }
}

void *d3d8_grow(WlD3d8Device *dev, void *p, uint32_t *cap, uint32_t need, size_t size, bool keep) {
    uint32_t n;
    void *q;

    if (need <= *cap && p != NULL) {
        return p;
    }
    n = *cap < 64u ? 64u : *cap;
    while (n < need && n < 0x80000000u) {
        n *= 2u;
    }
    if (n < need || (size_t)n * size / size != n) {
        q = NULL;
    } else {
        if (!keep && p != NULL) {
            d3d8_mem_put(dev, p); // (its contents not needed: the room it held is the new one's to take)
            p = NULL;
            *cap = 0;
        }
        q = d3d8_mem_get(dev, (size_t)n * size, true);
    }
    if (q == NULL) {
        d3d8_mem_put(dev, p);
        *cap = 0;
        return NULL;
    }
    if (p != NULL) {
        memcpy(q, p, (size_t)*cap * size);
        d3d8_mem_put(dev, p);
    }
    *cap = n;
    return q;
}

// a scratch buffer larger than this is given back at each present (a frame's big draw has it again)
enum { SCRATCH_KEEP = 256u << 10 };

void d3d8_scratch_trim(WlD3d8Device *dev) {
#define TRIM(field, capf)                                                              \
    if (dev->field != NULL && (size_t)dev->capf * sizeof *dev->field > SCRATCH_KEEP) { \
        d3d8_mem_put(dev, dev->field);                                                 \
        dev->field = NULL;                                                             \
        dev->capf = 0;                                                                 \
    }
    TRIM(inputs, inputs_cap)
    TRIM(outputs, outputs_cap)
    TRIM(verts, verts_cap)
    TRIM(gx, gx_cap)
    TRIM(order, order_cap)
    TRIM(refs, refs_cap)
    TRIM(seq, seq_cap)
    TRIM(list, list_cap)
    if (!dev->in_begin) {
        TRIM(imm, imm_cap) // (immediate mode's vertices are kept until End)
    }
#undef TRIM
}

void d3d8_scratch_free(WlD3d8Device *dev) {
    d3d8_mem_put(dev, dev->imm);
    d3d8_mem_put(dev, dev->inputs);
    d3d8_mem_put(dev, dev->outputs);
    d3d8_mem_put(dev, dev->verts);
    d3d8_mem_put(dev, dev->gx);
    d3d8_mem_put(dev, dev->order);
    d3d8_mem_put(dev, dev->refs);
    d3d8_mem_put(dev, dev->seq);
    d3d8_mem_put(dev, dev->list);
    dev->imm = NULL;
    dev->inputs = NULL;
    dev->outputs = NULL;
    dev->verts = NULL;
    dev->gx = NULL;
    dev->order = dev->refs = dev->seq = dev->list = NULL;
    dev->imm_cap = dev->inputs_cap = dev->outputs_cap = dev->verts_cap = dev->gx_cap = 0;
    dev->order_cap = dev->refs_cap = dev->seq_cap = dev->list_cap = 0;
}

// ---- the back buffer's park (gx_target.h) and the census ---------------------------------------------

static WlD3d8Device *g_park_dev; // (wl_gx_target_set_allocator takes no context: the device with the arena)

static void *park_alloc(size_t bytes) {
    return g_park_dev != NULL ? d3d8_mem_get(g_park_dev, bytes, false) : NULL;
}

static void park_free(void *p) {
    if (g_park_dev != NULL && p != NULL) {
        give_back(g_park_dev, p, true); // (gx_target waited for GX before; GX sampled it as a texture)
    }
}

// the arena's figures in the runtime's memory census (mem_census.h), under the name xbox/gpu's textures use
static void census(void *user, WlMemCensusReport *out) {
    const WlD3d8Device *dev = user;
    const D3d8Arena *a = &dev->memory.arena;

    out->bytes = a->bytes;
    snprintf(out->note, sizeof out->note, "d3d8 arena: %u used, largest free %u", (unsigned)(a->used >> 10),
             (unsigned)(d3d8_arena_largest(a) >> 10));
}

WlResult d3d8_memory_init(WlD3d8Device *dev) {
    D3d8Memory *m = &dev->memory;

    if (dev->cfg.arena == NULL || dev->cfg.arena_bytes == 0) {
        return WL_OK; // (the heap's)
    }
    m->blocks = malloc(D3D8_ARENA_BLOCKS * sizeof *m->blocks);
    if (m->blocks == NULL) {
        return WL_ERR_NOMEM;
    }
    d3d8_arena_init(&m->arena, dev->cfg.arena, dev->cfg.arena_bytes, m->blocks, D3D8_ARENA_BLOCKS);
    if (m->arena.base == NULL) {
        free(m->blocks);
        m->blocks = NULL;
        return WL_ERR_ARG;
    }
    if (g_park_dev == NULL) {
        g_park_dev = dev;
        wl_gx_target_set_allocator(park_alloc, park_free);
    }
    (void)wl_mem_census_add("textures", census, dev);
    WL_LOG_I(D3D8_TAG, "memory: an arena of %u KB for the textures, the targets and the draws' scratch",
             (unsigned)(m->arena.bytes >> 10));
    return WL_OK;
}

void d3d8_memory_fini(WlD3d8Device *dev) {
    D3d8Memory *m = &dev->memory;

    // (the device going: GX was waited for, wl_d3d8_destroy; what is still retired given back, a hang or not)
    while (m->retired_count != 0) {
        retired_pop(dev, true);
    }
    if (m->blocks == NULL) {
        return;
    }
    wl_mem_census_remove("textures");
    if (g_park_dev == dev) {
        wl_gx_target_set_allocator(NULL, NULL); // (the park's blocks given back here first)
        g_park_dev = NULL;
    }
    free(m->blocks);
    memset(m, 0, sizeof *m);
}

void wl_d3d8_memory_stats(const WlD3d8Device *dev, WlD3d8MemoryStats *out) {
    const D3d8Memory *m;

    memset(out, 0, sizeof *out);
    if (dev == NULL) {
        return;
    }
    m = &dev->memory;
    out->arena_bytes = m->arena.bytes;
    out->used = m->arena.used;
    out->peak = m->arena.peak;
    out->largest_free = d3d8_arena_largest(&m->arena);
    out->pieces = m->arena.count;
    out->evicted = dev->dstats.textures_evicted;
    out->evicted_live = m->evicted_live;
    out->failed = m->failed;
    out->retired_now = m->retired_count;
    out->retired_bytes = m->retired_bytes;
    out->retired = m->retired_total;
    out->retired_peak = m->retired_peak;
    out->retired_peak_bytes = m->retired_peak_bytes;
    out->retire_waits = m->retire_waits;
    out->retire_kept = m->retire_kept;
    out->readdressed = m->readdressed;
    out->readdress_kept = m->readdress_kept;
}
