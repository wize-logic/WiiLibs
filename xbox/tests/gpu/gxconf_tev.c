// SPDX-License-Identifier: MIT
// GX's pixel pipeline against wl/gxsoft's (gxconf_tev.h): the cases, each a function drawing its slots through the
// direct layer (the orthographic projection nv2a_gx gives a screen-space draw, F32 positions, the 256 x 256 sweep
// texture on map 0 at coordinate 0), and the run that reads each case's window of the EFB back into gxconf.h's
// file. The numbers sent are made with single-precision products and sums only (-ffp-contract=off on every
// target), so the console and the host send the same bits.
#include "xbox/tests/gpu/gxconf.h"
#include "xbox/tests/gpu/gxconf_tev.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/codec/gx_tex.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/platform.h"
#include "wl/platform/tev.h"
#include "xbox/gpu/nv2a_gx.h"

enum {
    VIEW_W = 640,
    VIEW_H = 480,
    SWEEP = 256,  // the sweep texture: texel (x, y) is (x, y, 255 - x, 255 - y)
    SLOT_W = 256, // a slot's width; two to a row
    WIN_W = 512,
    MAX_H = 448   // (the shortest EFB a video mode gives)
};

#define CLEAR_RGBA 0x200818FFu
#define CLEAR_Z 0xFFFFFFu

// what a case's peeks read as alpha (wl_gx_peek_alpha)
enum { PEEK_DEFAULT = 0, PEEK_FF, PEEK_00, PEEK_EFB };

typedef struct Case {
    const char *name;
    void (*draw)(void);
    uint8_t slot_h;  // lines a slot
    uint8_t slots;   // slots drawn (two to a row; a wide case's one to a row, 512 wide)
    bool wide;
    bool rgba6;      // the EFB RGBA6_Z24 (else RGB8_Z24)
    uint8_t peek;    // PEEK_*
} Case;

static WlGxTexObj g_sweep;
static void *g_sweep_image;
static WlTevProgram g_p;
static unsigned g_slot_h;
static bool g_wide;
static uint32_t g_colour0 = 0xFFFFFFFFu, g_colour1 = 0xFFFFFFFFu;
static unsigned g_colours = 1;
static const char *g_case_name = "";
static bool g_labels;
static WlGxConfLog g_log;
static void *g_log_user;

void wlt_gxconf_tev_labels(bool on) {
    g_labels = on;
}

// ---- the names said in the labels --------------------------------------------------------------------

static const char *const OP_NAME[16] = {"add", "sub", "?", "?", "?", "?", "?", "?",
                                        "r8_gt", "r8_eq", "gr16_gt", "gr16_eq", "bgr24_gt", "bgr24_eq", "rgb8_gt",
                                        "rgb8_eq"};
static const char *const BIAS_NAME[3] = {"0", "+1/2", "-1/2"};
static const char *const SCALE_NAME[4] = {"x1", "x2", "x4", "/2"};
static const char *const CMP_NAME[8] = {"never", "less", "equal", "lequal", "greater", "nequal", "gequal", "always"};
static const char *const AOP_NAME[4] = {"and", "or", "xor", "xnor"};
static const char *const LO_NAME[16] = {"clear", "and", "revand", "copy", "invand", "noop", "xor", "or",
                                        "nor", "equiv", "inv", "revor", "invcopy", "invor", "nand", "set"};
static const char *const BL_NAME[8] = {"zero", "one", "otherclr", "invotherclr", "srcalpha", "invsrcalpha",
                                       "dstalpha", "invdstalpha"};
static const char *const FOG_NAME[16] = {"none", "?", "persp_lin", "?", "persp_exp", "persp_exp2", "persp_revexp",
                                         "persp_revexp2", "?", "?", "ortho_lin", "?", "ortho_exp", "ortho_exp2",
                                         "ortho_revexp", "ortho_revexp2"};

// ---- the slots ----------------------------------------------------------------------------------------

static unsigned slot_x(unsigned i) {
    return g_wide ? 0u : (i & 1u) * SLOT_W;
}

static unsigned slot_y(unsigned i) {
    return (g_wide ? i : i >> 1) * g_slot_h;
}

static void label(unsigned i, const uint8_t *rows, unsigned n, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void label(unsigned i, const uint8_t *rows, unsigned n, const char *fmt, ...) {
    char line[512], *at;
    size_t left;
    unsigned r;
    va_list ap;
    int k;

    if (!g_labels || g_log == NULL) {
        return;
    }
    k = snprintf(line, sizeof line, "GXTEV SLOT %s %u %u %u %u %u ", g_case_name, i, slot_x(i), slot_y(i),
                 g_wide ? (unsigned)WIN_W : (unsigned)SLOT_W, g_slot_h);
    at = line + k;
    left = sizeof line - (size_t)k;
    if (rows == NULL || n == 0u) {
        k = snprintf(at, left, "-");
        at += k;
        left -= (size_t)k;
    }
    for (r = 0; rows != NULL && r < n && left > 8u; r++) {
        k = snprintf(at, left, r == 0u ? "%u" : ",%u", (unsigned)rows[r]);
        at += k;
        left -= (size_t)k;
    }
    k = snprintf(at, left, " | ");
    at += k;
    left -= (size_t)k;
    va_start(ap, fmt);
    vsnprintf(at, left, fmt, ap);
    va_end(ap);
    g_log(g_log_user, line);
}

// a screen-space quad (x0, y0)-(x1, y1), its depth d0 at x0 and d1 at x1, texture coordinates (s0, t)-(s1, t)
static void quad(float x0, float y0, float x1, float y1, float d0, float d1, float s0, float s1, float t) {
    WlGxDirectVertex v[6];
    const float px[6] = {x0, x1, x1, x0, x1, x0}, py[6] = {y0, y0, y1, y0, y1, y1};
    unsigned k;

    memset(v, 0, sizeof v);
    for (k = 0; k < 6; k++) {
        bool right = px[k] == x1;

        v[k].position[0] = px[k];
        v[k].position[1] = py[k];
        v[k].position[2] = (right ? d1 : d0) - 1.0f;
        v[k].color[0][0] = (uint8_t)(g_colour0 >> 24);
        v[k].color[0][1] = (uint8_t)(g_colour0 >> 16);
        v[k].color[0][2] = (uint8_t)(g_colour0 >> 8);
        v[k].color[0][3] = (uint8_t)g_colour0;
        v[k].color[1][0] = (uint8_t)(g_colour1 >> 24);
        v[k].color[1][1] = (uint8_t)(g_colour1 >> 16);
        v[k].color[1][2] = (uint8_t)(g_colour1 >> 8);
        v[k].color[1][3] = (uint8_t)g_colour1;
        v[k].texcoord[0][0] = right ? s1 : s0;
        v[k].texcoord[0][1] = t;
    }
    wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, v, 6);
}

// slot i's lines: line r reads texel row rows[r], pixel column x texel column x (a quarter texel in, whatever
// point of the pixel GX samples at), at depth d
static void rows_at(unsigned i, const uint8_t *rows, unsigned n, float d) {
    float x = (float)slot_x(i), y = (float)slot_y(i), w = g_wide ? (float)WIN_W : (float)SLOT_W;
    unsigned r;

    for (r = 0; r < n && r < g_slot_h; r++) {
        quad(x, y + (float)r, x + w, y + (float)r + 1.0f, d, d, 0.25f / (float)SWEEP, (w + 0.25f) / (float)SWEEP,
             ((float)rows[r] + 0.5f) / (float)SWEEP);
    }
}

static void rows(unsigned i, const uint8_t *rows_, unsigned n) {
    rows_at(i, rows_, n, 0.5f);
}

// slot i whole, at depth d0 on its left and d1 on its right, from x0 to x1 of it
static void span(unsigned i, unsigned x0, unsigned x1, float d0, float d1) {
    float x = (float)slot_x(i), y = (float)slot_y(i);

    quad(x + (float)x0, y, x + (float)x1, y + (float)g_slot_h, d0, d1, 0.25f / (float)SWEEP,
         0.25f / (float)SWEEP, 0.5f / (float)SWEEP);
}

static void whole(unsigned i, float d) {
    span(i, 0, g_wide ? WIN_W : SLOT_W, d, d);
}

// the value lists of the lines
static const uint8_t V16[16] = {0, 1, 2, 3, 63, 64, 96, 127, 128, 129, 160, 191, 192, 253, 254, 255};
static const uint8_t V8[8] = {0, 1, 64, 127, 128, 191, 254, 255};

// ---- the state ------------------------------------------------------------------------------------------

static void layout(unsigned colours) {
    WlGxDirectLayout l;

    memset(&l, 0, sizeof l);
    l.colors = (uint8_t)colours;
    l.texcoords = 1;
    wl_gx_direct_layout(&l);
    g_colours = colours;
}

// the pixel engine as GXInit leaves it but for the depth (no compare, no update) and the blend (none)
static void pe_reset(void) {
    wl_gx_direct_blend_ex(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO, WL_GX_LO_CLEAR);
    wl_gx_direct_zmode(false, WL_GX_ALWAYS, false);
    wl_gx_direct_zcompare_early(true);
    wl_gx_direct_alpha_compare_ex(WL_GX_ALWAYS, 0, WL_GX_AOP_AND, WL_GX_ALWAYS, 0);
    wl_gx_direct_color_update(true, true);
    wl_gx_direct_dither(true);
    wl_gx_direct_dst_alpha(false, 0);
    wl_gx_direct_fog(NULL);
}

static void orthographic(void) {
    float m[4][4];

    wl_nv2a_gx_projection_matrix(false, false, 0.0f, 0.0f, 0.0f, (float)VIEW_W, (float)VIEW_H, m);
    wl_gx_direct_projection((const float (*)[4])m, true);
}

