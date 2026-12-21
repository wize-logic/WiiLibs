# SPDX-License-Identifier: MIT
# ps2/host/audio (README.md): the SPU2's sound out of the console. ps2/host/CMakeLists.txt adds it
# before wii/, whose runner links it.
#   wl_ps2_audio_ring the ring between the SPU2's ticks and wl/platform's audio thread (C11)
#   wl_ps2_audio      with the runtime: wl_ps2_audio_attach, the SPU2's sink to the ring
#   ps2_spu2_bench    the SPU2 alone on a recorded trace window (patch 0180), off the Wii: what
#                     tools/qemu_icount.py counts on ppc-be
add_library(wl_ps2_audio_ring STATIC wl_ps2_audio.c)
wl_target_defaults(wl_ps2_audio_ring)
# (headers included as "ps2/host/audio/...", from the repository's root)
target_include_directories(wl_ps2_audio_ring PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../../..>)
target_link_libraries(wl_ps2_audio_ring PUBLIC wl_platform wl_base)

if(WL_BUILD_TESTS AND NOT WL_PLATFORM STREQUAL "wii")
    add_executable(test_ps2_audio tests/test_ps2_audio.c)
    wl_target_defaults(test_ps2_audio)
    target_link_libraries(test_ps2_audio PRIVATE greatest wl_ps2_audio_ring)
    add_test(NAME test_ps2_audio COMMAND test_ps2_audio)
    set_tests_properties(test_ps2_audio PROPERTIES LABELS "unit;be;ps2")
endif()

include(CheckLanguage)
check_language(CXX)
if(NOT CMAKE_CXX_COMPILER OR NOT TARGET wl_ps2rt)
    return()
endif()
enable_language(CXX)
add_library(wl_ps2_audio STATIC audio_attach.cpp)
target_compile_options(wl_ps2_audio PRIVATE -Wall -Wextra)
target_link_libraries(wl_ps2_audio PUBLIC wl_ps2_audio_ring wl_ps2rt)

if(NOT WL_PLATFORM STREQUAL "wii")
    add_executable(ps2_spu2_bench spu2_bench.cpp)
    target_include_directories(ps2_spu2_bench PRIVATE ${WL_PS2_SRC}/runtime/src)
    target_compile_options(ps2_spu2_bench PRIVATE -Wall -Wextra)
    target_link_libraries(ps2_spu2_bench PRIVATE wl_ps2rt)
endif()
