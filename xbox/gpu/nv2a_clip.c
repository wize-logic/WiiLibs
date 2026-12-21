// SPDX-License-Identifier: MIT
// The triangles GX's setup cannot colour right, found and cut on the processor (nv2a_clip.h).

#include "xbox/gpu/nv2a_clip.h"

#include <float.h>
#include <math.h>
#include <string.h>

#include "wl/base/endian.h"

// the guard band's half-width in w (GX.pdf 5.3 p36-37, Figure 5-3)
#define GUARD 2.0f
// the least w a cut keeps (where the near plane would let a vertex reach the eye)
#define W_LEAST 1.0e-5f

typedef struct Vertex {
    uint32_t w[WL_NV2A_CLIP_WORDS];
} Vertex;

static inline float word_float(uint32_t word) {
    float f;

    memcpy(&f, &word, sizeof f);
    return f;
}

// (clipfloat) the float a vertex's word holds, loaded as a float: the same bits as word_float(*p), without the
// word's way through the stack (a store and a load of it: the processor has no move between its integer and
// floating-point registers)
// (a float type that may alias the words: devkitPPC's GCC 16 makes a 4-byte memcpy an integer load and the stack's
// store and load, where a float lvalue is one lfs)
typedef float AliasFloat __attribute__((may_alias));

static inline float word_float_at(const void *p) {
    return *(const AliasFloat *)p;
}

// (clipfloat) a big-endian float of the positions' bytes: word_float(wl_rd_be32(p)), loaded as a float where the
// processor's order is the bytes'
static inline float be_float_at(const uint8_t *p) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return word_float_at(p);
#else
    return word_float(wl_rd_be32(p));
#endif
}

// (the clip guard's loops over vertices, each made twice from one body: `old` a constant, clipfloatold's
// WlNv2aClipForm.float_old: the word loaded and moved to a float, as before)
static inline __attribute__((always_inline)) float vertex_float(const uint32_t *p, bool old) {
    return old ? word_float(*p) : word_float_at(p);
}

static inline __attribute__((always_inline)) float position_float(const uint8_t *p, bool old) {
    return old ? word_float(wl_rd_be32(p)) : be_float_at(p);
}

static uint32_t float_word(float f) {
    uint32_t word;

    memcpy(&word, &f, sizeof word);
    return word;
}

// the vertex in GX's clip space
static void clip_of(const WlNv2aClipForm *f, const uint32_t *v, float out[4]) {
    float x = word_float(v[0]), y = word_float(v[1]), z = word_float(v[2]);
    unsigned r;

    for (r = 0; r < 4; r++) {
        out[r] = f->m[r][0] * x + f->m[r][1] * y + f->m[r][2] * z + f->m[r][3];
    }
}

// the near plane's distance (inside >= 0): z' >= -w'
static float near_distance(const float c[4]) {
    return c[2] + c[3];
}

// the largest difference of an 8-bit colour component between two vertices
static unsigned color_spread(const WlNv2aClipForm *f, const uint32_t *a, const uint32_t *b) {
    unsigned i, k, most = 0;

    for (i = f->color_at; i < (unsigned)f->color_at + f->colors; i++) {
        for (k = 0; k < 32; k += 8) {
            int d = (int)((a[i] >> k) & 0xFFu) - (int)((b[i] >> k) & 0xFFu);
            unsigned m = (unsigned)(d < 0 ? -d : d);

            most = m > most ? m : most;
        }
    }
    return most;
}

// the most GX's screen-space interpolation strays from the perspective one along an edge whose ends' w are wa and
// wb (both above 0), as a share of the edge's spread: (sqrt(r) - 1) / (sqrt(r) + 1), r their ratio (at the screen
// point where the perspective fraction is 1 / (1 + sqrt(r)))
static float ratio_error(float wa, float wb) {
    float s = sqrtf(wa > wb ? wa / wb : wb / wa);

    return (s - 1.0f) / (s + 1.0f);
}

// how far GX's screen-space colour strays from the perspective one along an edge, at most: the spread times
// (sqrt(r) - 1) / (sqrt(r) + 1), r the ends' ratio of w (both in front of the eye)
static float edge_error(const WlNv2aClipForm *f, const uint32_t *a, float wa, const uint32_t *b, float wb) {
    unsigned spread = color_spread(f, a, b);

    if (spread == 0 || !(wa > 0.0f) || !(wb > 0.0f)) {
        return 0.0f;
    }
    return (float)spread * ratio_error(wa, wb);
}

// whether all three lie outside one of GX's planes (x, y within +-w, z' within -w .. 0)
static bool rejected(const float *const c[3]) {
    unsigned plane, i;

    for (plane = 0; plane < 6; plane++) {
        bool all = true;

        for (i = 0; i < 3 && all; i++) {
            float x = c[i][0], y = c[i][1], z = c[i][2], w = c[i][3];
            bool out = plane == 0   ? x > w
                       : plane == 1 ? x < -w
                       : plane == 2 ? y > w
                       : plane == 3 ? y < -w
                       : plane == 4 ? z < -w
                                    : z > 0.0f;

            all = out;
        }
        if (all) {
            return true;
        }
    }
    return false;
}

// a clip-space corner's geometry: WL_NV2A_CLIP_CASE_NONFINITE (alone), _NEAR, _HUGE (|v| <= FLT_MAX is false for
// NaN and the infinities: no -ffast-math here)
static unsigned corner_case(const float c[4]) {
    float x = fabsf(c[0]), y = fabsf(c[1]), z = fabsf(c[2]), w = c[3];
    unsigned result = 0;

    if (!(x <= FLT_MAX && y <= FLT_MAX && z <= FLT_MAX && fabsf(w) <= FLT_MAX)) {
        return WL_NV2A_CLIP_CASE_NONFINITE;
    }
    if (!(w > 0.0f) || near_distance(c) < 0.0f) {
        result |= WL_NV2A_CLIP_CASE_NEAR;
    } else if (x > WL_NV2A_CLIP_HUGE_RATIO * w || y > WL_NV2A_CLIP_HUGE_RATIO * w) {
        result |= WL_NV2A_CLIP_CASE_HUGE;
    }
    if (x > WL_NV2A_CLIP_HUGE || y > WL_NV2A_CLIP_HUGE || z > WL_NV2A_CLIP_HUGE || fabsf(w) > WL_NV2A_CLIP_HUGE) {
        result |= WL_NV2A_CLIP_CASE_HUGE;
    }
    return result;
}

// Whether corner_case(c) is 0, its tests folded: |x|, |y|, |z| and w no more than WL_NV2A_CLIP_HUGE (each false for
// NaN, and the bound finite: none NaN or infinite), w above 0 and z' + w not below 0 (finite, so neither NaN), and
// |x|, |y| no more than WL_NV2A_CLIP_HUGE_RATIO w (finite: w is at most WL_NV2A_CLIP_HUGE), the same comparisons
// corner_case makes, in an order that leaves at the first a corner fails.
static inline __attribute__((always_inline)) bool corner_clear(float cx, float cy, float cz, float w) {
    float x = fabsf(cx), y = fabsf(cy), z = fabsf(cz), rw = WL_NV2A_CLIP_HUGE_RATIO * w;

    return w > 0.0f && w <= WL_NV2A_CLIP_HUGE && cz + w >= 0.0f && x <= WL_NV2A_CLIP_HUGE &&
           y <= WL_NV2A_CLIP_HUGE && z <= WL_NV2A_CLIP_HUGE && x <= rw && y <= rw;
}

