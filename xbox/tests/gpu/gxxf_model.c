// SPDX-License-Identifier: MIT
// GX's transform unit as the SDK writes it (gxxf.h): a vertex's bytes decoded by the descriptor and formats, its
// position through the matrix memory, the projection and the viewport, its colour channels lit and its texture
// coordinates generated. Built with -ffp-contract=off: single-precision products and sums in the order written.
//
// The rules and where they are written:
// - decoding: a fixed-point component is its integer over 2^frac, a normal's frac is 6 (S8) or 14 (S16) whatever
//   the format says (man GXSetVtxAttrFmt); an INDEX8 0xFF or INDEX16 0xFFFF position disables the vertex (man
//   GXSetVtxDesc); the colours sent are the channels' inputs in order, so CLR1 sent alone is COLOR0A0's (man
//   GXSetVtxDesc, GXSetChanCtrl); RGB565, RGBA4 and RGBA6 widened by repeating their high bits (an assumption);
//   NBT3's three indices each name an element, the binormal's read 3 and the tangent's 6 components past it (man
//   GXNormal's "tacit offsets" of the divided NBT indices; the console's nrm_formats);
// - transform: the position matrix at the vertex's PNMTXIDX (else GX_SetCurrentMtx's), the normal matrix at that
//   row modulo 32 (GX.pdf 5.6, Eq. 5-6; PNMTX0's the identity GX_Init leaves when none is loaded: the console), the
//   normal made of unit length before lighting (GX.pdf 6.3); the projection's six numbers (man GXSetProjection)
//   and the viewport's scale and offset (man GXSetViewport);
// - lighting: GX.pdf Eq. 6-2 .. 6-9 and 6-11: ChannelColor = Material x LightFunc, Illum = Clamp(Amb +
//   SignedInt(sum of Atten x DiffuseAtten x Color)), DiffuseAtten N.L (signed or clamped at 0) with L the unit
//   vector from the vertex to the light, Atten = Clamp0(a2 aa^2 + a1 aa + a0) / (k2 d^2 + k1 d + k0) with, for
//   GX_AF_SPOT, aa = Clamp0(L.dir) and d the distance, for GX_AF_SPEC aa = d = (N.L > 0 ? Clamp0(N.H) : 0);
//   GX_AF_SPEC's channel has no diffuse function (GXSetChanCtrl writes GX_DF_NONE: libogc and the SDK); a unit
//   vector's squared length that overflows is FLT_MAX (the console; man GXInitLightPos warns of overflow only);
//   WLT_XF_V_INTEGER's sum in 256ths of 255 (the console's lit_diffuse);
// - texture coordinates: man GXSetTexCoordGen and GXSetTexCoordGen2: the source untransformed ((s, t, 1, 1) for
//   a coordinate, (x, y, z, 1) for the position, normal, binormal or tangent), a 2x4 matrix's q 1, the optional
//   normalisation of (s, t, q), the post-transform matrix (dual transform on: libogc's GX_Init writes XF 0x1012)
//   whose q divides s and t of a 2x4 generator too (the console's tg_post); the same page's special case, a 2x4
//   generator of a vertex with only a position and one coordinate not normalised, the console does not have
//   (the console's tg_normalize); emboss: the source coordinate plus the unit light vector's dot products with the
//   binormal (s) and the tangent (t), both through the normal matrix and not normalised (Advanced Rendering
//   5.4.1 writes the tangent for s: the console's tg_emboss has it the other way); GX_TG_SRTG: s and t the channel's
//   red and green over 255 (man GXSetTexCoordGen).
#include "xbox/tests/gpu/gxxf.h"

#include <float.h>
#include <math.h>
#include <string.h>

enum { MEM_FLOATS = 256, NRM_FLOATS = 96 };

typedef struct Memory {
    float pos[MEM_FLOATS];  // XF 0x000: the position/texture matrices, four floats a row
    float nrm[NRM_FLOATS];  // XF 0x400: the normal matrices, three floats a row
    float post[MEM_FLOATS]; // XF 0x500: the post-transform matrices
} Memory;

typedef struct Input {
    uint32_t pnmtx, texmtx[8];
    float pos[3];
    float nbt[3][3];
    uint8_t clr[2][4];
    unsigned clr_sent;
    float tex[8][2];
    bool disabled;
} Input;

