// SPDX-License-Identifier: MIT
// The recompiled code's transcendentals (detmath.h): the same bits on every host (a digest of 20000 results each,
// the one constant for the host, its Release build and ppc-be, as the Wii's must be), within an ulp or two of the C
// library's, the special values IEEE's, and "libmold" the C library's own.
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "greatest.h"
#include "xbox/runtime/detmath.h"

static uint32_t g_seed;
static uint32_t next_random(void) {
    g_seed = g_seed * 1103515245u + 12345u;
    return g_seed;
}

// an argument made from integers alone (exact on every host): a game's angles, wider values, tiny ones
static double arg(void) {
    uint32_t r = next_random(), kind = next_random() >> 29;
    double f = (double)(int32_t)r; // [-2^31, 2^31)
    switch (kind) {
    case 0:
    case 1:
    case 2: return f * 0x1p-29;  // |x| < 4
    case 3:
    case 4: return f * 0x1p-26;  // |x| < 32
    case 5: return f * 0x1p-14;  // |x| < 131072
    case 6: return f * 0x1p-50;  // tiny
    default: return f * 0x1p-40; // small
    }
}

static uint64_t bits(double d) {
    uint64_t b;
    memcpy(&b, &d, sizeof b);
    return b;
}

static uint64_t fnv(uint64_t h, double d) {
    uint64_t b = bits(d);
    for (int i = 0; i < 8; i++) {
        h = (h ^ ((b >> (8 * i)) & 0xffu)) * 0x100000001b3ull;
    }
    return h;
}

// how many units in the last place apart (both finite, the same sign or zero)
static uint64_t ulps(double a, double b) {
    if (a == b) {
        return 0;
    }
    int64_t x = (int64_t)bits(a), y = (int64_t)bits(b);
    if ((x < 0) != (y < 0)) {
        return UINT64_MAX;
    }
    return x > y ? (uint64_t)(x - y) : (uint64_t)(y - x);
}

enum { N = 20000 };

// The digests of each function's results over the same arguments: these constants hold on the host (x86-64, -O0 and
// -O3) and on ppc-be; a host where they do not is one whose arithmetic (or compiler: a fused multiply-add)
// detmath.c's flags did not tame.
TEST same_bits_everywhere(void) {
    uint64_t h[5] = {0xcbf29ce484222325ull, 0xcbf29ce484222325ull, 0xcbf29ce484222325ull, 0xcbf29ce484222325ull,
                     0xcbf29ce484222325ull};
    wl_xb_detmath_set_old(false);
    g_seed = 1u;
    for (int i = 0; i < N; i++) {
        double x = arg(), y = arg();
        h[0] = fnv(h[0], wl_xb_dm_sin(x));
        h[1] = fnv(h[1], wl_xb_dm_cos(x));
        h[2] = fnv(h[2], wl_xb_dm_tan(x));
        h[3] = fnv(h[3], wl_xb_dm_atan2(x, y));
        h[4] = fnv(h[4], wl_xb_dm_log2(fabs(x) + 0x1p-60));
    }
    static const uint64_t want[5] = {0x186297649e0a05aeull, 0xdf8382d9d7ea5cfeull, 0x4c56d5ca13d769f4ull,
                                     0x425b568400332e4cull, 0x2d74275a8b3044d1ull};
    for (int k = 0; k < 5; k++) {
        ASSERT_EQ_FMT((unsigned long long)want[k], (unsigned long long)h[k], "0x%016llx");
    }
    PASS();
}

