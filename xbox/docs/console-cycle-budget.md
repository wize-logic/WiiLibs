# The console's cycle budget (real Wii, 2026-10-25)

Where a recompiled title's frame goes on the Wii's 750CL, measured on the console: the pipeline microbench
(`tests/platform/bench_pipeline.c`), the hardware counters of six runs of the a10/d40 bundle (the
`[hw] raw cpu` lines, `wl/platform/hwcount.c`), the a10 fight's 250 Hz profile (`xbox/tools/card_report.py`), the
static instruction mix of the hot recompiled functions, and an earlier build's d40 counters (its PMC2 values relabelled
by the right event list: that build selected PMC2's events from PMC1's list, so its "hit/kc" is PMC2's event 7,
the L2 misses from instruction fetch). The aim: rank changes by the cycles they give back on the console.

What each counter counts, the groups and how to read them are in [broadway-counters.md](../../docs/broadway-counters.md); this
page's columns map onto its groups: CPI and L1D/ki from `ipc` (cycles over completed instructions, which leave folded
branches out), fetch-miss and load-miss cycles and DTLB from `dcache`, L2 I-miss and D-miss/ki from `l2`, L1I/ki
from `icache`, BPU stall from `branch`. Every figure is a block sum (`raw 1`), as that page says. The data-miss split
between MEM1 and MEM2 below is an estimate from the latencies; the `lat0`/`lat16`/`lat63` groups, which these runs
did not rotate (`cpu_groups` 127), measure it.

This is a measurement of the builds of 2026-10-25. It ranks work; it does not describe the code, and the
items it lists are not done unless a module's README says so.

## Conclusions

**The frame.** The a10 fight runs at 58-60 ms a frame (17 fps) on every build: 42 M cycles, ~21.7 M
instructions, CPI 1.9-2.1, CPU-bound (GPU waits 0 ms, the GPU done at ~40 ms). d40 (an earlier build) runs 135 ms a frame,
CPI 2.07, with the same cause mix (L2 instruction misses 6.0/ki, data 4.0/ki, load-miss cycles 16%).

**Where the cycles go (a10, % of the frame).** By cause: plain execution at ~1.0 cycle an instruction 53%,
instruction fetch 17%, data load misses 15%, branch and TLB 5%, the recompiler's own hazards (floats through the
stack, address chains, x86 registers in globals) ~6%, idle 3%. By category: guest code 33%, the draw path 32%
(vertex programs 13, GX backend 11, pusher 7, pixel programs 2), copies + textures + paging 12%; kernel, audio,
clock and libogc 14%; the play harness 4.5%; idle 3%.

**No pipeline hazard is a breakthrough.** The microbench clears most suspects: a byte-reversed load costs what a
load costs (lwbrx = lwz = 2.00; stwbrx+lwbrx = stw+lwz = 5.0), a reload of a word just stored costs 1 cycle more
than an unrelated load (5.0 vs 4.0), and serializing instructions, divides and indirect calls are absent from the
hot code. Two hazards are real but small: a float read from guest memory through the stack costs 8.0 cycles
against 1.75 (~1.2-1.5 ms a frame), and x86 registers kept in globals cost 4.33 against 0.66 an operation (only
1 in 100 guest instructions crosses a call that way: ~0.4 ms). The 750CL executes this code at ~1 cycle an
instruction and pays ~32% on top for misses. Halving the misses is worth ~16%; removing every hazard ~6%.

**Instruction fetch is capacity, not layout.** 85% of the fetch cost is code lines from MEM1 (L2 instruction
misses 5.5-7/ki x 47 cycles), and the frame runs ~1-1.5 MB of code (910 KB of functions with their own samples in
8 s; 90% of the samples in 352 KB) through a 256 KB L2 that also holds the data. The hot layout (240 KB
contiguous `.text.hot`) cut L1 instruction misses by a third (18 -> 12.5/ki) and left the L2 misses and the frame
where they were (58 -> 59-60 ms), as it must: an L1 miss that hits the L2 costs 9.3 cycles (at most ~2.6% of the
frame).

