// SPDX-License-Identifier: MIT
// xbox/d3d8/device: a vertex program keyed by one input register ("particles"). A billboard's program (a
// particle's or a detail object's: Halo's a30 grass and smoke, bd61d04d) reads a table of constants by a0 from one
// streamed register of each vertex (its corner, its sprite's frame, its type) and makes from it, the vertex's other
// streamed registers (its place, its colour) and the draw's registers (a cell's origin and ground plane) a corner
// of a quad turned to the eye: its position is no affine function of v0, so the processor ran the whole program for
// every vertex. But for each value of the key register its every output is an affine function of the others:
//
// - the shape (d3d8_keyed_shape, once a program and declaration): the program walked with each value a set of the
//   streamed components it is an affine function of, the key's components and the registers no stream gives taken as
//   constants; a key register whose every output (the clip-space position as captured, the colours, the fog, the
//   coordinates) is then affine, and for each output whether its coefficients read the key (a product of the key's
//   values and the vertex's: KF_KC) or not.
// - a draw (d3d8_keyed_plan): its distinct keys found (KEYED_MOST at most), the program run for probe vertices of the
//   draw's own registers (each key's at the vertex's components 0; with each component 1 for the outputs whose
//   coefficients the key reads; once for the others' coefficients), which gives each output's affine function
//   exactly for a linear form (as the xf path's probes give its rows); the screen-space conversion checked standard
//   and the clip-space depth alpha w + beta at every probe (a perspective's), so that GX's transform unit makes the
//   position from (x, y, w) as sent, through the rows the plan makes of them.
// - each vertex (d3d8_keyed_vertices): its outputs from its key's base and coefficients, a few multiply-adds, the
//   program not run.
//
// Not to the bit: the processor's rounding of the affine forms (the probes' differences) and GX's of the position;
// the same pixels within a rounding. The switch "d3d8particlesold" (wl_d3d8_set_particles_old) keeps the way before.
#include <math.h>
#include <stddef.h>
#include <string.h>

#include "xbox/d3d8/device/d3d8_internal.h"

enum {
    KF_VARS = 0xFFFFu,  // the affine components (D3d8KeyedShape.var_at) the value is a function of
    KF_KEY = 1u << 16,  // read the key
    KF_KC = 1u << 17,   // a coefficient of an affine component read the key
    KF_NA = 1u << 18,   // not affine in the components
    KF_W = 1u << 19     // (an output's: written)
};
enum {
    KEYED_MOST = 128,       // keys a draw (more: the processor's)
    KEYED_MIN_VERTICES = 64 // fewer: the processor's (the probes cost more than they save)
};
// the outputs' components (D3d8KeyedShape.out): the clip-space position, colours 0 and 1, the fog, the coordinates
enum { KO_CLIP = 0, KO_D0 = 4, KO_D1 = 8, KO_FOG = 12, KO_T = 16 };

// The switch d3d8particlesold (wl_d3d8_set_particles_old, every device's): a keyed program's draw the processor's, as
// before
static bool g_particles_old;
void wl_d3d8_set_particles_old(bool on) {
    if (on && !g_particles_old) {
        WL_LOG_I(D3D8_TAG, "programs keyed by one register (particles) run for every vertex as before (d3d8particlesold)");
    }
    g_particles_old = on;
}

// ---- the shape ----------------------------------------------------------------------------------------

typedef struct KWalk {
    uint32_t r[13][4];
    uint32_t in[D3D8_REGS][4];
    uint32_t a0;
    uint32_t clip[4];
    uint32_t out[D3D8_KEYED_OUTS];
} KWalk;

static uint32_t k_product(uint32_t a, uint32_t b) {
    uint32_t r = a | b;

    if ((a & KF_VARS) && (b & KF_VARS)) {
        r |= KF_NA;
    }
    if (((a & KF_VARS) && (b & KF_KEY)) || ((a & KF_KEY) && (b & KF_VARS))) {
        r |= KF_KC;
    }
    return r;
}

static uint32_t k_nonlinear(uint32_t a) {
    return (a & KF_VARS) ? a | KF_NA : a;
}

static void k_operand(const KWalk *w, const WlXboxVshStepOperand *op, uint32_t out[4]) {
    uint32_t src[4] = {0, 0, 0, 0};
    unsigned c;

    switch (op->file & ~WL_XBOX_VSH_NEGATE) {
    case WL_XBOX_VSH_FILE_TEMPORARY:
        memcpy(src, w->r[op->index <= 12u ? op->index : 0u], sizeof src);
        break;
    case WL_XBOX_VSH_FILE_INPUT:
        memcpy(src, w->in[op->index & 15u], sizeof src);
        break;
    case WL_XBOX_VSH_FILE_RELATIVE:
        // (a constant at an index the key chose: of the key; of a component: not affine)
        src[0] = src[1] = src[2] = src[3] = k_nonlinear(w->a0);
        break;
    default:
        break;
    }
    for (c = 0; c < 4; c++) {
        out[c] = src[(op->swizzle >> (2u * c)) & 3u];
    }
}

static void k_write(uint32_t *to, const uint32_t v[4], unsigned mask, uint32_t extra) {
    unsigned c;

    for (c = 0; c < 4; c++) {
        if (mask & (8u >> c)) {
            to[c] = v[c] | extra;
        }
    }
}

// the program walked (vsh.c's analyze's way, with the key and the products of the key's values and the components)
static void k_walk(const WlXboxVshProgram *program, KWalk *w) {
    unsigned long i;
    unsigned c, k;

    for (i = 0; i < program->count; i++) {
        const WlXboxVshStep *s = &program->steps[i];
        uint32_t a[4], b[4], cc[4], mac[4] = {0, 0, 0, 0}, ilu[4] = {0, 0, 0, 0}, sum;

        k_operand(w, &s->operands[0], a);
        k_operand(w, &s->operands[1], b);
        k_operand(w, &s->operands[2], cc);
        switch (s->mac) {
        case 1: // mov
        case 13: // arl
            memcpy(mac, a, sizeof mac);
            break;
        case 2: // mul
            for (c = 0; c < 4; c++) {
                mac[c] = k_product(a[c], b[c]);
            }
            break;
        case 3: // add
            for (c = 0; c < 4; c++) {
                mac[c] = a[c] | cc[c];
            }
            break;
        case 4: // mad
            for (c = 0; c < 4; c++) {
                mac[c] = k_product(a[c], b[c]) | cc[c];
            }
            break;
        case 5: // dp3
        case 6: // dph
        case 7: // dp4
            sum = 0;
            for (k = 0; k < (s->mac == 7 ? 4u : 3u); k++) {
                sum |= k_product(a[k], b[k]);
            }
            sum |= s->mac == 6 ? b[3] : 0u;
            mac[0] = mac[1] = mac[2] = mac[3] = sum;
            break;
        case 0:
            break;
        default: // dst, min, max, slt, sge
            for (c = 0; c < 4; c++) {
                mac[c] = k_nonlinear(a[c] | b[c] | a[0] | a[1] | a[2] | a[3] | b[0] | b[1] | b[2] | b[3]);
            }
            break;
        }
        switch (s->ilu) {
        case 0:
            break;
        case 1: // mov
            memcpy(ilu, cc, sizeof ilu);
            break;
        case 7: // lit
            ilu[0] = ilu[1] = ilu[2] = ilu[3] = k_nonlinear(cc[0] | cc[1] | cc[3]);
            break;
        default: // rcp, rcc, rsq, exp, log
            ilu[0] = ilu[1] = ilu[2] = ilu[3] = k_nonlinear(cc[0]);
            break;
        }
        if (s->flags & WL_XBOX_VSH_STEP_CAPTURES_CLIP) {
            memcpy(w->clip, w->r[12], sizeof w->clip); // (the position before the screen-space conversion)
        }
        if (s->flags & WL_XBOX_VSH_STEP_ARL) {
            w->a0 = k_nonlinear(mac[0]);
        } else if (s->mac_mask) {
            k_write(w->r[s->mac_register <= 12u ? s->mac_register : 0u], mac, s->mac_mask, 0u);
        }
        if (s->ilu_mask) {
            k_write(w->r[s->ilu_register <= 12u ? s->ilu_register : 0u], ilu, s->ilu_mask, 0u);
        }
        if (s->output != WL_XBOX_VSH_TO_NONE) {
            const uint32_t *v = (s->flags & WL_XBOX_VSH_STEP_FROM_ILU) ? ilu : mac;
            int at = s->output == WL_XBOX_VSH_TO_D0    ? KO_D0
                     : s->output == WL_XBOX_VSH_TO_D1  ? KO_D1
                     : s->output == WL_XBOX_VSH_TO_FOG ? KO_FOG
                     : s->output >= WL_XBOX_VSH_TO_T0 && s->output < WL_XBOX_VSH_TO_T0 + 4
                         ? KO_T + 4 * (s->output - WL_XBOX_VSH_TO_T0)
                         : -1; // (the position: its clip-space form; the back colours and the point size not read)

            if (s->output == WL_XBOX_VSH_TO_POSITION) {
                k_write(w->r[12], v, s->output_mask, 0u); // (oPos is r12: vsh.c's interpret)
            } else if (at >= 0) {
                k_write(&w->out[at], v, s->output == WL_XBOX_VSH_TO_FOG ? (s->output_mask & 8u) : s->output_mask,
                        KF_W);
            }
        }
    }
}

