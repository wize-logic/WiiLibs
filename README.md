# WiiLibs

C11 libraries for Wii homebrew and the host tools around it: `wl/platform`, a platform layer over libogc
with a dependency-free host backend; software audio; graphics maths and GX texture codecs; readers for
Nintendo formats (DS, 3DS, GameCube, Wii). Game-agnostic, used by other projects (OpenCE-Wii takes pieces
of it). No game data, keys or extracted assets are included; every test uses synthetic fixtures.

Running other consoles' games on the Wii lives apart, each in its own folder with its own README, tools,
tests and documents, built on these libraries: see "Consoles" below.

The layer between the libraries and the Wii's hardware keeps the Revolution SDK's rules (GX, OS, VI, AX,
the Broadway's manual), each cited where the code keeps it.

## Modules

Each module is `wl/<name>/` with its own README, a CMake target `wl_<name>` (alias `WiiLibs::<name>`) and
tests in `tests/<name>/`. Headers are included as `"wl/<name>/<file>.h"`.

| Module | What it does | Platforms |
|---|---|---|
| `base` | Result codes, asserts, logging, bump arena, endian readers, fixed point, FNV-1a/CRC-32, PRNG, UTF-8 | all |
| `codec` | The GX texture codec (every texel format, TLUTs, CMPR with the hardware's 5/8 : 3/8 blend) and the DSP-ADPCM decoder, shared by `gfx`, `gxtex`, `audio` and `brstm` | all |
| `host` | POSIX helpers for tools: files, JSON reader, SHA-1, threads, processes | host |
| `platform` | Platform layer: the console's OS, GX, video, audio, files and input by the Revolution SDK's rules (each cited), with SDK-faithful replacements where libogc differs (GX with render targets, video, input, audio out, files (and a crash-safe replace with its sweep, a directory listing cache), sockets, threads, tagged memory, a malloc that spills from MEM1 into MEM2, ring buffers, backtraces, a census of who holds the heap (and a cap that imitates the Wii's on the host), a sampling profiler that a control file arms, hardware counters (the performance monitor and GX's) with a verdict on what bounds a frame, a bring-up text console and stop screen, a frame overlay with its drawing helpers, a HOME menu with the Wii's notices and a wrist strap reminder) with a libogc backend and a dependency-free host backend | all |
| `gxsoft` | A software GX for host builds and tests: what a program asks of `platform`'s GX layer (the direct layer, TEV programs stage by stage, textures decoded with `codec`, blending, depth, culling, clipping, render targets' EFB copies, the display copy) drawn on the processor as the console's GX draws it: evidence of the translation into GX's state, blind to the rules the console's GPU enforces below it (`wl/gxsoft/README.md`) | host, ppc-be |
| `audio` | ADPCM decode (DSP-ADPCM via `codec`), 32-voice mixer, streamed music, DS SSEQ/SBNK/SWAR synthesiser, music track engine (`wl_audio_core` is the portable part) | all |
| `gfx` | Matrix/vector maths, Broadway paired-single fast paths (C fallback elsewhere), a correctly rounded `sqrtf` and `sqrt` from `frsqrte` (opt-in `--wrap=sqrtf`, `--wrap=sqrt`), GX texture decode/encode (wrappers over `codec`) | all |
| `gxtex` | Offline GX texture encoding, BRRES TEX0 reading, NDS 2D graphics (NCGR/NCLR/NCER/NANR) to GX | all |
| `nds` | NDS ROM header, FNT/FAT, overlays, NARC, LZ10/LZ11/BLZ | all |
| `ctr` | 3DS NCSD, NCCH, ExeFS, RomFS, GARC (decrypted images) | all (file source: host) |
| `gcm` | GameCube disc images: header, FST, main.dol | all (path open: host) |
| `wiidisc` | Wii disc extraction through `dolphin-tool` (holds no keys) | host |
| `gs` | Genius Sonority FSYS archives, TOC, LZSS | all |
| `brstm` | NW4R audio: BRSTM, BRSAR, RWSD, DSP-ADPCM (via `codec`) | all (path open: host) |
| `sdat` | NDS SDAT sound archives (SSEQ/SBNK/SWAR/STRM) | all (index: host) |

## Consoles

| Folder | What |
|---|---|
| [xbox/](xbox/README.md) | Xbox titles, statically recompiled, on the Wii |
| [ps2/](ps2/README.md) | PlayStation 2 titles, statically recompiled, on the Wii |

The four builds below build and test them too; `-DWL_XBOX=OFF` and `-DWL_PS2=OFF` leave them out.

## Where the rules live

Every hardware rule the code keeps is cited (document, section, page) in the README of the module that
keeps it, with how it is kept, how it is checked and the switch that turns the behaviour off.
[docs/wii-rules-index.md](docs/wii-rules-index.md) lists every such table by module. The SDK documents
themselves are confidential and are not in the repository: the citations name them, never quote them.
The processor's counters are in [docs/broadway-counters.md](docs/broadway-counters.md).

## Building and testing

```sh
# host (x86-64): libraries, tools and tests, Debug and Release (-O3 finds what -O0 misses)
cmake -S . -B build/host -G Ninja && cmake --build build/host && ctest --test-dir build/host
cmake -S . -B build/rel -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build/rel && ctest --test-dir build/rel

# big-endian (32-bit PowerPC Linux under qemu-ppc, the Wii's byte order)
cmake -S . -B build/ppc-be -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/powerpc-linux-gnu.cmake
cmake --build build/ppc-be && ctest --test-dir build/ppc-be

# Wii (devkitPPC + libogc)
cmake -S . -B build/wii -G Ninja -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Wii.cmake
cmake --build build/wii
```

Every change is checked on the first three; the Wii build must compile. What a test on the host or ppc-be
proves is the arithmetic and the rules as the code models them. What the console does (its GPU, caches,
timing, the SD card, the controllers) is proven only on a real Wii: the Wii build's
`tests/console/wl_console_tests.dol` (the platform-independent suites, the threads, files and audio output
on the real backends, a GX/video smoke test reading the EFB back) runs from the Homebrew Channel.
`ctest -L dolphin` runs the console DOLs in an emulator through `tools/dolphin_run.py`: a crash filter
before a real Wii, not evidence.

Measuring without a Wii: `tools/qemu_icount.py` counts the instructions a ppc-be build runs (exact and
repeatable, but blind to the console's caches and memory).

To use WiiLibs from another CMake project: `add_subdirectory(path/to/WiiLibs)` and link
`WiiLibs::<module>`. Tests and `-Werror` are on only when WiiLibs is the top-level project
(`WL_BUILD_TESTS`, `WL_WERROR`).

## Tools

| Tool | What it does |
|---|---|
| `tools/wii_package.py` | Zips a `.dol` for the Homebrew Channel: `apps/<app>/boot.dol`, a `meta.xml` (name, coder, version, descriptions; escaped), a 128x48 `icon.png` (given, or drawn from the name) and any `--extra` files; reproducible (`SOURCE_DATE_EPOCH`). From CMake: `wl_add_hbc_package(<dol target> NAME ... [ICON_TEXT|ICON] [EXTRA ...])` (`cmake/WiiLibs.cmake`) adds `<target>_hbc`. Tests: `tests/tools/` (host) |
| `tools/link_stubs.py` | Links a program that is not complete yet: on undefined symbols it writes a C file defining each as a function that stops the program naming it (`--stop-function`, default `wl_platform_missing_symbol` of `wl/platform/stop.h`, which shows the name on the Wii's screen and waits for HOME), compiles it, links again and lists the names in `--report`; `--data NAME[:BYTES]` defines a data symbol as zero bytes instead. Tests: `tests/tools/test_link_stubs.py` (host) |
| `tools/wl_profile.py` | Symbolizes the sampling profiler's dumps (`wl/platform/profile.h`) against the program's ELF: the top functions by their own samples and by inclusive, callers and callees of a function, a call tree, the hottest instructions, a time line, folded stacks for flame graphs. Tests: `tests/tools/test_wl_profile.py` |
| `tools/qemu_icount.py` | Counts the instructions a program built for big-endian PowerPC Linux (the `ppc-be` toolchain, `-mcpu=750`) runs under qemu-ppc: in all, by function, by translation block, and the difference from a smaller run of the same program (a cost per item: per vertex, per output frame). Speed counted without a Wii: exact and repeatable, though not cycles. Tests: `tests/tools/test_qemu_icount.py` |
| `tools/fma_check.py` | Lists the fused multiply-adds (`fmadd`, `fmsub`, `fnmadd`, `fnmsub` and their single forms, the Gekko's paired singles `ps_madd`..`ps_madds1`, AltiVec's and VSX's) in PowerPC objects, archives and ELF files, by object and function, with the instructions (`-v`); exit 1 if there are any, 2 if the check could not be made (a file objdump cannot read as PowerPC is never a pass). For a program whose results must match another machine's bit for bit: compilers fuse unasked, and Clang has let some through `-ffp-contract=off`. Shell-pattern filters on objects and archive members (`--include`, `--exclude`) and on functions (`--include-function`, `--exclude-function`), `@file` response files (ninja's), `--stamp` for build systems. Runs objdump with `-M gekko`, without which the paired singles are misread. From CMake: `wl_add_fma_check(<target> [LINKED] [OBJDUMP ...] [EXCLUDE ...] [EXCLUDE_FUNCTION ...])` (`cmake/WiiLibs.cmake`) fails the target's build if its objects (or, with `LINKED`, its ELF) have one; pairs with `wl_target_defaults(<target> DETERMINISTIC)`. Tests: `tests/tools/` (host; real objects where a PowerPC Linux compiler is installed) |
| `tools/png_compare.py` | Compares two folders of PNG frames (a renderer's frames, a host run's screenshots): for each frame of the same name the pixels that differ at all, those beyond `--threshold N` (default 8, a channel's difference) in any channel, the largest difference and the bounds of the differing pixels; `--diff DIR` writes an image of each frame's differences. Exit 1 when a frame has a pixel beyond the threshold. 8-bit RGB or RGBA PNGs only |
| `tools/dolphin_run.py` | Runs a `.dol` in Dolphin, headless (Windows: a desktop of its own; Linux: Xvfb), as a crash filter and a runner for `ctest -L dolphin`: never as evidence of what the console draws, plays or how fast (an emulator skips the data cache, the GPU's register-level rules and the console's memory timing). `--sd`/`--sd-out` a folder as the card and the files written back, `--until`/`--fail REGEX`/`--fail-grace`/`--idle` to end a run, `--mmu` (for a program that uses the MMU), `--unthrottled`, `--screenshot`, `--dump-frames`, `--dump-audio`, `--name` (runs side by side), `--backtrace ELF`/`--break SYMBOL` through the GDB stub (every libogc thread's backtrace at the end). Tests: `tests/tools/test_dolphin_run.py` |
| `tools/wii_net_run.py` | Runs programs on a real Wii over Wi-Fi: each DOL sent with wiiload and the run's options as arguments, the log and the files the run writes taken over TCP (`wl/platform/net_stream.h`) into `<out>/<run>/`, a run ended on its end line, a `--fail` pattern or a silence. Needs a network the Wii and the PC share (the card's apps are the way where there is none). Tests: `tests/tools/test_wii_net_run.py` |

## Conventions

- Public names use `wl_` / `WL_` / `Wl` prefixes. Functions that can fail return `WlResult`
  (0 = ok, negative = `WL_ERR_*`) and write outputs through pointers.
- Big-endian safe: byte buffers are read with `wl_rd_le*`/`wl_rd_be*`, never cast to structs.
- External data is validated and returns errors; `WL_ASSERT` is for programmer errors only.
- A hardware rule kept in code is cited in a comment and in the module's README by document, section and
  page; a change that alters timing, memory or what is drawn has an off switch.

## Where things stand

- `wl_tex_bytes` (`wl/gfx/tex_codec.c`) keeps its own tile table beside `wl_gxc_tex_bytes`, because
  `wl_gxc_tex_bytes` returns 0 above `WL_GXC_MAX_DIM` and `wl_tex_bytes` does not.

## Licence

MIT: see [LICENSE](LICENSE). Every source file says so in its `SPDX-License-Identifier` line. Third-party
code keeps its own licence: [third_party/README.md](third_party/README.md), and the consoles' vendored
recompilers in their folders (see "Consoles").
