# SPDX-License-Identifier: MIT
# wl_xboxrt: the runtime a recompiled Xbox title runs on: guest memory (the Wii's page table, a
# PROT_NONE reservation on the host and ppc-be), device faults and their decoders, the XBE loader,
# the register file the generated code reads, guest threads under one guest lock, interrupts and
# the vertical blank, the kernel thunk dispatcher, crash reports. The kernel itself is wl_xboxkrnl;
# the boot code that joins them is wl_xboxrt_boot (and wl_xboxrt_main, a default main).
add_library(wl_xboxrt STATIC
    mem.c frame_loan.c frame_lend.c paging.c page_census.c page_pack.c mmio.c ppc_decode.c x86_decode.c regs.c thread.c irq.c thunk.c crash.c xbe.c devices.c gpu_stub.c fpstate.c
    pad.c input.c usb_ohci.c usb_xid.c play.c play_switch.c shotkey.c shotstream.c flightvideo.c bench.c runopts.c fps.c fpest.c gxfifo.c setup.c lockstep.c detmath.c)
# detmath.c (the recompiled code's transcendentals, detmath.h): the same bits on every host, so no multiply and add
# fused into one rounding (GCC fuses them on PowerPC by default, and on an x86 with FMA). WL_XBOX_DETMATH_NEWLIB (x86
# hosts with FMA, a diagnostic): fused as devkitPPC's newlib is built, so a host run gives the bits of a Wii build
# before 2026-10-30 (its sin, cos, tan, atan2 and log2 were newlib's), for a lockstep compare with an older console run.
option(WL_XBOX_DETMATH_NEWLIB "detmath.c fused as newlib (x86-64 hosts with FMA): an older Wii build's transcendentals" OFF)
if(WL_XBOX_DETMATH_NEWLIB AND NOT WL_PLATFORM STREQUAL "wii")
    set_source_files_properties(detmath.c PROPERTIES COMPILE_OPTIONS "-mfma;-ffp-contract=fast")
else()
    set_source_files_properties(detmath.c PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endif()
wl_target_defaults(wl_xboxrt)
wl_gpu_path(wl_xboxrt)
target_link_libraries(wl_xboxrt PUBLIC wl_platform wl_base)
# the lean build (lean.h): a DOL for the frame rate alone; PUBLIC, so the boot code and the title see it too
if(WL_XB_LEAN)
    target_compile_definitions(wl_xboxrt PUBLIC WL_XB_LEAN=1)
endif()
if(WL_PLATFORM STREQUAL "wii")
    target_sources(wl_xboxrt PRIVATE mem_wii.c dsi_wii.c)
else()
    target_sources(wl_xboxrt PRIVATE mem_posix.c fault_posix.c)
endif()
# xbox/gpu's NV2A model, when it is there, behind the GPU interface (devices.h)
if(EXISTS ${PROJECT_SOURCE_DIR}/xbox/gpu/nv2a.h AND TARGET wl_xbox AND TARGET wl_xbox_gx)
    target_sources(wl_xboxrt PRIVATE nv2a_adapter.c fpselftest.c)
    target_compile_definitions(wl_xboxrt PRIVATE WL_XBRT_HAVE_NV2A=1)
    target_link_libraries(wl_xboxrt PUBLIC wl_xbox wl_xbox_gx)
endif()
# the play harness's screenshots on the host: wl/gxsoft draws a frame, wl/gxtex writes the PNG
if(TARGET wl_gxsoft AND TARGET wl_gxtex)
    target_compile_definitions(wl_xboxrt PRIVATE WL_XBRT_HAVE_GXSOFT=1)
    target_link_libraries(wl_xboxrt PUBLIC wl_gxsoft wl_gxtex)
endif()
# xbox/apu's APU and AC'97 models, when they are there, as the audio devices (devices.h)
if(TARGET wl_xboxapu)
    target_sources(wl_xboxrt PRIVATE audio.c)
    target_compile_definitions(wl_xboxrt PRIVATE WL_XBRT_HAVE_APU=1)
    target_link_libraries(wl_xboxrt PUBLIC wl_xboxapu)
endif()
add_library(WiiLibs::xboxrt ALIAS wl_xboxrt)

# The boot code (boot.h) joins the runtime to the kernel; wl_xboxrt_main is a main over it.
add_library(wl_xboxrt_boot STATIC boot.c)
wl_target_defaults(wl_xboxrt_boot)
target_link_libraries(wl_xboxrt_boot PUBLIC wl_xboxrt wl_xboxkrnl wl_platform)
if(NOT WL_PLATFORM STREQUAL "wii")
    target_sources(wl_xboxrt_boot PRIVATE hdd_lock_posix.c) # one run at a time on a hard disk's folder
endif()
add_library(WiiLibs::xboxrt_boot ALIAS wl_xboxrt_boot)
add_library(wl_xboxrt_main STATIC boot_main.c)
wl_target_defaults(wl_xboxrt_main)
target_link_libraries(wl_xboxrt_main PUBLIC wl_xboxrt_boot)
add_library(WiiLibs::xboxrt_main ALIAS wl_xboxrt_main)
