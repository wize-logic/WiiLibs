# xbox/runtime/recomp: the runtime header for recompiled Xbox code

`recomp_types.h` is what the C that xboxrecomp's lifter generates includes (`#include
"recomp_types.h"`): the register model, the guest memory macros (`MEM8` .. `MEMD`, `MEMF_SET`,
`MEMD_SET`, `XBOX_PTR`), the x87/SSE/MMX state and the helpers the lifter names. It is upstream's
template (`xbox/recomp/templates/runtime/recomp_types.h`, MIT, Copyright (c) 2026 sp00nz
and contributors) with WiiLibs' patches applied and these changes, so the generated code is right on
a big-endian host (the Wii's Broadway, and 32-bit PowerPC Linux under qemu-ppc for tests) as well as
a little-endian one:

- guest memory holds the x86's little-endian bytes, read and written through one-member structs with
  `scalar_storage_order("little-endian")` (`lwbrx`/`stwbrx` on PowerPC), `volatile` and `may_alias`;
  float and double stores go through the integer bits (`MEMF_SET`, `MEMD_SET`), always inline
  (`WL_XB_EA_CALL` leaves GCC the choice);
- `XBOX_PTR(a)` is `WL_XB_EA(a)` plus `g_xbox_mem_offset`, or plus nothing with `WL_XB_EA_BASE_ZERO`
  (the Wii). `WL_XB_EA(a) = (a & 0x0FFFFFFF) | ((a >> 3) & 0x10000000)`: user space keeps its
  address, the contiguous window 0x8xxxxxxx and its alias 0xFxxxxxxx land at 0x1xxxxxxx (an
  `rlwinm` and an `rlwimi` on PowerPC, always inline: about 8% more lifted code than GCC's -Os call of
  an out-of-line copy, which took 9-10% of Halo's time on the Wii; `WL_XB_EA_CALL` brings the call
  back for a title short of memory);
- `RecompXmm` and `RecompMmx` have little-endian storage, so their lane views overlay as on x86;
  the packed float arithmetic copies the lanes to host order first and is always inline, and
  `XMM_SHUFFLE` moves lanes as bytes; `XMM_SHUFFLE`, `XMM_SCALAR` and the SIMD loads and stores
  (`XMM_MEM`, `XMM_STORE`, the movlps/movhps halves, `MMX_MEM`, `MMX_STORE`) are always inline too;
  the MMX loads and stores move the 8 bytes through a `uint64_t` and a byte swap
  (`RECOMP_MMX_LE64`), which keeps the register in registers (a copy of the union itself went
  through the stack at every access);
- `lock xadd`/`lock cmpxchg` (`RECOMP_ATOMIC_ADD32/CAS32`) byte-swap around a compare-and-swap loop;
- `RECOMP_TLS` is empty: the registers are plain globals;
- `RECOMP_FP_PC` (x87 precision control at 24 bits) rounds inline when the result is a normal float
  and calls the exact slow path, out of line, otherwise; `RECOMP_FP_PC_CW` is the same with the control
  word as an argument (a function lifted with `--x87-locals`, patch 0013, passes its local copy);
- `RECOMP_FLDCW` (an `fldcw`'s value, in code lifted with `--x87-pc53`, patch 0056) calls
  `recomp_fldcw_seen` for a PC=24 value, and for every value while `g_recomp_fldcw_watch` is set; the
  header's weak stand-ins are replaced by the runtime's (`xbox/runtime/fpstate.c`: the switch `x87watch`);
- the indirect-call trace ring and counter exist only with `WL_RECOMP_ICALL_TRACE`;
- an indirect call or jump resolves its target with one call, `RECOMP_RESOLVE` (`wl_xb_lookup`),
  not three: the runtime caches the answers in front of the generated binary search;
- `MMX_CVT_F2I` rounds independently of the host's rounding mode;
- the MMX helpers work on the register's two 32-bit halves, inline at every site (also at -Os),
  with SWAR lanes where that is exact and branch-free saturation; the packs only move bytes when
  every lane is in range; the float-to-integer conversions (`MMX_FROM_PS`, `XMM_CVT_PS2DQ`,
  `recomp_cvt_si32`) take a fast path where the value is in range and MXCSR rounds to nearest or
  the instruction truncates (a float's bits in integer registers; `fctiwz` for a double). The same
  answers as upstream's helpers (`test_xbox_recomp_mmx`); Burnout 3's video colour conversion
  block: 3423 instructions to 968 (ppc-be). `RECOMP_MMX_OLD` keeps upstream's helpers;
- in code built for size (`__OPTIMIZE_SIZE__`: a title's units at -Os, not its hot unit) `PUSH32` onto
  `g_esp` (every direct call's return address) calls one small function per unit,
  `recomp_push32_esp`, instead of eight inline instructions: 348 KB less of Halo's DOL;
  `RECOMP_NO_PUSH32_CALL` keeps it inline;
- in the same code a loop's safe point (`RECOMP_BACKEDGE`) is a call of `recomp_backedge`, and an
  indirect call or jump (`RECOMP_ICALL*`, `RECOMP_ITAIL`: range check, lookup, tail call, failure
  paths) a call of `recomp_icall_pop`, `recomp_icall_to` or `recomp_itail`, when no trace, feedback,
  ABI check or call profile is on: 248 KB less of Halo's DOL; `RECOMP_NO_BACKEDGE_CALL` and
  `RECOMP_NO_ICALL_CALL` keep them inline;
- on PowerPC, in the same code, a guest address that is not a constant goes through a branch to a
  stub for the register pair, `wl_xb_ea_<d>_<s>` (the transform's two instructions and a `blr`, one
  copy in each object: below), and a constant pushed onto `g_esp` is a data word after a branch to
  `recomp_push32_word`: about 400 KB less of Halo's DOL together; `RECOMP_NO_EA_STUB` and
  `RECOMP_NO_PUSH32_WORD` turn them off;
- the stubs whose callers keep values in volatile registers across the branch (`wl_xb_ea_<d>_<s>`,
  `recomp_fp24_<d>_<s>`, `recomp_fp24_keep`) are local to each object, a copy in each unit that uses
  one: a shared copy could be linked into the other memory (a big title's cold units in MEM2), and the
  linker's long-branch stub on the way changes r12 and CTR (Midnight Club 3's first static constructor
  counted its loop in CTR and wrote past its image). About 160 KB more of MC3's MEM1, 390 KB less of
  its MEM2 code; `RECOMP_STUBS_SHARED` shares them again (one title-wide copy each, safe only with
  all code in MEM1). Test: `xbox_recomp_local_stubs`;
- the guest stack's integer accesses (`MEMxx_SP`, so `PUSH32` and `POP32`) are not `volatile`: GCC
  forwards a value stored to a stack slot to its reload and loads a slot once where nothing between
  can change it (a guest stack is its own thread's, and the guest lock changes hands only in a call
  or at a device access or page-in, where no other thread's code touches the running frame): 1.1%
  of the instructions of Halo's hot unit; `RECOMP_STACK_VOLATILE` makes them volatile again;
- the SSE loads and stores (`XMM_MEM`, `XMM_STORE`, the movlps/movhps halves) map their address once
  and add the lanes' offsets on the host side, and the `--mem-disp` forms patch 0025 writes for the
  float stores and the SSE and MMX accesses (`MEMF_SET_D`, `MEMD_SET_D`, `XMM_MEM_D`, `XMM_STORE_D`,
  `XMM_LOAD_LOW_D`/`HIGH_D`, `XMM_STORE_LOW_D`/`HIGH_D`, `MMX_MEM_D`, `MMX_STORE_D`) map the base
  once and add the displacement there too, as `MEMxx_D` (an MMX copy loop of Halo's 13% fewer
  instructions);
- GCC only: `#error` when the compiler lacks `scalar_storage_order` (clang ignores it).

