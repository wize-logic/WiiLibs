// SPDX-License-Identifier: MIT
// The NV2A's register combiners (an Xbox pixel shader) on GX's texture environment (TEV).
//
// An Xbox pixel shader runs up to eight general combiner stages, each computing A*B and C*D on
// its registers, for the colour and the alpha apart, and writing them or their sum (or a choice
// of the two) back; then the final combiner, A*B + (1-A)*C + D for the colour and G for the
// alpha. A TEV stage computes d + (1-c)*a + c*b, for the colour and the alpha apart, on 8-bit
// inputs, with one texture and one rasterized colour, and writes it to one of four registers. So:
//
// - each product is a stage (c*b, or (1-c)*a for an inverted input), a sum two, and the final
//   combiner one, its lerp TEV's own;
// - registers are renamed as they are written: a combiner register is wherever its value last
//   went (a TEV register, or the texture or colour it still is until written), so a stage's
//   inputs are all read before its outputs land;
// - an input the stage cannot reach as it is (a second texture or colour, a second constant, both
//   inputs of a product inverted, a signed mapping) is first computed into a free register by a
//   stage of its own;
// - the colour and alpha halves of a combiner stage share TEV stages where their textures and
//   colours agree;
// - a half bias negate or expand negate (0.5 - x, 1 - 2x) is made in its product's own stage,
//   without a register (emit_negated_product), and the alpha's read of the blue of a colour made
//   as a product of a texture, colour or constant in the stage that reads it (inputs_folding);
// - the alpha half reads the blue of a colour that is the same in every channel from a copy made
//   in an alpha (blue_copy), and a colour read only as that blue is not made (elided);
// - the colour's and the alpha's operations of a combiner stage go into TEV stages side by side,
//   in the order an alpha written and read as the colour's input needs (queues_flush);
// - a write is made only where it is read (liveness_compute): by the final combiner, or by a later
//   write that is, not through a product with a constant 0, so a long program's dead chain (a
//   specular whose colour is 0) takes none of the 16 stages, registers or mappings the rest needs;
// - once the stages are made, halves whose results nothing reads are taken out, and a half left
//   alone in its stage moves into another's unused half (stages_compact).
//
// GX's inputs are unsigned and clamped: the signed mappings (expand, half bias) come out clamped
// to [0, 1], and a negation as 0, except in a dot product, whose signed terms TEV's lerp, bias and
// scale make exactly (the bump mapping it serves: signed dot products). A dot product of a
// register (no TEV swap reaches a register's channels) is made again from what the register came
// from, each channel through a swap or a konst selection, in the alpha half (register_dot), where
// none of the NV2A's clamps acts on the way; else it is its product with the other value (a
// constant's channels summed) where only the colour reads it, and else taken as 1; a caller that
// knows such a program makes it by hand instead (WlXboxPshRecipe).
//
// A bumped reflection's cube map (DOT_RFLCT_SPEC) is read through GX's indirect unit, two stages
// before each lookup making its offset from the bump map (bumped_lookups_place), and its normal's
// lookup (DOT_RFLCT_DIFF) is the flat normal, per vertex, in colour 1: the device makes both.
//
// The stages are WiiLibs' TEV program (wl/platform/tev.h), which builds them, merges what their
// inputs need of a stage's order, hands out the registers, checks the result (wl_tev_validate)
// and applies it. The translation works in one static structure: one thread at a time.

#include "xbox/gpu/psh.h"
#include "xbox/gpu/nv2a_fallback.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/base.h"
#include "wl/platform/platform.h"
#include "wl/platform/gx_shadow.h" /* (wl_gx_shadow_compare_old: the switch gxshadowold) */

/* ---------- constants */

enum {
    _register_zero = 0,
    _register_c0 = 1,
    _register_c1 = 2,
    _register_fog = 3,
    _register_v0 = 4,
    _register_v1 = 5,
    _register_t0 = 8,
    _register_t1 = 9,
    _register_t2 = 10,
    _register_t3 = 11,
    _register_r0 = 12,
    _register_r1 = 13,
    _register_v1r0_sum = 14,
    _register_ef_product = 15,
};

/* the combiner registers a stage can write, by name */
enum {
    _name_v0,
    _name_v1,
    _name_t0,
    _name_t1,
    _name_t2,
    _name_t3,
    _name_r0,
    _name_r1,
    NUMBER_OF_NAMES
};

enum { _portion_color, _portion_alpha, NUMBER_OF_PORTIONS };

/* an operand: where a value is */
enum {
    _kind_zero,
    _kind_one,
    _kind_half,
    /* TEV's registers: PREV, REG0, REG1, REG2 */
    _kind_register,
    /* a texture map's texel (index: the map) */
    _kind_texture,
    /* a rasterized colour (index: 0 diffuse, 1 specular) */
    _kind_ras,
    /* a constant (index: its slot) */
    _kind_konst,
    /* a blue the colour half made as a product, made again by the stage that
    reads it, in place of a register (index: its slot, products) */
    _kind_product,
};

/* what an input may leave to the stage that reads it (inputs_folding) */
enum {
    /* its half bias negate or expand negate: no register of its own */
    _fold_mapping = 1,
    /* the blue it reads, made again as a product there */
    _fold_product = 2,
};

enum {
    /* the colour (in the colour half), or the alpha (in the alpha half) */
    _channel_natural,
    /* the alpha, read in the colour half */
    _channel_alpha,
    /* the blue, read in the alpha half */
    _channel_blue,
    /* the red, green or blue in all three of the colour half's channels
    (a dot product's terms, through the swap tables or the constant's
    selection) */
    _channel_red_all,
    _channel_green_all,
    _channel_blue_all,
};

/* an operation's compare (the alpha half's A8 compares are the colour's R8
codes, wl/platform/tev.h) */
enum { _compare_none, _compare_greater, _compare_equal };

#define MAXIMUM_OPERATIONS 48

/* ---------- structures */

struct operand {
    unsigned char kind, index, channel, invert;
    /* signed negation: a product with it is subtracted (TEV's SUB) */
    unsigned char negative;
    /* a signed mapping left to the stage that reads it (emit_product): 0xa0
    half bias negate, 0.5 - x, or 0x60 expand negate, 1 - 2x, below 0 as 0 */
    unsigned char mapping;
};

struct operation {
    struct operand in[4];
    unsigned char subtract, bias, scale, dest;
    /* (its result kept signed, for a later operation's d) */
    unsigned char unclamped;
    /* (TEV's compare in place of the lerp: d + (a > b ? c : 0), or a == b:
    the mux's) */
    unsigned char compare;
    /* (its place among the combiner stage's operations as queued, both
    portions': queues_flush keeps what the order says of their registers) */
    unsigned char sequence;
};

struct translation {
    const uint32_t *state;
    const WlXboxPshTextures *textures;
    WlXboxPshProgram *program;
    bool failed;
    const char *reason;
    /* the second attempt, for a program the exact one does not fit: the
    mappings that would take a register of their own, and the dot
    products that would take three stages, approximated */
    bool economical;
    /* inputs left to the stages that read them (inputs_folding); the last
    attempts go without, as the translation was before it had them */
    bool folding;
    /* the signed dot products (emit_signed_dot): 2 in the alpha half where
    the alpha half reads the result's blue, else in the colour half; 1 in
    the colour half; 0 taken as 1; -1 as before they were made, their
    inputs clamped */
    int signed_dots;
    /* the mux: 2 its compares with 127/255 in a konst of its own (two
    stages), 1 without (three), for the program's own constants; 0 a blend
    by r0's alpha, approximated, where the compares do not fit */
    int mux_mode;
    /* the last attempts: a colour that is a product of values the same in
    every channel made in the alpha half (an alpha register for it), for a
    program whose colour registers run out */
    bool uniform_in_alpha;
    /* what each combiner stage leaves that is read after it (liveness_compute):
    bit name * 2 + portion, back from the final combiner, a write read only by
    writes nothing reads, or by a product with a constant 0, not read */
    bool live_known;
    uint32_t live_after[8];
    /* the last attempts, for a program whose exact translation runs past
    GX's stages and whose approximations drop a texture map: a register's
    alpha times a constant colour (a specular's chain and its colour) taken
    as 0 (product_pruned), the stages it took left to the textures */
    bool prune;
    /* where each name is, for each portion (a colour's may be a register's
    alpha: a value the same in every channel) */
    struct operand names[NUMBER_OF_PORTIONS][NUMBER_OF_NAMES];
    /* what holds each TEV register, for each portion (names and temporaries) */
    WlTevRegPool pools[NUMBER_OF_PORTIONS];
    /* registers whose names moved this combiner stage, freed at its end */
    unsigned char released[NUMBER_OF_PORTIONS][4];
    /* the combiner stage being translated, and its portion */
    int stage, portion_now;
    /* how each name's colour was last made, as products the alpha half can
    read the blue of (blue_recipe_set): the alpha half's reads of a blue the
    colour half wrote to a register recompute it */
    struct blue_recipe {
        bool valid;
        int count;
        struct operand x[2], y[2];
        unsigned flags;
        /* a dot product of x[0] and y[0] (the colour half's operands): the same
        in every channel */
        bool dot;
    } blue[NUMBER_OF_NAMES];
    /* the colour's names and their recipes as this combiner stage began: the
    alpha portion reads blues of those (NV2A reads every input before it
    writes any) */
    struct operand color_before[NUMBER_OF_NAMES];
    struct blue_recipe blue_before[NUMBER_OF_NAMES];
    /* an alpha register holding a name's colour, the same in every channel,
    made for the alpha half's reads of its blue (the register + 1; 0 none),
    and as this combiner stage began; whether its last reader took it over */
    unsigned char blue_copy[NUMBER_OF_NAMES], blue_copy_before[NUMBER_OF_NAMES];
    bool blue_copy_taken[NUMBER_OF_NAMES];
    /* a colour not made, read only as the alpha half's blue, made again from
    its products there; and as this combiner stage began */
    bool elided[NUMBER_OF_NAMES], elided_before[NUMBER_OF_NAMES];
    /* the products of the combiner portion's _kind_product operands */
    struct {
        struct operand x, y;
    } products[4];
    unsigned product_count;
    /* this combiner stage's operations, for each portion, merged at its end */
    struct operation queue[NUMBER_OF_PORTIONS][MAXIMUM_OPERATIONS];
    unsigned queue_count[NUMBER_OF_PORTIONS];
    unsigned char sequence;
    /* the attempts that make a portion whose values go below 0 as NV2A's
    signed registers do (signed_portion); the others clamp them, approximated */
    bool signed_exact;
    /* a name whose register holds a value below 0 or above 1 (raw: written
    unclamped by signed_portion for a later signed read), its range; and as
    this combiner stage began */
    struct name_range {
        bool raw;
        float lo, hi;
    } ranges[NUMBER_OF_PORTIONS][NUMBER_OF_NAMES], ranges_before[NUMBER_OF_PORTIONS][NUMBER_OF_NAMES];
    /* a colour signed_portion made of textures, colours and constants alone:
    its form kept (g_blue_forms), for the alpha half's reads of its blue; and as
    this combiner stage began */
    bool blue_form[NUMBER_OF_NAMES], blue_form_before[NUMBER_OF_NAMES];
};

/* ---------- operands */

static void fail(struct translation *translation, const char *reason) {
    if (!translation->failed)
        translation->reason = reason;
    translation->failed = true;
}

static struct operand operand(unsigned char kind, unsigned char index, unsigned char channel) {
    struct operand result;

    result.kind = kind;
    result.index = index;
    result.channel = channel;
    result.invert = 0;
    result.negative = 0;
    result.mapping = 0;
    return result;
}

static const struct operand zero = {_kind_zero, 0, 0, 0, 0, 0};
static const struct operand one = {_kind_one, 0, 0, 0, 0, 0};

/* an operand with its inversion folded where it can be (constants) */
static struct operand folded(struct operand value) {
    if (value.invert) {
        if (value.kind == _kind_zero)
            return one;
        if (value.kind == _kind_one)
            return zero;
        if (value.kind == _kind_half)
            value.invert = 0;
    }
    return value;
}

/* the approximations' names (psh.h's WL_XBOX_PSH_APPROX_*) */
static const char *const approx_names[WL_XBOX_PSH_APPROX_COUNT] = {
    [WL_XBOX_PSH_APPROX_NONE] = "-",
    [WL_XBOX_PSH_APPROX_KONST4] = "more than four constants",
    [WL_XBOX_PSH_APPROX_KONST7] = "more than seven constants",
    [WL_XBOX_PSH_APPROX_PRELOAD_BLUE] = "a preloaded constant's blue",
    [WL_XBOX_PSH_APPROX_KONST_NEAR] = "a constant near 0 or 1, as it",
    [WL_XBOX_PSH_APPROX_DOT_UNSAMPLED] = "a dot product with a texture GX cannot sample",
    [WL_XBOX_PSH_APPROX_FLAT_NORMAL] = "a bumped lookup made at the flat normal",
    [WL_XBOX_PSH_APPROX_DOT_PRODUCT] = "a dot product of a register, as its product",
    [WL_XBOX_PSH_APPROX_DOT_ECONOMICAL] = "a dot product, economically",
    [WL_XBOX_PSH_APPROX_DOT_REGISTER] = "a dot product of a register",
    [WL_XBOX_PSH_APPROX_DOT_NO_REGISTER] = "a dot product without a register",
    [WL_XBOX_PSH_APPROX_BLUE_AS_ALPHA] = "the blue of a register, read as its alpha",
    [WL_XBOX_PSH_APPROX_NEGATED] = "a negated mapping",
    [WL_XBOX_PSH_APPROX_SIGNED_CLAMPED] = "a signed value clamped to 0",
    [WL_XBOX_PSH_APPROX_SDOT_CLAMPED] = "a signed dot product, its inputs clamped",
    [WL_XBOX_PSH_APPROX_SDOT_REGISTER] = "a signed dot product of a register",
    [WL_XBOX_PSH_APPROX_SDOT] = "a signed dot product",
    [WL_XBOX_PSH_APPROX_PRUNED] = "a register's alpha times a constant, as 0",
    [WL_XBOX_PSH_APPROX_MUX_NEGATIVE] = "a negative product in a mux",
    [WL_XBOX_PSH_APPROX_MUX_LSB] = "a mux by r0's low bit",
    [WL_XBOX_PSH_APPROX_MUX_BLEND] = "a mux as a blend",
    [WL_XBOX_PSH_APPROX_FINAL_SUM] = "an unclamped final sum as A",
    [WL_XBOX_PSH_APPROX_BLUE_COPY] = "a blue to alpha without a stage for its copy",
};

const char *wl_xbox_psh_approx_name(unsigned why) {
    return why < WL_XBOX_PSH_APPROX_COUNT ? approx_names[why] : "?";
}

/* something approximated: the first thing why, and every reason */
static void approximate(WlXboxPshProgram *program, WlXboxPshApprox why) {
    if (!program->approximate) {
        program->approximation = approx_names[why];
        program->why = (unsigned char)why;
    }
    program->why_all |= 1u << why;
    program->approximate = true;
}

/* Direct3D's ARGB as the TEV program's RGBA */
static uint32_t rgba(uint32_t color) {
    return ((uint32_t)color << 8) | ((uint32_t)color >> 24);
}

static unsigned char konst_slot(struct translation *translation, uint32_t color) {
    const WlTevProgram *tev = &translation->program->tev;
    int slot = wl_tev_konst_slot(&translation->program->tev, rgba(color));
    unsigned best = 3, best_distance = ~0u, index;

    if (slot >= 0)
        return (unsigned char)slot;
    /* (more than four constants: the nearest stands in, channel by channel) */
    approximate(translation->program, WL_XBOX_PSH_APPROX_KONST4);
    for (index = 0; index < WL_TEV_KONST_SLOTS; index++) {
        unsigned distance = 0;
        int shift;

        for (shift = 0; shift < 32; shift += 8) {
            int d = (int)((tev->konst[index] >> shift) & 0xFF) - (int)((rgba(color) >> shift) & 0xFF);

            distance += (unsigned)(d < 0 ? -d : d);
        }
        if ((tev->konst_mask & (1u << index)) && distance < best_distance) {
            best = index;
            best_distance = distance;
        }
    }
    return (unsigned char)best;
}

/* whether a constant has a konst register: its own already, or a free one */
static bool konst_available(const struct translation *translation, uint32_t color) {
    const WlTevProgram *tev = &translation->program->tev;
    unsigned index;

    for (index = 0; index < WL_TEV_KONST_SLOTS; index++) {
        if (!(tev->konst_mask & (1u << index)) || tev->konst[index] == rgba(color))
            return true;
    }
    return false;
}

/* wl_xbox_psh_set_konst_old: the nearest konst register in all four channels
stands in for a constant beyond them, whatever channel is read */
static bool g_konst_old;
/* (negmapold: what is read later told by the next stages' inputs alone, as
before liveness_compute: a long program's writes that nothing uses kept, its
negated mappings and signed dot products approximated for the stages) */
static bool g_negmap_old;
/* (signedold: every signed value clamped to [0, 1] where TEV computes it, its
input mappings, products and sums, as before signed_portion, unflagged) */
static bool g_signed_old;
/* (dotbiasold: each term of a dot product of two signed values biased by
TEV's -1/2, -128/255, half a step low a term, as before) */
static bool g_dot_bias_old;
/* (sdotold: a dot product in a portion signed_portion makes (one a later stage
reads signed) failing the signed attempt, the dot product clamped to 0..1,
approximated, as before) */
static bool g_sdot_old;

/* A constant read as one number (an alpha, the alpha half's blue, or a grey's
three) where the four konst registers hold others: the nearest of 0, 1 and
every channel of those registers, each reachable through the konst
selections in either half. The register nearest in all four channels may hold
something else in the channel read: a model shader's final alpha of 0.98 read
from a konst whose alpha is 0 drew a whole model black (d40's bodies on the
console, its doors). False for a colour whose three channels differ. */
static bool konst_nearest_channel(struct translation *translation, uint32_t color, int portion,
                                  bool alpha_channel, struct operand *out) {
    static const unsigned char in_color[4] = {_channel_red_all, _channel_green_all,
                                              _channel_blue_all, _channel_alpha};
    static const unsigned char in_alpha[4] = {_channel_red_all, _channel_green_all, _channel_blue,
                                              _channel_natural};
    const WlTevProgram *tev = &translation->program->tev;
    unsigned r = (color >> 16) & 0xFF, g = (color >> 8) & 0xFF, b = color & 0xFF, a = color >> 24;
    unsigned value, best, index, c;

    if (portion == _portion_color && !alpha_channel) {
        if (r != g || g != b)
            return false;
        value = r;
    } else if (portion == _portion_alpha && !alpha_channel) {
        value = b;
    } else {
        value = a;
    }
    *out = value >= 128 ? one : zero;
    best = value >= 128 ? 255 - value : value;
    for (index = 0; index < WL_TEV_KONST_SLOTS; index++) {
        if (!(tev->konst_mask & (1u << index)))
            continue;
        for (c = 0; c < 4; c++) {
            unsigned v = (tev->konst[index] >> (24 - 8 * c)) & 0xFF;
            unsigned d = v > value ? v - value : value - v;

            if (d < best) {
                best = d;
                *out = operand(_kind_konst, (unsigned char)index,
                               portion == _portion_color ? in_color[c] : in_alpha[c]);
            }
        }
    }
    /* (the choice turns on the constant's value: a program for each set of
    them, not a structure patched, psh_cache.c) */
    translation->program->folded = true;
    approximate(translation->program, WL_XBOX_PSH_APPROX_KONST4);
    return true;
}

/* a constant with its channels within 3/255 of 0 or 1 made 0 or 1 (where the
konst registers are all taken: a title's near-black and near-white) */
static uint32_t constant_snapped(uint32_t color) {
    uint32_t out = 0;
    int shift;

    for (shift = 0; shift < 32; shift += 8) {
        uint32_t v = (color >> shift) & 0xFF;

        out |= (v <= 3 ? 0u : v >= 252 ? 255u : v) << shift;
    }
    return out;
}

/* a texture stage's texel, read in the portion */
static struct operand texture_operand(struct translation *translation, int stage, int portion) {
    const WlXboxPshTextures *textures = translation->textures;

    /* (what the device makes per vertex in colour 1: a normal's lookup) */
    if (textures->vertex_color & (1U << stage))
        return operand(_kind_ras, 1, _channel_natural);
    if (!(textures->present & (1U << stage))) {
        wl_nv2a_fb(WL_NV2A_FB_PSH_TEXTURE_ABSENT); /* (read as 0: nv2a_fallback.h) */
        return zero;
    }
    if (portion == _portion_color) {
        if (textures->contents[stage] == WL_XBOX_PSH_TEXTURE_ALPHA)
            return one;
        return operand(_kind_texture, (unsigned char)stage, _channel_natural);
    }
    if (textures->contents[stage] == WL_XBOX_PSH_TEXTURE_COLOR)
        return one;
    if (textures->separate_alpha & (1U << stage))
        return operand(_kind_texture, (unsigned char)(stage + 4), _channel_natural);
    return operand(_kind_texture, (unsigned char)stage, _channel_natural);
}

/* where the names start: t0-t3 their textures, v0 and v1 the colours, r0
the alpha of t0 (as the hardware starts it), r1 nothing */
static void names_initialize(struct translation *translation) {
    int portion, stage;

    for (portion = 0; portion < NUMBER_OF_PORTIONS; portion++) {
        for (stage = 0; stage < 4; stage++)
            translation->names[portion][_name_t0 + stage] =
                texture_operand(translation, stage, portion);
        translation->names[portion][_name_v0] = operand(_kind_ras, 0, _channel_natural);
        translation->names[portion][_name_v1] = operand(_kind_ras, 1, _channel_natural);
        translation->names[portion][_name_r1] = zero;
    }
    /* (v0's alpha a texture's, where the device makes it one) */
    if (translation->textures->d0_alpha_map)
        translation->names[_portion_alpha][_name_v0] =
            operand(_kind_texture,
                    (unsigned char)(WL_XBOX_PSH_D0_ALPHA_MAP + translation->textures->d0_alpha_map),
                    _channel_natural);
    translation->names[_portion_color][_name_r0] = zero;
    translation->names[_portion_alpha][_name_r0] = texture_operand(translation, 0, _portion_alpha);
}

static int register_of_name(int name) {
    static const unsigned char registers[NUMBER_OF_NAMES] = {4, 5, 8, 9, 10, 11, 12, 13};

    return registers[name];
}

static int name_of(unsigned long reg) {
    switch (reg) {
    case _register_v0:
        return _name_v0;
    case _register_v1:
        return _name_v1;
    case _register_t0:
        return _name_t0;
    case _register_t1:
        return _name_t1;
    case _register_t2:
        return _name_t2;
    case _register_t3:
        return _name_t3;
    case _register_r0:
        return _name_r0;
    case _register_r1:
        return _name_r1;
    default:
        return -1;
    }
}

/* ---------- constants

GX has four konst registers. A program with more distinct constants keeps
in them those it needs in every channel (dot products, through the konst
selections) and then the rest it can, and gives the others to TEV
registers, set before its stages run and kept for it (constants_place). */

/* a constant as it is read in a portion, when that is 0 or 1 in every
channel read: no konst register for it */
static bool constant_trivial(uint32_t color, int portion, bool alpha_channel, struct operand *out) {
    unsigned r = (color >> 16) & 0xFF, g = (color >> 8) & 0xFF, b = color & 0xFF, a = color >> 24;
    unsigned value;

    if (portion == _portion_color && !alpha_channel) {
        if (r != g || g != b)
            return false;
        value = r;
    } else if (portion == _portion_alpha && !alpha_channel) {
        value = b;
    } else {
        value = a;
    }
    if (value != 0 && value != 255)
        return false;
    *out = value ? one : zero;
    return true;
}

static int preloaded_register(const struct translation *translation, uint32_t color) {
    const WlTevProgram *tev = &translation->program->tev;
    int reg;

    for (reg = WL_TEV_REG2; reg >= WL_TEV_REG0; reg--) {
        if ((tev->preload_mask & (1u << reg)) && tev->preload[reg] == rgba(color))
            return reg;
    }
    return -1;
}

static void constants_place(struct translation *translation) {
    const uint32_t *state = translation->state;
    WlXboxPshProgram *program = translation->program;
    uint32_t values[24];
    bool broadcast[24], placed[24];
    unsigned count = 0, index, konst = 0, preloads = 0;
    unsigned long combiner_count = state[WL_XBOX_PSH_COMBINER_COUNT] & 0xff;
    uint32_t combiners = state[WL_XBOX_PSH_COMBINER_COUNT];
    unsigned long stage;
    int portion, shift;

#define CONSTANT_ADD(value, wide)                                                                  \
    do {                                                                                           \
        uint32_t constant_value_ = (value);                                                        \
        unsigned constant_index_;                                                                  \
        for (constant_index_ = 0;                                                                  \
             constant_index_ < count && values[constant_index_] != constant_value_;                \
             constant_index_++)                                                                    \
            ;                                                                                      \
        if (constant_index_ == count && count < 24) {                                              \
            values[count] = constant_value_;                                                       \
            broadcast[count++] = (wide);                                                           \
        } else if (constant_index_ < count && (wide))                                              \
            broadcast[constant_index_] = true;                                                     \
    } while (0)

    wl_nv2a_fb_n(WL_NV2A_FB_PSH_COMBINERS_OVER, combiner_count > 8);
    if (combiner_count > 8)
        combiner_count = 8;
    for (stage = 0; stage < combiner_count; stage++) {
        for (portion = 0; portion < NUMBER_OF_PORTIONS; portion++) {
            uint32_t inputs = state[(portion == _portion_alpha ? WL_XBOX_PSH_ALPHA_INPUTS0
                                                               : WL_XBOX_PSH_RGB_INPUTS0) +
                                    stage];
            unsigned flags =
                (unsigned)(state[(portion == _portion_alpha ? WL_XBOX_PSH_ALPHA_OUTPUTS0
                                                            : WL_XBOX_PSH_RGB_OUTPUTS0) +
                                 stage] >>
                           12);

            for (shift = 24, index = 0; shift >= 0; shift -= 8, index++) {
                unsigned long reg = (inputs >> shift) & 0x0f;
                bool wide = portion == _portion_color &&
                            ((index < 2 && (flags & 0x02)) || (index >= 2 && (flags & 0x01)));
                bool alpha_channel = ((inputs >> shift) & 0x10) != 0;
                struct operand trivial;

                if ((reg == _register_c0 &&
                     constant_trivial(
                         state[WL_XBOX_PSH_CONSTANT0_0 + ((combiners & 0x1000) ? stage : 0)],
                         portion, alpha_channel, &trivial)) ||
                    (reg == _register_c1 &&
                     constant_trivial(
                         state[WL_XBOX_PSH_CONSTANT1_0 + ((combiners & 0x10000) ? stage : 0)],
                         portion, alpha_channel, &trivial)))
                    continue;
                if (reg == _register_c0)
                    CONSTANT_ADD(
                        state[WL_XBOX_PSH_CONSTANT0_0 + ((combiners & 0x1000) ? stage : 0)], wide);
                else if (reg == _register_c1)
                    CONSTANT_ADD(
                        state[WL_XBOX_PSH_CONSTANT1_0 + ((combiners & 0x10000) ? stage : 0)], wide);
                else if (reg == _register_fog && portion == _portion_color &&
                         !((inputs >> shift) & 0x10))
                    CONSTANT_ADD(translation->textures->fog_color | 0xFF000000UL, false);
            }
        }
    }
    for (shift = 0; shift < 32; shift += 8) {
        unsigned long input = (state[WL_XBOX_PSH_FINAL_INPUTS_ABCD] >> shift) & 0xff;
        unsigned long reg = input & 0x0f;
        struct operand trivial;

        if ((reg == _register_c0 &&
             constant_trivial(state[WL_XBOX_PSH_FINAL_CONSTANT0], _portion_color,
                              (input & 0x10) != 0, &trivial)) ||
            (reg == _register_c1 &&
             constant_trivial(state[WL_XBOX_PSH_FINAL_CONSTANT1], _portion_color,
                              (input & 0x10) != 0, &trivial)))
            continue;
        if (reg == _register_c0)
            CONSTANT_ADD(state[WL_XBOX_PSH_FINAL_CONSTANT0], false);
        else if (reg == _register_c1)
            CONSTANT_ADD(state[WL_XBOX_PSH_FINAL_CONSTANT1], false);
        else if (reg == _register_fog)
            CONSTANT_ADD(translation->textures->fog_color | 0xFF000000UL, false);
    }
    for (shift = 8; shift < 32; shift += 8) {
        unsigned long input = (state[WL_XBOX_PSH_FINAL_INPUTS_EFG] >> shift) & 0xff;
        unsigned long reg = input & 0x0f;
        struct operand trivial;
        /* (E and F are read as colour, G as alpha) */
        int portion_read = shift == 8 ? _portion_alpha : _portion_color;

        if ((reg == _register_c0 &&
             constant_trivial(state[WL_XBOX_PSH_FINAL_CONSTANT0], portion_read,
                              portion_read == _portion_alpha || (input & 0x10) != 0, &trivial)) ||
            (reg == _register_c1 &&
             constant_trivial(state[WL_XBOX_PSH_FINAL_CONSTANT1], portion_read,
                              portion_read == _portion_alpha || (input & 0x10) != 0, &trivial)))
            continue;
        if (reg == _register_c0)
            CONSTANT_ADD(state[WL_XBOX_PSH_FINAL_CONSTANT0], false);
        else if (reg == _register_c1)
            CONSTANT_ADD(state[WL_XBOX_PSH_FINAL_CONSTANT1], false);
    }
#undef CONSTANT_ADD
    if (count <= 4)
        return;
    /* the four konst registers: those needed in every channel, then the
    first others; the rest to REG2, REG1, REG0, kept for them */
    memset(placed, 0, sizeof(placed));
    for (index = 0; index < count && konst < 4; index++) {
        if (broadcast[index]) {
            wl_tev_konst_slot(&program->tev, rgba(values[index]));
            placed[index] = true;
            konst++;
        }
    }
    for (index = 0; index < count && konst < 4; index++) {
        if (!broadcast[index]) {
            wl_tev_konst_slot(&program->tev, rgba(values[index]));
            placed[index] = true;
            konst++;
        }
    }
    for (index = 0; index < count; index++) {
        unsigned char reg;

        if (placed[index])
            continue;
        if (preloads >= 3) {
            approximate(program, WL_XBOX_PSH_APPROX_KONST7);
            continue;
        }
        reg = (unsigned char)(WL_TEV_REG2 - preloads++);
        wl_tev_preload(&program->tev, reg, rgba(values[index]));
        wl_tev_pool_retain(&translation->pools[_portion_color], reg);
        wl_tev_pool_retain(&translation->pools[_portion_alpha], reg);
    }
}

/* the colour of a name whose blue the alpha portion reads, and how it was
made: as the combiner stage began (NV2A reads every input before it writes
any), unless that is a register's colour whose products are not known: then
as the colour portion left it */
static const struct operand *blue_location(const struct translation *translation, int name,
                                           const struct blue_recipe **recipe) {
    const struct operand *before = &translation->color_before[name];

    *recipe = &translation->blue_before[name];
    return before;
}

/* a register read in a portion (alpha_channel: its alpha in the colour
portion, in the alpha portion its alpha rather than its blue) */
static struct operand register_operand(struct translation *translation, unsigned long reg,
                                       bool alpha_channel, int portion, int stage) {
    const uint32_t *state = translation->state;
    struct operand result;
    int name = name_of(reg);

    if (reg == _register_c0 || reg == _register_c1) {
        uint32_t color;

        if (stage < 0) {
            color = state[reg == _register_c0 ? WL_XBOX_PSH_FINAL_CONSTANT0
                                              : WL_XBOX_PSH_FINAL_CONSTANT1];
        } else {
            uint32_t count = state[WL_XBOX_PSH_COMBINER_COUNT];
            bool unique = reg == _register_c0 ? (count & 0x1000) != 0 : (count & 0x10000) != 0;

            color =
                state[(reg == _register_c0 ? WL_XBOX_PSH_CONSTANT0_0 : WL_XBOX_PSH_CONSTANT1_0) +
                      (unique ? stage : 0)];
        }
        {
            int preloaded = preloaded_register(translation, color);
            struct operand trivial;

            if (constant_trivial(color, portion, alpha_channel, &trivial))
                return trivial;
            if (preloaded >= 0) {
                /* (a constant in a TEV register: its blue unreachable from the
                alpha half, its alpha read instead) */
                if (portion == _portion_alpha && !alpha_channel)
                    approximate(translation->program, WL_XBOX_PSH_APPROX_PRELOAD_BLUE);
                return operand(_kind_register, (unsigned char)preloaded,
                               portion == _portion_color && alpha_channel ? _channel_alpha
                                                                          : _channel_natural);
            }
        }
        {
            struct operand trivial;

            if (!konst_available(translation, color) &&
                constant_trivial(constant_snapped(color), portion, alpha_channel, &trivial)) {
                approximate(translation->program, WL_XBOX_PSH_APPROX_KONST_NEAR);
                return trivial;
            }
            if (!g_konst_old && !konst_available(translation, color) &&
                konst_nearest_channel(translation, color, portion, alpha_channel, &trivial))
                return trivial;
        }
        result = operand(_kind_konst, konst_slot(translation, color), _channel_natural);
    } else if (reg == _register_fog) {
        /* the fog register: its colour the fog's, its alpha the vertex's fog
        factor, read from the fog ramp (WL_XBOX_PSH_FOG_MAP: an intensity equal to
        its coordinate, the factor); 1 without fog */
        const WlXboxPshTextures *textures = translation->textures;

        if ((portion == _portion_alpha && alpha_channel) ||
            (portion == _portion_color && alpha_channel)) {
            if (!textures->fog) {
                wl_nv2a_fb(WL_NV2A_FB_PSH_FOG_ALPHA);
                return one;
            }
            result = operand(_kind_texture, WL_XBOX_PSH_FOG_MAP, _channel_natural);
            if (portion == _portion_color)
                result.channel = _channel_alpha;
            return result;
        }
        {
            int preloaded = preloaded_register(translation, textures->fog_color | 0xFF000000UL);
            struct operand trivial;

            /* (the alpha half reads the colour's blue) */
            if (constant_trivial(textures->fog_color | 0xFF000000UL, portion, false, &trivial))
                return trivial;
            if (preloaded >= 0) {
                if (portion == _portion_alpha)
                    approximate(translation->program, WL_XBOX_PSH_APPROX_PRELOAD_BLUE);
                return operand(_kind_register, (unsigned char)preloaded, _channel_natural);
            }
        }
        result = operand(_kind_konst, konst_slot(translation, textures->fog_color | 0xFF000000UL),
                         portion == _portion_alpha ? _channel_blue : _channel_natural);
        return result;
    } else if (name >= 0) {
        if (portion == _portion_color) {
            result = translation->names[alpha_channel ? _portion_alpha : _portion_color][name];
            /* (an alpha that is a texture's, a colour's or a constant's blue:
            that blue in all three) */
            if (alpha_channel && result.kind >= _kind_register)
                result.channel =
                    result.channel == _channel_blue ? _channel_blue_all : _channel_alpha;
        } else if (alpha_channel) {
            result = translation->names[_portion_alpha][name];
        } else {
            /* the blue: a texture's, a colour's or a constant's through the
            swap tables; a register's alpha stands in for its blue */
            const struct blue_recipe *recipe;

            result = *blue_location(translation, name, &recipe);
            if (result.kind == _kind_register && result.channel == _channel_alpha)
                /* (a colour that is a register's alpha: its blue too) */
                result.channel = _channel_natural;
            else if (result.kind == _kind_register)
                result = translation->names[_portion_alpha][name];
            else if (result.kind >= _kind_texture)
                /* (a replicated alpha's blue is the alpha) */
                result.channel =
                    result.channel == _channel_alpha ? _channel_natural : _channel_blue;
        }
        return result;
    } else {
        /* (a register a general combiner cannot read: nv2a_fallback.h) */
        wl_nv2a_fb_n(WL_NV2A_FB_PSH_REGISTER_ZERO, reg != _register_zero);
        return zero;
    }
    if (portion == _portion_color)
        result.channel = alpha_channel ? _channel_alpha : _channel_natural;
    else
        result.channel = alpha_channel ? _channel_natural : _channel_blue;
    return result;
}

