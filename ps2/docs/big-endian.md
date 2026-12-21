# ps2-web-recomp on a big-endian host

The Wii's Broadway is big-endian; the PS2 is little-endian. Patches 0020-0026 in
`ps2/recomp/patches/` make the runtime and the C++ that `eerecomp`/`vurecomp` write correct on
a big-endian host. Little-endian hosts build the same code as before: every change is either
byte-order neutral or behind `if constexpr (ps2::kBigEndianHost)`.

## Design

- **Guest memory stays little-endian** on every host: EE RAM, scratchpad, VU code and data
  memory, GS local memory, IOP RAM, packets, DMA tags. Disc, ELF and memory card bytes are
  copied in unchanged.
- **Every multi-byte guest access goes through one place:**
  - `ps2::load<T>(p)` / `ps2::store<T>(p, v)` read and write a little-endian integer;
  - `ps2::le(v)` swaps on a big-endian host only;
  - `ps2::load128` / `ps2::store128` move 16 guest bytes to and from a `Reg128`.

  All of these live in `runtime/include/ps2/cpu.hpp`. A swap is one `lwbrx`/`stwbrx` on PowerPC.
- **`Reg128` holds its 16 bytes reversed** on a big-endian host. Lane `i` of every width (`d`,
  `w`, `h`, `b` and their signed and float views) is then element `N-1-i` of the host array, and
  each lane's value is native. A 128-bit load or store is one 16-byte reversal.
  - The member arrays are `ps2::Lanes<T, N>`: a plain `T[N]` on a little-endian host, and
    `ReversedLanes` on a big-endian one, whose `operator[]` maps the index. So `r.w[0]`, written
    by the recompiler and the runtime, means guest lane 0 on both.
  - `ReversedLanes`' elements are `may_alias`. Its accesses go through a reference, not a union
    member access, so GCC's union exemption to strict aliasing does not cover them. Without
    `may_alias`, `sd[0] = x` followed by `w[0]` read stale data at -O2 and above, and Tekken 5
    died in its first function.
- **The GCC vector members of `Reg128` and `vload`/`vstore`** see host order. The VU code
  builds vectors with `vlanes(x, y, z, w)` and reads one lane with `vlane(v, i)`, which map the
  order. `qfsrv` concatenates its two registers in host order.
- **SPU2 RAM is native halfwords** internally, because only halfword accesses touch it. Its DMA
  and the `PS2_DUMP` dump swap.
- **Frames for the host** are `uint32_t` values `0xAABBGGRR` (R in the low byte), read by value.
  The PPM writer is byte-order neutral.

## Checked

- **Tekken 5**, headless, `PS2_ONE_THREAD=1 --trace-syscalls`, 3600 frames, x86-64 (clang)
  against ppc-be (powerpc-linux-gnu-g++ -O3 under qemu-ppc):
  - the syscall trace is identical (1,716,523 lines);
  - the 72 frames are byte-identical;
  - the `PS2_DUMP` of EE RAM, IOP RAM and SPU2 RAM is byte-identical.

  The patched x86 runtime against unpatched upstream on x86, 300 frames: identical trace,
  frames and dump.
- **`tests/endian/endian_program.py`** (synthetic, from patch 0026): scalar, unaligned
  (`lwl`/`ldl`/`swr`/`sdr` at every offset) and 128-bit memory access, about 40 MMI
  instructions, `qfsrv` at 5 shifts, `pmfhl` in every mode, the FPU, VU0 macro mode
  (`qmtc2`/`qmfc2`, broadcast, `OPMULA`/`OPMSUB`, `FTOI`/`ITOF`, `MR32`, `DIV`/`MULq`, `VSQI`,
  `VILWR`/`VISWR`, `VMFIR`, `LQC2`/`SQC2`), and:
  - VIF0/VIF1 unpacks: V4-32, V4-16, V2-16, V4-8, V4-5, V3-32, S-16, masked with STROW and
    STCOL, offset mode;
  - a VU1 micro program, with `LQ`/`SQ`/`ILW`/`ISW` and `XGKICK`;
  - GIF DMA that draws, and uploads CT32, CT16, T8 and T4 images with CLUTs.

  x86 against ppc-be: identical RAM dump and frames. Unpatched upstream (with the GCC fix only)
  crashes on ppc-be.

Save states are the same bytes on every host since patch 0190 (version 7, little-endian, field by field:
ps2/docs/practice-state.md).

## Still host-endian

- **The recompilers** (`eerecomp`, `vurecomp`, `snr2`, `vujit_dump`) read ELF and code images in
  host order. They run on the build machine, not the target.
- **The wgpu GS** (`gs/gpu`), the WebAssembly VU JIT (`vu_jit*.cpp`) and `host/web.cpp` assume
  a little-endian host. Wasm is little-endian, and none of them is built for the Wii.
- **Linux-only, not byte order:**
  - `gs/queue.cpp` waits on futexes;
  - 64-bit `std::atomic` needs `-latomic` on 32-bit PowerPC.
