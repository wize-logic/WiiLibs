// SPDX-License-Identifier: MIT
// The GPU's flight recorder (xbox/gpu/nv2a_flight.h): the ring keeps the last draws and frames, a
// fault or a vertex goes to its draw, the dump's text, the faults held for the automatic sets (each
// kind once a take).
#define _POSIX_C_SOURCE 200809L // (mkdtemp)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "greatest.h"
#include "wl/platform/fault_note.h"
#include "wl/platform/host/fs_host.h"
#include "xbox/gpu/nv2a_flight.h"
#include "xbox/gpu/nv2a_geocheck.h"

static char g_dir[256];
static WlNv2aTexEntry g_tex, g_standin, g_target;
static uint32_t g_serial, g_frame, g_draws;

static void entries_init(void) {
    g_serial = g_frame = g_draws = 0;
    memset(&g_tex, 0, sizeof g_tex);
    g_tex.phys = 0x01234560u;
    g_tex.format_word = 0x0C << 8 | 0x29u; // (NV2A format 0x0C: DXT1)
    g_tex.hash = 0x1111222233334444ull;
    g_tex.width = g_tex.height = 256;
    g_tex.mipmaps = 9;
    memset(&g_standin, 0, sizeof g_standin); // (nv2a_gx.c's standin_bind: the guest's size left 0)
    g_standin.phys = 0x00456000u;
    g_standin.format_word = 0x06 << 8;
    memset(&g_target, 0, sizeof g_target);
    g_target.phys = 0x03000000u;
    g_target.width = g_target.height = 128;
    g_target.serial = 0x80000001u;
}

// `frames` frames of `per` draws each, serials from 1; the last draw of each frame with a stand-in
// at stage 1
static void play(unsigned frames, unsigned per) {
    unsigned f, d;

    for (f = 0; f < frames; f++) {
        for (d = 0; d < per; d++) {
            const WlNv2aTexEntry *e[4] = {&g_tex, d + 1 == per ? &g_standin : NULL, NULL,
                                          &g_target};

            g_serial++;
            g_draws++;
            wl_nv2a_flight_draw(g_serial, 5 /* triangles */, 3u * (d + 1u), 0xABCD0000u + g_serial,
                                0, 0, e, 0);
        }
        WlNv2aFlightFrameIn in = {g_frame, g_frame + 7u, g_draws, 0, 0, g_frame, 0, 0, 0};
        wl_nv2a_flight_frame(&in);
        g_frame++;
    }
}

TEST ring_keeps_the_last(void) {
    wl_nv2a_flight_start(16, false);
    ASSERT(wl_nv2a_flight_on);
    entries_init();
    play(4, 10); // 40 draws, 16 kept
    ASSERT_EQ(16u, wl_nv2a_flight_draws_kept());
    ASSERT_EQ(25u, wl_nv2a_flight_draw_at(0)->serial);
    ASSERT_EQ(40u, wl_nv2a_flight_draw_at(15)->serial);
    ASSERT_EQ(4u, wl_nv2a_flight_frames_kept());
    ASSERT_EQ(10u, wl_nv2a_flight_frame_at(3)->draws);
    ASSERT_EQ(10u, wl_nv2a_flight_frame_at(3)->kept);
    ASSERT_EQ(1u, wl_nv2a_flight_frame_at(3)->standin_draws);
    const WlNv2aFlightDraw *d = wl_nv2a_flight_draw_at(15);
    ASSERT_EQ(3u, (unsigned)d->frame);
    ASSERT_EQ(30u, (unsigned)d->count);
    ASSERT_EQ(0x01234560u | 0x0Cu << 26, d->tex[0]);
    ASSERT_EQ((uint16_t)(0x33334444u ^ 0x11112222u), d->hash[0]);
    ASSERT_EQ(0x2u | 0x80u, (unsigned)d->standins); // (stage 1 stood in, stage 3 a target)
    ASSERT_EQ(0u, d->tex[2]);
    wl_nv2a_flight_stop();
    ASSERT(!wl_nv2a_flight_on);
    PASS();
}

