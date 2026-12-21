# SPDX-License-Identifier: MIT
# The Xbox side's part of the on-console runner (tests/console), included there with WL_XBOX on, so its
# custom commands and source properties are that directory's: the NV2A backend on GX (gpu/suite_nv2a.c),
# the recompiled code's header (recomp/suite_recomp_header.c) and the vertex programs' paired singles
# (gpu/suite_vsh_ps.c) join wl_console_tests (WLT_XBOX); and wl_xboxrt_console.dol.
target_sources(wl_console_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/suite_nv2a.c
    ${PROJECT_SOURCE_DIR}/xbox/tests/recomp/suite_recomp_header.c)
target_link_libraries(wl_console_tests PRIVATE wl_xbox_gx)
target_compile_definitions(wl_console_tests PRIVATE WLT_XBOX=1)
# the recompiled code's header, as generated code includes it (a system header, as in
# xbox/tests/recomp/CMakeLists.txt)
set_source_files_properties(${PROJECT_SOURCE_DIR}/xbox/tests/recomp/suite_recomp_header.c PROPERTIES
    COMPILE_OPTIONS "-isystem;${PROJECT_SOURCE_DIR}/xbox/runtime/recomp;-fno-strict-aliasing")
# the synthetic vertex programs compiled ahead of time with their paired-single code against the
# interpreter (xbox/tests/gpu/suite_vsh_ps.c): xbox/tools/xbox_vsh_codegen.c built for the build machine, as
# wl_add_xbox_title builds it
if(NOT WL_HOST_C_COMPILER)
    find_program(WL_HOST_C_COMPILER NAMES cc gcc clang)
endif()
if(WL_HOST_C_COMPILER)
    set(vsh_tool ${CMAKE_CURRENT_BINARY_DIR}/xbox_vsh_codegen${CMAKE_HOST_EXECUTABLE_SUFFIX})
    set(vsh_ps_generated ${CMAKE_CURRENT_BINARY_DIR}/vsh_ps_programs.c)
    add_custom_command(OUTPUT ${vsh_tool}
        COMMAND ${WL_HOST_C_COMPILER} -O1 -std=c11 -ffp-contract=off -I${PROJECT_SOURCE_DIR}
            ${PROJECT_SOURCE_DIR}/xbox/tools/xbox_vsh_codegen.c ${PROJECT_SOURCE_DIR}/wl/gfx/gfx_sqrt.c -lm -o ${vsh_tool}
        DEPENDS ${PROJECT_SOURCE_DIR}/xbox/tools/xbox_vsh_codegen.c ${PROJECT_SOURCE_DIR}/xbox/tools/xbox_vsh_pairs.c
            ${PROJECT_SOURCE_DIR}/xbox/gpu/vsh.c
            ${PROJECT_SOURCE_DIR}/xbox/gpu/vsh.h ${PROJECT_SOURCE_DIR}/wl/gfx/gfx_sqrt.c
        VERBATIM)
    add_custom_command(OUTPUT ${vsh_ps_generated}
        COMMAND ${vsh_tool} ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/vsh_programs.inc ${vsh_ps_generated} test_vsh_ps_natives
        DEPENDS ${vsh_tool} ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/vsh_programs.inc
        VERBATIM)
    # (as a title's: -O2, no contraction)
    set_source_files_properties(${vsh_ps_generated} PROPERTIES COMPILE_OPTIONS "-O2;-ffp-contract=off;-w")
    target_sources(wl_console_tests PRIVATE ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/suite_vsh_ps.c ${vsh_ps_generated})
    target_include_directories(wl_console_tests PRIVATE ${PROJECT_SOURCE_DIR}/xbox/tests/gpu)
    target_compile_definitions(wl_console_tests PRIVATE WLT_VSH_PS=1)
endif()
# xbox/runtime's guest memory on the console's MMU (xbox/tests/runtime/wii_console.c) as
# wl_xboxrt_console.dol: the page table filled by first-touch DSIs, evictions, a pinned page that
# moves a user page, device accesses through the DSI trampoline. Dolphin runs it with its full MMU
# emulation (--mmu); it prints XBRT lines.
if(TARGET wl_xboxrt)
    add_executable(wl_xboxrt_console ${PROJECT_SOURCE_DIR}/xbox/tests/runtime/wii_console.c)
    wl_target_defaults(wl_xboxrt_console)
    target_link_libraries(wl_xboxrt_console PRIVATE wl_xboxrt wl_platform)
    if(TARGET wl_xbox_gx)
        # (the FP self-test is the runtime's with the NV2A model: xbox/runtime/fpselftest.h)
        target_compile_definitions(wl_xboxrt_console PRIVATE WL_XBRT_HAVE_FPSELFTEST=1)
    endif()
    ogc_create_dol(wl_xboxrt_console)
    if(Python3_FOUND)
        add_test(NAME wl_xboxrt_console_dolphin
            COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/dolphin_run.py
                ${CMAKE_CURRENT_BINARY_DIR}/wl_xboxrt_console.dol
                --mmu --until "XBRT DONE" --fail "XBRT FAIL" --seconds 120)
        set_tests_properties(wl_xboxrt_console_dolphin PROPERTIES LABELS dolphin TIMEOUT 180)
    endif()
