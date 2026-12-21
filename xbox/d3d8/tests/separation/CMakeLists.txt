# SPDX-License-Identifier: MIT
# The replacement path and the translation path kept apart (check_separation.py), on the built libraries: the
# replacement uses only xbox/gpu's converters and nothing of its NV2A model, the translation path nothing of the
# replacement, the runtime only the boot hook's weak references. Host only (the build machine's nm reads the
# host's objects; the rules are the same on every target).
if(NOT WL_PLATFORM STREQUAL "host" OR NOT CMAKE_NM)
    return()
endif()
find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_FOUND OR NOT TARGET wl_xbox_d3d8 OR NOT TARGET wl_xbox_d3d8_guest OR NOT TARGET wl_xbox_gx)
    return()
endif()
add_test(NAME d3d8_separation
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/check_separation.py --nm ${CMAKE_NM}
        --converters $<TARGET_FILE:wl_xbox> --model-gx $<TARGET_FILE:wl_xbox_gx>
        --replacement $<TARGET_FILE:wl_xbox_d3d8> $<TARGET_FILE:wl_xbox_d3d8_guest> $<TARGET_FILE:wl_xbox_d3d8_xdk>
        --runtime $<TARGET_FILE:wl_xboxrt> $<TARGET_FILE:wl_xboxrt_boot>)
set_tests_properties(d3d8_separation PROPERTIES LABELS unit)
# the check itself against synthetic archives: each rule's break named
add_test(NAME test_check_separation
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_check_separation.py ${CMAKE_C_COMPILER} ${CMAKE_AR} ${CMAKE_NM})
set_tests_properties(test_check_separation PROPERTIES LABELS unit)