TEST faults_and_vertices_go_to_their_draw(void) {
    const WlNv2aTexEntry *none[4] = {NULL, NULL, NULL, NULL};

    wl_nv2a_flight_start(64, true);
    ASSERT(wl_fault_note_fn == wl_nv2a_flight_fault);
    // (before its record: the geometry check runs at the draw's beginning)
    wl_fault_note(WL_FAULT_GEOMETRY, WL_NV2A_GEO_FAR, 100, "far");
    wl_nv2a_flight_vertex(100, 10.0f, 20.0f);
    wl_nv2a_flight_vertex(100, 640.0f, -5.0f);
    wl_nv2a_flight_vertex(100, 1.0e9f, 300.0f); // (a shard's corner: clamped)
    wl_nv2a_flight_draw(100, 5, 3, 0, WL_NV2A_FLIGHT_APPROX, 7, none, 0);
    // (after it: the made vertices' check)
    wl_fault_note(WL_FAULT_GEOMETRY, WL_NV2A_GEO_MADE, 100, "made");
    wl_fault_note(WL_FAULT_TEXTURE, 0, 100, "texture");
    // (a fault without a draw: the frame's alone)
    wl_fault_note(WL_FAULT_GX_RULE, 3, 0, "rule");
    const WlNv2aFlightDraw *d = wl_nv2a_flight_draw_at(0);
    ASSERT_EQ((1u << WL_NV2A_GEO_FAR) | (1u << WL_NV2A_GEO_MADE), (unsigned)d->geo);
    ASSERT_EQ(1u, (unsigned)d->textures);
    ASSERT((d->flags & WL_NV2A_FLIGHT_BOX) != 0);
    ASSERT_EQ(3u, (unsigned)d->boxed);
    ASSERT_EQ(10, d->box[0]);
    ASSERT_EQ(-5, d->box[1]);
    ASSERT_EQ(32767, d->box[2]);
    ASSERT_EQ(300, d->box[3]);
    ASSERT_EQ(7u, (unsigned)d->why);
    // (a draw sampled by nothing: no box, no faults)
    wl_nv2a_flight_draw(101, 5, 3, 0, 0, 0, none, 0);
    ASSERT_EQ(0u, (unsigned)wl_nv2a_flight_draw_at(1)->geo);
    ASSERT_EQ(0u, wl_nv2a_flight_draw_at(1)->flags & WL_NV2A_FLIGHT_BOX);
    WlNv2aFlightFrameIn in = {0, 0, 2, 1, 0, 0, 0, 0, 0};
    wl_nv2a_flight_frame(&in);
    const WlNv2aFlightFrame *f = wl_nv2a_flight_frame_at(0);
    ASSERT_EQ(2u, (unsigned)f->faults[WL_FAULT_GEOMETRY]);
    ASSERT_EQ(1u, (unsigned)f->faults[WL_FAULT_TEXTURE]);
    ASSERT_EQ(1u, (unsigned)f->faults[WL_FAULT_GX_RULE]);
    // (the kinds held: far, made, the texture's, the rule's)
    ASSERT_EQ(4u, wl_nv2a_flight_faults_take(NULL, 0));
    wl_nv2a_flight_stop();
    PASS();
}

