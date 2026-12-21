// SPDX-License-Identifier: MIT
// The draw watch (nv2a_drawwatch.h): every draw's positions counted and its box kept, the frames compared.
#include "xbox/gpu/nv2a_drawwatch.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "wl/base/endian.h"
#include "wl/platform/fault_note.h"
#include "wl/platform/platform.h"
#include "xbox/gpu/nv2a_geocheck.h"

#define TAG "nv2a"
#define NO_BOX INT16_MAX
#define PARTIAL 1u // (a record's flag: some of its vertices behind the eye, its box not whole)

bool wl_nv2a_drawwatch_on;
bool wl_nv2a_drawwatch_every;

typedef struct {
    uint32_t base;   // the identity
    uint32_t serial; // the draw's
    int16_t box[4];  // x0, y0, x1, y1 (pixels, clamped); box[0] NO_BOX: none
    uint8_t occ;     // the how-many-th of its identity in the frame
    uint8_t flags;   // PARTIAL
    uint16_t shape;  // the identity without the textures (primitive, vertices, vertex program): alternated
} Record;

typedef struct {
    int16_t x, y;   // the box's centre (pixels, clamped)
    uint32_t area;  // pixels
    uint32_t count; // the answer
} Query;

typedef struct {
    Record *rec;
    uint16_t *index; // the records + 1 by key (0: empty)
    uint32_t n;
    Query *q;        // the frame's occlusion queries
    uint32_t nq;
} Frame;

static struct {
    void *mem;
    Frame f[WL_NV2A_DW_FRAMES];
    uint32_t cur;     // the frame being drawn
    uint32_t filled;  // frames ended (up to WL_NV2A_DW_FRAMES)
    // the draw open: kept as a record at the next draw or present
    bool open;
    uint32_t serial, base, view_w, view_h;
    uint16_t shape; // (Record.shape)
    float x0, y0, x1, y1;
    uint32_t behind, n;
    WlNv2aDrawwatchCounts c, window;
    uint32_t logged[WL_NV2A_DW_KINDS];
} W;

static const char *const k_names[WL_NV2A_DW_KINDS] = {"nonfinite position", "far position", "box jump",
                                                       "draw gap"};

const char *wl_nv2a_drawwatch_kind_name(WlNv2aDrawwatchKind kind) {
    return (unsigned)kind < WL_NV2A_DW_KINDS ? k_names[kind] : "?";
}

void wl_nv2a_drawwatch_start(bool on) {
    wl_nv2a_drawwatch_on = false;
    free(W.mem);
    memset(&W, 0, sizeof W);
    if (!on) {
        return;
    }
    size_t rec = (size_t)WL_NV2A_DW_DRAWS * sizeof(Record), idx = (size_t)WL_NV2A_DW_INDEX * sizeof(uint16_t);
    size_t qs = (size_t)WL_NV2A_DW_QUERIES * sizeof(Query);
    W.mem = malloc((rec + idx + qs) * WL_NV2A_DW_FRAMES);
    if (W.mem == NULL) {
        WL_LOG_W(TAG, "draw watch: no memory for its %u KB: off",
                 (unsigned)((rec + idx + qs) * WL_NV2A_DW_FRAMES >> 10));
        return;
    }
    uint8_t *p = W.mem;
    for (unsigned i = 0; i < WL_NV2A_DW_FRAMES; i++) {
        W.f[i].rec = (Record *)(void *)p;
        p += rec;
        W.f[i].index = (uint16_t *)(void *)p;
        p += idx;
        W.f[i].q = (Query *)(void *)p;
        p += qs;
        memset(W.f[i].index, 0, idx);
    }
    wl_nv2a_drawwatch_on = true;
    if (wl_nv2a_drawwatch_every) {
        WL_LOG_I(TAG, "draw watch: on, %u KB: every vertex of each batch (drawwatchfull)",
                 (unsigned)((rec + idx + qs) * WL_NV2A_DW_FRAMES >> 10));
    } else {
        WL_LOG_I(TAG, "draw watch: on, %u KB: at most %u positions of each batch, its first, its last and between "
                 "(drawwatchfull: every one)", (unsigned)((rec + idx + qs) * WL_NV2A_DW_FRAMES >> 10),
                 WL_NV2A_DW_SAMPLES + 1u);
    }
}

