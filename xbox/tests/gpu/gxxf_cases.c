// SPDX-License-Identifier: MIT
// The transform unit's conformance cases (gxxf.h) and their run, in gxconf.h's file. Most cases draw points on a
// grid of 64 x 48 cells 8 pixels apart from EFB pixel (64, 32), one point a cell centred on its pixel (64 + 8 i,
// 32 + 8 j) + 1/2, and read those pixels (the window's step 8): what each point carries is read there, as the
// case says. The depth readout: the eye-space z the position matrix makes, through the orthographic projection,
// is the window depth (z + 1) (2^24 - 1), so a z in -1..0 is read to 2^-24. The texture coordinate readout:
// WLT_RO_TEX0 + n (gxxf.h). The numbers are made with single-precision operations only (no contraction), so the
// console and the host send the same bits.
#include "xbox/tests/gpu/gxconf.h"
#include "xbox/tests/gpu/gxxf.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/codec/gx_tex.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/platform.h"
#include "wl/platform/tev.h"

enum {
    VIEW_W = 640,
    FULL_H = 448,
    GRID = 8,
    GX0 = 64,
    GY0 = 32,
    NX = 64,
    NY = 48,
    MAX_POINTS = NX * NY,
    MAX_VERTEX = 64,
    MAP = 256 // the readout's maps: 256 x 256
};

#define CLEAR_RGBA 0x200818FFu
#define CLEAR_Z 0xFFFFFFu

typedef struct Case {
    const char *name;
    void (*draw)(void);
    uint16_t x, y, w, h;
    uint8_t step;
} Case;

static WltXf g_xf;
static uint8_t g_bytes[MAX_POINTS * MAX_VERTEX];
static uint32_t g_n, g_at;
static unsigned g_variant, g_errors;
static WlGxTexObj g_map[2];
static void *g_map_image[2];

// ---- the readout -------------------------------------------------------------------------------------

static void *map_make(WlGxTexObj *tex, bool fraction) {
    size_t bytes = wl_gxc_tex_bytes(WL_GXC_RGBA8, MAP, MAP);
    uint8_t *rgba = malloc((size_t)MAP * MAP * 4u);
    void *image = aligned_alloc(32, (bytes + 31u) & ~(size_t)31u);
    WlGxTexDesc d;
    uint32_t x, y;

    if (rgba == NULL || image == NULL) {
        free(rgba);
        free(image);
        return NULL;
    }
    for (y = 0; y < MAP; y++) {
        for (x = 0; x < MAP; x++) {
            uint8_t *p = &rgba[((size_t)y * MAP + x) * 4u];

            p[0] = fraction ? 0u : (uint8_t)x;
            p[1] = fraction ? 0u : (uint8_t)y;
            p[2] = fraction ? (uint8_t)((x & 1u) ? 255u : 0u) : 0u;
            p[3] = 255u;
        }
    }
    wl_gxc_encode(WL_GXC_RGBA8, rgba, MAP, MAP, image, bytes);
    free(rgba);
    wl_gpu_buffer_commit(image, (bytes + 31u) & ~(size_t)31u);
    memset(&d, 0, sizeof d);
    d.image = image;
    d.width = d.height = MAP;
    d.format = WL_GX_TEX_RGBA8;
    d.mips = 1;
    d.sampler.wrap_s = d.sampler.wrap_t = WL_GX_WRAP_REPEAT;
    d.sampler.min_filter = d.sampler.mag_filter = fraction ? WL_GX_FILTER_LINEAR : WL_GX_FILTER_NEAREST;
    d.sampler.pinned = true;
    if (wl_gx_tex_init_ex(tex, &d) != WL_OK) {
        free(image);
        return NULL;
    }
    return image;
}

bool wlt_xf_textures(void) {
    if (g_map_image[0] == NULL) {
        g_map_image[0] = map_make(&g_map[0], false);
        g_map_image[1] = map_make(&g_map[1], true);
    }
    return g_map_image[0] != NULL && g_map_image[1] != NULL;
}

