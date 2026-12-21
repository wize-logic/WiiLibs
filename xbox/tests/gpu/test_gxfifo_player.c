// SPDX-License-Identifier: MIT
// The GX recording's player (xbox/tools/gxfifo_player.h) on a recording made by gx_record.h's recorder from synthetic
// FIFO bytes: a red triangle drawn through the transform unit (position matrix 0, an orthographic projection over
// 640 x 480, a viewport over it), its colour from the vertex through a one-stage TEV, then the console picture's copy
// (an RGBA8 EFB copy to the 'B' band). The player's picture is the copy as it made it: red inside the triangle, the
// clear colour outside; against a console picture of the same bytes it is identical, against a black one the
// triangle's pixels differ. What the console's player sends GX for it (gxfifo_stream.h) draws the same.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "wl/platform/gx_record.h"
#include "xbox/tools/gxfifo_player.h"
#include "xbox/tools/gxfifo_stream.h"

#define BAND 0x00100000u

static uint8_t g_b[4096];
static uint32_t g_n;
static uint8_t *g_file;
static uint32_t g_file_n;

static void put8(uint32_t v) {
    g_b[g_n++] = (uint8_t)v;
}
static void put16(uint32_t v) {
    put8(v >> 8);
    put8(v);
}
static void put32(uint32_t v) {
    put16(v >> 16);
    put16(v);
}
static void putf(float f) {
    uint32_t v;
    memcpy(&v, &f, 4);
    put32(v);
}
static void bp(uint32_t reg, uint32_t v) {
    put8(0x61);
    put32(reg << 24 | (v & 0xFFFFFFu));
}
static void cp(uint32_t reg, uint32_t v) {
    put8(0x08);
    put8(reg);
    put32(v);
}
static void xf(uint32_t address, uint32_t v) {
    put8(0x10);
    put32(address);
    put32(v);
}
static void xff(uint32_t address, float f) {
    uint32_t v;
    memcpy(&v, &f, 4);
    xf(address, v);
}

// main memory as the recorder reads it: g_mem's bytes below its size, zeros above
static uint8_t g_mem[0x8000];

static bool mem_read(void *user, uint32_t address, void *dst, uint32_t bytes) {
    (void)user;
    memset(dst, 0, bytes);
    if (address < sizeof g_mem) {
        uint32_t n = bytes < sizeof g_mem - address ? bytes : (uint32_t)sizeof g_mem - address;
        memcpy(dst, g_mem + address, n);
    }
    return true;
}

static WlResult file_write(void *user, const void *data, uint32_t bytes) {
    (void)user;
    g_file = realloc(g_file, g_file_n + bytes);
    memcpy(g_file + g_file_n, data, bytes);
    g_file_n += bytes;
    return WL_OK;
}

