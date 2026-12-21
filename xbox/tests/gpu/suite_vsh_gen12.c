// SPDX-License-Identifier: MIT
// xbox/tools/xbox_vsh_pairs.c's gen12 (the batch functions): the synthetic programs of vsh_programs.inc
// compiled ahead of time twice, as xbox_vsh_codegen writes them (test_vsh_gen12_natives) and with --no-gen12
// (test_vsh_gen12_old_natives), each program's batch run by both on the same inputs and every byte of the outputs
// compared: gen12 keeps every value's operations and their order, so the bits are the same. The inputs take the
// paths gen12 changed: constants of +-0 (the 0 * x = 0 tests made before the loop), infinities and NaNs, indices
// out of the 192 (the rows read by a0 copied to the slot), RSQ's rule both ways, RCC's bounds. On the console
// the Gekko's code (tests/console: "WLT SUITE vsh_gen12"); on the host the same code emulated in C
// (vsh_ps_emulate.py, test_xbox_vsh_gen12.c).
//
// And the exact batches (xbox_vsh_pairs.c's pr_exact: a program whose registers run out with its prefix kept, or
// with SLT or SGE, once the C of an instruction at a time) against that C (--no-exact, test_vsh_gen12_c_natives):
// every output the same bits, but that a NaN is any NaN and a denormal may be 0. Where two NaNs meet in a product or a
// sum the C's result is the NaN of the operand its compiler put first (frA's on the Gekko, the first source's on the
// host), which the asm cannot know; that NaN is a NaN either way. A denormal: psq_st stores one as 0 (Broadway's
// manual, 2.4 "save/restore": "the psq_st instruction stores a Denorm value as zero"), where the C's stfs keeps it;
// on the console FPSCR[NI] makes an operation's denormal result 0 in both, so the inputs of this comparison have
// their denormals made +-0 (a denormal input copied to an output, or into the prefix the slot keeps, would be the
// one difference left), and what the host still makes denormal (its arithmetic keeps them) may be +-0 in the asm.
// Those differences are counted apart. On the host the programs that are exact batches are counted by their
// instructions run (the emulation's, WLT_VSH_GEN12_TICKS: the C runs none).
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "tests/platform/check.h"
#include "xbox/gpu/vsh_native.h"

void wlt_suite_vsh_gen12(void);

extern const WlXboxVshNative test_vsh_gen12_natives[], test_vsh_gen12_old_natives[], test_vsh_gen12_c_natives[];
extern const unsigned long test_vsh_gen12_natives_count, test_vsh_gen12_old_natives_count, test_vsh_gen12_c_natives_count;
#ifdef WLT_VSH_GEN12_TICKS
extern unsigned long wlt_g12_ticks_new, wlt_g12_ticks_c;
#endif

enum { G12_VERTICES = 48, G12_ROUNDS = 60 };

static uint32_t g_g12_rng = 0x13579bdu;
// (xorshift: a linear congruence's low bits repeat soon, and the zero lanes and the infinities would fall
// into step)
static uint32_t g12_rnd(void) {
    g_g12_rng ^= g_g12_rng << 13;
    g_g12_rng ^= g_g12_rng >> 17;
    g_g12_rng ^= g_g12_rng << 5;
    return g_g12_rng;
}

static const float g12_edges[] = {0.0f, -0.0f, INFINITY, -INFINITY, NAN, 1.0e30f, -1.0e-30f, 1.4e-45f, 3.0e38f};

// round r's kind of number: -2 to 2 (rounds 0 to 3 of 6), now and then (round 4) an edge, and in round 5 scaled
// past the 192 (indices out of range)
static float g12_value(unsigned round, int constant) {
    uint32_t r = g12_rnd();
    float x = ((float)((r >> 8) & 0xffffu) / 32768.0f - 1.0f) * 2.0f;

    (void)constant;
    if (round % 6 == 4 && r % 11 == 0)
        return g12_edges[(r >> 24) % (sizeof(g12_edges) / sizeof(g12_edges[0]))];
    if (round % 6 == 5)
        return x * ((r & 1) ? 61.0f : 23.0f);
    return x;
}

static float g_g12_constants[WL_XBOX_VSH_CONSTANT_COUNT][4];
static float g_g12_inputs[G12_VERTICES][WL_XBOX_VSH_INPUT_COUNT][4];
static float g_g12_constants_x[WL_XBOX_VSH_CONSTANT_COUNT][4];
static float g_g12_inputs_x[G12_VERTICES][WL_XBOX_VSH_INPUT_COUNT][4];
static WlXboxVshOutput g_g12_new[G12_VERTICES], g_g12_old[G12_VERTICES], g_g12_c[G12_VERTICES];

