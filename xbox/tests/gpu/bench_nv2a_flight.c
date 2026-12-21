// SPDX-License-Identifier: MIT
// What the flight recorder costs a draw (xbox/gpu/nv2a_flight.h), counted under qemu (tools/qemu_icount.py --per):
// bench_nv2a_flight <frames of 500 draws> [off]: each draw with three textures bound, one in 64 with a geometry fault
// and three vertices boxed (as the geometry check's sampled draws), a frame's record every 500 draws.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xbox/gpu/nv2a_flight.h"

int main(int argc, char **argv) {
    unsigned frames = argc > 1 ? (unsigned)atoi(argv[1]) : 1u, f, d;
    bool off = argc > 2 && strcmp(argv[2], "off") == 0;
    static WlNv2aTexEntry tex[3];
    const WlNv2aTexEntry *entries[4] = {&tex[0], &tex[1], NULL, &tex[2]};
    uint32_t serial = 0, words[32];

    memset(tex, 0, sizeof tex);
    memset(words, 0x5A, sizeof words);
    for (d = 0; d < 3u; d++) {
        tex[d].phys = 0x01000000u + d * 0x10000u;
        tex[d].format_word = 0x0Cu << 8;
        tex[d].hash = 0x1234567890ull * (d + 1u);
        tex[d].width = tex[d].height = 256;
    }
    wl_nv2a_flight_start(off ? 0u : WL_NV2A_FLIGHT_DRAWS, !off);
    for (f = 0; f < frames; f++) {
        for (d = 0; d < 500u; d++) {
            serial++;
            if ((d & 63u) == 0) {
                wl_nv2a_flight_program(words, 32, 0);
                wl_fault_note(WL_FAULT_GEOMETRY, 12, serial, "far");
                wl_nv2a_flight_vertex(serial, 10.0f, 20.0f);
                wl_nv2a_flight_vertex(serial, 300.0f, 200.0f);
                wl_nv2a_flight_vertex(serial, 30.0f, 400.0f);
            }
            if (wl_nv2a_flight_on) { // (nv2a_gx.c's hook: the call behind the test)
                wl_nv2a_flight_draw(serial, 5, 300, 0xABCDu, 0, 0, entries, 0);
            }
        }
        WlNv2aFlightFrameIn in = {f, f, serial, 0, 0, 0, 0, 0, 0};
        wl_nv2a_flight_frame(&in);
        (void)wl_nv2a_flight_faults_take(NULL, 0);
    }
    printf("%u draws, %u kept\n", (unsigned)serial, wl_nv2a_flight_draws_kept());
    wl_nv2a_flight_stop();
    return 0;
}