// the components the declaration streams v[r] with (program.c's streamed_components)
static unsigned k_components(const D3d8Decl *decl, unsigned r) {
    uint32_t i;
    unsigned n = 0;

    for (i = 0; i < decl->count; i++) {
        if (decl->el[i].reg == r) {
            n = decl->el[i].type == D3D8_VSDT_FLOAT2H ? 4u : (decl->el[i].type >> 4) & 0xFu;
        }
    }
    return n;
}

// the program's shape with v[key] the key (the registers the declaration does not stream the same at every vertex
// of a draw); false: not keyed by it
static bool k_shape_with(const WlXboxVshProgram *program, const D3d8Decl *decl, unsigned key, D3d8KeyedShape *ks) {
    KWalk w;
    unsigned r, c, n;
    uint32_t key_reach = 0;

    memset(&w, 0, sizeof w);
    memset(ks, 0, sizeof *ks);
    for (r = 0; r < D3D8_REGS; r++) {
        if (!(decl->regs >> r & 1u)) {
            continue; // (the same at every vertex: a constant)
        }
        n = k_components(decl, r);
        for (c = 0; c < 4; c++) {
            if (r == key) {
                w.in[r][c] = KF_KEY;
                if (c < n && ks->key_words < 4u) {
                    ks->key_at[ks->key_words++] = (uint8_t)(4u * r + c);
                }
            } else if (c < n) {
                if (ks->vars >= D3D8_KEYED_VARS) {
                    return false;
                }
                w.in[r][c] = 1u << ks->vars;
                ks->var_at[ks->vars++] = (uint8_t)(4u * r + c);
            }
        }
    }
    if (ks->key_words == 0) {
        return false;
    }
    k_walk(program, &w);
    for (c = 0; c < 4; c++) {
        if (w.clip[c] & KF_NA) {
            return false;
        }
        key_reach |= w.clip[c];
        ks->out[KO_CLIP + c] = w.clip[c] | KF_W;
    }
    if (!(key_reach & KF_KEY)) {
        return false; // (the position not the key's: an affine program's, the xf path's)
    }
    for (c = KO_D0; c < D3D8_KEYED_OUTS; c++) {
        if ((w.out[c] & KF_W) && (w.out[c] & KF_NA)) {
            return false;
        }
        ks->out[c] = w.out[c];
    }
    ks->key = (uint8_t)key;
    ks->reads = (uint16_t)wl_xbox_vsh_inputs_read(program, WL_XBOX_VSH_LIVE_ALL);
    ks->ok = 1;
    return true;
}

void d3d8_keyed_shape(const WlXboxVshProgram *program, const D3d8Decl *decl, D3d8KeyedShape *ks) {
    D3d8KeyedShape best, one;
    unsigned r;

    memset(&best, 0, sizeof best);
    memset(ks, 0, sizeof *ks);
    if (!program->captures_clip) {
        return;
    }
    // (the streamed register of fewest components that keys it)
    for (r = 0; r < D3D8_REGS; r++) {
        if ((decl->regs >> r & 1u) && k_shape_with(program, decl, r, &one) &&
            (!best.ok || one.key_words < best.key_words)) {
            best = one;
        }
    }
    *ks = best;
}

// ---- a draw -------------------------------------------------------------------------------------------

typedef uint32_t k_word __attribute__((may_alias));

static inline uint32_t k_hash(const uint32_t w[4]) {
    uint32_t h = w[0] * 0x9E3779B1u ^ w[1] * 0x85EBCA77u ^ w[2] * 0xC2B2AE3Du ^ w[3] * 0x27D4EB2Fu;

    return (h ^ (h >> 15)) & (D3D8_KEYED_BUCKETS - 1u);
}

// the float offset of output component o in WlXboxVshOutput
static unsigned k_offset(unsigned o) {
    const size_t f = sizeof(float);

    if (o < KO_D0) {
        return (unsigned)(offsetof(WlXboxVshOutput, clip) / f) + o;
    }
    if (o < KO_D1) {
        return (unsigned)(offsetof(WlXboxVshOutput, d0) / f) + o - KO_D0;
    }
    if (o < KO_FOG) {
        return (unsigned)(offsetof(WlXboxVshOutput, d1) / f) + o - KO_D1;
    }
    if (o < KO_T) {
        return (unsigned)(offsetof(WlXboxVshOutput, fog) / f);
    }
    return (unsigned)(offsetof(WlXboxVshOutput, t) / f) + o - KO_T;
}

static inline float k_out(const WlXboxVshOutput *o, unsigned at) {
    float f;

    memcpy(&f, (const char *)o + at * sizeof(float), sizeof f);
    return f;
}

static unsigned k_count(uint32_t mask) {
    unsigned n = 0;

    for (; mask != 0; mask &= mask - 1u) {
        n++;
    }
    return n;
}

static bool k_refused(WlD3d8Device *dev, uint32_t *why) {
    (*why)++;
    dev->keyed.draw = 0;
    return false;
}

bool d3d8_keyed_on(const WlD3d8Device *dev) {
    return !g_particles_old && dev->vs != NULL && dev->vs->shape.keyed.ok;
}

static bool keyed_plan_new(WlD3d8Device *dev, uint32_t m, D3d8ProgramProbe *p);

