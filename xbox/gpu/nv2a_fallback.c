// SPDX-License-Identifier: MIT
// The fallbacks' counters and the draws by kind (nv2a_fallback.h).
#include "xbox/gpu/nv2a_fallback.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/gx_fallback.h"
#include "wl/platform/gx_target.h"
#include "wl/platform/platform.h"
#include "xbox/gpu/nv2a_gx.h"

#define TAG "xbgpu"

uint32_t wl_nv2a_fb_counts[WL_NV2A_FB_COUNT];
uint32_t wl_nv2a_fb_skip_taken, wl_nv2a_fb_touched;
uint32_t wl_nv2a_fixes_off;
bool wl_nv2a_kinds_on;

static const char *const k_fb_names[WL_NV2A_FB_COUNT + 1] = {
#define WL_NV2A_FB_NAME(id, name, kind) name,
    WL_NV2A_FB_LIST(WL_NV2A_FB_NAME)
#undef WL_NV2A_FB_NAME
    NULL};
static const char k_fb_kinds[WL_NV2A_FB_COUNT + 1] = {
#define WL_NV2A_FB_KIND(id, name, kind) #kind[0],
    WL_NV2A_FB_LIST(WL_NV2A_FB_KIND)
#undef WL_NV2A_FB_KIND
    0};
static const struct {
    const char *file, *env;
    WlNv2aFix fix;
} k_fixes[WL_NV2A_FIXES] = {
    {"unbiassumold", "WL_XB_UNBIASSUMOLD", WL_NV2A_FIX_UNBIAS_SUM},
    {"queryedgeold", "WL_XB_QUERYEDGEOLD", WL_NV2A_FIX_QUERY_EDGE},
    {"texcoord3old", "WL_XB_TEXCOORD3OLD", WL_NV2A_FIX_TEXCOORD3},
    {"querysureold", "WL_XB_QUERYSUREOLD", WL_NV2A_FIX_QUERY_SURE},
};
static const char *const k_kind_names[WL_NV2A_KINDS] = {
    "asked", "drawn", "exact", "approx", "standin", "hidden", "counted", "skipped", "lost",
    "stencil-only", "stencil-never", "unwritten", "no-target"};

const char *wl_nv2a_fb_name(unsigned id) {
    return id < WL_NV2A_FB_COUNT ? k_fb_names[id] : "?";
}

char wl_nv2a_fb_kind(unsigned id) {
    return id < WL_NV2A_FB_COUNT ? k_fb_kinds[id] : '?';
}

const char *wl_nv2a_kind_name(unsigned kind) {
    return kind < WL_NV2A_KINDS ? k_kind_names[kind] : "?";
}

// ---- every counter: the GPU path's, then wl/platform's GX layer's (gx_fallback.h) ----
enum { ALL = WL_NV2A_FB_COUNT + WL_GX_FB_COUNT };

static uint32_t all_count(unsigned i) {
    return i < WL_NV2A_FB_COUNT ? wl_nv2a_fb_counts[i] : wl_gx_fb_counts[i - WL_NV2A_FB_COUNT];
}

static const char *all_name(unsigned i) {
    return i < WL_NV2A_FB_COUNT ? k_fb_names[i] : wl_gx_fb_name(i - WL_NV2A_FB_COUNT);
}

// The backend's counters a draw's kind is read from: their values at the draw's start
typedef struct {
    uint32_t draws, stencil_skipped, stencil_never, unwritten_skipped, unwritten_counted, hidden, approx, stood_in,
        target_skipped;
} Marks;

static struct {
    const struct WlNv2a *dev;
    const WlNv2aGxStats *live;
    bool every, off, env_read;
    Marks at; // the draw's start
    uint32_t total[WL_NV2A_KINDS], frame[WL_NV2A_KINDS], last[WL_NV2A_KINDS];
    uint32_t frame_start[ALL];        // the counters at the frame's start (the why line's moves)
    uint32_t moved[ALL];              // ...their moves in the last frame ended
    uint32_t seen[(ALL + 31) / 32];   // the fallbacks named once ("first taken")
    uint32_t lost_named;              // lost draws named
    uint32_t last_frame, last_gx;
    uint32_t log_tail; // frames still logged after a capture ended
    bool frames_seen;
} K;

