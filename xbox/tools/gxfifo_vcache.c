// SPDX-License-Identifier: MIT
// GX's vertex cache modelled for the recording's player (gxfifo_vcache.h).
#include "xbox/tools/gxfifo_vcache.h"

#include <stdlib.h>
#include <string.h>

#define MEM1_BYTES 0x01800000u
#define MEM2_BASE 0x10000000u
#define MEM2_BYTES 0x04000000u
#define LINE 32u
#define MAX_LINES 65536u
#define BOUND_SLOTS (1u << 18) // lines a frame reads, at most (a recorded frame reads under 100k)

typedef struct {
    uint32_t tag, address, age; // (the tag: the address as the tags hold it; the address the line was filled from)
    uint32_t known; // the line's bytes the recording had when it was filled (a bit a byte)
    bool valid;
    uint8_t data[LINE];
} Line;

typedef struct {
    uint32_t address, epoch, known; // epoch 0: empty
    uint8_t data[LINE];
} BoundLine;

struct WlGxfVcache {
    unsigned sets, ways;
    uint32_t clock, epoch, tag_mask;
    Line *lines;
    BoundLine *bound;
    uint8_t *known; // a bit a byte of MEM1 then MEM2: the recording wrote it
    uint8_t out[256];
    bool draw_stale, draw_bound;
    WlGxfVcacheStats st;
};

WlGxfVcache *wl_gxf_vcache_new(unsigned sets, unsigned ways) {
    WlGxfVcache *c;

    if (sets == 0u && ways == 0u) {
        sets = 32u;
        ways = 8u;
    }
    if (sets == 0u || ways == 0u || (uint64_t)sets * ways > MAX_LINES) {
        return NULL;
    }
    c = calloc(1, sizeof *c);
    if (c == NULL) {
        return NULL;
    }
    c->sets = sets;
    c->ways = ways;
    c->epoch = 1u;
    c->tag_mask = ~(LINE - 1u);
    c->lines = calloc((size_t)sets * ways, sizeof *c->lines);
    c->bound = calloc(BOUND_SLOTS, sizeof *c->bound);
    c->known = calloc((MEM1_BYTES + MEM2_BYTES) / 8u, 1);
    if (c->lines == NULL || c->bound == NULL || c->known == NULL) {
        wl_gxf_vcache_free(c);
        return NULL;
    }
    return c;
}

void wl_gxf_vcache_free(WlGxfVcache *c) {
    if (c != NULL) {
        free(c->lines);
        free(c->bound);
        free(c->known);
        free(c);
    }
}

void wl_gxf_vcache_tag_bits(WlGxfVcache *c, unsigned bits) {
    c->tag_mask = (bits == 0u || bits >= 32u ? ~0u : (1u << bits) - 1u) & ~(LINE - 1u);
}

// a byte's place in the known bits (~0u: not memory)
static uint32_t known_at(uint32_t address) {
    if (address < MEM1_BYTES) {
        return address;
    }
    if (address >= MEM2_BASE && address - MEM2_BASE < MEM2_BYTES) {
        return MEM1_BYTES + (address - MEM2_BASE);
    }
    return ~0u;
}

void wl_gxf_vcache_memory(WlGxfVcache *c, uint32_t address, uint32_t bytes) {
    uint32_t i;

    for (i = 0; i < bytes; i++) {
        uint32_t k = known_at(address + i);

        if (k != ~0u) {
            c->known[k >> 3] |= (uint8_t)(1u << (k & 7u));
        }
    }
}

// the bytes of a line the recording has written (a bit a byte)
static uint32_t known_line(const WlGxfVcache *c, uint32_t line) {
    uint32_t k = known_at(line), mask = 0;
    unsigned i;

    if (k == ~0u) {
        return 0;
    }
    for (i = 0; i < LINE; i++) {
        mask |= (uint32_t)((c->known[(k + i) >> 3] >> ((k + i) & 7u)) & 1u) << i;
    }
    return mask;
}

void wl_gxf_vcache_invalidate(WlGxfVcache *c) {
    unsigned i;

    for (i = 0; i < c->sets * c->ways; i++) {
        c->lines[i].valid = false;
    }
    c->epoch++;
    c->st.invalidates++;
}

// whether bytes [lo, hi) of a line held (`held`, `held_known`) differ from memory's (`mem`, `mem_known`), judged on
// the bytes both know; *unknown when a byte read was not known when it was held
static bool differs(const uint8_t *held, uint32_t held_known, const uint8_t *mem, uint32_t mem_known, unsigned lo,
                    unsigned hi, bool *unknown) {
    bool d = false;
    unsigned i;

    for (i = lo; i < hi; i++) {
        if (!((held_known >> i) & 1u)) {
            *unknown = true;
        } else if (((mem_known >> i) & 1u) && held[i] != mem[i]) {
            d = true;
        }
    }
    return d;
}

