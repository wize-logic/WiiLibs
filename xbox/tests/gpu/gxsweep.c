// SPDX-License-Identifier: MIT
// GX's exact formulas by sweeps (gxsweep.h): the cases, in gxconf.h's file format and run by its console driver
// (gxconf_console.c, as wl_gxconf_gxsweep.dol). The numbers sent are made with single-precision products and
// sums (and, for depth_xf's matrices, double ones), without contraction (the targets build this file with
// -ffp-contract=off), so the console and the host send the same bits; the design file (wlt_gxsweep_design)
// holds every draw's numbers for xbox/tools/gxsweep_fit.py.
#include "xbox/tests/gpu/gxsweep.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/gx_direct.h"
#include "wl/platform/platform.h"
#include "wl/platform/tev.h"
#include "xbox/gpu/nv2a_gx.h"
#include "xbox/tests/gpu/gxconf.h"

enum {
    VIEW_W = 640,
    VIEW_H = 480,
    // a window of the whole picture stops above the shortest EFB a video mode gives (448 lines)
    FULL_H = 448,
    MAX_VERTS = 8
};

// black: the added colours of fill_ties read as counts
#define CLEAR_RGBA 0x000000FFu
#define CLEAR_Z 0xFFFFFFu

// the depth fit the perspective cases load: near 0.1, far 1000
#define FIT_A (1000.0f / (1000.0f - 0.1f))
#define FIT_B (-(1000.0f / (1000.0f - 0.1f)) * 0.1f)

typedef struct Case {
    const char *name;
    void (*draw)(void);
    uint16_t x, y, w, h;
} Case;

static WlGxDirectVertex g_v[MAX_VERTS];
static unsigned g_n;
static FILE *g_design;
static char g_tag[160];

// the state as last set, for the design file
static struct {
    float projection[4][4];
    bool orthographic;
    float matrix[3][4];
    bool matrix_set;
    float viewport[4];
    uint32_t scissor[4];
    unsigned blend; // 0 none, 1 added (one, one)
} g_s;

void wlt_gxsweep_design(FILE *f) {
    g_design = f;
}

// ---- the state and the vertices ---------------------------------------------------------------------

static void layout_colour(void) {
    WlGxDirectLayout l;

    memset(&l, 0, sizeof l);
    l.colors = 1;
    wl_gx_direct_layout(&l);
}

static void viewport(float x, float y, float w, float h) {
    g_s.viewport[0] = x;
    g_s.viewport[1] = y;
    g_s.viewport[2] = w;
    g_s.viewport[3] = h;
    wl_gx_direct_viewport(x, y, w, h);
}

static void scissor(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    g_s.scissor[0] = x;
    g_s.scissor[1] = y;
    g_s.scissor[2] = w;
    g_s.scissor[3] = h;
    wl_gx_direct_scissor(x, y, w, h);
}

static void added(bool on) {
    g_s.blend = on ? 1u : 0u;
    if (on) {
        wl_gx_direct_blend(WL_GX_BM_BLEND, WL_GX_BL_ONE, WL_GX_BL_ONE);
    } else {
        wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    }
}

static void position_matrix(const float m[3][4]) {
    g_s.matrix_set = m != NULL;
    if (m != NULL) {
        memcpy(g_s.matrix, m, sizeof g_s.matrix);
    }
    wl_gx_direct_position_matrix(m);
}

static void perspective(void) {
    float m[4][4];

    wl_nv2a_gx_projection_matrix(true, false, FIT_A, FIT_B, 0.0f, (float)VIEW_W, (float)VIEW_H, m);
    memcpy(g_s.projection, m, sizeof m);
    g_s.orthographic = false;
    wl_gx_direct_projection((const float (*)[4])m, false);
}

static void orthographic(void) {
    float m[4][4];

    wl_nv2a_gx_projection_matrix(false, false, 0.0f, 0.0f, 0.0f, (float)VIEW_W, (float)VIEW_H, m);
    memcpy(g_s.projection, m, sizeof m);
    g_s.orthographic = true;
    wl_gx_direct_projection((const float (*)[4])m, true);
}

// nv2a_gx's state for a draw over the 640 x 480 picture: no blending, the depth written (test always), culling
// off, the vertex colour; the projection perspective (else orthographic)
static void setup(bool persp) {
    WlTevProgram tev;

    wl_gx_direct_begin();
    viewport(0.0f, 0.0f, (float)VIEW_W, (float)VIEW_H);
    scissor(0, 0, VIEW_W, VIEW_H);
    added(false);
    wl_gx_direct_zmode(true, WL_GX_ALWAYS, true);
    wl_gx_direct_zcompare_early(true);
    wl_gx_direct_alpha_compare(WL_GX_ALWAYS, 0);
    wl_gx_direct_color_update(true, true);
    wl_gx_direct_cull(WL_GX_CULL_NONE);
    layout_colour();
    wl_tev_recipe(&tev, WL_GX_RECIPE_VERTEX_COLOR);
    wl_tev_apply_unchecked(&tev);
    position_matrix(NULL);
    if (persp) {
        perspective();
    } else {
        orthographic();
    }
    g_n = 0;
}

