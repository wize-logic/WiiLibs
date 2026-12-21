// SPDX-License-Identifier: MIT
// The triangles GX cannot colour right (xbox/gpu/nv2a_clip.h): their cases, and the cut's triangles all in
// front of GX's near plane with the edges' colours within the tolerance.
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "xbox/gpu/nv2a_clip.h"

static WlNv2aClipForm g_form;
static unsigned g_emitted, g_behind;
static float g_worst;

static uint32_t fw(float f) {
    uint32_t w;

    memcpy(&w, &f, sizeof w);
    return w;
}

static float wf(uint32_t w) {
    float f;

    memcpy(&f, &w, sizeof f);
    return f;
}

// GX's perspective form (nv2a_gx.c's projection_load): x' = 2/640 X + Z, y' = -2/480 Y - Z, z' = (1 - a) Z + b,
// w' = -Z, depth a + b / w (a 1, b -0.5: the near plane at w 0.5); a vertex's words: the position, a colour, s t
static void form_make(void) {
    memset(&g_form, 0, sizeof g_form);
    g_form.m[0][0] = 2.0f / 640.0f;
    g_form.m[0][2] = 1.0f;
    g_form.m[1][1] = -2.0f / 480.0f;
    g_form.m[1][2] = -1.0f;
    g_form.m[2][2] = 0.0f;
    g_form.m[2][3] = -0.5f;
    g_form.m[3][2] = -1.0f;
    g_form.prim = WL_GX_DIRECT_TRIANGLES;
    g_form.words = 6;
    g_form.color_at = 3;
    g_form.colors = 1;
}

static void vertex(uint32_t *v, float x, float y, float w, uint32_t rgba) {
    v[0] = fw(x * w);
    v[1] = fw(y * w);
    v[2] = fw(-w);
    v[3] = rgba;
    v[4] = fw(x / 640.0f);
    v[5] = fw(y / 480.0f);
}

static void on_emit(void *user, const uint32_t *const *v, unsigned n) {
    unsigned i;

    (void)user;
    for (i = 0; i < n; i++) {
        float w = -wf(v[i][2]), z = -0.5f; // (z' = b, w' = -Z)

        g_behind += (z + w < -1.0e-4f) ? 1u : 0u;
    }
    for (i = 0; i + 2u < n; i += 3) {
        unsigned e;

        for (e = 0; e < 3; e++) {
            const uint32_t *a = v[i + e], *b = v[i + (e + 1u) % 3u];
            float wa = -wf(a[2]), wb = -wf(b[2]), r = wa > wb ? wa / wb : wb / wa, s = sqrtf(r);
            float spread = fabsf((float)(a[3] >> 24) - (float)(b[3] >> 24)), err = spread * (s - 1.0f) / (s + 1.0f);

            g_worst = err > g_worst ? err : g_worst;
        }
    }
    g_emitted += n;
}

TEST cases_of_triangles(void) {
    uint32_t a[6], b[6], c[6];

    form_make();
    vertex(a, 100, 100, 4, 0xFFFFFFFFu);
    vertex(b, 300, 100, 4, 0xFFFFFFFFu);
    vertex(c, 200, 300, 4, 0xFFFFFFFFu);
    ASSERT_EQ(0u, wl_nv2a_clip_case(&g_form, a, b, c));
    // (one corner behind the eye, colours alike: GX clips it, its colours right; across its near plane)
    vertex(c, 200, 300, -2, 0xFFFFFFFFu);
    ASSERT_EQ((unsigned)(WL_NV2A_CLIP_CASE_GUARD | WL_NV2A_CLIP_CASE_NEAR), wl_nv2a_clip_case(&g_form, a, b, c));
    // (...its colour another: HW2 errata 1.2)
    vertex(c, 200, 300, -2, 0x000000FFu);
    ASSERT(wl_nv2a_clip_case(&g_form, a, b, c) & WL_NV2A_CLIP_CASE_STRADDLING);
    // (in front, far apart in w, colours apart: GX's screen-space colours off)
    vertex(c, 200, 300, 400, 0x000000FFu);
    ASSERT(wl_nv2a_clip_case(&g_form, a, b, c) & WL_NV2A_CLIP_CASE_AFFINE);
    // (a corner NaN or infinite: that alone)
    vertex(c, NAN, 300, 4, 0xFFFFFFFFu);
    ASSERT_EQ((unsigned)WL_NV2A_CLIP_CASE_NONFINITE, wl_nv2a_clip_case(&g_form, a, b, c));
    vertex(c, INFINITY, 300, 4, 0xFFFFFFFFu);
    ASSERT_EQ((unsigned)WL_NV2A_CLIP_CASE_NONFINITE, wl_nv2a_clip_case(&g_form, a, b, c));
    // (a corner in front at x' 1e5 w, as far as the console's captures reach: GX's clipper right there, as at 1e7
    // w (gxconf's guard_x1e7); at 1e20 w beyond it)
    vertex(c, 320.0f * (1.0e5f + 1.0f), 240, 4, 0xFFFFFFFFu);
    ASSERT_EQ((unsigned)WL_NV2A_CLIP_CASE_GUARD, wl_nv2a_clip_case(&g_form, a, b, c));
    vertex(c, 320.0f * (1.0e20f + 1.0f), 240, 4, 0xFFFFFFFFu);
    ASSERT_EQ((unsigned)(WL_NV2A_CLIP_CASE_GUARD | WL_NV2A_CLIP_CASE_HUGE), wl_nv2a_clip_case(&g_form, a, b, c));
    PASS();
}