static const uint8_t TYPE_BYTES[5] = {1, 1, 2, 2, 4};
static const uint8_t COLOR_BYTES[6] = {2, 3, 4, 2, 3, 4};

float wlt_xf_light20(float v) {
    uint32_t bits;

    memcpy(&bits, &v, sizeof bits);
    if ((bits & 0x7F800000u) != 0x7F800000u) {
        bits &= ~0xFFFu;
    }
    memcpy(&v, &bits, sizeof v);
    return v;
}

static unsigned components(unsigned attribute, const WltXfAttr *a) {
    if (attribute == WL_GX_VA_POS) {
        return a->count == WL_GX_COUNT_POS_XY ? 2u : 3u;
    }
    if (attribute == WL_GX_VA_NRM) {
        return a->count == WLT_NRM_XYZ ? 3u : 9u;
    }
    return a->count == WLT_TEX_S ? 1u : 2u;
}

// the bytes an attribute takes in a vertex
static uint32_t attribute_bytes(unsigned attribute, const WltXfAttr *a) {
    if (a->input == WL_GX_IN_NONE) {
        return 0;
    }
    if (attribute < WL_GX_VA_POS) {
        return 1;
    }
    if (a->input != WL_GX_IN_DIRECT) {
        uint32_t index = a->input == WL_GX_IN_INDEX8 ? 1u : 2u;

        return attribute == WL_GX_VA_NRM && a->count == WLT_NRM_NBT3 ? 3u * index : index;
    }
    if (attribute == WL_GX_VA_CLR0 || attribute == WL_GX_VA_CLR0 + 1u) {
        return a->type < 6u ? COLOR_BYTES[a->type] : 0u;
    }
    return a->type < 5u ? components(attribute, a) * TYPE_BYTES[a->type] : 0u;
}

uint32_t wlt_xf_vertex_bytes(const WltXf *xf) {
    uint32_t bytes = 0, b;
    unsigned i;

    for (i = 0; i <= WL_GX_VA_TEX7; i++) {
        if (xf->attr[i].input != WL_GX_IN_NONE && (b = attribute_bytes(i, &xf->attr[i])) == 0u) {
            return 0;
        }
        bytes += attribute_bytes(i, &xf->attr[i]);
    }
    return bytes;
}

static uint32_t be16(const uint8_t *p) {
    return (uint32_t)p[0] << 8 | p[1];
}

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static float bits_float(uint32_t bits) {
    float f;

    memcpy(&f, &bits, sizeof f);
    return f;
}

// one component of a fixed-point or float attribute, frac bits below its point
static float component(const uint8_t *p, unsigned type, unsigned frac) {
    float v;

    switch (type) {
    case WL_GX_TYPE_U8:
        v = (float)p[0];
        break;
    case WL_GX_TYPE_S8:
        v = (float)(int8_t)p[0];
        break;
    case WL_GX_TYPE_U16:
        v = (float)be16(p);
        break;
    case WL_GX_TYPE_S16:
        v = (float)(int16_t)be16(p);
        break;
    default:
        return bits_float(be32(p));
    }
    return ldexpf(v, -(int)frac);
}

static uint8_t widen(uint32_t v, unsigned bits) {
    v &= (1u << bits) - 1u;
    return (uint8_t)(v << (8u - bits) | v >> (2u * bits - 8u));
}