unsigned wl_nv2a_clip_position(const WlNv2aClipForm *form, const float p[3]) {
    float c[4];
    unsigned r;

    for (r = 0; r < 4; r++) {
        c[r] = form->m[r][0] * p[0] + form->m[r][1] * p[1] + form->m[r][2] * p[2] + form->m[r][3];
    }
    return corner_case(c);
}

bool wl_nv2a_clip_box(const WlNv2aClipForm *form, const float lo[3], const float hi[3]) {
    unsigned k;

    for (k = 0; k < 8u; k++) {
        float p[3] = {(k & 1u) ? hi[0] : lo[0], (k & 2u) ? hi[1] : lo[1], (k & 4u) ? hi[2] : lo[2]};

        if (wl_nv2a_clip_position(form, p) != 0) {
            return false;
        }
    }
    return true;
}

uint8_t wl_nv2a_clip_code(const WlNv2aClipForm *form, const uint32_t *v) {
    float c[4];
    unsigned kind, code = 0;

    clip_of(form, v, c);
    kind = corner_case(c);
    if (kind & WL_NV2A_CLIP_CASE_NONFINITE) {
        return WL_NV2A_CLIP_CODE_NONFINITE;
    }
    // (rejected()'s planes, in its order and its comparisons)
    code |= c[0] > c[3] ? 1u << 0 : 0u;
    code |= c[0] < -c[3] ? 1u << 1 : 0u;
    code |= c[1] > c[3] ? 1u << 2 : 0u;
    code |= c[1] < -c[3] ? 1u << 3 : 0u;
    code |= c[2] < -c[3] ? 1u << 4 : 0u;
    code |= c[2] > 0.0f ? 1u << 5 : 0u;
    code |= kind != 0 ? WL_NV2A_CLIP_CODE_CASE : 0u;
    return (uint8_t)code;
}

// Whether edge_error(f, a, wa, b, wb) > WL_NV2A_CLIP_TOLERANCE, without the square root where it cannot be (casefast):
// edge_error is the spread times (sqrt(r) - 1) / (sqrt(r) + 1), below 1 (or 1 where it rounds so: the tolerance
// not passed either way), so a spread of at most the tolerance never passes it; and ends' w within 1.125 of each other
// (r <= 1.125: 255 (sqrt(1.125) - 1) / (sqrt(1.125) + 1) = 7.51) never pass it with any spread (8-bit components).
static inline __attribute__((always_inline)) bool edge_over(const WlNv2aClipForm *f, const uint32_t *a, float wa,
                                                            const uint32_t *b, float wb) {
    if (!(wa > 0.0f) || !(wb > 0.0f) || (wa <= 1.125f * wb && wb <= 1.125f * wa)) {
        return false;
    }
    return color_spread(f, a, b) > (unsigned)WL_NV2A_CLIP_TOLERANCE &&
           edge_error(f, a, wa, b, wb) > WL_NV2A_CLIP_TOLERANCE;
}

// wl_nv2a_clip_case's verdict from its corners in GX's clip space (k) and their corner_case bits ORed (geometry);
// fast: the edges by edge_over
static inline __attribute__((always_inline)) unsigned case_from(const WlNv2aClipForm *form, const uint32_t *a,
                                                                const uint32_t *b, const uint32_t *c,
                                                                const float *const k[3], unsigned geometry, bool fast) {
    unsigned i, behind = 0, out = 0, result = 0;

    if (geometry & WL_NV2A_CLIP_CASE_NONFINITE) {
        return WL_NV2A_CLIP_CASE_NONFINITE;
    }
    for (i = 0; i < 3; i++) {
        if (!(k[i][3] > 0.0f)) {
            behind++;
        }
        if (!(k[i][3] > 0.0f) || near_distance(k[i]) < 0.0f || fabsf(k[i][0]) > GUARD * k[i][3] ||
            fabsf(k[i][1]) > GUARD * k[i][3]) {
            out++;
        }
    }
    if (rejected(k)) {
        return WL_NV2A_CLIP_CASE_REJECTED;
    }
    if (out != 0) {
        result |= WL_NV2A_CLIP_CASE_GUARD;
    }
    result |= geometry;
    if (form->colors == 0) {
        return result;
    }
    if (behind != 0) {
        if (color_spread(form, a, b) != 0 || color_spread(form, a, c) != 0) {
            result |= WL_NV2A_CLIP_CASE_STRADDLING;
        }
        return result;
    }
    if (fast ? edge_over(form, a, k[0][3], b, k[1][3]) || edge_over(form, b, k[1][3], c, k[2][3]) ||
                   edge_over(form, c, k[2][3], a, k[0][3])
             : edge_error(form, a, k[0][3], b, k[1][3]) > WL_NV2A_CLIP_TOLERANCE ||
                   edge_error(form, b, k[1][3], c, k[2][3]) > WL_NV2A_CLIP_TOLERANCE ||
                   edge_error(form, c, k[2][3], a, k[0][3]) > WL_NV2A_CLIP_TOLERANCE) {
        result |= WL_NV2A_CLIP_CASE_AFFINE;
    }
    return result;
}

static inline __attribute__((always_inline)) uint32_t clip_codes(const WlNv2aClipForm *form, const uint8_t *positions,
                                                                 const uint16_t *elements, uint32_t n, uint8_t *code,
                                                                 bool old) {
    const float m00 = form->m[0][0], m01 = form->m[0][1], m02 = form->m[0][2], m03 = form->m[0][3];
    const float m10 = form->m[1][0], m11 = form->m[1][1], m12 = form->m[1][2], m13 = form->m[1][3];
    const float m20 = form->m[2][0], m21 = form->m[2][1], m22 = form->m[2][2], m23 = form->m[2][3];
    const float m30 = form->m[3][0], m31 = form->m[3][1], m32 = form->m[3][2], m33 = form->m[3][3];
    uint32_t i, any = 0;

    for (i = 0; i < n; i++) {
        uint32_t e = elements != NULL ? elements[i] : i;
        const uint8_t *p = positions + (size_t)e * 12u;
        float x = position_float(p, old), y = position_float(p + 4, old), z = position_float(p + 8, old);
        // (clip_of's sums, in its order)
        float cx = m00 * x + m01 * y + m02 * z + m03, cy = m10 * x + m11 * y + m12 * z + m13;
        float cz = m20 * x + m21 * y + m22 * z + m23, cw = m30 * x + m31 * y + m32 * z + m33;
        unsigned k = 0;

        if (!corner_clear(cx, cy, cz, cw)) {
            float c[4] = {cx, cy, cz, cw};

            if (corner_case(c) & WL_NV2A_CLIP_CASE_NONFINITE) {
                code[e] = WL_NV2A_CLIP_CODE_NONFINITE;
                any |= WL_NV2A_CLIP_CODE_NONFINITE;
                continue;
            }
            k = WL_NV2A_CLIP_CODE_CASE;
        }
        // (wl_nv2a_clip_code's planes, in its comparisons)
        k |= cx > cw ? 1u << 0 : 0u;
        k |= cx < -cw ? 1u << 1 : 0u;
        k |= cy > cw ? 1u << 2 : 0u;
        k |= cy < -cw ? 1u << 3 : 0u;
        k |= cz < -cw ? 1u << 4 : 0u;
        k |= cz > 0.0f ? 1u << 5 : 0u;
        code[e] = (uint8_t)k;
        any |= k;
    }
    return any;
}

