# SPDX-License-Identifier: MIT
# A recompiled PS2 title: eerecomp's generated folder (unit_*.cpp, table.cpp, units.hpp, and vurecomp's
# VU1 programs) becomes a title library linked to the runtime (wl_ps2rt), with
#   on the host and ppc-be: upstream's headless runner (host/main.cpp, no window), <RUNNER>;
#   on the Wii: a DOL, when the Wii host (ps2/host/wii) defines wl_ps2_wii_title(<name> <library>).
#
#   wl_ps2_add_title(<name> GENERATED <dir> [SOURCES <file>...] [RUNNER <exe name>])
#     <name>        the title library's target
#     GENERATED     the folder eerecomp (and vurecomp) wrote; globbed, re-globbed when files come or go
#     SOURCES       the units instead of the glob (files a build step writes: ps2/tests' smoke program)
#     RUNNER        the headless runner's target and file name (default <name>_run)
#
# A title project outside the repository adds WiiLibs (add_subdirectory(${WIILIBS_DIR} wiilibs)) and
# calls this; or WiiLibs is configured with -DWL_PS2_GENERATED=<dir> (a title named ps2title, runner ps2run).

function(wl_ps2_add_title name)
    cmake_parse_arguments(A "" "GENERATED;RUNNER" "SOURCES" ${ARGN})
    if(NOT A_GENERATED)
        message(FATAL_ERROR "wl_ps2_add_title(${name}): GENERATED <dir> is needed")
    endif()
    if(NOT TARGET wl_ps2rt)
        message(FATAL_ERROR "wl_ps2_add_title(${name}): no runtime on this platform (the Wii needs WL_PS2_WII)")
    endif()
    if(NOT A_RUNNER)
        set(A_RUNNER ${name}_run)
    endif()
    get_filename_component(gen "${A_GENERATED}" ABSOLUTE)
    if(A_SOURCES)
        set(units ${A_SOURCES})
    else()
        file(GLOB units CONFIGURE_DEPENDS "${gen}/*.cpp")
    endif()
    if(NOT units)
        message(FATAL_ERROR "wl_ps2_add_title(${name}): no .cpp in ${gen} (run eerecomp first)")
    endif()
    add_library(${name} STATIC ${units})
    target_include_directories(${name} PRIVATE "${gen}")
    target_link_libraries(${name} PUBLIC wl_ps2rt)
    target_compile_options(${name} PRIVATE -Wno-unused-label -Wno-unused-variable)
    # The generated code's own flags. On the Wii it must fit MEM1 with the runtime: -Os halves it against
    # -O3 (one Tekken 5 unit: 184 KB -O3, 171 KB -O2, 95 KB -Os), and it never throws (a guest thread
    # switch unwinds by returning; only save states throw, outside it), so no unwind tables either.
    if(WL_PLATFORM STREQUAL "wii")
        set(_ps2_title_flags_default "-Os;-fno-exceptions;-fno-asynchronous-unwind-tables;-fno-unwind-tables")
    else()
        set(_ps2_title_flags_default "")
    endif()
    set(WL_PS2_TITLE_FLAGS "${_ps2_title_flags_default}" CACHE STRING
        "ps2/: compile flags for a title's generated code (Wii default: -Os, no unwind tables)")
    target_compile_options(${name} PRIVATE ${WL_PS2_TITLE_FLAGS})
    set_target_properties(${name} PROPERTIES CXX_EXTENSIONS OFF)
    # vurecomp's VU1 programs (vu1_*.cpp, vu1_table.cpp registers them): the runtime runs a recorded program's
    # C++ and interprets the rest; PS2_VU_INTERPRET=1 (the Wii: switch file `vuinterp`) interprets them all.
    # Their flags come after the title's, so an -O level here wins.
    set(WL_PS2_VU_FLAGS "" CACHE STRING "ps2/: extra compile flags for a title's VU1 programs (after WL_PS2_TITLE_FLAGS)")
    set(vu_units ${units})
    list(FILTER vu_units INCLUDE REGEX "/vu1_[^/]*\\.cpp$")
    if(vu_units AND WL_PS2_VU_FLAGS)
        set_source_files_properties(${vu_units} PROPERTIES COMPILE_OPTIONS "${WL_PS2_VU_FLAGS}")
    endif()
    list(LENGTH vu_units vu_count)
    message(STATUS "wl_ps2_add_title(${name}): ${vu_count} VU1 program files")

    if(WL_PLATFORM STREQUAL "wii")
        if(COMMAND wl_ps2_wii_title)
            wl_ps2_wii_title(${name} ${name})
        else()
            message(STATUS "wl_ps2_add_title(${name}): no Wii host yet (ps2/host/wii), library only")
        endif()
        return()
    endif()

    # the headless runner: upstream's main without its SDL window; the sampling profiler where upstream
    # builds it (x86-64 Linux)
    add_executable(${A_RUNNER} ${WL_PS2_SRC}/host/main.cpp)
    target_link_libraries(${A_RUNNER} PRIVATE ${name} wl_ps2rt)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        target_sources(${A_RUNNER} PRIVATE ${WL_PS2_SRC}/host/profile.cpp)
        target_compile_definitions(${A_RUNNER} PRIVATE PS2_PROFILE)
    endif()
    set_target_properties(${A_RUNNER} PROPERTIES CXX_EXTENSIONS OFF)
endfunction()
