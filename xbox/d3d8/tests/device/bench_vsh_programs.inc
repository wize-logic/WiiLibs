/* SPDX-License-Identifier: MIT */
/* Synthetic NV2A vertex programs for bench_d3d8_vsh.c, Halo-shaped (assembled by xbox/tests/gpu/vsh_programs.py's
   assemble). Each a header word (its instruction count in the high half) and four words an instruction. */
/* rigid, as a world's or a model's: the position by four constant rows to the screen, a tint, the base and detail maps' coordinates from v4, a lightmap's from v5, the fog from w */
	0x000D2078,
	/* dp4 r12.x, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000,
	/* dp4 r12.y, v0, c[1] */
	0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000,
	/* dp4 r12.z, v0, c[2] */
	0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000,
	/* dp4 r12.w, v0, c[3] */
	0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000,
	/* mov oT0.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C848,
	/* mul oT1.xy, v4, c[4] */
	0x00000000, 0x004C881B, 0x0836186C, 0x0000C850,
	/* mov oT2.xy, v5 */
	0x00000000, 0x00200A1B, 0x0836006C, 0x0000C858,
	/* mad oFog.x, r12.w, c[6].x, c[6].y */
	0x00000000, 0x008CC0FF, 0xC4001954, 0x30008828,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E800,
	/* mov oD0, c[5] */
	0x00000000, 0x002CA01B, 0x0C36006C, 0x0000F819,
/* skinned, as a character's: a node's rows by v1's index, its normal lit by one direction, the base map's coordinates from v4, to the screen */
	0x00162078,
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
	/* dp3 r3.x, v2, c[a0+10] */
	0x00000000, 0x00AD441B, 0x0836186C, 0x08300002,
	/* dp3 r3.y, v2, c[a0+11] */
	0x00000000, 0x00AD641B, 0x0836186C, 0x04300002,
	/* dp3 r3.z, v2, c[a0+12] */
	0x00000000, 0x00AD841B, 0x0836186C, 0x02300002,
	/* dp4 r12.x, r0, c[0] */
	0x00000000, 0x00EC001B, 0x0436186C, 0x08C00000,
	/* dp4 r12.y, r0, c[1] */
	0x00000000, 0x00EC201B, 0x0436186C, 0x04C00000,
	/* dp4 r12.z, r0, c[2] */
	0x00000000, 0x00EC401B, 0x0436186C, 0x02C00000,
	/* dp4 r12.w, r0, c[3] */
	0x00000000, 0x00EC601B, 0x0436186C, 0x01C00000,
	/* dp3 r4.x, r3, c[8] */
	0x00000000, 0x00AD001B, 0x3436186C, 0x08400000,
	/* max r4.x, r4.x, c[7].x */
	0x00000000, 0x014CE000, 0x4400186C, 0x08400000,
	/* mov r5, c[5] */
	0x00000000, 0x002CA01B, 0x0C36006C, 0x0F500000,
	/* mad oD0.xyz, r4.x, c[9], r5 */
	0x00000000, 0x008D2000, 0x4436186D, 0x5000E818,
	/* mov oD0.w, c[7].w */
	0x00000000, 0x002CE0FF, 0x0C36006C, 0x00001818,
	/* mov oT0.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C848,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
/* reflect, as a bumped reflection's (Halo's environment specular): the position by four constant rows to the screen, the tangent frame's rows in T1 to T3 (the normal v2 in their z) and the eye's vector c[22] - v0 in their w, the bump map's coordinates from v4 */
	0x00142078,
	/* dp4 r12.x, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000,
	/* dp4 r12.y, v0, c[1] */
	0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000,
	/* dp4 r12.z, v0, c[2] */
	0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000,
	/* dp4 r12.w, v0, c[3] */
	0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000,
	/* add r5.xyz, -v0, c[22] */
	0x00000000, 0x006EC11B, 0x0836006C, 0x3E500000,
	/* mul oT0.xy, v4, c[4] */
	0x00000000, 0x004C881B, 0x0836186C, 0x0000C848,
	/* mov oT1.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C850,
	/* mov oT1.z, v2.x */
	0x00000000, 0x00200400, 0x0836006C, 0x00002850,
	/* mov oT1.w, r5.x */
	0x00000000, 0x00200000, 0x5436006C, 0x00001850,
	/* mov oT2.xy, v5 */
	0x00000000, 0x00200A1B, 0x0836006C, 0x0000C858,
	/* mov oT2.z, v2.y */
	0x00000000, 0x00200455, 0x0836006C, 0x00002858,
	/* mov oT2.w, r5.y */
	0x00000000, 0x00200055, 0x5436006C, 0x00001858,
	/* mov oT3.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C860,
	/* mov oT3.z, v2.z */
	0x00000000, 0x002004AA, 0x0836006C, 0x00002860,
	/* mov oT3.w, r5.z */
	0x00000000, 0x002000AA, 0x5436006C, 0x00001860,
	/* mov oD0, c[5] */
	0x00000000, 0x002CA01B, 0x0C36006C, 0x0000F818,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
