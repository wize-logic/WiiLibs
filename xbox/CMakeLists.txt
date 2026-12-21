# SPDX-License-Identifier: MIT
# The Xbox side of WiiLibs (README.md here): a recompiled Xbox title's machine on the Wii. Added by the
# top level after the general libraries (wl/), which it builds on; the tests are xbox/tests/, added
# after the general tests. Order matters only for dependencies.
add_subdirectory(gpu)      # wl_xbox, wl_xbox_gx: the NV2A and its draws on GX
add_subdirectory(apu)      # wl_xboxapu: the MCPX's audio processor and AC'97
add_subdirectory(runtime)  # wl_xboxrt, wl_xboxrt_boot, wl_xboxrt_main: the recompiled title's machine
add_subdirectory(kernel)   # wl_xboxkrnl: the Xbox kernel's exports
add_subdirectory(d3d8)     # wl_xbox_d3d8*: Direct3D 8 replaced on GX (the replacement path, apart from gpu/)
add_subdirectory(tools)    # xbox_nv2a_replay, xbox_vsh_codegen (host tools)
