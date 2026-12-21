// SPDX-License-Identifier: MIT
// An occlusion query's triangle walked over its cells (xbox/gpu/nv2a_query.h):
// - a bound past a float's integers ends the walk: a console run held the guest lock 13 minutes with every
//   sample in query_triangle's float row loop (x += step while x < x1, outside the triangle); a sliver row from 0
//   to past 2^24 pixels, with the cells past the view read (queryedgeold) or a view that wide, never ended there;
// - a corner not a number, infinite or beyond 2^24 pixels counts nothing and asks no cell; a NaN depth passes none;
// - for the triangles a title draws the cells, their centres, the count and the grid's coarseness are the float
//   loop's (querysureold's and the sure grid's alike, the edge clamp on and off).
#define _POSIX_C_SOURCE 200809L // (alarm, clock_gettime)
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "greatest.h"
#include "xbox/gpu/nv2a_query.h"

// the cells asked: their centres and depths, and the answer each gets (a pattern of x and y)
typedef struct Asked {
    unsigned n, kept;
    float x[4096], y[4096], depth[4096];
    int unreadable_at; // the cell's index from which -1 is answered (-1: never)
} Asked;

static int asked_cell(void *user, float x, float y, float depth) {
    Asked *a = user;
    if (a->n < 4096u) {
        a->x[a->n] = x;
        a->y[a->n] = y;
        a->depth[a->n] = depth;
        a->kept++;
    }
    if (a->unreadable_at >= 0 && a->n >= (unsigned)a->unreadable_at) {
        a->n++;
        return -1;
    }
    a->n++;
    return ((int)x + 3 * (int)y) % 3 != 0 ? 1 : 0; // (some pass, some do not)
}

// The float loop the walk replaced (nv2a_gx.c's query_triangle before 2026-11-01), its cells asked the same way.
// It ends only while its bounds stay below 2^24 (x + step == x past it).
static float float_walk(const WlNv2aQueryWalk *walk, const float a[3], const float b[3], const float c[3],
                        Asked *asked, bool *coarse, bool *unreadable) {
    float area = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]), passed = 0.0f, step = 1.0f;
    float x0 = fminf(a[0], fminf(b[0], c[0])), x1 = fmaxf(a[0], fmaxf(b[0], c[0]));
    float y0 = fminf(a[1], fminf(b[1], c[1])), y1 = fmaxf(a[1], fmaxf(b[1], c[1]));
    float x, y;

    *unreadable = false;
    if (!(fabsf(area) > 0.0f)) {
        return 0.0f;
    }
    if (!walk->sure) {
        while ((x1 - x0) * (y1 - y0) / (step * step) > (float)walk->reads) {
            step *= 2.0f;
        }
    }
    x0 = fmaxf(x0, 0.0f);
    y0 = fmaxf(y0, 0.0f);
    if (walk->edge) {
        x1 = fminf(x1, (float)walk->view_w);
        y1 = fminf(y1, (float)walk->view_h);
    }
    if (walk->sure) {
        while ((x1 - x0) * (y1 - y0) / (step * step) > (float)walk->reads) {
            step *= 2.0f;
        }
    }
    *coarse = *coarse || step > 1.0f;
    for (y = floorf(y0 / step) * step + 0.5f * step; y < y1; y += step) {
        for (x = floorf(x0 / step) * step + 0.5f * step; x < x1; x += step) {
            float sx = x + 1.0f / 64.0f, sy = y + 1.0f / 128.0f;
            float wa = ((b[0] - sx) * (c[1] - sy) - (c[0] - sx) * (b[1] - sy)) / area;
            float wb = ((c[0] - sx) * (a[1] - sy) - (a[0] - sx) * (c[1] - sy)) / area;
            float wc = 1.0f - wa - wb, depth;
            int r;

            if (wa < 0.0f || wb < 0.0f || wc < 0.0f) {
                continue;
            }
            depth = wa * a[2] + wb * b[2] + wc * c[2];
            depth = depth < 0.0f ? 0.0f : depth > 1.0f ? 1.0f : depth;
            r = asked_cell(asked, x, y, depth);
            if (r < 0) {
                *unreadable = true;
                return -1.0f;
            }
            if (r > 0) {
                passed += step * step;
            }
        }
    }
    return passed;
}

