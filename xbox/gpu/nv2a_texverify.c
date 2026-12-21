// SPDX-License-Identifier: MIT
// The textures GX is given, proven in the log (nv2a_texverify.h).
#include "xbox/gpu/nv2a_texverify.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/fault_note.h"
#include "wl/platform/gx_shadow.h"
#include "wl/platform/platform.h"
#include "xbox/gpu/nv2a_capture.h"
#include "xbox/gpu/nv2a_kelvin.h"
#include "xbox/gpu/xbox_tex.h"

#define TAG "nv2a"

enum { PENDING = 2 * WL_NV2A_TEXVERIFY_PENDING, STAGES = WL_NV2A_TEXTURES };

// the cache's counts at the last summary
typedef struct {
    uint32_t converted, reconverted, hits, checks, remade_in_use, invalidates;
} CacheMark;

static struct {
    WlNv2aTexVerifyMode mode;
    WlNv2aTexVerifyStats stats, mark; // all of them, and at the last summary
    CacheMark cache_mark;
    uint64_t since_us;
    uint32_t frame; // frames counted from 1 (wl_nv2a_texverify_frame)
    // the images written and not yet invalidated: [start, end) and the invalidates counted when
    // written
    struct {
        uintptr_t start, end;
        uint32_t invalidates;
    } pending[PENDING];
    unsigned pending_count;
    // each stage's TLUT slot at its last bind
    uint32_t slot[STAGES];
    // per entry of the cache (its index): the frame + 1 its TLUT was last checked in, and
    // re-converted in (armed)
    uint32_t tlut_frame[WL_NV2A_TEXCACHE_ENTRIES], verified_frame[WL_NV2A_TEXCACHE_ENTRIES];
    // sampled: a re-conversion due, the eligible binds still to pass over first, and the picker's
    // state
    bool due;
    uint32_t skip, pick;
    size_t frame_bytes; // armed: image bytes re-converted in this frame
    uint32_t logged_mismatch, logged_layout, logged_tlut, logged_tmem, logged_clash;
} g = {.mode = WL_NV2A_TEXVERIFY_SAMPLED, .frame = 1};

static size_t round32(size_t v) {
    return (v + 31u) & ~(size_t)31u;
}

// whether a fault of a kind is logged in full: the first WL_NV2A_TEXVERIFY_LOGGED, then each 64th
static bool log_this(uint32_t *logged) {
    uint32_t n = (*logged)++;

    return n < WL_NV2A_TEXVERIFY_LOGGED || (n & 63u) == 0;
}

static void reset(WlNv2aTexVerifyMode mode) {
    memset(&g, 0, sizeof g);
    g.mode = mode;
    g.frame = 1;
    g.pick = 0x2545F491u;
}

void wl_nv2a_texverify_set_mode(WlNv2aTexVerifyMode mode) {
    reset(mode);
}

WlNv2aTexVerifyMode wl_nv2a_texverify_mode(void) {
    return g.mode;
}

void wl_nv2a_texverify_env(void) {
#if !defined(__wii__)
    if (getenv("WL_XB_NOTEXVERIFY") != NULL) {
        reset(WL_NV2A_TEXVERIFY_OFF);
    } else if (getenv("WL_XB_TEXVERIFY") != NULL && g.mode != WL_NV2A_TEXVERIFY_ARMED) {
        reset(WL_NV2A_TEXVERIFY_ARMED);
    }
#endif
}

void wl_nv2a_texverify_set_switches(const char *title_dir) {
    WlNv2aTexVerifyMode mode = WL_NV2A_TEXVERIFY_SAMPLED;
    char path[WL_FS_PATH_MAX];

    if (title_dir != NULL) {
        snprintf(path, sizeof path, "%s/texverify", title_dir);
        if (wl_platform_fs_exists(path)) {
            mode = WL_NV2A_TEXVERIFY_ARMED;
        }
        snprintf(path, sizeof path, "%s/notexverify", title_dir);
        if (wl_platform_fs_exists(path)) {
            mode = WL_NV2A_TEXVERIFY_OFF;
        }
    }
    reset(mode);
    wl_nv2a_texverify_env();
    mode = g.mode;
    WL_LOG_I(TAG, "texture checks: %s",
             mode == WL_NV2A_TEXVERIFY_OFF ? "off (notexverify)"
             : mode == WL_NV2A_TEXVERIFY_ARMED
                 ? "armed (texverify: every texture re-converted at its first bind a frame)"
                 : "sampled (one texture re-converted each 8 frames; texverify arms them)");
}

