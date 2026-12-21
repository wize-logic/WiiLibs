// SPDX-License-Identifier: MIT
// The GX conformance cases (gxconf.h) on the console, as wl_gxconf.dol (and each suite's DOL: console_suites.cmake): a
// Homebrew Channel app that draws each case through the GX set-up nv2a_gx.c gives its draws, reads the EFB back,
// writes sd:/gxconf/console.bin (the argument out=<path> another file) and its log (sd:/gxconf/logs/log-NN.log: a line
// a case, "GXCONF DONE" at the end), then returns to the channel by itself. first=<i> and count=<n> run some of the
// cases. xbox/tools/gxconf_compare.py compares the file with the host's prediction (test_xbox_gxconf).
//
// A case that hangs costs only itself (gxxf once hung at its case 43 and its file was empty: libfat had written
// none of the cases flushed before, and nothing ended the hang):
//  - each case runs on its own (the suite's run of that one case into <out>.case), and its record is appended to the
//    file and synced to the card (fsync: libfat's sectors and the directory entry's size) before the next begins;
//  - a case whose drawing GX did not finish (wl_gx_sync's timeout: the record's WL_GXCONF_F_TIMEOUT) is followed by a
//    GPU reset (GX_AbortFrame, the shadow forgotten, a token drained), and the cases after it carry
//    WL_GXCONF_F_RESET;
//  - <out>.pending names the case being run (written before it, removed after its record): a run that froze the
//    console leaves it, and the next start adds that case to <out>.skip (a case's name a line) and passes over every
//    case named there. Delete <out>.skip to run them again;
//  - the suite's risky cases (WLT_GXCONF_SKIP, its DOL's compile definition: names, comma-separated) are passed over
//    unless the argument risky is given; skip=<names> passes over others.
// The argument sdgrowold writes the file through libfat alone (wl_platform_fs_grow_ahead_set(false), as the title
// folder's "sdgrowold": a tev.bin grown ahead did not land in its clusters from 0x280000 on).
// A case passed over has no record (the compare reads "NOT RUN"); its log line says why.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__wii__)
#include <ogc/gx.h>
#endif

#include "wl/base/endian.h"
#include "wl/platform/fs.h"
#include "wl/platform/mem.h"
#include "wl/platform/platform.h"
#include "xbox/tests/gpu/gxconf.h"

#define TAG "gxconf"
// the file a run writes unless out= says another (each suite's DOL names its own: console_suites.cmake)
#ifndef WLT_GXCONF_OUT
#define WLT_GXCONF_OUT "sd:/gxconf/console.bin"
#endif
// the suite's cases passed over unless the argument risky is given (names, comma-separated)
#ifndef WLT_GXCONF_SKIP
#define WLT_GXCONF_SKIP ""
#endif

#define HEAD_BYTES 32u   // the file's header (gxconf.h)
#define RECORD_HEAD 80u  // a case record's words before its runs
#define FLAGS_AT 60u     // the flags' word in a record
#define SKIP_TEXT 2048u  // the names passed over, as text

static struct {
    char out[WL_FS_PATH_MAX], part[WL_FS_PATH_MAX], pending[WL_FS_PATH_MAX], skipfile[WL_FS_PATH_MAX];
    char skip[SKIP_TEXT]; // ",name,name,": every case passed over
    bool risky;
    WlPlatformFile *file;
    uint8_t head[HEAD_BYTES];
    bool head_written, reset;
    unsigned resets, timeouts, written;
} g;

static void on_log(void *user, const char *line) {
    (void)user;
    if (strncmp(line, "GXCONF DONE", 11) == 0) {
        return; // (a run of one case: the run's own DONE line is run_all's)
    }
    WL_LOG_I(TAG, "%s", line);
}

static void finish(uint32_t colour) {
    uint64_t until = wl_platform_time_ms() + 3000u;

    wl_platform_log_flush();
    while (wl_platform_time_ms() < until && wl_platform_system_events() == 0u) {
        if (wl_gx_ready()) {
            wl_gx_begin_frame(colour);
            wl_gx_end_frame();
        }
    }
    wl_platform_log_flush();
    wl_platform_exit(WL_EXIT_LOADER);
}

// ---- the names passed over --------------------------------------------------------------------------------------

