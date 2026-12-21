// SPDX-License-Identifier: MIT
// The texture event trace's NV2A side (nv2a_textrace.h).
#include "xbox/gpu/nv2a_textrace.h"

#include <string.h>

// the images the cache made, by address, with their hash when made (WL_TEX_TRACE_VERIFY), open addressing
enum { IMAGES = 1024u };
static struct {
    uint32_t addr, bytes, hash, frame;
} g_images[IMAGES];
// each stage's last bind as told (its words, then the frame + 1)
static uint32_t g_bound[4][8];

static uint32_t image_hash(const void *image, size_t bytes) {
    uint64_t h = wl_nv2a_texcache_hash(0, image, bytes);

    return (uint32_t)h ^ (uint32_t)(h >> 32) ^ 1u; // (never 0: 0 is "not hashed")
}

static unsigned image_slot(uint32_t addr, bool insert) {
    unsigned i = (addr >> 5) % IMAGES, n;

    for (n = 0; n < IMAGES; n++, i = (i + 1u) % IMAGES) {
        if (g_images[i].addr == addr || (insert && g_images[i].addr == 0) || (!insert && g_images[i].addr == 0)) {
            return i;
        }
    }
    return IMAGES;
}

void wl_nv2a_textrace_made(const WlNv2aTexEntry *e) {
    uint32_t w[7];

    w[0] = e->phys;
    w[1] = e->format_word;
    w[2] = (e->layout.width & 0xFFFFu) | e->layout.height << 16;
    w[3] = wl_tex_trace_addr(e->image);
    w[4] = ((uint32_t)e->layout.total_bytes & 0xFFFFFFu) | (e->layout.levels & 0xFFu) << 24;
    w[5] = (uint32_t)e->hash;
    w[6] = 0;
    if ((wl_tex_trace_options() & WL_TEX_TRACE_NO_HASH) == 0 && e->image != NULL) {
        unsigned i = image_slot(w[3], true);

        w[6] = image_hash(e->image, e->layout.total_bytes);
        if (i < IMAGES) {
            g_images[i].addr = w[3];
            g_images[i].bytes = (uint32_t)e->layout.total_bytes;
            g_images[i].hash = w[6];
            g_images[i].frame = wl_tex_trace_frame();
        }
    }
    wl_tex_trace_event(WL_TEX_TRACE_MADE, (uint8_t)e->layout.format, w, 7);
}

void wl_nv2a_textrace_evict(const WlNv2aTexEntry *e, bool pending) {
    const uint32_t w[5] = {e->phys, e->format_word, 0, wl_tex_trace_addr(e->image), (uint32_t)e->layout.total_bytes};

    wl_tex_trace_event(WL_TEX_TRACE_EVICT, pending ? 1u : 0u, w, 5);
}

void wl_nv2a_textrace_free(const void *image) {
    const uint32_t w[4] = {0, 0, 0, wl_tex_trace_addr(image)};
    unsigned i = image_slot(w[3], false);

    if (i < IMAGES && g_images[i].addr == w[3]) {
        // (removed, the entries after it in its run moved up: open addressing without tombstones)
        unsigned j = i;

        g_images[i].addr = 0;
        for (;;) {
            unsigned home;

            j = (j + 1u) % IMAGES;
            if (g_images[j].addr == 0) {
                break;
            }
            home = (g_images[j].addr >> 5) % IMAGES;
            if ((j > i && (home <= i || home > j)) || (j < i && (home <= i && home > j))) {
                g_images[i] = g_images[j];
                g_images[j].addr = 0;
                i = j;
            }
        }
    }
    wl_tex_trace_event(WL_TEX_TRACE_FREE, 0, w, 4);
}

void wl_nv2a_textrace_texture(WlTexTraceKind kind, const WlNv2aTexture *t, size_t bytes) {
    const uint32_t w[5] = {t->phys, t->format_word, (t->width & 0xFFFFu) | t->height << 16, 0, (uint32_t)bytes};

    wl_tex_trace_event(kind, 0, w, 5);
}

void wl_nv2a_textrace_standin(unsigned stage, const WlNv2aTexture *t, const void *image, size_t bytes, uint32_t rgba) {
    const uint32_t w[6] = {t->phys, t->format_word, 0, wl_tex_trace_addr(image), (uint32_t)bytes, rgba};

    wl_tex_trace_event(WL_TEX_TRACE_STANDIN, (uint8_t)stage, w, 6);
}

void wl_nv2a_textrace_bind(unsigned stage, const WlNv2aTexture *t, const WlNv2aTexEntry *e, uint32_t causes,
                           const WlGxTexDesc *desc) {
    uint32_t w[7];

    memset(w, 0, sizeof w);
    w[0] = t->phys;
    w[1] = t->format_word;
    w[5] = causes;
    if (e != NULL && desc != NULL) {
        w[2] = desc->width | (uint32_t)desc->height << 16;
        w[3] = wl_tex_trace_addr(desc->image);
        w[4] = desc->format | (uint32_t)desc->mips << 8 | (uint32_t)desc->sampler.min_filter << 16 |
               (uint32_t)desc->sampler.mag_filter << 24;
        w[6] = e->serial;
        if ((wl_tex_trace_options() & WL_TEX_TRACE_VERIFY) != 0 && e->image != NULL) {
            unsigned i = image_slot(w[3], false);

            if (i < IMAGES && g_images[i].addr == w[3] && g_images[i].frame != wl_tex_trace_frame()) {
                uint32_t now = image_hash(e->image, g_images[i].bytes);

                g_images[i].frame = wl_tex_trace_frame();
                if (now != g_images[i].hash) {
                    const uint32_t c[7] = {t->phys, t->format_word, 0, w[3], g_images[i].bytes, g_images[i].hash, now};

                    wl_tex_trace_event(WL_TEX_TRACE_CHANGED, (uint8_t)stage, c, 7);
                    g_images[i].hash = now; // (told once)
                }
            }
        }
    }
    if (stage < 4u) {
        // (a stage bound again in the frame as it was, nothing made or stood in, is not told again: tex_trace.h)
        if (causes == 0 && g_bound[stage][7] == wl_tex_trace_frame() + 1u && memcmp(g_bound[stage], w, sizeof w) == 0) {
            return;
        }
        memcpy(g_bound[stage], w, sizeof w);
        g_bound[stage][7] = wl_tex_trace_frame() + 1u;
    }
    wl_tex_trace_event(WL_TEX_TRACE_BIND, (uint8_t)stage, w, 7);
}

void wl_nv2a_textrace_draw(uint8_t flags, uint32_t layout, const WlNv2aTexEntry *const *entries, unsigned stages) {
    uint32_t w[7];
    unsigned s;

    memset(w, 0, sizeof w);
    w[0] = wl_tex_trace_program_hash();
    w[1] = layout;
    for (s = 0; s < stages && s < 4u; s++) {
        if (entries[s] != NULL) {
            w[2 + s] = entries[s]->phys;
            w[6] |= 1u << s;
        }
    }
    wl_tex_trace_event(WL_TEX_TRACE_DRAW, flags, w, 7);
}