static uint64_t wl_test_ms(void) {
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

// (a hang is a failure, not a stuck run: the alarm ends the test program)
static void on_alarm(int sig) {
    (void)sig;
    static const char msg[] = "test_xbox_nv2a_query: the walk did not end within 20 s (a stuck loop)\n";
    (void)!write(2, msg, sizeof msg - 1u);
    _exit(1);
}

TEST a_bound_past_a_floats_integers_ends_the_walk(void) {
    // a sliver along the row of centres y = 0.5, from x 0 to 3e7: its bounds' area under 64 cells, so a step of a
    // pixel; no centre inside it (the centres are nudged 1/128 down, past its 2e-6 of height). With the cells past
    // the view walked (queryedgeold) the float loop's x stopped at 2^24 (x + 1 == x) below its bound: for good
    static const float a[3] = {0.0f, 0.499999f, 0.5f}, b[3] = {3.0e7f, 0.499999f, 0.5f}, c[3] = {3.0e7f, 0.500001f, 0.5f};
    // the same within 2^24 (1.6e7), in a view wider than that (a bound wrong): the cells a row holds at most
    static const float d[3] = {0.0f, 0.499999f, 0.5f}, e[3] = {1.6e7f, 0.499999f, 0.5f}, f[3] = {1.6e7f, 0.500001f, 0.5f};
    static Asked asked;
    WlNv2aQueryWalk walk = {640u, 480u, 64u, true, false};
    WlNv2aQueryEnd end = WL_NV2A_QUERY_COUNTED;
    bool coarse = false;

    memset(&asked, 0, sizeof asked);
    asked.unreadable_at = -1;
    alarm(20);
    ASSERT_EQ(0.0f, wl_nv2a_query_walk(&walk, a, b, c, asked_cell, &asked, &coarse, &end));
    ASSERT_EQ_FMT((int)WL_NV2A_QUERY_ABSURD, (int)end, "%d");
    ASSERT_EQ(0u, asked.n);
    walk.edge = true;
    walk.view_w = 1u << 25;
    for (int sure = 0; sure < 2; sure++) {
        uint64_t t0 = wl_test_ms();

        walk.sure = sure != 0;
        ASSERT_EQ(0.0f, wl_nv2a_query_walk(&walk, d, e, f, asked_cell, &asked, &coarse, &end));
        ASSERT_EQ_FMT((int)WL_NV2A_QUERY_COUNTED, (int)end, "%d");
        ASSERT_FALSE(coarse);
        ASSERT(wl_test_ms() - t0 < 1000u); // (WL_NV2A_QUERY_SPAN cells, not 1.6e7)
    }
    ASSERT_EQ(0u, asked.n);
    alarm(0);
    PASS();
}

TEST a_corner_not_a_number_infinite_or_far_counts_nothing(void) {
    static Asked asked;
    const float good_b[3] = {40.0f, 10.0f, 0.5f}, good_c[3] = {10.0f, 40.0f, 0.5f};
    const float bad[][3] = {{NAN, 10.0f, 0.5f}, {10.0f, NAN, 0.5f}, {INFINITY, 10.0f, 0.5f},
                            {10.0f, -INFINITY, 0.5f}, {3.0e7f, 10.0f, 0.5f}, {10.0f, -2.0e7f, 0.5f}};
    WlNv2aQueryWalk walk = {640u, 480u, 1024u, true, true};

    memset(&asked, 0, sizeof asked);
    asked.unreadable_at = -1;
    alarm(20);
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        WlNv2aQueryEnd end = WL_NV2A_QUERY_COUNTED;
        bool coarse = false;

        ASSERT_EQ(0.0f, wl_nv2a_query_walk(&walk, bad[i], good_b, good_c, asked_cell, &asked, &coarse, &end));
        ASSERT_EQ_FMT((int)WL_NV2A_QUERY_ABSURD, (int)end, "%d");
        ASSERT_EQ(0.0f, wl_nv2a_query_walk(&walk, good_b, good_c, bad[i], asked_cell, &asked, &coarse, &end));
        ASSERT_EQ_FMT((int)WL_NV2A_QUERY_ABSURD, (int)end, "%d");
    }
    ASSERT_EQ(0u, asked.n);
    // a corner's depth not a number: its cells pass nothing and are not asked; a finite one is asked
    {
        const float a[3] = {10.0f, 10.0f, NAN};
        WlNv2aQueryEnd end = WL_NV2A_QUERY_OVER;
        bool coarse = false;

        ASSERT_EQ(0.0f, wl_nv2a_query_walk(&walk, a, good_b, good_c, asked_cell, &asked, &coarse, &end));
        ASSERT_EQ(WL_NV2A_QUERY_COUNTED, end);
        ASSERT_EQ(0u, asked.n);
        const float d[3] = {10.0f, 10.0f, 0.25f};
        (void)wl_nv2a_query_walk(&walk, d, good_b, good_c, asked_cell, &asked, &coarse, &end);
        ASSERT(asked.n > 0u);
    }
    alarm(0);
    PASS();
}

