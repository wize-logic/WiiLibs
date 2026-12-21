// SPDX-License-Identifier: MIT
// xbox/d3d8's conformance scenes (d3d8conf.h) on the console, as wl_d3d8_conformance.dol: a Homebrew Channel app
// that makes every scene for every XDK version through the replacement on the runtime's guest memory (the
// Broadway's MMU: Dolphin needs --mmu) and the real GX, then returns to the channel by itself.
//   - each picture read back from the frame the device presented (wl_d3d8_keep_frames) into
//     sd:/d3d8conf/<build>_<scene>.bin (d3d8conf.h's format); its BMP too for the first version's and for any
//     version whose picture differs from the first's (the argument bmp=all: every one);
//   - a log line each, `D3D8CONF <build> <scene> ok|FAIL <hash>[: why]` (why: a call gone wrong, a probe, or a
//     picture unlike the first version's), `D3D8CONF DONE ...` at the end; sd:/d3d8conf/console_index.txt the
//     same as d3d8conf_compare.py reads it; the log in sd:/d3d8conf/logs/;
//   - each scene held on the screen about a second (drawn again; hold=<ms> another time, hold=0 none), so that a
//     Dolphin run with --dump-frames shows it.
// only=<scene> runs one scene. xbox/d3d8/tools/d3d8conf_compare.py reads the folder against the host's pictures
// (test_d3d8_conformance --out).
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/fs.h"
#include "wl/platform/mem.h"
#include "wl/platform/platform.h"
#include "xbox/d3d8/tests/conformance/d3d8conf.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mmio.h"
#include "xbox/runtime/thunk.h"

#define TAG "d3d8conf"
#define DIR "sd:/d3d8conf"

static uint8_t g_pic[WL_D3C_W * WL_D3C_H * 4];
static uint8_t g_file[WL_D3C_BMP_BYTES];
static uint32_t g_first_hash[16];

// (no guest code: a callback the replacement would run is not found)
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) {
    (void)xbox_va;
    return NULL;
}

static void finish(uint32_t colour) {
    uint64_t until = wl_platform_time_ms() + 3000u;

    wl_platform_log_flush();
    while (wl_platform_time_ms() < until && wl_platform_system_events() == 0u) {
        if (wl_gx_ready()) {
            wl_gx_begin_frame(colour);
            wl_gx_end_frame();
        }
    }
    wl_platform_log_flush();
    wl_platform_exit(WL_EXIT_LOADER);
}

static bool write_file(const char *path, const uint8_t *data, uint32_t bytes) {
    WlPlatformFile *f;
    bool ok;

    if (bytes == 0 || wl_platform_fs_open(path, WL_FILE_WRITE_NEW, &f) != WL_OK) {
        return false;
    }
    ok = wl_platform_fs_write(f, data, bytes) == WL_OK && wl_platform_fs_flush(f) == WL_OK;
    wl_platform_fs_close(f);
    return ok;
}

// guest memory on the MMU: the page table and a pool of frames from malloc's memory (the largest of 40 MB down)
static bool guest_memory(void) {
    WlXbMemConfig cfg;
    uint32_t bytes = 40u << 20;
    void *pool = NULL;

    while (pool == NULL && bytes >= (8u << 20)) {
        pool = memalign(WL_XB_PAGE, bytes);
        if (pool == NULL) {
            bytes -= 4u << 20;
        }
    }
    if (pool == NULL) {
        WL_LOG_E(TAG, "D3D8CONF FAIL: no memory for guest frames");
        return false;
    }
    wl_xb_mem_config_default(&cfg);
    cfg.htab_bytes = 64u << 10;
    cfg.frame_pools[0].base = pool;
    cfg.frame_pools[0].bytes = bytes;
    if (wl_xb_mem_init(&cfg) != WL_OK || wl_xb_fault_install() != WL_OK) {
        WL_LOG_E(TAG, "D3D8CONF FAIL: guest memory did not start");
        return false;
    }
    WL_LOG_I(TAG, "D3D8CONF guest frames: %u MB", (unsigned)(bytes >> 20));
    return true;
}

