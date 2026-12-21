// SPDX-License-Identifier: MIT
// Guest threads and the guest lock.
//
// The Xbox has one CPU; its titles rely on that. Each guest thread is a host thread (LWP on the
// Wii, a pthread on the host), and one guest lock decides which of them runs guest code: the
// holder runs the title and every kernel call; the register file (regs.h) is loaded from the
// holder's WlXbThread when it takes the lock and saved back when it gives it up. A thread gives
// the lock up when it waits (wl_xb_wait), when it ends, and at a yield point (a kernel call, an
// rdtsc, a device access: wl_xb_safe_point) when another thread is ready and its quantum is over; the next holder is the highest-priority ready
// thread, first come first served within a priority. Interrupt work (the vblank ISR, DPCs, timer
// expiry: irq.h) runs at yield points of whichever thread holds the lock, or on the service
// thread when no one does.
//
// Every function here is called with the guest lock held unless it says otherwise.
#pragma once

#include <setjmp.h>

#include "wl/base/base.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/regs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WL_XB_PRIORITY_IDLE 0
#define WL_XB_PRIORITY_NORMAL 16       // the Xbox's base priority for a title thread (LOW_REALTIME 16)
#define WL_XB_PRIORITY_INTERRUPT 64    // the service thread: above every guest priority
#define WL_XB_MAX_JMP_SLOTS 32

typedef struct WlXbThread WlXbThread;

// What the kernel keeps per thread is its own (waits, APCs); the runtime keeps a pointer for it.
struct WlXbThread {
    uint32_t id;               // the Xbox thread id (1, 2, ...)
    char name[24];
    int priority;              // 0..31 (WL_XB_PRIORITY_INTERRUPT for the service thread)
    WlXbCpu cpu;               // registers while not running
    uint32_t kpcr;             // guest VA of the thread's KPCR (its fs base): NtTib, Prcb, Irql
    uint32_t kthread;          // guest VA of its KTHREAD (a dispatcher object, Type 6)
    uint32_t stack_base, stack_top; // its guest stack: [base, top)
    uint32_t tls_data;         // guest VA of its TLS data (0: none)
    uint32_t start_routine, start_ctx1, start_ctx2;
    uint32_t suspend_count;
    bool terminated;
    bool is_service;           // the runtime's service thread (not a guest thread)
    bool spared;               // the service thread's wait for the lock ended unneeded (yield_if_due)
    bool counted;              // made by wl_xb_thread_create: the process ends when the last ends
    uint32_t exit_status;
    void *kernel;              // the kernel's per-thread state
    // runtime internals
    WlPlatformThread host;
    bool host_joinable;        // its host thread is ours to join (wl_xb_thread_reap, once it has finished)
    WlPlatformCond cond;       // the thread sleeps here (id 0 once wl_xb_thread_reap gave it back)
    void *host_stack;
    size_t host_stack_size;    // its bytes (painted when made, so its depth can be measured)
    uint32_t host_done_ms;     // when its host thread ran its last statement (ms, odd; 0: not yet)
    bool ready;                // in the ready queue
    uint64_t ready_since_us;   // when it was queued
    // where its time off the lock went (wl_xb_time_us, g_m held): wl_xb_thread_times
    uint64_t ready_us;         // in the ready queue (its turn not come: another thread had the lock)
    uint64_t waited_us;        // in wl_xb_wait (a guest wait: an event, a sleep, a semaphore)
    uint64_t io_us;            // outside the lock in a kernel call's card I/O (wl_xb_block_begin)
    uint64_t gpu_us;           // outside the lock in a wait for the GPU (wl_xb_gpu_wait_begin)
    uint64_t off_since_us;     // when the wait, the I/O or the GPU wait began (0: none)
    uint8_t off_kind;          // ...which of the three (WL_XB_OFF_*)
    bool woken;                // a wake arrived while it slept (wl_xb_wake)
    bool io_back;              // queued back from the card's I/O (wl_xb_block_end): it goes first
    bool gpu_back;             // ...from a wait for the GPU (wl_xb_gpu_wait_end): its wait is logged apart
    bool det_created;          // its host thread exists (wl_xb_thread_create): a resume queues it
    bool det_waiting;          // the deterministic mode: in wl_xb_wait, not queued
    uint64_t det_deadline_us;  // its timeout in the virtual clock (0: none)
    bool running_guest;        // between its routine's start and its end
    bool suspend_held;         // suspended by another thread while it was in the ready queue: out of it until resumed
    bool suspend_waiting;      // in suspend_wait: its suspend count is not looked at again by its own waits
    uint32_t kernel_depth;     // > 0 while in a kernel call (thunk.c): device accesses are no safe points
    uint32_t kernel_ordinal;   // the innermost kernel call's ordinal while kernel_depth > 0 (thunk.c)
    uint32_t host_tid;         // wl_platform_thread_self_id of its host thread (set when it takes the lock)
    uintptr_t host_handle;     // the fault backend's name for that thread (the starvation probe)
    jmp_buf exit_jmp;          // where wl_xb_thread_exit lands
    WlXbThread *next_ready;
    WlXbThread *next_all;
    uint32_t jmp_count;        // guest setjmp buffers this thread armed (recomp_setjmp_slot)
    struct {
        uint32_t buf_va;
        uint32_t kernel_depth; // when it was armed
        jmp_buf native;
    } jmp[WL_XB_MAX_JMP_SLOTS];
    // XAPI's fibers (wl_xb_fiber_*): the one running on it, and its own (the thread's context made a
    // fiber: ConvertThreadToFiber); NULL: none
    struct WlXbFiber *fiber;
    struct WlXbFiber *fiber_root;
};

