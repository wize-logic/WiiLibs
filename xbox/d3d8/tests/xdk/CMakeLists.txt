# SPDX-License-Identifier: MIT
# xbox/d3d8's version tables (wl_xbox_d3d8_xdk) and the tool that makes them (tools/xdk_d3d8.py).
if(WL_PLATFORM STREQUAL "wii" OR NOT TARGET wl_xbox_d3d8_xdk)
    return()
endif()

# the tables of every version: their shape, the numbers that move (D3DRS_FOGENABLE 82 in 3911, 92 in 5849),
# the conventions, the table chosen for a title's build
wl_add_test(test_d3d8_xdk SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/test_d3d8_xdk.c
    LIBS wl_xbox_d3d8_xdk LABELS unit be)

# the tool's names, sigs and match on a synthetic COFF archive, D3D8Types.h and XBE (host only: Python runs on the
# build machine)
find_package(Python3 COMPONENTS Interpreter)
if(WL_PLATFORM STREQUAL "host" AND Python3_FOUND)
    add_test(NAME test_xdk_d3d8_tool
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_xdk_d3d8_tool.py)
    set_tests_properties(test_xdk_d3d8_tool PROPERTIES LABELS unit)
endif()
