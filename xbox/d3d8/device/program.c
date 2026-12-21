// SPDX-License-Identifier: MIT
// xbox/d3d8/device: vertex programs. Each is run on the processor (xbox/gpu/vsh.h), by the code the title compiled
// ahead of time where it has the program (the generated table wl_xb_title_vsh_natives, found by the program's words'
// hashes: xbox/tools/xbox_vsh_codegen.c), else by the interpreter, and only for the outputs the draw reads
// (WL_XBOX_VSH_LIVE_*: the colours GX is sent, the coordinates of the stages it samples, the fog).
//
// A program whose clip-space position is an affine function of v0 alone (a rigid model's or the world's: four dp4s of
// v0, then the screen-space conversion) leaves its position to GX's transform unit, as xbox/gpu's translation does
// (nv2a_gx.c xf_prepare: read for the idea, not called): the program is run for probe vertices (the zero vector, X Y
// Z W, and X Y Z with w 1) once while it and the constants its position reads are the same, which gives the matrix
// rows exactly for a linear form of v0, and GX is sent v0 as fetched with the position matrix that makes the
// processor's (x w, y w, -w) in pixels (the screen-space conversion of c[-38] and c[-37] folded in, checked at the
// probes) and the depth a + b / w the program's z gives. The processor then runs the program for the other outputs.
// Not to the bit (the transform unit's arithmetic is its own: an edge's pixel may move); the switch "d3d8vshold"
// (wl_d3d8_set_vsh_old) keeps the way before.
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "wl/gfx/gfx_sqrt.h"
#include "wl/platform/gx_shadow.h"
#include "xbox/d3d8/device/d3d8_internal.h"

// the title's programs compiled ahead of time (generated: xbox/cmake/XboxTitle.cmake), as the runtime's translation
// finds them (xbox/runtime/nv2a_adapter.c); a build without them links
extern const WlXboxVshNative *wl_xb_title_vsh_natives(unsigned long *count) __attribute__((weak));
// the runtime's list of the programs a title draws with (xbox/runtime/devices.h): one not compiled ahead of time is
// appended to <hard disk folder>/vsh_programs.inc, as the translation route does; a build without the runtime links
extern void wl_xb_vsh_program_seen(const uint32_t *words, unsigned long count, bool native) __attribute__((weak));

enum {
    XF_MIN_VERTICES = 16, // fewer: the processor's (a glyph's quad: the probes and the matrix cost more than they save)
    PROBES = 8
};
enum { P_ZERO, P_X, P_Y, P_Z, P_W, P_X1, P_Y1, P_Z1 };
enum { WHY_SCREEN = 1, WHY_DEPTH, WHY_W };

void wl_d3d8_set_vsh_old(WlD3d8Device *dev, bool old) {
    if (dev != NULL) {
        dev->vsh_old = old;
        dev->probe.serial = 0;
    }
}

void wl_d3d8_set_vsh2_old(WlD3d8Device *dev, bool old) {
    if (dev != NULL) {
        dev->vsh2_old = old;
    }
}

void wl_d3d8_set_vsh3_old(WlD3d8Device *dev, bool old) {
    dev->vsh3_old = old;
}

void wl_d3d8_set_skin_old(WlD3d8Device *dev, bool old) {
    if (dev != NULL) {
        dev->skin_old = old;
    }
}

// The switch d3d8skinkeysold (wl_d3d8_set_skinkeys_old, every device's): a skinned draw of more keys than
// D3D8_SKIN_KEYS the processor's, as before (skin_blend_plan not tried)
static bool g_skinkeys_old;
void wl_d3d8_set_skinkeys_old(bool on) {
    g_skinkeys_old = on;
}

bool d3d8_skinkeys_old(void) {
    return g_skinkeys_old;
}

// The switch d3d8skin3old (wl_d3d8_set_skin3_old, every device's): a skinned draw of more than D3D8_SKIN_KEYS_OLD keys
// the processor's, as before (skin3: up to D3D8_SKIN_KEYS on GX's matrix palette); program_light.c's paired singles off
static bool g_skin3_old;
static uint32_t g_skin_keys_cap = D3D8_SKIN_KEYS;
void wl_d3d8_set_skin3_old(bool on) {
    if (on && !g_skin3_old) {
        WL_LOG_I(D3D8_TAG, "skinned draws of more than %u keys and the processor's colour 1 and reflections as before"
                           " (d3d8skin3old)", (unsigned)D3D8_SKIN_KEYS_OLD);
    }
    g_skin3_old = on;
    g_skin_keys_cap = on ? (uint32_t)D3D8_SKIN_KEYS_OLD : (uint32_t)D3D8_SKIN_KEYS;
}

bool d3d8_skin3_old(void) {
    return g_skin3_old;
}

// The switch d3d8rigidskinold (wl_d3d8_set_rigidskin_old, every device's): a skinned draw's vertices blended between
// their nodes by their own weights, as the program has them (rigid_snap not run)
static bool g_rigidskin_old;
void wl_d3d8_set_rigidskin_old(bool on) {
    if (on && !g_rigidskin_old) {
        WL_LOG_I(D3D8_TAG, "skinned draws' vertices blended between their nodes by their weights, as before"
                           " (d3d8rigidskinold)");
    }
    g_rigidskin_old = on;
}

// The switch d3d8skintexold (wl_d3d8_set_skintex_old, every device's): a matrix palette's sphere maps the processor's
// (s, t) and a skinned draw of more than ten matrices the processor's, as before
static bool g_skintex_old;
void wl_d3d8_set_skintex_old(bool on) {
    if (on && !g_skintex_old) {
        WL_LOG_I(D3D8_TAG, "skinned draws' sphere maps and draws of more than ten matrices as before (d3d8skintexold)");
    }
    g_skintex_old = on;
}

// The switch d3d8approxenvold (wl_d3d8_set_approxenv_old, every device's): a draw from the vertex buffer's arrays only
// as before (none lit by GX, no words made once from the vertices: d3d8_program_cached)
static bool g_approxenv_old;
void wl_d3d8_set_approxenv_old(bool on) {
    if (on && !g_approxenv_old) {
        WL_LOG_I(D3D8_TAG, "draws from the vertex buffers' arrays as before: none lit, no words made from the vertices"
                           " (d3d8approxenvold)");
    }
    g_approxenv_old = on;
}

// The switch d3d8spheremapold (wl_d3d8_set_spheremap_old, every device's): the eye's reflection about a normal the
// processor's at each vertex, as before (none made by GX's texgen from the normal in the camera's sphere map)
static bool g_spheremap_old;
void wl_d3d8_set_spheremap_old(bool on) {
    if (on && !g_spheremap_old) {
        WL_LOG_I(D3D8_TAG, "reflections the processor's at each vertex, as before (d3d8spheremapold)");
    }
    g_spheremap_old = on;
}

// The switch d3d8sphere2old (wl_d3d8_set_sphere2_old, every device's): a draw whose coordinates read constants (a point
// light's: D3d8ProgramShape.const_t) the processor's at each vertex, as before (none from the arrays' derived words)
static bool g_sphere2_old;
void wl_d3d8_set_sphere2_old(bool on) {
    if (on && !g_sphere2_old) {
        WL_LOG_I(D3D8_TAG, "coordinates that read constants the processor's at each vertex, as before (d3d8sphere2old)");
    }
    g_sphere2_old = on;
}

// The switch d3d8planmemoold (wl_d3d8_set_planmemo_old, every device's): the plans made as before (planmemo:
// program.c skin_plan's keys, program_light.c's slice and world positions, keyed.c's probes and tables)
static bool g_planmemo_old;
void wl_d3d8_set_planmemo_old(bool on) {
    if (on && !g_planmemo_old) {
        WL_LOG_I(D3D8_TAG, "the draws' plans made as before (d3d8planmemoold)");
    }
    g_planmemo_old = on;
}

bool d3d8_planmemo_old(void) {
    return g_planmemo_old;
}

// The switch d3d8vtx2old (wl_d3d8_set_vtx2_old, every device's): the per-vertex words made as before (vtx2)
static bool g_vtx2_old;
void wl_d3d8_set_vtx2_old(bool on) {
    if (on && !g_vtx2_old) {
        WL_LOG_I(D3D8_TAG, "the vertices' words made as before (d3d8vtx2old)");
    }
    g_vtx2_old = on;
}

bool d3d8_vtx2_old(void) {
    return g_vtx2_old;
}

// The switch d3d8pv3old (wl_d3d8_set_pv3_old, every device's): the per-vertex words made as before (pv3)
static bool g_pv3_old;
void wl_d3d8_set_pv3_old(bool on) {
    if (on && !g_pv3_old) {
        WL_LOG_I(D3D8_TAG, "the vertices' words made as before (d3d8pv3old)");
    }
    g_pv3_old = on;
}

bool d3d8_pv3_old(void) {
    return g_pv3_old;
}

// The switch d3d8plan3old (wl_d3d8_set_plan3_old, every device's): a skinned draw's keys' rows looked up and probed, and
// its matrices told apart, as before (plan3: rows_kept3, rows_probe3, skin_plan's pos_differs)
static bool g_plan3_old;
void wl_d3d8_set_plan3_old(bool on) {
    if (on && !g_plan3_old) {
        WL_LOG_I(D3D8_TAG, "skinned draws' keys' rows looked up and probed as before (d3d8plan3old)");
    }
    g_plan3_old = on;
}

// The switch d3d8words2old (wl_d3d8_set_words2_old, every device's): the vertices' words made as before (words2:
// a bumped reflection's colour and direction by pairs of vertices on the console, two words as fetched one move)
static bool g_words2_old;
void wl_d3d8_set_words2_old(bool on) {
    if (on && !g_words2_old) {
        WL_LOG_I(D3D8_TAG, "the vertices' words of reflections and inputs made as before (d3d8words2old)");
    }
    g_words2_old = on;
}

bool d3d8_words2_old(void) {
    return g_words2_old;
}

// ---- the program's shape ----------------------------------------------------------------------------

// an output component that is an affine function of v0 alone (or of nothing)
static bool of_v0(unsigned long d) {
    return (d & WL_XBOX_VSH_NOT_AFFINE) == 0 && (d & 0xFFFFul & ~1ul) == 0;
}

// an output's four components the same at every vertex (no input reaches them)
static bool of_none(const unsigned long d[4]) {
    return ((d[0] | d[1] | d[2] | d[3]) & 0xFFFFul) == 0;
}

// the components of the type the declaration streams v[r] with (0: not streamed)
static uint32_t streamed_components(const D3d8Decl *decl, unsigned r) {
    uint32_t i, n = 0;

    for (i = 0; i < decl->count; i++) {
        if (decl->el[i].reg == r) {
            n = decl->el[i].type == D3D8_VSDT_FLOAT2H ? 4u : (decl->el[i].type >> 4) & 0xFu;
        }
    }
    return (decl->regs >> r & 1u) ? n : 0u;
}

// the stages GX's texgen can make (D3d8ProgramShape.tg_*): (s, t) affine in one register other than v0 the
// declaration streams with one or two components (z 0 and w 1 at every vertex: GX's (s, t, 1, 1)), as
// wl_xbox_vsh_texgen_source finds them for a fused form; vsh3: or in v0 of at most three (w 1: GX's position (x, y,
// z, 1) as sent, before its matrix: tg_position, an xf draw's alone)
static void texgen_shape(const WlXboxVshProgram *program, const D3d8Decl *decl, const WlXboxVshDependencies *d,
                         D3d8ProgramShape *shape) {
    unsigned char regs[D3D8_VSH_KEY_ROWS];
    unsigned n, live = 0;
    int k;

    for (n = 0; n < D3D8_STAGES; n++) {
        unsigned long all = (d->t[n][0] | d->t[n][1]) & ~(unsigned long)WL_XBOX_VSH_READS_CONSTANT;
        unsigned r = 0, comps;

        if ((all & WL_XBOX_VSH_NOT_AFFINE) || (all & 0xFFFFul) == 0 || (all & (all - 1ul)) != 0) {
            continue;
        }
        while (!(all >> r & 1ul)) {
            r++;
        }
        comps = streamed_components(decl, r);
        if (comps < 1u || comps > (r == 0 ? 3u : 2u)) {
            continue;
        }
        shape->tg_position |= r == 0 ? (uint8_t)(1u << n) : 0u;
        shape->tg_stages |= (uint8_t)(1u << n);
        shape->tg_source[n] = (uint8_t)r;
        shape->tg_q_free |= (d->t[n][3] & (0xFFFFul | WL_XBOX_VSH_NOT_AFFINE)) == 0 ? (uint8_t)(1u << n) : 0u;
        live |= (unsigned)WL_XBOX_VSH_LIVE_T0 << n;
    }
    k = live != 0 ? wl_xbox_vsh_live_constants(program, live, regs, D3D8_VSH_KEY_ROWS) : 0;
    shape->tg_key_rows = (int8_t)(k < 0 ? -1 : k);
    if (k > 0) {
        memcpy(shape->tg_key, regs, (size_t)k);
    }
}

// approxenv: the coordinates and colours (D3d8ProgramShape.static_t, static_c) no constant register and no register the
// declaration does not stream (the current values, SetVertexData's) reaches: each vertex's own, the same at every draw
// of the same vertices (a component the declaration's type lacks is the fetch's 0 or 1: vertex.c element)
static void static_shape(const WlXboxVshProgram *program, const D3d8Decl *decl, D3d8ProgramShape *shape) {
    const unsigned long other = (unsigned long)WL_XBOX_VSH_READS_CONSTANT | (0xFFFFul & ~(unsigned long)decl->regs);
    WlXboxVshDependencies d;
    unsigned n;

    wl_xbox_vsh_analyze_constants(program, &d);
    for (n = 0; n < D3D8_STAGES; n++) {
        if (((d.t[n][0] | d.t[n][1] | d.t[n][2] | d.t[n][3]) & other) == 0) {
            shape->static_t |= (uint8_t)(1u << n);
        }
    }
    shape->static_c = (uint8_t)((((d.d0[0] | d.d0[1] | d.d0[2] | d.d0[3]) & other) == 0 ? 1u : 0u) |
                                (((d.d1[0] | d.d1[1] | d.d1[2] | d.d1[3]) & other) == 0 ? 2u : 0u));
}

// sphere2: the coordinates (D3d8ProgramShape.const_t) that read constants but no register the declaration does not
// stream, the constants by direct reads (a point light's: its vector c - v0 into a cube map, the tangent frame and a
// volume): the same at every draw of the same vertices while the constants each reads (const_key[n]) are the same; of
// them const_vz, those whose r reads v0 alone, affinely (a volume's slice: its vertices' mean r, from v0's array)
static void const_shape(const WlXboxVshProgram *program, const D3d8Decl *decl, D3d8ProgramShape *shape) {
    const unsigned long other = 0xFFFFul & ~(unsigned long)decl->regs, rc = (unsigned long)WL_XBOX_VSH_READS_CONSTANT;
    const unsigned long na = (unsigned long)WL_XBOX_VSH_NOT_AFFINE;
    unsigned char regs[D3D8_VSH_KEY_ROWS];
    WlXboxVshDependencies d;
    unsigned n;
    int k;

    wl_xbox_vsh_analyze_constants(program, &d);
    for (n = 0; n < D3D8_STAGES; n++) {
        const unsigned long all = d.t[n][0] | d.t[n][1] | d.t[n][2] | d.t[n][3];

        if ((all & other) != 0 || (all & rc) == 0 || (shape->static_t >> n & 1u)) {
            continue;
        }
        k = wl_xbox_vsh_live_constants(program, (unsigned)WL_XBOX_VSH_LIVE_T0 << n, regs, D3D8_VSH_KEY_ROWS);
        if (k <= 0) {
            continue; // (read by a0, or more rows than the key holds)
        }
        shape->const_t |= (uint8_t)(1u << n);
        shape->const_vz |= (d.t[n][2] & (na | 0xFFFFul)) == 1ul ? (uint8_t)(1u << n) : 0u;
        shape->const_rows[n] = (uint8_t)k;
        memcpy(shape->const_key[n], regs, (size_t)k);
    }
}

// spheremap: the eye's reflection about a streamed normal register (D3d8ProgramShape.sm_*), by the analysis: a bumped
// reflection's tangent frame (T1..T3's z one register's alone, affinely, no constant; their w v0's and the constants',
// affinely: checked by probes when compiled, sm_frame_check), or a coordinate whose x, y and z each read v0, that
// register and the constants, not affinely (checked by probes at the draw: sm_reflect_check)
static void sm_shape(const WlXboxVshProgram *program, const D3d8Decl *decl, D3d8ProgramShape *shape) {
    const unsigned long na = (unsigned long)WL_XBOX_VSH_NOT_AFFINE, rc = (unsigned long)WL_XBOX_VSH_READS_CONSTANT;
    WlXboxVshDependencies d;
    unsigned long n = 0;
    unsigned k, c, r;
    bool frame = true;

    wl_xbox_vsh_analyze_constants(program, &d);
    n = d.t[1][2];
    for (k = 1; k < D3D8_STAGES; k++) {
        frame = frame && d.t[k][2] == n && (d.t[k][3] & ~rc) == 1ul;
    }
    for (r = 1; frame && r < 16u; r++) {
        if (n == 1ul << r && (decl->regs >> r & 1u)) {
            shape->sm_frame = 1;
            shape->sm_normal = (uint8_t)r;
            return;
        }
    }
    for (k = 0; k < D3D8_STAGES; k++) {
        for (r = 1; r < 16u; r++) {
            const unsigned long want = na | rc | 1ul | 1ul << r;

            for (c = 0; c < 3u && (d.t[k][c] & (na | rc | 0xFFFFul)) == want; c++) {
            }
            if (c == 3u && (decl->regs >> r & 1u) && (shape->sm_normal == 0 || shape->sm_normal == r)) {
                shape->sm_reflect |= (uint8_t)(1u << k);
                shape->sm_normal = (uint8_t)r;
            }
        }
    }
}

// the tangent frame's shape checked (sm_shape): two probes, T1..T3's z the normal's x, y and z, their w (c - v0) for
// any constants (zero here)
static bool sm_frame_check(WlD3d8Device *dev, const WlXboxVshProgram *program, unsigned r) {
    static const float zero[WL_XBOX_VSH_CONSTANT_COUNT][4];
    static const float pv[2][4] = {{0.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 2.0f, 3.0f, 1.0f}};
    static const float pn[2][4] = {{0.25f, -0.5f, 0.75f, 1.0f}, {-0.5f, 0.125f, 0.5f, 1.0f}};
    float in[2][WL_XBOX_VSH_INPUT_COUNT][4];
    WlXboxVshOutput out[2];
    unsigned i, k;

    memset(in, 0, sizeof in);
    for (i = 0; i < 2u; i++) {
        memcpy(in[i][0], pv[i], sizeof pv[i]);
        memcpy(in[i][r], pn[i], sizeof pn[i]);
    }
    wl_xbox_vsh_run_batch(program, zero, (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])in, 2, 1.0f, out,
                          (WL_XBOX_VSH_LIVE_T0 << 1) | (WL_XBOX_VSH_LIVE_T0 << 2) | (WL_XBOX_VSH_LIVE_T0 << 3), dev->work);
    for (k = 0; k < 3u; k++) {
        for (i = 0; i < 2u; i++) {
            if (out[i].t[1 + k][2] != pn[i][k] || fabsf(out[i].t[1 + k][3] + pv[i][k]) > 1e-5f) {
                return false;
            }
        }
    }
    return true;
}

static void blend_shape(const WlXboxVshProgram *program, D3d8ProgramShape *shape); // (skinkeys: below)

// a skinned program's shape (D3d8ProgramShape.skin): its clip-space position an affine function of v0 once the other
// registers it reads (one or two, streamed: a node's index the position reads its rows by through a0, a weight it
// multiplies them by) are taken as the same at every vertex, the screen-space position of nothing else
static void skin_shape(const WlXboxVshProgram *program, const D3d8Decl *decl, const WlXboxVshDependencies *d,
                       D3d8ProgramShape *shape) {
    WlXboxVshDependencies u;
    unsigned long regs = 0;
    unsigned c, r, n = 0;

    if (!d->clip_captured) {
        return;
    }
    for (c = 0; c < 4; c++) {
        regs |= d->clip[c] & 0xFFFFul;
    }
    if (!(regs & 1ul)) {
        return;
    }
    regs &= ~1ul;
    for (r = 1; r < 16u; r++) {
        if (regs >> r & 1ul) {
            n++;
            if (!(decl->regs >> r & 1u)) {
                return;
            }
        }
    }
    if (n == 0 || n > 2u) {
        return;
    }
    wl_xbox_vsh_analyze_uniform(program, regs, &u);
    if (!u.clip_captured) {
        return;
    }
    for (c = 0; c < 4; c++) {
        if (!of_v0(u.clip[c]) || (c < 3 && (d->position[c] & 0xFFFFul & ~1ul & ~regs) != 0)) {
            return;
        }
    }
    // (the key's words: the components the declaration streams of each register; the others the same everywhere)
    for (r = 1; r < 16u; r++) {
        unsigned comps = regs >> r & 1ul ? streamed_components(decl, r) : 0u;

        for (c = 0; c < comps && c < 4u; c++) {
            shape->skin_at[shape->skin_words++] = (uint8_t)(4u * r + c);
        }
    }
    if (shape->skin_words == 0) {
        return;
    }
    // (padded to 4 or 8 words with copies of the last: skin_keys's loops of a constant count)
    while (shape->skin_words != 4u && shape->skin_words != 8u) {
        shape->skin_at[shape->skin_words] = shape->skin_at[shape->skin_words - 1u];
        shape->skin_words++;
    }
    shape->skin = D3D8_VSH_XF_CLIP;
    shape->skin_regs = (uint16_t)regs;
    blend_shape(program, shape); // (skinkeys)
}

// skinkeys: the key words a0 is made from (the nodes' indices) and the rest (the weights), from which input words each
// temporary's components are made (an over-estimate: every component of every operand the instruction reads); none
// where no word reaches a0, none is left, or the weights are more than D3D8_BLEND_WEIGHTS. skin_blend_plan checks at
// the draw that the position is affine in the weights.
enum { MAC_NOP = 0, MAC_MOV = 1, MAC_MUL, MAC_ADD, MAC_MAD, MAC_DP3, MAC_DPH, MAC_DP4, MAC_DST, MAC_MIN, MAC_MAX,
       MAC_SLT, MAC_SGE, MAC_ARL };
enum { ILU_NOP = 0, MUX_TEMPORARY = 1, MUX_INPUT = 2 };

static uint64_t operand_words(const WlXboxVshInstruction *in, const WlXboxVshOperand *o, const uint64_t (*temp)[4],
                              uint64_t a0) {
    uint64_t w = in->relative ? a0 : 0u; // (a constant read by a0: made from a0's words)
    unsigned c;

    for (c = 0; c < 4; c++) {
        if (o->mux == MUX_TEMPORARY && o->index < 16u) {
            w |= temp[o->index][o->swizzle[c] & 3u];
        } else if (o->mux == MUX_INPUT && in->input < 16u) {
            w |= 1ull << (4u * in->input + (o->swizzle[c] & 3u));
        }
    }
    return w;
}

static void blend_shape(const WlXboxVshProgram *program, D3d8ProgramShape *shape) {
    uint64_t temp[16][4], a0 = 0, index = 0; // (a0's words now; every word an arl read)
    unsigned i, j, c, n = 0;

    memset(temp, 0, sizeof temp);
    shape->blend = 0;
    shape->blend_weights = 0;
    for (i = 0; i < program->count; i++) {
        const WlXboxVshInstruction *in = &program->instructions[i];
        const unsigned mac = in->mac;
        uint64_t m = 0, l;

        if (mac != MAC_NOP) {
            // (the operands each operation reads: A; A and B; A and C (add); A, B and C (mad))
            m = operand_words(in, &in->operands[0], (const uint64_t (*)[4])temp, a0);
            if (mac != MAC_MOV && mac != MAC_ARL && mac != MAC_ADD) {
                m |= operand_words(in, &in->operands[1], (const uint64_t (*)[4])temp, a0);
            }
            if (mac == MAC_ADD || mac == MAC_MAD) {
                m |= operand_words(in, &in->operands[2], (const uint64_t (*)[4])temp, a0);
            }
        }
        l = in->ilu != ILU_NOP ? operand_words(in, &in->operands[2], (const uint64_t (*)[4])temp, a0) : 0u;
        if (mac == MAC_ARL) {
            a0 = m;
            index |= m;
        } else if (mac != MAC_NOP && in->temporary < 16u) {
            for (c = 0; c < 4; c++) {
                temp[in->temporary][c] = (in->mac_mask & (8u >> c)) ? m : temp[in->temporary][c];
            }
        }
        if (in->ilu != ILU_NOP) {
            const unsigned t = mac != MAC_NOP ? 1u : in->temporary;

            for (c = 0; c < 4 && t < 16u; c++) {
                temp[t][c] = (in->ilu_mask & (8u >> c)) ? l : temp[t][c];
            }
        }
    }
    for (j = 0; j < shape->skin_words; j++) {
        const unsigned at = shape->skin_at[j];

        if (index >> at & 1u) {
            for (c = 0; c < n && shape->blend_at[c] != at; c++) {
            }
            if (c == n) {
                if (n == 4u) {
                    return;
                }
                shape->blend_at[n++] = (uint8_t)at;
            }
        } else {
            for (c = 0; c < shape->blend_weights && shape->blend_weight_at[c] != at; c++) {
            }
            if (c == shape->blend_weights) {
                if (c == D3D8_BLEND_WEIGHTS) {
                    shape->blend_weights = 0;
                    return;
                }
                shape->blend_weight_at[shape->blend_weights++] = (uint8_t)at;
            }
        }
    }
    if (n == 0 || shape->blend_weights == 0) {
        return;
    }
    for (; n < 4u; n++) {
        shape->blend_at[n] = shape->blend_at[n - 1u];
    }
    shape->blend = 1;
}

static void shape_of(const WlXboxVshProgram *program, const D3d8Decl *decl, D3d8ProgramShape *shape) {
    WlXboxVshDependencies d;
    unsigned char regs[D3D8_VSH_KEY_ROWS];
    unsigned c;
    int n;

    memset(shape, 0, sizeof *shape);
    // (the colours and the fog no vertex's own input reaches, the registers the declaration does not stream the
    // same at every vertex of a draw: made once a draw)
    wl_xbox_vsh_analyze_uniform(program, ~(unsigned long)decl->regs & 0xFFFFul, &d);
    shape->uniform = (uint16_t)((of_none(d.d0) ? WL_XBOX_VSH_LIVE_D0 : 0u) | (of_none(d.d1) ? WL_XBOX_VSH_LIVE_D1 : 0u) |
                                ((d.fog & 0xFFFFul) == 0 ? WL_XBOX_VSH_LIVE_FOG : 0u));
    wl_xbox_vsh_analyze(program, &d);
    texgen_shape(program, decl, &d, shape);
    d3d8_lit_shape(program, decl, &shape->lit); // (skinlight: colour 0 by GX's lighting, program_light.c)
    static_shape(program, decl, shape);
    const_shape(program, decl, shape); // (sphere2: coordinates of the vertex and constants)
    sm_shape(program, decl, shape); // (spheremap: the eye's reflection about a normal)
    d3d8_approx_shape(program, shape);          // (approxskin: colour 1 and a reflection by GX, program_light.c)
    if (d.clip_captured) {
        // (the screen-space position a function of the clip-space one: v0's alone too)
        for (c = 0; c < 4; c++) {
            if (!of_v0(d.clip[c]) || (c < 3 && (d.position[c] & 0xFFFFul & ~1ul) != 0)) {
                skin_shape(program, decl, &d, shape);
                if (shape->skin == 0) {
                    d3d8_keyed_shape(program, decl, &shape->keyed); // (particles: keyed by one register, keyed.c)
                }
                return;
            }
        }
        shape->xf = D3D8_VSH_XF_CLIP;
    } else {
        for (c = 0; c < 3; c++) {
            if (!of_v0(d.position[c])) {
                return;
            }
        }
        shape->xf = D3D8_VSH_XF_SCREEN;
    }
    n = wl_xbox_vsh_live_constants(program, WL_XBOX_VSH_LIVE_POSITION, regs, D3D8_VSH_KEY_ROWS);
    shape->key_rows = (int8_t)(n < 0 ? -1 : n);
    if (n > 0) {
        memcpy(shape->key, regs, (size_t)n);
    }
}

void d3d8_program_compile(WlD3d8Device *dev, const uint32_t *instructions, uint32_t count, WlD3d8VertexShader *vs) {
    const WlXboxVshNative *natives = NULL;
    unsigned long native_count = 0;

    if (!dev->vsh_old && wl_xb_title_vsh_natives != NULL) {
        natives = wl_xb_title_vsh_natives(&native_count);
    }
    wl_xbox_vsh_compile(instructions, count, natives, native_count, vs->program);
    vs->program->serial = ++dev->vsh_serial != 0 ? dev->vsh_serial : ++dev->vsh_serial;
    dev->dstats.vsh_programs++;
    dev->dstats.vsh_native += vs->program->native != NULL ? 1u : 0u;
    if (wl_xb_vsh_program_seen != NULL) {
        wl_xb_vsh_program_seen(instructions, count, vs->program->native != NULL);
    }
    if (dev->vsh_old) {
        memset(&vs->shape, 0, sizeof vs->shape);
    } else {
        shape_of(vs->program, &vs->decl, &vs->shape);
    }
    if (vs->shape.sm_frame && !sm_frame_check(dev, vs->program, vs->shape.sm_normal)) {
        vs->shape.sm_frame = 0;
        vs->shape.sm_normal = vs->shape.sm_reflect != 0 ? vs->shape.sm_normal : 0u;
    }
    if (vs->shape.sm_normal != 0) {
        WL_LOG_D(D3D8_TAG, "vertex program %08lx: the eye's reflection about v%u (%s%x): GX's texgen from it (spheremap)",
                 vs->program->hash, (unsigned)vs->shape.sm_normal, vs->shape.sm_frame ? "a tangent frame, " : "coordinates ",
                 (unsigned)vs->shape.sm_reflect);
    }
    WL_LOG_D(D3D8_TAG, "vertex program %08lx (%u instructions): %s, position %s", vs->program->hash, (unsigned)count,
             vs->program->native != NULL ? "compiled ahead of time" : "interpreted",
             vs->shape.xf == D3D8_VSH_XF_CLIP     ? "affine (clip space)"
             : vs->shape.xf == D3D8_VSH_XF_SCREEN ? "affine (screen)"
             : vs->shape.skin != 0                ? "skinned (GX's matrix palette)"
                                                  : "the processor's");
    if (vs->shape.lit.kind != D3D8_LIT_NONE) {
        WL_LOG_D(D3D8_TAG, "vertex program %08lx: colour 0 GX's lighting's (%u lights, normal v%u by %s)",
                 vs->program->hash, (unsigned)vs->program->light.count, (unsigned)vs->shape.lit.reg,
                 vs->shape.lit.kind == D3D8_LIT_INPUT  ? "itself"
                 : vs->shape.lit.kind == D3D8_LIT_ROWS ? "constant rows"
                                                       : "the world position's rows");
    }
    if (vs->shape.keyed.ok) {
        WL_LOG_I(D3D8_TAG, "vertex program %08lx: keyed by v%u (%u words), %u affine components (particles: keyed.c)",
                 vs->program->hash, (unsigned)vs->shape.keyed.key, (unsigned)vs->shape.keyed.key_words,
                 (unsigned)vs->shape.keyed.vars);
    }
    if (vs->shape.approx.d1 || vs->shape.approx.reflect) {
        WL_LOG_D(D3D8_TAG, "vertex program %08lx: colour 1 %s, the eye's reflection in coordinates %x (approxskin)",
                 vs->program->hash, vs->shape.approx.d1 ? "the eye's highlight" : "not of the shape",
                 (unsigned)vs->shape.approx.reflect);
    }
}

// ---- the probes ---------------------------------------------------------------------------------------

// (words compared as memcmp compares them, inline: a float's bits)
typedef uint32_t d3d8_word __attribute__((may_alias));
static inline bool same_words(const void *a, const void *b, unsigned words) {
    const d3d8_word *x = (const d3d8_word *)a, *y = (const d3d8_word *)b;
    uint32_t d = 0;
    unsigned i;

    for (i = 0; i < words; i++) {
        d |= x[i] ^ y[i];
    }
    return d == 0;
}

// whether the constants the position reads are those the kept probes p were made with
static bool probe_kept(const WlD3d8Device *dev, const D3d8ProgramProbe *p, const WlXboxVshProgram *program,
                       const D3d8ProgramShape *shape) {
    int i;

    if (p->serial != program->serial || shape->key_rows < 0) {
        return false;
    }
    for (i = 0; i < shape->key_rows; i++) {
        if (dev->plan_old ? memcmp(p->key[i], dev->constants[shape->key[i]], sizeof p->key[i]) != 0
                          : !same_words(p->key[i], dev->constants[shape->key[i]], 4u)) {
            return false;
        }
    }
    return true;
}

