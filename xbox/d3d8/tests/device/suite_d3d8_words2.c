// SPDX-License-Identifier: MIT
// words2: the per-vertex kernel the console runs by paired singles (program.c dependent_pairs: a bumped
// reflection's N colour and R direction two vertices at a time) gives the words C's gives, to the bit: d3d8_words2_check
// over N and E of every exponent, both signs, zeros, denormals, infinities and NaNs (NaNs alike). On the host and ppc-be,
// where C is the only way, nothing differs by construction; on the console (tests/console's runner, "WLT SUITE
// d3d8_words2") the paired singles are checked.
#include <stdio.h>

#include "tests/platform/check.h"
#include "xbox/d3d8/device/d3d8_internal.h"

void wlt_suite_d3d8_words2(void);

void wlt_suite_d3d8_words2(void) {
    char detail[96];
    const unsigned bad = d3d8_words2_check(400);

    snprintf(detail, sizeof detail, "%u words differ between the paired singles and C", bad);
    wlt_check("words2: the paired-single kernel gives C's words", bad == 0, detail);
}