endif()
# The console as a player of GX recordings (wl/platform/gx_replay.h; xbox/tests/gpu/gxplay_console.c) as
# wl_gxplay.dol: each line of sd:/gxplay/plays.txt (a recording, stop=N, leave=/only= draws, sync, inval) played
# through the real GX, the EFB and the picture's bands read back into sd:/gxplay/out/<name>.gxo; a Homebrew Channel
# app (ninja wl_gxplay_hbc) that returns by itself. xbox/tools/gxplay.py makes the list and compares the results.
add_executable(wl_gxplay ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxplay_console.c)
wl_target_defaults(wl_gxplay)
target_link_libraries(wl_gxplay PRIVATE wl_platform)
wl_platform_trace_exits(wl_gxplay)
ogc_create_dol(wl_gxplay)
wl_add_hbc_package(wl_gxplay NAME "GX player" CODER "WiiLibs" VERSION "${PROJECT_VERSION}"
    SHORT_DESCRIPTION "GX recordings played on the GX"
    LONG_DESCRIPTION "Plays each recorded GX frame of sd:/gxplay/plays.txt through the real GX, writes the EFB to sd:/gxplay/out, then returns to the channel."
    ICON_TEXT "WIILIBS" "GXPLAY")
# GX's own arithmetic against the host's software GX (xbox/tests/gpu/gxconf.c) as wl_gxconf.dol: chosen triangles
# through nv2a_gx.c's GX set-up, the EFB read back into sd:/gxconf/console.bin; a Homebrew Channel app (ninja
# wl_gxconf_hbc) that returns by itself. xbox/tools/gxconf_compare.py reads its file against test_xbox_gxconf's.
add_executable(wl_gxconf ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxconf_console.c ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxconf.c
    ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxconf_vcache.c)
wl_target_defaults(wl_gxconf DETERMINISTIC)
target_link_libraries(wl_gxconf PRIVATE wl_xbox_gx wl_codec wl_platform)
wl_platform_trace_exits(wl_gxconf)
ogc_create_dol(wl_gxconf)
wl_add_hbc_package(wl_gxconf NAME "GX conformance" CODER "WiiLibs" VERSION "${PROJECT_VERSION}"
    SHORT_DESCRIPTION "GX arithmetic against gxsoft"
    LONG_DESCRIPTION "Draws chosen triangles through the NV2A backend's GX set-up and writes the EFB to sd:/gxconf/console.bin, then returns to the channel."
    ICON_TEXT "WIILIBS" "GXCONF")
# The texture unit's and the EFB copies' cases (xbox/tests/gpu/gxconf_tex.c) the same way, as wl_gxconf_gxtex.dol
# (ninja wl_gxconf_gxtex_hbc): sd:/gxconf/gxtex.bin, compared by xbox/tools/gxtex_compare.py with test_xbox_gxconf_tex's.
add_executable(wl_gxconf_gxtex ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxconf_console.c
    ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxconf_tex.c ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxconf_tex_wii.c)
wl_target_defaults(wl_gxconf_gxtex DETERMINISTIC)
target_compile_definitions(wl_gxconf_gxtex PRIVATE WLT_GXCONF_OUT="sd:/gxconf/gxtex.bin")
target_compile_options(wl_gxconf_gxtex PRIVATE -ffp-contract=off)
target_link_libraries(wl_gxconf_gxtex PRIVATE wl_xbox_gx wl_codec wl_platform)
wl_platform_trace_exits(wl_gxconf_gxtex)
ogc_create_dol(wl_gxconf_gxtex)
wl_add_hbc_package(wl_gxconf_gxtex NAME "GX texture conformance" CODER "WiiLibs" VERSION "${PROJECT_VERSION}"
    SHORT_DESCRIPTION "GX textures and copies against gxsoft"
    LONG_DESCRIPTION "Samples every texture format, filter, level of detail and indirect offset, copies the EFB in every format, writes sd:/gxconf/gxtex.bin, then returns to the channel."
    ICON_TEXT "WIILIBS" "GXTEX")
