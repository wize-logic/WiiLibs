// SPDX-License-Identifier: MIT
// Broadway's estimates and single-precision rounding, modelled (fpest.h).
// (no contraction: the error terms below are exact only as written; PowerPC's GCC contracts by default)
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif
#include "xbox/runtime/fpest.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/platform.h"
#include "xbox/runtime/lean.h"

static uint64_t bits_of(double x) {
    uint64_t u;
    memcpy(&u, &x, sizeof u);
    return u;
}

static double double_of(uint64_t u) {
    double x;
    memcpy(&x, &u, sizeof x);
    return x;
}

#define MANTISSA ((1ull << 52) - 1u)
#define EXPONENT (0x7ffull << 52)
#define SIGN (1ull << 63)

// fres: 32 pieces of the mantissa's top 5 bits, each base - slope * (next 10 bits) / 2, in 2^-23ths of the
// result's mantissa (the console's values, as measured)
static const int32_t k_res_base[32] = {
    0x7ff800, 0x783800, 0x70ea00, 0x6a0800, 0x638800, 0x5d6200, 0x579000, 0x520800,
    0x4cc800, 0x47ca00, 0x430800, 0x3e8000, 0x3a2c00, 0x360800, 0x321400, 0x2e4a00,
    0x2aa800, 0x272c00, 0x23d600, 0x209e00, 0x1d8800, 0x1a9000, 0x17ae00, 0x14f800,
    0x124400, 0x0fbe00, 0x0d3800, 0x0ade00, 0x088400, 0x065000, 0x041c00, 0x020c00};
static const int32_t k_res_slope[32] = {
    0x3e1, 0x3a7, 0x371, 0x340, 0x313, 0x2ea, 0x2c4, 0x2a0, 0x27f, 0x261, 0x245, 0x22a, 0x212, 0x1fb, 0x1e5, 0x1d1,
    0x1be, 0x1ac, 0x19b, 0x18b, 0x17c, 0x16e, 0x15b, 0x15b, 0x143, 0x143, 0x12d, 0x12d, 0x11a, 0x11a, 0x108, 0x106};

// frsqrte: 32 pieces, the exponent's low bit and the mantissa's top 4 bits (16 for an odd exponent's
// [1, 2), 16 for [2, 4)), each base - slope * (next 11 bits), in 2^-26ths of the result's mantissa
static const int32_t k_rsqrt_base[32] = {
    0x1a7e800, 0x17cb800, 0x1552800, 0x130c000, 0x10f2000, 0x0eff000, 0x0d2e000, 0x0b7c000,
    0x09e5000, 0x0867000, 0x06ff000, 0x05ab800, 0x046a000, 0x0339800, 0x0218800, 0x0105800,
    0x3ffa000, 0x3c29000, 0x38aa000, 0x3572000, 0x3279000, 0x2fb7000, 0x2d26000, 0x2ac0000,
    0x2881000, 0x2665000, 0x2468000, 0x2287000, 0x20c1000, 0x1f12000, 0x1d79000, 0x1bf4000};
static const int32_t k_rsqrt_slope[32] = {
    0x568, 0x4f3, 0x48d, 0x435, 0x3e7, 0x3a2, 0x365, 0x32e, 0x2fc, 0x2d0, 0x2a8, 0x283, 0x261, 0x243, 0x226, 0x20b,
    0x7a4, 0x700, 0x670, 0x5f2, 0x584, 0x524, 0x4cc, 0x47e, 0x43a, 0x3fa, 0x3c2, 0x38e, 0x35e, 0x332, 0x30a, 0x2e6};

double wl_xb_fpest_fres(double b) {
    uint64_t u = bits_of(b), mantissa = u & MANTISSA, sign = u & SIGN, exponent = u & EXPONENT;
    int i;

    if (mantissa == 0 && exponent == 0)
        return copysign((double)INFINITY, b);
    if (exponent == EXPONENT)
        return mantissa == 0 ? copysign(0.0, b) : b + 0.0;
    if (exponent < (895ull << 52)) // |b| < 2^-128: 1 / b is past a float's range
        return copysign((double)FLT_MAX, b);
    if (exponent >= (1149ull << 52)) // |b| >= 2^126: 1 / b would be a denormal float
        return copysign(0.0, b);
    i = (int)(mantissa >> 37);
    return double_of(sign | ((0x7fdull << 52) - exponent) |
                     (uint64_t)(k_res_base[i / 1024] - (k_res_slope[i / 1024] * (i % 1024) + 1) / 2) << 29);
}

