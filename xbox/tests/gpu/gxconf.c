// SPDX-License-Identifier: MIT
// GX's own arithmetic against wl/gxsoft's (gxconf.h): the cases, each a function that sets the GX state nv2a_gx.c
// sets for a draw and sends its vertices, and the run that reads each case's window of the EFB back into the file.
// The numbers sent are made here with single-precision products and sums only (no contraction: the targets
// build this file with -ffp-contract=off), so the console and the host send the same bits.
#include "xbox/tests/gpu/gxconf.h"
#include "xbox/tests/gpu/gxconf_vcache.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/codec/gx_tex.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/platform.h"
#include "wl/platform/tev.h"
#include "xbox/gpu/nv2a_clip.h"
#include "xbox/gpu/nv2a_gx.h"

enum {
    VIEW_W = 640,
    VIEW_H = 480,
    // a window of the whole picture stops above the shortest EFB a video mode gives (448 lines)
    FULL_H = 448,
    RAMP = 256,    // the ramp texture: texel (x, y) is (x, y, 128, 255)
    TILE = 64,     // the repeating one: texel (x, y) is (4 x, 4 y, 255 - 4 x, 255)
    MAX_VERTS = 64
};

#define CLEAR_RGBA 0x200818FFu
#define CLEAR_Z 0xFFFFFFu

// the depth fit most cases load: near 0.1, far 1000 (Direct3D's z = f / (f - n) (1 - n / w))
#define FIT_A (1000.0f / (1000.0f - 0.1f))
#define FIT_B (-(1000.0f / (1000.0f - 0.1f)) * 0.1f)

typedef struct Case {
    const char *name;
    void (*draw)(void);
    uint16_t x, y, w, h;
    uint8_t step;
    bool rgba6;
    uint32_t clear;
} Case;

static WlGxTexObj g_ramp, g_tile;
static void *g_ramp_image, *g_tile_image;
static WlGxDirectVertex g_v[MAX_VERTS];
static unsigned g_n;
// the cut forms: draw() sends a case's triangles through nv2a_gx.c's geometry cut (nv2a_clip.h) first, from GX's
// clip space of the positions sent (the projection loaded, times the position matrix where one is)
static bool g_cutting;
static float g_projection[4][4], g_clip[4][4];

// ---- the state and the vertices ---------------------------------------------------------------------

static const uint32_t RED = 0xFF0000FFu, GREEN = 0x00FF00FFu, BLUE = 0x0000FFFFu, WHITE = 0xFFFFFFFFu;

static void layout(unsigned colors, unsigned texcoords, unsigned projected) {
    WlGxDirectLayout l;

    memset(&l, 0, sizeof l);
    l.colors = (uint8_t)colors;
    l.texcoords = (uint8_t)texcoords;
    l.texcoords_projected = (uint8_t)projected;
    wl_gx_direct_layout(&l);
}

// nv2a_gx's state for a draw over the 640 x 480 picture: no blending, the depth written (test always), culling
// off, the vertex colour (texture: the texture's colour at coordinate 0)
static void setup(const WlGxTexObj *texture, bool projected) {
    WlTevProgram tev;

    wl_gx_direct_begin();
    wl_gx_direct_viewport(0.0f, 0.0f, (float)VIEW_W, (float)VIEW_H);
    wl_gx_direct_scissor(0, 0, VIEW_W, VIEW_H);
    wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    wl_gx_direct_zmode(true, WL_GX_ALWAYS, true);
    wl_gx_direct_zcompare_early(true);
    wl_gx_direct_alpha_compare(WL_GX_ALWAYS, 0);
    wl_gx_direct_color_update(true, true);
    wl_gx_direct_cull(WL_GX_CULL_NONE);
    if (texture != NULL) {
        layout(0, projected ? 0u : 1u, projected ? 1u : 0u);
        wl_gx_direct_texture(0, texture, NULL, NULL);
        wl_tev_recipe(&tev, WL_GX_RECIPE_TEX_REPLACE);
    } else {
        layout(1, 0, 0);
        wl_tev_recipe(&tev, WL_GX_RECIPE_VERTEX_COLOR);
    }
    wl_tev_apply_unchecked(&tev);
    g_n = 0;
}

static void perspective(bool window_cull, float a, float b) {
    float m[4][4];

    wl_nv2a_gx_projection_matrix(true, window_cull, a, b, 0.0f, (float)VIEW_W, (float)VIEW_H, m);
    wl_gx_direct_projection((const float (*)[4])m, false);
    memcpy(g_projection, m, sizeof m);
    memcpy(g_clip, m, sizeof m);
}

