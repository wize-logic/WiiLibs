# The rules index: every hardware rule table, by module

WiiLibs keeps the console's rules where the code that keeps them lives: each module's README cites every
rule it keeps by document, section and page (the SDK documents are confidential and never quoted), says how
the code meets it, how that is checked, and which switch turns the behaviour off. This page lists those
tables and sections, so a fault seen on the console can be matched to the rules of the layer that draws,
plays or loads it. The Xbox side's tables (`xbox/`: the NV2A on GX, the APU, the kernel, the runtime) are in
[../xbox/docs/rules-index.md](../xbox/docs/rules-index.md), with its switches.

The documents cited, by the short names the tables use:
- **GX.pdf**: the Revolution SDK 3.2's Graphics Programmer's Guide (RVL-06-0037-001-D), by section and printed
  page; **Advanced GX** / **ADV.pdf**, **VI.pdf**, **CMPR** its companions; **man X**: the SDK's reference page
  for function X (GX, OS, VI, AI, AX).
- **GPG**: the GameCube Graphics Programmer's Guide (2004-04-29), section and page (I-nnn), with its HW2 errata.
- **OS** (RVL-06-0042-001-D), the **Optical Disc Drive Library** (RVL-06-0041-001-B), the **Revolution Audio
  Library** (RVL-06-0031-001-C), the **Wii Programming Guidelines** (RVL-06-0132-001-V), **DSPADPCM**, the
  **Hardware Transition Guide**: the SDK's other guides.
- **BM**: IBM's Broadway RISC Microprocessor User's Manual 1.0, section, table and page; **GE**: the Gekko errata.

## The Wii's side

| Module | Where | What the rules cover |
|---|---|---|
| wl/platform | [README](../wl/platform/README.md), "The OS layer on the console" | threads and their priorities on libogc's scheduler, interrupts and callbacks, critical sections, the caches around DMA, MEM1/MEM2 arenas, the memory interface's faults, exceptions, a thread's end, libogc's object pools |
| wl/platform | [README](../wl/platform/README.md), "GX", "GX's command FIFO, its threads and its synchronization" | GX's initial state as GXInit leaves it, the FIFO's size, alignment and watermarks, the one GX thread, tokens and draw-done, no command inside a primitive, the caches invalidated at a frame's start |
| wl/platform | [README](../wl/platform/README.md), "Frames, EFB copies and render targets" (its "The frame buffer's rules") | the EFB's size and pixel formats, copy rectangles and alignment, a copy's clear, Z copies, GXPixModeSync before a copied texture is read, filters and Y scale, dither, the CPU's EFB reads, XFB alignment and cache lines, the video interface's fields |
| wl/platform | [README](../wl/platform/README.md), "Video" | the render mode chosen from the console's settings, 16:9 drawn narrow, the XFB cleared to YUV black, the display copy's source columns |
| wl/platform | [README](../wl/platform/README.md), "Files" | DMA buffers 32-byte aligned and whole lines, coherency around DMA, only the BAT views as DMA addresses, a device only through its library (the SD driver one transfer at a time), nothing blocking in a callback, IOS reloaded before any device opens, GPU-read data flushed |
| wl/platform | [README](../wl/platform/README.md), "Audio output" | the AI's DMA blocks and their cache, short callbacks, the fade before a stop, the console's mono setting, AESND's interrupts timed |
| wl/platform | [README](../wl/platform/README.md), "libogc vs the SDK" | each libogc call that differs from the SDK's (GX, OS, VI, SD), the SDK-faithful replacement and its switch (`ogcgx`, `ogcos`, `ogcvi`, `ogcsd`, `ogcpad`, `ogcdpad`), and the calls kept with the reason |
| wl/platform | [docs/broadway-counters.md](broadway-counters.md) | the Broadway's performance monitor: registers and fields, the events of each counter, the groups, the processor's configuration (HID0/2/4, L2CR, FPSCR), the boot tune (the L2's fast mode by the manual's 9.1.3-9.1.4 sequence, the loader stub's patch, DCFA, SPD), how to read a card's counters |
| wl/gxtex | [README](../wl/gxtex/README.md), "GX textures" | the texel formats' tiles and bit order, CMPR's blocks and colours, RGB5A3, TLUT entries and their 8K slots |
| wl/audio | [README](../wl/audio/README.md), "Output path" | why the AX voice rules do not apply (no DSP voice of ours), the mixer on a thread rather than in the interrupt, DSP-ADPCM's frames, history and loop context |
| wl/gxsoft | [README](../wl/gxsoft/README.md), "What it does not model" | the console's rules the host's software GX is blind to (the FIFO's bytes, the vertex and texture caches, texture memory, dither, the TEV's registers, the transform unit's precision), each with the check that does model it |

## How a rule is checked

Every table names its check. The checks that recur:
- The FIFO checker (`wl/platform/host/gx_fifo_check_host.h`): the FIFO's bytes read as GX's command processor
  reads them, the vertex cache, texture memory, TLUT slots, EFB copies, commands inside a primitive.
- `wl_tev_validate` and `test_platform_tev`: the TEV program's rules.
- The module tests on the host, Release and ppc-be (`ctest`), each named in its table.
- On the console only: a program's log, the hardware counters. Nothing an emulator shows counts as a check.