uint32_t wl_nv2a_clip_codes(const WlNv2aClipForm *form, const uint8_t *positions, const uint16_t *elements, uint32_t n,
                            uint8_t *code) {
    return form->float_old ? clip_codes(form, positions, elements, n, code, true)
                           : clip_codes(form, positions, elements, n, code, false);
}

unsigned wl_nv2a_clip_case(const WlNv2aClipForm *form, const uint32_t *a, const uint32_t *b, const uint32_t *c) {
    const uint32_t *v[3] = {a, b, c};
    float clip[3][4];
    const float *k[3] = {clip[0], clip[1], clip[2]};
    unsigned i, geometry = 0;

    for (i = 0; i < 3; i++) {
        clip_of(form, v[i], clip[i]);
        geometry |= corner_case(clip[i]);
    }
    return case_from(form, a, b, c, k, geometry, false);
}

// ---- the cuts ---------------------------------------------------------------------------------------

static void sphere_st(const uint32_t *d, float st[2]);
static void sphere_direction_of(const float st[2], uint32_t *d);

// the point a fraction t of the way from a to b in clip space: every float word linear in t (the position, so
// the clip-space position, and the coordinates GX iterates for the perspective), each colour byte rounded
static void lerp(const WlNv2aClipForm *f, const uint32_t *a, const uint32_t *b, float t, uint32_t *out) {
    unsigned i, k;

    for (i = 0; i < f->words; i++) {
        if (i >= f->color_at && i < (unsigned)f->color_at + f->colors) {
            uint32_t word = 0;

            for (k = 0; k < 32; k += 8) {
                float ca = (float)((a[i] >> k) & 0xFFu), cb = (float)((b[i] >> k) & 0xFFu);
                float v = ca + (cb - ca) * t + 0.5f;
                unsigned byte = v <= 0.0f ? 0u : v >= 255.0f ? 255u : (unsigned)v;

                word |= (uint32_t)byte << k;
            }
            out[i] = word;
        } else {
            float fa = word_float(a[i]), fb = word_float(b[i]);

            out[i] = float_word(fa + (fb - fa) * t);
        }
    }
    for (k = 0; f->spheres >> k; k++) {
        if (f->spheres & (1u << k)) {
            float sa[2], sb[2], st[2];

            sphere_st(&a[3u + 3u * k], sa);
            sphere_st(&b[3u + 3u * k], sb);
            st[0] = sa[0] + (sb[0] - sa[0]) * t;
            st[1] = sa[1] + (sb[1] - sa[1]) * t;
            sphere_direction_of(st, &out[3u + 3u * k]);
        }
    }
}

// a sphere map's (s, t) from its direction as GX's generator makes them: normalize(d + (0, 0, 1)).xy / 2 + 1/2
// (WlGxDirectLayout.texcoords_sphere); straight behind, the disc's edge (wl_nv2a_sphere_coordinates)
static void sphere_st(const uint32_t *d, float st[2]) {
    float x = word_float(d[0]), y = word_float(d[1]), z = word_float(d[2]) + 1.0f;
    float length = sqrtf(x * x + y * y + z * z);

    if (!(length > 1.0e-6f)) {
        st[0] = 0.5f;
        st[1] = 1.0f;
        return;
    }
    st[0] = x / length * 0.5f + 0.5f;
    st[1] = y / length * 0.5f + 0.5f;
}

// ...and back: the unit direction d whose half-way vector with (0, 0, 1) is u = (2 s - 1, 2 t - 1, uz), d = 2 uz u - (0, 0, 1)
static void sphere_direction_of(const float st[2], uint32_t *d) {
    float ux = 2.0f * st[0] - 1.0f, uy = 2.0f * st[1] - 1.0f, r2 = ux * ux + uy * uy, uz;

    if (r2 > 1.0f) {
        float k = 1.0f / sqrtf(r2);

        ux *= k, uy *= k, r2 = 1.0f;
    }
    uz = sqrtf(1.0f - r2);
    d[0] = float_word(2.0f * uz * ux);
    d[1] = float_word(2.0f * uz * uy);
    d[2] = float_word(2.0f * uz * uz - 1.0f);
}

// the order two vertices are taken in for a cut, so that the two triangles sharing an edge cut it alike
static bool before(const WlNv2aClipForm *f, const uint32_t *a, const uint32_t *b) {
    return memcmp(a, b, (size_t)f->words * sizeof a[0]) < 0;
}

static void out_put(WlNv2aClip *c, const uint32_t *v) {
    memcpy(c->out[c->out_n], v, (size_t)c->form.words * sizeof v[0]);
    c->out_list[c->out_n] = c->out[c->out_n];
    c->out_n++;
}

static void out_flush(WlNv2aClip *c) {
    if (c->out_n != 0 && c->emit != NULL) {
        c->emit(c->user, c->out_list, c->out_n);
    }
    c->out_n = 0;
}

static void out_triangle(WlNv2aClip *c, const uint32_t *a, const uint32_t *b, const uint32_t *d) {
    if (c->out_n + 3u > WL_NV2A_CLIP_OUT) {
        out_flush(c);
    }
    out_put(c, a);
    out_put(c, b);
    out_put(c, d);
}

// a triangle the cut made
static void cut_triangle(WlNv2aClip *c, const uint32_t *a, const uint32_t *b, const uint32_t *d) {
    out_triangle(c, a, b, d);
    c->counts.sent_triangles++;
}

// a polygon's edge crossing a plane (inside >= 0): the point there, taken from the inside end so that the two
// triangles sharing the edge make the same one
static void plane_point(const WlNv2aClipForm *f, const uint32_t *in, float din, const uint32_t *out, float dout,
                        uint32_t *at) {
    lerp(f, in, out, din / (din - dout), at);
}

// a cut polygon's corners, at most (a triangle cut by the six planes)
enum { POLY_MAX = 3 + 6 };

// a clip-space point's distance inside one of the cut's planes (inside >= 0): 0 GX's near plane, 1 w >= W_LEAST,
// then the geometry's: 2 the near plane inset (WL_NV2A_CLIP_NEAR_INSET), 3 .. 6 the guard band's x' <= G w,
// x' >= -G w, y' <= G w, y' >= -G w (G WL_NV2A_CLIP_GUARD_CUT)
static float plane_distance(unsigned plane, const float c[4]) {
    switch (plane) {
    case 0: return near_distance(c);
    case 1: return c[3] - W_LEAST;
    case 2: return near_distance(c) - WL_NV2A_CLIP_NEAR_INSET * c[3];
    case 3: return WL_NV2A_CLIP_GUARD_CUT * c[3] - c[0];
    case 4: return WL_NV2A_CLIP_GUARD_CUT * c[3] + c[0];
    case 5: return WL_NV2A_CLIP_GUARD_CUT * c[3] - c[1];
    default: return WL_NV2A_CLIP_GUARD_CUT * c[3] + c[1];
    }
}

