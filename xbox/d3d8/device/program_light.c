// SPDX-License-Identifier: MIT
// xbox/d3d8/device: a vertex program's colour 0 made by GX's lighting channel (skinlight), not by the processor at
// each vertex.
//
// A program's d0 of the light shape (xbox/gpu/vsh.h wl_xbox_vsh_light_shape: r, g and b an ambient c[a] plus, for each
// light, c[color] times max(dot(n, s c[direction]), 0), or with a back term max(dot, b dot, 0)) whose normal n is a
// linear function of one input register (d3d8_lit_shape: the register itself, its dot products with three constant
// rows, or with the three rows the program's world position is made from by dph with v0, a skinned program's blended
// node; each times one constant's component or not) is the COLOR0 channel GX lights from that register sent as its
// normal (GX.pdf 6, "Lighting"): the ambient register c[a], one GX light a direction (a light at infinity, its colour
// c[color] times the direction's length, the direction made of unit length), a back term a second light the other way
// of colour -b times the light's (0 <= b <= 1: none; b > 1 not GX's), the clamped dot product (GX_DF_CLAMP), the
// material white. As the translation's skin_lit (xbox/gpu/nv2a_gx.c) makes it, but from v1 as fetched: the normal
// matrix the program's, GX_PNMTX0 + 3 k's for each slot of the matrix palette (wl_gx_direct_normal_matrices; a
// skinned slot's from its clip-space rows by the inverse of the world-to-clip rows x, y and w, d3d8_lit_plan).
//
// GX makes the transformed normal of unit length before it lights (GX.pdf 5.1 p34, 6.3 p44) where the program does
// not, so a draw is lit by GX only where the program's normal is of unit length to within D3D8_LIT_UNIT at every
// vertex: each vertex's input (checked as the draw is planned) and each normal matrix (M^T M the identity within it, a
// blend of two nodes far apart is not). The colours are GX's bytes (each light's colour and the ambient within 0..1),
// the sum GX's (in 256ths, clamped): within GX's rounding of the processor's. Colour 0's alpha is the vertex's colour
// word (the alpha channel unlit): one component of an input (each vertex's) or of a constant. The switch
// "d3d8lightold" (wl_d3d8_set_light_old) keeps the processor's.
#include <math.h>
#include <string.h>

#include "xbox/d3d8/device/d3d8_internal.h"
#include "xbox/gpu/vsh_native.h"

// the NV2A's microcode fields as xbox/gpu/vsh.c decodes them (its _mac_*, _ilu_*, _mux_* and _output_* values: the
// hardware's encoding, which WlXboxVshInstruction keeps as read)
enum {
    MAC_NOP = 0,
    MAC_MOV = 1,
    MAC_MUL = 2,
    MAC_ADD = 3,
    MAC_MAD = 4,
    MAC_DP3 = 5,
    MAC_DPH = 6,
    MAC_DP4 = 7,
    MAC_MIN = 9,
    MAC_MAX = 10,
    MAC_SLT = 11,
    MAC_SGE = 12,
    MAC_ARL = 13
};
enum { ILU_NOP = 0, ILU_MOV = 1, ILU_RCP = 2, ILU_RSQ = 4 };
enum { MUX_TEMPORARY = 1, MUX_INPUT = 2, MUX_CONSTANT = 3 };
enum { OUTPUT_D0 = 3, OUTPUT_D1 = 4, OUTPUT_T0 = 9 };

// a normal's squared length (or a normal matrix's M^T M) within this of 1: GX's unit normal the program's to within
// about 1/128 of a colour's 255 at the brightest (an input packed in 11, 11 and 10 bits is within 1/500)
#define D3D8_LIT_UNIT (1.0f / 64.0f)

void wl_d3d8_set_light_old(WlD3d8Device *dev, bool old) {
    if (dev != NULL) {
        dev->light_old = old;
    }
}

static bool g_skinrest_old;

void wl_d3d8_set_skinrest_old(bool on) {
    if (on && !g_skinrest_old) {
        WL_LOG_I(D3D8_TAG, "skinned draws of point lights, of an alpha made from the world position and of a depth not"
                           " within the rows' rounding the processor's, as before (d3d8skinrestold)");
    }
    g_skinrest_old = on;
}

bool d3d8_skinrest_old(void) {
    return g_skinrest_old;
}

// litplan: a blended draw's per-vertex passes made fewer and shorter (blend_normals_one, program.c
// blend_words_one and words_from_outputs), skinrest's alpha slice compiled (slice_compile: its interpreter cost more
// than the program's colour 0 it saved), the same numbers in the same order: GX is sent what it was sent. The switch
// "d3d8litplanold" keeps the passes and the interpreter as before.
static bool g_litplan_old;


void wl_d3d8_set_litplan_old(bool on) {
    if (on && !g_litplan_old) {
        WL_LOG_I(D3D8_TAG, "blended draws' normals, positions and words, and alpha slices, made as before"
                           " (d3d8litplanold)");
    }
    g_litplan_old = on;
}

bool d3d8_litplan_old(void) {
    return g_litplan_old;
}

// ---- the shape -------------------------------------------------------------------------------------------------

// the instruction before `before` whose MAC writes temporary t's component (-1: none; -2: the ILU wrote it last):
// xbox/gpu/vsh.c's light_writer
static long writer(const WlXboxVshProgram *p, long before, unsigned t, unsigned component) {
    long index;

    for (index = before - 1; index >= 0; index--) {
        const WlXboxVshInstruction *in = &p->instructions[index];
        unsigned bit = 8u >> component;

        if (in->ilu != ILU_NOP && (in->ilu_mask & bit) && (in->mac != MAC_NOP ? 1u : in->temporary) == t) {
            return -2;
        }
        if (in->mac != MAC_NOP && in->mac != MAC_ARL && (in->mac_mask & bit) && in->temporary == t) {
            return index;
        }
    }
    return -1;
}

static bool xyz(const WlXboxVshOperand *o) {
    return o->swizzle[0] == 0 && o->swizzle[1] == 1 && o->swizzle[2] == 2 && !o->negate;
}

// component c of the normal from the dot product (or move) at `at` (its value's component `comp`): into *lit (the
// kind, the register, a constant row), *row the temporary row of a world kind's; false: not of the shape
static bool normal_dot(const WlXboxVshProgram *p, long at, unsigned comp, unsigned c, D3d8LitShape *lit, unsigned *row) {
    const WlXboxVshInstruction *in = &p->instructions[at];
    unsigned kind = 0, which;

    if (in->relative) {
        return false;
    }
    if (in->mac == MAC_MOV) {
        // (the input itself: n = v[r])
        const WlXboxVshOperand *a = &in->operands[0];

        if (a->mux != MUX_INPUT || a->negate || a->swizzle[comp] != c) {
            return false;
        }
        kind = D3D8_LIT_INPUT;
    } else if (in->mac == MAC_DP3) {
        for (which = 0; which < 2; which++) {
            const WlXboxVshOperand *v = &in->operands[which], *r = &in->operands[1 - which];

            if (v->mux != MUX_INPUT || !xyz(v) || !xyz(r)) {
                continue;
            }
            if (r->mux == MUX_CONSTANT) {
                kind = D3D8_LIT_ROWS;
                lit->rows[c] = in->constant;
            } else if (r->mux == MUX_TEMPORARY && r->index < 12) {
                kind = D3D8_LIT_WORLD;
                *row = r->index;
            }
            break;
        }
    }
    if (kind == 0 || (c != 0 && (kind != lit->kind || in->input != lit->reg))) {
        return false;
    }
    lit->kind = (uint8_t)kind;
    lit->reg = in->input;
    return true;
}

// skinrest: the first instruction that writes the clip-space position from the world temporary (where it reads the
// world position; the program's end where the temporary is kept to the end, -1: none)
static long world_read(const WlXboxVshProgram *p) {
    const WlXboxVshWorldPosition *w = &p->world;
    long i;

    if (!w->found || w->to_end) {
        return w->found ? (long)p->count : -1;
    }
    for (i = 0; i < (long)p->count; i++) {
        const WlXboxVshInstruction *in = &p->instructions[i];

        if (in->output_mask && in->output_is_register && in->output_address == 0 && !in->output_from_ilu &&
            in->operands[0].mux == MUX_TEMPORARY && in->operands[0].index == w->temporary) {
            return i;
        }
    }
    return -1;
}

// the program's world position's row c (WlXboxVshProgram.world's temporary, its x, y, z each a dph of v0 and a
// temporary row, to the end; skinrest: or as the clip-space position reads it, the temporary made again after) the
// temporary `row` as the normal's dot product at `dot` read it
static bool world_row(const WlXboxVshProgram *p, unsigned c, unsigned row, long dot) {
    const WlXboxVshWorldPosition *w = &p->world;
    const WlXboxVshInstruction *in;
    const long read = world_read(p);
    long at = read >= 0 ? writer(p, read, w->temporary, c) : -1;
    unsigned k;

    if (at < 0) {
        return false;
    }
    in = &p->instructions[at];
    if (in->mac != MAC_DPH || in->relative || in->input != D3D8_VSDE_POSITION || in->operands[0].mux != MUX_INPUT ||
        !xyz(&in->operands[0]) || in->operands[1].mux != MUX_TEMPORARY || in->operands[1].index != row ||
        !xyz(&in->operands[1]) || in->operands[1].swizzle[3] != 3) {
        return false;
    }
    // (the row's x, y and z the same values where each reads them)
    for (k = 0; k < 3; k++) {
        long a = writer(p, at, row, k), b = writer(p, dot, row, k);

        if (a < 0 || a != b) {
            return false;
        }
    }
    return true;
}

// the normal temporary's x, y and z (as the instruction `before` reads them: the program's end for colour 0's) a linear
// function of one input
static bool normal_shape(const WlXboxVshProgram *p, long before, unsigned t, D3d8LitShape *lit) {
    unsigned c, which;

    for (c = 0; c < 3; c++) {
        long at = writer(p, before, t, c);
        unsigned comp = c, row = 0;
        bool scaled = false;
        const WlXboxVshInstruction *in;

        if (at < 0) {
            return false;
        }
        in = &p->instructions[at];
        if (in->mac == MAC_MUL && !in->relative) {
            // (times a constant's component: n = s (...))
            for (which = 0; which < 2; which++) {
                const WlXboxVshOperand *u = &in->operands[which], *k = &in->operands[1 - which];

                if (u->mux == MUX_TEMPORARY && u->index < 12 && !u->negate && k->mux == MUX_CONSTANT && !k->negate) {
                    if (c != 0 && (!lit->scaled || lit->scale != in->constant || lit->scale_c != k->swizzle[c])) {
                        return false;
                    }
                    lit->scaled = 1;
                    lit->scale = in->constant;
                    lit->scale_c = k->swizzle[c];
                    comp = u->swizzle[c];
                    at = writer(p, at, u->index, comp);
                    scaled = true;
                    break;
                }
            }
            if (!scaled || at < 0) {
                return false;
            }
        } else if (c != 0 && lit->scaled) {
            return false;
        }
        if (!normal_dot(p, at, comp, c, lit, &row)) {
            return false;
        }
        if (lit->kind == D3D8_LIT_WORLD && !world_row(p, c, row, at)) {
            return false;
        }
        lit->late |= lit->kind == D3D8_LIT_WORLD && !p->world.to_end ? 1u : 0u; // (skinrest's: world_read)
    }
    return true;
}

// a value the alpha moves: v[r]'s squared length, the dot product of a temporary with itself whose x, y and z are
// one input's (moved) or of the input with itself
static bool alpha_square(const WlXboxVshProgram *p, long at, D3d8LitShape *lit) {
    const WlXboxVshInstruction *in = &p->instructions[at];
    const WlXboxVshOperand *a = &in->operands[0], *b = &in->operands[1];
    unsigned c, reg = 0xFFu;

    if (in->mac != MAC_DP3 || in->relative || !xyz(a) || !xyz(b) || a->mux != b->mux) {
        return false;
    }
    if (a->mux == MUX_INPUT) {
        reg = in->input;
    } else if (a->mux == MUX_TEMPORARY && a->index == b->index && a->index < 12) {
        for (c = 0; c < 3; c++) {
            long w = writer(p, at, a->index, c);
            const WlXboxVshInstruction *m;

            if (w < 0) {
                return false;
            }
            m = &p->instructions[w];
            if (m->mac != MAC_MOV || m->relative || m->operands[0].mux != MUX_INPUT || m->operands[0].negate ||
                m->operands[0].swizzle[c] != c || (reg != 0xFFu && reg != m->input)) {
                return false;
            }
            reg = m->input;
        }
    } else {
        return false;
    }
    lit->alpha = D3D8_LIT_ALPHA_SQUARE;
    lit->alpha_index = (uint8_t)reg;
    return true;
}

// colour 0's alpha: the last write of d0's w a move of one input's or constant's component, or of a squared length
static bool alpha_shape(const WlXboxVshProgram *p, D3d8LitShape *lit) {
    long index;

    for (index = (long)p->count - 1; index >= 0; index--) {
        const WlXboxVshInstruction *in = &p->instructions[index];
        const WlXboxVshOperand *o;
        unsigned comp;

        if (!in->output_mask || !in->output_is_register || in->output_address != OUTPUT_D0 || !(in->output_mask & 1u)) {
            continue;
        }
        // (a MAC's move, or the ILU's: C's four components, as vsh.c's interpreter moves them)
        o = &in->operands[in->output_from_ilu ? 2 : 0];
        if (in->output_from_ilu ? in->ilu != ILU_MOV : in->mac != MAC_MOV) {
            return false;
        }
        comp = o->swizzle[3];
        if (o->mux == MUX_INPUT) {
            lit->alpha = D3D8_LIT_ALPHA_INPUT;
            lit->alpha_index = in->input;
        } else if (o->mux == MUX_CONSTANT && !in->relative) {
            lit->alpha = D3D8_LIT_ALPHA_CONSTANT;
            lit->alpha_index = in->constant;
        } else if (o->mux == MUX_TEMPORARY && o->index < 12 && !o->negate) {
            long at = writer(p, index, o->index, comp);

            return at >= 0 && alpha_square(p, at, lit);
        } else {
            return false;
        }
        lit->alpha_c = (uint8_t)comp;
        lit->alpha_negate = o->negate != 0;
        return true;
    }
    return false;
}

// ---- colour 0's lights: a walk back from the instructions that write its r, g and b through the values they read
// (xbox/gpu/vsh.c's wl_xbox_vsh_light_shape's, its normal an input or a temporary, a dot product times a constant's
// component taken too)

typedef struct {
    long at;
    unsigned comp;
} LitValue;

typedef struct {
    D3d8LitShape *lit;
    int normal; // the normal: -1 none yet, 0..11 a temporary, 16 + r the input v[r]
    // skinrest: a temporary normal's writers of x, y and z as the dot products read it (each the same), and where
    long nw[3], normal_at;
} LitWalk;

// skinrest: temporary t as the instruction at `at` reads it the walk's normal: the same writers of its x, y and z at
// every read (as the program ends, before; or else, the switch d3d8skinrestold's not)
static bool normal_read(const WlXboxVshProgram *p, long at, unsigned t, LitWalk *w) {
    unsigned c;

    for (c = 0; c < 3; c++) {
        const long a = writer(p, at, t, c);

        if (a < 0 || (w->normal == (int)t && a != w->nw[c])) {
            return false;
        }
    }
    if (w->normal != (int)t) {
        for (c = 0; c < 3; c++) {
            w->nw[c] = writer(p, at, t, c);
        }
        w->normal_at = at;
    }
    return true;
}

// operand `which` of the instruction at `at`, for its result's component `comp`: 1 a temporary's MAC value (*v), 2 an
// input, 3 a constant (*index each), 0 what the walk does not take; *read the component read, *neg its sign
static int operand_of(const WlXboxVshProgram *p, long at, unsigned which, unsigned comp, LitValue *v, unsigned *index,
                      unsigned *read, int *neg) {
    const WlXboxVshInstruction *in = &p->instructions[at];
    const WlXboxVshOperand *o = &in->operands[which];

    *neg = o->negate != 0;
    *read = o->swizzle[comp];
    switch (o->mux) {
    case MUX_TEMPORARY:
        if (o->index >= 12) {
            return 0;
        }
        v->comp = *read;
        v->at = writer(p, at, o->index, *read);
        *index = o->index;
        return v->at >= 0 ? 1 : 0;
    case MUX_INPUT:
        *index = in->input;
        return 2;
    case MUX_CONSTANT:
        *index = in->constant;
        return in->relative ? 0 : 3;
    default:
        return 0;
    }
}

// a dot product of the normal and a constant's xyz at `at` (into *l)
static bool lit_dot(const WlXboxVshProgram *p, long at, LitWalk *w, D3d8LitLight *l) {
    const WlXboxVshInstruction *in = &p->instructions[at];
    unsigned which, c;

    if (in->mac != MAC_DP3 || in->relative) {
        return false;
    }
    for (which = 0; which < 2; which++) {
        const WlXboxVshOperand *n = &in->operands[which], *d = &in->operands[1 - which];
        int normal;

        if (d->mux != MUX_CONSTANT || d->swizzle[0] != 0 || d->swizzle[1] != 1 || d->swizzle[2] != 2 || !xyz(n)) {
            continue;
        }
        if (n->mux == MUX_INPUT) {
            normal = 16 + in->input;
        } else if (n->mux == MUX_TEMPORARY && n->index < 12) {
            // (the normal as the dot products read it: its writers the same at each, normal_read)
            if ((w->normal >= 0 && w->normal != (int)n->index) || !normal_read(p, at, n->index, w)) {
                return false;
            }
            (void)c;
            normal = n->index;
        } else {
            continue;
        }
        if (w->normal >= 0 && w->normal != normal) {
            return false;
        }
        w->normal = normal;
        l->direction = in->constant;
        l->direction_negate = d->negate != 0;
        return true;
    }
    return false;
}

// one light's term at a value: max(t, zero), t a dot product, its multiple by a constant's component, or the maximum
// of a dot product and its multiple by one (a back term)
static bool lit_term(const WlXboxVshProgram *p, LitValue value, LitWalk *w, D3d8LitLight *l) {
    const WlXboxVshInstruction *in = &p->instructions[value.at];
    LitValue v[2];
    unsigned index[2], read[2], which;
    int kind[2], neg[2];

    if (in->mac != MAC_MAX || in->relative) {
        return false;
    }
    for (which = 0; which < 2; which++) {
        kind[which] = operand_of(p, value.at, which, value.comp, &v[which], &index[which], &read[which], &neg[which]);
    }
    for (which = 0; which < 2; which++) {
        const WlXboxVshInstruction *t;
        LitValue u[2], x[2];
        unsigned ui[2], ur[2], xi[2], xr[2], j, m;
        int uk[2], un[2], xk[2], xn[2];

        if (kind[1 - which] != 2 || neg[1 - which] || read[1 - which] > 2 || kind[which] != 1 || neg[which]) {
            continue;
        }
        if (w->lit->zero != 0xFFu && (w->lit->zero != index[1 - which] || w->lit->zero_c != read[1 - which])) {
            return false;
        }
        w->lit->zero = (uint8_t)index[1 - which];
        w->lit->zero_c = (uint8_t)read[1 - which];
        if (lit_dot(p, v[which].at, w, l)) {
            return true;
        }
        t = &p->instructions[v[which].at];
        for (j = 0; j < 2; j++) {
            uk[j] = operand_of(p, v[which].at, j, v[which].comp, &u[j], &ui[j], &ur[j], &un[j]);
        }
        if (t->mac == MAC_MUL && !t->relative) {
            // (k dot: a dot product times a constant's component)
            for (j = 0; j < 2; j++) {
                if (uk[j] == 1 && !un[j] && uk[1 - j] == 3 && !un[1 - j] && lit_dot(p, u[j].at, w, l)) {
                    l->scaled = 1;
                    l->scale = (uint8_t)ui[1 - j];
                    l->scale_c = (uint8_t)ur[1 - j];
                    return true;
                }
            }
            return false;
        }
        if (t->mac != MAC_MAX || t->relative) {
            return false;
        }
        // (max(d, b d): the dot product one operand, the other its multiple by a constant)
        for (j = 0; j < 2; j++) {
            const WlXboxVshInstruction *mul;

            if (uk[j] != 1 || uk[1 - j] != 1 || un[j] || !lit_dot(p, u[j].at, w, l)) {
                continue;
            }
            mul = &p->instructions[u[1 - j].at];
            if (mul->mac != MAC_MUL || mul->relative) {
                return false;
            }
            for (m = 0; m < 2; m++) {
                xk[m] = operand_of(p, u[1 - j].at, m, u[1 - j].comp, &x[m], &xi[m], &xr[m], &xn[m]);
            }
            for (m = 0; m < 2; m++) {
                if (xk[m] == 1 && x[m].at == u[j].at && x[m].comp == u[j].comp && xk[1 - m] == 3) {
                    l->has_back = 1;
                    l->back = (uint8_t)xi[1 - m];
                    l->back_c = (uint8_t)xr[1 - m];
                    l->back_negate = (uint8_t)((un[1 - j] + xn[0] + xn[1]) & 1);
                    return true;
                }
            }
            return false;
        }
        return false;
    }
    return false;
}

// ---- skinrest: a point light's term (Halo's 9d2757d2, 8f831b43: two such lights and two at infinity) ----------
// The product of max(1 - k d^2, 0) (d^2 = L . L, L = c[position] - P, P the world position), clamp(dot(unit(L), n), 0,
// 1) and, where it has one, clamp(a dot(unit(L), s c[spot]) + b, 0, 1) (unit(L) = L rsq(L . L)), each factor's clamps
// maxima with the 0 (v[zero]) and minima with a 1 (v[one]) of inputs no array gives, in any order of the products.

static long ilu_writer(const WlXboxVshProgram *p, long before, unsigned t, unsigned component);
static long writer_xyz(const WlXboxVshProgram *p, long before, unsigned t);
static bool eye_vector(const WlXboxVshProgram *p, long before, unsigned t, unsigned *eye, long *at);
static bool temp_xyz(const WlXboxVshOperand *o, bool four, bool negate, unsigned *t);

// an input's component v[index].read as the walk's 0 (one false) or 1 (one true): the same one every time
static bool unit_input(LitWalk *w, unsigned index, unsigned read, bool one) {
    uint8_t *r = one ? &w->lit->one : &w->lit->zero, *c = one ? &w->lit->one_c : &w->lit->zero_c;

    if (read > 3u || (*r != 0xFFu && (*r != index || *c != read))) {
        return false;
    }
    *r = (uint8_t)index;
    *c = (uint8_t)read;
    return true;
}

// the clamps of a value (a maximum with the 0, a minimum with the 1, each once at most): the value inside them
static LitValue unclamped(const WlXboxVshProgram *p, LitValue v, LitWalk *w, bool *lo, bool *hi) {
    unsigned n;

    *lo = *hi = false;
    for (n = 0; n < 2; n++) {
        const WlXboxVshInstruction *in = &p->instructions[v.at];
        LitValue u[2];
        unsigned index[2], read[2], which;
        int kind[2], neg[2];
        const bool max = in->mac == MAC_MAX;

        if ((!max && in->mac != MAC_MIN) || in->relative || (max ? *lo : *hi)) {
            return v;
        }
        for (which = 0; which < 2; which++) {
            kind[which] = operand_of(p, v.at, which, v.comp, &u[which], &index[which], &read[which], &neg[which]);
        }
        for (which = 0; which < 2; which++) {
            if (kind[which] == 1 && !neg[which] && kind[1 - which] == 2 && !neg[1 - which] &&
                unit_input(w, index[1 - which], read[1 - which], !max)) {
                break;
            }
        }
        if (which == 2) {
            return v;
        }
        *(max ? lo : hi) = true;
        v = u[which];
    }
    return v;
}

// unit(L) as `before` reads temporary t: L times a component of rsq(L . L), L = c[position] - P (into *position)
static bool unit_light(const WlXboxVshProgram *p, long before, unsigned t, unsigned *position) {
    long unit = writer_xyz(p, before, t), rsq, len, l1, l2;
    const WlXboxVshInstruction *in;
    unsigned which, te = 0, tr = 0, q = 0, tl, a = 0, b = 0, pos2 = 0;
    bool found = false;

    if (unit < 0 || p->instructions[unit].mac != MAC_MUL || p->instructions[unit].relative) {
        return false;
    }
    in = &p->instructions[unit];
    for (which = 0; which < 2 && !found; which++) {
        const WlXboxVshOperand *r = &in->operands[1 - which];

        q = r->swizzle[0];
        found = temp_xyz(&in->operands[which], false, false, &te) && r->mux == MUX_TEMPORARY && r->index < 12u &&
                !r->negate && r->swizzle[1] == q && r->swizzle[2] == q;
        tr = r->index;
    }
    rsq = found ? ilu_writer(p, unit, tr, q) : -1;
    if (rsq < 0 || p->instructions[rsq].ilu != ILU_RSQ || p->instructions[rsq].operands[2].mux != MUX_TEMPORARY ||
        p->instructions[rsq].operands[2].negate) {
        return false;
    }
    tl = p->instructions[rsq].operands[2].index;
    len = writer(p, rsq, tl, p->instructions[rsq].operands[2].swizzle[0]);
    if (len < 0 || p->instructions[len].mac != MAC_DP3 || p->instructions[len].relative ||
        !temp_xyz(&p->instructions[len].operands[0], false, false, &a) ||
        !temp_xyz(&p->instructions[len].operands[1], false, false, &b) || a != b) {
        return false;
    }
    return eye_vector(p, unit, te, position, &l1) && eye_vector(p, len, a, &pos2, &l2) && l1 == l2 &&
           *position == pos2;
}

// a value that is a temporary's component read through the operand `which` of the instruction at `at`
static bool temp_value(const WlXboxVshProgram *p, long at, unsigned which, unsigned comp, LitValue *v) {
    unsigned index, read;
    int neg;

    return operand_of(p, at, which, comp, v, &index, &read, &neg) == 1 && !neg;
}

