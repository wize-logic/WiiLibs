// SPDX-License-Identifier: MIT
// The frame-rate report: the title's frames (the NV2A's FLIP_INCREMENT_WRITEs, the pictures it finished;
// wl_xb_gpu_frames) and its flips (PCRTC_START writes; wl_xb_gpu_flips) counted over each window of
// WL_XB_FPS_WINDOW_US, one log line a window (tag "fps"). The rate is the frames': Halo writes PCRTC_START twice a
// frame (one run: 484 flips, 244 frames), so the flips' rate, the line's before 2026-10-31, is twice the pictures a
// second; it stays beside it so old logs still compare:
//   [fps] 7.1 frames a second, 14.2 flips (71 frames, 142 flips in 10.0 s); part 3 median 7.0 (6 windows); run
//   median 6.4 (31 windows)
// (the old form: "[fps] 14.2 (142 flips in 10.0 s); part 3 median 14.0 ..."). A play script's `log` step (play.h)
// ends the window under way and begins a part (a window shorter than WL_XB_FPS_MIN_US is logged but not counted),
// with the lines
//   [fps] part 3 "part 2 done" ended: median 4.9, least 3.5, most 5.5 frames a second (9 windows, 90 s); flips
//   median 9.8, least 7.1, most 11.0
//   [fps] part 4 "part 3: the a10 fight for 90 s" begins at 212.4 s
// and the run's end (the process's exit: a script's `quit`, the button held, the title's own) the line
//   [fps] run ended (<why>): median 6.4, least 1.5, most 10.0 frames a second (31 windows, 310 s); flips median
//   12.9, least 3.0, most 20.1
// The medians are of the counted windows' rates. In every build at the info level; the lean build
// (lean.h) logs only warnings and up after the boot, so its lines are warnings there.
// Nothing runs per frame: the service thread polls once a second (irq.c), a step's mark takes a mutex.
#pragma once

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WL_XB_FPS_WINDOW_US 10000000u // a window
#define WL_XB_FPS_MIN_US 5000000u     // a window cut shorter by a part's start is not counted
#define WL_XB_FPS_WINDOWS 2048u       // the run's windows kept for its median (5.7 hours); later ones not

// Begins the first window (the boot, before the title's entry point; until then the calls below do nothing).
void wl_xb_fps_start(uint32_t frames, uint32_t flips, uint64_t now_us);
// The service thread's poll: a line when the window under way has lasted WL_XB_FPS_WINDOW_US. `frames` and
// `flips` are the title's so far (wl_xb_gpu_frames, wl_xb_gpu_flips), `now_us` the host clock
// (wl_platform_time_us).
void wl_xb_fps_poll(uint32_t frames, uint32_t flips, uint64_t now_us);
// A part begins (a script's `log` step: its text as the part's label, cut to 63 bytes).
void wl_xb_fps_mark(const char *label, uint32_t frames, uint32_t flips, uint64_t now_us);
// The run's last line (once; later calls do nothing).
void wl_xb_fps_end(const char *why, uint32_t frames, uint32_t flips, uint64_t now_us);
// The median of `n` rates in tenths of a frame a second (the lower middle one of an even count; 0 for none);
// `scratch` holds n.
uint32_t wl_xb_fps_median(const uint16_t *tenths, uint32_t n, uint16_t *scratch);

#ifdef __cplusplus
}
#endif