// the screen-space position the program gives at a probe the standard conversion's: clip.xyz / w times c[-38] plus
// c[-37] (the XDK's screen-space tail; SetViewport's constants, device.c)
static bool screen_standard_at(const WlD3d8Device *dev, const float *clip, const float *position) {
    const float *s = dev->constants[WL_XBOX_VSH_CONSTANT_BIAS - 38], *t = dev->constants[WL_XBOX_VSH_CONSTANT_BIAS - 37];
    float w = clip[3];
    unsigned c;

    for (c = 0; c < 3; c++) {
        float want = clip[c] * s[c] / w + t[c], got = position[c];

        if (!(fabsf(got - want) <= 1e-4f * (fabsf(got) + fabsf(want)) + 1e-3f)) {
            return false;
        }
    }
    return true;
}

static bool screen_standard(const WlD3d8Device *dev, const WlXboxVshOutput *o) {
    return screen_standard_at(dev, o->clip, o->position);
}

static void probe_make(WlD3d8Device *dev, D3d8ProgramProbe *p, const WlXboxVshProgram *program,
                       const D3d8ProgramShape *shape) {
    static const float probe[PROBES][4] = {
        {0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f, 1.0f}};
    float inputs[PROBES][WL_XBOX_VSH_INPUT_COUNT][4];
    WlXboxVshOutput o[PROBES];
    float rows[4][4], zs = dev->zscale;
    const float *s = dev->constants[WL_XBOX_VSH_CONSTANT_BIAS - 38], *t = dev->constants[WL_XBOX_VSH_CONSTANT_BIAS - 37];
    unsigned n, r, c, checked = 0;
    int i;

    dev->dstats.vsh_probes++;
    memset(p, 0, sizeof *p);
    p->serial = program->serial;
    for (i = 0; i < shape->key_rows; i++) {
        memcpy(p->key[i], dev->constants[shape->key[i]], sizeof p->key[i]);
    }
    // (the other inputs 0: the position reads v0 alone)
    memset(inputs, 0, sizeof inputs);
    for (n = 0; n < PROBES; n++) {
        memcpy(inputs[n][0], probe[n], sizeof probe[n]);
    }
    wl_xbox_vsh_run_batch(program, (const float (*)[4])dev->constants, (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])inputs,
                          PROBES, 1.0f, o, WL_XBOX_VSH_LIVE_POSITION, dev->work);
    if (shape->xf == D3D8_VSH_XF_SCREEN) {
        // (the screen-space position itself affine: x and y in pixels, the depth by the depth buffer's scale; GX's
        // orthographic, as the processor's draw of a w of 1)
        for (r = 0; r < 3; r++) {
            float k = r == 2 ? 1.0f / zs : 1.0f;

            for (c = 0; c < 3; c++) {
                p->pos[r][c] = (o[P_X + c].position[r] - o[P_ZERO].position[r]) * k;
            }
            p->pos[r][3] = o[P_W].position[r] * k;
        }
        p->pos[2][3] -= 1.0f;
        p->ok = true;
        return;
    }
    for (r = 0; r < 4; r++) {
        for (c = 0; c < 3; c++) {
            rows[r][c] = o[P_X + c].clip[r] - o[P_ZERO].clip[r];
        }
        rows[r][3] = o[P_W].clip[r];
    }
    for (n = P_W; n < PROBES; n++) {
        if (fabsf(o[n].clip[3]) > 1e-6f) {
            if (!screen_standard(dev, &o[n])) {
                p->why = WHY_SCREEN;
                return;
            }
            checked++;
        }
    }
    if (checked < 2) {
        // (the probes' w 0, as a camera at the model's origin gives: two points the rows put at w 1 and 2 instead)
        float big = 0.0f;
        unsigned k = 0;

        for (c = 0; c < 3; c++) {
            if (fabsf(rows[3][c]) > big) {
                big = fabsf(rows[3][c]);
                k = c;
            }
        }
        if (big > 0.0f) {
            memset(inputs, 0, 2 * sizeof inputs[0]);
            for (n = 0; n < 2; n++) {
                inputs[n][0][3] = 1.0f;
                inputs[n][0][(k + 1u) % 3u] = (float)n;
                inputs[n][0][k] = (1.0f + (float)n - rows[3][3] - rows[3][(k + 1u) % 3u] * (float)n) / rows[3][k];
            }
            wl_xbox_vsh_run_batch(program, (const float (*)[4])dev->constants,
                                  (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])inputs, 2, 1.0f, o,
                                  WL_XBOX_VSH_LIVE_POSITION, dev->work);
            for (n = 0; n < 2; n++) {
                if (fabsf(o[n].clip[3]) > 1e-6f) {
                    if (!screen_standard(dev, &o[n])) {
                        p->why = WHY_SCREEN;
                        return;
                    }
                    checked++;
                }
            }
        }
    }
    if (checked < 2) {
        p->why = WHY_SCREEN;
        return;
    }
    if (rows[3][0] == 0.0f && rows[3][1] == 0.0f && rows[3][2] == 0.0f) {
        // (w the same at every vertex: x, y and the depth affine on the screen, GX's orthographic)
        float w = rows[3][3];

        if (!(w > 0.0f)) {
            p->why = WHY_W;
            return;
        }
        for (c = 0; c < 4; c++) {
            p->pos[0][c] = rows[0][c] * s[0] / w;
            p->pos[1][c] = rows[1][c] * s[1] / w;
            p->pos[2][c] = rows[2][c] * s[2] / w / zs;
        }
        p->pos[0][3] += t[0];
        p->pos[1][3] += t[1];
        p->pos[2][3] += t[2] / zs - 1.0f;
        p->ok = true;
        return;
    }
    {
        // the clip-space z alpha w + beta at every vertex (as a perspective's or an orthographic projection's is),
        // so the depth (z / w s + t) / zscale is a + b / w (draw.c's depth_of_w on the matrix's rows)
        float big = 0.0f, alpha, beta;
        unsigned k = 0;

        for (c = 0; c < 3; c++) {
            if (fabsf(rows[3][c]) > big) {
                big = fabsf(rows[3][c]);
                k = c;
            }
        }
        alpha = rows[2][k] / rows[3][k];
        for (c = 0; c < 4; c++) {
            big = fabsf(rows[2][c]) > big ? fabsf(rows[2][c]) : big;
            big = fabsf(rows[3][c]) > big ? fabsf(rows[3][c]) : big;
        }
        for (c = 0; c < 3; c++) {
            // (within the rows' rounding: a matrix the title multiplied in floats, its translation among its terms,
            // leaves each element a few ulps of the largest off: a10's camera's z of its y 2.8e-6 from alpha w's
            // with a translation of 56.5)
            if (fabsf(rows[2][c] - alpha * rows[3][c]) > 1e-6f * big * (1.0f + fabsf(alpha))) {
                p->why = WHY_DEPTH;
                return;
            }
        }
        beta = rows[2][3] - alpha * rows[3][3];
        p->a = (s[2] * alpha + t[2]) / zs;
        p->b = s[2] * beta / zs;
        // (x w, y w, -w) in pixels: x = clip.x / w s.x + t.x
        for (c = 0; c < 4; c++) {
            p->pos[0][c] = rows[0][c] * s[0] + rows[3][c] * t[0];
            p->pos[1][c] = rows[1][c] * s[1] + rows[3][c] * t[1];
            p->pos[2][c] = -rows[3][c];
        }
        p->perspective = true;
        p->ok = true;
    }
}

// a perspective's near and far planes from its depth a + b / w (draw.c's planes)
static void planes(float a, float b, float *n, float *f) {
    if (b < 0.0f && a > 0.0f) {
        *n = -b / a;
        *f = a > 1.0f + 1e-7f ? -b / (a - 1.0f) : *n * 1e7f;
    } else {
        *n = 0.0f;
        *f = 1.0f;
    }
}

// ---- plan: the plans kept ----------------------------------------------------------------------
// A plan is a function of the program, the constants it reads and (a skinned program's key) the key registers: kept, it
// is found again rather than probed. The constants' generation (WlD3d8Device.cgen, moved by any constant set to another
// value) tells a plan made since no constant moved without comparing them; else a rigid program's probes compare the
// constants its position reads, as before, and a skinned program's keys (whose position reads its constants by a0) are
// made again. GX is sent what it was sent before. The switch "d3d8planold" (wl_d3d8_set_plan_old) keeps the way before:
// one program's probes, compared at each draw, and every key of a skinned draw probed.

static const float g_skin_points[4][4] = {
    {0.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f, 1.0f}};

void wl_d3d8_set_plan_old(WlD3d8Device *dev, bool old) {
    if (dev != NULL) {
        dev->plan_old = old;
        dev->probe.serial = 0;
        d3d8_plan_forget(dev);
    }
}

void d3d8_plan_forget(WlD3d8Device *dev) {
    D3d8Plan *pl = dev->plan;
    unsigned k;

    dev->s2_serial = 0; // (sphere2: the constant key's memo, kept by the generation)
    if (pl == NULL) {
        return;
    }
    for (k = 0; k < D3D8_PROBES_KEPT; k++) {
        pl->probes[k].serial = 0;
    }
    for (k = 0; k < D3D8_PLAN_TABLES; k++) {
        pl->tables[k].serial = 0;
    }
}

// the kept plans (made at the first; NULL: the switch, or no memory: the way before)
static D3d8Plan *plan_get(WlD3d8Device *dev) {
    D3d8Plan *pl = dev->plan;
    unsigned n;

    if (pl != NULL || dev->plan_old) {
        return pl;
    }
    pl = calloc(1, sizeof *pl);
    if (pl != NULL) {
        for (n = 0; n < D3D8_PLAN_LANES; n++) {
            memcpy(pl->in[n][D3D8_VSDE_POSITION], g_skin_points[n % 4u], sizeof g_skin_points[0]);
        }
    }
    dev->plan = pl;
    return pl;
}

// the program's probes for the draw: kept (by the constants' generation, or the constants its position reads
// compared), else made in the least recently used's place
static const D3d8ProgramProbe *probe_of(WlD3d8Device *dev, const WlXboxVshProgram *program,
                                        const D3d8ProgramShape *shape) {
    D3d8Plan *pl = plan_get(dev);
    unsigned k, least = 0;

    if (pl == NULL) {
        if (!probe_kept(dev, &dev->probe, program, shape)) {
            probe_make(dev, &dev->probe, program, shape);
        }
        return &dev->probe;
    }
    for (k = 0; k < D3D8_PROBES_KEPT; k++) {
        D3d8ProgramProbe *p = &pl->probes[k];

        if (p->serial == program->serial) {
            if (pl->probe_cgen[k] == dev->cgen) {
                dev->dstats.plan_probes_same++;
            } else if (probe_kept(dev, p, program, shape)) {
                dev->dstats.plan_probes_compared++;
            } else {
                probe_make(dev, p, program, shape);
            }
            pl->probe_cgen[k] = dev->cgen;
            pl->probe_used[k] = ++pl->used;
            return p;
        }
        least = pl->probe_used[k] < pl->probe_used[least] ? k : least;
    }
    probe_make(dev, &pl->probes[least], program, shape);
    pl->probe_cgen[least] = dev->cgen;
    pl->probe_used[least] = ++pl->used;
    return &pl->probes[least];
}

// ---- a skinned program's position: GX's matrix palette ----------------------------------------------------
// A skinned program (a character's, a weapon's: a node's rows read by a0 from v[i]'s index, times v[j]'s weight, one
// node or two blended) makes a clip-space position that is an affine function of v0 for each value of the registers its
// position reads besides v0 (skin_shape). The draw's vertices are grouped by those values (the keys: a hash of their
// words), each key's position matrix made from four probes of v0 ((0,0,0,1), X, Y and Z with w 1) run with that key's
// registers (the compiled program's four positions at once, wl_xbox_vsh_run_positions), the matrix the processor's
// (x w, y w, -w) in pixels as probe_make makes it, and the distinct matrices loaded as GX's position matrices 0..9
// (its matrix palette: the GC/Wii SDK's skinning, GXLoadPosMtxImm(m, GX_PNMTX0 + 3 k) and each vertex's
// GX_VA_PNMTXIDX: wl_gx_direct_position_matrices, WlGxDirectLayout.matrix_index). Two keys whose matrices come out
// the same (a node at weight 1 with any second node at weight 0) take one. GX then makes the position, the processor
// the program's other outputs alone (as for a rigid program's: the position's instructions not run). A draw of more
// matrices than GX's ten is sent in pieces of ten (skintex: D3d8SkinSplit, draw.c emit_split, d3d8_skin_piece; the
// switch "d3d8skintexold" leaves it the processor's). A draw with more keys than D3D8_SKIN_KEYS, or whose probes are not
// of the standard form (the screen-space tail of c[-38] and c[-37], a depth a + b / w the same for every key, a
// perspective), stays the processor's. Not to the bit (GX's arithmetic; an edge's pixel may move); the switch
// "d3d8skinold" keeps the way before.

enum { SKIN_PROBES = 4 };

// each vertex's key (sk->slot[i]: its index among sk->key), from the words the shape names (shape.skin_at: the
// components the declaration streams of the key registers; the others the same at every vertex); false: more than
// D3D8_SKIN_KEYS of them (skin3: g_skin_keys_cap). A vertex whose words are its predecessor's takes its key without a
// look-up (a mesh's neighbours mostly share their nodes).
_Static_assert(D3D8_SKIN_HASH == 1u << 8 && D3D8_SKIN_KEYS < D3D8_SKIN_HASH && D3D8_SKIN_KEYS < 255,
               "skin_keys takes the hash's top 8 bits, a key + 1 a byte");

// (nw, 4 or 8, a constant: its loops unrolled)
// (ahead, plan: the key words' lines of the vertex eight on asked for, dcbt: the fetch wrote m vertices of 256 bytes,
// more than the data cache holds)
static inline __attribute__((always_inline)) bool skin_keys_n(WlD3d8Device *dev, uint32_t m, const uint8_t *at_words,
                                                              const unsigned nw, bool ahead, uint32_t *count) {
    D3d8Skin *sk = &dev->skin;
    const uint32_t (*in)[D3D8_REGS * 4] = (const uint32_t (*)[D3D8_REGS * 4])(const void *)dev->inputs;
    // (litplan: the tables and the words' places in registers, not read again after each byte stored)
    uint8_t *const slot = sk->slot, *const hash = sk->hash;
    uint32_t (*const key)[D3D8_SKIN_KEY_WORDS] = sk->key, *const first = sk->first;
    uint32_t i, keys = 0, last = 0, k[D3D8_SKIN_KEY_WORDS], prev[D3D8_SKIN_KEY_WORDS];
    unsigned j, at[D3D8_SKIN_KEY_WORDS];
    // (the addresses only: dcbt past the inputs' end does nothing)
    uintptr_t line0 = (uintptr_t)(const void *)in + 8u * sizeof in[0] + 4u * at_words[0];
    uintptr_t line1 = (uintptr_t)(const void *)in + 8u * sizeof in[0] + 4u * at_words[nw - 1u];

    for (j = 0; j < nw; j++) {
        at[j] = at_words[j];
        prev[j] = 0;
    }
    memset(hash, 0, sizeof sk->hash);
    for (i = 0; i < m; i++) {
        uint32_t diff = i == 0 ? 1u : 0u, h = 0, e;

        if (ahead) {
            __builtin_prefetch((const void *)line0);
            __builtin_prefetch((const void *)line1);
            line0 += sizeof in[0];
            line1 += sizeof in[0];
        }
        for (j = 0; j < nw; j++) {
            k[j] = in[i][at[j]];
            diff |= k[j] ^ prev[j];
        }
        if (diff == 0) {
            slot[i] = (uint8_t)last;
            continue;
        }
        for (j = 0; j < nw; j++) {
            h = (h + k[j]) * 0x9E3779B1u;
            prev[j] = k[j];
        }
        for (h >>= 32 - 8; (e = hash[h]) != 0; h = (h + 1u) & (D3D8_SKIN_HASH - 1u)) {
            const uint32_t *w = key[e - 1u];

            for (j = 0, diff = 0; j < nw; j++) {
                diff |= w[j] ^ k[j];
            }
            if (diff == 0) {
                break;
            }
        }
        if (e == 0) {
            if (keys == g_skin_keys_cap) {
                return false;
            }
            for (j = 0; j < nw; j++) {
                key[keys][j] = k[j];
            }
            first[keys] = i;
            e = hash[h] = (uint8_t)++keys;
        }
        last = e - 1u;
        slot[i] = (uint8_t)last;
    }
    *count = keys;
    return true;
}

static __attribute__((noinline)) bool skin_keys(WlD3d8Device *dev, uint32_t m, const D3d8ProgramShape *shape,
                                               uint32_t *count) {
    // (the words padded to 4 or 8 with copies of the last: the same keys, equal or not)
    const bool ahead = !dev->plan_old;

    return shape->skin_words == 4u ? skin_keys_n(dev, m, shape->skin_at, 4u, ahead, count)
                                   : skin_keys_n(dev, m, shape->skin_at, 8u, ahead, count);
}

// planmemo2: skin_keys_n's keys and slots with, where `snap`, rigid_apply's snap of the one weight at float wa made in
// the same pass (each vertex's weight snapped before its words are read: the words skin_keys_n reads after
// rigid_apply's pass), the snap's count kept as rigid_apply keeps it; a draw of more than D3D8_SKIN_KEYS keys has the
// rest of its weights snapped before it fails
typedef uint32_t pm_word __attribute__((may_alias));
static void rigid_apply(WlD3d8Device *dev, uint32_t m);
// rigid_apply's snap of one weight x (rigid_check's: in [-1/1024, 1 + 1/1024], not a NaN) on its bits b: x >= 1 - x is
// x >= 0.5 there (1 - x exact from 0.5 up, above x below it), and a float's bits as an int32 ordered as its value
// (negative ones below 0); its count's x != the snap's, -0 not counted (b & 0x7FFFFFFF the snap's then)
#define PM_SNAP(b) ((int32_t)(b) >= 0x3F000000 ? 0x3F800000u : 0u)
// ... and of a draw of one weight, on the bits (else rigid_apply's)
static void rigid_apply2(WlD3d8Device *dev, uint32_t m) {
    const D3d8ProgramShape *shape = &dev->vs->shape;
    pm_word *v = (pm_word *)(void *)&dev->inputs[0][0][0] + shape->blend_weight_at[0];
    uint32_t i, moved = 0;

    if (shape->blend_weights != 1u) {
        rigid_apply(dev, m);
        return;
    }
    for (i = 0; i < m; i++, v += D3D8_REGS * 4u) {
        const uint32_t b = *v, want = PM_SNAP(b);

        moved += (b & 0x7FFFFFFFu) != want ? 1u : 0u;
        *v = want;
    }
    dev->dstats.rs_draws++;
    dev->dstats.rs_vertices += m;
    dev->dstats.rs_moved += moved;
}
static inline __attribute__((always_inline)) bool skin_keys_n2(WlD3d8Device *dev, uint32_t m, const uint8_t *at_words,
                                                               const unsigned nw, bool ahead, const bool snap,
                                                               unsigned wa, uint32_t *count) {
    D3d8Skin *sk = &dev->skin;
    float *const fin = &dev->inputs[0][0][0];
    const pm_word *const win = (const pm_word *)(const void *)fin;
    const uint32_t stride = D3D8_REGS * 4u;
    uint8_t *const slot = sk->slot, *const hash = sk->hash;
    uint32_t (*const key)[D3D8_SKIN_KEY_WORDS] = sk->key, *const first = sk->first;
    uint32_t i, keys = 0, last = 0, moved = 0, k[D3D8_SKIN_KEY_WORDS], prev[D3D8_SKIN_KEY_WORDS];
    unsigned j, at[D3D8_SKIN_KEY_WORDS];
    bool ok = true;
    uintptr_t line0 = (uintptr_t)(const void *)fin + 8u * stride * 4u + 4u * at_words[0];
    uintptr_t line1 = (uintptr_t)(const void *)fin + 8u * stride * 4u + 4u * at_words[nw - 1u];

    for (j = 0; j < nw; j++) {
        at[j] = at_words[j];
        prev[j] = 0;
    }
    if (m != 0) {
        // (vertex 0 a key of its own: its first word as the loop will read it, complemented, the predecessor's)
        prev[0] = ~(snap && at[0] == wa ? PM_SNAP(win[wa]) : win[at[0]]);
    }
    memset(hash, 0, sizeof sk->hash);
    for (i = 0; i < m; i++) {
        const pm_word *const w = win + i * stride;
        uint32_t diff = 0, h = 0, e;

        if (ahead) {
            __builtin_prefetch((const void *)line0);
            __builtin_prefetch((const void *)line1);
            line0 += stride * 4u;
            line1 += stride * 4u;
        }
        if (snap) {
            pm_word *const v = (pm_word *)(void *)(fin + i * stride + wa);
            const uint32_t b = *v, want = PM_SNAP(b);

            moved += (b & 0x7FFFFFFFu) != want ? 1u : 0u;
            *v = want;
        }
        for (j = 0; j < nw; j++) {
            k[j] = w[at[j]];
            diff |= k[j] ^ prev[j];
        }
        if (diff == 0) {
            slot[i] = (uint8_t)last;
            continue;
        }
        for (j = 0; j < nw; j++) {
            h = (h + k[j]) * 0x9E3779B1u;
            prev[j] = k[j];
        }
        for (h >>= 32 - 8; (e = hash[h]) != 0; h = (h + 1u) & (D3D8_SKIN_HASH - 1u)) {
            const uint32_t *kw = key[e - 1u];

            for (j = 0, diff = 0; j < nw; j++) {
                diff |= kw[j] ^ k[j];
            }
            if (diff == 0) {
                break;
            }
        }
        if (e == 0) {
            if (keys == g_skin_keys_cap) {
                ok = false;
                break;
            }
            for (j = 0; j < nw; j++) {
                key[keys][j] = k[j];
            }
            first[keys] = i;
            e = hash[h] = (uint8_t)++keys;
        }
        last = e - 1u;
        slot[i] = (uint8_t)last;
    }
    if (snap) {
        // (failed at vertex i, snapped: the rest snapped as rigid_apply snaps them)
        for (i = ok ? m : i + 1u; i < m; i++) {
            pm_word *const v = (pm_word *)(void *)(fin + i * stride + wa);
            const uint32_t b = *v, want = PM_SNAP(b);

            moved += (b & 0x7FFFFFFFu) != want ? 1u : 0u;
            *v = want;
        }
        dev->dstats.rs_draws++;
        dev->dstats.rs_vertices += m;
        dev->dstats.rs_moved += moved;
    }
    *count = keys;
    return ok;
}

// the draw's keys (skin_keys'), the weights snapped first where `snap` (rigid_check's D3D8_PM_RS_SNAP): in the same pass
// where the shape has one weight (Halo's), else by rigid_apply's pass before
static __attribute__((noinline)) bool skin_keys2(WlD3d8Device *dev, uint32_t m, const D3d8ProgramShape *shape,
                                                bool snap, uint32_t *count) {
    const bool ahead = !dev->plan_old;
    const unsigned wa = shape->blend_weight_at[0];

    if (snap && shape->blend_weights != 1u) {
        rigid_apply(dev, m);
        snap = false;
    }
    if (shape->skin_words == 4u) {
        return snap ? skin_keys_n2(dev, m, shape->skin_at, 4u, ahead, true, wa, count)
                    : skin_keys_n2(dev, m, shape->skin_at, 4u, ahead, false, 0, count);
    }
    return snap ? skin_keys_n2(dev, m, shape->skin_at, 8u, ahead, true, wa, count)
                : skin_keys_n2(dev, m, shape->skin_at, 8u, ahead, false, 0, count);
}

// ---- planmemo2: the plans' per-vertex work kept by the draw's source ----------------------------------
// The work a plan does at each vertex that reads the vertices alone (rigid_snap's check, skin_keys' keys and slots,
// keyed.c's keys and slots, d3d8_lit_plan's unit normals) gave the same at 95-99% of a30's skinned and keyed draws:
// Halo's characters and grass, the same buffers drawn every frame. It is kept by the draw's source: the vertex shader
// (its serial: its declaration and shape), the draw's first vertex (d3d8_plan_source, draw.c's hook) and count, and
// each stream's bytes of the draw's vertices, those bytes under the runtime's write watch (as fetchcache.c's). An entry
// is first only seen (the watch armed, its flags made); its slots and keys are kept at its next draw if its bytes did
// not change in between (a buffer written every frame costs a watch and no copy), in a pool of PM_POOL bytes of the
// device's memory taken in turn (an entry whose bytes the pool gave again is made again). A draw found kept copies its
// slots and keys and takes its checks' outcome instead of making them: the work's own results, GX sent the same.
// Without a watch (the host without a frame limit, tests without one) nothing is kept. The switch "d3d8planmemoold"
// keeps nothing.
enum { PM_ENTRIES = 160, PM_BUCKETS = 512, PM_POOL = 65536, PM_SPANS = 4 };
_Static_assert(PM_ENTRIES < 255, "an entry + 1 in a bucket's byte");
enum { PM_SEEN = 1, PM_KEPT = 2, PM_UNWATCHED = 3 };
typedef struct PmEntry {
    uint32_t hash, serial, lo, m, kind, spans, stage, flags;
    uint32_t span_va[PM_SPANS], span_bytes[PM_SPANS], stamp[PM_SPANS];
    D3d8WatchKept kept; // watchask: its "not written" kept (d3d8_watch_kept; gen 0: none)
    uint32_t off, lap, words, keys; // (kept: m slots at the pool's byte off of lap `lap`, then `words` words)
} PmEntry;
struct D3d8PlanKept {
    PmEntry e[PM_ENTRIES];
    uint8_t bucket[PM_BUCKETS]; // (an entry + 1 by its hash; 0 none)
    uint32_t next;              // (the entry made next: the oldest)
    uint32_t head, lap;         // (the pool's next byte and its lap)
    uint8_t *pool;
};

void d3d8_plan_source(WlD3d8Device *dev, uint32_t lo) {
    dev->pm_lo = lo;
    dev->pm_draw = dev->draw;
}

void d3d8_pm_free(WlD3d8Device *dev) {
    if (dev->pm != NULL) {
        d3d8_mem_put(dev, dev->pm->pool);
        d3d8_mem_put(dev, dev->pm);
        dev->pm = NULL;
    }
    dev->pm_cur = -1;
}

static struct D3d8PlanKept *pm_get(WlD3d8Device *dev) {
    struct D3d8PlanKept *c = dev->pm;

    if (c == NULL) {
        c = d3d8_mem_get(dev, sizeof *c, true);
        if (c == NULL) {
            return NULL;
        }
        memset(c, 0, sizeof *c);
        c->pool = d3d8_mem_get(dev, PM_POOL, true);
        if (c->pool == NULL) {
            d3d8_mem_put(dev, c);
            return NULL;
        }
        c->lap = 1;
        dev->pm = c;
    }
    return c;
}

// whether an entry's kept bytes are still the pool's (not given to a later entry)
static inline bool pm_pool_ok(const struct D3d8PlanKept *c, const PmEntry *e) {
    return e->lap == c->lap || (e->lap + 1u == c->lap && e->off >= c->head);
}

// the draw's entry (made, only seen, where there is none), *state: 1 kept, 0 seen before and unchanged, -1 just made or
// found changed (its flags none); NULL: no source, no watch over it, no memory
static PmEntry *pm_entry(WlD3d8Device *dev, uint32_t m, uint32_t kind, int *state) {
    const WlD3d8Memory *mem = &dev->cfg.mem;
    const D3d8Decl *decl = d3d8_decl_current(dev);
    const uint32_t lo = dev->pm_lo, serial = dev->vs->program->serial;
    uint32_t va[PM_SPANS], bytes[PM_SPANS], spans = 0, s, h;
    struct D3d8PlanKept *c;
    PmEntry *e;
    unsigned b;

    *state = -1;
    if (dev->pm_draw != dev->draw || lo == D3D8_PLAN_NO_SOURCE || dev->ska != NULL || mem->watch == NULL ||
        mem->written == NULL || m == 0 || d3d8_planmemo_old()) {
        return NULL;
    }
    for (s = 0; s < D3D8_STREAMS; s++) {
        if (decl->streams >> s & 1u) {
            const uint32_t sva = dev->stream[s].va, stride = dev->stream[s].stride;
            const uint64_t first = (uint64_t)sva + (uint64_t)lo * stride;

            if (spans == PM_SPANS || sva == 0 || stride == 0 || first + (uint64_t)m * stride > 0x100000000ull) {
                return NULL;
            }
            va[spans] = (uint32_t)first;
            bytes[spans++] = m * stride;
        }
    }
    if (spans == 0 || (c = pm_get(dev)) == NULL) {
        return NULL;
    }
    h = serial * 0x9E3779B1u ^ lo * 0x85EBCA77u ^ m * 0xC2B2AE3Du ^ kind;
    for (s = 0; s < spans; s++) {
        h = (h ^ va[s]) * 0x27D4EB2Fu;
    }
    b = (h >> 16) % PM_BUCKETS;
    e = c->bucket[b] != 0 ? &c->e[c->bucket[b] - 1u] : NULL;
    if (e != NULL && e->stage != 0 && e->hash == h && e->serial == serial && e->lo == lo && e->m == m &&
        e->kind == kind && e->spans == spans && memcmp(e->span_va, va, 4u * spans) == 0 &&
        memcmp(e->span_bytes, bytes, 4u * spans) == 0) {
        if (e->stage == PM_UNWATCHED) {
            return NULL; // (its bytes not watched: nothing kept while it lasts)
        }
        // (watchask: not asked again while its "not written" is kept; its ranges the draw's, compared above)
        if (!d3d8_watch_spans(dev, spans, va, bytes, e->stamp, &e->kept)) {
            if (e->stage == PM_KEPT && !pm_pool_ok(c, e)) {
                e->stage = PM_SEEN; // (its bytes the pool's again: kept again by this draw)
            }
            *state = e->stage == PM_KEPT ? 1 : 0;
            return e;
        }
        // (changed: watched again, nothing kept, its flags none)
        dev->dstats.pm_changed++;
    } else {
        e = &c->e[c->next];
        if (e->stage != 0 && c->bucket[(e->hash >> 16) % PM_BUCKETS] == c->next + 1u) {
            c->bucket[(e->hash >> 16) % PM_BUCKETS] = 0;
        }
        c->bucket[b] = (uint8_t)(c->next + 1u);
        c->next = (c->next + 1u) % PM_ENTRIES;
        e->hash = h;
        e->serial = serial;
        e->lo = lo;
        e->m = m;
        e->kind = kind;
        e->spans = spans;
        memcpy(e->span_va, va, 4u * spans);
        memcpy(e->span_bytes, bytes, 4u * spans);
    }
    e->stage = PM_SEEN;
    e->flags = 0;
    e->kept.gen = 0;
    for (s = 0; s < spans; s++) {
        e->stamp[s] = mem->watch(mem->ctx, va[s], bytes[s]);
        if (e->stamp[s] == 0) {
            e->stage = PM_UNWATCHED; // (not watched: nothing kept)
            return NULL;
        }
    }
    return e;
}

int d3d8_pm_find(WlD3d8Device *dev, uint32_t m, uint32_t kind, D3d8PmView *v) {
    int state;
    PmEntry *e = pm_entry(dev, m, kind, &state);

    dev->pm_cur = e != NULL ? (int32_t)(e - dev->pm->e) : -1;
    dev->pm_cur_draw = dev->draw;
    if (e == NULL) {
        return -1;
    }
    v->flags = e->flags;
    if (state == 1) {
        v->slot = dev->pm->pool + e->off;
        v->data = (const uint32_t *)(const void *)(dev->pm->pool + e->off + ((m + 3u) & ~3u));
        v->words = e->words;
        v->keys = e->keys;
        dev->dstats.pm_kept_draws++;
        dev->dstats.pm_kept_vertices += m;
    }
    return state;
}

// the draw's entry (NULL: none for a draw of m vertices)
static PmEntry *pm_cur(const WlD3d8Device *dev, uint32_t m) {
    PmEntry *e;

    if (dev->pm == NULL || dev->pm_cur < 0 || dev->pm_cur_draw != dev->draw) {
        return NULL;
    }
    e = &dev->pm->e[dev->pm_cur];
    return (e->stage == PM_SEEN || e->stage == PM_KEPT) && e->m == m ? e : NULL;
}

void d3d8_pm_keep(WlD3d8Device *dev, uint32_t m, const uint8_t *slot, const uint32_t *data, uint32_t words,
                  uint32_t keys, uint32_t flags) {
    struct D3d8PlanKept *c = dev->pm;
    PmEntry *e = pm_cur(dev, m);
    const uint32_t at = (m + 3u) & ~3u, need = at + 4u * words;

    if (e == NULL || e->stage != PM_SEEN || need > PM_POOL) {
        return;
    }
    if (c->head + need > PM_POOL) {
        c->head = 0;
        c->lap++;
    }
    e->off = c->head;
    e->lap = c->lap;
    c->head += need;
    memcpy(c->pool + e->off, slot, m);
    memcpy(c->pool + e->off + at, data, 4u * words);
    e->words = words;
    e->keys = keys;
    e->flags |= flags;
    e->stage = PM_KEPT;
    dev->dstats.pm_made++;
}

