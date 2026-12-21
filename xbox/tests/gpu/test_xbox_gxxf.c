// SPDX-License-Identifier: MIT
// The transform unit's cases (gxxf.h) on the host: the model's predictions of wl_gxconf_gxxf.dol's file, one a
// variant (WLT_XF_V_*: `test_xbox_gxxf DIR` writes DIR/gxxf_v0.bin .. gxxf_v7.bin, the platform word
// WLT_XF_FILE + the variant), for xbox/tools/gxxf_compare.py. The checks are the cases' and the model's own:
// every case ran without a mistake of its own and drew, the matrices loaded by index predict what the ones loaded
// in the FIFO do, a position code and a colour code read back as the SDK's rules make them, each variant changes
// the cases it is about and no other, and the production path's cases do not depend on the variants.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/host/gx_host.h"
#include "wl/platform/platform.h"
#include "xbox/tests/gpu/gxconf.h"
#include "xbox/tests/gpu/gxxf.h"

static unsigned g_checks, g_failures;
static unsigned g_drawn[64];
static bool g_case_error;

static void check(bool ok, const char *what) {
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("  FAIL %s\n", what);
    }
}

static void on_log(void *user, const char *line) {
    unsigned i, covered, n;
    char name[48];
    bool quiet = *(const bool *)user;

    if (!quiet) {
        printf("  %s\n", line);
    }
    if (sscanf(line, "GXCONF %u %47[a-z0-9_]: %u of %u drawn", &i, name, &covered, &n) == 4 && i < 64u) {
        g_drawn[i] = covered;
    }
    if (strstr(line, "CASE ERROR") != NULL) {
        g_case_error = true;
    }
}

static bool run(const char *path, unsigned variant, bool quiet) {
    WlGxSoftConfig cfg;
    int cases;

    memset(&cfg, 0, sizeof cfg);
    if (wl_gx_init() != WL_OK) {
        return false;
    }
    wl_host_gx_direct_reset();
    if (wl_gxsoft_attach(&cfg) != WL_OK) {
        return false;
    }
    wl_gxsoft_clip_model(WL_GXSOFT_CLIP_HARDWARE);
    cases = wlt_gxconf_run(path, WLT_XF_FILE + variant, 0, wlt_gxconf_count(), on_log, &quiet);
    wl_gxsoft_detach();
    wl_gx_shutdown();
    return cases == (int)wlt_gxconf_count();
}

// a file's case: its samples (colour, depth), n of them
typedef struct {
    uint32_t n;
    uint32_t *rgba, *z;
} Samples;

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static bool read_case(const char *path, const char *name, Samples *out) {
    FILE *f = fopen(path, "rb");
    uint8_t head[80], px[12];
    bool found = false;

    memset(out, 0, sizeof *out);
    if (f == NULL || fseek(f, 32, SEEK_SET) != 0) {
        if (f != NULL) {
            fclose(f);
        }
        return false;
    }
    while (!found && fread(head, 1, 8, f) == 8 && memcmp(head, "CASE", 4) == 0) {
        uint32_t runs, r, at = 0;

        if (fread(head + 8, 1, sizeof head - 8, f) != sizeof head - 8) {
            break;
        }
        runs = rd32(head + 76);
        if (strncmp((const char *)head + 8, name, 32) != 0) {
            if (fseek(f, (long)runs * 12, SEEK_CUR) != 0) {
                break;
            }
            continue;
        }
        out->n = rd32(head + 72);
        out->rgba = calloc(out->n + 1u, sizeof *out->rgba);
        out->z = calloc(out->n + 1u, sizeof *out->z);
        for (r = 0; r < runs && fread(px, 1, 12, f) == 12; r++) {
            uint32_t count = rd32(px), k;

            for (k = 0; k < count && at < out->n; k++, at++) {
                out->rgba[at] = rd32(px + 4);
                out->z[at] = rd32(px + 8);
            }
        }
        found = at == out->n;
    }
    fclose(f);
    return found;
}

static void release(Samples *s) {
    free(s->rgba);
    free(s->z);
    memset(s, 0, sizeof *s);
}

