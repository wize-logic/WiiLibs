// SPDX-License-Identifier: MIT
// xbox/d3d8/device: vertex buffers converted once into GX's arrays. A draw nothing of whose vertices the processor
// makes (program.c d3d8_program_cached: the position GX's transform unit's from v0, the colours and fog the same at
// every vertex, the coordinates GX's texgen's from registers as fetched) has GX read v0 and those registers from
// arrays in memory at the draw's 16-bit indices (gx_direct.h, indexed attributes): its vertices are not fetched,
// converted or sent each frame, only its indices. The arrays are the registers as the fetch makes them (vertex.c
// d3d8_fetch_draw), as words in the processor's order (wl_gx_direct_array_words): what the FIFO would have been sent,
// to the bit.
//
// An entry is kept by the draw's vertex count and each register's element (the address of its first vertex, the
// stream's stride, the type): a draw of the same vertices of the same buffer finds it. Its streams' bytes are under
// the runtime's write watch (WlD3d8Memory.watch, as the textures are: texture.c), and a Lock of them (wl_d3d8_invalidate)
// marks it: either at its next draw has its arrays given up and the draw made as before. An entry is first only seen
// (the watch armed, no memory): its arrays are made at its next draw if its bytes did not change in between, so a
// buffer written every frame (a particle system's) costs a watch and no copy; one found changed three times is left
// alone for VBC_RETRY_FRAMES. Without a watch (the guest not paged: the host without a frame limit, tests without
// one) nothing is kept.
//
// Memory: a region of the budget's size (wl_d3d8_set_vbcache, KB), the arrays a heap inside it (wl/platform/mem_heap.h),
// the least recently drawn given up for room: the runtime's vertex arena (WlD3d8Config.vertex_arena, MEM1's 1 MB that
// xbox/gpu's model draws from when it draws, which the textures' arena was made smaller for), else a piece of the
// device's arena taken from its top at the first array when one is free. The textures' arena has no room to spare:
// Halo's a10 fills 15 of its 17 MB, and a 1.5 MB piece kept among the textures had them made 12 times as often;
// sharing its free memory piece by piece instead had every texture that wanted room take the arrays first (4.7k
// arrays made for 49k draws), and a piece at its top was seldom free (918 draws of 49k).
// An array given up is freed into the heap once GX has finished the last frame that drew from it
// (wl_gx_frame_retired: "All the indexed data ... must remain available until the GP has read it", RVL SDK GX.pdf
// 13.6 p145); a new one is written back from the processor's data cache (wl_gpu_buffer_commit_nosync, GX.pdf E.3.2
// p184) and GX's vertex cache invalidated (wl_gx_direct_arrays_changed: its lines are tagged by address). When the
// arena has no room for a texture with every other texture given back (memory.c), the piece itself is given back
// (d3d8_vbcache_evict: retired) and taken again after VBC_RETRY_FRAMES.
// The switch "d3d8vbcacheold" (WL_XB_D3D8VBCACHEOLD=1) keeps the way before; "d3d8vbcachekb" (WL_XB_D3D8VBCACHEKB)
// sets the budget.
//
// vbmem: Halo's d20 and c40 draw more arrays a frame than the 1 MB budget holds (c40 ~1.15 MB, d20 ~1.4 MB
// with approxenv's derived words), and the least recently drawn was found by a scan of every entry at each ask that
// found no room (1.5% of a d20 frame on the Wii). The entries are now in lists, the most recently drawn first (every
// live entry's, and the arrays' of each kind: d3d8_vbcache_find's own order), so the least recently drawn of each is
// its list's last; a frame that found no room for an array with nothing it could give up looks for no larger one of
// its kind again (what can be given up only shrinks as the frame draws). Room beyond the vertex arena (MEM1's, which
// has none to spare) is lent by the device's arena when its textures leave enough free (d20 ~4.9 MB of 17, c40 ~4.2;
// a10 fills it): one piece of D3D8_VBC_LEND_KB taken at a frame short of room when the arena's largest free piece
// holds it and D3D8_LEND_MARGIN_KB more, the arrays a second heap inside it, and given back before any texture is
// (memory.c d3d8_lent_back: its arrays given up, the piece retired until GX is past their last frame), taken again
// only after D3D8_LEND_RETRY_FRAMES (doubled at each give back). "d3d8vbmemold" (WL_XB_D3D8VBMEMOLD=1): the budget
// alone and the scans, as before.
//
// vbroom: Halo draws a buffer in passes of other programs (another register's coordinates, other derived
// words), each pass an entry of its own that kept v0 and the coordinates again: of the register words made, 50-65% were
// a copy of words another entry held (d20 642 of 1121 KB, c40 637 of 981, a30 ~1.1 of 2.1 MB), and the arrays found no
// room (d20 49k draws, a30 27k) for words most of which were there. A rigid entry's register words are now columns
// (v0's x, y, z; a coordinate register's x, y), each GX's array of its own (GX reads every attribute from its own base
// and stride: GX_SetArray), kept once by its element (the first vertex's address, the stride, the type, the vertex
// count) and shared by every entry whose fetch made the same words: a column is taken only when the words the draw
// fetched (after its watch was armed) are its words to the bit, else made anew; the derived normal (the fetched
// register's x, y, z, approxenv's lit walls and spheremap's reflections of one buffer both) a column too, the other
// derived words the entry's own block. A column is freed once no entry reads it and GX is past the last frame that
// drew from it. A narrower GX format for the arrays (s16, u8 with a shift) would give back the same floats for none of
// Halo's columns (NORMSHORT2 is s / 32767, the floats have no common exponent), so the words stay F32.
// Where a frame still wants more than the room (a30's fights), the arrays kept are those that spare the most work for
// their bytes (value_of: vertices times draws a frame times the work a vertex spared, the derived words' 3.5 times the
// registers'), not those drawn first: arrays drawn in this frame or the last are given up for an ask of more than twice
// their value (and not made again for VBC_VALUE_WAIT frames), and arrays with derived words no longer wait for the
// others (approxenv's starvation; with columns they spare the most a byte). The arrays' lent piece is
// D3D8_VBC_LEND_ROOM_KB (d20 and c40 hold theirs in MEM1's 1 MB now, 2 MB of the textures' arena left to them).
// "d3d8vbroomold" (WL_XB_D3D8VBROOMOLD=1): every entry's words its own block, the room as before.
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/gx_direct.h"
#include "wl/platform/gx_shadow.h"
#include "wl/platform/mem_heap.h"
#include "wl/platform/platform.h"
#include "xbox/d3d8/device/d3d8_internal.h"

enum {
    VBC_ENTRIES = 512,
    VBC_BUCKETS = 256,
    VBC_REGS = 12, // v0, a register for each coordinate, those the derived words read (approxenv)
    VBC_NONE = 0xFFFFu,
    VBC_STALE_MAX = 3,      // found changed this many times: left alone for a while
    VBC_RETRY_FRAMES = 120,
    VBC_SKA_REFUSALS = 4,   // (skinarrays2) a skinned buffer's makes refused in a row: left alone for a while
    VBC_PENDING = 256,      // arrays given up that GX may still read (d3d8vbroomold: the ring's size)
    VBC_PENDING_MAX = 512,  // (vbroom) ... the ring's size with columns: more pieces given up, each its own
    // (vbmem) the lists: every live entry's, the arrays' without derived words (or a sphere map's), with them
    VBC_LIST_ALL = 0,
    VBC_LIST_PLAIN,
    VBC_LIST_DERIVED,
    VBC_LISTS,
    VBC_LEND_LOOK = 30, // frames before the arena is looked at again for a piece it had no room for
    VBC_COLS = 1024,      // (vbroom) the columns kept (none free: an entry's words its own block, as before)
    VBC_COL_BUCKETS = 256,
    VBC_SLOTS = VBC_REGS + 1, // (vbroom) an entry's columns: one a key element's register, and the derived normal
    VBC_VALUE_SCANS = 8,      // (vbroom) scans for arrays of less value a frame
    VBC_VALUE_DROPS = 8,      // (vbroom) ... and arrays given up an ask
    VBC_VALUE_WAIT = 60,      // (vbroom) frames arrays given up for more value are not made again
};

// (vbroom) a register's words of m vertices from one element, an array of GX's of its own (comps words a vertex)
typedef struct VbcCol {
    uint32_t va;       // the key: the element's first vertex ...
    uint16_t m;        // ... the vertex count (below 65536)
    uint16_t stride;   // ... the stream's stride
    uint8_t type;      // ... the element's type
    uint8_t comps;     // ... 3 (v0's x, y, z) or 2 (a coordinate register's x, y)
    uint32_t *words;   // (NULL: the slot free)
    uint32_t gx_frame; // wl_gx_frame_index at the last draw that read it
    uint16_t refs;     // the entries that read it
    uint16_t next;     // its bucket's next (hashed)
    bool hashed;       // found by its key (false: newer words of its key made, kept for the entries that read it)
} VbcCol;

typedef struct VbcKey {
    uint32_t m;
    uint32_t regs;
    struct {
        uint32_t va;     // the element's first vertex
        uint16_t stride;
        uint8_t type, reg;
    } el[VBC_REGS];      // in the registers' order
    D3d8Derived derived; // approxenv: the words made from the vertices too (all 0: none)
    uint32_t skin;       // skinarrays: a palette draw's entry, its program's serial (0: a rigid draw's)
} VbcKey;

typedef struct VbcEntry {
    VbcKey key;
    uint32_t span_va[VBC_REGS], span_bytes[VBC_REGS], stamp[VBC_REGS]; // each stream's bytes under the watch
    D3d8WatchKept kept; // watchask: its "not written" kept (d3d8_watch_kept; gen 0: none)
    uint8_t spans;
    bool live;        // the slot holds an entry
    bool dirty;       // a Lock of its bytes since it was looked at
    uint8_t stale;    // times found changed
    uint16_t next;    // its bucket's next
    uint32_t hash;
    uint32_t *words;  // the arrays (NULL: only seen)
    uint32_t bytes, count;
    uint8_t at[D3D8_REGS];
    uint8_t at_tex[D3D8_STAGES], at_normal, at_color[2]; // approxenv: the derived words' places (0: none)
    uint32_t used;      // the cache's tick at its last draw (the least recently drawn given back first)
    uint32_t used_draw; // WlD3d8Device.draw at its last draw (a draw's own arrays never given back)
    uint32_t used_frame; // WlD3d8Device.frame at its last draw (a frame's arrays not given up for another's room)
    uint32_t gx_frame;  // wl_gx_frame_index at its last draw (retired until GX is past it)
    uint32_t retry;     // (stale) the frame it is looked at again
    uint16_t lprev[2], lnext[2]; // (vbmem) its place in VBC_LIST_ALL [0] and, with arrays, in its kind's list [1]
    uint32_t seen_frame;       // (vbmem) WlD3d8Device.frame at its last look (a frame's entries not given up for another)
    uint8_t refusals;          // (skinarrays2) its skinned makes refused in a row
    // (vbroom) its registers' words as columns (cols: col[i] key.el[i]'s, VBC_NONE none: a register the derived words
    // alone read; col[VBC_REGS] the derived normal's); words then its other derived words' block (own) or v0's column
    bool cols, own;
    uint8_t has; // D3D8_VBC_HAS_*: the derived words it holds
    uint16_t col[VBC_SLOTS];
    uint16_t dr_cur, dr_prev; // (vbroom) its looks (draws) in the frame dr_frame and in the frame before it
    uint32_t dr_frame;
    uint32_t value_wait;      // (vbroom) given up for more value: the frame its arrays may be made again
    uint32_t made_frame;      // (vbroom) the frame its arrays were made (not given up for value in it)
} VbcEntry;