TEST faults_held_once_a_kind(void) {
    WlNv2aFlightFault f[4];
    uint32_t totals[WL_FAULT_SOURCES];

    wl_nv2a_flight_start(0, true); // (the recorder off, the faults held)
    ASSERT(!wl_nv2a_flight_on);
    ASSERT(wl_fault_note_fn != NULL);
    wl_fault_note(WL_FAULT_GEOMETRY, WL_NV2A_GEO_FAR, 55, "far");
    wl_fault_note(WL_FAULT_GEOMETRY, WL_NV2A_GEO_FAR, 56, "far");
    wl_fault_note(WL_FAULT_COHERENCY, 0, 0, "copy");
    ASSERT_EQ(2u, wl_nv2a_flight_faults_take(f, 4));
    ASSERT_EQ(WL_FAULT_GEOMETRY, f[0].source);
    ASSERT_EQ((unsigned)WL_NV2A_GEO_FAR, f[0].kind);
    ASSERT_EQ(55u, f[0].draw); // (the first)
    ASSERT_EQ(2u, f[0].count);
    ASSERT_STR_EQ("far", f[0].what);
    ASSERT_EQ(WL_FAULT_COHERENCY, f[1].source);
    ASSERT_EQ(3u * WL_NV2A_FLIGHT_KINDS, f[1].key);
    ASSERT_EQ(0u, wl_nv2a_flight_faults_take(f, 4)); // (let go)
    wl_fault_note(WL_FAULT_GX_RULE, 70, 0, "rule");  // (a kind past 63: folded)
    ASSERT_EQ(1u, wl_nv2a_flight_faults_take(f, 4));
    ASSERT(f[0].kind < WL_NV2A_FLIGHT_KINDS);
    wl_nv2a_flight_fault_totals(totals);
    ASSERT_EQ(2u, totals[WL_FAULT_GEOMETRY]);
    ASSERT_EQ(1u, totals[WL_FAULT_GX_RULE]);
    ASSERT_EQ(1u, totals[WL_FAULT_COHERENCY]);
    wl_nv2a_flight_stop();
    ASSERT(wl_fault_note_fn == NULL);
    wl_fault_note(WL_FAULT_GEOMETRY, 0, 0, "none listening"); // (no listener: nothing)
    PASS();
}

static char *read_file(const char *name) {
    char path[512];
    FILE *f;
    long n;
    char *text;

    snprintf(path, sizeof path, "%s/%s", g_dir, name);
    f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    text = calloc(1, (size_t)n + 1u);
    if (text != NULL && fread(text, 1, (size_t)n, f) != (size_t)n) {
        free(text);
        text = NULL;
    }
    fclose(f);
    if (text != NULL) {
        (void)remove(path);
    }
    return text;
}