// the polygon cut to one plane (plane_distance); its corners left (all of them when none is outside), POLY_MAX at
// most. A convex polygon gains one corner a plane, but one with corners far out (|x| 1e9 and more beside a plane
// near the eye) loses so much to rounding that its cut corners zigzag across the next plane, which then crosses
// it four times and more (eleven corners seen): the corners past POLY_MAX are left out (a polygon already wrong).
// A distance that is not finite (corners near FLT_MAX: inf - inf) makes no point: the polygon is dropped.
static unsigned plane_clip(const WlNv2aClipForm *f, unsigned plane, Vertex *poly, unsigned n, Vertex *out) {
    float d[POLY_MAX];
    unsigned i, m = 0;

    for (i = 0; i < n; i++) {
        float cl[4];

        clip_of(f, poly[i].w, cl);
        d[i] = plane_distance(plane, cl);
        if (!(fabsf(d[i]) <= FLT_MAX)) {
            return 0;
        }
    }
    for (i = 0; i < n && m < POLY_MAX; i++) {
        unsigned j = (i + 1u) % n;

        if (d[i] >= 0.0f) {
            out[m++] = poly[i];
        }
        if (m < POLY_MAX && (d[i] >= 0.0f) != (d[j] >= 0.0f)) {
            if (d[i] >= 0.0f) {
                plane_point(f, poly[i].w, d[i], poly[j].w, d[j], out[m].w);
            } else {
                plane_point(f, poly[j].w, d[j], poly[i].w, d[i], out[m].w);
            }
            m++;
        }
    }
    return m;
}

// the share of the tolerance an edge's pieces are held to (edge_points), so that their colours' rounding to bytes
// keeps each within the tolerance when its own ends are looked at again (edge_cut)
#define MARGIN 0.85f

// The points an edge in front of the eye is cut at, in order from a to b (none: GX colours it right), `pieces`
// pieces (0: as many as GX's colours need, `most` + 1 at most, `most` within WL_NV2A_CLIP_EDGE_POINTS). Along an edge whose colours
// are S apart and whose w runs D, a piece from w0 to w1 strays S (sqrt(w1) - sqrt(w0))^2 / |D| at most (its
// spread S |w1 - w0| / |D| times ratio_error, (sqrt(w1) - sqrt(w0)) / (sqrt(w1) + sqrt(w0))): pieces even in
// sqrt(w) stray alike, the whole edge's error over the square of their count, the fewest that keep each within
// the tolerance (long near the eye, where the colour changes little for a large change of w). Its ends alone
// decide, taken in one order (before), so the two triangles sharing the edge cut it at the same points.
static unsigned edge_points(const WlNv2aClipForm *f, const uint32_t *a, const uint32_t *b,
                            uint32_t (*points)[WL_NV2A_CLIP_WORDS], unsigned pieces, unsigned most) {
    const uint32_t *p = a, *q = b;
    bool turned = before(f, b, a);
    float cp[4], cq[4], error, rp, rq;
    unsigned n, i;

    if (turned) {
        p = b;
        q = a;
    }
    clip_of(f, p, cp);
    clip_of(f, q, cq);
    error = edge_error(f, p, cp[3], q, cq[3]);
    if (error <= WL_NV2A_CLIP_TOLERANCE || cp[3] == cq[3]) {
        return 0;
    }
    if (pieces == 0) {
        float k = ceilf(sqrtf(error / (MARGIN * WL_NV2A_CLIP_TOLERANCE)));

        most = most < WL_NV2A_CLIP_EDGE_POINTS ? most : WL_NV2A_CLIP_EDGE_POINTS;
        pieces = k > (float)(most + 1u) ? most + 1u : (unsigned)k;
    }
    n = pieces - 1u;
    rp = sqrtf(cp[3]);
    rq = sqrtf(cq[3]);
    for (i = 0; i < n; i++) {
        unsigned at = turned ? n - i : i + 1u;
        float r = rp + (rq - rp) * (float)at / (float)pieces;

        lerp(f, p, q, (r * r - cp[3]) / (cq[3] - cp[3]), points[i]);
    }
    return n;
}

// an edge's middle point for the error (edge_points' two pieces; false: GX colours it right)
static bool edge_middle(const WlNv2aClipForm *f, const uint32_t *a, const uint32_t *b, uint32_t *mid) {
    return edge_points(f, a, b, (uint32_t (*)[WL_NV2A_CLIP_WORDS])mid, 2, 1) != 0;
}

static float triangle_error(const WlNv2aClipForm *f, const uint32_t *a, const uint32_t *b, const uint32_t *d) {
    float ca[4], cb[4], cd[4], e0, e1, e2;

    clip_of(f, a, ca);
    clip_of(f, b, cb);
    clip_of(f, d, cd);
    e0 = edge_error(f, a, ca[3], b, cb[3]);
    e1 = edge_error(f, b, cb[3], d, cd[3]);
    e2 = edge_error(f, d, cd[3], a, ca[3]);
    return e0 > e1 ? (e0 > e2 ? e0 : e2) : (e1 > e2 ? e1 : e2);
}

// A triangle the sewing made, sent; or, where an edge across the strip is still off (the colours differ across
// it, a corner fanned to a far side: its own edges' pieces already within), its edges that are off cut at their
// middle point and the halves taken again, WL_NV2A_CLIP_LEVELS deep at most. Each cut point depends on its edge's
// ends alone, as edge_points', so a triangle beside it cuts the edge alike.
static void sewn(WlNv2aClip *c, const uint32_t *a, const uint32_t *b, const uint32_t *d, unsigned level) {
    Vertex m[3];
    bool cut[3];
    const uint32_t *v[3] = {a, b, d};
    unsigned n, k;

    if (!c->pieces || level + 1u >= WL_NV2A_CLIP_LEVELS ||
        triangle_error(&c->form, a, b, d) <= WL_NV2A_CLIP_TOLERANCE) {
        cut_triangle(c, a, b, d);
        return;
    }
    cut[0] = edge_middle(&c->form, a, b, m[0].w);
    cut[1] = edge_middle(&c->form, b, d, m[1].w);
    cut[2] = edge_middle(&c->form, d, a, m[2].w);
    n = (unsigned)cut[0] + (unsigned)cut[1] + (unsigned)cut[2];
    if (n == 0) {
        cut_triangle(c, a, b, d);
        return;
    }
    c->counts.deepest = level + 1u > c->counts.deepest ? level + 1u : c->counts.deepest;
    if (n == 3) {
        sewn(c, a, m[0].w, m[2].w, level + 1u);
        sewn(c, m[0].w, b, m[1].w, level + 1u);
        sewn(c, m[2].w, m[1].w, d, level + 1u);
        sewn(c, m[0].w, m[1].w, m[2].w, level + 1u);
        return;
    }
    // (turned so that the cut edges come first: edge k runs v[k] -> v[k + 1])
    for (k = 0; k < 3; k++) {
        if (n == 1 ? cut[k] : (cut[k] && cut[(k + 1u) % 3u])) {
            break;
        }
    }
    k = k < 3u ? k : 0u; // (always found: n is 1 or 2)
    if (n == 1) {
        sewn(c, v[k], m[k].w, v[(k + 2u) % 3u], level + 1u);
        sewn(c, m[k].w, v[(k + 1u) % 3u], v[(k + 2u) % 3u], level + 1u);
    } else {
        sewn(c, v[k], m[k].w, m[(k + 1u) % 3u].w, level + 1u);
        sewn(c, v[k], m[(k + 1u) % 3u].w, v[(k + 2u) % 3u], level + 1u);
        sewn(c, m[k].w, v[(k + 1u) % 3u], m[(k + 1u) % 3u].w, level + 1u);
    }
}

