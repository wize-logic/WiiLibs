// SPDX-License-Identifier: MIT
// The GX sweeps (gxsweep.h) on the host's software GX in its console clip model: the prediction of what
// wl_gxconf_gxsweep.dol reads back (gxsweep_hw.bin) and the design file every draw's numbers are in
// (gxsweep_design.txt), for xbox/tools/gxsweep_fit.py. `test_xbox_gxsweep [hw.bin [design.txt]]`. The checks:
// each case ran and drew and the design holds each case's draws; the formulas read back from gxsoft's (its
// sample point, its depth, its clipping) are the fitting tool's self-test (ctest xbox_gxsweep_fit).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/host/gx_host.h"
#include "wl/platform/platform.h"
#include "xbox/tests/gpu/gxconf.h"
#include "xbox/tests/gpu/gxsweep.h"

static unsigned g_checks, g_failures;

static void check(bool ok, const char *what) {
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("  FAIL %s\n", what);
    }
}

static unsigned g_covered[32];

static void on_log(void *user, const char *line) {
    unsigned i, n;

    (void)user;
    printf("  %s\n", line);
    if (sscanf(line, "GXCONF %u %*s %u of", &i, &n) == 2 && i < 32u) {
        g_covered[i] = n;
    }
}

int main(int argc, char **argv) {
    const char *hw_path = argc > 1 ? argv[1] : "gxsweep_hw.bin";
    const char *design_path = argc > 2 ? argv[2] : "gxsweep_design.txt";
    WlGxSoftConfig cfg;
    FILE *design;
    unsigned i, draws = 0, cases = 0;
    char line[512];
    int ran;

    printf("gxsweep: %u cases, gxsoft's console clip model -> %s, design %s\n", wlt_gxconf_count(), hw_path,
           design_path);
    design = fopen(design_path, "w");
    check(design != NULL, "the design file opens");
    memset(&cfg, 0, sizeof cfg);
    check(wl_gx_init() == WL_OK, "GX starts");
    wl_host_gx_direct_reset();
    check(wl_gxsoft_attach(&cfg) == WL_OK, "gxsoft attaches");
    wl_gxsoft_clip_model(WL_GXSOFT_CLIP_HARDWARE);
    wlt_gxsweep_design(design);
    ran = wlt_gxconf_run(hw_path, WL_GXCONF_HOST_HW, 0, wlt_gxconf_count(), on_log, NULL);
    wlt_gxsweep_design(NULL);
    if (design != NULL) {
        fclose(design);
    }
    check(ran == (int)wlt_gxconf_count(), "every case ran");
    for (i = 0; i < wlt_gxconf_count() && i < 32u; i++) {
        char what[96];

        snprintf(what, sizeof what, "case %s drew", wlt_gxconf_name(i));
        check(g_covered[i] != 0u, what);
    }
    wl_gxsoft_detach();
    wl_gx_shutdown();

    // the design: each case's header and its draws (96 + 96 + 192 + 288 + 408 + 176 + 176 + 336 + 40 + 40 + 40 +
    // 39 + 384 + 48)
    design = fopen(design_path, "r");
    check(design != NULL, "the design file reads back");
    while (design != NULL && fgets(line, sizeof line, design) != NULL) {
        cases += line[0] == 'C' && line[1] == ' ';
        draws += line[0] == 'D' && line[1] == ' ';
    }
    if (design != NULL) {
        fclose(design);
    }
    check(cases == wlt_gxconf_count(), "the design names every case");
    check(draws == 96u + 96u + 192u + 288u + 408u + 176u + 176u + 336u + 40u + 40u + 40u + 39u + 384u + 48u,
          "the design holds every draw");
    printf("gxsweep: %u checks, %u failed (%u draws in the design)\n", g_checks, g_failures, draws);
    return g_failures == 0u ? 0 : 1;
}
