# SPDX-License-Identifier: MIT
if(NOT TARGET wl_xboxrt)
    return()
endif()
# Guest memory on the host / ppc-be backend, with the faults through the host's decoder.
wl_add_test(test_xboxrt_mem SOURCES test_xboxrt_mem.c LIBS wl_xboxrt LABELS unit be)
wl_add_test(test_xboxrt_mmio_mirror SOURCES test_xboxrt_mmio_mirror.c LIBS wl_xboxrt LABELS unit be)
# The deterministic clock (det_clock.h) against the count of nanoseconds it replaced.
wl_add_test(test_xboxrt_det_clock SOURCES test_xboxrt_det_clock.c LIBS wl_xboxrt LABELS unit be)
wl_add_test(test_xboxrt_detmath SOURCES test_xboxrt_detmath.c LIBS wl_xboxrt LABELS unit be)
wl_add_test(test_xboxrt_fpselftest SOURCES test_xboxrt_fpselftest.c LIBS wl_xboxrt LABELS unit be)
# Broadway's estimates (fpest.h): the models, the single-precision rounding, every refinement the console
# runs of them, and the boot check (the models on the host, qemu's instructions on ppc-be).
wl_add_test(test_xboxrt_fpest SOURCES test_xboxrt_fpest.c LIBS wl_xboxrt wl_gfx LABELS unit be)
# wl_xb_range_ok's benchmark (tools/qemu_icount.py counts its instructions on ppc-be); the count of
# ranges that pass pins what it answers.
add_executable(bench_range_ok bench_range_ok.c)
wl_target_defaults(bench_range_ok)
target_link_libraries(bench_range_ok PRIVATE wl_xboxrt)
add_test(NAME bench_range_ok_passes COMMAND bench_range_ok 100000 98434)
set_tests_properties(bench_range_ok_passes PROPERTIES LABELS "unit;be")
# A device fault's own work in C (the Wii's DSI slow path for a push buffer kick, the device's work
# apart): tools/qemu_icount.py counts it on ppc-be.
add_executable(bench_mmio_fault bench_mmio_fault.c)
wl_target_defaults(bench_mmio_fault)
target_link_libraries(bench_mmio_fault PRIVATE wl_xboxrt)
add_test(NAME bench_mmio_fault_runs COMMAND bench_mmio_fault 1000)
set_tests_properties(bench_mmio_fault_runs PROPERTIES LABELS "unit;be")
add_test(NAME bench_mmio_fault_mirror COMMAND bench_mmio_fault 1000 mirror)
set_tests_properties(bench_mmio_fault_mirror PROPERTIES LABELS "unit;be")
# The service poll at a device access when nothing is due (KeTickCount and the level sources):
# tools/qemu_icount.py counts it on ppc-be.
add_executable(bench_irq_poll bench_irq_poll.c)
wl_target_defaults(bench_irq_poll)
target_link_libraries(bench_irq_poll PRIVATE wl_xboxrt)
add_test(NAME bench_irq_poll_runs COMMAND bench_irq_poll 1000)
set_tests_properties(bench_irq_poll_runs PROPERTIES LABELS "unit;be")
# A GPU wait's hand-off (the guest lock given up and taken back around GX's waits): tools/qemu_icount.py
# counts it on ppc-be.
add_executable(bench_gpu_wait bench_gpu_wait.c)
wl_target_defaults(bench_gpu_wait)
target_link_libraries(bench_gpu_wait PRIVATE wl_xboxrt)
add_test(NAME bench_gpu_wait_runs COMMAND bench_gpu_wait 1000)
set_tests_properties(bench_gpu_wait_runs PROPERTIES LABELS "unit;be")
# The write watch's look as the GPU's caches make it (wl_xb_phys_written over ranges a frame):
# tools/qemu_icount.py counts it on ppc-be; the old look ("old") must answer the same.
add_executable(bench_pg_written bench_pg_written.c)
wl_target_defaults(bench_pg_written)
target_link_libraries(bench_pg_written PRIVATE wl_xboxrt)
add_test(NAME bench_pg_written_runs COMMAND bench_pg_written 20)
add_test(NAME bench_pg_written_old_runs COMMAND bench_pg_written 20 old)
set_tests_properties(bench_pg_written_runs bench_pg_written_old_runs PROPERTIES LABELS "unit;be"
    PASS_REGULAR_EXPRESSION "40960 looks, 80 written")