// A convex polygon in front of the eye (its corners in turn), its edges cut where GX's colours would stray
// (edge_points), sewn up from its corner nearest the eye to its farthest along the two ways round, each step to
// the nearer of their next points: each triangle spans the w of about one piece of an edge, a strip across the
// depth (a beam seen along its length: a ladder of rungs).
static void sew(WlNv2aClip *c, const uint32_t *const *corners, unsigned n, unsigned level) {
    uint32_t (*loop)[WL_NV2A_CLIP_WORDS] = c->loop[level];
    float w[WL_NV2A_CLIP_LOOP];
    unsigned i, j, total = 0, low = 0, high = 0, m;

    // (the loop: each corner, then its edge's points, in the polygon's turn; each edge's points within the room
    // the corners after it leave)
    for (i = 0; i < n; i++) {
        memcpy(loop[total++], corners[i], sizeof loop[0]);
        if (c->pieces) {
            total += edge_points(&c->form, corners[i], corners[(i + 1u) % n], &loop[total], 0,
                                 WL_NV2A_CLIP_LOOP - total - (n - 1u - i));
        }
    }
    for (i = 0; i < total; i++) {
        float cl[4];

        clip_of(&c->form, loop[i], cl);
        w[i] = cl[3];
        low = w[i] < w[low] ? i : low;
        high = w[i] > w[high] ? i : high;
    }
    // (positions round the loop from the nearest corner: m the farthest's; i the way forward's front, j the way
    // back's, the triangles between them sent; each triangle's corners in the loop's order, the polygon's turn)
#define AT(pos) loop[(low + (pos)) % total]
    // (both fronts begin at the nearest corner, j at total for it: the first step makes no triangle. The way
    // forward's later steps while the way back has not moved do: (i, i + 1, the nearest corner); before
    // guardclip they were lost, a hole wherever the way forward took two steps first, a cut triangle of no
    // pieces whose next corner forward was the nearer one sent as nothing at all; guardclipold as before)
    m = (high + total - low) % total;
    i = 0;
    j = total;
    while (j - i > 1u) {
        bool forward = i >= m ? false : j <= m ? true : w[(low + i + 1u) % total] <= w[(low + j - 1u) % total];

        if (forward) {
            if (j != total || (i != 0 && (c->cut & WL_NV2A_CLIP_GEOMETRY))) {
                sewn(c, AT(i), AT(i + 1u), AT(j), level);
            }
            i++;
        } else {
            if (i != 0 || j != total) {
                sewn(c, AT(i), AT(j - 1u), AT(j), level);
            }
            j--;
        }
    }
#undef AT
}

// A triangle GX cannot draw right: cut to the near plane (the geometry's cut: inset, and to the guard band, so
// that GX clips none of it), then sewn up, its edges cut in pieces for their colours where `pieces`.
static void triangle_cut(WlNv2aClip *c, const uint32_t *a, const uint32_t *b, const uint32_t *d, bool pieces) {
    static const uint8_t colour_planes[] = {0, 1}, geometry_planes[] = {2, 1, 3, 4, 5, 6};
    const uint8_t *planes = (c->cut & WL_NV2A_CLIP_GEOMETRY) ? geometry_planes : colour_planes;
    unsigned planes_n = (c->cut & WL_NV2A_CLIP_GEOMETRY) ? sizeof geometry_planes : sizeof colour_planes;
    Vertex poly[POLY_MAX], next[POLY_MAX];
    const uint32_t *corners[POLY_MAX];
    unsigned n = 3, i, plane;

    c->counts.cut_triangles++;
    c->pieces = pieces;
    // (the form's words alone: a vertex has no more, and the cut reads no more)
    memcpy(poly[0].w, a, (size_t)c->form.words * sizeof a[0]);
    memcpy(poly[1].w, b, (size_t)c->form.words * sizeof a[0]);
    memcpy(poly[2].w, d, (size_t)c->form.words * sizeof a[0]);
    for (plane = 0; plane < planes_n && n >= 3; plane++) {
        n = plane_clip(&c->form, planes[plane], poly, n, next);
        memcpy(poly, next, sizeof poly[0] * n);
    }
    for (i = 0; i < n; i++) {
        corners[i] = poly[i].w;
    }
    if (n >= 3) {
        sew(c, corners, n, 0);
    }
}

// ---- the stream -------------------------------------------------------------------------------------

void wl_nv2a_clip_begin(WlNv2aClip *c, const WlNv2aClipForm *form, unsigned cut, WlNv2aClipEmit emit,
                        void *user) {
    c->form = *form;
    if (c->form.words > WL_NV2A_CLIP_WORDS) {
        c->form.words = WL_NV2A_CLIP_WORDS;
    }
    c->emit = emit;
    c->emit_run = NULL;
    c->user = user;
    c->cut = (uint8_t)cut;
    c->tail = false;
    c->found = false;
    c->seen = 0;
    c->carried_clear = c->batch_clear = false;
    c->out_n = 0;
    c->counts.draws++;
}

// the vertex numbered i (the batch's from `first` on, else one kept)
static const uint32_t *vertex_at(const WlNv2aClip *c, const uint32_t *const *v, uint32_t first, uint32_t i) {
    return i >= first ? v[i - first] : c->last[i & 3u];
}

// (a fan's first, as a vertex number: triangle_nums)
#define APEX UINT32_MAX

// the triangle vertex i completes (GX's order: a strip's odd ones turned, as GX culls them), if any, by its vertices'
// numbers (APEX: a fan's first kept, c->apex)
static inline __attribute__((always_inline)) bool triangle_nums(const WlNv2aClip *c, uint32_t first, uint32_t i,
                                                                uint32_t t[3], bool *second) {
    *second = false;
    switch (c->form.prim) {
    case WL_GX_DIRECT_TRIANGLES:
        if (i % 3u != 2u) {
            return false;
        }
        t[0] = i - 2u, t[1] = i - 1u, t[2] = i;
        return true;
    case WL_GX_DIRECT_TRIANGLE_STRIP:
        if (i < 2u) {
            return false;
        }
        if ((i - 2u) & 1u) {
            t[0] = i - 1u, t[1] = i - 2u;
        } else {
            t[0] = i - 2u, t[1] = i - 1u;
        }
        t[2] = i;
        return true;
    case WL_GX_DIRECT_TRIANGLE_FAN:
        if (i < 2u) {
            return false;
        }
        t[0] = first == 0 ? 0u : APEX;
        t[1] = i - 1u, t[2] = i;
        return true;
    case WL_GX_DIRECT_QUADS:
        // (two triangles, (0, 1, 2) and (0, 2, 3), both completed by the quad's last vertex here)
        if (i % 4u != 3u) {
            return false;
        }
        t[0] = i - 3u, t[1] = i - 2u, t[2] = i - 1u;
        *second = true;
        return true;
    default:
        return false;
    }
}

// the vertex numbered i, or a fan's first kept (APEX)
static inline const uint32_t *vertex_num(const WlNv2aClip *c, const uint32_t *const *v, uint32_t first, uint32_t i) {
    return i == APEX ? c->apex : vertex_at(c, v, first, i);
}

