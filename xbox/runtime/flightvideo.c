// SPDX-License-Identifier: MIT
// The flight video (flightvideo.h): the video's ring held after a trigger, written by the log's writer, let go.
#include "xbox/runtime/flightvideo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/fault_note.h"
#include "wl/platform/fpcatch.h"
#include "wl/platform/fs.h"
#include "wl/platform/log_writer.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/play.h"
#include "xbox/runtime/shotkey.h"
#include "xbox/runtime/shotstream.h"
#include "xbox/runtime/thread.h"
#if defined(WL_XBRT_HAVE_NV2A)
#include "xbox/gpu/nv2a_flight.h"
#endif

#define TAG "play"
#define NAME_MAX_ (WL_XB_SHOTKEY_PREFIX_MAX + 24)

enum { FV_IDLE, FV_ARMED, FV_HELD, FV_WRITING, FV_WRITTEN };

static struct {
    uint32_t ring;     // the frames asked of the video
    char dir[WL_FS_PATH_MAX];
    uint32_t state;    // FV_* (atomic: the writer sets FV_WRITTEN)
    uint32_t due;      // the frames presented at which the ring is held
    uint32_t asked_gx; // the GX frame at the trigger
    char name[NAME_MAX_];
    char why[96];
    char path[WL_FS_PATH_MAX];
    WlVideoRingFrame held[WL_VIDEO_RING_MAX];
    uint32_t held_n;
    // the writer's: written, its time, failed
    uint32_t written, write_ms;
    bool failed;
    // the faults' dumps: taken, the last's time; the totals last seen
    uint32_t fault_dumps, fault_num;
    uint64_t fault_last_us;
    bool fault_any, totals_known;
    uint32_t totals[WL_FAULT_SOURCES];
    uint32_t fp_events;
    WlXbFlightVideoStats st;
} V;

uint32_t wl_xb_flightvideo_config(const char *title_dir, bool off, uint32_t frames) {
    uint32_t n = off ? 0u : frames != 0u ? frames : WL_XB_FLIGHTVIDEO_FRAMES;
#if !defined(__wii__)
    // (the host: off unless asked for, WL_XB_FLIGHTVIDEO=N)
    const char *env = getenv("WL_XB_FLIGHTVIDEO");
    n = off || env == NULL || env[0] == '\0' ? 0u : (uint32_t)strtoul(env, NULL, 10);
#endif
    n = n > WL_VIDEO_RING_MAX ? WL_VIDEO_RING_MAX : n;
    if (wl_platform_video_set_ring(n) != WL_OK) {
        n = wl_platform_video_ring_count(); // (the video began already: its ring as it is)
    }
    V.ring = n;
#if defined(__wii__)
    snprintf(V.dir, sizeof V.dir, "%s/shots", title_dir != NULL ? title_dir : ".");
#else
    snprintf(V.dir, sizeof V.dir, "%s", title_dir != NULL ? title_dir : ".");
#endif
    return n;
}

void wl_xb_flightvideo_dir(const char *dir) {
    if (dir != NULL && dir[0] != '\0') {
        snprintf(V.dir, sizeof V.dir, "%s", dir);
    }
}

void wl_xb_flightvideo_reset(void) {
    uint32_t ring = V.ring;
    char dir[WL_FS_PATH_MAX];
    memcpy(dir, V.dir, sizeof dir);
    if (__atomic_load_n(&V.state, __ATOMIC_ACQUIRE) != FV_IDLE) {
        (void)wl_platform_video_ring_hold(false, NULL, 0);
    }
    memset(&V, 0, sizeof V);
    V.ring = ring;
    memcpy(V.dir, dir, sizeof dir);
}

bool wl_xb_flightvideo_busy(void) {
    return __atomic_load_n(&V.state, __ATOMIC_ACQUIRE) != FV_IDLE;
}

void wl_xb_flightvideo_stats(WlXbFlightVideoStats *out) {
    *out = V.st;
    out->ring = wl_platform_video_ring_count();
}