/* ---------- registers */

/* the registers whose names moved this combiner stage: not handed out
until it ends */
static uint32_t registers_released(const struct translation *translation, int portion) {
    uint32_t mask = 0;
    int reg;

    for (reg = 0; reg < 4; reg++) {
        if (translation->released[portion][reg])
            mask |= 1u << reg;
    }
    return mask;
}

/* (PREV last: the final combiner's) */
static int register_allocate(struct translation *translation, int portion) {
    return wl_tev_pool_alloc(&translation->pools[portion],
                             registers_released(translation, portion));
}

static void register_free(struct translation *translation, int portion, int reg) {
    if (reg >= 0)
        wl_tev_pool_release(&translation->pools[portion], (uint8_t)reg);
}

/* the pool a portion's name in a register is held in: a colour's name may
stand for a register's alpha (the same in every channel), held in the
alpha's */
static int location_pool(int portion, const struct operand *location) {
    return portion == _portion_color && location->channel == _channel_alpha ? _portion_alpha
                                                                            : portion;
}

/* ---------- operations */

static void queue(struct translation *translation, int portion, const struct operation *operation) {
    if (translation->queue_count[portion] >= MAXIMUM_OPERATIONS) {
        fail(translation, "too many operations");
        return;
    }
    translation->queue[portion][translation->queue_count[portion]] = *operation;
    translation->queue[portion][translation->queue_count[portion]++].sequence =
        translation->sequence++;
}

static struct operation operation_new(int dest) {
    struct operation result;

    memset(&result, 0, sizeof(result));
    result.in[0] = result.in[1] = result.in[2] = result.in[3] = zero;
    result.dest = (unsigned char)dest;
    return result;
}

/* the constant selection an operand takes in a portion (WL_TEV_KSEL_NONE:
none) */
static unsigned char konst_selection(const struct operand *value, int portion) {
    if (portion == _portion_color) {
        if (value->kind != _kind_konst)
            return WL_TEV_KSEL_NONE;
        switch (value->channel) {
        case _channel_alpha:
            return wl_tev_kcsel(value->index, WL_TEV_K_A);
        case _channel_red_all:
            return wl_tev_kcsel(value->index, WL_TEV_K_R);
        case _channel_green_all:
            return wl_tev_kcsel(value->index, WL_TEV_K_G);
        case _channel_blue_all:
            return wl_tev_kcsel(value->index, WL_TEV_K_B);
        default:
            return wl_tev_kcsel(value->index, WL_TEV_K_RGB);
        }
    }
    switch (value->kind) {
    case _kind_one:
        return WL_TEV_KSEL_1;
    case _kind_half:
        return WL_TEV_KSEL_1_2;
    case _kind_konst:
        switch (value->channel) {
        case _channel_red_all:
            return wl_tev_kasel(value->index, WL_TEV_K_R);
        case _channel_green_all:
            return wl_tev_kasel(value->index, WL_TEV_K_G);
        case _channel_blue:
        case _channel_blue_all:
            return wl_tev_kasel(value->index, WL_TEV_K_B);
        default:
            return wl_tev_kasel(value->index, WL_TEV_K_A);
        }
    default:
        return WL_TEV_KSEL_NONE;
    }
}

/* adds what an operand takes of a stage (WlTevNeeds: a texture and the swap
tables that serve its read, a rasterized colour and its, the portion's
constant selection); false when it clashes with what is there */
static bool resources_add(WlTevNeeds *needs, const struct operand *value, int portion) {
    unsigned char konst = konst_selection(value, portion);
    unsigned char swap;

    if (konst != WL_TEV_KSEL_NONE)
        return (portion == _portion_color ? wl_tev_needs_konst_color
                                          : wl_tev_needs_konst_alpha)(needs, konst);
    if (value->kind != _kind_texture && value->kind != _kind_ras)
        return true;
    /* the swap tables the read can take (swap_tables_set), as a set: 0 as
    it is (RGBA), 1 the red everywhere, 2 the green, 3 the blue in the alpha
    (RGBB, the colour as it is) */
    switch (value->channel) {
    case _channel_red_all:
        swap = 1u << 1;
        break;
    case _channel_green_all:
        swap = 1u << 2;
        break;
    case _channel_blue_all:
    case _channel_blue:
        swap = 1u << 3;
        break;
    case _channel_alpha:
        swap = 1u << 0;
        break;
    default:
        swap = portion == _portion_color ? (1u << 0) | (1u << 3) : 1u << 0;
        break;
    }
    if (value->kind == _kind_ras)
        return wl_tev_needs_channel(needs, value->index ? WL_TEV_CH_COLOR1A1 : WL_TEV_CH_COLOR0A0,
                                    swap);
    /* (a texture stage's map, or four after for its separate alpha, at the
    stage's coordinate; the fog ramp's; D0's alpha's map) */
    if (value->index == WL_XBOX_PSH_FOG_MAP)
        return wl_tev_needs_texture(needs, WL_XBOX_PSH_FOG_TEXCOORD, WL_XBOX_PSH_FOG_TEXMAP, swap);
    if (value->index >= WL_XBOX_PSH_D0_ALPHA_MAP)
        return wl_tev_needs_texture(needs, WL_XBOX_PSH_D0_ALPHA_TEXCOORD,
                                    (uint8_t)(value->index - WL_XBOX_PSH_D0_ALPHA_MAP), swap);
    return wl_tev_needs_texture(needs, (uint8_t)(value->index & 3), value->index, swap);
}

static struct operand materialized(struct translation *translation, int portion,
                                   struct operand value);
static bool register_available(const struct translation *translation, int portion);
static bool operand_reads(const struct operand *value, int reading_portion, int reg, int pool);

/* whether an operation reads a register of its portion's pool, other than
through input `except` */
static bool operation_reads(const struct operation *operation, int portion, int reg, int except) {
    int index;

    for (index = 0; index < 4; index++) {
        if (index != except && operand_reads(&operation->in[index], portion, reg, portion))
            return true;
    }
    return false;
}

/* queues an operation whose inputs may clash: the ones that do are first
computed into registers of their own */
static void emit(struct translation *translation, int portion, struct operation *operation) {
    WlTevNeeds resources;
    int temporaries[4] = {-1, -1, -1, -1};
    int index;

    wl_tev_needs_clear(&resources);
    for (index = 0; index < 4; index++) {
        if (resources_add(&resources, &operation->in[index], portion))
            continue;
        if (register_available(translation, portion)) {
            operation->in[index] = materialized(translation, portion, operation->in[index]);
            if (operation->in[index].kind == _kind_register)
                temporaries[index] = operation->in[index].index;
        } else if (!operation_reads(operation, portion, operation->dest, index)) {
            /* (no free register: the input goes to the operation's own
            destination first, which nothing else it reads is) */
            struct operation copy = operation_new(operation->dest);
            unsigned char negative = operation->in[index].negative;

            copy.in[3] = operation->in[index];
            copy.in[3].negative = 0;
            if (copy.in[3].invert) {
                copy.in[3].invert = 0;
                copy.in[0] = one;
                copy.in[2] = copy.in[3];
                copy.in[3] = zero;
            }
            queue(translation, portion, &copy);
            operation->in[index] = operand(_kind_register, operation->dest, _channel_natural);
            operation->in[index].negative = negative;
        } else {
            fail(translation, "no free register");
        }
    }
    queue(translation, portion, operation);
    for (index = 0; index < 4; index++)
        register_free(translation, portion, temporaries[index]);
}

/* the value in a register of its own (an inverted value inverted there):
the caller frees it */
static struct operand materialized(struct translation *translation, int portion,
                                   struct operand value) {
    struct operation operation;
    struct operand copy;
    unsigned char negative;
    int reg = register_allocate(translation, portion);

    if (reg < 0) {
        fail(translation, "no free register");
        return zero;
    }
    operation = operation_new(reg);
    /* (a negation stays with the copy: -x is x's copy, negated) */
    negative = value.negative;
    value.negative = 0;
    if (value.invert) {
        /* (1 - c) * a */
        value.invert = 0;
        operation.in[0] = one;
        operation.in[2] = value;
    } else {
        operation.in[3] = value;
    }
    emit(translation, portion, &operation);
    copy = operand(_kind_register, (unsigned char)reg, _channel_natural);
    copy.negative = negative;
    return copy;
}

/* a combiner output's mapping (its flags' 0x38) as TEV's bias and scale */
static void output_mapping(struct operation *operation, unsigned flags) {
    switch (flags & 0x38) {
    case 0x08:
        operation->bias = WL_TEV_BIAS_SUBHALF;
        break;
    case 0x10:
        operation->scale = WL_TEV_SCALE_2;
        break;
    case 0x18:
        operation->bias = WL_TEV_BIAS_SUBHALF;
        operation->scale = WL_TEV_SCALE_2;
        break;
    case 0x20:
        operation->scale = WL_TEV_SCALE_4;
        break;
    case 0x30:
        operation->scale = WL_TEV_DIVIDE_2;
        break;
    default:
        break;
    }
}

/* x * y as TEV's lerp, in an operation's a, b and c: c * b, or (1 - c) * a
for an inverted input (both inverted: x first in a register of its own,
returned for the caller to free) */
static int product_lerp(struct translation *translation, int portion, struct operand x,
                        struct operand y, struct operation *operation) {
    int temporary = -1;

    if (x.invert && y.invert) {
        x = materialized(translation, portion, x);
        temporary = x.kind == _kind_register ? x.index : -1;
    }
    if (x.invert) {
        struct operand swap = x;

        x = y;
        y = swap;
    }
    if (x.kind == _kind_zero || y.kind == _kind_zero) {
        /* (nothing) */
    } else if (y.invert) {
        y.invert = 0;
        operation->in[0] = x;
        operation->in[2] = y;
    } else if (y.kind == _kind_one) {
        operation->in[0] = x;
    } else if (x.kind == _kind_one) {
        operation->in[0] = y;
    } else {
        operation->in[1] = x;
        operation->in[2] = y;
    }
    return temporary;
}

/* whether a negated mapping's product, times `scale` (1 for the half bias
negate, 2 for the expand negate), takes a combiner output's mapping in the
same stage (emit_negated_product) */
static bool negated_mapping_composes(int scale, unsigned output) {
    return scale == 1 || output == 0x00 || output == 0x10 || output == 0x30;
}

static void emit_product(struct translation *translation, int portion, struct operand x,
                         struct operand y, struct operand d, unsigned flags, int dest);

/* x * y, mapped, into dest, x's value v under a negated mapping: the half
bias negate's y * max(0, 0.5 - v), the expand negate's y * max(0, 1 - 2v).
TEV makes y * (0.5 - v) in one stage as 0 - ((1 - y) * 1/2 + y * v) + 1/2
(for an inverted y, 1 - z: 0 - ((1 - z) * v + z * 1/2) + 1/2; for y = 1,
0 - v + 1/2, v itself maybe a product), then times 2 for the expand negate,
and the stage's own clamp is the mapping's: y is not below 0, so the
product is below 0 just when 0.5 - v is, and every output mapping keeps a
value below 0 there. So the stage must write the product alone: d is 0, and
y neither negated nor mapped (inputs_folding sees to it). */
static void emit_negated_product(struct translation *translation, int portion, struct operand x,
                                 struct operand y, struct operand d, unsigned flags, int dest) {
    struct operation operation = operation_new(dest);
    struct operand value, half = operand(_kind_half, 0, 0);
    unsigned output = flags & 0x38;
    int scale, factor, temporary = -1, index;
    WlTevNeeds resources;
    bool fits = true;

    if (y.mapping) {
        struct operand swap = x;

        x = y;
        y = swap;
    }
    scale = x.mapping == 0x60 ? 2 : 1;
    value = x;
    value.mapping = 0;
    if (y.kind == _kind_zero) {
        emit_product(translation, portion, zero, zero, d, flags, dest);
        return;
    }
    if (!y.mapping && !y.negative && y.kind != _kind_product &&
        (value.kind != _kind_product || y.kind == _kind_one) && d.kind == _kind_zero &&
        negated_mapping_composes(scale, output)) {
        operation.subtract = 1;
        if (y.kind == _kind_one) {
            if (value.kind == _kind_product)
                temporary = product_lerp(translation, portion, translation->products[value.index].x,
                                         translation->products[value.index].y, &operation);
            else
                operation.in[0] = value;
        } else if (y.invert) {
            operation.in[0] = value;
            operation.in[1] = half;
            operation.in[2] = y;
            operation.in[2].invert = 0;
        } else {
            operation.in[0] = half;
            operation.in[1] = value;
            operation.in[2] = y;
        }
        /* (the 1/2 and an output's -1/2 cancel) */
        operation.bias = output == 0x08 || output == 0x18 ? WL_TEV_BIAS_ZERO : WL_TEV_BIAS_ADDHALF;
        factor = (output == 0x10 || output == 0x18 ? 2 : output == 0x20 ? 4 : 1) * scale;
        operation.scale = output == 0x30 ? (factor == 2 ? WL_TEV_SCALE_1 : WL_TEV_DIVIDE_2)
                          : factor == 4  ? WL_TEV_SCALE_4
                          : factor == 2  ? WL_TEV_SCALE_2
                                         : WL_TEV_SCALE_1;
        /* (what the stage cannot read, emit computes into a register first:
        without one, as before) */
        wl_tev_needs_clear(&resources);
        for (index = 0; index < 4; index++)
            fits = fits && resources_add(&resources, &operation.in[index], portion);
        if (fits || register_available(translation, portion)) {
            emit(translation, portion, &operation);
            register_free(translation, portion, temporary);
            return;
        }
        register_free(translation, portion, temporary);
    }
    if (value.kind == _kind_konst && !y.mapping && !y.negative && y.kind != _kind_product) {
        /* (of a constant, where 1/2 and it do not fit one stage: the constant it
        maps to, each channel, in a slot of its own) */
        uint32_t color = translation->program->tev.konst[value.index], mapped = 0;
        int shift, slot;

        for (shift = 0; shift < 32; shift += 8) {
            float v = (float)((color >> shift) & 0xFF) / 255.0f;

            v = scale == 2 ? 1.0f - 2.0f * v : 0.5f - v;
            mapped |= (uint32_t)((v < 0.0f ? 0.0f : v) * 255.0f + 0.5f) << shift;
        }
        slot = wl_tev_konst_slot(&translation->program->tev, mapped);
        if (slot >= 0) {
            value.index = (unsigned char)slot;
            emit_product(translation, portion, value, y, d, flags, dest);
            return;
        }
    }
    /* (inputs_folding makes this rare: the attempts without folding map it
    in a register of its own, as before) */
    fail(translation, "a negated mapping its stage cannot make");
}

/* x * y + d, mapped, into dest: c * b, or (1 - c) * a for an inverted input */
static void emit_product(struct translation *translation, int portion, struct operand x,
                         struct operand y, struct operand d, unsigned flags, int dest) {
    struct operation operation = operation_new(dest);
    int temporary = -1, d_temporary = -1;

    x = folded(x);
    y = folded(y);
    if (x.mapping || y.mapping) {
        emit_negated_product(translation, portion, x, y, d, flags, dest);
        return;
    }
    /* (a blue made again here: its own product, times 1) */
    if (y.kind == _kind_product) {
        struct operand swap = x;

        x = y;
        y = swap;
    }
    if (x.kind == _kind_product && y.kind != _kind_zero) {
        if (y.kind != _kind_one || y.negative) {
            fail(translation, "a product made again, not times 1");
            return;
        }
        emit_product(translation, portion, translation->products[x.index].x,
                     translation->products[x.index].y, d, flags, dest);
        return;
    }
    if (x.kind == _kind_product)
        x = zero;
    /* (a negated factor: the product subtracted from d) */
    operation.subtract = (unsigned char)(x.negative ^ y.negative);
    x.negative = y.negative = 0;
    if (d.invert) {
        d = materialized(translation, portion, d);
        d_temporary = d.kind == _kind_register ? d.index : -1;
    }
    temporary = product_lerp(translation, portion, x, y, &operation);
    operation.in[3] = d;
    output_mapping(&operation, flags);
    emit(translation, portion, &operation);
    register_free(translation, portion, temporary);
    register_free(translation, portion, d_temporary);
}

/* ---------- dot products

dot(x, y) over red, green and blue, in all three: TEV has no dot product,
but its swap tables put one channel of a texture or rasterized colour in
all three (swap_tables_set), and its constant selections one channel of
a constant: three products, summed in a register. Of two constants, the dot
product is a constant. Neither can be a register (no swap reaches them): the
product is then the register times the other value where only the colour
reads it (as_product), else 1, and the program marked approximate. */

/* an operand's value per channel, when it is a constant */
static bool constant_value(const struct translation *translation, const struct operand *value,
                           float out[3]) {
    int channel;
    float v[4];

    switch (value->kind) {
    case _kind_zero:
        v[0] = v[1] = v[2] = v[3] = 0.0f;
        break;
    case _kind_one:
        v[0] = v[1] = v[2] = v[3] = 1.0f;
        break;
    case _kind_half:
        v[0] = v[1] = v[2] = v[3] = 0.5f;
        break;
    case _kind_konst: {
        uint32_t color = translation->program->tev.konst[value->index];

        v[0] = (float)(color >> 24) / 255.0f;
        v[1] = (float)((color >> 16) & 0xFF) / 255.0f;
        v[2] = (float)((color >> 8) & 0xFF) / 255.0f;
        v[3] = (float)(color & 0xFF) / 255.0f;
        break;
    }
    default:
        return false;
    }
    for (channel = 0; channel < 3; channel++) {
        float x = value->channel == _channel_alpha       ? v[3]
                  : value->channel == _channel_red_all   ? v[0]
                  : value->channel == _channel_green_all ? v[1]
                  : value->channel == _channel_blue_all  ? v[2]
                                                         : v[channel];

        out[channel] = value->invert ? 1.0f - x : x;
    }
    return true;
}

/* one channel of an operand in all three of the colour's */
static struct operand broadcast(struct operand value, int channel) {
    static const unsigned char channels[3] = {_channel_red_all, _channel_green_all,
                                              _channel_blue_all};

    /* (the same in every channel already: constants, alphas, one channel in
    all three) */
    if (value.kind == _kind_zero || value.kind == _kind_one || value.kind == _kind_half ||
        value.channel == _channel_alpha || value.channel == _channel_red_all ||
        value.channel == _channel_green_all || value.channel == _channel_blue_all)
        return value;
    value.channel = channels[channel];
    return value;
}

static bool broadcastable(const struct operand *value) {
    return value->kind != _kind_register || value->channel == _channel_alpha;
}

/* whether a dot product's two inputs (the low two bytes of `inputs`) read a
texture stage GX cannot sample, still unwritten (a dependent lookup's): the
product is then taken as 1. (A cube map sampled as a sphere map is read as
any texture.) */
static bool dot_unavailable(struct translation *translation, unsigned long inputs, int stage) {
    int which;

    (void)stage;
    for (which = 0; which < 2; which++) {
        unsigned long reg = (inputs >> (8 * which)) & 0x0f;
        int name = name_of(reg);

        if (reg >= _register_t0 && reg <= _register_t3 &&
            (translation->textures->unavailable & (1u << (reg - _register_t0))) &&
            translation->names[_portion_color][name].kind == _kind_zero) {
            approximate(translation->program, WL_XBOX_PSH_APPROX_DOT_UNSAMPLED);
            return true;
        }
    }
    return false;
}

static struct operand emit_dot(struct translation *translation, int portion, struct operand x,
                               struct operand y, bool as_product, int *temporary) {
    float a[3], b[3];
    unsigned char negative = (unsigned char)(x.negative ^ y.negative);
    struct operand result;
    unsigned terms;
    int reg, channel;

    *temporary = -1;
    x = folded(x);
    y = folded(y);
    x.negative = y.negative = 0;
    if (constant_value(translation, &x, a) && constant_value(translation, &y, b)) {
        float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        uint32_t level;

        translation->program->folded = true;
        wl_nv2a_fb(WL_NV2A_FB_PSH_DOT_FOLDED); /* (a konst: clamped to 1, 8 bits) */
        if (dot > 1.0f)
            dot = 1.0f;
        level = (uint32_t)(dot * 255.0f + 0.5f);
        result =
            operand(_kind_konst,
                    konst_slot(translation, (level << 24) | (level << 16) | (level << 8) | level),
                    _channel_natural);
        result.negative = negative;
        return result;
    }
    /* (the terms whose constant is 0 are left out: a constant of one
    channel, as a program uses to pick a channel, is one stage) */
    terms = 0;
    for (channel = 0; channel < 3; channel++) {
        bool a_constant = constant_value(translation, &x, a),
             b_constant = constant_value(translation, &y, b);

        if (!((a_constant && a[channel] == 0.0f) || (b_constant && b[channel] == 0.0f)))
            terms |= 1u << channel;
    }
    if (!terms)
        return zero;
    if ((!broadcastable(&x) || !broadcastable(&y)) && as_product && !translation->economical) {
        /* a register's colour, whose channels no TEV swap reaches, where only
        the colour reads the result: its product with the other value (a
        constant's channels summed), the colour where the dot product would
        be its grey (a luminance), not white */
        struct operand value = broadcastable(&x) ? y : x, other = broadcastable(&x) ? x : y;

        if (constant_value(translation, &other, a)) {
            float sum = a[0] + a[1] + a[2];
            uint32_t level = (uint32_t)((sum > 1.0f ? 1.0f : sum) * 255.0f + 0.5f);

            translation->program->folded = true;
            other = level >= 255 ? one
                                 : operand(_kind_konst,
                                           konst_slot(translation, (level << 24) | (level << 16) |
                                                                       (level << 8) | level),
                                           _channel_natural);
        }
        approximate(translation->program, WL_XBOX_PSH_APPROX_DOT_PRODUCT);
        reg = register_allocate(translation, portion);
        if (reg < 0)
            return one;
        emit_product(translation, portion, value, other, zero, 0, reg);
        *temporary = reg;
        result = operand(_kind_register, (unsigned char)reg, _channel_natural);
        result.negative = negative;
        return result;
    }
    if (!broadcastable(&x) || !broadcastable(&y) ||
        (translation->economical && (terms & (terms - 1)))) {
        approximate(translation->program, translation->economical ? WL_XBOX_PSH_APPROX_DOT_ECONOMICAL
                                                                  : WL_XBOX_PSH_APPROX_DOT_REGISTER);
        return one;
    }
    reg = register_allocate(translation, portion);
    if (reg < 0) {
        approximate(translation->program, WL_XBOX_PSH_APPROX_DOT_NO_REGISTER);
        return one;
    }
    result = operand(_kind_register, (unsigned char)reg, _channel_natural);
    {
        bool first = true;

        for (channel = 0; channel < 3; channel++) {
            if (!(terms & (1u << channel)))
                continue;
            emit_product(translation, portion, broadcast(x, channel), broadcast(y, channel),
                         first ? zero : result, 0, reg);
            first = false;
        }
    }
    *temporary = reg;
    result.negative = negative;
    return result;
}

/* ---------- signed dot products

A dot product whose inputs are mapped to signed values (expand, 2v - 1;
half bias, v - 1/2; and their negations: each k(v - 1/2)), of values a swap
table or a constant's selection puts one channel of in all three (the bump
map against a normalization cube map's direction, or a constant). TEV's
inputs are unsigned, but its lerp, d + (1 - c)a + cb, with its bias of -1/2
and its scale, makes each term exactly:

    (x - 1/2)(y - 1/2) = (lerp(1 - x, x, y) - 1/2) / 2
    (x - 1/2) y        = lerp(1/2, x, y) - 1/2
    (x - 1/2)(1 - y)   = lerp(x, 1/2, y) - 1/2

A channel at a time, x (and 1 - x) go to registers, then the term is read
with c = y and added to the sum so far, as d. The sum stays signed (TEV keeps
-4 to 4 unclamped, for a d) until the last term, which scales it and clamps
it to [0, 1]: a dot product below 0 is 0, as any register below 0 is here.

In the colour half, 1 - x and x are one stage's colour and alpha: two stages
a channel. Where the alpha half reads the result's blue later, the sum is
made in the alpha half instead, three stages a channel (x, 1 - x, the term),
and the colour reads it as that register's alpha. */

/* a signed mapping as k(v - 1/2) */
static bool mapping_signed(unsigned mapping, int *k) {
    switch (mapping) {
    case 0x40:
        *k = 2;
        return true;
    case 0x60:
        *k = -2;
        return true;
    case 0x80:
        *k = 1;
        return true;
    case 0xa0:
        *k = -1;
        return true;
    default:
        return false;
    }
}

/* a value in [0, 1] under a combiner input's mapping, as NV2A's (signed) */
static float mapped_value(float v, unsigned mapping) {
    switch (mapping) {
    case 0x20:
        return 1.0f - v;
    case 0x40:
        return 2.0f * v - 1.0f;
    case 0x60:
        return 1.0f - 2.0f * v;
    case 0x80:
        return v - 0.5f;
    case 0xa0:
        return 0.5f - v;
    case 0xe0:
        return -v;
    default:
        return v;
    }
}

/* a colour-half operand (one channel in all three, or a value the same in
every channel) as the alpha half reads it */
static struct operand alpha_form(struct operand value) {
    if (value.kind == _kind_register || value.channel == _channel_alpha)
        value.channel = _channel_natural;
    return value;
}

/* whether one TEV stage can read what these halves read */
static bool stage_fits(const struct operation *color, const struct operation *alpha) {
    WlTevNeeds color_resources, alpha_resources;
    int index;

    wl_tev_needs_clear(&color_resources);
    wl_tev_needs_clear(&alpha_resources);
    for (index = 0; index < 4; index++) {
        if ((color && !resources_add(&color_resources, &color->in[index], _portion_color)) ||
            (alpha && !resources_add(&alpha_resources, &alpha->in[index], _portion_alpha)))
            return false;
    }
    return wl_tev_needs_merge(&color_resources, &alpha_resources);
}

static bool stage_append(struct translation *translation, const struct operation *color,
                         const struct operation *alpha);

enum { MAXIMUM_SIGNED_DOT_STAGES = 9 };

/* a signed dot product's TEV stages, for x and y in this order (x signed),
of the terms (channels) not 0: false when a stage cannot read what it must */
static bool signed_dot_stages(struct operand x, struct operand y, bool both_signed, int sign,
                              bool invert_y, int scale, bool in_alpha, bool raw, unsigned terms, int sum,
                              int low, int high, struct operation *color, struct operation *alpha,
                              bool *has_color, bool *has_alpha, int *count) {
    static const unsigned char scales[] = {WL_TEV_DIVIDE_2, WL_TEV_SCALE_1, WL_TEV_SCALE_2, 0,
                                           WL_TEV_SCALE_4};
    int channel, made_terms = 0;
    bool first_term = true;

    *count = 0;
    for (channel = 0; channel < 3; channel++) {
        struct operand bx = broadcast(x, channel), by = broadcast(y, channel);
        struct operation *term;
        struct operand a, b;
        int first = *count;

        if (!(terms & (1u << channel)))
            continue;
        /* x, and 1 - x: (1 - c) * 1 */
        if (!in_alpha) {
            color[*count] = operation_new(both_signed ? low : high);
            if (both_signed) {
                color[*count].in[0] = one;
                color[*count].in[2] = bx;
                alpha[*count] = operation_new(high);
                alpha[*count].in[3] = alpha_form(bx);
            } else {
                color[*count].in[3] = bx;
            }
            has_color[*count] = true;
            has_alpha[*count] = both_signed;
            ++*count;
        } else {
            alpha[*count] = operation_new(high);
            alpha[*count].in[3] = alpha_form(bx);
            has_color[*count] = false;
            has_alpha[*count] = true;
            ++*count;
            if (both_signed) {
                alpha[*count] = operation_new(low);
                alpha[*count].in[0] = one;
                alpha[*count].in[2] = alpha_form(bx);
                has_color[*count] = false;
                has_alpha[*count] = true;
                ++*count;
            }
        }
        /* the term, added to the sum so far */
        term = in_alpha ? &alpha[*count] : &color[*count];
        *term = operation_new(sum);
        if (both_signed) {
            struct operand x_low = operand(_kind_register, (unsigned char)low, _channel_natural);
            struct operand x_high = operand(_kind_register, (unsigned char)high,
                                            in_alpha ? _channel_natural : _channel_alpha);

            /* (a negative product: lerp(x, 1 - x, y), its negation; every other
            term subtracted, 1/2 - lerp(1 - x, x, y): TEV's 1/2 is 128/255, so a
            term's -1/2 is half a step low and the subtracted one's +1/2 half a
            step high, which cancel where they alternate, not adding up to n / 2
            steps under the scale) */
            a = sign > 0 ? x_low : x_high;
            b = sign > 0 ? x_high : x_low;
            term->bias = WL_TEV_BIAS_SUBHALF;
            if (!g_dot_bias_old && (made_terms & 1)) {
                struct operand swap = a;

                a = b;
                b = swap;
                term->subtract = 1;
                term->bias = WL_TEV_BIAS_ADDHALF;
            }
        } else {
            struct operand x_high = operand(_kind_register, (unsigned char)high, _channel_natural);

            a = invert_y ? x_high : operand(_kind_half, 0, 0);
            b = invert_y ? operand(_kind_half, 0, 0) : x_high;
            /* (a negative product subtracted: d - lerp + 1/2) */
            term->subtract = (unsigned char)(sign < 0);
            term->bias = sign < 0 ? WL_TEV_BIAS_ADDHALF : WL_TEV_BIAS_SUBHALF;
        }
        term->in[0] = a;
        term->in[1] = b;
        term->in[2] = in_alpha ? alpha_form(by) : by;
        term->in[3] =
            first_term ? zero : operand(_kind_register, (unsigned char)sum, _channel_natural);
        first_term = false;
        made_terms++;
        /* (the last term scales the sum and clamps it, or (raw) leaves it
        whole, -3..3 in TEV's signed register) */
        if (terms >> (channel + 1)) {
            term->unclamped = 1;
        } else {
            term->scale = scales[scale];
            term->unclamped = (unsigned char)raw;
        }
        has_color[*count] = !in_alpha;
        has_alpha[*count] = in_alpha;
        ++*count;
        for (; first < *count; first++) {
            if (!stage_fits(has_color[first] ? &color[first] : NULL,
                            has_alpha[first] ? &alpha[first] : NULL))
                return false;
        }
    }
    return true;
}

/* dot(x, y) under their mappings (one of them signed), x and y read through
a swap or a selection: into a register of its own (*temporary), the
colour's, or (in_alpha) the alpha's, read by the colour as its alpha. false
when it cannot be made so (nothing made) */
static bool emit_signed_dot_raw(struct translation *translation, struct operand x, unsigned x_mapping,
                                struct operand y, unsigned y_mapping, bool in_alpha, bool raw,
                                struct operand *result, int *temporary);

static bool emit_signed_dot(struct translation *translation, struct operand x, unsigned x_mapping,
                            struct operand y, unsigned y_mapping, bool in_alpha,
                            struct operand *result, int *temporary) {
    return emit_signed_dot_raw(translation, x, x_mapping, y, y_mapping, in_alpha, false, result, temporary);
}

/* the same, or (raw) its sum left whole in its register, unclamped (two
constants: false) */
static bool emit_signed_dot_raw(struct translation *translation, struct operand x, unsigned x_mapping,
                                struct operand y, unsigned y_mapping, bool in_alpha, bool raw,
                                struct operand *result, int *temporary) {
    struct operation color[MAXIMUM_SIGNED_DOT_STAGES], alpha[MAXIMUM_SIGNED_DOT_STAGES];
    bool has_color[MAXIMUM_SIGNED_DOT_STAGES], has_alpha[MAXIMUM_SIGNED_DOT_STAGES];
    float a[3], b[3];
    int kx = 0, ky = 0, sign, scale, count = 0, attempt, index;
    int pool = in_alpha ? _portion_alpha : _portion_color;
    int sum, low = -1, high, low_pool = in_alpha ? _portion_alpha : _portion_color;
    int high_pool = _portion_alpha;
    bool x_signed = mapping_signed(x_mapping, &kx), y_signed = mapping_signed(y_mapping, &ky),
         both_signed;
    bool invert_y, made = false;
    bool x_constant, y_constant;
    unsigned terms = 0;
    int channel;

    *temporary = -1;
    /* (any queued operation of this combiner stage would come after the
    stages made here: there must be none) */
    if ((!x_signed && !y_signed) || translation->queue_count[_portion_color] ||
        translation->queue_count[_portion_alpha])
        return false;
    if (!x_signed) {
        struct operand swap = x;
        unsigned swap_mapping = x_mapping;

        x = y;
        y = swap;
        x_mapping = y_mapping;
        y_mapping = swap_mapping;
        kx = ky;
        y_signed = false;
    }
    both_signed = y_signed;
    /* (of two constants, a constant: 0 and 1 without a konst register) */
    x_constant = constant_value(translation, &x, a);
    y_constant = constant_value(translation, &y, b);
    if (x_constant && y_constant && raw)
        return false;
    if (x_constant && y_constant) {
        float dot = 0.0f;
        uint32_t level;

        translation->program->folded = true;
        for (channel = 0; channel < 3; channel++)
            dot += mapped_value(a[channel], x_mapping) * mapped_value(b[channel], y_mapping);
        dot = dot < 0.0f ? 0.0f : dot > 1.0f ? 1.0f : dot;
        level = (uint32_t)(dot * 255.0f + 0.5f);
        *result = level == 0     ? zero
                  : level == 255 ? one
                                 : operand(_kind_konst,
                                           konst_slot(translation, (level << 24) | (level << 16) |
                                                                       (level << 8) | level),
                                           _channel_natural);
        return true;
    }
    /* (the terms whose constant maps to 0 are left out) */
    for (channel = 0; channel < 3; channel++) {
        if (!(x_constant && mapped_value(a[channel], x_mapping) == 0.0f) &&
            !(y_constant && mapped_value(b[channel], y_mapping) == 0.0f))
            terms |= 1u << channel;
    }
    if (!terms && raw)
        return false;
    if (!terms) {
        *result = zero;
        return true;
    }
    /* the product's sign and its scale: k(x - 1/2) k'(y - 1/2) is
    kk'/2 (lerp(...) - 1/2); k(x - 1/2) y is k (lerp(...) - 1/2) */
    invert_y = !both_signed && y_mapping == 0x20;
    if (both_signed) {
        sign = kx * ky > 0 ? 1 : -1;
        scale = (kx * ky > 0 ? kx * ky : -kx * ky) / 2;
    } else {
        sign = (kx > 0 ? 1 : -1) * (y_mapping == 0xe0 ? -1 : 1);
        scale = kx > 0 ? kx : -kx;
    }
    /* (the colour half's x is 1 - x, of x in the alpha's: x for a product
    with an unsigned value) */
    if (!in_alpha && !both_signed)
        high_pool = _portion_color;
    sum = register_allocate(translation, pool);
    high = register_allocate(translation, high_pool);
    if (both_signed)
        low = register_allocate(translation, low_pool);
    if (sum >= 0 && high >= 0 && (!both_signed || low >= 0)) {
        /* (either way round, for two signed values: the one a constant
        selection reaches is better read as c) */
        for (attempt = 0; attempt < (both_signed ? 2 : 1) && !made; attempt++) {
            made =
                attempt
                    ? signed_dot_stages(y, x, both_signed, sign, invert_y, scale, in_alpha, raw, terms,
                                        sum, low, high, color, alpha, has_color, has_alpha, &count)
                    : signed_dot_stages(x, y, both_signed, sign, invert_y, scale, in_alpha, raw, terms,
                                        sum, low, high, color, alpha, has_color, has_alpha, &count);
        }
    }
    for (index = 0; made && index < count; index++) {
        if (!stage_append(translation, has_color[index] ? &color[index] : NULL,
                          has_alpha[index] ? &alpha[index] : NULL))
            break;
    }
    register_free(translation, low_pool, low);
    register_free(translation, high_pool, high);
    if (!made) {
        register_free(translation, pool, sum);
        return false;
    }
    *temporary = sum;
    *result =
        operand(_kind_register, (unsigned char)sum, in_alpha ? _channel_alpha : _channel_natural);
    return true;
}

/* ---------- combiner inputs */

/* ---------- blues for the alpha half

The alpha half of a TEV stage reads alphas, and the blue of a texture, a
rasterized colour or a constant through the swap tables and the konst
selections, but not a register's colour. A combiner's alpha portion may read
the blue of what its colour portion wrote: the products that made it are
kept, when the alpha half can read their blues, and computed again there. */

