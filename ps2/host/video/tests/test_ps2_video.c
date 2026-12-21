// SPDX-License-Identifier: MIT
// ps2/host/video: the placement of a PS2 picture on the 640x480 screen, the RGB565 texture against
// wl/codec's encoder, and whole frames presented through the console's path (GX, drawn on the host by
// wl/gxsoft): letterboxed, scaled, each pixel the texel's colour, bad frames dropped, the PPM dump.
#define _POSIX_C_SOURCE 200809L // (mkdtemp)
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ps2/host/video/wl_ps2_video.h"
#include "wl/codec/gx_tex.h"
#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/platform.h"
#include "greatest.h"

static uint32_t g_rng = 0x2468ACEu;
static uint32_t rnd(void) {
    g_rng = g_rng * 1664525u + 1013904223u;
    return g_rng;
}

// ---- placement ----------------------------------------------------------------------------------

static int fit_is(uint32_t w, uint32_t h, unsigned x, unsigned y, unsigned fw, unsigned fh) {
    WlPs2VideoRect r;
    wl_ps2_video_fit(w, h, 640, 480, &r);
    return r.x == x && r.y == y && r.w == fw && r.h == fh;
}

TEST fit_letterboxes_scales_and_doubles(void) {
    ASSERT(fit_is(640, 448, 0, 16, 640, 448)); // NTSC interlaced frame: 16 black rows above and below
    ASSERT(fit_is(512, 448, 0, 16, 640, 448)); // a 512-wide mode spans the line too
    ASSERT(fit_is(640, 224, 0, 16, 640, 448)); // a field: lines doubled
    ASSERT(fit_is(640, 240, 0, 0, 640, 480));
    ASSERT(fit_is(640, 480, 0, 0, 640, 480));
    ASSERT(fit_is(640, 512, 0, 0, 640, 480)); // PAL: squeezed
    ASSERT(fit_is(0, 448, 0, 0, 0, 0));
    ASSERT(fit_is(640, 0, 0, 0, 0, 0));
    PASS();
}

// ---- the texture ----------------------------------------------------------------------------------

static int encode_matches_codec(uint32_t w, uint32_t h, uint32_t stride) {
    uint32_t *words = malloc((size_t)stride * h * 4u);
    uint8_t *bytes = malloc((size_t)w * h * 4u);
    size_t n = wl_ps2_video_rgb565_bytes(w, h);
    uint8_t *ours = malloc(n + 64u), *ref = malloc(n + 64u);
    int ok = words != NULL && bytes != NULL && ours != NULL && ref != NULL && n != 0u;
    for (size_t i = 0; ok && i < (size_t)stride * h; i++) {
        words[i] = rnd();
    }
    for (uint32_t y = 0; ok && y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint32_t c = words[(size_t)y * stride + x];
            uint8_t *p = bytes + ((size_t)y * w + x) * 4u;
            p[0] = (uint8_t)c, p[1] = (uint8_t)(c >> 8), p[2] = (uint8_t)(c >> 16), p[3] = (uint8_t)(c >> 24);
        }
    }
    if (ok) {
        memset(ours, 0xAB, n + 64u);
        ok = wl_ps2_video_encode_rgb565(words, w, h, stride, ours, n + 64u) == n &&
             wl_gxc_encode(WL_GXC_RGB565, bytes, w, h, ref, n) == n && memcmp(ours, ref, n) == 0 &&
             ours[n] == 0xAB; // nothing past the texture
    }
    free(words), free(bytes), free(ours), free(ref);
    return ok;
}

TEST encode_is_the_codecs_rgb565(void) {
    ASSERT(encode_matches_codec(640, 448, 640));
    ASSERT(encode_matches_codec(512, 448, 640)); // a stride wider than the picture
    ASSERT(encode_matches_codec(13, 7, 13));     // padded tiles: the last column and row repeated
    ASSERT(encode_matches_codec(1, 1, 1));
    ASSERT(encode_matches_codec(6, 5, 9));
    PASS();
}

