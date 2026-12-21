// SPDX-License-Identifier: MIT
// The list of the vertex programs a title draws with (devices.h, wl_xb_vsh_program_seen): a program that is not compiled
// ahead of time is appended once, in the text xbox/tools/xbox_vsh_codegen.c reads (a header word with the instruction
// count in the high half, four words an instruction), by the translation route and the Direct3D 8 replacement alike;
// one compiled ahead of time is not; a list read again keeps its programs. Synthetic programs.
#define _DEFAULT_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "wl/platform/host/fs_host.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/devices.h"

static const char PATH[] = "sd:/vshlist.inc";
static char g_dir[256];

static const uint32_t PROG_A[8] = {0x00000000u, 0x0020001Bu, 0x0836186Cu, 0x0000C800u,
                                   0x00000000u, 0x00EC001Bu, 0x0836186Cu, 0x08C00000u};
static const uint32_t PROG_B[4] = {0x00000000u, 0x00EC201Bu, 0x0836186Cu, 0x04C00000u};

static char *slurp(void) {
    WlPlatformFile *f = NULL;
    char *text = calloc(1, 8192);
    uint32_t got = 0;
    if (wl_platform_fs_open(PATH, WL_FILE_READ, &f) == WL_OK) {
        (void)wl_platform_fs_read_some_at(f, 0, text, 8191, &got);
        wl_platform_fs_close(f);
    }
    return text;
}

static unsigned entries(const char *text) {
    unsigned n = 0;
    for (const char *c = text; (c = strstr(c, "instructions, hash")) != NULL; c++) {
        n++;
    }
    return n;
}

TEST a_program_is_listed_once_in_the_codegen_text(void) {
    (void)wl_platform_fs_remove(PATH);
    wl_xb_gpu_set_program_list(PATH);
    wl_xb_vsh_program_seen(PROG_A, 2, false);
    wl_xb_vsh_program_seen(PROG_A, 2, false);
    wl_xb_vsh_program_seen(PROG_B, 1, true); // compiled ahead of time: not listed
    char *text = slurp();
    ASSERT_EQ(1u, entries(text));
    ASSERT(strstr(text, "/* 2 instructions, hash ") != NULL);
    ASSERT(strstr(text, "\t0x00022078,\n") != NULL);
    ASSERT(strstr(text, "\t0x00000000, 0x0020001B, 0x0836186C, 0x0000C800,\n") != NULL);
    ASSERT(strstr(text, "\t0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000,\n") != NULL);
    free(text);

    wl_xb_vsh_program_seen(PROG_B, 1, false);
    text = slurp();
    ASSERT_EQ(2u, entries(text));
    ASSERT(strstr(text, "\t0x00012078,\n") != NULL);
    free(text);

    // a new run reads the list: its programs are not added again
    wl_xb_gpu_set_program_list(PATH);
    wl_xb_vsh_program_seen(PROG_A, 2, false);
    wl_xb_vsh_program_seen(PROG_B, 1, false);
    text = slurp();
    ASSERT_EQ(2u, entries(text));
    free(text);
    wl_xb_gpu_set_program_list(NULL);
    (void)wl_platform_fs_remove(PATH);
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    const char *base = getenv("TMPDIR");
    snprintf(g_dir, sizeof g_dir, "%s/wlvl_XXXXXX", base != NULL ? base : "/tmp");
    if (mkdtemp(g_dir) == NULL) {
        return 2;
    }
    wl_host_fs_set_root(WL_DEVICE_SD, g_dir);
    wl_platform_fs_mount(WL_DEVICE_SD);
    RUN_TEST(a_program_is_listed_once_in_the_codegen_text);
    (void)remove(g_dir);
    GREATEST_MAIN_END();
}