static void orthographic(void) {
    float m[4][4];

    wl_nv2a_gx_projection_matrix(false, false, 0.0f, 0.0f, 0.0f, (float)VIEW_W, (float)VIEW_H, m);
    wl_gx_direct_projection((const float (*)[4])m, true);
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
static WlGxDirectVertex *pv(float px, float py, float w, uint32_t rgba) {
    return put(px * w, py * w, -w, rgba);
}

// a perspective vertex at clip-space (xc, yc, ., w) (any w: behind the eye, 0): x' = xc and y' = yc through
// projection_load's matrix, (X, Y) = ((xc + w) W / 2, (w - yc) H / 2), Z = -w
static WlGxDirectVertex *cv(float xc, float yc, float w, uint32_t rgba) {
    return put((xc + w) * (0.5f * (float)VIEW_W), (w - yc) * (0.5f * (float)VIEW_H), -w, rgba);
}

// a screen-space vertex: pixel (px, py) at depth d (0..1): (px, py, d - 1) through the orthographic projection
static WlGxDirectVertex *sv(float px, float py, float d, uint32_t rgba) {
    return put(px, py, d - 1.0f, rgba);
}

static void st(WlGxDirectVertex *v, float s, float t) {
    v->texcoord[0][0] = s;
    v->texcoord[0][1] = t;
}

static void stq(WlGxDirectVertex *v, float s, float t, float q) {
    v->texcoord[0][0] = s;
    v->texcoord[0][1] = t;
    v->texcoord_q[0] = q;
}

// a cut's triangles back into vertices: the position, the colour, the first coordinate (s, t)
static void cut_emit(void *user, const uint32_t *const *words, unsigned n) {
    static WlGxDirectVertex out[WL_NV2A_CLIP_OUT];
    unsigned i;

    (void)user;
    for (i = 0; i < n && i < WL_NV2A_CLIP_OUT; i++) {
        memset(&out[i], 0, sizeof out[i]);
        memcpy(&out[i].position[0], &words[i][0], sizeof(float));
        memcpy(&out[i].position[1], &words[i][1], sizeof(float));
        memcpy(&out[i].position[2], &words[i][2], sizeof(float));
        out[i].color[0][0] = (uint8_t)(words[i][3] >> 24);
        out[i].color[0][1] = (uint8_t)(words[i][3] >> 16);
        out[i].color[0][2] = (uint8_t)(words[i][3] >> 8);
        out[i].color[0][3] = (uint8_t)words[i][3];
        memcpy(&out[i].texcoord[0][0], &words[i][4], sizeof(float));
        memcpy(&out[i].texcoord[0][1], &words[i][5], sizeof(float));
    }
    wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, out, i);
}

// A triangle list through the geometry's cut as nv2a_gx.c makes it for a draw (clip_plan: the colours' cut off,
// as for a draw that writes the depth): a triangle with a corner NaN dropped, one across GX's near plane or beyond
// its clipper's range cut to the near plane (inset) and the guard band (1.875 w), the others sent as they are.
static void draw_cut(void) {
    static WlNv2aClip clip;
    static uint32_t words[MAX_VERTS][6];
    const uint32_t *list[MAX_VERTS];
    WlNv2aClipForm form;
    unsigned i;

    memset(&form, 0, sizeof form);
    memcpy(form.m, g_clip, sizeof form.m);
    form.prim = WL_GX_DIRECT_TRIANGLES;
    form.words = 6;
    form.color_at = 3;
    form.colors = 1;
    for (i = 0; i < g_n; i++) {
        const WlGxDirectVertex *v = &g_v[i];

        memcpy(&words[i][0], &v->position[0], sizeof(float));
        memcpy(&words[i][1], &v->position[1], sizeof(float));
        memcpy(&words[i][2], &v->position[2], sizeof(float));
        words[i][3] = (uint32_t)v->color[0][0] << 24 | (uint32_t)v->color[0][1] << 16 | (uint32_t)v->color[0][2] << 8 |
                      v->color[0][3];
        memcpy(&words[i][4], &v->texcoord[0][0], sizeof(float));
        memcpy(&words[i][5], &v->texcoord[0][1], sizeof(float));
        list[i] = words[i];
    }
    wl_nv2a_clip_begin(&clip, &form, WL_NV2A_CLIP_GEOMETRY, cut_emit, NULL);
    if (wl_nv2a_clip_scan(&clip, list, g_n)) {
        wl_nv2a_clip_tail(&clip, list, g_n);
    } else {
        wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, g_v, g_n);
    }
    wl_nv2a_clip_end(&clip);
}

static void draw(WlGxDirectPrim prim) {
    if (g_cutting && prim == WL_GX_DIRECT_TRIANGLES) {
        draw_cut();
    } else {
        wl_gx_direct_draw(prim, g_v, g_n);
    }
    g_n = 0;
}

