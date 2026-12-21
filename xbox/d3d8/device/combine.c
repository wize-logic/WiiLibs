// SPDX-License-Identifier: MIT
// xbox/d3d8/device: what colours a pixel. The fixed-function texture stages (D3DTSS_COLOROP, ALPHAOP and their
// arguments) as a TEV program, each stage one TEV stage of out = d (+|-) lerp(a, b, c) + bias, times a scale;
// or a pixel shader's register combiners (the pixel-shader render states) through xbox/gpu/psh.h. The textures
// are bound to the maps the stages read (texture.c).
//
// The fixed function's registers: CURRENT is TEV's PREV, TEMP its REG1, TFACTOR REG2 (loaded before the first
// stage), a DXT3/5 texture's alpha (an I4 texture of its own in map stage + 4) REG0's alpha, put there by a
// stage of its own before the stage that reads it. After the stages: the specular colour added
// (D3DRS_SPECULARENABLE) and a vertex's fog factor (the specular colour's alpha) blended with the fog colour.
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/gx_shadow.h"
#include "xbox/d3d8/device/d3d8_internal.h"
#include "xbox/gpu/psh_bias.h"
#include "xbox/gpu/psh_cache.h"

// the pixel-shader render states in the order of D3DPIXELSHADERDEF's words (psh.h's WL_XBOX_PSH_*)
const WlD3d8Rs d3d8_ps_rs[D3D8_PS_WORDS] = {
    WL_D3D8_RS_PSALPHAINPUTS0, WL_D3D8_RS_PSALPHAINPUTS1, WL_D3D8_RS_PSALPHAINPUTS2, WL_D3D8_RS_PSALPHAINPUTS3,
    WL_D3D8_RS_PSALPHAINPUTS4, WL_D3D8_RS_PSALPHAINPUTS5, WL_D3D8_RS_PSALPHAINPUTS6, WL_D3D8_RS_PSALPHAINPUTS7,
    WL_D3D8_RS_PSFINALCOMBINERINPUTSABCD, WL_D3D8_RS_PSFINALCOMBINERINPUTSEFG,
    WL_D3D8_RS_PSCONSTANT0_0, WL_D3D8_RS_PSCONSTANT0_1, WL_D3D8_RS_PSCONSTANT0_2, WL_D3D8_RS_PSCONSTANT0_3,
    WL_D3D8_RS_PSCONSTANT0_4, WL_D3D8_RS_PSCONSTANT0_5, WL_D3D8_RS_PSCONSTANT0_6, WL_D3D8_RS_PSCONSTANT0_7,
    WL_D3D8_RS_PSCONSTANT1_0, WL_D3D8_RS_PSCONSTANT1_1, WL_D3D8_RS_PSCONSTANT1_2, WL_D3D8_RS_PSCONSTANT1_3,
    WL_D3D8_RS_PSCONSTANT1_4, WL_D3D8_RS_PSCONSTANT1_5, WL_D3D8_RS_PSCONSTANT1_6, WL_D3D8_RS_PSCONSTANT1_7,
    WL_D3D8_RS_PSALPHAOUTPUTS0, WL_D3D8_RS_PSALPHAOUTPUTS1, WL_D3D8_RS_PSALPHAOUTPUTS2, WL_D3D8_RS_PSALPHAOUTPUTS3,
    WL_D3D8_RS_PSALPHAOUTPUTS4, WL_D3D8_RS_PSALPHAOUTPUTS5, WL_D3D8_RS_PSALPHAOUTPUTS6, WL_D3D8_RS_PSALPHAOUTPUTS7,
    WL_D3D8_RS_PSRGBINPUTS0, WL_D3D8_RS_PSRGBINPUTS1, WL_D3D8_RS_PSRGBINPUTS2, WL_D3D8_RS_PSRGBINPUTS3,
    WL_D3D8_RS_PSRGBINPUTS4, WL_D3D8_RS_PSRGBINPUTS5, WL_D3D8_RS_PSRGBINPUTS6, WL_D3D8_RS_PSRGBINPUTS7,
    WL_D3D8_RS_PSCOMPAREMODE, WL_D3D8_RS_PSFINALCOMBINERCONSTANT0, WL_D3D8_RS_PSFINALCOMBINERCONSTANT1,
    WL_D3D8_RS_PSRGBOUTPUTS0, WL_D3D8_RS_PSRGBOUTPUTS1, WL_D3D8_RS_PSRGBOUTPUTS2, WL_D3D8_RS_PSRGBOUTPUTS3,
    WL_D3D8_RS_PSRGBOUTPUTS4, WL_D3D8_RS_PSRGBOUTPUTS5, WL_D3D8_RS_PSRGBOUTPUTS6, WL_D3D8_RS_PSRGBOUTPUTS7,
    WL_D3D8_RS_PSCOMBINERCOUNT, WL_D3D8_RS_PSTEXTUREMODES, WL_D3D8_RS_PSDOTMAPPING, WL_D3D8_RS_PSINPUTTEXTURE,
};

void d3d8_ps_words(const WlD3d8Device *dev, uint32_t words[D3D8_PS_WORDS]) {
    unsigned i;

    for (i = 0; i < D3D8_PS_WORDS; i++) {
        words[i] = dev->rs[d3d8_ps_rs[i]];
    }
}

// The NV2A's texture stages project (s / q, t / q) in PS_TEXTUREMODES_PROJECT2D and PROJECT3D (XDK 3911
// D3D8Types.h), which D3D's fixed function sets for a 2D or volume texture (a cube map: CUBEMAP, no division)
uint32_t d3d8_projective_stages(const WlD3d8Device *dev, const D3d8Combine *c) {
    uint32_t s, out = 0, modes = dev->rs[WL_D3D8_RS_PSTEXTUREMODES];

    for (s = 0; s < D3D8_STAGES; s++) {
        uint32_t mode = (modes >> (5u * s)) & 0x1Fu;

        if (dev->ps_on ? (mode == 1u || mode == 2u) : (c->x.sphere & (1u << s)) == 0) {
            out |= 1u << s;
        }
    }
    return out;
}

// ---- the programs kept ------------------------------------------------------------------------------
// A draw's program is made from the state below (D3d8StateKey) and nothing else; made once, it is kept with what
// making it did besides (the textures bound, the unsupported counted, the draw counts) and found again by a later draw
// of the same state, those done again. The textures are looked up at every draw (texture.c) and bound again from
// the same stages; their kinds key the program, not the textures themselves.

enum {
    D3D8_STATE_SETS = 64,
    D3D8_STATE_WAYS = 8, // (512 programs, about 760 bytes each: Halo's levels drew 14% of their draws with a state
                         // not kept with 128, 4% with 512, nearly all of them known structures pushed out)
    D3D8_STATE_UNS = 6   // the unsupported a program's making may count, replayed (more: not kept)
};

// the draw counts making a program adds (D3d8StateEntry.counts)
enum {
    D3D8_SC_DRAW = 1u << 0,        // ps_draws
    D3D8_SC_APPROXIMATE = 1u << 1, // ps_approximate
    D3D8_SC_UNBIASED = 1u << 2,    // ps_unbiased
    D3D8_SC_DEPENDENT = 1u << 3,   // ps_dependent
    D3D8_SC_TRACE = 1u << 4        // trace holds the pixel shader's (the trace's words)
};

typedef struct D3d8StateKey {
    uint32_t mode;   // a pixel shader on, the vertex's fog, the specular sum (the fixed function's)
    uint32_t tex;    // byte n: stage n's texture: there, its contents, a DXT3/5 alpha map, a cube map
    uint32_t factor; // TEXTUREFACTOR (the fixed function's)
    uint32_t fog;    // FOGCOLOR (with the vertex's fog)
    uint32_t w[D3D8_PS_WORDS]; // the pixel shader's words, or each stage's operations and arguments (STATE_TSS)
} D3d8StateKey;

struct D3d8StateEntry {
    D3d8StateKey key;
    uint32_t hash;
    uint32_t stamp; // its last use (0: empty)
    WlTevProgram tev;
    uint8_t texcoords, colors, dependent;
    uint8_t bind, bind_alpha; // bit n: stage n's texture bound to map n, its alpha map to map n + 4
    uint8_t counts;           // D3D8_SC_*
    uint8_t uns_count;        // unsupported counted in making it (over D3D8_STATE_UNS: not kept)
    uint8_t uns_what[D3D8_STATE_UNS];
    uint32_t uns_value[D3D8_STATE_UNS];
    uint32_t trace[4];
};

struct D3d8StateCache {
    D3d8StateEntry e[D3D8_STATE_SETS][D3D8_STATE_WAYS];
    // the pixel shaders' translations for the states not kept here, by their structure (psh_cache.h: a program of
    // other constants patched, not translated again); NULL until the first, or none to be had
    WlXboxPshCache *psh;
    bool psh_tried;
    uint32_t clock;
    D3d8StateEntry *last; // the last draw's program
    uint32_t last_gen;    // ... made or found at this WlD3d8Device.state_gen
    uint32_t last_read;   // ... the stages it read (state_key's)
    bool last_fog;        // ... with the vertex's fog
    // tev2: the key of the last lookup that was not the draw before's (cur_ok: a pixel shader's, kept; brought in by
    // the words changed since, WlD3d8Device.ps_dirty), and its words' hash before the finish (tev2_mix's xor)
    D3d8StateKey cur;
    uint32_t cur_x;
    bool cur_ok;
};

