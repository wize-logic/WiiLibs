// SPDX-License-Identifier: MIT
// The GX texture conformance cases (gxconf_tex.h) on the host's software GX: the prediction of what the console's
// wl_gxconf_gxtex.dol reads back, written for xbox/tools/gxtex_compare.py. `test_xbox_gxconf_tex [out.bin]` (the
// default gxtex_host.bin here). The checks are the cases' own arithmetic where it is plain: every case drew (or
// copied), a format's texels are its codes widened as GX widens them, a copy holds the pattern, the level of detail
// grows down a sweep, the indirect region's first offset (0, 0) leaves the texture where it was.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/host/gx_host.h"
#include "wl/platform/platform.h"
#include "xbox/tests/gpu/gxconf_tex.h"

static unsigned g_checks, g_failures;
static char g_lines[160][160];
static unsigned g_line_count;

static void check(bool ok, const char *what) {
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("  FAIL %s\n", what);
    }
}

static void on_log(void *user, const char *line) {
    (void)user;
    printf("  %s\n", line);
    if (g_line_count < 160u && strncmp(line, "GXCONF ", 7) == 0 && line[7] >= '0' && line[7] <= '9') {
        snprintf(g_lines[g_line_count++], sizeof g_lines[0], "%s", line);
    }
}

// a case's summary: drawn samples (EFB) or bytes copied
static unsigned drawn(const char *name) {
    unsigned i, n, all;
    char key[48];

    snprintf(key, sizeof key, " %s: ", name);
    for (i = 0; i < g_line_count; i++) {
        const char *at = strstr(g_lines[i], key);

        if (at != NULL) {
            at += strlen(key);
            if (sscanf(at, "%u of %u", &n, &all) == 2 || sscanf(at, "%u bytes", &n) == 1) {
                return n;
            }
        }
    }
    return 0xFFFFFFFFu;
}

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// a case's record read back: the sample at window column x, row y
static bool sample(const char *path, const char *name, unsigned x, unsigned y, uint32_t *rgba, uint32_t *z) {
    FILE *f = fopen(path, "rb");
    uint8_t head[80];
    bool found = false;

    if (f == NULL || fseek(f, 32, SEEK_SET) != 0) {
        if (f != NULL) {
            fclose(f);
        }
        return false;
    }
    while (!found && fread(head, 1, sizeof head, f) == sizeof head && memcmp(head, "CASE", 4) == 0) {
        uint32_t runs = be32(head + 76), cw = (be32(head + 48) + be32(head + 56) - 1u) / be32(head + 56);

        if (strncmp((const char *)head + 8, name, 32) == 0) {
            uint32_t at = y * cw + x, seen = 0, r;
            uint8_t px[12];

            for (r = 0; r < runs && fread(px, 1, 12, f) == 12; r++) {
                uint32_t count = be32(px);

                if (at < seen + count) {
                    *rgba = be32(px + 4);
                    *z = be32(px + 8);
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

// the red of a level-texture sample: the level of detail in sixteenths (36 L + 2.25 f)
static int lod16(const char *path, const char *name, unsigned band) {
    uint32_t rgba = 0, z = 0;

    if (!sample(path, name, 16, 4u * band + 1u, &rgba, &z)) {
        return -1;
    }
    return (int)((rgba >> 24) * 16u + 18u) / 36;
}

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "gxtex_host.bin";
    WlGxSoftConfig cfg;
    uint32_t rgba = 0, z = 0;
    unsigned i, x, y, bad;
    int cases;

    memset(&cfg, 0, sizeof cfg);
    check(wl_gx_init() == WL_OK, "GX up");
    wl_host_gx_direct_reset();
    check(wl_gxsoft_attach(&cfg) == WL_OK, "gxsoft attached");
    wl_gxsoft_clip_model(WL_GXSOFT_CLIP_HARDWARE);
    printf("gxtex: %u cases -> %s\n", wlt_gxconf_count(), path);
    cases = wlt_gxconf_run(path, WL_GXCONF_HOST_HW, 0, wlt_gxconf_count(), on_log, NULL);
    wl_gxsoft_detach();
    wl_gx_shutdown();
    check(cases == (int)wlt_gxconf_count(), "every case ran");

    for (i = 0; i < wlt_gxconf_count(); i++) {
        char what[96];
        unsigned n = drawn(wlt_gxconf_name(i));

        snprintf(what, sizeof what, "case %s drew (or copied)", wlt_gxconf_name(i));
        check(n != 0u && n != 0xFFFFFFFFu, what);
    }
    // I8: texel (x, y) is y * 16 + x in all four channels (its alpha in the second panel)
    bad = 0;
    for (y = 0; y < 16u; y++) {
        for (x = 0; x < 16u; x++) {
            uint32_t v = y * 16u + x;

            if (!sample(path, "fmt_i8", x, y, &rgba, &z) || (rgba >> 8) != (v << 16 | v << 8 | v)) {
                bad++;
            }
            if (!sample(path, "fmt_i8", 24u + x, y, &rgba, &z) || (rgba >> 24) != v) {
                bad++;
            }
        }
    }
    check(bad == 0u, "fmt_i8: every texel its code, colour and alpha");
    // RGBA8: texel (3, 5): red 83, green 53, blue 172
    check(sample(path, "fmt_rgba8", 3, 5, &rgba, &z) && (rgba >> 8) == (83u << 16 | 53u << 8 | 172u),
          "fmt_rgba8: texel (3, 5)");
    // the RGBA8 copy's first tile: alpha 0xFF (RGB8 EFB) before the red of the pattern's first texel
    check(sample(path, "copy_rgba8", 0, 0, &rgba, &z) && (rgba >> 24) == 0xFFu, "copy_rgba8: alpha 255 from RGB8");
    // the level of detail down the isotropic sweep: band i at -0.5 + (i + 0.5) / 16, never falling
    {
        int last = -1, l;

        bad = 0;
        for (i = 0; i < 48u; i++) {
            l = lod16(path, "lod_iso", i);
            if (l < last) {
                bad++;
            }
            last = l;
        }
        check(bad == 0u, "lod_iso: the level of detail grows down the sweep");
        check(lod16(path, "lod_iso", 40) == 32 || lod16(path, "lod_iso", 40) == 33,
              "lod_iso: band 40 at about 2.03 (sixteenths 32..33)");
    }
    // the indirect region's first quad (offset 0, 0): the regular texel (0, 0) at its top left
    check(sample(path, "ind_offset", 0, 0, &rgba, &z) && (rgba >> 8) == 0x000000u,
          "ind_offset: no offset at the first indirect texel");
    printf("gxtex: %u checks, %u failed\n", g_checks, g_failures);
    return g_failures == 0u ? 0 : 1;
}
