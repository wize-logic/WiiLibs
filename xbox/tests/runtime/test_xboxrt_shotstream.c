// SPDX-License-Identifier: MIT
// The stream of pictures (xbox/runtime/shotstream.h): a slow writer drops frames and never waits, a full queue's
// refusal is tried again, the file keeps the frames' order and says the gaps, a close with copies the GPU never
// passed leaves their slots; the host's 2x2 average into GX's RGB565 tiles; and frames drawn by wl/gxsoft streamed
// into a file end to end.
#define _DEFAULT_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "greatest.h"
#include "wl/base/endian.h"
#include "wl/platform/host/fs_host.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/shotstream.h"

#if defined(WL_TEST_HAVE_GXSOFT)
#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/host/gx_direct_host.h"
#endif

#define W 16u
#define H 8u

static char g_root[128];

// a pretend writer: its queue holds `cap` jobs, run when the test says (the card's pace)
static struct {
    WlLogJobFn fn[64];
    void *arg[64];
    uint32_t n, cap;
    uint32_t done_gx; // the GPU has passed GX frames below this
    bool inline_run;  // run each job at once (the host's)
    WlShotStreamStats closed;
    bool was_closed;
} F;

static bool f_retired(void *user, uint32_t gx) {
    (void)user;
    return gx < F.done_gx;
}

static bool f_queue(void *user, WlLogJobFn fn, void *arg) {
    (void)user;
    if (F.inline_run) {
        fn(arg);
        return true;
    }
    if (F.n >= F.cap) {
        return false;
    }
    F.fn[F.n] = fn;
    F.arg[F.n] = arg;
    F.n++;
    return true;
}

static void f_run(void) {
    for (uint32_t i = 0; i < F.n; i++) {
        F.fn[i](F.arg[i]);
    }
    F.n = 0;
}

static void f_closed(void *user, const WlShotStreamStats *st, const char *path) {
    (void)user;
    (void)path;
    F.closed = *st;
    F.was_closed = true;
}

static const WlShotStreamOps k_ops = {NULL, f_retired, f_queue, NULL, f_closed};

static void setup_fs(void) {
    snprintf(g_root, sizeof g_root, "/tmp/wl_xb_shotstream_test_%d", (int)getpid());
    mkdir(g_root, 0777);
    wl_host_fs_set_root(WL_DEVICE_SD, g_root);
    wl_platform_fs_mount(WL_DEVICE_SD);
}

static uint8_t *read_all(const char *name, size_t *size) {
    char path[300];
    snprintf(path, sizeof path, "%s/shots/%s", g_root, name);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)n + 1u);
    *size = fread(b, 1, (size_t)n, f);
    fclose(f);
    return b;
}

static void remove_all(const char *name) {
    char path[300];
    snprintf(path, sizeof path, "%s/shots/%s", g_root, name);
    remove(path);
    snprintf(path, sizeof path, "%s/shots", g_root);
    rmdir(path);
    rmdir(g_root);
}

static uint32_t bytes_of(void) {
    return (uint32_t)wl_gx_tex_bytes(WL_GX_TEX_RGB565, W, H);
}

// a frame offered; its pixels (if taken) all `v`
static bool offer(WlShotStream *s, uint32_t gx, uint8_t v) {
    uint8_t *p = wl_shot_stream_take(s, gx, 100u + gx, 7u, 1000u + gx, W, H, bytes_of());
    if (p != NULL) {
        memset(p, v, bytes_of());
    }
    return p != NULL;
}

