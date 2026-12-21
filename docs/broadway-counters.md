# The Broadway's counters: what they count and how to read them

How `wl/platform/hwcount.c` (the engine) and `wl/platform/wii/hwcount_wii.c` (the Wii's backend) use the
Broadway's performance monitor, rule by rule, with the document each rule comes from. The documents are
confidential: they are cited here (document, section, table, page), never quoted. "BM" is IBM's Broadway RISC
Microprocessor User's Manual 1.0 (2006-07-10); "SDK" is RVL_SDK 3.2 (`PPCArch.h`, the OS library's `OSInit`
and `OSContext`); "GE" is IBM's Gekko errata list for DD2.4 (2000-10-16). The GPU's counters are described in
`wl/platform/hwcount.h`; this page is the processor's.

## The registers

| what | where it comes from | how hwcount uses it |
|---|---|---|
| MMCR0 952, PMC1 953, PMC2 954, SIA 955, MMCR1 956, PMC3 957, PMC4 958; the user copies 936-942 read only | BM 11.2, table 11-1, p334 | the supervisor SPRs (libogc runs in supervisor mode) |
| MMCR0: DIS bit 0, DP 1, DU 2, DMS 3, DMR 4, ENINT 5, THRESHOLD 10-15, PMCTRIGGER 18, PMC1SELECT 19-25, PMC2SELECT 26-31 | BM table 11-2, p335-336 | DIS to freeze; the state masks 0 (count in every state, BM 11.3); ENINT 0; PMCTRIGGER 0 |
| MMCR1: PMC3SELECT 0-4, PMC4SELECT 5-9 | BM table 11-3, p337 | `wl_hwcount_mmcr1` |
| a counter overflows when bit 0 sets (2^31); software writes non-overflowed values | BM 11.2.1.5, p337-338 | zeroed while frozen; with ENINT 0 the counter counts on past bit 0 (a console run read 2.24 G cycles in one window), so deltas are taken modulo 2^32: a window of more than 5.9 s of busy cycles is wrong, and the self-test drops it (its cycles are off the time base) |
| events 1-4 common to all four counters: cycles, completed instructions (folded branches not counted), time base bit transitions, dispatched instructions | BM 11.4, p342; tables 11-5 to 11-8 | cycles on PMC1 in the default groups, on PMC4 in the opt-in ones |
| the threshold event watches only the load or store in queue position 0; misaligned word-crossing, multiple and string accesses are not tracked | BM 11.5, p342 | the lat groups read it as a ratio against PMC3's L1 data misses of the same window, never as a count of misses |
| the decrementer runs at a quarter of the bus clock; an asynchronous exception waits until the next instruction completes | BM 4.5.9; 4.1 (exception classes) | the profiler's tick (profile_wii.c) is exact to one instruction: a sample's PC is the instruction after the one that held completion (a missing load's cost lands on the next instruction) |

The SDK's `OSInit` zeroes MMCR0, MMCR1 and the four counters at start-up; hwcount does the same before each
window.

## The events, counter by counter (BM tables 11-5 to 11-8, p338-340)

Each counter has its own list; the encodings are not shared beyond events 1 to 4.

| counter | events hwcount selects |
|---|---|
| PMC1 | 1 cycles, 4 dispatched, 7 accesses that hit the L2 (dcbz included), 10 L1 load misses over THRESHOLD, 11 branches unresolved when the branch unit met them |
| PMC2 | 2 instructions, 5 L1 instruction misses, 6 ITLB misses, 7 L2 misses from instruction fetch, 8 branches predicted not taken, 13 L1 castouts to the L2, 15 instruction fetch miss cycles, 16 branches of the first speculative stream resolved right |
| PMC3 | 5 L1 data misses (cache operations not counted), 6 DTLB misses, 7 L2 data misses, 8 predicted taken, 11 FPU instructions, 15 L1 load miss cycles, 16 branches of the second stream resolved right, 17 branch unit stalls on LR/CR |
| PMC4 | 2 instructions, 5 L2 castouts, 6 DTLB table search cycles, 8 mispredicted branches (listed but marked reserved), 12 snoop retries, 13 integer instructions, 14 branch unit held by two unresolved branches |

`tests/platform/test_platform_hwcount.c` holds each group's events and checks every one against the defined
encodings of its counter. (Until 2026-10-24 PMC2 took PMC1's list; PMC2 figures from before then are the wrong events.)

## The groups

One group a frame, in rotation; `cpu_groups` in `hwcount.txt` is the mask of the groups that rotate (default
127: the first seven; 8191: all thirteen).

| # | group | PMC1 PMC2 PMC3 PMC4 | metrics |
|---|---|---|---|
| 0 | ipc | 1 2 5 8 | IPC; L1D misses/ki; PMC4 8 per ki |
| 1 | dcache | 1 15 15 6 | fetch miss %, load miss %, DTLB search % (of cycles) |
| 2 | l2 | 1 7 7 5 | L2 I-misses, data misses, castouts per kc |
| 3 | branch | 1 2 17 14 | IPC, LR/CR stall %, two-unresolved stall % |
| 4 | mix | 1 2 11 13 | FP and integer instructions per 1000 |
| 5 | icache | 1 5 5 2 | L1I and L1D misses/ki, IPC |
| 6 | tlb | 1 6 6 12 | ITLB, DTLB misses, snoop retries per kc |
| 7 | lat0 | 10 2 5 1 (THRESHOLD 0) | of 1000 L1 data misses, those the threshold event sees at all |
| 8 | lat16 | 10 2 5 1 (16) | of 1000, those over 16 cycles: past the L2 |
| 9 | lat63 | 10 2 5 1 (63) | of 1000, those over 63 cycles: MEM2, or MEM1 behind other traffic |
| 10 | l2hit | 7 13 7 1 | L2 hits, L1 castouts, L2 data misses per kc |
| 11 | bpred | 11 16 16 8 | of 1000 unresolved branches: right in stream 1, in stream 2, and PMC4 8 (no cycles in this group: kept once another group has shown the counters count) |
| 12 | disp | 4 8 8 1 | dispatched per cycle; branches (not taken + taken) per kc |

The latencies the lat groups split at come from a console microbench's chains (an L2 hit 11.5 cycles, a MEM1
line 49, a MEM2 line 153). The manual gives THRESHOLD no unit (BM table 11-2); cycles is assumed, and the three
lat ratios against those latencies are the check: lat16/lat0 should match the L2 data misses' share of the L1
data misses from the l2 and ipc groups.

## The processor's configuration

When armed, hwcount logs six `cpu config:` lines: HID0, HID2, HID4, L2CR, MSR, FPSCR, the GQRs and ICTC, decoded
by `wl_hwcount_cpu_config_text` (BM tables 2-4, 2-7, 2-8, 9-2; FPSCR NI bit 29 and RN 30-31, BM 2.2.3 table
2-25). Both the SDK's `OSInit` and libogc's `PPCEarlyInit` write HID4 0x83900000: the L2 in 32-byte fetch mode,
bus pipeline depth 2, hit-under-miss only (BM 2.1.2.5 table 2-8; 9.1.1.1). Both set FPSCR[NI] (denormal results
as zero) and turn speculative cache access off (HID0 SPD).

- **ICTC** (SPR 1019, BM 2.1.2.7 p71, zero at reset): bit 31 (E) throttles instruction fetch to one forwarding
  every FI (bits 23-30) cycles. Logged as `fetch throttle off` or `on (interval N)`: a non-zero value slows
  every instruction fetch.
- **The FPSCR policy** (`hwcount.h`, `wl_fpscr_set_policy`): FPSCR NI is set on the main thread by libogc and
  clear on every other thread (tuxedo zeroes a new thread), so the line's `fpscr` is the arming thread's only.
  WiiLibs writes one value on every thread instead (FPSCR 0 by default; `fpni`: 4; `fpscrold`: libogc's), named on
  the fifth line (`fpscr policy ...`). Once armed, each thread `wl_platform_thread_create` starts logs
  `cpu config: thread <id> fpscr <hex> (NI n RN n)`, and threads started before arming are summed in one line.
- **The FP self-test** (sixth line): `frsp.` of 2^-130, a single denormal result, under NI 1 and NI 0, with the
  result's single bits, CR1 (FX FEX VX OX) and the FPSCR after each. NI 1 returns such a result as 0, detected
  before rounding (BM table 2-25 note 1, p84), and the table does not say whether UX, XX or FX are set: the x87
  PC=24 fast path (`recomp_types.h`) counts on FX for an inexact underflow, so the console's answer is the
  check. Under the default policy no guest thread runs NI 1, which makes the question moot there.

## The processor's configuration at boot (`wl_platform_cpu_tune`)

The runtime sets HID0 and HID4 once at boot (`xbox/runtime/boot.c`, `WlCpuTune` in `hwcount.h`); `l2enhance 1` in
`hwcount.txt` and bench_pipeline's `l2fast` argument run the same code. One log line says what was done:
`cpu config: boot tune: L2 64-byte fetch + miss-under-miss by our sequence, sweep S ms (interrupts on), longest
interrupts-off span T us (L2IP P
polls), stub: N HID4 write nopped (first A), left C cached M in memory; hid4 B -> F l2cr L; hid0 H -> H' (DCFA d,
SPD s)`.

**The L2's fast mode.** HID4 (BM 2.1.2.5 table 2-8 p64-65) after Nintendo's OS and libogc reads 0x83900000:
32-byte fetch, bus depth 2, hit-under-miss. The fast mode is L2FM 01 (a miss fetches the line's other 32-byte
sector too, BM 9.1.1.2 p316) and L2MUM 1 (an instruction fetch miss no longer waits for a data miss, BM 9.1.1.1
p315): hid4 0xA3B00000. Table 2-8's note: both are set before the L2 is enabled, and neither may be reduced
without a hard reset. The 128-byte mode is not offered (not with the locked cache's DMA, table 2-8). Bit 5 is
"Reserved" in the manual; libogc's `L2Enhance` sets it as "BCO": only with the switch `l2bco` (0xA7B00000).

Our sequence, each step the manual's:
1. L2CR[L2WT] 1 (table 9-2 p318), with the interrupts and the L1 I-cache off around the L2CR write (9.1.3 p319,
   "reconfigured by a similar sequence").
2. `dcbst` over all of MEM1 and MEM2 with the interrupts on (`sweep`): a `dcbst` pushes a modified L2 sector to
   the bus (9.1.1.1 p316), and in write-through an L1 castout leaves its sector unmodified (p315), so after the
   sweep the L2 holds no modified data and gains none.
3. Interrupts off (`interrupts off`): HID0[DPM] 0 (9.1.4: never invalidate in power-management mode); sync, L2E 0,
   sync; L2I and a poll of L2IP (about 32K cycles, 9.1.4; the poll is bounded, `TIMED OUT` if it ran out); HID4
   written while the L2 is off; the I-cache off while L2CR takes L2E back in copy-back (9.1.3 steps 3-6); HID0
   restored. About 50 us, inside the 100 us the OS guide (7, p41) allows; the line reports the longest of the
   three interrupts-off spans (the HID0 write, step 1, step 3). libogc's 88 MB flush held them off for
   milliseconds: a console log shows a 16.7 ms AI DMA gap at boot with `l2enhance` (AI's next DMA must be set
   before the current one ends).
4. The Homebrew Channel's reload stub (0x80001800, "STUBHAXX"): every `mtspr HID4` in it up to 0x80003000 becomes
   a nop by a cached store, then `dcbst; sync; icbi; sync; isync` over the stub (BM 3.x p128). The stub runs at
   the return to the loader and would otherwise put the 32-byte mode back.

libogc's `L2Enhance` (switch `l2libogc`) differs in three places: the 88 MB `dcbf` runs with the
interrupts off (2.9 M lines: milliseconds where the OS guide allows 100 us), the invalidate runs with DPM and the
I-cache on, and the stub is patched by `write32`, a cache-inhibited store: it invalidates the L1's copy (BM 6.5.1
p234) but bypasses the L2 (9.1.1.1 p316), which still holds the line its signature check read. The line's
`left C cached M in memory` reads the stub both ways after the patch: our sequence gives 0 and 0; libogc's gives
memory 0 and, while the L2 keeps the line, cached 1 (the old instruction an I-fetch from the L2 would run).

**HID0** (BM table 2-4 p58-62; both Nintendo's OS and libogc leave 0x0011C264). DCFA (bit 25, the flush assist:
a refill ignores the invalid ways and evicts a valid line) is cleared at boot, as its row asks once a flush
routine is done; `dcfaold` keeps it. SPD (bit 22) 1 keeps a miss on a predicted path off the bus until the
branch resolves; the opt-in `spd0` clears it, safe only with the BATs exactly MEM1 and MEM2 (the default; not with
`batwide`), so a speculative load through a garbage pointer cannot reach an address nothing answers.

**The FIFO sampler** (`fifo_hz`) skips a period whose next one is due already (libogc's tick runner calls a late
periodic task once for every period it missed, back to back): the `fifo:` line counts them as `late`, as the
profiler's dump does.

## Reading a run's counters

- Take ratios from the block sums (`raw 1`: `sum cpu <group> <windows>: a b c d`), not from the per-window
  medians: a group counts one frame in N, so a block's metrics come from different frames.
- Compare the same scene across runs; with seven groups 40 or more blocks resolve about 1%.
- IPC counts completed instructions without folded branches (BM table 11-5): code with many folded branches
  reads a lower IPC than it runs.
- What no event counts: the write-gather pipe's stalls (a store to it waits when more than 120 bytes are pending,
  BM 9.4.3), store misses' cycles (event 15 on PMC3 counts loads only), and the cost of serializing
  instructions. They show as cycles the named stalls do not cover; the profile places them.

## How to check

- `test_platform_hwcount` (every host, ppc-be): the register fields at the manual's bit positions, every event
  defined for its counter, the rotation with its thresholds, the sums, the configuration's decoding.
- On the console: the self-test (cycles at 12 a time base tick; instructions counted) and the `cpu config:`
  lines. Dolphin keeps the SPRs as plain registers: no counters there.
