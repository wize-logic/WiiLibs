// SPDX-License-Identifier: MIT
// The GX texture conformance cases (gxconf_tex.h): each a function that makes its textures (texel by texel, in GX's
// tiles), draws them through the GX layer nv2a_gx.c draws with (wl_gx_direct_*, wl_gx_tex_init_ex, wl_gx_tlut_init,
// wl_gx_copy_efb_texture) or, for what the layer cannot express, through gxconf_tex_wii.c's raw libogc path on the
// console and its stated equivalent or formula on the host; and the run that reads each case's window of the EFB (or
// the bytes a copy wrote) into gxconf.h's file. The numbers sent are single-precision products and sums only (the
// targets build this file with -ffp-contract=off), so the console and the host send the same bits.
#include "xbox/tests/gpu/gxconf_tex.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/gx_direct.h"
#include "wl/platform/platform.h"
#include "wl/platform/tev.h"
#include "xbox/gpu/nv2a_gx.h"
#if !defined(__wii__)
#include "wl/gxsoft/gxsoft.h"
#endif

enum {
    VIEW_W = 640,
    VIEW_H = 480,
    FULL_H = 448,
    X0 = 32, // where every case draws (its window's top left)
    Y0 = 32,
    GAP = 8, // between a texture's colour panel and its alpha panel
    ARENA = 1u << 20,
    BYTES_ROW = 16, // a bytes record's samples a row
    LOD_SIZE = 64,  // the level texture: 64 x 64, 7 levels
    LOD_LEVELS = 7,
};

#define CLEAR_RGBA 0x200818FFu
#define CLEAR_Z 0xFFFFFFu
#define WHITE 0xFFFFFFFFu
// the depth fit of a perspective case: near 0.1, far 1000 (as gxconf.c's)
#define FIT_A (1000.0f / (1000.0f - 0.1f))
#define FIT_B (-(1000.0f / (1000.0f - 0.1f)) * 0.1f)

typedef struct Case {
    const char *name;
    void (*draw)(void);
    uint16_t x, y, w, h;
    uint8_t step;
    uint8_t flags; // WL_GXCONF_F_RGBA6, WLT_GXTEX_F_BYTES (then x, y, w and h are the run's)
} Case;

static uint8_t *g_arena;
static size_t g_used;
static WlGxDirectVertex g_v[6];
static unsigned g_n;
// the vertices made but not sent (the raw path reads them)
static bool g_collect;
// a bytes case's result: what its copy wrote
static uint8_t *g_bytes;
static uint32_t g_nbytes;
static uint32_t g_seed;

// ---- memory, texels, tiles ----------------------------------------------------------------------------

static uint8_t *alloc(size_t n) {
    uint8_t *p;

    n = (n + 31u) & ~(size_t)31u;
    if (g_arena == NULL || g_used + n > ARENA) {
        return NULL;
    }
    p = g_arena + g_used;
    g_used += n;
    memset(p, 0, n);
    return p;
}

static uint32_t rnd(void) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return g_seed >> 8;
}

// a GX format's tile: bw x bh texels of bb bytes (GX.pdf Appendix D)
static void tile_of(unsigned f, uint32_t *bw, uint32_t *bh, uint32_t *bb) {
    *bb = 32;
    switch (f) {
    case WLT_TF_I4:
    case WLT_TF_C4:
    case WLT_TF_CMPR:
        *bw = 8;
        *bh = 8;
        break;
    case WLT_TF_I8:
    case WLT_TF_IA4:
    case WLT_TF_C8:
        *bw = 8;
        *bh = 4;
        break;
    case WLT_TF_RGBA8:
        *bw = 4;
        *bh = 4;
        *bb = 64;
        break;
    default: // IA8, RGB565, RGB5A3, C14X2
        *bw = 4;
        *bh = 4;
        break;
    }
}

static size_t level_bytes(unsigned f, uint32_t w, uint32_t h) {
    uint32_t bw, bh, bb;

    tile_of(f, &bw, &bh, &bb);
    return (size_t)((w + bw - 1u) / bw) * ((h + bh - 1u) / bh) * bb;
}

static size_t image_bytes(unsigned f, uint32_t w, uint32_t h, unsigned mips) {
    size_t n = 0;
    unsigned l;

    for (l = 0; l < (mips == 0 ? 1u : mips); l++) {
        n += level_bytes(f, w, h);
        w = w > 1u ? w >> 1 : 1u;
        h = h > 1u ? h >> 1 : 1u;
    }
    return n;
}

// texel (x, y) of an image `w` wide in format f set to its raw code (4, 8, 16 bits; RGBA8's 0xRRGGBBAA)
static void texel_put(unsigned f, uint8_t *img, uint32_t w, uint32_t x, uint32_t y, uint32_t code) {
    uint32_t bw, bh, bb, i;
    uint8_t *b;

    tile_of(f, &bw, &bh, &bb);
    b = img + ((size_t)(y / bh) * ((w + bw - 1u) / bw) + x / bw) * bb;
    i = (y % bh) * bw + x % bw;
    switch (f) {
    case WLT_TF_I4:
    case WLT_TF_C4:
        b[i / 2u] = (uint8_t)((i & 1u) ? ((b[i / 2u] & 0xF0u) | (code & 15u)) : ((b[i / 2u] & 0x0Fu) | (code << 4)));
        break;
    case WLT_TF_I8:
    case WLT_TF_IA4:
    case WLT_TF_C8:
        b[i] = (uint8_t)code;
        break;
    case WLT_TF_RGBA8:
        b[2u * i] = (uint8_t)code;
        b[2u * i + 1u] = (uint8_t)(code >> 24);
        b[32u + 2u * i] = (uint8_t)(code >> 16);
        b[32u + 2u * i + 1u] = (uint8_t)(code >> 8);
        break;
    default:
        b[2u * i] = (uint8_t)(code >> 8);
        b[2u * i + 1u] = (uint8_t)code;
        break;
    }
}

// CMPR block (bx, by) (4 x 4 texels) of an image `w` wide: its two RGB565 colours and 16 2-bit indices, row by row,
// the first texel in the top bits
static void cmpr_put(uint8_t *img, uint32_t w, uint32_t bx, uint32_t by, uint32_t c0, uint32_t c1, uint32_t indices) {
    uint8_t *b = img + ((size_t)(by / 2u) * ((w + 7u) / 8u) + bx / 2u) * 32u + ((by & 1u) * 2u + (bx & 1u)) * 8u;

    b[0] = (uint8_t)(c0 >> 8);
    b[1] = (uint8_t)c0;
    b[2] = (uint8_t)(c1 >> 8);
    b[3] = (uint8_t)c1;
    b[4] = (uint8_t)(indices >> 24);
    b[5] = (uint8_t)(indices >> 16);
    b[6] = (uint8_t)(indices >> 8);
    b[7] = (uint8_t)indices;
}

// level `l` of a mipmapped image
static uint8_t *level_at(uint8_t *img, unsigned f, uint32_t w, uint32_t h, unsigned l) {
    return l == 0u ? img : img + image_bytes(f, w, h, l);
}

static uint8_t layer_format(unsigned f) {
    return f == WLT_TF_CMPR ? (uint8_t)WL_GX_TEX_CMPR : (uint8_t)f; // (the others' numbers are GX's)
}

static bool tex_layer(WlGxTexObj *t, unsigned f, void *img, uint16_t w, uint16_t h, uint8_t mips, uint8_t wrap_s,
                      uint8_t wrap_t, uint8_t minf, uint8_t magf, float bias) {
    WlGxTexDesc d;

    memset(&d, 0, sizeof d);
    d.image = img;
    d.width = w;
    d.height = h;
    d.format = layer_format(f);
    d.mips = mips;
    d.tlut = 0;
    d.sampler.wrap_s = wrap_s;
    d.sampler.wrap_t = wrap_t;
    d.sampler.min_filter = minf;
    d.sampler.mag_filter = magf;
    d.sampler.pinned = true;
    d.sampler.lod_bias = bias;
    wl_gpu_buffer_commit(img, (image_bytes(f, w, h, mips) + 31u) & ~(size_t)31u);
    return wl_gx_tex_init_ex(t, &d) == WL_OK;
}

// a TLUT of `count` raw 16-bit entries (big-endian, committed)
static uint8_t *tlut_bytes(const uint16_t *codes, uint32_t count) {
    uint8_t *p = alloc((size_t)count * 2u);
    uint32_t i;

    if (p == NULL) {
        return NULL;
    }
    for (i = 0; i < count; i++) {
        p[2u * i] = (uint8_t)(codes[i] >> 8);
        p[2u * i + 1u] = (uint8_t)codes[i];
    }
    wl_gpu_buffer_commit(p, ((size_t)count * 2u + 31u) & ~(size_t)31u);
    return p;
}

#if defined(__wii__)
static void raw_tex(WltGxTexRaw *r, unsigned f, const void *img, uint16_t w, uint16_t h, uint8_t mips, uint8_t wrap,
                    uint8_t minf, uint8_t magf) {
    memset(r, 0, sizeof *r);
    r->image = img;
    r->width = w;
    r->height = h;
    r->format = (uint8_t)f;
    r->mips = mips;
    r->wrap_s = r->wrap_t = wrap;
    r->min_filter = minf;
    r->mag_filter = magf;
    r->max_lod = (float)(mips - 1u);
}
#endif

// ---- the layer's state and vertices -----------------------------------------------------------------------

static void layout(unsigned colors, unsigned texcoords) {
    WlGxDirectLayout l;

    memset(&l, 0, sizeof l);
    l.colors = (uint8_t)colors;
    l.texcoords = (uint8_t)texcoords;
    wl_gx_direct_layout(&l);
}

static void ortho_matrix(float m[4][4]) {
    wl_nv2a_gx_projection_matrix(false, false, 0.0f, 0.0f, 0.0f, (float)VIEW_W, (float)VIEW_H, m);
}

// nv2a_gx's state for a draw over the 640 x 480 picture (no blending, depth written, test always, no culling), the
// orthographic projection
static void state(void) {
    float m[4][4];

    wl_gx_direct_begin();
    wl_gx_direct_viewport(0.0f, 0.0f, (float)VIEW_W, (float)VIEW_H);
    wl_gx_direct_scissor(0, 0, VIEW_W, VIEW_H);
    wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    wl_gx_direct_zmode(true, WL_GX_ALWAYS, true);
    wl_gx_direct_zcompare_early(true);
    wl_gx_direct_alpha_compare(WL_GX_ALWAYS, 0);
    wl_gx_direct_color_update(true, true);
    wl_gx_direct_cull(WL_GX_CULL_NONE);
    ortho_matrix(m);
    wl_gx_direct_projection((const float (*)[4])m, true);
    g_n = 0;
}

static void perspective(void) {
    float m[4][4];

    wl_nv2a_gx_projection_matrix(true, false, FIT_A, FIT_B, 0.0f, (float)VIEW_W, (float)VIEW_H, m);
    wl_gx_direct_projection((const float (*)[4])m, false);
}

