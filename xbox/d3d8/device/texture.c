// SPDX-License-Identifier: MIT
// xbox/d3d8/device: textures. A texture's resource header (WlD3d8Image: its Data, Format and Size words) read as
// the NV2A reads it (XDK 3911 D3D8Types.h D3DFORMAT_*: the dimension in bits 4..7, the format in 8..15, the mip
// levels in 16..19, log2 width and height in 20..23 and 24..27, a cube map's bit 2; a linear format's Size:
// width - 1, height - 1 and pitch / 64 - 1), converted by xbox/gpu/xbox_tex.h (swizzled and linear texels, DXT1
// to CMPR, DXT3/5 to CMPR and an I4 of their alpha, P8 to C8 with an RGB5A3 palette), every mip level, and kept:
// keyed by the header's address, checked at every draw that uses it (through the write watch where the guest is
// paged; else against a hash of its bytes and palette at its first use in each frame, and at every draw for a while
// after they changed) and after an invalidate of its memory, made again when they changed.
#include <stdlib.h>
#include <string.h>

#include "wl/platform/gx_shadow.h"
#include "xbox/d3d8/device/d3d8_internal.h"
#include "xbox/gpu/xbox_tex.h"

// a format field's Xbox format and layout, false for one the device does not draw
static bool format_of(uint32_t f, WlXboxFormat *fmt, bool *swizzled, bool *x1) {
    *x1 = false;
    *swizzled = true;
    switch (f) {
    case 0x00: *fmt = WL_XBOX_L8; return true;
    case 0x01: *fmt = WL_XBOX_AL8; return true;
    case 0x02: *fmt = WL_XBOX_A1R5G5B5; return true;
    case 0x03: *fmt = WL_XBOX_A1R5G5B5; *x1 = true; return true; // X1R5G5B5
    case 0x04: *fmt = WL_XBOX_A4R4G4B4; return true;
    case 0x05: *fmt = WL_XBOX_R5G6B5; return true;
    case 0x06: *fmt = WL_XBOX_A8R8G8B8; return true;
    case 0x07: *fmt = WL_XBOX_X8R8G8B8; return true;
    case 0x0B: *fmt = WL_XBOX_P8; return true;
    case 0x0C: *fmt = WL_XBOX_DXT1; *swizzled = false; return true;
    case 0x0E: *fmt = WL_XBOX_DXT3; *swizzled = false; return true;
    case 0x0F: *fmt = WL_XBOX_DXT5; *swizzled = false; return true;
    case 0x19: *fmt = WL_XBOX_A8; return true;
    case 0x1A: *fmt = WL_XBOX_A8L8; return true;
    default: break;
    }
    *swizzled = false;
    switch (f) {
    case 0x10: *fmt = WL_XBOX_A1R5G5B5; return true;
    case 0x11: *fmt = WL_XBOX_R5G6B5; return true;
    case 0x12: *fmt = WL_XBOX_A8R8G8B8; return true;
    case 0x13: *fmt = WL_XBOX_L8; return true;
    case 0x1B: *fmt = WL_XBOX_AL8; return true;
    case 0x1C: *fmt = WL_XBOX_A1R5G5B5; *x1 = true; return true; // LIN_X1R5G5B5
    case 0x1D: *fmt = WL_XBOX_A4R4G4B4; return true;
    case 0x1E: *fmt = WL_XBOX_X8R8G8B8; return true;
    case 0x1F: *fmt = WL_XBOX_A8; return true;
    case 0x20: *fmt = WL_XBOX_A8L8; return true;
    default: return false;
    }
}

static bool is_dxt(WlXboxFormat f) {
    return f == WL_XBOX_DXT1 || f == WL_XBOX_DXT3 || f == WL_XBOX_DXT5;
}

