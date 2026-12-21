// SPDX-License-Identifier: MIT
// Broadway's estimates (fpest.h): the models within the manual's 1/4096 and their special values, the
// single-precision rounding with a double operand, and what each refinement the console runs makes of
// the console's estimates (not qemu's, which are exact): the natives' RSQ both ways (rsqold's two
// single steps, two ulps; the default's single then double step, the IEEE value), the sphere map's
// root, libogc's ps_guVecNormalize and ps_guMtxInvXpose, gfx_sqrt.h's root (exact) and nv2a_texture.c's
// double root. Then the check the Wii logs at boot, here on the models (host) or qemu's (ppc-be).
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "greatest.h"
#include "wl/gfx/gfx_sqrt.h"
#include "xbox/runtime/fpest.h"

static uint64_t dbits(double x) {
    uint64_t u;
    memcpy(&u, &x, sizeof u);
    return u;
}

static uint32_t fbits(float x) {
    uint32_t u;
    memcpy(&u, &x, sizeof u);
    return u;
}

static float fof(uint32_t u) {
    float x;
    memcpy(&x, &u, sizeof x);
    return x;
}

// the IEEE 1 / sqrt(x) and 1 / x in single precision (long double where it is wider; the double's
// rounding then moves it only within 2^-29 ulp of a midpoint, which no input below meets)
static float ieee_rsqrt(float x) {
    return (float)(1.0L / sqrtl((long double)x));
}

static float ieee_rcp(float x) {
    return (float)(1.0L / (long double)x);
}

static long ulps(float got, float want) {
    return labs((long)(int32_t)fbits(got) - (long)(int32_t)fbits(want));
}

TEST model_precision(void) {
    double worst = 0.0, r;
    for (uint32_t m = 0; m < (1u << 23); m += 7u) {
        double x = (double)fof(0x3f800000u | m);
        r = fabs(wl_xb_fpest_fres(x) * x - 1.0);
        worst = r > worst ? r : worst;
    }
    ASSERT(worst < 1.0 / 4096.0);
    ASSERT(worst > 1.0 / 5300.0); // (2^-12.36: the measured tables' worst)
    worst = 0.0;
    for (uint32_t m = 0; m < (1u << 24); m += 13u) {
        double x = (double)fof(0x3f800000u + m);
        r = fabs(wl_xb_fpest_frsqrte(x) * sqrt(x) - 1.0);
        worst = r > worst ? r : worst;
    }
    ASSERT(worst < 1.0 / 4096.0);
    ASSERT(worst > 1.0 / 5500.0); // (2^-12.40)
    PASS();
}

