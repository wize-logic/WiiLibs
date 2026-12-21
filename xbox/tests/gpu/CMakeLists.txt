# SPDX-License-Identifier: MIT
if(NOT TARGET wl_xbox)
    return()
endif()
# the Xbox textures converted for GX (xbox_tex.h), against the reference cases (xbox_tex_cases.inc)
wl_add_test(test_xbox_tex SOURCES test_xbox_tex.c LIBS wl_xbox LABELS unit be)
wl_add_test(test_xbox_psh SOURCES test_xbox_psh.c LIBS wl_xbox LABELS unit be)
wl_add_test(test_xbox_psh_cache SOURCES test_xbox_psh_cache.c LIBS wl_xbox LABELS unit be)
wl_add_test(test_xbox_psh_bias SOURCES test_xbox_psh_bias.c LIBS wl_xbox LABELS unit be)
# the combiners' TEV programs against a reference NV2A model written from the XDK (psh_reference.c)
wl_add_test(test_psh_oracle SOURCES test_psh_oracle.c psh_reference.c LIBS wl_xbox LABELS unit be)
wl_add_test(test_xbox_nv2a SOURCES test_xbox_nv2a.c LIBS wl_xbox LABELS unit be)
# the register numbers against another public table, when one is checked out (test-only, read as text)
# (unset: the test passes with nothing to compare; xbox/recomp when vendored, as the e2e test in runtime/ takes it)
if(EXISTS ${PROJECT_SOURCE_DIR}/xbox/recomp/tools/recomp)
    set(wl_xbr_default ${PROJECT_SOURCE_DIR}/xbox/recomp)
else()
    set(wl_xbr_default "")
endif()
set(WL_XBOXRECOMP_DIR "${wl_xbr_default}" CACHE PATH "an xboxrecomp checkout for test_xbox_nv2a_regs")
wl_add_test(test_xbox_nv2a_regs SOURCES test_xbox_nv2a_regs.c LIBS wl_xbox LABELS unit be)
# the stencil: the software plane of the host reference and the depth layers GX gives it by (nv2a_stencil.c)
wl_add_test(test_xbox_nv2a_stencil SOURCES test_xbox_nv2a_stencil.c LIBS wl_xbox LABELS unit be)
target_compile_definitions(test_xbox_nv2a_regs PRIVATE
    WL_NV2A_REGS_MINE="${PROJECT_SOURCE_DIR}/xbox/gpu/nv2a_regs.h")
if(WL_XBOXRECOMP_DIR)
    target_compile_definitions(test_xbox_nv2a_regs PRIVATE
        WL_NV2A_REGS_THEIRS="${WL_XBOXRECOMP_DIR}/src/nv2a/nv2a_regs.h")
