// SPDX-License-Identifier: MIT
// xbox/gpu/nv2a_vcache: the vertex arrays kept for GX to read by index. Each kind converted as the
// fetch widens it, to the bit (positions, texture coordinates of every format, colours); an array
// found again while unchanged, its source hashed once a frame, or answered by a write watch;
// rewritten once, converted again; rewritten twice, no longer kept; two ranges of an array met as
// one entry; what does not fit the budget evicting the least recently drawn, never one the frame drew.
#include <string.h>

#include "greatest.h"
#include "nv2a_test_util.h"
#include "xbox/gpu/nv2a_bufguard.h"
#include "xbox/gpu/nv2a_color.h"
#include "xbox/gpu/nv2a_vcache.h"

enum { ARRAY = 0x20000, STRIDE = 20, VERTICES = 64 };

static TGuest g_guest;

static WlNv2a *guest(void) {
    unsigned v;

    if (t_create(&g_guest, NULL) == NULL) {
        return NULL;
    }
    // (a position F3, a D3DCOLOR, two normalized shorts: 20 bytes a vertex)
    for (v = 0; v < VERTICES; v++) {
        uint32_t at = ARRAY + STRIDE * v;

        t_w32(&g_guest, at, t_f((float)v * 1.25f - 7.0f));
        t_w32(&g_guest, at + 4, t_f(1.0f / (float)(v + 3)));
        t_w32(&g_guest, at + 8, t_f(-(float)v * 0.001f));
        t_w32(&g_guest, at + 12, 0x80000000u | v * 0x00030507u);
        t_w32(&g_guest, at + 16, (uint32_t)(uint16_t)(int16_t)(v * 511 - 16000) |
                                     (uint32_t)(uint16_t)(int16_t)(32767 - v * 977) << 16);
    }
    return g_guest.dev;
}

// the attribute at byte `offset` of the vertices, for draws of indices first ..
static WlNv2aAttrib attrib(uint32_t offset, uint32_t first, uint8_t type, uint8_t size) {
    WlNv2aAttrib a;

    memset(&a, 0, sizeof a);
    a.phys = ARRAY + offset + first * STRIDE;
    a.data = g_guest.ram + a.phys;
    a.stride = STRIDE;
    a.type = type;
    a.size = size;
    return a;
}

static uint32_t be(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint32_t bits(float f) {
    uint32_t b;

    memcpy(&b, &f, sizeof b);
    return b;
}

TEST each_kind_converted_as_the_fetch_widens_it(void) {
    WlNv2aVCache *cache = calloc(1, sizeof *cache);
    WlNv2aVCacheConfig cfg;
    WlNv2aAttrib position, color, coordinate;
    const uint8_t *p, *c, *t;
    unsigned v;

    ASSERT(cache != NULL && guest() != NULL);
    memset(&cfg, 0, sizeof cfg);
    cfg.budget = 1u << 20;
    wl_nv2a_vcache_init(cache, &cfg);
    position = attrib(0, 4, WL_NV2A_VTX_F, 3);
    color = attrib(12, 4, WL_NV2A_VTX_UB_D3D, 4);
    coordinate = attrib(16, 4, WL_NV2A_VTX_S1, 2);
    p = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 4, 40, WL_NV2A_VCACHE_POSITION);
    c = wl_nv2a_vcache_get(cache, g_guest.dev, &color, 4, 40, WL_NV2A_VCACHE_COLOR);
    t = wl_nv2a_vcache_get(cache, g_guest.dev, &coordinate, 4, 40, WL_NV2A_VCACHE_TEXCOORD);
    ASSERT(p != NULL && c != NULL && t != NULL);
    for (v = 4; v <= 40; v++) {
        float want[4];
        const uint8_t *src = g_guest.ram + ARRAY + STRIDE * v;

        wl_nv2a_attrib_decode(WL_NV2A_VTX_F, 3, src, want);
        ASSERT_EQ(bits(want[0]), be(p + 12 * (v - 4)));
        ASSERT_EQ(bits(want[1]), be(p + 12 * (v - 4) + 4));
        ASSERT_EQ(bits(want[2]), be(p + 12 * (v - 4) + 8));
        wl_nv2a_attrib_decode(WL_NV2A_VTX_UB_D3D, 4, src + 12, want);
        ASSERT_EQ(wl_nv2a_color_word(want), be(c + 4 * (v - 4)));
        wl_nv2a_attrib_decode(WL_NV2A_VTX_S1, 2, src + 16, want);
        ASSERT_EQ(bits(want[0]), be(t + 8 * (v - 4)));
        ASSERT_EQ(bits(want[1]), be(t + 8 * (v - 4) + 4));
    }
    // (a position that is not three floats, a coordinate of three components: not kept)
    position.size = 2;
    ASSERT(wl_nv2a_vcache_get(cache, g_guest.dev, &position, 4, 40, WL_NV2A_VCACHE_POSITION) == NULL);
    coordinate = attrib(0, 4, WL_NV2A_VTX_F, 3);
    ASSERT(wl_nv2a_vcache_get(cache, g_guest.dev, &coordinate, 4, 40, WL_NV2A_VCACHE_TEXCOORD) == NULL);
    wl_nv2a_vcache_clear(cache);
    t_destroy(&g_guest);
    free(cache);
    PASS();
}

