// SPDX-License-Identifier: MIT
// xbox/gpu/nv2a_texture and nv2a_texcache: a texture stage's registers decoded (swizzled, linear,
// DXT, cube and P8 textures: sizes, levels, faces, palettes), textures converted into GX's formats
// and decoded back to what the NV2A would sample (the codec's exact conversions and the texel
// decoders of the rest), mip levels, a cube map's sphere map, and the cache: kept, found changed,
// evicted within its budget; checked through a write watch (no texels read while its pages see no
// store), its images in an arena of its own (room made by evicting, a texture without room not
// tried again in the frame, one with smaller levels kept from them and made whole again later); a
// capture begun inside a frame reads the textures checked before it again.
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "nv2a_test_util.h"
#include "xbox/gpu/nv2a_capture.h"
#include "xbox/gpu/nv2a_texcache.h"
#include "xbox/gpu/nv2a_arenaguard.h"
#include "xbox/gpu/nv2a_texguard.h"
#include "xbox/gpu/nv2a_texture.h"
#include "wl/platform/platform.h"

static uint32_t tex_format(uint32_t color, uint32_t log_u, uint32_t log_v, uint32_t levels, bool cube) {
    return 1u | (cube ? WL_NV2A_TEXFMT_CUBEMAP : 0) | (2u << WL_NV2A_TEXFMT_DIMENSIONS_SHIFT) |
           color << WL_NV2A_TEXFMT_COLOR_SHIFT | levels << WL_NV2A_TEXFMT_LEVELS_SHIFT |
           log_u << WL_NV2A_TEXFMT_SIZE_U_SHIFT | log_v << WL_NV2A_TEXFMT_SIZE_V_SHIFT;
}

static void set_texture(TGuest *g, unsigned stage, uint32_t offset, uint32_t format) {
    t_m1(g, WL_NV2A_K_SET_TEXTURE_OFFSET + 64 * stage, offset);
    t_m1(g, WL_NV2A_K_SET_TEXTURE_FORMAT + 64 * stage, format);
    t_m1(g, WL_NV2A_K_SET_TEXTURE_CONTROL0 + 64 * stage, 1u << 30);
}

TEST stage_registers_decoded(void) {
    TGuest g;
    WlNv2aTexture t;
    const WlNv2aKelvin *k;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    k = wl_nv2a_kelvin(g.dev);
    // a swizzled A8R8G8B8 64x32 of three levels
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 6, 5, 3, false));
    t_m1(&g, WL_NV2A_K_SET_TEXTURE_ADDRESS, WL_NV2A_WRAP_MIRROR | WL_NV2A_WRAP_CLAMP_TO_EDGE << 8);
    t_m1(&g, WL_NV2A_K_SET_TEXTURE_FILTER,
         WL_NV2A_FILTER_LINEAR_MIP_NEAREST << WL_NV2A_TEXFILTER_MIN_SHIFT | WL_NV2A_FILTER_NEAREST << WL_NV2A_TEXFILTER_MAG_SHIFT);
    // a linear X8R8G8B8 100x50, pitch 512
    set_texture(&g, 1, 0x180000, 1u | WL_NV2A_TEX_LU_X8R8G8B8 << 8 | 2u << 4);
    t_m1(&g, WL_NV2A_K_SET_TEXTURE_IMAGE_RECT + 64, 100u << 16 | 50u);
    t_m1(&g, WL_NV2A_K_SET_TEXTURE_CONTROL1 + 64, 512u << 16);
    // a DXT1 cube 16x16 of two levels (DMA B), and a P8 with a palette of 64 entries
    set_texture(&g, 2, 0x1C0000, (tex_format(WL_NV2A_TEX_L_DXT1, 4, 4, 2, true) & ~3u) | 2u);
    set_texture(&g, 3, 0x1E0000, tex_format(WL_NV2A_TEX_SZ_I8_A8R8G8B8, 3, 3, 1, false));
    t_m1(&g, WL_NV2A_K_SET_TEXTURE_PALETTE + 192, 0x1F0000u | 2u << 2);
    t_kick(&g);

    ASSERT(wl_nv2a_texture(k, 0, &t));
    ASSERT_EQ(0x100000u, t.phys);
    ASSERT_EQ(64u, t.width);
    ASSERT_EQ(32u, t.height);
    ASSERT_EQ(3u, t.levels);
    ASSERT_EQ(1u, (unsigned)t.swizzled);
    ASSERT_EQ(4u, t.texel_bytes);
    ASSERT_EQ((64u * 32u + 32u * 16u + 16u * 8u) * 4u, t.total_bytes);
    ASSERT_EQ((unsigned)WL_NV2A_WRAP_MIRROR, (unsigned)t.wrap_u);
    ASSERT_EQ((unsigned)WL_NV2A_WRAP_CLAMP_TO_EDGE, (unsigned)t.wrap_v);
    ASSERT_EQ((unsigned)WL_NV2A_FILTER_LINEAR_MIP_NEAREST, (unsigned)t.min_filter);
    ASSERT_EQ(1u, (unsigned)t.enabled);

    ASSERT(wl_nv2a_texture(k, 1, &t));
    ASSERT_EQ(1u, (unsigned)t.linear);
    ASSERT_EQ(100u, t.width);
    ASSERT_EQ(50u, t.height);
    ASSERT_EQ(512u, t.pitch);
    ASSERT_EQ(512u * 50u, t.total_bytes);

    ASSERT(wl_nv2a_texture(k, 2, &t));
    ASSERT_EQ(1u, (unsigned)t.compressed);
    ASSERT_EQ(1u, (unsigned)t.cube);
    // a face: 16x16 (16 blocks) and 8x8 (4 blocks) of 8 bytes, 160 bytes, aligned to 256
    ASSERT_EQ(256u, t.face_bytes);
    ASSERT_EQ(6u * 256u, t.total_bytes);

    ASSERT(wl_nv2a_texture(k, 3, &t));
    ASSERT_EQ(0x1F0000u, t.palette_phys);
    ASSERT_EQ(64u, t.palette_entries);
    t_destroy(&g);
    PASS();
}

// a texture's GX image decoded back to RGBA, against what wl_nv2a_texel_rgba says of the guest's
// texels (exactly, or within `slack` a channel)
static int image_matches(const WlNv2aTexture *t, const WlNv2aGxLayout *layout, const uint8_t *gx, const uint8_t *linear,
                         uint32_t pitch, int slack) {
    static uint8_t rgba[64 * 64 * 4];
    uint32_t x, y;

    if (wl_gxc_decode(layout->format, gx, layout->image_bytes, t->width, t->height, rgba) == 0) {
        return 0;
    }
    for (y = 0; y < t->height; y++) {
        for (x = 0; x < t->width; x++) {
            uint8_t want[4];
            unsigned c;

            wl_nv2a_texel_rgba(t->color, linear + y * pitch, x, NULL, want);
            for (c = 0; c < 4; c++) {
                // (an intensity texture's other channels mean what psh is told: not compared)
                if ((t->contents == WL_XBOX_PSH_TEXTURE_COLOR && c == 3) ||
                    (t->contents == WL_XBOX_PSH_TEXTURE_ALPHA && c != 3)) {
                    continue;
                }
                int d = (int)rgba[(y * t->width + x) * 4 + c] - (int)want[c];

                if (d > slack || d < -slack) {
                    return 0;
                }
            }
        }
    }
    return 1;
}

TEST conversions_sample_as_the_nv2a_would(void) {
    static const struct {
        uint8_t color;
        uint32_t bytes;
        WlGxcFormat gx;
        int slack;
    } cases[] = {
        {WL_NV2A_TEX_LU_A8R8G8B8, 4, WL_GXC_RGBA8, 0}, {WL_NV2A_TEX_LU_X8R8G8B8, 4, WL_GXC_RGBA8, 0},
        {WL_NV2A_TEX_LU_A4R4G4B4, 2, WL_GXC_RGBA8, 0}, {WL_NV2A_TEX_LU_A1R5G5B5, 2, WL_GXC_RGB5A3, 9},
        {WL_NV2A_TEX_LU_R5G6B5, 2, WL_GXC_RGB565, 0},  {WL_NV2A_TEX_LU_X1R5G5B5, 2, WL_GXC_RGB565, 4},
        {WL_NV2A_TEX_LU_A8B8G8R8, 4, WL_GXC_RGBA8, 0}, {WL_NV2A_TEX_LU_B8G8R8A8, 4, WL_GXC_RGBA8, 0},
        {WL_NV2A_TEX_LU_R8G8B8A8, 4, WL_GXC_RGBA8, 0}, {WL_NV2A_TEX_LU_G8B8, 2, WL_GXC_RGBA8, 0},
        {WL_NV2A_TEX_LC_CR8YB8CB8YA8, 2, WL_GXC_RGBA8, 0},
    };
    static uint8_t src[16 * 8 * 4];
    static uint8_t dst[16384] __attribute__((aligned(32)));
    static uint8_t scratch[65536];
    unsigned i, b;

    for (b = 0; b < sizeof src; b++) {
        src[b] = (uint8_t)(b * 37u + 11u);
    }
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        WlNv2aTexture t;
        WlNv2aGxLayout layout;

        memset(&t, 0, sizeof t);
        t.color = cases[i].color;
        t.known = 1;
        t.linear = 1;
        t.width = 16;
        t.height = 8;
        t.depth = 1;
        t.levels = 1;
        t.texel_bytes = cases[i].bytes;
        t.pitch = 16 * cases[i].bytes;
        t.total_bytes = t.face_bytes = t.pitch * 8;
        ASSERT(wl_nv2a_texture_layout(&t, false, &layout));
        ASSERT_EQ(cases[i].gx, layout.format);
        ASSERT(wl_nv2a_texture_scratch_bytes(&t, &layout) <= sizeof scratch);
        ASSERT(wl_nv2a_texture_convert(&t, &layout, src, NULL, dst, scratch));
        ASSERT(image_matches(&t, &layout, dst, src, t.pitch, cases[i].slack));
    }
    PASS();
}

TEST swizzled_levels_and_luminance(void) {
    static uint8_t src[8 * 8 + 4 * 4 + 2 * 2 + 1];
    static uint8_t dst[4096] __attribute__((aligned(32)));
    static uint8_t linear[64];
    WlNv2aTexture t;
    WlNv2aGxLayout layout;
    unsigned b;

    for (b = 0; b < sizeof src; b++) {
        src[b] = (uint8_t)(b * 13u);
    }
    memset(&t, 0, sizeof t);
    t.color = WL_NV2A_TEX_SZ_Y8;
    t.known = 1;
    t.swizzled = 1;
    t.width = t.height = 8;
    t.depth = 1;
    t.levels = 4;
    t.texel_bytes = 1;
    t.contents = WL_XBOX_PSH_TEXTURE_COLOR;
    t.total_bytes = t.face_bytes = sizeof src;
    ASSERT(wl_nv2a_texture_layout(&t, true, &layout));
    ASSERT_EQ(WL_GXC_I8, layout.format);
    ASSERT_EQ(4u, layout.levels);
    ASSERT_EQ(wl_gxc_tex_bytes(WL_GXC_I8, 8, 8) + wl_gxc_tex_bytes(WL_GXC_I8, 4, 4) + wl_gxc_tex_bytes(WL_GXC_I8, 2, 2) +
                  wl_gxc_tex_bytes(WL_GXC_I8, 1, 1),
              layout.image_bytes);
    ASSERT(wl_nv2a_texture_convert(&t, &layout, src, NULL, dst, NULL));
    // level 0, unswizzled, is what the image shows
    ASSERT(wl_xbox_unswizzle(src, 64, 8, 8, 1, linear, sizeof linear) == 64);
    ASSERT(image_matches(&t, &layout, dst, linear, 8, 0));
    // without mipmaps: one level
    ASSERT(wl_nv2a_texture_layout(&t, false, &layout));
    ASSERT_EQ(1u, layout.levels);
    PASS();
}