struct D3d8VbCache {
    VbcEntry e[VBC_ENTRIES];
    uint16_t bucket[VBC_BUCKETS];
    uint32_t tick, budget;
    void *region;           // the vertex arena, or the arena's piece (NULL: none had yet, or given back)
    bool region_arena;      // ... the arena's
    uint32_t region_frame;  // wl_gx_frame_index at the last draw from it
    uint32_t region_retry;  // (none) the device's frame it is asked for again
    WlHeap heap;
    struct {
        void *p;
        uint32_t gx_frame;
    } pending[VBC_PENDING_MAX]; // a ring, oldest first (pending_cap of it)
    uint32_t pending_head, pending_count, pending_cap;
    // approxenv: the device's frame at which arrays without derived words last found no room (starved: one did)
    uint32_t starved_frame;
    bool starved;
    // vbmem: the lists' first (the most recently drawn) and last; the live entries; the frame an array of each kind
    // (0 plain, 1 derived_low) of full_need bytes found no room with nothing to give up; the arena's piece lent (NULL:
    // none), the last GX frame that drew from it, the device's frame it is asked for again and the wait after a give back
    uint16_t head[VBC_LISTS], tail[VBC_LISTS];
    uint32_t live_n;
    uint32_t full_frame[2], full_need[2];
    void *lend;
    uint32_t lend_bytes, lend_frame, lend_retry, lend_wait;
    WlHeap lend_heap;
    // vbroom: the columns, their buckets, and where a free slot was last found
    VbcCol col[VBC_COLS];
    uint16_t col_bucket[VBC_COL_BUCKETS];
    uint32_t col_free, col_live_bytes;
    // vbroom: the bytes the make asking for room takes in all (0: the ask's), the frame's scans for arrays of less
    // value, and the value of the ask that found no room at full_frame (with nothing of less value to give up)
    uint32_t ask_bytes, vscan_frame, vscans;
    uint64_t full_value[2];
};

static bool g_vbmem_old; // (the switch d3d8vbmemold: wl_d3d8_set_vbmem_old)

void wl_d3d8_set_vbmem_old(bool on) {
    if (on && !g_vbmem_old) {
        WL_LOG_I(D3D8_TAG, "vertex caches: their budgets alone, the least recently drawn found by a scan (d3d8vbmemold)");
    }
    g_vbmem_old = on;
}

bool d3d8_vbmem_old(void) {
    return g_vbmem_old;
}

// glue4: two keys of one hash compared in place, a word at a time (no call of memcmp, twice a draw), and
// the derived words not compared where neither key has any: entry_look copies them into a key only when their serial is
// not 0 (else all 0, as the memset left them), so two keys of serial 0 hold the same derived words. The same answer as
// the memcmp of the same bytes. The switch d3d8glue4old (wl_d3d8_set_glue4_old): by memcmp, as before.
static bool g_glue4_old;

void wl_d3d8_set_glue4_old(bool on) {
    g_glue4_old = on;
}

_Static_assert(offsetof(VbcKey, el) % 4u == 0 && sizeof(((VbcKey *)0)->el[0]) % 4u == 0 &&
                   offsetof(VbcKey, derived) % 4u == 0 && sizeof(VbcKey) % 4u == 0 &&
                   offsetof(VbcKey, skin) + sizeof(uint32_t) == sizeof(VbcKey),
               "a key compared as words");

static inline uint32_t words_xor(const void *a, const void *b, size_t bytes) {
    const uint8_t *p = (const uint8_t *)a, *q = (const uint8_t *)b;
    uint32_t diff = 0;

    for (size_t i = 0; i < bytes; i += 4u) {
        uint32_t x, y;

        memcpy(&x, p + i, sizeof x);
        memcpy(&y, q + i, sizeof y);
        diff |= x ^ y;
    }
    return diff;
}

// (entry_look's one-pass compare: the head and the n elements, then the derived words and the skin)
static inline bool key_same_n(const VbcKey *a, const VbcKey *b, uint32_t n) {
    if (g_glue4_old) {
        return memcmp(a, b, offsetof(VbcKey, el) + n * sizeof a->el[0]) == 0 &&
               memcmp(&a->derived, &b->derived, sizeof *a - offsetof(VbcKey, derived)) == 0;
    }
    if (words_xor(a, b, offsetof(VbcKey, el) + n * sizeof a->el[0]) != 0 || a->skin != b->skin) {
        return false;
    }
    return (a->derived.serial | b->derived.serial) == 0 ||
           words_xor(&a->derived, &b->derived, sizeof a->derived) == 0;
}

static bool g_vbroom_old; // (the switch d3d8vbroomold: wl_d3d8_set_vbroom_old)

void wl_d3d8_set_vbroom_old(bool on) {
    if (on && !g_vbroom_old) {
        WL_LOG_I(D3D8_TAG, "vertex buffers' arrays: every entry's words its own (d3d8vbroomold)");
    }
    g_vbroom_old = on;
}

bool d3d8_vbroom_old(void) {
    return g_vbroom_old;
}

bool d3d8_lend_ok(WlD3d8Device *dev, uint32_t bytes) {
    const uint32_t made = dev->dstats.textures_made - dev->dstats.textures_remade; // (a font cache's copies: no more room)

    if (g_vbmem_old || dev->memory.arena.base == NULL) {
        return false;
    }
    if (made != dev->lend_tex_made) {
        dev->lend_tex_made = made; // (looked at every VBC_LEND_LOOK frames or so: close enough)
        dev->lend_tex_frame = dev->frame;
        return false;
    }
    return dev->frame - dev->lend_tex_frame >= D3D8_LEND_SETTLE_FRAMES &&
           d3d8_arena_largest(&dev->memory.arena) >= bytes + ((uint32_t)D3D8_LEND_MARGIN_KB << 10);
}

bool d3d8_lent_back(WlD3d8Device *dev) {
    return d3d8_fetchcache_lend_back(dev) || d3d8_vbcache_lend_back(dev); // (the inputs' freed at once: first)
}

void wl_d3d8_set_vbcache(WlD3d8Device *dev, uint32_t kb) {
    if (dev == NULL) {
        return;
    }
    if (kb != dev->vbc_kb) {
        WL_LOG_I(D3D8_TAG, kb != 0 ? "vertex buffers kept as GX's arrays: %u KB" : "vertex buffers not kept (d3d8vbcacheold)",
                 (unsigned)kb);
    }
    d3d8_vbcache_free(dev); // (the arrays GX may read retired)
    dev->vbc_kb = kb;
}

bool d3d8_vbcache_on(const WlD3d8Device *dev) {
    return dev->vbc_kb != 0 && dev->cfg.mem.watch != NULL && dev->cfg.mem.written != NULL;
}

static D3d8VbCache *cache_get(WlD3d8Device *dev) {
    if (dev->vbc == NULL) {
        D3d8VbCache *c = calloc(1, sizeof *c);

        if (c == NULL) {
            dev->vbc_kb = 0;
            return NULL;
        }
        memset(c->bucket, 0xFF, sizeof c->bucket);
        memset(c->head, 0xFF, sizeof c->head);
        memset(c->tail, 0xFF, sizeof c->tail);
        c->budget = dev->vbc_kb << 10;
        c->region_retry = dev->frame;
        c->full_frame[0] = c->full_frame[1] = dev->frame - 1u;
        c->lend_retry = dev->frame;
        c->lend_wait = D3D8_LEND_RETRY_FRAMES;
        c->pending_cap = g_vbroom_old ? (uint32_t)VBC_PENDING : (uint32_t)VBC_PENDING_MAX;
        memset(c->col_bucket, 0xFF, sizeof c->col_bucket);
        dev->vbc = c;
    }
    return dev->vbc;
}

static inline bool in_lend(const D3d8VbCache *c, const void *p) {
    return c->lend != NULL && (const uint8_t *)p >= (const uint8_t *)c->lend &&
           (const uint8_t *)p < (const uint8_t *)c->lend + c->lend_bytes;
}

// an array's room: the region's heap, else the lent piece's
static uint32_t *heaps_alloc(D3d8VbCache *c, uint32_t need) {
    uint32_t *w = wl_heap_alloc(&c->heap, need, 32, "vbcache", 0, 0);

    return w != NULL || c->lend == NULL ? w : wl_heap_alloc(&c->lend_heap, need, 32, "vbcache", 0, 0);
}

static void heaps_free(D3d8VbCache *c, void *p) {
    (void)wl_heap_free(in_lend(c, p) ? &c->lend_heap : &c->heap, p);
}

// the arrays given up that GX has finished with freed into the heap (all: GX waited for)
static void pending_release(D3d8VbCache *c, bool all) {
    while (c->pending_count != 0 && (all || wl_gx_frame_retired(c->pending[c->pending_head].gx_frame))) {
        heaps_free(c, c->pending[c->pending_head].p);
        c->pending_head = (c->pending_head + 1u) % c->pending_cap;
        c->pending_count--;
    }
}

// the region had from the arena
static bool region_get(WlD3d8Device *dev, D3d8VbCache *c) {
    if (c->region != NULL) {
        return true;
    }
    if ((int32_t)(dev->frame - c->region_retry) < 0) {
        return false;
    }
    if (dev->cfg.vertex_arena != NULL && dev->cfg.vertex_arena_bytes >= 4096u) {
        c->region = dev->cfg.vertex_arena;
        c->budget = c->budget < dev->cfg.vertex_arena_bytes ? c->budget : dev->cfg.vertex_arena_bytes;
        c->region_arena = false;
    } else {
        // (from the arena's top, above the textures, which are had from its bottom; free memory alone)
        c->region = d3d8_mem_get_free(dev, c->budget, true);
        c->region_arena = true;
    }
    if (c->region == NULL) {
        c->region_retry = dev->frame + VBC_RETRY_FRAMES;
        dev->dstats.vbc_nomem++;
        return false;
    }
    wl_heap_init(&c->heap, c->region, c->budget, "d3d8 vertex arrays");
    c->region_frame = wl_gx_frame_index();
    return true;
}

static uint32_t key_hash(const VbcKey *k) {
    uint32_t h = 2166136261u, i;

    h = (h ^ k->m) * 16777619u;
    h = (h ^ k->regs) * 16777619u;
    h = (h ^ k->derived.serial ^ (uint32_t)k->derived.stages << 8 ^ (uint32_t)k->derived.colors << 12 ^
         k->derived.ckey[0]) * 16777619u; // (sphere2: the constants' key, 0 for none)
    h = (h ^ k->skin) * 16777619u;
    for (i = 0; i < VBC_REGS; i++) {
        h = (h ^ k->el[i].va) * 16777619u;
        h = (h ^ ((uint32_t)k->el[i].stride << 8 | k->el[i].type)) * 16777619u;
    }
    return h;
}

// (drawoh3) key_hash of a key whose elements from n on are 0, as entry_look makes it: the same hash, each element
// left 0 two of FNV's steps of a 0 word (the hash times the prime twice)
static uint32_t key_hash_n(const VbcKey *k, uint32_t n) {
    uint32_t h = 2166136261u, i;

    h = (h ^ k->m) * 16777619u;
    h = (h ^ k->regs) * 16777619u;
    h = (h ^ k->derived.serial ^ (uint32_t)k->derived.stages << 8 ^ (uint32_t)k->derived.colors << 12 ^
         k->derived.ckey[0]) * 16777619u; // (sphere2: the constants' key, 0 for none)
    h = (h ^ k->skin) * 16777619u;
    for (i = 0; i < n; i++) {
        h = (h ^ k->el[i].va) * 16777619u;
        h = (h ^ ((uint32_t)k->el[i].stride << 8 | k->el[i].type)) * 16777619u;
    }
    for (; i < VBC_REGS; i++) {
        h *= 16777619u * 16777619u;
    }
    return h;
}