// (planmemo: keyed_plan_new's, the same numbers; d3d8planmemoold: this, as before)
static bool keyed_plan_old(WlD3d8Device *dev, uint32_t m, D3d8ProgramProbe *p) {
    const D3d8KeyedShape *ks = &dev->vs->shape.keyed;
    const WlXboxVshProgram *prog = dev->vs->program;
    D3d8Keyed *k = &dev->keyed;
    const float *s = dev->constants[WL_XBOX_VSH_CONSTANT_BIAS - 38], *t = dev->constants[WL_XBOX_VSH_CONSTANT_BIAS - 37];
    uint32_t i, j, o, keys = 0, shared = 0, kcv = 0, nq, ns, probes, at, checked = 0;
    uint8_t q_of[D3D8_KEYED_VARS], s_of[D3D8_KEYED_VARS], q_at[D3D8_KEYED_VARS], s_at[D3D8_KEYED_VARS];
    uint8_t rd[D3D8_REGS], nrd = 0;
    float rows[4][4], alpha, beta, big = 0.0f, zs = dev->zscale;
    uint32_t lo = 0, hi = 0;

    if (m < KEYED_MIN_VERTICES) {
        return k_refused(dev, &dev->dstats.keyed_cpu_few);
    }
    k->slot = d3d8_grow(dev, k->slot, &k->slot_cap, m, sizeof *k->slot, false);
    if (k->slot == NULL) {
        return k_refused(dev, &dev->dstats.keyed_cpu_many);
    }
    // the draw's keys: each vertex's slot (a hash of the key's words, then the words compared)
    memset(k->bucket, 0, sizeof k->bucket);
    for (i = 0; i < m && ks->key_words == 1u; i++) {
        // (a key of one word, a SHORT1's: its word alone hashed and compared)
        const uint32_t w0 = ((const k_word *)dev->inputs[i])[ks->key_at[0]];
        uint32_t h = (w0 * 0x9E3779B1u) >> 24, slot;

        for (;;) {
            slot = k->bucket[h];
            if (slot == 0) {
                if (keys == KEYED_MOST) {
                    return k_refused(dev, &dev->dstats.keyed_cpu_many);
                }
                k->words[keys][0] = w0;
                k->words[keys][1] = k->words[keys][2] = k->words[keys][3] = 0u;
                k->rep[keys] = i;
                k->bucket[h] = (uint8_t)++keys;
                slot = keys;
                break;
            }
            if (k->words[slot - 1u][0] == w0) {
                break;
            }
            h = (h + 1u) & (D3D8_KEYED_BUCKETS - 1u);
        }
        k->slot[i] = (uint8_t)(slot - 1u);
    }
    for (i = ks->key_words == 1u ? m : 0u; i < m; i++) {
        const k_word *v = (const k_word *)dev->inputs[i];
        uint32_t w[4] = {v[ks->key_at[0]], ks->key_words > 1u ? v[ks->key_at[1]] : 0u,
                         ks->key_words > 2u ? v[ks->key_at[2]] : 0u, ks->key_words > 3u ? v[ks->key_at[3]] : 0u};
        uint32_t h = k_hash(w), slot;

        for (;;) {
            slot = k->bucket[h];
            if (slot == 0) {
                if (keys == KEYED_MOST) {
                    return k_refused(dev, &dev->dstats.keyed_cpu_many);
                }
                memcpy(k->words[keys], w, sizeof w);
                k->rep[keys] = i;
                k->bucket[h] = (uint8_t)++keys;
                slot = keys;
                break;
            }
            if (memcmp(k->words[slot - 1u], w, sizeof w) == 0) {
                break;
            }
            h = (h + 1u) & (D3D8_KEYED_BUCKETS - 1u);
        }
        k->slot[i] = (uint8_t)(slot - 1u);
    }
    // the outputs the program writes; the components their coefficients read, the key's (q) or not (s)
    k->outs = 0;
    for (o = 0; o < D3D8_KEYED_OUTS; o++) {
        if (ks->out[o] & KF_W) {
            if (ks->out[o] & KF_KC) {
                kcv |= ks->out[o] & KF_VARS;
            } else {
                shared |= ks->out[o] & KF_VARS;
            }
        }
    }
    nq = k_count(kcv);
    ns = k_count(shared);
    probes = keys * (1u + nq) + ns;
    if (2u * probes > m) {
        return k_refused(dev, &dev->dstats.keyed_cpu_many); // (the probes cost more than they save)
    }
    for (j = 0, i = 0, at = 0; j < ks->vars; j++) {
        if (kcv >> j & 1u) {
            q_at[i] = (uint8_t)j;
        }
        if (shared >> j & 1u) {
            s_at[at] = (uint8_t)j;
        }
        q_of[j] = (uint8_t)((kcv >> j & 1u) ? i++ : 0xFFu);
        s_of[j] = (uint8_t)((shared >> j & 1u) ? at++ : 0xFFu);
    }
    k->probe_in = d3d8_grow(dev, k->probe_in, &k->probe_in_cap, probes, sizeof *k->probe_in, false);
    k->probe_out = k->probe_in != NULL ? d3d8_grow(dev, k->probe_out, &k->probe_out_cap, probes, sizeof *k->probe_out,
                                                   false)
                                       : NULL;
    if (k->probe_out == NULL) {
        return k_refused(dev, &dev->dstats.keyed_cpu_many);
    }
    // each key's probes: its first vertex's registers, the affine components 0, then each of q 1; then key 0's with
    // each of s 1
    for (j = 0; j < D3D8_REGS; j++) {
        if (ks->reads >> j & 1u) {
            rd[nrd++] = (uint8_t)j;
        }
    }
    for (i = 0; i < probes; i++) {
        // (a key's base: its first vertex's registers the program reads, the affine components 0; its directions and
        // the draw's (key 0's) copies of a base with one component 1)
        const bool own = i < keys * (1u + nq);
        const uint32_t e = own ? i % (1u + nq) : 1u + nq, from_at = own ? i - e : 0u;
        float *v = &k->probe_in[i][0][0];

        for (j = 0; j < nrd; j++) {
            const k_word *from = e == 0u ? (const k_word *)dev->inputs[k->rep[i / (1u + nq)]][rd[j]]
                                         : (const k_word *)k->probe_in[from_at][rd[j]];
            k_word *to = (k_word *)k->probe_in[i][rd[j]];

            to[0] = from[0];
            to[1] = from[1];
            to[2] = from[2];
            to[3] = from[3];
        }
        if (e == 0u) {
            for (j = 0; j < ks->vars; j++) {
                v[ks->var_at[j]] = 0.0f;
            }
        } else {
            v[ks->var_at[own ? q_at[e - 1u] : s_at[i - keys * (1u + nq)]]] = 1.0f;
        }
    }
    wl_xbox_vsh_run_batch(prog, (const float (*)[4])dev->constants,
                          (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])k->probe_in,
                          probes, d3d8_f(dev->rs[WL_D3D8_RS_POINTSIZE]), k->probe_out, WL_XBOX_VSH_LIVE_ALL, dev->work);
    dev->dstats.keyed_probes += probes;
    // the screen-space conversion the standard one at every probe (as probe_make checks it), and the clip-space depth
    // alpha w + beta (a perspective's: GX's depth from w)
    for (i = 0; i < probes; i++) {
        const WlXboxVshOutput *po = &k->probe_out[i];

        if (!po->clip_captured) {
            return k_refused(dev, &dev->dstats.keyed_cpu_check);
        }
        if (checked < 8u && fabsf(po->clip[3]) > 1e-6f) {
            float w = po->clip[3];

            for (o = 0; o < 3; o++) {
                float want = po->clip[o] * s[o] / w + t[o], got = po->position[o];

                if (!(fabsf(got - want) <= 1e-4f * (fabsf(got) + fabsf(want)) + 1e-3f)) {
                    return k_refused(dev, &dev->dstats.keyed_cpu_check);
                }
            }
            checked++;
        }
        if (fabsf(po->clip[3] - k->probe_out[lo].clip[3]) > fabsf(k->probe_out[hi].clip[3] - k->probe_out[lo].clip[3])) {
            hi = i;
        }
        big = fabsf(po->clip[2]) > big ? fabsf(po->clip[2]) : big;
        big = fabsf(po->clip[3]) > big ? fabsf(po->clip[3]) : big;
    }
    if (checked == 0 || !(fabsf(k->probe_out[hi].clip[3] - k->probe_out[lo].clip[3]) > 1e-6f * big)) {
        return k_refused(dev, &dev->dstats.keyed_cpu_check);
    }
    alpha = (k->probe_out[hi].clip[2] - k->probe_out[lo].clip[2]) / (k->probe_out[hi].clip[3] - k->probe_out[lo].clip[3]);
    beta = k->probe_out[lo].clip[2] - alpha * k->probe_out[lo].clip[3];
    for (i = 0; i < probes; i++) {
        const WlXboxVshOutput *po = &k->probe_out[i];

        if (fabsf(po->clip[2] - (alpha * po->clip[3] + beta)) > 1e-5f * big * (1.0f + fabsf(alpha))) {
            return k_refused(dev, &dev->dstats.keyed_cpu_check);
        }
    }
    // the tables: each key's bases (every output's but the depth: one the program does not write its default, as a
    // run leaves it) then its coefficients of q; the coefficients of s (key 0's)
    k->outs = 0;
    k->kc_terms = 0;
    k->s_terms = 0;
    for (o = 0; o < D3D8_KEYED_OUTS; o++) {
        uint32_t f = ks->out[o];

        if ((o > KO_FOG && o < KO_T) || o == KO_CLIP + 2u) {
            continue; // (no output there; the depth GX's from w)
        }
        k->out_at[k->outs] = (uint8_t)o;
        k->out_off[k->outs] = (uint8_t)k_offset(o);
        k->out_kc[k->outs] = (uint8_t)k->kc_terms;
        k->out_s[k->outs] = (uint8_t)k->s_terms;
        for (j = 0; j < ks->vars; j++) {
            if (!(f >> j & 1u)) {
                continue;
            }
            if (f & KF_KC) {
                k->kc_var[k->kc_terms++] = (uint8_t)j;
            } else {
                // (key 0's base and its probe of component j: the coefficient; 0 exactly where none)
                float c = k_out(&k->probe_out[keys * (1u + nq) + s_of[j]], k->out_off[k->outs]) -
                          k_out(&k->probe_out[0], k->out_off[k->outs]);

                if (c != 0.0f) {
                    k->s_var[k->s_terms] = (uint8_t)j;
                    k->s_coef[k->s_terms++] = c;
                }
            }
        }
        k->outs++;
    }
    k->out_kc[k->outs] = (uint8_t)k->kc_terms;
    k->out_s[k->outs] = (uint8_t)k->s_terms;
    k->stride = k->outs + k->kc_terms;
    k->table = d3d8_grow(dev, k->table, &k->table_cap, keys * k->stride, sizeof *k->table, false);
    if (k->table == NULL) {
        return k_refused(dev, &dev->dstats.keyed_cpu_many);
    }
    for (i = 0; i < keys; i++) {
        const WlXboxVshOutput *base = &k->probe_out[i * (1u + nq)];
        float *row = k->table + (size_t)i * k->stride;

        for (o = 0; o < k->outs; o++) {
            row[o] = k_out(base, k->out_off[o]);
            for (j = k->out_kc[o]; j < k->out_kc[o + 1u]; j++) {
                row[k->outs + j] = k_out(&k->probe_out[i * (1u + nq) + 1u + q_of[k->kc_var[j]]], k->out_off[o]) -
                                   row[o];
            }
        }
    }
    // (an output of no terms the same for every key: filled at each vertex without a lookup)
    for (o = 0; o < k->outs; o++) {
        bool same = k->out_s[o] == k->out_s[o + 1u] && k->out_kc[o] == k->out_kc[o + 1u];

        for (i = 1; i < keys && same; i++) {
            same = memcmp(&k->table[(size_t)i * k->stride + o], &k->table[o], sizeof(float)) == 0;
        }
        k->out_same[o] = same ? 1u : 0u;
    }
    // GX's position: (x, y, w) as sent, its clip-space (x, y, alpha w + beta, w): the plan's perspective rows
    memset(rows, 0, sizeof rows);
    rows[0][0] = 1.0f;
    rows[1][1] = 1.0f;
    rows[2][2] = alpha;
    rows[2][3] = beta;
    rows[3][2] = 1.0f;
    memset(p, 0, sizeof *p);
    p->a = (s[2] * alpha + t[2]) / zs;
    p->b = s[2] * beta / zs;
    for (o = 0; o < 4; o++) {
        p->pos[0][o] = rows[0][o] * s[0] + rows[3][o] * t[0];
        p->pos[1][o] = rows[1][o] * s[1] + rows[3][o] * t[1];
        p->pos[2][o] = -rows[3][o];
    }
    p->perspective = true;
    p->ok = true;
    k->keys = keys;
    k->draw = dev->draw;
    dev->dstats.keyed_draws++;
    dev->dstats.keyed_vertices += m;
    dev->dstats.keyed_keys += keys;
    return true;
}

