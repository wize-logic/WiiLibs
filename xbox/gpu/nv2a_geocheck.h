// SPDX-License-Identifier: MIT
// The geometry proved on the console (nv2a_geocheck.c): each draw's vertices checked against the NV2A's
// rules and against a second conversion, each fault counted by kind with its first cases in the log and a
// summary every 10 s (wl_nv2a_geocheck_status), so that "broken geometry" and "polygon shards" are found from
// the counts. On by default and sampled to stay on: the switch "nogeocheck" (a file in the title folder;
// WL_XB_NOGEOCHECK on the host and in the replay) turns it off; WL_XB_GEOCHECK=<n> samples one in n.
//
// What is checked, and where:
//  - the begin/end rules (nv2a_kelvin.c, every begin/end): a primitive the NV2A has not, a begin inside a
//    begin, vertices outside any begin/end, two kinds of vertices in one, fewer vertices than one
//    primitive, vertices left over the last whole one (TRIANGLES 3n, QUADS 4n, LINES 2n, QUAD_STRIP 2n);
//  - every index within the draw's least .. greatest and each array's elements within its vertex DMA's
//    limit and guest RAM (wl_nv2a_geocheck_draw: the arrays on every draw that reads them, the indices
//    sampled);
//  - the constants the vertex program reads (and the fixed function's composite matrix) for NaN, infinity
//    and values beyond 2^64 when they change (sampled);
//  - sampled vertices fetched by a decoder of this file's own (a second conversion of the guest's bytes)
//    and run through the program: inputs and outputs NaN or infinite, and the position in front of the eye
//    placed beyond WL_NV2A_GEO_FAR_NDC of the viewport (a shard's corner), beyond GX's guard band (2) or
//    behind the eye;
//  - the made vertices (nv2a_gx.c's made_geocheck, sampled batches): a vertex's words as GX reads them
//    against the same vertex made again from that second conversion, and every position word of the batch
//    for NaN, infinity, a screen place beyond WL_NV2A_GEO_FAR_PIXELS (a perspective draw's beyond 2^64); a
//    draw GX's transform unit makes sends its inputs as they are: its words against the second conversion's
//    inputs, and what the unit's matrices make of them against the program's coordinates and colours;
//  - the kept vertex arrays (nv2a_vcache.c, sampled lookups): elements of the array GX reads against the
//    guest's bytes converted again.
// Cost: the begin/end and array checks a few compares a draw; the rest one in `every` (64) draws, batches
// and lookups (README "Proving the geometry": instructions measured).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "xbox/gpu/nv2a_kelvin.h"

typedef struct WlNv2aPipeline WlNv2aPipeline;

typedef enum {
    WL_NV2A_GEO_PRIM_UNKNOWN,  // a begin of a primitive above POLYGON: its vertices dropped
    WL_NV2A_GEO_PRIM_NESTED,   // a begin inside a begin: the first ended there
    WL_NV2A_GEO_PRIM_OUTSIDE,  // vertices outside any begin/end: dropped
    WL_NV2A_GEO_PRIM_MIXED,    // two kinds of vertices (arrays, inline, immediate) in one begin/end
    WL_NV2A_GEO_PRIM_SHORT,    // a begin/end of fewer vertices than its primitive's first: nothing drawn
    WL_NV2A_GEO_PRIM_PARTIAL,  // vertices left over the last whole primitive: not drawn
    WL_NV2A_GEO_INDEX_BOUNDS,  // an index outside the draw's least .. greatest (what the fetch takes from)
    WL_NV2A_GEO_ARRAY_LIMIT,   // an array's elements past its vertex DMA's limit
    WL_NV2A_GEO_ARRAY_MISSING, // an enabled array outside guest RAM: its current value read instead
    WL_NV2A_GEO_CONSTANT,      // a constant the program reads (or the composite matrix) NaN, infinite or beyond 2^64
    WL_NV2A_GEO_INPUT,         // an input register NaN or infinite (the guest's arrays)
    WL_NV2A_GEO_OUTPUT,        // a program output NaN or infinite (position, colours, coordinates, fog)
    WL_NV2A_GEO_FAR,           // a screen-space position beyond WL_NV2A_GEO_FAR_NDC half viewports (drawn there)
    WL_NV2A_GEO_MADE,          // a made vertex's words, as GX reads them, not the second conversion's
    WL_NV2A_GEO_MADE_POSITION, // a made position word NaN, infinite or beyond WL_NV2A_GEO_FAR_PIXELS
    WL_NV2A_GEO_VCACHE,        // a kept array's element not the guest's bytes converted again
    WL_NV2A_GEO_MADE_XF,       // a transform-unit vertex's coordinates or colours, as GX's transform unit makes
                               // them from the words sent, not the program's
    WL_NV2A_GEO_KINDS
} WlNv2aGeoKind;

enum {
    WL_NV2A_GEO_EVERY = 64,  // one in this many draws, batches and lookups sampled (WL_XB_GEOCHECK)
    WL_NV2A_GEO_FIRST = 4,   // the first cases of each kind logged
    WL_NV2A_GEO_VERTICES = 3 // vertices run again in a sampled draw (its first, last and one between)
};
// a position in front of the eye beyond this many half viewports from its middle (|x / w| or |y / w| in clip
// space): GX's guard band is 2 (RVL SDK GX.pdf 5.3 p37), and a vertex this far is a shard's corner
#define WL_NV2A_GEO_FAR_NDC 64.0f
// a made position (pixels, divided by w for a perspective draw) beyond this: a shard as GX draws it
#define WL_NV2A_GEO_FAR_PIXELS 32768.0f
// a constant's magnitude beyond this is called huge (2^64, where the NV2A's rcc clamps)
#define WL_NV2A_GEO_HUGE 1.8446744e19f