// A4R4G4B4 is written to RGBA8 tile by tile (levels of whole tiles), the rest texel by texel: both
// what the NV2A samples
TEST swizzled_a4r4g4b4_tile_by_tile(void) {
    static uint8_t src[(16 * 8 + 8 * 4 + 4 * 2 + 2 * 1) * 2];
    static uint8_t dst[4096] __attribute__((aligned(32)));
    static uint8_t scratch[4096];
    static uint8_t linear[16 * 8 * 2];
    WlNv2aTexture t;
    WlNv2aGxLayout layout;
    unsigned b;

    for (b = 0; b < sizeof src; b++) {
        src[b] = (uint8_t)(b * 29u + 5u);
    }
    memset(&t, 0, sizeof t);
    t.color = WL_NV2A_TEX_SZ_A4R4G4B4;
    t.known = 1;
    t.swizzled = 1;
    t.width = 16;
    t.height = 8;
    t.depth = 1;
    t.levels = 4;
    t.texel_bytes = 2;
    t.total_bytes = t.face_bytes = sizeof src;
    ASSERT(wl_nv2a_texture_layout(&t, true, &layout));
    ASSERT_EQ(WL_GXC_RGBA8, layout.format);
    ASSERT_EQ(4u, layout.levels);
    ASSERT(wl_nv2a_texture_scratch_bytes(&t, &layout) <= sizeof scratch);
    ASSERT(wl_nv2a_texture_convert(&t, &layout, src, NULL, dst, scratch));
    ASSERT(wl_xbox_unswizzle(src, sizeof linear, 16, 8, 2, linear, sizeof linear) == sizeof linear);
    ASSERT(image_matches(&t, &layout, dst, linear, 32, 0));
    // level 1 (8 x 4, whole tiles) and level 2 (4 x 2, texel by texel) as their texels say
    {
        size_t at = wl_gxc_tex_bytes(WL_GXC_RGBA8, 16, 8);
        unsigned level, x, y;

        for (level = 1; level <= 2; level++) {
            uint32_t w = 16u >> level, h = 8u >> level;
            const uint8_t *level_src = src + (level == 1 ? 16 * 8 * 2 : (16 * 8 + 8 * 4) * 2);

            ASSERT(wl_xbox_unswizzle(level_src, w * h * 2u, w, h, 2, linear, sizeof linear) == w * h * 2u);
            for (y = 0; y < h; y++) {
                for (x = 0; x < w; x++) {
                    uint8_t want[4], got[4];

                    wl_nv2a_texel_rgba(t.color, linear + y * w * 2u, x, NULL, want);
                    ASSERT(wl_gxc_texel_read(WL_GXC_RGBA8, dst + at, wl_gxc_tex_bytes(WL_GXC_RGBA8, w, h), w, h, x, y, got));
                    ASSERT_MEM_EQ(want, got, 4);
                }
            }
            at += wl_gxc_tex_bytes(WL_GXC_RGBA8, w, h);
        }
    }
    PASS();
}

TEST dxt_and_palettes(void) {
    static uint8_t src[16 * 16];
    static uint8_t palette[64 * 4];
    static uint8_t dst[8192] __attribute__((aligned(32)));
    WlNv2aTexture t;
    WlNv2aGxLayout layout;
    unsigned b;

    for (b = 0; b < sizeof src; b++) {
        src[b] = (uint8_t)(b * 7u + 3u);
    }
    // DXT3 16x16: CMPR and an I4 alpha after it
    memset(&t, 0, sizeof t);
    t.color = WL_NV2A_TEX_L_DXT23;
    t.known = 1;
    t.compressed = 1;
    t.width = t.height = 16;
    t.depth = 1;
    t.levels = 1;
    t.total_bytes = t.face_bytes = 16 * 16;
    ASSERT(wl_nv2a_texture_layout(&t, false, &layout));
    ASSERT_EQ(WL_GXC_CMPR, layout.format);
    ASSERT(layout.separate_alpha);
    ASSERT_EQ(wl_gxc_tex_bytes(WL_GXC_I4, 16, 16), layout.alpha_bytes);
    ASSERT(wl_nv2a_texture_convert(&t, &layout, src, NULL, dst, NULL));
    {
        // the alpha of texel (5, 0): DXT3's nibble, in I4
        uint8_t rgba[4], alpha[16];
        ASSERT(wl_gxc_texel_read(WL_GXC_I4, dst + ((layout.image_bytes + 31) & ~31u), layout.alpha_bytes, 16, 16, 5, 0,
                                 rgba));
        wl_xbox_dxt_alpha_block(WL_XBOX_DXT3, src + 16, alpha);
        ASSERT_EQ(alpha[1] >> 4, rgba[0] >> 4);
    }
    // P8 8x8 with 64 entries: C8 and an RGB5A3 TLUT
    memset(&t, 0, sizeof t);
    t.color = WL_NV2A_TEX_SZ_I8_A8R8G8B8;
    t.known = 1;
    t.swizzled = 1;
    t.width = t.height = 8;
    t.depth = 1;
    t.levels = 1;
    t.texel_bytes = 1;
    t.palette_entries = 64;
    t.total_bytes = t.face_bytes = 64;
    for (b = 0; b < sizeof palette; b++) {
        palette[b] = (uint8_t)(b * 5u);
    }
    ASSERT(wl_nv2a_texture_layout(&t, false, &layout));
    ASSERT_EQ(WL_GXC_C8, layout.format);
    ASSERT_EQ(64u, layout.tlut_entries);
    ASSERT(wl_nv2a_texture_convert(&t, &layout, src, palette, dst, NULL));
    {
        uint8_t want[4], got[4];
        uint8_t tlut_entry[2];
        wl_xbox_palette_to_tlut(WL_GXC_TLUT_RGB5A3, palette + 4 * 9, 1, tlut_entry);
        ASSERT_EQ(tlut_entry[0], dst[layout.tlut_offset + 2 * 9]);
        ASSERT_EQ(tlut_entry[1], dst[layout.tlut_offset + 2 * 9 + 1]);
        (void)want;
        (void)got;
    }
    PASS();
}

TEST cube_maps_become_sphere_maps(void) {
    static const uint32_t colours[6] = {0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u, 0xFF00FFFFu, 0xFFFFFFFFu, 0xFF000000u};
    static uint8_t src[6 * 4096];
    static uint8_t dst[65536] __attribute__((aligned(32)));
    static uint8_t scratch[65536];
    WlNv2aTexture t;
    WlNv2aGxLayout layout;
    unsigned f, i;
    uint8_t rgba[4];

    // a 32x32 A8R8G8B8 cube, each face one colour
    memset(&t, 0, sizeof t);
    t.color = WL_NV2A_TEX_SZ_A8R8G8B8;
    t.known = 1;
    t.swizzled = 1;
    t.cube = 1;
    t.width = t.height = 32;
    t.depth = 1;
    t.levels = 1;
    t.texel_bytes = 4;
    t.face_bytes = 4096;
    t.total_bytes = 6 * 4096;
    for (f = 0; f < 6; f++) {
        for (i = 0; i < 1024; i++) {
            wl_wr_le32(src + f * 4096 + 4 * i, colours[f]);
        }
    }
    ASSERT(wl_nv2a_texture_layout(&t, false, &layout));
    ASSERT(layout.sphere);
    ASSERT(wl_nv2a_texture_scratch_bytes(&t, &layout) <= sizeof scratch);
    ASSERT(wl_nv2a_texture_convert(&t, &layout, src, NULL, dst, scratch));
    // the middle: straight ahead, +z (face 4, white); near the rim: behind, -z (face 5, black)
    ASSERT(wl_gxc_texel_read(WL_GXC_RGBA8, dst, layout.image_bytes, layout.width, layout.height, layout.width / 2,
                             layout.height / 2, rgba));
    ASSERT_EQ(255, rgba[0]);
    ASSERT_EQ(255, rgba[2]);
    ASSERT(wl_gxc_texel_read(WL_GXC_RGBA8, dst, layout.image_bytes, layout.width, layout.height, layout.width / 2, 0,
                             rgba));
    ASSERT_EQ(0, rgba[0]);
    ASSERT_EQ(0, rgba[1]);
    ASSERT_EQ(0, rgba[2]);
    // to the right: +x, face 0, whose ARGB word 0xFF0000FF is blue
    ASSERT(wl_gxc_texel_read(WL_GXC_RGBA8, dst, layout.image_bytes, layout.width, layout.height,
                             layout.width / 2 + layout.width * 3 / 10, layout.height / 2, rgba));
    ASSERT_EQ(0, rgba[0]);
    ASSERT_EQ(255, rgba[2]);
    // the mapping and its inverse
    {
        float d[3], st[2];
        wl_nv2a_sphere_direction(0.3f, 0.6f, d);
        wl_nv2a_sphere_coordinates(d, st);
        ASSERT(fabsf(st[0] - 0.3f) < 1e-4f);
        ASSERT(fabsf(st[1] - 0.6f) < 1e-4f);
    }
    // the mapping without divisions against its definition (d normalized, m = 2 |d + (0, 0, 1)|) over
    // directions of every length and side; zero, and straight behind
    {
        float d[3], st[2];
        int n;

        for (n = 0; n < 4000; n++) {
            double scale = pow(10.0, (double)(n % 13) - 6.0), x, y, z, l, m;

            d[0] = (float)(sin(n * 0.37) * scale);
            d[1] = (float)(cos(n * 0.91) * scale);
            d[2] = (float)(sin(n * 1.73 + 0.5) * scale);
            x = d[0];
            y = d[1];
            z = d[2];
            l = sqrt(x * x + y * y + z * z);
            m = 2.0 * sqrt(x * x / (l * l) + y * y / (l * l) + (z / l + 1.0) * (z / l + 1.0));
            if (m < 1.0e-3) {
                continue;
            }
            wl_nv2a_sphere_coordinates(d, st);
            ASSERT(fabs(st[0] - (x / l / m + 0.5)) < 1.0e-6);
            ASSERT(fabs(st[1] - (y / l / m + 0.5)) < 1.0e-6);
        }
        d[0] = d[1] = d[2] = 0.0f;
        wl_nv2a_sphere_coordinates(d, st);
        ASSERT(st[0] == 0.5f && st[1] == 0.5f);
        d[2] = -3.0f;
        wl_nv2a_sphere_coordinates(d, st);
        ASSERT(st[0] == 0.5f && st[1] == 1.0f);
    }
    PASS();
}

// a light's falloff cube (a 32x32 Y8 cube, linear, a disc of light on +x, the other faces dark): its
// lit face in place of the sphere map, read through the direction's projection onto it; a cube lit
// on every face stays a sphere map
TEST a_falloff_cube_becomes_its_lit_face(void) {
    static uint8_t src[6 * 1024];
    static uint8_t dst[65536] __attribute__((aligned(32)));
    static uint8_t scratch[65536];
    WlNv2aTexture t;
    WlNv2aGxLayout layout;
    unsigned x, y;
    uint8_t rgba[4];
    float st[2];

    memset(&t, 0, sizeof t);
    t.color = WL_NV2A_TEX_LU_Y8;
    t.known = 1;
    t.linear = 1;
    t.cube = 1;
    t.width = t.height = 32;
    t.pitch = 32;
    t.depth = 1;
    t.levels = 1;
    t.texel_bytes = 1;
    t.face_bytes = 1024;
    t.total_bytes = 6 * 1024;
    memset(src, 0, sizeof src);
    for (y = 0; y < 32; y++) {
        for (x = 0; x < 32; x++) {
            float dx = (float)x - 15.5f, dy = (float)y - 15.5f;
            src[y * 32 + x] = dx * dx + dy * dy < 100.0f ? 255 : 0;
        }
    }
    ASSERT(wl_nv2a_texture_layout(&t, false, &layout));
    ASSERT(wl_nv2a_texture_scratch_bytes(&t, &layout) <= sizeof scratch);
    wl_nv2a_texture_spot(&t, &layout, src, NULL, scratch);
    ASSERT_EQ(1, layout.spot);
    ASSERT(wl_nv2a_texture_convert(&t, &layout, src, NULL, dst, scratch));
    // the face fills the image: lit in the middle, dark at its edge
    ASSERT(wl_gxc_texel_read(WL_GXC_RGBA8, dst, layout.image_bytes, layout.width, layout.height, layout.width / 2,
                             layout.height / 2, rgba));
    ASSERT_EQ(255, rgba[0]);
    ASSERT(wl_gxc_texel_read(WL_GXC_RGBA8, dst, layout.image_bytes, layout.width, layout.height, 0,
                             layout.height / 2, rgba));
    ASSERT_EQ(0, rgba[0]);
    // +x straight on: the middle; half way up the face; behind the light: beyond the face
    wl_nv2a_spot_coordinates((const float[3]){1.0f, 0.0f, 0.0f}, layout.spot, st);
    ASSERT(fabsf(st[0] - 0.5f) < 1e-6f && fabsf(st[1] - 0.5f) < 1e-6f);
    wl_nv2a_spot_coordinates((const float[3]){2.0f, 1.0f, 0.0f}, layout.spot, st);
    ASSERT(fabsf(st[0] - 0.5f) < 1e-6f && fabsf(st[1] - 0.25f) < 1e-6f);
    wl_nv2a_spot_coordinates((const float[3]){-1.0f, 0.2f, 0.0f}, layout.spot, st);
    ASSERT(st[0] < 0.0f && st[1] < 0.0f);
    // light on every face: a sphere map
    memset(src, 200, sizeof src);
    wl_nv2a_texture_spot(&t, &layout, src, NULL, scratch);
    ASSERT_EQ(0, layout.spot);
    PASS();
}

