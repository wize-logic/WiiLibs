// SPDX-License-Identifier: MIT
// The floating-point state the GPU path computes under (the NV2A model: the pusher, the vertex
// programs, the matrices, the conversions), and what it raises there.
//
// The GPU path runs on whichever thread enters the model: a guest thread whose device write (a
// channel's PUT, a register) the DSI slow path hands to the devices, the service thread (the vertical
// blank's work, irq.c), the play thread (the capture bench). Each keeps its own FPSCR (libogc's lazy
// FP context: PPCExcptFpuHandler loads a thread's own when it next computes). Nothing the guest does
// reaches the FPSCR: the x87 control word and MXCSR are guest state (recomp_types.h's
// g_fp_control_word, g_mxcsr), read by the software rounding of frndint, fist and cvtss2si alone. The
// only writers of the FPSCR in a title's image are libogc's (PPCEarlyInit: NI 1 on the main thread;
// its FP context switch), the FPSCR policy (hwcount.h: 0 on every thread at its start), the PC=24
// path's clear of OX, UX and FX, the DSI trampoline's put-back and the floating-point catcher
// ("fpcatch": VE, ZE and MSR[FE0,FE1] on guest threads).
//
// What a mode would do if it leaked (Broadway manual 2.3.4.3 tables 2-24/2-25 p83-84; PowerPC
// Programming Environments 3.3.6, 6.4.7): RN 1-3 moves a result's last bit (an overflow becomes the
// largest float, not infinity, under RN 1 and 3); NI 1 turns denormal inputs and results to 0; an
// enabled invalid operation or division by zero (VE, ZE) in the ignore-exceptions mode (MSR[FE0,FE1]
// 0, the default) leaves the target register UNCHANGED (a stale value in place of the NaN or the
// infinity); an enabled overflow or underflow (OE, UE) delivers the result with its exponent wrapped
// by 192 (single) or 1536 (double). The last two would throw vertices anywhere.
//
// The guard (on by default): at each entry into the model from outside it (wl_xb_fpstate_enter: the
// device write or vertical blank that takes the model's depth from 0) the caller's FPSCR is saved and
// the known one put in its place (wl_xb_fpstate_known: the FPSCR policy's value, 0 by default, with
// fpcatch's VE and ZE when it is armed), its exception bits clear; at the exit (wl_xb_fpstate_leave)
// the caller's is put back, so the GPU path's own exceptions never reach the guest thread's FPSCR
// either. Off ("gpufpscrold" in the title folder, WL_XB_GPUFPSCROLD on the host, or the play step
// `switch gpufpscrold on` from the next entry on): the FPSCR is only read, as before. Each entry and exit is counted either way (a mffs at each, a mtfsf at each with the
// guard: three cycles each, Broadway manual table 6-7 p233; a device write costs a DSI fault), and the
// runtime's 10 s report has the line
//   fpstate: the GPU path entered N times on T threads, the FPSCR control seen CC (known KK: O entries
//   other, the first FFFFFFFF on thread X), MSR[FE] F entries; raised inside: invalid I (kinds), x/0 Z,
//   overflow V, underflow U, inexact X spans; guard on (KK in, the caller's put back) | threads ...
// On the host (no FPSCR) the same is read from <fenv.h>: the rounding direction as RN and the
// exception flags as VX, ZX, OX, UX and XX (x86's ordered compares raise invalid on a quiet NaN, which
// the PowerPC's fcmpu does not), the guard fegetenv / FE_DFL_ENV / fesetenv; MSR is not read.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "wl/base/base.h"

#if !((defined(__PPC__) || defined(__powerpc__)) && !defined(__powerpc64__))
#include <fenv.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define WL_XB_FPSTATE_THREADS 8u // threads kept by name in the report (beyond them: counted only)

// One entry's state: the caller's FPSCR (or <fenv.h> image), kept for the exit
typedef struct {
    uint32_t caller;   // the FPSCR as the caller left it
    uint32_t in;       // the FPSCR the GPU path began with (the known one with the guard)
    bool guarded;      // the guard put `in` in place, and puts `caller` back
#if !((defined(__PPC__) || defined(__powerpc__)) && !defined(__powerpc64__))
    fenv_t env; // the caller's environment (fegetenv), put back with the guard
#endif
} WlXbFpEntry;

