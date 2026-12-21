// SPDX-License-Identifier: MIT
// The device's memory (xbox/d3d8/device/memory.c): the arena's allocator, textures that do not all fit in the
// arena a device is given (the least recently used given back, every draw still textured), a texture larger than
// the arena, and draws longer than the vertices GX is sent at a time (strips and fans in pieces).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "wl/base/endian.h"
#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/platform.h"
#include "xbox/d3d8/d3d8.h"
#include "xbox/d3d8/device/d3d8_internal.h"
#include "xbox/d3d8/device/device.h"

enum { BASE = 0x10000u, ARENA = 0x100000u, W = 640, H = 480 };
enum { VB = BASE + 0x1000u, TEX = BASE + 0x20000u };

static uint8_t *g_arena;
static uint8_t *g_gpu; // the device's own memory (WlD3d8Config.arena)
static uint8_t g_frame[W * H * 4];
static WlD3d8Device *g_dev;

static void *arena_ptr(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx;
    if (va < BASE || va - BASE > ARENA || bytes > ARENA - (va - BASE)) {
        return NULL;
    }
    return g_arena + (va - BASE);
}

static void put32(uint32_t va, uint32_t v) {
    wl_wr_le32(g_arena + (va - BASE), v);
}

static void putf(uint32_t va, float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    put32(va, u);
}

// a device given `gpu_bytes` of memory of its own (0: the heap)
static void begin(uint32_t gpu_bytes) {
    WlGxSoftConfig soft;
    WlD3d8Config cfg;

    g_arena = calloc(1, ARENA);
    g_gpu = gpu_bytes != 0 ? aligned_alloc(32, gpu_bytes) : NULL;
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    cfg.arena = g_gpu;
    cfg.arena_bytes = gpu_bytes;
    (void)wl_d3d8_create(&cfg, &g_dev);
}

static void end(void) {
    wl_d3d8_destroy(g_dev);
    g_dev = NULL;
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(g_arena);
    free(g_gpu);
    g_arena = NULL;
    g_gpu = NULL;
}

static void present(void) {
    wl_d3d8_present(g_dev);
    (void)wl_d3d8_read_frame(g_dev, g_frame, W, H);
}

static uint32_t px(int x, int y) {
    const uint8_t *p = g_frame + ((size_t)y * W + (size_t)x) * 4u;
    return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}

static bool near_rgb(uint32_t got, uint32_t want) {
    int k;

    for (k = 0; k < 3; k++) {
        int a = (int)((got >> (8 * k)) & 0xFFu), b = (int)((want >> (8 * k)) & 0xFFu);

        if (abs(a - b) > 2) {
            return false;
        }
    }
    return true;
}

#define ASSERT_PX(x, y, want)                                                                                  \
    do {                                                                                                       \
        uint32_t got_ = px((x), (y));                                                                          \
        if (!near_rgb(got_, (want))) {                                                                         \
            fprintf(stderr, "line %d: pixel (%d, %d) %06X, want %06X\n", __LINE__, (int)(x), (int)(y), (unsigned)got_, \
                    (unsigned)(want));                                                                         \
            FAIL();                                                                                            \
        }                                                                                                      \
    } while (0)

// a pre-transformed vertex (XYZRHW | DIFFUSE | TEX1): 28 bytes
static uint32_t rhw_vertex(uint32_t va, float x, float y, uint32_t argb, float u, float v) {
    putf(va, x);
    putf(va + 4, y);
    putf(va + 8, 0.5f * 16777215.0f);
    putf(va + 12, 1.0f);
    put32(va + 16, argb);
    putf(va + 20, u);
    putf(va + 24, v);
    return va + 28u;
}

enum { FVF_RHW = 0x004 | 0x040 | 0x100 };

// ---- the arena ---------------------------------------------------------------------------------------