uint32_t d3d8_pm_flags(const WlD3d8Device *dev, uint32_t m) {
    const PmEntry *e = pm_cur(dev, m);

    return e != NULL ? e->flags : 0u;
}

void d3d8_pm_set_flags(WlD3d8Device *dev, uint32_t m, uint32_t flags) {
    PmEntry *e = pm_cur(dev, m);

    if (e != NULL) {
        e->flags |= flags;
    }
}

// whether the shape's weights are streamed (rigid_check's outcome then the bytes' alone)
static bool pm_weights_streamed(WlD3d8Device *dev) {
    const D3d8ProgramShape *shape = &dev->vs->shape;
    const uint32_t regs = d3d8_decl_current(dev)->regs;
    unsigned j;

    for (j = 0; j < shape->blend_weights && j < D3D8_BLEND_WEIGHTS; j++) {
        if (!(regs >> (shape->blend_weight_at[j] / 4u) & 1u)) {
            return false;
        }
    }
    return true;
}

// a skinned draw's kept work (d3d8_program_plan's find) and its snap to make
typedef struct PmSkin {
    int state;
    D3d8PmView v;
    bool snap;
} PmSkin;

// skin_keys' slots and keys: kept (the slots and each key's first vertex copied, the weights snapped by rigid_apply's
// pass), else made (skin_keys2: the snap in the same pass) and kept where the draw's bytes were seen unchanged
static bool pm_skin_keys(WlD3d8Device *dev, uint32_t m, const PmSkin *ps, uint32_t *count) {
    D3d8Skin *sk = &dev->skin;

    if (ps->state == 1 && ps->v.words == ps->v.keys && ps->v.keys <= g_skin_keys_cap) {
        memcpy(sk->slot, ps->v.slot, m);
        memcpy(sk->first, ps->v.data, 4u * ps->v.keys);
        if (ps->snap) {
            rigid_apply2(dev, m);
        }
        *count = ps->v.keys;
        return true;
    }
    if (!skin_keys2(dev, m, &dev->vs->shape, ps->snap, count)) {
        return false;
    }
    if (ps->state == 0) {
        d3d8_pm_keep(dev, m, sk->slot, sk->first, *count, *count, 0);
    }
    return true;
}

// a key's clip-space rows (clip = rows (v0, 1)) from its probes' clip-space and screen-space positions (v0 the four
// points), and whether those are the standard conversion's (*checked: the probes that had a w to check with)
static bool rows_from(const WlD3d8Device *dev, const float (*clips)[4], const float (*positions)[4], float rows[4][4],
                      unsigned *checked) {
    unsigned n, r, c;

    for (n = 0; n < SKIN_PROBES; n++) {
        if (fabsf(clips[n][3]) > 1e-6f) {
            if (!screen_standard_at(dev, clips[n], positions[n])) {
                return false;
            }
            (*checked)++;
        }
    }
    for (r = 0; r < 4; r++) {
        for (c = 0; c < 3; c++) {
            rows[r][c] = clips[1u + c][r] - clips[0][r];
        }
        rows[r][3] = clips[0][r];
    }
    return true;
}

// a key's clip-space rows from its first vertex's registers (rows_from)
static bool skin_rows(WlD3d8Device *dev, uint32_t vertex, float rows[4][4], unsigned *checked) {
    const float(*points)[4] = g_skin_points;
    const WlXboxVshProgram *program = dev->vs->program;
    float clips[SKIN_PROBES][4], positions[SKIN_PROBES][4];
    unsigned n;

    if (!wl_xbox_vsh_run_positions(program, (const float (*)[4])dev->constants,
                                   (const float (*)[4])dev->inputs[vertex], points, clips, positions)) {
        // (the interpreter's: the key's registers with each probe's v0)
        float inputs[SKIN_PROBES][WL_XBOX_VSH_INPUT_COUNT][4];
        WlXboxVshOutput o[SKIN_PROBES];

        for (n = 0; n < SKIN_PROBES; n++) {
            memcpy(inputs[n], dev->inputs[vertex], sizeof inputs[n]);
            memcpy(inputs[n][D3D8_VSDE_POSITION], points[n], sizeof points[n]);
        }
        wl_xbox_vsh_run_batch(program, (const float (*)[4])dev->constants,
                              (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])inputs, SKIN_PROBES, 1.0f, o,
                              WL_XBOX_VSH_LIVE_POSITION, dev->work);
        for (n = 0; n < SKIN_PROBES; n++) {
            memcpy(clips[n], o[n].clip, sizeof clips[n]);
            memcpy(positions[n], o[n].position, sizeof positions[n]);
        }
    }
    return rows_from(dev, (const float (*)[4])clips, (const float (*)[4])positions, rows, checked);
}

// plan: the rows of table t's entries e[0..n-1], each the key's whose first vertex is vertex[i] (t->rows, t->checked):
// by the program's four-positions function where it has one, else the keys' probes run D3D8_PLAN_LANES at a time
// (four keys a batch: the interpreter's steps, or the compiled batch's call, shared) from inputs of v0 and the key's
// registers alone (the position reads nothing else of a vertex; the others 0)
static void rows_probe(WlD3d8Device *dev, D3d8Plan *pl, D3d8PlanRows *t, const uint8_t *e, const uint32_t *vertex,
                       unsigned n) {
    const WlXboxVshProgram *program = dev->vs->program;
    const uint16_t regs = dev->vs->shape.skin_regs;
    float clips[SKIN_PROBES][4], positions[SKIN_PROBES][4];
    WlXboxVshOutput o[D3D8_PLAN_LANES];
    unsigned i, j, k, l, r, done;

    if (program->native_positions != NULL) {
        for (i = 0; i < n; i++) {
            unsigned probed = 0;

            (void)wl_xbox_vsh_run_positions(program, (const float (*)[4])dev->constants,
                                            (const float (*)[4])dev->inputs[vertex[i]], g_skin_points, clips, positions);
            t->checked[e[i]] = rows_from(dev, (const float (*)[4])clips, (const float (*)[4])positions, t->rows[e[i]],
                                         &probed)
                                   ? (uint8_t)probed
                                   : (uint8_t)D3D8_PLAN_NOT_STANDARD;
        }
        return;
    }
    // (the registers another program's keys wrote 0 again)
    for (r = 1; r < D3D8_REGS; r++) {
        if (((unsigned)pl->in_regs & ~(unsigned)regs) >> r & 1u) {
            for (l = 0; l < D3D8_PLAN_LANES; l++) {
                memset(pl->in[l][r], 0, sizeof pl->in[l][r]);
            }
        }
    }
    pl->in_regs = regs;
    for (done = 0; done < n; done += k) {
        k = n - done < D3D8_PLAN_LANES / SKIN_PROBES ? n - done : D3D8_PLAN_LANES / SKIN_PROBES;
        for (i = 0; i < k; i++) {
            const float(*v)[4] = (const float(*)[4])dev->inputs[vertex[done + i]];

            for (r = 1; r < D3D8_REGS; r++) {
                if (regs >> r & 1u) {
                    for (j = 0; j < SKIN_PROBES; j++) {
                        memcpy(pl->in[SKIN_PROBES * i + j][r], v[r], sizeof pl->in[0][r]);
                    }
                }
            }
        }
        wl_xbox_vsh_run_batch(program, (const float (*)[4])dev->constants,
                              (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])pl->in, SKIN_PROBES * k, 1.0f, o,
                              WL_XBOX_VSH_LIVE_POSITION, dev->work);
        for (i = 0; i < k; i++) {
            const uint8_t at = e[done + i];
            unsigned probed = 0;

            for (j = 0; j < SKIN_PROBES; j++) {
                memcpy(clips[j], o[SKIN_PROBES * i + j].clip, sizeof clips[j]);
                memcpy(positions[j], o[SKIN_PROBES * i + j].position, sizeof positions[j]);
            }
            t->checked[at] = rows_from(dev, (const float (*)[4])clips, (const float (*)[4])positions, t->rows[at],
                                       &probed)
                                 ? (uint8_t)probed
                                 : (uint8_t)D3D8_PLAN_NOT_STANDARD;
        }
    }
}

// plan: the program's table of kept rows (made again where the constants moved since; the least recently used
// another program's)
static D3d8PlanRows *rows_table(WlD3d8Device *dev, D3d8Plan *pl) {
    const uint32_t serial = dev->vs->program->serial;
    D3d8PlanRows *t = NULL;
    unsigned k;

    for (k = 0; k < D3D8_PLAN_TABLES && t == NULL; k++) {
        t = pl->tables[k].serial == serial ? &pl->tables[k] : NULL;
    }
    if (t == NULL) {
        t = &pl->tables[0];
        for (k = 1; k < D3D8_PLAN_TABLES; k++) {
            t = pl->tables[k].used < t->used ? &pl->tables[k] : t;
        }
        t->serial = serial;
        t->cgen = dev->cgen + 1u; // (made again below)
    }
    if (t->cgen != dev->cgen) {
        t->cgen = dev->cgen;
        t->count = 0;
        memset(t->hash, 0, sizeof t->hash);
    }
    t->used = ++pl->used;
    return t;
}

_Static_assert(D3D8_PLAN_HASH == 1u << 7 && D3D8_PLAN_ROWS < D3D8_PLAN_HASH && (unsigned)D3D8_SKIN_KEYS <= (unsigned)D3D8_PLAN_ROWS,
               "rows_kept takes the hash's top 7 bits, and a draw's keys fit an empty table");

// plan: each key's rows (sk->row[k]) from table t, the keys it does not hold probed into it, in the keys' order; false:
// a key's probes not the standard screen-space tail (as skin_rows)
static bool rows_kept(WlD3d8Device *dev, D3d8Plan *pl, D3d8PlanRows *t, uint32_t keys, unsigned *checked) {
    enum { NONE = 0xFF };
    D3d8Skin *sk = &dev->skin;
    const uint16_t regs = dev->vs->shape.skin_regs;
    uint32_t w[D3D8_SKIN_KEYS][D3D8_PLAN_WORDS], k, made = 0;
    uint32_t vertex[D3D8_SKIN_KEYS];
    uint8_t at[D3D8_SKIN_KEYS], start[D3D8_SKIN_KEYS], miss[D3D8_SKIN_KEYS];
    unsigned j, r, e;

    // (each key's registers whole, as its first vertex has them, looked up)
    for (k = 0; k < keys; k++) {
        const d3d8_word *v = (const d3d8_word *)(const void *)dev->inputs[sk->first[k]];
        uint32_t h = 0;

        for (r = 1, j = 0; r < D3D8_REGS; r++) {
            if (regs >> r & 1u) {
                w[k][j] = v[4u * r];
                w[k][j + 1u] = v[4u * r + 1u];
                w[k][j + 2u] = v[4u * r + 2u];
                w[k][j + 3u] = v[4u * r + 3u];
                j += 4u;
            }
        }
        for (; j < D3D8_PLAN_WORDS; j++) {
            w[k][j] = 0;
        }
        for (j = 0; j < D3D8_PLAN_WORDS; j++) {
            h = (h + w[k][j]) * 0x9E3779B1u;
        }
        start[k] = (uint8_t)(h >> (32 - 7));
        at[k] = NONE;
        for (h >>= 32 - 7; (e = t->hash[h]) != 0; h = (h + 1u) & (D3D8_PLAN_HASH - 1u)) {
            if (same_words(t->key[e - 1u], w[k], D3D8_PLAN_WORDS)) {
                at[k] = (uint8_t)(e - 1u);
                break;
            }
        }
        made += at[k] == NONE ? 1u : 0u;
    }
    if (t->count + made > D3D8_PLAN_ROWS) {
        // (no room: the table emptied, every key made again)
        t->count = 0;
        memset(t->hash, 0, sizeof t->hash);
        memset(at, NONE, sizeof at);
    }
    // (the keys it does not hold given entries and probed together, then each key's rows in the keys' order)
    for (k = 0, made = 0; k < keys; k++) {
        if (at[k] == NONE) {
            unsigned h;

            e = t->count++;
            for (h = start[k]; t->hash[h] != 0; h = (h + 1u) & (D3D8_PLAN_HASH - 1u)) {
            }
            t->hash[h] = (uint8_t)(e + 1u);
            memcpy(t->key[e], w[k], sizeof t->key[e]);
            at[k] = (uint8_t)e;
            miss[made] = (uint8_t)e;
            vertex[made++] = sk->first[k];
        }
    }
    if (made != 0) {
        rows_probe(dev, pl, t, miss, vertex, made);
    }
    dev->dstats.plan_keys_made += made;
    dev->dstats.plan_keys_kept += keys - made;
    for (k = 0; k < keys; k++) {
        e = at[k];
        if (t->checked[e] == D3D8_PLAN_NOT_STANDARD) {
            return false;
        }
        *checked += t->checked[e];
        sk->row[k] = (const float(*)[4])t->rows[e];
    }
    dev->dstats.plan_skin_kept += made == 0 ? 1u : 0u;
    return true;
}

// ---- plan3: a skinned draw's keys' rows with less work around the probes ---------------------------------
// The same rows, probes and table as rows_kept and rows_probe (the same batches, the same hash), made with less around
// them: the key registers (two at most: shape_of) found once a draw instead of a test of each of the sixteen at each
// key, nothing looked up in a table the constants' move just emptied (d20: 354 keys of 375 a frame made again), the
// registers another program's keys wrote cleared only where there are any, and each key's rows read from the batch's
// outputs where they are (rows_from_o) instead of copied out first. The switch "d3d8plan3old" keeps rows_kept.

// rows_from's rows and check from four probes' outputs in place (o[n].clip and o[n].position), the same arithmetic
static bool rows_from_o(const WlD3d8Device *dev, const WlXboxVshOutput *o, float rows[4][4], unsigned *checked) {
    unsigned n, r, c;

    for (n = 0; n < SKIN_PROBES; n++) {
        if (fabsf(o[n].clip[3]) > 1e-6f) {
            if (!screen_standard_at(dev, o[n].clip, o[n].position)) {
                return false;
            }
            (*checked)++;
        }
    }
    for (r = 0; r < 4; r++) {
        for (c = 0; c < 3; c++) {
            rows[r][c] = o[1u + c].clip[r] - o[0].clip[r];
        }
        rows[r][3] = o[0].clip[r];
    }
    return true;
}

// the key registers of regs (bit n: v[n], v0 never one), ascending, into r: how many (two at most, shape_of's)
static inline unsigned key_regs(uint16_t regs, unsigned r[2]) {
    uint32_t b = (uint32_t)regs & ~1u;
    unsigned n = 0;

    while (b != 0 && n < 2u) {
        r[n++] = (unsigned)__builtin_ctz(b);
        b &= b - 1u;
    }
    return n;
}

// rows_probe's rows of table t's entries e[0..n-1] (the interpreter's or the compiled batch's: rows_probe takes a
// program's four-positions function itself), the key registers nr of r
static void rows_probe3(WlD3d8Device *dev, D3d8Plan *pl, D3d8PlanRows *t, const uint8_t *e, const uint32_t *vertex,
                        unsigned n, const unsigned *r, unsigned nr) {
    const WlXboxVshProgram *program = dev->vs->program;
    const uint16_t regs = dev->vs->shape.skin_regs;
    const uint32_t stale = (uint32_t)pl->in_regs & ~(uint32_t)regs & ~1u;
    WlXboxVshOutput o[D3D8_PLAN_LANES];
    unsigned i, j, l, q, k, done;

    if (stale != 0) {
        // (the registers another program's keys wrote 0 again)
        for (q = 1; q < D3D8_REGS; q++) {
            if (stale >> q & 1u) {
                for (l = 0; l < D3D8_PLAN_LANES; l++) {
                    memset(pl->in[l][q], 0, sizeof pl->in[l][q]);
                }
            }
        }
    }
    pl->in_regs = regs;
    for (done = 0; done < n; done += k) {
        k = n - done < D3D8_PLAN_LANES / SKIN_PROBES ? n - done : D3D8_PLAN_LANES / SKIN_PROBES;
        for (i = 0; i < k; i++) {
            const float(*v)[4] = (const float(*)[4])dev->inputs[vertex[done + i]];

            for (q = 0; q < nr; q++) {
                for (j = 0; j < SKIN_PROBES; j++) {
                    memcpy(pl->in[SKIN_PROBES * i + j][r[q]], v[r[q]], sizeof pl->in[0][0]);
                }
            }
        }
        wl_xbox_vsh_run_batch(program, (const float (*)[4])dev->constants,
                              (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])pl->in, SKIN_PROBES * k, 1.0f, o,
                              WL_XBOX_VSH_LIVE_POSITION, dev->work);
        for (i = 0; i < k; i++) {
            const uint8_t at = e[done + i];
            unsigned probed = 0;

            t->checked[at] = rows_from_o(dev, &o[SKIN_PROBES * i], t->rows[at], &probed) ? (uint8_t)probed
                                                                                          : (uint8_t)D3D8_PLAN_NOT_STANDARD;
        }
    }
}

// rows_kept's rows (sk->row[k]) from table t, the keys it does not hold probed into it; false: as rows_kept's
static bool rows_kept3(WlD3d8Device *dev, D3d8Plan *pl, D3d8PlanRows *t, uint32_t keys, unsigned *checked) {
    enum { NONE = 0xFF };
    D3d8Skin *sk = &dev->skin;
    const bool empty = t->count == 0; // (the constants moved: nothing to find)
    uint32_t w[D3D8_SKIN_KEYS][D3D8_PLAN_WORDS], k, made = 0;
    uint32_t vertex[D3D8_SKIN_KEYS];
    uint8_t at[D3D8_SKIN_KEYS], start[D3D8_SKIN_KEYS], miss[D3D8_SKIN_KEYS];
    unsigned r[2] = {0, 0}, j, e;
    const unsigned nr = key_regs(dev->vs->shape.skin_regs, r);
    const unsigned r0 = 4u * r[0], r1 = 4u * r[1];

    _Static_assert(D3D8_PLAN_WORDS == 8, "two registers of four words");
    if (nr == 0 || dev->vs->program->native_positions != NULL) {
        return rows_kept(dev, pl, t, keys, checked); // (no key register: rows_kept's; four positions: rows_probe's)
    }
    // (each key's registers whole, as its first vertex has them, hashed as rows_kept hashes them)
    for (k = 0; k < keys; k++) {
        const d3d8_word *v = (const d3d8_word *)(const void *)dev->inputs[sk->first[k]];
        uint32_t *x = w[k], h = 0;

        x[0] = v[r0];
        x[1] = v[r0 + 1u];
        x[2] = v[r0 + 2u];
        x[3] = v[r0 + 3u];
        if (nr == 2u) {
            x[4] = v[r1];
            x[5] = v[r1 + 1u];
            x[6] = v[r1 + 2u];
            x[7] = v[r1 + 3u];
        } else {
            x[4] = x[5] = x[6] = x[7] = 0;
        }
        for (j = 0; j < D3D8_PLAN_WORDS; j++) {
            h = (h + x[j]) * 0x9E3779B1u;
        }
        start[k] = (uint8_t)(h >> (32 - 7));
        at[k] = NONE;
        if (!empty) {
            for (h >>= 32 - 7; (e = t->hash[h]) != 0; h = (h + 1u) & (D3D8_PLAN_HASH - 1u)) {
                if (same_words(t->key[e - 1u], x, D3D8_PLAN_WORDS)) {
                    at[k] = (uint8_t)(e - 1u);
                    break;
                }
            }
        }
        made += at[k] == NONE ? 1u : 0u;
    }
    if (t->count + made > D3D8_PLAN_ROWS) {
        // (no room: the table emptied, every key made again)
        t->count = 0;
        memset(t->hash, 0, sizeof t->hash);
        memset(at, NONE, sizeof at);
    }
    // (the keys it does not hold given entries and probed together, then each key's rows in the keys' order)
    for (k = 0, made = 0; k < keys; k++) {
        if (at[k] == NONE) {
            unsigned h;

            e = t->count++;
            for (h = start[k]; t->hash[h] != 0; h = (h + 1u) & (D3D8_PLAN_HASH - 1u)) {
            }
            t->hash[h] = (uint8_t)(e + 1u);
            memcpy(t->key[e], w[k], sizeof t->key[e]);
            at[k] = (uint8_t)e;
            miss[made] = (uint8_t)e;
            vertex[made++] = sk->first[k];
        }
    }
    if (made != 0) {
        rows_probe3(dev, pl, t, miss, vertex, made, r, nr);
    }
    dev->dstats.plan_keys_made += made;
    dev->dstats.plan_keys_kept += keys - made;
    for (k = 0; k < keys; k++) {
        e = at[k];
        if (t->checked[e] == D3D8_PLAN_NOT_STANDARD) {
            return false;
        }
        *checked += t->checked[e];
        sk->row[k] = (const float(*)[4])t->rows[e];
    }
    dev->dstats.plan_skin_kept += made == 0 ? 1u : 0u;
    return true;
}

// skin_plan's test of two matrices (3 x 4 floats) told apart, as same_words tells them: the x and y translations first
// (two nodes' matrices differ there most often: a node's rotation may be another's)
static inline bool pos_differs(const void *a, const void *b) {
    const d3d8_word *x = (const d3d8_word *)a, *y = (const d3d8_word *)b;

    return ((x[3] ^ y[3]) | (x[7] ^ y[7])) != 0 || !same_words(x, y, 12u);
}

// ---- skinrest: a skinned draw's depth from the camera's constants -----------------------------------------------
// A skinned program whose clip-space position is the world position's dph with four constants (WlXboxVshWorldPosition)
// has every key's z = c[z] . (P, 1) and w = c[w] . (P, 1): its depth is GX's a + b / w for z = alpha w + beta where
// c[z] is alpha c[w] + beta (0, 0, 0, 1) within the rounding a rigid draw's probes allow (probe_make: 1e-6 of the
// largest term). Halo's camera (c40) has c[z] off that by about 2e-5 of its terms (a matrix multiplied in floats with a
// translation of 300), which the keys' rows check (1e-5, of each key's rows) finds in a key whose rows are its
// translation alone (a weight of 0): such a draw's depth is then taken as the camera's, alpha from the constants as
// probe_make takes it from a rigid draw's rows, the same for the world drawn rigidly at the same place. Not the rows'
// check: the switch "d3d8skinrestold" keeps it.
static bool depth_from_constants(const WlD3d8Device *dev, float *alpha, float *beta) {
    const WlXboxVshWorldPosition *w = &dev->vs->program->world;
    const float *z, *ww;
    float big = 0.0f, a;
    unsigned c, q = 0;

    if (d3d8_skinrest_old() || !w->found) {
        return false;
    }
    z = dev->constants[w->constant[2]];
    ww = dev->constants[w->constant[3]];
    for (c = 0; c < 4; c++) {
        big = fabsf(z[c]) > big ? fabsf(z[c]) : big;
        big = fabsf(ww[c]) > big ? fabsf(ww[c]) : big;
        if (c < 3 && fabsf(ww[c]) > fabsf(ww[q])) {
            q = c;
        }
    }
    if (!(fabsf(ww[q]) > 0.0f)) {
        return false;
    }
    a = z[q] / ww[q];
    for (c = 0; c < 3; c++) {
        if (!(fabsf(z[c] - a * ww[c]) <= 1e-6f * big * (1.0f + fabsf(a)))) {
            return false;
        }
    }
    *alpha = a;
    *beta = z[3] - a * ww[3];
    return true;
}

// ---- skinkeys: a draw of more keys than the table, blended by the processor from each node pair's rows ----------
// Halo's characters weight each vertex between two nodes by its own weight (cfc6f3a4: M = x N(a) + (1 - x) N(b)), so a
// limb's keys are its weights: a draw of ~190 keys over ~4 node pairs. The clip-space rows are then affine in the
// weight words for each pair (the index words, those a0 is made from: blend_shape): each pair's rows are probed at
// the weights 0 and at each weight 1 (the key's other words its first vertex's), the draw's vertex of the most
// fractional weights probed too and its rows checked against the blend; each vertex's position in pixels ((x w, y w,
// -w), skin_plan's) is then made by the processor from its pair's rows and its weights (12 multiply-adds and the
// matrix's product with v0), GX's palette one matrix, the identity. Not to the bit (a blend's rounding is not the
// program's). The switch "d3d8skinkeysold" leaves such a draw the processor's.

enum { BLEND_KEYS = D3D8_SKIN_KEYS * (1 + D3D8_BLEND_WEIGHTS) + 1 };

// a key's rows from its vertex's registers (the key registers' alone), the weight words set to want[q] (0 every
// weight, j + 1 weight j one, the rest 0; BLEND_AS_IS: as the vertex has them): rows[q], false where a key's probes
// are not the standard screen-space tail
enum { BLEND_AS_IS = 0xFF };
static bool blend_probe(WlD3d8Device *dev, D3d8Plan *pl, const uint32_t *vertex, const uint8_t *want, unsigned n,
                        float (*rows)[4][4], unsigned *checked) {
    const WlXboxVshProgram *program = dev->vs->program;
    const D3d8ProgramShape *shape = &dev->vs->shape;
    const uint16_t regs = shape->skin_regs;
    float clips[SKIN_PROBES][4], positions[SKIN_PROBES][4];
    WlXboxVshOutput o[D3D8_PLAN_LANES];
    unsigned i, j, k, l, r, done;

    if (program->native_positions != NULL) {
        float in[D3D8_REGS][4];

        for (i = 0; i < n; i++) {
            memcpy(in, dev->inputs[vertex[i]], sizeof in);
            for (j = 0; j < shape->blend_weights && want[i] != BLEND_AS_IS; j++) {
                in[shape->blend_weight_at[j] / 4u][shape->blend_weight_at[j] % 4u] = want[i] == j + 1u ? 1.0f : 0.0f;
            }
            (void)wl_xbox_vsh_run_positions(program, (const float (*)[4])dev->constants, (const float (*)[4])in,
                                            g_skin_points, clips, positions);
            if (!rows_from(dev, (const float (*)[4])clips, (const float (*)[4])positions, rows[i], checked)) {
                return false;
            }
        }
        return true;
    }
    for (r = 1; r < D3D8_REGS; r++) {
        if (((unsigned)pl->in_regs & ~(unsigned)regs) >> r & 1u) {
            for (l = 0; l < D3D8_PLAN_LANES; l++) {
                memset(pl->in[l][r], 0, sizeof pl->in[l][r]);
            }
        }
    }
    pl->in_regs = regs;
    for (done = 0; done < n; done += k) {
        k = n - done < D3D8_PLAN_LANES / SKIN_PROBES ? n - done : D3D8_PLAN_LANES / SKIN_PROBES;
        for (i = 0; i < k; i++) {
            const float(*v)[4] = (const float(*)[4])dev->inputs[vertex[done + i]];
            const uint8_t q = want[done + i];

            for (l = 0; l < SKIN_PROBES; l++) {
                float(*in)[4] = pl->in[SKIN_PROBES * i + l];

                for (r = 1; r < D3D8_REGS; r++) {
                    if (regs >> r & 1u) {
                        memcpy(in[r], v[r], sizeof in[r]);
                    }
                }
                for (j = 0; j < shape->blend_weights && q != BLEND_AS_IS; j++) {
                    in[shape->blend_weight_at[j] / 4u][shape->blend_weight_at[j] % 4u] = q == j + 1u ? 1.0f : 0.0f;
                }
            }
        }
        wl_xbox_vsh_run_batch(program, (const float (*)[4])dev->constants,
                              (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])pl->in, SKIN_PROBES * k, 1.0f, o,
                              WL_XBOX_VSH_LIVE_POSITION, dev->work);
        for (i = 0; i < k; i++) {
            for (j = 0; j < SKIN_PROBES; j++) {
                memcpy(clips[j], o[SKIN_PROBES * i + j].clip, sizeof clips[j]);
                memcpy(positions[j], o[SKIN_PROBES * i + j].position, sizeof positions[j]);
            }
            if (!rows_from(dev, (const float (*)[4])clips, (const float (*)[4])positions, rows[done + i], checked)) {
                return false;
            }
        }
    }
    return true;
}

// rows in pixels as skin_plan makes them: a perspective's (x w, y w, -w), an orthographic's (x, y in pixels, the depth
// by the depth buffer's scale less 1, the stencil's layer folded in) of the one w every key has; linear in the rows (a
// blend's the blend of its basis'), the constant terms in the weights' 0 alone (base)
static void blend_pixels(const WlD3d8Device *dev, const float rows[4][4], float pos[3][4], float w,
                         const D3d8StencilDraw *sten, bool base) {
    const float *s = dev->constants[WL_XBOX_VSH_CONSTANT_BIAS - 38], *t = dev->constants[WL_XBOX_VSH_CONSTANT_BIAS - 37];
    const float zs = dev->zscale;
    unsigned c;

    for (c = 0; c < 4; c++) {
        const float one = c == 3 && base ? 1.0f : 0.0f;

        if (w == 0.0f) {
            pos[0][c] = rows[0][c] * s[0] + rows[3][c] * t[0];
            pos[1][c] = rows[1][c] * s[1] + rows[3][c] * t[1];
            pos[2][c] = -rows[3][c];
            continue;
        }
        pos[0][c] = rows[0][c] * s[0] / w + one * t[0];
        pos[1][c] = rows[1][c] * s[1] / w + one * t[1];
        pos[2][c] = rows[2][c] * s[2] / w / zs + one * (t[2] / zs - 1.0f);
        if (sten->remap) {
            pos[2][c] = (pos[2][c] + one) * (sten->hi - sten->lo) + one * (sten->lo - 1.0f);
        }
    }
}

static inline float blend_weight(const WlD3d8Device *dev, uint32_t vertex, unsigned j) {
    const unsigned at = dev->vs->shape.blend_weight_at[j];

    return dev->inputs[vertex][at / 4u][at % 4u];
}

// vertex's clip-space rows: its pair's blend by its weights
void d3d8_blend_rows(const WlD3d8Device *dev, uint32_t vertex, float rows[4][4]) {
    const D3d8SkinBlend *b = &dev->blend;
    const unsigned t = dev->skin.slot[vertex];
    unsigned j, r, c;

    memcpy(rows, b->rows0[t], sizeof b->rows0[t]);
    for (j = 0; j < b->weights; j++) {
        const float x = blend_weight(dev, vertex, j);

        for (r = 0; r < 4; r++) {
            for (c = 0; c < 4; c++) {
                rows[r][c] += x * b->rowsd[t][j][r][c];
            }
        }
    }
}

bool d3d8_blend_on(const WlD3d8Device *dev) {
    return dev->blend.draw == dev->draw && dev->skin.draw == dev->draw && dev->draw != 0;
}

