// SPDX-License-Identifier: MIT
// The GPU's flight recorder (nv2a_flight.h).
#include "xbox/gpu/nv2a_flight.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/fs.h"
#include "wl/platform/log_writer.h"
#include "wl/platform/mem_census.h"
#include "wl/platform/platform.h"
#include "xbox/gpu/nv2a_geocheck.h"

#define TAG "flight"
#define OUT_BYTES 4096u

bool wl_nv2a_flight_on;

typedef struct {
    void *ring; // the memory, once
    size_t bytes;
    WlNv2aFlightDraw *draws;
    WlNv2aFlightFrame *frames;
    WlNv2aFlightTex *texes;
    unsigned draw_cap;
    uint32_t draw_count, frame_count, tex_count; // written so far (the next's slot: count % cap)
    uint64_t t0, frame_end_us;
    // the frame being drawn: GX's frame, the counts at its beginning, its own
    uint32_t frame;
    WlNv2aFlightFrameIn last;
    uint32_t kept, missed, standin_draws, textures;
    uint32_t frame_faults[WL_FAULT_SOURCES]; // (atomic: any checker's thread)
    uint32_t psh;
    // the draw being drawn and the one last kept: a fault or vertex of its serial goes to it
    struct {
        uint32_t serial;
        uint16_t geo;
        uint8_t textures, boxed;
        int16_t box[4];
    } cur;
    WlNv2aFlightDraw *last_draw;
    // the dump: asked (1), being written (2); its path and label
    uint32_t dump_state;
    char path[WL_FS_PATH_MAX + 32], label[48];
    uint32_t dumps;
    uint32_t dump_frame;
    uint64_t dump_us;
    // the faults
    bool faults;
    uint32_t pending[WL_NV2A_FLIGHT_KEYS / 32];
    struct {
        const char *what;
        uint32_t draw, frame, count;
    } key[WL_NV2A_FLIGHT_KEYS];
    uint32_t totals[WL_FAULT_SOURCES];
    char out[OUT_BYTES];
} Flight;

static Flight F;

static void census(void *user, WlMemCensusReport *out) {
    (void)user;
    out->bytes = F.bytes;
    snprintf(out->note, sizeof out->note, "%u draws, %u frames kept", (unsigned)F.draw_cap,
             (unsigned)WL_NV2A_FLIGHT_FRAMES);
}

void wl_nv2a_flight_stop(void) {
    wl_nv2a_flight_on = false;
    if (wl_fault_note_fn == wl_nv2a_flight_fault) {
        wl_fault_note_set(NULL);
    }
    free(F.ring);
    memset(&F, 0, sizeof F);
}

void wl_nv2a_flight_start(unsigned draws, bool faults) {
    wl_nv2a_flight_stop();
    F.t0 = wl_platform_time_us();
    F.faults = faults;
    if (faults || draws != 0) {
        wl_fault_note_set(wl_nv2a_flight_fault); // (counted with their draws and frames; held for
                                                 // sets with `faults`)
    }
    if (draws != 0) {
        size_t db = (size_t)draws * sizeof(WlNv2aFlightDraw);
        size_t fb = (size_t)WL_NV2A_FLIGHT_FRAMES * sizeof(WlNv2aFlightFrame);
        size_t tb = (size_t)WL_NV2A_FLIGHT_TEXTURES * sizeof(WlNv2aFlightTex);
        uint8_t *m = malloc(db + fb + tb);

        if (m == NULL) {
            WL_LOG_W(TAG, "no memory for the flight recorder's %u KB: off",
                     (unsigned)((db + fb + tb) >> 10));
        } else {
            uintptr_t at = (uintptr_t)m;

            F.ring = m;
            F.bytes = db + fb + tb;
            F.draws = (WlNv2aFlightDraw *)(void *)m;
            F.frames = (WlNv2aFlightFrame *)(void *)(m + db);
            F.texes = (WlNv2aFlightTex *)(void *)(m + db + fb);
            F.draw_cap = draws;
            wl_nv2a_flight_on = true;
            (void)wl_mem_census_add("flight", census, NULL);
            WL_LOG_I(TAG,
                     "on: %u draws (%u bytes each), %u frames, %u texture events kept: %u KB at "
                     "%08x (%s); dumped with "
                     "each set (<set>_flight.txt)%s",
                     draws, (unsigned)sizeof(WlNv2aFlightDraw), (unsigned)WL_NV2A_FLIGHT_FRAMES,
                     (unsigned)WL_NV2A_FLIGHT_TEXTURES, (unsigned)(F.bytes >> 10), (unsigned)at,
#if defined(__wii__)
                     (at >> 28) == 0x8u   ? "MEM1"
                     : (at >> 28) == 0x9u ? "MEM2"
                                          : "?",
#else
                     "the host's",
#endif
                     faults ? "; the checkers' faults held for automatic sets" : "");
        }
    }
}