static uint32_t hash(const uint8_t *p, uint32_t n) {
    uint32_t h = 2166136261u, i, w;

    for (i = 0; i + 4u <= n; i += 4u) {
        memcpy(&w, p + i, 4);
        h = (h ^ w) * 16777619u;
    }
    for (; i < n; i++) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

// (its copies retired until GX is past the frame that last drew from them, or the draws sent so far: memory.c)
static void entry_free(WlD3d8Device *dev, D3d8Texture *t) {
    if (t->recheck_until != 0) {
        // (one made again before, given back for room: its next copy is kept from its copies' addresses too)
        d3d8_mem_old_copy(dev, t->image, t->data_va);
        d3d8_mem_old_copy(dev, t->alpha_image, t->data_va);
        d3d8_mem_old_copy(dev, t->tlut_entries, t->data_va);
    }
    d3d8_mem_retire(dev, t->image, t->gx_frame);
    d3d8_mem_retire(dev, t->alpha_image, t->gx_frame);
    d3d8_mem_retire(dev, t->tlut_entries, t->gx_frame);
    memset(t, 0, sizeof *t);
}

// texbind: the key of t's palette (WlGxTlut.key: gx_shadow.h wl_gx_shadow_tlut_key_new), another texture's where its
// palette holds the same entries (Halo's bump maps each hold a copy of one palette: their binds then find the TLUT slot
// holding theirs by the key alone), else a new one. A make's, so rare: every texture looked at
uint32_t d3d8_palette_key(WlD3d8Device *dev, const D3d8Texture *t) {
    uint32_t i, bytes = (uint32_t)t->tlut.count * 2u;

    for (i = 0; i < D3D8_TEX_CACHE && t->tlut_entries != NULL; i++) {
        const D3d8Texture *o = &dev->cache[i];

        if (o != t && o->valid && o->tlut.key != 0u && o->tlut_entries != NULL && o->tlut.count == t->tlut.count &&
            o->tlut.format == t->tlut.format && memcmp(o->tlut_entries, t->tlut_entries, bytes) == 0) {
            return o->tlut.key;
        }
    }
    return wl_gx_shadow_tlut_key_new();
}

// The switch d3d8texmemold (wl_d3d8_set_texmem_old, every device's): each header's texture a copy of its own, as before
static bool g_texmem_old;
void wl_d3d8_set_texmem_old(bool on) {
    g_texmem_old = on;
}

// The texture drawn longest ago given back for room (memory.c d3d8_mem_get; its copies retired until GX is past them):
// first those this frame has not drawn, then those of its earlier draws, never one the draw being made uses
bool d3d8_textures_evict(WlD3d8Device *dev) {
    D3d8Texture *victim = NULL;
    unsigned i;

    for (i = 0; i < D3D8_TEX_CACHE; i++) {
        D3d8Texture *c = &dev->cache[i];

        if (c->image == NULL && c->alpha_image == NULL && c->tlut_entries == NULL) {
            continue;
        }
        if (c->used_draw == dev->draw) {
            continue;
        }
        if (victim == NULL || c->used_draw < victim->used_draw) {
            victim = c;
        }
    }
    if (victim == NULL) {
        return false;
    }
    dev->dstats.textures_evicted++;
    if (victim->used_frame == dev->frame) {
        if (dev->memory.evicted_live++ == 0) {
            WL_LOG_W(D3D8_TAG, "memory: a frame's textures do not all fit (%u KB given out, the largest piece free %u KB):"
                     " ones it drew given back; logged once", (unsigned)(dev->memory.arena.used >> 10),
                     (unsigned)(d3d8_arena_largest(&dev->memory.arena) >> 10));
        }
    }
    entry_free(dev, victim);
    return true;
}

// The switch d3d8evictroomold (wl_d3d8_set_evictroom_old): textures given back for room the least recently used first
// alone, as before. Given back in that order, each leaves a hole where it was: with pieces of many sizes the arena's
// free bytes come apart, and an ask for a large piece gave back texture after texture, the frame's own among them
// (JSRF's intro: 6181 KB of 17 MB given out and no free piece of 1952 KB, 13,236 textures given back and made again
// in 2,400 frames). So the pieces given back are those around one place that make the piece asked for at the least
// cost: a piece free or GX's until it is past it costs nothing, a texture its kilobytes, one the frame has drawn more
// than any it has not (2^24 more), and one the draw being made uses, or any other piece (a target, the park,
// scratch, the vertex arrays'), cannot go.
static bool g_evictroom_old;
void wl_d3d8_set_evictroom_old(bool on) {
    if (on && !g_evictroom_old) {
        WL_LOG_I(D3D8_TAG, "textures given back for room the least recently used first, as before (d3d8evictroomold)");
    }
    g_evictroom_old = on;
}

enum { ROOM_FIXED = 0xFFFFFFFFu, ROOM_LIVE = 1u << 24 };

bool d3d8_textures_evict_room(WlD3d8Device *dev, uint32_t bytes) {
    // (each piece's cost and texture: the device's alone, as its arena is; made at each ask that found no room)
    static uint32_t cost[D3D8_ARENA_BLOCKS];
    static uint16_t owner[D3D8_ARENA_BLOCKS];
    const D3d8Arena *a = &dev->memory.arena;
    const D3d8Memory *m = &dev->memory;
    uint32_t n = (bytes + (D3D8_MEM_ALIGN - 1u)) & ~(uint32_t)(D3D8_MEM_ALIGN - 1u), i, j, k;
    uint64_t best = UINT64_MAX;
    uint32_t bi = 0, bj = 0, gone = 0;

    if (g_evictroom_old || a->base == NULL || bytes == 0 || n < bytes || n > a->bytes || a->count > D3D8_ARENA_BLOCKS) {
        return false;
    }
    for (i = 0; i < a->count; i++) {
        cost[i] = ROOM_FIXED;
        owner[i] = 0xFFFFu;
    }
    for (k = 0; k < m->retired_count; k++) {
        i = d3d8_arena_piece(a, m->retired[(m->retired_head + k) % D3D8_RETIRE_CAP].p);
        if (i < a->count) {
            cost[i] = 0; // (given back once GX is past it: the ask waits for that first)
        }
    }
    for (k = 0; k < D3D8_TEX_CACHE; k++) {
        const D3d8Texture *c = &dev->cache[k];
        const void *pieces[3] = {c->image, c->alpha_image, c->tlut_entries};
        unsigned q;

        if (c->used_draw == dev->draw) {
            continue;
        }
        for (q = 0; q < 3u; q++) {
            i = d3d8_arena_piece(a, pieces[q]);
            if (i < a->count) {
                cost[i] = (a->blocks[i].bytes >> 10) + 1u + (c->used_frame == dev->frame ? ROOM_LIVE : 0u);
                owner[i] = (uint16_t)k;
            }
        }
    }
    // the free piece from the gap before piece i to the gap after piece j - 1: its pieces i..j-1 given back
    for (i = 0; i <= a->count; i++) {
        uint64_t sum = 0;
        uint32_t start = d3d8_arena_gap_start(a, i);

        for (j = i; j <= a->count; j++) {
            if (d3d8_arena_gap_end(a, j) - start >= n) {
                if (sum < best) {
                    best = sum;
                    bi = i;
                    bj = j;
                }
                break;
            }
            if (j == a->count || cost[j] == ROOM_FIXED || sum + cost[j] >= best) {
                break;
            }
            sum += cost[j];
        }
    }
    if (best == UINT64_MAX || best == 0) {
        return false; // (none, or only pieces GX has yet to pass: the least recently used then)
    }
    for (i = bi; i < bj; i++) {
        D3d8Texture *c;

        if (owner[i] == 0xFFFFu) {
            continue;
        }
        c = &dev->cache[owner[i]];
        if (c->image == NULL && c->alpha_image == NULL && c->tlut_entries == NULL) {
            continue; // (given back with another of its pieces)
        }
        dev->dstats.textures_evicted++;
        dev->dstats.textures_evicted_room++;
        if (c->used_frame == dev->frame && dev->memory.evicted_live++ == 0) {
            WL_LOG_W(D3D8_TAG, "memory: a frame's textures do not all fit (%u KB given out, the largest piece free %u KB):"
                     " ones it drew given back; logged once", (unsigned)(dev->memory.arena.used >> 10),
                     (unsigned)(d3d8_arena_largest(&dev->memory.arena) >> 10));
        }
        entry_free(dev, c);
        gone++;
    }
    return gone != 0;
}

void d3d8_textures_clear(WlD3d8Device *dev) {
    unsigned i;

    (void)d3d8_sync(dev, WL_D3D8_WAIT_TEXTURE);
    for (i = 0; i < D3D8_TEX_CACHE; i++) {
        entry_free(dev, &dev->cache[i]);
    }
}

void d3d8_textures_forget(WlD3d8Device *dev, uint32_t key) {
    unsigned i;

    for (i = 0; i < D3D8_TEX_CACHE; i++) {
        if (dev->cache[i].key == key && dev->cache[i].data_va != 0) {
            if (!d3d8_retiring(dev)) {
                (void)d3d8_sync(dev, WL_D3D8_WAIT_TEXTURE); // (the way before the retire: GX done with the copies before they go)
            }
            entry_free(dev, &dev->cache[i]);
            // (the next texture made may be given the freed copy's memory: GX's texture cache and the maps'
            // shadow must not take it for this one, as when an entry is made again below)
            wl_gx_direct_texture_invalidate();
        }
    }
}

void d3d8_textures_invalidate(WlD3d8Device *dev, uint32_t va, uint32_t bytes) {
    unsigned i;

    for (i = 0; i < D3D8_TEX_CACHE; i++) {
        D3d8Texture *t = &dev->cache[i];
        uint32_t pal = t->palette_size * 4u;

        if (t->data_va == 0) {
            continue;
        }
        if ((va < t->data_va + t->data_bytes && t->data_va < va + bytes) ||
            (pal != 0 && va < t->palette_va + pal && t->palette_va < va + bytes)) {
            t->dirty = true;
        }
    }
}

// A texture whose bytes may change between two uses in one frame (Halo's font cache writes its glyphs with the
// processor, no Lock, as each string is drawn; a texture is used again in the frame by the next string) is checked
// at each draw that uses it: through the write watch where there is one, which says whether its pages were stored to
// without reading them; without one (the host without a frame limit) by its hash, at its first use in each frame and,
// for D3D8_TEX_RECHECK_FRAMES frames after its bytes were found changed, at every draw.
enum { D3D8_TEX_RECHECK_FRAMES = 120 };

// The watch armed over t's bytes and palette: its stamp, 0 when there is none
static uint32_t watch_arm(WlD3d8Device *dev, const D3d8Texture *t) {
    const WlD3d8Memory *m = &dev->cfg.mem;
    uint32_t stamp;

    if (m->watch == NULL || m->written == NULL || t->data_bytes == 0) {
        return 0;
    }
    stamp = m->watch(m->ctx, t->data_va, t->data_bytes);
    if (stamp != 0 && t->palette_size != 0 && m->watch(m->ctx, t->palette_va, t->palette_size * 4u) == 0) {
        stamp = 0; // (the palette's stores cannot be seen: hashed)
    }
    return stamp;
}

// Whether t's bytes are read and hashed at this use (its header the same as when it was made)
static bool needs_check(WlD3d8Device *dev, D3d8Texture *t) {
    if (t->dirty) {
        return true; // (an invalidate of its memory: Lock, a copy into it)
    }
    if (t->used_draw == dev->draw) {
        return false; // (looked at in this draw already: another stage's)
    }
    if (t->stamp != 0) {
        D3d8WatchKept acc;

        dev->dstats.textures_watched++;
        if (d3d8_watch_kept(dev, &t->kept)) {
            return false; // (watchask: its "not written" kept while the watch's generation stays for its pages)
        }
        acc = d3d8_watch_first(dev);
        if (d3d8_watch_ask(dev, t->data_va, t->data_bytes, t->stamp, &acc) ||
            (t->palette_size != 0 && d3d8_watch_ask(dev, t->palette_va, t->palette_size * 4u, t->stamp, &acc))) {
            return true;
        }
        d3d8_watch_keep(&t->kept, acc);
        return false;
    }
    return t->checked_frame != dev->frame || (int32_t)(t->recheck_until - dev->frame) > 0;
}

// The header's texture made for GX into t (its fields set; false: not drawn, counted)
static bool make(WlD3d8Device *dev, const WlD3d8Image *im, D3d8Texture *t, const uint8_t *src) {
    uint32_t format = im->format, f = (format >> 8) & 0xFFu, levels = (format >> 16) & 0xFu, i;
    uint32_t w, h, pitch = 0, lw, lh, off = 0, goff = 0, aoff = 0;
    WlXboxFormat fmt;
    WlGxcFormat gxf;
    bool swizzled, x1;
    size_t gx_bytes, a_bytes = 0;
    uint8_t *img, *aimg = NULL, *scratch = NULL;
    WlGxTexDesc desc;

    if (!format_of(f, &fmt, &swizzled, &x1)) {
        d3d8_unsupported(dev, D3D8_UNS_TEXTURE_FORMAT, f);
        return false;
    }
    if ((format & 4u) != 0 || ((format >> 4) & 0xFu) == 3u) {
        // (a cube map or a volume: texture_cube.c's, its bytes hashed here as a 2D texture's)
        const uint8_t *p, *pal;

        if (!d3d8_texture_make_3d(dev, im, t, fmt, swizzled, x1)) {
            return false;
        }
        p = d3d8_guest(dev, im->data_va, t->data_bytes);
        pal = t->palette_size != 0 ? d3d8_guest(dev, im->palette_va, t->palette_size * 4u) : NULL;
        t->data_hash = p != NULL ? hash(p, t->data_bytes) : 0;
        t->palette_hash = pal != NULL ? hash(pal, t->palette_size * 4u) : 0;
        return true;
    }
    if (swizzled || is_dxt(fmt)) {
        w = 1u << ((format >> 20) & 0xFu);
        h = 1u << ((format >> 24) & 0xFu);
        levels = levels == 0 ? 1u : levels;
    } else {
        w = (im->size & 0xFFFu) + 1u;
        h = ((im->size >> 12) & 0xFFFu) + 1u;
        pitch = ((im->size >> 24) + 1u) * 64u;
        levels = 1;
    }
    for (i = 1; i < levels; i++) {
        // (GX's levels: down to 1 x 1, at most 11)
        if ((w >> i) == 0 && (h >> i) == 0) {
            levels = i;
            break;
        }
    }
    levels = levels > 11u ? 11u : levels;
    gxf = wl_xbox_gx_format(fmt);
    t->data_bytes = 0;
    for (i = 0, lw = w, lh = h; i < levels; i++) {
        t->data_bytes += (uint32_t)wl_xbox_level_bytes(fmt, lw, lh, pitch);
        lw = lw > 1u ? lw / 2u : 1u;
        lh = lh > 1u ? lh / 2u : 1u;
    }
    if (src == NULL) {
        src = d3d8_guest(dev, im->data_va, t->data_bytes);
    }
    if (src == NULL || t->data_bytes == 0) {
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, im->data_va);
        return false;
    }
    t->data_hash = hash(src, t->data_bytes);
    // GX's largest is 1024 a side: a bigger texture's largest levels are left out while it has smaller ones
    // (xbox/gpu's nv2a_texture.c does the same); one with none is not drawn
    while ((w > 1024u || h > 1024u) && levels > 1u) {
        off += (uint32_t)wl_xbox_level_bytes(fmt, w, h, pitch);
        w = w > 1u ? w / 2u : 1u;
        h = h > 1u ? h / 2u : 1u;
        levels--;
    }
    if (w > 1024u || h > 1024u) {
        d3d8_unsupported(dev, D3D8_UNS_TEXTURE_KIND, w << 16 | h);
        return false;
    }
    gx_bytes = wl_gx_tex_bytes_mips((WlGxTexFormat)gxf, w, h, levels);
    img = d3d8_mem_get(dev, gx_bytes, false);
    if (fmt == WL_XBOX_DXT3 || fmt == WL_XBOX_DXT5) {
        a_bytes = wl_gx_tex_bytes_mips(WL_GX_TEX_I4, w, h, levels);
        aimg = img != NULL ? d3d8_mem_get(dev, a_bytes, false) : NULL;
    }
    if (x1 && img != NULL) {
        scratch = d3d8_mem_get(dev, t->data_bytes, true);
    }
    if (img == NULL || (a_bytes != 0 && aimg == NULL) || (x1 && scratch == NULL)) {
        d3d8_mem_put(dev, img);
        d3d8_mem_put(dev, aimg);
        d3d8_mem_put(dev, scratch);
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, (uint32_t)gx_bytes);
        return false;
    }
    if (x1) {
        // X1R5G5B5: the unused bit read as opaque
        for (i = 0; i + 1u < t->data_bytes; i += 2u) {
            scratch[i] = src[i];
            scratch[i + 1u] = (uint8_t)(src[i + 1u] | 0x80u);
        }
        src = scratch;
    }
    for (i = 0, lw = w, lh = h; i < levels; i++) {
        size_t in = wl_xbox_level_bytes(fmt, lw, lh, pitch), out = wl_gx_tex_bytes((WlGxTexFormat)gxf, lw, lh), done;

        if (is_dxt(fmt)) {
            done = wl_xbox_dxt_to_cmpr(fmt, src + off, in, lw, lh, img + goff, out);
            if (aimg != NULL) {
                size_t aout = wl_gx_tex_bytes(WL_GX_TEX_I4, lw, lh);

                (void)wl_xbox_dxt_alpha_i4(fmt, src + off, in, lw, lh, aimg + aoff, aout);
                aoff += (uint32_t)aout;
            }
        } else {
            done = wl_xbox_to_gx(fmt, swizzled, pitch, src + off, in, lw, lh, img + goff, out);
        }
        if (done == 0) {
            memset(img + goff, 0, out);
            d3d8_unsupported(dev, D3D8_UNS_TEXTURE_FORMAT, 0x10000u | f); // (a level the conversion refused: black)
        }
        off += (uint32_t)in;
        goff += (uint32_t)out;
        lw = lw > 1u ? lw / 2u : 1u;
        lh = lh > 1u ? lh / 2u : 1u;
    }
    d3d8_mem_put(dev, scratch);
    t->palette_hash = 0;
    if (fmt == WL_XBOX_P8) {
        uint32_t count = im->palette_size == 0 || im->palette_size > 256u ? 256u : im->palette_size;
        const uint8_t *pal = d3d8_guest(dev, im->palette_va, count * 4u);

        t->tlut_entries = d3d8_mem_get(dev, count * 2u, false);
        if (pal == NULL || t->tlut_entries == NULL) {
            d3d8_mem_put(dev, img);
            d3d8_mem_put(dev, t->tlut_entries);
            t->tlut_entries = NULL;
            d3d8_unsupported(dev, D3D8_UNS_MEMORY, im->palette_va);
            return false;
        }
        wl_xbox_palette_to_tlut(WL_GXC_TLUT_RGB5A3, pal, count, t->tlut_entries);
        wl_gpu_buffer_commit(t->tlut_entries, count * 2u);
        (void)wl_gx_tlut_init(&t->tlut, t->tlut_entries, WL_GX_TLUT_RGB5A3, (uint16_t)count);
        t->tlut.key = d3d8_palette_key(dev, t); // (texbind: these entries are never written again)
        t->palette_hash = hash(pal, count * 4u);
        t->palette_size = count;
    }
    wl_gpu_buffer_commit(img, gx_bytes);
    if (aimg != NULL) {
        wl_gpu_buffer_commit(aimg, a_bytes);
    }
    t->image = img;
    t->alpha_image = aimg;
    t->has_alpha_map = aimg != NULL;
    t->width = (uint16_t)w;
    t->height = (uint16_t)h;
    t->levels = (uint8_t)levels;
    t->gx_format = (uint8_t)gxf;
    t->linear = !swizzled && !is_dxt(fmt);
    t->pow2 = (w & (w - 1u)) == 0 && (h & (h - 1u)) == 0;
    t->contents = fmt == WL_XBOX_L8 ? WL_XBOX_PSH_TEXTURE_COLOR
                  : fmt == WL_XBOX_A8 ? WL_XBOX_PSH_TEXTURE_ALPHA
                                      : WL_XBOX_PSH_TEXTURE_ALL;
    memset(&desc, 0, sizeof desc);
    desc.image = img;
    desc.width = (uint16_t)w;
    desc.height = (uint16_t)h;
    desc.format = (uint8_t)gxf;
    desc.mips = (uint8_t)levels;
    if (wl_gx_tex_init_ex(&t->obj, &desc) != WL_OK) {
        d3d8_unsupported(dev, D3D8_UNS_TEXTURE_KIND, format);
        return false;
    }
    if (aimg != NULL) {
        desc.image = aimg;
        desc.format = WL_GX_TEX_I4;
        (void)wl_gx_tex_init_ex(&t->alpha_obj, &desc);
    }
    dev->dstats.textures_made++;
    return true;
}

