// SPDX-License-Identifier: MIT
// xbox/d3d8/device: the device's own parts (not for callers: d3d8.h and device.h are theirs).
//
// The Xbox's values the device reads (XDK 3911 D3D8Types.h; the same in every version): D3DCMP_* 0x200 +
// GX's order, D3DBLEND_* (GL's numbers), D3DBLENDOP_*, D3DCULL_* 0x900/0x901, D3DFOG_*, D3DTOP_*, D3DTA_*,
// D3DTADDRESS_*, D3DTEXF_*, D3DFVF_*, D3DVSD_* tokens and D3DVSDT_* types, D3DVSDE_* registers, D3DLOGICOP_*
// (GL's 0x1500 + GX's order), D3DZ_MAX_*.
#ifndef WL_XBOX_D3D8_DEVICE_INTERNAL_H
#define WL_XBOX_D3D8_DEVICE_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "wl/platform/gx_direct.h"
#include "wl/platform/platform.h"
#include "wl/platform/tev.h"
#include "xbox/d3d8/d3d8.h"
#include "xbox/d3d8/device/d3d8_ext.h"
#include "xbox/d3d8/device/device.h"
#include "xbox/gpu/psh.h"
#include "xbox/gpu/vsh.h"

#define D3D8_TAG "d3d8"

enum {
    D3D8_STAGES = 4,
    D3D8_STREAMS = 16,
    D3D8_REGS = 16,      // vertex input registers v0..v15
    D3D8_TRANSFORMS = 10,
    D3D8_DECL_MAX = 32,  // stream elements of a declaration
    D3D8_DECL_CONSTS = 8,
    D3D8_TEX_CACHE = 256, // textures kept
    D3D8_TEX_HINTS = 512, // buckets of two hints to the entry a key was found in (a power of 2)
    D3D8_ARENA_BLOCKS = 2048, // the arena's pieces at once (memory.c)
    D3D8_RETIRE_CAP = 512,    // pieces GX may still read, kept until it is past them (memory.c)
    D3D8_OLD_COPIES = 128,    // addresses of textures' copies made again, kept from a texture's next copies (memory.c)
    D3D8_MEM_ALIGN = 32,
    D3D8_PS_WORDS = WL_XBOX_PSH_WORDS
};

// ---- Xbox values (XDK 3911 D3D8Types.h) ----
enum {
    D3D8_CMP_NEVER = 0x200,
    D3D8_CULL_NONE = 0, D3D8_CULL_CW = 0x900, D3D8_CULL_CCW = 0x901,
    D3D8_FOG_NONE = 0, D3D8_FOG_EXP = 1, D3D8_FOG_EXP2 = 2, D3D8_FOG_LINEAR = 3,
    D3D8_ZB_FALSE = 0, D3D8_ZB_TRUE = 1, D3D8_ZB_USEW = 2,
    D3D8_LOGICOP_NONE = 0, D3D8_LOGICOP_CLEAR = 0x1500,
    D3D8_BLENDOP_ADD = 0x8006, D3D8_BLENDOP_SUBTRACT = 0x800a, D3D8_BLENDOP_REVSUBTRACT = 0x800b,
    D3D8_FILL_SOLID = 0x1b02,
    D3D8_SHADE_GOURAUD = 0x1d01,
    D3D8_STENCILOP_KEEP = 0x1e00
};
enum { // D3DBLEND_*
    D3D8_BLEND_ZERO = 0, D3D8_BLEND_ONE = 1, D3D8_BLEND_SRCCOLOR = 0x300, D3D8_BLEND_INVSRCCOLOR,
    D3D8_BLEND_SRCALPHA, D3D8_BLEND_INVSRCALPHA, D3D8_BLEND_DESTALPHA, D3D8_BLEND_INVDESTALPHA,
    D3D8_BLEND_DESTCOLOR, D3D8_BLEND_INVDESTCOLOR, D3D8_BLEND_SRCALPHASAT
};
enum { // D3DTOP_*
    D3D8_TOP_DISABLE = 1, D3D8_TOP_SELECTARG1, D3D8_TOP_SELECTARG2, D3D8_TOP_MODULATE, D3D8_TOP_MODULATE2X,
    D3D8_TOP_MODULATE4X, D3D8_TOP_ADD, D3D8_TOP_ADDSIGNED, D3D8_TOP_ADDSIGNED2X, D3D8_TOP_SUBTRACT,
    D3D8_TOP_ADDSMOOTH, D3D8_TOP_BLENDDIFFUSEALPHA, D3D8_TOP_BLENDTEXTUREALPHA, D3D8_TOP_BLENDFACTORALPHA,
    D3D8_TOP_BLENDTEXTUREALPHAPM, D3D8_TOP_BLENDCURRENTALPHA, D3D8_TOP_PREMODULATE,
    D3D8_TOP_MODULATEALPHA_ADDCOLOR, D3D8_TOP_MODULATECOLOR_ADDALPHA, D3D8_TOP_MODULATEINVALPHA_ADDCOLOR,
    D3D8_TOP_MODULATEINVCOLOR_ADDALPHA, D3D8_TOP_DOTPRODUCT3, D3D8_TOP_MULTIPLYADD, D3D8_TOP_LERP,
    D3D8_TOP_BUMPENVMAP, D3D8_TOP_BUMPENVMAPLUMINANCE
};
enum { // D3DTA_*
    D3D8_TA_DIFFUSE = 0, D3D8_TA_CURRENT, D3D8_TA_TEXTURE, D3D8_TA_TFACTOR, D3D8_TA_SPECULAR, D3D8_TA_TEMP,
    D3D8_TA_SELECTMASK = 0x0F, D3D8_TA_COMPLEMENT = 0x10, D3D8_TA_ALPHAREPLICATE = 0x20
};
enum { // D3DTADDRESS_*, D3DTEXF_*
    D3D8_TADDRESS_WRAP = 1, D3D8_TADDRESS_MIRROR, D3D8_TADDRESS_CLAMP, D3D8_TADDRESS_BORDER, D3D8_TADDRESS_CLAMPTOEDGE,
    D3D8_TEXF_NONE = 0, D3D8_TEXF_POINT, D3D8_TEXF_LINEAR
};
enum { // D3DFVF_*
    D3D8_FVF_POSITION_MASK = 0x00E, D3D8_FVF_XYZ = 0x002, D3D8_FVF_XYZRHW = 0x004, D3D8_FVF_XYZB1 = 0x006,
    D3D8_FVF_NORMAL = 0x010, D3D8_FVF_PSIZE = 0x020, D3D8_FVF_DIFFUSE = 0x040, D3D8_FVF_SPECULAR = 0x080,
    D3D8_FVF_TEXCOUNT_SHIFT = 8
};
enum { // D3DVSDE_*: the vertex registers
    D3D8_VSDE_POSITION = 0, D3D8_VSDE_BLENDWEIGHT = 1, D3D8_VSDE_NORMAL = 2, D3D8_VSDE_DIFFUSE = 3,
    D3D8_VSDE_SPECULAR = 4, D3D8_VSDE_FOG = 5, D3D8_VSDE_TEXCOORD0 = 9
};
enum { // D3DVSDT_*
    D3D8_VSDT_FLOAT1 = 0x12, D3D8_VSDT_FLOAT2 = 0x22, D3D8_VSDT_FLOAT3 = 0x32, D3D8_VSDT_FLOAT4 = 0x42,
    D3D8_VSDT_D3DCOLOR = 0x40, D3D8_VSDT_SHORT1 = 0x15, D3D8_VSDT_SHORT2 = 0x25, D3D8_VSDT_SHORT3 = 0x35,
    D3D8_VSDT_SHORT4 = 0x45, D3D8_VSDT_NORMSHORT1 = 0x11, D3D8_VSDT_NORMSHORT2 = 0x21, D3D8_VSDT_NORMSHORT3 = 0x31,
    D3D8_VSDT_NORMSHORT4 = 0x41, D3D8_VSDT_NORMPACKED3 = 0x16, D3D8_VSDT_PBYTE1 = 0x14, D3D8_VSDT_PBYTE2 = 0x24,
    D3D8_VSDT_PBYTE3 = 0x34, D3D8_VSDT_PBYTE4 = 0x44, D3D8_VSDT_FLOAT2H = 0x72, D3D8_VSDT_NONE = 0x02
};

// What the device does not draw as asked: each logged once, every one counted (WlD3d8Stats.unsupported).
typedef enum D3d8Unsupported {
    D3D8_UNS_STENCIL,
    D3D8_UNS_ZBUFFER_W,
    D3D8_UNS_BLEND_FACTOR,
    D3D8_UNS_BLEND_OP,
    D3D8_UNS_COLOR_MASK,
    D3D8_UNS_ZBIAS_SLOPE,
    D3D8_UNS_FILL_MODE,
    D3D8_UNS_FLAT_SHADE,
    D3D8_UNS_LIGHTING,
    D3D8_UNS_TEXGEN,
    D3D8_UNS_VERTEX_BLEND,
    D3D8_UNS_TEXTURE_OP,
    D3D8_UNS_TEXTURE_ARG,
    D3D8_UNS_TEXTURE_FORMAT,
    D3D8_UNS_TEXTURE_KIND,
    D3D8_UNS_TEXTURE_ADDRESS,
    D3D8_UNS_PROJECTED_TEXCOORD,
    D3D8_UNS_DECLARATION,
    D3D8_UNS_VERTEX_PROGRAM,
    D3D8_UNS_PIXEL_SHADER,
    D3D8_UNS_PIXEL_SHADER_TEXTURE,
    D3D8_UNS_RENDER_TARGET,
    D3D8_UNS_SCISSOR,
    D3D8_UNS_PRIMITIVE,
    D3D8_UNS_MEMORY,
    D3D8_UNS_COUNT
} D3d8Unsupported;
void d3d8_unsupported(WlD3d8Device *dev, D3d8Unsupported what, uint32_t value);

// One element of a vertex declaration: register `reg` from `stream` at `offset`, of D3DVSDT type `type`.
typedef struct D3d8Element {
    uint8_t stream, reg, type;
    uint16_t offset;
} D3d8Element;
typedef struct D3d8Decl {
    D3d8Element el[D3D8_DECL_MAX];
    uint32_t count;
    uint16_t stride[D3D8_STREAMS];  // the bytes each stream's elements take (the stream's stride is SetStreamSource's)
    uint32_t streams;               // bit s: stream s is read
    uint32_t regs;                  // bit r: v[r] comes from a stream
    uint32_t const_count;           // D3DVSD_CONST loads, applied when the shader is set
    struct { int reg; uint32_t count; float v[4 * 16]; } consts[D3D8_DECL_CONSTS];
} D3d8Decl;

// A vertex program's position as GX's transform unit can make it (program.c): its clip-space position (or its
// screen-space one, the program capturing none) an affine function of v0 alone, and the constant registers it reads
// (the probes' key)
enum { D3D8_VSH_KEY_ROWS = 16 };
enum { D3D8_S2_SEEN = 64 }; // (sphere2: the constant keys seen, WlD3d8Device.s2_seen)
// skinlight: a program's colour 0 as GX's lighting channel makes it (program_light.c): its r, g and b the light shape
// (WlXboxVshProgram.light: an ambient and directional lights' clamped dot products with a normal temporary), that
// normal a linear function of one input register (kind: the register itself, its dot products with three constant
// rows, or with the rows the program's world position is made from, a skinned program's), times a constant's
// component or not, and its alpha one component of an input register or of a constant
enum { D3D8_LIT_NONE, D3D8_LIT_INPUT, D3D8_LIT_ROWS, D3D8_LIT_WORLD };
enum { D3D8_LIT_ALPHA_INPUT = 1, D3D8_LIT_ALPHA_CONSTANT, D3D8_LIT_ALPHA_SQUARE, D3D8_LIT_ALPHA_SLICE };
enum { D3D8_LIT_LIGHTS = 4, D3D8_LIT_SLICE = 32 };
// one light: c[color] times max(k dot(n, s c[direction]), 0) (k: c[scale].scale_c where scaled, else 1; s -1 where
// direction_negate), or with a back term max(dot, b dot, 0) (b: c[back].back_c, negated where back_negate)
typedef struct D3d8LitLight {
    uint8_t direction, direction_negate, color;
    uint8_t scaled, scale, scale_c;
    uint8_t has_back, back, back_c, back_negate;
    // skinrest: a point light (point): c[color] times max(1 - k d^2, 0) (k = c[k].k_c, negated where k_negate; d the
    // distance from the world position to c[position].xyz) times clamp(dot(n, unit(c[position] - P)), 0, 1), and times
    // clamp(a dot(unit(c[position] - P), s c[spot]) + b, 0, 1) where spot (a c[spot_a].spot_a_c, b c[spot_b].spot_b_c,
    // each negated where its _negate; s -1 where spot_negate)
    uint8_t point, position, k, k_c, k_negate;
    uint8_t spot, spot_dir, spot_negate, spot_a, spot_a_c, spot_a_negate, spot_b, spot_b_c, spot_b_negate;
} D3d8LitLight;
typedef struct D3d8LitShape {
    uint8_t kind;              // D3D8_LIT_* (NONE: colour 0 the processor's)
    // the lights (count), the ambient c[ambient], the maximum's 0 v[zero].zero_c (a component no array gives)
    uint8_t count, ambient, zero, zero_c;
    D3d8LitLight lights[D3D8_LIT_LIGHTS];
    uint8_t reg;               // the input register the normal is made from
    uint8_t scaled, scale, scale_c; // (scaled) times c[scale].scale_c (an index in WlD3d8Device.constants)
    uint8_t rows[3];           // D3D8_LIT_ROWS: the constants of the normal's x, y and z
    // D3D8_LIT_ALPHA_*: v[alpha_index].alpha_c or c[alpha_index].alpha_c (negated where alpha_negate), or the squared
    // length of v[alpha_index]'s x, y and z
    uint8_t alpha, alpha_index, alpha_c, alpha_negate;
    // skinrest: the minimum's 1 v[one].one_c (a component no array gives; 0xFF: none read), and D3D8_LIT_ALPHA_SLICE's
    // instructions (slice_n of them, in order; slice_part[n] bit 0 its MAC's, bit 1 its ILU's): those d0's w is made by
    // from the world position (the world temporary as the clip-space position reads it), constants and inputs
    uint8_t one, one_c;
    uint8_t late; // (skinrest: the normal temporary made again after the dot products read it)
    uint8_t slice_n;
    uint8_t slice[D3D8_LIT_SLICE], slice_part[D3D8_LIT_SLICE];
} D3d8LitShape;

