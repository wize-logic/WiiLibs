# The Xbox side's rules index: every hardware rule table of xbox/, by module

The Xbox side keeps the console's rules where the code that keeps them lives, as the general libraries do
([../../docs/wii-rules-index.md](../../docs/wii-rules-index.md) lists theirs, and the documents' short names): each
module's README cites every rule it keeps by document, section and page (the SDK documents are confidential and
never quoted), says how the code meets it, how that is checked, and which switch turns the behaviour off. The
switches themselves are in [../README.md](../README.md), "Running a title", "Off switches".

Besides the Revolution SDK's documents: **XDK**, the Xbox SDK 3911's reference (XboxSDK.chm), by its
table-of-contents section (it has no pages).

## The Wii's side

| Module | Where | What the rules cover |
|---|---|---|
| xbox/gpu | [README](../gpu/README.md), "GX's rules for the programs made here" | the TEV: stage count, the last stage writing PREV, 8-bit inputs, bias and scale, konst selections, one colour channel a stage, coordinates to maps of one size, swap tables sharing KSEL, alpha compare and Z after texturing, destination alpha on RGBA6 |
| xbox/gpu | [README](../gpu/README.md), "Textures on the Wii's GX" | images and texture objects, CMPR from DXT, texture memory's regions and banks, TLUT slots (8K apart), the texture cache's invalidation, what is not used (preloading, GXTexModeSync) |
| xbox/gpu | [README](../gpu/README.md), "GX's vertex side, by the SDK's rules" | attribute order, coordinates from TEX0 on, colour 1 needing colour 0, index 0xFFFF, strides and alignment, the vertex cache's invalidation, primitive sizes, unit normals before lighting, lights at infinity, matrix memory, generators, the HW2 errata |
| xbox/apu | [README](../apu/README.md), "Where the sound goes" | 48 kHz into the AI with its converter off; why the AX rules have no counterpart (the Xbox's voices mixed on the processor) |
| xbox/kernel | [README](../kernel/README.md), "The card under the kernel" | no guest address as a transfer's buffer, one transfer on a file handle at a time, the guest lock given up while the card works |
| xbox/runtime | [README](../runtime/README.md), "Threads and the guest lock" | the guest threads as LWP threads of one priority with no time-slicing of equals (the baton's quantum), the service thread and GPU waiter above them, nothing waiting in interrupt context, an ended thread's stack and condition given back once it has finished, a new thread's x87 and SSE state (the Xbox kernel's) |
| xbox/runtime | [README](../runtime/README.md), "Booting" | the hottest tables in MEM1 (MEM2 slower: RVL Programming Primer 6.1.3 p.89; GC Architecture Guide 2 p.I-9): the page table and guest tables (`tablesmem2`), the vertex arena (`vcachemem2`); the GP's memory counters blind to MEM2 (man GXReadMemMetric); checked by the boot's "memory placement" line |

## The Xbox's side

| Module | Where | What the rules cover |
|---|---|---|
| xbox/gpu | [README](../gpu/README.md), "The NV2A's rules (by the Xbox SDK 3911, Halo's)" | what the NV2A model and its backends must honour by the XDK's Direct3D reference and headers: vertex attribute types, immediate colours, the combiners' words, texture format and address fields, linear against swizzled coordinates, alpha kill, the bump-env matrix, depth-window culling, the 2D objects, Present; each with whether Halo exercises it |
| xbox/apu | [README](../apu/README.md), "The XDK's DirectSound rules the model keeps" | the APU's 1500 frames a second whatever the processor does (the output's queue), a stopped voice playing its release, the frequency and pitch range, envelope units, Xbox ADPCM's blocks, streams' packets and DirectSoundDoWork; what is not modelled |
| xbox/kernel | [README](../kernel/README.md), "Whose rules it keeps" | the kernel's calls by the XDK's System Level Libraries (threads, synchronization, handles, memory, file I/O, time) and NT's behaviour where the XDK leaves it to NT |
| xbox/runtime | [README](../runtime/README.md), "Addresses" (Protection) | a page's protection by the XDK's Memory Management (VirtualAlloc, VirtualProtect): read-only, no-access and the one-shot guard, kept by the Wii's MMU (PP 3: Broadway manual 5.1.4 Table 5-2) and counted (`protold`, `protcrash`); checked by test_xboxrt_mem_tables and the "protection" census line |

## How a rule is checked

Every table names its check. The checks that recur, besides the general ones
([../../docs/wii-rules-index.md](../../docs/wii-rules-index.md), "How a rule is checked"):
- `xbox_nv2a_replay CAPTURE --fifo-check` and `WL_XB_FIFOCHECK` on a title's host run: the FIFO checker
  (`wl/platform/host/gx_fifo_check_host.h`) over a title's draws.
- On the console only: a console run's log (its `[hw]`, `[FS]`, `[GXFIFO]` lines), `textrace` with
  `xbox/tools/tex_trace.py`, `fifoverify`, the hardware counters. Nothing an emulator shows counts as a check.