// The draw's position by the processor's blend (D3d8SkinBlend), GX's palette the identity; false: the processor's,
// counted (why: skw_wide_cpu_*)
static bool skin_blend_plan(WlD3d8Device *dev, uint32_t m, const D3d8StencilDraw *sten, D3d8ProgramProbe *p) {
    const D3d8ProgramShape *shape = &dev->vs->shape;
    D3d8Skin *sk = &dev->skin;
    D3d8SkinSplit *sp = &dev->split;
    D3d8SkinBlend *b = &dev->blend;
    const float *s = dev->constants[WL_XBOX_VSH_CONSTANT_BIAS - 38], *t = dev->constants[WL_XBOX_VSH_CONSTANT_BIAS - 37];
    const unsigned nw = shape->blend_weights;
    static float rows[BLEND_KEYS][4][4];
    uint32_t pairs = 0, vertex[BLEND_KEYS], i, best = 0, k, n = 0;
    uint8_t want[BLEND_KEYS];
    float score = -1.0f, alpha = 0.0f, beta = 0.0f, most = 0.0f, big = 0.0f, pred[4][4], ow = 0.0f;
    unsigned checked = 0, j, r, c, ref = 0, q = 0;
    bool zconst = false; // (skinrest: the depth the camera's, depth_from_constants)
    D3d8Plan *pl;

    b->draw = 0;
    pl = plan_get(dev);
    if (g_skinkeys_old || !shape->blend || pl == NULL) {
        return false;
    }
    // (each vertex's pair; the vertex of the most fractional weights: the blend's check)
    if (!skin_keys_n(dev, m, shape->blend_at, 4u, true, &pairs)) {
        dev->dstats.skw_wide_cpu_pairs++;
        return false;
    }
    for (i = 0; i < m; i++) {
        float f = 0.0f;

        for (j = 0; j < nw; j++) {
            const float x = blend_weight(dev, i, j);

            f += fminf(fabsf(x), fabsf(1.0f - x));
        }
        if (f > score) {
            score = f;
            best = i;
            if (f >= 0.25f) {
                break; // (fractional enough: a blend far from either node)
            }
        }
    }
    for (k = 0; k < pairs; k++) {
        for (j = 0; j <= nw; j++, n++) {
            vertex[n] = sk->first[k];
            want[n] = (uint8_t)j;
        }
    }
    vertex[n] = best;
    want[n++] = BLEND_AS_IS;
    if (!blend_probe(dev, pl, vertex, want, n, rows, &checked) || checked < 2) {
        dev->dstats.skw_wide_cpu_check++;
        return false;
    }
    // (the perspective's z = alpha w + beta, from the probed rows' largest w term, for every one: a blend's too)
    for (k = 0; k < n; k++) {
        for (c = 0; c < 3; c++) {
            if (fabsf(rows[k][3][c]) > most) {
                most = fabsf(rows[k][3][c]);
                ref = k;
                q = c;
            }
        }
    }
    if (!(most > 0.0f)) {
        // (an orthographic projection's, a shadow's into its texture: each key's w its own constant, a blend of them
        // only where every one is the same)
        ow = rows[0][3][3];
        for (k = 0; k < n; k++) {
            if (!(ow > 0.0f) || rows[k][3][3] != ow) {
                dev->dstats.skw_wide_cpu_check++;
                return false;
            }
        }
    } else {
        alpha = rows[ref][2][q] / rows[ref][3][q];
        beta = rows[ref][2][3] - alpha * rows[ref][3][3];
    }
    for (k = 0; k < n && ow == 0.0f && !zconst; k++) {
        float e = 0.0f;

        for (c = 0; c < 4; c++) {
            e = fabsf(rows[k][2][c]) > e ? fabsf(rows[k][2][c]) : e;
            e = fabsf(rows[k][3][c]) > e ? fabsf(rows[k][3][c]) : e;
        }
        for (c = 0; c < 4; c++) {
            const float want_z = alpha * rows[k][3][c] + (c == 3 ? beta : 0.0f);

            if (fabsf(rows[k][2][c] - want_z) > 1e-5f * (e * (1.0f + fabsf(alpha)) + (c == 3 ? fabsf(beta) : 0.0f)) &&
                !(zconst = depth_from_constants(dev, &alpha, &beta))) {
                dev->dstats.skw_wide_cpu_check++;
                return false;
            }
        }
    }
    // (each pair's basis; the check vertex's rows the blend's within the rounding of its terms)
    for (k = 0; k < pairs; k++) {
        const float(*r0)[4] = rows[k * (nw + 1u)];

        memcpy(b->rows0[k], r0, sizeof b->rows0[k]);
        blend_pixels(dev, r0, b->pos0[k], ow, sten, true);
        for (j = 0; j < nw; j++) {
            const float(*r1)[4] = rows[k * (nw + 1u) + 1u + j];

            for (r = 0; r < 4; r++) {
                for (c = 0; c < 4; c++) {
                    b->rowsd[k][j][r][c] = r1[r][c] - r0[r][c];
                    big = fabsf(r1[r][c]) > big ? fabsf(r1[r][c]) : big;
                    big = fabsf(r0[r][c]) > big ? fabsf(r0[r][c]) : big;
                }
            }
            blend_pixels(dev, (const float(*)[4])b->rowsd[k][j], b->posd[k][j], ow, sten, false);
        }
    }
    b->weights = (uint8_t)nw;
    d3d8_blend_rows(dev, best, pred);
    for (r = 0; r < 4; r++) {
        for (c = 0; c < 4; c++) {
            if (!(fabsf(pred[r][c] - rows[n - 1u][r][c]) <= 1e-5f * big * (1.0f + score))) {
                dev->dstats.skw_wide_cpu_check++;
                return false; // (not affine in the weights)
            }
        }
    }
    // (GX's palette: one matrix, the identity; each key its pair, matrix 0)
    memset(sp->pos[0], 0, sizeof sp->pos[0]);
    sp->pos[0][0][0] = sp->pos[0][1][1] = sp->pos[0][2][2] = 1.0f;
    for (k = 0; k < pairs; k++) {
        sp->matrix[k] = 0;
        sk->index[k] = 0;
        sk->row[k] = (const float(*)[4])b->rows0[k];
    }
    wl_gx_direct_position_matrices((const float (*)[3][4])sp->pos, 1);
    memset(p, 0, sizeof *p);
    memcpy(p->pos, sp->pos[0], sizeof p->pos);
    p->a = (s[2] * alpha + t[2]) / dev->zscale;
    p->b = s[2] * beta / dev->zscale;
    p->perspective = ow == 0.0f;
    p->ok = true;
    sk->keys = (uint8_t)pairs;
    sk->slots = 1;
    sk->draw = dev->draw;
    b->draw = dev->draw;
    dev->dstats.skr_zconst_draws += zconst ? 1u : 0u;
    dev->dstats.skin_draws++;
    dev->dstats.skin_vertices += m;
    dev->dstats.skin_keys += pairs;
    dev->dstats.skin_slots += 1u;
    dev->dstats.skw_wide_draws++;
    dev->dstats.skin_ortho += ow != 0.0f ? 1u : 0u;
    dev->dstats.skw_wide_pairs += pairs;
    dev->dstats.skw_wide_probes += n * SKIN_PROBES;
    return true;
}

// ---- rigidskin: each vertex of a skinned draw its larger weight's node alone -------------------------------------
// An approximation on purpose (creases at the joints accepted, judged on the console). A
// skinned program that blends its nodes' rows by each vertex's weights (blend_shape: the key words no arl reads; Halo's
// limbs: M = v6.x N(a) + (1 - v6.x) N(b)) is run with each vertex's weights made those of the node it weighs most: of
// the weights' corners (every weight 0: the node the program weighs by 1 less their sum; weight j 1, the others 0:
// weight j's node) the one of the largest share, a tie the weight's (Halo's v6.x 0.5: node a). The keys are then a node
// pair and its corner, few a draw, so skin_plan's palette takes the whole draw (no processor's blend: skin_blend_plan),
// one matrix a vertex, its normal through that node's rows (normal_matrices), every other output the program's of the
// same inputs: the draw as rigidly skinned. A draw with a weight out of [0, 1] or weights summing above 1 (by more than
// 1/1024: not a node's share) is left exact. Small and immediate draws are made so too, as the processor runs them: a
// model's draws then meet at the same joints. The switch "d3d8rigidskinold" keeps the weights as the vertices have them.
#define D3D8_RIGID_SLACK (1.0f / 1024.0f)

// rigid_snap's check: D3D8_PM_RS_SNAP where every weight is in range (the snap to make), D3D8_PM_RS_REFUSED where one
// is not (counted), 0 where the draw's shape has none to snap
static uint32_t rigid_check(WlD3d8Device *dev, uint32_t m) {
    const D3d8ProgramShape *shape = &dev->vs->shape;
    const unsigned nw = shape->blend_weights;
    const float *const in = &dev->inputs[0][0][0];
    const uint32_t stride = D3D8_REGS * 4u;
    unsigned at[D3D8_BLEND_WEIGHTS], j;
    uint32_t i;

    if (g_rigidskin_old || !shape->blend || nw == 0 || nw > D3D8_BLEND_WEIGHTS || m == 0) {
        return 0;
    }
    for (j = 0; j < nw; j++) {
        at[j] = shape->blend_weight_at[j];
    }
    if (nw == 1u) {
        // (Halo's: one weight, node a's; 1 - x node b's)
        const unsigned a = at[0];

        for (i = 0; i < m; i++) {
            const float x = in[i * stride + a];

            if (!(x >= -D3D8_RIGID_SLACK && x <= 1.0f + D3D8_RIGID_SLACK)) {
                dev->dstats.rs_refused++;
                return D3D8_PM_RS_REFUSED;
            }
        }
    } else {
        for (i = 0; i < m; i++) {
            const float *const v = &in[i * stride];
            float sum = 0.0f;

            for (j = 0; j < nw; j++) {
                const float x = v[at[j]];

                if (!(x >= -D3D8_RIGID_SLACK && x <= 1.0f + D3D8_RIGID_SLACK)) {
                    dev->dstats.rs_refused++;
                    return D3D8_PM_RS_REFUSED;
                }
                sum += x;
            }
            if (!(sum <= 1.0f + D3D8_RIGID_SLACK)) {
                dev->dstats.rs_refused++;
                return D3D8_PM_RS_REFUSED;
            }
        }
    }
    return D3D8_PM_RS_SNAP;
}

// ... and its snap, after a check's D3D8_PM_RS_SNAP (counted)
static void rigid_apply(WlD3d8Device *dev, uint32_t m) {
    const D3d8ProgramShape *shape = &dev->vs->shape;
    const unsigned nw = shape->blend_weights;
    float *const in = &dev->inputs[0][0][0];
    const uint32_t stride = D3D8_REGS * 4u;
    unsigned at[D3D8_BLEND_WEIGHTS], j;
    uint32_t i, moved = 0;

    for (j = 0; j < nw; j++) {
        at[j] = shape->blend_weight_at[j];
    }
    if (nw == 1u) {
        const unsigned a = at[0];

        for (i = 0; i < m; i++) {
            float *const v = &in[i * stride + a];
            const float want = *v >= 1.0f - *v ? 1.0f : 0.0f;

            moved += *v != want ? 1u : 0u;
            *v = want;
        }
    } else {
        for (i = 0; i < m; i++) {
            float *const v = &in[i * stride];
            float sum = 0.0f, best;
            unsigned corner = 0;
            bool frac = false;

            for (j = 0; j < nw; j++) {
                sum += v[at[j]];
            }
            best = 1.0f - sum;
            for (j = 0; j < nw; j++) {
                if (v[at[j]] >= best) {
                    best = v[at[j]];
                    corner = j + 1u;
                }
            }
            for (j = 0; j < nw; j++) {
                const float want = corner == j + 1u ? 1.0f : 0.0f;

                frac = frac || v[at[j]] != want;
                v[at[j]] = want;
            }
            moved += frac ? 1u : 0u;
        }
    }
    dev->dstats.rs_draws++;
    dev->dstats.rs_vertices += m;
    dev->dstats.rs_moved += moved;
}

static uint32_t rigid_snap(WlD3d8Device *dev, uint32_t m) {
    const uint32_t r = rigid_check(dev, m);

    if (r == D3D8_PM_RS_SNAP) {
        rigid_apply(dev, m);
    }
    return r;
}

// a skinned draw left to the processor: why (one of the skin_cpu_* counters) and its vertices counted
static bool skin_refused(WlD3d8Device *dev, uint32_t *why, uint32_t m) {
    (*why)++;
    dev->dstats.skin_cpu_vertices += m;
    dev->skw_draw = dev->draw; // (skinkeys: d3d8_program_vertices counts it)
    dev->skw_why = (uint8_t)(why == &dev->dstats.skin_cpu_keys    ? WL_D3D8_SKW_KEYS
                             : why == &dev->dstats.skin_cpu_slots ? WL_D3D8_SKW_SLOTS
                                                                  : WL_D3D8_SKW_PROBE);
    return false;
}

// The draw's matrix palette (dev->skin) and its depth (into *p, as probe_make makes it: a perspective's a + b / w, or
// an orthographic's rows), the palette loaded; false: the processor's (counted). The stencil's depth layer (sten) is
// folded into an orthographic palette's every matrix here (d3d8_program_plan folds a perspective's into the projection)
static bool skin_plan(WlD3d8Device *dev, uint32_t m, const D3d8StencilDraw *sten, D3d8ProgramProbe *p,
                      const PmSkin *ps) {
    D3d8Skin *sk = &dev->skin;
    D3d8SkinSplit *sp = &dev->split;
    const float *s = dev->constants[WL_XBOX_VSH_CONSTANT_BIAS - 38], *t = dev->constants[WL_XBOX_VSH_CONSTANT_BIAS - 37];
    const float zs = dev->zscale;
    float alpha = 0.0f, beta = 0.0f, most = 0.0f;
    uint32_t keys = 0, k, ref = 0;
    unsigned checked = 0, slots = 0, c, q = 0;
    bool ortho, zconst = false; // (skinrest: the depth the camera's, depth_from_constants)
    D3d8Plan *pl;

    sk->slot = d3d8_grow(dev, sk->slot, &sk->slot_cap, m, sizeof *sk->slot, false);
    if (sk->slot == NULL) {
        if (ps != NULL && ps->snap) {
            rigid_apply2(dev, m); // (planmemo2: the snap the keys' pass makes)
        }
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, m);
        return false;
    }
    if (ps == NULL ? !skin_keys(dev, m, &dev->vs->shape, &keys) : !pm_skin_keys(dev, m, ps, &keys)) {
        if (skin_blend_plan(dev, m, sten, p)) {
            return true; // (skinkeys: blended by the processor from each node pair's rows)
        }
        return skin_refused(dev, &dev->dstats.skin_cpu_keys, m);
    }
    // each key's rows (plan: kept by the program's table, else made), and the key whose w varies most with v0
    pl = plan_get(dev);
    if (pl != NULL) {
        D3d8PlanRows *table = rows_table(dev, pl);

        if (!(g_plan3_old ? rows_kept(dev, pl, table, keys, &checked) : rows_kept3(dev, pl, table, keys, &checked))) {
            return skin_refused(dev, &dev->dstats.skin_cpu_probe, m); // (not the standard screen-space tail)
        }
    } else {
        for (k = 0; k < keys; k++) {
            sk->row[k] = (const float(*)[4])sk->rows[k];
            if (!skin_rows(dev, sk->first[k], sk->rows[k], &checked)) {
                return skin_refused(dev, &dev->dstats.skin_cpu_probe, m); // (not the standard screen-space tail)
            }
        }
    }
    for (k = 0; k < keys; k++) {
        const float (*rows)[4] = sk->row[k];

        for (c = 0; c < 3; c++) {
            if (fabsf(rows[3][c]) > most) {
                most = fabsf(rows[3][c]);
                ref = k;
                q = c;
            }
        }
    }
    if (checked < 2) {
        return skin_refused(dev, &dev->dstats.skin_cpu_probe, m);
    }
    // (no key's w varies: an orthographic projection's, a shadow's into its texture; each key's w its own constant,
    // folded into its matrix. Else probe_make's perspective: z = alpha w + beta, alpha from w's largest term)
    ortho = !(most > 0.0f);
    if (!ortho) {
        alpha = sk->row[ref][2][q] / sk->row[ref][3][q];
        beta = sk->row[ref][2][3] - alpha * sk->row[ref][3][3];
    }
    for (k = 0; k < keys; k++) {
        const float (*rows)[4] = sk->row[k];
        float pos[3][4], big = 0.0f;
        unsigned j;

        if (ortho) {
            // (probe_make's orthographic rows: x and y in pixels, the depth by the depth buffer's scale, less 1; the
            // stencil's layer as d3d8_program_plan folds it)
            float w = rows[3][3];

            if (!(w > 0.0f)) {
                return skin_refused(dev, &dev->dstats.skin_cpu_probe, m);
            }
            for (c = 0; c < 4; c++) {
                pos[0][c] = rows[0][c] * s[0] / w + (c == 3 ? t[0] : 0.0f);
                pos[1][c] = rows[1][c] * s[1] / w + (c == 3 ? t[1] : 0.0f);
                pos[2][c] = rows[2][c] * s[2] / w / zs + (c == 3 ? t[2] / zs - 1.0f : 0.0f);
                if (sten->remap) {
                    pos[2][c] = (pos[2][c] + (c == 3 ? 1.0f : 0.0f)) * (sten->hi - sten->lo) +
                                (c == 3 ? sten->lo - 1.0f : 0.0f);
                }
            }
        } else {
            for (c = 0; c < 4; c++) {
                big = fabsf(rows[2][c]) > big ? fabsf(rows[2][c]) : big;
                big = fabsf(rows[3][c]) > big ? fabsf(rows[3][c]) : big;
            }
            for (c = 0; c < 4; c++) {
                // (every key's z the same function of its w, one projection for the palette: within the rounding of
                // rows made through a node's matrix, the world and the camera's, about 80 ulps of their largest term)
                float want = alpha * rows[3][c] + (c == 3 ? beta : 0.0f);

                if (!zconst &&
                    fabsf(rows[2][c] - want) > 1e-5f * (big * (1.0f + fabsf(alpha)) + (c == 3 ? fabsf(beta) : 0.0f)) &&
                    !(zconst = depth_from_constants(dev, &alpha, &beta))) {
                    return skin_refused(dev, &dev->dstats.skin_cpu_probe, m);
                }
            }
            // ((x w, y w, -w) in pixels: probe_make's)
            for (c = 0; c < 4; c++) {
                pos[0][c] = rows[0][c] * s[0] + rows[3][c] * t[0];
                pos[1][c] = rows[1][c] * s[1] + rows[3][c] * t[1];
                pos[2][c] = -rows[3][c];
            }
        }
        // (skintex: every distinct matrix kept, up to a key each; more than GX's ten split the draw: draw.c)
        for (j = 0; j < slots && (pl == NULL     ? memcmp(sp->pos[j], pos, sizeof pos) != 0
                                  : g_plan3_old ? !same_words(sp->pos[j], pos, 12u)
                                                : pos_differs(sp->pos[j], pos));
             j++) {
        }
        if (j == slots) {
            if ((slots == D3D8_SKIN_SLOTS && g_skintex_old) || slots == D3D8_SKIN_MATRICES) {
                // (skin3: a split draw's matrices are emit_split's and d3d8_skin_piece's bits of 64)
                return skin_refused(dev, &dev->dstats.skin_cpu_slots, m);
            }
            memcpy(sp->pos[slots++], pos, sizeof pos);
        }
        sp->matrix[k] = (uint8_t)j;
        sk->index[k] = (uint8_t)(3u * j); // (GX_PNMTX0 + 3 j: the vertices' index word, words_from_outputs)
    }
    if (pl == NULL) {
        memset(p, 0, sizeof *p);
    } else {
        p->serial = 0; // (plan: the fields d3d8_program_plan reads set, the rest left)
        p->why = 0;
    }
    memcpy(p->pos, sp->pos[0], sizeof p->pos);
    p->a = (s[2] * alpha + t[2]) / zs;
    p->b = s[2] * beta / zs;
    p->perspective = !ortho;
    dev->dstats.skr_zconst_draws += zconst ? 1u : 0u;
    p->ok = true;
    sk->keys = (uint8_t)keys;
    sk->draw = dev->draw;
    if (slots > D3D8_SKIN_SLOTS) {
        // (the pieces' matrices loaded and their vertices' indices written as each is sent: d3d8_skin_piece)
        sk->slots = D3D8_SKIN_SLOTS;
        sp->draw = dev->draw;
        sp->matrices = (uint8_t)slots;
        sp->keys = (uint8_t)keys;
        dev->dstats.skin_split_draws++;
        dev->dstats.skin_split_vertices += m;
    } else {
        sk->slots = (uint8_t)slots;
        wl_gx_direct_position_matrices((const float (*)[3][4])sp->pos, slots);
    }
    dev->dstats.skin_draws++;
    dev->dstats.skin_ortho += ortho ? 1u : 0u;
    dev->dstats.skin_vertices += m;
    dev->dstats.skin_keys += keys;
    dev->dstats.skin_slots += slots;
    return true;
}

// whether the draw's position is GX's through the matrix palette (skin_plan made it for this draw)
static inline bool skin_on(const WlD3d8Device *dev) {
    return dev->skin.draw == dev->draw && dev->skin.draw != 0;
}

bool d3d8_skin_split(const WlD3d8Device *dev) {
    return skin_on(dev) && dev->split.draw == dev->draw;
}

void d3d8_skin_piece(WlD3d8Device *dev, uint64_t have, const uint32_t *seq, uint32_t n, uint32_t *words,
                     uint32_t count) {
    D3d8SkinSplit *sp = &dev->split;
    const uint8_t *slot = dev->skin.slot;
    uint8_t *const word = sp->word; // (the scratch the device's: a pointer gcc keeps in a register)
    uint8_t *const base = (uint8_t *)words;
    const uint32_t bytes = count * (uint32_t)sizeof *words;
    float pos[D3D8_SKIN_SLOTS][3][4];
    float normals[D3D8_SKIN_SLOTS][3][3];
    uint8_t index[D3D8_SKIN_KEYS];
    // (skinlight: a lit draw's normal matrices loaded with the piece's position matrices, matrix 0's too)
    const bool lit = dev->lit.draw == dev->draw;
    unsigned j, k = 0;
    uint32_t i;

    // (the piece's matrices in the draw's order, each GX's position matrix k: index word 3 k)
    for (j = 0; j < sp->matrices; j++) {
        index[j] = 0;
        if ((have >> j & 1u) && k < D3D8_SKIN_SLOTS) {
            index[j] = (uint8_t)(3u * k);
            if (lit) {
                memcpy(normals[k], dev->lit.normals[j], sizeof normals[0]);
            }
            memcpy(pos[k++], sp->pos[j], sizeof pos[0]);
        }
    }
    for (j = 0; j < sp->keys; j++) {
        word[j] = index[sp->matrix[j]];
    }
    if (lit && dev->lit.eye) {
        d3d8_lit_eye_piece(dev, pos, normals, k); // (skinrest: a point light's draw in GX's eye space)
    }
    wl_gx_direct_position_matrices((const float (*)[3][4])pos, k);
    if (lit) {
        wl_gx_direct_normal_matrices((const float (*)[3][3])normals, k);
    }
    // (a vertex in two pieces written for each: the words are sent, not read by GX from memory, before the next)
    for (i = 0; i < n; i++) {
        const uint32_t v = seq[i];

        *(uint32_t *)(void *)(base + v * bytes) = word[slot[v]];
    }
    dev->dstats.skin_split_pieces++;
}

uint32_t d3d8_skin_index_word(const WlD3d8Device *dev, unsigned key) {
    // (words_columns's choice: approxskin's word with its texture matrix's row, else the matrix's index)
    return dev->approx.draw == dev->draw && skin_on(dev) ? dev->approx.word[key] : dev->skin.index[key];
}

uint32_t d3d8_skin_sample(const WlD3d8Device *dev, uint32_t m, unsigned k, unsigned samples) {
    // (skinarrays: the stand-in of the draw's own sample, dev->ska)
    if (dev->ska != NULL && k < D3D8_SKA_SAMPLES && samples == D3D8_SKA_SAMPLES) {
        return dev->ska->sample[k];
    }
    if (!wl_gx_shadow_gxmat_old && ((m - 1u) | k) < 0x10000u) {
        // (gxmat: a product under 2^32 divided in 32 bits, the same quotient; no __udivdi3)
        return (m - 1u) * k / (samples - 1u);
    }
    return (uint32_t)((uint64_t)(m - 1u) * k / (samples - 1u));
}

bool d3d8_program_plan(WlD3d8Device *dev, uint32_t m, const D3d8Decl *decl, bool immediate,
                       const D3d8StencilDraw *sten, float bias, D3d8ProgramPlan *plan) {
    const WlD3d8VertexShader *vs = dev->vs;
    const D3d8ProgramProbe *p = &dev->probe;
    D3d8ProgramProbe skin;
    PmSkin ps = {-1, {NULL, NULL, 0, 0, 0}, false};
    float w = (float)dev->cfg.width, h = (float)dev->cfg.height, lo = 0.0f, range = 1.0f;
    bool v0 = false, skinned = false, keyed = false;
    uint32_t i;

    if (dev->vsh_old) {
        return false;
    }
    dev->keyed.draw = 0;
    if (vs->shape.xf == D3D8_VSH_XF_NONE) {
        // (a skinned program's through GX's matrix palette, its words program.c's: skin_plan)
        skinned = vs->shape.skin != 0 && !dev->skin_old && !dev->vsh2_old && !d3d8_fetch_old();
        // (particles: a program keyed by one register, its outputs each key's affine forms: keyed.c)
        keyed = !skinned && !dev->vsh2_old && !d3d8_fetch_old() && d3d8_keyed_on(dev);
        if (!skinned && !keyed) {
            dev->dstats.vsh_cpu_shape++;
            return false;
        }
        if (skinned && d3d8_planmemo_old()) {
            (void)rigid_snap(dev, m); // (rigidskin: every vertex its larger weight's node, the processor's draws too)
        }
    }
    // (v0 from a stream, of three components at most: its w 1 at every vertex)
    for (i = 0; i < decl->count; i++) {
        if (decl->el[i].reg == D3D8_VSDE_POSITION) {
            uint32_t type = decl->el[i].type;

            v0 = ((type >> 4) & 0xFu) <= 3u && type != D3D8_VSDT_FLOAT2H;
        }
    }
    v0 = v0 || keyed; // (a keyed draw's position sent as its clip-space x, y and w, not v0)
    if (skinned && !d3d8_planmemo_old()) {
        // planmemo2: rigid_snap's check taken from the work kept by the draw's source where its bytes did not change,
        // its snap made in the keys' pass where the draw is planned (else here, as rigid_snap makes it)
        const bool plans = (dev->ska != NULL ? dev->ska->m : m) >= XF_MIN_VERTICES && !immediate && v0;
        const uint32_t rsk = D3D8_PM_RS_SNAP | D3D8_PM_RS_REFUSED | D3D8_PM_RS_NONE;
        uint32_t rs;

        ps.state = plans ? d3d8_pm_find(dev, m, D3D8_PM_SKIN | (g_rigidskin_old ? 0x100u : 0u), &ps.v) : -1;
        rs = ps.state >= 0 && pm_weights_streamed(dev) ? ps.v.flags & rsk : 0u;
        if (rs == 0) {
            rs = rigid_check(dev, m);
            rs = rs != 0 ? rs : D3D8_PM_RS_NONE;
            if (pm_weights_streamed(dev)) {
                d3d8_pm_set_flags(dev, m, rs);
            }
        } else if (rs & D3D8_PM_RS_REFUSED) {
            dev->dstats.rs_refused++; // (as rigid_check counts it)
        }
        ps.snap = (rs & D3D8_PM_RS_SNAP) != 0;
        if (ps.snap && !plans) {
            rigid_apply2(dev, m);
            ps.snap = false;
        }
    }
    // (skinarrays: a draw planned from its stand-ins counted by its own vertices, dev->ska)
    if ((dev->ska != NULL ? dev->ska->m : m) < XF_MIN_VERTICES || immediate || !v0) {
        dev->dstats.vsh_cpu_draw++;
        if (skinned) {
            dev->dstats.skin_cpu_draw++;
            dev->dstats.skin_cpu_vertices += m;
            dev->skw_draw = dev->draw;
            dev->skw_why = WL_D3D8_SKW_SMALL;
        }
        return false;
    }
    if (keyed) {
        if (!d3d8_keyed_plan(dev, m, &skin)) {
            dev->dstats.vsh_cpu_shape++;
            return false;
        }
        p = &skin;
    } else if (skinned) {
        if (!skin_plan(dev, m, sten, &skin, d3d8_planmemo_old() ? NULL : &ps)) {
            dev->dstats.vsh_cpu_shape++;
            return false;
        }
        p = &skin;
    } else {
        p = probe_of(dev, vs->program, &vs->shape); // (plan: kept, else made)
    }
    if (!p->ok) {
        dev->dstats.vsh_cpu_probe++;
        return false;
    }
    memcpy(plan->pos, p->pos, sizeof plan->pos);
    memset(plan->proj, 0, sizeof plan->proj);
    memcpy(dev->sm_pos, p->pos, sizeof dev->sm_pos); // (spheremap: the camera's frame from it)
    dev->sm_persp = p->perspective && !skinned;
    if (sten->remap) {
        // (the stencil's depth layer: the depths into [lo, hi], as the transform unit's fixed function takes them
        // through the viewport, GX clipping what the processor's draw clamps)
        lo = sten->lo;
        range = sten->hi - sten->lo;
    }
    plan->perspective = p->perspective;
    plan->proj[0][0] = 2.0f / w;
    plan->proj[1][1] = -2.0f / h;
    if (p->perspective) {
        // (draw.c's processor's perspective: the depth a + b / w, the bias pulled toward the eye)
        plan->proj[0][2] = 1.0f;
        plan->proj[1][2] = -1.0f;
        float a = lo + p->a * range, b = p->b * range;

        plan->proj[2][2] = 1.0f - (a - bias);
        plan->proj[2][3] = b;
        plan->proj[3][2] = -1.0f;
        planes(a, b, &plan->fog_near, &plan->fog_far);
    } else {
        unsigned c;

        if (sten->remap && !skinned) {
            // (the depth row's depth - 1 made lo + depth range - 1; a palette's every matrix so made: skin_plan)
            for (c = 0; c < 4; c++) {
                plan->pos[2][c] = (p->pos[2][c] + (c == 3 ? 1.0f : 0.0f)) * range + (c == 3 ? lo - 1.0f : 0.0f);
            }
        }
        plan->proj[0][3] = -1.0f;
        plan->proj[1][3] = 1.0f;
        plan->proj[2][2] = 1.0f;
        plan->proj[2][3] = -bias;
        plan->proj[3][3] = 1.0f;
        plan->fog_near = 0.0f;
        plan->fog_far = 1.0f;
    }
    memcpy(dev->lit.proj, plan->proj, sizeof dev->lit.proj); // (skinrest: a point light's eye space, d3d8_lit_load)
    dev->dstats.vsh_xf_draws++;
    return true;
}

// ---- GX's texgen ----------------------------------------------------------------------------------------
// A stage whose (s, t) the program makes affinely from one input register of one or two components (texgen_shape: a
// model's T0 = c13, c14 . v4, T1 = T0 times a detail scale, a lightmap's T2 = v5) is made by GX's texgen from that
// register's x and y as the fetch made them, through a 2x4 matrix from four probe vertices (every input (0, 0, 0, 0),
// X, Y and W: the coordinate x (T(X) - T(0)) + y (T(Y) - T(0)) + T(W) at GX's (s, t, 1, 1)), a linear texture's
// scale folded in, as xbox/gpu's translation makes them (nv2a_gx.c texgen_xf_plan: read for the idea, not called).
// The register is sent once, in the first such stage's coordinate, the later stages from it reading its input
// (WL_GX_DIRECT_TG_INPUT0): the program's instructions for those coordinates are not run, and the processor makes
// none of them. A projective stage's q must be 1 (no input reaching it); a sphere map's, a volume's and a bumped
// reflection's stay the processor's. Not to the bit (GX's arithmetic is its own: within a rounding of the
// processor's coordinate). The switch "d3d8vsh2old" leaves them to the processor.

enum { TG_MIN_VERTICES = XF_MIN_VERTICES };
enum { T_ZERO, T_X, T_Y, T_W, T_Z };

// (plan3: the probes' inputs, every register of probe n its point, made once)
#define TG_IN16(p) {p, p, p, p, p, p, p, p, p, p, p, p, p, p, p, p}
#define TG_P_ZERO {0.0f, 0.0f, 0.0f, 0.0f}
#define TG_P_X {1.0f, 0.0f, 0.0f, 0.0f}
#define TG_P_Y {0.0f, 1.0f, 0.0f, 0.0f}
#define TG_P_W {0.0f, 0.0f, 0.0f, 1.0f}
#define TG_P_Z {0.0f, 0.0f, 1.0f, 0.0f}
static const float g_tg_in[D3D8_TG_PROBES][WL_XBOX_VSH_INPUT_COUNT][4] = {
    TG_IN16(TG_P_ZERO), TG_IN16(TG_P_X), TG_IN16(TG_P_Y), TG_IN16(TG_P_W), TG_IN16(TG_P_Z)};
_Static_assert(T_ZERO == 0 && T_X == 1 && T_Y == 2 && T_W == 3 && T_Z == 4 && D3D8_TG_PROBES == 5,
               "g_tg_in's probes in texgen_probes' order");

// the probes' coordinates of every texgen stage of the program, kept while the constants they read are the same (plan3:
// the probes' inputs g_tg_in's; the switch "d3d8plan3old" makes them at each probe, as before)
static const D3d8TexgenKept *texgen_probes(WlD3d8Device *dev, const WlXboxVshProgram *program,
                                           const D3d8ProgramShape *shape) {
    static const float probe[D3D8_TG_PROBES][4] = {
        {0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 1.0f, 0.0f}};
    float in[D3D8_TG_PROBES][WL_XBOX_VSH_INPUT_COUNT][4];
    WlXboxVshOutput out[D3D8_TG_PROBES];
    D3d8TexgenKept *e = NULL;
    unsigned live = 0, n, r;
    int i, k;

    for (k = 0; k < D3D8_TG_KEPT && shape->tg_key_rows >= 0; k++) {
        D3d8TexgenKept *t = &dev->tg_kept[k];

        if (t->serial != program->serial || t->live != shape->tg_stages) {
            continue;
        }
        for (i = 0; i < shape->tg_key_rows && memcmp(t->key[i], dev->constants[shape->tg_key[i]], sizeof t->key[i]) == 0;
             i++) {
        }
        if (i == shape->tg_key_rows) {
            t->used = ++dev->tg_used;
            return t;
        }
    }
    // (the least recently used goes)
    for (k = 0; k < D3D8_TG_KEPT; k++) {
        if (e == NULL || dev->tg_kept[k].used < e->used) {
            e = &dev->tg_kept[k];
        }
    }
    if (g_plan3_old) {
        for (n = 0; n < D3D8_TG_PROBES; n++) {
            for (r = 0; r < WL_XBOX_VSH_INPUT_COUNT; r++) {
                memcpy(in[n][r], probe[n], sizeof probe[n]);
            }
        }
    }
    for (n = 0; n < D3D8_STAGES; n++) {
        live |= (shape->tg_stages >> n & 1u) ? (unsigned)WL_XBOX_VSH_LIVE_T0 << n : 0u;
    }
    wl_xbox_vsh_run_batch(program, (const float (*)[4])dev->constants,
                          g_plan3_old ? (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])in : g_tg_in, D3D8_TG_PROBES, 1.0f,
                          out, live, dev->work);
    for (n = 0; n < D3D8_TG_PROBES; n++) {
        memcpy(e->t[n], out[n].t, sizeof e->t[n]);
    }
    // (a key that cannot be kept: made again at every draw)
    e->serial = shape->tg_key_rows >= 0 ? program->serial : 0u;
    e->live = shape->tg_stages;
    for (i = 0; i < shape->tg_key_rows; i++) {
        memcpy(e->key[i], dev->constants[shape->tg_key[i]], sizeof e->key[i]);
    }
    e->used = ++dev->tg_used;
    dev->dstats.vsh2_tg_probes++;
    return e;
}