The header is **generated**: `gen_recomp_types.py` patches the vendored pipeline in a scratch
directory and rewrites the template; each edit is anchored on the template's own text and fails
loudly if upstream changes that part. Regenerate after a sync (`python3
xbox/runtime/recomp/gen_recomp_types.py`) and review the diff; `ctest -R xbox_recomp_header_current`
fails while the committed header and the generator disagree. Generating instead of hand-keeping it
means an upstream fix to a helper arrives with the sync, and the conformance net
(`xbox/tests/recomp/conformance.py`) checks the result against the x86 CPU.

Compile generated code with `-ffp-contract=off -fno-strict-aliasing -w` (and `-Os`; on the Wii also
`-mcpu=750 -meabi -mhard-float -msdata=eabi -DWL_XB_EA_BASE_ZERO`). `wl_add_xbox_title`
(`cmake/WiiLibs.cmake`) does.

## The runtime ABI

What the generated code needs from the program it is linked into. WiiLibs' Xbox runtime
(`WiiLibs::xboxrt`) defines these; `xbox/tests/recomp/title/stub_runtime.c` is a do-nothing stand-in
for link tests. Measured with `nm -u` over every object of a full retail title (Halo, 7,493 functions)
and the synthetic test title, and read from the header's declarations.

### Always