double wl_xb_fpest_frsqrte(double b) {
    uint64_t u = bits_of(b), mantissa = u & MANTISSA, exponent = u & EXPONENT, odd;
    int64_t e;
    int i;

    if (mantissa == 0 && exponent == 0)
        return copysign((double)INFINITY, b);
    if (exponent == EXPONENT) {
        if (mantissa != 0)
            return b + 0.0;
        return (u & SIGN) ? (double)NAN : 0.0;
    }
    if (u & SIGN)
        return (double)NAN;
    e = (int64_t)(exponent >> 52);
    if (e == 0) { // a denormal double: normalized, its exponent below 1
        while (!(mantissa & (1ull << 52))) {
            mantissa <<= 1;
            e--;
        }
        mantissa &= MANTISSA;
        e++;
    }
    odd = (uint64_t)(e & 1) << 52;
    e = (0x7fe - (e - 0x3fe)) >> 1; // 0x3ff - ceil((e - 0x3fe) / 2): an odd exponent's [1, 2) halves down
    i = (int)((odd | mantissa) >> 37);
    return double_of(((uint64_t)e << 52 & EXPONENT) |
                     (uint64_t)(k_rsqrt_base[i / 2048] - k_rsqrt_slope[i / 2048] * (i % 2048)) << 26);
}

float wl_xb_fpest_ps_res(float b) {
    return (float)wl_xb_fpest_fres(b);
}

float wl_xb_fpest_ps_rsqrte(float b) {
    return (float)wl_xb_fpest_frsqrte(b);
}

double wl_xb_fpest_frc(double c) {
    uint64_t u = bits_of(c);

    if ((u & EXPONENT) == EXPONENT)
        return c;
    return double_of((u & 0xfffffffff8000000ull) + (u & 0x8000000ull));
}

// hi + lo (|lo| well under hi's last bit) rounded once to single: (float)hi is right unless hi is the
// midpoint of two floats, where lo's sign decides
static float single_of(double hi, double lo) {
    float f = (float)hi, g;
    double d;

    if (lo == 0.0 || isinf(f) || isnan(f))
        return f;
    d = hi - (double)f;
    if (d == 0.0)
        return f;
    g = nextafterf(f, d > 0.0 ? (float)INFINITY : -(float)INFINITY);
    if ((double)f + ((double)g - (double)f) * 0.5 != hi)
        return f;
    return (lo > 0.0) == ((double)g > (double)f) ? g : f;
}

float wl_xb_fpest_fmuls(double a, double c) {
    double cc = wl_xb_fpest_frc(c), p = a * cc;

    if (!isfinite(p))
        return (float)p;
    return single_of(p, fma(a, cc, -p));
}

// a * frc(c) + b rounded once to single: the product's rounding error (fma) and the sum's (two-sum) kept
// apart from the sum, so only the last rounding is made
static float fused(double a, double c, double b) {
    double cc = wl_xb_fpest_frc(c), p = a * cc, pe, s, bb, se, lo, t;

    if (!isfinite(p) || !isfinite(b))
        return (float)(p + b);
    pe = fma(a, cc, -p);
    s = p + b;
    bb = s - p;
    se = (p - (s - bb)) + (b - bb);
    lo = se + pe;
    t = s + lo;
    lo -= t - s;
    return single_of(t, lo);
}

float wl_xb_fpest_fmadds(double a, double c, double b) {
    return fused(a, c, b);
}

float wl_xb_fpest_fnmsubs(double a, double c, double b) {
    return -fused(a, c, -b);
}

// ---- the check ------------------------------------------------------------------------------------------

#if defined(__powerpc__) || defined(__PPC__)
#define FPEST_PPC 1
#else
#define FPEST_PPC 0
#endif
#if defined(__wii__) || defined(GEKKO)
#define FPEST_PAIRED 1
#else
#define FPEST_PAIRED 0
#endif

static float float_of(uint32_t u) {
    float x;
    memcpy(&x, &u, sizeof x);
    return x;
}

static uint32_t float_bits(float x) {
    uint32_t u;
    memcpy(&u, &x, sizeof u);
    return u;
}