void wl_nv2a_texverify_stats(WlNv2aTexVerifyStats *out) {
    *out = g.stats;
}

// GX's texture cache invalidated so far, by every path (wl_gx_stats)
static uint32_t invalidates(void) {
    WlGxStats s;

    wl_gx_stats(&s);
    return s.tex_invalidates;
}

static const char *format_name(unsigned f) {
    static const char *const names[WL_GXC_FORMAT_COUNT] = {
        "I4", "I8", "IA4", "IA8", "RGB565", "RGB5A3", "RGBA8", "CMPR", "C4", "C8"};

    return f < WL_GXC_FORMAT_COUNT ? names[f] : "?";
}

// ---- mip chains ---------------------------------------------------------------------------------

// A level's bytes as GX reads them: whole tiles of 32 bytes (RGBA8's 64: its AR and GB lines), 8x8
// texels for the 4-bit formats and CMPR, 8x4 for the 8-bit ones, 4x4 for the 16- and 32-bit ones
// (GPG D.2, p I-210; an independent table: not wl/codec's)
static size_t gx_level_bytes(unsigned format, uint32_t w, uint32_t h) {
    uint32_t tw = 4, th = 4, bytes = 32;

    switch (format) {
    case WL_GXC_I4:
    case WL_GXC_C4:
    case WL_GXC_CMPR:
        tw = 8;
        th = 8;
        break;
    case WL_GXC_I8:
    case WL_GXC_IA4:
    case WL_GXC_C8:
        tw = 8;
        th = 4;
        break;
    case WL_GXC_RGBA8:
        bytes = 64;
        break;
    default:
        break;
    }
    return (size_t)((w + tw - 1u) / tw) * ((h + th - 1u) / th) * bytes;
}

static bool pow2(uint32_t v) {
    return v != 0 && (v & (v - 1u)) == 0;
}

static uint32_t at_least_1(uint32_t v) {
    return v != 0 ? v : 1u;
}

uint32_t wl_nv2a_texverify_layout_faults(const WlNv2aTexture *t, const WlNv2aGxLayout *l,
                                         const void *image) {
    uint32_t faults = 0, w = l->width, h = l->height, side = w > h ? w : h, most = 1, lv;
    size_t bytes = 0, alpha = 0, end;

    if ((image != NULL && ((uintptr_t)image & 31u) != 0) || (l->total_bytes & 31u) != 0) {
        faults |= WL_NV2A_TEXVERIFY_L_ALIGN;
    }
    if (w == 0 || h == 0 || w > 1024u || h > 1024u) {
        return faults | WL_NV2A_TEXVERIFY_L_SIZE;
    }
    while ((side >> most) != 0) {
        most++; // (log2 of the larger side + 1: the levels down to 1x1)
    }
    if (l->levels == 0 || l->levels > 11u || l->levels > most) {
        faults |= WL_NV2A_TEXVERIFY_L_LEVELS;
    }
    if (l->levels > 1u && (!pow2(w) || !pow2(h))) {
        faults |= WL_NV2A_TEXVERIFY_L_POW2;
    }
    if (l->separate_alpha && l->format != WL_GXC_CMPR) {
        faults |= WL_NV2A_TEXVERIFY_L_FORMAT;
    }
    for (lv = 0; lv < l->levels && lv < 11u; lv++) {
        uint32_t lw = at_least_1(w >> lv), lh = at_least_1(h >> lv);

        bytes += gx_level_bytes(l->format, lw, lh);
        alpha += gx_level_bytes(WL_GXC_I4, lw, lh);
        if (t != NULL && !l->sphere && l->shrink == 0) {
            uint32_t guest = l->first_level + lv;

            if (guest >= t->levels || at_least_1(t->width >> guest) != lw ||
                at_least_1(t->height >> guest) != lh) {
                faults |= WL_NV2A_TEXVERIFY_L_GUEST;
            }
        }
    }
    if (bytes != l->image_bytes || (l->separate_alpha && alpha != l->alpha_bytes) ||
        (!l->separate_alpha && l->alpha_bytes != 0)) {
        faults |= WL_NV2A_TEXVERIFY_L_BYTES;
    }
    end = round32(l->image_bytes) + (l->separate_alpha ? round32(l->alpha_bytes) : 0u);
    if (l->format == WL_GXC_C8 || l->format == WL_GXC_C4) {
        if (l->tlut_entries < 16u || l->tlut_entries > 256u || (l->tlut_entries & 15u) != 0 ||
            (l->tlut_format != WL_GXC_TLUT_IA8 && l->tlut_format != WL_GXC_TLUT_RGB565 &&
             l->tlut_format != WL_GXC_TLUT_RGB5A3)) {
            faults |= WL_NV2A_TEXVERIFY_L_TLUT;
        }
        if ((l->tlut_offset & 31u) != 0 || l->tlut_offset < end) {
            faults |= WL_NV2A_TEXVERIFY_L_OFFSETS;
        }
        end = l->tlut_offset + round32(2u * (size_t)l->tlut_entries);
    }
    if (end > l->total_bytes) {
        faults |= WL_NV2A_TEXVERIFY_L_OFFSETS;
    }
    return faults;
}