// ---- planmemo: a draw's plan with less work, to the bit ----------------------------------------
// keyed_plan_old's probes, checks and tables, the same numbers in the same order, less work around them: the shape's
// layout (the probes' kinds, the registers the program reads, each output's place in the tables and its key's terms)
// made once while the shape is the same (its bytes compared at each draw: a few dozen words), the keys' slots found
// with the tables in locals (a byte's store reloads nothing), the probes' inputs and the tables made a key at a time
// (no division a probe), the probes' outputs read as the floats they are (not through a copy), and each key term's
// probe found once. The switch "d3d8planmemoold" keeps keyed_plan_old.

typedef float k_float __attribute__((may_alias));

typedef struct KLayout {
    bool made;
    D3d8KeyedShape shape; // (the shape it was made from, compared whole)
    uint32_t nq, ns, nrd, outs, kc_terms;
    uint8_t q_at[D3D8_KEYED_VARS], s_at[D3D8_KEYED_VARS]; // the q-probes' and s-probes' components, in order
    uint8_t s_of[D3D8_KEYED_VARS];                        // each shared component's s-probe
    uint8_t rd[D3D8_REGS];                                // the registers the program reads
    uint8_t out_at[D3D8_KEYED_OUTS], out_off[D3D8_KEYED_OUTS], out_kc[D3D8_KEYED_OUTS + 1];
    uint16_t out_sv[D3D8_KEYED_OUTS];                     // each output's shared components (bit j: var j)
    uint8_t kc_var[D3D8_KEYED_OUTS * D3D8_KEYED_VARS];    // each key term's component
    uint8_t kc_q[D3D8_KEYED_OUTS * D3D8_KEYED_VARS];      // ... and its probe after the key's base (1 + its q)
    // planmemo2: the layout's number (D3d8Keyed.pm_gen), the components of the registers read that are neither the
    // key's nor affine (no vertex streams them: the same at every vertex of a draw), and whether the key's register is
    // read (else the probes are not kept)
    uint32_t gen, ntm;
    uint8_t tm_at[4 * D3D8_REGS];
    bool memo;
} KLayout;
static KLayout g_klayout;
static uint32_t g_klayout_gen;

// the shape's layout, as keyed_plan_old makes it at each draw
static const KLayout *k_layout(const D3d8KeyedShape *ks) {
    KLayout *l = &g_klayout;
    uint8_t q_of[D3D8_KEYED_VARS];
    uint32_t o, j, i = 0, at = 0, kcv = 0, shared = 0;

    if (l->made && memcmp(&l->shape, ks, sizeof *ks) == 0) {
        return l;
    }
    memset(l, 0, sizeof *l);
    l->shape = *ks;
    for (o = 0; o < D3D8_KEYED_OUTS; o++) {
        if (ks->out[o] & KF_W) {
            if (ks->out[o] & KF_KC) {
                kcv |= ks->out[o] & KF_VARS;
            } else {
                shared |= ks->out[o] & KF_VARS;
            }
        }
    }
    l->nq = k_count(kcv);
    l->ns = k_count(shared);
    for (j = 0; j < ks->vars; j++) {
        if (kcv >> j & 1u) {
            l->q_at[i] = (uint8_t)j;
        }
        if (shared >> j & 1u) {
            l->s_at[at] = (uint8_t)j;
        }
        q_of[j] = (uint8_t)((kcv >> j & 1u) ? i++ : 0xFFu);
        l->s_of[j] = (uint8_t)((shared >> j & 1u) ? at++ : 0xFFu);
    }
    for (j = 0; j < D3D8_REGS; j++) {
        if (ks->reads >> j & 1u) {
            l->rd[l->nrd++] = (uint8_t)j;
        }
    }
    for (o = 0; o < D3D8_KEYED_OUTS; o++) {
        const uint32_t f = ks->out[o];

        if ((o > KO_FOG && o < KO_T) || o == KO_CLIP + 2u) {
            continue; // (no output there; the depth GX's from w)
        }
        l->out_at[l->outs] = (uint8_t)o;
        l->out_off[l->outs] = (uint8_t)k_offset(o);
        l->out_kc[l->outs] = (uint8_t)l->kc_terms;
        for (j = 0; j < ks->vars; j++) {
            if (!(f >> j & 1u)) {
                continue;
            }
            if (f & KF_KC) {
                l->kc_var[l->kc_terms] = (uint8_t)j;
                l->kc_q[l->kc_terms++] = (uint8_t)(1u + q_of[j]);
            } else {
                l->out_sv[l->outs] |= (uint16_t)(1u << j);
            }
        }
        l->outs++;
    }
    l->out_kc[l->outs] = (uint8_t)l->kc_terms;
    // (planmemo2: the template, each read register's components neither affine nor the key's)
    {
        uint8_t kind[4 * D3D8_REGS];

        memset(kind, 0, sizeof kind);
        for (j = 0; j < ks->vars; j++) {
            kind[ks->var_at[j]] = 1;
        }
        for (j = 0; j < ks->key_words; j++) {
            kind[ks->key_at[j]] = 2;
        }
        for (j = 0; j < l->nrd; j++) {
            for (o = 0; o < 4; o++) {
                if (kind[4u * l->rd[j] + o] == 0) {
                    l->tm_at[l->ntm++] = (uint8_t)(4u * l->rd[j] + o);
                }
            }
        }
        l->memo = (ks->reads >> ks->key & 1u) != 0;
    }
    l->gen = ++g_klayout_gen;
    l->made = true;
    return l;
}

// planmemo2: whether probe_in holds the probes of an earlier draw of this layout: the same block, and the template
// (the components the declaration streams not: the same at every vertex) as vertex 0's now
static bool k_probes_kept(const D3d8Keyed *k, const KLayout *l, const k_word *v0) {
    const k_word *b = (const k_word *)(const void *)k->probe_in[0];
    uint32_t t;

    if (!l->memo || k->pm_keys == 0 || k->pm_in != (const void *)k->probe_in || k->pm_cap != k->probe_in_cap ||
        k->pm_gen != l->gen) {
        return false;
    }
    for (t = 0; t < l->ntm; t++) {
        if (b[l->tm_at[t]] != v0[l->tm_at[t]]) {
            return false;
        }
    }
    return true;
}

// each vertex's slot of a key of one word (keyed_plan_old's first loop: the same keys, slots and first vertices);
// false: more than KEYED_MOST keys
static bool k_slots_one(D3d8Keyed *k, const k_word *in, unsigned at, uint32_t m, uint32_t *count) {
    uint8_t *const slot = k->slot, *const bucket = k->bucket;
    uint32_t(*const words)[4] = k->words;
    uint32_t *const rep = k->rep;
    uint32_t i, keys = 0;

    memset(bucket, 0, sizeof k->bucket);
    for (i = 0; i < m; i++, in += D3D8_REGS * 4u) {
        const uint32_t w0 = in[at];
        uint32_t h = (w0 * 0x9E3779B1u) >> 24, e;

        while ((e = bucket[h]) != 0 && words[e - 1u][0] != w0) {
            h = (h + 1u) & (D3D8_KEYED_BUCKETS - 1u);
        }
        if (e == 0) {
            if (keys == KEYED_MOST) {
                return false;
            }
            words[keys][0] = w0;
            words[keys][1] = words[keys][2] = words[keys][3] = 0u;
            rep[keys] = i;
            e = ++keys;
            bucket[h] = (uint8_t)e;
        }
        slot[i] = (uint8_t)(e - 1u);
    }
    *count = keys;
    return true;
}

// ... of a key of more words (keyed_plan_old's second loop)
static bool k_slots(D3d8Keyed *k, const k_word *in, const D3d8KeyedShape *ks, uint32_t m, uint32_t *count) {
    uint8_t *const slot = k->slot, *const bucket = k->bucket;
    uint32_t(*const words)[4] = k->words;
    uint32_t *const rep = k->rep;
    const unsigned n = ks->key_words, a0 = ks->key_at[0], a1 = ks->key_at[n > 1u ? 1u : 0u];
    const unsigned a2 = ks->key_at[n > 2u ? 2u : 0u], a3 = ks->key_at[n > 3u ? 3u : 0u];
    uint32_t i, keys = 0;

    memset(bucket, 0, sizeof k->bucket);
    for (i = 0; i < m; i++, in += D3D8_REGS * 4u) {
        const uint32_t w[4] = {in[a0], n > 1u ? in[a1] : 0u, n > 2u ? in[a2] : 0u, n > 3u ? in[a3] : 0u};
        uint32_t h = k_hash(w), e;

        while ((e = bucket[h]) != 0 && (words[e - 1u][0] != w[0] || words[e - 1u][1] != w[1] ||
                                        words[e - 1u][2] != w[2] || words[e - 1u][3] != w[3])) {
            h = (h + 1u) & (D3D8_KEYED_BUCKETS - 1u);
        }
        if (e == 0) {
            if (keys == KEYED_MOST) {
                return false;
            }
            words[keys][0] = w[0];
            words[keys][1] = w[1];
            words[keys][2] = w[2];
            words[keys][3] = w[3];
            rep[keys] = i;
            e = ++keys;
            bucket[h] = (uint8_t)e;
        }
        slot[i] = (uint8_t)(e - 1u);
    }
    *count = keys;
    return true;
}

