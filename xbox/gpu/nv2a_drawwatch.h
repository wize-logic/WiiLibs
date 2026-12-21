// SPDX-License-Identifier: MIT
// The draw watch (nv2a_drawwatch.c): cheap checks on EVERY draw, where the geometry check (nv2a_geocheck.h) runs one
// draw in 64 again through the program. Of each draw's positions as GX gets them (nv2a_gx.c's hooks):
//  - the processor's vertices (the made words: x w, y w, -w in pixels for a perspective draw, else pixels), every
//    one; a draw whose position GX's transform unit makes from the words sent (model space), every one through the
//    position matrix the unit was given (xf.position: into the same space);
//  - a transform-unit draw by index (its positions in the kept arrays), WL_NV2A_DW_SAMPLES of them (its first,
//    last and between) through that matrix;
// counted: NaN or infinite (a fault, WL_NV2A_DW_NONFINITE), beyond WL_NV2A_GEO_FAR_PIXELS (a shard as GX draws it:
// a fault, WL_NV2A_DW_FAR), a batch whose box reaches beyond GX's guard band (half a surface past its edges: RVL SDK GX.pdf 5.3 p37, clipped
// and slow, counted alone), behind the eye (w <= 0: GX clips it, counted alone); and the draw's box on the screen.
// Each frame's draws are kept by their identity (the primitive, the vertices, the vertex program, the textures'
// addresses and formats, and the how-many-th of those alike in the frame) with their boxes; at each present the
// frame before is compared with the frames either side of it:
//  - a draw still in those two (its box within WL_NV2A_DW_STILL pixels) whose box in the middle one stands
//    WL_NV2A_DW_JUMP pixels or more off theirs: a fault, WL_NV2A_DW_JUMP (an ammo digit drawn 26 pixels left
//    for one frame; a polygon shard of a still draw), unless another draw alike has that box in the middle frame
//    (the order of two alike changed: counted);
//  - a draw still in those two and not drawn at all in the middle one: a fault, WL_NV2A_DW_GAP, when at most
//    WL_NV2A_DW_GAP_MAX of the frame's still draws are missing (more is a frame drawn otherwise: counted alone);
// and each frame's occlusion queries (wl_nv2a_drawwatch_query: their boxes' centres, areas and answers) matched with
// those either side (centres within WL_NV2A_DW_QUERY_PX, areas within a factor 2): one answered 0 between two seen is
// a query drop, counted, its first WL_NV2A_DW_FIRST in the log, and a draw gap in a frame with one says so (the gaps
// lined up with the answers: a title that scales a flare by its query, as Halo, drops it for that frame);
// the faults told to the checkers' listener (fault_note.h: WL_FAULT_DRAW), so the flight recorder, the automatic sets
// and the flight video (xbox/runtime/flightvideo.h) see them; each kind's first WL_NV2A_DW_FIRST cases in the log
// and a status line every 10 s (wl_nv2a_drawwatch_status). On by default: the switch "nodrawwatch" (a file in the
// title folder, WL_XB_NODRAWWATCH on the host) turns it off: no memory, each hook one load and a branch. Memory
// WL_NV2A_DW_FRAMES frames of WL_NV2A_DW_DRAWS draws (20 bytes each), their index and WL_NV2A_DW_QUERIES
// queries (12 bytes each): 111 KB.
// Sampled by default (since 2026-10-30: a stream run looked at 1.5e9 vertices, 38,000 a frame, 85% of them
// model-space words through the matrix): a batch's vertices WL_NV2A_DW_SAMPLES of them, its first, its last and
// evenly between (the same ones every frame for a batch of the same size, so a still draw's box stays still), the
// rest counted as not looked at; a draw's box is its samples', a shard between them unseen. The switch
// "drawwatchfull" (WL_XB_DRAWWATCHFULL on the host) looks at every vertex, as before (wl_nv2a_drawwatch_every).
// Cost on ppc-be (xbox/README.md's "nodrawwatch" row, bench_nv2a_drawwatch): see there.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "xbox/gpu/nv2a_texcache.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WL_NV2A_DW_NONFINITE, // a position NaN or infinite as GX gets it (or as its matrix makes it)
    WL_NV2A_DW_FAR,       // a position beyond WL_NV2A_GEO_FAR_PIXELS in front of the eye (a shard)
    WL_NV2A_DW_JUMP,      // a still draw's box out of place for one frame
    WL_NV2A_DW_GAP,       // a still draw not drawn for one frame
    WL_NV2A_DW_KINDS
} WlNv2aDrawwatchKind;