// the texture-stage states a fixed-function program reads, per stage
static const WlD3d8Tss state_tss[] = {
    WL_D3D8_TSS_COLOROP,   WL_D3D8_TSS_COLORARG0, WL_D3D8_TSS_COLORARG1, WL_D3D8_TSS_COLORARG2, WL_D3D8_TSS_ALPHAOP,
    WL_D3D8_TSS_ALPHAARG0, WL_D3D8_TSS_ALPHAARG1, WL_D3D8_TSS_ALPHAARG2, WL_D3D8_TSS_RESULTARG,
};
enum { STATE_TSS = sizeof state_tss / sizeof state_tss[0] };
_Static_assert(STATE_TSS * D3D8_STAGES <= D3D8_PS_WORDS, "the stages' states fit the key's words");

static bool g_state_old;  // wl_d3d8_state_old: devices made with the cache off
static bool g_state2_old; // wl_d3d8_state2_old: devices made with a folded pixel shader's constants translated every way
static bool g_combine2_old; // wl_d3d8_combine2_old: devices made sending every bind and apply
static bool g_psh3_old;     // wl_d3d8_psh3_old: devices made looking textures and targets up and auditing as before
static bool g_combine3_old; // wl_d3d8_set_combine3_old: devices made looking every stage's texture up, as before
static bool g_tev2_old;     // wl_d3d8_set_tev2_old: devices made keying the programs whole at each lookup, as before

// 16777619 to the power n: the hash of n words of 0 in one multiply ((h ^ 0) * 16777619 n times; state_key3)
static uint32_t g_fnv_zeros[D3D8_PS_WORDS + 1];

void wl_d3d8_state_old(void) {
    g_state_old = true;
    WL_LOG_I(D3D8_TAG, "each draw's TEV program made and sent whole (d3d8stateold)");
}

void wl_d3d8_state2_old(void) {
    g_state2_old = true;
    WL_LOG_I(D3D8_TAG, "a folded pixel shader's other constants translated every way (d3d8state2old)");
}

void wl_d3d8_combine2_old(void) {
    g_combine2_old = true;
    WL_LOG_I(D3D8_TAG, "every texture bound and every kept TEV program applied at each draw (d3d8combine2old)");
}

void wl_d3d8_psh3_old(void) {
    g_psh3_old = true;
    WL_LOG_I(D3D8_TAG, "textures and targets looked up and pixel shaders audited every way, as before (d3d8psh3old)");
}

void wl_d3d8_set_combine3_old(bool on) {
    if (on && !g_combine3_old) {
        WL_LOG_I(D3D8_TAG, "every stage's texture looked up at each draw and the programs' caches made at the first "
                           "draws, as before (d3d8combine3old)");
    }
    g_combine3_old = on;
    wl_gx_shadow_maps_search_old(on); // (GX's maps looked through word by word: gx_shadow.h)
}

void wl_d3d8_set_tev2_old(bool on) {
    if (on && !g_tev2_old) {
        WL_LOG_I(D3D8_TAG, "the TEV programs' keys made whole at each lookup and their unread selections as made, as "
                           "before (d3d8tev2old)");
    }
    g_tev2_old = on;
}

// The pixel shaders' translations kept by their structure (psh_cache.h), made for the device's states not kept
static void state_psh_make(WlD3d8Device *dev, D3d8StateCache *c) {
    c->psh_tried = true;
    c->psh = malloc(sizeof *c->psh);
    if (c->psh != NULL) {
        wl_xbox_psh_cache_init(c->psh, NULL);
        // (a folded structure's other constants its way alone: the switch d3d8state2old)
        wl_xbox_psh_cache_set_fold_way(c->psh, !dev->state2_off);
        // (a generic structure's audit its way alone: the switch d3d8psh3old)
        wl_xbox_psh_cache_set_audit_way(c->psh, !dev->psh3_off);
    }
}

uint8_t d3d8_rs_keyed[WL_D3D8_RS_COUNT];
uint8_t d3d8_rs_psword[WL_D3D8_RS_COUNT];

void d3d8_state_init(WlD3d8Device *dev) {
    unsigned i;

    // (state_key's render states; its texture-stage states are state_tss, D3D8_TSS_KEYED)
    for (i = 0; i < D3D8_PS_WORDS; i++) {
        d3d8_rs_keyed[d3d8_ps_rs[i]] = 1;
    }
    d3d8_rs_keyed[WL_D3D8_RS_SPECULARENABLE] = 1;
    d3d8_rs_keyed[WL_D3D8_RS_TEXTUREFACTOR] = 1;
    d3d8_rs_keyed[WL_D3D8_RS_FOGCOLOR] = 1;
    memset(d3d8_rs_psword, D3D8_PS_NONE, sizeof d3d8_rs_psword); // (tev2: the words of the pixel shader's key)
    for (i = 0; i < D3D8_PS_WORDS; i++) {
        d3d8_rs_psword[d3d8_ps_rs[i]] = (uint8_t)i;
    }
    dev->tev2_off = g_tev2_old;
    dev->state_off = g_state_old;
    dev->state2_off = g_state2_old;
    dev->combine2_off = g_combine2_old;
    dev->psh3_off = g_psh3_old;
    dev->combine3_off = g_combine3_old;
    g_fnv_zeros[0] = 1u;
    for (i = 1; i <= D3D8_PS_WORDS; i++) {
        g_fnv_zeros[i] = g_fnv_zeros[i - 1] * 16777619u;
    }
    if (!dev->combine3_off && !dev->state_off) {
        // combine3: the programs kept (about 390 KB) and the pixel shaders' translations (about 570 KB) made with the
        // device, before a level's own blocks, not out of the large holes a level's load leaves in the heap at its
        // first draws (memheap's census); none: made at the first draws as before
        dev->state_cache = calloc(1, sizeof *dev->state_cache);
        if (dev->state_cache != NULL) {
            state_psh_make(dev, dev->state_cache);
        }
    }
}

void wl_d3d8_set_state_cache(WlD3d8Device *dev, bool on) {
    if (dev != NULL) {
        dev->state_off = !on;
    }
}

void d3d8_state_free(WlD3d8Device *dev) {
    if (dev->state_cache != NULL) {
        free(dev->state_cache->psh);
    }
    free(dev->state_cache);
    dev->state_cache = NULL;
    dev->state_rec = NULL;
    dev->tev_last = NULL;
}

void d3d8_state_log(const WlD3d8Device *dev) {
    const WlD3d8DrawStats *d = &dev->dstats;
    WlXboxPshCacheCounts pc;

    memset(&pc, 0, sizeof pc);
    if (dev->state_cache != NULL && dev->state_cache->psh != NULL) {
        wl_xbox_psh_cache_counts(dev->state_cache->psh, &pc);
    }
    WL_LOG_I(D3D8_TAG,
             "frame %u: TEV programs %u found kept (%u the draw before's), %u made and kept, %u made alone; of those "
             "made, pixel shaders %lu translated, %lu found by their structure (%lu with their constants patched), "
             "%u ways tried; translated for constants of a structure not generic %lu (%lu its way alone: %lu checked, "
             "%lu otherwise), to test a structure %lu, to audit a patch %lu; structures pushed out %lu (%lu back), "
             "constant sets %lu; binds held %u, applies held %u",
             (unsigned)dev->frame, (unsigned)d->state_found, (unsigned)d->state_repeated, (unsigned)d->state_made,
             (unsigned)d->state_unkept, pc.translated, pc.found, pc.patched, (unsigned)d->state_ps_tries,
             pc.constant_sets, pc.fold_way, pc.fold_audited, pc.fold_audits_differ, pc.tests, pc.audited, pc.evicted,
             pc.again, pc.constant_sets_evicted, (unsigned)d->binds_held, (unsigned)d->applies_held);
    WL_LOG_I(D3D8_TAG, "frame %u: patched pixel shaders' audits that differed %lu; texture lookups that looked through the "
             "cache %u", (unsigned)dev->frame, pc.audits_differ, (unsigned)d->tex_scans);
}

// What making a program does besides the program, done and recorded for the entry being made (state_rec)
static void state_unsupported(WlD3d8Device *dev, D3d8Unsupported what, uint32_t value) {
    D3d8StateEntry *r = dev->state_rec;

    d3d8_unsupported(dev, what, value);
    if (r != NULL) {
        if (r->uns_count < D3D8_STATE_UNS) {
            r->uns_what[r->uns_count] = (uint8_t)what;
            r->uns_value[r->uns_count] = value;
        }
        r->uns_count = r->uns_count < 0xFFu ? (uint8_t)(r->uns_count + 1u) : r->uns_count;
    }
}

