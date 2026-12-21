// SPDX-License-Identifier: MIT
// The floating-point unit tested where the GPU path runs (fpselftest.h).
#include "xbox/runtime/fpselftest.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/gfx/gfx_sqrt.h"
#include "wl/platform/platform.h"
#include "xbox/gpu/nv2a_color.h"
#include "xbox/gpu/nv2a_fptrace.h"
#include "xbox/gpu/nv2a_texture.h"
#include "xbox/gpu/vsh.h"

#if defined(__wii__)
#include "wl/platform/wii/sdk_wii.h"
#endif

#define TAG "fpself"

#if defined(__PPC__) || defined(__powerpc__)
#define FPST_PPC 1
#else
#define FPST_PPC 0
#endif
#if defined(__wii__)
#define FPST_PAIRED 1
#else
#define FPST_PAIRED 0
#endif

enum {
#define X(name, text) FPST_OP_##name,
#define FPST_WANT_OPS 1
#include "xbox/runtime/fpselftest_cases.inc"
#undef FPST_WANT_OPS
#undef X
    FPST_OPS
};
static const char *const k_ops[FPST_OPS] = {
#define X(name, text) text,
#define FPST_WANT_OPS 1
#include "xbox/runtime/fpselftest_cases.inc"
#undef FPST_WANT_OPS
#undef X
};
enum {
#define X(name, text) FPST_ALT_##name,
#define FPST_WANT_ALTS 1
#include "xbox/runtime/fpselftest_cases.inc"
#undef FPST_WANT_ALTS
#undef X
    FPST_ALTS
};
static const char *const k_alts[FPST_ALTS] = {
#define X(name, text) text,
#define FPST_WANT_ALTS 1
#include "xbox/runtime/fpselftest_cases.inc"
#undef FPST_WANT_ALTS
#undef X
};
enum { FPST_EST = 1, FPST_LOW32 = 2, FPST_PS = 4, FPST_OBS = 8 };

typedef struct {
    uint8_t op, flags;
    uint64_t a, b, c, expect;
    uint8_t alt_kind[2];
    uint64_t alt[2];
    const char *why;
} Case;

static const Case k_cases[] = {
#include "xbox/runtime/fpselftest_cases.inc"
};
enum { CASES = sizeof k_cases / sizeof k_cases[0] };

static double as_double(uint64_t bits) {
    double d;

    memcpy(&d, &bits, sizeof d);
    return d;
}

static uint64_t double_bits(double d) {
    uint64_t u;

    memcpy(&u, &d, sizeof u);
    return u;
}

static uint32_t float_bits(float f) {
    uint32_t u;

    memcpy(&u, &f, sizeof u);
    return u;
}

static float bits_float(uint32_t u) {
    float f;

    memcpy(&f, &u, sizeof f);
    return f;
}

// ---- the processor's state ------------------------------------------------------------------------------------------

static uint32_t fpscr_read(void) {
#if FPST_PPC
    double d;

    __asm__ volatile("mffs %0" : "=f"(d));
    return (uint32_t)double_bits(d);
#else
    return 0;
#endif
}

static void fpscr_write(uint32_t value) {
#if FPST_PPC
    double d = as_double((uint64_t)value);

    __asm__ volatile("mtfsf 255, %0" : : "f"(d) : "memory");
#else
    (void)value;
#endif
}

#if FPST_PAIRED
static uint32_t gqr1_swap(uint32_t value) {
    uint32_t old;

    __asm__ volatile("mfspr %0, 913\n\tmtspr 913, %1\n\tisync" : "=&r"(old) : "r"(value) : "memory");
    return old;
}
#endif

static void cpu_state(WlXbFpSelfTest *t) {
    t->fpscr = fpscr_read();
#if FPST_PAIRED
    __asm__ volatile("mfspr %0, 920\n\tmfspr %1, 918\n\tmfspr %2, 919\n\tmfmsr %3"
                     : "=r"(t->hid2), "=r"(t->gqr6), "=r"(t->gqr7), "=r"(t->msr));
#endif
}

// ---- a case run -----------------------------------------------------------------------------------------------------