// one TEV stage: the texel's colour (alpha: its alpha in all three channels), its alpha
static void tev_panel(bool alpha) {
    WlTevProgram p;
    WlTevStage *s;

    wl_tev_program_init(&p);
    s = wl_tev_add_stage(&p);
    wl_tev_stage_order(s, 0, 0, WL_TEV_NONE);
    wl_tev_stage_color(s, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, alpha ? WL_TEV_CC_TEXA : WL_TEV_CC_TEXC,
                       WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
    wl_tev_stage_alpha(s, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_TEXA, WL_TEV_ADD, WL_TEV_BIAS_ZERO,
                       WL_TEV_SCALE_1, true, WL_TEV_PREV);
    wl_tev_apply_unchecked(&p);
}

static void use_tex(const WlGxTexObj *t, const WlGxTlut *tl, bool alpha) {
    layout(0, 1);
    wl_gx_direct_texture(0, t, NULL, tl);
    tev_panel(alpha);
}

static void use_colour(void) {
    WlTevProgram p;

    layout(1, 0);
    wl_tev_recipe(&p, WL_GX_RECIPE_VERTEX_COLOR);
    wl_tev_apply_unchecked(&p);
}

static WlGxDirectVertex *put(float x, float y, float z, uint32_t rgba) {
    WlGxDirectVertex *v = &g_v[g_n < 6u ? g_n++ : 5u];

    memset(v, 0, sizeof *v);
    v->position[0] = x;
    v->position[1] = y;
    v->position[2] = z;
    v->color[0][0] = (uint8_t)(rgba >> 24);
    v->color[0][1] = (uint8_t)(rgba >> 16);
    v->color[0][2] = (uint8_t)(rgba >> 8);
    v->color[0][3] = (uint8_t)rgba;
    return v;
}

// a screen-space vertex at pixel (px, py), depth 0.5 (gxconf.c's (px, py, d - 1)), coordinate (s, t)
static void tv(float px, float py, float s, float t) {
    WlGxDirectVertex *v = put(px, py, -0.5f, WHITE);

    v->texcoord[0][0] = s;
    v->texcoord[0][1] = t;
}

static void flush(void) {
    if (g_collect) {
        return; // (the vertices kept for the raw path)
    }
    wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, g_v, g_n);
    g_n = 0;
}

// the screen rectangle (x0, y0)-(x1, y1), coordinates s0..s1, t0..t1 (normalised) across it
static void quad_st(float x0, float y0, float x1, float y1, float s0, float t0, float s1, float t1) {
    tv(x0, y0, s0, t0);
    tv(x1, y0, s1, t0);
    tv(x1, y1, s1, t1);
    tv(x0, y0, s0, t0);
    tv(x1, y1, s1, t1);
    tv(x0, y1, s0, t1);
    flush();
}

// the rectangle at depth d (0..1) in one colour
static void quad_colour(float x0, float y0, float x1, float y1, float d, uint32_t rgba) {
    put(x0, y0, d - 1.0f, rgba);
    put(x1, y0, d - 1.0f, rgba);
    put(x1, y1, d - 1.0f, rgba);
    put(x0, y0, d - 1.0f, rgba);
    put(x1, y1, d - 1.0f, rgba);
    put(x0, y1, d - 1.0f, rgba);
    flush();
}

// a texture's colour panel and, GAP to its right, its alpha panel, `scale` pixels a texel
static void panels_scaled(const WlGxTexObj *t, const WlGxTlut *tl, uint32_t w, uint32_t h, uint32_t scale) {
    float x0 = (float)X0, y0 = (float)Y0, x1 = x0 + (float)(w * scale), y1 = y0 + (float)(h * scale);

    state();
    use_tex(t, tl, false);
    quad_st(x0, y0, x1, y1, 0.0f, 0.0f, 1.0f, 1.0f);
    use_tex(t, tl, true);
    quad_st(x1 + GAP, y0, x1 + GAP + (float)(w * scale), y1, 0.0f, 0.0f, 1.0f, 1.0f);
}

static void panels(const WlGxTexObj *t, const WlGxTlut *tl, uint32_t w, uint32_t h) {
    panels_scaled(t, tl, w, h, 1);
}

#if defined(__wii__)
// the raw path's quads: each (x0, y0, x1, y1, s0, t0, s1, t1) with coordinate 1 = 0..1 across it
static void raw_quads(const WltGxTexRaw *t, const WltGxIndRaw *ind, bool alpha, const float (*q)[8], unsigned n,
                      const float (*c1)[4]) {
    float v[6][6], m[4][4];
    unsigned i;

    ortho_matrix(m);
    for (i = 0; i < n; i++) {
        const float *r = q[i];
        float u0 = c1 != NULL ? c1[i][0] : 0.0f, v0 = c1 != NULL ? c1[i][1] : 0.0f;
        float u1 = c1 != NULL ? c1[i][2] : 1.0f, v1 = c1 != NULL ? c1[i][3] : 1.0f;
        float corner[6][6] = {{r[0], r[1], r[4], r[5], u0, v0}, {r[2], r[1], r[6], r[5], u1, v0},
                              {r[2], r[3], r[6], r[7], u1, v1}, {r[0], r[1], r[4], r[5], u0, v0},
                              {r[2], r[3], r[6], r[7], u1, v1}, {r[0], r[3], r[4], r[7], u0, v1}};

        memcpy(v, corner, sizeof v);
        wlt_gxtex_raw_draw(t, ind, alpha, (const float (*)[4])m, (const float (*)[6])v, 6);
    }
}

static void raw_panels(const WltGxTexRaw *t, uint32_t w, uint32_t h) {
    float x0 = (float)X0, y0 = (float)Y0, x1 = x0 + (float)w, y1 = y0 + (float)h;
    float a[1][8] = {{x0, y0, x1, y1, 0.0f, 0.0f, 1.0f, 1.0f}};
    float b[1][8] = {{x1 + GAP, y0, x1 + GAP + (float)w, y1, 0.0f, 0.0f, 1.0f, 1.0f}};

    raw_quads(t, NULL, false, (const float (*)[8])a, 1, NULL);
    raw_quads(t, NULL, true, (const float (*)[8])b, 1, NULL);
}
#endif

// ---- the formats: each texel at one pixel, its colour and its alpha ---------------------------------------

typedef uint32_t (*TexelFn)(uint32_t x, uint32_t y);

static uint8_t *image_of(unsigned f, uint32_t w, uint32_t h, TexelFn fn) {
    uint8_t *img = alloc(image_bytes(f, w, h, 1));
    uint32_t x, y;

    if (img != NULL) {
        for (y = 0; y < h; y++) {
            for (x = 0; x < w; x++) {
                texel_put(f, img, w, x, y, fn(x, y));
            }
        }
    }
    return img;
}

static void format_case(unsigned f, uint32_t w, uint32_t h, TexelFn fn) {
    WlGxTexObj t;
    uint8_t *img = image_of(f, w, h, fn);

    if (img != NULL && tex_layer(&t, f, img, (uint16_t)w, (uint16_t)h, 1, WL_GX_WRAP_CLAMP, WL_GX_WRAP_CLAMP,
                                 WL_GX_FILTER_NEAREST, WL_GX_FILTER_NEAREST, 0.0f)) {
        panels(&t, NULL, w, h);
    }
}

static uint32_t tx_i4(uint32_t x, uint32_t y) {
    return (x + 3u * y) & 15u;
}
static uint32_t tx_byte(uint32_t x, uint32_t y) {
    return y * 16u + x;
}
static uint32_t tx_ia8(uint32_t x, uint32_t y) {
    return (y * 16u + x) << 8 | (x * 16u + y);
}
static uint32_t tx_rgb565(uint32_t x, uint32_t y) {
    return x << 11 | ((2u * y + (x & 1u)) & 63u) << 5 | ((x + y) & 31u);
}
static uint32_t tx_rgb5a3(uint32_t x, uint32_t y) {
    if (y < 16u) {
        return 0x8000u | x << 10 | ((2u * y + (x & 1u)) & 31u) << 5 | ((x + y) & 31u);
    }
    return (x & 7u) << 12 | ((x >> 1) & 15u) << 8 | (y & 15u) << 4 | ((x + y) & 15u);
}
static uint32_t tx_rgba8(uint32_t x, uint32_t y) {
    uint32_t r = y * 16u + x;

    return r << 24 | (x * 16u + y) << 16 | (255u - r) << 8 | ((r * 37u + 11u) & 255u);
}
static uint32_t tx_random(uint32_t x, uint32_t y) {
    (void)x;
    (void)y;
    return rnd() << 8 | (rnd() & 0xFFu);
}

static void c_fmt_i4(void) {
    format_case(WLT_TF_I4, 16, 16, tx_i4);
}
static void c_fmt_i8(void) {
    format_case(WLT_TF_I8, 16, 16, tx_byte);
}
static void c_fmt_ia4(void) {
    format_case(WLT_TF_IA4, 16, 16, tx_byte);
}
static void c_fmt_ia8(void) {
    format_case(WLT_TF_IA8, 16, 16, tx_ia8);
}
static void c_fmt_rgb565(void) {
    format_case(WLT_TF_RGB565, 32, 32, tx_rgb565);
}
static void c_fmt_rgb5a3(void) {
    format_case(WLT_TF_RGB5A3, 32, 32, tx_rgb5a3);
}
static void c_fmt_rgba8(void) {
    format_case(WLT_TF_RGBA8, 16, 16, tx_rgba8);
}
// sizes that are not a whole number of tiles: the padding read past
static void c_fmt_npot_rgba8(void) {
    format_case(WLT_TF_RGBA8, 12, 6, tx_random);
}
static void c_fmt_npot_i4(void) {
    format_case(WLT_TF_I4, 20, 10, tx_random);
}

// CMPR, 32 x 16 texels: 32 blocks, the first in the four-colour mode at the extremes, then equal colours (the
// three-colour mode: c0 <= c1), then random pairs (both modes); every block's rows each hold the four indices
// (rotated by the row). The two interpolated colours' weights (5/8 : 3/8 in wl/codec, S3TC's 2/3 : 1/3) and index 3
// of the three-colour mode (transparent; its colour) are what it shows.
static void cmpr_image(uint8_t *img, uint32_t w, uint32_t h) {
    static const uint16_t first[8][2] = {{0xFFFF, 0x0000}, {0x0000, 0xFFFF}, {0xF800, 0x001F}, {0x001F, 0xF800},
                                         {0x07E0, 0x07E0}, {0x8410, 0x8410}, {0xFFFF, 0xFFFF}, {0x0821, 0x1082}};
    uint32_t bx, by, k = 0;

    for (by = 0; by < h / 4u; by++) {
        for (bx = 0; bx < w / 4u; bx++, k++) {
            uint32_t c0 = k < 8u ? first[k][0] : (rnd() & 0xFFFFu), c1 = k < 8u ? first[k][1] : (rnd() & 0xFFFFu);
            uint32_t idx = 0, r, i;

            for (r = 0; r < 4u; r++) {
                for (i = 0; i < 4u; i++) {
                    idx |= ((i + r + k) & 3u) << (30u - 2u * (4u * r + i));
                }
            }
            cmpr_put(img, w, bx, by, c0, c1, idx);
        }
    }
}

static void cmpr_case(uint32_t w, uint32_t h, uint8_t filter, uint32_t scale) {
    WlGxTexObj t;
    uint8_t *img = alloc(image_bytes(WLT_TF_CMPR, w, h, 1));

    if (img == NULL) {
        return;
    }
    cmpr_image(img, w, h);
    if (tex_layer(&t, WLT_TF_CMPR, img, (uint16_t)w, (uint16_t)h, 1, WL_GX_WRAP_CLAMP, WL_GX_WRAP_CLAMP, filter,
                  filter, 0.0f)) {
        panels_scaled(&t, NULL, w, h, scale);
    }
}

