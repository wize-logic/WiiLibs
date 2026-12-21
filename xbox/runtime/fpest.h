// SPDX-License-Identifier: MIT
// Broadway's estimate instructions as the console computes them, for the host and for qemu-ppc, which
// compute fres and frsqrte exactly (so a host or ppc-be proof of code that refines an estimate proves it
// from a perfect start, which the console never gives it).
//
// IBM's Broadway RISC Microprocessor User's Manual (fresx and frsqrtex): "The
// estimate placed into register frD is correct to a precision of one part in 4096" of 1 / frB and of
// 1 / sqrt(frB); ps_res and ps_rsqrte the same per lane. The models below give the console's bits: the
// tables of 32 (base, slope) pairs measured on the hardware (Dolphin's, 2021, hardware-verified),
// interpolated in the mantissa's next 10 or 11 bits. Worst relative errors of the models: fres 1/5240
// (2^-12.36), frsqrte 1/5743 (2^-12.49), both within the manual's 1/4096 (test_xboxrt_fpest).
//
// A single-precision multiply (fmuls, fmadds, ps_mul, ps_madd...) takes its frC operand with its mantissa
// rounded to 24 fraction bits, half up (wl_xb_fpest_frc; Dolphin's Force25Bit), and frA whole: moot for
// a float, not for frsqrte's double result or a double step's.
//
// Where the console runs an estimate, and what each use makes of it with these models (a Wii build's run,
// 316 estimates in all; test_xboxrt_fpest measures each): xbox/runtime/README.md, "Estimates".
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// fres frD,frB: a single (frD holds it as a double); +-0 -> +-inf, +-inf -> +-0, NaN kept (quieted),
// |b| below 2^-128 -> +-FLT_MAX, |b| of 2^126 or more -> +-0 (the console's, not 1/b's denormal).
double wl_xb_fpest_fres(double b);
// frsqrte frD,frB: a double whose mantissa ends 26 bits down; +0 -> +inf, -0 -> -inf, +inf -> +0,
// negative -> NaN (VXSQRT), NaN kept (quieted). Denormal doubles normalized first.
double wl_xb_fpest_frsqrte(double b);
// ps_res / ps_rsqrte: one lane (the result rounded to single, as the paired-single lanes are).
float wl_xb_fpest_ps_res(float b);
float wl_xb_fpest_ps_rsqrte(float b);
// frC as a single-precision multiply takes it: the mantissa rounded to 24 fraction bits (half up).
double wl_xb_fpest_frc(double c);

// The console's single-precision operations on these models (frD = rounded to single after one exact
// product or fused multiply-add of the operands, frC through wl_xb_fpest_frc).
float wl_xb_fpest_fmuls(double a, double c);
float wl_xb_fpest_fmadds(double a, double c, double b);  // a * c + b
float wl_xb_fpest_fnmsubs(double a, double c, double b); // -(a * c - b)

// ---- the check: the processor's own estimates against the models, and RSQ's two refinements ----------
// The Wii runs the instructions (frsqrte, fres, ps_rsqrte, ps_res, fmuls with a double frC or frA, the
// natives' RSQ sequences of xbox_vsh_pairs.c); ppc-be runs those it has (qemu: no paired singles, and
// its estimates are exact, so they differ from the models); the host runs the models. A boot line on the
// Wii (wl_xb_fpest_boot) shows whether the console computes what the models say.
enum { WL_XB_FPEST_ULPS = 4 }; // RSQ's histograms: 0, 1, 2, 3 or more ulps from the IEEE 1 / sqrt(x)

typedef struct {
    uint32_t inputs;                      // estimates of each kind compared
    uint32_t frsqrte_off, fres_off;       // not the model's bits
    uint32_t ps_rsqrte_off, ps_res_off;   // (lanes; 0 where the processor has no paired singles)
    uint32_t frc_off;                     // of the frC/frA probes, not the model's single
    uint32_t frc_probes;
    uint32_t rsq_inputs;
    uint32_t rsq_old[WL_XB_FPEST_ULPS];   // two single steps (rsqold)
    uint32_t rsq_new[WL_XB_FPEST_ULPS];   // a single then a double step (the default)
    uint32_t rsq_one_old, rsq_one_new;    // RSQ(1)'s bits
    int ps1_frsp, ps1_frsqrte;            // ps1 after frsp / frsqrte in paired-single mode: 0 kept, 1 ps0's
                                          // copy, 2 other, -1 not run (no paired singles)
    double first_x;                       // the first estimate that is not the model's
    uint64_t first_got, first_model;
    uint32_t fpscr;                       // the FPSCR it ran under (0 off PowerPC)
} WlXbFpestCheck;

void wl_xb_fpest_check(WlXbFpestCheck *out);
// The check's two log lines ("[I][fpest] ..."): at boot on the Wii, unless "nofpestcheck" is in the
// title folder (WL_XB_NOFPESTCHECK) or the build is lean; a few milliseconds.
void wl_xb_fpest_boot(const char *title_dir);

#ifdef __cplusplus
}
#endif
