// SPDX-License-Identifier: MIT
// A stream of the console's pictures (the play steps `stream on [<name>]` / `stream off`, play.h): every frame
// presented while it is on, at half size, into ONE file, shots/<name>.wlss in the title folder, so that a fault
// one frame long is caught (single shots, 900 KB BMPs at 180 ms each on the SD card, caught one frame in 2 to 5).
//
// On the Wii each wl_gx_end_frame copies the finished EFB into a slot box-filtered to half its width and height
// (wl_gx_stream_set: GX man GXSetTexCopyDst, mipmap: "a box filter ... will scale the source image by 1/2 in both
// width and height"; GXSetTexCopySrc's rectangle the whole picture, GXSetTexCopyDst's the half: the SDK's
// tg-shadow.c copies 128 into 64 so) as GX's RGB565 tiles: 320x240, 150 KB. Once the GPU has passed the frame
// (wl_gx_frame_retired) its slot goes to the log's writer thread (wl_platform_log_job_try), which appends it to the
// file. The slots are the shot reserve's 1.2 MB (play.c: 8 of them, nothing more from the heap): a frame that
// finds every slot still on its way to the card is dropped and counted, never waited for, and so is a hand-off the
// writer's full queue refuses (that one tried again the next frame). The host takes the same frames from wl/gxsoft
// (wl_shot_stream_feed_rgba: its RGBA8 picture averaged 2x2 into the same tiles).
//
// The file (all little-endian but the pixels):
//   a header of WL_SS_FILE_HEAD bytes: "WLSS", u32 version (1), u32 its size, u32 a frame header's size, u32 the
//     pixels' format (WL_SS_FORMAT_RGB565: GX's RGB565 tiles of 4x4 pixels, 32 bytes each, row by row of tiles,
//     each pixel a big-endian u16), u32 the slots, u64 the time it began (wl_platform_time_us), 32 bytes the name
//   then each frame: WL_SS_FRAME_HEAD bytes, "WLSF", u16 width, u16 height, u32 the pixels' bytes, u32 its number
//     among the frames presented since `stream on` (from 0: a gap is a frame dropped), u32 the play harness's
//     frame, u32 the GX frame (wl_gx_frame_index), u32 the guest GPU's flip, u32 the frames dropped before it, u64
//     its time since the stream began (us), u32 the format; then its pixels
//   and at the end "WLSE" with u32s: frames presented, taken, dropped, written, failed (a file cut short has none).
// xbox/tools/shotstream.py makes PNGs (and contact sheets) of it.
// The flight video (flightvideo.h) writes the same file of the frames its ring held, whole: the format
// WL_SS_FORMAT_YUYV (the XFB's 4:2:2, xfb.h: Y0 Cb Y1 Cr for each two pixels, row by row, `width` by the XFB's
// lines) and in each frame header four more u32s, at 44: the retrace it was presented at, the one it reached the
// screen at (0: never shown, a frame dropped), the retraces it stayed, its number among the frames presented (a
// stream's are 0).
#pragma once

#include <stdint.h>

#include "wl/base/base.h"
#include "wl/platform/log_writer.h"
#include "wl/platform/platform.h"

#define WL_SS_SLOTS_MAX 16u
#define WL_SS_FILE_HEAD 64u
#define WL_SS_FRAME_HEAD 64u
#define WL_SS_FORMAT_RGB565 1u
#define WL_SS_FORMAT_YUYV 2u
#define WL_SS_VERSION 1u

typedef struct WlShotStreamStats {
    uint32_t presented;  // frames offered while on
    uint32_t taken;      // given a slot
    uint32_t dropped;    // no slot free: the writer behind
    uint32_t refused;    // hand-offs the writer's full queue refused (tried again)
    uint32_t written;    // frames the writer appended
    uint32_t failed;     // frames it could not (the file not made, a write failed)
    uint32_t most_busy;  // slots in use at once, at most
    uint32_t abandoned;  // slots the GPU had not passed at the close (left to it)
    uint64_t bytes;      // the file's bytes written
    uint32_t write_ms;   // the writer's time in the frames' writes
    uint32_t write_ms_max;
} WlShotStreamStats;

typedef struct WlShotStreamOps {
    void *user;
    // the GPU has written GX frame `gx_frame`'s copy
    bool (*retired)(void *user, uint32_t gx_frame);
    // a job to the writer, never run on the caller while the writer runs; false: refused (wl_platform_log_job_try)
    bool (*queue)(void *user, WlLogJobFn fn, void *arg);
    // the processor's lines of what the GPU wrote dropped before they are read (NULL: none)
    void (*invalidate)(void *user, void *p, uint32_t bytes);
    // (the writer's) the file closed, its numbers final; the slots are the caller's again unless stats->abandoned
    void (*closed)(void *user, const WlShotStreamStats *stats, const char *path);
} WlShotStreamOps;

