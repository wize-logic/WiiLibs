// SPDX-License-Identifier: MIT
// The recompiled code's transcendentals, the same bits on every host (detmath.h).
//
// The algorithms and constants are fdlibm 5.3's (s_sin.c, s_cos.c, s_tan.c, k_sin.c, k_cos.c, k_tan.c,
// e_rem_pio2.c, s_atan.c, e_atan2.c, e_log.c), whose notice asks to be kept:
//   Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.
//   Developed at SunPro, a Sun Microsystems, Inc. business.
//   Permission to use, copy, modify, and distribute this software is freely granted, provided that this
//   notice is preserved.
// Arguments beyond 2^19 pi/2 are reduced by fdlibm's medium path too (its long reduction, __kernel_rem_pio2, is
// left out): fewer correct bits there, the same on every host. The file is built with -ffp-contract=off
// (xbox/runtime/CMakeLists.txt): a fused multiply-add rounds once where the x86 rounds twice.
#include "xbox/runtime/detmath.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

static volatile bool g_old;

void wl_xb_detmath_set_old(bool old) {
    g_old = old;
}

bool wl_xb_detmath_old(void) {
    return g_old;
}

// recomp_types.h's switch for RECOMP_FDIV (the header has a weak definition for a program without the runtime;
// this file does not include it, so this one is the program's)
int g_recomp_fdiv_host_nan;

void wl_xb_detmath_set_fdiv_host_nan(bool host) {
    g_recomp_fdiv_host_nan = host ? 1 : 0;
}

bool wl_xb_detmath_fdiv_host_nan(void) {
    return g_recomp_fdiv_host_nan != 0;
}

static int32_t hi_word(double x) {
    uint64_t b;
    memcpy(&b, &x, sizeof b);
    return (int32_t)(uint32_t)(b >> 32);
}

static uint32_t lo_word(double x) {
    uint64_t b;
    memcpy(&b, &x, sizeof b);
    return (uint32_t)b;
}

static double from_words(uint32_t hi, uint32_t lo) {
    uint64_t b = ((uint64_t)hi << 32) | lo;
    double x;
    memcpy(&x, &b, sizeof x);
    return x;
}

static double with_lo(double x, uint32_t lo) {
    return from_words((uint32_t)hi_word(x), lo);
}

// ---- sin, cos, tan ----------------------------------------------------------------------------------

static const double S1 = -1.66666666666666324348e-01, S2 = 8.33333333332248946124e-03,
                    S3 = -1.98412698298579493134e-04, S4 = 2.75573137070700676789e-06,
                    S5 = -2.50507602534068634195e-08, S6 = 1.58969099521155010221e-10;
static const double C1 = 4.16666666666666019037e-02, C2 = -1.38888888888741095749e-03,
                    C3 = 2.48015872894767294178e-05, C4 = -2.75573143513906633035e-07,
                    C5 = 2.08757232129817482790e-09, C6 = -1.13596475577881948265e-11;

// sin(x + y) on [-pi/4, pi/4], y the tail of x (iy 0: y is 0)
static double k_sin(double x, double y, int iy) {
    int32_t ix = hi_word(x) & 0x7fffffff;
    if (ix < 0x3e400000 && (int)x == 0) {
        return x;
    }
    double z = x * x;
    double v = z * x;
    double r = S2 + z * (S3 + z * (S4 + z * (S5 + z * S6)));
    if (iy == 0) {
        return x + v * (S1 + z * r);
    }
    return x - ((z * (0.5 * y - v * r) - y) - v * S1);
}

static double k_cos(double x, double y) {
    int32_t ix = hi_word(x) & 0x7fffffff;
    if (ix < 0x3e400000 && (int)x == 0) {
        return 1.0;
    }
    double z = x * x;
    double r = z * (C1 + z * (C2 + z * (C3 + z * (C4 + z * (C5 + z * C6)))));
    if (ix < 0x3FD33333) {
        return 1.0 - (0.5 * z - (z * r - x * y));
    }
    double qx = ix > 0x3fe90000 ? 0.28125 : from_words((uint32_t)(ix - 0x00200000), 0);
    double hz = 0.5 * z - qx;
    double a = 1.0 - qx;
    return a - (hz - (z * r - x * y));
}

