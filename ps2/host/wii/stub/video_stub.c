// SPDX-License-Identifier: MIT
// STUB of ps2/host/video's output: the video started, frames counted and their
// size logged when it changes, nothing drawn. Built only while ps2/host/video/ has no header of its
// own.
#include "ps2/host/video/wl_ps2_video.h"
#include "wl/platform/platform.h"

static int g_w, g_h;
static uint32_t g_frames;

WlResult wl_ps2_video_init(void) {
    WL_LOG_W("ps2video", "STUB: frames are counted, not shown (ps2/host/video has not landed)");
    return wl_platform_video_init();
}

void wl_ps2_video_present(const uint32_t *rgba, int w, int h, int stride) {
    (void)rgba;
    (void)stride;
    g_frames++;
    if (w != g_w || h != g_h) {
        WL_LOG_I("ps2video", "frame %u: %dx%d", (unsigned)g_frames, w, h);
        g_w = w;
        g_h = h;
    }
}