static void state(void) {
    unsigned k;

    cp(0x50, 1u << 9 | 1u << 13); // POS, CLR0 direct
    cp(0x60, 0);
    cp(0x70, 1u | 4u << 1 | 5u << 14 | 1u << 30); // XYZ f32, RGBA8888
    cp(0x80, 1u << 31);
    cp(0x90, 0);
    xf(0x1008, 1);
    xf(0x1009, 1);
    xf(0x103F, 0);
    xf(0x100E, 1); // (colour 0 from the vertex, unlit)
    xf(0x1010, 1);
    xf(0x1018, 0);
    for (k = 0; k < 12u; k++) {
        xff(k, k % 5u == 0u ? 1.0f : 0.0f); // (matrix 0: the identity, three rows of four)
    }
    xff(0x1020, 2.0f / 640.0f);
    xff(0x1021, -1.0f);
    xff(0x1022, -2.0f / 480.0f);
    xff(0x1023, 1.0f);
    xff(0x1024, 0.0f);
    xff(0x1025, -0.5f);
    xf(0x1026, 1); // (orthographic)
    xff(0x101A, 320.0f);
    xff(0x101B, -240.0f);
    xff(0x101C, 16777215.0f);
    xff(0x101D, 320.0f + 342.0f);
    xff(0x101E, 240.0f + 342.0f);
    xff(0x101F, 16777215.0f);
    bp(0x00, 1u << 4); // one channel, one stage
    bp(0x28, 0);       // stage 0: no texture, colour 0
    bp(0xC0, 10u | 15u << 4 | 15u << 8 | 15u << 12 | 1u << 19); // RASC
    bp(0xC1, 5u << 4 | 7u << 7 | 7u << 10 | 7u << 13 | 1u << 19); // RASA
    bp(0xF6, 0u | 1u << 2); // (swap table 0: red, green, blue, alpha, as GX_Init's)
    bp(0xF7, 2u | 3u << 2);
    bp(0x20, 342u | 342u << 12);
    bp(0x21, (479u + 342u) | (639u + 342u) << 12);
    bp(0x40, 0);
    bp(0x41, 1u << 3 | 1u << 4);
    bp(0xF3, 7u << 16 | 7u << 19);
    bp(0x43, 0);
    bp(0x4F, 0x00FF); // (clear: alpha 0, red 255)
    bp(0x50, 0x0000);
}

static bool g_narrow; // the console picture's copy narrow: the EFB's last 480 columns (gx_wii.c's display_narrow)

static void frame(void) {
    static const float pos[3][2] = {{100, 100}, {300, 100}, {100, 300}};

    put8(0x90);
    put16(3);
    for (unsigned v = 0; v < 3u; v++) {
        putf(pos[v][0]);
        putf(pos[v][1]);
        putf(0.0f);
        put32(0x00FF00FFu); // (green, opaque)
    }
    bp(0x49, g_narrow ? 160u : 0u);
    bp(0x4A, (g_narrow ? 479u : 639u) | 479u << 10);
    bp(0x4B, BAND >> 5);
    bp(0x4D, g_narrow ? 240u : 320u);
    bp(0x52, 6u << 4);
}

static uint8_t *g_band;

// the console picture's 'P': the first three words alone (before 2026-10-30), or with the recorder's flags, the copy's
// column and width and a widened band's left column
static uint32_t g_pic[7] = {640, 480, 7, 0, 0, 640, 80};
static uint32_t g_pic_words = 3;

// more of the shadow's state (after state()), more of the frame's commands before its triangle, and what happens
// between the shadow and the recording (NULL: none)
static void (*g_shadow_more)(void);
static void (*g_frame_first)(void);
static void (*g_between)(void);

// a recording of the frame; `console`: the console picture's band (NULL: none)
static void record(const uint8_t *console, uint32_t bytes) {
    static WlGxRecorder rec;
    WlGxRecordSink sink = {NULL, file_write};
    uint32_t b[3];

    g_file_n = 0;
    wl_gx_recorder_init(&rec, mem_read, NULL);
    g_n = 0;
    state();
    if (g_shadow_more != NULL) {
        g_shadow_more();
    }
    wl_gx_recorder_feed(&rec, g_b, g_n);
    if (g_between != NULL) {
        g_between();
    }
    wl_gx_recorder_begin(&rec, &sink, "frame 7\npicture_x 80\n");
    b[0] = 1, b[1] = 480, b[2] = BAND; // (little-endian on a little-endian host: the test is the host's alone)
    {
        uint8_t le[12];
        for (unsigned i = 0; i < 12u; i++) {
            le[i] = (uint8_t)(b[i / 4u] >> (8u * (i % 4u)));
        }
        wl_gx_recorder_put(&rec, 'B', le, sizeof le, NULL, 0);
    }
    g_n = 0;
    if (g_frame_first != NULL) {
        g_frame_first();
    }
    frame();
    wl_gx_recorder_feed(&rec, g_b, g_n);
    wl_gx_recorder_end(&rec);
    if (console != NULL) {
        uint8_t le[28];
        for (unsigned i = 0; i < 28u; i++) {
            le[i] = (uint8_t)(g_pic[i / 4u] >> (8u * (i % 4u)));
        }
        wl_gx_recorder_put(&rec, 'P', le, g_pic_words * 4u, NULL, 0);
        wl_gx_recorder_put(&rec, 'Q', console, bytes, NULL, 0);
    }
}