// near 0.1, far 1000 (Direct3D's z = f / (f - n) (1 - n / w)), as gxconf.c's cases load
#define FIT_A (1000.0f / (1000.0f - 0.1f))
#define FIT_B (-(1000.0f / (1000.0f - 0.1f)) * 0.1f)

static void perspective(float m[4][4]) {
    wl_nv2a_gx_projection_matrix(true, false, FIT_A, FIT_B, 0.0f, (float)VIEW_W, (float)VIEW_H, m);
    wl_gx_direct_projection((const float (*)[4])m, false);
}

static void setup(void) {
    wl_gx_direct_begin();
    wl_gx_direct_viewport(0.0f, 0.0f, (float)VIEW_W, (float)VIEW_H);
    wl_gx_direct_scissor(0, 0, VIEW_W, VIEW_H);
    wl_gx_direct_cull(WL_GX_CULL_NONE);
    layout(1);
    wl_gx_direct_texture(0, &g_sweep, NULL, NULL);
    orthographic();
    pe_reset();
    g_colour0 = g_colour1 = 0xFFFFFFFFu;
}

// ---- TEV programs -----------------------------------------------------------------------------------------

static void tev_new(void) {
    wl_tev_program_init(&g_p);
}

// a stage reading the sweep through swap table `swap` (tex) and colour channel `channel` (WL_TEV_NONE: none),
// both halves 0 into PREV until set
static WlTevStage *stage(bool tex, uint8_t swap, uint8_t channel) {
    WlTevStage *s = wl_tev_add_stage(&g_p);

    wl_tev_stage_order(s, tex ? 0u : WL_TEV_NONE, tex ? 0u : WL_TEV_NONE, channel);
    s->tex_swap = tex ? swap : 0u;
    wl_tev_stage_color(s, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_ADD,
                       WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
    wl_tev_stage_alpha(s, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_ADD,
                       WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
    return s;
}

static void colour(WlTevStage *s, uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t op, uint8_t bias, uint8_t scale,
                   bool clamp, uint8_t dest) {
    wl_tev_stage_color(s, a, b, c, d, op, bias, scale, clamp, dest);
}

static void alpha(WlTevStage *s, uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t op, uint8_t bias, uint8_t scale,
                  bool clamp, uint8_t dest) {
    wl_tev_stage_alpha(s, a, b, c, d, op, bias, scale, clamp, dest);
}

// d alone (a, b, c 0) into dest
static void colour_d(WlTevStage *s, uint8_t d, bool clamp, uint8_t dest) {
    colour(s, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, d, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, clamp,
           dest);
}

static void alpha_d(WlTevStage *s, uint8_t d, bool clamp, uint8_t dest) {
    alpha(s, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, d, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, clamp,
          dest);
}

// a last stage showing PREV's alpha in the three colour channels (unclamped: as the alpha is)
static void alpha_shown(void) {
    WlTevStage *s = stage(false, 0, WL_TEV_NONE);

    colour_d(s, WL_TEV_CC_APREV, false, WL_TEV_PREV);
    alpha_d(s, WL_TEV_CA_APREV, false, WL_TEV_PREV);
}

static void konst(unsigned k, uint32_t rgba) {
    g_p.konst[k] = rgba;
    g_p.konst_mask = (uint8_t)(g_p.konst_mask | 1u << k);
}

static void tev_go(void) {
    wl_tev_apply_unchecked(&g_p);
}

static const uint8_t SWAP_R = WL_TEV_SWAP_R, SWAP_G = WL_TEV_SWAP_G, SWAP_B = WL_TEV_SWAP_B, SWAP_A = WL_TEV_SWAP_A;

// ---- the cases: the TEV ---------------------------------------------------------------------------------------

// the alpha a peek reads when nothing chose it (GXInit's GXPokeAlphaRead is GX_READ_FF: man GXInit); the host
// reads the EFB's own. RGBA6, undithered: the alpha x, then 255 - x
static void c_peek_alpha(void) {
    unsigned i;

    setup();
    wl_gx_direct_dither(false);
    for (i = 0; i < 2u; i++) {
        tev_new();
        wl_tev_set_swap(&g_p, 1, SWAP_R, SWAP_G, SWAP_B, i == 0u ? SWAP_R : SWAP_B);
        {
            WlTevStage *s = stage(true, 1, WL_TEV_NONE);

            colour_d(s, WL_TEV_CC_TEXC, true, WL_TEV_PREV);
            alpha_d(s, WL_TEV_CA_TEXA, true, WL_TEV_PREV);
        }
        tev_go();
        rows(i, V8, 8);
        label(i, V8, 8, "rgba6 undithered: colour (x, row, 255-x), alpha %s", i == 0u ? "x" : "255-x");
    }
}

// the lerp: a = x, b = konst (0, 255, 77), c = the line's value, d = (0, 128, 200); each op, bias and scale,
// clamped (slots 0-23) and not (24-47)
static void c_tev_lerp(void) {
    unsigned i;

    setup();
    for (i = 0; i < 48u; i++) {
        bool clamp = i < 24u;
        unsigned r = i % 24u, op = r / 12u, bias = (r / 4u) % 3u, scale = r % 4u;
        WlTevStage *s;

        tev_new();
        konst(0, 0x00FF4D00u);
        wl_tev_preload(&g_p, WL_TEV_REG1, 0x0080C800u);
        s = stage(true, 1, WL_TEV_NONE); // (x, x, x)
        colour_d(s, WL_TEV_CC_TEXC, true, WL_TEV_REG0);
        s = stage(true, 2, WL_TEV_NONE); // (row, row, row)
        s->kcsel = wl_tev_kcsel(0, WL_TEV_K_RGB);
        colour(s, WL_TEV_CC_C0, WL_TEV_CC_KONST, WL_TEV_CC_TEXC, WL_TEV_CC_C1, (uint8_t)op, (uint8_t)bias,
               (uint8_t)scale, clamp, WL_TEV_PREV);
        tev_go();
        rows(i, V16, 16);
        label(i, V16, 16, "colour lerp a=x b=(0,255,77) c=row d=(0,128,200) %s bias %s scale %s clamp %u",
              OP_NAME[op], BIAS_NAME[bias], SCALE_NAME[scale], clamp ? 1u : 0u);
    }
}

// the lerp's other inputs swept: b = x (0-23), c = x (24-47), and the constants ONE and HALF as inputs (48-55)
static void c_tev_lerp_bc(void) {
    unsigned i;

    setup();
    for (i = 0; i < 56u; i++) {
        unsigned r = i % 24u, op = r / 12u, bias = (r / 4u) % 3u, scale = r % 4u;
        WlTevStage *s;

        tev_new();
        if (i < 24u) {
            konst(0, 0x00FF4D00u);
            wl_tev_preload(&g_p, WL_TEV_REG1, 0x0080C800u);
            s = stage(true, 1, WL_TEV_NONE);
            colour_d(s, WL_TEV_CC_TEXC, true, WL_TEV_REG0);
            s = stage(true, 2, WL_TEV_NONE);
            s->kcsel = wl_tev_kcsel(0, WL_TEV_K_RGB);
            colour(s, WL_TEV_CC_KONST, WL_TEV_CC_C0, WL_TEV_CC_TEXC, WL_TEV_CC_C1, (uint8_t)op, (uint8_t)bias,
                   (uint8_t)scale, true, WL_TEV_PREV);
            label(i, V16, 16, "colour lerp a=(0,255,77) b=x c=row d=(0,128,200) %s bias %s scale %s clamp 1",
                  OP_NAME[op], BIAS_NAME[bias], SCALE_NAME[scale]);
        } else if (i < 48u) {
            konst(0, 0xFF00DC00u);
            wl_tev_preload(&g_p, WL_TEV_REG1, 0x00FF1E00u);
            s = stage(true, 2, WL_TEV_NONE);
            colour_d(s, WL_TEV_CC_TEXC, true, WL_TEV_REG0);
            s = stage(true, 1, WL_TEV_NONE);
            s->kcsel = wl_tev_kcsel(0, WL_TEV_K_RGB);
            colour(s, WL_TEV_CC_C1, WL_TEV_CC_KONST, WL_TEV_CC_TEXC, WL_TEV_CC_C0, (uint8_t)op, (uint8_t)bias,
                   (uint8_t)scale, true, WL_TEV_PREV);
            label(i, V16, 16, "colour lerp a=(0,255,30) b=(255,0,220) c=x d=row %s bias %s scale %s clamp 1",
                  OP_NAME[op], BIAS_NAME[bias], SCALE_NAME[scale]);
        } else {
            static const uint8_t in[8][3] = {
                {WL_TEV_CC_ONE, WL_TEV_CC_ZERO, WL_TEV_CC_TEXC}, {WL_TEV_CC_ZERO, WL_TEV_CC_ONE, WL_TEV_CC_TEXC},
                {WL_TEV_CC_HALF, WL_TEV_CC_ZERO, WL_TEV_CC_TEXC}, {WL_TEV_CC_ZERO, WL_TEV_CC_HALF, WL_TEV_CC_TEXC},
                {WL_TEV_CC_TEXC, WL_TEV_CC_ZERO, WL_TEV_CC_HALF}, {WL_TEV_CC_ZERO, WL_TEV_CC_TEXC, WL_TEV_CC_HALF},
                {WL_TEV_CC_TEXC, WL_TEV_CC_ZERO, WL_TEV_CC_ONE}, {WL_TEV_CC_ZERO, WL_TEV_CC_TEXC, WL_TEV_CC_ONE}};
            static const char *const nm[8] = {"a=1 b=0 c=x", "a=0 b=1 c=x", "a=1/2 b=0 c=x", "a=0 b=1/2 c=x",
                                              "a=x b=0 c=1/2", "a=0 b=x c=1/2", "a=x b=0 c=1", "a=0 b=x c=1"};
            unsigned k = i - 48u;

            s = stage(true, 1, WL_TEV_NONE);
            colour(s, in[k][0], in[k][1], in[k][2], WL_TEV_CC_ZERO, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true,
                   WL_TEV_PREV);
            label(i, V16, 16, "colour lerp %s d=0 (ONE 255, HALF 128)", nm[k]);
        }
        tev_go();
        rows(i, V16, 16);
    }
}

// the registers' 11 signed bits: a first stage's out-of-range value (unclamped: 4x, (x - 128) 4, 2x + 128,
// 4x + 512 of the texel (x, row, 255 - x)) read by the next as a, b, c or d, that one clamped or not (0-31); the
// first stage alone into the pixel engine, unclamped (32-35) and clamped (36-39); the alpha half's (40-47:
// a or d, shown); a compare's c and d out of range (48-55)
static const struct {
    uint8_t bias, scale;
    const char *what;
} WIDE[4] = {{WL_TEV_BIAS_ZERO, WL_TEV_SCALE_4, "4v"},
             {WL_TEV_BIAS_SUBHALF, WL_TEV_SCALE_4, "4(v-128)"},
             {WL_TEV_BIAS_ADDHALF, WL_TEV_SCALE_2, "2(v+128)"},
             {WL_TEV_BIAS_ADDHALF, WL_TEV_SCALE_4, "4(v+128)"}};

static void c_tev_regs(void) {
    static const char *const pos[4] = {"a (b=c=d=0)", "b (a=0 c=1 d=0)", "c (a=0 b=1 d=0)", "d (a=b=c=0)"};
    unsigned i;

    setup();
    for (i = 0; i < 56u; i++) {
        WlTevStage *s;

        tev_new();
        if (i < 32u) {
            unsigned v = i / 8u, p = (i / 2u) % 4u;
            bool clamp = (i & 1u) == 0u;
            uint8_t in[4] = {WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO};

            s = stage(true, 0, WL_TEV_NONE);
            colour(s, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_TEXC, WL_TEV_ADD, WIDE[v].bias,
                   WIDE[v].scale, false, WL_TEV_REG0);
            if (p == 1u || p == 2u) {
                in[p == 1u ? 2 : 1] = WL_TEV_CC_ONE;
            }
            in[p] = WL_TEV_CC_C0;
            s = stage(false, 0, WL_TEV_NONE);
            colour(s, in[0], in[1], in[2], in[3], WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, clamp, WL_TEV_PREV);
            label(i, V16, 16, "stage0 REG0=%s of (x,row,255-x) unclamped; stage1 reads it as %s clamp %u",
                  WIDE[v].what, pos[p], clamp ? 1u : 0u);
        } else if (i < 40u) {
            unsigned v = (i - 32u) % 4u;
            bool clamp = i >= 36u;

            s = stage(true, 0, WL_TEV_NONE);
            colour(s, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_TEXC, WL_TEV_ADD, WIDE[v].bias,
                   WIDE[v].scale, clamp, WL_TEV_PREV);
            label(i, V16, 16, "one stage PREV=%s of (x,row,255-x) clamp %u into the pixel engine", WIDE[v].what,
                  clamp ? 1u : 0u);
        } else if (i < 48u) {
            unsigned v = (i - 40u) % 4u, p = (i - 40u) / 4u;

            s = stage(true, 0, WL_TEV_NONE); // (alpha 255 - row)
            alpha(s, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_TEXA, WL_TEV_ADD, WIDE[v].bias,
                  WIDE[v].scale, false, WL_TEV_REG0);
            s = stage(false, 0, WL_TEV_NONE);
            if (p == 0u) {
                alpha(s, WL_TEV_CA_A0, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_ADD, WL_TEV_BIAS_ZERO,
                      WL_TEV_SCALE_1, false, WL_TEV_PREV);
            } else {
                alpha_d(s, WL_TEV_CA_A0, false, WL_TEV_PREV);
            }
            alpha_shown();
            label(i, V16, 16, "alpha: stage0 A0=%s of 255-row unclamped; stage1 reads it as %s unclamped; shown",
                  WIDE[v].what, p == 0u ? "a" : "d");
        } else {
            static const uint8_t ops[4] = {WL_TEV_COMP_RGB8_GT, WL_TEV_COMP_RGB8_EQ, WL_TEV_COMP_R8_GT,
                                           WL_TEV_COMP_BGR24_GT};
            unsigned k = (i - 48u) / 2u;
            bool clamp = (i & 1u) == 0u;

            konst(0, 0x80808000u);
            wl_tev_preload(&g_p, WL_TEV_REG1, 0x6400C800u);
            s = stage(true, 1, WL_TEV_NONE);
            colour(s, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_TEXC, WL_TEV_ADD, WL_TEV_BIAS_ZERO,
                   WL_TEV_SCALE_4, false, WL_TEV_REG0);
            s = stage(true, 0, WL_TEV_NONE);
            s->kcsel = wl_tev_kcsel(0, WL_TEV_K_RGB);
            colour(s, WL_TEV_CC_TEXC, WL_TEV_CC_KONST, WL_TEV_CC_C0, WL_TEV_CC_C1, ops[k], WL_TEV_BIAS_ZERO,
                   WL_TEV_SCALE_1, clamp, WL_TEV_PREV);
            label(i, V16, 16, "%s a=(x,row,255-x) b=(128,128,128) c=REG0=4x unclamped d=(100,0,200) clamp %u",
                  OP_NAME[ops[k]], clamp ? 1u : 0u);
        }
        tev_go();
        rows(i, V16, 16);
    }
}

// the colour compares: a = (x, row, 255 - x), b = konst, c = (200, 100, 50), d = (10, 20, 30); each op against
// seven konsts
static void c_tev_cmp(void) {
    static const uint32_t k[7] = {0x80808000u, 0x00000000u, 0xFFFFFF00u, 0x4081BF00u,
                                  0x7F408000u, 0xC8003700u, 0x01FE0200u};
    unsigned i;

    setup();
    for (i = 0; i < 56u; i++) {
        uint8_t op = (uint8_t)(WL_TEV_COMP_R8_GT + i / 7u);
        WlTevStage *s;

        tev_new();
        konst(0, k[i % 7u]);
        wl_tev_preload(&g_p, WL_TEV_REG2, 0xC8643200u);
        wl_tev_preload(&g_p, WL_TEV_REG1, 0x0A141E00u);
        s = stage(true, 0, WL_TEV_NONE);
        s->kcsel = wl_tev_kcsel(0, WL_TEV_K_RGB);
        colour(s, WL_TEV_CC_TEXC, WL_TEV_CC_KONST, WL_TEV_CC_C2, WL_TEV_CC_C1, op, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1,
               true, WL_TEV_PREV);
        tev_go();
        rows(i, V16, 16);
        label(i, V16, 16, "%s a=(x,row,255-x) b=(%u,%u,%u) c=(200,100,50) d=(10,20,30)", OP_NAME[op],
              (unsigned)(k[i % 7u] >> 24), (unsigned)(k[i % 7u] >> 16) & 0xFFu, (unsigned)(k[i % 7u] >> 8) & 0xFFu);
    }
}

// the alpha half, shown in the colour: a = x, b = konst alpha 200, c = the line's value, d = 40; each op, bias and
// scale, clamped (0-23) and not (24-47); the alpha compares A8 GT and EQ against four konsts (48-55)
static void c_tev_alpha(void) {
    static const uint8_t kc[4] = {0, 128, 255, 77};
    unsigned i;

    setup();
    for (i = 0; i < 56u; i++) {
        bool clamp = i < 24u || i >= 48u;
        unsigned r = i % 24u, op = r / 12u, bias = (r / 4u) % 3u, scale = r % 4u;
        WlTevStage *s;

        tev_new();
        wl_tev_set_swap(&g_p, 1, SWAP_G, SWAP_G, SWAP_G, SWAP_G);
        wl_tev_set_swap(&g_p, 2, SWAP_R, SWAP_R, SWAP_R, SWAP_R);
        wl_tev_preload(&g_p, WL_TEV_REG1, 0x00000028u);
        konst(0, i < 48u ? 0x000000C8u : kc[(i - 48u) % 4u]);
        s = stage(true, 1, WL_TEV_NONE); // (alpha: the line's value)
        alpha_d(s, WL_TEV_CA_TEXA, true, WL_TEV_REG0);
        s = stage(true, 2, WL_TEV_NONE); // (alpha: x)
        s->kasel = wl_tev_kasel(0, WL_TEV_K_A);
        if (i < 48u) {
            alpha(s, WL_TEV_CA_TEXA, WL_TEV_CA_KONST, WL_TEV_CA_A0, WL_TEV_CA_A1, (uint8_t)op, (uint8_t)bias,
                  (uint8_t)scale, clamp, WL_TEV_PREV);
            label(i, V16, 16, "alpha lerp a=x b=200 c=row d=40 %s bias %s scale %s clamp %u; shown", OP_NAME[op],
                  BIAS_NAME[bias], SCALE_NAME[scale], clamp ? 1u : 0u);
        } else {
            uint8_t cop = i < 52u ? WL_TEV_COMP_A8_GT : WL_TEV_COMP_A8_EQ;

            alpha(s, WL_TEV_CA_TEXA, WL_TEV_CA_KONST, WL_TEV_CA_A0, WL_TEV_CA_A1, cop, WL_TEV_BIAS_ZERO,
                  WL_TEV_SCALE_1, true, WL_TEV_PREV);
            label(i, V16, 16, "alpha %s a=x b=%u c=row d=40; shown", i < 52u ? "a8_gt" : "a8_eq",
                  (unsigned)kc[(i - 48u) % 4u]);
        }
        alpha_shown();
        tev_go();
        rows(i, V16, 16);
    }
}

// the konst selections (the fractions, each konst's rgb and channels, for the colour and the alpha), the colour
// registers as preloaded, ONE and HALF, the channel COLORZERO
static void c_tev_konst(void) {
    static const uint32_t K[4] = {0x12345678u, 0x9ABCDEF0u, 0x0180FF7Fu, 0xFE810033u};
    static const uint32_t PRE[3] = {0x11223344u, 0x55667788u, 0x99AABBCCu};
    unsigned i, k;

    setup();
    for (i = 0; i < 64u; i++) {
        WlTevStage *s;

        tev_new();
        for (k = 0; k < 4u; k++) {
            konst(k, K[k]);
        }
        for (k = 0; k < 3u; k++) {
            wl_tev_preload(&g_p, (uint8_t)(WL_TEV_REG0 + k), PRE[k]);
        }
        s = stage(false, 0, i >= 62u ? WL_TEV_CH_ZERO : WL_TEV_NONE);
        if (i < 28u) {
            uint8_t sel = (uint8_t)(i < 8u ? i : i < 12u ? 0x0Cu + (i - 8u) : 0x10u + (i - 12u));

            s->kcsel = sel;
            colour_d(s, WL_TEV_CC_KONST, true, WL_TEV_PREV);
            label(i, NULL, 0, "colour d=KONST kcsel 0x%02x (K0 %08x K1 %08x K2 %08x K3 %08x)", (unsigned)sel,
                  (unsigned)K[0], (unsigned)K[1], (unsigned)K[2], (unsigned)K[3]);
        } else if (i < 52u) {
            uint8_t sel = (uint8_t)(i < 36u ? i - 28u : 0x10u + (i - 36u));

            s->kasel = sel;
            alpha_d(s, WL_TEV_CA_KONST, true, WL_TEV_PREV);
            alpha_shown();
            label(i, NULL, 0, "alpha d=KONST kasel 0x%02x; shown", (unsigned)sel);
        } else if (i < 55u) {
            colour_d(s, (uint8_t)(WL_TEV_CC_C0 + 2u * (i - 52u)), true, WL_TEV_PREV);
            label(i, NULL, 0, "colour d=C%u (preloaded %08x)", i - 52u, (unsigned)PRE[i - 52u]);
        } else if (i < 58u) {
            alpha_d(s, (uint8_t)(WL_TEV_CA_A0 + (i - 55u)), true, WL_TEV_PREV);
            alpha_shown();
            label(i, NULL, 0, "alpha d=A%u (preloaded %08x); shown", i - 55u, (unsigned)PRE[i - 55u]);
        } else if (i == 58u) {
            colour_d(s, WL_TEV_CC_ONE, true, WL_TEV_PREV);
            label(i, NULL, 0, "colour d=ONE");
        } else if (i == 59u) {
            colour_d(s, WL_TEV_CC_HALF, true, WL_TEV_PREV);
            label(i, NULL, 0, "colour d=HALF");
        } else if (i == 60u) {
            colour(s, WL_TEV_CC_ONE, WL_TEV_CC_ZERO, WL_TEV_CC_HALF, WL_TEV_CC_ZERO, WL_TEV_ADD, WL_TEV_BIAS_ZERO,
                   WL_TEV_SCALE_1, true, WL_TEV_PREV);
            label(i, NULL, 0, "colour a=ONE b=0 c=HALF d=0");
        } else if (i == 61u) {
            s->kcsel = WL_TEV_KSEL_1_2;
            colour(s, WL_TEV_CC_ZERO, WL_TEV_CC_ONE, WL_TEV_CC_KONST, WL_TEV_CC_ZERO, WL_TEV_ADD, WL_TEV_BIAS_ZERO,
                   WL_TEV_SCALE_1, true, WL_TEV_PREV);
            label(i, NULL, 0, "colour a=0 b=ONE c=KONST(1/2) d=0");
        } else if (i == 62u) {
            colour_d(s, WL_TEV_CC_RASC, true, WL_TEV_PREV);
            label(i, NULL, 0, "colour d=RASC of COLORZERO");
        } else {
            alpha_d(s, WL_TEV_CA_RASA, true, WL_TEV_PREV);
            alpha_shown();
            label(i, NULL, 0, "alpha d=RASA of COLORZERO; shown");
        }
        tev_go();
        whole(i, 0.5f);
    }
}

// sixteen swaps (r, g, b, a: the source channel of each)
static const uint8_t PERM[16][4] = {{0, 1, 2, 3}, {2, 1, 0, 3}, {1, 2, 0, 3}, {2, 0, 1, 3}, {3, 3, 3, 3}, {0, 0, 0, 0},
                                    {1, 1, 1, 2}, {2, 2, 2, 1}, {3, 2, 1, 0}, {1, 0, 3, 2}, {0, 1, 2, 0}, {3, 0, 1, 2},
                                    {2, 3, 0, 1}, {1, 3, 2, 0}, {0, 3, 3, 1}, {3, 1, 0, 2}};

// four tables, `perm`'s in table `table` and others elsewhere
static void swaps(unsigned table, unsigned perm) {
    unsigned t;

    for (t = 0; t < 4u; t++) {
        const uint8_t *p = PERM[t == table ? perm : (perm + 5u + 4u * t) % 16u];

        wl_tev_set_swap(&g_p, t, p[0], p[1], p[2], p[3]);
    }
}

// the swap tables on the texel (0-31: each of the sixteen in one of the four tables, colour then alpha) and on
// the rasterized colour (32-47), flat vertex colours as GX rasterizes them (48-59), colour 1 (60-62), a stage
// swapping both (63)
static void c_tev_swap(void) {
    static const uint32_t flat[8] = {0x00000000u, 0x01010101u, 0x7F7F7F7Fu, 0x80808080u,
                                     0xFEFEFEFEu, 0xFFFFFFFFu, 0x12345678u, 0xEDCBA987u};
    unsigned i;

    setup();
    for (i = 0; i < 64u; i++) {
        WlTevStage *s;

        tev_new();
        g_colour0 = 0x1080F047u;
        g_colour1 = 0xFFFFFFFFu;
        if (g_colours != 1u) {
            layout(1);
        }
        if (i < 32u) {
            unsigned perm = i / 2u, table = perm % 4u;

            swaps(table, perm);
            s = stage(true, (uint8_t)table, WL_TEV_NONE);
            if ((i & 1u) == 0u) {
                colour_d(s, WL_TEV_CC_TEXC, true, WL_TEV_PREV);
            } else {
                alpha_d(s, WL_TEV_CA_TEXA, true, WL_TEV_PREV);
                alpha_shown();
            }
            label(i, V8, 8, "texel (x,row,255-x,255-row) through swap table %u = (%u,%u,%u,%u): %s", table,
                  PERM[perm][0], PERM[perm][1], PERM[perm][2], PERM[perm][3], (i & 1u) == 0u ? "colour" : "alpha shown");
        } else if (i < 48u) {
            unsigned perm = ((i - 32u) / 2u * 2u + 1u) % 16u, table = (i / 2u) % 4u;

            swaps(table, perm);
            s = stage(false, 0, WL_TEV_CH_COLOR0A0);
            s->ras_swap = (uint8_t)table;
            if ((i & 1u) == 0u) {
                colour_d(s, WL_TEV_CC_RASC, true, WL_TEV_PREV);
            } else {
                alpha_d(s, WL_TEV_CA_RASA, true, WL_TEV_PREV);
                alpha_shown();
            }
            label(i, V8, 8, "vertex colour 1080f047 through ras swap table %u = (%u,%u,%u,%u): %s", table,
                  PERM[perm][0], PERM[perm][1], PERM[perm][2], PERM[perm][3], (i & 1u) == 0u ? "colour" : "alpha shown");
        } else if (i < 60u) {
            unsigned c = i < 56u ? i - 48u : (i - 56u) * 2u;

            g_colour0 = flat[c];
            s = stage(false, 0, WL_TEV_CH_COLOR0A0);
            if (i < 56u) {
                colour_d(s, WL_TEV_CC_RASC, true, WL_TEV_PREV);
            } else {
                alpha_d(s, WL_TEV_CA_RASA, true, WL_TEV_PREV);
                alpha_shown();
            }
            label(i, V8, 8, "flat vertex colour %08x: %s", (unsigned)flat[c], i < 56u ? "RASC" : "RASA shown");
        } else if (i < 63u) {
            layout(2);
            g_colour1 = 0x3C5A7896u;
            s = stage(false, 0, i == 62u ? WL_TEV_CH_COLOR0A0 : WL_TEV_CH_COLOR1A1);
            if (i != 61u) {
                colour_d(s, WL_TEV_CC_RASC, true, WL_TEV_PREV);
            } else {
                alpha_d(s, WL_TEV_CA_RASA, true, WL_TEV_PREV);
                alpha_shown();
            }
            label(i, V8, 8, "two colours (1080f047, 3c5a7896): %s", i == 60u   ? "COLOR1A1 RASC"
                                                                    : i == 61u ? "COLOR1A1 RASA shown"
                                                                               : "COLOR0A0 RASC");
        } else {
            swaps(1, 1);
            wl_tev_set_swap(&g_p, 2, SWAP_G, SWAP_B, SWAP_R, SWAP_A);
            s = stage(true, 1, WL_TEV_CH_COLOR0A0);
            s->ras_swap = 2;
            colour(s, WL_TEV_CC_RASC, WL_TEV_CC_ZERO, WL_TEV_CC_HALF, WL_TEV_CC_TEXC, WL_TEV_ADD, WL_TEV_BIAS_ZERO,
                   WL_TEV_SCALE_1, true, WL_TEV_PREV);
            label(i, V8, 8, "texel through (2,1,0,3), vertex colour 1080f047 through (1,2,0,3): d=TEXC + a=RASC, c=HALF");
        }
        tev_go();
        rows(i, V8, 8);
    }
    layout(1);
}

// a chain of 1 to 16 stages, each adding konst 1/8 to the last's register (cycling REG0..2, the last into PREV),
// clamped (0-15) and not (16-31); a stage writing the register it reads (32); halves reading each other (33)
static void c_tev_stages(void) {
    static const uint8_t reg_cc[4] = {WL_TEV_CC_CPREV, WL_TEV_CC_C0, WL_TEV_CC_C1, WL_TEV_CC_C2};
    unsigned i, k;

    setup();
    for (i = 0; i < 34u; i++) {
        WlTevStage *s;

        tev_new();
        if (i < 32u) {
            unsigned n = i % 16u + 1u;
            bool clamp = i < 16u;
            uint8_t last = WL_TEV_PREV;

            for (k = 0; k < n; k++) {
                uint8_t dest = k + 1u == n ? WL_TEV_PREV : (uint8_t)(WL_TEV_REG0 + k % 3u);

                s = stage(k == 0u, 0, WL_TEV_NONE);
                if (k == 0u) {
                    colour_d(s, WL_TEV_CC_TEXC, clamp, dest);
                } else {
                    s->kcsel = WL_TEV_KSEL_1_8;
                    colour(s, WL_TEV_CC_KONST, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, reg_cc[last], WL_TEV_ADD,
                           WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, clamp, dest);
                }
                last = dest;
            }
            label(i, V16, 16, "%u stages: (x,row,255-x) + %u x 32, clamp %u", n, n - 1u, clamp ? 1u : 0u);
        } else if (i == 32u) {
            s = stage(true, 0, WL_TEV_NONE);
            colour_d(s, WL_TEV_CC_TEXC, true, WL_TEV_REG0);
            s = stage(false, 0, WL_TEV_NONE);
            colour(s, WL_TEV_CC_ZERO, WL_TEV_CC_C0, WL_TEV_CC_ONE, WL_TEV_CC_C0, WL_TEV_ADD, WL_TEV_BIAS_ZERO,
                   WL_TEV_SCALE_1, true, WL_TEV_REG0);
            s = stage(false, 0, WL_TEV_NONE);
            colour_d(s, WL_TEV_CC_C0, true, WL_TEV_PREV);
            label(i, V16, 16, "REG0=(x,row,255-x); REG0=REG0+REG0 in place; PREV=REG0");
        } else {
            s = stage(true, 0, WL_TEV_NONE);
            colour_d(s, WL_TEV_CC_TEXC, true, WL_TEV_REG0);
            alpha_d(s, WL_TEV_CA_TEXA, true, WL_TEV_REG0);
            s = stage(false, 0, WL_TEV_NONE);
            colour(s, WL_TEV_CC_C0, WL_TEV_CC_ZERO, WL_TEV_CC_HALF, WL_TEV_CC_A0, WL_TEV_ADD, WL_TEV_BIAS_ZERO,
                   WL_TEV_SCALE_1, true, WL_TEV_PREV);
            label(i, V16, 16, "REG0=(x,row,255-x | 255-row); PREV = A0 + C0 (256-129)/256");
        }
        tev_go();
        rows(i, V16, 16);
    }
}

// ---- the cases: the alpha compare ---------------------------------------------------------------------------

static const uint8_t AREF[7] = {0, 1, 64, 127, 128, 254, 255};

// the TEV's alpha x (its colour (x, row, 255 - x)) against one test: each function and seven references
static void alpha_program(uint8_t bias, uint8_t scale, bool clamp) {
    WlTevStage *s;

    tev_new();
    wl_tev_set_swap(&g_p, 1, SWAP_R, SWAP_G, SWAP_B, SWAP_R);
    s = stage(true, 1, WL_TEV_NONE);
    colour_d(s, WL_TEV_CC_TEXC, true, WL_TEV_PREV);
    alpha(s, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_TEXA, WL_TEV_ADD, bias, scale, clamp,
          WL_TEV_PREV);
    tev_go();
}

static void c_alpha_one(void) {
    unsigned i;

    setup();
    for (i = 0; i < 56u; i++) {
        WlGxCompare f = (WlGxCompare)(i / 7u);

        pe_reset();
        alpha_program(WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true);
        wl_gx_direct_alpha_compare_ex(f, AREF[i % 7u], WL_GX_AOP_AND, WL_GX_ALWAYS, 0);
        wl_gx_direct_zcompare_early(false);
        rows(i, V8, 8);
        label(i, V8, 8, "alpha x: compare %s %u (and always)", CMP_NAME[f], (unsigned)AREF[i % 7u]);
    }
}

static const struct {
    uint8_t f0, r0, f1, r1;
} PAIR[14] = {{WL_GX_GREATER, 64, WL_GX_LESS, 192},   {WL_GX_LESS, 64, WL_GX_GREATER, 192},
              {WL_GX_EQUAL, 128, WL_GX_EQUAL, 128},   {WL_GX_EQUAL, 10, WL_GX_EQUAL, 20},
              {WL_GX_GEQUAL, 100, WL_GX_LEQUAL, 100}, {WL_GX_ALWAYS, 0, WL_GX_NEVER, 0},
              {WL_GX_NEVER, 0, WL_GX_NEVER, 0},       {WL_GX_ALWAYS, 0, WL_GX_ALWAYS, 0},
              {WL_GX_LEQUAL, 0, WL_GX_GEQUAL, 255},   {WL_GX_NEQUAL, 0, WL_GX_NEQUAL, 255},
              {WL_GX_GREATER, 200, WL_GX_GREATER, 100}, {WL_GX_LESS, 30, WL_GX_LEQUAL, 30},
              {WL_GX_GEQUAL, 128, WL_GX_LESS, 128},   {WL_GX_NEVER, 0, WL_GX_ALWAYS, 0}};

// two tests and each logic
static void c_alpha_two(void) {
    unsigned i;

    setup();
    for (i = 0; i < 56u; i++) {
        unsigned op = i / 14u, p = i % 14u;

        pe_reset();
        alpha_program(WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true);
        wl_gx_direct_alpha_compare_ex((WlGxCompare)PAIR[p].f0, PAIR[p].r0, (WlGxAlphaOp)op, (WlGxCompare)PAIR[p].f1,
                                      PAIR[p].r1);
        wl_gx_direct_zcompare_early(false);
        rows(i, V8, 8);
        label(i, V8, 8, "alpha x: (%s %u) %s (%s %u)", CMP_NAME[PAIR[p].f0], (unsigned)PAIR[p].r0, AOP_NAME[op],
              CMP_NAME[PAIR[p].f1], (unsigned)PAIR[p].r1);
    }
}

// an unclamped alpha (4 (x - 128), 4x, 2 (x + 128), x - 128) against tests: what the compare sees of it
static void c_alpha_wide(void) {
    static const struct {
        uint8_t bias, scale;
        const char *what;
    } av[4] = {{WL_TEV_BIAS_SUBHALF, WL_TEV_SCALE_4, "4(x-128)"},
               {WL_TEV_BIAS_ZERO, WL_TEV_SCALE_4, "4x"},
               {WL_TEV_BIAS_ADDHALF, WL_TEV_SCALE_2, "2(x+128)"},
               {WL_TEV_BIAS_SUBHALF, WL_TEV_SCALE_1, "x-128"}};
    static const struct {
        uint8_t f, r;
    } t[7] = {{WL_GX_GREATER, 0}, {WL_GX_LESS, 128}, {WL_GX_EQUAL, 0}, {WL_GX_GEQUAL, 255},
              {WL_GX_LEQUAL, 0}, {WL_GX_GREATER, 127}, {WL_GX_NEQUAL, 255}};
    unsigned i;

    setup();
    for (i = 0; i < 28u; i++) {
        unsigned v = i / 7u, k = i % 7u;

        pe_reset();
        alpha_program(av[v].bias, av[v].scale, false);
        wl_gx_direct_alpha_compare_ex((WlGxCompare)t[k].f, t[k].r, WL_GX_AOP_AND, WL_GX_ALWAYS, 0);
        wl_gx_direct_zcompare_early(false);
        rows(i, V8, 8);
        label(i, V8, 8, "alpha %s unclamped: compare %s %u", av[v].what, CMP_NAME[t[k].f], (unsigned)t[k].r);
    }
}

// ---- the cases: blending ------------------------------------------------------------------------------------

// the destination (the line's value, x, 255 - row | alpha x) drawn unblended, then the source (x, row, 255 - x |
// alpha row) through the state set after
static void dst_pass(unsigned i, const uint8_t *vals, unsigned n) {
    WlTevStage *s;

    tev_new();
    wl_tev_set_swap(&g_p, 2, SWAP_G, SWAP_R, SWAP_A, SWAP_R);
    s = stage(true, 2, WL_TEV_NONE);
    colour_d(s, WL_TEV_CC_TEXC, true, WL_TEV_PREV);
    alpha_d(s, WL_TEV_CA_TEXA, true, WL_TEV_PREV);
    tev_go();
    rows(i, vals, n);
}

static void src_program(void) {
    WlTevStage *s;

    tev_new();
    wl_tev_set_swap(&g_p, 1, SWAP_R, SWAP_G, SWAP_B, SWAP_G);
    s = stage(true, 1, WL_TEV_NONE);
    colour_d(s, WL_TEV_CC_TEXC, true, WL_TEV_PREV);
    alpha_d(s, WL_TEV_CA_TEXA, true, WL_TEV_PREV);
    tev_go();
}

static void blend_pairs(unsigned first) {
    unsigned i;

    setup();
    for (i = 0; i < 32u; i++) {
        unsigned sf = (first + i) / 8u, df = (first + i) % 8u;

        pe_reset();
        dst_pass(i, V16, 16);
        src_program();
        wl_gx_direct_blend_ex(WL_GX_BM_BLEND, (WlGxBlendFactor)sf, (WlGxBlendFactor)df, WL_GX_LO_CLEAR);
        rows(i, V16, 16);
        label(i, V16, 16, "blend src (x,row,255-x|row) * %s + dst (row,x,255-row|x) * %s", BL_NAME[sf], BL_NAME[df]);
    }
}

static void c_blend_a(void) {
    blend_pairs(0);
}

static void c_blend_b(void) {
    blend_pairs(32);
}

// each logic op, subtract, none, and blends that ignore or saturate (RGB8)
static void c_blend_logic(void) {
    unsigned i;

    setup();
    for (i = 0; i < 24u; i++) {
        pe_reset();
        dst_pass(i, V16, 16);
        src_program();
        if (i < 16u) {
            wl_gx_direct_blend_ex(WL_GX_BM_LOGIC, WL_GX_BL_ONE, WL_GX_BL_ZERO, (WlGxLogicOp)i);
            label(i, V16, 16, "logic %s src (x,row,255-x) dst (row,x,255-row)", LO_NAME[i]);
        } else if (i == 16u) {
            wl_gx_direct_blend_ex(WL_GX_BM_SUBTRACT, WL_GX_BL_ONE, WL_GX_BL_ZERO, WL_GX_LO_CLEAR);
            label(i, V16, 16, "subtract: dst - src");
        } else if (i == 17u) {
            label(i, V16, 16, "none: src");
        } else if (i == 18u) {
            wl_gx_direct_blend_ex(WL_GX_BM_LOGIC, WL_GX_BL_ONE, WL_GX_BL_ONE, WL_GX_LO_COPY);
            label(i, V16, 16, "logic copy with factors one, one (unused)");
        } else if (i == 19u) {
            wl_gx_direct_blend_ex(WL_GX_BM_BLEND, WL_GX_BL_ONE, WL_GX_BL_ONE, WL_GX_LO_CLEAR);
            label(i, V16, 16, "blend one, one (saturating)");
        } else if (i == 20u) {
            wl_gx_direct_blend_ex(WL_GX_BM_BLEND, WL_GX_BL_ZERO, WL_GX_BL_ZERO, WL_GX_LO_CLEAR);
            label(i, V16, 16, "blend zero, zero");
        } else if (i == 21u) {
            wl_gx_direct_blend_ex(WL_GX_BM_BLEND, WL_GX_BL_SRCALPHA, WL_GX_BL_INVSRCALPHA, WL_GX_LO_CLEAR);
            wl_gx_direct_color_update(false, true);
            label(i, V16, 16, "blend srcalpha, invsrcalpha with the colour update off");
        } else if (i == 22u) {
            wl_gx_direct_blend_ex(WL_GX_BM_BLEND, WL_GX_BL_SRCALPHA, WL_GX_BL_INVSRCALPHA, WL_GX_LO_CLEAR);
            wl_gx_direct_alpha_compare_ex(WL_GX_GREATER, 127, WL_GX_AOP_AND, WL_GX_ALWAYS, 0);
            wl_gx_direct_zcompare_early(false);
            label(i, V16, 16, "blend srcalpha, invsrcalpha with alpha (row) greater 127");
        } else {
            wl_gx_direct_blend_ex(WL_GX_BM_SUBTRACT, WL_GX_BL_ZERO, WL_GX_BL_ZERO, WL_GX_LO_SET);
            label(i, V16, 16, "subtract with factors zero, zero and op set (unused)");
        }
        rows(i, V16, 16);
    }
}

// RGBA6, undithered: the alpha channel blended, the destination alpha, the updates, logic ops at six bits
static void c_blend_rgba6(void) {
    static const uint8_t pairs[8][2] = {
        {WL_GX_BL_SRCALPHA, WL_GX_BL_INVSRCALPHA}, {WL_GX_BL_DSTALPHA, WL_GX_BL_INVDSTALPHA},
        {WL_GX_BL_INVDSTALPHA, WL_GX_BL_DSTALPHA}, {WL_GX_BL_ONE, WL_GX_BL_ONE},
        {WL_GX_BL_OTHERCLR, WL_GX_BL_ZERO},        {WL_GX_BL_ZERO, WL_GX_BL_OTHERCLR},
        {WL_GX_BL_SRCALPHA, WL_GX_BL_ONE},         {WL_GX_BL_DSTALPHA, WL_GX_BL_ZERO}};
    unsigned i;

    setup();
    for (i = 0; i < 32u; i++) {
        pe_reset();
        wl_gx_direct_dither(false);
        dst_pass(i, V16, 16);
        src_program();
        if (i < 8u) {
            wl_gx_direct_blend_ex(WL_GX_BM_BLEND, (WlGxBlendFactor)pairs[i][0], (WlGxBlendFactor)pairs[i][1],
                                  WL_GX_LO_CLEAR);
            label(i, V16, 16, "rgba6 blend src (x,row,255-x|row) * %s + dst (row,x,255-row|x) * %s", BL_NAME[pairs[i][0]],
                  BL_NAME[pairs[i][1]]);
        } else if (i < 24u) {
            wl_gx_direct_blend_ex(WL_GX_BM_LOGIC, WL_GX_BL_ONE, WL_GX_BL_ZERO, (WlGxLogicOp)(i - 8u));
            label(i, V16, 16, "rgba6 logic %s", LO_NAME[i - 8u]);
        } else if (i == 24u) {
            wl_gx_direct_blend_ex(WL_GX_BM_SUBTRACT, WL_GX_BL_ONE, WL_GX_BL_ZERO, WL_GX_LO_CLEAR);
            label(i, V16, 16, "rgba6 subtract");
        } else if (i < 28u) {
            static const bool upd[3][2] = {{true, false}, {false, true}, {false, false}};

            wl_gx_direct_blend_ex(WL_GX_BM_BLEND, WL_GX_BL_SRCALPHA, WL_GX_BL_INVSRCALPHA, WL_GX_LO_CLEAR);
            wl_gx_direct_color_update(upd[i - 25u][0], upd[i - 25u][1]);
            label(i, V16, 16, "rgba6 blend srcalpha, invsrcalpha; colour update %u alpha update %u",
                  upd[i - 25u][0] ? 1u : 0u, upd[i - 25u][1] ? 1u : 0u);
        } else if (i == 28u) {
            wl_gx_direct_dst_alpha(true, 0x40);
            label(i, V16, 16, "rgba6 destination alpha 0x40, no blend");
        } else if (i == 29u) {
            wl_gx_direct_dst_alpha(true, 0x40);
            wl_gx_direct_blend_ex(WL_GX_BM_BLEND, WL_GX_BL_SRCALPHA, WL_GX_BL_INVSRCALPHA, WL_GX_LO_CLEAR);
            label(i, V16, 16, "rgba6 destination alpha 0x40, blend srcalpha, invsrcalpha");
        } else if (i == 30u) {
            wl_gx_direct_dst_alpha(true, 0xC0);
            wl_gx_direct_color_update(true, false);
            label(i, V16, 16, "rgba6 destination alpha 0xc0 with the alpha update off");
        } else {
            wl_gx_direct_dst_alpha(true, 0x40);
            wl_gx_direct_blend_ex(WL_GX_BM_LOGIC, WL_GX_BL_ONE, WL_GX_BL_ZERO, WL_GX_LO_XOR);
            label(i, V16, 16, "rgba6 destination alpha 0x40, logic xor");
        }
        rows(i, V16, 16);
    }
}

// RGBA6 dithered: each 8-bit value to six bits at every place of the 4x4 pattern, alone and after blends
static void c_dither_rgba6(void) {
    unsigned i;

    setup();
    for (i = 0; i < 8u; i++) {
        pe_reset();
        wl_gx_direct_dither(false);
        if (i == 2u || i == 3u || i == 4u) {
            dst_pass(i, V16, 16);
        }
        src_program();
        wl_gx_direct_dither(i != 1u);
        switch (i) {
        case 2: wl_gx_direct_blend_ex(WL_GX_BM_BLEND, WL_GX_BL_SRCALPHA, WL_GX_BL_INVSRCALPHA, WL_GX_LO_CLEAR); break;
        case 3: wl_gx_direct_blend_ex(WL_GX_BM_LOGIC, WL_GX_BL_ONE, WL_GX_BL_ZERO, WL_GX_LO_XOR); break;
        case 4: wl_gx_direct_blend_ex(WL_GX_BM_SUBTRACT, WL_GX_BL_ONE, WL_GX_BL_ZERO, WL_GX_LO_CLEAR); break;
        case 5: wl_gx_direct_color_update(false, true); break;
        case 7: wl_gx_direct_dst_alpha(true, 0x40); break;
        default: break;
        }
        if (i == 6u) {
            tev_new();
            wl_tev_set_swap(&g_p, 1, SWAP_B, SWAP_G, SWAP_R, SWAP_B);
            {
                WlTevStage *s = stage(true, 1, WL_TEV_NONE);

                colour_d(s, WL_TEV_CC_TEXC, true, WL_TEV_PREV);
                alpha_d(s, WL_TEV_CA_TEXA, true, WL_TEV_PREV);
            }
            tev_go();
        }
        rows(i, V16, 16);
        {
            static const char *const what[8] = {"dither on", "dither off", "dither on, blend srcalpha invsrcalpha",
                                                "dither on, logic xor", "dither on, subtract",
                                                "dither on, colour update off", "dither on, src (255-x,row,x|255-x)",
                                                "dither on, destination alpha 0x40"};

            label(i, V16, 16, "rgba6 src (x,row,255-x|row): %s", what[i]);
        }
    }
}

// RGB8 with the dither on and off: the same (man GXSetDither: only RGBA6 and RGB565 dither)
static void c_dither_rgb8(void) {
    unsigned i;

    setup();
    for (i = 0; i < 2u; i++) {
        pe_reset();
        src_program();
        wl_gx_direct_dither(i == 0u);
        rows(i, V16, 16);
        label(i, V16, 16, "rgb8 src (x,row,255-x): dither %s", i == 0u ? "on" : "off");
    }
}

// ---- the cases: the depth compare -----------------------------------------------------------------------------

static void konst_program(uint32_t rgb) {
    WlTevStage *s;

    tev_new();
    konst(0, rgb);
    s = stage(false, 0, WL_TEV_NONE);
    s->kcsel = wl_tev_kcsel(0, WL_TEV_K_RGB);
    colour_d(s, WL_TEV_CC_KONST, true, WL_TEV_PREV);
    tev_go();
}

#define Z_STEP (1.0f / 1024.0f)

// a slot's base at depth 0.5 (colour 306090, the depth written), then the test colour f0c010 at 0.5 - 1/1024,
// 0.5 and 0.5 + 1/1024 (the slot's thirds) through the state set
static void z_base(unsigned i) {
    pe_reset();
    konst_program(0x30609000u);
    wl_gx_direct_zmode(true, WL_GX_ALWAYS, true);
    whole(i, 0.5f);
    konst_program(0xF0C01000u);
}

static void z_thirds(unsigned i) {
    span(i, 0, 85, 0.5f - Z_STEP, 0.5f - Z_STEP);
    span(i, 85, 171, 0.5f, 0.5f);
    span(i, 171, SLOT_W, 0.5f + Z_STEP, 0.5f + Z_STEP);
}

static void c_zcompare(void) {
    unsigned i;

    setup();
    for (i = 0; i < 26u; i++) {
        z_base(i);
        if (i < 16u) {
            WlGxCompare f = (WlGxCompare)(i / 2u);
            bool update = (i & 1u) != 0u;

            wl_gx_direct_zmode(true, f, update);
            z_thirds(i);
            label(i, NULL, 0, "base z 0.5; test %s update %u at 0.5-1/1024 | 0.5 | 0.5+1/1024", CMP_NAME[f],
                  update ? 1u : 0u);
        } else if (i < 18u) {
            wl_gx_direct_zmode(false, WL_GX_NEVER, i == 16u);
            z_thirds(i);
            label(i, NULL, 0, "base z 0.5; compare off (never), update %u: no depth written (GX.pdf 11.2)",
                  i == 16u ? 1u : 0u);
        } else if (i < 20u) {
            alpha_program(WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true);
            wl_gx_direct_alpha_compare_ex(WL_GX_GEQUAL, 128, WL_GX_AOP_AND, WL_GX_ALWAYS, 0);
            wl_gx_direct_zcompare_early(i == 18u);
            wl_gx_direct_zmode(true, WL_GX_ALWAYS, true);
            rows_at(i, V16, 16, 0.25f);
            label(i, V16, 16, "base z 0.5; alpha x gequal 128, z %s, always, update, at 0.25",
                  i == 18u ? "early (before texturing)" : "late");
        } else if (i < 24u) {
            static const WlGxCompare f[4] = {WL_GX_LESS, WL_GX_LEQUAL, WL_GX_EQUAL, WL_GX_GREATER};
            float d = 128.0f / 16777216.0f;

            wl_gx_direct_zmode(true, f[i - 20u], false);
            span(i, 0, SLOT_W, 0.5f - d, 0.5f + d);
            label(i, NULL, 0, "base z 0.5; test %s across 0.5-128/2^24 .. 0.5+128/2^24 (left to right)",
                  CMP_NAME[f[i - 20u]]);
        } else if (i == 24u) {
            wl_gx_direct_zmode(true, WL_GX_LESS, true);
            wl_gx_direct_color_update(false, false);
            whole(i, 0.25f);
            label(i, NULL, 0, "base z 0.5; test less update at 0.25 with the colour and alpha updates off");
        } else {
            alpha_program(WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true);
            wl_gx_direct_alpha_compare_ex(WL_GX_NEVER, 0, WL_GX_AOP_AND, WL_GX_ALWAYS, 0);
            wl_gx_direct_zmode(true, WL_GX_LESS, true);
            wl_gx_direct_zcompare_early(true);
            whole(i, 0.25f);
            label(i, NULL, 0, "base z 0.5; alpha never, z early less update at 0.25");
        }
    }
}

// ---- the cases: fog ---------------------------------------------------------------------------------------------

#define FOG_RGBA 0xFF008000u
#define FOG_SRC 0x00FF4000u

static void fog_set(uint8_t type, float start, float end, float near, float far) {
    WlGxDirectFog f;

    memset(&f, 0, sizeof f);
    f.type = type;
    f.start = start;
    f.end = end;
    f.near = near;
    f.far = far;
    f.rgba = FOG_RGBA;
    wl_gx_direct_fog(&f);
}

// orthographic: each slot's depth 0 at its left to 255/256 at its right, near 0 far 1; each function over three
// ranges, none, and the linear one with other colours
static void c_fog_ortho(void) {
    static const float range[3][2] = {{0.0f, 1.0f}, {0.25f, 0.75f}, {0.5f, 0.5f + 1.0f / 64.0f}};
    static const uint8_t kinds[5] = {WL_GX_FOG_ORTHO_LIN, WL_GX_FOG_ORTHO_EXP, WL_GX_FOG_ORTHO_EXP2,
                                     WL_GX_FOG_ORTHO_REVEXP, WL_GX_FOG_ORTHO_REVEXP2};
    unsigned i;

    setup();
    for (i = 0; i < 17u; i++) {
        pe_reset();
        konst_program(FOG_SRC);
        if (i < 15u) {
            unsigned kind = i / 3u, r = i % 3u;

            fog_set(kinds[kind], range[r][0], range[r][1], 0.0f, 1.0f);
            label(i, NULL, 0, "fog %s start %g end %g near 0 far 1; depth 0 -> 255/256 across; src 00ff40 fog ff0080",
                  FOG_NAME[kinds[kind]], (double)range[r][0], (double)range[r][1]);
        } else if (i == 15u) {
            label(i, NULL, 0, "no fog; depth 0 -> 255/256 across");
        } else {
            WlGxDirectFog f;

            memset(&f, 0, sizeof f);
            f.type = WL_GX_FOG_ORTHO_LIN;
            f.end = 1.0f;
            f.far = 1.0f;
            f.rgba = 0xFFFFFF00u;
            wl_gx_direct_fog(&f);
            konst_program(0x00000000u);
            label(i, NULL, 0, "fog ortho_lin 0..1 colour ffffff over black");
        }
        span(i, 0, SLOT_W, 0.0f, 255.0f / 256.0f);
    }
}

// perspective (near 0.1, far 1000, as the projection): each slot w 0.5 at its left to 100 at its right (A) or 1 to
// 1000 (B); each function over (1, 50) on A, (10, 400) on B, (0.1, 1000) on B; an orthographic type on it; start =
// end
static void c_fog_persp(void) {
    static const uint8_t kinds[5] = {WL_GX_FOG_PERSP_LIN, WL_GX_FOG_PERSP_EXP, WL_GX_FOG_PERSP_EXP2,
                                     WL_GX_FOG_PERSP_REVEXP, WL_GX_FOG_PERSP_REVEXP2};
    static const float range[3][2] = {{1.0f, 50.0f}, {10.0f, 400.0f}, {0.1f, 1000.0f}};
    float m[4][4];
    unsigned i;

    setup();
    perspective(m);
    for (i = 0; i < 17u; i++) {
        float w0 = 1.0f, w1 = 1000.0f, x = (float)slot_x(i), y = (float)slot_y(i);
        WlGxDirectVertex v[6];
        unsigned k;

        pe_reset();
        konst_program(FOG_SRC);
        if (i < 15u) {
            unsigned kind = i / 3u, r = i % 3u;

            if (r == 0u) {
                w0 = 0.5f;
                w1 = 100.0f;
            }
            fog_set(kinds[kind], range[r][0], range[r][1], 0.1f, 1000.0f);
            label(i, NULL, 0, "fog %s start %g end %g near 0.1 far 1000; w %g -> %g across; src 00ff40 fog ff0080",
                  FOG_NAME[kinds[kind]], (double)range[r][0], (double)range[r][1], (double)w0, (double)w1);
        } else if (i == 15u) {
            fog_set(WL_GX_FOG_ORTHO_LIN, 0.0f, 1.0f, 0.1f, 1000.0f);
            label(i, NULL, 0, "fog ortho_lin 0..1 on a perspective draw; w 1 -> 1000 across");
        } else {
            fog_set(WL_GX_FOG_PERSP_LIN, 50.0f, 50.0f, 0.1f, 1000.0f);
            label(i, NULL, 0, "fog persp_lin start = end = 50; w 1 -> 1000 across");
        }
        // (the strip: (px w, py w, -w) at each corner, as gxconf.c's pv)
        memset(v, 0, sizeof v);
        {
            const float px[6] = {x, x + SLOT_W, x + SLOT_W, x, x + SLOT_W, x};
            const float py[6] = {y, y, y + (float)g_slot_h, y, y + (float)g_slot_h, y + (float)g_slot_h};

            for (k = 0; k < 6u; k++) {
                float w = px[k] == x ? w0 : w1;

                v[k].position[0] = px[k] * w;
                v[k].position[1] = py[k] * w;
                v[k].position[2] = -w;
                memset(v[k].color, 0xFF, sizeof v[k].color);
            }
        }
        wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, v, 6);
    }
}

// the horizontal range adjustment (man GXSetFogRangeAdj): a perspective strip across the window (512 wide) at one
// w, linear fog 1..100, the adjustment off and on (centre 320 and 128)
static void c_fog_range(void) {
    static const float ws[3] = {10.0f, 50.0f, 90.0f};
    float m[4][4];
    unsigned i;

    setup();
    perspective(m);
    for (i = 0; i < 8u; i++) {
        float w = ws[i < 6u ? i / 2u : 1u], y = (float)slot_y(i);
        bool adjust = (i & 1u) != 0u || i >= 6u;
        uint16_t centre = i == 7u ? 128 : 320;
        WlGxDirectFog f;
        WlGxDirectVertex v[6];
        unsigned k;

        pe_reset();
        konst_program(FOG_SRC);
        memset(&f, 0, sizeof f);
        f.type = WL_GX_FOG_PERSP_LIN;
        f.start = 1.0f;
        f.end = 100.0f;
        f.near = 0.1f;
        f.far = 1000.0f;
        f.rgba = FOG_RGBA;
        f.range_adjust = adjust;
        f.range_center = centre;
        f.range_width = VIEW_W;
        memcpy(f.range_projection, m, sizeof m);
        wl_gx_direct_fog(&f);
        memset(v, 0, sizeof v);
        {
            const float px[6] = {0.0f, WIN_W, WIN_W, 0.0f, WIN_W, 0.0f};
            const float py[6] = {y, y, y + (float)g_slot_h, y, y + (float)g_slot_h, y + (float)g_slot_h};

            for (k = 0; k < 6u; k++) {
                v[k].position[0] = px[k] * w;
                v[k].position[1] = py[k] * w;
                v[k].position[2] = -w;
                memset(v[k].color, 0xFF, sizeof v[k].color);
            }
        }
        wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, v, 6);
        label(i, NULL, 0, "fog persp_lin 1..100 at w %g, range adjustment %s (centre %u, width 640)", (double)w,
              adjust ? "on" : "off", (unsigned)centre);
    }
}