static void c_fmt_cmpr(void) {
    cmpr_case(32, 16, WL_GX_FILTER_NEAREST, 1);
}
static void c_fmt_npot_cmpr(void) {
    cmpr_case(12, 12, WL_GX_FILTER_NEAREST, 1);
}
// bilinear over CMPR at 4 pixels a texel: a transparent texel's colour blended into its neighbours (the CMPR
// guide's "Phenomenon": what colour index 3 of the three-colour mode has)
static void c_lin_cmpr(void) {
    cmpr_case(32, 16, WL_GX_FILTER_LINEAR, 4);
}

// a colour-indexed texture (C4: index (x + 3 y) & 15, C8: y * 16 + x) through a TLUT of random entries in `tf`
// (RGB5A3's: both kinds, alternately)
static void ci_case_scaled(unsigned f, WlGxTlutFormat tf, uint8_t filter, uint32_t scale) {
    uint16_t codes[256];
    uint32_t count = f == WLT_TF_C4 ? 16u : 256u, i;
    WlGxTexObj t;
    WlGxTlut tl;
    uint8_t *img = image_of(f, 16, 16, f == WLT_TF_C4 ? tx_i4 : tx_byte), *entries;

    for (i = 0; i < count; i++) {
        codes[i] = (uint16_t)rnd();
        if (tf == WL_GX_TLUT_RGB5A3) {
            codes[i] = (uint16_t)((i & 1u) ? (codes[i] | 0x8000u) : (codes[i] & 0x7FFFu));
        }
    }
    entries = tlut_bytes(codes, count);
    if (img == NULL || entries == NULL || wl_gx_tlut_init(&tl, entries, tf, (uint16_t)count) != WL_OK ||
        !tex_layer(&t, f, img, 16, 16, 1, WL_GX_WRAP_CLAMP, WL_GX_WRAP_CLAMP, filter, filter, 0.0f)) {
        return;
    }
    panels_scaled(&t, &tl, 16, 16, scale);
}

static void ci_case(unsigned f, WlGxTlutFormat tf) {
    ci_case_scaled(f, tf, WL_GX_FILTER_NEAREST, 1);
}
// bilinear over C8 (RGB5A3 entries) at 4 pixels a texel: the palette's colours blended after the lookup
static void c_lin_c8(void) {
    ci_case_scaled(WLT_TF_C8, WL_GX_TLUT_RGB5A3, WL_GX_FILTER_LINEAR, 4);
}

static void c_fmt_c4_ia8(void) {
    ci_case(WLT_TF_C4, WL_GX_TLUT_IA8);
}
static void c_fmt_c4_rgb565(void) {
    ci_case(WLT_TF_C4, WL_GX_TLUT_RGB565);
}
static void c_fmt_c4_rgb5a3(void) {
    ci_case(WLT_TF_C4, WL_GX_TLUT_RGB5A3);
}
static void c_fmt_c8_ia8(void) {
    ci_case(WLT_TF_C8, WL_GX_TLUT_IA8);
}
static void c_fmt_c8_rgb565(void) {
    ci_case(WLT_TF_C8, WL_GX_TLUT_RGB565);
}
static void c_fmt_c8_rgb5a3(void) {
    ci_case(WLT_TF_C8, WL_GX_TLUT_RGB5A3);
}

// C14X2 (raw on the console): index y * 16 + x with the two unused top bits set as x & 3 (GX.pdf Table 8-1: 14 bits
// of index); the host draws the same indices as C8 through the same TLUT, which is what the console must show if it
// ignores the top bits
static void c_fmt_c14x2(void) {
    uint16_t codes[256];
    uint32_t i, x, y;
    uint8_t *img, *entries;

    for (i = 0; i < 256u; i++) {
        codes[i] = (uint16_t)((i & 1u) ? (rnd() | 0x8000u) : (rnd() & 0x7FFFu));
    }
    entries = tlut_bytes(codes, 256);
#if defined(__wii__)
    img = alloc(image_bytes(WLT_TF_C14X2, 16, 16, 1));
    if (img == NULL || entries == NULL) {
        return;
    }
    for (y = 0; y < 16u; y++) {
        for (x = 0; x < 16u; x++) {
            texel_put(WLT_TF_C14X2, img, 16, x, y, (y * 16u + x) | (x & 3u) << 14);
        }
    }
    wl_gpu_buffer_commit(img, image_bytes(WLT_TF_C14X2, 16, 16, 1));
    {
        WltGxTexRaw r;

        raw_tex(&r, WLT_TF_C14X2, img, 16, 16, 1, WL_GX_WRAP_CLAMP, 0, 0);
        r.tlut = entries;
        r.tlut_format = 2; // GX_TL_RGB5A3
        r.tlut_count = 256;
        raw_panels(&r, 16, 16);
    }
#else
    {
        WlGxTexObj t;
        WlGxTlut tl;

        (void)x;
        (void)y;
        img = image_of(WLT_TF_C8, 16, 16, tx_byte);
        if (img != NULL && entries != NULL && wl_gx_tlut_init(&tl, entries, WL_GX_TLUT_RGB5A3, 256) == WL_OK &&
            tex_layer(&t, WLT_TF_C8, img, 16, 16, 1, WL_GX_WRAP_CLAMP, WL_GX_WRAP_CLAMP, WL_GX_FILTER_NEAREST,
                      WL_GX_FILTER_NEAREST, 0.0f)) {
            panels(&t, &tl, 16, 16);
        }
    }
#endif
}

// ---- filters and wrap modes -------------------------------------------------------------------------------

// a 4 x 4 RGBA8 texture: red 0/255 by column, green 0/255 by row, blue 85 x, alpha 255
static uint32_t tx_bars(uint32_t x, uint32_t y) {
    return ((x & 1u) ? 0xFFu : 0u) << 24 | ((y & 1u) ? 0xFFu : 0u) << 16 | (85u * x) << 8 | 0xFFu;
}

static bool bars(WlGxTexObj *t, uint8_t filter) {
    uint8_t *img = image_of(WLT_TF_RGBA8, 4, 4, tx_bars);

    return img != NULL && tex_layer(t, WLT_TF_RGBA8, img, 4, 4, 1, WL_GX_WRAP_CLAMP, WL_GX_WRAP_CLAMP, filter,
                                    filter, 0.0f);
}

// the bilinear filter's weights: 128 pixels a texel across s (every 7-bit fraction at one pixel), t at a row's
// middle; the sample point (gxsoft: 7/12 of a pixel) sets where the fractions fall
static void c_lin_frac_s(void) {
    WlGxTexObj t;

    if (bars(&t, WL_GX_FILTER_LINEAR)) {
        state();
        use_tex(&t, NULL, false);
        quad_st((float)X0, (float)Y0, (float)X0 + 512.0f, (float)Y0 + 4.0f, 0.0f, 1.5f / 4.0f, 1.0f, 1.5f / 4.0f);
    }
}
static void c_lin_frac_t(void) {
    WlGxTexObj t;

    if (bars(&t, WL_GX_FILTER_LINEAR)) {
        state();
        use_tex(&t, NULL, false);
        quad_st((float)X0, (float)Y0, (float)X0 + 4.0f, (float)Y0 + 256.0f, 1.5f / 4.0f, 0.0f, 1.5f / 4.0f, 0.5f);
    }
}
// both at once, 16 pixels a texel
static void c_lin_2d(void) {
    WlGxTexObj t;

    if (bars(&t, WL_GX_FILTER_LINEAR)) {
        state();
        use_tex(&t, NULL, false);
        quad_st((float)X0, (float)Y0, (float)X0 + 64.0f, (float)Y0 + 64.0f, 0.0f, 0.0f, 1.0f, 1.0f);
    }
}

static uint32_t tx_tile(uint32_t x, uint32_t y) {
    return (x * 32u) << 24 | (y * 32u) << 16 | (((x ^ y) * 32u) & 255u) << 8 | 0xFFu;
}

// an 8 x 8 texture over 128 x 128 pixels, s and t from -1.25 to 2.75 (4 pixels a texel), one wrap mode and filter
static void wrap_case(uint8_t wrap, uint8_t filter) {
    WlGxTexObj t;
    uint8_t *img = image_of(WLT_TF_RGBA8, 8, 8, tx_tile);

    if (img != NULL && tex_layer(&t, WLT_TF_RGBA8, img, 8, 8, 1, wrap, wrap, filter, filter, 0.0f)) {
        state();
        use_tex(&t, NULL, false);
        quad_st((float)X0, (float)Y0, (float)X0 + 128.0f, (float)Y0 + 128.0f, -1.25f, -1.25f, 2.75f, 2.75f);
    }
}
static void c_wrap_clamp_near(void) {
    wrap_case(WL_GX_WRAP_CLAMP, WL_GX_FILTER_NEAREST);
}
static void c_wrap_repeat_near(void) {
    wrap_case(WL_GX_WRAP_REPEAT, WL_GX_FILTER_NEAREST);
}
static void c_wrap_mirror_near(void) {
    wrap_case(WL_GX_WRAP_MIRROR, WL_GX_FILTER_NEAREST);
}
static void c_wrap_clamp_lin(void) {
    wrap_case(WL_GX_WRAP_CLAMP, WL_GX_FILTER_LINEAR);
}
static void c_wrap_repeat_lin(void) {
    wrap_case(WL_GX_WRAP_REPEAT, WL_GX_FILTER_LINEAR);
}
static void c_wrap_mirror_lin(void) {
    wrap_case(WL_GX_WRAP_MIRROR, WL_GX_FILTER_LINEAR);
}

// a 6 x 6 texture (not a power of two: clamped), bilinear, s and t from -0.25 to 1.25 over 96 pixels
static void c_lin_npot(void) {
    WlGxTexObj t;
    uint8_t *img = image_of(WLT_TF_RGBA8, 6, 6, tx_tile);

    if (img != NULL && tex_layer(&t, WLT_TF_RGBA8, img, 6, 6, 1, WL_GX_WRAP_CLAMP, WL_GX_WRAP_CLAMP,
                                 WL_GX_FILTER_LINEAR, WL_GX_FILTER_LINEAR, 0.0f)) {
        state();
        use_tex(&t, NULL, false);
        quad_st((float)X0, (float)Y0, (float)X0 + 96.0f, (float)Y0 + 96.0f, -0.25f, -0.25f, 1.25f, 1.25f);
    }
}

// ---- coordinates far from 0 ------------------------------------------------------------------------------