static void skip_add(const char *names) {
    size_t at = strlen(g.skip);
    const char *s = names;

    if (at == 0u) {
        g.skip[at++] = ',';
        g.skip[at] = '\0';
    }
    while (*s != '\0') {
        size_t n = strcspn(s, ",\r\n \t");

        if (n != 0u && at + n + 2u < sizeof g.skip) {
            memcpy(g.skip + at, s, n);
            at += n;
            g.skip[at++] = ',';
            g.skip[at] = '\0';
        }
        s += n;
        s += strspn(s, ",\r\n \t");
    }
}

static bool skipped(const char *name) {
    char key[48];

    snprintf(key, sizeof key, ",%s,", name);
    return strstr(g.skip, key) != NULL;
}

// a whole small file into buf (NUL-terminated); false: none
static bool read_small(const char *path, char *buf, uint32_t cap) {
    WlPlatformFile *f;
    uint64_t size;
    bool ok;

    if (wl_platform_fs_open(path, WL_FILE_READ, &f) != WL_OK) {
        return false;
    }
    size = wl_platform_fs_size(f);
    if (size >= cap) {
        size = cap - 1u;
    }
    ok = wl_platform_fs_read_at(f, 0, buf, (uint32_t)size) == WL_OK;
    wl_platform_fs_close(f);
    buf[ok ? size : 0u] = '\0';
    return ok;
}

// `text` as the whole of `path`, on the card when this returns true
static bool write_small(const char *path, const char *text) {
    WlPlatformFile *f;
    bool ok;

    if (wl_platform_fs_open(path, WL_FILE_WRITE_NEW, &f) != WL_OK) {
        return false;
    }
    ok = wl_platform_fs_write(f, text, (uint32_t)strlen(text)) == WL_OK && wl_platform_fs_flush(f) == WL_OK;
    wl_platform_fs_close(f);
    return ok;
}

// the case an earlier run was in when it stopped (its .pending) added to .skip; then .skip, the suite's risky cases
// and skip= read
static void skip_setup(const char *arg) {
    static char text[SKIP_TEXT];
    char line[96];

    if (read_small(g.pending, line, sizeof line)) {
        unsigned index = 0;
        char name[40] = "";

        if (sscanf(line, "%u %39s", &index, name) == 2) {
            size_t n;

            WL_LOG_W(TAG, "GXCONF case %u %s was being run when the last run stopped (the console froze, or was "
                          "switched off): passed over from now on (%s; delete it to run the case again)",
                     index, name, g.skipfile);
            if (!read_small(g.skipfile, text, sizeof text)) {
                text[0] = '\0';
            }
            n = strlen(text);
            if (n + strlen(name) + 2u < sizeof text) {
                snprintf(text + n, sizeof text - n, "%s%s\n", n != 0u && text[n - 1u] != '\n' ? "\n" : "", name);
            }
            if (!write_small(g.skipfile, text)) {
                WL_LOG_E(TAG, "GXCONF cannot write %s", g.skipfile);
            }
        }
        (void)wl_platform_fs_remove(g.pending);
    }
    g.skip[0] = '\0';
    if (read_small(g.skipfile, text, sizeof text)) {
        skip_add(text);
    }
    if (!g.risky) {
        skip_add(WLT_GXCONF_SKIP);
    }
    if (arg != NULL) {
        skip_add(arg);
    }
}

// ---- a case, on its own ------------------------------------------------------------------------------------------

// the GPU reset after a case GX did not finish: the PI's FIFO reset, the shadow forgotten (everything sent again),
// a token drained (the hang watcher then finds no work outstanding)
static void gpu_reset(unsigned index, const char *name) {
    bool drained;

#if defined(__wii__)
    GX_AbortFrame();
#endif
    wl_gx_invalidate_shadow();
    drained = wl_gx_sync();
    g.resets++;
    g.reset = true;
    WL_LOG_E(TAG, "GXCONF case %u %s: GX did not finish its drawing: the GPU reset (%s); the cases after it carry "
                  "the reset's flag",
             index, name, drained ? "a token drained after it" : "NOT EVEN A TOKEN after it: the run may stop");
    wl_platform_log_flush();
}