if(Python3_FOUND)
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/gxconf_sd)
    add_test(NAME wl_gxconf_dolphin
        COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/dolphin_run.py
            ${CMAKE_CURRENT_BINARY_DIR}/wl_gxconf.dol
            --until "GXCONF DONE" --fail "GXCONF FAIL" --seconds 120
            --sd ${CMAKE_CURRENT_BINARY_DIR}/gxconf_sd --sd-out ${CMAKE_CURRENT_BINARY_DIR}/gxconf_sd_out)
    set_tests_properties(wl_gxconf_dolphin PROPERTIES LABELS dolphin TIMEOUT 180)
endif()
# GX's pixel pipeline (the TEV, the alpha compare, blending and logic ops, dither, the depth compare, fog:
# xbox/tests/gpu/gxconf_tev.c) the same way, as wl_gxconf_tev.dol (ninja wl_gxconf_tev_hbc): the file
# sd:/gxconf/tev.bin, read by xbox/tools/gxconf_tev_compare.py against test_xbox_gxconf_tev's prediction.
add_executable(wl_gxconf_tev ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxconf_console.c
    ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxconf_tev.c)
target_compile_definitions(wl_gxconf_tev PRIVATE WLT_GXCONF_OUT="sd:/gxconf/tev.bin")
wl_target_defaults(wl_gxconf_tev DETERMINISTIC)
target_link_libraries(wl_gxconf_tev PRIVATE wl_xbox_gx wl_codec wl_platform)
wl_platform_trace_exits(wl_gxconf_tev)
ogc_create_dol(wl_gxconf_tev)
wl_add_hbc_package(wl_gxconf_tev NAME "GX pixel conformance" CODER "WiiLibs" VERSION "${PROJECT_VERSION}"
    SHORT_DESCRIPTION "GX pixel pipeline against gxsoft"
    LONG_DESCRIPTION "Draws the TEV, alpha compare, blending, dither, depth and fog cases and writes the EFB to sd:/gxconf/tev.bin, then returns to the channel."
    ICON_TEXT "WIILIBS" "GXTEV")
# GX's exact formulas by sweeps (xbox/tests/gpu/gxsweep.c) through the same driver: wl_gxconf_gxsweep.dol writes
# sd:/gxconf/gxsweep.bin; xbox/tools/gxsweep_fit.py reads it with test_xbox_gxsweep's design file
add_executable(wl_gxconf_gxsweep ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxconf_console.c ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxsweep.c)
wl_target_defaults(wl_gxconf_gxsweep DETERMINISTIC)
target_compile_definitions(wl_gxconf_gxsweep PRIVATE WLT_GXCONF_OUT="sd:/gxconf/gxsweep.bin")
target_link_libraries(wl_gxconf_gxsweep PRIVATE wl_xbox_gx wl_codec wl_platform)
wl_platform_trace_exits(wl_gxconf_gxsweep)
ogc_create_dol(wl_gxconf_gxsweep)
wl_add_hbc_package(wl_gxconf_gxsweep NAME "GX sweeps" CODER "WiiLibs" VERSION "${PROJECT_VERSION}"
    SHORT_DESCRIPTION "GX formulas by sweeps"
    LONG_DESCRIPTION "Draws sweeps of tiny primitives through the NV2A backend's GX set-up and writes the EFB to sd:/gxconf/gxsweep.bin, then returns to the channel."
    ICON_TEXT "WIILIBS" "GXSWEEP")
# the transform unit's cases (xbox/tests/gpu/gxxf.h) as wl_gxconf_gxxf.dol: the same driver and file format, the
# points drawn through libogc's transform unit state (gxxf_wii.c) into sd:/gxconf/gxxf.bin; ninja
# wl_gxconf_gxxf_hbc packages it. xbox/tools/gxxf_compare.py reads it against test_xbox_gxxf's variants.
add_executable(wl_gxconf_gxxf ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxconf_console.c
    ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxxf_cases.c ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxxf_model.c
    ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/gxxf_wii.c)
wl_target_defaults(wl_gxconf_gxxf DETERMINISTIC)
target_link_libraries(wl_gxconf_gxxf PRIVATE wl_codec wl_platform)
# (index_mtx hung GX on the console: passed over unless the app's argument is risky)
target_compile_definitions(wl_gxconf_gxxf PRIVATE WLT_GXCONF_OUT="sd:/gxconf/gxxf.bin" WLT_GXCONF_SKIP="index_mtx")
wl_platform_trace_exits(wl_gxconf_gxxf)
ogc_create_dol(wl_gxconf_gxxf)
wl_add_hbc_package(wl_gxconf_gxxf NAME "GX transform unit" CODER "WiiLibs" VERSION "${PROJECT_VERSION}"
    SHORT_DESCRIPTION "GX's transform unit against the SDK's model"
    LONG_DESCRIPTION "Draws points through GX's transform unit (matrices, lighting, texgens, vertex formats) and writes the EFB to sd:/gxconf/gxxf.bin, then returns to the channel."
    ICON_TEXT "WIILIBS" "GXXF")