// a word's float a denormal or +-0
static int g12_tiny(uint32_t u) {
    return (u & 0x7f800000u) == 0;
}

// the denormals of n floats made +-0
static void g12_no_denormals(float *x, size_t n) {
    size_t k;

    for (k = 0; k < n; k++) {
        uint32_t u;

        memcpy(&u, &x[k], 4);
        if (g12_tiny(u))
            u &= 0x80000000u;
        memcpy(&x[k], &u, 4);
    }
}

// the outputs' words the same, or both NaNs (*nans: there were such), or of one sign a denormal the C's and +-0 the
// asm's (psq_st's: *tiny); 0 where a word differs otherwise
static int g12_same_but_nans(const WlXboxVshOutput *a, const WlXboxVshOutput *b, int *nans, int *tiny) {
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    size_t k;

    for (k = 0; k + 4 <= sizeof(*a) * G12_VERTICES; k += 4) {
        uint32_t u, v;

        memcpy(&u, x + k, 4);
        memcpy(&v, y + k, 4);
        if (u == v)
            continue;
        if ((u & 0x7fffffffu) > 0x7f800000u && (v & 0x7fffffffu) > 0x7f800000u) {
            *nans = 1;
            continue;
        }
        if (u == (v & 0x80000000u) && g12_tiny(v)) {
            *tiny = 1;
            continue;
        }
        return 0;
    }
    return 1;
}

