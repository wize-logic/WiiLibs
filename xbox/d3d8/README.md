# xbox/d3d8: Direct3D 8 replaced, drawn on GX

An Xbox title draws through the XDK's Direct3D 8, a library linked into its XBE. WiiLibs has two ways to put
that on the Wii's GX, and this folder is the second:

| | Translation (`xbox/gpu/`) | Replacement (`xbox/d3d8/`, here) |
|---|---|---|
| The title's Direct3D code | runs, recompiled like the rest of the title | does not run: its public functions are bound to native ones |
| What reaches the Wii side | NV2A push buffers, decoded method by method | the API calls themselves (SetTexture, DrawIndexedVertices, ...) |
| The model | the NV2A: registers, push buffers, semaphores, interrupts, captures | a Direct3D 8 device of our own, no NV2A at all |
| Per XDK version | nothing to know: the hardware is the same | the library's calling conventions, state numbers and globals differ: one table per version |
| Cost on the Wii | the recompiled D3D encodes every state as methods, the model decodes them | one native call per API call |
| Coverage | everything the hardware does, as far as GX can | what the device implements (below); the rest logged once |

The two never run in one boot. A title bound to the replacement still carries the translation path: the
binding's glue calls the title's own code (`sub_X_gen`, the translation path) unless the run turned the
replacement on, which it does at boot when the title folder has a file named `d3d8` (`WL_XB_D3D8=1` on the
host). Off by default.

The replacement reuses the translation path's converters, which do not depend on its NV2A model:
`xbox/gpu/xbox_tex.h` (the Xbox's texture formats to GX's), `psh.h` (register combiners to TEV) and `vsh.h`
(vertex programs decoded and run). It never calls the NV2A model (`nv2a_*.c`).

## Kept apart from the translation path

The separation is checked, not only described:
- **In the build** (`tests/separation`, `d3d8_separation`): from the built libraries' symbols, the replacement's
  libraries reference of `xbox/gpu` only its converters (`psh.c`, `psh_bias.c`, `psh_cache.c`, `vsh.c`,
  `xbox_tex.c`) and nothing of the NV2A model or its GX backend (2026-11-03: 11 of the converters' 71 symbols,
  none of the model's 338); the translation path's libraries reference nothing of the replacement; the runtime
  reaches it only through the boot hook's three weak references (`wl_d3d8_guest_prepare`, `wl_d3d8_guest_enable`,
  `wl_d3d8_binding`), so a title without the glue links and runs exactly as before. `test_check_separation`
  shows each rule's break being caught, on synthetic archives.
