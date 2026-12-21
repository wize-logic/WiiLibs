// SPDX-License-Identifier: MIT
// The triangles GX's setup cannot colour right, found and cut on the processor (nv2a_clip.c).
//
// GX's rasterized colours are not the NV2A's. The NV2A iterates a vertex's colours for the perspective, as
// it does its texture coordinates (XDK 3911, "Ideally, all color iteration should be perspective correct in
// the same manner as the texture coordinate iteration", the pixel shader reference; D3DPRASTERCAPS_
// COLORPERSPECTIVE). GX runs them linearly across the screen ("the screen-space (non-perspective correct)
// interpolation used for the rasterized color components ... Only color is rasterized this way; texture
// coordinates are rasterized perspective-correct": GC Graphics Programmer's Guide, HW2 Errata 1.2 IV-1;
// HW1 Errata, "Rasterized color clipping bug"), and where its transform unit clips a polygon that straddles
// w = 0 it gives the clip point the colour that screen-space line has there, (v1 F w1 + v2 (1 - F) w2) /
// (w1 F + w2 (1 - F)), which past the eye (a w below 0) is an extrapolation: "A not-quite-gray polygon may
// suddenly become very colored" (HW2 errata 1.2, no fix: "There is no plan (no opportunity) to fix this
// bug"). Both draw a triangle near the eye whose colours differ as a wedge of the wrong colour: a shard. The
// SDK's workarounds are to tessellate (the first of the erratum's three), which this does on the processor
// for the vertices it makes: a triangle across w = 0 is clipped at GX's near plane here (z' >= -w', GX.pdf
// 5.2-5.3 p36-37: the plane GX clips at, so nothing is drawn that GX would not draw), each edge whose screen-space
// colour would stray more than WL_NV2A_CLIP_TOLERANCE from the perspective one is cut into pieces each within it
// (fewest pieces: long near the eye, where the colour changes little for a large change of w), and the polygon
// is sewn up across the depth, a strip from its nearest corner to its farthest. Each cut point's position and
// words are the edge's in clip space, so the texture coordinates and the depth GX iterates are unchanged (a
// sphere map's direction made from the edge's (s, t), as GX normalizes it per vertex: lerping the direction
// itself moved auto_01's sphere-mapped ring by 2000 pixels over 32). An edge's points depend on its ends alone,
// so the two triangles that share it are cut alike (no T-junctions).
//
// The geometry GX's own clipper gets wrong is cut here as well (WL_NV2A_CLIP_GEOMETRY, every draw whatever it
// writes; the GX conformance cases on the console, xbox/tests/gpu/gxconf.c): a triangle with a corner
// NaN or infinite is dropped (vertex_inf, vertex_nan: the console drew 2220 pixels of a streak to the screen's
// edge, wl/gxsoft nothing: a corner with no position has no right picture); one with a corner
// beyond the clipper's proven range, |x'| or |y'| above WL_NV2A_CLIP_HUGE_RATIO w or a coordinate above
// WL_NV2A_CLIP_HUGE (guard_huge, a corner at (1e20, 1e19) w: the console drew a band at the wrong slope,
// 6824 pixels where the triangle is not and 19015 missing; up to 1e7 w it clipped right, guard_x1e7), and
// one across GX's near plane (w = 0 among them: the clip point's colour extrapolated, HW2 errata 1.2, for
// the draws the colour cut leaves whole), are cut here to the near plane and inside the guard band
// (WL_NV2A_CLIP_GUARD_CUT w), so that GX never clips them itself. The cut takes the edges' clip-space
// points and nothing else (no colour pieces where the colour cut is off): it depends on the corners alone,
// so every pass over one surface that is cut is cut alike and the passes' depths agree. Beyond the guard
// band alone GX clips right (guard_x3 .. guard_x1e7, guard_y1e3, guard_cover, sliver: the same pixels but
// an edge's few) and is left to it: 9 in 10 of the triangles GX truly clips in the console's captures, none
// beyond 1e5 w.
//
// The other rules of GX's clipping hold for what it is sent and need nothing here: clipping on (GXInit; libogc's
// GX_Init), the guard band +-2 w beyond which GX truly clips, slow but right (GX.pdf 5.3 p36-37), the far
// plane kept clear by the depth scale (nv2a_gx.c), the viewport's origin never below 0 (man GXSetViewport),
// the XF stall bug's eight vertices after raster state (HW2 errata 1.4, GX_SetMisc's XF flush). Lines and
// points are left as they are (never clipped: GX.pdf 5.3).
//
// Use (nv2a_gx.c's made draws): wl_nv2a_clip_begin with the draw's form, then each batch of the draw's
// vertices in order through wl_nv2a_clip_scan (false: GX draws every triangle the batch completes right;
// the batch is sent as made), and from the first batch that has a triangle GX cannot draw right, that batch
// and the rest through wl_nv2a_clip_tail (the triangles they complete as a triangle list through `emit`,
// those GX cannot draw cut), then wl_nv2a_clip_end. The counts are kept with the cut off as well
// (wl_nv2a_clip_counts): nv2a_gx.c leaves a draw that writes the depth whole of the colour cut, and all with the
// switch "clipold"; the geometry's cut is every draw's but with the switch "guardclipold". A transform unit's draw
// by index (its positions in arrays GX reads) is looked at by wl_nv2a_clip_box and wl_nv2a_clip_position before
// it is sent: one with a corner to cut is sent through the processor instead.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "wl/platform/gx_direct.h"

