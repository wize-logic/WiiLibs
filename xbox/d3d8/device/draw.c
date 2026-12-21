// SPDX-License-Identifier: MIT
// xbox/d3d8/device: the draws. The vertices are fetched from the streams (or the caller's, or immediate
// mode's) and drawn one of two ways:
//  - the transform unit's (fixed-function XYZ): the world, view and projection matrices made one, which GX
//    takes as its position matrix and its projection when the projection's depth is a function of w (as
//    every perspective and orthographic projection's is), the viewport and its depth range folded in;
//  - a vertex program's whose position is affine in v0: v0 to GX's transform unit through the matrix the
//    program's probes give, its other outputs the processor's (program.c);
//  - the processor's (XYZRHW, other vertex programs, a projection GX cannot take): each vertex in the back
//    buffer's pixels with its depth (0..1) and w, sent to GX as (x w, y w, -w) with a perspective whose depth
//    a + b / w is fitted to the draw's vertices, so that GX interpolates colours and coordinates for the
//    perspective as the NV2A does; or orthographic, (x, y, depth - 1), when every w is the same or no fit
//    holds (xbox/gpu/nv2a_gx.c's projection_fit is the model: read, not called).
// Xbox primitives GX lacks are converted: a line loop to a strip closed, a polygon to a fan, a quad strip
// to quads.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "wl/base/endian.h"
#include "xbox/d3d8/device/d3d8_internal.h"


// ---- matrices ---------------------------------------------------------------------------------------

static void mat_mul(const float *a, const float *b, float *out) {
    float t[16];
    unsigned r, c;

    for (r = 0; r < 4; r++) {
        for (c = 0; c < 4; c++) {
            t[4 * r + c] = a[4 * r] * b[c] + a[4 * r + 1] * b[4 + c] + a[4 * r + 2] * b[8 + c] + a[4 * r + 3] * b[12 + c];
        }
    }
    memcpy(out, t, sizeof t);
}

// world (D3DTS_WORLD 6) x view (0) x projection (1): clip = (x, y, z, 1) M, row vectors as D3D's
static void composite(const WlD3d8Device *dev, float m[16]) {
    mat_mul(dev->transform[6], dev->transform[0], m);
    mat_mul(m, dev->transform[1], m);
}

// Whether clip-space z is alpha w + beta for every vertex (columns 2 and 3 of M), as a perspective or an
// orthographic projection's is; *ortho when w is a constant (column 3 (0, 0, 0, c), c > 0).
static bool depth_of_w(const float *m, float *alpha, float *beta, bool *ortho) {
    float big = 0.0f, a;
    unsigned i, k = 0;

    for (i = 0; i < 3; i++) {
        if (fabsf(m[4 * i + 3]) > big) {
            big = fabsf(m[4 * i + 3]);
            k = i;
        }
    }
    if (big == 0.0f) {
        *ortho = true;
        return m[15] > 0.0f;
    }
    *ortho = false;
    a = m[4 * k + 2] / m[4 * k + 3];
    for (i = 0; i < 3; i++) {
        float want = a * m[4 * i + 3];

        if (fabsf(m[4 * i + 2] - want) > 1e-5f * (fabsf(m[4 * i + 2]) + fabsf(want)) + 1e-12f) {
            return false;
        }
    }
    *alpha = a;
    *beta = m[14] - a * m[15];
    return true;
}

// a perspective's near and far planes from its depth a + b / w (the eye's distance from the depth, for GX's fog)
static void planes(float a, float b, float *n, float *f) {
    if (b < 0.0f && a > 0.0f) {
        *n = -b / a;
        *f = a > 1.0f + 1e-7f ? -b / (a - 1.0f) : *n * 1e7f;
    } else {
        *n = 0.0f;
        *f = 1.0f;
    }
}

// (the fixed function's texture coordinates, generated or the vertex's, and their transform: light.c's
// d3d8_ff_texcoord; a cube map's direction and a volume's r: texture_cube.c's d3d8_tex_coord)

static uint8_t byte01(float v) {
    if (!(v > 0.0f)) {
        return 0;
    }
    if (v >= 1.0f) {
        return 255;
    }
    return (uint8_t)(v * 255.0f + 0.5f);
}

static void color_bytes(const float *v, uint8_t *out) {
    out[0] = byte01(v[0]);
    out[1] = byte01(v[1]);
    out[2] = byte01(v[2]);
    out[3] = byte01(v[3]);
}

// the fog factor (1 none, 0 all fog) of an eye distance z by the table's function (D3DFOG_*)
static float fog_factor(const WlD3d8Device *dev, float z) {
    float start = d3d8_f(dev->rs[WL_D3D8_RS_FOGSTART]), end = d3d8_f(dev->rs[WL_D3D8_RS_FOGEND]);
    float d = d3d8_f(dev->rs[WL_D3D8_RS_FOGDENSITY]), f;

    switch (dev->rs[WL_D3D8_RS_FOGTABLEMODE]) {
    case D3D8_FOG_EXP: f = expf(-d * z); break;
    case D3D8_FOG_EXP2: f = expf(-(d * z) * (d * z)); break;
    default: f = end != start ? (end - z) / (end - start) : 1.0f; break;
    }
    return f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
}

// ---- primitives -------------------------------------------------------------------------------------

typedef struct Prims {
    WlGxDirectPrim gx;
    uint32_t n;      // vertices of `seq`
    uint32_t *seq;   // references into the processed vertices
    bool list;       // each primitive its own vertices (points, lines, triangles, quads)
    uint32_t size;   // a list's vertices a primitive
    uint32_t base;   // (drawoh2) each reference less this the vertex's number: 0 once prims_relative ran
} Prims;

static uint32_t *seq_room(WlD3d8Device *dev, uint32_t n) {
    dev->seq = d3d8_grow(dev, dev->seq, &dev->seq_cap, n, sizeof *dev->seq, false);
    if (dev->seq == NULL) {
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, n);
    }
    return dev->seq;
}

// The Xbox's primitive of `count` references as GX's: lists and strips as they are, a line loop closed, a
// polygon a fan, a quad strip quads; whole primitives only.
static bool prims_make(WlD3d8Device *dev, uint32_t prim, const uint32_t *refs, uint32_t count, Prims *p) {
    uint32_t i, n = 0, *s;

    memset(p, 0, sizeof *p);
    switch (prim) {
    case 1: p->gx = WL_GX_DIRECT_POINTS; p->list = true; p->size = 1; n = count; break;
    case 2: p->gx = WL_GX_DIRECT_LINES; p->list = true; p->size = 2; n = count - count % 2u; break;
    case 3: p->gx = WL_GX_DIRECT_LINE_STRIP; n = count >= 2u ? count + 1u : 0u; break;
    case 4: p->gx = WL_GX_DIRECT_LINE_STRIP; n = count >= 2u ? count : 0u; break;
    case 5: p->gx = WL_GX_DIRECT_TRIANGLES; p->list = true; p->size = 3; n = count - count % 3u; break;
    case 6: p->gx = WL_GX_DIRECT_TRIANGLE_STRIP; n = count >= 3u ? count : 0u; break;
    case 7: case 10: p->gx = WL_GX_DIRECT_TRIANGLE_FAN; n = count >= 3u ? count : 0u; break;
    case 8: p->gx = WL_GX_DIRECT_QUADS; p->list = true; p->size = 4; n = count - count % 4u; break;
    case 9: p->gx = WL_GX_DIRECT_QUADS; p->list = true; p->size = 4; n = count >= 4u ? (count / 2u - 1u) * 4u : 0u; break;
    default:
        d3d8_unsupported(dev, D3D8_UNS_PRIMITIVE, prim);
        return false;
    }
    if (n == 0) {
        return false;
    }
    s = seq_room(dev, n);
    if (s == NULL) {
        return false;
    }
    if (prim == 9) {
        // quad i of the strip: v2i, v2i+1, v2i+3, v2i+2
        for (i = 0; 4u * i < n; i++) {
            s[4 * i] = refs[2 * i];
            s[4 * i + 1] = refs[2 * i + 1];
            s[4 * i + 2] = refs[2 * i + 3];
            s[4 * i + 3] = refs[2 * i + 2];
        }
    } else {
        memcpy(s, refs, (prim == 3 ? count : n) * sizeof *s);
        if (prim == 3) {
            s[count] = refs[0];
        }
    }
    p->seq = s;
    p->n = n;
    return true;
}

// ---- the references, the way of now -------------------------------------------------------------------------

// The switch d3d8drawold (wl_d3d8_set_draw_old): the indices read into 32-bit ones (device.c), scanned for their
// range, made references and copied into the primitives' sequence; the elements' conversions as before (vertex.c)
static bool g_draw_old;

void wl_d3d8_set_draw_old(bool on) {
    if (on && !g_draw_old) {
        WL_LOG_I(D3D8_TAG, "indices and vertex elements read as before (d3d8drawold)");
    }
    g_draw_old = on;
}

bool d3d8_draw_old(void) {
    return g_draw_old;
}

// The switch d3d8drawselfold (wl_d3d8_set_drawself_old): the processor's orthographic draws made lists and looked at
// for vertices behind the eye whatever their w (fit's divisions at every vertex), their depths less a bias of 0
static bool g_drawself_old;

void wl_d3d8_set_drawself_old(bool on) {
    if (on && !g_drawself_old) {
        WL_LOG_I(D3D8_TAG, "draws' fetch and orthographic primitives as before (d3d8drawselfold)");
    }
    g_drawself_old = on;
}

// The switch d3d8drawoh2old (wl_d3d8_set_drawoh2_old): the references made relative to the smallest index in a pass of
// their own, a chunk's vertices' addresses written out before GX's writer reads them (emit_refs), and program.c's
// per-vertex loops (words_from_outputs) and skin_eval as before. The same words to GX either way.
static bool g_drawoh2_old;

void wl_d3d8_set_drawoh2_old(bool on) {
    if (on && !g_drawoh2_old) {
        WL_LOG_I(D3D8_TAG, "draws' references, words and per-vertex loops as before (d3d8drawoh2old)");
    }
    g_drawoh2_old = on;
}

bool d3d8_drawoh2_old(void) {
    return g_drawoh2_old;
}

// The switch d3d8drawoh3old (wl_d3d8_set_drawoh3_old): every draw's scratch cleared whether it reads it or not (the
// fixed function's lighting, the display list's hit, the projection), the indices read one pair's three comparisons at
// a time (those dlist.c kept unchanged with their range found again), and vbcache.c's key made by a look through the
// declaration for each register. The same words to GX either way.
static bool g_drawoh3_old;

void wl_d3d8_set_drawoh3_old(bool on) {
    if (on && !g_drawoh3_old) {
        WL_LOG_I(D3D8_TAG, "draws' scratch, indices and vertex buffers' keys as before (d3d8drawoh3old)");
    }
    g_drawoh3_old = on;
}

bool d3d8_drawoh3_old(void) {
    return g_drawoh3_old;
}

// The switch d3d8draw4old (wl_d3d8_set_draw4_old): the primitives behind the eye looked for a vertex at a time with a
// branch at each, the switches' getters asked at each use, program.c's per-draw counts and fetchcache.c's plans and
// lists as before. The same words to GX either way.
bool d3d8_draw4_off;