// The processor's (off PowerPC, the models')
static double hw_frsqrte(double x) {
#if FPEST_PPC
    double r;
    __asm__ volatile("frsqrte %0,%1" : "=f"(r) : "f"(x));
    return r;
#else
    return wl_xb_fpest_frsqrte(x);
#endif
}

static double hw_fres(double x) {
#if FPEST_PPC
    double r;
    __asm__ volatile("fres %0,%1" : "=f"(r) : "f"(x));
    return r;
#else
    return wl_xb_fpest_fres(x);
#endif
}

static float hw_fmuls(double a, double c) {
#if FPEST_PPC
    double r;
    __asm__ volatile("fmuls %0,%1,%2" : "=f"(r) : "f"(a), "f"(c));
    return (float)r;
#else
    return wl_xb_fpest_fmuls(a, c);
#endif
}

// The natives' RSQ (xbox_vsh_pairs.c pr_ilu) of x > 0, finite: the same instructions in the same order,
// rsqold's two single steps or the default's single then double step.
static float hw_rsq(float x, int old) {
#if FPEST_PPC
    double a, e, h, t, u, s, k1 = 0.5, k3 = 1.5;
    __asm__ volatile("fabs %[a], %[x]\n\t"
                     "frsqrte %[e], %[a]\n\t"
                     "fmuls %[h], %[a], %[k1]\n\t"
                     "fmuls %[t], %[e], %[e]\n\t"
                     "fnmsubs %[t], %[h], %[t], %[k3]\n\t"
                     "fmuls %[e], %[e], %[t]\n\t"
                     : [a] "=&f"(a), [e] "=&f"(e), [h] "=&f"(h), [t] "=&f"(t)
                     : [x] "f"((double)x), [k1] "f"(k1), [k3] "f"(k3));
    if (old)
        __asm__ volatile("fmuls %[t], %[e], %[e]\n\t"
                         "fnmsubs %[u], %[h], %[t], %[k3]\n\t"
                         "fmuls %[s], %[e], %[u]\n\t"
                         : [s] "=&f"(s), [t] "=&f"(t), [u] "=&f"(u)
                         : [e] "f"(e), [h] "f"(h), [k3] "f"(k3));
    else
        __asm__ volatile("fmul %[t], %[e], %[e]\n\t"
                         "fnmsub %[u], %[h], %[t], %[k3]\n\t"
                         "fmuls %[s], %[u], %[e]\n\t"
                         : [s] "=&f"(s), [t] "=&f"(t), [u] "=&f"(u)
                         : [e] "f"(e), [h] "f"(h), [k3] "f"(k3));
    return (float)s;
#else
    double a = fabs((double)x), e = wl_xb_fpest_frsqrte(a), t2, u2;
    float h = wl_xb_fpest_fmuls(a, 0.5), t, u, e1;

    t = wl_xb_fpest_fmuls(e, e);
    u = wl_xb_fpest_fnmsubs(h, t, 1.5);
    e1 = wl_xb_fpest_fmuls(e, u);
    if (old) {
        t = wl_xb_fpest_fmuls(e1, e1);
        u = wl_xb_fpest_fnmsubs(h, t, 1.5);
        return wl_xb_fpest_fmuls(e1, u);
    }
    t2 = (double)e1 * (double)e1; // (fmul: exact for a single)
    u2 = -fma((double)h, t2, -1.5);
    return wl_xb_fpest_fmuls(u2, e1);
#endif
}

#if FPEST_PAIRED
// ps_rsqrte and ps_res of the pair (x, y)
static void hw_ps_estimates(float x, float y, float rsq[2], float res[2]) {
    float in[2] = {x, y};
    double p, q, r;
    __asm__ volatile("psq_l %[p], 0(%[in]), 0, 0\n\t"
                     "ps_rsqrte %[q], %[p]\n\t"
                     "ps_res %[r], %[p]\n\t"
                     "psq_st %[q], 0(%[o1]), 0, 0\n\t"
                     "psq_st %[r], 0(%[o2]), 0, 0\n\t"
                     : [p] "=&f"(p), [q] "=&f"(q), [r] "=&f"(r)
                     : [in] "b"(in), [o1] "b"(rsq), [o2] "b"(res)
                     : "memory");
}