TEST positions_and_boxes(void) {
    float p[3], lo[3], hi[3];

    form_make();
    // (pixel (100, 100) at w 4: (400, 400, -4))
    p[0] = 400.0f, p[1] = 400.0f, p[2] = -4.0f;
    ASSERT_EQ(0u, wl_nv2a_clip_position(&g_form, p));
    p[2] = 0.25f; // (w -0.25: behind the eye)
    ASSERT_EQ((unsigned)WL_NV2A_CLIP_CASE_NEAR, wl_nv2a_clip_position(&g_form, p));
    p[2] = -0.4f; // (w 0.4, in front of the eye but nearer than the near plane's 0.5)
    ASSERT_EQ((unsigned)WL_NV2A_CLIP_CASE_NEAR, wl_nv2a_clip_position(&g_form, p));
    p[0] = NAN;
    ASSERT_EQ((unsigned)WL_NV2A_CLIP_CASE_NONFINITE, wl_nv2a_clip_position(&g_form, p));
    // (a box wholly in front of the near plane, within the range: clear; one reaching behind it: not)
    lo[0] = -1000.0f, lo[1] = -1000.0f, lo[2] = -60.0f;
    hi[0] = 1000.0f, hi[1] = 1000.0f, hi[2] = -1.0f;
    ASSERT(wl_nv2a_clip_box(&g_form, lo, hi));
    hi[2] = 1.0f;
    ASSERT_FALSE(wl_nv2a_clip_box(&g_form, lo, hi));
    hi[2] = -1.0f;
    lo[0] = -INFINITY;
    ASSERT_FALSE(wl_nv2a_clip_box(&g_form, lo, hi));
    PASS();
}

// the geometry's cut: the triangles emitted, their clip-space corners (z' + w, x' / w, y' / w at worst), their
// screen area in front of the near plane
static float g_least_near, g_most_x, g_most_y;
static double g_area;
static unsigned g_count;
static uint32_t g_first_words[3][6];

static void clip_space(const uint32_t *v, float c[4]) {
    float x = wf(v[0]), y = wf(v[1]), z = wf(v[2]);
    unsigned r;

    for (r = 0; r < 4; r++) {
        c[r] = g_form.m[r][0] * x + g_form.m[r][1] * y + g_form.m[r][2] * z + g_form.m[r][3];
    }
}

static void on_emit_geometry(void *user, const uint32_t *const *v, unsigned n) {
    unsigned i;

    (void)user;
    for (i = 0; i < n; i++) {
        float c[4];

        clip_space(v[i], c);
        g_least_near = fminf(g_least_near, (c[2] + c[3]) / c[3]);
        g_most_x = fmaxf(g_most_x, fabsf(c[0] / c[3]));
        g_most_y = fmaxf(g_most_y, fabsf(c[1] / c[3]));
        if (g_count < 3u) {
            memcpy(g_first_words[g_count], v[i], sizeof g_first_words[0]);
        }
        g_count++;
    }
    for (i = 0; i + 2u < n; i += 3) {
        float p[3][4];
        unsigned k;

        for (k = 0; k < 3; k++) {
            clip_space(v[i + k], p[k]);
            p[k][0] /= p[k][3];
            p[k][1] /= p[k][3];
        }
        g_area += fabs(0.5 * (((double)p[1][0] - p[0][0]) * ((double)p[2][1] - p[0][1]) -
                              ((double)p[2][0] - p[0][0]) * ((double)p[1][1] - p[0][1])));
    }
}

static WlNv2aClipCounts cut_one(unsigned cut, const uint32_t *a, const uint32_t *b, const uint32_t *c) {
    WlNv2aClip *clip = calloc(1, sizeof *clip);
    const uint32_t *list[3] = {a, b, c};
    WlNv2aClipCounts counts;

    memset(&counts, 0, sizeof counts);
    if (clip == NULL) {
        return counts;
    }
    g_least_near = 1.0f;
    g_most_x = g_most_y = 0.0f;
    g_area = 0.0;
    g_count = 0;
    wl_nv2a_clip_begin(clip, &g_form, cut, on_emit_geometry, NULL);
    if (wl_nv2a_clip_scan(clip, list, 3)) {
        wl_nv2a_clip_tail(clip, list, 3);
    }
    wl_nv2a_clip_end(clip);
    counts = *wl_nv2a_clip_counts(clip);
    free(clip);
    return counts;
}