void wl_d3d8_set_draw4_old(bool on) {
    if (on && !d3d8_draw4_off) {
        WL_LOG_I(D3D8_TAG, "draws' culling, counts and kept inputs' plans as before (d3d8draw4old)");
    }
    d3d8_draw4_off = on;
}

// prims_make's primitive for `count` references without the references: false (reported as prims_make does) when
// the Xbox's primitive is not one or has no whole primitive
static bool prims_shape(WlD3d8Device *dev, uint32_t prim, uint32_t count, Prims *p) {
    uint32_t n = 0;

    memset(p, 0, sizeof *p);
    switch (prim) {
    case 1: p->gx = WL_GX_DIRECT_POINTS; p->list = true; p->size = 1; n = count; break;
    case 2: p->gx = WL_GX_DIRECT_LINES; p->list = true; p->size = 2; n = count - count % 2u; break;
    case 3: p->gx = WL_GX_DIRECT_LINE_STRIP; n = count >= 2u ? count + 1u : 0u; break;
    case 4: p->gx = WL_GX_DIRECT_LINE_STRIP; n = count >= 2u ? count : 0u; break;
    case 5: p->gx = WL_GX_DIRECT_TRIANGLES; p->list = true; p->size = 3; n = count - count % 3u; break;
    case 6: p->gx = WL_GX_DIRECT_TRIANGLE_STRIP; n = count >= 3u ? count : 0u; break;
    case 7: case 10: p->gx = WL_GX_DIRECT_TRIANGLE_FAN; n = count >= 3u ? count : 0u; break;
    case 8: p->gx = WL_GX_DIRECT_QUADS; p->list = true; p->size = 4; n = count - count % 4u; break;
    case 9: p->gx = WL_GX_DIRECT_QUADS; p->list = true; p->size = 4; n = count >= 4u ? (count / 2u - 1u) * 4u : 0u; break;
    default:
        d3d8_unsupported(dev, D3D8_UNS_PRIMITIVE, prim);
        return false;
    }
    p->n = n;
    return n != 0;
}

// the room of a sequence whose `count` references are written in the draw's order and then put in the primitive's
// (prims_order): a line loop's closing one, a quad strip's quads (4 for each 2 references)
static uint32_t prims_room(uint32_t prim, uint32_t count) {
    return prim == 9 ? 2u * count + 1u : count + 1u;
}

// the draw's `count` references in s (the sequence's room, prims_room) put in the primitive's order: a line loop
// closed, a quad strip's quads (v2i, v2i+1, v2i+3, v2i+2), made from the last one back so that none is overwritten
// before it is read (quad i writes 4i..4i+3, quads before it read up to 2i+1)
static void prims_order(Prims *p, uint32_t prim, uint32_t count, uint32_t *s) {
    if (prim == 3) {
        s[count] = s[0];
    } else if (prim == 9) {
        uint32_t i = p->n / 4u;

        while (i-- > 0) {
            uint32_t a = s[2 * i], b = s[2 * i + 1], c = s[2 * i + 2], d = s[2 * i + 3];

            s[4 * i] = a;
            s[4 * i + 1] = b;
            s[4 * i + 2] = d;
            s[4 * i + 3] = c;
        }
    }
    p->seq = s;
}

// A draw's 16-bit indices (little-endian, the guest's) read once into s as they are, their smallest and largest
// found as they are read; index_relative makes them the references (each less the smallest) when the smallest is not 0
// (two at a time: the smaller of the two against the smallest, the larger against the largest, three comparisons for
// two indices)
// (drawoh3: a pair put in order without a branch, b - a's sign a mask, the order of two indices of a list a coin's
// toss; then the smaller against the smallest and the larger against the largest, branches that seldom go the other
// way. The same smallest and largest)
static void index_read_sorted(const uint8_t *in, uint32_t count, uint32_t *s, uint32_t *lo, uint32_t *hi) {
    uint32_t l = 0xFFFFu, h = 0, i = 0;

    for (; i + 3u < count; i += 4u, in += 8, s += 4) {
        // (two pairs a time: the loop's own steps once for four)
        uint32_t a = wl_rd_le16(in), b = wl_rd_le16(in + 2), c = wl_rd_le16(in + 4), e = wl_rd_le16(in + 6);
        uint32_t d = b - a, f = e - c;

        s[0] = a;
        s[1] = b;
        s[2] = c;
        s[3] = e;
        d &= (uint32_t)((int32_t)d >> 31); // (b - a where b < a, else 0: both are under 65536)
        f &= (uint32_t)((int32_t)f >> 31);
        a += d;
        b -= d;
        c += f;
        e -= f;
        if (a < l) {
            l = a;
        }
        if (c < l) {
            l = c;
        }
        if (b > h) {
            h = b;
        }
        if (e > h) {
            h = e;
        }
    }
    count -= i;
    i = 0;
    if (count >= 2u) {
        uint32_t a = wl_rd_le16(in), b = wl_rd_le16(in + 2);

        s[0] = a;
        s[1] = b;
        l = a < l ? a : l;
        l = b < l ? b : l;
        h = a > h ? a : h;
        h = b > h ? b : h;
        i = 2;
    }
    if (i < count) {
        uint32_t a = wl_rd_le16(in + 2u * i);

        s[i] = a;
        l = a < l ? a : l;
        h = a > h ? a : h;
    }
    *lo = l;
    *hi = h;
}

static void index_read(const uint8_t *in, uint32_t count, uint32_t *s, uint32_t *lo, uint32_t *hi) {
    uint32_t l = 0xFFFFu, h = 0, i;

    if (!g_drawoh3_old) {
        index_read_sorted(in, count, s, lo, hi);
        return;
    }
    for (i = 0; i + 1u < count; i += 2u) {
        uint32_t a = wl_rd_le16(in + 2u * i), b = wl_rd_le16(in + 2u * i + 2u);

        s[i] = a;
        s[i + 1u] = b;
        if (a < b) {
            l = a < l ? a : l;
            h = b > h ? b : h;
        } else {
            l = b < l ? b : l;
            h = a > h ? a : h;
        }
    }
    if (i < count) {
        uint32_t a = wl_rd_le16(in + 2u * i);

        s[i] = a;
        l = a < l ? a : l;
        h = a > h ? a : h;
    }
    *lo = l;
    *hi = h;
}

static void index_relative(uint32_t *s, uint32_t count, uint32_t lo) {
    uint32_t i;

    for (i = 0; i < count; i++) {
        s[i] -= lo;
    }
}

// (drawoh2: a draw sent by reference takes the smallest index as the references' base, emit_refs and emit_index; the
// processor's primitives, emit's structures and a skinned draw's pieces take the vertices' numbers, made here first)
static void prims_relative(Prims *p) {
    if (p->base != 0) {
        index_relative(p->seq, p->n, p->base);
        p->base = 0;
    }
}

// a strip or fan made a list (each primitive its own vertices, the strip's alternate windings kept)
static bool prims_to_list(WlD3d8Device *dev, Prims *p) {
    uint32_t i, k = 0, n, *buf;

    prims_relative(p);
    if (p->list) {
        return true;
    }
    n = p->gx == WL_GX_DIRECT_LINE_STRIP ? (p->n - 1u) * 2u : (p->n - 2u) * 3u;
    dev->list = d3d8_grow(dev, dev->list, &dev->list_cap, n, sizeof *dev->list, false);
    if (dev->list == NULL) {
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, n);
        return false;
    }
    buf = dev->list;
    for (i = 0; i + 1u < p->n; i++) {
        if (p->gx == WL_GX_DIRECT_LINE_STRIP) {
            buf[k++] = p->seq[i];
            buf[k++] = p->seq[i + 1];
        } else if (i + 2u < p->n) {
            if (p->gx == WL_GX_DIRECT_TRIANGLE_FAN) {
                buf[k++] = p->seq[0];
                buf[k++] = p->seq[i + 1];
                buf[k++] = p->seq[i + 2];
            } else if ((i & 1u) == 0) {
                buf[k++] = p->seq[i];
                buf[k++] = p->seq[i + 1];
                buf[k++] = p->seq[i + 2];
            } else {
                buf[k++] = p->seq[i + 1];
                buf[k++] = p->seq[i];
                buf[k++] = p->seq[i + 2];
            }
        }
    }
    p->gx = p->gx == WL_GX_DIRECT_LINE_STRIP ? WL_GX_DIRECT_LINES : WL_GX_DIRECT_TRIANGLES;
    p->size = p->gx == WL_GX_DIRECT_LINES ? 2u : 3u;
    p->list = true;
    p->seq = buf;
    p->n = k;
    return true;
}

// ---- emitting -------------------------------------------------------------------------------------

typedef struct Emit {
    bool cpu;            // vertices from dev->verts (else the transform unit's, from dev->inputs)
    bool perspective;    // (cpu) sent as (x w, y w, -w)
    bool world;          // (cpu) sent as (x, y, depth): v0 as fetched, GX's transform unit's (program.c)
    uint8_t texcoords;   // GX coordinates sent
    const D3d8Decl *decl;
    const D3d8Combine *comb;
    bool programmable;
} Emit;

static void gx_vertex(WlD3d8Device *dev, const Emit *e, uint32_t ref, WlGxDirectVertex *g) {
    uint32_t n;

    memset(g, 0, sizeof *g);
    if (e->cpu) {
        const D3d8Vertex *v = &dev->verts[ref];

        if (e->world) {
            g->position[0] = v->x;
            g->position[1] = v->y;
            g->position[2] = v->depth;
        } else if (e->perspective) {
            g->position[0] = v->x * v->w;
            g->position[1] = v->y * v->w;
            g->position[2] = -v->w;
        } else {
            g->position[0] = v->x;
            g->position[1] = v->y;
            g->position[2] = v->depth - 1.0f;
        }
        memcpy(g->color, v->color, sizeof g->color);
        for (n = 0; n < D3D8_STAGES; n++) {
            if (e->texcoords & (1u << n)) {
                g->texcoord[n][0] = v->tex[n][0];
                g->texcoord[n][1] = v->tex[n][1];
            }
        }
    } else {
        const float (*in)[4] = dev->inputs[ref];

        g->position[0] = in[D3D8_VSDE_POSITION][0];
        g->position[1] = in[D3D8_VSDE_POSITION][1];
        g->position[2] = in[D3D8_VSDE_POSITION][2];
        color_bytes(in[D3D8_VSDE_DIFFUSE], g->color[0]);
        color_bytes(in[D3D8_VSDE_SPECULAR], g->color[1]);
        memcpy(g->normal, in[D3D8_VSDE_NORMAL], sizeof g->normal); // (sent when GX lights: light.c)
        for (n = 0; n < D3D8_STAGES; n++) {
            if (e->texcoords & (1u << n)) {
                d3d8_ff_texcoord(dev, n, e->decl, in, e->comb, g->texcoord[n]);
            }
        }
    }
}

// GX's vertices are made and sent EMIT_CHUNK at a time (a multiple of 2, 3 and 4: whole primitives of a list), so
// their scratch is bounded (128 bytes a vertex); a strip goes on from its last two vertices (an even count before:
// the windings kept), a line strip from its last one, a fan from its first and last ones
enum { EMIT_CHUNK = 768 };