static void color_decode(const uint8_t *p, unsigned type, uint8_t out[4]) {
    uint32_t v;

    switch (type) {
    case WLT_RGB565:
        v = be16(p);
        out[0] = widen(v >> 11, 5);
        out[1] = widen(v >> 5, 6);
        out[2] = widen(v, 5);
        out[3] = 255;
        break;
    case WLT_RGB8:
    case WLT_RGBX8:
        out[0] = p[0];
        out[1] = p[1];
        out[2] = p[2];
        out[3] = 255;
        break;
    case WLT_RGBA4:
        v = be16(p);
        out[0] = widen(v >> 12, 4);
        out[1] = widen(v >> 8, 4);
        out[2] = widen(v >> 4, 4);
        out[3] = widen(v, 4);
        break;
    case WLT_RGBA6:
        v = (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
        out[0] = widen(v >> 18, 6);
        out[1] = widen(v >> 12, 6);
        out[2] = widen(v >> 6, 6);
        out[3] = widen(v, 6);
        break;
    default:
        memcpy(out, p, 4);
        break;
    }
}

// the attribute's data: in the vertex, or in its array at the index the vertex sends
static const uint8_t *attribute_data(const WltXfAttr *a, const uint8_t **at, unsigned which, bool *reserved) {
    const uint8_t *p = *at;
    uint32_t index;

    if (a->input == WL_GX_IN_DIRECT) {
        return p;
    }
    if (a->input == WL_GX_IN_INDEX8) {
        index = p[which];
        *reserved = index == 0xFFu;
    } else {
        index = be16(p + 2u * which);
        *reserved = index == 0xFFFFu;
    }
    if (*reserved || a->array == NULL) {
        // (a reserved index reads nothing: the vertex is not drawn)
        static const uint8_t zeros[36];

        return zeros;
    }
    return (const uint8_t *)a->array + (size_t)index * a->stride;
}

static void decode(const WltXf *xf, const uint8_t *bytes, Input *in) {
    unsigned i, k;

    memset(in, 0, sizeof *in);
    in->pnmtx = xf->current;
    for (i = 0; i < 8u; i++) {
        in->texmtx[i] = xf->texgen[i].mtx;
    }
    for (i = 0; i <= WL_GX_VA_TEX7; i++) {
        const WltXfAttr *a = &xf->attr[i];
        uint32_t size = attribute_bytes(i, a);
        bool reserved = false;
        const uint8_t *p;

        if (a->input == WL_GX_IN_NONE) {
            continue;
        }
        if (i == WL_GX_VA_PNMTXIDX) {
            in->pnmtx = bytes[0] & 63u;
        } else if (i < WL_GX_VA_POS) {
            in->texmtx[i - 1u] = bytes[0] & 63u;
        } else if (i == WL_GX_VA_POS) {
            p = attribute_data(a, &bytes, 0, &reserved);
            for (k = 0; k < components(i, a); k++) {
                in->pos[k] = component(p + k * TYPE_BYTES[a->type], a->type, a->frac);
            }
            in->disabled = reserved;
        } else if (i == WL_GX_VA_NRM) {
            // (a normal's frac is the type's: 6 for S8, 14 for S16)
            unsigned frac = a->type == WL_GX_TYPE_S8 ? 6u : a->type == WL_GX_TYPE_S16 ? 14u : 0u;

            for (k = 0; k < components(i, a); k++) {
                unsigned which = a->count == WLT_NRM_NBT3 ? k / 3u : 0u;
                unsigned within = a->count == WLT_NRM_NBT3 ? k % 3u : k;

                p = attribute_data(a, &bytes, which, &reserved);
                // (NBT3's binormal and tangent indices read their vector 3 and 6 components past the element
                // their index names: the console's nrm_formats, rows 40-41)
                if (a->count == WLT_NRM_NBT3 && a->input != WL_GX_IN_DIRECT && !reserved && a->array != NULL) {
                    p += 3u * which * TYPE_BYTES[a->type];
                }
                in->nbt[k / 3u][k % 3u] = component(p + within * TYPE_BYTES[a->type], a->type, frac);
            }
        } else if (i == WL_GX_VA_CLR0 || i == WL_GX_VA_CLR0 + 1u) {
            p = attribute_data(a, &bytes, 0, &reserved);
            if (in->clr_sent < 2u) {
                color_decode(p, a->type, in->clr[in->clr_sent]);
            }
            in->clr_sent++;
        } else {
            p = attribute_data(a, &bytes, 0, &reserved);
            for (k = 0; k < components(i, a); k++) {
                in->tex[i - WL_GX_VA_TEX0][k] = component(p + k * TYPE_BYTES[a->type], a->type, a->frac);
            }
        }
        bytes += size;
    }
}

static void memory_load(const WltXf *xf, Memory *m) {
    static const float identity[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    unsigned i, r, c;

    memset(m, 0, sizeof *m);
    // (GX_IDENTITY and GX_DTTIDENTITY: the backends load them first; the normal matrix at PNMTX0 the identity,
    // as GX_Init and every case that loads one there leave it: the console's lit cases, which load none, are lit
    // through it)
    for (r = 0; r < 3u; r++) {
        for (c = 0; c < 4u; c++) {
            m->pos[4u * (WLT_IDENTITY + r) + c] = identity[r][c];
            m->post[4u * (WLT_DTTIDENTITY - WLT_DTTMTX0 + r) + c] = identity[r][c];
        }
        m->nrm[3u * r + r] = 1.0f;
    }
    for (i = 0; i < xf->loads; i++) {
        const WltXfLoad *l = &xf->load[i];
        unsigned rows = l->kind == WLT_LOAD_TEX2 ? 2u : 3u;

        for (r = 0; r < rows; r++) {
            for (c = 0; c < 4u; c++) {
                unsigned at;

                if (l->kind == WLT_LOAD_NRM) {
                    // (GX_LoadNrmMtxImm: nine floats at 0x400 + 3 row, the 3x3 part)
                    at = 3u * l->row + 3u * r + c;
                    if (c < 3u && at < NRM_FLOATS) {
                        m->nrm[at] = l->m[r][c];
                    }
                } else if (l->row >= WLT_DTTMTX0) {
                    at = 4u * (l->row - WLT_DTTMTX0) + 4u * r + c;
                    if (at < MEM_FLOATS) {
                        m->post[at] = l->m[r][c];
                    }
                } else {
                    at = 4u * l->row + 4u * r + c;
                    if (at < MEM_FLOATS) {
                        m->pos[at] = l->m[r][c];
                    }
                }
            }
        }
    }
}

// row r of the matrix at `row` (rows wrapping within the memory: an assumption)
static const float *row_of(const float *memory, unsigned row, unsigned r) {
    return &memory[(4u * (row + r)) % MEM_FLOATS];
}

// a matrix element times a vertex's number as the transform unit multiplies: a denormal is 0, and 0 times
// anything 0, infinity included (the console's f32_special: a 2^130 element times a denormal z, a 0 element times an
// infinite z and a denormal element times 2^125 all leave the row's constant alone, depth 0x400001 at z' -0.75;
// nan_mtx); the zero's sign IEEE's (not measured)
static float mul(float a, float b) {
    if (fpclassify(a) == FP_ZERO || fpclassify(a) == FP_SUBNORMAL || fpclassify(b) == FP_ZERO ||
        fpclassify(b) == FP_SUBNORMAL) {
        return (signbit(a) != 0) != (signbit(b) != 0) ? -0.0f : 0.0f;
    }
    return a * b;
}

static float dot4(const float *m, const float v[4], unsigned variant) {
    if (variant & WLT_XF_V_PAIRWISE) {
        float a = mul(m[0], v[0]), b = mul(m[1], v[1]), c = mul(m[2], v[2]), d = mul(m[3], v[3]);

        return (a + b) + (c + d);
    } else {
        float s = mul(m[0], v[0]);

        s = s + mul(m[1], v[1]);
        s = s + mul(m[2], v[2]);
        return s + mul(m[3], v[3]);
    }
}

static float dot3(const float a[3], const float b[3]) {
    float s = a[0] * b[0];

    s = s + a[1] * b[1];
    return s + a[2] * b[2];
}

static float clamp0(float v) {
    return v > 0.0f ? v : 0.0f;
}

static void normal_transform(const Memory *m, uint32_t pnmtx, const float n[3], float out[3]) {
    unsigned base = 3u * (pnmtx % 32u), r;

    for (r = 0; r < 3u; r++) {
        const float *row = &m->nrm[(base + 3u * r) % NRM_FLOATS];

        out[r] = row[0] * n[0];
        out[r] = out[r] + row[1] * n[1];
        out[r] = out[r] + row[2] * n[2];
    }
}

// a vector's squared length as the lighting hardware takes it: a sum that overflows is the largest float, not
// infinity (the console's lit_normalize: normals of 1e19 and lit_far's lights beyond 1.5e19 light as v / sqrt(FLT_MAX);
// man GXInitLightPos says only that values beyond about 1e19 "may cause overflow")
static float length2(const float v[3]) {
    float d2 = dot3(v, v);

    return d2 > FLT_MAX && v[0] == v[0] && v[1] == v[1] && v[2] == v[2] ? FLT_MAX : d2;
}

static void unit(float v[3]) {
    float length = sqrtf(length2(v));

    v[0] = v[0] / length;
    v[1] = v[1] / length;
    v[2] = v[2] / length;
}

// a light's parameters as the lighting hardware keeps them
static WltXfLight light_of(const WltXf *xf, unsigned j, unsigned variant) {
    WltXfLight l = xf->light[j];
    unsigned i;

    if (variant & WLT_XF_V_LIGHT20) {
        for (i = 0; i < 3u; i++) {
            l.a[i] = wlt_xf_light20(l.a[i]);
            l.k[i] = wlt_xf_light20(l.k[i]);
            l.pos[i] = wlt_xf_light20(l.pos[i]);
            l.dir[i] = wlt_xf_light20(l.dir[i]);
        }
    }
    return l;
}

// the unit vector from the vertex to light l, and the distance
static float to_light(const WltXfLight *l, const float eye[3], float out[3]) {
    float d2, d;

    out[0] = l->pos[0] - eye[0];
    out[1] = l->pos[1] - eye[1];
    out[2] = l->pos[2] - eye[2];
    d2 = length2(out);
    d = sqrtf(d2);
    out[0] = out[0] / d;
    out[1] = out[1] / d;
    out[2] = out[2] / d;
    return d;
}

// channel ch's (COLOR0, COLOR1, ALPHA0, ALPHA1) component comp
static uint8_t channel(const WltXf *xf, unsigned ch, unsigned comp, const Input *in, const float eye[3],
                       const float normal[3], unsigned variant) {
    const WltXfChan *k = &xf->chan[ch];
    unsigned c = ch & 1u, diffuse = k->attn == WLT_AF_SPEC ? WLT_DF_NONE : k->diffuse, j;
    uint32_t mat = k->mat_src == WLT_SRC_VTX ? in->clr[c][comp] : xf->mat[c][comp];
    uint32_t amb = k->amb_src == WLT_SRC_VTX ? in->clr[c][comp] : xf->amb[c][comp];
    float sum = 0.0f;

    if (!k->enable) {
        return (uint8_t)mat;
    }
    for (j = 0; j < WLT_XF_MAX_LIGHTS; j++) {
        WltXfLight l;
        float lv[3], dist, diff = 1.0f, atten = 1.0f;

        if (!(k->lights & (1u << j))) {
            continue;
        }
        l = light_of(xf, j, variant);
        dist = to_light(&l, eye, lv);
        if (diffuse != WLT_DF_NONE) {
            diff = dot3(normal, lv);
            if (diffuse == WLT_DF_CLAMP) {
                diff = clamp0(diff);
            }
        }
        if (k->attn != WLT_AF_NONE) {
            float aa, d, num, den;

            if (k->attn == WLT_AF_SPOT) {
                aa = clamp0(dot3(lv, l.dir));
                d = dist;
            } else {
                aa = dot3(normal, lv) > 0.0f ? clamp0(dot3(normal, l.dir)) : 0.0f;
                d = aa;
            }
            num = l.a[2] * aa * aa + l.a[1] * aa + l.a[0];
            den = l.k[2] * d * d + l.k[1] * d + l.k[0];
            atten = clamp0(num) / den;
        }
        sum = sum + (float)l.color[comp] * atten * diff;
    }
    if (variant & WLT_XF_V_INTEGER) {
        int32_t s = 0, illum;

        // (a light's colour as the fraction C / 255 of one, the sum in 256ths of it: the console's lit_diffuse,
        // 199 of 6138 channels off by one against 748 for C itself)
        sum = sum * (256.0f / 255.0f);
        // (SignedInt: toward 0; beyond the range, the range's end)
        if (sum >= 65536.0f) {
            s = 65536;
        } else if (sum <= -65536.0f) {
            s = -65536;
        } else if (sum == sum) {
            s = (int32_t)sum;
        }
        illum = (int32_t)amb + s;
        illum = illum < 0 ? 0 : illum > 255 ? 255 : illum;
        return (uint8_t)((mat * (uint32_t)(illum + (illum >> 7))) >> 8);
    } else {
        float illum = ((float)amb + sum) / 255.0f;

        illum = illum > 0.0f ? (illum < 1.0f ? illum : 1.0f) : 0.0f;
        return (uint8_t)floorf((float)mat * illum + 0.5f);
    }
}

void wlt_xf_model(const WltXf *xf, const uint8_t *bytes, unsigned variant, WltXfOut *out) {
    Memory m;
    Input in;
    float p4[4], eye[3], clip[4], nbt[3][3], normal[3], gs[8], gt[8], gq[8];
    unsigned r, n, ch;

    memset(out, 0, sizeof *out);
    memory_load(xf, &m);
    decode(xf, bytes, &in);
    p4[0] = in.pos[0];
    p4[1] = in.pos[1];
    p4[2] = in.pos[2];
    p4[3] = 1.0f;
    for (r = 0; r < 3u; r++) {
        eye[r] = dot4(row_of(m.pos, in.pnmtx, r), p4, variant);
        out->eye[r] = eye[r];
    }
    for (r = 0; r < 3u; r++) {
        normal_transform(&m, in.pnmtx, in.nbt[r], nbt[r]);
    }
    normal[0] = nbt[0][0];
    normal[1] = nbt[0][1];
    normal[2] = nbt[0][2];
    unit(normal);

    // the projection and the viewport
    if (xf->ortho) {
        clip[0] = xf->proj[0] * eye[0] + xf->proj[1];
        clip[1] = xf->proj[2] * eye[1] + xf->proj[3];
        clip[3] = 1.0f;
    } else {
        clip[0] = xf->proj[0] * eye[0] + xf->proj[1] * eye[2];
        clip[1] = xf->proj[2] * eye[1] + xf->proj[3] * eye[2];
        clip[3] = -eye[2];
    }
    clip[2] = xf->proj[4] * eye[2] + xf->proj[5];
    {
        const float *v = xf->viewport;
        float zmax = 16777215.0f, x = clip[0] / clip[3], y = clip[1] / clip[3], z = clip[2] / clip[3], zw;

        out->x = x * (v[2] * 0.5f) + (v[0] + v[2] * 0.5f);
        out->y = y * (-v[3] * 0.5f) + (v[1] + v[3] * 0.5f);
        zw = z * ((v[5] - v[4]) * zmax) + v[5] * zmax;
        out->z = zw > 0.0f ? (zw < zmax ? (uint32_t)floorf(zw + 0.5f) : 0xFFFFFFu) : 0u;
        out->drawn = !in.disabled && isfinite(x) && isfinite(y) && isfinite(z) && clip[3] > 0.0f && x >= -1.0f &&
                     x <= 1.0f && y >= -1.0f && y <= 1.0f && z >= -1.0f && z <= 0.0f;
    }

    // the colour channels
    for (ch = 0; ch < 4u; ch++) {
        unsigned c;

        if ((ch & 1u) >= xf->num_chans) {
            continue;
        }
        if (ch < 2u) {
            for (c = 0; c < 3u; c++) {
                out->color[ch][c] = channel(xf, ch, c, &in, eye, normal, variant);
            }
        } else {
            out->color[ch - 2u][3] = channel(xf, ch, 3, &in, eye, normal, variant);
        }
    }

    // the texture coordinates
    for (n = 0; n < xf->num_texgens && n < 8u; n++) {
        const WltXfTexGen *g = &xf->texgen[n];
        float s = 0.0f, t = 0.0f, q = 1.0f;

        if (g->type == WLT_TG_MTX2x4 || g->type == WLT_TG_MTX3x4) {
            float src[4] = {0.0f, 0.0f, 1.0f, 1.0f}, v4[4];

            if (g->src == WLT_TG_POS) {
                src[0] = in.pos[0];
                src[1] = in.pos[1];
                src[2] = in.pos[2];
            } else if (g->src >= WLT_TG_NRM && g->src <= WLT_TG_TANGENT) {
                src[0] = in.nbt[g->src - WLT_TG_NRM][0];
                src[1] = in.nbt[g->src - WLT_TG_NRM][1];
                src[2] = in.nbt[g->src - WLT_TG_NRM][2];
            } else if (g->src >= WLT_TG_TEX0 && g->src < WLT_TG_TEX0 + 8) {
                src[0] = in.tex[g->src - WLT_TG_TEX0][0];
                src[1] = in.tex[g->src - WLT_TG_TEX0][1];
            }
            s = dot4(row_of(m.pos, in.texmtx[n], 0), src, variant);
            t = dot4(row_of(m.pos, in.texmtx[n], 1), src, variant);
            if (g->type == WLT_TG_MTX3x4) {
                q = dot4(row_of(m.pos, in.texmtx[n], 2), src, variant);
            }
            // (GXSetTexCoordGen2's special case, a 2x4 generator of a vertex with only a position and one
            // coordinate not normalised, is not the hardware's: the console's tg_normalize normalises it as any other)
            if (g->normalize) {
                float length = sqrtf(s * s + t * t + q * q);

                s = s / length;
                t = t / length;
                q = q / length;
            }
            v4[0] = s;
            v4[1] = t;
            v4[2] = q;
            v4[3] = 1.0f;
            {
                unsigned post = g->post >= WLT_DTTMTX0 ? (unsigned)(g->post - WLT_DTTMTX0) : 0u;

                s = dot4(row_of(m.post, post, 0), v4, variant);
                t = dot4(row_of(m.post, post, 1), v4, variant);
                // (the post matrix's q divides a 2x4 generator's s and t too: the console's tg_post, where a 2x4
                // generator under a post matrix whose third row is (0.5, 0.5, 0, 1) reads as the 3x4 one)
                q = dot4(row_of(m.post, post, 2), v4, variant);
            }
        } else if (g->type >= WLT_TG_BUMP0 && g->type < WLT_TG_BUMP0 + 8) {
            unsigned from = g->src >= WLT_TG_TEXCOORD0 ? (unsigned)(g->src - WLT_TG_TEXCOORD0) : 0u;
            WltXfLight l = light_of(xf, g->type - WLT_TG_BUMP0, variant);
            float lv[3];

            (void)to_light(&l, eye, lv);
            if (from < n) {
                s = gs[from];
                t = gt[from];
                q = gq[from];
            }
            // (s from the binormal, the second vector sent, and t from the tangent, the third: the console's tg_emboss;
            // Advanced Rendering 5.4 (Equation 9) puts the tangent first, the order the console does not have)
            s = s + dot3(lv, nbt[1]);
            t = t + dot3(lv, nbt[2]);
        } else if (g->type == WLT_TG_SRTG) {
            unsigned c = g->src == WLT_TG_COLOR1 ? 1u : 0u;

            s = (float)out->color[c][0] / 255.0f;
            t = (float)out->color[c][1] / 255.0f;
        }
        gs[n] = s;
        gt[n] = t;
        gq[n] = q;
        out->s[n] = s / q;
        out->t[n] = t / q;
    }
}

void wlt_xf_defaults(WltXf *xf) {
    unsigned n;

    memset(xf, 0, sizeof *xf);
    // (x' = x / 320 - 1, y' = 1 - y / 240, z' = z: EFB pixel (x, y), depth (z + 1) (2^24 - 1))
    xf->ortho = true;
    xf->proj[0] = 2.0f / 640.0f;
    xf->proj[1] = -1.0f;
    xf->proj[2] = -2.0f / 480.0f;
    xf->proj[3] = 1.0f;
    xf->proj[4] = 1.0f;
    xf->proj[5] = 0.0f;
    xf->viewport[2] = 640.0f;
    xf->viewport[3] = 480.0f;
    xf->viewport[5] = 1.0f;
    xf->num_chans = 1;
    for (n = 0; n < 4u; n++) {
        xf->chan[n].mat_src = WLT_SRC_VTX;
        xf->chan[n].diffuse = WLT_DF_NONE;
        xf->chan[n].attn = WLT_AF_NONE;
    }
    for (n = 0; n < 8u; n++) {
        xf->texgen[n].type = WLT_TG_MTX2x4;
        xf->texgen[n].src = (uint8_t)(WLT_TG_TEX0 + n);
        xf->texgen[n].mtx = WLT_IDENTITY;
        xf->texgen[n].post = WLT_DTTIDENTITY;
    }
    xf->current = WLT_PNMTX0;
    xf->readout = WLT_RO_CHAN0;
}