static void tag(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void tag(const char *fmt, ...) {
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(g_tag, sizeof g_tag, fmt, ap);
    va_end(ap);
}

static WlGxDirectVertex *put(float x, float y, float z, uint32_t rgba) {
    WlGxDirectVertex *v = &g_v[g_n < MAX_VERTS ? g_n++ : MAX_VERTS - 1];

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

// a perspective vertex at pixel (px, py), w in front of the eye: (px w, py w, -w), as positions_pack sends it
static void pv(float px, float py, float w, uint32_t rgba) {
    put(px * w, py * w, -w, rgba);
}

// a perspective vertex at clip-space (xc, yc, ., w): x' = xc and y' = yc through projection_load's matrix
static void cv(float xc, float yc, float w, uint32_t rgba) {
    put((xc + w) * (0.5f * (float)VIEW_W), (w - yc) * (0.5f * (float)VIEW_H), -w, rgba);
}

// a screen-space vertex: pixel (px, py) at depth d (0..1) through the orthographic projection
static void sv(float px, float py, float d, uint32_t rgba) {
    put(px, py, d - 1.0f, rgba);
}

static void design_state(void) {
    unsigned r, c;

    fprintf(g_design, "P");
    for (r = 0; r < 4u; r++) {
        for (c = 0; c < 4u; c++) {
            fprintf(g_design, " %.9g", (double)g_s.projection[r][c]);
        }
    }
    fprintf(g_design, " %u\n", g_s.orthographic ? 1u : 0u);
    if (g_s.matrix_set) {
        fprintf(g_design, "M");
        for (r = 0; r < 3u; r++) {
            for (c = 0; c < 4u; c++) {
                fprintf(g_design, " %.9g", (double)g_s.matrix[r][c]);
            }
        }
        fprintf(g_design, "\n");
    } else {
        fprintf(g_design, "M -\n");
    }
    fprintf(g_design, "VP %.9g %.9g %.9g %.9g\n", (double)g_s.viewport[0], (double)g_s.viewport[1],
            (double)g_s.viewport[2], (double)g_s.viewport[3]);
    fprintf(g_design, "SC %u %u %u %u\n", (unsigned)g_s.scissor[0], (unsigned)g_s.scissor[1],
            (unsigned)g_s.scissor[2], (unsigned)g_s.scissor[3]);
    fprintf(g_design, "B %u\n", g_s.blend);
}

static void draw(void) {
    if (g_design != NULL) {
        unsigned i;

        design_state();
        fprintf(g_design, "D 0 %u %s\n", g_n, g_tag);
        for (i = 0; i < g_n; i++) {
            const WlGxDirectVertex *v = &g_v[i];

            fprintf(g_design, "V %.9g %.9g %.9g %u %u %u %u\n", (double)v->position[0], (double)v->position[1],
                    (double)v->position[2], v->color[0][0], v->color[0][1], v->color[0][2], v->color[0][3]);
        }
    }
    wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, g_v, g_n);
    g_n = 0;
}

static uint32_t grey(unsigned i) {
    uint32_t c = 64u + 16u * (i % 12u);

    return c << 24 | c << 16 | (255u - c) << 8 | 0xFFu;
}

// a screen-space quadrilateral a b c d (two triangles: a b c, a c d) at depth d, one colour
static void quad4(const float p[4][2], float d, uint32_t rgba) {
    unsigned i;
    static const unsigned order[6] = {0, 1, 2, 0, 2, 3};

    for (i = 0; i < 6u; i++) {
        sv(p[order[i]][0], p[order[i]][1], d, rgba);
    }
    draw();
}

// ---- edges: the subpixel grid, the sample point, the ties --------------------------------------------

enum { PHASES = 96 };

// 96 parallelograms 3 wide, cell k's left edge from (8 + 6 k + k / 96, 8) to one pixel right of that at row 264
// (one pixel over 256 rows), its right edge 3 to the right: the rows of column 8 + 6 k (left) and 11 + 6 k
// (right) that are drawn say where each edge crosses the sample, to 1/256 of a pixel
static void c_edge_slant_x(void) {
    unsigned k;

    setup(false);
    for (k = 0; k < PHASES; k++) {
        float cx = 8.0f + 6.0f * (float)k, f = (float)k / (float)PHASES, x0 = cx + f;
        float p[4][2] = {{x0, 8.0f}, {x0 + 3.0f, 8.0f}, {x0 + 4.0f, 264.0f}, {x0 + 1.0f, 264.0f}};

        tag("sweep=slant_x k=%u", k);
        quad4((const float (*)[2])p, 0.5f, grey(k));
    }
}

// the same leaning down one row over 256 columns: cell k's top edge from (24 + 320 (k & 1), 4 + 9 (k / 2) +
// k / 96) to one row lower at 256 columns right, its bottom edge 3 rows below
static void c_edge_slant_y(void) {
    unsigned k;

    setup(false);
    for (k = 0; k < PHASES; k++) {
        float x0 = 24.0f + 320.0f * (float)(k & 1u), y0 = 4.0f + 9.0f * (float)(k >> 1) + (float)k / (float)PHASES;
        float p[4][2] = {{x0, y0}, {x0 + 256.0f, y0 + 1.0f}, {x0 + 256.0f, y0 + 4.0f}, {x0, y0 + 3.0f}};

        tag("sweep=slant_y k=%u", k);
        quad4((const float (*)[2])p, 0.5f, grey(k));
    }
}

// edge_slant_x's parallelograms in perspective (every corner at one w, 128 rows a pixel): row band 0 (rows 8..136)
// at w 7, band 1 (rows 160..288) at w 113, band 2 (rows 312..440) at w 0.37: the perspective divide's arithmetic
// where a snapped position meets the grid
static void c_edge_persp(void) {
    static const float ws[3] = {7.0f, 113.0f, 0.37f};
    unsigned band, k;

    setup(true);
    for (band = 0; band < 3u; band++) {
        float y0 = 8.0f + 152.0f * (float)band, w = ws[band];

        for (k = 0; k < PHASES; k++) {
            float x0 = 8.0f + 6.0f * (float)k + (float)k / (float)PHASES;
            static const unsigned order[6] = {0, 1, 2, 0, 2, 3};
            float p[4][2] = {{x0, y0}, {x0 + 3.0f, y0}, {x0 + 4.0f, y0 + 128.0f}, {x0 + 1.0f, y0 + 128.0f}};
            unsigned i;

            tag("sweep=persp_x band=%u k=%u w=%.9g", band, k, (double)w);
            for (i = 0; i < 6u; i++) {
                pv(p[order[i]][0], p[order[i]][1], w, grey(k));
            }
            draw();
        }
    }
}

// upright rectangles 3 wide from x = 8 + 6 k + k / 96 (rows 8..24), and level ones 3 high from y = 40 + 6 (k %
// 24) + k / 96 (16 columns from 8 + 160 (k / 24)): each side's threshold at the 96 phases of a pixel, ties
// included (k / 96 holds every twelfth and sixteenth)
static void c_edge_phase(void) {
    unsigned k;

    setup(false);
    for (k = 0; k < PHASES; k++) {
        float f = (float)k / (float)PHASES, x0 = 8.0f + 6.0f * (float)k + f;
        float p[4][2] = {{x0, 8.0f}, {x0 + 3.0f, 8.0f}, {x0 + 3.0f, 24.0f}, {x0, 24.0f}};

        tag("sweep=phase_x k=%u", k);
        quad4((const float (*)[2])p, 0.5f, grey(k));
    }
    for (k = 0; k < PHASES; k++) {
        float f = (float)k / (float)PHASES, x0 = 8.0f + 160.0f * (float)(k / 24u);
        float y0 = 40.0f + 6.0f * (float)(k % 24u) + f;
        float p[4][2] = {{x0, y0}, {x0 + 16.0f, y0}, {x0 + 16.0f, y0 + 3.0f}, {x0, y0 + 3.0f}};

        tag("sweep=phase_y k=%u", k);
        quad4((const float (*)[2])p, 0.5f, grey(k));
    }
}

static const int TIE_SLOPES[12][2] = {{1, 0}, {0, 1}, {1, 1}, {1, -1}, {2, 1}, {1, 2},
                                      {2, -1}, {1, -2}, {3, 1}, {1, 3}, {3, -2}, {2, 3}};
// the shared edge's centre's place in its pixel (the candidates for the sample point, and near them)
static const float TIE_PHASES[34][2] = {
    {0.5f, 0.5f}, {7.0f / 12.0f, 7.0f / 12.0f}, {0.5f, 7.0f / 12.0f}, {7.0f / 12.0f, 0.5f},
    {0.0f, 0.0f}, {1.0f / 12.0f, 1.0f / 12.0f}, {5.0f / 12.0f, 5.0f / 12.0f}, {13.0f / 24.0f, 13.0f / 24.0f},
    {1.0f / 16.0f, 1.0f / 16.0f}, {9.0f / 16.0f, 9.0f / 16.0f}, {0.25f, 0.25f}, {0.75f, 0.75f},
    {1.0f / 3.0f, 2.0f / 3.0f}, {0.5f, 0.0f}, {0.0f, 0.5f}, {11.0f / 12.0f, 11.0f / 12.0f},
    {1.0f / 24.0f, 1.0f / 24.0f}, {0.5f + 1.0f / 96.0f, 0.5f}, {0.5f - 1.0f / 96.0f, 0.5f}, {0.5f, 0.5f + 1.0f / 96.0f},
    {0.5f, 0.5f - 1.0f / 96.0f}, {7.0f / 12.0f + 1.0f / 96.0f, 7.0f / 12.0f},
    {7.0f / 12.0f - 1.0f / 96.0f, 7.0f / 12.0f},
    {7.0f / 12.0f, 7.0f / 12.0f + 1.0f / 96.0f}, {7.0f / 12.0f, 7.0f / 12.0f - 1.0f / 96.0f}, {0.125f, 0.375f},
    {0.625f, 0.875f}, {0.2f, 0.6f}, {0.45f, 0.55f}, {0.55f, 0.45f}, {2.0f / 3.0f, 1.0f / 3.0f},
    {1.0f / 6.0f, 5.0f / 6.0f},
    {0.9f, 0.1f}, {0.3f, 0.3f},
};

// 408 cells 26 apart: two triangles, red and green (0x40 each, added), on either side of an edge of one of 12
// slopes through a point at one of 34 places in its pixel (and so through that place in every pixel it crosses
// at whole steps): a pixel drawn by both shows yellow, by neither black, and an exact tie goes to one side
static void c_fill_ties(void) {
    unsigned n;

    setup(false);
    added(true);
    for (n = 0; n < 408u; n++) {
        unsigned i = n % 24u, j = n / 24u;
        const int *sl = TIE_SLOPES[n % 12u];
        const float *ph = TIE_PHASES[n / 12u];
        int big = abs(sl[0]) > abs(sl[1]) ? abs(sl[0]) : abs(sl[1]);
        float m = big == 3 ? 2.0f : 8.0f / (float)big;
        float mx = 8.0f + 26.0f * (float)i + 12.0f + ph[0], my = 4.0f + 26.0f * (float)j + 12.0f + ph[1];
        float dx = m * (float)sl[0], dy = m * (float)sl[1];

        tag("sweep=tie n=%u sx=%d sy=%d phase=%u", n, sl[0], sl[1], n / 12u);
        // red: (M - D, M + D, M + N); green: (M + D, M - D, M - N), N = (-dy, dx)
        sv(mx - dx, my - dy, 0.5f, 0x400000FFu);
        sv(mx + dx, my + dy, 0.5f, 0x400000FFu);
        sv(mx - dy, my + dx, 0.5f, 0x400000FFu);
        sv(mx + dx, my + dy, 0.5f, 0x004000FFu);
        sv(mx - dx, my - dy, 0.5f, 0x004000FFu);
        sv(mx + dy, my - dx, 0.5f, 0x004000FFu);
        draw();
    }
}

// ---- depth ------------------------------------------------------------------------------------------

// the depth steps (of 2^-24) a pixel across x and y
static const float DEPTH_GRAD[11][2] = {{0.0f, 0.0f},     {4096.0f, 0.0f},     {0.0f, 4096.0f},    {4096.0f, 4096.0f},
                                        {-4096.0f, 2048.0f}, {65536.0f, 0.0f}, {0.0f, 65536.0f},   {16.0f, 0.0f},
                                        {0.0f, 16.0f},     {65536.0f, -32768.0f}, {-1.0f, 3.0f}};
// the vertices' places in their pixels: all whole, all at 1/24 (between twelfths), three apart, all at 3/4, 1/4
static const float DEPTH_PHASE[4][3][2] = {
    {{0.0f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}},
    {{1.0f / 24.0f, 1.0f / 24.0f}, {1.0f / 24.0f, 1.0f / 24.0f}, {1.0f / 24.0f, 1.0f / 24.0f}},
    {{0.3f, 0.7f}, {0.55f, 0.15f}, {0.9f, 0.45f}},
    {{0.75f, 0.25f}, {0.75f, 0.25f}, {0.75f, 0.25f}},
};
static const float CELL_V[3][2] = {{2.0f, 2.0f}, {37.0f, 3.0f}, {3.0f, 37.0f}};

// 176 triangles in cells of 40: a depth plane of one of 11 slopes about one of 4 bases, its vertices at one of 4
// phase sets, orthographic: the plane GX draws against the exact one through the three vertices
static void c_depth_ortho(void) {
    static const float base_big[4] = {0.2f, 0.5f, 0.75f, 0.88f}, base_small[4] = {0.01f, 0.5f, 0.99f, 0.9999f};
    unsigned n, v;

    setup(false);
    for (n = 0; n < 176u; n++) {
        float ox = 40.0f * (float)(n % 16u), oy = 40.0f * (float)(n / 16u);
        const float *g = DEPTH_GRAD[n % 11u];
        unsigned b = (n / 11u) % 4u, ph = (n / 44u) % 4u;
        float base = fabsf(g[0]) + fabsf(g[1]) <= 16.0f ? base_small[b] : base_big[b];

        tag("sweep=depth_ortho n=%u grad=%u base=%u phase=%u", n, n % 11u, b, ph);
        for (v = 0; v < 3u; v++) {
            float x = ox + CELL_V[v][0] + DEPTH_PHASE[ph][v][0], y = oy + CELL_V[v][1] + DEPTH_PHASE[ph][v][1];
            float d = base + (g[0] * (x - ox - 20.0f) + g[1] * (y - oy - 20.0f)) * (1.0f / 16777216.0f);

            sv(x, y, d, grey(n));
        }
        draw();
    }
}

static const float DEPTH_W[8][3] = {{1.0f, 1.0f, 1.0f},     {1.0f, 4.0f, 16.0f},      {1.0f, 2.0f, 3.0f},
                                    {0.2f, 0.5f, 1.0f},     {10.0f, 100.0f, 1000.0f}, {1.0f, 1.001f, 1.002f},
                                    {0.11f, 0.12f, 0.13f}, {100.0f, 101.0f, 400.0f}};

// the same cells in perspective: the vertices' w one of 8 sets (turned among the corners), at the 4 phase sets
static void c_depth_persp(void) {
    unsigned n, v;

    setup(true);
    for (n = 0; n < 176u; n++) {
        float ox = 40.0f * (float)(n % 16u), oy = 40.0f * (float)(n / 16u);
        unsigned ws = n % 8u, ph = (n / 8u) % 4u, turn = (n / 32u) % 3u;

        tag("sweep=depth_persp n=%u wset=%u phase=%u turn=%u", n, ws, ph, turn);
        for (v = 0; v < 3u; v++) {
            float x = ox + CELL_V[v][0] + DEPTH_PHASE[ph][v][0], y = oy + CELL_V[v][1] + DEPTH_PHASE[ph][v][1];

            pv(x, y, DEPTH_W[ws][(v + turn) % 3u], grey(n));
        }
        draw();
    }
}

// a camera's matrix from world positions to what nv2a_gx sends for the perspective (X, Y, Z) = (px w, py w, -w)
// (a 90-degree field: x_eye = (px / 320 - 1) w, y_eye = (1 - py / 240) w, z_eye = -w), the eye at e, turned
// (r: world to eye, orthonormal); its inverse's application in double
typedef struct Camera {
    double r[3][3], e[3];
    float m[3][4];
} Camera;

static void camera_make(Camera *c, bool turned, double ex, double ey, double ez) {
    // (yaw 30 degrees, pitch -15: floor_matrix's numbers in gxconf.c)
    const double cy = 0.866025404, sy = 0.5, cp = 0.965925826, sp = -0.258819045;
    const double rt[3][3] = {{cy, 0.0, -sy}, {sy * sp, cp, cy * sp}, {sy * cp, -sp, cy * cp}};
    const double id[3][3] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
    double t[3][3];
    unsigned i, j;

    memcpy(c->r, turned ? rt : id, sizeof c->r);
    c->e[0] = ex;
    c->e[1] = ey;
    c->e[2] = ez;
    // (X, Y, Z) = T eye: X = 320 (x_eye - z_eye), Y = 240 (-z_eye - y_eye), Z = z_eye
    for (j = 0; j < 3u; j++) {
        t[0][j] = 320.0 * (c->r[0][j] - c->r[2][j]);
        t[1][j] = 240.0 * (-c->r[2][j] - c->r[1][j]);
        t[2][j] = c->r[2][j];
    }
    for (i = 0; i < 3u; i++) {
        double tr = 0.0;

        for (j = 0; j < 3u; j++) {
            c->m[i][j] = (float)t[i][j];
            tr += t[i][j] * c->e[j];
        }
        c->m[i][3] = (float)-tr;
    }
}

// the world position of pixel (px, py) at w: e + r^T eye
static void camera_world(const Camera *c, double px, double py, double w, float out[3]) {
    double eye[3] = {(px / 320.0 - 1.0) * w, (1.0 - py / 240.0) * w, -w};
    unsigned i, j;

    for (i = 0; i < 3u; i++) {
        double s = c->e[i];

        for (j = 0; j < 3u; j++) {
            s += c->r[j][i] * eye[j];
        }
        out[i] = (float)s;
    }
}

// 7 rows of 48 flat squares at w 0.11 .. 1e4 (each 1.2746 times the last): sent as (px w, py w, -w) (row 0); the
// eye-space product of the processor (rows 1, 3, 5: m00 x + m01 y + m02 z + m03 in that order) and the world
// positions through the transform unit's position matrix (rows 2, 4, 6) of three cameras: turned and far from
// the origin, turned at it, far and not turned
static void c_depth_xf(void) {
    Camera cams[3];
    unsigned row, i, k, r;

    camera_make(&cams[0], true, 512.3, 37.9, -1024.7);
    camera_make(&cams[1], true, 0.0, 1.7, 0.0);
    camera_make(&cams[2], false, 512.3, 37.9, -1024.7);
    setup(true);
    for (row = 0; row < 7u; row++) {
        const Camera *c = row == 0u ? NULL : &cams[(row - 1u) / 2u];
        bool xf = row != 0u && (row & 1u) == 0u;
        float w = 0.11f;

        if (xf) {
            position_matrix((const float (*)[4])c->m);
        }
        for (i = 0; i < 48u; i++, w *= 1.2746f) {
            static const unsigned order[6] = {0, 1, 2, 0, 2, 3};
            float ox = 4.0f + 13.0f * (float)i, oy = 8.0f + 20.0f * (float)row;
            float corner[4][2] = {{ox, oy}, {ox + 11.0f, oy}, {ox + 11.0f, oy + 11.0f}, {ox, oy + 11.0f}};

            tag("sweep=depth_xf row=%u i=%u w=%.9g xf=%u", row, i, (double)w, xf ? 1u : 0u);
            for (k = 0; k < 6u; k++) {
                const float *p = corner[order[k]];

                if (c == NULL) {
                    pv(p[0], p[1], w, grey(i));
                } else {
                    float world[3];

                    camera_world(c, p[0], p[1], w, world);
                    if (xf) {
                        put(world[0], world[1], world[2], grey(i));
                    } else {
                        float e[3];

                        for (r = 0; r < 3u; r++) {
                            float s = c->m[r][0] * world[0];

                            s = s + c->m[r][1] * world[1];
                            s = s + c->m[r][2] * world[2];
                            e[r] = s + c->m[r][3];
                        }
                        put(e[0], e[1], e[2], grey(i));
                    }
                }
            }
            draw();
        }
        if (xf) {
            position_matrix(NULL);
        }
    }
}

// ---- the guard band and the clipper ----------------------------------------------------------------

static const float GUARD_X[20] = {1.25f, 1.5f, 1.75f, 1.9f, 2.05f, 2.1f, 2.2f,  2.35f, 2.5f,  2.75f,
                                  3.0f,  3.5f, 4.0f,  5.0f, 6.0f,  8.0f, 10.0f, 12.0f, 16.0f, 32.0f};
static const float FAR_X[20] = {3.0f,    10.0f,   100.0f,  1.0e3f,  1.0e4f,  1.0e5f,  1.0e6f,
                                1.0e7f,  1.0e8f,  1.0e9f,  1.0e10f, 1.0e12f, 1.0e14f, 1.0e16f,
                                1.0e18f, 1.0e20f, 1.0e24f, 1.0e28f, 1.0e32f, 1.0e36f};

// the colour step (0..255) whose value at u (0..1 of the way from 0) is closest to `frac` past a whole one
static unsigned colour_for(float u, float frac) {
    unsigned c, best = 255u;
    float best_err = 2.0f;

    for (c = 96u; c <= 255u; c++) {
        float v = (float)c * u, err = fabsf(v - floorf(v) - frac);

        if (err < best_err) {
            best_err = err;
            best = c;
        }
    }
    return best;
}

// the far end's colours of a band reaching x' (y') far: red half way between two steps where a clip point at 2 w
// (GX.pdf's guard band) would land, green on a step there (the control), blue half way where one at 4 w would;
// out of reach (far below 2 or 4), 255
static uint32_t band_colour(float far) {
    float u2 = 2.98f / (far + 0.98f), u4 = 4.98f / (far + 0.98f);
    unsigned red = far > 2.02f ? colour_for(u2, 0.5f) : 255u, green = far > 2.02f ? colour_for(u2, 0.0f) : 255u;
    unsigned blue = far > 4.02f ? colour_for(u4, 0.5f) : 255u;

    return red << 24 | green << 16 | blue << 8 | 0xFFu;
}

// a band at row centre yc (screen) of half-height h pixels from x' -0.98 dir to x' far * dir (w 1), its far end
// tilted by `tilt` far (in y'): the viewport moved so that y' 0 is at yc, the scissor the band's 11 rows; its
// near end black, its far end band_colour's. A clip point's colour rounded to a step bends the colours' line
// along the band (from 0 at the near end to the rounding's error, scaled, at the clip point): its slope says
// where the clip point is
static void band_x(unsigned b, float yc, float far, float dir, float tilt, const char *sweep) {
    const float h = 3.3f / 240.0f, xa = -0.98f * dir;
    uint32_t near_c = 0x000000FFu, far_c = band_colour(far);

    viewport(0.0f, yc - 240.0f, (float)VIEW_W, (float)VIEW_H);
    scissor(0, (uint32_t)(yc - 5.5f), VIEW_W, 11);
    tag("sweep=%s b=%u far=%.9g dir=%d tilt=%.9g", sweep, b, (double)far, dir > 0.0f ? 1 : -1, (double)tilt);
    // (A, B, F2), (A, F2, F1): A (xa, h), B (xa, -h), F1 (far, h + tilt far), F2 (far, -h + tilt far)
    cv(xa, h, 1.0f, near_c);
    cv(xa, -h, 1.0f, near_c);
    cv(far * dir, -h + tilt * far, 1.0f, far_c);
    cv(xa, h, 1.0f, near_c);
    cv(far * dir, -h + tilt * far, 1.0f, far_c);
    cv(far * dir, h + tilt * far, 1.0f, far_c);
    draw();
}

// the same upright: a band at column centre xc of half-width h pixels from y' -0.98 dir to y' far * dir
static void band_y(unsigned b, float xc, float far, float dir, const char *sweep) {
    const float h = 3.3f / 320.0f, ya = -0.98f * dir;
    uint32_t near_c = 0x000000FFu, far_c = band_colour(far);

    viewport(xc - 320.0f, 0.0f, (float)VIEW_W, (float)VIEW_H);
    scissor((uint32_t)(xc - 8.0f), 0, 16, FULL_H);
    tag("sweep=%s b=%u far=%.9g dir=%d tilt=0", sweep, b, (double)far, dir > 0.0f ? 1 : -1);
    cv(h, ya, 1.0f, near_c);
    cv(-h, ya, 1.0f, near_c);
    cv(-h, far * dir, 1.0f, far_c);
    cv(h, ya, 1.0f, near_c);
    cv(-h, far * dir, 1.0f, far_c);
    cv(h, far * dir, 1.0f, far_c);
    draw();
}

// 40 bands, 11 rows each from row 4: far ends at x' 1.25 .. 32 w to the right (bands 0..19) and to the left
static void c_guard_end(void) {
    unsigned b;

    setup(true);
    for (b = 0; b < 40u; b++) {
        band_x(b, 4.0f + 11.0f * (float)b + 5.5f, GUARD_X[b % 20u], b < 20u ? 1.0f : -1.0f, 0.0f, "guard_x");
    }
}

// 40 upright bands, 16 columns each: far ends at y' 1.25 .. 32 w upward (bands 0..19) and downward
static void c_guard_end_y(void) {
    unsigned b;

    setup(true);
    for (b = 0; b < 40u; b++) {
        band_y(b, 16.0f * (float)b + 8.0f, GUARD_X[b % 20u], b < 20u ? 1.0f : -1.0f, "guard_y");
    }
}

// 40 bands with far ends at x' 3 .. 1e36 w, right and left, tilted 0.004 of the way (two rows across the screen)
static void c_clip_far(void) {
    unsigned b;

    setup(true);
    for (b = 0; b < 40u; b++) {
        band_x(b, 4.0f + 11.0f * (float)b + 5.5f, FAR_X[b % 20u], b < 20u ? 1.0f : -1.0f, 0.004f, "far_x");
    }
}

static const float NEAR_K[13] = {1.0e-4f, 1.0e-3f, 0.01f, 0.1f, 0.5f, 1.0f, 2.0f, 10.0f, 100.0f, 1.0e3f, 1.0e4f,
                                 1.0e5f, 1.0e6f};
static const float NEAR_U[3] = {0.3f, 5.0f, 1000.0f};

// 39 bands across w = 0: corners A (-0.9, h) and B (-0.9, -h) at w 1 (red), C (xc, 0) behind the eye at w -k
// (green), xc chosen so that the edges' cut by the near plane (w 0.1: t = 0.9 / (1 + k) of the way to C) lands
// at x'/w = u: mid-screen (0.3), beyond the guard band (5), far beyond (1000); k from 1e-4 to 1e6
static void c_clip_near(void) {
    const float h = 3.3f / 240.0f, xa = -0.9f;
    unsigned b;

    setup(true);
    for (b = 0; b < 39u; b++) {
        float k = NEAR_K[b % 13u], u = NEAR_U[b / 13u], t = 0.9f / (1.0f + k), xc = xa + (0.1f * u - xa) / t;
        float yc = 4.0f + 11.0f * (float)b + 5.5f;

        viewport(0.0f, yc - 240.0f, (float)VIEW_W, (float)VIEW_H);
        scissor(0, (uint32_t)(yc - 5.5f), VIEW_W, 11);
        tag("sweep=near b=%u k=%.9g u=%.9g", b, (double)k, (double)u);
        cv(xa, h, 1.0f, 0xFF0000FFu);
        cv(xa, -h, 1.0f, 0xFF0000FFu);
        cv(xc, 0.0f, -k, 0x00FF00FFu);
        draw();
    }
}

// ---- the viewport and the scissor ---------------------------------------------------------------------

// 384 cells 26 apart: a viewport about 16 square at a fractional origin and size (each a step of 1/96 of its
// own sequence), the scissor the cell, the whole projection's square drawn (the viewport's edges)
static void c_viewport_frac(void) {
    static const float quad[4][2] = {{0.0f, 0.0f}, {(float)VIEW_W, 0.0f}, {(float)VIEW_W, (float)VIEW_H},
                                     {0.0f, (float)VIEW_H}};
    unsigned n;

    setup(false);
    for (n = 0; n < 384u; n++) {
        unsigned i = n % 24u, j = n / 24u;
        float fx = (float)(n % 96u) / 96.0f, fy = (float)((n * 5u) % 96u) / 96.0f;
        float gw = (float)((n * 7u) % 96u) / 96.0f, gh = (float)((n * 11u) % 96u) / 96.0f;
        uint32_t ox = 8u + 26u * i, oy = 4u + 26u * j;

        viewport((float)ox + 4.0f + fx, (float)oy + 4.0f + fy, 16.0f + gw, 16.0f + gh);
        scissor(ox, oy, 25, 25);
        tag("sweep=viewport n=%u", n);
        quad4(quad, 0.5f, grey(n));
    }
}

// 48 scissor boxes of 1 .. 34 pixels over cells 78 by 72, a quad over each cell
static void c_scissor(void) {
    static const uint32_t size[8] = {1, 2, 3, 4, 5, 8, 13, 34};
    unsigned n;

    setup(false);
    for (n = 0; n < 48u; n++) {
        uint32_t ox = 8u + 78u * (n % 8u), oy = 8u + 72u * (n / 8u);
        float p[4][2] = {{(float)ox, (float)oy}, {(float)ox + 70.0f, (float)oy}, {(float)ox + 70.0f, (float)oy + 66.0f},
                         {(float)ox, (float)oy + 66.0f}};

        scissor(ox + n % 3u, oy + n % 5u, size[n % 8u], size[(n * 3u + n / 8u) % 8u]);
        tag("sweep=scissor n=%u", n);
        quad4((const float (*)[2])p, 0.5f, grey(n));
    }
}

#define CASE(name, x, y, w, h) {#name, c_##name, x, y, w, h}
static const Case CASES[] = {
    CASE(edge_slant_x, 0, 0, 640, 272),
    CASE(edge_slant_y, 0, 0, 640, FULL_H),
    CASE(edge_phase, 0, 0, 640, 192),
    CASE(edge_persp, 0, 0, 640, FULL_H),
    CASE(fill_ties, 0, 0, 640, FULL_H),
    CASE(depth_ortho, 0, 0, 640, 440),
    CASE(depth_persp, 0, 0, 640, 440),
    CASE(depth_xf, 0, 0, 640, 152),
    CASE(guard_end, 0, 0, 640, FULL_H),
    CASE(guard_end_y, 0, 0, 640, FULL_H),
    CASE(clip_far, 0, 0, 640, FULL_H),
    CASE(clip_near, 0, 0, 640, FULL_H),
    CASE(viewport_frac, 0, 0, 640, FULL_H),
    CASE(scissor, 0, 0, 640, FULL_H),
};
#undef CASE

enum { CASE_COUNT = sizeof CASES / sizeof CASES[0] };

unsigned wlt_gxconf_count(void) {
    return CASE_COUNT;
}

const char *wlt_gxconf_name(unsigned i) {
    return i < CASE_COUNT ? CASES[i].name : NULL;
}

// ---- the run (gxconf.c's, the window read at every pixel) ---------------------------------------------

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

static bool write_case(FILE *f, unsigned i, const Case *c, uint32_t flags, uint32_t n, const uint32_t *samples,
                       uint32_t runs) {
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
        head[2 + k] = (uint32_t)name[4 * k] << 24 | (uint32_t)name[4 * k + 1] << 16 | (uint32_t)name[4 * k + 2] << 8 |
                      name[4 * k + 3];
    }
    head[10] = c->x;
    head[11] = c->y;
    head[12] = c->w;
    head[13] = c->h;
    head[14] = 1; // (every pixel)
    head[15] = flags;
    head[16] = CLEAR_RGBA;
    head[17] = CLEAR_Z;
    head[18] = n;
    head[19] = runs;
    return write_words(f, head, 20) && write_words(f, samples, 3u * (size_t)runs) && fflush(f) == 0;
}