static void emit(WlD3d8Device *dev, const Emit *e, const Prims *p) {
    bool fan = p->gx == WL_GX_DIRECT_TRIANGLE_FAN;
    uint32_t back = p->list ? 0u : p->gx == WL_GX_DIRECT_TRIANGLE_STRIP ? 2u : 1u, s = 0, cap;

    cap = p->n < EMIT_CHUNK ? p->n : EMIT_CHUNK;
    dev->gx = d3d8_grow(dev, dev->gx, &dev->gx_cap, cap, sizeof *dev->gx, false);
    if (dev->gx == NULL) {
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, cap);
        return;
    }
    for (;;) {
        uint32_t k = 0, take, i;

        if (fan && s > 0) {
            gx_vertex(dev, e, p->seq[0], &dev->gx[k++]);
        }
        take = cap - k;
        take = take > p->n - s ? p->n - s : take;
        for (i = 0; i < take; i++) {
            gx_vertex(dev, e, p->seq[s + i], &dev->gx[k++]);
        }
        wl_gx_direct_draw(p->gx, dev->gx, k);
        if (s + take >= p->n) {
            break;
        }
        s += take - back;
    }
}

// The distinct indices of a draw whose indices are spread far apart, in the order of their first use (*uniq: the
// scratch of GX's vertices, dev->gx, until emit; each plus `base`), and each reference's slot among them (refs, which
// may be the indices themselves: each read before its slot is written): an open-addressed hash of the indices. 0: no
// room (or too many references for a hash a draw), the draw fetched vertex by vertex.
static uint32_t distinct(WlD3d8Device *dev, const uint32_t *indices, uint32_t count, uint32_t *refs, uint32_t base,
                         const uint32_t **uniq) {
    uint32_t h = 64u, shift = 26u, n = 0, i, need, *key, *slot, *out;

    if (count > (1u << 20)) {
        return 0;
    }
    while (h < 2u * count) {
        h <<= 1;
        shift--;
    }
    need = (2u * h + count) * (uint32_t)sizeof(uint32_t) / (uint32_t)sizeof *dev->gx + 1u;
    dev->gx = d3d8_grow(dev, dev->gx, &dev->gx_cap, need, sizeof *dev->gx, false);
    if (dev->gx == NULL) {
        return 0;
    }
    key = (uint32_t *)(void *)dev->gx;
    slot = key + h; // (a slot + 1; 0 empty)
    out = slot + h;
    memset(slot, 0, h * sizeof *slot);
    for (i = 0; i < count; i++) {
        uint32_t x = indices[i], j = (x * 0x9E3779B1u) >> shift;

        while (slot[j] != 0 && key[j] != x) {
            j = (j + 1u) & (h - 1u);
        }
        if (slot[j] == 0) {
            key[j] = x;
            out[n++] = x + base;
            slot[j] = n;
        }
        refs[i] = slot[j] - 1u;
    }
    *uniq = out;
    return n;
}

// GX's vertices as the FIFO's words (wl_gx_direct_vertices_words) when the layout is the position, its colours and
// two-number texture coordinates: no lit normal, no colour from the register, nothing indexed, projected or generated
static bool words_layout(const WlGxDirectLayout *l) {
    return l->lit == 0 && l->colors_register == 0 && l->indexed == 0 && l->texcoords_projected == 0 &&
           l->texcoord_s == 0 && l->texcoords_generated == 0 && l->colors <= 2u &&
           (l->texcoords & ~((1u << D3D8_STAGES) - 1u)) == 0;
}

static uint32_t f_word(float f) {
    uint32_t u;

    memcpy(&u, &f, sizeof u);
    return u;
}

static uint32_t rgba_word(const uint8_t *c) {
    return (uint32_t)c[0] << 24 | (uint32_t)c[1] << 16 | (uint32_t)c[2] << 8 | c[3];
}

// vertex `ref` as gx_vertex makes it, in the layout's words: the position, `colors` colours (0xRRGGBBAA), the texture
// coordinates sent (s, t)
static void vertex_words(WlD3d8Device *dev, const Emit *e, uint32_t ref, uint32_t colors, uint32_t *w) {
    uint32_t k = 3, n;

    if (e->cpu) {
        const D3d8Vertex *v = &dev->verts[ref];

        if (e->world) {
            w[0] = f_word(v->x);
            w[1] = f_word(v->y);
            w[2] = f_word(v->depth);
        } else if (e->perspective) {
            w[0] = f_word(v->x * v->w);
            w[1] = f_word(v->y * v->w);
            w[2] = f_word(-v->w);
        } else {
            w[0] = f_word(v->x);
            w[1] = f_word(v->y);
            w[2] = f_word(v->depth - 1.0f);
        }
        for (n = 0; n < colors; n++) {
            w[k++] = rgba_word(v->color[n]);
        }
        for (n = 0; n < D3D8_STAGES; n++) {
            if (e->texcoords & (1u << n)) {
                w[k++] = f_word(v->tex[n][0]);
                w[k++] = f_word(v->tex[n][1]);
            }
        }
    } else {
        const float (*in)[4] = dev->inputs[ref];
        uint8_t c[4];

        w[0] = f_word(in[D3D8_VSDE_POSITION][0]);
        w[1] = f_word(in[D3D8_VSDE_POSITION][1]);
        w[2] = f_word(in[D3D8_VSDE_POSITION][2]);
        for (n = 0; n < colors; n++) {
            color_bytes(in[n == 0 ? D3D8_VSDE_DIFFUSE : D3D8_VSDE_SPECULAR], c);
            w[k++] = rgba_word(c);
        }
        for (n = 0; n < D3D8_STAGES; n++) {
            if (e->texcoords & (1u << n)) {
                float t[2] = {0.0f, 0.0f};

                d3d8_ff_texcoord(dev, n, e->decl, in, e->comb, t);
                w[k++] = f_word(t[0]);
                w[k++] = f_word(t[1]);
            }
        }
    }
}

// the processor's positions of a program's words (program.c made the rest): vertex_words's
static void position_words(const WlD3d8Device *dev, const Emit *e, uint32_t m, uint32_t count, uint32_t *words) {
    const D3d8Vertex *v = dev->verts;
    uint32_t i;

    if (e->perspective) {
        for (i = 0; i < m; i++, words += count) {
            words[0] = f_word(v[i].x * v[i].w);
            words[1] = f_word(v[i].y * v[i].w);
            words[2] = f_word(-v[i].w);
        }
    } else {
        for (i = 0; i < m; i++, words += count) {
            words[0] = f_word(v[i].x);
            words[1] = f_word(v[i].y);
            words[2] = f_word(v[i].depth - 1.0f);
        }
    }
}

uint32_t *d3d8_words_room(WlD3d8Device *dev, uint32_t m, uint32_t count) {
    // (the scratch of the structures: a chunk's references, then the m vertices' words)
    uint64_t bytes = (uint64_t)EMIT_CHUNK * sizeof(const uint32_t *) + (uint64_t)m * count * sizeof(uint32_t);
    uint32_t n = bytes / sizeof *dev->gx + 1u > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)(bytes / sizeof *dev->gx + 1u);

    dev->gx = d3d8_grow(dev, dev->gx, &dev->gx_cap, n, sizeof *dev->gx, false);
    return dev->gx != NULL ? (uint32_t *)(void *)((const uint32_t **)(void *)dev->gx + EMIT_CHUNK) : NULL;
}

// The draw's m vertices made once each as words, then sent by reference in the primitives' order, in the chunks emit
// sends (the same primitives). false: the layout is not one of words (emit's structures then). A program's draw whose
// words program.c made (dev->words) has only its processor's positions written here, after the fit.
static void emit_refs(WlD3d8Device *dev, const Prims *p, const uint32_t *words, uint32_t count);
static bool emit_split(WlD3d8Device *dev, Prims *p, uint32_t *words, uint32_t count);
static bool emit_words(WlD3d8Device *dev, const Emit *e, Prims *p, const WlGxDirectLayout *layout, uint32_t m) {
    bool made = e->programmable && e->cpu && dev->words.draw == dev->draw;
    uint32_t count, i, n;
    uint32_t colors = layout->colors;
    uint32_t *words;

    if (!made && !words_layout(layout)) {
        return false;
    }
    count = 3u + colors;
    for (n = 0; n < D3D8_STAGES; n++) {
        count += (e->texcoords >> n & 1u) * 2u;
    }
    count = made ? dev->words.count : count;
    words = d3d8_words_room(dev, m, count);
    if (words == NULL) {
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, m);
        return true;
    }
    if (!made) {
        for (i = 0; i < m; i++) {
            vertex_words(dev, e, i, colors, words + (size_t)i * count);
        }
    } else if (!e->world) {
        position_words(dev, e, m, count, words);
    }
    dev->dstats.emit_words++;
    dev->dstats.emit_vertices += m;
    if (d3d8_skin_split(dev)) {
        return emit_split(dev, p, words, count); // (skintex: a skinned draw of more than ten matrices, in pieces)
    }
    emit_refs(dev, p, words, count);
    return true;
}

// the primitives p (references into the vertices' words, `count` words a vertex) sent in the chunks emit sends
static void emit_refs(WlD3d8Device *dev, const Prims *p, const uint32_t *words, uint32_t count) {
    bool fan = p->gx == WL_GX_DIRECT_TRIANGLE_FAN;
    uint32_t back = p->list ? 0u : p->gx == WL_GX_DIRECT_TRIANGLE_STRIP ? 2u : 1u, s = 0, i;
    uint32_t cap = p->n < EMIT_CHUNK ? p->n : EMIT_CHUNK;
    const uint32_t **at = (const uint32_t **)(void *)dev->gx;

    if (!g_drawoh2_old) {
        // (drawoh2: GX's writer reads each vertex's words at its reference, wl_gx_direct_vertices_refs: no list of
        // addresses written and read again; the same chunks)
        for (;;) {
            const uint32_t first = fan && s > 0 ? 1u : 0u;
            uint32_t take = cap - first;

            take = take > p->n - s ? p->n - s : take;
            wl_gx_direct_primitive_begin(p->gx, first + take);
            if (first != 0) {
                wl_gx_direct_vertices_refs(words, p->seq, p->base, 1, count);
            }
            wl_gx_direct_vertices_refs(words, p->seq + s, p->base, take, count);
            wl_gx_direct_primitive_end();
            if (s + take >= p->n) {
                return;
            }
            s += take - back;
        }
    }
    for (;;) {
        uint32_t k = 0, take;

        if (fan && s > 0) {
            at[k++] = words + (size_t)p->seq[0] * count;
        }
        take = cap - k;
        take = take > p->n - s ? p->n - s : take;
        {
            // (each reference times the vertex's bytes: one multiplication, no shift; two a turn)
            const uint8_t *base = (const uint8_t *)words;
            const uint32_t *seq = p->seq + s, bytes = count * (uint32_t)sizeof *words;
            const uint32_t **to = at + k;

            for (i = 0; i + 1u < take; i += 2u) {
                const uint32_t a = seq[i] * bytes, b = seq[i + 1u] * bytes;

                to[i] = (const uint32_t *)(const void *)(base + a);
                to[i + 1u] = (const uint32_t *)(const void *)(base + b);
            }
            if (i < take) {
                to[i] = (const uint32_t *)(const void *)(base + seq[i] * bytes);
            }
            k += take;
        }
        wl_gx_direct_primitive_begin(p->gx, k);
        wl_gx_direct_vertices_words(at, k, count);
        wl_gx_direct_primitive_end();
        if (s + take >= p->n) {
            break;
        }
        s += take - back;
    }
}