static inline bool derived_low(const D3d8Derived *d);

// ---- vbmem: the entries' lists, the most recently drawn first ----
static inline unsigned arrays_list(const VbcEntry *e) {
    return derived_low(&e->key.derived) ? VBC_LIST_DERIVED : VBC_LIST_PLAIN;
}

static void list_unlink(D3d8VbCache *c, VbcEntry *e, unsigned list) {
    const unsigned k = list != VBC_LIST_ALL;
    const uint16_t p = e->lprev[k], n = e->lnext[k];

    if (p != VBC_NONE) {
        c->e[p].lnext[k] = n;
    } else {
        c->head[list] = n;
    }
    if (n != VBC_NONE) {
        c->e[n].lprev[k] = p;
    } else {
        c->tail[list] = p;
    }
}

static void list_push(D3d8VbCache *c, VbcEntry *e, unsigned list) {
    const unsigned k = list != VBC_LIST_ALL;
    const uint16_t self = (uint16_t)(e - c->e), h = c->head[list];

    e->lprev[k] = VBC_NONE;
    e->lnext[k] = h;
    if (h != VBC_NONE) {
        c->e[h].lprev[k] = self;
    } else {
        c->tail[list] = self;
    }
    c->head[list] = self;
}

// the entry looked at by a draw: the most recently drawn of its lists
static void draws_count(const WlD3d8Device *dev, VbcEntry *e);

static void touch(const WlD3d8Device *dev, D3d8VbCache *c, VbcEntry *e) {
    draws_count(dev, e);
    e->used = ++c->tick;
    e->seen_frame = dev->frame;
    list_unlink(c, e, VBC_LIST_ALL);
    list_push(c, e, VBC_LIST_ALL);
    if (e->words != NULL) {
        list_unlink(c, e, arrays_list(e));
        list_push(c, e, arrays_list(e));
    }
}

// the least recently drawn of a list not this draw's (with arrays: none this frame or the one before drew from unless
// recent): its last such; an entry with arrays is drawn from at each look (its used_frame in the list's order too)
static VbcEntry *list_least(const WlD3d8Device *dev, D3d8VbCache *c, unsigned list, bool recent) {
    const unsigned k = list != VBC_LIST_ALL;
    uint16_t at;

    for (at = c->tail[list]; at != VBC_NONE; at = c->e[at].lprev[k]) {
        VbcEntry *e = &c->e[at];

        if (e->used_draw != dev->draw) {
            return list == VBC_LIST_ALL || recent || dev->frame - e->used_frame >= 2u ? e : NULL;
        }
    }
    return NULL;
}

// memory given up that GX may read until it is past gx_frame: freed then
static void pending_push(WlD3d8Device *dev, D3d8VbCache *c, void *p, uint32_t gx_frame) {
    if (c->pending_count == c->pending_cap) {
        // (the ring full: GX waited for, every array given up freed)
        (void)d3d8_sync(dev, WL_D3D8_WAIT_VBCACHE);
        pending_release(c, true);
    }
    c->pending[(c->pending_head + c->pending_count) % c->pending_cap].p = p;
    c->pending[(c->pending_head + c->pending_count) % c->pending_cap].gx_frame = gx_frame;
    c->pending_count++;
}

// ---- vbroom: the columns ----
static uint32_t col_hash(uint32_t va, uint32_t m, uint32_t stride, uint32_t type, uint32_t comps) {
    uint32_t h = 2166136261u;

    h = (h ^ va) * 16777619u;
    h = (h ^ (m << 8 | comps)) * 16777619u;
    h = (h ^ (stride << 8 | type)) * 16777619u;
    return h ^ h >> 15;
}

static inline uint32_t col_bytes(const VbcCol *k) {
    return ((uint32_t)k->m * k->comps * (uint32_t)sizeof(uint32_t) + 31u) & ~31u;
}

static void col_unhash(D3d8VbCache *c, uint16_t at) {
    VbcCol *k = &c->col[at];
    uint16_t *link = &c->col_bucket[col_hash(k->va, k->m, k->stride, k->type, k->comps) % VBC_COL_BUCKETS];

    while (*link != VBC_NONE && *link != at) {
        link = &c->col[*link].next;
    }
    if (*link == at) {
        *link = k->next;
    }
    k->hashed = false;
}

// the column of the element found by its key (VBC_NONE: none)
static uint16_t col_find(const D3d8VbCache *c, uint32_t va, uint32_t m, uint32_t stride, uint32_t type,
                         uint32_t comps) {
    uint16_t at;

    for (at = c->col_bucket[col_hash(va, m, stride, type, comps) % VBC_COL_BUCKETS]; at != VBC_NONE;
         at = c->col[at].next) {
        const VbcCol *k = &c->col[at];

        if (k->va == va && k->m == m && k->stride == stride && k->type == type && k->comps == comps) {
            return at;
        }
    }
    return VBC_NONE;
}

// a free slot for a column's words (VBC_NONE: none), taken by one entry, not yet found by its key
static uint16_t col_take(D3d8VbCache *c, uint32_t *words, const VbcKey *key, uint32_t el, uint32_t comps) {
    uint32_t i;

    for (i = 0; i < VBC_COLS; i++) {
        const uint32_t at = (c->col_free + i) % VBC_COLS;
        VbcCol *k = &c->col[at];

        if (k->words == NULL) {
            k->va = key->el[el].va;
            k->m = (uint16_t)key->m;
            k->stride = key->el[el].stride;
            k->type = key->el[el].type;
            k->comps = (uint8_t)comps;
            k->words = words;
            k->gx_frame = 0;
            k->refs = 1;
            k->next = VBC_NONE;
            k->hashed = false;
            c->col_free = (at + 1u) % VBC_COLS;
            return (uint16_t)at;
        }
    }
    return VBC_NONE;
}

static void col_hash_in(D3d8VbCache *c, uint16_t at) {
    VbcCol *k = &c->col[at];
    uint16_t *b = &c->col_bucket[col_hash(k->va, k->m, k->stride, k->type, k->comps) % VBC_COL_BUCKETS];

    k->next = *b;
    *b = at;
    k->hashed = true;
}

// an entry's reference to a column given up: its words freed once no entry reads them and GX is past them
static void col_unref(WlD3d8Device *dev, D3d8VbCache *c, uint16_t at) {
    VbcCol *k = &c->col[at];

    if (k->refs != 0 && --k->refs == 0) {
        if (k->hashed) {
            col_unhash(c, at);
        }
        pending_push(dev, c, k->words, k->gx_frame);
        k->words = NULL;
        c->col_live_bytes -= col_bytes(k);
        dev->dstats.vbr_col_kb = c->col_live_bytes >> 10;
    }
}

// the entry's arrays given up (freed once GX is past the last frame that drew from them), the entry kept (only seen)
static void arrays_drop(WlD3d8Device *dev, D3d8VbCache *c, VbcEntry *e) {
    if (e->words != NULL) {
        list_unlink(c, e, arrays_list(e));
        if (!e->cols || e->own) {
            pending_push(dev, c, e->words, e->gx_frame);
        }
        if (e->cols) {
            uint32_t i;

            for (i = 0; i < VBC_SLOTS; i++) {
                if (e->col[i] != VBC_NONE) {
                    col_unref(dev, c, e->col[i]);
                    e->col[i] = VBC_NONE;
                }
            }
            e->cols = e->own = false;
        }
        e->words = NULL;
        e->bytes = 0;
        dev->dstats.vbc_dropped++;
    }
}

// whether the entry's arrays are in the lent piece (vbroom: its block or one of its columns)
static bool entry_in_lend(const D3d8VbCache *c, const VbcEntry *e) {
    uint32_t i;

    if (c->lend == NULL || e->words == NULL) {
        return false;
    }
    if (!e->cols || e->own) {
        if (in_lend(c, e->words)) {
            return true;
        }
    }
    for (i = 0; e->cols && i < VBC_SLOTS; i++) {
        if (e->col[i] != VBC_NONE && in_lend(c, c->col[e->col[i]].words)) {
            return true;
        }
    }
    return false;
}

static void entry_drop(WlD3d8Device *dev, D3d8VbCache *c, VbcEntry *e) {
    uint16_t *link = &c->bucket[e->hash % VBC_BUCKETS], self = (uint16_t)(e - c->e);

    arrays_drop(dev, c, e);
    while (*link != VBC_NONE && *link != self) {
        link = &c->e[*link].next;
    }
    if (*link == self) {
        *link = e->next;
    }
    list_unlink(c, e, VBC_LIST_ALL);
    c->live_n--;
    e->live = false;
}

// the least recently drawn entry not this draw's (with arrays: those alone, and none this frame or the one before drew
// from: frames that draw more than the budget holds draw the rest as before rather than make arrays at each draw, each
// for another's room, the least recently drawn being the next frame's first; with a 256 KB budget Halo's a10 and d40
// made 23k arrays (159 MB) for 49k draws, 9k (34 MB) sparing this frame's alone), NULL: none
// approxenv: arrays with derived words take only the room the others leave; spheremap: not those of a reflection GX
// makes from the normal (D3d8Derived.spheremap), which spare the processor the most a vertex: as the others
static inline bool derived_low(const D3d8Derived *d) {
    return d->serial != 0 && d->spheremap == 0;
}

// (approxenv, derived: of the entries with derived words alone; recent: arrays this frame or the one before drew too)
static VbcEntry *least_used(WlD3d8Device *dev, D3d8VbCache *c, bool arrays, bool derived, bool recent) {
    VbcEntry *v = NULL;
    uint32_t i;

    if (!g_vbmem_old) {
        // (vbmem: the lists' last, the same entry the scan finds)
        VbcEntry *d, *p;

        if (!arrays) {
            return list_least(dev, c, VBC_LIST_ALL, true);
        }
        d = list_least(dev, c, VBC_LIST_DERIVED, recent);
        if (derived) {
            return d;
        }
        p = list_least(dev, c, VBC_LIST_PLAIN, recent);
        return p == NULL || (d != NULL && d->used < p->used) ? d : p;
    }
    for (i = 0; i < VBC_ENTRIES; i++) {
        VbcEntry *e = &c->e[i];

        if (e->live && e->used_draw != dev->draw &&
            (!arrays || (e->words != NULL && (recent || dev->frame - e->used_frame >= 2u))) &&
            (!derived || derived_low(&e->key.derived)) && (v == NULL || e->used < v->used)) {
            v = e;
        }
    }
    return v;
}

// the least recently drawn arrays given up for room in the heap: false when none is. approxenv: arrays with derived
// words (D3d8Derived: more bytes a vertex) take only the room the others leave: for them only another's with derived
// words is given up, and for the others those first
static bool lru_drop(WlD3d8Device *dev, D3d8VbCache *c, bool derived) {
    VbcEntry *e = !g_vbroom_old ? least_used(dev, c, true, false, false) // (vbroom: of either kind, the least recent)
                                : least_used(dev, c, true, true, false);

    e = e == NULL && !derived && g_vbroom_old ? least_used(dev, c, true, false, false) : e;

    if (e == NULL) {
        return false;
    }
    arrays_drop(dev, c, e);
    dev->dstats.vbc_evicted++;
    return true;
}

