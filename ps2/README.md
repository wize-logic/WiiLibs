# ps2/: PlayStation 2 titles on the Wii

The PS2 side of WiiLibs runs statically recompiled PS2 games. The recompiler and the runtime are
[ps2-web-recomp](https://github.com/snuri00/ps2-web-recomp) (MIT), vendored pristine in `recomp/` with
WiiLibs' fixes as numbered patch files (`recomp/patches/`) applied in the build tree; `recomp/SYNC.md` is how
upstream updates are taken. The EE program is translated to C++ ahead of time (`ps2_eerecomp`), the VU1
microprograms a run records likewise (`ps2_vurecomp`), and the runtime (`wl_ps2rt`) supplies the rest of the
machine: memory, the EE kernel, the IOP's modules at a high level, DMAC/VIF/GIF, the IPU and a software GS.

The first title is Tekken 5 (USA). Its title folder lives outside the repository (`~/ps2-titles/<name>`:
`disc.iso`, a link to the image, read in place) and nothing from a game is ever committed: no disc files,
generated code, dumps or frames. Tests use synthetic programs.

## Layout

| Path | What |
|---|---|
| `recomp/` | upstream, pristine (`UPSTREAM.json` records the commit and every file's blob); `patches/`, `upstream_map.json`, `SYNC.md`, `NOTICE` are WiiLibs' |
| `CMakeLists.txt`, `cmake/Ps2Recomp.cmake` | the patched copy in `<build>/ps2/recomp-src` and the targets below |
| `cmake/Ps2Title.cmake` | `wl_ps2_add_title()`: a title's generated folder to a library and its runner |
| `tools/ps2_recomp.py` | upstream's `scripts/port.sh` with WiiLibs' build: disc to generated C++ to a runner |
| `tools/ps2recomp_sync.py` | following upstream (fetch, status, brief, merge, check-map, patch-repo, export-patches, advance) |
| `tools/ps2_disc.py` | a disc image for the Wii's SD card: split into pieces under 4 GB, or packed down to the sectors a run read (`split`, `pack`, `info`) |
| `tests/` | the sync tool's tests, upstream's recompiler tests, the smoke test (`tests/smoke/`), the conformance programs (`tests/conformance/`), the GS's (`tests/gs/`) and the save states' (`tests/state/`) |
| `host/` | the Wii's pieces: the DOL's main, the disc reader, the video, the sound (`host/audio`) |
| `docs/` | [big-endian.md](docs/big-endian.md) (the recompiler and runtime on a big-endian host), [tekken5-boot.md](docs/tekken5-boot.md) (the first title's boot), [practice-state.md](docs/practice-state.md) (portable save states), [speed.md](docs/speed.md) (where a frame goes) |

## Building

`WL_PS2` (on) builds this side; it needs a C++20 compiler with `<format>` (GCC 13 or Clang 17) and git
(to apply the patches). Targets:

- `ps2_eerecomp`, `ps2_vurecomp`: host builds only. A cross build (ppc-be) finds them in a host build's
  `ps2/` folder: `WL_PS2_HOST_TOOLS`, by default `build/host/ps2` or `build/rel/ps2`; without them it skips
  what needs them (the smoke test).
- `wl_ps2rt`: the runtime with the software GS (no wgpu), on the host and ppc-be. On the Wii it is built only
  with `-DWL_PS2_WII=ON`.
- A title: `-DWL_PS2_GENERATED=<eerecomp's folder>` adds `ps2title` and its headless runner `ps2run`; a title
  project calls `wl_ps2_add_title(<name> GENERATED <dir>)` after adding WiiLibs. On the Wii,
  `wl_ps2_add_title` hands the library to `wl_ps2_wii_title()` when `host/wii` defines it.

## Running a title

    python3 ps2/tools/ps2_recomp.py <title folder> --out <out>

It configures WiiLibs in `<out>/build` (Release), builds the recompilers, reads SYSTEM.CNF's boot program
(from the title folder's `disc/`, or out of the image), translates it into `<out>/generated` (with the disc's
modules and the code windows the game rewrites), runs it headless to find entry points the static pass missed
and translates again (up to `--rounds`, `--frames` each, inputs from `--press`), compiles the VU1 programs the
runs recorded, and builds `<out>/build/ps2/ps2run`. Then:

    <out>/build/ps2/ps2run <boot program> --disc <title folder>/disc.iso --frames 600 \
        --frames-dir <dir> --frame-every 60 [--trace-syscalls]

`PS2_ONE_THREAD=1` runs the guest on one host thread. A run ends itself at `--frames`; its last lines say why
it halted and what each thread was waiting for.

## Tests

`ctest -L ps2`: `ps2_recomp_sync` and `ps2_upstream_*` (host), and `ps2_smoke`: `tests/smoke/smoke.S`
assembled with `clang --target=mipsel-unknown-elf -march=mips3`, wrapped into an executable without a linker,
recompiled, built with `wl_ps2rt` and run; it must reach the Exit syscall and leave the expected words in
guest memory. On ppc-be it is disabled until the big-endian patches land (`WL_PS2_SMOKE_BE=ON` runs it).
