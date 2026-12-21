# SPDX-License-Identifier: MIT
# ps2/host/wii: the Wii's runner for a recompiled PS2 title (README.md).
#   wl_ps2_runner_text  the options file, SYSTEM.CNF and the controllers' map: portable C, tested on
#                       the host and ppc-be (tests/test_ps2_wii_runner.c)
#   wl_ps2_wii_title()  on the Wii, a title's DOL: main_wii.cpp, the guest's memories in MEM2,
#                       stdout and stderr into the log, over the runtime and the title's generated code;
#                       on the host and ppc-be the same runner as a program, for checking its start

add_library(wl_ps2_runner_text STATIC runner_text.c pad_map.c)
wl_target_defaults(wl_ps2_runner_text)
target_link_libraries(wl_ps2_runner_text PUBLIC wl_platform)

if(WL_BUILD_TESTS AND NOT WL_PLATFORM STREQUAL "wii")
    wl_add_test(test_ps2_wii_runner SOURCES tests/test_ps2_wii_runner.c LIBS wl_ps2_runner_text LABELS unit be)
endif()

# wl_ps2_memcard: a memory card in its file behind a cache of erase blocks (memcard_file.h), portable C;
# wl_ps2_memcard_source: it as the runtime's card (patch 0084's ps2::set_memcard_opener).
add_library(wl_ps2_memcard STATIC memcard_file.c)
wl_target_defaults(wl_ps2_memcard)
target_link_libraries(wl_ps2_memcard PUBLIC wl_base wl_platform)
if(WL_BUILD_TESTS AND NOT WL_PLATFORM STREQUAL "wii")
    # a synthetic card under the host's sd:/ (a temporary folder): format, write, read back, reopen
    wl_add_test(test_ps2_memcard SOURCES tests/test_ps2_memcard.c LIBS wl_ps2_memcard LABELS unit be)
endif()

include(CheckLanguage)
check_language(CXX)
if(NOT CMAKE_CXX_COMPILER)
    message(STATUS "ps2/host/wii: no C++ compiler, no runner")
    return()
endif()
enable_language(CXX)

if(TARGET wl_ps2rt)
    add_library(wl_ps2_memcard_source STATIC memcard_source.cpp)
    target_include_directories(wl_ps2_memcard_source PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}>)
    target_compile_options(wl_ps2_memcard_source PRIVATE -Wall -Wextra)
    target_link_libraries(wl_ps2_memcard_source PUBLIC wl_ps2_memcard wl_ps2rt)
    if(WL_BUILD_TESTS AND NOT WL_PLATFORM STREQUAL "wii")
        add_executable(test_ps2_memcard_source tests/test_ps2_memcard_source.cpp)
        target_compile_options(test_ps2_memcard_source PRIVATE -Wall -Wextra)
        target_link_libraries(test_ps2_memcard_source PRIVATE wl_ps2_memcard_source)
        add_test(NAME test_ps2_memcard_source COMMAND test_ps2_memcard_source)
        set_tests_properties(test_ps2_memcard_source PROPERTIES LABELS "unit;be")
        # patch 0140's time per component on a hand-moved clock, and the runner's `parts` line
        add_executable(test_ps2_profile_parts profile_parts_test.cpp profile_parts.cpp)
        target_include_directories(test_ps2_profile_parts PRIVATE ${PROJECT_SOURCE_DIR})
        target_compile_options(test_ps2_profile_parts PRIVATE -Wall -Wextra)
        target_link_libraries(test_ps2_profile_parts PRIVATE wl_ps2rt wl_platform)
        add_test(NAME test_ps2_profile_parts COMMAND test_ps2_profile_parts)
        set_tests_properties(test_ps2_profile_parts PROPERTIES LABELS "unit;be")
    endif()
endif()

# The runtime (ps2/CMakeLists.txt's wl_ps2rt, from ps2/recomp with its patches) on the Wii: the
# guest's memories placed by this runner (PS2_GUEST_MEMORY_EXTERNAL, patch 0080: guest_mem_wii.c
# defines them) and one thread (PS2_SINGLE_THREAD, patch 0082: no thread_local, no render or VU
# thread). A Wii program that links wl_ps2rt links wl_ps2_wii too.
if(WL_PLATFORM STREQUAL "wii" AND TARGET wl_ps2rt)
    target_compile_definitions(wl_ps2rt PUBLIC PS2_GUEST_MEMORY_EXTERNAL PS2_SINGLE_THREAD)