TEST the_arena_gives_aligned_pieces_from_both_ends(void) {
    uint8_t *raw = malloc(4096 + 64);
    D3d8Block blocks[4];
    D3d8Arena a;
    uint8_t *base, *p, *q, *r, *s;

    ASSERT(raw != NULL);
    d3d8_arena_init(&a, raw + 5, 4096 + 32, blocks, 4);
    base = a.base;
    ASSERT(base != NULL);
    ASSERT_EQ(0u, (unsigned)((uintptr_t)base & 31u));
    ASSERT(base >= raw + 5 && a.bytes % 32u == 0 && base + a.bytes <= raw + 5 + 4096 + 32);
    ASSERT_EQ(4096u, a.bytes);
    p = d3d8_arena_alloc(&a, 100, false); // 128 bytes at the bottom
    q = d3d8_arena_alloc(&a, 64, true);   // at the top
    ASSERT_EQ(base, p);
    ASSERT_EQ(base + 4096 - 64, q);
    ASSERT_EQ(192u, a.used);
    ASSERT_EQ(4096u - 192u, d3d8_arena_largest(&a));
    r = d3d8_arena_alloc(&a, 32, false);
    ASSERT_EQ(base + 128, r);
    ASSERT(d3d8_arena_free(&a, p));
    // the gap at the bottom taken again by what fits it, the rest after r
    s = d3d8_arena_alloc(&a, 96, false);
    ASSERT_EQ(base, s);
    ASSERT_EQ(NULL, d3d8_arena_alloc(&a, 4096, false)); // (larger than any gap)
    p = d3d8_arena_alloc(&a, 1000, true);
    ASSERT_EQ(base + 4096 - 64 - 1024, p);
    ASSERT_EQ(NULL, d3d8_arena_alloc(&a, 32, false)); // (four pieces: the records full)
    ASSERT_FALSE(d3d8_arena_free(&a, raw + 4096 + 63)); // (not the arena's)
    ASSERT(d3d8_arena_free(&a, base + 8));              // (the arena's, not a piece: nothing given back)
    ASSERT_EQ(4u, a.count);
    ASSERT(d3d8_arena_free(&a, q));
    ASSERT(d3d8_arena_free(&a, r));
    ASSERT(d3d8_arena_free(&a, s));
    ASSERT(d3d8_arena_free(&a, p));
    ASSERT_EQ(0u, a.count);
    ASSERT_EQ(0u, a.used);
    ASSERT_EQ(4096u, d3d8_arena_largest(&a));
    ASSERT_EQ(96u + 32u + 64u + 1024u, a.peak);
    d3d8_arena_init(&a, raw, 16, blocks, 4); // (too small for one piece: none)
    ASSERT_EQ(NULL, a.base);
    ASSERT_EQ(NULL, d3d8_arena_alloc(&a, 32, false));
    free(raw);
    PASS();
}

// ---- textures in an arena too small for a frame's --------------------------------------------------------

enum { TEX_SIDE = 64, TEX_BYTES = TEX_SIDE * TEX_SIDE * 4, QUADS = 20 };

static uint32_t quad_color(int i) {
    return (uint32_t)(i * 12) << 16 | (uint32_t)(255 - i * 12) << 8 | (uint32_t)((i * 37) & 0xFF);
}

// texture i (64 x 64 A8R8G8B8 of one colour) at TEX + i * TEX_BYTES
static void solid_texture(int i, WlD3d8Image *im) {
    uint32_t va = TEX + (uint32_t)i * TEX_BYTES, k;

    for (k = 0; k < TEX_SIDE * TEX_SIDE; k++) {
        put32(va + 4u * k, 0xFF000000u | quad_color(i));
    }
    memset(im, 0, sizeof *im);
    im->key = 0x8000u + (uint32_t)i;
    im->data_va = va;
    im->format = 0x2u << 4 | 0x06u << 8 | 1u << 16 | 6u << 20 | 6u << 24;
}

static void quad_xy(int i, int *x, int *y) {
    *x = 10 + (i % 5) * 120;
    *y = 10 + (i / 5) * 110;
}

static void draw_quads(void) {
    int i;

    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    for (i = 0; i < QUADS; i++) {
        WlD3d8Image im;
        uint32_t va;
        int x, y;

        solid_texture(i, &im);
        wl_d3d8_set_texture(g_dev, 0, &im);
        quad_xy(i, &x, &y);
        va = rhw_vertex(VB, (float)x, (float)y, 0xFFFFFFFFu, 0, 0);
        va = rhw_vertex(va, (float)x + 100, (float)y, 0xFFFFFFFFu, 1, 0);
        va = rhw_vertex(va, (float)x, (float)y + 100, 0xFFFFFFFFu, 0, 1);
        (void)rhw_vertex(va, (float)x + 100, (float)y + 100, 0xFFFFFFFFu, 1, 1);
        wl_d3d8_draw_vertices_up(g_dev, 6, 4, VB, 28);
    }
}