// one factor of a point light's term at v (its clamps taken off), into *l: 1 the attenuation, 2 the diffuse term, 3 the
// cone, 0 none
static int point_factor(const WlXboxVshProgram *p, LitValue v, LitWalk *w, D3d8LitLight *l) {
    const WlXboxVshInstruction *in;
    LitValue x, u[3];
    unsigned index[3], read[3], which, position = 0, t = 0, tn = 0;
    int kind[3], neg[3];
    bool lo, hi;

    x = unclamped(p, v, w, &lo, &hi);
    if (!lo) {
        return 0;
    }
    in = &p->instructions[x.at];
    if (in->relative) {
        return 0;
    }
    for (which = 0; which < 3; which++) {
        kind[which] = operand_of(p, x.at, which, x.comp, &u[which], &index[which], &read[which], &neg[which]);
    }
    if (in->mac == MAC_MAD) {
        // (1 - k d^2: d^2 the dot product of L with itself, k a constant's component, the 1 an input's)
        for (which = 0; which < 2; which++) {
            if (kind[which] == 1 && !neg[which] && kind[1 - which] == 3) {
                break;
            }
        }
        if (which == 2 || kind[2] != 2 || neg[2] || !unit_input(w, index[2], read[2], true)) {
            return 0;
        }
        in = &p->instructions[u[which].at];
        if (in->mac != MAC_DP3 || in->relative || !temp_xyz(&in->operands[0], false, false, &t) ||
            !temp_xyz(&in->operands[1], false, false, &tn) || t != tn ||
            !eye_vector(p, u[which].at, t, &position, &(long){0})) {
            return 0;
        }
        l->position = (uint8_t)position;
        l->k = (uint8_t)index[1 - which];
        l->k_c = (uint8_t)read[1 - which];
        l->k_negate = (uint8_t)(neg[1 - which] ? 0u : 1u); // (1 - k d^2 where the constant is negated)
        return 1;
    }
    if (in->mac == MAC_DP3) {
        // (the dot product of unit(L) and the normal, the normal as the program ends: lit_dot's)
        for (which = 0; which < 2; which++) {
            const WlXboxVshOperand *n = &in->operands[which];
            int normal = -1;
            unsigned c;

            if (!temp_xyz(&in->operands[1 - which], false, false, &t) || !unit_light(p, x.at, t, &position)) {
                continue;
            }
            if (n->mux == MUX_INPUT && xyz(n)) {
                normal = 16 + in->input;
            } else if (temp_xyz(n, false, false, &tn)) {
                if ((w->normal >= 0 && w->normal != (int)tn) || !normal_read(p, x.at, tn, w)) {
                    return 0;
                }
                (void)c;
                normal = (int)tn;
            }
            if (normal < 0 || (w->normal >= 0 && w->normal != normal)) {
                return 0;
            }
            w->normal = normal;
            l->position = (uint8_t)position;
            return 2;
        }
        return 0;
    }
    if (in->mac == MAC_ADD && hi) {
        // (the cone: a dot(unit(L), s c[spot]) + b, a and b constants' components)
        const WlXboxVshInstruction *m, *d;
        LitValue s;
        unsigned j, mi[2], mr[2], ci = 0, cr = 0;
        int mk[2], mn[2], cn = 0;

        for (which = 0; which < 3; which += 2) {
            if (kind[which] == 1 && !neg[which] && kind[2 - which] == 3) {
                break;
            }
        }
        if (which > 2) {
            return 0;
        }
        s = u[which];
        ci = index[2 - which];
        cr = read[2 - which];
        cn = neg[2 - which];
        m = &p->instructions[s.at];
        if (m->mac != MAC_MUL || m->relative) {
            return 0;
        }
        for (j = 0; j < 2; j++) {
            mk[j] = operand_of(p, s.at, j, s.comp, &u[j], &mi[j], &mr[j], &mn[j]);
        }
        for (j = 0; j < 2; j++) {
            if (mk[j] == 1 && mk[1 - j] == 3) {
                break;
            }
        }
        if (j == 2) {
            return 0;
        }
        d = &p->instructions[u[j].at];
        if (d->mac != MAC_DP3 || d->relative) {
            return 0;
        }
        for (which = 0; which < 2; which++) {
            const WlXboxVshOperand *o = &d->operands[1 - which];

            if (temp_xyz(&d->operands[which], false, false, &t) && unit_light(p, u[j].at, t, &position) &&
                o->mux == MUX_CONSTANT && o->swizzle[0] == 0 && o->swizzle[1] == 1 && o->swizzle[2] == 2) {
                l->spot = 1;
                l->spot_dir = d->constant;
                l->spot_negate = o->negate != 0;
                l->spot_a = (uint8_t)mi[1 - j];
                l->spot_a_c = (uint8_t)mr[1 - j];
                l->spot_a_negate = (uint8_t)((mn[0] + mn[1]) & 1);
                l->spot_b = (uint8_t)ci;
                l->spot_b_c = (uint8_t)cr;
                l->spot_b_negate = (uint8_t)(cn != 0);
                l->position = (uint8_t)position;
                return 3;
            }
        }
        return 0;
    }
    return 0;
}

// a point light's term at value: products of its factors (one attenuation, one diffuse term, a cone or none), the
// same light's each (into *l)
static bool point_product(const WlXboxVshProgram *p, LitValue v, LitWalk *w, D3d8LitLight *l, unsigned *have,
                          unsigned depth) {
    const WlXboxVshInstruction *in = &p->instructions[v.at];
    D3d8LitLight f;
    LitValue u[2];
    int kind;

    memset(&f, 0, sizeof f);
    kind = point_factor(p, v, w, &f);
    if (kind != 0) {
        if ((*have & (1u << kind)) || (*have != 0 && f.position != l->position)) {
            return false;
        }
        *have |= 1u << kind;
        l->position = f.position;
        if (kind == 1) {
            l->k = f.k;
            l->k_c = f.k_c;
            l->k_negate = f.k_negate;
        } else if (kind == 3) {
            l->spot = 1;
            l->spot_dir = f.spot_dir;
            l->spot_negate = f.spot_negate;
            l->spot_a = f.spot_a;
            l->spot_a_c = f.spot_a_c;
            l->spot_a_negate = f.spot_a_negate;
            l->spot_b = f.spot_b;
            l->spot_b_c = f.spot_b_c;
            l->spot_b_negate = f.spot_b_negate;
        }
        return true;
    }
    if (depth == 0 || in->mac != MAC_MUL || in->relative || !temp_value(p, v.at, 0, v.comp, &u[0]) ||
        !temp_value(p, v.at, 1, v.comp, &u[1])) {
        return false;
    }
    return point_product(p, u[0], w, l, have, depth - 1u) && point_product(p, u[1], w, l, have, depth - 1u);
}

static bool point_term(const WlXboxVshProgram *p, LitValue value, LitWalk *w, D3d8LitLight *l) {
    const uint8_t zero = w->lit->zero, zero_c = w->lit->zero_c, one = w->lit->one, one_c = w->lit->one_c;
    const int normal = w->normal;
    const long nw[3] = {w->nw[0], w->nw[1], w->nw[2]}, normal_at = w->normal_at;
    unsigned have = 0;

    if (!point_product(p, value, w, l, &have, 3u) || (have & 6u) != 6u) {
        // (the walk's 0, 1 and normal as they were)
        w->lit->zero = zero;
        w->lit->zero_c = zero_c;
        w->lit->one = one;
        w->lit->one_c = one_c;
        w->normal = normal;
        memcpy(w->nw, nw, sizeof nw);
        w->normal_at = normal_at;
        return false;
    }
    l->point = 1;
    return true;
}

// ---- skinrest: colour 0's alpha made from the world position (Halo's 8f831b43: a fade by two planes) -------------
// Where d0's w is no move the lit shape takes, it may still be a function of the world position alone: the instructions
// its value is made by (a walk back from its last write through the components each reads) reading the world
// temporary only as the clip-space position reads it (the world rows' dph of v0), constants (not by a0), inputs and
// temporaries those instructions write. The draw then makes each vertex's world position (its key's rows through V's
// inverse, world_at) and runs those instructions alone for it, as the program would (D3D8_LIT_ALPHA_SLICE).

// the components operand `which` of the instruction at `at` reads for its unit's result components `need` (bit 8 >> c)
static unsigned slice_reads(const WlXboxVshInstruction *in, bool ilu, unsigned which, unsigned need) {
    const WlXboxVshOperand *o = &in->operands[which];
    unsigned c, reads = 0;

    if (ilu) {
        if (which != 2) {
            return 0;
        }
        if (in->ilu != ILU_MOV) {
            return 0xFu; // (the scalar functions read x, the others more: every component taken)
        }
    } else {
        switch (in->mac) {
        case MAC_DP3:
            return which < 2 ? 0x7u : 0u;
        case MAC_DPH:
            return which == 0 ? 0x7u : which == 1 ? 0xFu : 0u;
        case MAC_DP4:
            return which < 2 ? 0xFu : 0u;
        case MAC_MOV:
            if (which != 0) {
                return 0;
            }
            break;
        case MAC_ADD:
            if (which == 1) {
                return 0;
            }
            break;
        case MAC_MAD:
            break;
        default:
            if (which == 2) {
                return 0; // (mul, min, max, slt, sge: a and b)
            }
            break;
        }
    }
    for (c = 0; c < 4; c++) {
        if (need & (8u >> c)) {
            reads |= 1u << o->swizzle[c];
        }
    }
    return reads; // (bit c: component c)
}

static bool alpha_slice(const WlXboxVshProgram *p, D3d8LitShape *lit) {
    static uint8_t need[WL_XBOX_VSH_MAX_INSTRUCTIONS][2];
    const WlXboxVshWorldPosition *world = &p->world;
    long at = -1, pos = -1, ww[3], i;
    unsigned c, n = 0, unit;

    if (!world->found || p->count > WL_XBOX_VSH_MAX_INSTRUCTIONS) {
        return false;
    }
    memset(need, 0, sizeof need);
    for (i = (long)p->count - 1; i >= 0; i--) {
        const WlXboxVshInstruction *in = &p->instructions[i];

        if (at < 0 && in->output_mask && in->output_is_register && in->output_address == OUTPUT_D0 &&
            (in->output_mask & 1u)) {
            at = i;
        }
    }
    for (i = 0; i < (long)p->count && pos < 0; i++) {
        // (the first write of the clip-space position: what it reads of the world temporary is the world position)
        const WlXboxVshInstruction *in = &p->instructions[i];

        if (in->output_mask && in->output_is_register && in->output_address == 0 && !in->output_from_ilu &&
            in->operands[0].mux == MUX_TEMPORARY && in->operands[0].index == world->temporary) {
            pos = i;
        }
    }
    if (at < 0 || pos < 0) {
        return false;
    }
    for (c = 0; c < 3; c++) {
        ww[c] = writer(p, pos, world->temporary, c);
        if (ww[c] < 0) {
            return false;
        }
    }
    need[at][p->instructions[at].output_from_ilu ? 1 : 0] = 1u; // (d0's w)
    for (i = at; i >= 0; i--) {
        const WlXboxVshInstruction *in = &p->instructions[i];

        if (need[i][0] == 0 && need[i][1] == 0) {
            continue;
        }
        if (in->relative || in->mac == MAC_ARL || in->captures_clip || n == D3D8_LIT_SLICE) {
            return false;
        }
        if (need[i][0] && !(in->mac == MAC_MOV || in->mac == MAC_MUL || in->mac == MAC_ADD || in->mac == MAC_MAD ||
                            in->mac == MAC_DP3 || in->mac == MAC_DPH || in->mac == MAC_DP4 || in->mac == MAC_MIN ||
                            in->mac == MAC_MAX || in->mac == MAC_SLT || in->mac == MAC_SGE)) {
            return false;
        }
        if (need[i][1] && in->ilu == ILU_NOP) {
            return false;
        }
        for (unit = 0; unit < 2; unit++) {
            unsigned which;

            for (which = 0; which < 3 && need[i][unit]; which++) {
                const WlXboxVshOperand *o = &in->operands[which];
                const unsigned reads = slice_reads(in, unit == 1, which, need[i][unit]);

                for (c = 0; c < 4; c++) {
                    long a;

                    if (!(reads & (1u << c)) || o->mux != MUX_TEMPORARY) {
                        continue;
                    }
                    if (o->index >= 12u) {
                        return false;
                    }
                    a = writer(p, i, o->index, c);
                    if (o->index == world->temporary && c < 3 && a == ww[c]) {
                        continue; // (the world position, made by the draw)
                    }
                    if (a >= 0) {
                        need[a][0] |= (uint8_t)(8u >> c);
                    } else if (a == -2) {
                        a = ilu_writer(p, i, o->index, c);
                        if (a < 0) {
                            return false;
                        }
                        need[a][1] |= (uint8_t)(8u >> c);
                    } // (else none: 0, as the interpreter starts it)
                }
            }
        }
        n++;
    }
    lit->slice_n = 0;
    for (i = 0; i <= at; i++) {
        if (need[i][0] || need[i][1]) {
            lit->slice[lit->slice_n] = (uint8_t)i;
            lit->slice_part[lit->slice_n++] = (uint8_t)((need[i][0] ? 1u : 0u) | (need[i][1] ? 2u : 0u));
        }
    }
    lit->alpha = D3D8_LIT_ALPHA_SLICE;
    return true;
}

// an operand's four components at a vertex (the slice's registers r, its inputs in, the constants c)
static void slice_operand(const WlXboxVshInstruction *in, unsigned which, const float (*r)[4], const float (*in4)[4],
                          const float (*c)[4], float out[4]) {
    const WlXboxVshOperand *o = &in->operands[which];
    const float *v = o->mux == MUX_TEMPORARY ? r[o->index] : o->mux == MUX_INPUT ? in4[in->input] : c[in->constant];
    unsigned k;

    for (k = 0; k < 4; k++) {
        out[k] = o->negate ? -v[o->swizzle[k]] : v[o->swizzle[k]];
    }
}

// d0's w at a vertex of world position pw (the shape's slice run for it)
static __attribute__((noinline)) float slice_alpha(const WlXboxVshProgram *p, const D3d8LitShape *lit,
                                                   const float (*c)[4], const float (*in4)[4], const float pw[3]) {
    float r[12][4], alpha = 0.0f;
    unsigned n, k;

    memset(r, 0, sizeof r);
    for (k = 0; k < 3; k++) {
        r[p->world.temporary][k] = pw[k];
    }
    for (n = 0; n < lit->slice_n; n++) {
        const WlXboxVshInstruction *in = &p->instructions[lit->slice[n]];
        float a[4], b[4], cc[4], m[4] = {0.0f, 0.0f, 0.0f, 0.0f}, u[4] = {0.0f, 0.0f, 0.0f, 0.0f}, d;

        slice_operand(in, 0, (const float (*)[4])r, in4, c, a);
        slice_operand(in, 1, (const float (*)[4])r, in4, c, b);
        slice_operand(in, 2, (const float (*)[4])r, in4, c, cc);
        if (lit->slice_part[n] & 1u) {
            switch (in->mac) {
            case MAC_DP3:
            case MAC_DPH:
            case MAC_DP4:
                d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] +
                    (in->mac == MAC_DP4 ? a[3] * b[3] : in->mac == MAC_DPH ? b[3] : 0.0f);
                m[0] = m[1] = m[2] = m[3] = d;
                break;
            default:
                for (k = 0; k < 4; k++) {
                    m[k] = in->mac == MAC_MOV   ? a[k]
                           : in->mac == MAC_MUL ? a[k] * b[k]
                           : in->mac == MAC_ADD ? a[k] + cc[k]
                           : in->mac == MAC_MAD ? a[k] * b[k] + cc[k]
                           : in->mac == MAC_MIN ? (a[k] < b[k] ? a[k] : b[k])
                           : in->mac == MAC_MAX ? (a[k] >= b[k] ? a[k] : b[k])
                           : in->mac == MAC_SLT ? (a[k] < b[k] ? 1.0f : 0.0f)
                                                : (a[k] >= b[k] ? 1.0f : 0.0f);
                }
                break;
            }
        }
        if (lit->slice_part[n] & 2u) {
            if (in->ilu == ILU_MOV) {
                memcpy(u, cc, sizeof u);
            } else {
                wl_xbox_vsh_ilu(in->ilu, cc, u);
            }
        }
        // (both units read the registers as they were; then each writes)
        if ((lit->slice_part[n] & 1u) && in->mac_mask) {
            for (k = 0; k < 4; k++) {
                if (in->mac_mask & (8u >> k)) {
                    r[in->temporary][k] = m[k];
                }
            }
        }
        if ((lit->slice_part[n] & 2u) && in->ilu_mask) {
            const unsigned t = in->mac != MAC_NOP ? 1u : in->temporary;

            for (k = 0; k < 4; k++) {
                if (in->ilu_mask & (8u >> k)) {
                    r[t][k] = u[k];
                }
            }
        }
        if (in->output_mask && in->output_is_register && in->output_address == OUTPUT_D0 && (in->output_mask & 1u)) {
            alpha = in->output_from_ilu ? u[3] : m[3];
        }
    }
    return alpha;
}

// d0's component (0..2) at value: the ambient, and each term a colour's component times a light's term
static bool lit_sum(const WlXboxVshProgram *p, LitValue value, unsigned component, LitWalk *w, D3d8LitLight *lights,
                    unsigned *count, int *ambient) {
    for (;;) {
        const WlXboxVshInstruction *in = &p->instructions[value.at];
        LitValue v[3];
        unsigned index[3], read[3], which;
        int kind[3], neg[3];

        for (which = 0; which < 3; which++) {
            kind[which] = operand_of(p, value.at, which, value.comp, &v[which], &index[which], &read[which], &neg[which]);
        }
        if (in->mac == MAC_MOV) {
            if (kind[0] == 3 && !neg[0] && read[0] == component) {
                *ambient = (int)index[0];
                return true;
            }
            if (kind[0] != 1 || neg[0]) {
                return false;
            }
            value = v[0];
            continue;
        }
        if (in->mac != MAC_MAD || *count >= D3D8_LIT_LIGHTS) {
            return false;
        }
        for (which = 0; which < 2; which++) {
            if (kind[which] == 3 && !neg[which] && read[which] == component && kind[1 - which] == 1 && !neg[1 - which]) {
                break;
            }
        }
        if (which == 2) {
            return false;
        }
        memset(&lights[*count], 0, sizeof lights[*count]);
        lights[*count].color = (uint8_t)index[which];
        if (!lit_term(p, v[1 - which], w, &lights[*count])) {
            // (skinrest: a point light's)
            memset(&lights[*count], 0, sizeof lights[*count]);
            lights[*count].color = (uint8_t)index[which];
            if (!point_term(p, v[1 - which], w, &lights[*count])) {
                return false;
            }
        }
        (*count)++;
        if (kind[2] == 3 && !neg[2] && read[2] == component) {
            *ambient = (int)index[2];
            return true;
        }
        if (kind[2] != 1 || neg[2]) {
            return false;
        }
        value = v[2];
    }
}

// the lights of d0's r, g and b (the same for each), and its normal (into w->normal)
static bool lights_shape(const WlXboxVshProgram *p, LitWalk *w) {
    D3d8LitLight lights[3][D3D8_LIT_LIGHTS];
    unsigned counts[3], component, n;
    int ambients[3];

    memset(lights, 0, sizeof lights);
    for (component = 0; component < 3; component++) {
        LitValue value = {-1, component};
        long index;

        // (the last instruction to write d0's component: a MAC's result)
        for (index = (long)p->count - 1; index >= 0; index--) {
            const WlXboxVshInstruction *in = &p->instructions[index];

            if (in->output_mask && in->output_is_register && in->output_address == OUTPUT_D0 &&
                (in->output_mask & (8u >> component)) && (in->output_from_ilu ? in->ilu : in->mac) != 0) {
                if (!in->output_from_ilu) {
                    value.at = index;
                }
                break;
            }
        }
        counts[component] = 0;
        ambients[component] = -1;
        if (value.at < 0 || !lit_sum(p, value, component, w, lights[component], &counts[component], &ambients[component])) {
            return false;
        }
    }
    for (component = 1; component < 3; component++) {
        if (counts[component] != counts[0] || ambients[component] != ambients[0]) {
            return false;
        }
        for (n = 0; n < counts[0]; n++) {
            if (memcmp(&lights[component][n], &lights[0][n], sizeof lights[0][n]) != 0) {
                return false;
            }
        }
    }
    if (counts[0] == 0 || w->normal < 0 || w->lit->zero == 0xFFu || ambients[0] < 0) {
        return false;
    }
    w->lit->count = (uint8_t)counts[0];
    w->lit->ambient = (uint8_t)ambients[0];
    memcpy(w->lit->lights, lights[0], sizeof w->lit->lights);
    return true;
}

void d3d8_lit_shape(const WlXboxVshProgram *program, const D3d8Decl *decl, D3d8LitShape *lit) {
    LitWalk w;
    bool ok;

    (void)decl;
    memset(lit, 0, sizeof *lit);
    lit->zero = 0xFFu;
    lit->one = 0xFFu;
    w.lit = lit;
    w.normal = -1;
    w.normal_at = (long)program->count;
    w.nw[0] = w.nw[1] = w.nw[2] = -1;
    // (skinrest: else an alpha made from the world position)
    ok = lights_shape(program, &w) && (alpha_shape(program, lit) || alpha_slice(program, lit));
    if (ok && w.normal >= 16) {
        lit->kind = D3D8_LIT_INPUT; // (the input itself, as fetched)
        lit->reg = (uint8_t)(w.normal - 16);
    } else if (ok) {
        unsigned c;

        // (the normal's shape where the dot products read it; skinrest: it may be made again after them)
        ok = normal_shape(program, w.normal_at, (unsigned)w.normal, lit);
        for (c = 0; c < 3; c++) {
            lit->late |= w.nw[c] != writer(program, (long)program->count, (unsigned)w.normal, c) ? 1u : 0u;
        }
    }
    if (!ok) {
        memset(lit, 0, sizeof *lit);
    }
}

// ---- the draw ----------------------------------------------------------------------------------------------------

// the components of v[r] the declaration streams (0: none)
static uint32_t streamed(const D3d8Decl *decl, unsigned r) {
    uint32_t i, n = 0;

    for (i = 0; i < decl->count; i++) {
        if (decl->el[i].reg == r) {
            n = decl->el[i].type == D3D8_VSDT_FLOAT2H ? 4u : (decl->el[i].type >> 4) & 0xFu;
        }
    }
    return (decl->regs >> r & 1u) ? n : 0u;
}

static uint8_t byte01(float v) {
    float f = v * 255.0f + 0.5f;

    return (uint8_t)(f > 0.0f ? (f < 255.0f ? f : 255.0f) : 0.0f);
}

static bool refused(uint32_t *why) {
    (*why)++;
    return false;
}

// M^T M the identity within D3D8_LIT_UNIT (|M n| of unit length for every n of unit length)
static bool unit_within(const float m[3][3], float within) {
    unsigned i, j;

    for (i = 0; i < 3; i++) {
        for (j = i; j < 3; j++) {
            float d = m[0][i] * m[0][j] + m[1][i] * m[1][j] + m[2][i] * m[2][j] - (i == j ? 1.0f : 0.0f);

            if (!(fabsf(d) <= within)) {
                return false;
            }
        }
    }
    return true;
}

static bool unit_matrix(const float m[3][3]) {
    return unit_within(m, D3D8_LIT_UNIT);
}

// skinkeys (an approximation on purpose): a palette matrix (or a blended vertex's normal) that blends two
// nodes far apart shortens the normal the program lights from, where GX makes it of unit length; GX lights it all the
// same where its squared length is within D3D8_SKW_LIT_LOOSE of 1 (|M n| from about 0.77: two nodes up to about 78
// degrees apart at a half and half blend), its diffuse terms up to that much brighter at a joint than the program's. The switch "d3d8skinkeysold" refuses it, exactly as before.
#define D3D8_SKW_LIT_LOOSE 0.4f

static bool unit_loose(WlD3d8Device *dev, const float m[3][3]) {
    if (unit_matrix(m)) {
        return true;
    }
    if (d3d8_skinkeys_old() || !unit_within(m, D3D8_SKW_LIT_LOOSE)) {
        return false;
    }
    dev->skw_loose = dev->draw;
    return true;
}

// the inverse of a 3x3 matrix (false: singular, against its own scale)
static bool inverse3(const float a[3][3], float out[3][3]) {
    float c00 = a[1][1] * a[2][2] - a[1][2] * a[2][1], c01 = a[1][2] * a[2][0] - a[1][0] * a[2][2];
    float c02 = a[1][0] * a[2][1] - a[1][1] * a[2][0], det = a[0][0] * c00 + a[0][1] * c01 + a[0][2] * c02, k, big = 0.0f;
    unsigned i, j;

    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) {
            big = fabsf(a[i][j]) > big ? fabsf(a[i][j]) : big;
        }
    }
    if (!(fabsf(det) > 1e-6f * big * big * big)) {
        return false;
    }
    k = 1.0f / det;
    out[0][0] = c00 * k;
    out[1][0] = c01 * k;
    out[2][0] = c02 * k;
    out[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) * k;
    out[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) * k;
    out[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) * k;
    out[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) * k;
    out[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) * k;
    out[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) * k;
    return true;
}

// litplan: each input normal of unit length (d3d8_lit_plan's check) from vertex `from` on
static bool inputs_unit(const WlD3d8Device *dev, unsigned reg, uint32_t from, uint32_t m) {
    uint32_t v;

    for (v = from; v < m; v++) {
        const float *nv = dev->inputs[v][reg];
        float d = nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2] - 1.0f;

        if (!(fabsf(d) <= D3D8_LIT_UNIT)) {
            return false;
        }
    }
    return true;
}