// the registers rd[0..n-1] of one probe's inputs copied into another's
static inline void k_copy_regs(float (*to)[4], const float (*from)[4], const uint8_t *rd, unsigned n) {
    unsigned j;

    for (j = 0; j < n; j++) {
        const k_word *f = (const k_word *)from[rd[j]];
        k_word *d = (k_word *)to[rd[j]];

        d[0] = f[0];
        d[1] = f[1];
        d[2] = f[2];
        d[3] = f[3];
    }
}

static bool keyed_plan_new(WlD3d8Device *dev, uint32_t m, D3d8ProgramProbe *p) {
    const D3d8KeyedShape *ks = &dev->vs->shape.keyed;
    const WlXboxVshProgram *prog = dev->vs->program;
    D3d8Keyed *k = &dev->keyed;
    const float *s = dev->constants[WL_XBOX_VSH_CONSTANT_BIAS - 38], *t = dev->constants[WL_XBOX_VSH_CONSTANT_BIAS - 37];
    const KLayout *l;
    uint32_t i, j, e, o, keys = 0, nq, ns, per, probes, checked = 0, outs, stride, nv;
    float rows[4][4], alpha, beta, big = 0.0f, zs = dev->zscale;
    uint32_t lo = 0, hi = 0;
    uint8_t vary[D3D8_KEYED_OUTS];
    bool kept, s_again;
    D3d8PmView pv;
    int st;

    if (m < KEYED_MIN_VERTICES) {
        return k_refused(dev, &dev->dstats.keyed_cpu_few);
    }
    k->slot = d3d8_grow(dev, k->slot, &k->slot_cap, m, sizeof *k->slot, false);
    if (k->slot == NULL) {
        return k_refused(dev, &dev->dstats.keyed_cpu_many);
    }
    // the draw's keys: each vertex's slot (planmemo2: kept by the draw's source where its bytes did not change,
    // program.c d3d8_pm_find: the slots, each key's words and first vertex copied)
    st = d3d8_pm_find(dev, m, D3D8_PM_KEYED, &pv);
    if (st >= 0 && (pv.flags & D3D8_PM_MANY)) {
        return k_refused(dev, &dev->dstats.keyed_cpu_many);
    }
    if (st == 1 && pv.keys <= KEYED_MOST && pv.words == 5u * pv.keys) {
        keys = pv.keys;
        memcpy(k->slot, pv.slot, m);
        memcpy(k->words, pv.data, 16u * keys);
        memcpy(k->rep, pv.data + 4u * keys, 4u * keys);
    } else if (!(ks->key_words == 1u ? k_slots_one(k, (const k_word *)(const void *)dev->inputs, ks->key_at[0], m, &keys)
                                     : k_slots(k, (const k_word *)(const void *)dev->inputs, ks, m, &keys))) {
        d3d8_pm_set_flags(dev, m, D3D8_PM_MANY);
        return k_refused(dev, &dev->dstats.keyed_cpu_many);
    } else if (st == 0) {
        uint32_t data[5u * KEYED_MOST];

        memcpy(data, k->words, 16u * keys);
        memcpy(data + 4u * keys, k->rep, 4u * keys);
        d3d8_pm_keep(dev, m, k->slot, data, 5u * keys, keys, 0);
    }
    l = k_layout(ks);
    nq = l->nq;
    ns = l->ns;
    per = 1u + nq;
    probes = keys * per + ns;
    if (2u * probes > m) {
        return k_refused(dev, &dev->dstats.keyed_cpu_many); // (the probes cost more than they save)
    }
    k->probe_in = d3d8_grow(dev, k->probe_in, &k->probe_in_cap, probes, sizeof *k->probe_in, false);
    k->probe_out = k->probe_in != NULL ? d3d8_grow(dev, k->probe_out, &k->probe_out_cap, probes, sizeof *k->probe_out,
                                                   false)
                                       : NULL;
    if (k->probe_out == NULL) {
        return k_refused(dev, &dev->dstats.keyed_cpu_many);
    }
    // each key's probes: its first vertex's registers, the affine components 0, then each of q 1; then key 0's with
    // each of s 1 (planmemo2: those of the draw before kept while the layout, the block and the template are the
    // same: a key's probes made again only where its words changed, its words alone; the s-probes when key 0's or the
    // count did)
    kept = k_probes_kept(k, l, (const k_word *)(const void *)dev->inputs[0]);
    s_again = !kept || keys != k->pm_keys;
    for (i = 0; i < keys; i++) {
        float(*base)[4] = k->probe_in[i * per];
        float *const bv = &base[0][0];

        if (kept && i < k->pm_keys) {
            const k_word *bw = (const k_word *)(const void *)bv;
            bool same = true;

            for (j = 0; j < ks->key_words; j++) {
                same = same && bw[ks->key_at[j]] == k->words[i][j];
            }
            if (same) {
                continue;
            }
            for (e = 0; e < per; e++) {
                k_word *qw = (k_word *)(void *)&k->probe_in[i * per + e][0][0];

                for (j = 0; j < ks->key_words; j++) {
                    qw[ks->key_at[j]] = k->words[i][j];
                }
            }
            s_again = s_again || i == 0;
            continue;
        }
        k_copy_regs(base, (const float(*)[4])dev->inputs[k->rep[i]], l->rd, l->nrd);
        for (j = 0; j < ks->vars; j++) {
            bv[ks->var_at[j]] = 0.0f;
        }
        for (e = 0; e < nq; e++) {
            float(*q)[4] = k->probe_in[i * per + 1u + e];

            k_copy_regs(q, (const float(*)[4])base, l->rd, l->nrd);
            (&q[0][0])[ks->var_at[l->q_at[e]]] = 1.0f;
        }
        s_again = s_again || i == 0;
    }
    for (e = 0; e < ns && s_again; e++) {
        float(*q)[4] = k->probe_in[keys * per + e];

        k_copy_regs(q, (const float(*)[4])k->probe_in[0], l->rd, l->nrd);
        (&q[0][0])[ks->var_at[l->s_at[e]]] = 1.0f;
    }
    k->pm_in = (const void *)k->probe_in;
    k->pm_cap = k->probe_in_cap;
    k->pm_gen = l->gen;
    k->pm_keys = keys;
    wl_xbox_vsh_run_batch(prog, (const float (*)[4])dev->constants,
                          (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])k->probe_in,
                          probes, d3d8_f(dev->rs[WL_D3D8_RS_POINTSIZE]), k->probe_out, WL_XBOX_VSH_LIVE_ALL, dev->work);
    dev->dstats.keyed_probes += probes;
    // the screen-space conversion the standard one at every probe, and the clip-space depth alpha w + beta
    // (keyed_plan_old's checks)
    for (i = 0; i < probes; i++) {
        const WlXboxVshOutput *po = &k->probe_out[i];

        if (!po->clip_captured) {
            return k_refused(dev, &dev->dstats.keyed_cpu_check);
        }
        if (checked < 8u && fabsf(po->clip[3]) > 1e-6f) {
            float w = po->clip[3];

            for (o = 0; o < 3; o++) {
                float want = po->clip[o] * s[o] / w + t[o], got = po->position[o];

                if (!(fabsf(got - want) <= 1e-4f * (fabsf(got) + fabsf(want)) + 1e-3f)) {
                    return k_refused(dev, &dev->dstats.keyed_cpu_check);
                }
            }
            checked++;
        }
        if (fabsf(po->clip[3] - k->probe_out[lo].clip[3]) > fabsf(k->probe_out[hi].clip[3] - k->probe_out[lo].clip[3])) {
            hi = i;
        }
        big = fabsf(po->clip[2]) > big ? fabsf(po->clip[2]) : big;
        big = fabsf(po->clip[3]) > big ? fabsf(po->clip[3]) : big;
    }
    if (checked == 0 || !(fabsf(k->probe_out[hi].clip[3] - k->probe_out[lo].clip[3]) > 1e-6f * big)) {
        return k_refused(dev, &dev->dstats.keyed_cpu_check);
    }
    alpha = (k->probe_out[hi].clip[2] - k->probe_out[lo].clip[2]) / (k->probe_out[hi].clip[3] - k->probe_out[lo].clip[3]);
    beta = k->probe_out[lo].clip[2] - alpha * k->probe_out[lo].clip[3];
    for (i = 0; i < probes; i++) {
        const WlXboxVshOutput *po = &k->probe_out[i];

        if (fabsf(po->clip[2] - (alpha * po->clip[3] + beta)) > 1e-5f * big * (1.0f + fabsf(alpha))) {
            return k_refused(dev, &dev->dstats.keyed_cpu_check);
        }
    }
    // the tables (keyed_plan_old's): the layout's, the coefficients of s from key 0's base and its s-probes
    outs = l->outs;
    k->outs = outs;
    k->kc_terms = l->kc_terms;
    k->s_terms = 0;
    memcpy(k->out_at, l->out_at, outs);
    memcpy(k->out_off, l->out_off, outs);
    memcpy(k->out_kc, l->out_kc, outs + 1u);
    memcpy(k->kc_var, l->kc_var, l->kc_terms);
    {
        const k_float *b0 = (const k_float *)(const void *)&k->probe_out[0];

        for (o = 0; o < outs; o++) {
            uint32_t sv = l->out_sv[o];

            k->out_s[o] = (uint8_t)k->s_terms;
            for (; sv != 0; sv &= sv - 1u) {
                const unsigned v = (unsigned)__builtin_ctz(sv);
                const k_float *sp = (const k_float *)(const void *)&k->probe_out[keys * per + l->s_of[v]];
                // (key 0's base and its probe of component v: the coefficient; 0 exactly where none)
                const float c = sp[l->out_off[o]] - b0[l->out_off[o]];

                if (c != 0.0f) {
                    k->s_var[k->s_terms] = (uint8_t)v;
                    k->s_coef[k->s_terms++] = c;
                }
            }
        }
    }
    k->out_s[outs] = (uint8_t)k->s_terms;
    stride = outs + l->kc_terms;
    k->stride = stride;
    k->table = d3d8_grow(dev, k->table, &k->table_cap, keys * stride, sizeof *k->table, false);
    if (k->table == NULL) {
        return k_refused(dev, &dev->dstats.keyed_cpu_many);
    }
    // (an output of no terms the same for every key: filled at each vertex without a lookup. planmemo2: found from the
    // keys' base probes, the words the table's column would hold, and only key 0's row of such a column written)
    for (o = 0, nv = 0; o < outs; o++) {
        const unsigned off = l->out_off[o];
        bool same = k->out_s[o] == k->out_s[o + 1u] && l->out_kc[o] == l->out_kc[o + 1u];

        if (same) {
            const k_word w0 = ((const k_word *)(const void *)&k->probe_out[0])[off];

            for (i = 1; i < keys && same; i++) {
                same = ((const k_word *)(const void *)&k->probe_out[i * per])[off] == w0;
            }
        }
        k->out_same[o] = same ? 1u : 0u;
        if (!same) {
            vary[nv++] = (uint8_t)o;
        }
    }
    for (i = 0; i < keys; i++) {
        const WlXboxVshOutput *kp = &k->probe_out[i * per];
        const k_float *b = (const k_float *)(const void *)kp;
        float *row = k->table + (size_t)i * stride;
        const uint32_t n = i == 0 ? outs : nv;
        uint32_t x;

        for (x = 0; x < n; x++) {
            const unsigned oo = i == 0 ? x : vary[x], off = l->out_off[oo];
            const float v = b[off];

            row[oo] = v;
            for (j = l->out_kc[oo]; j < l->out_kc[oo + 1u]; j++) {
                row[outs + j] = ((const k_float *)(const void *)&kp[l->kc_q[j]])[off] - v;
            }
        }
    }
    // GX's position: (x, y, w) as sent, its clip-space (x, y, alpha w + beta, w): the plan's perspective rows
    memset(rows, 0, sizeof rows);
    rows[0][0] = 1.0f;
    rows[1][1] = 1.0f;
    rows[2][2] = alpha;
    rows[2][3] = beta;
    rows[3][2] = 1.0f;
    memset(p, 0, sizeof *p);
    p->a = (s[2] * alpha + t[2]) / zs;
    p->b = s[2] * beta / zs;
    for (o = 0; o < 4; o++) {
        p->pos[0][o] = rows[0][o] * s[0] + rows[3][o] * t[0];
        p->pos[1][o] = rows[1][o] * s[1] + rows[3][o] * t[1];
        p->pos[2][o] = -rows[3][o];
    }
    p->perspective = true;
    p->ok = true;
    k->keys = keys;
    k->draw = dev->draw;
    dev->dstats.keyed_draws++;
    dev->dstats.keyed_vertices += m;
    dev->dstats.keyed_keys += keys;
    return true;
}