TEST close_to_the_c_library(void) {
    uint64_t worst[5] = {0};
    wl_xb_detmath_set_old(false);
    g_seed = 7u;
    for (int i = 0; i < N; i++) {
        double x = arg(), y = arg();
        double lx = fabs(x) + 0x1p-60;
        uint64_t u[5] = {ulps(wl_xb_dm_sin(x), sin(x)), ulps(wl_xb_dm_cos(x), cos(x)), ulps(wl_xb_dm_tan(x), tan(x)),
                         ulps(wl_xb_dm_atan2(x, y), atan2(x, y)), ulps(wl_xb_dm_log2(lx), log2(lx))};
        for (int k = 0; k < 5; k++) {
            if (fabs(x) > 1e5 && k <= 2) {
                continue; // (no long reduction: fewer good bits out there)
            }
            worst[k] = u[k] > worst[k] ? u[k] : worst[k];
        }
    }
    ASSERT(worst[0] <= 1u && worst[1] <= 1u && worst[3] <= 1u);
    ASSERT(worst[2] <= 2u);
    ASSERT(worst[4] <= 2u);
    PASS();
}

TEST special_values(void) {
    wl_xb_detmath_set_old(false);
    ASSERT(isnan(wl_xb_dm_sin(INFINITY)) && isnan(wl_xb_dm_cos(-INFINITY)) && isnan(wl_xb_dm_tan(NAN)));
    ASSERT_EQ(bits(0.0), bits(wl_xb_dm_sin(0.0)));
    ASSERT_EQ(bits(-0.0), bits(wl_xb_dm_sin(-0.0)));
    ASSERT_EQ(1.0, wl_xb_dm_cos(0.0));
    ASSERT_EQ(bits(-0.0), bits(wl_xb_dm_tan(-0.0)));
    ASSERT_EQ(bits(atan2(0.0, -1.0)), bits(wl_xb_dm_atan2(0.0, -1.0)));
    ASSERT_EQ(bits(atan2(-0.0, -1.0)), bits(wl_xb_dm_atan2(-0.0, -1.0)));
    ASSERT_EQ(bits(atan2(1.0, 0.0)), bits(wl_xb_dm_atan2(1.0, 0.0)));
    ASSERT_EQ(bits(atan2(INFINITY, INFINITY)), bits(wl_xb_dm_atan2(INFINITY, INFINITY)));
    ASSERT_EQ(bits(atan2(-INFINITY, -INFINITY)), bits(wl_xb_dm_atan2(-INFINITY, -INFINITY)));
    ASSERT_EQ(bits(atan2(1.0, -INFINITY)), bits(wl_xb_dm_atan2(1.0, -INFINITY)));
    ASSERT(isnan(wl_xb_dm_atan2(NAN, 1.0)) && isnan(wl_xb_dm_atan2(1.0, NAN)));
    ASSERT_EQ(-INFINITY, wl_xb_dm_log2(0.0));
    ASSERT_EQ(INFINITY, wl_xb_dm_log2(INFINITY));
    ASSERT(isnan(wl_xb_dm_log2(-1.0)));
    ASSERT_EQ(0.0, wl_xb_dm_log2(1.0));
    ASSERT_EQ(3.0, wl_xb_dm_log2(8.0));
    ASSERT_EQ(-1074.0, wl_xb_dm_log2(0x1p-1074)); // a subnormal
    PASS();
}

TEST libmold_is_the_c_library(void) {
    volatile double x = 0.4356154974633766, y = -1.0; // (an argument whose bits differ between libraries)
    wl_xb_detmath_set_old(true);
    ASSERT(wl_xb_detmath_old());
    ASSERT_EQ(bits(sin(x)), bits(wl_xb_dm_sin(x)));
    ASSERT_EQ(bits(cos(x)), bits(wl_xb_dm_cos(x)));
    ASSERT_EQ(bits(tan(x)), bits(wl_xb_dm_tan(x)));
    ASSERT_EQ(bits(atan2(x, y)), bits(wl_xb_dm_atan2(x, y)));
    ASSERT_EQ(bits(log2(x)), bits(wl_xb_dm_log2(x)));
    wl_xb_detmath_set_old(false);
    PASS();
}

SUITE(detmath) {
    RUN_TEST(same_bits_everywhere);
    RUN_TEST(close_to_the_c_library);
    RUN_TEST(special_values);
    RUN_TEST(libmold_is_the_c_library);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(detmath);
    GREATEST_MAIN_END();
}