void wl_nv2a_texverify_made(const WlNv2aTexture *t, const WlNv2aTexEntry *e) {
    uint32_t faults;

    if (g.mode == WL_NV2A_TEXVERIFY_OFF || e->image == NULL) {
        return;
    }
    g.stats.layouts++;
    faults = wl_nv2a_texverify_layout_faults(t, &e->layout, e->image);
    if (faults == 0) {
        return;
    }
    g.stats.layout_faults++;
    wl_fault_note(WL_FAULT_TEXTURE, 1u, g.stats.draws, "a mip layout against GX's rules");
    if (log_this(&g.logged_layout)) {
        WL_LOG_W(TAG,
                 "texverify: LAYOUT faults %03x (1 align, 2 size, 4 pow2, 8 levels, 10 guest, 20 "
                 "bytes, 40 offsets, "
                 "80 tlut, 100 format) frame %u: phys %08x format %08x guest %ux%u %u levels -> GX "
                 "%s %ux%u %u levels "
                 "from %u, image %p %u bytes (levels %u, alpha %u, tlut %u at %u)",
                 (unsigned)faults, (unsigned)g.frame, (unsigned)t->phys, (unsigned)t->format_word,
                 (unsigned)t->width, (unsigned)t->height, (unsigned)t->levels,
                 format_name(e->layout.format), (unsigned)e->layout.width,
                 (unsigned)e->layout.height, (unsigned)e->layout.levels,
                 (unsigned)e->layout.first_level, e->image, (unsigned)e->layout.total_bytes,
                 (unsigned)e->layout.image_bytes, (unsigned)e->layout.alpha_bytes,
                 (unsigned)e->layout.tlut_entries, (unsigned)e->layout.tlut_offset);
    }
}

// ---- the TMEM order -----------------------------------------------------------------------------

// the images written before the last invalidate forgotten: they are past GX's texture cache
static void pending_prune(uint32_t now) {
    unsigned i, kept = 0;

    for (i = 0; i < g.pending_count; i++) {
        if (g.pending[i].invalidates == now) {
            g.pending[kept++] = g.pending[i];
        }
    }
    g.pending_count = kept;
}

void wl_nv2a_texverify_written(const void *memory, size_t bytes) {
    uint32_t now;

    if (g.mode == WL_NV2A_TEXVERIFY_OFF || memory == NULL || bytes == 0) {
        return;
    }
    g.stats.written++;
    now = invalidates();
    pending_prune(now);
    if (g.pending_count == PENDING) {
        // (the oldest forgotten: counted, so that a full list is not read as no fault)
        memmove(&g.pending[0], &g.pending[1], (PENDING - 1u) * sizeof g.pending[0]);
        g.pending_count--;
        g.stats.pending_lost++;
    }
    g.pending[g.pending_count].start = (uintptr_t)memory;
    g.pending[g.pending_count].end = (uintptr_t)memory + bytes;
    g.pending[g.pending_count].invalidates = now;
    g.pending_count++;
}