endif()
wl_add_test(test_xbox_nv2a_kelvin SOURCES test_xbox_nv2a_kelvin.c LIBS wl_xbox LABELS unit be)
wl_add_test(test_xbox_nv2a_fetch SOURCES test_xbox_nv2a_fetch.c LIBS wl_xbox LABELS unit be)
wl_add_test(test_xbox_nv2a_texture SOURCES test_xbox_nv2a_texture.c LIBS wl_xbox LABELS unit be)
# the texture checks (nv2a_texverify.h), each fault planted
wl_add_test(test_xbox_nv2a_texverify SOURCES test_xbox_nv2a_texverify.c LIBS wl_xbox LABELS unit be)
wl_add_test(test_xbox_nv2a_vcache SOURCES test_xbox_nv2a_vcache.c LIBS wl_xbox LABELS unit be)
wl_add_test(test_xbox_nv2a_gx SOURCES test_xbox_nv2a_gx.c LIBS wl_xbox_gx LABELS unit be)
# the draws by kind and the fallbacks' counters (xbox/gpu/nv2a_fallback.h) over the GX backend
wl_add_test(test_xbox_nv2a_fallback SOURCES test_xbox_nv2a_fallback.c LIBS wl_xbox_gx LABELS unit be)
# the geometry's checks (nv2a_geocheck.h): each fault planted and found by kind, clean frames with none
wl_add_test(test_xbox_nv2a_geocheck SOURCES test_xbox_nv2a_geocheck.c LIBS wl_xbox_gx LABELS unit be)
# the draw watch (nv2a_drawwatch.h): every draw's positions and box, a still draw's jump and gap
wl_add_test(test_xbox_nv2a_drawwatch SOURCES test_xbox_nv2a_drawwatch.c LIBS wl_xbox_gx LABELS unit be)
# What it costs, counted under qemu (tools/qemu_icount.py --per): bench_nv2a_drawwatch <frames of 500 draws> [off].
add_executable(bench_nv2a_drawwatch bench_nv2a_drawwatch.c)
wl_target_defaults(bench_nv2a_drawwatch)
target_link_libraries(bench_nv2a_drawwatch PRIVATE wl_xbox_gx)
add_test(NAME bench_nv2a_drawwatch_runs COMMAND bench_nv2a_drawwatch 2)
set_tests_properties(bench_nv2a_drawwatch_runs PROPERTIES LABELS "unit;be")
wl_add_test(test_xbox_nv2a_clip SOURCES test_xbox_nv2a_clip.c LIBS wl_xbox LABELS unit be)
# ...and again with nv2a_clip.c under AddressSanitizer, where the host's compiler has it: a cut polygon written
# past its buffer on the stack (far_corners_stay_within_the_cut) fails the run
if(NOT CMAKE_CROSSCOMPILING)
    include(CheckCSourceCompiles)
    set(CMAKE_REQUIRED_FLAGS -fsanitize=address)
    set(CMAKE_REQUIRED_LINK_OPTIONS -fsanitize=address)
    check_c_source_compiles("int main(void) { return 0; }" WL_HAVE_ASAN)
    unset(CMAKE_REQUIRED_FLAGS)
    unset(CMAKE_REQUIRED_LINK_OPTIONS)
    if(WL_HAVE_ASAN)
        wl_add_test(test_xbox_nv2a_clip_asan SOURCES test_xbox_nv2a_clip.c ${PROJECT_SOURCE_DIR}/xbox/gpu/nv2a_clip.c
            LIBS m LABELS unit)
        target_compile_options(test_xbox_nv2a_clip_asan PRIVATE -fsanitize=address -fno-omit-frame-pointer)
        target_link_options(test_xbox_nv2a_clip_asan PRIVATE -fsanitize=address)
    endif()
endif()
# an occlusion query's cell walk against the float loop it replaced (built as nv2a_query.c is: no contraction)
wl_add_test(test_xbox_nv2a_query SOURCES test_xbox_nv2a_query.c LIBS wl_xbox LABELS unit be)
target_compile_options(test_xbox_nv2a_query PRIVATE -ffp-contract=off)
# the backend's vertex prefetch (dcbt on the Wii): nv2a_gx.c and nv2a_kelvin.c (the fetch plans' areas) built
# again with each line asked for recorded (WL_NV2A_PREFETCH_RECORD), on every target (wl_xbox's own
# nv2a_kelvin object is then never linked)
wl_add_test(test_xbox_nv2a_prefetch SOURCES test_xbox_nv2a_prefetch.c ${PROJECT_SOURCE_DIR}/xbox/gpu/nv2a_gx.c
    ${PROJECT_SOURCE_DIR}/xbox/gpu/nv2a_kelvin.c
    LIBS wl_xbox wl_platform LABELS unit be)
wl_target_defaults(test_xbox_nv2a_prefetch DETERMINISTIC)
target_compile_definitions(test_xbox_nv2a_prefetch PRIVATE WL_NV2A_PREFETCH_RECORD)
# the ring of made vertices' slots (nv2a_gx.c's made_place, made_slots, made_flush): the file built into
# the test itself, its static functions driven draw by draw
wl_add_test(test_xbox_nv2a_ring SOURCES test_xbox_nv2a_ring.c LIBS wl_xbox wl_platform LABELS unit be)
wl_target_defaults(test_xbox_nv2a_ring DETERMINISTIC)
# the raster state's mappings from values alone (nv2a_raster.c), linked without the rest of wl_xbox as a
# Direct3D device's harness links it (OpenCE-Wii's draw bench)
wl_add_test(test_xbox_nv2a_raster SOURCES test_xbox_nv2a_raster.c ${PROJECT_SOURCE_DIR}/xbox/gpu/nv2a_raster.c
    LIBS wl_base LABELS unit be)
