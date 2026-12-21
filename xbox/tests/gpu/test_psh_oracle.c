// SPDX-License-Identifier: MIT
// xbox/gpu/psh against an oracle: the NV2A's register combiners as the XDK 3911 describes them
// (psh_reference.c, written from the XDK's text and D3D8Types.h, nothing of psh.c), and the TEV
// program psh.c makes of the same combiners run by wl/gxsoft's TEV (wl_tev_eval_stages, each stage
// handed the texel its order samples and the two colour channels, its output the low 8 bits, as
// gxsoft hands it on). Synthetic combiner programs, one per case: each input mapping (the eight
// PS_INPUTMAPPING_*) of a texture, a colour, a constant and a signed temporary, in a product and as an
// addend, in the colour and the alpha portion; each output mapping of a sum and of a mux; the dot
// products and blue to alpha; the final combiner's inputs, V1R0_SUM and its flags, EF_PROD; the
// per-stage constants and register chains. Each runs over a grid of fragments (random bytes, the
// edges 0, 127, 128 and 255 often) and reports its worst error in 1/255.
//
// A case agrees within TOLERANCE (the hardware's 8-bit-or-so registers against the model's floats).
// The cases today's psh.c gets wrong are listed (g_expected): they are reported, not failed; one
// that agrees again is reported as such (WL_PSH_ORACLE_STRICT=1 fails it, so the list is kept
// current); a listed case worse than its listed error fails, and so does any other that disagrees.
// WL_PSH_ORACLE_VERBOSE=1 prints every case's error; WL_PSH_ORACLE_DUMP=<case> the TEV program of one;
// WL_PSH_ORACLE_ONLY=<case> runs that case alone; WL_PSH_ORACLE_REGDOT_OLD=1 translates with regdotold;
// WL_PSH_ORACLE_DEPTEX_OLD=1 gives the dependent lookups' cases (dep/*) their stages unavailable, as deptexold.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "psh_reference.h"
#include "wl/platform/tev.h"
#include "xbox/gpu/psh.h"

#define TOLERANCE 3     // in 1/255
#define FRAGMENTS 2048
#define MAX_CASES 256
#define UNTRANSLATED 999 // the error a case psh.c does not translate is given

// PS_REGISTER_*, PS_CHANNEL_ALPHA, PS_INPUTMAPPING_* (D3D8Types.h)
enum {
    ZERO = 0x0, C0 = 0x1, C1 = 0x2, V0 = 0x4, V1 = 0x5, T0 = 0x8, T1 = 0x9, T2 = 0xa, T3 = 0xb,
    R0 = 0xc, R1 = 0xd, SUM = 0xe, PROD = 0xf,
    ALPHA = 0x10,
    UID = 0x00, UINV = 0x20, EXPN = 0x40, EXPNEG = 0x60, HBN = 0x80, HBNEG = 0xa0, SID = 0xc0, SNEG = 0xe0,
    ONE = ZERO | UINV, HALF = ZERO | HBNEG, NEG_ONE = ZERO | EXPN,
    // output flags (PS_COMBINEROUTPUT_*)
    O_ID = 0x00, O_BIAS = 0x08, O_X2 = 0x10, O_BX2 = 0x18, O_X4 = 0x20, O_D2 = 0x30,
    O_MUX = 0x04, O_AB_DOT = 0x02, O_CD_DOT = 0x01, O_AB_B2A = 0x80, O_CD_B2A = 0x40,
    // PS_COMBINERCOUNT_* flags, in place
    CNT_MUX_MSB = 0x100, CNT_UNIQUE_C0 = 0x1000, CNT_UNIQUE_C1 = 0x10000,
    // PS_FINALCOMBINERSETTING_*
    FS_CLAMP = 0x80, FS_COMP_V1 = 0x40, FS_COMP_R0 = 0x20
};

#define INPUTS(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))
#define OUTPUTS(ab, cd, sum, flags) (((uint32_t)(flags) << 12) | ((uint32_t)(sum) << 8) | ((uint32_t)(ab) << 4) | (uint32_t)(cd))

typedef struct Case {
    char name[48];
    uint32_t state[WL_XBOX_PSH_WORDS];
    // a dependent lookup's stages (WlXboxPshTextures.reflected, vertex_color: the device's, per vertex): the
    // reference reads their texel as any texture's, the TEV a vertex_color stage's in colour 1
    unsigned char reflected, vertex_color;
} Case;

static Case g_cases[MAX_CASES];
static int g_case_count;

// The cases today's psh.c disagrees on, and the worst error it gave (1/255; 999: not
// translated). Kept here, not hidden: a fix of psh.c moves them out.
static const struct {
    const char *name;
    int worst;
} g_expected[] = {
#include "psh_oracle_expected.inc"
    {NULL, 0}};

static uint32_t g_rng;
static uint32_t rnd(void) {
    g_rng = g_rng * 1664525u + 1013904223u;
    return g_rng >> 8;
}

static Case *case_new(const char *name) {
    Case *c = &g_cases[g_case_count++];
    int i;

    memset(c, 0, sizeof *c);
    snprintf(c->name, sizeof c->name, "%s", name);
    // (the constants: random, every stage its own; the final combiner's too)
    for (i = 0; i < 8; i++) {
        c->state[WL_XBOX_PSH_CONSTANT0_0 + i] = rnd() * 2654435761u;
        c->state[WL_XBOX_PSH_CONSTANT1_0 + i] = rnd() * 2246822519u;
    }
    c->state[WL_XBOX_PSH_FINAL_CONSTANT0] = rnd() * 3266489917u;
    c->state[WL_XBOX_PSH_FINAL_CONSTANT1] = rnd() * 668265263u;
    c->state[WL_XBOX_PSH_COMBINER_COUNT] = 1 | CNT_MUX_MSB;
    return c;
}

