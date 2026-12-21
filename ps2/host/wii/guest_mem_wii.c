// SPDX-License-Identifier: MIT
// The guest's memories for a runtime built with PS2_GUEST_MEMORY_EXTERNAL (its patch 0080): the
// EE's 32 MB, the GS's 4 MB, the IOP's 2 MB and the scratchpad as absolute symbols in MEM2 (MEM1's
// 24 MB could not hold them beside the program), the vector units' 40 KB as ordinary arrays in
// MEM1. The names are the runtime's C++ ones; a wrong one fails the link.
#include <string.h>

#include "ps2/host/wii/runner_wii.h"
#include "wl/platform/platform.h"

#define STR2(x) #x
#define STR(x) STR2(x)
#define PLACE(sym, at) ".globl " sym "\n\t.set " sym ", " STR(at) "\n\t"

__asm__(PLACE("_ZN3ps25g_ramE", WL_PS2_EE_RAM_AT)
        PLACE("_ZN3ps22gs6g_vramE", WL_PS2_GS_VRAM_AT)
        PLACE("_ZN3ps23iop5g_ramE", WL_PS2_IOP_RAM_AT)
        PLACE("_ZN3ps25g_sprE", WL_PS2_SPR_AT));

// ps2::g_vu0_code, g_vu0_mem, g_vu1_code, g_vu1_mem (the runtime's hw.hpp)
__attribute__((aligned(64))) uint8_t wl_ps2_vu0_code[4096] __asm__("_ZN3ps210g_vu0_codeE");
__attribute__((aligned(64))) uint8_t wl_ps2_vu0_mem[4096] __asm__("_ZN3ps29g_vu0_memE");
__attribute__((aligned(64))) uint8_t wl_ps2_vu1_code[16384] __asm__("_ZN3ps210g_vu1_codeE");
__attribute__((aligned(64))) uint8_t wl_ps2_vu1_mem[16384] __asm__("_ZN3ps29g_vu1_memE");

_Static_assert((WL_PS2_GS_VRAM_AT & 63u) == 0u && (WL_PS2_IOP_RAM_AT & 63u) == 0u && (WL_PS2_SPR_AT & 63u) == 0u,
               "the runtime's arrays are 64-byte aligned");

WlResult wl_ps2_guest_mem_place(void) {
    WlResult r = wl_platform_mem_claim_fixed(WL_MEM2, (void *)(uintptr_t)WL_PS2_MEM2_BASE,
                                             WL_PS2_MEM2_END - WL_PS2_MEM2_BASE);
    if (r != WL_OK) {
        return r;
    }
    memset((void *)(uintptr_t)WL_PS2_MEM2_BASE, 0, WL_PS2_MEM2_END - WL_PS2_MEM2_BASE);
    return WL_OK;
}
