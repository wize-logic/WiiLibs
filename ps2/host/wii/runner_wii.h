// SPDX-License-Identifier: MIT
// The Wii runner's console pieces (ps2/host/wii/README.md).
#ifndef WL_PS2_RUNNER_WII_H
#define WL_PS2_RUNNER_WII_H

#include <stddef.h>
#include <stdint.h>

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

// Where the guest's big memories are (guest_mem_wii.c): the bottom of MEM2's arena, from
// WL_PS2_MEM2_BASE up (unsuffixed: guest_mem_wii.c hands them to the assembler). The runtime is built with PS2_GUEST_MEMORY_EXTERNAL and its arrays are
// symbols at these addresses, so its code addresses them as it does its own arrays.
#define WL_PS2_MEM2_BASE 0x90100000
#define WL_PS2_EE_RAM_AT WL_PS2_MEM2_BASE             // 32 MB + 64 (ps2::g_ram)
#define WL_PS2_GS_VRAM_AT (WL_PS2_EE_RAM_AT + 0x02000040) // 4 MB (ps2::gs::g_vram)
#define WL_PS2_IOP_RAM_AT (WL_PS2_GS_VRAM_AT + 0x00400000) // 2 MB + 16, kept 2 MB + 64 (ps2::iop::g_ram)
#define WL_PS2_SPR_AT (WL_PS2_IOP_RAM_AT + 0x00200040)     // 16 KB (ps2::g_spr)
#define WL_PS2_MEM2_END (WL_PS2_SPR_AT + 0x00004000)

// Reserves [WL_PS2_MEM2_BASE, WL_PS2_MEM2_END) of MEM2 (wl_platform_mem_claim_fixed) and zeroes
// it; the first thing main does, before wl_mem_init and before anything spills into MEM2.
WlResult wl_ps2_guest_mem_place(void);

// stdout and stderr as log lines (stdio_log_wii.c).
void wl_ps2_stdio_to_log(void);

#ifdef __cplusplus
}
#endif

#endif