// ---- the recording
// ------------------------------------------------------------------------------------------

static bool recording(void) {
    if (__atomic_load_n(&F.dump_state, __ATOMIC_ACQUIRE) == 2u) {
        return false; // (the ring being written: frozen)
    }
    return true;
}

void wl_nv2a_flight_program(const uint32_t *words, unsigned count, uint32_t extra) {
    uint32_t h = 2166136261u;
    unsigned i;

    if (!wl_nv2a_flight_on) {
        return;
    }
    for (i = 0; i < count; i++) {
        h = (h ^ words[i]) * 16777619u;
    }
    F.psh = (h ^ extra) * 16777619u;
}

static int16_t clamp16(float v) {
    return v >= 32767.0f    ? (int16_t)32767
           : v <= -32767.0f ? (int16_t)-32767
           : v == v         ? (int16_t)v
                            : (int16_t)0;
}

static void cur_for(uint32_t serial) {
    if (F.cur.serial != serial) {
        memset(&F.cur, 0, sizeof F.cur);
        F.cur.serial = serial;
    }
}

static void box_add(int16_t box[4], uint8_t *boxed, float x, float y) {
    int16_t ix = clamp16(x), iy = clamp16(y);

    if (*boxed == 0) {
        box[0] = box[2] = ix;
        box[1] = box[3] = iy;
    } else {
        box[0] = ix < box[0] ? ix : box[0];
        box[1] = iy < box[1] ? iy : box[1];
        box[2] = ix > box[2] ? ix : box[2];
        box[3] = iy > box[3] ? iy : box[3];
    }
    *boxed = *boxed < 255u ? (uint8_t)(*boxed + 1u) : *boxed;
}

void wl_nv2a_flight_vertex(uint32_t serial, float x, float y) {
    if (!wl_nv2a_flight_on) {
        return;
    }
    if (F.last_draw != NULL && F.last_draw->serial == serial && serial != F.cur.serial) {
        box_add(F.last_draw->box, &F.last_draw->boxed, x, y);
        F.last_draw->flags |= WL_NV2A_FLIGHT_BOX;
        return;
    }
    cur_for(serial);
    box_add(F.cur.box, &F.cur.boxed, x, y);
}

static uint32_t tex_word(uint32_t phys, uint32_t format_word) {
    return (phys & 0x03FFFFFFu) | (((format_word >> 8) & 0x3Fu) << 26);
}