// skintex: a skinned draw of more matrices than GX's ten (program.c skin_plan) sent in pieces in the draw's order, each
// the primitives that follow one another while their vertices' matrices number ten at most, its matrices loaded as GX's
// and its vertices' index words written (d3d8_skin_piece) before it is sent. A list's piece is whole primitives; a
// triangle strip's a strip of its triangles, one begun at an odd triangle led by its first vertex twice (a triangle of
// no area, then the strip's own windings); a fan or a line strip is made a list first. The words go through the FIFO
// (GX does not read them from memory), so a vertex of two pieces is written again for the second.
static bool emit_split(WlD3d8Device *dev, Prims *p, uint32_t *words, uint32_t count) {
    const uint8_t *slot = dev->skin.slot, *matrix = dev->split.matrix;
    const uint32_t keys = dev->split.keys;
    uint32_t size, prims, t, start = 0, corners, k;
    uint64_t have = 0, need = 0;
    // (each key's: whether its matrix is the piece's, 0 or 1: a triangle whose keys all are costs three loads)
    uint8_t *in = dev->split.in;
    unsigned have_n = 0;
    bool strip;

    prims_relative(p); // (the skin's slots by vertex number)
    if (!p->list && p->gx != WL_GX_DIRECT_TRIANGLE_STRIP && !prims_to_list(dev, p)) {
        return true;
    }
    memset(in, 0, sizeof dev->split.in);
    strip = !p->list;
    size = strip ? 1u : p->size;
    corners = strip ? 3u : p->size;
    prims = strip ? p->n - 2u : p->n / p->size;
    for (t = 0;; t++) {
        Prims q;

        if (corners == 3u) {
            // (the piece's matrices have them: a mesh's neighbours mostly share their nodes)
            const uint32_t *v = p->seq + t * size, *const seq = p->seq + prims * size;

            while (v < seq && (in[slot[v[0]]] & in[slot[v[1]]] & in[slot[v[2]]]) != 0) {
                v += size;
            }
            t = (uint32_t)(v - p->seq) / size;
        }
        if (t < prims) {
            const uint32_t *v = p->seq + t * size;
            unsigned j, add = 0;
            uint64_t more;

            for (j = 0, need = 0; j < corners; j++) {
                need |= 1ull << matrix[slot[v[j]]];
            }
            for (more = need & ~have; more != 0; more &= more - 1u) {
                add++;
            }
            if (have_n + add <= D3D8_SKIN_SLOTS) {
                have |= need;
                have_n += add;
                for (k = 0; add != 0 && k < keys; k++) {
                    in[k] = (uint8_t)(have >> matrix[k] & 1u);
                }
                continue;
            }
        }
        // (the piece of primitives start .. t - 1)
        q = *p;
        if (!strip) {
            q.seq = p->seq + start * size;
            q.n = (t - start) * size;
        } else if ((start & 1u) == 0) {
            q.seq = p->seq + start;
            q.n = t - start + 2u;
        } else {
            uint32_t n = t - start + 2u;

            dev->list = d3d8_grow(dev, dev->list, &dev->list_cap, n + 1u, sizeof *dev->list, false);
            if (dev->list == NULL) {
                d3d8_unsupported(dev, D3D8_UNS_MEMORY, n + 1u);
                return true;
            }
            dev->list[0] = p->seq[start];
            memcpy(dev->list + 1, p->seq + start, n * sizeof *dev->list);
            q.seq = dev->list;
            q.n = n + 1u;
        }
        d3d8_skin_piece(dev, have, q.seq, q.n, words, count);
        emit_refs(dev, &q, words, count);
        if (t >= prims) {
            return true;
        }
        start = t;
        have = need;
        for (have_n = 0; need != 0; need &= need - 1u) {
            have_n++;
        }
        for (k = 0; k < keys; k++) {
            in[k] = (uint8_t)(have >> matrix[k] & 1u);
        }
    }
}

// The draw's vertices read by GX from a vertex buffer's arrays (vbcache.c) at the references' 16-bit indices, each
// sending the colours' `count` words (the same at every vertex): the primitives in the chunks emit_words sends.
static void emit_index(WlD3d8Device *dev, const Prims *p, const uint32_t *colors, uint32_t count) {
    bool fan = p->gx == WL_GX_DIRECT_TRIANGLE_FAN;
    uint32_t back = p->list ? 0u : p->gx == WL_GX_DIRECT_TRIANGLE_STRIP ? 2u : 1u, s = 0;

    for (;;) {
        uint32_t first = fan && s > 0 ? 1u : 0u, take = EMIT_CHUNK - first;

        take = take > p->n - s ? p->n - s : take;
        wl_gx_direct_primitive_begin(p->gx, first + take);
        if (first != 0) {
            wl_gx_direct_vertices_index(p->seq, p->base, 1, colors, count);
        }
        wl_gx_direct_vertices_index(p->seq + s, p->base, take, colors, count);
        wl_gx_direct_primitive_end();
        if (s + take >= p->n) {
            break;
        }
        s += take - back;
    }
    dev->dstats.vbc_refs += p->n;
}

// skinarrays: a skinned draw's vertices read by GX from its buffer's arrays (vbcache.c) at the references' indices,
// each sending its matrix byte(s) first and the words the same at every vertex: the primitives in emit_index's chunks
static void emit_matrix_index(WlD3d8Device *dev, const Prims *p, const D3d8SkinHit *h) {
    bool fan = p->gx == WL_GX_DIRECT_TRIANGLE_FAN;
    uint32_t back = p->list ? 0u : p->gx == WL_GX_DIRECT_TRIANGLE_STRIP ? 2u : 1u, s = 0;

    for (;;) {
        uint32_t first = fan && s > 0 ? 1u : 0u, take = EMIT_CHUNK - first;

        take = take > p->n - s ? p->n - s : take;
        wl_gx_direct_primitive_begin(p->gx, first + take);
        if (first != 0) {
            wl_gx_direct_vertices_matrix_index(h->matrix, p->seq, p->base, 1, h->uniform, h->uniforms);
        }
        wl_gx_direct_vertices_matrix_index(h->matrix, p->seq + s, p->base, take, h->uniform, h->uniforms);
        wl_gx_direct_primitive_end();
        if (s + take >= p->n) {
            break;
        }
        s += take - back;
    }
    dev->dstats.ska_refs += p->n;
}

// dlist: a draw whose indices were not read (dlist.c: unchanged since an array draw read them) has them read where its
// references are needed after all
// (drawoh3: their range known already, the indices alone read, four a turn)
static void index_copy(const uint8_t *in, uint32_t count, uint32_t *s) {
    uint32_t i;

    for (i = 0; i + 3u < count; i += 4u) {
        const uint32_t a = wl_rd_le16(in + 2u * i), b = wl_rd_le16(in + 2u * i + 2u);
        const uint32_t c = wl_rd_le16(in + 2u * i + 4u), e = wl_rd_le16(in + 2u * i + 6u);

        s[i] = a;
        s[i + 1u] = b;
        s[i + 2u] = c;
        s[i + 3u] = e;
    }
    for (; i < count; i++) {
        s[i] = wl_rd_le16(in + 2u * i);
    }
}

static void indices_now(D3d8DlHit *hit, const D3d8DrawSource *src, uint32_t count, uint32_t *s) {
    uint32_t l = 0, h = 0;

    if (hit->unread) {
        if (g_drawoh3_old) {
            index_read(src->idx16, count, s, &l, &h);
        } else {
            index_copy(src->idx16, count, s);
        }
        hit->unread = false;
    }
}

// the primitives and their vertices in all that emit_index and emit_matrix_index send for p (their chunks)
static void chunks_of(const Prims *p, uint32_t *primitives, uint32_t *vertices) {
    const bool fan = p->gx == WL_GX_DIRECT_TRIANGLE_FAN;
    const uint32_t back = p->list ? 0u : p->gx == WL_GX_DIRECT_TRIANGLE_STRIP ? 2u : 1u;
    uint32_t s = 0;

    *primitives = 0;
    *vertices = 0;
    for (;;) {
        const uint32_t first = fan && s > 0 ? 1u : 0u;
        uint32_t take = EMIT_CHUNK - first;

        take = take > p->n - s ? p->n - s : take;
        (*primitives)++;
        *vertices += first + take;
        if (s + take >= p->n) {
            return;
        }
        s += take - back;
    }
}

// dlist: a draw from the arrays (rigid: h NULL, emit_index's; skinned: emit_matrix_index's) as a display list
// (dlist.c): its list of the same bytes called, else (its indices found unchanged) one recorded from the same chunks
// (gx_direct.h: into memory, nothing sent) and called. false: neither (the caller sends its primitives); a draw whose
// indices were read has them noted (its entry made, or its range noted again)
static bool emit_list(WlD3d8Device *dev, D3d8DlHit *hit, const D3d8DrawSource *src, uint32_t count, const Prims *p,
                      const uint32_t *words, uint32_t n, const D3d8SkinHit *h) {
    const uint32_t version = h != NULL ? h->version : 0u;
    const uint32_t refs = h != NULL ? dev->dstats.ska_refs : dev->dstats.vbc_refs;
    uint64_t shape;
    uint32_t primitives, vertices, bytes;
    WlGxDirectList list;
    void *room;
    bool made;

    if (!hit->keyed) {
        return false;
    }
    if (!hit->unread) {
        d3d8_dlist_noted(dev, hit);
        return false;
    }
    if (n > D3D8_DL_WORDS || (shape = wl_gx_direct_list_shape()) == 0) {
        return false;
    }
    if (d3d8_dlist_call(dev, hit, shape, p->base, words, n, version)) {
        if (h != NULL) {
            dev->dstats.ska_refs += p->n; // (the references sent, as emit_matrix_index counts them)
        } else {
            dev->dstats.vbc_refs += p->n;
        }
        return true;
    }
    chunks_of(p, &primitives, &vertices);
    bytes = wl_gx_direct_list_room(shape, n, primitives, vertices);
    if ((room = d3d8_dlist_room(dev, hit, bytes)) == NULL) {
        return false;
    }
    indices_now(hit, src, count, p->seq); // (recorded from them)
    if (!wl_gx_direct_list_begin(room, bytes)) {
        (void)d3d8_dlist_made(dev, hit, room, NULL, 0, NULL, 0, 0);
        return false;
    }
    if (h != NULL) {
        emit_matrix_index(dev, p, h);
    } else {
        emit_index(dev, p, words, n);
    }
    made = wl_gx_direct_list_end(&list);
    if (!d3d8_dlist_made(dev, hit, room, made ? &list : NULL, p->base, words, n, version)) {
        // (not recorded, or not called: the draw's primitives sent as before, counted once)
        if (h != NULL) {
            dev->dstats.ska_refs = refs;
        } else {
            dev->dstats.vbc_refs = refs;
        }
        return false;
    }
    return true;
}