// the draw's stages (of `stages`) GX's texgen makes, their matrices and sources into dev->words; those of v0 (from GX's
// position: tg_position) where GX's transform unit takes v0 as fetched (xf) and not with the switch d3d8vsh3old
static uint8_t texgen_plan(WlD3d8Device *dev, uint32_t m, const D3d8Combine *c, bool immediate, uint32_t stages,
                           uint32_t projective, uint32_t special, bool xf) {
    const WlXboxVshProgram *program = dev->vs->program;
    const D3d8ProgramShape *shape = &dev->vs->shape;
    D3d8ProgramWords *w = &dev->words;
    const D3d8TexgenKept *k;
    uint32_t cand = stages & shape->tg_stages & ~special & ~(projective & ~(uint32_t)shape->tg_q_free), n, j, p;
    uint8_t tg = 0;

    cand &= xf && !dev->vsh3_old ? ~0u : ~(uint32_t)shape->tg_position;

    // (a bumped reflection's lookups read coordinates 1 to 3 and make stage 3's)
    // (spheremap: not where its stage 3 is GX's from the normal, sm_tg: the others' as any draw's)
    // (skinarrays: a draw planned from its stand-ins counted by its own vertices, dev->ska)
    if (cand == 0 || (dev->ska != NULL ? dev->ska->m : m) < TG_MIN_VERTICES || immediate ||
        (c->dependent != 0 && !dev->sm_tg)) {
        return 0;
    }
    k = texgen_probes(dev, program, shape);
    for (n = 0; n < D3D8_STAGES; n++) {
        const float (*o)[D3D8_STAGES][4] = (const float (*)[D3D8_STAGES][4])k->t;
        unsigned row;

        if (!(cand & (1u << n))) {
            continue;
        }
        // (a projective stage's q, which no input reaches, 1: no division)
        for (p = 0; (projective & (1u << n)) && p < D3D8_TG_PROBES && o[p][n][3] == 1.0f; p++) {
        }
        if ((projective & (1u << n)) && p < D3D8_TG_PROBES) {
            continue;
        }
        for (row = 0; row < 2; row++) {
            float scale = c->scale[n][row], base = o[T_ZERO][n][row];

            w->tg[n][row][0] = (o[T_X][n][row] - base) * scale;
            w->tg[n][row][1] = (o[T_Y][n][row] - base) * scale;
            // (the position's z: GX's (x, y, z, 1); a coordinate's 1)
            w->tg[n][row][2] = (shape->tg_position & (1u << n)) ? (o[T_Z][n][row] - base) * scale : 0.0f;
            w->tg[n][row][3] = o[T_W][n][row] * scale;
        }
        tg |= (uint8_t)(1u << n);
        if (shape->tg_position & (1u << n)) {
            w->first[n] = D3D8_TG_FROM_POSITION; // (nothing sent: the position is)
            continue;
        }
        // (the first stage made from the same register sends it)
        w->first[n] = (uint8_t)n;
        for (j = 0; j < n; j++) {
            if ((tg & (1u << j)) && !(shape->tg_position & (1u << j)) && shape->tg_source[j] == shape->tg_source[n]) {
                w->first[n] = (uint8_t)j;
                break;
            }
        }
    }
    dev->dstats.vsh3_tg_position_draws += (tg & shape->tg_position) != 0 ? 1u : 0u;
    return tg;
}

// spheremap: the draw's camera maps bound and their texgen frames loaded (after the layout and the stages' binds),
// the frames of the draws before put back to the pole's
static void sm_load(WlD3d8Device *dev, const D3d8ProgramWords *w) {
    const uint8_t sm = w->draw == dev->draw && dev->sm_draw == dev->draw ? dev->sm_stages : 0u;
    unsigned n;

    for (n = 0; (sm | dev->sm_loaded) != 0 && n < D3D8_STAGES; n++) {
        if (sm & (1u << n)) {
            wl_gx_direct_sphere_frame(n, (const float (*)[4])dev->sm_mtx[n]);
            d3d8_texture_bind(dev, n, n, dev->sm_view[n]);
        } else if (dev->sm_loaded & (1u << n)) {
            wl_gx_direct_sphere_frame(n, NULL);
        }
    }
    dev->sm_loaded = sm;
}

void d3d8_program_layout(WlD3d8Device *dev, WlGxDirectLayout *layout) {
    const D3d8ProgramWords *w = &dev->words;
    uint8_t tg = w->draw == dev->draw ? w->texgen : 0u, back;
    unsigned n;

    const bool lit = w->draw == dev->draw && dev->lit.draw == dev->draw;
    // (approxskin: colour 1 lit by GX too, a coordinate GX's texgen makes from the normal: program_light.c)
    const D3d8Approx *ap = lit && dev->approx.draw == dev->draw ? &dev->approx : NULL;

    if (w->draw == dev->draw) {
        layout->matrix_index = skin_on(dev); // (each vertex's position matrix GX's palette's: skin_plan)
        layout->lit = lit ? 1u : 0u;         // (skinlight: COLOR0 lit from the normal sent, program_light.c)
        layout->texcoords = w->sent;
        layout->texcoords_generated = w->generated;
        layout->texcoords_projected = w->sphere;
        layout->texcoords_sphere = w->sphere;
        if (ap != NULL) {
            layout->lit |= ap->d1 ? 0xCu : 0u; // (COLOR1, ALPHA1)
            layout->colors_register |= ap->colors_register;
            layout->texcoords_normal_sphere = ap->stage;
        }
    }
    wl_gx_direct_layout(layout);
    if (lit) {
        d3d8_lit_load(dev); // (the lighting, the palette's normal matrices: after the layout)
    }
    if (ap != NULL) {
        d3d8_approx_load(dev);
    }
    // (a sphere map's generator is the layout's)
    back = (uint8_t)(dev->tg_loaded & ~tg & ~layout->texcoords_projected & ~layout->texcoords_normal_sphere);
    for (n = 0; (tg | back) != 0 && n < D3D8_STAGES; n++) {
        if (tg & (1u << n)) {
            wl_gx_direct_texgen(n,
                                w->first[n] == n                       ? WL_GX_DIRECT_TG_TEXCOORD
                                : w->first[n] == D3D8_TG_FROM_POSITION ? WL_GX_DIRECT_TG_POSITION
                                                                       : (WlGxDirectTexSource)(WL_GX_DIRECT_TG_INPUT0 + w->first[n]),
                                (const float (*)[4])w->tg[n]);
        } else if (back & (1u << n)) {
            wl_gx_direct_texgen(n, WL_GX_DIRECT_TG_TEXCOORD, NULL);
        }
    }
    dev->tg_loaded = tg;
    sm_load(dev, w);
}

// ---- the vertices -------------------------------------------------------------------------------------

// draw.c's byte01 to the bit (0 for v <= 0 and a NaN, 255 from 1 on, else v 255 + 1/2 cut), as one product and
// two selects before the conversion: v 255 + 1/2 is at most 1/2 for v <= 0 and 255.5 or more for v >= 1 only
static inline uint8_t byte01(float v) {
    float f = v * 255.0f + 0.5f;

#if defined(__powerpc__) || defined(__PPC__)
    // (the selects as fsel, which gcc makes branches of: f >= 0 ? f : 0, a NaN 0 and -0 cut to 0 as 0 is; then
    // f - 255 >= 0 ? 255 : f, the difference exact near 255)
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

static void color_bytes(const float *v, uint8_t *out) {
    out[0] = byte01(v[0]);
    out[1] = byte01(v[1]);
    out[2] = byte01(v[2]);
    out[3] = byte01(v[3]);
}

// ... as GX's word (0xRRGGBBAA: draw.c's rgba_word of color_bytes)
static inline uint32_t color_word(const float *v) {
    return (uint32_t)byte01(v[0]) << 24 | (uint32_t)byte01(v[1]) << 16 | (uint32_t)byte01(v[2]) << 8 | byte01(v[3]);
}

static inline uint32_t f_word(float f) {
    uint32_t u;

    memcpy(&u, &f, sizeof u);
    return u;
}

// ... stored as the word at w: the float's own store (stfs), not a store, a load and a store of its bits through the
// stack, whose load the 750 holds until the store is done (gcc makes a memcpy into the word that too: the store through
// a float that may alias it is the float's)
typedef float __attribute__((may_alias)) D3d8FloatWord;
static inline void put_f(uint32_t *w, float f) {
    *(D3d8FloatWord *)w = f;
}

// words2: two floats (f[0], f[1], as fetched) into words w[0] and w[1] as one 8-byte move (lfd and stfd, which take
// the bits as they are: no conversion), where two put_f take two loads and two stores; the words 4-byte aligned
typedef double __attribute__((may_alias, aligned(4))) D3d8WordPair;
static inline void put_pair(uint32_t *w, const float *f) {
    *(D3d8WordPair *)(void *)w = *(const D3d8WordPair *)(const void *)f;
}

// the fog factor (1 none, 0 all fog) of an eye distance z by the table's function (D3DFOG_*): draw.c's
static float fog_factor(const WlD3d8Device *dev, float z) {
    float start = d3d8_f(dev->rs[WL_D3D8_RS_FOGSTART]), end = d3d8_f(dev->rs[WL_D3D8_RS_FOGEND]);
    float d = d3d8_f(dev->rs[WL_D3D8_RS_FOGDENSITY]), f;

    switch (dev->rs[WL_D3D8_RS_FOGTABLEMODE]) {
    case D3D8_FOG_EXP: f = expf(-d * z); break;
    case D3D8_FOG_EXP2: f = expf(-(d * z) * (d * z)); break;
    default: f = end != start ? (end - z) / (end - start) : 1.0f; break;
    }
    return f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
}

// what the draw's vertices are made of (d3d8_program_vertices)
typedef struct VertexPlan {
    bool xf, fog, fog_table, two;
    bool palette; // (xf through GX's matrix palette: each vertex's words led by its matrix's index, skin_plan)
    bool lit;     // (skinlight: colour 0 GX's lighting's, the normal sent after the position: dev->lit)
    bool keyed;   // (particles: the outputs each key's affine forms, the position its clip-space x, y, w: keyed.c)
    // vtx2: skinkeys' colour 1 and the reflection of stages eval_tex for d3d8_skin_eval_words, made by
    // words_from_outputs straight into the words
    bool eval_d1;
    uint8_t eval_tex;
    // vtx2: a keyed draw's outputs made by words_from_outputs (d3d8_keyed_words: its position and plain coordinates
    // straight into the words), of keyed_live and keyed_zw (d3d8_keyed_vertices' live and zw)
    bool keyed_words;
    unsigned keyed_live;
    uint32_t keyed_zw;
    uint32_t projective, special, count;
    uint8_t list[D3D8_STAGES];
    unsigned once;
    uint8_t bytes[2][4], fog_byte;
} VertexPlan;

// a vertex's coordinate of stage n from the program's (s, t, r, q): the projection's division, a sphere map's or a
// volume's (texture_cube.c), else times the stage's scale
static inline void stage_coord(WlD3d8Device *dev, const D3d8Combine *c, const VertexPlan *vp, uint32_t n,
                               const float *t, float out[2]) {
    float s0 = t[0], t0 = t[1], q = t[3];

    if ((vp->projective & (1u << n)) && q != 1.0f && fabsf(q) > 1.0e-12f) {
        // (the texture stage's projection, s / q and t / q, made per vertex as xbox/gpu's wl_nv2a_texcoord makes it)
        s0 /= q;
        t0 /= q;
    }
    if (vp->special & (1u << n)) {
        const float st[4] = {s0, t0, t[2], q};

        if ((c->x.sphere & (1u << n)) && !dev->vsh2_old) {
            // (d3d8_tex_coord's sphere map, without its dispatch)
            if (dev->vsh3_old) {
                d3d8_sphere_st_lean(st, out);
            } else {
                d3d8_sphere_st_fast(st, out);
            }
        } else {
            d3d8_tex_coord(dev, n, st, c, out); // (texture_cube.c: a sphere map's, a volume's r)
        }
    } else {
        // (d3d8_tex_coord's plain coordinate: times the stage's scale)
        out[0] = s0 * c->scale[n][0];
        out[1] = t0 * c->scale[n][1];
    }
}

// the outputs into dev->verts, every coordinate the processor's (d3d8vsh2old, d3d8fetchold's structures, more
// colours than words take)
static void verts_from_outputs(WlD3d8Device *dev, uint32_t m, const D3d8Combine *c, const VertexPlan *vp) {
    uint32_t i, n, k;

    for (i = 0; i < m; i++) {
        const WlXboxVshOutput *o = &dev->outputs[i];
        D3d8Vertex *v = &dev->verts[i];

        if (vp->keyed) {
            // (particles: the clip-space x, y and w, keyed.c)
            v->x = o->clip[0];
            v->y = o->clip[1];
            v->depth = o->clip[3];
            v->w = 1.0f;
        } else if (vp->xf) {
            // (v0 as fetched, which GX's position matrix transforms: emit sends x, y and depth as they are)
            const float *p = dev->inputs[i][D3D8_VSDE_POSITION];

            v->x = p[0];
            v->y = p[1];
            v->depth = p[2];
            v->w = 1.0f;
        } else {
            v->x = o->position[0];
            v->y = o->position[1];
            v->depth = o->position[2] / dev->zscale;
            v->w = o->clip_captured ? o->clip[3] : 1.0f;
        }
        if (vp->once & WL_XBOX_VSH_LIVE_D0) {
            memcpy(v->color[0], vp->bytes[0], sizeof vp->bytes[0]);
        } else {
            color_bytes(o->d0, v->color[0]);
        }
        if (vp->two) {
            if (vp->once & WL_XBOX_VSH_LIVE_D1) {
                memcpy(v->color[1], vp->bytes[1], sizeof vp->bytes[1]);
            } else {
                color_bytes(o->d1, v->color[1]);
            }
        }
        if (vp->fog) {
            // oFog: the factor itself (the table off), or the distance the table's function takes
            v->color[1][3] = vp->once & WL_XBOX_VSH_LIVE_FOG
                                 ? vp->fog_byte
                                 : byte01(vp->fog_table ? fog_factor(dev, fabsf(o->fog)) : o->fog);
        }
        for (k = 0; k < vp->count; k++) {
            n = vp->list[k];
            stage_coord(dev, c, vp, n, o->t[n], v->tex[n]);
        }
        if (c->dependent != 0) {
            // a bumped reflection's lookups at the flat normal (combine.c dependent_lookups)
            float nv[3], rv[3];

            d3d8_dependent_vectors((const float (*)[4])o->t, nv, rv);
            if ((c->dependent & D3D8_DEP_REFLECT) && dev->vsh2_old) {
                d3d8_sphere_st(rv, v->tex[3]);
            } else if (c->dependent & D3D8_DEP_REFLECT) {
                d3d8_sphere_st_lean(rv, v->tex[3]);
            }
            if (c->dependent & D3D8_DEP_NORMAL) {
                float len = sqrtf(nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2]), rgba[4];

                len = len > 1.0e-10f ? 0.5f / len : 0.0f;
                for (n = 0; n < 3; n++) {
                    rgba[n] = nv[n] * len + 0.5f;
                }
                rgba[3] = 1.0f;
                color_bytes(rgba, v->color[1]);
            }
        }
    }
}

// a sphere map's direction for GX's transform unit (WlGxDirectLayout.texcoords_sphere): d of unit length (one root,
// where d3d8_sphere_st takes two), 0 for one too short or too long (GX's disc centre, d3d8_sphere_st's for a zero d).
// Its y negated: GX's disc has t up (y / 2 + 1/2), d3d8_sphere_st's sphere map t down (1/2 - y / 2).
static inline void sphere_direction(const float d[3], uint32_t *w) {
    float dd = d[0] * d[0] + d[1] * d[1] + d[2] * d[2], r;

    if (!(dd > 1.0e-30f && dd <= 3.4028235e38f)) {
        w[0] = w[1] = w[2] = 0u;
        return;
    }
    r = 1.0f / wl_sqrtf_exact(dd); // (sqrtf's root, inline: gfx_sqrt.h)
    put_f(&w[0], d[0] * r);
    put_f(&w[1], -d[1] * r);
    put_f(&w[2], d[2] * r);
}

// ... by a reciprocal root (d3d8_rsqrt: within 2^-18 of unit length, no division; vsh3, the switch d3d8vsh3old keeps
// sphere_direction)
static inline void sphere_direction_fast(const float d[3], uint32_t *w) {
    const float dd = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
    float r;

    if (!(dd > 1.0e-30f && dd <= 3.4028235e38f)) {
        w[0] = w[1] = w[2] = 0u;
        return;
    }
    r = d3d8_rsqrt(dd);
    put_f(&w[0], d[0] * r);
    put_f(&w[1], -d[1] * r);
    put_f(&w[2], d[2] * r);
}

// drawoh2: sphere_direction_fast of two vertices at once (d0 and d1, their words w0 and w1): the same operations on
// each, side by side, so that one's multiplications fill the other's waits (a root's steps depend each on the one
// before: about 30 cycles a vertex of waiting alone); either out of range: each by itself, as before
static inline __attribute__((always_inline)) void sphere_direction_two(const float d0[3], const float d1[3],
                                                                       uint32_t *w0, uint32_t *w1) {
    const float a0 = d0[0], b0 = d0[1], c0 = d0[2], a1 = d1[0], b1 = d1[1], c1 = d1[2];
    const float dd0 = a0 * a0 + b0 * b0 + c0 * c0, dd1 = a1 * a1 + b1 * b1 + c1 * c1;
    float r0, r1;

    if (!(dd0 > 1.0e-30f && dd0 <= 3.4028235e38f && dd1 > 1.0e-30f && dd1 <= 3.4028235e38f)) {
        sphere_direction_fast(d0, w0);
        sphere_direction_fast(d1, w1);
        return;
    }
    r0 = d3d8_rsqrt(dd0);
    r1 = d3d8_rsqrt(dd1);
    put_f(&w0[0], a0 * r0);
    put_f(&w1[0], a1 * r1);
    put_f(&w0[1], -b0 * r0);
    put_f(&w1[1], -b1 * r1);
    put_f(&w0[2], c0 * r0);
    put_f(&w1[2], c1 * r1);
}

#if defined(__wii__)
#define D3D8_COLOR_PAIRED 1
// vsh3: colour c (0 d0, 1 d1) of m vertices' outputs as GX's words, 0xRRGGBBAA, into word w[0] and every count words
// on: two pairs of paired singles a colour, their bytes stored through GQR6, u8 for the whole run (wl/platform
// platform.h WL_GQR6_U8, set once before main; GQR0 the floats'). y = v 255 + 1/2 by ps_mul and ps_add (fmuls and
// fadds' roundings), a NaN or y below 0 made 0 by ps_sel, then the quantized store's clamp to [0, 255] cut down:
// byte01's byte for every float, as xbox/gpu nv2a_color.h's wl_nv2a_color_words_paired makes it (its model checked
// over every float there). Eleven instructions a colour, no store and load of the bytes, where color_word takes 39
// and four (f1 to f5: a callee-saved register's second slot is not saved by the prologue's stfd).
static void color_column_paired(const WlXboxVshOutput *o, unsigned c, uint32_t m, uint32_t *w, uint32_t count) {
    static const float k[6] __attribute__((aligned(8))) = {255.0f, 255.0f, 0.5f, 0.5f, 0.0f, 0.0f};
    const float *src = c == 0 ? o->d0 : o->d1;
    const uint32_t stride = (uint32_t)sizeof *o, step = count * 4u;

    if (m == 0) {
        return;
    }
    __asm__ volatile("psq_l 1, 0(%[k]), 0, 0\n\t"
                     "psq_l 2, 8(%[k]), 0, 0\n\t"
                     "psq_l 3, 16(%[k]), 0, 0\n\t"
                     "mtctr %[m]\n"
                     "1:\n\t"
                     "psq_l 4, 0(%[src]), 0, 0\n\t"
                     "psq_l 5, 8(%[src]), 0, 0\n\t"
                     "add %[src], %[src], %[stride]\n\t"
                     "ps_mul 4, 4, 1\n\t"
                     "ps_mul 5, 5, 1\n\t"
                     "ps_add 4, 4, 2\n\t"
                     "ps_add 5, 5, 2\n\t"
                     "ps_sel 4, 4, 4, 3\n\t"
                     "ps_sel 5, 5, 5, 3\n\t"
                     "psq_st 4, 0(%[w]), 0, 6\n\t"
                     "psq_st 5, 2(%[w]), 0, 6\n\t"
                     "add %[w], %[w], %[step]\n\t"
                     "bdnz 1b"
                     : [src] "+b"(src), [w] "+b"(w)
                     : [k] "b"(k), [m] "r"(m), [stride] "r"(stride), [step] "r"(step)
                     : "fr1", "fr2", "fr3", "fr4", "fr5", "ctr", "memory");
}

// pv3: sphere_direction_two's words of `pairs` pairs of vertices by paired singles, a vertex a slot: t the first
// vertex's (x, y, z) (WlXboxVshOutput.t[stage], each vertex sizeof(WlXboxVshOutput) on), w its first word and count
// words a vertex. The same operations on the same singles in the same order as sphere_direction_two's (ps_mul and
// ps_add round as fmuls and fadds; each slot's estimate frsqrte's, then frsp's, as d3d8_rsqrt's (float) cast), so the
// same words to the bit. Its range test without a branch: dd - lo' >= 0 (lo' the float after 1e-30, so dd > 1e-30)
// and FLT_MAX - dd >= 0 by ps_sel, a NaN failing both; a slot out of range its root made of 3/2 (no invalid
// operation for fpcatch.h to catch) and its three words 0, sphere_direction_fast's. f0 to f12 alone (a callee-saved
// register's second slot is not saved by the prologue's stfd).
static void sphere_column_paired(const float *t, uint32_t pairs, uint32_t *w, uint32_t count) {
    // (3/2, 1/2, lo' = 1e-30's next float, FLT_MAX, 0: each in both slots)
    static const uint32_t k[10] __attribute__((aligned(8))) = {
        0x3FC00000u, 0x3FC00000u, 0x3F000000u, 0x3F000000u, 0x0DA24261u, 0x0DA24261u,
        0x7F7FFFFFu, 0x7F7FFFFFu, 0x00000000u, 0x00000000u};
    const char *p = (const char *)t, *q = p + sizeof(WlXboxVshOutput);
    char *w0 = (char *)w, *w1;
    const uint32_t ws = count * 4u, ws2 = 2u * count * 4u, os2 = 2u * (uint32_t)sizeof(WlXboxVshOutput);

    if (pairs == 0) {
        return;
    }
    __asm__ volatile("mtctr %[n]\n\t"
                     "psq_l 8, 0(%[k]), 0, 0\n\t"
                     "psq_l 9, 8(%[k]), 0, 0\n\t"
                     "psq_l 10, 16(%[k]), 0, 0\n\t"
                     "psq_l 11, 24(%[k]), 0, 0\n\t"
                     "psq_l 12, 32(%[k]), 0, 0\n"
                     "1:\n\t"
                     "lfs 1, 0(%[p])\n\t"
                     "lfs 0, 0(%[q])\n\t"
                     "lfs 2, 4(%[p])\n\t"
                     "lfs 4, 4(%[q])\n\t"
                     "lfs 3, 8(%[p])\n\t"
                     "lfs 5, 8(%[q])\n\t"
                     "ps_merge00 1, 1, 0\n\t"
                     "ps_merge00 2, 2, 4\n\t"
                     "ps_merge00 3, 3, 5\n\t"
                     "ps_mul 4, 1, 1\n\t"
                     "ps_mul 0, 2, 2\n\t"
                     "ps_add 4, 4, 0\n\t"
                     "ps_mul 0, 3, 3\n\t"
                     "ps_add 4, 4, 0\n\t"
                     "ps_sub 7, 4, 10\n\t"
                     "ps_sub 0, 11, 4\n\t"
                     "ps_sel 7, 7, 0, 7\n\t"
                     "ps_sel 4, 7, 4, 8\n\t"
                     "ps_merge11 0, 4, 4\n\t"
                     "frsqrte 5, 4\n\t"
                     "frsqrte 0, 0\n\t"
                     "ps_mul 6, 4, 9\n\t"
                     "frsp 5, 5\n\t"
                     "frsp 0, 0\n\t"
                     "ps_merge00 5, 5, 0\n\t"
                     "ps_mul 0, 6, 5\n\t"
                     "ps_mul 0, 0, 5\n\t"
                     "ps_sub 0, 8, 0\n\t"
                     "ps_mul 5, 5, 0\n\t"
                     "ps_mul 0, 6, 5\n\t"
                     "ps_mul 0, 0, 5\n\t"
                     "ps_sub 0, 8, 0\n\t"
                     "ps_mul 5, 5, 0\n\t"
                     "ps_neg 2, 2\n\t"
                     "ps_mul 1, 1, 5\n\t"
                     "ps_mul 2, 2, 5\n\t"
                     "ps_mul 3, 3, 5\n\t"
                     "ps_sel 1, 7, 1, 12\n\t"
                     "ps_sel 2, 7, 2, 12\n\t"
                     "ps_sel 3, 7, 3, 12\n\t"
                     "add %[w1], %[w0], %[ws]\n\t"
                     "stfs 1, 0(%[w0])\n\t"
                     "stfs 2, 4(%[w0])\n\t"
                     "stfs 3, 8(%[w0])\n\t"
                     "ps_merge11 1, 1, 1\n\t"
                     "ps_merge11 2, 2, 2\n\t"
                     "ps_merge11 3, 3, 3\n\t"
                     "stfs 1, 0(%[w1])\n\t"
                     "stfs 2, 4(%[w1])\n\t"
                     "stfs 3, 8(%[w1])\n\t"
                     "add %[p], %[p], %[os2]\n\t"
                     "add %[q], %[q], %[os2]\n\t"
                     "add %[w0], %[w0], %[ws2]\n\t"
                     "bdnz 1b"
                     : [p] "+b"(p), [q] "+b"(q), [w0] "+b"(w0), [w1] "=&b"(w1)
                     : [k] "b"(k), [n] "r"(pairs), [ws] "r"(ws), [ws2] "r"(ws2), [os2] "r"(os2)
                     : "fr0", "fr1", "fr2", "fr3", "fr4", "fr5", "fr6", "fr7", "fr8", "fr9", "fr10", "fr11", "fr12", "ctr",
                       "memory");
}
#else
#define D3D8_COLOR_PAIRED 0
#endif

// vsh3: a bumped reflection's lookups at each vertex in one pass, from the outputs T1 to T3 (d3d8_dependent_vectors'
// N, their z, and E, their w): N's normalization colour (N / |N| / 2 + 1/2, alpha 1: combine.c dependent_lookups's
// colour 1) into word d1_at with `normal`, and with `reflect` R = 2 (N.E) / (N.N) N - E, the eye's reflection about
// N, at r_at: its direction for GX's sphere map (three words, sphere_direction_fast) with `sphere`, else its sphere-map
// coordinate (two). 1 / (N.N) is the square of N's reciprocal root, which the colour takes too: one or two reciprocal
// roots a vertex and no division, where the way before (d3d8vsh3old) took N and R twice, two roots and three
// divisions. Within 2^-17 of it.
static inline __attribute__((always_inline)) void dependent_words(const WlXboxVshOutput *o, uint32_t m, uint32_t *w,
                                                                  uint32_t count, uint32_t d1_at, uint32_t r_at,
                                                                  bool normal, bool reflect, bool sphere) {
    uint32_t i;

    for (i = 0; i < m; i++, w += count) {
        const float (*t)[4] = (const float (*)[4])o[i].t;
        const float n0 = t[1][2], n1 = t[2][2], n2 = t[3][2];
        const float nn = n0 * n0 + n1 * n1 + n2 * n2;
        // (d3d8_dependent_vectors' N.N > 1e-20: else R = -E; the colour's |N| > 1e-10 the same)
        const float rn = nn > 1.0e-20f ? d3d8_rsqrt(nn) : 0.0f;

        if (normal) {
            const float h = 0.5f * rn;
            const float rgba[4] = {n0 * h + 0.5f, n1 * h + 0.5f, n2 * h + 0.5f, 1.0f};

            w[d1_at] = color_word(rgba);
        }
        if (reflect) {
            const float e0 = t[1][3], e1 = t[2][3], e2 = t[3][3];
            const float k = 2.0f * (n0 * e0 + n1 * e1 + n2 * e2) * (rn * rn);
            const float r[3] = {k * n0 - e0, k * n1 - e1, k * n2 - e2};

            if (sphere) {
                sphere_direction_fast(r, w + r_at);
            } else {
                float st[2];

                d3d8_sphere_st_fast(r, st);
                put_f(&w[r_at], st[0]);
                put_f(&w[r_at + 1u], st[1]);
            }
        }
    }
}