// The bucket of two hints of a key (psh3: the entry it was last found in first, the one before second)
static uint16_t *hint_bucket(WlD3d8Device *dev, uint32_t key) {
    return dev->tex_hint2[(key ^ (key >> 9) ^ (key >> 18)) & (D3D8_TEX_HINTS - 1u)];
}

// the entry `index` the key's now: its bucket's first hint (the first before it its second)
static void hint_note(WlD3d8Device *dev, uint32_t key, uint16_t *hint, uint32_t index) {
    if (dev->psh3_off) {
        *hint = (uint16_t)index;
    } else {
        uint16_t *b = hint_bucket(dev, key);

        if (b[0] != index) {
            b[1] = b[0];
            b[0] = (uint16_t)index;
        }
    }
}

D3d8Texture *d3d8_texture(WlD3d8Device *dev, uint32_t stage) {
    const WlD3d8Image *im = &dev->tex[stage];
    uint32_t key = im->key != 0 ? im->key : im->data_va, i, oldest = 0;
    D3d8Texture *t = NULL, *twin = NULL;
    uint16_t *hint = NULL;
    void *old_image = NULL, *old_alpha = NULL, *old_tlut = NULL;
    uint32_t old_frame = D3D8_USED_NOW;
    bool made;

    if (!dev->tex_bound[stage]) {
        return NULL;
    }
    if ((t = d3d8_target_texture(dev, im)) != NULL) {
        return t; // (a render target's picture: target.c's)
    }
    // (where the key was last found: checked first, the whole cache looked through when it is not there)
    if (dev->psh3_off) {
        hint = &dev->tex_hint[(key ^ (key >> 9)) % D3D8_TEX_CACHE];
        if (dev->cache[*hint].data_va != 0 && dev->cache[*hint].key == key) {
            t = &dev->cache[*hint];
        }
    } else {
        // (two keys of one bucket drawn in turn both found: a font's pages, a model's maps)
        uint16_t *b = hint_bucket(dev, key);
        D3d8Texture *c = &dev->cache[b[0]];

        if (c->data_va != 0 && c->key == key) {
            t = c;
        } else if (c = &dev->cache[b[1]], c->data_va != 0 && c->key == key) {
            t = c;
            b[1] = b[0];
            b[0] = (uint16_t)(t - dev->cache);
        }
    }
    if (t == NULL) {
        dev->dstats.tex_scans++;
    }
    for (i = 0; t == NULL && i < D3D8_TEX_CACHE; i++) {
        D3d8Texture *c = &dev->cache[i];
        const D3d8Texture *o = &dev->cache[oldest];

        if (c->data_va != 0 && c->key == key) {
            t = c;
            break;
        }
        if (twin == NULL && c->valid && !c->dirty && c->data_va == im->data_va && c->format == im->format &&
            c->size == im->size && c->palette_va == im->palette_va && !g_texmem_old) {
            twin = c; // (texmem: another header's copy of the same bytes, format and size)
        }
        // (the entry for a new one: an empty one, else the one drawn longest ago that this draw does not use)
        if (o->data_va != 0 && (c->data_va == 0 || o->used_draw == dev->draw ||
                                (c->used_draw != dev->draw && c->used_draw < o->used_draw))) {
            oldest = i;
        }
    }
    if (t == NULL && twin != NULL) {
        // texmem: two headers of one texture (Halo's d40: two of a 640 x 480 picture's, drawn in turn a frame
        // each) share its copy, now the key's; each had its own, of which the arena held one, so each frame made
        // the one it drew again (1.2 MB converted) and gave the other back for it
        t = twin;
        t->key = key;
        dev->dstats.textures_shared++;
    }
    if (t != NULL) {
        hint_note(dev, key, hint, (uint32_t)(t - dev->cache));
    }
    if (t != NULL && t->valid) {
        bool same = t->data_va == im->data_va && t->format == im->format && t->size == im->size &&
                    t->palette_va == im->palette_va;

        if (same && needs_check(dev, t)) {
            const uint8_t *p, *pal;

            // (the watch armed again before the bytes are read: a store from here on is seen at the next use)
            t->stamp = watch_arm(dev, t);
            t->kept.gen = 0;
            p = d3d8_guest(dev, im->data_va, t->data_bytes);
            pal = t->palette_size != 0 ? d3d8_guest(dev, im->palette_va, t->palette_size * 4u) : NULL;
            dev->dstats.textures_checked++;
            dev->dstats.textures_checked_kb += (t->data_bytes + t->palette_size * 4u) >> 10;
            same = p != NULL && hash(p, t->data_bytes) == t->data_hash &&
                   (t->palette_size == 0 || (pal != NULL && hash(pal, t->palette_size * 4u) == t->palette_hash));
            if (!same && t->used_frame == dev->frame) {
                // (changed after the frame's first use of it: Halo's font cache, a glyph written between two strings)
                dev->dstats.textures_remade_in_frame++;
                if (dev->dstats.textures_remade_in_frame <= 4u || dev->dstats.textures_remade_in_frame % 256u == 0) {
                    // (the first four, then every 256th: whether a change is still seen later in a run)
                    WL_LOG_I(D3D8_TAG, "texture %08X (%ux%u) changed within frame %u, at draw %u: made again (%u so far)",
                             (unsigned)im->data_va, (unsigned)t->width, (unsigned)t->height, (unsigned)dev->frame,
                             (unsigned)dev->stats.draws, (unsigned)dev->dstats.textures_remade_in_frame);
                }
            }
            t->checked_frame = dev->frame;
            t->dirty = false;
        }
        if (same) {
            t->used_frame = dev->frame;
            t->used_draw = dev->draw;
            t->gx_frame = wl_gx_frame_index();
            return t;
        }
    } else if (t != NULL && !t->dirty && t->data_va == im->data_va && t->format == im->format && t->size == im->size &&
               t->palette_va == im->palette_va) {
        // (one that could not be made: not tried again until it changes)
        return NULL;
    }
    if (t == NULL) {
        t = &dev->cache[oldest];
    } else if (t->valid && t->data_va == im->data_va) {
        // The same texture with other bytes (Halo's font cache, its glyphs written as they are first shown): made
        // again into new memory, the old copy retired after (kept until GX is past the draws that read it: memory.c),
        // so that it never comes back at the address it had while those draws are queued, nor at an address one of
        // its copies had in the last frames (memory.c d3d8_mem_old_copy). GX's texture cache is invalidated either
        // way; an emulator's that knows a texture by its address and a sample of its texels (Dolphin's by default)
        // took a copy back at the address of the one two glyphs before for that one ("Re ei e" for "Reveille").
        old_image = t->image;
        old_alpha = t->alpha_image;
        old_tlut = t->tlut_entries;
        old_frame = t->gx_frame;
        t->image = t->alpha_image = t->tlut_entries = NULL;
        dev->dstats.textures_remade++;
    }
    hint_note(dev, key, hint, (uint32_t)(t - dev->cache));
    if (t->data_va != 0) {
        // (the old copy retired, not waited for; the way before the retire: the GPU done with it before it goes)
        if (!d3d8_retiring(dev)) {
            (void)d3d8_sync(dev, WL_D3D8_WAIT_TEXTURE);
        }
        wl_gx_direct_texture_invalidate();
    }
    entry_free(dev, t);
    t->key = key;
    t->data_va = im->data_va;
    t->format = im->format;
    t->size = im->size;
    t->palette_va = im->palette_va;
    t->checked_frame = t->used_frame = dev->frame;
    t->used_draw = dev->draw;
    t->gx_frame = wl_gx_frame_index();
    // (a copy made again: not at an address its earlier copies had, which an emulator would take for theirs: memory.c)
    d3d8_mem_old_copy(dev, old_image, im->data_va);
    d3d8_mem_old_copy(dev, old_alpha, im->data_va);
    d3d8_mem_old_copy(dev, old_tlut, im->data_va);
    dev->memory.again = old_image != NULL || d3d8_mem_had_copies(dev, im->data_va);
    made = make(dev, im, t, NULL);
    dev->memory.again = false;
    d3d8_mem_retire(dev, old_image, old_frame);
    d3d8_mem_retire(dev, old_alpha, old_frame);
    d3d8_mem_retire(dev, old_tlut, old_frame);
    if (!made && old_image != NULL) {
        // (no room beside the old copy: made where it was)
        made = make(dev, im, t, NULL);
    }
    if (!made) {
        // (kept as a failed entry so it is not tried again each draw; its texture reads as none. One that found no
        // room only because GX was behind and its wait failed is tried again at its next use)
        t->valid = false;
        t->dirty = dev->memory.behind;
        return NULL;
    }
    t->valid = true;
    // The watch armed over the bytes just read (the device runs under the guest lock and gives it up nowhere
    // between, so no store came in between); without one, a texture made again (its bytes changed: written as it
    // is drawn) is checked at every use for a while
    t->stamp = watch_arm(dev, t);
    t->kept.gen = 0;
    if (t->stamp != 0 && dev->cfg.mem.converted != NULL) {
        // (its guest pages go first where the guest is paged: read again only if this copy goes or they change)
        dev->cfg.mem.converted(dev->cfg.mem.ctx, t->data_va, t->data_bytes);
    }
    if (old_image != NULL) {
        t->recheck_until = dev->frame + D3D8_TEX_RECHECK_FRAMES;
    }
    return t;
}

