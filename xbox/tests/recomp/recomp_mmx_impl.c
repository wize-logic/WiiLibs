// SPDX-License-Identifier: MIT
// The MMX helpers of recomp_types.h called through a table, for test_recomp_mmx.c: included by
// recomp_mmx_old.c (RECOMP_MMX_OLD: upstream's helpers, the reference) and recomp_mmx_new.c (the header's
// default), each its own unit, so the console's compiler can build either alone.
#define RECOMP_GENERATED_CODE 1
#include "recomp_mmx_ops.h"

#ifdef RECOMP_MMX_OLD
#define SIDE(name) recomp_mmx_old_##name
#else
#define SIDE(name) recomp_mmx_new_##name
#endif

RecompMmx SIDE(binary)(int op, RecompMmx a, RecompMmx b) {
    int i = 0;
#define CASE(name)                                                                                                 \
    if (op == i++) return name(a, b);
    RECOMP_MMX_TEST_BINARY(CASE)
#undef CASE
    return MMX_ZERO();
}

RecompMmx SIDE(shift)(int op, RecompMmx a, uint64_t count) {
    int i = 0;
#define CASE(name)                                                                                                 \
    if (op == i++) return name(a, count);
    RECOMP_MMX_TEST_SHIFT(CASE)
#undef CASE
    return MMX_ZERO();
}

RecompMmx SIDE(pshufw)(RecompMmx a, uint32_t imm) { return MMX_PSHUFW(a, imm); }
RecompMmx SIDE(pinsrw)(RecompMmx a, uint32_t v, uint32_t imm) { return MMX_PINSRW(a, v, imm); }
uint32_t SIDE(pextrw)(RecompMmx a, uint32_t imm) { return MMX_PEXTRW(a, imm); }
uint32_t SIDE(pmovmskb)(RecompMmx a) { return MMX_PMOVMSKB(a); }
RecompMmx SIDE(from32)(uint32_t v) { return MMX_FROM32(v); }

RecompMmx SIDE(from_ps)(float lo, float hi, uint32_t mxcsr, int truncate) {
    uint32_t keep = g_mxcsr;
    g_mxcsr = mxcsr;
    RecompMmx r = MMX_FROM_PS(lo, hi, truncate);
    g_mxcsr = keep;
    return r;
}

int32_t SIDE(cvt_f2i)(float v, uint32_t mxcsr, int truncate) {
    uint32_t keep = g_mxcsr;
    g_mxcsr = mxcsr;
    int32_t r = MMX_CVT_F2I(v, truncate);
    g_mxcsr = keep;
    return r;
}

RecompXmm SIDE(cvt_ps2dq)(RecompXmm v, uint32_t mxcsr, int truncate) {
    uint32_t keep = g_mxcsr;
    g_mxcsr = mxcsr;
    RecompXmm r = XMM_CVT_PS2DQ(v, truncate);
    g_mxcsr = keep;
    return r;
}

RecompXmm SIDE(from_pi)(RecompXmm dst, RecompMmx src) { return XMM_FROM_PI(dst, src); }

int32_t SIDE(cvt_si32)(double v, uint32_t mxcsr, int truncate) { return recomp_cvt_si32(v, mxcsr, truncate); }
