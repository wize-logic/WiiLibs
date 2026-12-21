// SPDX-License-Identifier: MIT
// xbox/gpu/vsh: the synthetic programs of vsh_programs.inc compiled ahead of time with their
// paired-single code (xbox/tools/xbox_vsh_codegen.c, WL_XBOX_VSH_PS) against the interpreter, within a
// tolerance: the fused multiply-adds and the dot products' order of adding change the last bits.
// On the console the code is the Gekko's (tests/console); on the host the same code emulated in C
// (vsh_ps_emulate.py, test_xbox_vsh_ps.c). The values are sixteenths up to 4, whose products and
// sums are exact either way, so only what follows a reciprocal, a root, an exponent or a logarithm
// may differ, by an error that rounding explains (the tolerance), and a wrong lane, operand or row
// shows as a large one.
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "tests/platform/check.h"
#include "xbox/gpu/vsh_native.h"

void wlt_suite_vsh_ps(void);

extern const WlXboxVshNative test_vsh_ps_natives[];
extern const unsigned long test_vsh_ps_natives_count;

static const uint32_t ps_microcode[] = {
#include "vsh_programs.inc"
};

enum { PS_TRIALS = 300, PS_VERTICES = 3 };

static uint32_t g_ps_rng = 0x2468aceu;
static uint32_t ps_rnd(void) {
    g_ps_rng = g_ps_rng * 1664525u + 1013904223u;
    return g_ps_rng >> 8;
}

// -4 to 4 in sixteenths, now and then 0
static float ps_value(void) {
    uint32_t r = ps_rnd();
    if (r % 16 == 0) {
        return 0.0f;
    }
    return (float)((int)(ps_rnd() % 129) - 64) / 16.0f;
}

// the exponent's and logarithm's edges: 0, subnormals, the least normal, the powers of two's
// range (2^-149 to 2^127), whole numbers past 2^23, a mantissa about the square root of 2,
// infinities and a NaN
static const float ps_edges[] = {
    0.0f,        -0.0f,         1.4e-45f,     -1.0e-40f,   1.17549435e-38f, 3.0e38f,       -3.0e38f,
    INFINITY,    -INFINITY,     NAN,          127.99f,     128.0f,          200.0f,        -149.5f,
    -150.0f,     -160.0f,       -126.5f,      -127.0f,     8388609.0f,      -8388607.5f,   1.0e10f,
    -1.0e10f,    0.75f,         1.41421354f,  1.41421366f, -5.5f,           2.5e-39f,      -0.001f,
};

static float g_ps_constants[WL_XBOX_VSH_CONSTANT_COUNT][4];
static float g_ps_inputs[PS_VERTICES][WL_XBOX_VSH_INPUT_COUNT][4];
static WlXboxVshProgram g_ps_native, g_ps_interpreted;
static WlXboxVshWork g_ps_work;

// the floats of an output, position to point size (clip_captured compared alone)
static void ps_floats(const WlXboxVshOutput *o, float *out, unsigned *count) {
    unsigned n = 0;
    memcpy(out + n, o->position, sizeof o->position), n += 4;
    memcpy(out + n, o->clip, sizeof o->clip), n += 4;
    memcpy(out + n, o->d0, sizeof o->d0), n += 4;
    memcpy(out + n, o->d1, sizeof o->d1), n += 4;
    memcpy(out + n, o->b0, sizeof o->b0), n += 4;
    memcpy(out + n, o->b1, sizeof o->b1), n += 4;
    memcpy(out + n, o->t, sizeof o->t), n += 16;
    out[n++] = o->fog;
    out[n++] = o->point_size;
    *count = n;
}

// the outputs live leaves out, cleared (what a draw does not read is not compared)
static void ps_dead(WlXboxVshOutput *o, unsigned live) {
    if (!(live & WL_XBOX_VSH_LIVE_POSITION)) {
        memset(o->position, 0, sizeof o->position);
        memset(o->clip, 0, sizeof o->clip);
        o->clip_captured = 0;
    }
    if (!(live & WL_XBOX_VSH_LIVE_D0)) {
        memset(o->d0, 0, sizeof o->d0);
    }
    if (!(live & WL_XBOX_VSH_LIVE_D1)) {
        memset(o->d1, 0, sizeof o->d1);
    }
    if (!(live & WL_XBOX_VSH_LIVE_BACK)) {
        memset(o->b0, 0, sizeof o->b0);
        memset(o->b1, 0, sizeof o->b1);
    }
    for (int n = 0; n < 4; n++) {
        if (!(live & (WL_XBOX_VSH_LIVE_T0 << n))) {
            memset(o->t[n], 0, sizeof o->t[n]);
        }
    }
    if (!(live & WL_XBOX_VSH_LIVE_FOG)) {
        o->fog = 0.0f;
    }
    if (!(live & WL_XBOX_VSH_LIVE_POINT_SIZE)) {
        o->point_size = 0.0f;
    }
}

