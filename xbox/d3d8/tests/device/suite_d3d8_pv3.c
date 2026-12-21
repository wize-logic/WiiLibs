// SPDX-License-Identifier: MIT
// pv3: the per-vertex kernels the console runs by paired singles (program.c sphere_column_paired: a
// sphere map's directions two vertices at a time) give the words C's give, to the bit: d3d8_pv3_check over
// directions of every exponent, both signs, zeros, denormals, infinities and NaNs. On the host and ppc-be, where C is
// the only way, nothing differs by construction; on the console (tests/console's runner, "WLT SUITE d3d8_pv3") the
// paired singles are checked.
#include <stdio.h>

#include "tests/platform/check.h"
#include "xbox/d3d8/device/d3d8_internal.h"

void wlt_suite_d3d8_pv3(void);

void wlt_suite_d3d8_pv3(void) {
    char detail[96];
    const unsigned bad = d3d8_pv3_check(400);

    snprintf(detail, sizeof detail, "%u words differ between the paired singles and C", bad);
    wlt_check("pv3: the paired-single kernels give C's words", bad == 0, detail);
}