// the 8 x 8 texture repeated, bilinear, 8 pixels a texel over 64 x 64 pixels, s and t from N texels (an image that
// is the same at every N, but for the precision the coordinates are kept with: S17.7 texels at the lookup, GPG 10.2)
static void coord_case(float texels) {
    WlGxTexObj t;
    uint8_t *img = image_of(WLT_TF_RGBA8, 8, 8, tx_tile);
    float o = texels / 8.0f;

    if (img != NULL && tex_layer(&t, WLT_TF_RGBA8, img, 8, 8, 1, WL_GX_WRAP_REPEAT, WL_GX_WRAP_REPEAT,
                                 WL_GX_FILTER_LINEAR, WL_GX_FILTER_LINEAR, 0.0f)) {
        state();
        use_tex(&t, NULL, false);
        quad_st((float)X0, (float)Y0, (float)X0 + 64.0f, (float)Y0 + 64.0f, o, o, o + 1.0f, o + 1.0f);
    }
}
static void c_coord_0(void) {
    coord_case(0.0f);
}
static void c_coord_1k(void) {
    coord_case(1024.0f);
}
static void c_coord_8k(void) {
    coord_case(8192.0f);
}
static void c_coord_32k(void) {
    coord_case(32768.0f);
}
static void c_coord_60k(void) {
    coord_case(61440.0f);
}
static void c_coord_neg32k(void) {
    coord_case(-32768.0f);
}
// the same over a perspective quad (w 1 to 4 across it) at 32K texels: the coordinates divided by w per pixel
static void c_coord_persp_32k(void) {
    WlGxTexObj t;
    uint8_t *img = image_of(WLT_TF_RGBA8, 8, 8, tx_tile);
    float o = 32768.0f / 8.0f, x0 = (float)X0, y0 = (float)Y0, x1 = x0 + 128.0f, y1 = y0 + 64.0f;
    WlGxDirectVertex *v;
    unsigned i;
    const float corner[6][4] = {{x0, y0, 1.0f, 0.0f}, {x1, y0, 4.0f, 1.0f}, {x1, y1, 4.0f, 1.0f},
                                {x0, y0, 1.0f, 0.0f}, {x1, y1, 4.0f, 1.0f}, {x0, y1, 1.0f, 0.0f}};

    if (img == NULL || !tex_layer(&t, WLT_TF_RGBA8, img, 8, 8, 1, WL_GX_WRAP_REPEAT, WL_GX_WRAP_REPEAT,
                                  WL_GX_FILTER_LINEAR, WL_GX_FILTER_LINEAR, 0.0f)) {
        return;
    }
    state();
    perspective();
    use_tex(&t, NULL, false);
    for (i = 0; i < 6u; i++) {
        float w = corner[i][2];

        v = put(corner[i][0] * w, corner[i][1] * w, -w, WHITE);
        v->texcoord[0][0] = o + 2.0f * corner[i][3];
        v->texcoord[0][1] = o + ((corner[i][1] == y0) ? 0.0f : 1.0f);
    }
    flush();
}

// ---- the level of detail ---------------------------------------------------------------------------------

// the level texture: 64 x 64 RGBA8, 7 levels, level L flat (36 L, 255 - 36 L, 255 for an odd L, 255): a pixel's red
// says the level of detail it was drawn at (36 L + 2.25 f with GX's four fractional bits f, blended between levels)
static uint32_t level_rgba(unsigned l) {
    return (36u * l) << 24 | (255u - 36u * l) << 16 | ((l & 1u) ? 0xFFu : 0u) << 8 | 0xFFu;
}

static uint8_t *level_image(unsigned first, unsigned levels) {
    uint32_t w = LOD_SIZE >> first, l, x, y;
    uint8_t *img = alloc(image_bytes(WLT_TF_RGBA8, w, w, levels));

    if (img == NULL) {
        return NULL;
    }
    for (l = 0; l < levels; l++) {
        uint32_t lw = w >> l ? w >> l : 1u;
        uint8_t *at = level_at(img, WLT_TF_RGBA8, w, w, l);

        for (y = 0; y < lw; y++) {
            for (x = 0; x < lw; x++) {
                texel_put(WLT_TF_RGBA8, at, lw, x, y, level_rgba(first + l));
            }
        }
    }
    return img;
}

// one band of a sweep: the screen rectangle (x0, y0)-(x0 + 32, y0 + 4), its coordinates in level-0 texels
// s = a dx + b dy, t = c dx + e dy from its top left (an affine map: the same derivatives at every pixel)
static void band(float y0, float a, float b, float c, float e) {
    float x0 = (float)X0, x1 = x0 + 32.0f, y1 = y0 + 4.0f, n = 1.0f / (float)LOD_SIZE;
    float s10 = a * 32.0f * n, t10 = c * 32.0f * n, s01 = b * 4.0f * n, t01 = e * 4.0f * n;

    tv(x0, y0, 0.0f, 0.0f);
    tv(x1, y0, s10, t10);
    tv(x1, y1, s10 + s01, t10 + t01);
    tv(x0, y0, 0.0f, 0.0f);
    tv(x1, y1, s10 + s01, t10 + t01);
    tv(x0, y1, s01, t01);
    flush();
}

// a sweep's kinds: isotropic (s = k dx, t = k dy), along s alone (s = k dx, t = dy), rotated 30 degrees (isotropic)
enum { SW_ISO, SW_S, SW_ROT };

// band i's log2 k: from -0.5 in sixteenths, halfway between GX's steps (so floor and round of the level of detail's
// four fractional bits differ, and no band sits on a step)
static float sweep_lambda(unsigned i) {
    return -0.5f + ((float)i + 0.5f) / 16.0f;
}

static void sweep_band(unsigned kind, unsigned i, float lambda) {
    float k = exp2f(lambda), y0 = (float)Y0 + 4.0f * (float)i;
    const float cs = 0.8660254f, sn = 0.5f;

    if (kind == SW_S) {
        band(y0, k, 0.0f, 0.0f, 1.0f);
    } else if (kind == SW_ROT) {
        band(y0, k * cs, -k * sn, k * sn, k * cs);
    } else {
        band(y0, k, 0.0f, 0.0f, k);
    }
}

static void sweep(unsigned kind, uint8_t minf, unsigned bands, float step) {
    WlGxTexObj t;
    uint8_t *img = level_image(0, LOD_LEVELS);
    unsigned i;

    if (img == NULL || !tex_layer(&t, WLT_TF_RGBA8, img, LOD_SIZE, LOD_SIZE, LOD_LEVELS, WL_GX_WRAP_REPEAT,
                                  WL_GX_WRAP_REPEAT, minf, WL_GX_FILTER_LINEAR, 0.0f)) {
        return;
    }
    state();
    use_tex(&t, NULL, false);
    for (i = 0; i < bands; i++) {
        sweep_band(kind, i, step == 0.0f ? sweep_lambda(i) : ((float)i + 0.5f) * step);
    }
}

// 48 bands, log2 k from -0.5 to 2.5: the level of detail's log2, its quantisation, and its form (GX.pdf 8.3.5,
// Figure 8-5: the Wii backend loads every texture with do_edge_lod false, the diagonal form; gxsoft computes the
// larger of the two edges' lengths)
static void c_lod_iso(void) {
    sweep(SW_ISO, WL_GX_FILTER_LINEAR_MIP_LINEAR, 48, 0.0f);
}
static void c_lod_aniso(void) {
    sweep(SW_S, WL_GX_FILTER_LINEAR_MIP_LINEAR, 48, 0.0f);
}
static void c_lod_rot(void) {
    sweep(SW_ROT, WL_GX_FILTER_LINEAR_MIP_LINEAR, 48, 0.0f);
}
// 64 bands from 0 to 1 in 64ths: GX's log2 between two powers of two (exact, or a piecewise approximation)
static void c_lod_fine(void) {
    sweep(SW_ISO, WL_GX_FILTER_LINEAR_MIP_LINEAR, 64, 1.0f / 64.0f);
}
// the nearest level: where between two levels the filter changes level (gxsoft: at half)
static void c_lod_mip_near(void) {
    sweep(SW_ISO, WL_GX_FILTER_NEAREST_MIP_NEAREST, 48, 0.0f);
}
static void c_lod_lin_mip_near(void) {
    sweep(SW_ISO, WL_GX_FILTER_LINEAR_MIP_NEAREST, 48, 0.0f);
}

// the bias: 48 bands at log2 k = 1 + 1/32 with biases -1 to +1.35 in twentieths (GX keeps it as S2.5, Code C-3:
// a twentieth is not a 32nd, so its rounding shows; gxsoft adds it as a float)
static void c_lod_bias(void) {
    uint8_t *img = level_image(0, LOD_LEVELS);
    unsigned i;

    if (img == NULL) {
        return;
    }
    state();
    for (i = 0; i < 48u; i++) {
        WlGxTexObj t;

        if (tex_layer(&t, WLT_TF_RGBA8, img, LOD_SIZE, LOD_SIZE, LOD_LEVELS, WL_GX_WRAP_REPEAT, WL_GX_WRAP_REPEAT,
                      WL_GX_FILTER_LINEAR_MIP_LINEAR, WL_GX_FILTER_LINEAR, -1.0f + 0.05f * (float)i)) {
            use_tex(&t, NULL, false);
            sweep_band(SW_ISO, i, 1.0f + 1.0f / 32.0f);
        }
    }
}

// a perspective quad, w 1 at its left to 8 at its right: the level of detail growing across it, kept a 2 x 2 quad
// at a time on GX (GX.pdf 8.3.5: "for a quad (2x2) of pixels")
static void c_lod_persp(void) {
    WlGxTexObj t;
    uint8_t *img = level_image(0, LOD_LEVELS);
    float x0 = (float)X0, y0 = (float)Y0, x1 = x0 + 256.0f, y1 = y0 + 64.0f;
    const float corner[6][5] = {{x0, y0, 1.0f, 0.0f, 0.0f}, {x1, y0, 8.0f, 8.0f, 0.0f}, {x1, y1, 8.0f, 8.0f, 1.0f},
                                {x0, y0, 1.0f, 0.0f, 0.0f}, {x1, y1, 8.0f, 8.0f, 1.0f}, {x0, y1, 1.0f, 0.0f, 1.0f}};
    unsigned i;

    if (img == NULL || !tex_layer(&t, WLT_TF_RGBA8, img, LOD_SIZE, LOD_SIZE, LOD_LEVELS, WL_GX_WRAP_REPEAT,
                                  WL_GX_WRAP_REPEAT, WL_GX_FILTER_LINEAR_MIP_LINEAR, WL_GX_FILTER_LINEAR, 0.0f)) {
        return;
    }
    state();
    perspective();
    use_tex(&t, NULL, false);
    for (i = 0; i < 6u; i++) {
        float w = corner[i][2];
        WlGxDirectVertex *v = put(corner[i][0] * w, corner[i][1] * w, -w, WHITE);

        v->texcoord[0][0] = corner[i][3];
        v->texcoord[0][1] = corner[i][4] * 4.0f;
    }
    flush();
}

// where the magnifying filter stops: level 0 a checker of texels (0 and 255), the levels above flat grey; the
// magnifying filter nearest, the minifying linear (nearest level), bands from log2 k = -0.25 to +0.72 in 32nds,
// the coordinates a quarter texel off (a bilinear sample is a blend, a nearest one is not)
static void c_lod_magmin(void) {
    WlGxTexObj t;
    uint8_t *img = level_image(0, LOD_LEVELS);
    uint32_t x, y;
    unsigned i;

    if (img == NULL) {
        return;
    }
    for (y = 0; y < LOD_SIZE; y++) {
        for (x = 0; x < LOD_SIZE; x++) {
            texel_put(WLT_TF_RGBA8, img, LOD_SIZE, x, y, ((x ^ y) & 1u) ? 0xFFFFFFFFu : 0x000000FFu);
        }
    }
    for (i = 1; i < LOD_LEVELS; i++) {
        uint32_t lw = LOD_SIZE >> i;
        uint8_t *at = level_at(img, WLT_TF_RGBA8, LOD_SIZE, LOD_SIZE, i);

        for (y = 0; y < lw; y++) {
            for (x = 0; x < lw; x++) {
                texel_put(WLT_TF_RGBA8, at, lw, x, y, 0x808080FFu);
            }
        }
    }
    if (!tex_layer(&t, WLT_TF_RGBA8, img, LOD_SIZE, LOD_SIZE, LOD_LEVELS, WL_GX_WRAP_REPEAT, WL_GX_WRAP_REPEAT,
                   WL_GX_FILTER_LINEAR_MIP_NEAREST, WL_GX_FILTER_NEAREST, 0.0f)) {
        return;
    }
    state();
    use_tex(&t, NULL, false);
    for (i = 0; i < 32u; i++) {
        float k = exp2f(-0.25f + (float)i / 32.0f), y0 = (float)Y0 + 4.0f * (float)i, n = 1.0f / (float)LOD_SIZE;
        float s0 = 0.25f * n, s1 = s0 + k * 32.0f * n, t1 = s0 + k * 4.0f * n;

        quad_st((float)X0, y0, (float)X0 + 32.0f, y0 + 4.0f, s0, s0, s1, t1);
    }
}