// litplan: blend_normals' vertices of one weight (Halo's), each vertex's input normal checked in the same pass
// (d3d8_lit_plan's check, not made before: `inputs`), the sums in registers: the products and sums of the loop over
// the weights in its order, to the bit. A refusal counted as the two passes before count it: the input's check first.
static __attribute__((noinline)) bool blend_normals_one(WlD3d8Device *dev, uint32_t m, bool inputs, unsigned reg) {
    const D3d8SkinBlend *b = &dev->blend;
    const uint8_t *slot = dev->skin.slot;
    const unsigned at = dev->vs->shape.blend_weight_at[0];
    const uint32_t loose_was = dev->skw_loose;
    const bool strict = d3d8_skinkeys_old();
    float(*o)[3] = dev->blend.normal;
    uint32_t n;

    for (n = 0; n < m; n++) {
        const float *in = (const float *)(const void *)dev->inputs[n]; // (the vertex's registers, 4 floats each)
        const float n0 = in[4u * reg], n1 = in[4u * reg + 1u], n2 = in[4u * reg + 2u], x = in[at];
        const float(*a)[3] = (const float(*)[3])b->nrm0[slot[n]];
        const float(*e)[3] = (const float(*)[3])b->nrmd[slot[n]][0];
        float o0, o1, o2, d;

        if (inputs) {
            d = n0 * n0 + n1 * n1 + n2 * n2 - 1.0f;
            if (!(fabsf(d) <= D3D8_LIT_UNIT)) {
                dev->skw_loose = loose_was;
                return refused(&dev->dstats.lit_cpu_normal);
            }
        }
        o0 = a[0][0] * n0 + a[0][1] * n1 + a[0][2] * n2;
        o1 = a[1][0] * n0 + a[1][1] * n1 + a[1][2] * n2;
        o2 = a[2][0] * n0 + a[2][1] * n1 + a[2][2] * n2;
        o0 += x * (e[0][0] * n0 + e[0][1] * n1 + e[0][2] * n2);
        o1 += x * (e[1][0] * n0 + e[1][1] * n1 + e[1][2] * n2);
        o2 += x * (e[2][0] * n0 + e[2][1] * n1 + e[2][2] * n2);
        o[n][0] = o0;
        o[n][1] = o1;
        o[n][2] = o2;
        d = o0 * o0 + o1 * o1 + o2 * o2 - 1.0f;
        if (!(fabsf(d) <= D3D8_LIT_UNIT)) {
            // (unit_loose's approximation, a vertex at a time)
            if (strict || !(fabsf(d) <= D3D8_SKW_LIT_LOOSE)) {
                if (inputs && !inputs_unit(dev, reg, n + 1u, m)) {
                    dev->skw_loose = loose_was;
                    return refused(&dev->dstats.lit_cpu_normal);
                }
                dev->dstats.skw_lit_refused++;
                return refused(&dev->dstats.lit_cpu_matrix);
            }
            dev->skw_loose = dev->draw;
        }
    }
    return true;
}

// skinkeys: a blended palette draw's normals (D3d8SkinBlend: skin_blend_plan's), each vertex's s W n made by the
// processor from its pair's rows blended by its weights (W = V^-1 C over the rows x, y and w, as normal_matrices
// makes a slot's: linear in the rows, so each pair's W at the weights 0 and each weight's change), GX's normal
// matrix the identity; each of unit length to within D3D8_LIT_UNIT (else refused: a blend of nodes far apart, as
// normal_matrices refuses its matrix)
static bool blend_normals(WlD3d8Device *dev, float s, unsigned reg, uint32_t m, D3d8Lit *out, bool inputs) {
    static const unsigned sel[3] = {0u, 1u, 3u};
    const WlXboxVshWorldPosition *w = &dev->vs->program->world;
    const float(*c)[4] = (const float(*)[4])dev->constants;
    const D3d8ProgramShape *shape = &dev->vs->shape;
    D3d8SkinBlend *b = &dev->blend;
    const D3d8Skin *sk = &dev->skin;
    float v[3][3], vi[3][3];
    unsigned i, j, k, q;
    uint32_t n;

    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) {
            v[i][j] = c[w->constant[sel[i]]][j];
        }
    }
    // (litplan: a refusal counted as the input's check first, as d3d8_lit_plan's pass before counts it)
    if (!inverse3(v, vi)) {
        return refused(inputs && !inputs_unit(dev, reg, 0, m) ? &dev->dstats.lit_cpu_normal
                                                               : &dev->dstats.lit_cpu_matrix);
    }
    b->normal = d3d8_grow(dev, b->normal, &b->normal_cap, m, sizeof *b->normal, false);
    if (b->normal == NULL) {
        return refused(inputs && !inputs_unit(dev, reg, 0, m) ? &dev->dstats.lit_cpu_normal
                                                               : &dev->dstats.lit_cpu_other);
    }
    for (k = 0; k < sk->keys; k++) {
        for (i = 0; i < 3; i++) {
            for (j = 0; j < 3; j++) {
                const float(*r0)[4] = (const float(*)[4])b->rows0[k];

                b->nrm0[k][i][j] = s * (vi[i][0] * r0[sel[0]][j] + vi[i][1] * r0[sel[1]][j] + vi[i][2] * r0[sel[2]][j]);
                for (q = 0; q < b->weights; q++) {
                    const float(*d)[4] = (const float(*)[4])b->rowsd[k][q];

                    b->nrmd[k][q][i][j] = s * (vi[i][0] * d[sel[0]][j] + vi[i][1] * d[sel[1]][j] + vi[i][2] * d[sel[2]][j]);
                }
            }
        }
    }
    if (!g_litplan_old && b->weights == 1u) {
        if (!blend_normals_one(dev, m, inputs, reg)) {
            return false;
        }
        m = 0; // (litplan: made, the loop below not run)
    } else if (inputs && !inputs_unit(dev, reg, 0, m)) {
        return refused(&dev->dstats.lit_cpu_normal);
    }
    for (n = 0; n < m; n++) {
        const unsigned t = sk->slot[n];
        const float(*in)[4] = (const float(*)[4])dev->inputs[n];
        const float n0 = in[reg][0], n1 = in[reg][1], n2 = in[reg][2];
        const float(*a)[3] = (const float(*)[3])b->nrm0[t];
        float *o = b->normal[n], d;

        for (i = 0; i < 3; i++) {
            o[i] = a[i][0] * n0 + a[i][1] * n1 + a[i][2] * n2;
        }
        for (q = 0; q < b->weights; q++) {
            const unsigned at = shape->blend_weight_at[q];
            const float x = in[at / 4u][at % 4u];
            const float(*e)[3] = (const float(*)[3])b->nrmd[t][q];

            for (i = 0; i < 3; i++) {
                o[i] += x * (e[i][0] * n0 + e[i][1] * n1 + e[i][2] * n2);
            }
        }
        d = o[0] * o[0] + o[1] * o[1] + o[2] * o[2] - 1.0f;
        if (!(fabsf(d) <= D3D8_LIT_UNIT)) {
            // (unit_loose's approximation, a vertex at a time)
            if (d3d8_skinkeys_old() || !(fabsf(d) <= D3D8_SKW_LIT_LOOSE)) {
                dev->dstats.skw_lit_refused++;
                return refused(&dev->dstats.lit_cpu_matrix);
            }
            dev->skw_loose = dev->draw;
        }
    }
    memset(out->normals[0], 0, sizeof out->normals[0]);
    out->normals[0][0][0] = out->normals[0][1][1] = out->normals[0][2][2] = 1.0f;
    out->slots = 1;
    b->normal_draw = dev->draw;
    return true;
}

// the normal matrices (slot 0's and, on the palette, each slot's; a draw split in pieces, each of its matrices'): s
// times the program's rows
// (litplan: inputs, each vertex's input normal not checked yet: blend_normals checks it)
static bool normal_matrices(WlD3d8Device *dev, const D3d8LitShape *lit, bool palette, uint32_t count, D3d8Lit *out,
                            bool inputs) {
    const float(*c)[4] = (const float(*)[4])dev->constants;
    const float s = lit->scaled ? c[lit->scale][lit->scale_c] : 1.0f;
    const D3d8Skin *sk = &dev->skin;
    // (the draw's matrices: GX's slots, or a split draw's all, d3d8_skin_piece loading each piece's)
    const unsigned slots = !palette ? 1u : d3d8_skin_split(dev) ? dev->split.matrices : sk->slots;
    float m[3][3];
    unsigned i, j, k, slot;

    out->slots = palette ? (uint8_t)slots : 0u;
    if (lit->kind != D3D8_LIT_WORLD) {
        // (one matrix for every slot: the identity's or the constant rows')
        for (i = 0; i < 3; i++) {
            for (j = 0; j < 3; j++) {
                m[i][j] = s * (lit->kind == D3D8_LIT_ROWS ? c[lit->rows[i]][j] : (i == j ? 1.0f : 0.0f));
            }
        }
        if (!unit_matrix(m)) {
            return refused(&dev->dstats.lit_cpu_matrix);
        }
        for (slot = 0; slot < slots; slot++) {
            memcpy(out->normals[slot], m, sizeof m);
        }
        return true;
    }
    if (!palette) {
        return refused(&dev->dstats.lit_cpu_other); // (a world's rows of temporaries: the palette's keys' alone)
    } else if (d3d8_blend_on(dev)) {
        // (skinkeys: each vertex's normal blended by the processor)
        return blend_normals(dev, s, lit->reg, count, out, inputs);
    } else {
        // (each slot's rows W from a key's clip-space rows C = V W, V the world-to-clip constants: W = V^-1 C over the
        // rows x, y and w, a projection's independent ones)
        const WlXboxVshWorldPosition *w = &dev->vs->program->world;
        static const unsigned sel[3] = {0u, 1u, 3u};
        float v[3][3], vi[3][3];

        for (i = 0; i < 3; i++) {
            for (j = 0; j < 3; j++) {
                v[i][j] = c[w->constant[sel[i]]][j];
            }
        }
        if (!inverse3(v, vi)) {
            return refused(&dev->dstats.lit_cpu_matrix);
        }
        // (each matrix's from its first key: the key's matrix is dev->split.matrix[key], skin_plan's for every palette
        // draw, a split one's beyond GX's ten too)
        uint64_t done = 0;

        for (k = 0; k < sk->keys; k++) {
            const float(*rows)[4] = sk->row[k]; // (plan: skin_plan's, kept or made)

            slot = dev->split.matrix[k];
            if (slot >= slots || (done >> slot & 1u)) {
                continue;
            }
            done |= 1ull << slot;
            for (i = 0; i < 3; i++) {
                for (j = 0; j < 3; j++) {
                    m[i][j] = s * (vi[i][0] * rows[sel[0]][j] + vi[i][1] * rows[sel[1]][j] + vi[i][2] * rows[sel[2]][j]);
                }
            }
            if (!unit_loose(dev, m)) {
                return refused(&dev->dstats.lit_cpu_matrix);
            }
            memcpy(out->normals[slot], m, sizeof m);
        }
        if (done != (slots >= 64u ? ~0ull : (1ull << slots) - 1u)) {
            return refused(&dev->dstats.lit_cpu_other);
        }
    }
    return true;
}

// ---- skinrest: point lights in GX's eye space --------------------------------------------------------------------
// GX lights a point light from the vertex's position as its position matrix makes it (GX.pdf 6.3), which a palette's
// matrices put in pixels: q = (x w, y w, -w) = M P + m for the world position P (M, m the world-to-clip rows x, y and w
// with the screen-space conversion's s and t folded in), not a space distances are kept in. M = K R (RQ: K upper
// triangular, its last element 1, R a rotation times sigma = |M's last row|, the clip-space w's scale of the world),
// so e = K^-1 q is the world rotated and scaled by sigma: GX's position matrices are loaded times K^-1 and the
// projection times K (a camera's K has no skew: GX's perspective has no x of y), the normal matrices and the lights'
// directions times R / sigma, each point light at K^-1 (M L + m). Halo's attenuation max(1 - k d^2, 0) is not GX's
// 1 / (k0 + k1 d + k2 d^2): the nearest of those over u = d sqrt(k) (the largest difference the least)
// is k0 1.2063, k1 -3.1468 / sqrt(k), k2 7.7868 / k (as d^2 k^-1 ... in u), its largest difference 0.171
// of the light's colour (0.83 at the light, 1.10 at u 0.25, 0.63 at 0.5, 0.31 at 0.75, 0.17 at the edge u 1 where
// Halo's is 0, 0.07 at 1.5), the root of its mean square 0.117 over u up to 1.5. An approximation on purpose (the
// switch "d3d8skinrestold" keeps the processor's).
#define D3D8_POINT_K0 1.20634f
#define D3D8_POINT_K1 (-3.14679f)
#define D3D8_POINT_K2 7.78676f
// the camera's skew (K's x of y) GX's perspective drops, at most this of its x scale
#define D3D8_EYE_SKEW 1.0e-4f

static void world_at(const WlD3d8Device *dev, const float vi[3][3], unsigned key, uint32_t vertex, float out[3]);

