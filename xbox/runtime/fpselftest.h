// SPDX-License-Identifier: MIT
// The floating-point unit tested where the GPU path runs (the switch "fpselftest", WL_XB_FPSELFTEST on the host):
// each instruction the vertex path uses run on cases whose bits the host computed in exact arithmetic as the
// Broadway manual gives them (xbox/tools/fpselftest_model.py, fpselftest_cases.inc), and the GPU path's own
// routines (sqrtf from frsqrte's estimate, the colour words, the sphere maps' coordinates, the vertex program
// interpreter) run on fixed inputs whose results' hash the host gives.
//
// The cases: fadds .. fnmsubs, fmul, fmadd, frsp, fctiwz, fctiw, fsel, stfs of a double, frsqrte and fres; on the
// Wii (paired singles) a scalar op's ps1, ps_add .. ps_nmsub, ps_madds0/1, ps_muls0/1, ps_sum0/1, ps_sel, ps_res,
// ps_rsqrte, psq_st of every type (u8, u16, s8, s16) at several scales with rounding toward zero, saturation,
// infinities, NaNs, -0 and denormals, and psq_l's. Zeros, -0, denormal operands and results, overflow, NaN payloads
// and the default NaN among them; fused multiply-adds chosen where one rounding, the product's first and two
// through a double give three different bits.
//
// Each case's bits against its expectation: "ok"; another model's ("mul_add": the product rounded first,
// "double_fma": the sum rounded to a double then to a single, "ni_flush": FPSCR[NI]'s zero for a denormal,
// "stfs_round": a double stored rounded, not cut, "emulator": vsh_ps_emulate.py's u8 NaN, "ps1_kept": a scalar op's
// ps1 left as it was); for an estimate, "bound" (within the manual's one part in 4096 of the exact value but not
// the bits expected: frsqrte's are the emulator's, Dolphin's table, not yet known to be the console's); for the
// cases the manual leaves open, "observed"; else "DIFF". Every case not ok is a log line (the python reads them back:
// fptrace_check.py log), and a summary with the FPSCR, HID2, GQR6, GQR7 and MSR in force:
//   [I][fpself] fpself <where>: N cases: ok .., ..., DIFF ..; routines ...; FPSCR ... (RN, NI, enables) ...
// It runs at the boot ("boot", the boot thread) and on the GPU's thread at its first frame's end and every 300
// frames after ("gpu": the FPU's state the draws are made under), with the FPSCR's enables off while it runs and
// the FPSCR put back after (its sticky bits as they were). Off by default; on, about a millisecond each time.
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WlXbFpSelfTest {
    unsigned cases, ok, other_model, bound, observed, differ, skipped;
    unsigned routines, routines_differ;
    // the first cases that differ: their op's name and operand b
    const char *differ_op[8];
    uint64_t differ_b[8];
    uint32_t fpscr, hid2, gqr6, gqr7, msr; // (0 where the build cannot read one)
} WlXbFpSelfTest;

// The test run now (its lines tagged `where`); out may be NULL. Returns the cases and routines that differ.
unsigned wl_xb_fpselftest_run(const char *where, WlXbFpSelfTest *out);
// "fpselftest" in the title folder (WL_XB_FPSELFTEST on the host): the test run now and on the GPU's thread
void wl_xb_fpselftest_switches(const char *title_dir);

#ifdef __cplusplus
}
#endif