TEST slow_writer_drops_and_never_waits(void) {
    static uint8_t mem[4u * 256u] __attribute__((aligned(32)));
    WlShotStream s;
    memset(&F, 0, sizeof F);
    F.cap = 64;
    setup_fs();
    ASSERT_EQ(WL_ERR_ARG, wl_shot_stream_start(&s, &k_ops, mem + 1, sizeof mem - 1u, W, H, "sd:/shots/a.wlss", "a", 0));
    ASSERT_EQ(WL_OK, wl_shot_stream_start(&s, &k_ops, mem, sizeof mem, W, H, "sd:/shots/a.wlss", "a", 1000u));
    ASSERT_EQ(4u, s.slots); // (16x8 RGB565: 256 bytes a slot)
    ASSERT_EQ(1u, F.n);     // the file's opening, the writer's
    // the GPU and the writer both behind: four frames take the four slots, the next two are dropped at once
    for (uint32_t gx = 0; gx < 6u; gx++) {
        ASSERT_EQ(gx < 4u, offer(&s, gx, (uint8_t)gx));
    }
    ASSERT_EQ(6u, s.st.presented);
    ASSERT_EQ(4u, s.st.taken);
    ASSERT_EQ(2u, s.st.dropped);
    ASSERT_EQ(4u, s.st.most_busy);
    ASSERT_EQ(4u, wl_shot_stream_collect(&s)); // nothing passed by the GPU: nothing handed on
    // the GPU passes frames 0..2: handed on in order at the next frame (still no slot free: dropped)
    F.done_gx = 3u;
    ASSERT_FALSE(offer(&s, 6u, 6u));
    ASSERT_EQ(4u, F.n); // open + 3 frames
    ASSERT_EQ(1u, wl_shot_stream_collect(&s));
    // the writer runs: three slots free again, the next frames taken
    f_run();
    ASSERT_EQ(3u, s.st.written);
    ASSERT(offer(&s, 7u, 7u));
    ASSERT(offer(&s, 8u, 8u));
    // a full queue: the hand-off refused, counted, tried again later; never run on the caller
    F.cap = 1u;
    F.done_gx = 9u;
    ASSERT_EQ(2u, wl_shot_stream_collect(&s));
    ASSERT_EQ(1u, F.n);
    ASSERT(s.st.refused >= 1u);
    f_run();
    F.cap = 64u;
    ASSERT_EQ(0u, wl_shot_stream_collect(&s));
    f_run();
    ASSERT_EQ(6u, s.st.written);
    // one copy the GPU never passes: the close waits, then leaves its slot to it
    ASSERT(offer(&s, 20u, 20u));
    wl_shot_stream_stop(&s);
    ASSERT_FALSE(offer(&s, 21u, 21u)); // (off: not counted)
    ASSERT_EQ(10u, s.st.presented);
    ASSERT_FALSE(wl_shot_stream_close(&s, false));
    ASSERT(wl_shot_stream_close(&s, true));
    f_run();
    ASSERT(F.was_closed);
    ASSERT_EQ(1u, F.closed.abandoned);
    ASSERT_EQ(6u, F.closed.written);
    ASSERT_EQ(3u, F.closed.dropped);

    // the file: its header, the frames in order with their numbers (the gaps the drops), the end
    size_t size = 0;
    uint8_t *b = read_all("a.wlss", &size);
    ASSERT(b != NULL);
    ASSERT_EQ((size_t)WL_SS_FILE_HEAD + 6u * (WL_SS_FRAME_HEAD + bytes_of()) + WL_SS_FRAME_HEAD, size);
    ASSERT_EQ(0, memcmp(b, "WLSS", 4));
    ASSERT_EQ(WL_SS_VERSION, wl_rd_le32(b + 4));
    ASSERT_EQ(WL_SS_FORMAT_RGB565, wl_rd_le32(b + 16));
    ASSERT_EQ(4u, wl_rd_le32(b + 20));
    ASSERT_STR_EQ("a", (const char *)b + 32);
    static const uint32_t seqs[6] = {0, 1, 2, 3, 7, 8}, gxs[6] = {0, 1, 2, 3, 7, 8}, drops[6] = {0, 0, 0, 0, 3, 3};
    const uint8_t *p = b + WL_SS_FILE_HEAD;
    for (uint32_t i = 0; i < 6u; i++) {
        ASSERT_EQ(0, memcmp(p, "WLSF", 4));
        ASSERT_EQ(W, wl_rd_le16(p + 4));
        ASSERT_EQ(H, wl_rd_le16(p + 6));
        ASSERT_EQ(bytes_of(), wl_rd_le32(p + 8));
        ASSERT_EQ(seqs[i], wl_rd_le32(p + 12));
        ASSERT_EQ(100u + gxs[i], wl_rd_le32(p + 16));
        ASSERT_EQ(gxs[i], wl_rd_le32(p + 20));
        ASSERT_EQ(7u, wl_rd_le32(p + 24));
        ASSERT_EQ(drops[i], wl_rd_le32(p + 28));
        ASSERT_EQ((uint64_t)gxs[i], wl_rd_le64(p + 32));
        ASSERT_EQ((uint8_t)gxs[i], p[WL_SS_FRAME_HEAD]);
        ASSERT_EQ((uint8_t)gxs[i], p[WL_SS_FRAME_HEAD + bytes_of() - 1u]);
        p += WL_SS_FRAME_HEAD + bytes_of();
    }
    ASSERT_EQ(0, memcmp(p, "WLSE", 4));
    ASSERT_EQ(10u, wl_rd_le32(p + 4));
    ASSERT_EQ(7u, wl_rd_le32(p + 8));
    ASSERT_EQ(3u, wl_rd_le32(p + 12));
    ASSERT_EQ(6u, wl_rd_le32(p + 16));
    free(b);
    remove_all("a.wlss");
    PASS();
}