/* skincube, as a shiny character's: skinned's, with the eye's reflection about the node's normal in T1 (a cube map's direction: the sphere map's coordinate per vertex) and colour 1 the eye's dot product with it */
	0x001B2078,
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
	/* dp3 r3.x, v2, c[a0+10] */
	0x00000000, 0x00AD441B, 0x0836186C, 0x08300002,
	/* dp3 r3.y, v2, c[a0+11] */
	0x00000000, 0x00AD641B, 0x0836186C, 0x04300002,
	/* dp3 r3.z, v2, c[a0+12] */
	0x00000000, 0x00AD841B, 0x0836186C, 0x02300002,
	/* dp4 r12.x, r0, c[0] */
	0x00000000, 0x00EC001B, 0x0436186C, 0x08C00000,
	/* dp4 r12.y, r0, c[1] */
	0x00000000, 0x00EC201B, 0x0436186C, 0x04C00000,
	/* dp4 r12.z, r0, c[2] */
	0x00000000, 0x00EC401B, 0x0436186C, 0x02C00000,
	/* dp4 r12.w, r0, c[3] */
	0x00000000, 0x00EC601B, 0x0436186C, 0x01C00000,
	/* dp3 r4.x, r3, c[8] */
	0x00000000, 0x00AD001B, 0x3436186C, 0x08400000,
	/* max r4.x, r4.x, c[7].x */
	0x00000000, 0x014CE000, 0x4400186C, 0x08400000,
	/* mov r5, c[5] */
	0x00000000, 0x002CA01B, 0x0C36006C, 0x0F500000,
	/* mad oD0.xyz, r4.x, c[9], r5 */
	0x00000000, 0x008D2000, 0x4436186D, 0x5000E818,
	/* mov oD0.w, c[7].w */
	0x00000000, 0x002CE0FF, 0x0C36006C, 0x00001818,
	/* mov oT0.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C848,
	/* add r8.xyz, -r0, c[22] */
	0x00000000, 0x006EC11B, 0x0436006C, 0x3E800000,
	/* dp3 r6.x, r8, r3 */
	0x00000000, 0x00A0001B, 0x8436686C, 0x08600000,
	/* mul r7.xyz, r6.x, r3 */
	0x00000000, 0x00400000, 0x6436686C, 0x0E700000,
	/* mad oT1.xyz, r7, c[4].z, -r8 */
	0x00000000, 0x008C801B, 0x75541C6E, 0x1000E850,
	/* mul oD1, r6.x, c[9] */
	0x00000000, 0x004D2000, 0x6436186C, 0x0000F820,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
/* posgen, as a world's detail or a shadow's: the position by four constant rows to the screen, T0 a plane's pair of v0 (dph by c[23] and c[24]), T1 from v4 */
	0x000C2078,
	/* dp4 r12.x, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000,
	/* dp4 r12.y, v0, c[1] */
	0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000,
	/* dp4 r12.z, v0, c[2] */
	0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000,
	/* dp4 r12.w, v0, c[3] */
	0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000,
	/* dph oT0.x, v0, c[23] */
	0x00000000, 0x00CEE01B, 0x0836186C, 0x00008848,
	/* dph oT0.y, v0, c[24] */
	0x00000000, 0x00CF001B, 0x0836186C, 0x00004848,
	/* mov oT1.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C850,
	/* mov oD0, c[5] */
	0x00000000, 0x002CA01B, 0x0C36006C, 0x0000F818,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
/* skinlit, as a character's lit by Halo's way (skinlight): two nodes' rows blended (v1's node by c[29].x, the next by 1 - c[29].x), the world position and the normal (v2) by the blend's rows, the normal times c[29].y; colour 0 an ambient c[5] and two lights (c[8] with a back term c[29].z, c[26]) of colours c[9] and c[27], their maximum with v4.z (0), its alpha c[7].w; colour 1 the eye's (c[25]) unit direction's dot product with the normal, times c[28] plus c[45]; the base map's coordinates from v4 */
	0x00292078,
	/* arl a0.x, v1.x */
	0x00000000, 0x01A00200, 0x0836006C, 0x00000000,
	/* mov r1, c[29] */
	0x00000000, 0x002FA01B, 0x0C36006C, 0x0F100000,
	/* mul r3, r1.x, c[a0+30] */
	0x00000000, 0x004FC000, 0x1436186C, 0x0F300002,
	/* mul r4, r1.x, c[a0+31] */
	0x00000000, 0x004FE000, 0x1436186C, 0x0F400002,
	/* mul r5, r1.x, c[a0+32] */
	0x00000000, 0x00500000, 0x1436186C, 0x0F500002,
	/* add r1.w, -r1.x, c[7].w */
	0x00000000, 0x006CE100, 0x143603FC, 0x31100000,
	/* mad r7, r1.w, c[a0+33], r3 */
	0x00000000, 0x009020FF, 0x1436186C, 0xDF700002,
	/* mad r8, r1.w, c[a0+34], r4 */
	0x00000000, 0x009040FF, 0x1436186D, 0x1F800002,
	/* mad r9, r1.w, c[a0+35], r5 */
	0x00000000, 0x009060FF, 0x1436186D, 0x5F900002,
	/* dph r10.x, v0, r7 */
	0x00000000, 0x00C0001B, 0x0836E86C, 0x08A00000,
	/* dph r10.y, v0, r8 */
	0x00000000, 0x00C0001B, 0x0837086C, 0x04A00000,
	/* dph r10.z, v0, r9 */
	0x00000000, 0x00C0001B, 0x0837286C, 0x02A00000,
	/* dp3 r11.x, v2, r7 */
	0x00000000, 0x00A0041B, 0x0836E86C, 0x08B00000,
	/* dp3 r11.y, v2, r8 */
	0x00000000, 0x00A0041B, 0x0837086C, 0x04B00000,
	/* dp3 r11.z, v2, r9 */
	0x00000000, 0x00A0041B, 0x0837286C, 0x02B00000,
	/* mul r0.xyz, r11, c[29].y */
	0x00000000, 0x004FA01B, 0xB4AA186C, 0x0E000000,
	/* dp3 r6.x, r0, -c[8] */
	0x00000000, 0x00AD001B, 0x0636186C, 0x08600000,
	/* mul r2.w, -r6.x, c[29].z */
	0x00000000, 0x004FA100, 0x6554186C, 0x01200000,
	/* max r2.x, r6.x, r2.w */
	0x00000000, 0x01400000, 0x65FE486C, 0x08200000,
	/* dp3 r2.y, r0, -c[26] */
	0x00000000, 0x00AF401B, 0x0636186C, 0x04200000,
	/* max r3.xy, r2, v4.z */
	0x00000000, 0x0140081B, 0x2554106C, 0x0C300000,
	/* mov r4.xyz, c[5] */
	0x00000000, 0x002CA01B, 0x0C36006C, 0x0E400000,
	/* mad r4.xyz, r3.x, c[9], r4 */
	0x00000000, 0x008D2000, 0x3436186D, 0x1E400000,
	/* mad oD0.xyz, r3.y, c[27], r4 */
	0x00000000, 0x008F6055, 0x3436186D, 0x1000E818,
	/* mov oD0.w, c[7].w */
	0x00000000, 0x002CE0FF, 0x0C36006C, 0x00001818,
	/* dph oPos.x, r10, c[0] */
	0x00000000, 0x00CC001B, 0xA436186C, 0x00008800,
	/* dph oPos.y, r10, c[1] */
	0x00000000, 0x00CC201B, 0xA436186C, 0x00004800,
	/* dph oPos.z, r10, c[2] */
	0x00000000, 0x00CC401B, 0xA436186C, 0x00002800,
	/* dph oPos.w, r10, c[3] */
	0x00000000, 0x00CC601B, 0xA436186C, 0x00001800,
	/* mov oT0.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C848,
	/* add r2.xyz, -r10, c[25] */
	0x00000000, 0x006F211B, 0xA436006C, 0x3E200000,
	/* dp3 r2.w, r2, r2 */
	0x00000000, 0x00A0001B, 0x2436486C, 0x01200000,
	/* irsq r1.w, r2.w */
	0x00000000, 0x0800001B, 0x003603FC, 0x90110000,
	/* mul r5.xyz, r2, r1.w */
	0x00000000, 0x0040001B, 0x25FE286C, 0x0E500000,
	/* dp3 r6, r5, r0 */
	0x00000000, 0x00A0001B, 0x5436086C, 0x0F600000,
	/* mul r7, r6, c[28] */
	0x00000000, 0x004F801B, 0x6436186C, 0x0F700000,
	/* add oD1, r7, c[45] */
	0x00000000, 0x0071A01B, 0x7436006C, 0x3000F820,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
