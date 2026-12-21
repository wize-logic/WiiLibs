# SPDX-License-Identifier: MIT
# xbox/d3d8's tests: tests/xdk (the version tables and the tool), tests/device (the device drawn with
# wl/gxsoft), tests/guest (the guest calls, each version's conventions), tests/conformance (one scene per
# XDK version through the whole path), tests/separation (the replacement and the translation path kept apart,
# checked on the built libraries).
foreach(part xdk device guest conformance separation)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${part}/CMakeLists.txt)
        add_subdirectory(${part})
    endif()
endforeach()