/* a colour-half operand as the alpha half reads its blue; false when it
cannot (a register's colour, which may change) */
static bool blue_operand(struct operand value, struct operand *out) {
    switch (value.kind) {
    case _kind_zero:
    case _kind_one:
    case _kind_half:
        break;
    case _kind_texture:
    case _kind_ras:
    case _kind_konst:
        if (value.channel == _channel_alpha)
            value.channel = _channel_natural;
        else if (value.channel == _channel_natural)
            value.channel = _channel_blue;
        else
            return false;
        break;
    default:
        return false;
    }
    *out = value;
    return true;
}

/* a name's colour just written as x0*y0 (+ x1*y1), mapped by flags */
static void blue_recipe_set(struct translation *translation, unsigned long reg, int count,
                            const struct operand *x, const struct operand *y, unsigned flags) {
    int name = name_of(reg), index;
    struct blue_recipe *recipe;

    if (name < 0)
        return;
    recipe = &translation->blue[name];
    recipe->valid = true;
    recipe->dot = false;
    recipe->count = count;
    recipe->flags = flags;
    for (index = 0; index < count; index++) {
        if (!blue_operand(x[index], &recipe->x[index]) ||
            !blue_operand(y[index], &recipe->y[index]))
            recipe->valid = false;
    }
}

/* a name's colour just written as a dot product (unmapped: its blue is the
dot product itself, made again in the alpha half) */
static void blue_recipe_dot(struct translation *translation, unsigned long reg, struct operand x,
                            struct operand y, unsigned flags) {
    int name = name_of(reg);
    struct blue_recipe *recipe;

    if (name < 0)
        return;
    recipe = &translation->blue[name];
    recipe->valid = !(flags & 0x38) && broadcastable(&x) && broadcastable(&y);
    recipe->dot = true;
    recipe->count = 1;
    recipe->flags = flags;
    recipe->x[0] = x;
    recipe->y[0] = y;
}

static void blue_recipe_forget(struct translation *translation, unsigned long reg) {
    int name = name_of(reg);

    if (name >= 0)
        translation->blue[name].valid = false;
}

static struct operand mapped_input(struct translation *translation, struct operand value,
                                   unsigned mapping, int portion, int *temporary);

static bool blue_read_later(const struct translation *translation, int after_stage, int name);
static int blue_form_emit(struct translation *translation, int name, bool clamp, float *lo,
                          float *hi);

/* one general combiner input, mapped: signed mappings clamped (folding:
what inputs_folding leaves to the stage that reads it) */
static struct operand combiner_input(struct translation *translation, unsigned long input,
                                     int portion, int stage, unsigned folding, int *temporary) {
    struct operand value =
        register_operand(translation, input & 0x0f, (input & 0x10) != 0, portion, stage);
    unsigned mapping = input & 0xe0;
    const struct blue_recipe *recipe = NULL;
    const struct operand *location =
        portion == _portion_alpha && !(input & 0x10) && name_of(input & 0x0f) >= 0
            ? blue_location(translation, name_of(input & 0x0f), &recipe)
            : NULL;

    *temporary = -1;
    if (location && translation->blue_form_before[name_of(input & 0x0f)]) {
        /* (the blue of a colour signed_portion made, clamped: made again here) */
        float lo, hi;
        int blue = blue_form_emit(translation, name_of(input & 0x0f), true, &lo, &hi);

        if (blue >= 0) {
            value = operand(_kind_register, (unsigned char)blue, _channel_natural);
            *temporary = blue;
        }
        location = NULL;
    }
    if (location && translation->blue_copy_before[name_of(input & 0x0f)]) {
        /* (a copy of the colour in an alpha: its blue, taken over by its last
        reader, freed after it) */
        int name = name_of(input & 0x0f), copy = translation->blue_copy_before[name] - 1;

        value = operand(_kind_register, (unsigned char)copy, _channel_natural);
        location = NULL;
        if (stage >= 0 && !translation->blue_copy_taken[name] &&
            translation->blue_copy[name] == copy + 1 &&
            !blue_read_later(translation, stage, name)) {
            translation->blue_copy[name] = 0;
            translation->blue_copy_taken[name] = true;
            *temporary = copy;
        }
    }
    /* (the blue of a name the colour half wrote to a register: made again
    from its products, or its alpha in its place) */
    if (location &&
        ((location->kind == _kind_register && location->channel != _channel_alpha) ||
         translation->elided_before[name_of(input & 0x0f)]) &&
        (folding & _fold_product) && recipe->valid && !recipe->dot && recipe->count == 1 &&
        !(recipe->flags & 0x38) && !recipe->x[0].negative && !recipe->y[0].negative &&
        !recipe->x[0].mapping && !recipe->y[0].mapping && translation->product_count < 4) {
        /* (one product, times 1 where it is read: made again in that stage,
        no register of its own) */
        unsigned slot = translation->product_count++;

        translation->products[slot].x = recipe->x[0];
        translation->products[slot].y = recipe->y[0];
        value = operand(_kind_product, (unsigned char)slot, _channel_natural);
    } else if (location &&
               ((location->kind == _kind_register && location->channel != _channel_alpha) ||
                translation->elided_before[name_of(input & 0x0f)])) {
        int blue =
            recipe->valid && !recipe->dot ? register_allocate(translation, _portion_alpha) : -1;

        if (recipe->valid && recipe->dot) {
            value = emit_dot(translation, _portion_alpha, recipe->x[0], recipe->y[0], false,
                             temporary);
            /* (a negated dot product of values not below 0: the colour wrote
            it clamped, 0) */
            if (value.negative) {
                register_free(translation, _portion_alpha, *temporary);
                *temporary = -1;
                value = zero;
            }
        } else if (blue >= 0) {
            emit_product(translation, _portion_alpha, recipe->x[0], recipe->y[0], zero,
                         recipe->count == 1 ? recipe->flags : 0, blue);
            if (recipe->count == 2)
                emit_product(translation, _portion_alpha, recipe->x[1], recipe->y[1],
                             operand(_kind_register, (unsigned char)blue, _channel_natural),
                             recipe->flags, blue);
            value = operand(_kind_register, (unsigned char)blue, _channel_natural);
            *temporary = blue;
        } else {
            approximate(translation->program, WL_XBOX_PSH_APPROX_BLUE_AS_ALPHA);
        }
    }
    switch (mapping) {
    case 0x00:
    case 0xc0:
        return value;
    case 0x20:
        value.invert = 1;
        return folded(value);
    case 0xe0:
        /* signed negation: -x, which a sum takes as a subtraction */
        if (value.kind == _kind_zero)
            return zero;
        value.negative = 1;
        return value;
    default:
        break;
    }
    /* the mappings computed into a register of their own, clamped to [0, 1]
    as TEV's registers are: expand 2x - 1, half bias x - 0.5, expand
    negate 1 - 2x, half bias negate 0.5 - x */
    if (value.kind == _kind_zero)
        return mapping == 0x40 || mapping == 0x80 ? zero
               : mapping == 0x60                  ? one
                                                  : operand(_kind_half, 0, 0);
    if (value.kind == _kind_one)
        return mapping == 0x40 ? one : mapping == 0x80 ? operand(_kind_half, 0, 0) : zero;
    if (value.kind == _kind_half)
        return zero;
    if ((folding & _fold_mapping) && (mapping == 0x60 || mapping == 0xa0)) {
        /* (left to the stage that reads it, emit_negated_product; a blue
        made again stays in its register until then) */
        value.mapping = (unsigned char)mapping;
        return value;
    }
    if (*temporary >= 0) {
        /* (a blue made again, now read by the mapping's own stage: its
        register free after it) */
        int blue = *temporary;
        struct operand mapped;

        *temporary = -1;
        mapped = mapped_input(translation, value, mapping, portion, temporary);
        register_free(translation, portion, blue);
        return mapped;
    }
    return mapped_input(translation, value, mapping, portion, temporary);
}

/* the mappings computed into a register of their own (combiner_input) */
static struct operand mapped_input(struct translation *translation, struct operand value,
                                   unsigned mapping, int portion, int *temporary) {
    struct operation operation;
    int reg;

    reg = translation->economical && (mapping == 0x60 || mapping == 0xa0)
              ? -1
              : register_allocate(translation, portion);
    if (reg < 0 && (mapping == 0x60 || mapping == 0xa0)) {
        /* (no register: expand negate as an inversion, half bias negate as
        0, as they were before they had one) */
        approximate(translation->program, WL_XBOX_PSH_APPROX_NEGATED);
        if (mapping == 0xa0)
            return zero;
        value.invert = 1;
        return folded(value);
    }
    if (reg < 0) {
        fail(translation, "no free register");
        return zero;
    }
    operation = operation_new(reg);
    if (mapping == 0x40 && !g_signed_old && !value.invert) {
        /* (2x - 1 as x - (1 - x): TEV's d - (1 - c) a, no 128/255 for 1/2) */
        operation.in[3] = value;
        operation.in[0] = one;
        operation.in[2] = value;
        operation.subtract = 1;
    } else if (mapping == 0x40 || mapping == 0x80) {
        /* (x - 0.5), times 2 for the expansion */
        operation.in[3] = value;
        operation.bias = WL_TEV_BIAS_SUBHALF;
        operation.scale = mapping == 0x40 ? WL_TEV_SCALE_2 : WL_TEV_SCALE_1;
    } else {
        /* (0.5 - x), times 2 for the expansion: TEV's subtraction, d - a */
        operation.in[3] = operand(_kind_half, 0, 0);
        operation.in[0] = value;
        operation.subtract = 1;
        operation.scale = mapping == 0x60 ? WL_TEV_SCALE_2 : WL_TEV_SCALE_1;
    }
    emit(translation, portion, &operation);
    *temporary = reg;
    return operand(_kind_register, (unsigned char)reg, _channel_natural);
}

/* ---------- liveness */

/* which of a name's channels an input byte reads in a portion: its colour
(_portion_color) or its alpha; the alpha portion's blue reads the colour */
static int input_reads(unsigned long input, int portion) {
    (void)portion;
    return (input & 0x10) ? _portion_alpha : _portion_color;
}

static bool final_reads(const uint32_t *state, int name, int channel);

/* whether a name's channel (portion) is read after the combiner stage (the
later stages and the final combiner): by liveness_compute, or (negmapold)
as far as the next stages' inputs tell */
static bool name_read_later(const struct translation *translation, int after_stage, int name,
                            int channel) {
    const uint32_t *state = translation->state;
    unsigned long count = state[WL_XBOX_PSH_COMBINER_COUNT] & 0xff;
    unsigned long stage;
    int portion, shift;

    if (translation->live_known && after_stage >= 0 && after_stage < 8)
        return (translation->live_after[after_stage] >> (name * 2 + channel)) & 1u;
    if (count > 8)
        count = 8;
    for (stage = (unsigned long)(after_stage + 1); stage < count; stage++) {
        uint32_t outputs = state[WL_XBOX_PSH_RGB_OUTPUTS0 + stage];

        for (portion = 0; portion < NUMBER_OF_PORTIONS; portion++) {
            uint32_t inputs = state[(portion == _portion_alpha ? WL_XBOX_PSH_ALPHA_INPUTS0
                                                               : WL_XBOX_PSH_RGB_INPUTS0) +
                                    stage];

            for (shift = 0; shift < 32; shift += 8) {
                unsigned long input = (inputs >> shift) & 0xff;

                if (name_of(input & 0x0f) == name && input_reads(input, portion) == channel)
                    return true;
            }
            outputs = state[(portion == _portion_alpha ? WL_XBOX_PSH_ALPHA_OUTPUTS0
                                                       : WL_XBOX_PSH_RGB_OUTPUTS0) +
                            stage];
            /* (the mux reads r0's alpha) */
            if (((outputs >> 12) & 0x04) && name == _name_r0 && channel == _portion_alpha)
                return true;
        }
        /* written again by this stage, which does not read it: what it held
        is read no more (a stage reads every input before it writes) */
        outputs = state[(channel == _portion_alpha ? WL_XBOX_PSH_ALPHA_OUTPUTS0
                                                   : WL_XBOX_PSH_RGB_OUTPUTS0) +
                        stage];
        if (name_of(outputs & 0x0f) == name || name_of((outputs >> 4) & 0x0f) == name ||
            name_of((outputs >> 8) & 0x0f) == name)
            return false;
    }
    return final_reads(state, name, channel);
}

/* whether the final combiner reads a name's channel (portion); without
one, r0 is the result */
static bool final_reads(const uint32_t *state, int name, int channel) {
    uint32_t abcd = state[WL_XBOX_PSH_FINAL_INPUTS_ABCD];
    uint32_t efg = state[WL_XBOX_PSH_FINAL_INPUTS_EFG];
    int shift;

    if (!abcd && !efg)
        return name == _name_r0;
    for (shift = 0; shift < 32; shift += 8) {
        unsigned long input = (abcd >> shift) & 0xff;

        if (name_of(input & 0x0f) == name && input_reads(input, _portion_color) == channel)
            return true;
        if ((input & 0x0f) == _register_v1r0_sum && channel == _portion_color &&
            (name == _name_r0 || name == _name_v1))
            return true;
        if ((input & 0x0f) == _register_ef_product) {
            unsigned long e = (efg >> 24) & 0xff, f = (efg >> 16) & 0xff;

            if ((name_of(e & 0x0f) == name && input_reads(e, _portion_color) == channel) ||
                (name_of(f & 0x0f) == name && input_reads(f, _portion_color) == channel))
                return true;
        }
    }
    {
        unsigned long g = (efg >> 8) & 0xff;

        if (name_of(g & 0x0f) == name && input_reads(g, _portion_alpha) == channel)
            return true;
    }
    return false;
}

/* a value the same in every channel */
static bool uniform(const struct operand *value) {
    return value->kind <= _kind_half || value->channel == _channel_alpha;
}

/* whether a combiner stage's alpha portion reads a name's blue */
static bool blue_read_now(const struct translation *translation, int stage, int name) {
    uint32_t inputs = translation->state[WL_XBOX_PSH_ALPHA_INPUTS0 + stage];
    int shift;

    for (shift = 0; shift < 32; shift += 8) {
        unsigned long input = (inputs >> shift) & 0xff;

        if (name_of(input & 0x0f) == name && !(input & 0x10))
            return true;
    }
    return false;
}

/* whether a combiner stage's colour output (4 bits a name, at shift) is a
product of the name it writes, read as its colour, and alphas or 0: a
value the same in every channel where the name's was (made in the alpha
half where that was, as combiner_portion makes it) */
static bool uniform_product(const struct translation *translation, int stage, int shift, int name) {
    uint32_t inputs = translation->state[WL_XBOX_PSH_RGB_INPUTS0 + stage];
    uint32_t outputs = translation->state[WL_XBOX_PSH_RGB_OUTPUTS0 + stage];
    int which = shift == 4 ? 0 : 1, index;

    if (shift == 8 || (outputs & (which ? 0x1000u : 0x2000u)))
        return false;
    for (index = 0; index < 2; index++) {
        unsigned long input = (inputs >> (24 - 16 * which - 8 * index)) & 0xff;

        if (!(input & 0x10) && (input & 0x0f) && name_of(input & 0x0f) != name)
            return false;
        if ((input & 0xe0) != 0x00 && (input & 0xe0) != 0x20 && (input & 0xe0) != 0xc0 &&
            (input & 0xe0) != 0xe0)
            return false;
    }
    return true;
}

/* whether the alpha half reads a name's blue after a combiner stage, before
the colour half writes it again other than as a uniform_product (the alpha
portions' inputs, the final combiner's G) */
static bool blue_read_later(const struct translation *translation, int after_stage, int name) {
    const uint32_t *state = translation->state;
    unsigned long count = state[WL_XBOX_PSH_COMBINER_COUNT] & 0xff;
    uint32_t efg = state[WL_XBOX_PSH_FINAL_INPUTS_EFG];
    unsigned long stage, g;
    int shift;

    if (count > 8)
        count = 8;
    for (stage = (unsigned long)(after_stage + 1); stage < count; stage++) {
        uint32_t inputs = state[WL_XBOX_PSH_ALPHA_INPUTS0 + stage];
        uint32_t outputs = state[WL_XBOX_PSH_RGB_OUTPUTS0 + stage];

        for (shift = 0; shift < 32; shift += 8) {
            unsigned long input = (inputs >> shift) & 0xff;

            if (name_of(input & 0x0f) == name && !(input & 0x10))
                return true;
        }
        for (shift = 0; shift <= 8; shift += 4) {
            if (name_of((outputs >> shift) & 0x0f) == name &&
                !uniform_product(translation, (int)stage, shift, name))
                return false;
        }
    }
    if (!state[WL_XBOX_PSH_FINAL_INPUTS_ABCD] && !efg)
        return false;
    g = (efg >> 8) & 0xff;
    return name_of(g & 0x0f) == name && !(g & 0x10);
}

/* after a combiner stage: the registers of names nothing reads again are free */
static void names_retire(struct translation *translation, int stage) {
    int portion, name;

    /* (and the blue copies whose blue is read no more) */
    for (name = 0; name < NUMBER_OF_NAMES; name++) {
        if (translation->blue_copy[name] && !blue_read_later(translation, stage, name)) {
            register_free(translation, _portion_alpha, translation->blue_copy[name] - 1);
            translation->blue_copy[name] = 0;
        }
    }

    for (portion = 0; portion < NUMBER_OF_PORTIONS; portion++) {
        for (name = 0; name < NUMBER_OF_NAMES; name++) {
            struct operand *location = &translation->names[portion][name];

            if (location->kind == _kind_register &&
                !name_read_later(translation, stage, name, portion)) {
                register_free(translation, location_pool(portion, location), location->index);
                *location = zero;
            }
        }
    }
}

/* an operand left to the stage that reads it (inputs_folding) */
static bool special(const struct operand *value) {
    return value->mapping || value->kind == _kind_product;
}

/* whether a product of operands left to its stage can be made there with an
output's mapping */
static bool special_composes(const struct operand *x, const struct operand *y, unsigned output) {
    int scale = x->mapping == 0x60 || y->mapping == 0x60 ? 2 : 1;

    return negated_mapping_composes(scale, output);
}

/* a product that is one of its operands as it is (or 0): no stage */
static bool product_operand(struct operand x, struct operand y, struct operand *result) {
    x = folded(x);
    y = folded(y);
    if (x.kind == _kind_zero || y.kind == _kind_zero) {
        *result = zero;
        return true;
    }
    /* (a mapping or a product left to the stage: that stage is made) */
    if (x.negative || y.negative || special(&x) || special(&y))
        return false;
    if (x.kind == _kind_one && !y.invert) {
        *result = y;
        return true;
    }
    if (y.kind == _kind_one && !x.invert) {
        *result = x;
        return true;
    }
    return false;
}

/* whether an operand, read in a portion, reads a register of a portion's
pool (the colour half reads the alpha pool through an alpha channel) */
/* A*B + C*D as x/2 + y/2: one of each pair a half, the others plain (not
inverted or negative) */
static bool half_pair(const struct operand *inputs, struct operand *x, struct operand *y) {
    int first, second;

    for (first = 0; first < 2; first++) {
        for (second = 2; second < 4; second++) {
            const struct operand *a = &inputs[first], *c = &inputs[second];
            const struct operand *b = &inputs[1 - first], *d = &inputs[5 - second];

            if (a->kind == _kind_half && !a->invert && !a->negative && c->kind == _kind_half &&
                !c->invert && !c->negative && !b->invert && !b->negative && !d->invert &&
                !d->negative) {
                *x = *b;
                *y = *d;
                return true;
            }
        }
    }
    return false;
}

/* A*B + C*D as (1 - x) p + x q: one of each pair x, inverted in one of them
only, the others plain (not inverted or negative) */
static bool lerp_pair(const struct operand *inputs, struct operand *p, struct operand *q,
                      struct operand *x) {
    int first, second;

    for (first = 0; first < 2; first++) {
        for (second = 2; second < 4; second++) {
            struct operand a = inputs[first], c = inputs[second];
            const struct operand *b = &inputs[1 - first], *d = &inputs[5 - second];

            if (a.negative || c.negative || b->invert || b->negative || d->invert || d->negative ||
                a.invert == c.invert || a.kind < _kind_register)
                continue;
            a.invert = c.invert = 0;
            if (memcmp(&a, &c, sizeof(a)))
                continue;
            *x = a;
            *p = inputs[first].invert ? *b : *d;
            *q = inputs[first].invert ? *d : *b;
            return true;
        }
    }
    return false;
}

static bool operand_reads(const struct operand *value, int reading_portion, int reg, int pool) {
    int read_pool = reading_portion == _portion_color && value->channel != _channel_alpha
                        ? _portion_color
                        : _portion_alpha;

    return value->kind == _kind_register && value->index == reg && read_pool == pool;
}

/* the register a combiner output's name goes to: where it was, when nothing
after reads that (later: the operands still to be used in this portion; the
colour portion's reads of an alpha written over come first, queues_flush),
else a free one */
static bool aliasable(const struct operand *value, int portion) {
    /* (a register's alpha, for the colour, the same in every channel: held
    in the alpha's pool, location_pool) */
    return value->kind != _kind_register || portion == _portion_alpha ||
           value->channel == _channel_natural || value->channel == _channel_alpha;
}

/* a name now standing for an operand (a register's shared) */
static void name_alias(struct translation *translation, int portion, unsigned long reg,
                       struct operand value) {
    struct operand *location = &translation->names[portion][name_of(reg)];

    if (location->kind == _kind_register)
        translation->released[location_pool(portion, location)][location->index]++;
    if (value.kind == _kind_register)
        wl_tev_pool_retain(&translation->pools[location_pool(portion, &value)], value.index);
    *location = value;
}

static bool register_available(const struct translation *translation, int portion) {
    int reg;

    for (reg = 0; reg < 4; reg++) {
        if (wl_tev_pool_free(&translation->pools[portion], (uint8_t)reg) &&
            !translation->released[portion][reg])
            return true;
    }
    return false;
}

/* whether a name can be written over its own register */
static bool in_place(const struct translation *translation, int portion, unsigned long reg,
                     const struct operand *later, int later_count) {
    int name = name_of(reg);
    const struct operand *location;
    int index;

    if (name < 0)
        return false;
    location = &translation->names[portion][name];
    if (location->kind != _kind_register || location_pool(portion, location) != portion ||
        translation->pools[portion].holders[location->index] != 1)
        return false;
    for (index = 0; index < later_count; index++) {
        if (operand_reads(&later[index], portion, location->index, portion))
            return false;
    }
    return true;
}

static int output_register(struct translation *translation, int portion, unsigned long reg,
                           const struct operand *later, int later_count) {
    int name = name_of(reg);
    int dest;
    struct operand *location;

    if (name < 0)
        return -1;
    location = &translation->names[portion][name];
    if (in_place(translation, portion, reg, later, later_count))
        return location->index;
    dest = register_allocate(translation, portion);
    if (dest < 0) {
        /* (none free: the register of a name read no more after this
        stage, when nothing still to come here reads it) */
        int other;

        for (other = 0; other < NUMBER_OF_NAMES && dest < 0; other++) {
            struct operand *victim = &translation->names[portion][other];

            if (other != name && victim->kind == _kind_register &&
                location_pool(portion, victim) == portion &&
                !name_read_later(translation, translation->stage, other, portion) &&
                in_place(translation, portion, (unsigned long)register_of_name(other), later,
                         later_count)) {
                /* (the victim's hold on it passes to the name) */
                dest = victim->index;
                *victim = zero;
                if (location->kind == _kind_register)
                    translation->released[location_pool(portion, location)][location->index]++;
                *location = operand(_kind_register, (unsigned char)dest, _channel_natural);
                return dest;
            }
        }
        fail(translation, "no free register");
        return -1;
    }
    if (location->kind == _kind_register)
        translation->released[location_pool(portion, location)][location->index]++;
    *location = operand(_kind_register, (unsigned char)dest, _channel_natural);
    return dest;
}

/* an input byte that is 0 whatever the registers hold: the zero register, or
a combiner stage's constant 0 in every channel the portion reads of it, under
a mapping that keeps 0 (identity, signed identity, signed negation) */
static bool input_constant_zero(const uint32_t *state, unsigned input, int portion, int stage) {
    unsigned mapping = input & 0xe0, reg = input & 0x0f;
    uint32_t count = state[WL_XBOX_PSH_COMBINER_COUNT], color;
    bool unique;

    if (mapping != 0x00 && mapping != 0xc0 && mapping != 0xe0)
        return false;
    if (reg == _register_zero)
        return true;
    if (reg != _register_c0 && reg != _register_c1)
        return false;
    unique = reg == _register_c0 ? (count & 0x1000) != 0 : (count & 0x10000) != 0;
    color = state[(reg == _register_c0 ? WL_XBOX_PSH_CONSTANT0_0 : WL_XBOX_PSH_CONSTANT1_0) +
                  (unique ? stage : 0)];
    if (input & 0x10)
        return (color >> 24) == 0;
    return (portion == _portion_alpha ? color & 0xff : color & 0xffffff) == 0;
}

/* (prune) a product of the colour half that is a constant colour, as it is,
times r0's or r1's alpha: a scalar a chain of stages made, tinted */
static bool product_pruned(const uint32_t *state, uint32_t inputs, unsigned flags, int pair,
                           int portion) {
    unsigned x = (unsigned)(inputs >> (24 - 16 * pair)) & 0xff,
             y = (unsigned)(inputs >> (16 - 16 * pair)) & 0xff;
    int k;

    (void)state;
    if (portion != _portion_color || (flags & (pair ? 0x01u : 0x02u)))
        return false;
    for (k = 0; k < 2; k++) {
        unsigned constant = k ? y : x, scalar = k ? x : y;

        if ((constant == _register_c0 || constant == _register_c1) &&
            ((scalar & 0x0f) == _register_r0 || (scalar & 0x0f) == _register_r1) &&
            (scalar & 0x10) && ((scalar & 0xe0) == 0x00 || (scalar & 0xe0) == 0xc0))
            return true;
    }
    return false;
}

/* What each combiner stage leaves that is read after it (translation->
live_after, name_read_later), worked back from the final combiner: a stage's
output is read when what it writes is, its products' inputs then read but for
a product with an input 0 (the product 0 whatever the other holds), and r0's
alpha read by a mux whose sum is. A write nothing reads, or that only such
writes read, is not made (combiner_portion), and the registers, mappings and
stages it would take are the rest's: a long program (Halo's models' diffuse,
self-illumination and specular one, whose specular chain is dead with its
colour 0) then fits GX's 16 stages exactly, its negated mappings and signed
dot product made rather than approximated. A colour's blue written to an
alpha (flags 0x80, 0x40) counts the output read when either is, and kills
nothing. */
static void liveness_compute(struct translation *translation) {
    const uint32_t *state = translation->state;
    unsigned long count = state[WL_XBOX_PSH_COMBINER_COUNT] & 0xff;
    uint32_t live = 0;
    int stage, portion, name, index;

    if (count > 8)
        count = 8;
    for (name = 0; name < NUMBER_OF_NAMES; name++) {
        for (portion = 0; portion < NUMBER_OF_PORTIONS; portion++) {
            if (final_reads(state, name, portion))
                live |= 1u << (name * 2 + portion);
        }
    }
    for (stage = 7; stage >= 0; stage--) {
        uint32_t reads = 0, kills = 0;

        translation->live_after[stage] = live;
        if ((unsigned long)stage >= count)
            continue;
        for (portion = 0; portion < NUMBER_OF_PORTIONS; portion++) {
            uint32_t inputs = state[(portion == _portion_alpha ? WL_XBOX_PSH_ALPHA_INPUTS0
                                                               : WL_XBOX_PSH_RGB_INPUTS0) +
                                    stage];
            uint32_t outputs = state[(portion == _portion_alpha ? WL_XBOX_PSH_ALPHA_OUTPUTS0
                                                                : WL_XBOX_PSH_RGB_OUTPUTS0) +
                                     stage];
            unsigned flags = (unsigned)(outputs >> 12), bytes[4];
            bool used[3];

            for (index = 0; index < 3; index++) {
                /* (cd, ab, sum) */
                int written = name_of((outputs >> (4 * index)) & 0x0f);
                bool blue = portion == _portion_color &&
                            ((index == 0 && (flags & 0x40)) || (index == 1 && (flags & 0x80)));

                used[index] = written >= 0 &&
                              (((live >> (written * 2 + portion)) & 1u) ||
                               (blue && ((live >> (written * 2 + _portion_alpha)) & 1u)));
                if (written >= 0)
                    kills |= 1u << (written * 2 + portion);
            }
            for (index = 0; index < 4; index++)
                bytes[index] = (unsigned)(inputs >> (24 - 8 * index)) & 0xff;
            for (index = 0; index < 2; index++) {
                /* (index 0: A*B, read by ab and the sum; 1: C*D, by cd and the sum) */
                unsigned x = bytes[2 * index], y = bytes[2 * index + 1];
                int k;

                if (!used[index ? 0 : 1] && !used[2])
                    continue;
                if (input_constant_zero(state, x, portion, stage) || input_constant_zero(state, y, portion, stage))
                    continue;
                if (translation->prune && product_pruned(state, inputs, flags, index, portion))
                    continue;
                for (k = 0; k < 2; k++) {
                    unsigned input = k ? y : x;
                    int read = name_of(input & 0x0f);

                    if (read >= 0)
                        reads |= 1u << (read * 2 + input_reads(input, portion));
                }
            }
            if (used[2] && (flags & 0x04))
                reads |= 1u << (_name_r0 * 2 + _portion_alpha);
        }
        live = (live & ~kills) | reads;
    }
    translation->live_known = true;
}

/* an input byte that is 1 whatever the registers hold (0, inverted or expand
negated) */
static bool input_one(unsigned input) {
    return (input & 0x0f) == 0 && ((input & 0xe0) == 0x20 || (input & 0xe0) == 0x60);
}

/* an input byte under a negated mapping (half bias negate, expand negate) of
a value that may change */
static bool input_negated(unsigned input) {
    return (input & 0x0f) != 0 && ((input & 0xe0) == 0xa0 || (input & 0xe0) == 0x60);
}

/* What each of a combiner portion's inputs may leave to the stage that reads
it, by the bytes alone (folding[4], combiner_input):

- _fold_mapping: a negated mapping, made in the stage of its product
  (emit_negated_product), which must then write that product alone, d 0: so
  not in a dot product, its other factor neither negated nor mapped likewise,
  the output's mapping one that stage can take; in a sum (not a mux) of two
  products, only one of them so made, computed first (the other added to it).
- _fold_product: in the alpha portion, the blue of a name the colour half
  made as a product, times 1: that product made again in the stage that
  reads it (a sum's two products may both be: the first goes to a register).

Neither needs a register of its own; an input left out is mapped as before. */
static void inputs_folding(uint32_t inputs, unsigned flags, int portion, unsigned long ab_name,
                           unsigned long cd_name, unsigned long sum_name, unsigned char folding[4]) {
    unsigned bytes[4], output = flags & 0x38;
    bool sum = name_of(sum_name) >= 0, mux = sum && (flags & 0x04);
    bool same;
    int index;

    for (index = 0; index < 4; index++) {
        bytes[index] = (unsigned)(inputs >> (24 - 8 * index)) & 0xff;
        folding[index] = 0;
    }
    same = bytes[0] == bytes[2] && bytes[1] == bytes[3];
    for (index = 0; index < 4; index++) {
        int pair = index / 2, scale = (bytes[index] & 0xe0) == 0x60 ? 2 : 1;
        unsigned partner = bytes[index ^ 1];

        if (portion == _portion_color && (flags & (pair ? 0x01u : 0x02u)))
            continue;
        if (!input_negated(bytes[index]) || input_negated(partner) || (partner & 0xe0) == 0xe0)
            continue;
        if (name_of(pair ? cd_name : ab_name) >= 0 && !negated_mapping_composes(scale, output))
            continue;
        if (sum && mux && same && !negated_mapping_composes(scale, output))
            continue;
        /* (A*B + A*B is A*B made once, its output's scale doubled: for the
        mappings combiner_portion doubles) */
        if (sum && !mux && same &&
            !(output == 0x00 || (output == 0x10 && scale == 1) || output == 0x30))
            continue;
        folding[index] |= _fold_mapping;
    }
    /* (in a sum of two products, one of them made with its mapping: the first) */
    if (sum && !mux && !same && (folding[0] | folding[1]) & _fold_mapping) {
        folding[2] &= (unsigned char)~_fold_mapping;
        folding[3] &= (unsigned char)~_fold_mapping;
    }
    for (index = 0; portion == _portion_alpha && index < 4; index++) {
        unsigned input = bytes[index], mapping = input & 0xe0;

        if (!(input & 0x10) && name_of(input & 0x0f) >= 0 && input_one(bytes[index ^ 1]) &&
            (mapping == 0x00 || mapping == 0xc0 || (folding[index] & _fold_mapping)))
            folding[index] |= _fold_product;
    }
}

/* whether a name's colour is read after a combiner stage as a colour (by a
colour portion or the final combiner's colour), not only as the alpha
half's blue */
static bool color_read_later(const struct translation *translation, int after_stage, int name) {
    const uint32_t *state = translation->state;
    unsigned long count = state[WL_XBOX_PSH_COMBINER_COUNT] & 0xff;
    uint32_t abcd = state[WL_XBOX_PSH_FINAL_INPUTS_ABCD];
    uint32_t efg = state[WL_XBOX_PSH_FINAL_INPUTS_EFG];
    unsigned long stage;
    int shift;

    if (count > 8)
        count = 8;
    for (stage = (unsigned long)(after_stage + 1); stage < count; stage++) {
        uint32_t inputs = state[WL_XBOX_PSH_RGB_INPUTS0 + stage];
        uint32_t outputs = state[WL_XBOX_PSH_RGB_OUTPUTS0 + stage];
        int sum = name_of((outputs >> 8) & 0x0f);
        bool sum_live =
            sum >= 0 && name_read_later(translation, (int)stage, sum, _portion_color);

        for (shift = 0; shift < 32; shift += 8) {
            unsigned long input = (inputs >> shift) & 0xff;
            /* (a pair whose product nothing reads, its own output's or the
            sum's, does not read it) */
            int own = name_of((outputs >> (shift >= 16 ? 4 : 0)) & 0x0f);

            if (name_of(input & 0x0f) == name && !(input & 0x10) &&
                (sum_live ||
                 (own >= 0 && name_read_later(translation, (int)stage, own, _portion_color))))
                return true;
        }
        if (name_of(outputs & 0x0f) == name || name_of((outputs >> 4) & 0x0f) == name ||
            name_of((outputs >> 8) & 0x0f) == name)
            return false;
    }
    if (!abcd && !efg)
        return name == _name_r0;
    for (shift = 0; shift < 32; shift += 8) {
        unsigned long input = (abcd >> shift) & 0xff;

        if (name_of(input & 0x0f) == name && !(input & 0x10))
            return true;
        if ((input & 0x0f) == _register_v1r0_sum && (name == _name_r0 || name == _name_v1))
            return true;
        if ((input & 0x0f) == _register_ef_product) {
            unsigned long e = (efg >> 24) & 0xff, f = (efg >> 16) & 0xff;

            if ((name_of(e & 0x0f) == name && !(e & 0x10)) ||
                (name_of(f & 0x0f) == name && !(f & 0x10)))
                return true;
        }
    }
    return false;
}

/* which product of a sum A*B + C*D is made first (0 or 2), as
combiner_portion makes it: a negative product second, one with a mapping
first (made alone); -1 when both have a mapping or are negative */
static int sum_first(const struct operand *inputs) {
    bool ab_negative = (inputs[0].negative ^ inputs[1].negative) && inputs[0].kind != _kind_zero &&
                       inputs[1].kind != _kind_zero;
    bool cd_negative = (inputs[2].negative ^ inputs[3].negative) && inputs[2].kind != _kind_zero &&
                       inputs[3].kind != _kind_zero;
    bool ab_mapped = inputs[0].mapping || inputs[1].mapping;
    bool cd_mapped = inputs[2].mapping || inputs[3].mapping;

    if ((ab_negative && cd_negative) || (ab_mapped && cd_mapped))
        return -1;
    return ab_negative || cd_mapped ? 2 : 0;
}