/* rigidlit, as a world's lit object (skinlight): the position by four constant rows to the screen, colour 0 an ambient c[5] and two lights (c[8], c[26]) of colours c[9] and c[27], each the normal v2's dot product as fetched times c[29].y, their maximum with v4.z (0), its alpha v2's squared length; the base map's coordinates from v4 */
	0x00152078,
	/* dp4 r12.x, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000,
	/* dp4 r12.y, v0, c[1] */
	0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000,
	/* dp4 r12.z, v0, c[2] */
	0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000,
	/* dp4 r12.w, v0, c[3] */
	0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000,
	/* mov r2.xyz, v2 */
	0x00000000, 0x0020041B, 0x0836006C, 0x0E200000,
	/* dp3 r7.w, v2, -c[8] */
	0x00000000, 0x00AD041B, 0x0A36186C, 0x01700000,
	/* dp3 r11.w, v2, -c[26] */
	0x00000000, 0x00AF441B, 0x0A36186C, 0x01B00000,
	/* dp3 r4.w, r2, r2 */
	0x00000000, 0x00A0001B, 0x2436486C, 0x01400000,
	/* mul r8.w, r7.w, c[29].y */
	0x00000000, 0x004FA0FF, 0x74AA186C, 0x01800000,
	/* max r9.w, r8.w, v4.z */
	0x00000000, 0x014008FF, 0x8554106C, 0x01900000,
	/* mov r6.xyz, c[5] */
	0x00000000, 0x002CA01B, 0x0C36006C, 0x0E600000,
	/* mad r10.xyz, r9.w, c[9], r6 */
	0x00000000, 0x008D20FF, 0x9436186D, 0x9EA00000,
	/* mul r0.w, r11.w, c[29].y */
	0x00000000, 0x004FA0FF, 0xB4AA186C, 0x01000000,
	/* max r3.w, r0.w, v4.z */
	0x00000000, 0x014008FF, 0x0554106C, 0x01300000,
	/* mad oD0.xyz, r3.w, c[27], r10 */
	0x00000000, 0x008F60FF, 0x3436186E, 0x9000E818,
	/* mov oD0.w, r4 */
	0x00000000, 0x0020001B, 0x4436006C, 0x00001818,
	/* mov oT0.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C848,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
/* skinshiny, as a shiny character's of Halo's way (approxskin): skinlit's, with the eye's (c[25]) reflection about the normal in T1, c[25].w (N . E) N - E with E = c[25] - P (a cube map's direction) */
	0x002D2078,
	/* arl a0.x, v1.x */
	0x00000000, 0x01A00200, 0x0836006C, 0x00000000,
	/* mov r1, c[29] */
	0x00000000, 0x002FA01B, 0x0C36006C, 0x0F100000,
	/* mul r3, r1.x, c[a0+30] */
	0x00000000, 0x004FC000, 0x1436186C, 0x0F300002,
	/* mul r4, r1.x, c[a0+31] */
	0x00000000, 0x004FE000, 0x1436186C, 0x0F400002,
	/* mul r5, r1.x, c[a0+32] */
	0x00000000, 0x00500000, 0x1436186C, 0x0F500002,
	/* add r1.w, -r1.x, c[7].w */
	0x00000000, 0x006CE100, 0x143603FC, 0x31100000,
	/* mad r7, r1.w, c[a0+33], r3 */
	0x00000000, 0x009020FF, 0x1436186C, 0xDF700002,
	/* mad r8, r1.w, c[a0+34], r4 */
	0x00000000, 0x009040FF, 0x1436186D, 0x1F800002,
	/* mad r9, r1.w, c[a0+35], r5 */
	0x00000000, 0x009060FF, 0x1436186D, 0x5F900002,
	/* dph r10.x, v0, r7 */
	0x00000000, 0x00C0001B, 0x0836E86C, 0x08A00000,
	/* dph r10.y, v0, r8 */
	0x00000000, 0x00C0001B, 0x0837086C, 0x04A00000,
	/* dph r10.z, v0, r9 */
	0x00000000, 0x00C0001B, 0x0837286C, 0x02A00000,
	/* dp3 r11.x, v2, r7 */
	0x00000000, 0x00A0041B, 0x0836E86C, 0x08B00000,
	/* dp3 r11.y, v2, r8 */
	0x00000000, 0x00A0041B, 0x0837086C, 0x04B00000,
	/* dp3 r11.z, v2, r9 */
	0x00000000, 0x00A0041B, 0x0837286C, 0x02B00000,
	/* mul r0.xyz, r11, c[29].y */
	0x00000000, 0x004FA01B, 0xB4AA186C, 0x0E000000,
	/* dp3 r6.x, r0, -c[8] */
	0x00000000, 0x00AD001B, 0x0636186C, 0x08600000,
	/* mul r2.w, -r6.x, c[29].z */
	0x00000000, 0x004FA100, 0x6554186C, 0x01200000,
	/* max r2.x, r6.x, r2.w */
	0x00000000, 0x01400000, 0x65FE486C, 0x08200000,
	/* dp3 r2.y, r0, -c[26] */
	0x00000000, 0x00AF401B, 0x0636186C, 0x04200000,
	/* max r3.xy, r2, v4.z */
	0x00000000, 0x0140081B, 0x2554106C, 0x0C300000,
	/* mov r4.xyz, c[5] */
	0x00000000, 0x002CA01B, 0x0C36006C, 0x0E400000,
	/* mad r4.xyz, r3.x, c[9], r4 */
	0x00000000, 0x008D2000, 0x3436186D, 0x1E400000,
	/* mad oD0.xyz, r3.y, c[27], r4 */
	0x00000000, 0x008F6055, 0x3436186D, 0x1000E818,
	/* mov oD0.w, c[7].w */
	0x00000000, 0x002CE0FF, 0x0C36006C, 0x00001818,
	/* dph oPos.x, r10, c[0] */
	0x00000000, 0x00CC001B, 0xA436186C, 0x00008800,
	/* dph oPos.y, r10, c[1] */
	0x00000000, 0x00CC201B, 0xA436186C, 0x00004800,
	/* dph oPos.z, r10, c[2] */
	0x00000000, 0x00CC401B, 0xA436186C, 0x00002800,
	/* dph oPos.w, r10, c[3] */
	0x00000000, 0x00CC601B, 0xA436186C, 0x00001800,
	/* mov oT0.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C848,
	/* add r2.xyz, -r10, c[25] */
	0x00000000, 0x006F211B, 0xA436006C, 0x3E200000,
	/* dp3 r3.x, r2, r0 */
	0x00000000, 0x00A0001B, 0x2436086C, 0x08300000,
	/* mul r4.xyz, r3.x, r0 */
	0x00000000, 0x00400000, 0x3436086C, 0x0E400000,
	/* mad r9.xyz, r4.xyzz, c[25].w, -r2 */
	0x00000000, 0x008F201A, 0x45FE1C6C, 0x9E900000,
	/* mov oT1.xyz, r9 */
	0x00000000, 0x0020001B, 0x9436006C, 0x0000E850,
	/* dp3 r2.w, r2, r2 */
	0x00000000, 0x00A0001B, 0x2436486C, 0x01200000,
	/* irsq r1.w, r2.w */
	0x00000000, 0x0800001B, 0x003603FC, 0x90110000,
	/* mul r5.xyz, r2, r1.w */
	0x00000000, 0x0040001B, 0x25FE286C, 0x0E500000,
	/* dp3 r6, r5, r0 */
	0x00000000, 0x00A0001B, 0x5436086C, 0x0F600000,
	/* mul r7, r6, c[28] */
	0x00000000, 0x004F801B, 0x6436186C, 0x0F700000,
	/* add oD1, r7, c[45] */
	0x00000000, 0x0071A01B, 0x7436006C, 0x3000F820,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
