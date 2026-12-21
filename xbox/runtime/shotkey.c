// SPDX-License-Identifier: MIT
// The button (shotkey.h): a press noted at the vertical blank, the set taken at the harness's frame.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/overlay.h"
#include "wl/platform/tex_trace.h"
#include "xbox/runtime/devices.h"
#include "xbox/runtime/flightvideo.h"
#include "xbox/runtime/irq.h"
#include "xbox/runtime/lean.h"
#include "xbox/runtime/play.h"
#include "xbox/runtime/shotkey.h"
#include "xbox/runtime/thread.h"
#if defined(WL_XBRT_HAVE_NV2A)
#include "xbox/gpu/nv2a_flight.h"
_Static_assert(WL_XB_AUTOSET_KEYS == WL_NV2A_FLIGHT_KEYS, "the automatic sets' kinds are the flight recorder's");
#endif

#define TAG "play"
#define WAIT_US 10000000u // a press waits this long at most for the script's own picture or capture
#define SET_NAME_MAX (WL_XB_SHOTKEY_PREFIX_MAX + 16)

static struct {
    uint32_t pressed;    // taps not yet routed (several may come between two of the harness's frames)
    bool whole_due;      // a press routed to a whole set, not yet begun (its number whole_num)
    uint32_t whole_num;
    WlXbShotkeyHold hold; // the button's hold (tap or leave)
    bool leave;          // held for the loader: left at the harness's next frame
    bool leave_old;      // "homeexitold": wl_xb_process_exit even from the interrupt work
    bool leave_asked;    // the exit asked for from the interrupt work (once)
    uint64_t pressed_us; // when it was taken note of (the frame's clock)
    bool waiting;
    bool taking; // a set being written
    uint32_t presses;
    int host; // the host's timed sets: -1 not read yet, 0 off, 1 on
    bool in_level, level_due;
    uint64_t level_us;
    bool booted;
    uint64_t boot_us; // the clock at the runtime's first vertical blank or harness frame: "since boot"
    // the automatic sets: on, one due (its fault), the one waiting is automatic, taken, faults that took none
    bool autoset, auto_due, waiting_auto;
    WlXbAutosetGate agate;
#if defined(WL_XBRT_HAVE_NV2A)
    WlNv2aFlightFault auto_fault;
#endif
    uint32_t autos, autos_refused;
    // every press counts (shotkey.h): the router; a press's set without a capture under way (its number), the press
    // waiting for the pictures (its number, since); the set being written's name; the presses by route
    WlXbShotkeyRouter router;
    bool lite, queued;
    uint32_t lite_num, queued_num;
    uint64_t queued_us;
    char taking_name[SET_NAME_MAX];
    uint32_t taking_num; // (its number)
    // the run's name before every set's (wl_xb_shotkey_run_name: "<run>_"), and the sets while a stream runs
    char prefix[WL_XB_SHOTKEY_PREFIX_MAX + 2];
    bool stream_capture;  // "streamsetold": an automatic set while a stream runs takes its capture
    uint32_t autos_alone; // automatic sets taken as their flight record alone (a stream ran)
    uint32_t routed[WL_XB_PRESS_FLIGHT + 1];
    // the badge: owed (its text and route), shown since (the platform's clock), hooked into the frame; drawn so far
    bool mark_due, mark_shown, mark_hooked;
    WlXbPressRoute mark_route;
    uint32_t mark_first; // (the first press of those the badge owes: "P03-07")
    char mark_text[12];
    // the presses whose flight record waits for the recorder (one dump at a time), oldest first
    uint32_t flight_wait[8], flight_waits;
    uint64_t mark_from;
    uint32_t marks;
    // the host's burst (WL_XB_SHOTKEY_BURST): presses left, their gap, the next's time, those pressed
    uint32_t burst_left, burst_gap_us, burst_pressed;
    uint64_t burst_next;
    // and the set held as being written this long after it is (a card's write, which the host's disk does not take)
    uint64_t burst_hold_us, hold_until;
} K = {.host = -1, .router = {.old = false}};

