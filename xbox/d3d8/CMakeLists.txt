# SPDX-License-Identifier: MIT
# xbox/d3d8: Direct3D 8 replaced and drawn on GX (README.md here), apart from the translation path
# (xbox/gpu). Three libraries:
#   wl_xbox_d3d8_xdk    xdk/: what differs between XDK versions, one table per version (generated)
#   wl_xbox_d3d8        device/: the device on GX, the same for every version
#   wl_xbox_d3d8_guest  guest/: the recompiled title's calls into the device, by its version's conventions
# Their tests are tests/<part>/ here, added by xbox/tests (after the top level's include(CTest), so ctest
# sees them).
foreach(part xdk device guest)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${part}/CMakeLists.txt)
        add_subdirectory(${part})
    endif()
endforeach()