// gxconf's straddle and guard_huge cases on the processor: what GX is sent lies in front of its near plane
// (inset) and inside its guard band, so that it clips none of it; a corner NaN sends nothing
TEST the_geometry_is_cut_before_gx_clips_it(void) {
    uint32_t a[6], b[6], c[6];
    WlNv2aClipCounts k;

    form_make();
    g_form.colors = 1;
    vertex(a, 100, 300, 1, 0xFF0000FFu);
    vertex(b, 500, 320, 1.2f, 0x00FF00FFu);
    vertex(c, 300, 100, -1, 0x0000FFFFu); // (behind the eye)
    k = cut_one(WL_NV2A_CLIP_GEOMETRY, a, b, c);
    ASSERT_EQ(1u, k.geometry_cut);
    ASSERT_EQ(1u, k.geometry_draws);
    ASSERT(g_count >= 3u && g_count % 3u == 0u && g_count <= 3u * 7u);
    ASSERT(g_least_near >= WL_NV2A_CLIP_NEAR_INSET * 0.5f);
    ASSERT(g_most_x <= WL_NV2A_CLIP_GUARD_CUT * 1.0001f && g_most_y <= WL_NV2A_CLIP_GUARD_CUT * 1.0001f);
    // (the whole of what lies in front: the colours' pieces too cover the same area, no hole)
    {
        double area = g_area;

        ASSERT(area > 0.1);
        (void)cut_one(WL_NV2A_CLIP_GEOMETRY | WL_NV2A_CLIP_COLOURS, a, b, c);
        ASSERT(g_count > 6u);
        ASSERT(fabs(g_area - area) <= 1.0e-4 * area);
    }
    // (the colour cut alone leaves its geometry to GX: the near plane exact, no guard band)
    k = cut_one(0, a, b, c);
    ASSERT_EQ(0u, g_count);
    ASSERT_EQ(1u, k.near);
    // (a corner at (1e20, 1e19) w, in front of the eye: cut to the guard band)
    vertex(c, 320.0f * (1.0e20f + 1.0f), 240.0f * (1.0f - 1.0e19f), 1, 0x0000FFFFu);
    k = cut_one(WL_NV2A_CLIP_GEOMETRY, a, b, c);
    ASSERT_EQ(1u, k.huge);
    ASSERT(g_count >= 3u && g_most_x <= WL_NV2A_CLIP_GUARD_CUT * 1.0001f);
    // (a corner NaN: nothing)
    vertex(c, NAN, 100, 1, 0x0000FFFFu);
    k = cut_one(WL_NV2A_CLIP_GEOMETRY | WL_NV2A_CLIP_COLOURS, a, b, c);
    ASSERT_EQ(1u, k.dropped);
    ASSERT_EQ(0u, g_count);
    PASS();
}

// Two passes over one surface, their colours other, cut alike for their geometry (the colour cut off: a pass
// that writes the depth or tests against it): the same positions, bit for bit
TEST passes_are_cut_alike(void) {
    uint32_t a[6], b[6], c[6], first[3][6];

    form_make();
    vertex(a, 100, 300, 1, 0xFF0000FFu);
    vertex(b, 500, 320, 1.2f, 0x00FF00FFu);
    vertex(c, 300, 100, -3, 0x0000FFFFu);
    (void)cut_one(WL_NV2A_CLIP_GEOMETRY, a, b, c);
    ASSERT(g_count >= 3u);
    memcpy(first, g_first_words, sizeof first);
    a[3] = b[3] = c[3] = 0x808080FFu;
    (void)cut_one(WL_NV2A_CLIP_GEOMETRY, a, b, c);
    ASSERT_EQ(0, memcmp(first[0], g_first_words[0], 3 * sizeof(uint32_t)));
    ASSERT_EQ(0, memcmp(first[1], g_first_words[1], 3 * sizeof(uint32_t)));
    ASSERT_EQ(0, memcmp(first[2], g_first_words[2], 3 * sizeof(uint32_t)));
    PASS();
}

TEST the_cut_is_in_front_and_within_the_tolerance(void) {
    WlNv2aClip *clip = calloc(1, sizeof *clip);
    uint32_t v[6][6];
    const uint32_t *list[6];
    unsigned i;

    ASSERT(clip != NULL);
    form_make();
    g_form.prim = WL_GX_DIRECT_TRIANGLE_STRIP;
    vertex(v[0], 100, 100, 4, 0xFFFFFFFFu);
    vertex(v[1], 300, 100, 4, 0xFFFFFFFFu);
    vertex(v[2], 100, 200, 4, 0xFFFFFFFFu);
    vertex(v[3], 300, 200, 4, 0xFFFFFFFFu);
    vertex(v[4], 200, 300, -2, 0x000000FFu);
    vertex(v[5], 300, 300, 50, 0x202020FFu);
    for (i = 0; i < 6; i++) {
        list[i] = v[i];
    }
    g_emitted = g_behind = 0;
    g_worst = 0.0f;
    wl_nv2a_clip_begin(clip, &g_form, true, on_emit, NULL);
    // (the first four's triangles GX draws right; the last two's not)
    ASSERT_FALSE(wl_nv2a_clip_scan(clip, list, 4));
    ASSERT(wl_nv2a_clip_scan(clip, list + 4, 2));
    wl_nv2a_clip_tail(clip, list + 4, 2);
    wl_nv2a_clip_end(clip);
    ASSERT(g_emitted > 0u && g_emitted % 3u == 0u);
    ASSERT_EQ(0u, g_behind);
    ASSERT(g_worst <= WL_NV2A_CLIP_TOLERANCE + 1.0f);
    ASSERT(wl_nv2a_clip_counts(clip)->straddling >= 1u);
    ASSERT_EQ(1u, wl_nv2a_clip_counts(clip)->cut_draws);
    free(clip);
    PASS();
}

// the points emitted, kept for the shared-edge test
static float g_points[4096][3];
static unsigned g_point_count;

static void on_emit_keep(void *user, const uint32_t *const *v, unsigned n) {
    unsigned i;

    on_emit(user, v, n);
    for (i = 0; i < n && g_point_count < 4096u; i++) {
        g_points[g_point_count][0] = wf(v[i][0]);
        g_points[g_point_count][1] = wf(v[i][1]);
        g_points[g_point_count][2] = wf(v[i][2]);
        g_point_count++;
    }
}

