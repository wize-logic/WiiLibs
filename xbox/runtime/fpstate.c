// SPDX-License-Identifier: MIT
// The floating-point state the GPU path computes under (fpstate.h).
#include "xbox/runtime/fpstate.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "wl/base/runswitch.h"
#include "wl/platform/fpcatch.h"
#include "wl/platform/hwcount.h"
#include "wl/platform/platform.h"

#if (defined(__PPC__) || defined(__powerpc__)) && !defined(__powerpc64__)
#define FP_REAL 1
#else
#define FP_REAL 0
#endif

#define CONTROL_BITS 0x000000FFu // FPSCR bits 24-31: VE OE UE ZE XE NI RN
#define EXC_BITS (WL_FPSCR_VX | WL_FPSCR_OX | WL_FPSCR_UX | WL_FPSCR_ZX | WL_FPSCR_XX)
#define VX_KINDS                                                                                                   \
    (WL_FPSCR_VXSNAN | WL_FPSCR_VXISI | WL_FPSCR_VXIDI | WL_FPSCR_VXZDZ | WL_FPSCR_VXIMZ | WL_FPSCR_VXVC |         \
     WL_FPSCR_VXSOFT | WL_FPSCR_VXSQRT | WL_FPSCR_VXCVI)
#define STICKY_BITS (WL_FPSCR_FX | EXC_BITS | VX_KINDS)

// The counts: written by the thread in the model alone (its depth taken from 0 under the guest lock
// or the service's turn: nv2a_adapter.c), read by the report
static WlXbFpStats g_fs;
static volatile bool g_old; // "gpufpscrold": the guard off (a run switch too: the play step `switch gpufpscrold on`)
static bool g_registered;
static uint32_t g_known;

#if FP_REAL
static uint32_t fpscr_get(void) {
    union {
        double d;
        uint64_t u;
    } v;
    __asm__ __volatile__("mffs %0" : "=f"(v.d));
    return (uint32_t)v.u;
}

// mtfsf with all eight fields (FEX and VX follow the bits they summarize)
static void fpscr_put(uint32_t value) {
    union {
        double d;
        uint64_t u;
    } v;
    v.u = value;
    __asm__ __volatile__("mtfsf 0xff,%0" : : "f"(v.d) : "memory");
}
#else
static uint32_t fpscr_get(void) {
    uint32_t v = 0;
    switch (fegetround()) {
#ifdef FE_TOWARDZERO
    case FE_TOWARDZERO: v = 1u; break;
#endif
#ifdef FE_UPWARD
    case FE_UPWARD: v = 2u; break;
#endif
#ifdef FE_DOWNWARD
    case FE_DOWNWARD: v = 3u; break;
#endif
    default: break;
    }
    int ex = fetestexcept(FE_ALL_EXCEPT);
#ifdef FE_INVALID
    v |= (ex & FE_INVALID) != 0 ? WL_FPSCR_VX : 0u;
#endif
#ifdef FE_DIVBYZERO
    v |= (ex & FE_DIVBYZERO) != 0 ? WL_FPSCR_ZX : 0u;
#endif
#ifdef FE_OVERFLOW
    v |= (ex & FE_OVERFLOW) != 0 ? WL_FPSCR_OX : 0u;
#endif
#ifdef FE_UNDERFLOW
    v |= (ex & FE_UNDERFLOW) != 0 ? WL_FPSCR_UX : 0u;
#endif
#ifdef FE_INEXACT
    v |= (ex & FE_INEXACT) != 0 ? WL_FPSCR_XX : 0u;
#endif
    return v;
}

