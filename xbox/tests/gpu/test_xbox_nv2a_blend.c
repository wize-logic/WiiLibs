// SPDX-License-Identifier: MIT
// xbox/tests/gpu/test_xbox_nv2a_blend.c: a reference model of the NV2A's blending against GX's blender running
// the forms nv2a_raster.c gives. The NV2A's: XDK 3911 D3DBLEND and D3DBLENDOP (the source times its factor and
// the destination times its factor added or subtracted either way round, clamped to [0, 1]; MIN and MAX of the
// source and destination, "Result = MAX(Source, Destination)", the factors not read), in 8 bits a channel, rounded
// to nearest. GX's: RVL SDK GX.pdf 11.3.1 p124 (Equation 11-1: each 8-bit colour times its factor normalised by
// its top bit added to itself, 255 = 1.0, rounded, the two added and clamped to 255; Equation 11-2: destination
// minus source, no factors, clamped at 0), stored in the EFB at 8 bits a channel or at RGBA6's 6 (truncated,
// read back with the top bits repeated: the wl/gxsoft reference's and Dolphin's reading of the EFB formats).
// The checks: MAX's two passes (wl_nv2a_gx_blend_max_pass) exact at 8 bits and within a step at 6, a primitive at
// a time where fragments overlap, against one pass's approximation; MIN's approximation measured; and every
// one-pass mapping wl_nv2a_gx_blend_color_of calls exact within a rounding step of the reference.
#include "greatest.h"
#include "xbox/gpu/nv2a_pipeline.h"
#include "xbox/gpu/nv2a_regs.h"

#include <stdio.h>
#include <stdlib.h>

// ---- the NV2A's (the reference) ----------------------------------------------------------------------------

// a D3DBLEND factor's value for channel c (0..255 for 0..1); alpha is channel 3
static unsigned nv2a_factor(uint32_t factor, const uint8_t s[4], const uint8_t d[4], uint32_t color, unsigned c) {
    unsigned constant = c == 3 ? color >> 24 : (color >> (16u - 8u * c)) & 0xFFu; // (ARGB; channels R, G, B, A)

    switch (factor) {
    case WL_NV2A_BLEND_ZERO:
        return 0;
    case WL_NV2A_BLEND_ONE:
        return 255;
    case WL_NV2A_BLEND_SRC_COLOR:
        return s[c];
    case WL_NV2A_BLEND_ONE_MINUS_SRC_COLOR:
        return 255u - s[c];
    case WL_NV2A_BLEND_SRC_ALPHA:
        return s[3];
    case WL_NV2A_BLEND_ONE_MINUS_SRC_ALPHA:
        return 255u - s[3];
    case WL_NV2A_BLEND_DST_ALPHA:
        return d[3];
    case WL_NV2A_BLEND_ONE_MINUS_DST_ALPHA:
        return 255u - d[3];
    case WL_NV2A_BLEND_DST_COLOR:
        return d[c];
    case WL_NV2A_BLEND_ONE_MINUS_DST_COLOR:
        return 255u - d[c];
    case WL_NV2A_BLEND_SRC_ALPHA_SATURATE:
        return c == 3 ? 255u : (s[3] < 255u - d[3] ? s[3] : 255u - d[3]);
    case WL_NV2A_BLEND_CONSTANT_COLOR:
        return constant;
    case WL_NV2A_BLEND_ONE_MINUS_CONSTANT_COLOR:
        return 255u - constant;
    case WL_NV2A_BLEND_CONSTANT_ALPHA:
        return color >> 24;
    default:
        return 255u - (color >> 24);
    }
}

static void nv2a_blend(uint32_t equation, uint32_t sfactor, uint32_t dfactor, uint32_t color, const uint8_t s[4],
                       uint8_t d[4]) {
    uint8_t out[4];
    unsigned c;

    for (c = 0; c < 4; c++) {
        // (the products in 255ths of 255, rounded once)
        long a = (long)s[c] * (long)nv2a_factor(sfactor, s, d, color, c),
             b = (long)d[c] * (long)nv2a_factor(dfactor, s, d, color, c);
        long v;

        switch (equation) {
        case WL_NV2A_BLEND_EQ_MIN:
            v = (s[c] < d[c] ? s[c] : d[c]) * 255L;
            break;
        case WL_NV2A_BLEND_EQ_MAX:
            v = (s[c] > d[c] ? s[c] : d[c]) * 255L;
            break;
        case WL_NV2A_BLEND_EQ_SUBTRACT:
            v = a - b;
            break;
        case WL_NV2A_BLEND_EQ_REVERSE_SUBTRACT:
            v = b - a;
            break;
        default:
            v = a + b;
            break;
        }
        v = v <= 0 ? 0 : (v + 127) / 255;
        out[c] = (uint8_t)(v > 255 ? 255 : v);
    }
    memcpy(d, out, 4);
}

