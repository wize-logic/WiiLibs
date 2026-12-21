/* SPDX-License-Identifier: MIT */
/* Synthetic NV2A vertex programs (xbox/tests/gpu/vsh_programs.py writes this file: do not edit).
   Each a header word (its instruction count in the high half) and four words an instruction. */
/* a transform: the position by four constant rows, a colour, coordinates */
	0x00092078,
	/* dp4 oPos.x, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x00008800,
	/* dp4 oPos.y, v0, c[1] */
	0x00000000, 0x00EC201B, 0x0836186C, 0x00004800,
	/* dp4 oPos.z, v0, c[2] */
	0x00000000, 0x00EC401B, 0x0836186C, 0x00002800,
	/* dp4 oPos.w, v0, c[3] */
	0x00000000, 0x00EC601B, 0x0836186C, 0x00001800,
	/* mov oD0, v3 */
	0x00000000, 0x0020061B, 0x0836006C, 0x0000F818,
	/* mul oD1, v3, c[4] */
	0x00000000, 0x004C861B, 0x0836186C, 0x0000F820,
	/* mov oT0, v9 */
	0x00000000, 0x0020121B, 0x0836006C, 0x0000F848,
	/* mov r1, c[6] */
	0x00000000, 0x002CC01B, 0x0C36006C, 0x0F100000,
	/* mad oT1.xy, v9.yx, c[5], r1 */
	0x00000000, 0x008CB240, 0x0836186C, 0x5000C851,
/* to the screen: the clip position captured, then divided by w and moved to the viewport */
	0x00092078,
	/* dp4 r12.x, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000,
	/* dp4 r12.y, v0, c[1] */
	0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000,
	/* dp4 r12.z, v0, c[2] */
	0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000,
	/* dp4 r12.w, v0, c[3] */
	0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E800,
	/* mov oFog.x, r12.z */
	0x00000000, 0x002000AA, 0xC436006C, 0x00008829,
/* skinned: a node's rows by v1's index, its weight from v1.y, to the screen */
	0x000F2078,
	/* arl a0.x, v1.x */
	0x00000000, 0x01A00200, 0x0836006C, 0x00000000,
	/* dp4 r0.x, v0, c[a0+10] */
	0x00000000, 0x00ED401B, 0x0836186C, 0x08000002,
	/* dp4 r0.y, v0, c[a0+11] */
	0x00000000, 0x00ED601B, 0x0836186C, 0x04000002,
	/* dp4 r0.z, v0, c[a0+12] */
	0x00000000, 0x00ED801B, 0x0836186C, 0x02000002,
	/* mov r0.w, c[7].w */
	0x00000000, 0x002CE0FF, 0x0C36006C, 0x01000000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mul r0.xyz, r0, v1.y */
	0x00000000, 0x0040021B, 0x04AA106C, 0x0E000000,
	/* dp4 r12.x, r0, c[0] */
	0x00000000, 0x00EC001B, 0x0436186C, 0x08C00000,
	/* dp4 r12.y, r0, c[1] */
	0x00000000, 0x00EC201B, 0x0436186C, 0x04C00000,
	/* dp4 r12.z, r0, c[2] */
	0x00000000, 0x00EC401B, 0x0436186C, 0x02C00000,
	/* dp4 r12.w, r0, c[3] */
	0x00000000, 0x00EC601B, 0x0436186C, 0x01C00000,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E800,
	/* dp3 oD0.xyz, v2, c[a0+13] */
	0x00000000, 0x00ADA41B, 0x0836186C, 0x0000E81B,