int wlt_gxconf_run(const char *path, unsigned platform, unsigned first, unsigned count, WlGxConfLog log, void *user) {
    FILE *f = NULL;
    uint32_t *samples;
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
    samples = malloc((size_t)640u * FULL_H * 3u * sizeof *samples);
    if (samples == NULL) {
        say(log, user, "GXCONF no memory");
        if (f != NULL) {
            fclose(f);
        }
        return -1;
    }
    for (i = first; i < CASE_COUNT && i - first < count; i++) {
        const Case *c = &CASES[i];
        uint32_t n = (uint32_t)c->w * c->h, covered = 0, zmin = 0xFFFFFFu, zmax = 0, hash = 2166136261u, x, y;
        uint32_t runs = 0, flags;
        uint64_t t0 = wl_platform_time_ms();
        bool synced;

        say(log, user, "GXCONF case %u %s", i, c->name);
        if (g_design != NULL) {
            fprintf(g_design, "C %u %s\n", i, c->name);
        }
        wl_gx_set_efb_alpha(false);
        wl_gx_begin_frame(CLEAR_RGBA);
        c->draw();
        synced = wl_gx_sync();
        for (y = 0; y < c->h; y++) {
            for (x = 0; x < c->w; x++) {
                int px = (int)(c->x + x), py = (int)(c->y + y);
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
        say(log, user, "GXCONF %u %s: %u of %u drawn, depth %06x..%06x, hash %08x, %u runs, %u ms%s", i, c->name,
            (unsigned)covered, (unsigned)n, (unsigned)(covered != 0u ? zmin : 0u), (unsigned)zmax, (unsigned)hash,
            (unsigned)runs, (unsigned)(wl_platform_time_ms() - t0), synced ? "" : ", GPU TIMEOUT");
        if (f != NULL && !write_case(f, i, c, flags, n, samples, runs)) {
            say(log, user, "GXCONF write failed at case %u", i);
            fclose(f);
            free(samples);
            return -1;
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
