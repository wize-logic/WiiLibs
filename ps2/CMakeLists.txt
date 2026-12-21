# SPDX-License-Identifier: MIT
# The PlayStation 2 side of WiiLibs (README.md here): ps2-web-recomp's static recompiler and runtime,
# vendored pristine in ps2/recomp with WiiLibs' patches applied in the build tree (cmake/Ps2Recomp.cmake),
# built as:
#   ps2_eerecomp, ps2_vurecomp  the EE and VU1 recompilers (host tools: host builds only; a cross build
#                               finds them in a host build, WL_PS2_HOST_TOOLS)
#   wl_ps2rt                    the runtime with the software GS (no wgpu): host and ppc-be; on the Wii
#                               only with WL_PS2_WII
#   a title (cmake/Ps2Title.cmake): wl_ps2_add_title(), or WL_PS2_GENERATED=<eerecomp's folder> here
#                               for one named ps2title with its headless runner ps2run
include(${CMAKE_CURRENT_LIST_DIR}/cmake/Ps2Recomp.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/cmake/Ps2Title.cmake)

if(NOT WL_PLATFORM STREQUAL "wii")
    add_executable(ps2_eerecomp
        ${WL_PS2_SRC}/recomp/main.cpp
        ${WL_PS2_SRC}/recomp/r5900.cpp
        ${WL_PS2_SRC}/recomp/elf.cpp
        ${WL_PS2_SRC}/recomp/analysis.cpp
        ${WL_PS2_SRC}/recomp/codegen.cpp
        ${WL_PS2_SRC}/recomp/snr2.cpp)
    target_compile_options(ps2_eerecomp PRIVATE -Wall -Wextra)
    add_executable(ps2_vurecomp ${WL_PS2_SRC}/recomp/vurecomp.cpp)
    target_include_directories(ps2_vurecomp PRIVATE ${WL_PS2_SRC}/runtime/include)
    target_compile_options(ps2_vurecomp PRIVATE -Wall -Wextra)
    set_target_properties(ps2_eerecomp ps2_vurecomp PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
endif()

# the recompilers that run on the build machine: this build's on the host, a host build's otherwise
if(WL_PLATFORM STREQUAL "host")
    set(WL_PS2_EERECOMP $<TARGET_FILE:ps2_eerecomp>)
    set(WL_PS2_VURECOMP $<TARGET_FILE:ps2_vurecomp>)
    set(WL_PS2_HAVE_TOOLS ON)
else()
    set(WL_PS2_HOST_TOOLS "" CACHE PATH
        "A host build's ps2/ folder (ps2_eerecomp, ps2_vurecomp); empty looks in build/host and build/rel")
    find_program(WL_PS2_EERECOMP_EXE ps2_eerecomp NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH
        HINTS ${WL_PS2_HOST_TOOLS} ${PROJECT_SOURCE_DIR}/build/host/ps2 ${PROJECT_SOURCE_DIR}/build/rel/ps2)
    find_program(WL_PS2_VURECOMP_EXE ps2_vurecomp NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH
        HINTS ${WL_PS2_HOST_TOOLS} ${PROJECT_SOURCE_DIR}/build/host/ps2 ${PROJECT_SOURCE_DIR}/build/rel/ps2)
    if(WL_PS2_EERECOMP_EXE AND WL_PS2_VURECOMP_EXE)
        set(WL_PS2_EERECOMP ${WL_PS2_EERECOMP_EXE})
        set(WL_PS2_VURECOMP ${WL_PS2_VURECOMP_EXE})
        set(WL_PS2_HAVE_TOOLS ON)
    else()
        set(WL_PS2_HAVE_TOOLS OFF)
        message(STATUS "ps2/: no host build's ps2_eerecomp (WL_PS2_HOST_TOOLS): steps that recompile are skipped")
    endif()
endif()

# The runtime. Its sources are every .cpp under runtime/src but the wgpu renderer (Ps2Recomp.cmake).
if(NOT WL_PLATFORM STREQUAL "wii" OR WL_PS2_WII)
    wl_ps2_runtime_sources(_wl_ps2rt_srcs)
    add_library(wl_ps2rt STATIC ${_wl_ps2rt_srcs})
    target_include_directories(wl_ps2rt PUBLIC ${WL_PS2_SRC}/runtime/include)
    target_compile_options(wl_ps2rt PRIVATE -Wall -Wextra)
    target_compile_features(wl_ps2rt PUBLIC cxx_std_20)
    set_target_properties(wl_ps2rt PROPERTIES CXX_EXTENSIONS OFF)
    if(NOT WL_PLATFORM STREQUAL "wii")
        find_package(Threads REQUIRED)
        target_link_libraries(wl_ps2rt PUBLIC Threads::Threads)
    endif()
    # 64-bit std::atomic (the GS queue's) is a libatomic call on 32-bit PowerPC
    if(WL_PLATFORM STREQUAL "ppc-be")
        target_link_libraries(wl_ps2rt PUBLIC atomic)
    endif()
    set(WL_PS2_HAVE_RUNTIME ON)
else()
    set(WL_PS2_HAVE_RUNTIME OFF)
endif()

# the Wii's pieces (host/: the DOL's main, the disc reader, the video), when they exist
# testing on before host/ (its modules' tests are beside them; the top level's include(CTest) comes after ps2/)
if(WL_BUILD_TESTS AND NOT WL_PLATFORM STREQUAL "wii")
    enable_testing()
endif()
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/host/CMakeLists.txt)
    add_subdirectory(host)
endif()
# the disc reader (host/disc: wl_ps2_disc), when host/CMakeLists.txt did not add it
if(NOT TARGET wl_ps2_disc AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/host/disc/CMakeLists.txt)
    add_subdirectory(host/disc)
endif()
# the picture on the Wii's screen (host/video: wl_ps2_video), when host/CMakeLists.txt did not add it
if(NOT TARGET wl_ps2_video AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/host/video/CMakeLists.txt)
    add_subdirectory(host/video)
endif()
if(WL_BUILD_TESTS AND NOT WL_PLATFORM STREQUAL "wii")
    include(${CMAKE_CURRENT_SOURCE_DIR}/host/video/tests/register.cmake OPTIONAL)
    include(${CMAKE_CURRENT_SOURCE_DIR}/tests/gs/register.cmake OPTIONAL)
    include(${CMAKE_CURRENT_SOURCE_DIR}/tests/state/register.cmake OPTIONAL)
endif()

# for ps2/tests and title projects (wl_ps2_add_title is called from other directories)
foreach(v WL_PS2_SRC WL_PS2_EERECOMP WL_PS2_VURECOMP WL_PS2_HAVE_TOOLS WL_PS2_HAVE_RUNTIME)
    set(${v} "${${v}}" CACHE INTERNAL "ps2/: set by ps2/CMakeLists.txt")
endforeach()

# one title from a generated folder, configured into this build (ps2/tools/ps2_recomp.py does this)
set(WL_PS2_GENERATED "" CACHE PATH "eerecomp's output folder for one title: builds ps2title and ps2run")
if(WL_PS2_GENERATED AND WL_PS2_HAVE_RUNTIME)
    wl_ps2_add_title(ps2title GENERATED ${WL_PS2_GENERATED} RUNNER ps2run)
endif()