// the case's file (<out>.case: a header, its record, "END ") appended to the run's file and synced to the card
static bool append_case(unsigned index, const char *name, bool after_reset) {
    WlPlatformFile *f;
    uint8_t *bytes = NULL;
    uint64_t size;
    uint32_t n, flags;
    bool ok;

    if (wl_platform_fs_open(g.part, WL_FILE_READ, &f) != WL_OK) {
        WL_LOG_E(TAG, "GXCONF case %u %s: its file %s is missing", index, name, g.part);
        return false;
    }
    size = wl_platform_fs_size(f);
    n = (uint32_t)size;
    ok = size >= HEAD_BYTES + RECORD_HEAD + 8u && size < (64u << 20) && (bytes = malloc(n)) != NULL &&
         wl_platform_fs_read_at(f, 0, bytes, n) == WL_OK;
    wl_platform_fs_close(f);
    ok = ok && memcmp(bytes, "GXCF", 4) == 0 && memcmp(bytes + HEAD_BYTES, "CASE", 4) == 0 &&
         memcmp(bytes + n - 8u, "END ", 4) == 0 && wl_rd_be32(bytes + n - 4u) == 1u;
    if (!ok) {
        WL_LOG_E(TAG, "GXCONF case %u %s: its file %s is not one whole case (%u bytes)", index, name, g.part,
                 (unsigned)size);
        free(bytes);
        return false;
    }
    flags = wl_rd_be32(bytes + HEAD_BYTES + FLAGS_AT);
    if ((flags & WL_GXCONF_F_TIMEOUT) != 0u) {
        g.timeouts++;
    }
    if (after_reset) {
        wl_wr_be32(bytes + HEAD_BYTES + FLAGS_AT, flags | WL_GXCONF_F_RESET);
    }
    if (!g.head_written) {
        memcpy(g.head, bytes, HEAD_BYTES);
        ok = wl_platform_fs_write(g.file, g.head, HEAD_BYTES) == WL_OK;
        g.head_written = true;
    }
    ok = ok && wl_platform_fs_write(g.file, bytes + HEAD_BYTES, n - HEAD_BYTES - 8u) == WL_OK &&
         wl_platform_fs_flush(g.file) == WL_OK;
    free(bytes);
    if (!ok) {
        WL_LOG_E(TAG, "GXCONF case %u %s: not written to %s", index, name, g.out);
    }
    return ok;
}

// one case: marked pending, run into its own file, appended, unmarked; the GPU reset when GX did not finish it.
// False: the run's file cannot be written (the run stops).
static bool run_case(unsigned index) {
    const char *name = wlt_gxconf_name(index);
    WlGxStats before, after;
    bool after_reset = g.reset; // (the GPU reset after an earlier case: this one's record says so)
    char mark[96];
    int ran;

    if (skipped(name)) {
        WL_LOG_W(TAG, "GXCONF case %u %s: passed over (%s, the suite's risky cases or skip=)", index, name,
                 g.skipfile);
        return true;
    }
    snprintf(mark, sizeof mark, "%u %s\n", index, name);
    if (!write_small(g.pending, mark)) {
        WL_LOG_W(TAG, "GXCONF cannot write %s: a freeze in case %u would not be passed over next time", g.pending,
                 index);
    }
    wl_gx_stats(&before);
    ran = wlt_gxconf_run(g.part, WL_GXCONF_CONSOLE, index, 1, on_log, NULL);
    wl_gx_stats(&after);
    if (after.gpu_timeouts != before.gpu_timeouts) {
        gpu_reset(index, name);
    }
    if (ran != 1 || !append_case(index, name, after_reset)) {
        WL_LOG_E(TAG, "GXCONF case %u %s: no record (the suite's run returned %d)", index, name, ran);
    } else {
        g.written++;
    }
    (void)wl_platform_fs_remove(g.pending); // (the case came back: whatever it did, it did not freeze the console)
    wl_platform_log_flush();                // (its lines on the card with its record)
    return ran >= 0;
}