static size_t entry_bytes(const WlNv2aTexEntry *e) {
    // (a C8's TLUT is read by its load, not the texture cache: the image and its alpha are what
    // TMEM caches)
    return e->layout.format == WL_GXC_C8 ? e->layout.tlut_offset : e->layout.total_bytes;
}

static void tmem_check(const WlNv2aTexEntry *const *entries, unsigned stages) {
    unsigned s, i;

    pending_prune(invalidates());
    for (s = 0; s < stages && g.pending_count != 0; s++) {
        const WlNv2aTexEntry *e = entries[s];
        uintptr_t a, b;

        if (e == NULL || e->image == NULL) {
            continue;
        }
        a = (uintptr_t)e->image;
        b = a + entry_bytes(e);
        for (i = 0; i < g.pending_count; i++) {
            if (g.pending[i].start < b && a < g.pending[i].end) {
                g.stats.tmem_stale++;
                wl_fault_note(WL_FAULT_TEXTURE, 2u, g.stats.draws, "stale TMEM");
                if (log_this(&g.logged_tmem)) {
                    WL_LOG_W(
                        TAG,
                        "texverify: STALE TMEM draw %u frame %u stage %u: phys %08x format %08x "
                        "image %p (%u "
                        "bytes, GX %s %ux%u) written after GX's texture cache was last invalidated "
                        "(invalidates %u)",
                        (unsigned)g.stats.draws, (unsigned)g.frame, s, (unsigned)e->phys,
                        (unsigned)e->format_word, e->image, (unsigned)entry_bytes(e),
                        format_name(e->layout.format), (unsigned)e->layout.width,
                        (unsigned)e->layout.height, (unsigned)g.pending[i].invalidates);
                }
                return; // (one a draw)
            }
        }
    }
}

// ---- TLUTs --------------------------------------------------------------------------------------

static bool is_entry(const WlNv2aTexCache *cache, const WlNv2aTexEntry *e) {
    uintptr_t p = (uintptr_t)e, first = (uintptr_t)&cache->entries[0],
              end = (uintptr_t)&cache->entries[WL_NV2A_TEXCACHE_ENTRIES];

    return e != NULL && p >= first && p < end && (p - first) % sizeof cache->entries[0] == 0;
}

static const char *changed_name(int8_t v) {
    return v > 0 ? "yes" : v == 0 ? "no" : "unknown";
}

static void tlut_check(WlNv2aTexCache *cache, WlNv2a *dev, const WlNv2aTexture *t,
                       const WlNv2aTexEntry *e, unsigned stage) {
    const WlNv2aGxLayout *l = &e->layout;
    const uint8_t *table = (const uint8_t *)e->image + l->tlut_offset;
    bool bad = l->tlut_entries < 16u || l->tlut_entries > 256u || (l->tlut_entries & 15u) != 0 ||
               l->tlut_format != WL_GXC_TLUT_RGB5A3 || ((uintptr_t)table & 31u) != 0 ||
               l->tlut_offset + 2u * (size_t)l->tlut_entries > l->total_bytes;

    g.stats.tlut_checks++;
    if (l->tlut_entries < 256u) {
        g.stats.tlut_short++;
    }
    if (bad) {
        g.stats.tlut_faults++;
        wl_fault_note(WL_FAULT_TEXTURE, 3u, g.stats.draws, "a TLUT against its rules");
        if (log_this(&g.logged_tlut)) {
            WL_LOG_W(TAG,
                     "texverify: TLUT rules frame %u stage %u: phys %08x format %08x: %u entries "
                     "of format %u at "
                     "+%u (image %p, %u bytes)",
                     (unsigned)g.frame, stage, (unsigned)t->phys, (unsigned)t->format_word,
                     (unsigned)l->tlut_entries, (unsigned)l->tlut_format, (unsigned)l->tlut_offset,
                     e->image, (unsigned)l->total_bytes);
        }
        return;
    }
    if (t->palette_entries != 0 && t->palette_entries == l->tlut_entries &&
        !wl_nv2a_capture_active(dev)) {
        uint8_t now[512];
        const uint8_t *palette = wl_nv2a_phys(dev, t->palette_phys, 4u * t->palette_entries);
        uint32_t i;

        if (palette == NULL) {
            return;
        }
        wl_xbox_palette_to_tlut(l->tlut_format, palette, l->tlut_entries, now);
        if (memcmp(now, table, 2u * (size_t)l->tlut_entries) == 0) {
            return;
        }
        for (i = 0; i < l->tlut_entries && memcmp(now + 2u * i, table + 2u * i, 2) == 0; i++) {
        }
        g.stats.tlut_mismatches++;
        wl_fault_note(WL_FAULT_TEXTURE, 4u, g.stats.draws, "a TLUT unlike the guest's palette");
        if (log_this(&g.logged_tlut)) {
            int8_t changed[3];

            wl_nv2a_texcache_guest_changed(cache, dev, t, e, changed);
            WL_LOG_W(TAG,
                     "texverify: TLUT MISMATCH frame %u draw %u stage %u: phys %08x format %08x "
                     "palette %08x (%u "
                     "entries): entry %u is %02x%02x, the guest's palette makes %02x%02x; palette "
                     "changed since: "
                     "hash %s, watch %s",
                     (unsigned)g.frame, (unsigned)g.stats.draws, stage, (unsigned)t->phys,
                     (unsigned)t->format_word, (unsigned)t->palette_phys, (unsigned)l->tlut_entries,
                     (unsigned)i, table[2u * i], table[2u * i + 1u], now[2u * i], now[2u * i + 1u],
                     changed_name(changed[1]), changed_name(changed[2]));
        }
    }
}