static void sampler_of(WlD3d8Device *dev, uint32_t stage, const D3d8Texture *t, WlGxSampler *s) {
    const uint32_t *ts = dev->tss[stage];
    uint32_t mag = ts[WL_D3D8_TSS_MAGFILTER], min = ts[WL_D3D8_TSS_MINFILTER], mip = ts[WL_D3D8_TSS_MIPFILTER];
    uint32_t addr[2] = {ts[WL_D3D8_TSS_ADDRESSU], ts[WL_D3D8_TSS_ADDRESSV]}, k;
    uint8_t wrap[2];
    bool lin = min >= D3D8_TEXF_LINEAR;

    for (k = 0; k < 2; k++) {
        switch (addr[k]) {
        case D3D8_TADDRESS_WRAP: wrap[k] = WL_GX_WRAP_REPEAT; break;
        case D3D8_TADDRESS_MIRROR: wrap[k] = WL_GX_WRAP_MIRROR; break;
        case D3D8_TADDRESS_CLAMP: case D3D8_TADDRESS_CLAMPTOEDGE: wrap[k] = WL_GX_WRAP_CLAMP; break;
        default:
            d3d8_unsupported(dev, D3D8_UNS_TEXTURE_ADDRESS, addr[k]);
            wrap[k] = WL_GX_WRAP_CLAMP;
            break;
        }
        if (!t->pow2) {
            // (GX repeats and mirrors powers of two only)
            wrap[k] = WL_GX_WRAP_CLAMP;
        }
    }
    memset(s, 0, sizeof *s);
    s->wrap_s = wrap[0];
    s->wrap_t = wrap[1];
    s->mag_filter = mag >= D3D8_TEXF_LINEAR ? WL_GX_FILTER_LINEAR : WL_GX_FILTER_NEAREST;
    if (t->levels <= 1u || mip == D3D8_TEXF_NONE) {
        s->min_filter = lin ? WL_GX_FILTER_LINEAR : WL_GX_FILTER_NEAREST;
    } else if (mip == D3D8_TEXF_POINT) {
        s->min_filter = lin ? WL_GX_FILTER_LINEAR_MIP_NEAREST : WL_GX_FILTER_NEAREST_MIP_NEAREST;
    } else {
        s->min_filter = lin ? WL_GX_FILTER_LINEAR_MIP_LINEAR : WL_GX_FILTER_NEAREST_MIP_LINEAR;
    }
    s->pinned = true;
    s->lod_bias = d3d8_f(ts[WL_D3D8_TSS_MIPMAPLODBIAS]);
    if (!(s->lod_bias == s->lod_bias) || s->lod_bias > 4.0f || s->lod_bias < -4.0f) {
        s->lod_bias = 0.0f;
    }
}

