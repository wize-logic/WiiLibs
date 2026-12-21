// SPDX-License-Identifier: MIT
// slice: the alpha slice's kernels the console runs by paired singles (program_light.c s2_paired: ps_mul,
// ps_add, ps_sub, ps_neg over two vertices at a time, and the alpha's bytes by the u8 quantized store) give the
// numbers C's kernels give, to the bit (a NaN any NaN): d3d8_slice_check over chunks of numbers of every exponent,
// both signs, zeros, denormals, infinities and NaNs. On the host and ppc-be, where C is the only way, nothing differs
// by construction; on the console (tests/console's runner, "WLT SUITE d3d8_slice") the paired singles are checked.
#include <stdio.h>

#include "tests/platform/check.h"
#include "xbox/d3d8/device/d3d8_internal.h"

void wlt_suite_d3d8_slice(void);

void wlt_suite_d3d8_slice(void) {
    char detail[96];
    const unsigned bad = d3d8_slice_check(256);

    snprintf(detail, sizeof detail, "%u numbers differ between the paired singles and C", bad);
    wlt_check("slice: the paired-single kernels give C's numbers", bad == 0, detail);
}