/* a register for one of a mux's products (inputs `first` and `first` + 1)
when none is free: an input's own register (a temporary) that nothing after
it reads, not the other product, the chooser nor what follows (TEV reads a
stage's inputs before it writes); -1 if none. It passes from the input to
the product */
static int mux_product_register(int portion,
                                const struct operand *inputs, int first, int *temporaries,
                                const struct operand *chooser, const struct operand *later,
                                int later_count) {
    int index, other;

    for (index = first; index < first + 2; index++) {
        int reg = temporaries[index];
        bool read = reg < 0 || operand_reads(chooser, portion, reg, portion);

        for (other = 0; other < 4 && !read; other++)
            read = (other / 2 != first / 2 && operand_reads(&inputs[other], portion, reg, portion)) ||
                   (other == (index ^ 1) && temporaries[other] == reg);
        for (other = 0; other < later_count && !read; other++)
            read = operand_reads(&later[other], portion, reg, portion);
        if (!read) {
            temporaries[index] = -1;
            return reg;
        }
    }
    return -1;
}

/* whether the alpha half reads the blue of a dot product's output (its own
name or the sum's) after its stage */
static bool dot_blue_read(const struct translation *translation, int stage, unsigned long own,
                          unsigned long sum) {
    int index;

    for (index = 0; index < 2; index++) {
        int name = name_of(index ? sum : own);

        if (name >= 0 && blue_read_later(translation, stage, name))
            return true;
    }
    return false;
}

/* what the mux chooses when r0's alpha is a constant: 1 CD (its top bit set,
or with msb false its low bit), 0 AB; -1 when it is not a constant */
static int mux_constant(const struct translation *translation, bool msb) {
    struct operand chooser = folded(translation->names[_portion_alpha][_name_r0]);
    unsigned value;

    switch (chooser.kind) {
    case _kind_zero:
        value = 0;
        break;
    case _kind_one:
        value = 255;
        break;
    case _kind_half:
        value = 128;
        break;
    case _kind_konst: {
        uint32_t color = translation->program->tev.konst[chooser.index];

        value = chooser.channel == _channel_blue ? (color >> 8) & 0xFF : color & 0xFF;
        break;
    }
    default:
        return -1;
    }
    if (chooser.invert)
        value = 255 - value;
    return msb ? value >= 128 : (int)(value & 1);
}

static void queues_flush(struct translation *translation);

/* ---------- signed values

NV2A's registers are signed, -1 to 1: its input mappings make signed values
of them (expand, half bias, signed identity and negate), its products and
sums are signed, and each output is clamped to -1..1 (XDK 3911 "PSRGBInputs
and PSAlphaInputs", "PSRGBOutputs and PSAlphaOutputs"). TEV's registers are
signed too, 10 bits and a sign (-1024 to 1023, about -4 to 4), and each stage
chooses whether its result is clamped to 0..255 (GX.pdf 9.5 p94-95); but its
a, b and c are a register's low 8 bits, d alone its whole value (GX.pdf 9.6
p96, 9.7 p97). So a portion whose values go below 0 where that shows
(portion_needs_signed) is made here as a sum of terms, each a TEV product of
two 8-bit values (a lerp) times a power of two, added up in one register
through d, unclamped, the powers made by the stages' scales (Horner's rule),
and clamped only where the NV2A's value is (a write no later stage reads
signed: 0..1, which is what every unsigned read of it takes). A register
holding a value below 0 or above 1 (raw) is read whole through d, or as
clamp(x) and clamp(x + 1), x being clamp(x) + clamp(x + 1) - 1: the NV2A's
clamp to -1..1 too. */

#define SIGNED_PARTS 3
#define SIGNED_TERMS 32
#define SIGNED_ITEMS 64
/* (the largest a TEV register holds between stages, in 1/255: 1023) */
#define SIGNED_LIMIT 4.0f

/* placeholders in a signed value for a raw register's clamp(x) and clamp(x + 1)
(index: the register, channel: as it is read), made once read */
enum { _kind_clamped = 16, _kind_raised = 17 };

/* a value: the sum of parts (coefficient / 64 times an 8-bit operand) and a
constant, or (has_d) a raw register's whole value through d */
struct signed_value {
    struct {
        /* (u * v: v is 1 but for a blue made again from its products) */
        struct operand u, v;
        int c64;
    } parts[SIGNED_PARTS];
    int count, c64;
    bool has_d;
    struct operand d;
    float lo, hi;
};

/* a sum of terms (coefficient / 64 times x * y), a constant, and maybe a raw
register through d (times d64 / 64, a power of two), with that register as
parts for where it cannot be d */
struct signed_form {
    struct {
        struct operand x, y;
        int c64;
    } terms[SIGNED_TERMS];
    int count, c64;
    bool has_d, overflow;
    struct operand d;
    int d64;
    float d_lo, d_hi;
    struct signed_value d_value;
};

/* (the colours' forms, translation->blue_form: [0] as made, [1] as the
combiner stage began) */
static struct signed_form g_blue_forms[2][NUMBER_OF_NAMES];

/* [1] kept by copy on write: a name's form as the stage began is [0]'s
unless [0]'s was written since, its form from before that write saved in
[1] (g_blue_saved[name] == g_blue_serial; a stage's start moves the serial),
not the whole table copied at every stage (4.9 KB). The switch gxshadowold
(wl_gx_shadow_compare_old): copied whole, as before; the same forms read. */
static uint32_t g_blue_saved[NUMBER_OF_NAMES], g_blue_serial = 1;
static bool g_blue_whole; /* (the switch as the last stage began) */

/* a combiner stage begins: [1] as [0] is now */
static void blue_forms_begin(void) {
    if (wl_gx_shadow_compare_old) {
        g_blue_whole = true;
        memcpy(g_blue_forms[1], g_blue_forms[0], sizeof(g_blue_forms[1]));
        return;
    }
    g_blue_whole = false;
    if (++g_blue_serial == 0) {
        memset(g_blue_saved, 0, sizeof(g_blue_saved));
        g_blue_serial = 1;
    }
}

/* name's form made (into [0]) */
static void blue_form_set(int name, const struct signed_form *form) {
    if (!g_blue_whole && g_blue_saved[name] != g_blue_serial) {
        g_blue_forms[1][name] = g_blue_forms[0][name];
        g_blue_saved[name] = g_blue_serial;
    }
    g_blue_forms[0][name] = *form;
}

/* name's form as the stage began */
static const struct signed_form *blue_form_began(int name) {
    return g_blue_whole || g_blue_saved[name] == g_blue_serial ? &g_blue_forms[1][name] : &g_blue_forms[0][name];
}

static bool power_of_two(int v) {
    return v > 0 && (v & (v - 1)) == 0;
}

static int log2_of(int v) {
    int e = 0;

    while (v > 1) {
        v >>= 1;
        e++;
    }
    return e;
}

/* an input mapping of a constant, in 1/64 (XDK 3911: the unsigned ones of
max(0, x)) */
static int signed_mapped_constant(int x64, unsigned mapping) {
    int p = x64 > 0 ? x64 : 0;

    switch (mapping) {
    case 0x00:
        return p;
    case 0x20:
        return 64 - p;
    case 0x40:
        return 2 * p - 64;
    case 0x60:
        return 64 - 2 * p;
    case 0x80:
        return p - 32;
    case 0xa0:
        return 32 - p;
    case 0xc0:
        return x64;
    default:
        return -x64;
    }
}

static void signed_part(struct signed_value *v, struct operand u, int c64) {
    if (c64 == 0 || v->count >= SIGNED_PARTS)
        return;
    v->parts[v->count].u = u;
    v->parts[v->count].v = one;
    v->parts[v->count++].c64 = c64;
}

/* an 8-bit operand (0..1) under a mapping */
static void signed_value_of(struct signed_value *v, struct operand u, unsigned mapping) {
    memset(v, 0, sizeof(*v));
    u = folded(u);
    if (u.kind == _kind_zero || u.kind == _kind_one || u.kind == _kind_half) {
        v->c64 = signed_mapped_constant(u.kind == _kind_zero ? 0 : u.kind == _kind_one ? 64 : 32,
                                        mapping);
        v->lo = v->hi = (float)v->c64 / 64.0f;
        return;
    }
    switch (mapping) {
    case 0x20:
        u.invert = 1;
        signed_part(v, u, 64);
        break;
    case 0x40:
        /* (2u - 1 as u - (1 - u), and 1 - 2u as (1 - u) - u: no 1/2 for TEV's
        bias, which is 128/255) */
        signed_part(v, u, 64);
        u.invert = 1;
        signed_part(v, u, -64);
        break;
    case 0x60:
        signed_part(v, u, -64);
        u.invert = 1;
        signed_part(v, u, 64);
        break;
    case 0x80:
        signed_part(v, u, 64);
        v->c64 = -32;
        break;
    case 0xa0:
        signed_part(v, u, -64);
        v->c64 = 32;
        break;
    case 0xe0:
        signed_part(v, u, -64);
        break;
    default:
        signed_part(v, u, 64);
        break;
    }
    v->lo = mapping == 0x40 || mapping == 0x60 ? -1.0f
            : mapping == 0x80 || mapping == 0xa0 ? -0.5f
            : mapping == 0xe0                    ? -1.0f
                                                 : 0.0f;
    v->hi = mapping == 0x80 || mapping == 0xa0 ? 0.5f : mapping == 0xe0 ? 0.0f : 1.0f;
}

/* a raw register r (its value lo..hi) under a mapping: the unsigned mappings
of clamp(x), the signed ones x = clamp(x) + clamp(x + 1) - 1 (or x whole
through d, where the NV2A's clamp to -1..1 leaves it as it is) */
static void signed_value_raw(struct signed_value *v, struct operand r, float lo, float hi,
                             unsigned mapping) {
    struct operand clamped = operand(_kind_clamped, r.index, r.channel),
                   raised = operand(_kind_raised, r.index, r.channel);

    if (mapping != 0xc0 && mapping != 0xe0) {
        signed_value_of(v, clamped, mapping);
        return;
    }
    memset(v, 0, sizeof(*v));
    if (lo >= 0.0f) {
        signed_part(v, clamped, mapping == 0xc0 ? 64 : -64);
    } else if (hi <= 0.0f) {
        signed_part(v, raised, mapping == 0xc0 ? 64 : -64);
        v->c64 = mapping == 0xc0 ? -64 : 64;
    } else {
        signed_part(v, clamped, mapping == 0xc0 ? 64 : -64);
        signed_part(v, raised, mapping == 0xc0 ? 64 : -64);
        v->c64 = mapping == 0xc0 ? -64 : 64;
    }
    lo = lo < -1.0f ? -1.0f : lo;
    hi = hi > 1.0f ? 1.0f : hi;
    v->lo = mapping == 0xc0 ? lo : -hi;
    v->hi = mapping == 0xc0 ? hi : -lo;
    v->has_d = mapping == 0xc0 && lo >= -1.0f && hi <= 1.0f;
    v->d = r;
}

static void signed_term(struct signed_form *f, struct operand x, struct operand y, int c64) {
    int index;

    x = folded(x);
    y = folded(y);
    if (c64 == 0 || x.kind == _kind_zero || y.kind == _kind_zero)
        return;
    /* (constants: 1 and 1/2 as numbers) */
    if (x.kind == _kind_half && !x.invert) {
        c64 /= 2;
        x = one;
    }
    if (y.kind == _kind_half && !y.invert) {
        c64 /= 2;
        y = one;
    }
    if (x.kind == _kind_one) {
        x = y;
        y = one;
    }
    if (x.kind == _kind_one) {
        f->c64 += c64;
        return;
    }
    for (index = 0; index < f->count; index++) {
        if ((!memcmp(&f->terms[index].x, &x, sizeof(x)) &&
             !memcmp(&f->terms[index].y, &y, sizeof(y))) ||
            (!memcmp(&f->terms[index].x, &y, sizeof(y)) &&
             !memcmp(&f->terms[index].y, &x, sizeof(x)))) {
            f->terms[index].c64 += c64;
            return;
        }
    }
    if (f->count >= SIGNED_TERMS) {
        f->overflow = true;
        return;
    }
    f->terms[f->count].x = x;
    f->terms[f->count].y = y;
    f->terms[f->count++].c64 = c64;
}

/* a value's parts and constant, times c64 / 64, as terms */
static void signed_add_value(struct signed_form *f, const struct signed_value *v, int c64) {
    int index;

    for (index = 0; index < v->count; index++)
        signed_term(f, v->parts[index].u, v->parts[index].v, v->parts[index].c64 * c64 / 64);
    f->c64 += v->c64 * c64 / 64;
}

/* a * b */
static void signed_product(struct signed_form *f, const struct signed_value *a,
                           const struct signed_value *b) {
    int i, j;

    memset(f, 0, sizeof(*f));
    for (i = 0; i < 2; i++) {
        const struct signed_value *x = i ? b : a, *y = i ? a : b;

        /* (a raw register times a power of two: through d) */
        if (x->has_d && y->count == 0 && power_of_two(y->c64)) {
            f->has_d = true;
            f->d = x->d;
            f->d64 = y->c64;
            f->d_lo = x->lo;
            f->d_hi = x->hi;
            f->d_value = *x;
            return;
        }
    }
    for (i = 0; i < a->count; i++) {
        for (j = 0; j < b->count; j++)
            signed_term(f, a->parts[i].u, b->parts[j].u, a->parts[i].c64 * b->parts[j].c64 / 64);
    }
    signed_add_value(f, a, b->c64);
    for (j = 0; j < b->count; j++)
        signed_term(f, b->parts[j].u, b->parts[j].v, b->parts[j].c64 * a->c64 / 64);
}

/* a value's products of two made in registers of their own (clamped: they are
of values in 0..1), for a product with a value not constant */
static void signed_flatten(struct translation *translation, int portion, struct signed_value *v) {
    int index;

    for (index = 0; index < v->count; index++) {
        struct operation operation;
        int reg, temporary;

        if (v->parts[index].v.kind == _kind_one)
            continue;
        reg = register_allocate(translation, portion);
        if (reg < 0) {
            fail(translation, "no free register");
            return;
        }
        operation = operation_new(reg);
        temporary = product_lerp(translation, portion, v->parts[index].u, v->parts[index].v,
                                 &operation);
        emit(translation, portion, &operation);
        register_free(translation, portion, temporary);
        translation->released[portion][reg]++;
        v->parts[index].u = operand(_kind_register, (unsigned char)reg, _channel_natural);
        v->parts[index].v = one;
    }
}

/* a raw register's d made parts: its value's */
static void signed_d_expand(struct signed_form *f) {
    if (!f->has_d)
        return;
    f->has_d = false;
    signed_add_value(f, &f->d_value, f->d64);
}

/* f + g */
static void signed_sum(struct signed_form *f, const struct signed_form *g) {
    int index;

    for (index = 0; index < g->count; index++)
        signed_term(f, g->terms[index].x, g->terms[index].y, g->terms[index].c64);
    f->c64 += g->c64;
    f->overflow = f->overflow || g->overflow;
    if (!g->has_d)
        return;
    if (f->has_d && !memcmp(&f->d, &g->d, sizeof(f->d)) && power_of_two(f->d64 + g->d64)) {
        f->d64 += g->d64;
    } else if (f->has_d) {
        signed_add_value(f, &g->d_value, g->d64);
    } else {
        f->has_d = true;
        f->d = g->d;
        f->d64 = g->d64;
        f->d_lo = g->d_lo;
        f->d_hi = g->d_hi;
        f->d_value = g->d_value;
    }
}

/* an output's mapping (its flags' 0x38) on a form */
static void signed_output(struct signed_form *f, unsigned flags) {
    int multiply = 1, divide = 1, index;

    switch (flags & 0x38) {
    case 0x08:
        f->c64 -= 32;
        break;
    case 0x10:
        multiply = 2;
        break;
    case 0x18:
        f->c64 -= 32;
        multiply = 2;
        break;
    case 0x20:
        multiply = 4;
        break;
    case 0x30:
        divide = 2;
        break;
    default:
        break;
    }
    if (multiply == 1 && divide == 1)
        return;
    /* (a d whose scaled power is no power of two: as its parts, first) */
    if (f->has_d && ((f->d64 * multiply) % divide != 0 || !power_of_two(f->d64 * multiply / divide)))
        signed_d_expand(f);
    for (index = 0; index < f->count; index++)
        f->terms[index].c64 = f->terms[index].c64 * multiply / divide;
    f->c64 = f->c64 * multiply / divide;
    if (f->has_d)
        f->d64 = f->d64 * multiply / divide;
}

/* a form's range */
static void signed_range(const struct signed_form *f, float *lo, float *hi) {
    int index;

    *lo = *hi = (float)f->c64 / 64.0f;
    for (index = 0; index < f->count; index++) {
        float c = (float)f->terms[index].c64 / 64.0f;

        if (c > 0.0f)
            *hi += c;
        else
            *lo += c;
    }
    if (f->has_d) {
        *lo += f->d_lo * (float)f->d64 / 64.0f;
        *hi += f->d_hi * (float)f->d64 / 64.0f;
    }
}

/* one product of a form made in a stage: x * y times +-2^exp */
struct signed_item {
    struct operand x, y;
    signed char exp;
    bool negative, done;
};

/* a coefficient in 1/64 as signed powers of two (its non-adjacent form) */
static int signed_items_of(struct signed_item *items, int count, struct operand x, struct operand y,
                           int c64) {
    int bit = 0;

    while (c64 != 0 && count < SIGNED_ITEMS) {
        if (c64 & 1) {
            int digit = (c64 & 3) == 3 ? -1 : 1;

            items[count].x = x;
            items[count].y = y;
            items[count].exp = (signed char)(bit - 6);
            items[count].negative = digit < 0;
            items[count++].done = false;
            c64 -= digit;
        }
        c64 /= 2;
        bit++;
    }
    return count;
}

/* the TEV scale for 2^r, r -1..2 */
static unsigned char signed_scale(int r) {
    return r == -1 ? WL_TEV_DIVIDE_2 : r == 1 ? WL_TEV_SCALE_2 : r == 2 ? WL_TEV_SCALE_4 : WL_TEV_SCALE_1;
}

/* an operation queued with its sum scaled from 2^from to 2^to (more stages
where TEV's scales do not reach), its range checked */
static void signed_finish(struct translation *translation, int portion, struct operation *operation,
                          int from, int to, bool clamp, float *lo, float *hi) {
    int r = from - to;

    for (;;) {
        int step = r > 2 ? 2 : r < -1 ? -1 : r;
        bool last = step == r;

        operation->scale = signed_scale(step);
        operation->unclamped = (unsigned char)!(last && clamp);
        *lo *= step == -1 ? 0.5f : (float)(1 << (step > 0 ? step : 0));
        *hi *= step == -1 ? 0.5f : (float)(1 << (step > 0 ? step : 0));
        if (!(last && clamp) && (*lo < -SIGNED_LIMIT || *hi > SIGNED_LIMIT))
            fail(translation, "a signed sum beyond TEV's registers");
        emit(translation, portion, operation);
        if (last)
            return;
        r -= step;
        {
            int dest = operation->dest;

            *operation = operation_new(dest);
            operation->in[3] = operand(_kind_register, (unsigned char)dest, _channel_natural);
        }
    }
}

/* a form into dest (clamp: its last stage clamped to 0..1), its range (as
written) returned */
static void signed_form_emit(struct translation *translation, int portion,
                             const struct signed_form *form, int dest, bool clamp, float *range_lo,
                             float *range_hi) {
    struct signed_item items[SIGNED_ITEMS];
    struct operation operation = operation_new(dest);
    int count = 0, index, at, exp, temporary = -1;
    bool lerp = false, accumulated = false;
    float lo = 0.0f, hi = 0.0f;

    for (index = 0; index < form->count; index++)
        count = signed_items_of(items, count, form->terms[index].x, form->terms[index].y,
                                form->terms[index].c64);
    count = signed_items_of(items, count, one, one, form->c64);
    /* (by power, the largest first: a stable insertion sort) */
    for (index = 1; index < count; index++) {
        struct signed_item item = items[index];

        for (at = index; at > 0 && items[at - 1].exp < item.exp; at--)
            items[at] = items[at - 1];
        items[at] = item;
    }
    if (form->has_d) {
        /* (the raw register as the first stage's d) */
        operation.in[3] = form->d;
        exp = log2_of(form->d64) - 6;
        lo = form->d_lo;
        hi = form->d_hi;
        accumulated = true;
    } else {
        /* (else the first unsigned value times a power, as it is, not inverted,
        of the largest power: d) */
        exp = count ? items[0].exp : 0;
        for (index = 0; index < count && items[index].exp == exp; index++) {
            if (!items[index].negative && items[index].y.kind == _kind_one &&
                !items[index].x.invert) {
                operation.in[3] = items[index].x;
                items[index].done = true;
                hi = 1.0f;
                accumulated = true;
                break;
            }
        }
    }
    for (index = 0; index < count && !translation->failed; index++) {
        struct signed_item *item = &items[index];
        int bias;

        if (item->done)
            continue;
        if (lerp || (accumulated && item->exp != exp)) {
            signed_finish(translation, portion, &operation, exp, item->exp, false, &lo, &hi);
            register_free(translation, portion, temporary);
            temporary = -1;
            operation = operation_new(dest);
            operation.in[3] = operand(_kind_register, (unsigned char)dest, _channel_natural);
            accumulated = true;
        }
        exp = item->exp;
        lerp = true;
        temporary = product_lerp(translation, portion, item->x, item->y, &operation);
        operation.subtract = item->negative;
        if (item->negative)
            lo -= 1.0f;
        else
            hi += 1.0f;
        item->done = true;
        /* (a constant of half this power: the stage's bias, where its 128/255
        for 1/2 is not made larger by a scale) */
        for (bias = index + 1; bias < count && exp <= 0; bias++) {
            if (!items[bias].done && items[bias].x.kind == _kind_one &&
                items[bias].exp == exp - 1) {
                operation.bias = items[bias].negative ? WL_TEV_BIAS_SUBHALF : WL_TEV_BIAS_ADDHALF;
                if (items[bias].negative)
                    lo -= 0.5f;
                else
                    hi += 0.5f;
                items[bias].done = true;
                break;
            }
        }
    }
    signed_finish(translation, portion, &operation, exp, 0, clamp, &lo, &hi);
    register_free(translation, portion, temporary);
    if (clamp) {
        lo = lo < 0.0f ? 0.0f : lo;
        hi = hi > 1.0f ? 1.0f : hi;
    }
    *range_lo = lo;
    *range_hi = hi;
}

/* the range of a value under a mapping, the value lo..hi */
static void mapped_range(float lo, float hi, unsigned mapping, float *out_lo, float *out_hi) {
    float plo = lo > 0.0f ? (lo < 1.0f ? lo : 1.0f) : 0.0f;
    float phi = hi > 0.0f ? (hi < 1.0f ? hi : 1.0f) : 0.0f;

    lo = lo < -1.0f ? -1.0f : lo > 1.0f ? 1.0f : lo;
    hi = hi < -1.0f ? -1.0f : hi > 1.0f ? 1.0f : hi;
    switch (mapping) {
    case 0x00:
        *out_lo = plo, *out_hi = phi;
        break;
    case 0x20:
        *out_lo = 1.0f - phi, *out_hi = 1.0f - plo;
        break;
    case 0x40:
        *out_lo = 2.0f * plo - 1.0f, *out_hi = 2.0f * phi - 1.0f;
        break;
    case 0x60:
        *out_lo = 1.0f - 2.0f * phi, *out_hi = 1.0f - 2.0f * plo;
        break;
    case 0x80:
        *out_lo = plo - 0.5f, *out_hi = phi - 0.5f;
        break;
    case 0xa0:
        *out_lo = 0.5f - phi, *out_hi = 0.5f - plo;
        break;
    case 0xc0:
        *out_lo = lo, *out_hi = hi;
        break;
    default:
        *out_lo = -hi, *out_hi = -lo;
        break;
    }
}

/* the range a combiner input reads (before its mapping): a raw name's, else
0..1 (a constant's too: a program's structure does not turn on its constants'
values, which psh_cache patches) */
static void input_range(const struct translation *translation, unsigned input, int portion,
                        int stage, float *lo, float *hi, bool *raw) {
    unsigned reg = input & 0x0f;
    int name = name_of(reg);

    *lo = 0.0f;
    *hi = 1.0f;
    *raw = false;
    if (reg == _register_zero) {
        *hi = 0.0f;
    } else if (name >= 0) {
        int read = (input & 0x10) ? _portion_alpha : _portion_color;
        const struct name_range *range = &translation->ranges_before[read][name];

        if (range->raw) {
            *lo = range->lo;
            *hi = range->hi;
            *raw = true;
        }
    }
    (void)portion;
    (void)stage;
}

/* whether a name's portion is read signed (signed identity or negate) by a
combiner stage after `after` */
static bool signed_read_later(const struct translation *translation, int after, int name,
                              int portion) {
    const uint32_t *state = translation->state;
    unsigned count = state[WL_XBOX_PSH_COMBINER_COUNT] & 0xff, stage;
    int reading, shift;

    if (count > 8)
        count = 8;
    for (stage = (unsigned)after + 1; stage < count; stage++) {
        for (reading = 0; reading < NUMBER_OF_PORTIONS; reading++) {
            uint32_t inputs =
                state[(reading ? WL_XBOX_PSH_ALPHA_INPUTS0 : WL_XBOX_PSH_RGB_INPUTS0) + stage];

            for (shift = 0; shift < 32; shift += 8) {
                unsigned input = (inputs >> shift) & 0xff;
                int read = (input & 0x10) ? _portion_alpha : _portion_color;

                if (name_of(input & 0x0f) == name && read == portion &&
                    ((input & 0xe0) == 0xc0 || (input & 0xe0) == 0xe0))
                    return true;
            }
        }
    }
    return false;
}

static void interval_product(float alo, float ahi, float blo, float bhi, float *lo, float *hi) {
    float p[4] = {alo * blo, alo * bhi, ahi * blo, ahi * bhi};
    int index;

    *lo = *hi = p[0];
    for (index = 1; index < 4; index++) {
        *lo = p[index] < *lo ? p[index] : *lo;
        *hi = p[index] > *hi ? p[index] : *hi;
    }
}

static void output_range(unsigned flags, float *lo, float *hi) {
    switch (flags & 0x38) {
    case 0x08:
        *lo -= 0.5f, *hi -= 0.5f;
        break;
    case 0x10:
        *lo *= 2.0f, *hi *= 2.0f;
        break;
    case 0x18:
        *lo = (*lo - 0.5f) * 2.0f, *hi = (*hi - 0.5f) * 2.0f;
        break;
    case 0x20:
        *lo *= 4.0f, *hi *= 4.0f;
        break;
    case 0x30:
        *lo *= 0.5f, *hi *= 0.5f;
        break;
    default:
        break;
    }
}

/* whether a combiner portion's values go below 0 where TEV's clamped stages
would show it: a raw register read; a product of two values that may both be
below 0 (max(0, a) max(0, b) is not a b); a sum one of whose products may be
below 0 other than as a signed negation's subtraction (clamped before the
other is added); a write below 0 a later stage reads signed; a mux on a raw
alpha, or on its low bit. Elsewhere TEV's clamp to 0..1 is the NV2A's value as
every later read takes it (max(0, x)): the translation as before */
static bool portion_needs_signed(const struct translation *translation, int stage, int portion,
                                 uint32_t inputs, unsigned flags, unsigned long ab_name,
                                 unsigned long cd_name, unsigned long sum_name) {
    float lo[4], hi[4], plo[2], phi[2];
    bool raw, pure[2], live_ab = name_of(ab_name) >= 0, live_cd = name_of(cd_name) >= 0,
               live_sum = name_of(sum_name) >= 0, mux = (flags & 0x04) != 0;
    int index;

    if (g_signed_old)
        return false;
    /* (a mux on a raw alpha: its compares read the low 8 bits) */
    if (mux && translation->ranges_before[_portion_alpha][_name_r0].raw)
        return true;
    for (index = 0; index < 4; index++) {
        unsigned input = (inputs >> (24 - 8 * index)) & 0xff;
        float vlo, vhi;

        input_range(translation, input, portion, stage, &vlo, &vhi, &raw);
        if (raw)
            return true;
        /* (the alpha portion's blue of a raw colour) */
        if (portion == _portion_alpha && !(input & 0x10) && name_of(input & 0x0f) >= 0 &&
            translation->ranges_before[_portion_color][name_of(input & 0x0f)].raw)
            return true;
        mapped_range(vlo, vhi, input & 0xe0, &lo[index], &hi[index]);
    }
    for (index = 0; index < 2; index++) {
        unsigned x = (inputs >> (24 - 16 * index)) & 0xff, y = (inputs >> (16 - 16 * index)) & 0xff;
        bool dot = portion == _portion_color && (flags & (index ? 0x01u : 0x02u));
        bool live = (index ? live_cd : live_ab) || live_sum;

        interval_product(lo[2 * index], hi[2 * index], lo[2 * index + 1], hi[2 * index + 1],
                         &plo[index], &phi[index]);
        if (dot)
            plo[index] *= 3.0f, phi[index] *= 3.0f;
        /* (a signed negation of an unsigned value times one not below 0: a
        subtraction, made exactly) */
        pure[index] = (((x & 0xe0) == 0xe0 && lo[2 * index + 1] >= 0.0f) ||
                       ((y & 0xe0) == 0xe0 && lo[2 * index] >= 0.0f)) &&
                      !dot;
        if (live && !dot && lo[2 * index] < 0.0f && lo[2 * index + 1] < 0.0f)
            return true;
    }
    if (live_sum && !mux) {
        bool ab_nonzero = plo[0] != 0.0f || phi[0] != 0.0f, cd_nonzero = plo[1] != 0.0f || phi[1] != 0.0f;

        if ((plo[0] < 0.0f && !pure[0] && cd_nonzero) || (plo[1] < 0.0f && !pure[1] && ab_nonzero))
            return true;
    }
    for (index = 0; index < 3; index++) {
        unsigned long name = index == 0 ? ab_name : index == 1 ? cd_name : sum_name;
        float olo, ohi;

        if (name_of(name) < 0)
            continue;
        if (index < 2) {
            olo = plo[index];
            ohi = phi[index];
        } else if (mux) {
            olo = plo[0] < plo[1] ? plo[0] : plo[1];
            ohi = phi[0] > phi[1] ? phi[0] : phi[1];
        } else {
            olo = plo[0] + plo[1];
            ohi = phi[0] + phi[1];
        }
        output_range(flags, &olo, &ohi);
        if (olo < 0.0f && signed_read_later(translation, stage, name_of(name), portion))
            return true;
    }
    return false;
}

/* whether a colour form can be made again in the alpha half for its blue */
static bool blue_form_possible(const struct signed_form *form) {
    struct operand ignored;
    int index;

    if (form->has_d)
        return false;
    for (index = 0; index < form->count; index++) {
        if (!blue_operand(form->terms[index].x, &ignored) || !blue_operand(form->terms[index].y, &ignored))
            return false;
    }
    return true;
}

/* the blue of a colour signed_portion made, made again in an alpha register
of its own (clamp: to 0..1), its range; -1 none free */
static int blue_form_emit(struct translation *translation, int name, bool clamp, float *lo,
                          float *hi) {
    static struct signed_form form;
    int index, reg = register_allocate(translation, _portion_alpha);

    if (reg < 0) {
        fail(translation, "no free register");
        return -1;
    }
    form = *blue_form_began(name);
    for (index = 0; index < form.count; index++) {
        blue_operand(form.terms[index].x, &form.terms[index].x);
        blue_operand(form.terms[index].y, &form.terms[index].y);
    }
    signed_form_emit(translation, _portion_alpha, &form, reg, clamp, lo, hi);
    return reg;
}

/* a colour form's blue made now in an alpha register of its own, the name's
blue copy (a register's alpha it reads is that register's alpha there) */
static void signed_blue_copy(struct translation *translation, const struct signed_form *colour,
                             int name, bool keep) {
    static struct signed_form form;
    int index, reg;
    float lo, hi;

    form = *colour;
    for (index = 0; index < 2 * form.count; index++) {
        struct operand *value = index & 1 ? &form.terms[index / 2].y : &form.terms[index / 2].x;

        if (value->kind == _kind_register && value->channel == _channel_alpha)
            value->channel = _channel_natural;
        else if (value->kind == _kind_register || !blue_operand(*value, value)) {
            fail(translation, "a signed colour's blue the alpha half cannot read");
            return;
        }
    }
    if (form.has_d || keep) {
        fail(translation, "a signed colour's blue the alpha half cannot read");
        return;
    }
    reg = register_allocate(translation, _portion_alpha);
    if (reg < 0) {
        fail(translation, "no free register");
        return;
    }
    signed_form_emit(translation, _portion_alpha, &form, reg, true, &lo, &hi);
    translation->blue_copy[name] = (unsigned char)(reg + 1);
}

/* a combiner input as a signed value */
static void signed_input(struct translation *translation, unsigned input, int portion, int stage,
                         struct signed_value *value) {
    float lo, hi;
    bool raw;
    struct operand u;

    input_range(translation, input, portion, stage, &lo, &hi, &raw);
    if (portion == _portion_alpha && !(input & 0x10) && name_of(input & 0x0f) >= 0 &&
        translation->blue_copy_before[name_of(input & 0x0f)]) {
        /* (a copy of the colour's blue in an alpha) */
        u = operand(_kind_register,
                    (unsigned char)(translation->blue_copy_before[name_of(input & 0x0f)] - 1),
                    _channel_natural);
        signed_value_of(value, u, input & 0xe0);
        return;
    }
    if (portion == _portion_alpha && !(input & 0x10) && name_of(input & 0x0f) >= 0 &&
        translation->blue_form_before[name_of(input & 0x0f)]) {
        /* (the blue of a colour made here: made again in the alpha half) */
        int name = name_of(input & 0x0f);
        bool keep = translation->ranges_before[_portion_color][name].raw;
        int reg = blue_form_emit(translation, name, !keep, &lo, &hi);

        memset(value, 0, sizeof(*value));
        if (reg < 0)
            return;
        translation->released[_portion_alpha][reg]++;
        u = operand(_kind_register, (unsigned char)reg, _channel_natural);
        if (keep)
            signed_value_raw(value, u, lo, hi, input & 0xe0);
        else
            signed_value_of(value, u, input & 0xe0);
        return;
    }
    if (portion == _portion_alpha && !(input & 0x10) && name_of(input & 0x0f) >= 0 &&
        !translation->ranges_before[_portion_color][name_of(input & 0x0f)].raw &&
        ((translation->color_before[name_of(input & 0x0f)].kind == _kind_register &&
          translation->color_before[name_of(input & 0x0f)].channel != _channel_alpha) ||
         translation->elided_before[name_of(input & 0x0f)]) &&
        translation->blue_before[name_of(input & 0x0f)].valid &&
        !translation->blue_before[name_of(input & 0x0f)].dot) {
        /* (the blue of a colour made as products (blue_recipe_set): made again
        in the alpha half, clamped as it was) */
        const struct blue_recipe *recipe = &translation->blue_before[name_of(input & 0x0f)];
        static struct signed_form form;
        int k, reg;
        bool possible = true;

        memset(&form, 0, sizeof(form));
        memset(value, 0, sizeof(*value));
        /* (its operands as the alpha half reads them already: blue_operand; a
product or two unmapped are the value's own parts, read under an identity) */
        if (!(recipe->flags & 0x38) &&
            (((input & 0xe0) == 0x00 || (input & 0xe0) == 0xc0) ||
             (recipe->count == 1 && !recipe->x[0].negative && !recipe->y[0].negative))) {
            /* (one product of values in 0..1 is in 0..1: each mapping affine on
            it, k x + o) */
            static const signed char k_of[8] = {1, -1, 2, -2, 1, -1, 1, -1};
            static const signed char o_of[8] = {0, 64, -64, 64, -32, 32, 0, 0};
            int m = (int)((input & 0xe0) >> 5);

            for (k = 0; k < recipe->count && possible; k++)
                possible = !recipe->x[k].mapping && !recipe->y[k].mapping &&
                           recipe->x[k].kind != _kind_product && recipe->y[k].kind != _kind_product;
            for (k = 0; k < recipe->count && possible; k++) {
                value->parts[k].u = recipe->x[k];
                value->parts[k].v = recipe->y[k];
                value->parts[k].u.negative = value->parts[k].v.negative = 0;
                value->parts[k].c64 =
                    (recipe->x[k].negative ^ recipe->y[k].negative ? -64 : 64) * k_of[m];
            }
            if (possible) {
                value->count = recipe->count;
                value->c64 = o_of[m];
                value->lo = -1.0f;
                value->hi = 1.0f;
                return;
            }
            possible = true;
        }
        for (k = 0; k < recipe->count && possible; k++) {
            struct operand x = recipe->x[k], y = recipe->y[k];

            possible = !x.mapping && !y.mapping && x.kind != _kind_product &&
                       y.kind != _kind_product;
            x.negative = y.negative = 0;
            if (possible)
                signed_term(&form, x, y,
                            recipe->x[k].negative ^ recipe->y[k].negative ? -64 : 64);
        }
        if (!possible) {
            fail(translation, "a signed portion reads a register's blue");
            return;
        }
        signed_output(&form, recipe->flags);
        reg = register_allocate(translation, _portion_alpha);
        if (reg < 0) {
            fail(translation, "no free register");
            return;
        }
        signed_form_emit(translation, _portion_alpha, &form, reg, true, &lo, &hi);
        translation->released[_portion_alpha][reg]++;
        signed_value_of(value, operand(_kind_register, (unsigned char)reg, _channel_natural),
                        input & 0xe0);
        return;
    }
    if (portion == _portion_alpha && !(input & 0x10) && name_of(input & 0x0f) >= 0 &&
        (translation->ranges_before[_portion_color][name_of(input & 0x0f)].raw ||
         (translation->color_before[name_of(input & 0x0f)].kind == _kind_register &&
          translation->color_before[name_of(input & 0x0f)].channel != _channel_alpha) ||
         translation->elided_before[name_of(input & 0x0f)])) {
        /* (the blue of a colour in a register: the alpha half cannot read it
        here) */
        fail(translation, "a signed portion reads a register's blue");
        memset(value, 0, sizeof(*value));
        return;
    }
    u = register_operand(translation, input & 0x0f, (input & 0x10) != 0, portion, stage);
    if (raw && u.kind == _kind_register)
        signed_value_raw(value, u, lo, hi, input & 0xe0);
    else
        signed_value_of(value, u, input & 0xe0);
}

