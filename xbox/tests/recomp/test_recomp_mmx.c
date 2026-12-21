// SPDX-License-Identifier: MIT
// The MMX helpers and float-to-integer conversions of xbox/runtime/recomp/recomp_types.h (edit 26 of
// gen_recomp_types.py: the register's two 32-bit halves, branch-free saturation, the conversions' fast
// path) give exactly what upstream's helpers give (recomp_mmx_old.c, built with RECOMP_MMX_OLD): every
// instruction over lanes at the edges of their ranges and random registers, every shift count class, and
// floats and doubles of every exponent under each MXCSR rounding mode. Runs on the host and big-endian.
#define RECOMP_GENERATED_CODE 1
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "greatest.h"
#include "recomp_mmx_ops.h"

// what the header declares and these tests touch
ptrdiff_t g_xbox_mem_offset;
RECOMP_TLS uint16_t g_fp_control_word = 0x027F;
RECOMP_TLS uint32_t g_mxcsr = 0x1F80u;
RECOMP_TLS uint32_t g_esp;

#define RANDOM_ROUNDS 20000

static uint64_t g_rng;
static uint32_t rnd32(void) {
    g_rng = g_rng * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(g_rng >> 32);
}

// a lane at an edge of some range, or random
static uint32_t edge16(void) {
    static const uint16_t k[] = {0x0000, 0x0001, 0x007F, 0x0080, 0x00FF, 0x0100, 0x7FFF, 0x8000,
                                 0x8001, 0xFF00, 0xFF7F, 0xFF80, 0xFFFF, 0x7F00, 0x00FE, 0x4000};
    uint32_t r = rnd32();
    return (r & 3u) == 0 ? (r >> 16) & 0xFFFFu : k[(r >> 8) & 15u];
}

static RecompMmx random_mmx(void) {
    RecompMmx m;
    uint32_t kind = rnd32() & 3u;
    if (kind == 0) {
        m.q = ((uint64_t)rnd32() << 32) | rnd32();
    } else if (kind == 1) {   // edge words
        m.q = (uint64_t)edge16() | ((uint64_t)edge16() << 16) | ((uint64_t)edge16() << 32) | ((uint64_t)edge16() << 48);
    } else if (kind == 2) {   // edge bytes
        m.q = 0;
        for (int i = 0; i < 8; i++) m.q |= (uint64_t)(edge16() & 0xFFu) << (8 * i);
    } else {                  // edge dwords: sign-extended edge words and their neighbours
        int32_t d0 = (int16_t)edge16() * (int32_t)(rnd32() & 3u ? 1 : 65536), d1 = (int16_t)edge16() - 1;
        m.q = (uint32_t)d0 | ((uint64_t)(uint32_t)d1 << 32);
    }
    return m;
}

static const char *const g_binary_names[] = {
#define NAME(name) #name,
    RECOMP_MMX_TEST_BINARY(NAME)
#undef NAME
};
static const char *const g_shift_names[] = {
#define NAME(name) #name,
    RECOMP_MMX_TEST_SHIFT(NAME)
#undef NAME
};

TEST binary_ops_match_upstream(void) {
    g_rng = 1;
    for (int op = 0; op < RECOMP_MMX_TEST_NBINARY; op++) {
        for (int n = 0; n < RANDOM_ROUNDS; n++) {
            RecompMmx a = random_mmx(), b = (n & 7) == 0 ? a : random_mmx();
            RecompMmx want = recomp_mmx_old_binary(op, a, b), got = recomp_mmx_new_binary(op, a, b);
            if (want.q != got.q) {
                fprintf(stderr, "%s %016llx %016llx: %016llx want %016llx\n", g_binary_names[op],
                        (unsigned long long)a.q, (unsigned long long)b.q, (unsigned long long)got.q,
                        (unsigned long long)want.q);
                FAILm(g_binary_names[op]);
            }
        }
    }
    PASS();
}

TEST shifts_match_upstream(void) {
    static const uint64_t counts[] = {0, 1, 7, 8, 15, 16, 17, 31, 32, 33, 63, 64, 65, 255, 0x100000000ull,
                                      0x8000000000000000ull, ~0ull};
    g_rng = 2;
    for (int op = 0; op < RECOMP_MMX_TEST_NSHIFT; op++) {
        for (int n = 0; n < RANDOM_ROUNDS; n++) {
            RecompMmx a = random_mmx();
            uint64_t c = (n & 1) ? counts[n % (int)(sizeof counts / sizeof counts[0])] : (uint64_t)(rnd32() & 63u);
            RecompMmx want = recomp_mmx_old_shift(op, a, c), got = recomp_mmx_new_shift(op, a, c);
            if (want.q != got.q) {
                fprintf(stderr, "%s count %llu: %016llx want %016llx\n", g_shift_names[op], (unsigned long long)c,
                        (unsigned long long)got.q, (unsigned long long)want.q);
                FAILm(g_shift_names[op]);
            }
        }
    }
    PASS();
}

TEST word_moves_match_upstream(void) {
    g_rng = 3;
    for (int n = 0; n < RANDOM_ROUNDS; n++) {
        RecompMmx a = random_mmx();
        uint32_t imm = rnd32(), v = rnd32();
        ASSERT_EQ_FMT((unsigned long long)recomp_mmx_old_pshufw(a, imm & 0xFFu).q,
                      (unsigned long long)recomp_mmx_new_pshufw(a, imm & 0xFFu).q, "%016llx");
        ASSERT_EQ_FMT((unsigned long long)recomp_mmx_old_pinsrw(a, v, imm).q,
                      (unsigned long long)recomp_mmx_new_pinsrw(a, v, imm).q, "%016llx");
        ASSERT_EQ_FMT(recomp_mmx_old_pextrw(a, imm), recomp_mmx_new_pextrw(a, imm), "%08x");
        ASSERT_EQ_FMT(recomp_mmx_old_pmovmskb(a), recomp_mmx_new_pmovmskb(a), "%02x");
        ASSERT_EQ_FMT((unsigned long long)recomp_mmx_old_from32(v).q, (unsigned long long)recomp_mmx_new_from32(v).q, "%016llx");
    }
    // the immediates the lifter emits are constants: one folded form too
    RecompMmx a;
    a.q = 0x4444333322221111ull;
    ASSERT_EQ_FMT(0x1111222233334444ull, (unsigned long long)MMX_PSHUFW(a, 0x1Bu).q, "%016llx");
    PASS();
}

