// SPDX-License-Identifier: MIT
// The flight video (xbox/runtime/flightvideo.h) on the host's ring (platform.h's wl_platform_video_set_ring): the
// ring keeps the last frames and none while held, a trigger holds it the frames after and writes them whole into one
// file in the stream's format (WL_SS_FORMAT_YUYV), a trigger while one is under way is refused, a checker's fault
// asks for one within its limits; and wl/gxsoft's display copies dumped end to end.
#define _DEFAULT_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "greatest.h"
#include "wl/base/endian.h"
#include "wl/platform/fault_note.h"
#include "wl/platform/host/fs_host.h"
#include "wl/platform/host/gx_host.h"
#include "wl/platform/platform.h"
#include "wl/platform/xfb.h"
#if defined(WL_TEST_HAVE_NV2A)
#include "xbox/gpu/nv2a_flight.h"
#endif
#include "xbox/runtime/flightvideo.h"
#include "xbox/runtime/shotstream.h"

#if defined(WL_TEST_HAVE_GXSOFT)
#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/host/gx_direct_host.h"
#endif

#define FW 16u
#define FL 4u

static char g_root[128];

static void setup(uint32_t ring) {
    snprintf(g_root, sizeof g_root, "/tmp/wl_xb_flightvideo_test_%d", (int)getpid());
    mkdir(g_root, 0777);
    wl_host_fs_set_root(WL_DEVICE_SD, g_root);
    wl_platform_fs_mount(WL_DEVICE_SD);
    char n[16];
    snprintf(n, sizeof n, "%u", (unsigned)ring);
    setenv("WL_XB_FLIGHTVIDEO", n, 1);
    (void)wl_xb_flightvideo_config("sd:", false, 0);
    wl_xb_flightvideo_dir("sd:/fv");
    wl_xb_flightvideo_reset();
}