TEST encode_refuses_bad_arguments(void) {
    uint32_t px[16] = {0};
    uint8_t out[64];
    ASSERT_EQ(32u, wl_ps2_video_encode_rgb565(px, 4, 4, 4, out, sizeof out));
    ASSERT_EQ(0u, wl_ps2_video_encode_rgb565(px, 4, 4, 3, out, sizeof out)); // stride below the width
    ASSERT_EQ(0u, wl_ps2_video_encode_rgb565(px, 4, 4, 4, out, 31));         // too small
    ASSERT_EQ(0u, wl_ps2_video_encode_rgb565(px, 0, 4, 4, out, sizeof out));
    ASSERT_EQ(0u, wl_ps2_video_encode_rgb565(NULL, 4, 4, 4, out, sizeof out));
    ASSERT_EQ(0u, wl_ps2_video_rgb565_bytes(WL_PS2_VIDEO_MAX_DIM + 1u, 4));
    PASS();
}

// ---- whole frames ---------------------------------------------------------------------------------

static uint8_t g_shot[640 * 480 * 4];
static uint32_t g_shot_w, g_shot_h, g_shots;

static void on_frame(void *user, const uint8_t *rgba, uint32_t width, uint32_t height) {
    (void)user;
    if (width * height * 4u <= sizeof g_shot) {
        memcpy(g_shot, rgba, (size_t)width * height * 4u);
        g_shot_w = width, g_shot_h = height;
    }
    g_shots++;
}

static const uint8_t *shot_px(uint32_t x, uint32_t y) {
    return g_shot + ((size_t)y * g_shot_w + x) * 4u;
}

// The colour GX shows for a word: its RGB565 texel, expanded as the texture unit expands it
static void shown(uint32_t c, uint8_t out[4]) {
    const uint8_t p[4] = {(uint8_t)c, (uint8_t)(c >> 8), (uint8_t)(c >> 16), 255};
    wl_gxc_rgb565_decode(wl_gxc_rgb565_encode(p), out);
}

static int near(const uint8_t *a, const uint8_t *b) {
    for (int i = 0; i < 3; i++) {
        if (abs((int)a[i] - (int)b[i]) > 1) {
            return 0;
        }
    }
    return 1;
}

static uint32_t *g_frame;

TEST present_letterboxes_a_640x448_frame_texel_for_pixel(void) {
    const uint32_t w = 640, h = 448;
    for (uint32_t i = 0; i < w * h; i++) {
        g_frame[i] = rnd() | 0xFF000000u;
    }
    uint32_t before = g_shots;
    wl_ps2_video_present(g_frame, (int)w, (int)h, (int)w);
    ASSERT_EQ(before + 1u, g_shots);
    ASSERT_EQ(640u, g_shot_w);
    ASSERT_EQ(480u, g_shot_h);
    unsigned bad = 0;
    for (uint32_t y = 0; y < 480u; y++) {
        for (uint32_t x = 0; x < 640u; x++) {
            uint8_t want[4] = {0, 0, 0, 255};
            if (y >= 16u && y < 464u) {
                shown(g_frame[(y - 16u) * w + x], want);
            }
            bad += !near(shot_px(x, y), want);
        }
    }
    ASSERT_EQ(0u, bad);
    WlPs2VideoStats st;
    wl_ps2_video_stats(&st);
    ASSERT_EQ(16u, st.y);
    ASSERT_EQ(448u, st.h);
    PASS();
}

TEST present_doubles_the_lines_of_a_640x224_field(void) {
    const uint32_t w = 640, h = 224;
    for (uint32_t i = 0; i < w * h; i++) {
        g_frame[i] = rnd();
    }
    wl_ps2_video_present(g_frame, (int)w, (int)h, (int)w);
    unsigned bad = 0;
    for (uint32_t y = 16; y < 464u; y++) {
        for (uint32_t x = 0; x < 640u; x += 7u) {
            uint8_t want[4];
            shown(g_frame[(y - 16u) / 2u * w + x], want);
            bad += !near(shot_px(x, y), want);
        }
    }
    ASSERT_EQ(0u, bad);
    PASS();
}

TEST present_scales_a_512_wide_field_over_the_screen(void) {
    const uint32_t w = 512, h = 224, stride = 520;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < stride; x++) {
            // flat bands of 64 columns: scaling keeps each band's middle its colour
            g_frame[y * stride + x] = x < w ? 0xFF000000u | ((x / 64u) * 0x00203040u) : 0xFF00FF00u;
        }
    }
    wl_ps2_video_present(g_frame, (int)w, (int)h, (int)stride);
    ASSERT_EQ(640u, g_shot_w);
    for (uint32_t band = 0; band < 8u; band++) {
        uint8_t want[4];
        shown(0xFF000000u | (band * 0x00203040u), want);
        const uint32_t x = band * 80u + 40u; // the band's middle on the screen
        ASSERT(near(shot_px(x, 17), want));
        ASSERT(near(shot_px(x, 240), want));
        ASSERT(near(shot_px(x, 462), want));
    }
    const uint8_t black[4] = {0, 0, 0, 255};
    ASSERT(near(shot_px(320, 15), black));
    ASSERT(near(shot_px(320, 464), black));
    ASSERT(!near(shot_px(639, 240), black)); // the last band reaches the right edge
    PASS();
}