static void state_bind(WlD3d8Device *dev, uint32_t s, const D3d8Texture *t, bool alpha) {
    D3d8StateEntry *r = dev->state_rec;

    if (alpha) {
        d3d8_texture_bind_alpha(dev, s, s + 4u, t);
    } else {
        d3d8_texture_bind(dev, s, s, t);
    }
    if (r != NULL) {
        if (alpha) {
            r->bind_alpha |= (uint8_t)(1u << s);
        } else {
            r->bind |= (uint8_t)(1u << s);
        }
    }
}

static void state_counts(WlD3d8Device *dev, uint32_t counts) {
    dev->dstats.ps_draws += (counts & D3D8_SC_DRAW) != 0;
    dev->dstats.ps_approximate += (counts & D3D8_SC_APPROXIMATE) != 0;
    dev->dstats.ps_unbiased += (counts & D3D8_SC_UNBIASED) != 0;
    dev->dstats.ps_dependent += (counts & D3D8_SC_DEPENDENT) != 0;
}

static void state_count(WlD3d8Device *dev, uint32_t bit) {
    state_counts(dev, bit);
    if (dev->state_rec != NULL) {
        dev->state_rec->counts |= (uint8_t)bit;
    }
}

static void state_trace(WlD3d8Device *dev, const uint32_t trace[4]) {
    if (dev->trace_draws != 0) {
        memcpy(dev->trace_ps, trace, sizeof dev->trace_ps);
    }
    if (dev->state_rec != NULL) {
        memcpy(dev->state_rec->trace, trace, sizeof dev->state_rec->trace);
        dev->state_rec->counts |= D3D8_SC_TRACE;
    }
}

// the kinds of the textures the stages in `read` hold (D3d8StateKey.tex)
static uint32_t state_textures(D3d8Texture *const tex[D3D8_STAGES], uint32_t read) {
    uint32_t s, out = 0;

    for (s = 0; s < D3D8_STAGES; s++) {
        const D3d8Texture *t = tex[s];

        if (t != NULL && (read & (1u << s)) != 0) {
            out |= (1u | (uint32_t)t->contents << 1 | (uint32_t)t->has_alpha_map << 3 |
                    (uint32_t)(t->x.kind == D3D8_KIND_CUBE) << 4) << (8u * s);
        }
    }
    return out;
}

static uint32_t state_key(const WlD3d8Device *dev, bool vertex_fog, D3d8Texture *const tex[D3D8_STAGES],
                          D3d8StateKey *k, uint32_t *read_out) {
    const uint32_t *rs = dev->rs;
    uint32_t s, i, h = 2166136261u, read = 0, *w = (uint32_t *)k;

    // (only the stages a program reads keyed: a pixel shader's with a texture mode, the fixed function's up to its
    // first disabled; the states left behind in the others make the same program)
    if (dev->ps_on) {
        for (s = 0; s < D3D8_STAGES; s++) {
            read |= ((rs[WL_D3D8_RS_PSTEXTUREMODES] >> (5u * s)) & 0x1Fu) != 0 ? 1u << s : 0u;
        }
        for (i = 0; i < D3D8_PS_WORDS; i++) {
            k->w[i] = rs[d3d8_ps_rs[i]];
        }
    } else {
        for (s = 0; s < D3D8_STAGES; s++) {
            uint32_t cop = dev->tss[s][WL_D3D8_TSS_COLOROP];

            if (cop <= D3D8_TOP_DISABLE || cop > D3D8_TOP_BUMPENVMAPLUMINANCE) {
                break; // (ff_combine's end)
            }
            read |= 1u << s;
            for (i = 0; i < STATE_TSS; i++) {
                k->w[s * STATE_TSS + i] = dev->tss[s][state_tss[i]];
            }
        }
        for (i = s * STATE_TSS; i < D3D8_PS_WORDS; i++) {
            k->w[i] = 0;
        }
    }
    k->mode = (uint32_t)dev->ps_on | (uint32_t)vertex_fog << 1 |
              (uint32_t)(!dev->ps_on && rs[WL_D3D8_RS_SPECULARENABLE] != 0) << 2;
    k->tex = state_textures(tex, read);
    *read_out = read;
    k->factor = dev->ps_on ? 0u : rs[WL_D3D8_RS_TEXTUREFACTOR];
    k->fog = vertex_fog ? rs[WL_D3D8_RS_FOGCOLOR] : 0u;
    for (i = 0; i < sizeof *k / sizeof(uint32_t); i++) {
        h = (h ^ w[i]) * 16777619u;
    }
    return h ^ h >> 15;
}

// combine3: the stages a program made from the device's state reads (state_key's: a pixel shader's with a texture mode,
// the fixed function's up to its first disabled)
static uint32_t state_read(const WlD3d8Device *dev) {
    uint32_t s, read = 0;

    if (dev->ps_on) {
        uint32_t modes = dev->rs[WL_D3D8_RS_PSTEXTUREMODES];

        for (s = 0; s < D3D8_STAGES; s++) {
            read |= ((modes >> (5u * s)) & 0x1Fu) != 0 ? 1u << s : 0u;
        }
        return read;
    }
    for (s = 0; s < D3D8_STAGES; s++) {
        uint32_t cop = dev->tss[s][WL_D3D8_TSS_COLOROP];

        if (cop <= D3D8_TOP_DISABLE || cop > D3D8_TOP_BUMPENVMAPLUMINANCE) {
            break; // (ff_combine's end)
        }
        read |= 1u << s;
    }
    return read;
}

// combine3: state_key's key and hash (the same, word for word) made in one pass from the stages `read` reads, the
// fixed function's words of 0 after its stages hashed in one multiply
static uint32_t state_key3(const WlD3d8Device *dev, bool vertex_fog, D3d8Texture *const tex[D3D8_STAGES],
                           uint32_t read, D3d8StateKey *k) {
    const uint32_t *rs = dev->rs;
    uint32_t i, h = 2166136261u;

    k->mode = (uint32_t)dev->ps_on | (uint32_t)vertex_fog << 1 |
              (uint32_t)(!dev->ps_on && rs[WL_D3D8_RS_SPECULARENABLE] != 0) << 2;
    k->tex = state_textures(tex, read);
    k->factor = dev->ps_on ? 0u : rs[WL_D3D8_RS_TEXTUREFACTOR];
    k->fog = vertex_fog ? rs[WL_D3D8_RS_FOGCOLOR] : 0u;
    h = (h ^ k->mode) * 16777619u;
    h = (h ^ k->tex) * 16777619u;
    h = (h ^ k->factor) * 16777619u;
    h = (h ^ k->fog) * 16777619u;
    if (dev->ps_on) {
        // (unrolled: each word's render state a constant offset, no table read)
#pragma GCC unroll 57
        for (i = 0; i < D3D8_PS_WORDS; i++) {
            uint32_t v = rs[d3d8_ps_rs[i]];

            k->w[i] = v;
            h = (h ^ v) * 16777619u;
        }
    } else {
        uint32_t s, n = 0;

        // (the fixed function's stages read are the first ones: state_read)
        for (s = 0; s < D3D8_STAGES && (read >> s & 1u) != 0; s++) {
            const uint32_t *t = dev->tss[s];

            for (i = 0; i < STATE_TSS; i++, n++) {
                uint32_t v = t[state_tss[i]];

                k->w[n] = v;
                h = (h ^ v) * 16777619u;
            }
        }
        memset(&k->w[n], 0, (D3D8_PS_WORDS - n) * sizeof k->w[0]);
        h *= g_fnv_zeros[D3D8_PS_WORDS - n];
    }
    return h ^ h >> 15;
}

// (the bits set in v: in place, the Wii's processor has no instruction for it and __builtin_popcount is libgcc's call)
static inline uint32_t bits(uint32_t v) {
    v -= (v >> 1) & 0x55555555u;
    v = (v & 0x33333333u) + ((v >> 2) & 0x33333333u);
    return (((v + (v >> 4)) & 0x0F0F0F0Fu) * 0x01010101u) >> 24;
}

// tev2: the key kept from lookup to lookup. Halo's draws that are not the draw before's (d20: ~285 a frame,
// every one a pixel shader's) change few of the key's 61 words from the last lookup's (one or two in half of them, at
// most four in seven of ten: a constant, the textures' kinds), where state_key3 read and hashed all of them. So the key
// of the last lookup is kept (D3d8StateCache.cur) and only the words a setter changed since (WlD3d8Device.ps_dirty,
// device.c) and the three of its head that can move are made again; its hash is the xor of each word's mix with its
// place, so that a word changed is taken out and put in again, and it is finished (tev2_finish) before it picks the
// set. The kept programs are compared with the key word for word as before: a program is found for the same state,
// and made for the same state, as before (only the sets they are kept in are others). A pixel shader set whole (its
// words all noted) or more than TEV2_WORDS_APART words changed: the key made whole in one pass. The fixed function's
// keys (their words after the stages read are 0) are state_key3's, hashed its way. The switch d3d8tev2old: state_key3's
// for every key, as before.
static inline uint32_t tev2_mix(uint32_t at, uint32_t v) {
    return (v ^ at) * 0x85EBCA6Bu; // (at < 64: one xori)
}
static inline uint32_t tev2_finish(uint32_t x) {
    x ^= x >> 15;
    x *= 0x2C1B3C6Du;
    return x ^ x >> 12;
}
// the key's word `at` (its index in the key's words) set to v, the hash following
static inline void tev2_word(uint32_t *w, uint32_t at, uint32_t v, uint32_t *x) {
    if (w[at] != v) {
        *x ^= tev2_mix(at, w[at]) ^ tev2_mix(at, v);
        w[at] = v;
    }
}
enum { TEV2_HEAD = offsetof(D3d8StateKey, w) / sizeof(uint32_t) };
_Static_assert(TEV2_HEAD == 4u && sizeof(D3d8StateKey) == (TEV2_HEAD + D3D8_PS_WORDS) * sizeof(uint32_t),
               "the key: its head's four words, then the pixel shader's");

