# SPDX-License-Identifier: MIT
# The PS2 side's tests (added by the top level off the Wii). Synthetic fixtures only.
find_package(Python3 COMPONENTS Interpreter REQUIRED)

if(WL_PLATFORM STREQUAL "host")
    # the sync tool (ps2/tools/ps2recomp_sync.py) against a synthetic upstream git repository
    add_test(NAME ps2_recomp_sync
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_ps2recomp_sync.py)
    set_tests_properties(ps2_recomp_sync PROPERTIES LABELS "unit;ps2" SKIP_RETURN_CODE 77)
    # upstream's own recompiler regressions (tests/*.py in the patched copy), on WiiLibs' ps2_eerecomp
    file(GLOB _ps2_upstream_tests "${WL_PS2_SRC}/tests/*.py")
    foreach(t IN LISTS _ps2_upstream_tests)
        get_filename_component(n "${t}" NAME_WE)
        add_test(NAME ps2_upstream_${n}
            COMMAND ${Python3_EXECUTABLE} -I ${t} --recompiler $<TARGET_FILE:ps2_eerecomp>)
        set_tests_properties(ps2_upstream_${n} PROPERTIES LABELS "unit;ps2")
    endforeach()
endif()

# The smoke test: smoke/smoke.S assembled for the EE (clang's MIPS target), wrapped into an executable,
# recompiled by the host's ps2_eerecomp, built with wl_ps2rt into a runner and run (under qemu-ppc on
# ppc-be): it must reach Exit with the expected words in guest memory.
find_program(WL_PS2_CLANG NAMES clang)
set(_ps2_smoke_ok OFF)
if(WL_PS2_CLANG AND WL_PS2_HAVE_TOOLS AND TARGET wl_ps2rt)
    set(_probe ${CMAKE_CURRENT_BINARY_DIR}/mips_probe)
    file(WRITE ${_probe}.S "nop\n")
    execute_process(COMMAND ${WL_PS2_CLANG} --target=mipsel-unknown-elf -march=mips3 -c ${_probe}.S -o ${_probe}.o
        RESULT_VARIABLE _rc OUTPUT_QUIET ERROR_QUIET)
    if(_rc EQUAL 0)
        set(_ps2_smoke_ok ON)
    endif()
endif()
if(_ps2_smoke_ok)
    set(_d ${CMAKE_CURRENT_BINARY_DIR}/smoke)
    set(_py ${CMAKE_CURRENT_SOURCE_DIR}/smoke/ps2_smoke.py)
    set(_eerecomp_dep "")
    if(TARGET ps2_eerecomp)
        set(_eerecomp_dep ps2_eerecomp)
    endif()
    add_custom_command(OUTPUT ${_d}/smoke.elf
        COMMAND ${CMAKE_COMMAND} -E make_directory ${_d}
        COMMAND ${WL_PS2_CLANG} --target=mipsel-unknown-elf -march=mips3 -c
                ${CMAKE_CURRENT_SOURCE_DIR}/smoke/smoke.S -o ${_d}/smoke.o
        COMMAND ${Python3_EXECUTABLE} ${_py} mkelf ${_d}/smoke.o ${_d}/smoke.elf
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/smoke/smoke.S ${_py}
        COMMENT "ps2/tests: assembling the smoke program")
    add_custom_command(OUTPUT ${_d}/generated/smoke_units.cpp
        COMMAND ${Python3_EXECUTABLE} ${_py} gen ${WL_PS2_EERECOMP} ${_d}/smoke.elf ${_d}/generated
        DEPENDS ${_d}/smoke.elf ${_py} ${_eerecomp_dep}
        COMMENT "ps2/tests: recompiling the smoke program")
    wl_ps2_add_title(ps2_smoke_title GENERATED ${_d}/generated SOURCES ${_d}/generated/smoke_units.cpp
        RUNNER ps2_smoke_run)
    set(_emu "")
    if(CMAKE_CROSSCOMPILING_EMULATOR)
        set(_emu --emulator ${CMAKE_CROSSCOMPILING_EMULATOR})
    endif()
    add_test(NAME ps2_smoke
        COMMAND ${Python3_EXECUTABLE} ${_py} check $<TARGET_FILE:ps2_smoke_run> ${_d}/smoke.elf ${_emu})
    set_tests_properties(ps2_smoke PROPERTIES LABELS "unit;be;ps2")
else()
    message(STATUS "ps2/tests: no smoke test (needs clang with the MIPS target, ps2_eerecomp and wl_ps2rt)")
endif()

# the R5900 conformance suite (conformance/: generator, reference model, checker), host and ppc-be
add_subdirectory(conformance)