typedef struct WlShotStreamJob {
    struct WlShotStream *s;
    uint32_t slot;
} WlShotStreamJob;

typedef struct WlShotStream {
    WlShotStreamOps ops;
    uint8_t *mem;
    uint32_t slot_bytes, slots;
    uint32_t state[WL_SS_SLOTS_MAX]; // (atomic) WL_SS_FREE ... below
    uint32_t seq[WL_SS_SLOTS_MAX], gx[WL_SS_SLOTS_MAX], bytes[WL_SS_SLOTS_MAX];
    uint8_t head[WL_SS_SLOTS_MAX][WL_SS_FRAME_HEAD];
    WlShotStreamJob job[WL_SS_SLOTS_MAX];
    uint32_t collecting; // (atomic) one caller collects at a time
    bool on;             // (atomic) frames taken
    bool closing;        // the close handed to the writer
    uint64_t t0;
    char name[32]; // (31 characters at most, the file header's)
    char path[WL_FS_PATH_MAX];
    WlPlatformFile *file; // (the writer's)
    WlShotStreamStats st; // presented..most_busy the takers'; written, failed, bytes, write_ms the writer's
} WlShotStream;

enum { WL_SS_FREE, WL_SS_COPYING, WL_SS_READY, WL_SS_QUEUED };

// The stream begun into `path` (its folder made by the writer), its slots `mem` (32-byte aligned) cut into frames of
// `width` x `height` at most: WL_ERR_ARG (bad arguments), WL_ERR_NOMEM (not one slot), WL_ERR_AGAIN (the writer
// refused the file's opening: nothing begun).
WlResult wl_shot_stream_start(WlShotStream *s, const WlShotStreamOps *ops, uint8_t *mem, uint32_t mem_bytes,
                              uint32_t width, uint32_t height, const char *path, const char *name, uint64_t now_us);
// A frame presented (GX frame `gx_frame`): the frames done handed on first, then a slot for its picture of `w` x `h`
// (`bytes` of RGB565 tiles), or NULL (counted dropped; nothing while off).
void *wl_shot_stream_take(WlShotStream *s, uint32_t gx_frame, uint32_t frame, uint32_t flip, uint64_t now_us,
                          uint32_t w, uint32_t h, uint32_t bytes);
// Frames whose GPU is done handed to the writer, in their order: the slots still on their way (copying or refused).
uint32_t wl_shot_stream_collect(WlShotStream *s);
// No frame taken from now on (the frames taken still written).
void wl_shot_stream_stop(WlShotStream *s);
// The close handed to the writer after the frames handed before it (`abandon`: the slots still copying left to the
// GPU, counted). False: refused by its full queue, or frames still on their way and not abandoned (call again).
bool wl_shot_stream_close(WlShotStream *s, bool abandon);
// The slots in use (not free)
uint32_t wl_shot_stream_busy(const WlShotStream *s);

// The file's header and a frame's (the stream's and the flight video's)
typedef struct WlShotStreamFrameHead {
    uint32_t width, height, bytes, seq, frame, gx_frame, flip, dropped;
    uint64_t t_us; // since the file began
    uint32_t format;
    uint32_t queued, shown, retraces, present; // (the flight video's; 0 in a stream)
} WlShotStreamFrameHead;
void wl_shot_stream_file_head(uint8_t out[WL_SS_FILE_HEAD], uint32_t format, uint32_t slots, uint64_t t0_us,
                              const char *name);
void wl_shot_stream_frame_head(uint8_t out[WL_SS_FRAME_HEAD], const WlShotStreamFrameHead *h);
// the end record ("WLSE")
void wl_shot_stream_end_head(uint8_t out[WL_SS_FRAME_HEAD], uint32_t presented, uint32_t taken, uint32_t dropped,
                             uint32_t written, uint32_t failed);

// GX's RGB565 tiles of a `w` x `h` picture (w, h multiples of 4) of RGBA8 rows `sw` x `sh`, each pixel the average of
// its 2x2 (the host's: GX's box filter, its rounding aside); out holds wl_gx_tex_bytes(RGB565, w, h)
void wl_shot_stream_box_rgb565(uint8_t *out, uint32_t w, uint32_t h, const uint8_t *rgba, uint32_t sw, uint32_t sh);
// The host's frame: taken, the picture filled, handed on
void wl_shot_stream_feed_rgba(WlShotStream *s, const uint8_t *rgba, uint32_t sw, uint32_t sh, uint32_t gx_frame,
                              uint32_t frame, uint32_t flip, uint64_t now_us);