static const uint8_t *px(const WlGxfResult *r, const uint8_t *img, uint32_t x, uint32_t y) {
    return img + ((size_t)y * r->width + x) * 4u;
}

TEST triangle_played(void) {
    WlGxfResult r;
    uint32_t bytes = 640u * 480u * 4u;

    record(NULL, 0);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    ASSERT(r.ended);
    ASSERT_EQ(1u, r.primitives);
    ASSERT_EQ(1u, r.copies);
    ASSERT_EQ(640u, r.width);
    ASSERT_EQ(480u, r.height);
    ASSERT(r.player != NULL);
    ASSERT_EQ(NULL, r.picture);
    ASSERT_EQ(0, px(&r, r.player, 150, 150)[0]);
    ASSERT_EQ(255, px(&r, r.player, 150, 150)[1]);
    ASSERT_EQ(255, px(&r, r.player, 50, 50)[0]); // (the clear colour)
    ASSERT_EQ(0, px(&r, r.player, 50, 50)[1]);
    for (unsigned k = 0; k < WL_GXF_APPROXS; k++) {
        ASSERT_EQ_FMT(0u, r.approx[k], "%u");
    }
    // the band's bytes as the player wrote them, given back as the console's: identical
    {
        uint8_t *band = malloc(bytes);
        // (tiles from rows: the player's picture tiled again, RGBA8's AR then GB halves)
        for (uint32_t y = 0; y < 480u; y++) {
            for (uint32_t x = 0; x < 640u; x++) {
                const uint8_t *s = px(&r, r.player, x, y);
                uint32_t tile = (y / 4u) * 160u + x / 4u, i = (y % 4u) * 4u + x % 4u;
                uint8_t *t = band + tile * 64u;
                t[2u * i] = s[3];
                t[2u * i + 1u] = s[0];
                t[32u + 2u * i] = s[1];
                t[32u + 2u * i + 1u] = s[2];
            }
        }
        g_band = band;
    }
    wl_gxf_result_free(&r);
    record(g_band, bytes);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    ASSERT(r.console);
    ASSERT(r.picture != NULL);
    ASSERT_EQ(0u, r.differ);
    wl_gxf_result_free(&r);
    // a black console picture: the triangle's pixels and the clear's all differ
    memset(g_band, 0, bytes);
    record(g_band, bytes);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    ASSERT_EQ(640u * 480u, r.differ);
    ASSERT_EQ(255u, r.max_diff);
    wl_gxf_result_free(&r);
    free(g_band);
    PASS();
}

// the player's picture (w x 480) tiled into a console band of 640 x 480's bytes: GX's RGBA8 tiles of w columns, the
// rest left as `rest`
static uint8_t *tile_band(const WlGxfResult *r, uint32_t bytes, const uint8_t *rest) {
    uint8_t *band = malloc(bytes);
    uint32_t tiles_w = r->width / 4u;

    for (uint32_t k = 0; k < bytes; k++) {
        band[k] = rest != NULL ? rest[k % 4u] : 0u;
    }
    for (uint32_t y = 0; y < r->height; y++) {
        for (uint32_t x = 0; x < r->width; x++) {
            const uint8_t *s = px(r, r->player, x, y);
            uint8_t *t = band + ((y / 4u) * tiles_w + x / 4u) * 64u;
            uint32_t i = (y % 4u) * 4u + x % 4u;
            t[2u * i] = s[3];
            t[2u * i + 1u] = s[0];
            t[32u + 2u * i] = s[1];
            t[32u + 2u * i + 1u] = s[2];
        }
    }
    return band;
}