TEST model_values(void) {
    // (1: frsqrte's piece 16, fres's 0)
    ASSERT_EQ(0x3feffe8000000000ull, dbits(wl_xb_fpest_frsqrte(1.0))); // 0.99981689
    ASSERT_EQ(0x3fefff0000000000ull, dbits(wl_xb_fpest_fres(1.0)));    // 0.99987793
    // (an exponent's parity picks the half of frsqrte's table: 4's estimate is 1's halved)
    ASSERT_EQ(dbits(wl_xb_fpest_frsqrte(1.0)) - (1ull << 52), dbits(wl_xb_fpest_frsqrte(4.0)));
    ASSERT_EQ(dbits(wl_xb_fpest_frsqrte(2.0)) + (1ull << 52), dbits(wl_xb_fpest_frsqrte(0.5)));
    ASSERT(isinf(wl_xb_fpest_frsqrte(0.0)) && wl_xb_fpest_frsqrte(0.0) > 0.0);
    ASSERT(isinf(wl_xb_fpest_frsqrte(-0.0)) && wl_xb_fpest_frsqrte(-0.0) < 0.0);
    ASSERT_EQ(0ull, dbits(wl_xb_fpest_frsqrte((double)INFINITY)));
    ASSERT(isnan(wl_xb_fpest_frsqrte(-1.0)) && isnan(wl_xb_fpest_frsqrte(-(double)INFINITY)));
    ASSERT(isnan(wl_xb_fpest_frsqrte((double)NAN)));
    // (a double's denormal normalized: 2^-1074's root is 2^537)
    ASSERT(fabs(wl_xb_fpest_frsqrte(0x1p-1074) * 0x1p-537 - 1.0) < 1.0 / 4096.0);
    ASSERT(isinf(wl_xb_fpest_fres(0.0)) && wl_xb_fpest_fres(-0.0) < 0.0);
    ASSERT_EQ(dbits(-0.0), dbits(wl_xb_fpest_fres(-(double)INFINITY)));
    ASSERT_EQ(3.4028234663852886e38, wl_xb_fpest_fres(1e-40));   // past a float: FLT_MAX
    ASSERT_EQ(-3.4028234663852886e38, wl_xb_fpest_fres(-1e-39));
    ASSERT_EQ(0.0, wl_xb_fpest_fres(0x1p126));                   // a denormal float's reciprocal: 0
    ASSERT(wl_xb_fpest_fres(0x1.fffffep125) > 0.0);
    // (fres is a float, ps_res the same; ps_rsqrte frsqrte's rounded)
    ASSERT_EQ((double)(float)wl_xb_fpest_fres(3.0), wl_xb_fpest_fres(3.0));
    ASSERT_EQ((float)wl_xb_fpest_fres(3.0), wl_xb_fpest_ps_res(3.0f));
    ASSERT_EQ((float)wl_xb_fpest_frsqrte(3.0), wl_xb_fpest_ps_rsqrte(3.0f));
    PASS();
}

TEST single_rounding(void) {
    uint32_t seed = 0x13579bdu;
    // (frC's 24 fraction bits, half up)
    ASSERT_EQ(1.0 + 0x1p-24, wl_xb_fpest_frc(1.0 + 0x1p-24 + 0x1p-28));
    ASSERT_EQ(1.0 + 0x1p-23 + 0x1p-24, wl_xb_fpest_frc(1.0 + 0x1p-23 + 0x1p-25));
    ASSERT_EQ(1.0f, wl_xb_fpest_fmuls(1.0, 1.0 + 0x1p-24 + 0x1p-28));          // a tie, even
    ASSERT_EQ(1.0f + 0x1p-23f, wl_xb_fpest_fmuls(1.0 + 0x1p-24 + 0x1p-28, 1.0)); // frA whole
    // floats: the float arithmetic's results
    for (int i = 0; i < 100000; i++) {
        float a, b, c;
        seed = seed * 1664525u + 1013904223u;
        a = fof((seed >> 9) | 0x3f000000u) * (seed & 1u ? -1.0f : 1.0f);
        seed = seed * 1664525u + 1013904223u;
        b = fof((seed >> 9) | 0x3f800000u);
        seed = seed * 1664525u + 1013904223u;
        c = fof((seed >> 9) | (seed & 2u ? 0x3f800000u : 0x40000000u));
        ASSERT_EQ(fbits(a * b), fbits(wl_xb_fpest_fmuls(a, b)));
        ASSERT_EQ(fbits(fmaf(a, b, c)), fbits(wl_xb_fpest_fmadds(a, b, c)));
        ASSERT_EQ(fbits(-fmaf(a, b, -c)), fbits(wl_xb_fpest_fnmsubs(a, b, c)));
    }
    PASS();
}

// ---- the refinements, with Broadway's estimates --------------------------------------------------------

typedef double (*Estimate)(double);
static double exact_rsqrt(double x) {
    return 1.0 / sqrt(x);
}