// ---- the level of detail the layer cannot set (raw on the console) ------------------------------------------

#if !defined(__wii__)
// the colour a flat-levelled lookup gives at level of detail `lod` (already clamped), trilinear: as gxsoft blends
// the two levels (sixteenths, truncated)
static uint32_t lod_rgba(float lod, unsigned levels) {
    float q = floorf(lod * 16.0f) / 16.0f;
    uint32_t l, f, a, b, out = 0xFFu;
    int c;

    if (!(q > 0.0f)) {
        return level_rgba(0);
    }
    l = (uint32_t)floorf(q);
    f = (uint32_t)((q - (float)l) * 16.0f);
    if (l + 1u >= levels) {
        return level_rgba(levels - 1u);
    }
    a = level_rgba(l);
    b = level_rgba(l + 1u);
    for (c = 24; c >= 8; c -= 8) {
        out |= ((((a >> c) & 0xFFu) * (16u - f) + ((b >> c) & 0xFFu) * f) >> 4) << c;
    }
    return out;
}

// a sweep predicted band by band from a formula: lod(i) the level of detail band i is drawn at
static void predict_sweep(float (*lod)(unsigned i), unsigned bands) {
    unsigned i;

    state();
    use_colour();
    for (i = 0; i < bands; i++) {
        float y0 = (float)Y0 + 4.0f * (float)i;

        quad_colour((float)X0, y0, (float)X0 + 32.0f, y0 + 4.0f, 0.5f, lod_rgba(lod(i), LOD_LEVELS));
    }
}
#endif

#if defined(__wii__)
static void raw_sweep(unsigned kind, float min_lod, float max_lod, float bias, bool bias_clamp, bool edge,
                      uint8_t aniso) {
    uint8_t *img = level_image(0, LOD_LEVELS);
    WltGxTexRaw r;
    float m[4][4];
    unsigned i;

    if (img == NULL) {
        return;
    }
    wl_gpu_buffer_commit(img, image_bytes(WLT_TF_RGBA8, LOD_SIZE, LOD_SIZE, LOD_LEVELS));
    raw_tex(&r, WLT_TF_RGBA8, img, LOD_SIZE, LOD_SIZE, LOD_LEVELS, WL_GX_WRAP_REPEAT, WL_GX_FILTER_LINEAR_MIP_LINEAR,
            WL_GX_FILTER_LINEAR);
    r.min_lod = min_lod;
    r.max_lod = max_lod;
    r.lod_bias = bias;
    r.bias_clamp = bias_clamp;
    r.edge_lod = edge;
    r.max_aniso = aniso;
    ortho_matrix(m);
    for (i = 0; i < 48u; i++) {
        float v[6][6];
        unsigned j;

        g_n = 0;
        g_collect = true;
        sweep_band(kind, i, sweep_lambda(i));
        g_collect = false;
        g_n = 0;
        for (j = 0; j < 6u; j++) {
            v[j][0] = g_v[j].position[0];
            v[j][1] = g_v[j].position[1];
            v[j][2] = g_v[j].texcoord[0][0];
            v[j][3] = g_v[j].texcoord[0][1];
            v[j][4] = v[j][5] = 0.0f;
        }
        wlt_gxtex_raw_draw(&r, NULL, false, (const float (*)[4])m, (const float (*)[6])v, 6);
    }
}
#endif

#if !defined(__wii__)
// band i's level of detail in the formulas: log2 k (isotropic, the edge form), the larger axis for SW_S
static float lod_band(unsigned i) {
    return sweep_lambda(i);
}
static float lod_band_s(unsigned i) {
    float l = sweep_lambda(i);

    return l > 0.0f ? l : 0.0f;
}
#endif

// max LOD 1 (U4.4, Code C-4): the same as a texture of two levels (gxsoft clamps at its last level)
static void c_lod_max1(void) {
#if defined(__wii__)
    raw_sweep(SW_ISO, 0.0f, 1.0f, 0.0f, false, false, 0);
#else
    WlGxTexObj t;
    uint8_t *img = level_image(0, 2);
    unsigned i;

    if (img == NULL || !tex_layer(&t, WLT_TF_RGBA8, img, LOD_SIZE, LOD_SIZE, 2, WL_GX_WRAP_REPEAT, WL_GX_WRAP_REPEAT,
                                  WL_GX_FILTER_LINEAR_MIP_LINEAR, WL_GX_FILTER_LINEAR, 0.0f)) {
        return;
    }
    state();
    use_tex(&t, NULL, false);
    for (i = 0; i < 48u; i++) {
        sweep_band(SW_ISO, i, sweep_lambda(i));
    }
#endif
}
// min LOD 1: the same as the texture's levels from 1 on (a level-1 texture at the same normalised coordinates)
static void c_lod_min1(void) {
#if defined(__wii__)
    raw_sweep(SW_ISO, 1.0f, 6.0f, 0.0f, false, false, 0);
#else
    WlGxTexObj t;
    uint8_t *img = level_image(1, LOD_LEVELS - 1u);
    unsigned i;

    if (img == NULL || !tex_layer(&t, WLT_TF_RGBA8, img, LOD_SIZE / 2, LOD_SIZE / 2, LOD_LEVELS - 1u,
                                  WL_GX_WRAP_REPEAT, WL_GX_WRAP_REPEAT, WL_GX_FILTER_LINEAR_MIP_LINEAR,
                                  WL_GX_FILTER_LINEAR, 0.0f)) {
        return;
    }
    state();
    use_tex(&t, NULL, false);
    for (i = 0; i < 48u; i++) {
        sweep_band(SW_ISO, i, sweep_lambda(i));
    }
#endif
}

#if !defined(__wii__)
static float lod_clamp_frac(unsigned i) {
    float l = lod_band(i);

    return l < 0.5f ? 0.5f : l > 2.25f ? 2.25f : l;
}
static float lod_bias_clamped(unsigned i) {
    // (GX.pdf 8.3.5: "the biased LOD will be clamped to the minimum extent of the pixel projected in texture
    // space": along s alone, the extents are k and 1; bias -1)
    float l = lod_band_s(i) - 1.0f, k = sweep_lambda(i), least = k < 0.0f ? k : 0.0f;

    return l > least ? l : least;
}
// anisotropy n (GX.pdf 8.3.5: up to n footprints along the longer axis): the level of detail of the longer extent
// divided by the footprints used, at most n and at most the extents' ratio
static float lod_aniso_n(unsigned i, float n) {
    float k = sweep_lambda(i), ratio = k > 0.0f ? k : 0.0f, used = ratio < log2f(n) ? ratio : log2f(n);

    return lod_band_s(i) - used;
}
static float lod_aniso2(unsigned i) {
    return lod_aniso_n(i, 2.0f);
}
static float lod_aniso4(unsigned i) {
    return lod_aniso_n(i, 4.0f);
}
#endif

// min LOD 0.5 and max 2.25 (fractions of U4.4): the formula
static void c_lod_minmax(void) {
#if defined(__wii__)
    raw_sweep(SW_ISO, 0.5f, 2.25f, 0.0f, false, false, 0);
#else
    predict_sweep(lod_clamp_frac, 48);
#endif
}
// edge LOD on (do_edge_lod true: "the distance in (s, t) between adjacent pixels in the quad"): log2 k for the
// isotropic and the rotated sweeps alike (the formula)
static void c_lod_edge_iso(void) {
#if defined(__wii__)
    raw_sweep(SW_ISO, 0.0f, 6.0f, 0.0f, false, true, 0);
#else
    predict_sweep(lod_band, 48);
#endif
}
static void c_lod_edge_rot(void) {
#if defined(__wii__)
    raw_sweep(SW_ROT, 0.0f, 6.0f, 0.0f, false, true, 0);
#else
    predict_sweep(lod_band, 48);
#endif
}
static void c_lod_edge_s(void) {
#if defined(__wii__)
    raw_sweep(SW_S, 0.0f, 6.0f, 0.0f, false, true, 0);
#else
    predict_sweep(lod_band_s, 48);
#endif
}
// the bias clamp along s alone, bias -1, edge LOD (the formula above)
static void c_lod_bias_clamp(void) {
#if defined(__wii__)
    raw_sweep(SW_S, 0.0f, 6.0f, -1.0f, true, true, 0);
#else
    predict_sweep(lod_bias_clamped, 48);
#endif
}
// anisotropy 2 and 4 along s alone (edge LOD, trilinear, as GX.pdf 8.3.5 asks)
static void c_lod_aniso2(void) {
#if defined(__wii__)
    raw_sweep(SW_S, 0.0f, 6.0f, 0.0f, false, true, 1);
#else
    predict_sweep(lod_aniso2, 48);
#endif
}
static void c_lod_aniso4(void) {
#if defined(__wii__)
    raw_sweep(SW_S, 0.0f, 6.0f, 0.0f, false, true, 2);
#else
    predict_sweep(lod_aniso4, 48);
#endif
}

// ---- indirect textures (raw on the console; the host draws the offsets as shifted coordinates) ----------------

// the regular texture: 64 x 64 RGBA8 (4 x, 4 y, 8 x 8 checker), nearest, repeat; the indirect map: 4 x 4 RGBA8,
// nearest, clamp, its texel (i, j) the offsets: alpha s, blue t, green u (GPG 10.2: red unused), 128 = 0 with the
// bias of GX_ITF_8 (-128). Over 128 x 128 pixels: coordinate 0 two pixels a regular texel, coordinate 1 32 pixels
// an indirect texel. Under GPG 10.2's reading (the matrix times the offsets, times 2^scale, in texels, added to the
// regular coordinate), matrix 0.5 with scale 2^1 moves by the offsets in texels.
static const int8_t IND_OFF[16][3] = {{0, 0, 0},   {1, 0, 2},    {0, 1, -2},   {-1, 0, 4},  {0, -1, -4}, {2, 3, 1},
                                      {-5, 7, -1}, {8, -8, 8},   {16, 0, -8},  {0, -16, 3}, {31, 1, -3}, {-32, -32, 5},
                                      {64, 0, -5}, {0, 100, 16}, {-100, 5, 0}, {127, -128, 32}};

static uint32_t tx_regular(uint32_t x, uint32_t y) {
    return (4u * x) << 24 | (4u * y) << 16 | ((((x >> 3) ^ (y >> 3)) & 1u) ? 0xFFu : 0u) << 8 | 0xFFu;
}

typedef struct IndBand {
    float m[2][3];
    int8_t scale_exp;
    bool replace; // GX_ITW_0 for s and t: the regular coordinate zeroed, the offset alone
} IndBand;