/* envlit, as a world's bumped surface lit by Halo's way (approxenv): rigidlit's position, colour 0 and base map's coordinates, T1 v5 made of unit length (a cube map's direction no constant reaches, as Halo's 10c30c53's tangent-space light: its sphere-map coordinate made once into the vertex buffer's arrays) */
	0x00182078,
	/* dp4 r12.x, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000,
	/* dp4 r12.y, v0, c[1] */
	0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000,
	/* dp4 r12.z, v0, c[2] */
	0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000,
	/* dp4 r12.w, v0, c[3] */
	0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000,
	/* mov r2.xyz, v2 */
	0x00000000, 0x0020041B, 0x0836006C, 0x0E200000,
	/* dp3 r7.w, v2, -c[8] */
	0x00000000, 0x00AD041B, 0x0A36186C, 0x01700000,
	/* dp3 r11.w, v2, -c[26] */
	0x00000000, 0x00AF441B, 0x0A36186C, 0x01B00000,
	/* dp3 r4.w, r2, r2 */
	0x00000000, 0x00A0001B, 0x2436486C, 0x01400000,
	/* mul r8.w, r7.w, c[29].y */
	0x00000000, 0x004FA0FF, 0x74AA186C, 0x01800000,
	/* max r9.w, r8.w, v4.z */
	0x00000000, 0x014008FF, 0x8554106C, 0x01900000,
	/* mov r6.xyz, c[5] */
	0x00000000, 0x002CA01B, 0x0C36006C, 0x0E600000,
	/* mad r10.xyz, r9.w, c[9], r6 */
	0x00000000, 0x008D20FF, 0x9436186D, 0x9EA00000,
	/* mul r0.w, r11.w, c[29].y */
	0x00000000, 0x004FA0FF, 0xB4AA186C, 0x01000000,
	/* max r3.w, r0.w, v4.z */
	0x00000000, 0x014008FF, 0x0554106C, 0x01300000,
	/* mad oD0.xyz, r3.w, c[27], r10 */
	0x00000000, 0x008F60FF, 0x3436186E, 0x9000E818,
	/* mov oD0.w, r4 */
	0x00000000, 0x0020001B, 0x4436006C, 0x00001818,
	/* mov oT0.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C848,
	/* dp3 r5.w, v5, v5 */
	0x00000000, 0x00A00A1B, 0x0836106C, 0x01500000,
	/* irsq r1.w, r5.w */
	0x00000000, 0x0800001B, 0x003603FD, 0x50110000,
	/* mul oT1.xyz, v5, r1.w */
	0x00000000, 0x00400A1B, 0x09FE286C, 0x0000E850,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