// a screen-space quad (x0, y0)-(x1, y1) at depth d, one colour, as two triangles
static void quad_screen(float x0, float y0, float x1, float y1, float d, uint32_t rgba) {
    sv(x0, y0, d, rgba);
    sv(x1, y0, d, rgba);
    sv(x1, y1, d, rgba);
    sv(x0, y0, d, rgba);
    sv(x1, y1, d, rgba);
    sv(x0, y1, d, rgba);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// a perspective quad on the screen (x0, y0)-(x1, y1), every vertex at w
static void quad_w(float x0, float y0, float x1, float y1, float w, uint32_t rgba) {
    pv(x0, y0, w, rgba);
    pv(x1, y0, w, rgba);
    pv(x1, y1, w, rgba);
    pv(x0, y0, w, rgba);
    pv(x1, y1, w, rgba);
    pv(x0, y1, w, rgba);
    draw(WL_GX_DIRECT_TRIANGLES);
}

static uint32_t grey(unsigned i) {
    uint32_t c = 40u + 20u * i;

    return c << 24 | c << 16 | (255u - c) << 8 | 0xFFu;
}

// ---- the cases ---------------------------------------------------------------------------------------

// a triangle in front of the eye at w 1: coverage, the colours' interpolation, a flat depth
static void c_tri_basic(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    pv(100.0f, 100.0f, 1.0f, RED);
    pv(300.0f, 120.0f, 1.0f, GREEN);
    pv(180.0f, 300.0f, 1.0f, BLUE);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// the same on the screen at w 1, 4 and 16: the colours across a perspective triangle (HW2 errata 1.2: run
// linearly on the screen), the depth's interpolation
static void c_tri_depth_colour(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    pv(100.0f, 100.0f, 1.0f, RED);
    pv(300.0f, 120.0f, 4.0f, GREEN);
    pv(180.0f, 300.0f, 16.0f, BLUE);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// the ramp across the same triangle: perspective-correct texture coordinates (nearest texel)
static void c_tex_persp(void) {
    setup(&g_ramp, false);
    perspective(false, FIT_A, FIT_B);
    st(pv(100.0f, 100.0f, 1.0f, WHITE), 0.0f, 0.0f);
    st(pv(300.0f, 120.0f, 4.0f, WHITE), 1.0f, 0.0f);
    st(pv(180.0f, 300.0f, 16.0f, WHITE), 0.0f, 1.0f);
    draw(WL_GX_DIRECT_TRIANGLES);
}

static const float LADDER_W[10] = {0.1001f, 0.11f, 0.2f, 0.5f, 1.0f, 4.0f, 32.0f, 256.0f, 4096.0f, 65536.0f};
static const float WINDOW_W[10] = {0.1001f, 0.5f, 10.0f, 100.0f, 500.0f, 999.0f, 1030.0f, 1039.0f, 1050.0f, 2000.0f};

// ten quads from the near plane out to w 65536: the depth GX stores at each (24 bits)
static void c_depth_ladder(void) {
    unsigned i;

    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    for (i = 0; i < 10u; i++) {
        quad_w(8.0f + 62.0f * (float)i, 200.0f, 56.0f + 62.0f * (float)i, 248.0f, LADDER_W[i], grey(i));
    }
}

// the same under the depth window's scale (depth_window_culls: GX clips at the far plane, depth 1 + 2^-18 of the fit:
// w 1039.66 here), w 1030 and 1039 in front of it, 1050 and 2000 beyond
static void c_depth_ladder_window(void) {
    unsigned i;

    setup(NULL, false);
    perspective(true, FIT_A, FIT_B);
    for (i = 0; i < 10u; i++) {
        quad_w(8.0f + 62.0f * (float)i, 200.0f, 56.0f + 62.0f * (float)i, 248.0f, WINDOW_W[i], grey(i));
    }
}

static const float ORTHO_D[10] = {-0.001f, 0.0f, 1.0e-7f, 0.25f, 0.5f, 0.75f, 0.9999999f, 1.0f, 1.0001f, 1.5f};

// screen-space quads at depths from below 0 to beyond 1 (the near and far planes of the orthographic draw)
static void c_depth_ortho(void) {
    unsigned i;

    setup(NULL, false);
    orthographic();
    for (i = 0; i < 10u; i++) {
        quad_screen(8.0f + 62.0f * (float)i, 200.0f, 56.0f + 62.0f * (float)i, 248.0f, ORTHO_D[i], grey(i));
    }
}

// a floor from just past the near plane to w 2000: the depth across a steep triangle
static void c_depth_floor(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    pv(0.0f, 470.0f, 0.15f, RED);
    pv(640.0f, 470.0f, 0.15f, GREEN);
    pv(320.0f, 250.0f, 2000.0f, BLUE);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// a vertex in front of the eye but nearer than the near plane (w 0.05 < 0.1): clipped at the near plane
static void c_near_clip(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    pv(150.0f, 150.0f, 1.0f, RED);
    pv(450.0f, 170.0f, 1.0f, GREEN);
    pv(320.0f, 400.0f, 0.05f, BLUE);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// a floor triangle across w = 0: two corners ahead, one behind the eye at w -k (below it: clip y negative)
static void straddle(float k, bool texture) {
    WlGxDirectVertex *a, *b, *c;

    setup(texture ? &g_ramp : NULL, false);
    perspective(false, FIT_A, FIT_B);
    a = cv(-0.6f, -0.5f, 1.0f, RED);
    b = cv(0.6f, -0.4f, 1.2f, GREEN);
    c = cv(0.1f * k, -0.5f * k, -k, BLUE);
    if (texture) {
        st(a, 0.0f, 0.0f);
        st(b, 1.0f, 0.0f);
        st(c, 0.5f, 1.0f);
    }
    draw(WL_GX_DIRECT_TRIANGLES);
}

// one corner behind the eye, at w -0.01, -1, -100, -10000
static void c_straddle_001(void) {
    straddle(0.01f, false);
}
static void c_straddle_1(void) {
    straddle(1.0f, false);
}
static void c_straddle_100(void) {
    straddle(100.0f, false);
}
static void c_straddle_1e4(void) {
    straddle(10000.0f, false);
}

// two corners behind the eye
static void c_straddle_two(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    cv(0.0f, -0.3f, 1.0f, RED);
    cv(-0.4f, -0.9f, -0.5f, GREEN);
    cv(0.5f, -0.8f, -2.0f, BLUE);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// the ramp across straddle_1's triangle: texture coordinates clipped at the near plane
static void c_straddle_tex(void) {
    straddle(1.0f, true);
}

// a triangle in front of the eye with one corner at clip (xc, yc), beyond the guard band (+-2 w): truly clipped.
// Its other two make an edge across the way to it (x' -0.5 for a corner far in x, y' -0.5 for one far in y)
static void beyond_guard(float xc, float yc) {
    bool far_x = fabsf(xc) >= fabsf(yc);

    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    cv(-0.5f, -0.5f, 1.0f, RED);
    cv(far_x ? -0.5f : 0.5f, far_x ? 0.5f : -0.5f, 1.0f, GREEN);
    cv(xc, yc, 1.0f, BLUE);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// the far corner at x' 3 w, 1000 w, 1e7 w, y' 1000 w, and (1e20, 1e19)
static void c_guard_x3(void) {
    beyond_guard(3.0f, 0.0f);
}
static void c_guard_x1e3(void) {
    beyond_guard(1000.0f, 0.2f);
}
static void c_guard_x1e7(void) {
    beyond_guard(1.0e7f, 0.2f);
}
static void c_guard_y1e3(void) {
    beyond_guard(0.2f, 1000.0f);
}
static void c_guard_huge(void) {
    beyond_guard(1.0e20f, 1.0e19f);
}

// a triangle far beyond the guard band on every side, over the whole screen: no crack, no gap
static void c_guard_cover(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    cv(-1.0e4f, -1.0e4f, 1.0f, RED);
    cv(1.0e4f, -1.0e4f, 1.0f, GREEN);
    cv(0.0f, 1.0e4f, 1.0f, BLUE);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// a triangle off the screen on three sides but within the guard band: not clipped, scissored
static void c_inside_guard(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    cv(-1.9f, -0.2f, 1.0f, RED);
    cv(1.9f, -0.9f, 1.0f, GREEN);
    cv(0.1f, 1.95f, 1.0f, BLUE);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// a thin sliver from the screen to x' 1e5 w: a streak to the horizon
static void c_sliver(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    cv(-0.2f, 0.0f, 1.0f, RED);
    cv(-0.19f, 0.01f, 1.0f, GREEN);
    cv(1.0e5f, 2000.0f, 1.0f, BLUE);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// a thin sliver whose far corner is just behind the eye (w -0.001)
static void c_sliver_w0(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    cv(-0.2f, 0.0f, 1.0f, RED);
    cv(-0.18f, 0.01f, 1.0f, GREEN);
    cv(0.5f, 0.3f, -0.001f, BLUE);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// the camera's matrix for the floor (xf_prepare's form: (X, Y, Z) = (px w, py w, -w) from a world position):
// eye 1.7 above the floor, turned 30 degrees, looking 15 degrees down, a 70-degree vertical field
static void floor_matrix(float m[3][4]) {
    const float yaw = 0.5235988f, pitch = -0.2617994f, fy = 1.4281480f, fx = 1.4281480f * 0.75f;
    float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch);
    // eye from world: rotate by -yaw about y, then by -pitch about x, after moving the eye to the origin
    float e[3][4] = {
        {cy, 0.0f, -sy, 0.0f},
        {sy * sp, cp, cy * sp, 0.0f},
        {sy * cp, -sp, cy * cp, 0.0f},
    };
    unsigned c;

    for (c = 0; c < 3u; c++) {
        // (the eye at (0, 1.7, 0): the translation is -E (0, 1.7, 0))
        e[c][3] = -(e[c][1] * 1.7f);
    }
    // X = W/2 (fx x_eye + w), Y = H/2 (w - fy y_eye), Z = z_eye (w = -z_eye)
    for (c = 0; c < 4u; c++) {
        m[0][c] = 0.5f * (float)VIEW_W * (fx * e[0][c] - e[2][c]);
        m[1][c] = 0.5f * (float)VIEW_H * (-e[2][c] - fy * e[1][c]);
        m[2][c] = e[2][c];
    }
}

static const float FLOOR[4][2] = {{-40.0f, -40.0f}, {40.0f, -40.0f}, {40.0f, 40.0f}, {-40.0f, 40.0f}};
static const uint32_t FLOOR_RGBA[4] = {0xFF0000FFu, 0x00FF00FFu, 0x0000FFFFu, 0xFFFF00FFu};
static const unsigned FLOOR_TRIS[6] = {0, 1, 2, 0, 2, 3};

// the floor 80 wide around the eye, through the transform unit's position matrix (xf: an XF plan's draw) or its
// positions made by the processor (as vertices_pack sends them); its corners' colours or one (rgba not 0)
static void floor_pass(bool xf, uint32_t rgba) {
    float m[3][4];
    unsigned i, r;

    floor_matrix(m);
    if (xf) {
        unsigned c;

        wl_gx_direct_position_matrix((const float (*)[4])m);
        // (the cut's clip space: the projection times the position matrix, as nv2a_gx.c's clip_space_of)
        for (r = 0; r < 4u; r++) {
            for (c = 0; c < 4u; c++) {
                g_clip[r][c] = g_projection[r][0] * m[0][c] + g_projection[r][1] * m[1][c] + g_projection[r][2] * m[2][c] +
                               (c == 3u ? g_projection[r][3] : 0.0f);
            }
        }
    }
    for (i = 0; i < 6u; i++) {
        const float *f = FLOOR[FLOOR_TRIS[i]];
        uint32_t c = rgba != 0u ? rgba : FLOOR_RGBA[FLOOR_TRIS[i]];

        if (xf) {
            put(f[0], 0.0f, f[1], c);
        } else {
            float p[3];

            for (r = 0; r < 3u; r++) {
                p[r] = m[r][0] * f[0] + m[r][2] * f[1] + m[r][3];
            }
            put(p[0], p[1], p[2], c);
        }
    }
    draw(WL_GX_DIRECT_TRIANGLES);
    if (xf) {
        wl_gx_direct_position_matrix(NULL);
        memcpy(g_clip, g_projection, sizeof g_clip);
    }
}

// the floor through the transform unit: it runs behind the eye on every side, so it is clipped at the near
// plane in the transform unit
static void c_xf_floor(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    floor_pass(true, 0);
}

// the same floor from the processor's positions: the transform unit's product against the processor's
static void c_xf_floor_cpu(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    floor_pass(false, 0);
}

// two passes over the floor, the second LEQUAL without writing: red from the processor's positions, then
// green through the transform unit (and the other way round). Where the second pass's depth comes out farther
// than the first's, red (blue) stays: the passes of one surface nv2a_gx draws by both ways (an XF plan's and a
// made draw's) z-fight there
static void c_xf_over_cpu(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    floor_pass(false, RED);
    wl_gx_direct_zmode(true, WL_GX_LEQUAL, false);
    floor_pass(true, GREEN);
}
static void c_cpu_over_xf(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    floor_pass(true, BLUE);
    wl_gx_direct_zmode(true, WL_GX_LEQUAL, false);
    floor_pass(false, GREEN);
}

// twelve triangles around a point off the pixel grid, added (one, one) at 0x40 each: a pixel drawn twice
// shows 0x80, one missed 0 (the fill rule's cracks and overlaps)
static void c_fan(void) {
    const float cx = 320.37f, cy = 240.81f;
    unsigned i;

    setup(NULL, false);
    wl_gx_direct_blend(WL_GX_BM_BLEND, WL_GX_BL_ONE, WL_GX_BL_ONE);
    wl_gx_direct_zmode(false, WL_GX_ALWAYS, false);
    perspective(false, FIT_A, FIT_B);
    for (i = 0; i < 12u; i++) {
        float a0 = 0.5235988f * (float)i + 0.1f, a1 = 0.5235988f * (float)(i + 1u) + 0.1f;

        pv(cx, cy, 1.0f, 0x404040FFu);
        pv(cx + 30.0f * cosf(a0), cy + 30.0f * sinf(a0), 1.0f, 0x404040FFu);
        pv(cx + 30.0f * cosf(a1), cy + 30.0f * sinf(a1), 1.0f, 0x404040FFu);
    }
    draw(WL_GX_DIRECT_TRIANGLES);
}

// sixteen screen-space bars, bar k's left edge at x = 100.5 + k / 32 and its top at y = 100 + 3 k +
// k / 32: where the setup's subpixel grid and the sample point put each edge
static void c_subpixel(void) {
    unsigned k;

    setup(NULL, false);
    orthographic();
    for (k = 0; k < 16u; k++) {
        float x0 = 100.5f + (float)k / 32.0f, y0 = 100.0f + 3.0f * (float)k + (float)k / 32.0f;

        quad_screen(x0, y0, x0 + 20.0f, y0 + 2.0f, 0.5f, grey(k % 10u));
    }
}

// the first triangle through a narrow viewport (a 4:3 picture on a 16:9 screen: 480 columns from 80)
static void c_viewport_narrow(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    wl_gx_direct_viewport(80.0f, 0.0f, 480.0f, (float)VIEW_H);
    pv(100.0f, 100.0f, 1.0f, RED);
    pv(300.0f, 120.0f, 1.0f, GREEN);
    pv(180.0f, 300.0f, 1.0f, BLUE);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// a screen-space quad (100, 100)-(228, 164) of the repeating texture, s from s0 to s1 and t 0 to 1
static void tile_quad(float s0, float s1) {
    setup(&g_tile, false);
    orthographic();
    st(sv(100.0f, 100.0f, 0.5f, WHITE), s0, 0.0f);
    st(sv(228.0f, 100.0f, 0.5f, WHITE), s1, 0.0f);
    st(sv(228.0f, 164.0f, 0.5f, WHITE), s1, 1.0f);
    st(sv(100.0f, 100.0f, 0.5f, WHITE), s0, 0.0f);
    st(sv(228.0f, 164.0f, 0.5f, WHITE), s1, 1.0f);
    st(sv(100.0f, 164.0f, 0.5f, WHITE), s0, 1.0f);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// texture coordinates near GX's +-64K texels (64000 to 64128 of a 64-texel repeat), beyond them (70400),
// and an extent of 134400 texels across one primitive (over the 128K GX allows)
static void c_tex_range_64k(void) {
    tile_quad(1000.0f, 1002.0f);
}
static void c_tex_range_over(void) {
    tile_quad(1100.0f, 1102.0f);
}
static void c_tex_extent_over(void) {
    tile_quad(0.0f, 2100.0f);
}

// a projected coordinate (s, t, q) over a screen-space triangle, the third corner's q given
static void projected(float s2, float t2, float q2) {
    setup(&g_ramp, true);
    orthographic();
    stq(sv(100.0f, 100.0f, 0.5f, WHITE), 0.0f, 0.0f, 1.0f);
    stq(sv(300.0f, 100.0f, 0.5f, WHITE), 1.0f, 0.0f, 1.0f);
    stq(sv(200.0f, 300.0f, 0.5f, WHITE), s2, t2, q2);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// q 1 everywhere (the plain case), q crossing 0 inside the triangle (-0.5 at a corner), q 1e-3 at a corner
static void c_tex_q_one(void) {
    projected(0.5f, 1.0f, 1.0f);
}
static void c_tex_q_cross(void) {
    projected(-0.25f, -0.5f, -0.5f);
}
static void c_tex_q_small(void) {
    projected(0.5e-3f, 1.0e-3f, 1.0e-3f);
}

// a colour ramp 0..255 over 256 columns in the RGBA6 EFB: six bits a channel, dithered or not
static void c_rgba6_ramp(void) {
    setup(NULL, false);
    orthographic();
    sv(100.0f, 100.0f, 0.5f, 0x000000FFu);
    sv(356.0f, 100.0f, 0.5f, 0xFFFFFFFFu);
    sv(356.0f, 116.0f, 0.5f, 0xFFFFFFFFu);
    sv(100.0f, 100.0f, 0.5f, 0x000000FFu);
    sv(356.0f, 116.0f, 0.5f, 0xFFFFFFFFu);
    sv(100.0f, 116.0f, 0.5f, 0x000000FFu);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// a corner exactly at w = 0 (a direction, x' 0.3 and y' -0.5), and at w = +-1e-30
static void c_w_zero(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    cv(-0.6f, -0.5f, 1.0f, RED);
    cv(0.6f, -0.4f, 1.2f, GREEN);
    cv(0.3f, -0.5f, 0.0f, BLUE);
    draw(WL_GX_DIRECT_TRIANGLES);
}
static void c_w_tiny(void) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    cv(-0.6f, -0.5f, 1.0f, RED);
    cv(0.6f, -0.4f, 1.2f, GREEN);
    cv(0.3f, -0.5f, 1.0e-30f, BLUE);
    cv(-0.6f, 0.5f, 1.0f, RED);
    cv(0.6f, 0.4f, 1.2f, GREEN);
    cv(0.3f, 0.5f, -1.0e-30f, BLUE);
    draw(WL_GX_DIRECT_TRIANGLES);
}

// a corner at infinity, a corner NaN (beside a plain triangle, which must still be drawn)
static void bad_corner(float bad) {
    setup(NULL, false);
    perspective(false, FIT_A, FIT_B);
    pv(400.0f, 300.0f, 1.0f, GREEN);
    pv(500.0f, 300.0f, 1.0f, GREEN);
    pv(450.0f, 400.0f, 1.0f, GREEN);
    pv(100.0f, 100.0f, 1.0f, RED);
    pv(300.0f, 120.0f, 1.0f, RED);
    put(bad, 300.0f, -1.0f, BLUE);
    draw(WL_GX_DIRECT_TRIANGLES);
}
static void c_vertex_inf(void) {
    bad_corner(INFINITY);
}
static void c_vertex_nan(void) {
    bad_corner(NAN);
}

// The cut forms (guardclip): the cases GX's clipper drew otherwise than wl/gxsoft on the console, their triangles
// through nv2a_gx.c's geometry cut before they are sent (draw_cut), so that GX clips none of them: what GX then
// draws is what the title's draws now send it
#define CUT(name)                     \
    static void c_##name##_cut(void) { \
        g_cutting = true;             \
        c_##name();                   \
        g_cutting = false;            \
    }
CUT(near_clip)
CUT(straddle_001)
CUT(straddle_1)
CUT(straddle_100)
CUT(straddle_1e4)
CUT(straddle_two)
CUT(straddle_tex)
CUT(sliver_w0)
CUT(w_zero)
CUT(w_tiny)
CUT(guard_huge)
CUT(xf_floor)
CUT(xf_floor_cpu)
CUT(vertex_inf)
CUT(vertex_nan)
#undef CUT

// Where GX's clipper stops clipping right, between the console's x' 1e7 w (right) and (1e20, 1e19) w (wrong): the far
// corner at x' 1e10 .. 1e19 w (y' 0.2 w), and at (1e10, 1e9) .. (1e18, 1e17) w
static void c_guard_x1e10(void) {
    beyond_guard(1.0e10f, 0.2f);
}
static void c_guard_x1e13(void) {
    beyond_guard(1.0e13f, 0.2f);
}
static void c_guard_x1e16(void) {
    beyond_guard(1.0e16f, 0.2f);
}
static void c_guard_x1e19(void) {
    beyond_guard(1.0e19f, 0.2f);
}
static void c_guard_xy1e10(void) {
    beyond_guard(1.0e10f, 1.0e9f);
}
static void c_guard_xy1e14(void) {
    beyond_guard(1.0e14f, 1.0e13f);
}
static void c_guard_xy1e18(void) {
    beyond_guard(1.0e18f, 1.0e17f);
}

#define CASE(name, x, y, w, h, step) {#name, c_##name, x, y, w, h, step, false, CLEAR_RGBA}
static const Case CASES[] = {
    CASE(tri_basic, 96, 96, 208, 208, 1),
    CASE(tri_depth_colour, 96, 96, 208, 208, 1),
    // (the same two in the EFB nv2a_gx draws into, RGBA6_Z24, dithered)
    {"tri_basic_rgba6", c_tri_basic, 96, 96, 208, 208, 1, true, CLEAR_RGBA},
    {"tri_depth_colour_rgba6", c_tri_depth_colour, 96, 96, 208, 208, 1, true, CLEAR_RGBA},
    CASE(tex_persp, 96, 96, 208, 208, 1),
    CASE(depth_ladder, 8, 196, 624, 56, 2),
    CASE(depth_ladder_window, 8, 196, 624, 56, 2),
    CASE(depth_ortho, 8, 196, 624, 56, 2),
    CASE(depth_floor, 0, 240, 640, 240 - 32, 2),
    CASE(near_clip, 0, 0, 640, FULL_H, 2),
    CASE(straddle_001, 0, 0, 640, FULL_H, 2),
    CASE(straddle_1, 0, 0, 640, FULL_H, 2),
    CASE(straddle_100, 0, 0, 640, FULL_H, 2),
    CASE(straddle_1e4, 0, 0, 640, FULL_H, 2),
    CASE(straddle_two, 0, 0, 640, FULL_H, 2),
    CASE(straddle_tex, 0, 0, 640, FULL_H, 2),
    CASE(guard_x3, 0, 0, 640, FULL_H, 2),
    CASE(guard_x1e3, 0, 0, 640, FULL_H, 2),
    CASE(guard_x1e7, 0, 0, 640, FULL_H, 2),
    CASE(guard_y1e3, 0, 0, 640, FULL_H, 2),
    CASE(guard_huge, 0, 0, 640, FULL_H, 2),
    CASE(guard_cover, 0, 0, 640, FULL_H, 4),
    CASE(inside_guard, 0, 0, 640, FULL_H, 2),
    CASE(sliver, 0, 0, 640, FULL_H, 2),
    CASE(sliver_w0, 0, 0, 640, FULL_H, 2),
    CASE(xf_floor, 0, 0, 640, FULL_H, 2),
    CASE(xf_floor_cpu, 0, 0, 640, FULL_H, 2),
    CASE(xf_over_cpu, 0, 0, 640, FULL_H, 2),
    CASE(cpu_over_xf, 0, 0, 640, FULL_H, 2),
    {"fan", c_fan, 284, 204, 72, 72, 1, false, 0x000000FFu},
    CASE(subpixel, 96, 96, 32, 56, 1),
    CASE(viewport_narrow, 0, 0, 640, FULL_H, 2),
    CASE(tex_range_64k, 96, 96, 136, 72, 1),
    CASE(tex_range_over, 96, 96, 136, 72, 1),
    CASE(tex_extent_over, 96, 96, 136, 72, 1),
    CASE(tex_q_one, 96, 96, 208, 208, 1),
    CASE(tex_q_cross, 96, 96, 208, 208, 1),
    CASE(tex_q_small, 96, 96, 208, 208, 1),
    {"rgba6_ramp", c_rgba6_ramp, 96, 96, 264, 24, 1, true, CLEAR_RGBA},
    CASE(w_zero, 0, 0, 640, FULL_H, 2),
    CASE(w_tiny, 0, 0, 640, FULL_H, 2),
    // (guardclip: the cut forms, and where GX's clipper stops being right)
    CASE(near_clip_cut, 0, 0, 640, FULL_H, 2),
    CASE(straddle_001_cut, 0, 0, 640, FULL_H, 2),
    CASE(straddle_1_cut, 0, 0, 640, FULL_H, 2),
    CASE(straddle_100_cut, 0, 0, 640, FULL_H, 2),
    CASE(straddle_1e4_cut, 0, 0, 640, FULL_H, 2),
    CASE(straddle_two_cut, 0, 0, 640, FULL_H, 2),
    CASE(straddle_tex_cut, 0, 0, 640, FULL_H, 2),
    CASE(sliver_w0_cut, 0, 0, 640, FULL_H, 2),
    CASE(w_zero_cut, 0, 0, 640, FULL_H, 2),
    CASE(w_tiny_cut, 0, 0, 640, FULL_H, 2),
    CASE(guard_huge_cut, 0, 0, 640, FULL_H, 2),
    CASE(xf_floor_cut, 0, 0, 640, FULL_H, 2),
    CASE(xf_floor_cpu_cut, 0, 0, 640, FULL_H, 2),
    CASE(vertex_inf_cut, 0, 0, 640, FULL_H, 2),
    CASE(vertex_nan_cut, 0, 0, 640, FULL_H, 2),
    CASE(guard_x1e10, 0, 0, 640, FULL_H, 2),
    CASE(guard_x1e13, 0, 0, 640, FULL_H, 2),
    CASE(guard_x1e16, 0, 0, 640, FULL_H, 2),
    CASE(guard_x1e19, 0, 0, 640, FULL_H, 2),
    CASE(guard_xy1e10, 0, 0, 640, FULL_H, 2),
    CASE(guard_xy1e14, 0, 0, 640, FULL_H, 2),
    CASE(guard_xy1e18, 0, 0, 640, FULL_H, 2),
    // (slab10: GX's vertex cache against the made ring's slots, gxconf_vcache.c)
    {"vcache_stale", wlt_gxconf_vcache_stale, 0, 0, 640, FULL_H, 2, false, CLEAR_RGBA},
    {"vcache_stale_inv", wlt_gxconf_vcache_stale_inv, 0, 0, 640, FULL_H, 2, false, CLEAR_RGBA},
    {"vcache_lap_slot0", wlt_gxconf_vcache_lap_slot0, 0, 0, 640, FULL_H, 2, false, CLEAR_RGBA},
    {"vcache_lap_reserved", wlt_gxconf_vcache_lap_reserved, 0, 0, 640, FULL_H, 2, false, CLEAR_RGBA},
    CASE(vertex_inf, 0, 0, 640, FULL_H, 2),
    CASE(vertex_nan, 0, 0, 640, FULL_H, 2),
};
#undef CASE

enum { CASE_COUNT = sizeof CASES / sizeof CASES[0] };

unsigned wlt_gxconf_count(void) {
    return CASE_COUNT;
}

const char *wlt_gxconf_name(unsigned i) {
    return i < CASE_COUNT ? CASES[i].name : NULL;
}

// ---- the textures ------------------------------------------------------------------------------------

static void *texture_make(WlGxTexObj *tex, uint32_t size, bool tile) {
    size_t bytes = wl_gxc_tex_bytes(WL_GXC_RGBA8, size, size);
    uint8_t *rgba = malloc((size_t)size * size * 4u);
    void *image = aligned_alloc(32, (bytes + 31u) & ~(size_t)31u);
    WlGxTexDesc d;
    uint32_t x, y;

    if (rgba == NULL || image == NULL) {
        free(rgba);
        free(image);
        return NULL;
    }
    for (y = 0; y < size; y++) {
        for (x = 0; x < size; x++) {
            uint8_t *p = &rgba[((size_t)y * size + x) * 4u];

            p[0] = (uint8_t)(tile ? 4u * x : x);
            p[1] = (uint8_t)(tile ? 4u * y : y);
            p[2] = (uint8_t)(tile ? 255u - 4u * x : 128u);
            p[3] = 255u;
        }
    }
    wl_gxc_encode(WL_GXC_RGBA8, rgba, size, size, image, bytes);
    free(rgba);
    wl_gpu_buffer_commit(image, (bytes + 31u) & ~(size_t)31u);
    memset(&d, 0, sizeof d);
    d.image = image;
    d.width = d.height = (uint16_t)size;
    d.format = WL_GX_TEX_RGBA8;
    d.mips = 1;
    d.sampler.wrap_s = d.sampler.wrap_t = tile ? WL_GX_WRAP_REPEAT : WL_GX_WRAP_CLAMP;
    d.sampler.min_filter = d.sampler.mag_filter = WL_GX_FILTER_NEAREST;
    d.sampler.pinned = true;
    if (wl_gx_tex_init_ex(tex, &d) != WL_OK) {
        free(image);
        return NULL;
    }
    return image;
}

// ---- the run -------------------------------------------------------------------------------------------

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
    if (g_ramp_image == NULL) {
        g_ramp_image = texture_make(&g_ramp, RAMP, false);
        g_tile_image = texture_make(&g_tile, TILE, true);
    }
    samples = malloc((size_t)640u * FULL_H * 3u * sizeof *samples);
    if (samples == NULL || g_ramp_image == NULL || g_tile_image == NULL) {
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
        bool synced;

        say(log, user, "GXCONF case %u %s", i, c->name);
        wl_gx_set_efb_alpha(c->rgba6);
        wl_gx_begin_frame(c->clear);
        c->draw();
        synced = wl_gx_sync();
        for (y = 0; y < ch; y++) {
            for (x = 0; x < cw; x++) {
                int px = (int)(c->x + x * c->step), py = (int)(c->y + y * c->step);
                uint32_t rgba = wl_gx_peek_rgba(px, py), z = wl_gx_peek_z(px, py) & 0xFFFFFFu;

                // (runs of equal samples: count, colour, depth)
                if (runs != 0u && samples[3u * (runs - 1u) + 1u] == rgba && samples[3u * (runs - 1u) + 2u] == z) {
                    samples[3u * (runs - 1u)]++;
                } else {
                    samples[3u * runs] = 1;
                    samples[3u * runs + 1u] = rgba;
                    samples[3u * runs + 2u] = z;
                    runs++;
                }
                if ((rgba | 0xFFu) != (c->clear | 0xFFu) || z != CLEAR_Z) {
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
                head[2 + k] = (uint32_t)name[4 * k] << 24 | (uint32_t)name[4 * k + 1] << 16 |
                              (uint32_t)name[4 * k + 2] << 8 | name[4 * k + 3];
            }
            head[10] = c->x;
            head[11] = c->y;
            head[12] = c->w;
            head[13] = c->h;
            head[14] = c->step;
            head[15] = flags;
            head[16] = c->clear;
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
