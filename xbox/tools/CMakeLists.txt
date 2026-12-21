# SPDX-License-Identifier: MIT
# the vertex program compiler, a host tool (it includes vsh.c for its decoder's internals), and the
# NV2A capture's replay (xbox/tools/xbox_nv2a_replay.c: the GX backend drawn by the host's software GX)
if(NOT WL_PLATFORM STREQUAL "wii")
    add_executable(xbox_nv2a_replay xbox_nv2a_replay.c)
    wl_target_defaults(xbox_nv2a_replay)
    target_link_libraries(xbox_nv2a_replay PRIVATE wl_xbox wl_xbox_gx wl_gxsoft wl_gxtex)
    # the console's GX recording (wl/platform/gx_record.h) played through the software GX and compared with the
    # console's picture of the frame (gxfifo_player.h); the player apart, for xbox/tests/tools' test of it; with what the
    # console's player (wl_gxplay.dol) sends GX for a play (gxfifo_stream.h)
    add_library(wl_gxfifo_player STATIC gxfifo_player.c gxfifo_stream.c gxfifo_tmem.c gxfifo_vcache.c)
    wl_target_defaults(wl_gxfifo_player)
    target_link_libraries(wl_gxfifo_player PUBLIC wl_gxsoft wl_platform)
    add_executable(gxfifo_play gxfifo_play.c)
    wl_target_defaults(gxfifo_play)
    target_link_libraries(gxfifo_play PRIVATE wl_gxfifo_player wl_gxtex)
    # the stencil oracle over captures: the census of their stencil states and the GX path's pixels against
    # the reference model's (xbox/tests/gpu/nv2a_stencil_oracle.h)
    add_executable(xbox_nv2a_stencil xbox_nv2a_stencil.c ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/nv2a_stencil_oracle.c
        ${PROJECT_SOURCE_DIR}/xbox/tests/gpu/nv2a_stencil_model.c)
    wl_target_defaults(xbox_nv2a_stencil)
    target_link_libraries(xbox_nv2a_stencil PRIVATE wl_xbox wl_xbox_gx wl_gxsoft wl_gxtex)
    # the console's sampled GPU arithmetic made again on the host (xbox/gpu/nv2a_fptrace.h; fptrace_check.py)
    add_executable(xbox_fptrace_check xbox_fptrace_check.c)
    wl_target_defaults(xbox_fptrace_check DETERMINISTIC)
    target_link_libraries(xbox_fptrace_check PRIVATE wl_xbox)
    add_executable(xbox_vsh_codegen xbox_vsh_codegen.c)
    wl_target_defaults(xbox_vsh_codegen DETERMINISTIC)
    target_link_libraries(xbox_vsh_codegen PRIVATE wl_gfx m)
endif()
