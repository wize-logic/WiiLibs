// SPDX-License-Identifier: MIT
// GX's texture memory as a cache, for the player (gxfifo_tmem.h). The registers as libogc's gx.c writes them:
// GX_InitTexCacheRegion's word (TMEM address / 32 in bits 0-14, the width and height codes in 15-17 and 18-20: 3 for
// 32K, 4 for 128K, 5 for 512K, bit 21 a preloaded region) goes to BP 0x8C-0x8F / 0xAC-0xAF (the even set) and
// 0x90-0x93 / 0xB0-0xB3 (the odd); GX_InvalidateTexRegion's (BP 0x66: TMEM address / 2K in bits 0-8, a size code in
// 9-12 that is the region's two codes added less two, so 2K << code bytes; GX_InvalidateTexAll sends 0x66001000 and
// 0x66001100: 512K at 0 and at 512K); GX_LoadTlut's (BP 0x64 the memory address / 32, BP 0x65 the TMEM offset / 512
// from 512K in bits 0-9 and the count of 32-byte lines in 10-20, each entry copied 16 times: 16 x the bytes).
#include "xbox/tools/gxfifo_tmem.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE 32u
#define BUCKETS (1u << 18)
#define REGIONS_MAX 64u
#define NIL 0xFFFFFFFFu

typedef struct {
    uint32_t address; // the line's main-memory address (its tag)
    uint32_t region;  // the region it is cached in (index in regions[])
    uint32_t next;    // the bucket's chain
    uint32_t newer, older; // the region's order of use (capacity)
    uint32_t draw;    // the draw that filled it
    bool live;
    uint8_t bytes[LINE];
} Entry;

typedef struct {
    uint32_t base, bytes;
    uint32_t count, newest, oldest;
    uint32_t most; // lines held at most
} Region;

struct WlGxfTmem {
    bool capacity;
    uint32_t tag_mask; // the address bits a tag compares (wl_gxf_tmem_tag_bits)
    uint32_t bucket[BUCKETS];
    Entry *e;
    uint32_t n, cap, free_list;
    Region region[REGIONS_MAX];
    uint32_t regions;
    uint32_t seen; // the pseudo-region of every line as a draw last read it (never invalidated, no capacity)
    uint8_t *copy[8];
    uint32_t copy_cap[8];
    WlGxfTmemStats stats;
};

static uint32_t region_of(WlGxfTmem *t, uint32_t base, uint32_t bytes);

static unsigned map_reg(unsigned map, unsigned k) {
    return (map < 4u ? 0x80u : 0xA0u) + 4u * k + (map & 3u);
}

bool wl_gxf_tmem_region(const WlGxRegs *r, unsigned map, uint32_t out[4]) {
    uint32_t i1, i2;

    if (map >= 8u || !wl_gx_regs_bp_known(r, map_reg(map, 3))) {
        return false;
    }
    i1 = r->bp[map_reg(map, 3)];
    i2 = r->bp[map_reg(map, 4)];
    out[0] = (i1 & 0x7FFFu) << 5;
    out[1] = 512u << (((i1 >> 15) & 7u) + ((i1 >> 18) & 7u));
    out[2] = (i2 & 0x7FFFu) << 5;
    out[3] = (i2 & 0x3F8000u) != 0u ? 512u << (((i2 >> 15) & 7u) + ((i2 >> 18) & 7u)) : 0u;
    return true;
}

WlGxfTmem *wl_gxf_tmem_new(bool capacity) {
    WlGxfTmem *t = calloc(1, sizeof *t);

    if (t == NULL) {
        return NULL;
    }
    t->capacity = capacity;
    t->tag_mask = ~(LINE - 1u);
    memset(t->bucket, 0xFF, sizeof t->bucket);
    t->free_list = NIL;
    t->seen = region_of(t, 0xFFFFF000u, 0);
    return t;
}