// every array given up and the region given back to the arena (retired: GX may still read it)
static void region_drop(WlD3d8Device *dev, D3d8VbCache *c) {
    uint32_t i;

    for (i = 0; i < VBC_ENTRIES; i++) {
        arrays_drop(dev, c, &c->e[i]);
    }
    c->pending_head = c->pending_count = 0;
    if (c->lend != NULL) {
        d3d8_mem_retire(dev, c->lend, c->lend_frame); // (vbmem: the lent piece, GX may still read it)
        c->lend = NULL;
        dev->dstats.vbc_lent_kb = 0;
    }
    if (c->region != NULL && c->region_arena) {
        d3d8_mem_retire(dev, c->region, c->region_frame);
    } else if (c->region != NULL && !wl_gx_frame_retired(c->region_frame)) {
        (void)d3d8_sync(dev, WL_D3D8_WAIT_VBCACHE); // (the vertex arena written again from its start: GX past every array first)
    }
    c->region = NULL;
}

bool d3d8_vbcache_evict(WlD3d8Device *dev) {
    D3d8VbCache *c = dev->vbc;
    uint32_t i;

    if (c == NULL || c->region == NULL || !c->region_arena) {
        return false;
    }
    for (i = 0; i < VBC_ENTRIES; i++) {
        if (c->e[i].live && c->e[i].words != NULL && c->e[i].used_draw == dev->draw) {
            return false; // (the draw being made reads from it)
        }
    }
    region_drop(dev, c);
    c->region_retry = dev->frame + VBC_RETRY_FRAMES;
    dev->dstats.vbc_region_given++;
    return true;
}

void d3d8_vbcache_free(WlD3d8Device *dev) {
    d3d8_dlist_free(dev); // (dlist: the draws' display lists, the arrays' draws)
    if (dev->vbc == NULL) {
        return;
    }
    region_drop(dev, dev->vbc);
    free(dev->vbc);
    dev->vbc = NULL;
}

void d3d8_vbcache_invalidate(WlD3d8Device *dev, uint32_t va, uint32_t bytes) {
    uint32_t i, s;

    d3d8_dlist_invalidate(dev, va, bytes); // (dlist: a Lock of a draw's indices)
    if (dev->vbc == NULL || bytes == 0) {
        return;
    }
    for (i = 0; i < VBC_ENTRIES; i++) {
        VbcEntry *e = &dev->vbc->e[i];

        for (s = 0; e->live && s < e->spans; s++) {
            if (va - e->span_va[s] < e->span_bytes[s] || e->span_va[s] - va < bytes) {
                e->dirty = true;
            }
        }
    }
}

// the watch armed over the entry's bytes: false when part of them cannot be watched
static bool watch_arm(WlD3d8Device *dev, VbcEntry *e) {
    const WlD3d8Memory *m = &dev->cfg.mem;
    uint32_t s;

    e->dirty = false;
    e->kept.gen = 0;
    for (s = 0; s < e->spans; s++) {
        e->stamp[s] = m->watch(m->ctx, e->span_va[s], e->span_bytes[s]);
        if (e->stamp[s] == 0) {
            return false;
        }
    }
    return true;
}

static bool written(WlD3d8Device *dev, VbcEntry *e) {
    // (watchask: not asked again while its "not written" is kept)
    return e->dirty || d3d8_watch_spans(dev, e->spans, e->span_va, e->span_bytes, e->stamp, &e->kept);
}

static inline uint32_t f_word(float f) {
    uint32_t u;

    memcpy(&u, &f, sizeof u);
    return u;
}

// vbmem: a piece of the arena's free memory lent to the arrays (none while the textures leave too little, looked at
// again after VBC_LEND_LOOK frames; after a give back, after lend_wait): false when none was had now
static bool lend_get(WlD3d8Device *dev, D3d8VbCache *c) {
    const uint32_t bytes = (uint32_t)(g_vbroom_old ? D3D8_VBC_LEND_KB : D3D8_VBC_LEND_ROOM_KB) << 10;

    if (g_vbmem_old || c->lend != NULL || c->region_arena || (int32_t)(dev->frame - c->lend_retry) < 0) {
        return false;
    }
    c->lend_retry = dev->frame + VBC_LEND_LOOK;
    if (!d3d8_lend_ok(dev, bytes) || (c->lend = d3d8_mem_get_free(dev, bytes, true)) == NULL) {
        return false;
    }
    wl_heap_init(&c->lend_heap, c->lend, bytes, "d3d8 vertex arrays (lent)");
    c->lend_bytes = bytes;
    c->lend_frame = wl_gx_frame_index();
    dev->dstats.vbc_lends++;
    dev->dstats.vbc_lent_kb = bytes >> 10;
    return true;
}

bool d3d8_vbcache_lend_back(WlD3d8Device *dev) {
    D3d8VbCache *c = dev->vbc;
    uint32_t i, kept;

    if (c == NULL || c->lend == NULL) {
        return false;
    }
    for (i = 0; i < VBC_ENTRIES; i++) {
        if (c->e[i].live && entry_in_lend(c, &c->e[i]) && c->e[i].used_draw == dev->draw) {
            return false; // (the draw being made reads from it)
        }
    }
    for (i = 0; i < VBC_ENTRIES; i++) {
        VbcEntry *e = &c->e[i];

        if (e->live && e->cols && entry_in_lend(c, e)) {
            arrays_drop(dev, c, e); // (vbroom: its columns given up, those in the piece taken off the ring below)
        } else if (e->live && in_lend(c, e->words)) {
            // (given up with the piece, retired whole below)
            list_unlink(c, e, arrays_list(e));
            e->words = NULL;
            e->bytes = 0;
            dev->dstats.vbc_dropped++;
        }
    }
    for (i = 0, kept = 0; i < c->pending_count; i++) {
        const uint32_t from = (c->pending_head + i) % c->pending_cap;

        if (!in_lend(c, c->pending[from].p)) {
            c->pending[(c->pending_head + kept++) % c->pending_cap] = c->pending[from];
        }
    }
    c->pending_count = kept;
    d3d8_mem_retire(dev, c->lend, c->lend_frame);
    c->lend = NULL;
    c->lend_retry = dev->frame + c->lend_wait;
    c->lend_wait = c->lend_wait * 2u < D3D8_LEND_RETRY_MAX ? c->lend_wait * 2u : D3D8_LEND_RETRY_MAX;
    dev->dstats.vbc_lent_back++;
    dev->dstats.vbc_lent_kb = 0;
    return true;
}

// ---- vbroom: the arrays' value ----
// The work an entry's arrays spare the processor a frame for each byte they alone hold: their vertices times the draws
// of the frame before (looks: draws_count) times the work a vertex spared, over the bytes given back if they were
// given up (its own block and the columns no other entry reads). The work a vertex (the vsh bench on ppc-be under the
// still watch, a 432-vertex draw, the processor's against the arrays'): a rigid draw's words 77.2k against 10.0k
// instructions (155 a vertex), a lit wall's with a sphere map's direction (derived words) 250.0k against 14.1k (546),
// a skinned draw's 107.8k against 30.0k (180): weights 2, 7, 2. Arrays drawn every frame are given up for those of
// more than twice their value (not those made in this frame); a buffer not drawn in the frame before has none to give.
static void draws_count(const WlD3d8Device *dev, VbcEntry *e) {
    if (e->dr_frame != dev->frame) {
        e->dr_prev = e->dr_frame + 1u == dev->frame ? e->dr_cur : 0u;
        e->dr_cur = 0;
        e->dr_frame = dev->frame;
    }
    e->dr_cur = (uint16_t)(e->dr_cur + (e->dr_cur != 0xFFFFu ? 1u : 0u));
}

static uint32_t own_bytes(const D3d8VbCache *c, const VbcEntry *e) {
    uint32_t b, s;

    if (!e->cols) {
        return e->bytes;
    }
    b = e->own ? (e->key.m * e->count * (uint32_t)sizeof(uint32_t) + 31u) & ~31u : 0u;
    for (s = 0; s < VBC_SLOTS; s++) {
        b += e->col[s] != VBC_NONE && c->col[e->col[s]].refs == 1u ? col_bytes(&c->col[e->col[s]]) : 0u;
    }
    return b;
}

// (value_of's numerator: the value before its division by the bytes)
static uint64_t value_num(const WlD3d8Device *dev, const VbcEntry *e) {
    const uint32_t prev = e->dr_frame == dev->frame ? e->dr_prev : e->dr_frame + 1u == dev->frame ? e->dr_cur : 0u;
    const uint32_t draws = e->dr_frame == dev->frame && e->dr_cur > prev ? e->dr_cur : prev;

    return (uint64_t)e->key.m * draws * (e->key.derived.serial != 0 ? 7u : 2u) << 12;
}

static uint64_t value_of(const WlD3d8Device *dev, const VbcEntry *e, uint32_t bytes) {
    return bytes == 0 ? UINT64_MAX : value_num(dev, e) / bytes;
}

// gxmat: whether value_of(dev, e, bytes) (bytes not 0) is below `bound`, and then *v the value, with no
// 64-bit division (__udivdi3, a loop of ~100 instructions on the 32-bit PowerPC) for an entry that is not: for whole
// numbers floor(N / b) < B exactly when N < B b, a product that fits in 64 bits while B < 2^32 (the bounds value_room
// scans with: half an asking entry's value). The same answer and value; the switch d3d8gxmatold (gx_shadow.h
// wl_gx_shadow_gxmat_old) divides each, as before.

static inline bool value_below(const WlD3d8Device *dev, const VbcEntry *e, uint32_t bytes, uint64_t bound, uint64_t *v) {
    if (!wl_gx_shadow_gxmat_old && bound >> 32 == 0) {
        const uint64_t num = value_num(dev, e);

        if (num >= bound * bytes) {
            return false;
        }
        *v = num / bytes;
        return true;
    }
    *v = value_of(dev, e, bytes);
    return *v < bound;
}

// arrays of less than half the asking entry's value given up (recent ones: freed once GX is past them, the room had
// at a later frame), the least valued first; the room had now, NULL when none is
static uint32_t *value_room(WlD3d8Device *dev, D3d8VbCache *c, const VbcEntry *e, uint32_t need, uint64_t ev) {
    uint32_t given = 0, n = 0, l;
    uint16_t at;

    if (c->vscan_frame != dev->frame) {
        c->vscan_frame = dev->frame;
        c->vscans = 0;
    }
    while (given < need && n < VBC_VALUE_DROPS && c->vscans < VBC_VALUE_SCANS) {
        VbcEntry *best = NULL;
        uint64_t bv = ev / 2u;
        uint32_t bx = 0;

        c->vscans++;
        for (l = VBC_LIST_PLAIN; l <= VBC_LIST_DERIVED; l++) {
            for (at = c->tail[l]; at != VBC_NONE; at = c->e[at].lprev[1]) {
                VbcEntry *d = &c->e[at];
                const uint32_t x =
                    d != e && d->used_draw != dev->draw && d->made_frame != dev->frame ? own_bytes(c, d) : 0u;
                uint64_t v;

                if (x != 0 && value_below(dev, d, x, bv, &v)) {
                    best = d;
                    bv = v;
                    bx = x;
                }
            }
        }
        if (best == NULL) {
            break;
        }
        given += bx;
        best->value_wait = dev->frame + VBC_VALUE_WAIT; // (not made again in the room it gave: no back and forth)
        arrays_drop(dev, c, best);
        dev->dstats.vbc_evicted++;
        dev->dstats.vbr_value_drops++;
        n++;
    }
    if (n == 0) {
        return NULL;
    }
    pending_release(c, false);
    return heaps_alloc(c, need);
}