// combine3: the stage's sampler made and, from `known` states (sampler_of counts nothing for them), kept with them and
// the texture's shape
static __attribute__((noinline)) void sampler_make(WlD3d8Device *dev, uint32_t stage, const D3d8Texture *t,
                                                   const uint32_t tss[6], bool known, uint8_t shape, WlGxSampler *s) {
    sampler_of(dev, stage, t, s);
    if (!dev->combine3_off && known && stage < D3D8_STAGES) {
        memcpy(dev->sampler_memo[stage].tss, tss, sizeof dev->sampler_memo[stage].tss);
        dev->sampler_memo[stage].shape = shape;
        memcpy(&dev->sampler_memo[stage].s, s, sizeof *s);
        dev->sampler_memo[stage].valid = true;
    }
}

// combine3: the stage's sampler from its memo where the states and the texture's shape are those it was made from,
// else made (sampler_make)
static inline void sampler_kept(WlD3d8Device *dev, uint32_t stage, const D3d8Texture *t, const uint32_t tss[6],
                                bool known, WlGxSampler *s) {
    uint8_t shape = (uint8_t)((t->pow2 ? 1u : 0u) | (t->levels > 1u ? 2u : 0u));

    if (!dev->combine3_off && known && stage < D3D8_STAGES && dev->sampler_memo[stage].valid &&
        dev->sampler_memo[stage].shape == shape) {
        const uint32_t *m = dev->sampler_memo[stage].tss;

        if (((m[0] ^ tss[0]) | (m[1] ^ tss[1]) | (m[2] ^ tss[2]) | (m[3] ^ tss[3]) | (m[4] ^ tss[4]) |
             (m[5] ^ tss[5])) == 0) {
            memcpy(s, &dev->sampler_memo[stage].s, sizeof *s); // (its padding sampler_of's too)
            return;
        }
    }
    sampler_make(dev, stage, t, tss, known, shape, s);
}