// a made vertex's words, at most
enum { WL_NV2A_CLIP_WORDS = 20 };
// the triangle list's vertices handed to `emit` at a time, at most (a multiple of 3)
enum { WL_NV2A_CLIP_OUT = 96 };

// the points an edge is cut at, at most (nv2a_clip.c's edge_points)
enum { WL_NV2A_CLIP_EDGE_POINTS = 16 };
// a cut polygon's corners and its edges' points, at most (five corners after the near plane, nine after the
// geometry's six planes, each edge's points within the room left)
enum { WL_NV2A_CLIP_LOOP = 5 + 5 * WL_NV2A_CLIP_EDGE_POINTS };
// a sewn triangle's halvings, at most, and one (nv2a_clip.c's sewn)
enum { WL_NV2A_CLIP_LEVELS = 5 };

// how far GX's screen-space colour may stray from the perspective one, in 8-bit steps
#define WL_NV2A_CLIP_TOLERANCE 8.0f

// GX's clipper's proven range (guard_x1e7 right, guard_huge wrong; the console's captures reach 1e5 w
// and 1e3): a corner in front of the near plane with |x'| or |y'| above this times w, or any coordinate above
// WL_NV2A_CLIP_HUGE, is cut here (2^20, 2^24)
#define WL_NV2A_CLIP_HUGE_RATIO 1048576.0f
#define WL_NV2A_CLIP_HUGE 16777216.0f
// the guard band the geometry's cut keeps to (+-x' and y' within this times w: inside GX's 2 w, so that GX does
// not clip what was cut; beyond the viewport's 1 w, so that nothing seen is lost)
#define WL_NV2A_CLIP_GUARD_CUT 1.875f
// what the cut keeps of the depth's near end: z' + w at least this times w (depth 2^-18, 64 of the 24 bits), so
// that GX's own product of a cut point does not fall behind its near plane by a rounding and clip it again
#define WL_NV2A_CLIP_NEAR_INSET (1.0f / 262144.0f)

// what a draw's triangles are cut for (wl_nv2a_clip_begin's `cut`)
enum {
    WL_NV2A_CLIP_COLOURS = 1u << 0,  // the colours GX's screen-space interpolation gets wrong (the pieces)
    WL_NV2A_CLIP_GEOMETRY = 1u << 1  // the corners GX's clipper gets wrong: NaN, beyond its range, its near plane
};