// ---- the list ----------------------------------------------------------------------------------------------------

static const Case CASES[] = {
    // (first: nothing has chosen the peeks' alpha yet)
    {"peek_alpha_default", c_peek_alpha, 8, 2, false, true, PEEK_DEFAULT},
    {"tev_lerp", c_tev_lerp, 16, 48, false, false, PEEK_FF},
    {"tev_lerp_bc", c_tev_lerp_bc, 16, 56, false, false, PEEK_FF},
    {"tev_regs", c_tev_regs, 16, 56, false, false, PEEK_FF},
    {"tev_cmp", c_tev_cmp, 16, 56, false, false, PEEK_FF},
    {"tev_alpha", c_tev_alpha, 16, 56, false, false, PEEK_FF},
    {"tev_konst", c_tev_konst, 8, 64, false, false, PEEK_FF},
    {"tev_swap", c_tev_swap, 8, 64, false, false, PEEK_FF},
    {"tev_stages", c_tev_stages, 16, 34, false, false, PEEK_FF},
    {"alpha_one", c_alpha_one, 8, 56, false, false, PEEK_FF},
    {"alpha_two", c_alpha_two, 8, 56, false, false, PEEK_FF},
    {"alpha_wide", c_alpha_wide, 8, 28, false, false, PEEK_FF},
    {"blend_a", c_blend_a, 16, 32, false, false, PEEK_FF},
    {"blend_b", c_blend_b, 16, 32, false, false, PEEK_FF},
    {"blend_logic", c_blend_logic, 16, 24, false, false, PEEK_FF},
    {"blend_rgba6", c_blend_rgba6, 16, 32, false, true, PEEK_EFB},
    {"dither_rgba6", c_dither_rgba6, 16, 8, false, true, PEEK_EFB},
    {"dither_rgb8", c_dither_rgb8, 16, 2, false, false, PEEK_FF},
    {"zcompare", c_zcompare, 16, 26, false, false, PEEK_FF},
    {"fog_ortho", c_fog_ortho, 8, 17, false, false, PEEK_FF},
    {"fog_persp", c_fog_persp, 8, 17, false, false, PEEK_FF},
    {"fog_range", c_fog_range, 16, 8, true, false, PEEK_FF},
    {"peek_alpha_00", c_peek_alpha, 8, 2, false, true, PEEK_00},
    {"peek_alpha_efb", c_peek_alpha, 8, 2, false, true, PEEK_EFB},
};