TEST textures_that_do_not_fit_are_given_back(void) {
    WlD3d8MemoryStats ms;
    WlD3d8Stats st;
    int frame, i;

    // room for about six of the twenty 16 KB copies
    begin(100u << 10);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_fvf(g_dev, FVF_RHW);
    for (frame = 0; frame < 2; frame++) {
        draw_quads();
        present();
        for (i = 0; i < QUADS; i++) {
            int x, y;

            quad_xy(i, &x, &y);
            ASSERT_PX(x + 50, y + 50, quad_color(i));
            ASSERT_PX(x + 2, y + 97, quad_color(i));
        }
    }
    wl_d3d8_stats(g_dev, &st);
    ASSERT_EQ(0u, st.unsupported);
    wl_d3d8_memory_stats(g_dev, &ms);
    ASSERT_EQ(100u << 10, ms.arena_bytes);
    ASSERT(ms.peak <= ms.arena_bytes);
    ASSERT(ms.evicted >= 2u * QUADS - 8u);
    ASSERT(ms.evicted_live > 0u); // (a frame's own textures given back: the arena smaller than a frame's)
    ASSERT_EQ(0u, ms.failed);
    end();
    PASS();
}

TEST the_heap_without_an_arena(void) {
    WlD3d8MemoryStats ms;
    int i;

    begin(0);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_fvf(g_dev, FVF_RHW);
    draw_quads();
    present();
    for (i = 0; i < QUADS; i++) {
        int x, y;

        quad_xy(i, &x, &y);
        ASSERT_PX(x + 50, y + 50, quad_color(i));
    }
    wl_d3d8_memory_stats(g_dev, &ms);
    ASSERT_EQ(0u, ms.arena_bytes);
    ASSERT_EQ(0u, ms.evicted);
    end();
    PASS();
}

TEST a_texture_larger_than_the_arena_is_not_drawn(void) {
    WlD3d8MemoryStats ms;
    WlD3d8Image im;
    WlD3d8Stats st;
    uint32_t va;

    begin(48u << 10);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_fvf(g_dev, FVF_RHW);
    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    // 128 x 128 (64 KB as GX's RGBA8): no room
    solid_texture(0, &im);
    im.format = 0x2u << 4 | 0x06u << 8 | 1u << 16 | 7u << 20 | 7u << 24;
    wl_d3d8_set_texture(g_dev, 0, &im);
    va = rhw_vertex(VB, 10, 10, 0xFFFFFFFFu, 0, 0);
    va = rhw_vertex(va, 110, 10, 0xFFFFFFFFu, 1, 0);
    va = rhw_vertex(va, 10, 110, 0xFFFFFFFFu, 0, 1);
    (void)rhw_vertex(va, 110, 110, 0xFFFFFFFFu, 1, 1);
    wl_d3d8_draw_vertices_up(g_dev, 6, 4, VB, 28);
    wl_d3d8_stats(g_dev, &st);
    ASSERT(st.unsupported > 0u);
    wl_d3d8_memory_stats(g_dev, &ms);
    ASSERT(ms.failed > 0u);
    // one that fits, drawn
    solid_texture(1, &im);
    wl_d3d8_set_texture(g_dev, 0, &im);
    va = rhw_vertex(VB, 200, 10, 0xFFFFFFFFu, 0, 0);
    va = rhw_vertex(va, 300, 10, 0xFFFFFFFFu, 1, 0);
    va = rhw_vertex(va, 200, 110, 0xFFFFFFFFu, 0, 1);
    (void)rhw_vertex(va, 300, 110, 0xFFFFFFFFu, 1, 1);
    wl_d3d8_draw_vertices_up(g_dev, 6, 4, VB, 28);
    present();
    ASSERT_PX(250, 60, quad_color(1));
    end();
    PASS();
}