void wl_gxf_tmem_free(WlGxfTmem *t) {
    if (t == NULL) {
        return;
    }
    for (unsigned m = 0; m < 8u; m++) {
        free(t->copy[m]);
    }
    free(t->e);
    free(t);
}

void wl_gxf_tmem_tag_bits(WlGxfTmem *t, unsigned bits) {
    if (t != NULL && bits >= 6u && bits < 32u) {
        t->tag_mask = ((1u << bits) - 1u) & ~(LINE - 1u);
    }
}

const WlGxfTmemStats *wl_gxf_tmem_stats(const WlGxfTmem *t) {
    return &t->stats;
}

void wl_gxf_tmem_regions_text(const WlGxfTmem *t, char *buf, size_t size) {
    size_t n = 0;

    if (size == 0u) {
        return;
    }
    buf[0] = '\0';
    for (uint32_t i = 0; i < t->regions && n < size; i++) {
        int w;

        if (i == t->seen) {
            continue;
        }
        w = snprintf(buf + n, size - n, "%s%05x+%uK (%u)", i ? " " : "", (unsigned)t->region[i].base,
                         (unsigned)(t->region[i].bytes >> 10), (unsigned)t->region[i].most);
        n += w > 0 ? (size_t)w : 0u;
    }
}

static uint32_t hash(const WlGxfTmem *t, uint32_t address, uint32_t region) {
    uint32_t h = ((address & t->tag_mask) / LINE) * 2654435761u ^ region * 40503u;
    return (h >> 8) & (BUCKETS - 1u);
}

static uint32_t region_of(WlGxfTmem *t, uint32_t base, uint32_t bytes) {
    uint32_t i;

    for (i = 0; i < t->regions; i++) {
        if (t->region[i].base == base && t->region[i].bytes == bytes) {
            return i;
        }
    }
    if (t->regions == REGIONS_MAX) {
        return 0; // (more kinds of region than any recording sets: the first's)
    }
    t->region[i].base = base;
    t->region[i].bytes = bytes;
    t->region[i].newest = t->region[i].oldest = NIL;
    t->regions++;
    return i;
}

// the region's order of use: k out of it, then in as its newest
static void lru_out(WlGxfTmem *t, uint32_t k) {
    Entry *x = &t->e[k];
    Region *g = &t->region[x->region];

    if (x->newer != NIL) {
        t->e[x->newer].older = x->older;
    } else {
        g->newest = x->older;
    }
    if (x->older != NIL) {
        t->e[x->older].newer = x->newer;
    } else {
        g->oldest = x->newer;
    }
    g->count--;
}

static void lru_in(WlGxfTmem *t, uint32_t k) {
    Entry *x = &t->e[k];
    Region *g = &t->region[x->region];

    x->newer = NIL;
    x->older = g->newest;
    if (g->newest != NIL) {
        t->e[g->newest].newer = k;
    } else {
        g->oldest = k;
    }
    g->newest = k;
    g->count++;
    g->most = g->count > g->most ? g->count : g->most;
}

static void drop(WlGxfTmem *t, uint32_t k) {
    Entry *x = &t->e[k];
    uint32_t *at = &t->bucket[hash(t, x->address, x->region)];

    while (*at != NIL && *at != k) {
        at = &t->e[*at].next;
    }
    if (*at == k) {
        *at = x->next;
    }
    lru_out(t, k);
    x->live = false;
    x->next = t->free_list;
    t->free_list = k;
}

static uint32_t find(const WlGxfTmem *t, uint32_t address, uint32_t region) {
    uint32_t k = t->bucket[hash(t, address, region)];

    while (k != NIL && (((t->e[k].address ^ address) & t->tag_mask) != 0u || t->e[k].region != region)) {
        k = t->e[k].next;
    }
    return k;
}