// whether a point lies on the segment a-b (its clip-space words), strictly inside
static bool on_segment(const float *p, const uint32_t *a, const uint32_t *b) {
    float ax = wf(a[0]), ay = wf(a[1]), az = wf(a[2]), bx = wf(b[0]), by = wf(b[1]), bz = wf(b[2]);
    float t = (p[2] - az) / (bz - az);

    return t > 1.0e-4f && t < 1.0f - 1.0e-4f && fabsf(ax + (bx - ax) * t - p[0]) < 1.0e-3f &&
           fabsf(ay + (by - ay) * t - p[1]) < 1.0e-3f;
}

// auto_05's beam (draw 1300731): a long quad seen along its length, w 8 to 0.23, its alpha 255 to 0. Cut into a
// few pieces (not thousands), each edge within the tolerance; the two triangles sharing the diagonal cut it at the
// same points.
TEST a_beam_is_cut_into_few_pieces_alike_on_both_sides(void) {
    WlNv2aClip *clip = calloc(1, sizeof *clip);
    uint32_t v[4][6];
    const uint32_t *list[6];
    unsigned i, j, on_diagonal[2] = {0, 0};

    ASSERT(clip != NULL);
    form_make();
    g_form.prim = WL_GX_DIRECT_TRIANGLES;
    vertex(v[0], 300, 230, 0.23f, 0xFFE348FFu);
    vertex(v[1], 340, 230, 0.23f, 0xFFE348FFu);
    vertex(v[2], 318, 250, 8.0f, 0xFFE34800u);
    vertex(v[3], 322, 250, 8.0f, 0xFFE34800u);
    list[0] = v[0], list[1] = v[1], list[2] = v[3];
    list[3] = v[0], list[4] = v[3], list[5] = v[2];
    ASSERT(wl_nv2a_clip_case(&g_form, v[0], v[1], v[3]) & WL_NV2A_CLIP_CASE_AFFINE);
    g_emitted = g_behind = g_point_count = 0;
    g_worst = 0.0f;
    wl_nv2a_clip_begin(clip, &g_form, true, on_emit_keep, NULL);
    ASSERT(wl_nv2a_clip_scan(clip, list, 6));
    wl_nv2a_clip_tail(clip, list, 6);
    wl_nv2a_clip_end(clip);
    ASSERT_EQ(2u, wl_nv2a_clip_counts(clip)->cut_triangles);
    ASSERT(g_emitted / 3u >= 4u && g_emitted / 3u <= 40u);
    ASSERT(g_worst <= WL_NV2A_CLIP_TOLERANCE + 1.0f);
    // (the diagonal v0-v3's points, as each triangle's first and second halves of the list made them)
    for (i = 0; i < g_point_count; i++) {
        if (on_segment(g_points[i], v[0], v[3])) {
            bool seen = false;

            for (j = 0; j < i && !seen; j++) {
                seen = memcmp(g_points[i], g_points[j], sizeof g_points[i]) == 0;
            }
            on_diagonal[seen ? 1 : 0]++;
        }
    }
    ASSERT(on_diagonal[0] >= 1u);
    // (every point of the diagonal emitted again, bit for bit, by the other triangle)
    ASSERT(on_diagonal[1] >= on_diagonal[0]);
    free(clip);
    PASS();
}

// the runs a tail sent: their triangles as GX makes them of a strip (the odd ones turned), by their first word
static uint32_t g_run_tris[256][3];
static unsigned g_run_tri_count, g_list_vertices;

static void on_run(void *user, const uint32_t *const *v, unsigned n) {
    unsigned j;

    (void)user;
    for (j = 0; j + 2u < n && g_run_tri_count < 256u; j++) {
        const uint32_t *a = (j & 1u) ? v[j + 1] : v[j], *b = (j & 1u) ? v[j] : v[j + 1];

        if (a == b || b == v[j + 2] || a == v[j + 2]) {
            continue; // (the run's lead of no area)
        }
        g_run_tris[g_run_tri_count][0] = a[0];
        g_run_tris[g_run_tri_count][1] = b[0];
        g_run_tris[g_run_tri_count][2] = v[j + 2][0];
        g_run_tri_count++;
    }
}

static void on_list(void *user, const uint32_t *const *v, unsigned n) {
    (void)user;
    (void)v;
    g_list_vertices += n;
}