#if D3D8_COLOR_PAIRED
// words2: dependent_words with N's colour and R's sphere-map direction (Halo's dc6482ca) of `pairs` pairs of vertices
// by paired singles, a vertex a slot: the same operations on the same singles in the same order (ps_mul, ps_add and
// ps_sub round as fmuls, fadds and fsubs; each slot's estimate frsqrte's then frsp's, d3d8_rsqrt's), so the same words
// to the bit. N and E of a vertex's T1 to T3 each a pair (its z and w: one psq_l), the two vertices' merged. Its tests
// without a branch: N.N - lo' >= 0 (lo' the float after 1e-20) by ps_sel, a NaN failing; a slot out of range its root
// made of 1 and then 0 (no invalid operation C does not do), R's direction's range sphere_column_paired's. The colour's
// bytes color_column_paired's (ps_sel then the u8 store through GQR6), its alpha 255. f0 to f13 alone (a callee-saved
// register's second slot is not saved by the prologue's stfd).
static void dependent_pairs(const WlXboxVshOutput *o, uint32_t pairs, uint32_t *w, uint32_t count, uint32_t d1_at,
                            uint32_t r_at) {
    // (lo' of 1e-20, 1, 1/2, 3/2, 255, 0, 2, lo' of 1e-30, FLT_MAX: each in both slots)
    static const uint32_t k[18] __attribute__((aligned(8))) = {
        0x1E3CE509u, 0x1E3CE509u, 0x3F800000u, 0x3F800000u, 0x3F000000u, 0x3F000000u, 0x3FC00000u, 0x3FC00000u,
        0x437F0000u, 0x437F0000u, 0x00000000u, 0x00000000u, 0x40000000u, 0x40000000u, 0x0DA24261u, 0x0DA24261u,
        0x7F7FFFFFu, 0x7F7FFFFFu};
    const char *p = (const char *)&o[0].t[1][2];
    char *c0 = (char *)(w + d1_at), *rp = (char *)(w + r_at), *c1, *r1;
    const uint32_t ws = count * 4u, ws2 = 2u * count * 4u;

    _Static_assert(sizeof(WlXboxVshOutput) == 172, "dependent_pairs' offsets: a vertex's outputs 172 bytes");
    if (pairs == 0) {
        return;
    }
    __asm__ volatile("mtctr %[n]\n\t"
                     "psq_l 0, 16(%[k]), 0, 0\n" // (1/2)
                     "1:\n\t"
                     // N and E: each component's pair (n, e) of a vertex, then the two vertices' merged
                     "psq_l 1, 0(%[p]), 0, 0\n\t"
                     "psq_l 2, 172(%[p]), 0, 0\n\t"
                     "ps_merge00 3, 1, 2\n\t"
                     "ps_merge11 4, 1, 2\n\t"
                     "psq_l 1, 16(%[p]), 0, 0\n\t"
                     "psq_l 2, 188(%[p]), 0, 0\n\t"
                     "ps_merge00 5, 1, 2\n\t"
                     "ps_merge11 6, 1, 2\n\t"
                     "psq_l 1, 32(%[p]), 0, 0\n\t"
                     "psq_l 2, 204(%[p]), 0, 0\n\t"
                     "ps_merge00 7, 1, 2\n\t"
                     "ps_merge11 8, 1, 2\n\t"
                     // rn = N.N > 1e-20 ? d3d8_rsqrt(N.N) : 0
                     "ps_mul 9, 3, 3\n\t"
                     "ps_mul 10, 5, 5\n\t"
                     "ps_add 9, 9, 10\n\t"
                     "ps_mul 10, 7, 7\n\t"
                     "ps_add 9, 9, 10\n\t"
                     "psq_l 10, 0(%[k]), 0, 0\n\t"
                     "ps_sub 10, 9, 10\n\t"
                     "psq_l 11, 8(%[k]), 0, 0\n\t"
                     "ps_sel 11, 10, 9, 11\n\t"
                     "ps_merge11 12, 11, 11\n\t"
                     "frsqrte 13, 11\n\t"
                     "frsqrte 12, 12\n\t"
                     "frsp 13, 13\n\t"
                     "frsp 12, 12\n\t"
                     "ps_merge00 12, 13, 12\n\t"
                     "ps_mul 13, 11, 0\n\t"
                     "psq_l 2, 24(%[k]), 0, 0\n\t"
                     "ps_mul 1, 13, 12\n\t"
                     "ps_mul 1, 1, 12\n\t"
                     "ps_sub 1, 2, 1\n\t"
                     "ps_mul 12, 12, 1\n\t"
                     "ps_mul 1, 13, 12\n\t"
                     "ps_mul 1, 1, 12\n\t"
                     "ps_sub 1, 2, 1\n\t"
                     "ps_mul 12, 12, 1\n\t"
                     "psq_l 1, 40(%[k]), 0, 0\n\t"
                     "ps_sel 12, 10, 12, 1\n\t"
                     // N's colour: N rn / 2 + 1/2, then byte01's v 255 + 1/2 and its select; alpha 255
                     "ps_mul 11, 12, 0\n\t"
                     "ps_mul 1, 3, 11\n\t"
                     "ps_add 1, 1, 0\n\t"
                     "ps_mul 2, 5, 11\n\t"
                     "ps_add 2, 2, 0\n\t"
                     "ps_mul 10, 7, 11\n\t"
                     "ps_add 10, 10, 0\n\t"
                     "psq_l 11, 32(%[k]), 0, 0\n\t"
                     "ps_mul 1, 1, 11\n\t"
                     "ps_add 1, 1, 0\n\t"
                     "ps_mul 2, 2, 11\n\t"
                     "ps_add 2, 2, 0\n\t"
                     "ps_mul 10, 10, 11\n\t"
                     "ps_add 10, 10, 0\n\t"
                     "psq_l 13, 40(%[k]), 0, 0\n\t"
                     "ps_sel 1, 1, 1, 13\n\t"
                     "ps_sel 2, 2, 2, 13\n\t"
                     "ps_sel 10, 10, 10, 13\n\t"
                     "add %[c1], %[c0], %[ws]\n\t"
                     "ps_merge00 13, 1, 2\n\t"
                     "psq_st 13, 0(%[c0]), 0, 6\n\t"
                     "ps_merge00 13, 10, 11\n\t"
                     "psq_st 13, 2(%[c0]), 0, 6\n\t"
                     "ps_merge11 13, 1, 2\n\t"
                     "psq_st 13, 0(%[c1]), 0, 6\n\t"
                     "ps_merge10 13, 10, 11\n\t"
                     "psq_st 13, 2(%[c1]), 0, 6\n\t"
                     // R = 2 (N.E) rn^2 N - E
                     "ps_mul 1, 3, 4\n\t"
                     "ps_mul 2, 5, 6\n\t"
                     "ps_add 1, 1, 2\n\t"
                     "ps_mul 2, 7, 8\n\t"
                     "ps_add 1, 1, 2\n\t"
                     "psq_l 2, 48(%[k]), 0, 0\n\t"
                     "ps_mul 1, 2, 1\n\t"
                     "ps_mul 2, 12, 12\n\t"
                     "ps_mul 1, 1, 2\n\t"
                     "ps_mul 3, 1, 3\n\t"
                     "ps_sub 3, 3, 4\n\t"
                     "ps_mul 5, 1, 5\n\t"
                     "ps_sub 5, 5, 6\n\t"
                     "ps_mul 7, 1, 7\n\t"
                     "ps_sub 7, 7, 8\n\t"
                     // its direction: sphere_column_paired's
                     "ps_mul 4, 3, 3\n\t"
                     "ps_mul 6, 5, 5\n\t"
                     "ps_add 4, 4, 6\n\t"
                     "ps_mul 6, 7, 7\n\t"
                     "ps_add 4, 4, 6\n\t"
                     "psq_l 6, 56(%[k]), 0, 0\n\t"
                     "psq_l 8, 64(%[k]), 0, 0\n\t"
                     "ps_sub 10, 4, 6\n\t"
                     "ps_sub 6, 8, 4\n\t"
                     "ps_sel 10, 10, 6, 10\n\t"
                     "psq_l 11, 24(%[k]), 0, 0\n\t"
                     "ps_sel 4, 10, 4, 11\n\t"
                     "ps_merge11 6, 4, 4\n\t"
                     "frsqrte 8, 4\n\t"
                     "frsqrte 6, 6\n\t"
                     "frsp 8, 8\n\t"
                     "frsp 6, 6\n\t"
                     "ps_merge00 6, 8, 6\n\t"
                     "ps_mul 8, 4, 0\n\t"
                     "ps_mul 1, 8, 6\n\t"
                     "ps_mul 1, 1, 6\n\t"
                     "ps_sub 1, 11, 1\n\t"
                     "ps_mul 6, 6, 1\n\t"
                     "ps_mul 1, 8, 6\n\t"
                     "ps_mul 1, 1, 6\n\t"
                     "ps_sub 1, 11, 1\n\t"
                     "ps_mul 6, 6, 1\n\t"
                     "ps_neg 5, 5\n\t"
                     "ps_mul 3, 3, 6\n\t"
                     "ps_mul 5, 5, 6\n\t"
                     "ps_mul 7, 7, 6\n\t"
                     "psq_l 1, 40(%[k]), 0, 0\n\t"
                     "ps_sel 3, 10, 3, 1\n\t"
                     "ps_sel 5, 10, 5, 1\n\t"
                     "ps_sel 7, 10, 7, 1\n\t"
                     "add %[r1], %[rp], %[ws]\n\t"
                     "ps_merge00 2, 3, 5\n\t"
                     "psq_st 2, 0(%[rp]), 0, 0\n\t"
                     "stfs 7, 8(%[rp])\n\t"
                     "ps_merge11 2, 3, 5\n\t"
                     "psq_st 2, 0(%[r1]), 0, 0\n\t"
                     "ps_merge11 7, 7, 7\n\t"
                     "stfs 7, 8(%[r1])\n\t"
                     "addi %[p], %[p], 344\n\t"
                     "add %[c0], %[c0], %[ws2]\n\t"
                     "add %[rp], %[rp], %[ws2]\n\t"
                     "bdnz 1b"
                     : [p] "+b"(p), [c0] "+b"(c0), [rp] "+b"(rp), [c1] "=&b"(c1), [r1] "=&b"(r1)
                     : [k] "b"(k), [n] "r"(pairs), [ws] "r"(ws), [ws2] "r"(ws2)
                     : "fr0", "fr1", "fr2", "fr3", "fr4", "fr5", "fr6", "fr7", "fr8", "fr9", "fr10", "fr11", "fr12",
                       "fr13", "ctr", "memory");
}
#endif

// words2: dependent_words(normal, reflect, sphere) of m vertices: by pairs on the console (dependent_pairs), the last
// of an odd count and every vertex elsewhere C's
static void dependent_words_nrs(const WlXboxVshOutput *o, uint32_t m, uint32_t *w, uint32_t count, uint32_t d1_at,
                                uint32_t r_at) {
#if D3D8_COLOR_PAIRED
    if (!g_words2_old) {
        dependent_pairs(o, m / 2u, w, count, d1_at, r_at);
        if (m & 1u) {
            dependent_words(o + (m - 1u), 1, w + (size_t)(m - 1u) * count, count, d1_at, r_at, true, true, true);
        }
        return;
    }
#endif
    dependent_words(o, m, w, count, d1_at, r_at, true, true, true);
}

// what a coordinate sent is made of (WordsPlan)
enum {
    SEND_INPUT,   // a texgen stage's register as fetched (x, y)
    SEND_PLAIN,   // the program's (s, t) by the stage's scale, divided by q where projective (stage_coord)
    SEND_SPECIAL, // a sphere map's (s, t) by the processor, a volume's (stage_coord)
    SEND_REFLECT, // a bumped reflection's: stage 3's sphere map of R by the processor
    SEND_SPHERE,  // a sphere map's direction for GX (three words after the position)
    SEND_SPHERE_R // ... R's
};
typedef struct WordsSend {
    uint8_t kind, stage, reg, at;
} WordsSend;

// The outputs straight into GX's words (dev->words): the position's (v0 as fetched where GX's transform unit takes
// it, else into dev->verts for the fit and emit_words), the sphere maps' directions GX makes the coordinates from (one
// in three words, two in nine: GX's normal, binormal and tangent), the colours, the fog in colour 1's alpha, the
// coordinates sent (a texgen stage's register as fetched, the others the processor's). With no texgen and no sphere
// map the words are draw.c vertex_words's of the vertices verts_from_outputs makes, to the bit. false: no room.
// skinkeys: a blended palette draw's index words (0, or approxskin's with its texture matrix's row) and positions in
// pixels, each its pair's rows at the weights 0 and their change by its weights (D3d8SkinBlend), times v0 as fetched
// (one weight, Halo's: the products with v0 first, then the weight's)
static void blend_words(const WlD3d8Device *dev, uint32_t m, uint32_t *words, uint32_t count, const D3d8Approx *ap) {
    const D3d8SkinBlend *b = &dev->blend;
    const D3d8ProgramShape *shape = &dev->vs->shape;
    const uint8_t *slot = dev->skin.slot;
    uint32_t i, *w = words;
    unsigned n, r;

    for (i = 0; i < m; i++, w += count) {
        const float(*in)[4] = (const float(*)[4])dev->inputs[i];
        const float p0 = in[D3D8_VSDE_POSITION][0], p1 = in[D3D8_VSDE_POSITION][1], p2 = in[D3D8_VSDE_POSITION][2];
        const unsigned t = slot[i];
        const float(*a)[4] = (const float(*)[4])b->pos0[t];
        float q[3];

        for (r = 0; r < 3; r++) {
            q[r] = a[r][0] * p0 + a[r][1] * p1 + a[r][2] * p2 + a[r][3];
        }
        for (n = 0; n < b->weights; n++) {
            const unsigned at = shape->blend_weight_at[n];
            const float x = in[at / 4u][at % 4u];
            const float(*d)[4] = (const float(*)[4])b->posd[t][n];

            for (r = 0; r < 3; r++) {
                q[r] += x * (d[r][0] * p0 + d[r][1] * p1 + d[r][2] * p2 + d[r][3]);
            }
        }
        w[0] = ap != NULL ? ap->word[t] : 0u;
        put_f(&w[1], q[0]);
        put_f(&w[2], q[1]);
        put_f(&w[3], q[2]);
    }
}

// a lit vertex's colour 0 word: white, its alpha (words_from_outputs's)
static inline uint32_t lit_word(const D3d8Lit *l, uint32_t i, const float *a) {
    return 0xFFFFFF00u | (!l->alpha_each   ? l->alpha
                          : l->alpha_slice  ? l->alpha_bytes[i] // (skinrest: from the world position)
                          : l->alpha_square ? byte01(a[0] * a[0] + a[1] * a[1] + a[2] * a[2])
                                            : byte01(a[l->alpha_c] * l->alpha_sign));
}

// litplan: blend_words' vertices of one weight (Halo's), the sums in registers (the products and sums of the loop
// over the weights in its order: to the bit), and with `l` a lit draw's normal (at word n: blend_normals', or as
// fetched) and colour 0's word (at word c, unless c is ~0) in the same pass, words_from_outputs's loop for them not run
static __attribute__((noinline)) void blend_words_one(const WlD3d8Device *dev, uint32_t m, uint32_t *words,
                                                      uint32_t count, const D3d8Approx *ap, const D3d8Lit *l,
                                                      bool blend_normal, uint32_t n_at, uint32_t c_at) {
    const D3d8SkinBlend *b = &dev->blend;
    const uint8_t *slot = dev->skin.slot;
    const unsigned at = dev->vs->shape.blend_weight_at[0];
    const uint32_t *index = ap != NULL ? ap->word : NULL;
    uint32_t i, *w = words;

    for (i = 0; i < m; i++, w += count) {
        const float *in = (const float *)(const void *)dev->inputs[i]; // (the vertex's registers, 4 floats each)
        const float p0 = in[4u * D3D8_VSDE_POSITION], p1 = in[4u * D3D8_VSDE_POSITION + 1u];
        const float p2 = in[4u * D3D8_VSDE_POSITION + 2u], x = in[at];
        const unsigned t = slot[i];
        const float(*a)[4] = (const float(*)[4])b->pos0[t];
        const float(*d)[4] = (const float(*)[4])b->posd[t][0];
        float q0, q1, q2;

        q0 = a[0][0] * p0 + a[0][1] * p1 + a[0][2] * p2 + a[0][3];
        q1 = a[1][0] * p0 + a[1][1] * p1 + a[1][2] * p2 + a[1][3];
        q2 = a[2][0] * p0 + a[2][1] * p1 + a[2][2] * p2 + a[2][3];
        q0 += x * (d[0][0] * p0 + d[0][1] * p1 + d[0][2] * p2 + d[0][3]);
        q1 += x * (d[1][0] * p0 + d[1][1] * p1 + d[1][2] * p2 + d[1][3]);
        q2 += x * (d[2][0] * p0 + d[2][1] * p1 + d[2][2] * p2 + d[2][3]);
        w[0] = index != NULL ? index[t] : 0u;
        put_f(&w[1], q0);
        put_f(&w[2], q1);
        put_f(&w[3], q2);
        if (l != NULL) {
            const float *ln = blend_normal ? b->normal[i] : dev->inputs[i][l->reg];

            put_f(&w[n_at], ln[0]);
            put_f(&w[n_at + 1u], ln[1]);
            put_f(&w[n_at + 2u], ln[2]);
            if (c_at != ~0u) {
                w[c_at] = lit_word(l, i, dev->inputs[i][l->alpha_reg]);
            }
        }
    }
}

// vtx2: a lit palette draw's words_columns palette column and words_from_outputs's lighting loop in one pass, at -O2
// (the Wii's) without the loop's choice of colour 0's word at each vertex: each vertex's matrix index word iw[its key]
// (its key's index, or approxskin's word with its texture matrix's row), v0 as fetched, the normal GX lights colour 0
// from (v[reg] as fetched, words 4 to 6) and colour 0's word at c_at (lit_word's, of `mode`: 0 the one alpha, 1 the
// slice's bytes, 2 the squared length, 3 a component; 4 none), the same words in the same places
static inline __attribute__((always_inline)) void palette_lit_columns(const WlD3d8Device *dev, uint32_t m,
                                                                      uint32_t *words, uint32_t count,
                                                                      const uint32_t *iw, uint32_t c_at,
                                                                      const unsigned mode, const bool pairs) {
    const D3d8Lit *l = &dev->lit;
    const float (*const in)[D3D8_REGS][4] = (const float (*)[D3D8_REGS][4])dev->inputs;
    const uint8_t *const slot = dev->skin.slot, *const bytes = l->alpha_bytes;
    const unsigned reg = l->reg, areg = l->alpha_reg, ac = l->alpha_c;
    const float sign = l->alpha_sign;
    const uint32_t one_word = 0xFFFFFF00u | l->alpha;
    uint32_t i, *w;

    for (i = 0, w = words; i < m; i++, w += count) {
        const float *p = in[i][D3D8_VSDE_POSITION], *ln = in[i][reg], *a = in[i][areg];

        w[0] = iw[slot[i]];
        if (pairs) {
            // (words2: x and y, and the normal's x and y, each one move)
            put_pair(&w[1], p);
            put_f(&w[3], p[2]);
            put_pair(&w[4], ln);
            put_f(&w[6], ln[2]);
        } else {
            put_f(&w[1], p[0]);
            put_f(&w[2], p[1]);
            put_f(&w[3], p[2]);
            put_f(&w[4], ln[0]);
            put_f(&w[5], ln[1]);
            put_f(&w[6], ln[2]);
        }
        if (mode == 0u) {
            w[c_at] = one_word;
        } else if (mode == 1u) {
            w[c_at] = 0xFFFFFF00u | bytes[i];
        } else if (mode == 2u) {
            w[c_at] = 0xFFFFFF00u | byte01(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        } else if (mode == 3u) {
            w[c_at] = 0xFFFFFF00u | byte01(a[ac] * sign);
        }
    }
}

static void palette_lit_words(const WlD3d8Device *dev, uint32_t m, uint32_t *words, uint32_t count,
                              const D3d8Approx *ap, uint32_t c_at, unsigned mode) {
    uint32_t iw[D3D8_SKIN_KEYS], t;

    for (t = 0; t < dev->skin.keys; t++) { // (skin3: the draw's keys, every vertex's slot below them)
        iw[t] = ap != NULL ? ap->word[t] : dev->skin.index[t];
    }
    if (g_words2_old) {
        switch (mode) {
        case 0: palette_lit_columns(dev, m, words, count, iw, c_at, 0u, false); break;
        case 1: palette_lit_columns(dev, m, words, count, iw, c_at, 1u, false); break;
        case 2: palette_lit_columns(dev, m, words, count, iw, c_at, 2u, false); break;
        case 3: palette_lit_columns(dev, m, words, count, iw, c_at, 3u, false); break;
        default: palette_lit_columns(dev, m, words, count, iw, c_at, 4u, false); break;
        }
        return;
    }
    switch (mode) {
    case 0: palette_lit_columns(dev, m, words, count, iw, c_at, 0u, true); break;
    case 1: palette_lit_columns(dev, m, words, count, iw, c_at, 1u, true); break;
    case 2: palette_lit_columns(dev, m, words, count, iw, c_at, 2u, true); break;
    case 3: palette_lit_columns(dev, m, words, count, iw, c_at, 3u, true); break;
    default: palette_lit_columns(dev, m, words, count, iw, c_at, 4u, true); break;
    }
}

// drawoh2: words_from_outputs's per-vertex loop (its position, colour 0 at word k and colour 1 at k + 1) a column at a
// time, each column's kind chosen once: the same words in the same places
static void words_columns(WlD3d8Device *dev, uint32_t m, const VertexPlan *vp, uint32_t *words, uint32_t count,
                          uint32_t k, const D3d8Approx *ap, bool blend, bool each0, bool d1_later, bool normal,
                          uint32_t c0, uint32_t c1, bool fog_each, bool pos_done) {
    const WlXboxVshOutput *const o = dev->outputs;
    const float (*const in)[D3D8_REGS][4] = (const float (*)[D3D8_REGS][4])dev->inputs;
    const bool w2 = !g_words2_old, w2_old = !w2; // (words2: read once, the stores below may alias it)
    uint32_t i, *w;

    if (vp->palette && blend) {
        // (skinkeys: made before the loop, blend_words)
    } else if (vp->palette && pos_done) {
        // (vtx2: palette_lit_words's)
    } else if (vp->palette) {
        // (its matrix's index as GX takes it, GX_PNMTX0 + 3 k, then v0 as fetched)
        const uint32_t *const aw = ap != NULL ? ap->word : NULL;
        const uint8_t *const index = dev->skin.index, *const slot = dev->skin.slot;

        for (i = 0, w = words; i < m && w2; i++, w += count) {
            const float *p = in[i][D3D8_VSDE_POSITION];
            const unsigned t = slot[i];

            w[0] = aw != NULL ? aw[t] : index[t];
            put_pair(&w[1], p); // (words2: x and y one move)
            put_f(&w[3], p[2]);
        }
        for (i = 0, w = words; i < m && w2_old; i++, w += count) {
            const float *p = in[i][D3D8_VSDE_POSITION];
            const unsigned t = slot[i];

            w[0] = aw != NULL ? aw[t] : index[t];
            put_f(&w[1], p[0]);
            put_f(&w[2], p[1]);
            put_f(&w[3], p[2]);
        }
    } else if (vp->keyed && pos_done) {
        // (vtx2: d3d8_keyed_words's)
    } else if (vp->keyed) {
        // (particles: the clip-space x, y and w)
        for (i = 0, w = words; i < m; i++, w += count) {
            put_f(&w[0], o[i].clip[0]);
            put_f(&w[1], o[i].clip[1]);
            put_f(&w[2], o[i].clip[3]);
        }
    } else if (vp->xf) {
        // (v0 as fetched, which GX's position matrix transforms; words2: x and y one move)
        for (i = 0, w = words; i < m && w2; i++, w += count) {
            const float *p = in[i][D3D8_VSDE_POSITION];

            put_pair(&w[0], p);
            put_f(&w[2], p[2]);
        }
        for (i = 0, w = words; i < m && w2_old; i++, w += count) {
            const float *p = in[i][D3D8_VSDE_POSITION];

            put_f(&w[0], p[0]);
            put_f(&w[1], p[1]);
            put_f(&w[2], p[2]);
        }
    } else {
        // (the fit's and emit_words's)
        D3d8Vertex *const v = dev->verts;
        const float zscale = dev->zscale;

        for (i = 0; i < m; i++) {
            v[i].x = o[i].position[0];
            v[i].y = o[i].position[1];
            v[i].depth = o[i].position[2] / zscale;
            v[i].w = o[i].clip_captured ? o[i].clip[3] : 1.0f;
        }
    }
    if (each0 && (vp->once & WL_XBOX_VSH_LIVE_D0)) {
        for (i = 0, w = words + k; i < m; i++, w += count) {
            *w = c0;
        }
    } else if (each0) {
        for (i = 0, w = words + k; i < m; i++, w += count) {
            *w = color_word(o[i].d0);
        }
    }
    if (d1_later) {
        // (dependent_words's, or color_column_paired's)
    } else if (normal) {
        // (colour 1 the normalization cube map's texel at N: a bumped reflection's, combine.c dependent_lookups)
        float nv[3] = {0.0f, 0.0f, 0.0f}, rv[3] = {0.0f, 0.0f, 0.0f};
        unsigned n;

        for (i = 0, w = words + k + 1u; i < m; i++, w += count) {
            float len, rgba[4];

            d3d8_dependent_vectors((const float (*)[4])o[i].t, nv, rv);
            len = wl_sqrtf_exact(nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2]);
            len = len > 1.0e-10f ? 0.5f / len : 0.0f;
            for (n = 0; n < 3; n++) {
                rgba[n] = nv[n] * len + 0.5f;
            }
            rgba[3] = 1.0f;
            *w = color_word(rgba);
        }
    } else if (vp->two) {
        const bool once1 = (vp->once & WL_XBOX_VSH_LIVE_D1) != 0, fog = vp->fog, table = vp->fog_table;
        const uint32_t fog_byte = vp->fog_byte;

        for (i = 0, w = words + k + 1u; i < m; i++, w += count) {
            uint32_t d1 = once1 ? c1 : color_word(o[i].d1);

            if (fog_each) {
                // oFog: the factor itself (the table off), or the distance the table's function takes
                d1 = (d1 & ~0xFFu) | byte01(table ? fog_factor(dev, fabsf(o[i].fog)) : o[i].fog);
            } else if (fog) {
                d1 = (d1 & ~0xFFu) | fog_byte;
            }
            *w = d1;
        }
    }
}

// skinarrays: a word of register r's component c as fetched: kept with the buffer where a stream gives r, else the
// current value's, the same at every vertex
static inline uint16_t skin_word_kind(const D3d8Decl *decl, unsigned r, unsigned c) {
    return streamed_components(decl, r) != 0 ? (uint16_t)(D3D8_WK_REG + 4u * r + c) : (uint16_t)D3D8_WK_UNIFORM;
}