// a band of the indirect region (rows y0..y1 of the 128 x 128), its matrix
static void ind_band(const IndBand *b, float y0, float y1) {
#if defined(__wii__)
    uint8_t *ind_img;
    uint8_t *reg = image_of(WLT_TF_RGBA8, 64, 64, tx_regular);
    WltGxTexRaw r;
    WltGxIndRaw ind;
    float q[1][8], n0 = (y0 - (float)Y0) / 128.0f, n1 = (y1 - (float)Y0) / 128.0f;
    float c1[1][4] = {{0.0f, n0, 1.0f, n1}};
    unsigned i;

    ind_img = alloc(image_bytes(WLT_TF_RGBA8, 4, 4, 1));
    if (reg == NULL || ind_img == NULL) {
        return;
    }
    for (i = 0; i < 16u; i++) {
        texel_put(WLT_TF_RGBA8, ind_img, 4, i % 4u, i / 4u,
                  (uint32_t)(uint8_t)(128 + IND_OFF[i][2]) << 16 | (uint32_t)(uint8_t)(128 + IND_OFF[i][1]) << 8 |
                      (uint32_t)(uint8_t)(128 + IND_OFF[i][0]));
    }
    wl_gpu_buffer_commit(reg, image_bytes(WLT_TF_RGBA8, 64, 64, 1));
    wl_gpu_buffer_commit(ind_img, image_bytes(WLT_TF_RGBA8, 4, 4, 1));
    raw_tex(&r, WLT_TF_RGBA8, reg, 64, 64, 1, WL_GX_WRAP_REPEAT, WL_GX_FILTER_NEAREST, WL_GX_FILTER_NEAREST);
    memset(&ind, 0, sizeof ind);
    raw_tex(&ind.map, WLT_TF_RGBA8, ind_img, 4, 4, 1, WL_GX_WRAP_CLAMP, WL_GX_FILTER_NEAREST, WL_GX_FILTER_NEAREST);
    ind.format = 0;     // GX_ITF_8
    ind.bias = 7;       // GX_ITB_STU
    ind.matrix = 1;     // GX_ITM_0
    ind.wrap_s = ind.wrap_t = b->replace ? 6u : 0u; // GX_ITW_0 / GX_ITW_OFF
    memcpy(ind.m, b->m, sizeof ind.m);
    ind.scale_exp = b->scale_exp;
    q[0][0] = (float)X0;
    q[0][1] = y0;
    q[0][2] = (float)X0 + 128.0f;
    q[0][3] = y1;
    q[0][4] = 0.0f;
    q[0][5] = n0;
    q[0][6] = 1.0f;
    q[0][7] = n1;
    raw_quads(&r, &ind, false, (const float (*)[8])q, 1, (const float (*)[4])c1);
#else
    WlGxTexObj t;
    uint8_t *reg = image_of(WLT_TF_RGBA8, 64, 64, tx_regular);
    float scale = exp2f((float)b->scale_exp);
    unsigned i, j;

    if (reg == NULL || !tex_layer(&t, WLT_TF_RGBA8, reg, 64, 64, 1, WL_GX_WRAP_REPEAT, WL_GX_WRAP_REPEAT,
                                  WL_GX_FILTER_NEAREST, WL_GX_FILTER_NEAREST, 0.0f)) {
        return;
    }
    use_tex(&t, NULL, false);
    for (j = 0; j < 4u; j++) {
        float qy0 = (float)Y0 + 32.0f * (float)j, qy1 = qy0 + 32.0f;

        qy0 = qy0 < y0 ? y0 : qy0;
        qy1 = qy1 > y1 ? y1 : qy1;
        if (!(qy0 < qy1)) {
            continue;
        }
        for (i = 0; i < 4u; i++) {
            const int8_t *o = IND_OFF[j * 4u + i];
            float ds = (b->m[0][0] * (float)o[0] + b->m[0][1] * (float)o[1] + b->m[0][2] * (float)o[2]) * scale;
            float dt = (b->m[1][0] * (float)o[0] + b->m[1][1] * (float)o[1] + b->m[1][2] * (float)o[2]) * scale;
            float qx0 = (float)X0 + 32.0f * (float)i, s0 = (qx0 - (float)X0) / 128.0f, t0 = (qy0 - (float)Y0) / 128.0f;
            float s1 = s0 + 0.25f, t1 = (qy1 - (float)Y0) / 128.0f;

            if (b->replace) {
                // (the offset alone: one texel's colour over the region, sampled at its middle)
                s0 = s1 = (ds + 0.5f) / 64.0f;
                t0 = t1 = (dt + 0.5f) / 64.0f;
                quad_st(qx0, qy0, qx0 + 32.0f, qy1, s0, t0, s1, t1);
            } else {
                quad_st(qx0, qy0, qx0 + 32.0f, qy1, s0 + ds / 64.0f, t0 + dt / 64.0f, s1 + ds / 64.0f,
                        t1 + dt / 64.0f);
            }
        }
    }
#endif
}

static void c_ind_offset(void) {
    const IndBand b = {{{0.5f, 0.0f, 0.0f}, {0.0f, 0.5f, 0.0f}}, 1, false};

    state();
    ind_band(&b, (float)Y0, (float)Y0 + 128.0f);
}
// four bands of 32 rows: the scale 2^0 (half-texel offsets: the even ones whole), a rotation (s += t's offset, t -=
// s's), u's column into both, scale 2^2 with matrix 0.25
static void c_ind_matrix(void) {
    static const IndBand b[4] = {{{{0.5f, 0.0f, 0.0f}, {0.0f, 0.5f, 0.0f}}, 0, false},
                                 {{{0.0f, 0.5f, 0.0f}, {-0.5f, 0.0f, 0.0f}}, 1, false},
                                 {{{0.0f, 0.0f, 0.5f}, {0.0f, 0.0f, 0.5f}}, 1, false},
                                 {{{0.25f, 0.0f, 0.0f}, {0.0f, -0.25f, 0.0f}}, 2, false}};
    unsigned i;

    state();
    for (i = 0; i < 4u; i++) {
        ind_band(&b[i], (float)Y0 + 32.0f * (float)i, (float)Y0 + 32.0f * (float)(i + 1u));
    }
}
// GX_ITW_0 for s and t: the offsets replace the coordinate (GX.pdf 10.3.1's replace mode)
static void c_ind_replace(void) {
    const IndBand b = {{{0.5f, 0.0f, 0.0f}, {0.0f, 0.5f, 0.0f}}, 1, true};

    state();
    ind_band(&b, (float)Y0, (float)Y0 + 128.0f);
}

// ---- EFB copies --------------------------------------------------------------------------------------------

// the pattern every copy reads: 16 x 8 random RGBA8 texels drawn at one pixel a texel at (X0, Y0) (the EFB keeps
// eight bits a channel, or six: RGBA6, the alpha too)
static void pattern(void) {
    WlGxTexObj t;
    uint8_t *img;

    g_seed = 0x5EEDu;
    img = image_of(WLT_TF_RGBA8, 16, 8, tx_random);
    if (img != NULL && tex_layer(&t, WLT_TF_RGBA8, img, 16, 8, 1, WL_GX_WRAP_CLAMP, WL_GX_WRAP_CLAMP,
                                 WL_GX_FILTER_NEAREST, WL_GX_FILTER_NEAREST, 0.0f)) {
        state();
        use_tex(&t, NULL, false);
        quad_st((float)X0, (float)Y0, (float)X0 + 16.0f, (float)Y0 + 8.0f, 0.0f, 0.0f, 1.0f, 1.0f);
    }
}

// the pattern copied through wl_gx_copy_efb_texture (the Wii backend's GX_CTF_R4/R8/RA4/RA8 for the intensity
// formats, GX_TF_RGB565/RGB5A3/RGBA8)
static void layer_copy(WlGxTexFormat fmt) {
    size_t n = wl_gx_tex_bytes(fmt, 16, 8);

    pattern();
    g_bytes = alloc(n);
    g_nbytes = (uint32_t)n;
    if (g_bytes != NULL) {
        wl_gx_copy_efb_texture(X0, Y0, 16, 8, g_bytes, fmt, false);
    }
}

static void c_copy_rgba8(void) {
    layer_copy(WL_GX_TEX_RGBA8);
}
static void c_copy_rgb565(void) {
    layer_copy(WL_GX_TEX_RGB565);
}
static void c_copy_rgb5a3(void) {
    layer_copy(WL_GX_TEX_RGB5A3);
}
static void c_copy_r4(void) {
    layer_copy(WL_GX_TEX_I4);
}
static void c_copy_r8(void) {
    layer_copy(WL_GX_TEX_I8);
}
static void c_copy_ra4(void) {
    layer_copy(WL_GX_TEX_IA4);
}
static void c_copy_ra8(void) {
    layer_copy(WL_GX_TEX_IA8);
}

// a copy with its clear: the EFB around it read back (the copied rectangle the clear colour and the far depth)
static void c_copy_clear(void) {
    uint8_t *dst = alloc(wl_gx_tex_bytes(WL_GX_TEX_RGBA8, 16, 8));

    pattern();
    if (dst != NULL) {
        wl_gx_copy_efb_texture(X0, Y0, 8, 4, dst, WL_GX_TEX_RGBA8, true);
    }
}
// copies drawn back at one pixel a texel beside the pattern: RGBA8 and RGB565 (the targets' round trip)
static void roundtrip(WlGxTexFormat fmt) {
    uint8_t *dst = alloc(wl_gx_tex_bytes(fmt, 16, 8));
    WlGxTexObj t;

    pattern();
    if (dst == NULL) {
        return;
    }
    wl_gx_copy_efb_texture(X0, Y0, 16, 8, dst, fmt, false);
    {
        WlGxTexDesc d;

        memset(&d, 0, sizeof d);
        d.image = dst;
        d.width = 16;
        d.height = 8;
        d.format = (uint8_t)fmt;
        d.mips = 1;
        d.sampler.min_filter = d.sampler.mag_filter = WL_GX_FILTER_NEAREST;
        d.sampler.pinned = true;
        if (wl_gx_tex_init_ex(&t, &d) != WL_OK) {
            return;
        }
    }
    state();
    use_tex(&t, NULL, false);
    quad_st((float)X0 + 24.0f, (float)Y0, (float)X0 + 40.0f, (float)Y0 + 8.0f, 0.0f, 0.0f, 1.0f, 1.0f);
}
static void c_copy_back_rgba8(void) {
    roundtrip(WL_GX_TEX_RGBA8);
}
static void c_copy_back_rgb565(void) {
    roundtrip(WL_GX_TEX_RGB565);
}

