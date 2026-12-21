// SPDX-License-Identifier: MIT
// The PS2's displayed picture on the Wii's screen (wl_ps2_video.h): an RGB565 texture drawn as one quad.
#include "ps2/host/video/wl_ps2_video.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/codec/gx_tex.h"
#include "wl/platform/mem.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/platform.h"
#include "wl/platform/tev.h"
#if !defined(__wii__)
#include "wl/gxsoft/gxsoft.h"
#endif

#define TAG "ps2video"
#define SCREEN_W 640u
#define SCREEN_H 480u

// ---- placement --------------------------------------------------------------------------------

void wl_ps2_video_fit(uint32_t w, uint32_t h, uint32_t screen_w, uint32_t screen_h, WlPs2VideoRect *out) {
    memset(out, 0, sizeof *out);
    if (w == 0u || h == 0u || screen_w == 0u || screen_h == 0u) {
        return;
    }
    uint32_t lines = h <= screen_h / 2u ? h * 2u : h; // a field or a non-interlaced mode: lines doubled
    if (lines > screen_h) {
        lines = screen_h; // (PAL's 512 lines on a 480-line screen: squeezed)
    }
    out->x = 0;
    out->w = (uint16_t)screen_w;
    out->h = (uint16_t)lines;
    out->y = (uint16_t)((screen_h - lines) / 2u);
}

// ---- the texture --------------------------------------------------------------------------------

// Each channel's share of the 565 word, from wl/codec's encoder (its rounding to the nearest). Each
// table is reached through a pointer the compiler cannot see through, so that a lookup is a rotate-and-mask
// and an indexed load (lhzx) rather than an address added to a constant.
static uint16_t g_r565[256], g_g565[256], g_b565[256];
static const uint16_t *volatile g_r_tab = g_r565, *volatile g_g_tab = g_g565, *volatile g_b_tab = g_b565;
static bool g_tables;

static void build_tables(void) {
    if (g_tables) {
        return;
    }
    for (uint32_t i = 0; i < 256u; i++) {
        const uint8_t r[4] = {(uint8_t)i, 0, 0, 255}, g[4] = {0, (uint8_t)i, 0, 255}, b[4] = {0, 0, (uint8_t)i, 255};
        g_r565[i] = wl_gxc_rgb565_encode(r);
        g_g565[i] = wl_gxc_rgb565_encode(g);
        g_b565[i] = wl_gxc_rgb565_encode(b);
    }
    g_tables = true;
}

static inline uint32_t to565(const uint16_t *r, const uint16_t *g, const uint16_t *b, uint32_t c) {
    return (uint32_t)r[c & 0xFFu] | g[(c >> 8) & 0xFFu] | b[(c >> 16) & 0xFFu];
}

// Two texels as the word GX reads (big-endian): one store a pair, where byte stores would be four
static inline uint32_t pair_be(uint32_t first, uint32_t second) {
    const uint32_t v = (first << 16) | second;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return v;
#else
    return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
#endif
}

size_t wl_ps2_video_rgb565_bytes(uint32_t w, uint32_t h) {
    if (w == 0u || h == 0u || w > WL_PS2_VIDEO_MAX_DIM || h > WL_PS2_VIDEO_MAX_DIM) {
        return 0;
    }
    return (size_t)((w + 3u) & ~3u) * ((h + 3u) & ~3u) * 2u;
}

size_t wl_ps2_video_encode_rgb565(const uint32_t *rgba, uint32_t w, uint32_t h, uint32_t stride, void *dst,
                                  size_t cap) {
    const size_t bytes = wl_ps2_video_rgb565_bytes(w, h);
    if (bytes == 0u || rgba == NULL || dst == NULL || ((uintptr_t)dst & 3u) != 0u || stride < w ||
        cap < bytes) {
        return 0;
    }
    build_tables();
    uint32_t *out = (uint32_t *)dst;
    const uint16_t *rt = g_r_tab, *gt = g_g_tab, *bt = g_b_tab;
    const uint32_t whole = w & ~3u; // columns in tiles with no padding
    for (uint32_t ty = 0; ty < h; ty += 4u) {
        const uint32_t *row[4];
        for (uint32_t k = 0; k < 4u; k++) {
            row[k] = rgba + (size_t)(ty + k < h ? ty + k : h - 1u) * stride;
        }
        uint32_t tx = 0;
        for (; tx < whole; tx += 4u) {
            for (uint32_t k = 0; k < 4u; k++) {
                const uint32_t *p = row[k] + tx;
                out[0] = pair_be(to565(rt, gt, bt, p[0]), to565(rt, gt, bt, p[1]));
                out[1] = pair_be(to565(rt, gt, bt, p[2]), to565(rt, gt, bt, p[3]));
                out += 2;
            }
        }
        if (tx < w) { // the last tile, its columns past the picture the last column's
            const uint32_t x1 = tx + 1u < w ? tx + 1u : w - 1u, x2 = tx + 2u < w ? tx + 2u : w - 1u;
            const uint32_t x3 = tx + 3u < w ? tx + 3u : w - 1u;
            for (uint32_t k = 0; k < 4u; k++) {
                const uint32_t *p = row[k];
                out[0] = pair_be(to565(rt, gt, bt, p[tx]), to565(rt, gt, bt, p[x1]));
                out[1] = pair_be(to565(rt, gt, bt, p[x2]), to565(rt, gt, bt, p[x3]));
                out += 2;
            }
        }
    }
    return bytes;
}