# A safe point with nothing due (a thread ready below the holder keeps the attention up):
# tools/qemu_icount.py counts it on ppc-be.
add_executable(bench_safe_point bench_safe_point.c)
wl_target_defaults(bench_safe_point)
target_link_libraries(bench_safe_point PRIVATE wl_xboxrt)
add_test(NAME bench_safe_point_runs COMMAND bench_safe_point 1000)
set_tests_properties(bench_safe_point_runs PROPERTIES LABELS "unit;be")
# A lock holder that lowers its own priority below a ready thread hands it the lock at its next safe
# point, with quiet safe points and without (the switch fullsafe).
wl_add_test(test_xboxrt_lower_priority SOURCES test_xboxrt_lower_priority.c LIBS wl_xboxrt LABELS unit be)
# SuspendThread on running threads (a thread that suspends itself, one suspended in the queue or in a wait) and
# fibers (thread.h: each made fiber on a host context of its own; XAPI's are xbox/kernel/xapi_fiber.c)
wl_add_test(test_xboxrt_suspend SOURCES test_xboxrt_suspend.c LIBS wl_xboxrt LABELS unit be)
wl_add_test(test_xboxrt_fiber SOURCES test_xboxrt_fiber.c LIBS wl_xboxrt LABELS unit be)
wl_add_test(test_xboxrt_service SOURCES test_xboxrt_service.c LIBS wl_xboxrt LABELS unit be)
# The button held for the loader with no harness: the exit asked for from the interrupt work ends the
# title within the wind-down's bounds (the service thread's work, or a title thread's own poll's)
wl_add_test(test_xboxrt_exit SOURCES test_xboxrt_exit.c LIBS wl_xboxrt LABELS unit be)
wl_add_test(test_xboxrt_exit_poll SOURCES test_xboxrt_exit.c LIBS wl_xboxrt LABELS unit be)
target_compile_definitions(test_xboxrt_exit_poll PRIVATE WL_XB_TEST_EXIT_POLL=1)
# The audio pump: an output at its own pace through 200 ms holds of the guest lock (no block dry,
# the APU's time goes on); with "audiopumpold" the holds play dry.
if(TARGET wl_xboxapu)
    wl_add_test(test_xboxrt_audio SOURCES test_xboxrt_audio.c LIBS wl_xboxrt LABELS unit be)
    wl_add_test(test_xboxrt_audio_pumpold SOURCES test_xboxrt_audio.c LIBS wl_xboxrt LABELS unit be)
    target_compile_definitions(test_xboxrt_audio_pumpold PRIVATE WL_XBRT_AUDIO_PUMPOLD=1)
    wl_add_test(test_xboxrt_audio_isrold SOURCES test_xboxrt_audio.c LIBS wl_xboxrt LABELS unit be)
    target_compile_definitions(test_xboxrt_audio_isrold PRIVATE WL_XBRT_AUDIO_ISROLD=1)
    # The console's game: 4-8 frames a second, holds of the lock, a trap for every sound that ends; the
    # frames go on while the handler is held off (none dry); with "audiotrapold" the holds play dry.
    wl_add_test(test_xboxrt_audio_game SOURCES test_xboxrt_audio_game.c LIBS wl_xboxrt LABELS unit be)
    wl_add_test(test_xboxrt_audio_game_trapold SOURCES test_xboxrt_audio_game.c LIBS wl_xboxrt LABELS unit be)
    target_compile_definitions(test_xboxrt_audio_game_trapold PRIVATE WL_XBRT_AUDIO_TRAPOLD=1)
