// SPDX-License-Identifier: MIT
// The console suite of gen12's batch functions (suite_vsh_gen12.c) on the host: the code the Wii runs, as
// xbox_vsh_codegen writes it, with --no-gen12 and with --no-exact, all emulated in C by vsh_ps_emulate.py, the
// instructions each runs counted (the exact batches found by them).
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>

#include "greatest.h"

void wlt_suite_vsh_gen12(void);
void wlt_check(const char *name, bool ok, const char *detail);
void wlt_report(const char *fmt, ...);

static unsigned g_checks, g_failures;
unsigned long wlt_g12_ticks_new, wlt_g12_ticks_c;

void wlt_check(const char *name, bool ok, const char *detail) {
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("  FAIL %s: %s\n", name, detail != NULL ? detail : "");
    }
}

void wlt_report(const char *fmt, ...) {
    va_list ap;

    va_start(ap, fmt);
    printf("  ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

TEST gen12_batches_give_the_bits_of_the_code_before(void) {
    g_checks = g_failures = 0;
    wlt_suite_vsh_gen12();
    ASSERT_EQ(4u, g_checks);
    ASSERT_EQ(0u, g_failures);
    PASS();
}

SUITE(vsh_gen12_suite) {
    RUN_TEST(gen12_batches_give_the_bits_of_the_code_before);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(vsh_gen12_suite);
    GREATEST_MAIN_END();
}