// a texture of one level kept smaller: its image halved by a box filter (a texel checker of black
// and white comes out grey), in its own GX format
// The conversions without the whole image zeroed first, and a cube map's faces decoded once (texcache2's,
// the switch "texplain2" off) give the bytes the plain way gives: every byte of every image written, its
// pads zeroed (a DXT level of partial tiles, an odd linear level, a P8 with and without its palette, a
// cube map's sphere map and a light's falloff face)
static uint8_t g_both_src[6 * 4096];
static uint8_t g_both_a[65536] __attribute__((aligned(32)));
static uint8_t g_both_b[65536] __attribute__((aligned(32)));
static uint8_t g_both_scratch[1 << 18];

TEST both_ways(const WlNv2aTexture *t, bool mipmaps, const uint8_t *palette, bool spots) {
    WlNv2aGxLayout la, lb;

    ASSERT(wl_nv2a_texture_layout(t, mipmaps, &la));
    ASSERT(la.total_bytes <= sizeof g_both_a);
    ASSERT(wl_nv2a_texture_scratch_bytes(t, &la) <= sizeof g_both_scratch);
    lb = la;
    memset(g_both_a, 0xCD, sizeof g_both_a);
    memset(g_both_b, 0x5A, sizeof g_both_b);
    wl_nv2a_texture_set_plain(true);
    wl_xbox_tex_set_plain2(true);
    ASSERT(wl_nv2a_texture_convert_cube(t, &la, spots, g_both_src, palette, g_both_a, g_both_scratch));
    wl_nv2a_texture_set_plain(false);
    wl_xbox_tex_set_plain2(false);
    ASSERT(wl_nv2a_texture_convert_cube(t, &lb, spots, g_both_src, palette, g_both_b, g_both_scratch));
    ASSERT_EQ(la.spot, lb.spot);
    ASSERT_MEM_EQ(g_both_a, g_both_b, la.total_bytes);
    PASS();
}

static void both_texture(WlNv2aTexture *t, uint8_t color, uint32_t w, uint32_t h, uint32_t levels, uint32_t texel_bytes) {
    uint32_t l, bytes = 0;

    memset(t, 0, sizeof *t);
    t->color = color;
    t->known = 1;
    t->width = w;
    t->height = h;
    t->depth = 1;
    t->levels = levels;
    t->texel_bytes = texel_bytes;
    t->compressed = color == WL_NV2A_TEX_L_DXT1 || color == WL_NV2A_TEX_L_DXT23 || color == WL_NV2A_TEX_L_DXT45;
    t->swizzled = !t->compressed;
    for (l = 0; l < levels; l++) {
        uint32_t lw = w >> l ? w >> l : 1u, lh = h >> l ? h >> l : 1u;

        bytes += t->compressed ? ((lw + 3u) / 4u) * ((lh + 3u) / 4u) * (color == WL_NV2A_TEX_L_DXT1 ? 8u : 16u)
                               : lw * lh * texel_bytes;
    }
    t->total_bytes = t->face_bytes = bytes;
}

TEST conversions_need_no_zeroing_first(void) {
    static uint8_t palette[64 * 4];
    WlNv2aTexture t;
    uint32_t b, x = 12345u;

    for (b = 0; b < sizeof g_both_src; b++) {
        x = x * 1103515245u + 12345u;
        g_both_src[b] = (uint8_t)(x >> 16);
    }
    for (b = 0; b < sizeof palette; b++) {
        palette[b] = (uint8_t)(b * 5u + 1u);
    }
    both_texture(&t, WL_NV2A_TEX_L_DXT1, 12, 12, 1, 0); // (CMPR tiles past the edge)
    CHECK_CALL(both_ways(&t, false, NULL, false));
    both_texture(&t, WL_NV2A_TEX_L_DXT45, 16, 16, 3, 0); // (the alpha's 4x4 level: part of an I4 tile)
    CHECK_CALL(both_ways(&t, true, NULL, false));
    both_texture(&t, WL_NV2A_TEX_L_DXT23, 8, 4, 1, 0);
    CHECK_CALL(both_ways(&t, false, NULL, false));
    both_texture(&t, WL_NV2A_TEX_SZ_A8R8G8B8, 16, 16, 3, 4);
    CHECK_CALL(both_ways(&t, true, NULL, false));
    both_texture(&t, WL_NV2A_TEX_LU_X8R8G8B8, 8, 8, 1, 4); // (a linear one, its rows 40 bytes apart)
    t.swizzled = 0, t.linear = 1, t.pitch = 40, t.total_bytes = t.face_bytes = 320;
    CHECK_CALL(both_ways(&t, false, NULL, false));
    both_texture(&t, WL_NV2A_TEX_SZ_A8R8G8B8, 2, 2, 1, 4); // (part of a tile)
    CHECK_CALL(both_ways(&t, false, NULL, false));
    both_texture(&t, WL_NV2A_TEX_SZ_Y8, 8, 8, 4, 1); // (I8 levels of 2x2 and 1x1: part of a tile)
    CHECK_CALL(both_ways(&t, true, NULL, false));
    both_texture(&t, WL_NV2A_TEX_SZ_A4R4G4B4, 16, 16, 2, 2);
    CHECK_CALL(both_ways(&t, true, NULL, false));
    both_texture(&t, WL_NV2A_TEX_SZ_I8_A8R8G8B8, 8, 8, 1, 1); // P8: its TLUT, and without a palette
    t.palette_entries = 64;
    CHECK_CALL(both_ways(&t, false, palette, false));
    CHECK_CALL(both_ways(&t, false, NULL, false));
    // a linear R5G6B5 of 6 x 5 (rows 16 bytes apart), a linear A4R4G4B4 decoded texel by texel
    both_texture(&t, WL_NV2A_TEX_LU_R5G6B5, 6, 5, 1, 2);
    t.swizzled = 0, t.linear = 1, t.pitch = 16, t.total_bytes = t.face_bytes = 80;
    CHECK_CALL(both_ways(&t, false, NULL, false));
    both_texture(&t, WL_NV2A_TEX_LU_A4R4G4B4, 6, 6, 1, 2);
    t.swizzled = 0, t.linear = 1, t.pitch = 12, t.total_bytes = t.face_bytes = 72;
    CHECK_CALL(both_ways(&t, false, NULL, false));
    // cube maps: a sphere map (spots asked and not), and a light's falloff face
    both_texture(&t, WL_NV2A_TEX_SZ_A8R8G8B8, 16, 16, 1, 4);
    t.cube = 1, t.face_bytes = 1024, t.total_bytes = 6 * 1024;
    CHECK_CALL(both_ways(&t, false, NULL, false));
    CHECK_CALL(both_ways(&t, false, NULL, true));
    both_texture(&t, WL_NV2A_TEX_L_DXT1, 16, 16, 1, 0);
    t.cube = 1, t.face_bytes = 128, t.total_bytes = 6 * 128;
    CHECK_CALL(both_ways(&t, false, NULL, true));
    both_texture(&t, WL_NV2A_TEX_LU_Y8, 32, 32, 1, 1);
    t.swizzled = 0, t.linear = 1, t.pitch = 32, t.cube = 1, t.face_bytes = 1024, t.total_bytes = 6 * 1024;
    memset(g_both_src, 0, 6 * 1024);
    for (b = 0; b < 1024; b++) {
        float dx = (float)(b & 31u) - 15.5f, dy = (float)(b >> 5) - 15.5f;
        g_both_src[b] = dx * dx + dy * dy < 100.0f ? 255 : 0;
    }
    CHECK_CALL(both_ways(&t, false, NULL, true));
    CHECK_CALL(both_ways(&t, false, NULL, false));
    wl_nv2a_texture_set_plain(false);
    wl_xbox_tex_set_plain2(false);
    PASS();
}

TEST a_texture_without_levels_halved(void) {
    static uint8_t src[16 * 16 * 4], swizzled[16 * 16 * 4];
    static uint8_t dst[4096] __attribute__((aligned(32)));
    static uint8_t scratch[16 * 16 * 8];
    WlNv2aTexture t;
    WlNv2aGxLayout layout;
    unsigned x, y;
    uint8_t rgba[4];

    memset(&t, 0, sizeof t);
    t.color = WL_NV2A_TEX_SZ_A8R8G8B8;
    t.known = 1;
    t.swizzled = 1;
    t.width = t.height = 16;
    t.depth = 1;
    t.levels = 1;
    t.texel_bytes = 4;
    t.face_bytes = t.total_bytes = sizeof src;
    for (y = 0; y < 16; y++) {
        for (x = 0; x < 16; x++) {
            wl_wr_le32(src + (y * 16 + x) * 4, (x + y) % 2 ? 0xFFFFFFFFu : 0xFF000000u);
        }
    }
    wl_xbox_swizzle(src, sizeof src, 16, 16, 4, swizzled, sizeof swizzled);
    ASSERT(wl_nv2a_texture_layout_reduced(&t, false, 1, &layout));
    ASSERT_EQ(8u, layout.width);
    ASSERT_EQ(WL_GXC_RGBA8, layout.format);
    ASSERT(wl_nv2a_texture_scratch_bytes(&t, &layout) <= sizeof scratch);
    ASSERT(wl_nv2a_texture_convert(&t, &layout, swizzled, NULL, dst, scratch));
    ASSERT(wl_gxc_texel_read(WL_GXC_RGBA8, dst, layout.image_bytes, 8, 8, 3, 5, rgba));
    ASSERT_EQ(128, rgba[0]);
    ASSERT_EQ(255, rgba[3]);
    PASS();
}

TEST cache_keeps_finds_changes_and_evicts(void) {
    static WlNv2aTexCache cache;
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t;
    WlNv2aTexCacheStats s;
    const WlNv2aTexEntry *e, *again;
    bool made;
    unsigned i;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    for (i = 0; i < 16 * 16 * 4; i++) {
        g.ram[0x100000 + i] = (uint8_t)i;
    }
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    memset(&cfg, 0, sizeof cfg);
    cfg.budget = 3000; // room for two 16x16 RGBA8 images (1 KiB each), not three
    wl_nv2a_texcache_init(&cache, &cfg);

    e = wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made);
    ASSERT(e != NULL);
    ASSERT(made);
    ASSERT_EQ(WL_GXC_RGBA8, e->layout.format);
    again = wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made);
    ASSERT(again == e);
    ASSERT_FALSE(made);
    // rewritten: seen at the next frame's first use, made again
    g.ram[0x100000] ^= 0xFF;
    wl_nv2a_texcache_frame_done(&cache);
    again = wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made);
    ASSERT(again != NULL);
    ASSERT(made);
    ASSERT(again->dynamic);
    // found changed once: checked at every use, within the frame too
    g.ram[0x100004] ^= 0xFF;
    again = wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made);
    ASSERT(made);
    // three textures in a budget of two: the least recently used goes
    for (i = 1; i <= 2; i++) {
        WlNv2aTexture other = t;
        other.phys = 0x100000 + 0x1000 * i;
        other.format_word ^= i << 28; // (another key)
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other, false, &made) != NULL);
        wl_nv2a_texcache_frame_done(&cache);
    }
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT(s.evicted >= 1);
    ASSERT(s.bytes <= 3000);
    ASSERT_EQ(3u, s.converted);
    ASSERT_EQ(2u, s.reconverted);
    wl_nv2a_texcache_clear(&cache);
    t_destroy(&g);
    PASS();
}

// The GPU's frame fence as wl_gx_frame_index/wl_gx_frame_retired give it (fence_*), and the images
// given back to the heap counted (fence_release)
static struct {
    uint32_t index;   // the frame being built
    uint32_t retired; // frames below it are retired
    unsigned freed;
} g_fence;

static uint32_t fence_frame(void) {
    return g_fence.index;
}

static bool fence_retired(uint32_t frame) {
    return frame < g_fence.retired;
}