// approxskin: a program's colour 1 of the eye's highlight, d1 = (unit(c[d1_eye] - P) . N) c[k] + c[a], and
// coordinates of the eye's reflection, oTn = c[f].f_c (N . E) N - E with E = c[eye] - P (bit n of reflect), N the
// normal colour 0's lit shape makes (shape.lit) and P the program's world position (program_light.c)
typedef struct D3d8ApproxShape {
    uint8_t d1, d1_eye, k, a;
    uint8_t reflect, eye, f, f_c;
} D3d8ApproxShape;

// particles: a program keyed by one streamed register (keyed.c): for each value of v[key] its every output
// an affine function of the other streamed components (var_at: 4 r + c), each output component's (out: the clip-space
// position, colours 0 and 1, the fog, the coordinates, keyed.c's KO_*) those it reads, and whether its coefficients
// read the key, its x, y, z, w the key's words (key_at); ok 0: not of the shape
enum { D3D8_KEYED_VARS = 12, D3D8_KEYED_OUTS = 32, D3D8_KEYED_BUCKETS = 256, D3D8_KEYED_KEYS = 128 };
typedef struct D3d8KeyedShape {
    uint8_t ok, key, vars, key_words;
    uint16_t reads; // (the input registers the program reads: bit n v[n])
    uint8_t var_at[D3D8_KEYED_VARS], key_at[4];
    uint32_t out[D3D8_KEYED_OUTS];
} D3d8KeyedShape;

typedef struct D3d8ProgramShape {
    uint8_t xf;                       // D3D8_VSH_XF_* (NONE: the processor's)
    int8_t key_rows;                  // the constant registers the position reads (-1: by a0, or more than the key holds)
    uint16_t uniform;                 // WL_XBOX_VSH_LIVE_D0, _D1, _FOG: the same at every vertex of a draw (no input
                                      // the declaration streams reaches them)
    uint8_t key[D3D8_VSH_KEY_ROWS];   // ... their indices in WlD3d8Device.constants
    // the stages whose coordinate (s, t) is an affine function of one streamed input register of one or two
    // components (GX's texgen can make it: program.c), each one's register, those whose q reads no input, and the
    // constant registers those coordinates read (-1: by a0, or more than the key holds)
    uint8_t tg_stages;
    uint8_t tg_source[D3D8_STAGES];
    uint8_t tg_q_free;
    int8_t tg_key_rows;
    uint8_t tg_key[D3D8_VSH_KEY_ROWS];
    uint8_t tg_position; // vsh3: of tg_stages, those of v0 (GX's texgen from the position as sent, an xf draw's)
    // a skinned program's (program.c's matrix palette): its position (clip space, D3D8_VSH_XF_CLIP) an affine function
    // of v0 for each value of the registers skin_regs (bit n: v[n]; a node's index and weight), which the position
    // reads by a0 or multiplies; 0: not of the shape
    uint8_t skin;
    uint16_t skin_regs;
    uint8_t skin_words, skin_at[8]; // (the keys' words: those components' places in a vertex's inputs, 4 r + c)
    // skinlight: colour 0 GX's lighting can make (program_light.c)
    D3d8LitShape lit;
    // approxenv: the stages whose coordinate (all four numbers) and the colours (bit 0 d0, bit 1 d1: all four) no
    // constant register reaches: the vertex's alone, the same for any draw's constants (program.c, vbcache.c)
    uint8_t static_t, static_c;
    // approxskin: colour 1 the eye's highlight and coordinates the eye's reflection, about the lit normal
    // (program_light.c d3d8_approx_shape)
    D3d8ApproxShape approx;
    // spheremap: the eye's reflection about the normal v[sm_normal] (0: none), for GX's texgen from that normal into
    // the cube map's sphere map made in the camera's frame (texture_cube.c): sm_frame 1, a bumped reflection's tangent
    // frame (T1..T3's z the normal's x, y, z, their w the eye's vector c - v0: checked by probes when compiled);
    // sm_reflect bit n, coordinate n the program's c.w (E . N) N - E, E = c - v0 (checked by probes at the draw)
    uint8_t sm_frame, sm_reflect, sm_normal;
    // particles: keyed by one register (keyed.c)
    D3d8KeyedShape keyed;
    // skinkeys: a skinned program's key words split into those a0 is made from (the nodes' indices: blend_at, padded
    // to 4 with copies of the last) and the rest (the weights: blend_weight_at, blend_weights of them, at most
    // D3D8_BLEND_WEIGHTS); blend 0: no such split (program.c skin_shape)
    uint8_t blend, blend_at[4], blend_weights, blend_weight_at[3];
    // sphere2: the stages whose coordinate (all four numbers) reads the streamed registers and constants
    // alone, by direct reads (no register the declaration does not stream, no a0): the same at every draw of the same
    // vertices with the same constants (stage n's: const_rows[n] of them, const_key[n] the rows it reads); of them
    // const_vz, those whose r reads v0 alone, affinely (a volume's slice by the mean r of the vertices: program.c
    // d3d8_program_cached_volume)
    uint8_t const_t, const_vz;
    uint8_t const_rows[D3D8_STAGES];
    uint8_t const_key[D3D8_STAGES][D3D8_VSH_KEY_ROWS];
} D3d8ProgramShape;
enum { D3D8_VSH_XF_NONE, D3D8_VSH_XF_CLIP, D3D8_VSH_XF_SCREEN };

// A keyed program's draw (keyed.c d3d8_keyed_plan), valid for the draw numbered `draw` alone: each vertex's key's
// slot, the keys' words and first vertices, each output's place in WlXboxVshOutput, its terms (s: coefficients of the
// draw's, kc: each key's, after its bases in its row of the table)
typedef struct D3d8Keyed {
    uint32_t draw, keys, outs, stride, kc_terms, s_terms;
    uint8_t *slot;
    uint32_t slot_cap;
    float *table;
    uint32_t table_cap;
    float (*probe_in)[D3D8_REGS][4];
    uint32_t probe_in_cap;
    WlXboxVshOutput *probe_out;
    uint32_t probe_out_cap;
    uint8_t bucket[D3D8_KEYED_BUCKETS];
    uint32_t words[D3D8_KEYED_KEYS][4], rep[D3D8_KEYED_KEYS];
    uint8_t out_at[D3D8_KEYED_OUTS], out_off[D3D8_KEYED_OUTS], out_same[D3D8_KEYED_OUTS];
    uint8_t out_kc[D3D8_KEYED_OUTS + 1], out_s[D3D8_KEYED_OUTS + 1];
    uint8_t kc_var[D3D8_KEYED_OUTS * D3D8_KEYED_VARS], s_var[D3D8_KEYED_OUTS * D3D8_KEYED_VARS];
    float s_coef[D3D8_KEYED_OUTS * D3D8_KEYED_VARS];
    // planmemo2: probe_in kept across draws (keyed.c keyed_plan_new): the probes of pm_keys keys of the
    // layout numbered pm_gen, while probe_in is the block pm_in of pm_cap (a block grown again drops its contents)
    const void *pm_in;
    uint32_t pm_cap, pm_gen, pm_keys;
} D3d8Keyed;

struct WlD3d8VertexShader {
    D3d8Decl decl;
    WlXboxVshProgram *program; // NULL: fixed function with a declaration
    bool rhw;                  // fixed function: v0 a FLOAT4 (pre-transformed)
    D3d8ProgramShape shape;    // (a program's: program.c)
    // (drawself: every input register the program reads, found at its first draw: draw.c program_reads)
    bool reads_made;
    uint32_t reads_all;
};

// The last probes of a program's position (program.c), kept while its program and the constants its position reads
// are the same: the transform unit's position rows and the depth's a + b / w (or the orthographic form's rows)
typedef struct D3d8ProgramProbe {
    uint32_t serial;            // the program's (WlXboxVshProgram.serial), 0: none kept
    bool ok;                    // the position is GX's (else the processor's: why in `why`)
    bool perspective;
    uint8_t why;
    float pos[3][4];
    float a, b;                 // (perspective) the depth a + b / w
    float key[D3D8_VSH_KEY_ROWS][4];
} D3d8ProgramProbe;

// The texture coordinates of a program's probes for GX's texgen (program.c), kept while the program and the
// constants they read are the same: each stage's (s, t, r, q) with every input register (0, 0, 0, 0), x, y, w, z
enum { D3D8_TG_KEPT = 4, D3D8_TG_PROBES = 5 };
typedef struct D3d8TexgenKept {
    uint32_t serial; // the program's, 0: none
    uint32_t used;   // (the least recently used goes)
    uint8_t live;    // the stages probed (bit n)
    float key[D3D8_VSH_KEY_ROWS][4];
    float t[D3D8_TG_PROBES][D3D8_STAGES][4];
} D3d8TexgenKept;

// A programmable draw's GX vertices as program.c made them (the default; not with d3d8vsh2old): each vertex's words
// at d3d8_words_room's, its colours and the coordinates sent written there and its position's too where GX's transform
// unit takes v0 (else the position in dev->verts, x, y, depth and w, emit_words's to write after the fit). Valid for
// the draw numbered `draw` alone.
enum { D3D8_TG_FROM_POSITION = 0xFF };
// skinarrays: a palette draw's words by kind (D3d8ProgramWords.kind, words_from_outputs): made at each vertex from
// the constants (VARYING: not kept), its matrix's index word (INDEX), the same at every vertex of the draw (UNIFORM:
// from the constants or a register no stream gives), or as the vertex's inputs alone make them (kept in arrays while
// the buffer is the same): component c of register r as fetched (REG + 4 r + c), colour 0's lit alpha word of
// |v[r]|^2 (ALPHA_SQUARE + r) or of +-v[r][c] (ALPHA_COMPONENT + 8 r + 2 c + negated)
enum {
    D3D8_WORDS_MAX = 32,
    D3D8_WK_VARYING = 0,
    D3D8_WK_REG = 0x100,
    D3D8_WK_ALPHA_SQUARE = 0x200,
    D3D8_WK_ALPHA_COMPONENT = 0x300,
    D3D8_WK_INDEX = 0xFFFE,
    D3D8_WK_UNIFORM = 0xFFFF
};
typedef struct D3d8ProgramWords {
    uint32_t draw;     // (WlD3d8Device.draw of the draw they were made for)
    uint32_t count;    // words a vertex
    uint8_t sent;      // the coordinates sent (the layout's texcoords)
    uint8_t generated; // ... GX's texgen makes from another coordinate's input (not sent)
    uint8_t texgen;    // the coordinates GX's texgen makes (sent or generated), the others the identity
    uint8_t sphere;    // the sphere maps GX makes from the direction sent (WlGxDirectLayout.texcoords_sphere)
    uint8_t first[D3D8_STAGES]; // each texgen coordinate's whose input it reads (itself: it is sent; vsh3:
                                // D3D8_TG_FROM_POSITION, GX's position)
    float tg[D3D8_STAGES][2][4];
    // skinarrays: the words made (d3d8_words_room's), and for a palette draw not blended (kinds) each word's kind
    // (D3D8_WK_*) and each GX attribute's first word (col[WL_GX_DIRECT_ARRAY_*], 0xFF: not sent)
    const uint32_t *words;
    bool kinds;
    uint16_t kind[D3D8_WORDS_MAX];
    uint8_t col[12];
} D3d8ProgramWords;

// A skinned program's position on GX's transform unit (program.c): the draw's vertices by the values of the registers
// its position reads besides v0 (the keys: a node's index and weight), each key's position matrix made from probes, the
// distinct matrices loaded as GX's position matrices 0..slots-1 (its matrix palette: GX_PNMTX0 + 3 k) and each vertex
// sent with its matrix's index. Valid for the draw numbered `draw` alone. skin3: D3D8_SKIN_KEYS keys at most (Halo's
// first-person arms have 78 of 36 nodes), D3D8_SKIN_KEYS_OLD under the switch d3d8skin3old (g_skin_keys_cap), and
// D3D8_SKIN_MATRICES distinct matrices at most (a split draw's pieces take them as bits of 64)
enum { D3D8_SKIN_SLOTS = 10, D3D8_SKIN_KEYS = 96, D3D8_SKIN_KEYS_OLD = 48, D3D8_SKIN_MATRICES = 64, D3D8_SKIN_HASH = 256,
       D3D8_SKIN_KEY_WORDS = 8 };
