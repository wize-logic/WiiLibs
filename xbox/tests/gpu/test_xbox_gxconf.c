// SPDX-License-Identifier: MIT
// The GX conformance cases (gxconf.h) on the host's software GX: the prediction of what the console's GX draws,
// written for xbox/tools/gxconf_compare.py, once with gxsoft's default clip model and once with its console model
// (WL_GXSOFT_CLIP_HARDWARE). `test_xbox_gxconf [float.bin [hw.bin]]` (the defaults: gxconf_float.bin and
// gxconf_hw.bin here). The checks are the cases' own arithmetic, where it is plain: each case drew, what is in
// front of the eye drew and what is not did not, the fan has no crack or overlap, the far plane of the depth
// window clips, the NaN corner's neighbour is drawn.
#define _POSIX_C_SOURCE 200809L // (setenv)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/host/gx_host.h"
#include "wl/platform/platform.h"
#include "xbox/tests/gpu/gxconf.h"

static unsigned g_checks, g_failures;

static void check(bool ok, const char *what) {
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("  FAIL %s\n", what);
    }
}

// the summary lines, kept to be looked at: "GXCONF <i> <name>: <covered> of <n> drawn, ..."
static char g_lines[96][160];
static unsigned g_line_count;
// the issues gxsoft found in each case's draws (WL_GXSOFT_ISSUE_*), the case being drawn
static uint32_t g_issues[96];
static unsigned g_case;

static void on_log(void *user, const char *line) {
    unsigned i;

    (void)user;
    printf("  %s\n", line);
    if (g_line_count < 96u && strncmp(line, "GXCONF ", 7) == 0 && line[7] >= '0' && line[7] <= '9') {
        snprintf(g_lines[g_line_count++], sizeof g_lines[0], "%s", line);
    }
    if (sscanf(line, "GXCONF case %u", &i) == 1 && i < 96u) {
        g_case = i;
        g_issues[i] = 0;
    }
}

static void on_draw(void *user, const WlGxSoftDraw *d) {
    (void)user;
    g_issues[g_case] |= d->issues;
}

static uint32_t issues(const char *name) {
    unsigned i;

    for (i = 0; i < wlt_gxconf_count(); i++) {
        if (strcmp(wlt_gxconf_name(i), name) == 0) {
            return g_issues[i];
        }
    }
    return 0xFFFFFFFFu;
}

static unsigned covered(const char *name) {
    unsigned i, n, all;
    char key[48];

    snprintf(key, sizeof key, " %s: ", name);
    for (i = 0; i < g_line_count; i++) {
        const char *at = strstr(g_lines[i], key);

        if (at != NULL && sscanf(at + strlen(key), "%u of %u", &n, &all) == 2) {
            return n;
        }
    }
    return 0xFFFFFFFFu;
}

static bool run(const char *path, unsigned platform, WlGxSoftClip model) {
    WlGxSoftConfig cfg;
    int cases;

    memset(&cfg, 0, sizeof cfg);
    cfg.draw = on_draw;
    g_line_count = 0;
    if (wl_gx_init() != WL_OK) {
        return false;
    }
    wl_host_gx_direct_reset();
    if (wl_gxsoft_attach(&cfg) != WL_OK) {
        return false;
    }
    wl_gxsoft_clip_model(model);
    cases = wlt_gxconf_run(path, platform, 0, wlt_gxconf_count(), on_log, NULL);
    wl_gxsoft_detach();
    wl_gx_shutdown();
    return cases == (int)wlt_gxconf_count();
}