static void marks_take(Marks *m, const WlNv2aGxStats *s) {
    m->draws = s->draws;
    m->stencil_skipped = s->stencil_skipped;
    m->stencil_never = s->stencil_never;
    m->unwritten_skipped = s->unwritten_skipped;
    m->unwritten_counted = s->unwritten_counted;
    m->hidden = s->standin_hidden;
    m->approx = s->approximations;
    m->stood_in = s->seen[WL_NV2A_GX_SEEN_STOOD_IN];
    m->target_skipped = s->target_skipped;
}

void wl_nv2a_fb_reset(void) {
    memset(wl_nv2a_fb_counts, 0, sizeof wl_nv2a_fb_counts);
    memset(wl_gx_fb_counts, 0, sizeof wl_gx_fb_counts);
    wl_nv2a_fb_skip_taken = wl_nv2a_fb_touched = 0;
    memset(K.total, 0, sizeof K.total);
    memset(K.frame, 0, sizeof K.frame);
    memset(K.last, 0, sizeof K.last);
    memset(K.frame_start, 0, sizeof K.frame_start);
    memset(K.moved, 0, sizeof K.moved);
    memset(K.seen, 0, sizeof K.seen);
    K.lost_named = 0;
    K.log_tail = 0;
    K.frames_seen = false;
}

// a switch: the file `name` in title_dir, or on the host the variable `env`
static bool switch_on(const char *title_dir, const char *name, const char *env) {
    char path[WL_FS_PATH_MAX];
    bool on = false;

    if (title_dir != NULL) {
        snprintf(path, sizeof path, "%s/%s", title_dir, name);
        on = wl_platform_fs_exists(path);
    }
#if !defined(__wii__)
    on = on || (getenv(env) != NULL && getenv(env)[0] != '\0' && getenv(env)[0] != '0');
#else
    (void)env;
#endif
    return on;
}

static void fixes_read(const char *title_dir) {
    unsigned i;

    wl_nv2a_fixes_off = 0;
    for (i = 0; i < WL_NV2A_FIXES; i++) {
        if (switch_on(title_dir, k_fixes[i].file, k_fixes[i].env)) {
            wl_nv2a_fixes_off |= 1u << k_fixes[i].fix;
            WL_LOG_I(TAG, "draw path: %s (a fix off)", k_fixes[i].file);
        }
    }
    K.env_read = true;
}

void wl_nv2a_fb_set_switches(const char *title_dir) {
    fixes_read(title_dir);
    wl_nv2a_kinds_setup(switch_on(title_dir, "drawkinds", "WL_XB_DRAWKINDS"),
                        switch_on(title_dir, "nokinds", "WL_XB_NOKINDS"));
}

void wl_nv2a_kinds_attach(const struct WlNv2a *dev, const struct WlNv2aGxStats *live) {
    K.dev = live != NULL ? dev : NULL;
    K.live = K.dev != NULL ? live : NULL;
    wl_nv2a_kinds_on = K.live != NULL && !K.off;
    if (!K.env_read && K.live != NULL) {
        fixes_read(NULL); // (a tool's, the replay's: its environment alone)
    }
}

void wl_nv2a_kinds_detach(const struct WlNv2aGxStats *live) {
    if (live != NULL && live == K.live) {
        wl_nv2a_kinds_attach(NULL, NULL);
    }
}

void wl_nv2a_kinds_setup(bool every_frame, bool off) {
    K.every = every_frame;
    K.off = off;
    wl_nv2a_kinds_on = K.live != NULL && !off;
    if (off) {
        WL_LOG_I(TAG, "kinds: the draws' kinds off (nokinds); the fallbacks' counters stay");
    } else if (every_frame) {
        WL_LOG_I(TAG, "kinds: a line for every frame (drawkinds)");
    }
}

// the fallback `i`'s first time named (the frame it is in, and the draw: 0 when found at the frame's end)
static void first_taken(unsigned i, uint32_t frame, uint32_t serial) {
    if (K.seen[i / 32] & (1u << (i % 32))) {
        return;
    }
    K.seen[i / 32] |= 1u << (i % 32);
    if (serial != 0) {
        WL_LOG_I(TAG, "kinds: fallback %s first taken in frame %u, draw %u", all_name(i), (unsigned)frame,
                 (unsigned)serial);
    } else {
        WL_LOG_I(TAG, "kinds: fallback %s first taken in frame %u", all_name(i), (unsigned)frame);
    }
}

void wl_nv2a_kinds_draw_begin(const struct WlNv2a *dev) {
    if (!wl_nv2a_kinds_on || dev != K.dev) {
        return;
    }
    wl_nv2a_fb_skip_taken = 0;
    wl_nv2a_fb_touched = 0;
    marks_take(&K.at, K.live);
}