// ---- GX's ----------------------------------------------------------------------------------------------

typedef struct GxPass {
    WlGxBlendMode mode;
    WlGxBlendFactor source, destination;
} GxPass;

static unsigned gx_factor(WlGxBlendFactor f, const uint8_t s[4], const uint8_t d[4], bool source, unsigned c) {
    switch (f) {
    case WL_GX_BL_ZERO:
        return 0;
    case WL_GX_BL_ONE:
        return 255;
    case WL_GX_BL_OTHERCLR:
        return source ? d[c] : s[c];
    case WL_GX_BL_INVOTHERCLR:
        return 255u - (source ? d[c] : s[c]);
    case WL_GX_BL_SRCALPHA:
        return s[3];
    case WL_GX_BL_INVSRCALPHA:
        return 255u - s[3];
    case WL_GX_BL_DSTALPHA:
        return d[3];
    default:
        return 255u - d[3];
    }
}

// the EFB's format: 8 bits a channel, or RGBA6's 6 (GX_PF_RGBA6_Z24, without dither)
static uint8_t efb_store(unsigned v, bool six) {
    unsigned top = v >> 2;

    return (uint8_t)(six ? (top << 2u | top >> 4u) : v);
}

static void gx_blend(const GxPass *pass, const uint8_t s[4], uint8_t d[4], bool six) {
    uint8_t out[4];
    unsigned c;

    for (c = 0; c < 4; c++) {
        unsigned v;

        if (pass->mode == WL_GX_BM_SUBTRACT) {
            v = d[c] > s[c] ? (unsigned)(d[c] - s[c]) : 0u;
        } else if (pass->mode == WL_GX_BM_BLEND) {
            unsigned fs = gx_factor(pass->source, s, d, true, c), fd = gx_factor(pass->destination, s, d, false, c);

            fs += fs >> 7;
            fd += fd >> 7;
            v = ((s[c] * fs + 128u) >> 8) + ((d[c] * fd + 128u) >> 8);
            v = v > 255u ? 255u : v;
        } else {
            v = s[c];
        }
        out[c] = efb_store(v, six);
    }
    memcpy(d, out, 4);
}

static void max_passes(GxPass passes[2]) {
    unsigned p;

    for (p = 0; p < 2; p++) {
        wl_nv2a_gx_blend_max_pass(p, &passes[p].mode, &passes[p].source, &passes[p].destination);
    }
}

static void fill(uint8_t px[4], unsigned v, unsigned alpha) {
    px[0] = px[1] = px[2] = (uint8_t)v;
    px[3] = (uint8_t)alpha;
}

static unsigned channel_error(const uint8_t a[4], const uint8_t b[4]) {
    unsigned c, worst = 0;

    for (c = 0; c < 4; c++) {
        unsigned e = (unsigned)abs((int)a[c] - (int)b[c]);

        worst = e > worst ? e : worst;
    }
    return worst;
}

// ---- MAX -------------------------------------------------------------------------------------------------

// every source over every destination, the channels different (alpha too), any factors (the reference reads none)
TEST max_two_passes_exact(void) {
    static const uint32_t factors[][2] = {{WL_NV2A_BLEND_ONE, WL_NV2A_BLEND_ONE},
                                          {WL_NV2A_BLEND_SRC_ALPHA, WL_NV2A_BLEND_ONE_MINUS_SRC_ALPHA},
                                          {WL_NV2A_BLEND_ZERO, WL_NV2A_BLEND_DST_COLOR}};
    GxPass passes[2];
    unsigned s, d, f;

    max_passes(passes);
    ASSERT_EQ(WL_GX_BM_SUBTRACT, passes[0].mode);
    ASSERT_EQ(WL_GX_BM_BLEND, passes[1].mode);
    for (f = 0; f < sizeof factors / sizeof factors[0]; f++) {
        for (s = 0; s < 256; s++) {
            for (d = 0; d < 256; d++) {
                uint8_t src[4] = {(uint8_t)s, (uint8_t)(255u - s), (uint8_t)(s ^ 0x5Au), (uint8_t)(s * 7u)};
                uint8_t want[4] = {(uint8_t)d, (uint8_t)(d * 3u), (uint8_t)(255u - d), (uint8_t)(d ^ 0xA5u)};
                uint8_t got[4];

                memcpy(got, want, 4);
                nv2a_blend(WL_NV2A_BLEND_EQ_MAX, factors[f][0], factors[f][1], 0, src, want);
                gx_blend(&passes[0], src, got, false);
                gx_blend(&passes[1], src, got, false);
                ASSERT_MEM_EQ(want, got, 4);
            }
        }
    }
    PASS();
}

