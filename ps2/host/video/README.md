# ps2/host/video: the PS2's picture on the Wii's screen

`wl_ps2_video.h` (C11, target `wl_ps2_video`). A recompiled PS2 title's runtime (ps2/recomp, its software
GS) hands each frame the display circuits show through `ps2::Options::on_frame` (patch
`ps2/recomp/patches/0110-on-frame-hook.patch`: called at each vblank on the emulation thread with the
picture `gs::copy_frame` reads out, one word `0xAABBGGRR` a pixel, interlaced fields blended; unset, nothing
is read out, upstream's behaviour). The Wii host (ps2/host/wii) passes it on:

```c
wl_ps2_video_init();                                   // after wl_mem_init on the Wii
ps2::g_options.on_frame = [](const uint32_t *rgba, uint32_t w, uint32_t h, uint32_t stride) {
    wl_ps2_video_present(rgba, (int)w, (int)h, (int)stride);
};
```

## The path

Each frame is encoded into one GX texture, RGB565 (2 bytes a texel: the cheapest colour format; the PS2's
display has no alpha to keep), and drawn as one quad through wl/platform's direct GX layer between
`wl_gx_begin_frame` and `wl_gx_end_frame` (which present the XFB through wl/platform's display queue: the
video mode, 480i/480p, 16:9 pillarbox, as every WiiLibs program). The encoder's texels are wl/codec's
(`wl_gxc_encode(WL_GXC_RGB565)`, rounding to the nearest) bit for bit: its three 256-entry tables are built
from `wl_gxc_rgb565_encode`, and the tests compare the two on whole frames.

Placement (`wl_ps2_video_fit`): the PS2's picture spans the TV's line whatever its width, so it is scaled to
640 columns; a picture of at most 240 lines (a field, or a non-interlaced mode) has its lines doubled; a
taller one than 480 (PAL's 512) is squeezed; the rest is centred, black above and below (NTSC's 448 lines:
16 rows each). A whole-number scale (640 wide, the lines once or twice) samples nearest, texel for pixel;
any other linear.

Before rewriting the texture, `present` waits for the fence it set after the last frame's quad (the GPU has
read those texels), so it is safe with wl/platform's frame overlap on too.

## Why this path (ppc-be, `tools/qemu_icount.py`, -mcpu=750, a 640x448 frame)

| path | instructions a frame | a pixel |
|---|---|---|
| **GX: RGB565 tables, word stores, the quad** (`wl_ps2_video_present`) | **2.99 M** | 10.4 |
| the same encoder with byte stores and constant-anchored tables | 4.56 M | 15.9 |
| `wl_gxc_encode(WL_GXC_RGB565)`, the generic codec, from RGBA bytes | 11.3 M | 39.5 |
| the XFB written directly, a lean YUYV (pair-averaged chroma) | 7.33 M | 25.6 |
| the XFB written directly, `wl_xfb_encode_line` (exact, the copy's chroma filter) | 12.4 M | 43.4 |

The GX path costs under half the leanest direct XFB conversion, scales any width and line count on the GPU
for nothing, and leaves the frame in GX, where wl/platform's overlay and HOME menu draw on top of it. The
quad's GX calls are about 8 k instructions; the rest is the encoder.

The read-out before it (upstream's `gs::copy_frame` of a 640x448 PSMCT32 frame, `read_pixel` a pixel) is
15.2 M instructions a frame: five times this module's cost, and the first thing to cut on this side.

## Host and ppc-be

The same code runs on the host's GX stubs. `wl_ps2_video_set_dump(dir, every)` attaches wl/gxsoft, which
draws what GX would, and writes every `every`th display copy (640x480) as `dir/frame_NNNNN.ppm`.
`tests/test_ps2_video.c` (labels unit, be, ps2; registered by `tests/register.cmake`, which
ps2/tests/CMakeLists.txt includes) checks the placement, the encoder against wl/codec, whole frames
drawn through gxsoft (640x448 letterboxed texel for pixel, 640x224 line-doubled, 512x224 scaled), refused
frames and the dump.
