// SPDX-License-Identifier: MIT
// The NV2A's register combiners as the XDK 3911 describes them (psh_reference.h: the sections each
// rule comes from). The register numbers, mappings and flags are D3D8Types.h's (PS_REGISTER_*,
// PS_INPUTMAPPING_*, PS_CHANNEL_*, PS_COMBINEROUTPUT_*, PS_COMBINERCOUNT_*,
// PS_FINALCOMBINERSETTING_*), in the WL_XBOX_PSH_* word order of xbox/gpu/psh.h.
#include "psh_reference.h"

#include <string.h>

#include "xbox/gpu/psh.h"

// PS_REGISTER_*
enum {
    REF_ZERO = 0x0,
    REF_C0 = 0x1,
    REF_C1 = 0x2,
    REF_FOG = 0x3,
    REF_V0 = 0x4,
    REF_V1 = 0x5,
    REF_T0 = 0x8,
    REF_R0 = 0xc,
    REF_R1 = 0xd,
    REF_V1R0_SUM = 0xe,
    REF_EF_PROD = 0xf,
    REF_REGISTERS = 16
};

static float clampf(float x, float lo, float hi) {
    return x < lo ? lo : x > hi ? hi : x;
}

static float positive(float x) {
    return x > 0.0f ? x : 0.0f;
}

// "PSRGBInputs[0-7] and PSAlphaInputs[0-7]", Input Modifers (the unsigned identity as D3D8Types.h has it)
float wl_psh_ref_map(float x, unsigned mapping) {
    switch (mapping & 0xe0u) {
    case 0x00: // UNSIGNED_IDENTITY: max(0, x)
        return positive(x);
    case 0x20: // UNSIGNED_INVERT: 1 - x (D3D8Types.h: 1 - max(0, x); the same within [-1, 1] once
               // x is taken unsigned, and the CHM's 1 - x for x within [0, 1])
        return 1.0f - positive(x);
    case 0x40: // EXPAND_NORMAL: 2*max(0,x) - 1
        return 2.0f * positive(x) - 1.0f;
    case 0x60: // EXPAND_NEGATE: 1 - 2*max(0,x)
        return 1.0f - 2.0f * positive(x);
    case 0x80: // HALFBIAS_NORMAL: max(0,x) - 1/2
        return positive(x) - 0.5f;
    case 0xa0: // HALFBIAS_NEGATE: 1/2 - max(0,x)
        return 0.5f - positive(x);
    case 0xc0: // SIGNED_IDENTITY: x
        return x;
    default: // SIGNED_NEGATE: -x
        return -x;
    }
}

// "PSRGBOutputs[0-7] and PSAlphaOutputs[0-7]", Flags: the output mapping
float wl_psh_ref_output(float x, unsigned flags) {
    switch (flags & 0x38u) {
    case 0x08: // BIAS
        return x - 0.5f;
    case 0x10: // SHIFTLEFT_1
        return x * 2.0f;
    case 0x18: // SHIFTLEFT_1_BIAS
        return (x - 0.5f) * 2.0f;
    case 0x20: // SHIFTLEFT_2
        return x * 4.0f;
    case 0x30: // SHIFTRIGHT_1
        return x * 0.5f;
    default: // IDENTITY (0x28 and 0x38 are not listed: taken as the identity)
        return x;
    }
}

static void argb(uint32_t c, float out[4]) {
    out[0] = (float)((c >> 16) & 0xffu) / 255.0f;
    out[1] = (float)((c >> 8) & 0xffu) / 255.0f;
    out[2] = (float)(c & 0xffu) / 255.0f;
    out[3] = (float)((c >> 24) & 0xffu) / 255.0f;
}

struct machine {
    float reg[REF_REGISTERS][4];
};