// wl_gx_shot_done's widening of a 480-wide band in place: 640 columns, the copy's from 80, the bars opaque black
static void widen(uint8_t *band) {
    uint32_t narrow_row = 120u * 64u, wide_row = 160u * 64u, left = 20u * 64u;
    for (uint32_t r = 120u; r-- > 0;) {
        uint8_t *row = band + r * wide_row;
        memmove(row + left, band + r * narrow_row, narrow_row);
        for (uint32_t i = 0; i < wide_row; i++) {
            if (i < left || i >= left + narrow_row) {
                row[i] = (i % 64u) < 32u && (i & 1u) == 0u ? 0xFFu : 0u;
            }
        }
    }
}

// a console's menu.gxf: a narrow picture's bands widened in place by a set's shot, read as the 480 copied (garbled);
// read widened now, and the recorder's flags or the player's look at the bands make a picture suspect
TEST narrow_picture_widened_or_suspect(void) {
    WlGxfResult r;
    uint32_t bytes = 640u * 480u * 4u;
    uint8_t *band;

    g_narrow = true;
    record(NULL, 0);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    ASSERT_EQ(480u, r.width);
    ASSERT_EQ(480u, r.height);
    ASSERT_EQ(255, px(&r, r.player, 470, 50)[0]); // (the clear colour, in the EFB's last columns)
    band = tile_band(&r, bytes, NULL);
    wl_gxf_result_free(&r);
    // an older 'P', the band as copied: identical
    g_pic_words = 3;
    record(band, bytes);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    ASSERT_EQ(0u, r.differ);
    ASSERT_EQ(0u, r.console_flags);
    ASSERT_EQ(0u, r.console_widened);
    wl_gxf_result_free(&r);
    // an older 'P', the band widened in place: read at 640, its columns 80-559 taken; identical
    widen(band);
    record(band, bytes);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    ASSERT_EQ(1u, r.console_widened);
    ASSERT_EQ(0u, r.console_flags & WL_GX_PICTURE_SUSPECT);
    ASSERT_EQ(0u, r.differ);
    wl_gxf_result_free(&r);
    free(band);
    // the recorder's 'P': the band filled before the copy, the fill past it left: as GX copied it
    g_pic_words = 7;
    g_pic[3] = 0;
    g_pic[4] = 160;
    g_pic[5] = 480;
    record(NULL, 0);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    band = tile_band(&r, bytes, (const uint8_t *)WL_GX_PICTURE_FILL);
    wl_gxf_result_free(&r);
    record(band, bytes);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    ASSERT_EQ(0u, r.console_flags);
    ASSERT_EQ(0u, r.differ);
    wl_gxf_result_free(&r);
    // a byte past the copy written by another: suspect
    band[bytes - 1u] ^= 0xFFu;
    record(band, bytes);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    ASSERT_EQ((uint32_t)WL_GX_PICTURE_OVERWRITTEN, r.console_flags);
    wl_gxf_result_free(&r);
    band[bytes - 1u] ^= 0xFFu;
    // the recorder's own verdict carried: suspect
    g_pic[3] = WL_GX_PICTURE_OTHER_FRAME;
    record(band, bytes);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    ASSERT_EQ((uint32_t)WL_GX_PICTURE_OTHER_FRAME, r.console_flags);
    wl_gxf_result_free(&r);
    free(band);
    g_pic[3] = 0;
    g_pic_words = 3;
    g_narrow = false;
    PASS();
}

TEST stop_after_draws(void) {
    WlGxfOptions opt;
    WlGxfResult r;

    memset(&opt, 0, sizeof opt);
    opt.stop_after = 1;
    record(NULL, 0);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, &opt, &r));
    ASSERT_EQ(640u, r.width);
    ASSERT_EQ(528u, r.height); // (the EFB whole)
    ASSERT_EQ(255, px(&r, r.player, 150, 150)[1]);
    wl_gxf_result_free(&r);
    PASS();
}