static uint32_t fill(WlGxfTmem *t, uint32_t address, uint32_t region, uint32_t draw, const uint8_t *bytes) {
    uint32_t k, h;
    Region *g = &t->region[region];

    if (t->capacity && g->bytes != 0u && g->count >= g->bytes / LINE && g->oldest != NIL) {
        drop(t, g->oldest);
        t->stats.lines_evicted++;
    }
    if (t->free_list != NIL) {
        k = t->free_list;
        t->free_list = t->e[k].next;
    } else {
        if (t->n == t->cap) {
            uint32_t cap = t->cap ? t->cap * 2u : 65536u;
            Entry *grown = realloc(t->e, (size_t)cap * sizeof *grown);
            if (grown == NULL) {
                return NIL;
            }
            t->e = grown;
            t->cap = cap;
        }
        k = t->n++;
    }
    h = hash(t, address, region);
    t->e[k].address = address;
    t->e[k].region = region;
    t->e[k].draw = draw;
    t->e[k].live = true;
    memcpy(t->e[k].bytes, bytes, LINE);
    t->e[k].next = t->bucket[h];
    t->bucket[h] = k;
    lru_in(t, k);
    return k;
}

// every line cached in a region overlapping TMEM [lo, hi)
static uint32_t drop_range(WlGxfTmem *t, uint32_t lo, uint32_t hi) {
    uint32_t n = 0;

    for (uint32_t i = 0; i < t->regions; i++) {
        Region *g = &t->region[i];

        if (g->base < hi && lo < g->base + g->bytes) {
            while (g->oldest != NIL) {
                drop(t, g->oldest);
                n++;
            }
        }
    }
    return n;
}

static bool range_holds(const WlGxfTmem *t, uint32_t lo, uint32_t hi) {
    for (uint32_t i = 0; i < t->regions; i++) {
        const Region *g = &t->region[i];
        if (g->count != 0u && g->base < hi && lo < g->base + g->bytes) {
            return true;
        }
    }
    return false;
}

void wl_gxf_tmem_bp(WlGxfTmem *t, const WlGxRegs *r, uint32_t reg, uint32_t value) {
    (void)r;
    if (t == NULL) {
        return;
    }
    if (reg == 0x66u) {
        uint32_t lo = (value & 0x1FFu) << 11, hi = lo + (2048u << ((value >> 9) & 15u));

        t->stats.invalidates++;
        t->stats.lines_invalidated += drop_range(t, lo, hi);
    } else if (reg == 0x65u) {
        uint32_t lo = 0x80000u + (value & 0x3FFu) * 512u, hi = lo + ((value >> 10) & 0x7FFu) * 32u * 16u;

        if (range_holds(t, lo, hi)) {
            t->stats.tlut_into_cache++;
        }
    } else if (reg == 0x63u) {
        t->stats.preloads++;
    }
}