// ps1 of a register that held (7, 9) after frsp (0) or frsqrte (1) of 4 into it: 0 kept (9), 1 a copy of
// ps0, 2 something else
static int hw_ps1_after(int frsqrte) {
    static const float start[2] = {7.0f, 9.0f};
    float out[2];
    double d, four = 4.0;
    if (frsqrte)
        __asm__ volatile("psq_l %[d], 0(%[s]), 0, 0\n\t"
                         "frsqrte %[d], %[f]\n\t"
                         "psq_st %[d], 0(%[o]), 0, 0\n\t"
                         : [d] "=&f"(d)
                         : [s] "b"(start), [f] "f"(four), [o] "b"(out)
                         : "memory");
    else
        __asm__ volatile("psq_l %[d], 0(%[s]), 0, 0\n\t"
                         "frsp %[d], %[f]\n\t"
                         "psq_st %[d], 0(%[o]), 0, 0\n\t"
                         : [d] "=&f"(d)
                         : [s] "b"(start), [f] "f"(four), [o] "b"(out)
                         : "memory");
    if (out[1] == 9.0f)
        return 0;
    return float_bits(out[1]) == float_bits(out[0]) ? 1 : 2;
}
#endif

static uint32_t read_fpscr(void) {
#if FPEST_PPC
    double f;
    uint64_t u;
    __asm__ volatile("mffs %0" : "=f"(f));
    memcpy(&u, &f, sizeof u);
    return (uint32_t)u;
#else
    return 0;
#endif
}

static void count_ulps(uint32_t *hist, float got, float want) {
    int32_t d = (int32_t)float_bits(got) - (int32_t)float_bits(want);
    uint32_t a = d < 0 ? 0u - (uint32_t)d : (uint32_t)d;

    hist[a < WL_XB_FPEST_ULPS ? a : WL_XB_FPEST_ULPS - 1]++;
}

static void estimate_off(WlXbFpestCheck *out, double x, double got, double model, uint32_t *count) {
    if (bits_of(got) == bits_of(model) || (isnan(got) && isnan(model)))
        return;
    if ((*count)++ == 0 && out->first_got == 0 && out->first_model == 0) {
        out->first_x = x;
        out->first_got = bits_of(got);
        out->first_model = bits_of(model);
    }
}

void wl_xb_fpest_check(WlXbFpestCheck *out) {
    // (the frC rule's probes: c with bits past its 24 fraction bits that decide the single's rounding, or a
    // with them; the last two agree either way, a check of the plain rounding)
    static const double probes[][2] = {
        {1.0, 1.0 + 0x1p-24 + 0x1p-28}, // frc(c) 1 + 2^-24, a tie: 1 (c whole: 1 + 2^-23)
        {1.0 + 0x1p-24 + 0x1p-28, 1.0}, // frA whole: 1 + 2^-23 (frA cut as frC: 1)
        {1.0, 1.0 + 0x1p-23 + 0x1p-25}, // frc(c) half up, 1 + 3 2^-24, a tie: 1 + 2^-22 (c whole: 1 + 2^-23)
        {1.5, 1.0 + 0x1p-23 + 0x1p-24 + 0x1p-27}};
    static const double special[] = {0.0,    -0.0,   1e-40,    -1e-40, 0x1p-1074, 1e-300, 1e300, 3e38,
                                     1e-39, 0x1p-128, 0x1p126, 0x1.8p127, -2.0,   -1e10};
    uint32_t i;

    memset(out, 0, sizeof *out);
    out->fpscr = read_fpscr();
    // estimates across [1, 4) (every frsqrte piece, both exponent parities) and fres's [1, 2), the odd ones
    // a double past a float's bits; then the special values and the infinities
    for (i = 0; i < 32960u; i++) {
        double x = (double)float_of(0x3f800000u + i * 509u), y = (double)float_of(0x3f800000u + i * 254u);

        if (i & 1u) {
            x *= 1.0 + 0x1p-40;
            y *= 1.0 + 0x1p-40;
        }
        estimate_off(out, x, hw_frsqrte(x), wl_xb_fpest_frsqrte(x), &out->frsqrte_off);
        estimate_off(out, y, hw_fres(y), wl_xb_fpest_fres(y), &out->fres_off);
        out->inputs++;
    }
    for (i = 0; i < sizeof special / sizeof special[0] + 2u; i++) {
        double x = i < sizeof special / sizeof special[0] ? special[i] : (i & 1u ? -1.0 : 1.0) * (double)INFINITY;

        estimate_off(out, x, hw_frsqrte(x), wl_xb_fpest_frsqrte(x), &out->frsqrte_off);
        estimate_off(out, x, hw_fres(x), wl_xb_fpest_fres(x), &out->fres_off);
        out->inputs++;
    }
#if FPEST_PAIRED
    for (i = 0; i < 4096u; i++) {
        float x = float_of(0x3f800000u + i * 4093u), y = float_of(0x3f800000u + i * 1021u + 7u), r[2], s[2];

        hw_ps_estimates(x, y, r, s);
        out->ps_rsqrte_off += (uint32_t)(float_bits(r[0]) != float_bits(wl_xb_fpest_ps_rsqrte(x))) +
                              (uint32_t)(float_bits(r[1]) != float_bits(wl_xb_fpest_ps_rsqrte(y)));
        out->ps_res_off += (uint32_t)(float_bits(s[0]) != float_bits(wl_xb_fpest_ps_res(x))) +
                           (uint32_t)(float_bits(s[1]) != float_bits(wl_xb_fpest_ps_res(y)));
    }
    out->ps1_frsp = hw_ps1_after(0);
    out->ps1_frsqrte = hw_ps1_after(1);
#else
    out->ps1_frsp = out->ps1_frsqrte = -1;
#endif
    for (i = 0; i < sizeof probes / sizeof probes[0]; i++) {
        out->frc_off += float_bits(hw_fmuls(probes[i][0], probes[i][1])) !=
                        float_bits(wl_xb_fpest_fmuls(probes[i][0], probes[i][1]));
        out->frc_probes++;
    }
    // RSQ over [1, 4) against the IEEE value (1 / the correctly rounded double root, rounded: off only
    // within 2^-28 of a ulp of a midpoint)
    for (i = 0; i < 16384u; i++) {
        float x = float_of(0x3f800000u + i * 1023u), want = (float)(1.0 / sqrt((double)x));

        count_ulps(out->rsq_old, hw_rsq(x, 1), want);
        count_ulps(out->rsq_new, hw_rsq(x, 0), want);
        out->rsq_inputs++;
    }
    out->rsq_one_old = float_bits(hw_rsq(1.0f, 1));
    out->rsq_one_new = float_bits(hw_rsq(1.0f, 0));
}