bool wl_xb_flightvideo_trigger(const char *name, const char *why, bool fault) {
    uint64_t now = wl_xb_time_us();
    char own[NAME_MAX_];

    if (wl_platform_video_ring_count() == 0u) {
        return false;
    }
    if (fault && (V.fault_dumps >= WL_XB_FLIGHTVIDEO_FAULTS ||
                  (V.fault_any && now - V.fault_last_us < WL_XB_FLIGHTVIDEO_GAP_US))) {
        V.st.refused++;
        return false;
    }
    if (__atomic_load_n(&V.state, __ATOMIC_ACQUIRE) != FV_IDLE) {
        V.st.refused++;
        if (!fault) {
            WL_LOG_I(TAG, "flightvideo: %s (%s) not taken: %s's dump under way (%u refused so far)",
                     name != NULL ? name : "?", why != NULL ? why : "", V.name, (unsigned)V.st.refused);
        }
        return false;
    }
    if (name == NULL) {
        wl_xb_shotkey_set_name(own, sizeof own, "fv", ++V.fault_num);
        name = own;
    }
    if (fault) {
        V.fault_dumps++;
        V.fault_any = true;
        V.fault_last_us = now;
    }
    snprintf(V.name, sizeof V.name, "%s", name);
    snprintf(V.why, sizeof V.why, "%s", why != NULL ? why : "asked");
    V.due = wl_platform_video_frame_count() + WL_XB_FLIGHTVIDEO_AFTER;
    V.asked_gx = wl_gx_frame_index();
    V.st.asked++;
    __atomic_store_n(&V.state, FV_ARMED, __ATOMIC_RELEASE);
    WL_LOG_I(TAG, "flightvideo %s: asked (%s) at GX frame %u, presented %u: the ring held %u frames presented later",
             V.name, V.why, (unsigned)V.asked_gx, (unsigned)wl_platform_video_frame_count(),
             (unsigned)WL_XB_FLIGHTVIDEO_AFTER);
    return true;
}

// (the log's writer) the held frames into one file, the stream's format
static void write_job(void *user) {
    (void)user;
    WlPlatformFile *f = NULL;
    uint8_t head[WL_SS_FILE_HEAD];
    uint64_t t0 = wl_platform_time_us();
    char dir[WL_FS_PATH_MAX];

    V.written = 0;
    V.failed = false;
    memcpy(dir, V.path, sizeof dir);
    char *slash = strrchr(dir, '/');
    if (slash != NULL) {
        *slash = '\0';
        (void)wl_platform_fs_mkdir(dir);
    }
    if (wl_platform_fs_open(V.path, WL_FILE_WRITE_NEW, &f) != WL_OK) {
        V.failed = true;
    } else {
        uint64_t bytes = WL_SS_FILE_HEAD + 2u * (uint64_t)WL_SS_FRAME_HEAD;
        for (uint32_t i = 0; i < V.held_n; i++) {
            bytes += WL_SS_FRAME_HEAD + V.held[i].bytes;
        }
        (void)wl_platform_fs_expect(f, bytes);
        wl_shot_stream_file_head(head, WL_SS_FORMAT_YUYV, V.held_n, 0, V.name);
        V.failed = wl_platform_fs_write(f, head, sizeof head) != WL_OK;
        for (uint32_t i = 0; !V.failed && i < V.held_n; i++) {
            const WlVideoRingFrame *r = &V.held[i];
            uint8_t fh[WL_SS_FRAME_HEAD];
            WlShotStreamFrameHead h = {r->width, r->lines, r->bytes, i, r->present, r->gx_frame, 0, 0, 0,
                                       WL_SS_FORMAT_YUYV, r->queued, r->shown, r->retraces, r->present};
            wl_shot_stream_frame_head(fh, &h);
            // (what the GPU wrote: its lines dropped before the read, and after, none left in the cache)
            wl_gpu_buffer_invalidate((void *)(uintptr_t)r->pixels, (r->bytes + 31u) & ~31u);
            V.failed = wl_platform_fs_write(f, fh, sizeof fh) != WL_OK ||
                       wl_platform_fs_write(f, r->pixels, r->bytes) != WL_OK;
            wl_gpu_buffer_invalidate((void *)(uintptr_t)r->pixels, (r->bytes + 31u) & ~31u);
            V.written += V.failed ? 0u : 1u;
        }
        if (!V.failed) {
            uint8_t end[WL_SS_FRAME_HEAD];
            wl_shot_stream_end_head(end, V.held_n, V.held_n, 0, V.written, 0);
            V.failed = wl_platform_fs_write(f, end, sizeof end) != WL_OK;
        }
        wl_platform_fs_close(f);
    }
    V.write_ms = (uint32_t)((wl_platform_time_us() - t0) / 1000u);
    __atomic_store_n(&V.state, FV_WRITTEN, __ATOMIC_RELEASE);
}

// the checkers' totals and the floating-point catcher's events: grown since the last frame
static const char *faults_grown(char *out, size_t cap) {
    uint32_t t[WL_FAULT_SOURCES];
    WlFpcatchStats fp;
    const char *grown = NULL;

    memset(t, 0, sizeof t);
#if defined(WL_XBRT_HAVE_NV2A)
    wl_nv2a_flight_fault_totals(t);
#endif
    wl_fpcatch_stats(&fp);
    if (!V.totals_known) {
        V.totals_known = true;
        memcpy(V.totals, t, sizeof t);
        V.fp_events = fp.events;
        return NULL;
    }
    for (unsigned s = 0; s < WL_FAULT_SOURCES; s++) {
        if (t[s] != V.totals[s] && grown == NULL) {
            snprintf(out, cap, "a %s fault (%u more)", wl_fault_source_name((WlFaultSource)s), (unsigned)(t[s] - V.totals[s]));
            grown = out;
        }
        V.totals[s] = t[s];
    }
    if (fp.events != V.fp_events && grown == NULL) {
        snprintf(out, cap, "an invalid floating-point operation (%u more caught)", (unsigned)(fp.events - V.fp_events));
        grown = out;
    }
    V.fp_events = fp.events;
    return grown;
}