// ---- Set-up ----------------------------------------------------------------------------------

typedef struct {
    uint32_t quantum_ms;          // how long a thread keeps the lock past a ready thread: 10
    uint32_t starve_ms;           // a ready thread that has waited this long gets the lock at the
                                  // holder's next safe point whatever the priorities (NT boosts a
                                  // starved thread so; a busy-waiting holder would otherwise keep
                                  // lower-priority threads out for good): 30
    uint32_t host_stack_bytes;    // the most a guest thread's host stack gets (recompiled frames
                                  // are C frames; each gets twice its guest stack, 64 KB at
                                  // least; host threads get it whole): 128 KB
    uint32_t default_stack_bytes; // a guest stack when the title asks for 0: 64 KB
    bool deterministic;           // the deterministic mode (below): off
    // what one safe point costs in the deterministic mode's clock (0: the defaults below)
    uint32_t det_backedge_ns;     // a backward jump: 40 ns
    uint32_t det_call_ns;         // a kernel call or an rdtsc: 400 ns
    uint32_t det_device_ns;       // a device register access: 400 ns
    // the console's preemption (off in the deterministic mode, whose turns stay as they were): a
    // thread that comes back from the card's I/O gets the lock at the holder's next safe point for a
    // quantum, as the console's I/O completes at its interrupt whatever runs; one of equal priority
    // gets it once it has waited a quantum itself (the holder's quantum restarts at every interrupt
    // the service thread takes the lock for). Off (a file "nopreempt"): the turns as before: true
    bool preempt;
    // an ended thread's host stack goes back 2 s after the thread's last statement (its host thread
    // detached), and its condition variable never (a file "reapgrace", before 2026-10-27). Off: both
    // go back once the platform says the host thread has finished (wl_platform_thread_finished),
    // when the thread is joined (wl_xb_thread_reap): false
    bool reap_grace;
    // a new thread's x87 state is the processor's reset (control word 0x037F: 64-bit precision; the
    // condition codes 0x4000) (a file "oldx87", before 2026-10-27). Off: the Xbox kernel's thread
    // start, 0x027F (53-bit precision, round to nearest, every exception masked), the status word
    // clear and MXCSR 0x1F80 (kernel 3944's thread set-up; the XDK's CRT keeps 53 bits): false
    bool x87_old;
} WlXbThreadConfig;
void wl_xb_thread_config_default(WlXbThreadConfig *cfg);

// Sets up the guest lock and makes the calling host thread a guest thread (the boot thread,
// which then holds the lock). Needs wl_xb_mem_init. `*out` is its WlXbThread (no guest stack or
// KPCR yet: wl_xb_thread_setup_guest gives them).
WlResult wl_xb_threads_init(const WlXbThreadConfig *cfg, WlXbThread **out);
bool wl_xb_threads_ready(void);

// Gives `t` its guest-side pieces: a stack of `stack_bytes` (64 KB if 0) with a guard page below
// it, a KPCR (NtTib with the SEH chain end, StackBase/StackLimit, Self, Prcb, Irql 0, CurrentThread)
// and a KTHREAD (Type 6, not signalled, TlsData), and the TLS block the XBE's TLS directory asks for
// (`tls_template`, `tls_template_bytes` raw data from the image, then `tls_zero_bytes` zeros; the
// slot that XAPI reads at the block's start points at the thread's copy). Loads esp and fs.
WlResult wl_xb_thread_setup_guest(WlXbThread *t, uint32_t stack_bytes, uint32_t tls_template, uint32_t tls_template_bytes,
                                  uint32_t tls_zero_bytes);