// every input register a program reads (wl_xbox_vsh_inputs_read's, found once a program: its instructions are fixed)
static uint32_t program_reads(WlD3d8VertexShader *vs) {
    if (!vs->reads_made) {
        vs->reads_all = (uint32_t)wl_xbox_vsh_inputs_read(vs->program, ~0u);
        vs->reads_made = true;
    }
    return vs->reads_all;
}

// A draw's m vertices from lo (not spread) as one range into dev->inputs: a vertex buffer's converted inputs kept
// (fetchcache.c), else fetched (vertex.c); false when a range is not guest memory
static bool fetch_range(WlD3d8Device *dev, const D3d8Decl *decl, uint32_t lo, uint32_t m, const D3d8DrawSource *src,
                        uint32_t live) {
    return (src->up_va == 0 && d3d8_fetchcache_draw(dev, decl, lo, m, live, dev->inputs)) ||
           d3d8_fetch_draw(dev, decl, lo, m, NULL, m, src->up_va, src->up_stride, live, dev->inputs);
}

// A draw's m vertices from lo (not spread, not immediate mode) fetched for a program, as d3d8_draw's fetch: false (and
// reported) when one is not guest memory
static bool fetch_span(WlD3d8Device *dev, const D3d8Decl *decl, uint32_t lo, uint32_t m, const D3d8DrawSource *src) {
    uint32_t live = program_reads(dev->vs), i;

    if (fetch_range(dev, decl, lo, m, src, live)) {
        dev->dstats.fetch_ranged++;
        return true;
    }
    dev->dstats.fetch_each++;
    for (i = 0; i < m; i++) {
        if (!d3d8_fetch(dev, decl, lo + i, src->up_va, src->up_stride, dev->inputs[i])) {
            d3d8_unsupported(dev, D3D8_UNS_MEMORY, lo + i);
            return false;
        }
    }
    return true;
}

// ---- the processor's vertices -----------------------------------------------------------------------

// vertex programs the way before (wl_d3d8_set_vsh_old; program.c's d3d8_program_vertices otherwise): each vertex
// run (xbox/gpu/vsh.h) for every output, its outputs in pixels with the depth by the depth buffer's scale; a
// position the program does not take through the screen-space conversion (no clip-space capture) is the screen's as
// it is, w 1
static bool run_program(WlD3d8Device *dev, uint32_t m, const D3d8Combine *c) {
    const WlXboxVshProgram *prog = dev->vs->program;
    bool fog = d3d8_fog_table(dev) || d3d8_fog_vertex(dev);
    uint32_t i, n, projective = d3d8_projective_stages(dev, c);

    dev->outputs = d3d8_grow(dev, dev->outputs, &dev->outputs_cap, m, sizeof *dev->outputs, false);
    if (dev->outputs == NULL) {
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, m);
        return false;
    }
    wl_xbox_vsh_run_batch(prog, (const float (*)[4])dev->constants, (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])dev->inputs,
                          m, d3d8_f(dev->rs[WL_D3D8_RS_POINTSIZE]), dev->outputs, WL_XBOX_VSH_LIVE_ALL, dev->work);
    for (i = 0; i < m; i++) {
        const WlXboxVshOutput *o = &dev->outputs[i];
        D3d8Vertex *v = &dev->verts[i];

        v->x = o->position[0];
        v->y = o->position[1];
        v->depth = o->position[2] / dev->zscale;
        v->w = o->clip_captured ? o->clip[3] : 1.0f;
        color_bytes(o->d0, v->color[0]);
        color_bytes(o->d1, v->color[1]);
        if (fog) {
            // oFog: the factor itself (the table off), or the distance the table's function takes
            v->color[1][3] = byte01(d3d8_fog_table(dev) ? fog_factor(dev, fabsf(o->fog)) : o->fog);
        }
        for (n = 0; n < D3D8_STAGES; n++) {
            float t[4] = {o->t[n][0], o->t[n][1], o->t[n][2], o->t[n][3]};

            if ((projective & (1u << n)) && t[3] != 1.0f && fabsf(t[3]) > 1.0e-12f) {
                // (the texture stage's projection, s / q and t / q, made per vertex as xbox/gpu's
                // wl_nv2a_texcoord makes it)
                t[0] /= t[3];
                t[1] /= t[3];
            }
            d3d8_tex_coord(dev, n, t, c, v->tex[n]); // (texture_cube.c)
        }
        if (c->dependent != 0) {
            // a bumped reflection's lookups at the flat normal (combine.c dependent_lookups)
            float nv[3], rv[3];

            d3d8_dependent_vectors((const float (*)[4])o->t, nv, rv);
            if (c->dependent & D3D8_DEP_REFLECT) {
                d3d8_sphere_st(rv, v->tex[3]);
            }
            if (c->dependent & D3D8_DEP_NORMAL) {
                float len = sqrtf(nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2]), rgba[4];

                len = len > 1.0e-10f ? 0.5f / len : 0.0f;
                for (n = 0; n < 3; n++) {
                    rgba[n] = nv[n] * len + 0.5f;
                }
                rgba[3] = 1.0f;
                color_bytes(rgba, v->color[1]);
            }
        }
    }
    return true;
}

// the stages whose coordinates the processor's vertices are made with (bit n), and whether colour 1 is: those GX is
// sent (D3d8Combine's), every one under the switch d3d8drawselfold or a trace (d3d8_trace_draw shows them all)
static uint32_t ff_stages(const WlD3d8Device *dev, const D3d8Combine *c, bool *two) {
    bool all = g_drawself_old || dev->trace_draws != 0;

    *two = all || c->colors >= 2u;
    return all ? (1u << D3D8_STAGES) - 1u : c->texcoords & ((1u << D3D8_STAGES) - 1u);
}

// pre-transformed vertices (XYZRHW): x, y in pixels (the NV2A's border of 0.53125 added, as D3D's viewport
// offset does), z in the depth buffer's scale (0..D3DZ_MAX), RHW 1 / w
static void pretransformed(WlD3d8Device *dev, uint32_t m, const D3d8Decl *decl, const D3d8Combine *c) {
    uint32_t i, n;
    bool two;
    const uint32_t stages = ff_stages(dev, c, &two);

    for (i = 0; i < m; i++) {
        const float (*in)[4] = dev->inputs[i];
        D3d8Vertex *v = &dev->verts[i];
        float rhw = in[D3D8_VSDE_POSITION][3];

        v->x = in[D3D8_VSDE_POSITION][0] + 0.53125f;
        v->y = in[D3D8_VSDE_POSITION][1] + 0.53125f;
        v->depth = in[D3D8_VSDE_POSITION][2] / dev->zscale;
        v->w = rhw != 0.0f && rhw == rhw ? 1.0f / rhw : 1.0f;
        color_bytes(in[D3D8_VSDE_DIFFUSE], v->color[0]);
        if (two) {
            color_bytes(in[D3D8_VSDE_SPECULAR], v->color[1]);
        }
        for (n = 0; n < D3D8_STAGES; n++) {
            if (stages >> n & 1u) {
                d3d8_ff_texcoord(dev, n, decl, in, c, v->tex[n]);
            }
        }
    }
}

// fixed-function XYZ vertices the processor transforms (a projection GX cannot take)
static void transformed(WlD3d8Device *dev, uint32_t m, const D3d8Decl *decl, const D3d8Combine *c, const float *mat) {
    float hw = (float)dev->vp.width * 0.5f, hh = (float)dev->vp.height * 0.5f;
    float ox = (float)dev->vp.x + hw + 0.53125f, oy = (float)dev->vp.y + hh + 0.53125f;
    uint32_t i, n;
    bool two;
    const uint32_t stages = ff_stages(dev, c, &two);

    for (i = 0; i < m; i++) {
        const float (*in)[4] = dev->inputs[i];
        const float *p = in[D3D8_VSDE_POSITION];
        D3d8Vertex *v = &dev->verts[i];
        float clip[4], iw;

        for (n = 0; n < 4; n++) {
            clip[n] = p[0] * mat[n] + p[1] * mat[4 + n] + p[2] * mat[8 + n] + mat[12 + n];
        }
        iw = clip[3] != 0.0f ? 1.0f / clip[3] : 0.0f;
        v->x = ox + clip[0] * iw * hw;
        v->y = oy - clip[1] * iw * hh;
        v->depth = dev->vp.min_z + (dev->vp.max_z - dev->vp.min_z) * clip[2] * iw;
        v->w = clip[3];
        color_bytes(in[D3D8_VSDE_DIFFUSE], v->color[0]);
        if (two) {
            color_bytes(in[D3D8_VSDE_SPECULAR], v->color[1]);
        }
        for (n = 0; n < D3D8_STAGES; n++) {
            if (stages >> n & 1u) {
                d3d8_ff_texcoord(dev, n, decl, in, c, v->tex[n]);
            }
        }
    }
}

// The depth a + b / w over the vertices in front of the eye: exact from the nearest and farthest (in 1 / w),
// held when every other vertex is within 2^-17 of it. false: every w the same (then the depth is affine on
// the screen: orthographic is exact) or no fit holds. *behind (when false is returned): whether a vertex has w <= 0
// (or not a number), which cull_behind drops (true always under the switch d3d8drawselfold).
static bool fit_of(const WlD3d8Device *dev, uint32_t m, float *a, float *b);

static bool fit(WlD3d8Device *dev, uint32_t m, float *a, float *b, bool *behind) {
    uint32_t i, first = m;
    float w0 = 0.0f;
    bool back = false;

    *behind = true;
    if (g_drawself_old) {
        return fit_of(dev, m, a, b);
    }
    // (every w in front the same, a screen-space draw's: no fit, seen without a division at each vertex; the first
    // that differs ends the look, the fit's then)
    for (i = 0; i < m; i++) {
        float w = dev->verts[i].w;

        back = back || !(w > 0.0f);
        if (w > 1e-6f) {
            if (first == m) {
                first = i;
                w0 = w;
            } else if (w != w0) {
                break;
            }
        }
    }
    if (i == m) {
        *behind = back;
        dev->dstats.self_ortho_flat++;
        return false;
    }
    if (fit_of(dev, m, a, b)) {
        return true;
    }
    for (; i < m && !back; i++) {
        back = !(dev->verts[i].w > 0.0f);
    }
    *behind = back;
    return false;
}

static bool fit_of(const WlD3d8Device *dev, uint32_t m, float *a, float *b) {
    uint32_t i, lo = m, hi = m;
    float ulo = 0.0f, uhi = 0.0f;
    double u0, u1, d0, d1, fb, fa;

    // (each vertex's 1 / w made once, the nearest's and the farthest's kept: the same choice to the bit as comparing
    // the two made again at each vertex)
    for (i = 0; i < m; i++) {
        float w = dev->verts[i].w, u;

        if (!(w > 1e-6f)) {
            continue;
        }
        u = 1.0f / w;
        if (lo == m || u < ulo) {
            lo = i;
            ulo = u;
        }
        if (hi == m || u > uhi) {
            hi = i;
            uhi = u;
        }
    }
    if (lo == m) {
        return false;
    }
    u0 = 1.0 / (double)dev->verts[lo].w;
    u1 = 1.0 / (double)dev->verts[hi].w;
    if (!(u1 - u0 > 1e-6 * u1)) {
        return false;
    }
    d0 = dev->verts[lo].depth;
    d1 = dev->verts[hi].depth;
    fb = (d1 - d0) / (u1 - u0);
    fa = d0 - fb * u0;
    for (i = 0; i < m; i++) {
        const D3d8Vertex *v = &dev->verts[i];

        if (v->w > 1e-6f && fabs(fa + fb / (double)v->w - (double)v->depth) > 1.0 / 131072.0) {
            return false;
        }
    }
    *a = (float)fa;
    *b = (float)fb;
    return true;
}