// two colour-indexed stages of a draw whose TLUTs cannot both be in GX's memory
static void tlut_slots_check(const WlNv2aTexEntry *const *entries, unsigned stages) {
    unsigned a, b;

    for (a = 0; a < stages; a++) {
        const WlNv2aTexEntry *ea = entries[a];

        if (ea == NULL || ea->image == NULL || ea->layout.format != WL_GXC_C8) {
            continue;
        }
        for (b = a + 1u; b < stages; b++) {
            const WlNv2aTexEntry *eb = entries[b];
            bool clash;

            if (eb == NULL || eb->image == NULL || eb->layout.format != WL_GXC_C8) {
                continue;
            }
            if (g.slot[a] == g.slot[b]) {
                clash = ea->layout.tlut_entries != eb->layout.tlut_entries ||
                        memcmp((const uint8_t *)ea->image + ea->layout.tlut_offset,
                               (const uint8_t *)eb->image + eb->layout.tlut_offset,
                               2u * (size_t)ea->layout.tlut_entries) != 0;
            } else {
                clash = g.slot[a] < WL_GX_SHADOW_TLUT_SLOTS &&
                        g.slot[b] < WL_GX_SHADOW_TLUT_SLOTS &&
                        (wl_gx_shadow_tlut_sharing(g.slot[a]) >> g.slot[b] & 1u) != 0;
            }
            if (clash) {
                g.stats.tlut_clashes++;
                wl_fault_note(WL_FAULT_TEXTURE, 5u, g.stats.draws, "two TLUTs in one slot");
                if (log_this(&g.logged_clash)) {
                    WL_LOG_W(TAG,
                             "texverify: TLUT SLOTS draw %u frame %u: stage %u (phys %08x, slot "
                             "%u) and stage %u "
                             "(phys %08x, slot %u) %s",
                             (unsigned)g.stats.draws, (unsigned)g.frame, a, (unsigned)ea->phys,
                             (unsigned)g.slot[a], b, (unsigned)eb->phys, (unsigned)g.slot[b],
                             g.slot[a] == g.slot[b] ? "share one slot with two palettes"
                                                    : "have slots that share texture memory");
                }
                return;
            }
        }
    }
}

// ---- re-conversion ------------------------------------------------------------------------------