// How GX takes a draw's made vertices.
typedef struct WlNv2aClipForm {
    // GX's clip space from the position's three words (x, y, z, 1): the projection times the position matrix
    float m[4][4];
    uint8_t prim;     // WlGxDirectPrim: triangles, a strip, a fan or quads (anything else is not cut)
    uint8_t words;    // a vertex's words (at most WL_NV2A_CLIP_WORDS)
    uint8_t color_at; // its first colour word (0xRRGGBBAA; every other word a float)
    uint8_t colors;   // its colour words
    // bit j: the three words at 3 + 3 j a sphere map's direction (WlGxDirectLayout.texcoords_sphere), from which
    // GX makes (s, t) at the vertex: a cut point's is the direction whose (s, t) are the edge's
    uint8_t spheres;
    // (clipfloatold: the guard's loops over vertices, vertices_clear, corners_make and wl_nv2a_clip_codes, load a
    // position's words as integers and move them to floats through the stack, as before; else each is one float
    // load, the same bits)
    bool float_old;
} WlNv2aClipForm;

typedef struct WlNv2aClipCounts {
    uint32_t draws;            // draws looked at
    uint32_t triangles;        // triangles looked at
    uint32_t quick_triangles;  // ...of them passed by their corners alone (the geometry's cut alone: corners_clear),
                               // their colours' and the guard band's cases not counted
    uint32_t straddling;       // ...across w = 0 with colours that differ (HW2 errata 1.2)
    uint32_t affine;           // ...in front of the eye, their colours off by more than the tolerance on GX
    uint32_t guard;            // ...truly clipped by GX (beyond the guard band or the near plane: slow, right)
    uint32_t cut_draws;        // draws whose rest went through the processor
    uint32_t cut_triangles;    // triangles cut there
    uint32_t sent_triangles;   // triangles sent for them (the rest of a cut draw's triangles sent as they were)
    uint32_t uncut_draws;      // draws with a triangle GX cannot draw right, left as they were (not to be cut)
    uint32_t padded_vertices;  // vertices sent to close a primitive begun before the cut (wl_nv2a_clip_scan)
    uint32_t deepest;          // the most times a sewn triangle was halved
    // the geometry (WL_NV2A_CLIP_GEOMETRY; counted with it off as well)
    uint32_t nonfinite;        // triangles looked at with a corner NaN or infinite (dropped)
    uint32_t near;             // ...across GX's near plane, not rejected whole
    uint32_t huge;             // ...with a corner beyond the clipper's proven range
    uint32_t geometry_draws;   // draws whose rest went through the processor for their geometry (of cut_draws)
    uint32_t geometry_cut;     // triangles cut for their geometry (of cut_triangles)
    uint32_t dropped;          // triangles not sent (a corner NaN or infinite)
    uint32_t xf_draws;         // the transform unit's draws by index looked at (wl_nv2a_clip_box)
    uint32_t xf_boxed;         // ...clear by their box alone
    uint32_t xf_cornered;      // ...clear by their positions one by one (wl_nv2a_clip_position)
    uint32_t xf_sent;          // ...with a triangle to cut: sent through the processor
    uint32_t xf_sent_vertices; // ...their vertices
    uint32_t tail_triangles;   // triangles through the processor (wl_nv2a_clip_tail: cut or sent as they were)
    uint32_t resumed_triangles; // ...of the tail's batches with none to cut, sent as primitives of their own
} WlNv2aClipCounts;

// a triangle list's vertices for GX (`n` of them, a multiple of 3, each `form.words` words)
typedef void (*WlNv2aClipEmit)(void *user, const uint32_t *const *vertices, unsigned n);
// a primitive of the draw's own kind (form.prim) for GX, `n` vertices (wl_nv2a_clip_runs)
typedef void (*WlNv2aClipEmitRun)(void *user, const uint32_t *const *vertices, unsigned n);
// a run's vertices, at most (a batch and the vertices carried into it)
enum { WL_NV2A_CLIP_RUN = 260 };

