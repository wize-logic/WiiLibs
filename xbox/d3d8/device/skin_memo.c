// SPDX-License-Identifier: MIT
// xbox/d3d8/device: skin4: the words d3d8_skin_eval_words makes (a lit palette draw's colour 1 and
// reflection, made by the processor from each vertex's world position and normal) kept across frames. Those words are
// a function of what the draw reads and nothing else: each key's world rows and normal matrix (as the draw made them
// from the bones' constants), the draw's constants (colour 1's k and a, the eyes, the reflection's factor), and at
// each vertex its position, its normal and its key. A character that stands still, seen from a camera that does not
// move, draws the same numbers frame after frame, and its words are copied from an earlier frame's rather than made
// again (host, deterministic: d20 26% of the vertices so made, a30 18%; the rest are characters whose bones move, or
// seen by a moving camera: a key's world rows are made through the camera, and the eye is a constant).
//
// Exact: a draw is found by a hash of its first and last vertices (the lookup) and a hash of its keys' and constants'
// words (the sig), then every one of those words and every vertex's position, normal and key compared, as bits, with
// what was kept; the words copied are those the same numbers made. A draw is kept the second time its lookup and sig
// are seen, so a draw of moving bones costs its hashes alone (about three instructions a word of its keys) and no
// copy. Memory: one block of D3D8_SKIN_MEMO_KB, made at the first draw kept, as a ring: a draw kept is written after
// the last, an entry the ring has come round to is no longer found (its position in the ring's count tells), and an
// entry found in the ring's older half is moved to its head, so that a still character stays as long as it is drawn.
// Every device's (the words are a function of the numbers compared, whichever device drew them). The switch
// "d3d8skin4old" (WL_XB_D3D8SKIN4OLD=1, wl_d3d8_set_skin4_old): every draw's words made, as before.
#include <stdlib.h>
#include <string.h>

#include "wl/platform/platform.h"
#include "xbox/d3d8/device/d3d8_internal.h"

enum {
    MEMO_WORDS = D3D8_SKIN_MEMO_KB * 256u, // (the ring's 32-bit words)
    MEMO_SLOT_BITS = 10,                   // (entries found by their hashes: 1024 places)
    MEMO_SEEN_BITS = 10,                   // (draws seen once, their hashes: 1024 places)
    MEMO_HEAD = 8,                         // (an entry's words before its keys)
    MEMO_IN = 6                            // (a vertex's position and normal, as bits)
};

typedef struct MemoSlot {
    uint32_t lookup, sig;
    uint64_t pos; // (where in the ring's count its words start)
} MemoSlot;

typedef struct MemoSeen {
    uint32_t lookup, sig;
} MemoSeen;

static bool g_skin4_old;
static uint32_t *g_ring;  // (MEMO_WORDS words, made at the first draw kept; NULL: none, or none could be had)
static bool g_ring_failed;
static uint64_t g_head; // (the words written into the ring since it was made: the next entry's position)
static MemoSlot g_slot[1u << MEMO_SLOT_BITS];
static MemoSeen g_seen[1u << MEMO_SEEN_BITS];

void wl_d3d8_set_skin4_old(bool on) {
    if (on && !g_skin4_old) {
        WL_LOG_I(D3D8_TAG, "skinned draws' colour 1 and reflections made at every draw, as before (d3d8skin4old)");
    }
    g_skin4_old = on;
}

bool d3d8_skin4_old(void) {
    return g_skin4_old;
}

static inline uint32_t mix(uint32_t h, uint32_t w) {
    return (h ^ w) * 0x01000193u; // (FNV-1a's step, a word at a time)
}

// a draw's place in a table of 2^n by both hashes: a model's instances (the same vertices, other bones) each their own
static inline uint32_t place(uint32_t lookup, uint32_t sig, unsigned n) {
    return ((lookup ^ (sig * 0x9E3779B1u)) * 0x85EBCA6Bu) >> (32u - n);
}

static inline uint32_t bits(float f) {
    uint32_t u;

    memcpy(&u, &f, sizeof u);
    return u;
}

// an entry's words: MEMO_HEAD (lookup, sig, m, flags, keys, constants, outs, 0), the keys' D3D8_SKIN_MEMO_KEY words
// each, the constants, then each vertex's MEMO_IN input words and its outs words, then the keys of the vertices as bytes
static inline uint32_t entry_words(const D3d8SkinMemoDraw *d) {
    return MEMO_HEAD + d->keys * D3D8_SKIN_MEMO_KEY + d->consts + d->m * (MEMO_IN + d->outs) + (d->m + 3u) / 4u;
}

