// SPDX-License-Identifier: MIT
// STUB of ps2/host/video/wl_ps2_video.h, with the same signatures. ps2/host/wii/CMakeLists.txt uses
// it only while ps2/host/video/ has no header of its own; delete ps2/host/wii/stub/ once ps2/host/disc
// and ps2/host/video have landed.
#ifndef WL_PS2_VIDEO_H
#define WL_PS2_VIDEO_H

#include <stdint.h>

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

WlResult wl_ps2_video_init(void);
// One frame as the runtime holds it (RGBA words, `stride` words a row).
void wl_ps2_video_present(const uint32_t *rgba, int w, int h, int stride);

#ifdef __cplusplus
}
#endif

#endif