static const double T[] = {
    3.33333333333334091986e-01, 1.33333333333201242699e-01, 5.39682539762260521377e-02, 2.18694882948595424599e-02,
    8.86323982359930005737e-03, 3.59207910759131235356e-03, 1.45620945432529025516e-03, 5.88041240820264096874e-04,
    2.46463134818469906812e-04, 7.81794442939557092300e-05, 7.14072491382608190305e-05, -1.85586374855275456654e-05,
    2.59073051863633712884e-05,
};
static const double PIO4 = 7.85398163397448278999e-01, PIO4LO = 3.06161699786838301793e-17;

// tan(x + y) (iy 1) or -1/tan(x + y) (iy -1) on [-pi/4, pi/4]
static double k_tan(double x, double y, int iy) {
    int32_t hx = hi_word(x);
    int32_t ix = hx & 0x7fffffff;
    double z, r, v, w, s;
    if (ix < 0x3e300000 && (int)x == 0) {
        if (((uint32_t)ix | lo_word(x) | (uint32_t)(iy + 1)) == 0) {
            return 1.0 / fabs(x);
        }
        return iy == 1 ? x : -1.0 / x;
    }
    if (ix >= 0x3FE59428) {
        if (hx < 0) {
            x = -x;
            y = -y;
        }
        z = PIO4 - x;
        w = PIO4LO - y;
        x = z + w;
        y = 0.0;
    }
    z = x * x;
    w = z * z;
    r = T[1] + w * (T[3] + w * (T[5] + w * (T[7] + w * (T[9] + w * T[11]))));
    v = z * (T[2] + w * (T[4] + w * (T[6] + w * (T[8] + w * (T[10] + w * T[12])))));
    s = z * x;
    r = y + z * (s * (r + v) + y);
    r += T[0] * s;
    w = x + r;
    if (ix >= 0x3FE59428) {
        v = (double)iy;
        return (double)(1 - ((hx >> 30) & 2)) * (v - 2.0 * (x - (w * w / (w + v) - r)));
    }
    if (iy == 1) {
        return w;
    }
    // -1/(x + r), carefully
    z = with_lo(w, 0);
    v = r - (z - x);
    double a = -1.0 / w;
    double t = with_lo(a, 0);
    s = 1.0 + t * z;
    return t + a * (s + t * v);
}

static const double INVPIO2 = 6.36619772367581382433e-01, PIO2_1 = 1.57079632673412561417e+00,
                    PIO2_1T = 6.07710050650619224932e-11, PIO2_2 = 6.07710050630396597660e-11,
                    PIO2_2T = 2.02226624879595063154e-21, PIO2_3 = 2.02226624871116645580e-21,
                    PIO2_3T = 8.47842766036889956997e-32;