TEST box_filter_into_rgb565_tiles(void) {
    // 8x8 RGBA: each 2x2 block one colour but its last pixel, the average rounded; out 4x4, one tile
    uint8_t rgba[8 * 8 * 4];
    uint8_t out[32];
    for (uint32_t y = 0; y < 8u; y++) {
        for (uint32_t x = 0; x < 8u; x++) {
            uint8_t *q = rgba + (y * 8u + x) * 4u;
            q[0] = (uint8_t)(x * 32u);
            q[1] = (uint8_t)(y * 32u);
            q[2] = (x % 2u == 1u && y % 2u == 1u) ? 255u : 0u;
            q[3] = 255;
        }
    }
    wl_shot_stream_box_rgb565(out, 4, 4, rgba, 8, 8);
    for (uint32_t p = 0; p < 16u; p++) {
        uint32_t x = p % 4u, y = p / 4u;
        uint32_t r = (64u * x + 64u * x + 32u + 64u * x + 64u * x + 32u + 2u) / 4u;
        uint32_t g = (64u * y * 2u + 64u * y * 2u + 64u + 2u) / 4u;
        uint32_t bl = (255u + 2u) / 4u;
        uint16_t want = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | bl >> 3);
        ASSERT_EQ_FMT(want, wl_rd_be16(out + p * 2u), "%04x");
    }
    PASS();
}

#if defined(WL_TEST_HAVE_GXSOFT)
static WlShotStream g_gs;
static uint32_t g_gx;

static void gs_frame(void *user, const uint8_t *rgba, uint32_t w, uint32_t h) {
    (void)user;
    wl_shot_stream_feed_rgba(&g_gs, rgba, w, h, g_gx, g_gx, g_gx, 5000u * g_gx);
    g_gx++;
}

TEST gxsoft_frames_streamed_end_to_end(void) {
    static const uint32_t clears[3] = {0xFF0000FFu, 0x00FF00FFu, 0x2040C0FFu};
    uint32_t bytes = (uint32_t)wl_gx_tex_bytes(WL_GX_TEX_RGB565, 320, 240);
    uint8_t *mem = aligned_alloc(32, 2u * bytes);
    ASSERT(mem != NULL);
    memset(&F, 0, sizeof F);
    F.inline_run = true;
    F.done_gx = UINT32_MAX;
    setup_fs();
    ASSERT_EQ(WL_OK, wl_shot_stream_start(&g_gs, &k_ops, mem, 2u * bytes, 320, 240, "sd:/shots/g.wlss", "g", 0));
    WlGxSoftConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.frame = gs_frame;
    wl_gx_init();
    wl_host_gx_direct_reset();
    ASSERT_EQ(WL_OK, wl_gxsoft_attach(&cfg));
    for (uint32_t i = 0; i < 3u; i++) {
        wl_gx_begin_frame(clears[i]);
        (void)wl_gx_end_frame();
    }
    wl_gxsoft_detach();
    wl_shot_stream_stop(&g_gs);
    ASSERT(wl_shot_stream_close(&g_gs, false));
    ASSERT_EQ(3u, F.closed.written);
    ASSERT_EQ(0u, F.closed.dropped);
    size_t size = 0;
    uint8_t *b = read_all("g.wlss", &size);
    ASSERT(b != NULL);
    ASSERT_EQ((size_t)WL_SS_FILE_HEAD + 3u * (WL_SS_FRAME_HEAD + bytes) + WL_SS_FRAME_HEAD, size);
    const uint8_t *p = b + WL_SS_FILE_HEAD;
    for (uint32_t i = 0; i < 3u; i++) {
        ASSERT_EQ(320u, wl_rd_le16(p + 4));
        ASSERT_EQ(240u, wl_rd_le16(p + 6));
        ASSERT_EQ(i, wl_rd_le32(p + 12));
        uint32_t c = clears[i];
        uint16_t want = (uint16_t)(((c >> 24) >> 3) << 11 | (((c >> 16) & 0xFFu) >> 2) << 5 | ((c >> 8) & 0xFFu) >> 3);
        // (a cleared frame: every pixel the clear's colour; the first and the last)
        ASSERT_EQ_FMT(want, wl_rd_be16(p + WL_SS_FRAME_HEAD), "%04x");
        ASSERT_EQ_FMT(want, wl_rd_be16(p + WL_SS_FRAME_HEAD + bytes - 2u), "%04x");
        p += WL_SS_FRAME_HEAD + bytes;
    }
    free(b);
    remove_all("g.wlss");
    free(mem);
    PASS();
}
#endif

SUITE(shotstream) {
    RUN_TEST(slow_writer_drops_and_never_waits);
    RUN_TEST(box_filter_into_rgb565_tiles);
#if defined(WL_TEST_HAVE_GXSOFT)
    RUN_TEST(gxsoft_frames_streamed_end_to_end);
#endif
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(shotstream);
    GREATEST_MAIN_END();
}