bool d3d8_keyed_plan(WlD3d8Device *dev, uint32_t m, D3d8ProgramProbe *p) {
    return d3d8_planmemo_old() ? keyed_plan_old(dev, m, p) : keyed_plan_new(dev, m, p);
}

bool d3d8_keyed_now(const WlD3d8Device *dev) {
    return dev->keyed.draw == dev->draw && dev->draw != 0;
}

// one output's column: at each vertex its key's base row[base], ns terms of the draw's coefficients sc times the
// components at sv (float offsets in a vertex's inputs) and nk of the key's own row[kc + t] times those at kv
enum { K_OUT_FLOATS = sizeof(WlXboxVshOutput) / sizeof(float), K_IN_FLOATS = D3D8_REGS * 4 };
static inline __attribute__((always_inline)) void k_column(float *out, const float *in, const uint8_t *slot,
                                                          const float *table, uint32_t m, uint32_t stride,
                                                          unsigned base, const uint8_t *sv, const float *sc,
                                                          unsigned kc, const uint8_t *kv, const unsigned ns,
                                                          const unsigned nk) {
    const float s0 = ns > 0 ? sc[0] : 0.0f, s1 = ns > 1 ? sc[1] : 0.0f, s2 = ns > 2 ? sc[2] : 0.0f;
    const unsigned a0 = ns > 0 ? sv[0] : 0u, a1 = ns > 1 ? sv[1] : 0u, a2 = ns > 2 ? sv[2] : 0u;
    const unsigned b0 = nk > 0 ? kv[0] : 0u, b1 = nk > 1 ? kv[1] : 0u, b2 = nk > 2 ? kv[2] : 0u;
    uint32_t i;

    for (i = 0; i < m; i++, in += K_IN_FLOATS, out += K_OUT_FLOATS) {
        const float *row = table + (size_t)slot[i] * stride;
        float acc = row[base];

        if (ns > 0) {
            acc += s0 * in[a0];
        }
        if (ns > 1) {
            acc += s1 * in[a1];
        }
        if (ns > 2) {
            acc += s2 * in[a2];
        }
        if (nk > 0) {
            acc += row[kc] * in[b0];
        }
        if (nk > 1) {
            acc += row[kc + 1u] * in[b1];
        }
        if (nk > 2) {
            acc += row[kc + 2u] * in[b2];
        }
        *out = acc;
    }
}

// the outputs of live (WL_XBOX_VSH_LIVE_*) at each vertex from its key's row, an output at a time: the clip-space
// position's x, y and w always (the words' position), a coordinate's r and q only for the stages of zw (bit n: stage
// n's read: a projective's, a sphere map's or a volume's)
void d3d8_keyed_vertices(WlD3d8Device *dev, uint32_t m, unsigned live, uint32_t zw) {
    const D3d8KeyedShape *ks = &dev->vs->shape.keyed;
    const D3d8Keyed *k = &dev->keyed;
    const uint32_t outs = k->outs, stride = k->stride;
    const float *in = &dev->inputs[0][0][0];
    uint32_t j, t;

    for (j = 0; j < outs; j++) {
        const unsigned o = k->out_at[j];
        const bool want = o < KO_D0    ? true
                          : o < KO_D1  ? (live & WL_XBOX_VSH_LIVE_D0) != 0
                          : o < KO_FOG ? (live & WL_XBOX_VSH_LIVE_D1) != 0
                          : o < KO_T   ? (live & WL_XBOX_VSH_LIVE_FOG) != 0
                                       : (live & ((unsigned)WL_XBOX_VSH_LIVE_T0 << ((o - KO_T) / 4u))) != 0 &&
                                             ((o - KO_T) % 4u < 2u || (zw >> ((o - KO_T) / 4u) & 1u));
        const unsigned ns = k->out_s[j + 1u] - k->out_s[j], nk = k->out_kc[j + 1u] - k->out_kc[j];
        float *out = (float *)(void *)dev->outputs + k->out_off[j];
        uint8_t sv[D3D8_KEYED_VARS], kv[D3D8_KEYED_VARS];
        float sc[D3D8_KEYED_VARS];

        if (!want) {
            continue;
        }
        for (t = 0; t < ns; t++) {
            sv[t] = ks->var_at[k->s_var[k->out_s[j] + t]];
            sc[t] = k->s_coef[k->out_s[j] + t];
        }
        for (t = 0; t < nk; t++) {
            kv[t] = ks->var_at[k->kc_var[k->out_kc[j] + t]];
        }
        if (k->out_same[j]) {
            const float f = k->table[j];
            uint32_t i;

            for (i = 0; i < m; i++, out += K_OUT_FLOATS) {
                *out = f;
            }
            continue;
        }
#define K_COLUMN(a, b)                                                                                           \
    case (a) * 4 + (b):                                                                                          \
        k_column(out, in, k->slot, k->table, m, stride, j, sv, sc, outs + k->out_kc[j], kv, (a), (b));           \
        break;
        switch (ns <= 3u && nk <= 3u ? ns * 4u + nk : 16u) {
            K_COLUMN(0, 0) K_COLUMN(0, 1) K_COLUMN(0, 2) K_COLUMN(0, 3)
            K_COLUMN(1, 0) K_COLUMN(1, 1) K_COLUMN(1, 2) K_COLUMN(1, 3)
            K_COLUMN(2, 0) K_COLUMN(2, 1) K_COLUMN(2, 2) K_COLUMN(2, 3)
            K_COLUMN(3, 0) K_COLUMN(3, 1) K_COLUMN(3, 2) K_COLUMN(3, 3)
        default: {
            // (more terms: a vertex at a time, each term's loop)
            uint32_t i;

            for (i = 0; i < m; i++) {
                const float *row = k->table + (size_t)k->slot[i] * stride, *x = in + (size_t)i * K_IN_FLOATS;
                float acc = row[j];

                for (t = k->out_s[j]; t < k->out_s[j + 1u]; t++) {
                    acc += k->s_coef[t] * x[ks->var_at[k->s_var[t]]];
                }
                for (t = k->out_kc[j]; t < k->out_kc[j + 1u]; t++) {
                    acc += row[outs + t] * x[ks->var_at[k->kc_var[t]]];
                }
                out[(size_t)i * K_OUT_FLOATS] = acc;
            }
            break;
        }
        }
#undef K_COLUMN
    }
}