enum {
    WL_NV2A_DW_SAMPLES = 8,   // a transform-unit draw by index, and a batch while sampled: its positions looked at
    WL_NV2A_DW_FRAMES = 3,    // frames kept (the middle one compared with those either side)
    WL_NV2A_DW_DRAWS = 1536,  // draws kept a frame (a console run: 1183 at most)
    WL_NV2A_DW_INDEX = 2048,  // their index's slots (a power of two)
    WL_NV2A_DW_OCCUR = 16,    // draws alike in a frame told apart (the rest not kept)
    WL_NV2A_DW_STILL = 2,     // pixels: a draw's box in two frames this close is still
    WL_NV2A_DW_JUMP_PX = 8,   // pixels: a still draw's box this far off in the frame between is a jump
    WL_NV2A_DW_GAP_MAX = 4,   // still draws missing in one frame: more is a frame drawn otherwise
    WL_NV2A_DW_QUERIES = 256, // occlusion queries kept a frame (a console run: 265 in two frames at most)
    WL_NV2A_DW_QUERY_PX = 8,  // pixels: a query's centre this close in the next frame is the same query
    WL_NV2A_DW_FIRST = 4      // each kind's first cases logged
};

typedef struct WlNv2aDrawwatchCounts {
    uint32_t faults[WL_NV2A_DW_KINDS];
    uint32_t draws, unkept;           // draws begun; not kept (beyond WL_NV2A_DW_DRAWS or WL_NV2A_DW_OCCUR alike)
    uint32_t made, model, sampled;    // vertices looked at: made words, model-space words, sampled from the arrays
    uint32_t unseen;                  // a batch's vertices not looked at (sampled: wl_nv2a_drawwatch_every false)
    uint32_t nonfinite, far, behind;  // of them
    uint32_t guard;                   // batches whose box reaches beyond GX's guard band
    uint32_t nonfinite_draws, far_draws;
    uint32_t frames, compared, still;  // frames compared, their draws matched in both neighbours, still of those
    uint32_t moved;                    // matched and moving draws out of place for one frame (camera turns: counted)
    uint32_t reordered;                // still draws out of place whose box another alike has (their order changed)
    uint32_t boxless;                  // still draws drawn in the middle frame with no box (hidden, stood in)
    uint32_t mass_gaps;                // frames with more than WL_NV2A_DW_GAP_MAX still draws missing
    uint32_t queries, queries_unkept;  // occlusion queries kept (wl_nv2a_drawwatch_query); not (beyond WL_NV2A_DW_QUERIES)
    uint32_t queries_matched;          // ...of a middle frame, matched in the frames either side and seen in both
    uint32_t query_drops;              // ...of those answered 0 in the middle frame
    uint32_t gaps_dropped;             // draw gaps (faults) in a frame with a query drop
    uint32_t alternated;               // still draws missing in the middle frame, their shape and box drawn there with
                                       // other textures (a draw taking turns between textures: not a gap)
} WlNv2aDrawwatchCounts;

// on (taking its memory) or off (giving it back); the counts zeroed. Sampled unless wl_nv2a_drawwatch_every is set
// (before or after: read at each batch).
void wl_nv2a_drawwatch_start(bool on);
extern bool wl_nv2a_drawwatch_on;
// every vertex of each batch looked at ("drawwatchfull"); false (the default): WL_NV2A_DW_SAMPLES of them
extern bool wl_nv2a_drawwatch_every;
void wl_nv2a_drawwatch_counts(WlNv2aDrawwatchCounts *out);
// the status line into the log (every 10 s: xbox/runtime/nv2a_adapter.c)
void wl_nv2a_drawwatch_status(void);
int wl_nv2a_drawwatch_text(char *text, unsigned long size);
const char *wl_nv2a_drawwatch_kind_name(WlNv2aDrawwatchKind kind);

// ---- the hooks (nv2a_gx.c) ----
// A draw begins (after its binds): its serial, its identity's parts, the surface's size in pixels. The last
// draw's box is kept.
void wl_nv2a_drawwatch_draw(uint32_t serial, uint8_t primitive, uint32_t count, uint32_t vsh,
                            const WlNv2aTexEntry *const *entries, uint32_t view_w, uint32_t view_h);
// An occlusion query answered in the frame being drawn: its box's centre (pixels), its area (pixels) and its count
void wl_nv2a_drawwatch_query(float cx, float cy, float area, uint32_t count);
// A present: the last draw kept, the frame before compared with its neighbours, the next frame begun.
void wl_nv2a_drawwatch_frame(void);
// A transform-unit draw by index: `positions` its position array (three big-endian floats an element, element
// indices[v] - base), `model` the unit's position matrix, `perspective` the projection's
void wl_nv2a_drawwatch_indexed(const void *positions, const uint32_t *indices, uint32_t base, uint32_t count,
                               const float (*model)[4], bool perspective);

// a batch's positions (made words, or model-space words through `model`)
typedef struct WlNv2aDrawwatchAcc {
    const float (*model)[4];
    float persp;                  // 1: a perspective draw's words (x w, y w, -w); 0: pixels
    float far, gx0, gx1, gy0, gy1; // the far limit, the guard band (pixels)
    float x0, y0, x1, y1;         // the box (pixels)
    uint32_t n, nonfinite, far_n, behind;
    uint32_t bad[3];              // the first nonfinite or far vertex's words (after the matrix)
    bool bad_any;
} WlNv2aDrawwatchAcc;
void wl_nv2a_drawwatch_acc_begin(WlNv2aDrawwatchAcc *a, bool perspective, const float (*model)[4]);
void wl_nv2a_drawwatch_acc_end(const WlNv2aDrawwatchAcc *a, bool sampled);
void wl_nv2a_drawwatch_acc_bad(WlNv2aDrawwatchAcc *a, float x, float y, float z);

