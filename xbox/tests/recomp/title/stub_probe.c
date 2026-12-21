// SPDX-License-Identifier: MIT
// Built at -Os for PowerPC only, never run: guest accesses at addresses that are not constants and
// an x87 operation at PC=24, so that the object holds recomp_types.h's register-convention stubs
// (wl_xb_ea_<d>_<s>, recomp_fp24_<d>_<s>, recomp_fp24_keep). check_local_stubs.cmake reads its
// symbols: each stub must be local to the object. A shared copy can be linked 256 MB away (a big
// title's cold units in MEM2), and the linker's long-branch stub on the way changes r12 and CTR,
// which the code around the branch keeps live.
#include "recomp_types.h"

uint32_t wl_probe_sum(uint32_t base, uint32_t n);
double wl_probe_pc24(double x);

uint32_t wl_probe_sum(uint32_t base, uint32_t n) {
    uint32_t s = 0;
    for (uint32_t i = 0; i < n; i++) {
        s += MEM32(base + 4u * i);
    }
    return s;
}

double wl_probe_pc24(double x) {
    return RECOMP_FP_PC_CW(0u, x * 3.0);
}