static bool leave_all(void *user, uint32_t index) {
    (void)user;
    (void)index;
    return true;
}

// what the console's player sends GX (gxfifo_stream.h), played here: the recording's picture; the triangle left out
// (by the stream's options, or by the player's own) the clear colour alone
TEST console_stream(void) {
    WlGxReplayOptions ro;
    WlGxReplayStats st;
    WlGxfOptions opt;
    WlGxfResult r, s;
    uint8_t *stream = NULL;
    size_t n = 0;

    record(NULL, 0);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    memset(&ro, 0, sizeof ro);
    ASSERT_EQ(WL_OK, wl_gxf_console_stream(g_file, g_file_n, &ro, &stream, &n, &st));
    ASSERT_EQ(1u, st.sent);
    ASSERT(!st.lost && !st.hung);
    ASSERT_EQ(WL_OK, wl_gxf_play(stream, n, NULL, &s));
    ASSERT_EQ(r.width, s.width);
    ASSERT_EQ(r.height, s.height);
    ASSERT_MEM_EQ(r.player, s.player, (size_t)r.width * r.height * 4u);
    ASSERT_EQ(r.copies + 1u, s.copies); // (the stream's clear of the EFB first)
    wl_gxf_result_free(&s);
    free(stream);
    // the triangle left out: the band all the clear colour, in both
    ASSERT(wl_gx_replay_parse_option(&ro, "leave=0"));
    ASSERT_EQ(WL_OK, wl_gxf_console_stream(g_file, g_file_n, &ro, &stream, &n, &st));
    ASSERT_EQ(1u, st.left_out);
    ASSERT_EQ(WL_OK, wl_gxf_play(stream, n, NULL, &s));
    memset(&opt, 0, sizeof opt);
    opt.leave = leave_all;
    wl_gxf_result_free(&r);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, &opt, &r));
    ASSERT_EQ(0u, s.primitives);
    ASSERT_EQ(255, px(&s, s.player, 150, 150)[0]);
    ASSERT_EQ(0, px(&s, s.player, 150, 150)[1]);
    ASSERT_MEM_EQ(r.player, s.player, (size_t)r.width * r.height * 4u);
    wl_gxf_result_free(&s);
    wl_gxf_result_free(&r);
    free(stream);
    PASS();
}

// ---- TLUTs: the triangle's colour a C8 texture's (8 x 4, every texel index 16 at 0x6000), through TLUT slot
// 0x380 (TMEM 0xF0000: gx_shadow.h's slot 0, GX_TL_RGB5A3)

#define TEX_AT 0x6000u
#define TLUT_A 0x7000u // 256 entries, blue (0x801F)
#define TLUT_B 0x7400u // 16 entries, red (0xFC00)

static void tlut_state(void) {
    xf(0x103F, 1);
    xf(0x1040, 1u << 2); // (coordinate 0 from the position, xyz1, through matrix 0: any texel, all index 16)
    bp(0x00, 1u | 1u << 4); // one coordinate, one channel, one stage
    bp(0x28, 1u << 6);      // stage 0: map 0, coordinate 0
    bp(0xC0, 8u | 15u << 4 | 15u << 8 | 15u << 12 | 1u << 19); // TEXC
    bp(0x80, 1u | 1u << 2);                                      // (repeat, nearest)
    bp(0x84, 0);
    bp(0x88, 7u | 3u << 10 | 9u << 20); // 8 x 4 C8
    bp(0x94, TEX_AT >> 5);
    bp(0x98, 0x380u | 2u << 10);
}

static void tlut_load_a(void) {
    tlut_state();
    bp(0x64, TLUT_A >> 5);
    bp(0x65, 0x380u | 16u << 10); // (256 entries)
}

static void tlut_reuse_a(void) {
    memset(g_mem + TLUT_A, 0, 512); // (its memory another texture's by the recorded frame)
}

