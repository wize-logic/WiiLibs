# SPDX-License-Identifier: MIT
# wl_xbox_d3d8_guest: a recompiled title's calls into the replacement (guest.h), by its XDK version's
# conventions: arguments from the guest stack and registers, resources in guest memory as the Xbox lays them
# out, the inline state arrays brought into the device. Over the device (wl_xbox_d3d8) and the version
# tables (wl_xbox_d3d8_xdk) when they are built; the tests link their own stand-ins.
add_library(wl_xbox_d3d8_guest STATIC guest.c guest_res.c guest_dev.c guest_ltcg.c guest_sb.c)
wl_target_defaults(wl_xbox_d3d8_guest)
wl_gpu_path(wl_xbox_d3d8_guest)
target_link_libraries(wl_xbox_d3d8_guest PUBLIC wl_xboxrt wl_base)
foreach(dep wl_xbox_d3d8 wl_xbox_d3d8_xdk)
    if(TARGET ${dep})
        target_link_libraries(wl_xbox_d3d8_guest PUBLIC ${dep})
    endif()
endforeach()
add_library(WiiLibs::xbox_d3d8_guest ALIAS wl_xbox_d3d8_guest)