# a reference model of the NV2A's blending against GX's blender running nv2a_raster.c's forms (MAX's two passes)
wl_add_test(test_xbox_nv2a_blend SOURCES test_xbox_nv2a_blend.c ${PROJECT_SOURCE_DIR}/xbox/gpu/nv2a_raster.c
    LIBS wl_base LABELS unit be)
# the GX backend drawn by the host's software GX (wl/gxsoft): the console suite's frames and pixel
# tests; and the replay tool over the capture it writes
if(TARGET wl_gxsoft)
    wl_add_test(test_xbox_nv2a_pixels SOURCES test_xbox_nv2a_pixels.c suite_nv2a.c LIBS wl_xbox_gx wl_gxsoft
        LABELS unit be)
    # the stencil oracle: the reference model of the NV2A's stencil (XDK 3911's D3DRS_STENCIL*) against the
    # GX path, a synthetic frame's draws replayed through both (xbox_nv2a_stencil runs it over captures)
    wl_add_test(test_xbox_nv2a_stencil_oracle SOURCES test_xbox_nv2a_stencil_oracle.c nv2a_stencil_oracle.c
        nv2a_stencil_model.c LIBS wl_xbox_gx wl_gxsoft LABELS unit be)
    # the GX conformance cases (gxconf.c) on the software GX: the prediction of the console's wl_gxconf.dol, in
    # both clip models, for xbox/tools/gxconf_compare.py
    wl_add_test(test_xbox_gxconf SOURCES test_xbox_gxconf.c gxconf.c gxconf_vcache.c LIBS wl_xbox_gx wl_gxsoft wl_codec
        LABELS unit be ARGS ${CMAKE_CURRENT_BINARY_DIR}/gxconf_float.bin ${CMAKE_CURRENT_BINARY_DIR}/gxconf_hw.bin)
    target_compile_options(test_xbox_gxconf PRIVATE -ffp-contract=off)
    set_tests_properties(test_xbox_gxconf PROPERTIES FIXTURES_SETUP gxconf_prediction)
    # the GX texture conformance cases (gxconf_tex.c): the prediction of the console's wl_gxconf_gxtex.dol, for
    # xbox/tools/gxtex_compare.py
    wl_add_test(test_xbox_gxconf_tex SOURCES test_xbox_gxconf_tex.c gxconf_tex.c LIBS wl_xbox_gx wl_gxsoft wl_codec
        LABELS unit be ARGS ${CMAKE_CURRENT_BINARY_DIR}/gxtex_host.bin)
    target_compile_options(test_xbox_gxconf_tex PRIVATE -ffp-contract=off)
    set_tests_properties(test_xbox_gxconf_tex PROPERTIES FIXTURES_SETUP gxtex_prediction)
    # GX's pixel pipeline cases (gxconf_tev.c) on the software GX: the prediction of wl_gxconf_tev.dol and the
    # slots' labels, for xbox/tools/gxconf_tev_compare.py
    wl_add_test(test_xbox_gxconf_tev SOURCES test_xbox_gxconf_tev.c gxconf_tev.c LIBS wl_xbox_gx wl_gxsoft wl_codec
        LABELS unit be ARGS ${CMAKE_CURRENT_BINARY_DIR}/gxconf_tev.bin ${CMAKE_CURRENT_BINARY_DIR}/gxconf_tev_labels.txt)
    target_compile_options(test_xbox_gxconf_tev PRIVATE -ffp-contract=off)
    set_tests_properties(test_xbox_gxconf_tev PROPERTIES FIXTURES_SETUP gxconf_tev_prediction)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_FOUND AND WL_PLATFORM STREQUAL "host")
        # the pixel cases' comparison over the prediction: itself the same everywhere, and a planted change found
        # in its slot
        add_test(NAME xbox_gxconf_tev_compare
            COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/xbox/tools/gxconf_tev_compare.py --selftest
                ${CMAKE_CURRENT_BINARY_DIR}/gxconf_tev.bin ${CMAKE_CURRENT_BINARY_DIR}/gxconf_tev_labels.txt)
        set_tests_properties(xbox_gxconf_tev_compare PROPERTIES LABELS unit FIXTURES_REQUIRED gxconf_tev_prediction)
        # the comparison tool over the two predictions: a file against itself is the same, and the console clip
        # model's colours differ from the default model's in the cases across w = 0 and nowhere in front of the eye
        add_test(NAME xbox_gxconf_compare
            COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/xbox/tools/gxconf_compare.py --selftest
                ${CMAKE_CURRENT_BINARY_DIR}/gxconf_float.bin ${CMAKE_CURRENT_BINARY_DIR}/gxconf_hw.bin)
        set_tests_properties(xbox_gxconf_compare PROPERTIES LABELS unit FIXTURES_REQUIRED gxconf_prediction)
        # the texture cases' comparison over the host's prediction: the same against itself, its decoders' checks
        add_test(NAME xbox_gxtex_compare
            COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/xbox/tools/gxtex_compare.py --selftest
                ${CMAKE_CURRENT_BINARY_DIR}/gxtex_host.bin)
        set_tests_properties(xbox_gxtex_compare PROPERTIES LABELS unit FIXTURES_REQUIRED gxtex_prediction)
    endif()
    # the GX sweeps (gxsweep.c): gxsoft's prediction of wl_gxconf_gxsweep.dol and the design file of every draw,
    # for xbox/tools/gxsweep_fit.py, whose self-test reads gxsoft's own formulas back from them
    wl_add_test(test_xbox_gxsweep SOURCES test_xbox_gxsweep.c gxsweep.c LIBS wl_xbox_gx wl_gxsoft
        LABELS unit be ARGS ${CMAKE_CURRENT_BINARY_DIR}/gxsweep_hw.bin ${CMAKE_CURRENT_BINARY_DIR}/gxsweep_design.txt)
    target_compile_options(test_xbox_gxsweep PRIVATE -ffp-contract=off)
    set_tests_properties(test_xbox_gxsweep PROPERTIES FIXTURES_SETUP gxsweep_prediction)
    if(Python3_FOUND AND WL_PLATFORM STREQUAL "host")
        add_test(NAME xbox_gxsweep_fit
            COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/xbox/tools/gxsweep_fit.py --selftest
                ${CMAKE_CURRENT_BINARY_DIR}/gxsweep_hw.bin ${CMAKE_CURRENT_BINARY_DIR}/gxsweep_design.txt)
        set_tests_properties(xbox_gxsweep_fit PROPERTIES LABELS unit FIXTURES_REQUIRED gxsweep_prediction)
    endif()
    # the transform unit's cases (gxxf.h) on the SDK's model: the predictions of wl_gxconf_gxxf.dol, a file a
    # variant (gxxf_v0.bin ..), for xbox/tools/gxxf_compare.py
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/gxxf)
    wl_add_test(test_xbox_gxxf SOURCES test_xbox_gxxf.c gxxf_cases.c gxxf_model.c gxxf_host.c
        LIBS wl_gxsoft wl_codec LABELS unit be ARGS ${CMAKE_CURRENT_BINARY_DIR}/gxxf)
    target_compile_options(test_xbox_gxxf PRIVATE -ffp-contract=off)
    set_tests_properties(test_xbox_gxxf PROPERTIES FIXTURES_SETUP gxxf_prediction)
    if(Python3_FOUND AND WL_PLATFORM STREQUAL "host")
        # the comparison tool over the predictions: v0 against itself is the same, v0 and v1 (INTEGER) differ in
        # lit_matamb, where v1's file is matched by v1
        add_test(NAME xbox_gxxf_compare
            COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/xbox/tools/gxxf_compare.py --selftest
                ${CMAKE_CURRENT_BINARY_DIR}/gxxf)
        set_tests_properties(xbox_gxxf_compare PROPERTIES LABELS unit FIXTURES_REQUIRED gxxf_prediction)
    endif()
