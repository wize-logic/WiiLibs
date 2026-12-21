// SPDX-License-Identifier: MIT
// Vertex programs compiled ahead of time (xbox/tools/xbox_vsh_codegen.c writes them as C, vsh.c runs
// them): what their functions share with the interpreter. A generated file includes this header
// and defines its table of WlXboxVshNative, which the program hands to wl_xbox_vsh_compile.
#pragma once

#include "wl/gfx/gfx_sqrt.h"
#include "xbox/gpu/vsh.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

/* 1 when a generated function's paired-single code is compiled (the Wii's
Gekko; xbox/tools/xbox_vsh_codegen.c): its results may differ from the
interpreter's in the last bits. Elsewhere, or with WL_XBOX_VSH_NO_PS
defined, the plain C, the interpreter's bits. */
#if defined(__wii__) && !defined(WL_XBOX_VSH_NO_PS)
#define WL_XBOX_VSH_PS 1
#else
#define WL_XBOX_VSH_PS 0
#endif

/* a table entry's fused forms: the Wii's alone */
#if WL_XBOX_VSH_PS
#define WL_XBOX_VSH_FUSED_FORMS(forms, count) forms, count
#else
#define WL_XBOX_VSH_FUSED_FORMS(forms, count) NULL, 0
#endif

/* the floats the Wii's paired-single programs load (%[k]: xbox/tools/xbox_vsh_pairs.c's PRK_...),
vsh.c's: LOG's 0 and the three after it follow the zero rule's switch, the last two the range
rule's (vsh.h) */
enum { WL_XBOX_VSH_PAIRS_K = 50 }; /* (48: RSQ's rule word, 0 by default; vsh.h's wl_xbox_vsh_set_rsq_rule) */
extern float wl_xbox_vsh_pairs_k[WL_XBOX_VSH_PAIRS_K];
/* x * y, or 0 where it is a NaN and a zero factor the step tests made it
(WL_XBOX_VSH_STEP_ZERO_A: x's, _B: y's); IEEE's bits otherwise */
static inline float wl_xbox_vsh_product(float x, float y, unsigned tests) {
    float p = x * y;
    return p != p && (((tests & WL_XBOX_VSH_STEP_ZERO_A) && x == 0.0f) || ((tests & WL_XBOX_VSH_STEP_ZERO_B) && y == 0.0f))
               ? 0.0f
               : p;
}
/* the ILU's exponent, logarithm and lighting (from c into out) */
void wl_xbox_vsh_ilu(int ilu, const float c[4], float out[4]);

static const float wl_xbox_vsh_zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};

/* a relative constant's index, kept in the constants */
static inline int wl_xbox_vsh_clamp(int index) {
    return index < 0                             ? 0
           : index >= WL_XBOX_VSH_CONSTANT_COUNT ? WL_XBOX_VSH_CONSTANT_COUNT - 1
                                                 : index;
}

/* the row a relative read c[index] reads: (0, 0, 0, 0) out of the 192 (wl_xbox_vsh_range_rule,
vsh.h), or with the rule off the nearest row */
static inline const float *wl_xbox_vsh_relative(const float (*c)[4], int index) {
    if ((unsigned)index < (unsigned)WL_XBOX_VSH_CONSTANT_COUNT)
        return c[index];
    return wl_xbox_vsh_range_rule ? wl_xbox_vsh_zero : c[wl_xbox_vsh_clamp(index)];
}

/* RCC: the reciprocal, clamped away from 0 and infinity, its sign x's (the
reciprocal of +infinity, +0, to the positive bound; in compares, without
signbit's trip through memory on PowerPC) */
static inline float wl_xbox_vsh_reciprocal_clamped(float x) {
    float r = 1.0f / x;

    if (r > 0.0f || x > 0.0f)
        return r < 5.42101e-20f ? 5.42101e-20f : r > 1.884467e+19f ? 1.884467e+19f : r;
    return r > -5.42101e-20f ? -5.42101e-20f : r < -1.884467e+19f ? -1.884467e+19f : r;
}

/* ARL's index, (int)floorf(x) without floorf's call: the same for every x a
float's whole part fits in an int, floorf's past that. Below 2^23 the whole
number is found in floats (x moved to where a float's step is 1, rounded there,
moved back, then 1 less if it rounded up), so the only conversion is the last
one to an int (on PowerPC, without a second trip through memory back to a
float); from 2^23 on every float is whole. */
static inline int wl_xbox_vsh_floor_index(float x) {
    float whole;

    if (!(x > -8388608.0f && x < 8388608.0f)) {
        if (!(x > -2147483648.0f && x < 2147483648.0f))
            return (int)floorf(x);
        return (int)x;
    }
    whole = x >= 0.0f ? (x + 8388608.0f) - 8388608.0f : (x - 8388608.0f) + 8388608.0f;
    if (whole > x)
        whole -= 1.0f;
    return (int)whole;
}

/* 1 / sqrt(x) to frsqrte's 5 bits for x > 0 (wl/gfx/gfx_sqrt.h: the
exact value on the host) */
static inline double wl_xbox_vsh_reciprocal_root_estimate(double x) {
    return wl_rsqrt_estimate(x);
}

/* sqrtf correctly rounded, as newlib's is, without its loop of a bit a
step: wl_sqrtf_exact (frsqrte's estimate made exact by Newton's steps in
double, the last bit decided by the midpoint between neighbours) */
static inline float wl_xbox_vsh_sqrtf(float x) {
    return wl_sqrtf_exact(x);
}