typedef struct WlNv2aClip {
    WlNv2aClipForm form;
    WlNv2aClipEmit emit;
    WlNv2aClipEmitRun emit_run; // (NULL: the tail all lists)
    void *user;
    uint8_t cut; // WL_NV2A_CLIP_COLOURS, WL_NV2A_CLIP_GEOMETRY: what the triangles found are cut for (none: counted)
    bool tail;   // the rest of the draw goes through the processor
    bool found;  // the draw had a triangle GX cannot colour right (counted in uncut_draws when not cut)
    bool pieces; // the triangle being cut: its edges cut in pieces for their colours (nv2a_clip.c's triangle_cut)
    uint32_t seen; // the draw's vertices handed in
    bool corners_old;   // (cornersfastold: corners_clear's vertices each through clip_of and corner_case, as before)
    bool case_old;      // (casefastold: the triangles' cases each by wl_nv2a_clip_case, as before)
    bool batch_clear;   // (the batch handed in found clear by its corners)
    bool carried_clear; // (the vertices carried into the next batch, c->last and the apex, all clear)
    // (casefast: the batch's corners in GX's clip space, from its first vertex - 3, and their corner cases; a fan's first)
    float corner[WL_NV2A_CLIP_RUN][4];
    uint8_t corner_kind[WL_NV2A_CLIP_RUN], corner_bits[WL_NV2A_CLIP_RUN];
    float apex_corner[4];
    uint8_t apex_kind, apex_bits;
    // the last vertices handed in (by their number & 3) and a fan's first
    uint32_t last[4][WL_NV2A_CLIP_WORDS];
    uint32_t apex[WL_NV2A_CLIP_WORDS];
    // the polygon being sewn (level 0: its corners and its edges' points, in turn), and an edge's points at each
    // halving of a sewn triangle (nv2a_clip.c's sew, sewn)
    uint32_t loop[WL_NV2A_CLIP_LEVELS][WL_NV2A_CLIP_LOOP][WL_NV2A_CLIP_WORDS];
    // the list being filled
    uint32_t out[WL_NV2A_CLIP_OUT][WL_NV2A_CLIP_WORDS];
    const uint32_t *out_list[WL_NV2A_CLIP_OUT];
    unsigned out_n;
    WlNv2aClipCounts counts;
} WlNv2aClip;

// A draw begins: `cut` (WL_NV2A_CLIP_COLOURS, WL_NV2A_CLIP_GEOMETRY) what its triangles are cut for, 0 counts
// them alone.
void wl_nv2a_clip_begin(WlNv2aClip *c, const WlNv2aClipForm *form, unsigned cut, WlNv2aClipEmit emit, void *user);
// The next `n` vertices of the draw, as GX is to be sent them (before they are): whether a triangle they
// complete is one to cut for what `cut` names (then they and the rest go to wl_nv2a_clip_tail; the caller
// closes the primitive it began with copies of the last vertex it sent). Otherwise they are taken in.
bool wl_nv2a_clip_scan(WlNv2aClip *c, const uint32_t *const *v, unsigned n);
// The next `n` vertices, through the processor: the triangles they complete into the list, cut where GX
// cannot draw them right; with wl_nv2a_clip_runs and the geometry's cut, a batch with no triangle to cut sent
// whole as a primitive of its own (its triangles' vertices from the batch before carried in).
void wl_nv2a_clip_tail(WlNv2aClip *c, const uint32_t *const *v, unsigned n);
// The tail's batches with nothing to cut sent as primitives through `emit` (after wl_nv2a_clip_begin, which
// sets none).
void wl_nv2a_clip_runs(WlNv2aClip *c, WlNv2aClipEmitRun emit);
// The draw's end: the list's last vertices to `emit`.
void wl_nv2a_clip_end(WlNv2aClip *c);

// The counts since the start (all draws' clips: the one each backend keeps, summed by the caller).
const WlNv2aClipCounts *wl_nv2a_clip_counts(const WlNv2aClip *c);