// the samples of one case in two files that differ (colour or depth)
static unsigned differ(const char *a, const char *b, const char *name) {
    Samples sa, sb;
    unsigned d = 0, i;

    if (!read_case(a, name, &sa) || !read_case(b, name, &sb) || sa.n != sb.n) {
        release(&sa);
        release(&sb);
        return 0xFFFFFFFFu;
    }
    for (i = 0; i < sa.n; i++) {
        d += sa.rgba[i] != sb.rgba[i] || sa.z[i] != sb.z[i];
    }
    release(&sa);
    release(&sb);
    return d;
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : ".";
    char path[8][512], what[160];
    unsigned v, i;

    for (v = 0; v < WLT_XF_VARIANTS; v++) {
        snprintf(path[v], sizeof path[v], "%s/gxxf_v%u.bin", dir, v);
        printf("gxxf: %u cases, variant %u -> %s\n", wlt_gxconf_count(), v, path[v]);
        memset(g_drawn, 0, sizeof g_drawn);
        snprintf(what, sizeof what, "every case ran (variant %u)", v);
        check(run(path[v], v, v != 0u), what);
        if (v == 0u) {
            for (i = 0; i < wlt_gxconf_count(); i++) {
                snprintf(what, sizeof what, "case %s drew", wlt_gxconf_name(i));
                check(g_drawn[i] != 0u, what);
            }
        }
    }
    check(!g_case_error && wlt_xf_errors() == 0u, "no case made a vertex its descriptor does not describe");

    // the matrices loaded by index are the matrices loaded in the FIFO
    check(differ(path[0], path[0], "mtx_pos_imm") == 0u, "a file against itself");
    {
        Samples a, b;
        unsigned d = 0;

        if (read_case(path[0], "mtx_pos_imm", &a) && read_case(path[0], "mtx_pos_idx", &b) && a.n == b.n) {
            for (i = 0; i < a.n; i++) {
                d += a.rgba[i] != b.rgba[i] || a.z[i] != b.z[i];
            }
        } else {
            d = 1;
        }
        check(d == 0u, "mtx_pos_idx predicts what mtx_pos_imm does");
        release(&a);
        release(&b);
    }
    // a position code by the depth: pos_s16 at frac 0, point (0, 0): code = (mix(0, 0) & 255) - 32768,
    // z' = code 2^-17 - 1/2, the depth (z' + 1) (2^24 - 1) within a step, or (gxsoft's console depth,
    // vertex_depth) ceil(2^24 (z' + 1)) moved by z''s binade, -2 .. +3 steps of it; and an RGB565 colour: code 3
    // is (0, 0, 24)
    {
        Samples s;

        check(read_case(path[0], "pos_s16", &s) && s.n == 64u * 48u, "pos_s16 read");
        if (s.n != 0u) {
            uint32_t h = 0u * 2654435761u ^ (0u + 0x9E3779B9u) * 2246822519u, code;
            double zp, depth;

            h ^= h >> 15;
            h *= 2246822519u;
            h ^= h >> 13;
            code = h & 255u;
            zp = ((double)code - 32768.0) / 131072.0 - 0.5;
            depth = (zp + 1.0) * 16777215.0;
            snprintf(what, sizeof what, "pos_s16: point (0, 0) at depth %06x, %.1f from code %u", (unsigned)s.z[0],
                     depth, (unsigned)code);
            if (getenv("WL_GXSOFT_DEPTHOLD") != NULL) {
                check(s.z[0] + 1.0 >= depth && s.z[0] <= depth + 1.0, what);
            } else {
                check(s.z[0] + 2.0 >= depth && s.z[0] <= depth + 3.0, what);
            }
        }
        release(&s);
        check(read_case(path[0], "clr_formats", &s) && s.n != 0u && s.rgba[0] == 0x000018FFu,
              "clr_formats: RGB565 0x0003 reads (0, 0, 24)");
        release(&s);
    }
    // each variant changes the cases it is about, and not the others
    check(differ(path[0], path[WLT_XF_V_INTEGER], "lit_matamb") > 100u, "the integer lighting changes lit_matamb");
    check(differ(path[0], path[WLT_XF_V_INTEGER], "mtx_pos_imm") == 0u, "the integer lighting leaves mtx_pos_imm");
    check(differ(path[0], path[WLT_XF_V_PAIRWISE], "mtx_dot") > 100u, "the pairwise sums change mtx_dot");
    check(differ(path[0], path[WLT_XF_V_PAIRWISE], "clr_formats") == 0u, "the pairwise sums leave clr_formats");
    check(differ(path[0], path[WLT_XF_V_LIGHT20], "lit_dist") + differ(path[0], path[WLT_XF_V_LIGHT20], "lit_sum") +
                  differ(path[0], path[WLT_XF_V_LIGHT20], "lit_spot") >
              0u,
          "20-bit light parameters change lit_dist, lit_sum or lit_spot");
    for (v = 1; v < WLT_XF_VARIANTS; v++) {
        snprintf(what, sizeof what, "lit_production and tg_sphere (the direct layer's model) the same in variant %u",
                 v);
        check(differ(path[0], path[v], "lit_production") == 0u && differ(path[0], path[v], "tg_sphere") == 0u, what);
    }
    printf("gxxf: %u checks, %u failed\n", g_checks, g_failures);
    return g_failures == 0u ? 0 : 1;
}