endif()
# The stall watch and a host call the holder keeps the lock through (the deterministic mode's flush).
wl_add_test(test_xboxrt_stall SOURCES test_xboxrt_stall.c LIBS wl_xboxrt LABELS unit be)
# An ended thread's host stack and condition back once its host thread has finished, and a new thread's
# x87 state the kernel's; the second run with the switches reapgrace and oldx87.
wl_add_test(test_xboxrt_reap SOURCES test_xboxrt_reap.c LIBS wl_xboxrt LABELS unit be)
add_test(NAME test_xboxrt_reap_grace COMMAND test_xboxrt_reap reapgrace)
set_tests_properties(test_xboxrt_reap_grace PROPERTIES LABELS "unit;be")
# The safe point's clear of the attention against an enqueue's raise (a litmus), and a lost raise healed.
wl_add_test(test_xboxrt_attention SOURCES test_xboxrt_attention.c LIBS wl_xboxrt LABELS unit be)
# The page packer (the compressed page cache's): pages back byte for byte, bad bytes refused; its
# cost per page for tools/qemu_icount.py on ppc-be.
wl_add_test(test_xboxrt_page_pack SOURCES test_xboxrt_page_pack.c LIBS wl_xboxrt LABELS unit be)
add_executable(bench_page_pack bench_page_pack.c)
wl_target_defaults(bench_page_pack)
target_link_libraries(bench_page_pack PRIVATE wl_xboxrt)
add_test(NAME bench_page_pack_runs COMMAND bench_page_pack 64 unpack)
set_tests_properties(bench_page_pack_runs PROPERTIES LABELS "unit;be")
# A fault that takes a clean page's frame, the page cache's pack in the fault or after it (qemu_icount)
add_executable(bench_pg_fault bench_pg_fault.c)
wl_target_defaults(bench_pg_fault)
target_link_libraries(bench_pg_fault PRIVATE wl_xboxrt)
add_test(NAME bench_pg_fault_runs COMMAND bench_pg_fault 64 new)
set_tests_properties(bench_pg_fault_runs PROPERTIES LABELS "unit;be")
# Demand paging under a frame limit (the Wii's model through SIGSEGV and mprotect): with a swap
# file, and without one.
wl_add_test(test_xboxrt_paging SOURCES test_xboxrt_paging.c LIBS wl_xboxrt LABELS unit be)
# Guest frames lent by the heap (frame_loan.h): given back with the guest's bytes kept, under the heap's cap.
wl_add_test(test_xboxrt_frame_loan SOURCES test_xboxrt_frame_loan.c LIBS wl_xboxrt LABELS unit be)
# A block lent to the guest's frames while idle (frame_lend.h): lent, taken back with the guest's bytes kept.
wl_add_test(test_xboxrt_frame_lend SOURCES test_xboxrt_frame_lend.c LIBS wl_xboxrt LABELS unit be)
# The heap's floor (mem_census.h): the loan's vertical blank's hook gives back ahead, under the heap's cap.
wl_add_test(test_xboxrt_heap_floor SOURCES test_xboxrt_heap_floor.c LIBS wl_xboxrt LABELS unit be)
wl_add_test(test_xboxrt_paging_no_swap SOURCES test_xboxrt_paging.c LIBS wl_xboxrt LABELS unit be)
target_compile_definitions(test_xboxrt_paging_no_swap PRIVATE WL_XBRT_PAGING_NO_SWAP=1)
# and with a compressed page cache beside the same pool
wl_add_test(test_xboxrt_paging_cache SOURCES test_xboxrt_paging.c LIBS wl_xboxrt LABELS unit be)
target_compile_definitions(test_xboxrt_paging_cache PRIVATE WL_XBRT_PAGING_CACHE=1)
# and with the cache's packing inside the MMU lock and the fault, as before ("packirqoff")
wl_add_test(test_xboxrt_paging_packold SOURCES test_xboxrt_paging.c LIBS wl_xboxrt LABELS unit be)
target_compile_definitions(test_xboxrt_paging_packold PRIVATE WL_XBRT_PAGING_CACHE=1 WL_XBRT_PAGING_PACKOLD=1)
# The page census, a diagnostic of what guest pages are and the working set each second.
wl_add_test(test_xboxrt_page_census SOURCES test_xboxrt_page_census.c LIBS wl_xboxrt LABELS unit be)
wl_add_test(test_xboxrt_mem_tables SOURCES test_xboxrt_mem_tables.c LIBS wl_xboxrt LABELS unit be)
# The gamepad state, its reports, the Wii controllers' mappings and the ports (portable).
wl_add_test(test_xboxrt_pad SOURCES test_xboxrt_pad.c LIBS wl_xboxrt LABELS unit be)
# The button (shotkey.h): its inputs and its debounce.
wl_add_test(test_xboxrt_shotkey SOURCES test_xboxrt_shotkey.c LIBS wl_xboxrt LABELS unit be)
# The flight video (flightvideo.h): the ring, the trigger's hold and file, the faults' limits, wl/gxsoft's copies.
wl_add_test(test_xboxrt_flightvideo SOURCES test_xboxrt_flightvideo.c LIBS wl_xboxrt LABELS unit be)
if(TARGET wl_xbox_gx)
    target_compile_definitions(test_xboxrt_flightvideo PRIVATE WL_TEST_HAVE_NV2A=1)
