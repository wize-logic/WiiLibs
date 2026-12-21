# xbox/gpu: the Xbox's NV2A on GX

Target `wl_xbox` (alias `WiiLibs::xbox`) depends on `wl_platform` (its TEV programs,
`wl/platform/tev.h`), `wl_gfx` (`wl/gfx/gfx_sqrt.h`) and `wl_codec` (the Xbox's textures). What a
port or a recompilation of an Xbox (Direct3D 8) game needs to draw on the Wii, which has no
programmable stages: the pixel shaders' register combiners become TEV programs, the vertex programs
run on the processor, and, for a title whose own Direct3D runs unchanged, the NV2A itself is a
device that executes the title's push buffers ("The NV2A as a device", below). Game-agnostic: a
game's own knowledge (programs it recognizes and makes by hand, its list of vertex programs) stays
with the game. Headers: `xbox/gpu/psh.h`, `xbox/gpu/psh_bias.h`, `xbox/gpu/psh_cache.h`,
`xbox/gpu/vsh.h`, `xbox/gpu/vsh_native.h`, and the NV2A's `nv2a.h`, `nv2a_regs.h`, `nv2a_kelvin.h`, `nv2a_capture.h`,
`nv2a_texture.h`, `nv2a_texcache.h`, `nv2a_pipeline.h`, `nv2a_record.h`. Built with
`-ffp-contract=off` (`DETERMINISTIC`), so a vertex program gives the same bits interpreted or
compiled. Across targets the bits are the same too: EXP, LOG and LIT's power are polynomials of
their own (2^x and log2 within an ulp or two of the C library's, the exponent and mantissa exact),
not the C library's `exp2f`, `log2f` and `powf`, which differ in the last bit between glibc and
newlib and on the Wii were most of the time of a program that used them (newlib's `exp2f` is its `powf`).

Target `wl_xbox_gx` (alias `WiiLibs::xbox_gx`, header `nv2a_gx.h`) is the NV2A backend on GX. It calls
only wl/platform (its direct GX layer, `wl/platform/gx_direct.h`, render targets and TEV programs), so
it builds everywhere: over libogc on the Wii, over the host's recorder elsewhere.

(The Xbox's textures as such are `xbox_tex.h`: "Xbox textures to GX" below.)

## Xbox textures to GX (`xbox_tex.h`)

What a port of an Xbox (Direct3D 8) game needs to turn the game's textures into GX's: the Xbox's
layouts, S3TC/DXT blocks and the GX format that shows each Xbox format as it is. All of it is
`wl_xbox_*` (part of `wl_xbox`; it uses `wl/codec`'s GX encoders),
on `WlXboxFormat` (A8R8G8B8, X8R8G8B8, R5G6B5, A1R5G5B5, A4R4G4B4, L8, A8, AL8, A8L8,
P8, DXT1, DXT3, DXT5). Xbox texels are little-endian; the output is GX's big-endian tiles.

- **Swizzle:** `wl_xbox_unswizzle` / `wl_xbox_swizzle` convert a power-of-two level between Morton
  order and linear rows for any texel size of 1..16 bytes (`wl_xbox_swizzle_masks` gives the index
  bits: x and y alternate, x first, and the longer side's bits continue above).
- **Formats:** `wl_xbox_to_gx` converts one level, swizzled or linear (with a row pitch), straight
  to the tiles of `wl_xbox_gx_format`: A8R8G8B8/X8R8G8B8 to RGBA8, R5G6B5 to RGB565, A1R5G5B5 and
  A4R4G4B4 to RGB5A3 (re-packed bit for bit, with no 8-bit round trip), L8/A8/AL8 to I8 (the byte is
  kept), A8L8 to IA8, P8 to C8. `wl_xbox_palette_to_tlut` turns the P8 palette (D3DCOLOR entries)
  into a TLUT of any `WlGxcTlutFormat`.
- **DXT to CMPR:** `wl_xbox_dxt_to_cmpr` is a lossless re-ordering: endpoints big-endian, each
  index byte's four 2-bit codes reversed (S3TC puts texel 0 in the low bits, CMPR in the high
  bits), four blocks to an 8x8 tile. DXT1 blocks keep their meaning. A DXT3 or DXT5 block is always
  four-colour mode, which CMPR is only when c0 > c1, so where c0 < c1 the endpoints are swapped and
  the indices XORed with 0x55 (0<->1, 2<->3), and where c0 == c1 every index becomes 0.
- **DXT alpha:** `wl_xbox_dxt_alpha_i4` makes DXT3/DXT5 alpha an I4 texture (top nibble; exact for
  DXT3), the partner of the CMPR colour when the two are bound as separate textures (what the
  OpenCE-Wii port does). `wl_xbox_dxt_alpha_block` is one block's 16 alphas.
- **DXT to a colour format:** `wl_xbox_dxt_to_gx` decodes the blocks (S3TC: 2/3 : 1/3, unlike
  CMPR's 5/8 : 3/8) straight to RGBA8, RGB5A3 or RGB565 (one 4x4 block is one GX tile, so there is
  no intermediate image). `wl_xbox_dxt_decode_block` is the decoder.
- **Padding:** unlike the `gx_tex.h` encoders, which repeat the edge, these converters move data
  that already is in blocks, so the tile padding is zero bytes (the DXT blocks past the image, the
  I4 texels past it). The padding is never sampled.
- **Reference:** `xbox/tests/gpu/xbox_tex_cases.inc` holds 154 synthetic textures (every format,
  swizzled and linear with pitches, odd sizes, DXT blocks of every endpoint order) and the CRC-32 of
  what the OpenCE-Wii port's `tools/wii_gx_textures.py` makes of them. `xbox/tools/xbox_tex_reference.py
  --emit` regenerates the table; with `WL_XBOX_DUMP_DIR=DIR ./test_xbox_tex` and
  `xbox_tex_reference.py --compare DIR` the outputs are compared byte for byte.

## Pixel shaders (`psh.h`)

### GX's rules for the programs made here

Each rule below is the hardware's, cited from the RVL SDK 3.2 reference pages (`man/en_US/gx`, by page name) and the
GameCube Graphics Programmer's Guide (GPG, 2004-04-29, by section and page); the check that holds it is named.

| rule | source | how it is kept |
|---|---|---|
| 1 to 16 stages, consecutive | man GXSetNumTevStages; GPG 9.3, I-90 | `wl_tev_validate` (`WL_TEV_E_NO_STAGES`); the translation makes only the writes something reads (`liveness_compute`), so a long program spends the 16 on what is drawn |
| four registers a stage writes (PREV, REG0..REG2), four konst colours | man GXSetTevColorOp, GXSetTevKColor | `WlTevRegPool`; a mapping or product that needs a register of its own takes one of the three; the final combiner's A (1 - x) with C 0 is TEV's (1 - c) a (GX.pdf 9.5, p94: c an input of the lerp), no register for 1 - x |
| the last stage writes PREV, colour and alpha (the pixel is the last stage's result) | man GXSetTevColorOp, GXSetTevAlphaOp, GXSetNumTevStages; GPG 9.5-9.6, I-93/I-96 | `WL_TEV_E_LAST_NOT_PREV`: a program that does not is refused; `half_tidy` leaves an idle half passing PREV |
| inputs a, b and c are 8 bits: a register's signed value is truncated, not clamped; d and the result are signed 10 bits unless clamped | man GXSetTevColorIn, GXSetTevAlphaIn; GPG 9.5-9.7, I-92..I-97, Table 11 | unclamped results (the signed dot products) are read only as d; `wl_tev_eval` wraps a, b and c as GX does |
| bias and scale only with ADD and SUB; a compare takes neither | man GXSetTevColorOp, GXSetTevAlphaOp; GPG 15.3.5, I-158 | `WL_TEV_E_BIAS_SCALE` |
| one konst selection for the colour and one for the alpha of a stage; konst registers 8 bits, read only | man GXSetTevKColorSel, GXSetTevKAlphaSel, GXSetTevKColor; GPG 15.3.7, I-159/160 | one `kcsel`/`kasel` a stage; a constant beyond the four registers stands in (below) |
| one colour channel a stage; a stage reads only coordinates and channels generated | man GXSetTevOrder; GPG 9.6, I-96, 9.11, I-100 | one `channel` a stage; `wl_gx_check_draw` in checked builds |
| a coordinate goes to maps of one size only | man GXSetTevOrder; GPG 9.11, I-100 | a separate alpha map has its colour map's size |
| PREV is not preloaded (GXSetTevColor takes REG0..REG2) | man GXSetTevColor | `WL_TEV_E_PRELOAD` |
| swap tables and konst selections share GX's KSEL registers | the SDK's GXTev.c; GPG 15.3.6, I-159 | written through libogc's one shadow of them (`tev_wii.c`) |
| alpha compare needs Z after texturing | man GXSetAlphaCompare, GXSetZCompLoc; GPG 9.9, I-99 | `nv2a_gx.c`: Z early only without the alpha test |
| destination alpha blending needs the RGBA6 EFB | man GXSetBlendMode, GXSetAlphaUpdate | the EFB is RGBA6 unless `noefbalpha` |
| no MIN or MAX blending: blend (factors, each product rounded, clamped at 255), logic op, or subtract (destination minus source, clamped at 0, no factors); the NV2A's MAX reads no factors (XDK 3911 D3DBLENDOP_MAX) | GX.pdf 11.3.1 p124 (Equations 11-1, 11-2), man GXSetBlendMode; XDK 3911 D3DBLENDOP | MAX in two passes a primitive, GX's subtraction (no depth writes) then its addition with factors of one: clamp0(d - s) + s = max(s, d), exact in 8 bits, within a step at RGBA6 (`wl_nv2a_gx_blend_max_pass`, `nv2a_gx.c` `blend_max_draw`; `test_xbox_nv2a_blend`'s reference model, `test_xbox_nv2a_pixels`); MIN as s d, approximated (the blender cannot invert the source); switches `minmaxold`, `maxwhole` |

How to check a change here: `test_xbox_psh` (random programs against the combiners, field digests on every target),
`test_platform_tev` (the validator), and a capture replayed with `--psh-dump N` and `--fifo-check`. Indirect stages are
planned (`WlXboxPshProgram.indirect`) but GX is left with every stage direct.

### The translation

`wl_xbox_psh_translate` takes the combiners as the words of the Xbox's pixel shader render states,
in their order (`WL_XBOX_PSH_ALPHA_INPUTS0` .. `WL_XBOX_PSH_COMBINER_COUNT`, 57 words), and what
the device knows of the textures (`WlXboxPshTextures`: which stages sample one, which hold colour
or alpha only, cube maps sampled as sphere maps, bumped lookups, the fog and its colour, D0's alpha
from a texture), and makes a `WlXboxPshProgram`: the TEV program (`WlTevProgram`), the texture
coordinates and colour channels its stages read, each stage's part in a bumped lookup through GX's
indirect unit, and what the device must put in the vertices. `psh.c`'s comment says how: each
product a stage, registers renamed as they are written, inputs a stage cannot reach made first,
the colour and alpha halves sharing stages, dead halves taken out; signed dot products exact
through TEV's lerp, bias and scale; a half bias negate or expand negate (0.5 - x, 1 - 2x) made in
its product's stage, with no register of its own, and the alpha's reads of a colour's blue made
again where they are read (Halo's title-screen logo, all four TEV registers busy, is exact so). A
program beyond GX is refused (`reason`); one that only fits approximated says so (`approximate`,
`approximation`); of the attempts the translation makes, the first exact one is kept. A colour
output's blue copied to its alpha (Direct3D's dp3 to rgba) becomes an alpha portion reading that
blue right after its stage (in the next stage's idle alpha half, or a stage inserted, eight at
most). The mux is the NV2A's step: CD where r0's alpha is 128/255 or more, through two of TEV's
compares (three without a konst for 127/255; a blend, approximated, where they do not fit); by the
alpha's low bit (MUX_LSB) it is the top bit's, approximated, but for a constant. Where a program's
constants outrun the four konst registers (and the TEV registers preloaded with others), one within
3/255 of 0 or 1 in every channel is read as 0 or 1, and any other takes the nearest konst's value.
Where no attempt is exact, the attempts are made again with a colour that is a product of values the
same in every channel made in an alpha register, for a program whose colour registers run out.

The fixed places the device and the translation agree on: the fog ramp is map 7 at texture
coordinate 4 (`WL_XBOX_PSH_FOG_*`); a bumped lookup's offset reads the bump map as map 5, its terms
at coordinates 1 and 2 (`WL_XBOX_PSH_BUMP_*`); D0's alpha from a texture is read at coordinate 5.

A caller can make programs by hand for combiners it recognizes (`WlXboxPshRecipe`, tried before the
translation): where the exact program needs more than the general translation can see, such as a
dot product of a register, which no TEV swap reaches: the translation makes it the register times
the other value where only the colour reads it (a luminance the colour itself), else takes it as 1. Its
`vertices` values from `WL_XBOX_PSH_VERTICES_RECIPE` up are the caller's own.
`wl_xbox_psh_apply` writes a program to GX.

`wl_xbox_psh_unbias` (`psh_bias.h`) writes a program whose colour registers go below 0 in between
and come back to [0, 1] (Halo's blur of the screen: the mean of four half-biased taps, the half put
back) as one without, for the translation's clamped registers: each register followed as an
unsigned value plus an offset (half biases, the constant 1/2, signed reads, halving and biased
outputs move the offset), the program written with the values alone where every read of a true
value finds the offset 0. The GX backend runs it before the cache; it leaves any other program as
it is.

## The programs kept (`psh_cache.h`)

A translation is long, and a game may set its programs' constants for every object.
`WlXboxPshCache` (the caller's, static: it is large) keeps each program by its structure: the
combiners, the textures and each constant's signature (which channels are 0, 255 or equal, which
constants are equal). A structure whose program changes with its constants only in the konst and
preloaded register values that hold them (found by translating it again with other constants of
the same signatures) is generic: other constants are written into its program in place, and its first change and one in 32
after are translated anew and compared. `wl_xbox_psh_cache_counts` says what it did.
`extra` is a word of the caller's kept in the key (its texture modes, say).

## Vertex programs (`vsh.h`, `vsh_native.h`)

`wl_xbox_vsh_compile` decodes a program's instructions (four words each, as the Xbox's Direct3D
takes a vertex shader's function after its header word); `wl_xbox_vsh_run` runs it for a vertex
(the MAC and ILU units, r12 the position read back, a0's relative constants clamped to the 192),
leaving the screen-space position, the clip-space position before the conversion
(`clip_captured`), the colours, texture coordinates, fog and point size. `wl_xbox_vsh_run_live`
computes only the outputs a draw reads (`WL_XBOX_VSH_LIVE_*`), the same bits.

The interpreter does no decoding as it runs: compile resolves each instruction once into a step
(`WlXboxVshStep`: each operand's register file, index, swizzle and sign, the registers and masks
each unit writes, the output written) and finds, backwards from the end, the outputs each one's
results reach (`wl_xbox_vsh_live_needs`, which the compiled functions skip by too). A run skips the
steps that reach no output the draw reads. `wl_xbox_vsh_run_batch` runs many vertices, 16 at a
time (`WL_XBOX_VSH_BATCH`, the registers in the caller's `WlXboxVshWork`), an instruction at a time
for all of them: a constant operand is made once for the batch, a temporary or input read in place
(swizzled or negated ones gathered first), each result written with its mask for every vertex.
Each vertex gets the same operations in the same order as a run of the program for it alone, so the
bits are the same (`test_xbox_vsh_batch.c` holds the plain interpreter and checks the batch against
it on random programs). `wl_xbox_vsh_inputs_read` says which input registers the steps a draw runs
read: the GX backend fetches only those.

The analysis (`wl_xbox_vsh_analyze`, `_uniform`, `_constants`) walks a program with sets of input
registers in place of numbers: each output component's inputs, whether it is an affine function of
them (then GX's matrices can compute it), whether it reads a constant (one that does not is the
same whatever the draw's constants, so a static vertex buffer's can be kept), the constants read.

`xbox/tools/xbox_vsh_codegen.c`, a host tool, compiles a file of programs (the game's microcode, as C
text) to C: a function for each that does what the interpreter does, its operands fixed, for the
outputs a draw reads (with its loop over a batch of vertices, so a call's entry and exit are paid once
for them; in a skinned program's, a vertex whose node indices and weights are the bits of the vertex
before's takes the blended matrices and a0 that vertex made instead of making them again: the same
results); and with `--colors-positions` (the tests'), one for its colours alone and, for a
program whose position reads constants by a0 and is converted to the screen (a skinned model's),
one for four positions at once: nothing else calls them (`wl_xbox_vsh_run_colors`,
`wl_xbox_vsh_run_positions`), so a title's table has NULL for them and its program no code. It writes
a table of `WlXboxVshNative`, which the program hands to `wl_xbox_vsh_compile`; a program found in
it by its words' hash (`wl_xbox_vsh_hash`), count and second hash (`wl_xbox_vsh_check`) runs as its
function. The table's name is the tool's
third argument (`xbox_vsh_natives` by default). `--accessor name` also writes a function that gives
the table and its count; `--if-exists` takes a missing file as no programs (an empty table).

On the Wii (`WL_XBOX_VSH_PS`, vsh_native.h; `WL_XBOX_VSH_NO_PS` turns it off) the functions use the
Gekko's paired singles where that takes fewer instructions: the dot products, a run of them that
share an operand (a vertex by a matrix's rows: that operand's pairs made once), and the multiplies
and adds that read a constant or input row whole or broadcast a component. Each is one asm statement
whose pairs never leave it (floats in and out), beside the plain C every other machine compiles. The
fused multiply-adds and the pairs' order of adding change the last bits, so the Wii's functions match
the interpreter within a tolerance (`xbox/tests/gpu/suite_vsh_ps.c`, in the console runner; on the host
the same code emulated in C by `xbox/tests/gpu/vsh_ps_emulate.py`), and the host's and ppc-be's, the
plain C, to the bit. Halo's three busiest programs run 8 to 18% fewer instructions a vertex. A skinned
fused form whose registers run out with its blended matrices kept in them from one vertex to the next
keeps them in memory instead (stored where they are made, loaded at each vertex), and only when that
does not fit either makes them at each vertex (`--spill`: in memory always, the tests'). A fused
loop reads the inputs its prologue makes (packed normals, shorts, bytes, a D3DCOLOR) from their
registers, not stored and loaded back (`--no-forward`: as before, for a comparison); the components
an array does not give are constants. Its forms also take a projective stage GX divides at each pixel
(`G`, `H` linear: (s, t, q) sent first after the position, as `vertices_pack` sends it), shorts as
they are (`SK.n`), and arrays of one stride (`I` after the channels: the element's offset made once;
a draw of such arrays runs a form without `I` when it has none with it, and a file that lists a form
and its `I` twin gets the twin alone, so that an older generator still writes the form).

**gen12** (the batch functions, `xbox/tools/xbox_vsh_pairs.c`) cuts the Wii's batch functions'
instructions a vertex and keeps every value's operations and their order, so each output is the same bits
(`xbox/tests/gpu/suite_vsh_gen12.c`, on the console as "WLT SUITE vsh_gen12" and emulated on the host:
every byte of a batch's outputs against the code `--no-gen12` writes). A product the NV2A's 0 * x = 0
rule marks takes four instructions more (a ps_abs, a ps_sel, a ps_nabs and a ps_sel of the tested factor);
where that factor is a constant read at a fixed index the batch is written twice, the loop without those
tests taken when the constants' lanes they read are not +-0 (a C test before the asm), the loop as before
otherwise. The rows a program reads by a0 between two ARLs (a skinned model's c[a0 + 60] to c[a0 + 62])
are found by one range test with %[ra] the first row's address, not a test and an address a row (out of
the 192 each row as the range rule reads it, copied to the slot). RSQ's rule word is tested once a
batch into CR bit 31 (the blocks' bits 4 to 30), RCC's bounds are loaded on the path that compares them
(two loads, not four), and the words 0, 1 and 1.0f the defaults and clip_captured store are held in
GPRs from before the loop. Halo's (2026-11-05, instructions a vertex, every output live): bd61d04d
282 to 230, cfc6f3a4 290 to 265, 701f86dc 348 to 315, 88a645a2 492 to 378, 10c30c53 174 to 168,
6c936ba4 127 to 120; all its programs 8.5% fewer.
`--no-gen12` gives the code before it byte for byte (a title: `-DWL_XBOX_VSH_CODEGEN_FLAGS=--no-gen12`);
`--gen12-parts <mask>` keeps some parts alone (1 the zero tests, 2 the rows, 4 the rule, 8 RCC's bounds,
16 the words). `--batch-spill` (not by default) writes a batch whose registers run out with its prefix kept
in them as a fused form's is written (the prefix in the slot, else made at each vertex), not as the C of
an instruction at a time: Halo's 8f831b43 then runs about 550 instructions a vertex, but its paired
singles round as every other batch's do, not as that C's, so its bits are not the same.

```sh
xbox_vsh_codegen [--if-exists] [--accessor name] [--colors-positions] [--no-pairs] [--spill] [--no-forward] [--no-gen12] [--gen12-parts mask] [--batch-spill] [--fused forms.txt] microcode.inc programs.c [table]
```

A recompiled title gets this without writing anything: the runtime appends each program it draws
with that is not compiled in to `<hard disk folder>/vsh_programs.inc` (xbox/runtime), and
`wl_add_xbox_title` compiles that list at build time when the title config names it
(`"vertex_programs": "hdd/vsh_programs.inc"`). Play the title once on the host, build again (for
the Wii too), and its programs run as functions. The list and the C are made from the game's
code: they stay in the title's folders, never in WiiLibs.

**The forms file** (`--fused forms.txt`; a title's `vsh_forms.txt`, which `wl_add_xbox_title` passes when
the title's build sets `WL_XBOX_VSH_FORMS`) lists the fused forms to compile, a line a form: the program's
hash (hex), then the form as `wl_xbox_vsh_fused_text` writes it (`vsh.h`): `<live, hex> <p, o, x or w>
<colours> <channels>[L][I] <stages> <formats>`; a line starting `#` is a comment. `xbox_nv2a_replay
--fused-forms <capture>` prints the forms a capture's draws could run, the most vertices first, in this
format. It prints the base forms only: a draw asks for a twin that GX's transform unit takes part of only
when its program has that twin compiled in (`world_xf_plan` and `texgen_xf_plan` look it up before they
take the draw), so a build without the twins never names them. **A new program's twins are added by hand**:

- **"w"** (a skinned program, whose clip-space position is made from a blended world position:
  `wl_xbox_vsh_world_position`): its "p" line with `w` for `p` and the position's bit (1,
  `WL_XBOX_VSH_LIVE_POSITION`) cleared from live, `1e7 p 2 3 0P,1P,2P,3S ...` giving
  `1e6 w 2 3 0P,1P,2P,3S ...`, for each of its lines (`L`, `I`, `U` stages and all). Without it the draw
  runs its "p" form, the clip position the processor's (`noworldxf`'s way).
- **"M"** (each form a stage of which GX can make from one input register: `wl_xbox_vsh_texgen_source`):
  those stages written `<n>M` and their bits (`WL_XBOX_VSH_LIVE_T0 << n`: 0x20, 0x40, 0x80, 0x100)
  cleared from live, `1e7 p 2 3 0P,1P,2P,3S` giving `107 p 2 3 0M,1M,2M,3S`, for its "p", "w" and "x"
  lines alike (`1e6 w` giving `106 w`); a sphere map's stage (`S`, `U`) stays. Without it the coordinates
  are the processor's (`noxftexgen`'s way; an "x" form's, `noxtexgen`'s).

The twins multiply: a skinned program with lit, interleaved and sphere-by-GX forms has 32 lines (`p` and `w`,
plain and `M`, each of `""`, `L`, `I`, `LI`, each with `S` or `U`). A twin no draw takes costs code size
alone; a missing one costs the draws that would have taken it the processor's work, with nothing drawn
differently, so the capture bench's `vertices made by fused batches` (a Wii build's replay of a capture:
the host and ppc-be fuse none) or a profile is how a missing twin shows.

**The console's arithmetic made again on the host.** The native check compares two of the console's paths on one
floating-point unit. The switch file `fptrace` (`WL_XB_FPTRACE=<every>[,<MB>[,<per frame>]]`; `nv2a_fptrace.h`) records a
sample of the real calls (the vertex programs compiled and interpreted, the fused batches with the array bytes they
fetched and GQR6/7, the colour and position words) with everything they read, to `logs/fptrace-NN-PPP.bin`;
`xbox/tools/fptrace_check.py build` links `xbox_fptrace_check` with the title's programs emulated as the Wii runs
them (`vsh_ps_emulate.py`), and `check` runs every call again and counts each component the same bits or how many
ulps apart, by routine. Its companion `fpselftest` (`xbox/runtime/fpselftest.h`) tests the instructions themselves
against the host's exact expectations, at the boot and on the GPU's thread.

**Proving the compiled programs where they run.** The switch file `nativecheck` (`WL_XB_NATIVECHECK=<n>` on
the host and in the replay; `vsh.h`, `wl_xbox_vsh_native_check`) runs one call in 64 of a compiled function
again on the interpreter (its first, middle and last vertex, every output the call made), so the Wii's paired
singles are checked on the Gekko itself: a NaN or an infinity on one side alone, or a difference beyond 2^-10
of the larger (a screen place by its clip-space position's tolerance over w), counted by kind and program, the
first cases logged with their inputs (the first two with the 192 constants). The fused forms are not run again
there (the geometry check compares their words with the general way's). A title's natives emulated on the
host (`vsh_ps_emulate.py` over the title's `vsh_natives.c`, linked into `xbox_nv2a_replay` through its weak
`wl_xb_title_vsh_natives`) give the same check, and the replay's pictures, for the Wii's code on a capture.

## Tests

`xbox/tests/gpu/`: random combiner programs translated and simulated as TEV against the combiners
evaluated directly (none differs; a digest of every program, the same on ppc-be), recipes, fog,
bumped lookups; the cache against fresh translations, byte for byte; synthetic vertex programs
(`vsh_programs.py` assembles `vsh_programs.inc`) interpreted exactly, analysed, and compiled by
the tool at build time (under qemu on ppc-be) against the interpreter, bit for bit, and their
paired-single code (emulated; on the console, run) within a tolerance; the batch
interpreter against the plain one on random programs and live sets.

The OpenCE-Wii port (Halo) checks the translation further with the game's own programs.

## The NV2A as a device (`nv2a.h`)

A recompiled title keeps its own Direct3D (Halo's is D3D8 1.0.3925, statically linked), which writes
NV2A push buffers into contiguous guest RAM and kicks them by writing a channel's DMA_PUT through
MMIO. `WlNv2a` is the device behind that MMIO window:

```c
WlNv2a *wl_nv2a_create(const WlNv2aConfig *cfg);   // {phys_ptr, user, backend, [ram_bytes, time_ns]}
uint32_t wl_nv2a_mmio_read(WlNv2a *, uint32_t offset, unsigned size);   // offset from 0xFD000000
void     wl_nv2a_mmio_write(WlNv2a *, uint32_t offset, uint32_t value, unsigned size);
void     wl_nv2a_vblank(WlNv2a *);                   // the host's retrace
bool     wl_nv2a_irq_pending(const WlNv2a *);        // then the runtime runs the title's ISR
```

`phys_ptr(user, phys, bytes)` gives the host address of guest-physical bytes (little-endian,
contiguous for the length asked; `EA(0x80000000 | phys)` in the runtime), and every read the model
and its backends make of guest memory goes through it (`wl_nv2a_phys`). Pure C11, one thread at a
time (the guest lock); backend callbacks run inside the MMIO write that kicked the push buffer.

- **Registers** answer as an idle GPU's: the FIFO's caches empty (CACHE1_STATUS, RUNOUT_STATUS),
  PGRAPH not busy (STATUS 0), the write-combining flush done at once (PFB 0x100410's bit 16 reads
  clear), PTIMER counting (the configuration's clock, or a microsecond a read), the RAM's size in
  PFB_CSTATUS, the interrupt status registers (PMC, PFIFO, PGRAPH, PCRTC, PTIMER) showing what was
  raised and cleared by writing ones, PMC_INTR_0 their enabled sum. A write of PCRTC_START is the
  flip. Any other register reads back what was written. Instance memory (PRAMIN, 0x700000) is the
  device's own megabyte, made in 64 KiB pages as it is written (xemu keeps it apart from RAM too).
- **The pusher.** A write of DMA_PUT (0x800040 + chid * 0x10000) runs the channel's push buffer from
  GET to PUT before it returns, then GET = PUT: method headers increasing and non-increasing, old
  and new jumps, one level of call and return (envytools' "PFIFO DMA pusher"); a header's words may
  span kicks. Direct3D's start-up handshake works as on the hardware: GET starts at 0, a jump at
  physical 0 takes it to the push buffer, and GET is then PUT. Headers to the 3D object and their
  runs go to the state tracker in one loop (`wl_nv2a_kelvin_push`, up to a jump, a call, another
  object's or the puller's method, or a method that stops the channel; the rest of a run cut at PUT
  through `wl_nv2a_kelvin_methods`): a method that only keeps its value is stored and marks its group
  dirty from a table, the program and constant windows are written without a call, and a run of
  ARRAY_ELEMENT16/32 indices goes straight into the batch, each word what the puller would make of it.
- **The puller** binds objects to subchannels by handle (RAMHT, searched whole), handles its own
  methods (the reference counter, NV1A semaphores: an acquire whose value is not there is counted
  and passed, as a synchronous GPU has nothing to wait for), looks up the handles of methods
  0x180-0x1FC and hands the 3D class's methods to the state tracker (other classes are logged once).
- **Semaphores, notifiers, reports** are written into guest memory: the 3D class's back-end
  semaphore release (0x1D6C/0x1D70, Direct3D's fences), NOTIFY's notifier (and PGRAPH's NOTIFY
  interrupt for a NOTIFY of 1), GET_REPORT's pixel count (what the backend says it drew while
  counting: the GX backend estimates the area).
- **Traps.** NO_OPERATION with a parameter raises PGRAPH's ERROR interrupt with the method and data
  in TRAPPED_ADDR/DATA, as nxdk's pbkit uses it for callbacks; with the interrupt enabled the channel
  stops after it, as the GPU stalls, and goes on once the ISR clears it.

The numbers (`nv2a_regs.h`) are WiiLibs' names for facts each cited to a public source (envytools'
docs and rnndb, nxdk's pbkit, nouveau) and checked against the Xbox SDK 3911's own table of the Kelvin
class (the debug Direct3D library's field table: every offset agrees, and the fields named have its bit
positions); `xbox/tests/gpu/test_xbox_nv2a_regs.c` compares them by name with another table when one is
checked out beside WiiLibs (test-only: read as text, nothing kept).

## The 3D state and draws (`nv2a_kelvin.h`)

`WlNv2aKelvin` is every method's last word (`raw[method / 4]`, read with `wl_nv2a_k`), the vertex
program's 136 slots and 192 constants loaded through their windows (the slot moving on after the
fourth word), SET_VIEWPORT_SCALE/OFFSET also written into c[58]/c[59] (Direct3D's c[-38]/c[-37],
which its programs' epilogue reads), the context DMAs resolved, and the sixteen attributes' current
values. Helpers decode it: the surface (`wl_nv2a_surface`: addresses, clip, formats, samples, depth
range), the combiners as psh's 57 words (`wl_nv2a_psh_words`), the program from
SET_TRANSFORM_PROGRAM_START to its end bit.

A begin/end becomes draws (`WlNv2aDraw`): DRAW_ARRAYS' ranges and ARRAY_ELEMENT16/32's indices into
the vertex arrays (offset bit 31 selecting DMA B, stride bits 31:8), INLINE_ARRAY's words (the enabled
attributes in order, each at a multiple of its component's size), or immediate vertices
(SET_VERTEX3F/4F/4S, SET_VERTEX_DATA2F/2S/4UB/4S/4F: a write of attribute 0's last component completes
a vertex). `wl_nv2a_draw_fetch` gives a vertex as the program's sixteen input registers, every
array format decoded (D3DCOLOR's B, G, R, A to r, g, b, a; normalized and plain shorts; floats and
FLOAT2H; bytes; the 11:11:10 normal), a disabled attribute its current value. A backend decides a
draw's fetch once (`wl_nv2a_fetch_plan`: the attributes a program reads, each with its address,
stride and decoder) and fetches a batch of vertices an attribute at a time (`wl_nv2a_fetch_vertices`;
bytes and the packed normal's fields through tables of the same values), to the bit what
`wl_nv2a_draw_fetch` gives. A long batch is handed over in parts of whole primitives (a strip's parts
even, so its winding holds).

## The NV2A's rules (by the Xbox SDK 3911, Halo's)

What the model and its backends must honour, each with where the SDK states it (the help, XboxSDK.chm, by
page title; the headers by name) and how WiiLibs meets it. Halo's state is counted over the three play
captures (3800 draws): a rule Halo does not exercise is marked so.

| Rule | SDK | WiiLibs | Halo |
|---|---|---|---|
| Vertex attribute types: D3DCOLOR (bytes B, G, R, A), normalized shorts to [-1, 1], packed 11:11:10 normals, packed bytes to [0, 1], plain shorts, floats, FLOAT2H (x, y, 0, w) | D3D8Types.h D3DVSDT_*; "D3DVSD_REG" | `wl_nv2a_attrib_decode`, the fetch rows (`_kelvin` test: every format) | all |
| An immediate colour's byte 0 is x (SetVertexDataColor swaps R and B into 4UB) | D3D8.h SetVertexDataColor; d3d8.lib | `bytes4` | yes |
| The combiners' words are the pixel shader definition's, in its order | D3D8Types.h D3DPIXELSHADERDEF, PS_* | `wl_nv2a_psh_words` | all |
| Texture format word, filter, address, control, pitch, rectangle, palette fields | D3D's Kelvin table; "Xbox Texture Formats" | `wl_nv2a_texture`; `nv2a_regs.h` | all |
| Linear textures take texel coordinates; swizzled and compressed ones normalized | "Texture Addressing Modes"; "Xbox Texture Formats" | `wl_nv2a_texcoord` | yes |
| Alpha kill: a stage that fetches a texel with zero alpha discards the fragment | "Alphakill"; D3D8Types.h D3DTEXTUREALPHAKILL (TEXTURE_CONTROL0 bit 2) | decoded (`wl_nv2a_alpha_kill_stages`); drawn by `alpha_kill_apply`: TEV stages after the program's make a killed fragment's alpha 0 (the texel read again, GX.pdf 9.5.1 p95's A8 compare) and a kept one's above 0 (one step off where it was 0), GX's alpha compare (GX.pdf 9.11 p103) discards it, the depth compared after texturing; an alpha test that passes 0 keeps the test alone (approximated); `alphakillold` | 18 draws (the HUD's ammo bar: its dark boxes gone) |
| The bump-env matrix registers hold 00, 01, 11, 10 | D3D's Kelvin table; D3DTSS order | `wl_nv2a_bump_env` decodes it; BUMPENVMAP (modes 06, 07) not drawn: GX's indirect unit would hold the matrix (GX.pdf ch. 11, man GXSetIndTexMtx), and `wl/platform` has no indirect stages yet | no BUMPENVMAP in the captures (dot-product chains only) |
| Primitives outside the depth window are culled (3911 sets ZMIN_MAX_CONTROL to cull, CLIP 0 .. 2^24 - 1) | D3D's Kelvin table (ZMIN_MAX_CONTROL fields); 3911's start-up state | decoded (`wl_nv2a_depth_window`); `depth_window_culls`: a window whose top is the depth buffer's largest value puts GX's depth 1, where GX clips (man GXSetViewport: depth 0 to 1), 32 depth steps past the far plane (`DEPTH_SCALE_WINDOW`, every draw's scale); the near side is GX's own; a 16-bit buffer's top beyond it culls nothing; `depthwindowold` | every draw |
| A stage's LOD bias, signed 1/256ths of a level (Halo's -0.6 is -153) | D3DTSS_MIPMAPLODBIAS; D3D's Kelvin table (TEXTURE_FILTER 12:0) | `lod_bias` into the GX texture object's bias, -4.0 to 3.99 (man GXInitTexObjLODBias); `lodbiasold` | 2 draws (a one-level texture: no effect) |
| An input mapping (XDK 3911 "PSRGBInputs and PSAlphaInputs"): unsigned identity max(0, x), unsigned invert 1 - max(0, x), expand normal 2 max(0, x) - 1, expand negate 1 - 2 max(0, x), half bias normal max(0, x) - 1/2, half bias negate 1/2 - max(0, x), signed identity x, signed negate -x; the products and their sum signed | XDK 3911 "PSRGBInputs and PSAlphaInputs", "PSRGBOutputs and PSAlphaOutputs" | a product alone exact for all eight under every output mapping (`each_mapping_is_the_nv2a_formula`): an expand or half bias normal in a register (TEV's bias -1/2, scale 2: GX.pdf 9.5 p94), a negated one in its product's stage (`emit_negated_product`), signed negation a subtraction; none where its write is unread (`liveness_compute`); in a sum a signed product is still clamped at 0 before it is added (232 of the test's 432 sums differ: TEV's a, b, c are 8-bit unsigned, d 10-bit signed, GX.pdf 9.5 p94, so the first product would go unclamped into the sum's d); `negmapold` | Halo's model program (stage 0, both halves); a30's terrain (the final combiner) |
| The products, sums and registers signed (-1 to 1, each output clamped there), MUX_LSB the low bit of r0's alpha | XDK 3911 "PSRGBInputs and PSAlphaInputs", "PSRGBOutputs and PSAlphaOutputs", "PSCombinerCount" | where a value below 0 shows (a signed mapping or register in a sum, a product of two signed values, a write read signed later: `portion_needs_signed`), the portion is a sum of TEV products times powers of two added in one register through d unclamped, the powers its stages' scales (`signed_portion`): TEV's registers are signed 10-bit and each stage chooses its clamp (GX.pdf 9.5 p94-95), its a, b, c a register's low 8 bits and d the whole (9.6 p96, 9.7 p97), so a register below 0 is read whole through d or as clamp(x) + clamp(x + 1) - 1; 2x - 1 as x - (1 - x) (no 128/255 bias); MUX_LSB by h = a/2, (a - h) - h compared with 0 (9.5.1 p95: `mux_low_bit`); a program the signed attempts cannot make exactly is the clamping one, flagged approximate | `test_psh_oracle` (85 of the 92 cases its XDK model found wrong now agree; left: signed dot products read signed, 5 of precision), `test_xbox_psh` under `signedold` field for field as before | `signedold` |
| A dot product of signed values: the sum over the channels of each channel's product, -3..3 before its output mapping | XDK 3911 "PSRGBOutputs and PSAlphaOutputs" (PS_COMBINEROUTPUT_AB_DOT_PRODUCT) | each channel broadcast through a swap or a konst selection (GX.pdf 9.5.1 p95), its term 2(x - 1/2)(y - 1/2) a lerp less 1/2; TEV's 1/2 is 128/255 (9.5 p94), so the terms alternate d + lerp - 1/2 with d - lerp' + 1/2 and the half steps cancel (`signed_dot_stages`); one read signed later is left whole, unclamped, in its register and read through d (9.6 p96: `emit_signed_dot_raw`, `signed_portion`) | `test_psh_oracle` (dot/signed-visible agrees; the bx2 dots 4 steps, were 5-6; dot/both needs more than 16 stages) | `dotbiasold`, `sdotold` |
| A dot product of a register's colour: the sum of its channels' products; each channel of a register what the stages before made of that channel of their inputs (each combiner works channel by channel) | XDK 3911 "PSRGBOutputs and PSAlphaOutputs" (PS_COMBINEROUTPUT_AB_DOT_PRODUCT), "PSRGBInputs and PSAlphaInputs" (the unsigned mappings read max(0, x)) | TEV's swaps and konst selections reach a texture's, a colour's and a constant's channels, a register's not (GX.pdf 9.5.1 p95, 9.6 p96): the register kept as a polynomial of its inputs, its channels made again in the alpha half (each through swap tables 1-3 or K_R/K_G/K_B), summed in one alpha register through d (Horner's rule for the coefficients), clamped at the end; where a clamp acts on the way (a range from the corners of its inputs'), made as before (`register_dot`) | `test_psh_oracle` (rdot/*: Halo's, a luminance, a grey, an alpha in the chain agree, were 245-255 steps off) | `regdotold` |
| A bumped reflection (texture modes 0B DOT_RFLCT_DIFF, 0C DOT_RFLCT_SPEC after one or two 11 DOT_PRODUCT): N the dot products of stage 0's expanded texel with coordinates 1 to 3 (x, y, z), stage 2's cube map looked up at N, stage 3's at R = 2 N (N.E) / (N.N) - E, E the coordinates' w | XDK 3911 texm3x3pad, texm3x3tex, texm3x3vspec; D3D8Types.h PS_TEXTUREMODES_DOT_RFLCT_DIFF/SPEC; NV_texture_shader DOT_PRODUCT_DIFFUSE_CUBE_MAP, DOT_PRODUCT_REFLECT_CUBE_MAP | GX's indirect unit adds a texel's offsets times a matrix (or a coordinate's s, t: GXSetTevIndBumpST) to a coordinate (GX.pdf 10; man GXSetTevIndirect; Advanced GX 5.3, 5.5: the environment map's coordinate offset by the bump's differences), linear in the texel: N's normalization and R are not, so both are made per vertex at the flat normal (`dependent_lookups`, `dependent_vectors`): R's sphere-map coordinate for stage 3 (`WlXboxPshTextures.reflected`), the normalization cube's texel at N in colour 1 (`vertex_color`, where v1 is unread), flagged "a bumped lookup made at the flat normal" | `test_psh_oracle` (dep/*: agree, 255 steps off with deptexold) | `deptexold` |
| Every approximation named | | each `approximate()` gives a reason (psh.h `WlXboxPshApprox`, the first in `why`, all in `why_all`); the draw path adds its own (nv2a_gx.h `WL_NV2A_GX_APPROX_*`: beyond GX, blending, alpha kill) and counts each approximated draw once by its first (`approx_why`), the three most in the status line and every one in `xbox_nv2a_replay`'s summary | `test_xbox_psh`, `test_xbox_nv2a_gx` | |
| The final combiner's V1R0_SUM is clamped to [0, 1] only with CLAMP_SUM, else up to 2 (v1 and r0 each clamped first) | "PSFinalCombinerInputsEFG" | `sum_split_at`: as the lerp's B or C alone the lerp is made with r0, unclamped, and v1's term added in a second stage (TEV's a, b, c are 8-bit, d 10-bit signed: GX.pdf 9.5 p94); as A, approximated; `sumclampold` | none in the captures |
| The viewport offset holds 0.5 + 1/32: the 0.5 between Direct3D's pixel centres and the hardware's, the 1/32 a rounding to 1/16 pixel | whitepaper "Understanding the Xbox Vertex Shader Processor" (the screen-space table); xsasm's c-37 | positions sent as the viewport puts them, GX's pixel n spanning n to n + 1 (man GXSetViewport: xOrig the left edge); `g_pixel_half` 0, 0.5 with `halfpixelold` | every draw (Halo's 320.53125, 240.53125) |
| State D3D sets at start-up with no effect on what is drawn (swath width, the fixed function's specular and constants, the performance trigger) | D3D's Kelvin table | kept quietly (`known_method`) | yes |
| The 2D objects are used only by UpdateTexture (memory-to-memory copy) and CopyRects (image blit) | d3d8.lib GPUCopyMemory, GPUCopyVideoRectangle | not made: counted (`WlNv2aStats.copies_2d`) and the first logged by name | none in the captures |
| Present: full screen, one or two back buffers, the next back buffer in turn; D3D's interrupt writes PCRTC_START | "D3DPRESENT_PARAMETERS", "D3DSWAPEFFECT", "IDirect3DDevice8::Present" | a PCRTC_START write is the flip (`backend.flip`), FLIP_* methods kept | yes |

The full rule list, the census and the audit (rule, code, verdict, owner) are kept outside the repository with
the SDK's text. To check a change against the rules: replay the three captures with `--png-gx` (frames
byte-identical unless a rule says otherwise), `--survey` (alpha kill, LOD bias, stage modes, approximations
counted), and `ctest -R xbox_nv2a`.

## Backends

- **GX** (`nv2a_gx.h`, target `wl_xbox_gx`): OpenCE-Wii's Direct3D device on GX (d3d8_gx.c, CC0),
  reorganized around the NV2A's state. Vertices through the title's program on the processor, sent
  in screen space through an orthographic projection with the depth range, or, for a program that
  divides by w, as (x w, y w, -w) through a perspective projection whose depth a + b / w is fitted
  from the draw and kept by its transform: the clip-space positions the program gives four
  canonical inputs, bit for bit, which every draw of the same position and constants shares, so
  each uses the transform's fit, the same numbers, and a pass over the same geometry with an EQUAL
  or LEQUAL test passes as on the NV2A whatever was drawn between (`wl_nv2a_gx_last_projection`
  says which; the far plane moved so nothing is clipped there); indexed draws reuse the vertices
  run. A program whose position is, for the draw's constants, an affine function of v0 (an F3
  array) leaves the position to GX's transform unit: the vertex sent as fetched, the matrix (the
  viewport and samples folded in, so the eye vector is the processor's, for the same projection)
  from the program run for eight probe vertices once a draw; the probes give a linear transform's
  columns exactly, so two programs over the same geometry get the same matrix and their passes the
  same depths. A screen-space draw goes to the transform unit only with a depth the same at every
  vertex (clamped to the range, as the processor clamps each vertex's: GX would clip one beyond).
  When every other output the draw reads is affine too (a colour passed from an input,
  constant, or a directional light's dot product with one input of up to three numbers of unit length at
  every vertex, which GX lights from that input as its normal ("GX's vertex side" below): each of the colour's parts, r g b and a, the ambient plus
  the signed dot product times a scale, a light of its own, `no_xf_light` in `WlNv2aGxConfig` or the
  replay's `--no-xf-light` leaves it to the processor; counted as `xf_lit_draws`), a texture coordinate from one input of two components or from the position, no fog,
  no sphere map, a projected stage's q 1), the program is not run at all: the coordinates come from
  the transform unit's generators. Not to the bit (`no_xf` in `WlNv2aGxConfig` keeps every vertex on
  the processor; the runtime's `noxf` file). A skinned model's program (its position blended by bones, so made by the processor) whose d0 is an ambient plus directional lights' clamped dot products with a normal it makes (`wl_xbox_vsh_light_shape`; a back term the light the other way) has that d0 lit by GX where it has the draw's lit fused form (`L` in a forms list): the form sends the normal after the position and leaves d0's r, g and b unmade (`no_xf_skin`, the runtime's `noxfskin` file, the replay's `--no-xf-skin`; counted as `skin_lit_draws`). A draw whose position is the transform unit's (the program run for its other outputs) has its fused form too (`x` in a forms list, `WL_XBOX_VSH_FUSED_XF`): the form sends v0 as fetched and leaves the program's position unmade, the words those of the general way (`no_fused_xf`, the runtime's `nofusedxf` file, the replay's `--no-fused-xf`). A sphere map's coordinates (a cube map drawn as its sphere map) are the transform unit's: the processor sends the direction of unit length as a projected coordinate's three numbers, after a lit form's normal, and GX's generator makes the disc's coordinates (`texcoords_sphere`, `wl/platform/gx_direct.h`), for a program with a fused form that does so (`U` in a forms list) or none at all (the general way too); two at most, never beside projected coordinates (the runtime's `nospherexf` file, `WL_XB_NOSPHEREXF` on the host and for the replay). A projective stage's coordinate is divided by its q at
  the vertex while q is the same at every vertex of the draw's first batch; one whose q varies there
  (a projected shadow, a flashlight) is sent as (s, t, q) for GX to divide at each pixel, as the
  NV2A does (up to three a draw, as GX's normal, binormal and tangent through 3x4 generators;
  counted as `projected_draws`). So is a light's falloff cube made its lit face (the texture
  cache's `spots`, which the backend turns on): ((sc + ma) / 2, (tc + ma) / 2, ma) for its face,
  where `wl_nv2a_spot_coordinates` divides at the vertex. The combiners through psh's cache (with a title's `WlXboxPshRecipe`), the fog psh's ramp, a
  program beyond GX texture 0 times colour. Blending, depth, alpha test and colour masks on GX
  (a constant factor ONE or ZERO by SET_BLEND_COLOR, exact where that is 1 or 0; MAX exactly in two GX
  passes a primitive, `blend_max_draw`; MIN as s d and src - dst as s (1 - d): approximated and counted); culling by the NV2A's rule on
  the screen winding (`wl_nv2a_cull`: SET_FRONT_FACE's CW is clockwise as the screen shows it, so
  Direct3D's D3DCULL_CCW keeps a quad wound clockwise on the screen; GX's sense measured once at
  start); the stencil, which GX has not, as depth layers (`nv2a_stencil.h`, "The stencil" below:
  each draw counted by what GX makes of its test: `stencil_exact`, `_noop`, `_never` and `stencil_ignored`,
  only those it has no form of; one that writes only the stencil, and is no occlusion query, is skipped:
  `stencil_skipped`). The
  EFB is the back buffer; another surface (a multisampled one among them, or one at the back
  buffer's depth buffer, whose memory Halo's screen blur borrows) takes it through
  `wl/platform/gx_target.h`, and a texture at its address then samples its image (the back buffer's
  own address, while a target has the EFB, samples its parked colour: the picture being drawn;
  the first such read under a target smaller than the screen turns on whole parks,
  `wl_gx_target_set_park_whole`: Halo reads it from a 64 by 64 target). A clear of
  some of the colour's channels (Halo under water clears the alpha alone) is a quad with GX's
  colour or alpha update alone (red, green and blue go together on GX). A texture takes a target's image only with its texel size (4 bytes for the RGBA8
  image, 2 for the RGB565) and within its size; with the runtime's write watch, a store to the
  target's memory after its image was made (the memory used again for a texture the processor
  fills) makes the guest's texels the texture's until the target is drawn again (counted as
  `targets_written`); an image read through a format without alpha (X8R8G8B8, R5G6B5) has 1 for its
  alpha, not the EFB's. Once a title
  samples a surface it showed (a displayed picture as a texture), each finished back buffer is
  copied out of the EFB into one kept frame at its address, for the next frame: one 1.2 MB image
  that moves to the address of the buffer last shown, not one per buffer (a read of an older
  picture, which only more buffers than two would make, is counted as `kept_frame_misses`) (not for a read of the
  picture being drawn, which the park serves: the back buffer is a displayed surface too, and a10's
  opening kept two 1.2 MB frames and copied one out every frame that nothing read; nor is the
  picture being drawn converted from its guest memory, which holds none, before the park is whole:
  that took 1.2 MB of the textures' arena). The frame's first
  full clear is GX's copy clear, others are quads. A frame is shown on FLIP_INCREMENT_WRITE, on a
  switch to another screen-sized surface, or when the display flips to the surface in the EFB.
- **Textures** (`nv2a_texture.h`, `nv2a_texcache.h`; the console's rules in "Textures on the Wii's GX" below): a stage's registers decoded (swizzled, linear,
  DXT, cube, P8; levels and faces) and converted into GX's formats (wl/codec's exact conversions,
  the rest decoded to RGBA8: A4R4G4B4 keeps its four bits of alpha so a glyph cache's text stays
  smooth; DXT3/5's alpha a separate I4; P8 as C8 with a TLUT; a cube map made into psh's sphere
  map, or, for a backend that reads it so (`WlNv2aTexCacheConfig.spots`), a light's falloff cube
  (one face holding the light, its edge dark) made that face, read through the direction's projection
  onto it, `wl_nv2a_spot_coordinates`, so the cone keeps its shape), kept by (address, format, size, palette) within a budget (4 MiB by default) or in an arena
  of their own (a heap over it, best fit: a texture makes room by emptying the oldest window of
  the arena wide enough for it, not every image by age; one without room even so is kept smaller,
  from its next mip level, a halved sphere map, or, past its own levels (but for DXT and P8), its
  smallest halved by a box filter, up to three levels down, and made whole again
  once textures not drawn for 60 frames give way; one with no smaller image is not tried again in
  that frame), and checked once a frame (every use once found
  rewritten): through a write watch where the caller has one (the runtime's MMU: a texture whose
  pages saw no store is as it was, its texels not read; one whose pages did is hashed, or made
  again if large), else by a hash of the guest's texels (XXH32's rounds: 32-bit multiplies). A
  capture begun inside a frame has the textures and vertex arrays checked before it read again at
  their next use. Border addressing is clamped to the edge (GX has no border colour; the colour,
  SET_TEXTURE_BORDER_COLOR, is decoded and the binds counted as `border_clamped`): Halo's border
  textures (its object shadows' targets, cleared to the border's black, light masks and a lookup
  table) have edges at or near the border colour already. A stage bound again to a texture as
  it was keeps its GX object (`texture_objects_kept`), and on the Wii a map that holds that object
  is not loaded again (`wl_gx_direct_texture`).
- **The pipeline** (`nv2a_pipeline.h`) is what the GX backend does on the processor: programs
  compiled and kept, vertices run (or the fixed function's composite matrix), the NV2A's fog modes,
  what psh is told of the textures, each stage's GX coordinates, the GX mappings of the raster state.
  Those mappings (compare functions, blending, culling) also take the values themselves
  (`wl_nv2a_gx_blend_of`, `wl_nv2a_cull_of`, Direct3D's cull modes `wl_nv2a_cull_d3d`, GX's cull mode
  of the measured winding `wl_nv2a_gx_cull`) in `nv2a_raster.c`, which needs nothing else of wl_xbox:
  an Xbox Direct3D device's render states are the NV2A's values, and OpenCE-Wii's takes them so.
- **Vertex arrays** (`nv2a_vcache.h`): a draw through the transform unit whose position, colours, normal
  and texture coordinates come from static arrays (a level's geometry, drawn in several passes every frame)
  is sent as 16-bit indices alone: each array is converted once into big-endian arrays that GX reads by
  index (`wl_gx_direct_array`), kept by (address of element 0, stride, format, what it is converted as)
  and the range of elements, its indices below 0xFFFF ("GX's vertex side"). A normal array notes whether
  every element is of unit length (`wl_nv2a_vcache_last_unit`). Like the textures' cache it is checked once
  a frame (the write watch, else a hash of the source), evicts the least recently drawn within its budget
  or arena (`WlNv2aGxConfig.vertices`; budget 0 is off) and gives memory back only once the GPU has
  finished the frame that may read it; an array found changed is converted again (GX's vertex cache
  invalidated before the draw that reads it), one found changed twice (a skinned mesh) is not kept and its
  draws are sent as before. The runtime keeps 1 MB by default (`vcache`/`novcache`, `xbox/README.md`).
- **The recorder** (`nv2a_record.h`) digests and describes every clear, draw, frame and flip.

On the host, the GX backend's calls reach wl/platform's host backend, which records them; with
wl/gxsoft's software GX attached (`wl_gxsoft_attach`, `wl/gxsoft/README.md`) they are also drawn,
by GX's arithmetic, so a host build or a replayed capture shows what the backend asked of GX. It is
blind to the rules the console's GPU enforces below the GX layer's calls (the FIFO's bytes, texture
memory, the vertex and texture caches, dither, the TEV's registers: `wl/gxsoft/README.md`, "What it
does not model"), so a right host picture is not a right console picture. `wl_nv2a_gx_last_program` says what psh made of the last draw's combiners, for tools.

## Textures on the Wii's GX

The rules below are Nintendo's, cited by document, section and page (the documents are not in the
repository): "GX.pdf" the RVL SDK's Graphics Library (GX) manual, chapter 8; "man" its reference pages
(man/gx/Texture); "GPG" the GameCube Graphics Programmer's Guide; "CMPR" the RVL SDK's Compression
Texture Format; "GX_Init" the SDK's own GXInit.c. Each line says how this layer meets the rule.

- **The image** (GX.pdf 8.3.3, p63; GPG D.2-D.3, p I-210-211): 32-byte aligned, whole tiles, levels
  contiguous from the largest, each on a tile. `nv2a_texture.c` (`layout_make`) sizes each level by
  whole tiles (`wl_gxc_tex_bytes`; RGBA8's tile 64 bytes) and puts the separate I4 alpha and the TLUT at
  32-byte offsets after the image; `nv2a_texcache.c` allocates 32-byte aligned memory.
- **The texture object** (man GXInitTexObj, GXInitTexObjLOD; GX.pdf 8.3.4-8.3.5, p64-72): at most
  1024 a side (larger textures start at a smaller level); power-of-two sizes for repeat, mirror and
  mipmaps (others are clamped and drawn without mipmaps); max LOD the levels made minus one (libogc's
  GX_InitTexObj leaves it 0, the SDK's sets the whole chain: `gx_wii.c` sets it), bias 0, no bias clamp,
  no edge LOD, no anisotropy (the SDK requires edge LOD for those two). A colour-indexed texture never
  blends two levels (GX.pdf 8.3.5, p72: `wl_gx_min_filter_legal`).
- **Formats** (GPG D.1, p I-209; CMPR 2.1, 3.2.1, 4-5, p6-15): DXT1 to CMPR keeps its colours big-endian
  and reverses each row's indices; a DXT3/5 colour block, always four colours on the Xbox, is written with
  c0 > c1 (swapped, indices exchanged) so GX does not read it as three colours and transparent; DXT3/5's
  alpha is an I4 image drawn as a second texture (CMPR 5's layering); a DXT1 block wholly clear keeps
  S3TC's black.
- **Texture memory** (GX.pdf 8.6.1-8.6.3, p74-76; man GXInitTexCacheRegion): caches of 32K, 128K or 512K
  at 2K boundaries; a 32-bit texture's AR and GB halves in opposite banks (0..512K, 512K..1M), a mipmapped
  one using even + odd bytes at each half; a mipmapped texture's odd levels in the bank opposite its even
  ones; colour-indexed textures in the low bank, TLUTs in the high bank. Caches are tagged by main-memory
  address, so two maps may share one (slower, GX.pdf 8.6.2, p75), but a cache over TLUT memory corrupts
  both. Layout C (`wl_gx_shadow_tmem`, `wl_gx_wii_regions_apply`): map n's even half at n x 64K, its odd
  half at 512K + n x 64K (32K each, room for a 32-bit mipmap's doubled halves), colour-indexed textures and
  CMPR without mipmaps in the map's own 64K of the low bank (GX_Init's own TexRegions0 shape); maps 6 and 7
  hold only the separate I4 alphas, whose odd halves end at 0xF0000. The switches gxtmemshare, gxtmemb and
  gxtmemapart lay out the earlier layouts.
- **TLUTs** (GX.pdf 8.6.3, p76; man GXLoadTlut): each entry copied 16 times, so a 256-entry slot takes 8K
  and starts on 8K (the texel's index is ORed into its address); eight slots of 8K at 0xF0000
  (`wl_gx_shadow_tlut_tmem`; the switch tlut512 packs them 512 bytes apart as before, which broke
  this rule). A TLUT is loaded before the texture that reads it and again only when its bytes differ (GX.pdf
  8.7, p83: TLUTs are never invalidated, only reloaded); its register (slot address, RGB5A3) stays the same,
  so a texture already in a map needs no reload after its palette changes (man GXLoadTlut's note is the GX
  library's own record of the format).
- **The texture cache** (GX.pdf 8.7, p83; man GXInvalidateTexRegion, GXCopyTex; GPG E.3.2, p I-216): images
  are flushed from the CPU's cache whole once made (`flush_image`); GX's texture cache is invalidated before
  the first draw after any image, stand-in or EFB copy was written (`textures_bind`, `textures_sync`; the
  switch tmeminvold) and at each frame's start; an EFB copy is followed by GXPixModeSync. Memory GX may
  still read is not rewritten: images are freed once the GPU retired the frame (texfenceold), stand-ins
  come from a ring (texcacheold). A wait in the middle of a lookup may give the guest lock up (`holdgxlock`
  keeps it): the texels are read and hashed again after it when the lock's generation moved, and the waits'
  texture work is not done inside a lookup (texwaitold).
- **The texture guard** (`nv2a_texguard.h`, the switch notexguard; GPG E.3.2, p I-216): each image a frame binds
  is sampled (a few of its lines) and sampled again from memory once the GPU's fence retired that frame; bytes
  that changed by anything but the cache's own conversions, and the cache's own writes into an image whose frame
  is not retired, are counted (`texture guard:` each 10 s). The bookkeeping above keeps the rule; this watches
  the bytes.
- **The arena guard** (`nv2a_arenaguard.h`, the switches noarenaguard and arenahealold; GPG E.3.2, p I-216; GX.pdf
  13.6, p145): every image summed whole (in 8 parts) as the cache writes it and checked against the arena's other
  live images and spare blocks (`overlap`); a scrub round the images, 256 KB a frame summed from memory once the
  fence retired the frame that last bound each, finds bytes changed behind the cache anywhere in an image, over its
  whole life; an image bound since its last check is checked again at its free, and a free before the fence
  retired its last bind is counted in use. A changed image is made again at its next use (arenahealold: kept).
- **The buffer guard** (`nv2a_bufguard.h`, the switch nobufguard; GX.pdf 13.6, p145; GPG E.3.2, p I-216): the same
  watch over what GX reads by address besides textures, the vertex arrays (`nv2a_vcache.h`) and the made ring's
  slots: each range sampled as it is handed to GX (and compared with memory through the uncached mirror: a line not
  written back), again from memory once the GPU is past it (its frame retired, a wait that passed, or its owner's
  next write: an array converted again or freed, a ring chunk entered again); bytes changed by anything but their
  owner, and the vertex array cache's own write or free while the GPU's fence has not retired the frame, are counted
  (`buffer guard:` each 10 s) and told to the flight recorder (coherency kinds 3, 4, 5).
- **Memory GX still reads** (GX.pdf 13.6, p145; 13.7.2, p148; 13.6.1, p145: a wait that failed proves nothing):
  a vertex array, made-ring chunk, stand-in, render target or park is rewritten or freed only once GX has passed
  the frame or fence that drew it. The vertex arrays go by the GPU's frame fence (`wl_gx_frame_retired`) as the
  images do, not by the frames counted; the made ring by its chunk's fence; targets, stand-ins and parks after a
  sync. A wait that times out keeps the memory: the vertex arrays' pending copies stay (the lookup fails, its draw
  sent as before), a ring draw is skipped, a stand-in's draw hidden, a target not made, a park refused, each
  counted in the `GX fence` status line (`stats.fence_kept`); `fenceold` reuses the memory as before. A wait
  inside a vertex array's lookup can give the guest lock up (`holdgxlock` keeps it): the array's source is
  checked again after it, so its hash is of the bytes converted. Checked by `test_xbox_nv2a_vcache` (a slow
  GPU's fence, a timed-out wait, a store during the wait) and `test_platform_target`.
- **The frame budget** (not an SDK rule; the cost of making textures): new textures past
  `WL_XB_TEXTURE_FRAME_BUDGET` in a frame are put off, drawn as a stand-in or hidden until made (`lazytex` makes
  each at its first draw), except while GX is still drawing the frame before (GX.pdf 13.7.2, p148: the frame's
  end waits for it then anyway; texbudgetold). The `textures seen:` line's "stood in" and "hidden (put off)"
  count them, the status line "past the budget while GX was behind" the ones let through. A long frame
  (a level's or a snapshot's first: a second or more of the game's own) has its share instead, 8 KB a ms it lasts
  so far or the frame before lasted (texstreamold): the status line "made past the budget by a long frame's
  share" counts those, and each texture still put off is logged with why ("texture put off").
- **The textures' arena** (man mem/exp_heap, "Allocating Memory Blocks from the Top of the Heap Region"):
  images from its low end, render targets, parks and a large conversion's scratch from its top end
  (texarenaold); `heapfill` fills freed bytes (man mem/common_heap, MEM_HEAP_OPT_DEBUG_FILL) so that an image
  sampled after its free shows the fill's colour.
- **Not used:** preloaded textures (GX.pdf 8.6.4), GXTexModeSync (needed only when TLUT or preloaded memory
  becomes a cache, GX.pdf 8.8, p83: the regions are laid out right after GX_Init, before any TLUT load, and
  the TLUT slots' memory is never a cache).

How to check: `xbox_nv2a_replay --fifo-check` counts draws reading overlapping regions, a CI texture through a
TLUT slot another load overwrote or at a misaligned slot, textures GX refuses, and memory sampled after a
write without an invalidate. On the console, the switch `textrace` dumps `textrace-N.txt`; `xbox/tools/tex_trace.py`
reads it with the run's earlier traces and flags a texture bound after it was freed (UNMADE), regions two
maps of a draw share or a TLUT inside one (SHARED, a mipmapped RGBA8's halves doubled), and memory written
since the last invalidate (WRITTEN).
The console proves its textures in its log too (`nv2a_texverify.h`, on unless `notexverify`): a sampled
re-conversion of a bound texture from the guest's bytes compared byte for byte with the image GX samples (a
mismatch names the part and level, the draw, and whether the guest's bytes changed since the cache looked: a
stale hit, or a corrupt image), each made image's mip chain against GX's rules, TLUT contents and slots, and
draws that sample memory written after the last invalidate (stale TMEM); a summary each 10 s.
## GX's vertex side, by the SDK's rules

The rules the backend's vertices, arrays, matrices and lights keep, cited from the Revolution SDK 3.2
(GX.pdf = the Graphics Programmer's Guide RVL-06-0037-001-D, section and printed page; man = its GX
reference pages; GPG = the GameCube guide's HW2 errata). The Wii's writer is
`wl/platform/wii/gx_direct_wii.c`; what it is asked to send is decided here (`nv2a_gx.c`).

| Rule | Source | How it is met | Checked by |
|---|---|---|---|
| Attributes in the hardware's order (position, normal or NBT, colour 0, colour 1, coordinates), the position always | GX.pdf 4.1 p12-13; man GXSetVtxDesc | the layouts and the pipe's loops send that order | FIFO check: desyncs, mismatches |
| Coordinates sent consecutively from TEX0 (the transform unit counts its inputs, it does not name them) | GX.pdf 4.1 p13; man GXSetVtxDesc (warning 071) | `wl_gx_direct_descriptor` puts the sent ones first; each generator reads its slot (`gxtexgap` puts gaps back) | FIFO check reads by slot |
| Colour 1 from the vertex needs colour 0 sent | man GXSetChanCtrl, GXSetVtxDesc (warning 070) | colour 0 sent then (`colorslotold`) | FIFO check `color1_alone` |
| Never no channel and no coordinate | man GXSetNumChans (warning 056) | `wl_gx_direct_layout_outputs` | - |
| An index of 0xFFFF is a vertex skipped, and a primitive skips all its vertices or none | GX.pdf 4.2 p14; Advanced GX ch. 15 | the made ring's indices stop below it (`MADE_INDEX_END`); an array draw spans 0xFFFF elements at most (`index_span`, `idxffffold`) | `made_check`; `index_ffff_draws` |
| A paired-single load or store reads its GQR as the register holds it; libogc saves GQR0 alone at a thread switch (the SDK's OSContext all eight) | Gekko user's manual 2.1.2.9, table 2-16 p2-24; GameCube OS guide 10.1 p45-46 (OSInitFastCast: the GQRs set once) | GQR6 u8 and GQR7 s16 set once before `main` (`thread_wii.c`, `WL_GQR6_U8`); the fused forms (`xbox/tools/xbox_vsh_pairs.c`) and `wl_nv2a_color_words_paired` never write them (`gqrsaveold`: the old set-and-restore) | `powerpc-eabi-objdump -d -M 750cl` of the title: `mtgqr 6`/`7` in `PPCEarlyInitImpl`, `wl_platform_wii_gqr_init` and the switch's paths only |
| Stride at most 255 bytes, arrays 4-byte aligned (32 for speed) | GX.pdf 5.1 p35, App. E.1 p181; man GXSetArray | slots of at most 88 bytes, the ring 32-byte aligned | FIFO check: stride, reach |
| The processor's writes stored before GX reads them | GX.pdf 4.5.1 p25, App. E.3.2 p184 | each made array and ring batch committed (`wl_gpu_buffer_commit`) before its index is sent | `fifoverify` on the console |
| Several ranges flushed without the sync need one PPCSync before the data is relied on | RVL OS man DCFlushRange, DCFlushRangeNoSync; OS programmer's guide 5.3 p.38 | the draw path's commits without their sync (`commit`); the direct layer pays the one owed before a primitive, a batch's indices and a TLUT load (`gx_flush_wii.c`, `gx_direct_wii.c`; `syncbatchold`) | the `status: commits:` line; `gx_direct_stub_pays_a_nosync_commits_sync_before_the_gpu_reads` |
| GX's vertex cache (8 KB, 8-way, 32-byte lines) invalidated after memory it may hold changes | GX.pdf 4.1 p12, 4.5.1 p25, App. E.3.2 p184; man GXInvalidateVtxCache | the arrays: an invalidate before a draw that reads an array converted since (`wl_nv2a_vcache_made`); the ring: a chunk entered again only after a lap of half the ring, which replaces every line (one invalidate when entered sooner: `made_near`, `ringinvold`) | FIFO check's cache model (`vc_stale`; 0 in a10, a30, d40) |
| At most 65535 vertices a primitive, never 0; nothing but vertices inside one | man GXBegin | `wl_gx_direct_primitive_begin` refuses others | FIFO check `commands_inside` |
| The transformed normal is made of unit length before lighting; the light's direction is not | GX.pdf 5.1 p34, 6.3 p44 | lit plans (`lit_finish`, `skin_lit`): the normal matrix the identity, each light's colour its scale (clamped at 255: `xf_lit_over`); an input not of unit length at a vertex leaves its colour to the processor (`xf_lit_nonunit`); `xfnormold` as before | pixel tests (unit and not), host GX renormalizes |
| A light at infinity is a light far along its direction | GX.pdf 6.4 | lights at 1e18 times the direction, attenuation off | - |
| Position and texture matrices share 64 rows; the normal matrix's index is the position's | GX.pdf 5.6 p39-40 | PNMTX0 for both; TEXMTX0 + 3n, TEXMTX9 and DTTMTX0 for the generators | - |
| Texel coordinates (the coordinate times the texture's size) within +/-64K texels, at most 128K across a primitive; the range bias (whole repeats taken off a primitive's coordinates) set for GX_REPEAT only | GX.pdf 8.3.4 p64; man GXSetTexCoordBias, GXSetTexCoordScaleManually; GPG C.4.8-C.4.9 p I-208 | libogc's GX_Begin sets the scale and the bias from GX_SetTevOrder and the map loaded (`__SetSURegs`: bias = GX_REPEAT, as the SDK's); no manual scale | FIFO check `texel_*`: captures a10 0, a30 2 (off screen), d40 0; host runs of tex_shots a10 56 of 695310 (all on a one-colour 4x4), d40 0 of 768256 |
| Generators: matrix ones first, a source the vertex sends | GX.pdf 7.1 p54 (warnings 072-079) | matrix generators only; a coordinate not sent from the position | - |
| XF stall erratum: no clipped primitive right after raster state | GPG HW2 errata 1.4; GX.pdf 13.6.1 | an 8-vertex strip in the current layout first (`gx_flush_wii.c`, `gxxfsafe`) | - |
| HW2 errata 1.3 (a vertex of a position index and matrix indices alone) | GPG HW2 errata 1.3 | no matrix-index attributes | - |
| HW2 errata 1.2 (vertex colours across w = 0 extrapolated) | GPG HW2 errata 1.2 | not handled | `--gx-scan` counts |

The Xbox path uses no display lists. To check: `xbox_nv2a_replay CAPTURE --fifo-check` (the vertex cache
line, the lit line), a title's host run with `WL_XB_FIFOCHECK`, `test_platform_gx_fifo_check` and the pixel
tests' lighting cases.

## Proving the geometry (`nv2a_geocheck.h`)

The console's "broken geometry" and "polygon shards" are found from counts, not by eye. Each check counts its
faults by kind (`WlNv2aGeoKind`), logs the first four of each with the draw, the vertex and the values, and the
status every 10 s carries `geometry: ... faults (10 s): <kind> <count> ...` (`none` when clean). On by default,
sampled to stay on (one in 64; `WL_XB_GEOCHECK=1` every one); the switch `nogeocheck` turns it off.

| Kind | What is wrong | Checked |
|---|---|---|
| `prim_unknown`, `prim_nested`, `prim_outside`, `prim_mixed` | a begin of no NV2A primitive, a begin inside one, vertices outside, two kinds in one | every begin/end (`nv2a_kelvin.c`) |
| `prim_short`, `prim_partial` | fewer vertices than one primitive; vertices left over a list's last whole one (XDK 3911 D3DPRIMITIVETYPE: 3n, 4n, 2n) | every begin/end's last part |
| `index_bounds` | an index outside the draw's least .. greatest (the bounds the fetch reads from) | sampled draws |
| `array_limit`, `array_missing` | an array's elements past its vertex DMA's limit; outside guest RAM (its current value read) | every draw of arrays |
| `constant` | a constant the program reads (the composite matrix in the fixed function) NaN, infinite, beyond 2^64 ("read"); for a program reading by a0, the rows its a0 range reaches (`wl_xbox_vsh_a0_range`: the draw's input formats and the constants, "reachable by a0 least .. most"), every row when the range has no bound, NaN and infinity alone (a skinned program's unused bones hold anything); the summary's "by a0: n in a bounded range, m unbounded" | when they change, sampled |
| `input`, `output` | a vertex's input NaN; a program output the draw rasterizes NaN (the position, colours, the coordinates a stage program reads, the fog when on) | sampled vertices, a decoder of its own (the second conversion) and the program |
| `far` | a screen-space position beyond 64 half viewports (drawn there: a shard); a clip-space one is sent homogeneous and clipped by GX as by the NV2A, noted alone (beyond the guard band of 2, GX.pdf 5.3 p37; behind the eye; draws across w 0) | sampled vertices |
| `made`, `made_position` | the words GX reads for a made vertex (its slot or its words) not the vertex made again from the second conversion the general way (paired singles within 1/1000, colours within 2); a made position NaN, a screen one beyond 32768 pixels | sampled batches (`made_geocheck` in `nv2a_gx.c`) |
| `made_xf` | a draw all of it GX's transform unit's sends its inputs as they are (`vertex_pack_xf`: the position, a normal, the colours passed, each stage's s, t), so its words are compared with the second conversion's inputs packed so (`made`), and what the unit makes of the words sent, each stage's 2x4 matrix times (s, t, 1, 1) or (x, y, z, 1) (XF texgen input forms AB11, ABC1; GX.pdf 7.1 p53) and the colours passed, with the program's own (`made_xf`); a fused form's "M" stages (GX's texgen from the input sent: `texgen_xf_plan`) likewise, each stage's matrix as `texgen_xf_load` gave it times the input its form sent, a later stage of the same register from the first's, against the program's coordinate (`made_xf`, "the coordinates GX's texgen makes": before, such draws were not compared) | sampled batches (`made_geocheck_xf`, `made_geocheck_texgen`) |
| `vcache` | a kept vertex array's element not the guest's bytes converted again (kept stale) | sampled lookups (`nv2a_vcache.c`) |

The replay prints the same line (`geometry:`) after a `--png-gx` run. The console's captures
(`press_01..11`, `WL_XB_GEOCHECK=1 --vertex-cache-kb 1024`, 7563 draws, 59801 made vertices compared, 13827 kept
array elements compared): no fault but `output` in 09, 10 and 11 (19 in all), program 10c30c53's t3 (stage 3 a
cube map) NaN NaN NaN 1 from finite inputs; GX's sphere map takes it as its disc's centre.
With the vertex cache off (every press capture, `WL_XB_GEOCHECK=1`) the check once read `made 2383` (press_05)
and `made 4687` (press_13): the transform unit's draws, whose arrays the cache then does not keep, send their
s, t as they are and were compared with the program's coordinates. Compared as above, 01..13 read no `made` or
`made_xf` fault (52369 transform-unit vertices among them), and the frames of all 20 press captures are the same with the
cache on and off. On the console such draws are counted by the status line `vertex cache missed: ...`.

## The draw watch (`nv2a_drawwatch.h`)

Where the geometry check runs one draw in 64 again through the program, the draw watch looks at every draw, cheaply,
at the positions as GX gets them, and at each draw's box on the screen from frame to frame (one-frame faults: the console's
ammo digit drawn 26 pixels left for a frame, the one-frame slabs). On by default; `nodrawwatch` turns it off.

| What | Looked at | Counted as |
|---|---|---|
| a position NaN or infinite | every made vertex (the processor's words), every model-space vertex through the transform unit's position matrix (`xf.position`, into the same space), 8 sampled positions of a transform-unit draw by index (its kept array, through the matrix) | a fault, `nonfinite position` (the draw's first bad vertex in the log) |
| a position beyond 32768 pixels in front of the eye | the same | a fault, `far position` (a shard) |
| beyond GX's guard band (half a surface past an edge), behind the eye | the same | counted |
| a still draw's box out of place for one frame | each frame's draws by identity (primitive, vertices, vertex program, the stages' textures, the how-many-th alike), the frame before compared at each present with those either side: still there (within 2 pixels), 8 pixels or more off between | a fault, `box jump`; not when another draw alike has that box (two alike drawn the other way round: counted); a moving draw out of place counted alone |
| a still draw not drawn for one frame | the same | a fault, `draw gap`, when at most 4 of the frame's still draws are missing (more: a frame drawn otherwise, counted); one drawn without a box (hidden, stood in) counted |

The faults go to `fault_note.h` as the source `draw watch` (the flight recorder's totals, the automatic sets, the
flight video, `xbox/runtime/flightvideo.h`). The hooks in `nv2a_gx.c`: the draw (after its binds, beside the flight
recorder's), each batch of made vertices (`WL_NV2A_DRAWWATCH_BATCH`), the transform unit's indexed draws, the present.
Draws whose positions GX reads by index while their other words are sent (`layout.indexed` without the made ring)
are counted as draws with no box. Tests: `test_xbox_nv2a_drawwatch`; its cost: `bench_nv2a_drawwatch` (on, `off`)
under `tools/qemu_icount.py`.

## Fallbacks and the draws by kind (`nv2a_fallback.h`)

Nothing the GPU path leaves out, limits, puts in another's place or knowingly approximates goes uncounted. Each
place where xbox/gpu or wl/platform's GX layer does so, and no other statistic counted it, has a named counter (an
add on that path; wl/platform's in `wl/platform/gx_fallback.h`, the same on the console and the host). The status
lines carry every counter taken (`status: fallbacks: <name> <count> ...`, every 10 s with the GPU's status, and at
the end of a replay), each counter's first time is named once (`kinds: fallback <name> first taken in frame F, draw
D`), and wl/platform's own counts nothing else prints (`status: GX layer: N targets left without a copy, ...`).

Each draw the title asks for (a begin/end, or a part of a long one: `WlNv2aStats.draws`) is classified once, at its
end, by the GX backend's counters' moves during it (`nv2a_kelvin.c` wraps the backend's draw; a MAX draw's passes
are one draw): `drawn` (of them `exact`, `approx`, and `standin` for a texture drawn as its average colour),
`hidden` (a texture could not be made and it blends onto the picture), `counted` (an occlusion query alone),
`skipped` (by reason: `stencil-only`, `stencil-never`, `unwritten`, `no-target`, `draw.no-program`,
`draw.ring-fence`) and `lost` (left out with no counter that says why: 0, else its serial is logged). Asked = drawn
+ hidden + counted + skipped + lost, frame by frame. The lines (the GPU's tag, `xbgpu`):

    kinds F gx G: asked A drawn D exact E approx P standin S hidden H counted C skipped K lost L
    kinds F gx G why: <skip reason> N ... <fallback> N ...

F is the backend's frame (from 0), G GX's index of the frame ended (`wl_gx_frame_index`: the set lines' "GX frame",
the stream's frames). Logged for a capture's frames and the two after (a set's frames), for a frame with a lost
draw, and for every frame with the switch `drawkinds`; the replay prints every frame's. The flight record keeps each
frame's kinds (its dump's `K kinds F gx G: ...` line after each `F` line). `xbox/tools/draw_kinds.py` reads them from
a log, a flight file or a replay's output, and lines a console's frames up with a replay's (`--replay OUT --set
NAME`: the replay's frame k beside the console's GX frame N + k, N the set's "GX frame N next"): the same counts mean
the GPU path took the same ways on both. The switch `nokinds` turns the classification off (the counters stay).

The counters (kind: S left out, C clamped, U substituted, A approximated, I ignored). "Each image" is counted once
for each image the texture cache makes (`wl_nv2a_texture_note`), "each translation" at each pixel program
translated (the trials of its ways included), "each draw" at each draw that has it:

| Name | Kind | Where | What is given instead | Counted |
|---|---|---|---|---|
| `draw.no-program` | S | `nv2a_pipeline.c` | program mode with no program words: the draw left out | each draw |
| `draw.ring-fence` | S | `nv2a_gx.c` | the made ring's chunk still the GPU's (a wait timed out): no primitive | each draw |
| `kelvin.short-begin` | S | `nv2a_kelvin.c` | a begin/end with fewer vertices than one primitive | each begin/end |
| `kelvin.outside-begin` | S | `nv2a_kelvin.c` | vertices, indices or inline words outside a begin/end | each batch of them |
| `kelvin.unknown-primitive` | I | `nv2a_kelvin.c` | a begin of no NV2A primitive: its begin/end dropped | each begin |
| `kelvin.nested-begin` | U | `nv2a_kelvin.c` | a begin inside a begin ends the first | each |
| `kelvin.split-sources` | U | `nv2a_kelvin.c` | two kinds of vertices in a begin/end: two draws (a strip's continuity lost) | each |
| `kelvin.attrib-type` | I | `nv2a_kelvin.c` | an unknown vertex type: the attribute's current value | each layout |
| `kelvin.program-beyond` | S | `nv2a_kelvin.c` | program words past slot 136, constants past 192 | each word |
| `kelvin.report-beyond`, `kelvin.semaphore-beyond` | S | `nv2a_kelvin.c` | a report or semaphore past its DMA's limit: not written | each |
| `kelvin.notify-unwritten` | S | `nv2a_kelvin.c` | a notify with no valid notifier DMA: not written (still in `notifies`) | each |
| `kelvin.surface-format` | U | `nv2a_kelvin.c` | an unknown colour format taken as 4 bytes; an unknown zeta format as no depth buffer | each surface read |
| `kelvin.texcoord3-old` | U | `nv2a_kelvin.c` | (switch `texcoord3old` on) TEXCOORD3_4F/4S read at the other sets' offsets | each method |
| `device.dma-missing` | U | `nv2a.c` | a DMA instance with no object: base 0, no limit | each load |
| `device.object-unbound` | U | `nv2a.c` | an object not in RAMHT: subchannel 0 the 3D class, others none | each bind |
| `device.registers-full` | S | `nv2a.c` | MMIO writes past 1024 distinct registers not kept | each |
| `state.z-float`, `state.w-buffer` | I | `nv2a_kelvin.c` | SET_CONTROL0's float depth buffer, w-buffering | each draw |
| `state.polygon-mode` | I | `nv2a_kelvin.c` | a polygon mode other than fill (points, lines): filled | each draw |
| `state.flat-shade` | I | `nv2a_kelvin.c` | flat shading: Gouraud | each draw |
| `state.logic-op` | I | `nv2a_kelvin.c` | the logic op: blended as without it | each draw |
| `state.point-params`, `state.point-size`, `state.line-width` | I, U | `nv2a_kelvin.c` | point sprites' parameters, a point's size, a line's width: GX's own | each point or line draw |
| `state.texture-lod-clamp`, `state.texture-anisotropy`, `state.texture-color-key`, `state.texture-signed` | I | `nv2a_kelvin.c` | a stage's LOD clamp (D3DTSS_MAXMIPLEVEL), anisotropy above 1, colour key, signed channels (honoured for V16U16 alone) | each draw and stage |
| `raster.compare-unknown` | U | `nv2a_kelvin.c` | a depth or alpha test of no NV2A function: ALWAYS | each draw |
| `vsh.too-long` | C | `nv2a_pipeline.c` | a program past 136 instructions cut | each program set |
| `vsh.constant-write` | I | `vsh.c` | an instruction writing a constant: no effect | each program built |
| `vsh.constant-index` | C | `vsh.c` | a constant index past 191: c[191] | each program built |
| `vsh.temporary-high` | U | `vsh.c` | r13-r15: r0 | each program built |
| `vsh.mac-undefined` | I | `vsh.c` | an undefined MAC operation: 0 | each run of it (the interpreter) |
| `pipe.q-zero` | S | `nv2a_pipeline.c` | a projective coordinate with q 0: not divided | each vertex |
| `pipe.projective-3d` | U | `nv2a_pipeline.c` | a 3D projective stage sampled as 2D (r dropped) | each program's textures |
| `pipe.fog-off` | S | `nv2a_pipeline.c` | fog on with stage 3 a DXT3/5 (its alpha takes the fog's map): no fog | each program's textures |
| `pipe.clear-format` | A | `nv2a_pipeline.c` | a G8B8 or B8 surface's clear colour read as X1R5G5B5 or ARGB; a float depth's clear as fixed | each clear |
| `gx.color-mask-part` | U | `nv2a_gx.c` | a colour mask with some of R, G, B: all three written (GX updates them together) | each raster state |
| `gx.kill-test-dropped` | U | `nv2a_gx.c` | alpha kill with an alpha test that passes 0 (LESS, LEQUAL, ...): the test replaced by the kill's GREATER 0 | each raster state |
| `gx.offset-positive`, `gx.offset-scale` | I | `nv2a_gx.c` | a positive polygon offset bias; its scale factor (slope) | each projection |
| `gx.target-cropped` | C | `nv2a_gx.c` | a render target larger than the EFB's view: drawn into its 640x480 corner | each draw into it |
| `gx.clip-empty` | U | `nv2a_gx.c` | an empty clip rectangle (the NV2A draws nothing): the whole view | each surface set-up |
| `gx.fit-failed`, `gx.fit-unclipped` | U | `nv2a_gx.c` | a perspective draw's depth fit not made (too few or unclipped probes): the last fit's | each fit |
| `gx.depth-squeezed` | A | `nv2a_gx.c` | a depth scale beyond 1 / a: the far range compressed so GX clips nothing at the far plane | each perspective projection |
| `gx.depth-window-unheld` | I | `nv2a_gx.c` | a depth window that culls nearer than the far plane, or beyond CLIP_MIN 0 | each draw |
| `gx.target-unserved` | U | `nv2a_gx.c` | a texture at a render target's address the target cannot serve (not resolved, written, another size, its own): the guest's memory converted | each bind |
| `gx.wrap-clamped` | U | `nv2a_gx.c` | REPEAT or MIRROR on a size not a power of two, or a sphere map: CLAMP | each bind |
| `gx.min-filter`, `gx.mag-filter` | U | `nv2a_gx.c` | a convolution or unknown filter: LINEAR | each bind |
| `gx.lod-bias-clamped` | C | `nv2a_gx.c` | a LOD bias beyond GX's -4..3.99 | each bind |
| `gx.texture-unbound` | S | `nv2a_gx.c` | a texture object or TLUT GX's layer refused: the stage left unbound | each bind |
| `gx.keep-no-slot` | S | `nv2a_gx.c` | no slot to keep a shown frame: its next read is the guest's memory | each frame |
| `gx.readers-full` | S | `nv2a_gx.c` | no room to note a target that reads the picture: its park not made whole | each |
| `gx.screen-depth-below`, `gx.screen-depth-above` | C | `nv2a_gx.c` | a screen-space vertex's depth below 0 (or NaN), above 1, with a depth buffer: clamped, not clipped | each vertex |
| `gx.spot-behind` | U | `nv2a_gx.c` | a spot's face behind the light: a dark edge's coordinate | each vertex |
| `gx.query-unreadable` | U | `nv2a_gx.c` | an occlusion query reading outside the EFB: counted by its area | each query |
| `gx.query-absurd` | U | `nv2a_query.c` | an occlusion query's triangle with a corner not a number, infinite or beyond 2^24 pixels: none of its pixels counted (`nv2a_query.h`) | each triangle |
| `gx.query-over` | U | `nv2a_query.c` | an occlusion query's triangle walked past the cells any grid makes (a bound wrong: a 13-minute hang on the console was a loop with no such end): stopped, the query counted by its area | each triangle |
| `gx.query-long` | A | `nv2a_gx.c` | a query of more than 16 vertices: counted by its area, no depth test | each query |
| `gx.query-drawn-area` | A | `nv2a_gx.c` | a draw that counts pixels and writes colour or depth: its area, no depth test | each draw |
| `gx.projected-affine` | A | `nv2a_gx.c` | a varying-q stage past the FIFO words' room: divided at the vertices (affine) | each draw |
| `gx.clear-part` | U | `nv2a_gx.c` | a clear of some of R, G, B: all three | each clear |
| `texture.volume-as-2d` | U | `nv2a_texture.c` | a volume texture converted from its first slice's bytes with 2D swizzling | each image |
| `texture.cube-as-sphere`, `texture.cube-as-face` | A, U | `nv2a_texture.c` | a cube map as one sphere map (no mips, its faces sampled nearest, 256 at most), or as a light's one face | each image |
| `texture.palette-unreadable`, `texture.p8-grey` | U | `nv2a_texture.c` | a P8 whose palette is outside guest memory: an empty TLUT (transparent black); its indices as grey (a sphere map's) | each image |
| `texture.palette-rgb5a3` | A | `nv2a_texture.c` | an A8R8G8B8 palette as an RGB5A3 TLUT (3-bit alpha, 4-bit colour where translucent) | each image |
| `texture.dxt-alpha-i4` | A | `nv2a_texture.c` | DXT5's 8-bit alpha in an I4 map | each image |
| `texture.v16-negative` | C | `nv2a_texture.c` | V16U16's signed channels: the negative half 0 | each image |
| `texture.depth-top-byte`, `texture.r6g5b5` | A | `nv2a_texture.c` | the depth formats' and Y16's top byte (X8_Y24 FLOAT's exponent bits); R6G5B5 as RGB565 | each image |
| `texture.levels-over-1024` | S | `nv2a_texture.c` | levels larger than GX's 1024 left out | each image |
| `texture.pitch-raised` | C | `nv2a_texture.c` | a linear texture's pitch below its row: raised | each state read |
| `texture.wrap-ignored` | I | `nv2a_texture.c` | the cylinder wraps (TEXTURE_ADDRESS bits 4, 12, 20, 24-27) | each state read |
| `texture.hash-sampled` | A | `nv2a_texcache.c` | a texture over 256 KB checked by samples (a write between them not seen) | each hash |
| `texture.defer-full` | S | `nv2a_texcache.c` | a texture put off past the 64 queued: not made early (asked again next frame) | each |
| `psh.dot-folded` | C | `psh.c` | a dot product of two constants: a konst, clamped to 1, in 8 bits | each translation |
| `psh.texture-absent` | U | `psh.c` | a texture the program reads that is not there (no stage, not made): 0 | each translation |
| `psh.fog-alpha-one` | U | `psh.c` | the fog register's alpha with fog off: 1 | each translation |
| `psh.register-zero` | I | `psh.c` | a register a general combiner cannot read (6, 7, 14, 15): 0 | each translation |
| `psh.combiners-over-8` | C | `psh.c` | more than 8 combiner stages: 8 | each translation |
| `psh.unbias-sum-old` | A | `psh_bias.c` | (switch `unbiassumold` on) a final combiner reading V1R0_SUM with r0 or v1 offset, unbiased all the same | each program |
| `gx.direct-draw-refused` | S | `wl/platform` direct layer | a primitive of no vertices, over 65535, of no GX kind, or with no layout: not sent | each |
| `gx.direct-wrap-npot` | U | `wl/platform` direct layer | REPEAT or MIRROR on a size not a power of two: CLAMP | each bind |
| `gx.min-filter-legal` | U | `wl/platform` direct layer | a mip filter without mips; a colour-indexed one's blend between levels: the nearest level (`wl_gx_min_filter_legal`) | each bind |
| `target.park-failed`, `target.depth-park-failed` | S | `wl/platform/gx_target.c` | no block to park the back buffer (or its depth): the target's draws go over it | each |
| `target.squeeze-failed` | S | `wl/platform/gx_target.c` | no block to narrow the picture: shown the full width | each frame |
| `target.block-kept` | S | `wl/platform/gx_target.c` | a block the GPU may read with no room left to wait for it: kept for good | each |

What other statistics already counted is left to them (the stencil's, the stand-ins, the textures refused or kept
smaller, the approximated combiners and blending by their first reason, border addressing, the screen's reads, the
fixed-function draws, the 2D copies, the unhandled methods). Not counted, on purpose: GX's own fixed shapes the
draw path is built around (the 2x4 texture matrices, the 0..1 viewport depth, the six projection elements), the
DXT palettes' integer rounding, and the diagnostics' own sampling.

## Captures (`nv2a_capture.h`) and `xbox/tools/xbox_nv2a_replay.c`

`wl_nv2a_capture_frames(dev, &sink, n)` captures from the next flip to n flips after it: a snapshot of
the model's state, then every MMIO write and vertical blank it receives and every block of guest
memory it or its backend reads (unchanged blocks not repeated). After the snapshot comes what the
backend learnt from the frames before (`WlNv2aBackend`'s `state_save`; the file's version 2): the GX
backend's projection fits kept for the transforms, the camera's slope and the stencil's bit, which the
replay's backend takes back (`state_load`) before the first draw. Without them a replay fitted its
transforms afresh, and passes over the same model (z equal) could get fits that disagree in depth: card
34's press_14 replayed a cutscene's ship white where the console drew it dark and textured. The replay
tool's `--fresh-backend` leaves them out.

Before the snapshot comes the set-up the capture was made in (the record `'C'`, the file's version 3): a text of
lines "key value", the first `build <id>` (`wl_nv2a_build_id`: WiiLibs' commit and "-dirty", made at each build by
`build_id.cmake`), the rest from the program's set-up source (`wl_nv2a_capture_setup_source`; the runtime's is
`xbox/runtime/setup.h`: the video mode, 16:9 and the EFB's columns the picture is drawn into, the TV's filter, every
switch of the title folder, the run-time switches as they were, the GX backend's configuration and arenas, the
host's `WL_XB_*`). `wl_nv2a_capture_setup` reads it from a capture's first bytes; a replay applies it before its
backend is made (below), so a replay draws in the console's set-up and not in the replay's defaults: replays used to
draw 4:3 where the console drew 16:9 narrow, and the rifle's compass, moved by the stencil lift's viewport only in a
narrow picture, could never show in them. The runtime gives a sink that writes a file, for example:

```c
static WlResult file_write(void *user, const void *data, uint32_t bytes) {
    return fwrite(data, 1, bytes, (FILE *)user) == bytes ? WL_OK : WL_ERR_IO;
}
WlNv2aCaptureSink sink = {fopen("sd:/nv2a.capture", "wb"), file_write};
wl_nv2a_capture_frames(dev, &sink, 2);     // close the file once wl_nv2a_capture_active is false
```

`wl_nv2a_replay` runs a capture through a new model and any backend over a guest memory of its own.
`wl_nv2a_replay_stream` reads the capture from a source a piece at a time and may take the caller's
guest memory (its `phys_ptr`), into which the memory records go a 4 KB piece at a time where they
differ: the runtime's capture bench (xbox/runtime's `bench.h`) replays over the title's paged memory so.
The host tool prints what was drawn (`-v` describes each clear, draw, frame and flip, `-vv` adds the 3D state of each draw) and, with `--png-gx`, each frame GX shows: the GX backend over
the host's software GX (wl/gxsoft), the display copy of its EFB.

```sh
xbox_nv2a_replay nv2a.capture -v --png-gx frames/ --programs programs.inc
xbox_vsh_codegen programs.inc programs.c     # the title's programs as C, for WlNv2aGxConfig.natives
xbox_nv2a_replay nv2a.capture --bench 10     # the processor's part alone, timed (ms a frame)
```

With `-v` and `--png-gx`, each draw also says what its GX primitives covered and wrote (triangles
culled and clipped, pixels failing the depth or alpha test, the bounds written, a state GX takes as
it is though probably not what was meant: a colour channel or texture coordinate a stage reads that
the layout does not send, an empty texture map) and whether psh's program was beyond GX or
approximated. To look closer: `--efb-after N DIR` writes the EFB after the replay's draw N,
`--gx-dump N` prints what GX is handed for its primitive N (projection, viewport, raster state,
texture maps, the TEV program, the first vertices) and `--gx-textures DIR` writes those maps,
`--psh-dump N` prints draw N's combiner words and psh's program. The frames and EFB pictures are
written opaque, as a screen shows them (`--png-alpha` keeps the EFB's destination alpha);
`--survey` counts the draws that use what GX takes approximately (the combiners' blues to alpha and
muxes, texture stage modes, alpha kill, signed channels, LOD bias, blend equations and constants,
psh's approximations and refusals), with the first of each.

The replay applies a capture's set-up by itself (`--setup FILE` gives one, for a capture made before captures
carried theirs or to try another; `--no-setup` keeps the replay's defaults): 16:9 drawn narrow (as `--wide`), each
switch as a file of a folder of its own that the backend's own code reads (`wl_nv2a_gx_set_switches`) and the GX
layer's bisection names (`gxrestorewhole`, `pillarbox`, `narrowmid`, ...), the run-time switches, the GX backend's
transform-unit flags, overlap and arenas, the TV's filter, a host capture's `WL_XB_*` (the replay's own environment
wins). What the command line sets wins and is said (`setup override:`). It prints the set-up (`setup: ...`), which
switches its drawing read and which not (the runtime's own: `oldyield`, ...; counted by
`wl_platform_fs_virtual_asked`), the layout it drew (`setup layout: aspect A picture X W FBW narrow X W efb W H`) and
each way it could not draw as the console did (`setup mismatch: ...`: another aspect, EFB, picture's or narrow
columns, a switch it could not give), which `card_compare.py` refuses. Not replayed: the console's budget of new
textures a frame (it depends on the frame's time): the replay makes every texture at its draw.

`--textures-mb N` keeps the converted textures in an arena of N MiB as the runtime does,
`--vertex-cache-kb N` keeps the vertex arrays for GX to read by index in N KiB (none by default; the
summary gives a `vertex arrays:` line), and
`--watch` checks them through a write watch made from the capture's memory blocks (a page counts as
stored to when a block changes bytes in it), as the Wii's MMU checks them: with both, a replay
times the texture cache as the console runs it. The summary line `textures:` gives its counts.

`--programs` writes each vertex program the capture drew with, once, as `xbox/tools/xbox_vsh_codegen.c`'s
input: a title project compiles them ahead of time and hands the table to the GX backend, so its
programs run as functions rather than through the interpreter.

`--bench N` replays the capture N times through the GX backend alone (no software GX, no recorder;
the textures kept from one run to the next) and prints the best and the mean time a frame: the
vertex programs, the fetch, the translation, what the Wii's processor does for a frame; and the best
run's parts: the model's own (pusher, puller, state tracker), the backend's draws, its clears and
frames, the memory records put in. The same on the console: xbox/runtime's capture bench
(`replay:<file> <runs>` in a title's `play.cfg`). It also gives the draws' ways a frame
(`WlNv2aGxStats.xf_why_*`): through GX's transform unit (indexed, or their inputs sent and why),
their position alone on it and why not the rest, or the processor's program and why; with
`--xf-programs`, the same by vertex program (its hash), the most vertices first. Bench a capture as
the runtime keeps it, `--textures-mb 13 --vertex-cache-kb 1024 --watch`: with the default 4 MiB of
textures a heavy scene's 8 MB of maps are converted again on every run, and the conversion is then
most of what is counted.

`--cpu-transform` keeps every vertex on the processor (the transform unit not used), for comparing:
`tools/png_compare.py A B --threshold N --diff D` counts each frame's pixels that differ, and beyond
a threshold, between two folders of frames.

`--stream` replays through `wl_nv2a_replay_stream`, the capture read in odd-sized pieces into a guest
memory given as the caller's; the output is the same (the test `xbox_nv2a_replay_stream`).

### An independent reference (`xbox/tools/ref_compare.py`)

Every check above compares our path with itself. The reference is a renderer that shares none of our code:
refrender (its own README: kept outside the repository, it is GPL) runs a capture through
xemu's own NV2A, its PFIFO pusher and puller, its PGRAPH and its OpenGL renderer, headless on Mesa's llvmpipe. It reads
the capture by the layout above and the snapshot by `walk_state`'s order, and draws what Halo pushed as an Xbox
emulator does. Its draw and clear counts equal the model's on every console capture compared (the model splits a
long index run in two: the comparison lines the draws up by their vertex counts). Two things it does that the console
does not: a flip stall is not waited on (the capture's order is the model's), and guest memory starts as each byte's
first memory record (our backend reads a draw's textures when its batch is drawn, a kick or more after the push).

```sh
xbox/tools/ref_compare.py <results> --ref <refrender>/build/refrender \
    --replay build/host/xbox/tools/xbox_nv2a_replay --out DIR [--attribute] [--frame N]
```

For each capture: both renderers' frames, the share of pixels differing by more than 8 and 32 (largest channel),
the mean, PSNR and the worst cell of a 4x3 grid, a side picture; with `--attribute`, the frame's differences put on
the draws that made them (both draw again, the reference giving its target after each draw and the replay its EFB,
`--efb-after`, 64 draws a run), the draws ranked by the pixels they made differ, each with what the replay's `-v`
said of it (program, combiners, textures, psh's approximations, what GX wrote). The console's picture against the
reference: refrender's `tools/console_cmp.sh` (card_compare.py with the reference's frames, `--reuse`).

## The NV2A's tests

`xbox/tests/gpu/test_xbox_nv2a*.c` (host and ppc-be): the registers, the pusher (jumps, calls, a header
across kicks, a ring's wrap), Direct3D's handshake, RAMHT and DMA objects, semaphores, notifiers,
reports, the vblank and flips, a trap, a capture replayed (`test_xbox_nv2a.c`); every vertex format,
each kind of draw, long batches, the windows, the combiner words, the surface (`_kelvin`); texture
registers, conversions sampled against the texel decoders, levels, DXT and P8, sphere maps, the
cache (`_texture`); the vertex arrays' cache (`_vcache`: each kind converted to the bit, found again, rewritten once and twice, evicted); the GX backend over the host's recorder: vertices as GX gets them, the TEV
program, textures, the perspective path, culling, stencil, clears, render targets (`_gx`); the GX
backend drawn by the host's software GX from push buffer to pixel: the console suite whole, with
its expected pixels, Direct3D's culling of screen-space quads, a program whose final product
needs every TEV register, and a capture replayed to the same pixels (`_pixels`); the numbers
against another table (`_regs`). The replay tool runs over the capture the pixel test writes. On
the console, `xbox/tests/gpu/suite_nv2a.c` (in `wl_console_tests.dol`) draws synthetic frames
through the GX backend on the Wii's GX and reads the EFB back.

GX's own arithmetic is checked against the host's model by the GX conformance test (`xbox/tests/gpu/gxconf.h`):
43 cases of triangles sent as this backend sends them (projection_load's matrix, now
`wl_nv2a_gx_projection_matrix`; positions as (x w, y w, -w) in pixels, or through the transform unit's position
matrix) at the depth's near and far ratios, across w = 0 and behind the eye, beyond the guard band up to x' 1e20,
over the depth window's far plane, through XF and the processor with two LEQUAL passes over one surface, and
past the texture unit's ranges. `wl_gxconf.dol` (a Homebrew Channel app, `wl_gxconf_hbc`) writes each case's EFB
window to `sd:/gxconf/console.bin` and returns to the channel; `test_xbox_gxconf` writes gxsoft's prediction in
both clip models (`gxconf_float.bin`, `gxconf_hw.bin`), and `xbox/tools/gxconf_compare.py console.bin
gxconf_hw.bin --png DIR` lists the cases where the console differs (coverage, colours, depth) with pictures.
The texture unit and the EFB copies have their own cases (`xbox/tests/gpu/gxconf_tex.h`, `wl_gxconf_gxtex.dol`
writing `sd:/gxconf/gxtex.bin`, `test_xbox_gxconf_tex`'s `gxtex_host.bin`, `xbox/tools/gxtex_compare.py`): every
texture format and TLUT format texel by texel, the bilinear weights and wrap modes, coordinates up to 60K texels,
the level of detail (its log2, form, bias, clamps, anisotropy), indirect offsets, and every copy format with Z.

The exact formulas behind those differences are read from sweeps (`xbox/tests/gpu/gxsweep.h`): 14 cases of a few
hundred tiny draws each whose parameter runs over a range (edges at 96 phases of a pixel, leaning 1 pixel over 256
rows, upright and in perspective; edges shared by two triangles through chosen subpixel points; depth planes of
chosen slopes, bases, vertex phases and w; flat squares at 48 w through the processor's product and the position
matrix of three cameras; bands reaching x' 1.25 .. 32 w and 3 .. 1e36 w; bands across w = 0 with a corner at w
-1e-4 .. -1e6; fractional viewports; scissor boxes). `wl_gxconf_gxsweep.dol` (`wl_gxconf_gxsweep_hbc`, the same
driver) writes `sd:/gxconf/gxsweep.bin`; `test_xbox_gxsweep` writes gxsoft's prediction and a design file of every
draw's numbers, and `xbox/tools/gxsweep_fit.py gxsweep.bin gxsweep_design.txt` fits the console's formulas: the
subpixel grid, its rounding, the sample point and the tie rule; the depth's sample point, rounding and the
transform unit's divide; the position matrix against the processor's product; where true clipping starts (clip
points' colours rounded to a step); how far clipped bands stay exact; the clip point across w = 0 (its depth and
HW2 errata 1.2's colours); the scissor's box.

## The stencil

GX has no stencil buffer. What GX can give of it is one use: a draw that marks its pixels in a bit (the test
ALWAYS, REPLACE where it passes the depth test) and later draws that test that bit to stay off the marked
pixels or to draw only there; and a second bit that draws mark under that test, which a pass at the depth drawn
(its depth test EQUAL) tests clear. The bit is learnt from the draws (`wl_nv2a_stencil_layer`'s `WlNv2aStencilRule`):
the lowest bit the last marking draw set, before any the lowest bit a test reads; no bit number and no title is
wired in (`stencilbitold`: bit 0, as before). The first title's use, Halo's (its three captures,
`xbox_nv2a_replay -vv`: the stencil test is on in 3178 of 3800 draws, all on the 640x480 back buffer):
- It clears the stencil to 0 with the depth at each frame's start.
- **Bit 0, the first-person model.** The weapon and the arms are drawn first, opaque, with the test
  ALWAYS and REPLACE 1 into bit 0 where they pass the depth test (about 5 draws a frame). Then nearly
  every draw tests bit 0 EQUAL 0: the world, its passes, decals and effects never draw over the
  first-person model, even where they are nearer (a wall the player stands against, smoke, a flare's
  occlusion query); the ammunition counter's draws test NOTEQUAL 0 (on the weapon) and draw their
  EQUAL 0 halves without the depth test.
- **Bit 1, unlit decals.** A decal (multiplied, depth-tested, no depth writes) tests bit 0 clear and
  writes 2 into bit 1; the multiplying pass after it (z EQUAL, about 25 draws) tests bits 0 and 1
  EQUAL 0, so the decal is not darkened by it (d40's yellow warning signs).

GX gives the marked bit by depth (`xbox/gpu/nv2a_stencil.c`, `wl_nv2a_stencil_layer`; Halo's bit 0): the marking
draws (the first-person model) and those that test the bit set are drawn in the depth range [0, 1/256] and every other draw in
[1/256 + 1/65536, 1] (the projection's depth row remapped, `wl_nv2a_stencil_project`, in
`projection_load`; a depth clear below the far plane, and an occlusion query's depth, remapped the same
way). The world then fails GX's depth test wherever the first-person model is, as it fails the
NV2A's stencil test. A draw that tests the bit without the depth test is drawn at the depth 1/256 + 1/65536
with GX's depth test on and no writes: LEQUAL keeps it off the model, GREATER on it. Nothing more is
drawn; the projection is loaded again when the layer changes (about 20 times a frame). The model has
2^16 of the 24 bits for its own depth test.

The second bit (Halo's bit 1, `wl_nv2a_stencil_plan`; learnt from the draws as the layer's): a draw that sets one
bit other than the layer's by REPLACE where it passes, under a test of the layer's bit, and with the depth test, is
drawn in `WL_NV2A_STENCIL_WORLD_MARK` (the world's range 16 steps of the 24 bits nearer) with GX's depth written; the
pass that tests that bit clear with the depth test EQUAL then fails on its pixels, as it fails the NV2A's stencil
test. The NV2A's draws wrote no depth there, so the back buffer's depth is copied out before the first mark
(`wl_gx_target_depth_save`: a Z24X8 copy into the park's colour block, 1.2 MB as large as the back buffer, which
`wl_gx_target_squeeze` uses too) and drawn back (a quad of the depth alone, its Z texture) at the first draw after
that neither marks nor tests the bit, a clear, the frame's end or a target taking the EFB. Halo marks and tests bit 1
once a frame: its decals, then the pass over the level that multiplies its colour in, which without this
multiplied the decals away (a wall's painted number, blood on the floor). GX's destination alpha would not do:
Halo's passes carry their own values in it. With no memory for the copy, the marks are drawn as before and the
tests of the bit counted ignored; after the depth is drawn back, until the next clear, the same.

The layer's bit tested set with the depth test (Halo's muzzle flash and ammunition counter, NOTEQUAL 0 with LEQUAL,
no depth written): the NV2A draws where the bit is set and the depth passes, two tests where GX has one depth
compare, and the NEAR layer alone passes over every world pixel (the world's depths lie behind it). So the world is
lifted out of the draw's reach first (`stencil_lift`, `nv2a_gx.c`): the back buffer's depth copied out as the second
bit's (`wl_gx_target_depth_save`), then a quad over the picture that reads the copy as an RGBA8 texture (a Z24X8 copy
is RGBA8's format, its first byte 0xFF and its red the depth's high byte: RVL SDK man GXSetTexCopyDst; GC Graphics
Programmer's Guide 8, "equivalent format to GX_TF_RGBA8"; 12.1.1 "RGBA8 for 24-bit"), puts that red in its alpha (a
swap table), and writes depth alone where the alpha compare passes the high byte above 0: the world's pixels, from
`WORLD_START`'s 0x010100, not the layer's below 0x010000 (the alpha compare before the depth's, so a dropped pixel
writes none: GX.pdf 9.11 p103, man GXSetZCompLoc). It writes 0 for a draw's LESS, LEQUAL or EQUAL and 1 for GREATER
or GEQUAL, which the draw then fails there; on the weapon its own depth test is the NV2A's. Halo draws each of its
flash's quads twice, on the weapon with the depth test and off it without (EQUAL 0, `OFF_NEAR`), so those are drawn
under the lift too (`wl_nv2a_stencil_under_lift`: `OFF_LIFTED`, GREATER at `LIFT_GAP`, 8 steps of the 24 bits, which
only the lifted world's 0 is below; the marked layer starts 16 steps from 0, `NEAR_START`, to leave that gap), and a
frame's lift is one copy, one quad and one put-back at the first other draw (a clear, the frame's end, a target). A
draw that writes depth stays ignored (its writes would go with the put-back), as one with no copy (counted
`failed`). On the console's press_06, 07 and 13 the flash's 277557 pixels off the reference are 0, the ammunition
counter's draws exact (3 lifts in each capture's 2 frames). `flashold` (SWITCH3 bit 26) draws them over the world, as before.

What each draw comes to (`wl_nv2a_stencil_plan`, counted in the `xbgpu` line `stencil:` and the replay's):
exact (the layer, the second bit), no-op (a test that passes wherever it is asked and writes nothing), never drawn
(a test that fails everywhere: a bit no draw wrote compared with another value), and ignored, drawn as if its test
passed: an operation other than KEEP and REPLACE, either of two bits asked by NOTEQUAL, a bit's test before its
depth is kept, and the layer's bit tested set with the depth test by a draw that writes depth, a depth function no
one depth fails (NOTEQUAL, ALWAYS), or with no copy for the lift (drawn over the world as well as the weapon).

Occlusion queries: a title's may test the bit (Halo's lens flares and glows all test bit 0); before this they were skipped as
stencil-only passes and counted 0, so no flare was ever seen (`stencilqold` restores that).

Checks: `xbox_nv2a_replay CAPTURE --png-gx DIR --stencil-sw` draws the reference: the NV2A's stencil kept
in software over the EFB and asked by the software GX for each pixel (`wl_gxsoft_pixel_test`; with
`-v`, each draw's rejected pixels). On the three captures the layers' frames match the reference's
(a10 and a30 to the pixel, d40 but for about 250 pixels of bit 1's signs), where the stencil drawn as if
it passed differed in 700 to 1600 pixels (the ammunition counter added twice, the world over the
weapon's top). `xbox/tests/gpu/test_xbox_nv2a_stencil.c`: the software stencil, the layers of Halo-shaped states and of a title marking another bit,
the layers' depths, the plans of a Halo-shaped frame; `test_xbox_nv2a_pixels.c` draws a decal kept off the pass after it and the depth back after; `test_platform_target.c` the depth's copy and quad. On the console's 20 captures: 11445 stencil draws, 11266 exact, 179 ignored (bit 0 set with the depth test), where all were counted ignored before; against the reference the captures with decals went from 222 to 7659 differing pixels to 1 or 2 (`stencil2old`: as before). Off switches: `stencilold` (SWITCH3 bit 8), `stencilqold` (bit 9), `stencilbitold` (bit 13), `stencil2old` (bit 15), `flashold` (bit 26).

## Not handled yet

The stencil beyond the marked bit and a second bit (above; a stencil-only pass is skipped); the
bump-env and dot-product texture modes (decoded, not drawn: psh approximates what it can; no
indirect stages in `wl/platform`), but a bumped reflection's, made per vertex at the flat normal; an alpha kill under an alpha test that passes 0 (the test alone:
GX's one compare); a depth window whose top is below the depth buffer's largest value (GX clips at
its own far plane); the LOD clamps; signed
texture channels other than V16U16's; border-source and volume texture layouts and six rare formats (none
in Halo's captures); the fixed-function transform beyond the composite matrix (no lighting, no texgen);
point sprites, line widths; the 2D copies (counted, not made); surfaces in guest memory (a render target's
pixels are on the host: a title reading them back with the CPU sees what was there); occlusion counts
with a depth test (the GX backend counts area); the 1/32 in Direct3D's viewport offset is kept as it is
(GX's sample point within a pixel is not stated in the RVL SDK).