// a case's file record read back: the sample at window pixel (x, y)
static bool sample(const char *path, const char *name, unsigned x, unsigned y, uint32_t *rgba, uint32_t *z) {
    FILE *f = fopen(path, "rb");
    uint8_t head[20 * 4];
    bool found = false;

    if (f == NULL || fseek(f, 32, SEEK_SET) != 0) {
        if (f != NULL) {
            fclose(f);
        }
        return false;
    }
    while (!found && fread(head, 1, 8, f) == 8 && memcmp(head, "CASE", 4) == 0) {
        uint32_t w[20], runs, cw, k;

        if (fread(head + 8, 1, sizeof head - 8, f) != sizeof head - 8) {
            break;
        }
        for (k = 0; k < 20u; k++) {
            w[k] = (uint32_t)head[4 * k] << 24 | (uint32_t)head[4 * k + 1] << 16 | (uint32_t)head[4 * k + 2] << 8 |
                   head[4 * k + 3];
        }
        runs = w[19];
        cw = (w[12] + w[14] - 1u) / w[14];
        if (strncmp((const char *)head + 8, name, 32) == 0) {
            uint32_t at = (y / w[14]) * cw + x / w[14], seen = 0, r;
            uint8_t px[12];

            for (r = 0; r < runs && fread(px, 1, 12, f) == 12; r++) {
                uint32_t count = (uint32_t)px[0] << 24 | (uint32_t)px[1] << 16 | (uint32_t)px[2] << 8 | px[3];

                if (at < seen + count) {
                    *rgba = (uint32_t)px[4] << 24 | (uint32_t)px[5] << 16 | (uint32_t)px[6] << 8 | px[7];
                    *z = (uint32_t)px[8] << 24 | (uint32_t)px[9] << 16 | (uint32_t)px[10] << 8 | px[11];
                    found = true;
                    break;
                }
                seen += count;
            }
            break;
        }
        if (fseek(f, (long)runs * 12, SEEK_CUR) != 0) {
            break;
        }
    }
    fclose(f);
    return found;
}

// a case's samples from its file record (row by row): their count (0: not found)
static uint32_t load_case(const char *path, const char *name, uint32_t *rgba, uint32_t *z, uint32_t most) {
    FILE *f = fopen(path, "rb");
    uint8_t head[20 * 4], px[12];
    uint32_t n = 0;

    if (f == NULL || fseek(f, 32, SEEK_SET) != 0) {
        if (f != NULL) {
            fclose(f);
        }
        return 0;
    }
    while (fread(head, 1, sizeof head, f) == sizeof head && memcmp(head, "CASE", 4) == 0) {
        uint32_t runs = (uint32_t)head[76] << 24 | (uint32_t)head[77] << 16 | (uint32_t)head[78] << 8 | head[79], r;

        if (strncmp((const char *)head + 8, name, 32) != 0) {
            if (fseek(f, (long)runs * 12, SEEK_CUR) != 0) {
                break;
            }
            continue;
        }
        for (r = 0; r < runs && fread(px, 1, 12, f) == 12; r++) {
            uint32_t count = (uint32_t)px[0] << 24 | (uint32_t)px[1] << 16 | (uint32_t)px[2] << 8 | px[3], k;

            for (k = 0; k < count && n < most; k++, n++) {
                rgba[n] = (uint32_t)px[4] << 24 | (uint32_t)px[5] << 16 | (uint32_t)px[6] << 8 | px[7];
                z[n] = (uint32_t)px[8] << 24 | (uint32_t)px[9] << 16 | (uint32_t)px[10] << 8 | px[11];
            }
        }
        break;
    }
    fclose(f);
    return n;
}

// Two cases' pictures in one file compared: samples drawn by one alone, drawn by both with a colour channel more
// than `colour` apart, and the most their depths differ
typedef struct {
    uint32_t alone, colours, depth, drawn;
} CaseDiff;

static CaseDiff case_diff(const char *path, const char *a, const char *b, unsigned colour) {
    enum { MOST = 640u * 448u };
    static uint32_t ra[MOST], za[MOST], rb[MOST], zb[MOST];
    uint32_t na = load_case(path, a, ra, za, MOST), nb = load_case(path, b, rb, zb, MOST), i;
    CaseDiff d = {0xFFFFFFFFu, 0, 0, 0};

    if (na == 0 || na != nb) {
        return d;
    }
    d.alone = 0;
    for (i = 0; i < na; i++) {
        bool da = za[i] != 0xFFFFFFu, db = zb[i] != 0xFFFFFFu;
        unsigned s;

        if (da != db) {
            d.alone++;
            continue;
        }
        if (!da) {
            continue;
        }
        d.drawn++;
        for (s = 8; s < 32; s += 8) {
            int c = (int)((ra[i] >> s) & 0xFFu) - (int)((rb[i] >> s) & 0xFFu);

            if ((unsigned)(c < 0 ? -c : c) > colour) {
                d.colours++;
                break;
            }
        }
        {
            uint32_t dz = za[i] > zb[i] ? za[i] - zb[i] : zb[i] - za[i];

            d.depth = dz > d.depth ? dz : d.depth;
        }
    }
    return d;
}

