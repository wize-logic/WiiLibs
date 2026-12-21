// SPDX-License-Identifier: MIT
// xbox_nv2a_stencil: the stencil oracle over NV2A captures (xbox/tests/gpu/nv2a_stencil_oracle.h).
//   xbox_nv2a_stencil [--draws N] CAPTURE...
// For each capture: its draws replayed through the GX path as it is and through the reference
// (the GX path with no stencil and the reference model's stencil test at each pixel), and the
// pixels each draw wrote compared; a line for the capture, and its N draws that differ most
// (--draws, 10 by default; 0 none). At the end, the census: every stencil state the captures'
// draws use, by draw count, as a Markdown table (the model's pixels tested, failed by the test and
// changed by an operation; the pixels the GX path wrote that the reference's stencil test failed,
// its depth test failed, or that never reached its stencil test; the pixels the reference alone
// wrote; with the stencil ignored, the pixels written that the reference did not write and the
// reverse: what the state's test changes in the picture).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../tests/gpu/nv2a_stencil_oracle.h"

static uint8_t *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    uint8_t *data = NULL;
    long n;

    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) > 0 && fseek(f, 0, SEEK_SET) == 0) {
        data = malloc((size_t)n);
        if (data != NULL && fread(data, 1, (size_t)n, f) != (size_t)n) {
            free(data);
            data = NULL;
        }
        *size = (size_t)n;
    }
    fclose(f);
    return data;
}

static uint32_t differing(const WlNv2aStencilDraw *d) {
    return (d->gx_written - d->both) + d->ref_only;
}

static int by_difference(const void *a, const void *b) {
    uint32_t x = differing(a), y = differing(b);

    return x < y ? 1 : x > y ? -1 : 0;
}

static int by_draws(const void *a, const void *b) {
    const WlNv2aStencilRow *x = a, *y = b;

    return x->draws < y->draws ? 1 : x->draws > y->draws ? -1 : 0;
}

