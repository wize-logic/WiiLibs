// SPDX-License-Identifier: MIT
// A model of GX's texture memory as a cache, for the player of a console's GX recording (gxfifo_player.h): whether a
// draw would have read a texture's lines as GX held them from an earlier draw (stale) rather than as main memory held
// them at the draw. The rules, the SDK's Graphics Programmer's Guide (8.6.2, 8.7):
// - a map's texels are cached in its region of TMEM (BP 0x8C-0x93, 0xAC-0xB3: the even and the odd set), one 32-byte
//   line at a time, tagged by the line's main-memory address: a line resident in a region is read from TMEM, never
//   from memory again, until it is evicted or invalidated;
// - "GXInvalidateTexRegion / GXInvalidateTexAll" (BP 0x66: a TMEM range, 2K units, its size a power of two) reset the
//   tags of the lines held in that range; nothing else does: a texture moved, a new texture copied over an old one's
//   memory, or texels modified in memory are read stale until an invalidation (8.7);
// - TLUT loads (BP 0x65) and preloads (BP 0x60-0x63) write TMEM directly, never through the tags: one into a cache
//   region overwrites lines the tags still call resident (counted as such, the lines not known: the cache's
//   placement within a region is not documented);
// - even levels are cached in the even set, odd levels in the odd set; a 32-bit texture (RGBA8) without mipmaps in
//   both (its AR and GB halves).
// What a draw reads of a texture is not known here (gxsoft samples it whole): every line of every level it may
// sample counts as read. A region's capacity (32K, 128K or 512K) evicts lines when `capacity` is set: least
// recently read first, one region's lines among themselves.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wl/platform/gx_record.h"

typedef struct WlGxfTmem WlGxfTmem;

typedef struct WlGxfTmemStats {
    uint32_t draws_stale;      // draws that read at least one stale line
    uint32_t maps_stale;       // maps (of those draws) that did
    uint64_t lines_read;       // lines read (every line of every map of every draw)
    uint64_t lines_hit;        // ...resident already
    uint64_t lines_stale;      // ...resident with bytes other than memory's
    uint32_t invalidates;      // BP 0x66 writes
    uint64_t lines_invalidated;
    uint64_t lines_evicted;    // by capacity
    uint32_t tlut_into_cache;  // TLUT loads into TMEM a region held lines in
    uint32_t preloads;         // preload commands (BP 0x63)
    uint32_t region_overlaps;  // draws whose maps' regions overlap each other's (other textures)
    uint64_t lines_alias;      // hits on a line of another address (wl_gxf_tmem_tag_bits narrower than addresses)
    uint64_t lines_rewritten;  // lines read again with other bytes than at their last read (invalidated between or not)
    uint32_t maps_rewritten;   // maps of draws that read such lines: textures written within the frame
} WlGxfTmemStats;

// `capacity`: regions evict past their size (else they hold every line until invalidated)
WlGxfTmem *wl_gxf_tmem_new(bool capacity);
void wl_gxf_tmem_free(WlGxfTmem *t);

// a BP register written (after the register file took it): invalidations, TLUT loads, preloads
void wl_gxf_tmem_bp(WlGxfTmem *t, const WlGxRegs *r, uint32_t reg, uint32_t value);

// Map `map`'s texture read by draw `draw`: `image` its bytes in memory now ([address, address + bytes)). Returns
// the bytes as the cache serves them (`image` itself when no line is stale, else a copy with the stale lines' bytes
// as they were cached: valid until the next call for this map). The lines are resident after the call. *stale the
// stale lines, *rewritten the lines whose bytes changed since a draw last read them, an invalidation between or not
// (either may be NULL).
const uint8_t *wl_gxf_tmem_read(WlGxfTmem *t, const WlGxRegs *r, unsigned map, uint32_t draw, uint32_t address,
                                uint32_t bytes, const uint8_t *image, uint32_t *stale, uint32_t *rewritten);
// a draw's maps all read (its region overlaps counted)
void wl_gxf_tmem_draw_done(WlGxfTmem *t, const WlGxRegs *r, uint8_t maps, uint32_t draw);

// A hypothesis, not the SDK's: tags that hold only the address's low `bits` bits (a line of another address that
// agrees in them hits, and its bytes are read). 32 (the default): whole addresses.
void wl_gxf_tmem_tag_bits(WlGxfTmem *t, unsigned bits);
const WlGxfTmemStats *wl_gxf_tmem_stats(const WlGxfTmem *t);
// the regions the draws' maps used, as text: "TMEM address +bytes (lines held at most)" each
void wl_gxf_tmem_regions_text(const WlGxfTmem *t, char *buf, size_t size);
// the regions of map `map` (even, odd: TMEM address and bytes) as its registers set them; false when unset
bool wl_gxf_tmem_region(const WlGxRegs *r, unsigned map, uint32_t out[4]);
