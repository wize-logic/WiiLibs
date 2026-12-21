// SPDX-License-Identifier: MIT
// A model of GX's vertex cache, for the player of a console's GX recording (gxfifo_player.h): whether a draw would
// have read an indexed attribute's bytes as GX held them from an earlier read (stale) rather than as main memory held
// them at the draw. The rules, the RVL SDK's GX.pdf:
// - 4.2 p14, 4.5 p22: indexed attribute data is read from main memory through the vertex cache, "an 8-KB, 8-way
//   set-associative cache", 32-byte lines (14.4 p155: each miss "requests a 32B transfer"), tagged by main-memory
//   address; the hardware's sets and replacement are not documented: here 32 sets by the address's bits 5-9 and the
//   least recently read line of a set replaced (sets and ways may be given);
// - 4.5 p23, E.3.2 p184: GXInvalidateVtxCache (CP command 0x48) empties it; nothing else does: an array relocated or
//   modified while lines of it are held is read stale until an invalidation;
// - E.3.2.3 p185: indexed matrix and light loads (CP commands 0x20-0x38) pass through the vertex cache too.
// What memory held is known only where the recording has it ('M' records): a line's bytes the recording had not yet
// written when the line was filled are not judged (counted: unknown). Besides the model, a bound that no replacement
// can exceed: a line read again since the last invalidation whose bytes changed since its first read after it (a
// cache that never replaces), counted whatever the sets and ways.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct WlGxfVcache WlGxfVcache;

typedef struct WlGxfVcacheStats {
    uint64_t reads;      // line reads (an attribute's element: its lines)
    uint64_t misses;     // ...that filled a line
    uint64_t stale;      // ...that hit a line whose bytes read differ from memory's (the model)
    uint64_t bound;      // ...whose bytes changed since the line's first read after the last invalidation
    uint64_t unknown;    // ...hits on bytes the recording did not have when the line was filled (not judged)
    uint32_t invalidates;
    uint32_t xf_loads;   // indexed XF loads (matrices, lights) read through the cache
    uint32_t draws_stale, draws_bound; // draws that read a stale line (the model), a line changed (the bound)
    uint64_t stale_mem1, bound_mem1;   // of stale and bound, the lines in MEM1 (the rest MEM2's)
    uint64_t alias;      // hits on a line of another address (wl_gxf_vcache_tag_bits)
} WlGxfVcacheStats;

// `sets` x `ways` lines of 32 bytes (0, 0: GX's 8 KB, 32 x 8); NULL when there is no memory or the shape is too large
WlGxfVcache *wl_gxf_vcache_new(unsigned sets, unsigned ways);
void wl_gxf_vcache_free(WlGxfVcache *c);
// a hypothesis: the tags hold only the address's low `bits` bits (lines of addresses equal in them are one line to the
// cache; 0: whole addresses)
void wl_gxf_vcache_tag_bits(WlGxfVcache *c, unsigned bits);

// the recording's bytes [address, address + bytes) written to the player's memory (an 'M' record): known from now on
void wl_gxf_vcache_memory(WlGxfVcache *c, uint32_t address, uint32_t bytes);
// CP command 0x48
void wl_gxf_vcache_invalidate(WlGxfVcache *c);

// Draw `draw` reads [address, address + bytes) (at most 256 bytes) through the cache; `line_at` gives the player's
// memory at a 32-byte aligned address (NULL: not memory). Returns the bytes as the cache serves them (`now`, memory
// at `address`, when nothing read is stale; else the model's copy, valid until the next call); *stale and *bound the
// lines read stale and changed (either may be NULL). `xf`: an indexed XF load's.
const uint8_t *wl_gxf_vcache_read(WlGxfVcache *c, uint32_t draw, uint32_t address, uint32_t bytes, const uint8_t *now,
                                  const uint8_t *(*line_at)(void *user, uint32_t address), void *user, bool xf,
                                  uint32_t *stale, uint32_t *bound);
// the draw's reads all made (its counts)
void wl_gxf_vcache_draw_done(WlGxfVcache *c);
void wl_gxf_vcache_stats(const WlGxfVcache *c, WlGxfVcacheStats *out);