// wl_nv2a_color_word (its bytes put together in a double) gives wl_nv2a_color_byte's bytes: the
// edges, and a spread of every sign, exponent and mantissa (all 2^32 floats checked once by hand)
TEST a_colour_word_is_its_components_bytes(void) {
    static const float edges[] = { 0.0f, -0.0f, 1.0f, -1.0f, 0.5f / 255.0f, 1.5f / 255.0f, 254.5f / 255.0f,
                                   1.0e-30f, 1.0e30f, 255.0f, 256.0f, 2147483648.0f, 1.0f / 3.0f };
    uint64_t i;
    unsigned e;

    for (e = 0; e < sizeof edges / sizeof edges[0]; e++) {
        float c[4] = { edges[e], 0.25f, edges[e], -edges[e] };

        ASSERT_EQ(wl_nv2a_color_byte(c[0]) << 24 | wl_nv2a_color_byte(c[1]) << 16 | wl_nv2a_color_byte(c[2]) << 8 |
                      wl_nv2a_color_byte(c[3]),
                  wl_nv2a_color_word(c));
    }
    for (i = 0; i < 0x100000000ull; i += 4093) {
        uint32_t u = (uint32_t)i, v = u ^ 0x5A5A5A5Au;
        float f, g, c[4];

        memcpy(&f, &u, sizeof f);
        memcpy(&g, &v, sizeof g);
        c[0] = f, c[1] = g, c[2] = -f, c[3] = f * 0.5f;
        ASSERT_EQ(wl_nv2a_color_byte(c[0]) << 24 | wl_nv2a_color_byte(c[1]) << 16 | wl_nv2a_color_byte(c[2]) << 8 |
                      wl_nv2a_color_byte(c[3]),
                  wl_nv2a_color_word(c));
    }
    PASS();
}

TEST found_again_checked_once_a_frame_rewritten_twice_not_kept(void) {
    WlNv2aVCache *cache = calloc(1, sizeof *cache);
    WlNv2aVCacheConfig cfg;
    WlNv2aVCacheStats s;
    WlNv2aAttrib position;
    const uint8_t *p, *again;

    ASSERT(cache != NULL && guest() != NULL);
    memset(&cfg, 0, sizeof cfg);
    cfg.budget = 1u << 20;
    wl_nv2a_vcache_init(cache, &cfg);
    position = attrib(0, 0, WL_NV2A_VTX_F, 3);
    p = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION);
    ASSERT(p != NULL);
    ASSERT(wl_nv2a_vcache_made(cache));
    ASSERT(!wl_nv2a_vcache_made(cache));
    // (the same frame, a range within it: as it was, not looked at)
    position = attrib(0, 8, WL_NV2A_VTX_F, 3);
    again = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 8, 20, WL_NV2A_VCACHE_POSITION);
    ASSERT_EQ(p + 12 * 8, again);
    wl_nv2a_vcache_stats(cache, &s);
    ASSERT_EQ(1u, s.converted);
    ASSERT_EQ(0u, s.checks);
    // the next frame: hashed, unchanged
    wl_nv2a_vcache_frame_done(cache);
    position = attrib(0, 0, WL_NV2A_VTX_F, 3);
    ASSERT_EQ(p, wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION));
    wl_nv2a_vcache_stats(cache, &s);
    ASSERT_EQ(1u, s.checks);
    ASSERT_EQ(0u, s.reconverted);
    ASSERT(!wl_nv2a_vcache_made(cache));
    // rewritten: converted again (in place: the frame has not drawn it yet)
    wl_nv2a_vcache_frame_done(cache);
    t_w32(&g_guest, ARRAY + STRIDE * 3, t_f(99.0f));
    ASSERT_EQ(p, wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION));
    ASSERT_EQ(bits(99.0f), be(p + 12 * 3));
    ASSERT(wl_nv2a_vcache_made(cache));
    // rewritten again: geometry the title rewrites, sent as before from then on
    wl_nv2a_vcache_frame_done(cache);
    t_w32(&g_guest, ARRAY + STRIDE * 3, t_f(98.0f));
    ASSERT(wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION) == NULL);
    wl_nv2a_vcache_frame_done(cache);
    ASSERT(wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION) == NULL);
    wl_nv2a_vcache_stats(cache, &s);
    ASSERT_EQ(1u, s.reconverted);
    ASSERT(s.refused >= 2u);
    ASSERT_EQ(0u, (unsigned)s.bytes);
    wl_nv2a_vcache_clear(cache);
    t_destroy(&g_guest);
    free(cache);
    PASS();
}