endif()
# The title's folder on the SD card (sd:/ps2/<name>) for the DOL ps2/CMakeLists.txt makes of
# WL_PS2_GENERATED.
set(WL_PS2_TITLE "title" CACHE STRING "ps2/host/wii: the title's folder name on the SD card (sd:/ps2/<name>)")

# The disc's reader and the video: ps2/host/disc's and ps2/host/video's libraries, or this folder's
# stubs while those have not landed (stub/: delete it then).
set(_ps2_wii_stubs)
if(NOT TARGET wl_ps2_disc)
    list(APPEND _ps2_wii_stubs stub/disc_stub.c)
endif()
if(NOT TARGET wl_ps2_video)
    list(APPEND _ps2_wii_stubs stub/video_stub.c)
endif()
set(_ps2_wii_sources ${_ps2_wii_stubs})
if(WL_PLATFORM STREQUAL "wii")
    list(APPEND _ps2_wii_sources guest_mem_wii.c stdio_log_wii.c)
endif()
# (on the host, with the real disc and video, nothing of its own: an interface library then)
if(_ps2_wii_sources)
    add_library(wl_ps2_wii STATIC ${_ps2_wii_sources})
    wl_target_defaults(wl_ps2_wii)
    set(_ps2_wii_use PUBLIC)
else()
    add_library(wl_ps2_wii INTERFACE)
    set(_ps2_wii_use INTERFACE)
endif()
target_link_libraries(wl_ps2_wii ${_ps2_wii_use} wl_ps2_runner_text wl_platform)
foreach(lib wl_ps2_disc wl_ps2_video wl_ps2_memcard_source wl_ps2_audio)
    if(TARGET ${lib})
        target_link_libraries(wl_ps2_wii ${_ps2_wii_use} ${lib})
    endif()
endforeach()
if(_ps2_wii_stubs)
    target_include_directories(wl_ps2_wii ${_ps2_wii_use} $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/stub>)
    message(STATUS "ps2/host/wii: STUB disc reader or video (${_ps2_wii_stubs})")
endif()

# wl_ps2_wii_title(<name> <library> [TITLE <folder>])
# The runner for the title library <library> (cmake/Ps2Title.cmake's wl_ps2_add_title calls this on
# the Wii): the program <name>_wii, main_wii.cpp with WL_PS2_TITLE_NAME=<folder> (sd:/ps2/<folder>;
# WL_PS2_TITLE by default) over <library>, wl_ps2rt and wl_platform; on the Wii its .dol and a link
# map. On the host and ppc-be (called from a title project) the same runner as a program, its first
# argument the folder that stands for the SD card.
function(wl_ps2_wii_title name library)
    cmake_parse_arguments(A "" "TITLE" "" ${ARGN})
    if(A_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "wl_ps2_wii_title(${name} ${library}): unexpected ${A_UNPARSED_ARGUMENTS}")
    endif()
    set(title ${WL_PS2_TITLE})
    if(A_TITLE)
        set(title ${A_TITLE})
    endif()
    if(NOT title MATCHES "^[A-Za-z0-9_.-]+$")
        message(FATAL_ERROR "wl_ps2_wii_title(${name}): the title folder \"${title}\" is not a plain folder name")
    endif()
    if(NOT TARGET wl_ps2rt OR NOT TARGET ${library})
        message(FATAL_ERROR "wl_ps2_wii_title(${name}): needs wl_ps2rt (on the Wii: WL_PS2_WII) and ${library}")
    endif()
    set(target ${name}_wii)
    add_executable(${target} ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/main_wii.cpp ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/profile_parts.cpp)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wshadow -Wundef)
    if(WL_WERROR)
        target_compile_options(${target} PRIVATE -Werror)
    endif()
    target_compile_definitions(${target} PRIVATE "WL_PS2_TITLE_NAME=\"${title}\"")
    target_link_libraries(${target} PRIVATE wl_ps2_wii ${library} wl_ps2rt)
    if(WL_PLATFORM STREQUAL "wii")
        target_link_options(${target} PRIVATE "LINKER:-Map=$<TARGET_FILE:${target}>.map")
        ogc_create_dol(${target})
    endif()
endfunction()