// the bound: the line's first read since the last invalidation kept; whether this read's bytes changed since
static bool bound_read(WlGxfVcache *c, uint32_t line, const uint8_t *mem, uint32_t known, unsigned lo, unsigned hi) {
    uint32_t h = (line >> 5) * 2654435761u, n;
    bool unknown = false;

    for (n = 0; n < BOUND_SLOTS; n++) {
        BoundLine *b = &c->bound[(h + n) & (BOUND_SLOTS - 1u)];

        if (b->epoch != c->epoch) {
            // (an empty slot, or one of before the invalidation: the line's first read now; a stale slot reused
            // only when the probe meets it first, which keeps every line of this epoch found before it)
            b->address = line;
            b->epoch = c->epoch;
            b->known = known;
            memcpy(b->data, mem, LINE);
            return false;
        }
        if (b->address == line) {
            bool d = differs(b->data, b->known, mem, known, lo, hi, &unknown);

            // (bytes learnt since are taken as the first read had them: the recording's first look at them)
            for (unsigned i = 0; i < LINE; i++) {
                if (!((b->known >> i) & 1u) && ((known >> i) & 1u)) {
                    b->data[i] = mem[i];
                }
            }
            b->known |= known;
            return d;
        }
    }
    return false; // (the table full: not judged)
}

const uint8_t *wl_gxf_vcache_read(WlGxfVcache *c, uint32_t draw, uint32_t address, uint32_t bytes, const uint8_t *now,
                                  const uint8_t *(*line_at)(void *user, uint32_t address), void *user, bool xf,
                                  uint32_t *stale, uint32_t *bound) {
    uint32_t a, done = 0, n_stale = 0, n_bound = 0;
    bool copied = false;

    (void)draw;
    if (xf) {
        c->st.xf_loads++;
    }
    if (now == NULL || bytes == 0u || bytes > sizeof c->out) {
        return now;
    }
    for (a = address & ~(LINE - 1u); a < address + bytes; a += LINE) {
        const uint8_t *mem = line_at(user, a);
        unsigned set = (unsigned)((a >> 5) % c->sets), w, lo, hi;
        uint32_t known = mem != NULL ? known_line(c, a) : 0u;
        Line *hit = NULL, *victim = NULL;
        bool unknown = false;

        lo = a < address ? address - a : 0u;
        hi = a + LINE > address + bytes ? address + bytes - a : LINE;
        c->st.reads++;
        if (mem != NULL && bound_read(c, a, mem, known, lo, hi)) {
            n_bound++;
            c->st.bound_mem1 += a < MEM1_BYTES ? 1u : 0u;
        }
        for (w = 0; w < c->ways; w++) {
            Line *l = &c->lines[set * c->ways + w];

            if (l->valid && l->tag == (a & c->tag_mask)) {
                hit = l;
                break;
            }
            if (victim == NULL || !l->valid || (victim->valid && l->age < victim->age)) {
                victim = l;
            }
        }
        if (hit == NULL) {
            c->st.misses++;
            hit = victim;
            hit->valid = true;
            hit->tag = a & c->tag_mask;
            hit->address = a;
            hit->known = known;
            if (mem != NULL) {
                memcpy(hit->data, mem, LINE);
            } else {
                memset(hit->data, 0, LINE);
            }
        } else if (mem != NULL) {
            bool same = hit->address == a;

            c->st.alias += same ? 0u : 1u;
            if (differs(hit->data, hit->known, mem, known, lo, hi, &unknown)) {
                n_stale++;
                c->st.stale_mem1 += a < MEM1_BYTES ? 1u : 0u;
            }
            c->st.unknown += unknown ? 1u : 0u;
            // (bytes the fill did not know taken from memory now, as the recording first has them)
            for (unsigned i = 0; same && i < LINE; i++) {
                if (!((hit->known >> i) & 1u) && ((known >> i) & 1u)) {
                    hit->data[i] = mem[i];
                }
            }
            hit->known |= same ? known : 0u;
        }
        hit->age = ++c->clock;
        if (n_stale != 0u || copied) {
            if (!copied) {
                memcpy(c->out, now, done);
                copied = true;
            }
            memcpy(c->out + done, hit->data + lo, hi - lo);
        }
        done += hi - lo;
    }
    c->st.stale += n_stale;
    c->st.bound += n_bound;
    c->draw_stale |= n_stale != 0u;
    c->draw_bound |= n_bound != 0u;
    if (stale != NULL) {
        *stale = n_stale;
    }
    if (bound != NULL) {
        *bound = n_bound;
    }
    return copied ? c->out : now;
}

void wl_gxf_vcache_draw_done(WlGxfVcache *c) {
    c->st.draws_stale += c->draw_stale ? 1u : 0u;
    c->st.draws_bound += c->draw_bound ? 1u : 0u;
    c->draw_stale = c->draw_bound = false;
}

void wl_gxf_vcache_stats(const WlGxfVcache *c, WlGxfVcacheStats *out) {
    *out = c->st;
}