/* lighting: a normal's dot products, the specular power, a distance, the comparisons */
	0x00102078,
	/* dp4 oPos, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x0000F800,
	/* dp3 r0.x, v2, c[8] */
	0x00000000, 0x00AD041B, 0x0836186C, 0x08000000,
	/* max r0.x, r0.x, c[7].x */
	0x00000000, 0x014CE000, 0x0400186C, 0x08000000,
	/* dph r0.y, v0, c[9] */
	0x00000000, 0x00CD201B, 0x0836186C, 0x04000000,
	/* irsq r1.x, r0.y */
	0x00000000, 0x0800001B, 0x00360154, 0x10180000,
	/* dst r2, r0.yyyy, r1.xxxx */
	0x00000000, 0x01000055, 0x0400286C, 0x0F200000,
	/* slt r3, v3, c[10] */
	0x00000000, 0x016D461B, 0x0836186C, 0x0F300000,
	/* sge r4, v3, c[10] */
	0x00000000, 0x018D461B, 0x0836186C, 0x0F400000,
	/* min r5, v3, -c[11] */
	0x00000000, 0x012D661B, 0x0A36186C, 0x0F500000,
	/* mov r6.xy, r0.xy : ilit oD1, r6.xyzw */
	0x00000000, 0x0E200015, 0x0436006D, 0x9C60F824,
	/* irsq oT2, -v2.x */
	0x00000000, 0x0800041B, 0x00360400, 0x2000F85C,
	/* add oD0, r3, r4 */
	0x00000000, 0x0060001B, 0x3436006D, 0x1000F818,
	/* mul oT0, r2, r5 */
	0x00000000, 0x0040001B, 0x2436A86C, 0x0000F848,
	/* mad oB0, r0.xxxx, c[12], v3 */
	0x00000000, 0x008D8600, 0x0436186C, 0x2000F838,
	/* mov oB1, -v3.wzyx */
	0x00000000, 0x002007E4, 0x0836006C, 0x0000F840,
	/* mov oPts.x, c[13].x */
	0x00000000, 0x002DA000, 0x0C36006C, 0x00008831,
/* the ILU's others, and the MAC and ILU in one instruction */
	0x000A2078,
	/* dp4 oPos, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x0000F800,
	/* iexp r0, v4.x */
	0x00000000, 0x0A00081B, 0x00360000, 0x200F0000,
	/* ilog r1, v4.y */
	0x00000000, 0x0C00081B, 0x00360154, 0x201F0000,
	/* ircp r2.x, v4.z */
	0x00000000, 0x0400081B, 0x003602A8, 0x20280000,
	/* mul r3, v4, c[14] : imov r1.zw, v4.wwww */
	0x00000000, 0x024DC81B, 0x08361BFC, 0x2F330000,
	/* add oT3, r0, r1 */
	0x00000000, 0x0060001B, 0x0436006C, 0x5000F860,
	/* mad oT1, r3, r2.x, c[15] */
	0x00000000, 0x008DE01B, 0x3400486C, 0x3000F850,
	/* mul r4.xy, v4, v4 : ircc oT0.x+r1, v4.w */
	0x00000000, 0x0640081B, 0x083613FC, 0x2C4F884C,
	/* mov oD0.xw, r4.xyxy */
	0x00000000, 0x00200011, 0x4436006C, 0x00009818,
	/* mov oFog.x, r1.x */
	0x00000000, 0x00200000, 0x1436006C, 0x00008829,