/* the placeholders of a form made: clamp(x) and clamp(x + 1) of a raw
register, each once, into a register of its own (in the pool it is read
from); made[] holds them for the portion's other forms */
struct signed_made {
    struct operand placeholder, value;
    int pool, reg;
};

static struct operand signed_placeholder(struct translation *translation, int portion,
                                         struct operand placeholder, struct signed_made *made,
                                         int *made_count) {
    struct operation operation;
    struct operand source;
    int index, pool, reg;

    if (placeholder.kind != _kind_clamped && placeholder.kind != _kind_raised)
        return placeholder;
    {
        unsigned char invert = placeholder.invert;

        placeholder.invert = 0;
        for (index = 0; index < *made_count; index++) {
            if (!memcmp(&made[index].placeholder, &placeholder, sizeof(placeholder))) {
                struct operand value = made[index].value;

                value.invert = invert;
                return value;
            }
        }
        pool = portion == _portion_color && placeholder.channel == _channel_alpha ? _portion_alpha
                                                                                  : portion;
        reg = register_allocate(translation, pool);
        if (reg < 0 || *made_count >= 8) {
            fail(translation, "no free register");
            return zero;
        }
        source = operand(_kind_register, placeholder.index, _channel_natural);
        operation = operation_new(reg);
        operation.in[3] = source;
        if (placeholder.kind == _kind_raised)
            operation.in[0] = one;
        emit(translation, pool, &operation);
        made[*made_count].placeholder = placeholder;
        made[*made_count].value =
            operand(_kind_register, (unsigned char)reg,
                    pool != portion ? _channel_alpha : _channel_natural);
        made[*made_count].pool = pool;
        made[*made_count].reg = reg;
        (*made_count)++;
        {
            struct operand value = made[*made_count - 1].value;

            value.invert = invert;
            return value;
        }
    }
}

static void signed_placeholders(struct translation *translation, int portion,
                                struct signed_form *form, struct signed_made *made,
                                int *made_count) {
    int index;

    for (index = 0; index < form->count; index++) {
        form->terms[index].x =
            signed_placeholder(translation, portion, form->terms[index].x, made, made_count);
        form->terms[index].y =
            signed_placeholder(translation, portion, form->terms[index].y, made, made_count);
    }
}

/* the operands a form reads */
static int signed_reads(const struct signed_form *form, struct operand *reads, int count) {
    int index;

    for (index = 0; index < form->count; index++) {
        reads[count++] = form->terms[index].x;
        reads[count++] = form->terms[index].y;
    }
    if (form->has_d)
        reads[count++] = form->d;
    return count;
}

/* a combiner portion made with NV2A's signed values (portion_needs_signed);
what it cannot make fails the attempt (the next clamps, approximated) */
static void signed_portion(struct translation *translation, int stage, int portion,
                           uint32_t inputs, unsigned flags, unsigned long ab_name,
                           unsigned long cd_name, unsigned long sum_name) {
    struct signed_value values[4];
    static struct signed_form forms[3];
    struct signed_made made[8];
    static struct operand reads[3 * (2 * SIGNED_TERMS + 4)];
    unsigned long names[3] = {ab_name, cd_name, sum_name};
    int index, made_count = 0, dots[2] = {-1, -1};

    if ((flags & 0xc4) || ((flags & 0x03) && (g_sdot_old || portion != _portion_color))) {
        /* (a mux or a blue to alpha: not made signed) */
        fail(translation, "a signed mux or dot product");
        return;
    }
    memset(values, 0, sizeof(values));
    /* (a dot product first, emit_signed_dot's sum left whole in a register of
    its own: the form reads it through d) */
    for (index = 0; index < 2 && !translation->failed; index++) {
        unsigned x_input = (unsigned)(inputs >> (24 - 16 * index)) & 0xffu,
                 y_input = (unsigned)(inputs >> (16 - 16 * index)) & 0xffu;
        struct operand x, y, result;
        float xlo, xhi, ylo, yhi, bound;
        int k;

        if (!(flags & (index ? 0x01u : 0x02u)))
            continue;
        x = register_operand(translation, x_input & 0x0f, (x_input & 0x10) != 0, portion, stage);
        y = register_operand(translation, y_input & 0x0f, (y_input & 0x10) != 0, portion, stage);
        if (!broadcastable(&x) || !broadcastable(&y) ||
            (!mapping_signed(x_input & 0xe0, &k) && !mapping_signed(y_input & 0xe0, &k)) ||
            dot_unavailable(translation, (x_input << 8) | y_input, stage) ||
            !emit_signed_dot_raw(translation, x, x_input & 0xe0, y, y_input & 0xe0, false, true, &result,
                                 &dots[index])) {
            fail(translation, "a signed dot product of a register");
            break;
        }
        mapped_range(0.0f, 1.0f, x_input & 0xe0, &xlo, &xhi);
        mapped_range(0.0f, 1.0f, y_input & 0xe0, &ylo, &yhi);
        xlo = xlo < 0.0f ? -xlo : xlo;
        ylo = ylo < 0.0f ? -ylo : ylo;
        bound = 3.0f * (xlo > xhi ? xlo : xhi) * (ylo > yhi ? ylo : yhi);
        memset(&forms[index], 0, sizeof(forms[index]));
        forms[index].has_d = true;
        forms[index].d = result;
        forms[index].d64 = 64;
        forms[index].d_lo = -bound;
        forms[index].d_hi = bound;
        signed_value_raw(&forms[index].d_value, result, -bound, bound, 0xc0);
    }
    for (index = 0; index < 4 && !translation->failed; index++) {
        if (!(flags & (index < 2 ? 0x02u : 0x01u)))
            signed_input(translation, (inputs >> (24 - 8 * index)) & 0xff, portion, stage,
                         &values[index]);
    }
    /* (a blue made again as products, times a value not constant: made first) */
    for (index = 0; index < 4; index++) {
        if (values[index ^ 1].count > 0)
            signed_flatten(translation, portion, &values[index]);
    }
    if (translation->failed)
        return;
    for (index = 0; index < 2; index++) {
        if (!(flags & (index ? 0x01u : 0x02u)))
            signed_product(&forms[index], &values[2 * index], &values[2 * index + 1]);
    }
    forms[2] = forms[0];
    signed_sum(&forms[2], &forms[1]);
    for (index = 0; index < 3; index++) {
        signed_output(&forms[index], flags);
        if (forms[index].overflow) {
            fail(translation, "a signed sum of too many terms");
            return;
        }
    }
    /* (the raw registers' clamps every form reads, first: inputs are all read
    before any output is written) */
    for (index = 0; index < 3; index++) {
        if (name_of(names[index]) >= 0)
            signed_placeholders(translation, portion, &forms[index], made, &made_count);
    }
    for (index = 0; index < 3 && !translation->failed; index++) {
        int name = name_of(names[index]), dest, later = 0, other;
        bool keep;
        float lo, hi;

        if (name < 0)
            continue;
        for (other = index; other < 3; other++) {
            if (name_of(names[other]) >= 0)
                later = signed_reads(&forms[other], reads, later);
        }
        signed_range(&forms[index], &lo, &hi);
        keep = lo < 0.0f && signed_read_later(translation, stage, name, portion);
        dest = -1;
        if (index < 2 && dots[index] >= 0 && forms[index].count == 0) {
            /* (a dot product's sum alone, read by no form after: its register
            the name's, the output mapping made in place) */
            int at, first_later = signed_reads(&forms[index], reads, 0);
            bool read = false;

            for (at = first_later; at < later && !read; at++)
                read = operand_reads(&reads[at], portion, dots[index], portion);
            if (!read) {
                struct operand *location = &translation->names[portion][name];

                if (location->kind == _kind_register)
                    translation->released[location_pool(portion, location)][location->index]++;
                *location = operand(_kind_register, (unsigned char)dots[index], _channel_natural);
                dest = dots[index];
                dots[index] = -1;
            }
        }
        if (dest < 0)
            dest = output_register(translation, portion, names[index], reads, later);
        if (dest < 0)
            return;
        /* (a colour's form, for the alpha half's reads of its blue; else its
blue copied into an alpha now, where one reads it later) */
        if (portion == _portion_color) {
            translation->blue_form[name] = blue_form_possible(&forms[index]);
            if (translation->blue_form[name])
                blue_form_set(name, &forms[index]);
            blue_recipe_forget(translation, (unsigned long)register_of_name(name));
            if (!translation->blue_form[name] && blue_read_later(translation, stage, name))
                signed_blue_copy(translation, &forms[index], name, keep);
        }
        signed_form_emit(translation, portion, &forms[index], dest, !keep, &lo, &hi);
        translation->ranges[portion][name].raw = keep && (lo < 0.0f || hi > 1.0f);
        translation->ranges[portion][name].lo = lo;
        translation->ranges[portion][name].hi = hi;
    }
    /* (the clamps and the dot products' sums: free once the stage's
    operations are TEV stages) */
    for (index = 0; index < made_count; index++)
        translation->released[made[index].pool][made[index].reg]++;
    for (index = 0; index < 2; index++) {
        if (dots[index] >= 0)
            translation->released[portion][dots[index]]++;
    }
}

/* names whose registers hold a raw value, clamped where they are for the
final combiner (which reads every register max(0, x)) */
static void signed_names_clamp(struct translation *translation) {
    int portion, name;

    for (portion = 0; portion < NUMBER_OF_PORTIONS; portion++) {
        for (name = 0; name < NUMBER_OF_NAMES; name++) {
            struct operand *location = &translation->names[portion][name];
            struct operation operation;

            if (!translation->ranges[portion][name].raw || location->kind != _kind_register)
                continue;
            operation = operation_new(location->index);
            operation.in[3] = operand(_kind_register, location->index, _channel_natural);
            emit(translation, location_pool(portion, location), &operation);
            translation->ranges[portion][name].raw = false;
        }
    }
    queues_flush(translation);
}

/* PS_COMBINERCOUNT_MUX_LSB's choice: 1 where r0's alpha's low bit is 0, else
0, in an alpha register of its own (-1: none free). TEV reads no bit of a
register but through its compares (GX.pdf 9.5.1 p95), so the bit is made by
arithmetic first: h = a / 2 (scale 1/2), g = a - h, then h - g, 0 where a is
even and 1 or -1 (by the way the halving rounds) where it is odd, compared
with 0 (A8_EQ: the low 8 bits) */
static int mux_low_bit(struct translation *translation) {
    struct operand source = translation->names[_portion_alpha][_name_r0];
    struct operation operation;
    int h = register_allocate(translation, _portion_alpha), g;

    if (h < 0)
        return -1;
    g = register_allocate(translation, _portion_alpha);
    if (g < 0) {
        register_free(translation, _portion_alpha, h);
        return -1;
    }
    operation = operation_new(h);
    operation.in[0] = source;
    operation.scale = WL_TEV_DIVIDE_2;
    emit(translation, _portion_alpha, &operation);
    operation = operation_new(g);
    operation.in[3] = source;
    operation.in[0] = operand(_kind_register, (unsigned char)h, _channel_natural);
    operation.subtract = 1;
    emit(translation, _portion_alpha, &operation);
    operation = operation_new(g);
    operation.in[3] = operand(_kind_register, (unsigned char)h, _channel_natural);
    operation.in[0] = operand(_kind_register, (unsigned char)g, _channel_natural);
    operation.subtract = 1;
    operation.unclamped = 1;
    emit(translation, _portion_alpha, &operation);
    operation = operation_new(h);
    operation.compare = _compare_equal;
    operation.in[0] = operand(_kind_register, (unsigned char)g, _channel_natural);
    operation.in[1] = zero;
    operation.in[2] = one;
    emit(translation, _portion_alpha, &operation);
    register_free(translation, _portion_alpha, g);
    return h;
}

/* ---------- dot products of a register (regdot)

A dot product reads its inputs' three channels (XDK 3911 "PSRGBOutputs and
PSAlphaOutputs", PS_COMBINEROUTPUT_AB_DOT_PRODUCT: the sum of the channels'
products, the same in each), and TEV reaches a texture's or a rasterized
colour's channels through its swap tables and a constant's through the konst
selections (GX.pdf 9.5.1 p95), but a register's as it is (9.6 p96). Each
combiner computes channel by channel (but for its own dot products, the same
in every channel), so a register's channel c is what the stages before made
of channel c of their textures, colours and constants. A dot product of a
register is therefore made again from those, each read in its channel through
a swap or a selection, in the alpha half (the alpha portion's swap tables
reach each channel too: swap_tables_set), where its sum is one value: the
colour reads that alpha. The register's value is kept as a polynomial of the
inputs (struct rd_poly, its coefficients in 1/64 as signed_form's), exact
where none of the NV2A's clamps acts on the way: every write within -1..1 and
every read of a written value under an unsigned mapping not below 0, as the
ranges of its terms (each a product of values in 0..1) show. Where that fails,
or the inputs are not textures, colours and constants (a mux, a blue to
alpha, a texture GX cannot sample), the dot product is made as before. */

#define RD_ATOMS 6
#define RD_MONOMIALS 16
#define RD_POOL 40
#define RD_DEPTH 8
/* (a range's ends against 0 and 1: a constant's value /255 rounds) */
#define RD_EPSILON 1e-4f
/* (an atom's colour, made one of its three channels where it is read) */
enum { _channel_vector = 6 };

/* a texture's, a colour's or a constant's channel (as the alpha half reads
it: _channel_natural its alpha, _channel_red_all ... the channel; or the
colour, _channel_vector), maybe inverted */
struct rd_atom {
    unsigned char kind, index, channel, invert;
};

/* c64 / 64 times the atoms' product (none: a constant) */
struct rd_monomial {
    int c64;
    unsigned char count;
    struct rd_atom atoms[RD_ATOMS];
};

struct rd_poly {
    int count;
    struct rd_monomial m[RD_MONOMIALS];
};

struct rd_context {
    struct translation *translation;
    bool failed;
    int depth;
    /* (the constants' ranges their values, not 0..1: the program then turns on
    them, folded) */
    bool valued;
};

/* (wl_xbox_psh_set_regdot_old: a dot product of a register as before; and
for a translation's last ways, where no way made with them is usable) */
static bool g_regdot_old, g_rd_off;
/* (wl_xbox_psh_set_rdrange_old: rd_range as before rdrange) */
static bool g_rdrange_old;
/* (the polynomials, taken and given back as a stack: one translation at a
time, as the rest) */
static struct rd_poly g_rd_pool[RD_POOL];
static int g_rd_used;

static struct rd_poly *rd_take(struct rd_context *ctx) {
    static struct rd_poly spill;
    struct rd_poly *p = g_rd_used < RD_POOL ? &g_rd_pool[g_rd_used] : &spill;

    /* (counted past the pool too: every take is given back) */
    if (g_rd_used++ >= RD_POOL)
        ctx->failed = true;
    p->count = 0;
    return p;
}

static int rd_atom_compare(const struct rd_atom *a, const struct rd_atom *b) {
    return memcmp(a, b, sizeof(*a));
}

static void rd_sort(struct rd_monomial *m) {
    int k;

    for (k = 1; k < m->count; k++) {
        struct rd_atom atom = m->atoms[k];
        int at;

        for (at = k; at > 0 && rd_atom_compare(&m->atoms[at - 1], &atom) > 0; at--)
            m->atoms[at] = m->atoms[at - 1];
        m->atoms[at] = atom;
    }
}

/* adds c64 / 64 times a monomial's atoms (sorted) */
static void rd_add(struct rd_context *ctx, struct rd_poly *p, const struct rd_monomial *m,
                   int c64) {
    int index;

    if (c64 == 0)
        return;
    for (index = 0; index < p->count; index++) {
        if (p->m[index].count == m->count &&
            !memcmp(p->m[index].atoms, m->atoms, m->count * sizeof(m->atoms[0]))) {
            p->m[index].c64 += c64;
            if (p->m[index].c64 == 0)
                p->m[index] = p->m[--p->count];
            return;
        }
    }
    if (p->count >= RD_MONOMIALS) {
        ctx->failed = true;
        return;
    }
    p->m[p->count] = *m;
    p->m[p->count++].c64 = c64;
}

static void rd_constant(struct rd_context *ctx, struct rd_poly *p, int c64) {
    struct rd_monomial m;

    memset(&m, 0, sizeof(m));
    rd_add(ctx, p, &m, c64);
}

static void rd_atom(struct rd_context *ctx, struct rd_poly *p, struct operand value,
                    unsigned char channel) {
    struct rd_monomial m;

    memset(&m, 0, sizeof(m));
    value = folded(value);
    if (value.kind == _kind_zero)
        return;
    if (value.kind == _kind_one || value.kind == _kind_half) {
        rd_constant(ctx, p, value.kind == _kind_half ? 32 : value.invert ? 0 : 64);
        return;
    }
    m.count = 1;
    m.atoms[0].kind = value.kind;
    m.atoms[0].index = value.index;
    m.atoms[0].channel = channel;
    m.atoms[0].invert = value.invert;
    rd_add(ctx, p, &m, 64);
}

/* p with each pair c M - c M (1 - x) made c M x (and c M - c M x, c M (1 - x)):
fewer products to make, and ranges the corners see whole */
static void rd_simplify(struct rd_poly *p) {
    bool again = true;

    while (again) {
        int i, j;

        again = false;
        for (i = 0; i < p->count && !again; i++) {
            for (j = 0; j < p->count && !again; j++) {
                const struct rd_monomial *a = &p->m[i], *b = &p->m[j];
                int k, extra = -1, at = 0;

                if (b->count != a->count + 1 || b->c64 != -a->c64)
                    continue;
                /* (b's atoms a's and one more: both sorted) */
                for (k = 0; k < b->count; k++) {
                    if (at < a->count && !rd_atom_compare(&a->atoms[at], &b->atoms[k]))
                        at++;
                    else if (extra < 0)
                        extra = k;
                    else
                        break;
                }
                if (k < b->count || at != a->count || extra < 0)
                    continue;
                {
                    struct rd_monomial m = *b;

                    m.c64 = a->c64;
                    m.atoms[extra].invert ^= 1;
                    rd_sort(&m);
                    p->m[i] = m;
                    p->m[j] = p->m[--p->count];
                    again = true;
                }
            }
        }
    }
}

/* p += q * c64 / 64 */
static void rd_sum(struct rd_context *ctx, struct rd_poly *p, const struct rd_poly *q, int c64) {
    int index;

    for (index = 0; index < q->count; index++) {
        int c = q->m[index].c64 * c64;

        if (c % 64 != 0)
            ctx->failed = true;
        rd_add(ctx, p, &q->m[index], c / 64);
    }
}

/* p += a * b */
static void rd_product(struct rd_context *ctx, struct rd_poly *p, const struct rd_poly *a,
                       const struct rd_poly *b) {
    int i, j;

    for (i = 0; i < a->count; i++) {
        for (j = 0; j < b->count; j++) {
            const struct rd_monomial *x = &a->m[i], *y = &b->m[j];
            struct rd_monomial m;
            int c = x->c64 * y->c64;

            if (x->count + y->count > RD_ATOMS || c % 64 != 0) {
                ctx->failed = true;
                return;
            }
            memset(&m, 0, sizeof(m));
            m.count = (unsigned char)(x->count + y->count);
            memcpy(m.atoms, x->atoms, x->count * sizeof(m.atoms[0]));
            memcpy(m.atoms + x->count, y->atoms, y->count * sizeof(m.atoms[0]));
            /* (sorted: the same product is the same monomial) */
            rd_sort(&m);
            rd_add(ctx, p, &m, c / 64);
        }
    }
}

/* p += q's channel (0 red, 1 green, 2 blue): its colours' atoms read there */
static void rd_channel(struct rd_context *ctx, struct rd_poly *p, const struct rd_poly *q,
                       int channel) {
    static const unsigned char channels[3] = {_channel_red_all, _channel_green_all,
                                              _channel_blue_all};
    int index, k;

    for (index = 0; index < q->count; index++) {
        struct rd_monomial m = q->m[index];

        for (k = 0; k < m.count; k++) {
            if (m.atoms[k].channel == _channel_vector)
                m.atoms[k].channel = channels[channel];
        }
        rd_sort(&m);
        rd_add(ctx, p, &m, m.c64);
    }
}

/* an atom's range: a texture's or a colour's 0..1, a constant's its value
(a colour's, its channels') */
static void rd_atom_range(const struct rd_context *ctx, const struct rd_atom *atom, float *lo,
                          float *hi) {
    *lo = 0.0f;
    *hi = 1.0f;
    if (atom->kind == _kind_konst && ctx->valued) {
        uint32_t color = ctx->translation->program->tev.konst[atom->index & 3];
        float v[4];
        int k;

        for (k = 0; k < 4; k++)
            v[k] = (float)((color >> (24 - 8 * k)) & 0xFF) / 255.0f;
        if (atom->channel == _channel_vector) {
            *lo = *hi = v[0];
            for (k = 1; k < 3; k++) {
                *lo = v[k] < *lo ? v[k] : *lo;
                *hi = v[k] > *hi ? v[k] : *hi;
            }
        } else {
            *lo = *hi = v[atom->channel == _channel_red_all     ? 0
                          : atom->channel == _channel_green_all ? 1
                          : atom->channel == _channel_blue_all  ? 2
                                                                : 3];
        }
    }
    if (atom->invert) {
        float l = 1.0f - *hi;

        *hi = 1.0f - *lo;
        *lo = l;
    }
}

/* p's range from each monomial's, its atoms' ranges multiplied (wider than p's
where an atom's value appears twice: 1 - x + x is 0..2 here) */
static void rd_range_wide(const struct rd_context *ctx, const struct rd_poly *p, float *lo,
                          float *hi) {
    int index, k;

    *lo = *hi = 0.0f;
    for (index = 0; index < p->count; index++) {
        float c = (float)p->m[index].c64 / 64.0f, mlo = 1.0f, mhi = 1.0f;

        for (k = 0; k < p->m[index].count; k++) {
            float alo, ahi;

            rd_atom_range(ctx, &p->m[index].atoms[k], &alo, &ahi);
            mlo *= alo;
            mhi *= ahi;
        }
        *lo += c > 0.0f ? c * mlo : c * mhi;
        *hi += c > 0.0f ? c * mhi : c * mlo;
    }
}

/* p's range as before rdrange (the switch rdrangeold): rd_range's, each
corner's atoms looked up among the variables again */
static void rd_range_old(const struct rd_context *ctx, const struct rd_poly *p, float *lo,
                         float *hi) {
    enum { VARIABLES = 8 };
    struct rd_atom variables[VARIABLES];
    float vlo[VARIABLES], vhi[VARIABLES];
    int count = 0, index, k, j, corner;
    bool linear = true;

    for (index = 0; index < p->count && linear; index++) {
        unsigned seen = 0;

        for (k = 0; k < p->m[index].count && linear; k++) {
            struct rd_atom atom = p->m[index].atoms[k];

            atom.invert = 0;
            for (j = 0; j < count && rd_atom_compare(&variables[j], &atom); j++)
                continue;
            if (j == count) {
                if (count == VARIABLES) {
                    linear = false;
                    break;
                }
                variables[count] = atom;
                rd_atom_range(ctx, &atom, &vlo[count], &vhi[count]);
                count++;
            }
            if (seen & (1u << j))
                linear = false;
            seen |= 1u << j;
        }
    }
    *lo = *hi = 0.0f;
    if (linear) {
        for (corner = 0; corner < (1 << count); corner++) {
            float value = 0.0f;

            for (index = 0; index < p->count; index++) {
                float term = (float)p->m[index].c64 / 64.0f;

                for (k = 0; k < p->m[index].count; k++) {
                    struct rd_atom atom = p->m[index].atoms[k];
                    float v;

                    atom.invert = 0;
                    for (j = 0; rd_atom_compare(&variables[j], &atom); j++)
                        continue;
                    v = corner & (1 << j) ? vhi[j] : vlo[j];
                    term *= p->m[index].atoms[k].invert ? 1.0f - v : v;
                }
                value += term;
            }
            if (corner == 0 || value < *lo)
                *lo = value;
            if (corner == 0 || value > *hi)
                *hi = value;
        }
        return;
    }
    rd_range_wide(ctx, p, lo, hi);
}

/* (rd_range: a range's variables at most, and the corners' results kept, by
everything the corners read: what a translation tried every way asks again
and again, the same register made again for each way and each stage reading
it. a10's airlock fight, 90 s on the host, deterministic: 45 programs
approximated, so translated every way, asked 1872 ranges each, 13184 of all
110178 ranges had 8 variables (256 corners of up to 16 monomials), and 35407
of the 35412 with 4 split variables or more were one asked before) */
enum { RD_VARIABLES = 8, RD_MEMO_ENTRIES = 64, RD_MEMO_SPLITS = 4 };

/* a kept range: the corners' inputs (the variables' ends bit for bit, each
monomial's factor and its atoms' places), then its least and greatest */
struct rd_memo {
    uint32_t hash;
    unsigned char variables, monomials;
    unsigned char atoms[RD_MONOMIALS];
    unsigned char place[RD_MONOMIALS][RD_ATOMS];
    int c64[RD_MONOMIALS];
    float ends[RD_VARIABLES][2];
    /* (not compared: from here on) */
    unsigned char used;
    float lo, hi;
};

static struct rd_memo g_rd_memo[RD_MEMO_ENTRIES];

/* (FNV-1a over the compared bytes: a key's are zeroed where unused) */
static uint32_t rd_memo_hash(const struct rd_memo *key) {
    const unsigned char *b = (const unsigned char *)key + sizeof(key->hash);
    size_t n = offsetof(struct rd_memo, used) - sizeof(key->hash), i;
    uint32_t h = 2166136261u;

    for (i = 0; i < n; i++)
        h = (h ^ b[i]) * 16777619u;
    return h;
}

static bool rd_memo_same(const struct rd_memo *a, const struct rd_memo *b) {
    return memcmp(a, b, offsetof(struct rd_memo, used)) == 0;
}

/* the least and greatest of p's values at the corners of its split variables
(rd_range), in rd_range_old's order */
static void rd_corners(const struct rd_poly *p, const float ends[][2][2],
                       const unsigned char place[][RD_ATOMS], const float *factor, float *values,
                       const unsigned char *split, int splits, float *lo, float *hi) {
    int corner, index, k;

    *lo = *hi = 0.0f;
    for (corner = 0; corner < (1 << splits); corner++) {
        float value = 0.0f;

        for (k = 0; k < splits; k++) {
            int end = (corner >> k) & 1;

            values[split[k] * 2] = ends[split[k]][end][0];
            values[split[k] * 2 + 1] = ends[split[k]][end][1];
        }
        for (index = 0; index < p->count; index++) {
            float term = factor[index];

            for (k = 0; k < p->m[index].count; k++)
                term *= values[place[index][k]];
            value += term;
        }
        if (corner == 0 || value < *lo)
            *lo = value;
        if (corner == 0 || value > *hi)
            *hi = value;
    }
}

/* p's range. Where each atom's value (a texture's channel, a constant's)
appears at most once in each monomial (as itself or inverted), p is linear in
each, so its least and greatest are at the corners of the atoms' ranges: each
corner is tried. Else each monomial's range from its atoms' (rd_range_wide).
rd_range_old's floats, the same operations in the same order, but each atom's
variable found once rather than at every corner, each variable's ends and
their inversions (1 - v) made once, and a variable whose two ends are one
value (a constant's, ctx->valued) not made two corners: the corners it
doubles repeat values found earlier in rd_range_old's order, so the least and
greatest (the first of equals kept) are the same floats. A range of
RD_MEMO_SPLITS split variables or more is kept (g_rd_memo) by all the corners
read, the variables' ends bit for bit (whatever atoms they are: a constant's
value is in them), and found there again. */
static void rd_range(const struct rd_context *ctx, const struct rd_poly *p, float *lo,
                     float *hi) {
    enum { VARIABLES = RD_VARIABLES };
    struct rd_atom variables[VARIABLES];
    /* (a variable's values: [variable][end][inverted]) */
    float ends[VARIABLES][2][2];
    /* (each atom's place in a corner's values: variable * 2 + inverted) */
    unsigned char place[RD_MONOMIALS][RD_ATOMS];
    float factor[RD_MONOMIALS], values[VARIABLES * 2];
    unsigned char split[VARIABLES];
    int count = 0, splits = 0, index, k, j;

    if (g_rdrange_old) {
        rd_range_old(ctx, p, lo, hi);
        return;
    }
    for (index = 0; index < p->count; index++) {
        unsigned seen = 0;

        for (k = 0; k < p->m[index].count; k++) {
            struct rd_atom atom = p->m[index].atoms[k];

            atom.invert = 0;
            for (j = 0; j < count && rd_atom_compare(&variables[j], &atom); j++)
                continue;
            if (j == count) {
                float vlo, vhi;

                if (count == VARIABLES) {
                    rd_range_wide(ctx, p, lo, hi);
                    return;
                }
                variables[count] = atom;
                rd_atom_range(ctx, &atom, &vlo, &vhi);
                ends[count][0][0] = vlo;
                ends[count][0][1] = 1.0f - vlo;
                ends[count][1][0] = vhi;
                ends[count][1][1] = 1.0f - vhi;
                /* (bit for bit: one value at both ends makes no corners) */
                if (memcmp(&vlo, &vhi, sizeof(vlo)) != 0)
                    split[splits++] = (unsigned char)count;
                count++;
            }
            if (seen & (1u << j)) {
                rd_range_wide(ctx, p, lo, hi);
                return;
            }
            seen |= 1u << j;
            place[index][k] = (unsigned char)(j * 2 + (p->m[index].atoms[k].invert ? 1 : 0));
        }
        factor[index] = (float)p->m[index].c64 / 64.0f;
    }
    for (j = 0; j < count; j++) {
        values[j * 2] = ends[j][0][0];
        values[j * 2 + 1] = ends[j][0][1];
    }
    {
        struct rd_memo key, *entry = NULL;

        if (splits >= RD_MEMO_SPLITS) {
            memset(&key, 0, sizeof(key));
            key.variables = (unsigned char)count;
            key.monomials = (unsigned char)p->count;
            for (j = 0; j < count; j++) {
                key.ends[j][0] = ends[j][0][0];
                key.ends[j][1] = ends[j][1][0];
            }
            for (index = 0; index < p->count; index++) {
                key.c64[index] = p->m[index].c64;
                key.atoms[index] = p->m[index].count;
                memcpy(key.place[index], place[index], p->m[index].count);
            }
            key.hash = rd_memo_hash(&key);
            entry = &g_rd_memo[key.hash % RD_MEMO_ENTRIES];
            if (entry->used && rd_memo_same(entry, &key)) {
                *lo = entry->lo;
                *hi = entry->hi;
                return;
            }
        }
        rd_corners(p, ends, place, factor, values, split, splits, lo, hi);
        if (splits >= RD_MEMO_SPLITS) {
            key.used = 1;
            key.lo = *lo;
            key.hi = *hi;
            *entry = key;
        }
    }
}

/* an input mapping on a written value (XDK 3911 "PSRGBInputs and
PSAlphaInputs": the unsigned ones read max(0, x)): false where that max acts */
static void rd_map(struct rd_context *ctx, struct rd_poly *p, unsigned mapping) {
    struct rd_poly *q;
    float lo, hi;

    rd_range(ctx, p, &lo, &hi);
    if (mapping != 0xc0 && mapping != 0xe0 && lo < -RD_EPSILON) {
        ctx->failed = true;
        return;
    }
    switch (mapping) {
    case 0x00:
    case 0xc0:
        return;
    case 0x20:
        /* (one atom: inverted as TEV's lerp reads it, 1 - c) */
        if (p->count == 1 && p->m[0].count == 1 && p->m[0].c64 == 64) {
            p->m[0].atoms[0].invert ^= 1;
            return;
        }
        break;
    default:
        break;
    }
    q = rd_take(ctx);
    *q = *p;
    p->count = 0;
    rd_simplify(q);
    switch (mapping) {
    case 0x20:
        rd_constant(ctx, p, 64);
        rd_sum(ctx, p, q, -64);
        break;
    case 0x40:
        rd_constant(ctx, p, -64);
        rd_sum(ctx, p, q, 128);
        break;
    case 0x60:
        rd_constant(ctx, p, 64);
        rd_sum(ctx, p, q, -128);
        break;
    case 0x80:
        rd_constant(ctx, p, -32);
        rd_sum(ctx, p, q, 64);
        break;
    case 0xa0:
        rd_constant(ctx, p, 32);
        rd_sum(ctx, p, q, -64);
        break;
    default:
        rd_sum(ctx, p, q, -64);
        break;
    }
    rd_simplify(p);
    g_rd_used--;
}

static void rd_output(struct rd_context *ctx, int stage, int portion, int slot, struct rd_poly *out);