void wlt_suite_vsh_ps(void) {
    unsigned long floats = 0, differ_rule[2] = {0, 0}, beyond = 0, programs = 0;
    size_t position = 0, words = sizeof ps_microcode / sizeof ps_microcode[0];
    double worst = 0.0;
    bool natives = true, clips = true;

    while (position < words) {
        unsigned long count = ps_microcode[position] >> 16;
        const uint32_t *code = &ps_microcode[position + 1];

        position += 1 + count * 4;
        programs++;
        wl_xbox_vsh_compile(code, count, test_vsh_ps_natives, test_vsh_ps_natives_count, &g_ps_native);
        wl_xbox_vsh_compile(code, count, NULL, 0, &g_ps_interpreted);
        if (!g_ps_native.native || !g_ps_native.native_batch) {
            natives = false;
            continue;
        }
        for (int trial = 0; trial < PS_TRIALS; trial++) {
            WlXboxVshOutput want[PS_VERTICES], got[PS_VERTICES];

            for (int i = 0; i < WL_XBOX_VSH_CONSTANT_COUNT; i++) {
                for (int c = 0; c < 4; c++) {
                    g_ps_constants[i][c] = ps_value();
                }
            }
            for (int m = 0; m < PS_VERTICES; m++) {
                for (int i = 0; i < WL_XBOX_VSH_INPUT_COUNT; i++) {
                    for (int c = 0; c < 4; c++) {
                        g_ps_inputs[m][i][c] = ps_value();
                    }
                }
                // (v1.x a node's index: rows c[a0 + 10] to c[a0 + 13] within the constants)
                g_ps_inputs[m][1][0] = (float)(ps_rnd() % 40);
                // (a fifth of the trials with v4, which the ILU's EXP and LOG read, at their edges)
                if (trial % 5 == 4) {
                    for (int c = 0; c < 4; c++) {
                        uint32_t e = ps_rnd() % (sizeof ps_edges / sizeof ps_edges[0]);
                        g_ps_inputs[m][4][c] = ps_edges[e];
                    }
                }
            }
            // (a seventh of the trials with a 0 normal v2 and a 0 v3.x on odd vertices: the NV2A's 0 * x = 0 of
            // RSQ's and RCP's infinities, vsh.h's wl_xbox_vsh_zero_rule)
            if (trial % 7 == 3) {
                for (int m = 1; m < PS_VERTICES; m += 2) {
                    memset(g_ps_inputs[m][2], 0, sizeof g_ps_inputs[m][2]);
                    g_ps_inputs[m][3][0] = 0.0f;
                }
            }
            // (a sixth of the trials with v1.x's node out of the 192 rows, every other one of those with the
            // range rule off: a relative read out of range, (0, 0, 0, 0) or the nearest row, vsh.h's
            // wl_xbox_vsh_range_rule)
            if (trial % 6 == 5) {
                for (int m = 0; m < PS_VERTICES; m++) {
                    g_ps_inputs[m][1][0] = (ps_rnd() & 1) ? -120.0f - (float)(ps_rnd() % 60) : 90.0f + (float)(ps_rnd() % 60);
                }
            }
            wl_xbox_vsh_set_range_rule(trial % 12 != 11);
            // (now and then the vertex before's nodes and weights, which a batch reuses)
            if (trial % 4 == 0) {
                memcpy(g_ps_inputs[1], g_ps_inputs[0], sizeof g_ps_inputs[0]);
                g_ps_inputs[1][0][0] = ps_value();
            }
            memset(want, 0, sizeof want);
            memset(got, 0, sizeof got);
            for (int m = 0; m < PS_VERTICES; m++) {
                wl_xbox_vsh_run(&g_ps_interpreted, (const float (*)[4])g_ps_constants,
                                (const float (*)[4])g_ps_inputs[m], 2.5f, &want[m]);
            }
            // (a third of the trials with some outputs alone live: the code for the others is skipped)
            unsigned live = trial % 3 == 2 ? ps_rnd() & WL_XBOX_VSH_LIVE_ALL
                                           : WL_XBOX_VSH_LIVE_ALL;
            // (each trial with RSQ's rule on, the default, then off: rsqold's two single steps; vsh.h's
            // wl_xbox_vsh_set_rsq_rule)
            for (int old = 0; old < 2; old++) {
                wl_xbox_vsh_set_rsq_rule(!old);
                memset(got, 0, sizeof got);
                wl_xbox_vsh_run_batch(&g_ps_native, (const float (*)[4])g_ps_constants,
                                      (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])g_ps_inputs, PS_VERTICES, 2.5f,
                                      got, live, &g_ps_work);
                for (int m = 0; m < PS_VERTICES; m++) {
                    float a[48], b[48];
                    unsigned n;

                    ps_dead(&want[m], live);
                    ps_dead(&got[m], live);
                    clips = clips && want[m].clip_captured == got[m].clip_captured;
                    ps_floats(&want[m], a, &n);
                    ps_floats(&got[m], b, &n);
                    for (unsigned k = 0; k < n; k++) {
                        double error;

                        floats += !old;
                        if (memcmp(&a[k], &b[k], sizeof a[k]) == 0 || (isnan(a[k]) && isnan(b[k]))) {
                            continue;
                        }
                        differ_rule[old]++;
                        error = fabs((double)a[k] - (double)b[k]) / (1.0 + fabs((double)a[k]));
                        if (!(error <= 1e-4)) {
                            beyond++;
                        } else if (error > worst) {
                            worst = error;
                        }
                    }
                }
            }
            wl_xbox_vsh_set_rsq_rule(1);
        }
    }
    wl_xbox_vsh_set_range_rule(1);
    wlt_report("WLT vsh_ps: %lu programs, %lu floats, %lu differ (%lu with rsqold), %lu beyond 1e-4, the worst "
               "%.3g (paired singles %s)",
               programs, floats, differ_rule[0], differ_rule[1], beyond, worst,
               WL_XBOX_VSH_PS ? "compiled" : "emulated");
    wlt_check("vsh_ps_natives", natives && programs > 0, "every program has its function");
    wlt_check("vsh_ps_clip", clips, "the clip position captured where the interpreter's is");
    wlt_check("vsh_ps_tolerance", beyond == 0, "within 1e-4 of the interpreter (relative to 1 + |x|)");
}
