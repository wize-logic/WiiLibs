# SPDX-License-Identifier: MIT
# The R5900 conformance suite (the scripts' docstrings describe it): a synthetic MIPS program (gen_suite.py, assembled by
# clang for mipsel), recompiled by ps2_eerecomp, run by upstream's headless runner on this build's
# target (x86 host, or ppc-be under qemu-ppc), and checked slot by slot against an independent Python
# model of the EE (r5900_model.py) by check_suite.py.
#   ps2_conformance   the test; known_<platform>.txt lists slots known to fail on that platform (a listed
#                     slot that passes is reported as FIXED, so the list can shrink)
# On ppc-be the run's results are also compared with a host build's (build/host), when it has run.
find_package(Python3 COMPONENTS Interpreter)
find_program(WL_PS2_MIPS_CLANG NAMES clang clang-18 clang-19 clang-20 NO_CMAKE_FIND_ROOT_PATH
    DOC "a clang that assembles mipsel (the conformance program)")
# ps2/CMakeLists.txt's variables stay in its scope: its targets and the patched copy's place are global
if(NOT WL_PS2_SRC)
    set(WL_PS2_SRC ${CMAKE_BINARY_DIR}/ps2/recomp-src)
endif()
if(TARGET ps2_eerecomp AND WL_PLATFORM STREQUAL "host")
    set(WL_PS2_EERECOMP $<TARGET_FILE:ps2_eerecomp>)
    set(WL_PS2_VURECOMP $<TARGET_FILE:ps2_vurecomp>)
elseif(NOT WL_PS2_EERECOMP)
    # a cross build (its ps2_eerecomp is for the target): a host build's recompilers, as ps2/ finds them
    find_program(WL_PS2_EERECOMP ps2_eerecomp NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH
        HINTS ${WL_PS2_HOST_TOOLS} ${PROJECT_SOURCE_DIR}/build/host/ps2 ${PROJECT_SOURCE_DIR}/build/rel/ps2)
    find_program(WL_PS2_VURECOMP ps2_vurecomp NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH
        HINTS ${WL_PS2_HOST_TOOLS} ${PROJECT_SOURCE_DIR}/build/host/ps2 ${PROJECT_SOURCE_DIR}/build/rel/ps2)
endif()
if(NOT Python3_FOUND OR NOT WL_PS2_MIPS_CLANG OR NOT WL_PS2_EERECOMP OR NOT WL_PS2_VURECOMP OR NOT TARGET wl_ps2rt)
    message(STATUS "ps2/tests/conformance: skipped (needs Python 3, clang, the recompilers and the runtime)")
    return()
endif()

set(here ${CMAKE_CURRENT_SOURCE_DIR})
set(gen ${CMAKE_CURRENT_BINARY_DIR}/gen)
set(tool_deps)
if(TARGET ps2_eerecomp AND WL_PLATFORM STREQUAL "host")
    set(tool_deps ps2_eerecomp ps2_vurecomp)
else()
    # a cross build: the host build's recompilers as files, so a newer one (a patch that changes what eerecomp
    # writes) regenerates the suite here too
    set(tool_deps ${WL_PS2_EERECOMP} ${WL_PS2_VURECOMP})
endif()
add_custom_command(
    OUTPUT ${gen}/suite.elf ${gen}/slots.json ${gen}/suite_all.cpp
    COMMAND ${Python3_EXECUTABLE} ${here}/gen_suite.py --out ${gen} --clang ${WL_PS2_MIPS_CLANG}
            --eerecomp ${WL_PS2_EERECOMP} --vurecomp ${WL_PS2_VURECOMP}
    DEPENDS ${here}/gen_suite.py ${tool_deps}
    COMMENT "ps2 conformance: writing, assembling and recompiling the R5900 test program"
    VERBATIM)
add_library(ps2_conformance_title STATIC ${gen}/suite_all.cpp)
target_include_directories(ps2_conformance_title PRIVATE ${gen}/cpp)
target_link_libraries(ps2_conformance_title PUBLIC wl_ps2rt)
target_compile_options(ps2_conformance_title PRIVATE -Wno-unused-label -Wno-unused-variable)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(ps2_conformance_title PRIVATE -Wno-attributes)  # [[clang::musttail]]
endif()
set_target_properties(ps2_conformance_title PROPERTIES CXX_EXTENSIONS OFF)
add_executable(ps2_conformance_run ${WL_PS2_SRC}/host/main.cpp)
target_link_libraries(ps2_conformance_run PRIVATE ps2_conformance_title wl_ps2rt)
set_target_properties(ps2_conformance_run PROPERTIES CXX_EXTENSIONS OFF)
if(WL_PLATFORM STREQUAL "ppc-be")
    # 32-bit PowerPC has no 8-byte atomics: the runtime's 64-bit atomic loads come from libatomic
    target_link_libraries(ps2_conformance_run PRIVATE atomic)
endif()

set(check ${Python3_EXECUTABLE} ${here}/check_suite.py --elf ${gen}/suite.elf --slots ${gen}/slots.json
    --runner $<TARGET_FILE:ps2_conformance_run> --dump ${CMAKE_CURRENT_BINARY_DIR}/run.dump
    --expect-fail ${here}/known_${WL_PLATFORM}.txt --quiet --timeout 240)
if(CMAKE_CROSSCOMPILING_EMULATOR)
    list(GET CMAKE_CROSSCOMPILING_EMULATOR 0 emulator)
    list(APPEND check --emulator ${emulator})
endif()
if(NOT WL_PLATFORM STREQUAL "host")
    # the host build's results, when it has run: x86 and ppc-be must store the same bytes
    set(host_slots ${PROJECT_SOURCE_DIR}/build/host/ps2/tests/conformance/run.slots)
    list(APPEND check --other-if-present ${host_slots})
endif()
add_test(NAME ps2_conformance COMMAND ${check})
set_tests_properties(ps2_conformance PROPERTIES TIMEOUT 600 LABELS ps2)