// the triangle vertex i completes (GX's order: a strip's odd ones turned, as GX culls them), if any
static bool triangle_of(const WlNv2aClip *c, const uint32_t *const *v, uint32_t first, uint32_t i,
                        const uint32_t *t[3], bool *second) {
    uint32_t n[3];

    if (!triangle_nums(c, first, i, n, second)) {
        return false;
    }
    t[0] = vertex_num(c, v, first, n[0]), t[1] = vertex_num(c, v, first, n[1]), t[2] = vertex_num(c, v, first, n[2]);
    return true;
}

// (casefast) a corner's bits for its triangles' cases: rejected()'s planes (bits 0..5, its comparisons), outside
// the guard band or the near plane as wl_nv2a_clip_case counts `out` (CORNER_OUT), w not above 0 (CORNER_BEHIND)
enum { CORNER_OUT = 1u << 6, CORNER_BEHIND = 1u << 7 };

static inline __attribute__((always_inline)) uint8_t corner_bits(const float k[4]) {
    float x = k[0], y = k[1], z = k[2], w = k[3];
    unsigned b = 0;

    b |= x > w ? 1u << 0 : 0u;
    b |= x < -w ? 1u << 1 : 0u;
    b |= y > w ? 1u << 2 : 0u;
    b |= y < -w ? 1u << 3 : 0u;
    b |= z < -w ? 1u << 4 : 0u;
    b |= z > 0.0f ? 1u << 5 : 0u;
    b |= !(w > 0.0f) ? CORNER_BEHIND : 0u;
    b |= !(w > 0.0f) || near_distance(k) < 0.0f || fabsf(x) > GUARD * w || fabsf(y) > GUARD * w ? CORNER_OUT : 0u;
    return (uint8_t)b;
}

// (casefast) The batch's corners in GX's clip space, their corner_case and corner_bits, each vertex once: those from
// `from` (the batch's first - 3) by number - from, c->corner, and a fan's first, c->apex_corner
static inline __attribute__((always_inline)) void corners_make_as(WlNv2aClip *c, const uint32_t *const *v,
                                                                  uint32_t first, unsigned n, uint32_t from, bool old) {
    const WlNv2aClipForm *f = &c->form;
    const float m00 = f->m[0][0], m01 = f->m[0][1], m02 = f->m[0][2], m03 = f->m[0][3];
    const float m10 = f->m[1][0], m11 = f->m[1][1], m12 = f->m[1][2], m13 = f->m[1][3];
    const float m20 = f->m[2][0], m21 = f->m[2][1], m22 = f->m[2][2], m23 = f->m[2][3];
    const float m30 = f->m[3][0], m31 = f->m[3][1], m32 = f->m[3][2], m33 = f->m[3][3];
    float (*corner)[4] = c->corner;
    uint8_t *kind = c->corner_kind, *bits = c->corner_bits;
    uint32_t i;

    for (i = from; i < first + n; i++) {
        const uint32_t *p = vertex_at(c, v, first, i);
        float x = vertex_float(&p[0], old), y = vertex_float(&p[1], old), z = vertex_float(&p[2], old);
        // (clip_of's sums, in its order; the matrix in registers: the corners' stores may not change it)
        float cx = m00 * x + m01 * y + m02 * z + m03, cy = m10 * x + m11 * y + m12 * z + m13;
        float cz = m20 * x + m21 * y + m22 * z + m23, cw = m30 * x + m31 * y + m32 * z + m33;
        float *k = corner[i - from];

        k[0] = cx, k[1] = cy, k[2] = cz, k[3] = cw;
        kind[i - from] = corner_clear(cx, cy, cz, cw) ? 0u : (uint8_t)corner_case(k);
        // (inside every plane, in front of the eye: no plane's bit, not behind, not out, |x| and |y| within w)
        bits[i - from] = cw > 0.0f && cx <= cw && cx >= -cw && cy <= cw && cy >= -cw && cz >= -cw && cz <= 0.0f
                             ? 0u
                             : corner_bits(k);
    }
    if (c->form.prim == WL_GX_DIRECT_TRIANGLE_FAN && first != 0) {
        clip_of(&c->form, c->apex, c->apex_corner);
        c->apex_kind = (uint8_t)corner_case(c->apex_corner);
        c->apex_bits = corner_bits(c->apex_corner);
    }
}

static void corners_make(WlNv2aClip *c, const uint32_t *const *v, uint32_t first, unsigned n, uint32_t from) {
    if (c->form.float_old) {
        corners_make_as(c, v, first, n, from, true);
    } else {
        corners_make_as(c, v, first, n, from, false);
    }
}

// (casefast) wl_nv2a_clip_case of the triangle of vertices numbered t0, t1, t2, from the corners made: the same
// tests in its order (a corner NaN or infinite; outside one plane whole; any out; behind), each corner's bits made once
static inline __attribute__((always_inline)) unsigned case_nums(const WlNv2aClip *c, const uint32_t *const *v,
                                                                uint32_t first, uint32_t from, uint32_t t0,
                                                                uint32_t t1, uint32_t t2) {
    const WlNv2aClipForm *form = &c->form;
    unsigned ka = t0 == APEX ? c->apex_kind : c->corner_kind[t0 - from], kb = c->corner_kind[t1 - from];
    unsigned kc = c->corner_kind[t2 - from];
    unsigned ba = t0 == APEX ? c->apex_bits : c->corner_bits[t0 - from], bb = c->corner_bits[t1 - from];
    unsigned bc = c->corner_bits[t2 - from], any = ba | bb | bc, result;
    const uint32_t *a, *b, *d;
    float wa, wb, wd;

    if ((ka | kb | kc) & WL_NV2A_CLIP_CASE_NONFINITE) {
        return WL_NV2A_CLIP_CASE_NONFINITE;
    }
    if (ba & bb & bc & 0x3Fu) {
        return WL_NV2A_CLIP_CASE_REJECTED;
    }
    result = (any & CORNER_OUT) ? WL_NV2A_CLIP_CASE_GUARD : 0u;
    result |= ka | kb | kc;
    if (form->colors == 0) {
        return result;
    }
    a = vertex_num(c, v, first, t0), b = vertex_at(c, v, first, t1), d = vertex_at(c, v, first, t2);
    if (any & CORNER_BEHIND) {
        if (color_spread(form, a, b) != 0 || color_spread(form, a, d) != 0) {
            result |= WL_NV2A_CLIP_CASE_STRADDLING;
        }
        return result;
    }
    wa = t0 == APEX ? c->apex_corner[3] : c->corner[t0 - from][3];
    wb = c->corner[t1 - from][3], wd = c->corner[t2 - from][3];
    if (edge_over(form, a, wa, b, wb) || edge_over(form, b, wb, d, wd) || edge_over(form, d, wd, a, wa)) {
        result |= WL_NV2A_CLIP_CASE_AFFINE;
    }
    return result;
}

// the batch's vertices kept for the triangles the next batches complete
static void keep(WlNv2aClip *c, const uint32_t *const *v, unsigned n) {
    unsigned i, from = n > 4u ? n - 4u : 0u;

    if (c->seen == 0 && n != 0) {
        memcpy(c->apex, v[0], (size_t)c->form.words * sizeof v[0][0]);
    }
    for (i = from; i < n; i++) {
        memcpy(c->last[(c->seen + i) & 3u], v[i], (size_t)c->form.words * sizeof v[0][0]);
    }
    c->seen += n;
    // (the last ones and a fan's first all clear when the batch was: corners_clear)
    c->carried_clear = c->batch_clear;
    c->batch_clear = false;
}