// ---- long strips and fans: GX sent them in pieces ----------------------------------------------------------

enum { STRIP_PAIRS = 1001 }; // 2002 vertices: three pieces

static void strip_band(void) {
    uint32_t va = VB;
    int k;

    for (k = 0; k < STRIP_PAIRS; k++) {
        float x = 20.0f + 600.0f * (float)k / (float)(STRIP_PAIRS - 1);

        va = rhw_vertex(va, x, 200, 0xFF00FF00u, 0, 0);
        va = rhw_vertex(va, x, 260, 0xFF00FF00u, 0, 0);
    }
}

TEST a_long_strip_keeps_its_winding(void) {
    uint32_t cull[2] = {0x900u, 0x901u}, drawn = 0;
    WlD3d8Stats st;
    int c, x;

    begin(2u << 20); // (the vertices' scratch: 256 bytes a vertex as the programs read them)
    wl_d3d8_set_fvf(g_dev, FVF_RHW);
    wl_d3d8_set_texture(g_dev, 0, NULL);
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 2); // SELECTARG1
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG1, 0); // DIFFUSE
    strip_band();
    for (c = 0; c < 2; c++) {
        bool all = true, none = true;

        wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, cull[c]);
        wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
        wl_d3d8_draw_vertices_up(g_dev, 6, 2u * STRIP_PAIRS, VB, 28);
        present();
        for (x = 25; x < 620; x += 7) {
            bool on = near_rgb(px(x, 230), 0x00FF00u);

            all = all && on;
            none = none && !on;
        }
        // (one culling mode keeps every triangle, the other none: a piece begun on an odd vertex would flip)
        ASSERT(all || none);
        drawn += all ? 1u : 0u;
        ASSERT_PX(320, 190, 0x000000u);
        ASSERT_PX(320, 270, 0x000000u);
    }
    ASSERT_EQ(1u, drawn);
    // no culling: drawn whole
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    wl_d3d8_draw_vertices_up(g_dev, 6, 2u * STRIP_PAIRS, VB, 28);
    present();
    for (x = 25; x < 620; x += 7) {
        ASSERT_PX(x, 205, 0x00FF00u);
        ASSERT_PX(x, 255, 0x00FF00u);
    }
    wl_d3d8_stats(g_dev, &st);
    ASSERT_EQ(0u, st.unsupported);
    end();
    PASS();
}

enum { FAN_RIM = 1601 };

TEST a_long_fan_and_list(void) {
    uint32_t va = VB;
    WlD3d8Stats st;
    int k;

    begin(2u << 20); // (the vertices' scratch: 256 bytes a vertex as the programs read them)
    wl_d3d8_set_fvf(g_dev, FVF_RHW);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLOROP, 2); // SELECTARG1
    wl_d3d8_set_texture_stage_state(g_dev, 0, WL_D3D8_TSS_COLORARG1, 0); // DIFFUSE
    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    // a disc: the centre and 1601 points round it (the last the first again)
    va = rhw_vertex(va, 320, 240, 0xFFFF0000u, 0, 0);
    for (k = 0; k < FAN_RIM; k++) {
        float a = 6.2831853f * (float)k / (float)(FAN_RIM - 1);

        va = rhw_vertex(va, 320.0f + 150.0f * cosf(a), 240.0f + 150.0f * sinf(a), 0xFFFF0000u, 0, 0);
    }
    wl_d3d8_draw_vertices_up(g_dev, 7, 1u + FAN_RIM, VB, 28);
    present();
    for (k = 0; k < 36; k++) {
        float a = 6.2831853f * (float)k / 36.0f;

        ASSERT_PX((int)(320.0f + 100.0f * cosf(a)), (int)(240.0f + 100.0f * sinf(a)), 0xFF0000u);
        ASSERT_PX((int)(320.0f + 160.0f * cosf(a)), (int)(240.0f + 160.0f * sinf(a)), 0x000000u);
    }
    // a list of 700 triangles (2100 vertices), small squares' halves along a row
    wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
    va = VB;
    for (k = 0; k < 700; k++) {
        float x = 10.0f + 0.88f * (float)k;

        va = rhw_vertex(va, x, 300, 0xFF0000FFu, 0, 0);
        va = rhw_vertex(va, x + 2.0f, 300, 0xFF0000FFu, 0, 0);
        va = rhw_vertex(va, x, 320, 0xFF0000FFu, 0, 0);
    }
    wl_d3d8_draw_vertices_up(g_dev, 5, 2100, VB, 28);
    present();
    for (k = 12; k < 620; k += 9) {
        ASSERT_PX(k, 302, 0x0000FFu);
    }
    wl_d3d8_stats(g_dev, &st);
    ASSERT_EQ(0u, st.unsupported);
    end();
    PASS();
}

