// SPDX-License-Identifier: MIT
// A reference model of the NV2A's register combiners (psh_reference.c), written from the XDK 3911
// text alone and from nothing in xbox/gpu/psh.c: an oracle the TEV programs psh.c makes are checked
// against (test_xbox_psh_oracle.c). It evaluates the words of the Xbox's pixel shader render states
// (the WL_XBOX_PSH_* order of xbox/gpu/psh.h, each the D3DPIXELSHADERDEF field of that name) on one
// fragment, in floating point, as the XDK describes the hardware:
//  - registers are signed, every component within [-1, 1] ("Each register is a four-component
//    vector, whose components range from -1.0 to 1.0": XboxSDK 3911, Direct3DX Shader Assemblers
//    Reference, "Registers" of the pixel shader); textures and colours enter within [0, 1];
//  - r0's alpha starts as texture 0's alpha when stage 0 has a texture ("On the Xbox, the alpha
//    portion of the R0 register is initialized to the alpha component of texture 0": the same
//    reference, pixel shader "Registers"); the rest of r0, and r1, start at 0;
//  - the eight input mappings of PSRGBInputs / PSAlphaInputs ("Input Modifers", page
//    "PSRGBInputs[0-7] and PSAlphaInputs[0-7]"), with the unsigned identity as max(0, x) (D3D8Types.h
//    of the XDK, PS_INPUTMAPPING_UNSIGNED_IDENTITY "max(0,x)", and the xmma page's "Y_sat Clamps
//    negative Y to 0"; the CHM's page says "if(x<0) y = -x", which the header contradicts);
//  - the channel designators (RGB, BLUE, ALPHA: the same page), the products, dot products, sum and
//    mux, the output mappings, the blue-to-alpha flags (page "PSRGBOutputs[0-7] and
//    PSAlphaOutputs[0-7]"); each output clamped to [-1, 1] as the register holds it;
//  - the mux on r0's alpha's top bit or low bit (page "PSCombinerCount"), and each stage's c0/c1 its
//    own or stage 0's (PS_COMBINERCOUNT_UNIQUE_C0/C1, same page);
//  - the final combiner (page "Final Combiner-Related Fields", "PSFinalCombinerInputsABCD",
//    "PSFinalCombinerInputsEFG"): rgb = A*B + (1-A)*C + D, alpha = G, inputs mapped unsigned
//    identity or unsigned invert, V1R0_SUM with its CLAMP_SUM and COMPLEMENT flags, EF_PROD = E*F,
//    the result clamped to [0, 1]; when ABCD and EFG are both 0, the fragment is the last stage's r0
//    (clamped to [0, 1]).
// Not modelled: fog (the test leaves it off), the texture addressing modes (words 54 to 56), the
// precision of the hardware's arithmetic (exact here: the test's tolerance stands for it).
#pragma once

#include <stdbool.h>
#include <stdint.h>

// The fragment the combiners see: each component within [0, 1].
typedef struct WlPshRefInputs {
    float t[4][4]; // t0..t3: r, g, b, a
    float v[2][4]; // v0 (diffuse), v1 (specular)
    float fog[4];  // the fog colour (r, g, b) and factor (a)
    bool t0_enabled; // texture 0 is sampled: r0's alpha starts as t0's alpha
} WlPshRefInputs;

// An input byte (register | channel | mapping) of PSRGBInputs/PSAlphaInputs: the register number,
// PS_CHANNEL_ALPHA, the PS_INPUTMAPPING_* (in place, 0x00..0xE0).
float wl_psh_ref_map(float x, unsigned mapping);
// An output mapping (PS_COMBINEROUTPUT_IDENTITY ... SHIFTRIGHT_1, the flags' 0x38 bits) applied to x.
float wl_psh_ref_output(float x, unsigned flags);
// The fragment's colour (r, g, b, a within [0, 1]) for `state` (WL_XBOX_PSH_WORDS words).
void wl_psh_ref_eval(const uint32_t *state, const WlPshRefInputs *in, float out[4]);