void wl_nv2a_flight_draw(uint32_t serial, uint8_t prim, uint32_t count, uint32_t vsh, uint8_t flags,
                         uint8_t why, const WlNv2aTexEntry *const *entries, uint8_t standins) {
    WlNv2aFlightDraw *d;
    unsigned s;

    if (!wl_nv2a_flight_on) {
        return;
    }
    if (!recording()) {
        F.missed++;
        return;
    }
    d = &F.draws[F.draw_count % F.draw_cap];
    d->serial = serial;
    d->vsh = vsh;
    d->psh = F.psh;
    for (s = 0; s < 4u; s++) {
        const WlNv2aTexEntry *e = entries != NULL ? entries[s] : NULL;

        if (e != NULL) {
            d->tex[s] = tex_word(e->phys, e->format_word);
            d->hash[s] = (uint16_t)(e->hash ^ (e->hash >> 32));
            if (e->width == 0) {
                standins |= (uint8_t)(1u << s); // (a stand-in's entry: nv2a_gx.c's standin_bind
                                                // leaves the size 0)
            } else if ((e->serial & 0x80000000u) != 0) {
                standins |= (uint8_t)(0x10u << s);
            }
        } else {
            d->tex[s] = 0;
            d->hash[s] = 0;
        }
    }
    d->frame = (uint16_t)F.frame;
    d->count = count > 65535u ? (uint16_t)65535u : (uint16_t)count;
    d->prim = prim;
    d->standins = standins;
    d->why = why;
    if (F.cur.serial == serial) {
        d->geo = F.cur.geo;
        d->textures = F.cur.textures;
        d->boxed = F.cur.boxed;
        memcpy(d->box, F.cur.box, sizeof d->box);
        flags |= F.cur.boxed != 0 ? (uint8_t)WL_NV2A_FLIGHT_BOX : (uint8_t)0;
        memset(&F.cur, 0, sizeof F.cur);
    } else {
        d->geo = 0;
        d->textures = d->boxed = 0;
        memset(d->box, 0, sizeof d->box);
    }
    d->flags = flags;
    F.last_draw = d;
    F.draw_count++;
    F.kept++;
    F.standin_draws += (standins & 0xFu) != 0 ? 1u : 0u;
}

static void tex_event(uint8_t kind, uint32_t tex, uint32_t hash, uint16_t w, uint16_t h,
                      uint8_t levels) {
    WlNv2aFlightTex *t;

    if (!wl_nv2a_flight_on || !recording()) {
        return;
    }
    t = &F.texes[F.tex_count % WL_NV2A_FLIGHT_TEXTURES];
    t->tex = tex;
    t->hash = hash;
    t->w = w;
    t->h = h;
    t->frame = (uint16_t)F.frame;
    t->kind = kind;
    t->levels = levels;
    F.tex_count++;
    F.textures++;
}

void wl_nv2a_flight_texture(WlNv2aFlightTexKind kind, const WlNv2aTexEntry *e) {
    if (wl_nv2a_flight_on && e != NULL) {
        tex_event((uint8_t)kind, tex_word(e->phys, e->format_word), (uint32_t)e->hash, e->width,
                  e->height, e->mipmaps);
    }
}

void wl_nv2a_flight_standin(unsigned stage, uint32_t phys, uint32_t format_word, uint32_t rgba) {
    if (wl_nv2a_flight_on) {
        tex_event(WL_NV2A_FLIGHT_STANDIN, tex_word(phys, format_word), rgba, 4, 4, (uint8_t)stage);
    }
}

static uint16_t sat16(uint32_t v) {
    return v > 65535u ? (uint16_t)65535u : (uint16_t)v;
}

static void dump_begin(void);