**Why instruction counts did not predict the console.** The work before these runs ranked changes by the
instructions they removed (an emulator's frame rate, `tools/qemu_icount.py`). The console charges 47 cycles for a
code line from MEM1 and 49/153 for a data line from MEM1/MEM2, ~32% of its frame, none of which an instruction
count sees. That work cut instructions in the draw path, a third of the console's frame, and grew code (fused
forms, unrolled batches) that the console pays for in fetch. Section 6 puts numbers on it. On top of that the a10
play windows of the earlier runs were dominated by the GPU hang and its token timeouts.

**The GPU hang comes first.** All six runs hung in the a10 fight (after 84-665 frames), with the new TMEM
layout, the old one (`gxtmemshare`), layout B (`gxtmemb`) and `fifoverify` alike: the TMEM overlap was not the hang,
or not all of it. No d40 data came back because no run got there.

### The ranked list (cycles given back in the a10 frame of 58 ms; 1% = 0.42 M cycles = 0.58 ms)

| # | change | gives back | confidence | first step |
|---|--------|-----------|------------|------------|
| 0 | the GPU hang (6 of 6 runs) | not cycles: it ends every a10 run and hides d40 | certain | the six logs' GX event tails; TMEM layout ruled out |
| 1 | draw reuse: keep translated draws (GX display lists) across frames while their vertex pages are unwritten (the page write watch exists) and their state is unchanged | up to half of pusher + backend + vertex programs: ~15% (9 ms) in a10, more in d40 (draw path ~60% of its frame) | low until measured | a host count of the draws repeated frame to frame (deterministic a10 and d40) |
| 2 | memory copies: Halo's file reads straight into the guest's frames (file_io is 40% of the copy time) | ~2% (1.3 ms) | medium | bytes copied a frame by caller |
| 3 | the yield point's poll: raw time-base ticks against a deadline in ticks, no microsecond conversion | 1.5-2% (1-1.2 ms; the poll is 2.3%, half of it the clock read) | high | a switch, a console A/B |
| 4 | vertex programs to GX's transform unit where they are cheap there (no lighting) | up to 7 ms of CPU, but XF already takes ~15-20 ms for a10's 23k vertices: net ~5-10% now, nothing at 30 fps, nothing in d40 | medium | per-program XF clock estimate |
| 5 | hot guest data in MEM1 (frames chosen by the PTEs' referenced bits) | 2-6% (data misses are 15%; 104 cycles saved a miss moved; the MEM2 share is 22-45%) | medium-low | a console A/B: guest frame pools MEM2-first vs MEM1-first, the load-miss % slope |
| 6 | floats from guest memory into distinct stack slots, the lfs >= 5 instructions after the stw | 2-2.5% (1.2-1.5 ms) | low (static counts; the separated case is unmeasured) | an `le_float_sep` kernel in bench_pipeline first |
| 7 | smaller guest code (fewer bytes per x86 instruction) | 3-7% for a 2x denser hot set (fetch is 17%, the guest code ~60% of it) | low; weeks of recompiler work | an L2-pollution A/B first (GPU buffers and copies flushed line by line) |
| 8 | the play harness's per-frame objective tracker run every 10th frame | 4% of every MEASURED frame (not a player's) | high | until then the bundle's fps understate by ~4.5% |

**Not worth doing (numbers):** the hot layout (L2 misses and frame unchanged; ceiling 2.6%); the hot code at -Os
(the same); the register call protocol (x86 globals across calls 1.0/100 x 3.7 cycles = 0.7% of the frame, and the
code size does not move); a big-endian guest memory (lwbrx costs nothing); store-to-load work on integers (+1
cycle); serializing ops, divides, CTR moves and indirect calls (<0.3% together); texture conversion (~0.5% of a
run); the GPU buffers' dcbf (1.1%: 0.93 MB a frame x 16.5 cycles a line); the DTLB (1.1%); branch stalls (~4%; the
750's mispredict is cheap); audio (4.4%, at its floor).