typedef struct D3d8Skin {
    uint32_t draw;          // (WlD3d8Device.draw of the draw it was made for)
    uint8_t slots;          // the matrices loaded (skintex: they are D3d8SkinSplit.pos[0 .. slots - 1])
    uint8_t *slot;         // each vertex's key (sk->index[slot]: its matrix's index word), slot_cap of them
    uint32_t slot_cap;
    uint32_t key[D3D8_SKIN_KEYS][D3D8_SKIN_KEY_WORDS]; // (scratch: the keys' words, each one's first vertex)
    uint32_t first[D3D8_SKIN_KEYS];
    uint8_t index[D3D8_SKIN_KEYS];                     // (each key's matrix as GX's index: GX_PNMTX0 + 3 k)
    float rows[D3D8_SKIN_KEYS][4][4];                  // (scratch: each key's clip-space rows)
    uint8_t hash[D3D8_SKIN_HASH];                      // (scratch: key + 1 by the words' hash, 0 none)
    uint8_t keys;                                      // skinlight: the keys (rows, index) of the draw
    const float (*row[D3D8_SKIN_KEYS])[4];             // plan: each key's rows (`rows`, or a kept table's)
} D3d8Skin;

// skintex: a palette draw's distinct matrices (skin_plan keeps them all, a key's at most: those of ten at most are GX's
// position matrices 0..slots-1). A draw of more than GX's ten is sent in pieces of whole primitives in the draw's
// order, each piece of ten matrices at most: draw.c emit_split finds the pieces, d3d8_skin_piece loads a piece's
// matrices and writes its vertices' index words. `draw` names the draw split (valid for it alone).
typedef struct D3d8SkinSplit {
    uint32_t draw;                    // (WlD3d8Device.draw of the draw split; 0: none)
    uint8_t matrices, keys;           // the split draw's distinct matrices, and its keys (D3d8Skin's)
    uint8_t matrix[D3D8_SKIN_KEYS];   // each key's matrix (every palette draw's: skin_plan's)
    float pos[D3D8_SKIN_KEYS][3][4];  // the matrices (every palette draw's)
    uint8_t in[D3D8_SKIN_KEYS];       // (scratch, emit_split: each key's matrix is the piece's)
    uint8_t word[D3D8_SKIN_KEYS];     // (scratch, d3d8_skin_piece: each key's index word in the piece)
} D3d8SkinSplit;
// skinkeys: a skinned draw whose keys (a node pair and its weights) are more than D3D8_SKIN_KEYS, its position made by
// the processor from each pair's clip-space rows at the weights 0 and at each weight 1 (rows0, rowsd: the position
// affine in the weights, checked), GX's matrix palette one matrix (slot 0: the identity in pixels). skin.slot is then
// each vertex's pair, skin.keys the pairs (skin.index and split.matrix 0 for each). pos0/posd the rows in pixels
// ((x w, y w, -w) as skin_plan makes them); a lit draw's normal matrices nrm0/nrmd (program_light.c, s times the world
// rows) and each vertex's normal blended (normal[], m of them). Valid for the draw numbered `draw` alone.
enum { D3D8_BLEND_WEIGHTS = 3 };
typedef struct D3d8SkinBlend {
    uint32_t draw;
    uint8_t weights;                     // (the weight words: shape.blend_weight_at)
    float rows0[D3D8_SKIN_KEYS][4][4];   // each pair's clip-space rows at the weights 0
    float rowsd[D3D8_SKIN_KEYS][D3D8_BLEND_WEIGHTS][4][4]; // ... and each weight's change of them
    float pos0[D3D8_SKIN_KEYS][3][4], posd[D3D8_SKIN_KEYS][D3D8_BLEND_WEIGHTS][3][4];
    float nrm0[D3D8_SKIN_KEYS][3][3], nrmd[D3D8_SKIN_KEYS][D3D8_BLEND_WEIGHTS][3][3];
    float (*normal)[3];                  // (each vertex's lit normal, normal_cap of them)
    uint32_t normal_cap;
    uint32_t normal_draw;                // (the draw normal[] was made for)
} D3d8SkinBlend;

// skinlight: a draw's colour 0 lit by GX (program_light.c d3d8_lit_plan; valid for the draw numbered `draw` alone):
// the lighting, the matrix palette's normal matrices (slot 0's the lighting's; a draw split in pieces, D3d8SkinSplit,
// one for each of its matrices, a piece's loaded with its position matrices by d3d8_skin_piece), and colour 0's alpha
// (each vertex's from v[alpha_reg].alpha_c, or `alpha` at every vertex)
typedef struct D3d8Lit {
    uint32_t draw;
    WlGxDirectLighting lighting;
    float normals[D3D8_SKIN_KEYS][3][3];
    uint8_t slots;     // (the palette's: normals 0..slots-1, 1..slots-1 loaded unless split; 0: no palette)
    uint8_t reg;       // the normal's input register, sent as fetched
    bool alpha_each;   // the alpha from each vertex's v[alpha_reg].alpha_c (times alpha_sign)
    bool alpha_square; // ... or its v[alpha_reg]'s squared length
    uint8_t alpha_reg, alpha_c;
    float alpha_sign;
    uint8_t alpha;     // ... else this byte at every vertex
    // skinrest: the alpha of each vertex made by the shape's slice (alpha_slice: alpha_bytes[n], alpha_cap of them)
    bool alpha_slice;
    uint8_t *alpha_bytes;
    uint32_t alpha_cap;
    // skinrest: a point light's draw lit in GX's eye space (eye): e = kinv q for a vertex's (x w, y w, -w) in pixels q,
    // a similarity of the world (rot the world's rotation into it); the position matrices loaded times kinv, the
    // projection (proj, d3d8_program_plan's) times k, the normal matrices and the lights' directions times rot
    bool eye;
    float k[3][3], kinv[3][3], rot[3][3];
    float proj[4][4];
} D3d8Lit;

// plan: the position plans of the programs' draws kept while what they read is the same (program.c). The
// device's constants carry a generation (WlD3d8Device.cgen: moved whenever a constant takes another value), so a plan
// made at the current generation is the plan of the same constants without comparing them. A rigid program's probes
// are kept for D3D8_PROBES_KEPT programs at once (each found by its serial, at the same generation or with the
// constants its position reads compared as before); a skinned program's keys' clip-space rows are kept for
// D3D8_PLAN_TABLES programs, each table's keys (the key registers whole, as the key's first vertex has them: the
// position reads nothing else of a vertex but v0) at one generation, so the draws after the first of a character's
// meshes (the same program and bones) probe only the keys not seen yet.
enum { D3D8_PROBES_KEPT = 4, D3D8_PLAN_TABLES = 3, D3D8_PLAN_ROWS = 96, D3D8_PLAN_HASH = 128, D3D8_PLAN_WORDS = 8,
       D3D8_PLAN_LANES = 16 };
enum { D3D8_PLAN_NOT_STANDARD = 0xFF }; // (D3d8PlanRows.checked: the key's probes not the standard screen-space tail)
typedef struct D3d8PlanRows {
    uint32_t serial;  // the program's (0: none)
    uint32_t cgen;    // the constants' generation the rows were made at
    uint32_t used;    // (the least recently used goes)
    uint32_t count;   // keys kept
    uint8_t hash[D3D8_PLAN_HASH];               // key + 1 by the words' hash, 0 none
    uint32_t key[D3D8_PLAN_ROWS][D3D8_PLAN_WORDS]; // the key registers' words (v[r] whole for each r of skin_regs)
    uint8_t checked[D3D8_PLAN_ROWS];            // the probes that had a w to check with (or D3D8_PLAN_NOT_STANDARD)
    float rows[D3D8_PLAN_ROWS][4][4];           // clip = rows (v0, 1)
} D3d8PlanRows;
typedef struct D3d8Plan {
    D3d8ProgramProbe probes[D3D8_PROBES_KEPT];
    uint32_t probe_cgen[D3D8_PROBES_KEPT]; // (each one's generation: kept unless the constants moved since)
    uint32_t probe_used[D3D8_PROBES_KEPT];
    uint32_t used;
    D3d8PlanRows tables[D3D8_PLAN_TABLES];
    // the probes' inputs (every register 0 but v0 and a key's registers: the position reads nothing else)
    float in[D3D8_PLAN_LANES][D3D8_REGS][4]; // (four keys of four probes: lane 4 k + n has v0 point n)
    uint16_t in_regs; // (the registers written into `in`: 0 again before another program's)
} D3d8Plan;
// approxskin: a lit palette draw's colour 1 lit by GX too (channels 2 and 3 of D3d8Lit.lighting: d1) and
// its reflection coordinate (bit n of stage) made by GX from the normal sent, through each matrix's texture matrix
// (tex: row-major 3x4, at the rows GX's sphere matrices took; word[key]: a vertex's index word, its position matrix's
// index and its texture matrix's row in the second byte). colors_register: the colours not sent (bit c: colour c the
// register's, material[c]). Valid for the draw numbered `draw` alone (d3d8_approx_plan).
typedef struct D3d8Approx {
    uint32_t draw;
    uint8_t d1, stage, colors_register;
    uint32_t material[2];
    uint32_t word[D3D8_SKIN_KEYS];
    float tex[D3D8_SKIN_SLOTS][3][4];
} D3d8Approx;

// watchask: an entry's write-watch answer kept (d3d8_watch_kept below)
typedef struct D3d8WatchKept {
    uint32_t gen, bits;
} D3d8WatchKept;

// A texture as GX draws it (texture.c).
typedef struct D3d8Texture {
    uint32_t key, data_va, format, size, palette_va, palette_size;
    uint32_t data_bytes, data_hash, palette_hash;
    uint32_t checked_frame, used_frame;
    uint32_t used_draw;  // the device's draw count at its last use (a draw's own textures are never given back)
    uint32_t gx_frame;   // GX's frame (wl_gx_frame_index) at its last use: its copies retired until GX is past it
    uint32_t stamp;      // the write watch's over its bytes (and palette) since they were last read; 0: none
    D3d8WatchKept kept;  // watchask: its "not written" kept (d3d8_watch_kept; gen 0: none)
    uint32_t recheck_until; // without a stamp: checked at every use until this frame (its bytes changed lately)
    bool valid;      // the GX copy is made
    bool dirty;      // invalidate touched its memory: checked again at its next use
    bool linear;     // texel coordinates (a linear format)
    bool pow2;
    bool has_alpha_map; // DXT3/5: its alpha an I4 texture of its own
    uint8_t contents;   // WL_XBOX_PSH_TEXTURE_*
    uint16_t width, height;
    uint8_t levels;
    uint8_t gx_format;
    void *image, *alpha_image;
    void *tlut_entries;
    WlGxTexObj obj, alpha_obj;
    WlGxTlut tlut;
    D3d8TexExt x;    // cube, volume, render target (d3d8_ext.h)
} D3d8Texture;

// A vertex as the processor's path draws it: pixels of the back buffer (D3D's 0.53125 border in),
// depth 0..1, w (1: no perspective), colours 0..1 bytes, texture coordinates.
typedef struct D3d8Vertex {
    float x, y, depth, w;
    uint8_t color[2][4]; // r, g, b, a: diffuse, specular (its alpha the fog factor)
    float tex[4][2];
} D3d8Vertex;

// The arena (memory.c): its pieces recorded by offset, beside it.
typedef struct D3d8Block {
    uint32_t off, bytes;
} D3d8Block;
typedef struct D3d8Arena {
    uint8_t *base;       // NULL: none
    uint32_t bytes;
    D3d8Block *blocks;   // the pieces given out, by offset
    uint32_t count, cap;
    uint32_t used, peak;
} D3d8Arena;
// A piece GX may still read (a texture's copy, its TLUT, a target's picture), given back once GX is past `fence`.
typedef struct D3d8Retired {
    void *p;
    uint32_t fence, bytes;
} D3d8Retired;
// The address a copy of a texture made again had, the texture's guest address and the frame the copy was given up in
// (memory.c d3d8_mem_old_copy)
typedef struct D3d8OldCopy {
    const void *p;
    uint32_t data_va, frame;
} D3d8OldCopy;
typedef struct D3d8Memory {
    D3d8Arena arena;
    D3d8Block *blocks;
    uint32_t failed;        // asks with no room left
    uint32_t evicted_live;  // textures given back that the frame had drawn (the arena short for a frame)
    // the pieces retired (memory.c d3d8_mem_retire), oldest first: a ring
    D3d8Retired retired[D3D8_RETIRE_CAP];
    uint32_t retired_head, retired_count, retired_bytes;
    bool retire_off;        // wl_d3d8_set_retire(dev, false): GX waited for, then the pieces given back at once
    bool idle;              // (within d3d8_mem_get, after a wait that passed: GX has nothing left to read)
    bool reused;            // a piece given back since GX's texture cache was last invalidated
    bool logged_many;       // the "many retired" line logged
    bool behind;            // the last ask found no room because GX's wait failed (pieces kept): worth asking again
    uint32_t retired_total, retired_peak, retired_peak_bytes, retire_waits, retire_kept, retire_many;
    // the addresses a texture made again had (a ring), kept from its next copies for a while (d3d8_mem_get with again)
    D3d8OldCopy old_copies[D3D8_OLD_COPIES];
    uint32_t old_head;
    bool again;             // the asks are a texture's copy made again (texture.c around make)
    bool same_address;      // wl_d3d8_set_new_address(dev, false): no address kept from the next copies (the way before)
    uint32_t readdressed, readdress_kept;
} D3d8Memory;