void wl_nv2a_flight_frame(const WlNv2aFlightFrameIn *in) {
    WlNv2aFlightFrame *f;
    const WlNv2aFlightFrameIn *b = &F.last;
    unsigned s;

    if (!wl_nv2a_flight_on) {
        return;
    }
    if (recording()) {
        f = &F.frames[F.frame_count % WL_NV2A_FLIGHT_FRAMES];
        memset(f, 0, sizeof *f);
        f->frame = in->frame;
        f->gx_frame = in->gx_frame;
        uint64_t now = wl_platform_time_us();

        f->ms = (uint32_t)((now - F.t0) / 1000u);
        f->frame_us = F.frame_end_us != 0 ? (uint32_t)(now - F.frame_end_us) : 0u;
        F.frame_end_us = now;
        {
            // (the first frame's since the start: the counts' zero)
            f->draws = in->draws - b->draws;
            f->approx = sat16(in->approximations - b->approximations);
            f->hidden = sat16(in->hidden - b->hidden);
            f->made = sat16(in->made - b->made);
            f->evicted = sat16(in->evicted - b->evicted);
            f->refused = sat16(in->refused - b->refused);
            f->deferred = sat16(in->deferred - b->deferred);
        }
        f->kept = F.kept;
        f->missed = F.missed;
        f->standin_draws = sat16(F.standin_draws);
        f->textures = sat16(F.textures);
        for (s = 0; s < WL_FAULT_SOURCES; s++) {
            f->faults[s] = sat16(__atomic_exchange_n(&F.frame_faults[s], 0u, __ATOMIC_RELAXED));
        }
        if (wl_nv2a_kinds_on) {
            // (the frame's kinds: wl_nv2a_kinds_frame ran before this, in the same present)
            uint32_t kinds[WL_NV2A_KINDS];

            wl_nv2a_kinds_last(kinds);
            for (s = 0; s < WL_NV2A_KINDS; s++) {
                f->kinds[s] = sat16(kinds[s]);
            }
        }
        F.frame_count++;
    }
    F.last = *in;
    F.kept = F.missed = F.standin_draws = F.textures = 0;
    F.frame = in->frame +
              1u; // (the next frame's: nv2a_gx.c counts its frames from 0, `frame` the one ended)
    if (__atomic_load_n(&F.dump_state, __ATOMIC_ACQUIRE) == 1u) {
        dump_begin();
    }
}

// ---- the dump
// -----------------------------------------------------------------------------------------------

typedef struct {
    WlNv2aFlightSink sink;
    void *user;
    size_t used;
    uint32_t bytes;
    bool failed, yield;
} Out;

static void out_flush(Out *o) {
    if (o->used != 0 && !o->failed && !o->sink(o->user, F.out, o->used)) {
        o->failed = true;
    }
    o->bytes += (uint32_t)o->used;
    o->used = 0;
    if (o->yield) {
        wl_platform_log_pace_io();
        wl_platform_log_yield();
    }
}

