# SPDX-License-Identifier: MIT
# wl_xbox_d3d8: the replacement's device (xbox/d3d8/d3d8.h, device.h) on wl/platform's GX layer: the fixed
# function and the texture stages as GX's transform unit and TEV, vertex programs run on the processor
# (xbox/gpu/vsh.h), pixel shaders through xbox/gpu/psh.h, textures by xbox/gpu/xbox_tex.h. Builds everywhere;
# on the host the GX layer draws nothing unless wl/gxsoft is attached (the tests attach it).
add_library(wl_xbox_d3d8 STATIC device.c memory.c raster.c vertex.c draw.c batch.c combine.c texture.c target.c texture_cube.c stencil.c
            light.c program.c program_light.c vbcache.c fetchcache.c keyed.c dlist.c skin_memo.c)
wl_target_defaults(wl_xbox_d3d8 DETERMINISTIC)
wl_gpu_path(wl_xbox_d3d8)
target_link_libraries(wl_xbox_d3d8 PUBLIC wl_xbox wl_platform wl_codec m)
add_library(WiiLibs::xbox_d3d8 ALIAS wl_xbox_d3d8)