// The run: a header for a file of no cases (a run of none: the suite's own header), then each case
static int run_all(unsigned first, unsigned count) {
    uint8_t end[8];
    unsigned i, total = wlt_gxconf_count();
    bool ok = true;

    if (wl_platform_fs_open(g.out, WL_FILE_WRITE_NEW, &g.file) != WL_OK) {
        WL_LOG_E(TAG, "GXCONF cannot write %s", g.out);
        return -1;
    }
    for (i = first; i < total && i - first < count && ok; i++) {
        ok = run_case(i);
        if ((wl_platform_system_events() & WL_SYS_POWER) != 0u) {
            WL_LOG_W(TAG, "GXCONF the power button: the run ends after case %u", i);
            break;
        }
    }
    if (!g.head_written && wlt_gxconf_run(g.part, WL_GXCONF_CONSOLE, 0, 0, NULL, NULL) == 0) {
        // (no case written: the suite's header from a run of none)
        WlPlatformFile *f;

        if (wl_platform_fs_open(g.part, WL_FILE_READ, &f) == WL_OK) {
            if (wl_platform_fs_read_at(f, 0, g.head, HEAD_BYTES) == WL_OK &&
                wl_platform_fs_write(g.file, g.head, HEAD_BYTES) == WL_OK) {
                g.head_written = true;
            }
            wl_platform_fs_close(f);
        }
    }
    (void)wl_platform_fs_remove(g.part);
    wl_wr_be32(end, 0x454E4420u); // "END "
    wl_wr_be32(end + 4, g.written);
    ok = ok && g.head_written && wl_platform_fs_write(g.file, end, 8) == WL_OK && wl_platform_fs_flush(g.file) == WL_OK;
    wl_platform_fs_close(g.file);
    g.file = NULL;
    WL_LOG_I(TAG, "GXCONF DONE %u cases written, %u GPU timeouts, %u GPU resets%s", g.written, g.timeouts, g.resets,
             ok ? "" : ", THE FILE NOT WHOLE");
    return ok ? (int)g.written : -1;
}

int main(int argc, char **argv) {
    const char *out = WLT_GXCONF_OUT, *skip_arg = NULL;
    unsigned first = 0, count = 0xFFFFu;
    WlMemConfig mcfg;
    WlVideoInfo info;
    int i, cases;

    wl_platform_system_init();
    (void)wl_platform_fs_mount(WL_DEVICE_SD);
    (void)wl_platform_fs_mkdir("sd:/gxconf");
    wl_platform_log_init("sd:/gxconf/logs");
    wl_platform_crash_report_install();
    for (i = 1; i < argc; i++) {
        if (strncmp(argv[i], "out=", 4) == 0) {
            out = argv[i] + 4;
        } else if (strncmp(argv[i], "first=", 6) == 0) {
            first = (unsigned)strtoul(argv[i] + 6, NULL, 10);
        } else if (strncmp(argv[i], "count=", 6) == 0) {
            count = (unsigned)strtoul(argv[i] + 6, NULL, 10);
        } else if (strncmp(argv[i], "skip=", 5) == 0) {
            skip_arg = argv[i] + 5;
        } else if (strcmp(argv[i], "risky") == 0) {
            g.risky = true;
        } else if (strcmp(argv[i], "sdgrowold") == 0) {
            wl_platform_fs_grow_ahead_set(false);
        }
    }
    snprintf(g.out, sizeof g.out, "%s", out);
    snprintf(g.part, sizeof g.part, "%s.case", out);
    snprintf(g.pending, sizeof g.pending, "%s.pending", out);
    snprintf(g.skipfile, sizeof g.skipfile, "%s.skip", out);
    skip_setup(skip_arg);
    WL_LOG_I(TAG, "GXCONF START %u cases, out %s, first %u count %u, passed over: %s, grown ahead: %s",
             wlt_gxconf_count(), out, first, count, g.skip[0] != '\0' && g.skip[1] != '\0' ? g.skip : "none",
             wl_platform_fs_grow_ahead() ? "yes" : "no (sdgrowold)");
    wl_mem_config_default(&mcfg);
    mcfg.frame_arena_size = 0;
    mcfg.scene_stack_size = 0;
    mcfg.claim[WL_MEM1] = WL_MEM_CLAIM_NEEDED;
    mcfg.claim[WL_MEM2] = WL_MEM_CLAIM_NEEDED;
    if (wl_mem_init(&mcfg) != WL_OK || wl_platform_video_init() != WL_OK || wl_gx_init() != WL_OK) {
        WL_LOG_E(TAG, "GXCONF FAIL: memory, video or GX did not start");
        finish(0xB02020FFu);
        return 1;
    }
    wl_platform_video_info(&info);
    WL_LOG_I(TAG, "GXCONF video %ux%u (xfb %u lines)", (unsigned)info.fb_width, (unsigned)info.efb_height,
             (unsigned)info.xfb_height);
    cases = run_all(first, count);
    if (cases < 0) {
        WL_LOG_E(TAG, "GXCONF FAIL: the run stopped");
        finish(0xB02020FFu);
        return 1;
    }
    finish(0x109030FFu);
    return 0;
}