// combine3: state_same's answer, its loop unrolled
static bool state_same3(const D3d8StateKey *a, const D3d8StateKey *b) {
    const uint32_t *x = (const uint32_t *)a, *y = (const uint32_t *)b;
    uint32_t i, d = 0;

#pragma GCC unroll 8
    for (i = 0; i < sizeof *a / sizeof(uint32_t); i++) {
        d |= x[i] ^ y[i];
    }
    return d == 0;
}

// tev2: a pixel shader's key made whole, as state_key3 makes it, and hashed in the same pass (tev2_mix's xor)
static uint32_t tev2_ps_whole(const WlD3d8Device *dev, bool vertex_fog, D3d8Texture *const tex[D3D8_STAGES],
                              uint32_t read, D3d8StateKey *k) {
    const uint32_t *rs = dev->rs;
    uint32_t i, x;

    k->mode = 1u | (uint32_t)vertex_fog << 1;
    k->tex = state_textures(tex, read);
    k->factor = 0;
    k->fog = vertex_fog ? rs[WL_D3D8_RS_FOGCOLOR] : 0u;
    x = tev2_mix(0, k->mode) ^ tev2_mix(1, k->tex) ^ tev2_mix(2, 0) ^ tev2_mix(3, k->fog);
#pragma GCC unroll 57
    for (i = 0; i < D3D8_PS_WORDS; i++) {
        uint32_t v = rs[d3d8_ps_rs[i]];

        k->w[i] = v;
        x ^= tev2_mix(TEV2_HEAD + i, v);
    }
    return x;
}

// (more of the pixel shader's words changed than this: the key made whole, cheaper than word by word)
enum { TEV2_WORDS_APART = 12 };

// tev2: state_key3's key, as c->cur, and its hash (tev2's: the cache's sets are picked by it while tev2 is on)
static uint32_t state_key_tev2(WlD3d8Device *dev, D3d8StateCache *c, bool vertex_fog,
                               D3d8Texture *const tex[D3D8_STAGES], uint32_t read) {
    D3d8StateKey *k = &c->cur;
    uint32_t *w = (uint32_t *)k, x;
    uint32_t m0 = dev->ps_dirty[0], m1 = dev->ps_dirty[1] & ((1u << (D3D8_PS_WORDS - 32u)) - 1u);

    if (!dev->ps_on) {
        // (the fixed function's key made whole with state_key3's own hash: it never equals a pixel shader's, whose mode
        // word differs, so the two kinds of key may be hashed two ways)
        c->cur_ok = false; // (its words are not the pixel shader's)
        dev->ps_dirty[0] = dev->ps_dirty[1] = 0;
        return state_key3(dev, vertex_fog, tex, read, k);
    } else if (!c->cur_ok || bits(m0) + bits(m1) > TEV2_WORDS_APART) {
        x = tev2_ps_whole(dev, vertex_fog, tex, read, k);
        c->cur_ok = true;
    } else {
        const uint32_t *rs = dev->rs;

        x = c->cur_x;
        // (state_key3's head: a pixel shader's mode, no factor)
        tev2_word(w, 0, 1u | (uint32_t)vertex_fog << 1, &x);
        tev2_word(w, 1, state_textures(tex, read), &x);
        tev2_word(w, 3, vertex_fog ? rs[WL_D3D8_RS_FOGCOLOR] : 0u, &x);
        while (m0 != 0) {
            uint32_t i = 31u - (uint32_t)__builtin_clz(m0 & -m0);

            m0 &= m0 - 1u;
            tev2_word(w, TEV2_HEAD + i, rs[d3d8_ps_rs[i]], &x);
        }
        while (m1 != 0) {
            uint32_t i = 31u - (uint32_t)__builtin_clz(m1 & -m1);

            m1 &= m1 - 1u;
            tev2_word(w, TEV2_HEAD + 32u + i, rs[d3d8_ps_rs[32u + i]], &x);
        }
    }
    dev->ps_dirty[0] = dev->ps_dirty[1] = 0;
    c->cur_x = x;
    return tev2_finish(x);
}

static bool state_same(const D3d8StateKey *a, const D3d8StateKey *b) {
    const uint32_t *x = (const uint32_t *)a, *y = (const uint32_t *)b;
    uint32_t i, d = 0;

    for (i = 0; i < sizeof *a / sizeof(uint32_t); i++) {
        d |= x[i] ^ y[i];
    }
    return d == 0;
}

// ---- the fixed function -----------------------------------------------------------------------------

// One argument as a half of a TEV stage reads it: its selector, the selector of its alpha in the colour half
// (D3DTA_ALPHAREPLICATE's, and what BLEND*ALPHA and the MODULATE*ALPHA ops read), and its complement.
typedef struct Arg {
    uint8_t sel, alpha_sel;
    bool comp;
} Arg;

typedef struct StageCtx {
    WlD3d8Device *dev;
    uint32_t stage;
    const D3d8Texture *tex;  // the stage's texture (NULL: none, read as 1)
    bool reads_texture, reads_diffuse, reads_specular, needs_one; // (what the stage's order and kasel must give)
} StageCtx;

// colour half's selector of an argument (D3DTA_*), with its alpha's
static Arg color_arg(StageCtx *x, uint32_t ta) {
    Arg r = {WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, (ta & D3D8_TA_COMPLEMENT) != 0};
    bool rep = (ta & D3D8_TA_ALPHAREPLICATE) != 0;

    switch (ta & D3D8_TA_SELECTMASK) {
    case D3D8_TA_CURRENT:
        if (x->stage != 0) {
            r.sel = WL_TEV_CC_CPREV;
            r.alpha_sel = WL_TEV_CC_APREV;
            break;
        }
        // (stage 0's CURRENT is the diffuse colour)
        /* fall through */
    case D3D8_TA_DIFFUSE:
        r.sel = WL_TEV_CC_RASC;
        r.alpha_sel = WL_TEV_CC_RASA;
        x->reads_diffuse = true;
        break;
    case D3D8_TA_SPECULAR:
        r.sel = WL_TEV_CC_RASC;
        r.alpha_sel = WL_TEV_CC_RASA;
        x->reads_specular = true;
        break;
    case D3D8_TA_TEXTURE:
        if (x->tex == NULL) {
            r.sel = r.alpha_sel = WL_TEV_CC_ONE;
            break;
        }
        x->reads_texture = true;
        r.sel = x->tex->contents == WL_XBOX_PSH_TEXTURE_ALPHA ? WL_TEV_CC_ONE : WL_TEV_CC_TEXC;
        r.alpha_sel = x->tex->contents == WL_XBOX_PSH_TEXTURE_COLOR ? WL_TEV_CC_ONE
                      : x->tex->has_alpha_map                       ? WL_TEV_CC_A0
                                                                    : WL_TEV_CC_TEXA;
        break;
    case D3D8_TA_TFACTOR:
        r.sel = WL_TEV_CC_C2;
        r.alpha_sel = WL_TEV_CC_A2;
        break;
    case D3D8_TA_TEMP:
        r.sel = WL_TEV_CC_C1;
        r.alpha_sel = WL_TEV_CC_A1;
        break;
    default:
        state_unsupported(x->dev, D3D8_UNS_TEXTURE_ARG, ta);
        break;
    }
    if (rep) {
        r.sel = r.alpha_sel;
    }
    return r;
}

// alpha half's selector of an argument (its alpha_sel the same)
static Arg alpha_arg(StageCtx *x, uint32_t ta) {
    Arg r = {WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, (ta & D3D8_TA_COMPLEMENT) != 0};

    switch (ta & D3D8_TA_SELECTMASK) {
    case D3D8_TA_CURRENT:
        if (x->stage != 0) {
            r.sel = WL_TEV_CA_APREV;
            break;
        }
        /* fall through */
    case D3D8_TA_DIFFUSE:
        r.sel = WL_TEV_CA_RASA;
        x->reads_diffuse = true;
        break;
    case D3D8_TA_SPECULAR:
        r.sel = WL_TEV_CA_RASA;
        x->reads_specular = true;
        break;
    case D3D8_TA_TEXTURE:
        if (x->tex == NULL || x->tex->contents == WL_XBOX_PSH_TEXTURE_COLOR) {
            r.sel = WL_TEV_CA_KONST; // (1: the stage's kasel)
            x->needs_one = true;
            x->reads_texture = x->reads_texture || x->tex != NULL;
            break;
        }
        x->reads_texture = true;
        r.sel = x->tex->has_alpha_map ? WL_TEV_CA_A0 : WL_TEV_CA_TEXA;
        break;
    case D3D8_TA_TFACTOR: r.sel = WL_TEV_CA_A2; break;
    case D3D8_TA_TEMP: r.sel = WL_TEV_CA_A1; break;
    default:
        state_unsupported(x->dev, D3D8_UNS_TEXTURE_ARG, ta);
        break;
    }
    r.alpha_sel = r.sel;
    return r;
}