typedef struct D3d8StateCache D3d8StateCache; // (combine.c's)
typedef struct D3d8StateEntry D3d8StateEntry;
// Immediate mode's draws gathered (batch.c): the vertices of the draws since the last flush, and of the one between
// Begin and End, in dev->inputs (only the registers their state reads); the pending draws' references as one primitive
enum {
    D3D8_BATCH_VERTICES = 256,                     // vertices gathered before the pending draws are drawn
    D3D8_BATCH_REFS = 3 * D3D8_BATCH_VERTICES,     // references (a fan's or strip's vertex up to three times)
    D3D8_BATCH_DRAWS = 128                         // the title's draws merged into one
};
typedef struct D3d8BatchDraw {
    uint32_t prim, first, count; // a pending draw: its primitive and vertices (dev->inputs[first..first + count))
} D3d8BatchDraw;
typedef struct D3d8Batch {
    uint32_t draws;    // the title's draws pending (0: none)
    uint32_t kind;     // their merged primitive: 5 triangles (lists, strips and fans), 8 quads, 2 lines, 1 points
    uint32_t verts;    // their vertices (dev->inputs[0..verts))
    uint32_t refs_n;   // their references (refs)
    uint32_t n;        // vertices gathered (the pending draws' and the open one's)
    uint32_t open;     // the open draw's first vertex (Begin to End)
    uint32_t live;     // the registers the open draw's vertices take from the current values (bit r: v[r])
    bool open_ok;      // the open draw may join the pending ones (its state draws through the processor)
    bool split;        // d3d8_batch_whole found a pending draw needs its own perspective: drawn one at a time
    uint32_t merging;  // the draws of the merged draw being drawn (sub[0..merging))
    const WlD3d8VertexShader *live_vs; // the program live_vs_inputs was found for (NULL: none)
    uint32_t live_vs_inputs;
    uint32_t refs[D3D8_BATCH_REFS];
    D3d8BatchDraw sub[D3D8_BATCH_DRAWS];
} D3d8Batch;

// combine2: a GX map's last bind (texture.c d3d8_texture_bind)
typedef struct D3d8BindMemo {
    WlGxTexObj obj;   // the object bound
    uint32_t tss[6];  // the stage's states its sampler was made from (texture.c sampler_states)
    uint32_t gen;     // wl_gx_shadow_map_generation after the bind
    bool valid;
    // texbind: a colour-indexed one's palette (its WlGxTlut.key, 0: none) and the TLUT slot it was loaded into
    uint32_t tlut_key;
    uint8_t tlut_slot;
} D3d8BindMemo;

#define D3D8_C8_MEMO 16u // texbind: colour-indexed textures' objects kept (WlD3d8Device.c8_memo; a power of two)
struct WlD3d8Device {
    WlD3d8Config cfg;
    float zscale; // the depth buffer's largest value (D3DZ_MAX_*), 1 with none
    bool has_depth;

    uint32_t rs[WL_D3D8_RS_COUNT];
    uint32_t tss[D3D8_STAGES][WL_D3D8_TSS_COUNT];
    float transform[D3D8_TRANSFORMS][16];
    WlD3d8Viewport vp;
    uint32_t scissor_count;
    int scissor_exclusive;
    int32_t scissor[1][4];
    WlD3d8Material material, back_material;
    WlD3d8Light lights[8];
    uint8_t lights_on;

    WlD3d8Image tex[D3D8_STAGES];
    bool tex_bound[D3D8_STAGES];
    struct { uint32_t va, stride; } stream[D3D8_STREAMS];
    uint32_t base_vertex;
    uint32_t fvf;
    D3d8Decl fvf_decl;
    uint32_t fvf_decl_of; // the FVF fvf_decl was made from
    WlD3d8VertexShader *vs;
    float constants[WL_XBOX_VSH_CONSTANT_COUNT][4];
    bool ps_on;

    // immediate mode
    bool in_begin;
    uint32_t begin_prim;
    float current[D3D8_REGS][4];   // each register's current value (SetVertexData*)
    float (*imm)[D3D8_REGS][4];
    uint32_t imm_count, imm_cap;

    // GX
    bool frame_open;
    bool gx_dirty;  // the GX state is unknown (a frame begun, a clear's quad): every group set again
    uint32_t clear_rgba;
    bool narrow;
    uint32_t narrow_x, narrow_w;
    bool keep_frames;
    uint8_t *frame_rgba;    // the last presented picture (host: peeked; Wii: the shot untiled)
    void *shot;             // the Wii's shot buffer (GX's RGBA8 tiles)
    bool frame_kept, shot_pending;

    D3d8Texture cache[D3D8_TEX_CACHE];
    uint16_t tex_hint[D3D8_TEX_CACHE]; // an entry a key was found in, by its hash (texture.c)
    uint32_t frame;
    uint32_t draw;  // draws begun (D3d8Texture.used_draw)
    D3d8Memory memory;

    // draw scratch
    float (*inputs)[D3D8_REGS][4];
    uint32_t inputs_cap;
    WlXboxVshOutput *outputs;
    uint32_t outputs_cap;
    WlXboxVshWork *work;
    D3d8Vertex *verts;
    uint32_t verts_cap;
    WlGxDirectVertex *gx;
    uint32_t gx_cap;
    uint32_t *order, *refs, *seq, *list;
    uint32_t order_cap, refs_cap, seq_cap, list_cap;

    // vertex programs (program.c)
    bool vsh_old;              // wl_d3d8_set_vsh_old: interpreted, every output, the position the processor's
    uint32_t vsh_serial;       // programs compiled (each one's WlXboxVshProgram.serial)
    D3d8ProgramProbe probe;
    bool vsh2_old;             // wl_d3d8_set_vsh2_old: program.c's vertices into dev->verts, the processor's
    D3d8ProgramWords words;
    D3d8TexgenKept tg_kept[D3D8_TG_KEPT];
    uint32_t tg_used;
    uint8_t tg_loaded;         // the coordinates whose texgen GX holds is not the identity
    uint32_t kcoords[3];       // (the vsh2_*_kcoords' parts of a thousand)
    struct D3d8VbCache *vbc;   // vertex buffers as GX's arrays (vbcache.c; NULL: none made, or the cache off)
    uint32_t vbc_kb;           // its budget (wl_d3d8_set_vbcache; 0: off)
    bool skin_old;             // wl_d3d8_set_skin_old: a skinned program's position the processor's
    D3d8Skin skin;
    // skinarrays: the draw's buffer's arrays while its stand-in vertices are planned (vbcache.c; NULL: none)
    const struct D3d8SkinHit *ska;
    // vsh3: the per-vertex outputs' paths (program.c)
    bool vsh3_old;             // wl_d3d8_set_vsh3_old: the way before

    WlD3d8Stats stats;
    WlD3d8DrawStats dstats;
    uint32_t logged; // bit n: D3d8Unsupported n logged
    uint32_t trace_frame, trace_draws; // wl_d3d8_trace (0 draws: off)
    uint32_t skip_first, skip_last;    // wl_d3d8_trace_skip (0: none; first's top bit: every frame)
    uint32_t trace_ps[4];              // ... the draw's pixel shader: textures present, unavailable, stages, approximated
    // the draws' programs kept by their state (combine.c; NULL until the first draw, or none to be had)
    D3d8StateCache *state_cache;
    D3d8StateEntry *state_rec; // the entry a program being made is recorded into (NULL: none)
    bool state_off;            // wl_d3d8_set_state_cache(dev, false): made at every draw and sent whole
    bool state2_off;           // wl_d3d8_state2_old: a folded pixel shader's other constants translated every way
    uint32_t state_gen;        // counts the render states, texture-stage states and pixel shaders set to other values
    // combine2: a kept program's draw left close to free (combine.c, texture.c d3d8_texture_bind): each GX map's last
    // bind (its object, the stage's sampler states, wl_gx_shadow_map_generation after it) not sent again while the map
    // holds it; the program last applied (and wl_tev_shadow_generation after it) not applied again while GX holds it
    D3d8BindMemo bind_memo[8];
    const WlTevProgram *tev_last; // (NULL: none, or not to be trusted)
    uint32_t tev_gen;
    bool combine2_off;            // wl_d3d8_combine2_old: every bind and apply sent as before
    D3d8Ext x;       // targets, stencil, lighting (d3d8_ext.h)
    D3d8Batch batch; // immediate mode's draws gathered (batch.c)

    // overlap: where the device waited for GX (wl_d3d8_wait_stats), and the counts at the last 300-frame line
    WlD3d8WaitStats waits, waits_logged;

    // skintex: a skinned draw of more than ten matrices split into pieces of ten (program.c, draw.c)
    D3d8SkinSplit split;
    // psh3: a texture's entry found by its key among two hints a bucket, the most recent first (texture.c
    // d3d8_texture: the cache looked through only when neither holds it); the render targets' addresses side by side
    // (target.c d3d8_target_texture: one line read, not each target's); a generic pixel shader's audit translated its
    // way alone (psh_cache.h wl_xbox_psh_cache_set_audit_way). psh3_off: wl_d3d8_psh3_old, all as before
    uint16_t tex_hint2[D3D8_TEX_HINTS][2];
    uint32_t target_va[D3D8_TARGETS]; // targets[i].data_va
    uint32_t target_bits;             // bit d3d8_target_bit(va) of each target_va not 0: an address without its bit none
    bool psh3_off;
    // skinlight: a program's colour 0 lit by GX (program_light.c)
    bool light_old; // wl_d3d8_set_light_old: colour 0 the processor's, as before
    D3d8Lit lit;

    // fetchcache: vertex buffers' converted inputs kept across draws (fetchcache.c; NULL: none made, or
    // the cache off), its budget in KB (wl_d3d8_set_fetchcache; 0: off)
    struct D3d8FetchCache *fc;
    uint32_t fc_kb;
    // plan: the constants' generation (moved by any constant set to another value: device.c) and the
    // position plans kept by it (program.c)
    uint32_t cgen;
    D3d8Plan *plan; // (NULL until a program's first plan, or no memory: made at each draw as before)
    bool plan_old;  // wl_d3d8_set_plan_old: one program's probes kept (dev->probe), a skinned draw's keys all probed

    // approxskin: a palette draw's colour 1 and reflection coordinate by GX (program_light.c)
    D3d8Approx approx;

    // spheremap: a reflection's cube map read by GX's texgen from the normal in a sphere map made in the
    // camera's frame (texture_cube.c's maps, program.c's draws). sm_tex: the draw's textures (combine.c); sm_pos, sm_persp:
    // the position plan's GX matrix (d3d8_program_plan); sm_draw: the draw the rest is for (dev->draw), sm_stages its
    // coordinates so made, sm_view and sm_mtx each one's map and texgen frame; sm_loaded the frames GX holds
    D3d8Texture *sm_tex[D3D8_STAGES];
    float sm_pos[3][4];
    bool sm_persp;
    uint32_t sm_draw;
    uint8_t sm_stages, sm_loaded;
    const D3d8Texture *sm_view[D3D8_STAGES];
    float sm_mtx[D3D8_STAGES][3][4];
    struct D3d8SphereMaps *sm;          // (texture_cube.c; NULL until the first)
    uint32_t sm_check_serial, sm_check_cgen; // (the last reflection checked by probes: program.c)
    bool sm_check_ok;
    bool sm_tg; // (texgen_plan for a bumped reflection's other stages)
    // particles: a keyed program's draw (keyed.c)
    D3d8Keyed keyed;
    // skinkeys: why d3d8_program_plan left the draw numbered skw_draw's skinned position to the processor
    // (WL_D3D8_SKW_*, counted by d3d8_program_vertices)
    uint32_t skw_draw;
    uint8_t skw_why;
    uint32_t skw_loose; // (the draw lit by GX from normals not of unit length: program_light.c unit_loose)
    // skinkeys: a palette draw of more keys than D3D8_SKIN_KEYS blended by the processor from each node pair's rows
    // (D3d8SkinBlend, program.c skin_blend_plan)
    D3d8SkinBlend blend;
    // vbmem: the textures made (dstats.textures_made) when last looked at for a lend, and the frame they
    // last grew (vbcache.c d3d8_lend_ok: none lent while a level's textures still come in)
    uint32_t lend_tex_made, lend_tex_frame;
    // combine3: a draw's textures looked up for the stages its program reads alone, the
    // programs' caches made with the device (combine.c), a bind's memo turned away at the first word that differs
    // (texture.c), and each stage's last sampler with the states and texture shape it was made from (texture.c
    // sampler_of: made again only when they differ). combine3_off: wl_d3d8_set_combine3_old, all as before
    bool combine3_off;
    struct {
        uint32_t tss[6]; // (sampler_states')
        uint8_t shape;   // bit 0: a power of two, bit 1: mip levels
        bool valid;
        WlGxSampler s;
    } sampler_memo[D3D8_STAGES];
    // planmemo2: the draw's first vertex in its streams (d3d8_plan_source, draw.c's: pm_lo, for the draw
    // numbered pm_draw alone) and the plans' per-vertex work kept by it (program.c; NULL until the first), the draw's
    // entry (pm_cur, for the draw numbered pm_cur_draw)
    uint32_t pm_lo, pm_draw;
    struct D3d8PlanKept *pm;
    int32_t pm_cur;
    uint32_t pm_cur_draw;
    // dlist: the draws from the arrays' display lists, by their indices (dlist.c; NULL until the first)
    struct D3d8Dlist *dl;
    // sphere2 (program.c): the last draw's constant key (s2_serial, s2_cgen, s2_stages: the program, the
    // constants' generation and the stages it was made at and of), and the keys seen (D3D8_S2_SEEN, by the key's low bits): a key's derived words are
    // asked for only from the frame after it was first seen (a light's whose constants move every frame never)
    uint32_t s2_serial, s2_cgen, s2_key[2];
    uint8_t s2_stages; // (the stages the memo's key was made of)
    struct D3d8S2Seen {
        uint32_t serial, key[2], frame;
        float vz[D3D8_STAGES][4]; // (a volume's r, the probes': r = vz . (v0, 1))
        uint8_t vz_ok;            // (bit n: vz[n] made)
    } s2_seen[D3D8_S2_SEEN];
    // texbind (texture.c c8_object_kept): colour-indexed textures' objects as made for a stage and its
    // sampler, found by the palette's key (WlGxTlut.key), the image and the shape (width, height, levels)
    struct D3d8C8Memo {
        uint32_t tlut_key; // (0: none)
        const void *image;
        uint32_t shape;
        WlGxSampler s;
        uint8_t stage;
        WlGxTexObj obj;
    } c8_memo[D3D8_C8_MEMO];
    // tev2 (combine.c): the pixel shader's words a setter changed since the combiner's last lookup (bit n:
    // d3d8_ps_rs[n], words 0 .. 56; device.c), and the switch d3d8tev2old (tev2_off: the key made whole, as before)
    uint32_t ps_dirty[2];
    bool tev2_off;
};