// at RGBA6 each pass stores 6 bits: within one step of the reference's max stored once; one pass's
// approximation (s (1 - d) + d) 16 steps off
TEST max_two_passes_rgba6(void) {
    WlGxBlendMode mode;
    GxPass passes[2], one;
    unsigned s, d6, c, worst = 0, worst_one = 0, off = 0;

    max_passes(passes);
    ASSERT_FALSE(wl_nv2a_gx_blend_of(true, WL_NV2A_BLEND_EQ_MAX, WL_NV2A_BLEND_ONE, WL_NV2A_BLEND_ONE, &mode,
                                     &one.source, &one.destination));
    one.mode = mode;
    for (d6 = 0; d6 < 64; d6++) {
        for (s = 0; s < 256; s++) {
            uint8_t src[4], want[4], got[4], approx[4];

            fill(src, s, s);
            fill(want, d6 << 2 | d6 >> 4, d6 << 2 | d6 >> 4);
            memcpy(got, want, 4);
            memcpy(approx, want, 4);
            nv2a_blend(WL_NV2A_BLEND_EQ_MAX, WL_NV2A_BLEND_ONE, WL_NV2A_BLEND_ONE, 0, src, want);
            for (c = 0; c < 4; c++) {
                want[c] = efb_store(want[c], true);
            }
            gx_blend(&passes[0], src, got, true);
            gx_blend(&passes[1], src, got, true);
            gx_blend(&one, src, approx, true);
            off += channel_error(want, got) != 0 ? 1u : 0u;
            worst = channel_error(want, got) > worst ? channel_error(want, got) : worst;
            worst_one = channel_error(want, approx) > worst_one ? channel_error(want, approx) : worst_one;
        }
    }
    // (a step of RGBA6 is 4 or 5 of 255; the pass's truncation of d - s carried into the second's)
    ASSERT(worst <= 5u);
    ASSERT(off < 64u * 256u / 4u);
    ASSERT(worst_one >= 60u);
    PASS();
}

// fragments of one draw that overlap: the NV2A blends them in order, max(max(d, s1), s2). Passed a primitive at a
// time, exact; both of a draw's passes over the whole draw, d - s1 - s2 (clamped) + s1 + s2: brighter
TEST max_pieces_overlapping(void) {
    GxPass passes[2];
    unsigned d, s1, s2, whole_off = 0, whole_worst = 0;

    max_passes(passes);
    for (d = 0; d < 256; d += 5) {
        for (s1 = 0; s1 < 256; s1 += 5) {
            for (s2 = 0; s2 < 256; s2 += 5) {
                uint8_t a[4], b[4], want[4], pieces[4], whole[4];

                fill(a, s1, s1);
                fill(b, s2, s2);
                fill(want, d, d);
                memcpy(pieces, want, 4);
                memcpy(whole, want, 4);
                nv2a_blend(WL_NV2A_BLEND_EQ_MAX, WL_NV2A_BLEND_ONE, WL_NV2A_BLEND_ONE, 0, a, want);
                nv2a_blend(WL_NV2A_BLEND_EQ_MAX, WL_NV2A_BLEND_ONE, WL_NV2A_BLEND_ONE, 0, b, want);
                gx_blend(&passes[0], a, pieces, false);
                gx_blend(&passes[1], a, pieces, false);
                gx_blend(&passes[0], b, pieces, false);
                gx_blend(&passes[1], b, pieces, false);
                ASSERT_MEM_EQ(want, pieces, 4);
                gx_blend(&passes[0], a, whole, false);
                gx_blend(&passes[0], b, whole, false);
                gx_blend(&passes[1], a, whole, false);
                gx_blend(&passes[1], b, whole, false);
                ASSERT(whole[0] >= want[0]);
                whole_off += whole[0] != want[0] ? 1u : 0u;
                whole_worst = whole[0] - want[0] > (int)whole_worst ? (unsigned)(whole[0] - want[0]) : whole_worst;
            }
        }
    }
    ASSERT(whole_off > 0u);
    ASSERT(whole_worst >= 100u);
    PASS();
}

// ---- MIN -------------------------------------------------------------------------------------------------