// pv3: the lit normal's three words at at0 + 3 (ln0 the first vertex's, each lst floats on) and colour 0's alpha word
// at k, drawoh2's loop's `mode` (0 the one alpha, 1 the slice's bytes, 2 the squared length, 3 a component; 4: no
// word) made once, a loop of its own for each; with `tz` the tangent's three zero words at at0 + 9 too (a sphere
// map's binormal sent after the normal)
static inline __attribute__((always_inline)) void lit_columns_one(const WlD3d8Device *dev, const D3d8Lit *l,
                                                                  uint32_t *w, uint32_t m, uint32_t count,
                                                                  const float *ln, uint32_t lst, uint32_t at0,
                                                                  uint32_t k, const unsigned mode, const bool tz) {
    const float (*const in)[D3D8_REGS][4] = (const float (*)[D3D8_REGS][4])dev->inputs;
    const unsigned areg = l->alpha_reg, ac = l->alpha_c, n_at = at0 + 3u, t_at = at0 + 9u;
    const float sign = l->alpha_sign;
    const uint8_t *const bytes = l->alpha_bytes;
    const uint32_t one_word = 0xFFFFFF00u | l->alpha;
    uint32_t i;

    for (i = 0; i < m; i++, w += count, ln += lst) {
        const float *a = in[i][areg];

        put_f(&w[n_at], ln[0]);
        put_f(&w[n_at + 1u], ln[1]);
        put_f(&w[n_at + 2u], ln[2]);
        if (mode == 0u) {
            w[k] = one_word;
        } else if (mode == 1u) {
            w[k] = 0xFFFFFF00u | bytes[i];
        } else if (mode == 2u) {
            w[k] = 0xFFFFFF00u | byte01(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        } else if (mode == 3u) {
            w[k] = 0xFFFFFF00u | byte01(a[ac] * sign);
        }
        if (tz) {
            w[t_at] = w[t_at + 1u] = w[t_at + 2u] = 0u;
        }
    }
}

static void lit_columns_tz(const WlD3d8Device *dev, const D3d8Lit *l, uint32_t *w, uint32_t m, uint32_t count,
                           const float *ln, uint32_t lst, uint32_t at0, uint32_t k, unsigned mode) {
    switch (mode) {
    case 0: lit_columns_one(dev, l, w, m, count, ln, lst, at0, k, 0u, true); break;
    case 1: lit_columns_one(dev, l, w, m, count, ln, lst, at0, k, 1u, true); break;
    case 2: lit_columns_one(dev, l, w, m, count, ln, lst, at0, k, 2u, true); break;
    case 3: lit_columns_one(dev, l, w, m, count, ln, lst, at0, k, 3u, true); break;
    default: lit_columns_one(dev, l, w, m, count, ln, lst, at0, k, 4u, true); break;
    }
}

static void lit_columns_n(const WlD3d8Device *dev, const D3d8Lit *l, uint32_t *w, uint32_t m, uint32_t count,
                          const float *ln, uint32_t lst, uint32_t at0, uint32_t k, unsigned mode) {
    switch (mode) {
    case 0: lit_columns_one(dev, l, w, m, count, ln, lst, at0, k, 0u, false); break;
    case 1: lit_columns_one(dev, l, w, m, count, ln, lst, at0, k, 1u, false); break;
    case 2: lit_columns_one(dev, l, w, m, count, ln, lst, at0, k, 2u, false); break;
    case 3: lit_columns_one(dev, l, w, m, count, ln, lst, at0, k, 3u, false); break;
    default: lit_columns_one(dev, l, w, m, count, ln, lst, at0, k, 4u, false); break;
    }
}

// pv3: the paired-single kernels against C's (d3d8_internal.h d3d8_pv3_check): sphere_column_paired's words of
// directions of every exponent, both signs, zeros, denormals, infinities and NaNs against sphere_direction_two's
// (an odd vertex sphere_direction_fast's, as words_from_outputs sends them)
enum { PV3_CHECK = 64 };
unsigned d3d8_pv3_check(unsigned rounds) {
    unsigned bad = 0;
#if D3D8_COLOR_PAIRED
    static WlXboxVshOutput o[PV3_CHECK];
    static uint32_t w1[PV3_CHECK * 5], w2[PV3_CHECK * 5];
    uint32_t rng = 0x9e3779b9u, r, i, j;

    for (r = 0; r < rounds; r++) {
        const unsigned stage = r & 3u, scale = r % 5u; // (directions of one size a round: 2^-60 .. 2^60)

        for (i = 0; i < PV3_CHECK; i++) {
            for (j = 0; j < 3; j++) {
                uint32_t u;

                rng = rng * 1664525u + 1013904223u;
                u = rng ^ rng >> 15;
                if ((u & 15u) == 0) {
                    u &= 0x807FFFFFu; // (a denormal or a zero)
                } else if ((u & 31u) == 1u) {
                    u |= 0x7F800000u; // (an infinity or a NaN)
                } else if ((u & 15u) < 12u) {
                    u = (u & 0x807FFFFFu) | (uint32_t)(67u + 30u * scale + (u >> 8 & 15u)) << 23;
                }
                memcpy(&o[i].t[stage][j], &u, sizeof u);
            }
        }
        memset(w1, 0xA5, sizeof w1);
        memset(w2, 0xA5, sizeof w2);
        for (i = 0; i + 1u < PV3_CHECK - (r & 1u); i += 2u) {
            sphere_direction_two(o[i].t[stage], o[i + 1u].t[stage], w1 + 5u * i + 1u, w1 + 5u * (i + 1u) + 1u);
        }
        if (r & 1u) {
            sphere_direction_fast(o[i].t[stage], w1 + 5u * i + 1u);
        }
        sphere_column_paired(o[0].t[stage], (PV3_CHECK - (r & 1u)) / 2u, w2 + 1u, 5u);
        if (r & 1u) {
            sphere_direction_fast(o[i].t[stage], w2 + 5u * i + 1u);
        }
        for (i = 0; i < PV3_CHECK * 5u; i++) {
            bad += w1[i] != w2[i] ? 1u : 0u;
        }
    }
#else
    (void)rounds;
#endif
    return bad;
}

// words2: the paired-single kernel against C's (d3d8_internal.h d3d8_words2_check): dependent_pairs' words of N and
// E of every exponent, both signs, zeros, denormals, infinities and NaNs against dependent_words' (NaNs alike)
#if D3D8_COLOR_PAIRED
enum { W2_CHECK = 64, W2_COUNT = 9 };
static float w2_number(uint32_t *rng, unsigned scale) {
    uint32_t u;
    float f;

    *rng = *rng * 1664525u + 1013904223u;
    u = *rng ^ *rng >> 15;
    if ((u & 15u) == 0) {
        u &= 0x807FFFFFu; // (a denormal or a zero)
    } else if ((u & 31u) == 1u) {
        u |= 0x7F800000u; // (an infinity or a NaN)
    } else if ((u & 15u) < 12u) {
        u = (u & 0x807FFFFFu) | (uint32_t)(97u + 15u * scale + (u >> 8 & 15u)) << 23; // (2^-30 .. 2^45)
    }
    memcpy(&f, &u, sizeof f);
    return f;
}

static unsigned w2_differ(const uint32_t *a, const uint32_t *b, uint32_t n) {
    unsigned bad = 0;
    uint32_t i;

    for (i = 0; i < n; i++) {
        const bool nans = (a[i] & 0x7F800000u) == 0x7F800000u && (a[i] & 0x007FFFFFu) != 0 &&
                          (b[i] & 0x7F800000u) == 0x7F800000u && (b[i] & 0x007FFFFFu) != 0;

        bad += a[i] != b[i] && !nans ? 1u : 0u;
    }
    return bad;
}
#endif

unsigned d3d8_words2_check(unsigned rounds) {
    unsigned bad = 0;
#if D3D8_COLOR_PAIRED
    static WlXboxVshOutput o[W2_CHECK];
    static uint32_t w1[W2_CHECK * W2_COUNT], w2[W2_CHECK * W2_COUNT];
    uint32_t rng = 0x2545f491u, r, i, j;
    const bool was = g_words2_old;

    for (r = 0; r < rounds; r++) {
        const unsigned scale = r % 5u;
        const uint32_t m = W2_CHECK - (r & 1u); // (an odd count's last vertex C's)

        for (i = 0; i < W2_CHECK; i++) {
            for (j = 1; j < 4; j++) {
                o[i].t[j][2] = w2_number(&rng, scale);
                o[i].t[j][3] = w2_number(&rng, (scale + r / 5u) % 5u);
            }
        }
        memset(w1, 0xA5, sizeof w1);
        memset(w2, 0xA5, sizeof w2);
        dependent_words(o, m, w1, W2_COUNT, 3, 5, true, true, true);
        g_words2_old = false;
        dependent_words_nrs(o, m, w2, W2_COUNT, 3, 5);
        g_words2_old = was;
        bad += w2_differ(w1, w2, W2_CHECK * W2_COUNT);
    }
#endif
    (void)rounds;
    return bad;
}

static bool words_from_outputs(WlD3d8Device *dev, uint32_t m, const D3d8Combine *c, const VertexPlan *vp,
                               uint8_t tg) {
    D3d8ProgramWords *pw = &dev->words;
    const D3d8ProgramShape *shape = &dev->vs->shape;
    uint32_t i, k, n, count, sends = 0, spheres = 0, flat = 0, *words, c0 = 0, c1 = 0;
    uint32_t reflect = (c->dependent & D3D8_DEP_REFLECT) ? 1u << 3 : 0u;
    // (the position's first word: after the matrix index of a palette's vertex)
    const uint32_t at0 = vp->palette ? 1u : 0u;
    // (the sphere maps GX makes: two at most, none beside a projective stage's. With the palette too (skintex): a
    // vertex's matrix index chooses its position and normal matrices, not a coordinate's, which stays the generator's
    // (the RVL SDK's GXSetCurrentMtx and GXSetVtxDesc pages), and a generator reads the normal as sent ("Input
    // coordinates for GX_TG_MTX2x4 and GX_TG_MTX3x4 functions are the untransformed vertex data": the GC Graphics
    // Programmer's Guide, 5). The switch d3d8skintexold: none with the palette, as before)
    uint32_t cand = vp->palette && g_skintex_old ? 0u : (c->x.sphere & ~vp->projective) | reflect, gx_sphere = 0;
    WordsSend send[D3D8_STAGES];
    float nv[3] = {0.0f, 0.0f, 0.0f}, rv[3] = {0.0f, 0.0f, 0.0f};
    bool normal = vp->two && (c->dependent & D3D8_DEP_NORMAL), fog_each = vp->fog && !(vp->once & WL_XBOX_VSH_LIVE_FOG);
    // (vsh3: a bumped reflection's N and R made in one pass, dependent_words)
    const bool fused = c->dependent != 0 && !dev->vsh3_old;
    // (vsh3: the colours made at each vertex by paired singles after the loop, color_column_paired, on the Wii)
    const bool paired0 = D3D8_COLOR_PAIRED && !dev->vsh3_old && !(vp->once & WL_XBOX_VSH_LIVE_D0) && !vp->lit;
    // (skinlight: a lit colour 0's normal, v[reg] as fetched, the first three numbers after the position: GX's normal,
    // a sphere map's direction then its binormal)
    const uint32_t lit = vp->lit ? 1u : 0u;
    const bool each0 = !paired0 && !lit; // (colour 0's word a vertex at a time in the loop below)
    const bool paired1 = D3D8_COLOR_PAIRED && !dev->vsh3_old && !(vp->once & WL_XBOX_VSH_LIVE_D1) && vp->two && !normal;
    bool normal_made = false;
    uint32_t d1_at;
    // (approxskin: the colours GX's registers hold not sent; each vertex's index word with its texture matrix's row)
    const D3d8Approx *ap = vp->palette && dev->approx.draw == dev->draw ? &dev->approx : NULL;
    const uint32_t colors = c->colors - (ap != NULL ? (ap->colors_register & 1u) + (ap->colors_register >> 1 & 1u) : 0u);
    // (skinkeys: the position, and a lit one's normal, blended by the processor: skin_blend_plan, program_light.c)
    const bool blend = vp->palette && d3d8_blend_on(dev);
    const bool blend_normal = blend && vp->lit && dev->blend.normal_draw == dev->draw;
    const bool pv3_old = d3d8_pv3_old();
    bool tz_done = false; // (pv3: the tangent's zero words made with the lit normal's: lit_columns_tz)

    for (k = 0; k < vp->count; k++) {
        n = vp->list[k];
        gx_sphere |= cand & (1u << n);
    }
    for (n = 0; n < D3D8_STAGES; n++) {
        spheres += gx_sphere >> n & 1u;
    }
    if (spheres > 2u || (vp->projective & c->x.sphere) != 0) {
        gx_sphere = 0;
        spheres = 0;
    }
    // (the 2D coordinates' first word)
    flat = at0 + 3u + (spheres + lit == 0u ? 0u : spheres + lit == 1u ? 3u : 9u) + colors;
    count = flat;
    spheres = 0;
    for (k = 0; k < vp->count; k++) {
        WordsSend *s = &send[sends];

        n = vp->list[k];
        if ((tg & (1u << n)) && pw->first[n] != n) {
            continue; // (GX's texgen makes it from an earlier stage's input)
        }
        s->stage = (uint8_t)n;
        s->reg = (tg & (1u << n)) ? shape->tg_source[n] : 0u;
        if (gx_sphere & (1u << n)) {
            s->kind = (reflect & (1u << n)) ? SEND_SPHERE_R : SEND_SPHERE;
            s->at = (uint8_t)(at0 + 3u + 3u * (lit + spheres++));
        } else {
            s->kind = (tg & (1u << n)) ? SEND_INPUT : (reflect & (1u << n)) ? SEND_REFLECT
                    : (vp->special & (1u << n)) ? SEND_SPECIAL : SEND_PLAIN;
            s->at = (uint8_t)count;
            count += 2u;
        }
        sends++;
    }
    words = d3d8_words_room(dev, m, count);
    if (words == NULL) {
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, m);
        return false;
    }
    pw->draw = dev->draw;
    pw->count = count;
    pw->texgen = tg;
    pw->sphere = (uint8_t)gx_sphere;
    pw->sent = 0;
    for (k = 0; k < sends; k++) {
        pw->sent |= (uint8_t)(1u << send[k].stage);
    }
    pw->sent &= (uint8_t)~gx_sphere;
    pw->generated = (uint8_t)(tg & ~pw->sent);
    // vtx2: skinkeys' colour 1 (word flat - colors + 1, as words_columns places it) and reflection made from each vertex's
    // position and normal straight into the words, their passes below not run (d1_done, t_done); a reflection sent in
    // a form d3d8_skin_eval_words does not make: both into the outputs first, as d3d8_program_vertices made them before
    bool d1_done = false;
    uint32_t t_done = 0;

    if (vp->eval_d1 || vp->eval_tex != 0) {
        unsigned t_kind = D3D8_EVAL_NONE;
        uint32_t t_at = 0;

        for (k = 0; k < sends; k++) {
            const uint32_t bit = 1u << send[k].stage;

            if (vp->eval_tex & bit) {
                t_at = send[k].at;
                t_kind = dev->vsh3_old ? D3D8_EVAL_NONE
                         : send[k].kind == SEND_SPHERE ? D3D8_EVAL_SPHERE
                         : send[k].kind == SEND_SPECIAL && !dev->vsh2_old && (c->x.sphere & bit) && !(vp->projective & bit)
                             ? D3D8_EVAL_ST
                             : D3D8_EVAL_NONE;
            }
        }
        if (vp->eval_tex != 0 && t_kind == D3D8_EVAL_NONE) {
            d3d8_skin_eval(dev, m, vp->eval_d1, vp->eval_tex);
        } else {
            d3d8_skin_eval_words(dev, m, vp->eval_d1, vp->eval_tex, words, count, flat - colors + 1u, t_at, t_kind);
            d1_done = vp->eval_d1;
            t_done = vp->eval_tex;
        }
    }
    // vtx2: a keyed draw's position and plain coordinates straight into the words (keyed.c d3d8_keyed_words), its
    // other outputs into dev->outputs as d3d8_keyed_vertices made them; the passes below for those words not run
    bool pos_done = false;

    if (vp->keyed_words) {
        D3d8KeyedWords kw;
        uint32_t kd;

        memset(&kw, 0, sizeof kw);
        kw.words = words;
        kw.count = count;
        kw.projective = vp->projective;
        for (k = 0; k < sends; k++) {
            const unsigned st = send[k].stage;

            if (send[k].kind == SEND_PLAIN) {
                kw.plain |= 1u << st;
                kw.at[st] = send[k].at;
                kw.scale[st][0] = c->scale[st][0];
                kw.scale[st][1] = c->scale[st][1];
            }
        }
        kd = d3d8_keyed_words(dev, m, vp->keyed_live, vp->keyed_zw, &kw);
        pos_done = (kd & D3D8_KEYED_POSITION_DONE) != 0;
        t_done |= kd & ((1u << D3D8_STAGES) - 1u);
    }
    if (vp->once & WL_XBOX_VSH_LIVE_D0) {
        c0 = (uint32_t)vp->bytes[0][0] << 24 | (uint32_t)vp->bytes[0][1] << 16 | (uint32_t)vp->bytes[0][2] << 8 |
             vp->bytes[0][3];
    }
    if (vp->once & WL_XBOX_VSH_LIVE_D1) {
        c1 = (uint32_t)vp->bytes[1][0] << 24 | (uint32_t)vp->bytes[1][1] << 16 | (uint32_t)vp->bytes[1][2] << 8 |
             vp->bytes[1][3];
    }
    if (vp->once & WL_XBOX_VSH_LIVE_FOG) {
        c1 = (c1 & ~0xFFu) | vp->fog_byte;
    }
    // (the position and colours a vertex at a time, then each coordinate sent for every vertex, its kind's loop
    // chosen once: no choice made at each vertex)
    k = flat - colors;
    // (litplan: a blend of one weight's position, and a lit one's normal and colour 0, in one pass: blend_words_one;
    // the loop below not run where it makes nothing more)
    const bool one = blend && !d3d8_litplan_old() && dev->blend.weights == 1u;
    const bool lit_word_sent = colors == c->colors || ap == NULL || !(ap->colors_register & 1u);
    const uint32_t rest = !one || each0 || (!((normal && fused) || paired1 || d1_done) && (normal || vp->two)) ? m : 0u;

    if (one) {
        blend_words_one(dev, m, words, count, ap, lit ? &dev->lit : NULL, blend_normal, at0 + 3u,
                        lit_word_sent ? k : ~0u);
        dev->dstats.lp_one_draws++;
        dev->dstats.lp_one_vertices += m;
    } else if (blend) {
        blend_words(dev, m, words, count, ap);
    }
    // (drawoh2: the loop below's choices made once a draw, a column of words a loop, the draw's numbers in registers
    // and not read again after each word stored; the same words. The switch d3d8drawoh2old: the loop below)
    const bool columns = rest != 0 && !d3d8_drawoh2_old();
    // vtx2: a lit palette draw's index, position, normal and colour 0's word in one pass (palette_lit_words), the
    // palette's column in words_columns and the lighting's loop below not run
    const bool pal_lit = columns && !d3d8_vtx2_old() && vp->palette && !blend && lit && !one;

    if (pal_lit) {
        const D3d8Lit *l = &dev->lit;

        palette_lit_words(dev, m, words, count, ap, k,
                          !lit_word_sent ? 4u : !l->alpha_each ? 0u : l->alpha_slice ? 1u : l->alpha_square ? 2u : 3u);
        pos_done = true;
    }
    if (columns) {
        words_columns(dev, m, vp, words, count, k, ap, blend, each0, (normal && fused) || paired1 || d1_done, normal,
                      c0, c1, fog_each, pos_done);
    }
    for (i = 0; i < (columns ? 0u : rest); i++) {
        const WlXboxVshOutput *o = &dev->outputs[i];
        uint32_t *w = words + (size_t)i * count;

        if (vp->palette && blend) {
            // (skinkeys: made before the loop, blend_words)
        } else if (vp->palette) {
            // (its matrix's index as GX takes it, GX_PNMTX0 + 3 k, then v0 as fetched)
            const float *p = dev->inputs[i][D3D8_VSDE_POSITION];

            w[0] = ap != NULL ? ap->word[dev->skin.slot[i]] : dev->skin.index[dev->skin.slot[i]];
            put_f(&w[1], p[0]);
            put_f(&w[2], p[1]);
            put_f(&w[3], p[2]);
        } else if (vp->keyed && pos_done) {
            // (vtx2: d3d8_keyed_words's)
        } else if (vp->keyed) {
            // (particles: the clip-space x, y and w, which GX's position matrix makes (x w, y w, -w) in pixels of)
            put_f(&w[0], o->clip[0]);
            put_f(&w[1], o->clip[1]);
            put_f(&w[2], o->clip[3]);
        } else if (vp->xf) {
            // (v0 as fetched, which GX's position matrix transforms)
            const float *p = dev->inputs[i][D3D8_VSDE_POSITION];

            put_f(&w[0], p[0]);
            put_f(&w[1], p[1]);
            put_f(&w[2], p[2]);
        } else {
            // (the fit's and emit_words's)
            D3d8Vertex *v = &dev->verts[i];

            v->x = o->position[0];
            v->y = o->position[1];
            v->depth = o->position[2] / dev->zscale;
            v->w = o->clip_captured ? o->clip[3] : 1.0f;
        }
        if (each0) {
            w[k] = vp->once & WL_XBOX_VSH_LIVE_D0 ? c0 : color_word(o->d0);
        }
        if ((normal && fused) || paired1 || d1_done) {
            // (dependent_words's, or color_column_paired's: below; vtx2: d3d8_skin_eval_words's)
        } else if (normal) {
            // (colour 1 the normalization cube map's texel at N: a bumped reflection's, combine.c dependent_lookups)
            float len, rgba[4];

            d3d8_dependent_vectors((const float (*)[4])o->t, nv, rv);
            len = wl_sqrtf_exact(nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2]);
            len = len > 1.0e-10f ? 0.5f / len : 0.0f;
            for (n = 0; n < 3; n++) {
                rgba[n] = nv[n] * len + 0.5f;
            }
            rgba[3] = 1.0f;
            w[k + 1u] = color_word(rgba);
        } else if (vp->two) {
            uint32_t d1 = vp->once & WL_XBOX_VSH_LIVE_D1 ? c1 : color_word(o->d1);

            if (fog_each) {
                // oFog: the factor itself (the table off), or the distance the table's function takes
                d1 = (d1 & ~0xFFu) | byte01(vp->fog_table ? fog_factor(dev, fabsf(o->fog)) : o->fog);
            } else if (vp->fog) {
                d1 = (d1 & ~0xFFu) | vp->fog_byte;
            }
            w[k + 1u] = d1;
        }
    }
    d1_at = k + 1u;
    if (pal_lit) {
        // (vtx2: palette_lit_words's)
    } else if (lit && !one && !d3d8_drawoh2_old() && !pv3_old) {
        // (pv3: drawoh2's loop below a loop for each of its modes, the normal's rows one stride apart, and the tangent's
        // zero words of a sphere map's binormal in the same pass)
        const D3d8Lit *l = &dev->lit;
        const float *const ln0 = blend_normal ? dev->blend.normal[0] : dev->inputs[0][l->reg];
        const uint32_t lst = blend_normal ? 3u : D3D8_REGS * 4u;
        const unsigned mode = !lit_word_sent ? 4u : !l->alpha_each ? 0u : l->alpha_slice ? 1u : l->alpha_square ? 2u : 3u;

        tz_done = spheres + lit == 2u;
        if (tz_done) {
            lit_columns_tz(dev, l, words, m, count, ln0, lst, at0, k, mode);
        } else {
            lit_columns_n(dev, l, words, m, count, ln0, lst, at0, k, mode);
        }
    } else if (lit && !one && !d3d8_drawoh2_old()) {
        // (drawoh2: the loop below with the lighting's numbers in registers, lit_word's choice made once a draw)
        const D3d8Lit *l = &dev->lit;
        const float (*const in)[D3D8_REGS][4] = (const float (*)[D3D8_REGS][4])dev->inputs;
        const float (*const bn)[3] = blend_normal ? (const float (*)[3])dev->blend.normal : NULL;
        const unsigned reg = l->reg, areg = l->alpha_reg, ac = l->alpha_c, n_at = at0 + 3u;
        const float sign = l->alpha_sign;
        const uint8_t *const bytes = l->alpha_bytes;
        // (0 the one alpha, 1 the slice's bytes, 2 the squared length, 3 a component; 4: no word, the register's)
        const unsigned mode = !lit_word_sent ? 4u : !l->alpha_each ? 0u : l->alpha_slice ? 1u : l->alpha_square ? 2u : 3u;
        const uint32_t one_word = 0xFFFFFF00u | l->alpha;
        uint32_t *w = words;

        for (i = 0; i < m; i++, w += count) {
            const float *ln = bn != NULL ? bn[i] : in[i][reg], *a = in[i][areg];

            put_f(&w[n_at], ln[0]);
            put_f(&w[n_at + 1u], ln[1]);
            put_f(&w[n_at + 2u], ln[2]);
            switch (mode) {
            case 0: w[k] = one_word; break;
            case 1: w[k] = 0xFFFFFF00u | bytes[i]; break;
            case 2: w[k] = 0xFFFFFF00u | byte01(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); break;
            case 3: w[k] = 0xFFFFFF00u | byte01(a[ac] * sign); break;
            default: break;
            }
        }
    } else if (lit && !one) {
        // (the normal GX lights colour 0 from, and colour 0's alpha: its r, g and b not read; a loop of its own, the
        // one above as it was)
        const D3d8Lit *l = &dev->lit;

        for (i = 0; i < m; i++) {
            uint32_t *w = words + (size_t)i * count;
            const float *ln = blend_normal ? dev->blend.normal[i] : dev->inputs[i][l->reg], *a = dev->inputs[i][l->alpha_reg];

            put_f(&w[at0 + 3u], ln[0]);
            put_f(&w[at0 + 4u], ln[1]);
            put_f(&w[at0 + 5u], ln[2]);
            if (lit_word_sent) {
                w[k] = lit_word(l, i, a);
            }
        }
    }
#if D3D8_COLOR_PAIRED
    if (paired0) {
        color_column_paired(dev->outputs, 0, m, words + k, count);
    }
    if (paired1 && !d1_done) {
        color_column_paired(dev->outputs, 1, m, words + d1_at, count);
        if (vp->fog) {
            // (the fog in colour 1's alpha, the word's last byte: big-endian)
            for (i = 0; i < m; i++) {
                const WlXboxVshOutput *o = &dev->outputs[i];

                ((uint8_t *)(words + (size_t)i * count + d1_at))[3] =
                    fog_each ? byte01(vp->fog_table ? fog_factor(dev, fabsf(o->fog)) : o->fog) : vp->fog_byte;
            }
        }
    }
#endif
    if (spheres + lit == 2u && !tz_done) {
        for (i = 0; i < m; i++) {
            uint32_t *w = words + (size_t)i * count;

            w[at0 + 9u] = w[at0 + 10u] = w[at0 + 11u] = 0u; // (the tangent unused)
        }
    }
    for (n = 0; n < sends; n++) {
        const WordsSend *s = &send[n];
        const uint32_t stage = s->stage, at = s->at;
        const WlXboxVshOutput *o = dev->outputs;
        uint32_t *w = words + at;

        if (t_done & (1u << stage)) {
            continue; // (vtx2: d3d8_skin_eval_words's, d3d8_keyed_words's)
        }
        switch (s->kind) {
        case SEND_INPUT: {
            const float (*in)[D3D8_REGS][4] = (const float (*)[D3D8_REGS][4])dev->inputs;
            const uint32_t r = s->reg;

            if (!g_words2_old) {
                for (i = 0; i < m; i++, w += count) {
                    put_pair(w, in[i][r]); // (words2: one move)
                }
                break;
            }
            for (i = 0; i < m; i++, w += count) {
                put_f(&w[0], in[i][r][0]);
                put_f(&w[1], in[i][r][1]);
            }
            break;
        }
        case SEND_SPHERE:
#if D3D8_COLOR_PAIRED
            if (!dev->vsh3_old && !d3d8_drawoh2_old() && !pv3_old) {
                // (pv3: two at a time by paired singles, the same words)
                sphere_column_paired(o[0].t[stage], m / 2u, w, count);
                if (m & 1u) {
                    sphere_direction_fast(o[m - 1u].t[stage], w + (size_t)(m - 1u) * count);
                }
                break;
            }
#endif
            if (!dev->vsh3_old && !d3d8_drawoh2_old()) {
                // (drawoh2: two at a time)
                for (i = 0; i + 1u < m; i += 2u, w += 2u * count) {
                    sphere_direction_two(o[i].t[stage], o[i + 1u].t[stage], w, w + count);
                }
                if (i < m) {
                    sphere_direction_fast(o[i].t[stage], w);
                }
                break;
            }
            if (!dev->vsh3_old) {
                for (i = 0; i < m; i++, w += count) {
                    sphere_direction_fast(o[i].t[stage], w);
                }
                break;
            }
            for (i = 0; i < m; i++, w += count) {
                sphere_direction(o[i].t[stage], w);
            }
            break;
        case SEND_SPHERE_R:
        case SEND_REFLECT:
            if (fused) {
                // (N's colour with R's words where colour 1 is N's: one pass)
                const bool sphere = s->kind == SEND_SPHERE_R;

                if (normal && sphere) {
                    dependent_words_nrs(o, m, words, count, d1_at, at); // (words2: by pairs on the console)
                } else if (normal) {
                    dependent_words(o, m, words, count, d1_at, at, true, true, false);
                } else if (sphere) {
                    dependent_words(o, m, words, count, d1_at, at, false, true, true);
                } else {
                    dependent_words(o, m, words, count, d1_at, at, false, true, false);
                }
                normal_made = normal;
                break;
            }
            for (i = 0; i < m; i++, w += count) {
                d3d8_dependent_vectors((const float (*)[4])o[i].t, nv, rv);
                if (s->kind == SEND_SPHERE_R) {
                    sphere_direction(rv, w);
                } else {
                    float st[2];

                    d3d8_sphere_st_lean(rv, st);
                    put_f(&w[0], st[0]);
                    put_f(&w[1], st[1]);
                }
            }
            break;
        case SEND_SPECIAL:
            if (!dev->vsh3_old && !dev->vsh2_old && (c->x.sphere & (1u << stage)) && !(vp->projective & (1u << stage))) {
                // (vsh3: stage_coord's sphere map with nothing to choose at each vertex: its (s, t, r) the direction)
                for (i = 0; i < m; i++, w += count) {
                    float st[2];

                    d3d8_sphere_st_fast(o[i].t[stage], st);
                    put_f(&w[0], st[0]);
                    put_f(&w[1], st[1]);
                }
                break;
            }
            if (!pv3_old && !(c->x.sphere & (1u << stage)) && (c->x.volume & (1u << stage))) {
                // (pv3: stage_coord's volume coordinate with its choices made once: s and t divided by q where
                // projective, times the stage's scale, its r summed in order, d3d8_tex_coord's)
                const float ss = c->scale[stage][0], ts = c->scale[stage][1];
                const bool proj = (vp->projective & (1u << stage)) != 0;
                float r_sum = dev->x.r_sum[stage];

                for (i = 0; i < m; i++, w += count) {
                    const float *t = o[i].t[stage];
                    float s0 = t[0], t0 = t[1];
                    const float q = t[3];

                    if (proj && q != 1.0f && fabsf(q) > 1.0e-12f) {
                        s0 /= q;
                        t0 /= q;
                    }
                    put_f(&w[0], s0 * ss);
                    put_f(&w[1], t0 * ts);
                    r_sum += t[2];
                }
                dev->x.r_sum[stage] = r_sum;
                dev->x.r_count[stage] += m;
                break;
            }
            for (i = 0; i < m; i++, w += count) {
                float st[2];

                stage_coord(dev, c, vp, stage, o[i].t[stage], st);
                put_f(&w[0], st[0]);
                put_f(&w[1], st[1]);
            }
            break;
        default: {
            // (stage_coord's plain coordinate: by the stage's scale, divided by q where projective)
            const float ss = c->scale[stage][0], ts = c->scale[stage][1];

            if (vp->projective & (1u << stage)) {
                for (i = 0; i < m; i++, w += count) {
                    const float *t = o[i].t[stage];
                    float s0 = t[0], t0 = t[1], q = t[3];

                    if (q != 1.0f && fabsf(q) > 1.0e-12f) {
                        s0 /= q;
                        t0 /= q;
                    }
                    put_f(&w[0], s0 * ss);
                    put_f(&w[1], t0 * ts);
                }
            } else {
                for (i = 0; i < m; i++, w += count) {
                    put_f(&w[0], o[i].t[stage][0] * ss);
                    put_f(&w[1], o[i].t[stage][1] * ts);
                }
            }
            break;
        }
        }
    }
    if (normal && fused && !normal_made) {
        dependent_words(dev->outputs, m, words, count, d1_at, 0u, true, false, false); // (N's colour alone)
    }
    // skinarrays: each word's kind (D3D8_WK_*) and each attribute's first word, a palette draw's not blended
    pw->words = words;
    pw->kinds = false;
    if (vp->palette && !blend && count <= D3D8_WORDS_MAX && gx_sphere == 0 && !d3d8_skinarrays_old()) {
        const D3d8Decl *pd = &dev->vs->decl;
        const uint32_t w0 = d1_at - 1u; // (colour 0's word, colour 1's after it)
        const bool has0 = lit ? lit_word_sent : c->colors >= 1u, has1 = normal || vp->two;
        uint16_t *kd = pw->kind;
        unsigned j;

        memset(kd, 0, sizeof pw->kind); // (D3D8_WK_VARYING)
        memset(pw->col, 0xFF, sizeof pw->col);
        kd[0] = D3D8_WK_INDEX;
        pw->col[WL_GX_DIRECT_ARRAY_POSITION] = 1;
        for (j = 0; j < 3u; j++) {
            kd[1u + j] = skin_word_kind(pd, D3D8_VSDE_POSITION, j);
        }
        if (lit) {
            pw->col[WL_GX_DIRECT_ARRAY_NORMAL] = 4;
            for (j = 0; j < 3u; j++) {
                kd[4u + j] = skin_word_kind(pd, dev->lit.reg, j);
            }
        }
        if (has0) {
            const D3d8Lit *l = &dev->lit;

            pw->col[WL_GX_DIRECT_ARRAY_COLOR0] = (uint8_t)w0;
            if (lit) {
                // (lit_word's: the one alpha, the slice's bytes, |v[r]|^2 or a component of v[r])
                kd[w0] = !l->alpha_each   ? (uint16_t)D3D8_WK_UNIFORM
                         : l->alpha_slice ? (uint16_t)D3D8_WK_VARYING
                         : l->alpha_square
                             ? (uint16_t)(D3D8_WK_ALPHA_SQUARE + l->alpha_reg)
                             : (uint16_t)(D3D8_WK_ALPHA_COMPONENT + 8u * l->alpha_reg + 2u * l->alpha_c +
                                          (l->alpha_sign < 0.0f ? 1u : 0u));
            } else {
                kd[w0] = each0 && (vp->once & WL_XBOX_VSH_LIVE_D0) ? (uint16_t)D3D8_WK_UNIFORM : (uint16_t)D3D8_WK_VARYING;
            }
        }
        if (has1) {
            pw->col[WL_GX_DIRECT_ARRAY_COLOR0 + 1] = (uint8_t)d1_at;
            kd[d1_at] = !normal && !paired1 && (vp->once & WL_XBOX_VSH_LIVE_D1) && !fog_each ? (uint16_t)D3D8_WK_UNIFORM
                                                                                          : (uint16_t)D3D8_WK_VARYING;
        }
        for (j = 0; j < sends; j++) {
            const WordsSend *sd = &send[j];

            pw->col[WL_GX_DIRECT_ARRAY_TEXCOORD0 + sd->stage] = sd->at;
            if (sd->kind == SEND_INPUT) {
                kd[sd->at] = skin_word_kind(pd, sd->reg, 0);
                kd[sd->at + 1u] = skin_word_kind(pd, sd->reg, 1);
            }
        }
        // (the colours' words where the layout has them: colour 0 first)
        pw->kinds = (has0 ? 1u : 0u) + (has1 ? 1u : 0u) == colors && (has0 || !has1);
    }
    dev->dstats.vsh2_words++;
    dev->dstats.vsh2_sphere_xf += gx_sphere != 0 ? 1u : 0u;
    dev->dstats.skin_sphere_xf += gx_sphere != 0 && vp->palette ? 1u : 0u;
    if (tg != 0) {
        dev->dstats.vsh2_tg_draws++;
        for (n = 0; n < D3D8_STAGES; n++) {
            dev->dstats.vsh2_tg_stages += tg >> n & 1u;
        }
        for (k = 0; k < sends; k++) {
            dev->dstats.vsh2_tg_sent += send[k].kind == SEND_INPUT ? 1u : 0u;
        }
    }
    return true;
}

// ---- a draw from the vertex buffer's arrays (vbcache.c) ---------------------------------------------------------

// spheremap: a coordinate the program makes as the eye's reflection about the normal (sm_shape's sm_reflect) checked
// at the draw's constants: three probes, c the eye (minus the coordinate with v0 and the normal 0), then at two others
// within a thousandth of 2 (E . N) N - E, E = c - v0, N of unit length. Kept for the program while no constant moved.
static bool sm_reflect_check(WlD3d8Device *dev, const WlXboxVshProgram *program, unsigned r, unsigned n) {
    static const float pv[3][4] = {{0.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 2.0f, 3.0f, 1.0f}, {-2.0f, 1.0f, 0.5f, 1.0f}};
    static const float pn[3][4] = {{0.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 0.6f, 0.8f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}};
    float in[3][WL_XBOX_VSH_INPUT_COUNT][4], eye[3];
    WlXboxVshOutput out[3];
    unsigned i, k;
    bool ok = true;

    if (dev->sm_check_serial == program->serial && dev->sm_check_cgen == dev->cgen && !dev->plan_old) {
        return dev->sm_check_ok;
    }
    memset(in, 0, sizeof in);
    for (i = 0; i < 3u; i++) {
        memcpy(in[i][0], pv[i], sizeof pv[i]);
        memcpy(in[i][r], pn[i], sizeof pn[i]);
    }
    wl_xbox_vsh_run_batch(program, (const float (*)[4])dev->constants, (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])in,
                          3, 1.0f, out, WL_XBOX_VSH_LIVE_T0 << n, dev->work);
    for (k = 0; k < 3u; k++) {
        eye[k] = -out[0].t[n][k];
    }
    for (i = 1; i < 3u && ok; i++) {
        float e[3], en = 0.0f, size = 1.0f;

        for (k = 0; k < 3u; k++) {
            e[k] = eye[k] - pv[i][k];
            en += e[k] * pn[i][k];
            size += fabsf(e[k]);
        }
        for (k = 0; k < 3u; k++) {
            const float want = 2.0f * en * pn[i][k] - e[k];

            ok = ok && fabsf(out[i].t[n][k] - want) <= 1e-3f * size;
        }
    }
    dev->sm_check_serial = program->serial;
    dev->sm_check_cgen = dev->cgen;
    dev->sm_check_ok = ok;
    return ok;
}

// spheremap: the coordinate (one, its bit) of the draw GX's texgen makes from the normal in the camera's sphere map of
// its cube map (texture_cube.c), its map and texgen frame into dev->sm_view, dev->sm_mtx; 0: none. The camera's frame
// from the position plan's GX matrix (its z row the eye's, its x row the screen's across: d3d8_program_plan's sm_pos)
static uint8_t sm_plan(WlD3d8Device *dev, const D3d8Combine *c, uint32_t projective) {
    const D3d8ProgramShape *shape = &dev->vs->shape;
    const float (*p)[4] = (const float (*)[4])dev->sm_pos;
    uint32_t n, stage;
    float q[3][3], frame[3][3], l;
    const D3d8Texture *view;
    unsigned k;

    if (g_spheremap_old || shape->sm_normal == 0 || !dev->sm_persp) {
        return 0;
    }
    if (shape->sm_frame && (c->dependent & D3D8_DEP_REFLECT)) {
        stage = 1u << 3;
    } else if (c->dependent == 0) {
        stage = shape->sm_reflect & c->texcoords & c->x.sphere & ~projective;
        if (stage == 0 || (stage & (stage - 1u)) != 0) {
            return 0; // (one at most: its direction the normal's, which rides alone)
        }
        for (n = 0; !(stage >> n & 1u); n++) {
        }
        if (!sm_reflect_check(dev, dev->vs->program, shape->sm_normal, n)) {
            dev->dstats.sm_cpu_check++;
            return 0;
        }
    } else {
        return 0;
    }
    for (n = 0; !(stage >> n & 1u); n++) {
    }
    // (z toward the eye: GX's eye space's, its x the screen's across it)
    l = p[2][0] * p[2][0] + p[2][1] * p[2][1] + p[2][2] * p[2][2];
    if (!(l > 1e-20f) || !(l < 1e30f)) {
        return 0;
    }
    l = 1.0f / sqrtf(l);
    for (k = 0; k < 3u; k++) {
        q[2][k] = p[2][k] * l;
    }
    l = p[0][0] * q[2][0] + p[0][1] * q[2][1] + p[0][2] * q[2][2];
    for (k = 0; k < 3u; k++) {
        q[0][k] = p[0][k] - l * q[2][k];
    }
    l = q[0][0] * q[0][0] + q[0][1] * q[0][1] + q[0][2] * q[0][2];
    if (!(l > 1e-20f) || !(l < 1e30f)) {
        return 0;
    }
    l = 1.0f / sqrtf(l);
    for (k = 0; k < 3u; k++) {
        q[0][k] *= l;
    }
    q[1][0] = q[2][1] * q[0][2] - q[2][2] * q[0][1];
    q[1][1] = q[2][2] * q[0][0] - q[2][0] * q[0][2];
    q[1][2] = q[2][0] * q[0][1] - q[2][1] * q[0][0];
    view = d3d8_spheremap_view(dev, dev->sm_tex[n], (const float (*)[3])q, frame);
    if (view == NULL) {
        dev->dstats.sm_cpu_map++;
        return 0;
    }
    dev->sm_view[n] = view;
    // (the texgen's rows: the frame's, y negated (GX's disc has t up, the sphere map t down), nothing added)
    for (k = 0; k < 3u; k++) {
        dev->sm_mtx[n][0][k] = frame[0][k];
        dev->sm_mtx[n][1][k] = -frame[1][k];
        dev->sm_mtx[n][2][k] = frame[2][k];
    }
    dev->sm_mtx[n][0][3] = dev->sm_mtx[n][1][3] = dev->sm_mtx[n][2][3] = 0.0f;
    return (uint8_t)stage;
}

