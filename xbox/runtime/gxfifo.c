// SPDX-License-Identifier: MIT
// The GX recording's switch and play step (gxfifo.h).
#include "xbox/runtime/gxfifo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/fs.h"
#include "wl/platform/gx_record.h"
#include "wl/platform/gx_statefull.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/lean.h"
#include "xbox/runtime/play.h"

#define TAG "gxfifo"

static char g_dir[WL_FS_PATH_MAX];
static uint32_t g_asked;

static WlResult action_gxfifo(void *user, const char *arg) {
    char asked[64], name[96], path[WL_FS_PATH_MAX + 112], dir[WL_FS_PATH_MAX + 8], info[128];
    size_t len = 0;
    WlResult r;

    (void)user;
    while (arg != NULL && arg[len] != '\0' && arg[len] != ' ' && len + 1u < sizeof asked) {
        asked[len] = arg[len];
        len++;
    }
    asked[len] = '\0';
    if (asked[0] == '\0') {
        snprintf(asked, sizeof asked, "gxfifo_%02u", (unsigned)g_asked);
    }
    wl_xb_play_out_name(name, sizeof name, asked); // (the run's name before it, play.h: two apps' files differ)
    g_asked++;
    if (!wl_gx_record_armed()) {
        wl_xb_play_log("gxfifo %s: not recorded (%s)", name,
#if defined(__wii__)
                       "the title folder needs the file gxfifo, read at the boot"
#else
                       "the host has no FIFO: its frames are wl/gxsoft's"
#endif
        );
        return WL_OK;
    }
    snprintf(dir, sizeof dir, "%s/shots", g_dir);
    (void)wl_platform_fs_mkdir(dir);
    snprintf(path, sizeof path, "%s/%s.gxf", dir, name);
    snprintf(info, sizeof info, "name %s\n", name);
    r = wl_gx_record_request(path, info);
    wl_xb_play_log("gxfifo %s: %s (%s)", name, r == WL_OK ? "the next frame recorded" : "not recorded",
                   r == WL_OK ? path : r == WL_ERR_AGAIN ? "a recording is under way" : wl_result_name(r));
    return WL_OK;
}

// `until gxfifo`: no recording under way
static bool until_gxfifo(void *user, const char *arg, bool first, int64_t *scratch) {
    (void)user;
    (void)arg;
    (void)first;
    (void)scratch;
    return !wl_gx_record_busy();
}

void wl_xb_gxfifo_options(const char *title_dir) {
    char flag[WL_FS_PATH_MAX + 16]; // (the folder and "/gxfifoheap")

    snprintf(g_dir, sizeof g_dir, "%s", title_dir != NULL ? title_dir : "");
    (void)wl_xb_play_register_action("gxfifo", action_gxfifo, NULL);
    (void)wl_xb_play_register_predicate("gxfifo", until_gxfifo, NULL);
    // ("gxstatefull", a diagnostic put ON, off by default: every state register sent again at each frame's start from
    // the recording's shadow, armed here before GX starts; gx_statefull.h. WL_XB_GXSTATEFULL on the host)
    snprintf(flag, sizeof flag, "%s/gxstatefull", g_dir);
    {
        bool statefull = wl_platform_fs_exists(flag);

#if !defined(__wii__)
        statefull = statefull || getenv("WL_XB_GXSTATEFULL") != NULL;
#endif
        if (statefull) {
            wl_gx_statefull_set(true);
#if defined(__wii__)
            WL_LOG_W(TAG, "gxstatefull on (a diagnostic): at each frame's start every BP, CP and XF state register sent "
                          "again from the GX recording's shadow (armed: every FIFO command from GX_Init on decoded), "
                          "none skipped, the never-written at GX.pdf's defaults where it gives one (the list at the "
                          "first frame)");
#else
            WL_LOG_W(TAG, "gxstatefull on: the host has no FIFO (its frames are wl/gxsoft's): nothing sent; the console "
                          "sends every BP, CP and XF state register again at each frame's start");
#endif
        }
    }
    snprintf(flag, sizeof flag, "%s/gxfifo", g_dir);
    if (!wl_platform_fs_exists(flag)) {
        return;
    }
    if (WL_XB_LEAN) {
        WL_LOG_W(TAG, "gxfifo: refused by the lean build");
        return;
    }
#if defined(__wii__)
    wl_gx_record_arm();
    // ("gxfifoshared": the picture through the shot's request as before, shared with the sets' shots, which widen
    // it in place: gx_record.h)
    snprintf(flag, sizeof flag, "%s/gxfifoshared", g_dir);
    if (wl_platform_fs_exists(flag)) {
        wl_gx_record_picture_shared(true);
        WL_LOG_I(TAG, "gxfifoshared: the recording's picture through the shot's request, as before");
    }
    // the picture's bands the shots' reserve's, lent (play.h; the heap's found them for 2 of 42
    // recordings); "gxfifoheap": the heap's, as before
    snprintf(flag, sizeof flag, "%s/gxfifoheap", g_dir);
    bool heap = wl_platform_fs_exists(flag);
    wl_gx_record_lender(heap ? NULL : wl_xb_play_shot_lend, NULL);
    WL_LOG_I(TAG, "gxfifo: the GX recording armed (its shadow decodes every FIFO command from GX_Init on; "
                  "`do gxfifo <name>` records a frame; its picture's bands %s)",
             heap ? "the heap's (gxfifoheap)" : "lent by the shots' reserve (gxfifoheap: the heap's)");
#else
    WL_LOG_I(TAG, "gxfifo: the host has no FIFO (its frames are wl/gxsoft's): not armed");
#endif
}