/* what a combiner input reads at a stage, in a portion (as its value before
the input mapping where `mapped` is false) */
static void rd_input(struct rd_context *ctx, int stage, unsigned input, int portion,
                     struct rd_poly *out) {
    struct translation *translation = ctx->translation;
    const uint32_t *state = translation->state;
    unsigned reg = input & 0x0f;
    bool alpha = (input & 0x10) != 0;
    /* (the portion of the register read: an alpha, or the colour, in the alpha
    portion its blue) */
    int read = alpha ? _portion_alpha : _portion_color;
    unsigned char channel = alpha ? _channel_natural
                            : portion == _portion_alpha ? _channel_blue_all
                                                        : _channel_vector;
    int name = name_of(reg), writer;

    out->count = 0;
    if (ctx->failed)
        return;
    if (reg == _register_zero) {
        /* (nothing) */
    } else if (reg == _register_c0 || reg == _register_c1) {
        struct operand value = register_operand(translation, reg, alpha, _portion_color, stage);

        /* (a konst as it is: not another's channel standing in for it) */
        if ((value.kind == _kind_konst &&
             value.channel == (alpha ? _channel_alpha : _channel_natural)) ||
            value.kind <= _kind_half)
            rd_atom(ctx, out, value, channel);
        else
            ctx->failed = true;
    } else if (name < 0) {
        /* (fog, the final combiner's sums) */
        ctx->failed = true;
    } else {
        for (writer = stage - 1; writer >= 0; writer--) {
            uint32_t outputs = state[(read == _portion_alpha ? WL_XBOX_PSH_ALPHA_OUTPUTS0
                                                             : WL_XBOX_PSH_RGB_OUTPUTS0) +
                                     writer];
            int slot;

            for (slot = 0; slot < 3; slot++) {
                if (((outputs >> (4 * (slot == 0 ? 1 : slot == 1 ? 0 : 2))) & 0x0f) == reg)
                    break;
            }
            if (slot < 3) {
                struct rd_poly *value = rd_take(ctx);

                if (ctx->depth >= RD_DEPTH) {
                    ctx->failed = true;
                } else {
                    ctx->depth++;
                    rd_output(ctx, writer, read, slot, value);
                    ctx->depth--;
                }
                if (channel == _channel_blue_all)
                    rd_channel(ctx, out, value, 2);
                else
                    *out = *value;
                g_rd_used--;
                break;
            }
        }
        if (writer < 0) {
            /* (as the hardware starts them: t0-t3 their textures, v0 and v1
            the colours, r0 t0's alpha, r1 nothing) */
            struct operand value = zero;
            const WlXboxPshTextures *textures = translation->textures;

            if (name >= _name_t0 && name <= _name_t3) {
                unsigned stage_bit = 1u << (name - _name_t0);

                if ((textures->unavailable | textures->bumped) & stage_bit)
                    ctx->failed = true;
                value = texture_operand(translation, name - _name_t0, read);
            } else if (name == _name_v0 || name == _name_v1) {
                value = operand(_kind_ras, (unsigned char)(name - _name_v0), _channel_natural);
                if (name == _name_v0 && read == _portion_alpha && textures->d0_alpha_map)
                    value = operand(_kind_texture,
                                    (unsigned char)(WL_XBOX_PSH_D0_ALPHA_MAP + textures->d0_alpha_map),
                                    _channel_natural);
            } else if (name == _name_r0 && read == _portion_alpha) {
                if (textures->bumped & 1u)
                    ctx->failed = true;
                value = texture_operand(translation, 0, _portion_alpha);
            }
            rd_atom(ctx, out, value, channel);
        }
        rd_map(ctx, out, input & 0xe0);
        return;
    }
    rd_map(ctx, out, input & 0xe0);
}

/* p = the dot product of a and b: the sum of their channels' products */
static void rd_dot(struct rd_context *ctx, struct rd_poly *p, const struct rd_poly *a,
                   const struct rd_poly *b) {
    int channel;

    p->count = 0;
    for (channel = 0; channel < 3; channel++) {
        struct rd_poly *x = rd_take(ctx), *y = rd_take(ctx);

        rd_channel(ctx, x, a, channel);
        rd_channel(ctx, y, b, channel);
        rd_product(ctx, p, x, y);
        g_rd_used -= 2;
    }
    rd_simplify(p);
}

/* what a combiner stage's portion writes (slot 0 A*B's output, 1 C*D's, 2
the sum), its output mapping made and the NV2A's clamp to -1..1 checked */
static void rd_output(struct rd_context *ctx, int stage, int portion, int slot,
                      struct rd_poly *out) {
    const uint32_t *state = ctx->translation->state;
    uint32_t inputs = state[(portion == _portion_alpha ? WL_XBOX_PSH_ALPHA_INPUTS0
                                                       : WL_XBOX_PSH_RGB_INPUTS0) +
                            stage];
    unsigned flags = (unsigned)(state[(portion == _portion_alpha ? WL_XBOX_PSH_ALPHA_OUTPUTS0
                                                                 : WL_XBOX_PSH_RGB_OUTPUTS0) +
                                      stage] >>
                                12);
    unsigned rgb_flags = (unsigned)(state[WL_XBOX_PSH_RGB_OUTPUTS0 + stage] >> 12);
    int pair;
    float lo, hi;

    out->count = 0;
    /* (a mux, a blue to alpha: not made here) */
    if ((flags & 0x04) || (portion == _portion_alpha && (rgb_flags & 0xc0))) {
        ctx->failed = true;
        return;
    }
    for (pair = 0; pair < 2 && !ctx->failed; pair++) {
        struct rd_poly *x, *y;

        if (slot != 2 && slot != pair)
            continue;
        x = rd_take(ctx);
        y = rd_take(ctx);
        rd_input(ctx, stage, (inputs >> (24 - 16 * pair)) & 0xff, portion, x);
        rd_input(ctx, stage, (inputs >> (16 - 16 * pair)) & 0xff, portion, y);
        if (portion == _portion_color && (flags & (pair ? 0x01u : 0x02u))) {
            struct rd_poly *dot = rd_take(ctx);

            rd_dot(ctx, dot, x, y);
            rd_sum(ctx, out, dot, 64);
            g_rd_used--;
        } else {
            rd_product(ctx, out, x, y);
        }
        g_rd_used -= 2;
    }
    {
        struct rd_poly *q = rd_take(ctx);

        *q = *out;
        out->count = 0;
        switch (flags & 0x38) {
        case 0x08:
            rd_constant(ctx, out, -32);
            rd_sum(ctx, out, q, 64);
            break;
        case 0x10:
            rd_sum(ctx, out, q, 128);
            break;
        case 0x18:
            rd_constant(ctx, out, -64);
            rd_sum(ctx, out, q, 128);
            break;
        case 0x20:
            rd_sum(ctx, out, q, 256);
            break;
        case 0x30:
            rd_sum(ctx, out, q, 32);
            break;
        default:
            rd_sum(ctx, out, q, 64);
            break;
        }
        g_rd_used--;
    }
    rd_simplify(out);
    rd_range(ctx, out, &lo, &hi);
    if (lo < -1.0f - RD_EPSILON || hi > 1.0f + RD_EPSILON)
        ctx->failed = true;
}

/* whether two operands go in one TEV stage (one texture, one colour, one
konst selection, each through one swap) */
static bool rd_fit(const struct operand *x, const struct operand *y) {
    WlTevNeeds needs;

    wl_tev_needs_clear(&needs);
    return resources_add(&needs, x, _portion_alpha) && resources_add(&needs, y, _portion_alpha);
}

static struct operand rd_operand(const struct rd_atom *atom) {
    struct operand value = operand(atom->kind, atom->index, atom->channel);

    value.invert = atom->invert;
    return value;
}

/* whether two atoms go in one lerp: one stage's resources, not both inverted */
static bool rd_pairs(const struct rd_atom *a, const struct rd_atom *b) {
    struct operand x = rd_operand(a), y = rd_operand(b);

    return rd_fit(&x, &y) && !(x.invert && y.invert);
}

/* a monomial as two operands TEV's lerp multiplies, the rest of its atoms
multiplied into `temporary` first (clamped: products of values in 0..1), two
that go in one stage first; the stages it takes before (0: none) */
static int rd_pair(struct translation *translation, const struct rd_monomial *m, int temporary,
                   bool emit_them, struct operand *x, struct operand *y) {
    struct rd_atom atoms[RD_ATOMS];
    struct operand product = operand(_kind_register, (unsigned char)temporary, _channel_natural);
    int count = m->count, i, j, k, stages = 0;
    bool fits = false;

    if (count == 0) {
        *x = *y = one;
        return 0;
    }
    memcpy(atoms, m->atoms, (size_t)count * sizeof(atoms[0]));
    for (i = 0; i < count && !fits; i++) {
        for (j = i + 1; j < count && !fits; j++) {
            if (rd_pairs(&m->atoms[i], &m->atoms[j])) {
                int from, to = 2;

                /* (the pair first, the rest after in their order) */
                atoms[0] = m->atoms[i];
                atoms[1] = m->atoms[j];
                for (from = 0; from < count; from++) {
                    if (from != i && from != j)
                        atoms[to++] = m->atoms[from];
                }
                fits = true;
            }
        }
    }
    *x = rd_operand(&atoms[0]);
    *y = count > 1 ? rd_operand(&atoms[1]) : one;
    if (count == 1 || (count == 2 && fits))
        return 0;
    /* (into the register: the pair, or the first atom where none goes) */
    k = fits ? 2 : 1;
    if (emit_them) {
        struct operation operation = operation_new(temporary);

        product_lerp(translation, _portion_alpha, *x, fits ? *y : one, &operation);
        emit(translation, _portion_alpha, &operation);
    }
    stages++;
    for (; k < count - 1; k++, stages++) {
        struct operation operation = operation_new(temporary);

        if (emit_them) {
            product_lerp(translation, _portion_alpha, product, rd_operand(&atoms[k]), &operation);
            emit(translation, _portion_alpha, &operation);
        }
    }
    *x = product;
    *y = k < count ? rd_operand(&atoms[k]) : one;
    return stages;
}

/* a polynomial whose atoms are each one channel, into an alpha register,
clamped to 0..1 at its end: its terms' products added up unclamped in dest
through d, the largest power first, the powers made by the stages' scales
(Horner's rule, as signed_form_emit); false (nothing made) where it does not
fit TEV's registers */
static bool rd_emit(struct translation *translation, const struct rd_poly *q, int dest,
                    int temporary) {
    struct {
        int monomial;
        signed char exp;
        bool negative;
    } items[SIGNED_ITEMS];
    struct operation operation = operation_new(dest);
    int count = 0, index, at, exp;
    float lo = 0.0f, hi = 0.0f, bound = 0.0f;
    bool lerp = false;

    for (index = 0; index < q->count; index++) {
        int c64 = q->m[index].c64, bit = 0, k;

        for (k = 0; k < q->m[index].count; k++) {
            if (q->m[index].atoms[k].channel == _channel_vector)
                return false;
        }
        bound += (float)(c64 < 0 ? -c64 : c64) / 64.0f;
        while (c64 != 0 && count < SIGNED_ITEMS) {
            if (c64 & 1) {
                int digit = (c64 & 3) == 3 ? -1 : 1;

                items[count].monomial = index;
                items[count].exp = (signed char)(bit - 6);
                items[count++].negative = digit < 0;
                c64 -= digit;
            }
            c64 /= 2;
            bit++;
        }
        if (c64 != 0)
            return false;
    }
    if (!count)
        return false;
    for (index = 1; index < count; index++) {
        int monomial = items[index].monomial;
        signed char e = items[index].exp;
        bool negative = items[index].negative;

        for (at = index; at > 0 && items[at - 1].exp < e; at--)
            items[at] = items[at - 1];
        items[at].monomial = monomial;
        items[at].exp = e;
        items[at].negative = negative;
    }
    /* (what dest holds on the way: the sum so far over the next power) */
    if (bound * (float)(1 << (items[count - 1].exp < 0 ? -items[count - 1].exp : 0)) >
        SIGNED_LIMIT)
        return false;
    exp = items[0].exp;
    for (index = 0; index < count && !translation->failed; index++) {
        struct operand x, y;

        if (lerp) {
            signed_finish(translation, _portion_alpha, &operation, exp, items[index].exp, false,
                          &lo, &hi);
            operation = operation_new(dest);
            operation.in[3] = operand(_kind_register, (unsigned char)dest, _channel_natural);
        }
        exp = items[index].exp;
        rd_pair(translation, &q->m[items[index].monomial], temporary, true, &x, &y);
        product_lerp(translation, _portion_alpha, x, y, &operation);
        operation.subtract = items[index].negative;
        if (items[index].negative)
            lo -= 1.0f;
        else
            hi += 1.0f;
        lerp = true;
    }
    signed_finish(translation, _portion_alpha, &operation, exp, 0, true, &lo, &hi);
    return !translation->failed;
}

/* a colour dot product of a register at a combiner stage, A*B's (index 0)
or C*D's: made again from what the register came from (above), into an
alpha register, clamped to 0..1, which *result names for the colour (the
caller frees *temporary once the stage's operations are TEV stages); false
where it cannot be, nothing made */
static bool register_dot(struct translation *translation, int stage, int index, uint32_t inputs,
                         unsigned flags, unsigned long sum_name, struct operand *result,
                         int *temporary) {
    struct rd_context ctx;
    struct rd_poly *x, *y, *dot;
    float lo, hi;
    int dest, spare, pass;
    bool needs_spare = false, made;
    unsigned mapping = flags & 0x38;

    if (g_regdot_old || g_rd_off)
        return false;
    /* (the constants' ranges 0..1, then their values: a program that turns on
    them is folded, psh_cache.h) */
    for (pass = 0; pass < 2; pass++) {
        memset(&ctx, 0, sizeof(ctx));
        ctx.translation = translation;
        ctx.valued = pass != 0;
        g_rd_used = 0;
        x = rd_take(&ctx);
        y = rd_take(&ctx);
        dot = rd_take(&ctx);
        rd_input(&ctx, stage, (inputs >> (24 - 16 * index)) & 0xff, _portion_color, x);
        rd_input(&ctx, stage, (inputs >> (16 - 16 * index)) & 0xff, _portion_color, y);
        rd_dot(&ctx, dot, x, y);
        rd_range(&ctx, dot, &lo, &hi);
        /* (clamped to 0..1 here, mapped by the stage that reads it: the NV2A's
        where that clamp does not act or the mapping's clamp hides it; in a sum,
        where it does not act) */
        if ((hi > 1.0f + RD_EPSILON && (mapping == 0x08 || mapping == 0x30)) ||
            (name_of(sum_name) >= 0 &&
             ((flags & 0x04) || lo < -RD_EPSILON || hi > 1.0f + RD_EPSILON)))
            ctx.failed = true;
        if (!ctx.failed && dot->count != 0)
            break;
    }
    if (pass == 2)
        return false;
    if (ctx.valued)
        translation->program->folded = true;
    for (spare = 0; spare < dot->count; spare++) {
        struct operand a, b;

        if (rd_pair(translation, &dot->m[spare], 0, false, &a, &b) > 0)
            needs_spare = true;
    }
    dest = register_allocate(translation, _portion_alpha);
    if (dest < 0)
        return false;
    spare = needs_spare ? register_allocate(translation, _portion_alpha) : -1;
    if (needs_spare && spare < 0) {
        register_free(translation, _portion_alpha, dest);
        return false;
    }
    made = rd_emit(translation, dot, dest, spare);
    register_free(translation, _portion_alpha, spare);
    if (!made) {
        register_free(translation, _portion_alpha, dest);
        return false;
    }
    *result = operand(_kind_register, (unsigned char)dest, _channel_alpha);
    *temporary = dest;
    return true;
}

static void combiner_portion(struct translation *translation, int stage, int portion) {
    const uint32_t *state = translation->state;
    uint32_t inputs =
        state[(portion == _portion_alpha ? WL_XBOX_PSH_ALPHA_INPUTS0 : WL_XBOX_PSH_RGB_INPUTS0) +
              stage];
    uint32_t outputs =
        state[(portion == _portion_alpha ? WL_XBOX_PSH_ALPHA_OUTPUTS0 : WL_XBOX_PSH_RGB_OUTPUTS0) +
              stage];
    unsigned flags = (unsigned)(outputs >> 12);
    struct operand inputs_mapped[4], later[4], sum_saved[4];
    int later_count;
    int dot_temporaries[2] = {-1, -1};
    struct operand dot_operands[4];
    bool dot_unlit[2] = {false, false};
    bool signed_dot[2] = {false, false};
    struct operand signed_results[2];
    int signed_temporaries[2] = {-1, -1};
    int temporaries[4];
    unsigned char folding[4];
    unsigned long ab_name = (outputs >> 4) & 0x0f, cd_name = outputs & 0x0f,
                  sum_name = (outputs >> 8) & 0x0f;
    bool msb = (state[WL_XBOX_PSH_COMBINER_COUNT] & 0x100) != 0;
    int dest, index;

    translation->product_count = 0;
    /* (what this portion writes is clamped, unless signed_portion says not) */
    for (index = 0; index < 3; index++) {
        int written = name_of((outputs >> (4 * index)) & 0x0f);

        if (written >= 0)
            translation->ranges[portion][written].raw = false;
        if (written >= 0 && portion == _portion_color)
            translation->blue_form[written] = false;
    }
    /* (a colour written again: its blue copy, still read by this combiner
    stage's alpha portion, freed at its end) */
    for (index = 0; portion == _portion_color && index < 3; index++) {
        int written = name_of((outputs >> (4 * index)) & 0x0f);

        if (written >= 0)
            translation->elided[written] = false;
        if (written >= 0 && translation->blue_copy[written]) {
            translation->released[_portion_alpha][translation->blue_copy[written] - 1]++;
            translation->blue_copy[written] = 0;
        }
    }

    /* (writes nothing reads again are left out) */
    if (name_of(ab_name) >= 0 && !name_read_later(translation, stage, name_of(ab_name), portion))
        ab_name = 0;
    if (name_of(cd_name) >= 0 && !name_read_later(translation, stage, name_of(cd_name), portion))
        cd_name = 0;
    if (name_of(sum_name) >= 0 && !name_read_later(translation, stage, name_of(sum_name), portion))
        sum_name = 0;
    if (name_of(ab_name) < 0 && name_of(cd_name) < 0 && name_of(sum_name) < 0)
        return;
    /* (values below 0 where TEV's clamps would show it: NV2A's signed values,
    or else clamped, approximated) */
    if (portion_needs_signed(translation, stage, portion, inputs, flags, ab_name, cd_name,
                             sum_name)) {
        if (translation->signed_exact) {
            signed_portion(translation, stage, portion, inputs, flags, ab_name, cd_name, sum_name);
            return;
        }
        approximate(translation->program, WL_XBOX_PSH_APPROX_SIGNED_CLAMPED);
    }
    /* dot products of a register: made again from what the register came from,
    in the alpha half (register_dot), first; else as below */
    for (index = 0; portion == _portion_color && index < 2; index++) {
        unsigned long x_input = (inputs >> (24 - 16 * index)) & 0xff,
                      y_input = (inputs >> (16 - 16 * index)) & 0xff;
        unsigned long own = index ? cd_name : ab_name;
        struct operand x, y;

        if (g_regdot_old || !(flags & (index ? 0x01u : 0x02u)) ||
            (name_of(own) < 0 && name_of(sum_name) < 0))
            continue;
        x = register_operand(translation, x_input & 0x0f, (x_input & 0x10) != 0, portion, stage);
        y = register_operand(translation, y_input & 0x0f, (y_input & 0x10) != 0, portion, stage);
        if ((!broadcastable(&x) || !broadcastable(&y)) &&
            !dot_unavailable(translation, (x_input << 8) | y_input, stage))
            signed_dot[index] = register_dot(translation, stage, index, inputs, flags, sum_name,
                                             &signed_results[index], &signed_temporaries[index]);
    }
    /* signed dot products, of values a swap or selection reaches: first, as
    their stages come before any this combiner stage queues */
    for (index = 0; portion == _portion_color && index < 2; index++) {
        unsigned long x_input = (inputs >> (24 - 16 * index)) & 0xff,
                      y_input = (inputs >> (16 - 16 * index)) & 0xff;
        unsigned long own = index ? cd_name : ab_name;
        struct operand x, y;
        int k;
        bool in_alpha;

        if (!(flags & (index ? 0x01u : 0x02u)) || signed_dot[index] ||
            (!mapping_signed((unsigned)(x_input & 0xe0), &k) &&
             !mapping_signed((unsigned)(y_input & 0xe0), &k)) ||
            dot_unavailable(translation, (x_input << 8) | y_input, stage))
            continue;
        /* (the last attempts: as the translation was before it had them, its
        inputs mapped as anywhere else) */
        if (translation->signed_dots < 0) {
            approximate(translation->program, WL_XBOX_PSH_APPROX_SDOT_CLAMPED);
            continue;
        }
        x = register_operand(translation, x_input & 0x0f, (x_input & 0x10) != 0, portion, stage);
        y = register_operand(translation, y_input & 0x0f, (y_input & 0x10) != 0, portion, stage);
        /* (a register's colour: as before, a dot product of a register, its
        signed inputs clamped) */
        if (!broadcastable(&x) || !broadcastable(&y)) {
            approximate(translation->program, WL_XBOX_PSH_APPROX_SDOT_REGISTER);
            continue;
        }
        if (name_of(own) < 0 && name_of(sum_name) < 0) {
            signed_dot[index] = true;
            signed_results[index] = zero;
            continue;
        }
        in_alpha = translation->signed_dots == 2 && name_of(own) >= 0 && !(flags & 0x38) &&
                   blue_read_later(translation, stage, name_of(own));
        signed_dot[index] =
            translation->signed_dots && !translation->economical &&
            (emit_signed_dot(translation, x, (unsigned)(x_input & 0xe0), y,
                             (unsigned)(y_input & 0xe0), in_alpha, &signed_results[index],
                             &signed_temporaries[index]) ||
             (in_alpha && emit_signed_dot(translation, x, (unsigned)(x_input & 0xe0), y,
                                          (unsigned)(y_input & 0xe0), false, &signed_results[index],
                                          &signed_temporaries[index])));
        /* (else as before: of 0, 1/2 or 1, its signed inputs clamped to [0, 1],
        as a register's are; of anything else 1, as a dot product of the
        register a mapping would take) */
        if (!signed_dot[index] &&
            (translation->economical || x.kind > _kind_half || y.kind > _kind_half)) {
            signed_dot[index] = true;
            signed_results[index] = one;
            approximate(translation->program, WL_XBOX_PSH_APPROX_SDOT);
        } else if (!signed_dot[index]) {
            approximate(translation->program, WL_XBOX_PSH_APPROX_SDOT_CLAMPED);
        }
    }
    if (translation->folding)
        inputs_folding(inputs, flags, portion, ab_name, cd_name, sum_name, folding);
    else
        memset(folding, 0, sizeof(folding));
    for (index = 0; index < 4; index++) {
        unsigned long input = (inputs >> (24 - 8 * index)) & 0xff;
        int earlier;

        if (signed_dot[index / 2]) {
            inputs_mapped[index] = index & 1 ? one : signed_results[index / 2];
            temporaries[index] = -1;
            continue;
        }
        if (translation->prune &&
            product_pruned(state, inputs, flags, index / 2, portion)) {
            approximate(translation->program, WL_XBOX_PSH_APPROX_PRUNED);
            inputs_mapped[index] = zero;
            temporaries[index] = -1;
            continue;
        }
        /* (an input given twice is mapped once) */
        for (earlier = 0; earlier < index; earlier++) {
            if (!signed_dot[earlier / 2] && ((inputs >> (24 - 8 * earlier)) & 0xff) == input &&
                folding[earlier] == folding[index])
                break;
        }
        if (earlier < index) {
            inputs_mapped[index] = inputs_mapped[earlier];
            temporaries[index] = -1;
        } else {
            inputs_mapped[index] = combiner_input(translation, input, portion, stage,
                                                  folding[index], &temporaries[index]);
        }
    }
    /* dot products: into a register of their own (emit_dot), then a
product with 1 */
    memcpy(dot_operands, inputs_mapped, sizeof(dot_operands));
    /* (one nothing reads, neither its own output nor the sum: 0) */
    if (portion == _portion_color && (flags & 0x02) && !signed_dot[0] && name_of(ab_name) < 0 &&
        name_of(sum_name) < 0) {
        inputs_mapped[0] = zero;
        inputs_mapped[1] = one;
    } else if (portion == _portion_color && (flags & 0x02) && !signed_dot[0]) {
        dot_unlit[0] = dot_unavailable(translation, inputs >> 16, stage);
        inputs_mapped[0] = dot_unlit[0] ? one
                                        : emit_dot(translation, _portion_color, inputs_mapped[0],
                                                   inputs_mapped[1],
                                                   !dot_blue_read(translation, stage, ab_name,
                                                                  sum_name),
                                                   &dot_temporaries[0]);
        inputs_mapped[1] = one;
    }
    if (portion == _portion_color && (flags & 0x01) && !signed_dot[1] && name_of(cd_name) < 0 &&
        name_of(sum_name) < 0) {
        inputs_mapped[2] = zero;
        inputs_mapped[3] = one;
    } else if (portion == _portion_color && (flags & 0x01) && !signed_dot[1]) {
        dot_unlit[1] = dot_unavailable(translation, inputs, stage);
        inputs_mapped[2] = dot_unlit[1] ? one
                                        : emit_dot(translation, _portion_color, inputs_mapped[2],
                                                   inputs_mapped[3],
                                                   !dot_blue_read(translation, stage, cd_name,
                                                                  sum_name),
                                                   &dot_temporaries[1]);
        inputs_mapped[3] = one;
    }
    if (portion == _portion_color) {
        /* (what the colour half's outputs are, for the alpha half's reads of
        their blue: a product, or a sum of two, not a mux) */
        if (name_of(ab_name) >= 0) {
            if ((flags & 0x02) && !dot_unlit[0] && !signed_dot[0])
                blue_recipe_dot(translation, ab_name, dot_operands[0], dot_operands[1], flags);
            else
                blue_recipe_set(translation, ab_name, 1, &inputs_mapped[0], &inputs_mapped[1],
                                flags);
        }
        if (name_of(cd_name) >= 0) {
            if ((flags & 0x01) && !dot_unlit[1] && !signed_dot[1])
                blue_recipe_dot(translation, cd_name, dot_operands[2], dot_operands[3], flags);
            else
                blue_recipe_set(translation, cd_name, 1, &inputs_mapped[2], &inputs_mapped[3],
                                flags);
        }
        if (name_of(sum_name) >= 0) {
            struct operand x[2], y[2];

            /* (in the order the sum makes them, below) */
            int first = sum_first(inputs_mapped) == 2 ? 2 : 0;

            x[0] = inputs_mapped[first];
            y[0] = inputs_mapped[first + 1];
            x[1] = inputs_mapped[2 - first];
            y[1] = inputs_mapped[3 - first];
            if (flags & 0x04)
                blue_recipe_forget(translation, sum_name);
            else
                blue_recipe_set(translation, sum_name, 2, x, y, flags);
        }
        /* a colour read later only as the alpha half's blue, which its
        products make again there: not made (elided) */
        for (index = 0; index < 3; index++) {
            unsigned long *name = index == 0 ? &ab_name : index == 1 ? &cd_name : &sum_name;
            struct operand *location;

            if (name_of(*name) < 0 || !translation->blue[name_of(*name)].valid ||
                color_read_later(translation, stage, name_of(*name)))
                continue;
            location = &translation->names[_portion_color][name_of(*name)];
            if (location->kind == _kind_register)
                translation->released[location_pool(_portion_color, location)][location->index]++;
            *location = zero;
            translation->elided[name_of(*name)] = true;
            *name = 0;
        }
    }
    /* what the writes after the sum still read: A and B for A*B's own
    output, C and D for C*D's */
    later_count = 0;
    if (name_of(ab_name) >= 0) {
        later[later_count++] = inputs_mapped[0];
        later[later_count++] = inputs_mapped[1];
    }
    if (name_of(cd_name) >= 0) {
        later[later_count++] = inputs_mapped[2];
        later[later_count++] = inputs_mapped[3];
    }

    /* a sum of products of values the same in every channel, one of them a
    register's alpha, that the alpha half reads the blue of later: made in
    the alpha half too, a copy for those reads (blue_copy), freed after the
    last */
    if (portion == _portion_color && translation->signed_dots == 2 && name_of(sum_name) >= 0 &&
        !(flags & 0x07) && blue_read_later(translation, stage, name_of(sum_name)) &&
        !blue_read_now(translation, stage, name_of(sum_name))) {
        bool all_uniform = true, alpha_register = false;
        int first, reg;

        for (index = 0; index < 4; index++) {
            all_uniform = all_uniform && uniform(&inputs_mapped[index]) &&
                          inputs_mapped[index].kind != _kind_product;
            alpha_register = alpha_register || (inputs_mapped[index].kind == _kind_register &&
                                                inputs_mapped[index].channel == _channel_alpha);
        }
        /* (the order the sum makes them in: a negative product second, one
        with a mapping first) */
        first = sum_first(inputs_mapped);
        if (all_uniform && alpha_register && first >= 0 &&
            (reg = register_allocate(translation, _portion_alpha)) >= 0) {
            emit_product(translation, _portion_alpha, alpha_form(inputs_mapped[first]),
                         alpha_form(inputs_mapped[first + 1]), zero, 0, reg);
            emit_product(translation, _portion_alpha, alpha_form(inputs_mapped[2 - first]),
                         alpha_form(inputs_mapped[3 - first]),
                         operand(_kind_register, (unsigned char)reg, _channel_natural), flags,
                         reg);
            translation->blue_copy[name_of(sum_name)] = (unsigned char)(reg + 1);
            /* (a colour read later only through its blue: the copy alone) */
            if (!color_read_later(translation, stage, name_of(sum_name))) {
                struct operand *location = &translation->names[_portion_color][name_of(sum_name)];

                if (location->kind == _kind_register)
                    translation->released[location_pool(_portion_color, location)]
                                         [location->index]++;
                *location = zero;
                blue_recipe_forget(translation, sum_name);
                sum_name = 0;
            }
        }
    }
    if (name_of(sum_name) >= 0) {
        struct operand ab_value, cd_value;
        bool ab_folds = product_operand(inputs_mapped[0], inputs_mapped[1], &ab_value);
        bool cd_folds = product_operand(inputs_mapped[2], inputs_mapped[3], &cd_value);
        bool same = !memcmp(&inputs_mapped[0], &inputs_mapped[2], 2 * sizeof(inputs_mapped[0]));

        if ((flags & 0x04) && same) {
            /* (a choice of one product and itself: the product) */
            dest = output_register(translation, portion, sum_name, later, later_count);
            if (dest >= 0)
                emit_product(translation, portion, inputs_mapped[0], inputs_mapped[1], zero, flags,
                             dest);
            sum_name = 0;
        } else if (!(flags & 0x38) && !(flags & 0x04) && ab_folds && cd_folds &&
                   (ab_value.kind == _kind_zero || cd_value.kind == _kind_zero) &&
                   aliasable(ab_value.kind == _kind_zero ? &cd_value : &ab_value, portion)) {
            /* (a value and nothing: the value) */
            name_alias(translation, portion, sum_name,
                       ab_value.kind == _kind_zero ? cd_value : ab_value);
            sum_name = 0;
        }
    }
    /* (the sum may order its products: the inputs as they were after it) */
    memcpy(sum_saved, inputs_mapped, sizeof(sum_saved));
    if (name_of(sum_name) >= 0) {
        if ((flags & 0x04) && mux_constant(translation, msb) >= 0) {
            /* (the mux by a constant: the product it chooses) */
            int first = mux_constant(translation, msb) ? 2 : 0;

            for (index = first; index < first + 2; index++) {
                if (inputs_mapped[index].negative)
                    approximate(translation->program, WL_XBOX_PSH_APPROX_MUX_NEGATIVE);
            }
            dest = output_register(translation, portion, sum_name, later, later_count);
            if (dest >= 0)
                emit_product(translation, portion, inputs_mapped[first], inputs_mapped[first + 1],
                             zero, flags, dest);
        } else if (flags & 0x04) {
            /* the mux: CD where r0's alpha has its top bit set (1/2 or more,
            NV2A's MUX_MSB), else AB; with MUX_LSB its low bit, which no TEV
            stage reads but of a constant (the top bit's, approximated). TEV's
            compares add their c where they hold: CD where r0's alpha is above
            127/255, AB where 1/2 is above it (without a konst for 127/255, CD
            where it equals 1/2 and where it is above, in two). A compare has
            no bias or scale: the output's mapping is a stage after; a negative
            product clamps to 0 there */
            struct operand ab, cd, half = operand(_kind_half, 0, 0);
            struct operand parts[3][3];
            unsigned char compares[3];
            int ab_register = -1, cd_register = -1, sum = -1, part_count = 0, slot;
            struct operand chooser = translation->names[_portion_alpha][_name_r0];
            struct operation operation;
            bool cd_reads, ab_reads, chooser_reads, ab_first, own_sum = false;
            int lsb_register;

            for (index = 0; index < 4; index++) {
                if (inputs_mapped[index].negative)
                    approximate(translation->program, WL_XBOX_PSH_APPROX_MUX_NEGATIVE);
            }
            lsb_register = !msb && !g_signed_old ? mux_low_bit(translation) : -1;
            if (!msb && lsb_register < 0)
                approximate(translation->program, WL_XBOX_PSH_APPROX_MUX_LSB);
            if (lsb_register >= 0)
                chooser = operand(_kind_register, (unsigned char)lsb_register,
                                  portion == _portion_color ? _channel_alpha : _channel_natural);
            else if (portion == _portion_color && chooser.kind >= _kind_register)
                chooser.channel =
                    chooser.channel == _channel_blue ? _channel_blue_all : _channel_alpha;
            if (!product_operand(inputs_mapped[0], inputs_mapped[1], &ab)) {
                ab_register = register_allocate(translation, portion);
                if (ab_register < 0)
                    ab_register = mux_product_register(portion, inputs_mapped, 0,
                                                       temporaries, &chooser, later, later_count);
                if (ab_register < 0) {
                    fail(translation, "no free register");
                    return;
                }
                emit_product(translation, portion, inputs_mapped[0], inputs_mapped[1], zero, 0,
                             ab_register);
                ab = operand(_kind_register, (unsigned char)ab_register, _channel_natural);
            }
            if (!product_operand(inputs_mapped[2], inputs_mapped[3], &cd)) {
                cd_register = register_allocate(translation, portion);
                if (cd_register < 0)
                    cd_register = mux_product_register(portion, inputs_mapped, 2,
                                                       temporaries, &chooser, later, later_count);
                if (cd_register < 0) {
                    fail(translation, "no free register");
                    return;
                }
                emit_product(translation, portion, inputs_mapped[2], inputs_mapped[3], zero, 0,
                             cd_register);
                cd = operand(_kind_register, (unsigned char)cd_register, _channel_natural);
            }
            /* (the inputs' own registers are done with, if nothing after
            reads them: but a product that is its input's register (times 1)
            reads it in the compares, and keeps it to the end) */
            if (!later_count) {
                for (index = 0; index < 4; index++) {
                    if (temporaries[index] >= 0 && !g_negmap_old &&
                        (operand_reads(&ab, portion, temporaries[index], portion) ||
                         operand_reads(&cd, portion, temporaries[index], portion)))
                        continue;
                    register_free(translation, portion, temporaries[index]);
                    temporaries[index] = -1;
                }
            }
            dest = output_register(translation, portion, sum_name, later, later_count);
            if (dest < 0)
                return;
            if (lsb_register >= 0) {
                /* (by the low bit: TEV's lerp of CD and AB by 1 where the bit is
                0, else 0, mux_low_bit) */
                operation = operation_new(dest);
                operation.in[0] = cd;
                operation.in[1] = ab;
                operation.in[2] = chooser;
                output_mapping(&operation, flags);
                emit(translation, portion, &operation);
                translation->released[_portion_alpha][lsb_register]++;
            } else if (!translation->mux_mode) {
                /* (the last attempts: a blend of the two by r0's alpha, as the
                translation made it before) */
                approximate(translation->program, WL_XBOX_PSH_APPROX_MUX_BLEND);
                operation = operation_new(dest);
                operation.in[0] = ab;
                operation.in[1] = cd;
                operation.in[2] = chooser;
                output_mapping(&operation, flags);
                emit(translation, portion, &operation);
            } else {
                /* the compares, each {a, b, c}: the first's d 0, each next's the
                sum so far, the last's result in dest. The sum goes where the
                later compares do not read: dest, CD's parts first or AB's; else
                the register of the first part's product; else a register of its
                own */
                slot = translation->mux_mode == 2
                           ? wl_tev_konst_slot(&translation->program->tev, 0x7F7F7F7Fu)
                           : -1;
                chooser_reads = operand_reads(&chooser, portion, dest, portion);
                cd_reads = operand_reads(&cd, portion, dest, portion);
                ab_reads = operand_reads(&ab, portion, dest, portion);
                ab_first = false;
                if (!chooser_reads && !ab_reads && !(slot < 0 && cd_reads)) {
                    sum = dest;
                } else if (!chooser_reads && !cd_reads) {
                    sum = dest;
                    ab_first = true;
                } else if (slot >= 0 && cd_register >= 0) {
                    sum = cd_register;
                } else if (ab_register >= 0) {
                    sum = ab_register;
                    ab_first = true;
                } else if ((sum = register_allocate(translation, portion)) >= 0) {
                    own_sum = true;
                } else {
                    fail(translation, "no free register");
                    return;
                }
                if (ab_first) {
                    parts[part_count][0] = half;
                    parts[part_count][1] = chooser;
                    parts[part_count][2] = ab;
                    compares[part_count++] = _compare_greater;
                }
                parts[part_count][0] = chooser;
                parts[part_count][1] = slot >= 0 ? operand(_kind_konst, (unsigned char)slot,
                                                           _channel_natural)
                                                 : half;
                parts[part_count][2] = cd;
                compares[part_count++] = _compare_greater;
                if (slot < 0) {
                    parts[part_count][0] = chooser;
                    parts[part_count][1] = half;
                    parts[part_count][2] = cd;
                    compares[part_count++] = _compare_equal;
                }
                if (!ab_first) {
                    parts[part_count][0] = half;
                    parts[part_count][1] = chooser;
                    parts[part_count][2] = ab;
                    compares[part_count++] = _compare_greater;
                }
                for (index = 0; index < part_count; index++) {
                    operation = operation_new(index < part_count - 1 ? sum : dest);
                    operation.compare = compares[index];
                    operation.in[0] = parts[index][0];
                    operation.in[1] = parts[index][1];
                    operation.in[2] = parts[index][2];
                    operation.in[3] =
                        index ? operand(_kind_register, (unsigned char)sum, _channel_natural)
                              : zero;
                    emit(translation, portion, &operation);
                }
                /* (the output's mapping, which a compare has not, after) */
                if (flags & 0x38) {
                    operation = operation_new(dest);
                    operation.in[3] =
                        operand(_kind_register, (unsigned char)dest, _channel_natural);
                    output_mapping(&operation, flags);
                    emit(translation, portion, &operation);
                }
                if (own_sum)
                register_free(translation, portion, sum);
            }
            register_free(translation, portion, ab_register);
            register_free(translation, portion, cd_register);
        } else {
            struct operand ab;
            int ab_register = -1;
            unsigned mapping = flags & 0x38;
            bool ab_negative = (inputs_mapped[0].negative ^ inputs_mapped[1].negative) &&
                               inputs_mapped[0].kind != _kind_zero &&
                               inputs_mapped[1].kind != _kind_zero;
            bool cd_negative = (inputs_mapped[2].negative ^ inputs_mapped[3].negative) &&
                               inputs_mapped[2].kind != _kind_zero &&
                               inputs_mapped[3].kind != _kind_zero;

            /* (a negative product is the one subtracted: second; both
            negative, the sum is below 0, which clamps to 0) */
            if (ab_negative && cd_negative) {
                inputs_mapped[0] = inputs_mapped[2] = zero;
            } else if (ab_negative ||
                       (!cd_negative && (inputs_mapped[2].mapping || inputs_mapped[3].mapping))) {
                /* (a product with a mapping is made alone, first:
                emit_negated_product) */
                struct operand swap[2];

                memcpy(swap, inputs_mapped, sizeof(swap));
                memcpy(inputs_mapped, inputs_mapped + 2, sizeof(swap));
                memcpy(inputs_mapped + 2, swap, sizeof(swap));
            }

            struct operand half_x, half_y, lerp_c, cd_value;
            bool specials = special(&inputs_mapped[0]) || special(&inputs_mapped[1]) ||
                            special(&inputs_mapped[2]) || special(&inputs_mapped[3]);

            if (specials && product_operand(inputs_mapped[2], inputs_mapped[3], &cd_value) &&
                cd_value.kind == _kind_zero &&
                special_composes(&inputs_mapped[0], &inputs_mapped[1], mapping)) {
                /* (A*B + 0: A*B, mapped) */
                dest = output_register(translation, portion, sum_name, later, later_count);
                if (dest >= 0)
                    emit_product(translation, portion, inputs_mapped[0], inputs_mapped[1], zero,
                                 flags, dest);
            } else if (!specials && half_pair(inputs_mapped, &half_x, &half_y)) {
                /* (x/2 + y/2: TEV's blend of the two, by a half) */
                struct operation operation;

                dest = output_register(translation, portion, sum_name, later, later_count);
                if (dest >= 0) {
                    operation = operation_new(dest);
                    operation.in[0] = half_x;
                    operation.in[1] = half_y;
                    operation.in[2] = operand(_kind_half, 0, 0);
                    output_mapping(&operation, flags);
                    emit(translation, portion, &operation);
                }
            } else if (!specials && lerp_pair(inputs_mapped, &half_x, &half_y, &lerp_c)) {
                /* ((1 - x) p + x q: TEV's own lerp) */
                struct operation operation;

                dest = output_register(translation, portion, sum_name, later, later_count);
                if (dest >= 0) {
                    operation = operation_new(dest);
                    operation.in[0] = half_x;
                    operation.in[1] = half_y;
                    operation.in[2] = lerp_c;
                    output_mapping(&operation, flags);
                    emit(translation, portion, &operation);
                }
            } else if (!memcmp(&inputs_mapped[0], &inputs_mapped[2],
                               2 * sizeof(inputs_mapped[0])) &&
                       (mapping == 0 || mapping == 0x10 || mapping == 0x30)) {
                /* (A*B + A*B: A*B twice) */
                dest = output_register(translation, portion, sum_name, later, later_count);
                if (dest >= 0) {
                    emit_product(translation, portion, inputs_mapped[0], inputs_mapped[1], zero,
                                 (flags & ~0x38u) | (mapping == 0      ? 0x10u
                                                     : mapping == 0x10 ? 0x20u
                                                                       : 0x00u),
                                 dest);
                }
            } else if (product_operand(inputs_mapped[0], inputs_mapped[1], &ab)) {
                /* (A*B is a value as it is: the sum's d) */
                dest = output_register(translation, portion, sum_name, later, later_count);
                if (dest >= 0)
                    emit_product(translation, portion, inputs_mapped[2], inputs_mapped[3], ab,
                                 flags, dest);
            } else if ((ab_register = register_allocate(translation, portion)) >= 0) {
                emit_product(translation, portion, inputs_mapped[0], inputs_mapped[1], zero, 0,
                             ab_register);
                dest = output_register(translation, portion, sum_name, later, later_count);
                if (dest >= 0) {
                    emit_product(
                        translation, portion, inputs_mapped[2], inputs_mapped[3],
                        operand(_kind_register, (unsigned char)ab_register, _channel_natural),
                        flags, dest);
                }
                register_free(translation, portion, ab_register);
            } else {
                /* (no register for A*B: it goes to the sum's own, which C and
                D must not read) */
                struct operand sum_later[2];

                sum_later[0] = inputs_mapped[2];
                sum_later[1] = inputs_mapped[3];
                dest = output_register(translation, portion, sum_name, later, later_count);
                if (dest < 0)
                    return;
                if (operand_reads(&sum_later[0], portion, dest, portion) ||
                    operand_reads(&sum_later[1], portion, dest, portion)) {
                    fail(translation, "no free register");
                    return;
                }
                emit_product(translation, portion, inputs_mapped[0], inputs_mapped[1], zero, 0,
                             dest);
                emit_product(translation, portion, inputs_mapped[2], inputs_mapped[3],
                             operand(_kind_register, (unsigned char)dest, _channel_natural), flags,
                             dest);
            }
        }
    }
    memcpy(inputs_mapped, sum_saved, sizeof(sum_saved));
    /* a product of values the same in every channel, one of them a
    register's alpha (a signed dot product made there, for the alpha half's
    reads of its blue): made in the alpha half, the colour standing for that
    register's alpha, unless this combiner stage's alpha portion reads the
    blue it had */
    for (index = 0;
         portion == _portion_color && (translation->signed_dots == 2 || translation->uniform_in_alpha) &&
         index < 2;
         index++) {
        unsigned long *name = index ? &cd_name : &ab_name;
        struct operand x = inputs_mapped[2 * index], y = inputs_mapped[2 * index + 1];
        struct operand *location;
        int reg;

        if (name_of(*name) < 0 || (flags & (index ? 0x01u : 0x02u)) || !uniform(&x) ||
            !uniform(&y) ||
            !((x.kind == _kind_register && x.channel == _channel_alpha) ||
              (y.kind == _kind_register && y.channel == _channel_alpha) ||
              (translation->uniform_in_alpha && x.kind > _kind_half && y.kind > _kind_half)) ||
            blue_read_now(translation, stage, name_of(*name)) ||
            (reg = register_allocate(translation, _portion_alpha)) < 0)
            continue;
        emit_product(translation, _portion_alpha, alpha_form(x), alpha_form(y), zero, flags, reg);
        location = &translation->names[_portion_color][name_of(*name)];
        if (location->kind == _kind_register)
            translation->released[location_pool(_portion_color, location)][location->index]++;
        *location = operand(_kind_register, (unsigned char)reg, _channel_alpha);
        blue_recipe_forget(translation, *name);
        *name = 0;
    }
    /* a product that is an operand as it is, unmapped, is that operand: the
    name stands for it, no stage made (a register's alpha too, for the
    colour: held in the alpha's pool) */
    if (!(flags & 0x38)) {
        struct operand value;

        if (name_of(ab_name) >= 0 && product_operand(inputs_mapped[0], inputs_mapped[1], &value) &&
            aliasable(&value, portion)) {
            name_alias(translation, portion, ab_name, value);
            ab_name = 0;
        }
        if (name_of(cd_name) >= 0 && product_operand(inputs_mapped[2], inputs_mapped[3], &value) &&
            aliasable(&value, portion)) {
            name_alias(translation, portion, cd_name, value);
            cd_name = 0;
        }
    }
    /* A*B, then C*D, or C*D first when A*B has no register to go to and
    C*D can go over its name's own (A and B not reading it) */
    {
        bool cd_first = false;

        if (name_of(ab_name) >= 0 && name_of(cd_name) >= 0 &&
            !register_available(translation, portion) &&
            !in_place(translation, portion, ab_name, &inputs_mapped[2], 2)) {
            cd_first = in_place(translation, portion, cd_name, inputs_mapped, 2);
        }
        if (cd_first) {
            dest = output_register(translation, portion, cd_name, inputs_mapped, 2);
            if (dest >= 0)
                emit_product(translation, portion, inputs_mapped[2], inputs_mapped[3], zero, flags,
                             dest);
            cd_name = 0;
        }
        if (name_of(ab_name) >= 0) {
            /* (C and D are still to be read) */
            dest = output_register(translation, portion, ab_name, &inputs_mapped[2],
                                   name_of(cd_name) >= 0 ? 2 : 0);
            if (dest >= 0)
                emit_product(translation, portion, inputs_mapped[0], inputs_mapped[1], zero, flags,
                             dest);
        }
        if (name_of(cd_name) >= 0) {
            dest = output_register(translation, portion, cd_name, inputs_mapped, 0);
            if (dest >= 0)
                emit_product(translation, portion, inputs_mapped[2], inputs_mapped[3], zero, flags,
                             dest);
        }
    }
    for (index = 0; index < 4; index++)
        register_free(translation, portion, temporaries[index]);
    register_free(translation, portion, dot_temporaries[0]);
    register_free(translation, portion, dot_temporaries[1]);
    /* (a signed dot product in an alpha, which the colour's queued
    operations may still read: free once they are TEV stages) */
    for (index = 0; index < 2; index++) {
        if (signed_temporaries[index] < 0)
            continue;
        if (signed_results[index].channel == _channel_alpha)
            translation->released[_portion_alpha][signed_temporaries[index]]++;
        else
            register_free(translation, _portion_color, signed_temporaries[index]);
    }
}

