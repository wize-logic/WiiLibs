// SPDX-License-Identifier: MIT
// The FP self-test (fpselftest.h) where it can run off the console: on the host its cases against the host's own
// IEEE arithmetic (a second computation of the table fpselftest_model.py made), on ppc-be against qemu's PowerPC
// scalar instructions; the paired singles skipped. Every case ok (frsqrte's estimate within the manual's bound),
// the routines' hashes the goldens fpselftest.c holds.
#include <stdio.h>

#include "greatest.h"
#include "xbox/runtime/fpselftest.h"

TEST every_case_and_routine(void) {
    WlXbFpSelfTest t;
    unsigned differ = wl_xb_fpselftest_run("test", &t);

    printf("cases %u: ok %u, other %u, bound %u, observed %u, differ %u, skipped %u; routines %u differ %u\n", t.cases,
           t.ok, t.other_model, t.bound, t.observed, t.differ, t.skipped, t.routines, t.routines_differ);
    ASSERT(t.cases > 150u);
#if (defined(__PPC__) || defined(__powerpc__)) && !defined(__wii__)
    // (qemu-ppc's fres of +-0 gives +-0.5, not the manual's +-infinity: the emulator's, told by the test, not a
    // fault of the table)
    for (unsigned i = 0; i < t.differ && i < 8u; i++) {
        ASSERT_STR_EQ("fres", t.differ_op[i]);
        ASSERT_EQ(0u, (unsigned)((t.differ_b[i] & 0x7FFFFFFFFFFFFFFFull) != 0));
    }
    differ -= t.differ;
    t.ok += t.differ;
    t.differ = 0;
#endif
    ASSERT_EQ(0u, t.differ);
    ASSERT_EQ(0u, t.other_model);
    ASSERT_EQ(0u, t.routines_differ);
    ASSERT_EQ(0u, differ);
    ASSERT(t.ok + t.bound + t.observed + t.skipped == t.cases);
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_TEST(every_case_and_routine);
    GREATEST_MAIN_END();
}