// a register's value as stage `stage` reads it (-1: the final combiner)
static void reg_read(const uint32_t *state, const struct machine *m, unsigned reg, int stage,
                     float out[4]) {
    uint32_t count = state[WL_XBOX_PSH_COMBINER_COUNT];

    switch (reg) {
    case REF_C0: // "PSCombinerCount": UNIQUE_C0 (0x10 << 8) gives each stage its own c0
        argb(stage < 0 ? state[WL_XBOX_PSH_FINAL_CONSTANT0]
                       : state[WL_XBOX_PSH_CONSTANT0_0 + ((count & 0x1000u) ? (unsigned)stage : 0u)],
             out);
        return;
    case REF_C1: // UNIQUE_C1 (0x100 << 8)
        argb(stage < 0 ? state[WL_XBOX_PSH_FINAL_CONSTANT1]
                       : state[WL_XBOX_PSH_CONSTANT1_0 + ((count & 0x10000u) ? (unsigned)stage : 0u)],
             out);
        return;
    default:
        memcpy(out, m->reg[reg], 4 * sizeof(float));
        return;
    }
}

// one input of a general combiner stage: register, channel designator, mapping
static void stage_input(const uint32_t *state, const struct machine *m, unsigned in, int stage,
                        bool alpha_portion, float out[4]) {
    float v[4];
    int k;

    reg_read(state, m, in & 0x0fu, stage, v);
    if (alpha_portion) {
        // PS_CHANNEL_BLUE (0) or PS_CHANNEL_ALPHA (0x10)
        float x = (in & 0x10u) ? v[3] : v[2];
        for (k = 0; k < 4; k++)
            out[k] = x;
    } else {
        // PS_CHANNEL_RGB (0) or PS_CHANNEL_ALPHA (the alpha replicated)
        for (k = 0; k < 3; k++)
            out[k] = (in & 0x10u) ? v[3] : v[k];
        out[3] = v[3];
    }
    for (k = 0; k < 4; k++)
        out[k] = wl_psh_ref_map(out[k], in);
}

// "PSCombinerCount": the mux bit, r0's alpha's most or least significant bit (MUX_MSB: 1 << 8)
static bool mux_bit(const uint32_t *state, float r0_alpha) {
    // (r0's alpha as a byte of the unsigned range; below 0 it reads as 0 here, which the XDK does not say)
    unsigned byte = (unsigned)(clampf(r0_alpha, 0.0f, 1.0f) * 255.0f + 0.5f);

    if (state[WL_XBOX_PSH_COMBINER_COUNT] & 0x100u)
        return (byte & 0x80u) != 0;
    return (byte & 1u) != 0;
}

struct portion_result {
    float ab[4], cd[4], sum[4];
    unsigned ab_dest, cd_dest, sum_dest, flags;
};