int main(int argc, char **argv) {
    const char *only = NULL;
    unsigned hold_ms = 1000u, pictures = 0, failed = 0, files_failed = 0;
    bool bmp_all = false;
    WlMemConfig mcfg;
    WlPlatformFile *index = NULL;
    char path[WL_FS_PATH_MAX], line[160];

    wl_platform_system_init();
    (void)wl_platform_fs_mount(WL_DEVICE_SD);
    (void)wl_platform_fs_mkdir(DIR);
    wl_platform_log_init(DIR "/logs");
    wl_platform_crash_report_install();
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "hold=", 5) == 0) {
            hold_ms = (unsigned)strtoul(argv[i] + 5, NULL, 10);
        } else if (strncmp(argv[i], "only=", 5) == 0) {
            only = argv[i] + 5;
        } else if (strcmp(argv[i], "bmp=all") == 0) {
            bmp_all = true;
        }
    }
    WL_LOG_I(TAG, "D3D8CONF START %u versions x %u scenes, hold %u ms%s%s", wl_d3d8_xdk_count, wl_d3c_scene_count,
             hold_ms, only != NULL ? ", only " : "", only != NULL ? only : "");
    wl_mem_config_default(&mcfg);
    mcfg.frame_arena_size = 0;
    mcfg.scene_stack_size = 0;
    mcfg.claim[WL_MEM1] = WL_MEM_CLAIM_NEEDED;
    mcfg.claim[WL_MEM2] = WL_MEM_CLAIM_NEEDED;
    if (wl_mem_init(&mcfg) != WL_OK || wl_platform_video_init() != WL_OK || wl_gx_init() != WL_OK) {
        WL_LOG_E(TAG, "D3D8CONF FAIL: memory, video or GX did not start");
        finish(0xB02020FFu);
        return 1;
    }
    if (!guest_memory()) {
        finish(0xB02020FFu);
        return 1;
    }
    if (wl_platform_fs_open(DIR "/console_index.txt", WL_FILE_WRITE_NEW, &index) != WL_OK) {
        index = NULL;
        WL_LOG_W(TAG, "D3D8CONF cannot write %s/console_index.txt", DIR);
    }
    for (unsigned v = 0; v < wl_d3d8_xdk_count; v++) {
        const WlD3d8Xdk *x = wl_d3d8_xdks[v];
        if (wl_d3c_begin(x) != WL_OK) {
            WL_LOG_E(TAG, "D3D8CONF %u begin FAIL: %s", x->build, wl_d3c_error());
            failed++;
            wl_d3c_end();
            continue;
        }
        for (unsigned i = 0; i < wl_d3c_scene_count && i < 16u; i++) {
            const char *name = wl_d3c_scenes[i].name;
            char why[512] = "";
            if (only != NULL && strcmp(only, name) != 0) {
                continue;
            }
            int bad = wl_d3c_run(i, g_pic) != 0;
            uint32_t h = wl_d3c_hash(g_pic);
            if (bad) {
                snprintf(why, sizeof why, "%s", wl_d3c_error());
            } else if (wl_d3c_probe(i, g_pic, why, sizeof why) != 0) {
                bad = 1;
            }
            bool differs = v != 0 && h != g_first_hash[i];
            if (v == 0) {
                g_first_hash[i] = h;
            } else if (differs && !bad) {
                snprintf(why, sizeof why, "differs from XDK %u's picture (%08x)", wl_d3d8_xdks[0]->build,
                         (unsigned)g_first_hash[i]);
                bad = 1;
            }
            WL_LOG_I(TAG, "D3D8CONF %u %s %s %08x%s%s", x->build, name, bad ? "FAIL" : "ok", (unsigned)h,
                     bad ? ": " : "", why);
            pictures++;
            failed += (unsigned)bad;
            snprintf(path, sizeof path, "%s/%u_%s.bin", DIR, x->build, name);
            files_failed += !write_file(path, g_file, wl_d3c_bin(g_pic, g_file, sizeof g_file));
            if (bmp_all || v == 0 || differs) {
                snprintf(path, sizeof path, "%s/%u_%s.bmp", DIR, x->build, name);
                files_failed += !write_file(path, g_file, wl_d3c_bmp(g_pic, g_file, sizeof g_file));
            }
            if (index != NULL) {
                int n = snprintf(line, sizeof line, "%u %s %08x %s\n", x->build, name, (unsigned)h, bad ? "FAIL" : "ok");
                (void)wl_platform_fs_write(index, line, (uint32_t)n);
            }
            wl_platform_log_flush();
            // held on the screen: drawn again for hold_ms
            for (uint64_t until = wl_platform_time_ms() + hold_ms; wl_platform_time_ms() < until;) {
                (void)wl_d3c_run(i, NULL);
            }
            if ((wl_platform_system_events() & WL_SYS_POWER) != 0u) {
                WL_LOG_W(TAG, "D3D8CONF the power button: the run ends");
                v = wl_d3d8_xdk_count;
                break;
            }
        }
        wl_d3c_end();
        WlXbMemStats ms;
        wl_xb_mem_stats(&ms);
        WL_LOG_I(TAG, "D3D8CONF %u done: guest frames %u of %u in use", x->build, (unsigned)ms.frames,
                 (unsigned)ms.frames_total);
    }
    if (index != NULL) {
        (void)wl_platform_fs_flush(index);
        wl_platform_fs_close(index);
    }
    WL_LOG_I(TAG, "D3D8CONF DONE %u pictures, %u failed%s", pictures, failed,
             files_failed != 0 ? ", SOME FILES NOT WRITTEN" : "");
    finish(failed == 0 ? 0x109030FFu : 0xB02020FFu);
    return 0;
}