static float dot3(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// the eye space's K, K^-1 and R / sigma (into *out) and each point light (bit n of points: GX light n's, the first
// the channel's own, the others its extras) placed in it, its attenuation GX's
static bool eye_plan(WlD3d8Device *dev, bool palette, unsigned points, const float (*places)[3], const float *ks,
                     unsigned count) {
    static const unsigned sel[3] = {0u, 1u, 3u};
    const WlXboxVshWorldPosition *w = &dev->vs->program->world;
    const float(*c)[4] = (const float(*)[4])dev->constants;
    const float *s = c[WL_XBOX_VSH_CONSTANT_BIAS - 38], *t = c[WL_XBOX_VSH_CONSTANT_BIAS - 37];
    D3d8Lit *out = &dev->lit;
    WlGxDirectLighting *l = &out->lighting;
    float mm[3][3], mt[3], r[3][3], ku[3][3], u[3], sigma;
    unsigned i, j, n;

    if (!palette || !w->found) {
        return refused(&dev->dstats.skr_cpu_eye);
    }
    for (j = 0; j < 4; j++) {
        const float x = c[w->constant[sel[0]]][j], y = c[w->constant[sel[1]]][j], ww = c[w->constant[sel[2]]][j];

        if (j < 3) {
            mm[0][j] = x * s[0] + ww * t[0];
            mm[1][j] = y * s[1] + ww * t[1];
            mm[2][j] = -ww;
        } else {
            mt[0] = x * s[0] + ww * t[0];
            mt[1] = y * s[1] + ww * t[1];
            mt[2] = -ww;
        }
    }
    // (RQ by the rows from the last: M = Ku R, R's rows of unit length)
    memset(ku, 0, sizeof ku);
    ku[2][2] = sqrtf(dot3(mm[2], mm[2]));
    if (!(ku[2][2] > 0.0f)) {
        return refused(&dev->dstats.skr_cpu_eye); // (an orthographic projection's: no w of the world)
    }
    for (j = 0; j < 3; j++) {
        r[2][j] = mm[2][j] / ku[2][2];
    }
    ku[1][2] = dot3(mm[1], r[2]);
    for (j = 0; j < 3; j++) {
        u[j] = mm[1][j] - ku[1][2] * r[2][j];
    }
    ku[1][1] = sqrtf(dot3(u, u));
    if (!(ku[1][1] > 0.0f)) {
        return refused(&dev->dstats.skr_cpu_eye);
    }
    for (j = 0; j < 3; j++) {
        r[1][j] = u[j] / ku[1][1];
    }
    ku[0][2] = dot3(mm[0], r[2]);
    ku[0][1] = dot3(mm[0], r[1]);
    for (j = 0; j < 3; j++) {
        u[j] = mm[0][j] - ku[0][2] * r[2][j] - ku[0][1] * r[1][j];
    }
    ku[0][0] = sqrtf(dot3(u, u));
    if (!(ku[0][0] > 0.0f) || !(fabsf(ku[0][1]) <= D3D8_EYE_SKEW * ku[0][0])) {
        return refused(&dev->dstats.skr_cpu_eye); // (a skewed camera: not GX's perspective)
    }
    for (j = 0; j < 3; j++) {
        r[0][j] = u[j] / ku[0][0];
    }
    sigma = ku[2][2];
    memset(out->k, 0, sizeof out->k);
    out->k[0][0] = ku[0][0] / sigma;
    out->k[0][2] = ku[0][2] / sigma;
    out->k[1][1] = ku[1][1] / sigma;
    out->k[1][2] = ku[1][2] / sigma;
    out->k[2][2] = 1.0f;
    // (K^-1 of the upper triangular K, its skew 0)
    memset(out->kinv, 0, sizeof out->kinv);
    out->kinv[0][0] = 1.0f / out->k[0][0];
    out->kinv[0][2] = -out->k[0][2] / out->k[0][0];
    out->kinv[1][1] = 1.0f / out->k[1][1];
    out->kinv[1][2] = -out->k[1][2] / out->k[1][1];
    out->kinv[2][2] = 1.0f;
    memcpy(out->rot, r, sizeof r);
    for (n = 0; n < count; n++) {
        const unsigned light = n == 0 ? 0u : 3u + n;
        float q[3];

        if (!(points & (1u << n))) {
            continue;
        }
        for (i = 0; i < 3; i++) {
            q[i] = dot3(mm[i], places[n]) + mt[i];
        }
        for (i = 0; i < 3; i++) {
            l->position[light][i] = out->kinv[i][0] * q[0] + out->kinv[i][1] * q[1] + out->kinv[i][2] * q[2];
        }
        if (ks[n] > 0.0f) {
            // (u = d sqrt(k) of the world's d, d = d_eye / sigma)
            const float rk = sqrtf(ks[n]) / sigma;

            l->attenuation[light][0] = D3D8_POINT_K0;
            l->attenuation[light][1] = D3D8_POINT_K1 * rk;
            l->attenuation[light][2] = D3D8_POINT_K2 * rk * rk;
        } else {
            l->attenuation[light][0] = 1.0f; // (k 0: no attenuation)
            l->attenuation[light][1] = 0.0f;
            l->attenuation[light][2] = 0.0f;
        }
        l->point |= (uint8_t)(1u << light);
    }
    out->eye = true;
    return true;
}

// colour 0's alpha at each vertex from its world position (the shape's slice, alpha_slice)
// litplan: the slice made once for the draw into a list of the operations its alpha needs, a component at a time
// (each MAC's components read later, a dot product once), its operands' places in one row of floats (the temporaries,
// the inputs the slice reads copied at each vertex, the constants at the draw), each operation slice_alpha's own (its
// products and sums in its order: to the bit), the temporaries read before the slice writes them 0 at each vertex as
// slice_alpha starts them. Its interpreter took ~1300 host cycles a vertex (a30: more than the program's colour 0 run
// natively saved). A slice with an ILU's part stays slice_alpha's (none of Halo's).
enum {
    SL_TEMPS = 13,
    SL_IN = 4 * SL_TEMPS,
    SL_CONST = SL_IN + 4 * D3D8_REGS,
    SL_CONSTS = 16,
    SL_STAGE = SL_CONST + 4 * SL_CONSTS,
    SL_ALPHA = SL_STAGE + 4,
    SL_FLOATS = SL_ALPHA + 1,
    SL_OPS = 8 * D3D8_LIT_SLICE
};
enum { SL_MOV, SL_MUL, SL_ADD, SL_MAD, SL_MIN, SL_MAX, SL_SLT, SL_SGE, SL_DP3, SL_DPH, SL_DP4 };
typedef struct SliceOp {
    uint8_t kind, neg, dsts;           // (neg: bit 0 a's, 1 b's, 2 c's)
    uint16_t a[4], b[4], c[4], dst[5]; // (places in the row; a component-wise one's a[0], b[0], c[0])
} SliceOp;
typedef struct SliceCode {
    uint16_t ops, resets, inputs, reset[4 * SL_TEMPS];
    uint8_t input[D3D8_REGS];
    SliceOp op[SL_OPS];
    float row[SL_FLOATS];
    uint8_t crow[SL_CONSTS], ncrows; // (planmemo2: the constant registers in the row's places, in order)
} SliceCode;

static unsigned slice_kind(unsigned mac) {
    return mac == MAC_MOV   ? SL_MOV
           : mac == MAC_MUL ? SL_MUL
           : mac == MAC_ADD ? SL_ADD
           : mac == MAC_MAD ? SL_MAD
           : mac == MAC_MIN ? SL_MIN
           : mac == MAC_MAX ? SL_MAX
           : mac == MAC_SLT ? SL_SLT
           : mac == MAC_DP3 ? SL_DP3
           : mac == MAC_DPH ? SL_DPH
           : mac == MAC_DP4 ? SL_DP4
                            : SL_SGE; // (slice_alpha's last case)
}

// the operands a component-wise operation reads (bit 0 a, 1 b, 2 c: slice_alpha's ADD is a + c)
static unsigned sl_reads(unsigned kind) {
    return kind == SL_MOV ? 1u : kind == SL_ADD ? 5u : kind == SL_MAD ? 7u : 3u;
}

// operand `which` of instruction in, its component j after the swizzle: its place in the row (0xFFFF: no room)
static uint16_t slice_place(SliceCode *sc, const WlXboxVshInstruction *in, unsigned which, unsigned j, uint8_t *rows,
                            unsigned *nrows, const float (*c)[4], bool *inputs_used) {
    const WlXboxVshOperand *o = &in->operands[which];
    const unsigned comp = o->swizzle[j];
    unsigned k;

    if (o->mux == MUX_TEMPORARY) {
        return o->index < SL_TEMPS ? (uint16_t)(4u * o->index + comp) : 0xFFFFu;
    }
    if (o->mux == MUX_INPUT) {
        if (in->input >= D3D8_REGS) {
            return 0xFFFFu;
        }
        inputs_used[in->input] = true;
        return (uint16_t)(SL_IN + 4u * in->input + comp);
    }
    for (k = 0; k < *nrows && rows[k] != in->constant; k++) {
    }
    if (k == *nrows) {
        if (k == SL_CONSTS) {
            return 0xFFFFu;
        }
        rows[(*nrows)++] = in->constant;
        memcpy(&sc->row[SL_CONST + 4u * k], c[in->constant], 4 * sizeof(float));
    }
    return (uint16_t)(SL_CONST + 4u * k + comp);
}

static bool slice_compile(const WlXboxVshProgram *p, const D3d8LitShape *lit, const float (*c)[4], SliceCode *sc) {
    uint8_t live[SL_TEMPS], needm[D3D8_LIT_SLICE], rows[SL_CONSTS];
    bool inputs_used[D3D8_REGS];
    unsigned n, k, j, w, nrows = 0;
    int i;

    if (lit->slice_n == 0 || lit->slice_n > D3D8_LIT_SLICE) {
        return false;
    }
    memset(live, 0, sizeof live);
    memset(inputs_used, 0, sizeof inputs_used);
    sc->ops = 0;
    sc->resets = 0;
    sc->inputs = 0;
    // (backward: the components of each MAC's result read later, and the temporaries' read before the slice writes)
    for (i = (int)lit->slice_n - 1; i >= 0; i--) {
        const WlXboxVshInstruction *in = &p->instructions[lit->slice[i]];
        const bool out = in->output_mask && in->output_is_register && in->output_address == OUTPUT_D0 &&
                         (in->output_mask & 1u) && !in->output_from_ilu;
        const unsigned kind = slice_kind(in->mac);
        unsigned need, wm = 0;

        if ((lit->slice_part[i] & 2u) || in->temporary >= SL_TEMPS) {
            return false; // (an ILU's part: slice_alpha's)
        }
        if (!(lit->slice_part[i] & 1u)) {
            needm[i] = 0;
            continue;
        }
        for (k = 0; k < 4; k++) {
            wm |= (in->mac_mask & (8u >> k)) ? 1u << k : 0u;
        }
        need = (wm & live[in->temporary]) | (out && i == (int)lit->slice_n - 1 ? 8u : 0u); // (the alpha: m's w)
        needm[i] = (uint8_t)need;
        live[in->temporary] &= (uint8_t)~wm;
        for (w = 0; w < 3 && need != 0; w++) {
            const WlXboxVshOperand *o = &in->operands[w];
            unsigned reads = 0;

            if (kind >= SL_DP3) {
                reads = w == 2 ? 0u : kind == SL_DP4 || (kind == SL_DPH && w == 1) ? 15u : 7u;
            } else if (sl_reads(kind) >> w & 1u) {
                reads = need;
            }
            for (k = 0; k < 4; k++) {
                if ((reads >> k & 1u) && o->mux == MUX_TEMPORARY) {
                    if (o->index >= SL_TEMPS) {
                        return false;
                    }
                    live[o->index] |= (uint8_t)(1u << o->swizzle[k]);
                }
            }
        }
    }
    if (!(needm[lit->slice_n - 1] & 8u)) {
        return false; // (the alpha not the last instruction's MAC's)
    }
    for (n = 0; n < SL_TEMPS; n++) {
        for (k = 0; k < 4; k++) {
            if ((live[n] >> k & 1u) && !(n == p->world.temporary && k < 3)) {
                sc->reset[sc->resets++] = (uint16_t)(4u * n + k);
            }
        }
    }
    // (forward: the operations, each instruction's read before it writes: a staging place where it reads its own)
    for (n = 0; n < lit->slice_n; n++) {
        const WlXboxVshInstruction *in = &p->instructions[lit->slice[n]];
        const unsigned kind = slice_kind(in->mac), need = needm[n];
        const bool last = n + 1u == lit->slice_n;
        bool stage = false;
        unsigned staged = 0;

        if (need == 0) {
            continue;
        }
        for (w = 0; w < 3; w++) {
            stage |= in->operands[w].mux == MUX_TEMPORARY && in->operands[w].index == in->temporary;
        }
        for (k = 0; k < 4; k++) {
            SliceOp *op = &sc->op[sc->ops];

            if (kind >= SL_DP3 ? k != 0 : !(need >> k & 1u)) {
                continue;
            }
            if (sc->ops + 5u > SL_OPS) {
                return false;
            }
            memset(op, 0, sizeof *op);
            op->kind = (uint8_t)kind;
            for (w = 0; w < 3; w++) {
                const unsigned count = kind >= SL_DP3 ? (w == 2 ? 0u : 4u) : (sl_reads(kind) >> w & 1u) ? 1u : 0u;
                uint16_t *to = w == 0 ? op->a : w == 1 ? op->b : op->c;

                op->neg |= in->operands[w].negate ? (uint8_t)(1u << w) : 0u;
                for (j = 0; j < count; j++) {
                    to[j] = slice_place(sc, in, w, kind >= SL_DP3 ? j : k, rows, &nrows, c, inputs_used);
                    if (to[j] == 0xFFFFu) {
                        return false;
                    }
                }
            }
            for (j = 0; j < 4; j++) {
                const bool mine = kind >= SL_DP3 ? (need >> j & 1u) != 0 : j == k;

                if (mine && (in->mac_mask & (8u >> j)) && (need >> j & 1u)) {
                    op->dst[op->dsts++] = stage ? (uint16_t)(SL_STAGE + j) : (uint16_t)(4u * in->temporary + j);
                    staged |= stage ? 1u << j : 0u;
                }
                if (mine && j == 3 && last) {
                    op->dst[op->dsts++] = SL_ALPHA;
                }
            }
            sc->ops++;
        }
        for (j = 0; j < 4; j++) {
            if (staged >> j & 1u) {
                SliceOp *op = &sc->op[sc->ops++];

                memset(op, 0, sizeof *op);
                op->kind = SL_MOV;
                op->a[0] = (uint16_t)(SL_STAGE + j);
                op->dst[op->dsts++] = (uint16_t)(4u * in->temporary + j);
            }
        }
    }
    for (n = 0; n < D3D8_REGS; n++) {
        if (inputs_used[n]) {
            sc->input[sc->inputs++] = (uint8_t)n;
        }
    }
    memcpy(sc->crow, rows, nrows);
    sc->ncrows = (uint8_t)nrows;
    return true;
}

// the slice run an operation at a time over a chunk of SL_CHUNK vertices: each place it writes, and each input
// component it reads, a column of the chunk's; a constant one number. An operand's sign a factor of 1 or -1 (the same
// number as its negation), a constant's every vertex's.
enum { SL_CHUNK = 32, SL_COLS = 64 };
typedef struct SliceRun {
    const float *src[9]; // (a[0..3], b[0..3], c[0]: a column, or a constant's number)
    uint32_t mask[9];    // (~0 a column's, 0 a constant's)
    float sign[3];
    float *dst[5];
    uint8_t kind, dsts;
} SliceRun;

static float g_sl_col[SL_COLS][SL_CHUNK];
static SliceRun g_sl_run[SL_OPS];

// the columns (false: more than SL_COLS), sc's operations as runs; fills[]: the places each chunk fills (resets 0, the
// world position, the inputs) and their columns
static bool slice_columns(SliceCode *sc, const WlXboxVshProgram *p, uint16_t *fill_place, uint8_t *fill_col,
                          unsigned *fills, const float **alpha) {
    uint8_t col_of[SL_FLOATS];
    unsigned n, j, cols = 0;

    memset(col_of, 0xFF, sizeof col_of);
    *fills = 0;
    // (a place's column, made at its first use)
#define SL_COL(place)                                                                                                 \
    (col_of[(place)] != 0xFFu ? col_of[(place)] : cols == SL_COLS ? 0xFFu : (col_of[(place)] = (uint8_t)cols++))
    for (n = 0; n < sc->resets; n++) {
        const uint8_t c = SL_COL(sc->reset[n]);

        if (c == 0xFFu) {
            return false;
        }
        fill_place[*fills] = sc->reset[n];
        fill_col[(*fills)++] = c;
    }
    for (j = 0; j < 3; j++) {
        const uint16_t place = (uint16_t)(4u * p->world.temporary + j);
        const uint8_t c = SL_COL(place);

        if (c == 0xFFu) {
            return false;
        }
        fill_place[*fills] = place;
        fill_col[(*fills)++] = c;
    }
    for (n = 0; n < sc->inputs; n++) {
        for (j = 0; j < 4; j++) {
            const uint16_t place = (uint16_t)(SL_IN + 4u * sc->input[n] + j);
            const uint8_t c = SL_COL(place);

            if (c == 0xFFu) {
                return false;
            }
            fill_place[*fills] = place;
            fill_col[(*fills)++] = c;
        }
    }
    for (n = 0; n < sc->ops; n++) {
        const SliceOp *op = &sc->op[n];
        SliceRun *r = &g_sl_run[n];

        memset(r, 0, sizeof *r);
        r->kind = op->kind;
        for (j = 0; j < 9; j++) {
            const uint16_t place = j < 4 ? op->a[j] : j < 8 ? op->b[j - 4u] : op->c[0];

            if (place >= SL_CONST && place < SL_STAGE) {
                r->src[j] = &sc->row[place];
                r->mask[j] = 0;
            } else {
                const uint8_t c = SL_COL(place);

                if (c == 0xFFu) {
                    return false;
                }
                r->src[j] = g_sl_col[c];
                r->mask[j] = ~0u;
            }
        }
        for (j = 0; j < 3; j++) {
            r->sign[j] = (op->neg >> j & 1u) ? -1.0f : 1.0f;
        }
        for (j = 0; j < op->dsts; j++) {
            const uint8_t c = SL_COL(op->dst[j]);

            if (c == 0xFFu) {
                return false;
            }
            r->dst[r->dsts++] = g_sl_col[c];
        }
    }
#undef SL_COL
    *alpha = col_of[SL_ALPHA] != 0xFFu ? g_sl_col[col_of[SL_ALPHA]] : NULL;
    return *alpha != NULL;
}

// the alpha of vertices [from, from + count): world[i] each one's world position
static __attribute__((noinline)) void slice_chunk(const SliceCode *sc, const WlD3d8Device *dev,
                                                  const uint16_t *fill_place, const uint8_t *fill_col, unsigned fills,
                                                  const float (*world)[3], uint32_t from, uint32_t count) {
    const unsigned wt = 4u * dev->vs->program->world.temporary;
    unsigned n, k;
    uint32_t i;

    for (n = 0; n < fills; n++) {
        const uint16_t place = fill_place[n];
        float *col = g_sl_col[fill_col[n]];

        if (place >= SL_IN && place < SL_CONST) {
            const unsigned reg = (place - SL_IN) / 4u, comp = (place - SL_IN) % 4u;

            for (i = 0; i < count; i++) {
                col[i] = dev->inputs[from + i][reg][comp];
            }
        } else if (place >= wt && place < wt + 3u) {
            for (i = 0; i < count; i++) {
                col[i] = world[i][place - wt];
            }
        } else {
            for (i = 0; i < count; i++) {
                col[i] = 0.0f;
            }
        }
    }
    for (n = 0; n < sc->ops; n++) {
        const SliceRun *r = &g_sl_run[n];
        const float *a = r->src[0], *b = r->src[4], *c = r->src[8], sa = r->sign[0], sb = r->sign[1], sc2 = r->sign[2];
        const uint32_t ma = r->mask[0], mb = r->mask[4], mc = r->mask[8];
        float *d = r->dst[0];

        switch (r->kind) {
        case SL_MOV:
            for (i = 0; i < count; i++) {
                d[i] = sa * a[i & ma];
            }
            break;
        case SL_MUL:
            for (i = 0; i < count; i++) {
                d[i] = (sa * a[i & ma]) * (sb * b[i & mb]);
            }
            break;
        case SL_ADD:
            for (i = 0; i < count; i++) {
                d[i] = (sa * a[i & ma]) + (sc2 * c[i & mc]);
            }
            break;
        case SL_MAD:
            for (i = 0; i < count; i++) {
                d[i] = (sa * a[i & ma]) * (sb * b[i & mb]) + (sc2 * c[i & mc]);
            }
            break;
        case SL_MIN:
            for (i = 0; i < count; i++) {
                const float x = sa * a[i & ma], y = sb * b[i & mb];

                d[i] = x < y ? x : y;
            }
            break;
        case SL_MAX:
            for (i = 0; i < count; i++) {
                const float x = sa * a[i & ma], y = sb * b[i & mb];

                d[i] = x >= y ? x : y;
            }
            break;
        case SL_SLT:
            for (i = 0; i < count; i++) {
                d[i] = sa * a[i & ma] < sb * b[i & mb] ? 1.0f : 0.0f;
            }
            break;
        case SL_SGE:
            for (i = 0; i < count; i++) {
                d[i] = sa * a[i & ma] >= sb * b[i & mb] ? 1.0f : 0.0f;
            }
            break;
        default: {
            const float *a1 = r->src[1], *a2 = r->src[2], *a3 = r->src[3];
            const float *b1 = r->src[5], *b2 = r->src[6], *b3 = r->src[7];
            const uint32_t ma1 = r->mask[1], ma2 = r->mask[2], ma3 = r->mask[3];
            const uint32_t mb1 = r->mask[5], mb2 = r->mask[6], mb3 = r->mask[7];

            for (i = 0; i < count; i++) {
                const float x0 = sa * a[i & ma], x1 = sa * a1[i & ma1], x2 = sa * a2[i & ma2];
                const float y0 = sb * b[i & mb], y1 = sb * b1[i & mb1], y2 = sb * b2[i & mb2];

                d[i] = x0 * y0 + x1 * y1 + x2 * y2 +
                       (r->kind == SL_DP4 ? (sa * a3[i & ma3]) * (sb * b3[i & mb3])
                        : r->kind == SL_DPH ? sb * b3[i & mb3]
                                            : 0.0f);
            }
            break;
        }
        }
        for (k = 1; k < r->dsts; k++) {
            memcpy(r->dst[k], d, count * sizeof(float));
        }
    }
}

// litplan: world_at's for vertices [from, from + count), a blend of one weight's rows x, y and w alone made (the
// others not read), each its sums in world_at's order
static __attribute__((noinline)) void world_chunk(const WlD3d8Device *dev, const float vi[3][3], uint32_t from,
                                                  uint32_t count, float (*out)[3]) {
    static const unsigned sel[3] = {0u, 1u, 3u};
    const WlXboxVshWorldPosition *w = &dev->vs->program->world;
    const float(*c)[4] = (const float(*)[4])dev->constants;
    const D3d8SkinBlend *bl = &dev->blend;
    const unsigned at = dev->vs->shape.blend_weight_at[0];
    const float t0 = c[w->constant[0]][3], t1 = c[w->constant[1]][3], t3 = c[w->constant[3]][3];
    uint32_t i;
    unsigned r, k;

    if (!d3d8_blend_on(dev) && !d3d8_planmemo_old()) {
        // planmemo2: world_at's sums on the palette (no blend: each vertex its key's rows), the key's rows x, y and w
        // read again only where the slot changes, the constants' column read once
        const uint8_t *slot = dev->skin.slot + from;
        float a00 = 0.0f, a01 = 0.0f, a02 = 0.0f, a03 = 0.0f, a10 = 0.0f, a11 = 0.0f, a12 = 0.0f, a13 = 0.0f;
        float a30 = 0.0f, a31 = 0.0f, a32 = 0.0f, a33 = 0.0f;
        const float v00 = vi[0][0], v01 = vi[0][1], v02 = vi[0][2], v10 = vi[1][0], v11 = vi[1][1], v12 = vi[1][2];
        const float v20 = vi[2][0], v21 = vi[2][1], v22 = vi[2][2];
        unsigned last = 0x100u;

        for (i = 0; i < count; i++) {
            const float *p = dev->inputs[from + i][D3D8_VSDE_POSITION];
            const unsigned t = slot[i];
            float b0, b1, b2;

            if (t != last) {
                const float(*kr)[4] = dev->skin.row[t];

                a00 = kr[0][0], a01 = kr[0][1], a02 = kr[0][2], a03 = kr[0][3];
                a10 = kr[1][0], a11 = kr[1][1], a12 = kr[1][2], a13 = kr[1][3];
                a30 = kr[3][0], a31 = kr[3][1], a32 = kr[3][2], a33 = kr[3][3];
                last = t;
            }
            b0 = a00 * p[0] + a01 * p[1] + a02 * p[2] + a03 - t0;
            b1 = a10 * p[0] + a11 * p[1] + a12 * p[2] + a13 - t1;
            b2 = a30 * p[0] + a31 * p[1] + a32 * p[2] + a33 - t3;
            out[i][0] = v00 * b0 + v01 * b1 + v02 * b2;
            out[i][1] = v10 * b0 + v11 * b1 + v12 * b2;
            out[i][2] = v20 * b0 + v21 * b1 + v22 * b2;
        }
        return;
    }
    if (!d3d8_blend_on(dev) || bl->weights != 1u) {
        for (i = 0; i < count; i++) {
            world_at(dev, vi, dev->skin.slot[from + i], from + i, out[i]);
        }
        return;
    }
    for (i = 0; i < count; i++) {
        const float *in = (const float *)(const void *)dev->inputs[from + i]; // (the vertex's registers)
        const float p0 = in[4u * D3D8_VSDE_POSITION], p1 = in[4u * D3D8_VSDE_POSITION + 1u];
        const float p2 = in[4u * D3D8_VSDE_POSITION + 2u], x = in[at];
        const unsigned t = dev->skin.slot[from + i];
        float e[3][4], b[3];

        for (r = 0; r < 3; r++) {
            for (k = 0; k < 4; k++) {
                e[r][k] = bl->rows0[t][sel[r]][k] + x * bl->rowsd[t][0][sel[r]][k];
            }
        }
        b[0] = e[0][0] * p0 + e[0][1] * p1 + e[0][2] * p2 + e[0][3] - t0;
        b[1] = e[1][0] * p0 + e[1][1] * p1 + e[1][2] * p2 + e[1][3] - t1;
        b[2] = e[2][0] * p0 + e[2][1] * p1 + e[2][2] * p2 + e[2][3] - t3;
        for (r = 0; r < 3; r++) {
            out[i][r] = vi[r][0] * b[0] + vi[r][1] * b[1] + vi[r][2] * b[2];
        }
    }
}

// ---- slice: the alpha slice run over its values ------------------------------------------------------
// slice_compile's operations (places in a row) made once for the program into operations on values (sl2_build): each
// place's value a column of the chunk's vertices or a number the same at every vertex (a constant's component, a reset
// temporary's 0, or an operation of numbers alone: made once a draw, sl2_constants). A move, a staged write and a
// second destination copy nothing (the place takes the value); an operand's sign is folded into a number (x (-k) is
// -(x k) to the bit, as k - x is (-x) + k: round to nearest is symmetric) or into the operation (a - b, -(a b),
// -(a + b)); a dot product of columns with numbers one loop. Every result is the number slice_chunk makes (its
// products and sums in its order; a NaN's payload alone may differ, and byte01 makes every NaN 0). The world position
// is written into its columns, an input's components alone that the slice reads copied, a column reused after its
// value's last read (sl2_build's allocation), 64 vertices a chunk. On the console the columns' products and sums are
// paired singles' (ps_mul, ps_add, ps_sub: fmuls' and fadds' roundings, two vertices at a time; d3d8_slice_check
// compares them with C), the comparisons C's. The switch d3d8sliceold: slice_columns' runs and slice_chunk, as before.
static bool g_slice_old;

void wl_d3d8_set_slice_old(bool on) {
    if (on && !g_slice_old) {
        WL_LOG_I(D3D8_TAG, "alpha slices run as before (d3d8sliceold)");
    }
    g_slice_old = on;
}

enum { S2_CHUNK = 64, S2_COLS = 40, S2_VCOLS = 0x7F, S2_KS = 0x7F, S2_OPS = 160, S2_KOPS = 160, S2_K = 0x80u, S2_NONE = 0xFFu };
// the kernels over columns (d the result's; a[] columns, k[] numbers)
enum {
    S2_NEG,   // -a0
    S2_MUL,   // a0 a1
    S2_NMUL,  // -(a0 a1)
    S2_MULK,  // a0 k0
    S2_ADD,   // a0 + a1
    S2_SUB,   // a0 - a1
    S2_NADD,  // -(a0 + a1)
    S2_ADDK,  // a0 + k0
    S2_RSUBK, // k0 - a0
    S2_MADK,  // a0 k0 + a1
    S2_MSUBK, // a0 k0 - a1
    S2_MADKK, // a0 k0 + k1
    S2_DP3K,  // ((a0 k0 + a1 k1) + a2 k2) + k3
    S2_DP4K,  // ((a0 k0 + a1 k1) + a2 k2) + a3 k3
    S2_CMP,   // f: 0 min, 1 max, 2 slt, 3 sge of x and y; shape (f >> 2): 0 a0 a1, 1 a0 k0, 2 k0 a0
    S2_KINDS
};
static const uint8_t g_s2_reads[S2_KINDS] = {1, 2, 2, 1, 2, 2, 2, 1, 1, 2, 2, 1, 3, 4, 2}; // (S2_CMP's: by its shape)
// the numbers' operations, once a draw (d, a, b numbers)
enum { S2K_LOAD, S2K_ZERO, S2K_NEG, S2K_MUL, S2K_ADD, S2K_CMP }; // (LOAD: c[crow[a]][b]; CMP: b's comparison f in d's op)

typedef struct S2Op {
    uint8_t k, d, f;
    uint8_t a[4], kk[4];
} S2Op;
typedef struct S2Kop {
    uint8_t k, d, a, b, f;
} S2Kop;
typedef struct S2Code {
    uint16_t ops, kops;
    uint8_t fills, wcol[3], alpha; // (alpha: a column, or S2_K | a number; wcol: S2_NONE where not read)
    uint8_t fill_col[4 * D3D8_REGS], fill_reg[4 * D3D8_REGS], fill_comp[4 * D3D8_REGS];
    S2Op op[S2_OPS];
    S2Kop kop[S2_KOPS];
} S2Code;

static float g_s2_col[S2_COLS + 1][S2_CHUNK] __attribute__((aligned(32))); // (the last: a world component not read)
static float g_s2_k[S2_KS][2] __attribute__((aligned(8)));                // (each number twice: a paired single's)

// the build's state: each place's value (a virtual column, S2_K | a number, S2_NONE: none yet)
typedef struct S2Build {
    S2Code *s;
    unsigned wt, vcols, ks;
    uint8_t val[SL_FLOATS], cnum[4 * SL_CONSTS], zero;
    uint8_t vfill[S2_VCOLS]; // (a virtual column's fill: 1 + its index, 0x40 + j the world's j, 0 an operation's)
    bool ok;
} S2Build;

static uint8_t s2_num(S2Build *b, unsigned k, unsigned a, unsigned bb, unsigned f) {
    S2Kop *o;

    if (b->ks == S2_KS || b->s->kops == S2_KOPS) {
        b->ok = false;
        return S2_K;
    }
    o = &b->s->kop[b->s->kops++];
    o->k = (uint8_t)k, o->d = (uint8_t)b->ks, o->a = (uint8_t)a, o->b = (uint8_t)bb, o->f = (uint8_t)f;
    return (uint8_t)(S2_K | b->ks++);
}

static uint8_t s2_vcol(S2Build *b) {
    if (b->vcols == S2_VCOLS) {
        b->ok = false;
        return 0;
    }
    b->vfill[b->vcols] = 0;
    return (uint8_t)b->vcols++;
}

static S2Op *s2_op(S2Build *b, unsigned kind, uint8_t *d) {
    S2Op *o;

    if (b->s->ops == S2_OPS || !b->ok) {
        b->ok = false;
        return NULL;
    }
    o = &b->s->op[b->s->ops++];
    memset(o, 0, sizeof *o);
    o->k = (uint8_t)kind;
    o->d = *d = s2_vcol(b);
    return b->ok ? o : NULL;
}

// a place's value as the slice reads it
static uint8_t s2_get(S2Build *b, unsigned place) {
    if (place >= SL_CONST && place < SL_STAGE) {
        const unsigned at = place - SL_CONST;

        if (b->cnum[at] == S2_NONE) {
            b->cnum[at] = s2_num(b, S2K_LOAD, at / 4u, at % 4u, 0);
        }
        return b->cnum[at];
    }
    if (place >= SL_FLOATS) {
        b->ok = false;
        return S2_K;
    }
    if (b->val[place] == S2_NONE) {
        if (place >= SL_IN && place < SL_CONST) {
            const uint8_t v = s2_vcol(b);

            b->vfill[v] = (uint8_t)(1u + b->s->fills);
            b->s->fill_reg[b->s->fills] = (uint8_t)((place - SL_IN) / 4u);
            b->s->fill_comp[b->s->fills++] = (uint8_t)((place - SL_IN) % 4u);
            b->val[place] = v;
        } else if (place >= b->wt && place < b->wt + 3u) {
            const uint8_t v = s2_vcol(b);

            b->vfill[v] = (uint8_t)(0x40u + place - b->wt);
            b->val[place] = v;
        } else if (place < SL_IN) {
            b->val[place] = b->zero; // (a temporary read before the slice writes it: slice_compile's reset)
        } else {
            b->ok = false; // (a staged place or the alpha read before written)
            return S2_K;
        }
    }
    return b->val[place];
}

// (-x) of a number x, or x
static uint8_t s2_kneg(S2Build *b, uint8_t x, bool n) {
    return n ? s2_num(b, S2K_NEG, x & 0x7Fu, 0, 0) : x;
}

// (nx ? -x : x) (ny ? -y : y)
static uint8_t s2_mul(S2Build *b, uint8_t x, bool nx, uint8_t y, bool ny) {
    uint8_t d = S2_K;
    S2Op *o;

    if ((x & S2_K) && (y & S2_K)) {
        return s2_num(b, S2K_MUL, s2_kneg(b, x, nx) & 0x7Fu, s2_kneg(b, y, ny) & 0x7Fu, 0);
    }
    if (x & S2_K) {
        const uint8_t t = x;
        const bool tn = nx;

        x = y, nx = ny, y = t, ny = tn; // (x y is y x to the bit)
    }
    if (y & S2_K) {
        const uint8_t k = s2_kneg(b, y, nx != ny);

        if ((o = s2_op(b, S2_MULK, &d)) != NULL) {
            o->a[0] = x, o->kk[0] = k & 0x7Fu;
        }
        return d;
    }
    if ((o = s2_op(b, nx != ny ? S2_NMUL : S2_MUL, &d)) != NULL) {
        o->a[0] = x, o->a[1] = y;
    }
    return d;
}

// (nx ? -x : x) + (ny ? -y : y)
static uint8_t s2_add(S2Build *b, uint8_t x, bool nx, uint8_t y, bool ny) {
    uint8_t d = S2_K;
    S2Op *o;

    if ((x & S2_K) && (y & S2_K)) {
        return s2_num(b, S2K_ADD, s2_kneg(b, x, nx) & 0x7Fu, s2_kneg(b, y, ny) & 0x7Fu, 0);
    }
    if (x & S2_K) {
        const uint8_t t = x;
        const bool tn = nx;

        x = y, nx = ny, y = t, ny = tn; // (x + y is y + x)
    }
    if (y & S2_K) {
        const uint8_t k = s2_kneg(b, y, ny);

        if ((o = s2_op(b, nx ? S2_RSUBK : S2_ADDK, &d)) != NULL) { // (-x + k is k - x)
            o->a[0] = x, o->kk[0] = k & 0x7Fu;
        }
        return d;
    }
    if (nx && !ny) {
        const uint8_t t = x;

        x = y, y = t, nx = false, ny = true; // (-x + y is y - x)
    }
    if ((o = s2_op(b, nx ? S2_NADD : ny ? S2_SUB : S2_ADD, &d)) != NULL) {
        o->a[0] = x, o->a[1] = y;
    }
    return d;
}

// a column's value with its sign: -x a column of its own
static uint8_t s2_plain(S2Build *b, uint8_t x, bool n) {
    uint8_t d = S2_K;
    S2Op *o;

    if (!n) {
        return x;
    }
    if (x & S2_K) {
        return s2_kneg(b, x, true);
    }
    if ((o = s2_op(b, S2_NEG, &d)) != NULL) {
        o->a[0] = x;
    }
    return d;
}

// op's operand `which`'s component j: its value, and its sign in *n
static uint8_t s2_operand(S2Build *b, const SliceOp *op, unsigned which, unsigned j, bool *n) {
    const uint16_t *places = which == 0 ? op->a : which == 1 ? op->b : op->c;

    *n = (op->neg >> which & 1u) != 0;
    return s2_get(b, places[j]);
}

// one of slice_compile's operations: its result's value
static uint8_t s2_one(S2Build *b, const SliceOp *op) {
    uint8_t x, y, z, d = S2_K;
    bool nx = false, ny = false, nz = false;
    S2Op *o;
    unsigned j;

    switch (op->kind) {
    case SL_MOV:
        x = s2_operand(b, op, 0, 0, &nx);
        return s2_plain(b, x, nx);
    case SL_MUL:
        x = s2_operand(b, op, 0, 0, &nx), y = s2_operand(b, op, 1, 0, &ny);
        return s2_mul(b, x, nx, y, ny);
    case SL_ADD:
        x = s2_operand(b, op, 0, 0, &nx), y = s2_operand(b, op, 2, 0, &ny);
        return s2_add(b, x, nx, y, ny);
    case SL_MAD:
        x = s2_operand(b, op, 0, 0, &nx), y = s2_operand(b, op, 1, 0, &ny), z = s2_operand(b, op, 2, 0, &nz);
        if (((x & S2_K) != 0) != ((y & S2_K) != 0)) {
            const uint8_t col = (x & S2_K) ? y : x, num = (x & S2_K) ? x : y;
            const uint8_t k = s2_kneg(b, num, nx != ny);

            // (x y + z with one of x and y a number: one loop)
            if (z & S2_K) {
                const uint8_t kz = s2_kneg(b, z, nz);

                if ((o = s2_op(b, S2_MADKK, &d)) != NULL) {
                    o->a[0] = col, o->kk[0] = k & 0x7Fu, o->kk[1] = kz & 0x7Fu;
                }
            } else if ((o = s2_op(b, nz ? S2_MSUBK : S2_MADK, &d)) != NULL) {
                o->a[0] = col, o->a[1] = z, o->kk[0] = k & 0x7Fu;
            }
            return d;
        }
        return s2_add(b, s2_mul(b, x, nx, y, ny), false, z, nz);
    case SL_MIN:
    case SL_MAX:
    case SL_SLT:
    case SL_SGE: {
        const unsigned f = op->kind == SL_MIN ? 0u : op->kind == SL_MAX ? 1u : op->kind == SL_SLT ? 2u : 3u;

        x = s2_operand(b, op, 0, 0, &nx), y = s2_operand(b, op, 1, 0, &ny);
        x = s2_plain(b, x, nx), y = s2_plain(b, y, ny);
        if ((x & S2_K) && (y & S2_K)) {
            return s2_num(b, S2K_CMP, x & 0x7Fu, y & 0x7Fu, f);
        }
        if ((o = s2_op(b, S2_CMP, &d)) == NULL) {
            return d;
        }
        if (x & S2_K) {
            o->f = (uint8_t)(f | 2u << 2), o->a[0] = y, o->kk[0] = x & 0x7Fu;
        } else if (y & S2_K) {
            o->f = (uint8_t)(f | 1u << 2), o->a[0] = x, o->kk[0] = y & 0x7Fu;
        } else {
            o->f = (uint8_t)f, o->a[0] = x, o->a[1] = y;
        }
        return d;
    }
    default: { // (SL_DP3, SL_DPH, SL_DP4: x0 y0 + x1 y1 + x2 y2 + the fourth term)
        const unsigned n = op->kind == SL_DP4 ? 4u : 3u;
        uint8_t xs[4], ys[4];
        bool cols = true, nums = true;

        for (j = 0; j < 4; j++) {
            xs[j] = j < n ? s2_operand(b, op, 0, j, &nx) : b->zero;
            ys[j] = j < n || op->kind == SL_DPH ? s2_operand(b, op, 1, j, &ny) : b->zero;
        }
        for (j = 0; j < n; j++) {
            cols = cols && !(xs[j] & S2_K);
            nums = nums && (ys[j] & S2_K);
        }
        if (op->kind == SL_DPH) {
            nums = nums && (ys[3] & S2_K);
        }
        if (!(cols && nums) && op->kind != SL_DPH) {
            // (x y is y x: the numbers' operand second)
            bool c2 = true, n2 = true;

            for (j = 0; j < n; j++) {
                c2 = c2 && !(ys[j] & S2_K);
                n2 = n2 && (xs[j] & S2_K);
            }
            if (c2 && n2) {
                for (j = 0; j < 4; j++) {
                    const uint8_t t = xs[j];

                    xs[j] = ys[j], ys[j] = t;
                }
                cols = nums = true;
            }
        }
        if (cols && nums) {
            if ((o = s2_op(b, n == 4u ? S2_DP4K : S2_DP3K, &d)) == NULL) {
                return d;
            }
            for (j = 0; j < n; j++) {
                o->a[j] = xs[j], o->kk[j] = s2_kneg(b, ys[j], nx != ny) & 0x7Fu;
            }
            if (n == 3u) {
                o->kk[3] = (op->kind == SL_DPH ? s2_kneg(b, ys[3], ny) : b->zero) & 0x7Fu;
            }
            return d;
        }
        // (each product, then the sums in slice_chunk's order)
        d = s2_add(b, s2_mul(b, xs[0], nx, ys[0], ny), false, s2_mul(b, xs[1], nx, ys[1], ny), false);
        d = s2_add(b, d, false, s2_mul(b, xs[2], nx, ys[2], ny), false);
        if (op->kind == SL_DP4) {
            return s2_add(b, d, false, s2_mul(b, xs[3], nx, ys[3], ny), false);
        }
        return s2_add(b, d, false, op->kind == SL_DPH ? ys[3] : b->zero, op->kind == SL_DPH && ny);
    }
    }
}

// sc's operations as s's (false: more than its room: slice_chunk's then)
static bool sl2_build(const SliceCode *sc, const WlXboxVshProgram *p, S2Code *s) {
    S2Build b;
    uint8_t last[S2_VCOLS], pcol[S2_VCOLS], used[S2_COLS], need[S2_VCOLS];
    unsigned n, j, k, ops = 0, fills = 0;

    memset(&b, 0, sizeof b);
    memset(s, 0, sizeof *s);
    b.s = s;
    b.ok = true;
    b.wt = 4u * p->world.temporary;
    memset(b.val, S2_NONE, sizeof b.val);
    memset(b.cnum, S2_NONE, sizeof b.cnum);
    b.zero = s2_num(&b, S2K_ZERO, 0, 0, 0);
    for (n = 0; n < sc->ops && b.ok; n++) {
        const SliceOp *op = &sc->op[n];
        const uint8_t v = s2_one(&b, op);

        for (j = 0; j < op->dsts && b.ok; j++) {
            if (op->dst[j] >= SL_FLOATS) {
                b.ok = false;
                break;
            }
            b.val[op->dst[j]] = v;
        }
    }
    if (!b.ok || b.val[SL_ALPHA] == S2_NONE) {
        return false;
    }
    s->alpha = b.val[SL_ALPHA];
    // (the operations the alpha reads, backward; then each value's last read)
    memset(need, 0, sizeof need);
    memset(last, 0, sizeof last);
    if (!(s->alpha & S2_K)) {
        need[s->alpha] = 1;
    }
    for (n = s->ops; n-- > 0;) {
        const S2Op *o = &s->op[n];
        const unsigned reads = o->k == S2_CMP ? ((o->f >> 2) == 0 ? 2u : 1u) : g_s2_reads[o->k];

        if (!need[o->d]) {
            continue;
        }
        for (j = 0; j < reads; j++) {
            need[o->a[j]] = 1;
        }
    }
    for (n = 0; n < s->ops; n++) {
        S2Op *o = &s->op[n];
        const unsigned reads = o->k == S2_CMP ? ((o->f >> 2) == 0 ? 2u : 1u) : g_s2_reads[o->k];

        if (!need[o->d]) {
            continue;
        }
        for (j = 0; j < reads; j++) {
            last[o->a[j]] = (uint8_t)(ops + 1u); // (1 + the kept operation's number)
        }
        s->op[ops++] = *o;
    }
    s->ops = (uint16_t)ops;
    // (the columns: the fills' first, each live to the end... (a fill's column free after its last read too))
    memset(used, 0, sizeof used);
    memset(pcol, S2_NONE, sizeof pcol);
    s->wcol[0] = s->wcol[1] = s->wcol[2] = S2_NONE;
    for (k = 0; k < b.vcols; k++) {
        unsigned c;

        if (b.vfill[k] == 0 || !need[k]) {
            continue;
        }
        for (c = 0; c < S2_COLS && used[c]; c++) {
        }
        if (c == S2_COLS) {
            return false;
        }
        used[c] = 1;
        pcol[k] = (uint8_t)c;
        if (b.vfill[k] >= 0x40u) {
            s->wcol[b.vfill[k] - 0x40u] = (uint8_t)c;
        } else {
            const unsigned f = b.vfill[k] - 1u;

            s->fill_col[fills] = (uint8_t)c;
            s->fill_reg[fills] = s->fill_reg[f];
            s->fill_comp[fills++] = s->fill_comp[f];
        }
    }
    s->fills = (uint8_t)fills;
    for (n = 0; n < s->ops; n++) {
        S2Op *o = &s->op[n];
        const unsigned reads = o->k == S2_CMP ? ((o->f >> 2) == 0 ? 2u : 1u) : g_s2_reads[o->k];
        unsigned c;

        for (j = 0; j < reads; j++) {
            const uint8_t v = o->a[j];

            o->a[j] = pcol[v];
            if (last[v] == n + 1u && v != s->alpha) {
                used[pcol[v]] = 0; // (read last here: the result may take it)
            }
        }
        for (c = 0; c < S2_COLS && used[c]; c++) {
        }
        if (c == S2_COLS) {
            return false;
        }
        used[c] = 1;
        pcol[o->d] = (uint8_t)c;
        o->d = (uint8_t)c;
    }
    if (!(s->alpha & S2_K)) {
        s->alpha = pcol[s->alpha];
    }
    return s->alpha != S2_NONE;
}

// the numbers of s for the draw's constants c (sc's constant rows)
static void sl2_constants(const S2Code *s, const SliceCode *sc, const float (*c)[4]) {
    unsigned n;

    for (n = 0; n < s->kops; n++) {
        const S2Kop *o = &s->kop[n];
        const float x = g_s2_k[o->a][0], y = g_s2_k[o->b][0];
        float v;

        switch (o->k) {
        case S2K_LOAD:
            v = c[sc->crow[o->a]][o->b];
            break;
        case S2K_ZERO:
            v = 0.0f;
            break;
        case S2K_NEG:
            v = -x;
            break;
        case S2K_MUL:
            v = x * y;
            break;
        case S2K_ADD:
            v = x + y;
            break;
        default:
            v = o->f == 0 ? (x < y ? x : y) : o->f == 1 ? (x >= y ? x : y) : o->f == 2 ? (x < y ? 1.0f : 0.0f)
                                                                                        : (x >= y ? 1.0f : 0.0f);
            break;
        }
        g_s2_k[o->d][0] = g_s2_k[o->d][1] = v;
    }
}

#if defined(__wii__)
#define S2_PAIRED 1
// a kernel but sge over n2 pairs of the columns (two vertices at a time): the products and sums by ps_mul, ps_add and
// ps_sub, as fmuls and fadds round them; the pointers one pair before the columns (the update forms). A comparison by
// ps_sel of t = x - y (t >= 0 exactly where x >= y with the FPSCR's IEEE policy, wl/platform hwcount.h: gradual
// underflow, x - y 0 only where x is y; a NaN fails): max x y = t >= 0 ? x : y, as C's (a NaN, or inf - inf: y);
// min and slt take t's select then y (0) where |t| is a NaN (x or y a NaN, or both the same infinity: C's y and 0).
// sge stays C's (inf >= inf is 1, but t a NaN).
static const float g_s2_01[4] __attribute__((aligned(8))) = {0.0f, 0.0f, 1.0f, 1.0f};
#define S2_BEFORE(c) ((float *)((uintptr_t)g_s2_col[(c)] - 8u))
static void s2_paired(const S2Op *o, uint32_t n2) {
    float *d = S2_BEFORE(o->d);
    const float *a0 = S2_BEFORE(o->a[0]), *a1 = S2_BEFORE(o->a[1]), *a2 = S2_BEFORE(o->a[2]);
    const float *a3 = S2_BEFORE(o->a[3]);
    const float *k0 = g_s2_k[o->kk[0]], *k1 = g_s2_k[o->kk[1]], *k2 = g_s2_k[o->kk[2]], *k3 = g_s2_k[o->kk[3]];

    if (o->k == S2_CMP) {
        k1 = &g_s2_01[0], k2 = &g_s2_01[2]; // (slt's 0 and 1)
    }

#define S2_LOOP(pre, body)                                                                                             \
    __asm__ volatile(pre "mtctr %[n]\n1:\n\t" body "bdnz 1b"                                                        \
                     : [d] "+b"(d), [a0] "+b"(a0), [a1] "+b"(a1), [a2] "+b"(a2), [a3] "+b"(a3)                   \
                     : [n] "r"(n2), [k0] "b"(k0), [k1] "b"(k1), [k2] "b"(k2), [k3] "b"(k3)                       \
                     : "fr0", "fr1", "fr2", "fr3", "fr4", "fr5", "fr6", "fr7", "fr8", "ctr", "memory")
    switch (o->k) {
    case S2_NEG:
        S2_LOOP("", "psq_lu 1, 8(%[a0]), 0, 0\n\tps_neg 1, 1\n\tpsq_stu 1, 8(%[d]), 0, 0\n\t");
        break;
    case S2_MUL:
        S2_LOOP("", "psq_lu 1, 8(%[a0]), 0, 0\n\tpsq_lu 2, 8(%[a1]), 0, 0\n\tps_mul 1, 1, 2\n\t"
                "psq_stu 1, 8(%[d]), 0, 0\n\t");
        break;
    case S2_NMUL:
        S2_LOOP("", "psq_lu 1, 8(%[a0]), 0, 0\n\tpsq_lu 2, 8(%[a1]), 0, 0\n\tps_mul 1, 1, 2\n\tps_neg 1, 1\n\t"
                "psq_stu 1, 8(%[d]), 0, 0\n\t");
        break;
    case S2_MULK:
        S2_LOOP("psq_l 3, 0(%[k0]), 0, 0\n\t",
                "psq_lu 1, 8(%[a0]), 0, 0\n\tps_mul 1, 1, 3\n\tpsq_stu 1, 8(%[d]), 0, 0\n\t");
        break;
    case S2_ADD:
        S2_LOOP("", "psq_lu 1, 8(%[a0]), 0, 0\n\tpsq_lu 2, 8(%[a1]), 0, 0\n\tps_add 1, 1, 2\n\t"
                "psq_stu 1, 8(%[d]), 0, 0\n\t");
        break;
    case S2_SUB:
        S2_LOOP("", "psq_lu 1, 8(%[a0]), 0, 0\n\tpsq_lu 2, 8(%[a1]), 0, 0\n\tps_sub 1, 1, 2\n\t"
                "psq_stu 1, 8(%[d]), 0, 0\n\t");
        break;
    case S2_NADD:
        S2_LOOP("", "psq_lu 1, 8(%[a0]), 0, 0\n\tpsq_lu 2, 8(%[a1]), 0, 0\n\tps_add 1, 1, 2\n\tps_neg 1, 1\n\t"
                "psq_stu 1, 8(%[d]), 0, 0\n\t");
        break;
    case S2_ADDK:
        S2_LOOP("psq_l 3, 0(%[k0]), 0, 0\n\t",
                "psq_lu 1, 8(%[a0]), 0, 0\n\tps_add 1, 1, 3\n\tpsq_stu 1, 8(%[d]), 0, 0\n\t");
        break;
    case S2_RSUBK:
        S2_LOOP("psq_l 3, 0(%[k0]), 0, 0\n\t",
                "psq_lu 1, 8(%[a0]), 0, 0\n\tps_sub 1, 3, 1\n\tpsq_stu 1, 8(%[d]), 0, 0\n\t");
        break;
    case S2_MADK:
        S2_LOOP("psq_l 3, 0(%[k0]), 0, 0\n\t",
                "psq_lu 1, 8(%[a0]), 0, 0\n\tpsq_lu 2, 8(%[a1]), 0, 0\n\tps_mul 1, 1, 3\n\tps_add 1, 1, 2\n\t"
                "psq_stu 1, 8(%[d]), 0, 0\n\t");
        break;
    case S2_MSUBK:
        S2_LOOP("psq_l 3, 0(%[k0]), 0, 0\n\t",
                "psq_lu 1, 8(%[a0]), 0, 0\n\tpsq_lu 2, 8(%[a1]), 0, 0\n\tps_mul 1, 1, 3\n\tps_sub 1, 1, 2\n\t"
                "psq_stu 1, 8(%[d]), 0, 0\n\t");
        break;
    case S2_MADKK:
        S2_LOOP("psq_l 3, 0(%[k0]), 0, 0\n\tpsq_l 4, 0(%[k1]), 0, 0\n\t",
                "psq_lu 1, 8(%[a0]), 0, 0\n\tps_mul 1, 1, 3\n\tps_add 1, 1, 4\n\tpsq_stu 1, 8(%[d]), 0, 0\n\t");
        break;
    case S2_DP3K:
        S2_LOOP("psq_l 4, 0(%[k0]), 0, 0\n\tpsq_l 5, 0(%[k1]), 0, 0\n\tpsq_l 6, 0(%[k2]), 0, 0\n\t"
                "psq_l 7, 0(%[k3]), 0, 0\n\t",
                "psq_lu 1, 8(%[a0]), 0, 0\n\tpsq_lu 2, 8(%[a1]), 0, 0\n\tpsq_lu 3, 8(%[a2]), 0, 0\n\t"
                "ps_mul 1, 1, 4\n\tps_mul 2, 2, 5\n\tps_mul 3, 3, 6\n\tps_add 1, 1, 2\n\tps_add 1, 1, 3\n\t"
                "ps_add 1, 1, 7\n\tpsq_stu 1, 8(%[d]), 0, 0\n\t");
        break;
    default: // (S2_DP4K)
        S2_LOOP("psq_l 4, 0(%[k0]), 0, 0\n\tpsq_l 5, 0(%[k1]), 0, 0\n\tpsq_l 6, 0(%[k2]), 0, 0\n\t"
                "psq_l 7, 0(%[k3]), 0, 0\n\t",
                "psq_lu 1, 8(%[a0]), 0, 0\n\tpsq_lu 2, 8(%[a1]), 0, 0\n\tpsq_lu 3, 8(%[a2]), 0, 0\n\t"
                "psq_lu 8, 8(%[a3]), 0, 0\n\t"
                "ps_mul 1, 1, 4\n\tps_mul 2, 2, 5\n\tps_mul 3, 3, 6\n\tps_mul 8, 8, 7\n\tps_add 1, 1, 2\n\t"
                "ps_add 1, 1, 3\n\tps_add 1, 1, 8\n\tpsq_stu 1, 8(%[d]), 0, 0\n\t");
        break;
    case S2_CMP: {
        // (x in f1, y in f2: the shape's loads; a number's pair loaded once)
#define S2_MAX "ps_sub 3, 1, 2\n\tps_sel 3, 3, 1, 2\n\tpsq_stu 3, 8(%[d]), 0, 0\n\t"
#define S2_MIN "ps_sub 3, 1, 2\n\tps_sel 4, 3, 2, 1\n\tps_abs 3, 3\n\tps_sel 4, 3, 4, 2\n\tpsq_stu 4, 8(%[d]), 0, 0\n\t"
#define S2_SLT "ps_sub 3, 1, 2\n\tps_sel 4, 3, 6, 7\n\tps_abs 3, 3\n\tps_sel 4, 3, 4, 6\n\tpsq_stu 4, 8(%[d]), 0, 0\n\t"
#define S2_01 "psq_l 6, 0(%[k1]), 0, 0\n\tpsq_l 7, 0(%[k2]), 0, 0\n\t"
#define S2_XY "psq_lu 1, 8(%[a0]), 0, 0\n\tpsq_lu 2, 8(%[a1]), 0, 0\n\t"
#define S2_XK "psq_lu 1, 8(%[a0]), 0, 0\n\t"
#define S2_KY "psq_lu 2, 8(%[a0]), 0, 0\n\t"
        switch (o->f) {
        case 0: // (min x y)
            S2_LOOP("", S2_XY S2_MIN);
            break;
        case 1:
            S2_LOOP("", S2_XY S2_MAX);
            break;
        case 2:
            S2_LOOP(S2_01, S2_XY S2_SLT);
            break;
        case 4: // (min x k)
            S2_LOOP("psq_l 2, 0(%[k0]), 0, 0\n\t", S2_XK S2_MIN);
            break;
        case 5:
            S2_LOOP("psq_l 2, 0(%[k0]), 0, 0\n\t", S2_XK S2_MAX);
            break;
        case 6:
            S2_LOOP("psq_l 2, 0(%[k0]), 0, 0\n\t" S2_01, S2_XK S2_SLT);
            break;
        case 8: // (min k y)
            S2_LOOP("psq_l 1, 0(%[k0]), 0, 0\n\t", S2_KY S2_MIN);
            break;
        case 9:
            S2_LOOP("psq_l 1, 0(%[k0]), 0, 0\n\t", S2_KY S2_MAX);
            break;
        default: // (10: slt k y)
            S2_LOOP("psq_l 1, 0(%[k0]), 0, 0\n\t" S2_01, S2_KY S2_SLT);
            break;
        }
#undef S2_MAX
#undef S2_MIN
#undef S2_SLT
#undef S2_01
#undef S2_XY
#undef S2_XK
#undef S2_KY
        break;
    }
    }
#undef S2_LOOP
}
#undef S2_BEFORE
#else
#define S2_PAIRED 0
#endif

// one kernel over the chunk's count vertices, by C
static void s2_kernel(const S2Op *o, uint32_t count) {
    float *d = g_s2_col[o->d];
    const float *a0 = g_s2_col[o->a[0]], *a1 = g_s2_col[o->a[1]], *a2 = g_s2_col[o->a[2]], *a3 = g_s2_col[o->a[3]];
    const float k0 = g_s2_k[o->kk[0]][0], k1 = g_s2_k[o->kk[1]][0], k2 = g_s2_k[o->kk[2]][0], k3 = g_s2_k[o->kk[3]][0];
    uint32_t i;

    switch (o->k) {
    case S2_NEG:
        for (i = 0; i < count; i++) {
            d[i] = -a0[i];
        }
        break;
    case S2_MUL:
        for (i = 0; i < count; i++) {
            d[i] = a0[i] * a1[i];
        }
        break;
    case S2_NMUL:
        for (i = 0; i < count; i++) {
            d[i] = -(a0[i] * a1[i]);
        }
        break;
    case S2_MULK:
        for (i = 0; i < count; i++) {
            d[i] = a0[i] * k0;
        }
        break;
    case S2_ADD:
        for (i = 0; i < count; i++) {
            d[i] = a0[i] + a1[i];
        }
        break;
    case S2_SUB:
        for (i = 0; i < count; i++) {
            d[i] = a0[i] - a1[i];
        }
        break;
    case S2_NADD:
        for (i = 0; i < count; i++) {
            d[i] = -(a0[i] + a1[i]);
        }
        break;
    case S2_ADDK:
        for (i = 0; i < count; i++) {
            d[i] = a0[i] + k0;
        }
        break;
    case S2_RSUBK:
        for (i = 0; i < count; i++) {
            d[i] = k0 - a0[i];
        }
        break;
    case S2_MADK:
        for (i = 0; i < count; i++) {
            d[i] = a0[i] * k0 + a1[i];
        }
        break;
    case S2_MSUBK:
        for (i = 0; i < count; i++) {
            d[i] = a0[i] * k0 - a1[i];
        }
        break;
    case S2_MADKK:
        for (i = 0; i < count; i++) {
            d[i] = a0[i] * k0 + k1;
        }
        break;
    case S2_DP3K:
        for (i = 0; i < count; i++) {
            d[i] = a0[i] * k0 + a1[i] * k1 + a2[i] * k2 + k3;
        }
        break;
    case S2_DP4K:
        for (i = 0; i < count; i++) {
            d[i] = a0[i] * k0 + a1[i] * k1 + a2[i] * k2 + a3[i] * k3;
        }
        break;
    default: // (S2_CMP: x and y by its shape, a loop each)
#define S2_CMPS(x, y)                                                                                                  \
    switch (o->f & 3u) {                                                                                               \
    case 0:                                                                                                            \
        for (i = 0; i < count; i++) {                                                                                  \
            d[i] = (x) < (y) ? (x) : (y);                                                                              \
        }                                                                                                              \
        break;                                                                                                         \
    case 1:                                                                                                            \
        for (i = 0; i < count; i++) {                                                                                  \
            d[i] = (x) >= (y) ? (x) : (y);                                                                             \
        }                                                                                                              \
        break;                                                                                                         \
    case 2:                                                                                                            \
        for (i = 0; i < count; i++) {                                                                                  \
            d[i] = (x) < (y) ? 1.0f : 0.0f;                                                                            \
        }                                                                                                              \
        break;                                                                                                         \
    default:                                                                                                           \
        for (i = 0; i < count; i++) {                                                                                  \
            d[i] = (x) >= (y) ? 1.0f : 0.0f;                                                                           \
        }                                                                                                              \
        break;                                                                                                         \
    }
        if ((o->f >> 2) == 0) {
            S2_CMPS(a0[i], a1[i]);
        } else if ((o->f >> 2) == 1) {
            S2_CMPS(a0[i], k0);
        } else {
            S2_CMPS(k0, a0[i]);
        }
#undef S2_CMPS
        break;
    }
}

// the alpha bytes of the chunk's count vertices from column a (byte01's)
static void s2_bytes(const float *a, uint8_t *out, uint32_t count) {
    uint32_t i = 0;

#if S2_PAIRED
    // (color_column_paired's: y = v 255 + 1/2, a NaN or y below 0 made 0 by ps_sel, the u8 quantized store's clamp)
    static const float k[6] __attribute__((aligned(8))) = {255.0f, 255.0f, 0.5f, 0.5f, 0.0f, 0.0f};
    const uint32_t n2 = count / 2u;

    if (n2 != 0) {
        const float *src = (const float *)((uintptr_t)a - 8u); // (one pair before: the update form)
        uint8_t *w = out;

        __asm__ volatile("psq_l 1, 0(%[k]), 0, 0\n\t"
                         "psq_l 2, 8(%[k]), 0, 0\n\t"
                         "psq_l 3, 16(%[k]), 0, 0\n\t"
                         "mtctr %[n]\n"
                         "1:\n\t"
                         "psq_lu 4, 8(%[src]), 0, 0\n\t"
                         "ps_mul 4, 4, 1\n\t"
                         "ps_add 4, 4, 2\n\t"
                         "ps_sel 4, 4, 4, 3\n\t"
                         "psq_st 4, 0(%[w]), 0, 6\n\t"
                         "addi %[w], %[w], 2\n\t"
                         "bdnz 1b"
                         : [src] "+b"(src), [w] "+b"(w)
                         : [k] "b"(k), [n] "r"(n2)
                         : "fr1", "fr2", "fr3", "fr4", "ctr", "memory");
        i = 2u * n2;
    }
#endif
    for (; i < count; i++) {
        out[i] = byte01(a[i]);
    }
}

// the alpha bytes of vertices [from, from + count) by s (vi: the world position's inverse rows, world_chunk's)
static __attribute__((noinline)) void sl2_chunk(const S2Code *s, const WlD3d8Device *dev, const float vi[3][3],
                                                uint32_t from, uint32_t count, uint8_t *bytes) {
    float *wx = g_s2_col[s->wcol[0] != S2_NONE ? s->wcol[0] : S2_COLS];
    float *wy = g_s2_col[s->wcol[1] != S2_NONE ? s->wcol[1] : S2_COLS];
    float *wz = g_s2_col[s->wcol[2] != S2_NONE ? s->wcol[2] : S2_COLS];
    uint32_t i;
    unsigned n;

    if (s->wcol[0] != S2_NONE || s->wcol[1] != S2_NONE || s->wcol[2] != S2_NONE) {
        if (!d3d8_blend_on(dev) && !d3d8_planmemo_old()) {
            // (world_chunk's palette loop, its sums in its order, into the columns)
            const WlXboxVshWorldPosition *w = &dev->vs->program->world;
            const float(*c)[4] = (const float(*)[4])dev->constants;
            const float t0 = c[w->constant[0]][3], t1 = c[w->constant[1]][3], t3 = c[w->constant[3]][3];
            const uint8_t *slot = dev->skin.slot + from;
            float a00 = 0.0f, a01 = 0.0f, a02 = 0.0f, a03 = 0.0f, a10 = 0.0f, a11 = 0.0f, a12 = 0.0f, a13 = 0.0f;
            float a30 = 0.0f, a31 = 0.0f, a32 = 0.0f, a33 = 0.0f;
            const float v00 = vi[0][0], v01 = vi[0][1], v02 = vi[0][2], v10 = vi[1][0], v11 = vi[1][1], v12 = vi[1][2];
            const float v20 = vi[2][0], v21 = vi[2][1], v22 = vi[2][2];
            unsigned last = 0x100u;

            for (i = 0; i < count; i++) {
                const float *p = dev->inputs[from + i][D3D8_VSDE_POSITION];
                const unsigned t = slot[i];
                float b0, b1, b2;

                if (t != last) {
                    const float(*kr)[4] = dev->skin.row[t];

                    a00 = kr[0][0], a01 = kr[0][1], a02 = kr[0][2], a03 = kr[0][3];
                    a10 = kr[1][0], a11 = kr[1][1], a12 = kr[1][2], a13 = kr[1][3];
                    a30 = kr[3][0], a31 = kr[3][1], a32 = kr[3][2], a33 = kr[3][3];
                    last = t;
                }
                b0 = a00 * p[0] + a01 * p[1] + a02 * p[2] + a03 - t0;
                b1 = a10 * p[0] + a11 * p[1] + a12 * p[2] + a13 - t1;
                b2 = a30 * p[0] + a31 * p[1] + a32 * p[2] + a33 - t3;
                wx[i] = v00 * b0 + v01 * b1 + v02 * b2;
                wy[i] = v10 * b0 + v11 * b1 + v12 * b2;
                wz[i] = v20 * b0 + v21 * b1 + v22 * b2;
            }
        } else {
            float world[S2_CHUNK][3];

            world_chunk(dev, vi, from, count, world);
            for (i = 0; i < count; i++) {
                wx[i] = world[i][0], wy[i] = world[i][1], wz[i] = world[i][2];
            }
        }
    }
    for (n = 0; n < s->fills; n++) {
        float *col = g_s2_col[s->fill_col[n]];
        const unsigned reg = s->fill_reg[n], comp = s->fill_comp[n];

        for (i = 0; i < count; i++) {
            col[i] = dev->inputs[from + i][reg][comp];
        }
    }
    for (n = 0; n < s->ops; n++) {
        const S2Op *o = &s->op[n];

#if S2_PAIRED
        if (o->k < S2_CMP || (o->f & 3u) != 3u) {
            s2_paired(o, (count + 1u) / 2u); // (an odd count's last pair: the columns' room, its second not read)
            continue;
        }
#endif
        s2_kernel(o, count);
    }
    if (s->alpha & S2_K) {
        memset(bytes, byte01(g_s2_k[s->alpha & 0x7Fu][0]), count);
    } else {
        s2_bytes(g_s2_col[s->alpha], bytes, count);
    }
}

// d3d8_slice_check: the kernels the console runs by paired singles against C's, over `rounds` columns of numbers
// (every exponent, signs, zeros, denormals): the values that differ (NaNs alike), 0 where C is the only way
unsigned d3d8_slice_check(unsigned rounds) {
    unsigned bad = 0;
#if S2_PAIRED
    static float want[S2_CHUNK] __attribute__((aligned(8)));
    uint32_t rng = 0x51ce5eedu, r, i;
    unsigned k, c;

    for (r = 0; r < rounds; r++) {
        for (c = 0; c < 5; c++) {
            for (i = 0; i < S2_CHUNK; i++) {
                uint32_t u;

                rng = rng * 1664525u + 1013904223u;
                u = rng ^ rng >> 15;
                if ((u & 7u) == 0) {
                    u &= 0x807FFFFFu; // (a denormal or a zero)
                } else if ((u & 7u) < 6u) {
                    u = (u & 0x807FFFFFu) | (uint32_t)(100u + (u >> 8 & 63u)) << 23; // (near 1)
                }
                memcpy(&g_s2_col[c][i], &u, sizeof u);
            }
        }
        for (i = 0; i < 4; i++) {
            g_s2_k[i][0] = g_s2_k[i][1] = g_s2_col[4][i] * (i == 3 ? 1.0f : 3.0f);
        }
        for (k = 0; k < S2_CMP + 9u; k++) { // (then min, max and slt of each shape)
            S2Op o;

            memset(&o, 0, sizeof o);
            o.k = (uint8_t)(k < S2_CMP ? k : S2_CMP), o.f = (uint8_t)(k < S2_CMP ? 0 : (k - S2_CMP) % 3u | (k - S2_CMP) / 3u << 2);
            o.d = 5, o.a[0] = 0, o.a[1] = 1, o.a[2] = 2, o.a[3] = 3;
            o.kk[0] = 0, o.kk[1] = 1, o.kk[2] = 2, o.kk[3] = 3;
            s2_kernel(&o, S2_CHUNK);
            memcpy(want, g_s2_col[5], sizeof want);
            s2_paired(&o, S2_CHUNK / 2u);
            for (i = 0; i < S2_CHUNK; i++) {
                const float x = want[i], y = g_s2_col[5][i];

                bad += memcmp(&x, &y, sizeof x) != 0 && !(x != x && y != y) ? 1u : 0u;
            }
        }
        {
            uint8_t b1[S2_CHUNK], b2[S2_CHUNK];

            s2_bytes(g_s2_col[0], b1, S2_CHUNK);
            for (i = 0; i < S2_CHUNK; i++) {
                b2[i] = byte01(g_s2_col[0][i]);
            }
            bad += memcmp(b1, b2, sizeof b1) != 0 ? 1u : 0u;
        }
    }
#else
    (void)rounds;
#endif
    return bad;
}

static bool slice_plan(WlD3d8Device *dev, uint32_t m, bool palette) {
    static const unsigned sel[3] = {0u, 1u, 3u};
    const WlXboxVshProgram *p = dev->vs->program;
    const WlXboxVshWorldPosition *w = &p->world;
    const float(*c)[4] = (const float(*)[4])dev->constants;
    D3d8Lit *out = &dev->lit;
    float v[3][3], vi[3][3], pw[3];
    unsigned i, j;
    uint32_t x;

    if (!palette || !w->found) {
        return refused(&dev->dstats.lit_cpu_other); // (the world position the palette's keys' alone)
    }
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) {
            v[i][j] = c[w->constant[sel[i]]][j];
        }
    }
    if (!inverse3(v, vi)) {
        return refused(&dev->dstats.lit_cpu_matrix);
    }
    out->alpha_bytes = d3d8_grow(dev, out->alpha_bytes, &out->alpha_cap, m, 1u, false);
    if (out->alpha_bytes == NULL) {
        return refused(&dev->dstats.lit_cpu_other);
    }
    // (litplan: by the slice compiled for the draw, a chunk of vertices at a time: slice_compile, slice_columns,
    // slice_chunk; the switch d3d8litplanold: slice_alpha's, a vertex at a time)
    static SliceCode sc;
    static uint16_t fill_place[4 * SL_TEMPS + 3 + 4 * D3D8_REGS];
    static uint8_t fill_col[4 * SL_TEMPS + 3 + 4 * D3D8_REGS];
    // planmemo2: the slice compiled once for the program (its operations, columns and runs are its instructions' and
    // its shape's slice alone), the constants' rows taken again at each draw (slice_place's copies, in its order)
    static struct {
        const WlXboxVshProgram *p;
        uint32_t serial;
        unsigned long hash, count; // (the program's instructions: another compiled in its place differs)
        uint8_t n, slice[D3D8_LIT_SLICE], part[D3D8_LIT_SLICE];
        bool made, ok, s2ok;
        const float *alpha;
        unsigned fills;
    } memo;
    static S2Code s2; // (slice: sc's operations on values, sl2_build)
    const D3d8LitShape *ls = &dev->vs->shape.lit;
    const float *alpha = NULL;
    unsigned fills = 0;
    bool compiled = false;

    if (!g_litplan_old && !d3d8_planmemo_old() && memo.made && memo.p == p && memo.serial == p->serial &&
        memo.hash == p->hash && memo.count == p->count && memo.n == ls->slice_n && memcmp(memo.slice, ls->slice, ls->slice_n) == 0 &&
        memcmp(memo.part, ls->slice_part, ls->slice_n) == 0) {
        for (i = 0; i < sc.ncrows && memo.ok; i++) {
            memcpy(&sc.row[SL_CONST + 4u * i], c[sc.crow[i]], 4 * sizeof(float));
        }
        compiled = memo.ok;
        alpha = memo.alpha;
        fills = memo.fills;
    } else {
        compiled = !g_litplan_old && slice_compile(p, ls, c, &sc) &&
                   slice_columns(&sc, p, fill_place, fill_col, &fills, &alpha);
        memo.made = !g_litplan_old && ls->slice_n <= D3D8_LIT_SLICE;
        memo.p = p;
        memo.serial = p->serial;
        memo.hash = p->hash;
        memo.count = p->count;
        memo.n = memo.made ? ls->slice_n : 0u;
        memcpy(memo.slice, ls->slice, memo.n);
        memcpy(memo.part, ls->slice_part, memo.n);
        memo.ok = compiled;
        memo.s2ok = compiled && sl2_build(&sc, p, &s2);
        memo.alpha = alpha;
        memo.fills = fills;
    }

    if (compiled && memo.s2ok && !g_slice_old) {
        // (slice: the numbers once, then sl2_chunk's chunks)
        sl2_constants(&s2, &sc, c);
        for (x = 0; x < m; x += S2_CHUNK) {
            sl2_chunk(&s2, dev, (const float (*)[3])vi, x, m - x < S2_CHUNK ? m - x : S2_CHUNK, out->alpha_bytes + x);
        }
        compiled = false, m = 0; // (the loops below: nothing)
        dev->dstats.lp_slice_draws++;
        dev->dstats.sl2_draws++;
        dev->dstats.sl2_ops += s2.ops;
    }
    for (x = 0; x < m && compiled; x += SL_CHUNK) {
        const uint32_t count = m - x < SL_CHUNK ? m - x : SL_CHUNK;
        float world[SL_CHUNK][3];

        world_chunk(dev, (const float (*)[3])vi, x, count, world);
        slice_chunk(&sc, dev, fill_place, fill_col, fills, (const float (*)[3])world, x, count);
        for (i = 0; i < count; i++) {
            out->alpha_bytes[x + i] = byte01(alpha[i]);
        }
    }
    for (x = 0; x < m && !compiled; x++) {
        world_at(dev, (const float (*)[3])vi, dev->skin.slot[x], x, pw);
        out->alpha_bytes[x] = byte01(slice_alpha(p, &dev->vs->shape.lit, c, (const float (*)[4])dev->inputs[x], pw));
    }
    dev->dstats.lp_slice_draws += compiled ? 1u : 0u;
    out->alpha_each = true;
    out->alpha_slice = true;
    return true;
}