// room of `need` bytes for the entry's arrays: the region's heap, the arena's piece lent, the least recently drawn
// arrays given up; NULL (counted, the frame's and the entry's waits noted) when none is had
static uint32_t *arrays_room(WlD3d8Device *dev, D3d8VbCache *c, VbcEntry *e, uint32_t need) {
    const D3d8Derived *dv = &e->key.derived;
    const unsigned kind = derived_low(dv) && g_vbroom_old ? 1u : 0u; // (vbroom: one kind)
    const uint64_t ev = g_vbroom_old ? 0u : value_of(dev, e, c->ask_bytes != 0 ? c->ask_bytes : need);
    uint32_t *w;

    if (need + WL_HEAP_GRANULE > c->budget) {
        e->stale = VBC_STALE_MAX; // (more than the budget: looked at again after a while)
        e->retry = dev->frame + VBC_RETRY_FRAMES;
        dev->dstats.vbc_nomem++;
        return NULL;
    }
    if (!region_get(dev, c)) {
        return NULL;
    }
    if (!g_vbroom_old && (int32_t)(dev->frame - e->value_wait) < 0) {
        dev->dstats.vbc_nomem++; // (vbroom: given up for arrays of more value a while ago)
        return NULL;
    }
    if (g_vbroom_old && derived_low(dv) && c->starved && dev->frame - c->starved_frame < VBC_RETRY_FRAMES) {
        // (approxenv: no arrays with derived words while others lately found no room)
        dev->dstats.vbc_nomem++;
        return NULL;
    }
    if (!g_vbmem_old && c->full_frame[kind] == dev->frame && need >= c->full_need[kind] &&
        (g_vbroom_old || ev <= c->full_value[kind])) {
        // (vbmem: this frame found no room for as much with nothing to give up; vbroom: for as much of as much value)
        dev->dstats.vbc_nomem++;
        dev->dstats.vbc_full_skips++;
        return NULL;
    }
    pending_release(c, false);
    // (the least recently drawn given up until it fits: freed once GX is past them, a frame or two on; vbmem: the
    // arena's piece lent first when it has one to spare)
    w = heaps_alloc(c, need);
    if (w == NULL && lend_get(dev, c)) {
        w = heaps_alloc(c, need);
    }
    while (w == NULL && lru_drop(dev, c, derived_low(dv))) {
        pending_release(c, false);
        w = heaps_alloc(c, need);
    }
    if (w == NULL && !g_vbroom_old) {
        w = value_room(dev, c, e, need, ev); // (vbroom: arrays of less value given up, no kind put first)
    } else if (w == NULL && !derived_low(dv)) {
        // (approxenv: arrays without derived words not made for want of room give up those with them, recent ones
        // too, as many bytes as they need: freed once GX is past them, made at a later draw; and none with derived
        // words made for VBC_RETRY_FRAMES)
        uint32_t given = 0;
        VbcEntry *d;

        c->starved = true;
        c->starved_frame = dev->frame;
        while (given < need && (d = least_used(dev, c, true, true, true)) != NULL) {
            given += d->bytes;
            arrays_drop(dev, c, d);
            dev->dstats.vbc_evicted++;
        }
        pending_release(c, false);
        w = heaps_alloc(c, need);
    }
    if (w == NULL) {
        if (c->full_frame[kind] != dev->frame || need < c->full_need[kind]) {
            c->full_frame[kind] = dev->frame;
            c->full_need[kind] = need;
            c->full_value[kind] = ev;
        } else if (need == c->full_need[kind] && ev > c->full_value[kind]) {
            c->full_value[kind] = ev;
        }
        dev->dstats.vbc_nomem++;
        return NULL;
    }
    return w;
}

// (vbroom) what a columns' make holds until it is done: each column's (held: a reference taken), the blocks made and
// not yet GX's (made[s] a new column's, own the derived words')
typedef struct VbrMake {
    uint16_t col[VBC_SLOTS];
    uint32_t *made[VBC_SLOTS];
    uint32_t *own;
} VbrMake;

static void make_undo(WlD3d8Device *dev, D3d8VbCache *c, VbrMake *mk) {
    uint32_t s;

    for (s = 0; s < VBC_SLOTS; s++) {
        if (mk->made[s] != NULL) {
            heaps_free(c, mk->made[s]); // (never GX's; its slot free again)
            c->col[mk->col[s]].words = NULL;
            c->col[mk->col[s]].refs = 0;
            mk->made[s] = NULL;
        } else if (mk->col[s] != VBC_NONE) {
            col_unref(dev, c, mk->col[s]); // (the reference held given up: GX's, freed once GX is past it)
        }
        mk->col[s] = VBC_NONE;
    }
    if (mk->own != NULL) {
        heaps_free(c, mk->own);
        mk->own = NULL;
    }
}

// (vbroom) room for column s, of element el's words, and a slot for it, taken by the make (false: none: mk undone)
static bool make_col(WlD3d8Device *dev, D3d8VbCache *c, VbcEntry *e, VbrMake *mk, uint32_t s, uint32_t el,
                     uint32_t comps) {
    const uint32_t bytes = (e->key.m * comps * (uint32_t)sizeof(uint32_t) + 31u) & ~31u;
    uint32_t *w = arrays_room(dev, c, e, bytes);

    if (w == NULL) {
        make_undo(dev, c, mk);
        return false;
    }
    mk->col[s] = col_take(c, w, &e->key, el, comps);
    if (mk->col[s] == VBC_NONE) {
        heaps_free(c, w);
        make_undo(dev, c, mk);
        return false;
    }
    mk->made[s] = w;
    return true;
}

// (vbroom) the entry's arrays as columns: each register's words (v0's x, y, z, a coordinate register's x, y) and the
// derived normal (the fetched register's x, y, z: d3d8_program_derive checks it, GX reads the column) the column of
// its element another entry made of the same words, or a new one; the other derived words its own block. false: not
// made (no room, a column's slot, the fetch, a derived word refused), nothing held
static bool make_cols(WlD3d8Device *dev, D3d8VbCache *c, VbcEntry *e, const D3d8Decl *decl, uint32_t lo) {
    static uint32_t none[4]; // (derive's words with none of its own: the normal checked alone)
    const VbcKey *k = &e->key;
    const D3d8Derived *dv = &k->derived;
    const float (*in)[D3D8_REGS][4] = (const float (*)[D3D8_REGS][4])dev->inputs;
    const bool normal = dv->lit || (dv->spheremap & 1u);
    uint32_t count = 0, need = 0, made = 0, s, v, j, n;
    uint8_t comps[VBC_SLOTS], el[VBC_SLOTS], reg[VBC_SLOTS];
    VbrMake mk;

    for (n = 0; n < VBC_REGS && k->el[n].stride != 0; n++) {
    }
    // (the derived words' places in the entry's own block, as arrays_make's after the registers', the normal aside)
    memset(e->at, 0, sizeof e->at);
    memset(e->at_tex, 0, sizeof e->at_tex);
    memset(e->at_color, 0, sizeof e->at_color);
    e->at_normal = 0;
    for (s = 0; s < 2u; s++) {
        if (dv->colors >> s & 1u) {
            e->at_color[s] = (uint8_t)count++;
        }
    }
    for (s = 0; s < D3D8_STAGES; s++) {
        if (dv->stages >> s & 1u) {
            e->at_tex[s] = (uint8_t)count;
            count += 2u;
        }
    }
    // (the columns: slot s < n element s's register, slot VBC_REGS the normal's; each found by its element's key with
    // a reference held, the derived words' block and the columns not found made room for)
    memset(&mk, 0, sizeof mk);
    memset(mk.col, 0xFF, sizeof mk.col);
    memset(comps, 0, sizeof comps);
    memset(el, 0, sizeof el);
    memset(reg, 0, sizeof reg);
    for (s = 0; s < n; s++) {
        el[s] = (uint8_t)s;
        reg[s] = k->el[s].reg;
        comps[s] = reg[s] == 0 ? 3u : (k->regs >> reg[s] & 1u) ? 2u : 0u; // (0: a register the derived words alone read)
        if (normal && reg[s] == dv->normal) {
            el[VBC_REGS] = (uint8_t)s;
            reg[VBC_REGS] = reg[s];
            comps[VBC_REGS] = 3u;
        }
    }
    if (normal && comps[VBC_REGS] == 0) {
        return false; // (the normal's register not among the key's elements: never so, the key's are those fetched)
    }
    c->ask_bytes = count != 0 ? (k->m * count * (uint32_t)sizeof(uint32_t) + 31u) & ~31u : 0u;
    for (s = 0; s < VBC_SLOTS; s++) {
        if (comps[s] != 0) {
            mk.col[s] = col_find(c, k->el[el[s]].va, k->m, k->el[el[s]].stride, k->el[el[s]].type, comps[s]);
            if (mk.col[s] != VBC_NONE) {
                c->col[mk.col[s]].refs++;
            } else {
                c->ask_bytes += (k->m * comps[s] * (uint32_t)sizeof(uint32_t) + 31u) & ~31u; // (the asking value's)
            }
        }
    }
    if (count != 0) {
        need = (k->m * count * (uint32_t)sizeof(uint32_t) + 31u) & ~31u;
        mk.own = arrays_room(dev, c, e, need);
        if (mk.own == NULL) {
            make_undo(dev, c, &mk);
            return false;
        }
    }
    for (s = 0; s < VBC_SLOTS; s++) {
        if (comps[s] != 0 && mk.col[s] == VBC_NONE && !make_col(dev, c, e, &mk, s, el[s], comps[s])) {
            return false;
        }
    }
    if (!watch_arm(dev, e) ||
        !d3d8_fetch_draw(dev, decl, lo, k->m, NULL, k->m, 0, 0, k->regs | dv->regs, dev->inputs)) {
        make_undo(dev, c, &mk);
        return false;
    }
    // (a column found is taken only when its words are this fetch's, the watch armed before it: else newer words of
    // its element, made into a column of their own, the old one kept for those that read it)
    for (s = 0; s < VBC_SLOTS; s++) {
        const unsigned r = reg[s];

        if (comps[s] != 0 && mk.made[s] == NULL) {
            const uint32_t *w = c->col[mk.col[s]].words;
            bool same = true;

            for (v = 0; v < k->m && same; v++, w += comps[s]) {
                for (j = 0; j < comps[s]; j++) {
                    same = same && w[j] == f_word(in[v][r][j]);
                }
            }
            if (same) {
                dev->dstats.vbr_col_shared++;
                continue;
            }
            dev->dstats.vbr_col_newer++;
            if (c->col[mk.col[s]].hashed) {
                col_unhash(c, mk.col[s]);
            }
            col_unref(dev, c, mk.col[s]);
            mk.col[s] = VBC_NONE;
            if (!make_col(dev, c, e, &mk, s, el[s], comps[s])) {
                return false;
            }
        }
        if (mk.made[s] != NULL) {
            uint32_t *w = mk.made[s];

            for (v = 0; v < k->m; v++, w += comps[s]) {
                for (j = 0; j < comps[s]; j++) {
                    w[j] = f_word(in[v][r][j]);
                }
            }
        }
    }
    if (dv->serial != 0 && !d3d8_program_derive(dev, dv, k->m, mk.own != NULL ? mk.own : none, count, e->at_tex,
                                                 normal ? (uint8_t)D3D8_AT_NONE : 0u, e->at_color)) {
        // (a normal not of unit length, or no room: the draw made as before, looked at again after a while)
        make_undo(dev, c, &mk);
        e->stale = VBC_STALE_MAX;
        e->retry = dev->frame + VBC_RETRY_FRAMES;
        return false;
    }
    // (in memory before GX reads it; its address may be in GX's vertex cache from arrays given up)
    if (mk.own != NULL) {
        wl_gpu_buffer_commit_nosync(mk.own, need);
    }
    for (s = 0; s < VBC_SLOTS; s++) {
        e->col[s] = mk.col[s];
        if (mk.made[s] != NULL) {
            const uint32_t bytes = col_bytes(&c->col[mk.col[s]]);

            wl_gpu_buffer_commit_nosync(mk.made[s], bytes);
            col_hash_in(c, mk.col[s]);
            made += bytes;
            c->col_live_bytes += bytes;
            dev->dstats.vbr_col_made++;
        }
    }
    dev->dstats.vbr_col_kb = c->col_live_bytes >> 10;
    wl_gx_direct_arrays_changed();
    e->has = (uint8_t)((normal ? D3D8_VBC_HAS_NORMAL : 0u) | (dv->colors & 3u) * D3D8_VBC_HAS_COLOR0 |
                       (dv->stages & 15u) * D3D8_VBC_HAS_TEX0);
    e->cols = true;
    e->own = mk.own != NULL;
    e->words = mk.own != NULL ? mk.own : c->col[e->col[0]].words;
    e->bytes = need + made;
    e->count = count;
    list_push(c, e, arrays_list(e)); // (looked at by this draw: the most recently drawn)
    e->made_frame = dev->frame;
    dev->dstats.vbc_made++;
    dev->dstats.vbc_made_kb += (need + made) >> 10;
    dev->dstats.vbc_used_kb = (uint32_t)((c->heap.used + (c->lend != NULL ? c->lend_heap.used : 0u)) >> 10);
    dev->dstats.vbc_peak_kb = dev->dstats.vbc_used_kb > dev->dstats.vbc_peak_kb ? dev->dstats.vbc_used_kb
                                                                                : dev->dstats.vbc_peak_kb;
    return true;
}

