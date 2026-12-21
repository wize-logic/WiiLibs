// SPDX-License-Identifier: MIT
// The GX texture conformance cases (gxconf_tex.c): GX's texture unit and EFB copies on the console against wl/gxsoft's,
// in gxconf.h's file format, run by the same console driver (gxconf_console.c, as wl_gxconf_gxtex.dol) and written by
// the same wlt_gxconf_run (this file's cases in place of gxconf.c's). xbox/tools/gxtex_compare.py compares the two.
//
// What is probed: every texture format the texture unit reads (I4, I8, IA4, IA8, RGB565, RGB5A3, RGBA8, CMPR in
// both of its block modes, C4 and C8 through each TLUT format, C14X2), texel by texel at one pixel a texel (the
// colour, and the alpha in a second panel), sizes that are not a whole number of tiles; the bilinear filter's
// weights (every 7-bit fraction), the wrap modes with both filters across the edges; texture coordinates far from 0
// (up to 60K texels: GX.pdf 8.3.4, S17.7 in GPG 10.2); the level of detail (GX.pdf 8.3.5: its log2, its quad, the
// diagonal or edge form, the bias in S2.5, min/max LOD in U4.4, the bias clamp, anisotropy), the four mip filters
// and where the magnifying filter stops; indirect texture offsets (GX.pdf 10.2, its matrix, scale and wrap); EFB
// copies into every texture copy format (GX.pdf 8.4, Table 8-4: colour, intensity, the R/RA copies, the Z
// formats) from both EFB formats, the box filter, the clear, and the display copy's gamma.
//
// Cases the platform layer cannot express (C14X2, min/max LOD, edge LOD, bias clamp, anisotropy, indirect, the Z,
// box-filtered, YUV-intensity and gamma copies) are drawn on the console by gxconf_tex_wii.c straight through
// libogc; on the host they are predicted by what the layer can draw that must give the same pixels, or by the
// SDK's formula (each case's comment says which), so a difference names the rule the console does not follow.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "xbox/tests/gpu/gxconf.h"

enum {
    // a record whose samples are bytes the GPU wrote to memory (an EFB copy), three a sample in the colour word's
    // r, g and b (its a 0xFF), the depth word 0; the window's w and h are the samples' columns and rows
    WLT_GXTEX_F_BYTES = 1u << 2,
};

// GX's own numbers (the SDK's Code C-5 and Table 8-4, libogc's GX_TF_*, GX_CTF_*, GX_TL_*): the raw path's formats
enum {
    WLT_TF_I4 = 0x0, WLT_TF_I8 = 0x1, WLT_TF_IA4 = 0x2, WLT_TF_IA8 = 0x3, WLT_TF_RGB565 = 0x4, WLT_TF_RGB5A3 = 0x5,
    WLT_TF_RGBA8 = 0x6, WLT_TF_C4 = 0x8, WLT_TF_C8 = 0x9, WLT_TF_C14X2 = 0xA, WLT_TF_CMPR = 0xE,
    WLT_TF_Z8 = 0x11, WLT_TF_Z16 = 0x13, WLT_TF_Z24X8 = 0x16,
    WLT_CTF_R4 = 0x20, WLT_CTF_RA4 = 0x22, WLT_CTF_RA8 = 0x23, WLT_CTF_A8 = 0x27, WLT_CTF_R8 = 0x28, WLT_CTF_G8 = 0x29,
    WLT_CTF_B8 = 0x2A, WLT_CTF_RG8 = 0x2B, WLT_CTF_GB8 = 0x2C,
    WLT_CTF_Z4 = 0x30, WLT_CTF_Z8M = 0x39, WLT_CTF_Z8L = 0x3A, WLT_CTF_Z16L = 0x3C,
};

#if defined(__wii__)
// A texture object as GX_InitTexObj(CI) and GX_InitTexObjLOD take it.
typedef struct WltGxTexRaw {
    const void *image; // committed
    uint16_t width, height;
    uint8_t format; // WLT_TF_*
    uint8_t mips;   // levels (1: none)
    uint8_t wrap_s, wrap_t, min_filter, mag_filter;
    float min_lod, max_lod, lod_bias;
    bool bias_clamp, edge_lod;
    uint8_t max_aniso; // 0, 1, 2: GX_ANISO_1, _2, _4
    const void *tlut;  // C4, C8, C14X2: the entries (committed), their format (GX_TL_*) and count
    uint8_t tlut_format;
    uint16_t tlut_count;
} WltGxTexRaw;

// An indirect stage reading `map` (a texture object) at texture coordinate 1, its offsets added to the regular
// lookup's coordinate 0 (GX_SetTevIndirect's arguments).
typedef struct WltGxIndRaw {
    WltGxTexRaw map;
    uint8_t format, bias, matrix, wrap_s, wrap_t; // GX_ITF_*, GX_ITB_*, GX_ITM_*, GX_ITW_*
    float m[2][3];
    int8_t scale_exp;
} WltGxIndRaw;

// Draws `n` vertices (triangles; each (x, y, s0, t0, s1, t1): the pixel, coordinate 0 and coordinate 1, normalised)
// at depth 0.5 through the orthographic projection `projection` over the 640 x 480 viewport, the texture `tex` on map
// 0 read by one TEV stage (the colour TEXC, or `alpha` TEXA in all three, the alpha TEXA), `ind` (NULL: none) on map
// 1, straight through libogc; GX's state as wl/platform found it is forgotten after (wl_gx_invalidate_shadow).
void wlt_gxtex_raw_draw(const WltGxTexRaw *tex, const WltGxIndRaw *ind, bool alpha, const float projection[4][4],
                        const float (*v)[6], unsigned n);
// GX_SetTexCopySrc(x, y, w, h), GX_SetTexCopyDst(w or w / 2 with the box filter, ..., format, box), GX_CopyTex(dst),
// unfiltered; `dst` invalidated before.
void wlt_gxtex_raw_copy(int x, int y, int w, int h, uint8_t format, bool box, void *dst, uint32_t bytes);
// The display copy of the EFB rectangle (x, y, w, h) into `dst` (YUYV, w by h) with GX_SetDispCopyGamma(gamma), the
// display copy's own set-up put back after.
void wlt_gxtex_raw_display_copy(int x, int y, int w, int h, uint8_t gamma, void *dst, uint32_t bytes);
// GX_SetDither(on) (GX_Init's default: on)
void wlt_gxtex_raw_dither(bool on);
#endif
