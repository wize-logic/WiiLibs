// SPDX-License-Identifier: MIT
// The stencil oracle: the GX path's pixels against the reference model's, draw by draw
// (nv2a_stencil_oracle.h).
#include "nv2a_stencil_oracle.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/platform.h"
#include "xbox/gpu/nv2a_capture.h"
#include "xbox/gpu/nv2a_gx.h"
#include "xbox/gpu/nv2a_regs.h"
#include "xbox/gpu/nv2a_stencil.h"

#define W WL_GXSOFT_EFB_WIDTH
#define H WL_GXSOFT_EFB_HEIGHT

// why the reference did not write a pixel of a draw
enum { WHY_UNREACHED = 0, WHY_STENCIL = 1, WHY_DEPTH = 2 };

// a pass's written pixels, draw after draw (at[d] the first of draw d's)
typedef struct List {
    uint32_t *pixels;
    size_t count, cap;
    size_t *at;
} List;

enum { PASS_GX = 1, PASS_IGNORED = 2, PASS_REFERENCE = 3 };

typedef struct Run {
    WlNv2aStencilOracle *o;
    WlNv2aGx *gx;
    WlNv2aBackend gx_backend;
    unsigned pass;   // PASS_*
    uint32_t draw;   // the draw being drawn, + 1 (0: none)
    uint32_t serial; // draws so far
    bool raster_stale; // a draw's methods were changed for GX: the next applies the raster state again
    bool record;       // the draw's pixels are counted (the reference's: not a pass that writes the stencil alone)
    bool lifting;      // the GX path's lift quad is being drawn (nv2a_stencil.h): its pixels are not the draw's
    WlNv2aStencilModel model;
    List lists[2]; // the GX path's and the stencil ignored's
    uint32_t draw_cap;
    // the pixels' stamps (the draw + 1 that last wrote, that last told why not)
    uint32_t *written, *told;
    uint8_t *why;
    uint32_t pending; // the reference's pass: the pixel the stencil test passed, waiting for its depth outcome (+1)
    bool oom;
} Run;

static uint32_t method_index(uint32_t method) {
    return (method & (WL_NV2A_K_METHODS - 1)) >> 2;
}

static bool key_equal(const WlNv2aStencilKey *a, const WlNv2aStencilKey *b) {
    const WlNv2aStencilState *x = &a->s, *y = &b->s;

    return x->enable == y->enable && x->func == y->func && x->ref == y->ref && x->mask == y->mask &&
           x->write == y->write && x->fail == y->fail && x->zfail == y->zfail && x->pass == y->pass &&
           x->depth_test == y->depth_test && x->depth_write == y->depth_write && x->writes_nothing == y->writes_nothing;
}

static uint16_t row_of(WlNv2aStencilOracle *o, const WlNv2aKelvin *k, uint32_t index) {
    WlNv2aStencilKey key;
    unsigned i;

    memset(&key, 0, sizeof key);
    wl_nv2a_stencil_state(k, &key.s);
    if (!key.s.enable) {
        memset(&key, 0, sizeof key);
    }
    for (i = 0; i < o->row_count; i++) {
        if (key_equal(&o->rows[i].key, &key)) {
            break;
        }
    }
    if (i == o->row_count) {
        if (o->row_count == WL_NV2A_STENCIL_ROWS) {
            o->rows_full++;
            return 0xFFFFu;
        }
        memset(&o->rows[i], 0, sizeof o->rows[i]);
        o->rows[i].key = key;
        o->rows[i].first_draw = index;
        o->row_count++;
    }
    if (o->rows[i].last_capture != o->captures + 1u) {
        o->rows[i].last_capture = o->captures + 1u;
        o->rows[i].captures++;
    }
    o->rows[i].draws++;
    return (uint16_t)i;
}

// ---- the pixels ----------------------------------------------------------------------------------

static void pixel_push(Run *r, List *l, uint32_t p) {
    if (l->count == l->cap) {
        size_t cap = l->cap != 0 ? l->cap * 2u : 1u << 20;
        uint32_t *grown = realloc(l->pixels, cap * sizeof *grown);

        if (grown == NULL) {
            r->oom = true;
            return;
        }
        l->pixels = grown;
        l->cap = cap;
    }
    l->pixels[l->count++] = p;
}

static void result(void *user, uint32_t x, uint32_t y, bool z_passed) {
    Run *r = user;
    uint32_t p = y * W + x;

    if (r->pass == PASS_REFERENCE) {
        wl_nv2a_stencil_model_depth(&r->model, x, y, z_passed);
        r->pending = 0;
    }
    if (r->draw == 0 || !r->record || r->lifting) {
        return;
    }
    if (!z_passed) {
        if (r->pass == PASS_REFERENCE) {
            r->told[p] = r->draw;
            r->why[p] = WHY_DEPTH;
        }
        return;
    }
    if (r->written[p] == r->draw) {
        return;
    }
    r->written[p] = r->draw;
    if (r->pass != PASS_REFERENCE) {
        pixel_push(r, &r->lists[r->pass - 1u], p);
    } else {
        r->o->draws[r->draw - 1u].ref_written++;
    }
}