static void stage(Case *c, int st, uint32_t rgb_in, uint32_t rgb_out, uint32_t alpha_in, uint32_t alpha_out) {
    c->state[WL_XBOX_PSH_RGB_INPUTS0 + st] = rgb_in;
    c->state[WL_XBOX_PSH_RGB_OUTPUTS0 + st] = rgb_out;
    c->state[WL_XBOX_PSH_ALPHA_INPUTS0 + st] = alpha_in;
    c->state[WL_XBOX_PSH_ALPHA_OUTPUTS0 + st] = alpha_out;
    if ((c->state[WL_XBOX_PSH_COMBINER_COUNT] & 0xffu) < (uint32_t)st + 1)
        c->state[WL_XBOX_PSH_COMBINER_COUNT] = (c->state[WL_XBOX_PSH_COMBINER_COUNT] & ~0xffu) | (uint32_t)(st + 1);
}

static const unsigned k_mappings[8] = {UID, UINV, EXPN, EXPNEG, HBN, HBNEG, SID, SNEG};
static const char *const k_mapping_names[8] = {"uid", "uinv", "expn", "expneg", "hbn", "hbneg", "sid", "sneg"};

// Input mappings: map(src) * t2 + 1/2 (product), or t2 / 2 + map(src) (addend), into r0, in the colour
// or the alpha portion (the other portion passes t2 on); a signed source is r1 = 2*t3 - 1 made by a stage
// before (expand normal: XDK "Input Modifers").
static void cases_mappings(void) {
    static const unsigned sources[4] = {T1, V0, C0, R1};
    static const char *const source_names[4] = {"t1", "v0", "c0", "r1s"};
    int m, s, slot, portion;

    for (m = 0; m < 8; m++)
        for (s = 0; s < 4; s++)
            for (slot = 0; slot < 2; slot++)
                for (portion = 0; portion < 2; portion++) {
                    char name[48];
                    Case *c;
                    int st = 0;
                    unsigned ch = portion ? ALPHA : 0u, src = sources[s] | k_mappings[m] | ch;
                    uint32_t tested, pass;

                    snprintf(name, sizeof name, "map/%s/%s/%s/%s", k_mapping_names[m], source_names[s],
                             slot ? "addend" : "product", portion ? "alpha" : "rgb");
                    c = case_new(name);
                    if (sources[s] == R1) {
                        stage(c, 0, INPUTS(T3 | EXPN, ONE, ZERO, ZERO), OUTPUTS(R1, ZERO, ZERO, O_ID),
                              INPUTS(T3 | EXPN | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R1, ZERO, ZERO, O_ID));
                        st = 1;
                    }
                    tested = slot ? INPUTS(T2 | ch, HALF, src, ONE) : INPUTS(src, T2 | ch, HALF, ONE);
                    pass = portion ? INPUTS(T2, ONE, ZERO, ZERO) : INPUTS(T2 | ALPHA, ONE, ZERO, ZERO);
                    if (portion)
                        stage(c, st, pass, OUTPUTS(ZERO, ZERO, R0, O_ID), tested, OUTPUTS(ZERO, ZERO, R0, O_ID));
                    else
                        stage(c, st, tested, OUTPUTS(ZERO, ZERO, R0, O_ID), pass, OUTPUTS(ZERO, ZERO, R0, O_ID));
                }
    // the alpha portion's blue channel (PS_CHANNEL_BLUE) under each mapping
    for (m = 0; m < 8; m++) {
        char name[48];
        Case *c;

        snprintf(name, sizeof name, "map/%s/t1.b/product/alpha", k_mapping_names[m]);
        c = case_new(name);
        stage(c, 0, INPUTS(T2, ONE, ZERO, ZERO), OUTPUTS(ZERO, ZERO, R0, O_ID),
              INPUTS(T1 | k_mappings[m], T2 | ALPHA, HALF, ONE), OUTPUTS(ZERO, ZERO, R0, O_ID));
    }
}

// Output mappings of a sum and of a mux: t0 * t1 and (t2 - 1/2) * 1 (half bias normal, a signed addend),
// summed or muxed on r0's alpha (t0's alpha, as r0's alpha starts), each output mapping, in both portions.
static void cases_outputs(void) {
    static const unsigned outs[6] = {O_ID, O_BIAS, O_X2, O_BX2, O_X4, O_D2};
    static const char *const out_names[6] = {"id", "bias", "x2", "bx2", "x4", "d2"};
    int o, mux, portion;

    for (o = 0; o < 6; o++)
        for (mux = 0; mux < 2; mux++)
            for (portion = 0; portion < 2; portion++) {
                char name[48];
                Case *c;
                unsigned ch = portion ? ALPHA : 0u;
                uint32_t tested = INPUTS(T0 | ch, T1 | ch, T2 | HBN | ch, ONE);
                uint32_t tested_out = OUTPUTS(ZERO, ZERO, R0, outs[o] | (mux ? O_MUX : 0u));
                uint32_t pass = portion ? INPUTS(T2, ONE, ZERO, ZERO) : INPUTS(T2 | ALPHA, ONE, ZERO, ZERO);

                snprintf(name, sizeof name, "out/%s/%s/%s", out_names[o], mux ? "mux" : "sum",
                         portion ? "alpha" : "rgb");
                c = case_new(name);
                if (portion)
                    stage(c, 0, pass, OUTPUTS(ZERO, ZERO, R0, O_ID), tested, tested_out);
                else
                    stage(c, 0, tested, tested_out, pass, OUTPUTS(ZERO, ZERO, R0, O_ID));
            }
    // each output mapping of an unsigned sum (t0 * t1 + t2 * v0): the mapping alone, no signed input
    for (o = 0; o < 6; o++) {
        char name[48];
        Case *c;

        snprintf(name, sizeof name, "out/%s/sum-unsigned/rgb", out_names[o]);
        c = case_new(name);
        stage(c, 0, INPUTS(T0, T1, T2, V0), OUTPUTS(ZERO, ZERO, R0, outs[o]),
              INPUTS(T0 | ALPHA, T1 | ALPHA, T2 | ALPHA, V0 | ALPHA), OUTPUTS(ZERO, ZERO, R0, outs[o]));
    }
    // the mux on r0's alpha's low bit (PS_COMBINERCOUNT_MUX_LSB)
    {
        Case *c = case_new("out/id/mux-lsb/rgb");

        stage(c, 0, INPUTS(T0, T1, T2, ONE), OUTPUTS(ZERO, ZERO, R0, O_MUX), INPUTS(T2 | ALPHA, ONE, ZERO, ZERO),
              OUTPUTS(ZERO, ZERO, R0, O_ID));
        c->state[WL_XBOX_PSH_COMBINER_COUNT] &= ~(uint32_t)CNT_MUX_MSB;
    }
    // the mux on an r0 alpha a stage before wrote (v0's alpha)
    {
        Case *c = case_new("out/id/mux-written/rgb");

        stage(c, 0, INPUTS(T3, ONE, ZERO, ZERO), OUTPUTS(R1, ZERO, ZERO, O_ID), INPUTS(V0 | ALPHA, ONE, ZERO, ZERO),
              OUTPUTS(R0, ZERO, ZERO, O_ID));
        stage(c, 1, INPUTS(T0, T1, R1, ONE), OUTPUTS(ZERO, ZERO, R0, O_MUX), INPUTS(T2 | ALPHA, ONE, ZERO, ZERO),
              OUTPUTS(ZERO, ZERO, R0, O_ID));
    }
}