static void out_line(Out *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void out_line(Out *o, const char *fmt, ...) {
    va_list ap;
    int n;

    if (OUT_BYTES - o->used < 512u) {
        out_flush(o);
    }
    va_start(ap, fmt);
    n = vsnprintf(F.out + o->used, OUT_BYTES - o->used, fmt, ap);
    va_end(ap);
    if (n > 0) {
        o->used += (size_t)n < OUT_BYTES - o->used ? (size_t)n : OUT_BYTES - o->used - 1u;
    }
}

static const char *const k_prims[] = {"none",       "points",     "lines",     "line-loop",
                                      "line-strip", "triangles",  "tri-strip", "tri-fan",
                                      "quads",      "quad-strip", "polygon"};

static void out_draw(Out *o, const WlNv2aFlightDraw *d) {
    char texts[4][40], geo[160], box[48];
    unsigned s, n = 0, kind;

    for (s = 0; s < 4u; s++) {
        if (d->tex[s] == 0 && (d->standins & (1u << s)) == 0) {
            texts[s][0] = '\0';
            continue;
        }
        snprintf(texts[s], sizeof texts[s], " t%u %07x/%02x#%04x%s%s", s,
                 (unsigned)(d->tex[s] & 0x03FFFFFFu), (unsigned)(d->tex[s] >> 26),
                 (unsigned)d->hash[s], (d->standins & (1u << s)) ? " STANDIN" : "",
                 (d->standins & (0x10u << s)) ? " target" : "");
    }
    geo[0] = '\0';
    for (kind = 0; kind < 16u && kind < (unsigned)WL_NV2A_GEO_KINDS; kind++) {
        if ((d->geo & (1u << kind)) != 0) {
            n += (unsigned)snprintf(geo + n, n < sizeof geo ? sizeof geo - n : 0u, "%s%s",
                                    n == 0 ? " GEOMETRY " : ",",
                                    wl_nv2a_geocheck_kind_name((WlNv2aGeoKind)kind));
            n = n < sizeof geo ? n : (unsigned)sizeof geo - 1u;
        }
    }
    if (d->flags & WL_NV2A_FLIGHT_BOX) {
        snprintf(box, sizeof box, " box %d,%d-%d,%d (%u)", d->box[0], d->box[1], d->box[2],
                 d->box[3], (unsigned)d->boxed);
    } else {
        box[0] = '\0';
    }
    out_line(o, "  D %u %s %u vsh %08x psh %08x%s%s%s%s%s%s%s%s%s\n", (unsigned)d->serial,
             d->prim < sizeof k_prims / sizeof k_prims[0] ? k_prims[d->prim] : "?",
             (unsigned)d->count, (unsigned)d->vsh, (unsigned)d->psh, box, texts[0], texts[1],
             texts[2], texts[3], (d->flags & WL_NV2A_FLIGHT_APPROX) ? " approx" : "",
             (d->flags & WL_NV2A_FLIGHT_HIDDEN) ? " HIDDEN" : "", geo,
             d->textures != 0 ? " TEXTURE-FAULT" : "");
    if ((d->flags & WL_NV2A_FLIGHT_APPROX) && d->why != 0) {
        out_line(o, "    (approximated: reason %u)\n", (unsigned)d->why);
    }
}

static void out_tex(Out *o, const WlNv2aFlightTex *t) {
    static const char *const kinds[] = {"?", "made", "evicted", "stand-in"};

    out_line(o, "  T %s %07x/%02x %ux%u %s %08x%s\n", t->kind < 4u ? kinds[t->kind] : "?",
             (unsigned)(t->tex & 0x03FFFFFFu), (unsigned)(t->tex >> 26), (unsigned)t->w,
             (unsigned)t->h, t->kind == WL_NV2A_FLIGHT_STANDIN ? "rgba" : "hash", (unsigned)t->hash,
             t->kind == WL_NV2A_FLIGHT_STANDIN ? (t->levels == 0   ? " (stage 0)"
                                                  : t->levels == 1 ? " (stage 1)"
                                                  : t->levels == 2 ? " (stage 2)"
                                                                   : " (stage 3)")
                                               : "");
}

static void out_frame(Out *o, const WlNv2aFlightFrame *f) {
    out_line(o,
             "F %u gx %u at %u ms, %u us: %u draws (%u kept, %u missed), %u approximated, %u "
             "hidden, %u with a "
             "stand-in; textures %u made, %u evicted, %u refused, %u put off (%u events); faults: "
             "geometry %u, texture "
             "%u, GX rule %u, coherency %u\n",
             (unsigned)f->frame, (unsigned)f->gx_frame, (unsigned)f->ms, (unsigned)f->frame_us,
             (unsigned)f->draws, (unsigned)f->kept, (unsigned)f->missed, (unsigned)f->approx,
             (unsigned)f->hidden, (unsigned)f->standin_draws, (unsigned)f->made,
             (unsigned)f->evicted, (unsigned)f->refused, (unsigned)f->deferred,
             (unsigned)f->textures, (unsigned)f->faults[0], (unsigned)f->faults[1],
             (unsigned)f->faults[2], (unsigned)f->faults[3]);
    if (f->kinds[WL_NV2A_KIND_ASKED] != 0) {
        // (the draws by kind, as the log's "kinds" lines: nv2a_fallback.h)
        char line[320];
        int used = snprintf(line, sizeof line, "K kinds %u gx %u:", (unsigned)f->frame, (unsigned)f->gx_frame);
        unsigned k;

        for (k = 0; k < WL_NV2A_KINDS && used > 0 && (size_t)used < sizeof line; k++) {
            if (k < WL_NV2A_KIND_SKIP_STENCIL_ONLY || f->kinds[k] != 0) {
                used += snprintf(line + used, sizeof line - (size_t)used, " %s %u", wl_nv2a_kind_name(k),
                                 (unsigned)f->kinds[k]);
            }
        }
        out_line(o, "%s\n", line);
    }
}

// whether a's 16-bit frame is at or before b's
static bool frame_le(uint16_t a, uint16_t b) {
    return (int16_t)(uint16_t)(a - b) <= 0;
}

WlResult wl_nv2a_flight_text(WlNv2aFlightSink sink, void *user, const char *label,
                             uint32_t *bytes) {
    Out o = {sink, user, 0, 0, false, wl_platform_log_writer_active() && wl_nv2a_flight_busy()};
    unsigned dn = wl_nv2a_flight_draws_kept(), fn = wl_nv2a_flight_frames_kept(), tn, di = 0,
             ti = 0, fi;
    uint32_t tfirst =
        F.tex_count > WL_NV2A_FLIGHT_TEXTURES ? F.tex_count - WL_NV2A_FLIGHT_TEXTURES : 0u;

    tn = F.tex_count - tfirst;
    out_line(&o,
             "# flight %s: %u frames kept (%u..%u), %u draws kept of %u recorded, %u texture "
             "events kept of %u; the "
             "ring %u draws, %u frames, %u texture events (%u KB); asked at GX frame %u\n",
             label != NULL ? label : "", fn,
             fn != 0 ? (unsigned)wl_nv2a_flight_frame_at(0)->frame : 0u,
             fn != 0 ? (unsigned)wl_nv2a_flight_frame_at(fn - 1u)->frame : 0u, dn,
             (unsigned)F.draw_count, tn, (unsigned)F.tex_count, (unsigned)F.draw_cap,
             (unsigned)WL_NV2A_FLIGHT_FRAMES, (unsigned)WL_NV2A_FLIGHT_TEXTURES,
             (unsigned)(F.bytes >> 10), (unsigned)F.dump_frame);
    out_line(&o, "# F frame gx <GX's frame index> ...: a frame's counts, its texture events (T) "
                 "and draws (D) after it\n"
                 "# D serial primitive vertices vsh <vertex program hash> psh <pixel program id> "
                 "[box x0,y0-x1,y1 "
                 "(vertices run)] tN <guest address>/<NV2A format>#<texels' hash, low 16> "
                 "[STANDIN|target] [approx] "
                 "[HIDDEN] [GEOMETRY kinds] [TEXTURE-FAULT]\n"
                 "# T made|evicted|stand-in <guest address>/<format> WxH hash|rgba\n"
                 "# K kinds <frame> gx <GX's frame index>: the frame's draws by kind (nv2a_fallback.h)\n");
    for (fi = 0; fi <= fn; fi++) {
        const WlNv2aFlightFrame *f = fi < fn ? wl_nv2a_flight_frame_at(fi) : NULL;
        uint16_t f16 = f != NULL ? (uint16_t)f->frame : 0u;
        bool first = true;

        if (f != NULL) {
            out_frame(&o, f);
        } else {
            out_line(&o, "F %u (open: not ended when the dump began)\n", (unsigned)F.frame);
        }
        for (; ti < tn; ti++) {
            const WlNv2aFlightTex *t = &F.texes[(tfirst + ti) % WL_NV2A_FLIGHT_TEXTURES];

            if (f != NULL && !frame_le(t->frame, f16)) {
                break;
            }
            out_tex(&o, t);
        }
        for (; di < dn; di++) {
            const WlNv2aFlightDraw *d = wl_nv2a_flight_draw_at(di);

            if (f != NULL && !frame_le(d->frame, f16)) {
                break;
            }
            if (first && f != NULL && d->frame != f16) {
                out_line(&o, "  (draws of frame %u, before the first frame kept)\n",
                         (unsigned)d->frame);
            }
            first = false;
            out_draw(&o, d);
            if ((di & 63u) == 63u) {
                wl_platform_log_pace_point();
            }
        }
    }
    out_line(&o, "# end\n");
    out_flush(&o);
    if (bytes != NULL) {
        *bytes = o.bytes;
    }
    return o.failed ? WL_ERR_IO : WL_OK;
}

static bool file_sink(void *user, const char *bytes, size_t n) {
    return wl_platform_fs_write(user, bytes, (uint32_t)n) == WL_OK;
}

// (the writer thread, or the caller on the host) the frozen ring written
static void dump_job(void *user) {
    WlPlatformFile *f = NULL;
    uint32_t bytes = 0;
    uint64_t t1 = wl_platform_time_us();
    WlResult r;

    (void)user;
    r = wl_platform_fs_open(F.path, WL_FILE_WRITE_NEW, &f);
    if (r == WL_OK) {
        r = wl_nv2a_flight_text(file_sink, f, F.label, &bytes);
        wl_platform_fs_close(f);
    }
    if (r != WL_OK) {
        WL_LOG_W(TAG, "%s: not written (%s)", F.path, wl_result_name(r));
    } else {
        F.dumps++;
        WL_LOG_I(
            TAG,
            "%s (%s): %u frames, %u draws, %u texture events, %u KB in %u ms after %u ms queued",
            F.path, F.label, wl_nv2a_flight_frames_kept(), wl_nv2a_flight_draws_kept(),
            F.tex_count < WL_NV2A_FLIGHT_TEXTURES ? (unsigned)F.tex_count
                                                  : (unsigned)WL_NV2A_FLIGHT_TEXTURES,
            (unsigned)(bytes >> 10), (unsigned)((wl_platform_time_us() - t1) / 1000u),
            (unsigned)((t1 - F.dump_us) / 1000u));
    }
    __atomic_store_n(&F.dump_state, 0u, __ATOMIC_RELEASE);
}

// (the GPU's thread, at a frame's end) the ring frozen and handed to the writer
static void dump_begin(void) {
    F.dump_frame = F.frame;
    F.dump_us = wl_platform_time_us();
    __atomic_store_n(&F.dump_state, 2u, __ATOMIC_RELEASE);
    wl_platform_log_job(dump_job, NULL);
}

bool wl_nv2a_flight_dump(const char *path, const char *label) {
    uint32_t idle = 0;

    if (!wl_nv2a_flight_on) {
        return false;
    }
    if (__atomic_load_n(&F.dump_state, __ATOMIC_ACQUIRE) != 0u) {
        return false;
    }
    snprintf(F.path, sizeof F.path, "%s", path);
    snprintf(F.label, sizeof F.label, "%s", label != NULL ? label : "");
    return __atomic_compare_exchange_n(&F.dump_state, &idle, 1u, false, __ATOMIC_ACQ_REL,
                                       __ATOMIC_ACQUIRE);
}

bool wl_nv2a_flight_busy(void) {
    return __atomic_load_n(&F.dump_state, __ATOMIC_ACQUIRE) != 0u;
}

uint32_t wl_nv2a_flight_dumps(void) {
    return F.dumps;
}

// ---- the faults
// ---------------------------------------------------------------------------------------------

void wl_nv2a_flight_fault(WlFaultSource source, unsigned kind, uint32_t draw, const char *what) {
    unsigned s = (unsigned)source < WL_FAULT_SOURCES ? (unsigned)source : 0u;
    unsigned key = s * WL_NV2A_FLIGHT_KINDS + (kind & (WL_NV2A_FLIGHT_KINDS - 1u));
    uint32_t bit = 1u << (key & 31u), *word = &F.pending[key / 32u];

    __atomic_add_fetch(&F.totals[s], 1u, __ATOMIC_RELAXED);
    __atomic_add_fetch(&F.frame_faults[s], 1u, __ATOMIC_RELAXED);
    // (a fault in a draw: the GPU's thread, as the recording; the GX rules' and targets' come
    // without one)
    if (draw != 0 && wl_nv2a_flight_on &&
        (source == WL_FAULT_GEOMETRY || source == WL_FAULT_TEXTURE)) {
        WlNv2aFlightDraw *d =
            F.last_draw != NULL && F.last_draw->serial == draw && F.cur.serial != draw ? F.last_draw
                                                                                       : NULL;

        if (d == NULL) {
            cur_for(draw);
        }
        if (source == WL_FAULT_GEOMETRY && kind < 16u) {
            if (d != NULL) {
                d->geo |= (uint16_t)(1u << kind);
            } else {
                F.cur.geo |= (uint16_t)(1u << kind);
            }
        } else if (source == WL_FAULT_TEXTURE) {
            uint8_t *t = d != NULL ? &d->textures : &F.cur.textures;

            *t = *t < 255u ? (uint8_t)(*t + 1u) : *t;
        }
    }
    if (!F.faults) {
        return;
    }
    if ((__atomic_load_n(word, __ATOMIC_ACQUIRE) & bit) == 0) {
        F.key[key].what = what;
        F.key[key].draw = draw;
        F.key[key].frame = F.frame;
        F.key[key].count = 0;
        __atomic_or_fetch(word, bit, __ATOMIC_RELEASE);
    }
    __atomic_add_fetch(&F.key[key].count, 1u, __ATOMIC_RELAXED);
}

unsigned wl_nv2a_flight_faults_take(WlNv2aFlightFault *out, unsigned max) {
    unsigned w, n = 0;

    for (w = 0; w < WL_NV2A_FLIGHT_KEYS / 32u; w++) {
        uint32_t bits;

        if (__atomic_load_n(&F.pending[w], __ATOMIC_RELAXED) == 0) {
            continue;
        }
        bits = __atomic_exchange_n(&F.pending[w], 0u, __ATOMIC_ACQ_REL);
        while (bits != 0) {
            unsigned b = (unsigned)__builtin_ctz(bits), key = w * 32u + b;

            bits &= bits - 1u;
            if (n < max && out != NULL) {
                WlNv2aFlightFault *o = &out[n];

                o->source = (WlFaultSource)(key / WL_NV2A_FLIGHT_KINDS);
                o->kind = key % WL_NV2A_FLIGHT_KINDS;
                o->key = key;
                o->draw = F.key[key].draw;
                o->frame = F.key[key].frame;
                o->count = F.key[key].count;
                o->what = F.key[key].what != NULL ? F.key[key].what : "?";
            }
            n++;
        }
    }
    return n;
}

void wl_nv2a_flight_fault_totals(uint32_t out[WL_FAULT_SOURCES]) {
    unsigned s;

    for (s = 0; s < WL_FAULT_SOURCES; s++) {
        out[s] = __atomic_load_n(&F.totals[s], __ATOMIC_RELAXED);
    }
}

// ---- the ring's contents
// ------------------------------------------------------------------------------------

unsigned wl_nv2a_flight_draws_kept(void) {
    return F.draw_count < F.draw_cap ? F.draw_count : F.draw_cap;
}

const WlNv2aFlightDraw *wl_nv2a_flight_draw_at(unsigned i) {
    uint32_t first = F.draw_count - wl_nv2a_flight_draws_kept();

    return i < wl_nv2a_flight_draws_kept() ? &F.draws[(first + i) % F.draw_cap] : NULL;
}

unsigned wl_nv2a_flight_frames_kept(void) {
    return F.frame_count < WL_NV2A_FLIGHT_FRAMES ? F.frame_count : WL_NV2A_FLIGHT_FRAMES;
}

const WlNv2aFlightFrame *wl_nv2a_flight_frame_at(unsigned i) {
    uint32_t first = F.frame_count - wl_nv2a_flight_frames_kept();

    return i < wl_nv2a_flight_frames_kept() ? &F.frames[(first + i) % WL_NV2A_FLIGHT_FRAMES] : NULL;
}

size_t wl_nv2a_flight_bytes(void) {
    return F.bytes;
}