// ---- Guest threads -----------------------------------------------------------------------------

// A new guest thread running `routine(ctx1, ctx2)` (stdcall, the Xbox kernel's system routine) on
// a stack of `stack_bytes`. Not started while `suspended` (wl_xb_thread_resume). The TLS block is
// the process's (wl_xb_thread_set_tls_template). `*out` stays valid for the process's life.
WlResult wl_xb_thread_create(uint32_t routine, uint32_t ctx1, uint32_t ctx2, uint32_t stack_bytes, int priority,
                             bool suspended, WlXbThread **out);
// A runtime thread that runs C code as a guest thread: `fn(self, user)` runs holding the guest lock,
// with a guest stack of `stack_bytes`, a KPCR and the title's TLS, at `priority`, so it may read
// and write guest memory, call guest code (wl_xb_call_guest) and wait (wl_xb_wait) like a title
// thread; it never runs at the same time as guest code. It does not count as one of the title's
// threads (the process does not wait for it). The play harness (play.h) runs on one.
typedef void (*WlXbHostThreadFn)(WlXbThread *self, void *user);
WlResult wl_xb_thread_create_host(const char *name, WlXbHostThreadFn fn, void *user, uint32_t stack_bytes, int priority,
                                  WlXbThread **out);
// The TLS layout every new thread gets (from the XBE's TLS directory).
void wl_xb_thread_set_tls_template(uint32_t data_va, uint32_t data_bytes, uint32_t zero_bytes);
// Lowers the suspend count; the thread starts (or goes on) at 0. Returns the count before.
uint32_t wl_xb_thread_resume(WlXbThread *t);
uint32_t wl_xb_thread_suspend(WlXbThread *t);
// Ends the calling guest thread (PsTerminateSystemThread): unwinds its host frames back to the
// thread's start and gives the lock up. The boot thread ends the process instead (exit hook).
WL_NORETURN void wl_xb_thread_exit(uint32_t status);
// Called when a guest thread has ended (after its KTHREAD is marked signalled), with the lock
// held: the kernel wakes its waiters.
typedef void (*WlXbThreadExitHook)(WlXbThread *t);
void wl_xb_thread_set_exit_hook(WlXbThreadExitHook hook);
// Called on the service thread about twice a second while it waits for the guest lock a holder keeps past
// a second (the runtime's thread mutex not held): the freeze watch's looks, which the service thread's loop
// takes otherwise (irq.c). NULL removes it.
typedef void (*WlXbThreadHeldLook)(void);
void wl_xb_thread_set_held_look(WlXbThreadHeldLook fn);
// Writes what a thread waits on (the kernel's: its objects and their states) into `out` for the
// freeze report; called with the runtime's thread mutex held, from the service thread (peeks only).
typedef void (*WlXbThreadWaitDescribe)(WlXbThread *t, char *out, size_t cap);
void wl_xb_thread_set_wait_describe(WlXbThreadWaitDescribe fn);
// The hook's line for `t` (empty without one).
void wl_xb_thread_describe_wait(WlXbThread *t, char *out, size_t cap);
// Called when the boot thread's work is done (its routine returned or it called
// wl_xb_thread_exit): the default waits until the process ends (no guest thread left, or
// wl_xb_process_exit).
void wl_xb_thread_set_priority(WlXbThread *t, int priority);

// The thread holding the guest lock (the caller, for code that runs under it).
WlXbThread *wl_xb_current(void);
// Whether the calling host thread holds the guest lock (true before wl_xb_threads_init: one
// thread). The paging slow path asks it before it waits for the swap file. Lock not necessarily held.
bool wl_xb_lock_held(void);
WlXbThread *wl_xb_thread_by_kthread(uint32_t kthread_va);
WlXbThread *wl_xb_thread_by_id(uint32_t id);
// Visits every thread (the lock held): crash reports, the kernel's bookkeeping.
void wl_xb_thread_foreach(void (*fn)(WlXbThread *t, void *user), void *user);

// ---- The lock, waits, yields -------------------------------------------------------------------

