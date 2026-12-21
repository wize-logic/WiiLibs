// SPDX-License-Identifier: MIT
// GX's pixel pipeline cases (gxconf_tev.h) on the host's software GX: the prediction of what wl_gxconf_tev.dol
// reads back on the console, and the slots' labels, for xbox/tools/gxconf_tev_compare.py.
// `test_xbox_gxconf_tev [prediction.bin [labels.txt]]` (the defaults: gxconf_tev.bin and gxconf_tev_labels.txt
// here). The checks are the SDK's rules where they are plain, read back from the prediction: every case drew, the
// sixteen logic ops (GX.pdf 11.3.3 Table 11-3), the RGBA6 dither (GX.pdf 11.4 Equation 11-7) and its absence
// when off or on RGB8 (man GXSetDither), the alpha compare's tests and logic (man GXSetAlphaCompare), the depth
// compare's functions and update and the early compare's update whatever the alpha test (GX.pdf 11.2, man
// GXSetAlphaCompare), the destination alpha (man GXSetDstAlpha), the konst fractions, linear fog's ends (man
// GXSetFog), the peeks' alpha (man GXPokeAlphaRead).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/host/gx_host.h"
#include "wl/platform/platform.h"
#include "xbox/tests/gpu/gxconf.h"
#include "xbox/tests/gpu/gxconf_tev.h"

static unsigned g_checks, g_failures;

static void check(bool ok, const char *what) {
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("  FAIL %s\n", what);
    }
}

static FILE *g_labels;
static unsigned g_drawn[64];

static void on_log(void *user, const char *line) {
    unsigned i, n;
    char name[40];

    (void)user;
    if (strncmp(line, "GXTEV SLOT ", 11) == 0) {
        if (g_labels != NULL) {
            fprintf(g_labels, "%s\n", line + 11);
        }
        return;
    }
    printf("  %s\n", line);
    if (sscanf(line, "GXCONF %u %39[^:]: %u of", &i, name, &n) == 3 && i < 64u) {
        g_drawn[i] = n;
    }
}

// ---- the prediction read back -------------------------------------------------------------------------------

typedef struct {
    char name[33];
    uint32_t w, h;
    uint32_t *rgba, *z;
} Rec;

static Rec g_rec[64];
static unsigned g_recs;