// ---- device.c ----
WlD3d8Memory *d3d8_mem(WlD3d8Device *dev);
const uint8_t *d3d8_guest(WlD3d8Device *dev, uint32_t va, uint32_t bytes);
// ---- memory.c ----
void d3d8_arena_init(D3d8Arena *a, void *base, uint32_t bytes, D3d8Block *blocks, uint32_t cap);
void *d3d8_arena_alloc(D3d8Arena *a, uint32_t bytes, bool high); // 32-byte aligned; high: from the top
bool d3d8_arena_free(D3d8Arena *a, const void *p);                // false: not the arena's
bool d3d8_arena_owns(const D3d8Arena *a, const void *p);
uint32_t d3d8_arena_largest(const D3d8Arena *a);
uint32_t d3d8_arena_size(const D3d8Arena *a, const void *p); // a piece's bytes (0: not one the arena gave)
uint32_t d3d8_arena_piece(const D3d8Arena *a, const void *p);    // its index in a->blocks (a->count: not a piece)
uint32_t d3d8_arena_gap_start(const D3d8Arena *a, uint32_t i);   // the free bytes before piece i: from ...
uint32_t d3d8_arena_gap_end(const D3d8Arena *a, uint32_t i);     // ... to (i == a->count: the arena's end)
WlResult d3d8_memory_init(WlD3d8Device *dev);
void d3d8_memory_fini(WlD3d8Device *dev);
// GX's memory (32-byte aligned) from the arena, or the heap without one; textures given back for room. high: scratch
// and temporaries (the arena's top). NULL: no room.
void *d3d8_mem_get(WlD3d8Device *dev, size_t bytes, bool high);
// ... from free memory alone (the pieces GX is past given back first): nothing waited for, no texture given back
// (vbcache.c's region). NULL: no room.
void *d3d8_mem_get_free(WlD3d8Device *dev, size_t bytes, bool high);
void d3d8_mem_put(WlD3d8Device *dev, void *p);
// A piece GX may still read (bound to a texture map or a target's copy since GX was last waited for) given back: kept
// until GX is past everything sent so far, or at once when its last use was in a frame GX has finished (last_frame:
// wl_gx_frame_index at its last use; D3D8_USED_NOW when not known). With the retire off: at once (the callers waited).
enum { D3D8_USED_NOW = 0xFFFFFFFFu };
void d3d8_mem_retire(WlD3d8Device *dev, void *p, uint32_t last_frame);
// p was a copy of the texture at data_va that is made again (Halo's font cache, its glyphs written between draws),
// given up now: for D3D8_OLD_COPY_FRAMES frames no copy made again (WlD3d8Memory.again) is given p's address, which
// an emulator's texture cache (Dolphin's: by address and a sample of the texels) would take for the copy that was there
void d3d8_mem_old_copy(WlD3d8Device *dev, const void *p, uint32_t data_va);
// Whether a copy of the texture at data_va was given up in the last D3D8_OLD_COPY_FRAMES frames (its next copy is one
// made again, even after the texture was given back for room)
bool d3d8_mem_had_copies(const WlD3d8Device *dev, uint32_t data_va);
// Whether pieces are retired (else the old way: GX waited for before a piece it may read is given back)
bool d3d8_retiring(const WlD3d8Device *dev);
// The pieces GX is past given back (all: wait for GX first; false when that wait failed and some are kept)
bool d3d8_retired_release(WlD3d8Device *dev, bool all);
// The device's waits for GX, each counted and timed at its site (WlD3d8WaitStats): wl_gx_sync, and a fence's wait
// when it has not passed
bool d3d8_sync(WlD3d8Device *dev, WlD3d8WaitSite site);
bool d3d8_fence_wait(WlD3d8Device *dev, WlD3d8WaitSite site, uint32_t fence);
// A scratch buffer of at least `need` elements of `size`: p when it has them, else a larger one (p's contents
// copied when keep) and p given back; NULL with p given back and *cap 0 when there is no room.
void *d3d8_grow(WlD3d8Device *dev, void *p, uint32_t *cap, uint32_t need, size_t size, bool keep);
void d3d8_scratch_trim(WlD3d8Device *dev); // at a present: large scratch given back
void d3d8_scratch_free(WlD3d8Device *dev);
float d3d8_f(uint32_t bits);
uint32_t d3d8_gx_rgba(uint32_t argb); // D3DCOLOR (0xAARRGGBB) to 0xRRGGBBAA
void d3d8_frame_open(WlD3d8Device *dev);
int d3d8_efb_x(const WlD3d8Device *dev, int x); // the EFB's column of a back-buffer column

// ---- raster.c: render states to GX ----
void d3d8_raster_apply(WlD3d8Device *dev, bool perspective_fog, float fog_near, float fog_far);
float d3d8_depth_bias(WlD3d8Device *dev); // the depth's pull toward the eye, 0..1 of the depth buffer
void d3d8_view_apply(WlD3d8Device *dev, bool whole); // the viewport (the D3D one, or the whole back buffer) and scissor
bool d3d8_fog_table(const WlD3d8Device *dev);
bool d3d8_fog_vertex(const WlD3d8Device *dev);

// ---- vertex.c: declarations and fetch ----
bool d3d8_decl_parse(WlD3d8Device *dev, const uint32_t *tokens, uint32_t words, D3d8Decl *out);
void d3d8_decl_from_fvf(uint32_t fvf, D3d8Decl *out);
const D3d8Decl *d3d8_decl_current(WlD3d8Device *dev);
// v[r] of vertex `index` of the streams (stream 0 replaced by data_va/stride when up_va != 0)
bool d3d8_fetch(WlD3d8Device *dev, const D3d8Decl *decl, uint32_t index, uint32_t up_va, uint32_t up_stride,
                float (*v)[4]);
// ... and m vertices at once, into v[0..m): vertex i the index first + i (idx NULL) or idx[i] (each in first..first +
// span - 1). Each element's bytes for the span's vertices checked as one range and converted by a loop of its type,
// for the registers in `live` (bit r: v[r]) alone; those of them no element gives the current values; the other
// registers left as they were (every element's bytes checked still). false: a range not all guest memory (nothing
// reported: d3d8_fetch, vertex by vertex, finds the vertex at fault).
bool d3d8_fetch_draw(WlD3d8Device *dev, const D3d8Decl *decl, uint32_t first, uint32_t span, const uint32_t *idx,
                     uint32_t m, uint32_t up_va, uint32_t up_stride, uint32_t live, float (*v)[D3D8_REGS][4]);
// the switch d3d8fetchold (wl_d3d8_set_fetch_old): the draws' vertices fetched and sent one at a time, as before
bool d3d8_fetch_old(void);
// the switch d3d8drawold (wl_d3d8_set_draw_old): the indices and the elements' conversions as before (draw.c)
bool d3d8_draw_old(void);
// the registers the fixed function reads (light.c, texture_cube.c): the position, blend weights, normal, diffuse,
// specular and texture sets 0..3
enum { D3D8_FF_INPUTS = 0x1Fu | 0xFu << D3D8_VSDE_TEXCOORD0 };

// ---- draw.c ----
typedef struct D3d8DrawSource {
    uint32_t up_va, up_stride;            // the UP forms' vertices (0: the streams)
    const float (*imm)[D3D8_REGS][4];     // immediate mode's vertices (NULL: none; dev->inputs: gathered there)
    uint32_t imm_n;                       // ... how many when indices reference them (0: count)
    bool merged;                          // immediate mode's pending draws as one (batch.c)
    const uint8_t *idx16;                 // the 16-bit indices in the guest's memory (indices NULL; device.c)
    uint32_t idx_base;                    // ... the base vertex added to each
    uint32_t idx_va;                      // (dlist) ... their address (the write watch's and a Lock's: dlist.c)
} D3d8DrawSource;
void d3d8_draw(WlD3d8Device *dev, uint32_t prim, uint32_t count, const uint32_t *indices, uint32_t start,
               const D3d8DrawSource *src);
void d3d8_trace_draw(WlD3d8Device *dev, uint32_t prim, uint32_t count, uint32_t m, bool programmable, bool rhw,
                     bool xf);

// ---- combine.c: the texture stages and pixel shaders as TEV programs ----
void d3d8_state_init(WlD3d8Device *dev); // (wl_d3d8_create: the switch d3d8stateold's)
void d3d8_state_free(WlD3d8Device *dev);
void d3d8_state_log(const WlD3d8Device *dev); // (every 300 presents: the programs kept, found, made)
typedef struct D3d8Combine {
    WlTevProgram tev;                // the program as made (not made when one kept was found)
    const WlTevProgram *program;     // the program applied: tev, or the one kept (combine.c)
    uint8_t texcoords; // bit n: GX texture coordinate n read
    uint8_t colors;    // 1 or 2 colours the vertices send
    float scale[D3D8_STAGES][2]; // each stage's coordinates times these (a linear texture's are in texels)
    D3d8CombineExt x;            // spheres and volumes (d3d8_ext.h)
    uint8_t dependent;           // a bumped reflection's lookups made per vertex at the flat normal (D3D8_DEP_*)
} D3d8Combine;
enum {
    D3D8_DEP_REFLECT = 1u << 0, // stage 3's coordinate the sphere map's of R, the eye's reflection about N
    D3D8_DEP_NORMAL = 1u << 1   // colour 1 the normalization cube map's texel at N, (N / |N| + 1) / 2
};
// A vertex's N (texture coordinates 1 to 3's z, the tangent frame's rows' normal part) and R (the reflection of
// the eye, their w, about N), as xbox/gpu's nv2a_gx.c dependent_vectors makes them
void d3d8_dependent_vectors(const float t[][4], float n[3], float r[3]);
// The program for the draw (fixed function or the pixel shader), the textures bound to its maps.
bool d3d8_combine(WlD3d8Device *dev, bool vertex_fog, D3d8Combine *out);
void d3d8_ps_words(const WlD3d8Device *dev, uint32_t words[D3D8_PS_WORDS]);
// the stages whose coordinates are divided by their q (bit n: stage n): a pixel shader's PROJECT2D and PROJECT3D,
// the fixed function's 2D and volume textures
uint32_t d3d8_projective_stages(const WlD3d8Device *dev, const D3d8Combine *c);
extern const WlD3d8Rs d3d8_ps_rs[D3D8_PS_WORDS];
// combine2: the render states and texture-stage states a draw's TEV program is made from (combine.c's key: the pixel
// shader's words, TEXTUREFACTOR, FOGCOLOR, SPECULARENABLE; the stages' operations, arguments and results), the only
// ones whose change moves WlD3d8Device.state_gen (device.c; every one with the switch d3d8combine2old)
extern uint8_t d3d8_rs_keyed[WL_D3D8_RS_COUNT]; // (filled by d3d8_state_init)
#define D3D8_TSS_KEYED                                                                                                 \
    (1u << WL_D3D8_TSS_COLOROP | 1u << WL_D3D8_TSS_COLORARG0 | 1u << WL_D3D8_TSS_COLORARG1 |                           \
     1u << WL_D3D8_TSS_COLORARG2 | 1u << WL_D3D8_TSS_ALPHAOP | 1u << WL_D3D8_TSS_ALPHAARG0 |                           \
     1u << WL_D3D8_TSS_ALPHAARG1 | 1u << WL_D3D8_TSS_ALPHAARG2 | 1u << WL_D3D8_TSS_RESULTARG)
static inline bool d3d8_rs_moves_state(const WlD3d8Device *dev, WlD3d8Rs rs) {
    return dev->combine2_off || d3d8_rs_keyed[rs] != 0;
}
static inline bool d3d8_tss_moves_state(const WlD3d8Device *dev, WlD3d8Tss tss) {
    return dev->combine2_off || (unsigned)tss >= 32u || ((D3D8_TSS_KEYED >> tss) & 1u) != 0;
}

// ---- batch.c: immediate mode's draws gathered, drawn as one where nothing changed between them ----
// The pending draws drawn (none: nothing): before any change of the state they draw with, any other draw, a clear, a
// present, a target switch, a write of memory they read and a read of what they draw into
void d3d8_batch_flush(WlD3d8Device *dev);
// ... when `changed` (a setter's new value differs from the one the pending draws take)
static inline void d3d8_batch_change(WlD3d8Device *dev, bool changed) {
    if (changed && dev->batch.draws != 0) {
        d3d8_batch_flush(dev);
    }
}
// draw.c's merged draw, its vertices made by the processor: whether it draws each pending draw as that draw alone
// would (orthographic, and so each of them alone; no volume's slice) - else batch.c draws them one at a time
bool d3d8_batch_whole(WlD3d8Device *dev, uint32_t m, bool perspective, const D3d8Combine *c);
// the pending draws and their vertices added to the counts (wl_d3d8_stats: the title's draws since the present)
void d3d8_batch_stats(const WlD3d8Device *dev, WlD3d8Stats *out);
// a vertex shader deleted (device.c): the pending draws drawn, what was found of its program forgotten
void d3d8_batch_vs_gone(WlD3d8Device *dev, const WlD3d8VertexShader *vs);
// the switch d3d8batchold (wl_d3d8_set_batch_old): each immediate-mode draw drawn at its End, as before
bool d3d8_batch_old(void);