static bool test_late(void *user, uint32_t x, uint32_t y) {
    Run *r = user;
    uint32_t p = y * W + x;

    if (r->pending != 0) {
        r->o->early_unresolved++;
    }
    if (wl_nv2a_stencil_model_test(&r->model, x, y)) {
        r->pending = p + 1u;
        return true;
    }
    r->pending = 0;
    if (r->draw != 0 && r->record) {
        r->told[p] = r->draw;
        r->why[p] = WHY_STENCIL;
    }
    return false;
}

// ---- the backend between the replay and the GX path ----------------------------------------------

static void run_clear(void *user, const WlNv2aKelvin *k, uint32_t flags) {
    Run *r = user;

    if (r->pass == PASS_REFERENCE && (flags & WL_NV2A_CLEAR_STENCIL)) {
        wl_nv2a_stencil_model_clear(&r->model, k);
    }
    r->gx_backend.clear(r->gx_backend.user, k, flags);
}

// the reference's draw against the pixels the GX path and the stencil ignored wrote
static void compare_draw(Run *r, uint32_t d) {
    WlNv2aStencilDraw *dr = &r->o->draws[d];
    const List *gx = &r->lists[0], *ign = &r->lists[1];
    uint32_t both = 0;
    size_t i;

    for (i = gx->at[d]; i < gx->at[d + 1u]; i++) {
        uint32_t p = gx->pixels[i];

        if (r->written[p] == d + 1u) {
            dr->both++;
        } else if (r->told[p] != d + 1u || r->why[p] == WHY_UNREACHED) {
            dr->gx_unreached++;
        } else if (r->why[p] == WHY_STENCIL) {
            dr->gx_stencil++;
        } else {
            dr->gx_depth++;
        }
    }
    dr->ref_only = dr->ref_written - dr->both;
    for (i = ign->at[d]; i < ign->at[d + 1u]; i++) {
        both += r->written[ign->pixels[i]] == d + 1u;
    }
    dr->ignored_alone = dr->ignored_written - both;
    dr->ignored_missing = dr->ref_written - both;
}

static uint32_t run_draw(void *user, const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    Run *r = user;
    WlNv2aStencilOracle *o = r->o;
    WlNv2aKelvin *kk = (WlNv2aKelvin *)(uintptr_t)k; // (the stencil hidden from GX for the call)
    uint32_t d = r->serial++, saved_enable = 0, saved_mask = 0, pixels;
    bool hidden = false;
    uint64_t tested, failed, changed;

    if (r->pass == PASS_GX) {
        if (d >= r->draw_cap) {
            uint32_t cap = r->draw_cap != 0 ? r->draw_cap * 2u : 4096u;
            size_t *at0 = realloc(r->lists[0].at, ((size_t)cap + 1u) * sizeof *at0);
            size_t *at1 = at0 != NULL ? realloc(r->lists[1].at, ((size_t)cap + 1u) * sizeof *at1) : NULL;
            WlNv2aStencilDraw *draws = at1 != NULL ? realloc(o->draws, (size_t)cap * sizeof *draws) : NULL;

            r->lists[0].at = at0 != NULL ? at0 : r->lists[0].at;
            r->lists[1].at = at1 != NULL ? at1 : r->lists[1].at;
            o->draws = draws != NULL ? draws : o->draws;
            if (draws == NULL) {
                r->oom = true;
                return 0;
            }
            r->draw_cap = cap;
        }
        memset(&o->draws[d], 0, sizeof o->draws[d]);
        o->draws[d].index = d;
        o->draws[d].row = row_of(o, k, d);
        o->draw_count = d + 1u;
        r->record = true;
    } else if (d >= o->draw_count) {
        // (a draw the GX path's pass did not have: not compared)
        r->record = false;
        return r->gx_backend.draw(r->gx_backend.user, k, draw);
    } else {
        WlNv2aStencilState s;

        wl_nv2a_stencil_state(k, &s);
        if (r->pass == PASS_REFERENCE) {
            wl_nv2a_stencil_model_draw(&r->model, k);
        }
        r->record = r->pass == PASS_IGNORED || !s.writes_nothing;
        if (wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_TEST_ENABLE) != 0) {
            hidden = true;
            saved_enable = kk->raw[method_index(WL_NV2A_K_SET_STENCIL_TEST_ENABLE)];
            kk->raw[method_index(WL_NV2A_K_SET_STENCIL_TEST_ENABLE)] = 0;
            if (r->pass == PASS_REFERENCE && s.writes_nothing && s.enable) {
                // (GX draws nothing of a pass that writes nothing: its alpha written, for the model's pixels)
                saved_mask = kk->raw[method_index(WL_NV2A_K_SET_COLOR_MASK)];
                kk->raw[method_index(WL_NV2A_K_SET_COLOR_MASK)] = 0x01000000u;
            } else {
                saved_mask = kk->raw[method_index(WL_NV2A_K_SET_COLOR_MASK)];
            }
        }
    }
    if (hidden || r->raster_stale) {
        kk->dirty |= WL_NV2A_DIRTY_RASTER;
    }
    r->raster_stale = hidden;
    tested = r->model.tested;
    failed = r->model.failed;
    changed = r->model.changed;
    r->draw = d + 1u;
    if (r->pass != PASS_REFERENCE) {
        r->lists[r->pass - 1u].at[d] = r->lists[r->pass - 1u].count;
    }
    pixels = r->gx_backend.draw(r->gx_backend.user, k, draw);
    r->draw = 0;
    r->pending = 0;
    if (hidden) {
        kk->raw[method_index(WL_NV2A_K_SET_STENCIL_TEST_ENABLE)] = saved_enable;
        kk->raw[method_index(WL_NV2A_K_SET_COLOR_MASK)] = saved_mask;
    }
    if (r->pass != PASS_REFERENCE) {
        List *l = &r->lists[r->pass - 1u];

        *(r->pass == PASS_GX ? &o->draws[d].gx_written : &o->draws[d].ignored_written) = (uint32_t)(l->count - l->at[d]);
        l->at[d + 1u] = l->count;
    } else {
        o->draws[d].tested = (uint32_t)(r->model.tested - tested);
        o->draws[d].failed = (uint32_t)(r->model.failed - failed);
        o->draws[d].changed = (uint32_t)(r->model.changed - changed);
        if (r->record) {
            compare_draw(r, d);
        }
    }
    return pixels;
}