enum { CASE_COUNT = sizeof CASES / sizeof CASES[0] };

unsigned wlt_gxconf_count(void) {
    return CASE_COUNT;
}

const char *wlt_gxconf_name(unsigned i) {
    return i < CASE_COUNT ? CASES[i].name : NULL;
}

// ---- the sweep texture -------------------------------------------------------------------------------------

static void *sweep_make(WlGxTexObj *tex) {
    size_t bytes = wl_gxc_tex_bytes(WL_GXC_RGBA8, SWEEP, SWEEP);
    uint8_t *rgba = malloc((size_t)SWEEP * SWEEP * 4u);
    void *image = aligned_alloc(32, (bytes + 31u) & ~(size_t)31u);
    WlGxTexDesc d;
    uint32_t x, y;

    if (rgba == NULL || image == NULL) {
        free(rgba);
        free(image);
        return NULL;
    }
    for (y = 0; y < SWEEP; y++) {
        for (x = 0; x < SWEEP; x++) {
            uint8_t *p = &rgba[((size_t)y * SWEEP + x) * 4u];

            p[0] = (uint8_t)x;
            p[1] = (uint8_t)y;
            p[2] = (uint8_t)(255u - x);
            p[3] = (uint8_t)(255u - y);
        }
    }
    wl_gxc_encode(WL_GXC_RGBA8, rgba, SWEEP, SWEEP, image, bytes);
    free(rgba);
    wl_gpu_buffer_commit(image, (bytes + 31u) & ~(size_t)31u);
    memset(&d, 0, sizeof d);
    d.image = image;
    d.width = d.height = SWEEP;
    d.format = WL_GX_TEX_RGBA8;
    d.mips = 1;
    d.sampler.wrap_s = d.sampler.wrap_t = WL_GX_WRAP_CLAMP;
    d.sampler.min_filter = d.sampler.mag_filter = WL_GX_FILTER_NEAREST;
    d.sampler.pinned = true;
    if (wl_gx_tex_init_ex(tex, &d) != WL_OK) {
        free(image);
        return NULL;
    }
    return image;
}