// the box of a position array (the clip guard's first look at a draw of it: wl_nv2a_vcache_box), made when it is
// converted: every element's least and greatest of each axis, again at a reconversion; a lookup of another kind
// since leaves it; none for a pointer outside the array the last position lookup returned, or with an element NaN
TEST a_position_arrays_box_made_at_its_conversion(void) {
    WlNv2aVCache *cache = calloc(1, sizeof *cache);
    WlNv2aVCacheConfig cfg;
    WlNv2aAttrib position, color;
    const uint8_t *p, *c;
    float lo[3], hi[3];

    ASSERT(cache != NULL && guest() != NULL);
    memset(&cfg, 0, sizeof cfg);
    cfg.budget = 1u << 20;
    wl_nv2a_vcache_init(cache, &cfg);
    position = attrib(0, 4, WL_NV2A_VTX_F, 3);
    p = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 4, 20, WL_NV2A_VCACHE_POSITION);
    ASSERT(p != NULL);
    ASSERT(wl_nv2a_vcache_box(cache, p + 12 * 5, lo, hi));
    ASSERT_EQ(bits(4.0f * 1.25f - 7.0f), bits(lo[0]));
    ASSERT_EQ(bits(20.0f * 1.25f - 7.0f), bits(hi[0]));
    ASSERT_EQ(bits(1.0f / 23.0f), bits(lo[1]));
    ASSERT_EQ(bits(1.0f / 7.0f), bits(hi[1]));
    ASSERT_EQ(bits(-20.0f * 0.001f), bits(lo[2]));
    ASSERT_EQ(bits(-4.0f * 0.001f), bits(hi[2]));
    ASSERT(!wl_nv2a_vcache_box(cache, p + 12 * 17, lo, hi));
    ASSERT(!wl_nv2a_vcache_box(cache, p - 1, lo, hi));
    // (a colour array's lookup since: the position's box still, none for the colour array)
    color = attrib(12, 4, WL_NV2A_VTX_UB_D3D, 4);
    c = wl_nv2a_vcache_get(cache, g_guest.dev, &color, 4, 20, WL_NV2A_VCACHE_COLOR);
    ASSERT(c != NULL);
    ASSERT(wl_nv2a_vcache_box(cache, p, lo, hi));
    ASSERT_EQ(bits(20.0f * 1.25f - 7.0f), bits(hi[0]));
    ASSERT(!wl_nv2a_vcache_box(cache, c, lo, hi));
    // rewritten: converted again, its box with it
    wl_nv2a_vcache_frame_done(cache);
    t_w32(&g_guest, ARRAY + STRIDE * 9 + 4, t_f(-3.5f));
    ASSERT_EQ(p, wl_nv2a_vcache_get(cache, g_guest.dev, &position, 4, 20, WL_NV2A_VCACHE_POSITION));
    ASSERT(wl_nv2a_vcache_box(cache, p, lo, hi));
    ASSERT_EQ(bits(-3.5f), bits(lo[1]));
    ASSERT_EQ(bits(1.0f / 7.0f), bits(hi[1]));
    wl_nv2a_vcache_clear(cache);
    ASSERT(!wl_nv2a_vcache_box(cache, p, lo, hi));
    // (an element NaN: no box)
    t_w32(&g_guest, ARRAY + STRIDE * 12 + 8, 0x7FC00000u);
    p = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 4, 20, WL_NV2A_VCACHE_POSITION);
    ASSERT(p != NULL);
    ASSERT(!wl_nv2a_vcache_box(cache, p, lo, hi));
    wl_nv2a_vcache_clear(cache);
    t_destroy(&g_guest);
    free(cache);
    PASS();
}

// gpu_lag 1 (frames overlapped): an array drawn in the frame before may still be read by the GPU,
// so its rewrite goes elsewhere, and the old one is given back only a frame later
TEST overlapped_frames_keep_the_frame_befores_arrays(void) {
    WlNv2aVCache *cache = calloc(1, sizeof *cache);
    WlNv2aVCacheConfig cfg;
    WlNv2aAttrib position;
    const uint8_t *p, *moved;

    ASSERT(cache != NULL && guest() != NULL);
    memset(&cfg, 0, sizeof cfg);
    cfg.budget = 1u << 20;
    cfg.gpu_lag = 1;
    wl_nv2a_vcache_init(cache, &cfg);
    position = attrib(0, 0, WL_NV2A_VTX_F, 3);
    p = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION);
    ASSERT(p != NULL);
    wl_nv2a_vcache_frame_done(cache);
    // rewritten: the GPU may still be drawing the frame before from it
    t_w32(&g_guest, ARRAY + STRIDE * 3, t_f(99.0f));
    moved = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION);
    ASSERT(moved != NULL && moved != p);
    ASSERT_EQ(bits(99.0f), be(moved + 12 * 3));
    ASSERT_EQ(bits(-7.0f + 1.25f * 3.0f), be(p + 12 * 3));
    ASSERT_EQ(1u, cache->pending_count);
    wl_nv2a_vcache_frame_done(cache);
    ASSERT_EQ(1u, cache->pending_count); // (the GPU may be drawing the frame that read it)
    wl_nv2a_vcache_frame_done(cache);
    ASSERT_EQ(0u, cache->pending_count);
    wl_nv2a_vcache_clear(cache);
    t_destroy(&g_guest);
    free(cache);
    PASS();
}

// a write watch whose pages are written when the test says
static uint32_t g_epoch = 1, g_written_epoch;

static uint32_t watch(void *user, uint32_t phys, uint32_t bytes) {
    (void)user;
    (void)phys;
    (void)bytes;
    return g_epoch;
}

static bool written(void *user, uint32_t phys, uint32_t bytes, uint32_t stamp) {
    (void)user;
    (void)phys;
    (void)bytes;
    return g_written_epoch > stamp;
}