// xbox_vsh_pairs.c's RSQ: t = e e, t = 3/2 - h t, e = e t (single) once; then again single (rsqold), or
// in double with the last product fmuls (frA the double, frC the single)
static float natives_rsq(float x, Estimate estimate, int old) {
    double a = fabs((double)x), e = estimate(a), t2, u2;
    float h = wl_xb_fpest_fmuls(a, 0.5), t = wl_xb_fpest_fmuls(e, e), u, e1;

    u = wl_xb_fpest_fnmsubs(h, t, 1.5);
    e1 = wl_xb_fpest_fmuls(e, u);
    if (old) {
        t = wl_xb_fpest_fmuls(e1, e1);
        u = wl_xb_fpest_fnmsubs(h, t, 1.5);
        return wl_xb_fpest_fmuls(e1, u);
    }
    t2 = (double)e1 * (double)e1;
    u2 = 1.5 - (double)h * t2; // (fnmsub: h * t2 exact, one rounding)
    return wl_xb_fpest_fmuls(u2, e1);
}

// nv2a_texture.h's wl_nv2a_sphere_root: y = (float)estimate, twice y *= 3/2 - x/2 y y (fused)
static float sphere_root(float x) {
    float y = (float)wl_xb_fpest_frsqrte(x), half = x * 0.5f;
    y = y * fmaf(-half, y * y, 1.5f);
    y = y * fmaf(-half, y * y, 1.5f);
    return y;
}

// libogc's ps_guVecNormalize: e = frsqrte; (3 - x e e) e / 2, one step
static float ogc_rsqrt(float x) {
    double e = wl_xb_fpest_frsqrte(x);
    float ee = wl_xb_fpest_fmuls(e, e), half_e = wl_xb_fpest_fmuls(e, 0.5);
    return wl_xb_fpest_fmuls(wl_xb_fpest_fnmsubs(ee, x, 3.0), half_e);
}

// libogc's ps_guMtxInvXpose and ps_guMtxInverse: y = fres d, 2 y - d y y (ps_nmsub), one step
static float ogc_rcp(float d) {
    float y = (float)wl_xb_fpest_fres(d), yy = y * y, y2 = y + y;
    return wl_xb_fpest_fnmsubs(d, yy, y2);
}

// nv2a_texture.c's reciprocal_root: three steps in double
static double texture_root(double x) {
    double y = wl_xb_fpest_frsqrte(x);
    y = y * (1.5 - 0.5 * x * y * y);
    y = y * (1.5 - 0.5 * x * y * y);
    y = y * (1.5 - 0.5 * x * y * y);
    return y;
}

TEST natives_rsq_two_ways(void) {
    long worst_old = 0, worst_new = 0, off_new = 0, n = 0;

    for (uint32_t u = 0x3f800000u; u < 0x40800000u; u += 61u) {
        float x = fof(u), want = ieee_rsqrt(x);
        long d_old = ulps(natives_rsq(x, wl_xb_fpest_frsqrte, 1), want);
        long d_new = ulps(natives_rsq(x, wl_xb_fpest_frsqrte, 0), want);
        worst_old = d_old > worst_old ? d_old : worst_old;
        worst_new = d_new > worst_new ? d_new : worst_new;
        off_new += d_new != 0;
        n++;
    }
    ASSERT_EQ(2, worst_old);            // the two single steps: two ulps
    ASSERT(worst_new <= 1);             // the double step: the IEEE value but near a midpoint
    ASSERT(off_new * 100000 < n);       // (2 of 2^24 in [1, 4))
    // the XDK's rsq: 1 for 1; the single steps a ulp below it, as every power of 4
    ASSERT_EQ(0x3f7fffffu, fbits(natives_rsq(1.0f, wl_xb_fpest_frsqrte, 1)));
    ASSERT_EQ(1.0f, natives_rsq(1.0f, wl_xb_fpest_frsqrte, 0));
    ASSERT_EQ(0.5f, natives_rsq(4.0f, wl_xb_fpest_frsqrte, 0));
    ASSERT_EQ(2.0f, natives_rsq(0.25f, wl_xb_fpest_frsqrte, 0));
    ASSERT_EQ(0.0625f, natives_rsq(-256.0f, wl_xb_fpest_frsqrte, 0));
    // (qemu's exact estimate gives 1 either way: what a ppc-be proof saw)
    ASSERT_EQ(1.0f, natives_rsq(1.0f, exact_rsqrt, 1));
    // every exponent: the double step's misses only where |x| / 2 is a denormal (below 2^-125)
    off_new = 0;
    for (uint32_t u = 0x01000000u; u < 0x7f800000u; u += 4099u)
        off_new += ulps(natives_rsq(fof(u), wl_xb_fpest_frsqrte, 0), ieee_rsqrt(fof(u))) != 0;
    ASSERT(off_new <= 2);
    PASS();
}