// ---- texture.c ----
D3d8Texture *d3d8_texture(WlD3d8Device *dev, uint32_t stage); // the stage's texture made for GX, NULL: none
void d3d8_texture_bind(WlD3d8Device *dev, uint32_t stage, uint32_t map, const D3d8Texture *t);
void d3d8_texture_bind_alpha(WlD3d8Device *dev, uint32_t stage, uint32_t map, const D3d8Texture *t);
void d3d8_textures_invalidate(WlD3d8Device *dev, uint32_t va, uint32_t bytes);
void d3d8_textures_forget(WlD3d8Device *dev, uint32_t key);
void d3d8_textures_clear(WlD3d8Device *dev);
// One texture given back for room (memory.c, the GPU waited for): false when none can go.
bool d3d8_textures_evict(WlD3d8Device *dev);
// The textures given back that make the free piece `bytes` asks for where it costs least (texture.c, evictroom):
// false when it gave none back (the least recently used then, d3d8_textures_evict).
bool d3d8_textures_evict_room(WlD3d8Device *dev, uint32_t bytes);

// ---- program.c: vertex programs ----
// A program decoded from its instructions (count of them, four words each), with its compiled-ahead functions when
// the title has them (wl_xb_title_vsh_natives), and its shape (vs->shape)
void d3d8_program_compile(WlD3d8Device *dev, const uint32_t *instructions, uint32_t count, WlD3d8VertexShader *vs);
// The draw's position on GX's transform unit (the program's shape and the draw allow it): the position matrix and
// the projection (the back buffer in pixels: d3d8_view_apply whole), the depth bias folded in; false: the processor's
typedef struct D3d8ProgramPlan {
    bool perspective;
    float pos[3][4], proj[4][4];
    float fog_near, fog_far;     // (perspective) the planes for GX's fog
} D3d8ProgramPlan;
bool d3d8_program_plan(WlD3d8Device *dev, uint32_t m, const D3d8Decl *decl, bool immediate,
                       const D3d8StencilDraw *sten, float bias, D3d8ProgramPlan *plan);
// plan: every kept plan forgotten (the constants' generation wrapped)
void d3d8_plan_forget(WlD3d8Device *dev);
// ... and a constant set to another value (device.c): the constants' generation moved
static inline void d3d8_constants_moved(WlD3d8Device *dev) {
    if (++dev->cgen == 0) {
        d3d8_plan_forget(dev);
    }
}
// The draw's m vertices run (the outputs it reads alone) into dev->verts: their colours and coordinates; with xf
// their position v0's as fetched (x, y, depth: GX's transform unit's), else the program's in pixels with its w;
// immediate: immediate mode's vertices (every register its own at each vertex)
bool d3d8_program_vertices(WlD3d8Device *dev, uint32_t m, const D3d8Combine *c, bool xf, bool immediate);
// The layout set (wl_gx_direct_layout), as the draw's program.c words have it where it made them (the coordinates
// sent, those GX's texgen makes from another's input, and their generators after the layout); the coordinates of a
// draw without them the identity
void d3d8_program_layout(WlD3d8Device *dev, WlGxDirectLayout *layout);
// skintex: whether the draw's palette is split (more than ten matrices: D3d8SkinSplit), and a piece's matrices (bit j
// of have: the draw's matrix j, ten at most) loaded as GX's position matrices 0.. with the index word (the first) of
// each vertex its n references at seq name written to match (words: the draw's, count words a vertex)
bool d3d8_skin_split(const WlD3d8Device *dev);
void d3d8_skin_piece(WlD3d8Device *dev, uint64_t have, const uint32_t *seq, uint32_t n, uint32_t *words,
                     uint32_t count);
// (draw.c) the scratch of a draw's m GX vertices of `count` words each, where emit_words sends them from; NULL: no room
uint32_t *d3d8_words_room(WlD3d8Device *dev, uint32_t m, uint32_t count);
// A draw nothing of whose vertices the processor makes (its position GX's transform unit's, its colours and fog the
// same at every vertex, its coordinates GX's texgen's from registers as fetched): the colours' words each vertex sends
// (count of them: the layout's colours) and the registers GX reads from the vertex buffer's arrays (vbcache.c: v0 and
// the coordinates' sources). dev->words set as for a draw program.c made the words of; false: not such a draw.
// approxenv: the words of a cached draw made once from its vertices into the arrays besides the registers (outputs no
// constant reaches: a coordinate's (s, t), a colour's word; the normal GX lights colour 0 from), the program run for
// them when the arrays are made (d3d8_program_derive). All zero: none (the registers alone). Part of the arrays' key.
enum { D3D8_DER_ALPHA_NONE, D3D8_DER_ALPHA_SQUARE, D3D8_DER_ALPHA_COMPONENT };
typedef struct D3d8Derived {
    uint32_t serial; // the program's (WlXboxVshProgram.serial)
    uint32_t regs;   // the input registers they read (fetched with the arrays')
    uint16_t live;   // the outputs the program is run for (WL_XBOX_VSH_LIVE_*)
    uint8_t stages;  // the coordinates made as (s, t) in the arrays (sent, read at their index)
    uint8_t sphere;  // ... of them, a cube map's sphere-map coordinate of the direction (d3d8_sphere_st_fast)
    uint8_t colors;  // bit c: colour c's word in the arrays (each vertex's own, read at its index)
    uint8_t lit;     // 1: the normal v[normal] in the arrays (GX's lighting of colour 0: program_light.c)
    uint8_t normal;
    uint8_t alpha; // lit: colour 0's alpha (D3D8_DER_ALPHA_*: none, |v[alpha_reg]|^2, alpha_sign v[alpha_reg][alpha_c])
    uint8_t alpha_reg, alpha_c;
    uint8_t projective; // of stages, those divided by q at each vertex (as stage_coord)
    // spheremap: bit 0, the normal v[normal] in the arrays (not lit: a sphere map's direction GX's texgen reads, through
    // the camera's frame); bit 1, colour 1 (in the arrays) a bumped reflection's N's colour (N / |N| / 2 + 1/2, alpha 1)
    uint8_t spheremap;
    float alpha_sign;
    float scale[D3D8_STAGES][2]; // a coordinate's scale (a linear texture's texels; 1 for a sphere map)
    // sphere2: the words of stages that read constants too (D3d8ProgramShape.const_t), made for the
    // constants whose 64-bit hash is ckey (0, 0: none: every derived word the vertices' alone); of them `volume`, a
    // volume's (its slice chosen at each draw by its vertices' mean r: d3d8_program_cached_volume)
    uint32_t ckey[2];
    uint8_t volume, pad2[3];
} D3d8Derived;
typedef struct D3d8CachedDraw {
    uint32_t colors[2], count;
    uint32_t regs;       // bit r: v[r] read from the arrays
    D3d8Derived derived; // approxenv: the words made from the vertices too (serial 0: none)
} D3d8CachedDraw;
bool d3d8_program_cached(WlD3d8Device *dev, uint32_t m, const D3d8Combine *c, const D3d8Decl *decl,
                         D3d8CachedDraw *out);
// approxenv: the derived words of m vertices (fetched into dev->inputs: d->regs) into words (count a vertex): stage n's
// (s, t) at at_tex[n], the normal at at_normal, colour c's word at at_color[c]; false: not to be kept (a normal not of
// unit length for GX's lighting, no room). vbroom: at_normal D3D8_AT_NONE: the normal checked, not stored (vbcache.c
// keeps it as a column of the fetched register's x, y, z)
enum { D3D8_AT_NONE = 0xFF };
bool d3d8_program_derive(WlD3d8Device *dev, const D3d8Derived *d, uint32_t m, uint32_t *words, uint32_t count,
                         const uint8_t at_tex[D3D8_STAGES], uint8_t at_normal, const uint8_t at_color[2]);
// ---- texture_cube.c (spheremap): a cube map's sphere map in the camera's frame ----
// The map of `cube` (its sphere map's picture, texture_cube.c's) made again in the frame `want` (rows: the frame's x, y
// and z in the cube's directions, z toward the eye), or one made lately within a few degrees of it; *frame the frame
// it was made in (GX's texgen reads it at the normal through those rows, its y negated). NULL: none (no room, the
// remakes of the frame spent): the draw's coordinate the processor's.
const D3d8Texture *d3d8_spheremap_view(WlD3d8Device *dev, const D3d8Texture *cube, const float want[3][3],
                                       float frame[3][3]);
void d3d8_spheremap_free(WlD3d8Device *dev);
// the camera map's texels made from the cube's sphere map (RGBA8, `size` a side) for the frame q (texture_cube.c,
// exported for the tests): out an RGBA8 picture of `out_size` a side in GX's tiles
void d3d8_spheremap_make(const uint8_t *cube_image, uint32_t size, const float q[3][3], uint8_t *out, uint32_t out_size);

// ---- program_light.c (skinlight): colour 0 by GX's lighting channel ----
// The program's colour-0 shape (shape->lit; kind D3D8_LIT_NONE when it is not GX's)
void d3d8_lit_shape(const WlXboxVshProgram *program, const D3d8Decl *decl, D3d8LitShape *lit);
// Whether GX lights the draw's colour 0 (its m vertices fetched into dev->inputs; palette: its position on the matrix
// palette skin_plan made, else on the position matrix): dev->lit made for the draw, or false (counted by why)
bool d3d8_lit_plan(WlD3d8Device *dev, uint32_t m, bool palette);
// ... and loaded after the layout (the lighting, the palette's normal matrices, the lit channel's white material)
void d3d8_lit_load(WlD3d8Device *dev);
// approxskin: the program's colour-1 highlight and reflection shapes (shape->approx; none: 0 and 0)
void d3d8_approx_shape(const WlXboxVshProgram *program, D3d8ProgramShape *shape);
// Whether GX makes a lit palette draw's colour 1 (two: it is sent) and its reflection coordinates among `stages`
// (cube maps', not projective): dev->approx made for the draw (its lights in dev->lit.lighting, its texture matrices
// loaded), or false (nothing changed; counted by why). After d3d8_lit_plan.
bool d3d8_approx_plan(WlD3d8Device *dev, uint32_t m, bool two, uint32_t stages);
// ---- keyed.c: a program keyed by one register (particles) ----
void d3d8_keyed_shape(const WlXboxVshProgram *program, const D3d8Decl *decl, D3d8KeyedShape *ks);
// whether the current program is keyed and the switch d3d8particlesold is off
bool d3d8_keyed_on(const WlD3d8Device *dev);
// a draw's keys and tables, its m vertices fetched into dev->inputs, and the position plan's probe p (GX's position
// from the clip-space (x, y, w) sent); false: the processor's
bool d3d8_keyed_plan(WlD3d8Device *dev, uint32_t m, D3d8ProgramProbe *p);
// whether this draw is keyed (d3d8_keyed_plan made its tables)
bool d3d8_keyed_now(const WlD3d8Device *dev);
// the outputs live (WL_XBOX_VSH_LIVE_*) and the clip-space x, y and w into dev->outputs, the program not run; a
// coordinate's r and q only for the stages of zw (bit n)
void d3d8_keyed_vertices(WlD3d8Device *dev, uint32_t m, unsigned live, uint32_t zw);
// vtx2: the same with the position's columns and the coordinates of the stages `plain` straight into GX's words
// (count a vertex: the clip-space x, y, w at words 0..2, stage n's s and t at at[n] times scale[n]); the stages done,
// and D3D8_KEYED_POSITION_DONE where the position's words are made
#define D3D8_KEYED_POSITION_DONE 0x80000000u
typedef struct D3d8KeyedWords {
    uint32_t *words;
    uint32_t count;
    uint32_t plain, projective;
    uint8_t at[D3D8_STAGES];
    float scale[D3D8_STAGES][2];
} D3d8KeyedWords;
uint32_t d3d8_keyed_words(WlD3d8Device *dev, uint32_t m, unsigned live, uint32_t zw, const D3d8KeyedWords *kw);
void d3d8_keyed_free(WlD3d8Device *dev); // (its scratch given back: wl_d3d8_destroy)
// ... its materials, after the layout and d3d8_lit_load
void d3d8_approx_load(WlD3d8Device *dev);
// skinkeys (program.c): whether this palette draw is blended by the processor (D3d8SkinBlend), and a vertex's
// clip-space rows by its pair's blend
bool d3d8_blend_on(const WlD3d8Device *dev);
bool d3d8_skinkeys_old(void); // (the switch d3d8skinkeysold)
bool d3d8_skinrest_old(void);  // (the switch d3d8skinrestold: program_light.c)
// skinrest: a split draw's piece (k matrices and their normal matrices, d3d8_skin_piece) put in GX's eye space where
// the draw's point lights are (dev->lit.eye): the position matrices times K^-1, the normal matrices times R
void d3d8_lit_eye_piece(const WlD3d8Device *dev, float (*pos)[3][4], float (*normals)[3][3], unsigned k);
void d3d8_blend_rows(const WlD3d8Device *dev, uint32_t vertex, float rows[4][4]);
// skinkeys (program_light.c): whether a lit palette draw's colour 1 (d1) and the reflection of stages tex (one bit) can
// be made by the processor from each vertex's world position and normal as approxskin's shape has them, and those
// made into dev->outputs (the program not run for them)
bool d3d8_skin_eval_ok(const WlD3d8Device *dev, bool d1, uint32_t tex);
void d3d8_skin_eval(WlD3d8Device *dev, uint32_t m, bool d1, uint32_t tex);
// vtx2: the same straight into the draw's words (count a vertex, colour 1 at word d1_at, the reflection at t_at as
// t_kind: D3D8_EVAL_SPHERE its direction, three words; D3D8_EVAL_ST its sphere map's (s, t)), the outputs not written
enum { D3D8_EVAL_NONE, D3D8_EVAL_SPHERE, D3D8_EVAL_ST };
void d3d8_skin_eval_words(WlD3d8Device *dev, uint32_t m, bool d1, uint32_t tex, uint32_t *words, uint32_t count,
                          uint32_t d1_at, uint32_t t_at, unsigned t_kind);
