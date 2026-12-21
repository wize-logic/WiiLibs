// SPDX-License-Identifier: MIT
// The FPSCR the GPU path computes under (xbox/runtime/fpstate.h): the guard puts the known one in place
// and the caller's back, counts what the span raised, and leaves the caller's alone when off; and what a
// mode that leaked into the GPU path would do to its vertex programs (the interpreter over the
// synthetic programs of xbox/tests/gpu/vsh_programs.inc): each rounding direction against the nearest,
// in screen pixels and in last bits, and the same programs under the guard with a caller's mode in
// force, the same to the bit as the reference. On ppc-be (qemu-ppc) the FPSCR itself; on the host its
// <fenv.h> image (the rounding direction and the exception flags).
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "greatest.h"
#include "wl/platform/fpcatch.h"
#include "xbox/gpu/vsh.h"
#include "xbox/runtime/fpstate.h"

#if (defined(__PPC__) || defined(__powerpc__)) && !defined(__powerpc64__)
#define REAL_FPSCR 1
#else
#define REAL_FPSCR 0
#endif

static const uint32_t microcode[] = {
#include "vsh_programs.inc"
};

static const uint32_t *program_words(int n, unsigned long *count) {
    size_t position = 0;
    for (;;) {
        unsigned long instructions = microcode[position] >> 16;
        if (n-- == 0) {
            *count = instructions;
            return &microcode[position + 1];
        }
        position += 1 + instructions * 4;
    }
}

// a value the compiler cannot fold (the operations below run at run time, under the FPSCR in force)
static volatile float g_zero = 0.0f, g_inf = INFINITY, g_three = 3.0f;

static uint32_t g_seed = 0x1234567u;
static float frand(float lo, float hi) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return lo + (hi - lo) * (float)(g_seed >> 8) * (1.0f / 16777216.0f);
}

#define VERTS 400
#define PROGRAMS 5
static const int k_programs[PROGRAMS] = {1, 2, 3, 4, 6}; // screen, skinned, lighting, the ILU's, exp/log
static float g_constants[WL_XBOX_VSH_CONSTANT_COUNT][4];
static float g_inputs[VERTS][WL_XBOX_VSH_INPUT_COUNT][4];
static WlXboxVshOutput g_ref[PROGRAMS][VERTS], g_out[PROGRAMS][VERTS];
static WlXboxVshProgram g_prog[PROGRAMS];

static void setup(void) {
    g_seed = 0x1234567u;
    for (unsigned i = 0; i < WL_XBOX_VSH_CONSTANT_COUNT; i++) {
        for (unsigned k = 0; k < 4; k++) {
            g_constants[i][k] = frand(-2.0f, 2.0f);
        }
    }
    // c[-38] and c[-37]: the viewport's scale and offset (640x480), as a title sets them
    float *scale = g_constants[-38 + WL_XBOX_VSH_CONSTANT_BIAS], *offset = g_constants[-37 + WL_XBOX_VSH_CONSTANT_BIAS];
    scale[0] = 320.0f, scale[1] = -240.0f, scale[2] = 16777215.0f, scale[3] = 1.0f;
    offset[0] = 320.0f, offset[1] = 240.0f, offset[2] = 0.0f, offset[3] = 0.0f;
    for (unsigned v = 0; v < VERTS; v++) {
        for (unsigned i = 0; i < WL_XBOX_VSH_INPUT_COUNT; i++) {
            for (unsigned k = 0; k < 4; k++) {
                g_inputs[v][i][k] = frand(-50.0f, 50.0f);
            }
        }
        g_inputs[v][0][3] = 1.0f;                // a position's w
        g_inputs[v][1][0] = (float)(v % 4) * 4.0f; // skinned: a node's index (c[n] rows), its weight
        g_inputs[v][1][1] = frand(0.0f, 1.0f);
    }
    for (unsigned p = 0; p < PROGRAMS; p++) {
        unsigned long count;
        const uint32_t *words = program_words(k_programs[p], &count);
        wl_xbox_vsh_compile(words, count, NULL, 0, &g_prog[p]);
    }
}

static void run_all(WlXboxVshOutput out[PROGRAMS][VERTS]) {
    for (unsigned p = 0; p < PROGRAMS; p++) {
        for (unsigned v = 0; v < VERTS; v++) {
            memset(&out[p][v], 0, sizeof out[p][v]);
            wl_xbox_vsh_run(&g_prog[p], (const float (*)[4])g_constants, (const float (*)[4])g_inputs[v], 3.0f,
                            &out[p][v]);
        }
    }
}