endif()
if(WL_PLATFORM STREQUAL "host")
    set(nv2a_capture ${CMAKE_CURRENT_BINARY_DIR}/nv2a_test.capture)
    set_tests_properties(test_xbox_nv2a_pixels PROPERTIES ENVIRONMENT "WL_NV2A_CAPTURE_OUT=${nv2a_capture}"
        FIXTURES_SETUP nv2a_capture)
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/nv2a_replay)
    add_test(NAME xbox_nv2a_replay COMMAND xbox_nv2a_replay ${nv2a_capture} -v --png-gx ${CMAKE_CURRENT_BINARY_DIR}/nv2a_replay
        --programs ${CMAKE_CURRENT_BINARY_DIR}/nv2a_replay/programs.inc)
    set_tests_properties(xbox_nv2a_replay PROPERTIES LABELS unit FIXTURES_REQUIRED nv2a_capture
        PASS_REGULAR_EXPRESSION "frame_0000.png.*2 draws.*software GX: [0-9]+ primitives")
    # the replay streamed into a caller's memory (as the runtime's capture bench makes it) is the same
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/nv2a_replay_stream)
    add_test(NAME xbox_nv2a_replay_stream COMMAND ${CMAKE_COMMAND} -DTOOL=$<TARGET_FILE:xbox_nv2a_replay>
        -DCAPTURE=${nv2a_capture} -DDIR=${CMAKE_CURRENT_BINARY_DIR}/nv2a_replay_stream
        -P ${CMAKE_CURRENT_SOURCE_DIR}/replay_stream.cmake)
    set_tests_properties(xbox_nv2a_replay_stream PROPERTIES LABELS unit FIXTURES_REQUIRED nv2a_capture)
