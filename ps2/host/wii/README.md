# ps2/host/wii

The Wii's runner for a recompiled PS2 title: upstream `host/main.cpp`'s job on the console, over
ps2-web-recomp's runtime (`wl_ps2rt`) and the title's generated code, as one DOL.

## Building

The Wii build (`WL_PS2_WII`, on) with `-DWL_PS2_GENERATED=<eerecomp's folder> -DWL_PS2_TITLE=<folder>`
gives `ps2/host/wii/ps2title_wii.dol` (and its `.elf.map`): `cmake/Ps2Title.cmake`'s `wl_ps2_add_title`
calls `wl_ps2_wii_title(<name> <library> [TITLE <folder>])` here. A title project calls it the same way.
On the host and ppc-be the same function makes the runner as a program whose first argument is the
folder that stands for the SD card (a check of its start; it reads the disc image in place).

## On the SD card

`sd:/ps2/<folder>/`:
- `disc.iso`, or the image in pieces `disc.000`, `disc.001`, ... (FAT32 holds 4 GB a file);
- `config.txt` (optional): ps2run's options, blank-separated, `#` starts a comment line; the loader's
  arguments (meta.xml's `<arguments>`) come after it. Besides upstream's (`--frames`, `--run`, `--pal`,
  `--ntsc`, `--widescreen`, `--patches`, `--press`, `--axis`, `--memcard`, `--misses`, `--frames-dir`,
  `--frame-every`, `--arg`, `--load-state`, the `--trace-*`): `--disc <file>`, `--elf <name>` (instead of SYSTEM.CNF's
  BOOT2), `--present-every <n>` vblanks (1), `--stack-kb <n>` (512), `--memcard-cache-kb <n>` (99),
  `--memcard-image` (the card's whole image in the heap, upstream's way: the off switch of the file card);
  `--memcard none` leaves slot 1 empty. Relative paths are the folder's. `--load-state <file>` starts from a
  save state once the disc and program are set up (ps2/docs/practice-state.md); a state the runtime cannot
  read stops the runner with the reason in the log.
- switch files (empty): `gsgeneral` draws every pixel through the GS's general path (patch 0130's fast paths
  off; the same bytes, slower); `noaudio` sends no sound out (`ps2/host/audio`; the SPU2 still mixes on the
  IOP's clock); `profile` logs the time per component every 300 vblanks
  (patch 0140, `profile_parts.hpp`, ps2/docs/speed.md); `vuinterp` interprets every VU1 program
  (vurecomp's compiled ones off: the same frames, slower).
- `memcard.ps2` (PCSX2's raw layout, 8.25 MB; made at its full size by the game's first save), `logs/log-NN.log` (wl/platform's log: the runner's
  lines and the runtime's stdout and stderr, tagged `ps2` and `ps2err`).

## Memory budget (Tekken 5, 2026-11-02)

| Where | What | Size |
|---|---|---|
| MEM1 0x80003FB0.. | the DOL: text 13.5 MB (the generated code at -Os, `cmake/Ps2Title.cmake`), data 2.6 MB, bss 1.7 MB (VU memories, the IOP's and the runtime's state) | ends at 0x8114A5E0 |
| MEM1 above it | malloc's first arena, up to libogc's arena top | about 5.6 MB |
| MEM2 0x90100000.. | the guest: EE RAM 32 MB, GS memory 4 MB, IOP RAM 2 MB, scratchpad | 38.0 MB |
| MEM2 above the guest | malloc's second arena (below IOS's top of MEM2) | about 12.8 MB |

The heap's users: the runtime's own (SPU2's RAM 2 MB, the GS's and the IOP's buffers, the disc's
reads: about 4.9 MB on the host), the emulation's stack (512 KB), the card's cache (99 KB) and the
video's frame copies. That is about 5.5 MB of the 18.4 MB the two arenas hold, a margin of about 13 MB.
With `--memcard-image` the card's 8.25 MB image comes on top (about 13.7 MB: a 4.7 MB margin, and it needs one free block of 8.25 MB).

What made the room: the code-window `checks` arrays hold only the checked words and their runs (patch
0085: 4.2 MB to 2.1 MB) and each unit's `entries` table one word per 16 code words (1.2 MB to 0.15 MB),
so the DOL ends 3.1 MB lower than at 0x8143E1E0; the card left the heap (8.25 MB).

## What it does

- **Memory** (`guest_mem_wii.c`, `runner_wii.h`): the runtime is built with `PS2_GUEST_MEMORY_EXTERNAL`
  (patch 0080) and its EE RAM (32 MB), GS memory (4 MB), IOP RAM (2 MB) and scratchpad are absolute symbols
  at the bottom of MEM2 from 0x90100000 (38.0 MB, reserved with `wl_platform_mem_claim_fixed` first thing
  and zeroed); the VU memories (40 KB) are MEM1 arrays. MEM1 holds the program and malloc's heap; malloc
  spills into MEM2 above the guest's memories. The budget is below.
- **The memory card** (`memcard_file.c`, `memcard_source.cpp`, patch 0084's `ps2::set_memcard_opener`)
  stays in its file: erase blocks of 8448 bytes in a cache (12 blocks, 99 KB), least recently used out
  first, written back when evicted and when the runtime flushes (50 vblanks after the game's last write).
  A missing file is a new, unformatted card; the first write-back creates it at its full size.
- **One thread** (`PS2_SINGLE_THREAD`, patch 0082): no `thread_local` (devkitPPC's GCC has no usable TLS),
  no render or VU1 thread; the GS and VU1 work runs inline. VU1 runs the microprograms the title's
  exploring runs recorded as vurecomp's C++ (`tools/ps2_recomp.py`, `cmake/Ps2Title.cmake`) and interprets
  the rest; `vu_jit.cpp` emits WebAssembly and is used only under Emscripten. The emulation runs on its own stack
  (`wl_platform_run_on_stack`).
- **The program** comes from the disc (patch 0081, `load_elf` from memory): SYSTEM.CNF's BOOT2 line
  (`runner_text.c`), its file read through `ps2::disc`, which reads through the disc reader
  (`ps2/host/disc`).
- **Each vblank** the displayed frame goes to `wl_ps2_video_present` (`ps2/host/video`) and the controllers
  are read as a DualShock 2 (`pad_map.h` has the map: Classic Controller and GameCube pad by position, the
  Remote sideways or with a Nunchuk); HOME leaves. The play options' `--press`/`--axis` hold port 0 until
  their last frame.
- **Diagnostics:** the system watch's thread (once a second, nothing else) logs `stall: no scheduling for
  20 s` when no vblank came and `freeze: no new frame for 30 s` when no frame was shown, with the EE's pc.

Until the disc reader and the video land, `stub/` stands in for both (a plain file reader, frames counted
and not shown), chosen by CMake when `wl_ps2_disc` / `wl_ps2_video` are not targets.