static void tlut_load_b(void) {
    // (16 entries at 0x381, 512 bytes past slot 0x380: GX writes an entry a 32-byte line, so they are its entries
    // 16-31 on the console, not past its end)
    bp(0x64, TLUT_B >> 5);
    bp(0x65, 0x381u | 1u << 10);
}

static void tlut_memory_fill(void) {
    unsigned k;

    memset(g_mem, 0, sizeof g_mem);
    memset(g_mem + TEX_AT, 16, 32);
    for (k = 0; k < 256u; k++) {
        g_mem[TLUT_A + 2u * k] = 0x80, g_mem[TLUT_A + 2u * k + 1u] = 0x1F;
    }
    for (k = 0; k < 16u; k++) {
        g_mem[TLUT_B + 2u * k] = 0xFC, g_mem[TLUT_B + 2u * k + 1u] = 0x00;
    }
}

// the recording's 'T' record as an older recorder wrote it: its memory at the frame's start (zeros), unflagged
static void tlut_unflag(uint8_t *file, uint32_t n) {
    uint32_t at = 12;

    while (at + 5u <= n) {
        uint32_t len = (uint32_t)file[at + 1] | (uint32_t)file[at + 2] << 8 | (uint32_t)file[at + 3] << 16 |
                       (uint32_t)file[at + 4] << 24;
        if (file[at] == 'T') {
            file[at + 8] &= 0x7Fu;
            memset(file + at + 9, 0, len - 4u);
        }
        at += 5u + len;
    }
}

TEST tluts_as_loaded(void) {
    WlGxfOptions opt;
    WlGxfResult r;
    uint8_t *good;
    uint32_t good_n;

    tlut_memory_fill();
    // loaded before the frame, its memory reused since: the recording holds what the load read (blue)
    g_shadow_more = tlut_load_a;
    g_between = tlut_reuse_a;
    record(NULL, 0);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    ASSERT_EQ(0, px(&r, r.player, 150, 150)[0]);
    ASSERT_EQ(255, px(&r, r.player, 150, 150)[2]);
    ASSERT_EQ(0u, r.approx[WL_GXF_APPROX_TLUT_MEMORY] + r.approx[WL_GXF_APPROX_TLUT_OTHER] +
                      r.approx[WL_GXF_APPROX_TLUT_NONE]);
    wl_gxf_result_free(&r);
    good = malloc(g_file_n);
    memcpy(good, g_file, g_file_n);
    good_n = g_file_n;
    // an older recorder's: the memory at the frame's start (zeros: RGB5A3 0, black), said so; another recording's
    // TLUTs over it give the blue back, said so
    tlut_unflag(g_file, g_file_n);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    ASSERT_EQ(0, px(&r, r.player, 150, 150)[2]);
    ASSERT_EQ(1u, r.approx[WL_GXF_APPROX_TLUT_MEMORY]);
    wl_gxf_result_free(&r);
    memset(&opt, 0, sizeof opt);
    opt.tluts = good;
    opt.tluts_bytes = good_n;
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, &opt, &r));
    ASSERT_EQ(255, px(&r, r.player, 150, 150)[2]);
    ASSERT_EQ(0u, r.approx[WL_GXF_APPROX_TLUT_MEMORY]);
    ASSERT_EQ(1u, r.approx[WL_GXF_APPROX_TLUT_OTHER]);
    wl_gxf_result_free(&r);
    free(good);
    // a load in the frame 512 bytes past the slot: entries 16-31 of the slot on the console (red)
    g_between = NULL;
    g_frame_first = tlut_load_b;
    record(NULL, 0);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    ASSERT_EQ(1u, r.tlut_loads);
    ASSERT_EQ(255, px(&r, r.player, 150, 150)[0]);
    ASSERT_EQ(0, px(&r, r.player, 150, 150)[2]);
    wl_gxf_result_free(&r);
    // no load at all: said so
    g_shadow_more = tlut_state;
    g_frame_first = NULL;
    record(NULL, 0);
    ASSERT_EQ(WL_OK, wl_gxf_play(g_file, g_file_n, NULL, &r));
    ASSERT_EQ(1u, r.approx[WL_GXF_APPROX_TLUT_NONE]);
    wl_gxf_result_free(&r);
    g_shadow_more = NULL;
    memset(g_mem, 0, sizeof g_mem);
    PASS();
}