// Takes the guest lock for `self` (not held) and loads its registers.
void wl_xb_lock(WlXbThread *self);
// The same, waiting `timeout_ms` at most (WL_WAIT_FOREVER: none): false when the lock did not come
// (the thread is not queued then). The title's exit takes the lock so: a holder that never gives it
// up does not hold the exit. The service thread's wait (any timeout) ends with false once
// wl_xb_service_stop_within stops it (wl_xb_thread_lock_stop).
bool wl_xb_lock_within(WlXbThread *self, uint32_t timeout_ms);
// The exit (true): the service thread's wait for the lock gives up; false at its start.
void wl_xb_thread_lock_stop(bool stop);
// The lock's holder now (NULL: free), and the ready queue's head; for a report or a test.
WlXbThread *wl_xb_thread_lock_holder(void);
WlXbThread *wl_xb_thread_ready_head(void);
// Saves the registers into `self` and gives the lock to the next ready thread.
void wl_xb_unlock(WlXbThread *self);
// Gives the lock up and sleeps until wl_xb_wake(self) or `timeout_ms` (WL_WAIT_FOREVER: no
// deadline), then takes it again. true when woken, false on timeout. The caller re-checks what
// it waits for (a wake may be for something else).
bool wl_xb_wait(WlXbThread *self, uint32_t timeout_ms);
// Wakes `t` out of wl_xb_wait (nothing when it is not waiting: the wake is remembered until it
// next waits). May be called from the service thread.
void wl_xb_wake(WlXbThread *t);
// A yield point: if a thread of equal or higher priority is ready and the caller's quantum is
// over (or one of higher priority is ready at all), the caller goes to the back of the queue
// (never at DISPATCH_LEVEL or above: see wl_xb_safe_point).
// Also runs pending interrupt work (irq.h).
void wl_xb_yield_point(void);
// Gives the lock up to every ready thread of equal or higher priority (a delay of 0); not at
// DISPATCH_LEVEL or above (see wl_xb_safe_point).
void wl_xb_yield(void);
// A kernel call's host work that blocks (the card's reads and writes) runs outside the lock, as an
// Xbox thread waits in its I/O while the others run (and the interrupts go on): wl_xb_block_begin
// saves the caller's registers and gives the lock up, returning the caller, or keeps it and returns
// NULL (the deterministic mode, whose clock does not see the card; DISPATCH_LEVEL or above; the
// service thread; a caller without the lock). Between the two the caller touches no guest memory and
// no state the lock guards; wl_xb_block_end(the result) takes the lock back (NULL: nothing).
WlXbThread *wl_xb_block_begin(void);
void wl_xb_block_end(WlXbThread *self);
// A wait for the GPU outside the lock (the platform's GX waits: wl_gx_set_wait_idle), as the Xbox's
// other threads run while its GPU draws: wl_xb_gpu_wait_begin gives the lock up as wl_xb_block_begin
// does (NULL: kept, for the same reasons) and raises the caller's host priority above the guest
// threads', so that its looks at the GPU (each after wl_xb_gpu_wait_poll's short sleep) come between
// the others' work whatever they do; wl_xb_gpu_wait_end takes the lock back as a thread back from the
// card does (preempt: at the holder's next safe point) and puts the priority back. The caller keeps
// the device it waits in from the others meanwhile (nv2a_adapter.c). Off: wl_xb_gpu_set_hold_gx_lock.
WlXbThread *wl_xb_gpu_wait_begin(void);
void wl_xb_gpu_wait_poll(void);
void wl_xb_gpu_wait_end(WlXbThread *self);
#define WL_XB_OFF_WAIT 0u
#define WL_XB_OFF_IO 1u
#define WL_XB_OFF_GPU 2u
// The card's lock: a host file's transfer at an offset (a seek, then the read or write, on one
// handle) that may run outside the guest lock is made under it (the kernel's file I/O after
// wl_xb_block_begin), and so is every other transfer on a handle such a one may use (the paging's
// reads of the files its pages remember). Taken with or without the guest lock; the guest lock is
// never taken while it is held. Nothing before wl_xb_threads_init.
void wl_xb_card_lock(void);
void wl_xb_card_unlock(void);
// Whether another thread has the card's lock now (a hint: it may change at once).
bool wl_xb_card_busy(void);
// NtYieldExecution: gives the lock to the best ready thread whatever its priority; one below the
// caller keeps it for a quantum (or until it waits). false when none was ready (or at DISPATCH_LEVEL).
bool wl_xb_yield_any(void);