Data (plain globals; `RECOMP_TLS` is empty). The runtime saves and restores all of them when it hands
the guest lock from one guest thread to another.

| Symbol | Type | What |
|---|---|---|
| `g_eax` `g_ecx` `g_edx` `g_ebx` `g_esp` `g_esi` `g_edi` | `uint32_t` | the integer registers (`ebp` is a local in each function) |
| `g_ebp` | `uint32_t` | the frame published to frameless callees |
| `g_seh_ebp` | `uint32_t` | the frame `__SEH_prolog`/`__SEH_epilog` hand over |
| `g_fs_base` | `uint32_t` | linear base of `fs` (the guest thread's TIB); added to every `fs:` address |
| `g_df` | `int` | EFLAGS.DF (string instructions' direction) |
| `g_eflags` | `uint32_t` | EFLAGS as `pushfd`/`popfd` see it (`recomp_pushfd`/`recomp_popfd`, upstream v0.15.0): the arithmetic flags published into it before a `pushfd`, the rest kept; 0x202 at reset |
| `g_fp_stack` | `double [8]` | the x87 stack |
| `g_fp_top` | `int` | the x87 TOP |
| `g_fp_control_word` | `uint16_t` | x87 control word (precision and rounding control) |
| `g_fp_cmp` | `int` | last x87 compare: -1, 0, 1, 2 unordered |
| `g_fp_cc` | `uint16_t` | x87 condition codes for `fnstsw` |
| `g_mxcsr` | `uint32_t` | SSE control and status (0x1F80 at reset): `stmxcsr`/`ldmxcsr`, and its rounding control steers `cvtss2si`/`cvtsd2si` and `MMX_CVT_F2I` (upstream v0.14.0) |
| `g_xmm0` .. `g_xmm7` | `RecompXmm` | SSE registers |
| `g_mm0` .. `g_mm7` | `RecompMmx` | MMX registers (declared for every includer, not only generated code) |
| `g_xbox_code_lo` `g_xbox_code_hi` | `uint32_t` | bounds of the title's executable sections (`RECOMP_ICALL_IS_CODE`; 0 = allow all) |
| `g_xbox_mem_offset` | `ptrdiff_t` | host address of guest effective address 0 (host and ppc-be; not referenced with `WL_XB_EA_BASE_ZERO`) |

Functions:

| Symbol | What |
|---|---|
| `recomp_func_t wl_xb_lookup(uint32_t va)` | every indirect call and jump (`RECOMP_RESOLVE`): the three below in order (manual, generated, kernel), `NULL` when none answers; xbox/runtime's keeps the manual and generated answers in a direct-mapped cache |
| `recomp_func_t recomp_lookup_manual(uint32_t va)` | the title's hand-written functions by guest address, asked first by `wl_xb_lookup`; `NULL` when none (a title overrides it: make the runtime's default weak, or a hook); the same answer for an address all run long (a cache keeps it) |
| `recomp_func_t recomp_lookup_kernel(uint32_t va)` | kernel thunks (synthetic addresses 0xFE0000xx and up) |
| `void recomp_icall_fail_log(uint32_t va)` | an indirect call to code with no translation |
| `void recomp_icall_not_code_log(uint32_t va)` | an indirect call to an address that is not code (rate-limit it) |
| `void recomp_debug_service(uint32_t service, uint32_t arg_va)` | `int 0x2d`, the kernel debug trap (service 1 prints the ANSI_STRING at `arg_va`) |
| `void recomp_unimpl(const char *text, uint32_t va)` | an instruction the lifter could not translate was reached |
| `uint64_t xbox_ReadTimeStampCounter(void)` | `rdtsc`, at the Xbox's 733.33 MHz |
| `void xbox_Cpuid(uint32_t leaf, uint32_t subleaf, uint32_t out[4])` | `cpuid` (upstream v0.15.0 lifts it): the Pentium III's answers |
| `volatile uint32_t g_xb_attention`, `void wl_xb_safe_point(void)` | `RECOMP_BACKEDGE()` before every backward jump (patch 0008): when the flag is set (another guest thread or interrupt work waits for the guest lock) the loop gives way at its back edge. With `--x87-locals` and `--reg-locals` (patches 0013 and 0014, the driver's default) the x87 and integer register globals are not current at a back edge, nor at a device access the runtime emulates (the function holds them in locals), so whatever runs there must save and restore them around itself, as xbox/runtime's thread switch and interrupt work do with the whole register file, and interrupt work must run on a guest stack of its own (xbox/runtime's service thread's), not below a stale `g_esp` |
| `uint32_t wl_xb_port_in(uint32_t port, unsigned size)`, `void wl_xb_port_out(uint32_t port, uint32_t value, unsigned size)` | x86 `in`/`out`: upstream lifts them to `xbox_PortIn`/`xbox_PortOut` (v0.14.0), which the header maps to these |

From the C library and libgcc: `memcpy`, `memset`, `calloc` (only `recomp_dispatch_init`), libm
(`sqrt`, `floor`, `floorf`, `ceil`, `ceilf`, `trunc`, `truncf`, `fmod`, `frexp`, `ldexp`, `log`, `exp2`,
`sin`, `cos`, `tan`, `atan2`), libgcc's 64-bit helpers (`__divdi3`, `__udivdi3`, `__moddi3`,
`__umoddi3`, `__fixdfdi`, `__floatdidf`, `__floatundidf`) and, at `-Os`, its register save/restore
routines (`_savegpr_*`, `_restgpr_*_x`, `_savefpr_*`, `_restfpr_*_x`).

### Only when used

| Symbol | Needed when |
|---|---|
| `int32_t g_xbox_guest_cpu_preempt`, `void xbox_GuestCpuPreempt(uint32_t va)` | `--back-edge-yield` (upstream v0.15.0, off; WiiLibs' safe point is `RECOMP_BACKEDGE`, patch 0008) |
| `jmp_buf *recomp_setjmp_slot(uint32_t buf_va)`, `int recomp_guest_longjmp(uint32_t buf_va, uint32_t value)` | the lifter found the title's CRT `setjmp`/`longjmp` (Halo's retail XBE: not found) |
| `int g_force_return` | the title config passes `--force-return` |
| `void recomp_trace_enter(const char *, uint32_t)`, `recomp_trace_exit(...)`, `void recomp_trace_esp(const char *, const char *)` | the title config passes `trace_functions` |
| `volatile uint32_t g_icall_trace[16]`, `volatile uint32_t g_icall_trace_idx`, `volatile uint64_t g_icall_count` | built with `WL_RECOMP_ICALL_TRACE` |
| `void recomp_abi_violation_log(...)` | built with `RECOMP_ABI_CHECK` |
| `void recomp_call_profile_hit(uint32_t)` | built with `RECOMP_CALL_PROFILE` |
| `g_icall_guard_hits`, `g_icall_guard_misses`, `recomp_icall_feedback.h` | built with `RECOMP_ICALL_FEEDBACK` |

### Defined by the generated code, for the runtime

`recomp_dispatch.c` defines `recomp_func_t recomp_lookup(uint32_t va)` (binary search over a sorted
table, 8 bytes per function), `int recomp_dispatch_init(void)` (an optional flat table of one pointer
per byte of the code span: 7 MB for Halo, so the Wii should not call it), `size_t
recomp_dispatch_flat_bytes(void)`, `size_t recomp_get_count(void)` and `size_t recomp_call_all(void)`.
Every guest function is `void sub_XXXXXXXX(void)` (or its recovered name; the XBE entry point is
`xbe_entry_point`), declared in `recomp_funcs.h`, with its arguments on the guest stack and the guest
return address pushed by the caller.

### What the runtime must agree on

- the same `WL_XB_EA` transform for its memory map, and `WL_XB_EA_BASE_ZERO` on the Wii (defined by
  `wl_add_xbox_title` for the generated code and the title's own sources);
- guest memory little-endian, accessed with the same macros (or `wl_rd_le*`) in the runtime's own code;
- the register file above is one guest thread's state: plain globals, swapped on a thread handoff.