void wl_xb_flightvideo_frame(void) {
    char why[96];

    if (V.ring == 0u && wl_platform_video_ring_count() == 0u) {
        return;
    }
    const char *grown = faults_grown(why, sizeof why);
    if (grown != NULL) {
        (void)wl_xb_flightvideo_trigger(NULL, grown, true);
    }
    uint32_t state = __atomic_load_n(&V.state, __ATOMIC_ACQUIRE);
    if (state == FV_ARMED && (int32_t)(wl_platform_video_frame_count() - V.due) >= 0) {
        V.held_n = wl_platform_video_ring_hold(true, V.held, WL_VIDEO_RING_MAX);
        V.held_n = V.held_n < WL_VIDEO_RING_MAX ? V.held_n : WL_VIDEO_RING_MAX;
        if (V.held_n == 0u) {
            (void)wl_platform_video_ring_hold(false, NULL, 0);
            WL_LOG_I(TAG, "flightvideo %s: no frame in the ring yet%s", V.name,
#if defined(__wii__)
                     ""
#else
                     " (the host's frames are the software GX's, only while it draws)"
#endif
            );
            __atomic_store_n(&V.state, FV_IDLE, __ATOMIC_RELEASE);
            return;
        }
        uint32_t shown = 0, never = 0;
        for (uint32_t i = 0; i < V.held_n; i++) {
            shown += V.held[i].shown != 0u ? 1u : 0u;
            never += V.held[i].shown == 0u ? 1u : 0u;
        }
        int n = snprintf(V.path, sizeof V.path, "%s/%s.wlss", V.dir, V.name);
        if (n <= 0 || (size_t)n >= sizeof V.path) {
            snprintf(V.path, sizeof V.path, "%s.wlss", V.name);
        }
        WL_LOG_I(TAG, "flightvideo %s: held %u frames of %ux%u, GX frames %u..%u (presented %u..%u; %u shown, %u never "
                 "shown), the trigger's GX frame %u",
                 V.name, (unsigned)V.held_n, (unsigned)V.held[0].width, (unsigned)V.held[0].lines,
                 (unsigned)V.held[0].gx_frame, (unsigned)V.held[V.held_n - 1u].gx_frame, (unsigned)V.held[0].present,
                 (unsigned)V.held[V.held_n - 1u].present, (unsigned)shown, (unsigned)never, (unsigned)V.asked_gx);
        state = FV_HELD;
        __atomic_store_n(&V.state, FV_HELD, __ATOMIC_RELEASE);
    }
    if (state == FV_HELD) {
        __atomic_store_n(&V.state, FV_WRITING, __ATOMIC_RELEASE); // (before the hand-off: a job run at once ends it)
        if (!wl_platform_log_job_try(write_job, NULL)) {
            __atomic_store_n(&V.state, FV_HELD, __ATOMIC_RELEASE); // (the writer's queue full: the next frame)
        }
        return;
    }
    if (state == FV_WRITTEN) {
        (void)wl_platform_video_ring_hold(false, NULL, 0);
        uint64_t kb = 0;
        for (uint32_t i = 0; i < V.held_n; i++) {
            kb += V.held[i].bytes;
        }
        kb = (kb + V.held_n * WL_SS_FRAME_HEAD + WL_SS_FILE_HEAD) >> 10;
        if (V.failed) {
            V.st.failed++;
            WL_LOG_W(TAG, "flightvideo %s: %s not written whole (%u of %u frames)", V.name, V.path,
                     (unsigned)V.written, (unsigned)V.held_n);
        } else {
            V.st.dumps++;
            WL_LOG_I(TAG, "flightvideo %s: %u frames written to %s (%u KB in %u ms of the writer's)", V.name,
                     (unsigned)V.written, V.path, (unsigned)kb, (unsigned)V.write_ms);
        }
        V.st.frames += V.written;
        V.st.write_ms += V.write_ms;
        V.st.write_ms_max = V.write_ms > V.st.write_ms_max ? V.write_ms : V.st.write_ms_max;
        __atomic_store_n(&V.state, FV_IDLE, __ATOMIC_RELEASE);
    }
}