// x - n pi/2 into y[0] + y[1] (|x| > pi/4, finite), n returned
static int32_t rem_pio2(double x, double *y) {
    int32_t hx = hi_word(x);
    int32_t ix = hx & 0x7fffffff;
    if (ix < 0x4002d97c) { // |x| < 3pi/4: n is 1 or -1
        double z;
        if (hx > 0) {
            z = x - PIO2_1;
            if (ix != 0x3ff921fb) {
                y[0] = z - PIO2_1T;
                y[1] = (z - y[0]) - PIO2_1T;
            } else {
                z -= PIO2_2;
                y[0] = z - PIO2_2T;
                y[1] = (z - y[0]) - PIO2_2T;
            }
            return 1;
        }
        z = x + PIO2_1;
        if (ix != 0x3ff921fb) {
            y[0] = z + PIO2_1T;
            y[1] = (z - y[0]) + PIO2_1T;
        } else {
            z += PIO2_2;
            y[0] = z + PIO2_2T;
            y[1] = (z - y[0]) + PIO2_2T;
        }
        return -1;
    }
    // the medium path (fdlibm's for |x| <= 2^19 pi/2; beyond it here too, with fewer good bits)
    double t = fabs(x);
    double fnf = t * INVPIO2 + 0.5;
    int32_t n = fnf < 2147483647.0 ? (int32_t)fnf : 2147483647;
    double fn = (double)n;
    double r = t - fn * PIO2_1;
    double w = fn * PIO2_1T;
    int32_t j = ix >> 20;
    y[0] = r - w;
    int32_t i = j - ((hi_word(y[0]) >> 20) & 0x7ff);
    if (i > 16) { // a second round, good to 118 bits
        t = r;
        w = fn * PIO2_2;
        r = t - w;
        w = fn * PIO2_2T - ((t - r) - w);
        y[0] = r - w;
        i = j - ((hi_word(y[0]) >> 20) & 0x7ff);
        if (i > 49) { // a third, 151 bits
            t = r;
            w = fn * PIO2_3;
            r = t - w;
            w = fn * PIO2_3T - ((t - r) - w);
            y[0] = r - w;
        }
    }
    y[1] = (r - y[0]) - w;
    if (hx < 0) {
        y[0] = -y[0];
        y[1] = -y[1];
        return -n;
    }
    return n;
}

static double dm_sin(double x) {
    int32_t ix = hi_word(x) & 0x7fffffff;
    if (ix <= 0x3fe921fb) {
        return k_sin(x, 0.0, 0);
    }
    if (ix >= 0x7ff00000) {
        return x - x;
    }
    double y[2];
    switch (rem_pio2(x, y) & 3) {
    case 0: return k_sin(y[0], y[1], 1);
    case 1: return k_cos(y[0], y[1]);
    case 2: return -k_sin(y[0], y[1], 1);
    default: return -k_cos(y[0], y[1]);
    }
}

static double dm_cos(double x) {
    int32_t ix = hi_word(x) & 0x7fffffff;
    if (ix <= 0x3fe921fb) {
        return k_cos(x, 0.0);
    }
    if (ix >= 0x7ff00000) {
        return x - x;
    }
    double y[2];
    switch (rem_pio2(x, y) & 3) {
    case 0: return k_cos(y[0], y[1]);
    case 1: return -k_sin(y[0], y[1], 1);
    case 2: return -k_cos(y[0], y[1]);
    default: return k_sin(y[0], y[1], 1);
    }
}

static double dm_tan(double x) {
    int32_t ix = hi_word(x) & 0x7fffffff;
    if (ix <= 0x3fe921fb) {
        return k_tan(x, 0.0, 1);
    }
    if (ix >= 0x7ff00000) {
        return x - x;
    }
    double y[2];
    int32_t n = rem_pio2(x, y);
    return k_tan(y[0], y[1], 1 - ((n & 1) << 1));
}

// ---- atan, atan2 ------------------------------------------------------------------------------------

static const double ATANHI[] = {4.63647609000806093515e-01, 7.85398163397448278999e-01, 9.82793723247329054082e-01,
                                1.57079632679489655800e+00};
static const double ATANLO[] = {2.26987774529616870924e-17, 3.06161699786838301793e-17, 1.39033110312309984516e-17,
                                6.12323399573676603587e-17};
static const double AT[] = {
    3.33333333333329318027e-01, -1.99999999998764832476e-01, 1.42857142725034663711e-01, -1.11111104054623557880e-01,
    9.09088713343650656196e-02, -7.69187620504482999495e-02, 6.66107313738753120669e-02, -5.83357013379057348645e-02,
    4.97687799461593236017e-02, -3.65315727442169155270e-02, 1.62858201153657823623e-02,
};