TEST dump_at_the_frames_end(void) {
    const WlNv2aTexEntry *none[4] = {NULL, NULL, NULL, NULL};
    char *text;

    ASSERT(!wl_nv2a_flight_dump("sd:/off_flight.txt", "off")); // (off: none)
    wl_nv2a_flight_start(32, true);
    entries_init();
    wl_nv2a_flight_texture(WL_NV2A_FLIGHT_MADE, &g_tex);
    wl_nv2a_flight_standin(1, 0x00456000u, 0x06u << 8, 0x808080FFu);
    play(2, 5);
    wl_nv2a_flight_texture(WL_NV2A_FLIGHT_EVICT, &g_tex);
    wl_fault_note(WL_FAULT_GEOMETRY, WL_NV2A_GEO_FAR, 9999, "far");
    wl_nv2a_flight_draw(9999, 6, 4, 0x12345678u, WL_NV2A_FLIGHT_HIDDEN, 0, none, 0);
    ASSERT(wl_nv2a_flight_dump("sd:/press_01_flight.txt", "press_01"));
    ASSERT(wl_nv2a_flight_busy());
    ASSERT(!wl_nv2a_flight_dump("sd:/press_02_flight.txt", "press_02")); // (one at a time)
    ASSERT_EQ(0u, wl_nv2a_flight_dumps());
    play(1, 1); // (the frame's end: the dump begun, written here on the host)
    ASSERT(!wl_nv2a_flight_busy());
    ASSERT_EQ(1u, wl_nv2a_flight_dumps());
    text = read_file("press_01_flight.txt");
    ASSERT(text != NULL);
    ASSERT(strstr(text, "# flight press_01: 3 frames kept (0..2), 12 draws kept of 12 recorded") !=
           NULL);
    ASSERT(strstr(text, "F 0 gx 7 ") != NULL);
    ASSERT(strstr(text, "  T made 1234560/0c 256x256 hash 33334444") != NULL);
    ASSERT(strstr(text, "  T stand-in 0456000/06 4x4 rgba 808080ff (stage 1)") != NULL);
    ASSERT(strstr(text, "  T evicted 1234560/0c") != NULL);
    ASSERT(strstr(text, "  D 5 triangles 15 vsh abcd0005 psh 00000000 t0 1234560/0c#6666 t1 "
                        "0456000/06#0000 STANDIN t3 "
                        "3000000/00#0000 target\n") != NULL);
    ASSERT(strstr(text, "  D 9999 tri-strip 4 vsh 12345678 psh 00000000 HIDDEN GEOMETRY far\n") !=
           NULL);
    ASSERT(strstr(text, "faults: geometry 1, texture 0, GX rule 0, coherency 0") != NULL);
    ASSERT(strstr(text, "F 3 (open") != NULL);
    ASSERT(strstr(text, "# end\n") != NULL);
    // (the draws in the order drawn: frame 1's after frame 0's line, the stray draw in frame 2)
    ASSERT(strstr(text, "F 1 ") < strstr(text, "  D 6 "));
    ASSERT(strstr(text, "F 2 ") < strstr(text, "  D 9999 "));
    free(text);
    // (a second dump once the first is written)
    ASSERT(wl_nv2a_flight_dump("sd:/auto_01_flight.txt", "auto_01"));
    play(1, 1);
    text = read_file("auto_01_flight.txt");
    ASSERT(text != NULL);
    ASSERT(strstr(text, "# flight auto_01: 4 frames kept") != NULL);
    free(text);
    wl_nv2a_flight_stop();
    PASS();
}

TEST off_costs_nothing(void) {
    const WlNv2aTexEntry *none[4] = {NULL, NULL, NULL, NULL};

    wl_nv2a_flight_start(0, false);
    ASSERT(!wl_nv2a_flight_on);
    ASSERT_EQ(0u, (unsigned)wl_nv2a_flight_bytes());
    wl_nv2a_flight_draw(1, 5, 3, 0, 0, 0, none, 0);
    wl_nv2a_flight_vertex(1, 0.0f, 0.0f);
    ASSERT_EQ(0u, wl_nv2a_flight_draws_kept());
    ASSERT(wl_fault_note_fn == NULL);
    // (the default ring's memory: 488 KB)
    wl_nv2a_flight_start(WL_NV2A_FLIGHT_DRAWS, false);
    ASSERT_EQ(56u, (unsigned)sizeof(WlNv2aFlightDraw));
    ASSERT_EQ(16u, (unsigned)sizeof(WlNv2aFlightTex));
    ASSERT(wl_nv2a_flight_bytes() < 500u * 1024u);
    wl_nv2a_flight_stop();
    PASS();
}

SUITE(flight) {
    RUN_TEST(ring_keeps_the_last);
    RUN_TEST(faults_and_vertices_go_to_their_draw);
    RUN_TEST(faults_held_once_a_kind);
    RUN_TEST(dump_at_the_frames_end);
    RUN_TEST(off_costs_nothing);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    const char *base = getenv("TMPDIR");

    snprintf(g_dir, sizeof g_dir, "%s/wl_flight_XXXXXX", base != NULL ? base : "/tmp");
    if (mkdtemp(g_dir) == NULL) {
        perror("mkdtemp");
        return 2;
    }
    wl_host_fs_set_root(WL_DEVICE_SD, g_dir);
    if (wl_platform_fs_mount(WL_DEVICE_SD) != WL_OK) {
        return 2;
    }
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(flight);
    (void)rmdir(g_dir);
    GREATEST_MAIN_END();
}
