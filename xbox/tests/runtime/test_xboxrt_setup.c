// SPDX-License-Identifier: MIT
// The console's set-up as text (xbox/runtime/setup.h): the video's keys, every switch of the title folder (the
// virtual ones of switch= and the real small files, a virtual one shadowing a real one, data files left out), the
// run-time switches as they are when the text is made, the notes, the host's environment, the text written beside
// a set's file, and the GPU's captures given it as their set-up source.
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "wl/base/runswitch.h"
#include "wl/platform/host/fs_host.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/setup.h"

static char g_dir[256];

static void write_file(const char *name, const char *text, size_t bytes) {
    char path[512];
    snprintf(path, sizeof path, "%s/t1/%s", g_dir, name);
    FILE *f = fopen(path, "wb");
    if (f != NULL) {
        fwrite(text, 1, bytes, f);
        fclose(f);
    }
}

static void prepare(void) {
    const char *base = getenv("TMPDIR");
    char path[512];
    snprintf(g_dir, sizeof g_dir, "%s/wlsetup_XXXXXX", base != NULL ? base : "/tmp");
    if (mkdtemp(g_dir) == NULL) {
        perror("mkdtemp");
        exit(2);
    }
    wl_host_fs_set_root(WL_DEVICE_SD, g_dir);
    wl_platform_fs_mount(WL_DEVICE_SD);
    snprintf(path, sizeof path, "%s/t1", g_dir);
    wl_platform_fs_mkdir("sd:/t1");
    wl_platform_fs_mkdir("sd:/t1/play");
    write_file("nofitmemo", "", 0);         // (a switch: an empty file)
    write_file("vcache", "2048\n", 5);      // (a switch with its text)
    write_file("noxf", "real", 4);          // (shadowed by the virtual one below)
    write_file("profile.txt", "after 30\nseconds 10\n", 20);
    static char big[1024];
    memset(big, 'x', sizeof big);
    write_file("default.xbe", big, sizeof big); // (data, not a switch)
    (void)path;
}

static bool has_line(const char *text, const char *line) {
    size_t n = strlen(line);
    for (const char *p = text; (p = strstr(p, line)) != NULL; p += n) {
        if ((p == text || p[-1] == '\n') && (p[n] == '\n' || p[n] == '\0')) {
            return true;
        }
    }
    return false;
}

static volatile bool g_flag;

TEST the_text_says_the_whole_setup(void) {
    static char text[8192];
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/t1/noxf", "", 0));
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/t1/liftviewold", "", 0));
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/t1/gxmaxdraws", "40", 2));
    ASSERT_EQ(WL_OK, wl_platform_fs_virtual_set("sd:/other/noaudio", "", 0)); // (another folder's: not listed)
    ASSERT_EQ(WL_OK, wl_runswitch_register("setuptest", &g_flag));
    g_flag = false;
    setenv("WL_XB_SETUPTEST", "1", 1);
    wl_xb_setup_note("gx", "textures_kb=%u vcache_kb=%u", 17408u, 1024u);
    wl_xb_setup_init("sd:/t1");
    wl_xb_setup_note("memory", "guest_mb=%u", 64u);
    wl_xb_setup_note("gx", "textures_kb=%u vcache_kb=%u", 16384u, 1024u); // (noted again: replaces its line)
    uint32_t len = wl_xb_setup_text(text, sizeof text);
    ASSERT_EQ(strlen(text), (size_t)len);
    ASSERT(has_line(text, "setup 1"));
    ASSERT(has_line(text, "platform host"));
    ASSERT(has_line(text, "title sd:/t1"));
    ASSERT(has_line(text, "display 640 480 480 59940 0 0"));
    ASSERT(has_line(text, "aspect 4:3"));
    ASSERT(has_line(text, "widescreen none"));
    ASSERT(has_line(text, "picture 0 640 640"));
    ASSERT(has_line(text, "tv_filter 0,0,21,22,21,0,0 0"));
    ASSERT(has_line(text, "switch noxf virtual"));
    ASSERT(has_line(text, "switch liftviewold virtual"));
    ASSERT(has_line(text, "switch gxmaxdraws virtual 40"));
    ASSERT(has_line(text, "switch nofitmemo file"));
    ASSERT(has_line(text, "switch vcache file 2048"));
    ASSERT(has_line(text, "switch profile.txt file after 30;seconds 10"));
    ASSERT(strstr(text, "switch noxf file") == NULL);  // (the virtual one shadows it)
    ASSERT(strstr(text, "default.xbe") == NULL);       // (data)
    ASSERT(strstr(text, "noaudio") == NULL);           // (another folder's)
    ASSERT(has_line(text, "env WL_XB_SETUPTEST=1"));
    ASSERT(has_line(text, "gx textures_kb=16384 vcache_kb=1024"));
    ASSERT(strstr(text, "textures_kb=17408") == NULL);
    ASSERT(has_line(text, "memory guest_mb=64"));
    ASSERT(has_line(text, "runswitch setuptest off"));
    // the run-time switches as they are when the text is made
    ASSERT_EQ(WL_OK, wl_runswitch_set("setuptest", true));
    (void)wl_xb_setup_text(text, sizeof text);
    ASSERT(has_line(text, "runswitch setuptest on"));
    // a text cut by its room: whole lines only, terminated
    static char small[64];
    len = wl_xb_setup_text(small, sizeof small);
    ASSERT(len < sizeof small);
    ASSERT_EQ('\n', small[len - 1u]);
    PASS();
}

TEST the_text_is_written_beside_a_file(void) {
    char path[512], got[8192];
    ASSERT(wl_xb_setup_write_beside("sd:/t1/play/auto_01_flight.txt"));
    ASSERT(wl_xb_setup_write("sd:/t1/play", "press_02"));
    wl_platform_log_flush();
    snprintf(path, sizeof path, "%s/t1/play/auto_01_flight_setup.txt", g_dir);
    FILE *f = fopen(path, "rb");
    ASSERT(f != NULL);
    size_t n = fread(got, 1, sizeof got - 1u, f);
    fclose(f);
    got[n] = '\0';
    ASSERT(has_line(got, "setup 1"));
    ASSERT(has_line(got, "switch liftviewold virtual"));
    snprintf(path, sizeof path, "%s/t1/play/press_02_setup.txt", g_dir);
    f = fopen(path, "rb");
    ASSERT(f != NULL);
    fclose(f);
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    prepare();
    RUN_TEST(the_text_says_the_whole_setup);
    RUN_TEST(the_text_is_written_beside_a_file);
    GREATEST_MAIN_END();
}
