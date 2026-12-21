# SPDX-License-Identifier: MIT
# wl_ps2_video (wl_ps2_video.h): the PS2's displayed picture on the Wii's screen, an RGB565 texture on a
# 640x480 quad through wl/platform's GX; on the host and ppc-be the same path drawn by wl/gxsoft. C11.
# ps2/host/CMakeLists.txt adds it. Its test executable is built here and registered by
# tests/register.cmake, which ps2/tests/CMakeLists.txt includes (ps2/ is added before the top level's
# include(CTest), so an add_test here would not reach ctest).
add_library(wl_ps2_video STATIC wl_ps2_video.c)
wl_target_defaults(wl_ps2_video)
# (headers included as "ps2/host/video/...", from the repository's root)
target_include_directories(wl_ps2_video PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../../..>)
target_link_libraries(wl_ps2_video PUBLIC wl_platform wl_codec wl_base)
if(NOT WL_PLATFORM STREQUAL "wii")
    target_link_libraries(wl_ps2_video PUBLIC wl_gxsoft)
endif()

if(WL_BUILD_TESTS AND NOT WL_PLATFORM STREQUAL "wii")
    add_executable(test_ps2_video tests/test_ps2_video.c)
    wl_target_defaults(test_ps2_video)
    target_link_libraries(test_ps2_video PRIVATE greatest wl_ps2_video)
endif()
