// SPDX-License-Identifier: MIT
// The frame-rate report (xbox/runtime/fps.h): the median, the windows a poll closes (frames a second, the
// flips beside them), the parts a script's `log` step begins, the run's end; and the lean build's refused
// names (xbox/runtime/lean.h).
#include <stdio.h>
#include <string.h>

#include "greatest.h"
#include "xbox/runtime/fps.h"
#include "xbox/runtime/lean.h"

static char g_lines[16][256];
static unsigned g_count;

static void sink(void *user, WlLogLevel level, const char *tag, const char *line) {
    (void)user;
    (void)level;
    if (strcmp(tag, "fps") == 0 && g_count < 16u) {
        snprintf(g_lines[g_count++], sizeof g_lines[0], "%s", line);
    }
}

TEST median_is_the_lower_middle(void) {
    uint16_t scratch[8];
    const uint16_t odd[] = {150, 90, 120};
    const uint16_t even[] = {40, 10, 30, 20};
    ASSERT_EQ(0u, wl_xb_fps_median(odd, 0, scratch));
    ASSERT_EQ(120u, wl_xb_fps_median(odd, 3, scratch));
    ASSERT_EQ(20u, wl_xb_fps_median(even, 4, scratch));
    ASSERT_EQ(90u, wl_xb_fps_median(odd + 1, 1, scratch));
    PASS();
}

TEST windows_parts_and_the_end(void) {
    // (the rate is the frames'; the flips, two a frame here as Halo's, beside them)
    const uint64_t s = 1000000u;
    g_count = 0;
    wl_xb_fps_poll(0, 0, 5 * s); // (not started: nothing)
    ASSERT_EQ(0u, g_count);
    wl_xb_fps_start(50, 100, 1 * s);
    ASSERT_EQ(1u, g_count); // the "on:" line
    wl_xb_fps_poll(75, 150, 9 * s); // (8 s: not yet)
    ASSERT_EQ(1u, g_count);
    wl_xb_fps_poll(110, 220, 11 * s); // 60 frames, 120 flips in 10 s
    ASSERT_EQ(2u, g_count);
    ASSERT_STR_EQ("6.0 frames a second, 12.0 flips (60 frames, 120 flips in 10.0 s); part 0 median 6.0 (1 windows); "
                  "run median 6.0 (1 windows)",
                  g_lines[1]);
    wl_xb_fps_poll(210, 420, 21 * s); // 10.0, 20.0
    wl_xb_fps_mark("part 1: a fight", 225, 450, 23 * s); // a 2 s window cut short: logged, not counted
    ASSERT_EQ(6u, g_count);
    ASSERT(strstr(g_lines[3], "cut short: not counted") != NULL);
    ASSERT(strstr(g_lines[4], "part 0 \"\" ended: median 6.0, least 6.0, most 10.0 frames a second (2 windows, 22 s); "
                              "flips median 12.0, least 12.0, most 20.0") != NULL);
    ASSERT(strstr(g_lines[5], "part 1 \"part 1: a fight\" begins at 22.0 s") != NULL);
    wl_xb_fps_poll(265, 530, 33 * s); // 4.0, 8.0
    ASSERT(strstr(g_lines[6], "4.0 frames a second, 8.0 flips (40 frames, 80 flips in 10.0 s); part 1 median 4.0 (1 "
                              "windows); run median 6.0 (3") != NULL);
    // two parts begun under a second apart: no window line, the empty part says so
    wl_xb_fps_mark("quick", 267, 535, 33 * s + 500000u);
    wl_xb_fps_mark("quicker", 268, 536, 33 * s + 600000u);
    ASSERT_EQ(11u, g_count);
    ASSERT(strstr(g_lines[7], "part 1 \"part 1: a fight\" ended: median 4.0, least 4.0, most 4.0 frames a second (1 "
                              "windows, 10 s); flips median 8.0, least 8.0, most 8.0") != NULL);
    ASSERT(strstr(g_lines[8], "part 2 \"quick\" begins at 32.5 s") != NULL);
    ASSERT(strstr(g_lines[9], "part 2 \"quick\" ended: no window counted (0.1 s)") != NULL);
    wl_xb_fps_end("process exit 0", 298, 596, 39 * s + 600000u); // 6 s: counted, 5.0 and 10.0
    ASSERT_EQ(14u, g_count);
    ASSERT(strstr(g_lines[11], "5.0 frames a second, 10.0 flips (30 frames, 60 flips in 6.0 s); part 3 median 5.0 (1 "
                               "windows); run median 5.0 (4") != NULL);
    ASSERT(strstr(g_lines[12], "part 3 \"quicker\" ended: median 5.0, least 5.0, most 5.0 frames a second (1 windows, "
                               "6 s); flips median 10.0, least 10.0, most 10.0") != NULL);
    ASSERT(strstr(g_lines[13], "run ended (process exit 0): median 5.0, least 4.0, most 10.0 frames a second (4 "
                               "windows, 38 s); flips median 10.0, least 8.0, most 20.0") != NULL);
    wl_xb_fps_poll(450, 900, 60 * s); // (ended: nothing)
    wl_xb_fps_end("again", 450, 900, 61 * s);
    ASSERT_EQ(14u, g_count);
    PASS();
}

TEST lean_refuses_the_opt_in_diagnostics(void) {
    ASSERT(wl_xb_lean_refuses("textrace", 8));
    ASSERT(wl_xb_lean_refuses("profile.txt", 11));
    ASSERT(wl_xb_lean_refuses("deterministic", 13));
    ASSERT(wl_xb_lean_refuses("nativecheck", 11));
    ASSERT(!wl_xb_lean_refuses("profile", 7)); // (switch= names it profile.txt before it asks)
    ASSERT(!wl_xb_lean_refuses("noxf", 4));
    ASSERT(!wl_xb_lean_refuses("textrac", 7));
    ASSERT(!wl_xb_lean_refuses(NULL, 0));
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    wl_log_set_sink(sink, NULL);
    RUN_TEST(median_is_the_lower_middle);
    RUN_TEST(windows_parts_and_the_end);
    RUN_TEST(lean_refuses_the_opt_in_diagnostics);
    GREATEST_MAIN_END();
}
