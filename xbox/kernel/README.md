# xbox/kernel: the Xbox kernel for recompiled titles

Target `wl_xboxkrnl` (alias `WiiLibs::xboxkrnl`) depends on `wl_xboxrt` and `wl_platform`. It
implements the exports a title imports by ordinal from `xboxkrnl.exe`, over xbox/runtime's guest
memory, threads and interrupts and wl/platform's files. It is portable C: guest structures are
read and written field by field through little-endian accessors, so it runs the same on the Wii,
the host and ppc-be. Header: `xbox/kernel/xboxkrnl.h`.

```c
WlXkConfig kc;
wl_xk_config_default(&kc);
kc.title_dir = "sd:/xbox/title";     // \Device\CdRom0, D:
kc.data_dir = "sd:/xbox/title/hdd";  // the hard disk's partitions
kc.title_id = xbe.title_id;          // T: and U:
wl_xk_init(&kc);                     // after wl_xb_mem_init and wl_xb_threads_init
wl_xbe_resolve_thunks(&xbe, wl_xk_resolve, NULL, NULL, 0, false, &resolved);
```

`xbox/runtime/boot.h`'s `wl_xb_boot_run` does all of this for a title (`kernel_config` edits the
settings).

**Whose rules it keeps.** On the guest side, the Xbox kernel's: what a call does is what the Xbox SDK
3911 (Halo's XDK) documents for it, cited by the XboxSDK reference's table-of-contents section (the
CHM has no pages): "Threads", "Synchronization", "Handles and Objects", "Memory Management", "File I/O"
and "Time" under System Level Libraries, and NT's behaviour where the XDK leaves it to NT (the order
waits are satisfied in, delete pending, a rename's handles). On the Wii side, the console's: every file
transfer obeys wl/platform's rules for the SD card and DMA (`wl/platform/README.md`, "Files": 32-byte
aligned buffers, only the BAT views as DMA addresses, one transfer at a time, nothing blocking in a
callback), which this library meets as "The card under the kernel" says below.

## What it covers

- **Exports**: `exports.inc` lists the retail kernel's 371 exports, their names and stdcall argument
  bytes (as xboxrecomp records them). `wl_xk_resolve` binds a function export to its `k_<Name>` in
  this library, or binds it with no body so the thunk dispatcher logs its first call and returns 0.
  A data export (`KeTickCount`, `XboxHardwareInfo`, the object types, keys) is bound to its
  variable on the kernel's data page (`kdata.c`). `wl_xk_export_info` says which is which. The
  log line "kernel up: N of 371 exports implemented" gives the count.
- **Dispatcher objects in guest memory** (`ke_wait.c`, `ke.c`, `nt_sync.c`): events,
  semaphores, mutants, timers and threads, with their `DISPATCHER_HEADER`s where the title put them.
  Waits on one or many (any or all) with timeouts, alertable waits and user APCs,
  `NtUserIoApcDispatcher`, named objects, handles (`ob.c`: up to 4096, pool blocks with headers),
  `NtDuplicateObject`. An object lives while anything refers to it: a handle, a reference by
  pointer (`ObReferenceObjectByHandle`, `ObfReferenceObject`; `ObfDereferenceObject` finds the
  object by its body and gives one back) or a wait on it (a handle closed under a waiting thread
  leaves the body until the wait ends). The last reference frees it (a file is closed then). As on
  NT, a signal satisfies the waits it can at once, in the order they began (so a pulse, or a set and
  a reset before the waiter runs, still releases it); an alertable wait its objects satisfy returns
  their status before a queued APC; a thread that ends abandons the mutants it owns (the next waiter
  gets `STATUS_ABANDONED_WAIT_0`).
- **Critical sections** (`rtl.c`), with the layout XAPI's inlined fast paths use: the event, then
  LockCount at +0x10, RecursionCount at +0x14, OwningThread at +0x18.