static void portion_eval(const uint32_t *state, const struct machine *m, int stage, bool alpha_portion,
                         struct portion_result *res) {
    uint32_t inputs = state[(alpha_portion ? WL_XBOX_PSH_ALPHA_INPUTS0 : WL_XBOX_PSH_RGB_INPUTS0) + stage];
    uint32_t outputs = state[(alpha_portion ? WL_XBOX_PSH_ALPHA_OUTPUTS0 : WL_XBOX_PSH_RGB_OUTPUTS0) + stage];
    float a[4], b[4], c[4], d[4];
    unsigned flags = (outputs >> 12) & 0xffu;
    bool mux;
    int k;

    stage_input(state, m, (inputs >> 24) & 0xffu, stage, alpha_portion, a);
    stage_input(state, m, (inputs >> 16) & 0xffu, stage, alpha_portion, b);
    stage_input(state, m, (inputs >> 8) & 0xffu, stage, alpha_portion, c);
    stage_input(state, m, inputs & 0xffu, stage, alpha_portion, d);
    res->cd_dest = outputs & 0x0fu;
    res->ab_dest = (outputs >> 4) & 0x0fu;
    res->sum_dest = (outputs >> 8) & 0x0fu;
    res->flags = flags;
    // AB_MULTIPLY / AB_DOT_PRODUCT (0x02), CD_MULTIPLY / CD_DOT_PRODUCT (0x01): "valid for the RGB portion only"
    if (!alpha_portion && (flags & 0x02u)) {
        float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        for (k = 0; k < 4; k++)
            res->ab[k] = dot;
    } else {
        for (k = 0; k < 4; k++)
            res->ab[k] = a[k] * b[k];
    }
    if (!alpha_portion && (flags & 0x01u)) {
        float dot = c[0] * d[0] + c[1] * d[1] + c[2] * d[2];
        for (k = 0; k < 4; k++)
            res->cd[k] = dot;
    } else {
        for (k = 0; k < 4; k++)
            res->cd[k] = c[k] * d[k];
    }
    // AB_CD_SUM, or AB_CD_MUX (0x04): "If the mux bit is set ..., mux_sum = cd, otherwise, mux_sum = ab"
    mux = mux_bit(state, m->reg[REF_R0][3]);
    for (k = 0; k < 4; k++)
        res->sum[k] = (flags & 0x04u) ? (mux ? res->cd[k] : res->ab[k]) : res->ab[k] + res->cd[k];
    // the output mapping on all three outputs; each clamped to the register's [-1, 1]
    for (k = 0; k < 4; k++) {
        res->ab[k] = clampf(wl_psh_ref_output(res->ab[k], flags), -1.0f, 1.0f);
        res->cd[k] = clampf(wl_psh_ref_output(res->cd[k], flags), -1.0f, 1.0f);
        res->sum[k] = clampf(wl_psh_ref_output(res->sum[k], flags), -1.0f, 1.0f);
    }
}

static void write_rgb(struct machine *m, unsigned dest, const float v[4]) {
    if (dest == REF_ZERO) // PS_REGISTER_DISCARD
        return;
    memcpy(m->reg[dest], v, 3 * sizeof(float));
}

static void write_alpha(struct machine *m, unsigned dest, float v) {
    if (dest == REF_ZERO)
        return;
    m->reg[dest][3] = v;
}

static void stage_eval(const uint32_t *state, struct machine *m, int stage) {
    struct portion_result rgb, alpha;

    // (both portions read the registers as the stage found them, then write)
    portion_eval(state, m, stage, false, &rgb);
    portion_eval(state, m, stage, true, &alpha);
    write_rgb(m, rgb.ab_dest, rgb.ab);
    write_rgb(m, rgb.cd_dest, rgb.cd);
    write_rgb(m, rgb.sum_dest, rgb.sum);
    write_alpha(m, alpha.ab_dest, alpha.ab[3]);
    write_alpha(m, alpha.cd_dest, alpha.cd[3]);
    write_alpha(m, alpha.sum_dest, alpha.sum[3]);
    // AB_BLUE_TO_ALPHA (0x80), CD_BLUE_TO_ALPHA (0x40): the RGB result's blue to the destination's
    // alpha (taken here after the alpha portion's writes, which the XDK leaves open for one register)
    if (rgb.flags & 0x80u)
        write_alpha(m, rgb.ab_dest, rgb.ab[2]);
    if (rgb.flags & 0x40u)
        write_alpha(m, rgb.cd_dest, rgb.cd[2]);
}

// a final combiner input: register, channel (ALPHA replicates the alpha), unsigned identity or invert
static void final_input(const uint32_t *state, const struct machine *m, unsigned in, float out[3]) {
    float v[4];
    int k;

    reg_read(state, m, in & 0x0fu, -1, v);
    for (k = 0; k < 3; k++) {
        float x = (in & 0x10u) ? v[3] : v[k];
        // (the final combiner takes UNSIGNED_IDENTITY and UNSIGNED_INVERT alone: D3D8Types.h marks the
        // other mappings "invalid for final combiner"; the bit 0x20 decides)
        out[k] = (in & 0x20u) ? 1.0f - positive(x) : positive(x);
    }
}