// the part of the image an offset is in, and its level (a TLUT's: its entry)
static const char *part_of(const WlNv2aGxLayout *l, size_t at, unsigned *level) {
    size_t base = 0;
    unsigned lv;

    *level = 0;
    if (at < l->image_bytes) {
        for (lv = 0; lv < l->levels; lv++) {
            size_t n =
                gx_level_bytes(l->format, at_least_1(l->width >> lv), at_least_1(l->height >> lv));

            if (at < base + n) {
                *level = lv;
                return "level";
            }
            base += n;
        }
        return "level";
    }
    base = round32(l->image_bytes);
    if (l->separate_alpha && at >= base && at < base + l->alpha_bytes) {
        for (lv = 0; lv < l->levels; lv++) {
            size_t n =
                gx_level_bytes(WL_GXC_I4, at_least_1(l->width >> lv), at_least_1(l->height >> lv));

            if (at < base + n) {
                *level = lv;
                return "alpha level";
            }
            base += n;
        }
        return "alpha level";
    }
    if (l->format == WL_GXC_C8 && at >= l->tlut_offset) {
        *level = (unsigned)((at - l->tlut_offset) / 2u);
        return "TLUT entry";
    }
    return "pad";
}

// The image and scratch a re-conversion of `e` takes
static size_t recheck_bytes(const WlNv2aTexture *t, const WlNv2aTexEntry *e) {
    return round32(e->layout.total_bytes) + wl_nv2a_texture_scratch_bytes(t, &e->layout);
}

static void recheck(WlNv2aTexCache *cache, WlNv2a *dev, unsigned stage, const WlNv2aTexture *t,
                    const WlNv2aTexEntry *e) {
    WlNv2aGxLayout layout = e->layout;
    size_t image = round32(layout.total_bytes), scratch = wl_nv2a_texture_scratch_bytes(t, &layout),
           first, differ = 0, i;
    const uint8_t *src, *palette = NULL;
    uint8_t *raw, *buffer;
    uint64_t t0 = wl_platform_time_us();
    bool done;

    src = wl_nv2a_phys(dev, t->phys, t->total_bytes);
    if (t->palette_entries != 0) {
        palette = wl_nv2a_phys(dev, t->palette_phys, 4u * t->palette_entries);
    }
    raw = src != NULL && (t->palette_entries == 0 || palette != NULL)
              ? malloc(image + scratch + 31u)
              : NULL;
    if (raw == NULL) {
        g.stats.skipped++;
        return;
    }
    buffer = (uint8_t *)(((uintptr_t)raw + 31u) & ~(uintptr_t)31u);
    memset(buffer, WL_NV2A_TEXVERIFY_FILL, image);
    done = wl_nv2a_texture_convert_cube(t, &layout, cache->cfg.spots, src, palette, buffer,
                                        scratch != 0 ? buffer + image : NULL);
    if (!done) {
        free(raw);
        g.stats.skipped++;
        return;
    }
    g.stats.samples++;
    g.stats.sample_kb += (uint32_t)((e->layout.total_bytes + 1023u) >> 10);
    g.frame_bytes += e->layout.total_bytes;
    if (memcmp(buffer, e->image, e->layout.total_bytes) != 0 || layout.spot != e->layout.spot) {
        const uint8_t *have = e->image;
        int8_t changed[3];
        unsigned level;
        const char *part;

        for (first = 0; first < e->layout.total_bytes && buffer[first] == have[first]; first++) {
        }
        for (i = first; i < e->layout.total_bytes; i++) {
            differ += buffer[i] != have[i];
        }
        wl_nv2a_texcache_guest_changed(cache, dev, t, e, changed);
        g.stats.mismatches++;
        wl_fault_note(WL_FAULT_TEXTURE, 6u, g.stats.draws, "a texture unlike its re-conversion");
        if (changed[0] > 0 || changed[1] > 0 || changed[2] > 0) {
            g.stats.stale_hits++;
        } else if (changed[0] < 0 && changed[2] < 0) {
            g.stats.unknown_change++;
        }
        part = first < e->layout.total_bytes ? part_of(&e->layout, first, &level) : "spot face";
        if (first >= e->layout.total_bytes) {
            level = layout.spot;
        }
        if (log_this(&g.logged_mismatch)) {
            WL_LOG_W(TAG,
                     "texverify: MISMATCH frame %u draw %u stage %u: phys %08x format %08x guest "
                     "%ux%u %u levels -> "
                     "GX %s %ux%u %u levels from %u%s, image %p serial %u: first at +%u (%s %u: "
                     "%02x, made again "
                     "%02x), %u of %u bytes differ; guest changed since the cache looked: texels "
                     "%s, palette %s, "
                     "watch %s",
                     (unsigned)g.frame, (unsigned)g.stats.draws, stage, (unsigned)t->phys,
                     (unsigned)t->format_word, (unsigned)t->width, (unsigned)t->height,
                     (unsigned)t->levels, format_name(e->layout.format), (unsigned)e->layout.width,
                     (unsigned)e->layout.height, (unsigned)e->layout.levels,
                     (unsigned)e->layout.first_level, e->reduced ? " (kept smaller)" : "", e->image,
                     (unsigned)e->serial, (unsigned)first, part, level,
                     first < e->layout.total_bytes ? have[first] : 0u,
                     first < e->layout.total_bytes ? buffer[first] : 0u, (unsigned)differ,
                     (unsigned)e->layout.total_bytes, changed_name(changed[0]),
                     t->palette_entries != 0 ? changed_name(changed[1]) : "none",
                     changed_name(changed[2]));
        }
    }
    free(raw);
    g.stats.sample_us += wl_platform_time_us() - t0;
}