static void fpscr_put(uint32_t value) {
    static const int k_round[4] = {
        FE_TONEAREST,
#ifdef FE_TOWARDZERO
        FE_TOWARDZERO,
#else
        FE_TONEAREST,
#endif
#ifdef FE_UPWARD
        FE_UPWARD,
#else
        FE_TONEAREST,
#endif
#ifdef FE_DOWNWARD
        FE_DOWNWARD,
#else
        FE_TONEAREST,
#endif
    };
    (void)fesetround(k_round[value & 3u]);
    int ex = 0;
#ifdef FE_INVALID
    ex |= (value & WL_FPSCR_VX) != 0u ? FE_INVALID : 0;
#endif
#ifdef FE_DIVBYZERO
    ex |= (value & WL_FPSCR_ZX) != 0u ? FE_DIVBYZERO : 0;
#endif
#ifdef FE_OVERFLOW
    ex |= (value & WL_FPSCR_OX) != 0u ? FE_OVERFLOW : 0;
#endif
#ifdef FE_UNDERFLOW
    ex |= (value & WL_FPSCR_UX) != 0u ? FE_UNDERFLOW : 0;
#endif
#ifdef FE_INEXACT
    ex |= (value & WL_FPSCR_XX) != 0u ? FE_INEXACT : 0;
#endif
    (void)feclearexcept(FE_ALL_EXCEPT);
    if (ex != 0) {
        (void)feraiseexcept(ex);
    }
}
#endif

static uint32_t known_now(void) {
    uint32_t v = 0;
    if (!wl_fpscr_policy_value(wl_fpscr_policy(), &v)) {
        v = 0; // ("fpscrold": libogc's 0 on every thread but the main one)
    }
    uint32_t en = wl_fpcatch_enables();
    v |= (en & WL_FPCATCH_VE) != 0u ? WL_FPSCR_VE : 0u;
    v |= (en & WL_FPCATCH_ZE) != 0u ? WL_FPSCR_ZE : 0u;
    return v;
}

void wl_xb_fpstate_set_guard(bool on) {
    g_known = known_now();
    g_old = !on;
    if (!g_registered) {
        g_registered = wl_runswitch_register("gpufpscrold", &g_old) == WL_OK;
    }
}

bool wl_xb_fpstate_guard(void) {
    return !g_old;
}

uint32_t wl_xb_fpstate_known(void) {
    return g_known;
}

uint32_t wl_xb_fpstate_read(void) {
    return fpscr_get();
}

void wl_xb_fpstate_write(uint32_t fpscr) {
    fpscr_put(fpscr);
}

static void note_thread(uint32_t fpscr) {
    uint32_t self = wl_platform_thread_self_id();
    uint32_t n = g_fs.threads < WL_XB_FPSTATE_THREADS ? g_fs.threads : WL_XB_FPSTATE_THREADS;
    for (uint32_t i = 0; i < n; i++) {
        if (g_fs.thread[i] == self) {
            g_fs.thread_entries[i]++;
            g_fs.thread_last[i] = fpscr;
            return;
        }
    }
    if (g_fs.threads < WL_XB_FPSTATE_THREADS) {
        g_fs.thread[n] = self;
        g_fs.thread_entries[n] = 1;
        g_fs.thread_last[n] = fpscr;
    }
    g_fs.threads++;
}

void wl_xb_fpstate_enter(WlXbFpEntry *e) {
    uint32_t caller = fpscr_get();
#if !FP_REAL
    (void)fegetenv(&e->env);
#endif
    e->caller = caller;
    e->guarded = !g_old;
    g_fs.entries++;
    if ((caller & CONTROL_BITS) != g_known) {
        if (g_fs.odd++ == 0u) {
            g_fs.first_odd = caller;
            g_fs.first_odd_thread = wl_platform_thread_self_id();
        }
    }
    g_fs.control_or |= caller & CONTROL_BITS;
    g_fs.sticky_in_or |= caller & STICKY_BITS;
#if defined(__wii__)
    uint32_t msr;
    __asm__ __volatile__("mfmsr %0" : "=r"(msr));
    g_fs.msr_fe += (msr & 0x00000900u) != 0u ? 1u : 0u; // MSR[FE0] bit 20, [FE1] bit 23 (IBM numbering)
#endif
    note_thread(caller);
    if (e->guarded) {
#if FP_REAL
        fpscr_put(g_known);
#else
        (void)fesetenv(FE_DFL_ENV);
        if (g_known != 0u) {
            fpscr_put(g_known);
        }
#endif
        e->in = g_known;
    } else {
        e->in = caller;
    }
}