// A strip whose second batch crosses the near plane: that batch's triangles through the cut, the batches after it
// sent again as strips, each of their triangles as the draw's own, turned alike (an odd one begun with a lead)
TEST the_tail_sends_clean_batches_as_strips(void) {
    WlNv2aClip *clip = calloc(1, sizeof *clip);
    uint32_t v[15][6];
    const uint32_t *list[15];
    unsigned i, t, found = 0;

    ASSERT(clip != NULL);
    form_make();
    g_form.prim = WL_GX_DIRECT_TRIANGLE_STRIP;
    for (i = 0; i < 15u; i++) {
        // (a ribbon in front of the eye; vertex 6 behind it; each vertex's x its number, to tell them apart)
        vertex(v[i], 100.0f + 20.0f * (float)i, (i & 1u) ? 300.0f : 200.0f, i == 6u ? -2.0f : 4.0f, 0xFFFFFFFFu);
        list[i] = v[i];
    }
    g_run_tri_count = g_list_vertices = 0;
    wl_nv2a_clip_begin(clip, &g_form, WL_NV2A_CLIP_GEOMETRY, on_list, NULL);
    wl_nv2a_clip_runs(clip, on_run);
    ASSERT_FALSE(wl_nv2a_clip_scan(clip, list, 5));
    ASSERT(wl_nv2a_clip_scan(clip, list + 5, 5));
    wl_nv2a_clip_tail(clip, list + 5, 5);
    wl_nv2a_clip_tail(clip, list + 10, 5);
    wl_nv2a_clip_end(clip);
    ASSERT(g_list_vertices > 0u);
    // (the third batch's triangles: completed by vertices 10 .. 14, from 8; triangle k = (k, k + 1, k + 2), odd turned)
    ASSERT_EQ(5u, g_run_tri_count);
    for (t = 8; t <= 12u; t++) {
        const uint32_t *a = (t & 1u) ? v[t + 1] : v[t], *b = (t & 1u) ? v[t] : v[t + 1];

        for (i = 0; i < g_run_tri_count; i++) {
            found += g_run_tris[i][0] == a[0] && g_run_tris[i][1] == b[0] && g_run_tris[i][2] == v[t + 2][0] ? 1u : 0u;
        }
    }
    ASSERT_EQ(5u, found);
    ASSERT_EQ(5u, wl_nv2a_clip_counts(clip)->resumed_triangles);
    // (the same split at vertex 9: the third batch's first triangle, 7, odd: led by vertex 7 twice)
    memset(clip, 0, sizeof *clip);
    g_run_tri_count = g_list_vertices = 0;
    wl_nv2a_clip_begin(clip, &g_form, WL_NV2A_CLIP_GEOMETRY, on_list, NULL);
    wl_nv2a_clip_runs(clip, on_run);
    ASSERT_FALSE(wl_nv2a_clip_scan(clip, list, 5));
    ASSERT(wl_nv2a_clip_scan(clip, list + 5, 4));
    wl_nv2a_clip_tail(clip, list + 5, 4);
    wl_nv2a_clip_tail(clip, list + 9, 6);
    wl_nv2a_clip_end(clip);
    ASSERT_EQ(6u, g_run_tri_count);
    for (t = 7, found = 0; t <= 12u; t++) {
        const uint32_t *a = (t & 1u) ? v[t + 1] : v[t], *b = (t & 1u) ? v[t] : v[t + 1];

        for (i = 0; i < g_run_tri_count; i++) {
            found += g_run_tris[i][0] == a[0] && g_run_tris[i][1] == b[0] && g_run_tris[i][2] == v[t + 2][0] ? 1u : 0u;
        }
    }
    ASSERT_EQ(6u, found);
    free(clip);
    PASS();
}

static void on_nothing(void *user, const uint32_t *const *v, unsigned n) {
    (void)user, (void)v, (void)n;
}

// The geometry's cut alone looks at a batch's corners before its triangles (corners_clear): the batches it takes
// are those whose triangles, each by wl_nv2a_clip_case, have a corner to cut, in every primitive, with the
// vertices carried from the batch before; and the triangles it counts are the primitive's.
TEST the_corners_decide_as_the_triangles(void) {
    static const uint8_t prims[4] = {WL_GX_DIRECT_TRIANGLES, WL_GX_DIRECT_TRIANGLE_STRIP, WL_GX_DIRECT_TRIANGLE_FAN,
                                     WL_GX_DIRECT_QUADS};
    WlNv2aClip *clip = calloc(1, sizeof *clip);
    uint32_t v[64][6], seed = 12345u;
    const uint32_t *list[64];
    unsigned trial, i, taken = 0, clear = 0;

    ASSERT(clip != NULL);
    for (trial = 0; trial < 400u; trial++) {
        unsigned prim = prims[trial % 4u], batch = 5u + trial % 11u, first, want = 64u, t, triangles = 0;
        bool reference = false, took = false;

        form_make();
        g_form.prim = (uint8_t)prim;
        for (i = 0; i < 64u; i++) {
            float x, y, w;

            seed = seed * 1664525u + 1013904223u;
            x = (float)(seed >> 8 & 1023u) - 200.0f;
            seed = seed * 1664525u + 1013904223u;
            y = (float)(seed >> 8 & 1023u) - 300.0f;
            seed = seed * 1664525u + 1013904223u;
            // (one vertex in about 100 behind the near plane, a fifth of the trials none)
            w = (seed >> 8) % 100u == 0u && trial % 5u != 0u ? 0.25f : 1.0f + (float)(seed >> 12 & 63u);
            vertex(v[i], x, y, w, 0xFFFFFFFFu);
            list[i] = v[i];
        }
        // (the reference: the first batch with a triangle whose case is the geometry's)
        for (i = 2; i < 64u && want == 64u; i++) {
            const uint32_t *a, *b, *c2;
            unsigned kind = 0;

            if ((prim == WL_GX_DIRECT_TRIANGLES && i % 3u != 2u) || (prim == WL_GX_DIRECT_QUADS && i % 4u != 3u)) {
                continue;
            }
            a = prim == WL_GX_DIRECT_TRIANGLE_FAN ? v[0] : prim == WL_GX_DIRECT_QUADS ? v[i - 3u] : v[i - 2u];
            b = prim == WL_GX_DIRECT_QUADS ? v[i - 2u] : v[i - 1u];
            c2 = prim == WL_GX_DIRECT_QUADS ? v[i - 1u] : v[i];
            kind = wl_nv2a_clip_case(&g_form, a, b, c2);
            if (prim == WL_GX_DIRECT_QUADS) {
                kind |= wl_nv2a_clip_case(&g_form, a, c2, v[i]);
            }
            if (kind & WL_NV2A_CLIP_CASES_GEOMETRY) {
                want = i;
                reference = true;
            }
        }
        memset(clip, 0, sizeof *clip);
        wl_nv2a_clip_begin(clip, &g_form, WL_NV2A_CLIP_GEOMETRY, on_nothing, NULL);
        for (first = 0; first < 64u && !took; first += batch) {
            unsigned n = 64u - first < batch ? 64u - first : batch;

            took = wl_nv2a_clip_scan(clip, list + first, n);
            if (took) {
                // (the batch taken holds the reference's first triangle to cut)
                ASSERT(want >= first && want < first + n);
            } else {
                t = first + n;
                triangles = prim == WL_GX_DIRECT_TRIANGLES ? t / 3u
                            : prim == WL_GX_DIRECT_QUADS   ? 2u * (t / 4u)
                                                           : (t > 2u ? t - 2u : 0u);
                ASSERT_EQ(triangles, wl_nv2a_clip_counts(clip)->triangles);
            }
        }
        ASSERT_EQ(reference, took);
        taken += took ? 1u : 0u;
        clear += wl_nv2a_clip_counts(clip)->quick_triangles != 0 ? 1u : 0u;
    }
    // (both ways taken: draws cut and batches passed by their corners)
    ASSERT(taken > 50u && taken < 350u);
    ASSERT(clear > 50u);
    free(clip);
    PASS();
}