TEST the_watch_answers_for_an_array_not_written(void) {
    WlNv2aVCache *cache = calloc(1, sizeof *cache);
    WlNv2aVCacheConfig cfg;
    WlNv2aVCacheStats s;
    WlNv2aAttrib coordinate;
    const uint8_t *t;

    ASSERT(cache != NULL && guest() != NULL);
    memset(&cfg, 0, sizeof cfg);
    cfg.budget = 1u << 20;
    cfg.watch = watch;
    cfg.written = written;
    wl_nv2a_vcache_init(cache, &cfg);
    coordinate = attrib(16, 0, WL_NV2A_VTX_S1, 2);
    t = wl_nv2a_vcache_get(cache, g_guest.dev, &coordinate, 0, 63, WL_NV2A_VCACHE_TEXCOORD);
    ASSERT(t != NULL);
    wl_nv2a_vcache_frame_done(cache);
    ASSERT_EQ(t, wl_nv2a_vcache_get(cache, g_guest.dev, &coordinate, 0, 63, WL_NV2A_VCACHE_TEXCOORD));
    wl_nv2a_vcache_stats(cache, &s);
    ASSERT_EQ(1u, s.watched);
    ASSERT_EQ(1u, s.hashed); // (its making's alone)
    // pages written (the bytes the same): hashed, as it was
    g_written_epoch = ++g_epoch;
    g_epoch++;
    wl_nv2a_vcache_frame_done(cache);
    ASSERT_EQ(t, wl_nv2a_vcache_get(cache, g_guest.dev, &coordinate, 0, 63, WL_NV2A_VCACHE_TEXCOORD));
    wl_nv2a_vcache_stats(cache, &s);
    ASSERT_EQ(1u, s.watched);
    ASSERT_EQ(2u, s.hashed);
    ASSERT_EQ(0u, s.reconverted);
    wl_nv2a_vcache_clear(cache);
    t_destroy(&g_guest);
    free(cache);
    PASS();
}

TEST two_ranges_met_as_one_and_the_least_recent_evicted(void) {
    WlNv2aVCache *cache = calloc(1, sizeof *cache);
    WlNv2aVCacheConfig cfg;
    WlNv2aVCacheStats s;
    WlNv2aAttrib low, high, color;
    const uint8_t *a, *b;

    ASSERT(cache != NULL && guest() != NULL);
    memset(&cfg, 0, sizeof cfg);
    // (room for one position array of 64 vertices and a little: 768 + 32 bytes)
    cfg.budget = 64u * 12u + 32u;
    wl_nv2a_vcache_init(cache, &cfg);
    low = attrib(0, 0, WL_NV2A_VTX_F, 3);
    high = attrib(0, 40, WL_NV2A_VTX_F, 3);
    ASSERT(wl_nv2a_vcache_get(cache, g_guest.dev, &low, 0, 9, WL_NV2A_VCACHE_POSITION) != NULL);
    wl_nv2a_vcache_frame_done(cache);
    // (another range of the same array: one entry over both, 0 .. 63)
    b = wl_nv2a_vcache_get(cache, g_guest.dev, &high, 40, 63, WL_NV2A_VCACHE_POSITION);
    ASSERT(b != NULL);
    a = wl_nv2a_vcache_get(cache, g_guest.dev, &low, 0, 9, WL_NV2A_VCACHE_POSITION);
    ASSERT_EQ(a + 12 * 40, b);
    wl_nv2a_vcache_stats(cache, &s);
    ASSERT_EQ(2u, s.converted);
    ASSERT_EQ(1u, s.evicted);
    // a colour array does not fit beside it while the frame draws it: refused, nothing evicted
    color = attrib(12, 0, WL_NV2A_VTX_UB_D3D, 4);
    ASSERT(wl_nv2a_vcache_get(cache, g_guest.dev, &color, 0, 63, WL_NV2A_VCACHE_COLOR) == NULL);
    ASSERT_EQ(a, wl_nv2a_vcache_get(cache, g_guest.dev, &low, 0, 9, WL_NV2A_VCACHE_POSITION));
    // the next frame: the positions, not drawn yet, make room
    wl_nv2a_vcache_frame_done(cache);
    ASSERT(wl_nv2a_vcache_get(cache, g_guest.dev, &color, 0, 63, WL_NV2A_VCACHE_COLOR) != NULL);
    wl_nv2a_vcache_stats(cache, &s);
    ASSERT_EQ(2u, s.evicted);
    ASSERT(s.bytes <= cfg.budget);
    // (beyond 16-bit indices: not kept)
    ASSERT(wl_nv2a_vcache_get(cache, g_guest.dev, &low, 0, 70000, WL_NV2A_VCACHE_POSITION) == NULL);
    wl_nv2a_vcache_clear(cache);
    t_destroy(&g_guest);
    free(cache);
    PASS();
}