typedef struct HalfForm {
    uint8_t a, b, c, d, op, bias, scale;
} HalfForm;

// The selector of 1 and of 0 in a half (the alpha half's 1 is its konst selection, KSEL_1)
static uint8_t one(StageCtx *x, bool alpha) {
    if (alpha) {
        x->needs_one = true;
        return WL_TEV_CA_KONST;
    }
    return WL_TEV_CC_ONE;
}

// x alone, or 1 - x when it is complemented: as lerp(a, b, c)'s a, b, c (d separate)
static void select_into(StageCtx *x, bool alpha, Arg v, HalfForm *f) {
    uint8_t zero = alpha ? WL_TEV_CA_ZERO : WL_TEV_CC_ZERO;

    if (v.comp) {
        // (1 - x) = lerp(1, 0, x)
        f->a = one(x, alpha);
        f->b = zero;
        f->c = v.sel;
    } else {
        f->a = v.sel;
        f->b = zero;
        f->c = zero;
    }
}

// A D3DTOP as one TEV half: out = d + lerp(a, b, c) (op ADD) or d - lerp (SUB), with a bias and a scale.
// false (an approximation drawn) for what one half cannot do.
static bool half_form(StageCtx *x, bool alpha, uint32_t op, Arg a0, Arg a1, Arg a2, HalfForm *f) {
    uint8_t zero = alpha ? WL_TEV_CA_ZERO : WL_TEV_CC_ZERO;
    bool exact = true;

    f->a = f->b = f->c = f->d = zero;
    f->op = WL_TEV_ADD;
    f->bias = WL_TEV_BIAS_ZERO;
    f->scale = WL_TEV_SCALE_1;
    switch (op) {
    case D3D8_TOP_SELECTARG1:
        select_into(x, alpha, a1, f);
        return true;
    case D3D8_TOP_SELECTARG2:
        select_into(x, alpha, a2, f);
        return true;
    case D3D8_TOP_MODULATE4X:
        f->scale = WL_TEV_SCALE_4;
        /* fall through */
    case D3D8_TOP_MODULATE2X:
        f->scale = f->scale == WL_TEV_SCALE_1 ? WL_TEV_SCALE_2 : f->scale;
        /* fall through */
    case D3D8_TOP_MODULATE:
        // x y = lerp(0, x, y); (1 - x) y = lerp(y, 0, x)
        if (a1.comp && !a2.comp) {
            f->a = a2.sel, f->b = zero, f->c = a1.sel;
        } else if (a2.comp && !a1.comp) {
            f->a = a1.sel, f->b = zero, f->c = a2.sel;
        } else {
            exact = !a1.comp;
            f->a = zero, f->b = a1.sel, f->c = a2.sel;
        }
        return exact;
    case D3D8_TOP_ADDSIGNED2X:
        f->scale = WL_TEV_SCALE_2;
        /* fall through */
    case D3D8_TOP_ADDSIGNED:
        f->bias = WL_TEV_BIAS_SUBHALF;
        /* fall through */
    case D3D8_TOP_ADD:
        // x + y: d = x, lerp's a = y (c 0); a complemented y as lerp(1, 0, y)
        f->d = a1.sel;
        select_into(x, alpha, a2, f);
        return !a1.comp;
    case D3D8_TOP_SUBTRACT:
        f->d = a1.sel;
        f->op = WL_TEV_SUB;
        select_into(x, alpha, a2, f);
        return !a1.comp;
    case D3D8_TOP_ADDSMOOTH:
        // x + y - x y = x + (1 - x) y
        f->d = a1.sel, f->a = a2.sel, f->c = a1.sel;
        return !a1.comp && !a2.comp;
    case D3D8_TOP_BLENDDIFFUSEALPHA:
    case D3D8_TOP_BLENDTEXTUREALPHA:
    case D3D8_TOP_BLENDFACTORALPHA:
    case D3D8_TOP_BLENDCURRENTALPHA:
    case D3D8_TOP_BLENDTEXTUREALPHAPM: {
        // x alpha + y (1 - alpha) = lerp(y, x, alpha); PM: x + y (1 - alpha)
        uint32_t ta = op == D3D8_TOP_BLENDDIFFUSEALPHA   ? D3D8_TA_DIFFUSE
                      : op == D3D8_TOP_BLENDFACTORALPHA  ? D3D8_TA_TFACTOR
                      : op == D3D8_TOP_BLENDCURRENTALPHA ? D3D8_TA_CURRENT
                                                         : D3D8_TA_TEXTURE;
        Arg s = alpha ? alpha_arg(x, ta) : color_arg(x, ta | D3D8_TA_ALPHAREPLICATE);

        f->a = a2.sel;
        f->c = s.sel;
        if (op == D3D8_TOP_BLENDTEXTUREALPHAPM) {
            f->d = a1.sel;
        } else {
            f->b = a1.sel;
        }
        return !a1.comp && !a2.comp;
    }
    case D3D8_TOP_MODULATEALPHA_ADDCOLOR:
        // x.rgb + x.a y
        f->d = a1.sel, f->b = a2.sel, f->c = a1.alpha_sel;
        return !alpha && !a1.comp && !a2.comp;
    case D3D8_TOP_MODULATECOLOR_ADDALPHA:
        // x y + x.a
        f->d = a1.alpha_sel, f->b = a1.sel, f->c = a2.sel;
        return !alpha && !a1.comp && !a2.comp;
    case D3D8_TOP_MODULATEINVALPHA_ADDCOLOR:
        // (1 - x.a) y + x
        f->d = a1.sel, f->a = a2.sel, f->c = a1.alpha_sel;
        return !alpha && !a1.comp && !a2.comp;
    case D3D8_TOP_MODULATEINVCOLOR_ADDALPHA:
        // (1 - x) y + x.a
        f->d = a1.alpha_sel, f->a = a2.sel, f->c = a1.sel;
        return !alpha && !a1.comp && !a2.comp;
    case D3D8_TOP_MULTIPLYADD:
        // a0 + x y
        f->d = a0.sel, f->b = a1.sel, f->c = a2.sel;
        return !a0.comp && !a1.comp && !a2.comp;
    case D3D8_TOP_LERP:
        // a0 x + (1 - a0) y
        f->a = a2.sel, f->b = a1.sel, f->c = a0.sel;
        return !a0.comp && !a1.comp && !a2.comp;
    default:
        // (DOTPRODUCT3, PREMODULATE, the bump maps: the first argument)
        select_into(x, alpha, a1, f);
        return false;
    }
}

static void half_set(WlTevStage *st, bool alpha, const HalfForm *f, uint8_t dest) {
    if (alpha) {
        wl_tev_stage_alpha(st, f->a, f->b, f->c, f->d, f->op, f->bias, f->scale, true, dest);
    } else {
        wl_tev_stage_color(st, f->a, f->b, f->c, f->d, f->op, f->bias, f->scale, true, dest);
    }
}

// a stage half whose operation reads D3DTA_TEXTURE where the stage has no texture. The XDK's combiners
// (d3d8.lib LazySetCombiners and CombinerInput: no texture is the register -1, and a stage that reads it is made
// CURRENT's, stage 0's the diffuse colour) pass the colour on there, the half's operation dropped; it was read as 1
// (Midnight Club 3's intros: stages 1-3 SELECTARG1 of no texture, drawn white). The switch d3d8nulltexold
// (wl_d3d8_set_nulltex_old): read as 1, as before.
static bool g_nulltex_old;

void wl_d3d8_set_nulltex_old(bool on) {
    g_nulltex_old = on;
}

static bool op_reads_texture(uint32_t op, uint32_t a0, uint32_t a1, uint32_t a2) {
    bool t0 = (a0 & D3D8_TA_SELECTMASK) == D3D8_TA_TEXTURE, t1 = (a1 & D3D8_TA_SELECTMASK) == D3D8_TA_TEXTURE,
         t2 = (a2 & D3D8_TA_SELECTMASK) == D3D8_TA_TEXTURE;

    switch (op) {
    case D3D8_TOP_SELECTARG1: return t1;
    case D3D8_TOP_SELECTARG2: return t2;
    case D3D8_TOP_MULTIPLYADD:
    case D3D8_TOP_LERP: return t0 || t1 || t2;
    case D3D8_TOP_BLENDTEXTUREALPHA:
    case D3D8_TOP_BLENDTEXTUREALPHAPM: return true;
    default: return t1 || t2;
    }
}