// A triangle's geometry decided by its corners' codes (wl_nv2a_clip_code, wl_nv2a_clip_codes_cut) as by
// wl_nv2a_clip_case: corners in front, behind the eye, beyond the near plane, beyond the clipper's range, NaN and
// infinite, outside each plane whole.
TEST the_codes_decide_as_the_case(void) {
    static const float specials[6] = {0.25f, 1.0e30f, 3.0e7f, 0.0f, -3.0f, 600.0f};
    uint32_t v[3][6], seed = 777u;
    unsigned trial, i, cut = 0;

    form_make();
    for (trial = 0; trial < 20000u; trial++) {
        unsigned kind;
        bool by_codes;

        for (i = 0; i < 3u; i++) {
            float x, y, w;

            seed = seed * 1664525u + 1013904223u;
            x = (float)(seed >> 8 & 2047u) - 700.0f;
            seed = seed * 1664525u + 1013904223u;
            y = (float)(seed >> 8 & 2047u) - 800.0f;
            seed = seed * 1664525u + 1013904223u;
            w = (seed >> 8) % 4u == 0u ? specials[(seed >> 12) % 6u] : 1.0f + (float)(seed >> 14 & 255u);
            vertex(v[i], x, y, w, 0xFFFFFFFFu);
            if ((seed >> 20) % 97u == 0u) {
                v[i][(seed >> 24) % 3u] = (seed & 1u) ? 0x7FC00000u : 0x7F800000u; // (NaN, infinity)
            }
        }
        kind = wl_nv2a_clip_case(&g_form, v[0], v[1], v[2]);
        by_codes = wl_nv2a_clip_codes_cut(wl_nv2a_clip_code(&g_form, v[0]), wl_nv2a_clip_code(&g_form, v[1]),
                                          wl_nv2a_clip_code(&g_form, v[2]));
        ASSERT_EQ((kind & WL_NV2A_CLIP_CASES_GEOMETRY) != 0, by_codes);
        cut += by_codes ? 1u : 0u;
    }
    ASSERT(cut > 1000u && cut < 19000u);
    PASS();
}

// the far corners' draws: a xorshift generator, and a vertex's coordinate now and then on a plane, at 0, NaN,
// infinite or far out (3e7, 1e30, times the position's 300)
static uint64_t g_far;
static unsigned g_far_cut;
static bool g_far_finite;

static uint32_t far_next(void) {
    g_far ^= g_far << 13, g_far ^= g_far >> 7, g_far ^= g_far << 17;
    return (uint32_t)(g_far >> 11);
}

static float far_between(float lo, float hi) {
    return lo + (hi - lo) * (float)(far_next() & 0xFFFFFFu) / 16777216.0f;
}

static float far_coordinate(float w) {
    switch (far_next() % 40u) {
    case 0: return NAN;
    case 1: return INFINITY;
    case 2: return -INFINITY;
    case 3: return w;
    case 4: return -w;
    case 5: return 2.0f * w;
    case 6: return 3.0e7f;
    case 7: return 1.0e30f;
    case 8: return 0.0f;
    default: return far_between(-1.5f * w, 1.5f * w);
    }
}

// (with the geometry's cut every position sent is finite: NaN and infinite corners are dropped, the cut's points
// made from finite distances)
static void on_emit_far(void *user, const uint32_t *const *v, unsigned n) {
    unsigned i, k;

    (void)user;
    for (i = 0; i < n; i++) {
        for (k = 0; k < 3u; k++) {
            if ((g_far_cut & WL_NV2A_CLIP_GEOMETRY) && !(fabsf(wf(v[i][k])) <= 3.4e38f)) {
                g_far_finite = false;
            }
        }
    }
}

static void on_run_far(void *user, const uint32_t *const *v, unsigned n) {
    on_emit_far(user, v, n);
}