static bool address_known(uint32_t a) {
    return a == D3D8_TADDRESS_WRAP || a == D3D8_TADDRESS_MIRROR || a == D3D8_TADDRESS_CLAMP ||
           a == D3D8_TADDRESS_CLAMPTOEDGE;
}

// The stage's texture states the sampler is made from (sampler_of's), and whether they make one without a count
static bool sampler_states(const WlD3d8Device *dev, uint32_t stage, uint32_t out[6]) {
    const uint32_t *ts = dev->tss[stage];

    out[0] = ts[WL_D3D8_TSS_MAGFILTER];
    out[1] = ts[WL_D3D8_TSS_MINFILTER];
    out[2] = ts[WL_D3D8_TSS_MIPFILTER];
    out[3] = ts[WL_D3D8_TSS_ADDRESSU];
    out[4] = ts[WL_D3D8_TSS_ADDRESSV];
    out[5] = ts[WL_D3D8_TSS_MIPMAPLODBIAS];
    return address_known(out[3]) && address_known(out[4]);
}

// Whether map `map` holds `obj` bound with these states since its last bind here, nothing else having touched it
// (gx_shadow.h wl_gx_shadow_map_generation): a bind of it again would change nothing GX holds. `known`: the states
// make a sampler without a count (sampler_states). texbind: a colour-indexed one's palette `tlut_key` (0: none) in TLUT
// slot `slot` too, the slot still holding it (gx_shadow.h wl_gx_shadow_tlut_holds); the memo's palette and slot read for
// those alone (the object's format tells a colour-indexed one's memo from the others')
static inline __attribute__((always_inline)) bool bind_held(WlD3d8Device *dev, uint32_t map, const WlGxTexObj *obj,
                                                            const uint32_t tss[6], bool known, uint32_t tlut_key,
                                                            uint8_t slot) {
    const D3d8BindMemo *m;
    uint32_t d = 0, i;

    if (!known || dev->combine2_off || map >= 8u) {
        return false;
    }
    m = &dev->bind_memo[map];
    if (!dev->combine3_off && (m->obj.opaque[0] != obj->opaque[0] || m->obj.opaque[3] != obj->opaque[3])) {
        // combine3: another texture (its image's address: the console's object's word 3, the host's word 0), the map's
        // last bind being another texture's in nearly every bind not held (Halo's a30: 783k of 848k)
        return false;
    }
    if (!m->valid || m->gen != wl_gx_shadow_map_generation(map)) {
        return false;
    }
    // (the object's words and description; its own sampler not read: the bind gives the stage's)
    for (i = 0; i < 8u; i++) {
        d |= m->obj.opaque[i] ^ obj->opaque[i];
    }
    for (i = 0; i < 6u; i++) {
        d |= m->tss[i] ^ tss[i];
    }
    d |= (uint32_t)(m->obj.width ^ obj->width) | (uint32_t)(m->obj.height ^ obj->height) |
         (uint32_t)(m->obj.format ^ obj->format) | (uint32_t)(m->obj.mips ^ obj->mips) |
         (uint32_t)(m->obj.tlut ^ obj->tlut);
    if (tlut_key != 0u) {
        d |= (m->tlut_key ^ tlut_key) | (uint32_t)(m->tlut_slot ^ slot);
    }
    return d == 0 && (tlut_key == 0u || wl_gx_shadow_tlut_holds(slot, tlut_key));
}