static void run_frame(void *user, const WlNv2aKelvin *k) {
    Run *r = user;

    r->gx_backend.frame_done(r->gx_backend.user, k);
}

static void run_flip(void *user, const WlNv2aKelvin *k, uint32_t phys) {
    Run *r = user;

    r->gx_backend.flip(r->gx_backend.user, k, phys);
}

static void run_created(void *user, WlNv2a *dev) {
    Run *r = user;

    wl_nv2a_gx_attach(r->gx, dev);
}

static void lift_note(void *user, bool drawing) {
    ((Run *)user)->lifting = drawing;
}

static WlResult pass(Run *r, unsigned which, const uint8_t *capture, size_t bytes) {
    static bool gx_ready;
    WlNv2aGxConfig cfg;
    WlNv2aBackend backend;
    WlNv2aReplayHooks hooks;
    WlNv2aReplayInfo info;
    WlGxSoftPixelTest pt;
    WlResult res;

    if (!gx_ready) {
        if (wl_gx_init() != WL_OK) {
            return WL_ERR_NOMEM;
        }
        gx_ready = true;
    }
    if (wl_gxsoft_attach(NULL) != WL_OK) {
        return WL_ERR_NOMEM;
    }
    memset(&cfg, 0, sizeof cfg);
    r->gx = wl_nv2a_gx_create(&cfg);
    if (r->gx == NULL) {
        wl_gxsoft_detach();
        return WL_ERR_NOMEM;
    }
    wl_nv2a_gx_backend(r->gx, &r->gx_backend);
    wl_nv2a_stencil_lift_note = lift_note;
    wl_nv2a_stencil_lift_note_user = r;
    r->lifting = false;
    r->pass = which;
    r->serial = 0;
    r->draw = 0;
    r->raster_stale = false;
    memset(r->written, 0, (size_t)W * H * sizeof *r->written);
    memset(r->told, 0, (size_t)W * H * sizeof *r->told);
    memset(&pt, 0, sizeof pt);
    pt.result = result;
    pt.test_late = which == PASS_REFERENCE ? test_late : NULL;
    pt.user = r;
    wl_gxsoft_pixel_test(&pt);
    memset(&backend, 0, sizeof backend);
    backend.user = r;
    backend.clear = run_clear;
    backend.draw = run_draw;
    backend.frame_done = run_frame;
    backend.flip = run_flip;
    memset(&hooks, 0, sizeof hooks);
    hooks.user = r;
    hooks.created = run_created;
    res = wl_nv2a_replay(capture, bytes, &backend, &hooks, &info);
    if (which == PASS_GX) {
        WlNv2aGxStats gs;

        wl_nv2a_gx_stats(r->gx, &gs);
        r->o->gx_stencil_ignored = gs.stencil_ignored;
        r->o->gx_stencil_skipped = gs.stencil_skipped;
        r->o->gx_stencil_lifts = gs.stencil_lifts;
    }
    wl_nv2a_stencil_lift_note = NULL;
    wl_nv2a_stencil_lift_note_user = NULL;
    wl_gxsoft_pixel_test(NULL);
    wl_nv2a_gx_destroy(r->gx);
    r->gx = NULL;
    wl_gxsoft_detach();
    return r->oom ? WL_ERR_NOMEM : res;
}