void wl_nv2a_texverify_bind(WlNv2aTexCache *cache, WlNv2a *dev, unsigned stage,
                            const WlNv2aTexture *t, const WlNv2aTexEntry *e, uint32_t tlut_slot) {
    unsigned index;
    size_t need;

    if (g.mode == WL_NV2A_TEXVERIFY_OFF || e == NULL) {
        return;
    }
    if (stage < STAGES) {
        g.slot[stage] = tlut_slot;
    }
    if (!is_entry(cache, e) || e->image == NULL) {
        g.stats.standins++;
        return;
    }
    g.stats.binds_by_format[e->layout.format < WL_GXC_FORMAT_COUNT ? e->layout.format : 0]++;
    index = (unsigned)(e - cache->entries);
    if (e->layout.format == WL_GXC_C8 && g.tlut_frame[index] != g.frame) {
        g.tlut_frame[index] = g.frame;
        tlut_check(cache, dev, t, e, stage);
    }
    if (wl_nv2a_capture_active(dev) || wl_nv2a_capture_running(dev)) {
        return; // (a capture sees every read: none of the checks')
    }
    need = recheck_bytes(t, e);
    if (g.mode == WL_NV2A_TEXVERIFY_ARMED) {
        if (g.verified_frame[index] == g.frame || need > WL_NV2A_TEXVERIFY_ARMED_BYTES ||
            g.frame_bytes + e->layout.total_bytes > WL_NV2A_TEXVERIFY_ARMED_FRAME) {
            return;
        }
        g.verified_frame[index] = g.frame;
        recheck(cache, dev, stage, t, e);
        return;
    }
    if (!g.due || need > WL_NV2A_TEXVERIFY_SAMPLE_BYTES) {
        return;
    }
    if (g.skip != 0) {
        g.skip--;
        return;
    }
    g.due = false;
    g.pick = g.pick * 1664525u + 1013904223u;
    g.skip = g.pick >>
             28; // (0..15 eligible binds passed over before the next: not always a frame's first)
    recheck(cache, dev, stage, t, e);
}

void wl_nv2a_texverify_draw(const WlNv2aTexEntry *const *entries, unsigned stages) {
    if (g.mode == WL_NV2A_TEXVERIFY_OFF) {
        return;
    }
    g.stats.draws++;
    if (stages > STAGES) {
        stages = STAGES;
    }
    if (g.pending_count != 0) {
        tmem_check(entries, stages);
    }
    tlut_slots_check(entries, stages);
}

// ---- the summary --------------------------------------------------------------------------------