static uint8_t *read_all(const char *name, size_t *size) {
    char path[300];
    snprintf(path, sizeof path, "%s/fv/%s", g_root, name);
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

static void remove_file(const char *name) {
    char path[300];
    snprintf(path, sizeof path, "%s/fv/%s", g_root, name);
    remove(path);
}

static void cleanup(void) {
    char path[300];
    snprintf(path, sizeof path, "%s/fv", g_root);
    rmdir(path);
    rmdir(g_root);
    unsetenv("WL_XB_FLIGHTVIDEO");
    (void)wl_platform_video_set_ring(0);
}

// a frame whose every Y is `v`, fed to the ring and presented, then the harness's frame
static void frame(uint8_t v) {
    uint8_t px[FW * FL * 2];
    for (uint32_t i = 0; i < sizeof px; i += 2u) {
        px[i] = v;
        px[i + 1] = 128;
    }
    wl_host_video_ring_feed(px, FW, FL);
    (void)wl_platform_video_present();
    wl_xb_flightvideo_frame();
}

TEST ring_keeps_the_last_frames_and_none_while_held(void) {
    WlVideoRingFrame got[WL_VIDEO_RING_MAX];
    setup(3);
    ASSERT_EQ(3u, wl_platform_video_ring_count());
    for (uint8_t v = 10; v < 15; v++) {
        frame(v);
    }
    uint32_t n = wl_platform_video_ring_hold(true, got, WL_VIDEO_RING_MAX);
    ASSERT_EQ(3u, n);
    for (uint32_t i = 0; i < n; i++) {
        ASSERT_EQ(12u + i, got[i].pixels[0]); // (oldest first: the last three)
        ASSERT_EQ(FW, got[i].width);
        ASSERT_EQ(FL, got[i].lines);
        ASSERT(i == 0u || got[i].present == got[i - 1u].present + 1u);
    }
    frame(99); // (held: nothing traded)
    ASSERT_EQ(12u, got[0].pixels[0]);
    ASSERT_EQ(14u, got[2].pixels[0]);
    (void)wl_platform_video_ring_hold(false, NULL, 0);
    frame(100);
    n = wl_platform_video_ring_hold(true, got, WL_VIDEO_RING_MAX);
    ASSERT_EQ(100u, got[n - 1u].pixels[0]);
    (void)wl_platform_video_ring_hold(false, NULL, 0);
    cleanup();
    PASS();
}

TEST trigger_holds_the_frames_after_and_writes_them(void) {
    setup(4);
    for (uint8_t v = 20; v < 26; v++) {
        frame(v);
    }
    ASSERT(wl_xb_flightvideo_trigger("press_01_fv", "the button", false));
    ASSERT(wl_xb_flightvideo_busy());
    ASSERT_FALSE(wl_xb_flightvideo_trigger("press_02_fv", "the button", false)); // (one at a time)
    for (uint8_t v = 26; v < 26 + WL_XB_FLIGHTVIDEO_AFTER + 1u; v++) {
        frame(v); // (held at the AFTER'th, written at once by the host's writer, let go at the next)
    }
    ASSERT_FALSE(wl_xb_flightvideo_busy());
    WlXbFlightVideoStats st;
    wl_xb_flightvideo_stats(&st);
    ASSERT_EQ(1u, st.dumps);
    ASSERT_EQ(4u, st.frames);
    ASSERT_EQ(1u, st.refused);
    size_t size = 0;
    uint8_t *b = read_all("press_01_fv.wlss", &size);
    ASSERT(b != NULL);
    uint32_t bytes = FW * FL * 2u;
    ASSERT_EQ((size_t)WL_SS_FILE_HEAD + 4u * (WL_SS_FRAME_HEAD + bytes) + WL_SS_FRAME_HEAD, size);
    ASSERT_MEM_EQ("WLSS", b, 4);
    ASSERT_EQ(WL_SS_FORMAT_YUYV, wl_rd_le32(b + 16));
    ASSERT_EQ(4u, wl_rd_le32(b + 20));
    const uint8_t *p = b + WL_SS_FILE_HEAD;
    for (uint32_t i = 0; i < 4u; i++) {
        ASSERT_MEM_EQ("WLSF", p, 4);
        ASSERT_EQ(FW, wl_rd_le16(p + 4));
        ASSERT_EQ(FL, wl_rd_le16(p + 6));
        ASSERT_EQ(WL_SS_FORMAT_YUYV, wl_rd_le32(p + 40));
        // the frames fed after the trigger, held at the AFTER'th: 26..28 and the one before them
        ASSERT_EQ(25u + i, p[WL_SS_FRAME_HEAD]);
        ASSERT_EQ(wl_rd_le32(p + 16), wl_rd_le32(p + 56)); // (its present, twice)
        p += WL_SS_FRAME_HEAD + bytes;
    }
    ASSERT_MEM_EQ("WLSE", p, 4);
    free(b);
    remove_file("press_01_fv.wlss");
    ASSERT(wl_xb_flightvideo_trigger("press_03_fv", "the button", false)); // (free again)
    for (uint32_t i = 0; i < WL_XB_FLIGHTVIDEO_AFTER + 1u; i++) {
        frame(1);
    }
    remove_file("press_03_fv.wlss");
    cleanup();
    PASS();
}

#if defined(WL_TEST_HAVE_NV2A)
TEST a_fault_asks_within_its_limits(void) {
    setup(2);
    wl_nv2a_flight_start(16, false); // (the faults' totals counted)
    frame(1);                        // (the totals' first look)
    wl_fault_note(WL_FAULT_DRAW, 2, 7, "box jump");
    frame(2); // (the fault seen: asked)
    ASSERT(wl_xb_flightvideo_busy());
    for (uint32_t i = 0; i < WL_XB_FLIGHTVIDEO_AFTER + 1u; i++) {
        frame(3);
    }
    ASSERT_FALSE(wl_xb_flightvideo_busy());
    WlXbFlightVideoStats st;
    wl_xb_flightvideo_stats(&st);
    ASSERT_EQ(1u, st.dumps);
    size_t size = 0;
    uint8_t *b = read_all("fv_01.wlss", &size);
    ASSERT(b != NULL);
    free(b);
    remove_file("fv_01.wlss");
    // another within WL_XB_FLIGHTVIDEO_GAP_US: refused
    wl_fault_note(WL_FAULT_GEOMETRY, 1, 9, "x");
    frame(4);
    ASSERT_FALSE(wl_xb_flightvideo_busy());
    wl_xb_flightvideo_stats(&st);
    ASSERT_EQ(1u, st.refused);
    // a press is not limited
    ASSERT(wl_xb_flightvideo_trigger("p_fv", "the button", false));
    for (uint32_t i = 0; i < WL_XB_FLIGHTVIDEO_AFTER + 1u; i++) {
        frame(5);
    }
    remove_file("p_fv.wlss");
    wl_nv2a_flight_stop();
    cleanup();
    PASS();
}
#endif

TEST no_ring_no_dump(void) {
    setup(0);
    ASSERT_EQ(0u, wl_platform_video_ring_count());
    ASSERT_FALSE(wl_xb_flightvideo_trigger("x", "the button", false));
    cleanup();
    PASS();
}

#if defined(WL_TEST_HAVE_GXSOFT)
static void tv_frame(void *user, const uint8_t *yuyv, uint32_t width, uint32_t lines) {
    (void)user;
    wl_host_video_ring_feed(yuyv, width, lines);
}

TEST gxsoft_display_copies_dumped_end_to_end(void) {
    static const uint32_t clears[5] = {0xFF0000FFu, 0x00FF00FFu, 0x2040C0FFu, 0x808080FFu, 0xFFFFFFFFu};
    setup(4);
    WlGxSoftConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.tv = tv_frame;
    wl_gx_init();
    wl_host_gx_direct_reset();
    ASSERT_EQ(WL_OK, wl_gxsoft_attach(&cfg));
    for (uint32_t i = 0; i < 5u; i++) {
        wl_gx_begin_frame(clears[i]);
        (void)wl_gx_end_frame();
        wl_xb_flightvideo_frame();
        if (i == 1u) {
            ASSERT(wl_xb_flightvideo_trigger("g_fv", "the button", false));
        }
    }
    wl_xb_flightvideo_frame(); // (let go)
    wl_gxsoft_detach();
    WlXbFlightVideoStats st;
    wl_xb_flightvideo_stats(&st);
    ASSERT_EQ(1u, st.dumps);
    size_t size = 0;
    uint8_t *b = read_all("g_fv.wlss", &size);
    ASSERT(b != NULL);
    const uint8_t *p = b + WL_SS_FILE_HEAD;
    uint32_t n = wl_rd_le32(b + 20);
    ASSERT(n >= 3u);
    uint8_t rgb[3];
    for (uint32_t i = 0; i < n; i++) {
        uint32_t w = wl_rd_le16(p + 4), lines = wl_rd_le16(p + 6), bytes = wl_rd_le32(p + 8);
        ASSERT_EQ(640u, w);
        ASSERT(lines >= 480u);
        // its clear's colour in the middle of the picture, through the XFB's 4:2:2 (within its rounding)
        uint32_t c = clears[wl_rd_le32(p + 20)];
        wl_xfb_decode_line(p + WL_SS_FRAME_HEAD + (size_t)(lines / 2u) * w * 2u + w, 1, rgb, 3, false);
        for (unsigned k = 0; k < 3u; k++) {
            int want = (int)((c >> (24u - 8u * k)) & 0xFFu), d = (int)rgb[k] - want;
            ASSERT(d >= -4 && d <= 4);
        }
        p += WL_SS_FRAME_HEAD + bytes;
    }
    free(b);
    remove_file("g_fv.wlss");
    cleanup();
    PASS();
}
#endif

SUITE(flightvideo) {
    RUN_TEST(ring_keeps_the_last_frames_and_none_while_held);
    RUN_TEST(trigger_holds_the_frames_after_and_writes_them);
#if defined(WL_TEST_HAVE_NV2A)
    RUN_TEST(a_fault_asks_within_its_limits);
#endif
    RUN_TEST(no_ring_no_dump);
#if defined(WL_TEST_HAVE_GXSOFT)
    RUN_TEST(gxsoft_display_copies_dumped_end_to_end);
#endif
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(flightvideo);
    GREATEST_MAIN_END();
}
