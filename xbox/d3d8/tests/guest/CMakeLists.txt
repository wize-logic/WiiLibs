# SPDX-License-Identifier: MIT
# The guest calls (wl_xbox_d3d8_guest) against a recording stand-in for the device and hand-made version
# tables (3911, 4627, 5849): each convention's arguments and pops, Simple's methods, the inline arrays, the
# resource headers' layout. Guest memory is the runtime's (the host's reservation).
if(NOT TARGET wl_xbox_d3d8_guest)
    return()
endif()
set(srcs test_guest.c test_xdk_tables.c test_device_stub.c)
if(NOT TARGET wl_xbox_d3d8_xdk)
    list(APPEND srcs test_xdk_stub.c) # (the two symbols the guest library takes from the xdk library)
endif()
wl_add_test(test_d3d8_guest SOURCES ${srcs} LIBS wl_xbox_d3d8_guest LABELS unit be)

# What the guest glue costs a call, counted under qemu (tools/qemu_icount.py --per): bench_d3d8_glue <iterations>
# <simple|rs|tss|complex|tex|sync|mix> [same], over the real device on wl/gxsoft (the 3911 table, the conformance
# scenes' set-up).
if(NOT WL_PLATFORM STREQUAL "wii" AND TARGET wl_xbox_d3d8 AND TARGET wl_xbox_d3d8_xdk AND TARGET wl_gxsoft)
    add_executable(bench_d3d8_glue bench_d3d8_glue.c)
    wl_target_defaults(bench_d3d8_glue)
    target_link_libraries(bench_d3d8_glue PRIVATE wl_xbox_d3d8_guest wl_xbox_d3d8 wl_xbox_d3d8_xdk wl_gxsoft)
    foreach(mode simple rs tss complex tex sync mix ps vsc vdata)
        add_test(NAME bench_d3d8_glue_${mode} COMMAND bench_d3d8_glue 64 ${mode})
        set_tests_properties(bench_d3d8_glue_${mode} PROPERTIES LABELS "unit;be")
    endforeach()
endif()