// A safe point in the middle of guest code: what wl_xb_yield_point does (the interrupt work, with
// the level sources asked too, then a yield when one is due), for the device-access fault paths
// once the device has answered (fault_posix.c, mem_wii.c) and for the generated code's optional
// loop hook. It does nothing unless the calling host thread holds the guest lock outside a kernel
// call and outside the interrupt work, so it may be called from any fault. A title that polls a
// device register until an interrupt changes memory (D3D's fence wait) gets its ISR and DPCs this
// way, and a thread waiting for the lock (the service thread first) gets it at the next access,
// unless the holder's IRQL (its KPCR's) is DISPATCH_LEVEL or above: then it keeps the lock, as it
// keeps the console's processor, and its own safe points run the interrupts its IRQL lets in.
// Lock not necessarily held.
void wl_xb_safe_point(void);
// Non-zero when a safe point has something to do (interrupt work raised, a thread waiting for the
// lock). Generated code may test it at loop back edges, where a spin on plain guest memory has no
// other safe point: if (g_xb_attention) wl_xb_safe_point();
extern volatile uint32_t g_xb_attention;
// The safe point's clear of the attention, before it reads the ready queue. On the host (x86-64 SMP,
// ppc-be under qemu's threads) a store may wait in the store buffer while a later load is answered:
// the clear landing after an enqueue's raise, with the queue read before it, leaves the attention
// down and a thread queued: a store-then-load pair between two processors, which x86's ordering lets
// a load pass (Intel SDM vol. 3A 8.2.3.4, "Loads may be reordered with older stores to different
// locations"), as does qemu's ppc-be on it. A full fence after the clear orders them; the enqueue's
// side orders its queue write before its raise (a release fence). The Wii has one processor: its
// loads may pass its stores on the bus (Broadway manual 1.x p.33, 2.3.4.3 p.98), but it sees its own
// stores in program order and the reordering shows only to another bus master (3.3.3 p.133), so a
// thread switch never exposes it: nothing to fence there.
static inline void wl_xb_attention_clear(bool fenced) {
    g_xb_attention = 0;
#if !defined(__wii__)
    if (fenced) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }
#else
    (void)fenced;
#endif
}
// Quiet safe points (on by default; off: a file "fullsafe" in the title's folder, WL_XB_FULL_SAFE on
// the host, boot.c): while threads are ready but none can have the lock before a time a safe point
// names (none outranks the holder; the quantum's end and the waiters' starvation are that far off),
// the attention stays down until then, so a backward jump costs its one load and compare instead of
// a whole safe point; any new work raises it as before, and the service thread raises it when the
// window ends (wl_xb_thread_quiet_due, a millisecond late at most). Off: every safe point with a
// thread ready leaves it up, as before.
#define WL_XB_HAS_QUIET_POINTS 1
void wl_xb_thread_set_quiet_points(bool on);
// The service thread, at each round (no lock): the attention raised when the quiet window ended.
// No window is armed unless it was called in the last 50 ms (nothing would end it).
void wl_xb_thread_quiet_due(uint64_t now_us);
// Someone wants the guest lock: interrupt work raised or a thread ready (the attention, or a quiet
// window's). A GPU wait gives the lock up only then (nv2a_adapter.c). No lock needed.
bool wl_xb_lock_wanted(void);
// Earlier behaviours put back for a bisection on the console (boot.c reads them from the title's
// folder once, before the guest runs): files "oldapc", "oldyield", "oldvblank". OLDYIELD and OLDVBLANK are the
// boot's default; files "newyield" and "newvblank" clear them.
#define WL_XB_COMPAT_OLDAPC 1u    // SleepEx(0, TRUE) runs no queued APC (it yields, as before)
#define WL_XB_COMPAT_OLDYIELD 2u  // NtYieldExecution gives way to equal or higher priorities only
#define WL_XB_COMPAT_OLDVBLANK 4u // vblanks raised while one is pending merge into it (none owed)
// a device access's safe point is a whole one every time (a file "olddevpoint", WL_XB_OLDDEVPOINT on
// the host; wl_xb_device_safe_point): not only a poll in a quiet window, not nothing after a read
// with the attention down
#define WL_XB_COMPAT_OLDDEVPOINT 8u
// the service thread queued for the lock gets it even when the holder's poll has just run the work it
// came for (a file "oldservice", WL_XB_OLDSERVICE on the host; yield_if_due)
#define WL_XB_COMPAT_OLDSERVICE 16u
// the stall watch counts no host call the holder makes with the lock kept (the deterministic mode's
// card I/O, a raised IRQL's) as the guest moving on: a 30 s flush is a "stall: no scheduling" again
// (a file "oldstall", WL_XB_OLDSTALL on the host; wl_xb_stall_watch_look_call)
#define WL_XB_COMPAT_OLDSTALL 32u
// the host's lost wake-up kept: no fence after the safe point's clear of the attention and no raise
// from the service thread waiting for the lock (a file "oldattn", WL_XB_OLDATTN on the host;
// wl_xb_attention_clear). The Wii is the same either way.
#define WL_XB_COMPAT_OLDATTN 64u
// A thread's TLS as the Xbox lays it out: TlsData at StackBase - (the TLS rounded up to 16, plus 4), the slot XAPI's
// index reads ([StackBase + index * 4]) TlsData's first word, holding TlsData + 4, the data after it (XAPI's thread
// start, 3911's and 5849's: thread.c wl_xb_thread_setup_guest). As before (a file "oldtls", WL_XB_OLDTLS on the
// host): TlsData an area below, the slot holding its address (every TLS variable 4 bytes low once XAPI's start
// wrote its pointer word, and over 60 bytes of TLS the slot zeroed: Burnout 3's SetLastError at VA 8).
#define WL_XB_COMPAT_OLDTLS 128u
extern uint32_t g_xb_compat;
// The safe point of a device access once the device has answered (fault_posix.c, mem_wii.c): what
// wl_xb_safe_point does, at a device access's cost in the deterministic mode's clock.
void wl_xb_device_safe_point(void);