// ---- two headers of one texture (texmem) ----------------------------------------------------------------

enum { TWIN_SIDE = 128, TWIN_BYTES = TWIN_SIDE * TWIN_SIDE * 4, TWIN_FRAMES = 8 };

// frame f draws a quad with header f % 2 of one 128 x 128 A8R8G8B8 texture (Halo's d40: two headers of a 640 x 480
// picture, drawn in turn a frame each); the arena holds one 64 KB copy, not two. The frames' FNV hashes to `sums`.
static void twin_frames(bool old, uint32_t sums[TWIN_FRAMES]) {
    uint32_t k;
    int f;

    begin(100u << 10);
    wl_d3d8_set_texmem_old(old);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_fvf(g_dev, FVF_RHW);
    for (k = 0; k < TWIN_SIDE * TWIN_SIDE; k++) {
        put32(TEX + 4u * k, 0xFF000000u | (k * 2654435761u >> 8)); // (texels of many colours)
    }
    for (f = 0; f < TWIN_FRAMES; f++) {
        WlD3d8Image im;
        uint32_t va, h = 2166136261u;
        size_t i;

        memset(&im, 0, sizeof im);
        im.key = 0x9000u + 0x30u * (uint32_t)(f & 1);
        im.data_va = TEX;
        im.format = 0x2u << 4 | 0x06u << 8 | 1u << 16 | 7u << 20 | 7u << 24;
        wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
        wl_d3d8_set_texture(g_dev, 0, &im);
        va = rhw_vertex(VB, 10.0f, 10.0f, 0xFFFFFFFFu, 0, 0);
        va = rhw_vertex(va, 266.0f, 10.0f, 0xFFFFFFFFu, 1, 0);
        va = rhw_vertex(va, 10.0f, 266.0f, 0xFFFFFFFFu, 0, 1);
        (void)rhw_vertex(va, 266.0f, 266.0f, 0xFFFFFFFFu, 1, 1);
        wl_d3d8_draw_vertices_up(g_dev, 6, 4, VB, 28);
        present();
        for (i = 0; i < sizeof g_frame; i++) {
            h = (h ^ g_frame[i]) * 16777619u;
        }
        sums[f] = h;
    }
}

TEST two_headers_of_one_texture_share_its_copy(void) {
    uint32_t now[TWIN_FRAMES], before[TWIN_FRAMES];
    WlD3d8MemoryStats ms;
    WlD3d8DrawStats ds;
    int f;

    twin_frames(false, now);
    wl_d3d8_memory_stats(g_dev, &ms);
    wl_d3d8_draw_stats(g_dev, &ds);
    ASSERT_EQ(1u, ds.textures_made);
    ASSERT_EQ(0u, ms.evicted);
    ASSERT_EQ((uint32_t)TWIN_FRAMES - 1u, ds.textures_shared);
    end();
    // the switch d3d8texmemold: a copy each, the one not drawn given back for the other, every frame
    twin_frames(true, before);
    wl_d3d8_memory_stats(g_dev, &ms);
    wl_d3d8_draw_stats(g_dev, &ds);
    wl_d3d8_set_texmem_old(false);
    ASSERT_EQ((uint32_t)TWIN_FRAMES, ds.textures_made);
    ASSERT_EQ((uint32_t)TWIN_FRAMES - 1u, ms.evicted);
    ASSERT_EQ(0u, ds.textures_shared);
    end();
    for (f = 0; f < TWIN_FRAMES; f++) {
        ASSERT_EQ(before[f], now[f]); // (the same pictures)
        ASSERT_EQ(now[0], now[f]);
    }
    PASS();
}