static void *fence_alloc(void *user, size_t bytes) {
    (void)user;
    return malloc(bytes);
}

static void fence_release(void *user, void *memory) {
    (void)user;
    g_fence.freed++;
    free(memory);
}

// gpu_lag 1 with the GPU's fence: an image evicted while the GPU may read it is freed only once the
// GPU has retired the frame it was given back in, however many frames that takes (a wait that
// timed out), and then at the next frame's end
TEST cache_frees_only_what_the_gpu_retired(void) {
    static WlNv2aTexCache cache;
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t, other;
    WlNv2aTexCacheStats s;
    bool made;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    other = t;
    other.phys = 0x101000;
    other.format_word ^= 1u << 28;
    memset(&g_fence, 0, sizeof g_fence);
    memset(&cfg, 0, sizeof cfg);
    cfg.budget = 1500; // room for one 16x16 RGBA8 image
    cfg.gpu_lag = 1;
    cfg.alloc = fence_alloc;
    cfg.release = fence_release;
    cfg.gpu_frame = fence_frame;
    cfg.gpu_retired = fence_retired;
    wl_nv2a_texcache_init(&cache, &cfg);

    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL); // (GPU frame 0 draws it)
    wl_nv2a_texcache_frame_done(&cache);
    g_fence.index = 1;
    // the other texture evicts it, drawn in the frame before: pending, not freed
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other, false, &made) != NULL);
    ASSERT_EQ(0u, g_fence.freed);
    // the end of GPU frame 1 with frame 0 not retired (its wait timed out): still pending
    wl_nv2a_texcache_frame_done(&cache);
    g_fence.index = 2;
    ASSERT_EQ(0u, g_fence.freed);
    wl_nv2a_texcache_frame_done(&cache);
    g_fence.index = 3;
    ASSERT_EQ(0u, g_fence.freed);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT(s.fence_held >= 2u);
    // retired: freed at the next frame's end
    g_fence.retired = 2;
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT_EQ(1u, g_fence.freed);
    wl_nv2a_texcache_clear(&cache);
    ASSERT_EQ(2u, g_fence.freed);
    t_destroy(&g);
    PASS();
}

// A texture drawn in GPU frame 0 and rewritten two frames later, made again: in place when the GPU has
// retired frame 0 (or `old`: by the frames counted alone, the switch texcacheold), else into a new image, the
// old one kept for the GPU (its wait timed out: it still samples it). The image it ends in, and fence_reads.
static const void *remade_image(TGuest *g, bool retired, bool old, const void **first, uint32_t *fence_reads) {
    static WlNv2aTexCache cache;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t;
    WlNv2aTexCacheStats s;
    const WlNv2aTexEntry *e;
    const void *image;
    bool made;

    if (!wl_nv2a_texture(wl_nv2a_kelvin(g->dev), 0, &t)) {
        return NULL;
    }
    memset(&g_fence, 0, sizeof g_fence);
    memset(&cfg, 0, sizeof cfg);
    cfg.budget = 8000;
    cfg.gpu_lag = 1;
    cfg.alloc = fence_alloc;
    cfg.release = fence_release;
    cfg.gpu_frame = fence_frame;
    cfg.gpu_retired = fence_retired;
    cfg.coherency_old = old;
    wl_nv2a_texcache_init(&cache, &cfg);
    e = wl_nv2a_texcache_get(&cache, g->dev, &t, false, &made); // (GPU frame 0 draws it)
    if (e == NULL || !made) {
        return NULL;
    }
    *first = e->image;
    // (two frames end, the GPU's first as in wl_nv2a_gx_present; frame 0 retired or not)
    g_fence.index = 1;
    wl_nv2a_texcache_frame_done(&cache);
    g_fence.index = 2;
    wl_nv2a_texcache_frame_done(&cache);
    g_fence.retired = retired ? 1u : 0u;
    g->ram[0x100000] ^= 0xFF;
    e = wl_nv2a_texcache_get(&cache, g->dev, &t, false, &made);
    g->ram[0x100000] ^= 0xFF;
    if (e == NULL || !made) {
        return NULL;
    }
    image = e->image;
    wl_nv2a_texcache_stats(&cache, &s);
    *fence_reads = s.fence_reads;
    wl_nv2a_texcache_clear(&cache);
    return image;
}

TEST cache_converts_in_place_only_what_the_gpu_retired(void) {
    TGuest g;
    const void *first, *image;
    uint32_t fence_reads;

    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    t_kick(&g);
    // retired: made again in place
    image = remade_image(&g, true, false, &first, &fence_reads);
    ASSERT(image != NULL);
    ASSERT(image == first);
    ASSERT_EQ(0u, fence_reads);
    {
        // (the texture guard: its image watched from its bind, rewritten by the cache once retired, not in use)
        WlNv2aTexGuardStats gs;

        wl_nv2a_texguard_stats(&gs);
        ASSERT(gs.watched >= 1u);
        ASSERT_EQ(1u, gs.rewritten);
        ASSERT_EQ(0u, gs.in_use);
        ASSERT_EQ(0u, gs.changed);
    }
    // not retired (a wait that timed out): a new image, the GPU's kept
    image = remade_image(&g, false, false, &first, &fence_reads);
    ASSERT(image != NULL);
    ASSERT(image != first);
    ASSERT(fence_reads >= 1u);
    // texcacheold: in place by the frames counted
    image = remade_image(&g, false, true, &first, &fence_reads);
    ASSERT(image != NULL);
    ASSERT(image == first);
    ASSERT_EQ(0u, fence_reads);
    t_destroy(&g);
    PASS();
}

// The texture guard (nv2a_texguard.h): an image's bytes changed behind the cache while the GPU could read it,
// found once the GPU retired the frame that bound it; the cache's own write into an image the GPU has not
// retired counted in use; a free and a wait for the GPU end the watches.
TEST texguard_sees_changes_and_rewrites(void) {
    static uint8_t img[4096] __attribute__((aligned(32)));
    WlNv2aTexGuardStats gs;

    memset(img, 0x5A, sizeof img);
    memset(&g_fence, 0, sizeof g_fence);
    wl_nv2a_texguard_set_on(true);
    wl_nv2a_texguard_reset();
    wl_nv2a_texguard_bind(img, sizeof img, 0); // (GPU frame 0)
    wl_nv2a_texguard_frame(fence_retired, 0);
    wl_nv2a_texguard_stats(&gs);
    ASSERT_EQ(1u, gs.watched);
    ASSERT_EQ(0u, gs.checked); // (frame 0 not retired: still watched)
    img[16u * 32u + 5u] ^= 1u; // (a sampled line: 128 lines, every 16th)
    g_fence.retired = 1;
    wl_nv2a_texguard_frame(fence_retired, 0);
    wl_nv2a_texguard_stats(&gs);
    ASSERT_EQ(1u, gs.checked);
    ASSERT_EQ(1u, gs.changed);
    // the same image bound in frame 1 and rewritten before the GPU retired it
    wl_nv2a_texguard_bind(img, sizeof img, 1);
    wl_nv2a_texguard_written(img + 64, 32, fence_retired);
    wl_nv2a_texguard_stats(&gs);
    ASSERT_EQ(1u, gs.rewritten);
    ASSERT_EQ(1u, gs.in_use);
    // a free and a wait end the watches: nothing checked after them
    wl_nv2a_texguard_bind(img, sizeof img, 2);
    wl_nv2a_texguard_freed(img);
    wl_nv2a_texguard_bind(img, sizeof img, 2);
    wl_nv2a_texguard_waited();
    img[0] ^= 1u;
    g_fence.retired = 3;
    wl_nv2a_texguard_frame(fence_retired, 0);
    wl_nv2a_texguard_stats(&gs);
    ASSERT_EQ(1u, gs.checked);
    ASSERT_EQ(1u, gs.changed);
    ASSERT_EQ(1u, gs.waits);
    // off: nothing watched
    wl_nv2a_texguard_set_on(false);
    wl_nv2a_texguard_bind(img, sizeof img, 4);
    wl_nv2a_texguard_stats(&gs);
    ASSERT_EQ(4u, gs.watched);
    wl_nv2a_texguard_set_on(true);
    wl_nv2a_texguard_reset();
    PASS();
}

// The arena guard (nv2a_arenaguard.h): an image's bytes changed behind the cache, found by the scrub once the GPU
// retired the frame that bound it, and the image made again at its next use (arenahealold: kept as it is); an
// image bound in a frame the fence has not retired waits for a later lap.
TEST arenaguard_finds_a_changed_image_and_the_cache_makes_it_again(void) {
    static WlNv2aTexCache cache;
    static _Alignas(32) uint8_t arena[65536];
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t;
    WlNv2aArenaGuardStats as;
    const WlNv2aTexEntry *e;
    static uint8_t want[4096];
    size_t bytes;
    bool made;

    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    memset(&g_fence, 0, sizeof g_fence);
    memset(&cfg, 0, sizeof cfg);
    cfg.arena = arena;
    cfg.arena_bytes = sizeof arena;
    cfg.gpu_lag = 1;
    cfg.gpu_frame = fence_frame;
    cfg.gpu_retired = fence_retired;
    wl_nv2a_arenaguard_set_on(true);
    wl_nv2a_arenaguard_set_heal_old(false);
    wl_nv2a_texcache_init(&cache, &cfg);
    e = wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made); // (bound in GPU frame 0)
    ASSERT(e != NULL && made && e->layout.total_bytes >= 64u && e->layout.total_bytes <= sizeof want);
    bytes = e->layout.total_bytes;
    memcpy(want, e->image, bytes);
    wl_nv2a_texcache_frame_done(&cache);
    wl_nv2a_arenaguard_stats(&as);
    ASSERT_EQ(1u, as.made);
    ASSERT_EQ(0u, as.checked); // (frame 0 not retired: the scrub waits)
    ASSERT(as.waits >= 1u);
    g_fence.retired = 1;
    wl_nv2a_texcache_frame_done(&cache);
    wl_nv2a_arenaguard_stats(&as);
    ASSERT_EQ(1u, as.checked);
    ASSERT_EQ(1u, as.bound_checked);
    ASSERT_EQ(0u, as.changed);
    // a store behind the cache: found, and the image made again at its next use
    ((uint8_t *)e->image)[37] ^= 0x40u;
    wl_nv2a_texcache_frame_done(&cache);
    wl_nv2a_arenaguard_stats(&as);
    ASSERT_EQ(1u, as.changed);
    ASSERT_EQ(0u, as.changed_bound);
    ASSERT_EQ(1u, as.healed);
    ASSERT_EQ(1u, cache.stats.damaged);
    ASSERT(e->damaged);
    e = wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made);
    ASSERT(e != NULL && made && !e->damaged);
    ASSERT_MEM_EQ(want, e->image, bytes);
    // arenahealold: counted, kept as it is
    wl_nv2a_arenaguard_set_heal_old(true);
    g_fence.index = 1, g_fence.retired = 2;
    ((uint8_t *)e->image)[5] ^= 0x01u;
    wl_nv2a_texcache_frame_done(&cache);
    wl_nv2a_arenaguard_stats(&as);
    ASSERT_EQ(2u, as.changed);
    ASSERT_EQ(1u, as.changed_bound); // (bound in GPU frame 0, retired, since its last check)
    ASSERT_EQ(1u, as.healed);
    e = wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made);
    ASSERT(e != NULL && !made);
    ASSERT(memcmp(want, e->image, bytes) != 0);
    wl_nv2a_arenaguard_set_heal_old(false);
    wl_nv2a_texcache_clear(&cache);
    wl_nv2a_arenaguard_stats(&as);
    ASSERT_EQ(0u, as.freed_in_use); // (the clear forgets the images first: none counted)
    t_destroy(&g);
    PASS();
}