void wlt_xf_common_state(const WltXf *xf) {
    WlTevProgram p;
    WlTevStage *s;

    wl_gx_direct_begin();
    wl_gx_direct_viewport(0.0f, 0.0f, (float)VIEW_W, 480.0f);
    wl_gx_direct_scissor(0, 0, VIEW_W, 480);
    wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    wl_gx_direct_zmode(true, WL_GX_ALWAYS, true);
    wl_gx_direct_zcompare_early(true);
    wl_gx_direct_alpha_compare(WL_GX_ALWAYS, 0);
    wl_gx_direct_color_update(true, true);
    wl_gx_direct_cull(WL_GX_CULL_NONE);
    wl_tev_program_init(&p);
    if (xf->readout >= WLT_RO_TEX0) {
        uint8_t n = (uint8_t)(xf->readout - WLT_RO_TEX0);

        wl_gx_direct_texture(0, &g_map[0], NULL, NULL);
        wl_gx_direct_texture(1, &g_map[1], NULL, NULL);
        s = wl_tev_add_stage(&p);
        wl_tev_stage_order(s, n, 0, WL_TEV_NONE);
        wl_tev_stage_color(s, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_TEXC, WL_TEV_ADD,
                           WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        wl_tev_stage_alpha(s, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_TEXA, WL_TEV_ADD,
                           WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        // (prev + the fraction map's texel: a = texc, c = 0)
        s = wl_tev_add_stage(&p);
        wl_tev_stage_order(s, n, 1, WL_TEV_NONE);
        wl_tev_stage_color(s, WL_TEV_CC_TEXC, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_CPREV, WL_TEV_ADD,
                           WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        wl_tev_stage_alpha(s, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_APREV, WL_TEV_ADD,
                           WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
    } else {
        bool alpha = xf->readout == WLT_RO_CHAN0_ALPHA || xf->readout == WLT_RO_CHAN1_ALPHA;
        uint8_t channel = xf->readout <= WLT_RO_CHAN0_ALPHA ? WL_TEV_CH_COLOR0A0 : WL_TEV_CH_COLOR1A1;

        s = wl_tev_add_stage(&p);
        wl_tev_stage_order(s, WL_TEV_NONE, WL_TEV_NONE, channel);
        wl_tev_stage_color(s, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO,
                           alpha ? WL_TEV_CC_RASA : WL_TEV_CC_RASC, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1,
                           true, WL_TEV_PREV);
        wl_tev_stage_alpha(s, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_RASA, WL_TEV_ADD,
                           WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
    }
    wl_tev_apply_unchecked(&p);
}

// ---- the state and the vertices --------------------------------------------------------------------

static const float IDENT[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};

// a new draw's state: wlt_xf_defaults
static void fresh(void) {
    wlt_xf_defaults(&g_xf);
    g_n = g_at = 0;
}

static void attr(unsigned a, unsigned input, unsigned count, unsigned type, unsigned frac) {
    g_xf.attr[a].input = (uint8_t)input;
    g_xf.attr[a].count = (uint8_t)count;
    g_xf.attr[a].type = (uint8_t)type;
    g_xf.attr[a].frac = (uint8_t)frac;
}

static void array(unsigned a, const void *data, uint32_t stride) {
    g_xf.attr[a].array = data;
    g_xf.attr[a].stride = stride;
}

static void load(unsigned kind, unsigned row, bool indexed, const float m[3][4]) {
    WltXfLoad *l;

    if (g_xf.loads >= WLT_XF_MAX_LOADS) {
        g_errors++;
        return;
    }
    l = &g_xf.load[g_xf.loads++];
    l->kind = (uint8_t)kind;
    l->row = (uint8_t)row;
    l->indexed = indexed;
    memcpy(l->m, m, sizeof l->m);
}

static void rows(float m[3][4], float a0, float a1, float a2, float a3, float b0, float b1, float b2, float b3,
                 float c0, float c1, float c2, float c3) {
    m[0][0] = a0;
    m[0][1] = a1;
    m[0][2] = a2;
    m[0][3] = a3;
    m[1][0] = b0;
    m[1][1] = b1;
    m[1][2] = b2;
    m[1][3] = b3;
    m[2][0] = c0;
    m[2][1] = c1;
    m[2][2] = c2;
    m[2][3] = c3;
}

static void rgba(uint8_t out[4], uint32_t c) {
    out[0] = (uint8_t)(c >> 24);
    out[1] = (uint8_t)(c >> 16);
    out[2] = (uint8_t)(c >> 8);
    out[3] = (uint8_t)c;
}

static void channel(unsigned ch, bool enable, unsigned amb, unsigned mat, unsigned lights, unsigned diffuse,
                    unsigned attn) {
    WltXfChan *c = &g_xf.chan[ch];

    c->enable = enable;
    c->amb_src = (uint8_t)amb;
    c->mat_src = (uint8_t)mat;
    c->lights = (uint8_t)lights;
    c->diffuse = (uint8_t)diffuse;
    c->attn = (uint8_t)attn;
}

// light j: its colour and position, no attenuation (a = k = (1, 0, 0)), no direction
static WltXfLight *light(unsigned j, uint32_t color, float x, float y, float z) {
    WltXfLight *l = &g_xf.light[j];

    memset(l, 0, sizeof *l);
    rgba(l->color, color);
    l->pos[0] = x;
    l->pos[1] = y;
    l->pos[2] = z;
    l->a[0] = 1.0f;
    l->k[0] = 1.0f;
    g_xf.lights |= (uint8_t)(1u << j);
    return l;
}

static void texgen(unsigned n, unsigned type, unsigned src, unsigned mtx, bool normalize, unsigned post) {
    WltXfTexGen *g = &g_xf.texgen[n];

    g->type = (uint8_t)type;
    g->src = (uint8_t)src;
    g->mtx = (uint8_t)mtx;
    g->normalize = normalize;
    g->post = (uint8_t)post;
}

static void b8(uint32_t v) {
    if (g_at < sizeof g_bytes) {
        g_bytes[g_at++] = (uint8_t)v;
    } else {
        g_errors++;
    }
}

static void b16(uint32_t v) {
    b8(v >> 8);
    b8(v);
}

static void b32(uint32_t v) {
    b16(v >> 16);
    b16(v);
}

static uint32_t fbits(float f) {
    uint32_t u;

    memcpy(&u, &f, sizeof u);
    return u;
}

static void bf(float f) {
    b32(fbits(f));
}

// a vertex made: the next
static void next(void) {
    g_n++;
}

static void draw(void) {
    uint32_t vb = wlt_xf_vertex_bytes(&g_xf);

    if (g_n != 0u && (vb == 0u || vb > MAX_VERTEX || g_at != g_n * vb)) {
        g_errors++;
    } else if (g_n != 0u) {
        wlt_xf_draw(&g_xf, g_bytes, g_n, g_variant);
    }
    g_n = g_at = 0;
}

// cell (i, j)'s pixel centre
static float cx(unsigned i) {
    return (float)(GX0 + GRID * (int)i) + 0.5f;
}

static float cy(unsigned j) {
    return (float)(GY0 + GRID * (int)j) + 0.5f;
}

// a position matrix at PNMTX0 that is the identity, positions sent as three floats: eye = screen
static void screen_positions(void) {
    load(WLT_LOAD_POS, WLT_PNMTX0, false, IDENT);
    attr(WL_GX_VA_POS, WL_GX_IN_DIRECT, WL_GX_COUNT_POS_XYZ, WL_GX_TYPE_F32, 0);
}

// channel 0 the material register, white (a case without colours that reads the depth)
static void white(void) {
    channel(WLT_COLOR0, false, WLT_SRC_REG, WLT_SRC_REG, 0, WLT_DF_NONE, WLT_AF_NONE);
    channel(WLT_ALPHA0, false, WLT_SRC_REG, WLT_SRC_REG, 0, WLT_DF_NONE, WLT_AF_NONE);
    rgba(g_xf.mat[0], 0xFFFFFFFFu);
}

// a deterministic spread of integers
static uint32_t mix(uint32_t a, uint32_t b) {
    uint32_t h = a * 2654435761u ^ (b + 0x9E3779B9u) * 2246822519u;

    h ^= h >> 15;
    h *= 2246822519u;
    return h ^ (h >> 13);
}

// ---- A: matrix memory and the position transform (read by the depth) ---------------------------------

// twenty position matrices at rows 0, 3 .. 57, each a 12 x 12 block of points that names it by its PNMTXIDX:
// (x, y) = 8 (u, v) + the block's corner (and tiny cross terms), z = a u + b v + c w + d with each matrix's own
// a, b, c, d and a w of the point's own; loaded in the FIFO or (indexed) from main memory
static void mtx_pos(bool indexed) {
    unsigned k, u, v;

    fresh();
    attr(WL_GX_VA_PNMTXIDX, WL_GX_IN_DIRECT, 0, 0, 0);
    attr(WL_GX_VA_POS, WL_GX_IN_DIRECT, WL_GX_COUNT_POS_XYZ, WL_GX_TYPE_F32, 0);
    attr(WL_GX_VA_CLR0, WL_GX_IN_DIRECT, WLT_CLR_RGBA, WLT_RGBA8, 0);
    for (k = 0; k < 20u; k++) {
        float m[3][4], fk = (float)k;
        float ox = cx(12u * (k % 5u)), oy = cy(12u * (k / 5u));

        rows(m, 8.0f, fk * 1.0e-5f, 0.0f, ox, fk * -1.0e-5f, 8.0f, 0.0f, oy, (fk + 1.0f) * 0.000244140625f,
             (fk + 1.0f) * -0.0001220703125f, 0.3f + 0.01f * fk, -0.6f + 0.01f * fk);
        load(WLT_LOAD_POS, 3u * k, indexed, m);
    }
    for (k = 0; k < 20u; k++) {
        for (v = 0; v < 12u; v++) {
            for (u = 0; u < 12u; u++) {
                b8(3u * k);
                bf((float)u);
                bf((float)v);
                bf((float)((u * 7u + v * 13u + k * 3u) % 23u) / 22.0f - 0.5f);
                b32((12u * k) << 24 | (21u * u) << 16 | (21u * v) << 8 | 0xFFu);
                next();
            }
        }
    }
    draw();
}

static void c_mtx_pos_imm(void) {
    mtx_pos(false);
}

static void c_mtx_pos_idx(void) {
    mtx_pos(true);
}

// the same at rows that are not multiples of three: 1, 5, 10 .. 55 and 61 (the last three rows), then 62 and 63,
// whose matrices run past the memory's end (the model wraps a read to row 0 and drops a load's rows beyond 63)
static void c_mtx_rows(void) {
    static const uint8_t ROWS[14] = {1, 5, 10, 14, 19, 23, 28, 32, 37, 41, 46, 50, 55, 61};
    unsigned k, u, v;

    for (unsigned pass = 0; pass < 2u; pass++) {
        unsigned count = pass == 0 ? 14u : 3u;

        fresh();
        attr(WL_GX_VA_PNMTXIDX, WL_GX_IN_DIRECT, 0, 0, 0);
        attr(WL_GX_VA_POS, WL_GX_IN_DIRECT, WL_GX_COUNT_POS_XYZ, WL_GX_TYPE_F32, 0);
        white();
        for (k = 0; k < count; k++) {
            unsigned block = pass == 0 ? k : 14u + k;
            unsigned row = pass == 0 ? ROWS[k] : (k == 0 ? 0u : 61u + k);
            float m[3][4], fk = (float)block;

            rows(m, 8.0f, 0.0f, 0.0f, cx(8u * (block % 8u)), 0.0f, 8.0f, 0.0f, cy(8u * (block / 8u)),
                 0.001953125f, 0.0009765625f, 0.25f, -0.9f + 0.04f * fk);
            load(WLT_LOAD_POS, row, false, m);
        }
        for (k = 0; k < count; k++) {
            unsigned row = pass == 0 ? ROWS[k] : (k == 0 ? 0u : 61u + k);

            for (v = 0; v < 8u; v++) {
                for (u = 0; u < 8u; u++) {
                    b8(row);
                    bf((float)u);
                    bf((float)v);
                    bf((float)(u + v) / 16.0f);
                    next();
                }
            }
        }
        draw();
    }
}

// no matrix index sent: GX_SetCurrentMtx's row (0, 6, 33, 57), four draws, a block each
static void c_mtx_current(void) {
    static const uint8_t ROWS[4] = {0, 6, 33, 57};
    unsigned k, u, v;

    for (k = 0; k < 4u; k++) {
        float m[3][4], fk = (float)k;

        fresh();
        screen_positions();
        g_xf.loads = 0;
        white();
        rows(m, 8.0f, 0.0f, 0.0f, cx(16u * k), 0.0f, 8.0f, 0.0f, cy(0), 0.00048828125f * (fk + 1.0f),
             0.000244140625f, 0.5f, -0.75f + 0.1f * fk);
        load(WLT_LOAD_POS, ROWS[k], false, m);
        g_xf.current = ROWS[k];
        for (v = 0; v < 48u; v++) {
            for (u = 0; u < 16u; u++) {
                bf((float)u);
                bf((float)v);
                bf((float)((u * 5u + v * 3u) % 17u) / 34.0f);
                next();
            }
        }
        draw();
    }
}

// a row's dot product where the order and precision of its sums show: z = A u + B v + C w + D with C w + D
// cancelling to about -1/2 at a magnitude of 4096 (ulp 2^-11: 4096 depth units), A u + B v small (summed
// before the cancellation it is rounded to that ulp, after it it is not), and C = 1 + 2^-12 whose product
// with w = 4096 + k 2^-11 is rounded (a fused multiply-add would keep k 2^-23: 126 depth units)
static void c_mtx_dot(void) {
    static const float ABCD[6][4] = {
        {0.000244140625f, 0.00006103515625f, -1.0f, 4095.5f},
        {0.000244140625f, 0.00006103515625f, 1.000244140625f, -4097.5f},
        {0.0009765625f, -0.00048828125f, -1.0f, 4095.75f},
        {0.001f, 0.0003f, -0.999f, 4091.3f},
        {-0.000244140625f, 0.00006103515625f, 1.0f, -4096.25f},
        {0.0001f, 0.0001f, 0.7f, -2867.9f},
    };
    unsigned k, u, v;

    for (k = 0; k < 6u; k++) {
        float m[3][4];

        fresh();
        attr(WL_GX_VA_POS, WL_GX_IN_DIRECT, WL_GX_COUNT_POS_XYZ, WL_GX_TYPE_F32, 0);
        white();
        rows(m, 8.0f, 0.0f, 0.0f, cx(0), 0.0f, 8.0f, 0.0f, cy(8u * k), ABCD[k][0], ABCD[k][1], ABCD[k][2],
             ABCD[k][3]);
        load(WLT_LOAD_POS, WLT_PNMTX0, false, m);
        for (v = 0; v < 8u; v++) {
            for (u = 0; u < 64u; u++) {
                float w = 4096.0f + (float)((u * 3u + v * 5u) % 64u) * 0.00048828125f;

                if (k == 3u) {
                    w = 4096.0f + (float)(mix(u, v) % 4096u) * 0.00005f;
                } else if (k == 5u) {
                    w = 4096.0f + (float)(mix(v, u) % 1024u) * 0.00048828125f;
                }
                bf((float)u);
                bf((float)v);
                bf(w);
                next();
            }
        }
        draw();
    }
}

// Pythagorean (cos, sin) pairs: rotations whose numbers are exact decimals
static const float ROT[10][2] = {{1.0f, 0.0f},    {0.6f, 0.8f},   {0.0f, 1.0f},  {-0.8f, 0.6f},  {-1.0f, 0.0f},
                                 {0.28f, 0.96f}, {0.96f, -0.28f}, {-0.6f, -0.8f}, {0.8f, -0.6f}, {-0.28f, 0.96f}};

// ten normal matrices (rows 0, 3 .. 27, the odd ones loaded from main memory) paired with position matrices that
// place their blocks: rotations about z, scaled (1/1000 .. 1000: the normal is made of unit length before it
// is lit), a shear and an unequal scale; and position matrix 33, whose normal matrix is row 33 mod 32 = 1 (GX.pdf
// Eq. 5-6: across matrices 0 and 1). Lit by a light far along (0.6, 0.8, 0), the signed dot product:
// 128 + 127 N.L
static void c_nrm_mtx(void) {
    static const float SCALE[10] = {1.0f, 1.0f, 0.5f, 2.0f, 1.0f, 0.001f, 1.0f, 1000.0f, 1.0f, 1.0f};
    unsigned k, u, v;

    fresh();
    attr(WL_GX_VA_PNMTXIDX, WL_GX_IN_DIRECT, 0, 0, 0);
    attr(WL_GX_VA_POS, WL_GX_IN_DIRECT, WL_GX_COUNT_POS_XYZ, WL_GX_TYPE_F32, 0);
    attr(WL_GX_VA_NRM, WL_GX_IN_DIRECT, WLT_NRM_XYZ, WL_GX_TYPE_F32, 0);
    for (k = 0; k < 11u; k++) {
        unsigned row = k < 10u ? 3u * k : 33u;
        float m[3][4], ox = k < 10u ? cx(12u * (k % 5u)) : cx(60), oy = k < 10u ? cy(24u * (k / 5u)) : cy(0);

        rows(m, 1.0f, 0.0f, 0.0f, ox, 0.0f, 1.0f, 0.0f, oy, 0.0f, 0.0f, 1.0f, 0.0f);
        load(WLT_LOAD_POS, row, false, m);
        if (k < 10u) {
            float c = ROT[k][0] * SCALE[k], s = ROT[k][1] * SCALE[k];

            rows(m, c, -s, 0.0f, 0.0f, s, c, 0.0f, 0.0f, 0.0f, 0.0f, SCALE[k], 0.0f);
            if (k == 8u) {
                rows(m, 1.0f, 0.5f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.25f, 0.0f, 1.0f, 0.0f);
            } else if (k == 9u) {
                rows(m, 2.0f * c, -2.0f * s, 0.0f, 0.0f, 0.5f * s, 0.5f * c, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f);
            }
            load(WLT_LOAD_NRM, row, (k & 1u) != 0u, m);
        }
    }
    channel(WLT_COLOR0, true, WLT_SRC_REG, WLT_SRC_REG, 1, WLT_DF_SIGN, WLT_AF_NONE);
    channel(WLT_ALPHA0, false, WLT_SRC_REG, WLT_SRC_REG, 0, WLT_DF_NONE, WLT_AF_NONE);
    rgba(g_xf.amb[0], 0x808080FFu);
    rgba(g_xf.mat[0], 0xFFFFFFFFu);
    light(0, 0x7F7F7FFFu, 6.0e17f, 8.0e17f, 0.0f);
    for (k = 0; k < 11u; k++) {
        unsigned row = k < 10u ? 3u * k : 33u, w = k < 10u ? 12u : 4u, h = k < 10u ? 24u : 48u;

        for (v = 0; v < h; v++) {
            for (u = 0; u < w; u++) {
                b8(row);
                bf(8.0f * (float)u);
                bf(8.0f * (float)v);
                bf(-0.5f);
                bf((float)((int)((u + v) % 7u) - 3));
                bf((float)((int)((u * 3u + v) % 5u) - 2));
                bf((float)((int)((u + 2u * v) % 3u) - 1) * 0.5f);
                next();
            }
        }
    }
    draw();
}

// texture matrices chosen by the vertex (TEX0MTXIDX): five 2x4 at rows 30 .. 42 (the odd ones loaded from main
// memory), then five 3x4 at rows 45 .. 57; s and t read (WLT_RO_TEX0)
static void c_tex_mtx(void) {
    unsigned pass, k, u, v;

    for (pass = 0; pass < 2u; pass++) {
        fresh();
        screen_positions();
        attr(WL_GX_VA_PNMTXIDX + 1u, WL_GX_IN_DIRECT, 0, 0, 0);
        attr(WL_GX_VA_TEX0, WL_GX_IN_DIRECT, WLT_TEX_ST, WL_GX_TYPE_F32, 0);
        white();
        g_xf.num_texgens = 1;
        texgen(0, pass == 0 ? WLT_TG_MTX2x4 : WLT_TG_MTX3x4, WLT_TG_TEX0, WLT_TEXMTX0, false, WLT_DTTIDENTITY);
        g_xf.readout = WLT_RO_TEX0;
        for (k = 0; k < 5u; k++) {
            float m[3][4], c = ROT[k + 5u * pass][0], s = ROT[k + 5u * pass][1], fk = (float)k;

            rows(m, c * (0.5f + 0.25f * fk), -s, 0.0f, 0.03125f * fk, s, c * 0.75f, 0.0f, 0.5f - 0.0625f * fk,
                 0.25f * fk, 0.125f, 0.0f, 1.0f + 0.25f * fk);
            load(pass == 0 ? WLT_LOAD_TEX2 : WLT_LOAD_TEX3, 30u + 15u * pass + 3u * k, (k & 1u) != 0u, m);
        }
        for (k = 0; k < 5u; k++) {
            for (v = 0; v < 4u; v++) {
                for (u = 0; u < 64u; u++) {
                    unsigned j = 24u * pass + 4u * k + v;

                    b8(30u + 15u * pass + 3u * k);
                    bf(cx(u));
                    bf(cy(j));
                    bf(-0.5f);
                    bf((float)u / 64.0f);
                    bf((float)(v + 4u * k) / 32.0f);
                    next();
                }
            }
        }
        draw();
    }
}

// ---- B: the vertex formats ---------------------------------------------------------------------------

static void put_code(unsigned type, int32_t code) {
    if (type == WL_GX_TYPE_U8 || type == WL_GX_TYPE_S8) {
        b8((uint32_t)code & 0xFFu);
    } else {
        b16((uint32_t)code & 0xFFFFu);
    }
}

// positions of one fixed-point type at several fracs, four rows each: x and y codes u and the row (placed by a
// matrix of 8 2^frac), z the code under test, read by the depth: z' = code 2^-17 (2^-9 for 8 bits) - 1/2
// (- 3/4 unsigned)
static void pos_format(unsigned type, const uint8_t *fracs, unsigned count) {
    bool wide = type == WL_GX_TYPE_U16 || type == WL_GX_TYPE_S16;
    bool sign = type == WL_GX_TYPE_S8 || type == WL_GX_TYPE_S16;
    unsigned f, r, u;

    for (f = 0; f < count; f++) {
        float m[3][4], scale = ldexpf(8.0f, fracs[f]);

        fresh();
        white();
        attr(WL_GX_VA_POS, WL_GX_IN_DIRECT, WL_GX_COUNT_POS_XYZ, type, fracs[f]);
        rows(m, scale, 0.0f, 0.0f, cx(0), 0.0f, scale, 0.0f, cy(4u * f), 0.0f, 0.0f,
             ldexpf(1.0f, (int)fracs[f] - (wide ? 17 : 9)), sign ? -0.5f : -0.75f);
        load(WLT_LOAD_POS, WLT_PNMTX0, false, m);
        for (r = 0; r < 4u; r++) {
            for (u = 0; u < 64u; u++) {
                int32_t code = wide ? (int32_t)(((r * 64u + u) * 256u + (mix(u, r + f) & 255u)) & 0xFFFFu)
                                    : (int32_t)((r * 64u + u) & 255u);

                code -= sign ? (wide ? 32768 : 128) : 0;
                put_code(type, (int32_t)u);
                put_code(type, (int32_t)r);
                put_code(type, code);
                next();
            }
        }
        draw();
    }
}

static const uint8_t FRACS16[11] = {0, 1, 4, 8, 12, 14, 15, 16, 20, 24, 31};
static const uint8_t FRACS8[10] = {0, 1, 3, 6, 7, 8, 12, 16, 24, 31};

static void c_pos_u8(void) {
    pos_format(WL_GX_TYPE_U8, FRACS8, 10);
}
static void c_pos_s8(void) {
    pos_format(WL_GX_TYPE_S8, FRACS8, 10);
}
static void c_pos_u16(void) {
    pos_format(WL_GX_TYPE_U16, FRACS16, 11);
}
static void c_pos_s16(void) {
    pos_format(WL_GX_TYPE_S16, FRACS16, 11);
}

// two-component positions (GX_POS_XY: z is 0), as floats and as S16 with 4 fractional bits:
// z' = u / 256 + r / 512 + z / 4 - 3/4
static void c_pos_xy(void) {
    unsigned pass, r, u;

    for (pass = 0; pass < 2u; pass++) {
        float m[3][4];

        fresh();
        white();
        attr(WL_GX_VA_POS, WL_GX_IN_DIRECT, WL_GX_COUNT_POS_XY, pass == 0 ? WL_GX_TYPE_F32 : WL_GX_TYPE_S16,
             pass == 0 ? 0u : 4u);
        rows(m, 8.0f, 0.0f, 0.0f, cx(0), 0.0f, 8.0f, 0.0f, cy(24u * pass), 0.00390625f, 0.001953125f, 0.25f,
             -0.75f);
        load(WLT_LOAD_POS, WLT_PNMTX0, false, m);
        for (r = 0; r < 24u; r++) {
            for (u = 0; u < 64u; u++) {
                if (pass == 0) {
                    bf((float)u);
                    bf((float)r);
                } else {
                    b16(16u * u);
                    b16(16u * r);
                }
                next();
            }
        }
        draw();
    }
}

// floats beyond the usual: denormal positions (z = k 2^-140, by 2^130: z' = k 2^-10 - 3/4; flushed to 0, -3/4),
// denormal matrix entries (eight matrices, C = m 2^-149, by z = 2^125 (1 + u / 64)), huge finite numbers
// (z = 2^100 (1 + u / 64) by 2^-102), a product past the largest float (3e38 by 2: infinite, not drawn) and
// 0 times infinity (z infinite, C 0: NaN, not drawn), read by the depth
static void c_f32_special(void) {
    unsigned pass, r, u;

    for (pass = 0; pass < 5u; pass++) {
        float m[3][4];
        unsigned row0 = pass == 0 ? 0u : pass == 1 ? 8u : pass == 2 ? 16u : pass == 3 ? 24u : 28u;
        unsigned count = pass < 3u ? 8u : 4u;

        fresh();
        white();
        attr(WL_GX_VA_POS, WL_GX_IN_DIRECT, WL_GX_COUNT_POS_XYZ, WL_GX_TYPE_F32, 0);
        if (pass == 1u) {
            attr(WL_GX_VA_PNMTXIDX, WL_GX_IN_DIRECT, 0, 0, 0);
            for (r = 0; r < 8u; r++) {
                float c;
                uint32_t bits = ((r + 1u) * 0x0F1234u) & 0x3FFFFFu;

                memcpy(&c, &bits, sizeof c);
                rows(m, 8.0f, 0.0f, 0.0f, cx(0), 0.0f, 8.0f, 0.0f, cy(row0 + r), 0.0f, 0.0f, c, -0.75f);
                load(WLT_LOAD_POS, 3u * r, false, m);
            }
        } else {
            float c = pass == 0 ? ldexpf(1.0f, 130) : pass == 2 ? ldexpf(1.0f, -102) : pass == 3 ? 2.0f : 0.0f;

            rows(m, 8.0f, 0.0f, 0.0f, cx(0), 0.0f, 8.0f, 0.0f, cy(row0), 0.0f, 0.0f, c, -0.75f);
            load(WLT_LOAD_POS, WLT_PNMTX0, false, m);
        }
        for (r = 0; r < count; r++) {
            for (u = 0; u < 64u; u++) {
                if (pass == 1u) {
                    b8(3u * r);
                }
                bf((float)u);
                bf(pass == 1u ? 0.0f : (float)r);
                if (pass == 0u) {
                    b32((1u + mix(u, r) % 255u) << 9);
                } else if (pass == 1u) {
                    bf(ldexpf(1.0f + (float)u / 64.0f, 125));
                } else if (pass == 2u) {
                    bf(ldexpf(1.0f + (float)u / 64.0f, 100));
                } else if (pass == 3u) {
                    bf(3.0e38f);
                } else {
                    b32(0x7F800000u);
                }
                next();
            }
        }
        draw();
    }
}

// the indexed attributes' arrays (big-endian elements, as GX reads them)
static _Alignas(32) uint8_t g_array[3][16384];

static void put_be(uint8_t *p, uint32_t v, unsigned bytes) {
    unsigned i;

    for (i = 0; i < bytes; i++) {
        p[i] = (uint8_t)(v >> (8u * (bytes - 1u - i)));
    }
}

// a normal's code for (u, v, which component), spread over the type's range
static int32_t normal_code(unsigned type, unsigned u, unsigned v, unsigned c) {
    uint32_t h = mix(u + 64u * c, v);

    return type == WL_GX_TYPE_S8 ? (int32_t)(int8_t)(h & 0xFFu) : (int32_t)(int16_t)(h & 0xFFFFu);
}

// normals read back through a 2x4 generator from the normal (binormal, tangent) and the matrix
// s = n.x / 4 + 1/2 + 2^-9 (n.z for the z rows): 256 s = 64 n.x + 128.5, so an S8 code reads whole (red its
// code + 128) and an S16 one to 2^-7 (the fraction's blue); the frac the format names is not the normal's
// (S8 6, S16 14: man GXSetVtxAttrFmt), one pass names 5. Passes: S8 x,y; S8 z; S16 x,y; S16 z; F32 x,y; S16 with
// frac 5; NBT's binormal; NBT's tangent; NBT3 at three indices (INDEX8, S16); an INDEX16 S8 normal
static void c_nrm_formats(void) {
    static const struct {
        uint8_t type, frac, count, input, src, z, rows;
    } P[10] = {
        {WL_GX_TYPE_S8, 0, WLT_NRM_XYZ, WL_GX_IN_DIRECT, WLT_TG_NRM, 0, 8},
        {WL_GX_TYPE_S8, 0, WLT_NRM_XYZ, WL_GX_IN_DIRECT, WLT_TG_NRM, 1, 4},
        {WL_GX_TYPE_S16, 0, WLT_NRM_XYZ, WL_GX_IN_DIRECT, WLT_TG_NRM, 0, 8},
        {WL_GX_TYPE_S16, 0, WLT_NRM_XYZ, WL_GX_IN_DIRECT, WLT_TG_NRM, 1, 4},
        {WL_GX_TYPE_F32, 0, WLT_NRM_XYZ, WL_GX_IN_DIRECT, WLT_TG_NRM, 0, 4},
        {WL_GX_TYPE_S16, 5, WLT_NRM_XYZ, WL_GX_IN_DIRECT, WLT_TG_NRM, 0, 4},
        {WL_GX_TYPE_S16, 0, WLT_NRM_NBT, WL_GX_IN_DIRECT, WLT_TG_BINRM, 0, 4},
        {WL_GX_TYPE_S16, 0, WLT_NRM_NBT, WL_GX_IN_DIRECT, WLT_TG_TANGENT, 0, 4},
        {WL_GX_TYPE_S16, 0, WLT_NRM_NBT3, WL_GX_IN_INDEX8, WLT_TG_TANGENT, 0, 2},
        {WL_GX_TYPE_S8, 0, WLT_NRM_XYZ, WL_GX_IN_INDEX16, WLT_TG_NRM, 0, 2},
    };
    unsigned pass, row = 0, r, u, c, i;

    for (pass = 0; pass < 10u; pass++) {
        unsigned type = P[pass].type, size = type == WL_GX_TYPE_S8 ? 1u : type == WL_GX_TYPE_S16 ? 2u : 4u;
        unsigned vectors = P[pass].count == WLT_NRM_XYZ ? 1u : 3u;
        float m[3][4];

        fresh();
        white();
        screen_positions();
        attr(WL_GX_VA_NRM, P[pass].input, P[pass].count, type, P[pass].frac);
        g_xf.num_texgens = 1;
        texgen(0, WLT_TG_MTX2x4, P[pass].src, WLT_TEXMTX0, false, WLT_DTTIDENTITY);
        g_xf.readout = WLT_RO_TEX0;
        if (P[pass].z) {
            rows(m, 0.0f, 0.0f, 0.25f, 0.501953125f, 0.25f, 0.0f, 0.0f, 0.501953125f, 0, 0, 0, 0);
        } else {
            rows(m, 0.25f, 0.0f, 0.0f, 0.501953125f, 0.0f, 0.25f, 0.0f, 0.501953125f, 0, 0, 0, 0);
        }
        load(WLT_LOAD_TEX2, WLT_TEXMTX0, false, m);
        if (P[pass].input != WL_GX_IN_DIRECT) {
            // (256 vectors of three components, each its own element)
            for (i = 0; i < 256u; i++) {
                for (c = 0; c < 3u; c++) {
                    put_be(&g_array[0][(3u * i + c) * size], (uint32_t)normal_code(type, i % 64u, i / 64u + 40u, c),
                           size);
                }
            }
            wl_gpu_buffer_commit(g_array[0], sizeof g_array[0]);
            array(WL_GX_VA_NRM, g_array[0], 3u * size);
        }
        for (r = 0; r < P[pass].rows; r++, row++) {
            for (u = 0; u < 64u; u++) {
                bf(cx(u));
                bf(cy(row));
                bf(-0.5f);
                if (P[pass].input == WL_GX_IN_INDEX8) {
                    for (c = 0; c < 3u; c++) {
                        b8((u * 3u + r * 64u + c * 85u) & 0xFFu);
                    }
                } else if (P[pass].input == WL_GX_IN_INDEX16) {
                    b16((u + r * 64u) & 0xFFu);
                } else {
                    for (i = 0; i < vectors; i++) {
                        for (c = 0; c < 3u; c++) {
                            int32_t code = normal_code(type, u, row + 16u * i, c);

                            if (type == WL_GX_TYPE_F32) {
                                bf((float)code / 16384.0f + (float)(u & 7u) * 0.0000152587890625f);
                            } else {
                                put_code(type, code);
                            }
                        }
                    }
                }
                next();
            }
        }
        draw();
    }
}

// a colour of each format through a channel that is not lit (its material the vertex's): RGB565, RGB8, RGBX8,
// RGBA4, RGBA6, RGBA8, eight rows each; the colour read, or (alpha) its alpha as grey. The model widens 5, 6 and
// 4 bits by repeating their high bits.
static void clr_formats(bool alpha) {
    static const uint8_t TYPES[6] = {WLT_RGB565, WLT_RGB8, WLT_RGBX8, WLT_RGBA4, WLT_RGBA6, WLT_RGBA8};
    unsigned f, r, u;

    for (f = 0; f < 6u; f++) {
        fresh();
        screen_positions();
        attr(WL_GX_VA_CLR0, WL_GX_IN_DIRECT, f < 3u ? WLT_CLR_RGB : WLT_CLR_RGBA, TYPES[f], 0);
        g_xf.readout = alpha ? WLT_RO_CHAN0_ALPHA : WLT_RO_CHAN0;
        for (r = 0; r < 8u; r++) {
            for (u = 0; u < 64u; u++) {
                uint32_t k = r * 64u + u, h = mix(k, f);

                bf(cx(u));
                bf(cy(8u * f + r));
                bf(-0.5f);
                switch (TYPES[f]) {
                case WLT_RGB565:
                    b16((k & 31u) << 11 | ((k >> 3) & 63u) << 5 | ((k * 7u + 3u) & 31u));
                    break;
                case WLT_RGB8:
                    b8(k);
                    b8(k * 3u);
                    b8(h);
                    break;
                case WLT_RGBX8:
                    b8(k);
                    b8(h);
                    b8(k * 5u);
                    b8(0x5Au);
                    break;
                case WLT_RGBA4:
                    b16((k & 15u) << 12 | ((k >> 4) & 15u) << 8 | ((k >> 1) & 15u) << 4 | ((k * 3u >> 2) & 15u));
                    break;
                case WLT_RGBA6: {
                    uint32_t v = (k & 63u) << 18 | ((k >> 3) & 63u) << 12 | ((k * 5u) & 63u) << 6 | ((k >> 2) & 63u);

                    b8(v >> 16);
                    b8(v >> 8);
                    b8(v);
                    break;
                }
                default:
                    b32(h);
                    break;
                }
                next();
            }
        }
        draw();
    }
}

static void c_clr_formats(void) {
    clr_formats(false);
}

static void c_clr_formats_alpha(void) {
    clr_formats(true);
}

// texture coordinates of each type and frac (U8 0, 4, 8; S8 0, 7; U16 0, 8, 16; S16 0, 8, 15; F32) through a
// 2x4 matrix s = code / 256 + 2^-9, t = code / 65536 + 2^-17: red the code's low byte, green its high one
static void c_tex_formats(void) {
    static const uint8_t TF[12][2] = {{WL_GX_TYPE_U8, 0},  {WL_GX_TYPE_U8, 4},   {WL_GX_TYPE_U8, 8},
                                      {WL_GX_TYPE_S8, 0},  {WL_GX_TYPE_S8, 7},   {WL_GX_TYPE_U16, 0},
                                      {WL_GX_TYPE_U16, 8}, {WL_GX_TYPE_U16, 16}, {WL_GX_TYPE_S16, 0},
                                      {WL_GX_TYPE_S16, 8}, {WL_GX_TYPE_S16, 15}, {WL_GX_TYPE_F32, 8}};
    unsigned f, r, u;

    for (f = 0; f < 12u; f++) {
        unsigned type = TF[f][0], frac = TF[f][1];
        float m[3][4];

        fresh();
        white();
        screen_positions();
        attr(WL_GX_VA_TEX0, WL_GX_IN_DIRECT, WLT_TEX_ST, type, frac);
        g_xf.num_texgens = 1;
        texgen(0, WLT_TG_MTX2x4, WLT_TG_TEX0, WLT_TEXMTX0, false, WLT_DTTIDENTITY);
        g_xf.readout = WLT_RO_TEX0;
        rows(m, ldexpf(1.0f, (int)frac - 8), 0.0f, 0.0f, 0.001953125f, ldexpf(1.0f, (int)frac - 16), 0.0f, 0.0f,
             0.00000762939453125f, 0, 0, 0, 0);
        load(WLT_LOAD_TEX2, WLT_TEXMTX0, false, m);
        for (r = 0; r < 4u; r++) {
            for (u = 0; u < 64u; u++) {
                uint32_t h = mix(u + 64u * r, f);
                int32_t code;

                bf(cx(u));
                bf(cy(4u * f + r));
                bf(-0.5f);
                switch (type) {
                case WL_GX_TYPE_U8:
                    code = (int32_t)((r * 64u + u) & 255u);
                    break;
                case WL_GX_TYPE_S8:
                    code = (int32_t)((r * 64u + u) & 255u) - 128;
                    break;
                case WL_GX_TYPE_U16:
                    code = (int32_t)(h & 0xFFFFu);
                    break;
                default:
                    code = (int32_t)(h & 0xFFFFu) - 32768;
                    break;
                }
                if (type == WL_GX_TYPE_F32) {
                    bf((float)code / 256.0f);
                    bf(0.25f);
                } else {
                    put_code(type, code);
                    put_code(type, (int32_t)(h >> 16));
                }
                next();
            }
        }
        draw();
    }
}

// indexed attributes: positions at an INDEX8 (0 .. 255; 255 is reserved: "used to disable the vertex", man
// GXSetVtxDesc) with colours at the same INDEX8; positions at an INDEX16 (0 .. 1023, and 0xFFFF reserved) with
// direct colours; a texture coordinate at an INDEX16 (read by WLT_RO_TEX0)
static void c_index(void) {
    unsigned i, pass;

    for (i = 0; i < 1024u; i++) {
        float p[3] = {cx(i % 64u), cy(i < 256u ? i / 64u : 4u + (i - 256u) / 64u), -0.5f + (float)i / 4096.0f};

        if (i < 256u) {
            put_be(&g_array[0][12u * i], fbits(p[0]), 4);
            put_be(&g_array[0][12u * i + 4u], fbits(p[1]), 4);
            put_be(&g_array[0][12u * i + 8u], fbits(p[2]), 4);
            put_be(&g_array[2][4u * i], mix(i, 7) | 0xFFu, 4);
        }
        put_be(&g_array[1][12u * i], fbits(p[0]), 4);
        put_be(&g_array[1][12u * i + 4u], fbits(i < 256u ? p[1] + 32.0f : p[1]), 4);
        put_be(&g_array[1][12u * i + 8u], fbits(p[2]), 4);
        // (the coordinates' array: (i / 1024 + 2^-10, i / 256 + 2^-9), after the colours)
        put_be(&g_array[2][1024u + 8u * i], fbits((float)i / 1024.0f + 0.0009765625f), 4);
        put_be(&g_array[2][1024u + 8u * i + 4u], fbits((float)i / 256.0f + 0.001953125f), 4);
    }
    wl_gpu_buffer_commit(g_array, sizeof g_array);
    for (pass = 0; pass < 3u; pass++) {
        fresh();
        load(WLT_LOAD_POS, WLT_PNMTX0, false, IDENT);
        if (pass == 0u) {
            attr(WL_GX_VA_POS, WL_GX_IN_INDEX8, WL_GX_COUNT_POS_XYZ, WL_GX_TYPE_F32, 0);
            array(WL_GX_VA_POS, g_array[0], 12);
            attr(WL_GX_VA_CLR0, WL_GX_IN_INDEX8, WLT_CLR_RGBA, WLT_RGBA8, 0);
            array(WL_GX_VA_CLR0, g_array[2], 4);
            for (i = 0; i < 256u; i++) {
                b8(i);
                b8(i);
                next();
            }
        } else if (pass == 1u) {
            attr(WL_GX_VA_POS, WL_GX_IN_INDEX16, WL_GX_COUNT_POS_XYZ, WL_GX_TYPE_F32, 0);
            array(WL_GX_VA_POS, g_array[1], 12);
            attr(WL_GX_VA_CLR0, WL_GX_IN_DIRECT, WLT_CLR_RGBA, WLT_RGBA8, 0);
            for (i = 256; i < 1024u; i++) {
                b16(i);
                b32(mix(i, 9) | 0xFFu);
                next();
            }
            // (the reserved index, which would read past the array's end)
            b16(0xFFFFu);
            b32(0xFFFFFFFFu);
            next();
        } else {
            attr(WL_GX_VA_POS, WL_GX_IN_DIRECT, WL_GX_COUNT_POS_XYZ, WL_GX_TYPE_F32, 0);
            attr(WL_GX_VA_TEX0, WL_GX_IN_INDEX16, WLT_TEX_ST, WL_GX_TYPE_F32, 0);
            array(WL_GX_VA_TEX0, &g_array[2][1024], 8);
            g_xf.num_texgens = 1;
            g_xf.readout = WLT_RO_TEX0;
            white();
            for (i = 0; i < 256u; i++) {
                bf(cx(i % 64u));
                bf(cy(16u + i / 64u));
                bf(-0.5f);
                b16((i * 37u) & 1023u);
                next();
            }
        }
        draw();
    }
}

// ---- C and D: normalisation and lighting (read by the colour) ------------------------------------------

// a lit draw's usual set-up: positions on the screen and a normal of floats, channel 0 lit (its material the
// register, white), the ambient grey g
static void lit_setup(unsigned diffuse, unsigned attn, unsigned lights, uint32_t ambient) {
    screen_positions();
    attr(WL_GX_VA_NRM, WL_GX_IN_DIRECT, WLT_NRM_XYZ, WL_GX_TYPE_F32, 0);
    channel(WLT_COLOR0, true, WLT_SRC_REG, WLT_SRC_REG, lights, diffuse, attn);
    channel(WLT_ALPHA0, false, WLT_SRC_REG, WLT_SRC_REG, 0, WLT_DF_NONE, WLT_AF_NONE);
    rgba(g_xf.amb[0], ambient);
    rgba(g_xf.mat[0], 0xFFFFFFFFu);
}

static void put_point(unsigned i, unsigned j) {
    bf(cx(i));
    bf(cy(j));
    bf(-0.5f);
}

static void put_normal(float x, float y, float z) {
    bf(x);
    bf(y);
    bf(z);
}

// normals of eight lengths (2^-20, 1/1000, 0.37, 1, 3.3, 1000, 1e10, 1e19: the last one's square passes the
// largest float) in directions spread over the sphere, lit by a light far along (0, 0.6, 0.8), signed:
// 128 + 127 N.L of the normal made of unit length (GX.pdf 6.3)
static void c_lit_normalize(void) {
    static const float LENGTH[8] = {0.00000095367431640625f, 0.001f, 0.37f, 1.0f, 3.3f, 1000.0f, 1.0e10f, 1.0e19f};
    unsigned r, u;

    fresh();
    lit_setup(WLT_DF_SIGN, WLT_AF_NONE, 1, 0x808080FFu);
    light(0, 0x7F7F7FFFu, 0.0f, 6.0e17f, 8.0e17f);
    for (r = 0; r < 48u; r++) {
        float l = LENGTH[r / 6u];

        for (u = 0; u < 64u; u++) {
            float x = (float)((int)(u % 9u) - 4), y = (float)((int)((u / 9u + r) % 7u) - 3),
                  z = (float)((int)(r % 6u) - 2) + 0.5f;

            put_point(u, r);
            put_normal(x * l, y * l, z * l);
            next();
        }
    }
    draw();
}

// a generator's optional normalisation (man GXSetTexCoordGen2): (s, t, q) / |(s, t, q)| between the first matrix
// and the post-transform one, read through a post matrix s' = s / 4 + 1/2 + 2^-9 (red 64 s + 128, the blue its
// fraction). Blocks: 3x4 normalised; 3x4 not; 2x4 normalised (q 1; a normal sent too); 2x4 normalised where the
// vertex has only a position and the coordinate, which the SDK does not normalise
static void c_tg_normalize(void) {
    unsigned pass, r, u;

    for (pass = 0; pass < 4u; pass++) {
        float m[3][4];

        fresh();
        white();
        screen_positions();
        if (pass == 2u) {
            attr(WL_GX_VA_NRM, WL_GX_IN_DIRECT, WLT_NRM_XYZ, WL_GX_TYPE_F32, 0);
        }
        attr(WL_GX_VA_TEX0, WL_GX_IN_DIRECT, WLT_TEX_ST, WL_GX_TYPE_F32, 0);
        g_xf.num_texgens = 1;
        texgen(0, pass < 2u ? WLT_TG_MTX3x4 : WLT_TG_MTX2x4, WLT_TG_TEX0, WLT_TEXMTX0, pass != 1u, WLT_DTTMTX0);
        g_xf.readout = WLT_RO_TEX0;
        rows(m, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.5f, 0.25f, 0.0f, 0.5f);
        load(pass < 2u ? WLT_LOAD_TEX3 : WLT_LOAD_TEX2, WLT_TEXMTX0, false, m);
        rows(m, 0.25f, 0.0f, 0.0f, 0.501953125f, 0.0f, 0.25f, 0.0f, 0.501953125f, 0.0f, 0.0f, 0.0f, 1.0f);
        load(WLT_LOAD_TEX3, WLT_DTTMTX0, false, m);
        for (r = 0; r < 12u; r++) {
            for (u = 0; u < 64u; u++) {
                put_point(u, 12u * pass + r);
                if (pass == 2u) {
                    put_normal(0.0f, 0.0f, 1.0f);
                }
                bf((float)u / 16.0f - 2.0f);
                bf((float)r / 3.0f - 1.75f);
                next();
            }
        }
        draw();
    }
}

// a light near the probes (320, 224, 200 above them) and normals tilted over the rows and columns: the diffuse
// functions GX_DF_NONE, GX_DF_SIGN and GX_DF_CLAMP (16 rows each), ambient 64, the light (200, 150, 100)
static void c_lit_diffuse(void) {
    static const uint8_t FN[3] = {WLT_DF_NONE, WLT_DF_SIGN, WLT_DF_CLAMP};
    unsigned pass, r, u;

    for (pass = 0; pass < 3u; pass++) {
        fresh();
        lit_setup(FN[pass], WLT_AF_NONE, 1, 0x404040FFu);
        light(0, 0xC89664FFu, 320.5f, 224.5f, 200.0f);
        // (the clamped pass's light loaded from main memory: GXLoadLightObjIndx)
        g_xf.lights_indexed = pass == 2u ? 1u : 0u;
        for (r = 0; r < 16u; r++) {
            for (u = 0; u < 64u; u++) {
                put_point(u, 16u * pass + r);
                put_normal((float)((int)(u % 16u) - 8) / 4.0f, (float)((int)((r + u / 16u) % 16u) - 8) / 4.0f,
                           (float)(u / 16u) - 1.0f);
                next();
            }
        }
        draw();
    }
}

// the material times the light: no lights, the channel lit, the ambient register (one value a row, 48 draws)
// times the vertex's colour (the material: 64 values a row): GX.pdf Eq. 6-3, its rounding
static void c_lit_matamb(void) {
    unsigned r, u;

    for (r = 0; r < 48u; r++) {
        uint32_t a = r * 255u / 47u;

        fresh();
        screen_positions();
        attr(WL_GX_VA_CLR0, WL_GX_IN_DIRECT, WLT_CLR_RGBA, WLT_RGBA8, 0);
        channel(WLT_COLOR0, true, WLT_SRC_REG, WLT_SRC_VTX, 0, WLT_DF_NONE, WLT_AF_NONE);
        channel(WLT_ALPHA0, false, WLT_SRC_REG, WLT_SRC_VTX, 0, WLT_DF_NONE, WLT_AF_NONE);
        rgba(g_xf.amb[0], a << 24 | ((a * 7u + 3u) & 255u) << 16 | (255u - a) << 8 | 0xFFu);
        for (u = 0; u < 64u; u++) {
            uint32_t m = u * 255u / 63u;

            put_point(u, r);
            b32(m << 24 | (255u - m) << 16 | ((m * 5u + r) & 255u) << 8 | 0xFFu);
            next();
        }
        draw();
    }
}

// fractional sums: a light whose attenuation is 1 / (k2 d^2) (GX_AF_SPOT, a = (1, 0, 0)) over the probes, colour
// (255, 191, 127): sums from about 300 to 10, ambient 0 (GX.pdf Eq. 6-6's SignedInt and clamp); then two lights
// on either side of normals that face one, signed, ambient 128 (a sum of both signs)
static void c_lit_sum(void) {
    unsigned pass, r, u;

    for (pass = 0; pass < 2u; pass++) {
        WltXfLight *l;

        fresh();
        lit_setup(pass == 0 ? WLT_DF_NONE : WLT_DF_SIGN, WLT_AF_SPOT, pass == 0 ? 1u : 3u,
                  pass == 0 ? 0x000000FFu : 0x808080FFu);
        l = light(0, 0xFFBF7FFFu, cx(32), cy(24u * pass + 12u), 60.0f);
        l->k[0] = 0.0f;
        l->k[2] = 0.000244f;
        if (pass == 1u) {
            l->pos[0] = cx(8);
            l->k[2] = 0.0004f;
            l = light(1, 0x9FCF6FFFu, cx(56), cy(36), 50.0f);
            l->k[0] = 0.0f;
            l->k[2] = 0.0003f;
        }
        for (r = 0; r < 24u; r++) {
            for (u = 0; u < 64u; u++) {
                put_point(u, 24u * pass + r);
                put_normal(pass == 0 ? 0.0f : -1.0f, 0.0f, pass == 0 ? 1.0f : 0.2f + (float)r / 24.0f);
                next();
            }
        }
        draw();
    }
}

// spotlights (GX_AF_SPOT): a light 120 above each block's centre whose direction (as stored) is (0, 0, 1),
// so aa = L.dir is the cosine from straight down; a = (-3, 4, 0) (zero below aa 0.75), (-8, 0, 9) and
// (0, 0, 1) with the direction tilted to (0.6, 0, 0.8); no diffuse function, colour (255, 255, 255)
static void c_lit_spot(void) {
    static const float A[3][3] = {{-3.0f, 4.0f, 0.0f}, {-8.0f, 0.0f, 9.0f}, {0.0f, 0.0f, 1.0f}};
    unsigned pass, r, u;

    for (pass = 0; pass < 3u; pass++) {
        WltXfLight *l;

        fresh();
        lit_setup(WLT_DF_NONE, WLT_AF_SPOT, 1, 0x000000FFu);
        l = light(0, 0xFFFFFFFFu, cx(32), cy(16u * pass + 8u), 120.0f);
        memcpy(l->a, A[pass], sizeof l->a);
        l->dir[0] = pass == 2u ? 0.6f : 0.0f;
        l->dir[2] = pass == 2u ? 0.8f : 1.0f;
        g_xf.lights_indexed = pass == 1u ? 1u : 0u;
        for (r = 0; r < 16u; r++) {
            for (u = 0; u < 64u; u++) {
                put_point(u, 16u * pass + r);
                put_normal(0.0f, 0.0f, 1.0f);
                next();
            }
        }
        draw();
    }
}

// distance attenuation 1 / (k0 + k1 d + k2 d^2): k = (1, 0.01, 0), (0, 0.004, 0), (0.25, 0, 0.0001) with a light
// 40 above each block's centre, the clamped diffuse function and normals straight up
static void c_lit_dist(void) {
    static const float K[3][3] = {{1.0f, 0.01f, 0.0f}, {0.0f, 0.004f, 0.0f}, {0.25f, 0.0f, 0.0001f}};
    unsigned pass, r, u;

    for (pass = 0; pass < 3u; pass++) {
        WltXfLight *l;

        fresh();
        lit_setup(WLT_DF_CLAMP, WLT_AF_SPOT, 1, 0x000000FFu);
        l = light(0, 0xFFE0C0FFu, cx(32), cy(16u * pass + 8u), 40.0f);
        memcpy(l->k, K[pass], sizeof l->k);
        for (r = 0; r < 16u; r++) {
            for (u = 0; u < 64u; u++) {
                put_point(u, 16u * pass + r);
                put_normal(0.0f, 0.0f, 1.0f);
                next();
            }
        }
        draw();
    }
}

// specular lights (GX_AF_SPEC, GX.pdf 6.6 Eq. 6-11) as GXInitSpecularDir and GXInitLightShininess make them: the
// position the light's direction (0, 0.96, 0.28) times 2^20, the half-angle (0, 0.6, 0.8) as the direction,
// a = (0, 0, 1), k = (s/2, 0, 1 - s/2) for shininess 4, 16 and 64; normals over a hemisphere (some facing
// away from the light: no light)
static void c_lit_spec(void) {
    static const float SHINE[3] = {4.0f, 16.0f, 64.0f};
    unsigned pass, r, u;

    for (pass = 0; pass < 3u; pass++) {
        WltXfLight *l;

        fresh();
        lit_setup(WLT_DF_CLAMP, WLT_AF_SPEC, 1, 0x000000FFu);
        l = light(0, 0xFFFFFFFFu, 0.0f, 0.96f * 1048576.0f, 0.28f * 1048576.0f);
        l->dir[1] = 0.6f;
        l->dir[2] = 0.8f;
        l->a[0] = 0.0f;
        l->a[2] = 1.0f;
        l->k[0] = SHINE[pass] / 2.0f;
        l->k[2] = 1.0f - SHINE[pass] / 2.0f;
        for (r = 0; r < 16u; r++) {
            for (u = 0; u < 64u; u++) {
                put_point(u, 16u * pass + r);
                put_normal((float)((int)u - 32) / 24.0f, (float)((int)r - 6) / 6.0f, 1.0f);
                next();
            }
        }
        draw();
    }
}

// the alpha channels lit: ALPHA0 (COLOR0 not lit) by light 0's alpha, clamped, its material the register's 200
// and ambient 30; then ALPHA1 of two channels by light 1's, signed; read as grey
static void c_lit_alpha(void) {
    unsigned pass, r, u;

    for (pass = 0; pass < 2u; pass++) {
        fresh();
        screen_positions();
        attr(WL_GX_VA_NRM, WL_GX_IN_DIRECT, WLT_NRM_XYZ, WL_GX_TYPE_F32, 0);
        g_xf.num_chans = (uint8_t)(1u + pass);
        channel(WLT_COLOR0, false, WLT_SRC_REG, WLT_SRC_REG, 0, WLT_DF_NONE, WLT_AF_NONE);
        channel(pass == 0 ? WLT_ALPHA0 : WLT_ALPHA1, true, WLT_SRC_REG, WLT_SRC_REG, 1u << pass,
                pass == 0 ? WLT_DF_CLAMP : WLT_DF_SIGN, WLT_AF_NONE);
        if (pass == 1u) {
            channel(WLT_COLOR1, false, WLT_SRC_REG, WLT_SRC_REG, 0, WLT_DF_NONE, WLT_AF_NONE);
            channel(WLT_ALPHA0, false, WLT_SRC_REG, WLT_SRC_REG, 0, WLT_DF_NONE, WLT_AF_NONE);
        }
        rgba(g_xf.amb[pass], 0x1010101Eu);
        rgba(g_xf.mat[pass], 0xFFFFFFC8u);
        rgba(g_xf.mat[0], pass == 0 ? 0xFFFFFFC8u : 0x804020FFu);
        light(pass, 0x102030E6u, 320.5f, 224.5f, 150.0f);
        g_xf.readout = pass == 0 ? WLT_RO_CHAN0_ALPHA : WLT_RO_CHAN1_ALPHA;
        for (r = 0; r < 24u; r++) {
            for (u = 0; u < 64u; u++) {
                put_point(u, 24u * pass + r);
                put_normal((float)((int)u - 32) / 16.0f, (float)((int)r - 12) / 8.0f, 1.0f);
                next();
            }
        }
        draw();
    }
}

// the second channel and the vertex colours it reads: CLR0 and CLR1 sent, COLOR1 lit, its ambient the vertex's
// CLR1 (read: channel 1); CLR1 sent alone, read through channel 0 (man GXSetVtxDesc: "the vertex color will be
// interpreted as GX_COLOR0A0"); CLR1 sent alone, read through channel 1 (no input of its own: the model reads 0)
static void c_lit_chan1(void) {
    unsigned pass, r, u;

    for (pass = 0; pass < 3u; pass++) {
        fresh();
        screen_positions();
        attr(WL_GX_VA_NRM, WL_GX_IN_DIRECT, WLT_NRM_XYZ, WL_GX_TYPE_F32, 0);
        if (pass == 0u) {
            attr(WL_GX_VA_CLR0, WL_GX_IN_DIRECT, WLT_CLR_RGBA, WLT_RGBA8, 0);
        }
        attr(WL_GX_VA_CLR1, WL_GX_IN_DIRECT, WLT_CLR_RGBA, WLT_RGBA8, 0);
        g_xf.num_chans = pass == 1u ? 1u : 2u;
        channel(WLT_COLOR0, false, WLT_SRC_REG, WLT_SRC_VTX, 0, WLT_DF_NONE, WLT_AF_NONE);
        channel(WLT_ALPHA0, false, WLT_SRC_REG, WLT_SRC_VTX, 0, WLT_DF_NONE, WLT_AF_NONE);
        channel(WLT_COLOR1, pass == 0u, WLT_SRC_VTX, pass == 0u ? WLT_SRC_REG : WLT_SRC_VTX, 1, WLT_DF_SIGN,
                WLT_AF_NONE);
        channel(WLT_ALPHA1, false, WLT_SRC_REG, WLT_SRC_VTX, 0, WLT_DF_NONE, WLT_AF_NONE);
        rgba(g_xf.mat[1], 0xC8B4A0FFu);
        light(0, 0x806040FFu, 6.0e17f, 0.0f, 8.0e17f);
        g_xf.readout = pass == 1u ? WLT_RO_CHAN0 : WLT_RO_CHAN1;
        for (r = 0; r < 16u; r++) {
            for (u = 0; u < 64u; u++) {
                put_point(u, 16u * pass + r);
                put_normal((float)((int)u - 32) / 16.0f, 0.5f, 1.0f);
                if (pass == 0u) {
                    b32(mix(u, r) | 0xFFu);
                }
                b32(mix(r, u + 100u) | 0x0Fu);
                next();
            }
        }
        draw();
    }
}

// a light far away along (0.6, 0.8, 0) at distances 1e3 .. 1e38 (man GXInitLightPos: "roughly -1.0E+19 < x, y,
// z < 1.0E+19. Values that exceed this range may cause overflow"; the production path puts its lights at
// 1e18), signed, ambient 128, the light 127
static void c_lit_far(void) {
    static const float D[12] = {1.0e3f, 1.0e6f, 1.0e12f, 1.0e17f, 1.0e18f, 1.0e19f,
                                1.5e19f, 2.0e19f, 1.0e20f, 1.0e25f, 1.0e30f, 1.0e38f};
    unsigned k, r, u;

    for (k = 0; k < 12u; k++) {
        fresh();
        lit_setup(WLT_DF_SIGN, WLT_AF_NONE, 1, 0x808080FFu);
        light(0, 0x7F7F7FFFu, 0.6f * D[k], 0.8f * D[k], 0.0f);
        for (r = 0; r < 4u; r++) {
            for (u = 0; u < 64u; u++) {
                put_point(u, 4u * k + r);
                put_normal((float)((int)(u % 16u) - 8) / 8.0f, (float)((int)(u / 16u + 4u * r) - 8) / 8.0f, 0.5f);
                next();
            }
        }
        draw();
    }
}

// the production path's lighting through the direct layer itself (gx_direct_wii.c: each light at its direction
// times 1e18, GX_AF_NONE, the material register white; the host's model is gx_direct_host.c's lit_component),
// drawn as points: one light signed; clamped; a normal matrix that scales by 1/100 and turns; two extra lights
static void c_lit_production(void) {
    unsigned pass, r, u, n;

    for (pass = 0; pass < 4u; pass++) {
        WlGxDirectLayout layout;
        WlGxDirectLighting l;
        WlGxDirectVertex v[64];
        float pm[4][4];

        memset(&g_xf, 0, sizeof g_xf);
        g_xf.readout = WLT_RO_CHAN0;
        wlt_xf_common_state(&g_xf);
        wlt_xf_point_size(24);
        memset(&layout, 0, sizeof layout);
        layout.colors = 1;
        layout.colors_register = 1;
        layout.lit = 3;
        wl_gx_direct_layout(&layout);
        memset(&l, 0, sizeof l);
        for (n = 0; n < 3u; n++) {
            l.normal_matrix[n][n] = pass == 2u ? 0.01f : 1.0f;
        }
        if (pass == 2u) {
            l.normal_matrix[0][0] = 0.006f;
            l.normal_matrix[0][1] = -0.008f;
            l.normal_matrix[1][0] = 0.008f;
            l.normal_matrix[1][1] = 0.006f;
        }
        l.direction[0][0] = 0.6f;
        l.direction[0][1] = 0.8f;
        l.direction[1][2] = 1.0f;
        rgba(l.color[0], 0xC8A078FFu);
        rgba(l.color[1], 0x000000C8u);
        rgba(l.ambient[0], 0x28323C40u);
        l.clamped = pass == 1u || pass == 3u ? 3u : 0u;
        if (pass == 3u) {
            l.extra[0] = 3;
            l.extra_direction[0][2] = 1.0f;
            l.extra_direction[1][0] = -0.28f;
            l.extra_direction[1][1] = 0.96f;
            rgba(l.extra_color[0], 0x305070FFu);
            rgba(l.extra_color[1], 0x504020FFu);
        }
        wl_gx_direct_lighting(&l);
        wl_gx_direct_material(0, 0xFFFFFFFFu);
        memset(pm, 0, sizeof pm);
        pm[0][0] = 2.0f / 640.0f;
        pm[0][3] = -1.0f;
        pm[1][1] = -2.0f / 480.0f;
        pm[1][3] = 1.0f;
        pm[2][2] = 1.0f;
        pm[3][3] = 1.0f;
        wl_gx_direct_projection((const float (*)[4])pm, true);
        for (r = 0; r < 12u; r++) {
            memset(v, 0, sizeof v);
            for (u = 0; u < 64u; u++) {
                v[u].position[0] = cx(u);
                v[u].position[1] = cy(12u * pass + r);
                v[u].position[2] = -0.5f;
                v[u].normal[0] = (float)((int)(u % 16u) - 8) / 4.0f;
                v[u].normal[1] = (float)((int)((u / 16u + 4u * r) % 16u) - 8) / 4.0f;
                v[u].normal[2] = (float)((int)(r % 3u) - 1);
            }
            wl_gx_direct_draw(WL_GX_DIRECT_POINTS, v, 64);
        }
    }
    wlt_xf_point_size(6);
    wl_gx_invalidate_shadow();
}

// ---- E: texture coordinate generation (read by WLT_RO_TEX0 + n) -----------------------------------------

// 2x4 generators from the coordinate (a turn, a scale and a move), the position (planar) and the normal
static void c_tg_mtx2x4(void) {
    unsigned pass, r, u;

    for (pass = 0; pass < 3u; pass++) {
        float m[3][4];

        fresh();
        white();
        screen_positions();
        attr(WL_GX_VA_NRM, WL_GX_IN_DIRECT, WLT_NRM_XYZ, WL_GX_TYPE_F32, 0);
        attr(WL_GX_VA_TEX0, WL_GX_IN_DIRECT, WLT_TEX_ST, WL_GX_TYPE_F32, 0);
        g_xf.num_texgens = 1;
        texgen(0, WLT_TG_MTX2x4, pass == 0 ? WLT_TG_TEX0 : pass == 1 ? WLT_TG_POS : WLT_TG_NRM, WLT_TEXMTX0, false,
               WLT_DTTIDENTITY);
        g_xf.readout = WLT_RO_TEX0;
        if (pass == 0u) {
            rows(m, 0.45f, -0.6f, 0.0f, 0.3f, 0.6f, 0.45f, 0.0f, 0.1f, 0, 0, 0, 0);
        } else if (pass == 1u) {
            rows(m, 0.001953125f, 0.0f, 0.1f, 0.0f, 0.0f, 0.001953125f, 0.0f, 0.25f, 0, 0, 0, 0);
        } else {
            rows(m, 0.25f, 0.1f, 0.0f, 0.5f, 0.0f, 0.25f, 0.1f, 0.5f, 0, 0, 0, 0);
        }
        load(WLT_LOAD_TEX2, WLT_TEXMTX0, false, m);
        for (r = 0; r < 16u; r++) {
            for (u = 0; u < 64u; u++) {
                put_point(u, 16u * pass + r);
                put_normal((float)((int)u - 32) / 20.0f, (float)((int)r - 8) / 5.0f, 0.75f);
                bf((float)u / 64.0f + 0.001f);
                bf((float)r / 16.0f + 0.002f);
                next();
            }
        }
        draw();
    }
}

// 3x4 generators: projective from the position (s / q, q from 0.5 to 1.4) and from the coordinate
static void c_tg_mtx3x4(void) {
    unsigned pass, r, u;

    for (pass = 0; pass < 2u; pass++) {
        float m[3][4];

        fresh();
        white();
        screen_positions();
        attr(WL_GX_VA_NRM, WL_GX_IN_DIRECT, WLT_NRM_XYZ, WL_GX_TYPE_F32, 0);
        attr(WL_GX_VA_TEX0, WL_GX_IN_DIRECT, WLT_TEX_ST, WL_GX_TYPE_F32, 0);
        g_xf.num_texgens = 1;
        texgen(0, WLT_TG_MTX3x4, pass == 0 ? WLT_TG_POS : WLT_TG_TEX0, WLT_TEXMTX0, false, WLT_DTTIDENTITY);
        g_xf.readout = WLT_RO_TEX0;
        if (pass == 0u) {
            rows(m, 0.0015625f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0020833333f, 0.0f, 0.0f, 0.0009765625f, 0.00048828125f,
                 0.0f, 0.5f);
        } else {
            rows(m, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.75f, -0.5f, 0.0f, 0.5f);
        }
        load(WLT_LOAD_TEX3, WLT_TEXMTX0, false, m);
        for (r = 0; r < 24u; r++) {
            for (u = 0; u < 64u; u++) {
                put_point(u, 24u * pass + r);
                put_normal(0.0f, 0.0f, 1.0f);
                bf((float)u / 64.0f);
                bf((float)r / 24.0f + 0.5f);
                next();
            }
        }
        draw();
    }
}

// the post-transform matrix (man GXSetTexCoordGen2) with a third row (0.5, 0.5, 0, 1): a 2x4 generator does not
// use its q, a 3x4 one divides by it; a 3x4 generator normalised then posted; a 2x4 one normalised (q 1)
static void c_tg_post(void) {
    unsigned pass, r, u;

    for (pass = 0; pass < 4u; pass++) {
        float m[3][4];

        fresh();
        white();
        screen_positions();
        attr(WL_GX_VA_NRM, WL_GX_IN_DIRECT, WLT_NRM_XYZ, WL_GX_TYPE_F32, 0);
        attr(WL_GX_VA_TEX0, WL_GX_IN_DIRECT, WLT_TEX_ST, WL_GX_TYPE_F32, 0);
        g_xf.num_texgens = 1;
        texgen(0, pass == 0u || pass == 3u ? WLT_TG_MTX2x4 : WLT_TG_MTX3x4, WLT_TG_TEX0, WLT_TEXMTX0, pass >= 2u,
               WLT_DTTMTX0 + 3u * pass);
        g_xf.readout = WLT_RO_TEX0;
        rows(m, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.25f, 0.125f, 0.0f, 0.75f);
        load(pass == 0u || pass == 3u ? WLT_LOAD_TEX2 : WLT_LOAD_TEX3, WLT_TEXMTX0, false, m);
        rows(m, 0.5f, 0.0f, 0.0f, 0.25f, 0.0f, 0.5f, 0.0f, 0.25f, 0.5f, 0.5f, 0.0f, 1.0f);
        load(WLT_LOAD_TEX3, WLT_DTTMTX0 + 3u * pass, false, m);
        for (r = 0; r < 12u; r++) {
            for (u = 0; u < 64u; u++) {
                put_point(u, 12u * pass + r);
                put_normal(0.0f, 0.0f, 1.0f);
                bf((float)u / 32.0f - 1.0f);
                bf((float)r / 12.0f - 0.5f);
                next();
            }
        }
        draw();
    }
}

// the production path's sphere map through the direct layer (WlGxDirectLayout.texcoords_sphere: the direction
// d, (s, t) = normalize(d + (0, 0, 1)).xy / 2 + 1/2 by GX_TEXMTX9's and GX_DTTMTX0's matrices; the host's
// model is gxsoft's), points with directions spread over the sphere
static void c_tg_sphere(void) {
    static const int Q[6][4] = {{1, 2, 2, 3}, {2, 3, 6, 7}, {1, 4, 8, 9}, {2, 6, 9, 11}, {6, 6, 7, 11}, {2, 10, 11, 15}};
    WlGxDirectLayout layout;
    WlGxDirectVertex v[64];
    float pm[4][4];
    unsigned r, u;

    memset(&g_xf, 0, sizeof g_xf);
    g_xf.readout = WLT_RO_TEX0;
    wlt_xf_common_state(&g_xf);
    wlt_xf_point_size(24);
    memset(&layout, 0, sizeof layout);
    layout.texcoords_projected = 1;
    layout.texcoords_sphere = 1;
    wl_gx_direct_layout(&layout);
    memset(pm, 0, sizeof pm);
    pm[0][0] = 2.0f / 640.0f;
    pm[0][3] = -1.0f;
    pm[1][1] = -2.0f / 480.0f;
    pm[1][3] = 1.0f;
    pm[2][2] = 1.0f;
    pm[3][3] = 1.0f;
    wl_gx_direct_projection((const float (*)[4])pm, true);
    for (r = 0; r < 48u; r++) {
        memset(v, 0, sizeof v);
        for (u = 0; u < 64u; u++) {
            const int *q = Q[(u + r) % 6u];
            unsigned perm = (u / 6u + r) % 3u, signs = (u * 7u + r * 3u) % 8u;
            float c[3];

            c[perm] = (float)q[0] / (float)q[3];
            c[(perm + 1u) % 3u] = (float)q[1] / (float)q[3];
            c[(perm + 2u) % 3u] = (float)q[2] / (float)q[3];
            v[u].position[0] = cx(u);
            v[u].position[1] = cy(r);
            v[u].position[2] = -0.5f;
            v[u].texcoord[0][0] = (signs & 1u) ? -c[0] : c[0];
            v[u].texcoord[0][1] = (signs & 2u) ? -c[1] : c[1];
            v[u].texcoord_q[0] = (signs & 4u) ? -c[2] : c[2];
        }
        wl_gx_direct_draw(WL_GX_DIRECT_POINTS, v, 64);
    }
    wlt_xf_point_size(6);
    wl_gx_invalidate_shadow();
}

// emboss (GX_TG_BUMP0): coordinate 1 is coordinate 0 plus the unit vector to light 0 dotted with the tangent
// (s) and the binormal (t) through the normal matrix (here 1/16: Advanced Rendering 5.4.1), read as coordinate
// 1; the light near, then far
static void c_tg_emboss(void) {
    unsigned pass, r, u;

    for (pass = 0; pass < 2u; pass++) {
        float m[3][4];

        fresh();
        white();
        screen_positions();
        attr(WL_GX_VA_NRM, WL_GX_IN_DIRECT, WLT_NRM_NBT, WL_GX_TYPE_F32, 0);
        attr(WL_GX_VA_TEX0, WL_GX_IN_DIRECT, WLT_TEX_ST, WL_GX_TYPE_F32, 0);
        rows(m, 0.0625f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0625f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0625f, 0.0f);
        load(WLT_LOAD_NRM, WLT_PNMTX0, false, m);
        light(0, 0xFFFFFFFFu, pass == 0 ? 320.5f : 1.0e6f, pass == 0 ? 224.5f : 3.0e5f, pass == 0 ? 80.0f : 1.0e6f);
        g_xf.num_texgens = 2;
        texgen(0, WLT_TG_MTX2x4, WLT_TG_TEX0, WLT_IDENTITY, false, WLT_DTTIDENTITY);
        texgen(1, WLT_TG_BUMP0, WLT_TG_TEXCOORD0, WLT_IDENTITY, false, WLT_DTTIDENTITY);
        g_xf.readout = WLT_RO_TEX0 + 1u;
        for (r = 0; r < 24u; r++) {
            for (u = 0; u < 64u; u++) {
                put_point(u, 24u * pass + r);
                put_normal(0.0f, 0.0f, 1.0f);
                put_normal((float)((int)(u % 8u) - 4) / 2.0f, 1.0f, (float)((int)(r % 5u) - 2) / 2.0f);
                put_normal(1.0f, (float)((int)(u / 8u) - 4) / 2.0f, (float)((int)(r % 3u) - 1));
                bf((float)u / 64.0f + 0.25f);
                bf((float)r / 48.0f + 0.25f);
                next();
            }
        }
        draw();
    }
}

// GX_TG_SRTG: s and t the red and green of channel 0 (man GXSetTexCoordGen), the channel not lit (the vertex's
// colour: each red code), then lit (a light whose distance attenuation makes a gradient)
static void c_tg_srtg(void) {
    unsigned pass, r, u;

    for (pass = 0; pass < 2u; pass++) {
        fresh();
        screen_positions();
        attr(WL_GX_VA_NRM, WL_GX_IN_DIRECT, WLT_NRM_XYZ, WL_GX_TYPE_F32, 0);
        attr(WL_GX_VA_CLR0, WL_GX_IN_DIRECT, WLT_CLR_RGBA, WLT_RGBA8, 0);
        channel(WLT_COLOR0, pass == 1u, WLT_SRC_REG, WLT_SRC_VTX, 1, WLT_DF_CLAMP, WLT_AF_SPOT);
        rgba(g_xf.amb[0], 0x102030FFu);
        if (pass == 1u) {
            WltXfLight *l = light(0, 0xFFC080FFu, cx(32), cy(36), 30.0f);

            l->k[0] = 0.5f;
            l->k[1] = 0.01f;
        }
        g_xf.num_texgens = 1;
        texgen(0, WLT_TG_SRTG, WLT_TG_COLOR0, WLT_IDENTITY, false, WLT_DTTIDENTITY);
        g_xf.readout = WLT_RO_TEX0;
        for (r = 0; r < 24u; r++) {
            for (u = 0; u < 64u; u++) {
                uint32_t k = r * 64u + u;

                put_point(u, 24u * pass + r);
                put_normal(0.0f, 0.0f, 1.0f);
                b32(pass == 0 ? ((k & 255u) << 24 | ((k * 7u + (k >> 8)) & 255u) << 16 | 0x80FFu) : 0xFFFFFFFFu);
                next();
            }
        }
        draw();
    }
}

// generators' inputs the vertex does not send whole: a coordinate of one component (GX_TEX_S: t?), the input of
// a coordinate not sent (GX_TG_TEX1), the binormal of a vertex with a normal only, the position's z of a
// GX_POS_XY vertex; each through s = a + 0.3, t = b + 0.25 (a, b the input's first two numbers; the last pass
// t = z + 0.25)
static void c_tg_inputs(void) {
    unsigned pass, r, u;

    for (pass = 0; pass < 4u; pass++) {
        float m[3][4];

        fresh();
        white();
        // (an XY position's z is 0: the matrix moves it to -1/2, inside the clip volume)
        rows(m, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, pass == 3u ? -0.5f : 0.0f);
        load(WLT_LOAD_POS, WLT_PNMTX0, false, m);
        attr(WL_GX_VA_POS, WL_GX_IN_DIRECT, pass == 3u ? WL_GX_COUNT_POS_XY : WL_GX_COUNT_POS_XYZ, WL_GX_TYPE_F32,
             0);
        attr(WL_GX_VA_NRM, WL_GX_IN_DIRECT, WLT_NRM_XYZ, WL_GX_TYPE_F32, 0);
        attr(WL_GX_VA_TEX0, WL_GX_IN_DIRECT, pass == 0u ? WLT_TEX_S : WLT_TEX_ST, WL_GX_TYPE_F32, 0);
        g_xf.num_texgens = 1;
        texgen(0, WLT_TG_MTX2x4,
               pass == 0 ? WLT_TG_TEX0 : pass == 1 ? WLT_TG_TEX0 + 1 : pass == 2 ? WLT_TG_BINRM : WLT_TG_POS,
               WLT_TEXMTX0, false, WLT_DTTIDENTITY);
        g_xf.readout = WLT_RO_TEX0;
        if (pass == 3u) {
            rows(m, 0.001953125f, 0.0f, 0.0f, 0.3f, 0.0f, 0.0f, 1.0f, 0.25f, 0, 0, 0, 0);
        } else {
            rows(m, 1.0f, 0.0f, 0.0f, 0.3f, 0.0f, 1.0f, 0.0f, 0.25f, 0, 0, 0, 0);
        }
        load(WLT_LOAD_TEX2, WLT_TEXMTX0, false, m);
        for (r = 0; r < 12u; r++) {
            for (u = 0; u < 64u; u++) {
                bf(cx(u));
                bf(cy(12u * pass + r));
                if (pass != 3u) {
                    bf(-0.5f);
                }
                put_normal((float)u / 128.0f, (float)r / 32.0f, 0.5f);
                bf((float)u / 256.0f);
                if (pass != 0u) {
                    bf((float)r / 64.0f);
                }
                next();
            }
        }
        draw();
    }
}

// a 3x4 generator's q through 0 and beyond: q = (u - 32) / 32 (0 at column 32; s / q of both signs), q tiny
// (1e-20 .. 1e-38), q huge (1e20 .. 1e38), q negative
static void c_tg_q(void) {
    unsigned pass, r, u;

    for (pass = 0; pass < 4u; pass++) {
        float m[3][4];

        fresh();
        white();
        screen_positions();
        attr(WL_GX_VA_TEX0, WL_GX_IN_DIRECT, WLT_TEX_ST, WL_GX_TYPE_F32, 0);
        g_xf.num_texgens = 1;
        texgen(0, WLT_TG_MTX3x4, WLT_TG_TEX0, WLT_TEXMTX0, false, WLT_DTTIDENTITY);
        g_xf.readout = WLT_RO_TEX0;
        // (s = 0.25 + a / 64 .. , q = c0 a + c1 b + c2: the coordinate (a, b) chosen per pass)
        rows(m, 0.015625f, 0.0f, 0.0f, 0.25f, 0.0f, 0.015625f, 0.0f, 0.125f, pass == 0 ? 0.03125f : 0.0f,
             pass == 0 ? 0.0f : 1.0f, 0.0f, pass == 0 ? -1.0f : 0.0f);
        load(WLT_LOAD_TEX3, WLT_TEXMTX0, false, m);
        for (r = 0; r < 12u; r++) {
            for (u = 0; u < 64u; u++) {
                float b;

                put_point(u, 12u * pass + r);
                if (pass == 0u) {
                    b = (float)r;
                } else if (pass == 1u) {
                    b = ldexpf(1.0f, -66 - (int)(u % 60u));
                } else if (pass == 2u) {
                    b = ldexpf(1.0f, 66 + (int)(u % 60u));
                } else {
                    b = -1.0f - (float)u / 16.0f;
                }
                bf(pass == 0u ? (float)u : (float)r);
                bf(b);
                next();
            }
        }
        draw();
    }
}

// ---- F: NaN, infinity and huge numbers --------------------------------------------------------------

// points with a NaN, an infinity or a huge number in x, y or z (each its own colour, drawn one after another,
// read over the whole picture), beside four plain ones; the model draws none of them (IEEE: nonfinite, or
// outside the clip volume) but the one at z = -0 (depth 1) and the denormal z
static void c_nan_pos(void) {
    static const uint32_t BAD[12][3] = {
        {0x7FC00000u, 0x43480000u, 0xBF000000u}, {0x7F800000u, 0x43480000u, 0xBF000000u},
        {0xFF800000u, 0x43480000u, 0xBF000000u}, {0x43C80000u, 0x7FC00000u, 0xBF000000u},
        {0x43C80000u, 0x7F800000u, 0xBF000000u}, {0x43E10000u, 0x43960000u, 0x7FC00000u},
        {0x43FA0000u, 0x43960000u, 0x7F800000u}, {0x44098000u, 0x43960000u, 0xFF800000u},
        {0x7FC00000u, 0x7FC00000u, 0x7FC00000u}, {0x7F61B1E6u, 0x43480000u, 0xBF000000u},
        {0x44160000u, 0x43C80000u, 0x80000000u}, {0x440C0000u, 0x43C80000u, 0x80000001u},
    };
    static const float PLAIN[4][2] = {{100.5f, 100.5f}, {540.5f, 100.5f}, {100.5f, 400.5f}, {540.5f, 400.5f}};
    unsigned k;

    for (k = 0; k < 13u; k++) {
        fresh();
        screen_positions();
        attr(WL_GX_VA_CLR0, WL_GX_IN_DIRECT, WLT_CLR_RGBA, WLT_RGBA8, 0);
        if (k == 0u) {
            unsigned i;

            for (i = 0; i < 4u; i++) {
                bf(PLAIN[i][0]);
                bf(PLAIN[i][1]);
                bf(-0.5f);
                b32(0xFFFFFFFFu);
                next();
            }
        } else {
            b32(BAD[k - 1u][0]);
            b32(BAD[k - 1u][1]);
            b32(BAD[k - 1u][2]);
            b32(mix(k, 3) | 0x808080FFu);
            next();
        }
        draw();
    }
}

// matrices with infinite and NaN entries, eight 8 x 8 blocks: 0 x infinity (z 0, C infinite), 0 x NaN, an
// infinite y column times y 0, an infinite translation, a tiny z (2^-120) by a huge C (2^118), a product
// past the largest float, NaN times 1, -0 everywhere (a plain point); read by the depth
static void c_nan_mtx(void) {
    const float inf = INFINITY, nan = NAN;
    unsigned k, u, v;

    fresh();
    white();
    attr(WL_GX_VA_PNMTXIDX, WL_GX_IN_DIRECT, 0, 0, 0);
    attr(WL_GX_VA_POS, WL_GX_IN_DIRECT, WL_GX_COUNT_POS_XYZ, WL_GX_TYPE_F32, 0);
    for (k = 0; k < 8u; k++) {
        float m[3][4], ox = cx(8u * k), oy = cy(0);

        rows(m, 8.0f, 0.0f, 0.0f, ox, 0.0f, 8.0f, 0.0f, oy, 0.0f, 0.0f, 0.25f, -0.5f);
        switch (k) {
        case 0:
            m[2][2] = inf;
            break;
        case 1:
            m[2][2] = nan;
            break;
        case 2:
            rows(m, 8.0f, inf, 0.0f, ox, 0.0f, 0.0f, 8.0f, oy, 0.0f, 0.0f, 0.0f, -0.5f);
            break;
        case 3:
            m[2][3] = inf;
            break;
        case 4:
            m[2][2] = ldexpf(1.0f, 118);
            m[2][3] = -0.75f;
            break;
        case 5:
            m[2][2] = ldexpf(1.0f, 100);
            break;
        case 6:
            m[2][2] = nan;
            break;
        default:
            rows(m, 8.0f, -0.0f, -0.0f, ox, -0.0f, 8.0f, -0.0f, oy, -0.0f, -0.0f, -0.0f, -0.5f);
            break;
        }
        load(WLT_LOAD_POS, 3u * k, false, m);
    }
    for (k = 0; k < 8u; k++) {
        for (v = 0; v < 8u; v++) {
            for (u = 0; u < 8u; u++) {
                b8(3u * k);
                bf((float)u);
                bf(k == 2u ? 0.0f : (float)v);
                if (k == 0u || k == 1u) {
                    bf(0.0f);
                } else if (k == 2u) {
                    bf((float)v);
                } else if (k == 4u) {
                    bf(ldexpf(1.0f + (float)u / 8.0f, -120));
                } else if (k == 5u) {
                    bf(ldexpf(1.0f, 30));
                } else if (k == 7u) {
                    bf(-0.0f);
                } else {
                    bf(1.0f);
                }
                next();
            }
        }
    }
    draw();
}

// lighting a normal that is not a direction: NaN in one component, an infinity in one and in two, the zero
// vector, denormal components (2^-140), tiny ones (2^-70: their squares underflow), huge ones (2^70: their
// squares overflow), and -0; signed, ambient 128, the light 127 far along (0, 0.6, 0.8)
static void c_nan_nrm(void) {
    unsigned k, r, u;

    fresh();
    lit_setup(WLT_DF_SIGN, WLT_AF_NONE, 1, 0x808080FFu);
    light(0, 0x7F7F7FFFu, 0.0f, 6.0e17f, 8.0e17f);
    for (k = 0; k < 8u; k++) {
        for (r = 0; r < 6u; r++) {
            for (u = 0; u < 64u; u++) {
                float n[3] = {(float)((int)(u % 5u) - 2), (float)((int)(u / 5u % 5u) - 2), (float)(r % 3u) - 0.5f};
                unsigned c = (u + r) % 3u;

                switch (k) {
                case 0:
                    n[c] = NAN;
                    break;
                case 1:
                    n[c] = (u & 1u) ? INFINITY : -INFINITY;
                    break;
                case 2:
                    n[c] = INFINITY;
                    n[(c + 1u) % 3u] = (u & 1u) ? INFINITY : -INFINITY;
                    break;
                case 3:
                    n[0] = n[1] = n[2] = (u & 1u) ? -0.0f : 0.0f;
                    break;
                case 4:
                    n[0] = ldexpf(n[0], -140);
                    n[1] = ldexpf(n[1], -140);
                    n[2] = ldexpf(n[2], -140);
                    break;
                case 5:
                    n[0] = ldexpf(n[0], -70);
                    n[1] = ldexpf(n[1], -70);
                    n[2] = ldexpf(n[2], -70);
                    break;
                case 6:
                    n[0] = ldexpf(n[0], 70);
                    n[1] = ldexpf(n[1], 70);
                    n[2] = ldexpf(n[2], 70);
                    break;
                default:
                    n[c] = -0.0f;
                    break;
                }
                put_point(u, 6u * k + r);
                put_normal(n[0], n[1], n[2]);
                next();
            }
        }
    }
    draw();
}

// generated coordinates of NaN, infinite, huge and denormal inputs through the identity: the host model has no
// answer for a coordinate that is not finite and draws such a point magenta, so the console's colours there
// are the data
static void c_nan_tex(void) {
    static const uint32_t BITS[8] = {0x7FC00000u, 0x7F800000u, 0xFF800000u, 0x7149F2CAu,
                                     0xF149F2CAu, 0x00000001u, 0x007FFFFFu, 0x7F7FFFFFu};
    unsigned r, u;

    fresh();
    white();
    screen_positions();
    attr(WL_GX_VA_TEX0, WL_GX_IN_DIRECT, WLT_TEX_ST, WL_GX_TYPE_F32, 0);
    g_xf.num_texgens = 1;
    g_xf.readout = WLT_RO_TEX0;
    for (r = 0; r < 16u; r++) {
        for (u = 0; u < 64u; u++) {
            uint32_t bad = BITS[(u / 8u) % 8u], plain = fbits((float)u / 64.0f + (float)r / 4096.0f);

            put_point(u, r);
            b32((r & 1u) ? plain : bad);
            b32((r & 1u) ? bad : plain);
            next();
        }
    }
    draw();
}

// lights that are not finite or not apart: a position infinite, NaN, or at a point being lit (the vector to it
// zero), a distance attenuation of k = (0, 0, 0) (a division by 0), an angle attenuation a0 infinite; each
// eight rows of normals
static void c_nan_light(void) {
    unsigned k, r, u;

    for (k = 0; k < 6u; k++) {
        WltXfLight *l;

        fresh();
        lit_setup(WLT_DF_SIGN, k >= 3u ? WLT_AF_SPOT : WLT_AF_NONE, 1, 0x404040FFu);
        l = light(0, 0xC0C0C0FFu, 320.5f, 224.5f, 100.0f);
        switch (k) {
        case 0:
            l->pos[0] = INFINITY;
            break;
        case 1:
            l->pos[1] = NAN;
            break;
        case 2:
            l->pos[0] = cx(32);
            l->pos[1] = cy(8u * k + 4u);
            l->pos[2] = -0.5f;
            break;
        case 3:
            l->k[0] = 0.0f;
            break;
        case 4:
            l->a[0] = INFINITY;
            l->dir[2] = 1.0f;
            break;
        default:
            l->k[0] = 0.0f;
            l->a[0] = 0.0f;
            l->dir[2] = 1.0f;
            break;
        }
        for (r = 0; r < 8u; r++) {
            for (u = 0; u < 64u; u++) {
                put_point(u, 8u * k + r);
                put_normal((float)((int)u - 32) / 16.0f, (float)((int)r - 4) / 4.0f, 1.0f);
                next();
            }
        }
        draw();
    }
}

// a vertex of a matrix index and a position index alone, which man GXSetVtxDesc says GX cannot read
// accurately ("it is necessary to append a color index or another component after the position coordinate
// index"): the model reads it as sent. Last: a misread stream could leave the GPU stuck.
static void c_index_mtx(void) {
    unsigned i;

    fresh();
    load(WLT_LOAD_POS, WLT_PNMTX0, false, IDENT);
    white();
    attr(WL_GX_VA_PNMTXIDX, WL_GX_IN_DIRECT, 0, 0, 0);
    attr(WL_GX_VA_POS, WL_GX_IN_INDEX16, WL_GX_COUNT_POS_XYZ, WL_GX_TYPE_F32, 0);
    array(WL_GX_VA_POS, g_array[1], 12);
    wl_gpu_buffer_commit(g_array, sizeof g_array);
    for (i = 256; i < 1024u; i++) {
        b8(0);
        b16(i);
        next();
    }
    draw();
}

// ---- the table -----------------------------------------------------------------------------------------

#define GRID_CASE(name) {#name, c_##name, GX0, GY0, NX * GRID, NY * GRID, GRID}
static const Case CASES[] = {
    GRID_CASE(mtx_pos_imm),
    GRID_CASE(mtx_pos_idx),
    GRID_CASE(mtx_current),
    GRID_CASE(mtx_dot),
    GRID_CASE(nrm_mtx),
    GRID_CASE(tex_mtx),
    GRID_CASE(pos_u8),
    GRID_CASE(pos_s8),
    GRID_CASE(pos_u16),
    GRID_CASE(pos_s16),
    GRID_CASE(pos_xy),
    GRID_CASE(f32_special),
    GRID_CASE(nrm_formats),
    GRID_CASE(clr_formats),
    GRID_CASE(clr_formats_alpha),
    GRID_CASE(tex_formats),
    GRID_CASE(index),
    GRID_CASE(lit_normalize),
    GRID_CASE(tg_normalize),
    GRID_CASE(lit_diffuse),
    GRID_CASE(lit_matamb),
    GRID_CASE(lit_sum),
    GRID_CASE(lit_spot),
    GRID_CASE(lit_dist),
    GRID_CASE(lit_spec),
    GRID_CASE(lit_alpha),
    GRID_CASE(lit_chan1),
    GRID_CASE(lit_far),
    GRID_CASE(lit_production),
    GRID_CASE(tg_mtx2x4),
    GRID_CASE(tg_mtx3x4),
    GRID_CASE(tg_post),
    GRID_CASE(tg_sphere),
    GRID_CASE(tg_emboss),
    GRID_CASE(tg_srtg),
    GRID_CASE(tg_inputs),
    GRID_CASE(tg_q),
    GRID_CASE(mtx_rows),
    {"nan_pos", c_nan_pos, 0, 0, VIEW_W, FULL_H, 2},
    GRID_CASE(nan_mtx),
    GRID_CASE(nan_nrm),
    GRID_CASE(nan_tex),
    GRID_CASE(nan_light),
    GRID_CASE(index_mtx),
};
#undef GRID_CASE

enum { CASE_COUNT = sizeof CASES / sizeof CASES[0] };

unsigned wlt_gxconf_count(void) {
    return CASE_COUNT;
}

const char *wlt_gxconf_name(unsigned i) {
    return i < CASE_COUNT ? CASES[i].name : NULL;
}

unsigned wlt_xf_errors(void) {
    return g_errors;
}

// ---- the run (gxconf.h's file) ----------------------------------------------------------------------------

static void be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static bool write_words(FILE *f, const uint32_t *words, size_t n) {
    uint8_t buf[64];
    size_t i, k = 0;

    for (i = 0; i < n; i++) {
        be32(&buf[k], words[i]);
        k += 4u;
        if (k == sizeof buf || i + 1u == n) {
            if (fwrite(buf, 1, k, f) != k) {
                return false;
            }
            k = 0;
        }
    }
    return true;
}

static void say(WlGxConfLog log, void *user, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void say(WlGxConfLog log, void *user, const char *fmt, ...) {
    char line[256];
    va_list ap;

    if (log == NULL) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    log(user, line);
}

int wlt_gxconf_run(const char *path, unsigned platform, unsigned first, unsigned count, WlGxConfLog log, void *user) {
    FILE *f = NULL;
    uint32_t *samples = NULL;
    unsigned i, run = 0;

    g_variant = platform >= WLT_XF_FILE ? (platform - WLT_XF_FILE) % WLT_XF_VARIANTS : 0u;
    if (path != NULL) {
        uint32_t header[8] = {0x47584346u, WL_GXCONF_VERSION, platform, VIEW_W, FULL_H, 0, 0, 0};

        f = fopen(path, "wb");
        if (f == NULL || !write_words(f, header, 8)) {
            if (f != NULL) {
                fclose(f);
            }
            say(log, user, "GXCONF cannot write %s", path);
            return -1;
        }
    }
    samples = malloc((size_t)VIEW_W * FULL_H * 3u * sizeof *samples);
    if (samples == NULL || !wlt_xf_textures()) {
        say(log, user, "GXCONF no memory");
        if (f != NULL) {
            fclose(f);
        }
        free(samples);
        return -1;
    }
    for (i = first; i < CASE_COUNT && i - first < count; i++) {
        const Case *c = &CASES[i];
        uint32_t cw = (c->w + c->step - 1u) / c->step, ch = (c->h + c->step - 1u) / c->step, n = cw * ch;
        uint32_t covered = 0, zmin = 0xFFFFFFu, zmax = 0, hash = 2166136261u, x, y, flags = 0, runs = 0;
        unsigned errors = g_errors;
        bool synced;

        say(log, user, "GXCONF case %u %s", i, c->name);
        wl_gx_set_efb_alpha(false);
        wl_gx_begin_frame(CLEAR_RGBA);
        c->draw();
        synced = wl_gx_sync();
        for (y = 0; y < ch; y++) {
            for (x = 0; x < cw; x++) {
                int px = (int)(c->x + x * c->step), py = (int)(c->y + y * c->step);
                uint32_t rgba = wl_gx_peek_rgba(px, py), z = wl_gx_peek_z(px, py) & 0xFFFFFFu;

                if (runs != 0u && samples[3u * (runs - 1u) + 1u] == rgba && samples[3u * (runs - 1u) + 2u] == z) {
                    samples[3u * (runs - 1u)]++;
                } else {
                    samples[3u * runs] = 1;
                    samples[3u * runs + 1u] = rgba;
                    samples[3u * runs + 2u] = z;
                    runs++;
                }
                if ((rgba | 0xFFu) != (CLEAR_RGBA | 0xFFu) || z != CLEAR_Z) {
                    covered++;
                    zmin = z < zmin ? z : zmin;
                    zmax = z > zmax ? z : zmax;
                }
                hash = (hash ^ rgba) * 16777619u;
                hash = (hash ^ z) * 16777619u;
            }
        }
        wl_gx_end_frame();
        flags = synced ? 0u : WL_GXCONF_F_TIMEOUT;
        say(log, user, "GXCONF %u %s: %u of %u drawn, depth %06x..%06x, hash %08x%s%s", i, c->name,
            (unsigned)covered, (unsigned)n, (unsigned)(covered != 0u ? zmin : 0u), (unsigned)zmax, (unsigned)hash,
            synced ? "" : ", GPU TIMEOUT", g_errors != errors ? ", CASE ERROR" : "");
        if (f != NULL) {
            uint32_t head[20];
            uint8_t name[32];
            unsigned k;

            memset(head, 0, sizeof head);
            memset(name, 0, sizeof name);
            head[0] = 0x43415345u; // "CASE"
            head[1] = i;
            for (k = 0; k < 32u && c->name[k] != '\0'; k++) {
                name[k] = (uint8_t)c->name[k];
            }
            for (k = 0; k < 8u; k++) {
                head[2 + k] = (uint32_t)name[4 * k] << 24 | (uint32_t)name[4 * k + 1] << 16 |
                              (uint32_t)name[4 * k + 2] << 8 | name[4 * k + 3];
            }
            head[10] = c->x;
            head[11] = c->y;
            head[12] = c->w;
            head[13] = c->h;
            head[14] = c->step;
            head[15] = flags;
            head[16] = CLEAR_RGBA;
            head[17] = CLEAR_Z;
            head[18] = n;
            head[19] = runs;
            if (!write_words(f, head, 20) || !write_words(f, samples, 3u * (size_t)runs) || fflush(f) != 0) {
                say(log, user, "GXCONF write failed at case %u", i);
                fclose(f);
                free(samples);
                return -1;
            }
        }
        run++;
    }
    free(samples);
    if (f != NULL) {
        uint32_t tail[2] = {0x454E4420u, run}; // "END "

        if (!write_words(f, tail, 2) || fclose(f) != 0) {
            say(log, user, "GXCONF write failed at the end");
            return -1;
        }
    }
    say(log, user, "GXCONF DONE %u cases", run);
    return (int)run;
}
