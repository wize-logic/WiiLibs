// SPDX-License-Identifier: MIT
// The MMX helpers of xbox/runtime/recomp/recomp_types.h that test_recomp_mmx.c compares: the new ones (the
// header's default, recomp_mmx_new.c) against upstream's (-DRECOMP_MMX_OLD, recomp_mmx_old.c), each called
// through a table (recomp_mmx_impl.c).
#ifndef WL_TESTS_RECOMP_MMX_OPS_H
#define WL_TESTS_RECOMP_MMX_OPS_H

#include <stdint.h>

#include "recomp_types.h"

// two-operand instructions
#define RECOMP_MMX_TEST_BINARY(X)                                                                                  \
    X(MMX_PADDB) X(MMX_PADDW) X(MMX_PADDD) X(MMX_PSUBB) X(MMX_PSUBW) X(MMX_PSUBD) X(MMX_PADDSB) X(MMX_PADDSW)        \
    X(MMX_PSUBSB) X(MMX_PSUBSW) X(MMX_PADDUSB) X(MMX_PSUBUSB) X(MMX_PADDUSW) X(MMX_PSUBUSW) X(MMX_PMULLW)          \
    X(MMX_PMULHW) X(MMX_PMADDWD) X(MMX_PAVGB) X(MMX_PAVGW) X(MMX_PMINSW) X(MMX_PMAXSW) X(MMX_PCMPEQB)              \
    X(MMX_PCMPEQW) X(MMX_PCMPEQD) X(MMX_PCMPGTB) X(MMX_PCMPGTW) X(MMX_PCMPGTD) X(MMX_PUNPCKLBW) X(MMX_PUNPCKHBW)   \
    X(MMX_PUNPCKLWD) X(MMX_PUNPCKHWD) X(MMX_PUNPCKLDQ) X(MMX_PUNPCKHDQ) X(MMX_PACKSSWB) X(MMX_PACKUSWB)            \
    X(MMX_PACKSSDW) X(MMX_PSADBW) X(MMX_PAND) X(MMX_PANDN) X(MMX_POR) X(MMX_PXOR)

// shifts by a 64-bit count
#define RECOMP_MMX_TEST_SHIFT(X)                                                                                   \
    X(MMX_PSLLW) X(MMX_PSRLW) X(MMX_PSLLD) X(MMX_PSRLD) X(MMX_PSLLQ) X(MMX_PSRLQ) X(MMX_PSRAW) X(MMX_PSRAD)

#define RECOMP_MMX_TEST_COUNT(name) +1
enum {
    RECOMP_MMX_TEST_NBINARY = 0 RECOMP_MMX_TEST_BINARY(RECOMP_MMX_TEST_COUNT),
    RECOMP_MMX_TEST_NSHIFT = 0 RECOMP_MMX_TEST_SHIFT(RECOMP_MMX_TEST_COUNT),
};

// one side's helpers: recomp_mmx_old_* (upstream's) and recomp_mmx_new_*
#define RECOMP_MMX_TEST_DECLARE(side)                                                                              \
    RecompMmx recomp_mmx_##side##_binary(int op, RecompMmx a, RecompMmx b);                                        \
    RecompMmx recomp_mmx_##side##_shift(int op, RecompMmx a, uint64_t count);                                      \
    RecompMmx recomp_mmx_##side##_pshufw(RecompMmx a, uint32_t imm);                                               \
    RecompMmx recomp_mmx_##side##_pinsrw(RecompMmx a, uint32_t v, uint32_t imm);                                   \
    uint32_t recomp_mmx_##side##_pextrw(RecompMmx a, uint32_t imm);                                                \
    uint32_t recomp_mmx_##side##_pmovmskb(RecompMmx a);                                                            \
    RecompMmx recomp_mmx_##side##_from32(uint32_t v);                                                              \
    RecompMmx recomp_mmx_##side##_from_ps(float lo, float hi, uint32_t mxcsr, int truncate);                       \
    int32_t recomp_mmx_##side##_cvt_f2i(float v, uint32_t mxcsr, int truncate);                                    \
    RecompXmm recomp_mmx_##side##_cvt_ps2dq(RecompXmm v, uint32_t mxcsr, int truncate);                            \
    RecompXmm recomp_mmx_##side##_from_pi(RecompXmm dst, RecompMmx src);                                           \
    int32_t recomp_mmx_##side##_cvt_si32(double v, uint32_t mxcsr, int truncate);
RECOMP_MMX_TEST_DECLARE(old)
RECOMP_MMX_TEST_DECLARE(new)

#endif
