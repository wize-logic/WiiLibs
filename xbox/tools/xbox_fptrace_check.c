// SPDX-License-Identifier: MIT
// The console's GPU arithmetic made again on the host (xbox/gpu/nv2a_fptrace.h): the parts of a run's trace,
// fptrace-NN-000.bin, -001.bin, ... in order, each sampled call run again with this build's code (the
// interpreter, or the title's compiled programs when a build of this tool links them: fptrace_check.py
// links them emulated as the Wii runs them), every component compared bit for bit.
//
//     xbox_fptrace_check [--lines N] part0 [part1 ...]
//
// Prints a line a routine: its calls, the components compared and how they differ (the same bits; 1 ulp; 2-15;
// 16-1023; far or of another sign; a NaN against a number; an infinity), the host's code for it (compiled,
// interpreted, missing: no function or form of that hash on the host); then the first N differences ("diff: ").
// Exit 0 when every component is the same, 1 when one differs, 2 for an unreadable trace.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xbox/gpu/nv2a_fptrace.h"

// a title's vertex programs compiled ahead of time, when a build of this tool links them (weak: WiiLibs' own
// build has none, and runs the interpreter)
extern const WlXboxVshNative *wl_xb_title_vsh_natives(unsigned long *count) __attribute__((weak));

static void report(void *user, const char *line) {
    (void)user;
    printf("diff: %s\n", line);
}

static unsigned char *read_file(const char *path, size_t *bytes) {
    FILE *f = fopen(path, "rb");
    unsigned char *data = NULL;
    long size;

    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) == 0 && (size = ftell(f)) >= 0 && fseek(f, 0, SEEK_SET) == 0) {
        data = malloc((size_t)size + 1u);
        if (data != NULL && fread(data, 1, (size_t)size, f) != (size_t)size) {
            free(data);
            data = NULL;
        }
        *bytes = (size_t)size;
    }
    fclose(f);
    return data;
}

int main(int argc, char **argv) {
    const WlXboxVshNative *natives = NULL;
    unsigned long native_count = 0, differ = 0;
    unsigned lines = 64, count;
    const WlNv2aFpcheckRoutine *routines;
    WlNv2aFpcheck *c;
    int first = 1, failed = 0;

    if (argc > 2 && strcmp(argv[1], "--lines") == 0) {
        lines = (unsigned)strtoul(argv[2], NULL, 10);
        first = 3;
    }
    if (first >= argc) {
        fprintf(stderr, "usage: %s [--lines N] fptrace-NN-000.bin [more parts in order]\n", argv[0]);
        return 2;
    }
    if (wl_xb_title_vsh_natives != NULL) {
        natives = wl_xb_title_vsh_natives(&native_count);
    }
    printf("host: %lu vertex programs compiled ahead of time%s\n", native_count,
           native_count != 0 ? "" : " (the interpreter for all)");
    // (the diff lines first, as the check meets them; the table after)
    c = wl_nv2a_fpcheck_create(natives, native_count, report, NULL, lines);
    if (c == NULL) {
        return 2;
    }
    for (int i = first; i < argc; i++) {
        size_t bytes = 0;
        unsigned char *data = read_file(argv[i], &bytes);

        if (data == NULL) {
            fprintf(stderr, "%s: cannot read\n", argv[i]);
            failed = 1;
            continue;
        }
        if (wl_nv2a_fpcheck_part(c, data, bytes) != WL_OK) {
            // (a part cut short: a run that ended while it was open; the records before the cut are checked)
            fprintf(stderr, "%s: not a trace, or cut short (the records before it checked)\n", argv[i]);
            failed = failed != 0 ? failed : (i + 1 < argc ? 1 : 0);
        }
        free(data);
    }
    routines = wl_nv2a_fpcheck_routines(c, &count);
    printf("records %lu, routines %u\n", wl_nv2a_fpcheck_records(c), count);
    printf("%-56s %8s %10s %10s %8s %8s %8s %8s %6s %6s  %s\n", "routine", "calls", "compared", "same", "1ulp",
           "2-15", "16-1023", "far", "nan", "inf", "host code (compiled/interpreted/missing)");
    for (unsigned i = 0; i < count; i++) {
        const WlNv2aFpcheckRoutine *r = &routines[i];

        printf("%-56s %8lu %10lu %10lu %8lu %8lu %8lu %8lu %6lu %6lu  %lu/%lu/%lu\n", r->name, r->calls, r->components,
               r->classes[WL_NV2A_FPCHECK_SAME], r->classes[WL_NV2A_FPCHECK_ULP1], r->classes[WL_NV2A_FPCHECK_ULP15],
               r->classes[WL_NV2A_FPCHECK_ULP1K], r->classes[WL_NV2A_FPCHECK_FAR], r->classes[WL_NV2A_FPCHECK_NAN],
               r->classes[WL_NV2A_FPCHECK_INF], r->native, r->interpreted, r->missing);
        differ += r->components - r->classes[WL_NV2A_FPCHECK_SAME];
    }
    printf("components that differ: %lu\n", differ);
    wl_nv2a_fpcheck_destroy(c);
    return failed != 0 ? 2 : differ != 0 ? 1 : 0;
}