static inline float wl_nv2a_dw_float(uint32_t word) {
    float f;
    memcpy(&f, &word, sizeof f);
    return f;
}

// one vertex's position (x, y, z as GX gets them, or model space through a->model)
static inline void wl_nv2a_drawwatch_point(WlNv2aDrawwatchAcc *a, float x, float y, float z) {
    if (a->model != NULL) {
        const float (*m)[4] = a->model;
        float tx = m[0][0] * x + m[0][1] * y + m[0][2] * z + m[0][3];
        float ty = m[1][0] * x + m[1][1] * y + m[1][2] * z + m[1][3];
        float tz = m[2][0] * x + m[2][1] * y + m[2][2] * z + m[2][3];
        x = tx;
        y = ty;
        z = tz;
    }
    a->n++;
    // (a perspective draw's w is -z; a NaN or an infinity fails every compare below)
    float w = a->persp != 0.0f ? -z : 1.0f;
    float ax = x < 0.0f ? -x : x, ay = y < 0.0f ? -y : y, az = z < 0.0f ? -z : z;
    if (!(ax <= 3.4e38f && ay <= 3.4e38f && az <= 3.4e38f)) {
        a->nonfinite++;
        wl_nv2a_drawwatch_acc_bad(a, x, y, z);
        return;
    }
    if (!(w > 0.0f)) {
        a->behind++;
        return;
    }
    float lim = a->far * w;
    if (!(ax <= lim && ay <= lim)) {
        a->far_n++;
        wl_nv2a_drawwatch_acc_bad(a, x, y, z);
        return;
    }
    // (the box in pixels: a division only where a bound moves)
    if (x < a->x0 * w) {
        a->x0 = x / w;
    }
    if (x > a->x1 * w) {
        a->x1 = x / w;
    }
    if (y < a->y0 * w) {
        a->y0 = y / w;
    }
    if (y > a->y1 * w) {
        a->y1 = y / w;
    }
}

static inline void wl_nv2a_drawwatch_words(WlNv2aDrawwatchAcc *a, const uint32_t *w) {
    wl_nv2a_drawwatch_point(a, wl_nv2a_dw_float(w[0]), wl_nv2a_dw_float(w[1]), wl_nv2a_dw_float(w[2]));
}

// nv2a_gx.c's batch hook, one line: `n` vertices, vertex v_'s words the expression `words_of_v` (of v_)
// (the words' places gathered, WL_NV2A_DW_CHUNK at a time, for wl_nv2a_drawwatch_batch's loop, which keeps the box
// and the counts in registers). Sampled (wl_nv2a_drawwatch_every false): every step_-th vertex and the last, at most
// WL_NV2A_DW_SAMPLES + 1, `words_of_v` evaluated for those alone; `unseen` the batch's others, counted.
#define WL_NV2A_DW_CHUNK 128u
void wl_nv2a_drawwatch_batch(const uint32_t *const *words, uint32_t n, uint32_t unseen, bool perspective,
                             const float (*model)[4]);
static inline uint32_t wl_nv2a_drawwatch_step(uint32_t n) {
    return wl_nv2a_drawwatch_every || n <= WL_NV2A_DW_SAMPLES ? 1u : (n + WL_NV2A_DW_SAMPLES - 1u) / WL_NV2A_DW_SAMPLES;
}
#define WL_NV2A_DRAWWATCH_BATCH(n, words_of_v, perspective, model)                                                    \
    do {                                                                                                              \
        if (wl_nv2a_drawwatch_on) {                                                                                   \
            const uint32_t *p_[WL_NV2A_DW_CHUNK];                                                                     \
            uint32_t n_ = (uint32_t)(n), k_ = 0, seen_ = 0, step_ = wl_nv2a_drawwatch_step(n_), v_ = 0;              \
            while (v_ < n_) {                                                                                         \
                p_[k_++] = (words_of_v);                                                                              \
                uint32_t next_ = v_ + step_;                                                                          \
                next_ = next_ >= n_ && v_ + 1u < n_ ? n_ - 1u : next_; /* (the batch's last looked at too) */         \
                if (k_ == WL_NV2A_DW_CHUNK || next_ >= n_) {                                                          \
                    seen_ += k_;                                                                                      \
                    wl_nv2a_drawwatch_batch(p_, k_, next_ >= n_ ? n_ - seen_ : 0u, (perspective), (model));          \
                    k_ = 0;                                                                                           \
                }                                                                                                     \
                v_ = next_;                                                                                           \
            }                                                                                                         \
        }                                                                                                             \
    } while (0)

#ifdef __cplusplus
}
#endif
