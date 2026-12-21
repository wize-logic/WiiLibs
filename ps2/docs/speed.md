# Where a Tekken 5 frame goes (2026-11-02)

Tekken 5 runs at about 3 vblanks a second in Dolphin in the loading game and 0.3-0.8 in the movie, the menus
and the fight; the goal is 30 (ps2/ README's runner line, the Wii's own clock). This page says which part of
the machine takes the time, per scene, so the speed work cuts the right things. Numbers are for `PS2` with
patch 0140, the software GS, VU1 in the interpreter (no compiled VU1 programs in the title's generated
folder).

## How it is measured

**Patch 0140** (`ps2/recomp/patches/0140-*`, upstream-sendable) marks where each component's work starts and
ends in the runtime (`runtime/include/ps2/parts.hpp`): a scope per entry point, nested scopes charging each
component its own time only. The clock is the host's; without one a mark is a load and a branch (the fight
enters about 45,000 marks a frame: a few hundred thousand instructions against three billion).

| part | what it covers (where the mark is) |
|---|---|
| ee | the EE's generated code, with the VU0 macro instructions it inlines (`run`'s and `run_guest`'s `dispatch`) |
| vu0, vu1, vu1-compiled | VU microprograms: `vu::run` (VCALLMS, MSCAL), a compiled VU1 program's call in `run_entry` |
| dma-vif | `dmac::start`/`resume`, `vif::transfer_words` (unpacks) |
| gif | `gif::transfer`, `gif::render`: packets to GS register writes |
| gs | `gs::kick` (a primitive drawn), `feed_image`, `local_copy`: the software rasteriser |
| gs-out | `gs::display`: the displayed frame read out of GS memory |
| ipu | `ipu::step` (MPEG decode) |
| iop, iop-hle | `iop::execute` (the R3000 interpreter); `iop::run`'s scheduler, `call_hle`, SIF (`sync_iop`) |
| spu2 | `spu2::tick` (mixing) |
| kernel | EE syscalls, `kernel::service` (interrupts, alarms), the EE event queue |
| host | the Wii runner's vblank work (presenting, the controllers) |
| other | outside every mark: the run loop |

**On the Wii** the switch file `profile` in `sd:/ps2/<title>/` starts it with the time base (mftb, 60.75 MHz;
`ps2/host/wii/profile_parts.cpp`), and every 300 vblanks the log has a line after the runner's `vblank N` line:

    [I][ps2wii] parts vblank 600: 3.1 vblanks a second, 322.6 ms a vblank: ee 45.0% (1.0 in) gs 51.0% (4800.0 in) ...

