// SPDX-License-Identifier: MIT
// The PS2's displayed picture on the Wii's screen. A recompiled PS2 title's runtime (ps2/recomp, its
// software GS) hands each frame the display circuits show as one 32-bit word a pixel, red in the low
// byte (the runtime's `ps2::Options::on_frame`, patch 0110); wl_ps2_video_present puts it on the screen:
// encoded into a GX texture (RGB565, the cheapest colour format, 2 bytes a texel, by 256-entry tables
// built from wl/codec's encoder, so the texels are the codec's bit for bit) and drawn as one quad over
// the 640x480 picture wl/platform presents (wl_gx_begin_frame .. wl_gx_end_frame). On the host the same
// code draws through wl/gxsoft, whose display copies can be written as PPM files
// (wl_ps2_video_set_dump), so the host and ppc-be tests run the console's path.
//
// Placement (wl_ps2_video_fit): the PS2's picture spans the TV's line whatever its width (512, 640, ...
// pixels), so it is scaled to the full 640 columns; a picture of at most 240 lines (a field, or a
// non-interlaced mode) has each line doubled; one taller than the screen is squeezed to fit; the rest
// is centred with black above and below (NTSC's 448 lines: 16 black rows at the top and the bottom).
//
// The cost, counted on ppc-be (tools/qemu_icount.py, -mcpu=750) for a 640x448 frame, is in
// ps2/host/video/README.md.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

// Largest picture taken (GX's texture limit)
#define WL_PS2_VIDEO_MAX_DIM 1024u

// Starts the video: wl_platform_video_init and wl_gx_init unless they are up. On the Wii wl_gx_init
// needs wl_mem_init first (the GX FIFO's tag); the texture's memory comes from WL_TAG_ASSET when the
// memory system is up, else from the C heap. Idempotent.
WlResult wl_ps2_video_init(void);
// Shows one frame: `w` by `h` pixels (1..WL_PS2_VIDEO_MAX_DIM), `stride` pixels from one row to the
// next (>= w), each a word 0xAABBGGRR (alpha unread). A bad frame, or one before init, is counted
// (wl_ps2_video_stats) and dropped. Waits for the GPU only to finish the frame before (the texture
// it read is rewritten) and for a free XFB (wl_gx_end_frame).
void wl_ps2_video_present(const uint32_t *rgba, int w, int h, int stride);

typedef struct {
    uint32_t presented;  // frames drawn
    uint32_t dropped;    // frames refused (bad size, before init, no memory)
    uint16_t last_w, last_h; // the last frame's picture
    uint16_t x, y, w, h;     // where it went on the 640x480 screen (wl_ps2_video_fit)
} WlPs2VideoStats;
void wl_ps2_video_stats(WlPs2VideoStats *out);

// The host: write each `every`th frame the software GX drew (the display copy, 640x480) to
// `dir`/frame_NNNNN.ppm (dir NULL: none). It attaches wl/gxsoft at the first call. The Wii:
// WL_ERR_UNSUPPORTED.
WlResult wl_ps2_video_set_dump(const char *dir, uint32_t every);

// ---- the pieces, portable and pure (the tests check them) -------------------------------------

typedef struct {
    uint16_t x, y, w, h;
} WlPs2VideoRect;
// Where a `w` by `h` PS2 picture goes on a `screen_w` by `screen_h` screen (above). A zero size gives
// an empty rectangle.
void wl_ps2_video_fit(uint32_t w, uint32_t h, uint32_t screen_w, uint32_t screen_h, WlPs2VideoRect *out);

// Bytes of the RGB565 texture of a `w` by `h` picture (4x4 tiles: each dimension rounded up to 4).
size_t wl_ps2_video_rgb565_bytes(uint32_t w, uint32_t h);
// The picture as GX's RGB565 texture, tile-ordered, big-endian, what wl_gxc_encode(WL_GXC_RGB565)
// makes of the same pixels (the padding repeats the last column and row as it does), into `dst` (4-byte
// aligned; GX's textures are 32). Returns the bytes written; 0 for a bad size, a misaligned `dst` or
// `cap` too small.
size_t wl_ps2_video_encode_rgb565(const uint32_t *rgba, uint32_t w, uint32_t h, uint32_t stride, void *dst,
                                  size_t cap);

#ifdef __cplusplus
}
#endif
