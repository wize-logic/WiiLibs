# SPDX-License-Identifier: MIT
# The on-console test runner (console_runner.c): the platform-independent suites on the real Wii
# backends, as wl_console_tests.dol. With a Dolphin to run it (WL_DOLPHIN, or
# Documents/Emulators/Dolphin-x64 in a Windows profile under WSL), `ctest -L dolphin` boots it
# there through tools/dolphin_run.py with an empty folder as the SD card.
add_executable(wl_console_tests
    console_runner.c
    ${PROJECT_SOURCE_DIR}/tests/platform/suite_threads.c
    ${PROJECT_SOURCE_DIR}/tests/platform/suite_fs.c
    ${PROJECT_SOURCE_DIR}/tests/platform/suite_posix.c
    ${PROJECT_SOURCE_DIR}/tests/audio/suite_sseq.c
    ${PROJECT_SOURCE_DIR}/tests/audio/synth_fixture.c
    ${PROJECT_SOURCE_DIR}/tests/gfx/suite_sqrt.c)
wl_target_defaults(wl_console_tests)
target_link_libraries(wl_console_tests PRIVATE wl_audio wl_platform wl_gfx)
# every way out of the runner is logged with where it came from (wii/trace_wii.c)
wl_platform_trace_exits(wl_console_tests)
wl_platform_heap_overflow(wl_console_tests)
ogc_create_dol(wl_console_tests)

# the Homebrew Channel package of the runner (wl_add_hbc_package; `ninja wl_console_tests_hbc`)
wl_add_hbc_package(wl_console_tests NAME "WiiLibs tests" CODER "WiiLibs" VERSION "${PROJECT_VERSION}"
    SHORT_DESCRIPTION "WiiLibs on-console tests"
    LONG_DESCRIPTION "Runs the WiiLibs test suites on the console and prints WLT lines to the log. The SD card's wltest folder is used for scratch files."
    ICON_TEXT "WIILIBS" "TESTS")

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/sd)
    add_test(NAME wl_console_tests_dolphin
        COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/dolphin_run.py
            ${CMAKE_CURRENT_BINARY_DIR}/wl_console_tests.dol
            --until "WLT DONE" --fail " FAIL " --seconds 180
            --sd ${CMAKE_CURRENT_BINARY_DIR}/sd
            --screenshot ${CMAKE_CURRENT_BINARY_DIR}/wl_console_tests.png)
    set_tests_properties(wl_console_tests_dolphin PROPERTIES LABELS dolphin TIMEOUT 240)
endif()

# What stalls the console's processor (tests/platform/bench_pipeline.c) as bench_pipeline.dol: a
# Homebrew Channel app that prints cycles per pattern on the screen and to sd:/wl_pipeline.txt, then
# returns to the channel by itself (about 10 s). Its numbers come from a real Wii only.
add_executable(bench_pipeline ${PROJECT_SOURCE_DIR}/tests/platform/bench_pipeline.c)
wl_target_defaults(bench_pipeline)
target_link_libraries(bench_pipeline PRIVATE wl_platform)
ogc_create_dol(bench_pipeline)

# the Xbox side's suites in the runner (the NV2A on GX, the recompiled code's header, the vertex programs'
# paired singles) and wl_xboxrt_console.dol
if(WL_XBOX)
    include(${PROJECT_SOURCE_DIR}/xbox/tests/console/console_suites.cmake)
endif()
