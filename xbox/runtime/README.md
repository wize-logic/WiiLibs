# xbox/runtime: the runtime a recompiled Xbox title runs on

Target `wl_xboxrt` (alias `WiiLibs::xboxrt`) depends on `wl_platform` and `wl_base`. A title lifted from x86 to C
(xboxrecomp's pipeline; the generated code's header is `xbox/runtime/recomp/recomp_types.h`) runs on it: guest memory
at the Xbox's addresses with demand paging, devices behind faults, the register file the generated code reads,
guest threads under one guest lock, interrupts, the kernel thunk dispatcher, the MCPX's devices and the GPU's
interface, the USB controllers with the gamepads, a play harness that drives them from a script, a bench that
replays GPU captures, and crash reports. The kernel itself is `xbox/kernel`; the GPU model is `xbox/gpu`; the APU
model is `xbox/apu`. `wl_xb_boot_run` (`boot.h`) joins them, and `wl_xboxrt_main` is a `main` over it.

Headers: `mem.h`, `mmio.h`, `regs.h`, `thread.h`, `irq.h`, `thunk.h`, `crash.h`, `xbe.h`, `devices.h`, `usb.h`,
`pad.h`, `input.h`, `play.h`, `bench.h`, `boot.h`, `runopts.h`, and the decoders `ppc_decode.h` and `x86_decode.h`.

Builds on the Wii (the MMU backend), on the host and on ppc-be (a reservation and `SIGSEGV`). Every guest access is
little-endian whatever the host's byte order (`wl_xb_rd32` and the rest; the generated code's `MEM32` byte-reverses
in the access itself).

Provenance: `x86_decode.c`/`.h`, `usb_ohci.c` and `usb_xid.c` derive from xboxrecomp (MIT; `third_party/README.md`
lists them); `pad.c`'s mappings and `play.c` come from OpenCE-Wii (CC0).

## Addresses (`mem.h`)

A guest virtual address becomes an effective address with two instructions:
`WL_XB_EA(va) = (va & 0x0FFFFFFF) | ((va >> 3) & 0x10000000)`.

| Guest VA | EA | What |
|---|---|---|
| `0x00000000`..`0x0FFFFFFF` | the same | user space: the XBE image at `0x00010000`, stacks, heaps (`NtAllocateVirtualMemory`) |
| `0x80000000 + P` | `0x10000000 + P` | the contiguous window: physical page `P` (kernel memory, contiguous allocations) |
| `0xF0000000 + P` | the same as `0x80000000 + P` | the write-combined alias D3D uses |
| `0xFC000000` up | `0x1C000000` up | devices (`mmio.h`): never mapped, every access faults (a mirrored page aside: below) |

The host pointer is `g_xbox_mem_offset + EA` (`wl_xb_ptr`): 0 on the Wii, where the MMU maps the EAs, and the base
of a 512 MB `PROT_NONE` reservation elsewhere. Guest RAM is 64 MB of physical pages (128 for a debug kit); a user
page and its window alias are one page of memory.

