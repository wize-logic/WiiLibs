// SPDX-License-Identifier: MIT
// A main for a recompiled title that needs nothing of its own (wl_xboxrt_main): on the host the
// title's folder (and optionally the hard disk's folder) as arguments, on the Wii
// sd:/xbox/<WL_XB_TITLE_NAME> (a compile definition, "title" by default).
#define _DEFAULT_SOURCE
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/net_stream.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/boot.h"
#include "xbox/runtime/runopts.h"

#if !defined(__wii__)
#include "wl/platform/host/fs_host.h"
#endif

#ifndef WL_XB_TITLE_NAME
#define WL_XB_TITLE_NAME "title"
#endif

#if !defined(__wii__)
// A host path as a platform path: the card's root is the file system's root.
static void platform_path(const char *host, char *out, size_t cap) {
    char abs[PATH_MAX];
    if (realpath(host, abs) == NULL && snprintf(abs, sizeof abs, "%s", host) >= (int)sizeof abs) {
        fprintf(stderr, "path too long: %s\n", host);
    }
    if (snprintf(out, cap, "sd:/%s", abs[0] == '/' ? abs + 1 : abs) >= (int)cap) {
        fprintf(stderr, "path too long: %s\n", abs);
    }
}
#endif

__attribute__((weak)) void wl_xb_title_setup(WlXbTitleConfig *cfg) {
    (void)cfg;
}

int main(int argc, char **argv) {
    WlXbTitleConfig cfg;
    wl_xb_title_config_default(&cfg);
    cfg.name = WL_XB_TITLE_NAME;
#if defined(__wii__)
    cfg.title_dir = "sd:/xbox/" WL_XB_TITLE_NAME;
    cfg.program_path = argc > 0 && argv != NULL ? argv[0] : NULL; // (its MEM2 code beside it: boot.h)
    // a loader's arguments (wiiload <dol> play=... switch=... net=...): runopts.h
    cfg.arg_count = argc > 1 ? argc - 1 : 0;
    cfg.args = argc > 1 ? argv + 1 : NULL;
#else
    static char title[512], data[512];
    if (argc < 2) {
        fprintf(stderr, "usage: %s <title folder with default.xbe> [hard disk folder] [option=value ...]\n", argv[0]);
        return 2;
    }
    wl_host_fs_set_root(WL_DEVICE_SD, "/");
    platform_path(argv[1], title, sizeof title);
    cfg.title_dir = title;
    int first_option = 2;
    if (argc >= 3 && !wl_xb_run_option_is(argv[2])) {
        platform_path(argv[2], data, sizeof data);
        cfg.data_dir = data;
        first_option = 3;
    }
    // the hard disk's folder is this run's alone (boot.h, wl_xb_hdd_lock): a second run on it
    // would write the files this one reads its dropped pages back from
    {
        char hdd[PATH_MAX];
        snprintf(hdd, sizeof hdd, "%s%s", first_option == 3 ? argv[2] : argv[1], first_option == 3 ? "" : "/hdd");
        int fd = -1;
        const char *held = getenv("WL_XB_HDD_LOCKED"); // the harness that started the run holds it for us
        if ((held == NULL || strcmp(held, "1") != 0) && wl_xb_hdd_lock(hdd, &fd) == WL_ERR_DENIED) {
            fprintf(stderr, "the hard disk folder %s is in use by another run: two runs on one folder write each "
                            "other's swap file, savegame.bin and cache slots (give each run its own copy)\n", hdd);
            return 2;
        }
        (void)fd; // (held to the end of the process)
    }
    // options as on the Wii's command line (runopts.h: play=, switch=, file=, net=, run=)
    cfg.arg_count = argc > first_option ? argc - first_option : 0;
    cfg.args = argc > first_option ? argv + first_option : NULL;
    if (getenv("WL_XB_TRACE") != NULL) {
        cfg.trace_kernel_calls = true;
    }
    {
        const char *det = getenv("WL_XB_DETERMINISTIC");
        if (det != NULL && det[0] != '\0' && strcmp(det, "0") != 0) {
            cfg.deterministic = true; // thread.h's deterministic mode
        }
    }
#endif
    wl_xb_title_setup(&cfg);
#if !defined(__wii__)
    // the play harness from the environment (play.h): WL_XB_PLAY=script:<host path>|bot:<n>|look:<n>,
    // WL_XB_PLAY_OUT=<host folder> for its screenshots; or the capture bench (bench.h):
    // WL_XB_PLAY="replay:<host path> [runs]"
    static char play[600], play_out[512];
    const char *env = getenv("WL_XB_PLAY");
    if (env != NULL && env[0] != '\0') {
        if (strncmp(env, "script:", 7) == 0) {
            char path[512];
            platform_path(env + 7, path, sizeof path);
            snprintf(play, sizeof play, "script:%s", path);
        } else if (strncmp(env, "replay:", 7) == 0) {
            char host[512], path[512];
            snprintf(host, sizeof host, "%s", env + 7);
            const char *runs = "";
            char *space = strrchr(host, ' ');
            if (space != NULL && space[1] != '\0' && strspn(space + 1, "0123456789") == strlen(space + 1)) {
                runs = env + 7 + (space - host);
                *space = '\0';
            }
            platform_path(host, path, sizeof path);
            snprintf(play, sizeof play, "replay:%s%s", path, runs);
        } else {
            snprintf(play, sizeof play, "%s", env);
        }
        cfg.play = play;
    }
    env = getenv("WL_XB_PLAY_OUT");
    if (env != NULL && env[0] != '\0') {
        platform_path(env, play_out, sizeof play_out);
        cfg.play_out = play_out;
    }
#endif
    int code = wl_xb_boot_run(&cfg);
#if defined(__wii__)
    // the title has left (or never started): wound down, the log and the card closed, then back
    // to the loader, or off where nothing loaded us (Dolphin booting the DOL itself)
    WL_LOG_I("xbmain", "the title left with %d", code);
    wl_platform_exit(WL_EXIT_LOADER);
#else
    wl_net_stream_close(3000); // (the Wii's exit does this in a shutdown hook)
    return code < 0 ? 1 : code;
#endif
}
