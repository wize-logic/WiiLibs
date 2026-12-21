# SPDX-License-Identifier: MIT
# xbox/d3d8's conformance scenes (d3d8conf.h): one set of scenes made for every XDK version through the whole
# replacement (guest calls -> device -> GX).
#   host, ppc-be: test_d3d8_conformance on wl/gxsoft (every version byte-identical, each scene's probes);
#                 `test_d3d8_conformance --out DIR` writes the reference pictures for d3d8conf_compare.py
#   Wii:          wl_d3d8_conformance.dol (d3d8conf_console.c) on the runtime's guest memory (the MMU), its
#                 pictures to sd:/d3d8conf/; `ctest -L dolphin` boots it in Dolphin with --mmu
if(NOT TARGET wl_xbox_d3d8_guest OR NOT TARGET wl_xbox_d3d8 OR NOT TARGET wl_xbox_d3d8_xdk)
    return()
endif()
find_package(Python3 COMPONENTS Interpreter)
if(NOT WL_PLATFORM STREQUAL "wii")
    if(TARGET wl_gxsoft)
        wl_add_test(test_d3d8_conformance SOURCES test_d3d8_conformance.c d3d8conf.c
            LIBS wl_xbox_d3d8_guest wl_xbox_d3d8 wl_xbox_d3d8_xdk wl_gxsoft LABELS unit be)
    endif()
    if(WL_PLATFORM STREQUAL "host" AND Python3_FOUND)
        add_test(NAME test_d3d8conf_compare
            COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_d3d8conf_compare.py
                ${PROJECT_SOURCE_DIR}/xbox/d3d8/tools/d3d8conf_compare.py)
        set_tests_properties(test_d3d8conf_compare PROPERTIES LABELS unit)
    endif()
else()
    add_executable(wl_d3d8_conformance d3d8conf_console.c d3d8conf.c)
    wl_target_defaults(wl_d3d8_conformance)
    target_link_libraries(wl_d3d8_conformance PRIVATE wl_xbox_d3d8_guest wl_xbox_d3d8 wl_xbox_d3d8_xdk wl_xboxrt
        wl_platform)
    wl_platform_trace_exits(wl_d3d8_conformance)
    ogc_create_dol(wl_d3d8_conformance)
    wl_add_hbc_package(wl_d3d8_conformance NAME "D3D8 conformance" CODER "WiiLibs" VERSION "${PROJECT_VERSION}"
        SHORT_DESCRIPTION "Direct3D 8 replaced, every XDK version"
        LONG_DESCRIPTION "Draws the Direct3D 8 conformance scenes for every XDK version through the replacement on GX, writes each picture to sd:/d3d8conf, then returns to the channel."
        ICON_TEXT "WIILIBS" "D3D8CONF")
    if(Python3_FOUND)
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/d3d8conf_sd)
        add_test(NAME wl_d3d8_conformance_dolphin
            COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/dolphin_run.py
                ${CMAKE_CURRENT_BINARY_DIR}/wl_d3d8_conformance.dol
                --mmu --until "D3D8CONF DONE" --fail "D3D8CONF.*FAIL|\\*\\*\\* CRASH" --idle 120 --seconds 300
                --name wl-d3d8conf
                --sd ${CMAKE_CURRENT_BINARY_DIR}/d3d8conf_sd --sd-out ${CMAKE_CURRENT_BINARY_DIR}/d3d8conf_sd_out)
        set_tests_properties(wl_d3d8_conformance_dolphin PROPERTIES LABELS dolphin TIMEOUT 400)
    endif()
endif()