// ---- presenting -------------------------------------------------------------------------------------

static struct {
    bool up;
    void *tex;          // the texture's memory, tex_cap bytes, 32-byte aligned
    size_t tex_cap;
    bool tex_tagged;    // from WL_TAG_ASSET (else the C heap)
    bool drawn;         // a frame was drawn from it: its fence must pass before it is rewritten
    uint32_t fence;
    WlPs2VideoStats st;
#if !defined(__wii__)
    char dump_dir[256];
    uint32_t dump_every, dump_seen, dump_written;
#endif
} g;

WlResult wl_ps2_video_init(void) {
    if (g.up) {
        return WL_OK;
    }
    WlResult r = wl_platform_video_init();
    if (r != WL_OK) {
        WL_LOG_E(TAG, "video did not start: %s", wl_result_name(r));
        return r;
    }
    if (!wl_gx_ready() && (r = wl_gx_init()) != WL_OK) {
        WL_LOG_E(TAG, "GX did not start: %s", wl_result_name(r));
        return r;
    }
    build_tables();
    g.up = true;
    WL_LOG_I(TAG, "up: frames as RGB565 textures on a 640x480 quad");
    return WL_OK;
}

static void free_texture(void) {
    if (g.tex != NULL) {
        if (g.tex_tagged) {
            wl_mem_free(g.tex);
        } else {
            free(g.tex);
        }
    }
    g.tex = NULL;
    g.tex_cap = 0;
}

static bool texture_for(size_t bytes) {
    if (bytes <= g.tex_cap) {
        return true;
    }
    if (g.drawn) {
        wl_gx_fence_wait(g.fence);
    }
    free_texture();
    const size_t cap = (bytes + 31u) & ~(size_t)31u;
    if (wl_mem_ready()) {
        g.tex = WL_MEM_ALLOC_GPU(WL_TAG_ASSET, cap);
        g.tex_tagged = g.tex != NULL;
    }
    if (g.tex == NULL) {
        g.tex = aligned_alloc(32, cap);
        g.tex_tagged = false;
    }
    if (g.tex == NULL) {
        WL_LOG_E(TAG, "no memory for a %u-byte texture", (unsigned)cap);
        return false;
    }
    g.tex_cap = cap;
    return true;
}

// The frame: the texture on one quad over `at`, through GX's direct layer (the state set whole: the
// one wl/gxsoft draws on the host, as the console's GX draws it), the rest of the screen black.
static void draw_quad(const WlGxTexObj *tex, const WlPs2VideoRect *at, float u1, float v1) {
    static const WlGxDirectLayout layout = {.texcoords = 1u}; // a position and texture coordinate 0
    WlTevProgram tev;
    float m[4][4];
    WlGxDirectVertex v[4];

    wl_gx_begin_frame(0x000000FFu);
    wl_gx_direct_begin();
    wl_gx_direct_layout(&layout);
    wl_tev_recipe(&tev, WL_GX_RECIPE_TEX_REPLACE);
    wl_tev_apply(&tev);
    memset(m, 0, sizeof m); // (pixels, y down: wl/platform's quads' projection)
    m[0][0] = 2.0f / (float)SCREEN_W;
    m[0][3] = -1.0f;
    m[1][1] = -2.0f / (float)SCREEN_H;
    m[1][3] = 1.0f;
    m[2][2] = 1.0f;
    m[3][3] = 1.0f;
    wl_gx_direct_projection((const float (*)[4])m, true);
    wl_gx_direct_viewport(0.0f, 0.0f, (float)SCREEN_W, (float)SCREEN_H);
    wl_gx_direct_scissor(0, 0, SCREEN_W, SCREEN_H);
    wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    wl_gx_direct_alpha_compare(WL_GX_ALWAYS, 0);
    wl_gx_direct_cull(WL_GX_CULL_NONE);
    wl_gx_direct_color_update(true, true);
    wl_gx_direct_zmode(false, WL_GX_ALWAYS, false);
    wl_gx_direct_texture_invalidate(); // (the texels were rewritten in place)
    wl_gx_direct_texture(0, tex, NULL, NULL);
    const float x0 = (float)at->x, y0 = (float)at->y, x1 = (float)(at->x + at->w), y1 = (float)(at->y + at->h);
    const float corner[4][4] = {{x0, y0, 0.0f, 0.0f}, {x1, y0, u1, 0.0f}, {x1, y1, u1, v1}, {x0, y1, 0.0f, v1}};
    memset(v, 0, sizeof v);
    for (int i = 0; i < 4; i++) {
        v[i].position[0] = corner[i][0];
        v[i].position[1] = corner[i][1];
        v[i].texcoord[0][0] = corner[i][2];
        v[i].texcoord[0][1] = corner[i][3];
    }
    wl_gx_direct_draw(WL_GX_DIRECT_QUADS, v, 4);
}