**What 30 fps needs.** a10 needs 42 -> 24 M cycles (-43%). Items 2-6 together give ~12-20%; only item 1, if half
the draws repeat, closes the rest. d40 at 135 ms needs -75%: nothing on this list gets there; the draw work itself
(draws, vertices, copies) has to fall.

---

## The arithmetic

### 1. The microbench, cycles an operation

Calibration holds: add_chain 1.00, add_pairs 0.50, lwz_chain 2.00 (12 cycles a time-base tick).

| kernel | net/op | read as |
|--------|--------|---------|
| lwz_chain / lwbrx_chain | 2.00 / 2.00 | byte reversal is free |
| st_ld_same / st_ld_other | 5.0 / 4.0 | a reload of the word just stored: +1 cycle |
| stwbrx_lwbrx | 5.0 | the same as stw+lwz |
| le_float / lfs_plain | 8.0 / 1.75 | lwbrx, stw, lfs, fadds: 3 LSU slots + ~5 cycles of stall |
| fctiwz (+stfd, lwz) | 7.0 | a float to an integer |
| x86_globals / x86_regs | 4.33 / 0.66 | an x86 op with its registers in globals: +3.67 |
| sync / isync / eieio | 10.5 / 4.0 / 1.0 | serializing |
| bl_direct / bctrl_reg / bctrl_table | 3.0 / 5.0 / 7.0 | calls |
| divw | 20 | |
| chase_l1 / l2 / mem / mem2 | 2.0 / 11.5 / 49 / 153 | a data line from the L1 / L2 / MEM1 / MEM2 |
| st_miss_mem / st_line_mem / dcbz_line_mem | 51 / 52 / 25 | a missing store; write-allocate; dcbz saves 27 a line |
| dcbf dirty / clean | 16.5 / 4.0 | |
| code 16K / 192K / 4M (seq = rnd) | 4.0 / 13.3 / 51 a line | a code line from the L2 +9.3, from MEM1 +47; no fetch-ahead (sequential = random) |

### 2. The a10 fight's counters (raw groups summed over the play blocks before the hang)

| run (build) | blocks | frame ms | CPI | fetch-miss cyc | load-miss cyc | L1I/ki | L1D/ki | L2 I-miss/ki | L2 D-miss/ki | BPU stall | DTLB |
|---|---|---|---|---|---|---|---|---|---|---|---|
| log-00 | 9 | 58.9 | 2.00 | 15.4% | 13.9% | 22.0 | 7.3 | 4.96 | 3.77 | 4.1% | 1.1% |
| log-02 gxtmemshare | 9 | 57.6 | 1.99 | 19.0% | 16.4% | 13.3 | 5.2 | 6.33 | 4.32 | 3.9% | 1.4% |
| log-03 gxtmemb | 8 | 58.1 | 1.58 | 17.5% | 15.8% | 20.0 | 7.0 | 5.25 | 3.39 | 3.8% | 1.3% |
| log-01 hot, blocks 1-9 | 9 | 60.2 | 2.09 | 13.2% | 13.2% | 12.4 | 5.0 | 7.28 | 4.64 | 3.9% | 1.0% |
| log-01 hot, blocks 10-53 (later, 87-164 ms frames) | 44 | 156 | 1.87-2.15 | 16-20% | 15-19% | 17-24 | 7-8.5 | 5.9-7.9 | 4.1-5.2 | ~3.8% | 1.2% |
| log-04 hot -Os | 7 | 59.0 | 2.03 | 11.4% | 12.4% | 12.6 | 4.9 | 5.97 | 4.04 | 3.8% | 0.9% |
| an earlier build's d40 (its log-03) | 40 | 135 | 2.07 | (not counted) | 16.0% | - | 7.8 | 6.0 | 4.0 | - | ~1.2% |