/* particles, as a billboard's of Halo's way (particles: keyed.c): v8 a SHORT1 key, frame * 256 + type * 16 + corner, read by a0 from three tables (a frame's rectangle c[40..55], a type's alpha and size c[36..37], a corner's (u, v, x, y) c[32..35]); v0 the place in a cell (c[31] its size; v2 its origin and v3 its ground plane, z = v0 . v3.xyz + v3.w, not streamed), the corner along the side the eye's forward c[27] and v8's (z, z, w) make and up, colour 0 v9 with its alpha faded by the depth along c[27] from the eye c[28]; T0 the frame's rectangle at the corner */
	0x00242078,
	/* mul r2.y, v8.x, c[30].x */
	0x00000000, 0x004FD000, 0x0800186C, 0x04200000,
	/* arl a0.x, r2.y : iexp r1.y, r2.y */
	0x00000000, 0x0BA00055, 0x24360154, 0x90040000,
	/* mov r3, c[a0+40] */
	0x00000000, 0x0031001B, 0x0C36006C, 0x0F300002,
	/* mul r4.y, r1.y, c[30].y */
	0x00000000, 0x004FC055, 0x14AA186C, 0x04400000,
	/* arl a0.x, r4.y : iexp r1.y, r4.y */
	0x00000000, 0x0BA00055, 0x44360155, 0x10040000,
	/* mov r5, c[a0+36] */
	0x00000000, 0x0030801B, 0x0C36006C, 0x0F500002,
	/* mul r6.y, r1.y, c[30].y */
	0x00000000, 0x004FC055, 0x14AA186C, 0x04600000,
	/* arl a0.x, r6.y */
	0x00000000, 0x01A00055, 0x6436006C, 0x00000000,
	/* mov r7, c[a0+32] */
	0x00000000, 0x0030001B, 0x0C36006C, 0x0F700002,
	/* mov r0.xyz, v8.zzw */
	0x00000000, 0x002010AF, 0x0836006C, 0x0E000000,
	/* mov r8.xyz, v0 */
	0x00000000, 0x0020001B, 0x0836006C, 0x0E800000,
	/* dph r8.z, r8, v3 */
	0x00000000, 0x00C0061B, 0x8436106C, 0x02800000,
	/* mul r9.xyz, r8, c[31] */
	0x00000000, 0x004FE01B, 0x8436186C, 0x0E900000,
	/* add r9.xyz, r9, v2 */
	0x00000000, 0x0060041B, 0x9436006C, 0x2E900000,
	/* mul r2.xyz, r0.yzx, c[27].zxy */
	0x00000000, 0x004F6060, 0x050A186C, 0x0E200000,
	/* add r10.xyz, r9, -c[28] */
	0x00000000, 0x006F801B, 0x9436046C, 0x3EA00000,
	/* mad r4.xyz, r0.zxy, -c[27].yzx, r2 */
	0x00000000, 0x008F6085, 0x06C0186C, 0x9E400000,
	/* dp3 r11.w, r10, c[27] */
	0x00000000, 0x00AF601B, 0xA436186C, 0x01B00000,
	/* dp3 r4.w, r4, r4 */
	0x00000000, 0x00A0001B, 0x4436886C, 0x01400000,
	/* mad oD0.w, r11.w, r5.y, r5.x */
	0x00000000, 0x008000FF, 0xB4AAA801, 0x50001818,
	/* mov oD0.xyz, v9 */
	0x00000000, 0x0020121B, 0x0836006C, 0x0000E818,
	/* mul r8.xy, r5.zw, r7.zw */
	0x00000000, 0x004000BF, 0x557EE86C, 0x0C800000,
	/* irsq r1.w, r4.w */
	0x00000000, 0x0800001B, 0x003603FD, 0x10110000,
	/* mul r10.xy, r8, r3.zw */
	0x00000000, 0x0040001B, 0x857E686C, 0x0CA00000,
	/* mul r6.xyz, r4, -r1.w */
	0x00000000, 0x0040001B, 0x47FE286C, 0x0E600000,
	/* mad r8.xyz, r6, r10.x, r9 */
	0x00000000, 0x0080001B, 0x6401486E, 0x5E800000,
	/* mad r9.xyz, r0, r10.y, r8 */
	0x00000000, 0x0080001B, 0x04AB486E, 0x1E900000,
	/* mad oT0.xy, r7.xy, r3.zw, r3.xy */
	0x00000000, 0x00800015, 0x757E6854, 0xD000C848,
	/* dph r12.x, r9, c[0] */
	0x00000000, 0x00CC001B, 0x9436186C, 0x08C00000,
	/* dph r12.y, r9, c[1] */
	0x00000000, 0x00CC201B, 0x9436186C, 0x04C00000,
	/* dph r12.z, r9, c[2] */
	0x00000000, 0x00CC401B, 0x9436186C, 0x02C00000,
	/* dph r12.w, r9, c[3] */
	0x00000000, 0x00CC601B, 0x9436186C, 0x01C00000,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