#if !defined(__wii__)
// the host's prediction of a raw copy from gxsoft's EFB by the SDK's rules (GX.pdf 8.4, Table 8-4 and its notes):
// R/G/B/A copies take the channel's bits, the intensity copies (GX_TF_I8, GX_TF_IA8) the luminance of the RGB to
// YUV conversion (16..235: BT.601's Y = 16 + (65.738 R + 129.057 G + 25.064 B) / 256, rounded), Z the depth's bits
// (16-bit Z laid down in reverse byte order: Note 2); the box filter the mean of each 2 x 2 (truncated)
static void predict_copy(int x0, int y0, int w, int h, unsigned format, bool box, uint8_t *dst) {
    const uint8_t *efb = wl_gxsoft_efb();
    unsigned f, ow = box ? (unsigned)w / 2u : (unsigned)w, oh = box ? (unsigned)h / 2u : (unsigned)h, x, y, k;

    switch (format) {
    case WLT_TF_Z24X8:
        f = WLT_TF_RGBA8;
        break;
    case WLT_TF_Z16:
    case WLT_CTF_Z16L:
    case WLT_CTF_RG8:
    case WLT_CTF_GB8:
    case WLT_TF_IA8:
        f = WLT_TF_IA8;
        break;
    case WLT_CTF_Z4:
        f = WLT_TF_I4;
        break;
    case WLT_TF_RGBA8:
        f = WLT_TF_RGBA8;
        break;
    default:
        f = WLT_TF_I8;
        break;
    }
    if (efb == NULL) {
        return;
    }
    for (y = 0; y < oh; y++) {
        for (x = 0; x < ow; x++) {
            uint32_t c[4] = {0, 0, 0, 0}, z = 0, code = 0, yy;
            unsigned n = box ? 4u : 1u;

            for (k = 0; k < n; k++) {
                unsigned px = (unsigned)x0 + (box ? 2u * x + (k & 1u) : x);
                unsigned py = (unsigned)y0 + (box ? 2u * y + (k >> 1) : y);
                const uint8_t *p = efb + ((size_t)py * WL_GXSOFT_EFB_WIDTH + px) * 4u;
                unsigned ch;

                for (ch = 0; ch < 4u; ch++) {
                    c[ch] += p[ch];
                }
                z = wl_gxsoft_depth(px, py);
            }
            for (k = 0; k < 4u; k++) {
                c[k] /= n;
            }
            yy = 16u + ((uint32_t)(65.738f * (float)c[0] + 129.057f * (float)c[1] + 25.064f * (float)c[2] + 128.0f) >> 8);
            switch (format) {
            case WLT_TF_Z24X8:
                // (as RGBA8's texel: alpha 0xFF, then the depth's three bytes as R, G, B)
                code = (z >> 16 & 0xFFu) << 24 | (z >> 8 & 0xFFu) << 16 | (z & 0xFFu) << 8 | 0xFFu;
                break;
            case WLT_TF_Z16:
                code = (z >> 8 & 0xFFu) << 8 | (z >> 16 & 0xFFu);
                break;
            case WLT_CTF_Z16L:
                code = (z & 0xFFu) << 8 | (z >> 8 & 0xFFu);
                break;
            case WLT_TF_Z8:
                code = z >> 16;
                break;
            case WLT_CTF_Z8M:
                code = z >> 8 & 0xFFu;
                break;
            case WLT_CTF_Z8L:
                code = z & 0xFFu;
                break;
            case WLT_CTF_Z4:
                code = z >> 20;
                break;
            case WLT_TF_RGBA8:
                code = c[0] << 24 | c[1] << 16 | c[2] << 8 | c[3];
                break;
            case WLT_TF_I8:
                code = yy;
                break;
            case WLT_TF_IA8:
                code = c[3] << 8 | yy;
                break;
            case WLT_CTF_A8:
                code = c[3];
                break;
            case WLT_CTF_G8:
                code = c[1];
                break;
            case WLT_CTF_B8:
                code = c[2];
                break;
            case WLT_CTF_RG8:
                // (as RA8 takes R as the intensity and A as the alpha: the first-named channel the intensity, the
                // second IA8's alpha byte, the texel's first)
                code = c[1] << 8 | c[0];
                break;
            case WLT_CTF_GB8:
                code = c[2] << 8 | c[1];
                break;
            default:
                break;
            }
            texel_put(f, dst, ow, x, y, code);
        }
    }
}
#endif

// a copy the layer cannot make (raw on the console, predicted by predict_copy on the host) of the pattern (or of
// the depth pattern), into `bytes` bytes
static void raw_copy_case(unsigned format, bool box, size_t bytes, bool depth) {
    if (depth) {
        // the depth pattern: 16 x 8 pixels of flat quads, 4 x 4 each, at depths with every byte of the 24 bits busy
        static const float D[8] = {0.0712f, 0.1979f, 0.3333f, 0.4567f, 0.5031f, 0.6789f, 0.8642f, 0.9921f};
        unsigned i;

        state();
        use_colour();
        for (i = 0; i < 8u; i++) {
            float x = (float)X0 + 4.0f * (float)(i % 4u), y = (float)Y0 + 4.0f * (float)(i / 4u);

            quad_colour(x, y, x + 4.0f, y + 4.0f, D[i], 0x808080FFu);
        }
    } else {
        pattern();
    }
    if (bytes == 0u) {
        return; // (the pattern alone: copyz_pattern)
    }
    g_bytes = alloc(bytes);
    g_nbytes = (uint32_t)bytes;
    if (g_bytes == NULL) {
        return;
    }
#if defined(__wii__)
    (void)wl_gx_sync();
    wlt_gxtex_raw_copy(X0, Y0, 16, 8, (uint8_t)format, box, g_bytes, (uint32_t)bytes);
#else
    predict_copy(X0, Y0, 16, 8, format, box, g_bytes);
#endif
}

// the depth pattern alone, read back from the EFB: what the Z copies below copy (gxtex_compare.py predicts each Z
// copy from this record too, the console's own depths)
static void c_copyz_pattern(void) {
    raw_copy_case(WLT_TF_Z24X8, false, 0, true);
}
static void c_copyz_z24x8(void) {
    raw_copy_case(WLT_TF_Z24X8, false, 512, true);
}
// (Note 2 of Table 8-4: a 16-bit Z copy is laid down in reverse byte order)
static void c_copyz_z16(void) {
    raw_copy_case(WLT_TF_Z16, false, 256, true);
}
static void c_copyz_z16l(void) {
    raw_copy_case(WLT_CTF_Z16L, false, 256, true);
}
static void c_copyz_z8(void) {
    raw_copy_case(WLT_TF_Z8, false, 128, true);
}
static void c_copyz_z8m(void) {
    raw_copy_case(WLT_CTF_Z8M, false, 128, true);
}
static void c_copyz_z8l(void) {
    raw_copy_case(WLT_CTF_Z8L, false, 128, true);
}
static void c_copyz_z4(void) {
    raw_copy_case(WLT_CTF_Z4, false, 64, true);
}
// the intensity copies proper (GX_TF_I8, GX_TF_IA8: Note 1, the luminance 16..235), and the single channels
static void c_copy_i8_yuv(void) {
    raw_copy_case(WLT_TF_I8, false, 128, false);
}
static void c_copy_ia8_yuv(void) {
    raw_copy_case(WLT_TF_IA8, false, 256, false);
}
static void c_copy_g8(void) {
    raw_copy_case(WLT_CTF_G8, false, 128, false);
}
static void c_copy_b8(void) {
    raw_copy_case(WLT_CTF_B8, false, 128, false);
}
static void c_copy_rg8(void) {
    raw_copy_case(WLT_CTF_RG8, false, 256, false);
}
static void c_copy_gb8(void) {
    raw_copy_case(WLT_CTF_GB8, false, 256, false);
}
// the box filter (GXSetTexCopyDst's mipmap: half the width and height, each texel a 2 x 2's mean)
static void c_copy_box_rgba8(void) {
    raw_copy_case(WLT_TF_RGBA8, true, 128, false);
}
static void c_copy_box_r8(void) {
    raw_copy_case(WLT_CTF_R8, true, 32, false);
}

// the alpha copies from the RGBA6 EFB, the dither off (the dither is gxtev's: wl_gxconf_gxtev)
static void dither(bool on) {
#if defined(__wii__)
    wlt_gxtex_raw_dither(on);
#else
    // (the host's prediction dithers as asked too: gxsoft models GXSetDither since gxtev; the console's copy6_* cases
    // drew the console's undithered pattern, the host's dithered one, 95 of 176 bytes apart)
    wl_gx_direct_dither(on);
#endif
}
static void c_copy6_rgba8(void) {
    dither(false);
    layer_copy(WL_GX_TEX_RGBA8);
    dither(true);
}
static void c_copy6_rgb5a3(void) {
    dither(false);
    layer_copy(WL_GX_TEX_RGB5A3);
    dither(true);
}
static void c_copy6_ra8(void) {
    dither(false);
    layer_copy(WL_GX_TEX_IA8);
    dither(true);
}
static void c_copy6_ra4(void) {
    dither(false);
    layer_copy(WL_GX_TEX_IA4);
    dither(true);
}
static void c_copy6_a8(void) {
    dither(false);
    raw_copy_case(WLT_CTF_A8, false, 128, false);
    dither(true);
}
// the EFB's six bits read back as the copies widen them
static void c_copy6_pattern(void) {
    dither(false);
    pattern();
    dither(true);
}

#if !defined(__wii__)
// the display copy's YUYV (two pixels: Y0 U Y1 V) predicted: each channel through the gamma (c^(1/g)), BT.601's
// studio range (Y 16..235, U and V 16..240 about 128), U and V of the pair's mean; unfiltered
static void predict_display(int x0, int y0, int w, int h, float gamma, uint8_t *dst) {
    const uint8_t *efb = wl_gxsoft_efb();
    int x, y;

    if (efb == NULL) {
        return;
    }
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x += 2) {
            float yv[2], u = 0.0f, v = 0.0f;
            size_t at = (size_t)y * (size_t)w * 2u + (size_t)x * 2u;
            int k;

            for (k = 0; k < 2; k++) {
                const uint8_t *p = efb + ((size_t)(y0 + y) * WL_GXSOFT_EFB_WIDTH + (size_t)(x0 + x + k)) * 4u;
                float c[3];
                int ch;

                for (ch = 0; ch < 3; ch++) {
                    c[ch] = 255.0f * powf((float)p[ch] / 255.0f, 1.0f / gamma);
                }
                yv[k] = 16.0f + (65.738f * c[0] + 129.057f * c[1] + 25.064f * c[2]) / 256.0f;
                u += 0.5f * (128.0f + (-37.945f * c[0] - 74.494f * c[1] + 112.439f * c[2]) / 256.0f);
                v += 0.5f * (128.0f + (112.439f * c[0] - 94.154f * c[1] - 18.285f * c[2]) / 256.0f);
            }
            dst[at] = (uint8_t)(yv[0] + 0.5f);
            dst[at + 1u] = (uint8_t)(u + 0.5f);
            dst[at + 2u] = (uint8_t)(yv[1] + 0.5f);
            dst[at + 3u] = (uint8_t)(v + 0.5f);
        }
    }
}
#endif

// the display copy of the pattern with each gamma (GX man GXSetDispCopyGamma: 1.0, 1.7, 2.2), YUYV, unfiltered
static void display_case(uint8_t gamma) {
    pattern();
    g_bytes = alloc(256);
    g_nbytes = 256;
    if (g_bytes == NULL) {
        return;
    }
#if defined(__wii__)
    (void)wl_gx_sync();
    wlt_gxtex_raw_display_copy(X0, Y0, 16, 8, gamma, g_bytes, 256);
#else
    {
        static const float G[3] = {1.0f, 1.7f, 2.2f};

        predict_display(X0, Y0, 16, 8, G[gamma % 3u], g_bytes);
    }
#endif
}
static void c_disp_gamma10(void) {
    display_case(0);
}
static void c_disp_gamma17(void) {
    display_case(1);
}
static void c_disp_gamma22(void) {
    display_case(2);
}

// ---- the list ----------------------------------------------------------------------------------------------