// Corners far out, on the planes, NaN and infinite, in random draws of every primitive and both cuts (vertexcost's
// eqcheck). Corners 1e9 and more from a plane near the eye lose so much to rounding that a cut polygon zigzags and
// grows by more than one corner a plane: draw 0 from this seed reached 10 corners and wrote past triangle_cut's
// polygon of POLY_MAX (AddressSanitizer: test_xbox_nv2a_clip_asan). Now at most POLY_MAX, and only finite points.
TEST far_corners_stay_within_the_cut(void) {
    static const uint8_t prims[4] = {WL_GX_DIRECT_TRIANGLES, WL_GX_DIRECT_TRIANGLE_STRIP, WL_GX_DIRECT_TRIANGLE_FAN,
                                     WL_GX_DIRECT_QUADS};
    static uint32_t verts[128][8];
    const uint32_t *list[128];
    WlNv2aClip *clip = calloc(1, sizeof *clip);
    unsigned draw, cut_triangles = 0;

    ASSERT(clip != NULL);
    g_far = 0x49456c515d1a41b0ull;
    g_far_finite = true;
    for (draw = 0; draw < 200u; draw++) {
        WlNv2aClipForm form;
        unsigned prim = far_next() % 4u, cut = 1u + far_next() % 3u, batches = 1u + far_next() % 5u, b, r, k;

        memset(&form, 0, sizeof form);
        if (far_next() & 1u) {
            for (r = 0; r < 4u; r++) {
                for (k = 0; k < 4u; k++) {
                    form.m[r][k] = far_between(-1.0f, 1.0f) * (r == k ? 4.0f : 0.25f);
                }
            }
            form.m[3][3] = far_between(0.0f, 2.0f);
        } else {
            form.m[0][0] = 2.0f / 640.0f, form.m[0][2] = 1.0f;
            form.m[1][1] = -2.0f / 480.0f, form.m[1][2] = -1.0f;
            form.m[2][2] = -0.001f, form.m[2][3] = -0.1f;
            form.m[3][2] = 1.0f;
        }
        form.prim = prims[prim];
        form.words = 8, form.color_at = 3, form.colors = (uint8_t)(far_next() % 3u);
        memset(clip, 0, sizeof *clip);
        g_far_cut = cut;
        wl_nv2a_clip_begin(clip, &form, cut, on_emit_far, NULL);
        wl_nv2a_clip_runs(clip, on_run_far);
        for (b = 0; b < batches; b++) {
            unsigned n = 1u + far_next() % 128u, i;

            for (i = 0; i < n; i++) {
                float w = far_next() % 10u == 0u ? far_coordinate(1.0f) : far_between(0.001f, 50.0f);
                float z = far_next() % 8u == 0u ? far_coordinate(w) : far_between(-1.2f * w, 0.1f * w);

                verts[i][0] = fw(far_coordinate(w) * 300.0f);
                verts[i][1] = fw(far_coordinate(w) * 200.0f);
                verts[i][2] = fw(z * 10.0f);
                for (k = 3; k < 8u; k++) {
                    verts[i][k] = far_next() % 4u == 0u ? 0x80808080u : far_next();
                }
                list[i] = verts[i];
            }
            if (!clip->tail) {
                (void)wl_nv2a_clip_scan(clip, list, n);
            }
            if (clip->tail) {
                wl_nv2a_clip_tail(clip, list, n);
            }
        }
        wl_nv2a_clip_end(clip);
        cut_triangles += wl_nv2a_clip_counts(clip)->cut_triangles;
    }
    ASSERT(g_far_finite);
    ASSERT(cut_triangles > 1000u);
    free(clip);
    PASS();
}

// the far draws' emitted words hashed, one hash for each of two guards
static uint64_t g_far_hash[2];
static unsigned g_far_which;

static void on_emit_hash(void *user, const uint32_t *const *v, unsigned n) {
    unsigned i, k;

    (void)user;
    for (i = 0; i < n; i++) {
        for (k = 0; k < 8u; k++) {
            g_far_hash[g_far_which] = (g_far_hash[g_far_which] ^ v[i][k]) * 1099511628211ull;
        }
    }
}

static void on_run_hash(void *user, const uint32_t *const *v, unsigned n) {
    g_far_hash[g_far_which] = (g_far_hash[g_far_which] ^ 0xABCDu) * 1099511628211ull;
    on_emit_hash(user, v, n);
}