// a float of any exponent, or one at a rounding edge
static float random_float(void) {
    static const float k[] = {0.0f, -0.0f, 0.5f, -0.5f, 1.5f, -1.5f, 2.5f, -2.5f, 0.49999997f, -0.49999997f,
                              0.50000006f, 8388607.5f, 8388608.0f, -8388608.5f, 16777215.0f, 2147483520.0f,
                              -2147483520.0f, 2147483648.0f, -2147483648.0f, 4294967296.0f, 1e-40f, -1e-45f,
                              3.0e38f, INFINITY, -INFINITY, NAN, 1073741824.0f, 1073741760.0f, 32767.5f, -32768.5f};
    uint32_t r = rnd32();
    union {
        uint32_t u;
        float f;
    } b;
    switch (r & 3u) {
    case 0: return k[(r >> 8) % (sizeof k / sizeof k[0])];
    case 1:   // exponents 120..160: the whole fast range and both of its ends
        b.u = (rnd32() & 0x807FFFFFu) | ((120u + (r >> 8) % 41u) << 23);
        return b.f;
    case 2:   // an integer or a half beside one
        return (float)((int32_t)rnd32() >> (r >> 27)) + ((r & 4u) ? 0.5f : 0.0f);
    default: b.u = rnd32(); return b.f;
    }
}

static const uint32_t k_mxcsr[] = {0x1F80u, 0x3F80u, 0x5F80u, 0x7F80u, 0x9FC0u};

TEST float_conversions_match_upstream(void) {
    g_rng = 4;
    for (int n = 0; n < 8 * RANDOM_ROUNDS; n++) {
        uint32_t mx = k_mxcsr[n % 5];
        int truncate = (n / 5) & 1;
        float lo = random_float(), hi = random_float();
        RecompMmx want = recomp_mmx_old_from_ps(lo, hi, mx, truncate);
        RecompMmx got = recomp_mmx_new_from_ps(lo, hi, mx, truncate);
        int32_t one = recomp_mmx_new_cvt_f2i(lo, mx, truncate);
        if (want.q != got.q || recomp_mmx_old_cvt_f2i(lo, mx, truncate) != one) {
            fprintf(stderr, "cvtps2pi %a %a mxcsr %04x truncate %d: %016llx want %016llx\n", lo, hi, mx, truncate,
                    (unsigned long long)got.q, (unsigned long long)want.q);
            FAIL();
        }
        RecompXmm v, w, g;
        v.f[0] = lo; v.f[1] = hi; v.f[2] = random_float(); v.f[3] = random_float();
        w = recomp_mmx_old_cvt_ps2dq(v, mx, truncate);
        g = recomp_mmx_new_cvt_ps2dq(v, mx, truncate);
        ASSERT_MEM_EQ(&w, &g, sizeof w);
        // cvtpi2ps keeps the destination's upper lanes
        RecompMmx m = random_mmx();
        w = recomp_mmx_old_from_pi(v, m);
        g = recomp_mmx_new_from_pi(v, m);
        ASSERT_MEM_EQ(&w, &g, sizeof w);
    }
    PASS();
}

TEST double_conversions_match_upstream(void) {
    static const double k[] = {0.0, -0.0, 0.5, -0.5, 1.5, -1.5, 2.5, -2.5, 0.49999999999999994, 1073741823.5,
                                1073741824.0, -1073741823.5, -1073741824.0, 1073741823.4999999, 2147483647.0,
                                2147483647.5, -2147483648.0, -2147483648.5, -2147483649.0, 4e9, -4e9, 1e-310,
                                INFINITY, -INFINITY, NAN, 65535.5, -65536.5};
    g_rng = 5;
    for (int n = 0; n < 8 * RANDOM_ROUNDS; n++) {
        uint32_t mx = k_mxcsr[n % 5];
        int truncate = (n / 5) & 1;
        uint32_t r = rnd32();
        double v;
        switch (r & 3u) {
        case 0: v = k[(r >> 8) % (sizeof k / sizeof k[0])]; break;
        case 1: v = (double)random_float(); break;
        case 2: v = ldexp((double)(int32_t)rnd32(), (int)((r >> 8) % 48u) - 40); break;
        default: v = (double)(int32_t)rnd32() / 2.0; break;
        }
        int32_t want = recomp_mmx_old_cvt_si32(v, mx, truncate), got = recomp_mmx_new_cvt_si32(v, mx, truncate);
        if (want != got) {
            fprintf(stderr, "cvtsd2si %a mxcsr %04x truncate %d: %d want %d\n", v, mx, truncate, got, want);
            FAIL();
        }
    }
    PASS();
}

SUITE(recomp_mmx) {
    RUN_TEST(binary_ops_match_upstream);
    RUN_TEST(shifts_match_upstream);
    RUN_TEST(word_moves_match_upstream);
    RUN_TEST(float_conversions_match_upstream);
    RUN_TEST(double_conversions_match_upstream);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(recomp_mmx);
    GREATEST_MAIN_END();
}