const uint8_t *wl_gxf_tmem_read(WlGxfTmem *t, const WlGxRegs *r, unsigned map, uint32_t draw, uint32_t address,
                                uint32_t bytes, const uint8_t *image, uint32_t *stale, uint32_t *rewritten) {
    uint32_t reg[4], image0, w, h, format, at = 0, level = 0, n_stale = 0, n_rewritten = 0;
    bool mip, rgba8;
    uint8_t *copy = NULL;

    if (stale != NULL) {
        *stale = 0;
    }
    if (rewritten != NULL) {
        *rewritten = 0;
    }
    if (t == NULL || map >= 8u || !wl_gxf_tmem_region(r, map, reg) || ((r->bp[map_reg(map, 3)] >> 21) & 1u)) {
        return image; // (a preloaded region: read as loaded, not modelled)
    }
    image0 = r->bp[map_reg(map, 2)];
    w = (image0 & 0x3FFu) + 1u;
    h = ((image0 >> 10) & 0x3FFu) + 1u;
    format = (image0 >> 20) & 15u;
    mip = (((r->bp[map_reg(map, 0)] >> 5) & 7u) != 0u) && (((r->bp[map_reg(map, 0)] >> 5) & 7u) != 4u);
    rgba8 = format == 6u;
    while (at < bytes) {
        uint32_t lw = w >> level, lh = h >> level;
        uint32_t lb = wl_gx_tex_level_bytes(format, lw ? lw : 1u, lh ? lh : 1u), end = at + lb;
        // (even levels in the even set, odd ones in the odd; a planar 32-bit one's halves both: taken as the even's)
        bool odd = mip && (level & 1u) && reg[3] != 0u;
        uint32_t g = region_of(t, odd ? reg[2] : reg[0], odd ? reg[3] : reg[1]);

        (void)rgba8;
        end = end > bytes ? bytes : end;
        for (uint32_t o = at & ~(LINE - 1u); o < end; o += LINE) {
            uint32_t line = (address + o) & ~(LINE - 1u), k = find(t, line, g);
            uint32_t from = line - address; // (the line's first byte in the image; the image starts 32-aligned)
            uint32_t was = find(t, line, t->seen);

            t->stats.lines_read++;
            if (from + LINE <= bytes) {
                // (memory written between two reads of the frame's, invalidated or not: a texture made in the frame)
                if (was == NIL) {
                    (void)fill(t, line, t->seen, draw, image + from);
                } else if (memcmp(t->e[was].bytes, image + from, LINE) != 0) {
                    memcpy(t->e[was].bytes, image + from, LINE);
                    n_rewritten++;
                }
            }
            if (k != NIL) {
                t->stats.lines_hit++;
                lru_out(t, k);
                lru_in(t, k);
                if (t->e[k].address != line) {
                    t->stats.lines_alias++;
                }
                if (from + LINE <= bytes && memcmp(t->e[k].bytes, image + from, LINE) != 0) {
                    if (copy == NULL) {
                        if (t->copy_cap[map] < bytes) {
                            uint8_t *grown = realloc(t->copy[map], bytes);
                            if (grown == NULL) {
                                return image;
                            }
                            t->copy[map] = grown;
                            t->copy_cap[map] = bytes;
                        }
                        copy = t->copy[map];
                        memcpy(copy, image, bytes);
                    }
                    memcpy(copy + from, t->e[k].bytes, LINE);
                    n_stale++;
                }
            } else if (from + LINE <= bytes) {
                (void)fill(t, line, g, draw, image + from);
            }
        }
        at = at + lb;
        level++;
        if (lb == 0u) {
            break;
        }
    }
    t->stats.lines_stale += n_stale;
    t->stats.lines_rewritten += n_rewritten;
    if (n_rewritten != 0u) {
        t->stats.maps_rewritten++;
    }
    if (rewritten != NULL) {
        *rewritten = n_rewritten;
    }
    if (n_stale != 0u) {
        t->stats.maps_stale++;
    }
    if (stale != NULL) {
        *stale = n_stale;
    }
    return copy != NULL ? copy : image;
}

void wl_gxf_tmem_draw_done(WlGxfTmem *t, const WlGxRegs *r, uint8_t maps, uint32_t draw) {
    uint32_t a[4], b[4];
    bool overlap = false;

    (void)draw;
    if (t == NULL) {
        return;
    }
    for (unsigned i = 0; i < 8u && !overlap; i++) {
        if (!((maps >> i) & 1u) || !wl_gxf_tmem_region(r, i, a)) {
            continue;
        }
        for (unsigned j = i + 1u; j < 8u && !overlap; j++) {
            if (!((maps >> j) & 1u) || !wl_gxf_tmem_region(r, j, b) ||
                r->bp[map_reg(i, 5)] == r->bp[map_reg(j, 5)]) {
                continue;
            }
            for (unsigned x = 0; x < 4u; x += 2u) {
                for (unsigned y = 0; y < 4u; y += 2u) {
                    if (a[x + 1u] != 0u && b[y + 1u] != 0u && a[x] < b[y] + b[y + 1u] && b[y] < a[x] + a[x + 1u]) {
                        overlap = true;
                    }
                }
            }
        }
    }
    if (overlap) {
        t->stats.region_overlaps++;
    }
}