// the colour cut's cases
#define CASES_COLOURS (WL_NV2A_CLIP_CASE_STRADDLING | WL_NV2A_CLIP_CASE_AFFINE)

// a triangle's case counted
static void note(WlNv2aClipCounts *k, unsigned kind) {
    k->triangles++;
    k->straddling += (kind & WL_NV2A_CLIP_CASE_STRADDLING) ? 1u : 0u;
    k->affine += (kind & WL_NV2A_CLIP_CASE_AFFINE) ? 1u : 0u;
    k->guard += (kind & WL_NV2A_CLIP_CASE_GUARD) ? 1u : 0u;
    k->nonfinite += (kind & WL_NV2A_CLIP_CASE_NONFINITE) ? 1u : 0u;
    k->near += (kind & WL_NV2A_CLIP_CASE_NEAR) ? 1u : 0u;
    k->huge += (kind & WL_NV2A_CLIP_CASE_HUGE) ? 1u : 0u;
}

// whether a triangle's case is one the draw cuts for (its colours, its geometry)
static bool wanted(const WlNv2aClip *c, unsigned kind) {
    return ((c->cut & WL_NV2A_CLIP_COLOURS) && (kind & CASES_COLOURS)) ||
           ((c->cut & WL_NV2A_CLIP_GEOMETRY) && (kind & WL_NV2A_CLIP_CASES_GEOMETRY));
}

// the triangles vertices first .. first + n - 1 complete in the draw's primitive
static uint32_t batch_triangles(const WlNv2aClip *c, uint32_t first, uint32_t n) {
    uint32_t end = first + n, from = first < 2u ? 2u : first;

    switch (c->form.prim) {
    case WL_GX_DIRECT_TRIANGLES:
        return end / 3u - first / 3u;
    case WL_GX_DIRECT_QUADS:
        return 2u * (end / 4u - first / 4u);
    case WL_GX_DIRECT_TRIANGLE_STRIP:
    case WL_GX_DIRECT_TRIANGLE_FAN:
        return end > from ? end - from : 0u;
    default:
        return 0;
    }
}

// The geometry's cut alone (its colours neither cut nor looked at): whether no corner of the triangles the batch
// completes is one to cut, each vertex looked at once (the batch's, and those carried from the batches before:
// the last three and a fan's first) rather than once in each of its triangles. The cut's cases are a triangle's
// corners' (wl_nv2a_clip_case: a triangle rejected whole has none, so a corner case can only add a triangle), so
// none at a corner is none in the batch: the same answer as the triangles', their other cases not counted
// (counts.quick_triangles).
// (corners_clear's vertices one after another, the form's matrix in registers)
static inline __attribute__((always_inline)) bool vertices_clear_as(const WlNv2aClipForm *f, const uint32_t *const *v,
                                                                    unsigned n, bool old) {
    const float m00 = f->m[0][0], m01 = f->m[0][1], m02 = f->m[0][2], m03 = f->m[0][3];
    const float m10 = f->m[1][0], m11 = f->m[1][1], m12 = f->m[1][2], m13 = f->m[1][3];
    const float m20 = f->m[2][0], m21 = f->m[2][1], m22 = f->m[2][2], m23 = f->m[2][3];
    const float m30 = f->m[3][0], m31 = f->m[3][1], m32 = f->m[3][2], m33 = f->m[3][3];
    unsigned i;

    for (i = 0; i < n; i++) {
        const uint32_t *p = v[i];
        float x = vertex_float(&p[0], old), y = vertex_float(&p[1], old), z = vertex_float(&p[2], old);
        // (clip_of's sums, in its order)
        float cx = m00 * x + m01 * y + m02 * z + m03, cy = m10 * x + m11 * y + m12 * z + m13;
        float cz = m20 * x + m21 * y + m22 * z + m23, cw = m30 * x + m31 * y + m32 * z + m33;

        if (!corner_clear(cx, cy, cz, cw)) {
            return false;
        }
    }
    return true;
}

static bool vertices_clear(const WlNv2aClipForm *f, const uint32_t *const *v, unsigned n) {
    return f->float_old ? vertices_clear_as(f, v, n, true) : vertices_clear_as(f, v, n, false);
}

static bool corners_clear(WlNv2aClip *c, const uint32_t *const *v, unsigned n) {
    uint32_t first = c->seen, i, from = first < 3u ? 0u : first - 3u;
    float clip[4];

    if (c->cut != WL_NV2A_CLIP_GEOMETRY) {
        return false;
    }
    if (!c->corners_old) {
        // (cornersfast: the vertices carried from a batch found clear, and a fan's first then, not looked at again;
        // the rest each through corner_clear)
        const uint32_t *carried[4];
        unsigned m = 0;

        if (!c->carried_clear) {
            if (c->form.prim == WL_GX_DIRECT_TRIANGLE_FAN && first != 0) {
                carried[m++] = c->apex;
            }
            for (i = from; i < first; i++) {
                carried[m++] = c->last[i & 3u];
            }
            if (!vertices_clear(&c->form, carried, m)) {
                return false;
            }
        }
        c->batch_clear = vertices_clear(&c->form, v, n);
        return c->batch_clear;
    }
    if (c->form.prim == WL_GX_DIRECT_TRIANGLE_FAN && first != 0) {
        clip_of(&c->form, c->apex, clip);
        if (corner_case(clip) != 0) {
            return false;
        }
    }
    for (i = from; i < first + n; i++) {
        clip_of(&c->form, vertex_at(c, v, first, i), clip);
        if (corner_case(clip) != 0) {
            return false;
        }
    }
    return true;
}

bool wl_nv2a_clip_scan(WlNv2aClip *c, const uint32_t *const *v, unsigned n) {
    WlNv2aClipCounts k;
    uint32_t first = c->seen, i;
    unsigned kinds = 0;
    bool take = false;

    if (corners_clear(c, v, n)) {
        uint32_t t = batch_triangles(c, first, n);

        c->counts.triangles += t;
        c->counts.quick_triangles += t;
        keep(c, v, n);
        return false;
    }
    memset(&k, 0, sizeof k);
    if (!c->case_old && n + 3u <= WL_NV2A_CLIP_RUN) {
        // (casefast: each vertex's corner once, the triangles' cases from them)
        uint32_t from = first < 3u ? 0u : first - 3u;

        corners_make(c, v, first, n, from);
        for (i = first; i < first + n && !take; i++) {
            uint32_t t[3];
            unsigned kind;
            bool second;

            if (!triangle_nums(c, first, i, t, &second)) {
                continue;
            }
            kind = case_nums(c, v, first, from, t[0], t[1], t[2]);
            note(&k, kind);
            if (second) {
                unsigned other = case_nums(c, v, first, from, t[0], t[2], i);

                note(&k, other);
                kind |= other;
            }
            kinds |= kind;
            take = wanted(c, kinds);
        }
    } else {
        for (i = first; i < first + n && !take; i++) {
            const uint32_t *t[3];
            unsigned kind;
            bool second;

            if (!triangle_of(c, v, first, i, t, &second)) {
                continue;
            }
            kind = wl_nv2a_clip_case(&c->form, t[0], t[1], t[2]);
            note(&k, kind);
            if (second) {
                unsigned other = wl_nv2a_clip_case(&c->form, t[0], t[2], vertex_at(c, v, first, i));

                note(&k, other);
                kind |= other;
            }
            kinds |= kind;
            take = wanted(c, kinds);
        }
    }
    if ((kinds & CASES_COLOURS) && !(c->cut & WL_NV2A_CLIP_COLOURS) && !c->found) {
        // (a draw whose colours are left as they are: the caller's choice, wl_nv2a_clip_begin)
        c->found = true;
        c->counts.uncut_draws++;
    }
    if (take) {
        // (the batch's triangles counted by the tail)
        c->tail = true;
        c->counts.cut_draws++;
        c->counts.geometry_draws +=
            (c->cut & WL_NV2A_CLIP_GEOMETRY) && (kinds & WL_NV2A_CLIP_CASES_GEOMETRY) ? 1u : 0u;
        return true;
    }
    c->counts.triangles += k.triangles;
    c->counts.straddling += k.straddling;
    c->counts.affine += k.affine;
    c->counts.guard += k.guard;
    c->counts.nonfinite += k.nonfinite;
    c->counts.near += k.near;
    c->counts.huge += k.huge;
    keep(c, v, n);
    return false;
}