// room for an entry of `size` words at the ring's head (whole: at the ring's start when the end has too little); every
// entry the ring comes round to is no longer found (g_head - its pos > MEMO_WORDS)
static uint64_t ring_place(uint32_t size) {
    uint64_t pos = g_head;

    if (pos % MEMO_WORDS + size > MEMO_WORDS) {
        pos += MEMO_WORDS - pos % MEMO_WORDS;
    }
    g_head = pos + size;
    return pos;
}

// each vertex's position and normal against the entry's (v: its vertices), its words copied into the draw's as they are
// compared (d1 colour 1's word, tw the reflection's: constants at each call, so each layout a loop of its own)
static inline __attribute__((always_inline)) bool same_copy(const uint32_t *v, const float (*in)[D3D8_REGS][4],
                                                            const D3d8SkinMemoDraw *d, const unsigned d1,
                                                            const unsigned tw) {
    const unsigned per = MEMO_IN + d1 + tw, reg = d->reg;
    const uint32_t m = d->m, count = d->count, d1_at = d->d1_at, t_at = d->t_at;
    uint32_t x, *wv = d->words;

    for (x = 0; x < m; x++, v += per, wv += count) {
        const uint32_t *p = (const uint32_t *)in[x][D3D8_VSDE_POSITION], *n = (const uint32_t *)in[x][reg];

        if (((v[0] ^ p[0]) | (v[1] ^ p[1]) | (v[2] ^ p[2]) | (v[3] ^ n[0]) | (v[4] ^ n[1]) | (v[5] ^ n[2])) != 0) {
            return false;
        }
        if (d1 != 0) {
            wv[d1_at] = v[MEMO_IN];
        }
        if (tw != 0) {
            wv[t_at] = v[MEMO_IN + d1];
            wv[t_at + 1u] = v[MEMO_IN + d1 + 1u];
            if (tw == 3u) {
                wv[t_at + 2u] = v[MEMO_IN + d1 + 2u];
            }
        }
    }
    return true;
}

bool d3d8_skin_memo_find(WlD3d8Device *dev, D3d8SkinMemoDraw *d) {
    const float(*const in)[D3D8_REGS][4] = (const float(*)[D3D8_REGS][4])dev->inputs;
    const uint32_t m = d->m, last = m - 1u;
    uint32_t h = 0x811C9DC5u, s = 0x811C9DC5u, k;

    d->usable = false;
    if (g_skin4_old || m == 0 || d->outs == 0 || entry_words(d) > MEMO_WORDS / 4u) {
        return false;
    }
    // (the lookup: the draw's size and kind and its first and last vertices; the sig: every key's and constant's word)
    h = mix(h, m);
    h = mix(h, d->flags);
    h = mix(h, d->keys);
    h = mix(h, d->slot[0] | (uint32_t)d->slot[last] << 8);
    for (k = 0; k < 3; k++) {
        h = mix(h, bits(in[0][D3D8_VSDE_POSITION][k]));
        h = mix(h, bits(in[0][d->reg][k]));
        h = mix(h, bits(in[last][D3D8_VSDE_POSITION][k]));
    }
    for (k = 0; k < d->keys; k++) {
        const uint32_t *kw = d->key_words + k * d->key_stride;
        unsigned j;

        for (j = 0; j < D3D8_SKIN_MEMO_KEY; j++) {
            s = mix(s, kw[j]);
        }
    }
    for (k = 0; k < d->consts; k++) {
        s = mix(s, d->const_words[k]);
    }
    d->lookup = h;
    d->sig = s;
    d->usable = true;

    MemoSlot *e = &g_slot[place(h, s, MEMO_SLOT_BITS)];

    if (g_ring == NULL || e->lookup != h || e->sig != s || g_head - e->pos > MEMO_WORDS) {
        return false;
    }
    const uint32_t *w = g_ring + (size_t)(e->pos % MEMO_WORDS);

    if (w[0] != h || w[1] != s || w[2] != m || w[3] != d->flags || w[4] != d->keys || w[5] != d->consts ||
        w[6] != d->outs) {
        return false;
    }
    w += MEMO_HEAD;
    for (k = 0; k < d->keys; k++, w += D3D8_SKIN_MEMO_KEY) {
        if (memcmp(w, d->key_words + k * d->key_stride, D3D8_SKIN_MEMO_KEY * sizeof *w) != 0) {
            return false;
        }
    }
    if (memcmp(w, d->const_words, d->consts * sizeof *w) != 0) {
        return false;
    }
    w += d->consts;

    // (the vertices' keys, then each vertex's inputs compared and its words copied in one pass: a vertex found other
    // leaves the draw to be made, every word copied so far written again)
    const uint32_t per = MEMO_IN + d->outs;
    const uint8_t *slots = (const uint8_t *)(w + m * per);

    if (memcmp(slots, d->slot, m) != 0) {
        return false;
    }
    const bool same = d->d1_words != 0 ? d->t_words == 3u   ? same_copy(w, in, d, 1u, 3u)
                                         : d->t_words == 2u ? same_copy(w, in, d, 1u, 2u)
                                                            : same_copy(w, in, d, 1u, 0u)
                      : d->t_words == 3u ? same_copy(w, in, d, 0u, 3u)
                                         : same_copy(w, in, d, 0u, 2u);

    if (!same) {
        return false;
    }
    // (an entry found again in the ring's older half moved to its head: a still character's kept as long as it is drawn,
    // not given up when the ring comes round to it)
    if (g_head - e->pos > MEMO_WORDS / 2u) {
        const uint32_t size = entry_words(d);
        const uint64_t pos = ring_place(size);

        memmove(g_ring + (size_t)(pos % MEMO_WORDS), g_ring + (size_t)(e->pos % MEMO_WORDS), size * sizeof *g_ring);
        e->pos = pos;
        dev->dstats.skin4_moved_draws++;
    }
    dev->dstats.skin4_hit_draws++;
    dev->dstats.skin4_hit_vertices += m;
    return true;
}