// s d: min where either is 0 or 1 (within rounding), darker than min elsewhere, at most a quarter off (s = d = 1/2)
TEST min_approximation(void) {
    WlGxBlendMode mode;
    GxPass one;
    unsigned s, d, worst = 0;

    ASSERT_FALSE(wl_nv2a_gx_blend_of(true, WL_NV2A_BLEND_EQ_MIN, WL_NV2A_BLEND_ONE, WL_NV2A_BLEND_ONE, &mode,
                                     &one.source, &one.destination));
    one.mode = mode;
    for (s = 0; s < 256; s++) {
        for (d = 0; d < 256; d++) {
            uint8_t src[4], want[4], got[4];

            fill(src, s, s);
            fill(want, d, d);
            memcpy(got, want, 4);
            nv2a_blend(WL_NV2A_BLEND_EQ_MIN, WL_NV2A_BLEND_ONE, WL_NV2A_BLEND_ONE, 0, src, want);
            gx_blend(&one, src, got, false);
            ASSERT(got[0] <= want[0]);
            if (s == 0 || s == 255 || d == 0 || d == 255) {
                ASSERT(want[0] - got[0] <= 1);
            }
            worst = want[0] - got[0] > (int)worst ? (unsigned)(want[0] - got[0]) : worst;
        }
    }
    ASSERT(worst >= 60u && worst <= 65u);
    PASS();
}

// ---- the one-pass mappings ---------------------------------------------------------------------------------

// every equation and pair of factors the mapping calls exact is the reference's within two rounding steps (GX
// rounds each product and normalises a factor to 256ths, the reference rounds their sum), at constants of 0 and 1
TEST exact_mappings_agree(void) {
    static const uint32_t equations[] = {WL_NV2A_BLEND_EQ_ADD, WL_NV2A_BLEND_EQ_SUBTRACT,
                                         WL_NV2A_BLEND_EQ_REVERSE_SUBTRACT, WL_NV2A_BLEND_EQ_MIN, WL_NV2A_BLEND_EQ_MAX};
    static const uint32_t factors[] = {
        WL_NV2A_BLEND_ZERO,          WL_NV2A_BLEND_ONE,
        WL_NV2A_BLEND_SRC_COLOR,     WL_NV2A_BLEND_ONE_MINUS_SRC_COLOR,
        WL_NV2A_BLEND_SRC_ALPHA,     WL_NV2A_BLEND_ONE_MINUS_SRC_ALPHA,
        WL_NV2A_BLEND_DST_ALPHA,     WL_NV2A_BLEND_ONE_MINUS_DST_ALPHA,
        WL_NV2A_BLEND_DST_COLOR,     WL_NV2A_BLEND_ONE_MINUS_DST_COLOR,
        WL_NV2A_BLEND_SRC_ALPHA_SATURATE, WL_NV2A_BLEND_CONSTANT_COLOR,
        WL_NV2A_BLEND_ONE_MINUS_CONSTANT_COLOR, WL_NV2A_BLEND_CONSTANT_ALPHA,
        WL_NV2A_BLEND_ONE_MINUS_CONSTANT_ALPHA};
    static const uint32_t colors[] = {0x00000000u, 0xFFFFFFFFu};
    const unsigned n = sizeof factors / sizeof factors[0];
    unsigned e, f, g, k, s, d, exact = 0;

    for (e = 0; e < sizeof equations / sizeof equations[0]; e++) {
        for (f = 0; f < n; f++) {
            for (g = 0; g < n; g++) {
                for (k = 0; k < 2; k++) {
                    GxPass pass;

                    if (!wl_nv2a_gx_blend_color_of(true, equations[e], factors[f], factors[g], colors[k], &pass.mode,
                                                   &pass.source, &pass.destination)) {
                        continue;
                    }
                    exact++;
                    for (s = 0; s < 256; s += 3) {
                        for (d = 0; d < 256; d += 5) {
                            uint8_t src[4] = {(uint8_t)s, (uint8_t)(255u - s), (uint8_t)d, (uint8_t)(s ^ 0x3Cu)};
                            uint8_t want[4] = {(uint8_t)d, (uint8_t)s, (uint8_t)(255u - d), (uint8_t)(d ^ 0xC3u)};
                            uint8_t got[4];

                            memcpy(got, want, 4);
                            nv2a_blend(equations[e], factors[f], factors[g], colors[k], src, want);
                            gx_blend(&pass, src, got, false);
                            if (channel_error(want, got) > 2u) {
                                fprintf(stderr, "eq %04x %04x/%04x colour %08x s %u d %u: %u %u %u %u, GX %u %u %u %u\n",
                                        (unsigned)equations[e], (unsigned)factors[f], (unsigned)factors[g],
                                        (unsigned)colors[k], s, d, want[0], want[1], want[2], want[3], got[0], got[1],
                                        got[2], got[3]);
                                FAILm("an exact mapping differs from the reference");
                            }
                        }
                    }
                }
            }
        }
    }
    ASSERT(exact > 100u);
    PASS();
}

SUITE(blend_suite) {
    RUN_TEST(max_two_passes_exact);
    RUN_TEST(max_two_passes_rgba6);
    RUN_TEST(max_pieces_overlapping);
    RUN_TEST(min_approximation);
    RUN_TEST(exact_mappings_agree);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(blend_suite);
    GREATEST_MAIN_END();
}