// (draw4) whether a vertex is in front of the eye: the comparison cull_behind makes, as 0 or 1 without a branch
static inline uint32_t in_front(const D3d8Vertex *verts, uint32_t ref) {
    return verts[ref].w > 0.0f ? 1u : 0u;
}

// drops the primitives with a vertex behind the eye (w <= 0: no perspective to clip it with)
static void cull_behind(WlD3d8Device *dev, Prims *p) {
    uint32_t i, k = 0, j;

    prims_relative(p);
    if (!d3d8_draw4_off && (p->size == 3u || p->size == 2u)) {
        // (draw4: a list's primitive of three or two looked at whole, its vertices' comparisons and'ed, not one
        // branch a vertex; each kept one written where it goes, the same sequence)
        const D3d8Vertex *v = dev->verts;
        uint32_t *s = p->seq, culled = 0;
        const uint32_t n = p->n;

        if (p->size == 3u) {
            for (i = 0; i + 3u <= n; i += 3u) {
                const uint32_t a = s[i], b = s[i + 1u], c = s[i + 2u];

                if ((in_front(v, a) & in_front(v, b) & in_front(v, c)) != 0) {
                    s[k] = a;
                    s[k + 1u] = b;
                    s[k + 2u] = c;
                    k += 3u;
                } else {
                    culled++;
                }
            }
        } else {
            for (i = 0; i + 2u <= n; i += 2u) {
                const uint32_t a = s[i], b = s[i + 1u];

                if ((in_front(v, a) & in_front(v, b)) != 0) {
                    s[k] = a;
                    s[k + 1u] = b;
                    k += 2u;
                } else {
                    culled++;
                }
            }
        }
        dev->dstats.culled += culled;
        p->n = k;
        return;
    }
    for (i = 0; i + p->size <= p->n; i += p->size) {
        bool ok = true;

        for (j = 0; j < p->size; j++) {
            ok = ok && dev->verts[p->seq[i + j]].w > 0.0f;
        }
        if (ok) {
            // (moved down once a primitive before was dropped)
            for (j = 0; k != i && j < p->size; j++) {
                p->seq[k + j] = p->seq[i + j];
            }
            k += p->size;
        } else {
            dev->dstats.culled++;
        }
    }
    p->n = k;
}

// ---- the draw ---------------------------------------------------------------------------------------