TEST other_refinements(void) {
    long worst_sphere = 0, worst_ogc = 0, worst_rcp = 0, sqrt_off = 0;
    double worst_texture = 0.0;

    for (uint32_t u = 0x3f800000u; u < 0x40800000u; u += 61u) {
        float x = fof(u), want = ieee_rsqrt(x);
        long d = ulps(sphere_root(x), want);
        double r;

        worst_sphere = d > worst_sphere ? d : worst_sphere;
        d = ulps(ogc_rsqrt(x), want);
        worst_ogc = d > worst_ogc ? d : worst_ogc;
        if (u < 0x40000000u) {
            d = ulps(ogc_rcp(x), ieee_rcp(x));
            worst_rcp = d > worst_rcp ? d : worst_rcp;
        }
        sqrt_off += fbits(wl_sqrtf_close(x, wl_xb_fpest_frsqrte(x))) != fbits((float)sqrtl((long double)x));
        r = fabs(texture_root(x) * sqrt((double)x) - 1.0);
        worst_texture = r > worst_texture ? r : worst_texture;
    }
    ASSERT(worst_sphere <= 2);   // the sphere map's coordinates: 2 ulps
    ASSERT(worst_ogc <= 3);      // ps_guVecNormalize: 3 ulps (none on qemu)
    ASSERT(worst_rcp <= 1);      // ps_guMtxInvXpose's 1 / det: 1 ulp
    ASSERT_EQ(0, sqrt_off);      // wl_sqrtf_exact: the IEEE root from Broadway's estimate
    ASSERT(worst_texture < 0x1p-50);
    PASS();
}

TEST check(void) {
    WlXbFpestCheck c;
    wl_xb_fpest_check(&c);
    ASSERT(c.inputs > 30000u && c.rsq_inputs == 16384u && c.frc_probes == 4u);
#if !defined(__powerpc__) && !defined(__PPC__)
    // (the host: the models against themselves, and RSQ as the Wii's would be)
    ASSERT_EQ(0u, c.frsqrte_off + c.fres_off + c.frc_off);
    ASSERT_EQ(0x3f7fffffu, c.rsq_one_old);
    ASSERT_EQ(0x3f800000u, c.rsq_one_new);
    ASSERT(c.rsq_old[0] < 15000u && c.rsq_old[3] == 0u);
    ASSERT(c.rsq_new[0] >= 16383u && c.rsq_new[2] == 0u);
#else
    // (qemu: exact estimates, so off the models nearly everywhere; RSQ(1) 1 both ways)
    ASSERT(c.frsqrte_off > 0u);
    ASSERT_EQ(0x3f800000u, c.rsq_one_new);
#endif
    ASSERT(c.ps1_frsp >= -1 && c.ps1_frsqrte >= -1);
    PASS();
}

SUITE(fpest) {
    RUN_TEST(model_precision);
    RUN_TEST(model_values);
    RUN_TEST(single_rounding);
    RUN_TEST(natives_rsq_two_ways);
    RUN_TEST(other_refinements);
    RUN_TEST(check);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(fpest);
    GREATEST_MAIN_END();
}
