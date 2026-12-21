# SPDX-License-Identifier: MIT
# The device (wl_xbox_d3d8) drawn by the host's software GX: small synthetic scenes, their pixels probed.
# Host and ppc-be (wl/gxsoft is not built for the Wii).
if(NOT TARGET wl_xbox_d3d8 OR NOT TARGET wl_gxsoft)
    return()
endif()
wl_add_test(test_d3d8_device SOURCES test_d3d8_device.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
wl_add_test(test_d3d8_device2 SOURCES test_d3d8_device2.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
wl_add_test(test_d3d8_memory SOURCES test_d3d8_memory.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
wl_add_test(test_d3d8_wash SOURCES test_d3d8_wash.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
wl_add_test(test_d3d8_haze SOURCES test_d3d8_haze.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
wl_add_test(test_d3d8_glyph SOURCES test_d3d8_glyph.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
wl_add_test(test_d3d8_retire SOURCES test_d3d8_retire.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
wl_add_test(test_d3d8_readdress SOURCES test_d3d8_readdress.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
wl_add_test(test_d3d8_fetch SOURCES test_d3d8_fetch.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
wl_add_test(test_d3d8_indices SOURCES test_d3d8_indices.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
wl_add_test(test_d3d8_drawself SOURCES test_d3d8_drawself.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
# The draws' vertex fetch and GX's vertices, Halo-shaped (d3d8_fetch_scene.h): tools/qemu_icount.py counts a frame's
# instructions on ppc-be, with "old" the switch d3d8fetchold's way.
add_executable(bench_d3d8_fetch bench_d3d8_fetch.c)
wl_target_defaults(bench_d3d8_fetch)
target_link_libraries(bench_d3d8_fetch PRIVATE wl_xbox_d3d8)
add_test(NAME bench_d3d8_fetch_runs COMMAND bench_d3d8_fetch 2)
add_test(NAME bench_d3d8_fetch_old_runs COMMAND bench_d3d8_fetch 2 old)
set_tests_properties(bench_d3d8_fetch_runs bench_d3d8_fetch_old_runs PROPERTIES LABELS "unit;be")
wl_add_test(test_d3d8_state SOURCES test_d3d8_state.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
# What a draw's state costs (combine.c's programs kept, the binds, the raster states), counted under qemu
# (tools/qemu_icount.py --per): bench_d3d8_state <draws> [old|new|old2] [run] [values] [fold]
add_executable(bench_d3d8_state bench_d3d8_state.c)
wl_target_defaults(bench_d3d8_state)
target_link_libraries(bench_d3d8_state PRIVATE wl_xbox_d3d8)
add_test(NAME bench_d3d8_state_runs COMMAND bench_d3d8_state 64)
set_tests_properties(bench_d3d8_state_runs PROPERTIES LABELS "unit;be")
add_test(NAME bench_d3d8_state_runs_old COMMAND bench_d3d8_state 64 old)
set_tests_properties(bench_d3d8_state_runs_old PROPERTIES LABELS "unit;be")
add_test(NAME bench_d3d8_state_runs_fold COMMAND bench_d3d8_state 64 new 1 16 fold)
set_tests_properties(bench_d3d8_state_runs_fold PROPERTIES LABELS "unit;be")
# What a vertex program's draw costs the device, counted under qemu (tools/qemu_icount.py --per): bench_d3d8_vsh
# <draws> <rigid|objects|skinned|cube> [old|vsh2old], its programs (bench_vsh_programs.inc) compiled ahead of time as a title's are
# (xbox_vsh_codegen --accessor wl_xb_title_vsh_natives; run under the cross-compiling emulator on ppc-be)
if(TARGET xbox_vsh_codegen)
    set(bench_vsh_natives ${CMAKE_CURRENT_BINARY_DIR}/bench_vsh_natives.c)
    add_custom_command(OUTPUT ${bench_vsh_natives}
        COMMAND xbox_vsh_codegen --accessor wl_xb_title_vsh_natives ${CMAKE_CURRENT_SOURCE_DIR}/bench_vsh_programs.inc
            ${bench_vsh_natives} bench_vsh_natives
        DEPENDS xbox_vsh_codegen ${CMAKE_CURRENT_SOURCE_DIR}/bench_vsh_programs.inc
        VERBATIM)
    set_source_files_properties(${bench_vsh_natives} PROPERTIES COMPILE_OPTIONS "-O2;-ffp-contract=off")
    add_executable(bench_d3d8_vsh bench_d3d8_vsh.c ${bench_vsh_natives})
    wl_target_defaults(bench_d3d8_vsh)
    target_include_directories(bench_d3d8_vsh PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(bench_d3d8_vsh PRIVATE wl_xbox_d3d8)
    foreach(mode rigid objects skinned cube static skinlit particles)
        add_test(NAME bench_d3d8_vsh_${mode} COMMAND bench_d3d8_vsh 3 ${mode})
        set_tests_properties(bench_d3d8_vsh_${mode} PROPERTIES LABELS "unit;be")
    endforeach()
endif()
# vertex programs' draws (program.c): the transform unit's against the processor's (the switch d3d8vshold)
wl_add_test(test_d3d8_vsh SOURCES test_d3d8_vsh.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_vsh PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# skinlight: colour 0 by GX's lighting channel (program_light.c)
wl_add_test(test_d3d8_lit SOURCES test_d3d8_lit.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_lit PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# vertex buffers converted once into GX's arrays (vbcache.c): drawn as before, changed bytes seen (the watch, a Lock)
wl_add_test(test_d3d8_vbcache SOURCES test_d3d8_vbcache.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_vbcache PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
wl_add_test(test_d3d8_batch SOURCES test_d3d8_batch.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
# Immediate mode as Halo draws its text (d3d8_imm_scene.h): tools/qemu_icount.py counts a draw's instructions on ppc-be,
# with "old" the switch d3d8batchold's way.
add_executable(bench_d3d8_imm bench_d3d8_imm.c)
wl_target_defaults(bench_d3d8_imm)
target_link_libraries(bench_d3d8_imm PRIVATE wl_xbox_d3d8)
add_test(NAME bench_d3d8_imm_runs COMMAND bench_d3d8_imm 300)
add_test(NAME bench_d3d8_imm_old_runs COMMAND bench_d3d8_imm 300 old)
set_tests_properties(bench_d3d8_imm_runs bench_d3d8_imm_old_runs PROPERTIES LABELS "unit;be")
# frame overlap (device.c's present): the host's GX kept a frame behind, every byte a frame's draws read unchanged
# through the next frame's processor work, the pictures the way before's (d3d8overlapold)
wl_add_test(test_d3d8_overlap SOURCES test_d3d8_overlap.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_overlap PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# a vertex buffer's converted inputs kept across draws (fetchcache.c): the fetch's to the bit, changed bytes seen (the
# watch, a Lock of part of a range), the budget; the Halo-shaped scene's pictures as without
wl_add_test(test_d3d8_fetchcache SOURCES test_d3d8_fetchcache.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_fetchcache PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# plan: a vertex program's position plan kept while what it reads is the same (program.c), sent as the way before's
# (d3d8planold)
wl_add_test(test_d3d8_plan SOURCES test_d3d8_plan.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_plan PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# approxenv: a lit program draw with a cube map's direction no constant reaches drawn from the vertex buffer's arrays
# (vbcache.c, the words made once: program.c d3d8_program_derive), as before with the switch d3d8approxenvold
wl_add_test(test_d3d8_approxenv SOURCES test_d3d8_approxenv.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_approxenv PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# approxskin: a skinned draw's colour 1 and cube-map reflection by GX's lighting and texgen (program_light.c), within an
# approximation's distance of the processor's; the processor's to the bit where the eye sees the draw spread wide
wl_add_test(test_d3d8_approx SOURCES test_d3d8_approx.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_approx PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# spheremap: a bumped reflection's coordinate by GX's texgen from the normal in the camera's sphere map (texture_cube.c),
# within an approximation's distance of the processor's for an eye far behind the camera; the map made again on turns
wl_add_test(test_d3d8_spheremap SOURCES test_d3d8_spheremap.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_spheremap PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# particles: a program keyed by one register (a billboard's corner, frame and type read by a0) made from each key's
# affine forms, its position by GX (keyed.c), as before with the switch d3d8particlesold
wl_add_test(test_d3d8_keyed SOURCES test_d3d8_keyed.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_keyed PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# skinkeys: a skinned draw of more keys than the matrix palette's table (each vertex its own weight) blended by the
# processor from each node pair's rows, lit by GX, within GX's rounding; the processor's with the switch d3d8skinkeysold
wl_add_test(test_d3d8_skinkeys SOURCES test_d3d8_skinkeys.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_skinkeys PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# skinrest: a skinned program's colour 0 of a point light lit by GX's point light in its eye space (its attenuation
# GX's nearest to Halo's), its alpha from the world position; the processor's with the switch d3d8skinrestold
wl_add_test(test_d3d8_skinrest SOURCES test_d3d8_skinrest.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_skinrest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# litplan: a skinned draw's per-vertex passes made fewer (the blend's words and normals, the alpha slice compiled)
# give GX the same to the bit as with the switch d3d8litplanold; a light or a bone moved between two draws not taken
# from the first
wl_add_test(test_d3d8_litplan SOURCES test_d3d8_litplan.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_litplan PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# drawoh2: a draw's words sent by reference and the per-vertex loops' choices made once a draw give GX the same to the
# bit as with the switch d3d8drawoh2old: a list from index 0, strips and a fan whose smallest index is not 0
wl_add_test(test_d3d8_drawoh2 SOURCES test_d3d8_drawoh2.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_drawoh2 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# rigidskin: a skinned draw's every vertex its larger weight's node alone (an approximation), the whole draw GX's matrix
# palette: to the bit the draw of the weights so made in the buffer; the exact blend with the switch d3d8rigidskinold
wl_add_test(test_d3d8_rigidskin SOURCES test_d3d8_rigidskin.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_rigidskin PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# the device tells the runtime's program list (wl_xb_vsh_program_seen) of each program it compiles
wl_add_test(test_d3d8_vshlist SOURCES test_d3d8_vshlist.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
# skinarrays: a skinned buffer drawn before drawn from arrays made once (its stand-ins alone fetched and planned, each
# vertex's matrix byte and indices sent): every frame to the bit the frame of every vertex sent (d3d8skinarraysold)
wl_add_test(test_d3d8_skinarrays SOURCES test_d3d8_skinarrays.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_skinarrays PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# combine3: a draw's textures looked up for the stages its program reads alone, the programs' caches made with the
# device: the pictures to the bit those of every stage looked up (d3d8combine3old), a texture no draw reads not made
wl_add_test(test_d3d8_combine3 SOURCES test_d3d8_combine3.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
# fetch3: a draw's vertex fetch at Halo's sizes (qemu_icount.py --per on ppc-be: instructions a draw)
add_executable(bench_d3d8_fetch3 bench_d3d8_fetch3.c)
wl_target_defaults(bench_d3d8_fetch3)
target_link_libraries(bench_d3d8_fetch3 PRIVATE wl_xbox_d3d8)
add_test(NAME bench_d3d8_fetch3_runs COMMAND bench_d3d8_fetch3 3 skinned 32 16)
# fetch3: every type's loop and the kept draws' plans give the fetch's inputs to the bit (d3d8fetch3old too); the cache
# made with the device
wl_add_test(test_d3d8_fetch3 SOURCES test_d3d8_fetch3.c LIBS wl_xbox_d3d8 LABELS unit be)
# planmemo: the draws' plans made with less work (keyed probes kept across draws, the per-vertex work kept by the draw's
# source under the write watch, the alpha slice compiled once) give GX the same to the bit as d3d8planmemoold
wl_add_test(test_d3d8_planmemo SOURCES test_d3d8_planmemo.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_planmemo PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# dlist: draws from the arrays (rigid, skinned) recorded once as GX display lists and called after: every frame to the
# bit the frame of every draw's indices read and its primitives sent (d3d8dlistold); indices written or locked, lists given up
wl_add_test(test_d3d8_dlist SOURCES test_d3d8_dlist.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_dlist PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# psqfetch: the integer vertex types converted by quantized paired-single loads on the console give C's floats; here (C
# alone) the console suite checks the switch d3d8psqold changes nothing and C's floats are element()'s, every type and value
wl_add_test(test_d3d8_psqfetch SOURCES test_d3d8_psqfetch.c suite_d3d8_psq.c LIBS wl_xbox_d3d8 LABELS unit be)
# vtx2: a program's per-vertex words made with fewer passes (a keyed draw's position and coordinates, a skinned draw's
# colour 1 and reflection straight into the words) give GX the same to the bit as d3d8vtx2old
wl_add_test(test_d3d8_vtx2 SOURCES test_d3d8_vtx2.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_vtx2 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# pv3: the processor's vertex programs' words made with less work a vertex (a lit draw's words by the alpha's kind with the
# tangent's zeros, a volume's coordinate, the console's sphere-map directions by paired singles) give GX the same to the
# bit as d3d8pv3old (test_d3d8_pv3.c), and on the console the paired singles C's words (suite_d3d8_pv3.c)
wl_add_test(test_d3d8_pv3 SOURCES test_d3d8_pv3.c suite_d3d8_pv3.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_pv3 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# fetchexp: the floats and NORMPACKED3 two vertices a turn, a kept draw's copies two a turn and its other elements from
# its plan's list give the inputs of d3d8fetchexpold to the bit (every type, any float bits, every packed field)
wl_add_test(test_d3d8_fetchexp SOURCES test_d3d8_fetchexp.c LIBS wl_xbox_d3d8 LABELS unit be)
# slice: a skinned draw's alpha slice run over its values (program_light.c sl2_*) gives GX the same to the bit as
# d3d8sliceold, every kind of operation and sign (test_d3d8_slice.c), and on the console its paired singles C's numbers
# (suite_d3d8_slice.c); bench_d3d8_slice <draws> [palette|blend] [new|sliceold|litplanold] [move] counts it under qemu
wl_add_test(test_d3d8_slice SOURCES test_d3d8_slice.c suite_d3d8_slice.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_slice PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
if(TARGET xbox_vsh_codegen)
    add_executable(bench_d3d8_slice bench_d3d8_slice.c ${bench_vsh_natives})
    wl_target_defaults(bench_d3d8_slice)
    target_include_directories(bench_d3d8_slice PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(bench_d3d8_slice PRIVATE wl_xbox_d3d8)
    foreach(arg palette blend)
        add_test(NAME bench_d3d8_slice_${arg} COMMAND bench_d3d8_slice 3 ${arg})
        set_tests_properties(bench_d3d8_slice_${arg} PROPERTIES LABELS "unit;be")
    endforeach()
endif()
# drawoh3: the work of a draw an earlier one already did not done again (scratch, indices put in order two pairs at a
# time or copied where their range is known, vertex buffers' keys) gives GX the same to the bit as d3d8drawoh3old
wl_add_test(test_d3d8_drawoh3 SOURCES test_d3d8_drawoh3.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_drawoh3 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# sphere2: a point light's program draw (coordinates that read constants too) drawn from the vertex buffer's arrays with
# those coordinates made once for the constants, from the frame after they were first seen; as before with d3d8sphere2old
wl_add_test(test_d3d8_sphere2 SOURCES test_d3d8_sphere2.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_sphere2 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# draw4: a draw's own work less (a list's primitives behind the eye culled whole, the per-draw counts, the kept inputs'
# plans and lists) gives the pictures, the statistics and the kept inputs of d3d8draw4old
wl_add_test(test_d3d8_draw4 SOURCES test_d3d8_draw4.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_draw4 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# plan3: a skinned draw's keys' rows found and probed with less work, its matrices told apart by their translations
# first, the texgen probes' inputs made once: GX sent what d3d8plan3old sends, every draw statistic the same
wl_add_test(test_d3d8_plan3 SOURCES test_d3d8_plan3.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_plan3 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# texbind: a colour-indexed texture's bind held while its map and TLUT slot hold it, its palette known by a key, its
# sampler and object kept, gives the pictures and the TLUT loads of d3d8texbindold
wl_add_test(test_d3d8_texbind SOURCES test_d3d8_texbind.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
# skin4: a lit skinned draw's colour 1 and reflection copied from an earlier frame's draw of the same keys, constants
# and vertices give GX what d3d8skin4old (made at every draw) gives it, to the bit
wl_add_test(test_d3d8_skin4 SOURCES test_d3d8_skin4.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_skin4 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# tev2: the TEV programs' key kept from lookup to lookup and the selections a stage does not read made one value give
# the pictures and the programs found and made of d3d8tev2old, the TEV's FIFO bytes no more
wl_add_test(test_d3d8_tev2 SOURCES test_d3d8_tev2.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
# words2: the vertices' words with less work a vertex (two floats as fetched one move; on the console a bumped
# reflection's words two vertices at a time by paired singles) give GX what d3d8words2old gives it, to the bit
# (test_d3d8_words2.c), and on the console the paired singles C's words (suite_d3d8_words2.c)
wl_add_test(test_d3d8_words2 SOURCES test_d3d8_words2.c suite_d3d8_words2.c LIBS wl_xbox_d3d8 wl_gxsoft LABELS unit be)
target_include_directories(test_d3d8_words2 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