static void final_eval(const uint32_t *state, struct machine *m, float out[4]) {
    uint32_t abcd = state[WL_XBOX_PSH_FINAL_INPUTS_ABCD], efg = state[WL_XBOX_PSH_FINAL_INPUTS_EFG];
    unsigned settings = efg & 0xffu, gin = (efg >> 8) & 0xffu;
    float e[3], f[3], a[3], b[3], c[3], d[3], v1[3], r0[3], g;
    int k;

    // EF_PROD = e*f (RGB)
    final_input(state, m, (efg >> 24) & 0xffu, e);
    final_input(state, m, (efg >> 16) & 0xffu, f);
    for (k = 0; k < 3; k++)
        m->reg[REF_EF_PROD][k] = e[k] * f[k];
    m->reg[REF_EF_PROD][3] = 0.0f;
    // V1R0_SUM = v1 + r0 (RGB), COMPLEMENT_V1 (0x40) / COMPLEMENT_R0 (0x20) each read through the
    // unsigned invert, CLAMP_SUM (0x80) to [0, 1] (D3D8Types.h; the CHM: "to a positive range")
    for (k = 0; k < 3; k++) {
        v1[k] = (settings & 0x40u) ? 1.0f - positive(m->reg[REF_V1][k]) : positive(m->reg[REF_V1][k]);
        r0[k] = (settings & 0x20u) ? 1.0f - positive(m->reg[REF_R0][k]) : positive(m->reg[REF_R0][k]);
        m->reg[REF_V1R0_SUM][k] = v1[k] + r0[k];
        if (settings & 0x80u)
            m->reg[REF_V1R0_SUM][k] = clampf(m->reg[REF_V1R0_SUM][k], 0.0f, 1.0f);
    }
    m->reg[REF_V1R0_SUM][3] = 0.0f;
    final_input(state, m, (abcd >> 24) & 0xffu, a);
    final_input(state, m, (abcd >> 16) & 0xffu, b);
    final_input(state, m, (abcd >> 8) & 0xffu, c);
    final_input(state, m, abcd & 0xffu, d);
    // rgbout = a*b + (1-a)*c + d
    for (k = 0; k < 3; k++)
        out[k] = clampf(a[k] * b[k] + (1.0f - a[k]) * c[k] + d[k], 0.0f, 1.0f);
    // alphaout = G: its blue unless PS_CHANNEL_ALPHA
    {
        float v[4];

        reg_read(state, m, gin & 0x0fu, -1, v);
        g = (gin & 0x10u) ? v[3] : v[2];
        g = (gin & 0x20u) ? 1.0f - positive(g) : positive(g);
    }
    out[3] = clampf(g, 0.0f, 1.0f);
}

void wl_psh_ref_eval(const uint32_t *state, const WlPshRefInputs *in, float out[4]) {
    struct machine m;
    unsigned count = state[WL_XBOX_PSH_COMBINER_COUNT] & 0xffu, stage;
    int k;

    memset(&m, 0, sizeof m);
    for (stage = 0; stage < 4; stage++)
        memcpy(m.reg[REF_T0 + stage], in->t[stage], 4 * sizeof(float));
    memcpy(m.reg[REF_V0], in->v[0], 4 * sizeof(float));
    memcpy(m.reg[REF_V1], in->v[1], 4 * sizeof(float));
    memcpy(m.reg[REF_FOG], in->fog, 4 * sizeof(float));
    if (in->t0_enabled)
        m.reg[REF_R0][3] = in->t[0][3];
    // ("The count value is an integer from 1 to 8")
    if (count > 8)
        count = 8;
    for (stage = 0; stage < count; stage++)
        stage_eval(state, &m, (int)stage);
    if (!state[WL_XBOX_PSH_FINAL_INPUTS_ABCD] && !state[WL_XBOX_PSH_FINAL_INPUTS_EFG]) {
        for (k = 0; k < 4; k++)
            out[k] = clampf(m.reg[REF_R0][k], 0.0f, 1.0f);
        return;
    }
    final_eval(state, &m, out);
}