// The arena guard's frees, overlaps and budget: an image given back before the fence retired its last bind is
// counted in use (and checked, bound since its last check); an image or spare block over a live one is an
// overlap; the scrub sums at least one image a frame however small its budget.
TEST arenaguard_counts_frees_in_use_overlaps_and_keeps_its_budget(void) {
    static _Alignas(32) uint8_t img[3][4096];
    WlNv2aArenaGuardStats as;

    memset(img, 0x33, sizeof img);
    memset(&g_fence, 0, sizeof g_fence);
    wl_nv2a_arenaguard_set_on(true);
    wl_nv2a_arenaguard_reset();
    wl_nv2a_arenaguard_made(img[0], sizeof img[0]);
    wl_nv2a_arenaguard_bound(img[0], 5);
    g_fence.retired = 3;
    wl_nv2a_arenaguard_freed(img[0], fence_retired);
    wl_nv2a_arenaguard_stats(&as);
    ASSERT_EQ(1u, as.freed);
    ASSERT_EQ(1u, as.freed_in_use);
    ASSERT_EQ(1u, as.checked);
    ASSERT_EQ(0u, as.changed);
    // no fence: nothing counted in use
    wl_nv2a_arenaguard_made(img[0], sizeof img[0]);
    wl_nv2a_arenaguard_bound(img[0], 5);
    wl_nv2a_arenaguard_freed(img[0], NULL);
    wl_nv2a_arenaguard_stats(&as);
    ASSERT_EQ(1u, as.freed_in_use);
    // overlaps: an image over a live one, a spare block over an image
    wl_nv2a_arenaguard_made(img[0], sizeof img[0]);
    wl_nv2a_arenaguard_made(img[0] + 2048, 4096);
    wl_nv2a_arenaguard_stats(&as);
    ASSERT_EQ(1u, as.overlaps);
    wl_nv2a_arenaguard_freed(img[0] + 2048, NULL);
    wl_nv2a_arenaguard_spare(img[1], 512);
    wl_nv2a_arenaguard_made(img[1] + 256, 64);
    wl_nv2a_arenaguard_stats(&as);
    ASSERT_EQ(2u, as.overlaps);
    wl_nv2a_arenaguard_freed(img[1], NULL); // (the spare block given back)
    wl_nv2a_arenaguard_freed(img[1] + 256, NULL);
    wl_nv2a_arenaguard_made(img[1], 1024);
    wl_nv2a_arenaguard_stats(&as);
    ASSERT_EQ(2u, as.overlaps);
    // the budget: 32 bytes a frame still sums one whole image a frame (img[0] and img[1] live)
    wl_nv2a_arenaguard_set_frame_bytes(32);
    wl_nv2a_arenaguard_stats(&as);
    {
        uint32_t before = as.checked;

        wl_nv2a_arenaguard_frame(NULL, NULL, NULL, 0);
        wl_nv2a_arenaguard_stats(&as);
        ASSERT_EQ(before + 1u, as.checked);
        wl_nv2a_arenaguard_frame(NULL, NULL, NULL, 0);
        wl_nv2a_arenaguard_stats(&as);
        ASSERT_EQ(before + 2u, as.checked);
    }
    wl_nv2a_arenaguard_set_frame_bytes(0);
    // off: nothing tracked
    wl_nv2a_arenaguard_set_on(false);
    wl_nv2a_arenaguard_made(img[2], sizeof img[2]);
    wl_nv2a_arenaguard_stats(&as);
    ASSERT_EQ(6u, as.made);
    wl_nv2a_arenaguard_set_on(true);
    wl_nv2a_arenaguard_reset();
    PASS();
}

// A write watch over the test's guest RAM, as the runtime's MMU gives it: a store is told by hand
// (w_store), page granular.
static struct {
    uint32_t epoch;
    uint32_t page_epoch[T_RAM / 4096u];
    unsigned arms, looks;
} g_w;

static uint32_t w_watch(void *user, uint32_t phys, uint32_t bytes) {
    (void)user;
    (void)phys;
    (void)bytes;
    g_w.arms++;
    return g_w.epoch;
}

static bool w_written(void *user, uint32_t phys, uint32_t bytes, uint32_t stamp) {
    uint32_t p;
    (void)user;
    g_w.looks++;
    for (p = phys / 4096u; p <= (phys + bytes - 1u) / 4096u; p++) {
        if (g_w.page_epoch[p] > stamp) {
            return true;
        }
    }
    return false;
}

static void w_store(TGuest *g, uint32_t phys, uint8_t value) {
    g->ram[phys] = value;
    g_w.page_epoch[phys / 4096u] = ++g_w.epoch;
}

TEST cache_watched_and_in_an_arena(void) {
    static WlNv2aTexCache cache;
    static uint8_t arena[4096 + 32];
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t, big, other[4];
    WlNv2aTexCacheStats s;
    const WlNv2aTexEntry *e;
    bool made;
    unsigned i;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    memset(&g_w, 0, sizeof g_w);
    g_w.epoch = 1;
    for (i = 0; i < 16 * 16 * 4; i++) {
        g.ram[0x100000 + i] = (uint8_t)i;
    }
    // a 16x16 A8R8G8B8 (1 KiB), and a 512x256 one (512 KiB: above the whole hash)
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    set_texture(&g, 1, 0x200000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 9, 8, 1, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 1, &big));
    memset(&cfg, 0, sizeof cfg);
    cfg.watch = w_watch;
    cfg.written = w_written;
    cfg.plain = true; // (hashed under the watch too: the switch "texplain"; the default below)
    wl_nv2a_texcache_init(&cache, &cfg);

    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    ASSERT(made);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(1u, s.hashed);
    // no store since: the next frames' checks read nothing
    for (i = 0; i < 3; i++) {
        wl_nv2a_texcache_frame_done(&cache);
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
        ASSERT_FALSE(made);
    }
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(1u, s.hashed);
    ASSERT_EQ(3u, s.watched);
    // a store that changes a texel: hashed and made again
    w_store(&g, 0x100010, 0xEE);
    wl_nv2a_texcache_frame_done(&cache);
    e = wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made);
    ASSERT(e != NULL);
    ASSERT(made);
    // a store of the same byte (or beside the texture, in its page): hashed, kept
    w_store(&g, 0x100010, 0xEE);
    w_store(&g, 0x100800, 0x11);
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) == e);
    ASSERT_FALSE(made);
    // ...and from then on the watch again
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) == e);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(3u, s.hashed);
    ASSERT_EQ(4u, s.watched);
    ASSERT_EQ(1u, s.reconverted);
    // the large one is never hashed under the watch: a store to its pages has it made again
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &big, false, &made) != NULL);
    ASSERT(made);
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &big, false, &made) != NULL);
    ASSERT_FALSE(made);
    w_store(&g, 0x200000 + 300000, 0x22); // (one the samples would not see)
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &big, false, &made) != NULL);
    ASSERT(made);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(3u, s.hashed);
    ASSERT_EQ(2u, s.reconverted);
    wl_nv2a_texcache_clear(&cache);

    // plain2 (the first way): nothing hashed under the watch, a store in its pages has it made again
    cfg.plain = false;
    cfg.plain2 = true;
    wl_nv2a_texcache_init(&cache, &cfg);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    ASSERT(made);
    w_store(&g, 0x100800, 0x11);
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    ASSERT(made);
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    ASSERT_FALSE(made);
    w_store(&g, 0x100800, 0x11);
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    ASSERT(made);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(0u, s.hashed);
    ASSERT_EQ(2u, s.reconverted);
    wl_nv2a_texcache_clear(&cache);

    // the default: nothing hashed while the watch sees no store; one stored to is hashed whole when it
    // is made again, and kept at a later store that leaves its texels as they were
    cfg.plain2 = false;
    wl_nv2a_texcache_init(&cache, &cfg);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    ASSERT(made);
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    ASSERT_FALSE(made);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(0u, s.hashed);
    w_store(&g, 0x100100, 0x12);
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    ASSERT(made);
    w_store(&g, 0x100100, 0x12); // (the same byte again)
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    ASSERT_FALSE(made);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(2u, s.hashed);
    ASSERT_EQ(1u, s.reconverted);
    ASSERT_EQ(1u, s.rewritten_same);
    w_store(&g, 0x100800, 0x13); // (past its texels, on their page)
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    ASSERT_FALSE(made);
    // changed at every store: hashed until WL_NV2A_TEXCACHE_REHASH_MISSES in a row, then made again without
    for (i = 0; i < WL_NV2A_TEXCACHE_REHASH_MISSES + 2u; i++) {
        w_store(&g, 0x100100, (uint8_t)(0x20u + i));
        wl_nv2a_texcache_frame_done(&cache);
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
        ASSERT(made);
    }
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(3u + WL_NV2A_TEXCACHE_REHASH_MISSES, s.hashed);
    ASSERT_EQ(3u + WL_NV2A_TEXCACHE_REHASH_MISSES, s.reconverted);
    wl_nv2a_texcache_clear(&cache);

    // an arena with room for three 1 KiB images (each with its heap's 32-byte header)
    memset(&cfg, 0, sizeof cfg);
    cfg.arena = arena;
    cfg.arena_bytes = sizeof arena;
    wl_nv2a_texcache_init(&cache, &cfg);
    for (i = 0; i < 4; i++) {
        other[i] = t;
        other[i].phys = 0x100000 + 0x1000 * i;
        other[i].format_word ^= i << 28; // (another key)
    }
    // one a frame: the fourth evicts the first, nothing fails
    for (i = 0; i < 4; i++) {
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[i], false, &made) != NULL);
        wl_nv2a_texcache_frame_done(&cache);
    }
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(0u, s.failed);
    ASSERT(s.evicted >= 1);
    // all four in one frame: the last one drawn has no room whole (the others are the GPU's until
    // the frame ends), and is kept halved (it has no smaller level of its own: a box filter's)
    for (i = 0; i < 4; i++) {
        e = wl_nv2a_texcache_get(&cache, g.dev, &other[i], false, &made);
        ASSERT(e != NULL);
    }
    ASSERT_EQ(1u, (unsigned)e->reduced);
    ASSERT_EQ(8u, e->layout.width);
    ASSERT_EQ(1u, (unsigned)e->layout.shrink);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(0u, s.no_memory);
    ASSERT_EQ(0u, s.failed);
    // the next frame it is drawn as it is kept
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[3], false, &made) != NULL);
    ASSERT(wl_heap_check(&cache.heap));
    wl_nv2a_texcache_clear(&cache);
    ASSERT_EQ(0u, cache.heap.live);
    t_destroy(&g);
    PASS();
}

// Under the watch, an arena that must make room gives back first an image whose texels were stored
// to (its next use reads them again either way), not the least recently drawn one whose texels are
// as they were (its next use would read them only to make the same image again); and the cache says
// which guest bytes it holds converted and unchanged.
TEST cache_arena_gives_back_written_first(void) {
    static WlNv2aTexCache cache;
    static uint8_t arena[4096 + 32];
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t, other[4];
    WlNv2aTexCacheStats s;
    bool made;
    unsigned i;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    memset(&g_w, 0, sizeof g_w);
    g_w.epoch = 1;
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false)); // (1 KiB)
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    memset(&cfg, 0, sizeof cfg);
    cfg.arena = arena;
    cfg.arena_bytes = sizeof arena;
    cfg.watch = w_watch;
    cfg.written = w_written;
    wl_nv2a_texcache_init(&cache, &cfg);
    for (i = 0; i < 4; i++) {
        other[i] = t;
        other[i].phys = 0x100000 + 0x1000 * i;
        other[i].format_word ^= i << 28; // (another key)
    }
    ASSERT_FALSE(wl_nv2a_texcache_converted(&cache, 0x100000, 0x4000));
    // three images, one a frame: 0 the least recently drawn
    for (i = 0; i < 3; i++) {
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[i], false, &made) != NULL);
        wl_nv2a_texcache_frame_done(&cache);
    }
    ASSERT(wl_nv2a_texcache_converted(&cache, 0x100000, 4096));
    ASSERT(wl_nv2a_texcache_converted(&cache, 0x102000 + 100, 1));
    ASSERT_FALSE(wl_nv2a_texcache_converted(&cache, 0x103000, 4096)); // (nothing there)
    // 2's texels stored to: not converted and unchanged any more, and the first to go for room
    w_store(&g, 0x102000 + 8, 0x55);
    ASSERT_FALSE(wl_nv2a_texcache_converted(&cache, 0x102000, 4096));
    ASSERT_FALSE(wl_nv2a_texcache_converted(&cache, 0x100000, 0x3000)); // (part of the range)
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[3], false, &made) != NULL);
    ASSERT(made);
    wl_nv2a_texcache_frame_done(&cache);
    // 0 and 1 kept: their next use reads nothing
    for (i = 0; i < 2; i++) {
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[i], false, &made) != NULL);
        ASSERT_FALSE(made);
    }
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(1u, s.evicted);
    ASSERT_EQ(4u, s.converted);
    ASSERT(wl_nv2a_texcache_converted(&cache, 0x100000, 0x2000));
    ASSERT(wl_heap_check(&cache.heap));
    wl_nv2a_texcache_clear(&cache);
    ASSERT_FALSE(wl_nv2a_texcache_converted(&cache, 0x100000, 0x4000));
    t_destroy(&g);
    PASS();
}

