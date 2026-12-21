// SPDX-License-Identifier: MIT
// xbox/d3d8's conformance scenes (d3d8conf.h) on the host: every scene made for every XDK version the
// replacement knows, through the whole path, drawn by wl/gxsoft. Every version's picture must be the same
// byte for byte as the first's, and each scene's pixel probes must hold.
//
// With --out DIR the pictures are written as the console's are (d3d8conf.h's .bin and .bmp): host_<scene>.*
// (one per scene: every version's is the same) and host_index.txt (build, scene, hash), the reference
// xbox/d3d8/tools/d3d8conf_compare.py reads the console's files against. --only SCENE runs one scene.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/platform.h"
#include "xbox/d3d8/tests/conformance/d3d8conf.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mmio.h"
#include "xbox/runtime/thunk.h"

static int g_up;
static const char *g_out, *g_only;
static uint8_t g_first[16][WL_D3C_W * WL_D3C_H * 4];
static uint8_t g_pic[WL_D3C_W * WL_D3C_H * 4];
static uint8_t g_file[WL_D3C_BMP_BYTES];

// (no guest code: a callback the replacement would run is not found)
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) {
    (void)xbox_va;
    return NULL;
}

static void up(void) {
    if (g_up) {
        return;
    }
    WlXbMemConfig cfg;
    wl_xb_mem_config_default(&cfg);
    if (wl_xb_mem_init(&cfg) == WL_OK && wl_xb_fault_install() == WL_OK) {
        g_up = 1;
    }
}

static int write_file(const char *name, const uint8_t *data, uint32_t bytes) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", g_out, name);
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return -1;
    }
    int ok = fwrite(data, 1, bytes, f) == bytes;
    return fclose(f) == 0 && ok ? 0 : -1;
}

TEST every_version_draws_every_scene_the_same(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    WlGxSoftConfig soft;
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    FILE *index = NULL;
    if (g_out != NULL) {
        char path[1024];
        snprintf(path, sizeof path, "%s/host_index.txt", g_out);
        index = fopen(path, "w");
        ASSERTm("cannot write the index", index != NULL);
    }
    unsigned failures = 0;
    ASSERT(wl_d3c_scene_count <= 16u);
    for (unsigned v = 0; v < wl_d3d8_xdk_count; v++) {
        const WlD3d8Xdk *x = wl_d3d8_xdks[v];
        if (wl_d3c_begin(x) != WL_OK) {
            fprintf(stderr, "D3D8CONF %u begin FAIL: %s\n", x->build, wl_d3c_error());
            failures++;
            wl_d3c_end();
            continue;
        }
        for (unsigned i = 0; i < wl_d3c_scene_count; i++) {
            const char *name = wl_d3c_scenes[i].name;
            if (g_only != NULL && strcmp(g_only, name) != 0) {
                continue;
            }
            char why[512] = "";
            int bad = wl_d3c_run(i, g_pic) != 0;
            if (bad) {
                snprintf(why, sizeof why, "%s", wl_d3c_error());
            } else if (v == 0) {
                memcpy(g_first[i], g_pic, sizeof g_pic);
            }
            if (!bad && wl_d3c_probe(i, g_pic, why, sizeof why) != 0) {
                bad = 1;
            } else if (!bad && v != 0 && memcmp(g_first[i], g_pic, sizeof g_pic) != 0) {
                size_t k = 0;
                while (g_first[i][k] == g_pic[k]) {
                    k++;
                }
                snprintf(why, sizeof why, "differs from XDK %u's picture first at (%u, %u)", wl_d3d8_xdks[0]->build,
                         (unsigned)(k / 4u % WL_D3C_W), (unsigned)(k / 4u / WL_D3C_W));
                bad = 1;
            }
            uint32_t h = wl_d3c_hash(g_pic);
            fprintf(stderr, "D3D8CONF %u %s %s %08x%s%s\n", x->build, name, bad ? "FAIL" : "ok", (unsigned)h,
                    bad ? ": " : "", why);
            failures += (unsigned)bad;
            if (index != NULL) {
                fprintf(index, "%u %s %08x %s\n", x->build, name, (unsigned)h, bad ? "FAIL" : "ok");
            }
            if (g_out != NULL && v == 0) {
                char file[128];
                snprintf(file, sizeof file, "host_%s.bin", name);
                ASSERT_EQ(0, write_file(file, g_file, wl_d3c_bin(g_pic, g_file, sizeof g_file)));
                snprintf(file, sizeof file, "host_%s.bmp", name);
                ASSERT_EQ(0, write_file(file, g_file, wl_d3c_bmp(g_pic, g_file, sizeof g_file)));
            }
        }
        wl_d3c_end();
    }
    if (index != NULL) {
        fclose(index);
    }
    wl_gxsoft_detach();
    wl_gx_shutdown();
    fprintf(stderr, "D3D8CONF DONE %u versions x %u scenes, %u failed\n", wl_d3d8_xdk_count, wl_d3c_scene_count,
            failures);
    ASSERT_EQ(0u, failures);
    PASS();
}

SUITE(d3d8_conformance) {
    RUN_TEST(every_version_draws_every_scene_the_same);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    for (int i = 1; i + 1 < argc;) {
        if (strcmp(argv[i], "--out") == 0 || strcmp(argv[i], "--only") == 0) {
            *(argv[i][2] == 'o' && argv[i][3] == 'u' ? &g_out : &g_only) = argv[i + 1];
            memmove(&argv[i], &argv[i + 2], (size_t)(argc - i - 2) * sizeof argv[0]);
            argc -= 2;
        } else {
            i++;
        }
    }
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(d3d8_conformance);
    GREATEST_MAIN_END();
}