// a bytes record's rows for n bytes (three a sample, BYTES_ROW samples a row)
#define BYTES_H(n) ((((n) + 2u) / 3u + BYTES_ROW - 1u) / BYTES_ROW)
#define PANELS(name, w, h) {#name, c_##name, X0, Y0, 2u * (w) + GAP, h, 1, 0}
#define WINDOW(name, w, h) {#name, c_##name, X0, Y0, w, h, 1, 0}
#define BYTES(name, n, flags) {#name, c_##name, 0, 0, BYTES_ROW, BYTES_H(n), 1, WLT_GXTEX_F_BYTES | (flags)}
static const Case CASES[] = {
    PANELS(fmt_i4, 16, 16),
    PANELS(fmt_i8, 16, 16),
    PANELS(fmt_ia4, 16, 16),
    PANELS(fmt_ia8, 16, 16),
    PANELS(fmt_rgb565, 32, 32),
    PANELS(fmt_rgb5a3, 32, 32),
    PANELS(fmt_rgba8, 16, 16),
    PANELS(fmt_cmpr, 32, 16),
    PANELS(fmt_c4_ia8, 16, 16),
    PANELS(fmt_c4_rgb565, 16, 16),
    PANELS(fmt_c4_rgb5a3, 16, 16),
    PANELS(fmt_c8_ia8, 16, 16),
    PANELS(fmt_c8_rgb565, 16, 16),
    PANELS(fmt_c8_rgb5a3, 16, 16),
    PANELS(fmt_npot_rgba8, 12, 6),
    PANELS(fmt_npot_i4, 20, 10),
    PANELS(fmt_npot_cmpr, 12, 12),
    PANELS(lin_cmpr, 128, 64),
    PANELS(lin_c8, 64, 64),
    WINDOW(lin_frac_s, 512, 4),
    WINDOW(lin_frac_t, 4, 256),
    WINDOW(lin_2d, 64, 64),
    WINDOW(wrap_clamp_near, 128, 128),
    WINDOW(wrap_repeat_near, 128, 128),
    WINDOW(wrap_mirror_near, 128, 128),
    WINDOW(wrap_clamp_lin, 128, 128),
    WINDOW(wrap_repeat_lin, 128, 128),
    WINDOW(wrap_mirror_lin, 128, 128),
    WINDOW(lin_npot, 96, 96),
    WINDOW(coord_0, 64, 64),
    WINDOW(coord_1k, 64, 64),
    WINDOW(coord_8k, 64, 64),
    WINDOW(coord_32k, 64, 64),
    WINDOW(coord_60k, 64, 64),
    WINDOW(coord_neg32k, 64, 64),
    WINDOW(coord_persp_32k, 128, 64),
    WINDOW(lod_iso, 32, 192),
    WINDOW(lod_aniso, 32, 192),
    WINDOW(lod_rot, 32, 192),
    WINDOW(lod_fine, 32, 256),
    WINDOW(lod_mip_near, 32, 192),
    WINDOW(lod_lin_mip_near, 32, 192),
    WINDOW(lod_bias, 32, 192),
    WINDOW(lod_persp, 256, 64),
    WINDOW(lod_magmin, 32, 128),
    BYTES(copy_rgba8, 512u, 0),
    BYTES(copy_rgb565, 256u, 0),
    BYTES(copy_rgb5a3, 256u, 0),
    BYTES(copy_r4, 64u, 0),
    BYTES(copy_r8, 128u, 0),
    BYTES(copy_ra4, 128u, 0),
    BYTES(copy_ra8, 256u, 0),
    WINDOW(copy_clear, 20, 10),
    WINDOW(copy_back_rgba8, 40, 8),
    WINDOW(copy_back_rgb565, 40, 8),
    {"copy6_pattern", c_copy6_pattern, X0, Y0, 16, 8, 1, WL_GXCONF_F_RGBA6},
    BYTES(copy6_rgba8, 512u, WL_GXCONF_F_RGBA6),
    BYTES(copy6_rgb5a3, 256u, WL_GXCONF_F_RGBA6),
    BYTES(copy6_ra8, 256u, WL_GXCONF_F_RGBA6),
    BYTES(copy6_ra4, 128u, WL_GXCONF_F_RGBA6),
    // (from here on the console's raw path: what wl/platform's layer cannot set)
    PANELS(fmt_c14x2, 16, 16),
    WINDOW(lod_max1, 32, 192),
    WINDOW(lod_min1, 32, 192),
    WINDOW(lod_minmax, 32, 192),
    WINDOW(lod_edge_iso, 32, 192),
    WINDOW(lod_edge_rot, 32, 192),
    WINDOW(lod_edge_s, 32, 192),
    WINDOW(lod_bias_clamp, 32, 192),
    WINDOW(lod_aniso2, 32, 192),
    WINDOW(lod_aniso4, 32, 192),
    WINDOW(ind_offset, 128, 128),
    WINDOW(ind_matrix, 128, 128),
    WINDOW(ind_replace, 128, 128),
    BYTES(copy_i8_yuv, 128u, 0),
    BYTES(copy_ia8_yuv, 256u, 0),
    BYTES(copy_g8, 128u, 0),
    BYTES(copy_b8, 128u, 0),
    BYTES(copy_rg8, 256u, 0),
    BYTES(copy_gb8, 256u, 0),
    BYTES(copy_box_rgba8, 128u, 0),
    BYTES(copy_box_r8, 32u, 0),
    BYTES(copy6_a8, 128u, WL_GXCONF_F_RGBA6),
    WINDOW(copyz_pattern, 16, 8),
    BYTES(copyz_z24x8, 512u, 0),
    BYTES(copyz_z8m, 128u, 0),
    BYTES(copyz_z8l, 128u, 0),
    BYTES(copyz_z4, 64u, 0),
    BYTES(copyz_z16l, 256u, 0),
    // (GX.pdf 8.4 calls 8- and 16-bit Z copies not legal, Table 8-4 lists them: last but the display copies)
    BYTES(copyz_z8, 128u, 0),
    BYTES(copyz_z16, 256u, 0),
    BYTES(disp_gamma10, 256u, 0),
    BYTES(disp_gamma17, 256u, 0),
    BYTES(disp_gamma22, 256u, 0),
};
#undef PANELS
#undef WINDOW
#undef BYTES

enum { CASE_COUNT = sizeof CASES / sizeof CASES[0] };

unsigned wlt_gxconf_count(void) {
    return CASE_COUNT;
}

const char *wlt_gxconf_name(unsigned i) {
    return i < CASE_COUNT ? CASES[i].name : NULL;
}

// ---- the run (gxconf.c's, the bytes records added) ----------------------------------------------------------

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

// a case's random numbers start from its name (the same whatever the list's order)
static uint32_t name_seed(const char *s) {
    uint32_t h = 2166136261u;

    while (*s != '\0') {
        h = (h ^ (uint8_t)*s++) * 16777619u;
    }
    return h;
}

// sample k of a bytes record: three bytes of the copy (0 past its end) in r, g, b, alpha 0xFF
static uint32_t byte_sample(uint32_t k) {
    uint32_t v = 0, j;

    for (j = 0; j < 3u; j++) {
        uint32_t at = 3u * k + j;

        v = v << 8 | (g_bytes != NULL && at < g_nbytes ? g_bytes[at] : 0u);
    }
    return v << 8 | 0xFFu;
}

static bool write_record(FILE *f, const Case *c, unsigned i, uint32_t flags, uint32_t n, const uint32_t *samples,
                         uint32_t runs) {
    uint32_t head[2 + 8 + 10];
    uint8_t name[32];
    unsigned k;

    memset(head, 0, sizeof head);
    memset(name, 0, sizeof name);
    head[0] = 0x43415345u; // "CASE"
    head[1] = i;
    for (k = 0; k < 32u && c->name[k] != '\0'; k++) {
        name[k] = (uint8_t)c->name[k];
    }
    // (the name's bytes in order, as big-endian words)
    for (k = 0; k < 8u; k++) {
        head[2 + k] = (uint32_t)name[4 * k] << 24 | (uint32_t)name[4 * k + 1] << 16 | (uint32_t)name[4 * k + 2] << 8 |
                      name[4 * k + 3];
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
    return write_words(f, head, 20) && write_words(f, samples, 3u * (size_t)runs) && fflush(f) == 0;
}

int wlt_gxconf_run(const char *path, unsigned platform, unsigned first, unsigned count, WlGxConfLog log, void *user) {
    FILE *f = NULL;
    uint32_t *samples = NULL;
    unsigned i, run = 0;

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
    if (g_arena == NULL) {
        g_arena = aligned_alloc(32, ARENA);
    }
    samples = malloc((size_t)640u * FULL_H * 3u * sizeof *samples);
    if (samples == NULL || g_arena == NULL) {
        say(log, user, "GXCONF no memory");
        if (f != NULL) {
            fclose(f);
        }
        free(samples);
        return -1;
    }
    for (i = first; i < CASE_COUNT && i - first < count; i++) {
        const Case *c = &CASES[i];
        bool bytes = (c->flags & WLT_GXTEX_F_BYTES) != 0, rgba6 = (c->flags & WL_GXCONF_F_RGBA6) != 0;
        uint32_t cw = (c->w + c->step - 1u) / c->step, ch = (c->h + c->step - 1u) / c->step, n = cw * ch;
        uint32_t covered = 0, zmin = 0xFFFFFFu, zmax = 0, hash = 2166136261u, x, y, flags, runs = 0;
        bool synced;

        say(log, user, "GXCONF case %u %s", i, c->name);
        g_used = 0;
        g_bytes = NULL;
        g_nbytes = 0;
        g_seed = name_seed(c->name);
        wl_gx_set_efb_alpha(rgba6);
        wl_gx_begin_frame(CLEAR_RGBA);
        wl_gx_direct_texture_invalidate();
        c->draw();
        synced = wl_gx_sync();
        if (bytes && g_bytes != NULL) {
            wl_gpu_buffer_invalidate(g_bytes, (g_nbytes + 31u) & ~31u);
        }
        for (y = 0; y < ch; y++) {
            for (x = 0; x < cw; x++) {
                int px = (int)(c->x + x * c->step), py = (int)(c->y + y * c->step);
                uint32_t rgba, z;

                if (bytes) {
                    rgba = byte_sample(y * cw + x);
                    z = 0;
                } else {
                    rgba = wl_gx_peek_rgba(px, py);
                    z = wl_gx_peek_z(px, py) & 0xFFFFFFu;
                }
                // (runs of equal samples: count, colour, depth)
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
        flags = (rgba6 ? WL_GXCONF_F_RGBA6 : 0u) | (synced ? 0u : WL_GXCONF_F_TIMEOUT) | (bytes ? WLT_GXTEX_F_BYTES : 0u);
        if (bytes) {
            say(log, user, "GXCONF %u %s: %u bytes, hash %08x%s", i, c->name, (unsigned)g_nbytes, (unsigned)hash,
                synced ? "" : ", GPU TIMEOUT");
        } else {
            say(log, user, "GXCONF %u %s: %u of %u drawn, depth %06x..%06x, hash %08x%s", i, c->name,
                (unsigned)covered, (unsigned)n, (unsigned)(covered != 0u ? zmin : 0u), (unsigned)zmax, (unsigned)hash,
                synced ? "" : ", GPU TIMEOUT");
        }
        if (f != NULL && !write_record(f, c, i, flags, n, samples, runs)) {
            say(log, user, "GXCONF write failed at case %u", i);
            fclose(f);
            free(samples);
            wl_gx_set_efb_alpha(false);
            return -1;
        }
        run++;
    }
    wl_gx_set_efb_alpha(false);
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