static uint32_t bits(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

// last bits between two floats of the same sign (0 when equal; a large number across signs or a NaN)
static uint32_t ulps(float a, float b) {
    uint32_t x = bits(a), y = bits(b);
    if (x == y) {
        return 0;
    }
    if (isnan(a) || isnan(b) || ((x ^ y) & 0x80000000u) != 0u) {
        return 0xFFFFFFFFu;
    }
    return x > y ? x - y : y - x;
}

// the outputs compared whole (every float of the output), as the drawing reads them
static bool outputs_same(const WlXboxVshOutput *a, const WlXboxVshOutput *b) {
    const float *fa = (const float *)a, *fb = (const float *)b;
    for (size_t i = 0; i < sizeof *a / sizeof(float); i++) {
        if (i == offsetof(WlXboxVshOutput, clip_captured) / sizeof(float)) {
            continue;
        }
        if (bits(fa[i]) != bits(fb[i])) {
            return false;
        }
    }
    return a->clip_captured == b->clip_captured;
}

TEST guard_puts_the_known_fpscr_in_and_the_callers_back(void) {
    wl_xb_fpstate_write(0);
    wl_xb_fpstate_set_guard(true);
    wl_xb_fpstate_reset();
    ASSERT_EQ(0u, wl_xb_fpstate_known());
    const uint32_t caller = 3u | WL_FPSCR_XX; // round toward minus infinity, an inexact left set
    wl_xb_fpstate_write(caller);
    ASSERT_EQ(caller, wl_xb_fpstate_read() & (0xFFu | WL_FPSCR_XX));
    WlXbFpEntry e;
    wl_xb_fpstate_enter(&e);
    ASSERT_EQ(0u, wl_xb_fpstate_read() & 0xFFu);        // the known control
    ASSERT_EQ(0u, wl_xb_fpstate_read() & WL_FPSCR_XX);  // the caller's exception bits not seen inside
    volatile float q = 1.0f / g_three;                   // inexact
    volatile float n = g_zero * g_inf;                   // invalid (0 * inf)
    (void)q;
    (void)n;
    wl_xb_fpstate_leave(&e);
    uint32_t after = wl_xb_fpstate_read();
    ASSERT_EQ(caller & 0xFFu, after & 0xFFu);   // the caller's rounding back
    ASSERT_EQ(0u, after & WL_FPSCR_VX);          // the span's invalid operation not left to the caller
    ASSERT(after & WL_FPSCR_XX);                 // the caller's inexact back
    WlXbFpStats s;
    wl_xb_fpstate_stats(&s);
    ASSERT_EQ(1u, s.entries);
    ASSERT_EQ(1u, s.odd);
    ASSERT_EQ(3u, s.control_or);
    ASSERT_EQ(caller, s.first_odd & (0xFFu | WL_FPSCR_XX));
    ASSERT_EQ(1u, s.invalid);
    ASSERT_EQ(1u, s.inexact);
    ASSERT_EQ(0u, s.overflow);
    ASSERT_EQ(1u, s.threads);
#if REAL_FPSCR
    ASSERT_EQ(WL_FPCATCH_K_IMZ, s.invalid_kinds);
#endif
    char line[640];
    size_t len = wl_xb_fpstate_text(&s, line, sizeof line);
    ASSERT(len > 0 && strstr(line, "entered 1 times") != NULL && strstr(line, "invalid 1") != NULL &&
           strstr(line, "guard on") != NULL);
    wl_xb_fpstate_write(0);
    PASS();
}

TEST guard_off_leaves_the_callers_fpscr(void) {
    wl_xb_fpstate_write(0);
    wl_xb_fpstate_set_guard(false);
    wl_xb_fpstate_reset();
    wl_xb_fpstate_write(1u); // toward zero
    WlXbFpEntry e;
    wl_xb_fpstate_enter(&e);
    ASSERT_EQ(1u, wl_xb_fpstate_read() & 0xFFu);
    volatile float r = 1.0f / g_zero; // x/0
    (void)r;
    wl_xb_fpstate_leave(&e);
    uint32_t after = wl_xb_fpstate_read();
    ASSERT_EQ(1u, after & 0xFFu);
    ASSERT(after & WL_FPSCR_ZX); // what the span raised stays with the caller, as before
    WlXbFpStats s;
    wl_xb_fpstate_stats(&s);
    ASSERT_EQ(1u, s.zero_divide);
    ASSERT_EQ(0u, s.invalid);
    ASSERT(!s.guard);
    wl_xb_fpstate_set_guard(true);
    wl_xb_fpstate_write(0);
    PASS();
}

#if REAL_FPSCR
// A caller's enabled invalid operation (FPSCR[VE]) does not reach the GPU path: qemu-ppc's user mode runs
// the precise mode, so an invalid operation under VE would stop the test with SIGFPE (on the console, in
// the ignore mode, it would leave the target register unchanged)
TEST guard_keeps_a_callers_enables_out(void) {
    wl_xb_fpstate_write(0);
    wl_xb_fpstate_set_guard(true);
    wl_xb_fpstate_reset();
    wl_xb_fpstate_write(WL_FPSCR_VE | WL_FPSCR_ZE);
    WlXbFpEntry e;
    wl_xb_fpstate_enter(&e);
    volatile float n = g_zero * g_inf, r = 1.0f / g_zero;
    ASSERT(isnan(n));
    ASSERT(isinf(r));
    wl_xb_fpstate_leave(&e);
    ASSERT_EQ(WL_FPSCR_VE | WL_FPSCR_ZE, wl_xb_fpstate_read() & 0xFFu);
    wl_xb_fpstate_write(0);
    WlXbFpStats s;
    wl_xb_fpstate_stats(&s);
    ASSERT_EQ(1u, s.invalid);
    ASSERT_EQ(1u, s.zero_divide);
    PASS();
}
#endif

// What a leaked rounding direction does to the vertex programs: the screen position's largest move (in
// pixels, vertices within 1000 px of the screen's centre) and the outputs' largest difference in last bits, each direction
// against the nearest; then the same directions in the caller under the guard: the reference to the bit.
TEST leaked_rounding_moves_the_last_bit_and_the_guard_removes_it(void) {
    static const char *const k_names[4] = {"nearest", "toward zero", "toward +inf", "toward -inf"};
    setup();
    wl_xb_fpstate_write(0);
    run_all(g_ref);
    for (uint32_t rn = 1; rn < 4; rn++) {
        wl_xb_fpstate_write(rn);
        run_all(g_out);
        wl_xb_fpstate_write(0);
        float worst_px = 0.0f;
        uint32_t worst_ulps = 0, differ = 0, far = 0, onscreen = 0;
        for (unsigned p = 0; p < PROGRAMS; p++) {
            for (unsigned v = 0; v < VERTS; v++) {
                const WlXboxVshOutput *a = &g_ref[p][v], *b = &g_out[p][v];
                differ += outputs_same(a, b) ? 0u : 1u;
                if (k_programs[p] <= 2 && fabsf(a->position[0] - 320.0f) < 1000.0f &&
                    fabsf(a->position[1] - 240.0f) < 1000.0f) {
                    onscreen++;
                    for (unsigned k = 0; k < 2; k++) {
                        float d = fabsf(a->position[k] - b->position[k]);
                        worst_px = d > worst_px ? d : worst_px;
                    }
                }
                const float *fa = a->position, *fb = b->position;
                for (unsigned k = 0; k < 4; k++) {
                    uint32_t u = ulps(fa[k], fb[k]);
                    if (u != 0xFFFFFFFFu && u > worst_ulps) {
                        worst_ulps = u;
                    }
                    far += u > 64u && fabsf(fa[k]) > 1e-3f ? 1u : 0u;
                }
            }
        }
        printf("fpstate: rounding %s: %u of %u vertices differ; on screen (%u) a vertex moves at most %.6f px; "
               "position at most %u last bits, %u positions past 64\n",
               k_names[rn], (unsigned)differ, (unsigned)(PROGRAMS * VERTS), (unsigned)onscreen, (double)worst_px, (unsigned)worst_ulps,
               (unsigned)far);
        ASSERT(differ > 0u);          // the direction reaches the interpreter's arithmetic
        ASSERT(onscreen >= 50u);
        ASSERT(worst_px < 0.01f);     // and cannot throw a vertex: a last bit
        // under the guard, the caller's direction does not reach the GPU path
        wl_xb_fpstate_set_guard(true);
        wl_xb_fpstate_write(rn);
        WlXbFpEntry e;
        wl_xb_fpstate_enter(&e);
        run_all(g_out);
        wl_xb_fpstate_leave(&e);
        ASSERT_EQ(rn, wl_xb_fpstate_read() & 3u);
        wl_xb_fpstate_write(0);
        for (unsigned p = 0; p < PROGRAMS; p++) {
            for (unsigned v = 0; v < VERTS; v++) {
                if (!outputs_same(&g_ref[p][v], &g_out[p][v])) {
                    FAILm("the guard let the caller's rounding into the GPU path");
                }
            }
        }
    }
    PASS();
}

SUITE(fpstate) {
    RUN_TEST(guard_puts_the_known_fpscr_in_and_the_callers_back);
    RUN_TEST(guard_off_leaves_the_callers_fpscr);
#if REAL_FPSCR
    RUN_TEST(guard_keeps_a_callers_enables_out);
#endif
    RUN_TEST(leaked_rounding_moves_the_last_bit_and_the_guard_removes_it);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(fpstate);
    GREATEST_MAIN_END();
}