// approxenv: whether GX lights the cached draw's colour 0 (d3d8_lit_plan for no vertex: its vertices' normals checked
// when the arrays are made, d3d8_program_derive), the registers it reads at the first vertex the fetch's for those the
// declaration does not stream in full (the current values, a type's missing 0 or 1), as d3d8_fetch_draw makes them
static bool lit_cached(WlD3d8Device *dev, const D3d8Decl *decl) {
    float (*in)[4] = dev->inputs[0];
    unsigned r;

    for (r = 0; r < D3D8_REGS; r++) {
        if (streamed_components(decl, r) != 0) {
            in[r][0] = in[r][1] = in[r][2] = 0.0f;
            in[r][3] = 1.0f;
        } else {
            memcpy(in[r], dev->current[r], sizeof in[r]);
        }
    }
    return d3d8_lit_plan(dev, 0, false);
}

// sphere2: the draw's constant key (the 64-bit hash of the rows its coordinates `stages` read, D3d8Derived.ckey) into
// dv, where the same program's same key was seen at an earlier frame (else it is kept, seen, and false: a light whose
// constants move at every frame never asks for arrays it would not draw again); each volume stage's r as an affine form
// of v0 (probes, once a key: d3d8_program_cached_volume)
static bool s2_keyed(WlD3d8Device *dev, D3d8Derived *dv, uint32_t stages, uint32_t volume) {
    const WlXboxVshProgram *prog = dev->vs->program;
    const D3d8ProgramShape *shape = &dev->vs->shape;
    struct D3d8S2Seen *s;
    unsigned n;

    if (dev->s2_serial != prog->serial || dev->s2_cgen != dev->cgen || dev->s2_stages != stages) {
        uint64_t h = 14695981039346656037ull ^ stages;
        unsigned j, i, k;

        for (j = 0; j < D3D8_STAGES; j++) {
            for (i = 0; (stages >> j & 1u) && i < shape->const_rows[j]; i++) {
                const d3d8_word *w = (const d3d8_word *)dev->constants[shape->const_key[j][i]];

                for (k = 0; k < 4u; k++) {
                    h = (h ^ w[k]) * 1099511628211ull;
                }
            }
        }
        h ^= h >> 31;
        h *= 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
        dev->s2_key[0] = (uint32_t)h | 1u; // (never 0, 0: none)
        dev->s2_key[1] = (uint32_t)(h >> 32);
        dev->s2_serial = prog->serial;
        dev->s2_cgen = dev->cgen;
        dev->s2_stages = (uint8_t)stages;
    }
    s = &dev->s2_seen[(dev->s2_key[0] >> 1) & (D3D8_S2_SEEN - 1u)];
    if (s->serial != prog->serial || s->key[0] != dev->s2_key[0] || s->key[1] != dev->s2_key[1]) {
        s->serial = prog->serial;
        s->key[0] = dev->s2_key[0];
        s->key[1] = dev->s2_key[1];
        s->frame = dev->frame;
        s->vz_ok = 0;
        dev->dstats.s2_unseen++;
        return false;
    }
    if (s->frame == dev->frame) {
        dev->dstats.s2_unseen++;
        return false;
    }
    if ((volume & ~(uint32_t)s->vz_ok) != 0) {
        // (r = vz . (v0, 1): v0 at the origin and one along each axis, the other registers 0, which r does not read)
        static const float probe[4][4] = {
            {0.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f, 1.0f}};
        float in[4][WL_XBOX_VSH_INPUT_COUNT][4];
        WlXboxVshOutput out[4];
        unsigned live = 0, i;

        memset(in, 0, sizeof in);
        for (i = 0; i < 4u; i++) {
            memcpy(in[i][0], probe[i], sizeof probe[i]);
        }
        for (n = 0; n < D3D8_STAGES; n++) {
            live |= (volume >> n & 1u) ? (unsigned)WL_XBOX_VSH_LIVE_T0 << n : 0u;
        }
        wl_xbox_vsh_run_batch(prog, (const float (*)[4])dev->constants, (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])in,
                              4, 1.0f, out, live, dev->work);
        for (n = 0; n < D3D8_STAGES; n++) {
            if (volume >> n & 1u) {
                const float b = out[0].t[n][2];

                s->vz[n][0] = out[1].t[n][2] - b;
                s->vz[n][1] = out[2].t[n][2] - b;
                s->vz[n][2] = out[3].t[n][2] - b;
                s->vz[n][3] = b;
            }
        }
        s->vz_ok |= (uint8_t)volume;
    }
    dv->ckey[0] = dev->s2_key[0];
    dv->ckey[1] = dev->s2_key[1];
    return true;
}

void d3d8_program_cached_volume(WlD3d8Device *dev, const D3d8Derived *d, const D3d8VbcArrays *a, uint32_t m) {
    const struct D3d8S2Seen *s = &dev->s2_seen[(d->ckey[0] >> 1) & (D3D8_S2_SEEN - 1u)];
    const float *p0;
    uint32_t stride, i, n;

    if ((d->ckey[0] | d->ckey[1]) == 0) {
        return;
    }
    dev->dstats.s2_draws++;
    dev->dstats.s2_vertices += m;
    if (d->volume == 0 || s->serial != d->serial || s->key[0] != d->ckey[0] || s->key[1] != d->ckey[1]) {
        return;
    }
    if (a->cols[0] != NULL) {
        p0 = (const float *)(const void *)a->cols[0]; // (vbroom: v0's column)
        stride = a->col_stride[0] / (uint32_t)sizeof(uint32_t);
    } else {
        p0 = (const float *)(const void *)(a->words + a->at[0]);
        stride = a->count;
    }
    for (n = 0; n < D3D8_STAGES; n++) {
        const float *p = p0, *vz = s->vz[n];
        float r_sum = 0.0f;

        if (!(d->volume >> n & 1u) || !(s->vz_ok >> n & 1u)) {
            continue;
        }
        for (i = 0; i < m; i++, p += stride) {
            r_sum += vz[0] * p[0] + vz[1] * p[1] + vz[2] * p[2] + vz[3];
        }
        dev->x.r_sum[n] = r_sum;
        dev->x.r_count[n] = m;
    }
}

// A draw whose position GX's transform unit makes (v0 as fetched) and every other output it reads either the same at
// every vertex (the colours and fog no streamed input reaches: made once, from the current values) or made by GX's
// texgen from a register as fetched needs nothing of the processor at each vertex: GX reads v0 and those registers
// from arrays made once from the vertex buffer (vbcache.c), the colours sent with each vertex as words_from_outputs
// makes them. dev->words is set as words_from_outputs sets it (count: the colours' words, the layout's); false: the
// draw is not such a one (nothing of dev->words changed but the texgen's matrices).
// approxenv (not with the switch d3d8approxenvold): also a draw whose colour 0 GX lights (program_light.c) from the
// normal register, which the arrays then hold, its alpha each vertex's word in them where an input gives it; and whose
// other colours and coordinates no constant reaches (D3d8ProgramShape.static_t, static_c: a cube map's direction made
// of the tangent frame and an input, a colour of the inputs alone) made once into the arrays, as words_from_outputs
// makes them but a sphere map's (s, t) the processor's (d3d8_sphere_st_fast) where words_from_outputs sends the
// direction for GX's: within a rounding. out->derived says which (D3d8Derived; vbcache.c d3d8_program_derive).
bool d3d8_program_cached(WlD3d8Device *dev, uint32_t m, const D3d8Combine *c, const D3d8Decl *decl,
                         D3d8CachedDraw *out) {
    const WlXboxVshProgram *prog = dev->vs->program;
    const D3d8ProgramShape *shape = &dev->vs->shape;
    D3d8ProgramWords *pw = &dev->words;
    D3d8Derived *dv = &out->derived;
    uint32_t n, stages = c->texcoords & 0xFu, sent = 0, projective, rest, word[2];
    unsigned live = WL_XBOX_VSH_LIVE_D0, once, each, k;
    bool fog_table = d3d8_fog_table(dev), fog = fog_table || d3d8_fog_vertex(dev), two = c->colors >= 2;
    const bool env = !g_approxenv_old;
    // (spheremap: a bumped reflection whose stage 3 GX's texgen makes from the normal, sm_plan; colour 1 its N's
    // colour, in the arrays, where it reads it: not with the fog in that colour's alpha)
    const bool smdep = c->dependent != 0 && !g_spheremap_old && shape->sm_frame && (c->dependent & D3D8_DEP_REFLECT) &&
                       (!(c->dependent & D3D8_DEP_NORMAL) || (two && !fog));
    uint8_t tg, bytes[2][4], fog_byte, smst = 0;
    WlXboxVshOutput one;

    memset(dv, 0, sizeof *dv);
    pw->kinds = false; // (skinarrays: a palette draw's words alone)
    if (dev->vsh2_old || skin_on(dev) || c->colors > 2u || (c->dependent != 0 && !smdep) || (c->texcoords & ~0xFu) != 0) {
        return false; // (a matrix palette's draw: its vertices carry each one's matrix index, the arrays none)
    }
    live |= two && !(c->dependent & D3D8_DEP_NORMAL) ? WL_XBOX_VSH_LIVE_D1 : 0u;
    live |= fog ? WL_XBOX_VSH_LIVE_FOG : 0u;
    once = live & shape->uniform;
    each = live & ~once;
    if (env && (each & WL_XBOX_VSH_LIVE_D0) && shape->lit.kind != D3D8_LIT_NONE && lit_cached(dev, decl)) {
        // (colour 0 lit by GX from the arrays' normal, as words_from_outputs's lit draw; its alpha each vertex's from
        // an input, else the draw's)
        const D3d8Lit *l = &dev->lit;

        dv->lit = 1;
        dv->normal = (uint8_t)l->reg;
        dv->regs |= 1u << l->reg;
        if (l->alpha_each) {
            dv->colors |= 1u;
            dv->alpha = l->alpha_square ? D3D8_DER_ALPHA_SQUARE : D3D8_DER_ALPHA_COMPONENT;
            dv->alpha_reg = (uint8_t)l->alpha_reg;
            dv->alpha_c = (uint8_t)(l->alpha_square ? 0u : l->alpha_c);
            dv->alpha_sign = l->alpha_square ? 1.0f : l->alpha_sign;
            dv->regs |= 1u << l->alpha_reg;
        }
        each &= ~(unsigned)WL_XBOX_VSH_LIVE_D0;
    }
    for (k = 0; env && k < 2u; k++) {
        // (a colour of the vertex's inputs alone: its word in the arrays; colour 1 not with the fog in its alpha)
        const unsigned bit = k == 0 ? WL_XBOX_VSH_LIVE_D0 : WL_XBOX_VSH_LIVE_D1;

        if ((each & bit) && (shape->static_c >> k & 1u) && !(k == 1u && fog)) {
            dv->colors |= (uint8_t)(1u << k);
            dv->live |= (uint16_t)bit;
            each &= ~bit;
        }
    }
    if (each != 0) {
        dev->lit.draw = 0;
        return false; // (a colour or the fog of each vertex's own)
    }
    projective = d3d8_projective_stages(dev, c);
    if (smdep || shape->sm_reflect != 0) {
        smst = sm_plan(dev, c, projective);
        if (smdep && smst == 0) {
            dev->lit.draw = 0;
            return false;
        }
        stages &= ~(uint32_t)smst;
    }
    dev->sm_tg = smst != 0;
    tg = texgen_plan(dev, m, c, false, stages, projective, c->x.sphere | c->x.volume, true);
    dev->sm_tg = false;
    rest = stages & ~(uint32_t)tg;
    if (env) {
        // (a coordinate no constant reaches: its (s, t) in the arrays; not a volume's, nor a projective sphere map's)
        const uint32_t made = rest & shape->static_t & ~(uint32_t)c->x.volume & ~((uint32_t)c->x.sphere & projective);

        dv->stages = (uint8_t)made;
        dv->sphere = (uint8_t)(made & c->x.sphere);
        dv->projective = (uint8_t)(made & projective & ~(uint32_t)c->x.sphere);
        for (n = 0; n < D3D8_STAGES; n++) {
            if (made & (1u << n)) {
                dv->live |= (uint16_t)(WL_XBOX_VSH_LIVE_T0 << n);
                dv->scale[n][0] = (dv->sphere & (1u << n)) ? 1.0f : c->scale[n][0];
                dv->scale[n][1] = (dv->sphere & (1u << n)) ? 1.0f : c->scale[n][1];
            }
        }
        rest &= ~made;
    }
    if (env && !g_sphere2_old && rest != 0 && shape->const_t != 0) {
        // (sphere2: coordinates that read the constants too, a point light's (its vector into the gel's cube map, the
        // tangent frame's light into the normalization cube's, a volume's), made once into the arrays for these
        // constants, kept by their hash: not a sphere map's divided by q, a volume's only where its r is v0's alone)
        const uint32_t made = rest & shape->const_t & ~((uint32_t)c->x.sphere & projective) &
                              ~((uint32_t)c->x.volume & ~(uint32_t)shape->const_vz);

        if (made == rest && s2_keyed(dev, dv, made, made & c->x.volume)) {
            dv->stages |= (uint8_t)made;
            dv->sphere |= (uint8_t)(made & c->x.sphere);
            dv->projective |= (uint8_t)(made & projective & ~(uint32_t)c->x.sphere);
            dv->volume = (uint8_t)(made & c->x.volume);
            for (n = 0; n < D3D8_STAGES; n++) {
                if (made & (1u << n)) {
                    dv->live |= (uint16_t)(WL_XBOX_VSH_LIVE_T0 << n);
                    dv->scale[n][0] = (dv->sphere & (1u << n)) ? 1.0f : c->scale[n][0];
                    dv->scale[n][1] = (dv->sphere & (1u << n)) ? 1.0f : c->scale[n][1];
                }
            }
            rest = 0;
            dev->dstats.s2_asked++;
        }
    }
    if (rest != 0) {
        dev->lit.draw = 0;
        return false; // (a coordinate the processor's)
    }
    if (smst != 0) {
        // (spheremap: the normal in the arrays, and colour 1 N's where the draw reads it; not beside GX's lighting,
        // whose normal it would share)
        if (dv->lit) {
            dev->lit.draw = 0;
            return false;
        }
        dv->spheremap = (uint8_t)(1u | ((c->dependent & D3D8_DEP_NORMAL) ? 2u : 0u));
        dv->colors |= (uint8_t)((c->dependent & D3D8_DEP_NORMAL) ? 2u : 0u);
        dv->normal = shape->sm_normal;
        dv->regs |= 1u << shape->sm_normal;
    }
    if (dv->lit || dv->colors != 0 || dv->stages != 0 || dv->spheremap != 0) {
        dv->serial = prog->serial;
        dv->regs |= dv->live != 0 ? (uint32_t)wl_xbox_vsh_inputs_read(prog, dv->live) : 0u;
    }
    // (the colours and fog from the current values: no streamed register reaches them)
    wl_xbox_vsh_run_batch(prog, (const float (*)[4])dev->constants,
                          (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])dev->current, 1, 1.0f, &one, once, dev->work);
    color_bytes(one.d0, bytes[0]);
    color_bytes(one.d1, bytes[1]);
    fog_byte = byte01(fog_table ? fog_factor(dev, fabsf(one.fog)) : one.fog);
    word[0] = (uint32_t)bytes[0][0] << 24 | (uint32_t)bytes[0][1] << 16 | (uint32_t)bytes[0][2] << 8 | bytes[0][3];
    word[1] = (uint32_t)bytes[1][0] << 24 | (uint32_t)bytes[1][1] << 16 | (uint32_t)bytes[1][2] << 8 | bytes[1][3];
    if (fog && two) {
        word[1] = (word[1] & ~0xFFu) | fog_byte;
    }
    if (dv->lit) {
        word[0] = 0xFFFFFF00u | dev->lit.alpha; // (words_from_outputs's lit colour 0: its r, g and b not read)
    }
    // (the colours each vertex sends: those not in the arrays)
    out->count = 0;
    for (k = 0; k < c->colors; k++) {
        if (!(dv->colors >> k & 1u)) {
            out->colors[out->count++] = word[k];
        }
    }
    out->regs = 1u << D3D8_VSDE_POSITION;
    for (n = 0; n < D3D8_STAGES; n++) {
        if ((tg & (1u << n)) && pw->first[n] == n) {
            sent |= 1u << n;
            out->regs |= 1u << shape->tg_source[n];
        }
    }
    pw->draw = dev->draw;
    pw->count = out->count;
    pw->texgen = tg;
    pw->sphere = smst;
    pw->sent = (uint8_t)(sent | dv->stages);
    if (smst != 0) {
        dev->sm_draw = dev->draw; // (the layout's frame and map: d3d8_program_layout)
        dev->sm_stages = smst;
    }
    pw->generated = (uint8_t)(tg & ~sent);
    return true;
}

// approxenv: a normal's squared length within this of 1 for GX's lighting (program_light.c's D3D8_LIT_UNIT)
#define D3D8_ENV_UNIT (1.0f / 64.0f)

bool d3d8_program_derive(WlD3d8Device *dev, const D3d8Derived *d, uint32_t m, uint32_t *words, uint32_t count,
                         const uint8_t at_tex[D3D8_STAGES], uint8_t at_normal, const uint8_t at_color[2]) {
    const float (*in)[D3D8_REGS][4] = (const float (*)[D3D8_REGS][4])dev->inputs;
    const WlXboxVshOutput *o;
    uint32_t i, n, *w;

    if (d->lit) {
        // (the normal as fetched, each of unit length as GX makes it: d3d8_lit_plan's check; colour 0's alpha)
        for (i = 0, w = words; i < m; i++, w += count) {
            const float *nv = in[i][d->normal], *a = in[i][d->alpha_reg];
            const float dd = nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2] - 1.0f;

            if (!(fabsf(dd) <= D3D8_ENV_UNIT)) {
                dev->dstats.env_refused++;
                return false;
            }
            if (at_normal != D3D8_AT_NONE) { // (vbroom: kept as a column, vbcache.c)
                put_f(&w[at_normal], nv[0]);
                put_f(&w[at_normal + 1u], nv[1]);
                put_f(&w[at_normal + 2u], nv[2]);
            }
            if (d->alpha != D3D8_DER_ALPHA_NONE) {
                w[at_color[0]] = 0xFFFFFF00u | (d->alpha == D3D8_DER_ALPHA_SQUARE
                                                    ? byte01(a[0] * a[0] + a[1] * a[1] + a[2] * a[2])
                                                    : byte01(a[d->alpha_c] * d->alpha_sign));
            }
        }
    }
    if (d->spheremap != 0) {
        // (spheremap: the normal as fetched, GX's texgen making it of unit length; a bumped reflection's colour 1 its
        // N's, as dependent_words makes it)
        for (i = 0, w = words; i < m; i++, w += count) {
            const float *nv = in[i][d->normal];
            const float dd = nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2];

            if (!(dd > 1e-12f) || !(dd < 1e12f)) {
                dev->dstats.env_refused++;
                return false;
            }
            if (at_normal != D3D8_AT_NONE) { // (vbroom: kept as a column, vbcache.c)
                put_f(&w[at_normal], nv[0]);
                put_f(&w[at_normal + 1u], nv[1]);
                put_f(&w[at_normal + 2u], nv[2]);
            }
            if (d->spheremap & 2u) {
                const float k = 0.5f / sqrtf(dd), c[4] = {nv[0] * k + 0.5f, nv[1] * k + 0.5f, nv[2] * k + 0.5f, 1.0f};

                w[at_color[1]] = color_word(c);
            }
        }
    }
    if (d->live == 0) {
        return true;
    }
    dev->outputs = d3d8_grow(dev, dev->outputs, &dev->outputs_cap, m, sizeof *dev->outputs, false);
    if (dev->outputs == NULL) {
        return false;
    }
    wl_xbox_vsh_run_batch(dev->vs->program, (const float (*)[4])dev->constants,
                          (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])dev->inputs, m, 1.0f, dev->outputs, d->live,
                          dev->work);
    o = dev->outputs;
    for (n = 0; n < 2u; n++) {
        if ((d->live & (n == 0 ? WL_XBOX_VSH_LIVE_D0 : WL_XBOX_VSH_LIVE_D1)) != 0) {
            for (i = 0, w = words + at_color[n]; i < m; i++, w += count) {
                *w = color_word(n == 0 ? o[i].d0 : o[i].d1);
            }
        }
    }
    for (n = 0; n < D3D8_STAGES; n++) {
        const float ss = d->scale[n][0], ts = d->scale[n][1];

        if (!(d->stages & (1u << n))) {
            continue;
        }
        for (i = 0, w = words + at_tex[n]; i < m; i++, w += count) {
            const float *t = o[i].t[n];
            float st[2];

            if (d->sphere & (1u << n)) {
                d3d8_sphere_st_fast(t, st); // (SEND_SPECIAL's)
            } else {
                // (stage_coord's plain coordinate: divided by q where projective, then by the stage's scale)
                st[0] = t[0];
                st[1] = t[1];
                if ((d->projective & (1u << n)) && t[3] != 1.0f && fabsf(t[3]) > 1.0e-12f) {
                    st[0] /= t[3];
                    st[1] /= t[3];
                }
                st[0] *= ss;
                st[1] *= ts;
            }
            put_f(&w[0], st[0]);
            put_f(&w[1], st[1]);
        }
    }
    return true;
}

// skinkeys: a skinned program's draw counted by where its vertices' work went (WL_D3D8_SKW_*). lit, ap: the lighting's
// and approxskin's refusal counters before their plans (the one that moved names the reason)
static void skw_count(WlD3d8Device *dev, uint32_t m, const VertexPlan *vp, unsigned run, const uint32_t lit[4],
                      const uint32_t ap[4]) {
    const WlD3d8DrawStats *s = &dev->dstats;
    unsigned why;

    if (!vp->palette) {
        why = dev->skw_draw == dev->draw ? dev->skw_why : WL_D3D8_SKW_OFF;
    } else if (run == 0) {
        why = WL_D3D8_SKW_GX;
    } else if (!vp->lit) {
        why = s->lit_cpu_normal != lit[0]   ? WL_D3D8_SKW_LIT_NORMAL
              : s->lit_cpu_matrix != lit[1] ? WL_D3D8_SKW_LIT_MATRIX
              : s->lit_cpu_color != lit[2]  ? WL_D3D8_SKW_LIT_COLOR
              : s->lit_cpu_other != lit[3]  ? WL_D3D8_SKW_LIT_OTHER
                                            : WL_D3D8_SKW_LIT_NONE;
    } else {
        why = s->approx_cpu_near != ap[0]    ? WL_D3D8_SKW_NEAR
              : s->approx_cpu_color != ap[1] ? WL_D3D8_SKW_ACOLOR
              : s->approx_cpu_slots != ap[2] ? WL_D3D8_SKW_ASPLIT
              : s->approx_cpu_other != ap[3] ? WL_D3D8_SKW_REST
              : dev->approx.draw != dev->draw ? WL_D3D8_SKW_FOG
                                              : WL_D3D8_SKW_REST;
    }
    dev->dstats.skw_draws[why]++;
    dev->dstats.skw_vertices[why] += m;
}


bool d3d8_program_vertices(WlD3d8Device *dev, uint32_t m, const D3d8Combine *c, bool xf, bool immediate) {
    const WlXboxVshProgram *prog = dev->vs->program;
    uint32_t n, stages = c->texcoords & 0xFu;
    unsigned live = WL_XBOX_VSH_LIVE_D0;
    bool words = !dev->vsh2_old && !d3d8_fetch_old() && c->colors <= 2u;
    uint8_t tg = 0, approx = 0;
    VertexPlan vp;
    bool eval_d1 = false; // (skinkeys: colour 1 and the reflection of stages eval_tex made by d3d8_skin_eval)
    uint32_t eval_tex = 0;

    dev->sm_draw = 0; // (spheremap: the processor's draw, its coordinates its own)
    memset(&vp, 0, sizeof vp);
    vp.xf = xf;
    vp.keyed = xf && d3d8_keyed_now(dev);
    vp.palette = xf && !vp.keyed && skin_on(dev);
    if (vp.palette && !words) {
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, m); // (skin_plan asks for the words: not reached)
        return false;
    }
    vp.fog_table = d3d8_fog_table(dev);
    vp.fog = vp.fog_table || d3d8_fog_vertex(dev);
    vp.two = c->colors >= 2;
    vp.projective = d3d8_projective_stages(dev, c);
    vp.special = c->x.sphere | c->x.volume;
    // (the outputs the draw reads: colour 1 where two are sent, the fog, the coordinates of the stages GX samples
    // that GX's texgen does not make, and the three a bumped reflection's lookups read)
    // (vsh3: not colour 1 where it is a bumped reflection's N, which words_from_outputs makes)
    live |= vp.two && !(words && !dev->vsh3_old && (c->dependent & D3D8_DEP_NORMAL)) ? WL_XBOX_VSH_LIVE_D1 : 0u;
    live |= vp.fog ? WL_XBOX_VSH_LIVE_FOG : 0u;
    live |= xf ? 0u : WL_XBOX_VSH_LIVE_POSITION;
    live |= c->dependent != 0 ? (WL_XBOX_VSH_LIVE_T0 << 1) | (WL_XBOX_VSH_LIVE_T0 << 2) | (WL_XBOX_VSH_LIVE_T0 << 3) : 0u;
    // (skinkeys: the refusal counters before, for skw_count)
    const uint32_t skw_lit[4] = {dev->dstats.lit_cpu_normal, dev->dstats.lit_cpu_matrix, dev->dstats.lit_cpu_color,
                                 dev->dstats.lit_cpu_other};
    const uint32_t skw_ap[4] = {dev->dstats.approx_cpu_near, dev->dstats.approx_cpu_color, dev->dstats.approx_cpu_slots,
                                dev->dstats.approx_cpu_other};
    // (skinlight: colour 0 made by GX's lighting from the normal sent, not run: program_light.c)
    vp.lit = words && xf && !vp.keyed && !immediate && c->colors >= 1u &&
             !(dev->vs->shape.uniform & WL_XBOX_VSH_LIVE_D0) && dev->vs->shape.lit.kind != D3D8_LIT_NONE &&
             d3d8_lit_plan(dev, m, vp.palette);
    live &= vp.lit ? ~(unsigned)WL_XBOX_VSH_LIVE_D0 : ~0u;
    // (approxskin: a lit palette draw's colour 1 and reflection coordinate by GX too, program_light.c)
    if (vp.lit && vp.palette && !vp.fog && c->dependent == 0 &&
        d3d8_approx_plan(dev, m, vp.two, stages & c->x.sphere & ~vp.projective)) {
        if (dev->approx.d1) {
            live &= ~(unsigned)WL_XBOX_VSH_LIVE_D1;
            vp.two = false; // (colour 1 not sent: the register's, GX's channel 2 lit)
        }
        approx = dev->approx.stage;
    }
    if (words) {
        // (particles: none GX's, its position as sent not v0: every coordinate the key's affine forms')
        tg = vp.keyed ? 0u : texgen_plan(dev, m, c, immediate, stages, vp.projective, vp.special, xf);
    }
    for (n = 0; n < D3D8_STAGES; n++) {
        if ((stages & ~(uint32_t)approx) & (1u << n)) {
            live |= (tg & (1u << n)) ? 0u : (unsigned)WL_XBOX_VSH_LIVE_T0 << n;
            vp.list[vp.count++] = (uint8_t)n;
        }
    }
    // (skinkeys: approxskin's colour 1 and reflection it left to the processor made from each vertex's position and
    // normal, where nothing else of the program is run at each vertex: program_light.c d3d8_skin_eval)
    if (vp.lit && vp.palette && words && !vp.fog && c->dependent == 0 && !immediate && !g_skinkeys_old) {
        const unsigned d1_bit = (unsigned)WL_XBOX_VSH_LIVE_D1;
        uint32_t tex = stages & ~(uint32_t)approx & ~(uint32_t)tg & c->x.sphere & ~vp.projective &
                       dev->vs->shape.approx.reflect;
        unsigned off;

        tex &= (uint32_t) - (int32_t)tex;
        off = ((live & d1_bit) != 0 ? d1_bit : 0u);
        for (n = 0; n < D3D8_STAGES; n++) {
            off |= (tex >> n & 1u) ? (unsigned)WL_XBOX_VSH_LIVE_T0 << n : 0u;
        }
        if (off != 0 && (live & ~off & ~(unsigned)dev->vs->shape.uniform) == 0 &&
            d3d8_skin_eval_ok(dev, (off & d1_bit) != 0, tex)) {
            eval_d1 = (off & d1_bit) != 0;
            eval_tex = tex;
            live &= ~off;
        }
    }
    dev->outputs = d3d8_grow(dev, dev->outputs, &dev->outputs_cap, m, sizeof *dev->outputs, false);
    if (dev->outputs == NULL) {
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, m);
        return false;
    }
    if ((eval_d1 || eval_tex != 0) && d3d8_vtx2_old()) {
        d3d8_skin_eval(dev, m, eval_d1, eval_tex);
    } else if (eval_d1 || eval_tex != 0) {
        vp.eval_d1 = eval_d1; // (vtx2: words_from_outputs's, into the words)
        vp.eval_tex = (uint8_t)eval_tex;
    }
    // (the colours and fog the same at every vertex made once, from the first: immediate mode's registers each
    // its own at every vertex; vsh3: a bumped reflection's too, as words_from_outputs makes it)
    vp.once = immediate || (c->dependent != 0 && (dev->vsh3_old || !words)) ? 0u : live & dev->vs->shape.uniform;
    if (vp.once != 0) {
        WlXboxVshOutput one;

        wl_xbox_vsh_run_batch(prog, (const float (*)[4])dev->constants,
                              (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])dev->inputs, 1, 1.0f, &one, vp.once, dev->work);
        color_bytes(one.d0, vp.bytes[0]);
        color_bytes(one.d1, vp.bytes[1]);
        vp.fog_byte = byte01(vp.fog_table ? fog_factor(dev, fabsf(one.fog)) : one.fog);
        dev->dstats.vsh_once_draws++;
    }
    if (vp.keyed && words && !d3d8_vtx2_old()) {
        vp.keyed_words = true; // (vtx2: words_from_outputs's, d3d8_keyed_words)
        vp.keyed_live = live & ~vp.once;
        vp.keyed_zw = vp.projective | vp.special;
    } else if (vp.keyed) {
        d3d8_keyed_vertices(dev, m, live & ~vp.once, vp.projective | vp.special); // (particles: not run, keyed.c)
    } else if ((live & ~vp.once) != 0) {
        wl_xbox_vsh_run_batch(prog, (const float (*)[4])dev->constants,
                              (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])dev->inputs, m,
                              d3d8_f(dev->rs[WL_D3D8_RS_POINTSIZE]), dev->outputs, live & ~vp.once, dev->work);
    } else if (dev->approx.draw == dev->draw) {
        dev->dstats.approx_norun_draws++; // (approxskin: nothing of the program's at any vertex)
    }
    if (dev->vs->shape.skin != 0 && !vp.keyed) {
        skw_count(dev, m, &vp, live & ~vp.once, skw_lit, skw_ap);
    }
    dev->dstats.vsh_draws++;
    dev->dstats.vsh_native_draws += prog->native != NULL ? 1u : 0u;
    dev->dstats.vsh_vertices += m;
    const bool draw4_old = d3d8_draw4_old();

    if (!draw4_old) {
        // (draw4: the same counts, each stage set's bits by a table and the thousands carried only when there is one)
        static const uint8_t bits4[16] = {0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4};
        const uint32_t reflect = (c->dependent & D3D8_DEP_REFLECT) ? 1u : 0u;
        const uint32_t each[3] = {bits4[(stages & ~(uint32_t)tg) & 0xFu] + reflect,
                                  bits4[(stages & c->x.sphere) & 0xFu] + reflect, bits4[tg & 0xFu]};
        uint32_t *const stat[3] = {&dev->dstats.vsh2_cpu_kcoords, &dev->dstats.vsh2_sphere_kcoords,
                                   &dev->dstats.vsh2_tg_kcoords};

        _Static_assert(D3D8_STAGES == 4, "bits4 counts four stages' bits");
        for (n = 0; n < 3; n++) {
            uint32_t k = dev->kcoords[n] + each[n] * m;

            if (k >= 1000u) {
                *stat[n] += k / 1000u;
                k %= 1000u;
            }
            dev->kcoords[n] = k;
        }
    }
    for (n = 0; n < 3 && draw4_old; n++) {
        // (the coordinates made at each vertex, counted in thousands)
        uint32_t *stat = n == 0 ? &dev->dstats.vsh2_cpu_kcoords : n == 1 ? &dev->dstats.vsh2_sphere_kcoords
                                                                         : &dev->dstats.vsh2_tg_kcoords;
        uint32_t made = n == 0 ? stages & ~(uint32_t)tg : n == 1 ? stages & c->x.sphere : tg, each = 0, b;

        for (b = 0; b < D3D8_STAGES; b++) {
            each += made >> b & 1u;
        }
        each += n < 2 && (c->dependent & D3D8_DEP_REFLECT) ? 1u : 0u;
        dev->kcoords[n] += each * m;
        *stat += dev->kcoords[n] / 1000u;
        dev->kcoords[n] %= 1000u;
    }
    if (words) {
        return words_from_outputs(dev, m, c, &vp, tg);
    }
    verts_from_outputs(dev, m, c, &vp);
    return true;
}