endif()
if(TARGET wl_gxsoft)
    target_compile_definitions(test_xboxrt_flightvideo PRIVATE WL_TEST_HAVE_GXSOFT=1)
    target_link_libraries(test_xboxrt_flightvideo PRIVATE wl_gxsoft)
endif()
# The stream of pictures (shotstream.h): the writer's drops and refusals, the file, the 2x2 average, wl/gxsoft's frames.
wl_add_test(test_xboxrt_shotstream SOURCES test_xboxrt_shotstream.c LIBS wl_xboxrt LABELS unit be)
if(TARGET wl_gxsoft)
    target_compile_definitions(test_xboxrt_shotstream PRIVATE WL_TEST_HAVE_GXSOFT=1)
    target_link_libraries(test_xboxrt_shotstream PRIVATE wl_gxsoft)
endif()
# The USB host controllers and the gamepads, driven as a title's XAPI drives them.
wl_add_test(test_xboxrt_usb SOURCES test_xboxrt_usb.c LIBS wl_xboxrt LABELS unit be)
# The play harness: a script of every step against a pretend title, the parser, the bot.
wl_add_test(test_xboxrt_play SOURCES test_xboxrt_play.c LIBS wl_xboxrt LABELS unit be)
# The lockstep compare (lockstep.h): digests, points, the window, dumps and the watch; without paging and
# under a frame limit (the write watch, pages back from the swap file).
wl_add_test(test_xboxrt_lockstep SOURCES test_xboxrt_lockstep.c LIBS wl_xboxrt LABELS unit be)
wl_add_test(test_xboxrt_lockstep_paged SOURCES test_xboxrt_lockstep.c LIBS wl_xboxrt LABELS unit be)
target_compile_definitions(test_xboxrt_lockstep_paged PRIVATE WL_XBRT_LOCKSTEP_PAGED=1)
# The run chosen by the command line and netrun.txt (xbox/runtime/runopts.h): flag and settings files, strings, order.
wl_add_test(test_xboxrt_runopts SOURCES test_xboxrt_runopts.c LIBS wl_xboxrt LABELS unit be)
# The console's set-up as text (xbox/runtime/setup.h): the video, the title folder's switches, the run-time
# switches, the notes, the environment, the text beside a set's file.
wl_add_test(test_xboxrt_setup SOURCES test_xboxrt_setup.c LIBS wl_xboxrt LABELS unit be)
# The frame-rate report (xbox/runtime/fps.h) and the lean build's refused names (lean.h).
wl_add_test(test_xboxrt_fps SOURCES test_xboxrt_fps.c LIBS wl_xboxrt LABELS unit be)
# The FPSCR the GPU path computes under (xbox/runtime/fpstate.h): the guard, its counts, and what a leaked
# rounding direction does to the vertex programs of xbox/tests/gpu/vsh_programs.inc.
if(TARGET wl_xbox)
    wl_add_test(test_xboxrt_fpstate SOURCES test_xboxrt_fpstate.c LIBS wl_xboxrt wl_xbox LABELS unit be)
    target_include_directories(test_xboxrt_fpstate PRIVATE ${PROJECT_SOURCE_DIR}/xbox/tests/gpu)
endif()
# One run at a time on a hard disk's folder (xbox/runtime/boot.h, wl_xb_hdd_lock): the host's flock.
if(NOT WL_PLATFORM STREQUAL "wii" AND TARGET wl_xboxrt_boot)
    wl_add_test(test_xboxrt_hdd_lock SOURCES test_xboxrt_hdd_lock.c LIBS wl_xboxrt_boot LABELS unit be)