/* ---------- stages */

static unsigned char input_code(const struct operand *value, int portion) {
    static const unsigned char color_registers[4] = {WL_TEV_CC_CPREV, WL_TEV_CC_C0, WL_TEV_CC_C1,
                                                     WL_TEV_CC_C2};
    static const unsigned char alpha_registers[4] = {WL_TEV_CC_APREV, WL_TEV_CC_A0, WL_TEV_CC_A1,
                                                     WL_TEV_CC_A2};
    static const unsigned char alpha_half_registers[4] = {WL_TEV_CA_APREV, WL_TEV_CA_A0,
                                                          WL_TEV_CA_A1, WL_TEV_CA_A2};

    if (portion == _portion_color) {
        switch (value->kind) {
        case _kind_one:
            return WL_TEV_CC_ONE;
        case _kind_half:
            return WL_TEV_CC_HALF;
        case _kind_register:
            return value->channel == _channel_alpha ? alpha_registers[value->index & 3]
                                                    : color_registers[value->index & 3];
        /* (the blue everywhere: the alpha, which table 3 makes the blue) */
        case _kind_texture:
            return value->channel == _channel_alpha || value->channel == _channel_blue_all
                       ? WL_TEV_CC_TEXA
                       : WL_TEV_CC_TEXC;
        case _kind_ras:
            return value->channel == _channel_alpha || value->channel == _channel_blue_all
                       ? WL_TEV_CC_RASA
                       : WL_TEV_CC_RASC;
        case _kind_konst:
            return WL_TEV_CC_KONST;
        default:
            return WL_TEV_CC_ZERO;
        }
    }
    switch (value->kind) {
    case _kind_one:
    case _kind_half:
    case _kind_konst:
        return WL_TEV_CA_KONST;
    case _kind_register:
        return alpha_half_registers[value->index & 3];
    case _kind_texture:
        return WL_TEV_CA_TEXA;
    case _kind_ras:
        return WL_TEV_CA_RASA;
    default:
        return WL_TEV_CA_ZERO;
    }
}

static void operation_resources(const struct operation *operation, int portion,
                                WlTevNeeds *resources) {
    int index;

    wl_tev_needs_clear(resources);
    for (index = 0; index < 4; index++)
        resources_add(resources, &operation->in[index], portion);
}

static void stage_half(WlTevStage *stage, const struct operation *operation, int portion) {
    unsigned char in[4];
    int index;

    for (index = 0; index < 4; index++)
        in[index] = input_code(&operation->in[index], portion);
    (portion == _portion_color ? wl_tev_stage_color : wl_tev_stage_alpha)(
        stage, in[0], in[1], in[2], in[3],
        operation->compare == _compare_greater
            ? (portion == _portion_color ? WL_TEV_COMP_R8_GT : WL_TEV_COMP_A8_GT)
        : operation->compare == _compare_equal
            ? (portion == _portion_color ? WL_TEV_COMP_R8_EQ : WL_TEV_COMP_A8_EQ)
        : operation->subtract ? WL_TEV_SUB
                              : WL_TEV_ADD,
        operation->bias, operation->scale, !operation->unclamped, operation->dest);
}

/* a TEV stage of a colour operation, an alpha one or both (a half with
nothing to do keeps PREV as it is) */
static bool stage_append(struct translation *translation, const struct operation *color,
                         const struct operation *alpha) {
    WlTevStage *stage = wl_tev_add_stage(&translation->program->tev);
    WlTevNeeds resources, other;

    if (!stage) {
        fail(translation, "more than 16 stages");
        return false;
    }
    wl_tev_needs_clear(&resources);
    if (color)
        operation_resources(color, _portion_color, &resources);
    if (alpha) {
        operation_resources(alpha, _portion_alpha, &other);
        wl_tev_needs_merge(&resources, &other);
    }
    wl_tev_stage_set_needs(stage, &resources);
    if (color)
        stage_half(stage, color, _portion_color);
    if (alpha)
        stage_half(stage, alpha, _portion_alpha);
    return true;
}

/* whether a colour operation reads a register's alpha */
static bool color_reads_alpha(const struct operation *operation, int reg) {
    int index;

    for (index = 0; index < 4; index++) {
        if (operand_reads(&operation->in[index], _portion_color, reg, _portion_alpha))
            return true;
    }
    return false;
}

/* whether the alpha operation `alpha` may be made now, with the colour one
`with` (an index, or -1) beside it: every colour operation queued before it
that reads the alpha it writes made already, or beside it (TEV reads a
stage's inputs before it writes) */
static bool alpha_ready(const struct translation *translation, unsigned color, int with,
                        const struct operation *alpha) {
    unsigned index;

    for (index = color; index < translation->queue_count[_portion_color]; index++) {
        const struct operation *reader = &translation->queue[_portion_color][index];

        if ((int)index != with && reader->sequence < alpha->sequence &&
            color_reads_alpha(reader, alpha->dest))
            return false;
    }
    return true;
}

/* whether the colour operation `color_operation` may be made now: every
alpha operation queued before it that writes an alpha it reads made
already, in an earlier stage */
static bool color_ready(const struct translation *translation, unsigned alpha,
                        const struct operation *color_operation) {
    unsigned index;

    for (index = alpha; index < translation->queue_count[_portion_alpha]; index++) {
        const struct operation *writer = &translation->queue[_portion_alpha][index];

        if (writer->sequence < color_operation->sequence &&
            color_reads_alpha(color_operation, writer->dest))
            return false;
    }
    return true;
}

/* this combiner stage's operations into TEV stages: the colour's and the
alpha's side by side where their textures and colours agree, the shorter
list's at the end of the longer's (so the alpha's last writes, PREV's in the
final combiner, land no earlier than the colour's last reads of them); where
the two cannot share a stage, the colour's goes first. What the order they
were queued in says of an alpha written and read as the colour's input
holds: a colour operation queued before the alpha one that writes what it
reads is made no later, one queued after it later (else the one queued
first goes alone) */
static void queues_flush(struct translation *translation) {
    unsigned color = 0, alpha = 0;
    int portion, reg;

    while (color < translation->queue_count[_portion_color] ||
           alpha < translation->queue_count[_portion_alpha]) {
        unsigned color_left = translation->queue_count[_portion_color] - color;
        unsigned alpha_left = translation->queue_count[_portion_alpha] - alpha;
        const struct operation *color_operation = color_left >= alpha_left && color_left
                                                      ? &translation->queue[_portion_color][color]
                                                      : NULL;
        const struct operation *alpha_operation = alpha_left >= color_left && alpha_left
                                                      ? &translation->queue[_portion_alpha][alpha]
                                                      : NULL;

        if (color_operation && alpha_operation) {
            WlTevNeeds color_resources, alpha_resources;

            operation_resources(color_operation, _portion_color, &color_resources);
            operation_resources(alpha_operation, _portion_alpha, &alpha_resources);
            if (!wl_tev_needs_merge(&color_resources, &alpha_resources))
                alpha_operation = NULL;
        }
        if (color_operation && !color_ready(translation, alpha, color_operation))
            color_operation = NULL;
        if (alpha_operation &&
            !alpha_ready(translation, color, color_operation ? (int)color : -1, alpha_operation))
            alpha_operation = NULL;
        if (!color_operation && !alpha_operation) {
            /* (the one queued first: always ready) */
            const struct operation *next_color =
                color_left ? &translation->queue[_portion_color][color] : NULL;
            const struct operation *next_alpha =
                alpha_left ? &translation->queue[_portion_alpha][alpha] : NULL;

            if (next_color && (!next_alpha || next_color->sequence < next_alpha->sequence))
                color_operation = next_color;
            else
                alpha_operation = next_alpha;
        }
        if (!stage_append(translation, color_operation, alpha_operation))
            return;
        if (color_operation)
            color++;
        if (alpha_operation)
            alpha++;
    }
    translation->sequence = 0;
    for (portion = 0; portion < NUMBER_OF_PORTIONS; portion++) {
        translation->queue_count[portion] = 0;
        for (reg = 0; reg < 4; reg++) {
            while (translation->released[portion][reg]) {
                translation->released[portion][reg]--;
                register_free(translation, portion, reg);
            }
        }
    }
}

/* ---------- the final combiner */

static struct operand final_input(struct translation *translation, unsigned long input,
                                  int portion) {
    struct operand value =
        register_operand(translation, input & 0x0f, (input & 0x10) != 0, portion, -1);

    if (input & 0x20)
        value.invert = 1;
    return folded(value);
}

/* the names the final combiner's colour still reads through its inputs
`abcd` (those made already marked 0x80), but for the input at `skip` (a
shift: the product or sum being made), directly or through the product E*F
or the sum v1 + r0 */
static unsigned final_color_reads(uint32_t abcd, uint32_t efg, int skip) {
    unsigned reads = 0;
    int shift, name;

    for (shift = 0; shift < 32; shift += 8) {
        unsigned long input = (abcd >> shift) & 0xff;

        if ((input & 0x80) || shift == skip)
            continue;
        if ((input & 0x0f) == _register_ef_product) {
            if ((name = name_of((efg >> 24) & 0x0f)) >= 0)
                reads |= 1u << name;
            if ((name = name_of((efg >> 16) & 0x0f)) >= 0)
                reads |= 1u << name;
        } else if ((input & 0x0f) == _register_v1r0_sum) {
            reads |= 1u << _name_v1 | 1u << _name_r0;
        } else if ((name = name_of(input & 0x0f)) >= 0) {
            reads |= 1u << name;
        }
    }
    return reads;
}

/* A register for the final combiner's product or sum: a free one, or else
one that holds only names the rest of the final combiner does not read
(`reads`): the product's own inputs among them, as TEV reads a stage's
inputs before it writes (E*F into E's register, say, when nothing else reads
E). -1 when there is none. */
static int final_register(struct translation *translation, unsigned reads) {
    int reg = register_allocate(translation, _portion_color), candidate, name;

    if (reg >= 0)
        return reg;
    for (candidate = 0; candidate < 4; candidate++) {
        unsigned held = 0, holders = 0;

        for (name = 0; name < NUMBER_OF_NAMES; name++) {
            const struct operand *location = &translation->names[_portion_color][name];

            if (location->kind == _kind_register && location->index == candidate &&
                location_pool(_portion_color, location) == _portion_color) {
                held |= 1u << name;
                holders++;
            }
        }
        if (held == 0 || (held & reads) != 0 ||
            translation->pools[_portion_color].holders[candidate] != holders)
            continue;
        /* (the names' holds on it pass to the value made: read no more) */
        for (name = 0; name < NUMBER_OF_NAMES; name++) {
            if (held & (1u << name))
                translation->names[_portion_color][name] = zero;
        }
        return candidate;
    }
    return -1;
}

/* The final combiner's V1R0_SUM without CLAMP_SUM (PSFinalCombinerInputsEFG's
setting 0x80 clear): v1 + r0 up to 2 (XDK 3911 help, "PSFinalCombinerInputsEFG";
each of v1 and r0 clamped to [0, 1] before the sum). The sum matters unclamped
only where it is the lerp's B or C alone, identity-mapped: as D the result is
clamped to 1 whatever it adds, an inverted input is clamped before it is
inverted, and B and C both the sum add it whole (as D). There it cannot be one
of TEV's a, b and c, unsigned 8-bit (RVL SDK GX.pdf 9.5 p94; d alone is the
signed 10-bit input), so the lerp is made with r0 in its place, unclamped, and
v1's term added in a second stage. The shift of that input (its byte's
mapping 0: an inverted input's sum is clamped as before), -1 for none (or with
wl_xbox_psh_set_sum_clamp_old: the sum always clamped). */
static bool g_sum_clamp_old;

void wl_xbox_psh_set_sum_clamp_old(bool old) {
    g_sum_clamp_old = old;
}

static int sum_split_at(uint32_t abcd, unsigned long settings) {
    bool b_sum = ((abcd >> 16) & 0x2f) == _register_v1r0_sum, c_sum = ((abcd >> 8) & 0x2f) == _register_v1r0_sum;

    if (g_sum_clamp_old || (settings & 0x80) || ((abcd >> 24) & 0x2f) == _register_v1r0_sum || b_sum == c_sum)
        return -1;
    return b_sum ? 16 : 8;
}

static void final_combiner(struct translation *translation) {
    const uint32_t *state = translation->state;
    uint32_t abcd = state[WL_XBOX_PSH_FINAL_INPUTS_ABCD];
    uint32_t efg = state[WL_XBOX_PSH_FINAL_INPUTS_EFG];
    unsigned long settings = efg & 0xff;
    struct operand a, b, c, d, g;
    struct operation color, alpha;
    unsigned long input;
    int shift, split = sum_split_at(abcd, settings);
    bool split_b = split == 16;

    /* (the unclamped sum as A, above 1 a negative 1 - A: kept clamped, approximated) */
    if (!g_sum_clamp_old && !(settings & 0x80) && ((abcd >> 24) & 0x2f) == _register_v1r0_sum)
        approximate(translation->program, WL_XBOX_PSH_APPROX_FINAL_SUM);

    if (!abcd && !efg) {
        /* the result is r0 */
        color = operation_new(0);
        color.in[3] = translation->names[_portion_color][_name_r0];
        emit(translation, _portion_color, &color);
        alpha = operation_new(0);
        alpha.in[3] = translation->names[_portion_alpha][_name_r0];
        emit(translation, _portion_alpha, &alpha);
        queues_flush(translation);
        return;
    }
    /* (the sum's and the product's alpha is 0: the zero register's) */
    for (shift = 0; shift < 32; shift += 8) {
        input = (abcd >> shift) & 0xff;
        if (((input & 0x0f) == _register_v1r0_sum || (input & 0x0f) == _register_ef_product) &&
            (input & 0x10))
            abcd = (uint32_t)((abcd & ~(0xffUL << shift)) | ((input & 0x20UL) << shift));
    }
    /* the sum and the product the inputs name, first, where they are named */
    for (shift = 0; shift < 32; shift += 8) {
        input = (abcd >> shift) & 0x0f;
        if ((abcd >> shift) & 0x80)
            continue;
        if (input == _register_ef_product) {
            struct operand e = final_input(translation, (efg >> 24) & 0xff, _portion_color);
            struct operand f = final_input(translation, (efg >> 16) & 0xff, _portion_color);
            struct operand value;
            int reg;

            /* (a register as it is: read where it is) */
            if (product_operand(e, f, &value) && value.kind == _kind_register) {
                abcd = (uint32_t)((abcd & ~(0xffUL << shift)) |
                                  ((unsigned long)(0x80 | value.index |
                                                   (value.channel == _channel_alpha ? 0x10 : 0))
                                   << shift) |
                                  (((abcd >> shift) & 0x30UL) << shift));
                continue;
            }
            reg = final_register(translation, final_color_reads(abcd, efg, shift));
            if (reg < 0) {
                fail(translation, "no free register");
                return;
            }
            emit_product(translation, _portion_color, e, f, zero, 0, reg);
            /* (marked 0x80: the input is in reg now) */
            abcd = (uint32_t)((abcd & ~(0xffUL << shift)) | ((unsigned long)(0x80 | reg) << shift) |
                              (((abcd >> shift) & 0x30UL) << shift));
        } else if (input == _register_v1r0_sum && shift != split) {
            struct operand v1 =
                register_operand(translation, _register_v1, false, _portion_color, -1);
            struct operand r0 =
                register_operand(translation, _register_r0, false, _portion_color, -1);
            int reg = final_register(translation, final_color_reads(abcd, efg, shift));

            if (reg < 0) {
                fail(translation, "no free register");
                return;
            }
            v1.invert = (settings & 0x40) != 0;
            r0.invert = (settings & 0x20) != 0;
            emit_product(translation, _portion_color, v1, one, r0, 0, reg);
            abcd = (uint32_t)((abcd & ~(0xffUL << shift)) | ((unsigned long)(0x80 | reg) << shift) |
                              (((abcd >> shift) & 0x30UL) << shift));
        }
    }

#define FINAL_OPERAND(value, byte)                                                                 \
    do {                                                                                           \
        unsigned long final_byte = (byte);                                                         \
        if (final_byte & 0x80) {                                                                   \
            (value) = operand(_kind_register, (unsigned char)(final_byte & 3),                     \
                              (final_byte & 0x10) ? _channel_alpha : _channel_natural);            \
            (value).invert = (final_byte & 0x20) ? 1 : 0;                                          \
        } else                                                                                     \
            (value) = final_input(translation, final_byte, _portion_color);                        \
    } while (0)

    FINAL_OPERAND(a, (abcd >> 24) & 0xff);
    if (split != 16)
        FINAL_OPERAND(b, (abcd >> 16) & 0xff);
    if (split != 8)
        FINAL_OPERAND(c, (abcd >> 8) & 0xff);
    FINAL_OPERAND(d, abcd & 0xff);
#undef FINAL_OPERAND
    if (split >= 0) {
        /* (r0 in the sum's place, v1's term added after: sum_split_at) */
        struct operand r0 = register_operand(translation, _register_r0, false, _portion_color, -1);

        r0.invert = (settings & 0x20) != 0;
        if (split_b)
            b = r0;
        else
            c = r0;
    }

    /* A*B + (1-A)*C + D: TEV's lerp, d + (1-c)*a + c*b */
    color = operation_new(0);
    if (a.invert) {
        struct operand swap = b;

        b = c;
        c = swap;
        a.invert = 0;
        split_b = !split_b;
    }
    if (!g_negmap_old && split < 0 && b.invert && c.kind == _kind_zero && !c.invert &&
        !a.negative && !b.negative) {
        /* (C 0: A * (1 - x) + D is TEV's (1 - c) * a + d, c = x, b = 0,
        with no register for 1 - x: Halo's a30 terrain, every register held) */
        c = a;
        a = b;
        a.invert = 0;
        b = zero;
    }
    if (b.invert)
        b = materialized(translation, _portion_color, b);
    if (c.invert)
        c = materialized(translation, _portion_color, c);
    if (d.invert)
        d = materialized(translation, _portion_color, d);
    color.in[0] = c;
    color.in[1] = b;
    color.in[2] = a;
    color.in[3] = d;
    if (split >= 0) {
        /* (the lerp with r0 unclamped into a register nothing else read holds, then
        A * v1 (B the sum) or (1 - A) * v1 (C the sum) added to it, clamped) */
        struct operand v1 = register_operand(translation, _register_v1, false, _portion_color, -1);
        unsigned reads = final_color_reads(abcd, efg, split) | 1u << _name_v1;
        int name = name_of((efg >> 8) & 0x0f), reg;

        if (name >= 0)
            reads |= 1u << name;
        reg = final_register(translation, reads);
        if (reg < 0) {
            fail(translation, "no free register");
            return;
        }
        v1.invert = (settings & 0x40) != 0;
        if (v1.invert)
            v1 = materialized(translation, _portion_color, v1);
        color.dest = (unsigned char)reg;
        color.unclamped = 1;
        emit(translation, _portion_color, &color);
        color = operation_new(0);
        color.in[0] = split_b ? zero : v1;
        color.in[1] = split_b ? v1 : zero;
        color.in[2] = a;
        color.in[3] = operand(_kind_register, (unsigned char)reg, _channel_natural);
    }
    emit(translation, _portion_color, &color);

    {
        /* (a register's blue as a combiner stage's alpha portion reads it:
        made again from its products, or its alpha, approximated) */
        unsigned long blue_input = (efg >> 8) & 0xff;
        int temporary;

        g = combiner_input(translation, blue_input & 0x1f, _portion_alpha, -1, 0, &temporary);
        if (blue_input & 0x20) {
            g.invert = 1;
            g = folded(g);
        }
    }
    alpha = operation_new(0);
    if (g.invert) {
        g.invert = 0;
        alpha.in[0] = one;
        alpha.in[2] = g;
    } else {
        alpha.in[3] = g;
    }
    emit(translation, _portion_alpha, &alpha);
    queues_flush(translation);
}

/* ---------- dead stages

The translation leaves halves of stages whose results nothing reads (a
value made for a portion that ends up not using it, a register written
again before it is read) and halves that only pass a register on. Once the
stages are made these are taken out (stages_compact): a stage with nothing
left in it goes, and a half left alone in its stage moves into the unused
half of another, where nothing between them reads or writes what it does
and the two halves' textures and colours agree. Every half that stays reads
what it read before, so PREV's colour and alpha after the last stage, the
program's result, are as they were. */

/* a register's colour (alpha 0) or alpha, as a bit of a set */
#define REGISTER_CHANNEL(reg, alpha) (1u << ((reg) * 2 + ((alpha) ? 1 : 0)))
#define HALF(stage, which) ((which) ? &(stage)->alpha : &(stage)->color)

/* the register channel an input reads (0: none) */
static unsigned input_channel(unsigned char code, int alpha) {
    if (alpha)
        return code <= WL_TEV_CA_A2 ? REGISTER_CHANNEL(code, 1) : 0;
    return code <= WL_TEV_CC_A2 ? REGISTER_CHANNEL(code >> 1, code & 1) : 0;
}

static bool input_zero(unsigned char code, int alpha) {
    return code == (alpha ? WL_TEV_CA_ZERO : WL_TEV_CC_ZERO);
}

/* the register channels a half's result depends on: d, and of the lerp
(1 - c) * a + c * b, a unless c is 1, b unless c is 0, and c unless a and b
are 0 (all of a compare's) */
static unsigned half_reads(const WlTevHalf *half, int alpha) {
    unsigned reads = input_channel(half->in[3], alpha);
    bool lerp = half->op == WL_TEV_ADD || half->op == WL_TEV_SUB;

    if (!lerp || alpha || half->in[2] != WL_TEV_CC_ONE)
        reads |= input_channel(half->in[0], alpha);
    if (!lerp || !input_zero(half->in[2], alpha))
        reads |= input_channel(half->in[1], alpha);
    if (!lerp || !input_zero(half->in[0], alpha) || !input_zero(half->in[1], alpha))
        reads |= input_channel(half->in[2], alpha);
    return reads;
}

static unsigned half_writes(const WlTevHalf *half, int alpha) {
    return REGISTER_CHANNEL(half->dest & 3, alpha);
}

/* whether a half leaves its register as it was: d its own channel, nothing
added to it, not scaled, and clamped only where it is in [0, 1] (in_range:
the channels that are, before the stage) */
static bool half_passes(const WlTevHalf *half, int alpha, unsigned in_range) {
    unsigned char own = (unsigned char)(alpha ? half->dest : half->dest * 2);

    return (half->op == WL_TEV_ADD || half->op == WL_TEV_SUB) && half->bias == WL_TEV_BIAS_ZERO &&
           half->scale == WL_TEV_SCALE_1 && input_zero(half->in[0], alpha) &&
           input_zero(half->in[1], alpha) && half->in[3] == own &&
           (!half->clamp || (in_range & half_writes(half, alpha)));
}

/* the channels in [0, 1] before each stage: registers start in it (0, or a
preloaded constant), a clamped result is in it, an unclamped one may not be */
static void stages_in_range(const WlTevProgram *tev, unsigned in_range[WL_TEV_MAX_STAGES]) {
    unsigned range = 0xFF, index;
    int alpha;

    for (index = 0; index < tev->stage_count; index++) {
        unsigned next = range;

        in_range[index] = range;
        for (alpha = 0; alpha < 2; alpha++) {
            const WlTevHalf *half = HALF(&tev->stages[index], alpha);

            if (half_passes(half, alpha, range))
                continue;
            if (half->clamp)
                next |= half_writes(half, alpha);
            else
                next &= ~half_writes(half, alpha);
        }
        range = next;
    }
}

/* the halves used: those that change what they write, and whose result a
used half reads before it is written again, or that is the program's
(PREV's colour and alpha after the last stage). (A value a used half reads
is then always a used half's, or a register's start.) */
static void stages_used(const WlTevProgram *tev, unsigned char used[WL_TEV_MAX_STAGES][2]) {
    unsigned in_range[WL_TEV_MAX_STAGES];
    unsigned live = REGISTER_CHANNEL(WL_TEV_PREV, 0) | REGISTER_CHANNEL(WL_TEV_PREV, 1), index;
    int alpha;

    stages_in_range(tev, in_range);
    for (index = tev->stage_count; index-- > 0;) {
        unsigned reads = 0, writes = 0;

        for (alpha = 0; alpha < 2; alpha++) {
            const WlTevHalf *half = HALF(&tev->stages[index], alpha);

            used[index][alpha] = (unsigned char)(!half_passes(half, alpha, in_range[index]) &&
                                                 (live & half_writes(half, alpha)));
            if (used[index][alpha]) {
                reads |= half_reads(half, alpha);
                writes |= half_writes(half, alpha);
            }
        }
        live = (live & ~writes) | reads;
    }
}

/* what a half reads of its stage's order and constant selection */
enum { _stage_texture = 1, _stage_ras = 2, _stage_konst = 4 };

static unsigned half_stage_reads(const WlTevHalf *half, int alpha) {
    unsigned reads = 0;
    int index;

    for (index = 0; index < 4; index++) {
        unsigned char code = half->in[index];

        if (alpha)
            reads |= code == WL_TEV_CA_TEXA    ? _stage_texture
                     : code == WL_TEV_CA_RASA  ? _stage_ras
                     : code == WL_TEV_CA_KONST ? _stage_konst
                                               : 0;
        else
            reads |= code == WL_TEV_CC_TEXC || code == WL_TEV_CC_TEXA   ? _stage_texture
                     : code == WL_TEV_CC_RASC || code == WL_TEV_CC_RASA ? _stage_ras
                     : code == WL_TEV_CC_KONST                          ? _stage_konst
                                                                        : 0;
    }
    return reads;
}

