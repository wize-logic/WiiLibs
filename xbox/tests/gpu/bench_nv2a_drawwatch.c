// SPDX-License-Identifier: MIT
// What the draw watch costs (xbox/gpu/nv2a_drawwatch.h), counted under qemu (tools/qemu_icount.py --per):
// bench_nv2a_drawwatch <frames of 500 draws> [off|on|full] [made|model] [vertices]: each draw a batch of `vertices`
// (64 by default) perspective vertices through nv2a_gx.c's batch hook, made words or model-space words through the
// matrix, one in four a transform-unit draw by index instead (its 8 sampled positions through the matrix), a
// present every 500 draws (the frames compared). "on" is the default (sampled), "full" every vertex
// (wl_nv2a_drawwatch_every). Run it at two sizes and modes: the differences are the costs a vertex, a draw.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/endian.h"
#include "xbox/gpu/nv2a_drawwatch.h"

static uint32_t fw(float f) {
    uint32_t w;
    memcpy(&w, &f, 4);
    return w;
}

int main(int argc, char **argv) {
    unsigned frames = argc > 1 ? (unsigned)atoi(argv[1]) : 1u, f, d;
    bool off = argc > 2 && strcmp(argv[2], "off") == 0, full = argc > 2 && strcmp(argv[2], "full") == 0;
    bool model = argc > 3 && strcmp(argv[3], "model") == 0;
    unsigned verts = argc > 4 ? (unsigned)atoi(argv[4]) : 64u;
    static uint32_t words[512][8];
    static uint8_t arr[1024 * 12];
    static uint32_t idx[300];
    static const float m[3][4] = {{300, 0, 10, 320}, {0, -300, 5, 240}, {0, 0, -1, 0}};
    uint32_t serial = 0;

    verts = verts > 512u ? 512u : verts;
    for (unsigned v = 0; v < 512u; v++) {
        float w = 1.0f + (float)(v % 64u) * 0.01f;
        if (model) { // (model space: the matrix below makes them pixels at w 2)
            words[v][0] = fw((float)(v % 32u) * 0.1f);
            words[v][1] = fw((float)(v % 16u) * 0.1f);
            words[v][2] = fw(2.0f);
        } else {
            words[v][0] = fw((100.0f + (float)(v % 64u) * 3.0f) * w);
            words[v][1] = fw((50.0f + (float)(v % 7u) * 20.0f) * w);
            words[v][2] = fw(-w);
        }
    }
    for (unsigned i = 0; i < 1024u; i++) {
        wl_wr_be32(arr + i * 12u, fw((float)(i % 32u) * 0.1f));
        wl_wr_be32(arr + i * 12u + 4u, fw((float)(i / 32u) * 0.1f));
        wl_wr_be32(arr + i * 12u + 8u, fw(2.0f));
    }
    for (unsigned i = 0; i < 300u; i++) {
        idx[i] = (i * 7u) % 1024u;
    }
    wl_nv2a_drawwatch_every = full;
    wl_nv2a_drawwatch_start(!off);
    for (f = 0; f < frames; f++) {
        for (d = 0; d < 500u; d++) {
            serial++;
            if (wl_nv2a_drawwatch_on) { // (nv2a_gx.c's hooks: the calls behind the tests)
                wl_nv2a_drawwatch_draw(serial, 5, verts, 0x1000u + d, NULL, 640, 480);
            }
            if ((d & 3u) == 3u) {
                if (wl_nv2a_drawwatch_on) {
                    wl_nv2a_drawwatch_indexed(arr, idx, 0, 300, m, true);
                }
            } else {
                WL_NV2A_DRAWWATCH_BATCH(verts, words[v_], true, model ? m : NULL);
            }
        }
        if (wl_nv2a_drawwatch_on) {
            wl_nv2a_drawwatch_frame();
        }
    }
    WlNv2aDrawwatchCounts c;
    wl_nv2a_drawwatch_counts(&c);
    printf("%u draws, %u vertices made, %u model-space, %u sampled, %u not looked at, %u compared, %u faults\n",
           (unsigned)serial, (unsigned)c.made, (unsigned)c.model, (unsigned)c.sampled, (unsigned)c.unseen,
           (unsigned)c.compared,
           (unsigned)(c.faults[0] + c.faults[1] + c.faults[2] + c.faults[3]));
    wl_nv2a_drawwatch_start(false);
    return 0;
}