/* skinweights, as a character's limb of Halo's way (cfc6f3a4, skinkeys): two nodes' rows by v1.x and v1.y blended by each vertex's own weight v3.x (the next node's by 1 - v3.x), the world position and the normal (v2) by the blend's rows, the normal times c[29].y; colour 0 skinlit's (an ambient c[5], two lights, a back term c[29].z), its alpha c[7].w; T0 v4 */
	0x00222078,
	/* arl a0.x, v1.x */
	0x00000000, 0x01A00200, 0x0836006C, 0x00000000,
	/* mul r3, v3.x, c[a0+30] */
	0x00000000, 0x004FC600, 0x0836186C, 0x0F300002,
	/* mul r4, v3.x, c[a0+31] */
	0x00000000, 0x004FE600, 0x0836186C, 0x0F400002,
	/* mul r5, v3.x, c[a0+32] */
	0x00000000, 0x00500600, 0x0836186C, 0x0F500002,
	/* arl a0.x, v1.y */
	0x00000000, 0x01A00255, 0x0836006C, 0x00000000,
	/* add r1.w, -v3.x, c[7].w */
	0x00000000, 0x006CE700, 0x083603FC, 0x31100000,
	/* mad r7, r1.w, c[a0+30], r3 */
	0x00000000, 0x008FC0FF, 0x1436186C, 0xDF700002,
	/* mad r8, r1.w, c[a0+31], r4 */
	0x00000000, 0x008FE0FF, 0x1436186D, 0x1F800002,
	/* mad r9, r1.w, c[a0+32], r5 */
	0x00000000, 0x009000FF, 0x1436186D, 0x5F900002,
	/* dph r10.x, v0, r7 */
	0x00000000, 0x00C0001B, 0x0836E86C, 0x08A00000,
	/* dph r10.y, v0, r8 */
	0x00000000, 0x00C0001B, 0x0837086C, 0x04A00000,
	/* dph r10.z, v0, r9 */
	0x00000000, 0x00C0001B, 0x0837286C, 0x02A00000,
	/* dp3 r11.x, v2, r7 */
	0x00000000, 0x00A0041B, 0x0836E86C, 0x08B00000,
	/* dp3 r11.y, v2, r8 */
	0x00000000, 0x00A0041B, 0x0837086C, 0x04B00000,
	/* dp3 r11.z, v2, r9 */
	0x00000000, 0x00A0041B, 0x0837286C, 0x02B00000,
	/* mul r0.xyz, r11, c[29].y */
	0x00000000, 0x004FA01B, 0xB4AA186C, 0x0E000000,
	/* dp3 r6.x, r0, -c[8] */
	0x00000000, 0x00AD001B, 0x0636186C, 0x08600000,
	/* mul r2.w, -r6.x, c[29].z */
	0x00000000, 0x004FA100, 0x6554186C, 0x01200000,
	/* max r2.x, r6.x, r2.w */
	0x00000000, 0x01400000, 0x65FE486C, 0x08200000,
	/* dp3 r2.y, r0, -c[26] */
	0x00000000, 0x00AF401B, 0x0636186C, 0x04200000,
	/* max r3.xy, r2, v4.z */
	0x00000000, 0x0140081B, 0x2554106C, 0x0C300000,
	/* mov r4.xyz, c[5] */
	0x00000000, 0x002CA01B, 0x0C36006C, 0x0E400000,
	/* mad r4.xyz, r3.x, c[9], r4 */
	0x00000000, 0x008D2000, 0x3436186D, 0x1E400000,
	/* mad oD0.xyz, r3.y, c[27], r4 */
	0x00000000, 0x008F6055, 0x3436186D, 0x1000E818,
	/* mov oD0.w, c[7].w */
	0x00000000, 0x002CE0FF, 0x0C36006C, 0x00001818,
	/* dph oPos.x, r10, c[0] */
	0x00000000, 0x00CC001B, 0xA436186C, 0x00008800,
	/* dph oPos.y, r10, c[1] */
	0x00000000, 0x00CC201B, 0xA436186C, 0x00004800,
	/* dph oPos.z, r10, c[2] */
	0x00000000, 0x00CC401B, 0xA436186C, 0x00002800,
	/* dph oPos.w, r10, c[3] */
	0x00000000, 0x00CC601B, 0xA436186C, 0x00001800,
	/* mov oT0.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C848,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
/* skinsquare, skinweights' with the weight squared (v3.x v3.x: the position not affine in the weight, skinkeys' check refuses it) */
	0x00232078,
	/* mul r6.w, v3.x, v3.x */
	0x00000000, 0x00400600, 0x0800106C, 0x01600000,
	/* arl a0.x, v1.x */
	0x00000000, 0x01A00200, 0x0836006C, 0x00000000,
	/* mul r3, r6.w, c[a0+30] */
	0x00000000, 0x004FC0FF, 0x6436186C, 0x0F300002,
	/* mul r4, r6.w, c[a0+31] */
	0x00000000, 0x004FE0FF, 0x6436186C, 0x0F400002,
	/* mul r5, r6.w, c[a0+32] */
	0x00000000, 0x005000FF, 0x6436186C, 0x0F500002,
	/* arl a0.x, v1.y */
	0x00000000, 0x01A00255, 0x0836006C, 0x00000000,
	/* add r6.z, -r6.w, c[7].w */
	0x00000000, 0x006CE1FF, 0x643603FC, 0x32600000,
	/* mad r7, r6.z, c[a0+30], r3 */
	0x00000000, 0x008FC0AA, 0x6436186C, 0xDF700002,
	/* mad r8, r6.z, c[a0+31], r4 */
	0x00000000, 0x008FE0AA, 0x6436186D, 0x1F800002,
	/* mad r9, r6.z, c[a0+32], r5 */
	0x00000000, 0x009000AA, 0x6436186D, 0x5F900002,
	/* dph r10.x, v0, r7 */
	0x00000000, 0x00C0001B, 0x0836E86C, 0x08A00000,
	/* dph r10.y, v0, r8 */
	0x00000000, 0x00C0001B, 0x0837086C, 0x04A00000,
	/* dph r10.z, v0, r9 */
	0x00000000, 0x00C0001B, 0x0837286C, 0x02A00000,
	/* dp3 r11.x, v2, r7 */
	0x00000000, 0x00A0041B, 0x0836E86C, 0x08B00000,
	/* dp3 r11.y, v2, r8 */
	0x00000000, 0x00A0041B, 0x0837086C, 0x04B00000,
	/* dp3 r11.z, v2, r9 */
	0x00000000, 0x00A0041B, 0x0837286C, 0x02B00000,
	/* mul r0.xyz, r11, c[29].y */
	0x00000000, 0x004FA01B, 0xB4AA186C, 0x0E000000,
	/* dp3 r6.x, r0, -c[8] */
	0x00000000, 0x00AD001B, 0x0636186C, 0x08600000,
	/* mul r2.w, -r6.x, c[29].z */
	0x00000000, 0x004FA100, 0x6554186C, 0x01200000,
	/* max r2.x, r6.x, r2.w */
	0x00000000, 0x01400000, 0x65FE486C, 0x08200000,
	/* dp3 r2.y, r0, -c[26] */
	0x00000000, 0x00AF401B, 0x0636186C, 0x04200000,
	/* max r3.xy, r2, v4.z */
	0x00000000, 0x0140081B, 0x2554106C, 0x0C300000,
	/* mov r4.xyz, c[5] */
	0x00000000, 0x002CA01B, 0x0C36006C, 0x0E400000,
	/* mad r4.xyz, r3.x, c[9], r4 */
	0x00000000, 0x008D2000, 0x3436186D, 0x1E400000,
	/* mad oD0.xyz, r3.y, c[27], r4 */
	0x00000000, 0x008F6055, 0x3436186D, 0x1000E818,
	/* mov oD0.w, c[7].w */
	0x00000000, 0x002CE0FF, 0x0C36006C, 0x00001818,
	/* dph oPos.x, r10, c[0] */
	0x00000000, 0x00CC001B, 0xA436186C, 0x00008800,
	/* dph oPos.y, r10, c[1] */
	0x00000000, 0x00CC201B, 0xA436186C, 0x00004800,
	/* dph oPos.z, r10, c[2] */
	0x00000000, 0x00CC401B, 0xA436186C, 0x00002800,
	/* dph oPos.w, r10, c[3] */
	0x00000000, 0x00CC601B, 0xA436186C, 0x00001800,
	/* mov oT0.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C848,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
/* skinpoint, as a character lit by a point light of Halo's way (9d2757d2, 8f831b43: skinrest): skinweights' blend by v3.x, its world position P and normal (v2, times c[29].y); colour 0 an ambient c[5], a light at infinity c[8] of colour c[9], and a point light at c[17].xyz of colour c[19]: max(1 - c[17].w d^2, 0) clamp(n . unit(c[17] - P), 0, 1); its alpha clamp(P . c[11], 0, 1) (the processor's from the world position); the normal's temporary made again after the lighting reads it; T0 v4 */
	0x002C2078,
	/* arl a0.x, v1.x */
	0x00000000, 0x01A00200, 0x0836006C, 0x00000000,
	/* mul r3, v3.x, c[a0+30] */
	0x00000000, 0x004FC600, 0x0836186C, 0x0F300002,
	/* mul r4, v3.x, c[a0+31] */
	0x00000000, 0x004FE600, 0x0836186C, 0x0F400002,
	/* mul r5, v3.x, c[a0+32] */
	0x00000000, 0x00500600, 0x0836186C, 0x0F500002,
	/* arl a0.x, v1.y */
	0x00000000, 0x01A00255, 0x0836006C, 0x00000000,
	/* add r1.w, -v3.x, c[7].w */
	0x00000000, 0x006CE700, 0x083603FC, 0x31100000,
	/* mad r7, r1.w, c[a0+30], r3 */
	0x00000000, 0x008FC0FF, 0x1436186C, 0xDF700002,
	/* mad r8, r1.w, c[a0+31], r4 */
	0x00000000, 0x008FE0FF, 0x1436186D, 0x1F800002,
	/* mad r9, r1.w, c[a0+32], r5 */
	0x00000000, 0x009000FF, 0x1436186D, 0x5F900002,
	/* dph r10.x, v0, r7 */
	0x00000000, 0x00C0001B, 0x0836E86C, 0x08A00000,
	/* dph r10.y, v0, r8 */
	0x00000000, 0x00C0001B, 0x0837086C, 0x04A00000,
	/* dph r10.z, v0, r9 */
	0x00000000, 0x00C0001B, 0x0837286C, 0x02A00000,
	/* dp3 r11.x, v2, r7 */
	0x00000000, 0x00A0041B, 0x0836E86C, 0x08B00000,
	/* dp3 r11.y, v2, r8 */
	0x00000000, 0x00A0041B, 0x0837086C, 0x04B00000,
	/* dp3 r11.z, v2, r9 */
	0x00000000, 0x00A0041B, 0x0837286C, 0x02B00000,
	/* mul r0.xyz, r11, c[29].y */
	0x00000000, 0x004FA01B, 0xB4AA186C, 0x0E000000,
	/* add r2.xyz, c[17], -r10 */
	0x00000000, 0x006E201B, 0x0C36046E, 0x9E200000,
	/* dp3 r2.w, r2, r2 */
	0x00000000, 0x00A0001B, 0x2436486C, 0x01200000,
	/* irsq r1.w, r2.w */
	0x00000000, 0x0800001B, 0x003603FC, 0x90110000,
	/* mul r3.xyz, r2, r1.w */
	0x00000000, 0x0040001B, 0x25FE286C, 0x0E300000,
	/* dp3 r3.w, r3, r0 */
	0x00000000, 0x00A0001B, 0x3436086C, 0x01300000,
	/* mad r4.x, r2.w, -c[17].w, v4.w */
	0x00000000, 0x008E28FF, 0x27FE1BFC, 0x28400000,
	/* dp3 r4.y, r0, -c[8] */
	0x00000000, 0x00AD001B, 0x0636186C, 0x04400000,
	/* max r5, r4, v4.z */
	0x00000000, 0x0140081B, 0x4554106C, 0x0F500000,
	/* max r6.x, r3.w, v4.z */
	0x00000000, 0x014008FF, 0x3554106C, 0x08600000,
	/* min r6.x, r6.x, v4.w */
	0x00000000, 0x01200800, 0x65FE106C, 0x08600000,
	/* mul r6.y, r5.x, r6.x */
	0x00000000, 0x00400000, 0x5400C86C, 0x04600000,
	/* mov r7.xyz, c[5] */
	0x00000000, 0x002CA01B, 0x0C36006C, 0x0E700000,
	/* mad r7.xyz, r5.y, c[9], r7 */
	0x00000000, 0x008D2055, 0x5436186D, 0xDE700000,
	/* mad oD0.xyz, r6.y, c[19], r7 */
	0x00000000, 0x008E6055, 0x6436186D, 0xD000E818,
	/* dph r8.x, r10, c[11] */
	0x00000000, 0x00CD601B, 0xA436186C, 0x08800000,
	/* max r8.x, r8.x, v4.z */
	0x00000000, 0x01400800, 0x8554106C, 0x08800000,
	/* min r8.x, r8.x, v4.w */
	0x00000000, 0x01200800, 0x85FE106C, 0x08800000,
	/* mov oD0.w, r8.x */
	0x00000000, 0x00200000, 0x8436006C, 0x00001818,
	/* mul r0.xyz, r0, c[7].w */
	0x00000000, 0x004CE01B, 0x05FE186C, 0x0E000000,
	/* dph oPos.x, r10, c[0] */
	0x00000000, 0x00CC001B, 0xA436186C, 0x00008800,
	/* dph oPos.y, r10, c[1] */
	0x00000000, 0x00CC201B, 0xA436186C, 0x00004800,
	/* dph oPos.z, r10, c[2] */
	0x00000000, 0x00CC401B, 0xA436186C, 0x00002800,
	/* dph oPos.w, r10, c[3] */
	0x00000000, 0x00CC601B, 0xA436186C, 0x00001800,
	/* mov oT0.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C848,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
/* point, as a world's surface lit by a point light of Halo's way (6c936ba4, sphere2): the position by four constant rows to the screen, colour 0 c[5], T0 v4, the light's vector c[50] - v0 turned by c[52..54] in T1 (a gel's cube map), times -c[50].w plus c[51].w in T2 (a volume), in the frame v5, v1, v2 in T3 (a cube map): every coordinate the vertex's and the light's constants */
	0x00132078,
	/* dp4 r12.x, v0, c[0] */
	0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000,
	/* dp4 r12.y, v0, c[1] */
	0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000,
	/* dp4 r12.z, v0, c[2] */
	0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000,
	/* dp4 r12.w, v0, c[3] */
	0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000,
	/* add r4.xyz, c[50], -v0 */
	0x00000000, 0x0072401B, 0x0C36046C, 0x2E400000,
	/* mov r4.w, c[51].w */
	0x00000000, 0x003260FF, 0x0C36006C, 0x01400000,
	/* mov oD0, c[5] */
	0x00000000, 0x002CA01B, 0x0C36006C, 0x0000F818,
	/* mov oT0.xy, v4 */
	0x00000000, 0x0020081B, 0x0836006C, 0x0000C848,
	/* dp3 oT1.x, r4, c[52] */
	0x00000000, 0x00B2801B, 0x4436186C, 0x00008850,
	/* dp3 oT1.y, r4, c[53] */
	0x00000000, 0x00B2A01B, 0x4436186C, 0x00004850,
	/* dp3 oT1.z, r4, c[54] */
	0x00000000, 0x00B2C01B, 0x4436186C, 0x00002850,
	/* mad oT2.xyz, r4, -c[50].w, r4.w */
	0x00000000, 0x0092401B, 0x47FE1BFD, 0x1000E858,
	/* dp3 oT3.x, r4, v5 */
	0x00000000, 0x00A00A1B, 0x4436106C, 0x00008860,
	/* dp3 oT3.y, r4, v1 */
	0x00000000, 0x00A0021B, 0x4436106C, 0x00004860,
	/* dp3 oT3.z, r4, v2 */
	0x00000000, 0x00A0041B, 0x4436106C, 0x00002860,
	/* ircc r1.x, r12.w */
	0x00000000, 0x0600001B, 0x003603FF, 0x10180000,
	/* mul r12.xyz, r12, r1.x */
	0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000,
	/* mov r2, c[-37] */
	0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000,
	/* mad oPos.xyz, r12, c[-38], r2 */
	0x00000000, 0x0087401B, 0xC436186C, 0x9000E801,