static inline __attribute__((always_inline)) void bind_note(WlD3d8Device *dev, uint32_t map, const WlGxTexObj *obj,
                                                            const uint32_t tss[6], bool known, uint32_t tlut_key,
                                                            uint8_t slot) {
    if (map < 8u) {
        D3d8BindMemo *m = &dev->bind_memo[map];

        m->valid = known && !dev->combine2_off;
        if (m->valid) {
            m->obj = *obj;
            memcpy(m->tss, tss, sizeof m->tss);
            m->gen = wl_gx_shadow_map_generation(map);
            if (tlut_key != 0u) {
                m->tlut_key = tlut_key;
                m->tlut_slot = slot;
            }
        }
    }
}

// The switch d3d8texbindold (wl_d3d8_set_texbind_old): a colour-indexed texture bound whole at every bind, its
// palette's bytes compared, as before
bool d3d8_texbind_off;

void wl_d3d8_set_texbind_old(bool on) {
    if (on && !d3d8_texbind_off) {
        WL_LOG_I(D3D8_TAG, "colour-indexed textures' binds and their palettes compared as before (d3d8texbindold)");
    }
    d3d8_texbind_off = on;
    wl_gx_direct_texbind_old(on); // (wl/platform's half: the palettes' keys and the objects' compare)
}

