# SPDX-License-Identifier: MIT
# ps2/host: what runs a recompiled PS2 title on a console. disc/ (the disc image's reader) and
# video/ (the frames on GX) belong to their own modules and are added when they are there; wii/ is
# the Wii's runner (its main, the guest's memories in MEM2, the log, the controllers).
foreach(dir disc video audio)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${dir}/CMakeLists.txt)
        add_subdirectory(${dir})
    endif()
endforeach()
add_subdirectory(wii)