// An arena in pieces: a large image empties the window of images beside a gap whose newest was drawn
// longest ago, not every image by age until one happens to fit.
TEST cache_arena_window(void) {
    static WlNv2aTexCache cache;
    static uint8_t arena[8 * (1024 + 32) + 32];
    static const unsigned order[] = {2, 4, 6, 3, 5, 7}; // their last frames, oldest first
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t, wide, other[8];
    WlNv2aTexCacheStats s;
    bool made;
    unsigned i;
    uint32_t evicted;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    // 16x16 A8R8G8B8 images (1 KiB), and a 32x16 one (2 KiB: two of them side by side)
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    set_texture(&g, 1, 0x200000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 5, 4, 1, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 1, &wide));
    memset(&cfg, 0, sizeof cfg);
    cfg.arena = arena;
    cfg.arena_bytes = sizeof arena;
    wl_nv2a_texcache_init(&cache, &cfg);
    for (i = 0; i < 8; i++) {
        other[i] = t;
        other[i].phys = 0x100000 + 0x1000 * i;
        other[i].format_word ^= i << 28; // (another key)
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[i], false, &made) != NULL); // (in address order)
    }
    for (i = 0; i < 6; i++) {
        wl_nv2a_texcache_frame_done(&cache);
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[order[i]], false, &made) != NULL);
        ASSERT_FALSE(made);
    }
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[0], false, &made) != NULL);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[1], false, &made) != NULL);
    wl_nv2a_texcache_stats(&cache, &s);
    evicted = s.evicted;
    // 0 and 1 are drawn in this frame; by age 2, 4, 6 would go before 3 makes 2 and 3 a window
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &wide, false, &made) != NULL);
    ASSERT(made);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(2u, s.evicted - evicted);
    ASSERT_EQ(0u, s.no_memory);
    for (i = 4; i < 8; i++) {
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[i], false, &made) != NULL);
        ASSERT_FALSE(made); // (kept)
    }
    // with nothing left that may go, a second wide one finds no window and evicts nothing
    {
        WlNv2aTexture wide2 = wide;
        wide2.phys = 0x300000;
        evicted = s.evicted;
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &wide2, false, &made) == NULL);
        wl_nv2a_texcache_stats(&cache, &s);
        ASSERT_EQ(evicted, s.evicted);
        ASSERT_EQ(1u, s.no_memory);
    }
    ASSERT(wl_heap_check(&cache.heap));
    wl_nv2a_texcache_clear(&cache);
    ASSERT_EQ(0u, cache.heap.live);
    t_destroy(&g);
    PASS();
}

// No room for a texture with mip levels, even with every image not drawn in the frame given back:
// kept from its next level (normalized coordinates, the same texture smaller) rather than not at
// all, and made whole again once textures not drawn for long enough give theirs back.
TEST cache_keeps_smaller_for_want_of_memory(void) {
    static WlNv2aTexCache cache;
    // room for one 32x32 RGBA8 image (4 KiB) and two 16x16 ones (1 KiB), each with its heap header
    static uint8_t arena[(4096 + 32) + 2 * (1024 + 32) + 32];
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t, big, other[3];
    WlNv2aTexCacheStats s;
    WlNv2aGxLayout layout;
    const WlNv2aTexEntry *e;
    uint8_t rgba[4];
    bool made;
    unsigned i, f;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    // a swizzled A8R8G8B8 32x32 of three levels: level 0 red, level 1 green, level 2 blue
    for (i = 0; i < 32 * 32; i++) {
        wl_wr_le32(&g.ram[0x200000 + 4 * i], 0xFFFF0000u);
    }
    for (i = 0; i < 16 * 16; i++) {
        wl_wr_le32(&g.ram[0x200000 + 4096 + 4 * i], 0xFF00FF00u);
    }
    for (i = 0; i < 8 * 8; i++) {
        wl_wr_le32(&g.ram[0x200000 + 4096 + 1024 + 4 * i], 0xFF0000FFu);
    }
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    set_texture(&g, 1, 0x200000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 5, 5, 3, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 1, &big));

    // the layouts: levels left out, none under 8 texels a side, a linear texture never
    ASSERT(wl_nv2a_texture_layout_reduced(&big, false, 1, &layout));
    ASSERT_EQ(16u, layout.width);
    ASSERT_EQ(1u, layout.first_level);
    ASSERT_EQ(1024u, (unsigned)layout.image_bytes);
    ASSERT(wl_nv2a_texture_layout_reduced(&big, true, 2, &layout));
    ASSERT_EQ(8u, layout.width);
    ASSERT_EQ(1u, layout.levels);
    ASSERT_FALSE(wl_nv2a_texture_layout_reduced(&big, false, 3, &layout));
    // (a texture of one level: halved by a box filter, down to 8 texels a side)
    ASSERT(wl_nv2a_texture_layout_reduced(&t, false, 1, &layout));
    ASSERT_EQ(8u, layout.width);
    ASSERT_EQ(1u, (unsigned)layout.shrink);
    ASSERT_FALSE(wl_nv2a_texture_layout_reduced(&t, false, 2, &layout));

    memset(&cfg, 0, sizeof cfg);
    cfg.arena = arena;
    cfg.arena_bytes = sizeof arena;
    wl_nv2a_texcache_init(&cache, &cfg);
    for (i = 0; i < 3; i++) {
        other[i] = t;
        other[i].phys = 0x100000 + 0x1000 * i;
        other[i].format_word ^= i << 28; // (another key)
    }
    // three 16x16 drawn in the frame: the 32x32 has no room whole, and is kept from level 1
    for (i = 0; i < 3; i++) {
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[i], false, &made) != NULL);
    }
    e = wl_nv2a_texcache_get(&cache, g.dev, &big, false, &made);
    ASSERT(e != NULL);
    ASSERT(made);
    ASSERT_EQ(1u, (unsigned)e->reduced);
    ASSERT_EQ(16u, e->layout.width);
    ASSERT_EQ(32u, (unsigned)e->width); // (the guest's size)
    ASSERT(wl_gxc_texel_read(WL_GXC_RGBA8, e->image, e->layout.image_bytes, 16, 16, 3, 5, rgba));
    ASSERT_EQ(0, rgba[0]);
    ASSERT_EQ(255, rgba[1]);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(1u, s.reduced);
    ASSERT_EQ(0u, s.no_memory);
    // drawn alone in the frames after: whole again only once the others have not been drawn for
    // WL_NV2A_TEXCACHE_RESTORE_FRAMES frames (their images then give way)
    for (f = 1; f < WL_NV2A_TEXCACHE_RESTORE_FRAMES; f++) {
        wl_nv2a_texcache_frame_done(&cache);
        e = wl_nv2a_texcache_get(&cache, g.dev, &big, false, &made);
        ASSERT(e != NULL);
        ASSERT_FALSE(made);
        ASSERT_EQ(1u, (unsigned)e->reduced);
    }
    wl_nv2a_texcache_frame_done(&cache);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(1u, s.frame_reduced); // (drawn smaller in the frame just finished)
    e = wl_nv2a_texcache_get(&cache, g.dev, &big, false, &made);
    ASSERT(e != NULL);
    ASSERT(made);
    ASSERT_EQ(0u, (unsigned)e->reduced);
    ASSERT_EQ(32u, e->layout.width);
    ASSERT(wl_gxc_texel_read(WL_GXC_RGBA8, e->image, e->layout.image_bytes, 32, 32, 7, 9, rgba));
    ASSERT_EQ(255, rgba[0]);
    ASSERT_EQ(0, rgba[1]);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(1u, s.restored);
    wl_nv2a_texcache_frame_done(&cache);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(0u, s.frame_reduced);
    ASSERT(s.evicted >= 1 && s.evicted <= 3);
    ASSERT_EQ(4096u + 1024u * (3u - s.evicted), (unsigned)s.bytes);
    ASSERT(wl_heap_check(&cache.heap));
    wl_nv2a_texcache_clear(&cache);
    ASSERT_EQ(0u, cache.heap.live);
    t_destroy(&g);
    PASS();
}

// A texture kept smaller while every other image is drawn in each frame (none gives way) and no gap
// could take it whole: its tries at being made whole leave it as it is without reading its texels
// (they would touch the guest's pages once a second, and the smaller image would only be made again).
// Its bytes are changed behind the write watch's back: the image must not see it.
TEST cache_smaller_kept_without_reading(void) {
    static WlNv2aTexCache cache;
    // room for four 16x16 RGBA8 images (1 KiB each, with its heap header) and a little more
    static uint8_t arena[4 * (1024 + 32) + 32 + 256];
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t, big, other[3];
    WlNv2aTexCacheStats s;
    const WlNv2aTexEntry *e;
    uint8_t rgba[4];
    bool made;
    unsigned i, f;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    memset(&g_w, 0, sizeof g_w);
    g_w.epoch = 1;
    // a swizzled A8R8G8B8 32x32 of three levels: level 0 red, level 1 green, level 2 blue
    for (i = 0; i < 32 * 32; i++) {
        wl_wr_le32(&g.ram[0x200000 + 4 * i], 0xFFFF0000u);
    }
    for (i = 0; i < 16 * 16; i++) {
        wl_wr_le32(&g.ram[0x200000 + 4096 + 4 * i], 0xFF00FF00u);
    }
    for (i = 0; i < 8 * 8; i++) {
        wl_wr_le32(&g.ram[0x200000 + 4096 + 1024 + 4 * i], 0xFF0000FFu);
    }
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    set_texture(&g, 1, 0x200000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 5, 5, 3, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 1, &big));

    memset(&cfg, 0, sizeof cfg);
    cfg.arena = arena;
    cfg.arena_bytes = sizeof arena;
    cfg.watch = w_watch;
    cfg.written = w_written;
    wl_nv2a_texcache_init(&cache, &cfg);
    for (i = 0; i < 3; i++) {
        other[i] = t;
        other[i].phys = 0x100000 + 0x1000 * i;
        other[i].format_word ^= i << 28; // (another key)
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[i], false, &made) != NULL);
    }
    e = wl_nv2a_texcache_get(&cache, g.dev, &big, false, &made);
    ASSERT(e != NULL && e->reduced == 1);
    // level 1 made red behind the watch's back (no store it sees)
    for (i = 0; i < 16 * 16; i++) {
        wl_wr_le32(&g.ram[0x200000 + 4096 + 4 * i], 0xFFFF0000u);
    }
    // the others drawn in every frame: three tries at making the 32x32 whole, none with room
    for (f = 1; f <= 3u * WL_NV2A_TEXCACHE_RESTORE_FRAMES; f++) {
        wl_nv2a_texcache_frame_done(&cache);
        for (i = 0; i < 3; i++) {
            ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[i], false, &made) != NULL);
            ASSERT_FALSE(made);
        }
        e = wl_nv2a_texcache_get(&cache, g.dev, &big, false, &made);
        ASSERT(e != NULL);
        ASSERT_FALSE(made);
        ASSERT_EQ(1u, (unsigned)e->reduced);
    }
    // still the green it was made from: its texels were not read again
    ASSERT(wl_gxc_texel_read(WL_GXC_RGBA8, e->image, e->layout.image_bytes, 16, 16, 3, 5, rgba));
    ASSERT_EQ(0, rgba[0]);
    ASSERT_EQ(255, rgba[1]);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(0u, s.restored);
    ASSERT_EQ(0u, s.evicted);
    ASSERT(wl_heap_check(&cache.heap));
    wl_nv2a_texcache_clear(&cache);
    t_destroy(&g);
    PASS();
}

static unsigned g_gpu_waits;

static void count_gpu_wait(void) {
    g_gpu_waits++;
}