/* two nodes blended by v6's weights (their indices v5 by c[7].w): a prefix a vertex with the nodes and weights of the vertex before takes from it (xbox/tools/xbox_vsh_codegen.c), and an output from v4 within it */
	0x00162078,
	/* mul r2.xy, v5, c[7].w */
	0x00000000, 0x004CEA1B, 0x09FE186C, 0x0C200000,
	/* arl a0.x, r2.x : imov oD0.w, v4.zzzz */
	0x00000000, 0x03A00800, 0x243602A8, 0x2000181C,
	/* mul r3, v6.xxxx, c[a0+60] */
	0x00000000, 0x00538C00, 0x0836186C, 0x0F300002,
	/* mul r4, v6.xxxx, c[a0+61] */
	0x00000000, 0x0053AC00, 0x0836186C, 0x0F400002,
	/* mul r5, v6.xxxx, c[a0+62] */
	0x00000000, 0x0053CC00, 0x0836186C, 0x0F500002,
	/* arl a0.x, r2.y */
	0x00000000, 0x01A00055, 0x2436006C, 0x00000000,
	/* add r6.x, v6.w, -v6.x */
	0x00000000, 0x00600CFF, 0x08360400, 0x28600000,
	/* mad r7, r6.xxxx, c[a0+60], r3 */
	0x00000000, 0x00938000, 0x6436186C, 0xDF700002,
	/* mad r8, r6.xxxx, c[a0+61], r4 */
	0x00000000, 0x0093A000, 0x6436186D, 0x1F800002,
	/* mad r9, r6.xxxx, c[a0+62], r5 */
	0x00000000, 0x0093C000, 0x6436186D, 0x5F900002,
	/* dph r10.x, v0, r7 */
	0x00000000, 0x00C0001B, 0x0836E86C, 0x08A00000,
	/* dph r10.y, v0, r8 */
	0x00000000, 0x00C0001B, 0x0837086C, 0x04A00000,
	/* dph r10.z, v0, r9 */
	0x00000000, 0x00C0001B, 0x0837286C, 0x02A00000,
	/* dp3 r11.x, v1, r7 */
	0x00000000, 0x00A0021B, 0x0836E86C, 0x08B00000,
	/* dp3 r11.y, v1, r8 */
	0x00000000, 0x00A0021B, 0x0837086C, 0x04B00000,
	/* dp3 r11.z, v1, r9 */
	0x00000000, 0x00A0021B, 0x0837286C, 0x02B00000,
	/* dp4 oPos.x, r10, c[0] */
	0x00000000, 0x00EC001B, 0xA436186C, 0x00008800,
	/* dp4 oPos.y, r10, c[1] */
	0x00000000, 0x00EC201B, 0xA436186C, 0x00004800,
	/* dp4 oPos.z, r10, c[2] */
	0x00000000, 0x00EC401B, 0xA436186C, 0x00002800,
	/* dp4 oPos.w, r10, c[3] */
	0x00000000, 0x00EC601B, 0xA436186C, 0x00001800,
	/* dp3 oD0.xyz, r11, c[8] */
	0x00000000, 0x00AD001B, 0xB436186C, 0x0000E818,
	/* mul oT0, r9, c[a0+63] */
	0x00000000, 0x0053E01B, 0x9436186C, 0x0000F84B,
/* the exponent and logarithm, all their lanes and one at a time */
	0x000A2078,
	/* dp4 oPos, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x0000F800,
	/* ilog r5, v4.x */
	0x00000000, 0x0C00081B, 0x00360000, 0x205F0000,
	/* iexp r6, v4.y */
	0x00000000, 0x0A00081B, 0x00360154, 0x206F0000,
	/* ilog r7.z, -v4.z */
	0x00000000, 0x0C00081B, 0x003606A8, 0x20720000,
	/* iexp r8.x, v4.w */
	0x00000000, 0x0A00081B, 0x003603FC, 0x20880000,
	/* iexp r8.z, -v4.x */
	0x00000000, 0x0A00081B, 0x00360400, 0x20820000,
	/* mov oT0, r5 */
	0x00000000, 0x0020001B, 0x5436006C, 0x0000F848,
	/* mov oT1, r6 */
	0x00000000, 0x0020001B, 0x6436006C, 0x0000F850,
	/* mov oT2, r8 */
	0x00000000, 0x0020001B, 0x8436006C, 0x0000F858,
	/* mov oFog.x, r7.z */
	0x00000000, 0x002000AA, 0x7436006C, 0x00008829,