TEST not_a_recording(void) {
    static const uint8_t junk[16] = "WLNV2ACP";
    WlGxfResult r;

    ASSERT_EQ(WL_ERR_FORMAT, wl_gxf_play(junk, sizeof junk, NULL, &r));
    PASS();
}

// GX's vertex cache's model (gxfifo_vcache.h) on a synthetic memory: a line read, rewritten and read again with no
// invalidation is served as first read (stale) and counted by the bound; after an invalidation it is read afresh;
// once eight other lines of its set were read (32 sets x 8 ways, least recently read replaced) it is gone, which the
// model does not count stale but the bound, which no replacement can beat, still does
static uint8_t g_vmem[64u << 10];

static const uint8_t *vmem_line(void *user, uint32_t address) {
    (void)user;
    return address + 32u <= sizeof g_vmem ? g_vmem + address : NULL;
}

static void vread(WlGxfVcache *c, uint32_t address, uint32_t *stale, uint32_t *bound, const uint8_t **served) {
    *served = wl_gxf_vcache_read(c, 0, address, 12u, g_vmem + address, vmem_line, NULL, false, stale, bound);
}

TEST vcache_model(void) {
    WlGxfVcache *c = wl_gxf_vcache_new(0, 0);
    WlGxfVcacheStats st;
    const uint8_t *served;
    uint32_t stale, bound, i;

    ASSERT(c != NULL);
    memset(g_vmem, 0x11, sizeof g_vmem);
    wl_gxf_vcache_memory(c, 0, sizeof g_vmem);
    vread(c, 0x40u, &stale, &bound, &served);
    ASSERT_EQ(0u, stale + bound);
    g_vmem[0x44] = 0x22; // (rewritten, no 0x48)
    vread(c, 0x40u, &stale, &bound, &served);
    ASSERT_EQ(1u, stale);
    ASSERT_EQ(1u, bound);
    ASSERT_EQ(0x11, served[4]);
    wl_gxf_vcache_invalidate(c);
    vread(c, 0x40u, &stale, &bound, &served);
    ASSERT_EQ(0u, stale + bound);
    ASSERT_EQ(0x22, served[4]);
    for (i = 1; i <= 8u; i++) { // (eight lines of the same set: 32 sets of 32 bytes apart, 1 KB)
        vread(c, 0x40u + i * 1024u, &stale, &bound, &served);
    }
    g_vmem[0x44] = 0x33;
    vread(c, 0x40u, &stale, &bound, &served);
    ASSERT_EQ(0u, stale);
    ASSERT_EQ(1u, bound);
    ASSERT_EQ(0x33, served[4]);
    wl_gxf_vcache_draw_done(c);
    wl_gxf_vcache_stats(c, &st);
    ASSERT_EQ(1u, (unsigned)st.stale);
    ASSERT_EQ(2u, (unsigned)st.bound);
    ASSERT_EQ(1u, st.invalidates);
    ASSERT_EQ(1u, st.draws_stale);
    wl_gxf_vcache_free(c);
    ASSERT(wl_gxf_vcache_new(4096u, 64u) == NULL); // (more lines than the model holds)
    PASS();
}

SUITE(gxfifo_player_suite) {
    RUN_TEST(triangle_played);
    RUN_TEST(narrow_picture_widened_or_suspect);
    RUN_TEST(stop_after_draws);
    RUN_TEST(console_stream);
    RUN_TEST(tluts_as_loaded);
    RUN_TEST(not_a_recording);
    RUN_TEST(vcache_model);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(gxfifo_player_suite);
    GREATEST_MAIN_END();
}