// Frames overlapped (gpu_lag 1): a texture drawn in every frame is still made whole again (beside its
// smaller image, which goes back once the GPU is past it); and an image finding no room while only
// the frame before's images hold the memory waits for the GPU once, rather than being kept smaller.
TEST cache_overlapped_restores_and_waits(void) {
    static WlNv2aTexCache cache;
    // (four 16x16 images and the 32x32's smaller one, and 2 KiB: no room for the 32x32 beside the four,
    // and its whole image fits only where they were)
    static uint8_t arena[5 * (1024 + 32) + 2048 + 32];
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t, big, other[4];
    const WlNv2aTexEntry *e;
    bool made;
    unsigned i, f;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    set_texture(&g, 1, 0x200000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 5, 5, 3, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 1, &big));
    for (i = 0; i < 4; i++) {
        other[i] = t;
        other[i].phys = 0x100000 + 0x1000 * i;
        other[i].format_word ^= i << 28;
    }

    // drawn in every frame: whole again after WL_NV2A_TEXCACHE_RESTORE_FRAMES frames all the same
    memset(&cfg, 0, sizeof cfg);
    cfg.arena = arena;
    cfg.arena_bytes = sizeof arena;
    cfg.gpu_lag = 1;
    wl_nv2a_texcache_init(&cache, &cfg);
    for (i = 0; i < 4; i++) {
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[i], false, &made) != NULL);
    }
    e = wl_nv2a_texcache_get(&cache, g.dev, &big, false, &made);
    ASSERT(e != NULL && e->reduced == 1);
    for (f = 1; f < WL_NV2A_TEXCACHE_RESTORE_FRAMES; f++) {
        wl_nv2a_texcache_frame_done(&cache);
        e = wl_nv2a_texcache_get(&cache, g.dev, &big, false, &made);
        ASSERT(e != NULL && e->reduced == 1);
    }
    wl_nv2a_texcache_frame_done(&cache);
    e = wl_nv2a_texcache_get(&cache, g.dev, &big, false, &made);
    ASSERT(e != NULL);
    ASSERT(made);
    ASSERT_EQ(0u, (unsigned)e->reduced);
    ASSERT_EQ(32u, e->layout.width);
    ASSERT_EQ(1u, cache.pending_count); // (the smaller image: the GPU may be drawing the frame before from it)
    wl_nv2a_texcache_frame_done(&cache);
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT_EQ(0u, cache.pending_count);
    ASSERT(wl_heap_check(&cache.heap));
    wl_nv2a_texcache_clear(&cache);
    ASSERT_EQ(0u, cache.heap.live);

    // the others drawn in the frame before alone: the GPU waited for, and the texture whole at once
    cfg.gpu_wait = count_gpu_wait;
    wl_nv2a_texcache_init(&cache, &cfg);
    g_gpu_waits = 0;
    for (i = 0; i < 4; i++) {
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other[i], false, &made) != NULL);
    }
    wl_nv2a_texcache_frame_done(&cache);
    e = wl_nv2a_texcache_get(&cache, g.dev, &big, false, &made);
    ASSERT(e != NULL);
    ASSERT_EQ(0u, (unsigned)e->reduced);
    ASSERT_EQ(1u, g_gpu_waits);
    ASSERT(wl_heap_check(&cache.heap));
    wl_nv2a_texcache_clear(&cache);
    ASSERT_EQ(0u, cache.heap.live);
    t_destroy(&g);
    PASS();
}

// The frame budget: once a frame has made its bytes, new textures are put off (NULL, listed once),
// made by wl_nv2a_texcache_work while the GPU draws, and the list forgotten at the frame's end (a
// texture not made then is made at its lookup in the next frame, whose budget is new).
TEST cache_frame_budget_puts_off(void) {
    static WlNv2aTexCache cache;
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t, tex[6];
    bool made;
    unsigned i;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    for (i = 0; i < 6; i++) {
        tex[i] = t;
        tex[i].phys = 0x100000 + 0x1000 * i;
    }
    memset(&cfg, 0, sizeof cfg);
    cfg.frame_budget = 2 * t.total_bytes; // (two 16x16 a frame)
    wl_nv2a_texcache_init(&cache, &cfg);
    for (i = 0; i < 5; i++) {
        const WlNv2aTexEntry *e = wl_nv2a_texcache_get(&cache, g.dev, &tex[i], false, &made);
        ASSERT_EQ(i < 2, e != NULL);
        ASSERT_EQ(i < 2, made);
    }
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &tex[2], false, &made) == NULL);
    ASSERT_EQ(4u, cache.stats.deferred);
    ASSERT_EQ(3u, cache.deferred_count);
    // (made while the GPU draws, in the order the draws wanted them)
    ASSERT(wl_nv2a_texcache_work(&cache, g.dev, &made) && made);
    ASSERT(wl_nv2a_texcache_work(&cache, g.dev, &made) && made);
    ASSERT(!wl_nv2a_texcache_work(&cache, g.dev, &made) && made);
    ASSERT(!wl_nv2a_texcache_work(&cache, g.dev, &made) && !made);
    ASSERT_EQ(3u, cache.stats.made_early);
    ASSERT_EQ(5u, cache.stats.converted);
    for (i = 0; i < 5; i++) {
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &tex[i], false, &made) != NULL && !made);
    }
    // put off and not made by the frame's end: made in the next frame
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &tex[5], false, &made) == NULL);
    wl_nv2a_texcache_frame_done(&cache);
    ASSERT_EQ(0u, cache.deferred_count);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &tex[5], false, &made) != NULL && made);
    // no budget: nothing put off
    wl_nv2a_texcache_clear(&cache);
    cfg.frame_budget = 0;
    wl_nv2a_texcache_init(&cache, &cfg);
    for (i = 0; i < 6; i++) {
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &tex[i], false, &made) != NULL && made);
    }
    ASSERT_EQ(0u, cache.stats.deferred);
    wl_nv2a_texcache_clear(&cache);
    t_destroy(&g);
    PASS();
}

// The frame's share: a frame that lasts long (so far, or the frame before it) makes frame_share bytes a
// millisecond past the frame budget instead of putting textures off; a short one keeps the budget, and
// without the share (texstreamold) the budget holds whatever the frame's length.
static uint64_t g_share_clock_us;
static uint64_t share_clock(void) {
    return g_share_clock_us;
}

TEST cache_frame_share_makes_a_long_frame_whole(void) {
    static WlNv2aTexCache cache;
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t, tex[24];
    bool made;
    unsigned i, pass;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    for (i = 0; i < 24; i++) {
        tex[i] = t;
        tex[i].phys = 0x100000 + 0x1000 * i;
    }
    for (pass = 0; pass < 2; pass++) {
        bool share = pass == 0;
        memset(&cfg, 0, sizeof cfg);
        cfg.frame_budget = 2 * t.total_bytes;                // (two 16x16 a frame)
        cfg.frame_share = share ? t.total_bytes : 0;         // (one a millisecond of the frame)
        cfg.clock_us = share_clock;
        g_share_clock_us = 1000000u;
        wl_nv2a_texcache_init(&cache, &cfg);
        // a short frame (0 ms so far, none before): the budget
        for (i = 0; i < 3; i++) {
            ASSERT_EQ(i < 2, wl_nv2a_texcache_get(&cache, g.dev, &tex[i], false, &made) != NULL);
        }
        ASSERT_EQ(1u, cache.stats.deferred);
        ASSERT_EQ(0u, cache.stats.shared);
        ASSERT_EQ(1u, cache.stats.put_off_logged);
        g_share_clock_us += 1000u;
        wl_nv2a_texcache_frame_done(&cache);
        // a frame 4 ms in (the one before 1 ms): four made, the fifth put off; texstreamold: two
        g_share_clock_us += 4000u;
        for (i = 3; i < 8; i++) {
            ASSERT_EQ(i < (share ? 7u : 5u), wl_nv2a_texcache_get(&cache, g.dev, &tex[i], false, &made) != NULL);
        }
        ASSERT_EQ(share ? 2u : 0u, cache.stats.shared);
        ASSERT_EQ(share ? 2u : 4u, cache.stats.deferred);
        g_share_clock_us += 1000u;
        wl_nv2a_texcache_frame_done(&cache);
        // at the start of the next (0 ms in, the one before 5 ms): five made, by the frame before's length
        for (i = 8; i < 14; i++) {
            ASSERT_EQ(i < (share ? 13u : 10u), wl_nv2a_texcache_get(&cache, g.dev, &tex[i], false, &made) != NULL);
        }
        ASSERT_EQ(share ? 5u : 0u, cache.stats.shared);
        ASSERT_EQ(share ? 5u * t.total_bytes : 2u * t.total_bytes, cache.stats.largest_allowance);
        // (each put-off logged: a frame's first few)
        ASSERT_EQ(cache.stats.deferred, cache.stats.put_off_logged);
        wl_nv2a_texcache_clear(&cache);
    }
    t_destroy(&g);
    PASS();
}

// A scene's start (cfg.scene_burst): once a frame has met WL_NV2A_TEXCACHE_BURST_NEW new textures, one in
// four of those it looked up at least, it makes up to half the budget past the frame budget, and so does the
// frame after it while one in four of its textures are new; a frame of kept textures with a few new keeps the
// budget.
TEST cache_scene_start_makes_its_textures(void) {
    static WlNv2aTexCache cache;
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t, tex[40];
    bool made;
    unsigned i;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    for (i = 0; i < 40; i++) {
        tex[i] = t;
        tex[i].phys = 0x100000 + 0x1000 * i;
    }
    memset(&cfg, 0, sizeof cfg);
    cfg.frame_budget = 2 * t.total_bytes; // (two 16x16 a frame)
    cfg.scene_burst = true;
    wl_nv2a_texcache_init(&cache, &cfg);
    // the scene's first frame: two by the budget, put off until the eighth new one, then made
    for (i = 0; i < 12; i++) {
        bool want = i < 2 || i >= WL_NV2A_TEXCACHE_BURST_NEW;
        ASSERT_EQ(want, wl_nv2a_texcache_get(&cache, g.dev, &tex[i], false, &made) != NULL);
    }
    ASSERT_EQ(1u, cache.stats.burst_frames);
    ASSERT_EQ(4u, cache.stats.shared);
    // (a texture put off before, looked up again in the frame: made now)
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &tex[2], false, &made) != NULL && made);
    wl_nv2a_texcache_frame_done(&cache);
    // the frame after: the rest it put off made, though fewer than eight are new
    for (i = 3; i < WL_NV2A_TEXCACHE_BURST_NEW; i++) {
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &tex[i], false, &made) != NULL && made);
    }
    ASSERT_EQ(2u, cache.stats.burst_frames);
    wl_nv2a_texcache_frame_done(&cache);
    // a frame of play: the twelve kept, then four new: the budget's two, two put off
    for (i = 0; i < 12; i++) {
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &tex[i], false, &made) != NULL && !made);
    }
    for (i = 12; i < 16; i++) {
        ASSERT_EQ(i < 14, wl_nv2a_texcache_get(&cache, g.dev, &tex[i], false, &made) != NULL);
    }
    ASSERT_EQ(2u, cache.stats.burst_frames);
    wl_nv2a_texcache_frame_done(&cache);
    // a frame of new textures alone after a frame of play: a scene's start again; without scene_burst, the budget
    for (i = 16; i < 40; i++) {
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &tex[i], false, &made) != NULL ||
               i < 16 + WL_NV2A_TEXCACHE_BURST_NEW);
    }
    ASSERT_EQ(3u, cache.stats.burst_frames);
    wl_nv2a_texcache_clear(&cache);
    cfg.scene_burst = false;
    wl_nv2a_texcache_init(&cache, &cfg);
    for (i = 0; i < 12; i++) {
        ASSERT_EQ(i < 2, wl_nv2a_texcache_get(&cache, g.dev, &tex[i], false, &made) != NULL);
    }
    ASSERT_EQ(0u, cache.stats.burst_frames);
    wl_nv2a_texcache_clear(&cache);
    t_destroy(&g);
    PASS();
}

// The frame budget while the GPU is behind (its fence says the frame before is not retired: the frame's end
// waits for it then anyway): new textures made past the budget, not put off; once the GPU has caught up the
// budget holds again. texbudgetold: put off either way.
TEST cache_budget_lets_through_while_the_gpu_is_behind(void) {
    static WlNv2aTexCache cache;
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t, tex[7];
    bool made;
    unsigned i, pass;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    for (i = 0; i < 7; i++) {
        tex[i] = t;
        tex[i].phys = 0x100000 + 0x1000 * i;
    }
    for (pass = 0; pass < 2; pass++) {
        memset(&g_fence, 0, sizeof g_fence);
        memset(&cfg, 0, sizeof cfg);
        cfg.frame_budget = 2 * t.total_bytes; // (two 16x16 a frame)
        cfg.gpu_lag = 1;
        cfg.gpu_frame = fence_frame;
        cfg.gpu_retired = fence_retired;
        cfg.budget_old = pass == 1;
        wl_nv2a_texcache_init(&cache, &cfg);
        g_fence.index = 5; // (the GPU still on frame 4)
        g_fence.retired = 4;
        for (i = 0; i < 5; i++) {
            const WlNv2aTexEntry *e = wl_nv2a_texcache_get(&cache, g.dev, &tex[i], false, &made);
            ASSERT_EQ(pass == 0 || i < 2, e != NULL);
        }
        ASSERT_EQ(pass == 0 ? 3u : 0u, cache.stats.past_budget);
        ASSERT_EQ(pass == 0 ? 0u : 3u, cache.stats.deferred);
        g_fence.retired = 5; // (caught up: the budget holds)
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &tex[5], false, &made) == NULL);
        ASSERT_EQ(pass == 0 ? 1u : 4u, cache.stats.deferred);
        wl_nv2a_texcache_clear(&cache);
    }
    t_destroy(&g);
    PASS();
}