// gpu_lag 1 with a write watch, and no room for the rewrite beside the array the GPU may still read:
// not kept this time, and never the old contents afterwards (the check's watch is not trusted then)
TEST a_rewrite_without_room_is_not_answered_stale(void) {
    WlNv2aVCache *cache = calloc(1, sizeof *cache);
    WlNv2aVCacheConfig cfg;
    WlNv2aVCacheStats s;
    WlNv2aAttrib position;
    const uint8_t *p;

    ASSERT(cache != NULL && guest() != NULL);
    memset(&cfg, 0, sizeof cfg);
    cfg.budget = 1u << 20;
    cfg.gpu_lag = 1;
    cfg.watch = watch;
    cfg.written = written;
    wl_nv2a_vcache_init(cache, &cfg);
    position = attrib(0, 0, WL_NV2A_VTX_F, 3);
    p = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION);
    ASSERT(p != NULL);
    wl_nv2a_vcache_stats(cache, &s);
    cache->cfg.budget = s.bytes; // (room for this array alone)
    wl_nv2a_vcache_frame_done(cache);
    t_w32(&g_guest, ARRAY + STRIDE * 3, t_f(99.0f));
    g_written_epoch = ++g_epoch;
    g_epoch++;
    ASSERT_EQ(NULL, wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION));
    // (again in the frame, and in the next: the watch has seen no store since the check)
    p = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION);
    ASSERT(p == NULL || be(p + 12 * 3) == bits(99.0f));
    wl_nv2a_vcache_frame_done(cache);
    p = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION);
    ASSERT(p == NULL || be(p + 12 * 3) == bits(99.0f));
    wl_nv2a_vcache_clear(cache);
    t_destroy(&g_guest);
    free(cache);
    PASS();
}

// wl_nv2a_color_byte_paired_model (the Wii's paired singles: ps_mul, ps_add, ps_sel, the u8 store's
// clamp and cut) gives wl_nv2a_color_byte's byte: every float from 2^-9 (below it both give 0) to just
// past 1 (from 1 on both give 255), and a spread of every sign, exponent and mantissa (all 2^32 floats
// checked once by hand, on the host and on ppc-be)
TEST the_paired_colour_byte_is_the_generic_one(void) {
    const uint64_t dense_lo = 0x3B000000u, dense_hi = 0x3F800100u, step = 4093;
    uint64_t i;

    for (i = dense_lo; i < dense_hi; i++) {
        uint32_t u = (uint32_t)i;
        float f;

        memcpy(&f, &u, sizeof f);
        if (wl_nv2a_color_byte_paired_model(f) != wl_nv2a_color_byte(f)) {
            FAILm("a float's paired byte differs");
        }
    }
    for (i = 0; i < 0x100000000ull; i += step) {
        uint32_t u = (uint32_t)i;
        float f;

        memcpy(&f, &u, sizeof f);
        if (wl_nv2a_color_byte_paired_model(f) != wl_nv2a_color_byte(f)) {
            FAILm("a float's paired byte differs");
        }
    }
    PASS();
}

static unsigned g_gpu_waits;
// the waits' answer (false: timed out, the GPU still drawing), and a store the guest makes while one waits (the
// Wii's GX waits give the guest lock up: nv2a_adapter.c's gx_wait_idle), at `g_wait_store_at` when not 0
static bool g_gpu_done = true;
static uint32_t g_wait_store_at, g_wait_store;

static bool gpu_wait(void) {
    g_gpu_waits++;
    if (g_wait_store_at != 0) {
        t_w32(&g_guest, g_wait_store_at, g_wait_store);
        g_wait_store_at = 0;
    }
    return g_gpu_done;
}

// a GPU's frame fence that retires frames when the test says (a slow GPU: its waits timed out)
static uint32_t g_gpu_frame, g_gpu_retired_below;

static uint32_t gpu_frame(void) {
    return g_gpu_frame;
}

static bool gpu_retired(uint32_t frame) {
    return frame < g_gpu_retired_below;
}

// the frame's end as nv2a_gx's present has it: the GPU's frame ended, then the cache's
static void frame_end(WlNv2aVCache *cache) {
    g_gpu_frame++;
    wl_nv2a_vcache_frame_done(cache);
}

// A model met range by range in one frame (each range over the one before: their union made again,
// the copy before pending while the GPU may read it) in an arena too small for every copy: without
// cfg.gpu_wait a lookup fails; with it, the GPU waited for and the pending copies freed, none fails
TEST pending_copies_freed_by_waiting_for_the_gpu(void) {
    static uint8_t arena[4096] __attribute__((aligned(32)));
    WlNv2aVCache *cache = calloc(1, sizeof *cache);
    WlNv2aVCacheConfig cfg;
    WlNv2aVCacheStats s;
    WlNv2aAttrib position = attrib(0, 0, WL_NV2A_VTX_F, 3);
    unsigned pass, last, failed;

    ASSERT(cache != NULL && guest() != NULL);
    for (pass = 0; pass < 2; pass++) {
        memset(&cfg, 0, sizeof cfg);
        cfg.arena = arena;
        cfg.arena_bytes = sizeof arena;
        cfg.gpu_lag = 1;
        cfg.gpu_wait = pass == 1 ? gpu_wait : NULL;
        g_gpu_waits = 0;
        wl_nv2a_vcache_init(cache, &cfg);
        failed = 0;
        for (last = 3; last < 64; last += 4) {
            const uint8_t *p = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, last, WL_NV2A_VCACHE_POSITION);

            failed += p == NULL;
            if (p != NULL) {
                ASSERT_EQ(bits((float)last * 1.25f - 7.0f), be(p + 12 * last));
            }
        }
        wl_nv2a_vcache_stats(cache, &s);
        if (pass == 0) {
            ASSERT(failed != 0);
            ASSERT_EQ(0u, g_gpu_waits);
        } else {
            ASSERT_EQ(0u, failed);
            ASSERT(g_gpu_waits >= 1u && g_gpu_waits <= 4u);
            ASSERT_EQ(g_gpu_waits, s.gpu_waits);
        }
        wl_nv2a_vcache_clear(cache);
    }
    t_destroy(&g_guest);
    free(cache);
    PASS();
}

