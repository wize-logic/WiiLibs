# SPDX-License-Identifier: MIT
if(NOT TARGET wl_xboxapu)
    return()
endif()
# The APU and AC'97 models with synthetic voices in a synthetic guest memory (also big-endian).
wl_add_test(test_xboxapu SOURCES test_xboxapu.c LIBS wl_xboxapu LABELS unit be)
# The voice processor's benchmark (a scene shaped like a game's; tools/qemu_icount.py counts its
# instructions on ppc-be). Its checksum of every frame's mixbins and output over 3000 frames pins
# what the processor computes, bit for bit, on either byte order.
add_executable(bench_xboxapu bench_xboxapu.c)
wl_target_defaults(bench_xboxapu)
target_link_libraries(bench_xboxapu PRIVATE wl_xboxapu)
add_test(NAME bench_xboxapu_checksum COMMAND bench_xboxapu 3000 0cdf232f)
set_tests_properties(bench_xboxapu_checksum PROPERTIES LABELS "unit;be")
# The same voices silenced on odd game ticks (a silent voice coming back as it would have played).
add_test(NAME bench_xboxapu_blink COMMAND bench_xboxapu 3000 b5b89d04)
set_tests_properties(bench_xboxapu_blink PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=blink")
add_test(NAME bench_xboxapu_plain COMMAND bench_xboxapu 3000 0cdf232f)
set_tests_properties(bench_xboxapu_plain PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_PLAIN=1")
# Halo's a10 shape (bench_xboxapu.c, halo_voices): paused voices in the lists, 3D streams. The
# Halo shapes' checksums below are the exact mix's (BENCH_EXACT=1, WlXboxApuConfig.exact); the
# half-rate mix's own are at the end.
add_test(NAME bench_xboxapu_a10 COMMAND bench_xboxapu 3000 a3a5ef29)
set_tests_properties(bench_xboxapu_a10 PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a10;BENCH_EXACT=1")
add_test(NAME bench_xboxapu_a10_plain COMMAND bench_xboxapu 3000 a3a5ef29)
set_tests_properties(bench_xboxapu_a10_plain PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a10;BENCH_PLAIN=1")
# The paths before the d3d8/fps work (WlXboxApuConfig.old, the runtime's apuold): the same checksums.
add_test(NAME bench_xboxapu_old COMMAND bench_xboxapu 3000 0cdf232f)
set_tests_properties(bench_xboxapu_old PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_OLD=1")
add_test(NAME bench_xboxapu_a10_old COMMAND bench_xboxapu 3000 a3a5ef29)
set_tests_properties(bench_xboxapu_a10_old PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a10;BENCH_OLD=1")
add_test(NAME bench_xboxapu_a10_old2 COMMAND bench_xboxapu 3000 a3a5ef29)
set_tests_properties(bench_xboxapu_a10_old2 PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a10;BENCH_OLD2=1")
# Every frame made alone (.old3), and the frames made at once in the runtime's runs of 6 and of 1:
# the same checksums.
add_test(NAME bench_xboxapu_a10_old3 COMMAND bench_xboxapu 3000 a3a5ef29)
set_tests_properties(bench_xboxapu_a10_old3 PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a10;BENCH_OLD3=1")
add_test(NAME bench_xboxapu_a10_run6 COMMAND bench_xboxapu 3000 a3a5ef29)
set_tests_properties(bench_xboxapu_a10_run6 PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a10;BENCH_RUN=6;BENCH_EXACT=1")
add_test(NAME bench_xboxapu_d40_run6 COMMAND bench_xboxapu 3000 47c73495)
set_tests_properties(bench_xboxapu_d40_run6 PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=d40;BENCH_RUN=6;BENCH_EXACT=1")
# The output's bins alone made (bins_read 0: the effect send's additions dropped): the same output,
# its checksum the a10 run's "out".
add_test(NAME bench_xboxapu_a10_heard COMMAND bench_xboxapu 3000 bc8cb796)
set_tests_properties(bench_xboxapu_a10_heard PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a10;BENCH_HEARD=1;BENCH_EXACT=1")
# The half-rate mix of the 22 kHz voices (WlXboxApuConfig.exact off, d3d8/fps-apuapprox): its own
# checksums, the same on either byte order (integer sums); since d3d8/fps-apuapprox2 the moved voices'
# frames in windows too (with BENCH_APPROX2_OLD=1: a10 81e3da9b, d40 92bb8b38); since d3d8/fps-apuapprox3
# the moved voices at half the rate too (with BENCH_APPROX3_OLD=1: a10 ae26e9fa, d40 69981ca7).
add_test(NAME bench_xboxapu_a10_half COMMAND bench_xboxapu 3000 ce73c5f0)
set_tests_properties(bench_xboxapu_a10_half PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a10;BENCH_RUN=6")
add_test(NAME bench_xboxapu_d40_half COMMAND bench_xboxapu 3000 cf565b6f)
set_tests_properties(bench_xboxapu_d40_half PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=d40;BENCH_RUN=6")
# Segment table writes between runs and the voices moved in the windows (d3d8/fps-apuapprox2): the exact
# mix's checksum, the same as every frame made alone and as with approx2_old.
add_test(NAME bench_xboxapu_a30_segw COMMAND bench_xboxapu 3000 b655167c)
set_tests_properties(bench_xboxapu_a30_segw PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a30;BENCH_RUN=6;BENCH_SEGW=1;BENCH_EXACT=1")
add_test(NAME bench_xboxapu_a10_segw_old COMMAND bench_xboxapu 3000 a3a5ef29)
set_tests_properties(bench_xboxapu_a10_segw_old PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a10;BENCH_RUN=6;BENCH_SEGW=1;BENCH_EXACT=1;BENCH_APPROX2_OLD=1")
# d3d8/fps-apuapprox3's cuts off: the half-rate checksum as before them; and its exact cuts with segment writes: the
# exact mix's checksum (the same as every frame made alone).
add_test(NAME bench_xboxapu_a10_half_approx3old COMMAND bench_xboxapu 3000 ae26e9fa)
set_tests_properties(bench_xboxapu_a10_half_approx3old PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a10;BENCH_RUN=6;BENCH_APPROX3_OLD=1")
add_test(NAME bench_xboxapu_d40_segw COMMAND bench_xboxapu 3000 47c73495)
set_tests_properties(bench_xboxapu_d40_segw PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=d40;BENCH_RUN=6;BENCH_SEGW=1;BENCH_EXACT=1")
# d3d8/fps-apu4: quiet voices (BENCH_QUIET) one rate lower, its exact mix the same with apu4old and without
add_test(NAME bench_xboxapu_a30_quiet COMMAND bench_xboxapu 3000 ec52ac90)
set_tests_properties(bench_xboxapu_a30_quiet PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a30;BENCH_RUN=6;BENCH_QUIET=1")
add_test(NAME bench_xboxapu_a30_quiet_apu4old COMMAND bench_xboxapu 3000 6cd6865e)
set_tests_properties(bench_xboxapu_a30_quiet_apu4old PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a30;BENCH_RUN=6;BENCH_QUIET=1;BENCH_APU4_OLD=1")
add_test(NAME bench_xboxapu_a30_quiet_exact COMMAND bench_xboxapu 3000 c73613ea)
set_tests_properties(bench_xboxapu_a30_quiet_exact PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a30;BENCH_RUN=6;BENCH_QUIET=1;BENCH_EXACT=1")
add_test(NAME bench_xboxapu_a30_quiet_exact_apu4old COMMAND bench_xboxapu 3000 c73613ea)
set_tests_properties(bench_xboxapu_a30_quiet_exact_apu4old PROPERTIES LABELS "unit;be" ENVIRONMENT "BENCH_VOICES=a30;BENCH_RUN=6;BENCH_QUIET=1;BENCH_EXACT=1;BENCH_APU4_OLD=1")