void wl_xb_fpstate_leave(const WlXbFpEntry *e) {
    uint32_t now = fpscr_get();
    // what the span raised: with the guard all of it (it began with the bits clear), without it what it
    // turned on
    uint32_t raised = now & (e->guarded ? STICKY_BITS : ~e->in & STICKY_BITS);
    if (e->guarded) {
#if FP_REAL
        fpscr_put(e->caller);
#else
        (void)fesetenv(&e->env);
#endif
    }
    if ((raised & EXC_BITS) == 0u) {
        return;
    }
    g_fs.invalid += (raised & (WL_FPSCR_VX | VX_KINDS)) != 0u ? 1u : 0u;
    g_fs.zero_divide += (raised & WL_FPSCR_ZX) != 0u ? 1u : 0u;
    g_fs.overflow += (raised & WL_FPSCR_OX) != 0u ? 1u : 0u;
    g_fs.underflow += (raised & WL_FPSCR_UX) != 0u ? 1u : 0u;
    g_fs.inexact += (raised & WL_FPSCR_XX) != 0u ? 1u : 0u;
    g_fs.invalid_kinds |= wl_fpcatch_kinds(raised & ~(WL_FPSCR_ZE | WL_FPSCR_ZX));
    if ((raised & (EXC_BITS & ~WL_FPSCR_XX)) != 0u) {
        g_fs.last_raised = raised;
    }
}

void wl_xb_fpstate_stats(WlXbFpStats *out) {
    if (out == NULL) {
        return;
    }
    *out = g_fs;
    out->known = g_known;
    out->guard = !g_old;
    out->real = FP_REAL != 0;
}

void wl_xb_fpstate_reset(void) {
    memset(&g_fs, 0, sizeof g_fs);
}