bool d3d8_lit_plan(WlD3d8Device *dev, uint32_t m, bool palette) {
    const WlD3d8VertexShader *vs = dev->vs;
    const D3d8LitShape *lit = &vs->shape.lit;
    const float(*c)[4] = (const float(*)[4])dev->constants;
    const float(*in)[D3D8_REGS][4] = (const float(*)[D3D8_REGS][4])dev->inputs;
    D3d8Lit *out = &dev->lit;
    WlGxDirectLighting *l = &out->lighting;
    float directions[5][3], colors[5][3], places[5][3], ks[5];
    unsigned n, i, count = 0, points = 0;
    uint32_t v;
    const bool old = d3d8_skinrest_old();

    out->draw = 0;
    out->eye = false;
    out->alpha_slice = false;
    if (lit->kind == D3D8_LIT_NONE || dev->light_old) {
        return false;
    }
    for (n = 0; n < lit->count && old; n++) {
        if (lit->lights[n].point) {
            return false; // (skinrest's: the shape the processor's, as before)
        }
    }
    if (old && (lit->alpha == D3D8_LIT_ALPHA_SLICE || lit->late)) {
        return false;
    }
    if (lit->one != 0xFFu && (streamed(&vs->decl, lit->one) > lit->one_c || in[0][lit->one][lit->one_c] != 1.0f)) {
        return refused(&dev->dstats.lit_cpu_other); // (the minimum's 1: an input's component no array gives)
    }
    // (the maximum's 0: an input's component no array gives, 0 at every vertex)
    if (streamed(&vs->decl, lit->zero) > lit->zero_c || in[0][lit->zero][lit->zero_c] != 0.0f) {
        return refused(&dev->dstats.lit_cpu_other);
    }
    for (n = 0; n < lit->count; n++) {
        const D3d8LitLight *light = &lit->lights[n];
        float sign = light->direction_negate ? -1.0f : 1.0f, length = 0.0f, q = 0.0f;
        // (max(k d, 0) = k max(d, 0) for k >= 0: the light's colour times k)
        const float k = light->scaled ? c[light->scale][light->scale_c] : 1.0f;

        if (light->point) {
            // (skinrest: a point light's colour times its cone's constant, its attenuation's k)
            float f = 1.0f, kk = c[light->k][light->k_c] * (light->k_negate ? -1.0f : 1.0f);

            if (light->spot) {
                const float a = c[light->spot_a][light->spot_a_c] * (light->spot_a_negate ? -1.0f : 1.0f);
                const float b = c[light->spot_b][light->spot_b_c] * (light->spot_b_negate ? -1.0f : 1.0f);

                if (a != 0.0f) {
                    return refused(&dev->dstats.skr_cpu_spot); // (a cone: not GX's angle attenuation, clamped)
                }
                f = b < 0.0f ? 0.0f : b > 1.0f ? 1.0f : b == b ? b : 0.0f;
            }
            for (i = 0; i < 3; i++) {
                colors[count][i] = c[light->color][i] * f;
            }
            if (colors[count][0] == 0.0f && colors[count][1] == 0.0f && colors[count][2] == 0.0f) {
                continue; // (a light of colour 0: no term)
            }
            if (!(kk >= 0.0f)) {
                return refused(&dev->dstats.lit_cpu_color);
            }
            if (count + 1u > 5u) {
                return refused(&dev->dstats.skr_cpu_many);
            }
            for (i = 0; i < 3; i++) {
                directions[count][i] = 0.0f;
                places[count][i] = c[light->position][i];
            }
            ks[count] = kk;
            points |= 1u << count;
            count++;
            continue;
        }
        if (!old && c[light->color][0] == 0.0f && c[light->color][1] == 0.0f && c[light->color][2] == 0.0f) {
            continue; // (skinrest: a light of colour 0, no term)
        }
        if (!(k >= 0.0f)) {
            return refused(&dev->dstats.lit_cpu_color);
        }
        for (i = 0; i < 3; i++) {
            length += c[light->direction][i] * c[light->direction][i];
        }
        length = sqrtf(length) * k;
        if (light->has_back) {
            q = c[light->back][light->back_c] * (light->back_negate ? -1.0f : 1.0f);
            if (!(q <= 1.0f)) {
                return refused(&dev->dstats.lit_cpu_color); // (max(d, q d) is q d where d > 0: not GX's)
            }
        }
        if (!(length > 0.0f)) {
            continue; // (a dot product of 0: no term)
        }
        if (count + (q < 0.0f ? 2u : 1u) > 5u) {
            return refused(points != 0 ? &dev->dstats.skr_cpu_many : &dev->dstats.lit_cpu_other);
        }
        for (i = 0; i < 3; i++) {
            directions[count][i] = sign * c[light->direction][i] * k / length;
            colors[count][i] = c[light->color][i] * length;
        }
        count++;
        if (q < 0.0f) {
            // (the back term: a light the other way, its colour -q times the light's)
            for (i = 0; i < 3; i++) {
                directions[count][i] = -directions[count - 1u][i];
                colors[count][i] = -q * colors[count - 1u][i];
            }
            count++;
        }
    }
    memset(l, 0, sizeof *l);
    for (n = 0; n < count; n++) {
        float *direction = n == 0 ? l->direction[0] : l->extra_direction[n - 1u];
        uint8_t *color = n == 0 ? l->color[0] : l->extra_color[n - 1u];

        for (i = 0; i < 3; i++) {
            // (a light's colour GX's byte: within 0..1, else the processor's)
            if (!(colors[n][i] >= 0.0f && colors[n][i] <= 1.0f)) {
                return refused(&dev->dstats.lit_cpu_color);
            }
            direction[i] = directions[n][i];
            color[i] = byte01(colors[n][i]);
        }
        color[3] = 255;
        l->extra[0] |= n != 0 ? (uint8_t)(1u << (n - 1u)) : 0u;
    }
    if (points != 0 && !eye_plan(dev, palette, points, (const float (*)[3])places, ks, count)) {
        return false;
    }
    for (i = 0; i < 3; i++) {
        // (an ambient of 1 or more makes every vertex 1, as GX's 255 clamped does)
        if (!(c[lit->ambient][i] >= 0.0f)) {
            return refused(&dev->dstats.lit_cpu_color);
        }
        l->ambient[0][i] = byte01(c[lit->ambient][i]);
    }
    l->ambient[0][3] = 255;
    l->clamped = 1u;
    // (the alpha)
    out->alpha_each = false;
    out->alpha_square = false;
    if (lit->alpha == D3D8_LIT_ALPHA_SQUARE) {
        // (|v[r]|^2 at each vertex, or of its current value)
        const float *a = in[0][lit->alpha_index];

        out->alpha_reg = lit->alpha_index;
        out->alpha_square = streamed(&vs->decl, lit->alpha_index) != 0;
        out->alpha_each = out->alpha_square;
        out->alpha = byte01(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    } else if (lit->alpha == D3D8_LIT_ALPHA_CONSTANT) {
        out->alpha = byte01(lit->alpha_negate ? -c[lit->alpha_index][lit->alpha_c] : c[lit->alpha_index][lit->alpha_c]);
    } else if (streamed(&vs->decl, lit->alpha_index) > lit->alpha_c) {
        out->alpha_each = true;
        out->alpha_reg = lit->alpha_index;
        out->alpha_c = lit->alpha_c;
        out->alpha_sign = lit->alpha_negate ? -1.0f : 1.0f;
    } else {
        out->alpha = byte01(lit->alpha_negate ? -in[0][lit->alpha_index][lit->alpha_c] : in[0][lit->alpha_index][lit->alpha_c]);
    }
    // (each vertex's normal input of unit length, as GX makes it; litplan: a blended draw's in blend_normals' pass)
    const bool fused = !g_litplan_old && palette && lit->kind == D3D8_LIT_WORLD && d3d8_blend_on(dev);
    // (planmemo2: the check's outcome kept by the draw's source where the normal is streamed, program.c: its
    // components the stream's bytes' or the declaration's defaults)
    const bool kept = !fused && streamed(&vs->decl, lit->reg) != 0u;
    const uint32_t pmf = kept ? d3d8_pm_flags(dev, m) : 0u;

    if (pmf & D3D8_PM_UNIT_NO) {
        return refused(&dev->dstats.lit_cpu_normal);
    }
    for (v = 0; v < m && !fused && !(pmf & D3D8_PM_UNIT_OK); v++) {
        const float *nv = in[v][lit->reg];
        float d = nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2] - 1.0f;

        if (!(fabsf(d) <= D3D8_LIT_UNIT)) {
            if (kept) {
                d3d8_pm_set_flags(dev, m, D3D8_PM_UNIT_NO);
            }
            return refused(&dev->dstats.lit_cpu_normal);
        }
    }
    if (kept && !(pmf & D3D8_PM_UNIT_OK)) {
        d3d8_pm_set_flags(dev, m, D3D8_PM_UNIT_OK);
    }
    if (!normal_matrices(dev, lit, palette, m, out, fused)) {
        return false;
    }
    if (lit->alpha == D3D8_LIT_ALPHA_SLICE && !slice_plan(dev, m, palette)) {
        return false;
    }
    memcpy(l->normal_matrix, out->normals[0], sizeof l->normal_matrix);
    out->reg = lit->reg;
    out->draw = dev->draw;
    dev->dstats.skw_lit_approx += dev->skw_loose == dev->draw ? 1u : 0u;
    dev->dstats.lit_draws++;
    dev->dstats.skr_point_draws += points != 0 ? 1u : 0u;
    for (n = 0; n < 5u; n++) {
        dev->dstats.skr_point_lights += points >> n & 1u;
    }
    dev->dstats.skr_slice_draws += out->alpha_slice ? 1u : 0u;
    dev->dstats.lit_palette += palette ? 1u : 0u;
    dev->dstats.lit_vertices += m;
    return true;
}