// vtx2: k_column's sums for n vertices, each vertex's key's row rows[i] bytes into the table (made once a chunk of
// vertices, where k_column takes a product of the key and the stride at every column), written at every ostride floats
// from out (GX's words: a vertex's count words apart), times `scale` where `scaled` (a plain coordinate's:
// words_from_outputs's o.t * the stage's scale, the same product); the float's own store (program.c's put_f)
typedef float __attribute__((may_alias)) k_wfloat;
static inline __attribute__((always_inline)) void k_column_rows(k_wfloat *out, uint32_t ostride, const float *in,
                                                               const uint32_t *rows, const float *table, uint32_t n,
                                                               unsigned base, const uint8_t *sv, const float *sc,
                                                               unsigned kc, const uint8_t *kv, const unsigned ns,
                                                               const unsigned nk, const bool scaled, const float scale) {
    const float s0 = ns > 0 ? sc[0] : 0.0f, s1 = ns > 1 ? sc[1] : 0.0f, s2 = ns > 2 ? sc[2] : 0.0f;
    const unsigned a0 = ns > 0 ? sv[0] : 0u, a1 = ns > 1 ? sv[1] : 0u, a2 = ns > 2 ? sv[2] : 0u;
    const unsigned b0 = nk > 0 ? kv[0] : 0u, b1 = nk > 1 ? kv[1] : 0u, b2 = nk > 2 ? kv[2] : 0u;
    // (rows[i] in bytes: each term's float one load from its own column's start, no sum or shift at each vertex)
    const char *const tb = (const char *)(table + base), *const t0 = (const char *)(table + kc);
    const char *const t1 = t0 + sizeof(float), *const t2 = t1 + sizeof(float);
    uint32_t i;

    for (i = 0; i < n; i++, in += K_IN_FLOATS, out += ostride) {
        const uint32_t r = rows[i];
        float acc = *(const float *)(const void *)(tb + r);

        if (ns > 0) {
            acc += s0 * in[a0];
        }
        if (ns > 1) {
            acc += s1 * in[a1];
        }
        if (ns > 2) {
            acc += s2 * in[a2];
        }
        if (nk > 0) {
            acc += *(const float *)(const void *)(t0 + r) * in[b0];
        }
        if (nk > 1) {
            acc += *(const float *)(const void *)(t1 + r) * in[b1];
        }
        if (nk > 2) {
            acc += *(const float *)(const void *)(t2 + r) * in[b2];
        }
        *out = scaled ? acc * scale : acc;
    }
}

// (a column d3d8_keyed_words makes: its outputs' first float, their stride, its terms; `pair` the column made with it,
// 0xFF none)
typedef struct KwColumn {
    k_wfloat *out;
    uint32_t ostride;
    uint8_t j, ns, nk, scaled, pair, paired;
    uint8_t sv[D3D8_KEYED_VARS], kv[D3D8_KEYED_VARS];
    float sc[D3D8_KEYED_VARS], scale;
} KwColumn;
enum { KW_CHUNK = 128 }; // (vertices a chunk: their row offsets on the stack, their inputs' lines in the cache)

// two columns e and f of the same terms (ns of the draw's, nk of the key's: ns + nk <= 3) and scaling in one pass, each
// k_column_rows's sums in its order: one row offset, one input pointer and one loop a vertex for both
static inline __attribute__((always_inline)) void k_columns_rows2(const KwColumn *e, const KwColumn *f, uint32_t c0,
                                                                 const float *in, const uint32_t *rows,
                                                                 const float *table, uint32_t outs,
                                                                 const D3d8Keyed *k, uint32_t n, const unsigned ns,
                                                                 const unsigned nk, const bool scaled) {
    k_wfloat *o1 = e->out + (size_t)c0 * e->ostride, *o2 = f->out + (size_t)c0 * f->ostride;
    const uint32_t st1 = e->ostride, st2 = f->ostride;
    const char *const tb1 = (const char *)(table + e->j), *const tb2 = (const char *)(table + f->j);
    const char *const k01 = (const char *)(table + outs + k->out_kc[e->j]), *const k02 = (const char *)(table + outs + k->out_kc[f->j]);
    const char *const k11 = k01 + sizeof(float), *const k12 = k02 + sizeof(float);
    const char *const k21 = k11 + sizeof(float), *const k22 = k12 + sizeof(float);
    const float s01 = ns > 0 ? e->sc[0] : 0.0f, s11 = ns > 1 ? e->sc[1] : 0.0f, s21 = ns > 2 ? e->sc[2] : 0.0f;
    const float s02 = ns > 0 ? f->sc[0] : 0.0f, s12 = ns > 1 ? f->sc[1] : 0.0f, s22 = ns > 2 ? f->sc[2] : 0.0f;
    const unsigned a01 = ns > 0 ? e->sv[0] : 0u, a11 = ns > 1 ? e->sv[1] : 0u, a21 = ns > 2 ? e->sv[2] : 0u;
    const unsigned a02 = ns > 0 ? f->sv[0] : 0u, a12 = ns > 1 ? f->sv[1] : 0u, a22 = ns > 2 ? f->sv[2] : 0u;
    const unsigned b01 = nk > 0 ? e->kv[0] : 0u, b11 = nk > 1 ? e->kv[1] : 0u, b21 = nk > 2 ? e->kv[2] : 0u;
    const unsigned b02 = nk > 0 ? f->kv[0] : 0u, b12 = nk > 1 ? f->kv[1] : 0u, b22 = nk > 2 ? f->kv[2] : 0u;
    const float sc1 = e->scale, sc2 = f->scale;
    uint32_t i;

    for (i = 0; i < n; i++, in += K_IN_FLOATS, o1 += st1, o2 += st2) {
        const uint32_t r = rows[i];
        float acc1 = *(const float *)(const void *)(tb1 + r), acc2 = *(const float *)(const void *)(tb2 + r);

        if (ns > 0) {
            acc1 += s01 * in[a01];
            acc2 += s02 * in[a02];
        }
        if (ns > 1) {
            acc1 += s11 * in[a11];
            acc2 += s12 * in[a12];
        }
        if (ns > 2) {
            acc1 += s21 * in[a21];
            acc2 += s22 * in[a22];
        }
        if (nk > 0) {
            acc1 += *(const float *)(const void *)(k01 + r) * in[b01];
            acc2 += *(const float *)(const void *)(k02 + r) * in[b02];
        }
        if (nk > 1) {
            acc1 += *(const float *)(const void *)(k11 + r) * in[b11];
            acc2 += *(const float *)(const void *)(k12 + r) * in[b12];
        }
        if (nk > 2) {
            acc1 += *(const float *)(const void *)(k21 + r) * in[b21];
            acc2 += *(const float *)(const void *)(k22 + r) * in[b22];
        }
        *o1 = scaled ? acc1 * sc1 : acc1;
        *o2 = scaled ? acc2 * sc2 : acc2;
    }
}