void wl_nv2a_texverify_summary(const WlNv2aTexCache *cache) {
    const WlNv2aTexVerifyStats *s = &g.stats, *m = &g.mark;
    const WlNv2aTexCacheStats *c = &cache->stats;
    uint64_t now = wl_platform_time_us();
    uint32_t inv = invalidates(), samples = s->samples - m->samples;
    char formats[160];
    size_t at = 0;
    unsigned f;

    formats[0] = '\0';
    for (f = 0; f < WL_GXC_FORMAT_COUNT; f++) {
        uint32_t n = s->binds_by_format[f] - m->binds_by_format[f];

        if (n != 0 && at < sizeof formats) {
            int w = snprintf(formats + at, sizeof formats - at, "%s%s %u", at != 0 ? ", " : "",
                             format_name(f), (unsigned)n);
            at += w > 0 ? (size_t)w : 0u;
        }
    }
    WL_LOG_I(TAG,
             "textures, %u ms: %u frames, %u draws; bound %s (other images %u); made %u, made "
             "again %u, hits %u, "
             "checks %u, made again while drawn %u; texture cache invalidated %u",
             (unsigned)(g.since_us != 0 ? (now - g.since_us) / 1000u : 0u),
             (unsigned)(s->frames - m->frames), (unsigned)(s->draws - m->draws),
             at != 0 ? formats : "none", (unsigned)(s->standins - m->standins),
             (unsigned)(c->converted - g.cache_mark.converted),
             (unsigned)(c->reconverted - g.cache_mark.reconverted),
             (unsigned)(c->hits - g.cache_mark.hits), (unsigned)(c->checks - g.cache_mark.checks),
             (unsigned)(c->remade_in_use - g.cache_mark.remade_in_use),
             (unsigned)(inv - g.cache_mark.invalidates));
    WL_LOG_I(TAG,
             "texture checks: re-converted %u (%u KB, %u us), skipped %u, mismatches %u (stale "
             "hits %u, change "
             "unknown %u); stale TMEM draws %u (images written %u, lost %u); TLUTs %u checked, %u "
             "differ, %u bad, "
             "%u short, slot clashes %u; layouts %u checked, %u bad",
             (unsigned)samples, (unsigned)(s->sample_kb - m->sample_kb),
             (unsigned)(s->sample_us - m->sample_us), (unsigned)(s->skipped - m->skipped),
             (unsigned)(s->mismatches - m->mismatches), (unsigned)(s->stale_hits - m->stale_hits),
             (unsigned)(s->unknown_change - m->unknown_change),
             (unsigned)(s->tmem_stale - m->tmem_stale), (unsigned)(s->written - m->written),
             (unsigned)(s->pending_lost - m->pending_lost),
             (unsigned)(s->tlut_checks - m->tlut_checks),
             (unsigned)(s->tlut_mismatches - m->tlut_mismatches),
             (unsigned)(s->tlut_faults - m->tlut_faults), (unsigned)(s->tlut_short - m->tlut_short),
             (unsigned)(s->tlut_clashes - m->tlut_clashes), (unsigned)(s->layouts - m->layouts),
             (unsigned)(s->layout_faults - m->layout_faults));
    g.mark = g.stats;
    g.cache_mark.converted = c->converted;
    g.cache_mark.reconverted = c->reconverted;
    g.cache_mark.hits = c->hits;
    g.cache_mark.checks = c->checks;
    g.cache_mark.remade_in_use = c->remade_in_use;
    g.cache_mark.invalidates = inv;
    g.since_us = now;
}

void wl_nv2a_texverify_window_end(const WlNv2aTexCache *cache) {
    if (g.mode != WL_NV2A_TEXVERIFY_OFF && g.stats.frames != g.mark.frames) {
        wl_nv2a_texverify_summary(cache);
    }
}

void wl_nv2a_texverify_frame(const WlNv2aTexCache *cache) {
    uint64_t now;

    if (g.mode == WL_NV2A_TEXVERIFY_OFF) {
        return;
    }
    g.stats.frames++;
    g.frame++;
    g.frame_bytes = 0;
    if (g.mode == WL_NV2A_TEXVERIFY_SAMPLED && g.frame % WL_NV2A_TEXVERIFY_EVERY == 0) {
        g.due = true;
    }
    now = wl_platform_time_us();
    if (g.since_us == 0) {
        g.since_us = now;
        g.cache_mark.invalidates = invalidates();
        g.cache_mark.converted = cache->stats.converted;
        g.cache_mark.reconverted = cache->stats.reconverted;
        g.cache_mark.hits = cache->stats.hits;
        g.cache_mark.checks = cache->stats.checks;
        g.cache_mark.remade_in_use = cache->stats.remade_in_use;
    } else if (now - g.since_us >= WL_NV2A_TEXVERIFY_SUMMARY_US) {
        wl_nv2a_texverify_summary(cache);
    }
}