- **IRQL, DPCs, timers, interrupts** (`ke_irq.c`): the IRQL lives in each thread's KPCR. Timers
  have deadlines on the runtime's service. `HalGetInterruptVector` gives vector `0x30 + line` at
  IRQL `26 - line`. `KeConnectInterrupt` makes the line's ISR run at its IRQL when the line is
  asserted. DPCs drain at DISPATCH_LEVEL. The work runs at the runtime's safe points (`xbox/runtime/irq.h`);
  a thread at DISPATCH_LEVEL or above keeps the processor (no thread switch or yield, no DPC, no
  timer expiry) until it lowers its IRQL, as on the console, and a line its IRQL masks waits
  without running the handler.
- **Threads** (`ps.c`): `PsCreateSystemThreadEx` makes real guest threads (optionally the first
  runs on the caller, xboxrecomp's inline model), with priorities from `KeSetBasePriorityThread`
  (base 16 plus the increment), suspend before start and resume, `PsTerminateSystemThread`.
- **Memory** (`mm.c`): pools, contiguous memory (pinned physical ranges), system memory,
  `MmGetPhysicalAddress`, `MmClaimGpuInstanceMemory`, the `Nt*VirtualMemory` calls, statistics. A
  page's protection (XDK, Memory Management: VirtualAlloc, VirtualProtect) is the runtime's
  (`xbox/runtime/README.md`, "Addresses": the Wii's MMU keeps read-only, no-access and guard pages and
  counts each departure; `protold`, `protcrash`).
- **Files** (`path.c`, `nt_file.c`): see below.
- **Settings, AV, HAL** (`ex.c`, `hal.c`): `ExQueryNonVolatileSetting` from `WlXkConfig`
  (language, video and audio flags, regions, parental control, the time zone, and the 0x60-byte
  user section of `XC_MAX_OS`), `ExSaveNonVolatileSetting` kept in memory, the AV pack and the
  encoder options, `AvSetDisplayMode` passed to a hook (`wl_xk_set_display_hook`),
  `HalReturnToFirmware` ending the process, `XeLoadSection`/`XeUnloadSection` reference counts
  (every section stays resident and is never read again: one changed, unloaded and loaded again
  keeps its changes, where the console reads it again from the XBE; Halo loads and unloads none).
- **Rtl** (`rtl.c`): strings (ANSI and Unicode), memory, integers, time fields, NTSTATUS to Win32
  errors, and a printf engine over guest varargs for `DbgPrint`, `RtlSprintf`, `RtlSnprintf`,
  `RtlVsprintf` and `RtlVsnprintf`.
- **Crypto** (`xc.c`): SHA-1, HMAC-SHA-1, RC4 (state in the title's buffer), DES key parity.

## Files

Names resolve the way the console's object manager resolves them. A drive letter goes through its
symbolic link (`IoCreateSymbolicLink`, which XAPI calls at start-up), or through the default links
when none was made: D: is `\Device\CdRom0`, C: Partition2, E: Partition1, T: and U:
`Partition1\TDATA` and `\UDATA` with the title id, X:, Y:, Z: Partitions 3 to 5. The device then
resolves through the mount table:

| Device | Folder | |
|---|---|---|
| `\Device\CdRom0` | `title_dir` | read-only |
| `\Device\Harddisk0\Partition1` | `data_dir/E` | saves (TDATA, UDATA) |
| `\Device\Harddisk0\Partition2` | `data_dir/C` | |
| `\Device\Harddisk0\Partition3`..`5` | `data_dir/X`, `Y`, `Z` | the cache partitions, sparse |

`WlXkConfig.mounts` add or replace devices. Lookups are case-blind (FATX is case-insensitive; a
host's file system need not be), and `..` above a mount is refused. Each look costs a walk from the
volume's root on libfat, so a name that is not there (a file about to be created) is looked for in
another case only in its folder's listing when the folder is there as written, and not at all on a
volume that folds the case itself (FAT: probed once per mount at start, "folds case" in its log line). Covered: `NtCreateFile`,
`NtOpenFile` and `IoCreateFile` with the six dispositions and delete-on-close; reads and writes at
offsets or at the file position, overlapped ones completing at once (their event, the file object,
the APC; `STATUS_PENDING` first with `async_io_pending`; both events are cleared before the request,
so one that fails leaves them non-signalled and sets neither the status block nor the APC, as NT);
writes only through a handle opened for writing; the query and set information classes
titles use (queries: basic, standard, internal, position, mode, network open; sets: basic,
rename, disposition, position, allocation, end of file, mode);
volume information (volume, size, device, full size); directory listings with wildcards, one entry per call; `NtDeleteFile`;
`NtFlushBuffersFile`. The handles on one file share a record, as NT's file control block: a delete
asked for (delete-on-close, the disposition, `NtDeleteFile` of an open file) happens at its last
close, and meanwhile every open or create of the name fails with `STATUS_DELETE_PENDING`. A rename
moves every handle on the file to the new name; one that would replace an open file is
`STATUS_ACCESS_DENIED`. On a sparse partition a file keeps a logical size beyond what was written, in a
`<name>.wlsz` sidecar that listings hide; its handles share the size, and only one that changed it
writes the sidecar (none is removed while the kernel knows there is none: its open found none, and
`wl_xk_file_changed` has not been called since). A partition opened as a device (`Partition0`, the cache partitions for
`XMountUtilityDrive`) keeps its first 64 KB in `data_dir/raw<N>.bin`; `Partition0` shows a
partition table in sector 0 (the homebrew `****PARTINFO****`), and sector 4 is XAPI's own (its
utility drive's cache database, which it reads back at every boot). Device controls answer the
geometry, partition information and the DVD media check.

### The card under the kernel

- **No guest address is ever a transfer's buffer.** On the Wii a guest page is a page-table address,
  which IOS would take as a physical address somewhere else altogether (Operating System,
  RVL-06-0042-001-D, 3.1 p.18). Every transfer goes through a host buffer, copied with `wl_xb_copy_in`
  and `wl_xb_copy_out` (`nt_file.c`'s `io_buffer`): a regular file's has its own, up to 256 KB and 32
  bytes over, a read starting at the file offset's alignment so the card's driver moves whole sectors
  straight into it; another file's, and every one in the deterministic mode, uses the 64 KB bounce
  (64-byte aligned for libdvm's cache) with the guest lock kept.
- **A write is one platform call a piece** (`card_write`): with the platform's writes straight to the SD card on
  (`wl/platform/README.md`, "Files": whole sectors inside the file's size go along its runs in commands of up to
  2 MB, where libfat's are one cluster), a 256 KB piece is one call, a few commands; `sdwriteold`
  (`WL_XB_SDWRITEOLD`) makes it 64 KB calls through libfat, as before 2026-10-27. The bytes on the disk are the
  same either way (`test_xboxkrnl`'s `files_cache_copy_same_both_ways`: a slot's copy both ways, byte for byte).
- **One transfer on a host file handle at a time** (`wl_xb_card_lock`): the kernel's transfers, the
  read-ahead thread's and the paging's take turns; below that the platform serialises the card's driver
  for every thread (`sdlockold` turns that off).
- **The guest lock is given up while the card works.** `NtReadFile` and `NtWriteFile` on a regular file
  give the guest lock up while the card works (a transfer of 16 KB or more, or any while another thread
  has the card), 256 KB at a time, holding a reference on the file and on the request's event: other
  threads run meanwhile, as on the console. The deterministic mode keeps the lock (its clock does not
  see the card). What other threads do meanwhile: a close leaves the request its file; the completion
  signals the event it was given, even if its handle was closed and given again; a write, resize,
  truncating open or rename of the file makes the read remember none of its pages (`wl_xb_file_pages`);
  a rename holds the card's lock from its closes to its reopens, so the transfer goes on in the renamed
  file; requests on one synchronous handle take turns (its position). At the title's exit
  `wl_xk_files_stop` ends every transfer at its next piece (it fails) before the files are flushed
  and the card unmounted. A flush gives the lock up the same way (`NtFlushBuffersFile`, and the Wii's
  flush every 32 MB of a Z: cache slot's copy and before its header's last write). The "file I/O" log
  line gives the card's time a handle's requests spent with the lock kept, and its longest piece.

### Read-ahead (`read_ahead.c`)

A handle that reads a file of 1 MB or more from where its last read ended, on a file no handle may
write, gets a window of four 128 KB slots that a host thread (above the guest's threads) fills through a
handle of its own, so the card reads the next piece while the title works on the last (Halo inflating a
map into a Z: cache slot). One window at a time; a read outside it, a write or resize of the file,
`wl_xk_file_changed` and the handle's close end it. The bytes are the file's either way, so
deterministic runs are unchanged. The thread reads under the card's lock, taking turns with the guest's
transfers; a read that waits for its slot gives the guest lock up meanwhile, and a close does not wait
for the slot in flight (the thread closes its handle once that read is over; a rename, a removal or a
truncating open of the file waits for it first). `no_read_ahead` in the config turns it off (the title
folder's `noreadahead`, `WL_XB_NO_READAHEAD` on the host). The log's "file I/O" lines count the KB the
window had ready.

The window's buffer is a block of 128 KB a slot from malloc (aligned to 64 bytes inside it), as many as the
heap gives, at least two (since 2026-11-05): one 512 KB block from memalign did not refit the hole a freed
window left on a heap a level's load had fragmented (Dolphin, a50 -> b30: 1617 KB free, the
largest piece 512 KB), and each later sequential read asked for it again (1024+ refusals a load, each logged).
A refused window is not asked for again for 2 s, a short one is asked for at its size meanwhile; each such
back-off logs one `read-ahead:` line, and the run's end a count of the windows. The title folder's `aheadold`
(`WL_XB_AHEAD_OLD` on the host) gives the old window (one block at each open, no back-off). The bytes the
guest reads are the file's either way.

## The first title's imports (Halo's)

Every one of the 134 imports in Halo's XBE resolves to a body or a data export (`yes`: implemented;
`data`: a variable on the data page; `stub` and `approx` are in the table further down).

| File | Exports (ordinal) |
|---|---|
| `hal.c` | AvGetSavedDataAddress (1), AvSendTVEncoderOption (2), AvSetDisplayMode (3), AvSetSavedDataAddress (4), HalRegisterShutdownNotification (47, approx), HalReturnToFirmware (49), PhyGetLinkState (252, stub), PhyInitialize (253), XeLoadSection (327), XeUnloadSection (328), HalIsResetOrShutdownPending (358, stub), HalInitiateShutdown (360) |
| `ke.c` | KeBugCheck (95), KeDelayExecutionThread (99), KeQueryInterruptTime (125), KeQueryPerformanceCounter (126), KeQueryPerformanceFrequency (127), KeQuerySystemTime (128), KeRestoreFloatingPointState (139, approx), KeSaveFloatingPointState (142, approx), KeSetEvent (145), KeStallExecutionProcessor (151), KeWaitForMultipleObjects (158), KeWaitForSingleObject (159) |
| `ke_irq.c` | HalGetInterruptVector (44), KeCancelTimer (97), KeConnectInterrupt (98), KeDisconnectInterrupt (100), KeInitializeDpc (107), KeInitializeInterrupt (109), KeInitializeTimerEx (113), KeInsertQueueDpc (119), KeRaiseIrqlToDpcLevel (129), KeRemoveQueueDpc (137), KeSetTimer (149), KeSetTimerEx (150), KeSynchronizeExecution (153), KfRaiseIrql (160), KfLowerIrql (161) |
| `mm.c` | ExAllocatePool (14), ExAllocatePoolWithTag (15), ExFreePool (17), ExQueryPoolBlockSize (23), MmAllocateContiguousMemory (165), MmAllocateContiguousMemoryEx (166), MmAllocateSystemMemory (167), MmClaimGpuInstanceMemory (168), MmFreeContiguousMemory (171), MmFreeSystemMemory (172), MmGetPhysicalAddress (173), MmLockUnlockBufferPages (175), MmLockUnlockPhysicalPage (176), MmPersistContiguousMemory (178, approx), MmQueryAddressProtect (179), MmQueryAllocationSize (180), MmQueryStatistics (181), MmSetAddressProtect (182), NtAllocateVirtualMemory (184), NtFreeVirtualMemory (199), NtQueryVirtualMemory (217) |
| `nt_file.c` | IoCreateSymbolicLink (67), NtCreateFile (190), NtDeviceIoControlFile (196), NtFlushBuffersFile (198), NtFsControlFile (200, approx), NtOpenFile (202), NtOpenSymbolicLinkObject (203), NtQueryDirectoryFile (207), NtQueryFullAttributesFile (210), NtQueryInformationFile (211), NtQuerySymbolicLinkObject (215), NtQueryVolumeInformationFile (218), NtReadFile (219), NtSetInformationFile (226), NtWriteFile (236) |
| `nt_sync.c` | NtClearEvent (186), NtClose (187), NtCreateEvent (189), NtCreateMutant (192), NtReleaseMutant (221), NtSetEvent (225), NtUserIoApcDispatcher (232), NtWaitForSingleObject (233), NtWaitForSingleObjectEx (234), NtWaitForMultipleObjectsEx (235) |
| `ps.c` | KeSetBasePriorityThread (143), NtResumeThread (224), NtYieldExecution (238), PsCreateSystemThreadEx (255), PsTerminateSystemThread (258) |
| `rtl.c` | DbgPrint (8), RtlCompareMemoryUlong (269), RtlEnterCriticalSection (277), RtlEqualString (279), RtlInitAnsiString (289), RtlInitializeCriticalSection (291), RtlLeaveCriticalSection (294), RtlNtStatusToDosError (301), RtlRaiseException (302, approx), RtlTimeFieldsToTime (304), RtlTimeToTimeFields (305), RtlUnicodeStringToAnsiString (308), RtlUnwind (312, approx) |
| `ex.c` | ExQueryNonVolatileSetting (24) |
| `io.c` | IoCreateDevice (65), IoInvalidDeviceRequest (74), IoStartNextPacket (81, stub), IoStartPacket (83, stub), IofCompleteRequest (87, stub), IoMarkIrpMustComplete (359, stub) |
| `ob.c` | ObReferenceObjectByHandle (246), ObfDereferenceObject (250) |
| `xc.c` | XcSHAInit (335), XcSHAUpdate (336), XcSHAFinal (337), XcRC4Key (338), XcRC4Crypt (339), XcHMAC (340), XcModExp (345, stub), XcDESKeyParity (346), XcKeyTable (347, stub), XcBlockCryptCBC (349, stub) |
| `kdata.c` (data) | ExEventObjectType (16), HalDiskCachePartitionCount (40), HalDiskModelNumber (41), HalDiskSerialNumber (42), HalBootSMCVideoMode (356), KeTickCount (156), LaunchDataPage (164), PsThreadObjectType (259), XboxHardwareInfo (322), XboxHDKey (323), XboxSignatureKey (325), XboxLANKey (353) |

Stubs and approximations among them:

| Export | What it does here |
|---|---|
| HalIsResetOrShutdownPending (358) | 0: nothing is ever pending |
| PhyGetLinkState (252) | no link (the network stays down; XNet fails cleanly) |
| IoStartPacket, IoStartNextPacket, IofCompleteRequest, IoMarkIrpMustComplete (83, 81, 87, 359) | no IRP processing: no driver of a title's own runs |
| XcModExp, XcKeyTable, XcBlockCryptCBC (345, 347, 349) | logged stubs that do nothing (RSA, DES): no title data is signed or encrypted with them here |
| KeSaveFloatingPointState, KeRestoreFloatingPointState (142, 139) | success without saving (the x87 state is the thread's register file) |
| MmPersistContiguousMemory (178) | success: nothing persists across a reboot |
| HalRegisterShutdownNotification (47) | ignored: nothing shuts down through it |
| RtlRaiseException (302) | logs the exception; no SEH dispatch |
| RtlUnwind (312) | unlinks the `fs:[0]` chain to the target frame without calling the handlers |
| NtFsControlFile (200) | success (FATX volume controls) |
| KeBugCheck (95) | a crash report with the code, then the stop |
| MmClaimGpuInstanceMemory (168) | returns the end of the kept 64 KB (`gpu_instance_end`, default true). Which one D3D expects is unverified: xboxrecomp returns the start, and the knob switches to that |

## Assumptions to know

- The AV option numbers and the capability word follow xboxrecomp's numbering (option 6 gives the
  AV pack, the standard in bits 8 and up, 60 Hz).
- `ETHREAD.UniqueThread` is at KTHREAD + 0x134. The `XC_MAX_OS` user section's layout comes from
  public headers as remembered and is not checked against a console.
- `KeQueryPerformanceFrequency` is 3 375 000 Hz, `KeTimeIncrement` 1 ms in 100 ns units.
- DirectSound finds a ready AC'97 codec and a running APU when xbox/runtime attaches `xbox/apu`'s models (the default); with the idle devices (`noaudio`, `WL_XB_AUDIO=0`) the codec is not ready and DirectSound fails to start.

## Switches

The kernel's behaviours that change timing are turned off from the title folder (xbox/README.md's
"Off switches" table has the rows): `noreadahead` (`WL_XB_NO_READAHEAD`) the read-ahead thread;
`sdlockold` the platform's one-transfer-at-a-time lock on the card's driver; `deterministic`
(`WL_XB_DETERMINISTIC`) keeps the guest lock through every transfer and uses the bounce. The config's
`async_io_pending` (overlapped I/O answered `STATUS_PENDING` first) and `gpu_instance_end` are
`WlXkConfig` fields a title project sets.

## How it is checked

`xbox/tests/kernel/test_xboxkrnl.c` builds a synthetic XBE in C and calls the imports the way translated
code does, from guest functions written in C (manual lookup). It covers the thunk ABI (stdcall pops,
fastcall, 64-bit returns); four threads contending for a critical section; events, timeouts and mutants;
timers with DPCs; an interrupt line with its ISR and DPC; an ISR and a thread switch delivered to a loop
that only polls a device register (D3D's fence wait); overlapped reads with their APC, and a failed one
that leaves its events cleared; the read-only DVD, a sparse cache drive and its size shared by handles,
listings (a buffer too small, "*.*"), delete at the last close (opens refused meanwhile), a rename that
moves every handle, a full card, read-only handles; another thread during a transfer's gap outside the
guest lock (a write, resize and close, an event's handle given again, a rename, the exit, a second
request on a synchronous handle) and a read-ahead's wait for the card with the interrupts going on;
objects kept by a reference by pointer and by a wait; virtual and contiguous memory and the GPU
instance, a commit with no address, decommits; Rtl strings, time and printf past 2 KB; SHA-1, HMAC (RFC
2202) and RC4; the EEPROM settings. It runs on the host and on ppc-be, and again in the runtime's
deterministic mode (`test_xboxkrnl_det`). `xbox/tests/runtime/e2e/` runs a lifted title on the kernel.

A title's kernel behaviour is checked by deterministic host runs of a play script compared line by line
(`xbox/tools/host_run.py`, `WL_XB_DETERMINISTIC=1`); the card's side (the transfers outside the guest lock, the
read-ahead's speed) only by a console run's log: its "file I/O" lines and no `[FS]` warnings over a level.

Provenance: `exports.inc`, `rtl.c`, `kdata.c`, `hal.c`, `ex.c`, `path.c` and `nt_file.c` derive in
part from xboxrecomp (MIT); `third_party/README.md` says what was taken.