typedef struct {
    uint32_t entries;      // entries into the model from outside it
    uint32_t odd;          // entries whose control bits (FPSCR bits 24-31) were not the known ones
    uint32_t control_or;   // the control bits seen at the entries (OR)
    uint32_t first_odd;    // the first odd entry's FPSCR, and its thread
    uint32_t first_odd_thread;
    uint32_t sticky_in_or; // the exception bits the callers had set (OR)
    uint32_t msr_fe;       // entries in a precise floating-point exception mode (MSR[FE0] or [FE1]; the Wii)
    uint32_t invalid, zero_divide, overflow, underflow, inexact; // spans that raised each
    uint32_t invalid_kinds;     // the invalid operations' kinds raised (WL_FPCATCH_K_*, the PowerPC)
    uint32_t last_raised;       // the last span's raised exception bits that were not inexact alone
    uint32_t threads;           // threads seen (at most WL_XB_FPSTATE_THREADS by name)
    uint32_t thread[WL_XB_FPSTATE_THREADS];
    uint32_t thread_entries[WL_XB_FPSTATE_THREADS];
    uint32_t thread_last[WL_XB_FPSTATE_THREADS]; // each one's FPSCR at its last entry
    uint32_t known;             // the FPSCR the guard puts in place
    bool guard;
    bool real;                  // a real FPSCR (the PowerPC), not the <fenv.h> image
} WlXbFpStats;

// The guard on or off (boot.c: "gpufpscrold" off), its known FPSCR taken again from the FPSCR policy
// and fpcatch's enables in force (call it after both are set)
void wl_xb_fpstate_set_guard(bool on);
bool wl_xb_fpstate_guard(void);
uint32_t wl_xb_fpstate_known(void);

// The FPSCR (the PowerPC) or its <fenv.h> image (elsewhere) now
uint32_t wl_xb_fpstate_read(void);
// The PowerPC's FPSCR written whole (mtfsf 0xff); elsewhere the rounding direction (RN) and the
// exception flags of the image. For the tests.
void wl_xb_fpstate_write(uint32_t fpscr);

// An entry into the model from outside it, and its exit (the same thread, in order). Called with the
// model's depth 0 (nv2a_adapter.c), so never twice at once.
void wl_xb_fpstate_enter(WlXbFpEntry *e);
void wl_xb_fpstate_leave(const WlXbFpEntry *e);

void wl_xb_fpstate_stats(WlXbFpStats *out);
// The 10 s line ("fpstate: ...", after `tag`); nothing when the model was never entered
void wl_xb_fpstate_log(const char *tag);
// The line itself (the tests): the length written
size_t wl_xb_fpstate_text(const WlXbFpStats *s, char *out, size_t size);
// Forgets the counts (the tests); the guard's setting stays
void wl_xb_fpstate_reset(void);

// The x87 control words a recompiled title loads. Code lifted with --x87-pc53 (xbox_recomp.py's
// x87_pc53, on by default) rounds no x87 operation to the PC field's precision: the title is taken
// never to select single precision (an Xbox thread starts at 0x027F, PC=53; Halo's only fldcw are
// its C runtime's rounding-control changes). Each fldcw's value goes through recomp_types.h's
// RECOMP_FLDCW, which calls recomp_fldcw_seen (here) for a PC=24 value -- logged as a warning, once
// per value: the title's float results then differ from the x87's -- and, with the watch on, for
// every value: "x87watch" in the title folder (WL_XB_X87WATCH on the host) counts each distinct
// value (16 kept), logs it when first seen, and adds to the 10 s report the line
//   x87watch: fldcw 0x027F x N, 0x0E7F x M, ... (PC=24: none | N)
// Off, an fldcw costs a test of two bits and of the flag.
void wl_xb_fpstate_set_x87watch(bool on);
uint16_t recomp_fldcw_seen(uint16_t cw);
// The counts so far (the tests): the distinct values seen (at most max into values/counts) and the
// PC=24 loads; returns the number of distinct values
unsigned wl_xb_fpstate_x87watch(uint16_t *values, uint32_t *counts, unsigned max, uint32_t *pc24);

#ifdef __cplusplus
}
#endif