// ---- The deterministic mode ------------------------------------------------------------------
//
// Off by default; WlXbThreadConfig.deterministic (WlXbTitleConfig.deterministic, the host's
// WL_XB_DETERMINISTIC=1) turns it on. Two runs of the same title with the same input then run the
// same guest instructions in the same order and see the same times: a failure seen once is seen
// again, and a run can be bisected.
//
// The guest's clock (wl_xb_time_us: KeTickCount, rdtsc, KeQueryPerformanceCounter, the interrupt
// and system times, timers, wait timeouts, the vertical blank, the devices' counters and the audio
// processor's frames) is virtual: it moves on by a fixed cost at each safe point of the thread
// that holds the guest lock (a backward jump, a kernel call or rdtsc, a device access), and when
// every guest thread waits it jumps to the next thing due (a vertical blank, a timer, a wait's
// timeout, a device's tick). The host's wall clock never enters. The service thread does no work
// of its own: the vertical blank, ticks and timers come due at the holder's safe points, and the
// service thread is the idle thread, handed the lock only when no guest thread is ready. A wake,
// a new thread and a resume put the thread in the ready queue at once (instead of when its host
// thread gets to run), so the queue, and every decision made from it, depends only on the guest.
// The title runs as fast as the host lets it, not at the console's speed.
bool wl_xb_deterministic(void);
// The guest's monotonic clock in microseconds: the host's (wl_platform_time_us) normally, the
// virtual one in the deterministic mode. Lock not necessarily held.
uint64_t wl_xb_time_us(void);
// The same in nanoseconds (rdtsc's resolution).
uint64_t wl_xb_time_ns(void);
// A busy wait of `us` (KeStallExecutionProcessor): the virtual clock moves on by it; nothing
// outside the deterministic mode. Lock held.
void wl_xb_time_spend_us(uint32_t us);

// ---- Calling guest code ------------------------------------------------------------------------

// Calls the guest function at `va` with `argc` 32-bit arguments (pushed right to left, a
// return address after them) and returns eax. Works for stdcall and cdecl alike: esp is put back
// to its value before the arguments. The target is found the way an indirect call finds it
// (manual overrides, the generated table, the kernel thunks). false in `*found` (may be NULL)
// when nothing is at `va` (logged; returns 0).
uint32_t wl_xb_call_guest(uint32_t va, uint32_t argc, const uint32_t *args, bool *found);
// The same, keeping every register but eax and edx as they were (for an interrupt or an APC
// that arrives in the middle of a kernel call).
uint32_t wl_xb_call_guest_preserving(uint32_t va, uint32_t argc, const uint32_t *args);

// ---- The process -------------------------------------------------------------------------------

// Ends the process with `code` (HalReturnToFirmware, the last guest thread ending): the boot
// code's wl_xb_boot_run returns it. May be called from any guest thread; does not return.
WL_NORETURN void wl_xb_process_exit(int code);
// The same end asked for by a thread that must not park: the service thread in the middle of its
// interrupt work (a vertical blank's hook), or a holder running that work itself (wl_xb_in_service).
// Returns: the caller finishes its work and lets go of the lock as it always does, and the boot
// thread's wait (wl_xb_process_wait) returns `code` (the first exit's code wins). wl_xb_process_exit
// there would hand the lock to a guest thread and park the service thread for good, mid-work.
void wl_xb_process_exit_request(int code);
// Set by the boot code: what wl_xb_process_exit does (the default calls exit()).
typedef void (*WlXbExitFn)(int code);
void wl_xb_set_process_exit(WlXbExitFn fn);
// Waits (lock not held) until a guest thread calls wl_xb_process_exit or every guest thread has
// ended; returns the code (0 when the threads simply ended).
int wl_xb_process_wait(void);