static bool arrays_make_cols(WlD3d8Device *dev, D3d8VbCache *c, VbcEntry *e, const D3d8Decl *decl, uint32_t lo) {
    const bool ok = make_cols(dev, c, e, decl, lo);

    c->ask_bytes = 0;
    return ok;
}

// the entry's arrays made from the m vertices fetched (the watch armed first: a store from here on is seen)
static bool arrays_make(WlD3d8Device *dev, D3d8VbCache *c, VbcEntry *e, const D3d8Decl *decl, uint32_t lo) {
    const VbcKey *k = &e->key;
    const D3d8Derived *dv = &k->derived;
    uint32_t count = 3, r, i, need, *w;
    const float (*in)[D3D8_REGS][4] = (const float (*)[D3D8_REGS][4])dev->inputs;

    if (!g_vbroom_old && k->m < 65536u && k->el[0].reg == 0 && (k->regs & 1u) != 0) {
        return arrays_make_cols(dev, c, e, decl, lo); // (vbroom)
    }
    memset(e->at, 0, sizeof e->at);
    for (r = 1; r < D3D8_REGS; r++) {
        if (k->regs >> r & 1u) {
            e->at[r] = (uint8_t)count;
            count += 2u;
        }
    }
    // (approxenv: the derived words after the registers': the normal, the colours, the coordinates)
    memset(e->at_tex, 0, sizeof e->at_tex);
    memset(e->at_color, 0, sizeof e->at_color);
    e->at_normal = 0;
    if (dv->lit || (dv->spheremap & 1u)) { // (spheremap: the normal GX's texgen reads too)
        e->at_normal = (uint8_t)count;
        count += 3u;
    }
    for (i = 0; i < 2u; i++) {
        if (dv->colors >> i & 1u) {
            e->at_color[i] = (uint8_t)count++;
        }
    }
    for (i = 0; i < D3D8_STAGES; i++) {
        if (dv->stages >> i & 1u) {
            e->at_tex[i] = (uint8_t)count;
            count += 2u;
        }
    }
    need = (k->m * count * (uint32_t)sizeof(uint32_t) + 31u) & ~31u;
    w = arrays_room(dev, c, e, need);
    if (w == NULL) {
        return false;
    }
    if (!watch_arm(dev, e) ||
        !d3d8_fetch_draw(dev, decl, lo, k->m, NULL, k->m, 0, 0, k->regs | dv->regs, dev->inputs)) {
        heaps_free(c, w); // (never GX's)
        return false;
    }
    for (i = 0; i < k->m; i++) {
        uint32_t *v = w + (size_t)i * count;

        v[0] = f_word(in[i][D3D8_VSDE_POSITION][0]);
        v[1] = f_word(in[i][D3D8_VSDE_POSITION][1]);
        v[2] = f_word(in[i][D3D8_VSDE_POSITION][2]);
    }
    for (r = 1; r < D3D8_REGS; r++) {
        if (e->at[r] != 0) {
            uint32_t *v = w + e->at[r];

            for (i = 0; i < k->m; i++, v += count) {
                v[0] = f_word(in[i][r][0]);
                v[1] = f_word(in[i][r][1]);
            }
        }
    }
    if (dv->serial != 0 && !d3d8_program_derive(dev, dv, k->m, w, count, e->at_tex, e->at_normal, e->at_color)) {
        // (a normal not of unit length, or no room: the draw made as before, looked at again after a while)
        heaps_free(c, w); // (never GX's)
        e->stale = VBC_STALE_MAX;
        e->retry = dev->frame + VBC_RETRY_FRAMES;
        return false;
    }
    // (in memory before GX reads it; its address may be in GX's vertex cache from arrays given up)
    wl_gpu_buffer_commit_nosync(w, need);
    wl_gx_direct_arrays_changed();
    e->words = w;
    e->bytes = need;
    e->count = count;
    e->has = (uint8_t)(e->at_normal != 0 ? D3D8_VBC_HAS_NORMAL : 0u);
    for (i = 0; i < 2u; i++) {
        e->has |= e->at_color[i] != 0 ? (uint8_t)(D3D8_VBC_HAS_COLOR0 << i) : 0u;
    }
    for (i = 0; i < D3D8_STAGES; i++) {
        e->has |= e->at_tex[i] != 0 ? (uint8_t)(D3D8_VBC_HAS_TEX0 << i) : 0u;
    }
    list_push(c, e, arrays_list(e)); // (looked at by this draw: the most recently drawn)
    e->made_frame = dev->frame;
    dev->dstats.vbc_made++;
    dev->dstats.vbc_made_kb += need >> 10;
    dev->dstats.vbc_used_kb = (uint32_t)((c->heap.used + (c->lend != NULL ? c->lend_heap.used : 0u)) >> 10);
    dev->dstats.vbc_peak_kb = dev->dstats.vbc_used_kb > dev->dstats.vbc_peak_kb ? dev->dstats.vbc_used_kb
                                                                                : dev->dstats.vbc_peak_kb;
    return true;
}

// The entry of the draw's key looked at (a rigid draw's, or skinarrays' with its program's serial `skin`): NULL when
// the draw is made as before (first seen, changed, left alone a while, no entry for it); else its entry, unchanged
// since it was seen or made, its arrays made or not (words NULL)
static VbcEntry *entry_look(WlD3d8Device *dev, D3d8VbCache *c, const D3d8Decl *decl, uint32_t lo, uint32_t m,
                            uint32_t regs, const D3d8Derived *derived, uint32_t skin) {
    VbcKey key;
    VbcEntry *e = NULL;
    uint32_t span_va[VBC_REGS], span_bytes[VBC_REGS], streams[VBC_REGS], spans = 0, n = 0, r, i, h, want, given = 0;
    uint8_t el_of[D3D8_REGS];
    const bool one_pass = !d3d8_drawoh3_old();
    uint16_t at;

    memset(&key, 0, sizeof key);
    key.m = m;
    key.regs = regs;
    key.skin = skin;
    if (derived != NULL && derived->serial != 0) {
        key.derived = *derived;
    }
    want = (regs | key.derived.regs) & ((1u << D3D8_REGS) - 1u);
    if (one_pass) {
        // (drawoh3: each register's element found in one pass over the declaration, the later of two as below)
        for (i = 0; i < decl->count && i < D3D8_DECL_MAX; i++) {
            const unsigned reg = decl->el[i].reg;

            if (reg < D3D8_REGS) {
                el_of[reg] = (uint8_t)i;
                given |= 1u << reg;
            }
        }
    }
    for (r = 0; want >> r != 0; r++) {
        int el = -1;
        uint32_t s, va, stride;
        uint64_t first;

        if (!(want >> r & 1u)) {
            continue;
        }
        if (one_pass) {
            el = (given >> r & 1u) ? (int)el_of[r] : -1;
        } else {
            for (i = 0; i < decl->count; i++) {
                el = decl->el[i].reg == r ? (int)i : el; // (a register given twice: the later one's, as the fetch's)
            }
        }
        if (el < 0 || n == VBC_REGS) {
            return NULL;
        }
        s = decl->el[el].stream;
        va = dev->stream[s].va;
        stride = dev->stream[s].stride;
        first = (uint64_t)va + (uint64_t)lo * stride;
        if (va == 0 || stride == 0 || stride > 0xFFFFu || first + (uint64_t)m * stride > 0x100000000ull) {
            return NULL;
        }
        key.el[n].va = (uint32_t)first + decl->el[el].offset;
        key.el[n].stride = (uint16_t)stride;
        key.el[n].type = decl->el[el].type;
        key.el[n].reg = (uint8_t)r;
        n++;
        // (each stream's vertices once under the watch)
        for (i = 0; i < spans && streams[i] != s; i++) {
        }
        if (i == spans) {
            streams[spans] = s;
            span_va[spans] = (uint32_t)first;
            span_bytes[spans] = m * stride;
            spans++;
        }
    }
    h = one_pass ? key_hash_n(&key, n) : key_hash(&key);
    for (at = c->bucket[h % VBC_BUCKETS]; at != VBC_NONE; at = c->e[at].next) {
        // (drawoh3: the bytes that may differ alone: two keys of the same registers have their n elements, those after
        // 0 in both)
        if (c->e[at].hash == h &&
            (one_pass ? key_same_n(&c->e[at].key, &key, n) : memcmp(&c->e[at].key, &key, sizeof key) == 0)) {
            e = &c->e[at];
            break;
        }
    }
    if (e == NULL) {
        // (first seen: the watch armed, nothing made)
        for (i = !g_vbmem_old && c->live_n == VBC_ENTRIES ? VBC_ENTRIES : 0u; i < VBC_ENTRIES && c->e[i].live; i++) {
        }
        e = i < VBC_ENTRIES ? &c->e[i] : least_used(dev, c, false, false, false);
        if (e == NULL) {
            return NULL;
        }
        if (!g_vbmem_old && e->live && dev->frame - e->seen_frame < 2u) {
            // (vbmem: every entry looked at this frame or the one before: none given up for this one, which is drawn
            // as before; a frame of more buffers than entries kept the same ones rather than each for another's)
            dev->dstats.vbc_slots_full++;
            return NULL;
        }
        if (e->live) {
            entry_drop(dev, c, e);
        }
        memset(e, 0, sizeof *e);
        e->key = key;
        e->hash = h;
        e->spans = (uint8_t)spans;
        memcpy(e->span_va, span_va, spans * sizeof *span_va);
        memcpy(e->span_bytes, span_bytes, spans * sizeof *span_bytes);
        e->live = true;
        e->next = c->bucket[h % VBC_BUCKETS];
        c->bucket[h % VBC_BUCKETS] = (uint16_t)(e - c->e);
        e->used = ++c->tick;
        e->seen_frame = dev->frame;
        draws_count(dev, e);
        list_push(c, e, VBC_LIST_ALL);
        c->live_n++;
        if (!watch_arm(dev, e)) {
            e->stale = VBC_STALE_MAX; // (not watched: looked at again after a while)
            e->retry = dev->frame + VBC_RETRY_FRAMES;
        }
        dev->dstats.vbc_seen += skin == 0 ? 1u : 0u;
        dev->dstats.ska_seen += skin != 0 ? 1u : 0u;
        return NULL;
    }
    touch(dev, c, e);
    if (e->stale >= VBC_STALE_MAX) {
        if ((int32_t)(dev->frame - e->retry) < 0) {
            return NULL;
        }
        e->stale = 0;
        (void)watch_arm(dev, e);
        return NULL;
    }
    if (written(dev, e)) {
        // (changed since it was seen or made: its arrays given up, seen again from now)
        arrays_drop(dev, c, e);
        e->stale++;
        e->retry = dev->frame + VBC_RETRY_FRAMES;
        dev->dstats.vbc_changed++;
        if (!watch_arm(dev, e)) {
            e->stale = VBC_STALE_MAX;
        }
        return NULL;
    }
    return e;
}