void wl_nv2a_kinds_draw_end(const struct WlNv2a *dev, uint32_t serial) {
    const WlNv2aGxStats *s = K.live;
    const Marks *m = &K.at;
    unsigned kind;

    if (!wl_nv2a_kinds_on || dev != K.dev) {
        return;
    }
    K.frame[WL_NV2A_KIND_ASKED]++;
    // (the first counter that moved names the draw's end, in the order the draw path takes them: a draw blended by
    // MAX in passes, blend_max_draw, moves some of them once a pass, and is one draw here all the same)
    if (s->stencil_skipped != m->stencil_skipped) {
        kind = WL_NV2A_KIND_SKIP_STENCIL_ONLY;
    } else if (s->stencil_never != m->stencil_never) {
        kind = WL_NV2A_KIND_SKIP_STENCIL_NEVER;
    } else if (wl_nv2a_fb_skip_taken != 0) {
        kind = WL_NV2A_KINDS; // (a fallback's skip: by its counter)
    } else if (s->target_skipped != m->target_skipped) {
        kind = WL_NV2A_KIND_SKIP_NO_TARGET;
    } else if (s->draws == m->draws) {
        kind = WL_NV2A_KIND_LOST;
    } else if (s->unwritten_skipped != m->unwritten_skipped) {
        kind = WL_NV2A_KIND_SKIP_UNWRITTEN;
    } else if (s->unwritten_counted != m->unwritten_counted) {
        kind = WL_NV2A_KIND_COUNTED;
    } else if (s->standin_hidden != m->hidden) {
        kind = WL_NV2A_KIND_HIDDEN;
    } else {
        kind = WL_NV2A_KIND_DRAWN;
    }
    switch (kind) {
    case WL_NV2A_KIND_DRAWN:
        K.frame[WL_NV2A_KIND_DRAWN]++;
        K.frame[s->approximations != m->approx ? WL_NV2A_KIND_APPROX : WL_NV2A_KIND_EXACT]++;
        K.frame[WL_NV2A_KIND_STANDIN] += s->seen[WL_NV2A_GX_SEEN_STOOD_IN] != m->stood_in ? 1u : 0u;
        break;
    case WL_NV2A_KIND_HIDDEN:
    case WL_NV2A_KIND_COUNTED:
        K.frame[kind]++;
        break;
    case WL_NV2A_KIND_LOST:
        K.frame[kind]++;
        if (K.lost_named < 4u) {
            K.lost_named++;
            WL_LOG_W(TAG, "kinds: draw %u left out with no counter that says why (lost)", (unsigned)serial);
        }
        break;
    case WL_NV2A_KINDS:
        K.frame[WL_NV2A_KIND_SKIPPED]++;
        break;
    default:
        K.frame[WL_NV2A_KIND_SKIPPED]++;
        K.frame[kind]++;
        break;
    }
    wl_nv2a_fb_skip_taken = 0;
    if (wl_nv2a_fb_touched != 0) {
        // (the draw's last fallback, named with the draw if it is its first time; the rest at the frame's end)
        first_taken(wl_nv2a_fb_touched - 1u, K.frames_seen ? K.last_frame + 1u : 0u, serial);
        wl_nv2a_fb_touched = 0;
    }
}

// "name N" for each of `v` (n of them, named by `name`; the zeros too with `zeros`) after the `used` bytes of out
static size_t pairs(char *out, size_t size, size_t used, const uint32_t *v, unsigned n, const char *(*name)(unsigned),
                    bool zeros) {
    unsigned i;

    for (i = 0; i < n && used < size; i++) {
        int w;

        if (v[i] == 0 && !zeros) {
            continue;
        }
        w = snprintf(out + used, size - used, " %s %u", name(i), (unsigned)v[i]);
        if (w < 0) {
            break;
        }
        used += (size_t)w;
    }
    return used < size ? used : size - 1u;
}

static const char *skip_name(unsigned i) {
    return k_kind_names[WL_NV2A_KIND_SKIP_STENCIL_ONLY + i];
}