// ---- the run (gxconf.c's, the window each case's own) -------------------------------------------------------

static void be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static bool write_words(FILE *f, const uint32_t *words, size_t n) {
    uint8_t buf[256];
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

static unsigned case_h(const Case *c) {
    unsigned h = (c->wide ? c->slots : (c->slots + 1u) / 2u) * c->slot_h;

    return h < MAX_H ? h : MAX_H;
}

int wlt_gxconf_run(const char *path, unsigned platform, unsigned first, unsigned count, WlGxConfLog log, void *user) {
    FILE *f = NULL;
    uint32_t *samples = NULL;
    unsigned i, run = 0;

    if (path != NULL) {
        uint32_t header[8] = {0x47584346u, WL_GXCONF_VERSION, platform, VIEW_W, MAX_H, 0, 0, 0};

        f = fopen(path, "wb");
        if (f == NULL || !write_words(f, header, 8)) {
            if (f != NULL) {
                fclose(f);
            }
            say(log, user, "GXCONF cannot write %s", path);
            return -1;
        }
    }
    if (g_sweep_image == NULL) {
        g_sweep_image = sweep_make(&g_sweep);
    }
    samples = malloc((size_t)WIN_W * MAX_H * 3u * sizeof *samples);
    if (samples == NULL || g_sweep_image == NULL) {
        say(log, user, "GXCONF no memory");
        if (f != NULL) {
            fclose(f);
        }
        free(samples);
        return -1;
    }
    g_log = log;
    g_log_user = user;
    for (i = first; i < CASE_COUNT && i - first < count; i++) {
        const Case *c = &CASES[i];
        uint32_t w = WIN_W, h = case_h(c), n = w * h;
        uint32_t covered = 0, zmin = 0xFFFFFFu, zmax = 0, hash = 2166136261u, x, y, flags = 0, runs = 0;
        bool synced;

        say(log, user, "GXCONF case %u %s", i, c->name);
        g_case_name = c->name;
        g_slot_h = c->slot_h;
        g_wide = c->wide;
        wl_gx_set_efb_alpha(c->rgba6);
        wl_gx_begin_frame(CLEAR_RGBA);
        c->draw();
        pe_reset();
        synced = wl_gx_sync();
        if (c->peek != PEEK_DEFAULT) {
            wl_gx_peek_alpha(c->peek == PEEK_FF ? WL_GX_PEEK_ALPHA_FF
                             : c->peek == PEEK_00 ? WL_GX_PEEK_ALPHA_00
                                                  : WL_GX_PEEK_ALPHA_EFB);
        }
        for (y = 0; y < h; y++) {
            for (x = 0; x < w; x++) {
                uint32_t rgba = wl_gx_peek_rgba((int)x, (int)y), z = wl_gx_peek_z((int)x, (int)y) & 0xFFFFFFu;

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
        flags = (c->rgba6 ? WL_GXCONF_F_RGBA6 : 0u) | (synced ? 0u : WL_GXCONF_F_TIMEOUT);
        say(log, user, "GXCONF %u %s: %u of %u drawn, depth %06x..%06x, hash %08x%s", i, c->name, (unsigned)covered,
            (unsigned)n, (unsigned)(covered != 0u ? zmin : 0u), (unsigned)zmax, (unsigned)hash,
            synced ? "" : ", GPU TIMEOUT");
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
            head[10] = 0;
            head[11] = 0;
            head[12] = w;
            head[13] = h;
            head[14] = 1;
            head[15] = flags;
            head[16] = CLEAR_RGBA;
            head[17] = CLEAR_Z;
            head[18] = n;
            head[19] = runs;
            if (!write_words(f, head, 20) || !write_words(f, samples, 3u * (size_t)runs) || fflush(f) != 0) {
                say(log, user, "GXCONF write failed at case %u", i);
                fclose(f);
                free(samples);
                wl_gx_set_efb_alpha(false);
                return -1;
            }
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