/* whether a half that reads and writes these register channels can move
past a stage: none of its used halves reads what the half writes, or writes
what it reads or writes */
static bool stage_passable(const WlTevStage *stage, const unsigned char used[2], unsigned reads,
                           unsigned writes) {
    int alpha;

    for (alpha = 0; alpha < 2; alpha++) {
        const WlTevHalf *half = HALF(stage, alpha);

        if (used[alpha] &&
            ((half_writes(half, alpha) & (reads | writes)) || (half_reads(half, alpha) & writes)))
            return false;
    }
    return true;
}

/* moves a used half of stage `from` into stage `to`, whose half of its kind
is unused, if the texture and colour its other half reads are those the
moving half reads: false when they are not */
static bool half_move(WlTevProgram *tev, unsigned char used[WL_TEV_MAX_STAGES][2], unsigned from,
                      unsigned to, int alpha) {
    const WlTevStage *source = &tev->stages[from];
    WlTevStage *target = &tev->stages[to];
    unsigned moving = half_stage_reads(HALF(source, alpha), alpha);
    unsigned staying = used[to][!alpha] ? half_stage_reads(HALF(target, !alpha), !alpha) : 0;

    if ((moving & staying & _stage_texture) &&
        (source->texcoord != target->texcoord || source->texmap != target->texmap ||
         source->tex_swap != target->tex_swap))
        return false;
    if ((moving & staying & _stage_ras) &&
        (source->channel != target->channel || source->ras_swap != target->ras_swap))
        return false;
    if (moving & _stage_texture) {
        target->texcoord = source->texcoord;
        target->texmap = source->texmap;
        target->tex_swap = source->tex_swap;
    }
    if (moving & _stage_ras) {
        target->channel = source->channel;
        target->ras_swap = source->ras_swap;
    }
    if (alpha)
        target->kasel = source->kasel;
    else
        target->kcsel = source->kcsel;
    *HALF(target, alpha) = *HALF(source, alpha);
    used[to][alpha] = 1;
    used[from][alpha] = 0;
    return true;
}

/* moves the half alone in stage `from` into the unused half of a later or
earlier stage, past stages that do not see it move: false when there is
none */
static bool half_merge(WlTevProgram *tev, unsigned char used[WL_TEV_MAX_STAGES][2], unsigned from) {
    const WlTevHalf *half;
    unsigned reads, writes, to;
    int alpha;

    if (used[from][0] == used[from][1])
        return false;
    alpha = used[from][1];
    half = HALF(&tev->stages[from], alpha);
    reads = half_reads(half, alpha);
    writes = half_writes(half, alpha);
    /* (later: the stage's other half reads its inputs before the moved half
    writes, so it must not read what that writes) */
    for (to = from + 1; to < tev->stage_count; to++) {
        const WlTevStage *target = &tev->stages[to];

        if (!used[to][alpha] &&
            !(used[to][!alpha] && (half_reads(HALF(target, !alpha), !alpha) & writes)) &&
            half_move(tev, used, from, to, alpha))
            return true;
        if (!stage_passable(target, used[to], reads, writes))
            break;
    }
    /* (earlier: the moved half reads its inputs before the other half
    writes, so that must not write what it reads) */
    for (to = from; to-- > 0;) {
        const WlTevStage *target = &tev->stages[to];

        if (!used[to][alpha] &&
            !(used[to][!alpha] && (half_writes(HALF(target, !alpha), !alpha) & reads)) &&
            half_move(tev, used, from, to, alpha))
            return true;
        if (!stage_passable(target, used[to], reads, writes))
            break;
    }
    return false;
}

static void stage_remove(WlTevProgram *tev, unsigned char used[WL_TEV_MAX_STAGES][2],
                         unsigned index) {
    memmove(&tev->stages[index], &tev->stages[index + 1],
            (tev->stage_count - index - 1) * sizeof(tev->stages[0]));
    memmove(used[index], used[index + 1], (tev->stage_count - index - 1) * sizeof(used[0]));
    tev->stage_count--;
}

/* a used half's lerp with the inputs it does not depend on 0; an unused half
passing PREV on, exactly (clamped in stages_compact where that is the same) */
static void half_tidy(WlTevStage *stage, int alpha, bool used) {
    WlTevHalf *half = HALF(stage, alpha);
    unsigned char zero_input = (unsigned char)(alpha ? WL_TEV_CA_ZERO : WL_TEV_CC_ZERO);

    if (!used) {
        (alpha ? wl_tev_stage_alpha : wl_tev_stage_color)(
            stage, zero_input, zero_input, zero_input,
            (unsigned char)(alpha ? WL_TEV_CA_APREV : WL_TEV_CC_CPREV), WL_TEV_ADD,
            WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, false, WL_TEV_PREV);
        return;
    }
    if (half->op != WL_TEV_ADD && half->op != WL_TEV_SUB)
        return;
    if (!alpha && half->in[2] == WL_TEV_CC_ONE)
        half->in[0] = zero_input;
    if (input_zero(half->in[2], alpha))
        half->in[1] = zero_input;
    if (input_zero(half->in[0], alpha) && input_zero(half->in[1], alpha))
        half->in[2] = zero_input;
}

/* takes out the halves and stages the result does not need. A half left
unused passes PREV on, as wl_tev_add_stage leaves it (clamped where PREV is
in [0, 1], else exactly), and a stage's order and constant selections are
only those its halves read. */
static void stages_compact(WlTevProgram *tev) {
    unsigned char used[WL_TEV_MAX_STAGES][2];
    unsigned in_range[WL_TEV_MAX_STAGES];
    unsigned index;
    int alpha;

    stages_used(tev, used);
    for (index = 0; index < tev->stage_count; index++) {
        for (alpha = 0; alpha < 2; alpha++)
            half_tidy(&tev->stages[index], alpha, used[index][alpha]);
    }
    for (index = tev->stage_count; index-- > 0 && tev->stage_count > 1;) {
        if (!used[index][0] && !used[index][1])
            stage_remove(tev, used, index);
    }
    for (index = 0; index < tev->stage_count;) {
        if (half_merge(tev, used, index)) {
            stage_remove(tev, used, index);
            index = 0;
        } else
            index++;
    }
    stages_in_range(tev, in_range);
    for (index = 0; index < tev->stage_count; index++) {
        WlTevStage *stage = &tev->stages[index];
        unsigned color_reads = half_stage_reads(&stage->color, 0),
                 alpha_reads = half_stage_reads(&stage->alpha, 1);

        for (alpha = 0; alpha < 2; alpha++) {
            if (!used[index][alpha])
                HALF(stage, alpha)->clamp =
                    (in_range[index] & REGISTER_CHANNEL(WL_TEV_PREV, alpha)) != 0;
        }
        if (!((color_reads | alpha_reads) & _stage_texture)) {
            stage->texcoord = stage->texmap = WL_TEV_NONE;
            stage->tex_swap = 0;
        }
        if (!((color_reads | alpha_reads) & _stage_ras)) {
            stage->channel = WL_TEV_NONE;
            stage->ras_swap = 0;
        }
        if (!(color_reads & _stage_konst))
            stage->kcsel = WL_TEV_KSEL_1;
        if (!(alpha_reads & _stage_konst))
            stage->kasel = WL_TEV_KSEL_1;
    }
}

/* ---------- bumped lookups

A stage that reads a bumped map (WlXboxPshTextures.bumped: a bumped
reflection's cube map) looks it up where GX's indirect unit puts it, as GX's
environment-mapped bump does (GX_SetTevIndBumpST): over the two stages before
it, the first takes texture coordinate 1 times the bump map's x, the second
adds coordinate 2 times its y, and the lookup adds its own coordinate. The
two read no texture (their own lookups are not made). A lookup right after
another repeats its coordinate. Where the stages before a lookup read a
texture, stages that pass PREV on are put in. (The device makes the three
coordinates per vertex, and sets the indirect unit.) */

static bool stage_free_for_offset(const WlTevProgram *tev, const unsigned char *indirect,
                                  unsigned index) {
    return tev->stages[index].texmap == WL_TEV_NONE && indirect[index] == WL_XBOX_PSH_INDIRECT_NONE;
}

/* a stage that passes PREV on, exactly, put in before stage `index` */
static bool stage_insert_pass(WlTevProgram *tev, unsigned char *indirect, unsigned index) {
    WlTevStage *stage;

    if (tev->stage_count >= WL_TEV_MAX_STAGES)
        return false;
    memmove(&tev->stages[index + 1], &tev->stages[index],
            (tev->stage_count - index) * sizeof(tev->stages[0]));
    memmove(&indirect[index + 1], &indirect[index], tev->stage_count - index);
    tev->stage_count++;
    stage = &tev->stages[index];
    memset(stage, 0, sizeof(*stage));
    stage->texcoord = stage->texmap = stage->channel = WL_TEV_NONE;
    stage->kcsel = stage->kasel = WL_TEV_KSEL_1;
    wl_tev_stage_color(stage, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_CPREV,
                       WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, false, WL_TEV_PREV);
    wl_tev_stage_alpha(stage, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_APREV,
                       WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, false, WL_TEV_PREV);
    indirect[index] = WL_XBOX_PSH_INDIRECT_NONE;
    return true;
}

/* each bumped lookup's two stages before it: false when they do not fit */
static bool bumped_lookups_place(WlXboxPshProgram *program, unsigned bumped) {
    WlTevProgram *tev = &program->tev;
    unsigned char *indirect = program->indirect;
    unsigned index;

    memset(program->indirect, 0, sizeof(program->indirect));
    for (index = 0; index < tev->stage_count; index++) {
        const WlTevStage *stage = &tev->stages[index];

        if (stage->texmap >= WL_XBOX_PSH_TEXTURES || !(bumped & (1u << stage->texmap)))
            continue;
        if (index > 0 &&
            (indirect[index - 1] == WL_XBOX_PSH_INDIRECT_LOOKUP ||
             indirect[index - 1] == WL_XBOX_PSH_INDIRECT_REPEAT) &&
            tev->stages[index - 1].texmap == stage->texmap &&
            tev->stages[index - 1].texcoord == stage->texcoord) {
            indirect[index] = WL_XBOX_PSH_INDIRECT_REPEAT;
            continue;
        }
        while (index < 2 || !stage_free_for_offset(tev, indirect, index - 1) ||
               !stage_free_for_offset(tev, indirect, index - 2)) {
            unsigned at =
                index >= 1 && stage_free_for_offset(tev, indirect, index - 1) ? index - 1 : index;

            if (!stage_insert_pass(tev, indirect, at))
                return false;
            index++;
        }
        indirect[index - 2] = WL_XBOX_PSH_INDIRECT_S;
        indirect[index - 1] = WL_XBOX_PSH_INDIRECT_T;
        indirect[index] = WL_XBOX_PSH_INDIRECT_LOOKUP;
    }
    return true;
}

/* ---------- public code */

/* the swap tables the stages read through (resources_add): as it is, the
red everywhere, the green everywhere, the blue in the alpha */
static void swap_tables_set(WlTevProgram *tev) {
    wl_tev_set_swap(tev, 1, WL_TEV_SWAP_R, WL_TEV_SWAP_R, WL_TEV_SWAP_R, WL_TEV_SWAP_R);
    wl_tev_set_swap(tev, 2, WL_TEV_SWAP_G, WL_TEV_SWAP_G, WL_TEV_SWAP_G, WL_TEV_SWAP_G);
    wl_tev_set_swap(tev, 3, WL_TEV_SWAP_R, WL_TEV_SWAP_G, WL_TEV_SWAP_B, WL_TEV_SWAP_B);
}

static unsigned long g_tries; /* (wl_xbox_psh_translate_tries) */

unsigned long wl_xbox_psh_translate_tries(void) {
    return g_tries;
}

static bool translate_once(const uint32_t *render_state, const WlXboxPshTextures *textures,
                           WlXboxPshProgram *program, bool economical, bool folding, bool preload,
                           int signed_dots, int mux_mode, bool uniform_in_alpha, bool prune,
                           bool signed_exact) {
    static struct translation translation;
    unsigned long combiner_count = render_state[WL_XBOX_PSH_COMBINER_COUNT] & 0xff;
    unsigned long stage;
    int portion;

    g_tries++;
    memset(&translation, 0, sizeof(translation));
    memset(program, 0, sizeof(*program));
    wl_tev_program_init(&program->tev);
    swap_tables_set(&program->tev);
    translation.state = render_state;
    translation.textures = textures;
    translation.program = program;
    translation.economical = economical;
    translation.prune = prune && !g_negmap_old;
    translation.folding = folding;
    translation.signed_dots = signed_dots;
    translation.mux_mode = mux_mode;
    translation.uniform_in_alpha = uniform_in_alpha;
    translation.signed_exact = signed_exact && !g_signed_old;
    wl_tev_pool_init(&translation.pools[_portion_color]);
    wl_tev_pool_init(&translation.pools[_portion_alpha]);
    names_initialize(&translation);
    if (!g_negmap_old)
        liveness_compute(&translation);
    if (preload)
        constants_place(&translation);
    if (combiner_count > 8)
        combiner_count = 8;
    for (stage = 0; stage < combiner_count && !translation.failed; stage++) {
        memcpy(translation.color_before, translation.names[_portion_color],
               sizeof(translation.color_before));
        memcpy(translation.blue_before, translation.blue, sizeof(translation.blue_before));
        memcpy(translation.blue_copy_before, translation.blue_copy,
               sizeof(translation.blue_copy_before));
        memset(translation.blue_copy_taken, 0, sizeof(translation.blue_copy_taken));
        memcpy(translation.elided_before, translation.elided, sizeof(translation.elided_before));
        memcpy(translation.ranges_before, translation.ranges, sizeof(translation.ranges_before));
        memcpy(translation.blue_form_before, translation.blue_form,
               sizeof(translation.blue_form_before));
        blue_forms_begin();
        translation.stage = (int)stage;
        for (portion = 0; portion < NUMBER_OF_PORTIONS; portion++) {
            translation.portion_now = portion;
            combiner_portion(&translation, (int)stage, portion);
        }
        queues_flush(&translation);
        names_retire(&translation, (int)stage);
    }
    memcpy(translation.color_before, translation.names[_portion_color],
           sizeof(translation.color_before));
    memcpy(translation.blue_before, translation.blue, sizeof(translation.blue_before));
    memcpy(translation.blue_copy_before, translation.blue_copy,
           sizeof(translation.blue_copy_before));
    memcpy(translation.elided_before, translation.elided, sizeof(translation.elided_before));
    if (!translation.failed && (render_state[WL_XBOX_PSH_FINAL_INPUTS_ABCD] ||
                                render_state[WL_XBOX_PSH_FINAL_INPUTS_EFG]))
        signed_names_clamp(&translation);
    if (!translation.failed)
        final_combiner(&translation);
    program->reason = translation.failed ? translation.reason : NULL;
    if (translation.failed || program->tev.stage_count == 0)
        return false;
    stages_compact(&program->tev);
    if (textures->bumped && !bumped_lookups_place(program, textures->bumped)) {
        program->reason = "more than 16 stages with the bumped lookups' offsets";
        return false;
    }
    /* (what the hardware would reject: a fault of the translation's) */
    if (!wl_tev_validate(&program->tev, NULL)) {
        program->reason = "an invalid TEV program";
        return false;
    }
    return true;
}

/* ---------- blue to alpha

A colour output with its blue copied into its register's alpha (the output
word's AB_BLUE_TO_ALPHA, 0x80, and CD_BLUE_TO_ALPHA, 0x40, of its flags:
Direct3D's dp3 to rgba, the dot product in the alpha too) is what an alpha
portion reading that register's blue right after the stage would give. The
program is written so before it is translated: the copy goes into the next
stage's alpha portion where that is idle and its colour does not read the
alpha, else into a stage of its own inserted after (eight at most); the
stage's own alpha write to the register is given up (the blue is written
over it). A copy nothing reads is not made. */

struct combiner_words {
    uint32_t rgb_inputs, rgb_outputs, alpha_inputs, alpha_outputs, c0, c1;
};

/* whether a register's alpha (reg, a combiner register number) is read
after stage `after` of `count`, before an alpha write to it */
static bool alpha_read_after(const struct combiner_words *stages, unsigned count, unsigned after,
                             unsigned reg, uint32_t abcd, uint32_t efg) {
    unsigned stage;
    int shift;

    for (stage = after + 1; stage < count; stage++) {
        const struct combiner_words *words = &stages[stage];
        uint32_t written;

        for (shift = 0; shift < 32; shift += 8) {
            unsigned long rgb = (words->rgb_inputs >> shift) & 0xff,
                          alpha = (words->alpha_inputs >> shift) & 0xff;

            if (((rgb & 0x1f) == (0x10 | reg)) || ((alpha & 0x1f) == (0x10 | reg)))
                return true;
        }
        if (reg == _register_r0 && ((words->rgb_outputs | words->alpha_outputs) & 0x4000))
            return true;
        written = words->alpha_outputs;
        if ((written & 0x0f) == reg || ((written >> 4) & 0x0f) == reg ||
            ((written >> 8) & 0x0f) == reg ||
            ((words->rgb_outputs & 0x80000) && ((words->rgb_outputs >> 4) & 0x0f) == reg) ||
            ((words->rgb_outputs & 0x40000) && (words->rgb_outputs & 0x0f) == reg))
            return false;
    }
    if (!abcd && !efg)
        return reg == _register_r0;
    for (shift = 0; shift < 32; shift += 8) {
        if (((abcd >> shift) & 0x1f) == (0x10 | reg))
            return true;
    }
    for (shift = 8; shift < 32; shift += 8) {
        if (((efg >> shift) & 0x1f) == (0x10 | reg))
            return true;
    }
    return false;
}

/* `out` the combiner state with its blues to alpha made alpha portions; 0
when it has none (out untouched), 1 when written, -1 when written but a copy
found no stage (that copy left out) */
static int blue_to_alpha_rewrite(const uint32_t *state, uint32_t *out) {
    struct combiner_words stages[16];
    uint32_t combiners = state[WL_XBOX_PSH_COMBINER_COUNT];
    uint32_t abcd = state[WL_XBOX_PSH_FINAL_INPUTS_ABCD], efg = state[WL_XBOX_PSH_FINAL_INPUTS_EFG];
    unsigned count = combiners & 0xff, stage, index;
    int result = 1;
    bool any = false;

    if (count > 8)
        count = 8;
    for (stage = 0; stage < count; stage++)
        any = any || (state[WL_XBOX_PSH_RGB_OUTPUTS0 + stage] & 0xc0000);
    if (!any)
        return 0;
    for (stage = 0; stage < count; stage++) {
        stages[stage].rgb_inputs = state[WL_XBOX_PSH_RGB_INPUTS0 + stage];
        stages[stage].rgb_outputs = state[WL_XBOX_PSH_RGB_OUTPUTS0 + stage];
        stages[stage].alpha_inputs = state[WL_XBOX_PSH_ALPHA_INPUTS0 + stage];
        stages[stage].alpha_outputs = state[WL_XBOX_PSH_ALPHA_OUTPUTS0 + stage];
        stages[stage].c0 = state[WL_XBOX_PSH_CONSTANT0_0 + stage];
        stages[stage].c1 = state[WL_XBOX_PSH_CONSTANT1_0 + stage];
    }
    for (stage = 0; stage < count; stage++) {
        struct combiner_words *words = &stages[stage];
        unsigned dest[2] = {0, 0};
        uint32_t copy_inputs = 0, copy_outputs = 0, alpha_outputs = words->alpha_outputs;
        unsigned which;

        if (!(words->rgb_outputs & 0xc0000))
            continue;
        if (words->rgb_outputs & 0x80000)
            dest[0] = (words->rgb_outputs >> 4) & 0x0f;
        if (words->rgb_outputs & 0x40000)
            dest[1] = words->rgb_outputs & 0x0f;
        words->rgb_outputs &= ~0xc0000u;
        for (which = 0; which < 2; which++) {
            if (name_of(dest[which]) < 0)
                continue;
            /* (the stage's own alpha write to the register: the blue's) */
            for (index = 0; index < 3; index++) {
                if (((alpha_outputs >> (4 * index)) & 0x0f) == dest[which])
                    alpha_outputs &= ~(0x0fu << (4 * index));
            }
            if (!alpha_read_after(stages, count, stage, dest[which], abcd, efg))
                continue;
            /* (the blue, times 1: the zero register inverted) */
            copy_inputs |= (uint32_t)(dest[which] << 8 | 0x20) << (16 * (1 - which));
            copy_outputs |= (uint32_t)dest[which] << (which ? 0 : 4);
        }
        if (!copy_outputs) {
            words->alpha_outputs = alpha_outputs;
            continue;
        }
        if (stage + 1 < count && !(stages[stage + 1].alpha_outputs & 0xfff)) {
            /* (the next stage's alpha portion, idle: its colour must not read
            the alphas, which it would find still unwritten) */
            const struct combiner_words *next = &stages[stage + 1];
            bool reads = false;

            for (which = 0; which < 2; which++) {
                int shift;

                for (shift = 0; shift < 32 && dest[which]; shift += 8)
                    reads = reads || ((next->rgb_inputs >> shift) & 0x1f) == (0x10 | dest[which]);
                reads = reads || (dest[which] == _register_r0 && (next->rgb_outputs & 0x4000));
            }
            if (!reads) {
                words->alpha_outputs = alpha_outputs;
                stages[stage + 1].alpha_inputs = copy_inputs;
                stages[stage + 1].alpha_outputs = copy_outputs;
                continue;
            }
        }
        if (count < 8) {
            words->alpha_outputs = alpha_outputs;
            memmove(&stages[stage + 2], &stages[stage + 1],
                    (count - stage - 1) * sizeof(stages[0]));
            stages[stage + 1] = *words;
            stages[stage + 1].rgb_inputs = 0;
            stages[stage + 1].rgb_outputs = 0;
            stages[stage + 1].alpha_inputs = copy_inputs;
            stages[stage + 1].alpha_outputs = copy_outputs;
            count++;
            stage++;
            continue;
        }
        /* (no stage for the copy: the alpha as the stage writes it) */
        result = -1;
    }
    memcpy(out, state, WL_XBOX_PSH_WORDS * sizeof(*out));
    for (stage = 0; stage < 8; stage++) {
        const struct combiner_words *words = &stages[stage];

        if (stage >= count) {
            out[WL_XBOX_PSH_RGB_INPUTS0 + stage] = out[WL_XBOX_PSH_RGB_OUTPUTS0 + stage] = 0;
            out[WL_XBOX_PSH_ALPHA_INPUTS0 + stage] = out[WL_XBOX_PSH_ALPHA_OUTPUTS0 + stage] = 0;
            continue;
        }
        out[WL_XBOX_PSH_RGB_INPUTS0 + stage] = words->rgb_inputs;
        out[WL_XBOX_PSH_RGB_OUTPUTS0 + stage] = words->rgb_outputs;
        out[WL_XBOX_PSH_ALPHA_INPUTS0 + stage] = words->alpha_inputs;
        out[WL_XBOX_PSH_ALPHA_OUTPUTS0 + stage] = words->alpha_outputs;
        out[WL_XBOX_PSH_CONSTANT0_0 + stage] = words->c0;
        out[WL_XBOX_PSH_CONSTANT1_0 + stage] = words->c1;
    }
    out[WL_XBOX_PSH_COMBINER_COUNT] = (combiners & ~0xffu) | count;
    return result;
}

bool wl_xbox_psh_translate(const uint32_t *render_state, const WlXboxPshTextures *textures,
                           const WlXboxPshRecipe *recipe, WlXboxPshProgram *program) {
    int way = -1;

    return wl_xbox_psh_translate_by_way(render_state, textures, recipe, program, &way);
}

/* (a way: (((uniform * 3 + 2 - mux mode) * attempts + attempt) * 2 + 1 - preload) * 2, plus 1
when its program was approximated; WAY_RECIPE: the recipe's) */
enum { WAY_RECIPE = 0x7fff };
/* (a way made with the dot products of a register as before: register_dot) */
enum { RD_WAY_OFF = 0x4000 };

static bool g_keep_maps = true;

void wl_xbox_psh_set_keep_maps(bool keep) {
    g_keep_maps = keep;
}

void wl_xbox_psh_set_konst_old(bool old) {
    g_konst_old = old;
}

void wl_xbox_psh_set_negmap_old(bool old) {
    g_negmap_old = old;
}

void wl_xbox_psh_set_signed_old(bool old) {
    g_signed_old = old;
}

void wl_xbox_psh_set_dot_bias_old(bool old) {
    g_dot_bias_old = old;
}

void wl_xbox_psh_set_sdot_old(bool old) {
    g_sdot_old = old;
}

void wl_xbox_psh_set_regdot_old(bool old) {
    g_regdot_old = old;
}

void wl_xbox_psh_set_rdrange_old(bool old) {
    g_rdrange_old = old;
}

void wl_xbox_psh_set_switches(const char *title_dir) {
    char path[WL_FS_PATH_MAX];
    bool old = false;

    if (title_dir != NULL) {
        snprintf(path, sizeof path, "%s/rdrangeold", title_dir);
        old = wl_platform_fs_exists(path);
    }
#if !defined(__wii__)
    old = old || getenv("WL_XB_RDRANGEOLD") != NULL;
#endif
    g_rdrange_old = old;
    if (old)
        WL_LOG_I("psh", "pixel programs: rdrangeold (a cut off: a register's range found as before rdrange)");
}

/* how many of the textures present a program does not sample (a bumped
lookup's indirect unit counted as sampling them all) */
static unsigned maps_dropped(const WlXboxPshProgram *program, const WlXboxPshTextures *textures) {
    unsigned used = wl_tev_texmaps_used(&program->tev), dropped, count = 0, stage;

    used = (used | used >> 4) & 0xFu;
    for (stage = 0; stage < program->tev.stage_count && stage < WL_XBOX_PSH_MAX_STAGES; stage++)
        used |= program->indirect[stage] != WL_XBOX_PSH_INDIRECT_NONE ? 0xFu : 0u;
    for (dropped = textures->present & ~used & 0xFu; dropped != 0; dropped &= dropped - 1)
        count++;
    return count;
}

/* whether any of a program's combiner stages may make a value below 0: a
signed input mapping (but 1/2 and 1 of the zero register) or a bias */
static bool program_may_be_signed(const uint32_t *state) {
    unsigned count = state[WL_XBOX_PSH_COMBINER_COUNT] & 0xff, stage;
    int portion, shift;

    if (count > 8)
        count = 8;
    for (stage = 0; stage < count; stage++) {
        for (portion = 0; portion < NUMBER_OF_PORTIONS; portion++) {
            uint32_t inputs =
                state[(portion ? WL_XBOX_PSH_ALPHA_INPUTS0 : WL_XBOX_PSH_RGB_INPUTS0) + stage];
            uint32_t outputs =
                state[(portion ? WL_XBOX_PSH_ALPHA_OUTPUTS0 : WL_XBOX_PSH_RGB_OUTPUTS0) + stage];

            if (((outputs >> 12) & 0x38) == 0x08 || ((outputs >> 12) & 0x38) == 0x18)
                return true;
            for (shift = 0; shift < 32; shift += 8) {
                unsigned input = (inputs >> shift) & 0xff, mapping = input & 0xe0;

                if ((input & 0x0f) == _register_zero && mapping != 0x40 && mapping != 0x80)
                    continue;
                if (mapping >= 0x40 && mapping != 0xc0)
                    return true;
            }
        }
    }
    return false;
}

static int way_of(int uniform, int mux_mode, unsigned attempt, unsigned attempts, int preload,
                  bool approximate) {
    return (int)((((unsigned)uniform * 3 + (unsigned)(2 - mux_mode)) * attempts + attempt) * 2 +
                 (unsigned)(1 - preload)) * 2 + approximate;
}

/* (alone: *way's alone, a program of folded constants taken, false where it is not usable or
not as exact as it was: wl_xbox_psh_translate_way) */
static bool translate_by_way(const uint32_t *render_state, const WlXboxPshTextures *textures,
                             const WlXboxPshRecipe *recipe, WlXboxPshProgram *program, int *way,
                             bool alone) {
    /* the signed dot products: where the alpha half reads them, then in the
    colour half only (the alpha half's blue of one approximated), then as the
    translation was before it made them, their inputs clamped; economically,
    1, then as before */
    /* (first, where a portion's values go below 0 where it shows, made signed:
    signed_portion; the rest clamp them, approximated) */
    static const struct {
        bool economical, folding;
        signed char signed_dots;
        bool prune, signed_exact;
    } attempts[] = {{false, true, 2, false, true},   {false, true, 1, false, true},
                    {false, false, 2, false, true},  {false, false, 1, false, true},
                    {false, true, 2, true, true},    {false, true, 2, false, false},
                    {false, true, 1, false, false},  {false, true, -1, false, false},
                    {false, false, 2, false, false}, {false, false, 1, false, false},
                    {false, false, -1, false, false}, {true, true, 0, false, false},
                    {true, true, -1, false, false},  {true, false, 0, false, false},
                    {true, false, -1, false, false}, {false, true, 2, true, false},
                    {false, true, 1, true, false},   {false, false, 2, true, false}};
    unsigned attempt, stage;
    int preload;

    /* (the caller's programs made by hand) */
    if (recipe && recipe->make && recipe->make(render_state, textures, program, recipe->user)) {
        program->texcoords = (unsigned char)wl_tev_texcoords_mask(&program->tev);
        program->channels = (unsigned char)wl_tev_channels_mask(&program->tev);
        *way = WAY_RECIPE;
        return true;
    }
    /* each exact, then with constants beyond four approximated (their
    registers free for the program); the first exact program, or else the
    first approximated */
    static WlXboxPshProgram approximated;
    static uint32_t rewritten[WL_XBOX_PSH_WORDS];
    bool have_approximated = false, done = false, has_mux = false, folded = false, may_be_signed;
    unsigned approximated_dropped = 0;
    int taken = -1, approximated_way = -1;
    int mux_mode, uniform, rd_pass, blues = blue_to_alpha_rewrite(render_state, rewritten);

    if (blues)
        render_state = rewritten;
    for (stage = 0; stage < 8; stage++)
        has_mux = has_mux || ((render_state[WL_XBOX_PSH_RGB_OUTPUTS0 + stage] |
                               render_state[WL_XBOX_PSH_ALPHA_OUTPUTS0 + stage]) &
                              0x4000);
    may_be_signed = !g_signed_old && program_may_be_signed(render_state);
    /* (the way taken before, alone: as exact as it was, it is the one a
    translation of every way takes) */
    if (*way >= 0 && *way != WAY_RECIPE) {
        unsigned index = ((unsigned)*way & ~(unsigned)RD_WAY_OFF) >> 1,
                 count = sizeof(attempts) / sizeof(attempts[0]);

        g_rd_off = (*way & RD_WAY_OFF) != 0;
        preload = 1 - (int)(index & 1);
        attempt = (index >> 1) % count;
        mux_mode = 2 - (int)((index >> 1) / count % 3);
        uniform = (int)((index >> 1) / count / 3);
        if (uniform < 2 && (mux_mode == 2 || has_mux) &&
            translate_once(render_state, textures, program, attempts[attempt].economical,
                           attempts[attempt].folding, preload != 0, attempts[attempt].signed_dots,
                           mux_mode, uniform != 0, attempts[attempt].prune,
                           attempts[attempt].signed_exact) &&
            (alone || !program->folded) && program->approximate == (bool)(*way & 1)) {
            done = true;
            taken = *way;
            folded = program->folded;
        }
    }
    if (alone && !done) {
        g_rd_off = false;
        return false;
    }
    /* (and, where none is exact, again with uniform colours in the alpha half;
    where none is usable, every way again with the dot products of a register
    as before: register_dot's stages are more than GX's) */
    for (rd_pass = 0; rd_pass < 2 && !done && !have_approximated; rd_pass++) {
        g_rd_off = rd_pass != 0;
        for (uniform = 0; uniform < 2 && !done; uniform++) {
            for (mux_mode = 2; mux_mode >= (has_mux ? 0 : 2) && !done; mux_mode--) {
                for (attempt = 0; attempt < sizeof(attempts) / sizeof(attempts[0]) && !done;
                     attempt++) {
                    if (attempts[attempt].signed_exact && !may_be_signed)
                        continue;
                    for (preload = 1; preload >= 0 && !done; preload--) {
                        if (!translate_once(render_state, textures, program,
                                            attempts[attempt].economical, attempts[attempt].folding,
                                            preload != 0, attempts[attempt].signed_dots, mux_mode,
                                            uniform != 0, attempts[attempt].prune,
                                            attempts[attempt].signed_exact)) {
                            folded |= program->folded;
                            continue;
                        }
                        /* (a fold in any attempt: which attempt is taken may turn
                        on its value) */
                        folded |= program->folded;
                        if (attempts[attempt].signed_exact && program->approximate) {
                            /* (a signed attempt counts where it is exact: else the
                            approximations are the clamping attempts', as before) */
                            continue;
                        } else if (!program->approximate) {
                            done = true;
                            taken = way_of(uniform, mux_mode, attempt,
                                           sizeof(attempts) / sizeof(attempts[0]), preload, false) |
                                    (rd_pass ? RD_WAY_OFF : 0);
                        } else if (!have_approximated ||
                                   (g_keep_maps && approximated_dropped != 0 &&
                                    maps_dropped(program, textures) < approximated_dropped)) {
                            /* (the first approximated; with keep_maps, a later one
                            that samples more of the textures) */
                            approximated = *program;
                            approximated_dropped = maps_dropped(program, textures);
                            have_approximated = true;
                            approximated_way = way_of(uniform, mux_mode, attempt,
                                                      sizeof(attempts) / sizeof(attempts[0]), preload,
                                                      true) |
                                               (rd_pass ? RD_WAY_OFF : 0);
                        }
                    }
                }
            }
        }
    }
    g_rd_off = false;
    program->folded = folded;
    if (!done && !have_approximated) {
        *way = -1;
        return false;
    }
    if (!done) {
        *program = approximated;
        taken = approximated_way;
    }
    program->folded = folded;
    *way = taken;
    if (blues < 0)
        approximate(program, WL_XBOX_PSH_APPROX_BLUE_COPY);
    /* (what the stages read of the vertices; a bumped lookup's offsets
    read the bump map at coordinate 0 and their terms at 1 and 2) */
    program->texcoords = (unsigned char)wl_tev_texcoords_mask(&program->tev);
    program->channels = (unsigned char)wl_tev_channels_mask(&program->tev);
    for (stage = 0; stage < program->tev.stage_count; stage++) {
        if (program->indirect[stage] != WL_XBOX_PSH_INDIRECT_NONE)
            program->texcoords |= 1u << 0 | 1u << WL_XBOX_PSH_BUMP_TEXCOORD_S |
                                  1u << WL_XBOX_PSH_BUMP_TEXCOORD_T;
    }
    if (textures->bumped || textures->vertex_color || textures->reflected)
        program->vertices = WL_XBOX_PSH_VERTICES_BUMPED_REFLECTION;
    /* (a lookup the device makes per vertex at the bump's flat normal, read: the bump's detail is not in it) */
    if ((program->texcoords & textures->reflected) ||
        ((program->channels & 2u) && textures->vertex_color))
        approximate(program, WL_XBOX_PSH_APPROX_FLAT_NORMAL);
    return true;
}

bool wl_xbox_psh_translate_by_way(const uint32_t *render_state, const WlXboxPshTextures *textures,
                                  const WlXboxPshRecipe *recipe, WlXboxPshProgram *program,
                                  int *way) {
    return translate_by_way(render_state, textures, recipe, program, way, false);
}

bool wl_xbox_psh_translate_way(const uint32_t *render_state, const WlXboxPshTextures *textures,
                               const WlXboxPshRecipe *recipe, WlXboxPshProgram *program, int way) {
    return way >= 0 && way != WAY_RECIPE &&
           translate_by_way(render_state, textures, recipe, program, &way, true);
}

/* (a device that sets GX itself throughout tells WiiLibs' shadow of it
when it is done) */
void wl_xbox_psh_apply(const WlXboxPshProgram *program) {
    /* (what GX holds from the program before is not sent again) */
    wl_tev_apply_unchecked_ex(&program->tev, WL_TEV_APPLY_CHANGES);
}