// m = a b (3x3)
static void mul3(const float a[3][3], const float b[3][3], float m[3][3]) {
    unsigned i, j;

    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) {
            m[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
        }
    }
}

void d3d8_lit_eye_piece(const WlD3d8Device *dev, float (*pos)[3][4], float (*normals)[3][3], unsigned k) {
    const D3d8Lit *lit = &dev->lit;
    float p[3][4], nm[3][3];
    unsigned n, i, j;

    for (n = 0; n < k; n++) {
        for (i = 0; i < 3; i++) {
            for (j = 0; j < 4; j++) {
                p[i][j] = lit->kinv[i][0] * pos[n][0][j] + lit->kinv[i][1] * pos[n][1][j] + lit->kinv[i][2] * pos[n][2][j];
            }
        }
        memcpy(pos[n], p, sizeof p);
        mul3(lit->rot, (const float (*)[3])normals[n], nm);
        memcpy(normals[n], nm, sizeof nm);
    }
}

// skinrest: a point light's draw in GX's eye space (eye_plan): the lighting's directions and normal matrices turned
// by R / sigma, the position matrices times K^-1 (a split draw's piece by piece, d3d8_lit_eye_piece), the projection
// times K
static void eye_load(WlD3d8Device *dev) {
    static WlGxDirectLighting g;
    static float normals[D3D8_SKIN_SLOTS][3][3], pos[D3D8_SKIN_SLOTS][3][4];
    const D3d8Lit *lit = &dev->lit;
    const unsigned slots = lit->slots != 0 ? lit->slots : 1u;
    float proj[4][4], d[3];
    unsigned n, i, j;

    g = lit->lighting;
    mul3(lit->rot, lit->lighting.normal_matrix, g.normal_matrix);
    for (n = 0; n < 8; n++) {
        float *dir = n < 4 ? g.direction[n] : g.extra_direction[n - 4];

        for (i = 0; i < 3; i++) {
            d[i] = lit->rot[i][0] * dir[0] + lit->rot[i][1] * dir[1] + lit->rot[i][2] * dir[2];
        }
        memcpy(dir, d, sizeof d);
    }
    wl_gx_direct_lighting(&g);
    for (n = 0; n < slots && n < D3D8_SKIN_SLOTS && !d3d8_skin_split(dev); n++) {
        mul3(lit->rot, lit->normals[n], normals[n]);
        for (i = 0; i < 3; i++) {
            for (j = 0; j < 4; j++) {
                pos[n][i][j] = lit->kinv[i][0] * dev->split.pos[n][0][j] + lit->kinv[i][1] * dev->split.pos[n][1][j] +
                               lit->kinv[i][2] * dev->split.pos[n][2][j];
            }
        }
    }
    if (!d3d8_skin_split(dev)) {
        // (a split draw's each piece's, d3d8_skin_piece)
        if (slots > 1u) {
            wl_gx_direct_normal_matrices((const float(*)[3][3])normals, slots);
        }
        wl_gx_direct_position_matrices((const float(*)[3][4])pos, slots);
    }
    // (the projection times K in its first three columns: its x of y 0, as GX's perspective has it)
    for (i = 0; i < 4; i++) {
        for (j = 0; j < 3; j++) {
            proj[i][j] = lit->proj[i][0] * lit->k[0][j] + lit->proj[i][1] * lit->k[1][j] + lit->proj[i][2] * lit->k[2][j];
        }
        proj[i][3] = lit->proj[i][3];
    }
    proj[0][1] = 0.0f;
    wl_gx_direct_projection((const float(*)[4])proj, false);
}

void d3d8_lit_load(WlD3d8Device *dev) {
    const D3d8Lit *lit = &dev->lit;

    if (lit->eye) {
        eye_load(dev);
    } else {
        wl_gx_direct_lighting(&lit->lighting);
    }
    // (a draw split in pieces: each piece's loaded with its position matrices, d3d8_skin_piece)
    if (!lit->eye && lit->slots > 1u && !d3d8_skin_split(dev)) {
        wl_gx_direct_normal_matrices((const float(*)[3][3])lit->normals, lit->slots);
    }
    // (the lit channel's material white: another draw's register may hold it; approxskin: its alpha the register's)
    wl_gx_direct_material(0, dev->approx.draw == dev->draw && (dev->approx.colors_register & 1u) ? dev->approx.material[0]
                                                                                                 : 0xFFFFFFFFu);
}

