// SPDX-License-Identifier: MIT
// test_psh_oracle.c's expected failures against psh.c: {"case", worst error in 1/255
// (999: not translated)}. A fix of psh.c moves a case out (the test prints "now agrees" for it). 92 at
// first; signed_portion (NV2A's signed values in TEV's signed registers) and mux_low_bit took 85 out.

// two signed dot products in one combiner stage, each read signed by the next (r0 = dot / 2, r1 = dot / 2): made
// whole in TEV's signed registers (signed_portion, the approximations) they need more than 16 TEV stages, so the clamping
// translation's is taken, flagged approximate. (dot/signed-visible, one such dot product, agrees since the approximations.)
    {"dot/both", 128},
// precision: an expanded dot product (emit_signed_dot), a doubled biased sum (TEV's bias is 128/255 for 1/2,
// doubled by the scale), a step beyond the tolerance (the approximations' alternating biases took the dots from 5-6 to 4)
    {"out/bx2/sum-unsigned/rgb", 4},
    {"dot/ab/bx2", 4},
    {"dot/cd/bx2", 4},
    {"dot/ab/blue-to-alpha", 4},
    {"dot/cd/blue-to-alpha", 4},
    {"dep/normal-dot", 4}, // (the same expanded dot product, of the normal's lookup the device puts in colour 1)
// dot products of a register made as before (register_dot refuses them): each channel's product
// of five (two constants, a texture's inversion, another texture and v0's alpha) needs more than 16 TEV stages; a
// sum whose clamp acts (t0 + t1 past 1) before the dot product; the bumped specular's reflection, whose clamps
// act on random texels (the game's unit vectors keep R within -1..1). (rdot/halo, halo-c0-zero, luminance and
// alpha-in-chain agree: 245-255 steps off before; rdot/grey, a grey the alpha half holds, agreed before too.)
    {"rdot/two-constants", 255},
    {"rdot/sum-clamped", 255},
    {"rdot/specular", 255},
// the console's scale /2 (gxconf_tev: the lerp truncated, the sum halved down, wl/platform/tev.c): a D2
// stage doubled by the next (X2) loses up to two steps of each halving
    {"chain/three-outputs", 5},