static void ff_combine(WlD3d8Device *dev, bool vertex_fog, D3d8Combine *out, D3d8Texture *const tex[D3D8_STAGES]) {
    WlTevProgram *p = &out->tev;
    uint32_t s;
    bool any = false;

    wl_tev_preload(p, WL_TEV_REG2, d3d8_gx_rgba(dev->rs[WL_D3D8_RS_TEXTUREFACTOR]));
    for (s = 0; s < D3D8_STAGES; s++) {
        const uint32_t *t = dev->tss[s];
        uint32_t cop = t[WL_D3D8_TSS_COLOROP], aop = t[WL_D3D8_TSS_ALPHAOP];
        StageCtx x = {dev, s, tex[s], false, false, false, false};
        HalfForm cf, af;
        WlTevStage *st;
        uint8_t dest = (t[WL_D3D8_TSS_RESULTARG] & D3D8_TA_SELECTMASK) == D3D8_TA_TEMP ? WL_TEV_REG1 : WL_TEV_PREV;
        bool ok;

        if (cop == D3D8_TOP_DISABLE || cop < D3D8_TOP_DISABLE || cop > D3D8_TOP_BUMPENVMAPLUMINANCE) {
            break;
        }
        ok = half_form(&x, false, cop, color_arg(&x, t[WL_D3D8_TSS_COLORARG0]), color_arg(&x, t[WL_D3D8_TSS_COLORARG1]),
                       color_arg(&x, t[WL_D3D8_TSS_COLORARG2]), &cf);
        if (aop == D3D8_TOP_DISABLE) {
            // (the alpha passes on: CURRENT's)
            ok = half_form(&x, true, D3D8_TOP_SELECTARG1, alpha_arg(&x, D3D8_TA_CURRENT),
                           alpha_arg(&x, D3D8_TA_CURRENT), alpha_arg(&x, D3D8_TA_CURRENT), &af) && ok;
        } else {
            ok = half_form(&x, true, aop, alpha_arg(&x, t[WL_D3D8_TSS_ALPHAARG0]), alpha_arg(&x, t[WL_D3D8_TSS_ALPHAARG1]),
                           alpha_arg(&x, t[WL_D3D8_TSS_ALPHAARG2]), &af) && ok;
        }
        if (tex[s] == NULL && !g_nulltex_old) { // (a read of no texture passes CURRENT on, as the XDK's)
            if (op_reads_texture(cop, t[WL_D3D8_TSS_COLORARG0], t[WL_D3D8_TSS_COLORARG1], t[WL_D3D8_TSS_COLORARG2])) {
                Arg cur = color_arg(&x, D3D8_TA_CURRENT);

                half_form(&x, false, D3D8_TOP_SELECTARG1, cur, cur, cur, &cf);
            }
            if (aop != D3D8_TOP_DISABLE &&
                op_reads_texture(aop, t[WL_D3D8_TSS_ALPHAARG0], t[WL_D3D8_TSS_ALPHAARG1], t[WL_D3D8_TSS_ALPHAARG2])) {
                Arg cur = alpha_arg(&x, D3D8_TA_CURRENT);

                half_form(&x, true, D3D8_TOP_SELECTARG1, cur, cur, cur, &af);
            }
        }
        if (!ok) {
            state_unsupported(dev, D3D8_UNS_TEXTURE_OP, cop << 16 | aop);
        }
        if (x.reads_diffuse && x.reads_specular) {
            // (one colour channel a TEV stage: the diffuse)
            state_unsupported(dev, D3D8_UNS_TEXTURE_ARG, D3D8_TA_SPECULAR);
            x.reads_specular = false;
        }
        if (x.reads_texture && tex[s] != NULL && tex[s]->has_alpha_map) {
            // the DXT3/5 alpha into REG0's alpha, from map s + 4 at the same coordinate
            st = wl_tev_add_stage(p);
            if (st == NULL) {
                break;
            }
            wl_tev_stage_order(st, (uint8_t)s, (uint8_t)(s + 4u), WL_TEV_NONE);
            wl_tev_stage_alpha(st, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_TEXA, WL_TEV_ADD,
                               WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_REG0);
            state_bind(dev, s, tex[s], true);
        }
        st = wl_tev_add_stage(p);
        if (st == NULL) {
            break;
        }
        wl_tev_stage_order(st, x.reads_texture ? (uint8_t)s : WL_TEV_NONE, x.reads_texture ? (uint8_t)s : WL_TEV_NONE,
                           x.reads_specular ? WL_TEV_CH_COLOR1A1 : x.reads_diffuse ? WL_TEV_CH_COLOR0A0 : WL_TEV_NONE);
        if (x.needs_one) {
            st->kasel = WL_TEV_KSEL_1;
        }
        half_set(st, false, &cf, dest);
        half_set(st, true, &af, dest);
        if (x.reads_texture) {
            out->texcoords |= (uint8_t)(1u << s);
            state_bind(dev, s, tex[s], false);
        }
        if (x.reads_specular) {
            out->colors = 2;
        }
        any = true;
    }
    if (!any) {
        // (stage 0 disabled: the diffuse colour)
        WlTevStage *st = wl_tev_add_stage(p);

        wl_tev_stage_order(st, WL_TEV_NONE, WL_TEV_NONE, WL_TEV_CH_COLOR0A0);
        wl_tev_stage_color(st, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_RASC, WL_TEV_ADD,
                           WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        wl_tev_stage_alpha(st, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_RASA, WL_TEV_ADD,
                           WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
    }
    if (dev->rs[WL_D3D8_RS_SPECULARENABLE] != 0) {
        WlTevStage *st = wl_tev_add_stage(p);

        if (st != NULL) {
            wl_tev_stage_order(st, WL_TEV_NONE, WL_TEV_NONE, WL_TEV_CH_COLOR1A1);
            wl_tev_stage_color(st, WL_TEV_CC_RASC, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_CPREV, WL_TEV_ADD,
                               WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
            out->colors = 2;
        }
    }
    if (vertex_fog) {
        WlTevStage *st = wl_tev_add_stage(p);
        int slot = wl_tev_konst_slot(p, d3d8_gx_rgba(dev->rs[WL_D3D8_RS_FOGCOLOR]) | 0xFFu);

        if (st != NULL && slot >= 0) {
            // f the current colour + (1 - f) the fog's: lerp(fog, current, f)
            wl_tev_stage_order(st, WL_TEV_NONE, WL_TEV_NONE, WL_TEV_CH_COLOR1A1);
            st->kcsel = wl_tev_kcsel((uint32_t)slot, WL_TEV_K_RGB);
            wl_tev_stage_color(st, WL_TEV_CC_KONST, WL_TEV_CC_CPREV, WL_TEV_CC_RASA, WL_TEV_CC_ZERO, WL_TEV_ADD,
                               WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
            out->colors = 2;
        }
    }
}

// ---- the pixel shader -------------------------------------------------------------------------------

void d3d8_dependent_vectors(const float t[][4], float n[3], float r[3]) {
    float e[3], nn, ne;
    unsigned c;

    for (c = 0; c < 3; c++) {
        n[c] = t[1 + c][2];
        e[c] = t[1 + c][3];
    }
    nn = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
    ne = n[0] * e[0] + n[1] * e[1] + n[2] * e[2];
    ne = nn > 1.0e-20f ? 2.0f * ne / nn : 0.0f;
    for (c = 0; c < 3; c++) {
        r[c] = n[c] * ne - e[c];
    }
}

// whether the combiners read v1 (register 5, or the final combiner's V1R0_SUM 0xE)
static bool combiners_read_v1(const uint32_t *words) {
    unsigned count = words[WL_XBOX_PSH_COMBINER_COUNT] & 0xFFu, stage, shift;

    count = count == 0 || count > 8 ? 8 : count;
    for (stage = 0; stage < count; stage++) {
        for (shift = 0; shift < 32; shift += 8) {
            if (((words[WL_XBOX_PSH_RGB_INPUTS0 + stage] >> shift) & 0xFu) == 5u ||
                ((words[WL_XBOX_PSH_ALPHA_INPUTS0 + stage] >> shift) & 0xFu) == 5u) {
                return true;
            }
        }
    }
    for (shift = 0; shift < 32; shift += 8) {
        unsigned a = (words[WL_XBOX_PSH_FINAL_INPUTS_ABCD] >> shift) & 0xFu,
                 e = (words[WL_XBOX_PSH_FINAL_INPUTS_EFG] >> shift) & 0xFu;

        if (a == 5u || a == 0xEu || (shift > 0 && (e == 5u || e == 0xEu))) {
            return true;
        }
    }
    return false;
}

// The NV2A's dependent lookups of a bumped reflection, texture modes 01 11 0B 0C or 01 11 11 0C (XDK 3911
// texm3x3pad, texm3x3pad or texm3x3tex, texm3x3vspec; Halo's environment specular): stages 1 to 3 take the dot
// products of stage 0's normal with their coordinates (the tangent frame's rows), N; stage 2 (0B) looks its cube
// map up at N, stage 3 at the eye's reflection about N. GX cannot (its indirect unit is linear in the texel), so
// they are made per vertex at the flat normal, as xbox/gpu's nv2a_gx.c dependent_lookups makes them: stage 3's
// cube map (its sphere map) read at R's sphere-map coordinate (psh.h's reflected), stage 2's lookup (a
// normalization cube map) in colour 1 where the combiners leave v1 unread (vertex_color). Without them stages 1 to
// 3 read as 0 and the specular pass adds nothing (Halo's walls and windows drawn dark).
static uint8_t dependent_lookups(const uint32_t *words, uint32_t modes, D3d8Texture *const tex[D3D8_STAGES],
                                 WlXboxPshTextures *textures) {
    uint32_t m0 = modes & 0x1Fu, m1 = (modes >> 5) & 0x1Fu, m2 = (modes >> 10) & 0x1Fu, m3 = (modes >> 15) & 0x1Fu;
    uint8_t made = 0;

    if (m3 != 0x0Cu || m1 != 0x11u || (m2 != 0x11u && m2 != 0x0Bu) || (m0 != 1u && m0 != 2u)) {
        return 0;
    }
    if (tex[3] != NULL && tex[3]->x.kind == D3D8_KIND_CUBE) {
        textures->unavailable &= ~8u;
        textures->present |= 8u;
        textures->cube |= 8u;
        textures->reflected |= 8u;
        textures->contents[3] = tex[3]->contents;
        made |= D3D8_DEP_REFLECT;
    }
    if (m2 == 0x0Bu && tex[2] != NULL && tex[2]->x.kind == D3D8_KIND_CUBE && !combiners_read_v1(words)) {
        textures->unavailable &= ~4u;
        textures->present &= ~4u;
        textures->vertex_color |= 4u;
        made |= D3D8_DEP_NORMAL;
    }
    return made;
}

static bool ps_combine(WlD3d8Device *dev, bool vertex_fog, D3d8Combine *out, D3d8Texture *const tex[D3D8_STAGES]) {
    uint32_t words[D3D8_PS_WORDS], unbiased[D3D8_PS_WORDS], modes, s, trace[4];
    uint8_t dependent;
    WlXboxPshTextures textures;
    WlXboxPshProgram own;
    const WlXboxPshProgram *prog = &own;
    WlXboxPshCache *pc = NULL;
    unsigned long tries;
    bool usable;

    d3d8_ps_words(dev, words);
    modes = words[54];
    memset(&textures, 0, sizeof textures);
    for (s = 0; s < D3D8_STAGES; s++) {
        uint32_t mode = (modes >> (5u * s)) & 0x1Fu;

        textures.contents[s] = WL_XBOX_PSH_TEXTURE_ALL;
        if (mode == 0) {
            continue;
        }
        // PS_TEXTUREMODES_PROJECT2D 1 and PROJECT3D 2 sample as GX does; CUBEMAP 3 and the rest it cannot
        if ((mode == 1u || mode == 2u || d3d8_ps_cube(tex[s], mode)) && tex[s] != NULL) {
            textures.present |= 1u << s;
            textures.contents[s] = tex[s]->contents;
            if (tex[s]->has_alpha_map) {
                textures.separate_alpha |= 1u << s;
            }
            if (d3d8_ps_cube(tex[s], mode)) {
                textures.cube |= 1u << s; // (its sphere map: texture_cube.c)
            }
        } else if (mode != 1u && mode != 2u) {
            textures.unavailable |= 1u << s;
            state_unsupported(dev, D3D8_UNS_PIXEL_SHADER_TEXTURE, mode);
        }
    }
    // (signed sums that come back to [0, 1] made without registers below 0, which GX's lose: psh_bias.h, as
    // xbox/gpu's nv2a_gx.c tev_setup does; Halo's eight-combiner model programs are not translated otherwise)
    dependent = dependent_lookups(words, modes, tex, &textures);
    if (wl_xbox_psh_unbias(words, unbiased)) {
        memcpy(words, unbiased, sizeof words);
        state_count(dev, D3D8_SC_UNBIASED);
    }
    if (dev->state_rec != NULL) {
        // (a state the device has not kept: its structure's translation from psh_cache.h, as xbox/gpu's nv2a_gx.c
        // takes it; the texture modes in its key)
        D3d8StateCache *c = dev->state_cache;

        if (c->psh == NULL && !c->psh_tried) {
            state_psh_make(dev, c);
        }
        pc = c->psh;
    }
    tries = wl_xbox_psh_translate_tries();
    if (pc != NULL) {
        bool translated;

        prog = wl_xbox_psh_cache_program(pc, words, modes, &textures, &usable, &translated);
    } else {
        usable = wl_xbox_psh_translate(words, &textures, NULL, &own);
    }
    dev->dstats.state_ps_tries += (uint32_t)(wl_xbox_psh_translate_tries() - tries);
    if (!usable) {
        state_unsupported(dev, D3D8_UNS_PIXEL_SHADER, words[WL_XBOX_PSH_COMBINER_COUNT]);
        return false;
    }
    state_count(dev, D3D8_SC_DRAW);
    if (prog->approximate) {
        state_count(dev, D3D8_SC_APPROXIMATE);
    }
    trace[0] = textures.present;
    trace[1] = textures.unavailable;
    trace[2] = prog->tev.stage_count | (uint32_t)prog->texcoords << 8 | (uint32_t)prog->channels << 16;
    trace[3] = prog->approximate ? prog->why_all : 0u;
    state_trace(dev, trace);
    for (s = 0; s < WL_XBOX_PSH_MAX_STAGES; s++) {
        if (prog->indirect[s] != WL_XBOX_PSH_INDIRECT_NONE) {
            state_unsupported(dev, D3D8_UNS_PIXEL_SHADER, 0x1000u + s);
            break;
        }
    }
    if (prog->vertices == WL_XBOX_PSH_VERTICES_BUMPED_REFLECTION && dependent != 0) {
        // (the lookups the program reads: R's coordinate where it samples stage 3, N's texel where it reads v1)
        out->dependent = (uint8_t)(dependent & ((prog->texcoords & 8u ? (unsigned)D3D8_DEP_REFLECT : 0u) |
                                                (prog->channels & 2u ? (unsigned)D3D8_DEP_NORMAL : 0u)));
        state_count(dev, D3D8_SC_DEPENDENT);
    } else if (prog->vertices != WL_XBOX_PSH_VERTICES_PROGRAM) {
        state_unsupported(dev, D3D8_UNS_PIXEL_SHADER, 0x2000u + prog->vertices);
    }
    out->tev = prog->tev;
    out->texcoords = (uint8_t)(prog->texcoords & 0x0Fu);
    out->colors = (prog->channels & 2u) || vertex_fog ? 2 : 1;
    for (s = 0; s < D3D8_STAGES; s++) {
        if (textures.present & (1u << s)) {
            state_bind(dev, s, tex[s], false);
            if (tex[s]->has_alpha_map) {
                state_bind(dev, s, tex[s], true);
            }
        }
    }
    if (vertex_fog) {
        // (the final combiner's fog: the vertex's factor blended in after the program)
        WlTevStage *st = wl_tev_add_stage(&out->tev);
        int slot = wl_tev_konst_slot(&out->tev, d3d8_gx_rgba(dev->rs[WL_D3D8_RS_FOGCOLOR]) | 0xFFu);

        if (st != NULL && slot >= 0) {
            wl_tev_stage_order(st, WL_TEV_NONE, WL_TEV_NONE, WL_TEV_CH_COLOR1A1);
            st->kcsel = wl_tev_kcsel((uint32_t)slot, WL_TEV_K_RGB);
            wl_tev_stage_color(st, WL_TEV_CC_KONST, WL_TEV_CC_CPREV, WL_TEV_CC_RASA, WL_TEV_CC_ZERO, WL_TEV_ADD,
                               WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        } else {
            state_unsupported(dev, D3D8_UNS_PIXEL_SHADER, 0x3000u);
        }
    }
    return true;
}

// The textures of the stages in `stages`, those in `look` looked up (texture.c), the others none, and their
// coordinates' scales
static void combine_textures(WlD3d8Device *dev, D3d8Texture *tex[D3D8_STAGES], D3d8Combine *out, uint32_t stages,
                             uint32_t look) {
    uint32_t s;

    for (s = 0; s < D3D8_STAGES; s++) {
        if ((stages & (1u << s)) == 0) {
            continue;
        }
        tex[s] = (look & (1u << s)) != 0 ? d3d8_texture(dev, s) : NULL;
        out->scale[s][0] = out->scale[s][1] = 1.0f;
        if (tex[s] != NULL && tex[s]->linear) {
            // (a linear texture's coordinates are its texels)
            out->scale[s][0] = 1.0f / (float)tex[s]->width;
            out->scale[s][1] = 1.0f / (float)tex[s]->height;
        }
    }
}

// tev2: a stage's selections it does not read made one value in every program. Halo's programs differ from
// the one GX holds in four of their ~9 stages at an apply (d20), and a twentieth of the calls sent for them set a konst
// selection the stage does not read (no KONST input in that half) or a swap the stage does not read (no rasterised
// colour or texel input): they change nothing drawn. A program made here gets KSEL_1 (wl_tev_add_stage's) where a
// half reads no KONST and swap table 0 where the stage reads no rasterised colour or no texel, so that two programs
// that read the same differ in no other byte of a stage and the apply (gx_shadow.h's plan) sends nothing for it. A
// stage's output is the same for every value of a selection it does not read (GX.pdf's TEV: KONST is an input like
// the others, and the swap tables act only on the inputs they name). The switch d3d8tev2old: the selections as made.
void d3d8_tev2_canon(WlTevProgram *p) {
    unsigned i, k;

    for (i = 0; i < p->stage_count; i++) {
        WlTevStage *st = &p->stages[i];
        bool kc = false, ka = false, ras = false, texel = false;

        for (k = 0; k < 4u; k++) {
            uint8_t c = st->color.in[k], a = st->alpha.in[k];

            kc |= c == WL_TEV_CC_KONST;
            ka |= a == WL_TEV_CA_KONST;
            ras |= c == WL_TEV_CC_RASC || c == WL_TEV_CC_RASA || a == WL_TEV_CA_RASA;
            texel |= c == WL_TEV_CC_TEXC || c == WL_TEV_CC_TEXA || a == WL_TEV_CA_TEXA;
        }
        st->kcsel = kc ? st->kcsel : (uint8_t)WL_TEV_KSEL_1;
        st->kasel = ka ? st->kasel : (uint8_t)WL_TEV_KSEL_1;
        st->ras_swap = ras ? st->ras_swap : 0u;
        st->tex_swap = texel ? st->tex_swap : 0u;
    }
}

// The program made: false when it is the texture stages' for a pixel shader psh.h could not make (not kept). `looked`:
// the stages whose textures tex holds (combine3: the pixel shader's alone; 0xF: all of them)
static bool combine_make(WlD3d8Device *dev, bool vertex_fog, D3d8Combine *out, D3d8Texture *tex[D3D8_STAGES],
                         uint32_t looked) {
    bool ok = true;

    wl_tev_program_init(&out->tev);
    if (dev->ps_on) {
        ok = ps_combine(dev, vertex_fog, out, tex);
        if (ok) {
            if (!dev->tev2_off) {
                d3d8_tev2_canon(&out->tev);
            }
            return true;
        }
        // (a program psh.h cannot make: the texture stages' instead)
        memset(&out->tev, 0, sizeof out->tev);
        wl_tev_program_init(&out->tev);
        out->texcoords = 0;
        out->colors = 1;
        out->dependent = 0;
        if (looked != 0xFu) {
            // (combine3: the stages' textures it reads, every stage's as before, and their kinds again)
            combine_textures(dev, tex, out, ~looked & 0xFu, 0xFu);
            d3d8_combine_kinds(dev, tex, out);
            memcpy(dev->sm_tex, tex, sizeof dev->sm_tex);
        }
    }
    ff_combine(dev, vertex_fog, out, tex);
    if (!dev->tev2_off) {
        d3d8_tev2_canon(&out->tev);
    }
    return ok;
}

// a kept program's other doings done again for this draw (its textures those of the same stages)
static void state_replay(WlD3d8Device *dev, const D3d8StateEntry *e, D3d8Texture *const tex[D3D8_STAGES],
                         D3d8Combine *out) {
    uint32_t s, n;

    out->program = &e->tev; // (out->tev not made)
    out->texcoords = e->texcoords;
    out->colors = e->colors;
    out->dependent = e->dependent;
    for (s = 0; s < D3D8_STAGES; s++) {
        if (e->bind_alpha & (1u << s)) {
            d3d8_texture_bind_alpha(dev, s, s + 4u, tex[s]);
        }
        if (e->bind & (1u << s)) {
            d3d8_texture_bind(dev, s, s, tex[s]);
        }
    }
    for (n = 0; n < e->uns_count; n++) {
        d3d8_unsupported(dev, (D3d8Unsupported)e->uns_what[n], e->uns_value[n]);
    }
    state_counts(dev, e->counts);
    if ((e->counts & D3D8_SC_TRACE) && dev->trace_draws != 0) {
        memcpy(dev->trace_ps, e->trace, sizeof dev->trace_ps);
    }
}

bool d3d8_combine(WlD3d8Device *dev, bool vertex_fog, D3d8Combine *out) {
    D3d8Texture *tex[D3D8_STAGES];
    D3d8StateCache *c = NULL;
    D3d8StateEntry *e = NULL, *set = NULL;
    D3d8StateKey key;
    const D3d8StateKey *kp = &key; // (the key: tev2's kept one, c->cur)
    uint32_t w, hash = 0, read = 0, look = 0xFu;
    bool again;

    out->texcoords = 0;
    out->colors = 1;
    out->dependent = 0;
    if (!dev->state_off) {
        if (dev->state_cache == NULL) {
            dev->state_cache = calloc(1, sizeof *dev->state_cache); // (none: every program made, as before)
        }
        c = dev->state_cache;
    }
    // (no state the program is made from set to another value since the last draw)
    again = c != NULL && c->last != NULL && c->last->stamp != 0 && c->last_gen == dev->state_gen;
    if (!dev->combine3_off) {
        // combine3: the textures of the stages the program reads alone (the last draw's stages while again): Halo's
        // draws leave textures bound on as many stages as they read, each looked up (its watch asked) and stamped
        look = again ? c->last_read : state_read(dev);
    }
    combine_textures(dev, tex, out, 0xFu, look);
    d3d8_combine_kinds(dev, tex, out); // (cube maps and volumes: texture_cube.c)
    memcpy(dev->sm_tex, tex, sizeof dev->sm_tex); // (spheremap: the stages' cube maps, program.c)
    if (c == NULL) {
        (void)combine_make(dev, vertex_fog, out, tex, look);
        dev->dstats.state_unkept++;
        out->program = &out->tev;
        dev->tev_last = NULL;
        wl_tev_apply_unchecked(&out->tev);
        return true;
    }
    // ---- kept: the last draw's when no state was set to another value since (and its textures are of the same
    // kinds), else found by the state, or made into the set's least recently used
    c->clock = c->clock + 1u != 0 ? c->clock + 1u : 1u;
    if (again && c->last_fog == vertex_fog && state_textures(tex, c->last_read) == c->last->key.tex) {
        e = c->last;
        dev->dstats.state_repeated++;
    } else {
        if (dev->combine3_off) {
            hash = state_key(dev, vertex_fog, tex, &key, &read);
        } else if (dev->tev2_off) {
            read = look;
            hash = state_key3(dev, vertex_fog, tex, read, &key);
        } else {
            read = look;
            hash = state_key_tev2(dev, c, vertex_fog, tex, read);
            kp = &c->cur;
        }
        set = c->e[hash & (D3D8_STATE_SETS - 1u)];
        for (w = 0; w < D3D8_STATE_WAYS; w++) {
            if (set[w].stamp != 0 && set[w].hash == hash &&
                (dev->combine3_off ? state_same(&set[w].key, kp) : state_same3(&set[w].key, kp))) {
                e = &set[w];
                break;
            }
        }
        c->last_read = read;
    }
    c->last_gen = dev->state_gen;
    c->last_fog = vertex_fog;
    if (e != NULL) {
        e->stamp = c->clock;
        state_replay(dev, e, tex, out);
        dev->dstats.state_found++;
    } else {
        e = &set[0];
        for (w = 1; w < D3D8_STATE_WAYS; w++) {
            e = set[w].stamp < e->stamp ? &set[w] : e;
        }
        e->stamp = 0;
        e->bind = e->bind_alpha = e->counts = e->uns_count = 0;
        dev->tev_last = NULL; // (the entry's program made again, perhaps the one last applied)
        dev->state_rec = e;
        out->program = &out->tev;
        if (combine_make(dev, vertex_fog, out, tex, look) && e->uns_count <= D3D8_STATE_UNS) {
            e->key = *kp;
            e->hash = hash;
            e->stamp = c->clock;
            e->tev = out->tev;
            out->program = &e->tev;
            e->texcoords = out->texcoords;
            e->colors = out->colors;
            e->dependent = out->dependent;
            dev->dstats.state_made++;
        } else {
            dev->dstats.state_unkept++;
        }
        dev->state_rec = NULL;
    }
    c->last = e;
    // (what GX holds of it not sent again: gx_shadow.h; nothing at all when GX's TEV is as this device's last apply of
    // the same kept program left it: wl_tev_shadow_generation. A texture moved to another map since is followed by
    // its stages' orders at the next primitive, wl_tev_maps_follow, as the apply would have sent them)
    if (out->program == dev->tev_last && dev->tev_gen == wl_tev_shadow_generation()) {
        dev->dstats.applies_held++;
        return true;
    }
    wl_tev_apply_unchecked_ex(out->program, WL_TEV_APPLY_CHANGES);
    if (!dev->combine2_off && out->program != &out->tev) {
        dev->tev_last = out->program;
        dev->tev_gen = wl_tev_shadow_generation();
    } else {
        dev->tev_last = NULL;
    }
    return true;
}