// evictroom: ten 16 KB copies fill the arena's bottom, then a frame draws the odd ones and a 64 KB texture. The least
// recently used first (the switch d3d8evictroomold) gives back the five even ones, each a hole of its own, then odd
// ones the frame drew until a hole is large enough; the default gives back the few around one place that make it.
enum { ROOM_BIG = 128, ROOM_BIG_VA = TEX + 24u * TEX_BYTES };

static void room_quad(int i, const WlD3d8Image *im, int x, int y) {
    uint32_t va;

    wl_d3d8_set_texture(g_dev, 0, im);
    va = rhw_vertex(VB, (float)x, (float)y, 0xFFFFFFFFu, 0, 0);
    va = rhw_vertex(va, (float)x + 40, (float)y, 0xFFFFFFFFu, 1, 0);
    va = rhw_vertex(va, (float)x, (float)y + 40, 0xFFFFFFFFu, 0, 1);
    (void)rhw_vertex(va, (float)x + 40, (float)y + 40, 0xFFFFFFFFu, 1, 1);
    wl_d3d8_draw_vertices_up(g_dev, 6, 4, VB, 28);
    (void)i;
}

static uint32_t room_frames(bool old, bool *right) {
    WlD3d8MemoryStats ms;
    WlD3d8Image big;
    uint32_t k;
    int frame, i;

    begin(208u << 10); // (the ten small copies, and 48 KB above them)
    wl_d3d8_set_evictroom_old(old);
    wl_d3d8_set_render_state(g_dev, WL_D3D8_RS_CULLMODE, 0);
    wl_d3d8_set_fvf(g_dev, FVF_RHW);
    for (k = 0; k < ROOM_BIG * ROOM_BIG; k++) {
        put32(ROOM_BIG_VA + 4u * k, 0xFF20C0E0u);
    }
    memset(&big, 0, sizeof big);
    big.key = 0x9000u;
    big.data_va = ROOM_BIG_VA;
    big.format = 0x2u << 4 | 0x06u << 8 | 1u << 16 | 7u << 20 | 7u << 24;
    *right = true;
    for (frame = 0; frame < 3; frame++) {
        WlD3d8Image im;

        wl_d3d8_clear(g_dev, 0, NULL, 0xF1u, 0xFF000000u, 1.0f, 0);
        for (i = 0; i < 10; i++) {
            if (frame == 0 || (i & 1) != 0) {
                solid_texture(i, &im);
                room_quad(i, &im, 10 + 50 * i, 10);
            }
        }
        if (frame != 0) {
            room_quad(10, &big, 10, 100);
        }
        present();
        for (i = 0; i < 10; i++) {
            if (frame == 0 || (i & 1) != 0) {
                *right = *right && near_rgb(px(30 + 50 * i, 30), quad_color(i));
            }
        }
        *right = *right && (frame == 0 || near_rgb(px(30, 120), 0x20C0E0u));
    }
    wl_d3d8_memory_stats(g_dev, &ms);
    wl_d3d8_set_evictroom_old(false);
    end();
    return ms.evicted;
}

TEST textures_given_back_where_they_make_room(void) {
    bool right_old = false, right_new = false;
    uint32_t old = room_frames(true, &right_old), now = room_frames(false, &right_new);

    ASSERT(right_old);
    ASSERT(right_new);
    fprintf(stderr, "textures given back for room: %u the least recently used first, %u where they make it\n",
            (unsigned)old, (unsigned)now);
    ASSERT(now < old); // (7 and 5 when written)
    PASS();
}

SUITE(d3d8_memory_suite) {
    RUN_TEST(the_arena_gives_aligned_pieces_from_both_ends);
    RUN_TEST(textures_that_do_not_fit_are_given_back);
    RUN_TEST(the_heap_without_an_arena);
    RUN_TEST(a_texture_larger_than_the_arena_is_not_drawn);
    RUN_TEST(a_long_strip_keeps_its_winding);
    RUN_TEST(a_long_fan_and_list);
    RUN_TEST(two_headers_of_one_texture_share_its_copy);
    RUN_TEST(textures_given_back_where_they_make_room);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(d3d8_memory_suite);
    GREATEST_MAIN_END();
}