void wl_xb_fpest_boot(const char *title_dir) {
    char flag[512];
    WlXbFpestCheck c;

    if (WL_XB_LEAN || !FPEST_PPC)
        return;
    snprintf(flag, sizeof flag, "%s/nofpestcheck", title_dir != NULL ? title_dir : ".");
    if (wl_platform_fs_exists(flag) || getenv("WL_XB_NOFPESTCHECK") != NULL)
        return;
    wl_xb_fpest_check(&c);
    WL_LOG_I("fpest",
             "Broadway's estimates against the models (fpest.h), fpscr %08x: frsqrte %u of %u off, fres %u off, "
             "ps_rsqrte %u lanes off, ps_res %u, frC rule %u of %u probes off; ps1 after frsp %d, after frsqrte %d "
             "(0 kept, 1 ps0's, 2 other, -1 not run)",
             (unsigned)c.fpscr, (unsigned)c.frsqrte_off, (unsigned)c.inputs, (unsigned)c.fres_off,
             (unsigned)c.ps_rsqrte_off, (unsigned)c.ps_res_off, (unsigned)c.frc_off, (unsigned)c.frc_probes,
             c.ps1_frsp, c.ps1_frsqrte);
    if (c.frsqrte_off + c.fres_off != 0)
        WL_LOG_I("fpest", "first estimate off: x %a (%016llx) gave %016llx, the model %016llx", c.first_x,
                 (unsigned long long)bits_of(c.first_x), (unsigned long long)c.first_got,
                 (unsigned long long)c.first_model);
    WL_LOG_I("fpest",
             "the natives' RSQ on %u of [1, 4) against the IEEE value, ulps 0/1/2/3+: two single steps (rsqold) "
             "%u/%u/%u/%u, single then double (the default) %u/%u/%u/%u; RSQ(1) %08x and %08x",
             (unsigned)c.rsq_inputs, (unsigned)c.rsq_old[0], (unsigned)c.rsq_old[1], (unsigned)c.rsq_old[2],
             (unsigned)c.rsq_old[3], (unsigned)c.rsq_new[0], (unsigned)c.rsq_new[1], (unsigned)c.rsq_new[2],
             (unsigned)c.rsq_new[3], (unsigned)c.rsq_one_old, (unsigned)c.rsq_one_new);
}