// Dot products (AB_DOT_PRODUCT, CD_DOT_PRODUCT) and blue to alpha
static void cases_dots(void) {
    Case *c;

    c = case_new("dot/ab/bx2");
    stage(c, 0, INPUTS(T0 | EXPN, V0 | EXPN, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_AB_DOT),
          INPUTS(T1 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    c = case_new("dot/ab/plain");
    stage(c, 0, INPUTS(T0, T1, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_AB_DOT),
          INPUTS(T1 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    c = case_new("dot/cd/bx2");
    stage(c, 0, INPUTS(ZERO, ZERO, T0 | EXPN, T1 | EXPN), OUTPUTS(ZERO, R0, ZERO, O_CD_DOT),
          INPUTS(T1 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    c = case_new("dot/ab/blue-to-alpha");
    stage(c, 0, INPUTS(T0 | EXPN, V0 | EXPN, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_AB_DOT | O_AB_B2A),
          INPUTS(ZERO, ZERO, ZERO, ZERO), OUTPUTS(ZERO, ZERO, ZERO, O_ID));
    c = case_new("dot/cd/blue-to-alpha");
    stage(c, 0, INPUTS(T2, ONE, T0 | EXPN, T1 | EXPN), OUTPUTS(R1, R0, ZERO, O_CD_DOT | O_CD_B2A),
          INPUTS(ZERO, ZERO, ZERO, ZERO), OUTPUTS(ZERO, ZERO, ZERO, O_ID));
    c = case_new("dot/signed-visible");
    stage(c, 0, INPUTS(T0 | EXPN, V0 | EXPN, ZERO, ZERO), OUTPUTS(R1, ZERO, ZERO, O_AB_DOT | O_D2),
          INPUTS(T1 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 1, INPUTS(R1 | SID, ONE, HALF, ONE), OUTPUTS(ZERO, ZERO, R0, O_ID),
          INPUTS(R0 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    c = case_new("dot/both");
    stage(c, 0, INPUTS(T0 | EXPN, V0 | EXPN, T1 | EXPN, V0 | EXPN), OUTPUTS(R0, R1, ZERO, O_AB_DOT | O_CD_DOT | O_D2),
          INPUTS(T1 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 1, INPUTS(R0 | SID, ONE, R1 | SID, ONE), OUTPUTS(ZERO, ZERO, R0, O_ID),
          INPUTS(R0 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    c = case_new("b2a/multiply");
    stage(c, 0, INPUTS(T0, V0, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_AB_B2A),
          INPUTS(ZERO, ZERO, ZERO, ZERO), OUTPUTS(ZERO, ZERO, ZERO, O_ID));
}

// Dependent lookups (texture modes 0B and 0C: a bumped reflection, XDK 3911 texm3x3tex and texm3x3vspec): the
// device makes stage 3's coordinate the reflection's (reflected) and stage 2's texel colour 1 (vertex_color), per
// vertex at the bump's flat normal (nv2a_gx.c dependent_lookups); what the combiners make of those texels is
// checked here, the texel the device gives standing for the lookup's
static void cases_dependent(void) {
    Case *c;

    // a reflection's Fresnel-like tint: dot(N, c0) of the normal's lookup squared lerps c0 and c1, and the
    // reflection's lookup squared lerps toward it (Halo's environment specular has this shape)
    c = case_new("dep/spec-fresnel");
    stage(c, 0, INPUTS(T2 | EXPN, C0 | EXPN, T3, T3), OUTPUTS(R0, R1, ZERO, O_AB_DOT),
          INPUTS(T3 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 1, INPUTS(R0, R0, R1, R1), OUTPUTS(R0, R1, ZERO, O_ID),
          INPUTS(R0 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 2, INPUTS(R0 | UINV, C1, R0, C0), OUTPUTS(ZERO, ZERO, R0, O_ID),
          INPUTS(R0 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 3, INPUTS(R0 | UINV, R1, R0, T3), OUTPUTS(ZERO, ZERO, R0, O_ID),
          INPUTS(R0 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    c->reflected = 8;
    c->vertex_color = 4;
    // the bump's diffuse light: the normal's lookup dotted with the light (v0)
    c = case_new("dep/normal-dot");
    stage(c, 0, INPUTS(T2 | EXPN, V0 | EXPN, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_AB_DOT),
          INPUTS(T0 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    c->vertex_color = 4;
    // the reflection alone (texm3x3vspec after two texm3x3pad), tinted by v0
    c = case_new("dep/reflect");
    stage(c, 0, INPUTS(T3, V0, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID),
          INPUTS(T3 | ALPHA, V0 | ALPHA, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    c->reflected = 8;
}

// a final combiner after r0 = t0 * v0 (r0.a = t0.a * v0.a)
static Case *final_case(const char *name, uint32_t abcd, uint32_t efg) {
    Case *c = case_new(name);

    stage(c, 0, INPUTS(T0, V0, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID),
          INPUTS(T0 | ALPHA, V0 | ALPHA, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    c->state[WL_XBOX_PSH_FINAL_INPUTS_ABCD] = abcd;
    c->state[WL_XBOX_PSH_FINAL_INPUTS_EFG] = efg;
    return c;
}

static void cases_final(void) {
    final_case("final/lerp", INPUTS(T3 | ALPHA, R0, T2, ZERO), INPUTS(ZERO, ZERO, R0 | ALPHA, 0));
    final_case("final/lerp-inverted-a", INPUTS(T3 | ALPHA | UINV, R0, T2, ZERO), INPUTS(ZERO, ZERO, R0 | ALPHA, 0));
    final_case("final/inverted-b-c", INPUTS(T3, T1 | UINV, T2 | UINV, ZERO), INPUTS(ZERO, ZERO, T1 | ALPHA, 0));
    final_case("final/d-add", INPUTS(ZERO, ZERO, T1, V1), INPUTS(ZERO, ZERO, T1 | ALPHA | UINV, 0));
    final_case("final/constants", INPUTS(T3 | ALPHA, C0, C1, ZERO), INPUTS(ZERO, ZERO, C0 | ALPHA, 0));
    final_case("final/sum", INPUTS(ZERO, ZERO, ZERO, SUM), INPUTS(ZERO, ZERO, R0 | ALPHA, 0));
    final_case("final/sum-clamp", INPUTS(ZERO, ZERO, ZERO, SUM), INPUTS(ZERO, ZERO, R0 | ALPHA, FS_CLAMP));
    final_case("final/sum-comp-v1", INPUTS(ZERO, ZERO, ZERO, SUM), INPUTS(ZERO, ZERO, R0 | ALPHA, FS_COMP_V1));
    final_case("final/sum-comp-r0", INPUTS(ZERO, ZERO, ZERO, SUM), INPUTS(ZERO, ZERO, R0 | ALPHA, FS_COMP_R0));
    final_case("final/sum-in-b", INPUTS(T3 | ALPHA, SUM, T2, ZERO), INPUTS(ZERO, ZERO, R0 | ALPHA, 0));
    final_case("final/sum-in-b-clamp", INPUTS(T3 | ALPHA, SUM, T2, ZERO), INPUTS(ZERO, ZERO, R0 | ALPHA, FS_CLAMP));
    final_case("final/sum-in-c-comp", INPUTS(T3 | ALPHA, T2, SUM, ZERO),
               INPUTS(ZERO, ZERO, R0 | ALPHA, FS_COMP_V1 | FS_COMP_R0 | FS_CLAMP));
    final_case("final/ef-prod", INPUTS(ZERO, ZERO, ZERO, PROD), INPUTS(T1, V1, R0 | ALPHA, 0));
    final_case("final/ef-prod-inverted", INPUTS(PROD, T2, ZERO, ZERO), INPUTS(T1 | UINV, V1 | ALPHA, R0 | ALPHA, 0));
    final_case("final/g-blue", INPUTS(ZERO, ZERO, ZERO, R0), INPUTS(ZERO, ZERO, T1, 0));
    final_case("final/g-inverted", INPUTS(ZERO, ZERO, ZERO, R0), INPUTS(ZERO, ZERO, T1 | ALPHA | UINV, 0));
    // a signed r0 read by the final combiner (unsigned identity: max(0, x))
    {
        Case *c = final_case("final/signed-r0", INPUTS(T3 | ALPHA, R0, T2, ZERO), INPUTS(ZERO, ZERO, R0 | ALPHA, 0));

        stage(c, 0, INPUTS(T0 | EXPN, V0, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID),
              INPUTS(T0 | ALPHA, V0 | ALPHA, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    }
}

// constants per stage, register chains, writes to texture and colour registers
static void cases_chains(void) {
    Case *c;

    c = case_new("const/unique-c0-c1");
    stage(c, 0, INPUTS(T0, C0, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID),
          INPUTS(T0 | ALPHA, C0 | ALPHA, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 1, INPUTS(R0, C0, V0, C1), OUTPUTS(ZERO, ZERO, R0, O_ID),
          INPUTS(R0 | ALPHA, C0 | ALPHA, V0 | ALPHA, C1 | ALPHA), OUTPUTS(ZERO, ZERO, R0, O_ID));
    c->state[WL_XBOX_PSH_COMBINER_COUNT] |= CNT_UNIQUE_C0 | CNT_UNIQUE_C1;
    c = case_new("const/same-c0-c1");
    stage(c, 0, INPUTS(T0, C0, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID),
          INPUTS(T0 | ALPHA, C0 | ALPHA, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 1, INPUTS(R0, C0, V0, C1), OUTPUTS(ZERO, ZERO, R0, O_ID),
          INPUTS(R0 | ALPHA, C0 | ALPHA, V0 | ALPHA, C1 | ALPHA), OUTPUTS(ZERO, ZERO, R0, O_ID));
    c = case_new("chain/difference");
    stage(c, 0, INPUTS(T0, ONE, T1, NEG_ONE), OUTPUTS(ZERO, ZERO, R1, O_ID),
          INPUTS(T0 | ALPHA, ONE, T1 | ALPHA, NEG_ONE), OUTPUTS(ZERO, ZERO, R1, O_ID));
    stage(c, 1, INPUTS(R1 | SID, HALF, HALF, ONE), OUTPUTS(ZERO, ZERO, R0, O_ID),
          INPUTS(R1 | SID | ALPHA, HALF, HALF, ONE), OUTPUTS(ZERO, ZERO, R0, O_ID));
    c = case_new("chain/abs-difference");
    stage(c, 0, INPUTS(T0, ONE, T1, NEG_ONE), OUTPUTS(ZERO, ZERO, R1, O_ID),
          INPUTS(T0 | ALPHA, ONE, T1 | ALPHA, NEG_ONE), OUTPUTS(ZERO, ZERO, R1, O_ID));
    stage(c, 1, INPUTS(R1 | UID, ONE, R1 | SNEG, ONE), OUTPUTS(ZERO, ZERO, R0, O_ID),
          INPUTS(T2 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    c = case_new("chain/texture-written");
    stage(c, 0, INPUTS(T1, V0, ZERO, ZERO), OUTPUTS(T1, ZERO, ZERO, O_X2),
          INPUTS(T1 | ALPHA, V0 | ALPHA, ZERO, ZERO), OUTPUTS(T1, ZERO, ZERO, O_ID));
    stage(c, 1, INPUTS(T1, T0, V1, ONE), OUTPUTS(ZERO, ZERO, R0, O_ID),
          INPUTS(T1 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    c = case_new("chain/color-written");
    stage(c, 0, INPUTS(V0, T2, ZERO, ZERO), OUTPUTS(V0, ZERO, ZERO, O_ID),
          INPUTS(V0 | ALPHA, T2 | ALPHA, ZERO, ZERO), OUTPUTS(V0, ZERO, ZERO, O_ID));
    stage(c, 1, INPUTS(V0, T0, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID),
          INPUTS(V0 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    c = case_new("chain/three-outputs");
    stage(c, 0, INPUTS(T0, T1, T2, V0), OUTPUTS(R1, T3, R0, O_D2),
          INPUTS(T0 | ALPHA, T1 | ALPHA, T2 | ALPHA, V0 | ALPHA), OUTPUTS(R1, T3, R0, O_D2));
    stage(c, 1, INPUTS(R0, R1, T3, ONE), OUTPUTS(ZERO, ZERO, R0, O_X2),
          INPUTS(R0 | ALPHA, R1 | ALPHA, T3 | ALPHA, ONE), OUTPUTS(ZERO, ZERO, R0, O_X2));
}


// Dot products of a register's colour (no TEV swap reaches a register's channels: psh.c's register_dot makes
// the register again from its textures, colours and constants, each channel through a swap or a konst
// selection, in the alpha half). Halo's (press_13's 314 draws): r0 = v0.a, then r0 = (1 - t1) r0 and r1 =
// t0 (1 - c0), r0 = (1 - r0) + r0 (1 - r1), r1 = (1 - r0) . c1 (white), the colour 1 - r0 and its alpha r1's
// blue; the same with c0 = 0 (r1 = t0: 1 - r0 is (1 - t1) v0.a t0 once r0 (1 - t0) - r0 is r0 t0); a
// product with a constant (a luminance); a grey (an alpha product) dotted; an alpha a stage wrote read in the
// chain, by the CD dot product; and where it is made as before: a random c1 (each channel's product of five
// takes more than GX's 16 stages), a sum whose clamp acts (t0 + t1 can pass 1), Halo's bumped specular (r1 =
// 2 N (N.E) - E, then r1 . L: of unit vectors in the game, but R's clamps act on random texels).
static void cases_register_dots(void) {
    Case *c;

    c = case_new("rdot/halo");
    stage(c, 0, INPUTS(V0 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID), INPUTS(ZERO, ZERO, ZERO, ZERO),
          OUTPUTS(ZERO, ZERO, ZERO, O_ID));
    stage(c, 1, INPUTS(T1 | UINV, R0, T0, C0 | UINV), OUTPUTS(R0, R1, ZERO, O_ID), INPUTS(ZERO, ZERO, ZERO, ZERO),
          OUTPUTS(ZERO, ZERO, ZERO, O_ID));
    stage(c, 2, INPUTS(R0 | UINV, ONE, R0, R1 | UINV), OUTPUTS(ZERO, ZERO, R0, O_ID), INPUTS(ZERO, ZERO, ZERO, ZERO),
          OUTPUTS(ZERO, ZERO, ZERO, O_ID));
    stage(c, 3, INPUTS(R0 | UINV, C1, ZERO, ZERO), OUTPUTS(R1, ZERO, ZERO, O_AB_DOT), INPUTS(ZERO, ZERO, ZERO, ZERO),
          OUTPUTS(ZERO, ZERO, ZERO, O_ID));
    c->state[WL_XBOX_PSH_FINAL_INPUTS_ABCD] = INPUTS(ZERO, ZERO, ZERO, R0 | UINV);
    c->state[WL_XBOX_PSH_FINAL_INPUTS_EFG] = INPUTS(ZERO, ZERO, R1, 0);
    c->state[WL_XBOX_PSH_CONSTANT1_0] = 0x00ffffff;
    c = case_new("rdot/halo-c0-zero");
    memcpy(c->state, g_cases[g_case_count - 2].state, sizeof c->state);
    c->state[WL_XBOX_PSH_CONSTANT0_0] = 0;
    c = case_new("rdot/two-constants");
    memcpy(c->state, g_cases[g_case_count - 3].state, sizeof c->state);
    c->state[WL_XBOX_PSH_CONSTANT1_0] = 0x00a0c040;
    c = case_new("rdot/luminance");
    stage(c, 0, INPUTS(T0, V0, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID), INPUTS(T0 | ALPHA, ONE, ZERO, ZERO),
          OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 1, INPUTS(R0, C0, ZERO, ZERO), OUTPUTS(R1, ZERO, ZERO, O_AB_DOT), INPUTS(R0 | ALPHA, ONE, ZERO, ZERO),
          OUTPUTS(R0, ZERO, ZERO, O_ID));
    c->state[WL_XBOX_PSH_FINAL_INPUTS_ABCD] = INPUTS(ZERO, ZERO, ZERO, R1);
    c->state[WL_XBOX_PSH_FINAL_INPUTS_EFG] = INPUTS(ZERO, ZERO, R1, 0);
    c = case_new("rdot/grey");
    stage(c, 0, INPUTS(T0 | ALPHA, V0 | ALPHA, ZERO, ZERO), OUTPUTS(R1, ZERO, ZERO, O_ID),
          INPUTS(T0 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 1, INPUTS(R1, T1, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_AB_DOT), INPUTS(R0 | ALPHA, ONE, ZERO, ZERO),
          OUTPUTS(R0, ZERO, ZERO, O_ID));
    c = case_new("rdot/alpha-in-chain");
    stage(c, 0, INPUTS(T0, T1, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID), INPUTS(T2 | ALPHA, ONE, ZERO, ZERO),
          OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 1, INPUTS(R0, R0 | ALPHA, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID), INPUTS(R0 | ALPHA, ONE, ZERO, ZERO),
          OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 2, INPUTS(ZERO, ZERO, R0, V1), OUTPUTS(ZERO, R1, ZERO, O_CD_DOT), INPUTS(R0 | ALPHA, ONE, ZERO, ZERO),
          OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 3, INPUTS(R1, T3, ZERO, ZERO), OUTPUTS(ZERO, ZERO, R0, O_ID), INPUTS(R0 | ALPHA, ONE, ZERO, ZERO),
          OUTPUTS(R0, ZERO, ZERO, O_ID));
    c = case_new("rdot/sum-clamped");
    stage(c, 0, INPUTS(T0, ONE, T1, ONE), OUTPUTS(ZERO, ZERO, R0, O_ID), INPUTS(T0 | ALPHA, ONE, ZERO, ZERO),
          OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 1, INPUTS(R0, C0, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_AB_DOT), INPUTS(R0 | ALPHA, ONE, ZERO, ZERO),
          OUTPUTS(R0, ZERO, ZERO, O_ID));
    c = case_new("rdot/specular");
    stage(c, 0, INPUTS(T0 | EXPN, T2 | EXPN, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_AB_DOT),
          INPUTS(T0 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 1, INPUTS(T0 | EXPN, R0 | SID, T2 | HBN, ZERO | EXPN), OUTPUTS(ZERO, ZERO, R1, O_X2),
          INPUTS(R0 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
    stage(c, 2, INPUTS(R1 | SID, T3 | EXPN, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_AB_DOT),
          INPUTS(R0 | ALPHA, ONE, ZERO, ZERO), OUTPUTS(R0, ZERO, ZERO, O_ID));
}

static void cases_make(void) {
    if (g_case_count)
        return;
    g_rng = 0x5eed0bad;
    cases_mappings();
    cases_outputs();
    cases_dots();
    cases_final();
    cases_chains();
    cases_register_dots();
    cases_dependent();
}

// a fragment's byte: the edges a quarter of the time
static uint8_t fragment_byte(void) {
    static const uint8_t edges[4] = {0, 127, 128, 255};
    uint32_t r = rnd();

    return (r & 3u) == 0 ? edges[(r >> 2) & 3u] : (uint8_t)(r >> 4);
}

typedef struct Outcome {
    int worst;        // in 1/255; UNTRANSLATED when psh.c made no program
    bool approximate; // psh.c said its program approximates
    int worst_channel;
    uint8_t worst_bytes[6][4]; // t0..t3, v0, v1 of the worst fragment
    float worst_ref;
    int worst_tev;
    int off; // fragments with a channel off by more than TOLERANCE
    const char *note;
} Outcome;

static bool env_on(const char *name);

static void outcome_run(const Case *c, Outcome *out) {
    WlXboxPshTextures textures;
    static WlXboxPshProgram program;
    int f, k, st;

    memset(out, 0, sizeof *out);
    memset(&textures, 0, sizeof textures);
    textures.present = 0xF;
    if (env_on("WL_PSH_ORACLE_DEPTEX_OLD")) {
        textures.unavailable = (unsigned)(c->reflected | c->vertex_color);
        textures.present &= ~textures.unavailable;
    } else {
        textures.reflected = c->reflected;
        textures.cube = c->reflected;
        textures.vertex_color = c->vertex_color;
        textures.present &= ~(unsigned)c->vertex_color;
    }
    if (!wl_xbox_psh_translate(c->state, &textures, NULL, &program)) {
        out->worst = UNTRANSLATED;
        out->note = program.reason;
        return;
    }
    out->approximate = program.approximate;
    // (WL_PSH_ORACLE_DUMP=<case>: the TEV program psh.c made of it)
    if (getenv("WL_PSH_ORACLE_DUMP") && !strcmp(getenv("WL_PSH_ORACLE_DUMP"), c->name)) {
        for (st = 0; st < program.tev.stage_count; st++) {
            const WlTevStage *s = &program.tev.stages[st];

            printf("stage %d: map %d coord %d ch %d swaps %d/%d k %02x/%02x\n", st, s->texmap, s->texcoord,
                   s->channel, s->tex_swap, s->ras_swap, s->kcsel, s->kasel);
            printf("  color a %2d b %2d c %2d d %2d op %d bias %d scale %d clamp %d dest %d\n", s->color.in[0],
                   s->color.in[1], s->color.in[2], s->color.in[3], s->color.op, s->color.bias, s->color.scale,
                   s->color.clamp, s->color.dest);
            printf("  alpha a %2d b %2d c %2d d %2d op %d bias %d scale %d clamp %d dest %d\n", s->alpha.in[0],
                   s->alpha.in[1], s->alpha.in[2], s->alpha.in[3], s->alpha.op, s->alpha.bias, s->alpha.scale,
                   s->alpha.clamp, s->alpha.dest);
        }
        for (k = 0; k < 4; k++)
            printf("konst %d %08x\n", k, (unsigned)program.tev.konst[k]);
    }
    out->note = program.approximate ? program.approximation : NULL;
    g_rng = 0x0dd5eed5;
    for (f = 0; f < FRAGMENTS; f++) {
        uint8_t bytes[6][4];
        uint8_t stage_tex[WL_TEV_MAX_STAGES][4];
        WlTevRegValue regs[WL_TEV_REG_COUNT];
        WlPshRefInputs in;
        float ref[4];
        int got[4];
        bool off = false;

        memset(&in, 0, sizeof in);
        for (k = 0; k < 6; k++)
            for (st = 0; st < 4; st++)
                bytes[k][st] = fragment_byte();
        for (k = 0; k < 4; k++)
            for (st = 0; st < 4; st++)
                in.t[k][st] = (float)bytes[k][st] / 255.0f;
        for (k = 0; k < 2; k++)
            for (st = 0; st < 4; st++)
                in.v[k][st] = (float)bytes[4 + k][st] / 255.0f;
        in.t0_enabled = true;
        wl_psh_ref_eval(c->state, &in, ref);
        // (each TEV stage its order's texel: maps 0..3 the textures, no other map is bound here)
        for (st = 0; st < program.tev.stage_count && st < (int)WL_TEV_MAX_STAGES; st++) {
            uint8_t map = program.tev.stages[st].texmap;

            if (map < 4)
                memcpy(stage_tex[st], bytes[map], 4);
            else
                memset(stage_tex[st], 0, 4);
        }
        {
            // (colour 1 the vertex_color stage's texel: what the device puts there)
            uint8_t ras[2][4];

            memcpy(ras, &bytes[4], sizeof ras);
            for (k = 0; k < 4; k++)
                if (c->vertex_color & (1u << k))
                    memcpy(ras[1], bytes[k], 4);
            wl_tev_eval_stages(&program.tev, (const uint8_t (*)[4])stage_tex, (const uint8_t (*)[4])ras, regs);
        }
        // (the TEV's output is its eight low bits, as gxsoft hands it on)
        got[0] = regs[WL_TEV_PREV].r & 0xFF;
        got[1] = regs[WL_TEV_PREV].g & 0xFF;
        got[2] = regs[WL_TEV_PREV].b & 0xFF;
        got[3] = regs[WL_TEV_PREV].a & 0xFF;
        for (k = 0; k < 4; k++) {
            float e = (float)got[k] - ref[k] * 255.0f;
            int err = (int)(e < 0.0f ? -e + 0.5f : e + 0.5f);

            off = off || err > TOLERANCE;

            if (err > out->worst) {
                out->worst = err;
                out->worst_channel = k;
                memcpy(out->worst_bytes, bytes, sizeof bytes);
                out->worst_ref = ref[k] * 255.0f;
                out->worst_tev = got[k];
            }
        }
        out->off += off;
    }
}

static int expected_index(const char *name) {
    size_t i;

    for (i = 0; i < sizeof g_expected / sizeof g_expected[0]; i++)
        if (g_expected[i].name && !strcmp(g_expected[i].name, name))
            return (int)i;
    return -1;
}

static bool env_on(const char *name) {
    const char *v = getenv(name);

    return v && *v && strcmp(v, "0") != 0;
}

static void outcome_print(const char *tag, const Case *c, const Outcome *o) {
    static const char channels[4] = {'r', 'g', 'b', 'a'};

    if (o->worst == UNTRANSLATED) {
        printf("%-14s %-34s untranslated (%s)\n", tag, c->name, o->note ? o->note : "?");
        return;
    }
    printf("%-14s %-34s worst %3d/255, %4d of %d off, in %c (tev %3d, nv2a %6.1f; t0 %02x%02x%02x%02x t1 %02x%02x%02x%02x "
           "t2 %02x%02x%02x%02x t3 %02x%02x%02x%02x v0 %02x%02x%02x%02x)%s%s\n",
           tag, c->name, o->worst, o->off, FRAGMENTS, channels[o->worst_channel], o->worst_tev, o->worst_ref,
           o->worst_bytes[0][0], o->worst_bytes[0][1], o->worst_bytes[0][2], o->worst_bytes[0][3],
           o->worst_bytes[1][0], o->worst_bytes[1][1], o->worst_bytes[1][2], o->worst_bytes[1][3],
           o->worst_bytes[2][0], o->worst_bytes[2][1], o->worst_bytes[2][2], o->worst_bytes[2][3],
           o->worst_bytes[3][0], o->worst_bytes[3][1], o->worst_bytes[3][2], o->worst_bytes[3][3],
           o->worst_bytes[4][0], o->worst_bytes[4][1], o->worst_bytes[4][2], o->worst_bytes[4][3],
           o->approximate ? " ~" : "", o->approximate && o->note ? o->note : "");
}

// The model's own rules, from the XDK's tables (not psh.c): a check that the oracle reads the text right.
TEST the_reference_follows_the_xdk_tables(void) {
    // "Input Modifers": y for x = 0.25 and x = -0.25 (a signed register)
    static const float y_pos[8] = {0.25f, 0.75f, -0.5f, 0.5f, -0.25f, 0.25f, 0.25f, -0.25f};
    static const float y_neg[8] = {0.0f, 1.0f, -1.0f, 1.0f, -0.5f, 0.5f, -0.25f, 0.25f};
    int m;

    for (m = 0; m < 8; m++) {
        ASSERT_IN_RANGE(y_pos[m], wl_psh_ref_map(0.25f, k_mappings[m]), 1e-6f);
        ASSERT_IN_RANGE(y_neg[m], wl_psh_ref_map(-0.25f, k_mappings[m]), 1e-6f);
    }
    // PS_REGISTER_ONE, NEGATIVE_ONE, ONE_HALF, NEGATIVE_ONE_HALF
    ASSERT_IN_RANGE(1.0f, wl_psh_ref_map(0.0f, UINV), 1e-6f);
    ASSERT_IN_RANGE(-1.0f, wl_psh_ref_map(0.0f, EXPN), 1e-6f);
    ASSERT_IN_RANGE(0.5f, wl_psh_ref_map(0.0f, HBNEG), 1e-6f);
    ASSERT_IN_RANGE(-0.5f, wl_psh_ref_map(0.0f, HBN), 1e-6f);
    // output mappings of x = 0.75
    ASSERT_IN_RANGE(0.75f, wl_psh_ref_output(0.75f, O_ID), 1e-6f);
    ASSERT_IN_RANGE(0.25f, wl_psh_ref_output(0.75f, O_BIAS), 1e-6f);
    ASSERT_IN_RANGE(1.5f, wl_psh_ref_output(0.75f, O_X2), 1e-6f);
    ASSERT_IN_RANGE(0.5f, wl_psh_ref_output(0.75f, O_BX2), 1e-6f);
    ASSERT_IN_RANGE(3.0f, wl_psh_ref_output(0.75f, O_X4), 1e-6f);
    ASSERT_IN_RANGE(0.375f, wl_psh_ref_output(0.75f, O_D2), 1e-6f);
    // a whole program: r0 = t0_bx2 . v0_bx2 (dp3), clamped to [-1, 1], then to [0, 1] as the fragment
    {
        uint32_t s[WL_XBOX_PSH_WORDS] = {0};
        WlPshRefInputs in;
        float out[4];

        memset(&in, 0, sizeof in);
        s[WL_XBOX_PSH_COMBINER_COUNT] = 1 | CNT_MUX_MSB;
        s[WL_XBOX_PSH_RGB_INPUTS0] = INPUTS(T0 | EXPN, V0 | EXPN, ZERO, ZERO);
        s[WL_XBOX_PSH_RGB_OUTPUTS0] = OUTPUTS(R0, ZERO, ZERO, O_AB_DOT);
        s[WL_XBOX_PSH_ALPHA_INPUTS0] = INPUTS(T0 | ALPHA, ONE, ZERO, ZERO);
        s[WL_XBOX_PSH_ALPHA_OUTPUTS0] = OUTPUTS(R0, ZERO, ZERO, O_ID);
        in.t[0][0] = 1.0f, in.t[0][1] = 0.5f, in.t[0][2] = 0.5f, in.t[0][3] = 0.25f;
        in.v[0][0] = 0.75f, in.v[0][1] = 1.0f, in.v[0][2] = 0.0f;
        in.t0_enabled = true;
        wl_psh_ref_eval(s, &in, out);
        // 1 * 0.5 + 0 * 1 + 0 * -1 = 0.5
        ASSERT_IN_RANGE(0.5f, out[0], 1e-6f);
        ASSERT_IN_RANGE(0.5f, out[2], 1e-6f);
        ASSERT_IN_RANGE(0.25f, out[3], 1e-6f);
    }
    PASS();
}

TEST psh_agrees_with_the_reference(void) {
    bool verbose = env_on("WL_PSH_ORACLE_VERBOSE"), strict = env_on("WL_PSH_ORACLE_STRICT");
    int i, failed = 0, expected = 0, recovered = 0;

    cases_make();
    // (WL_PSH_ORACLE_REGDOT_OLD=1: the dot products of a register as before register_dot, to see what it changed)
    wl_xbox_psh_set_regdot_old(env_on("WL_PSH_ORACLE_REGDOT_OLD"));
    for (i = 0; i < g_case_count; i++) {
        Outcome o;
        int e = expected_index(g_cases[i].name);

        if (getenv("WL_PSH_ORACLE_ONLY") && strcmp(getenv("WL_PSH_ORACLE_ONLY"), g_cases[i].name) != 0)
            continue;
        outcome_run(&g_cases[i], &o);
        if (o.worst <= TOLERANCE) {
            if (e >= 0) {
                recovered++;
                outcome_print("now agrees", &g_cases[i], &o);
            } else if (verbose) {
                outcome_print("agrees", &g_cases[i], &o);
            }
        } else if (e >= 0 && o.worst <= g_expected[e].worst) {
            expected++;
            outcome_print("expected fail", &g_cases[i], &o);
        } else if (e >= 0) {
            // (listed, but worse than the list says)
            failed++;
            outcome_print("WORSE", &g_cases[i], &o);
            printf("%-14s (listed at %d/255)\n", "", g_expected[e].worst);
        } else {
            failed++;
            outcome_print("FAILS", &g_cases[i], &o);
        }
    }
    printf("psh oracle: %d cases, %d agree within %d/255, %d expected failures, %d now agree (listed), %d new failures\n",
           g_case_count, g_case_count - expected - failed, TOLERANCE, expected, recovered, failed);
    ASSERT_EQ(0, failed);
    wl_xbox_psh_set_regdot_old(false);
    if (strict)
        ASSERT_EQ(0, recovered);
    PASS();
}

SUITE(psh_oracle_suite) {
    RUN_TEST(the_reference_follows_the_xdk_tables);
    RUN_TEST(psh_agrees_with_the_reference);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(psh_oracle_suite);
    GREATEST_MAIN_END();
}