endif()
wl_add_test(test_xbox_vsh SOURCES test_xbox_vsh.c LIBS wl_xbox LABELS unit be)
target_include_directories(test_xbox_vsh PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

# the synthetic programs (vsh_programs.inc) compiled ahead of time by xbox/tools/xbox_vsh_codegen.c (run
# under the cross-compiling emulator on ppc-be), against the interpreter
set(vsh_generated ${CMAKE_CURRENT_BINARY_DIR}/vsh_programs.c)
add_custom_command(OUTPUT ${vsh_generated}
    COMMAND xbox_vsh_codegen --colors-positions ${CMAKE_CURRENT_SOURCE_DIR}/vsh_programs.inc ${vsh_generated} test_vsh_natives
    DEPENDS xbox_vsh_codegen ${CMAKE_CURRENT_SOURCE_DIR}/vsh_programs.inc
    VERBATIM)
# the batch interpreter against the plain one, on random programs
wl_add_test(test_xbox_vsh_batch SOURCES test_xbox_vsh_batch.c LIBS wl_xbox LABELS unit be)
target_include_directories(test_xbox_vsh_batch PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
wl_add_test(test_xbox_vsh_native SOURCES test_xbox_vsh_native.c ${vsh_generated} LIBS wl_xbox LABELS unit be)
target_include_directories(test_xbox_vsh_native PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# the same programs' paired-single code, the Wii's (WL_XBOX_VSH_PS), emulated in C
# (vsh_ps_emulate.py, on the build machine), against the interpreter within the console suite's
# tolerance (suite_vsh_ps.c, which the console runs on the Gekko)
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    # (Broadway's estimates and single-precision rounding, which the emulation calls: xbox/runtime/fpest.h)
    set(vsh_fpest ${PROJECT_SOURCE_DIR}/xbox/runtime/fpest.c)
    set(vsh_ps_generated ${CMAKE_CURRENT_BINARY_DIR}/vsh_ps_programs.c)
    set(vsh_ps_emulated ${CMAKE_CURRENT_BINARY_DIR}/vsh_ps_emulated.c)
    add_custom_command(OUTPUT ${vsh_ps_emulated}
        COMMAND xbox_vsh_codegen ${CMAKE_CURRENT_SOURCE_DIR}/vsh_programs.inc ${vsh_ps_generated} test_vsh_ps_natives
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/vsh_ps_emulate.py ${vsh_ps_generated} ${vsh_ps_emulated}
        DEPENDS xbox_vsh_codegen ${CMAKE_CURRENT_SOURCE_DIR}/vsh_programs.inc ${CMAKE_CURRENT_SOURCE_DIR}/vsh_ps_emulate.py
        VERBATIM)
    set_source_files_properties(${vsh_ps_emulated} PROPERTIES COMPILE_OPTIONS "-w")
    wl_add_test(test_xbox_vsh_ps SOURCES test_xbox_vsh_ps.c suite_vsh_ps.c ${vsh_ps_emulated} ${vsh_fpest} LIBS wl_xbox LABELS unit be)
    target_include_directories(test_xbox_vsh_ps PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    # gen12 (xbox/tools/xbox_vsh_pairs.c): the same programs' batches as the codegen writes them and with
    # --no-gen12, both emulated, every output byte compared (suite_vsh_gen12.c, which the console runs too).
    # At -O0: two NaNs' product or sum takes the sign the host's compiler puts first, which -O3 may swap in
    # one file and not the other; the Gekko's rule (frA first) is the instruction's
    set(vsh_g12_generated ${CMAKE_CURRENT_BINARY_DIR}/vsh_gen12_programs.c)
    set(vsh_g12_old_generated ${CMAKE_CURRENT_BINARY_DIR}/vsh_gen12_old_programs.c)
    # And with --no-exact (the C of an instruction at a time for the programs whose registers run out: the exact
    # batches against it), the instructions the emulation runs counted in the default's and that one's.
    set(vsh_g12_emulated ${CMAKE_CURRENT_BINARY_DIR}/vsh_gen12_emulated.c)
    set(vsh_g12_old_emulated ${CMAKE_CURRENT_BINARY_DIR}/vsh_gen12_old_emulated.c)
    set(vsh_g12_c_generated ${CMAKE_CURRENT_BINARY_DIR}/vsh_gen12_c_programs.c)
    set(vsh_g12_c_emulated ${CMAKE_CURRENT_BINARY_DIR}/vsh_gen12_c_emulated.c)
    add_custom_command(OUTPUT ${vsh_g12_emulated} ${vsh_g12_old_emulated} ${vsh_g12_c_emulated}
        COMMAND xbox_vsh_codegen ${CMAKE_CURRENT_SOURCE_DIR}/vsh_programs.inc ${vsh_g12_generated} test_vsh_gen12_natives
        COMMAND xbox_vsh_codegen --no-gen12 ${CMAKE_CURRENT_SOURCE_DIR}/vsh_programs.inc ${vsh_g12_old_generated}
            test_vsh_gen12_old_natives
        COMMAND xbox_vsh_codegen --no-exact ${CMAKE_CURRENT_SOURCE_DIR}/vsh_programs.inc ${vsh_g12_c_generated}
            test_vsh_gen12_c_natives
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/vsh_ps_emulate.py ${vsh_g12_generated} ${vsh_g12_emulated}
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/vsh_ps_emulate.py ${vsh_g12_old_generated}
            ${vsh_g12_old_emulated}
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/vsh_ps_emulate.py ${vsh_g12_c_generated}
            ${vsh_g12_c_emulated}
        DEPENDS xbox_vsh_codegen ${CMAKE_CURRENT_SOURCE_DIR}/vsh_programs.inc ${CMAKE_CURRENT_SOURCE_DIR}/vsh_ps_emulate.py
        VERBATIM)
    set_source_files_properties(${vsh_g12_emulated} ${vsh_g12_old_emulated} ${vsh_g12_c_emulated} PROPERTIES
        COMPILE_OPTIONS "-w;-O0;-ffp-contract=off")
    set_source_files_properties(${vsh_g12_emulated} PROPERTIES COMPILE_DEFINITIONS "EMU_COUNT=wlt_g12_ticks_new")
    set_source_files_properties(${vsh_g12_c_emulated} PROPERTIES COMPILE_DEFINITIONS "EMU_COUNT=wlt_g12_ticks_c")
    wl_add_test(test_xbox_vsh_gen12 SOURCES test_xbox_vsh_gen12.c suite_vsh_gen12.c ${vsh_g12_emulated}
        ${vsh_g12_old_emulated} ${vsh_g12_c_emulated} ${vsh_fpest} LIBS wl_xbox LABELS unit be)
    target_include_directories(test_xbox_vsh_gen12 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_definitions(test_xbox_vsh_gen12 PRIVATE WLT_VSH_GEN12_TICKS=1)
    # a fused batch (--fused vsh_fused_forms.txt) emulated as Broadway runs it, against the general
    # path's words
    set(vsh_fused_generated ${CMAKE_CURRENT_BINARY_DIR}/vsh_fused_programs.c)
    set(vsh_fused_emulated ${CMAKE_CURRENT_BINARY_DIR}/vsh_fused_emulated.c)
    add_custom_command(OUTPUT ${vsh_fused_emulated}
        COMMAND xbox_vsh_codegen --fused ${CMAKE_CURRENT_SOURCE_DIR}/vsh_fused_forms.txt
            ${CMAKE_CURRENT_SOURCE_DIR}/vsh_programs.inc ${vsh_fused_generated} test_vsh_fused_natives
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/vsh_ps_emulate.py ${vsh_fused_generated} ${vsh_fused_emulated}
        DEPENDS xbox_vsh_codegen ${CMAKE_CURRENT_SOURCE_DIR}/vsh_programs.inc ${CMAKE_CURRENT_SOURCE_DIR}/vsh_fused_forms.txt
            ${CMAKE_CURRENT_SOURCE_DIR}/vsh_ps_emulate.py
        VERBATIM)
    set_source_files_properties(${vsh_fused_emulated} PROPERTIES COMPILE_OPTIONS "-w;-ffp-contract=off")
    wl_add_test(test_xbox_vsh_fused SOURCES test_xbox_vsh_fused.c ${vsh_fused_emulated} ${vsh_fpest} LIBS wl_xbox LABELS unit be)
    # the GPU path's trace (nv2a_fptrace.h): the same programs' batch, fused form, colours and positions recorded and
    # made again
    wl_add_test(test_xbox_nv2a_fptrace SOURCES test_xbox_nv2a_fptrace.c ${vsh_fused_emulated} ${vsh_fpest} LIBS wl_xbox LABELS unit be)
    target_include_directories(test_xbox_nv2a_fptrace PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    # (and with --spill: a skinned form's kept blend in memory, as the forms whose registers run out)
    set(vsh_spill_generated ${CMAKE_CURRENT_BINARY_DIR}/vsh_spill_programs.c)
    set(vsh_spill_emulated ${CMAKE_CURRENT_BINARY_DIR}/vsh_spill_emulated.c)
    add_custom_command(OUTPUT ${vsh_spill_emulated}
        COMMAND xbox_vsh_codegen --spill --fused ${CMAKE_CURRENT_SOURCE_DIR}/vsh_fused_forms.txt
            ${CMAKE_CURRENT_SOURCE_DIR}/vsh_programs.inc ${vsh_spill_generated} test_vsh_fused_natives
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/vsh_ps_emulate.py ${vsh_spill_generated} ${vsh_spill_emulated}
        DEPENDS xbox_vsh_codegen ${CMAKE_CURRENT_SOURCE_DIR}/vsh_programs.inc ${CMAKE_CURRENT_SOURCE_DIR}/vsh_fused_forms.txt
            ${CMAKE_CURRENT_SOURCE_DIR}/vsh_ps_emulate.py
        VERBATIM)
    set_source_files_properties(${vsh_spill_emulated} PROPERTIES COMPILE_OPTIONS "-w;-ffp-contract=off")
    wl_add_test(test_xbox_vsh_fused_spill SOURCES test_xbox_vsh_fused.c ${vsh_spill_emulated} ${vsh_fpest} LIBS wl_xbox LABELS unit be)
endif()
# the GPU's flight recorder (nv2a_flight.h): its ring, a fault's draw, the dump's text, the faults held a kind once
wl_add_test(test_xbox_nv2a_flight SOURCES test_xbox_nv2a_flight.c LIBS wl_xbox LABELS unit be)
# What the flight recorder costs a draw, counted under qemu (tools/qemu_icount.py --per): bench_nv2a_flight <frames of 500 draws>.
add_executable(bench_nv2a_flight bench_nv2a_flight.c)
wl_target_defaults(bench_nv2a_flight)
target_link_libraries(bench_nv2a_flight PRIVATE wl_xbox)
add_test(NAME bench_nv2a_flight_runs COMMAND bench_nv2a_flight 2)
set_tests_properties(bench_nv2a_flight_runs PROPERTIES LABELS "unit;be")
# the console GX recording player (xbox/tools/gxfifo_player.h) on a synthetic recording: a triangle, a picture copy
if(TARGET wl_gxfifo_player)
    wl_add_test(test_gxfifo_player SOURCES test_gxfifo_player.c LIBS wl_gxfifo_player LABELS unit be)
endif()