int main(int argc, char **argv) {
    static WlNv2aStencilOracle o;
    unsigned shown = 10, i;
    uint64_t all_draws = 0;
    int first = 1;

    if (argc > 2 && strcmp(argv[1], "--draws") == 0) {
        shown = (unsigned)strtoul(argv[2], NULL, 10);
        first = 3;
    }
    if (first >= argc) {
        fprintf(stderr, "usage: xbox_nv2a_stencil [--draws N] CAPTURE...\n");
        return 2;
    }
    wl_nv2a_stencil_oracle_init(&o);
    for (int a = first; a < argc; a++) {
        size_t size = 0;
        uint8_t *data = read_file(argv[a], &size);
        WlResult res;
        uint64_t gx = 0, both = 0, st = 0, dp = 0, un = 0, ro = 0, ia = 0, im = 0;
        uint32_t stencil_draws = 0, diff_draws = 0, d;
        WlNv2aStencilDraw *sorted;

        if (data == NULL) {
            fprintf(stderr, "%s: cannot read\n", argv[a]);
            return 1;
        }
        res = wl_nv2a_stencil_oracle_run(&o, data, size);
        free(data);
        if (res != WL_OK) {
            fprintf(stderr, "%s: %s\n", argv[a], wl_result_name(res));
            return 1;
        }
        for (d = 0; d < o.draw_count; d++) {
            const WlNv2aStencilDraw *dr = &o.draws[d];

            gx += dr->gx_written;
            both += dr->both;
            st += dr->gx_stencil;
            dp += dr->gx_depth;
            un += dr->gx_unreached;
            ro += dr->ref_only;
            ia += dr->ignored_alone;
            im += dr->ignored_missing;
            stencil_draws += dr->row != 0xFFFFu && o.rows[dr->row].key.s.enable;
            diff_draws += differing(dr) != 0;
        }
        all_draws += o.draw_count;
        printf("%s: %u draws (%u with the stencil test; the GX path: %u ignored, %u skipped, %u lifts), %u differ; pixels: GX "
               "%llu, both %llu, GX alone %llu (the reference's stencil failed %llu, depth failed %llu, not reached "
               "%llu), the reference alone %llu; the stencil ignored: %llu extra, %llu missing; %llu stencil tests "
               "unresolved\n",
               argv[a], (unsigned)o.draw_count, (unsigned)stencil_draws, (unsigned)o.gx_stencil_ignored,
               (unsigned)o.gx_stencil_skipped, (unsigned)o.gx_stencil_lifts, (unsigned)diff_draws, (unsigned long long)gx,
               (unsigned long long)both, (unsigned long long)(gx - both), (unsigned long long)st,
               (unsigned long long)dp, (unsigned long long)un, (unsigned long long)ro, (unsigned long long)ia,
               (unsigned long long)im, (unsigned long long)o.early_unresolved);
        sorted = malloc((size_t)o.draw_count * sizeof *sorted + 1u);
        if (sorted != NULL && shown != 0) {
            memcpy(sorted, o.draws, (size_t)o.draw_count * sizeof *sorted);
            qsort(sorted, o.draw_count, sizeof *sorted, by_difference);
            for (d = 0; d < o.draw_count && d < shown && differing(&sorted[d]) != 0; d++) {
                const WlNv2aStencilDraw *dr = &sorted[d];
                char name[160] = "?";

                if (dr->row != 0xFFFFu) {
                    wl_nv2a_stencil_key_name(&o.rows[dr->row].key, name, sizeof name);
                }
                printf("  draw %u [%s]: GX %u, reference %u, both %u; GX alone: stencil %u, depth %u, not reached %u; "
                       "reference alone %u; the model tested %u, failed %u, changed %u\n",
                       (unsigned)dr->index, name, (unsigned)dr->gx_written, (unsigned)dr->ref_written,
                       (unsigned)dr->both, (unsigned)dr->gx_stencil, (unsigned)dr->gx_depth,
                       (unsigned)dr->gx_unreached, (unsigned)dr->ref_only, (unsigned)dr->tested,
                       (unsigned)dr->failed, (unsigned)dr->changed);
            }
        }
        free(sorted);
        fflush(stdout);
    }
    qsort(o.rows, o.row_count, sizeof o.rows[0], by_draws);
    printf("\n%u captures, %llu draws, %u stencil states%s\n\n", (unsigned)o.captures, (unsigned long long)all_draws,
           o.row_count, o.rows_full != 0 ? " (more: some draws not counted)" : "");
    printf("| draws | share | captures | state | tested | failed | changed | ignored: extra | ignored: missing | "
           "draws it changes | GX written | GX alone: stencil | depth | not reached | reference alone | GX draws differing |\n");
    printf("|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|\n");
    for (i = 0; i < o.row_count; i++) {
        const WlNv2aStencilRow *r = &o.rows[i];
        char name[160];

        wl_nv2a_stencil_key_name(&r->key, name, sizeof name);
        printf("| %u | %.1f%% | %u | %s | %llu | %llu | %llu | %llu | %llu | %u | %llu | %llu | %llu | %llu | %llu | %u |\n",
               (unsigned)r->draws, all_draws != 0 ? 100.0 * r->draws / (double)all_draws : 0.0, (unsigned)r->captures,
               name, (unsigned long long)r->tested, (unsigned long long)r->failed, (unsigned long long)r->changed,
               (unsigned long long)r->ignored_alone, (unsigned long long)r->ignored_missing, (unsigned)r->ignored_draws,
               (unsigned long long)r->gx_written, (unsigned long long)r->gx_stencil,
               (unsigned long long)r->gx_depth, (unsigned long long)r->gx_unreached,
               (unsigned long long)r->ref_only, (unsigned)r->differing_draws);
    }
    wl_nv2a_stencil_oracle_free(&o);
    return 0;
}
