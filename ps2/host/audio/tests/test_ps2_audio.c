// SPDX-License-Identifier: MIT
// ps2/host/audio: the ring between the SPU2's ticks and the audio thread. Frames come out in order
// whatever the sizes on either side, silence where the sound is late, a full ring drops (and counts)
// what it cannot hold, and the switch file turns the output off.
#define _POSIX_C_SOURCE 200809L // (mkdtemp)
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ps2/host/audio/wl_ps2_audio.h"
#include "wl/platform/host/fs_host.h"
#include "wl/platform/platform.h"
#include "greatest.h"

// frame i: left i, right -i (16 bits)
static void frames_from(int16_t *out, uint32_t first, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        out[i * 2] = (int16_t)(first + i);
        out[i * 2 + 1] = (int16_t)-(int32_t)(uint16_t)(first + i);
    }
}

TEST in_order_across_sizes(void) {
    wl_ps2_audio_test_reset(false, 0);
    static int16_t in[1000 * 2], out[1000 * 2], want[1000 * 2];
    const uint32_t pushes[] = {32, 32, 7, 25, 64, 100, 1, 31, 300};
    uint32_t total = 0;
    for (size_t p = 0; p < sizeof pushes / sizeof pushes[0]; ++p) {
        frames_from(in, total, pushes[p]);
        wl_ps2_audio_push(in, pushes[p]);
        total += pushes[p];
    }
    // whole items only reach the ring: the last partial one waits in the stage
    const uint32_t whole = total / 32u * 32u;
    const uint32_t pulls[] = {144, 144, 1, 99};
    uint32_t got = 0;
    for (size_t p = 0; p < sizeof pulls / sizeof pulls[0]; ++p) {
        wl_ps2_audio_test_fill(out + got * 2, pulls[p]);
        got += pulls[p];
    }
    frames_from(want, 0, got);
    ASSERT_EQ(0, memcmp(out, want, got * 4u));
    WlPs2AudioStats s;
    wl_ps2_audio_stats(&s);
    ASSERT_EQ(total, (uint32_t)s.pushed);
    ASSERT_EQ(got, (uint32_t)s.played);
    ASSERT(s.queued >= total - got && s.queued < total - got + 32u); // (with the item being played)
    ASSERT_EQ(0u, (uint32_t)s.silent);
    // the rest, then silence
    const uint32_t rest = whole - got;
    wl_ps2_audio_test_fill(out, rest + 10);
    frames_from(want, got, rest);
    ASSERT_EQ(0, memcmp(out, want, rest * 4u));
    for (uint32_t i = rest * 2; i < (rest + 10) * 2; ++i) ASSERT_EQ(0, out[i]);
    wl_ps2_audio_stats(&s);
    ASSERT_EQ(10u, (uint32_t)s.silent);
    PASS();
}

TEST full_ring_drops(void) {
    wl_ps2_audio_test_reset(false, 0);
    static int16_t in[32 * 2];
    for (uint32_t i = 0; i < 600; ++i) {
        frames_from(in, i * 32u, 32);
        wl_ps2_audio_push(in, 32);
    }
    WlPs2AudioStats s;
    wl_ps2_audio_stats(&s);
    ASSERT_EQ(600u * 32u, (uint32_t)s.pushed);
    ASSERT_EQ(88u * 32u, (uint32_t)s.dropped); // 512 items held
    ASSERT_EQ(512u * 32u, s.queued);
    static int16_t out[64 * 2], want[64 * 2];
    wl_ps2_audio_test_fill(out, 64);
    frames_from(want, 0, 64); // the oldest stay; the newest were refused
    ASSERT_EQ(0, memcmp(out, want, sizeof out));
    PASS();
}

TEST plays_again_once_primed(void) {
    wl_ps2_audio_test_reset(false, 128); // 4 items
    static int16_t in[32 * 2], out[96 * 2], want[96 * 2];
    for (uint32_t i = 0; i < 3; ++i) {
        frames_from(in, i * 32u, 32);
        wl_ps2_audio_push(in, 32);
    }
    wl_ps2_audio_test_fill(out, 16); // 3 items queued: not yet
    for (uint32_t i = 0; i < 32; ++i) ASSERT_EQ(0, out[i]);
    frames_from(in, 96, 32);
    wl_ps2_audio_push(in, 32);
    wl_ps2_audio_test_fill(out, 96); // 4 queued: plays from the oldest
    frames_from(want, 0, 96);
    ASSERT_EQ(0, memcmp(out, want, sizeof out));
    wl_ps2_audio_test_fill(out, 64); // 32 left, then dry: silence
    frames_from(want, 96, 32);
    ASSERT_EQ(0, memcmp(out, want, 32 * 4));
    for (uint32_t i = 64; i < 128; ++i) ASSERT_EQ(0, out[i]);
    frames_from(in, 128, 32);
    wl_ps2_audio_push(in, 32); // one item after running dry: not enough
    wl_ps2_audio_test_fill(out, 32);
    for (uint32_t i = 0; i < 64; ++i) ASSERT_EQ(0, out[i]);
    PASS();
}

TEST switch_file_turns_it_off(void) {
    char dir[] = "/tmp/ps2audioXXXXXX";
    ASSERT(mkdtemp(dir) != NULL);
    wl_host_fs_set_root(WL_DEVICE_SD, dir);
    wl_platform_fs_mount(WL_DEVICE_SD);
    unsetenv("PS2_NO_AUDIO");
    ASSERT(wl_ps2_audio_wanted("sd:/"));
    setenv("PS2_NO_AUDIO", "1", 1);
    ASSERT_FALSE(wl_ps2_audio_wanted("sd:/"));
    unsetenv("PS2_NO_AUDIO");
    char path[256];
    snprintf(path, sizeof path, "%s/noaudio", dir);
    FILE *f = fopen(path, "w");
    ASSERT(f != NULL);
    fclose(f);
    ASSERT_FALSE(wl_ps2_audio_wanted("sd:/"));
    remove(path);
    rmdir(dir);
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_TEST(in_order_across_sizes);
    RUN_TEST(full_ring_drops);
    RUN_TEST(plays_again_once_primed);
    RUN_TEST(switch_file_turns_it_off);
    GREATEST_MAIN_END();
}