/* lit: an ambient and two directional lights' clamped dot products with a normal it makes, one with a back term, the 0 of the maxima v3.z (wl_xbox_vsh_light_shape; its lit fused form sends the normal) */
	0x00102078,
	/* mul r11.xyz, v1, c[12].w */
	0x00000000, 0x004D821B, 0x09FE186C, 0x0EB00000,
	/* dp4 oPos.x, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x00008800,
	/* dp4 oPos.y, v0, c[1] */
	0x00000000, 0x00EC201B, 0x0836186C, 0x00004800,
	/* dp4 oPos.z, v0, c[2] */
	0x00000000, 0x00EC401B, 0x0836186C, 0x00002800,
	/* dp4 oPos.w, v0, c[3] */
	0x00000000, 0x00EC601B, 0x0836186C, 0x00001800,
	/* dp3 r1.x, r11, c[30] */
	0x00000000, 0x00AFC01B, 0xB436186C, 0x08100000,
	/* dp3 r1.y, r11, -c[31] */
	0x00000000, 0x00AFE01B, 0xB636186C, 0x04100000,
	/* mul r1.z, r1.x, -c[32].y */
	0x00000000, 0x00500000, 0x16AA186C, 0x02100000,
	/* max r2.z, r1.z, r1.x */
	0x00000000, 0x014000AA, 0x1400286C, 0x02200000,
	/* max r3.x, r2.z, v3.z */
	0x00000000, 0x014006AA, 0x2554106C, 0x08300000,
	/* max r3.y, v3.z, r1.y */
	0x00000000, 0x014006AA, 0x08AA286C, 0x04300000,
	/* mov r5.xyz, c[33] */
	0x00000000, 0x0030201B, 0x0C36006C, 0x0E500000,
	/* mad r4.xyz, r3.y, c[34], r5 */
	0x00000000, 0x00904055, 0x3436186D, 0x5E400000,
	/* mad oD0.xyz, c[35], r3.x, r4 */
	0x00000000, 0x0090601B, 0x0C00686D, 0x1000E818,
	/* mov oD0.w, c[36].x */
	0x00000000, 0x00308000, 0x0C36006C, 0x00001818,
	/* mov oT0.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C849,
/* the NV2A's 0 * x = 0 (vsh.h's wl_xbox_vsh_zero_rule): a normal normalised, 0 for a 0 normal (RSQ's infinity times it), RCP's infinity for v3.x = 0 in a multiply-add and dot products with v5, both factors maybe infinite */
	0x000D2078,
	/* dp4 oPos, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x0000F800,
	/* dp3 r0.w, v2, v2 */
	0x00000000, 0x00A0041B, 0x0836106C, 0x01000000,
	/* irsq r1.w, r0.w */
	0x00000000, 0x0800001B, 0x003603FC, 0x10110000,
	/* mul r2.xyz, v2, r1.w */
	0x00000000, 0x0040041B, 0x09FE286C, 0x0E200000,
	/* mov oT0.xyz, r2 */
	0x00000000, 0x0020001B, 0x2436006C, 0x0000E848,
	/* ircp r3.x, v3.x */
	0x00000000, 0x0400061B, 0x00360000, 0x20380000,
	/* mad oT1, v5, r3.xxxx, c[16] */
	0x00000000, 0x008E0A1B, 0x0800686C, 0x3000F850,
	/* dp3 r4.x, r2, c[8] */
	0x00000000, 0x00AD001B, 0x2436186C, 0x08400000,
	/* dp4 oT2.x, r3.xxxx, v5 */
	0x00000000, 0x00E00A00, 0x3436106C, 0x00008858,
	/* dph oT2.y, v0, r2 */
	0x00000000, 0x00C0001B, 0x0836486C, 0x00004858,
	/* mul oT3, r1.wwww, r4.xxxx */
	0x00000000, 0x004000FF, 0x1400886C, 0x0000F860,
	/* mad oD0, -r2.xyzz, -r3.xxxx, -c[17] */
	0x00000000, 0x008E211A, 0x26006C6C, 0x3000F818,
	/* mov oFog.x, r4.x */
	0x00000000, 0x00200000, 0x4436006C, 0x00008829,
/* the rule in DST's and LIT's products: a distance from a 0 normal's squared length and RSQ's infinity, a power of 0 or of a 0 times RCP's infinity */
	0x00092078,
	/* dp4 oPos, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x0000F800,
	/* dp3 r0.w, v2, v2 */
	0x00000000, 0x00A0041B, 0x0836106C, 0x01000000,
	/* irsq r1.w, r0.w */
	0x00000000, 0x0800001B, 0x003603FC, 0x10110000,
	/* dst r5, r0.wwww, r1.wwww */
	0x00000000, 0x010000FF, 0x05FE286C, 0x0F500000,
	/* mov oT0, r5 */
	0x00000000, 0x0020001B, 0x5436006C, 0x0000F848,
	/* ircp r3.x, v3.x */
	0x00000000, 0x0400061B, 0x00360000, 0x20380000,
	/* mul r6.w, v3.y, r3.x */
	0x00000000, 0x00400655, 0x0800686C, 0x01600000,
	/* mov r6.xy, v5.xy */
	0x00000000, 0x00200A15, 0x0836006C, 0x0C600000,
	/* ilit oT1, r6 */
	0x00000000, 0x0E00001B, 0x0036006D, 0x9000F855,