typedef struct WlNv2aGeoCounts {
    uint32_t faults[WL_NV2A_GEO_KINDS]; // since the start (or wl_nv2a_geocheck_reset)
    uint32_t window[WL_NV2A_GEO_KINDS]; // since the last wl_nv2a_geocheck_status
    // what was looked at (since the start)
    uint32_t draws, sampled_draws, vertices_run, made_compared, made_skipped, made_positions, vcache_compared,
        constant_checks, index_checks;
    // of made_compared, the vertices of draws all of them GX's transform unit's (their inputs sent as they are)
    uint32_t made_xf_compared;
    // of constant_checks, those of a program reading by a0 whose a0 range was bounded (the rows it reaches
    // checked: wl_xbox_vsh_a0_range) or not (every row checked, NaN and infinity alone)
    uint32_t a0_bounded, a0_unbounded;
    // the clip-space positions of the vertices run (sent homogeneous: GX clips them as the NV2A does, no
    // fault): beyond GX's guard band (2, RVL SDK GX.pdf 5.3 p37: clipped, slow), behind the eye (w <= 0), the
    // sampled draws whose vertices lie on both sides of w = 0
    uint32_t beyond_guard, behind, straddling;
} WlNv2aGeoCounts;

// on (the default) or off, one in `every` sampled (0: WL_NV2A_GEO_EVERY); the counts zeroed
void wl_nv2a_geocheck_reset(bool on, unsigned every);
// the title folder's switch (a file "nogeocheck": off)
void wl_nv2a_geocheck_switches(const char *title_dir);
bool wl_nv2a_geocheck_on(void);
void wl_nv2a_geocheck_counts(WlNv2aGeoCounts *out);
// the summary into the log (every 10 s: xbox/runtime/nv2a_adapter.c), the window's counts zeroed
void wl_nv2a_geocheck_status(void);
// the summary as one line of text (the replay's), its length (snprintf's)
int wl_nv2a_geocheck_text(char *text, unsigned long size, bool window);
const char *wl_nv2a_geocheck_kind_name(WlNv2aGeoKind kind);

// a fault: counted, and among a kind's first WL_NV2A_GEO_FIRST logged with the draw, the vertex and what
// was found (printf's format; formatted only then)
void wl_nv2a_geocheck_fault(WlNv2aGeoKind kind, uint32_t draw, uint32_t vertex, const char *format, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 4, 5)))
#endif
    ;

// whether this one of a sampled sequence is checked (one in `every`): `counter` the sequence's own
extern bool wl_nv2a_geo_on;
extern unsigned wl_nv2a_geo_every;
static inline bool wl_nv2a_geocheck_sample(uint32_t *counter) {
    if (!wl_nv2a_geo_on || ++*counter < wl_nv2a_geo_every) {
        return false;
    }
    *counter = 0;
    return true;
}

// The backend's draw, its program found (wl_nv2a_pipeline_begin; p NULL: the program's checks left out): the
// arrays against their limits, the indices (sampled), the constants when they changed (sampled), and sampled
// vertices fetched again and run through the program.
void wl_nv2a_geocheck_draw(WlNv2aPipeline *p, const WlNv2aKelvin *k, const WlNv2aDraw *draw);
// vertex `vertex` of a draw as the program's input registers, by this file's own decoder of the guest's bytes
// (the second conversion: the NV2A's formats as the XDK states them, written apart from the fetch)
void wl_nv2a_geocheck_fetch(const WlNv2aDraw *draw, const WlNv2aKelvin *k, uint32_t vertex,
                            float inputs[WL_NV2A_ATTRIBS][4]);
// one attribute decoded the same way
void wl_nv2a_geocheck_decode(uint8_t type, uint8_t size, const uint8_t *data, float out[4]);
// whether two words of a made vertex are the same within what the Wii's fused forms change (paired singles'
// fused multiply-adds): equal, both floats within 1/1000 relative, or a colour's every byte within 2
bool wl_nv2a_geocheck_words_near(uint32_t a, uint32_t b);
// a made position (its three words as GX reads them; perspective: x w, y w, -w) checked: false and a
// WL_NV2A_GEO_MADE_POSITION fault when NaN, infinite or beyond WL_NV2A_GEO_FAR_PIXELS in front of the eye
bool wl_nv2a_geocheck_made_position(uint32_t draw, uint32_t vertex, const uint32_t words[3], bool perspective,
                                    bool model_space);

// what nv2a_gx.c's made_geocheck and nv2a_vcache.c's check compared (and could not compare), counted
void wl_nv2a_geocheck_compared(unsigned made, unsigned skipped, unsigned arrays);
// of those made, the ones of a draw GX's transform unit makes (their inputs sent and the unit's matrices modelled)
void wl_nv2a_geocheck_compared_xf(unsigned made);

// (a test's seam: called with a sampled batch's made vertex words before they are compared, NULL in a title)
extern void (*wl_nv2a_geocheck_made_hook)(uint32_t *words, unsigned count);