// A slow GPU (frames overlapped, gpu_lag 1): its fence retires frames only when the test says. The copy given
// back when an array is rewritten stays pending until the GPU has retired the frame it was given back in, not
// gpu_lag frames later as the frames counted have it (RVL SDK GX.pdf 13.7.2 p148); an array drawn in a frame the
// GPU has not retired is never rewritten in place. Without the fence (as fenceold), freed on the count
TEST a_slow_gpu_keeps_what_it_may_still_read(void) {
    WlNv2aVCache *cache = calloc(1, sizeof *cache);
    WlNv2aVCacheConfig cfg;
    WlNv2aVCacheStats s;
    WlNv2aAttrib position = attrib(0, 0, WL_NV2A_VTX_F, 3);
    unsigned pass;

    ASSERT(cache != NULL && guest() != NULL);
    for (pass = 0; pass < 2; pass++) {
        const uint8_t *p, *moved, *again;
        bool fence = pass == 1;

        memset(&cfg, 0, sizeof cfg);
        cfg.budget = 1u << 20;
        cfg.gpu_lag = 1;
        cfg.gpu_frame = gpu_frame;
        cfg.gpu_retired = gpu_retired;
        cfg.fence_old = !fence;
        g_gpu_frame = 10;
        g_gpu_retired_below = 10; // (frames 0 to 9 retired; the GPU stalls from here)
        wl_nv2a_vcache_init(cache, &cfg);
        t_w32(&g_guest, ARRAY + STRIDE * 3, t_f(-7.0f + 1.25f * 3.0f));
        p = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION);
        ASSERT(p != NULL);
        frame_end(cache);
        t_w32(&g_guest, ARRAY + STRIDE * 3, t_f(99.0f));
        moved = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION);
        ASSERT(moved != NULL && moved != p);
        ASSERT_EQ(1u, cache->pending_count);
        frame_end(cache);
        ASSERT_EQ(1u, cache->pending_count); // (gpu_lag: the frame after may still read it, either way)
        frame_end(cache);
        // (the counted frames say the GPU is past the copy's frame; its fence does not)
        ASSERT_EQ(fence ? 1u : 0u, cache->pending_count);
        if (fence) {
            ASSERT_EQ(bits(-7.0f + 1.25f * 3.0f), be(p + 12 * 3)); // (what the GPU may still read, as it was)
        }
        // rewritten again, the array last drawn two frames ago
        t_w32(&g_guest, ARRAY + STRIDE * 3, t_f(98.0f));
        again = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION);
        ASSERT_EQ(NULL, again); // (rewritten twice: not kept)
        if (fence) {
            // (its array given back pending, the GPU's still, not freed)
            ASSERT_EQ(2u, cache->pending_count);
            ASSERT_EQ(bits(99.0f), be(moved + 12 * 3));
        } else {
            ASSERT_EQ(0u, cache->pending_count);
        }
        wl_nv2a_vcache_stats(cache, &s);
        ASSERT_EQ(fence ? 1u : 0u, s.fence_held);
        ASSERT(fence ? s.fence_reads != 0u : s.fence_reads == 0u);
        // the GPU retires every frame: all of it goes at the frames' ends
        g_gpu_retired_below = g_gpu_frame + 2u;
        frame_end(cache);
        frame_end(cache);
        ASSERT_EQ(0u, cache->pending_count);
        wl_nv2a_vcache_clear(cache);
    }
    t_destroy(&g_guest);
    free(cache);
    PASS();
}

// The pending copies of pending_copies_freed_by_waiting_for_the_gpu, the wait for the GPU timing out: none freed
// (GX.pdf 13.6.1 p145: a wait that failed proves nothing), no other wait tried in the frame, the lookups that
// found no room failed (their draws sent as before); as fenceold, freed after the wait all the same
TEST a_timed_out_wait_frees_nothing(void) {
    static uint8_t arena[4096] __attribute__((aligned(32)));
    WlNv2aVCache *cache = calloc(1, sizeof *cache);
    WlNv2aVCacheConfig cfg;
    WlNv2aVCacheStats s;
    WlNv2aAttrib position = attrib(0, 0, WL_NV2A_VTX_F, 3);
    unsigned pass, last, failed, pending_most;

    ASSERT(cache != NULL && guest() != NULL);
    for (pass = 0; pass < 2; pass++) {
        memset(&cfg, 0, sizeof cfg);
        cfg.arena = arena;
        cfg.arena_bytes = sizeof arena;
        cfg.gpu_lag = 1;
        cfg.gpu_wait = gpu_wait;
        cfg.fence_old = pass == 1;
        g_gpu_waits = 0;
        g_gpu_done = false;
        wl_nv2a_vcache_init(cache, &cfg);
        failed = pending_most = 0;
        for (last = 3; last < 64; last += 4) {
            const uint8_t *p = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, last, WL_NV2A_VCACHE_POSITION);

            failed += p == NULL;
            pending_most = cache->pending_count > pending_most ? cache->pending_count : pending_most;
            if (p != NULL) {
                ASSERT_EQ(bits((float)last * 1.25f - 7.0f), be(p + 12 * last));
            }
        }
        wl_nv2a_vcache_stats(cache, &s);
        ASSERT_EQ(s.gpu_waits, s.wait_timeouts);
        if (pass == 0) {
            ASSERT(failed != 0);
            ASSERT_EQ(1u, g_gpu_waits);
            ASSERT_EQ(0u, s.wait_reused);
            ASSERT_EQ(pending_most, cache->pending_count); // (every copy the GPU may read kept)
        } else {
            ASSERT_EQ(0u, failed); // (as pending_copies_freed_by_waiting_for_the_gpu's with its wait)
            ASSERT(g_gpu_waits >= 1u && g_gpu_waits <= 4u);
            ASSERT(s.wait_reused != 0u);
        }
        g_gpu_done = true;
        wl_nv2a_vcache_clear(cache);
    }
    t_destroy(&g_guest);
    free(cache);
    PASS();
}