void wl_ps2_video_present(const uint32_t *rgba, int w, int h, int stride) {
    if (!g.up || rgba == NULL || w <= 0 || h <= 0 || stride < w || (uint32_t)w > WL_PS2_VIDEO_MAX_DIM ||
        (uint32_t)h > WL_PS2_VIDEO_MAX_DIM) {
        g.st.dropped++;
        return;
    }
    const uint32_t uw = (uint32_t)w, uh = (uint32_t)h;
    const size_t bytes = wl_ps2_video_rgb565_bytes(uw, uh);
    if (!texture_for(bytes)) {
        g.st.dropped++;
        return;
    }
    if (g.drawn) {
        wl_gx_fence_wait(g.fence); // (the GPU has read the last frame's texels before they are rewritten)
    }
    wl_ps2_video_encode_rgb565(rgba, uw, uh, (uint32_t)stride, g.tex, g.tex_cap);
    wl_gpu_buffer_commit(g.tex, bytes);

    WlPs2VideoRect at;
    wl_ps2_video_fit(uw, uh, SCREEN_W, SCREEN_H, &at);
    // a texel to a pixel (or a line to two) sampled nearest, its picture exactly; any other scale linear
    const bool whole = at.w == uw && (at.h == uh || at.h == 2u * uh);
    const uint32_t tw = (uw + 3u) & ~3u, th = (uh + 3u) & ~3u;
    WlGxTexObj tex;
    if (wl_gx_tex_init(&tex, g.tex, tw, th, WL_GX_TEX_RGB565, false, !whole) != WL_OK) {
        g.st.dropped++;
        return;
    }
    draw_quad(&tex, &at, (float)uw / (float)tw, (float)uh / (float)th);
    g.fence = wl_gx_fence();
    g.drawn = true;
    wl_gx_end_frame();

    g.st.presented++;
    g.st.last_w = (uint16_t)uw;
    g.st.last_h = (uint16_t)uh;
    g.st.x = at.x;
    g.st.y = at.y;
    g.st.w = at.w;
    g.st.h = at.h;
}

void wl_ps2_video_stats(WlPs2VideoStats *out) {
    *out = g.st;
}

// ---- the host's frames ----------------------------------------------------------------------------

#if defined(__wii__)
WlResult wl_ps2_video_set_dump(const char *dir, uint32_t every) {
    (void)dir;
    (void)every;
    return WL_ERR_UNSUPPORTED;
}
#else
static void dump_frame(void *user, const uint8_t *rgba, uint32_t width, uint32_t height) {
    (void)user;
    if (g.dump_dir[0] == '\0' || g.dump_every == 0u || g.dump_seen++ % g.dump_every != 0u) {
        return;
    }
    char path[300];
    snprintf(path, sizeof path, "%s/frame_%05u.ppm", g.dump_dir, (unsigned)g.dump_written);
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        WL_LOG_W(TAG, "cannot write %s", path);
        return;
    }
    fprintf(f, "P6\n%u %u\n255\n", (unsigned)width, (unsigned)height);
    for (size_t i = 0; i < (size_t)width * height; i++) {
        fwrite(rgba + i * 4u, 1, 3, f);
    }
    fclose(f);
    g.dump_written++;
}

WlResult wl_ps2_video_set_dump(const char *dir, uint32_t every) {
    if (dir == NULL) {
        g.dump_dir[0] = '\0';
        return WL_OK;
    }
    if (strlen(dir) >= sizeof g.dump_dir || every == 0u) {
        return WL_ERR_ARG;
    }
    if (!wl_gxsoft_attached()) {
        WlGxSoftConfig cfg;
        memset(&cfg, 0, sizeof cfg);
        cfg.frame = dump_frame;
        WlResult r = wl_gxsoft_attach(&cfg);
        if (r != WL_OK) {
            return r;
        }
    }
    snprintf(g.dump_dir, sizeof g.dump_dir, "%s", dir);
    g.dump_every = every;
    g.dump_seen = 0;
    return WL_OK;
}
#endif