static size_t put_text(char *out, size_t size, size_t at, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static size_t put_text(char *out, size_t size, size_t at, const char *fmt, ...) {
    if (at >= size) {
        return at;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + at, size - at, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return at;
    }
    return at + (size_t)n < size ? at + (size_t)n : size - 1u;
}

size_t wl_xb_fpstate_text(const WlXbFpStats *s, char *out, size_t size) {
    if (out == NULL || size == 0) {
        return 0;
    }
    out[0] = '\0';
    char kinds[96];
    (void)wl_fpcatch_kind_name(s->invalid_kinds, kinds, sizeof kinds);
    size_t at = put_text(out, size, 0,
                         "fpstate: the GPU path entered %u times on %u threads, the %s control seen %02x (known %02x: "
                         "%u entries other",
                         (unsigned)s->entries, (unsigned)s->threads, s->real ? "FPSCR's" : "fenv image's",
                         (unsigned)s->control_or, (unsigned)s->known, (unsigned)s->odd);
    if (s->odd != 0u) {
        at = put_text(out, size, at, ", the first %08x on thread %08x", (unsigned)s->first_odd,
                      (unsigned)s->first_odd_thread);
    }
    at = put_text(out, size, at,
                  "), callers' exception bits %08x, MSR[FE] %u entries; raised inside: invalid %u (%s), x/0 %u, "
                  "overflow %u, underflow %u, inexact %u spans",
                  (unsigned)s->sticky_in_or, (unsigned)s->msr_fe, (unsigned)s->invalid,
                  s->invalid != 0u && s->real ? kinds : "-", (unsigned)s->zero_divide, (unsigned)s->overflow,
                  (unsigned)s->underflow, (unsigned)s->inexact);
    if (s->last_raised != 0u) {
        at = put_text(out, size, at, " (the last %08x)", (unsigned)s->last_raised);
    }
    if (s->guard) {
        at = put_text(out, size, at, "; guard on (%08x in, the caller's put back)", (unsigned)s->known);
    } else {
        at = put_text(out, size, at, "; guard off (gpufpscrold: the caller's FPSCR)");
    }
    uint32_t n = s->threads < WL_XB_FPSTATE_THREADS ? s->threads : WL_XB_FPSTATE_THREADS;
    at = put_text(out, size, at, " | threads");
    for (uint32_t i = 0; i < n; i++) {
        at = put_text(out, size, at, " %08x x%u %08x", (unsigned)s->thread[i], (unsigned)s->thread_entries[i],
                      (unsigned)s->thread_last[i]);
    }
    if (s->threads > n) {
        at = put_text(out, size, at, " +%u", (unsigned)(s->threads - n));
    }
    return at;
}

// The x87 control words (fpstate.h): written by guest threads (one at a time, under the guest lock),
// read by the report. g_recomp_fldcw_watch and recomp_fldcw_seen replace recomp_types.h's weak stand-ins.
#define CW_KEPT 16u
int g_recomp_fldcw_watch;
static struct {
    uint16_t value;
    uint32_t count;
} g_cw[CW_KEPT];
static unsigned g_cw_kinds;
static uint32_t g_cw_pc24, g_cw_more; // PC=24 loads; values beyond the table

void wl_xb_fpstate_set_x87watch(bool on) {
    g_recomp_fldcw_watch = on ? 1 : 0;
}

uint16_t recomp_fldcw_seen(uint16_t cw) {
    bool pc24 = (cw & 0x300u) == 0u;
    g_cw_pc24 += pc24 ? 1u : 0u;
    unsigned i = 0;
    while (i < g_cw_kinds && g_cw[i].value != cw) {
        i++;
    }
    if (i == g_cw_kinds) {
        if (i == CW_KEPT) {
            g_cw_more++;
            return cw;
        }
        g_cw[i].value = cw;
        g_cw[i].count = 0;
        g_cw_kinds++;
        static const char *const pc[4] = {"24", "?", "53", "64"};
        static const char *const rc[4] = {"nearest", "down", "up", "toward zero"};
        if (pc24) {
            WL_LOG_W("x87watch", "fldcw 0x%04X: PC=24, single precision, which code lifted with x87_pc53 does not round to",
                     cw);
        } else {
            WL_LOG_I("x87watch", "fldcw 0x%04X (PC=%s, RC=%s): value %u", cw, pc[(cw >> 8) & 3u], rc[(cw >> 10) & 3u],
                     i + 1u);
        }
    }
    g_cw[i].count++;
    return cw;
}

unsigned wl_xb_fpstate_x87watch(uint16_t *values, uint32_t *counts, unsigned max, uint32_t *pc24) {
    for (unsigned i = 0; i < g_cw_kinds && i < max; i++) {
        values[i] = g_cw[i].value;
        counts[i] = g_cw[i].count;
    }
    if (pc24 != NULL) {
        *pc24 = g_cw_pc24;
    }
    return g_cw_kinds;
}

static void x87watch_log(const char *tag) {
    if (!g_recomp_fldcw_watch && g_cw_kinds == 0u) {
        return;
    }
    char line[400];
    size_t at = put_text(line, sizeof line, 0, "x87watch: fldcw");
    for (unsigned i = 0; i < g_cw_kinds; i++) {
        at = put_text(line, sizeof line, at, "%s 0x%04X x %lu", i ? "," : "", g_cw[i].value,
                      (unsigned long)g_cw[i].count);
    }
    if (g_cw_more != 0u) {
        at = put_text(line, sizeof line, at, ", %lu of other values", (unsigned long)g_cw_more);
    }
    if (g_cw_kinds == 0u) {
        at = put_text(line, sizeof line, at, " none yet");
    }
    if (g_cw_pc24 != 0u) {
        (void)put_text(line, sizeof line, at, " (PC=24: %lu)", (unsigned long)g_cw_pc24);
        WL_LOG_W(tag, "%s", line);
    } else {
        (void)put_text(line, sizeof line, at, " (PC=24: none)");
        WL_LOG_I(tag, "%s", line);
    }
}

void wl_xb_fpstate_log(const char *tag) {
    x87watch_log(tag);
    WlXbFpStats s;
    wl_xb_fpstate_stats(&s);
    if (s.entries == 0u) {
        return;
    }
    char line[640];
    (void)wl_xb_fpstate_text(&s, line, sizeof line);
    if (s.odd != 0u || s.msr_fe != 0u) {
        WL_LOG_W(tag, "%s", line);
    } else {
        WL_LOG_I(tag, "%s", line);
    }
}