// A colour-indexed texture's object for stage `stage`: its palette in TLUT slot `stage`, the stage's sampler
static void c8_object(const D3d8Texture *t, uint32_t stage, const WlGxSampler *s, WlGxTexObj *obj) {
    WlGxTexDesc desc;

    *obj = t->obj;
    memset(&desc, 0, sizeof desc);
    desc.image = t->image;
    desc.width = t->width;
    desc.height = t->height;
    desc.format = t->gx_format;
    desc.mips = t->levels;
    desc.tlut = (uint8_t)stage;
    desc.sampler = *s;
    (void)wl_gx_tex_init_ex(obj, &desc);
}

_Static_assert(sizeof(WlGxSampler) == 3u * sizeof(uint32_t), "a sampler is three words");

// texbind: c8_object's object from the device's memo where it was made for the same palette's key, image, shape, stage
// and sampler: the same words (c8_object reads nothing else; t->obj, read where the make fails, is made from the same;
// a key is its palette's bytes' and may be another texture's, the image and shape tell textures apart), else made and kept
static void c8_object_kept(WlD3d8Device *dev, const D3d8Texture *t, uint32_t stage, const WlGxSampler *s,
                           WlGxTexObj *obj) {
    struct D3d8C8Memo *m = &dev->c8_memo[(t->tlut.key * 4u + stage) & (D3D8_C8_MEMO - 1u)];
    uint32_t a[3], b[3], shape = (uint32_t)t->width | (uint32_t)t->height << 11 | (uint32_t)t->levels << 22;

    memcpy(a, s, sizeof a); // (its padding sampler_of's zeros, as the memo's)
    memcpy(b, &m->s, sizeof b);
    if (m->tlut_key == t->tlut.key && m->image == t->image && m->shape == shape && m->stage == stage &&
        ((a[0] ^ b[0]) | (a[1] ^ b[1]) | (a[2] ^ b[2])) == 0) {
        *obj = m->obj;
        return;
    }
    c8_object(t, stage, s, obj);
    m->tlut_key = t->tlut.key;
    m->image = t->image;
    m->shape = shape;
    m->s = *s;
    m->stage = (uint8_t)stage;
    m->obj = *obj;
}

// A colour-indexed texture's bind: its palette in TLUT slot `stage`
static __attribute__((noinline)) void bind_c8(WlD3d8Device *dev, uint32_t stage, uint32_t map, const D3d8Texture *t) {
    WlGxSampler s;
    WlGxTexObj obj;
    uint32_t tss[6];
    bool known;

    dev->dstats.tb_c8_binds++;
    if (d3d8_texbind_off || t->tlut.key == 0u || stage >= WL_GX_SHADOW_TLUT_SLOTS) {
        // (its entries looked at at every bind, as before)
        sampler_of(dev, stage, t, &s);
        c8_object(t, stage, &s, &obj);
        wl_gx_direct_texture(map, &obj, &s, &t->tlut);
        if (map < 8u) {
            dev->bind_memo[map].valid = false;
        }
        return;
    }
    // texbind: held as the others are while the map holds its object (the memo's the texture's own, its slot and
    // palette beside) and the slot its palette; else its sampler from the stage's memo (sampler_of's same words) and
    // its object from the device's (c8_object_kept)
    known = sampler_states(dev, stage, tss);
    if (bind_held(dev, map, &t->obj, tss, known, t->tlut.key, (uint8_t)stage)) {
        dev->dstats.binds_held++;
        dev->dstats.tb_c8_held++;
        return;
    }
    sampler_kept(dev, stage, t, tss, known, &s);
    c8_object_kept(dev, t, stage, &s, &obj);
    wl_gx_direct_texture(map, &obj, &s, &t->tlut);
    bind_note(dev, map, &t->obj, tss, known, t->tlut.key, (uint8_t)stage);
}

void d3d8_texture_bind(WlD3d8Device *dev, uint32_t stage, uint32_t map, const D3d8Texture *t) {
    WlGxSampler s;
    uint32_t tss[6];
    bool known;

    if (t->gx_format == WL_GX_TEX_C8) {
        bind_c8(dev, stage, map, t);
        return;
    }
    known = sampler_states(dev, stage, tss);
    if (bind_held(dev, map, &t->obj, tss, known, 0u, 0u)) {
        dev->dstats.binds_held++;
        return;
    }
    sampler_kept(dev, stage, t, tss, known, &s);
    wl_gx_direct_texture(map, &t->obj, &s, NULL); // (the object as made: not copied)
    bind_note(dev, map, &t->obj, tss, known, 0u, 0u);
}

void d3d8_texture_bind_alpha(WlD3d8Device *dev, uint32_t stage, uint32_t map, const D3d8Texture *t) {
    WlGxSampler s;
    uint32_t tss[6];
    bool known = sampler_states(dev, stage, tss);

    if (bind_held(dev, map, &t->alpha_obj, tss, known, 0u, 0u)) {
        dev->dstats.binds_held++;
        return;
    }
    sampler_kept(dev, stage, t, tss, known, &s);
    wl_gx_direct_texture(map, &t->alpha_obj, &s, NULL);
    bind_note(dev, map, &t->alpha_obj, tss, known, 0u, 0u);
}