// a small generator of the test's triangles (the same on every target)
static uint32_t g_seed = 12345u;
static float rnd(float lo, float hi) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return lo + (hi - lo) * (float)(g_seed >> 8) / 16777216.0f;
}

TEST the_cells_are_the_float_loops_for_a_titles_triangles(void) {
    static Asked one, two;
    unsigned compared = 0, counted = 0, refined = 0;

    alarm(60);
    for (unsigned t = 0; t < 4000u; t++) {
        // quads and glows of every size, on the screen, across its edges and off it; some slivers
        float cx = rnd(-200.0f, 840.0f), cy = rnd(-200.0f, 680.0f), size = t % 4u == 0u ? rnd(0.5f, 8.0f) : rnd(2.0f, 400.0f);
        float a[3] = {cx + rnd(-size, size), cy + rnd(-size, size), rnd(-0.1f, 1.1f)};
        float b[3] = {cx + rnd(-size, size), cy + rnd(-size, size), rnd(0.0f, 1.0f)};
        float c[3] = {cx + rnd(-size, size), t % 7u == 0u ? b[1] + rnd(-0.01f, 0.01f) : cy + rnd(-size, size), rnd(0.0f, 1.0f)};
        WlNv2aQueryWalk walk = {t % 5u == 0u ? 320u : 640u, t % 5u == 0u ? 240u : 480u, t % 3u == 0u ? 1024u : 64u,
                                t % 2u == 0u, t % 11u != 0u};
        WlNv2aQueryEnd end;
        bool coarse1 = false, coarse2 = false, unreadable = false;
        float n1, n2;

        if (!walk.edge) {
            walk.view_w = 4096u; // (the old form's cells past the view: a wide one so they stay readable here)
        }
        memset(&one, 0, sizeof one);
        memset(&two, 0, sizeof two);
        one.unreadable_at = two.unreadable_at = t % 13u == 0u ? 5 : -1;
        n1 = float_walk(&walk, a, b, c, &one, &coarse1, &unreadable);
        n2 = wl_nv2a_query_walk(&walk, a, b, c, asked_cell, &two, &coarse2, &end);
        ASSERT_EQ_FMT(one.n, two.n, "%u");
        ASSERT_EQ(coarse1, coarse2);
        if (unreadable) {
            ASSERT_EQ_FMT((int)WL_NV2A_QUERY_UNREADABLE, (int)end, "%d");
        } else {
            ASSERT_EQ_FMT((int)WL_NV2A_QUERY_COUNTED, (int)end, "%d");
            ASSERT_EQ(n1, n2);
        }
        for (unsigned i = 0; i < one.kept; i++) {
            ASSERT_EQ(one.x[i], two.x[i]);
            ASSERT_EQ(one.y[i], two.y[i]);
            ASSERT_EQ(one.depth[i], two.depth[i]);
        }
        compared++;
        counted += one.n != 0u ? 1u : 0u;
        refined += walk.reads > 64u && one.n != 0u ? 1u : 0u;
    }
    alarm(0);
    // (the triangles reached cells: most were on the screen)
    ASSERT_EQ(4000u, compared);
    ASSERT(counted > 1500u);
    ASSERT(refined > 300u);
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    signal(SIGALRM, on_alarm);
    RUN_TEST(a_bound_past_a_floats_integers_ends_the_walk);
    RUN_TEST(a_corner_not_a_number_infinite_or_far_counts_nothing);
    RUN_TEST(the_cells_are_the_float_loops_for_a_titles_triangles);
    GREATEST_MAIN_END();
}