#if FPST_PPC
// (the operands at io[0..2], the result into io[3]: f1 a, f2 b, f3 c, f4 the result)
#define FPST_SCALAR(insn)                                                                                              \
    __asm__ volatile("lfd 1, 0(%0)\n\tlfd 2, 8(%0)\n\tlfd 3, 16(%0)\n\t" insn "\n\tstfd 4, 24(%0)"                     \
                     :                                                                                                 \
                     : "b"(io)                                                                                         \
                     : "fr1", "fr2", "fr3", "fr4", "memory")
#endif
#if FPST_PAIRED
// (pairs: psq_l and psq_st through GQR0, floats)
#define FPST_PAIR(insn)                                                                                                \
    __asm__ volatile("psq_l 1, 0(%0), 0, 0\n\tpsq_l 2, 8(%0), 0, 0\n\tpsq_l 3, 16(%0), 0, 0\n\t" insn                  \
                     "\n\tpsq_st 4, 24(%0), 0, 0"                                                                      \
                     :                                                                                                 \
                     : "b"(io)                                                                                         \
                     : "fr1", "fr2", "fr3", "fr4", "memory")
#endif

#if !FPST_PPC
// The host's model of the scalar instructions (its own IEEE arithmetic, PowerPC's NaN rules), so that a host run
// checks the table against a second computation of it
static uint64_t host_nan(const uint64_t *operands, unsigned n, bool single) {
    for (unsigned i = 0; i < n; i++) {
        uint64_t v = operands[i];

        if ((v & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull) {
            v |= 1ull << 51;
            return single ? v & ~((1ull << 29) - 1u) : v;
        }
    }
    return 0x7FF8000000000000ull;
}

static uint64_t host_single(float r, const uint64_t *operands, unsigned n) {
    return r != r ? host_nan(operands, n, true) : double_bits((double)r);
}

static uint64_t host_run(const Case *k) {
    const float a = (float)as_double(k->a), b = (float)as_double(k->b), c = (float)as_double(k->c);
    const uint64_t ab[2] = {k->a, k->b}, acb[3] = {k->a, k->b, k->c}, ac[2] = {k->a, k->c}, bb[1] = {k->b};
    const double da = as_double(k->a), db = as_double(k->b), dc = as_double(k->c);
    double r;

    switch (k->op) {
    case FPST_OP_FADDS: return host_single(a + b, ab, 2);
    case FPST_OP_FSUBS: return host_single(a - b, ab, 2);
    case FPST_OP_FMULS: return host_single(a * c, ac, 2);
    case FPST_OP_FDIVS: return host_single(a / b, ab, 2);
    case FPST_OP_FMADDS: return host_single(fmaf(a, c, b), acb, 3);
    case FPST_OP_FMSUBS: return host_single(fmaf(a, c, -b), acb, 3);
    case FPST_OP_FNMADDS: {
        float v = fmaf(a, c, b);
        return v != v ? host_single(v, acb, 3) : host_single(-v, acb, 3);
    }
    case FPST_OP_FNMSUBS: {
        float v = fmaf(a, c, -b);
        return v != v ? host_single(v, acb, 3) : host_single(-v, acb, 3);
    }
    case FPST_OP_FMUL: r = da * dc; return r != r ? host_nan(ac, 2, false) : double_bits(r);
    case FPST_OP_FMADD: r = fma(da, dc, db); return r != r ? host_nan(acb, 3, false) : double_bits(r);
    case FPST_OP_FRSP: return host_single((float)db, bb, 1);
    case FPST_OP_FCTIWZ:
    case FPST_OP_FCTIW: {
        double v = k->op == FPST_OP_FCTIWZ ? trunc(db) : nearbyint(db);
        int32_t w = db != db ? INT32_MIN : v >= 2147483647.0 ? INT32_MAX : v <= -2147483648.0 ? INT32_MIN : (int32_t)v;
        return (uint32_t)w;
    }
    case FPST_OP_FSEL: return da >= 0.0 ? k->c : k->b;
    case FPST_OP_STFS: {
        // (the mantissa cut, as stfs stores a double in the single's normal range)
        uint64_t x = k->a;
        uint32_t e = (uint32_t)(x >> 52) & 0x7FFu;
        return (uint32_t)(((x >> 32) & 0x80000000u) | ((uint64_t)(e - 896u) << 23) | ((x >> 29) & 0x7FFFFFu));
    }
    case FPST_OP_FRSQRTE:
        if (db == 0.0) {
            return double_bits(signbit(db) ? -INFINITY : INFINITY);
        }
        r = db < 0.0 ? NAN : 1.0 / sqrt(db);
        return r != r ? 0x7FF8000000000000ull : double_bits(r);
    case FPST_OP_FRES: return host_single(1.0f / b, bb, 1);
    default: return 0;
    }
}
#endif

// the case's result bits; false: not run here (paired singles off the Wii)
static bool case_run(const Case *k, uint64_t *result) {
#if FPST_PPC
    uint64_t io[4] __attribute__((aligned(8))) = {k->a, k->b, k->c, 0};

    switch (k->op) {
    case FPST_OP_FADDS: FPST_SCALAR("fadds 4, 1, 2"); break;
    case FPST_OP_FSUBS: FPST_SCALAR("fsubs 4, 1, 2"); break;
    case FPST_OP_FMULS: FPST_SCALAR("fmuls 4, 1, 3"); break;
    case FPST_OP_FDIVS: FPST_SCALAR("fdivs 4, 1, 2"); break;
    case FPST_OP_FMADDS: FPST_SCALAR("fmadds 4, 1, 3, 2"); break;
    case FPST_OP_FMSUBS: FPST_SCALAR("fmsubs 4, 1, 3, 2"); break;
    case FPST_OP_FNMADDS: FPST_SCALAR("fnmadds 4, 1, 3, 2"); break;
    case FPST_OP_FNMSUBS: FPST_SCALAR("fnmsubs 4, 1, 3, 2"); break;
    case FPST_OP_FMUL: FPST_SCALAR("fmul 4, 1, 3"); break;
    case FPST_OP_FMADD: FPST_SCALAR("fmadd 4, 1, 3, 2"); break;
    case FPST_OP_FRSP: FPST_SCALAR("frsp 4, 2"); break;
    case FPST_OP_FCTIWZ: FPST_SCALAR("fctiwz 4, 2"); break;
    case FPST_OP_FCTIW: FPST_SCALAR("fctiw 4, 2"); break;
    case FPST_OP_FSEL: FPST_SCALAR("fsel 4, 1, 3, 2"); break;
    case FPST_OP_FRSQRTE: FPST_SCALAR("frsqrte 4, 2"); break;
    case FPST_OP_FRES: FPST_SCALAR("fres 4, 2"); break;
    case FPST_OP_STFS: {
        uint32_t stored;

        __asm__ volatile("lfd 1, 0(%1)\n\tstfs 1, 0(%0)" : : "b"(&stored), "b"(io) : "fr1", "memory");
        *result = stored;
        return true;
    }
#if FPST_PAIRED
    case FPST_OP_FADDS_PS1:
        __asm__ volatile("psq_l 1, 0(%0), 0, 0\n\tpsq_l 2, 8(%0), 0, 0\n\tfadds 1, 1, 2\n\tpsq_st 1, 24(%0), 0, 0"
                         :
                         : "b"(io)
                         : "fr1", "fr2", "memory");
        break;
    case FPST_OP_FMADDS_PS1:
        __asm__ volatile("psq_l 1, 0(%0), 0, 0\n\tpsq_l 2, 8(%0), 0, 0\n\tpsq_l 3, 16(%0), 0, 0\n\t"
                         "fmadds 1, 1, 3, 2\n\tpsq_st 1, 24(%0), 0, 0"
                         :
                         : "b"(io)
                         : "fr1", "fr2", "fr3", "memory");
        break;
    case FPST_OP_PS_ADD: FPST_PAIR("ps_add 4, 1, 2"); break;
    case FPST_OP_PS_SUB: FPST_PAIR("ps_sub 4, 1, 2"); break;
    case FPST_OP_PS_MUL: FPST_PAIR("ps_mul 4, 1, 3"); break;
    case FPST_OP_PS_DIV: FPST_PAIR("ps_div 4, 1, 2"); break;
    case FPST_OP_PS_MADD: FPST_PAIR("ps_madd 4, 1, 3, 2"); break;
    case FPST_OP_PS_MSUB: FPST_PAIR("ps_msub 4, 1, 3, 2"); break;
    case FPST_OP_PS_NMADD: FPST_PAIR("ps_nmadd 4, 1, 3, 2"); break;
    case FPST_OP_PS_NMSUB: FPST_PAIR("ps_nmsub 4, 1, 3, 2"); break;
    case FPST_OP_PS_MADDS0: FPST_PAIR("ps_madds0 4, 1, 3, 2"); break;
    case FPST_OP_PS_MADDS1: FPST_PAIR("ps_madds1 4, 1, 3, 2"); break;
    case FPST_OP_PS_MULS0: FPST_PAIR("ps_muls0 4, 1, 3"); break;
    case FPST_OP_PS_MULS1: FPST_PAIR("ps_muls1 4, 1, 3"); break;
    case FPST_OP_PS_SUM0: FPST_PAIR("ps_sum0 4, 1, 3, 2"); break;
    case FPST_OP_PS_SUM1: FPST_PAIR("ps_sum1 4, 1, 3, 2"); break;
    case FPST_OP_PS_SEL: FPST_PAIR("ps_sel 4, 1, 3, 2"); break;
    case FPST_OP_PS_RES: FPST_PAIR("ps_res 4, 2"); break;
    case FPST_OP_PS_RSQRTE: FPST_PAIR("ps_rsqrte 4, 2"); break;
    case FPST_OP_PSQ_ST: {
        // (GQR1 set for the store with interrupts off, put back after: platform.h, GQR1-5 free)
        uint8_t out[8] __attribute__((aligned(8))) = {0};
        const unsigned type = (unsigned)k->c & 7u, size = type == 4u || type == 6u ? 1u : 2u;
        const u32 level = wl_sdk_os_irq_off();
        const uint32_t old = gqr1_swap((uint32_t)k->c);
        int32_t v[2];

        __asm__ volatile("psq_l 1, 0(%1), 0, 0\n\tpsq_st 1, 0(%0), 0, 1" : : "b"(out), "b"(io) : "fr1", "memory");
        (void)gqr1_swap(old);
        wl_sdk_os_irq_restore(level);
        for (unsigned n = 0; n < 2u; n++) {
            const uint8_t *p = out + n * size;
            uint32_t u = size == 1u ? p[0] : (uint32_t)p[0] << 8 | p[1];

            v[n] = type == 6u ? (int32_t)(int8_t)u : type == 7u ? (int32_t)(int16_t)u : (int32_t)u;
        }
        *result = (uint64_t)(uint32_t)v[0] << 32 | (uint32_t)v[1];
        return true;
    }
    case FPST_OP_PSQ_L: {
        uint8_t in[8] __attribute__((aligned(8))) = {0};
        const unsigned type = ((unsigned)k->c >> 16) & 7u, size = type == 4u || type == 6u ? 1u : 2u;
        u32 level;
        uint32_t old;

        for (unsigned i = 0; i < 2u * size; i++) {
            in[i] = (uint8_t)(k->a >> (8u * (2u * size - 1u - i)));
        }
        level = wl_sdk_os_irq_off();
        old = gqr1_swap((uint32_t)k->c);
        __asm__ volatile("psq_l 1, 0(%0), 0, 1\n\tpsq_st 1, 24(%1), 0, 0" : : "b"(in), "b"(io) : "fr1", "memory");
        (void)gqr1_swap(old);
        wl_sdk_os_irq_restore(level);
        break;
    }
#endif
    default:
        return false;
    }
    *result = io[3];
    return true;
#else
    if (k->flags & FPST_PS) {
        return false;
    }
    *result = host_run(k);
    return true;
#endif
}

// within the manual's one part in 4096 of the reference (an estimate's), the special values to the bit
static bool within_estimate(uint64_t got, uint64_t reference, bool pair) {
    unsigned lanes = pair ? 2u : 1u;

    for (unsigned n = 0; n < lanes; n++) {
        double g, r;

        if (pair) {
            g = (double)bits_float((uint32_t)(got >> (32u * (1u - n))));
            r = (double)bits_float((uint32_t)(reference >> (32u * (1u - n))));
        } else {
            g = as_double(got);
            r = as_double(reference);
        }
        if (!(isfinite(r) && r != 0.0)) {
            if (!(g == r || (g != g && r != r))) {
                return false;
            }
            continue;
        }
        if (!(fabs(g - r) <= fabs(r) * (1.0 / 4096.0))) {
            return false;
        }
    }
    return true;
}

// ---- the routines' goldens ------------------------------------------------------------------------------------------

typedef struct {
    uint32_t s;
} Rng;

static uint32_t rng_next(Rng *r) {
    r->s ^= r->s << 13;
    r->s ^= r->s >> 17;
    r->s ^= r->s << 5;
    return r->s;
}

static uint32_t hash_word(uint32_t h, uint32_t w) {
    for (unsigned i = 0; i < 4u; i++) {
        h = (h ^ ((w >> (8u * i)) & 0xFFu)) * 16777619u;
    }
    return h;
}

// a float made from bits alone (no arithmetic: the inputs the same on every machine): sign, an exponent of 2^lo
// .. 2^(lo + span - 1), any mantissa; every 61st a special (0, -0, a denormal, an infinity, a NaN)
static float rng_float(Rng *r, int lo, unsigned span, bool negative) {
    uint32_t u = rng_next(r), bits;
    static const uint32_t specials[] = {0x00000000u, 0x80000000u, 0x00000123u, 0x7F800000u, 0x7FC00000u,
                                        0xFF800000u, 0x00800000u};

    if (u % 61u == 0) {
        return bits_float(specials[(u >> 8) % (sizeof specials / sizeof specials[0])]);
    }
    bits = (uint32_t)(127 + lo + (int)((u >> 23) % span)) << 23 | (u & 0x7FFFFFu);
    if (negative && (rng_next(r) & 1u)) {
        bits |= 0x80000000u;
    }
    return bits_float(bits);
}

static uint32_t golden_sqrt(float *first) {
    Rng r = {0x1234567u};
    uint32_t h = 2166136261u;

    for (unsigned i = 0; i < 2048u; i++) {
        uint32_t bits = rng_next(&r) & 0x7FFFFFFFu;
        float x, y;

        if ((bits >> 23) == 0xFFu) {
            bits &= ~0x00800000u;
        }
        x = bits_float(bits);
        y = wl_sqrtf_exact(x);
        if (i < 4u) {
            first[i] = y;
        }
        h = hash_word(h, float_bits(y));
    }
    return h;
}

enum { COLORS = 512 };
static float g_colors[COLORS][4];

static void colors_make(void) {
    Rng r = {0x2468aceu};

    for (unsigned i = 0; i < COLORS; i++) {
        for (unsigned c = 0; c < 4u; c++) {
            g_colors[i][c] = rng_float(&r, -9, 10, true);
        }
    }
}

static uint32_t golden_colors(float *first) {
    uint32_t h = 2166136261u;

    colors_make();
    for (unsigned i = 0; i < COLORS; i++) {
        uint32_t w = wl_nv2a_color_word(g_colors[i]);

        if (i < 4u) {
            first[i] = bits_float(w);
        }
        h = hash_word(h, w);
    }
    return h;
}

#if FPST_PAIRED
// the paired colour words (psq_st through GQR6, as the draws make them); 0 when GQR6 is not u8
static uint32_t golden_colors_paired(uint32_t gqr6, float *first) {
    static uint32_t words[COLORS][1];
    void *at[COLORS];
    uint32_t h = 2166136261u;

    if (gqr6 != WL_GQR6_U8) {
        return 0;
    }
    colors_make();
    for (unsigned i = 0; i < COLORS; i++) {
        at[i] = words[i];
    }
    wl_nv2a_color_words_paired(g_colors, (uint32_t)sizeof g_colors[0], (void *const *)at, 0, COLORS);
    for (unsigned i = 0; i < COLORS; i++) {
        if (i < 4u) {
            first[i] = bits_float(words[i][0]);
        }
        h = hash_word(h, words[i][0]);
    }
    return h;
}
#endif

static uint32_t golden_sphere(float *first) {
    Rng r = {0x13579bdu};
    uint32_t h = 2166136261u;

    for (unsigned i = 0; i < 1024u; i++) {
        float d[3], st[2];

        for (unsigned c = 0; c < 3u; c++) {
            d[c] = rng_float(&r, -3, 4, true);
            d[c] = isfinite(d[c]) ? d[c] : 0.5f;
        }
        wl_nv2a_sphere_coordinates_inline(d, st);
        if (i < 2u) {
            first[2u * i] = st[0];
            first[2u * i + 1u] = st[1];
        }
        h = hash_word(hash_word(h, float_bits(st[0])), float_bits(st[1]));
    }
    return h;
}

// a transform (xbox/tests/gpu/vsh_programs.inc's first, synthetic): the position by four constant rows, the
// colours, coordinates, a mad
static const uint32_t k_program[9 * 4] = {
    0x00000000, 0x00EC001B, 0x0836186C, 0x00008800, 0x00000000, 0x00EC201B, 0x0836186C, 0x00004800,
    0x00000000, 0x00EC401B, 0x0836186C, 0x00002800, 0x00000000, 0x00EC601B, 0x0836186C, 0x00001800,
    0x00000000, 0x0020061B, 0x0836006C, 0x0000F818, 0x00000000, 0x004C861B, 0x0836186C, 0x0000F820,
    0x00000000, 0x0020121B, 0x0836006C, 0x0000F848, 0x00000000, 0x002CC01B, 0x0C36006C, 0x0F100000,
    0x00000000, 0x008CB240, 0x0836186C, 0x5000C851};

static uint32_t golden_interpreter(float *first) {
    WlXboxVshProgram *program = calloc(1, sizeof *program);
    float (*constants)[4] = calloc(WL_XBOX_VSH_CONSTANT_COUNT, sizeof *constants);
    Rng r = {0x0badf00du};
    uint32_t h = 2166136261u;

    if (program == NULL || constants == NULL) {
        free(program);
        free(constants);
        return 0;
    }
    wl_xbox_vsh_compile(k_program, 9, NULL, 0, program);
    for (unsigned i = 0; i < WL_XBOX_VSH_CONSTANT_COUNT; i++) {
        for (unsigned c = 0; c < 4u; c++) {
            constants[i][c] = rng_float(&r, -4, 6, true);
        }
    }
    for (unsigned v = 0; v < 256u; v++) {
        float inputs[WL_XBOX_VSH_INPUT_COUNT][4];
        WlXboxVshOutput out;
        uint32_t words[sizeof out / 4];

        for (unsigned i = 0; i < WL_XBOX_VSH_INPUT_COUNT; i++) {
            for (unsigned c = 0; c < 4u; c++) {
                inputs[i][c] = rng_float(&r, -6, 10, true);
            }
        }
        memset(&out, 0, sizeof out);
        wl_xbox_vsh_run(program, (const float (*)[4])constants, (const float (*)[4])inputs, 1.0f, &out);
        if (v == 0) {
            memcpy(first, out.position, 4u * sizeof(float));
        }
        memcpy(words, &out, sizeof words);
        for (unsigned i = 0; i < sizeof words / 4u; i++) {
            h = hash_word(h, words[i]);
        }
    }
    free(program);
    free(constants);
    return h;
}

// the hashes the host's build gives (xbox/tests/runtime/test_xboxrt_fpselftest.c checks them there)
#define GOLDEN_SQRT 0x2ee8e4a0u
#define GOLDEN_COLORS 0x1e3072f3u
#define GOLDEN_SPHERE 0x0d2255ddu
#define GOLDEN_INTERPRETER 0xf3f87ae0u

static unsigned routine_check(const char *where, const char *name, uint32_t got, uint32_t expect,
                              const float *first, unsigned firsts, char *summary, size_t size) {
    size_t used = strlen(summary);

    snprintf(summary + used, size - used, "%s%s %08x %s", used != 0 ? ", " : "", name, (unsigned)got,
             got == expect ? "ok" : "DIFF");
    if (got == expect) {
        return 0;
    }
    WL_LOG_W(TAG, "fpself %s routine %s: hash %08x, the host's %08x; its first results %08x %08x %08x %08x", where,
             name, (unsigned)got, (unsigned)expect, (unsigned)float_bits(first[0]),
             (unsigned)float_bits(firsts > 1u ? first[1] : 0.0f), (unsigned)float_bits(firsts > 2u ? first[2] : 0.0f),
             (unsigned)float_bits(firsts > 3u ? first[3] : 0.0f));
    return 1;
}

// ---- the test -------------------------------------------------------------------------------------------------------

unsigned wl_xb_fpselftest_run(const char *where, WlXbFpSelfTest *out) {
    WlXbFpSelfTest t;
    unsigned by_alt[FPST_ALTS] = {0};
    char routines[256] = "", alts[160] = "";
    float first[4];
    uint32_t saved;

    memset(&t, 0, sizeof t);
    cpu_state(&t);
    saved = t.fpscr;
    // (the enables off while the cases make their NaNs and infinities: VE OE UE ZE XE, FPSCR bits 24-28)
    fpscr_write(saved & ~0xF8u);
    for (unsigned i = 0; i < CASES; i++) {
        const Case *k = &k_cases[i];
        const bool low32 = (k->flags & FPST_LOW32) != 0;
        const uint64_t mask = low32 ? 0xFFFFFFFFull : ~0ull;
        const char *verdict = NULL;
        char line[320];
        uint64_t got = 0;

        t.cases++;
        if (!case_run(k, &got)) {
            t.skipped++;
            continue;
        }
        if ((got & mask) == (k->expect & mask) && !(k->flags & FPST_OBS)) {
            t.ok++;
            continue;
        }
        for (unsigned a = 0; a < 2u && verdict == NULL; a++) {
            if (k->alt_kind[a] != FPST_ALT_NONE && (got & mask) == (k->alt[a] & mask)) {
                verdict = k_alts[k->alt_kind[a]];
                if (!(k->flags & FPST_OBS) && k->alt_kind[a] != FPST_ALT_EXACT) {
                    t.other_model++;
                    by_alt[k->alt_kind[a]]++;
                }
            }
        }
        if (verdict == NULL && (k->flags & FPST_OBS)) {
            verdict = (got & mask) == (k->expect & mask) ? "observed:expect" : "observed";
        }
        if (verdict == NULL && (k->flags & FPST_EST)) {
            uint64_t reference = k->alt_kind[0] == FPST_ALT_EXACT ? k->alt[0] : k->expect;

            if (within_estimate(got, reference, (k->flags & FPST_PS) != 0)) {
                verdict = "bound";
                t.bound++;
            }
        }
        if (k->flags & FPST_OBS) {
            t.observed++;
        } else if (verdict != NULL && strcmp(verdict, "exact") == 0) {
            t.bound++;
        }
        if (verdict == NULL) {
            verdict = "DIFF";
            if (t.differ < 8u) {
                t.differ_op[t.differ] = k_ops[k->op];
                t.differ_b[t.differ] = k->b;
            }
            t.differ++;
        }
        snprintf(line, sizeof line, "fpself %s case %u %s a=%016llx b=%016llx c=%016llx -> %016llx: %s (expect %016llx%s%s%s) %s",
                 where, i, k_ops[k->op], (unsigned long long)k->a, (unsigned long long)k->b, (unsigned long long)k->c,
                 (unsigned long long)got, verdict, (unsigned long long)k->expect,
                 k->alt_kind[0] != FPST_ALT_NONE ? ", " : "", k->alt_kind[0] != FPST_ALT_NONE ? k_alts[k->alt_kind[0]] : "",
                 k->alt_kind[1] != FPST_ALT_NONE ? " and another" : "", k->why);
        if (strcmp(verdict, "DIFF") == 0) {
            WL_LOG_W(TAG, "%s", line);
        } else {
            WL_LOG_I(TAG, "%s", line);
        }
    }
    fpscr_write(saved);
    // the routines (the FPSCR as it was: the GPU path's own state)
    t.routines_differ += routine_check(where, "sqrtf", golden_sqrt(first), GOLDEN_SQRT, first, 4, routines,
                                       sizeof routines);
    t.routines_differ += routine_check(where, "colours", golden_colors(first), GOLDEN_COLORS, first, 4, routines,
                                       sizeof routines);
#if FPST_PAIRED
    {
        uint32_t h = golden_colors_paired(t.gqr6, first);

        if (h == 0) {
            size_t used = strlen(routines);

            snprintf(routines + used, sizeof routines - used, ", colours.paired not run (GQR6 %08x, not u8)",
                     (unsigned)t.gqr6);
        } else {
            t.routines++;
            t.routines_differ += routine_check(where, "colours.paired", h, GOLDEN_COLORS, first, 4, routines,
                                               sizeof routines);
        }
    }
#endif
    {
        // (the sphere maps' roots start from frsqrte's estimate, whose bits are the machine's: the host's exact one
        // gives the golden, so a difference here is the estimate's, told and not counted; the cases above check it)
        uint32_t h = golden_sphere(first);
        size_t used = strlen(routines);

        snprintf(routines + used, sizeof routines - used, ", sphere %08x (%s)", (unsigned)h,
                 h == GOLDEN_SPHERE ? "ok" : "frsqrte's estimate, not the host's exact one");
    }
    t.routines_differ += routine_check(where, "interpreter", golden_interpreter(first), GOLDEN_INTERPRETER, first, 4,
                                       routines, sizeof routines);
    t.routines += 3;
    for (unsigned a = 0; a < FPST_ALTS; a++) {
        if (by_alt[a] != 0) {
            size_t used = strlen(alts);

            snprintf(alts + used, sizeof alts - used, "%s%s %u", used != 0 ? ", " : " (", k_alts[a], by_alt[a]);
        }
    }
    if (alts[0] != '\0') {
        size_t used = strlen(alts);

        snprintf(alts + used, sizeof alts - used, ")");
    }
    WL_LOG_I(TAG,
             "fpself %s: %u cases: %u ok, %u another model%s, %u estimates within 1/4096 not the bits expected, %u "
             "observed, %u DIFF, %u skipped (no paired singles); routines: %s (%u DIFF); FPSCR %08x (RN %u, NI %u, "
             "enables %02x), HID2 %08x (PSE %u, LSQE %u), GQR6 %08x, GQR7 %08x, MSR %08x (FP %u, FE0 %u, FE1 %u)",
             where, t.cases, t.ok, t.other_model, alts, t.bound, t.observed, t.differ, t.skipped, routines,
             t.routines_differ, (unsigned)t.fpscr, (unsigned)(t.fpscr & 3u), (unsigned)((t.fpscr >> 2) & 1u),
             (unsigned)((t.fpscr >> 3) & 0x1Fu), (unsigned)t.hid2, (unsigned)((t.hid2 >> 29) & 1u),
             (unsigned)((t.hid2 >> 31) & 1u), (unsigned)t.gqr6, (unsigned)t.gqr7, (unsigned)t.msr,
             (unsigned)((t.msr >> 13) & 1u), (unsigned)((t.msr >> 11) & 1u), (unsigned)((t.msr >> 8) & 1u));
    if (out != NULL) {
        *out = t;
    }
    return t.differ + t.routines_differ;
}

static void on_frame(void *user) {
    (void)user;
    (void)wl_xb_fpselftest_run("gpu", NULL);
}

void wl_xb_fpselftest_switches(const char *title_dir) {
    bool on = false;

    if (title_dir != NULL) {
        char path[WL_FS_PATH_MAX];

        snprintf(path, sizeof path, "%s/fpselftest", title_dir);
        on = wl_platform_fs_exists(path);
    }
#if !defined(__wii__)
    on = on || getenv("WL_XB_FPSELFTEST") != NULL;
#endif
    if (!on) {
        return;
    }
    (void)wl_xb_fpselftest_run("boot", NULL);
    wl_nv2a_fptrace_on_frame(on_frame, NULL, 300);
}