size_t wl_nv2a_kinds_line(unsigned what, char *out, size_t size) {
    int w;
    size_t used;

    if (size == 0) {
        return 0;
    }
    w = snprintf(out, size, "kinds %u gx %u%s", (unsigned)K.last_frame, (unsigned)K.last_gx, what == 0 ? ":" : " why:");
    used = w < 0 ? 0 : (size_t)w < size ? (size_t)w : size - 1u;
    if (what == 0) {
        return pairs(out, size, used, K.last, WL_NV2A_KIND_SKIP_STENCIL_ONLY, wl_nv2a_kind_name, true);
    }
    used = pairs(out, size, used, K.last + WL_NV2A_KIND_SKIP_STENCIL_ONLY,
                 WL_NV2A_KINDS - WL_NV2A_KIND_SKIP_STENCIL_ONLY, skip_name, false);
    return pairs(out, size, used, K.moved, ALL, all_name, false);
}

void wl_nv2a_kinds_frame(uint32_t frame, uint32_t gx_frame, bool log) {
    unsigned i;
    bool moved = false;

    if (!wl_nv2a_kinds_on) {
        return;
    }
    for (i = 0; i < ALL; i++) {
        uint32_t now = all_count(i);

        K.moved[i] = now - K.frame_start[i];
        K.frame_start[i] = now;
        if (K.moved[i] != 0) {
            moved = true;
            first_taken(i, frame, 0);
        }
    }
    for (i = 0; i < WL_NV2A_KINDS; i++) {
        K.last[i] = K.frame[i];
        K.total[i] += K.frame[i];
        K.frame[i] = 0;
    }
    K.last_frame = frame;
    K.last_gx = gx_frame;
    K.frames_seen = true;
    if (log) {
        K.log_tail = 3u; // (this frame and the two after: a set's last frame may end after the capture's last flip)
    }
    if (K.every || K.log_tail != 0 || K.last[WL_NV2A_KIND_LOST] != 0) {
        char line[512];

        K.log_tail -= K.log_tail != 0 ? 1u : 0u;
        (void)wl_nv2a_kinds_line(0, line, sizeof line);
        WL_LOG_I(TAG, "%s", line);
        if (moved || K.last[WL_NV2A_KIND_SKIPPED] != 0) {
            (void)wl_nv2a_kinds_line(1, line, sizeof line);
            WL_LOG_I(TAG, "%s", line);
        }
    }
}

void wl_nv2a_kinds_last(uint32_t out[WL_NV2A_KINDS]) {
    memcpy(out, K.last, sizeof K.last);
}

void wl_nv2a_kinds_totals(uint32_t out[WL_NV2A_KINDS]) {
    unsigned i;

    for (i = 0; i < WL_NV2A_KINDS; i++) {
        out[i] = K.total[i] + K.frame[i];
    }
}

void wl_nv2a_fb_status(void) {
    char line[512];
    size_t used = 0;
    unsigned i, taken = 0;
    int w;

    if (wl_nv2a_kinds_on) {
        uint32_t t[WL_NV2A_KINDS];

        wl_nv2a_kinds_totals(t);
        w = snprintf(line, sizeof line, "status: draws by kind:");
        used = pairs(line, sizeof line, (size_t)w, t, WL_NV2A_KINDS, wl_nv2a_kind_name, false);
        WL_LOG_I(TAG, "%s", line);
    }
    // the fallbacks taken, lines of about 300 characters at most
    w = snprintf(line, sizeof line, "status: fallbacks:");
    used = (size_t)w;
    for (i = 0; i < ALL; i++) {
        uint32_t n = all_count(i);

        if (n == 0) {
            continue;
        }
        if (used > 300u) {
            WL_LOG_I(TAG, "%s", line);
            w = snprintf(line, sizeof line, "status: fallbacks (more):");
            used = (size_t)w;
        }
        w = snprintf(line + used, sizeof line - used, " %s %u", all_name(i), (unsigned)n);
        used += w > 0 ? (size_t)w : 0u;
        taken++;
    }
    if (taken != 0) {
        WL_LOG_I(TAG, "%s", line);
    } else {
        WL_LOG_I(TAG, "status: fallbacks: none taken");
    }
    {
        // (wl/platform's own counts of what it left out, which no other line shows)
        WlGxStats xs;
        WlGxTargetStats ts;

        wl_gx_stats(&xs);
        wl_gx_target_stats(&ts, false);
        if (ts.skipped != 0 || xs.validation_errors != 0 || xs.gpu_timeouts != 0) {
            WL_LOG_I(TAG, "status: GX layer: %u targets left without a copy, %u calls refused by its checks, %u GPU "
                          "waits given up", (unsigned)ts.skipped, (unsigned)xs.validation_errors,
                     (unsigned)xs.gpu_timeouts);
        }
    }
}