static uint32_t be(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static bool load(const char *path) {
    FILE *f = fopen(path, "rb");
    uint8_t head[80], run[12];

    if (f == NULL || fseek(f, 32, SEEK_SET) != 0) {
        if (f != NULL) {
            fclose(f);
        }
        return false;
    }
    while (g_recs < 64u && fread(head, 1, 80, f) == 80 && memcmp(head, "CASE", 4) == 0) {
        Rec *r = &g_rec[g_recs++];
        uint32_t n, runs, k, at = 0;

        memcpy(r->name, head + 8, 32);
        r->name[32] = '\0';
        r->w = be(head + 48);
        r->h = be(head + 52);
        n = be(head + 72);
        runs = be(head + 76);
        r->rgba = malloc((size_t)n * sizeof *r->rgba);
        r->z = malloc((size_t)n * sizeof *r->z);
        if (r->rgba == NULL || r->z == NULL || n != r->w * r->h) {
            fclose(f);
            return false;
        }
        for (k = 0; k < runs && fread(run, 1, 12, f) == 12; k++) {
            uint32_t c = be(run), j;

            for (j = 0; j < c && at < n; j++, at++) {
                r->rgba[at] = be(run + 4);
                r->z[at] = be(run + 8);
            }
        }
        if (at != n) {
            fclose(f);
            return false;
        }
    }
    fclose(f);
    return g_recs == wlt_gxconf_count();
}

static const Rec *rec(const char *name) {
    unsigned i;

    for (i = 0; i < g_recs; i++) {
        if (strcmp(g_rec[i].name, name) == 0) {
            return &g_rec[i];
        }
    }
    return NULL;
}

static uint32_t px(const Rec *r, uint32_t x, uint32_t y) {
    return r != NULL && x < r->w && y < r->h ? r->rgba[y * r->w + x] : 0xDEADBEEFu;
}

static uint32_t pz(const Rec *r, uint32_t x, uint32_t y) {
    return r != NULL && x < r->w && y < r->h ? r->z[y * r->w + x] : 0xDEADBEEFu;
}

// slot i's pixel (x, line) of a case whose slots are `h` lines, two to a row
static uint32_t at(const Rec *r, unsigned h, unsigned i, unsigned x, unsigned line) {
    return px(r, (i & 1u) * 256u + x, (i >> 1) * h + line);
}

static uint32_t at_z(const Rec *r, unsigned h, unsigned i, unsigned x, unsigned line) {
    return pz(r, (i & 1u) * 256u + x, (i >> 1) * h + line);
}

static const uint8_t V16[16] = {0, 1, 2, 3, 63, 64, 96, 127, 128, 129, 160, 191, 192, 253, 254, 255};
static uint32_t rgb(uint32_t r, uint32_t g, uint32_t b) {
    return (r & 0xFFu) << 24 | (g & 0xFFu) << 16 | (b & 0xFFu) << 8;
}

// ---- the rules ---------------------------------------------------------------------------------------------------

static uint8_t logic(unsigned op, uint8_t s, uint8_t d) {
    switch (op) {
    case 0: return 0;
    case 1: return (uint8_t)(s & d);
    case 2: return (uint8_t)(s & ~d);
    case 3: return s;
    case 4: return (uint8_t)(~s & d);
    case 5: return d;
    case 6: return (uint8_t)(s ^ d);
    case 7: return (uint8_t)(s | d);
    case 8: return (uint8_t)~(s | d);
    case 9: return (uint8_t)~(s ^ d);
    case 10: return (uint8_t)~d;
    case 11: return (uint8_t)(s | ~d);
    case 12: return (uint8_t)~s;
    case 13: return (uint8_t)(~s | d);
    case 14: return (uint8_t)~(s & d);
    default: return 0xFF;
    }
}

static bool cmp(unsigned f, uint32_t a, uint32_t ref) {
    switch (f) {
    case 0: return false;
    case 1: return a < ref;
    case 2: return a == ref;
    case 3: return a <= ref;
    case 4: return a > ref;
    case 5: return a != ref;
    case 6: return a >= ref;
    default: return true;
    }
}

static uint32_t six_wide(uint32_t six) {
    return (six << 2 | six >> 4) & 0xFFu;
}

static uint32_t dithered(uint32_t c, unsigned x, unsigned y) {
    static const uint8_t b[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

    return six_wide((((c - (c >> 6)) << 2) + b[y & 3u][x & 3u]) >> 4);
}

#define CLEAR 0x200818FFu

static void check_rules(void) {
    const Rec *r;
    unsigned i, x, l, bad;
    char what[128];

    // the logic ops: src (x, row, 255 - x), dst (row, x, 255 - row)
    r = rec("blend_logic");
    for (i = 0; i < 16u; i++) {
        for (bad = 0, l = 0; l < 16u; l++) {
            for (x = 0; x < 256u; x++) {
                uint8_t v = V16[l];
                uint32_t want = rgb(logic(i, (uint8_t)x, v), logic(i, v, (uint8_t)x), logic(i, (uint8_t)(255u - x),
                                                                                          (uint8_t)(255u - v)));

                bad += (at(r, 16, i, x, l) & 0xFFFFFF00u) != want;
            }
        }
        snprintf(what, sizeof what, "blend_logic: op %u is GX.pdf Table 11-3's (%u pixels differ)", i, bad);
        check(bad == 0u, what);
    }
    // the dither: on (eq 11-7 at the EFB's pixel), off (truncated); RGB8 untouched
    r = rec("dither_rgba6");
    for (bad = 0, l = 0; l < 16u; l++) {
        for (x = 0; x < 256u; x++) {
            uint32_t v = V16[l], want = dithered(x, x, l) << 24 | dithered(v, x, l) << 16 | dithered(255u - x, x, l) << 8;

            bad += (at(r, 16, 0, x, l) & 0xFFFFFF00u) != want;
            bad += (at(r, 16, 1, x, l) & 0xFFFFFF00u) != (six_wide(x >> 2) << 24 | six_wide(v >> 2) << 16 |
                                                          six_wide((255u - x) >> 2) << 8);
        }
    }
    check(bad == 0u, "dither_rgba6: eq 11-7 on, truncated off");
    r = rec("dither_rgb8");
    for (bad = 0, l = 0; l < 16u; l++) {
        for (x = 0; x < 256u; x++) {
            uint32_t want = rgb(x, V16[l], 255u - x) | 0xFFu;

            bad += at(r, 16, 0, x, l) != want || at(r, 16, 1, x, l) != want;
        }
    }
    check(bad == 0u, "dither_rgb8: no dither on RGB8, on or off");
    // the alpha compare: alpha x
    r = rec("alpha_one");
    for (bad = 0, i = 0; i < 56u; i++) {
        static const uint8_t ref[7] = {0, 1, 64, 127, 128, 254, 255};

        for (x = 0; x < 256u; x++) {
            bool drawn = (at(r, 8, i, x, 0) | 0xFFu) != CLEAR;

            bad += drawn != cmp(i / 7u, x, ref[i % 7u]);
        }
    }
    check(bad == 0u, "alpha_one: each function and reference");
    r = rec("alpha_two");
    for (bad = 0, i = 0; i < 56u; i++) {
        static const uint8_t pair[14][4] = {{4, 64, 1, 192},  {1, 64, 4, 192},  {2, 128, 2, 128}, {2, 10, 2, 20},
                                            {6, 100, 3, 100}, {7, 0, 0, 0},     {0, 0, 0, 0},     {7, 0, 7, 0},
                                            {3, 0, 6, 255},   {5, 0, 5, 255},   {4, 200, 4, 100}, {1, 30, 3, 30},
                                            {6, 128, 1, 128}, {0, 0, 7, 0}};
        const uint8_t *p = pair[i % 14u];

        for (x = 0; x < 256u; x++) {
            bool a = cmp(p[0], x, p[1]), b = cmp(p[2], x, p[3]), want;
            bool drawn = (at(r, 8, i, x, 0) | 0xFFu) != CLEAR;

            switch (i / 14u) {
            case 0: want = a && b; break;
            case 1: want = a || b; break;
            case 2: want = a != b; break;
            default: want = a == b; break;
            }
            bad += drawn != want;
        }
    }
    check(bad == 0u, "alpha_two: each logic of two tests");
    // the depth compare: base 0.5 (306090), the test (f0c010) at 0.5 - 1/1024, 0.5, 0.5 + 1/1024
    r = rec("zcompare");
    for (bad = 0, i = 0; i < 16u; i++) {
        static const int rel[3] = {-1, 0, 1};
        unsigned third;

        for (third = 0; third < 3u; third++) {
            unsigned xx = third * 85u + 40u;
            uint32_t base = at_z(r, 16, 0, xx, 8);
            bool pass;

            switch (i / 2u) {
            case 0: pass = false; break;
            case 1: pass = rel[third] < 0; break;
            case 2: pass = rel[third] == 0; break;
            case 3: pass = rel[third] <= 0; break;
            case 4: pass = rel[third] > 0; break;
            case 5: pass = rel[third] != 0; break;
            case 6: pass = rel[third] >= 0; break;
            default: pass = true; break;
            }
            bad += (at(r, 16, i, xx, 8) & 0xFFFFFF00u) != (pass ? 0xF0C01000u : 0x30609000u);
            bad += (at_z(r, 16, i, xx, 8) != base) != (pass && (i & 1u) != 0u && rel[third] != 0);
        }
    }
    check(bad == 0u, "zcompare: each function, the update only where it passes");
    check(at_z(r, 16, 16, 40, 8) == at_z(r, 16, 0, 128, 8) && (at(r, 16, 16, 40, 8) & 0xFFFFFF00u) == 0xF0C01000u,
          "zcompare: the compare off writes the colour and not the depth (GX.pdf 11.2)");
    check(at_z(r, 16, 18, 10, 8) == at_z(r, 16, 18, 200, 8) && at_z(r, 16, 18, 10, 8) < at_z(r, 16, 0, 128, 8) &&
              (at(r, 16, 18, 10, 8) & 0xFFFFFF00u) == 0x30609000u,
          "zcompare: early, the depth written where the alpha test fails (man GXSetAlphaCompare)");
    check(at_z(r, 16, 19, 10, 8) == at_z(r, 16, 0, 128, 8) && at_z(r, 16, 19, 200, 8) < at_z(r, 16, 0, 128, 8),
          "zcompare: late, the depth written only where the alpha test passes");
    // the destination alpha: 0x40 written as six bits (0x41), the colour the unblended source
    r = rec("blend_rgba6");
    check((at(r, 16, 28, 100, 3) & 0xFFu) == 0x41u && (at(r, 16, 30, 100, 3) & 0xFFu) == six_wide(100u >> 2),
          "blend_rgba6: destination alpha 0x40 written, not with the alpha update off");
    // the konst fractions: 1, 7/8 .. 1/8 of 255
    r = rec("tev_konst");
    {
        static const uint8_t frac[8] = {255, 223, 191, 159, 128, 96, 64, 32};

        for (bad = 0, i = 0; i < 8u; i++) {
            bad += (at(r, 8, i, 7, 3) >> 24) != frac[i];
        }
        check(bad == 0u, "tev_konst: the fractions n/8");
    }
    check(at(r, 8, 8, 7, 3) == 0x123456FFu && at(r, 8, 52, 7, 3) == 0x112233FFu,
          "tev_konst: K0 and C0 as given");
    // linear fog: none at depth 0, nearly all at the right end (orthographic 0..1)
    r = rec("fog_ortho");
    check((at(r, 8, 0, 0, 3) >> 24) <= 2u && (at(r, 8, 0, 255, 3) >> 24) >= 0xF0u,
          "fog_ortho: linear from the source's colour to the fog's");
    check((at(r, 8, 15, 255, 3) & 0xFFFFFF00u) == 0x00FF4000u, "fog_ortho: none without fog");
    // the peeks' alpha: 0x00, the EFB's (x as six bits), and GXInit's default 0xFF, as the console's (gxconf_tev;
    // WL_GX_PEEKOLD: the host's earlier default, the EFB's)
    check((px(rec("peek_alpha_00"), 100, 3) & 0xFFu) == 0u, "peek_alpha_00 reads 0");
    check((px(rec("peek_alpha_efb"), 100, 3) & 0xFFu) == six_wide(100u >> 2), "peek_alpha_efb reads the EFB's");
    check((px(rec("peek_alpha_default"), 100, 3) & 0xFFu) ==
              (getenv("WL_GX_PEEKOLD") != NULL ? six_wide(100u >> 2) : 0xFFu),
          "peek_alpha_default reads GXInit's 0xFF on the host too");
}

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "gxconf_tev.bin";
    const char *labels = argc > 2 ? argv[2] : "gxconf_tev_labels.txt";
    WlGxSoftConfig cfg;
    unsigned i;
    int cases;

    printf("gxconf_tev: %u cases -> %s, labels %s\n", wlt_gxconf_count(), path, labels);
    g_labels = fopen(labels, "w");
    check(g_labels != NULL, "the labels file opens");
    memset(&cfg, 0, sizeof cfg);
    check(wl_gx_init() == WL_OK, "GX starts");
    wl_host_gx_direct_reset();
    check(wl_gxsoft_attach(&cfg) == WL_OK, "gxsoft attaches");
    wlt_gxconf_tev_labels(true);
    cases = wlt_gxconf_run(path, WL_GXCONF_HOST_FLOAT, 0, wlt_gxconf_count(), on_log, NULL);
    wlt_gxconf_tev_labels(false);
    wl_gxsoft_detach();
    wl_gx_shutdown();
    if (g_labels != NULL) {
        fclose(g_labels);
    }
    check(cases == (int)wlt_gxconf_count(), "every case ran");
    for (i = 0; i < wlt_gxconf_count(); i++) {
        char what[96];

        snprintf(what, sizeof what, "case %s drew", wlt_gxconf_name(i));
        check(g_drawn[i] != 0u, what);
    }
    check(load(path), "the prediction reads back");
    if (g_recs == wlt_gxconf_count()) {
        check_rules();
    }
    for (i = 0; i < g_recs; i++) {
        free(g_rec[i].rgba);
        free(g_rec[i].z);
    }
    printf("gxconf_tev: %u checks, %u failed\n", g_checks, g_failures);
    return g_failures == 0u ? 0 : 1;
}