# psqfetch: the d3d8 device's integer vertex types converted by quantized paired-single loads against C, every type and
# value (xbox/d3d8/tests/device/suite_d3d8_psq.c: "WLT SUITE d3d8_psq")
if(TARGET wl_xbox_d3d8)
    target_sources(wl_console_tests PRIVATE ${PROJECT_SOURCE_DIR}/xbox/d3d8/tests/device/suite_d3d8_psq.c)
    target_link_libraries(wl_console_tests PRIVATE wl_xbox_d3d8)
    target_compile_definitions(wl_console_tests PRIVATE WLT_D3D8_PSQ=1)
endif()
# slice: the d3d8 device's alpha-slice kernels by paired singles against C, every kind of number
# (xbox/d3d8/tests/device/suite_d3d8_slice.c: "WLT SUITE d3d8_slice")
if(TARGET wl_xbox_d3d8)
    target_sources(wl_console_tests PRIVATE ${PROJECT_SOURCE_DIR}/xbox/d3d8/tests/device/suite_d3d8_slice.c)
    target_link_libraries(wl_console_tests PRIVATE wl_xbox_d3d8)
    target_compile_definitions(wl_console_tests PRIVATE WLT_D3D8_SLICE=1)
endif()
# gen12: the synthetic vertex programs' batches as xbox/tools/xbox_vsh_codegen.c writes them and with --no-gen12, every
# output byte the same on the Gekko (xbox/tests/gpu/suite_vsh_gen12.c: "WLT SUITE vsh_gen12")
if(WL_HOST_C_COMPILER)
    set(vsh_g12_generated ${CMAKE_CURRENT_BINARY_DIR}/vsh_gen12_programs.c)
    set(vsh_g12_old_generated ${CMAKE_CURRENT_BINARY_DIR}/vsh_gen12_old_programs.c)
    # (and with --no-exact: the exact batches against the C of an instruction at a time, a NaN any NaN)
    set(vsh_g12_c_generated ${CMAKE_CURRENT_BINARY_DIR}/vsh_gen12_c_programs.c)
    add_custom_command(OUTPUT ${vsh_g12_generated} ${vsh_g12_old_generated} ${vsh_g12_c_generated}
        COMMAND ${vsh_tool} ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/vsh_programs.inc ${vsh_g12_generated} test_vsh_gen12_natives
        COMMAND ${vsh_tool} --no-gen12 ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/vsh_programs.inc ${vsh_g12_old_generated}
            test_vsh_gen12_old_natives
        COMMAND ${vsh_tool} --no-exact ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/vsh_programs.inc ${vsh_g12_c_generated}
            test_vsh_gen12_c_natives
        DEPENDS ${vsh_tool} ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/vsh_programs.inc
        VERBATIM)
    # (as a title's: -O2, no contraction)
    set_source_files_properties(${vsh_g12_generated} ${vsh_g12_old_generated} ${vsh_g12_c_generated} PROPERTIES
        COMPILE_OPTIONS "-O2;-ffp-contract=off;-w")
    target_sources(wl_console_tests PRIVATE ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/suite_vsh_gen12.c ${vsh_g12_generated}
        ${vsh_g12_old_generated} ${vsh_g12_c_generated})
    target_compile_definitions(wl_console_tests PRIVATE WLT_VSH_GEN12=1)
endif()
# pv3: the d3d8 device's per-vertex kernels by paired singles against C, every kind of number
# (xbox/d3d8/tests/device/suite_d3d8_pv3.c: "WLT SUITE d3d8_pv3")
if(TARGET wl_xbox_d3d8)
    target_sources(wl_console_tests PRIVATE ${PROJECT_SOURCE_DIR}/xbox/d3d8/tests/device/suite_d3d8_pv3.c)
    target_link_libraries(wl_console_tests PRIVATE wl_xbox_d3d8)
    target_compile_definitions(wl_console_tests PRIVATE WLT_D3D8_PV3=1)
endif()
# words2: the d3d8 device's bumped reflection's words by paired singles against C, every kind of number
# (xbox/d3d8/tests/device/suite_d3d8_words2.c: "WLT SUITE d3d8_words2")
if(TARGET wl_xbox_d3d8)
    target_sources(wl_console_tests PRIVATE ${PROJECT_SOURCE_DIR}/xbox/d3d8/tests/device/suite_d3d8_words2.c)
    target_compile_definitions(wl_console_tests PRIVATE WLT_D3D8_WORDS2=1)
endif()
