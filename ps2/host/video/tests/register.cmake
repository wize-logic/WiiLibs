# SPDX-License-Identifier: MIT
# Registers ps2/host/video's tests with ctest (labels unit, be, ps2). Included by ps2/tests/CMakeLists.txt,
# after the top level's include(CTest); the executable is ps2/host/video/CMakeLists.txt's.
if(TARGET test_ps2_video)
    add_test(NAME test_ps2_video COMMAND test_ps2_video)
    set_tests_properties(test_ps2_video PROPERTIES LABELS "unit;be;ps2")
endif()
