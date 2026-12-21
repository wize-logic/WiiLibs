# SPDX-License-Identifier: MIT
# Writes OUT, a header defining WL_NV2A_BUILD_ID (nv2a_capture.h's wl_nv2a_build_id): the commit of the
# checkout SRC (its short hash, "-dirty" when tracked files differ from it; "unknown" without one). Run at
# each build (xbox/gpu/CMakeLists.txt); the header is written only when its text changes, so an unchanged
# commit compiles nothing again.
#   cmake -DSRC=<WiiLibs> -DOUT=<header> -P build_id.cmake
set(id "unknown")
find_program(WL_GIT_PROGRAM git)
if(WL_GIT_PROGRAM)
    execute_process(COMMAND "${WL_GIT_PROGRAM}" -C "${SRC}" rev-parse --short=10 HEAD
                    OUTPUT_VARIABLE head RESULT_VARIABLE rc OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(rc EQUAL 0 AND NOT head STREQUAL "")
        set(id "${head}")
        execute_process(COMMAND "${WL_GIT_PROGRAM}" -C "${SRC}" diff --quiet HEAD --
                        RESULT_VARIABLE dirty OUTPUT_QUIET ERROR_QUIET)
        if(NOT dirty EQUAL 0)
            string(APPEND id "-dirty")
        endif()
    endif()
endif()
set(text "// made by xbox/gpu/build_id.cmake\n#define WL_NV2A_BUILD_ID \"${id}\"\n")
set(old "")
if(EXISTS "${OUT}")
    file(READ "${OUT}" old)
endif()
if(NOT old STREQUAL text)
    file(WRITE "${OUT}" "${text}")
endif()