// An array rewritten while the GPU may read it is made again elsewhere; there is no room but for a wait for the
// GPU, during which the guest stores to the source again (the Wii gives the guest lock up in a GX wait). The array
// is converted from the bytes after the wait and its hash is of those bytes: found unchanged at the next frame's
// check. Without the check after the wait the hash was of the bytes before it: the array found changed again, a
// second change, and no longer kept
TEST a_source_written_during_a_wait_is_checked_again(void) {
    static uint8_t arena[8192] __attribute__((aligned(32)));
    WlNv2aVCache *cache = calloc(1, sizeof *cache);
    WlNv2aVCacheConfig cfg;
    WlNv2aVCacheStats s;
    WlNv2aAttrib position = attrib(0, 0, WL_NV2A_VTX_F, 3), other = attrib(4, 0, WL_NV2A_VTX_F, 3);
    const uint8_t *p;

    ASSERT(cache != NULL && guest() != NULL);
    memset(&cfg, 0, sizeof cfg);
    cfg.arena = arena;
    cfg.arena_bytes = sizeof arena;
    cfg.gpu_lag = 1;
    cfg.gpu_wait = gpu_wait;
    g_gpu_done = true;
    wl_nv2a_vcache_init(cache, &cfg);
    t_w32(&g_guest, ARRAY + STRIDE * 3, t_f(-7.0f + 1.25f * 3.0f));
    ASSERT(wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION) != NULL);
    ASSERT(wl_nv2a_vcache_get(cache, g_guest.dev, &other, 0, 63, WL_NV2A_VCACHE_POSITION) != NULL);
    wl_nv2a_vcache_frame_done(cache);
    // (the other array rewritten: its copy of 768 bytes pending, the GPU may read it; the rest of the arena taken)
    t_w32(&g_guest, ARRAY + STRIDE * 5 + 12, 0x12345678u);
    ASSERT(wl_nv2a_vcache_get(cache, g_guest.dev, &other, 0, 63, WL_NV2A_VCACHE_POSITION) != NULL);
    ASSERT_EQ(1u, cache->pending_count);
    while (wl_heap_alloc(&cache->heap, 32, 32, "test", 0, 0) != NULL) {
    }
    // the position rewritten, and written again while the GPU is waited for
    t_w32(&g_guest, ARRAY + STRIDE * 3, t_f(99.0f));
    g_wait_store_at = ARRAY + STRIDE * 3;
    g_wait_store = t_f(77.0f);
    g_gpu_waits = 0;
    p = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION);
    ASSERT_EQ(1u, g_gpu_waits);
    ASSERT(p != NULL);
    ASSERT_EQ(bits(77.0f), be(p + 12 * 3));
    wl_nv2a_vcache_stats(cache, &s);
    ASSERT_EQ(1u, s.rechecked);
    wl_nv2a_vcache_frame_done(cache);
    {
        uint32_t reconverted = s.reconverted;

        p = wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION);
        ASSERT(p != NULL);
        ASSERT_EQ(bits(77.0f), be(p + 12 * 3));
        wl_nv2a_vcache_stats(cache, &s);
        ASSERT_EQ(reconverted, s.reconverted); // (unchanged since the wait)
    }
    wl_nv2a_vcache_clear(cache);
    t_destroy(&g_guest);
    free(cache);
    PASS();
}