void d3d8_draw(WlD3d8Device *dev, uint32_t prim, uint32_t count, const uint32_t *indices, uint32_t start,
               const D3d8DrawSource *src) {
    const D3d8Decl *decl = d3d8_decl_current(dev);
    bool programmable = dev->vs != NULL && dev->vs->program != NULL;
    bool rhw = !programmable && (dev->vs != NULL ? dev->vs->rhw
                                                 : (dev->fvf & D3D8_FVF_POSITION_MASK) == D3D8_FVF_XYZRHW);
    const bool fetch_old = d3d8_fetch_old(); // (draw4: asked once)
    bool vfog = d3d8_fog_vertex(dev) && (programmable || rhw);
    uint32_t lo = 0, hi = 0, m, i, *refs, l16 = 0, *s = NULL;
    float mat[16], alpha = 0.0f, beta = 0.0f, bias, fn = 0.0f, ff = 1.0f;
    bool xf = false, ortho = false, persp_fog = false, sparse = false, ranged = false, direct = false;
    bool sparse16 = false, slotted = false, vbc = false, cached = false, behind = true;
    bool skv = false, skcached = false, planned = false;
    int skstate = D3D8_SKA_NONE;
    D3d8SkinHit ska;
    D3d8CachedDraw cd;
    D3d8VbcArrays vba;
    D3d8Combine comb;
    Prims p;
    Emit e;
    WlGxDirectLayout layout;
    float proj[4][4];
    D3d8StencilDraw sten;
    D3d8FfDraw ffd;
    D3d8ProgramPlan plan;
    D3d8DlHit dlh; // (dlist: the draw's indices kept, dlist.c)

    if (g_drawoh3_old) {
        memset(&ffd, 0, sizeof ffd);
        memset(&dlh, 0, sizeof dlh);
    } else {
        // (drawoh3: what the draw reads of them when nothing sets them: d3d8_ff_begin and d3d8_dlist_indices clear
        // their own, the rest of a hit read only once it is keyed)
        ffd.gx_lit = false;
        dlh.entry = NULL;
        dlh.unread = false;
        dlh.keyed = false;
    }
    d3d8_batch_change(dev, src->imm == NULL); // (immediate mode's pending draws drawn first: batch.c)
    if (count == 0 || (dev->in_begin && src->imm == NULL)) {
        return;
    }
    if (dev->skip_last != 0 && (dev->frame == dev->trace_frame || (dev->skip_first & 0x80000000u) != 0) &&
        dev->stats.draws + 1u >= (dev->skip_first & 0x7FFFFFFFu) && dev->stats.draws + 1u <= dev->skip_last) {
        dev->stats.draws++; // (a diagnostic: wl_d3d8_trace_skip, the trace's numbering kept)
        return;
    }
    dev->draw++; // (the textures this draw takes are not given back for room until the next: memory.c)
    // ---- the vertices the draw references, fetched once
    if (src->imm != NULL) {
        m = src->imm_n != 0 ? src->imm_n : count;
    } else if (src->idx16 != NULL) {
        // (16-bit indices, device.c: read once into the sequence the primitives take, their range found as they are
        // read; the base vertex added to the range only, the references being relative to its smallest)
        uint32_t h16 = 0;

        s = seq_room(dev, prims_room(prim, count));
        if (s == NULL) {
            return;
        }
        // (dlist: indices an array draw read and kept unchanged since are read only where their references are
        // needed: indices_now; dlist.c)
        if (g_drawoh2_old || !d3d8_dlist_indices(dev, src, prim, count, &l16, &h16, &dlh) ) {
            index_read(src->idx16, count, s, &l16, &h16);
            dlh.l16 = l16;
            dlh.h16 = h16;
        }
        lo = l16 + src->idx_base;
        hi = h16 + src->idx_base;
        m = h16 - l16 + 1u;
        direct = true;
        if (m > 2u * count + 256u) {
            // (spread far apart: each distinct one fetched once, the references their slots in place; as 32-bit
            // indices with the base vertex, as device.c made them before, only when fetched one at a time)
            direct = false;
            sparse16 = true;
            sparse = true;
            m = count;
        }
    } else if (indices != NULL) {
        lo = 0xFFFFFFFFu;
        for (i = 0; i < count; i++) {
            lo = indices[i] < lo ? indices[i] : lo;
            hi = indices[i] > hi ? indices[i] : hi;
        }
        m = hi - lo + 1u;
        if (m > 2u * count + 256u) {
            // (indices spread far apart: each reference fetched, a vertex used twice twice; the fetch of now takes
            // each distinct index once)
            sparse = true;
            m = count;
        }
    } else {
        m = count;
        lo = start;
    }
    dev->inputs = d3d8_grow(dev, dev->inputs, &dev->inputs_cap, m, sizeof *dev->inputs, false);
    dev->verts = dev->inputs != NULL ? d3d8_grow(dev, dev->verts, &dev->verts_cap, m, sizeof *dev->verts, false) : dev->verts;
    dev->refs = dev->verts != NULL ? d3d8_grow(dev, dev->refs, &dev->refs_cap, count + 1u, sizeof *dev->refs, false) : NULL;
    if (dev->inputs == NULL || dev->verts == NULL || dev->refs == NULL) {
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, m);
        return;
    }
    refs = dev->refs;
    // (a draw whose vertices a vertex buffer's arrays may give, vbcache.c: fetched only once it is known not to be one)
    vbc = !sparse && src->imm == NULL && src->up_va == 0 && programmable && (direct || indices == NULL) &&
          m <= 65536u && dev->vs->shape.xf != D3D8_VSH_XF_NONE && !dev->vsh_old && !fetch_old &&
          d3d8_vbcache_on(dev);
    // (skinarrays: a skinned draw whose buffer's arrays may give its vertices, vbcache.c: fetched once that is known)
    skv = !sparse && src->imm == NULL && src->up_va == 0 && programmable && (direct || indices == NULL) &&
          m <= 65536u && dev->vs->shape.xf == D3D8_VSH_XF_NONE && dev->vs->shape.skin != 0 && !dev->skin_old &&
          !dev->vsh2_old && !dev->vsh_old && !fetch_old && !d3d8_skinarrays_old() && d3d8_vbcache_on(dev);
    if (!vbc && !skv) {
        indices_now(&dlh, src, count, s); // (dlist: not a draw from the arrays after all)
    }
    if (src->imm == NULL && !fetch_old && !vbc && !skv) {
        // each element's bytes a range, converted by a loop of its type; of the registers no element gives, those the
        // program or the fixed function reads; spread indices each distinct one once (refs the slots)
        uint32_t live = programmable ? program_reads(dev->vs) : D3D8_FF_INPUTS;

        if (!sparse) {
            ranged = fetch_range(dev, decl, lo, m, src, live);
        } else {
            const uint32_t *uniq = NULL;
            uint32_t n = sparse16 ? distinct(dev, s, count, s, src->idx_base, &uniq)
                                  : distinct(dev, indices, count, refs, 0, &uniq);

            ranged = n != 0 && d3d8_fetch_draw(dev, decl, lo, hi - lo + 1u, uniq, n, src->up_va, src->up_stride, live,
                                               dev->inputs);
            m = ranged ? n : m;
            if (sparse16 && n != 0 && !ranged) {
                // (each reference fetched after all: its index again from its slot)
                for (i = 0; i < count; i++) {
                    s[i] = uniq[s[i]] - src->idx_base;
                }
            }
        }
    }
    if (sparse16 && !ranged) {
        // (fetched one at a time: the 32-bit indices with the base vertex)
        dev->order = d3d8_grow(dev, dev->order, &dev->order_cap, count, sizeof *dev->order, false);
        if (dev->order == NULL) {
            d3d8_unsupported(dev, D3D8_UNS_MEMORY, count);
            return;
        }
        for (i = 0; i < count; i++) {
            dev->order[i] = s[i] + src->idx_base;
        }
        indices = dev->order;
    }
    slotted = sparse16 && ranged;
    if (vbc || skv) {
        // (fetch_span's, when the draw's vertices are made after all)
    } else if (ranged) {
        dev->dstats.fetch_ranged++;
    } else {
        dev->dstats.fetch_each++;
        for (i = 0; i < m && (const void *)src->imm != (const void *)dev->inputs; i++) { // (batch.c's: there already)
            if (src->imm != NULL) {
                memcpy(dev->inputs[i], src->imm[i], sizeof dev->inputs[i]);
            } else if (!d3d8_fetch(dev, decl, sparse ? indices[i] : lo + i, src->up_va, src->up_stride, dev->inputs[i])) {
                d3d8_unsupported(dev, D3D8_UNS_MEMORY, sparse ? indices[i] : lo + i);
                return;
            }
        }
    }
    // the references of the draw's vertices, in its order
    if (g_draw_old) {
        if (!(ranged && sparse)) {
            for (i = 0; i < count; i++) {
                refs[i] = indices != NULL && !sparse ? indices[i] - lo : i;
            }
        }
        if (!prims_make(dev, prim, refs, count, &p)) {
            return;
        }
    } else {
        // (written straight into the primitives' sequence: 16-bit indices there already)
        if (!prims_shape(dev, prim, count, &p)) {
            return;
        }
        if (direct) {
            dev->dstats.index_draws++;
            if (l16 != 0 && g_drawoh2_old) {
                index_relative(s, count, l16);
                dev->dstats.index_based++;
            } else if (l16 != 0) {
                p.base = l16; // (made relative only where the vertices' numbers are needed: prims_relative)
                dev->dstats.index_based++;
            }
        } else if (slotted) {
            dev->dstats.index_draws++; // (each reference its distinct index's slot, written in place)
        } else {
            s = seq_room(dev, prims_room(prim, count));
            if (s == NULL) {
                return;
            }
            if (ranged && sparse) {
                memcpy(s, refs, count * sizeof *s);
            } else if (indices != NULL && !sparse) {
                for (i = 0; i < count; i++) {
                    s[i] = indices[i] - lo;
                }
            } else {
                for (i = 0; i < count; i++) {
                    s[i] = i;
                }
            }
        }
        prims_order(&p, prim, count, s);
    }

    d3d8_frame_open(dev);
    (void)d3d8_target_draw(dev); // (the surface drawn into takes the EFB: target.c)
    if (dev->gx_dirty) {
        wl_gx_direct_begin();
        dev->gx_dirty = false;
    }
    if (!programmable && !rhw && d3d8_fog_vertex(dev)) {
        d3d8_unsupported(dev, D3D8_UNS_TEXGEN, 0x10000u); // (fixed-function vertex fog: not drawn)
    }
    if (!d3d8_combine(dev, vfog, &comb)) {
        return;
    }
    if (!d3d8_stencil_begin(dev, &sten)) {
        return; // (stencil.c: a test that fails everywhere)
    }
    bias = d3d8_depth_bias(dev);
    memset(&e, 0, sizeof e);
    e.decl = decl;
    e.comb = &comb;
    e.texcoords = comb.texcoords;
    e.programmable = programmable;
    if (g_drawoh3_old) {
        memset(proj, 0, sizeof proj);
    }

    if (!programmable && !rhw) {
        composite(dev, mat);
        xf = depth_of_w(mat, &alpha, &beta, &ortho);
        // (blending, lighting and the camera space of generated coordinates: light.c)
        d3d8_ff_begin(dev, m, decl, xf && comb.colors == 1, &ffd);
    }
    if (!xf && programmable) {
        if (skv) {
            // skinarrays: a buffer drawn before from its arrays, its stand-in vertices alone fetched and planned
            // (dev->ska: a draw of them, its own count's minimums), else every vertex fetched (vbcache.c)
            const uint32_t live = program_reads(dev->vs);
            uint32_t at[D3D8_SKA_STANDINS], j;

            skstate = d3d8_vbcache_skin_find(dev, decl, lo, m, decl->regs & live & ((1u << D3D8_REGS) - 1u), &ska);
            if (skstate == D3D8_SKA_HIT) {
                for (j = 0; j < ska.n; j++) {
                    at[j] = lo + ska.at[j];
                }
                if (d3d8_fetch_draw(dev, decl, lo, m, at, ska.n, 0, 0, live, dev->inputs)) {
                    dev->ska = &ska;
                    skcached = d3d8_program_plan(dev, ska.n, decl, false, &sten, bias, &plan) &&
                               d3d8_program_vertices(dev, ska.n, &comb, true, false) &&
                               d3d8_vbcache_skin_use(dev, &ska);
                    dev->ska = NULL;
                }
                planned = skcached;
            }
            if (!skcached && !fetch_span(dev, decl, lo, m, src)) {
                return;
            }
        }
        if (!skcached) {
            // (planmemo2: the vertices' source, program.c's per-vertex work kept by it)
            d3d8_plan_source(dev, sparse || src->imm != NULL || src->up_va != 0 ? D3D8_PLAN_NO_SOURCE : lo);
            planned = d3d8_program_plan(dev, m, decl, src->imm != NULL, &sten, bias, &plan);
        }
    }
    if (xf) {
        // ---- GX's transform unit
        float pos[3][4], range = dev->vp.max_z - dev->vp.min_z;
        unsigned r, k;

        if (!g_drawoh3_old) {
            memset(proj, 0, sizeof proj); // (drawoh3: only where the projection is made here)
        }
        if (ortho) {
            float c = 1.0f / mat[15];

            for (r = 0; r < 3; r++) {
                for (k = 0; k < 4; k++) {
                    pos[r][k] = mat[4 * k + r] * c;
                }
            }
            proj[0][0] = 1.0f;
            proj[1][1] = 1.0f;
            proj[2][2] = range;
            proj[2][3] = dev->vp.min_z - 1.0f - bias;
            proj[3][3] = 1.0f;
        } else {
            for (k = 0; k < 4; k++) {
                pos[0][k] = mat[4 * k];
                pos[1][k] = mat[4 * k + 1];
                pos[2][k] = -mat[4 * k + 3];
            }
            proj[0][0] = 1.0f;
            proj[1][1] = 1.0f;
            proj[2][2] = 1.0f - dev->vp.min_z - range * alpha + bias;
            proj[2][3] = range * beta;
            proj[3][2] = -1.0f;
            planes(dev->vp.min_z + range * alpha, range * beta, &fn, &ff);
            persp_fog = true;
        }
        wl_gx_direct_position_matrix((const float (*)[4])pos);
        wl_gx_direct_projection((const float (*)[4])proj, ortho);
        d3d8_view_apply(dev, false);
        dev->dstats.xf_draws++;
    } else if (planned) {
        // ---- a vertex program's position on GX's transform unit, its other outputs the processor's (program.c), or
        // nothing of its vertices the processor's: read by GX from the vertex buffer's arrays (vbcache.c; skinarrays: a
        // skinned draw's made from its stand-ins above)
        cached = !skcached && vbc && d3d8_program_cached(dev, m, &comb, decl, &cd) &&
                 d3d8_vbcache_find(dev, decl, lo, m, cd.regs, &cd.derived, &vba);
        if (!skcached && !cached && vbc && !fetch_span(dev, decl, lo, m, src)) {
            return;
        }
        if (!skcached && !cached && !d3d8_program_vertices(dev, m, &comb, true, src->imm != NULL)) {
            return;
        }
        if (skstate == D3D8_SKA_MAKE) {
            skcached = d3d8_vbcache_skin_make(dev, &ska); // (skinarrays: the arrays made from this draw's words)
        }
        e.cpu = true;
        e.world = true;
        persp_fog = plan.perspective;
        fn = plan.fog_near;
        ff = plan.fog_far;
        wl_gx_direct_position_matrix((const float (*)[4])plan.pos);
        wl_gx_direct_projection((const float (*)[4])plan.proj, !plan.perspective);
        d3d8_view_apply(dev, true);
    } else {
        // ---- the processor's
        float a = 0.0f, b = 0.0f, w = (float)dev->cfg.width, h = (float)dev->cfg.height;

        if (!g_drawoh3_old) {
            memset(proj, 0, sizeof proj); // (drawoh3: only where the projection is made here)
        }
        indices_now(&dlh, src, count, s); // (dlist: its own primitives, culled here)
        if (vbc && !fetch_span(dev, decl, lo, m, src)) {
            return;
        }
        if (programmable) {
            if (dev->vsh_old ? !run_program(dev, m, &comb) : !d3d8_program_vertices(dev, m, &comb, false, src->imm != NULL)) {
                return;
            }
        } else if (rhw) {
            pretransformed(dev, m, decl, &comb);
        } else {
            transformed(dev, m, decl, &comb, mat);
        }
        if (programmable || rhw) {
            d3d8_stencil_depths(dev, &sten, m); // (the others' depths from the viewport stencil.c set)
        }
        e.cpu = true;
        e.perspective = fit(dev, m, &a, &b, &behind);
        if (src->merged && !d3d8_batch_whole(dev, m, e.perspective, &comb)) {
            return; // (batch.c draws the merged draws one at a time)
        }
        if (e.perspective) {
            proj[0][0] = 2.0f / w;
            proj[0][2] = 1.0f;
            proj[1][1] = -2.0f / h;
            proj[1][2] = -1.0f;
            proj[2][2] = 1.0f - (a - bias);
            proj[2][3] = b;
            proj[3][2] = -1.0f;
            planes(a, b, &fn, &ff);
            persp_fog = true;
            dev->dstats.perspective++;
        } else {
            for (i = 0; i < m && (bias != 0.0f || g_drawself_old); i++) {
                dev->verts[i].depth -= bias; // (less 0: the same depth)
            }
            proj[0][0] = 2.0f / w;
            proj[0][3] = -1.0f;
            proj[1][1] = -2.0f / h;
            proj[1][3] = 1.0f;
            proj[2][2] = 1.0f;
            proj[3][3] = 1.0f;
            dev->dstats.orthographic++;
            if (behind || g_drawself_old) {
                if (!prims_to_list(dev, &p)) {
                    return;
                }
                cull_behind(dev, &p);
            } else {
                dev->dstats.self_ortho_kept++; // (no vertex behind the eye: the strip or fan as it is, none culled)
            }
        }
        wl_gx_direct_position_matrix(NULL);
        wl_gx_direct_projection((const float (*)[4])proj, !e.perspective);
        d3d8_view_apply(dev, true);
        dev->dstats.cpu_draws++;
    }
    d3d8_raster_apply(dev, persp_fog, fn, ff);
    d3d8_stencil_raster(dev, &sten);
    memset(&layout, 0, sizeof layout);
    layout.colors = comb.colors;
    layout.texcoords = comb.texcoords;
    d3d8_ff_layout(&ffd, &layout);
    if (cached) {
        // (v0 and the coordinates sent read from the arrays at each vertex's index)
        layout.indexed = (uint16_t)(1u << WL_GX_DIRECT_ARRAY_POSITION);
        for (i = 0; i < D3D8_STAGES; i++) {
            layout.indexed |= (dev->words.sent >> i & 1u) ? (uint16_t)(1u << (WL_GX_DIRECT_ARRAY_TEXCOORD0 + i)) : 0u;
        }
        // (approxenv: the normal GX lights colour 0 from, and the colours made once, from the arrays too)
        // (spheremap: the normal GX's texgen makes a reflection's coordinate from)
        layout.indexed |= cd.derived.lit || cd.derived.spheremap ? (uint16_t)(1u << WL_GX_DIRECT_ARRAY_NORMAL) : 0u;
        for (i = 0; i < 2u; i++) {
            layout.indexed |= (cd.derived.colors >> i & 1u) ? (uint16_t)(1u << (WL_GX_DIRECT_ARRAY_COLOR0 + i)) : 0u;
        }
    } else if (skcached) {
        layout.indexed = ska.indexed; // (skinarrays: the kept words read from the arrays, each matrix byte sent)
    }
    d3d8_program_layout(dev, &layout); // (wl_gx_direct_layout, as a program's words have it: program.c)
    d3d8_ff_lighting(&ffd);
    if (cached) {
        d3d8_program_cached_volume(dev, &cd.derived, &vba, m); // (sphere2: a volume's mean r from v0's array, program.c)
    }
    d3d8_volume_bind(dev, &comb, e.cpu, m, decl);
    if (!cached && !skcached) {
        indices_now(&dlh, src, count, s); // (dlist: the draw's primitives made from its references)
    }
    if (cached) {
        d3d8_vbcache_arrays(dev, &vba);
        if (!emit_list(dev, &dlh, src, count, &p, cd.colors, cd.count, NULL)) {
            indices_now(&dlh, src, count, s);
            emit_index(dev, &p, cd.colors, cd.count);
        }
    } else if (skcached) {
        d3d8_vbcache_skin_arrays(&ska);
        if (!emit_list(dev, &dlh, src, count, &p, ska.uniform, ska.uniforms, &ska)) {
            indices_now(&dlh, src, count, s);
            emit_matrix_index(dev, &p, &ska);
        }
    } else if (fetch_old || !emit_words(dev, &e, &p, &layout, m)) {
        dev->dstats.emit_structs++;
        prims_relative(&p);
        emit(dev, &e, &p);
    }
    dev->stats.draws++;
    dev->stats.vertices += count;
    if (dev->trace_draws != 0 && dev->frame >= dev->trace_frame) {
        d3d8_trace_draw(dev, prim, count, m, programmable, rhw, !e.cpu || e.world);
    }
}