// vtx2: d3d8_keyed_vertices with the position's columns (the clip-space x, y and w) written straight into words 0, 1
// and 2 of each vertex's kw->count, and those of the coordinates kw->plain sends (stage n's s and t at kw->at[n], times
// its scale: words_from_outputs's SEND_PLAIN, a projective stage's only where its q is the same at every vertex and
// divides nothing) straight into theirs; their other components (the clip-space z, a done stage's r and q) not made.
// The rest into the outputs as before. The vertices a chunk at a time, each one's row found once a chunk. Returns the
// stages done (bit n) and D3D8_KEYED_POSITION_DONE, the same words to the bit as the outputs' pass would make.
uint32_t d3d8_keyed_words(WlD3d8Device *dev, uint32_t m, unsigned live, uint32_t zw, const D3d8KeyedWords *kw) {
    const D3d8KeyedShape *ks = &dev->vs->shape.keyed;
    const D3d8Keyed *k = &dev->keyed;
    const uint32_t outs = k->outs, stride = k->stride;
    const float *in = &dev->inputs[0][0][0];
    uint32_t j, t, n, done = kw->plain, pos = 0, cols = 0, c0, key_row[KEYED_MOST], rows[KW_CHUNK];
    KwColumn col[D3D8_KEYED_OUTS];

    // (the position's: its clip-space x, y and w each a column, as k_shape_with keeps them)
    for (j = 0; j < outs; j++) {
        const unsigned o = k->out_at[j];

        pos |= o == KO_CLIP ? 1u : o == KO_CLIP + 1u ? 2u : o == KO_CLIP + 3u ? 4u : 0u;
    }
    // (a stage's s and t made: both written by the program and, projective, its q the same at every vertex and 1, or
    // too small to divide by, as words_from_outputs's projective loop leaves them)
    for (n = 0; n < D3D8_STAGES; n++) {
        bool s_at = false, t_at = false, q_ok = !(kw->projective & (1u << n));

        if (!(done & (1u << n)) || !(live & ((unsigned)WL_XBOX_VSH_LIVE_T0 << n))) {
            done &= ~(1u << n);
            continue;
        }
        for (j = 0; j < outs; j++) {
            const unsigned o = k->out_at[j];

            s_at = s_at || o == KO_T + 4u * n;
            t_at = t_at || o == KO_T + 4u * n + 1u;
            if (o == KO_T + 4u * n + 3u && k->out_same[j]) {
                const float q = k->table[j];

                q_ok = q_ok || !(q != 1.0f && fabsf(q) > 1.0e-12f);
            }
        }
        if (!(s_at && t_at && q_ok)) {
            done &= ~(1u << n);
        }
    }
    // (each column made: where its outputs go, its terms; one the same at every vertex written now)
    for (j = 0; j < outs; j++) {
        const unsigned o = k->out_at[j];
        const unsigned stage = o >= KO_T ? (o - KO_T) / 4u : 0u, c = o >= KO_T ? (o - KO_T) % 4u : 0u;
        const bool to_words = (pos == 7u && (o == KO_CLIP || o == KO_CLIP + 1u || o == KO_CLIP + 3u)) ||
                              (o >= KO_T && (done >> stage & 1u) && c < 2u);
        const bool want = o < KO_D0    ? o != KO_CLIP + 2u || pos != 7u
                          : o < KO_D1  ? (live & WL_XBOX_VSH_LIVE_D0) != 0
                          : o < KO_FOG ? (live & WL_XBOX_VSH_LIVE_D1) != 0
                          : o < KO_T   ? (live & WL_XBOX_VSH_LIVE_FOG) != 0
                                       : (live & ((unsigned)WL_XBOX_VSH_LIVE_T0 << stage)) != 0 &&
                                             !(done >> stage & 1u && c >= 2u) && (c < 2u || (zw >> stage & 1u));
        KwColumn *e = &col[cols];

        if (!want) {
            continue;
        }
        e->out = to_words ? (k_wfloat *)(void *)(kw->words + (o < KO_D0 ? (o == KO_CLIP + 3u ? 2u : o) : kw->at[stage] + c))
                          : (k_wfloat *)(void *)((float *)(void *)dev->outputs + k->out_off[j]);
        e->ostride = to_words ? kw->count : (uint32_t)K_OUT_FLOATS;
        e->scaled = to_words && o >= KO_T;
        e->scale = e->scaled ? kw->scale[stage][c & 1u] : 1.0f;
        if (k->out_same[j]) {
            const float f = e->scaled ? k->table[j] * e->scale : k->table[j];
            k_wfloat *w = e->out;
            uint32_t i;

            for (i = 0; i < m; i++, w += e->ostride) {
                *w = f;
            }
            continue;
        }
        e->j = (uint8_t)j;
        e->ns = (uint8_t)(k->out_s[j + 1u] - k->out_s[j]);
        e->nk = (uint8_t)(k->out_kc[j + 1u] - k->out_kc[j]);
        for (t = 0; t < e->ns && t < D3D8_KEYED_VARS; t++) {
            e->sv[t] = ks->var_at[k->s_var[k->out_s[j] + t]];
            e->sc[t] = k->s_coef[k->out_s[j] + t];
        }
        for (t = 0; t < e->nk && t < D3D8_KEYED_VARS; t++) {
            e->kv[t] = ks->var_at[k->kc_var[k->out_kc[j] + t]];
        }
        e->pair = 0xFFu;
        e->paired = 0;
        cols++;
    }
    // (two columns of the same terms and scaling made in one pass: the first takes the next one like it)
    for (j = 0; j < cols; j++) {
        KwColumn *e = &col[j];

        for (t = j + 1u; t < cols && e->pair == 0xFFu && !e->paired && e->ns + e->nk <= 3u; t++) {
            KwColumn *f = &col[t];

            if (!f->paired && f->pair == 0xFFu && f->ns == e->ns && f->nk == e->nk && f->scaled == e->scaled) {
                e->pair = (uint8_t)t;
                f->paired = 1;
            }
        }
    }
    // (each key's row's first float, in bytes: no product at each vertex)
    for (t = 0; t < k->keys && t < KEYED_MOST; t++) {
        key_row[t] = t * stride * (uint32_t)sizeof(float);
    }
    for (c0 = 0; c0 < m && cols != 0; c0 += KW_CHUNK) {
        const uint32_t cn = m - c0 < KW_CHUNK ? m - c0 : KW_CHUNK;
        const float *ci = in + (size_t)c0 * K_IN_FLOATS;

        for (t = 0; t < cn; t++) {
            rows[t] = key_row[k->slot[c0 + t]];
        }
        for (j = 0; j < cols; j++) {
            const KwColumn *e = &col[j];
            k_wfloat *out = e->out + (size_t)c0 * e->ostride;
            const unsigned kc = outs + k->out_kc[e->j];

            if (e->paired) {
                continue; // (made with the column before that took it)
            }
            if (e->pair != 0xFFu) {
                const KwColumn *f = &col[e->pair];

#define K_COLUMNS_ROWS2(a, b)                                                                                    \
    case (a) * 4 + (b):                                                                                          \
        if (e->scaled) {                                                                                         \
            k_columns_rows2(e, f, c0, ci, rows, k->table, outs, k, cn, (a), (b), true);                          \
        } else {                                                                                                 \
            k_columns_rows2(e, f, c0, ci, rows, k->table, outs, k, cn, (a), (b), false);                         \
        }                                                                                                        \
        break;
                switch (e->ns * 4u + e->nk) {
                    K_COLUMNS_ROWS2(0, 0) K_COLUMNS_ROWS2(0, 1) K_COLUMNS_ROWS2(0, 2) K_COLUMNS_ROWS2(0, 3)
                    K_COLUMNS_ROWS2(1, 0) K_COLUMNS_ROWS2(1, 1) K_COLUMNS_ROWS2(1, 2)
                    K_COLUMNS_ROWS2(2, 0) K_COLUMNS_ROWS2(2, 1)
                    K_COLUMNS_ROWS2(3, 0)
                default:
                    break; // (not reached: ns + nk <= 3)
                }
#undef K_COLUMNS_ROWS2
                continue;
            }

#define K_COLUMN_ROWS(a, b)                                                                                      \
    case (a) * 4 + (b):                                                                                          \
        if (e->scaled) {                                                                                         \
            k_column_rows(out, e->ostride, ci, rows, k->table, cn, e->j, e->sv, e->sc, kc, e->kv, (a), (b), true, \
                          e->scale);                                                                             \
        } else {                                                                                                 \
            k_column_rows(out, e->ostride, ci, rows, k->table, cn, e->j, e->sv, e->sc, kc, e->kv, (a), (b),      \
                          false, 1.0f);                                                                          \
        }                                                                                                        \
        break;
            switch (e->ns <= 3u && e->nk <= 3u ? e->ns * 4u + e->nk : 16u) {
                K_COLUMN_ROWS(0, 0) K_COLUMN_ROWS(0, 1) K_COLUMN_ROWS(0, 2) K_COLUMN_ROWS(0, 3)
                K_COLUMN_ROWS(1, 0) K_COLUMN_ROWS(1, 1) K_COLUMN_ROWS(1, 2) K_COLUMN_ROWS(1, 3)
                K_COLUMN_ROWS(2, 0) K_COLUMN_ROWS(2, 1) K_COLUMN_ROWS(2, 2) K_COLUMN_ROWS(2, 3)
                K_COLUMN_ROWS(3, 0) K_COLUMN_ROWS(3, 1) K_COLUMN_ROWS(3, 2) K_COLUMN_ROWS(3, 3)
            default: {
                // (more terms: a vertex at a time, each term's loop, d3d8_keyed_vertices' order)
                uint32_t i;

                for (i = 0; i < cn; i++, out += e->ostride) {
                    const float *row = k->table + rows[i] / sizeof(float), *x = ci + (size_t)i * K_IN_FLOATS;
                    float acc = row[e->j];

                    for (t = k->out_s[e->j]; t < k->out_s[e->j + 1u]; t++) {
                        acc += k->s_coef[t] * x[ks->var_at[k->s_var[t]]];
                    }
                    for (t = k->out_kc[e->j]; t < k->out_kc[e->j + 1u]; t++) {
                        acc += row[outs + t] * x[ks->var_at[k->kc_var[t]]];
                    }
                    *out = e->scaled ? acc * e->scale : acc;
                }
                break;
            }
            }
#undef K_COLUMN_ROWS
        }
    }
    return done | (pos == 7u ? D3D8_KEYED_POSITION_DONE : 0u);
}

void d3d8_keyed_free(WlD3d8Device *dev) {
    D3d8Keyed *k = &dev->keyed;

    d3d8_mem_put(dev, k->slot);
    d3d8_mem_put(dev, k->table);
    d3d8_mem_put(dev, k->probe_in);
    d3d8_mem_put(dev, k->probe_out);
    k->slot = NULL;
    k->table = NULL;
    k->probe_in = NULL;
    k->probe_out = NULL;
    k->slot_cap = k->table_cap = k->probe_in_cap = k->probe_out_cap = 0;
    k->draw = 0;
    k->pm_in = NULL; // (planmemo2: nothing kept)
    k->pm_cap = k->pm_keys = 0;
    d3d8_pm_free(dev); // (planmemo2: the plans' kept per-vertex work too, program.c)
}
