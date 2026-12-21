// SPDX-License-Identifier: MIT
// The player of a console's GX recording (wl/platform/gx_record.h): the FIFO's commands run on a model of GX's three
// units (the register file and parser of gx_record.h; the transform unit here: matrices by index, the lights, the
// coordinate generators and their post matrices), each primitive drawn by wl/gxsoft with the state the registers
// hold (the TEV program from BP's stages, konsts and swap tables, the maps from their registers over the recorded
// memory, the TLUTs from a model of TMEM's loads, blending, depth, the alpha compare, culling, scissor, viewport,
// projection), EFB copies into the recorded memory (the frame's render targets, and the console picture's own copies,
// which the player's picture is taken from), clears and texture invalidations as GX does them. The picture made is
// compared with the console's ('P'/'Q'), pixel by pixel.
//
// What the player does not draw as GX does is counted by name (WL_GXF_APPROX_*: never skipped silently): gxsoft's own
// limits (indirect texturing, fog from the registers: gxsoft.h), what the high-level state gxsoft draws from cannot
// hold (a TEV register outside 0..255, a viewport's depth range), and what the recording itself does not hold right
// (a TLUT loaded before the frame, as an older recorder kept it). The dither, the logic op, the two alpha compares and
// the destination alpha go to gxsoft as the registers hold them (gxsoft models them now); their names stay,
// never counted, so that the numbers of the others do not move.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wl/base/base.h"
#include "wl/gxsoft/gxsoft.h"
#include "xbox/tools/gxfifo_vcache.h"

typedef enum {
    WL_GXF_APPROX_FOG,             // a draw with fog on (its registers not made into gxsoft's fog)
    WL_GXF_APPROX_INDIRECT,        // a draw with indirect stages (not drawn by gxsoft)
    WL_GXF_APPROX_LOGIC_OP,        // (not counted: gxsoft's BM_LOGIC)
    WL_GXF_APPROX_DITHER,          // (not counted: gxsoft dithers as GX.pdf 11.4)
    WL_GXF_APPROX_ALPHA_TWO,       // (not counted: gxsoft's two compares)
    WL_GXF_APPROX_TEV_REGISTER,    // a TEV colour register outside 0..255 at a draw (clamped)
    WL_GXF_APPROX_TEV_PREV,        // PREV's register not 0 at a draw (gxsoft starts PREV at 0)
    WL_GXF_APPROX_RAS_CHANNEL,     // a stage's colour channel a bump alpha (taken as zero)
    WL_GXF_APPROX_DEPTH_RANGE,     // a viewport's depth range not 0..1
    WL_GXF_APPROX_SCISSOR_OFFSET,  // a scissor box offset not 0
    WL_GXF_APPROX_TEXGEN_KIND,     // an emboss or colour coordinate generator (made as a regular one)
    WL_GXF_APPROX_SPECULAR,        // a light of specular attenuation (lit as GX's formula, not checked)
    WL_GXF_APPROX_TEX_FORMAT,      // a texture format gxsoft has none for (C14X2, Z formats): the map left empty
    WL_GXF_APPROX_TEX_MEMORY,      // a texture outside the recorded memory: the map left empty
    WL_GXF_APPROX_TEX_SIZE,        // a texture over 1024 texels a side
    WL_GXF_APPROX_COPY_FORMAT,     // an EFB copy's format gxsoft has none for: not copied
    WL_GXF_APPROX_COPY_HALF,       // an EFB copy with the box filter (copied whole: wrong size)
    WL_GXF_APPROX_CLEAR_SPLIT,     // a copy's clear with the colour and alpha updates unequal (both cleared)
    WL_GXF_APPROX_ZTEX,            // a Z texture other than a replace with Z24X8 (drawn without it)
    WL_GXF_APPROX_ZTEX_RESTORE,    // a Z24X8 replace drawn as gxsoft's depth restore of the texture's box
    WL_GXF_APPROX_LINE_WIDTH,      // lines or points (a pixel wide in gxsoft whatever their width)
    WL_GXF_APPROX_TEX_LOD_CLAMP,   // a map's LOD clamp, edge LOD or anisotropy (not modelled)
    // a colour-indexed map's TLUT from a 'T' record of its load's memory at the frame's start (a recorder before
    // 2026-10-30): the memory may hold something else by then (Halo: the bump maps' palette, CMPR blocks since)
    WL_GXF_APPROX_TLUT_MEMORY,
    WL_GXF_APPROX_TLUT_OTHER,      // ...from another recording's 'T' record (WlGxfOptions.tluts)
    WL_GXF_APPROX_TLUT_NONE,       // ...from TMEM no load wrote (zero)
    // a stage's map of another size than the setup unit's scale of the coordinate it reads (BP 0x30-0x3F: GX turns
    // the coordinate into texels by that scale, gxsoft by the map's size)
    WL_GXF_APPROX_SU_SCALE,
    WL_GXF_APPROXS
} WlGxfApprox;

const char *wl_gxf_approx_name(unsigned k);

