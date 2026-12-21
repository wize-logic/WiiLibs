# SPDX-License-Identifier: MIT
# The Xbox side's tests, added by the top level after the general tests (WL_BUILD_TESTS). The console
# runner's Xbox suites are not here: tests/console includes console/console_suites.cmake.
find_package(Python3 COMPONENTS Interpreter)
add_subdirectory(${PROJECT_SOURCE_DIR}/xbox/d3d8/tests ${CMAKE_CURRENT_BINARY_DIR}/d3d8) # xbox/d3d8's tests
if(NOT WL_PLATFORM STREQUAL "wii")
    foreach(m gpu apu runtime kernel)
        add_subdirectory(${m})
    endforeach()
    # the recompilation toolchain (wl_add_xbox_title, the runtime header, the correctness net)
    add_subdirectory(recomp)
    if(WL_PLATFORM STREQUAL "host")
        # the Xbox tools' Python (xbox/tools/*.py) and the switch tables; Python runs on the build machine
        add_subdirectory(tools)
    endif()
    # the Wii's DSI handler's rules (xbox/runtime/dsi_plan.h): an access's pages from its instruction,
    # the verdict on a retry that would change nothing, R and C cleared by byte stores
    if(TARGET wl_xboxrt)
        wl_add_test(test_xboxrt_dsi_plan SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/runtime/test_xboxrt_dsi_plan.c
            LIBS wl_xboxrt LABELS unit be)
    endif()
    if(WL_PLATFORM STREQUAL "host" AND Python3_FOUND)
        # xbox/tools/check_exception_path.py's rules against synthetic disassembly (the Wii build runs it on
        # the console suite's ELF)
        add_test(NAME check_exception_path_self_test
            COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/xbox/tools/check_exception_path.py --self-test)
        set_tests_properties(check_exception_path_self_test PROPERTIES LABELS unit)
    endif()
else()
    # a synthetic title built with wl_add_xbox_title (built, with its .dol; not run)
    add_subdirectory(recomp)
    # what the DSI handler runs in exception context (xbox/runtime/README.md, "The Broadway's MMU under
    # guest memory"): no FP or paired-single instruction, no r2/r13-relative access, no call through a
    # register, nothing outside the paging and device objects, reached from wl_xb_dsi_fast and
    # wl_xb_dsi_device_fast in the console suite's ELF; a build that breaks it fails here. A title's
    # Wii build runs the same on its ELF (xbox/tools/check_exception_path.py --lib its libwl_xboxrt.a ...).
    if(TARGET wl_xboxrt_console AND Python3_FOUND AND CMAKE_OBJDUMP AND CMAKE_NM)
        set(stamp ${CMAKE_CURRENT_BINARY_DIR}/wl_xboxrt_console.exception_path)
        add_custom_command(OUTPUT ${stamp}
            COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/xbox/tools/check_exception_path.py
                --objdump ${CMAKE_OBJDUMP} --nm ${CMAKE_NM}
                --lib $<TARGET_FILE:wl_xboxrt> --lib $<TARGET_FILE:wl_platform> $<TARGET_FILE:wl_xboxrt_console>
            COMMAND ${CMAKE_COMMAND} -E touch ${stamp}
            DEPENDS wl_xboxrt_console $<TARGET_FILE:wl_xboxrt_console> ${PROJECT_SOURCE_DIR}/xbox/tools/check_exception_path.py
            COMMENT "Checking the DSI handler's exception path in wl_xboxrt_console.elf"
            VERBATIM)
        add_custom_target(wl_xboxrt_exception_path ALL DEPENDS ${stamp})
    endif()
endif()
