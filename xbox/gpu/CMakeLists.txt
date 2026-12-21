# SPDX-License-Identifier: MIT
# wl_xbox: what a port of an Xbox (Direct3D 8) game needs of the NV2A on GX: its pixel shaders'
# register combiners translated to TEV programs (psh.h, with a cache of them: psh_cache.h) and its
# vertex programs decoded, analysed and run on the processor (vsh.h, with the programs compiled
# ahead of time by xbox/tools/xbox_vsh_codegen.c: vsh_native.h); and the NV2A as a device that runs a
# title's push buffers (nv2a.h: the MMIO registers, the pusher and puller, the 3D state, vertex
# fetch, captures), the textures converted for GX and kept, the processor's vertex pipeline and a
# recorder. Builds everywhere; no fused multiply-adds,
# so a vertex program gives the same bits on every target, interpreted or compiled.
add_library(wl_xbox STATIC psh.c psh_bias.c psh_cache.c vsh.c xbox_tex.c
    nv2a.c nv2a_kelvin.c nv2a_capture.c nv2a_texture.c nv2a_texcache.c nv2a_texguard.c nv2a_arenaguard.c nv2a_bufguard.c nv2a_textrace.c nv2a_texverify.c nv2a_vcache.c nv2a_pipeline.c nv2a_raster.c nv2a_record.c nv2a_stencil.c
    nv2a_geocheck.c nv2a_flight.c nv2a_clip.c nv2a_fptrace.c nv2a_drawwatch.c nv2a_fallback.c nv2a_query.c)
wl_target_defaults(wl_xbox DETERMINISTIC)
wl_gpu_path(wl_xbox)
target_link_libraries(wl_xbox PUBLIC wl_platform wl_gfx wl_codec m)
add_library(WiiLibs::xbox ALIAS wl_xbox)

# wl_xbox_gx: the NV2A's draws on GX (nv2a_gx.h), through wl/platform's direct GX layer: libogc on the
# Wii, the host's recorder elsewhere
add_library(wl_xbox_gx STATIC nv2a_gx.c)
wl_target_defaults(wl_xbox_gx DETERMINISTIC)
wl_gpu_path(wl_xbox_gx)
target_link_libraries(wl_xbox_gx PUBLIC wl_xbox wl_platform)
# (a diagnostic build: each fused batch run the general way too, the first word that differs in a draw
# logged; the Wii's flags stay the toolchain's, which -DCMAKE_C_FLAGS would replace)
option(WL_XBOX_FUSED_CHECK "Check each fused vertex batch against the general path (slow; logs differences)" OFF)
if(WL_XBOX_FUSED_CHECK)
    target_compile_definitions(wl_xbox_gx PRIVATE WL_XBOX_FUSED_CHECK)
endif()
add_library(WiiLibs::xbox_gx ALIAS wl_xbox_gx)

# the build's identity in every capture and in the replay's report (nv2a_capture.h's wl_nv2a_build_id): the
# header made again at each build, rewritten only when the commit (or "-dirty") changes
set(WL_XBOX_BUILD_ID_H "${CMAKE_CURRENT_BINARY_DIR}/generated/wl_nv2a_build_id.h")
add_custom_target(wl_xbox_build_id
    COMMAND "${CMAKE_COMMAND}" -DSRC=${CMAKE_CURRENT_SOURCE_DIR} -DOUT=${WL_XBOX_BUILD_ID_H}
            -P "${CMAKE_CURRENT_SOURCE_DIR}/build_id.cmake"
    BYPRODUCTS "${WL_XBOX_BUILD_ID_H}"
    COMMENT "" VERBATIM)
add_dependencies(wl_xbox wl_xbox_build_id)
target_include_directories(wl_xbox PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")