// The guard's fast corners (cornersfast: a clear batch's carried vertices not looked at again; casefast: each
// vertex's corner once, the triangles' cases from them) decide, count and send as the old (corners_old, case_old),
// on vertexcost's random draws (far, on-plane, NaN and infinite corners); and wl_nv2a_clip_codes (codefast) codes
// as wl_nv2a_clip_code an element at a time, in order or through a list.
TEST the_fast_corners_decide_as_before(void) {
    static const uint8_t prims[4] = {WL_GX_DIRECT_TRIANGLES, WL_GX_DIRECT_TRIANGLE_STRIP, WL_GX_DIRECT_TRIANGLE_FAN,
                                     WL_GX_DIRECT_QUADS};
    static uint32_t verts[128][8];
    static uint8_t pos[1024 * 12], code1[1024], code2[1024];
    static uint16_t elements[1024];
    const uint32_t *list[128];
    WlNv2aClip *clip = calloc(2, sizeof *clip);
    unsigned draw, s, cut_triangles = 0, quick = 0;

    ASSERT(clip != NULL);
    g_far = 88172645463325252ull;
    for (draw = 0; draw < 2000u; draw++) {
        WlNv2aClipForm form;
        unsigned prim = far_next() % 4u, cut = far_next() % 4u, batches = 1u + far_next() % 5u, b, r, k, n, i;
        uint32_t any1 = 0, any2;
        bool ordered, tame = far_next() % 3u == 0u;

        memset(&form, 0, sizeof form);
        if (!tame && (far_next() & 1u)) {
            for (r = 0; r < 4u; r++) {
                for (k = 0; k < 4u; k++) {
                    form.m[r][k] = far_between(-1.0f, 1.0f) * (r == k ? 4.0f : 0.25f);
                }
            }
            form.m[3][3] = far_between(0.0f, 2.0f);
        } else {
            form.m[0][0] = 2.0f / 640.0f, form.m[0][2] = 1.0f;
            form.m[1][1] = -2.0f / 480.0f, form.m[1][2] = -1.0f;
            form.m[2][2] = -0.001f, form.m[2][3] = -0.1f;
            form.m[3][2] = 1.0f;
        }
        form.prim = prims[prim];
        form.words = 8, form.color_at = 3, form.colors = (uint8_t)(far_next() % 3u);
        // (clipfloatold's loads of the words in every other draw: the fast loops and the codes alike either way)
        form.float_old = (draw & 1u) != 0u;
        memset(clip, 0, 2u * sizeof *clip);
        for (s = 0; s < 2u; s++) {
            wl_nv2a_clip_begin(&clip[s], &form, cut, on_emit_hash, NULL);
            wl_nv2a_clip_runs(&clip[s], on_run_hash);
            clip[s].corners_old = clip[s].case_old = s == 0u;
            g_far_hash[s] = 1469598103934665603ull;
        }
        for (b = 0; b < batches; b++) {
            bool taken[2] = {false, false};

            n = 1u + far_next() % 128u;
            for (i = 0; i < n; i++) {
                float w = far_next() % 10u == 0u ? far_coordinate(1.0f) : far_between(0.001f, 50.0f);
                float z = far_next() % 8u == 0u ? far_coordinate(w) : far_between(-1.2f * w, 0.1f * w);

                verts[i][0] = fw(far_coordinate(w) * 300.0f);
                verts[i][1] = fw(far_coordinate(w) * 200.0f);
                verts[i][2] = fw(z * 10.0f);
                if (tame && far_next() % 200u != 0u) {
                    // (a tame draw's corners in front, within the guard band: batches the corners pass)
                    w = far_between(1.0f, 50.0f);
                    verts[i][0] = fw(far_between(-1.5f, 1.5f) * w * 300.0f);
                    verts[i][1] = fw(far_between(-1.5f, 1.5f) * w * 200.0f);
                    verts[i][2] = fw(w);
                }
                for (k = 3; k < 8u; k++) {
                    verts[i][k] = far_next() % 4u == 0u ? 0x80808080u : far_next();
                }
                list[i] = verts[i];
            }
            for (s = 0; s < 2u; s++) {
                g_far_which = s;
                taken[s] = !clip[s].tail && wl_nv2a_clip_scan(&clip[s], list, n);
                if (clip[s].tail) {
                    wl_nv2a_clip_tail(&clip[s], list, n);
                }
            }
            ASSERT_EQ(taken[0], taken[1]);
        }
        for (s = 0; s < 2u; s++) {
            g_far_which = s;
            wl_nv2a_clip_end(&clip[s]);
        }
        ASSERT_MEM_EQ(wl_nv2a_clip_counts(&clip[0]), wl_nv2a_clip_counts(&clip[1]), sizeof(WlNv2aClipCounts));
        ASSERT(g_far_hash[0] == g_far_hash[1]);
        cut_triangles += wl_nv2a_clip_counts(&clip[1])->cut_triangles;
        quick += wl_nv2a_clip_counts(&clip[1])->quick_triangles;
        // (the codes: n positions as the vertex arrays hold them, big-endian)
        n = 1u + far_next() % 1024u;
        ordered = (far_next() & 1u) != 0u;
        for (i = 0; i < n; i++) {
            float w = far_between(0.001f, 50.0f);
            float x[3];
            uint32_t a[3];

            x[0] = far_coordinate(w) * 300.0f;
            x[1] = far_coordinate(w) * 200.0f;
            x[2] = far_next() % 8u == 0u ? far_coordinate(w) : far_between(-12.0f * w, w);
            for (k = 0; k < 3u; k++) {
                a[k] = fw(x[k]);
                pos[i * 12u + k * 4u] = (uint8_t)(a[k] >> 24);
                pos[i * 12u + k * 4u + 1u] = (uint8_t)(a[k] >> 16);
                pos[i * 12u + k * 4u + 2u] = (uint8_t)(a[k] >> 8);
                pos[i * 12u + k * 4u + 3u] = (uint8_t)a[k];
            }
            code1[i] = wl_nv2a_clip_code(&form, a);
            any1 |= code1[i];
            // (the list names the elements backwards)
            elements[i] = (uint16_t)(n - 1u - i);
        }
        memset(code2, 0x55, sizeof code2);
        any2 = wl_nv2a_clip_codes(&form, pos, ordered ? NULL : elements, n, code2);
        ASSERT_MEM_EQ(code1, code2, n);
        ASSERT_EQ(any1, any2);
    }
    ASSERT(cut_triangles > 1000u);
    ASSERT(quick > 1000u);
    free(clip);
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_TEST(cases_of_triangles);
    RUN_TEST(positions_and_boxes);
    RUN_TEST(the_geometry_is_cut_before_gx_clips_it);
    RUN_TEST(passes_are_cut_alike);
    RUN_TEST(the_tail_sends_clean_batches_as_strips);
    RUN_TEST(the_corners_decide_as_the_triangles);
    RUN_TEST(the_codes_decide_as_the_case);
    RUN_TEST(the_cut_is_in_front_and_within_the_tolerance);
    RUN_TEST(a_beam_is_cut_into_few_pieces_alike_on_both_sides);
    RUN_TEST(far_corners_stay_within_the_cut);
    RUN_TEST(the_fast_corners_decide_as_before);
    GREATEST_MAIN_END();
}