typedef struct {
    uint32_t threads_created, threads_live;
    uint32_t handoffs;      // the lock changed hands
    uint32_t waits, wakes, timeouts;
    uint32_t safe_points;   // wl_xb_safe_point calls that held the lock in guest code
    uint32_t starved_handoffs; // the lock given to a thread that waited past starve_ms
    uint32_t safe_yields;   // of those, the ones that gave the lock to a waiting thread
    uint32_t quiet_windows; // of those, the ones that left the attention down (wl_xb_thread_set_quiet_points)
    uint32_t service_starved; // the service thread waited a second or more for the lock (logged)
    // safe points that kept the lock from a waiting thread: the holder was at DISPATCH_LEVEL or above
    uint32_t raised_holds;
    // yield points (wl_xb_yield_point: every kernel call's, and a stall's looks): a thread doing file
    // I/O alone moves on by them, as the deterministic mode counts a safe point only when something
    // is due
    uint32_t kernel_calls;
    uint32_t io_blocks; // kernel calls that gave the lock up for the card (wl_xb_block_begin)
    uint32_t yields, yields_lower; // NtYieldExecution calls; those that gave way to a lower priority
    uint32_t io_handoffs;   // the lock given at a safe point to a thread back from the card (preempt)
    uint32_t tie_handoffs;  // the lock given to a thread of equal priority that waited a quantum (preempt)
    uint32_t gpu_blocks;    // waits for the GPU that gave the lock up (wl_xb_gpu_wait_begin)
    uint32_t gpu_off_ms;    // their time off the lock
    uint32_t device_points; // wl_xb_device_safe_point calls (a device access the runtime emulated)
    uint32_t quiet_device_points; // of those, the ones in a quiet window that only polled (OLDDEVPOINT off)
    uint32_t read_device_points;  // ...the reads with the attention down that returned at once (OLDDEVPOINT off)
    uint32_t service_spared; // the service thread sent back unqueued: the holder had run its work (OLDSERVICE off)
    // host calls the holder made keeping the lock (wl_xb_block_begin's NULL to the holder: the
    // deterministic mode, a raised IRQL), counted at their begin and their end (OLDSTALL off)
    uint32_t kept_calls;
    uint32_t attention_raises; // the service thread's raises while it waited for the lock (OLDATTN off)
} WlXbThreadStats;
void wl_xb_thread_stats(WlXbThreadStats *out);
// The service thread's longest wait for the guest lock since the last call, in ms (what the
// interrupts were held off for), and the id of the thread that had the lock when it began; cleared.
uint32_t wl_xb_thread_service_wait_max(uint32_t *holder);
// A thread's time off the guest lock since it was made, in microseconds of wl_xb_time_us: queued
// for its turn, in guest waits, in the card's I/O, in waits for the GPU (a span still going on counts
// up to now). A title's
// frame loop measures its own frame with it: what it waited for, and on what. Any thread.
typedef struct {
    uint64_t ready_us, waited_us, io_us, gpu_us;
} WlXbThreadTimes;
void wl_xb_thread_times(const WlXbThread *t, WlXbThreadTimes *out);
// What the stall watch counts as the guest moving on: hand-offs, safe points, waits, wakes,
// timeouts, kernel calls and the begin and end of host calls the holder keeps the lock through.
uint32_t wl_xb_thread_progress(void);
// The stall watch's state: one look every 10 s at a progress count (wl_xb_thread_progress plus the
// paging's faults and reads). Returns the seconds without progress when the look reports a stall
// (after two quiet looks, then once a minute while it lasts), else 0.
typedef struct {
    uint32_t last, quiet;
} WlXbStallWatch;
uint32_t wl_xb_stall_watch_look(WlXbStallWatch *w, uint32_t progress);
// The same look, given how long the lock's holder has been in one host call that keeps the lock
// (`call_ms`, 0: none; wl_xb_thread_host_call_ms): such a call (the deterministic mode's file flush,
// which wl_xb_block_begin does not give the lock up for) is the guest moving on until it has lasted
// WL_XB_HOST_CALL_STALL_MS; past that the quiet looks count again. With the switch OLDSTALL it is
// wl_xb_stall_watch_look.
#define WL_XB_HOST_CALL_STALL_MS 120000u
uint32_t wl_xb_stall_watch_look_call(WlXbStallWatch *w, uint32_t progress, uint64_t call_ms);
// How long the lock's holder has been in a host call that keeps the lock (wl_xb_block_begin returning
// NULL to the holder: the deterministic mode, a raised IRQL), in host milliseconds; 0: in none. Any
// thread, no lock.
uint64_t wl_xb_thread_host_call_ms(void);
// The service thread's status, every 10 s: after 20 s with no progress at all
// (wl_xb_thread_progress plus `paging`, the paging's faults and reads, and a host call the holder
// keeps the lock through), the lock's holder and every thread's state are logged (once a minute while
// the stall lasts). Returns the seconds it reported (0: no stall line).
uint32_t wl_xb_thread_stall_check(uint32_t paging);

