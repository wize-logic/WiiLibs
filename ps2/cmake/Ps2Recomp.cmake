# SPDX-License-Identifier: MIT
# ps2-web-recomp in the build tree (ps2/recomp/SYNC.md): the vendored copy in ps2/recomp stays pristine,
# and WiiLibs' fixes are the patch files in ps2/recomp/patches/. At configure time this copies the
# vendored tree to <build>/ps2/recomp-src.tmp and applies the patches there in order with `git apply`
# (a patch that does not apply stops the configure), then moves into <build>/ps2/recomp-src only the
# files whose content changed, so a build after a patch changes recompiles what the patch touches (and
# what it touched before), not everything. It is redone when a vendored file or a patch changes (their
# hashes are the stamp), and CMake re-configures by itself when one does.
#
# After include(): WL_PS2_SRC is the patched copy, WL_PS2_PATCHES the patches applied (file names).

set(WL_PS2_VENDOR "${CMAKE_CURRENT_LIST_DIR}/../recomp")
get_filename_component(WL_PS2_VENDOR "${WL_PS2_VENDOR}" ABSOLUTE)
set(WL_PS2_SRC "${CMAKE_BINARY_DIR}/ps2/recomp-src")
if(CMAKE_VERSION VERSION_LESS 3.21)
    message(FATAL_ERROR "ps2/ needs CMake 3.21 or newer (or configure with -DWL_PS2=OFF)")
endif()

find_package(Git QUIET)
if(NOT GIT_FOUND)
    message(FATAL_ERROR "ps2/: git is needed to apply ps2/recomp/patches/ (or configure with -DWL_PS2=OFF)")
endif()

# wl_ps2_prepare_source(): the copy and the patches, redone only when the stamp changes
function(wl_ps2_prepare_source)
    file(GLOB_RECURSE vendored RELATIVE "${WL_PS2_VENDOR}" "${WL_PS2_VENDOR}/*")
    # WiiLibs' own files beside the vendored copy are not upstream's
    list(FILTER vendored EXCLUDE REGEX "^(patches/|UPSTREAM\\.json$|upstream_map\\.json$|SYNC\\.md$)")
    list(SORT vendored)
    file(GLOB patches "${WL_PS2_VENDOR}/patches/[0-9][0-9][0-9][0-9]-*.patch")
    list(SORT patches)
    # re-configure when a patch is added or removed (the glob), or a vendored file or a patch changes
    file(GLOB _watch CONFIGURE_DEPENDS "${WL_PS2_VENDOR}/patches/*.patch")
    set(stamp_text "")
    foreach(rel IN LISTS vendored)
        file(SHA256 "${WL_PS2_VENDOR}/${rel}" h)
        string(APPEND stamp_text "${rel} ${h}\n")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${WL_PS2_VENDOR}/${rel}")
    endforeach()
    set(names "")
    foreach(p IN LISTS patches)
        file(SHA256 "${p}" h)
        get_filename_component(n "${p}" NAME)
        string(APPEND stamp_text "patch ${n} ${h}\n")
        list(APPEND names "${n}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${p}")
    endforeach()
    string(SHA256 want "${stamp_text}")
    set(WL_PS2_PATCHES "${names}" PARENT_SCOPE)

    set(stamp "${CMAKE_BINARY_DIR}/ps2/recomp-src.stamp")
    if(EXISTS "${stamp}" AND IS_DIRECTORY "${WL_PS2_SRC}")
        file(READ "${stamp}" have)
        string(STRIP "${have}" have)
        if(have STREQUAL want)
            return()
        endif()
    endif()
    file(REMOVE "${stamp}")

    set(tmp "${WL_PS2_SRC}.tmp")
    file(REMOVE_RECURSE "${tmp}")
    file(MAKE_DIRECTORY "${tmp}")
    foreach(rel IN LISTS vendored)
        get_filename_component(d "${rel}" DIRECTORY)
        file(COPY "${WL_PS2_VENDOR}/${rel}" DESTINATION "${tmp}/${d}")
    endforeach()
    # GIT_CEILING_DIRECTORIES keeps git from finding the enclosing WiiLibs checkout (a build tree inside
    # it), so `git apply` takes the patch's paths relative to the copy
    get_filename_component(ceiling "${tmp}" DIRECTORY)
    foreach(p IN LISTS patches)
        get_filename_component(n "${p}" NAME)
        execute_process(
            COMMAND ${CMAKE_COMMAND} -E env "GIT_CEILING_DIRECTORIES=${ceiling}"
                    "${GIT_EXECUTABLE}" apply --whitespace=nowarn "${p}"
            WORKING_DIRECTORY "${tmp}"
            RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
        if(NOT rc EQUAL 0)
            file(REMOVE_RECURSE "${tmp}")
            message(FATAL_ERROR "ps2/: patch ${n} does not apply to the vendored ps2-web-recomp "
                "(ps2/recomp/SYNC.md: rebase it with ps2/tools/ps2recomp_sync.py patch-repo):\n${err}${out}")
        endif()
    endforeach()

    # the patched tree into place: changed files only (unchanged ones keep their times), stale ones out
    file(GLOB_RECURSE now RELATIVE "${tmp}" "${tmp}/*")
    file(GLOB_RECURSE old RELATIVE "${WL_PS2_SRC}" "${WL_PS2_SRC}/*")
    foreach(rel IN LISTS old)
        if(NOT rel IN_LIST now)
            file(REMOVE "${WL_PS2_SRC}/${rel}")
        endif()
    endforeach()
    foreach(rel IN LISTS now)
        get_filename_component(d "${WL_PS2_SRC}/${rel}" DIRECTORY)
        file(MAKE_DIRECTORY "${d}")
        file(COPY_FILE "${tmp}/${rel}" "${WL_PS2_SRC}/${rel}" ONLY_IF_DIFFERENT)
    endforeach()
    file(REMOVE_RECURSE "${tmp}")
    file(WRITE "${stamp}" "${want}\n")
    list(LENGTH patches np)
    message(STATUS "ps2/: ps2-web-recomp copied to ${WL_PS2_SRC}, ${np} patch(es) applied")
endfunction()

wl_ps2_prepare_source()

# wl_ps2_runtime_sources(<out>): every .cpp under runtime/src but the wgpu GPU renderer (gs/gpu/), so a
# patch that adds a runtime file needs no change here
function(wl_ps2_runtime_sources out)
    file(GLOB_RECURSE srcs "${WL_PS2_SRC}/runtime/src/*.cpp")
    list(FILTER srcs EXCLUDE REGEX "/runtime/src/gs/gpu/")
    list(SORT srcs)
    set(${out} "${srcs}" PARENT_SCOPE)
endfunction()