// skin4 (skin_memo.c): d3d8_skin_eval_words' words kept across frames, found again only for the same numbers: each
// key's D3D8_SKIN_MEMO_KEY words (its world rows and normal matrix as the draw laid them out), the constants read, and
// at each vertex its position, its normal (register reg) and its key. find: true when the words were copied into the
// draw's (d1_words at d1_at, t_words at t_at, count a vertex); keep: after they were made, the draw kept if an earlier
// frame drew the same keys and constants (lookup, sig, usable: find's)
enum { D3D8_SKIN_MEMO_KB = 256, D3D8_SKIN_MEMO_KEY = 21, D3D8_SKIN_MEMO_CONSTS = 16 };
typedef struct D3d8SkinMemoDraw {
    uint32_t m, flags, keys, consts, outs, d1_words, t_words;
    const uint32_t *key_words; // (keys of key_stride words, the first D3D8_SKIN_MEMO_KEY read)
    uint32_t key_stride;
    const uint32_t *const_words; // (consts of them)
    const uint8_t *slot;         // (each vertex's key)
    unsigned reg;                // (the normal's input register)
    uint32_t *words, count, d1_at, t_at;
    uint32_t lookup, sig;
    bool usable;
} D3d8SkinMemoDraw;
bool d3d8_skin_memo_find(WlD3d8Device *dev, D3d8SkinMemoDraw *d);
void d3d8_skin_memo_keep(WlD3d8Device *dev, const D3d8SkinMemoDraw *d);
bool d3d8_skin4_old(void); // (the switch d3d8skin4old: skin_memo.c)
bool d3d8_litplan_old(void); // (the switch d3d8litplanold: program_light.c)
bool d3d8_drawoh2_old(void); // (the switch d3d8drawoh2old: draw.c)
bool d3d8_planmemo_old(void); // (the switch d3d8planmemoold: program.c; read by program_light.c and keyed.c)
bool d3d8_vtx2_old(void); // (the switch d3d8vtx2old: program.c; read by program_light.c and keyed.c)
bool d3d8_skin3_old(void);  // (the switch d3d8skin3old: program.c; read by program_light.c)
// slice: program_light.c's alpha-slice kernels the console runs by paired singles against C's, over
// `rounds` chunks of numbers: the results that differ (0 where C is the only way: the host, ppc-be)
unsigned d3d8_slice_check(unsigned rounds);
bool d3d8_drawoh3_old(void); // (the switch d3d8drawoh3old: draw.c; read by vbcache.c)
bool d3d8_pv3_old(void); // (the switch d3d8pv3old: program.c; read by program_light.c and keyed.c)
// pv3: the per-vertex kernels the console runs by paired singles (program.c, program_light.c) against
// C's over `rounds` sets of numbers: the words that differ (0 where C is the only way: the host, ppc-be)
unsigned d3d8_pv3_check(unsigned rounds);
// watchask: the write watch's answers kept (WlD3d8Memory.written_kept, gen). An entry under the watch
// keeps a D3d8WatchKept: the generation its "not written" holds at (gen 0: none; set to 0 whenever it is armed) and
// its ranges' region bits. d3d8_watch_kept says whether it holds now: the generation the same (one load), or no move
// since for a page of its bits' regions (a load a bit; then kept at the generation read), so that the entry is not
// asked about again until a page of its regions moved it. d3d8_watch_first is what a set of asks starts with (gen 0
// where nothing is kept: the guest's "d3d8watchaskold" gives the device no written_kept), d3d8_watch_ask asks about
// one range and leaves the generation all of the set's answers so far hold at (0: not all kept) and their bits,
// d3d8_watch_spans asks about n ranges in turn (the entry's kept set from their answers when none was written).
#define D3D8_WATCH_FIRST 0xFFFFFFFFu
static inline bool d3d8_watch_kept(const WlD3d8Device *dev, D3d8WatchKept *k) {
    const uint32_t *gen = dev->cfg.mem.gen;
    uint32_t g, bits;

    if (k->gen == 0) {
        return false;
    }
    g = __atomic_load_n(&gen[0], __ATOMIC_ACQUIRE);
    if (g == k->gen) {
        return true;
    }
    for (bits = k->bits; bits != 0; bits &= bits - 1u) {
        if ((int32_t)(__atomic_load_n(&gen[1u + (uint32_t)__builtin_ctz(bits)], __ATOMIC_RELAXED) - k->gen) > 0) {
            return false;
        }
    }
    k->gen = g; // (nothing of its regions moved up to g)
    return true;
}
static inline D3d8WatchKept d3d8_watch_first(const WlD3d8Device *dev) {
    D3d8WatchKept k;

    k.gen = dev->cfg.mem.written_kept != NULL && dev->cfg.mem.gen != NULL ? D3D8_WATCH_FIRST : 0u;
    k.bits = 0;
    return k;
}
static inline bool d3d8_watch_ask(WlD3d8Device *dev, uint32_t va, uint32_t bytes, uint32_t stamp, D3d8WatchKept *acc) {
    const WlD3d8Memory *m = &dev->cfg.mem;
    uint32_t k = 0, bits = 0;
    bool w;

    if (acc->gen == 0) {
        return m->written(m->ctx, va, bytes, stamp);
    }
    w = m->written_kept(m->ctx, va, bytes, stamp, &k, &bits);
    acc->gen = !w && k != D3D8_WATCH_FIRST && (acc->gen == D3D8_WATCH_FIRST || acc->gen == k) ? k : 0u;
    acc->bits |= bits;
    return w;
}
// (the answers kept, *entry from a set of asks that found nothing written)
static inline void d3d8_watch_keep(D3d8WatchKept *entry, D3d8WatchKept acc) {
    entry->gen = acc.gen == D3D8_WATCH_FIRST ? 0u : acc.gen;
    entry->bits = acc.bits;
}
static inline bool d3d8_watch_spans(WlD3d8Device *dev, uint32_t n, const uint32_t *va, const uint32_t *bytes,
                                    const uint32_t *stamp, D3d8WatchKept *entry) {
    D3d8WatchKept acc;
    uint32_t s;

    if (d3d8_watch_kept(dev, entry)) {
        return false;
    }
    acc = d3d8_watch_first(dev);
    for (s = 0; s < n; s++) {
        if (d3d8_watch_ask(dev, va[s], bytes[s], stamp[s], &acc)) {
            return true;
        }
    }
    d3d8_watch_keep(entry, acc);
    return false;
}
// planmemo2 (program.c): the draw's vertices as a range of its streams from vertex lo (d3d8_draw's hook,
// before d3d8_program_plan; D3D8_PLAN_NO_SOURCE: none, its vertices immediate, of user memory or spread). The plans'
// work at each vertex that reads the vertices alone (keys, slots, checks) is kept by that source under the runtime's
// write watch: d3d8_pm_find finds the draw's (1: kept, *v the slots, data words, keys and flags kept; 0: seen
// before unchanged: d3d8_pm_keep keeps what the draw makes; -1: neither), d3d8_pm_flags / d3d8_pm_set_flags the
// draw's flags (0: none, or no entry)
enum { D3D8_PLAN_NO_SOURCE = 0xFFFFFFFFu };
enum { D3D8_PM_SKIN = 1, D3D8_PM_KEYED = 2 };
enum {
    D3D8_PM_RS_SNAP = 1u << 0,    // (skin) rigid_snap snapped the weights
    D3D8_PM_RS_REFUSED = 1u << 1, // (skin) ... refused (a weight out of range)
    D3D8_PM_UNIT_OK = 1u << 2,    // (lit) every input normal of unit length
    D3D8_PM_UNIT_NO = 1u << 3,    // (lit) ... not
    D3D8_PM_RS_NONE = 1u << 4,    // (skin) rigid_snap had none to snap
    D3D8_PM_MANY = 1u << 5        // (keyed) more keys than a draw takes
};
typedef struct D3d8PmView {
    const uint8_t *slot;
    const uint32_t *data;
    uint32_t words, keys, flags;
} D3d8PmView;
void d3d8_plan_source(WlD3d8Device *dev, uint32_t lo);
int d3d8_pm_find(WlD3d8Device *dev, uint32_t m, uint32_t kind, D3d8PmView *v);
void d3d8_pm_keep(WlD3d8Device *dev, uint32_t m, const uint8_t *slot, const uint32_t *data, uint32_t words,
                  uint32_t keys, uint32_t flags);
uint32_t d3d8_pm_flags(const WlD3d8Device *dev, uint32_t m);
void d3d8_pm_set_flags(WlD3d8Device *dev, uint32_t m, uint32_t flags);
void d3d8_pm_free(WlD3d8Device *dev);

// ---- vbcache.c: vertex buffers converted once into GX's arrays ----
// A draw's vertices (the registers of D3d8CachedDraw.regs: v0's x, y, z, each other's x, y) as GX's arrays: vertex i's
// words at words + i * count, register r's first at at[r]. Kept by the draw's first vertex, vertex count and each
// register's element (its address, stride, type), made at the second draw of the same vertices unchanged (the write
// watch, WlD3d8Memory.written, or a Lock: wl_d3d8_invalidate), the least recently drawn given back past a budget.
typedef struct D3d8VbcArrays {
    const uint32_t *words;
    uint32_t count;
    uint8_t at[D3D8_REGS];
    // approxenv: the derived words' places (D3d8Derived): a stage's (s, t), the normal, a colour's word (0: none)
    uint8_t at_tex[D3D8_STAGES], at_normal, at_color[2];
    // vbroom: register r's words an array of their own (cols[r], col_stride[r] bytes a vertex; NULL: words + at[r]),
    // the derived normal's (col_normal, 12 bytes a vertex; NULL: words + at_normal), the derived words those of `has`
    // (D3D8_VBC_HAS_*: their places then from 0)
    const uint32_t *cols[D3D8_REGS], *col_normal;
    uint8_t col_stride[D3D8_REGS];
    uint8_t has;
} D3d8VbcArrays;
enum { D3D8_VBC_HAS_NORMAL = 1u << 0, D3D8_VBC_HAS_COLOR0 = 1u << 1, D3D8_VBC_HAS_TEX0 = 1u << 3 };
typedef struct D3d8VbCache D3d8VbCache;
enum { D3D8_VBC_DEFAULT_KB = 1024 };
bool d3d8_vbcache_on(const WlD3d8Device *dev);
// the draw's arrays for m vertices from `lo` of the declaration's streams (dev->inputs room for m vertices, its
// contents not kept); false: not kept (yet), the draw fetched and made as before
// (approxenv: derived, NULL or serial 0 for none: its words made into the arrays too, D3d8Derived)
bool d3d8_vbcache_find(WlD3d8Device *dev, const D3d8Decl *decl, uint32_t lo, uint32_t m, uint32_t regs,
                       const D3d8Derived *derived, D3d8VbcArrays *out);
// the arrays given to GX (after the layout) for the coordinates dev->words sends
void d3d8_vbcache_arrays(WlD3d8Device *dev, const D3d8VbcArrays *a);
// sphere2 (program.c): a draw from the arrays whose derived words read constants (D3d8Derived.ckey) counted, and each of
// its volume stages' r summed over its m vertices from v0's array (dev->x.r_sum, r_count: d3d8_volume_bind's slice, as
// the processor's coordinates would have summed it, within a rounding)
void d3d8_program_cached_volume(WlD3d8Device *dev, const D3d8Derived *d, const D3d8VbcArrays *a, uint32_t m);
void d3d8_vbcache_invalidate(WlD3d8Device *dev, uint32_t va, uint32_t bytes); // (wl_d3d8_invalidate: a Lock)
// (memory.c) the arrays' region given back for room (every array given up; not while the draw being made reads one):
// false when there is none to give
bool d3d8_vbcache_evict(WlD3d8Device *dev);
void d3d8_vbcache_free(WlD3d8Device *dev); // (wl_d3d8_destroy, GX waited for)
// skinarrays: a skinned (palette) draw's buffer as GX's arrays. Its words that the vertex's inputs alone
// make (D3D8_WK_REG.., words_from_outputs's kinds: v0, the normal, a coordinate GX's texgen makes from a register, a
// lit alpha of an input) are kept as arrays, each vertex's key (D3d8Skin.slot) and the vertices the draw's plan reads
// (its stand-ins: vertex 0, each key's first, approxskin's samples) with them; the entry is a rigid one's (its
// streams watched, its memory vbcache's) keyed by the program too. A later draw of the same vertices fetches its
// stand-ins alone (dev->inputs[0..n-1]) and plans and makes them as a draw of n vertices (dev->ska set: the draw's own
// count for its minimums, approxskin's samples among them); when its words' kinds are the arrays' and the stand-ins'
// words theirs, GX reads the kept words at each vertex's index, sent beside its matrix byte(s) (made again from the
// keys when their index words move) and the words the same at every vertex (gx_direct.h's mixed layout).
enum { D3D8_SKA_NONE = 0, D3D8_SKA_MAKE, D3D8_SKA_HIT, D3D8_SKA_SAMPLES = 5, D3D8_SKA_STANDINS = 1 + D3D8_SKIN_KEYS + 5 };
typedef struct D3d8SkinHit {
    int state;                         // D3D8_SKA_*: NONE (as before), MAKE (made as before, then the arrays), HIT
    void *entry;                       // (vbcache.c's)
    uint32_t m;                        // the draw's vertices
    uint32_t n;                        // HIT: its stand-ins, vertex at[j] of the draw at dev->inputs[j]
    uint32_t at[D3D8_SKA_STANDINS];
    uint8_t sample[D3D8_SKA_SAMPLES]; // HIT: approxskin's sample k's stand-in
    // ready to draw (d3d8_vbcache_skin_make, _use): the arrays (stride bytes a vertex; attribute a's first word at
    // words + off[a]), the layout's indexed attributes, the matrix bytes by vertex, the words every vertex sends
    const uint32_t *words;
    uint32_t stride;
    uint8_t off[12];
    uint16_t indexed;
    const uint8_t *matrix;
    uint32_t uniform[D3D8_WORDS_MAX], uniforms;
    uint32_t version; // (dlist) the matrix bytes' version: another at each write of them (a display list's key)
} D3d8SkinHit;
bool d3d8_skinarrays_old(void); // (the switch d3d8skinarraysold)
// the draw's state: NONE (not kept: the draw as before), MAKE (seen before unchanged: the draw made as before, then
// d3d8_vbcache_skin_make), HIT (its stand-ins listed: fetched and planned, then d3d8_vbcache_skin_use)
int d3d8_vbcache_skin_find(WlD3d8Device *dev, const D3d8Decl *decl, uint32_t lo, uint32_t m, uint32_t regs,
                           D3d8SkinHit *h);