endif()
# The PowerPC and x86-64 decoders against a fake device (portable).
wl_add_test(test_xboxrt_decode SOURCES test_xboxrt_decode.c LIBS wl_xboxrt LABELS unit be)
# The capture bench (xbox/runtime/bench.h): the capture test_xbox_nv2a_pixels writes, replayed through
# the runtime's guest memory and GX backend by a title with no code of its own (bench_title.c) and
# timed; then with 1 MB of guest frames, paged as the Wii pages, the textures checked through the
# write watch. Built on ppc-be too, for tools/qemu_icount.py over a title's captures (run there by hand).
if(NOT WL_PLATFORM STREQUAL "wii" AND TARGET wl_xboxrt_main)
    add_executable(xboxrt_bench_title bench_title.c)
    wl_target_defaults(xboxrt_bench_title)
    target_link_libraries(xboxrt_bench_title PRIVATE wl_xboxrt_main)
endif()
if(WL_PLATFORM STREQUAL "host" AND TARGET test_xbox_nv2a_pixels AND TARGET wl_xboxkrnl)
    # (a title folder each: a run holds its hard disk's folder alone (wl_xb_hdd_lock), and one that
    # finds it held stops, so the two on one folder failed whenever ctest -j ran them at once)
    set(bench_dir ${CMAKE_CURRENT_BINARY_DIR}/bench_title)
    set(bench_paged_dir ${CMAKE_CURRENT_BINARY_DIR}/bench_title_paged)
    file(MAKE_DIRECTORY ${bench_dir}/hdd ${bench_paged_dir}/hdd)
    set(nv2a_capture ${PROJECT_BINARY_DIR}/xbox/tests/gpu/nv2a_test.capture)
    add_test(NAME xboxrt_capture_bench COMMAND xboxrt_bench_title ${bench_dir})
    add_test(NAME xboxrt_capture_bench_paged COMMAND xboxrt_bench_title ${bench_paged_dir})
    set_tests_properties(xboxrt_capture_bench PROPERTIES ENVIRONMENT "WL_XB_PLAY=replay:${nv2a_capture} 3"
        PASS_REGULAR_EXPRESSION "run 3: 1 frames, 2 draws.*summary: 3 runs of 1 frames")
    set_tests_properties(xboxrt_capture_bench_paged PROPERTIES
        ENVIRONMENT "WL_XB_PLAY=replay:${nv2a_capture} 2;WL_XB_FRAME_KB=1024"
        PASS_REGULAR_EXPRESSION "summary: 2 runs of 1 frames.*by the write watch")
    # (one at a time: they share the title folder, whose hard disk a second run finds in use)
    set_tests_properties(xboxrt_capture_bench xboxrt_capture_bench_paged PROPERTIES LABELS unit
        FIXTURES_REQUIRED nv2a_capture RESOURCE_LOCK xboxrt_bench_title FAIL_REGULAR_EXPRESSION "\\[E\\]\\[xbbench\\]|replay failed")
endif()
# The generated code's big-endian header (xbox/runtime/recomp/recomp_types.h when the toolchain is in
# the tree; another directory for trying one out).
set(WL_XBRT_RECOMP_HEADER_DIR "${PROJECT_SOURCE_DIR}/xbox/runtime/recomp" CACHE PATH
    "Directory with the generated code's recomp_types.h (the ABI and e2e tests)")

# The register file and the runtime's functions against that header: a type that differs is a
# compile error (recomp_symbols.inc, thunk.h). The header is a system include: its own helpers are
# not held to this project's warnings.
if(EXISTS ${WL_XBRT_RECOMP_HEADER_DIR}/recomp_types.h)
    wl_add_test(test_xboxrt_abi SOURCES test_xboxrt_abi.c LIBS wl_xboxrt LABELS unit be)
    target_include_directories(test_xboxrt_abi SYSTEM PRIVATE ${WL_XBRT_RECOMP_HEADER_DIR})
endif()

# End to end: a synthetic title (e2e/title.c) built for i386, wrapped in an XBE, lifted by
# xboxrecomp's pipeline and run on the runtime and kernel. Needs the generated code's header
# (above), xboxrecomp's tools (WL_XBOXRECOMP_DIR: xbox/recomp when it is vendored, else
# unset: the test is off), Python and a compiler that makes i386 code (gcc -m32).
if(EXISTS ${PROJECT_SOURCE_DIR}/xbox/recomp/tools/recomp)
    set(wl_xbr_default ${PROJECT_SOURCE_DIR}/xbox/recomp)