// ---- approxskin: colour 1's highlight and the reflection coordinate by GX, approximately ---------------
// A lit palette draw (above) of a program whose colour 1 is the eye's highlight, (unit(c[eye] - P) . N) c[k] + c[a],
// and whose cube map's coordinate is the eye's reflection, R = c[f].f_c (N . E) N - E with E = c[eye] - P (c[f].f_c
// 2: a reflection), N the normal colour 0 is lit from and P the program's world position (Halo's characters' and
// weapons' programs; d3d8_approx_shape finds them by a walk back from the outputs), needs nothing of the processor
// at each vertex where GX makes both:
//  - colour 1 by GX's channels 2 and 3 (COLOR1, ALPHA1) lit from the same normal through the palette's normal
//    matrices: the ambient c[a], one light at infinity along the eye's direction from the middle of the draw (of each
//    palette matrix's first vertex: a sample of the mesh's parts), the other way where c[k] is below 0, of colour
//    |c[k]|, the signed dot product (GX_DF_SIGNED). The eye's direction at each vertex is taken as that one: a draw
//    whose samples are seen from the eye more than D3D8_APPROX_SPREAD apart (a weapon held at the eye, a character
//    very near) stays the processor's.
//  - the coordinate by GX's texgen from the normal as sent through a texture matrix for each palette matrix (the
//    vertex's second index byte: gx_direct.h texcoords_normal_sphere), normalized and made the sphere map's (s, t)
//    (texture_cube.c: the disc of normalize(R / |R| + z)). With e the unit direction from a palette matrix's vertices
//    to the eye, R / |E| = 2 (N . e) N - e, so R / |E| + z = 2 (N . e) (N + c / (2 N . e)) with c = z - e; with
//    1 / (2 N . e) taken as the line D3D8_APPROX_A - D3D8_APPROX_B N . e, the direction is that of A N + b with
//    A = I - D3D8_APPROX_B c e^T and b = D3D8_APPROX_A c: a texture matrix of A times the palette matrix's normal
//    matrix, b its fourth column (GX's normal's input is (x, y, z, 1)). Exact where N is e (the line through 1/2 at 1)
//    and wherever e is z (c 0: the classic sphere map from the normal); the line the nearest to 1 / (2 N . e) over
//    the normals an eye sees (N . e from 0.1, each by its area: a fit of the sphere map's coordinate, its error's root
//    mean square 0.064 of the map's width, the tangent at 1's 0.103). Each palette matrix's own e (its first vertex's).
// Approximate on purpose (judged on the console's pictures); the switch "d3d8approxskinold"
// (wl_d3d8_set_approxskin_old) keeps the processor's exact colour 1 and coordinate.

// the largest angle (its cosine) between the eye's directions to two of a draw's nodes for one light along them
#define D3D8_APPROX_SPREAD 0.9f
// ... over each palette matrix's first vertex and this many vertices across the draw (its first and last among them)
#define D3D8_APPROX_SAMPLES 5u
// the line taken for 1 / (2 N . e) in the reflection's coordinate: A - B N . e (A - B = 1/2)
#define D3D8_APPROX_A 1.4f
#define D3D8_APPROX_B 0.9f

static bool g_approxskin_old;

void wl_d3d8_set_approxskin_old(bool on) {
    if (on && !g_approxskin_old) {
        WL_LOG_I(D3D8_TAG, "skinned draws' colour 1 and reflection coordinates the processor's, as before (d3d8approxskinold)");
    }
    g_approxskin_old = on;
}

// an operand that reads temporary *t's x, y and z as they are (and w with `four`), negated or not
static bool temp_xyz(const WlXboxVshOperand *o, bool four, bool negate, unsigned *t) {
    if (o->mux != MUX_TEMPORARY || o->index >= 12u || (o->negate != 0) != negate || o->swizzle[0] != 0 ||
        o->swizzle[1] != 1 || o->swizzle[2] != 2 || (four && o->swizzle[3] != 3)) {
        return false;
    }
    *t = o->index;
    return true;
}

// an operand that reads a constant's x, y, z and w as they are
static bool constant_xyzw(const WlXboxVshInstruction *in, const WlXboxVshOperand *o) {
    return o->mux == MUX_CONSTANT && !in->relative && !o->negate && o->swizzle[0] == 0 && o->swizzle[1] == 1 &&
           o->swizzle[2] == 2 && o->swizzle[3] == 3;
}

// the instruction before `before` whose ILU wrote temporary t's component last (-1: a MAC did, or none)
static long ilu_writer(const WlXboxVshProgram *p, long before, unsigned t, unsigned component) {
    long index;

    for (index = before - 1; index >= 0; index--) {
        const WlXboxVshInstruction *in = &p->instructions[index];
        unsigned bit = 8u >> component;

        if (in->ilu != ILU_NOP && (in->ilu_mask & bit) && (in->mac != MAC_NOP ? 1u : in->temporary) == t) {
            return index;
        }
        if (in->mac != MAC_NOP && in->mac != MAC_ARL && (in->mac_mask & bit) && in->temporary == t) {
            return -1;
        }
    }
    return -1;
}

// the one instruction that wrote temporary t's x, y and z as `before` reads them (-1: none, or not one)
static long writer_xyz(const WlXboxVshProgram *p, long before, unsigned t) {
    long a = writer(p, before, t, 0);

    return a >= 0 && writer(p, before, t, 1) == a && writer(p, before, t, 2) == a ? a : -1;
}

// E = c[eye] - P as `before` reads temporary t: the instruction that made it (into *at) adds the world position
// negated (the program's world temporary, each of its x, y and z a dph of v0 and a temporary row) to a constant
static bool eye_vector(const WlXboxVshProgram *p, long before, unsigned t, unsigned *eye, long *at) {
    const WlXboxVshWorldPosition *world = &p->world;
    const WlXboxVshInstruction *in;
    unsigned which, w = 0, c;

    *at = writer_xyz(p, before, t);
    if (*at < 0 || !world->found) {
        return false;
    }
    in = &p->instructions[*at];
    if (in->mac != MAC_ADD || in->relative) {
        return false;
    }
    for (which = 0; which < 3; which += 2) {
        const WlXboxVshOperand *k = &in->operands[2 - which];

        if (temp_xyz(&in->operands[which], false, true, &w) && w == world->temporary && k->mux == MUX_CONSTANT &&
            !k->negate && k->swizzle[0] == 0 && k->swizzle[1] == 1 && k->swizzle[2] == 2) {
            break;
        }
    }
    if (which > 2) {
        return false;
    }
    for (c = 0; c < 3; c++) {
        long d = writer(p, *at, w, c);
        const WlXboxVshInstruction *row;

        if (d < 0) {
            return false;
        }
        row = &p->instructions[d];
        if (row->mac != MAC_DPH || row->relative || row->input != D3D8_VSDE_POSITION ||
            row->operands[0].mux != MUX_INPUT || !xyz(&row->operands[0]) || row->operands[1].mux != MUX_TEMPORARY ||
            !xyz(&row->operands[1]) || row->operands[1].swizzle[3] != 3) {
            return false;
        }
    }
    *eye = in->constant;
    return true;
}

// temporary t as `before` reads it the normal colour 0 is lit from (its shape the lit shape's)
static bool lit_normal(const WlXboxVshProgram *p, long before, unsigned t, const D3d8LitShape *lit) {
    D3d8LitShape n;

    memset(&n, 0, sizeof n);
    if (!normal_shape(p, before, t, &n) || n.kind != lit->kind || n.reg != lit->reg || n.scaled != lit->scaled) {
        return false;
    }
    if (n.scaled && (n.scale != lit->scale || n.scale_c != lit->scale_c)) {
        return false;
    }
    return n.kind != D3D8_LIT_ROWS || memcmp(n.rows, lit->rows, sizeof n.rows) == 0;
}

// the last instruction to write output `address` (all of `mask`'s components; -1: none, or not all)
static long output_writer(const WlXboxVshProgram *p, unsigned address, unsigned mask) {
    long index;

    for (index = (long)p->count - 1; index >= 0; index--) {
        const WlXboxVshInstruction *in = &p->instructions[index];

        if (in->output_mask && in->output_is_register && in->output_address == address &&
            (in->output_from_ilu ? in->ilu : in->mac) != 0) {
            return (in->output_mask & mask) == mask ? index : -1;
        }
    }
    return -1;
}

// colour 1: c[a] + c[k] (unit(E) . N), unit(E) = E rsq(E . E)
static bool d1_shape(const WlXboxVshProgram *p, const D3d8LitShape *lit, D3d8ApproxShape *a) {
    long at = output_writer(p, OUTPUT_D1, 0xFu), mul, dot = -1, unit, rsq, len, e1, e2;
    const WlXboxVshInstruction *in;
    unsigned which, t = 0, tu = 0, tn = 0, te = 0, tr = 0, tl, q = 0, c, eye = 0, eye2 = 0;
    bool found = false;

    if (at < 0 || p->instructions[at].output_from_ilu || p->instructions[at].output_mask != 0xFu) {
        return false;
    }
    in = &p->instructions[at];
    if (in->mac != MAC_ADD || in->relative) {
        return false;
    }
    for (which = 0; which < 3 && !found; which += 2) {
        found = temp_xyz(&in->operands[which], true, false, &t) && constant_xyzw(in, &in->operands[2 - which]);
    }
    if (!found) {
        return false;
    }
    a->a = in->constant;
    // (c[k] times the dot product, each component the same dp3's)
    mul = writer(p, at, t, 0);
    for (c = 1; c < 4; c++) {
        mul = writer(p, at, t, c) == mul ? mul : -1;
    }
    if (mul < 0 || p->instructions[mul].mac != MAC_MUL || p->instructions[mul].relative) {
        return false;
    }
    in = &p->instructions[mul];
    found = false;
    for (which = 0; which < 2 && !found; which++) {
        const WlXboxVshOperand *d = &in->operands[which];

        found = d->mux == MUX_TEMPORARY && d->index < 12u && !d->negate && constant_xyzw(in, &in->operands[1 - which]);
        dot = found ? writer(p, mul, d->index, d->swizzle[0]) : -1;
        for (c = 1; found && c < 4; c++) {
            found = writer(p, mul, d->index, d->swizzle[c]) == dot;
        }
    }
    if (!found || dot < 0 || p->instructions[dot].mac != MAC_DP3) {
        return false;
    }
    a->k = in->constant;
    // (the dot product of unit(E) and the lit normal)
    in = &p->instructions[dot];
    found = false;
    for (which = 0; which < 2 && !found; which++) {
        found = temp_xyz(&in->operands[which], false, false, &tu) &&
                temp_xyz(&in->operands[1 - which], false, false, &tn) && lit_normal(p, dot, tn, lit);
    }
    unit = found ? writer_xyz(p, dot, tu) : -1;
    if (unit < 0 || p->instructions[unit].mac != MAC_MUL) {
        return false;
    }
    // (unit(E) = E times a reciprocal root's component, the root of E . E)
    in = &p->instructions[unit];
    found = false;
    for (which = 0; which < 2 && !found; which++) {
        const WlXboxVshOperand *r = &in->operands[1 - which];

        q = r->swizzle[0];
        found = temp_xyz(&in->operands[which], false, false, &te) && r->mux == MUX_TEMPORARY && r->index < 12u &&
                !r->negate && r->swizzle[1] == q && r->swizzle[2] == q;
        tr = r->index;
    }
    rsq = found ? ilu_writer(p, unit, tr, q) : -1;
    if (rsq < 0 || p->instructions[rsq].ilu != ILU_RSQ || p->instructions[rsq].operands[2].mux != MUX_TEMPORARY ||
        p->instructions[rsq].operands[2].negate) {
        return false;
    }
    tl = p->instructions[rsq].operands[2].index;
    len = writer(p, rsq, tl, p->instructions[rsq].operands[2].swizzle[0]);
    if (len < 0 || p->instructions[len].mac != MAC_DP3 ||
        !temp_xyz(&p->instructions[len].operands[0], false, false, &t) ||
        !temp_xyz(&p->instructions[len].operands[1], false, false, &c) || t != c) {
        return false;
    }
    if (!eye_vector(p, unit, te, &eye, &e1) || !eye_vector(p, len, t, &eye2, &e2) || e1 != e2) {
        return false;
    }
    a->d1_eye = (uint8_t)eye;
    a->d1 = 1;
    return true;
}

// coordinate n: c[f].f_c (E . N) N - E
static bool reflect_shape(const WlXboxVshProgram *p, const D3d8LitShape *lit, unsigned n, D3d8ApproxShape *a) {
    long at = output_writer(p, OUTPUT_T0 + n, 0xEu), r, s, en, e1 = -1, e2;
    const WlXboxVshInstruction *in;
    const WlXboxVshOperand *o;
    unsigned which, tr = 0, ts = 0, tp = 0, tn = 0, te = 0, te2 = 0, eye = 0, eye2 = 0, q = 0, f_c = 0;
    bool found = false;

    if (at < 0) {
        return false;
    }
    in = &p->instructions[at];
    o = &in->operands[in->output_from_ilu ? 2 : 0];
    if ((in->output_from_ilu ? in->ilu != ILU_MOV : in->mac != MAC_MOV) || !temp_xyz(o, false, false, &tr)) {
        return false;
    }
    // (R = S c[f].f_c - E: a mad)
    r = writer_xyz(p, at, tr);
    if (r < 0 || p->instructions[r].mac != MAC_MAD || p->instructions[r].relative) {
        return false;
    }
    in = &p->instructions[r];
    for (which = 0; which < 2 && !found; which++) {
        const WlXboxVshOperand *k = &in->operands[1 - which];

        f_c = k->swizzle[0];
        found = temp_xyz(&in->operands[which], false, false, &ts) && k->mux == MUX_CONSTANT && !k->negate &&
                k->swizzle[1] == f_c && k->swizzle[2] == f_c && temp_xyz(&in->operands[2], false, true, &te);
    }
    if (!found || !eye_vector(p, r, te, &eye, &e1)) {
        return false;
    }
    a->f = in->constant;
    a->f_c = (uint8_t)f_c;
    // (S = (E . N) N: a mul of a dot product's component and the lit normal)
    s = writer_xyz(p, r, ts);
    if (s < 0 || p->instructions[s].mac != MAC_MUL) {
        return false;
    }
    in = &p->instructions[s];
    found = false;
    for (which = 0; which < 2 && !found; which++) {
        const WlXboxVshOperand *d = &in->operands[which];

        q = d->swizzle[0];
        found = d->mux == MUX_TEMPORARY && d->index < 12u && !d->negate && d->swizzle[1] == q && d->swizzle[2] == q &&
                temp_xyz(&in->operands[1 - which], false, false, &tn) && lit_normal(p, s, tn, lit);
        tp = d->index;
    }
    en = found ? writer(p, s, tp, q) : -1;
    if (en < 0 || p->instructions[en].mac != MAC_DP3) {
        return false;
    }
    in = &p->instructions[en];
    found = false;
    for (which = 0; which < 2 && !found; which++) {
        found = temp_xyz(&in->operands[which], false, false, &te2) &&
                temp_xyz(&in->operands[1 - which], false, false, &tn) && lit_normal(p, en, tn, lit) &&
                eye_vector(p, en, te2, &eye2, &e2) && e2 == e1;
    }
    if (!found) {
        return false;
    }
    a->eye = (uint8_t)eye;
    a->reflect |= (uint8_t)(1u << n);
    return true;
}

void d3d8_approx_shape(const WlXboxVshProgram *program, D3d8ProgramShape *shape) {
    D3d8ApproxShape *a = &shape->approx;
    D3d8ApproxShape r;
    unsigned n;

    memset(a, 0, sizeof *a);
    if (shape->lit.kind != D3D8_LIT_WORLD || program->count == 0) {
        return; // (a palette's normal: its nodes' rows)
    }
    if (!d1_shape(program, &shape->lit, a)) {
        memset(a, 0, sizeof *a);
    }
    for (n = 0; n < D3D8_STAGES; n++) {
        r = *a;
        if (reflect_shape(program, &shape->lit, n, &r) &&
            (a->reflect == 0 || (r.eye == a->eye && r.f == a->f && r.f_c == a->f_c))) {
            *a = r;
        }
    }
}

// vertex `vertex`'s world position: key `key`'s clip-space rows C = V W at its v0, less V's fourth column, by V's
// inverse vi (V the world-to-clip rows x, y and w)
static void world_at(const WlD3d8Device *dev, const float vi[3][3], unsigned key, uint32_t vertex, float out[3]) {
    static const unsigned sel[3] = {0u, 1u, 3u};
    const WlXboxVshWorldPosition *w = &dev->vs->program->world;
    const float(*c)[4] = (const float(*)[4])dev->constants;
    const float(*r)[4] = dev->skin.row[key]; // (plan: skin_plan's, kept or made)
    const float *p = dev->inputs[vertex][D3D8_VSDE_POSITION];
    float b[3], blended[4][4];
    unsigned i;

    if (d3d8_blend_on(dev)) {
        d3d8_blend_rows(dev, vertex, blended); // (skinkeys: the vertex's own rows, its pair's blended)
        r = (const float(*)[4])blended;
    }

    for (i = 0; i < 3; i++) {
        b[i] = r[sel[i]][0] * p[0] + r[sel[i]][1] * p[1] + r[sel[i]][2] * p[2] + r[sel[i]][3] - c[w->constant[sel[i]]][3];
    }
    for (i = 0; i < 3; i++) {
        out[i] = vi[i][0] * b[0] + vi[i][1] * b[1] + vi[i][2] * b[2];
    }
}

// a value GX's light colour or ambient byte holds (0..1)
static bool unit_byte(float v) {
    return v >= 0.0f && v <= 1.0f;
}

bool d3d8_approx_plan(WlD3d8Device *dev, uint32_t m, bool two, uint32_t stages) {
    const D3d8ApproxShape *s = &dev->vs->shape.approx;
    const WlXboxVshWorldPosition *w = &dev->vs->program->world;
    const D3d8LitShape *shape = &dev->vs->shape.lit;
    const float(*c)[4] = (const float(*)[4])dev->constants;
    const D3d8Skin *sk = &dev->skin;
    static const unsigned sel[3] = {0u, 1u, 3u};
    const bool blend = d3d8_blend_on(dev);
    D3d8Approx *ap = &dev->approx;
    D3d8Lit *lit = &dev->lit;
    WlGxDirectLighting *l = &lit->lighting;
    const bool d1 = two && s->d1 != 0;
    uint32_t tex = stages & s->reflect;
    float v[3][3], vi[3][3], at[D3D8_SKIN_KEYS][3], more[D3D8_APPROX_SAMPLES][3], middle[3] = {0.0f, 0.0f, 0.0f};
    float d[3], length;
    const float *eye;
    uint8_t rows[WL_GX_DIRECT_SPHERE_ROWS];
    unsigned i, j, k, slots = lit->slots, n;
    uint64_t done = 0;

    ap->draw = 0;
    if (g_approxskin_old || lit->draw != dev->draw || slots == 0 || (!d1 && tex == 0) ||
        shape->kind != D3D8_LIT_WORLD || !dev->vs->program->world.found) {
        return false;
    }
    // (one coordinate at most: one texture matrix index a vertex)
    tex &= (uint32_t) - (int32_t)tex;
    if (tex != 0 && d3d8_skin_split(dev)) {
        tex = 0; // (a draw in pieces: its index words written as each piece goes)
        dev->dstats.approx_cpu_slots++;
        if (!d1) {
            return false;
        }
    }
    // (each palette matrix's first vertex in the world, and D3D8_APPROX_SAMPLES vertices across the draw: where its
    // parts are, as the eye sees them)
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) {
            v[i][j] = c[w->constant[sel[i]]][j];
        }
    }
    if (!inverse3(v, vi)) {
        dev->dstats.approx_cpu_other++;
        return false;
    }
    for (k = 0; k < sk->keys; k++) {
        j = dev->split.matrix[k];
        if (j < slots && !(done >> j & 1u)) {
            done |= 1ull << j;
            world_at(dev, (const float(*)[3])vi, k, sk->first[k], at[j]);
        }
    }
    if (done != (slots >= 64u ? ~0ull : (1ull << slots) - 1u)) {
        dev->dstats.approx_cpu_other++;
        return false;
    }
    for (n = 0; n < D3D8_APPROX_SAMPLES; n++) {
        const uint32_t vertex = d3d8_skin_sample(dev, m, n, D3D8_APPROX_SAMPLES); // (skinarrays: program.c)

        world_at(dev, (const float(*)[3])vi, sk->slot[vertex], vertex, more[n]);
    }
    for (i = 0; i < 3; i++) {
        for (j = 0; j < slots + D3D8_APPROX_SAMPLES; j++) {
            middle[i] += (j < slots ? at[j][i] : more[j - slots][i]) / (float)(slots + D3D8_APPROX_SAMPLES);
        }
    }
    // (the eye's direction from their middle, and each one's within D3D8_APPROX_SPREAD of it)
    eye = c[d1 ? s->d1_eye : s->eye];
    for (i = 0; i < 3; i++) {
        d[i] = eye[i] - middle[i];
    }
    length = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(length > 0.0f)) {
        dev->dstats.approx_cpu_near++;
        return false;
    }
    for (i = 0; i < 3; i++) {
        d[i] /= length;
    }
    for (j = 0; j < slots + D3D8_APPROX_SAMPLES; j++) {
        const float *p = j < slots ? at[j] : more[j - slots];
        float e[3], le;

        for (i = 0; i < 3; i++) {
            e[i] = eye[i] - p[i];
        }
        le = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
        if (!(e[0] * d[0] + e[1] * d[1] + e[2] * d[2] >= D3D8_APPROX_SPREAD * le)) {
            dev->dstats.approx_cpu_near++;
            return false;
        }
    }
    ap->d1 = 0;
    ap->colors_register = 0;
    if (d1) {
        // (colour 1: channel 2 (r, g, b) and 3 (a), each one light along d, or the other way where c[k] is below 0)
        const float *kk = c[s->k], *aa = c[s->a];
        const float sign = kk[0] + kk[1] + kk[2] < 0.0f ? -1.0f : 1.0f;

        for (i = 0; i < 3; i++) {
            if (!unit_byte(sign * kk[i]) || !unit_byte(aa[i])) {
                dev->dstats.approx_cpu_color++;
                return false;
            }
        }
        if (!unit_byte(fabsf(kk[3])) || !unit_byte(aa[3])) {
            dev->dstats.approx_cpu_color++;
            return false;
        }
        for (i = 0; i < 3; i++) {
            l->direction[2][i] = sign * d[i];
            l->direction[3][i] = (kk[3] < 0.0f ? -1.0f : 1.0f) * d[i];
            l->color[2][i] = byte01(sign * kk[i]);
            l->ambient[1][i] = byte01(aa[i]);
        }
        l->color[2][3] = 255;
        l->color[3][0] = l->color[3][1] = l->color[3][2] = 255;
        l->color[3][3] = byte01(fabsf(kk[3]));
        l->ambient[1][3] = byte01(aa[3]);
        l->clamped &= (uint8_t)~0xCu; // (signed: GX_DF_SIGNED)
        ap->d1 = 1;
        ap->colors_register = 2u;
        ap->material[1] = 0xFFFFFFFFu;
        if (!lit->alpha_each) {
            // (colour 0's alpha the same at every vertex: the register's too, no colour sent)
            ap->colors_register |= 1u;
            ap->material[0] = 0xFFFFFF00u | lit->alpha;
        }
    }
    if (tex != 0) {
        const float f = c[s->f][s->f_c], scale = shape->scaled ? c[shape->scale][shape->scale_c] : 1.0f;

        if (!(fabsf(f - 2.0f) <= 1.0e-3f) || !(fabsf(scale) > 0.5f)) {
            tex = 0; // (not a reflection; a scale the normal matrices' check would have refused)
            dev->dstats.approx_cpu_other++;
        }
        for (j = 0; tex != 0 && j < slots; j++) {
            float e[3], b[3], le, wn[3][3];
            unsigned r;

            for (i = 0; i < 3; i++) {
                // (skinkeys: a blended draw's one matrix from the middle of its samples)
                e[i] = c[s->eye][i] - (blend ? middle[i] : at[j][i]);
            }
            le = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
            if (!(le > 0.0f)) {
                tex = 0;
                dev->dstats.approx_cpu_near++;
                break;
            }
            for (i = 0; i < 3; i++) {
                e[i] /= le;
                b[i] = (i == 2 ? 1.0f : 0.0f) - e[i];
            }
            // (the node's world normal matrix: the lit one's without the program's scale)
            for (r = 0; r < 3; r++) {
                for (i = 0; i < 3; i++) {
                    wn[r][i] = lit->normals[j][r][i] / scale;
                }
            }
            // (A W, then b; the y row negated: GX's disc has t up, the sphere map t down)
            for (r = 0; r < 3; r++) {
                const float sy = r == 1 ? -1.0f : 1.0f;
                const float a0 = (r == 0 ? 1.0f : 0.0f) - D3D8_APPROX_B * b[r] * e[0];
                const float a1 = (r == 1 ? 1.0f : 0.0f) - D3D8_APPROX_B * b[r] * e[1];
                const float a2 = (r == 2 ? 1.0f : 0.0f) - D3D8_APPROX_B * b[r] * e[2];

                for (i = 0; i < 3; i++) {
                    ap->tex[j][r][i] = sy * (a0 * wn[0][i] + a1 * wn[1][i] + a2 * wn[2][i]);
                }
                ap->tex[j][r][3] = sy * D3D8_APPROX_A * b[r];
            }
        }
        if (tex != 0 && !wl_gx_direct_sphere_matrices((const float(*)[3][4])ap->tex, slots, slots, rows)) {
            tex = 0;
            dev->dstats.approx_cpu_slots++;
        }
    }
    if (!ap->d1 && tex == 0) {
        return false;
    }
    // (each key's index word: its position matrix's index, its texture matrix's row in the second byte)
    for (k = 0; k < sk->keys; k++) {
        n = dev->split.matrix[k];
        ap->word[k] = sk->index[k] | (tex != 0 && n < slots ? (uint32_t)rows[n] << 8 : 0u);
    }
    ap->stage = (uint8_t)tex;
    ap->draw = dev->draw;
    dev->dstats.approx_d1_draws += ap->d1;
    dev->dstats.approx_tex_draws += tex != 0 ? 1u : 0u;
    dev->dstats.approx_vertices += m;
    return true;
}

void d3d8_approx_load(WlD3d8Device *dev) {
    const D3d8Approx *ap = &dev->approx;

    if (ap->draw == dev->draw && (ap->colors_register & 2u)) {
        wl_gx_direct_material(1, ap->material[1]);
    }
}