static double dm_atan(double x) {
    int32_t hx = hi_word(x);
    int32_t ix = hx & 0x7fffffff;
    int id;
    if (ix >= 0x44100000) { // |x| >= 2^66
        if (ix > 0x7ff00000 || (ix == 0x7ff00000 && lo_word(x) != 0)) {
            return x + x; // NaN
        }
        return hx > 0 ? ATANHI[3] + ATANLO[3] : -ATANHI[3] - ATANLO[3];
    }
    if (ix < 0x3fdc0000) { // |x| < 0.4375
        if (ix < 0x3e200000) { // |x| < 2^-29
            return x;
        }
        id = -1;
    } else {
        x = fabs(x);
        if (ix < 0x3ff30000) {     // |x| < 1.1875
            if (ix < 0x3fe60000) { // 7/16 <= |x| < 11/16
                id = 0;
                x = (2.0 * x - 1.0) / (2.0 + x);
            } else { // 11/16 <= |x| < 19/16
                id = 1;
                x = (x - 1.0) / (x + 1.0);
            }
        } else if (ix < 0x40038000) { // |x| < 2.4375
            id = 2;
            x = (x - 1.5) / (1.0 + 1.5 * x);
        } else { // 2.4375 <= |x| < 2^66
            id = 3;
            x = -1.0 / x;
        }
    }
    double z = x * x;
    double w = z * z;
    double s1 = z * (AT[0] + w * (AT[2] + w * (AT[4] + w * (AT[6] + w * (AT[8] + w * AT[10])))));
    double s2 = w * (AT[1] + w * (AT[3] + w * (AT[5] + w * (AT[7] + w * AT[9]))));
    if (id < 0) {
        return x - x * (s1 + s2);
    }
    z = ATANHI[id] - ((x * (s1 + s2) - ATANLO[id]) - x);
    return hx < 0 ? -z : z;
}

static const double TINY = 1.0e-300, PI = 3.1415926535897931160E+00, PI_O_2 = 1.5707963267948965580E+00,
                    PI_O_4 = 7.8539816339744827900E-01, PI_LO = 1.2246467991473531772E-16;

static double dm_atan2(double y, double x) {
    int32_t hx = hi_word(x), hy = hi_word(y);
    uint32_t lx = lo_word(x), ly = lo_word(y);
    int32_t ix = hx & 0x7fffffff, iy = hy & 0x7fffffff;
    if ((uint32_t)ix > 0x7ff00000u || ((uint32_t)ix == 0x7ff00000u && lx != 0) || (uint32_t)iy > 0x7ff00000u ||
        ((uint32_t)iy == 0x7ff00000u && ly != 0)) {
        return x + y; // NaN
    }
    if (hx == 0x3ff00000 && lx == 0) {
        return dm_atan(y); // x = 1.0
    }
    int m = (int)(((uint32_t)hy >> 31) & 1u) | (int)(((uint32_t)hx >> 30) & 2u); // 2 sign(x) + sign(y)
    if ((iy | (int32_t)ly) == 0) {
        switch (m) {
        case 0:
        case 1: return y;
        case 2: return PI + TINY;
        default: return -PI - TINY;
        }
    }
    if ((ix | (int32_t)lx) == 0) {
        return hy < 0 ? -PI_O_2 - TINY : PI_O_2 + TINY;
    }
    if (ix == 0x7ff00000) {
        if (iy == 0x7ff00000) {
            switch (m) {
            case 0: return PI_O_4 + TINY;
            case 1: return -PI_O_4 - TINY;
            case 2: return 3.0 * PI_O_4 + TINY;
            default: return -3.0 * PI_O_4 - TINY;
            }
        }
        switch (m) {
        case 0: return 0.0;
        case 1: return -0.0;
        case 2: return PI + TINY;
        default: return -PI - TINY;
        }
    }
    if (iy == 0x7ff00000) {
        return hy < 0 ? -PI_O_2 - TINY : PI_O_2 + TINY;
    }
    int32_t k = (iy - ix) >> 20;
    double z;
    if (k > 60) {
        z = PI_O_2 + 0.5 * PI_LO;
    } else if (hx < 0 && k < -60) {
        z = 0.0;
    } else {
        z = dm_atan(fabs(y / x));
    }
    switch (m) {
    case 0: return z;
    case 1: return -z;
    case 2: return PI - (z - PI_LO);
    default: return (z - PI_LO) - PI;
    }
}