void d3d8_skin_memo_keep(WlD3d8Device *dev, const D3d8SkinMemoDraw *d) {
    const float(*const in)[D3D8_REGS][4] = (const float(*)[D3D8_REGS][4])dev->inputs;
    MemoSeen *seen;
    uint32_t size, k, x, *w;
    uint64_t pos;

    if (!d->usable) {
        return;
    }
    seen = &g_seen[place(d->lookup, d->sig, MEMO_SEEN_BITS)];
    if (seen->lookup != d->lookup || seen->sig != d->sig) {
        // (seen first: kept once drawn the same again)
        seen->lookup = d->lookup;
        seen->sig = d->sig;
        return;
    }
    if (g_ring == NULL) {
        if (g_ring_failed) {
            return;
        }
        g_ring = malloc(MEMO_WORDS * sizeof *g_ring);
        if (g_ring == NULL) {
            g_ring_failed = true;
            WL_LOG_W(D3D8_TAG, "skin4: no %u KB for the skinned draws' kept words", (unsigned)D3D8_SKIN_MEMO_KB);
            return;
        }
    }
    size = entry_words(d);
    pos = ring_place(size);
    w = g_ring + (size_t)(pos % MEMO_WORDS);
    w[0] = d->lookup;
    w[1] = d->sig;
    w[2] = d->m;
    w[3] = d->flags;
    w[4] = d->keys;
    w[5] = d->consts;
    w[6] = d->outs;
    w[7] = 0;
    w += MEMO_HEAD;
    for (k = 0; k < d->keys; k++, w += D3D8_SKIN_MEMO_KEY) {
        memcpy(w, d->key_words + k * d->key_stride, D3D8_SKIN_MEMO_KEY * sizeof *w);
    }
    memcpy(w, d->const_words, d->consts * sizeof *w);
    w += d->consts;

    const uint32_t *wv = d->words;

    for (x = 0; x < d->m; x++, wv += d->count) {
        memcpy(w, in[x][D3D8_VSDE_POSITION], 3u * sizeof *w);
        memcpy(w + 3, in[x][d->reg], 3u * sizeof *w);
        w += MEMO_IN;
        if (d->d1_words != 0) {
            *w++ = wv[d->d1_at];
        }
        for (k = 0; k < d->t_words; k++) {
            *w++ = wv[d->t_at + k];
        }
    }
    memcpy(w, d->slot, d->m);
    MemoSlot *e = &g_slot[place(d->lookup, d->sig, MEMO_SLOT_BITS)];

    e->lookup = d->lookup;
    e->sig = d->sig;
    e->pos = pos;
    dev->dstats.skin4_kept_draws++;
}