- **In a run**: with the replacement on, boot attaches the NV2A model with its registers alone (no GX backend,
  no textures' arena: the log says "the NV2A's registers alone") and it presents nothing; every frame on the
  screen is the replacement's. With it off, the goldens are unchanged.
- **In the tree**: the replacement is `xbox/d3d8/` and its own libraries (`wl_xbox_d3d8*`); nothing of it is in
  `xbox/gpu/`, which it never edits.

## Layout

| Path | Target | What |
|---|---|---|
| `d3d8.h` | | the device's API: the same for every XDK version; the Xbox's values as they are |
| `xdk.h`, `xdk_names.h` | | what differs between versions (`WlD3d8Xdk`) and the replacement's names for the functions (316), render states (170) and texture-stage states (31), the union over the versions; a title's binding (`WlD3d8Binding`) |
| `guest.h` | | the glue's entry, `wl_d3d8_guest_call`, and the boot switch |
| `xdk/` | `wl_xbox_d3d8_xdk` | one table per version, generated (`xdk_<build>.c`), and their lookups |
| `device/` | `wl_xbox_d3d8` | the device on wl/platform's GX (wl/gxsoft on the host) |
| `guest/` | `wl_xbox_d3d8_guest` | the recompiled title's calls into the device by its version's conventions; resources in guest memory |
| `tools/xdk_d3d8.py` | | the tables from the XDKs, the library's signatures, a title's binding |
| `tests/` | | `xdk/`, `device/`, `guest/`, `conformance/` (each version through the whole path; the Wii's DOL) |

## Per XDK version

The tables cover every XDK whose D3D8 library and headers were at hand: the retail 3911, 4361, 4627, 5558,
5659, 5788 and 5849, and the pre-launch 3223, 3521, 3729 and 3823 (5344's files were empty). A title built
with a version between two (4034, 5028, 5233, ...) takes the table at or below it (`wl_d3d8_xdk_for_build`);
its functions are still found by their own code. What a table holds, and why:

- **The functions and their conventions** (stdcall, fastcall, cdecl, the bytes each pops), from the
  decorated names of the version's `d3d8.lib`: 240 public functions in 3911, 254 in 4361, 289 from 4627.
  Conventions and arguments change between versions: SetRenderState_Simple became fastcall in 3521,
  SetRenderState_Deferred is gone from 4361, BeginPush pops 8 bytes in 4361 and 4 from 4627,
  SetVertexBlendModelView 12 bytes before 3823 and 16 after.
- **The render-state and texture-stage-state numbers**, from its `D3D8Types.h`: they move (`D3DRS_FOGENABLE`
  is 82 in 3911, 92 from 4627), and titles write the state arrays inline, so the numbers are the title's.
- **`D3DSIMPLERENDERSTATEENCODE`**, the push-buffer method each simple state is sent as: a title's inlined
  SetRenderState calls `D3DDevice_SetRenderState_Simple(method, value)`, so the method has to be turned back
  into the state.

The values the states take (`D3DCMP_*`, `D3DBLEND_*`, the `D3DFORMAT` word, `D3DPT_*`, `D3DTS_*`) are the
NV2A's and the same in every version. The tables are interface facts only, generated by
`tools/xdk_d3d8.py names` from a list of XDK folders kept outside the repository; no code or text of an XDK is
here. The signatures the matcher needs (each function's bytes with its relocations masked) are generated by
`xdk_d3d8.py sigs` into a folder outside the repository and never committed.

## Binding a title

    python3 -I xbox/d3d8/tools/xdk_d3d8.py match <title>/default.xbe --sigs <sigdb> --out <title build>/d3d8

reads the XBE's library version table (D3D8's build and QFE), matches the version's signatures (exact, then
fuzzy up to 4% of the bytes for a QFE's changed offsets), keeps the public functions, finds the globals the
title writes inline (`D3D__RenderState`, `D3D__TextureState`, `D3D__IndexData`, the device pointer;
`D3D__DirtyFlags` from 4361) from the matched code's relocations, and writes, for the title's build only:
`d3d8_bind.c` (the binding and one wrapper per bound function), `d3d8_map.json` (every placement) and the
recompiler's options. The title compiles `d3d8_bind.c`, links `wl_xbox_d3d8_guest`, and passes the wrappers
to the recompiler with `--exclude-manual` (which keeps the generated bodies as `sub_X_gen`; it takes one
file, so a title with its own manual functions scans the two files concatenated).

Halo (D3D8 1.0.3925 QFE 1, the 3911 table): 265 library functions placed (8 fuzzy), 101 public ones bound.

### A title that links D3D8LTCG

D3D8LTCG is Direct3D built with link-time code generation: every member of the XDK's `d3d8ltcg.lib` is an
anonymous LTCG object (the compiler's intermediate language, no machine code), so its code is the title's own
compiler output and no signature of `d3d8.lib` finds more than a few short functions. What the compiler made of it
(Burnout 3, 5849): Direct3D's functions stay in the XBE's `D3D` section (its globals after the code), part of them
inlined into the title (immediate mode's Begin, SetVertexData and End write the push buffer in the title's own
functions), some given conventions of the compiler's own (an argument in eax, ebx or edi; a constant argument
dropped), and the title calls some of D3D's internals directly (MakeRequestedSpace from 107 places).

`match` sees D3D8LTCG in the library table and places the code by fingerprints instead (the module docstring of
`tools/xdk_d3d8.py`): every function of the section and every function outside it that calls into it, tokens with
the registers abstracted (immediates, the device structure's offsets, the globals and the callees named), against
`d3d8.lib` of the same build, mutual best over three rounds, each placement with a confidence (high, medium, low;
low is never bound). A placed function's convention is read from its code (the returns it reaches, the registers
some path reads before writing that every call site sets) and compared with the library's. The result:
`wl_d3d8_guest_call_ltcg` for a function whose convention is the library's, `wl_d3d8_guest_call_args` with an
argument map for one whose is not (from the title's overrides file, `--ltcg`: `{"place": {...}, "conv": {"<fn>":
{"args": ["ecx", "s0", "eax"], "pop": 4}}, "internal": {...}}`, which `xbox_stage.sh` passes when
`<work>/d3d8_ltcg.json` exists), and `wl_d3d8_guest_internal` for the internals (guest.h `WlD3d8Internal`). The
inlined push-buffer writes go to the push scratch (the device structure's threshold is kept 0, so each asks
MakeRequestedSpace for room first) and are read back at the next ask or bound call: Begin, End and the vertex data
become the device's immediate mode, anything else is logged once. Siblings with near-identical code are where the
fingerprints err (Burnout 3's GetSurfaceLevel2 was placed as GetVolumeLevel2): the map lists ratio and second best.

Burnout 3 (D3D8LTCG 1.0.5849 QFE 1): 216 functions placed, 83 called from outside the section: 60 public bound by
the library's convention, 5 by argument maps, 11 internals, 5 left to the title's own code (PixelJar's, EndPush).

## The guest calls

`wl_d3d8_guest_call(fn, gen)` reads the arguments by the version's convention (g_esp, g_ecx, g_edx), calls the
native function, returns in g_eax and pops what the version pops. Resources live in guest memory in the
Xbox's layout (Common, Data, Lock, Format, Size), allocated as the XDK does (headers from a pool, texels from
contiguous memory). Before each draw, clear and present the deferred render states and the texture-stage
states are brought in from the title's own arrays (it writes them inline), changed ones only. A bound
function without a native one is logged once ("d3d8: <name> not replaced") and returns 0, popping
correctly. The push-buffer API (BeginPush, RunPushBuffer, ...) is logged and not drawn, but for BeginPush/EndPush's
inline arrays: EndPush reads back the methods the title wrote at the push scratch since
BeginPush, and a SET_BEGIN_END pair around INLINE_ARRAY words (Midnight Club 3's menus and text) is drawn as the
XDK's DrawVerticesUP: the vertices in the vertex format in use (`wl_d3d8_vertex_stride`: the declaration's or the
FVF's stream 0), gathered at the scratch's start. Any other method in a push is logged once and dropped. Off switch:
`d3d8pushold` (`WL_XB_D3D8PUSHOLD=1`): every push dropped, as before.

RunPushBuffer reads the push buffer's methods (its Data, Size - 4 bytes: the last word is the
XDK's room for the jump back) as the device's draws with the device's state as it is: a SET_BEGIN_END pair around
ARRAY_ELEMENT16/32 indices (XGraphics' XGCompileDrawIndexedVertices, which Ninja Gaiden Black draws its models with)
is one indexed draw, from the buffer itself when the indices are one ARRAY_ELEMENT16 packet, else gathered
(`wl_d3d8_draw_index_list`); DRAW_ARRAYS runs are DrawVertices, INLINE_ARRAY words DrawVerticesUP (as EndPush's, at
the scratch's second half); a jump within the buffer is followed. A D3DFixup's records ({Size, Offset, bytes} up to a
Size of 0xFFFFFFFF, from its Data + Run) are copied into the buffer first, as 5849's FixupPushBuffer. Other methods
(the states a recorded buffer sets) are logged once and dropped. Off switch: `d3d8pbold` (`WL_XB_D3D8PBOLD=1`):
RunPushBuffer ignored, as before.

An LTCG title inlines D3D's small setters into its own code: SetTransform copies the matrix into
the device structure (5849: +0xC60, 64 bytes a transform) and SetMaterial and SetBackMaterial the D3DMATERIAL8 (+0xF00,
+0xF44). Before a draw the glue takes those that differ from what it last read or wrote there (`guest_ltcg.c`), and a
transform or material it sets bound is written there too. Off switches: `d3d8ltcgsyncold` (the transforms, with the
arrays' whole compare) and `d3d8ltcgmatold` (the materials).

State blocks (`guest/guest_sb.c`) are kept as the XDK's d3d8.lib keeps them: BeginStateBlock clears
`D3D__StateBlockDirty` (found by the matcher: `wl_d3d8_state_block_dirty_va` in the title's `d3d8_bind.c`), the flags a title's inline Set*
wrappers set when it was built with `D3DCOMPILE_BEGINSTATEBLOCK`; EndStateBlock keeps the flagged entries' values
(textures, shaders, indices, streams, vertex shader constants, render and texture-stage states, transforms, viewport,
materials; not the pixel shader constants, logged), CaptureStateBlock takes them again, ApplyStateBlock sets them in
the array's order, a block holding a reference to its resources. CreateStateBlock keeps every entry. Switch
`d3d8sbold` (`WL_XB_D3D8SBOLD=1`): not replaced, as before. The lights are kept beside the array's entries: CreateStateBlock
keeps all eight, a recorded block those whose D3DLIGHT8 or LightEnable changed between Begin and End, and Apply sets
them last (`wl_d3d8_get_light`); a block's pixel shader is the program SetPixelShaderProgram set, if that
set it last (`wl_d3g_ps_program_va`). Switch `d3d8sblightsold` (`WL_XB_D3D8SBLIGHTSOLD=1`): no light kept and a
program kept as the handle 0, as before.

What a call costs (`tests/guest/bench_d3d8_glue`, instructions under qemu on ppc-be): everything a call looks up
is made once at enable. A table of the functions (`s_disp`: the native function, convention, pop, whether it
needs the device or leaves immediate mode's pending draws pending) takes the call straight to its native
function, and the slow cases (a function the title's own code runs, one with no native function, one before the
device is made) go to `call_slow`. The stack's arguments are translated once per call (`g_d3g.argv`, the host
address of the first word after the return address, two words short for a fastcall whose first two are in ecx
and edx: `wl_d3g_arg(i)` is `argv[i]` byte swapped, one `lwbrx`). The version's state numbers map to the
replacement's names by two small tables (`rs_of`, `tss_of`), SetRenderState_Simple's methods by a 256-slot hash,
and a state set to the value the shadow and the array already hold returns before the device is called (not
where two numbers of the version share a name). Before a draw the arrays are compared with their shadows over
the words below the complex states, which have functions of their own (render states 0 .. `rs_deferred_max`,
each stage's first `tss_deferred_max`, widened to whole fours), four words a turn, and only a four that differs is looked through (the switch `d3d8syncold`, `WL_XB_D3D8SYNCOLD=1`:
every word, as before). A call made while no other runs (busy 0: not from a callback, not while another thread
waits in one) goes by a lean path that neither keeps nor puts back the previous call's `argv` and `cur_conv`
(nothing is running to read them); a call inside one takes the full path, which does (switch `d3d8glue2old`,
`WL_XB_D3D8GLUE2OLD=1`: every call by the full path, as before). Pixel shader definitions, vertex shader constants and the like are read as one range of
guest memory (`wl_d3g_rd_words`, `wl_d3g_rd_floats`).

Nine state calls in ten set the value the device holds already (Halo: 21 to 33 a draw). The lean path hands a
state function's call (Simple, by number, a complex state's own, SetTextureStageState by number) to its quick
test by a tail call (the bridge has no frame): the arguments read where the version's convention puts them, the
value found in the shadow and the array as the function would (Simple's method by a direct map of the version's
methods; not where two numbers share a name); then eax is 0 and esp popped, nothing else written, else the call
runs as before. And where the version's inlines call a function for every state they set (the table has
SetRenderState_Deferred and SetTextureState_Deferred or SetTextureStageState: 3223 .. 3911), a word of the arrays
the sync finds changed is one the title wrote itself; once 600 presents went by with none (Halo wrote none in
a30, d20, c40: ~1 million draws each), the arrays are compared before clears and presents only, and a word found
there is logged and brings the compare before every draw back for good. Bench (ppc-be): an unchanged
SetRenderState_Simple 152 -> 94 instructions, SetTextureState_Deferred 165 -> 109, a draw's sync 1165 -> ~18.
Switch `d3d8glue3old` (`WL_XB_D3D8GLUE3OLD=1`): every state call run and the arrays compared before every draw.

Each function's way through the bridge (its quick test, its lean run, or its lean run after the flush) is made once,
when the table is made and again when the device is (none before: the bridge does not ask for the device), and the
bridge branches to it after three tests, the flags no longer tested at every call (glue4: ppc-be, every call 8
instructions fewer, an unchanged SetRenderState_Simple 94 -> 86). GX's setters behind the raster states compare
their value with the shadow's in place (`wl/platform/gx_shadow.h` `wl_gx_shadow_differs`: no call, the setter's
length unrolled; ~10 a draw, a state bench's draw 15744 -> 15060 instructions), and the vertex caches compare two
keys of one hash in place (`vbcache.c`). Switch `d3d8glue4old` (`WL_XB_D3D8GLUE4OLD=1`): the flags tested, the
setters' compares a call, the keys by memcmp, as before; the same calls and the same words to GX either way.

The title's vertical-blank and swap callbacks run at each of the runtime's vertical blanks (its service hook,
at DISPATCH_LEVEL, owed while the thread's IRQL is raised), on the stack the runtime's interrupt work runs on
(`wl_xb_service_work_esp`): the hook comes at a safe point that may be inside a translated function whose esp
is still a local of the generated code, so the stack below the thread's g_esp is live. Run there, the callbacks
overwrote it (Halo with d3d8 crashed in a10 in its USB done-queue walk, sub_001D5886, and in its render code,
sub_00080360); off switch `d3d8vblankold` (`WL_XB_D3D8VBLANKOLD=1`): on the interrupted stack, as before.

## The device

Drawn: depth, blending, the logic ops, alpha test, culling, colour mask, z-bias, table and vertex fog;
clears, presents; FVF and declarations with every `D3DVSDT` type; all ten primitive types (line loops,
polygons and quad strips converted); indexed with a base vertex, the UP forms, immediate mode; fixed-function
transforms on GX's transform unit; vertex programs (`device/program.c`) run by the code the title compiled ahead
of time where it has the program (the generated `wl_xb_title_vsh_natives`, found by the program's words' hashes as
the translation path finds them), else interpreted (`vsh.h`), for the outputs the draw reads alone, the colours and
fog no streamed input reaches made once a draw; a program whose clip-space position is affine in v0 (a world's or a
rigid model's) has GX's transform unit make it from v0 through the matrix its probes give (the program run for the
basis vectors while it and the constants its position reads are the same; the standard screen-space conversion of
c[-38] and c[-37] folded in, the depth a + b / w, the stencil's depth layer in the projection), as xbox/gpu's
translation does; a skinned program's (a node's rows by an index register, times a weight: Halo's characters and
weapons) by GX's matrix palette, the draw's vertices grouped by the values of the registers its position reads
besides v0, a position matrix made from probes for each and the distinct ones (at most ten) loaded as GX_PNMTX0..9,
each vertex sent with its matrix's index (GX_VA_PNMTXIDX; a shadow's orthographic draws too; off switch `d3d8skinold`,
`WL_XB_D3D8SKINOLD=1`: the position the processor's, as before); a draw of more matrices than ten sent in pieces in its
order, each the primitives that follow one another while their matrices number ten at most, its matrices loaded and its
vertices' index words written before it is sent (a strip's piece begun at an odd triangle led by its first vertex
twice), and the palette's sphere maps finished by GX from the processor's direction as other draws' are (a vertex's
matrix index chooses its position and normal matrices, not a coordinate's, whose generator reads the normal as sent:
the RVL SDK's GXSetVtxDesc and GXSetCurrentMtx pages, the GC Graphics Programmer's Guide 5) (off switch
`d3d8skintexold`, `WL_XB_D3D8SKINTEXOLD=1`: such draws and those sphere maps the processor's, as before). The sphere
map's direction (Halo's R = 2 (N.E) N - E of the skinned normal and the eye's vector) is not a matrix of a vertex's
inputs, so a texture matrix a node (GX_VA_TEXnMTXIDX) cannot make it;
pre-transformed vertices and the other programs on the processor, drawn in perspective
when their depth fits a + b/w, their texture coordinates projected (s / q, t / q) in the pixel shader's PROJECT2D
and PROJECT3D stages (off switch for the programs' way: `d3d8vshold`, `WL_XB_D3D8VSHOLD=1`: interpreted, every
output, the position the processor's, whose near-plane clamp drew a10's airlock floor dark and d40's a brown slab); a
program's GX vertices made as GX's words straight from its outputs in one pass, the texture coordinates it makes
affinely from one input register of one or two components made by GX's texgen from that register (sent once for all
the stages it makes; the matrix from four probe vertices), and its sphere maps (a cube map's direction, a bumped
reflection's R) finished by GX from the direction of unit length the processor sends (off switch: `d3d8vsh2old`,
`WL_XB_D3D8VSH2OLD=1`: every coordinate the processor's through its vertices, as before); a bumped reflection's N (its normalization colour) and R (its sphere map's direction) made in one pass a vertex by reciprocal roots, no division, the processor's sphere-map coordinates the same way, the colours' words by paired singles on the Wii, and a coordinate affine in v0 by GX's texgen from the position as sent (off switch `d3d8vsh3old`, `WL_XB_D3D8VSH3OLD=1`: two passes, roots and divisions, as before); a draw nothing of whose
vertices the processor makes (its position GX's transform unit's, its colours and fog the same at every vertex, its
coordinates GX's texgen's from registers) read by GX from the vertex buffer converted once into GX's arrays and kept
(`device/vbcache.c`: made at its second draw unchanged, given up when the write watch or a Lock sees its bytes stored
to, the least recently drawn given up past a budget: the runtime's vertex arena, which xbox/gpu's model does not draw
from with the replacement on), only its 16-bit indices sent (off switch:
`d3d8vbcacheold`, `WL_XB_D3D8VBCACHEOLD=1`; the budget `d3d8vbcachekb`, `WL_XB_D3D8VBCACHEKB=N`); the fixed-function texture stages and pixel shaders (`psh.h`) as
TEV, given to `psh.h` as xbox/gpu's translation path gives them: signed sums made unsigned first
(`psh_bias.h`), a bumped reflection's dependent lookups (texture modes 01 11 0B 0C or 01 11 11 0C, Halo's
environment specular) made per vertex at the flat normal (stage 3's cube map at the eye's reflection, stage 2's
normalization cube map in colour 1); textures of every format `xbox_tex.h` converts (swizzled, linear, DXT, P8 with palettes,
every mip level), cached by header and checked at every draw that uses them, one whose bytes changed made again
into new memory (Halo's font cache writes a string's new glyphs between two strings of a frame: "Re ei e" for
"Reveille" when only a frame's first use was checked). The check is the runtime's write watch where the guest is
paged (the Wii, the host with a frame limit: `WlD3d8Memory.watch`/`written`, which `guest/` gives by the VA's
physical address), so bytes not stored to are never read again (Halo's a10: 86 textures, 7.9 MB hashed a frame
before, about 2700 looks of the watch now); without a watch (the host without a frame limit, or
`WL_XB_D3D8NOWATCH=1`) a hash of their bytes at the first use in each frame, and at every draw for 120 frames once
they were found changed (an emulator that knows a texture by its address kept Halo's font cache's old
glyphs); a copy made again is never put at an address one of its copies had in the last 96 frames: Dolphin's
texture cache knows a texture by its address and a hash of 128 eight-byte words of it, so the copies taking turns at
two addresses showed the copy of two glyphs before wherever the glyphs written since missed the sampled words ("Re ei
e" for "Reveille", ten of a10's thirty copies never shown); off switch `d3d8sameaddr` (`WL_XB_D3D8SAMEADDR=1`);
render targets drawn in the EFB and copied out, and the back buffer's own memory, sampled while a target
is drawn (Halo's wake-up and screen blurs: `wl_d3d8_set_back_buffer`), read as the picture drawn so far, the copy
GX parked for the target. What is not drawn as asked is logged once and counted (`wl_d3d8_stats`).

A draw's TEV program (`device/combine.c`) is made from its state alone: the pixel shader's words (or the
fixed-function stages' operations and arguments up to the first disabled), the kinds of the textures the read stages
hold (there, alpha or colour alone, a DXT3/5 alpha map, a cube map), the vertex's fog and its colour, the texture
factor and the specular sum. So the device keeps 512 programs by that state (64 sets of 8, the least recently used
replaced, about 390 KB) with what making one did besides (the textures bound, the unsupported counted, the draw
counts), and a draw of the same state finds its program instead of translating the shader again; a draw that set no
state to another value since the last (`WlD3d8Device.state_gen`) takes the last's without a look. A state not kept
takes its pixel shader from `xbox/gpu/psh_cache.h` by its structure, its constants patched (about 570 KB, made at the
first). The program goes to GX as the changes from the one GX holds (`WL_TEV_APPLY_CHANGES`). Counted in
`WlD3d8DrawStats.state_*` and logged every 300 frames. Halo's levels (a10, b30, c10, d40 from their checkpoints, host):
96% of the draws found their program (51% the last draw's), and of the 4% made, one in nine translated. A draw's
state on ppc-be (`bench_d3d8_state`, four Halo-like materials in turn): 43,800 instructions before, about 19,500 now.
Off switch: `d3d8stateold` in the title folder (`WL_XB_D3D8STATEOLD=1` on the host): each program made at its draw
and sent whole, as before.
A pixel shader whose translation folds its constants (more of them than GX's four konst colours: each the nearest konst
channel, a choice that turns on the value) is not patched for other constants: each set of them is translated, and a
program that has no exact way is tried every way first (Halo's fading model shader, its fade in c0's alpha: 216 tries,
a new value at most frames of a10's fight, the 16-20% of the console's samples under `d3d8_combine`). The device asks
`psh_cache.h` to translate such a set the way its structure's translation took, alone (`wl_xbox_psh_cache_set_fold_way`:
the first set of each structure and one in 256 after translated every way and compared, a structure that differs then
translated every way). The ways tried are counted (`WlD3d8DrawStats.state_ps_tries`, logged every 300 frames): a10's
fight from its checkpoint (host, deterministic, 2,700 frames) 138,161 before, 19,061 now; `bench_d3d8_state ... fold`
(a five-combiner shader of ten constants, one of them animated) 161,800 instructions a draw before, 26,900 now. Off
switch: `d3d8state2old` (`WL_XB_D3D8STATE2OLD=1`): every way, as before.

A kept program's draw sends GX nothing it holds already (`combine2`): a texture's bind
(`texture.c d3d8_texture_bind`) is skipped when the GX map holds the same object bound with the same sampler states
since the device's last bind of that map (`wl_gx_shadow_map_generation` unchanged: no forget, no
`wl_gx_direct_begin`, no other bind of the map), and the kept program's apply when it is the one the device last
applied and nothing has applied or forgotten the TEV since (`wl_tev_shadow_generation`; a texture that moved map is
followed by `wl_tev_maps_follow` at the primitive). Only the states a program is made from (the pixel shader's words,
TEXTUREFACTOR, FOGCOLOR, SPECULARENABLE, the stages' operations, arguments and results) move `state_gen`, so a draw
after a blend or sampler change finds the last program without a look. Counted as `binds_held` and `applies_held`.
Off switch: `d3d8combine2old` (`WL_XB_D3D8COMBINE2OLD=1`).

A draw's textures are found without a look through the cache (`psh3`): `texture.c d3d8_texture` keeps two
hints a bucket of keys, the one found last first, and looks through the 256 entries only when neither holds the key
(counted as `tex_scans`); `target.c d3d8_target_texture` reads the targets' addresses side by side and first a bit
mask of them, so an address no target has is turned away at once. The write watch's look at a texture in the window
is one call into the runtime (`wl_xb_window_written`). A generic pixel shader's audit (`psh_cache.h`) is translated the
way its structure's translation took, one try where every way made ten to two hundred. Off switch: `d3d8psh3old`
(`WL_XB_D3D8PSH3OLD=1`).

A draw's textures are looked up for the stages its program reads alone (`combine3`): a pixel shader's
stages with a texture mode, the fixed function's up to its first disabled (`combine.c state_read`, the last draw's while
no state the program is made from moved). Halo leaves textures bound on stages its draws do not read (a30: 1.67M of
3.30M bound stages), each looked up, its write watch asked and its stamps set at every draw; such a texture is now made
when a draw first reads it. A pixel shader psh.h cannot make looks the other stages up before the texture stages'
program, as before. The state's key is made in one pass (the same hash), a bind's memo turns another texture away at
its image word, each stage's sampler is kept with the states and texture shape it was made from, and GX's maps are
looked through by their image word first (`gx_shadow.h wl_gx_shadow_maps_search_old`). The programs kept (about 390
KB) and the pixel shaders' translations (about 570 KB) are made with the device, not at a level's first draws out of
the heap's large holes (memheap's census). `bench_d3d8_state` (ppc-be): 16,430 -> 15,570 instructions a draw, `run`
4: 12,980 -> 12,510. The same programs, binds and pictures. Off switch: `d3d8combine3old` (`WL_XB_D3D8COMBINE3OLD=1`).

A vertex buffer's conversions are kept across draws (`device/fetchcache.c`): 99% of the elements a play of
the menu, a10's fight and d40 fetched for the processor were of an unchanged buffer drawn before (a character's, an
object's: drawn every frame, and several times a frame, with new constants). The conversions that cost (a
NORMPACKED3's, a normalized short's, a byte's or a D3DCOLOR's components) are kept as the floats they make, only the
components the type gives, made from the fetch at the draw's second sight unchanged and copied into the input
registers at the next draws (pairs of floats as one 8-byte move); the floats are converted from the buffer as before.
An entry is kept by the draw's vertex count and each kept element's first vertex, stride and type, and given up when
the write watch or a Lock (`wl_d3d8_invalidate`) sees its bytes stored to, as `vbcache.c`'s; its memory a block of the
heap (512 KB by default, had at the first entry made), the least recently drawn given up for room but never one this
frame or the one before drew. The inputs are the fetch's to the bit. Off switch: `d3d8fetchcacheold`
(`WL_XB_D3D8FETCHCACHEOLD=1`); the budget `d3d8fetchcachekb` (`WL_XB_D3D8FETCHCACHEKB=N`).

`SelectVertexShader(NULL, Address)` keeps the declaration the shader before had, with the program loaded at Address
(`ffpath`; XDK 3911: "If the newly selected vertex shader program uses the same input data stream format
as the previously selected vertex shader program, Handle can be passed as NULL"). Halo's shader setter passes NULL
for an object's later passes; they had been drawn with no shader and no declaration, every vertex the current values
(nothing drawn, and in c40 and d20 13-18% of the frame spent making them on the fixed function's path). Each pair of
a kept declaration and a program is logged once as it is made. Off switch: `d3d8ffold` (`WL_XB_D3D8FFOLD=1`).

Two texture headers of the same bytes, format, size and palette share one GX copy (`texmem`): a lookup
that finds neither the header's own entry nor its hints takes another header's valid copy of the same texture and
keys it to itself (`WlD3d8DrawStats.textures_shared`, logged with the textures every 300 frames). Halo's d40 draws
a 640 x 480 A8R8G8B8 picture through two headers in turn, a frame each; with a copy each and the arena's free memory
in pieces, each frame made its header's 1.2 MB copy again and gave the other's back for it, and textures with it
(a deterministic d40 run of `d3prof_d40.txt`: 2322 textures made and 2066 given back in 1800 frames; shared: 286
and 7). The copy is the one a header of its own would have made, checked for changed bytes as before. Off switch:
`d3d8texmemold` (`WL_XB_D3D8TEXMEMOLD=1`).
A program draw from the vertex buffer's arrays (`vbcache.c`) may also be one whose colour 0 GX's lighting makes
(skinlight's shape: the normal register then in the arrays, colour 0's alpha each vertex's word in them where an input
gives it) and whose other coordinates and colours no constant register reaches (`approxenv`: the shape's
`static_t`/`static_c`, from `wl_xbox_vsh_analyze_constants`): those are made once, when the arrays are, by running the
program over the vertices (`program.c` `d3d8_program_derive`), a cube map's direction as its sphere map's (s, t) by
the processor (where the way before sent the direction for GX's sphere map: within a rounding). Halo's 10c30c53 (the
level's bumped walls: a tangent-space light direction for a normalization cube map, `T3`) is such a program: in c40
and d20 its draws (17-20% of the program work) need nothing per vertex. Its arrays take 52 bytes a vertex, so c40's
frame wants about 1.15 MB of arrays where the default budget holds 1 MB (`d3d8vbcachekb`, the runtime's `vcache`). A
normal not of unit length keeps a buffer out (`env_refused`). Off switch: `d3d8approxenvold`
(`WL_XB_D3D8APPROXENVOLD=1`).
A skinned draw whose colour 0 GX lights (`approxskin`, an approximation on purpose) has GX make its colour 1
and its cube map's reflection coordinate too where the program's are the eye's highlight, (unit(eye - P) . N) k + a,
and the eye's reflection about N (`device/program_light.c` finds both by a walk back from the outputs): colour 1 by
GX's channel 1 lit along the eye's direction from the middle of the draw's nodes and five of its vertices (a draw whose
parts the eye sees more than about 25 degrees apart, as the first-person weapon, stays the processor's), the coordinate by GX's texgen from the normal as sent through a
texture matrix for each palette matrix (each vertex's second index byte, `gx_direct.h` `texcoords_normal_sphere`): the
sphere map's (s, t) of the half vector of the reflection and z, approximated linearly from each node's eye direction
(exact where the normal faces the eye and wherever the eye looks down z). Such a draw runs nothing of its program at
each vertex. Off switch: `d3d8approxskinold` (`WL_XB_D3D8APPROXSKINOLD=1`).
A program keyed by one streamed register (`particles`, `device/keyed.c`: a billboard's, as Halo's detail
objects' and particles' bd61d04d, 21-28% of a30's program work: its corner, frame and type a SHORT1 read by a0 from
tables of constants, its place and colour otherwise affine, a cell's origin and ground plane the registers no stream
gives) is not run at each vertex: a walk of the program finds the register for whose every value each output (the
clip-space position as captured, the colours, the fog, the coordinates) is an affine function of the other streamed
components, and whether the key reaches an output's coefficients. A draw's distinct keys (128 at most, and probes
fewer than half its vertices) are probed (each key's base, its own coefficients where the key reaches them, the
draw's others once), and each vertex's outputs are its key's base plus a few products; GX's transform unit takes the
position from the clip-space x, y and w (its depth alpha w + beta checked at every probe, the screen-space conversion
the standard one). Within a rounding of the program's; a draw that crosses the eye's plane is now clipped by GX where
the processor's draw, finding no perspective, drew it flat and dropped what lay behind the eye. Off switch:
`d3d8particlesold` (`WL_XB_D3D8PARTICLESOLD=1`).

The eye's reflection about a normal (`spheremap`, an approximation on purpose): a bumped reflection's stage
3 (Halo's environment specular, texture modes 01 11 0B 0C, its tangent frame's normal a streamed register: checked by
probes when the program is compiled) or a coordinate the program makes as c.w (E . N) N - E, E = c - v0 (checked by
probes at the draw's constants), drawn from the vertex buffer's arrays, is made by GX's texgen from the normal in the
arrays through the camera's frame (`gx_direct.h` `wl_gx_direct_sphere_frame`) into the cube map's sphere map made again
in that frame (`device/texture_cube.c`: 64 texels a side from the cube's sphere map, six maps at most, remade when the
camera has turned more than 4 degrees, two a frame at most, two pictures a map so that GX never reads one being written). The eye's
direction is taken as the camera's (the infinite viewer's): across the view it is off by up to half the field of view,
and a flat wall reads one texel of the map. A bumped reflection's colour 1 (N's colour) is made once into the arrays,
whose room such a draw's arrays take as the arrays without words made from the vertices do (`device/vbcache.c`: they
spare the processor the most a vertex).
Nothing of such a vertex is the processor's. Off switch: `d3d8spheremapold` (`WL_XB_D3D8SPHEREMAPOLD=1`).

A point light's draw from the arrays too (`sphere2`): Halo's 6c936ba4 (d20's walls lit by point lights,
about half of d20's vertices the processor ran) makes T1 the light's vector c - v0 turned into a gel's cube map, T2 that
vector scaled into an attenuation volume and T3 the vector in the vertex's tangent frame for a normalization cube map:
no reflection, and nothing GX's texgen can make (two normalizations for a sphere map's (s, t), the frame a vertex's
own), but every coordinate the vertex's and the light's constants alone. Such coordinates (the shape's `const_t`: a
streamed register's and constants' by direct reads) are made once into the arrays as approxenv's are, for the
constants they read: the entry is kept by a 64-bit hash of those rows (`D3d8Derived.ckey`), so each light's passes
over a buffer are entries of their own, and a key is asked for only from the frame after it was first seen (a light
whose constants move at every frame makes no arrays). A volume's slice (the draw's mean r) is summed from v0's array
through r's affine form (`d3d8_program_cached_volume`). The sphere maps' (s, t) are the processor's (within a rounding
of GX's from the direction; Halo's frames the same to the bit with spheremap off). In fps_d20 (deterministic, the Wii's
memory) the processor runs 23.1M vertices of a program instead of 38.3M; 90k draws (18.5M vertices) come from the arrays
(their arrays take the lent piece: 1.39 MB of arrays instead of 0.97).
Census line `sphere2`. Off switch: `d3d8sphere2old` (`WL_XB_D3D8SPHERE2OLD=1`; off too without the title's
approximations).

A skinned draw of more keys than the matrix palette's table (`skinkeys`): Halo weights each vertex between
two nodes by its own weight (cfc6f3a4: M = x N(a) + (1 - x) N(b)), so a limb's keys are its weights (a30: ~190 keys over
~4 node pairs a draw, 29M vertices of 51M skinned ones left to the processor). A walk of the program splits the key
words into those a0 is made from (the nodes' indices) and the weights; each node pair's rows are probed at the weights 0
and at each weight 1, the draw's vertex of the most fractional weight probed too and checked against the blend (the
position affine in the weights; the depth a perspective's, or one w for an orthographic shadow's); the processor then
makes each vertex's position in pixels (and a lit draw's normal) from its pair's rows and its weights, about 40
operations a vertex, GX's palette one matrix, the identity (`device/program.c` `skin_blend_plan`). Within a rounding
of the program's. Where approxskin left colour 1 or the reflection to the processor (the eye too near: the
first-person weapon; a colour; a split draw's reflection), the processor makes them from each vertex's world position
and normal as the program's shape has them, the program not run (`device/program_light.c` `d3d8_skin_eval`: within a
rounding). A palette normal matrix (or a blended normal) of nodes far apart, shorter than 1 by up to 0.4 in its square,
is lit by GX all the same (an approximation on purpose: GX makes the normal of unit length, a joint's diffuse terms
up to that much brighter than the program's). Every skinned draw is counted by where its vertices' work went (the
census line `skinkeys`: GX whole, or the program run and why). Off switch: `d3d8skinkeysold`
(`WL_XB_D3D8SKINKEYSOLD=1`): such draws the processor's, exactly, as before.

Skinned draws' remaining shapes (skinrest): a colour 0 of point lights (Halo's 9d2757d2 and 8f831b43:
c[color] max(1 - k d^2, 0) clamp(n . unit(L), 0, 1), a cone's constant factor, beside lights at infinity) is lit by
GX's point lights (`device/program_light.c` `point_term`, `eye_plan`): GX lights a point light from the position its
position matrix makes, which the palette puts in pixels, so such a draw is drawn in GX's eye space, the world rotated
and scaled (the clip rows x, y, w with the screen's conversion M = K R by RQ; the palette's matrices times K^-1, the
projection times K, the normal matrices and the lights' directions times R). GX's distance attenuation is
1 / (k0 + k1 d + k2 d^2), not Halo's: the nearest over u = d sqrt(k) is taken (k0 1.206, k1 -3.147 sqrt(k), k2 7.787 k;
0.83 at the light, 0.17 where Halo's ends: within 0.17 of the light's colour, an approximation on purpose). A light
of colour 0 adds nothing and is left out (exact: most of Halo's draws). Colour 0's alpha that is no move but a function
of the world position (8f831b43's fade by two planes) is made by the processor from each vertex's world position by
the instructions it is made by alone (`alpha_slice`). A skinned draw whose keys' depth fails the rows' check
(z = alpha w + beta within 1e-5 of each key's terms: c40's camera is off by 2e-5 in a key of its translation alone)
takes the camera's constants' (as a rigid draw's probes do, `depth_from_constants` in `device/program.c`). Census line
`skinrest`. Off switch: `d3d8skinrestold` (`WL_XB_D3D8SKINRESTOLD=1`): such draws the processor's, exactly, as before.

**litplan**: a blended draw's per-vertex passes made fewer, each of the same numbers in the same order. A
blend of one weight (Halo's) makes each vertex's lit normal with its input's unit check in one pass
(`blend_normals_one` in `device/program_light.c`), and its index word, position, normal and colour 0's word in
another (`blend_words_one` in `device/program.c`), the loop of the other words not run where it has nothing to make.
skinrest's alpha of the world position (`alpha_slice`) is compiled for the draw into the operations it needs, a
component at a time, and run an operation at a time over 32 vertices (`slice_compile`, `slice_columns`,
`slice_chunk`): its interpreter cost more than the program's colour 0 run natively that skinrest saved. Nothing is
kept from one draw to the next (Halo's blended draws never repeat a program and its constants). Census line
`litplan`. Off switch: `d3d8litplanold` (`WL_XB_D3D8LITPLANOLD=1`): the passes and the interpreter as before; GX is
sent the same either way.

**drawoh2**: a draw's per-index and per-vertex overhead cut, the same words to GX. The words go to the FIFO
by reference (`wl_gx_direct_vertices_refs`: GX's writer reads vertex v's words at its reference, where `emit_refs`
wrote a chunk's addresses first and the writer read them back), and 16-bit indices are made relative to their
smallest only where the vertices' numbers are needed (`prims_relative`: the processor's primitives, the structures'
path, a skinned draw's pieces); a draw sent by reference takes the smallest as the references' base. A program's
words (`words_columns` in `device/program.c`) are made a column at a time with the draw's choices made once (the
position's kind, colour 0's and colour 1's), where the loop chose at each vertex and read the draw's numbers again
after each word it stored; the lit normal and colour 0's alpha likewise. GX's sphere-map directions are made two
vertices at a time (`sphere_direction_two`: the same operations side by side, one root's steps filling the other's
waits), and `d3d8_skin_eval`'s rows of a vertex are its key's own or summed as they are read (no copy a vertex).
Off switch: `d3d8drawoh2old` (`WL_XB_D3D8DRAWOH2OLD=1`): as before.
**vbmem**: the vertex caches' room and eviction. Halo's d20 and c40 draw more arrays a frame than the 1 MB
vertex arena holds (`vbcache.c`: d20 ~1.9 MB with approxenv's and spheremap's words, c40 ~1.5 MB), and d20 more
buffers than the kept inputs had entries (`fetchcache.c`: 256, each given up for the next: 80% of its asks were
first sights). Neither MEM1 (the vertex arena, the page table, the guest's tables, 6 MB of guest frames) nor the heap
(on the console its least free a few hundred KB over its 1 MB floor) has room to spare; the textures' arena (17 MB in
MEM2) does where a level leaves it: its most used d20 12.1 MB, c40 12.8, d40 11.2, a30 14.5, c10 14.6, a10 15.5
(full: textures given back). So each cache is lent one piece of 1 MB of it (`D3D8_VBC_LEND_KB`, `D3D8_FC_LEND_KB`,
`d3d8_internal.h`) at a frame short of room, once no new texture was made for 300 frames (a level's textures still
coming in would be given room below the piece, its scratch above them) and the arena's largest free piece holds it
and 1 MB more; `memory.c` gives the pieces back before any texture (`d3d8_lent_back`: the arrays' retired until GX is
past their last frame, the inputs' at once), and a piece given back is not taken again for 600 frames (doubled at each,
to 19200). The least recently drawn is each cache's lists' last (every live entry, and those with arrays or floats, the
most recently drawn first), not a scan of every entry at each ask that found no room (1.5% of a d20 frame on the
console); an array of a kind that found no room with nothing to give up is not looked for again that frame; and a
buffer first seen while every entry was looked at this frame or the one before is drawn as before rather than given
another's entry (the kept inputs' entries 512 now). The arrays and inputs are the fetch's to the bit either way.
Census line `vbmem` (the arena's use, each cache's KB, lends, give backs, skips, buffers with no entry). Off switch:
`d3d8vbmemold` (`WL_XB_D3D8VBMEMOLD=1`): the budgets alone, the scans and the entries given up, as before.

**rigidskin**: skinned joints snapped to one node, an approximation judged acceptable on the console.
Halo's limbs weigh each vertex between two nodes by its own weight (`M = v6.x N(a) + (1 - v6.x) N(b)`), which made a
draw's keys its weights: more than the palette's table, so skinkeys' processor blended each vertex's position and normal
from its node pair's rows (`skin_blend_plan`, `blend_words_one`, `blend_normals_one`: about a tenth of a30's frame on the
console). `program.c` `rigid_snap` now makes each vertex's weights (blend_shape's weight words) those of the node it
weighs most, before anything of the draw is planned or run: the keys are then a node pair and its node, `skin_plan`'s
matrix palette takes the whole draw (GX's position matrix a vertex, its normal through that node's normal matrix,
`normal_matrices`), and every other output is the program's of the same inputs. The processor's small and immediate
draws are made so too, so a model's draws meet at the same joints. A draw with a weight out of [0, 1], or weights
summing above 1 (by more than 1/1024), is left exact. Joints show creases (elbows, knees, shoulders), judged on the
console. Census line `rigidskin` (draws made rigid, their vertices, those between nodes, draws left exact). Off switch:
`d3d8rigidskinold` (`WL_XB_D3D8RIGIDSKINOLD=1`): each vertex blended by its weights, as before.

**skinarrays**: skinned buffers drawn from arrays. After rigidskin a skinned draw is GX's whole (its
positions on the matrix palette, colour 0 by GX's lighting, reflections by its texgen), but the processor still fetched
every vertex and wrote its words into the FIFO. `vbcache.c` now keeps a skinned buffer drawn before as GX's arrays: the
words its vertex's inputs alone make (`words_from_outputs` gives each word its kind: a register's component as fetched,
a lit alpha of an input, the same at every vertex, or made at each vertex), each vertex's key (its palette slot) and its
matrix bytes, and the vertices the draw's plan reads (vertex 0, each key's first, approxskin's samples: its
stand-ins). A later draw of the same vertices fetches its stand-ins alone and is planned and made as a draw of them
(`dev->ska`: its own count for the minimums, approxskin's samples among them), which sets GX's matrices, lighting and
texgen as the whole draw would; when its words' kinds are the arrays' and the stand-ins' kept words the arrays' rows,
GX reads the kept words at each vertex's index and the processor sends that index, the vertex's matrix byte (two with
approxskin's texture matrix: made again from the keys when their index words move) and the words the same at every
vertex (`wl_gx_direct_vertices_matrix_index`: a matrix_index layout with indexed attributes, GX_VA_PNMTXIDX being
direct-only). A draw split into pieces, blended, or with a word made at each vertex is drawn as before; its buffer is
left alone for a while after four such draws in a row, except where the words were approxskin's sphere directions
(its reflection left to the processor near the eye): a later draw of the same vertices further off makes the arrays. In
Halo's a30/c40/a10/d40 its main character program cfc6f3a4 draws 51-92% of its vertices from the arrays; the rest are
near the eye (the first-person arms), find no room, or (the other skinned programs) make colours from the node
constants (read by a0), which change every frame. The arrays are
the rigid draws' (their watch, budget and lent memory). Census line `skinarrays`. Off switch: `d3d8skinarraysold`
(`WL_XB_D3D8SKINARRAYSOLD=1`): every skinned vertex fetched, made and sent, as before.

The fetch with less work (`device/vertex.c`, `device/fetchcache.c`): every D3DVSDT type has a conversion
loop of its own (PBYTE3 and SHORT1, a30's grass, went through `element_fast`'s switch at each vertex: 134 instructions
a vertex on ppc-be, now ~50); a kept draw is found from its declaration's plan (the kept elements and their streams,
made again only when the declaration's elements or the registers read change), its key's elements alone hashed and
compared, the bucket by the mixed hash's high bits (FNV's low byte, the buckets of before, was the addresses' low byte
alone: a buffer's ranges a stride apart fell in a few buckets), and the elements it copies are not looked at again
(`d3d8_fetch_draw_rest`); the cache and its block are made with the device, not mid-level. The inputs are the same to
the bit. Off switch: `d3d8fetch3old` (`WL_XB_D3D8FETCH3OLD=1`).

The plans are made with less work (planmemo), GX sent the same vertices. A keyed program's draw
(`device/keyed.c`) keeps its probes' inputs across draws while the layout, the block and the registers no stream gives
are the same, writing a key's probes again only where its words changed; its table's columns the same for every key
are found from the probes and written for key 0 alone. The alpha slice (`device/program_light.c`) is compiled once a
program, its constants' rows taken again at each draw, and its world positions on the palette are made a key's rows at
a time. A skinned draw's weights are snapped in its keys' pass (`device/program.c` `skin_keys2`, on the weights' bits).
The work at each vertex that reads the vertices alone (the weights' check, the skinned and keyed draws' keys and
slots, the lit normals' check) gave the same at 95-99% of a30's skinned and keyed draws: it is kept by the draw's source
(the shader's serial, its first vertex from `d3d8_draw`'s hook `d3d8_plan_source`, its count, each stream's bytes of
its vertices under the runtime's write watch, as `fetchcache.c`'s), first only seen, kept at its next unchanged draw
(160 entries, a 64 KB pool from the device's memory), and copied by a later draw of the same unchanged vertices. Without
a watch nothing is kept. Census counters `pm_kept_draws`, `pm_made`, `pm_changed`. Off switch: `d3d8planmemoold`
(`WL_XB_D3D8PLANMEMOOLD=1`): the plans made as before.

**skin3**: wider palettes. A skinned draw's keys (`program.c` `skin_keys`: the words its position reads
besides v0, after rigidskin's snap) were 48 at most; Halo's first-person arms have 78 keys of 36 nodes (a pair of
indices with weight 1 names its first node whatever the second), so that draw, one a frame of 866 vertices at a30
and d20, ran its whole program on the processor (8f831b43, cfc6f3a4: 1-3% of a30's frame). `D3D8_SKIN_KEYS` is now
96 (the keys' hash 256, a plan table's rows 96) and a draw's distinct matrices 64 at most (`D3D8_SKIN_MATRICES`:
the split pieces' bit masks), so it takes GX's matrix palette in pieces of ten (skintex) and the processor makes its
colour 1 and reflection alone (`d3d8_skin_eval_words`). On the Wii those are made two rows at a time by paired
singles (`program_light.c` `eval_rows_paired`): each vertex's world position and normal, the same operations in the
same order, so the same words. Off switch: `d3d8skin3old` (`WL_XB_D3D8SKIN3OLD=1`): 48 keys, the scalar sums, as
before.

**dlist**: draws from the arrays as GX display lists. A draw GX reads from a vertex buffer's arrays
(rigid or skinned, above) still had the processor read its 16-bit indices from the guest and write each vertex's bytes
into the FIFO: an index for each indexed attribute, a skinned vertex's matrix byte(s), the words the same at every
vertex. Those bytes are the same at every draw while the indices, the layout's stores and those words are, so
`device/dlist.c` records them once as a display list and calls it after (`gx_direct.h`'s `wl_gx_direct_list_*`: the
FIFO writer's own loops, `gx_pipe_words.h`, writing into memory in GX's order; the list 32-byte aligned, padded with
GX_NOP and flushed from the data cache, GX.pdf 4.6 p27-31 and Appendix C p167-168; called after the state a primitive
is sent after, libogc's `GX_CallDispList` flushing its own): GX reads the primitives by DMA and the processor writes the
call's nine bytes. An entry is kept by the draw's indices (their address and count, the base vertex, the primitive)
under the write watch and a Lock; a later draw that finds them unchanged takes their range and does not read them
(`draw.c` reads them only where its references are needed after all) and calls its list of the same key (the layout's
shape, the references' base, the words every vertex sends, a skinned draw's matrix bytes' version), recorded at the
first such draw. A store the watch sees in their pages, or a Lock, that leaves their bytes as they were (Halo's world draws: their index buffers' pages are stored into at every frame) keeps the lists: the indices' 64-bit sum is compared with the entry's. Two lists an entry (passes of other layouts or words); their memory a 512 KB region had once at the
first draw that looks, the least recently called lists that GX has finished given up for room (none of this frame's or
the last's). A line loop or quad strip, a draw sent by the processor and the diagnostics that read every primitive's
own bytes (fifoverify, a bisection, the GX ledger, the host's FIFO checker) are sent as before. The host plays a list as
GX reads it (each attribute at its own index, `list_play`). In Halo's fps_a30/a10/d40 fights (deterministic host runs, frames 1500-1800) the lists draw 10.1k/47.5k/15.9k vertices a frame (41/109/67 calls, GX reading 83/375/136 KB), about every array draw's references; 11/16/38 lists a frame are made again (another pass's words or matrix bytes). On ppc-be (`bench_d3d8_vsh` with `watch`, the Wii's stores) a static draw of 2346 references costs 9.2k instructions instead of 64.7k, a skinshiny draw 26.2k instead of 90.3k. Census line `dlist`. Off switch: `d3d8dlistold`
(`WL_XB_D3D8DLISTOLD=1`): every draw's indices read and its primitives sent, as before.

**vbroom**: room for the vertex buffers' arrays (`device/vbcache.c`). Halo draws a buffer in passes of
other programs, each pass an entry of its own that kept v0 and the coordinates again: 50-65% of the register words
made were a copy of words another entry held, and the arrays found no room for 49k draws at d20, 26k at c40, 27k at
a30 (deterministic host runs at the Wii's memory, `fps_<level>.txt`). A rigid entry's register words (v0's x, y, z, a
coordinate register's x, y) and approxenv's derived normal (the fetched register's x, y, z) are now columns, each GX's
array of its own (`D3d8VbcArrays.cols`, `col_normal`), kept once by its element and shared by every entry whose fetch
made the same words: a column is taken only when the draw's fetch (after its watch was armed) gives its words to the
bit, else made anew; the other derived words are the entry's own block. Where a frame still wants more than the room
(a30's fights), the arrays kept are those that spare the most work for their bytes: vertices times draws a frame times
the work a vertex spared (the vsh bench on ppc-be, a 432-vertex draw under the still watch: a rigid draw's words 77.2k
instructions against 10.0k from the arrays, a lit wall's with a sphere map's direction 250.0k against 14.1k, a skinned
draw's 107.8k against 30.0k: weights 2, 7, 2), over the bytes that giving them up frees; arrays drawn this frame or the
last are given up for an ask of more than twice their value (not made again for 60 frames), and approxenv's arrays no
longer wait for the others. The arrays' lent piece is 512 KB (`D3D8_VBC_LEND_ROOM_KB`). A narrower GX format for the
arrays (s16 or u8 with a shift) would give back the same floats for none of Halo's columns (NORMSHORT2 is s / 32767,
the floats have no common exponent): the words stay F32. Census line `vbroom` (columns taken, made, found with other
words, their KB, arrays given up for more value). Off switch: `d3d8vbroomold` (`WL_XB_D3D8VBROOMOLD=1`): every entry's
words its own block, the room as before.

The integer types by quantized loads (`device/vertex.c`, `wl/platform/wii/psq_wii.h`): on the console,
D3DCOLOR, PBYTE1-4, SHORT1-4 and NORMSHORT1-4 are read with the paired singles' quantized loads (`psq_l` through
GQR6, u8 with scale 0 for the whole run: platform.h's `WL_GQR6_U8`), two bytes a load straight into a register's two
floats. C made an integer's float through a store and a load of the same word (the 750 has no move from a GPR to an
FPR, and the load waits for the store) and a byte's through a table. A little-endian int16 is its two bytes put
together (the quantized loads read big-endian), 256 h + l less 65536 when negative, all exact; a byte's scale and
NORMSHORT's are one `ps_mul` by the same constant as C, so the floats are the same to the bit. A type whose one
chain of dependent steps would stall the in-order FPU converts two vertices a turn. Instructions a vertex on the
Wii's code, C -> quantized: D3DCOLOR 19 -> 11, PBYTE3 18 -> 9, PBYTE4 40 -> 9, SHORT1 13 -> 10, SHORT2 20 -> 12,
SHORT4 56 -> 21, NORMSHORT2 26 -> 15, NORMSHORT4 72 -> 27. The floats and NORMPACKED3 stay C (no integer converted,
no field a quantized load reads). The host and ppc-be convert by C. Checked on the console by the console runner's
`d3d8_psq` suite (`tests/device/suite_d3d8_psq.c`: every type, every value, against C). Off switch: `d3d8psqold`
(`WL_XB_D3D8PSQOLD=1`).
The words of a program's draw run by the processor are made with fewer passes over its vertices (vtx2),
GX sent the same words. A lit skinned draw's colour 1 and reflection that approxskin leaves to the processor (the eye
near: the first-person weapon; a split draw's reflection) are made from each vertex's position and normal straight
into the words (`device/program_light.c` `d3d8_skin_eval_words`, laid out by `words_from_outputs`): each key's world rows
and normal matrix side by side, the constants read once a draw, the rows' sums written out (the Wii builds the device
at -O2, where a loop of three stays a loop), `sqrtf`'s root inline (`wl_sqrtf_exact`, correctly rounded), colour 1's
bytes by paired singles on the Wii (`color_column_paired`'s operations), and the reflection's sphere-map direction made
at once: the outputs are neither written nor read again. A keyed draw's position (the clip-space x, y and w; z not
made) and its plain coordinates (times the stage's scale; a projective stage's only where its q is the same at every
vertex and divides nothing) go straight into the words (`device/keyed.c` `d3d8_keyed_words`), the vertices a chunk of
128 at a time with each vertex's key row found once a chunk, not a product of the key and the stride at each column,
and two columns of the same terms in one pass. A lit palette draw's matrix index, position, normal and colour 0's word
are made in one pass, colour 0's kind chosen once a draw. Off switch: `d3d8vtx2old` (`WL_XB_D3D8VTX2OLD=1`): the words
made as before.
The fetch's floats (FLOAT1 to FLOAT4) and NORMPACKED3 of vertices in sequence are converted two vertices a turn, each
word by the byte-reversed load's indexed form at an offset held in a register (the 750's `lwbrx` has no displacement
form) and moved as its bits (fetchexp, `device/vertex.c` `rows_float`, `rows_packed`); a kept draw's
conversions are copied two vertices a turn (`device/fetchcache.c` `expand2`) and its other elements fetched from its
plan's list of them (`d3d8_fetch_draw_els`: the declaration not walked twice a draw). The same inputs to the bit.
Off switch: `d3d8fetchexpold` (`WL_XB_D3D8FETCHEXPOLD=1`).

A skinned draw's alpha slice (colour 0's alpha from the world position: a30's distance fade) runs over its values
(slice; `device/program_light.c` `sl2_build`, `sl2_chunk`): `slice_compile`'s operations on a row's places
are made once a program into operations on values, each a column of 64 vertices or a number the same at every vertex
(a constant's component, a reset temporary's 0, or an operation of numbers alone: made once a draw). A move, a staged
write and a second destination copy nothing; an operand's sign goes into a number or the operation (x (-k) is -(x k),
k - x is (-x) + k: to the bit); a dot product of columns with numbers is one loop; the world position is written into
its columns and only the input components the slice reads are copied. On the Wii the columns' products, sums and
min, max and slt are paired singles, two vertices at a time (`s2_paired`: ps_mul, ps_add and ps_sub round as fmuls
and fadds; a comparison by ps_sel of x - y, exact under the FPSCR's IEEE policy), the bytes by the u8 quantized store;
`d3d8_slice_check` (the console suite "d3d8_slice") compares them with C. GX is sent the same alpha. Off switch:
`d3d8sliceold` (`WL_XB_D3D8SLICEOLD=1`): `slice_chunk`'s runs, as before.

The words a draw sends by reference reach the write-gather pipe through `wl/platform`'s `wl_gx_pipe_refs2*` loops
(refs): two vertices an iteration, each vertex's address made by its first load, the pipe's address made in
the loop's body, the same bytes. On ppc-be (`bench_d3d8_vsh`, `WL_XB_GXSTUB=count`) a rigid draw costs 137.7k
instructions instead of 140.1k, skinlit 325.8k instead of 382.1k, skinkeys 215.4k instead of 267.1k (their matrix
palette's vertices of 14 to 16 words no longer through the run-time loop). Off switch: `d3d8refsold`
(`WL_XB_D3D8REFSOLD=1`, `refsold` the bench's third argument).
A draw does not do again what an earlier one did (drawoh3): it clears only the scratch it reads (not the
fixed function's lighting of an unlit or programmable draw, 380 bytes; not the projection of a draw whose plan makes
it), copies the indices dlist.c kept unchanged without finding their range again (the entry's), puts each pair of
indices in order by the sign of their difference (no branch that goes either way: the pairs of a list are in order
three times in five), four indices a turn, and makes a vertex buffer's key (`device/vbcache.c` entry_look) with one
pass over the declaration, hashed and compared as far as its elements go (the same hash and answer). GX is sent the
same words. Off switch: `d3d8drawoh3old` (`WL_XB_D3D8DRAWOH3OLD=1`): as before.
The write watch's answers are kept (watchask): a texture, a vertex buffer's arrays and conversions
(`device/vbcache.c`, `device/fetchcache.c`), an index list (`device/dlist.c`) and a kept plan (`device/program.c`)
keep the generation their "not written" holds at and their ranges' region bits (`WlD3d8Memory.written_kept` and `gen`:
the runtime's `wl_xb_window_written_kept` and `wl_xb_watch_gen`), and are not asked about again while it stands (one
load: `d3d8_watch_kept`) or no page of their regions moved it since (a load a bit); armed again, they keep none until
their next answer. At d20 (host, deterministic) the device asked the watch 3,028 times a frame, 1,649 of them for the
textures of each draw, while the generation moved 18 times; now 193, with 2,517 answers kept (707 of them through moves
of other regions); a30 1,194 -> 153. Off switch: `d3d8watchaskold` (`WL_XB_D3D8WATCHASKOLD=1`): every use asks, as before.

Its memory (`device/memory.c`): with the replacement on, the boot gives the device the runtime's textures'
arena (`WlD3d8Config.arena`, through `wl_d3d8_guest_prepare`) and xbox/gpu's model keeps the NV2A's registers
alone, with no GX backend (`wl_xb_gpu_set_registers_only`). Textures, render targets and the back buffer's
park come from the arena's bottom, the draws' scratch and temporaries from its top; a piece that does not fit
gives back the textures drawn longest ago (never the draw's own), and scratch over 256 KB is given back at each
present. GX is sent a draw's vertices 768 at a time. Without an arena (tests, the conformance programs) the
same goes to the heap. Off switch: a file `d3d8heap` in the title folder (`WL_XB_D3D8HEAP=1` on the host): the
device on the heap and the model whole, as before. The census line `textures` shows the arena's use.

A draw's vertices are fetched at once (`device/vertex.c` `d3d8_fetch_draw`): each declaration element's bytes for
the draw's whole index range checked as one range of guest memory and converted by a loop of its type (a D3DCOLOR's
bytes through a table of b / 255), only for the registers the draw reads (the program's inputs,
`wl_xbox_vsh_inputs_read`; the fixed function's position, blend weights, normal, colours and four sets), the
current values (`SetVertexData*`) only in those no element gives. Indices spread far apart (the span over twice
the references and 256) take each distinct index once (a hash of them; before, every reference was a vertex of its
own: in Halo 8% of the vertices made). A range that is not all guest memory and immediate mode fetch vertex by
vertex. GX's vertices are made once each, as the FIFO's words (the position, the colours as RGBA8, each
coordinate's two floats), and sent by reference in the primitives' order (`wl_gx_direct_vertices_words`): an indexed
vertex drawn six times is made once; a lit layout (its colour the material register's) keeps the structures.
Halo-shaped draws (`tests/device/bench_d3d8_fetch.c`: 256-vertex grids through a program with a compressed
declaration, one with spread indices, through the fixed function, a pre-transformed strip) take 27% of the
instructions they took on ppc-be (1.46 M against 5.32 M for the six). Off switch: `d3d8fetchold` in the title folder (`WL_XB_D3D8FETCHOLD=1` on the
host): each vertex fetched element by element and sent from a cleared `WlGxDirectVertex`, as before
(`WlD3d8DrawStats.fetch_*`, `emit_*` count the draws each way).

A draw's 16-bit indices are read once, straight from the guest's buffer into the sequence GX's primitives take, their
range found as they are read (two at a time) and made relative to the smallest only when it is not 0 (`device.c`
gives `draw.c` the buffer and the base vertex; before, they were read into 32-bit ones, scanned, made references and
copied). Spread indices make their distinct-index slots in place. The integer elements are made floats from their bits
(`(float)v` goes through a double on the stack on the 750) and NORMPACKED3 (Halo's normals, binormals and tangents: a
third of the elements it fetches) from a table of its fields' 3072 values that `norm()` itself makes at the first
draw: the same floats. On ppc-be (`bench_d3d8_vsh`, `bench_d3d8_fetch`: `d3d8_draw`'s, `d3d8_fetch_draw`'s and the
indices' instructions) a rigid world draw takes 91 K instead of 124 K, a skinned one 115 K instead of 159 K, the fetch
bench's six draws 297 K instead of 371 K; `tests/device/test_d3d8_indices.c` draws every primitive both ways, byte for
byte the same, and makes every 16-bit integer and packed field both ways, bit for bit. Off switch: `d3d8drawold` in
the title folder (`WL_XB_D3D8DRAWOLD=1` on the host): the indices and the conversions as before
(`WlD3d8DrawStats.index_*` count the draws read straight).

The processor's orthographic draws (Halo's text, HUD and screen-space effects: every w the same, which `fit` now sees
without a division at each vertex) send their strips and fans as they are when no vertex is behind the eye, instead of
making them triangle lists to look for vertices to cull; a depth bias of 0 is not taken from each vertex; a
fixed-function vertex has only the coordinates of the stages GX is sent made (`d3d8_ff_texcoord`) and colour 1 only
when two colours are sent; `emit_words` makes each reference's pointer with one multiplication (by the vertex's
bytes), and a program's input registers (`wl_xbox_vsh_inputs_read`) are found once a shader. On ppc-be the fetch
bench's six draws take 570 K instructions instead of 611 K, a pre-transformed quad's draw (`bench_d3d8_state`) 16.4 K
instead of 19.8 K, a rigid world draw's `d3d8_draw` 3.5 K fewer; Halo's deterministic play gives the same pictures to
the bit. Off switch: `d3d8drawselfold` in the title folder (`WL_XB_D3D8DRAWSELFOLD=1` on the host): as before
(`WlD3d8DrawStats.self_*` count the draws sent as they are and those whose every w was the same).

Colour 0 by GX's lighting (skinlight; `device/program_light.c`). A program whose d0 is the light shape (`wl_xbox_vsh_light_shape`: an ambient plus directional lights' clamped dot products with a normal temporary, a back term `max(d, b d)` among them) and whose normal is a linear function of one input register (the register, its dot products with three constant rows, or with the rows its world position is made from by `dph` with v0: a skinned program's blended node), times a constant's component or not, has GX's COLOR0 channel light it: the input sent after the position as GX's normal, the normal matrix the program's (each matrix-palette slot's its own, `wl_gx_direct_normal_matrices`, from the slot's clip-space rows by the inverse of the world-to-clip rows x, y and w; a draw of more matrices than GX's ten, sent in pieces, has one for each of its matrices, each piece's loaded with its position matrices by `d3d8_skin_piece`, matrix 0's included), the lights at infinity, the back term a second light the other way, and colour 0's alpha from the vertex's word (one component of an input or a constant). The program runs without colour 0. GX makes the normal unit length before it lights, so the inputs and each normal matrix must keep it so within 1/64; a draw that does not (two nodes blended far apart), or whose colours GX's bytes do not hold, stays the processor's (`WlD3d8DrawStats.lit_*`, logged every 300 presents). Off switch: `d3d8lightold` in the title folder (`WL_XB_D3D8LIGHTOLD=1` on the host).

Position plans kept (plan; `device/program.c`). A draw's plan of its position on GX (a rigid program's probes, a skinned program's keys' clip-space rows) is a function of the program, the constants it reads and, for a key, the key's registers; the device's constants carry a generation (`WlD3d8Device.cgen`, moved by any constant set to another value), so a plan made at the current generation is found again without comparing a constant. Four programs' probes are kept at once (by the generation, else by the constants their position reads compared, as before); three skinned programs' tables of keys (the key registers whole, each key's rows) are kept at one generation each, the keys a draw shares with the draws since the constants last moved not probed again. The keys a draw does probe run four at a time (sixteen lanes: the interpreter's steps and the compiled batch's call shared), from inputs of v0 and the key's registers alone instead of a copy of the vertex's sixteen; the palette's distinct matrices and the probes' rows are compared inline, and the key scan asks for the lines of the vertex eight on (dcbt). GX is sent the same commands to the bit (`tests/device/test_d3d8_plan.c`: draws with a constant moved, kept, set to its own value, two programs by turns, a lit draw of twelve matrices in pieces, against the way before). `WlD3d8DrawStats.plan_*` count the probes kept and the keys kept and made. Off switch: `d3d8planold` in the title folder (`WL_XB_D3D8PLANOLD=1` on the host): one program's probes compared at each draw, every key of a skinned draw probed alone, as before.

Immediate mode (`Begin`, `SetVertexData*`, `End`; `device/batch.c`) is half of Halo's draws: its text, HUD and
effects, each a triangle fan of 4 vertices through a vertex program, orthographic, with the same texture and states
set again between two of them. A vertex takes only the registers the draw's state reads from the current values,
straight into the draw's inputs. A draw whose vertices the processor makes waits at its End, and the next one joins
it when its primitive merges (lists, strips and fans as triangles in the order the orthographic path makes them;
quads; lines; points) and nothing it draws with has changed. The pending draws are drawn as one before a setter
changes a value (each setter compares), before any other draw, a clear, a present, a target switch, a read of a
target, and before any guest function other than the states, the vertex data, the getters and the visibility tests
(the bridge: a Lock, IsBusy, BlockUntilNotBusy, a fence, a Register may come before the title writes what they
read). Merged, they are each draw's own picture when all of them are orthographic: a draw needing its own fitted
perspective (or a volume's slice) has them drawn one at a time (`d3d8_batch_whole`, `WlD3d8DrawStats.batch_split`).
Halo-shaped glyphs (`tests/device/bench_d3d8_imm.c`) take 5.7 K instructions a draw on ppc-be instead of 15.8 K;
`tests/device/test_d3d8_batch.c` draws every way a pending draw is drawn both ways, byte for byte the same. Off switch:
`d3d8batchold` in the title folder (`WL_XB_D3D8BATCHOLD=1` on the host): every register kept a vertex and each draw
drawn at its End, as before.

GX draws from its FIFO behind the processor, and what it reads by address must stay until it has read it (RVL SDK
GX.pdf 13.6 p145). So memory GX may still read (a texture's copy made again or given back, its TLUT, a target's
picture) is retired, not given back: kept until GX is past a draw-sync token sent after the draws so far
(`wl_gx_fence`), or at once when the frame that last drew from it is finished, then given back at the next ask or
present; a ring of 512, its oldest waited for when it is full, logged once when 128 pieces or 4 MB are kept
(`WlD3d8MemoryStats.retired*`). A texture made again within a frame (Halo's font cache) or released waits for
nothing; an ask for room waits for GX once, and only when nothing else is free; when that wait fails (a hang) nothing
retired is reused and the texture is not drawn, tried again at its next use. Memory given back and taken again for GX
invalidates GX's texture cache first (GX.pdf 8.7 p83); converted texels are flushed from the data cache by their
maker (`wl_gpu_buffer_commit`, GX.pdf E.3.2 p184); vertices go into the FIFO (GX_DIRECT, GX.pdf E.3.2.2 p185),
never an array in memory. Off switch: `d3d8retireold` in the title folder (`WL_XB_D3D8RETIREOLD=1` on the host): GX
waited for (`wl_gx_sync`) before such memory is given back, as before.

The frames overlap, as xbox/gpu's translation's do (GX.pdf 13.7.2 p148): a present's end of frame
(`wl_gx_set_frame_overlap`, set at each present) waits only for GX to finish the frame before, so the next frame's
processor work runs while GX draws this one. Nothing more is needed for it: the retire above keeps a texture's copies
and a target's pictures behind a token, whichever frame drew from them; the vertex buffers' arrays (vbcache.c) are
freed once GX has finished the last frame that drew from them (`wl_gx_frame_retired`); a target's read-back, a
screenshot and the device's end wait for all of GX; the back buffer's park is GX's own copy, in its order
(wl/platform's gx_target.c retires its blocks). `tests/device/test_d3d8_overlap.c` keeps the host's GX a frame behind
and checks that every byte the frame's draws read stays as it was through the next frame's processor work (textures
made again, vertex buffers changed, a target drawn again), with the pictures the way before's. Every 300 presents the
device logs its waits for GX by site (a warning: the end of frame, the retire ring, an ask for room, textures, targets,
read-backs, vertex arrays, screenshots, the guest's BlockUntilVerticalBlank), each one timed only when it waits. Off
switch: `d3d8overlapold` in the title folder (`WL_XB_D3D8OVERLAPOLD=1` on the host): each frame's end waits for GX.

The processor's vertex programs' words take less work a vertex (pv3; `device/program.c`
`words_from_outputs`, `device/program_light.c` `d3d8_skin_eval_words`): on the Wii a sphere map's directions for GX
(Halo's bumped walls, d20's 6c936ba4 and 918a94c8 two a draw) are made two vertices at a time by paired singles
(`sphere_column_paired`: the same operations in the same order as `sphere_direction_two`, each slot's estimate
frsqrte's then frsp's, the range test by ps_sel with no branch; 29 instructions a vertex where 35 were), a lit draw's
normal and alpha are a loop for each kind of alpha with a sphere map's binormal's tangent zeros in the same pass, a
volume's coordinate (6c936ba4's stage 2) is a loop with `stage_coord`'s choices made once (its r summed in the same
order), and a skinned eval's key is found by a shift (128-byte keys) where a multiply was, twice a vertex. GX is sent
the same words to the bit (`tests/device/test_d3d8_pv3.c`; on the console the suite "d3d8_pv3" checks the paired
singles against C, `d3d8_pv3_check`). Off switch: `d3d8pv3old` (`WL_XB_D3D8PV3OLD=1`, `pv3old` the vsh bench's third
argument); the keys' size stays.

A draw's own work is less (draw4): the processor's list of triangles or lines with a vertex behind the eye
is culled a primitive at a time with its vertices' comparisons together (`device/draw.c` `cull_behind`: no loop
within a primitive, each kept one written where it goes; d20's sky-sized draw of ~1,850 triangles a frame), a vertex
program's per-draw counts of coordinates take a table and carry their thousands only when there is one
(`device/program.c` `d3d8_program_vertices`), and the kept conversions (`device/fetchcache.c`) look at the last draw's
plan first (no two plans are alike, so the same one is found), leave an entry already first in its list where it is,
and read the cache without a call. ppc-be (`WL_XB_GXSTUB=count`, `BENCH_INDICES=138`: draws of 48 vertices, the
size a30 draws) a rigid draw 18,550 -> 18,448 instructions, skinned 30,998 -> 30,902; a kept skinned draw of 8
vertices (`bench_d3d8_fetch3`) 1,595 -> 1,577. GX is sent the same words (`tests/device/test_d3d8_draw4.c`). Off switch:
`d3d8draw4old` (`WL_XB_D3D8DRAW4OLD=1`, `draw4old` the vsh bench's third argument and the fetch3 bench's fifth).

A skinned draw's keys' rows take less work around their probes (plan3; `device/program.c` `rows_kept3`):
Halo's constants move between nearly every skinned draw (d20: 354 of 375 keys a frame made again), so the key
registers (two at most) are found once a draw instead of a test of all sixteen at each key, a table the constants'
move emptied is not looked in, and each key's rows are read from the probes' batch outputs where they are. The draw's
matrices are told apart by their x and y translations before all twelve words (a split draw of 60 keys compared each
with every slot), and the texgen probes' inputs are one table made at compile time. ppc-be (`WL_XB_GXSTUB=count`) a
skinned draw whose four keys are all made again (`skinmove`) 202,164 -> 200,362 instructions (its plan's 4,492 ->
2,801), twelve keys in pieces (`skin12`) 237,8xx -> 234,6xx. GX is sent the same (`tests/device/test_d3d8_plan3.c`).
Off switch: `d3d8plan3old` (`WL_XB_D3D8PLAN3OLD=1`, `plan3old` the vsh bench's third argument).
A colour-indexed texture's bind costs what the others' do (texbind): d20 binds ~200 P8 textures a frame (its
bump maps, each with a copy of one palette), each of them before made into a GX object anew, its sampler made again and
its palette's 512 bytes compared with its TLUT slot's (`device/texture.c` `d3d8_texture_bind`, wl/platform's
`wl_gx_direct_texture`). Now a palette has a key (`WlGxTlut.key`; `d3d8_palette_key` gives a texture the key of another
texture's palette of the same entries, so the bump maps share one) and its slot is known to hold it by the key alone
(`gx_shadow.h` `wl_gx_shadow_tlut_differs_key`: d20 322,904 of 324,603 asks), the bind is held like the others while its
map and its slot hold it (`wl_gx_shadow_tlut_holds`), its sampler comes from the stage's memo and its object from the
device's (`c8_memo`), and the console compares a map's last texture object a word at a time. ppc-be
(`WL_XB_GXSTUB=count`, `BENCH_P8=1 bench_d3d8_state`: four P8 textures of one palette) 14,802 -> 13,387 instructions a
draw, 11,430 -> 8,627 with runs of 8 draws of a material; A8R8G8B8 textures unchanged (11,717 -> 11,692). GX gets the
same TLUT loads and the same pictures (`tests/device/test_d3d8_texbind.c`); a held bind leaves the maps' order of use as
it was, so a later texture may go to another map (the same effect). Off switch: `d3d8texbindold`
(`WL_XB_D3D8TEXBINDOLD=1`, `texbindold` the state bench's second argument).

GX's side of a draw costs less where the profile spread it (gxmat; a profile of d20: the projection 1.0%, the
lists' recorder 0.9%, `__udivdi3` 0.8%, the wide pairs' loops 1.0%). The projection is compared where it is given and
kept from there (`gx_shadow.h` `wl_gx_shadow_projection_differs`: no 68-byte value made by a call of `memcpy` before
the test at every draw), and the matrices are kept a word at a time and compared without `memcmp`, GX loaded from the
copy kept (`wl_gx_shadow_copy`, `gx_direct_wii.c` `MAT_KEEP`). A display list is recorded a 16- or 32-bit store a store
(`gx_direct_list_words.c`, Broadway's misaligned stores) and not a byte at a time: ppc-be a vertex of three indices
18.2 -> 12.6 instructions (`bench_gx_pipe list_words`). Vertices of 17 to 24 words go through the wide pairs' loops of
a size known at compile time (`gx_pipe_words.h` `wl_gx_pipe_refs3*`): a matrix palette's vertex of 17 words 43.7 -> 22.5
instructions. The vertex arrays' value scan (`vbcache.c` `value_below`: floor(N / b) < B exactly when N < B b) and a
skinned draw's sample (`d3d8_skin_sample`) divide in 32 bits or not at all. ppc-be a draw (`bench_d3d8_vsh`): rigid
135,930 -> 135,628, skinned 230,729 -> 230,336, skin12 256,877 -> 256,059; `bench_d3d8_state` 11,749 -> 11,510. The
same words reach GX (`tests/platform/test_platform_gxmat.c`, `test_platform_gx_pipe.c`). The profile's
`wl_xb_mmu_unlock` 1.0% is the time of the locked sections before it (`paging.c` `open_written`'s looks in the MMU: the
profiler's interrupt waits for the `mtmsr` that turns interrupts on), not the unlock's 29 instructions. Off switch:
`d3d8gxmatold` (`WL_XB_D3D8GXMATOLD=1`, also without `d3d8`; `gxmatold` the vsh bench's third argument and the state
bench's second).

A skinned draw's colour 1 and reflections the processor makes (`d3d8_skin_eval_words`, 2% of a30, d20 and d40 on the
console) are kept across frames (skin4; `device/skin_memo.c`): those words are a function of the draw's
keys' world rows and normal matrices, a few constants (colour 1's k and a, the eyes, the reflection's factor) and each
vertex's position, normal and key, so a draw of the same numbers as an earlier frame's (a character standing still,
the camera still) has them copied rather than made. Found by two hashes (the first and last vertices; the keys and
constants), then every word and every vertex compared as bits; kept the second time it is seen, in a ring of
`D3D8_SKIN_MEMO_KB` (256 KB from the heap at the first draw kept), an entry found in the ring's older half moved to its
head. Host, deterministic, of the vertices so made: d20 26%, a30 18%, a10 20%, d40 10% copied; the rest are bones or
a camera that move. ppc-be (`bench_d3d8_vsh 40 skinnear`, a frame a draw, `BENCH_SKIN4=still|move`): a draw of 432
vertices whose words take 106,776 instructions (247 a vertex) copied in 20,533 (48 a vertex), one made 532 more (the
hashes). GX is sent the same words (`tests/device/test_d3d8_skin4.c`). Off switch: `d3d8skin4old` (`WL_XB_D3D8SKIN4OLD=1`, `skin4old` the vsh bench's
third argument): every draw's made, nothing kept.

A state call, the combiner's lookup and the TEV apply take less (tev2). The glue's quick tests (glue3: d20
~9,000 calls a frame, the texture-stage states' the most) read the shadow alone while the inline arrays are trusted
(`guest/guest.c` `q_*_t`: every value set goes to the shadow and the array together, so the array's word is the
shadow's until the title writes one itself, which the next clear or present takes and from which on the arrays are
compared again), no guest word but the argument. The TEV programs' key (`device/combine.c` `state_key_tev2`) is kept
from lookup to lookup: the pixel shader's words a setter changed since (`WlD3d8Device.ps_dirty`, `device.c`) and the
key's head are brought in and its hash (the xor of each word's mix with its place) follows them, where every lookup
read and hashed all 61 words (d20: 285 lookups a frame, half of them with one or two words changed); a program is
found and made for the same states as before. A program's konst selections and swaps that a stage does not read are
made one value (`d3d8_tev2_canon`: 5% of the TEV calls sent in d20 set one), so programs that read the same differ in
nothing else of a stage and the apply sends nothing for it. ppc-be (`WL_XB_GXSTUB=count`): a quick test of the value
held, the arrays trusted (`BENCH_TRUST=1 bench_d3d8_glue <n> <mode> same`), SetTextureStageState 100.5 -> 92.5
instructions, SetRenderState_Simple 86.5 -> 83.5, by number 85.5 -> 80.5, a complex state's 79.5 -> 76.5, a draw's
mix 842.5 -> 792.5; a draw whose pixel shader's constant moves (`BENCH_CONSTANTS=1 bench_d3d8_state`, d20's way)
7,818 -> 7,683 a draw; one that sets a whole pixel shader of another structure every draw (the state bench's own
four materials) 11,692 -> 11,770 (the key made whole, its hash a word dearer than state_key3's), runs of 8 the same.
GX is sent the same in effect (`tests/device/test_d3d8_tev2.c`: the pictures and the programs found and made of
`d3d8tev2old`). Off switch: `d3d8tev2old` (`WL_XB_D3D8TEV2OLD=1`, `BENCH_TEV2OLD=1` for the glue bench, `tev2old` the
state bench's second argument).

The vertices' words take less work a vertex (words2). On the console a bumped reflection's words whose
colour 1 is N's and whose R is sent for GX's sphere map (`dependent_words`' normal, reflect and sphere: Halo's
dc6482ca, 1.8% of a d20 profile at one block) are made two vertices at a time by paired singles
(`device/program.c` `dependent_pairs`): the same operations on the same singles in the same order, each slot's
reciprocal root frsqrte's and frsp's, so the same words to the bit; a slot out of range has its root made of 1 or 3/2
and then 0, no invalid operation C does not do. 128 instructions a pair where C takes 116 a vertex (Wii -O3
disassembly). Two floats as fetched go into their words as one 8-byte move (`put_pair`: lfd and stfd take the bits as
they are) on every target: a lit palette draw's position and normal (`palette_lit_columns`), a texgen stage's input
(`SEND_INPUT`), the palette's and GX's position (`words_columns`). ppc-be (`bench_d3d8_vsh 40 <mode>`, a draw of 432
vertices, the device's instructions): skinlit 239,222 -> 235,981, skinnear 95,387 -> 92,146, skinkeys 122,316 ->
119,075 (7.5 a vertex), reflect 151,600 -> 150,525. GX is sent the same words (`tests/device/test_d3d8_words2.c`; the
console's paired singles against C over N and E of every kind of number: `d3d8_words2_check`,
`tests/device/suite_d3d8_words2.c`, "WLT SUITE d3d8_words2"). Off switch: `d3d8words2old` (`WL_XB_D3D8WORDS2OLD=1`,
`words2old` the vsh bench's third argument).

## Tests

- `tests/xdk`: the tables (lookups, the numbers that move, the conventions) and the tool on a synthetic COFF
  archive and XBE.
- `tests/device`: scenes drawn by wl/gxsoft, their pixels probed (host and ppc-be); `bench_d3d8_state <draws> [old]`
  counts a draw's state under qemu (`tools/qemu_icount.py --per`).
- `tests/guest`: every function of three versions' tables called with each convention against a recording
  device: what it reads, what it pops, the inline arrays, the resources' headers; `bench_d3d8_glue <iterations>
  <simple|rs|tss|complex|tex|sync|mix|ps|vsc|vdata> [same]` counts a call's instructions under qemu
  (`tools/qemu_icount.py --per`; `same`: the value does not change).
- `tests/conformance`: one set of scenes made through the whole path for every version, as a title's code
  makes the calls; every version must draw the same picture. `glyph_cache` is Halo's font cache: a swizzled
  A4R4G4B4 texture whose glyphs are written between the immediate-mode fans that draw them, clear of the texels an
  emulator samples, the last at the texture's edge (in Dolphin it lost glyphs while the copies took turns at two
  addresses).
- `tests/separation`: the replacement and the translation path kept apart, on the built libraries (above).

## Running the conformance DOL in Dolphin

    build/host/xbox/tests/d3d8/conformance/test_d3d8_conformance --out <ref>      # the host's pictures
    python3 tools/dolphin_run.py build/wii/xbox/tests/d3d8/conformance/wl_d3d8_conformance.dol --mmu \
        --unthrottled --name wl-d3d8conf --sd <empty dir> --sd-out <out> --until "D3D8CONF DONE" \
        --fail 'D3D8CONF.*FAIL|\*\*\* CRASH' --idle 120 --seconds 600
    python3 -I xbox/d3d8/tools/d3d8conf_compare.py <out>/d3d8conf <ref> --diff <diff dir>

The DOL draws every scene for every version's table through `wl_d3d8_guest_call` on the runtime's guest
memory (the MMU, hence `--mmu`), logs `D3D8CONF <build> <scene> ok <hash>`, writes each picture to
`sd:/d3d8conf/` and returns to the channel; `ctest -L dolphin` runs it as `wl_d3d8_conformance_dolphin`. The
compare tool reads the console's pictures against the host's (threshold 8, as `tools/png_compare.py`'s).
4:3 only: at 16:9 the picture is drawn narrow. The run writes about 95 MB to the SD card's folder.

## Where things stand

2026-11-03, Dolphin (headless, full MMU): 88 pictures (8 scenes, 11 XDK versions), 0 failed; against the
host's, 66 byte-identical and 22 within the threshold (fog's arithmetic a few steps, blending one step), every
version drawing the same picture as every other (the ninth scene, `glyph_cache`, not yet run there). Not yet
seen on a real Wii.

Halo (2026-11-03, D3D8 3925 QFE 1 on the 3911 table, its Wii DOL with the binding and the `d3d8` file, Dolphin
headless with the full MMU, 480p 16:9, an SD card staging without Bink's movies):
- the main menu drawn by the replacement in 150 of 152 frames (the two before it: the boot), the ring, the
  planet, the logo and the items as the translation path draws them; no heap error;
- a10 loaded and played to tick 600 (its opening cutscene drawn), no heap error.
On the host (33 MB of frames, a 12 MB heap) the menu and a10 are drawn and the replacement off is byte-identical
to before (the goldens: cryo, bridge, airlock, tunnel and escape unchanged).

a10 against the translation path (deterministic host runs, the same game frame): the flares, the subtitles and the
effects drawn as it draws them (the blue wash of the heap's missing textures gone with the arena), the walls and
floors lit by the environment specular; still fainter in the replacement: the cryo pod's frosted glass (a white
haze over the cryo shot in the translation) and the rooms seen through the windows.

Open: the cryo glass and the windows' rooms above; Bink's
decoder crashes in 2 of 5 boots with the replacement on (none on the translation path), so runs use a staging
without `bink/`; non-deterministic host runs crash intermittently in game code (base and branch alike); what the
device logs as not drawn as asked (the stencil's second bit, volume filtering, projected coordinates, ...). Not yet
seen on a real Wii, and its speed not measured (a Dolphin run unthrottled says nothing about it).
