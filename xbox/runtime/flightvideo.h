// SPDX-License-Identifier: MIT
// The flight video: the last frames the console showed, whole, kept in memory and written to the card when a check
// fires or the button is tapped, so that a fault one frame long is seen at full size at the moment it happened (the
// stream, shotstream.h, is half size and runs only when a script asks; a set's pictures are of the frame after).
//
// The ring is the video's (platform.h's wl_platform_video_set_ring): WL_XB_FLIGHTVIDEO_FRAMES XFBs more than the
// display's two, had with them at the video's start, each traded for the XFB handed back to be drawn, so the frame
// that XFB holds stays as the TV showed it (after the display copy's filter, Y scale and gamma: the XFB's 4:2:2,
// 640 x 480, 600 KB) at no copy and no GPU time. Cost: the memory alone (2.4 MB for 4, out of what the guest's
// frames take: see the switches), a few stores a frame (the trade) and one load a frame here.
//
// A dump: asked for (wl_xb_flightvideo_trigger) by
//   - every press of the button (shotkey.h), named after its set: <set>_fv (press_NN_fv);
//   - any checker's fault (fault_note.h: the geometry's, the draw watch's (xbox/gpu/nv2a_drawwatch.h), the
//     textures', GX's rules, the coherency checks and the buffer guard) and any invalid floating-point operation the
//     catcher caught (fpcatch.h), seen as their totals grow at the harness's frame: named <run>_fv_NN, at most one in
//     WL_XB_FLIGHTVIDEO_GAP_US and WL_XB_FLIGHTVIDEO_FAULTS in a run;
// held WL_XB_FLIGHTVIDEO_AFTER frames presented later (so the frame of the fault and the one after are in it: an
// XFB comes into the ring two frames after its present), written by the log's writer as one file in the stream's
// format (shotstream.h, WL_SS_FORMAT_YUYV): shots/<name>.wlss in the title folder (the host: the play output
// folder), and let go once written. One dump at a time: a trigger meanwhile is counted and logged, never waited for.
// Log lines: "flightvideo <name>: asked (<why>) at GX frame G, presented P", "flightvideo <name>: held N frames,
// GX frames A..B (presented ..., shown S, never shown D)", "flightvideo <name>: N frames written to <path> (K KB in
// M ms)". xbox/tools/shotstream.py reads it (PNGs at 640 x 480, contact sheets).
//
// Switches: asked for since 2026-10-30: "flightvideo" in the title folder (empty: WL_XB_FLIGHTVIDEO_FRAMES;
// holding a number: that many, 1..16); without it none (no memory). On by default before then, and its ring's 2.4
// MB of guest frames (8805 of them 8189) made the testing run read file pages back 230 times as often (2.6 frames a
// second, the run before's 6.6), every run 5 to 230 times. "noflightvideo": none whatever else asks; the host's
// WL_XB_FLIGHTVIDEO=N (off by default: the host has no XFB, its frames are the software GX's display copies,
// wl_host_video_ring_feed, only while it draws).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WL_XB_FLIGHTVIDEO_FRAMES 4u        // the ring's frames by default
#define WL_XB_FLIGHTVIDEO_AFTER 3u         // frames presented after a trigger before the ring is held
#define WL_XB_FLIGHTVIDEO_GAP_US 10000000u // a fault's dumps at least this far apart
#define WL_XB_FLIGHTVIDEO_FAULTS 20u       // a fault's dumps in a run at most (the presses' are not limited)

// Before the video's start (boot.c): the ring's frames asked of the video (`off`: none; else `frames`, 0 the
// default), its files' folder (the Wii: <title_dir>/shots; the host: `title_dir` until wl_xb_flightvideo_dir).
// Returns the frames asked for.
uint32_t wl_xb_flightvideo_config(const char *title_dir, bool off, uint32_t frames);
// The host's play output folder, where its files go
void wl_xb_flightvideo_dir(const char *dir);
// A dump asked for: named `name` (NULL: <run>_fv_NN), `why` for the log. False: not taken (off, no ring, a dump
// under way, or a fault's beyond its limits: `fault`).
bool wl_xb_flightvideo_trigger(const char *name, const char *why, bool fault);
// The harness's frame (shotkey.c; the lock held): the checkers' totals looked at, a dump due held and handed to the
// writer, a written one let go.
void wl_xb_flightvideo_frame(void);

typedef struct WlXbFlightVideoStats {
    uint32_t ring;      // the ring's XFBs
    uint32_t asked;     // triggers taken
    uint32_t refused;   // triggers not taken (a dump under way, the limits)
    uint32_t dumps;     // files written
    uint32_t frames;    // frames written in all
    uint32_t failed;    // dumps whose file could not be written
    uint32_t write_ms;  // the writer's time in them
    uint32_t write_ms_max;
} WlXbFlightVideoStats;
void wl_xb_flightvideo_stats(WlXbFlightVideoStats *out);
// whether a dump is under way (asked, held or being written)
bool wl_xb_flightvideo_busy(void);

// (tests) the run's state forgotten
void wl_xb_flightvideo_reset(void);

#ifdef __cplusplus
}
#endif