void d3d8_trace_draw(WlD3d8Device *dev, uint32_t prim, uint32_t count, uint32_t m, bool programmable, bool rhw,
                     bool xf) {
    char line[900];
    int n;
    uint32_t s, words[D3D8_PS_WORDS];

    dev->trace_draws--;
    n = snprintf(line, sizeof line, "draw %u.%u: prim %u count %u verts %u %s ps %d into %08x", (unsigned)dev->frame,
                 (unsigned)dev->stats.draws, (unsigned)prim, (unsigned)count, (unsigned)m,
                 programmable ? (xf ? "program-xf" : "program") : rhw ? "rhw" : xf ? "xf" : "ff-cpu", dev->ps_on ? 1 : 0,
                 dev->x.current > 0 ? (unsigned)dev->x.targets[dev->x.current - 1].data_va : 0u);
    n += snprintf(line + n, sizeof line - (size_t)n, " fog %u/%u blend %u:%u/%u", (unsigned)dev->rs[WL_D3D8_RS_FOGENABLE],
                  (unsigned)dev->rs[WL_D3D8_RS_FOGTABLEMODE], (unsigned)dev->rs[WL_D3D8_RS_ALPHABLENDENABLE],
                  (unsigned)dev->rs[WL_D3D8_RS_SRCBLEND], (unsigned)dev->rs[WL_D3D8_RS_DESTBLEND]);
    // (the vertex format, blending and the states that can hide a draw)
    n += snprintf(line + n, sizeof line - (size_t)n, " fvf %x vb %u lit %u cull %u cw %x sf %x/%x/%x/%x/%x w %.1f %.1f %.1f",
                  (unsigned)(dev->vs != NULL ? 0xFFFFFFFFu : dev->fvf), (unsigned)dev->rs[WL_D3D8_RS_VERTEXBLEND],
                  (unsigned)dev->rs[WL_D3D8_RS_LIGHTING], (unsigned)dev->rs[WL_D3D8_RS_CULLMODE],
                  (unsigned)dev->rs[WL_D3D8_RS_COLORWRITEENABLE], (unsigned)dev->rs[WL_D3D8_RS_STENCILFUNC],
                  (unsigned)dev->rs[WL_D3D8_RS_STENCILREF], (unsigned)dev->rs[WL_D3D8_RS_STENCILMASK],
                  (unsigned)dev->rs[WL_D3D8_RS_STENCILWRITEMASK], (unsigned)dev->rs[WL_D3D8_RS_STENCILPASS],
                  (double)dev->transform[6][12], (double)dev->transform[6][13], (double)dev->transform[6][14]);
    n += snprintf(line + n, sizeof line - (size_t)n, " z %u:%x/%u at %u:%x/%x st %u",
                  (unsigned)dev->rs[WL_D3D8_RS_ZENABLE], (unsigned)dev->rs[WL_D3D8_RS_ZFUNC],
                  (unsigned)dev->rs[WL_D3D8_RS_ZWRITEENABLE], (unsigned)dev->rs[WL_D3D8_RS_ALPHATESTENABLE],
                  (unsigned)dev->rs[WL_D3D8_RS_ALPHAFUNC], (unsigned)dev->rs[WL_D3D8_RS_ALPHAREF],
                  (unsigned)dev->rs[WL_D3D8_RS_STENCILENABLE]);
    if (dev->ps_on) {
        uint32_t k, modes = 0, combiners = 0;

        d3d8_ps_words(dev, words);
        for (k = 0; k < D3D8_PS_WORDS; k++) {
            modes = d3d8_ps_rs[k] == WL_D3D8_RS_PSTEXTUREMODES ? words[k] : modes;
            combiners = d3d8_ps_rs[k] == WL_D3D8_RS_PSCOMBINERCOUNT ? words[k] : combiners;
        }
        n += snprintf(line + n, sizeof line - (size_t)n,
                      " [modes %05x count %05x final %08x %08x; present %x unavailable %x tev %06x approx %x]",
                      (unsigned)modes, (unsigned)combiners, (unsigned)words[8], (unsigned)words[9],
                      (unsigned)dev->trace_ps[0], (unsigned)dev->trace_ps[1], (unsigned)dev->trace_ps[2],
                      (unsigned)dev->trace_ps[3]);
        memset(dev->trace_ps, 0, sizeof dev->trace_ps);
        n += snprintf(line + n, sizeof line - (size_t)n, " c0 %08x %08x %08x %08x c1 %08x %08x %08x %08x",
                      (unsigned)words[10], (unsigned)words[11], (unsigned)words[12], (unsigned)words[13],
                      (unsigned)words[18], (unsigned)words[19], (unsigned)words[20], (unsigned)words[21]);
        {
            // (the combiners' words on a line of their own: alpha in/out, rgb in/out, final constants)
            char w[600];
            int k2 = 0;

            for (k = 0; k < D3D8_PS_WORDS && k2 >= 0 && (size_t)k2 < sizeof w; k++) {
                if (k < 8 || (k >= 26 && k != 53 && k != 54)) {
                    k2 += snprintf(w + k2, sizeof w - (size_t)k2, " %u:%x", (unsigned)k, (unsigned)words[k]);
                }
            }
            WL_LOG_I(D3D8_TAG, "draw %u.%u words%s", (unsigned)dev->frame, (unsigned)dev->stats.draws, w);
        }
    }
    for (s = 0; s < D3D8_STAGES && n > 0 && (size_t)n < sizeof line; s++) {
        if (dev->tex_bound[s]) {
            n += snprintf(line + n, sizeof line - (size_t)n, " t%u %08x/%08x", (unsigned)s,
                          (unsigned)dev->tex[s].format, (unsigned)dev->tex[s].data_va);
        }
    }
    if (!dev->ps_on && n > 0 && (size_t)n < sizeof line) {
        // (the fixed-function stages: colour op/arg1/arg2, alpha op/arg1/arg2, coordinate index; lighting, factor)
        n += snprintf(line + n, sizeof line - (size_t)n, " lit %u tf %08x fvf %x/%u", (unsigned)dev->rs[WL_D3D8_RS_LIGHTING],
                      (unsigned)dev->rs[WL_D3D8_RS_TEXTUREFACTOR], (unsigned)dev->fvf, (unsigned)dev->stream[0].stride);
        if (dev->rs[WL_D3D8_RS_LIGHTING] != 0 && n > 0 && (size_t)n < sizeof line) {
            // (the lighting's inputs: lights on, the ambient, colour vertex and the diffuse's source, the material)
            const WlD3d8Material *mt = &dev->material;

            n += snprintf(line + n, sizeof line - (size_t)n,
                          " [lights %02x amb %08x cv %u dms %u ams %u; md %.2f %.2f %.2f ma %.2f %.2f %.2f me %.2f %.2f %.2f]",
                          (unsigned)dev->lights_on, (unsigned)dev->rs[WL_D3D8_RS_AMBIENT],
                          (unsigned)dev->rs[WL_D3D8_RS_COLORVERTEX], (unsigned)dev->rs[WL_D3D8_RS_DIFFUSEMATERIALSOURCE],
                          (unsigned)dev->rs[WL_D3D8_RS_AMBIENTMATERIALSOURCE], (double)mt->diffuse[0],
                          (double)mt->diffuse[1], (double)mt->diffuse[2], (double)mt->ambient[0], (double)mt->ambient[1],
                          (double)mt->ambient[2], (double)mt->emissive[0], (double)mt->emissive[1],
                          (double)mt->emissive[2]);
        }
        for (s = 0; s < D3D8_STAGES && n > 0 && (size_t)n < sizeof line; s++) {
            const uint32_t *t = dev->tss[s];
            if (t[WL_D3D8_TSS_COLOROP] <= 1u) {
                break;
            }
            n += snprintf(line + n, sizeof line - (size_t)n, " s%u %u:%x,%x/%u:%x,%x c%x", (unsigned)s,
                          (unsigned)t[WL_D3D8_TSS_COLOROP], (unsigned)t[WL_D3D8_TSS_COLORARG1],
                          (unsigned)t[WL_D3D8_TSS_COLORARG2], (unsigned)t[WL_D3D8_TSS_ALPHAOP],
                          (unsigned)t[WL_D3D8_TSS_ALPHAARG1], (unsigned)t[WL_D3D8_TSS_ALPHAARG2],
                          (unsigned)t[WL_D3D8_TSS_TEXCOORDINDEX]);
        }
    }
    // (not of program.c's words: dev->verts has no colours then)
    if (n > 0 && (size_t)n < sizeof line && !xf && m > 0 && dev->words.draw != dev->draw) {
        const D3d8Vertex *v = &dev->verts[0];

        snprintf(line + n, sizeof line - (size_t)n,
                 " | v0 %.1f %.1f d %.4f w %.3f c %02x%02x%02x%02x %02x%02x%02x%02x t %.3f %.3f, %.3f %.3f, %.3f %.3f, %.3f %.3f",
                 (double)v->x, (double)v->y, (double)v->depth, (double)v->w, v->color[0][0], v->color[0][1],
                 v->color[0][2], v->color[0][3], v->color[1][0], v->color[1][1], v->color[1][2], v->color[1][3],
                 (double)v->tex[0][0], (double)v->tex[0][1], (double)v->tex[1][0], (double)v->tex[1][1],
                 (double)v->tex[2][0], (double)v->tex[2][1], (double)v->tex[3][0], (double)v->tex[3][1]);
    }
    WL_LOG_I(D3D8_TAG, "%s", line);
}
