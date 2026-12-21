# SPDX-License-Identifier: MIT
# wl_ps2_disc: a PS2 disc image (one ISO, pieces, or a subset pack) over wl/platform's files, on the
# host and the Wii (wl_ps2_disc.h). wl_ps2_disc_source: it as the runtime's disc (patch 0100's
# ps2::set_disc_opener), where the runtime wl_ps2rt is built. ps2/CMakeLists.txt adds this folder.
add_library(wl_ps2_disc STATIC wl_ps2_disc.c)
wl_target_defaults(wl_ps2_disc)
target_link_libraries(wl_ps2_disc PUBLIC wl_base wl_platform)

if(TARGET wl_ps2rt)
    add_library(wl_ps2_disc_source STATIC wl_ps2_disc_source.cpp)
    target_include_directories(wl_ps2_disc_source PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}>)
    target_compile_options(wl_ps2_disc_source PRIVATE -Wall -Wextra)
    target_link_libraries(wl_ps2_disc_source PUBLIC wl_ps2_disc wl_ps2rt)
endif()

if(WL_BUILD_TESTS AND NOT WL_PLATFORM STREQUAL "wii")
    # synthetic images under the host's sd:/ (a temporary folder); byte order free, so also ppc-be
    wl_add_test(test_ps2_disc SOURCES test_ps2_disc.c LIBS wl_ps2_disc LABELS unit be)
    if(TARGET wl_ps2_disc_source)
        # the runtime's disc over it: a synthetic ISO 9660 image from pieces and a pack, PS2_DISC_TRACE
        add_executable(test_ps2_disc_source test_ps2_disc_source.cpp)
        target_compile_options(test_ps2_disc_source PRIVATE -Wall -Wextra)
        target_link_libraries(test_ps2_disc_source PRIVATE wl_ps2_disc_source)
        add_test(NAME test_ps2_disc_source COMMAND test_ps2_disc_source)
        set_tests_properties(test_ps2_disc_source PROPERTIES LABELS "unit;be")
    endif()
    if(WL_PLATFORM STREQUAL "host")
        # ps2/tools/ps2_disc.py: split, pack and info on synthetic images, under a memory limit
        find_package(Python3 COMPONENTS Interpreter)
        if(Python3_FOUND)
            add_test(NAME test_ps2_disc_tool
                COMMAND sh -c "ulimit -v 8000000 && exec \"$0\" \"$1\""
                    ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/ps2/tools/test_ps2_disc.py)
            set_tests_properties(test_ps2_disc_tool PROPERTIES LABELS unit)
        endif()
    endif()
endif()