bool d3d8_vbcache_find(WlD3d8Device *dev, const D3d8Decl *decl, uint32_t lo, uint32_t m, uint32_t regs,
                       const D3d8Derived *derived, D3d8VbcArrays *out) {
    D3d8VbCache *c;
    VbcEntry *e;

    if (!d3d8_vbcache_on(dev) || m == 0 || m > 65536u || (c = cache_get(dev)) == NULL) {
        return false;
    }
    dev->dstats.vbc_asked++;
    e = entry_look(dev, c, decl, lo, m, regs, derived, 0);
    if (e == NULL) {
        return false;
    }
    if (e->words == NULL && !arrays_make(dev, c, e, decl, lo)) {
        return false;
    }
    e->used_draw = dev->draw;
    e->used_frame = dev->frame;
    e->gx_frame = wl_gx_frame_index();
    c->region_frame = e->gx_frame;
    if (!e->cols) {
        if (in_lend(c, e->words)) {
            c->lend_frame = e->gx_frame;
        }
        memset(out->cols, 0, sizeof out->cols);
        out->col_normal = NULL;
    } else {
        // (vbroom: each column read by this draw's frame; register r's its own array)
        uint32_t i;

        if (entry_in_lend(c, e)) {
            c->lend_frame = e->gx_frame;
        }
        memset(out->cols, 0, sizeof out->cols);
        for (i = 0; i < VBC_REGS; i++) {
            if (e->col[i] != VBC_NONE) {
                VbcCol *k = &c->col[e->col[i]];
                const unsigned r = e->key.el[i].reg;

                k->gx_frame = e->gx_frame;
                out->cols[r] = k->words;
                out->col_stride[r] = (uint8_t)(k->comps * sizeof(uint32_t));
            }
        }
        out->col_normal = NULL;
        if (e->col[VBC_REGS] != VBC_NONE) {
            c->col[e->col[VBC_REGS]].gx_frame = e->gx_frame;
            out->col_normal = c->col[e->col[VBC_REGS]].words;
        }
    }
    out->words = e->words;
    out->count = e->count;
    out->has = e->has;
    memcpy(out->at, e->at, sizeof out->at);
    memcpy(out->at_tex, e->at_tex, sizeof out->at_tex);
    memcpy(out->at_color, e->at_color, sizeof out->at_color);
    out->at_normal = e->at_normal;
    if (e->key.derived.serial != 0) {
        dev->dstats.env_draws++;
        dev->dstats.env_vertices += m;
        dev->dstats.env_lit += e->key.derived.lit;
        dev->dstats.sm_draws += e->key.derived.spheremap != 0 ? 1u : 0u; // (spheremap: program.c)
        dev->dstats.sm_vertices += e->key.derived.spheremap != 0 ? m : 0u;
    }
    dev->dstats.vbc_draws++;
    dev->dstats.vbc_vertices += m;
    return true;
}

void d3d8_vbcache_arrays(WlD3d8Device *dev, const D3d8VbcArrays *a) {
    const D3d8ProgramWords *pw = &dev->words;
    uint32_t stride = a->count * (uint32_t)sizeof(uint32_t), n;

    if (a->cols[0] != NULL) {
        wl_gx_direct_array_words(WL_GX_DIRECT_ARRAY_POSITION, a->cols[0], a->col_stride[0]); // (vbroom: v0's column)
    } else {
        wl_gx_direct_array_words(WL_GX_DIRECT_ARRAY_POSITION, a->words, stride);
    }
    for (n = 0; n < D3D8_STAGES; n++) {
        if (pw->sent & (1u << n)) {
            // (a coordinate made into the arrays at its own place, approxenv's; else its texgen's register)
            const unsigned r = dev->vs->shape.tg_source[n];

            if (!(a->has & (D3D8_VBC_HAS_TEX0 << n)) && r < D3D8_REGS && a->cols[r] != NULL) {
                wl_gx_direct_array_words(WL_GX_DIRECT_ARRAY_TEXCOORD0 + n, a->cols[r], a->col_stride[r]);
            } else {
                const uint32_t at = (a->has & (D3D8_VBC_HAS_TEX0 << n)) ? a->at_tex[n] : a->at[r];

                wl_gx_direct_array_words(WL_GX_DIRECT_ARRAY_TEXCOORD0 + n, a->words + at, stride);
            }
        }
    }
    if (a->col_normal != NULL) {
        wl_gx_direct_array_words(WL_GX_DIRECT_ARRAY_NORMAL, a->col_normal, 3u * (uint32_t)sizeof(uint32_t)); // (vbroom)
    } else if (a->has & D3D8_VBC_HAS_NORMAL) {
        wl_gx_direct_array_words(WL_GX_DIRECT_ARRAY_NORMAL, a->words + a->at_normal, stride);
    }
    for (n = 0; n < 2u; n++) {
        if (a->has & (D3D8_VBC_HAS_COLOR0 << n)) {
            wl_gx_direct_array_words(WL_GX_DIRECT_ARRAY_COLOR0 + n, a->words + a->at_color[n], stride);
        }
    }
}

// ---- skinarrays: a skinned buffer's arrays, drawn beside each vertex's matrix byte ----------------------
// A palette draw (program.c skin_plan) sent its every vertex's words: its matrix's index word, v0, the normal GX lights
// it by, the coordinates GX's texgen makes from a register, a colour's word, made by the processor from each vertex
// fetched (a few percent of a30's, c40's and a10's frames on the console, with the fetch and the FIFO's words). Of
// them, those its inputs alone make (words_from_outputs's kinds, D3D8_WK_REG..) are the same at every draw of the
// buffer unchanged, those of the constants the same at every vertex (D3D8_WK_UNIFORM): the former are kept here as
// GX's arrays, an entry of the rigid draws' cache (its streams watched, its memory theirs, its key the program's too),
// made at the buffer's second sight from the words of that draw made as before; with them each vertex's key (its
// matrix palette's slot: D3d8Skin.slot, which the inputs alone make), its matrix bytes (each key's index word, made
// again when the keys' words move: another assignment of the keys to GX's matrices) and the vertices the draw's plan
// reads (vertex 0, each key's first, approxskin's samples: the stand-ins). A later draw fetches the stand-ins alone and
// is planned and made as a draw of them (dev->ska: its minimums its own count's, approxskin's samples its own), which
// sets GX's matrices, lighting and texgen as the whole draw would (the keys numbered in the same order: a stand-in's
// key is first seen at its own first vertex); its words' kinds must be the arrays' and the stand-ins' kept words the
// arrays' rows, else the draw is made as before. GX then reads the kept words at each vertex's index, sent after its
// matrix byte(s), and the words the same at every vertex are sent with each (gx_direct.h's mixed layout): the same
// vertices to the bit. "d3d8skinarraysold" (WL_XB_D3D8SKINARRAYSOLD=1): every skinned vertex fetched, made and sent.

static bool g_skinarrays_old; // (the switch d3d8skinarraysold: wl_d3d8_set_skinarrays_old)

void wl_d3d8_set_skinarrays_old(bool on) {
    if (on && !g_skinarrays_old) {
        WL_LOG_I(D3D8_TAG, "skinned draws: every vertex fetched, made and sent (d3d8skinarraysold)");
    }
    g_skinarrays_old = on;
}

bool d3d8_skinarrays_old(void) {
    return g_skinarrays_old;
}

// what an entry's block holds after its rows (m vertices of ns kept words, 32-byte aligned: GX reads them), then each
// vertex's key and its matrix bytes (nb a vertex)
typedef struct SkaHead {
    uint32_t m, count, ns, nb, keys, n;
    uint16_t kind[D3D8_WORDS_MAX]; // (the words' kinds the arrays were made from: the draws' words must have them)
    uint8_t col[12], off[12];      // (each attribute's first word in the draw's words, and its kept one's in a row)
    uint16_t indexed;
    uint32_t table[D3D8_SKIN_KEYS]; // (each key's index word the matrix bytes were made with)
    uint32_t at[D3D8_SKA_STANDINS];
    uint8_t sample[D3D8_SKA_SAMPLES];
    uint32_t version; // (dlist) the matrix bytes' version: g_ska_version at their last write
} SkaHead;

static inline uint32_t ska_rows_bytes(uint32_t m, uint32_t ns) {
    return (m * ns * (uint32_t)sizeof(uint32_t) + 31u) & ~31u;
}

static inline SkaHead *ska_head(const VbcEntry *e) {
    return (SkaHead *)(void *)((uint8_t *)e->words + ska_rows_bytes(e->key.m, e->count));
}

static inline uint8_t *ska_slots(const VbcEntry *e) {
    return (uint8_t *)(ska_head(e) + 1);
}

static inline bool ska_static(uint16_t kind) {
    return kind >= D3D8_WK_REG && kind < D3D8_WK_INDEX;
}

// the words an attribute takes (a palette draw's: the position and normal three, a colour one, a coordinate two)
static inline uint32_t ska_words_of(unsigned a) {
    return a == WL_GX_DIRECT_ARRAY_POSITION || a == WL_GX_DIRECT_ARRAY_NORMAL ? 3u
           : a < WL_GX_DIRECT_ARRAY_TEXCOORD0                                 ? 1u
                                                                              : 2u;
}

// the matrix bytes a vertex (two with approxskin's texture matrix: its layout's texcoords_normal_sphere)
static inline uint32_t ska_bytes(const WlD3d8Device *dev) {
    return dev->approx.draw == dev->draw && dev->approx.stage != 0 ? 2u : 1u;
}

// h ready to draw from the entry: the words the same at every vertex from a vertex of the draw's words (`row`)
static void ska_ready(WlD3d8Device *dev, D3d8VbCache *c, VbcEntry *e, D3d8SkinHit *h, const uint32_t *row) {
    const SkaHead *hd = ska_head(e);
    uint32_t w;

    h->words = e->words;
    h->stride = hd->ns * (uint32_t)sizeof(uint32_t);
    memcpy(h->off, hd->off, sizeof h->off);
    h->indexed = hd->indexed;
    h->matrix = ska_slots(e) + hd->m;
    h->version = hd->version; // (dlist)
    h->uniforms = 0;
    for (w = 1; w < hd->count; w++) {
        if (hd->kind[w] == D3D8_WK_UNIFORM) {
            h->uniform[h->uniforms++] = row[w];
        }
    }
    e->used_draw = dev->draw;
    e->used_frame = dev->frame;
    e->gx_frame = wl_gx_frame_index();
    c->region_frame = e->gx_frame;
    if (in_lend(c, e->words)) {
        c->lend_frame = e->gx_frame;
    }
    dev->dstats.ska_draws++;
    dev->dstats.ska_vertices += hd->m;
}

static uint32_t g_ska_version; // (dlist: the matrix bytes' versions, another at each write of them, never 0)