// One triangle's case, for tests and checkers: bits WL_NV2A_CLIP_CASE_*.
enum {
    WL_NV2A_CLIP_CASE_STRADDLING = 1u << 0, // across w = 0, colours that differ, not rejected whole
    WL_NV2A_CLIP_CASE_AFFINE = 1u << 1,     // in front of the eye, GX's colours off by more than the tolerance
    WL_NV2A_CLIP_CASE_GUARD = 1u << 2,      // GX clips it truly (beyond +-2 w, behind the near plane)
    WL_NV2A_CLIP_CASE_REJECTED = 1u << 3,   // outside one plane whole: GX draws nothing
    WL_NV2A_CLIP_CASE_NONFINITE = 1u << 4,  // a corner NaN or infinite (alone: no other bit)
    WL_NV2A_CLIP_CASE_NEAR = 1u << 5,       // across GX's near plane (z' < -w at a corner, w = 0 or below among them)
    WL_NV2A_CLIP_CASE_HUGE = 1u << 6        // a corner beyond the clipper's proven range (WL_NV2A_CLIP_HUGE_RATIO)
};
// the cases the geometry's cut takes
#define WL_NV2A_CLIP_CASES_GEOMETRY (WL_NV2A_CLIP_CASE_NONFINITE | WL_NV2A_CLIP_CASE_NEAR | WL_NV2A_CLIP_CASE_HUGE)
unsigned wl_nv2a_clip_case(const WlNv2aClipForm *form, const uint32_t *a, const uint32_t *b, const uint32_t *c);

// A position (x, y, z, 1) through the form's matrix: WL_NV2A_CLIP_CASE_NONFINITE, _NEAR or _HUGE as a corner
// (0: none of them).
unsigned wl_nv2a_clip_position(const WlNv2aClipForm *form, const float p[3]);
// Whether every position within the box lo .. hi (each axis) is clear of the geometry's cases: the cases'
// planes are linear in the position, so its eight corners decide (false also for a box NaN or infinite).
bool wl_nv2a_clip_box(const WlNv2aClipForm *form, const float lo[3], const float hi[3]);

// A corner's code, to decide its triangles' geometry from their corners' codes alone (wl_nv2a_clip_codes_cut):
// the planes of GX's clip volume it is outside (bits 0..5), whether it is a corner to cut (_NEAR or _HUGE), and
// whether it is NaN or infinite. A vertex's words as wl_nv2a_clip_case reads them.
enum {
    WL_NV2A_CLIP_CODE_PLANES = 0x3Fu,
    WL_NV2A_CLIP_CODE_CASE = 0x40u,
    WL_NV2A_CLIP_CODE_NONFINITE = 0x80u
};
uint8_t wl_nv2a_clip_code(const WlNv2aClipForm *form, const uint32_t *v);
// wl_nv2a_clip_code of n positions (three big-endian floats an element), elements[i] (NULL: i), into code[element]:
// the codes ORed (codefast: the form's matrix loaded once, a clear corner by its folded test)
uint32_t wl_nv2a_clip_codes(const WlNv2aClipForm *form, const uint8_t *positions, const uint16_t *elements, uint32_t n,
                            uint8_t *code);
// Whether a triangle whose corners have the codes a, b and c has a case the geometry's cut takes: the same as
// wl_nv2a_clip_case(...) & WL_NV2A_CLIP_CASES_GEOMETRY (a corner NaN or infinite; else a corner to cut, unless the
// triangle is outside one plane whole).
static inline bool wl_nv2a_clip_codes_cut(uint8_t a, uint8_t b, uint8_t c) {
    unsigned any = (unsigned)a | b | c;

    return (any & WL_NV2A_CLIP_CODE_NONFINITE) != 0 ||
           ((any & WL_NV2A_CLIP_CODE_CASE) != 0 && ((unsigned)a & b & c & WL_NV2A_CLIP_CODE_PLANES) == 0);
}