- **Physical pages**: `wl_xb_phys_alloc(bytes, lowest, highest, align)` hands out contiguous runs from the top, as
  `MmAllocateContiguousMemoryEx` takes them. A pinned range over pages a user mapping holds moves those pages
  elsewhere first (contents and mappings follow): titles ask for fixed physical addresses just above the kernel's
  reserved bytes. The low `0x60000` bytes (the retail kernel's image) are lent only to a contiguous request nothing
  else satisfies (D3D's handle tables ask for a page below 16 MB once Halo has pinned `0x61000`..`0x19A6000`). The
  top 64 KB are kept for `MmClaimGpuInstanceMemory`.
- **Virtual memory**: `wl_xb_va_reserve`/`commit`/`decommit`/`release`/`alloc`/`query`/`protect` with the NT
  semantics the kernel's `Nt*VirtualMemory` exports need (64 KB reservation granule, `MEM_*` states).
- **Protection** (`mem.h`, the XDK's Memory Management section, VirtualAlloc and VirtualProtect): PAGE_READONLY,
  EXECUTE and EXECUTE_READ refuse stores, PAGE_NOACCESS every touch, PAGE_GUARD raises STATUS_GUARD_PAGE at the
  first touch and goes (one shot), NOCACHE and WRITECOMBINE only name a caching policy; a protect asks for
  committed pages only and changes none when one is not. On the Wii the MMU keeps it: a read-only page's PTE is
  read-only (PP 3; Broadway manual 5.1.4 Table 5-2), no-access and guard pages go to the DSI path at each first
  touch. Each departure is counted and let through (a guard page loses its guard), since nothing dispatches the
  title's exception handlers (`RtlRaiseException` is logged, not dispatched); `protcrash` makes it a crash report,
  `protold` maps every page read-write as before. The host records and counts, its mapping read-write. The census
  line ("protection: pages read-only N, no-access N, guard N, ...; requests N (window N); caught: ...") comes once a
  minute with the irq service's status, the first four departures with their VA and PC. The window (contiguous
  memory) keeps only PAGE_READONLY, per physical page (Halo's own protects make 4-5 MB runs of it read-only,
  `MmSetAddressProtect`), its requests counted apart; the old protection a protect returns there stays
  PAGE_READWRITE, as before.
- **Backends**: on the host and ppc-be, a memfd (or an unlinked file) mapped at the window and again per user page,
  released pages punched out. On the Wii, a hashed page table (segment registers 0 and 1, 64 KB..1 MB, a cache of
  the runtime's own tables) filled by the DSI handler on first touch from frame pools the boot code takes from
  malloc; frames are zeroed with `dcbz` when first mapped; a full PTE group evicts round-robin and the evicted page
  faults back in. An access that runs into a second page maps both on the first-touch path, as far as its
  instruction's width reaches (below).

### The Broadway's MMU under guest memory

The Wii backend (`mem_wii.c`, `dsi_wii.c`, `dsi_plan.h`) keeps the PowerPC MMU's rules for one processor; each rule,
where the code meets it, and how that is checked. Short names: **BM** the IBM Broadway RISC Microprocessor User's
Manual 1.0 (section, table, page), **PEM** IBM's PowerPC Microprocessor Family: The Programming Environments for
32-bit microprocessors (section, table, page as 7-63), **GE** the Gekko errata.

- **No BAT over the guest span.** BATs win over the page table and overlapping BATs are a programming error (BM 5.3
  p.197); libogc maps only 0x8/0x9 (cached) and 0xC/0xD (uncached) blocks, so EAs 0x00000000..0x1FFFFFFF translate
  through segment registers 0 and 1 and the page table; the other segments stay direct-store, where any access is a
  DSI (BM 4.5.3 p.173) and the previous handler reports it.
- **One set of memory attributes per frame.** Aliases share a page offset and their WIMG bits (PEM 5.1.4.2 p.5-7,
  5.1.5.1 p.5-8): a frame's user PTE, window PTE and the BAT view the paging code uses are all WIMG 0000 at the same
  offset (`pte_insert`, `wl_xb_mmu_frame_ptr`).
- **The table.** 64 KB minimum, aligned to its size, SDR1's mask from the size (PEM 7.6.1.2 p.7-51); the recommended
  PTEG count is at least half the frames mapped (Table 7-22 p.7-52). 256 KB by default (`htab_bytes`); the census
  line counts PTE evictions (0 in the console's runs).
- **No flush after a PTE store.** The table walk reads PTEs as cacheable coherent lines and writes R and C through
  the data cache (BM 5.4.1 p.198, 5.4.5 p.205), so the processor's cached stores to the table are seen without dcbst;
  only the zeroed table is flushed once at init.
- **Adding a PTE**: word 1, eieio, word 0 with V, sync (PEM 7.6.3.1 p.7-64): `pte_insert`, `mirror_pte_insert`.
- **Removing one**: V cleared, sync, tlbie, sync (PEM 7.6.3.3 p.7-66); tlbsync and its eieio are for
  multiprocessors only, and on Broadway tlbsync only waits on a pin (BM Table 2-67 p.123, 5.4.3.2 p.202). A full
  group's victim has its R and C taken first (`pte_drop`).
- **tlbie after every R or C clear.** A TLB entry keeps C and R is only recorded by a table search (BM Table 5-7
  p.198, 5.4.1.1 p.198), so `wl_xb_mmu_harvest`, `wl_xb_mmu_watch` and `wl_xb_mmu_look` invalidate the entry after
  clearing the bit, a sync before each (BM 5.4.3.2 p.202). One tlbie clears both ways of one of 64 sets in both TLBs;
  64 of them clear all (BM Table 5-5 p.195).
- **R and C are hardware-written bytes.** The processor sets them with unsynchronised byte stores, each in a byte of
  its own (BM 5.4.6 p.208, PEM 7.6.3 p.7-64), and R is cleared by a byte store (PEM 7.6.3.2.2 p.7-65): every clear
  is a byte store (`wl_xb_pte_clear_rc`: R bit 0x01 of the PTE's byte 6, C bit 0x80 of byte 7), so a C the
  processor sets between the clear's load and its store survives; and every clear runs with interrupts off under
  `wl_xb_mmu_lock`, where a DSI on guest RAM is a crash report rather than a page table changed mid-update.
  (`dsiold`: the word written back, no check.) Tested on the host: `test_xboxrt_dsi_plan`'s `rc_bytes`.
- **What sets R and C** (BM Table 5-8 p.199-200): stores, dcbz and dcbi set C (the write watch counts them);
  speculative accesses, dcbt and icbi set nothing, so a page nothing really touches is sealed by the look; a failed
  stwcx. sets C (a spurious, harmless remake).
- **Read-only pages are enforced.** PP 3 under Ks=Kp=1 makes a mirrored device page readable and a store a
  protection DSI (BM 5.1.5 Table 5-2 p.188); probed once at boot (`mmu_protects`), as R and C recording is
  (`mmu_selftest`).
- **Setting the segment registers and SDR1.** In real mode (`wl_xb_mmu_table_set`): SDR1 must not change while
  MSR[IR] or MSR[DR] is set and takes a sync before it; mtsr wants a context-synchronising instruction before and
  after (PEM 2.3.17, Tables 2-19 and 2-20 p.2-37/2-38): the rfi into real mode, sync, the two mtsr, isync (GE #3),
  sync, mtsdr1, isync, the 64 tlbie, sync, the rfi back. (`dsiold`: with translation on, as before. Nothing puts
  them back at exit: the runtime has no shutdown of guest memory.)
- **DAR and accesses across pages.** DAR holds the faulting instruction's EA, for an access that crosses into a
  faulting second page a byte in its first word (BM 2.1.1 p.55, PEM Table 6-9 p.6-25), and such an access is
  restarted whole (BM 2.3.4.3 p.99). Both paths map DAR's page and, when the access's bytes from DAR on run past
  it, the next one; the width comes from the faulting instruction (`wl_xb_dsi_width`: lmw/stmw up to 128 bytes, the
  string forms, FP and paired-single loads and stores, a cache-block operation's own 32-byte block). A fault whose
  pages are all mapped already would fault again on its retry: the fast path says so and the slow path, finding
  them still mapped, reports a crash with the instruction, its width and DSISR, instead of a silent freeze.
  (`dsiold`: 8 bytes from DAR, and the retry.) Tested on the host (`test_xboxrt_dsi_plan`: lmw across a page, lfd
  at 0xFFC, dcbz, a halfword at 0xFFF, the verdicts) and on the console (`wl_xboxrt_console`: `stmw_across_pages`,
  `lmw_across_pages`).
- **Exception context has no FP, no small-data base and no calls through a register.** The handler runs with
  MSR[FP] and MSR[RI] clear (PEM 6.4); under libogc a nested exception is fatal and a nested FP-unavailable loses the
  interrupted thread's FP registers, and the interrupted code's r2/r13 are used as they are. `wl_xb_dsi_fast`,
  `wl_xb_dsi_device_fast` and everything they reach are integer-only, and only the paging and device objects'
  code: `xbox/tools/check_exception_path.py` walks the call graph in the ELF and fails the Wii build of the console suite
  (`wl_xboxrt_exception_path`) on an FP or paired-single instruction, an r2/r13-relative access, a bctrl, blrl or a
  bctr that is not a jump table, or a function outside those objects. A title's Wii build runs it on its own ELF:
  `xbox/tools/check_exception_path.py --objdump <powerpc-eabi-objdump> --nm <powerpc-eabi-nm> --lib <libwl_xboxrt.a>
  --lib <libwl_platform.a> <title>.elf`.
- **The slow path keeps the interrupted state whole.** GPRs, CR, LR, CTR, XER, SRR0/1, FPSCR and f0-f31 are kept
  across the trampoline: each FPR as a double (stfd) and as its pair of singles (psq_st, GQR0 = 0), restored psq_l
  then lfd, as libogc's context switch keeps them, because stfd and lfd carry ps0 alone (BM 2.2.3 p.82-83) and the
  C code the slow path runs (device models, the paging core, interrupt work) may write any FPR, a callee-saved one's
  second half included (its prologue keeps the double only). Paired-single code that can fault there: the fused
  vertex forms (`xbox/tools/xbox_vsh_pairs.c`) read the guest's vertex arrays (window EAs, `wl_nv2a_phys`) with
  integer loads while their pairs are live; the colour words (`nv2a_color.h`) and `wl/gfx`'s routines read host
  arrays only. The frame is 0x2c0 bytes below the faulting stack. (`olddsifp`: f0-f13 as doubles, as before.)
  Tested on the console: `wl_xboxrt_console`'s `slow_fp_pairs` (f1-f5 and f14-f16 as pairs across a device read
  whose model writes them; Dolphin keeps ps1 across lfd, so only the console tells the two apart).
- **Its cost.** An exception, up to three rfi and a 30-register stmw/lmw (BM Tables 6-4, 6-8 p.237-244), and the
  FP save's 32 psq_st, 32 stfd and their loads: on the order of a thousand cycles before the device model; device
  writes are 60-830 a frame on the console. The fast path adds the instruction's decode (a load from the
  code and a few compares).

## Demand paging (`paging.c`)

The Wii has about 20 MB of frames for 64 MB of guest RAM (MEM2 and what MEM1 spares beside the DOL, less the host
side's `keep_free_bytes` and the GPU's texture arena; the boot logs the pools, `guest frames: N KB at ...`), and a
title touches more than that (Halo's menu about 34 MB; a level adds its 22 MB tag cache, 22 MB texture cache and
4 MB sound cache). When no frame is free one is taken back from a page and the page goes to a swap file, to be read
back on its next touch. The same code runs on the host and ppc-be under a frame limit, through `SIGSEGV` and
`mprotect`.

- **States.** A physical page is *zero* (no frame, no swap slot: never touched, freed, or given up while still
  zero; a touch gives it a zeroed frame), *resident* (a frame) or *swapped* (a slot in the swap file, read back on
  a touch). A resident page is dirty once it changed since its zero fill or its read back, and keeps its slot while
  it is clean, so giving its frame back costs nothing.
- **Victims: a clock over the frames** with the MMU's referenced and changed bits. Broadway's MMU sets R and C in
  each PTE (a store that hits a TLB entry with C clear searches the table to set it); a clean page's PTE is
  inserted with C clear. The runtime harvests R and C into its own flags whenever a PTE goes (a full PTE group, an
  unmap) and when the clock passes; clearing R also drops the TLB entry so the next use sets it again. Each page
  remembers the PTE group of its two PTEs, so the clock finds them without hashing. The init checks that the MMU
  records them (a page read, then written, with both clear); an MMU that does not gets logged fallbacks: without R
  a page's use is its fault (the clock drops its PTEs), without C every page mapped counts as changed. At each
  frame: a pinned page or one in I/O is passed; a page used since the last round gets its second chance; a clean
  page gives its frame back at once; a dirty one is left for a write. On the host the referenced bit is a fault
  (clearing it closes the page's EAs, the next touch opens them) and the changed bit too (a clean page is opened
  read-only, its first write faults and marks it).
- **Writes are batched; clean victims first.** The SD card is slow at small writes: the slow path gathers the
  unused dirty pages the clock passes, and only when a whole look finds no clean page writes up to 32 of them
  (128 KB) in one write to consecutive free slots, then takes their frames. A page read back by a thread's own
  touch is read alone (4 KB). One read back with the guest lock kept (a device's or the kernel's own access: the
  NV2A walks a vertex or texture buffer page after page) takes the file copies after it at the following offsets
  in the same read, up to 8 pages (32 KB) with frames had without I/O, clean and not marked used: the card's time
  is mostly its seek.
- **Nothing written or read that need not be.** A changed page found zero again when its batch is gathered becomes
  a zero page. A file read into guest memory (`wl_xb_copy_in`) overwrites whole pages: a swapped one among them
  forgets its slot first (`wl_xb_pg_discard`). A title that knows a buffer is dead says so with
  `wl_xb_va_discard`: its whole pages give back their frames and slots and read zero (Halo: the texture cache's
  pages a movie or a map's copy borrowed, when they come back to the cache).
- **File-backed pages.** The kernel's file reads (`NtReadFile`) tell the core which whole pages they filled from a
  file's bytes (`wl_xb_file_pages`): such a page is made clean and remembers its file and offset in place of a
  slot, so while unchanged it gives its frame back with nothing written and a touch reads it from the file again.
  The file is read through the title's own handle (a second handle on a file the title writes would disagree with
  the FAT driver's first about its clusters), so before its bytes change or the handle goes the pages forget it
  (`wl_xb_file_forget`: one without a frame is read back first, all are marked changed): a write through any
  handle on the file, a smaller size, a truncating open, a rename (every handle reopens) and a close. A program
  that writes a file the kernel has open behind its back says so first (`wl_xk_file_changed`: the play harness's
  checkpoint snapshots over `z:\savegame.bin`). The XBE's sections are loaded the same way (`wl_xbe_load_backed`:
  the boot keeps `default.xbe` open), so its x86 code and constants never go to the swap file; a page two sections
  share, or one with a section's zero tail, stays an ordinary copy.
- **The swap file**: `<the title's hard disk folder>/pagefile.sys` (`WlXbTitleConfig.swap_path`, "" for none), the
  guest RAM's size by default, grown once at boot (the card allocates its clusters then, not during play) and kept;
  its contents mean nothing across runs. Slots are pages; a bit map says which are taken, and a dirty page gets a
  new slot each time it is written. Without a swap file only zero and clean pages give frames back, and a touch
  that needs a frame when none can be had is a guest crash ("no frame left").
- **Laundering**. A look that finds a clean page after passing changed pages unused (8 at least)
  writes those too and keeps them in their frames, clean; the next round takes them like any clean page unused
  since, so a frame goes by its page's use, not by whether it is clean (before, the pages a title wrote once kept
  their frames while the clean ones in use were read back: JSRF's title screen in Dolphin, 1500 swap-ins a second).
  The DSI's fast path leaves a fault whose look meets an unused changed page to the slow path. The status line
  `paging evictions by how` ends with `laundered N (in W writes, kept clean)`. Switch `launderold`.
- **Frames leaving the paging** (`wl_xb_pg_retire`: the heap's loan given back, the shot reserve taken back). A try
  looks at its run first and is refused, nothing taken, when a page of it is in I/O or a frame of it is in a fault's
  hands; a pinned page (KeTickCount's) moves like a changed one. Before, a pinned page refused the run after the
  clean pages before it had lost their frames, and those frames, free again, went to the next faults: JSRF's loan
  kept its last 1024 KB, the heap's floor tried every vertical blank, and the pages in use were read back ~1000 times a
  second. The status line `paging frames retired` counts the tries, the refusals by why, the pages a refused try took
  and the pinned pages moved. Switch `frameretireold`. The host lends frames only with `WL_XB_LOAN_KB`; with
  `WL_XB_LOAN_FIRST=1` the loan holds the boot's first pages (KeTickCount's among them) and shows the old rule's
  churn: 9726 tries in 240 s, 59 418 pages evicted by refused ones, against 7 tries, all given, with the rule now.
- **Converted pages first.** A page a device converted (`wl_xb_phys_converted`: the textures of the translation's
  adapter, and of the Direct3D 8 replacement through `WlD3d8Memory.converted`) gives its frame back before the
  clock looks while it is not stored to since its conversion: at once when clean (a file's copy, a slot's, zero),
  written out first when changed (a title that loaded its textures and closed the file). Switches `texfirstold`
  (a file's clean copies alone, as before) and `notexfirst` (none).
- **The page cache.** A share of the frames (`WlXbMemConfig.page_cache_bytes`: none by default,
  `WL_XB_PAGE_CACHE_AUTO` a twelfth of a pool of 16 MB or more; `WL_XB_PAGE_CACHE_KB` on the host) holds pages packed small (`page_pack.c`, an LZ77 of the LZ4
  kind written for a 4 KB page): a page that gives its frame back clean with a copy (its file, a swap slot) is
  packed into a ring there too, and its next touch unpacks it instead of reading the card (`zcache_hits`). A page
  that does not pack into 3 KB is marked and not tried again until it changes; an entry goes with its page's copy.
- **Interrupts off.** The OS gives an application 100 us at most with interrupts off, and no long work there,
  so that the audio interrupt and the others are not held off (RVL OS guide ch. 7, p.49 printed; Broadway manual
  4.5.5, p.173). The DSI fast path and the MMU lock's sections change the tables and PTEs only: a page's packing
  for the page cache (about 42k instructions) runs with interrupts on. The fault's look stops at the first clean
  page it would pack and leaves the fault to the slow path, whose clock starts at that page (the same evictions
  in the same order; a fault the slow path may not take, without the guest lock or with interrupts off, still packs
  in place, counted as `in the fault`); the slow path evicts in its lock section and packs after it, from a frame no one else can
  take (`z_late`), and a batch's written pages pack before their lock sections. The backend measures each span
  (`wl_xb_pg_span`): the status line `interrupts off: lock longest N us, M of K over 100 us; fault longest ...`.
  Switch `packirqoff`: the pack inside the lock and the fault, as before. A fault's frame zeroing (128 `dcbz`)
  stays in the fast path: a few microseconds.
- **Fault paths (the Wii).** The DSI handler's exception context keeps the fast cases: a first touch with a free
  frame, a first touch that takes a clean page's frame (a look of at most 256 frames, no I/O), a resident page
  whose PTE was evicted from the table. A touch that needs I/O returns to the trampoline the device faults use, and
  `wl_xb_dsi_slow` runs the paging core in the faulting thread's own context, which holds the guest lock: it waits
  for the card there and the access runs again. A read back gives the guest lock up while the card works
  (`wl_xb_pg_touch`, `wl_xb_block_begin`), as an Xbox thread waits in its I/O, unless the touch is inside a kernel
  call (its C code expects the lock throughout), at DISPATCH_LEVEL, or in the deterministic mode. Inside a device's
  emulation it goes only when the device's model can be gated meanwhile (`wl_xb_mem_set_device_gate`): the GPU's
  adapter gates it as for GX's waits (the others' kicks, flips and vertical blanks wait or queue, its interrupt is held
  off, a texture lookup reads its texels again), as the Xbox's other threads run while its GPU reads memory; that
  read takes the file copies after the page in the same read as before, in transit with it. Switch `devfaultlock`:
  the lock kept there, as before. A kernel call brings its guest buffer's pages in first, where its state lets the
  lock go (`wl_xb_pg_kernel_touch`: `NtReadFile` before its card part, its pages covered whole not read back but
  their copies dropped; `NtWriteFile` each chunk before its copy), the lock given up as for the thread's own touch and
  the pages read ahead in transit with the page; its own accesses keep the lock as before. Switch `kernfaultlock`: the
  lock kept there, as before. The status line `paging I/O held:` gives the time and transfers with the lock
  kept by why (a kernel call, a device not gated, the thread's KPCR page, a nested give-up, every transit record
  taken, a thread that cannot give it up, a caller that keeps it). The page is in transit meanwhile: marked IO, its frame its own; a thread that meets it (a
  touch, a free, a move, a pin, a file's forget) waits for that read (with the guest lock kept: the reader needs
  only the card's lock) instead of reading it again or taking its frame. Every transfer on the swap file and the
  files is made under the card's lock (`wl_xb_card_lock`). The table changes run with interrupts off a step at a
  time, so the fast path on another thread (a PTE reload of a pinned page) sees them whole. A slow-path touch from
  a thread without the guest lock, or with interrupts off, is a crash report that says so.
- **Re-entrancy.** The NV2A and APU models and the kernel read guest memory through host pointers under the guest
  lock; any of their accesses may fault and swap in the middle of a device's emulation (itself inside the
  trampoline: the trampoline nests). That is safe because the paging code never touches guest EAs (it reaches
  frames through the cached BAT view on the Wii, a second mapping of the RAM object on the host), its file I/O goes
  through its own buffer, and the kernel's own file I/O only touches guest memory outside the card's driver (its
  bounce buffer). A pointer the host holds stays valid when its page goes: the next access faults it back in. The
  only thing a fault must not take is the other page of an access across two, which it keeps.
- **Pinned pages** (`wl_xb_mem_pin`): never evicted; at most half the frames. The runtime pins `KeTickCount`'s
  page (the service thread writes it without the guest lock). Nothing else needs it: the fault path's own state
  (host stacks, the DSI frames, the tables) is host memory; guest stacks and TLS are touched only by their thread,
  holding the lock; no DMA reads guest memory (file I/O goes through bounce buffers, GX gets textures and vertices
  from host-side copies, the audio output from a host ring). A backend that lets a DMA or an unlocked thread read
  guest memory pins it.
- **The write watch** (`wl_xb_phys_watch`, `wl_xb_phys_written`): whether a range of guest memory was stored to
  since a stamp, from the same C bits, so that a cache of something made from guest memory (the GPU's converted
  textures) need not read or hash it again. Each page has a write epoch, set from a global count when a store to
  it is seen (a C bit harvested anywhere, the host's write fault) or its bytes change otherwise (freed, moved);
  arming harvests and clears the pages' C bits (with the `tlbie`: the TLB keeps C too) and takes the count; a look
  harvests and clears them again and compares. A watched page's PTE never carries C ahead of a store, and the host
  opens a watched page for writing only on a write. A swap-out and read back keep the page's bytes and its epoch.
  Where the MMU does not record C, and for a pinned page on the host (open for writing for good), the caller
  compares the bytes. Off: `oldwatch` (`xbox/README.md`, "Off switches").
  Answers kept (`wl_xb_watch_gen`, `wl_xb_phys_written_kept`, `wl_xb_window_written_kept`): a look that finds
  nothing written and leaves every page of its range with no mapping a store passes unseen gives the watch's
  generation and the range's region bits (32, each for every 32nd 128 KB region), and its answer holds while the
  generation stays, or while it moved for no page of those regions. The generation moves for a page when the page,
  closed so, gets a mapping again or is seen changed (freed, moved), when arming brings its old epoch up, and when a
  user VA it backed is given other pages; a store through a page that is still open does not move it (no kept answer
  covers that page). The GPU's caches ask at every draw (d20: some 3,000 times a frame) while it moves 18 times.
- **Statistics.** `WlXbMemStats` (evictions, the clean ones, those made in the fault and those found zero,
  swap-ins and those a file read spared, swap-outs and their write calls, bytes, time in swap I/O, slots), two more
  `[xbirq] status:` lines every 10 s when paging (`paging` and `swap`), and a `thrashing:` warning when more than
  128 pages a second (512 KB/s) are read back (`wl_xb_mem_watch`, once a second on the service thread).
  `status: paging returns by evictions between:` (since 2026-10-30, after a console run's "0 of 8717 frames free, 70k
  evictions") counts every page that got a frame again by how many evictions came between its loss and its
  return (<256, <512, ... <8192 frames, more): the clock is close to LRU, so the returns under N are what a pool
  larger by N frames would mostly have kept, and a converted page back under a few hundred went while still in
  use; then by who brought it back (a guest thread's own code, a kernel call, a device's model, a read ahead,
  no guest thread holding the lock).
- **The integrity check** (the console drew texels the replay of the same commands does not, and a lightmap texel
  read all zero in guest memory on the Wii alone). A page that loses its frame with its bytes kept elsewhere (a
  clean page and its copy, a page written to the swap file, a page found zero) has its bytes hashed then, after
  its unmap, and the bytes it gets back (zero fill, page cache, swap file, its file, a read ahead) are hashed and
  compared: a store the C bits missed, a slot written over, a file changed under its copies, an unpack or a read
  into the wrong frame all differ. On the Wii a frame keeps its bytes after its page went (the BAT view): the
  frame is hashed again when it is used next, so a store after the unmap (a stale TLB entry or PTE, a DMA, a
  writer outside the MMU) and a zero page that was not zero by then differ too; a batch's frames are compared
  with the bytes written once the write is over. Status lines every 10 s (`page check: N pages hashed going;
  back ...` and `page check: N bad (...)`), one `page check: BAD page ...` line for each difference (at most 8 a
  time: the page, its VA, how it went and how many evictions before, how it came back, its copy, the hashes, its
  zero words and first words, the thread), each told to the flight recorder as a coherency fault (kind 1 back
  wrong, 2 changed after its page went: kept with its frame, an automatic set). Cost: a 4 KB hash (integer
  only) at each eviction, return and frame reuse. Off: `pagecheckoff` (`WL_XB_PAGECHECKOFF=1`). Tested by
  `test_xboxrt_paging` (every return compared and right; four guest threads writing pages over three times the
  pool while a gated device model reads a file's pages and the card is held; a store no fault saw, lost from a
  file copy, a swap slot and a zero page, and a swap slot written over, each caught) and `wl_xboxrt_console`
  (`page_check`).
- **The host at the Wii's size.** `WlXbMemConfig.frame_limit_bytes` (`WlXbTitleConfig.frame_pool_bytes`, or
  `WL_XB_FRAME_MB` / `WL_XB_FRAME_KB`) pages a host run as the Wii would ("Environment variables" gives the
  imitation of the Wii's memory).

Checked by `test_xboxrt_paging` (host, ppc-be) and, on the console's MMU, `wl_xboxrt_console.dol` ("Tests").

## Devices and faults (`mmio.h`, `ppc_decode.h`, `x86_decode.h`)

`wl_xb_mmio_register` claims a range of guest VAs above `0xFC000000` with read and write callbacks (sizes 1, 2, 4;
8 splits in two). A guest access there faults; the fault handler decodes the faulting host instruction, calls the
device, writes the result into the interrupted registers and resumes after the instruction:

- the Wii: the DSI handler's slow path, which leaves exception context through a trampoline (`dsi_wii.c`) and runs
  `wl_xb_dsi_slow` in the faulting code's own context, FP state saved; PowerPC loads and stores of D and X forms,
  byte-reversed ones, update forms (`ppc_decode.h`);
- the host: `SIGSEGV` (`fault_posix.c`), with the x86-64 decoder (`x86_decode.h`, derived from xboxrecomp's
  `mmio_decode.h`) on x86-64 and the PowerPC one on ppc-be. The handler notes the faulting host PC first
  (`wl_xb_mmio_fault_pc`), so a device's trace can name the translated function that made the access.

**Mirrored pages** (`wl_xb_mmio_mirror`): a page of registers whose reads have no effect and change only by the
guest's writes to it is kept as a copy the guest reads as memory: the NV2A's PFB page (D3D's kick reads the
write-combining buffer's register, writes its flush and polls it) and the APU front end's first page (the free
count DirectSound reads before each batch of methods). The device's own reads fill it; the written word is read
again after each write, which still faults and goes to the device. The host and ppc-be map it read-only; the Wii
puts a read-only PTE (PP 3) in when the MMU keeps a store out of one (a probe at the first mirror logs which), else
the read still faults and the DSI's slow entry answers it from the copy in exception context (no trampoline, no FP
state). A store a page lists as kept (`WlXbMmioFastStore`: the flush, done at once) is answered there too. Such an
answer is no device access: no safe point, no deterministic tick, so the deterministic mode mirrors nothing. The
status line every 10 s gives the faults a frame by register and by guest site (the host's; the Wii's the totals).
Off: `nommiomirror`. `WL_XB_MMIO_CHECK=1` on the host keeps every read the device's and compares it with the
copy (the status line's "mirror check").

**Every device access is a safe point** (`wl_xb_safe_point`, `thread.h`): once the device has answered, pending
interrupt work runs and a thread waiting for the guest lock gets it. A title that polls a register until an
interrupt moves a word in memory (D3D's fence wait) depends on it. A holder at DISPATCH_LEVEL or above (its KPCR's
IRQL) keeps the lock, as it keeps the console's one processor: the interrupts its IRQL lets in run at its safe
points, but no other thread runs and no DPC until it lowers the IRQL (DirectSound edits its voice lists so, with no
other lock). An access that is not to a device, or that the decoder refuses (`lmw`, `dcbz`, `lwarx`, FP), is a
crash report.

## The register file (`regs.h`, `recomp_symbols.inc`)

The generated code reads and writes globals: `g_eax`..`g_edi`, `g_esp`, `g_ebp`, `g_seh_ebp`, `g_fs_base`, `g_df`,
the x87 stack (`g_fp_stack`, `g_fp_top`, control word `0x037F` at reset and `0x027F` at a thread's start, `g_fp_cmp`, `g_fp_cc`), `g_xmm0`..`7`
(`RecompXmm`) and `g_mm0`..`7` (`RecompMmx`), little-endian unions, and the process globals `g_xbox_mem_offset`,
`g_xbox_code_lo`/`hi`, `g_force_return` and the indirect-call trace (`g_icall_trace`, `g_icall_trace_idx`,
`g_icall_count`). `recomp_symbols.inc` lists them once: `regs.c` defines them, `regs.h` declares them and builds
`WlXbCpu` (the per-thread part, saved and loaded when the guest lock changes hands), and
`xbox/tests/runtime/test_xboxrt_abi.c` compiles the list against the generated code's header so a type that differs does
not compile. `g_eflags` is EFLAGS as the lifter's `pushfd`/`popfd` see it (xboxrecomp v0.15.0's `recomp_pushfd`/
`recomp_popfd`; `0x202` at reset), kept per guest thread as `g_df` is; `thunk.c`'s `recomp_unimpl` does the 16-bit
`pushf`/`popf` through it, and `xbox_Cpuid` answers the lifter's `cpuid` as the Xbox's Pentium III.

## The functions generated code calls (`thunk.h`)

| Function | Provided by | What |
|---|---|---|
| `wl_xb_lookup(va)` | here | what every indirect call and jump asks (`RECOMP_RESOLVE`): the three below in order, the manual and generated answers kept in a direct-mapped cache of 4096 entries (the generated table is a binary search); kernel thunks are never kept, as their lookup names the slot the dispatcher runs |
| `recomp_lookup(va)` | the generated `recomp_dispatch.c` | VA to translated function. Referenced weakly here: generated code must be linked as objects (sources of the executable, or an `OBJECT` library), since nothing would pull it out of a static archive |
| `recomp_lookup_manual(va)` | weak default here | the title's hand-written functions: the default asks the hook set with `wl_xb_set_manual_lookup` (`WlXbTitleConfig.manual_lookup`) |
| `recomp_lookup_kernel(va)` | here | the kernel thunk slots `0xFE000000 + slot * 4`: the dispatcher pops the return address, makes the call a yield point, runs the export and pops its stdcall bytes |
| `recomp_icall_fail_log`, `recomp_icall_not_code_log` | here | an indirect call to nothing translated (rate-limited log) |
| `recomp_debug_service(service, arg)` | here | `int 2Dh` debug prints (an `ANSI_STRING`) |
| `xbox_ReadTimeStampCounter()` | here | `rdtsc` at 733.33 MHz, the retail console's (`KeQueryPerformanceFrequency` is its 3 375 000 Hz); a yield point |
| `recomp_setjmp_slot(buf)`, `recomp_guest_longjmp(buf, v)` | here | the guest CRT's `setjmp`/`longjmp` as host jumps, per thread |
| `xbox_Cpuid(leaf, subleaf, out)` | here (`thunk.c`) | `cpuid` (xboxrecomp v0.15.0 lifts it): the Xbox's Pentium III, family 6 model 8 |
| `recomp_unimpl`, `recomp_trace_*`, `recomp_abi_violation_log`, `recomp_call_profile_hit` | weak defaults here | the lifter's optional diagnostics |
| `wl_xb_port_in`/`wl_xb_port_out` | here | x86 port I/O: reads give 0 (the video encoder's field flag at `0x80C0`: progressive), writes are dropped |

The hook at loop back edges: `g_xb_attention` is non-zero while a safe point has work, and the generated code does
`if (g_xb_attention) wl_xb_safe_point();` (`RECOMP_BACKEDGE()`, patch 0008) before every backward jump, for a load
and a branch. A loop that polls plain guest memory has no device access or kernel call to stop at, and D3D has
several that wait for what an interrupt does (its flip throttle, its fence wait): without the hook they hold the
guest lock for good. A loop that its own counter ends needs none (the build-time switch `bounded_loops`). In the
deterministic mode the flag stays set, so every backward jump is a safe point that moves the virtual clock.

## Threads and the guest lock (`thread.h`)

The Xbox has one CPU, and titles rely on it. Each guest thread is a host thread (an LWP on the Wii, a pthread
elsewhere, with a host stack of twice its guest stack, 64 KB to 128 KB: translated frames are C frames), and one
guest lock, a baton passed by hand, decides which runs guest code.

- **Turns.** The holder gives the lock up when it waits (`wl_xb_wait`), ends, or reaches a yield point (a kernel
  call, an `rdtsc`, a device access) while a thread of higher priority is ready, or one of equal priority and its
  10 ms quantum is over. The next holder is the highest-priority ready thread, first come first served within a
  priority. A ready thread that has waited 30 ms (`starve_ms`) gets the lock at the holder's next safe point
  whatever the priorities, as NT boosts a starved thread.
- **Preemption** (`WlXbThreadConfig.preempt`, off in the deterministic mode): a thread back from the card's I/O
  gets the lock at the holder's next safe point for a quantum, as the console's I/O completes at its interrupt
  whatever runs; one of equal priority gets it once it has waited a quantum itself. Off: `nopreempt`.
- **Quiet safe points** (`wl_xb_thread_set_quiet_points`): while threads are ready but none can have the lock
  before a time a safe point names (none outranks the holder; the quantum's end and the waiters' starvation are
  that far off), the attention stays down until then, so a backward jump costs its load and compare instead of a
  whole safe point; new work raises it, and the service thread raises it when the window ends
  (`wl_xb_thread_quiet_due`). A device access's safe point is cut short the same way (`wl_xb_device_safe_point`).
  Off: `fullsafe`, `olddevpoint`.
- **Guest-side pieces.** `wl_xb_thread_setup_guest` gives a thread its guest stack (with a guard page), its KPCR
  (NtTib with the SEH chain end, StackBase/StackLimit, Prcb, IRQL, CurrentThread) and KTHREAD, and its TLS block
  laid out as xboxrecomp does (the slot XAPI reads at StackBase). `wl_xb_call_guest` calls guest code from C
  (stdcall or cdecl). `wl_xb_thread_create_host` runs a C routine as a guest thread (its own guest stack, KPCR and
  TLS, under the lock, not one of the title's threads): runtime code that reads guest memory, calls guest code or
  waits as a title thread would (the play harness).
- **GX's waits.** A thread that waits for the console's GPU gives the guest lock up while it waits once the wait's
  put-off textures are made (`nv2a_adapter.c`); the other threads' kicks, flips and vertical blanks wait for it.
  Off: `holdgxlock`.

- **The attention on the host.** The safe point clears the attention and then reads the ready queue; an enqueue
  writes the queue and then raises it. On the host's processors a load may pass an older store to another
  address (Intel SDM vol. 3A 8.2.3.4), so without a fence the clear could land after the raise with the queue read
  stale: the attention down with a thread queued, and a holder that only polls memory never giving way ("held off
  ... 0 safe points", then a stall). The host fences the clear (`wl_xb_attention_clear`), orders the enqueue's
  write before its raise, and the service thread raises the attention again after each 500 ms round of its wait.
  The Wii has one processor, whose own stores it sees in order (Broadway manual 3.3.3 p133): nothing changes
  there. Off: `oldattn`.
- **Every thread's FPSCR.** The guest threads are platform threads, and the boot thread is the main thread: all
  start with FPSCR 0 (IEEE, as the Xbox's SSE and x87; `wl/platform/hwcount.h`, `wl_fpscr_set_policy`), where
  libogc left NI 1 on the main thread alone. Off: `fpscrold`; `fpni` puts NI 1 on all of them.
- **The GPU path's FPSCR.** The NV2A model runs on whichever thread enters it (a guest thread's device write
  through the DSI slow path, the service thread's vertical blank, the play thread's bench), each with its own FPSCR
  (libogc's lazy FP context). The guest never reaches it: the x87 control word and MXCSR are guest state, read by
  the software rounding of `frndint`, `fist` and `cvtss2si` alone, and nothing in a title's image writes the FPSCR
  but libogc's start and FP context switch, the FPSCR policy, the PC=24 path's clear of OX/UX/FX, the DSI
  trampoline's put-back and `fpcatch` (a whole ELF's, every `mtfsf`/`mtfsb`/`mtfsfi`). Still, at each entry from
  outside the model the caller's FPSCR is saved, the known one put in its place and the caller's put back at the
  exit (`fpstate.h`), so neither a mode nor the GPU path's exception bits cross; the 10 s line `fpstate:` reports
  what each entry found and what the spans raised. A leaked rounding direction moves a vertex by a last bit (under
  0.001 px on screen: `test_xboxrt_fpstate`); only an enabled exception (VE, ZE in the ignore mode leave the target
  register unchanged; OE, UE wrap the exponent) could throw one. Off: `gpufpscrold`.
- **A new thread's x87 and SSE state.** The XDK does not say it; the kernel does: its thread-context set-up (kernel
  3944's, the nearest to XDK 3911, and every other kernel checked) zeroes the thread's FX save area and writes control
  word 0x027F (53-bit precision, round to nearest, every exception masked) and MXCSR 0x1F80, and the XDK's CRT start
  sets 53 bits again on the main thread and clears the exception flags; XAPI's thread start and D3D touch neither. So
  every guest thread, the boot thread too, starts at 0x027F with the status word clear (`new_thread`), where the
  processor's reset (`wl_xb_cpu_reset`: 0x037F, condition codes 0x4000) stood before. The double-backed stack
  computes the same for 53 and 64 bits; an `fnstcw` reads the other value. Off: `oldx87`.
- **An ended thread's host stack and condition.** A guest thread's host thread is joined, and its host stack and
  condition variable given back, once the platform says it has finished (`wl_platform_thread_finished`: libogc's
  FINISHED), at the service thread's round (`wl_xb_thread_reap`) or the next thread's creation; a wake or resume of
  the ended thread then signals nothing. A 2 s timer from the thread's last statement could free the stack while the
  thread was still on it (a higher-priority thread holding the processor through the window), and the condition was
  never given back: libogc has 64 for the whole program. The minute's status line "os pools" gives each pool's use,
  peak and refusals. Off: `reapgrace`.

**On the console's scheduler.** The guest threads are LWP threads of one priority (`WL_THREAD_PRIO_MAIN`), and
libogc 3, as the SDK's OS, does not time-slice equals (`wl/platform/README.md`, "The OS layer on the console"): the
10 ms quantum is the baton's alone, and a thread without the baton sleeps on its condition variable. The service
thread runs above them (`WL_THREAD_PRIO_NET`), a GPU waiter is raised to it while it polls, and the retrace relay
(`WL_THREAD_PRIO_AUDIO`) only turns the retrace interrupt's semaphore post into a vertical blank: nothing waits or
locks in interrupt context. After any block libogc resumes the first-created runnable thread of the top priority, not
the one it preempted (the SDK's order: OS guide 9.2, printed p.52): only the baton's holder is runnable among the guest
threads, so the order does not matter, except at a thread's end, which is why its host stack goes back only once
libogc marks it finished. The semaphores keep their maximum (`wl/platform/README.md`, "The OS layer on the
console"; off: `semnomax`).

Checked by `test_xboxrt_reap` (an ended thread's stack and condition kept while its host thread runs, given back
once it has finished; 24 threads one after another within a condition pool of 8 more than in use; a new thread's
x87 state; and the same with `reapgrace` and `oldx87`, the stack freed under a running thread and the pool run out),
`test_xboxkrnl` (threads under the lock, an ISR and a thread switch delivered to a loop that only polls
a device register), `test_xboxrt_attention` (the clear and the raise as a litmus over many rounds, wake-ups lost
unfenced and none fenced; a lost raise healed within the service thread's round), `test_xboxrt_stall` (a flush the
holder keeps the lock through is no stall) and the stall report ("What the log says").

## Interrupts (`irq.h`)

Interrupt lines (edge-asserted, or level sources a device answers), the kernel's handler for timers, ISRs and
DPCs, `KeTickCount` kept moving in guest memory, and the vertical blank (the retrace interrupt on the Wii, a
59.94 Hz timer elsewhere). The work runs with the lock held at the holder's next yield point, or on the service
thread (above every guest priority) when no thread runs or the holder hands it the lock at a safe point (never
from DISPATCH_LEVEL or above, where the DPCs would run in the middle of the holder's work). It always runs on the
service thread's guest stack: a device access can come in the middle of a translated function whose `esp` the
compiler has not stored back yet, so the interrupted stack is left alone. A guest thread that spins without a
kernel call, an `rdtsc` or a device access holds interrupts off unless the back-edge hook stops it (above); the
service thread logs which thread it is once it has waited a second for the lock ("held off", "What the log says").
The service thread queued for the lock goes back to its sleep unqueued when the holder's poll has just run its
work (`yield_if_due`; off: `oldservice`).

Work at each vertical blank beyond the GPU's (the controller ports, the USB frame tick, the play harness) is added
with `wl_xb_service_add_vblank_hook` (up to eight, run in order after the GPU's); `wl_xb_vblank_count` is the
guest's frame clock. A vertical blank raised while one is still pending merges into it, and `NtYieldExecution`
gives the lock only to a thread of equal or higher priority (the defaults; `newvblank` and `newyield` turn on the
alternatives: `xbox/README.md`, "Off switches").

A device with periodic work (the audio processor's frames) adds a tick (`wl_xb_service_add_tick(fn, user,
period_us)`, up to four): the service thread marks it due at its period and raises `WL_XB_SVC_DEVICE`, and the work
runs `fn` with the lock held before the kernel's handler of the same round, so an interrupt the device raised is
delivered at once. Like any work it runs at the holder's next safe point: a thread spinning on guest memory gives
the device its frames through the back-edge hook (DirectSound waiting for its GP command word does). While the
service thread waits for the lock, the holder's safe points mark the devices' ticks due in its place.

## The deterministic mode (`thread.h`)

`WlXbThreadConfig.deterministic` (`WlXbTitleConfig.deterministic`; the title-folder file `deterministic`, on the
host `WL_XB_DETERMINISTIC=1`) makes two runs of a title with the same input run the same guest code in the same
order and see the same times, so a failure seen once is seen again and a run can be bisected. The guest's clock
(`wl_xb_time_us`: `KeTickCount`, `rdtsc`, `KeQueryPerformanceCounter`, the interrupt and system times, timers and
wait timeouts, the vertical blank, the devices' counters, the audio processor's frames, the play harness's
presses) is then virtual:

- it moves on by a fixed cost at each safe point of the lock's holder: 40 ns a backward jump (`g_xb_attention`
  stays set, so every backward jump is one), 400 ns a kernel call or `rdtsc`, 400 ns a device access
  (`WL_XB_DET_NS=<jump>,<call>,<device>` on the host), kept as microseconds and the nanoseconds below one
  (`det_clock.h`: no 64-bit division at a safe point);
- when every guest thread waits, it jumps to what is due next (a vertical blank, a timer, a wait's timeout, a
  device's tick);
- the service thread does no work of its own: the vertical blank, ticks and timers come due at the holder's safe
  points, and the service thread is the idle thread, handed the lock only when no guest thread is ready;
- a wake, a new thread and a resume put the thread in the ready queue at once, at a point of the guest's, instead
  of when its host thread gets to run; quanta and the starvation boost count the virtual clock; preemption, the
  device pages' mirrors and the paging's lock hand-off are off;
- the system time starts on a fixed date and files report a fixed time.

The title runs as fast as the host lets it (a menu that waits for vertical blanks flies past), and host load does
not reach the schedule: what the host's clock still drives is only reported (the 10 s status lines, the stall and
freeze watches). Two runs of a script compare by their `do where` lines, screenshots, `WL_XB_AUDIO_HASH` and, on
the Wii, guest RAM (the play step `dump`). A run that differs is first suspected of sharing its hard disk folder
(`xbox/README.md`, "Running a title"). Off, `wl_xb_time_us` is the host's clock.

## The GPU and the MCPX (`devices.h`)

`wl_xb_devices_register_mcpx` registers the MCPX's devices: the APU (idle, its sample counter moving at 48 kHz),
AC'97 (idle, codec not ready, so `DirectSoundCreate` fails cleanly), the USB host controllers with the gamepads
(below), the NIC and the flash (idle).

**Audio** (`audio.c`, built when `xbox/apu` is): `wl_xb_audio_attach` puts xbox/apu's APU and AC'97 models over
the idle ones (the boot code does, unless `WlXbTitleConfig.audio_off`: the file `noaudio`, `WL_XB_AUDIO=0`), with
their interrupt lines (5 and 6, level sources) and a service tick every 4 ms that runs the APU's frames, moves the
AC'97's bus masters as far, and queues the stereo frames for the output. The title's own DirectSound drives the
models (`xbox/apu/README.md`): nothing in a title's code is replaced, nothing is title-specific.

- The Wii: the platform's audio output at 48 kHz (`wl_platform_audio_start`), fed from a ring of 85 ms. The tick
  keeps 32 ms queued ahead of the output, so the guest's audio clock follows the output's; a guest that falls far
  behind skips time rather than catching up. The tick waits for the guest lock, so one that comes later than the
  queue lasts leaves the output dry (silence the Xbox, whose APU runs whatever the processor does, never plays):
  the queue goes 16 ms deeper after each tick that finds it ran dry, to 80 ms, and 5 ms back after each 10 s
  without (`xbox/apu/apu.h`, `WlXboxApuQueue`; off: `audioqueueold`, a fixed 32 ms). The 10 s `queue:` line
  gives the depth, the silence played dry and the ticks that came after the queue had run out. Beside the tick a pump
  (`audio.c`, "The pump"; off: `audiopumpold`) makes the frames itself when fewer than 16 ms are queued, without
  the guest lock: the Xbox's APU runs whatever the processor does. It takes the APU's own mutex (every APU and
  AC'97 access and the tick take it; the level polls read the lines the last access left), runs at
  `WL_THREAD_PRIO_NET` and never blocks in a run, so on the console's one processor no guest thread takes a frame
  away while it reads; it runs only when the voice records, notifiers and the streams' segment entries have their
  frames (a sample page without one plays silence, counted); the AC'97 moves on at the next tick. A host with
  paging on has several cores: no pump there. The 10 s `pump:` line gives what it made. While the APU's line is up
  and a stream ran out of data, the pump waits for the guest's handler as long as 8 ms or more are queued
  (`wl_xbox_apu_waits_for_isr`; the Xbox's handler answers within the frame; off: `audioisrold`); an idle-voice
  trap stops only the front end's methods, so the frames go on while the handler is held off (`run_trapped`; off:
  `audiotrapold`; a console run's 122 dry blocks were holds that trapped). Every 100 ms the tick walks the sample pages
  the voices read in the next 2 s, brings the absent ones in and uses the others, and a method that starts a voice
  or gives it data brings its first pages in at once, so the pump's runs find them (`wl_xbox_apu_ahead_pages`,
  `wl_xbox_apu_marked_pages`; off: `audiolookold` for pass 6's look, `audioaheadold` for none). The 10 s `streams:` line tells starved frames that are
  gaps in a sound (data came again) from tails after its end, and gives the lists' length and the guest's refill
  time. The output keeps the SDK's audio rules (fade before stop, the
  console's mono setting, AESND's interrupts timed: `wl/platform/README.md`, "Audio output"); off: `audiostopold`,
  `audiomonoold`, `aidmawatchold`.
- The host (no sound device): frames follow the wall clock. `WL_XB_AUDIO_WAV=<file>` writes everything played to
  a 48 kHz stereo WAV (a valid file each second, whenever the run ends); `WL_XB_AUDIO_TRACE=<file>` logs every APU
  and AC'97 access with its value and the translated function that made it (`wl_xb_mmio_fault_pc`,
  `wl_xb_symbolize`); `WL_XB_AUDIO_HASH=<file>` writes running checksums of the APU's 32 mixbins and of the output,
  a line each second of audio: two deterministic runs compare line by line, so a change to the APU model that
  should not change the sound shows that it does not.
- Every 10 s an `xbaudio` status line: frames run (and silent), voices a frame, what a frame costs in nanoseconds,
  notifiers, traps, GP commands, starved stream frames, clipped samples, output underruns (the ring empty when the
  output asked: the guest's tick late), AC'97 buffers. On the Wii an `output:` line follows: the platform's blocks
  played and its silent ones, the longest fill, mono when downmixing, and AESND's AI DMA interrupts (gaps of 3 ms
  or more, the longest).

**The GPU** is behind `WlXbGpuOps` (`mmio_read`, `mmio_write`, `vblank`, `irq_pending`): `wl_xb_gpu_attach`
registers the 16 MB at `0xFD000000`, the vblank hook and interrupt line 3 as a level source. `gpu_stub.c` is an idle
NV2A (PMC boot id, PFIFO idle with GET following PUT, PTIMER, the PCRTC vblank interrupt). When `xbox/gpu/nv2a.h`
exists, `nv2a_adapter.c` puts xbox/gpu's NV2A model behind the interface instead (`wl_xb_gpu_attach_nv2a`), with
this API:

```c
WlNv2a *wl_nv2a_create(const WlNv2aConfig *cfg); // cfg->phys_ptr(user, phys, bytes), cfg->user
uint32_t wl_nv2a_mmio_read(WlNv2a *gpu, uint32_t offset, unsigned size);  // offset from 0xFD000000
void wl_nv2a_mmio_write(WlNv2a *gpu, uint32_t offset, uint32_t value, unsigned size);
void wl_nv2a_vblank(WlNv2a *gpu);
bool wl_nv2a_irq_pending(const WlNv2a *gpu);
```

`phys_ptr` returns `wl_xb_phys_ptr(phys)`, the window's host address of guest-physical memory. On the Wii that is
an MMU-mapped EA: the CPU may use it, GX and DMA may not. What the GPU draws and how it keeps GX's rules is
`xbox/gpu/README.md`; its switches are in `xbox/README.md`, "Off switches".

## The controllers (`usb.h`, `pad.h`, `input.h`)

Retail titles link the XDK's XAPI and drive the USB host controllers themselves: `XInputOpen`, `XInputGetState`,
`XInputSetState` and `XGetDeviceChanges` end in endpoint and transfer descriptors the title builds in its memory.
So the gamepads are hardware here, not a replaced API:

- **The host controllers** (`usb_ohci.c`, `usb.h`): two OHCI 1.0a controllers, `0xFED00000` on interrupt line 1
  and `0xFED08000` on line 9, behind the device faults. The registers keep their set/clear and write-one-to-clear
  semantics; the control, bulk and periodic lists are walked in guest memory (physical addresses through the
  window, little-endian), one done queue per pass and never while the driver owns the last, short IN packets as
  DATAUNDERRUN with the endpoint halted; the interrupt is a level source. The lists are walked at each vertical
  blank (one packet per interrupt endpoint: a report a frame) and, for control and bulk transfers, as soon as the
  title fills them or acknowledges a done queue, so enumeration does not wait for frames.
- **The gamepads** (`usb_xid.c`): a Controller S each (045E:0289, interface class 0x58 subclass 0x42): the standard
  descriptors, the XID descriptor and capabilities (XAPI's test of "is this a controller"), GET_REPORT, the 20-byte
  report on interrupt endpoint 1, rumble from endpoint 2 or SET_REPORT. Xbox port p sits on root hub port 3, 4, 1,
  2 as on the console; a pad is plugged in once the driver runs with the root hub's change interrupt on (its own
  scan clears an earlier change), one at a time, and unplugged when its port goes.
- **The gamepad as data** (`pad.h`): `WlXboxPad` (XINPUT_GAMEPAD's layout: a digital word, eight analogue buttons,
  two sticks), its report both ways, the rumble report, and the Wii's controllers mapped onto it as OpenCE-Wii's
  `xinput_wii_map.c` maps them, in the usual first-person layout (Halo's default; a title with other needs maps
  `WlRawInput` itself): the GameCube controller; the Classic Controller; the Wii Remote with a
  Nunchuk, whose IR pointer is the right stick (a dead zone in the middle, a squared ramp to full turn at the edge,
  `wl_pointer_turn`). Rumble (two 16-bit motors) is duty-cycled onto an on/off motor.
- **The ports** (`input.h`): each port's state is what the host's controllers press (the Wii's Remote, extension
  and GameCube controller of the same number; none on the host) laid over by what the play harness presses; port 1
  always has a controller, the others while the host has one, unless a script plugs or unplugs them. Rumble goes
  back to the host controller of the same number. `wl_xb_input_frame` runs at each vertical blank.

## The play harness (`play.h`)

A scripted player, so that runs without a person go through the menus, into levels and through them, and are
checked from their logs: OpenCE-Wii's `port/linux/src/test_input.c` (CC0) rebuilt for any recompiled title.
Started with a setting: `WlXbTitleConfig.play`, on the host `WL_XB_PLAY` (a host path after `script:`;
`WL_XB_PLAY_OUT=<folder>` for screenshots), on the Wii the first line of `<title folder>/play.cfg` or `play=` on
the command line:

| Setting | |
|---|---|
| `script:<file>` | the steps of a file (relative to the title folder, or absolute) |
| `bot:<seed>` | controller 1 plays as the bot (walks, turns, looks, fires every 3 s, jumps every 5, a grenade every 7) |
| `look:<seed>` | controller 1 only turns and looks up and down |
| `replay:<capture> [runs]` | the capture bench instead of the title (below) |
| `sdspeed:<file>` | the SD card's speed instead of the title ("Booting") |
| `sdwrite:<MB>` | the SD card's write speed by command size instead of the title ("Booting") |

The steps (play.h lists them with their arguments): `wait`, `frames`, `vblanks`; `press`, `hold`,
`down`/`up`/`release`, `stick`, `trigger`; `screen`, `focus`, `select`, `play`, `ticks`,
`checkpoint`, `until <predicate>`, `memory <address>[:size] [&mask] <op> <value>`, `peek`;
`do <action>`, `load <map>`; `bot`, `look`; a title's long steps (`objective 3600`); `log`,
`screenshot`, `shot` (the Wii: the picture the console drew, a BMP in `shots/`), `capture`; `player <n>`, `<n>: <step>`, `connect`, `disconnect`, `bot <n> <seed>`;
`repeat`/`end`; `quit`; `cadence` (below). Durations are seconds, `<n>f` frames or `<n>t` the title's ticks; a wait
gives up at its timeout (120 s unless given) and stops the script. Every line it logs starts with
`test_input:` (tag `play`): each step as it begins with the script's clock, what the title reports
as it changes (screen, focus, in or out of a game, checkpoints), and the end (`script finished`,
or `script stopped at line N (...): why` with what was shown).

- **Frames** run on a runtime guest thread (`wl_xb_thread_create_host`, priority 31) woken at each vertical blank,
  or, once a title calls `wl_xb_play_frame_point` from its own game loop (Halo does, through the generated code's
  trace hook), at that point, on the title's thread between two frames. Either way under the guest lock: a title's
  callbacks read guest memory and may call guest code (`wl_xb_call_guest`).
- **What a title registers** (from `wl_xb_title_setup`, a weak hook `wl_xboxrt_main` calls before the boot, which a
  title project's source replaces): text values (`screen`, `focus`), numbers (`tick`, -1 outside a game;
  `tick_rate`; `checkpoints`; `frame`; `menu`; `menu_busy`; `player_x_mm`..., logged with `log`), predicates
  (`play`, any `until <name>`), actions (`load`, any `do <name>`), long steps (`wl_xb_play_register_step`: begin, a
  frame callback that fills the controller and says running, done or failed, end; timed out at the line's last
  number, counted in the title's ticks in a game), and a per-frame hook.
- **Timing**: a press holds and releases for at least 100 ms, 4 reports to the title and 2 of its `frame`s each;
  the script's clock counts vertical blanks (59.94 a second, a stall of loading counted as a quarter second); in a
  game, holds and the bot count the game's time played (the title's ticks, which a revert to a checkpoint puts
  back but the time played does not), so a slower host moves as far, the bot's input at a given tick is the same
  on every run, and a bot that dies and is put back does not play the same death again. A bot step whose game time
  stands still ends after four times its length (and a minute) on the script's clock.
- **Progress**: in a game, a line a game minute says the time played (`played to tick N (the game's tick M)`);
  `xbox/tools/host_run.py` counts these ticks, and ends a run whose game stands still for 5 minutes.
- **Screenshots**: on the host wl/gxsoft draws the next two frames (the first may begin mid-frame) and the second
  becomes `<out>/<name>.png`; on the Wii a one-frame GPU capture (`<name>.cap`, for `xbox/tools/xbox_nv2a_replay CAP
  --png-gx DIR`). `capture <frames>` takes a longer capture on both. Either step waits for its capture to be
  written whole before the next step: at most 10 s for a screenshot, 5 s and a second a frame for a capture, then
  the script goes on and logs that it did. With paging the capture's guest memory goes to the file through a
  bounce buffer (`wl_xb_file_write`): the OS cannot write a page that has no frame.
- **The button** (`shotkey.h`): while the harness runs (a script on the console, `play.cfg` or `play=`; `play=free`
  runs it with the player's controllers for free play), a tap (let go within 1 s) takes a whole set of evidence about the frame on screen, at the harness's next frame: a
  GPU capture of the next two frames (`<out>/press_NN.cap`; `xbox_nv2a_replay CAP --png-gx DIR` makes its
  `frame_0001.png` a frame whole, while a one-frame capture, as `screenshot`'s on the Wii, has the scene without a
  HUD drawn after the title's flip, as Halo's), the console's picture of that same frame as `shot` takes it
  (`shots/press_NN.bmp`, the EFB as drawn; the host: `<out>/press_NN.png` through wl/gxsoft), the texture trace
  dumped whole when it runs (`textrace-<N>.txt` labelled `press_NN`, two frames on), and the title's action
  `where` in the log, after a line `button: press NN at T s since boot, frame F, flip P` (T from the runtime's
  first vertical blank: the console's clock counts from 2000; F the harness's frames, P the title's flips; NN
  counts the sets). The picture is asked for when the capture begins (its hook, `wl_xb_gpu_capture_on_frame`), of
  the second GX frame from there (`wl_gx_shot_request_bands`' frame index): the replay's frames are the presents
  its records make, in order, so its `frame_0001` and the picture are one frame, and comparing them tells whether
  the console drew the capture's commands (one run's picture was the frame before the capture's first, 50-99% of
  pixels apart). The line `set press_NN: capture from flip S (GX frame G next), its frames ended at flips F-1 and
  F (GX frames ended ...); the picture GX frame G+1: the replay's frame_0001, the same frame` stamps both (or says
  which differed); the shot's own line carries its GX frame. The picture's 1.2 MB are asked for at the press in
  bands of 16 rows (40 KB each), the step `shot`'s too: a console run's heap had 3.6 MB free in no block of 1.2 MB after
  its fifth press, and every picture after it was lost ("shot: no memory for 640x480"). The button is an input the title never sees: HOME on a Wii Remote or a Classic Controller (`pad.h` maps
  neither), or Z and Start held together on a GameCube controller (Black and Start to the title, but while a
  script plays the ports are the script's alone: `input.c`). Held 2 s it takes no set and the title leaves for
  the loader (the Homebrew Channel) as the step `quit` does, at the harness's next frame, or at once when no harness
  runs; held 1-2 s it does nothing (`test_xboxrt_shotkey` `hold`). One set a tap, a tap while a set is being written
  is not taken (logged), sets are at least 2 s apart, and a press that comes while one of the script's own
  pictures or captures is under way waits for it (10 s at most); the script's `shot`, `screenshot` and `capture`
  wait for the button's set in turn. It is noted in `wl_xb_input_frame` (each vertical blank) and taken in the
  harness's frame: nothing pressed costs a few loads a vertical blank and one test a frame. The host has no button:
  `WL_XB_SHOTKEY=1` takes a set 3 s after each level's first frame (the title's `tick` from below 0 to 0 or more),
  so `xbox/tools/host_run.py` tests the path.
- **The flight video** (`flightvideo.h`): the last frames the TV showed, whole (the XFB's 4:2:2, 640x480), kept by
  the video itself: 4 XFBs more than the display's (`wl_platform_video_set_ring`), each traded for the XFB handed
  back to be drawn, so no copy and no GPU time, 2.4 MB of memory had before the guest's frames. Every press of the
  button and every checker's fault (the totals of `fault_note.h`'s sources, the draw watch's among them, and the
  floating-point catcher's events, looked at in the harness's frame) ask for a dump: the ring held 3 frames presented
  later, written by the log's writer to `shots/<set>_fv.wlss` (a fault's `<run>_fv_NN.wlss`, one in 10 s and 20 a
  run at most) in the stream's format, let go once written. `xbox/tools/shotstream.py` reads it; "noflightvideo"
  turns it off, "flightvideo" holding a number sizes it. The host's ring (`WL_XB_FLIGHTVIDEO=N`) is fed with the
  software GX's display copies while a stream runs. Tests: `test_xboxrt_flightvideo` (the ring, the hold, the file,
  the faults' limits, wl/gxsoft's copies end to end).
- **Deterministic only in the deterministic mode** (above): otherwise the guest's clocks are the
  host's, so how many game ticks a frame runs depends on the host's speed; only the input is tied
  to the game's ticks.
- **Cadence**: `cadence wii|<n>|off [even|odd]` makes every frame at the title's frame point last at
  least n vertical blanks from then on (`wii`: the title's frame on the Wii, `wl_xb_play_set_wii_frame`, 4
  unless the title sets its own; Halo: 4); the frame sleeps at the frame point
  (`wl_xb_vblank_wait`) while the others run, as on a console too slow for the title's rate. The
  next section says why a comparison needs it.

## Comparing a host run with the console

The Wii's memory, the Wii's cadence and the deterministic clock on both: [../README.md](../README.md),
"Comparing a host run with the console".

### Estimates (`fpest.h`)

Broadway's fres, frsqrte, ps_res and ps_rsqrte are table estimates, "correct to a precision of one part in
4096" (the Broadway manual's fresx and frsqrtex); qemu computes them exactly, so a ppc-be or host proof of
code that refines one starts from a perfect estimate the console never gives. `fpest.h` models the
console's bits (the measured tables: worst 2^-12.36 for fres, 2^-12.40 for frsqrte) and its
single-precision multiply (frC to 24 fraction bits, frA whole, one rounding); the paired-single emulation
(`xbox/tests/gpu/vsh_ps_emulate.py`) runs on them, `test_xboxrt_fpest` measures each refinement with
them, and the Wii logs the processor against the models at boot (`nofpestcheck`).

Every estimate in the title's DOL (316, from its disassembly), and every place the original computed
what the console estimates:

| Where | What it makes of Broadway's estimate (ulps from the IEEE value) |
|---|---|
| the paired-single vertex programs (`xbox_vsh_pairs.c`): RSQ, 288 of the 316 with the fused forms' sphere roots | two single steps: 2, RSQ(1) 1 - 2^-24 (`rsqold`); now a single then a double step: 0 but 1 in 2^23 (1 within 2^-45 of a midpoint, or below 2^-125); 1 for 1 as XDK 3911's rsq page has it |
| the fused forms' sphere-map root (`pr_fused_root`) and `wl_nv2a_sphere_root` (`vertices_pack`'s 13) | 2 (texture coordinates: 2^-22 of a 1024-texel map) |
| `wl_nv2a_sphere_coordinates_double` (`nv2a_texture.c`), three double steps | 2^-51 relative |
| `wl_sqrtf_exact`, `wl_sqrt_exact` (`wl/gfx/gfx_sqrt.h`): sqrtf and sqrt wrapped (`--wrap`), the recompiled title's 353 fsqrt sites (x87, `RECOMP_FP_PC(sqrt(...))`), the vertex interpreter's and generated C's RSQ, a cube map's sphere map (`sphere_from_faces`) | 0: the IEEE root whatever the estimate within 6% |
| libogc's `ps_guMtxInvXpose` (the general layer's normal matrix, `gx_wii.c`), fres and one step | 1 |
| libogc's `ps_guVecNormalize`, `ps_guMtxRotAxisRad`, `ps_guMtxInverse` | 3, 3, 1 (not called) |
| the recompiler's rcpss, rsqrtss, rcpps, rsqrtps (`recomp_types.h`) | none in Halo; on the Wii an exact 1 / x and 1 / sqrt(x) where the Pentium III gave a 12-bit estimate (more precise than the Xbox, not less), on the host the host processor's own estimate |
| divss, divps, x87 fdiv, RCP and RCC (`fdivs`) | none: divisions |

No compiler-made estimate: devkitPPC's GCC emits fres and frsqrte only for -ffast-math with -mrecip,
which no build uses (the DOL's 316 are all the inline assembly above).

## The console's set-up (`setup.h`)

Every piece of evidence carries the set-up it was made in, so a check runs in the console's set-up and not in a
tool's defaults (earlier replays drew 4:3 while the console drew 16:9 narrow, and the rifle's moved compass could
not show in them). `wl_xb_setup_init` (boot.c, once the GPU is attached) reads it once: the video's choice (the
`[VIDEO]` line, the framebuffer, 16:9 and the 4:3 picture's columns, the EFB's columns the picture is drawn into, the
display copy's filter), every file of the title folder a build may read as a switch (the virtual ones of `switch=`
and `file=`, then the real ones of 256 bytes at most, with their text), the host's `WL_XB_*`, and the notes other
parts add (`wl_xb_setup_note`: the GX backend's configuration and arenas, nv2a_adapter.c). Each GPU capture carries
it as its first record (with the run-time switches as they are then and the build's commit: `nv2a_capture.h`), each
set and stream has it beside it (`play/<set>_setup.txt`, `shots/<stream>_setup.txt`), and the log has it once at the
start (`[setup]` lines, the switches several to a line, "v:" before a virtual one). `xbox_nv2a_replay` applies a
capture's by itself; `card_compare.py` finds a set's (the capture's, the file, the log) and refuses a replay drawn in
another.

## The capture bench (`bench.h`)

Console numbers for chosen spots of a title, without playing to them: a GPU capture (the play harness's
`capture <frames>` step, `WL_XB_CAPTURE` on the host; xbox/gpu's `nv2a_capture.h`, tens of MB for a few frames of a
level) replayed several times through the runtime's own GPU. The play setting `replay:<file> [runs]` (the file
relative to the title folder, 5 runs unless given) has the boot set up guest memory, the textures' arena and the
GPU as for the title, and then, instead of loading the XBE and starting the kernel and the entry point, run the
bench and leave with its code (the Wii's main then powers off where no loader started it):

```
play.cfg:  replay:play/a10_g1.cap 5
host:      WL_XB_PLAY="replay:a10_g1.cap 5" WL_XB_FRAME_MB=33 ./<title> <title folder>
```

Each run replays the capture through a fresh NV2A model (`wl_nv2a_replay_stream`) over the guest memory the title
runs in: the file is read 256 KB at a time (never held whole), its memory records written into guest-physical
memory through the window a 4 KB piece at a time where they differ (so the MMU's changed bits, the write watch the
texture cache checks through, see what the title changed and nothing more), its register writes driving the model
and the GX backend the title draws with (`wl_xb_gpu_nv2a_gx`), the frames shown. The converted textures are kept
from one run to the next, as from one frame to the next. Lines tagged `xbbench`: each frame's time (the GPU's part:
the model and the backend, without reading the file and putting its memory in; the draws' and the presents'
share), each run's time a frame with its phases (`pusher`: the model's methods and reads; `draws`, `clears`,
`present`: the backend's calls, a present waiting for the console's GPU to finish the frame; besides: `memory`,
`reading`), and a summary (the best run and the mean; the texture cache's counts; the paging's). The clock is the
time base on the Wii. `profile.txt` and `hwcount.txt` in the title folder arm the profiler and the counters for a
bench as for a title. Checked by `xboxrt_capture_bench` and `xboxrt_capture_bench_paged` ("Tests").

## The XBE loader (`xbe.h`)

`wl_xbe_parse` reads the image header (entry point and thunk table decoded with the retail or debug XOR keys,
sections, certificate, TLS directory), `wl_xbe_load` copies the headers and sections into guest memory through a
read callback (`wl_xbe_load_backed` leaves them file-backed: "Demand paging"), and `wl_xbe_resolve_thunks` fills
the kernel thunk table: a function export's slot gets `0xFE000000 + slot * 4` (`recomp_lookup_kernel`), a data
export's the address of its variable, and an ordinal with no body a slot whose first call is logged.

## Booting (`boot.h`)

`wl_xb_boot_run(&cfg)` brings it all up and runs the title: on the Wii `wl_mem` (heaps only: the rest stays
malloc's), the SD card, the log and the crash screen; the XBE's header; guest memory (the Wii's frame pools: the
two largest blocks malloc gives, less `keep_free_bytes` and `texture_bytes`; the host's frame limit, if any; the
swap file); the converted textures' arena (`texture_bytes`, 15 MB; `WL_XB_TEXTURE_MB` on the host); threads; the image; the kernel (`xbox/kernel`); the thunks; the MCPX devices and
the GPU (xbox/gpu's model when it is built in, else the stub); the service thread; then the entry point on a guest
thread of its own. It returns the process's exit code.

Before the frames take MEM1's rest, the boot has the hottest tables there (MEM2 is slower: RVL Programming Primer
6.1.3 p.89; 1T-SRAM's random access runs at full speed: GC Architecture Guide 2 p.I-9): one block with the page
table at its start (aligned to its size, SDR1's rule) and the guest memory's tables after it
(`WlXbMemConfig.tables_arena`: the core's, the paging's and the PTE hints, ~1.3 MB for 64 MB of guest RAM,
`wl_xb_mem_tables_estimate`; the block shrinks in place to what they took), and the vertex arrays' arena (1 MB, out
of the textures' when they keep 8 MB, as before). The frames get back from MEM2's block what MEM1 now holds for
them, so frames, textures and the heap's room are what they were. "memory placement: page table 256 KB in MEM1 ...;
guest tables N KB in MEM1 ..., N KB of the heap beside; vertex arena 1024 KB in MEM1" says where each went;
`tablesmem2` and `vcachemem2` (`WL_XB_TABLESMEM2`, `WL_XB_VCACHEMEM2`) put them back in MEM2. The GP's memory
counters see MEM1 only (man GXReadMemMetric): with the vertex arena in MEM1 its fetches count in `hwcount`'s GP
metrics; the textures' (MEM2) never do, so the GP's figures under-count texture traffic.

Two play settings run something else after guest memory and the GPU: `replay:...` the capture bench (above), and
`sdspeed:<file>` (a file in the title folder, such as `sdspeed:maps/a10.map`, or a path with its device) the SD
card's reads through libfat against reads straight from the card (`wl_fs_speed_compare`, `wl/platform/fs.h`): MB/s
and ms a read in the log, and the run ends; `sdwrite:<MB>` (16 when no number) the card's writes by command size
(`wl_fs_write_speed`): a file of that size made in the title folder through libfat, then written over in 32 KB,
128 KB, 512 KB and 2 MB writes through libfat and straight to the card, each pass's MB/s with the card's commands
it made and its bytes read back, the file removed.

`wl_xboxrt_main` is a `main` over it (host and Wii invocation: `xbox/README.md`, "Running a title"); it calls
`wl_xb_title_setup(&cfg)` first, a weak hook a title's own source may define. The build learns from a run: the seed
file (`<hdd folder>/recomp_seeds.json`) gets every indirect-call target that had no translated function, appended
to what the file holds, and `<hdd folder>/vsh_programs.inc` every NV2A vertex program the title draws with that is
not compiled in (`wl_xb_gpu_set_program_list`): a title config's `"vertex_programs": "hdd/vsh_programs.inc"` has
`wl_add_xbox_title` compile the list to C (`xbox/tools/xbox_vsh_codegen.c`), and the GPU runs those programs as
functions (the generated `wl_xb_title_vsh_natives`, weak here; `xbox/gpu/README.md`, "Vertex programs").

## Running a title

The title's folder, the files in it that switch things and the environment variables (`WL_XB_*`):
[../README.md](../README.md), "Running a title".

## Crash reports (`crash.h`)

A fault that is not a device access, an access the decoder refuses or `KeBugCheck` prints the guest address and EA,
the host PC and the translated function around it (`wl_xb_symbols`, a table a title may link, or a scan of the
dispatch table over the code range), the guest registers, return addresses found on the guest stack and the last
indirect calls, then stops (the stop screen on the Wii, `abort` elsewhere; `wl_xb_crash_set_stop` replaces it).

## Tests

- `xbox/tests/runtime/test_xboxrt_runopts.c`: the command line's options and `netrun.txt` (flag and settings files read
  through the file API and through the profiler's stdio loader, the play and net strings, the refusals, the order);
  `test_platform_net_stream` and `test_wii_net_run` (`tools/wii_net_run.py` against a pretend Wii) cover the stream
  and the PC side.
- `xbox/tests/runtime/test_xboxrt_mem.c`: addresses, aliasing, lazy backing, pinned allocations that move user pages,
  reservations, device faults through the host's decoder, the crash path (host, ppc-be).
- `xbox/tests/runtime/test_xboxrt_paging.c`: demand paging under a frame limit of 64 frames (host, ppc-be): zero pages,
  swap-outs in batches and swap-ins, clean pages going for nothing, changed pages cleared to zero going for
  nothing, file reads over swapped pages not reading them back, both EAs of a page, pinned pages, relocations and
  frees of swapped pages, accesses across pages and copies between buffers larger than the pool, file copies read
  ahead with the lock kept, a read back that gives the guest lock up while another thread holds the card (a second
  guest thread runs meanwhile and waits for the page in transit); built again without a swap file
  (`test_xboxrt_paging_no_swap`).
- `xbox/tests/runtime/test_xboxrt_decode.c`: the PowerPC decoder over a matrix of forms, the x86-64 decoder over byte
  strings (portable).
- `xbox/tests/runtime/test_xboxrt_pad.c`: the gamepad's report both ways, rumble, merging, the GameCube, Classic and
  Remote mappings (the pointer as the right stick), the rumble's duty cycle, and the ports over the host stub's
  input (portable).
- `xbox/tests/runtime/test_xboxrt_usb.c`: the host controller and a gamepad driven as XAPI drives them: bring-up, the
  plug-in on root hub port 3, port reset, enumeration (descriptors, address, configuration, XID, a stalled string),
  DATAUNDERRUN, the report on the periodic list, rumble on endpoint 2 and SET_REPORT, unplugging and plugging two
  pads one at a time (host, ppc-be).
- `xbox/tests/runtime/test_xboxrt_play.c`: the harness against a pretend title (every kind of step, frames from the
  title's frame point, the `test_input:` lines), the parser's errors, the bot.
- `xbox/tests/runtime/bench_title.c`: a title with no code of its own over `wl_xboxrt_main`, which the capture bench's
  tests run on the capture the NV2A pixel test writes (`xboxrt_capture_bench`; `xboxrt_capture_bench_paged`: 1 MB of
  guest frames, the textures checked through the write watch) (host).
- `xbox/tests/runtime/test_xboxrt_abi.c`: the register file and the runtime's functions against the generated code's
  header, when `WL_XBRT_RECOMP_HEADER_DIR` has one.
- `xbox/tests/runtime/e2e/`: a synthetic title written in C, built for i386, wrapped in an XBE, lifted by xboxrecomp's
  pipeline and run on the runtime and the kernel (needs the header, xboxrecomp's tools at `WL_XBOXRECOMP_DIR`,
  Python and `gcc -m32`).
- `xbox/tests/kernel/test_xboxkrnl.c`: the kernel through its imports; it also covers the thunk ABI, threads under the
  lock, and an ISR and a thread switch delivered to a loop that only polls a device register.
- `xbox/tests/tools/check_switch_docs.py` (`check_switch_docs`, with its own test `test_check_switch_docs.py`): the
  switch tables in `xbox/README.md` against the code ("Off switches").
- `xbox/tests/runtime/wii_console.c`, the Wii only: `wl_xboxrt_console.dol` checks the page table, first touches, PTE
  evictions, a relocation and device accesses through the DSI trampoline on the console's MMU, then demand paging:
  12 MB of pages over 8 MB of frames, zero pages given back in the DSI's exception context and, with a card for
  `sd:/wl_xboxrt_pagefile.sys`, changed pages written out in batches and read back through the trampoline (with FP
  state live across them). Run it on a console from the SD card, or under Dolphin's full MMU emulation:

```sh
python3 tools/dolphin_run.py build/wii/tests/console/wl_xboxrt_console.dol \
    --mmu --until "XBRT DONE" --fail "XBRT FAIL" --seconds 120
```

(`ctest -L dolphin` in the Wii build runs it with the console runner.)