(the window's vblanks a second and milliseconds a vblank on the Wii's clock, then each part's share and its
entries a vblank). **On the host**, ps2run's `PS2_PARTS=<n>` prints `[parts]` lines every n vblanks on the
monotonic clock. **Instructions on ppc-be**: `PS2_PARTS_CLOCK=marks` makes the clock call an empty function per
part (`ps2_parts_mark<k>`, `ps2_parts_vblank` each vblank), so a `qemu-ppc -d in_asm,exec,nochain` trace splits
by part: blocks x runs as `tools/qemu_icount.py` counts, charged to the part whose mark ran last. A save state
taken on ppc-be (`--save-state`; states are host-endian) starts each traced window, since tracing 3500 frames
is out of reach. The ppc-be runner is Release with the generated code at the Wii's flags (`WL_PS2_TITLE_FLAGS=
-Os;-fno-exceptions;-fno-asynchronous-unwind-tables;-fno-unwind-tables`). The scripts (runs, the trace parser,
the aggregation) are outside the repository.

Scenes, from the boot press script (`--press 1500:start ... 3400:start`): loading game (frames 600-900), menus
(2400-2700), fight (3500-3800).

## The table

ppc-be instructions a vblank (M), traced from a state inside each window: loading game frames 751-753 (and
601-610: 214 M, the same split), menus frame 2451, fight frame 3501. Host x86 (Release, -O3, ps2run
`PS2_PARTS=100`): milliseconds a vblank over the whole window, frames 600-900, 2400-2700, 3500-3800.

| part | loading: M instr | share | menus: M instr | share | fight: M instr | share | x86 ms: loading / menus / fight |
|---|---:|---:|---:|---:|---:|---:|---|
| gs (rasteriser) | 114.2 | 51.8% | 869.0 | 94.2% | 2248.9 | 71.5% | 24.4 (70%) / 52.5 (94%) / 194.6 (67%) |
| vu1 (interpreter) | - | - | 8.5 | 0.9% | 776.7 | 24.7% | - / 0.8 / 82.7 (28%) |
| ee (generated code) | 99.0 | 44.9% | 33.0 | 3.6% | 55.0 | 1.7% | 8.8 (26%) / 1.6 / 5.7 |
| dma-vif | 0.1 | 0.0% | 1.5 | 0.2% | 28.3 | 0.9% | 0.0 / 0.2 / 4.1 |
| gif | 4.8 | 2.2% | 1.3 | 0.1% | 25.3 | 0.8% | 0.7 / 0.1 / 2.9 |
| vu0 (microprograms) | - | - | 6.1 | 0.7% | 8.2 | 0.3% | - / 0.3 / 0.6 |
| iop (interpreter) | 1.5 | 0.7% | 1.8 | 0.2% | 2.2 | 0.1% | 0.4 / 0.3 / 0.3 |
| iop-hle | 0.2 | 0.1% | 0.9 | 0.1% | 0.8 | 0.0% | 0.1 / 0.2 / 0.3 |
| spu2 | 0.5 | 0.2% | 0.4 | 0.0% | 0.7 | 0.0% | 0.2 / 0.1 / 0.0 |
| kernel | 0.1 | 0.0% | 0.3 | 0.0% | 0.2 | 0.0% | 0.0 / 0.1 / 0.0 |
| ipu, vu1-compiled | - | - | - | - | - | - | - |
| **all** | **220.4** | | **922.8** | | **3146.3** | | 34.7 / 56.1 / 291.5 |

`gs-out` and `host` are the Wii runner's (ps2run does not read the display out); the main session's Dolphin
run with `profile` gives them. Frame to frame the loading game varies under 1% (219.6-221.4 M); the menus'
first frames after 2400 (2401-2408) are a light transition (157 M; x86 8 ms against 60-86 ms from 2409), the
reason the traced frames sit inside the windows. The ipu shows only in the movie (1750-1900: 5-7% of qemu's
time there, the GS 90% of it). qemu's own wall time is no proxy for instructions: its soft floating point
makes the rasteriser look heavier (77% of the loading game's qemu time against 52% of its instructions).

Where inside the parts (x86, upstream's sampling profiler `PS2_PROFILE`): the fight's GS is the textured
triangle (48% of all samples) and row output (11%); VU1 is the interpreter's loop (`vu::run_fast` 20%,
`lower` 5%, `set_flags` 2%). The loading game's EE share is mostly a poll: `hw::read32` 8.9%, `slow_ld32`
3.5%, `kernel::interruptible` 1.4% (INTC_STAT's read) and the loop's own unit 7.0%, about 80% of the EE's
25.5%: the game spins on INTC_STAT waiting for the vblank, and the recompiled code runs that spin for the
whole of the EE's cycle budget.

## The frame budget on Broadway

Broadway runs 729 MHz: a vblank at 30 a second is **24.3 M cycles**. The Xbox side's card counters
(`xbox/docs/console-cycle-budget.md`) measured recompiled code on the console at **CPI 1.9-2.1** (instruction
fetch 17%, data load misses 15%: the generated code is large and its working set outruns the 256 KB L2), so a
vblank holds about **12 M instructions** on the console. Dolphin has no cache model and its clock follows the
instruction count: 3 vblanks a second at 220 M a vblank in the loading game is 660 M instructions a second,
and the menus' 923 M and the fight's 3146 M match the 0.3-0.8 a second seen there. Dolphin's ceiling at 30 a
second is about **24 M instructions a vblank**.

Today the loading game is 9x Dolphin's budget (18x the console's), the menus 38x, the fight 130x.

## The cuts, ranked

1. **The GS on GX**: the rasteriser is 52% / 94% / 71%. Ceiling: all of `gs` but the
   translation of GS primitives into GX commands (a few M a vblank): loading 220 -> ~110 M, menus 923 -> ~55 M,
   fight 3146 -> ~900 M. The largest cut in every scene; nothing else matters in the menus until it lands.
2. **VU1 compiled ahead of time**: 777 M in the fight, the interpreter's decode and flag
   bookkeeping. A compiled program typically runs several times fewer instructions; ceiling ~-600 to -700 M
   (fight ~900 -> ~250 M after cut 1). Beyond it, the fight's geometry (VU1's transforms) would have to move to
   GX's transform unit to reach the budget.
3. **The EE's INTC_STAT spin** (no owner yet): the loading game's EE is 99 M, about 80% of it the poll loop.
   Detecting the spin (a loop that reads INTC_STAT, or another status register, with no store in between) and
   jumping the EE's clock to the next event saves ~80 M in the loading game (220 -> ~140 M before cut 1,
   ~30 M after it) and some of the menus' 33 M and the fight's 55 M (not yet split into spin and work). With
   cuts 1 and 3 the loading game nears Dolphin's 24 M.
4. **DMA, the VIF and the GIF** after cut 1: 54 M in the fight (unpacks and packet walks), 6 M in the loading
   game: the next size once the GS and VU1 are gone.
5. Small today: VU0 microprograms 6-8 M, the IOP 2-3 M (interpreter and libraries), SPU2 0.5 M, the kernel
   0.1-0.3 M. The display read-out and the runner's present are measured only on the Wii (`gs-out`, `host`).

The fight cannot reach 30 a second from the cuts above alone (~250 M after cuts 1-3 against 24 M): the EE's
own work and VU1's geometry are each over the budget there.

## What a Dolphin run with `profile` shows

Each 300 vblanks a `parts vblank N:` line after the runner's `vblank N:` line, with the same vblank rate.
Dolphin's time base follows the instruction count, so its shares should match the table: the loading game
about gs 50% and ee 45% (plus gs-out and host), the menus gs above 90%, the fight gs ~70% and vu1 ~25%. A
share far from these points at something the host runs do not have: the read-out (`gs-out`) and the video's
present (`host`).