// The buffer guard (nv2a_bufguard.h) over the arrays: each array watched at its first draw in a frame; a store into
// it before the GPU retired that frame, by something other than the cache, seen once the frame is retired; the
// cache's own rewrite in place (its source changed) and its frees after the GPU retired the frame end the watch
// unseen; a watch rewritten by its owner while the fence has not retired its frame counted in use (the guard asked
// directly: the cache never does it)
TEST the_buffer_guard_sees_stores_under_the_gpu(void) {
    WlNv2aVCache *cache = calloc(1, sizeof *cache);
    WlNv2aVCacheConfig cfg;
    WlNv2aBufGuardStats gs;
    WlNv2aAttrib position = attrib(0, 0, WL_NV2A_VTX_F, 3);
    uint8_t *p;
    static uint8_t ring[256] __attribute__((aligned(32)));

    ASSERT(cache != NULL && guest() != NULL);
    wl_nv2a_bufguard_set_on(true);
    memset(&cfg, 0, sizeof cfg);
    cfg.budget = 1u << 20;
    cfg.gpu_lag = 1;
    cfg.gpu_frame = gpu_frame;
    cfg.gpu_retired = gpu_retired;
    g_gpu_frame = 20;
    g_gpu_retired_below = 20;
    wl_nv2a_vcache_init(cache, &cfg); // (the guard's watches reset)
    t_w32(&g_guest, ARRAY + STRIDE * 3, t_f(-7.0f + 1.25f * 3.0f));
    p = (uint8_t *)(uintptr_t)wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION);
    ASSERT(p != NULL);
    ASSERT(wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION) == p);
    wl_nv2a_bufguard_stats(&gs);
    ASSERT_EQ(1u, gs.watched[WL_NV2A_BUFGUARD_ARRAY]); // (once a frame)
    // a stray store into the array's last element while the GPU's frame 20 is not retired
    p[12 * 31] ^= 0x40u;
    frame_end(cache);
    wl_nv2a_bufguard_stats(&gs);
    ASSERT_EQ(0u, gs.checked[WL_NV2A_BUFGUARD_ARRAY]); // (frame 20 not retired)
    g_gpu_retired_below = 21;
    frame_end(cache);
    wl_nv2a_bufguard_stats(&gs);
    ASSERT_EQ(1u, gs.checked[WL_NV2A_BUFGUARD_ARRAY]);
    ASSERT_EQ(1u, gs.changed[WL_NV2A_BUFGUARD_ARRAY]);
    ASSERT_EQ(0u, gs.unflushed[WL_NV2A_BUFGUARD_ARRAY]); // (the host: one memory)
    // drawn again in frame 22, retired; its source rewritten: converted again in place, the watch ended unseen
    ASSERT(wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION) == p);
    frame_end(cache);
    g_gpu_retired_below = g_gpu_frame + 1u;
    frame_end(cache);
    t_w32(&g_guest, ARRAY + STRIDE * 3, t_f(42.0f));
    ASSERT(wl_nv2a_vcache_get(cache, g_guest.dev, &position, 0, 31, WL_NV2A_VCACHE_POSITION) == p);
    ASSERT_EQ(bits(42.0f), be(p + 12 * 3));
    wl_nv2a_bufguard_stats(&gs);
    ASSERT_EQ(3u, gs.watched[WL_NV2A_BUFGUARD_ARRAY]); // (frames 20, 22 and the rewrite's 24)
    ASSERT_EQ(1u, gs.changed[WL_NV2A_BUFGUARD_ARRAY]);
    ASSERT_EQ(0u, gs.in_use[WL_NV2A_BUFGUARD_ARRAY]);
    // the guard asked directly: a ring draw's slots of frame 30 (not retired) rewritten by their owner, counted in
    // use; then its slots changed and found at a wait for the GPU
    wl_nv2a_vcache_clear(cache);
    memset(ring, 0x11, sizeof ring);
    wl_nv2a_bufguard_submit(WL_NV2A_BUFGUARD_RING, ring, 96, 30, 7);
    wl_nv2a_bufguard_reuse(ring + 64, 32, gpu_retired);
    wl_nv2a_bufguard_submit(WL_NV2A_BUFGUARD_RING, ring + 128, 128, 30, 8);
    ring[255] = 0x22;
    wl_nv2a_bufguard_idle();
    wl_nv2a_bufguard_stats(&gs);
    ASSERT_EQ(2u, gs.watched[WL_NV2A_BUFGUARD_RING]);
    ASSERT_EQ(1u, gs.in_use[WL_NV2A_BUFGUARD_RING]);
    ASSERT_EQ(2u, gs.checked[WL_NV2A_BUFGUARD_RING]);
    ASSERT_EQ(1u, gs.changed[WL_NV2A_BUFGUARD_RING]);
    // off: nothing watched
    wl_nv2a_bufguard_set_on(false);
    wl_nv2a_bufguard_submit(WL_NV2A_BUFGUARD_RING, ring, 96, 31, 9);
    wl_nv2a_bufguard_stats(&gs);
    ASSERT_EQ(2u, gs.watched[WL_NV2A_BUFGUARD_RING]);
    wl_nv2a_bufguard_set_on(true);
    wl_nv2a_bufguard_reset();
    t_destroy(&g_guest);
    free(cache);
    PASS();
}

SUITE(vcache_suite) {
    RUN_TEST(the_buffer_guard_sees_stores_under_the_gpu);
    RUN_TEST(the_paired_colour_byte_is_the_generic_one);
    RUN_TEST(pending_copies_freed_by_waiting_for_the_gpu);
    RUN_TEST(a_slow_gpu_keeps_what_it_may_still_read);
    RUN_TEST(a_timed_out_wait_frees_nothing);
    RUN_TEST(a_source_written_during_a_wait_is_checked_again);
    RUN_TEST(each_kind_converted_as_the_fetch_widens_it);
    RUN_TEST(a_position_arrays_box_made_at_its_conversion);
    RUN_TEST(a_colour_word_is_its_components_bytes);
    RUN_TEST(found_again_checked_once_a_frame_rewritten_twice_not_kept);
    RUN_TEST(overlapped_frames_keep_the_frame_befores_arrays);
    RUN_TEST(the_watch_answers_for_an_array_not_written);
    RUN_TEST(a_rewrite_without_room_is_not_answered_stale);
    RUN_TEST(two_ranges_met_as_one_and_the_least_recent_evicted);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(vcache_suite);
    GREATEST_MAIN_END();
}