// MAKE: the arrays made from the draw's words (dev->words, the m vertices'), when every word is kept or the same at
// every vertex; true: h ready to draw
bool d3d8_vbcache_skin_make(WlD3d8Device *dev, D3d8SkinHit *h);
// HIT: the stand-ins' words (dev->words, h->n vertices') against the arrays; true: h ready to draw, false: the draw
// to be made as before (counted)
bool d3d8_vbcache_skin_use(WlD3d8Device *dev, D3d8SkinHit *h);
// h's arrays given to GX (after the layout)
void d3d8_vbcache_skin_arrays(const D3d8SkinHit *h);
// (program.c) a key's index word (its matrix's, approxskin's texture matrix's row in its second byte), and approxskin's
// sample k of `samples` among a draw's m vertices (dev->ska's stand-in)
uint32_t d3d8_skin_index_word(const WlD3d8Device *dev, unsigned key);
uint32_t d3d8_skin_sample(const WlD3d8Device *dev, uint32_t m, unsigned k, unsigned samples);

// ---- dlist.c: a draw from the arrays as a GX display list ----
// A draw from the vertex buffers' arrays (vbcache.c, rigid or skinned) sends the same bytes at every frame while its
// indices, its layout's stores and the words every vertex sends are unchanged: its primitives are recorded once into
// a display list (gx_direct.h, dlist) and called after. An entry is kept by the draw's indices (their address and
// count, the base vertex, the primitive), made at an array draw, its indices' bytes under the write watch (a Lock:
// d3d8_dlist_invalidate); at a later draw they are not read while unchanged (their range kept), and a list is made at
// the first array draw that finds them so, then called by each draw of the same bytes (the shape, the base, the words,
// a skinned draw's matrix bytes' version: D3d8DlList's key; two a draw's indices, its passes). Their memory is a
// region of D3D8_DL_DEFAULT_KB, the least recently called given up for room, a list given up retired until GX is past
// the last frame that called it. "d3d8dlistold" (WL_XB_D3D8DLISTOLD=1): every draw's indices read and its primitives
// sent, as before.
enum { D3D8_DL_DEFAULT_KB = 512, D3D8_DL_WORDS = 4 }; // (a list's key keeps at most D3D8_DL_WORDS words)
typedef struct D3d8DlHit {
    void *entry;                    // (dlist.c's: the draw's indices kept; NULL: none)
    bool unread;                    // its indices not read (unchanged): read before anything reads p.seq
    bool keyed;                     // the key below a draw dlist.c takes (an entry may be made at its emit)
    uint32_t va, count, base, prim; // the key: the indices' address and count, the base vertex, the primitive
    uint32_t l16, h16;              // (read) their smallest and largest, for d3d8_dlist_noted
    const uint8_t *idx;             // the indices' bytes (the draw's src->idx16: their sum, d3d8_dlist_noted)
} D3d8DlHit;
bool d3d8_dlist_old(void); // (the switch d3d8dlistold)
bool d3d8_dlist_on(const WlD3d8Device *dev);
// The draw's 16-bit indices (src->idx16, at src->idx_va) looked up: true when an entry keeps them unchanged since they
// were read (*l16, *h16 their smallest and largest; hit->unread: the caller reads them only where they are needed);
// false: the caller reads them (and, at an array draw, d3d8_dlist_noted)
bool d3d8_dlist_indices(WlD3d8Device *dev, const D3d8DrawSource *src, uint32_t prim, uint32_t count, uint32_t *l16,
                        uint32_t *h16, D3d8DlHit *hit);
// An array draw whose indices were read (hit->l16, h16): its entry made (or its range noted again after a write)
void d3d8_dlist_noted(WlD3d8Device *dev, D3d8DlHit *hit);
// The draw's list of the same bytes called (the layout set's `shape`, the references' base, the n words every vertex
// sends, a skinned draw's matrix bytes' `version`, 0 for a rigid draw's): false when none is (none called)
bool d3d8_dlist_call(WlD3d8Device *dev, D3d8DlHit *hit, uint64_t shape, uint32_t base, const uint32_t *words,
                     uint32_t n, uint32_t version);
// Room for a new list of `bytes` for the draw (32-byte aligned memory GX reads): NULL when none is to be made now
// (no room, its indices not seen unchanged, made again too often)
void *d3d8_dlist_room(WlD3d8Device *dev, D3d8DlHit *hit, uint32_t bytes);
// The list recorded into d3d8_dlist_room's memory kept with its key and called (true); list NULL or its bytes 0: the
// room given back (false)
bool d3d8_dlist_made(WlD3d8Device *dev, D3d8DlHit *hit, void *room, const WlGxDirectList *list, uint32_t base,
                     const uint32_t *words, uint32_t n, uint32_t version);
void d3d8_dlist_invalidate(WlD3d8Device *dev, uint32_t va, uint32_t bytes); // (a Lock: d3d8_vbcache_invalidate's)
void d3d8_dlist_free(WlD3d8Device *dev);                                    // (d3d8_vbcache_free's: GX waited for)
// The region's size for the devices whose region is had after this (0: D3D8_DL_DEFAULT_KB; a test's smaller one)
void d3d8_dlist_set_kb(uint32_t kb);

// ---- fetchcache.c: vertex buffers' converted inputs kept across draws ----
typedef struct D3d8FetchCache D3d8FetchCache;
enum { D3D8_FC_DEFAULT_KB = 512 };
// the draw's m vertices from `lo` of the declaration's streams (no user pointer, not spread) into v, the registers
// `live` as d3d8_fetch_draw makes them, the kept conversions copied from the cache; false: not kept (yet, or the
// cache off): v's contents undefined, the draw fetched as before
bool d3d8_fetchcache_draw(WlD3d8Device *dev, const D3d8Decl *decl, uint32_t lo, uint32_t m, uint32_t live,
                          float (*v)[D3D8_REGS][4]);
void d3d8_fetchcache_invalidate(WlD3d8Device *dev, uint32_t va, uint32_t bytes); // (wl_d3d8_invalidate: a Lock)
void d3d8_fetchcache_free(WlD3d8Device *dev);

// ---- vbmem: the vertex caches' room lent by the arena ----
// Each cache (vbcache.c, fetchcache.c) short of room in its budget at a frame asks the arena for one piece of its
// free memory (d3d8_mem_get_free: no texture given back for it) when the largest free piece holds it and
// D3D8_LEND_MARGIN_KB more and no texture was made for D3D8_LEND_SETTLE_FRAMES (a level's textures that still come in
// would be given room lower in the arena than it, and its scratch above them: a10 to d40 gave back twice the textures
// lent so), after a piece given back not before D3D8_LEND_RETRY_FRAMES (doubled at each, to D3D8_LEND_RETRY_MAX).
// memory.c gives the pieces back before any texture (d3d8_lent_back: the arrays' retired, GX may read them; the
// inputs' at once). d3d8vbmemold: none lent, and the least recently drawn found by a scan, as before. vbroom: the
// arrays' piece D3D8_VBC_LEND_ROOM_KB (their columns shared, Halo's d20 and c40 hold theirs in MEM1's 1 MB and a30's
// arena has no 2 MB free piece; d3d8vbroomold: D3D8_VBC_LEND_KB).
enum {
    D3D8_VBC_LEND_KB = 1024,
    D3D8_VBC_LEND_ROOM_KB = 512,
    D3D8_FC_LEND_KB = 1024,
    D3D8_LEND_MARGIN_KB = 1024,
    D3D8_LEND_SETTLE_FRAMES = 300,
    D3D8_LEND_RETRY_FRAMES = 600,
    D3D8_LEND_RETRY_MAX = 19200,
};
bool d3d8_vbmem_old(void);
bool d3d8_vbroom_old(void); // (the switch d3d8vbroomold: vbcache.c)
bool d3d8_vbcache_lend_back(WlD3d8Device *dev);    // false: none lent, or the draw being made reads from it
bool d3d8_fetchcache_lend_back(WlD3d8Device *dev); // false: none lent
bool d3d8_lent_back(WlD3d8Device *dev);            // (memory.c, before a texture is given back) either given back
bool d3d8_lend_ok(WlD3d8Device *dev, uint32_t bytes); // textures settled, the arena's largest free piece holds bytes + margin

// ---- fetch3: the fetch and the kept conversions cheaper (vertex.c, fetchcache.c) ----
bool d3d8_fetch3_old(void); // (wl_d3d8_set_fetch3_old: the way before)
// a kept draw's other registers (fetchcache.c): d3d8_fetch_draw's of the m vertices from lo for the registers `live`
// but those `kept`, whose elements' ranges are not looked at again (looked at when the draw was kept, under the write
// watch since, in memory that stays the guest's: the caller copies them from the cache)
bool d3d8_fetch_draw_rest(WlD3d8Device *dev, const D3d8Decl *decl, uint32_t lo, uint32_t m, uint32_t live,
                          uint32_t kept, float (*v)[D3D8_REGS][4]);
// the kept conversions' cache and its block made at the device's creation (device.c) and at a new budget, not at the
// first entry made (mid-level: memheap's post); nothing with d3d8fetch3old or no write watch
void d3d8_fetchcache_init(WlD3d8Device *dev);

// ---- fetchexp: the floats' and NORMPACKED3's fetch and the kept copies two vertices a turn ----
bool d3d8_fetchexp_old(void); // (wl_d3d8_set_fetchexp_old, vertex.c: the way before)
// a kept draw's other registers (fetchcache.c): d3d8_fetch_draw_rest's, its plan's list of the elements it leaves to
// the fetch (els[0..n), in the declaration's order: those of the registers not kept) looked at alone
bool d3d8_fetch_draw_els(WlD3d8Device *dev, const D3d8Decl *decl, uint32_t lo, uint32_t m, uint32_t live,
                         const uint8_t *els, uint32_t n, float (*v)[D3D8_REGS][4]);

// ---- draw4: a draw's own work less (draw.c, program.c's dispatch, fetchcache.c) ----
extern bool d3d8_draw4_off; // (wl_d3d8_set_draw4_old, draw.c: the way before; read in place on every draw)
static inline bool d3d8_draw4_old(void) {
    return d3d8_draw4_off;
}

// ---- texbind: a colour-indexed texture's bind held like the others' (texture.c) ----
extern bool d3d8_texbind_off; // (wl_d3d8_set_texbind_old, texture.c: the way before)
// the key of a colour-indexed texture's palette just made (t->tlut: its entries), another texture's of the same entries
uint32_t d3d8_palette_key(WlD3d8Device *dev, const D3d8Texture *t);

// ---- tev2: the combiner's key kept from lookup to lookup (combine.c) ----
// a render state's word of the pixel shader's (d3d8_ps_rs's index), D3D8_PS_NONE for the others (filled by
// d3d8_state_init); a setter that changes a word notes it (device.c), the combiner's next lookup brings it in
#define D3D8_PS_NONE 63u // (a bit no word has: WlD3d8Device.ps_dirty[1]'s 31)
extern uint8_t d3d8_rs_psword[WL_D3D8_RS_COUNT];
static inline void d3d8_ps_dirty(WlD3d8Device *dev, uint32_t word, bool changed) {
    dev->ps_dirty[word >> 5] |= (uint32_t)changed << (word & 31u);
}
// a program's selections its stages do not read made one value (KSEL_1, swap table 0): every program combine.c makes
void d3d8_tev2_canon(WlTevProgram *p);

// ---- words2: the vertices' words with less work a vertex (program.c, program_light.c, keyed.c) ----
bool d3d8_words2_old(void); // (wl_d3d8_set_words2_old, program.c: the way before)
// the kernel the console runs by paired singles (program.c's bumped reflection: N's colour and R's direction) against
// C's over `rounds` sets of numbers: the words that differ (0 where C is the only way: the host, ppc-be)
unsigned d3d8_words2_check(unsigned rounds);

#endif