// seconds since boot (the console's clock counts from the year 2000, not from boot: a run printed 846 million)
static double since_boot(uint64_t now) {
    if (!K.booted) {
        K.booted = true;
        K.boot_us = now;
    }
    return (double)(now - K.boot_us) / 1e6;
}

// a set's name: the run's prefix, its kind ("press", "auto") and number
void wl_xb_shotkey_set_name(char *out, size_t cap, const char *kind, uint32_t num) {
    snprintf(out, cap, "%s%s_%02u", K.prefix, kind, (unsigned)num);
}

void wl_xb_shotkey_run_name(const char *run) {
    size_t n = 0;

    K.prefix[0] = '\0';
    if (run == NULL) {
        return;
    }
    // (a file name's characters alone, WL_XB_SHOTKEY_PREFIX_MAX of them at most: runopts.c checked them already)
    for (const char *c = run; *c != '\0' && n < WL_XB_SHOTKEY_PREFIX_MAX; c++) {
        bool ok = (*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || *c == '_' ||
                  *c == '-' || *c == '.';
        K.prefix[n++] = ok ? *c : '_';
    }
    if (n != 0u) {
        K.prefix[n++] = '_';
        K.prefix[n] = '\0';
        WL_LOG_I(TAG, "sets: named %spress_NN and %sauto_NN (the run's name, run=)", K.prefix, K.prefix);
    }
}

void wl_xb_shotkey_stream_sets(bool capture) {
    K.stream_capture = capture;
    if (capture) {
        WL_LOG_I(TAG, "streamsetold: an automatic set while a stream runs takes its capture (the game waits for it)");
    }
}

uint32_t wl_xb_shotkey_autos_alone(void) {
    return K.autos_alone;
}

bool wl_xb_shotkey_held(const WlRawInput *raw) {
    for (uint32_t i = 0; i < WL_INPUT_MAX_REMOTES; i++) {
        if (raw->remotes[i].connected && (raw->remotes[i].buttons & (WL_WM_HOME | WL_CC_HOME)) != 0) {
            return true;
        }
    }
    for (uint32_t i = 0; i < WL_INPUT_MAX_PADS; i++) {
        uint16_t chord = WL_PAD_Z | WL_PAD_START;
        if (raw->pads[i].connected && (raw->pads[i].buttons & chord) == chord) {
            return true;
        }
    }
    return false;
}

bool wl_xb_shotkey_gate(WlXbShotkeyGate *g, uint64_t now_us, bool busy) {
    if (busy || (g->any && now_us - g->last_us < WL_XB_SHOTKEY_GAP_US)) {
        return false;
    }
    g->any = true;
    g->last_us = now_us;
    return true;
}

WlXbPressRoute wl_xb_shotkey_route(WlXbShotkeyRouter *r, uint64_t now_us, bool busy, bool pictures) {
    if (r->old) {
        return wl_xb_shotkey_gate(&r->gate, now_us, busy) ? WL_XB_PRESS_WHOLE : WL_XB_PRESS_REFUSED;
    }
    if (!busy && !r->queued && wl_xb_shotkey_gate(&r->gate, now_us, false)) {
        return WL_XB_PRESS_WHOLE;
    }
    if (r->queued) {
        return WL_XB_PRESS_FLIGHT; // (one press waits for the pictures at most: this one's moment kept in its record)
    }
    if (pictures) {
        return WL_XB_PRESS_PICTURES;
    }
    r->queued = true;
    return WL_XB_PRESS_QUEUED;
}

void wl_xb_shotkey_route_begun(WlXbShotkeyRouter *r) {
    r->queued = false;
}

const char *wl_xb_shotkey_route_name(WlXbPressRoute route) {
    static const char *const k_names[] = {"refused", "whole", "pictures", "queued", "flight"};
    return (unsigned)route < sizeof k_names / sizeof k_names[0] ? k_names[route] : "?";
}

uint32_t wl_xb_shotkey_mark_rgba(WlXbPressRoute route) {
    switch (route) {
    case WL_XB_PRESS_WHOLE:
        return 0x20A040E0u; // green: a whole set
    case WL_XB_PRESS_PICTURES:
    case WL_XB_PRESS_QUEUED:
        return 0xD08010E0u; // amber: no capture
    default:
        return 0xC02020E0u; // red: the flight record alone
    }
}

void wl_xb_shotkey_every_press(bool on) {
    K.router.old = !on;
    if (!on) {
        WL_LOG_I(TAG, "pressold: a press while a set is written, or within 2 s of the last, is refused; no badge");
    }
}

uint32_t wl_xb_shotkey_routed(WlXbPressRoute route) {
    return (unsigned)route <= WL_XB_PRESS_FLIGHT ? K.routed[route] : 0u;
}

uint32_t wl_xb_shotkey_marks(void) {
    return K.marks;
}

WlXbShotkeyAct wl_xb_shotkey_hold(WlXbShotkeyHold *h, bool held, uint64_t now_us) {
    if (held && !h->down) {
        h->down = true;
        h->left = false;
        h->since_us = now_us;
    } else if (held) {
        if (!h->left && now_us - h->since_us >= WL_XB_SHOTKEY_LEAVE_US) {
            h->left = true;
            return WL_XB_SHOTKEY_LEAVE;
        }
    } else if (h->down) {
        h->down = false;
        if (!h->left && now_us - h->since_us < WL_XB_SHOTKEY_TAP_US) {
            return WL_XB_SHOTKEY_TAP;
        }
    }
    return WL_XB_SHOTKEY_NONE;
}

void wl_xb_shotkey_home_exit_old(bool old) {
    K.leave_old = old;
    if (old) {
        WL_LOG_I(TAG, "homeexitold: the hold leaves from the interrupt work itself (the service thread parked there)");
    }
}

// back to the loader as the script step `quit` (play.c): the log flushed, the process ended. A guest
// thread's own code (the harness's frame) ends there as `quit` does; the interrupt work (the service
// thread's, or a holder's poll that ran it: no harness) asks for the exit and returns (shotkey.h)
static void leave(void) {
    WlXbThread *self = wl_xb_current();
    bool from_work = self == NULL || self->is_service || wl_xb_in_service();
    if (from_work && !K.leave_old) {
        if (K.leave_asked) {
            return;
        }
        K.leave_asked = true;
        WL_LOG_I(TAG, "button: held %.1f s: returning to the loader (asked from the interrupt work on %s)",
                 (double)WL_XB_SHOTKEY_LEAVE_US / 1e6, self != NULL ? self->name : "a host thread");
        wl_platform_log_flush();
        wl_xb_process_exit_request(0);
        return;
    }
    WL_LOG_I(TAG, "button: held %.1f s: returning to the loader", (double)WL_XB_SHOTKEY_LEAVE_US / 1e6);
    wl_platform_log_flush();
    wl_xb_process_exit(0);
}

void wl_xb_shotkey_input(const WlRawInput *raw) {
    uint64_t now = wl_xb_time_us();
    (void)since_boot(now); // (the boot's stamp, at the first vertical blank)
    WlXbShotkeyAct a = wl_xb_shotkey_hold(&K.hold, wl_xb_shotkey_held(raw), now);
    if (a == WL_XB_SHOTKEY_TAP && !WL_XB_LEAN) { // (the lean build: no sets, lean.h)
        K.pressed += K.pressed < 64u ? 1u : 0u;
    } else if (a == WL_XB_SHOTKEY_LEAVE) {
        if (wl_xb_play_active()) {
            K.leave = true; // (the harness's frame leaves, as `quit` does, after a set being written)
        } else {
            leave(); // (no harness: the interrupt work, lock held: the exit asked for, leave())
        }
    }
}

uint32_t wl_xb_shotkey_presses(void) {
    return K.presses;
}

bool wl_xb_autoset_gate(WlXbAutosetGate *g, uint64_t now_us, unsigned key) {
    key %= WL_XB_AUTOSET_KEYS;
    if (g->taken >= WL_XB_AUTOSET_MAX || (g->any && now_us - g->last_us < WL_XB_AUTOSET_GAP_US) ||
        g->key_any[key] >= WL_XB_AUTOSET_KIND_MAX ||
        (g->key_any[key] != 0 && now_us - g->key_us[key] < WL_XB_AUTOSET_KIND_US)) {
        return false;
    }
    g->any = true;
    g->last_us = now_us;
    g->taken++;
    g->key_any[key]++;
    g->key_us[key] = now_us;
    return true;
}

void wl_xb_shotkey_auto(bool on) {
    K.autoset = on;
    memset(&K.agate, 0, sizeof K.agate);
}

uint32_t wl_xb_shotkey_autos(void) {
    return K.autos;
}

uint32_t wl_xb_shotkey_autos_refused(void) {
    return K.autos_refused;
}

// the checkers' faults since the last frame (nv2a_flight.h): one that passes the limits makes a set due
static void auto_poll(uint64_t now) {
#if defined(WL_XBRT_HAVE_NV2A)
    WlNv2aFlightFault f[8];
    unsigned n = wl_nv2a_flight_faults_take(f, 8), i;

    if (n == 0) {
        return;
    }
    if (K.auto_due || K.waiting || K.taking || K.pressed != 0u || K.whole_due || K.lite || K.queued ||
        !wl_xb_play_active()) {
        K.autos_refused += n;
        return;
    }
    for (i = 0; i < n && i < 8u; i++) {
        if (wl_xb_autoset_gate(&K.agate, now, f[i].key)) {
            K.auto_due = true;
            K.auto_fault = f[i];
            K.autos_refused += n - 1u;
            return;
        }
    }
    K.autos_refused += n;
#else
    (void)now;
#endif
}

// the host's timed sets: one WL_XB_SHOTKEY_HOST_US after the title's "tick" comes to 0 or more
static void host_timer(uint64_t now) {
    int64_t tick = -1;
    bool in = wl_xb_play_number("tick", &tick) && tick >= 0;
    if (in && !K.in_level) {
        K.level_due = true;
        K.level_us = now;
    }
    K.in_level = in;
    if (K.level_due && now - K.level_us >= WL_XB_SHOTKEY_HOST_US) {
        K.level_due = false;
        K.pressed++;
        WL_LOG_I(TAG, "button: the host's set (WL_XB_SHOTKEY), %.1f s into the level",
                 (double)(now - K.level_us) / 1e6);
        const char *burst = getenv("WL_XB_SHOTKEY_BURST");
        if (burst != NULL && burst[0] != '\0') {
            char *end = NULL;
            unsigned long n = strtoul(burst, &end, 10), gap = WL_XB_SHOTKEY_BURST_US / 1000u;
            unsigned long hold = 0;
            if (end != NULL && *end == ':') {
                gap = strtoul(end + 1, &end, 10);
                if (end != NULL && *end == ':') {
                    hold = strtoul(end + 1, NULL, 10);
                }
            }
            K.burst_hold_us = (uint64_t)(hold < 600000u ? hold : 600000u) * 1000u;
            K.burst_left = n < 64u ? (uint32_t)n : 64u;
            K.burst_gap_us = (uint32_t)(gap < 60000u ? gap : 60000u) * 1000u;
            K.burst_next = now + K.burst_gap_us;
            K.burst_pressed = 0;
        }
    }
    // the burst: its presses while the set is written (one at the harness's frame each gap; a gap of 0: all at once)
    if (K.burst_left != 0u && now >= K.burst_next && !K.pressed && !K.whole_due) {
        if (!K.taking) {
            WL_LOG_I(TAG, "button: the host's burst (WL_XB_SHOTKEY_BURST): %s; %u presses not pressed",
                     K.burst_pressed == 0u ? "the set was not begun or already written" : "the set written",
                     (unsigned)K.burst_left);
            K.burst_left = 0;
            return;
        }
        uint32_t n = K.burst_gap_us == 0u ? K.burst_left : 1u;
        K.pressed += n;
        K.burst_left -= n;
        K.burst_pressed += n;
        K.burst_next = now + K.burst_gap_us;
        WL_LOG_I(TAG, "button: the host's burst (WL_XB_SHOTKEY_BURST): %u press%s while %s is written (%u of %u)",
                 (unsigned)n, n == 1u ? "" : "es", K.taking_name, (unsigned)K.burst_pressed,
                 (unsigned)(K.burst_pressed + K.burst_left));
    }
}

// ---- the badge: each press confirmed on the screen, in no picture (shotkey.h)

static void mark_draw(void *user, uint32_t width, uint32_t height) {
    (void)user;
    (void)height;
    if (!K.mark_due || wl_xb_play_pictures_pending()) {
        return; // (a picture is asked for or under way: the frame may be it, so nothing over it)
    }
    uint64_t now = wl_platform_time_us();
    if (!K.mark_shown) {
        K.mark_shown = true;
        K.mark_from = now;
        K.marks++;
        WL_LOG_I(TAG, "button: %s on the screen from GX frame %u (%s, %u badges so far)", K.mark_text,
                 (unsigned)wl_gx_frame_index(), wl_xb_shotkey_route_name(K.mark_route), (unsigned)K.marks);
    }
    if (now - K.mark_from >= WL_XB_SHOTKEY_MARK_US) {
        K.mark_due = false;
        return;
    }
    wl_overlay_begin();
    (void)wl_overlay_badge((int)width - 40, 32, 2, wl_xb_shotkey_mark_rgba(K.mark_route), 0xFFFFFFFFu, K.mark_text);
    wl_overlay_end();
}

// a press's badge owed: shown from the first frame no picture is asked for, for WL_XB_SHOTKEY_MARK_US
static void mark_owe(uint32_t num, WlXbPressRoute route) {
    if (K.router.old) {
        return;
    }
    if (!K.mark_due || K.mark_shown) {
        K.mark_first = num; // (a badge not yet shown names every press it owes)
    }
    if (K.mark_first == num) {
        snprintf(K.mark_text, sizeof K.mark_text, "P%02u", (unsigned)(num % 100u));
    } else {
        snprintf(K.mark_text, sizeof K.mark_text, "P%02u-%02u", (unsigned)(K.mark_first % 100u), (unsigned)(num % 100u));
    }
    K.mark_route = route;
    K.mark_shown = false;
    K.mark_due = true;
    if (!K.mark_hooked) {
        K.mark_hooked = true;
        wl_gx_set_overlay(mark_draw, NULL);
    }
}

// (the harness's frame) the frame's hook let go once the badge has shown: nothing drawn or called meanwhile
static void mark_frame(void) {
    if (K.mark_hooked && !K.mark_due) {
        K.mark_hooked = false;
        wl_gx_set_overlay(NULL, NULL);
    }
}

// ---- every press counts: the presses routed, a press's set without a capture carried on

// a press's flight record alone (shotkey.h): dumped now, or once the recorder has written the last (8 wait at most)
static bool flight_busy(void) {
#if defined(WL_XBRT_HAVE_NV2A)
    return wl_nv2a_flight_on && wl_nv2a_flight_busy();
#else
    return false;
#endif
}

static void flight_press(uint32_t num) {
    char name[SET_NAME_MAX];

    wl_xb_shotkey_set_name(name, sizeof name, "press", num);
    if (flight_busy() || K.flight_waits != 0u) {
        if (K.flight_waits < sizeof K.flight_wait / sizeof K.flight_wait[0]) {
            K.flight_wait[K.flight_waits++] = num;
            WL_LOG_I(TAG, "button: press %02u's flight record waits for the recorder (%u waiting)", (unsigned)num,
                     (unsigned)K.flight_waits);
            return;
        }
        WL_LOG_I(TAG, "button: press %02u: %u flight records wait already", (unsigned)num, (unsigned)K.flight_waits);
    }
    (void)wl_xb_play_flight_only(name, NULL);
}

// (each frame) the oldest flight record waiting dumped once the recorder is free
static void flight_frame(void) {
    char name[SET_NAME_MAX];

    if (K.flight_waits == 0u || flight_busy()) {
        return;
    }
    wl_xb_shotkey_set_name(name, sizeof name, "press", K.flight_wait[0]);
    K.flight_waits--;
    memmove(K.flight_wait, K.flight_wait + 1, K.flight_waits * sizeof K.flight_wait[0]);
    (void)wl_xb_play_flight_only(name, NULL);
}

static void press_where(void) {
    WlResult r = wl_xb_play_do("where", "");
    if (r != WL_OK) {
        WL_LOG_I(TAG, "button: no `where` (%s)", wl_result_name(r));
    }
}

// why a press has no capture: the set being written, the whole set waiting, or the last whole one too near
static const char *lite_why(char *out, size_t cap) {
    if (K.taking) {
        snprintf(out, cap, "%s's set is being written", K.taking_name);
    } else if (K.whole_due || K.waiting) {
        snprintf(out, cap, "a set waits to begin");
    } else {
        snprintf(out, cap, "within %.0f s of the last whole set", (double)WL_XB_SHOTKEY_GAP_US / 1e6);
    }
    return out;
}

static void lite_begun(uint32_t num, const char *name) {
    K.lite = true;
    K.lite_num = num;
    WL_TEX_TRACE(wl_tex_trace_request(name)); // (whole, at the end of the frame after the next: the picture's)
}

// the press's set without a capture under way carried on; the press waiting begun once the pictures can be
static void lite_frame(uint64_t now) {
    char name[SET_NAME_MAX];

    if (K.lite) {
        K.lite = wl_xb_play_lite_poll();
        if (!K.lite) {
            WL_LOG_I(TAG, "button: press %02u written (no capture)", (unsigned)K.lite_num);
        }
    }
    if (!K.queued || K.lite) {
        return;
    }
    wl_xb_shotkey_set_name(name, sizeof name, "press", K.queued_num);
    if (wl_xb_play_lite_begin(name)) {
        K.queued = false;
        wl_xb_shotkey_route_begun(&K.router);
        WL_LOG_I(TAG, "button: press %02u's pictures begun, %.1f s after the press", (unsigned)K.queued_num,
                 (double)(now - K.queued_us) / 1e6);
        lite_begun(K.queued_num, name);
    } else if (now - K.queued_us >= WL_XB_SHOTKEY_QUEUE_US || !wl_xb_play_active()) {
        K.queued = false;
        wl_xb_shotkey_route_begun(&K.router);
        WL_LOG_I(TAG, "button: press %02u's pictures not had in %.0f s: the flight record alone", (unsigned)K.queued_num,
                 (double)WL_XB_SHOTKEY_QUEUE_US / 1e6);
        flight_press(K.queued_num);
    }
}

// the taps noted since the last frame, each routed (shotkey.h); a whole set's begun below
static void route_presses(uint64_t now) {
    char name[SET_NAME_MAX], why[SET_NAME_MAX + 32];

    while (K.pressed != 0u) {
        bool busy = K.taking || K.waiting || K.whole_due;
        bool pictures = !K.lite && !K.queued && !K.whole_due && wl_xb_play_lite_ready(); // (a whole set's first)
        WlXbPressRoute route = wl_xb_shotkey_route(&K.router, now, busy, pictures);
        K.pressed--;
        K.routed[route]++;
        if (route == WL_XB_PRESS_REFUSED) {
            WL_LOG_I(TAG, "button: a press at %.1f s since boot not taken (%s)", since_boot(now),
                     busy ? "a set is being written" : "2 s since the last");
            continue;
        }
        uint32_t num = ++K.presses;
        mark_owe(num, route);
        {
            // (every press's: the frames before it whole, <set>_fv: flightvideo.h)
            char fv[SET_NAME_MAX + 8];
            wl_xb_shotkey_set_name(name, sizeof name, "press", num);
            snprintf(fv, sizeof fv, "%s_fv", name);
            (void)wl_xb_flightvideo_trigger(fv, "the button", false);
        }
        if (route == WL_XB_PRESS_WHOLE) {
            K.whole_due = true;
            K.whole_num = num;
            continue;
        }
        wl_xb_shotkey_set_name(name, sizeof name, "press", num);
        (void)lite_why(why, sizeof why);
        if (route == WL_XB_PRESS_PICTURES && wl_xb_play_lite_begin(name)) {
            WL_LOG_I(TAG, "button: press %02u at %.1f s since boot, frame %u, flip %u: its pictures and flight record, "
                     "no capture (%s)", (unsigned)num, since_boot(now), (unsigned)wl_xb_play_frames(),
                     (unsigned)wl_xb_gpu_flips(), why);
            lite_begun(num, name);
        } else if (route == WL_XB_PRESS_FLIGHT) {
            WL_LOG_I(TAG, "button: press %02u at %.1f s since boot, frame %u, flip %u: the flight record alone (press "
                     "%02u waits for the pictures; %s)", (unsigned)num, since_boot(now), (unsigned)wl_xb_play_frames(),
                     (unsigned)wl_xb_gpu_flips(), (unsigned)K.queued_num, why);
            flight_press(num);
        } else {
            // QUEUED (or the pictures refused after all): it waits for them
            if (route == WL_XB_PRESS_PICTURES) {
                K.router.queued = true;
            }
            K.queued = true;
            K.queued_num = num;
            K.queued_us = now;
            WL_LOG_I(TAG, "button: press %02u at %.1f s since boot, frame %u, flip %u: waits for the pictures' reserve "
                     "(no capture: %s)", (unsigned)num, since_boot(now), (unsigned)wl_xb_play_frames(),
                     (unsigned)wl_xb_gpu_flips(), why);
        }
        press_where(); // (the player's place at the press)
    }
}

void wl_xb_shotkey_frame(void) {
    if (!K.booted) {
        (void)since_boot(wl_xb_time_us());
    }
    if (K.host < 0) {
#if defined(__wii__)
        K.host = 0;
#else
        const char *env = getenv("WL_XB_SHOTKEY");
        K.host = env != NULL && env[0] != '\0' && strcmp(env, "0") != 0;
#endif
    }
    if (K.leave && !K.taking && !K.lite) {
        leave();
    }
    if (K.autoset && !K.taking) {
        auto_poll(wl_xb_time_us());
    }
    wl_xb_flightvideo_frame(); // (the last frames whole: a check's or a press's, flightvideo.h)
    if (K.mark_hooked) {
        mark_frame();
    }
    if (K.pressed == 0u && !K.whole_due && !K.auto_due && !K.taking && !K.lite && !K.queued && K.flight_waits == 0u &&
        K.host == 0) {
        return;
    }
    uint64_t now = wl_xb_time_us();
    if (K.host > 0) {
        host_timer(now);
    }
    if (K.taking) {
        K.taking = wl_xb_play_set_poll();
        if (!K.taking && K.burst_hold_us != 0u) {
            // (the host's burst: the set held as being written, as a card's 30 s write would; WL_XB_SHOTKEY_BURST)
            if (K.hold_until == 0u) {
                K.hold_until = now + K.burst_hold_us;
                WL_LOG_I(TAG, "button: the host's burst holds %s as being written %.1f s more (a card's write)",
                         K.taking_name, (double)K.burst_hold_us / 1e6);
            }
            K.taking = now < K.hold_until;
            if (!K.taking) {
                K.hold_until = 0;
                K.burst_hold_us = 0;
            }
        }
        if (!K.taking) {
            if (K.waiting_auto) {
                WL_LOG_I(TAG, "auto: set %s written", K.taking_name);
            } else {
                WL_LOG_I(TAG, "button: press %02u written", (unsigned)K.taking_num);
            }
        }
    }
    lite_frame(now);
    flight_frame();
    if (K.pressed != 0u && K.waiting && K.waiting_auto) {
        K.waiting = K.auto_due = false; // (a press first: the automatic set waiting let go)
        K.autos_refused++;
    }
    route_presses(now);
    if (!K.whole_due && !K.auto_due) {
        return;
    }
    bool autos = !K.whole_due;
    if (K.taking) {
        return; // (after the set being written)
    }
    if (!K.waiting) {
        K.waiting = true;
        K.waiting_auto = autos;
        K.pressed_us = now;
    }
    char name[SET_NAME_MAX], stream[32];
    uint32_t num = autos ? K.autos + 1u : K.whole_num;
    wl_xb_shotkey_set_name(name, sizeof name, autos ? "auto" : "press", num);
    // an automatic set while a stream runs: its flight record alone, no capture (the stream has its frames, and a
    // capture's two frames held the game on the SD card's writer: one run's a10_a stood 4.4 s at auto_01 and 7.5 s at
    // auto_02, frames 1.3 to 5.1 s apart). "streamsetold": the whole set, as before
    bool alone = autos && !K.stream_capture && wl_xb_play_stream_live(stream, sizeof stream);
    if (alone ? flight_busy() : !wl_xb_play_set_begin(name)) {
        // the script's own picture or capture first (or the harness not running)
        if (now - K.pressed_us >= WAIT_US || !wl_xb_play_active()) {
            WL_LOG_I(TAG, "%s at %.1f s since boot not taken (%s)%s", autos ? "auto: a set" : "button: a press",
                     since_boot(K.pressed_us),
                     alone ? "the flight recorder still dumping" : "the harness's own picture did not end",
                     autos || K.router.old ? "" : ": the flight record alone");
            if (!autos && K.router.old) {
                K.presses--; // (no other press was numbered meanwhile: refused while this one waited)
            } else if (!autos) {
                flight_press(K.whole_num); // (every press counts: its number kept)
            }
            K.whole_due = K.auto_due = K.waiting = false;
        }
        return;
    }
    K.waiting = false;
    if (alone) {
        K.auto_due = false;
        K.autos++;
        K.autos_alone++;
#if defined(WL_XBRT_HAVE_NV2A)
        WL_LOG_I(TAG,
                 "auto: set %s at %.1f s since boot, frame %u, flip %u, for a %s fault: %s (kind %u) at draw %u, GX "
                 "frame %u (%u of it since the last look); %u faults took no set so far; the flight record alone (the "
                 "stream %s has the frames)%s",
                 name, since_boot(now), (unsigned)wl_xb_play_frames(), (unsigned)wl_xb_gpu_flips(),
                 wl_fault_source_name(K.auto_fault.source), K.auto_fault.what, K.auto_fault.kind,
                 (unsigned)K.auto_fault.draw, (unsigned)K.auto_fault.frame, (unsigned)K.auto_fault.count,
                 (unsigned)K.autos_refused, stream, K.autos >= WL_XB_AUTOSET_MAX ? " (the run's last automatic set)" : "");
#endif
        (void)wl_xb_play_flight_only(name, "a stream runs: its frames are the pictures, and a capture would hold the game");
        WL_TEX_TRACE(wl_tex_trace_request(name));
        press_where();
        return;
    }
    K.taking = true;
    K.taking_num = num;
    snprintf(K.taking_name, sizeof K.taking_name, "%s", name);
    if (autos) {
        K.auto_due = false;
        K.autos++;
#if defined(WL_XBRT_HAVE_NV2A)
        WL_LOG_I(TAG,
                 "auto: set %s at %.1f s since boot, frame %u, flip %u, for a %s fault: %s (kind %u) at draw %u, GX "
                 "frame %u (%u of it since the last look); %u faults took no set so far%s",
                 name, since_boot(now), (unsigned)wl_xb_play_frames(), (unsigned)wl_xb_gpu_flips(),
                 wl_fault_source_name(K.auto_fault.source), K.auto_fault.what, K.auto_fault.kind,
                 (unsigned)K.auto_fault.draw, (unsigned)K.auto_fault.frame, (unsigned)K.auto_fault.count,
                 (unsigned)K.autos_refused, K.autos >= WL_XB_AUTOSET_MAX ? " (the run's last automatic set)" : "");
#endif
    } else {
        K.whole_due = false;
        WL_LOG_I(TAG, "button: press %02u at %.1f s since boot, frame %u, flip %u", (unsigned)K.whole_num,
                 since_boot(now), (unsigned)wl_xb_play_frames(), (unsigned)wl_xb_gpu_flips());
    }
    WL_TEX_TRACE(wl_tex_trace_request(name)); // whole, at the end of the frame after the next (the picture's)
    press_where();
}