/* skinned and lit with a tangent frame: two nodes blended (the prefix), a normal, a tangent and their cross product, eye, light and half vectors each normalised, clamped dot products, a comparison, more values live than the Gekko's registers hold with the prefix kept (xbox/tools/xbox_vsh_pairs.c's exact batch) */
	0x00562078,
	/* mul r2.xy, v5, c[7].w */
	0x00000000, 0x004CEA1B, 0x09FE186C, 0x0C200000,
	/* arl a0.x, r2.x */
	0x00000000, 0x01A00000, 0x2436006C, 0x00000000,
	/* mul r3, v6.xxxx, c[a0+60] */
	0x00000000, 0x00538C00, 0x0836186C, 0x0F300002,
	/* mul r4, v6.xxxx, c[a0+61] */
	0x00000000, 0x0053AC00, 0x0836186C, 0x0F400002,
	/* mul r5, v6.xxxx, c[a0+62] */
	0x00000000, 0x0053CC00, 0x0836186C, 0x0F500002,
	/* arl a0.x, r2.y */
	0x00000000, 0x01A00055, 0x2436006C, 0x00000000,
	/* add r6.x, v6.w, -v6.x */
	0x00000000, 0x00600CFF, 0x08360400, 0x28600000,
	/* mad r7, r6.xxxx, c[a0+60], r3 */
	0x00000000, 0x00938000, 0x6436186C, 0xDF700002,
	/* mad r8, r6.xxxx, c[a0+61], r4 */
	0x00000000, 0x0093A000, 0x6436186D, 0x1F800002,
	/* mad r9, r6.xxxx, c[a0+62], r5 */
	0x00000000, 0x0093C000, 0x6436186D, 0x5F900002,
	/* dph r10.x, v0, r7 */
	0x00000000, 0x00C0001B, 0x0836E86C, 0x08A00000,
	/* dph r10.y, v0, r8 */
	0x00000000, 0x00C0001B, 0x0837086C, 0x04A00000,
	/* dph r10.z, v0, r9 */
	0x00000000, 0x00C0001B, 0x0837286C, 0x02A00000,
	/* dp3 r11.x, v1, r7 */
	0x00000000, 0x00A0021B, 0x0836E86C, 0x08B00000,
	/* dp3 r11.y, v1, r8 */
	0x00000000, 0x00A0021B, 0x0837086C, 0x04B00000,
	/* dp3 r11.z, v1, r9 */
	0x00000000, 0x00A0021B, 0x0837286C, 0x02B00000,
	/* dp3 r0.x, v2, r7 */
	0x00000000, 0x00A0041B, 0x0836E86C, 0x08000000,
	/* dp3 r0.y, v2, r8 */
	0x00000000, 0x00A0041B, 0x0837086C, 0x04000000,
	/* dp3 r0.z, v2, r9 */
	0x00000000, 0x00A0041B, 0x0837286C, 0x02000000,
	/* mov r10.w, c[7].w */
	0x00000000, 0x002CE0FF, 0x0C36006C, 0x01A00000,
	/* dp3 r11.w, r11, r11 */
	0x00000000, 0x00A0001B, 0xB437686C, 0x01B00000,
	/* irsq r1.w, r11.w */
	0x00000000, 0x0800001B, 0x003603FE, 0xD0110000,
	/* mul r11.xyz, r11, r1.w */
	0x00000000, 0x0040001B, 0xB5FE286C, 0x0EB00000,
	/* dp3 r0.w, r0, r0 */
	0x00000000, 0x00A0001B, 0x0436086C, 0x01000000,
	/* irsq r1.z, r0.w */
	0x00000000, 0x0800001B, 0x003603FC, 0x10120000,
	/* mul r0.xyz, r0, r1.z */
	0x00000000, 0x0040001B, 0x0554286C, 0x0E000000,
	/* mul r2, r11.yzxw, r0.zxyw */
	0x00000000, 0x00400063, 0xB50E086C, 0x0F200000,
	/* mad r2, r11.zxyw, r0.yzxw, -r2 */
	0x00000000, 0x00800087, 0xB4C60C6C, 0x9F200000,
	/* add r3, c[20], -r10 */
	0x00000000, 0x006E801B, 0x0C36046E, 0x9F300000,
	/* dp3 r3.w, r3, r3 */
	0x00000000, 0x00A0001B, 0x3436686C, 0x01300000,
	/* irsq r1.y, r3.w */
	0x00000000, 0x0800001B, 0x003603FC, 0xD0140000,
	/* mul r3.xyz, r3, r1.y */
	0x00000000, 0x0040001B, 0x34AA286C, 0x0E300000,
	/* add r4, c[21], -r10 */
	0x00000000, 0x006EA01B, 0x0C36046E, 0x9F400000,
	/* dp3 r4.w, r4, r4 */
	0x00000000, 0x00A0001B, 0x4436886C, 0x01400000,
	/* irsq r1.x, r4.w */
	0x00000000, 0x0800001B, 0x003603FD, 0x10180000,
	/* mul r4.xyz, r4, r1.x */
	0x00000000, 0x0040001B, 0x4400286C, 0x0E400000,
	/* add r5, r3, r4 */
	0x00000000, 0x0060001B, 0x3436006D, 0x1F500000,
	/* dp3 r5.w, r5, r5 */
	0x00000000, 0x00A0001B, 0x5436A86C, 0x01500000,
	/* irsq r6.y, r5.w */
	0x00000000, 0x0800001B, 0x003603FD, 0x50640000,
	/* mul r5.xyz, r5, r6.y */
	0x00000000, 0x0040001B, 0x54AAC86C, 0x0E500000,
	/* add r8, c[27], -r10 */
	0x00000000, 0x006F601B, 0x0C36046E, 0x9F800000,
	/* dp3 r8.w, r8, r8 */
	0x00000000, 0x00A0001B, 0x8437086C, 0x01800000,
	/* irsq r1.x, r8.w */
	0x00000000, 0x0800001B, 0x003603FE, 0x10180000,
	/* mul r8.xyz, r8, r1.x */
	0x00000000, 0x0040001B, 0x8400286C, 0x0E800000,
	/* add r7, r3, r8 */
	0x00000000, 0x0060001B, 0x3436006E, 0x1F700000,
	/* dp3 r7.w, r7, r7 */
	0x00000000, 0x00A0001B, 0x7436E86C, 0x01700000,
	/* irsq r1.y, r7.w */
	0x00000000, 0x0800001B, 0x003603FD, 0xD0140000,
	/* mul r7.xyz, r7, r1.y */
	0x00000000, 0x0040001B, 0x74AA286C, 0x0E700000,
	/* dp4 r12.x, r10, c[0] */
	0x00000000, 0x00EC001B, 0xA436186C, 0x08C00000,
	/* dp4 r12.y, r10, c[1] */
	0x00000000, 0x00EC201B, 0xA436186C, 0x04C00000,
	/* dp4 r12.z, r10, c[2] */
	0x00000000, 0x00EC401B, 0xA436186C, 0x02C00000,
	/* dp4 r12.w, r10, c[3] */
	0x00000000, 0x00EC601B, 0xA436186C, 0x01C00000,
	/* dp3 r6.x, r11, r4 */
	0x00000000, 0x00A0001B, 0xB436886C, 0x08600000,
	/* dp3 r6.z, r11, r5 */
	0x00000000, 0x00A0001B, 0xB436A86C, 0x02600000,
	/* dp3 r6.y, r11, r8 */
	0x00000000, 0x00A0001B, 0xB437086C, 0x04600000,
	/* dp3 r6.w, r11, r7 */
	0x00000000, 0x00A0001B, 0xB436E86C, 0x01600000,
	/* max r6, r6, c[22].x */
	0x00000000, 0x014EC01B, 0x6400186C, 0x0F600000,
	/* min r6, r6, c[22].y */
	0x00000000, 0x012EC01B, 0x64AA186C, 0x0F600000,
	/* dp3 r1.x, r8, r0 */
	0x00000000, 0x00A0001B, 0x8436086C, 0x08100000,
	/* dp3 r1.y, r8, r2 */
	0x00000000, 0x00A0001B, 0x8436486C, 0x04100000,
	/* dp3 r1.z, r8, r11 */
	0x00000000, 0x00A0001B, 0x8437686C, 0x02100000,
	/* mad r1.xyz, r1, c[28], r7 */
	0x00000000, 0x008F801B, 0x1436186D, 0xDE100000,
	/* max r9.x, c[22].z, r6.x */
	0x00000000, 0x014EC0AA, 0x0C00C86C, 0x08900000,
	/* min r9.y, r6.z, c[22].w */
	0x00000000, 0x012EC0AA, 0x65FE186C, 0x04900000,
	/* mul r6.zw, r6, r6 */
	0x00000000, 0x0040001B, 0x6436C86C, 0x03600000,
	/* mad r6.zw, r6, r6, -r9.y */
	0x00000000, 0x0080001B, 0x6436CD56, 0x53600000,
	/* dp3 oT1.x, r3, r0 */
	0x00000000, 0x00A0001B, 0x3436086C, 0x00008850,
	/* dp3 oT1.y, r3, r2 */
	0x00000000, 0x00A0001B, 0x3436486C, 0x00004850,
	/* dp3 oT1.z, r3, r11 */
	0x00000000, 0x00A0001B, 0x3437686C, 0x00002850,
	/* dp3 oT2.x, r4, r0 */
	0x00000000, 0x00A0001B, 0x4436086C, 0x00008858,
	/* dp3 oT2.y, r4, r2 */
	0x00000000, 0x00A0001B, 0x4436486C, 0x00004858,
	/* dp3 oT2.z, r4, r11 */
	0x00000000, 0x00A0001B, 0x4437686C, 0x00002858,
	/* mov r7, c[24] */
	0x00000000, 0x002F001B, 0x0C36006C, 0x0F700000,
	/* mad r7, r6.yyyy, c[29], r7 */
	0x00000000, 0x008FA055, 0x6436186D, 0xDF700000,
	/* mad oD0, r6.xxxx, c[23], r7 */
	0x00000000, 0x008EE000, 0x6436186D, 0xD000F818,
	/* mad r9, r6.wwww, c[30], r9.xxyy */
	0x00000000, 0x008FC0FF, 0x64361816, 0x5F900000,
	/* mad oD1, r6.zzzz, c[25], r9 */
	0x00000000, 0x008F20AA, 0x6436186E, 0x5000F820,
	/* mul oT3, r5, c[26] */
	0x00000000, 0x004F401B, 0x5436186C, 0x0000F860,
	/* mad oT0, r1, c[31], v3 */
	0x00000000, 0x008FE61B, 0x1436186C, 0x2000F848,
	/* mov oB0, -r11 */
	0x00000000, 0x0020011B, 0xB436006C, 0x0000F838,
	/* max oB1, r2, -r0 */
	0x00000000, 0x0140001B, 0x2636086C, 0x0000F840,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov oFog.x, r12.z */
	0x00000000, 0x002000AA, 0xC436006C, 0x00008828,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
/* the comparisons alone, SLT and SGE (which the exact batch writes, pr_program's pairs not), with MIN and MAX */
	0x000A2078,
	/* dp4 oPos, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x0000F800,
	/* slt r0, v3, c[10] */
	0x00000000, 0x016D461B, 0x0836186C, 0x0F000000,
	/* sge r1, v3, -c[10] */
	0x00000000, 0x018D461B, 0x0A36186C, 0x0F100000,
	/* mov r4, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0F400000,
	/* slt r2.xz, r1.yyyy, v4 */
	0x00000000, 0x01600855, 0x1436106C, 0x0A200000,
	/* min r3, v4, r4.wzyx */
	0x00000000, 0x0120081B, 0x09C8886C, 0x0F300000,
	/* add oD0, r0, r1 */
	0x00000000, 0x0060001B, 0x0436006C, 0x5000F818,
	/* mul oT0, r2, c[11] */
	0x00000000, 0x004D601B, 0x2436186C, 0x0000F848,
	/* sge oT1.yw, v3, r4.wzyx */
	0x00000000, 0x0180061B, 0x09C8886C, 0x00005850,
	/* max oT2, r3, -v4 */
	0x00000000, 0x0140081B, 0x3636106C, 0x0000F859,