typedef struct WlGxfOptions {
    // draws at most this many primitives (0: all), the picture then the EFB as they leave it
    uint32_t stop_after;
    // each primitive drawn: its number, the opcode, and gxsoft's account (may be NULL)
    void (*draw)(void *user, uint32_t index, uint8_t opcode, const WlGxSoftDraw *d);
    // a draw left out when this says so (numbered still: the console's player, gx_replay.h, numbers them so; may be
    // NULL)
    bool (*leave)(void *user, uint32_t index);
    // each primitive drawn, before it is drawn: a description of the state it is drawn with (the TEV's stages,
    // konsts and registers, the pixel engine, the maps, the channels and the first vertex as the transform unit
    // made it), several lines (may be NULL)
    void (*state)(void *user, uint32_t index, const char *text);
    void *user;
    // another recording's bytes (NULL: none) whose 'T' records are put in TMEM over this one's before the frame's
    // commands: TLUTs this recording holds only as their memory at the frame's start (an older recorder's), from a
    // recording of the same run that holds them right (an a10_opening.gxf: Halo's bump palette, loaded once)
    const uint8_t *tluts;
    size_t tluts_bytes;
    // GX's texture memory as a cache (gxfifo_tmem.h): WL_GXF_TMEM_OFF the maps read from memory as it is at each draw
    // (as before); _MODEL the cache modelled and its stale lines drawn (a line a draw read before, its memory written
    // since, no invalidation between: GX reads it from TMEM as it was); _CAPACITY the same with each region holding
    // no more than its size (least recently read lines evicted)
    uint8_t tmem;
    // the model's tags hold only the address's low bits (wl_gxf_tmem_tag_bits: a hypothesis; 0: whole addresses)
    uint8_t tmem_tag_bits;
    // each map a draw read with stale lines, or with lines whose memory was written since a draw last read them
    // (WL_GXF_TMEM_MODEL; may be NULL): the map, its texture's address, those lines of its lines
    void (*stale)(void *user, uint32_t index, unsigned map, uint32_t address, uint32_t stale, uint32_t rewritten,
                  uint32_t lines);
    // each texture invalidation (BP 0x66): the draw it comes before, its TMEM range (may be NULL)
    void (*invalidate)(void *user, uint32_t index, uint32_t tmem, uint32_t bytes);
    // GX's vertex cache (gxfifo_vcache.h): WL_GXF_VCACHE_OFF indexed attributes read from memory as it is at each draw
    // (as before); _COUNT the cache modelled, its stale lines counted, memory drawn; _MODEL its stale lines drawn (a
    // line a draw read before, its memory written since, no 0x48 between: GX reads it as it was). Sets and ways (0, 0:
    // GX's 8 KB, 32 x 8)
    uint8_t vcache;
    uint16_t vcache_sets, vcache_ways;
    // the model's tags hold only the address's low bits (wl_gxf_vcache_tag_bits: a hypothesis; 0: whole addresses)
    uint8_t vcache_tag_bits;
    // each indexed read that met a stale line (the model) or a line changed since its first read after the last
    // invalidation (the bound): the draw, the array (0-11, 12-15 an indexed XF load's), the index, the element's
    // address and bytes, the lines (may be NULL)
    void (*vcache_stale)(void *user, uint32_t index, unsigned array, uint32_t element, uint32_t address,
                         uint32_t bytes, uint32_t stale, uint32_t bound);
    // each 0x48: the draw it comes before (may be NULL)
    void (*vcache_invalidate)(void *user, uint32_t index);
} WlGxfOptions;

enum { WL_GXF_TMEM_OFF, WL_GXF_TMEM_MODEL, WL_GXF_TMEM_CAPACITY };
enum { WL_GXF_VCACHE_OFF, WL_GXF_VCACHE_COUNT, WL_GXF_VCACHE_MODEL };

typedef struct WlGxfResult {
    char info[1024]; // the 'I' text
    uint32_t records, command_bytes, memory_records, primitives, vertices, copies, clears, invalidates;
    uint32_t tlut_loads, lists, parse_bad, unknown_size;
    uint32_t approx[WL_GXF_APPROXS];
    bool ended;      // the 'E' record was there
    bool console;    // the console's picture was there
    // the pictures (RGBA8 rows, width x height): the player's (the console picture's copies as the player made
    // them, or the EFB at the end or at stop_after) and the console's; NULL when not made
    uint32_t width, height;
    uint8_t *player, *picture;
    // the console picture's state (wl/platform/gx_record.h's WL_GX_PICTURE_*): the recorder's flags and the player's
    // own look at its bands (copied, written, nothing past the copy, one width); any of WL_GX_PICTURE_SUSPECT: the
    // picture is not the frame as GX copied it. Bands found widened in place (read at the framebuffer's width, the
    // copy's columns taken: a console's menu.gxf)
    uint32_t console_flags, console_widened;
    // the compare (console present): pixels whose colour differs, the largest channel difference, the mean absolute
    // difference of the channels (r, g, b), the box of the differing pixels
    uint32_t differ, max_diff;
    double mean_diff;
    uint32_t box[4];
    // the texture cache's model (WlGxfOptions.tmem): draws and maps that read stale lines, lines read, resident,
    // stale, invalidated, evicted; TLUT loads into TMEM a cache region held lines in; draws whose maps' regions overlap
    uint32_t tmem_draws_stale, tmem_maps_stale, tmem_invalidates, tmem_tlut_into_cache, tmem_region_overlaps;
    uint64_t tmem_lines_read, tmem_lines_hit, tmem_lines_stale, tmem_lines_invalidated, tmem_lines_evicted;
    uint64_t tmem_lines_alias; // hits on another address's line (tmem_tag_bits)
    uint64_t tmem_lines_rewritten; // lines read again with other bytes (textures written within the frame)
    uint32_t tmem_maps_rewritten;
    char tmem_regions[512]; // the regions the maps used (wl_gxf_tmem_regions_text)
    // the vertex cache invalidations (0x48) and indexed XF loads played, and the vertex cache's model (vcache on)
    uint32_t vc_invalidates, xf_indexed_loads;
    WlGxfVcacheStats vcache;
} WlGxfResult;

// Plays a recording (the file's bytes). WL_ERR_FORMAT for a file that is not one. gxsoft is attached for the play
// and detached after.
WlResult wl_gxf_play(const uint8_t *file, size_t bytes, const WlGxfOptions *opt, WlGxfResult *out);
void wl_gxf_result_free(WlGxfResult *r);