// ---- skinkeys: approxskin's colour 1 and reflection made exactly by the processor where GX's are refused ------------
// A lit palette draw of approxskin's shape whose colour 1 or reflection approxskin left to the processor (the eye too
// near: a weapon held at the eye; a colour GX's bytes do not hold; a split draw's reflection) has them made from each
// vertex's world position P and lit normal N as the program makes them, colour 1 c[a] + c[k] (unit(c[d1_eye] - P) . N)
// and the coordinate c[f].f_c (E . N) N - E, E = c[eye] - P: P by its key's rows (or the blend's) through V's inverse
// (world_at's), N by its slot's normal matrix (or the blend's own normal), about 60 operations a vertex where the
// program would be run whole. Within the rounding of the program's (another order of the same operations). The switch
// "d3d8skinkeysold" runs the program.
bool d3d8_skin_eval_ok(const WlD3d8Device *dev, bool d1, uint32_t tex) {
    const D3d8ApproxShape *s = &dev->vs->shape.approx;

    return dev->lit.draw == dev->draw && dev->lit.slots != 0 && dev->vs->shape.lit.kind == D3D8_LIT_WORLD &&
           dev->vs->program->world.found && (d1 || tex != 0) && (!d1 || s->d1 != 0) && (tex & ~(uint32_t)s->reflect) == 0;
}

// (each key's world rows and a blend's each weight's change: d3d8_skin_eval's and d3d8_skin_eval_words')
static float g_eval_wa[D3D8_SKIN_KEYS][3][4], g_eval_wd[D3D8_SKIN_KEYS][D3D8_BLEND_WEIGHTS][3][4];

void d3d8_skin_eval(WlD3d8Device *dev, uint32_t m, bool d1, uint32_t tex) {
    static const unsigned sel[3] = {0u, 1u, 3u};
    float(*const wa)[3][4] = g_eval_wa;
    float(*const wd)[D3D8_BLEND_WEIGHTS][3][4] = g_eval_wd;
    const D3d8ApproxShape *s = &dev->vs->shape.approx;
    const D3d8ProgramShape *shape = &dev->vs->shape;
    const WlXboxVshWorldPosition *w = &dev->vs->program->world;
    const float(*c)[4] = (const float(*)[4])dev->constants;
    const D3d8Skin *sk = &dev->skin;
    const D3d8Lit *lit = &dev->lit;
    const D3d8SkinBlend *b = &dev->blend;
    const bool blend = d3d8_blend_on(dev), blend_normal = blend && b->normal_draw == dev->draw;
    const float *e1 = c[s->d1_eye], *e2 = c[s->eye], *kk = c[s->k], *aa = c[s->a];
    const float f = tex != 0 ? c[s->f][s->f_c] : 0.0f;
    unsigned n = 0, i, j, k, r, q;
    float v[3][3], vi[3][3];
    uint32_t x;

    while (tex != 0 && !(tex & (1u << n))) {
        n++;
    }
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) {
            v[i][j] = c[w->constant[sel[i]]][j];
        }
    }
    if (!inverse3(v, vi)) {
        memset(vi, 0, sizeof vi); // (d3d8_lit_plan's normal matrices found it: not reached)
    }
    // (each key's world rows: vi (C - V's fourth column) over the rows x, y and w; a blend's each weight's change)
    for (k = 0; k < sk->keys; k++) {
        const float(*rows)[4] = blend ? (const float(*)[4])b->rows0[k] : sk->row[k];

        for (i = 0; i < 3; i++) {
            for (j = 0; j < 4; j++) {
                const float t = j == 3u ? 1.0f : 0.0f;

                wa[k][i][j] = vi[i][0] * (rows[sel[0]][j] - t * c[w->constant[sel[0]]][3]) +
                              vi[i][1] * (rows[sel[1]][j] - t * c[w->constant[sel[1]]][3]) +
                              vi[i][2] * (rows[sel[2]][j] - t * c[w->constant[sel[2]]][3]);
                for (q = 0; blend && q < b->weights; q++) {
                    const float(*d)[4] = (const float(*)[4])b->rowsd[k][q];

                    wd[k][q][i][j] = vi[i][0] * d[sel[0]][j] + vi[i][1] * d[sel[1]][j] + vi[i][2] * d[sel[2]][j];
                }
            }
        }
    }
    // (drawoh2: a vertex's rows its key's own without a blend, or with a blend of one weight (Halo's) the sums made
    // as they are read, no copy made first; the same sums. The switch d3d8drawoh2old: copied, then each weight's added)
    const bool rows_direct = !d3d8_drawoh2_old() && (!blend || b->weights == 1u);
    const unsigned at0 = shape->blend_weight_at[0];

    for (x = 0; x < m; x++) {
        WlXboxVshOutput *o = &dev->outputs[x];
        const unsigned key = sk->slot[x];
        const float *p = dev->inputs[x][D3D8_VSDE_POSITION];
        float a[3][4], pw[3], nw[3], ev[3], dot, len;
        const float (*ra)[4] = (const float (*)[4])a;

        if (rows_direct && blend) {
            const float y = dev->inputs[x][at0 / 4u][at0 % 4u];

            for (r = 0; r < 3; r++) {
                for (j = 0; j < 4; j++) {
                    a[r][j] = wa[key][r][j] + y * wd[key][0][r][j];
                }
            }
        } else if (rows_direct) {
            ra = (const float (*)[4])wa[key];
        } else {
            memcpy(a, wa[key], sizeof a);
            for (q = 0; blend && q < b->weights; q++) {
                const unsigned at = shape->blend_weight_at[q];
                const float y = dev->inputs[x][at / 4u][at % 4u];

                for (r = 0; r < 3; r++) {
                    for (j = 0; j < 4; j++) {
                        a[r][j] += y * wd[key][q][r][j];
                    }
                }
            }
        }
        for (r = 0; r < 3; r++) {
            pw[r] = ra[r][0] * p[0] + ra[r][1] * p[1] + ra[r][2] * p[2] + ra[r][3];
        }
        if (blend_normal) {
            memcpy(nw, b->normal[x], sizeof nw);
        } else {
            const float(*nm)[3] = (const float(*)[3])lit->normals[dev->split.matrix[key]];
            const float *nv = dev->inputs[x][lit->reg];

            for (r = 0; r < 3; r++) {
                nw[r] = nm[r][0] * nv[0] + nm[r][1] * nv[1] + nm[r][2] * nv[2];
            }
        }
        if (d1) {
            for (r = 0; r < 3; r++) {
                ev[r] = e1[r] - pw[r];
            }
            len = ev[0] * ev[0] + ev[1] * ev[1] + ev[2] * ev[2];
            dot = (ev[0] * nw[0] + ev[1] * nw[1] + ev[2] * nw[2]) * (len > 0.0f ? 1.0f / sqrtf(len) : 0.0f);
            for (r = 0; r < 4; r++) {
                o->d1[r] = dot * kk[r] + aa[r];
            }
        }
        if (tex != 0) {
            for (r = 0; r < 3; r++) {
                ev[r] = e2[r] - pw[r];
            }
            dot = (ev[0] * nw[0] + ev[1] * nw[1] + ev[2] * nw[2]) * f;
            for (r = 0; r < 3; r++) {
                o->t[n][r] = dot * nw[r] - ev[r];
            }
            o->t[n][3] = 1.0f;
        }
    }
    dev->dstats.skw_eval_draws++;
    dev->dstats.skw_eval_vertices += m;
}

// vtx2: d3d8_skin_eval's colour 1 and reflection made straight into the draw's words (words_from_outputs's layout:
// count words a vertex, colour 1's word at d1_at, the reflection's at t_at: kind D3D8_EVAL_SPHERE its direction for GX
// in three words, sphere_direction_fast's; D3D8_EVAL_ST its sphere map's (s, t), d3d8_sphere_st_fast's), the outputs
// not written and not read again. The same operations on the same numbers in the same order, so the same words to
// the bit: each key's rows and normal matrix side by side (one key a vertex read from one place), the constants read
// once a draw, the rows' sums written out (the Wii's -O2 keeps a loop of three a loop), the root sqrtf's inline
// (wl_sqrtf_exact: correctly rounded, as newlib's and sqrtss), and colour 1's bytes byte01's (the Wii: by paired
// singles, color_column_paired's)
// pv3: 128 bytes a key, so that a vertex's key is found by a shift, not a multiply (mulli: three cycles on Broadway,
// twice a vertex), aligned so that a key never straddles two cache lines more than it must
// skin3: on the Wii, a draw neither blended nor of blended normals has its key's rows 0 and 1 side by side, each
// column a pair (`p`), so that a vertex's world position and normal take them two rows at a time by paired singles
// (eval_rows_paired): ps_muls0 and ps_add are fmuls' and fadds' roundings, in the scalar sums' order, so the same
// words. The switch "d3d8skin3old": the scalar sums (`s`), as before
typedef union SkEvalKey {
    struct {
        float a[3][4]; // (its world rows: g_eval_wa's)
        float n[3][3]; // (its normal matrix: dev->lit.normals[dev->split.matrix[key]])
    } s;
    struct {
        float a01[4][2]; // (rows 0 and 1 of a, column by column)
        float n01[3][2]; // (... of n)
        float a2[4], n2[3];
    } p;
    float pad[32]; // (pv3: 128 bytes)
} SkEvalKey;
static SkEvalKey g_eval_key[D3D8_SKIN_KEYS] __attribute__((aligned(32)));
_Static_assert(sizeof(SkEvalKey) == 128, "pv3: a key's 128 bytes");

#if defined(__wii__)
enum { EVAL_PAIRED = 1 };
// a vertex's world position's rows 0 and 1 (pw01: the pair, pw0 its first) and its normal's (nw01) from its key's
// paired columns: (a00 p0 + a01 p1) + a02 p2 + a03 as the scalar sums make them, two rows at once (ps_muls0: each row's
// column times p's component, ps_add the sums in their order); pw1 and nw1 the pairs' second by ps_merge11. The pairs
// stay in the block (a spill keeps ps0 alone); the work in f2 to f7 (volatile), the results where the compiler puts
// them (its own single-precision operations fill both slots of any register: a pair written there is no different)
static inline void eval_rows_paired(const SkEvalKey *e, float p0, float p1, float p2, float n0, float n1, float n2,
                                    float *pw0, float *pw1, float *nw0, float *nw1) {
    float x0, x1, y0, y1;

    __asm__("psq_l %[x0], 0(%[k]), 0, 0\n\t"
            "psq_l 2, 8(%[k]), 0, 0\n\t"
            "psq_l 3, 16(%[k]), 0, 0\n\t"
            "psq_l 4, 24(%[k]), 0, 0\n\t"
            "psq_l %[y0], 32(%[k]), 0, 0\n\t"
            "psq_l 6, 40(%[k]), 0, 0\n\t"
            "psq_l 7, 48(%[k]), 0, 0\n\t"
            "ps_muls0 %[x0], %[x0], %[p0]\n\t"
            "ps_muls0 2, 2, %[p1]\n\t"
            "ps_muls0 %[y0], %[y0], %[n0]\n\t"
            "ps_muls0 6, 6, %[n1]\n\t"
            "ps_add %[x0], %[x0], 2\n\t"
            "ps_muls0 3, 3, %[p2]\n\t"
            "ps_add %[y0], %[y0], 6\n\t"
            "ps_muls0 7, 7, %[n2]\n\t"
            "ps_add %[x0], %[x0], 3\n\t"
            "ps_add %[y0], %[y0], 7\n\t"
            "ps_add %[x0], %[x0], 4\n\t"
            "ps_merge11 %[x1], %[x0], %[x0]\n\t"
            "ps_merge11 %[y1], %[y0], %[y0]"
            : [x0] "=&f"(x0), [x1] "=&f"(x1), [y0] "=&f"(y0), [y1] "=&f"(y1)
            : [k] "b"(e), [p0] "f"(p0), [p1] "f"(p1), [p2] "f"(p2), [n0] "f"(n0), [n1] "f"(n1), [n2] "f"(n2),
              "m"(*e)
            : "fr2", "fr3", "fr4", "fr6", "fr7");
    *pw0 = x0;
    *pw1 = x1;
    *nw0 = y0;
    *nw1 = y1;
}
#else
enum { EVAL_PAIRED = 0 };
#endif

#if defined(__wii__)
// colour 1's word at w: k dot + a by pairs (fmuls and fadds' roundings, ka: k0..k3, a0..a3, then color_column_paired's
// 255, 1/2 and 0, 8 bytes aligned), then color_column_paired's bytes through GQR6 (u8): byte01's. f1 to f5 alone, as
// color_column_paired (a callee-saved register's second slot is not saved by the prologue's stfd)
static inline void eval_color_word(float dot, const float *ka, uint32_t *w) {
    __asm__ volatile("psq_l 1, 0(%[ka]), 0, 0\n\t"
                     "psq_l 2, 8(%[ka]), 0, 0\n\t"
                     "psq_l 3, 16(%[ka]), 0, 0\n\t"
                     "psq_l 4, 24(%[ka]), 0, 0\n\t"
                     "ps_muls0 1, 1, %[dot]\n\t"
                     "ps_muls0 2, 2, %[dot]\n\t"
                     "ps_add 1, 1, 3\n\t"
                     "ps_add 2, 2, 4\n\t"
                     "psq_l 3, 32(%[ka]), 0, 0\n\t"
                     "psq_l 4, 40(%[ka]), 0, 0\n\t"
                     "psq_l 5, 48(%[ka]), 0, 0\n\t"
                     "ps_mul 1, 1, 3\n\t"
                     "ps_mul 2, 2, 3\n\t"
                     "ps_add 1, 1, 4\n\t"
                     "ps_add 2, 2, 4\n\t"
                     "ps_sel 1, 1, 1, 5\n\t"
                     "ps_sel 2, 2, 2, 5\n\t"
                     "psq_st 1, 0(%[w]), 0, 6\n\t"
                     "psq_st 2, 2(%[w]), 0, 6"
                     :
                     : [ka] "b"(ka), [dot] "f"(dot), [w] "b"(w)
                     : "fr1", "fr2", "fr3", "fr4", "fr5", "memory");
}
#else
// ... byte01's bytes of k dot + a (program.c's color_word, its byte01: fsel on PowerPC)
static inline uint8_t eval_byte(float v) {
    float f = v * 255.0f + 0.5f;

#if defined(__powerpc__) || defined(__PPC__)
    {
        float zero = 0.0f, top = 255.0f, past;

        __asm__("fsel %0,%1,%1,%2" : "=f"(f) : "f"(f), "f"(zero));
        past = f - top;
        __asm__("fsel %0,%1,%2,%3" : "=f"(f) : "f"(past), "f"(top), "f"(f));
    }
#else
    f = f > 0.0f ? f : 0.0f;
    f = f < 255.0f ? f : 255.0f;
#endif
    return (uint8_t)f;
}

static inline void eval_color_word(float dot, const float *ka, uint32_t *w) {
    const float c0 = dot * ka[0] + ka[4], c1 = dot * ka[1] + ka[5], c2 = dot * ka[2] + ka[6], c3 = dot * ka[3] + ka[7];

    *w = (uint32_t)eval_byte(c0) << 24 | (uint32_t)eval_byte(c1) << 16 | (uint32_t)eval_byte(c2) << 8 | eval_byte(c3);
}
#endif

// (the float's own store: program.c's put_f)
typedef float __attribute__((may_alias)) SkEvalFloatWord;
static inline void eval_put(uint32_t *w, float f) {
    *(SkEvalFloatWord *)w = f;
}

void d3d8_skin_eval_words(WlD3d8Device *dev, uint32_t m, bool d1, uint32_t tex, uint32_t *words, uint32_t count,
                          uint32_t d1_at, uint32_t t_at, unsigned t_kind) {
    static const unsigned sel[3] = {0u, 1u, 3u};
    const D3d8ApproxShape *s = &dev->vs->shape.approx;
    const D3d8ProgramShape *shape = &dev->vs->shape;
    const WlXboxVshWorldPosition *w = &dev->vs->program->world;
    const float(*c)[4] = (const float(*)[4])dev->constants;
    const D3d8Skin *sk = &dev->skin;
    const D3d8Lit *lit = &dev->lit;
    const D3d8SkinBlend *b = &dev->blend;
    const bool blend = d3d8_blend_on(dev), blend_normal = blend && b->normal_draw == dev->draw;
    const float f = tex != 0 ? c[s->f][s->f_c] : 0.0f;
    const float e10 = c[s->d1_eye][0], e11 = c[s->d1_eye][1], e12 = c[s->d1_eye][2];
    const float e20 = c[s->eye][0], e21 = c[s->eye][1], e22 = c[s->eye][2];
    const float(*const in)[D3D8_REGS][4] = (const float(*)[D3D8_REGS][4])dev->inputs;
    const uint8_t *const slot = sk->slot;
    const unsigned reg = lit->reg, at0 = shape->blend_weight_at[0];
    const bool sphere = t_kind == D3D8_EVAL_SPHERE;
    float ka[14] __attribute__((aligned(8)));
    unsigned i, j, k, q;
    float v[3][3], vi[3][3];
    uint32_t x, *wv;

    for (i = 0; i < 4; i++) {
        ka[i] = c[s->k][i];
        ka[4 + i] = c[s->a][i];
    }
    ka[8] = ka[9] = 255.0f;
    ka[10] = ka[11] = 0.5f;
    ka[12] = ka[13] = 0.0f;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) {
            v[i][j] = c[w->constant[sel[i]]][j];
        }
    }
    if (!inverse3(v, vi)) {
        memset(vi, 0, sizeof vi); // (d3d8_lit_plan's normal matrices found it: not reached)
    }
    // skin3: the paired columns (EVAL_PAIRED: the Wii's) for a draw neither blended nor of blended normals
    const bool paired = EVAL_PAIRED && !blend && !blend_normal && !d3d8_skin3_old();

    // (each key's world rows, d3d8_skin_eval's, and its normal matrix beside them; a blend's each weight's change)
    for (k = 0; k < sk->keys; k++) {
        const float(*rows)[4] = blend ? (const float(*)[4])b->rows0[k] : sk->row[k];
        SkEvalKey *e = &g_eval_key[k];
        float ea[3][4];

        for (i = 0; i < 3; i++) {
            for (j = 0; j < 4; j++) {
                const float t = j == 3u ? 1.0f : 0.0f;

                ea[i][j] = vi[i][0] * (rows[sel[0]][j] - t * c[w->constant[sel[0]]][3]) +
                           vi[i][1] * (rows[sel[1]][j] - t * c[w->constant[sel[1]]][3]) +
                           vi[i][2] * (rows[sel[2]][j] - t * c[w->constant[sel[2]]][3]);
                for (q = 0; blend && q < b->weights; q++) {
                    const float(*d)[4] = (const float(*)[4])b->rowsd[k][q];

                    g_eval_wd[k][q][i][j] = vi[i][0] * d[sel[0]][j] + vi[i][1] * d[sel[1]][j] + vi[i][2] * d[sel[2]][j];
                }
            }
        }
        if (paired) {
            const float(*nm)[3] = (const float(*)[3])lit->normals[dev->split.matrix[k]];

            for (j = 0; j < 4; j++) {
                e->p.a01[j][0] = ea[0][j];
                e->p.a01[j][1] = ea[1][j];
                e->p.a2[j] = ea[2][j];
            }
            for (j = 0; j < 3; j++) {
                e->p.n01[j][0] = nm[0][j];
                e->p.n01[j][1] = nm[1][j];
                e->p.n2[j] = nm[2][j];
            }
            continue;
        }
        memcpy(e->s.a, ea, sizeof e->s.a);
        if (!blend_normal) {
            memcpy(e->s.n, lit->normals[dev->split.matrix[k]], sizeof e->s.n);
        }
    }
    // skin4: the words of an earlier frame's draw of the same keys, constants and vertices copied (skin_memo.c); a draw
    // neither blended nor of blended normals (their weights and normals are numbers of their own)
    D3d8SkinMemoDraw md;
    uint32_t cw[D3D8_SKIN_MEMO_CONSTS];
    const bool memo = !blend && !blend_normal && (d1 || tex != 0);

    memset(&md, 0, sizeof md);
    if (memo) {
        unsigned nc = 0;

        if (d1) {
            for (i = 0; i < 8; i++) {
                memcpy(&cw[nc++], &ka[i], sizeof cw[0]);
            }
            memcpy(&cw[nc++], &e10, sizeof cw[0]);
            memcpy(&cw[nc++], &e11, sizeof cw[0]);
            memcpy(&cw[nc++], &e12, sizeof cw[0]);
        }
        if (tex != 0) {
            memcpy(&cw[nc++], &e20, sizeof cw[0]);
            memcpy(&cw[nc++], &e21, sizeof cw[0]);
            memcpy(&cw[nc++], &e22, sizeof cw[0]);
            memcpy(&cw[nc++], &f, sizeof cw[0]);
        }
        md.m = m;
        md.d1_words = d1 ? 1u : 0u;
        md.t_words = tex == 0 ? 0u : sphere ? 3u : 2u;
        md.outs = md.d1_words + md.t_words;
        md.flags = (d1 ? 1u : 0u) | (tex != 0 ? 2u : 0u) | (sphere ? 4u : 0u) | (paired ? 8u : 0u);
        md.keys = sk->keys;
        md.consts = nc;
        md.key_words = (const uint32_t *)(const void *)g_eval_key;
        md.key_stride = sizeof g_eval_key[0] / sizeof(uint32_t);
        md.const_words = cw;
        md.slot = slot;
        md.reg = reg;
        md.words = words;
        md.count = count;
        md.d1_at = d1_at;
        md.t_at = t_at;
        if (d3d8_skin_memo_find(dev, &md)) {
            dev->dstats.skw_eval_draws++;
            dev->dstats.skw_eval_vertices += m;
            return;
        }
    }
    for (x = 0, wv = words; x < m; x++, wv += count) {
        const SkEvalKey *e = &g_eval_key[slot[x]];
        const float *p = in[x][D3D8_VSDE_POSITION];
        const float p0 = p[0], p1 = p[1], p2 = p[2];
        const float(*ra)[4] = (const float(*)[4])e->s.a;
        float a[3][4], nw0, nw1, nw2, pw0, pw1, pw2;

#if defined(__wii__)
        if (paired) {
            // (skin3: rows 0 and 1 by pairs, row 2 the scalar sums')
            const float *nv = in[x][reg];
            const float n0 = nv[0], n1 = nv[1], n2 = nv[2];

            eval_rows_paired(e, p0, p1, p2, n0, n1, n2, &pw0, &pw1, &nw0, &nw1);
            pw2 = e->p.a2[0] * p0 + e->p.a2[1] * p1 + e->p.a2[2] * p2 + e->p.a2[3];
            nw2 = e->p.n2[0] * n0 + e->p.n2[1] * n1 + e->p.n2[2] * n2;
            goto made;
        }
#endif
        if (blend) {
            // (d3d8_skin_eval's: the rows its weights' sums, the weights in their order)
            const unsigned key = slot[x];

            memcpy(a, e->s.a, sizeof a);
            for (q = 0; q < b->weights; q++) {
                const unsigned at = q == 0 ? at0 : shape->blend_weight_at[q];
                const float y = in[x][at / 4u][at % 4u];

                for (i = 0; i < 3; i++) {
                    for (j = 0; j < 4; j++) {
                        a[i][j] += y * g_eval_wd[key][q][i][j];
                    }
                }
            }
            ra = (const float(*)[4])a;
        }
        pw0 = ra[0][0] * p0 + ra[0][1] * p1 + ra[0][2] * p2 + ra[0][3];
        pw1 = ra[1][0] * p0 + ra[1][1] * p1 + ra[1][2] * p2 + ra[1][3];
        pw2 = ra[2][0] * p0 + ra[2][1] * p1 + ra[2][2] * p2 + ra[2][3];

        if (blend_normal) {
            nw0 = b->normal[x][0];
            nw1 = b->normal[x][1];
            nw2 = b->normal[x][2];
        } else {
            const float *nv = in[x][reg];
            const float n0 = nv[0], n1 = nv[1], n2 = nv[2];

            nw0 = e->s.n[0][0] * n0 + e->s.n[0][1] * n1 + e->s.n[0][2] * n2;
            nw1 = e->s.n[1][0] * n0 + e->s.n[1][1] * n1 + e->s.n[1][2] * n2;
            nw2 = e->s.n[2][0] * n0 + e->s.n[2][1] * n1 + e->s.n[2][2] * n2;
        }
#if defined(__wii__)
    made:
#endif
        if (d1) {
            const float ev0 = e10 - pw0, ev1 = e11 - pw1, ev2 = e12 - pw2;
            const float len = ev0 * ev0 + ev1 * ev1 + ev2 * ev2;
            const float dot = (ev0 * nw0 + ev1 * nw1 + ev2 * nw2) * (len > 0.0f ? 1.0f / wl_sqrtf_exact(len) : 0.0f);

            eval_color_word(dot, ka, wv + d1_at);
        }
        if (tex != 0) {
            const float ev0 = e20 - pw0, ev1 = e21 - pw1, ev2 = e22 - pw2;
            const float dot = (ev0 * nw0 + ev1 * nw1 + ev2 * nw2) * f;
            const float t0 = dot * nw0 - ev0, t1 = dot * nw1 - ev1, t2 = dot * nw2 - ev2;

            if (sphere) {
                // (sphere_direction_fast's)
                const float dd = t0 * t0 + t1 * t1 + t2 * t2;

                if (!(dd > 1.0e-30f && dd <= 3.4028235e38f)) {
                    wv[t_at] = wv[t_at + 1u] = wv[t_at + 2u] = 0u;
                } else {
                    const float r = d3d8_rsqrt(dd);

                    eval_put(&wv[t_at], t0 * r);
                    eval_put(&wv[t_at + 1u], -t1 * r);
                    eval_put(&wv[t_at + 2u], t2 * r);
                }
            } else {
                const float t[3] = {t0, t1, t2};
                float st[2];

                d3d8_sphere_st_fast(t, st);
                eval_put(&wv[t_at], st[0]);
                eval_put(&wv[t_at + 1u], st[1]);
            }
        }
    }
    if (memo) {
        d3d8_skin_memo_keep(dev, &md); // (skin4)
    }
    dev->dstats.skw_eval_draws++;
    dev->dstats.skw_eval_vertices += m;
}