int main(int argc, char **argv) {
    const char *float_path = argc > 1 ? argv[1] : "gxconf_float.bin";
    const char *hw_path = argc > 2 ? argv[2] : "gxconf_hw.bin";
    uint32_t rgba = 0, z = 0;
    unsigned i;

    printf("gxconf: %u cases, gxsoft's console clip model -> %s\n", wlt_gxconf_count(), hw_path);
    check(run(hw_path, WL_GXCONF_HOST_HW, WL_GXSOFT_CLIP_HARDWARE), "every case ran (console model)");
    printf("gxconf: the default clip model -> %s\n", float_path);
    check(run(float_path, WL_GXCONF_HOST_FLOAT, WL_GXSOFT_CLIP_FLOAT), "every case ran (default model)");
    // (the cut forms judged without GX's 1/12 snap, zmatch's: the cut's new corners on the near plane
    // snap apart from the points GX clips to itself, which moves depth by a step where the cut is right; the
    // console's _cut cases judge the snap)
    const char *ideal_path = "gxconf_ideal.bin";
    setenv("WL_GXSOFT_SAMPLEOLD", "1", 1);
    check(run(ideal_path, WL_GXCONF_HOST_FLOAT, WL_GXSOFT_CLIP_FLOAT), "every case ran (default model, no snap)");
    unsetenv("WL_GXSOFT_SAMPLEOLD");

    // every case drew something
    for (i = 0; i < wlt_gxconf_count(); i++) {
        char what[96];

        snprintf(what, sizeof what, "case %s drew", wlt_gxconf_name(i));
        check(covered(wlt_gxconf_name(i)) != 0u && covered(wlt_gxconf_name(i)) != 0xFFFFFFFFu, what);
    }
    // the first triangle: its centroid is the three colours' mean, its depth 1 - 0.1 / 1 (the fit)
    check(sample(float_path, "tri_basic", 193 - 96, 173 - 96, &rgba, &z) && (rgba >> 24) > 0x40u &&
              ((rgba >> 16) & 0xFFu) > 0x40u && ((rgba >> 8) & 0xFFu) > 0x40u,
          "tri_basic: the centroid mixes the three colours");
    check(z > 15099000u && z < 15100500u, "tri_basic: depth 0.9 (the fit at w 1)");
    // the ladder: w 0.1001 just past the near plane draws near depth 0; w 65536 near 1
    check(sample(float_path, "depth_ladder", 30 - 8, 220 - 196, &rgba, &z) && z < 0x5000u,
          "depth_ladder: w 0.1001 at the near plane");
    check(sample(float_path, "depth_ladder", 8 + 62 * 9 + 20 - 8, 220 - 196, &rgba, &z) && z > 0xFFFF00u,
          "depth_ladder: w 65536 at the far end");
    // the depth window clips beyond w 1000: the last three quads are not drawn
    check(sample(float_path, "depth_ladder_window", 8 + 62 * 8 + 20 - 8, 220 - 196, &rgba, &z) && z == 0xFFFFFFu,
          "depth_ladder_window: w 1050 beyond the far plane");
    check(sample(float_path, "depth_ladder_window", 8 + 62 * 7 + 20 - 8, 220 - 196, &rgba, &z) && z != 0xFFFFFFu,
          "depth_ladder_window: w 1039 in front of it");
    // the fan: every pixel within 25 of the centre drawn once (0x40), none twice or missed
    {
        unsigned x, y, bad = 0;

        for (y = 0; y < 72u; y++) {
            for (x = 0; x < 72u; x++) {
                float dx = (float)(284 + x) + 0.5f - 320.37f, dy = (float)(204 + y) + 0.5f - 240.81f;

                if (dx * dx + dy * dy < 25.0f * 25.0f &&
                    (!sample(float_path, "fan", x, y, &rgba, &z) || (rgba >> 24) != 0x40u)) {
                    bad++;
                }
            }
        }
        check(bad == 0u, "fan: no crack, no overlap");
    }
    // the texture unit's limits flagged where the cases pass them, and only there
    check(issues("tex_persp") == 0u && issues("tex_q_one") == 0u && issues("tex_range_64k") == 0u &&
              issues("tex_range_over") == 0u,
          "no texture issue within GX's ranges (a repeat's coordinates moved toward 0)");
    check(issues("tex_extent_over") == WL_GXSOFT_ISSUE_TEXEL_RANGE, "tex_extent_over: 134400 texels across a triangle");
    check(issues("tex_q_cross") == WL_GXSOFT_ISSUE_Q_SIGN, "tex_q_cross: q of both signs");
    // a NaN corner's triangle is not drawn and its neighbour is
    check(sample(float_path, "vertex_nan", 450, 340, &rgba, &z) && rgba == 0x00FF00FFu,
          "vertex_nan: the plain triangle beside it drawn");
    // the cut forms (guardclip): in the default model the same picture as the case GX clips itself, but for the
    // samples along the near plane's inset and an edge's rounding; in the console's model the straddles' colours
    // the default model's (no colour extrapolated at a clip point, HW2 errata 1.2)
    {
        static const char *const cut[] = {"near_clip", "straddle_001", "straddle_1", "straddle_100", "straddle_1e4",
                                          "straddle_two", "straddle_tex", "sliver_w0", "w_zero", "w_tiny",
                                          "guard_huge", "xf_floor", "xf_floor_cpu", "vertex_inf", "vertex_nan"};
        unsigned c;

        for (c = 0; c < sizeof cut / sizeof cut[0]; c++) {
            char name[48], what[160];
            CaseDiff same, hw_uncut, hw_cut;

            snprintf(name, sizeof name, "%s_cut", cut[c]);
            same = case_diff(ideal_path, cut[c], name, 2);
            hw_uncut = case_diff(hw_path, cut[c], name, 8);
            {
                // (the console model's cut form against the default model's case: one file each)
                enum { MOST = 640u * 448u };
                static uint32_t ra[MOST], za[MOST], rb[MOST], zb[MOST];
                uint32_t na = load_case(float_path, cut[c], ra, za, MOST), nb = load_case(hw_path, name, rb, zb, MOST), s0;

                memset(&hw_cut, 0, sizeof hw_cut);
                for (s0 = 0; s0 < na && na == nb; s0++) {
                    unsigned s;

                    if ((za[s0] != 0xFFFFFFu) != (zb[s0] != 0xFFFFFFu)) {
                        hw_cut.alone++;
                        continue;
                    }
                    for (s = 8; s < 32 && za[s0] != 0xFFFFFFu; s += 8) {
                        int d = (int)((ra[s0] >> s) & 0xFFu) - (int)((rb[s0] >> s) & 0xFFu);

                        if ((d < 0 ? -d : d) > 8) {
                            hw_cut.colours++;
                            break;
                        }
                    }
                }
            }
            printf("  cut %-14s default model: %u alone, %u colours > 2, depth %u of %u drawn; console model: uncut "
                   "against cut %u alone, %u colours > 8; cut against the default model %u alone, %u colours > 8\n",
                   cut[c], (unsigned)same.alone, (unsigned)same.colours, (unsigned)same.depth, (unsigned)same.drawn,
                   (unsigned)hw_uncut.alone, (unsigned)hw_uncut.colours, (unsigned)hw_cut.alone,
                   (unsigned)hw_cut.colours);
            snprintf(what, sizeof what, "%s_cut: the default model's picture of %s (no snap)", cut[c], cut[c]);
            check(same.alone != 0xFFFFFFFFu && same.alone <= 16u && same.colours <= 16u && same.depth <= 64u, what);
        }
    }
    printf("gxconf: %u checks, %u failed\n", g_checks, g_failures);
    return g_failures == 0u ? 0 : 1;
}