A block's CPI and its fetch % come from different frames (one group a frame: see docs/broadway-counters.md, "Reading
a card's counters"): a run's figure is noisy by a few points, and the plain runs' spread is that noise. The cause mix does not depend on the scene:
the hot run's 150 ms frames have the same ratios as its 58 ms ones, and d40's match a10's.

Per 1000 instructions (the plain runs' means: CPI ~1.95 = 1950 cycles):
- **Instruction fetch, measured 17.3% = 337 cycles.** Model: 5.5 L2 misses x 47 = 259, plus (18.4 - 5.5) L2
  hits x 9.3 = 120: 379 predicted, 337 counted (some overlap with other stalls). The L2 misses are 2/3-3/4 of it.
- **Data load misses, measured 15.4% = 300 cycles.** L1D misses 6.5/ki, 3.8/ki of them miss the L2. L2 hits
  2.7 x 9.5 = 26; the remaining 274 over 3.8 misses = 72 cycles a miss: between MEM1's 49 and MEM2's 153, so ~22%
  of the missing lines are in MEM2 if every counted miss is a load, ~45% if a third are stores. The guest's frames
  are 12.6 MB in MEM1 and 30 MB in MEM2 (the boot log).
- **Branch unit stalls 3.9% = 76; DTLB table searches 1.2% = 23** (0.11 DTLB misses/kc at ~100 cycles each).
- **The rest, 1214 cycles (62%): execution.** One LSU, and 33-42% of the instructions are loads and stores (41.6%
  in the hot guest functions: 21.0 loads and 20.6 stores per 100), so ~1.0 cycle an instruction is what the 750
  gives this mix with no stalls. The known hazards inside it, frame-wide: floats through the stack ~55-70 cycles/ki
  (guest only: 3.2 GPR<->FPR moves per 100 guest instructions x ~5 cycles, on about a third of the instructions),
  load-use at distance 1 ~40 (4.3/100 x 1), address-transform chains ~30 (3.2 new bases/100 x 2-3 when on the
  critical path, guest only), x86 globals across calls ~13 (1.04/100 x 3.67, guest only), long operations (fdiv,
  fctiw, mfcr, mtctr, divw) ~20. Together ~6% of the frame.

### 3. The a10 fight's categories (the profile's first 8 s, 2004 samples, 3.4% idle)

The window's last 4 s were the GPU hang's lead-up (96% idle) and are left out.

| category | % of samples | ms of 58 |
|---|---|---|
| guest code | 29.6 | 17.2 |
| recomp calls (dispatch, push, lookup, yield) | 3.7 | 2.1 |
| draw: vertex programs (the CPU's fused forms) | 12.9 | 7.5 |
| draw: GX backend | 10.9 | 6.3 |
| draw: pusher and kelvin methods | 6.6 | 3.8 |
| draw: pixel programs | 2.0 | 1.2 |
| memory copies (file_io 40%, push_run 12%, texgen_xf_plan 10%) | 5.4 | 3.1 |
| paging and page faults | 4.2 | 2.4 |
| textures | 2.9 | 1.7 |
| kernel and threads (with the yield point's poll, 2.3% with its clock read) | 3.5 | 2.0 |
| audio | 4.3 | 2.5 |
| play harness and title plugin | 4.4 | 2.6 |
| libogc (with the GPU buffers' dcbf, 1.1%) and libogc GX | 3.1 | 1.8 |
| clock reads, I/O, devices, other | 2.8 | 1.6 |
| idle | 3.4 | 2.0 |

The window's code footprint: 516 functions with their own samples, 910 KB (guest 542 KB, runtime 345 KB, vertex
programs 23 KB); 942 functions on the stack, 1.5 MB. 50% of the samples are in the densest 35 KB, 75% in 160 KB,
90% in 352 KB. Code lines fetched from MEM1: 5.5/ki x 21.7 M instructions = ~120 k lines = ~3.8 MB a frame, so
each line of the ~1 MB working set comes back ~4 times a frame.

### 4. Category x cause, a10 (ms of the 58 ms frame)

The causes' totals are measured; their split over the categories is an estimate. Fetch is split by the bytes each
category touches and how flat its profile is (the guest code is 59% of the touched bytes and the flattest; the
draw path's runtime is the dense hot block); data by what each category reads (copies and textures miss on every
line, the vertex data is prefetched with dcbt, Halo's own walks miss); the hazards come from the static counts.

| category | ms | fetch | data | branch+TLB | hazards | execution |
|---|---|---|---|---|---|---|
| guest code + recomp calls | 19.3 | 5.8 | 2.5 | 1.0 | 2.5 (float 1.5, EA 0.6, globals 0.4) | 7.5 |
| draw path | 18.8 | 1.9 | 2.3 | 1.1 | 0.3 (fdiv, float moves) | 13.2 |
| copies, textures, paging | 7.2 | 0.7 | 3.2 | 0.2 | - | 3.1 |
| kernel, audio, clock, libogc, I/O, other | 8.1 | 1.3 | 0.8 | 0.5 | 0.6 (dcbf, sync/isync) | 4.9 |
| play harness and plugin | 2.6 | 0.3 | 0.2 | 0.1 | - | 2.0 |
| idle | 2.0 | | | | | |
| **total** | **58.0** | **10.0 (17%)** | **9.0 (15.5%)** | **2.9 (5%)** | **3.4 (6%)** | **30.7 (53%)** |

### 5. d40

The earlier build's d40 play: 135 ms a frame median (98 M cycles), the GPU done at 105 ms, CPU-bound, CPI 2.07, load-miss
cycles 16.0%, L1D 7.8/ki, L2 data misses 4.0/ki and instruction misses 6.0/ki (2.92/kc, that build's "hit/kc").
These are a10's per-instruction costs, so the cause split is a10's (fetch ~15-17%, estimated from the L2 misses;
data 16%, measured; execution ~55%). Its category split was never measured on the console (the earlier build's profile was
the load; these runs never reached d40). d40's FIFO carries 4.1 MB a frame against a10's 0.93 MB (the runtime's own
count), so its draw path is likely ~4x a10's 19 ms: ~75-80 of its 135 ms (~60%), an estimate until a d40
profile on the console measures it. That would put item 1 first for d40 and rule out item 4 there (d40's XF is already 22-70 ms a
frame on the GPU), and it leaves 30 fps out of reach.

### 6. The console against an instruction count, kernel by kernel

| what | the console (cycles, the microbench) | the instruction count's ratio |
|---|---|---|
| an x86 op in globals vs in registers | 4.33 / 0.66 = 6.6x | ~4x (12 instructions vs 3) |
| a float from LE memory vs a plain lfs | 8.0 / 1.75 = 4.6x | ~2x |
| a data line from MEM2 vs the L1 | 153 / 2 = 76x | 1x |
| a data line from MEM2 vs MEM1 | 153 / 49 = 3.1x | 1x |
| a code line from MEM1 vs the L1 (4 MB vs 16 KB of code) | 51 / 4 = 12.7x | 1x |
| sync, dcbf of a dirty line | 10.5, 16.5 cycles | 1 instruction |

An instruction count is blind to ~32% of the console's frame (fetch and data misses), to MEM1 against MEM2 and to
code size, and it under-charges the guest code's memory-heavy mix. It ranks only the ~53% that is execution (an
instruction cut there is ~1 cycle on the console). Misses, placement and size are ranked by the console's counters:
fetch-miss and load-miss cycles, the L2 misses per 1000 instructions and the frame time, all from the same blocks.

### 7. Notes for the next console run

- The bundle's a10 profile has to start once the fight is going and end before any token timeout.
- Counters: see docs/broadway-counters.md (block sums with `raw 1`, the same scene across runs). `cpu_groups 8191` adds
  the lat groups, which measure item 5's MEM2 share instead of estimating it.
- Console runs that would settle the open items: guest frame pools MEM2-first (item 5's slope), the yield-poll switch
  (item 3), the L2-pollution A/B (item 7), and bench_pipeline with `le_float_sep` (item 6).