static void tail_triangle(WlNv2aClip *c, const uint32_t *a, const uint32_t *b, const uint32_t *d) {
    unsigned kind = wl_nv2a_clip_case(&c->form, a, b, d);

    note(&c->counts, kind);
    c->counts.tail_triangles++;
    if ((kind & WL_NV2A_CLIP_CASE_NONFINITE) && (c->cut & WL_NV2A_CLIP_GEOMETRY)) {
        // (a corner with no position: nothing drawn, where GX drew a streak)
        c->counts.dropped++;
    } else if (wanted(c, kind)) {
        c->counts.geometry_cut +=
            (c->cut & WL_NV2A_CLIP_GEOMETRY) && (kind & WL_NV2A_CLIP_CASES_GEOMETRY) ? 1u : 0u;
        triangle_cut(c, a, b, d, (c->cut & WL_NV2A_CLIP_COLOURS) != 0);
    } else if (!(kind & WL_NV2A_CLIP_CASE_REJECTED)) {
        out_triangle(c, a, b, d);
    }
}

void wl_nv2a_clip_runs(WlNv2aClip *c, WlNv2aClipEmitRun emit) {
    c->emit_run = emit;
}

// A batch of the tail with no triangle to cut, sent as a primitive of the draw's own kind (wl_nv2a_clip_runs: the
// geometry's cut alone), not as a list a triangle at a time: its triangles' vertices from the first it completes,
// those of the batch before it carried (c->last, a fan's first), a strip begun again at an odd triangle led by its
// first vertex twice (a triangle of no area: GX turns the strip's odd triangles, and the next is odd again).
// false: a triangle of the batch is to be cut (or the batch too long), the triangles as a list.
static bool tail_run(WlNv2aClip *c, const uint32_t *const *v, unsigned n) {
    const uint32_t *run[WL_NV2A_CLIP_RUN];
    WlNv2aClipCounts k;
    uint32_t first = c->seen, i, from = first, start;
    unsigned m = 0;
    bool quick;

    if (c->emit_run == NULL || !(c->cut & WL_NV2A_CLIP_GEOMETRY) || n + 4u > WL_NV2A_CLIP_RUN) {
        return false;
    }
    memset(&k, 0, sizeof k);
    quick = corners_clear(c, v, n);
    if (quick) {
        k.triangles = batch_triangles(c, first, n);
        c->counts.quick_triangles += k.triangles;
    }
    if (!quick && !c->case_old) {
        // (casefast: each vertex's corner once, the triangles' cases from them; n + 4 <= WL_NV2A_CLIP_RUN above)
        uint32_t lo = first < 3u ? 0u : first - 3u;

        corners_make(c, v, first, n, lo);
        for (i = first; i < first + n; i++) {
            uint32_t t[3];
            unsigned kind;
            bool second;

            if (!triangle_nums(c, first, i, t, &second)) {
                continue;
            }
            kind = case_nums(c, v, first, lo, t[0], t[1], t[2]);
            note(&k, kind);
            if (second) {
                unsigned other = case_nums(c, v, first, lo, t[0], t[2], i);

                note(&k, other);
                kind |= other;
            }
            if (wanted(c, kind)) {
                return false;
            }
        }
        quick = true;
    }
    for (i = first; i < first + n && !quick; i++) {
        const uint32_t *t[3];
        unsigned kind;
        bool second;

        if (!triangle_of(c, v, first, i, t, &second)) {
            continue;
        }
        kind = wl_nv2a_clip_case(&c->form, t[0], t[1], t[2]);
        note(&k, kind);
        if (second) {
            unsigned other = wl_nv2a_clip_case(&c->form, t[0], t[2], vertex_at(c, v, first, i));

            note(&k, other);
            kind |= other;
        }
        if (wanted(c, kind)) {
            return false;
        }
    }
    // (the run's first vertex: the first triangle the batch completes, its corners from the batch before)
    switch (c->form.prim) {
    case WL_GX_DIRECT_TRIANGLES:
        from = first - first % 3u;
        break;
    case WL_GX_DIRECT_QUADS:
        from = first - first % 4u;
        break;
    case WL_GX_DIRECT_TRIANGLE_STRIP:
        from = first < 2u ? 0u : first - 2u;
        if (from & 1u) {
            run[m++] = vertex_at(c, v, first, from);
        }
        break;
    case WL_GX_DIRECT_TRIANGLE_FAN:
        from = first < 2u ? 0u : first - 1u;
        if (from != 0) {
            run[m++] = first == 0 ? v[0] : c->apex;
        }
        break;
    default:
        return false;
    }
    // (lists and quads: their last vertices of a primitive not completed in the batch belong to the next one)
    start = from;
    for (i = start; i < first + n; i++) {
        if ((c->form.prim == WL_GX_DIRECT_TRIANGLES && i >= first + n - (first + n) % 3u) ||
            (c->form.prim == WL_GX_DIRECT_QUADS && i >= first + n - (first + n) % 4u)) {
            break;
        }
        run[m++] = vertex_at(c, v, first, i);
    }
    out_flush(c);
    if (m >= 3u) {
        c->emit_run(c->user, run, m);
    }
    c->counts.triangles += k.triangles;
    c->counts.straddling += k.straddling;
    c->counts.affine += k.affine;
    c->counts.guard += k.guard;
    c->counts.near += k.near;
    c->counts.huge += k.huge;
    c->counts.resumed_triangles += k.triangles;
    return true;
}

void wl_nv2a_clip_tail(WlNv2aClip *c, const uint32_t *const *v, unsigned n) {
    uint32_t first = c->seen, i;

    if (tail_run(c, v, n)) {
        keep(c, v, n);
        return;
    }
    for (i = first; i < first + n; i++) {
        const uint32_t *t[3];
        bool second;

        if (!triangle_of(c, v, first, i, t, &second)) {
            continue;
        }
        tail_triangle(c, t[0], t[1], t[2]);
        if (second) {
            tail_triangle(c, t[0], t[2], vertex_at(c, v, first, i));
        }
    }
    keep(c, v, n);
}

void wl_nv2a_clip_end(WlNv2aClip *c) {
    out_flush(c);
    c->tail = false;
}

const WlNv2aClipCounts *wl_nv2a_clip_counts(const WlNv2aClip *c) {
    return &c->counts;
}