// A histogram of waits in milliseconds (counters only: an increment per sample). Bounds, ms:
// <1 <2 <5 <10 <20 <30 <40 <60 <100 and above.
#define WL_XB_LAT_BUCKETS 10u
typedef struct {
    uint32_t n[WL_XB_LAT_BUCKETS];
    uint32_t count, max_ms;
} WlXbLatency;
void wl_xb_latency_add(WlXbLatency *h, uint64_t us);
// One log line ("<what>: <count>, ms <1:a <2:b ... max M"), and the histogram starts again; nothing
// when it is empty.
void wl_xb_latency_log(const char *tag, const char *what, WlXbLatency *h);
// The time guest threads spent in the ready queue (enqueued to handed the lock), since the last log,
// and the GPU waits' given up the lock (how long a waiter took to get it back once the GPU was done).
void wl_xb_thread_log_ready_waits(void);
// Each guest thread's stack scanned for return addresses into the image, for a frozen title.
void wl_xb_thread_log_guest_stacks(void);
// The longest host I/O a guest thread is in now, in ms (given up the lock for it: wl_xb_block_begin;
// or kept it through: wl_xb_thread_host_call_ms), and that thread's name in *who (the freeze watch).
uint64_t wl_xb_thread_host_io_ms(const char **who);

// The host memory the threads hold (registered with the census, mem_census.h, as "threads"): their
// records and host stacks; `deepest` is the most any host stack has been used, of `deepest_of`.
void wl_xb_thread_host_memory(size_t *bytes, uint32_t *stacks, size_t *deepest, size_t *deepest_of);
// Gives back the host stacks and condition variables of the threads that ended (a title's entry
// thread often does, with its stack of 256 KB) once their host threads have finished (joined then);
// returns how many. The service thread calls it now and then, and a thread's creation first.
// "reapgrace" (WlXbThreadConfig): the stacks only, 2 s after the thread's last statement.
uint32_t wl_xb_thread_reap(void);
// One INFO line: each thread's host stack, its size and the deepest it has been (KB), for sizing
// WlXbThreadConfig.host_stack_bytes; and one of the platform's object pools (wl_platform_os_pools:
// libogc's 64 mutexes, condition variables and semaphores in use, their peaks, refusals).
void wl_xb_thread_log_stacks(void);

// ---- Fibers ------------------------------------------------------------------------------------
// XAPI's fibers (xbox/kernel/xapi_fiber.c binds CreateFiber, SwitchToFiber, ... by address): a guest thread's
// contexts that it switches between by hand. XAPI's SwitchToFiber moves esp to the other fiber's stack and returns
// there, which recompiled code cannot (its frames are the host's C frames), so each fiber made here has a host
// thread of its own, parked until its turn, the way each guest thread has its own host stack: a switch saves the
// guest registers into the running fiber, hands the thread to the other one's host thread and waits for its own
// turn. The guest lock never moves (the same WlXbThread runs, its waits, kernel state and priority the thread's), so
// a switch costs two condition-variable hand-offs and the deterministic mode stays deterministic.
typedef struct WlXbFiber WlXbFiber;
typedef void (*WlXbFiberFn)(WlXbFiber *f, void *user);
// The calling thread's own context as a fiber (its root: the one wl_xb_thread_exit leaves through); the same one
// again if it has one.
WlXbFiber *wl_xb_fiber_root(void);
// A fiber whose first turn calls fn(f, user) on its host thread (`host_stack_bytes` of host stack, at least 64 KB)
// with the guest registers as the switch that gave it the turn left them (fn sets esp to its guest stack). Its fn
// returning ends the guest thread (Win32's fibers: ExitThread). NULL: no memory, or no thread to make it on.
WlXbFiber *wl_xb_fiber_make(WlXbFiberFn fn, void *user, size_t host_stack_bytes);
// Runs `to` on the calling thread, which has a fiber running (wl_xb_fiber_root first); returns when a switch gives
// the calling fiber its turn again, its guest registers as they were.
void wl_xb_fiber_switch(WlXbFiber *to);
// The fiber running on the calling thread (NULL: none).
WlXbFiber *wl_xb_fiber_current(void);
// Ends a made fiber that is not running (its host thread ends, its host stack goes back); a thread's root and the
// running fiber are not freed (false).
bool wl_xb_fiber_destroy(WlXbFiber *f);
// Switches made since the start (the 10 s report's counters).
uint32_t wl_xb_fiber_switches(void);

#ifdef __cplusplus
}
#endif
