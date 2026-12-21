# SPDX-License-Identifier: MIT
# test_ps2_gs_fast: the software GS's fast paths (patches 0130-0131) against its general path on synthetic
# draw lists, GS memory and frames byte for byte (labels unit, be, ps2). Included by ps2/CMakeLists.txt
# where the runtime wl_ps2rt is built; host and ppc-be. With arguments it is the GS bench
# (test_ps2_gs_fast.cpp's head).
if(TARGET wl_ps2rt AND WL_BUILD_TESTS AND NOT WL_PLATFORM STREQUAL "wii")
    add_executable(test_ps2_gs_fast ${CMAKE_CURRENT_LIST_DIR}/test_ps2_gs_fast.cpp)
    target_include_directories(test_ps2_gs_fast PRIVATE ${WL_PS2_SRC}/runtime/src)
    target_compile_options(test_ps2_gs_fast PRIVATE -Wall -Wextra)
    target_link_libraries(test_ps2_gs_fast PRIVATE wl_ps2rt)
    if(CMAKE_CROSSCOMPILING)
        # 32-bit PowerPC: the runtime's 64-bit atomics are libatomic's (wl_ps2rt does not link it yet)
        target_link_libraries(test_ps2_gs_fast PRIVATE atomic)
    endif()
    add_test(NAME test_ps2_gs_fast COMMAND test_ps2_gs_fast)
    set_tests_properties(test_ps2_gs_fast PROPERTIES LABELS "unit;be;ps2")
endif()