// ---- log, log2 --------------------------------------------------------------------------------------

static const double LN2_HI = 6.93147180369123816490e-01, LN2_LO = 1.90821492927058770002e-10,
                    TWO54 = 1.80143985094819840000e+16;
static const double LG1 = 6.666666666666735130e-01, LG2 = 3.999999999940941908e-01, LG3 = 2.857142874366239149e-01,
                    LG4 = 2.222219843214978396e-01, LG5 = 1.818357216161805012e-01, LG6 = 1.531383769920937332e-01,
                    LG7 = 1.479819860511658591e-01;

static double dm_log(double x) {
    int32_t hx = hi_word(x);
    uint32_t lx = lo_word(x);
    int32_t k = 0;
    if (hx < 0x00100000) { // x < 2^-1022
        if (((hx & 0x7fffffff) | (int32_t)lx) == 0) {
            return -TWO54 / 0.0; // log(+-0) = -inf
        }
        if (hx < 0) {
            return (x - x) / 0.0; // log(-#) = NaN
        }
        k -= 54;
        x *= TWO54; // a subnormal scaled up
        hx = hi_word(x);
    }
    if (hx >= 0x7ff00000) {
        return x + x;
    }
    k += (hx >> 20) - 1023;
    hx &= 0x000fffff;
    int32_t i = (hx + 0x95f64) & 0x100000;
    x = from_words((uint32_t)(hx | (i ^ 0x3ff00000)), lo_word(x)); // x or x/2
    k += i >> 20;
    double f = x - 1.0;
    double dk;
    if ((0x000fffff & (2 + hx)) < 3) { // |f| < 2^-20
        if (f == 0.0) {
            if (k == 0) {
                return 0.0;
            }
            dk = (double)k;
            return dk * LN2_HI + dk * LN2_LO;
        }
        double r = f * f * (0.5 - 0.33333333333333333 * f);
        if (k == 0) {
            return f - r;
        }
        dk = (double)k;
        return dk * LN2_HI - ((r - dk * LN2_LO) - f);
    }
    double s = f / (2.0 + f);
    dk = (double)k;
    double z = s * s;
    i = hx - 0x6147a;
    double w = z * z;
    int32_t j = 0x6b851 - hx;
    double t1 = w * (LG2 + w * (LG4 + w * LG6));
    double t2 = z * (LG1 + w * (LG3 + w * (LG5 + w * LG7)));
    i |= j;
    double r = t2 + t1;
    if (i > 0) {
        double hfsq = 0.5 * f * f;
        if (k == 0) {
            return f - (hfsq - s * (hfsq + r));
        }
        return dk * LN2_HI - ((hfsq - (s * (hfsq + r) + dk * LN2_LO)) - f);
    }
    if (k == 0) {
        return f - s * (f - r);
    }
    return dk * LN2_HI - ((s * (f - r) - dk * LN2_LO) - f);
}

// ---- the recompiled code's entry points ---------------------------------------------------------------

double wl_xb_dm_sin(double x) {
    return g_old ? sin(x) : dm_sin(x);
}

double wl_xb_dm_cos(double x) {
    return g_old ? cos(x) : dm_cos(x);
}

double wl_xb_dm_tan(double x) {
    return g_old ? tan(x) : dm_tan(x);
}

double wl_xb_dm_atan2(double y, double x) {
    return g_old ? atan2(y, x) : dm_atan2(y, x);
}

double wl_xb_dm_log2(double x) {
    return g_old ? log2(x) : dm_log(x) / 0.69314718055994530942; // (newlib's log2: log(x) / ln 2)
}