// A wait inside a lookup that gives the guest lock up (the runtime's gx_wait_idle, counted by
// lock_generation), during which another guest thread stores to the texels, and the wait's work asked
// (wl_gx's wait work: wl_nv2a_texcache_work)
static struct {
    TGuest *g;
    WlNv2aTexCache *cache;
    uint32_t gen;
    unsigned waits;
    bool fail_alloc, work;
} g_lk;

static uint32_t lk_generation(void) {
    return g_lk.gen;
}

static void lk_wait(void) {
    g_lk.waits++;
    g_lk.gen++;
    g_lk.g->ram[0x100004] ^= 0x5A;
    g_lk.fail_alloc = false;
    if (g_lk.work) {
        bool made;
        (void)wl_nv2a_texcache_work(g_lk.cache, g_lk.g->dev, &made);
    }
}

static void *lk_alloc(void *user, size_t bytes) {
    (void)user;
    return g_lk.fail_alloc ? NULL : malloc(bytes);
}

static void lk_release(void *user, void *memory) {
    (void)user;
    free(memory);
}

// A texture rewritten and made again while the GPU may read it, its new image found only after a wait for
// the GPU that gave the lock up, the texels stored to meanwhile: the image and its hash are of the bytes
// after the wait (the next frame finds it unchanged); texwaitold: hashed before, converted after, so the
// next frame makes it again. And the wait's work inside the lookup refused (texwaitold: done there).
TEST cache_reads_again_after_the_lock_was_given_up(void) {
    static WlNv2aTexCache cache;
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t, other, later;
    bool made;
    unsigned pass;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    other = t;
    other.phys = 0x101000;
    later = t;
    later.phys = 0x102000;
    for (pass = 0; pass < 2; pass++) {
        memset(&g_lk, 0, sizeof g_lk);
        g_lk.g = &g;
        g_lk.cache = &cache;
        memset(&cfg, 0, sizeof cfg);
        cfg.gpu_lag = 1;
        cfg.gpu_wait = lk_wait;
        cfg.alloc = lk_alloc;
        cfg.release = lk_release;
        cfg.lock_generation = lk_generation;
        cfg.waits_old = pass == 1;
        wl_nv2a_texcache_init(&cache, &cfg);
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL && made);
        wl_nv2a_texcache_frame_done(&cache);
        // (the next frame: its budget spent by another texture, a third put off)
        cache.cfg.frame_budget = 1;
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &other, false, &made) != NULL && made);
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &later, false, &made) == NULL);
        ASSERT_EQ(1u, cache.deferred_count);
        g.ram[0x100000] ^= 0xFF; // (rewritten: made again, beside its old image, which the GPU may read)
        g_lk.fail_alloc = true;  // (no room for it before the GPU is waited for)
        g_lk.work = true;
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL && made);
        g_lk.work = false;
        ASSERT_EQ(1u, g_lk.waits);
        ASSERT_EQ(pass == 0 ? 1u : 0u, cache.stats.rechecked);
        ASSERT_EQ(pass == 0 ? 1u : 0u, cache.stats.work_refused);
        ASSERT_EQ(pass == 0 ? 1u : 0u, cache.deferred_count); // (texwaitold: made inside the lookup's wait)
        wl_nv2a_texcache_frame_done(&cache);
        cache.cfg.frame_budget = 0;
        ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
        ASSERT_EQ(pass == 1, made); // (unchanged since it was made: found as it was)
        wl_nv2a_texcache_clear(&cache);
    }
    t_destroy(&g);
    PASS();
}

// The arena's ends: the GPU's other pictures (spare pieces) from its top, the images from its bottom
// (texarenaold: the pieces where an image would go); and the debug fill (heapfill) over a freed image.
TEST cache_arena_pieces_at_the_top_and_fill(void) {
    static WlNv2aTexCache cache;
    static _Alignas(32) uint8_t arena[16384];
    TGuest g;
    WlNv2aTexCacheConfig cfg;
    WlNv2aTexture t;
    WlNv2aTexCacheMemory m;
    const WlNv2aTexEntry *e;
    uint8_t *piece, *image;
    bool made;
    unsigned i;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    memset(&cfg, 0, sizeof cfg);
    cfg.arena = arena;
    cfg.arena_bytes = sizeof arena;
    cfg.fill = true;
    wl_nv2a_texcache_init(&cache, &cfg);
    piece = wl_nv2a_texcache_spare_alloc(&cache, 4096);
    ASSERT(piece != NULL && piece + 4096 == cache.heap.base + cache.heap.size);
    e = wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made);
    ASSERT(e != NULL && made && (uint8_t *)e->image == cache.heap.base + 32);
    image = e->image;
    ASSERT(wl_nv2a_texcache_spare_free(&cache, piece));
    wl_nv2a_texcache_clear(&cache); // (the image freed: the fill's bytes, but for the free list's links)
    for (i = 16; i < 1024; i++) {
        ASSERT_EQ(WL_HEAP_FREE_FILL, image[i]);
    }
    wl_nv2a_texcache_memory(&cache, &m);
    ASSERT_EQ(0u, m.fill_broken);
    ASSERT(wl_heap_check(&cache.heap));
    cfg.arena_old = true;
    cfg.fill = false;
    wl_nv2a_texcache_init(&cache, &cfg);
    piece = wl_nv2a_texcache_spare_alloc(&cache, 4096);
    ASSERT(piece == cache.heap.base + 32);
    ASSERT(wl_nv2a_texcache_spare_free(&cache, piece));
    t_destroy(&g);
    PASS();
}

static WlResult sink_count(void *user, const void *data, uint32_t bytes) {
    (void)data;
    *(uint32_t *)user += bytes;
    return WL_OK;
}

// A capture begun inside a frame: the textures checked before it are read again at their next use
// (the capture must hold every texture its draws read), once.
TEST cache_reads_again_when_a_capture_begins(void) {
    static WlNv2aTexCache cache;
    TGuest g;
    WlNv2aTexture t;
    WlNv2aTexCacheStats s;
    WlNv2aCaptureSink sink;
    uint32_t written = 0, before;
    bool made;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 4, 4, 1, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    wl_nv2a_texcache_init(&cache, NULL);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(1u, s.checks);
    sink.user = &written;
    sink.write = sink_count;
    ASSERT_EQ(WL_OK, wl_nv2a_capture_begin(g.dev, &sink));
    before = written;
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    ASSERT_FALSE(made);
    ASSERT(written >= before + 16u * 16u * 4u); // (its texels in the capture)
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(2u, s.checks);
    wl_nv2a_capture_end(g.dev);
    wl_nv2a_texcache_clear(&cache);
    t_destroy(&g);
    PASS();
}

// a capture's sink as slow as the console's card: 25 ms for each texture's bytes
static WlResult sink_slow(void *user, const void *data, uint32_t bytes) {
    (void)data;
    if (bytes >= 1024u) {
        uint64_t t0 = wl_platform_time_us();
        while (wl_platform_time_us() - t0 < 25000u) {
        }
    }
    *(uint32_t *)user += bytes;
    return WL_OK;
}

// The texture work of a frame a capture ran in (its copy of every texture written out inside the
// lookups: seconds on the console's card) is counted apart: not the textures' work, worst frame
// or slow frames, and none of its parts; a frame without one is counted as before, its parts
// within its work.
TEST cache_counts_a_capture_frame_apart(void) {
    static WlNv2aTexCache cache;
    TGuest g;
    WlNv2aTexture t;
    WlNv2aTexCacheStats s, before;
    WlNv2aCaptureSink sink;
    uint32_t written = 0;
    uint64_t parts;
    bool made;
    ASSERT(t_create(&g, NULL) != NULL);
    t_setup_3d(&g);
    set_texture(&g, 0, 0x100000, tex_format(WL_NV2A_TEX_SZ_A8R8G8B8, 6, 6, 1, false));
    t_kick(&g);
    ASSERT(wl_nv2a_texture(wl_nv2a_kelvin(g.dev), 0, &t));
    wl_nv2a_texcache_init(&cache, NULL);
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL && made);
    wl_nv2a_texcache_frame_done(&cache);
    wl_nv2a_texcache_stats(&cache, &before);
    ASSERT_EQ(0u, before.capture_frames);
    sink.user = &written;
    sink.write = sink_slow;
    ASSERT_EQ(WL_OK, wl_nv2a_capture_begin(g.dev, &sink));
    g.ram[0x100000] ^= 0xFFu; // (texels the capture has not seen: copied out at the lookup)
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    ASSERT(written >= 64u * 64u * 4u); // (its texels in the capture)
    wl_nv2a_capture_end(g.dev);
    wl_nv2a_texcache_frame_done(&cache);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(1u, s.capture_frames);
    ASSERT(s.capture_us >= 25000u);
    ASSERT_EQ(before.work_us, s.work_us);
    ASSERT_EQ(before.worst_frame_us, s.worst_frame_us);
    ASSERT_EQ(0u, s.frames_over_20ms);
    ASSERT_EQ(before.parts.read_us, s.parts.read_us);
    ASSERT_EQ(before.parts.hash_us, s.parts.hash_us);
    // (a frame after it: counted, its parts within its work)
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made) != NULL);
    wl_nv2a_texcache_frame_done(&cache);
    wl_nv2a_texcache_stats(&cache, &s);
    ASSERT_EQ(1u, s.capture_frames);
    parts = s.parts.convert_us + s.parts.hash_us + s.parts.room_us + s.parts.wait_us + s.parts.watch_us +
            s.parts.read_us + s.parts.flush_us;
    ASSERT(parts <= s.work_us);
    wl_nv2a_texcache_clear(&cache);
    t_destroy(&g);
    PASS();
}

SUITE(texture_suite) {
    RUN_TEST(stage_registers_decoded);
    RUN_TEST(conversions_sample_as_the_nv2a_would);
    RUN_TEST(swizzled_levels_and_luminance);
    RUN_TEST(swizzled_a4r4g4b4_tile_by_tile);
    RUN_TEST(dxt_and_palettes);
    RUN_TEST(cube_maps_become_sphere_maps);
    RUN_TEST(a_falloff_cube_becomes_its_lit_face);
    RUN_TEST(conversions_need_no_zeroing_first);
    RUN_TEST(a_texture_without_levels_halved);
    RUN_TEST(cache_keeps_finds_changes_and_evicts);
    RUN_TEST(cache_watched_and_in_an_arena);
    RUN_TEST(cache_arena_window);
    RUN_TEST(cache_arena_gives_back_written_first);
    RUN_TEST(cache_keeps_smaller_for_want_of_memory);
    RUN_TEST(cache_smaller_kept_without_reading);
    RUN_TEST(cache_overlapped_restores_and_waits);
    RUN_TEST(cache_frees_only_what_the_gpu_retired);
    RUN_TEST(cache_converts_in_place_only_what_the_gpu_retired);
    RUN_TEST(texguard_sees_changes_and_rewrites);
    RUN_TEST(arenaguard_finds_a_changed_image_and_the_cache_makes_it_again);
    RUN_TEST(arenaguard_counts_frees_in_use_overlaps_and_keeps_its_budget);
    RUN_TEST(cache_frame_budget_puts_off);
    RUN_TEST(cache_frame_share_makes_a_long_frame_whole);
    RUN_TEST(cache_scene_start_makes_its_textures);
    RUN_TEST(cache_budget_lets_through_while_the_gpu_is_behind);
    RUN_TEST(cache_reads_again_after_the_lock_was_given_up);
    RUN_TEST(cache_arena_pieces_at_the_top_and_fill);
    RUN_TEST(cache_reads_again_when_a_capture_begins);
    RUN_TEST(cache_counts_a_capture_frame_apart);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(texture_suite);
    GREATEST_MAIN_END();
}
