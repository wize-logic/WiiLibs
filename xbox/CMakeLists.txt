# SPDX-License-Identifier: MIT
# The Xbox side of WiiLibs (README.md here): a recompiled Xbox title's machine on the Wii. Added by the
# top level after the general libraries (wl/), which it builds on; the tests are xbox/tests/, added
# after the general tests. Order matters only for dependencies.
add_subdirectory(gpu)      # wl_xbox, wl_xbox_gx: the NV2A and its draws on GX
add_subdirectory(apu)      # wl_xboxapu: the MCPX's audio processor and AC'97