void wl_nv2a_drawwatch_counts(WlNv2aDrawwatchCounts *out) {
    *out = W.c;
}

// ---- the faults

static void fault(WlNv2aDrawwatchKind kind, uint32_t serial, const char *format, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;

static void fault(WlNv2aDrawwatchKind kind, uint32_t serial, const char *format, ...) {
    W.c.faults[kind]++;
    W.window.faults[kind]++;
    wl_fault_note(WL_FAULT_DRAW, (unsigned)kind, serial, k_names[kind]);
    if (W.logged[kind] < WL_NV2A_DW_FIRST) {
        char text[256];
        va_list ap;

        W.logged[kind]++;
        va_start(ap, format);
        vsnprintf(text, sizeof text, format, ap);
        va_end(ap);
        WL_LOG_W(TAG, "draw watch: %s at draw %u (frame %u): %s%s", k_names[kind], (unsigned)serial,
                 (unsigned)W.c.frames, text, W.logged[kind] == WL_NV2A_DW_FIRST ? " (the kind's last logged)" : "");
    }
}

// ---- a batch

void wl_nv2a_drawwatch_acc_begin(WlNv2aDrawwatchAcc *a, bool perspective, const float (*model)[4]) {
    float w = (float)(W.view_w != 0u ? W.view_w : 640u), h = (float)(W.view_h != 0u ? W.view_h : 480u);
    a->model = model;
    a->persp = perspective ? 1.0f : 0.0f;
    a->far = WL_NV2A_GEO_FAR_PIXELS;
    // (GX's guard band: half a surface past each edge, clip space 2: RVL SDK GX.pdf 5.3 p37)
    a->gx0 = -0.5f * w;
    a->gx1 = 1.5f * w;
    a->gy0 = -0.5f * h;
    a->gy1 = 1.5f * h;
    a->x0 = a->y0 = 3.4e38f;
    a->x1 = a->y1 = -3.4e38f;
    a->n = a->nonfinite = a->far_n = a->behind = 0;
    a->bad_any = false;
}

void wl_nv2a_drawwatch_acc_bad(WlNv2aDrawwatchAcc *a, float x, float y, float z) {
    if (!a->bad_any) {
        a->bad_any = true;
        memcpy(&a->bad[0], &x, 4);
        memcpy(&a->bad[1], &y, 4);
        memcpy(&a->bad[2], &z, 4);
    }
}

void wl_nv2a_drawwatch_acc_end(const WlNv2aDrawwatchAcc *a, bool sampled) {
    if (!W.open || a->n == 0u) {
        return;
    }
    if (sampled) {
        W.c.sampled += a->n;
    } else if (a->model != NULL) {
        W.c.model += a->n;
    } else {
        W.c.made += a->n;
    }
    W.n += a->n;
    // (beyond GX's guard band: the box past it, the draw counted)
    W.c.guard += a->x0 < a->gx0 || a->x1 > a->gx1 || a->y0 < a->gy0 || a->y1 > a->gy1 ? 1u : 0u;
    W.c.behind += a->behind;
    W.behind += a->behind;
    W.x0 = a->x0 < W.x0 ? a->x0 : W.x0;
    W.y0 = a->y0 < W.y0 ? a->y0 : W.y0;
    W.x1 = a->x1 > W.x1 ? a->x1 : W.x1;
    W.y1 = a->y1 > W.y1 ? a->y1 : W.y1;
    if (a->nonfinite != 0u || a->far_n != 0u) {
        W.c.nonfinite += a->nonfinite;
        W.c.far += a->far_n;
        WlNv2aDrawwatchKind kind = a->nonfinite != 0u ? WL_NV2A_DW_NONFINITE : WL_NV2A_DW_FAR;
        if (kind == WL_NV2A_DW_NONFINITE) {
            W.c.nonfinite_draws++;
        } else {
            W.c.far_draws++;
        }
        fault(kind, W.serial,
              "%u of %u %s positions (%s), the first %08x %08x %08x", (unsigned)(a->nonfinite + a->far_n),
              (unsigned)a->n, sampled ? "sampled" : a->model != NULL ? "model-space" : "made",
              a->persp != 0.0f ? "perspective" : "pixels", (unsigned)a->bad[0], (unsigned)a->bad[1],
              (unsigned)a->bad[2]);
    }
}

void wl_nv2a_drawwatch_batch(const uint32_t *const *words, uint32_t n, uint32_t unseen, bool perspective,
                             const float (*model)[4]) {
    WlNv2aDrawwatchAcc a;

    W.c.unseen += W.open ? unseen : 0u;
    wl_nv2a_drawwatch_acc_begin(&a, perspective, model);
    if (model != NULL || n == 0u) {
        for (uint32_t i = 0; i < n; i++) {
            wl_nv2a_drawwatch_words(&a, words[i]); // (the matrix's: rarer, the general way)
        }
        wl_nv2a_drawwatch_acc_end(&a, false);
        return;
    }
    // (the made words: the box, the bounds and the counts in registers; a vertex outside the plain case, looked at
    // again the general way)
    const float persp = a.persp, far = a.far;
    float x0 = a.x0, y0 = a.y0, x1 = a.x1, y1 = a.y1;
    uint32_t odd = 0;
    for (uint32_t i = 0; i < n; i++) {
        float x, y, z;
        memcpy(&x, words[i], 4); // (straight into the floating-point registers)
        memcpy(&y, words[i] + 1, 4);
        memcpy(&z, words[i] + 2, 4);
        float ww = persp != 0.0f ? -z : 1.0f, lim = far * ww;
        float ax = x < 0.0f ? -x : x, ay = y < 0.0f ? -y : y, az = z < 0.0f ? -z : z;
        if (!(ww > 0.0f && az <= 3.4e38f && ax <= lim && ay <= lim)) {
            odd++; // (NaN, infinite, far or behind: below)
            continue;
        }
        if (x < x0 * ww) {
            x0 = x / ww;
        }
        if (x > x1 * ww) {
            x1 = x / ww;
        }
        if (y < y0 * ww) {
            y0 = y / ww;
        }
        if (y > y1 * ww) {
            y1 = y / ww;
        }
    }
    a.x0 = x0;
    a.y0 = y0;
    a.x1 = x1;
    a.y1 = y1;
    a.n = n - odd;
    for (uint32_t i = 0; odd != 0u && i < n; i++) {
        const uint32_t *w = words[i];
        float x = wl_nv2a_dw_float(w[0]), y = wl_nv2a_dw_float(w[1]), z = wl_nv2a_dw_float(w[2]);
        float ww = persp != 0.0f ? -z : 1.0f, lim = far * ww;
        float ax = x < 0.0f ? -x : x, ay = y < 0.0f ? -y : y, az = z < 0.0f ? -z : z;
        if (!(ww > 0.0f && az <= 3.4e38f && ax <= lim && ay <= lim)) {
            wl_nv2a_drawwatch_point(&a, x, y, z); // (counted as what it is)
        }
    }
    wl_nv2a_drawwatch_acc_end(&a, false);
}

void wl_nv2a_drawwatch_indexed(const void *positions, const uint32_t *indices, uint32_t base, uint32_t count,
                               const float (*model)[4], bool perspective) {
    WlNv2aDrawwatchAcc a;
    const uint8_t *p = positions;

    if (!W.open || p == NULL || count == 0u) {
        return;
    }
    wl_nv2a_drawwatch_acc_begin(&a, perspective, model);
    uint32_t samples = count < WL_NV2A_DW_SAMPLES ? count : WL_NV2A_DW_SAMPLES;
    // (the first, the last and evenly between: (count - 1) s / 7, a division by a constant, below 2^28 vertices;
    // fewer than 8 vertices: each)
    for (uint32_t s = 0; s < samples; s++) {
        uint32_t v = samples < WL_NV2A_DW_SAMPLES ? s
                     : count - 1u < (1u << 28) ? (count - 1u) * s / (WL_NV2A_DW_SAMPLES - 1u)
                                               : (count - 1u) / (WL_NV2A_DW_SAMPLES - 1u) * s;
        uint32_t e = indices != NULL ? indices[v] - base : v;
        const uint8_t *q = p + (size_t)e * 12u;
        wl_nv2a_drawwatch_point(&a, wl_nv2a_dw_float(wl_rd_be32(q)), wl_nv2a_dw_float(wl_rd_be32(q + 4)),
                                wl_nv2a_dw_float(wl_rd_be32(q + 8)));
    }
    wl_nv2a_drawwatch_acc_end(&a, true);
}

// ---- the frames' records

static uint32_t mix(uint32_t h) {
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    h ^= h >> 16;
    return h;
}

static uint32_t slot_of(uint32_t base, uint32_t occ) {
    return mix(base + occ * 0x9E3779B9u) & (WL_NV2A_DW_INDEX - 1u);
}

static const Record *find(const Frame *f, uint32_t base, uint32_t occ) {
    uint32_t i = slot_of(base, occ);
    for (uint32_t probe = 0; probe < WL_NV2A_DW_INDEX; probe++) {
        uint16_t at = f->index[i];
        if (at == 0u) {
            return NULL;
        }
        if (f->rec[at - 1u].base == base && f->rec[at - 1u].occ == occ) {
            return &f->rec[at - 1u];
        }
        i = (i + 1u) & (WL_NV2A_DW_INDEX - 1u);
    }
    return NULL;
}

static int16_t clamp16(float v) {
    return v < -32767.0f ? (int16_t)-32767 : v > 32766.0f ? (int16_t)32766 : (int16_t)v;
}

// the open draw's record kept in the frame being drawn
static void keep(void) {
    Frame *f = &W.f[W.cur];

    if (!W.open) {
        return;
    }
    W.open = false;
    if (f->n >= WL_NV2A_DW_DRAWS) {
        W.c.unkept++;
        return;
    }
    // (the how-many-th of those alike: the first not yet in the frame)
    uint32_t occ;
    for (occ = 0; occ < WL_NV2A_DW_OCCUR; occ++) {
        if (find(f, W.base, occ) == NULL) {
            break;
        }
    }
    if (occ == WL_NV2A_DW_OCCUR) {
        W.c.unkept++;
        return;
    }
    Record *r = &f->rec[f->n];
    r->base = W.base;
    r->occ = (uint8_t)occ;
    r->flags = W.behind != 0u ? PARTIAL : 0u;
    r->serial = W.serial;
    r->shape = W.shape;
    if (W.n != 0u && W.x0 <= W.x1 && W.y0 <= W.y1) {
        r->box[0] = clamp16(W.x0);
        r->box[1] = clamp16(W.y0);
        r->box[2] = clamp16(W.x1);
        r->box[3] = clamp16(W.y1);
    } else {
        r->box[0] = NO_BOX;
        r->box[1] = r->box[2] = r->box[3] = 0;
    }
    uint32_t i = slot_of(W.base, occ);
    while (f->index[i] != 0u) {
        i = (i + 1u) & (WL_NV2A_DW_INDEX - 1u);
    }
    f->n++;
    f->index[i] = (uint16_t)f->n;
}

void wl_nv2a_drawwatch_draw(uint32_t serial, uint8_t primitive, uint32_t count, uint32_t vsh,
                            const WlNv2aTexEntry *const *entries, uint32_t view_w, uint32_t view_h) {
    keep();
    uint32_t h = 0x811C9DC5u ^ primitive;
    h = mix(h ^ count) ^ vsh;
    for (unsigned s = 0; entries != NULL && s < WL_NV2A_TEXTURES; s++) {
        h = mix(h ^ (entries[s] != NULL ? entries[s]->phys ^ entries[s]->format_word * 31u : 0u));
    }
    W.open = true;
    W.serial = serial;
    W.base = h;
    W.shape = (uint16_t)(mix(mix(0x811C9DC5u ^ primitive) ^ count) ^ vsh);
    W.view_w = view_w;
    W.view_h = view_h;
    W.x0 = W.y0 = 3.4e38f;
    W.x1 = W.y1 = -3.4e38f;
    W.behind = W.n = 0;
    W.c.draws++;
}

static bool whole(const Record *r) {
    return r != NULL && r->box[0] != NO_BOX && (r->flags & PARTIAL) == 0u;
}

static int dist16(int a, int b) {
    return a > b ? a - b : b - a;
}

// how far box `m` stands outside the range of `p` and `n`, edge by edge, at most
static int outside(const Record *m, const Record *p, const Record *n) {
    int most = 0;
    for (unsigned e = 0; e < 4u; e++) {
        int lo = p->box[e] < n->box[e] ? p->box[e] : n->box[e], hi = p->box[e] > n->box[e] ? p->box[e] : n->box[e];
        int d = m->box[e] < lo ? lo - m->box[e] : m->box[e] > hi ? m->box[e] - hi : 0;
        most = d > most ? d : most;
    }
    return most;
}

static bool still(const Record *p, const Record *n) {
    for (unsigned e = 0; e < 4u; e++) {
        if (dist16(p->box[e], n->box[e]) > WL_NV2A_DW_STILL) {
            return false;
        }
    }
    return true;
}

// whether another of the middle frame's draws alike (another how-many-th) has the box `p` had: the order of draws
// alike changed for a frame (two of them drawn the other way round), not a jump
static bool reordered(const Frame *mid, const Record *m, const Record *p) {
    for (uint32_t o = 0; o < WL_NV2A_DW_OCCUR; o++) {
        const Record *r = o != m->occ ? find(mid, m->base, o) : m;
        if (r == NULL) {
            return false;
        }
        if (r != m && whole(r) && still(r, p)) {
            return true;
        }
    }
    return false;
}

// whether the middle frame has a draw of `p`'s shape and box drawn with other textures: a draw that takes turns between
// textures (a render target drawn into one frame and read the next, two of them by turns: a run's 64 x 64 draws at
// 0,0 each frame), not a gap
static bool alternated(const Frame *mid, const Record *p) {
    for (uint32_t i = 0; i < mid->n; i++) {
        const Record *r = &mid->rec[i];
        if (r->shape == p->shape && r->base != p->base && whole(r) && still(r, p)) {
            return true;
        }
    }
    return false;
}

void wl_nv2a_drawwatch_query(float cx, float cy, float area, uint32_t count) {
    Frame *f = &W.f[W.cur];

    if (f->nq >= WL_NV2A_DW_QUERIES) {
        W.c.queries_unkept++;
        return;
    }
    Query *q = &f->q[f->nq++];
    q->x = clamp16(cx);
    q->y = clamp16(cy);
    q->area = area > 4.0e9f ? 4000000000u : area > 0.0f ? (uint32_t)area : 0u;
    q->count = count;
    W.c.queries++;
}

// the query of frame `f` nearest `q` (centres within WL_NV2A_DW_QUERY_PX, areas within a factor 2), or NULL
static const Query *query_match(const Frame *f, const Query *q) {
    const Query *best = NULL;
    int best_d = 0;
    for (uint32_t i = 0; i < f->nq; i++) {
        const Query *r = &f->q[i];
        int d = dist16(r->x, q->x) + dist16(r->y, q->y);
        if (dist16(r->x, q->x) <= WL_NV2A_DW_QUERY_PX && dist16(r->y, q->y) <= WL_NV2A_DW_QUERY_PX &&
            r->area <= 2u * q->area + 1u && q->area <= 2u * r->area + 1u && (best == NULL || d < best_d)) {
            best = r;
            best_d = d;
        }
    }
    return best;
}

// the middle frame's queries seen in the frames either side and answered 0 in it (query drops)
static uint32_t query_drops(const Frame *old, const Frame *mid, const Frame *cur) {
    uint32_t drops = 0;
    for (uint32_t i = 0; i < mid->nq; i++) {
        const Query *m = &mid->q[i], *p = query_match(old, m), *n = query_match(cur, m);
        if (p == NULL || n == NULL || p->count == 0u || n->count == 0u) {
            continue;
        }
        W.c.queries_matched++;
        if (m->count == 0u) {
            W.c.query_drops++;
            if (W.c.query_drops <= WL_NV2A_DW_FIRST) {
                WL_LOG_W(TAG, "draw watch: query drop (frame %u): the query at %d,%d (%u pixels) answered %u, 0, %u "
                              "pixels in three frames%s",
                         (unsigned)W.c.frames, m->x, m->y, (unsigned)m->area, (unsigned)p->count, (unsigned)n->count,
                         W.c.query_drops == WL_NV2A_DW_FIRST ? " (the kind's last logged)" : "");
            }
            drops++;
        }
    }
    return drops;
}

// the middle frame of the three kept against those either side
static void compare(const Frame *old, const Frame *mid, const Frame *cur) {
    uint32_t gaps = 0, gap_first = 0, drops = query_drops(old, mid, cur);
    const Record *gap_rec = NULL;

    for (uint32_t i = 0; i < mid->n; i++) {
        const Record *m = &mid->rec[i];
        const Record *p = find(old, m->base, m->occ), *n = find(cur, m->base, m->occ);
        if (!whole(m) || !whole(p) || !whole(n)) {
            continue;
        }
        W.c.compared++;
        int off = outside(m, p, n);
        if (still(p, n)) {
            W.c.still++;
            if (off >= WL_NV2A_DW_JUMP_PX && reordered(mid, m, p)) {
                W.c.reordered++;
            } else if (off >= WL_NV2A_DW_JUMP_PX) {
                fault(WL_NV2A_DW_JUMP, m->serial,
                      "identity %08x #%u, its box %d,%d-%d,%d in the frame before and %d,%d-%d,%d after, %d,%d-%d,%d between "
                      "(%d pixels off)",
                      (unsigned)m->base, (unsigned)m->occ, p->box[0], p->box[1], p->box[2], p->box[3], n->box[0], n->box[1], n->box[2],
                      n->box[3], m->box[0], m->box[1], m->box[2], m->box[3], off);
            }
        } else if (off >= WL_NV2A_DW_JUMP_PX) {
            W.c.moved++;
        }
    }
    for (uint32_t i = 0; i < old->n; i++) {
        const Record *p = &old->rec[i];
        const Record *n = find(cur, p->base, p->occ);
        if (!whole(p) || !whole(n) || !still(p, n)) {
            continue;
        }
        const Record *m = find(mid, p->base, p->occ);
        if (m == NULL && alternated(mid, p)) {
            W.c.alternated++;
        } else if (m == NULL) {
            gap_first = gaps == 0u ? p->base : gap_first;
            gap_rec = gaps == 0u ? p : gap_rec;
            gaps++;
        } else if (m->box[0] == NO_BOX) {
            W.c.boxless++;
        }
    }
    if (gaps > WL_NV2A_DW_GAP_MAX) {
        W.c.mass_gaps++;
    } else if (gaps != 0u) {
        W.c.gaps_dropped += drops != 0u ? 1u : 0u;
        fault(WL_NV2A_DW_GAP, gap_rec->serial, "%u still draws not drawn for one frame (%u draws in it, %u either side), the first "
              "identity %08x at %d,%d-%d,%d; %u query drops in it", (unsigned)gaps, (unsigned)mid->n, (unsigned)old->n,
              (unsigned)gap_first, gap_rec->box[0], gap_rec->box[1], gap_rec->box[2], gap_rec->box[3], (unsigned)drops);
    }
}

void wl_nv2a_drawwatch_frame(void) {
    keep();
    W.c.frames++;
    W.filled += W.filled < WL_NV2A_DW_FRAMES ? 1u : 0u;
    if (W.filled == WL_NV2A_DW_FRAMES) {
        const Frame *cur = &W.f[W.cur], *mid = &W.f[(W.cur + WL_NV2A_DW_FRAMES - 1u) % WL_NV2A_DW_FRAMES],
                    *old = &W.f[(W.cur + WL_NV2A_DW_FRAMES - 2u) % WL_NV2A_DW_FRAMES];
        compare(old, mid, cur);
    }
    // the oldest frame's room the next one's
    W.cur = (W.cur + 1u) % WL_NV2A_DW_FRAMES;
    W.f[W.cur].n = 0;
    W.f[W.cur].nq = 0;
    memset(W.f[W.cur].index, 0, (size_t)WL_NV2A_DW_INDEX * sizeof(uint16_t));
}

// ---- the status

// (two parts: the Wii's log cuts a line at about 512 bytes, which took a run's "faults in the last window")
static int text_vertices(char *text, unsigned long size) {
    const WlNv2aDrawwatchCounts *c = &W.c;
    return snprintf(text, size,
                    "%u draws in %u frames (%u not kept), %u vertices looked at (%u made, %u model-space, %u sampled "
                    "of the arrays'; %u of the batches' not, %s): %u nonfinite (%u draws), %u far (%u draws), %u batches "
                    "beyond the guard band, %u behind the eye",
                    (unsigned)c->draws, (unsigned)c->frames, (unsigned)c->unkept,
                    (unsigned)(c->made + c->model + c->sampled), (unsigned)c->made, (unsigned)c->model,
                    (unsigned)c->sampled, (unsigned)c->unseen, wl_nv2a_drawwatch_every ? "every vertex" : "sampled",
                    (unsigned)c->nonfinite, (unsigned)c->nonfinite_draws, (unsigned)c->far, (unsigned)c->far_draws,
                    (unsigned)c->guard, (unsigned)c->behind);
}

static int text_frames(char *text, unsigned long size) {
    const WlNv2aDrawwatchCounts *c = &W.c;
    return snprintf(text, size,
                    "%u draws compared with the frames either side, %u still: %u box jumps, %u draw gaps (%u frames "
                    "with more, %u still draws without a box between, %u drawn with other textures), %u moving draws out "
                    "of place, %u draws alike in another order",
                    (unsigned)c->compared, (unsigned)c->still, (unsigned)c->faults[WL_NV2A_DW_JUMP],
                    (unsigned)c->faults[WL_NV2A_DW_GAP], (unsigned)c->mass_gaps, (unsigned)c->boxless,
                    (unsigned)c->alternated, (unsigned)c->moved, (unsigned)c->reordered);
}

int wl_nv2a_drawwatch_text(char *text, unsigned long size) {
    int n = text_vertices(text, size);
    if (n >= 0 && (unsigned long)n + 2u < size) {
        text[n] = ';';
        text[n + 1] = ' ';
        int m = text_frames(text + n + 2, size - (unsigned long)n - 2u);
        n = m >= 0 ? n + 2 + m : m;
    }
    return n;
}

void wl_nv2a_drawwatch_status(void) {
    char text[400];

    if (!wl_nv2a_drawwatch_on) {
        return;
    }
    (void)text_vertices(text, sizeof text);
    WL_LOG_I(TAG, "draw watch: %s", text);
    (void)text_frames(text, sizeof text);
    WL_LOG_I(TAG, "draw watch: %s; %u faults in the last window", text,
             (unsigned)(W.window.faults[0] + W.window.faults[1] + W.window.faults[2] + W.window.faults[3]));
    WL_LOG_I(TAG, "draw watch: %u occlusion queries (%u not kept), %u seen in the frames either side, %u query drops "
                  "(answered 0 between); %u draw gaps in frames with a query drop",
             (unsigned)W.c.queries, (unsigned)W.c.queries_unkept, (unsigned)W.c.queries_matched,
             (unsigned)W.c.query_drops, (unsigned)W.c.gaps_dropped);
    memset(&W.window, 0, sizeof W.window);
}