TEST bad_frames_are_dropped(void) {
    WlPs2VideoStats a, b;
    wl_ps2_video_stats(&a);
    uint32_t shots = g_shots;
    wl_ps2_video_present(g_frame, 640, 448, 600);  // stride below the width
    wl_ps2_video_present(g_frame, 0, 448, 640);
    wl_ps2_video_present(g_frame, 2048, 448, 2048); // past GX's texture limit
    wl_ps2_video_present(NULL, 640, 448, 640);
    wl_ps2_video_stats(&b);
    ASSERT_EQ(a.dropped + 4u, b.dropped);
    ASSERT_EQ(a.presented, b.presented);
    ASSERT_EQ(shots, g_shots);
    PASS();
}

TEST dump_writes_the_screen_as_ppm(void) {
    char dir[] = "/tmp/wl_ps2_video_XXXXXX";
    ASSERT(mkdtemp(dir) != NULL);
    ASSERT_EQ(WL_ERR_ARG, wl_ps2_video_set_dump(dir, 0));
    ASSERT_EQ(WL_OK, wl_ps2_video_set_dump(dir, 2));
    for (uint32_t i = 0; i < 640u * 448u; i++) {
        g_frame[i] = 0xFF0000FFu; // red
    }
    for (int i = 0; i < 3; i++) {
        wl_ps2_video_present(g_frame, 640, 448, 640); // frames 0 and 2 written
    }
    ASSERT_EQ(WL_OK, wl_ps2_video_set_dump(NULL, 0));
    char path[96];
    snprintf(path, sizeof path, "%s/frame_00001.ppm", dir);
    FILE *f = fopen(path, "rb");
    ASSERT(f != NULL);
    char head[16];
    ASSERT(fread(head, 1, 15, f) == 15u);
    ASSERT_EQ(0, memcmp(head, "P6\n640 480\n255\n", 15));
    uint8_t px[3];
    ASSERT_EQ(0, fseek(f, (long)(15 + (240 * 640 + 320) * 3), SEEK_SET));
    ASSERT(fread(px, 1, 3, f) == 3u);
    fclose(f);
    ASSERT(px[0] >= 254 && px[1] == 0 && px[2] == 0);
    remove(path);
    snprintf(path, sizeof path, "%s/frame_00000.ppm", dir);
    ASSERT_EQ(0, remove(path));
    snprintf(path, sizeof path, "%s/frame_00002.ppm", dir);
    ASSERT(remove(path) != 0); // only two were written
    ASSERT_EQ(0, rmdir(dir));
    PASS();
}

SUITE(ps2_video_suite) {
    RUN_TEST(fit_letterboxes_scales_and_doubles);
    RUN_TEST(encode_is_the_codecs_rgb565);
    RUN_TEST(encode_refuses_bad_arguments);
    RUN_TEST(present_letterboxes_a_640x448_frame_texel_for_pixel);
    RUN_TEST(present_doubles_the_lines_of_a_640x224_field);
    RUN_TEST(present_scales_a_512_wide_field_over_the_screen);
    RUN_TEST(bad_frames_are_dropped);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    g_frame = malloc(640u * 512u * 4u);
    if (g_frame == NULL || wl_ps2_video_init() != WL_OK) {
        fprintf(stderr, "ps2 video did not start\n");
        return 1;
    }
    WlGxSoftConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.frame = on_frame;
    if (wl_gxsoft_attach(&cfg) != WL_OK) {
        fprintf(stderr, "gxsoft did not attach\n");
        return 1;
    }
    RUN_SUITE(ps2_video_suite);
    wl_gxsoft_detach(); // (the dump attaches its own)
    RUN_TEST(dump_writes_the_screen_as_ppm);
    wl_gxsoft_detach();
    free(g_frame);
    GREATEST_MAIN_END();
}