void wlt_suite_vsh_gen12(void) {
    static const unsigned lives[] = {WL_XBOX_VSH_LIVE_ALL, 0x1e3u, 0x1e1u, 0x003u, 0x002u, 0x201u, 0x00du};
    unsigned long n, m, programs = 0, batches = 0, differ = 0, first = ~0ul;
    unsigned long exact_programs = 0, exact_batches = 0, exact_differ = 0, exact_nans = 0, exact_tiny = 0;
    unsigned long exact_first = ~0ul;
    unsigned saved_rsq = (unsigned)(wl_xbox_vsh_pairs_k[48] != 0.0f);
    float rsq_word = wl_xbox_vsh_pairs_k[48];
    int same_tables = test_vsh_gen12_natives_count == test_vsh_gen12_old_natives_count;

    (void)saved_rsq;
    for (n = 0; n < test_vsh_gen12_natives_count; n++) {
        const WlXboxVshNative *a = &test_vsh_gen12_natives[n], *b = NULL, *c = NULL;
        unsigned round, l;
        int exact = 1;

        for (m = 0; m < test_vsh_gen12_old_natives_count; m++)
            if (test_vsh_gen12_old_natives[m].hash == a->hash && test_vsh_gen12_old_natives[m].check == a->check)
                b = &test_vsh_gen12_old_natives[m];
        for (m = 0; m < test_vsh_gen12_c_natives_count; m++)
            if (test_vsh_gen12_c_natives[m].hash == a->hash && test_vsh_gen12_c_natives[m].check == a->check)
                c = &test_vsh_gen12_c_natives[m];
        if (b == NULL || c == NULL || a->batch == NULL || b->batch == NULL || c->batch == NULL) {
            same_tables = 0;
            continue;
        }
        programs++;
        for (round = 0; round < G12_ROUNDS; round++) {
            unsigned v, i, k;

            for (i = 0; i < WL_XBOX_VSH_CONSTANT_COUNT; i++)
                for (k = 0; k < 4; k++)
                    g_g12_constants[i][k] = g12_value(round, 1);
            for (v = 0; v < G12_VERTICES; v++)
                for (i = 0; i < WL_XBOX_VSH_INPUT_COUNT; i++)
                    for (k = 0; k < 4; k++)
                        // (now and then the vertex before's inputs but v0, which a batch's prefix reuses)
                        g_g12_inputs[v][i][k] =
                            v > 0 && i > 0 && (round & 1) ? g_g12_inputs[v - 1][i][k] : g12_value(round, 0);
            if (round % 6 == 2 || round % 6 == 3) {
                // (a quarter of the constants' lanes +-0, at every other vertex one register's lane infinite, the
                // registers and lanes in turn: products of 0 and infinity, which the rule makes 0)
                for (i = 0; i < WL_XBOX_VSH_CONSTANT_COUNT; i++)
                    for (k = 0; k < 4; k++)
                        if ((i * 4 + k + round / 6) % 4 == 0)
                            g_g12_constants[i][k] = (i & 1) ? -0.0f : 0.0f;
                for (v = 0; v < G12_VERTICES; v += 2)
                    g_g12_inputs[v][(v / 2 + round / 6) % WL_XBOX_VSH_INPUT_COUNT][(v + round / 6) % 4] =
                        (v & 4) ? -INFINITY : INFINITY;
            }
            // (the exact batches' inputs: the same, their denormals +-0)
            memcpy(g_g12_constants_x, g_g12_constants, sizeof(g_g12_constants));
            memcpy(g_g12_inputs_x, g_g12_inputs, sizeof(g_g12_inputs));
            g12_no_denormals(&g_g12_constants_x[0][0], sizeof(g_g12_constants) / sizeof(float));
            g12_no_denormals(&g_g12_inputs_x[0][0][0], sizeof(g_g12_inputs) / sizeof(float));
            // (RSQ's rule, the word gen12 tests once a batch, both ways: rsqold's 1.0f now and then)
            wl_xbox_vsh_pairs_k[48] = round % 7 == 6 ? 1.0f : rsq_word;
            for (l = 0; l < sizeof(lives) / sizeof(lives[0]); l++) {
                memset(g_g12_new, 0xa5, sizeof(g_g12_new));
                memset(g_g12_old, 0xa5, sizeof(g_g12_old));
                a->batch((const float (*)[4])g_g12_constants,
                         (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])g_g12_inputs, g_g12_new, G12_VERTICES, lives[l]);
                b->batch((const float (*)[4])g_g12_constants,
                         (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])g_g12_inputs, g_g12_old, G12_VERTICES, lives[l]);
                batches++;
                if (memcmp(g_g12_new, g_g12_old, sizeof(g_g12_new)) != 0) {
                    if (differ++ == 0)
                        first = a->hash;
                }
                {
                    int nans = 0, tiny = 0;

                    memset(g_g12_new, 0xa5, sizeof(g_g12_new));
                    memset(g_g12_c, 0xa5, sizeof(g_g12_c));
#ifdef WLT_VSH_GEN12_TICKS
                    wlt_g12_ticks_new = wlt_g12_ticks_c = 0;
#endif
                    a->batch((const float (*)[4])g_g12_constants_x,
                             (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])g_g12_inputs_x, g_g12_new, G12_VERTICES,
                             lives[l]);
                    c->batch((const float (*)[4])g_g12_constants_x,
                             (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])g_g12_inputs_x, g_g12_c, G12_VERTICES, lives[l]);
#ifdef WLT_VSH_GEN12_TICKS
                    // (an exact batch: its asm runs where the C of an instruction at a time runs none)
                    if (!(wlt_g12_ticks_new > 0 && wlt_g12_ticks_c == 0))
                        exact = 0;
#endif
                    exact_batches++;
                    if (!g12_same_but_nans(g_g12_new, g_g12_c, &nans, &tiny)) {
                        if (exact_differ++ == 0)
                            exact_first = a->hash;
                    } else {
                        exact_nans += (unsigned long)nans;
                        exact_tiny += (unsigned long)tiny;
                    }
                }
            }
        }
        exact_programs += (unsigned long)exact;
    }
    wl_xbox_vsh_pairs_k[48] = rsq_word;
    wlt_report("WLT vsh_gen12: %lu programs, %lu batches of %d vertices, %lu differ (the first %08lx)", programs,
               batches, G12_VERTICES, differ, differ ? first : 0ul);
    wlt_report("WLT vsh_gen12 exact: %lu batches against the C of an instruction at a time, %lu differ (the first "
               "%08lx); %lu with NaNs of other bits, %lu with a denormal the asm's 0",
               exact_batches, exact_differ, exact_differ ? exact_first : 0ul, exact_nans, exact_tiny);
#ifdef WLT_VSH_GEN12_TICKS
    wlt_report("WLT vsh_gen12 exact: %lu programs exact batches", exact_programs);
    wlt_check("vsh_gen12_exact_made", exact_programs >= 2, "the programs whose registers run out and SLT's exact");
#else
    (void)exact_programs;
#endif
    wlt_check("vsh_gen12_tables", same_tables && programs > 0, "every program has its batch in all three");
    wlt_check("vsh_gen12_same", differ == 0, "every byte of every output the bits of the code before gen12");
    wlt_check("vsh_gen12_exact", exact_differ == 0,
              "every output of an exact batch the C's bits (a NaN any NaN)");
}