// each vertex's matrix bytes from its key's index word
static void ska_matrix(SkaHead *hd, const uint8_t *slot, uint8_t *mb) {
    uint32_t i;

    g_ska_version = g_ska_version + 1u != 0 ? g_ska_version + 1u : 1u;
    hd->version = g_ska_version; // (a display list of these bytes is not called once they are written again)

    if (hd->nb == 2u) {
        for (i = 0; i < hd->m; i++) {
            const uint32_t t = hd->table[slot[i]];

            mb[2u * i] = (uint8_t)t;
            mb[2u * i + 1u] = (uint8_t)(t >> 8);
        }
        return;
    }
    for (i = 0; i < hd->m; i++) {
        mb[i] = (uint8_t)hd->table[slot[i]];
    }
}

int d3d8_vbcache_skin_find(WlD3d8Device *dev, const D3d8Decl *decl, uint32_t lo, uint32_t m, uint32_t regs,
                           D3d8SkinHit *h) {
    D3d8VbCache *c;
    VbcEntry *e;
    const SkaHead *hd;

    h->state = D3D8_SKA_NONE;
    h->entry = NULL;
    if (g_skinarrays_old || !d3d8_vbcache_on(dev) || m == 0 || m > 65536u || dev->vs == NULL ||
        dev->vs->program == NULL || (c = cache_get(dev)) == NULL) {
        return D3D8_SKA_NONE;
    }
    dev->dstats.ska_asked++;
    // (the program's serial in the key, never 0)
    e = entry_look(dev, c, decl, lo, m, regs, NULL, dev->vs->program->serial | 0x80000000u);
    if (e == NULL) {
        return D3D8_SKA_NONE;
    }
    e->used_draw = dev->draw; // (not given up for another's room while this draw is made)
    h->entry = e;
    h->m = m;
    if (e->words == NULL) {
        // (made from this draw's words, fetched from here on: the watch armed first, as arrays_make's)
        if (!watch_arm(dev, e)) {
            e->stale = VBC_STALE_MAX;
            e->retry = dev->frame + VBC_RETRY_FRAMES;
            return D3D8_SKA_NONE;
        }
        h->state = D3D8_SKA_MAKE;
        return D3D8_SKA_MAKE;
    }
    hd = ska_head(e);
    h->n = hd->n;
    memcpy(h->at, hd->at, hd->n * sizeof *h->at);
    memcpy(h->sample, hd->sample, sizeof h->sample);
    h->state = D3D8_SKA_HIT;
    return D3D8_SKA_HIT;
}

bool d3d8_vbcache_skin_make(WlD3d8Device *dev, D3d8SkinHit *h) {
    D3d8VbCache *c = dev->vbc;
    VbcEntry *e = (VbcEntry *)h->entry;
    const D3d8ProgramWords *pw = &dev->words;
    const D3d8Skin *sk = &dev->skin;
    const uint32_t m = h->m, nb = ska_bytes(dev);
    uint32_t ns = 0, w, i, k, a, need, covered = 1, *rows;
    uint8_t off[12], take[D3D8_WORDS_MAX];
    uint16_t indexed = 0;
    SkaHead *hd;
    bool uniform;

    h->state = D3D8_SKA_NONE;
    if (c == NULL || e == NULL || !e->live || e->words != NULL || e->key.m != m) {
        return false;
    }
    // (every word kept or the same at every vertex, each attribute's words all of one kind; a palette not split)
    if (pw->draw != dev->draw || !pw->kinds || sk->draw != dev->draw || d3d8_skin_split(dev) || d3d8_blend_on(dev) ||
        pw->count > D3D8_WORDS_MAX || sk->keys == 0) {
        goto refused;
    }
    for (a = 0; a < 12u; a++) {
        const uint32_t at = pw->col[a], n = ska_words_of(a);

        if (at == 0xFFu) {
            continue;
        }
        if (at == 0 || at + n > pw->count) {
            goto refused;
        }
        uniform = pw->kind[at] == D3D8_WK_UNIFORM;
        for (w = at; w < at + n; w++) {
            if (uniform ? pw->kind[w] != D3D8_WK_UNIFORM : !ska_static(pw->kind[w])) {
                goto refused;
            }
        }
        covered += n;
        if (!uniform) {
            indexed |= (uint16_t)(1u << a);
        }
    }
    if (covered != pw->count) {
        goto refused; // (a word no attribute takes)
    }
    // (the kept words in the words' order; each attribute's place among them)
    for (w = 1; w < pw->count; w++) {
        take[w] = ska_static(pw->kind[w]) ? (uint8_t)ns++ : 0xFFu;
    }
    for (a = 0; a < 12u; a++) {
        off[a] = (indexed >> a & 1u) ? take[pw->col[a]] : 0xFFu;
    }
    need = ska_rows_bytes(m, ns) + (uint32_t)sizeof(SkaHead) + m + m * nb;
    need = (need + 31u) & ~31u;
    rows = arrays_room(dev, c, e, need);
    if (rows == NULL) {
        dev->dstats.ska_nomem++;
        return false;
    }
    for (i = 0; i < m; i++) {
        const uint32_t *from = pw->words + (size_t)i * pw->count;
        uint32_t *to = rows + (size_t)i * ns;

        for (w = 1; w < pw->count; w++) {
            if (take[w] != 0xFFu) {
                to[take[w]] = from[w];
            }
        }
    }
    e->words = rows;
    e->count = ns;
    e->bytes = need;
    hd = ska_head(e);
    memset(hd, 0, sizeof *hd);
    hd->m = m;
    hd->count = pw->count;
    hd->ns = ns;
    hd->nb = nb;
    hd->keys = sk->keys;
    memcpy(hd->kind, pw->kind, sizeof hd->kind);
    memcpy(hd->col, pw->col, sizeof hd->col);
    memcpy(hd->off, off, sizeof hd->off);
    hd->indexed = indexed;
    e->refusals = 0;
    for (k = 0; k < sk->keys; k++) {
        hd->table[k] = d3d8_skin_index_word(dev, k);
    }
    memcpy(ska_slots(e), sk->slot, m);
    ska_matrix(hd, ska_slots(e), ska_slots(e) + m);
    // (the stand-ins: vertex 0, each key's first, approxskin's samples, in the draw's order without repeats)
    {
        uint32_t want[D3D8_SKA_STANDINS], n = 0, j, x;

        want[n++] = 0;
        for (k = 0; k < sk->keys; k++) {
            want[n++] = sk->first[k];
        }
        for (k = 0; k < D3D8_SKA_SAMPLES; k++) {
            want[n++] = (uint32_t)((uint64_t)(m - 1u) * k / (D3D8_SKA_SAMPLES - 1u));
        }
        for (j = 1; j < n; j++) { // (an insertion sort: some fifty)
            for (x = want[j], i = j; i > 0 && want[i - 1u] > x; i--) {
                want[i] = want[i - 1u];
            }
            want[i] = x;
        }
        for (j = 0; j < n; j++) {
            if (hd->n == 0 || hd->at[hd->n - 1u] != want[j]) {
                hd->at[hd->n++] = want[j];
            }
        }
        for (k = 0; k < D3D8_SKA_SAMPLES; k++) {
            x = (uint32_t)((uint64_t)(m - 1u) * k / (D3D8_SKA_SAMPLES - 1u));
            for (j = 0; hd->at[j] != x; j++) {
            }
            hd->sample[k] = (uint8_t)j;
        }
    }
    // (in memory before GX reads it; its address may be in GX's vertex cache from arrays given up)
    wl_gpu_buffer_commit_nosync(rows, need);
    wl_gx_direct_arrays_changed();
    list_push(c, e, arrays_list(e));
    e->made_frame = dev->frame; // (vbroom)
    dev->dstats.ska_made++;
    dev->dstats.ska_made_kb += need >> 10;
    dev->dstats.vbc_used_kb = (uint32_t)((c->heap.used + (c->lend != NULL ? c->lend_heap.used : 0u)) >> 10);
    dev->dstats.vbc_peak_kb = dev->dstats.vbc_used_kb > dev->dstats.vbc_peak_kb ? dev->dstats.vbc_used_kb
                                                                                : dev->dstats.vbc_peak_kb;
    ska_ready(dev, c, e, h, pw->words);
    h->state = D3D8_SKA_HIT;
    return true;
refused:
    // (a word made at each vertex: not kept, looked at again after a while once VBC_SKA_REFUSALS in a row were refused.
    // skinarrays2: not counted where the draw's sphere directions were the words (approxskin's reflection left to the
    // processor near the eye, program_light.c): a later draw of the same vertices further off may make them)
    if (!(pw->draw == dev->draw && !pw->kinds && pw->sphere != 0) && ++e->refusals >= VBC_SKA_REFUSALS) {
        e->refusals = 0;
        e->stale = VBC_STALE_MAX;
        e->retry = dev->frame + VBC_RETRY_FRAMES;
    }
    dev->dstats.ska_refused++;
    return false;
}

bool d3d8_vbcache_skin_use(WlD3d8Device *dev, D3d8SkinHit *h) {
    D3d8VbCache *c = dev->vbc;
    VbcEntry *e = (VbcEntry *)h->entry;
    const D3d8ProgramWords *pw = &dev->words;
    const D3d8Skin *sk = &dev->skin;
    SkaHead *hd;
    const uint8_t *slots;
    uint32_t j, w, k;
    bool moved = false;

    if (c == NULL || e == NULL || !e->live || e->words == NULL || h->state != D3D8_SKA_HIT) {
        return false;
    }
    hd = ska_head(e);
    slots = ska_slots(e);
    // (the stand-ins' words of the kinds the arrays were made from, their keys the arrays', their kept words the rows')
    if (pw->draw != dev->draw || !pw->kinds || sk->draw != dev->draw || d3d8_skin_split(dev) || d3d8_blend_on(dev) ||
        pw->count != hd->count || memcmp(pw->kind, hd->kind, sizeof hd->kind) != 0 ||
        memcmp(pw->col, hd->col, sizeof hd->col) != 0 || ska_bytes(dev) != hd->nb || sk->keys != hd->keys) {
        goto missed;
    }
    for (j = 0; j < hd->n; j++) {
        const uint32_t *from = pw->words + (size_t)j * pw->count;
        const uint32_t *row = e->words + (size_t)hd->at[j] * hd->ns;
        uint32_t x = 0;

        if (sk->slot[j] != slots[hd->at[j]]) {
            goto missed;
        }
        for (w = 1; w < hd->count; w++) {
            if (ska_static(hd->kind[w]) && from[w] != row[x++]) {
                goto missed;
            }
        }
    }
    for (k = 0; k < hd->keys; k++) {
        const uint32_t t = d3d8_skin_index_word(dev, k);

        moved = moved || t != hd->table[k];
        hd->table[k] = t;
    }
    if (moved) {
        ska_matrix(hd, slots, ska_slots(e) + hd->m); // (the processor's alone: the FIFO is sent them)
        dev->dstats.ska_rebuilt++;
    }
    ska_ready(dev, c, e, h, pw->words);
    dev->dstats.ska_standins += hd->n;
    return true;
missed:
    dev->dstats.ska_missed++;
    return false;
}

void d3d8_vbcache_skin_arrays(const D3d8SkinHit *h) {
    unsigned a;

    for (a = 0; a < 12u; a++) {
        if (h->off[a] != 0xFFu) {
            wl_gx_direct_array_words(a, h->words + h->off[a], h->stride);
        }
    }
}

// gxmat: the switch d3d8gxmatold (device.h): GX's matrices and projection, the display lists' stores and
// the divisions above (value_below, program.c d3d8_skin_sample) as before
void wl_d3d8_set_gxmat_old(bool on) {
    wl_gx_shadow_set_gxmat_old(on);
}