else()
    set(wl_xbr_default "")
endif()
set(WL_XBOXRECOMP_DIR "${wl_xbr_default}" CACHE PATH "xboxrecomp's checkout (its tools/) for the e2e test")
find_package(Python3 COMPONENTS Interpreter)
find_program(WL_E2E_I386_CC NAMES gcc)
find_program(WL_E2E_I386_LD NAMES ld)
set(e2e_ok OFF)
if(Python3_FOUND AND WL_E2E_I386_CC AND WL_E2E_I386_LD AND EXISTS ${WL_XBRT_RECOMP_HEADER_DIR}/recomp_types.h
   AND WL_XBOXRECOMP_DIR AND EXISTS ${WL_XBOXRECOMP_DIR}/tools/recomp)
    execute_process(COMMAND ${WL_E2E_I386_CC} -m32 -ffreestanding -fsyntax-only -x c -
                    INPUT_FILE /dev/null RESULT_VARIABLE m32_rc OUTPUT_QUIET ERROR_QUIET)
    if(m32_rc EQUAL 0)
        set(e2e_ok ON)
    endif()
endif()
if(e2e_ok)
    set(e2e_out ${CMAKE_CURRENT_BINARY_DIR}/e2e)
    set(e2e_src ${CMAKE_CURRENT_SOURCE_DIR}/e2e)
    add_custom_command(
        OUTPUT ${e2e_out}/title.xbe ${e2e_out}/title_syms.h ${e2e_out}/gen/recomp_0000.c ${e2e_out}/gen/recomp_dispatch.c
        COMMAND ${Python3_EXECUTABLE} ${e2e_src}/build_title.py --cc ${WL_E2E_I386_CC} --ld ${WL_E2E_I386_LD}
                --src ${e2e_src} --out ${e2e_out} --xboxrecomp ${WL_XBOXRECOMP_DIR} --header ${WL_XBRT_RECOMP_HEADER_DIR}
        DEPENDS ${e2e_src}/title.c ${e2e_src}/title.ld ${e2e_src}/mkxbe_title.py ${e2e_src}/build_title.py
                ${WL_XBRT_RECOMP_HEADER_DIR}/recomp_types.h
        COMMENT "Building and lifting the e2e title"
        VERBATIM)
    # generated code is linked as objects: nothing would pull it out of a static archive
    add_library(wl_e2e_generated OBJECT ${e2e_out}/gen/recomp_0000.c ${e2e_out}/gen/recomp_dispatch.c)
    target_include_directories(wl_e2e_generated BEFORE PRIVATE ${e2e_out}/gen ${PROJECT_SOURCE_DIR})
    target_compile_options(wl_e2e_generated PRIVATE -w -fno-strict-aliasing -ffp-contract=off -std=gnu11)
    wl_add_test(test_xboxrt_e2e SOURCES e2e/test_xboxrt_e2e.c ${e2e_out}/title_syms.h $<TARGET_OBJECTS:wl_e2e_generated>
                LIBS wl_xboxrt_boot wl_xboxrt m LABELS unit be)
    target_include_directories(test_xboxrt_e2e PRIVATE ${e2e_out})
    set_tests_properties(test_xboxrt_e2e PROPERTIES ENVIRONMENT "WL_E2E_DIR=${e2e_out}" TIMEOUT 120)
else()
    message(STATUS "test_xboxrt_e2e: off (needs ${WL_XBRT_RECOMP_HEADER_DIR}/recomp_types.h, "
                   "${WL_XBOXRECOMP_DIR}/tools, Python and gcc -m32)")
endif()
# The list of the vertex programs a title draws with (devices.h, wl_xb_vsh_program_seen): once each, in codegen's text
if(EXISTS ${PROJECT_SOURCE_DIR}/xbox/gpu/nv2a.h AND TARGET wl_xbox AND TARGET wl_xbox_gx)
    wl_add_test(test_xboxrt_vshlist SOURCES test_xboxrt_vshlist.c LIBS wl_xboxrt LABELS unit be)
endif()