void wl_nv2a_stencil_oracle_init(WlNv2aStencilOracle *o) {
    memset(o, 0, sizeof *o);
}

void wl_nv2a_stencil_oracle_free(WlNv2aStencilOracle *o) {
    free(o->draws);
    memset(o, 0, sizeof *o);
}

WlResult wl_nv2a_stencil_oracle_run(WlNv2aStencilOracle *o, const uint8_t *capture, size_t bytes) {
    Run r;
    WlResult res;
    uint32_t d;

    memset(&r, 0, sizeof r);
    r.o = o;
    o->draw_count = 0;
    o->early_unresolved = 0;
    r.written = malloc((size_t)W * H * sizeof *r.written);
    r.told = malloc((size_t)W * H * sizeof *r.told);
    r.why = calloc((size_t)W * H, 1);
    res = r.written != NULL && r.told != NULL && r.why != NULL ? wl_nv2a_stencil_model_init(&r.model, W, H)
                                                              : WL_ERR_NOMEM;
    if (res == WL_OK) {
        res = pass(&r, PASS_GX, capture, bytes);
    }
    if (res == WL_OK) {
        res = pass(&r, PASS_IGNORED, capture, bytes);
    }
    if (res == WL_OK) {
        res = pass(&r, PASS_REFERENCE, capture, bytes);
    }
    if (res == WL_OK) {
        for (d = 0; d < o->draw_count; d++) {
            const WlNv2aStencilDraw *dr = &o->draws[d];
            WlNv2aStencilRow *row;

            if (dr->row == 0xFFFFu) {
                continue;
            }
            row = &o->rows[dr->row];
            row->tested += dr->tested;
            row->failed += dr->failed;
            row->changed += dr->changed;
            row->ref_written += dr->ref_written;
            row->gx_written += dr->gx_written;
            row->both += dr->both;
            row->gx_stencil += dr->gx_stencil;
            row->gx_depth += dr->gx_depth;
            row->gx_unreached += dr->gx_unreached;
            row->ref_only += dr->ref_only;
            row->ignored_alone += dr->ignored_alone;
            row->ignored_missing += dr->ignored_missing;
            row->ignored_draws += dr->ignored_alone != 0 || dr->ignored_missing != 0;
            row->differing_draws += dr->gx_written != dr->both || dr->ref_only != 0;
        }
        o->captures++;
    }
    wl_nv2a_stencil_model_free(&r.model);
    free(r.written);
    free(r.told);
    free(r.why);
    for (d = 0; d < 2; d++) {
        free(r.lists[d].pixels);
        free(r.lists[d].at);
    }
    return res;
}

static const char *func_name(uint32_t func) {
    static const char *const names[] = {"NEVER", "LESS", "EQUAL", "LESSEQUAL", "GREATER", "NOTEQUAL", "GREATEREQUAL",
                                        "ALWAYS"};

    return func >= WL_NV2A_FUNC_NEVER && func <= WL_NV2A_FUNC_ALWAYS ? names[func - WL_NV2A_FUNC_NEVER] : "?";
}

static const char *op_name(uint32_t op) {
    switch (op) {
    case WL_D3DSTENCILOP_KEEP:
        return "KEEP";
    case WL_D3DSTENCILOP_ZERO:
        return "ZERO";
    case WL_D3DSTENCILOP_REPLACE:
        return "REPLACE";
    case WL_D3DSTENCILOP_INCRSAT:
        return "INCRSAT";
    case WL_D3DSTENCILOP_DECRSAT:
        return "DECRSAT";
    case WL_D3DSTENCILOP_INVERT:
        return "INVERT";
    case WL_D3DSTENCILOP_INCR:
        return "INCR";
    case WL_D3DSTENCILOP_DECR:
        return "DECR";
    default:
        return "?";
    }
}

void wl_nv2a_stencil_key_name(const WlNv2aStencilKey *key, char *out, size_t size) {
    const WlNv2aStencilState *s = &key->s;

    if (!s->enable) {
        snprintf(out, size, "off");
        return;
    }
    snprintf(out, size, "%s ref %02x mask %02x write %02x, %s/%s/%s; z %s%s%s", func_name(s->func), s->ref, s->mask,
             s->write, op_name(s->fail), op_name(s->zfail), op_name(s->pass), s->depth_test ? "test" : "off",
             s->depth_write ? "+write" : "", s->writes_nothing ? ", writes nothing" : "");
}
