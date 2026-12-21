# SPDX-License-Identifier: MIT
# test_ps2_state: the save state's file format (patch 0190) is the same bytes on every host, and a machine's
# state saves, loads and saves again unchanged (labels unit, be, ps2). Included by ps2/CMakeLists.txt where
# the runtime wl_ps2rt is built; host and ppc-be.
if(TARGET wl_ps2rt AND WL_BUILD_TESTS AND NOT WL_PLATFORM STREQUAL "wii")
    add_executable(test_ps2_state ${CMAKE_CURRENT_LIST_DIR}/test_ps2_state.cpp)
    target_compile_options(test_ps2_state PRIVATE -Wall -Wextra)
    target_link_libraries(test_ps2_state PRIVATE wl_ps2rt)
    if(CMAKE_CROSSCOMPILING)
        # 32-bit PowerPC: the runtime's 64-bit atomics are libatomic's (wl_ps2rt does not link it yet)
        target_link_libraries(test_ps2_state PRIVATE atomic)
    endif()
    add_test(NAME test_ps2_state COMMAND test_ps2_state ${CMAKE_CURRENT_BINARY_DIR})
    set_tests_properties(test_ps2_state PROPERTIES LABELS "unit;be;ps2")
endif()
