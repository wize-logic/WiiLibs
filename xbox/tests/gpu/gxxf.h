// SPDX-License-Identifier: MIT
// GX's transform unit (XF) on the console against a model of it written from the SDK (gxxf). The cases
// (gxxf_cases.c) are GX state and vertices as data: the matrix memory and how it is loaded (immediate or indexed),
// the vertex descriptor and attribute formats (positions and texture coordinates U8..F32 with their fractional
// bits, normals S8/S16/F32, colours RGB565..RGBA8, indexed attributes), the colour channels and the eight lights
// (diffuse functions, spot, distance and specular attenuation, ambient and material sources), the texture
// coordinate generators (2x4 and 3x4 matrices from every source, normalisation and the post-transform matrix,
// emboss, colour-to-coordinate) and the projection and viewport. Each vertex is drawn as a point of its own
// (GX_POINTS, 4 pixels wide): its window depth, colour channel or texture coordinate is what the EFB holds where
// it lands, so the transform unit's outputs are read one vertex at a time (gxxf_cases.c says how each case reads).
//
// The console (gxxf_wii.c) sends the state through libogc and the vertices as the bytes GX's command processor
// reads; the host (gxxf_host.c) runs the same bytes through the model (gxxf_model.c) and draws each point's
// outputs as a flat square through the direct layer into wl/gxsoft, which reads them out the same way. The file is
// gxconf.h's (the platform word WLT_XF_FILE_*); the DOL wl_gxconf_gxxf writes sd:/gxconf/gxxf.bin,
// test_xbox_gxxf the model's predictions, xbox/tools/gxxf_compare.py compares them.
//
// The model is the SDK's arithmetic (RVL SDK GX.pdf ch. 5-7, the GXSetChanCtrl, GXInitLightAttn, GXSetTexCoordGen2,
// GXSetVtxAttrFmt and GXSetVtxDesc pages; GXInitLight* as libogc stores them). Where the SDK is silent it takes
// a variant (WLT_XF_V_*): each variant is a prediction file of its own and the console's file says which holds.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "wl/platform/gx_direct.h"

enum {
    // the platform word of a prediction file (gxconf.h's header): WLT_XF_FILE + the variant bits
    WLT_XF_FILE = 0x100,
    // The model's choices where the SDK leaves the arithmetic open (bits, combined):
    // a lit channel in integers as GX.pdf Eq. 6-6 writes it (Clamp(Amb + SignedInt(sum))): the lights' sum in
    // 256ths of a colour's 255 (the console's) cut to an integer toward 0, the illumination clamped to 0..255, the
    // material times it as (m (l + (l >> 7))) >> 8; without it: clamp(amb + sum) / 255 in floats and the
    // product rounded
    WLT_XF_V_INTEGER = 1u << 0,
    // the light parameters in the lighting hardware's 20-bit float (1 sign, 8 exponent, 11 significand bits:
    // the GXInitLightAttn page), the low 12 bits of each float's significand cut
    WLT_XF_V_LIGHT20 = 1u << 1,
    // a matrix row's dot product summed pairwise ((m0 x + m1 y) + (m2 z + m3)) rather than left to right
    WLT_XF_V_PAIRWISE = 1u << 2,
    WLT_XF_VARIANTS = 1u << 3
};

// GX's numbering (the SDK's; libogc's GX_* values)
enum { WLT_TG_MTX3x4 = 0, WLT_TG_MTX2x4 = 1, WLT_TG_BUMP0 = 2, WLT_TG_SRTG = 10 };
enum {
    WLT_TG_POS = 0,
    WLT_TG_NRM,
    WLT_TG_BINRM,
    WLT_TG_TANGENT,
    WLT_TG_TEX0,
    WLT_TG_TEXCOORD0 = 12,
    WLT_TG_COLOR0 = 19,
    WLT_TG_COLOR1
};
enum { WLT_DF_NONE = 0, WLT_DF_SIGN, WLT_DF_CLAMP };
enum { WLT_AF_SPEC = 0, WLT_AF_SPOT, WLT_AF_NONE };
enum { WLT_SRC_REG = 0, WLT_SRC_VTX };
// the channels: COLOR0, COLOR1, ALPHA0, ALPHA1 (GX_COLOR0 ..)
enum { WLT_COLOR0 = 0, WLT_COLOR1, WLT_ALPHA0, WLT_ALPHA1 };
// matrix memory: row addresses (GX_PNMTX0, GX_TEXMTX0, GX_IDENTITY; post-transform memory from GX_DTTMTX0)
enum { WLT_PNMTX0 = 0, WLT_TEXMTX0 = 30, WLT_IDENTITY = 60, WLT_DTTMTX0 = 64, WLT_DTTIDENTITY = 125 };
// colour formats, normal counts (GX_RGB565 .., GX_NRM_XYZ ..)
enum { WLT_RGB565 = 0, WLT_RGB8, WLT_RGBX8, WLT_RGBA4, WLT_RGBA6, WLT_RGBA8 };
enum { WLT_NRM_XYZ = 0, WLT_NRM_NBT, WLT_NRM_NBT3 };
enum { WLT_CLR_RGB = 0, WLT_CLR_RGBA };
enum { WLT_TEX_S = 0, WLT_TEX_ST };

// one attribute of the descriptor (by GX_VA_*): how it is sent and its format; an indexed one's array (elements
// as GX reads them: big-endian, 32-byte aligned, written back by the backend)
typedef struct WltXfAttr {
    uint8_t input; // WL_GX_IN_NONE, _DIRECT, _INDEX8, _INDEX16
    uint8_t count, type, frac;
    const void *array;
    uint32_t stride;
} WltXfAttr;

// a matrix load, as GX_Load*Mtx* makes it: the kind, the row address and the numbers; `indexed` loads it from
// main memory (GX_Load*MtxIdx: an array of its own) rather than in the FIFO. A texture matrix's row from
// WLT_DTTMTX0 up goes to the post-transform memory (GX_LoadTexMtxImm's GX_DTTMTX*), three rows.
enum { WLT_LOAD_POS = 0, WLT_LOAD_NRM, WLT_LOAD_TEX2, WLT_LOAD_TEX3 };
typedef struct WltXfLoad {
    uint8_t kind, row;
    bool indexed;
    float m[3][4];
} WltXfLoad;

// a light as the transform unit holds it (the XF registers GX_InitLight* fill: libogc's GXInitLightDir stores
// the direction negated, so `dir` here is what the hardware reads)
typedef struct WltXfLight {
    uint8_t color[4];
    float a[3], k[3];
    float pos[3], dir[3];
} WltXfLight;

typedef struct WltXfChan {
    uint8_t enable, amb_src, mat_src, lights, diffuse, attn;
} WltXfChan;

typedef struct WltXfTexGen {
    uint8_t type, src, mtx, normalize, post;
} WltXfTexGen;

// how a case's points are read (the TEV program both sides apply)
enum {
    WLT_RO_CHAN0 = 0, // the colour of COLOR0A0
    WLT_RO_CHAN0_ALPHA, // its alpha, as grey
    WLT_RO_CHAN1,
    WLT_RO_CHAN1_ALPHA,
    // texture coordinate 0 (+ n: WLT_RO_TEX0 + n): red and green the texel of the 256 x 256 coordinate map
    // (floor(256 s) and floor(256 t), repeating), blue the bilinear fraction of 256 s (0 -> 255 over an even
    // texel, 255 -> 0 over an odd one)
    WLT_RO_TEX0
};

enum { WLT_XF_MAX_LOADS = 32, WLT_XF_MAX_LIGHTS = 8 };

typedef struct WltXf {
    WltXfLoad load[WLT_XF_MAX_LOADS];
    uint8_t loads;
    uint8_t current;     // GX_SetCurrentMtx's position/normal row
    float proj[6];       // GX's projection (p0..p5)
    bool ortho;
    float viewport[6];   // x, y, w, h, near, far
    uint8_t num_chans;
    WltXfChan chan[4];   // COLOR0, COLOR1, ALPHA0, ALPHA1
    uint8_t amb[2][4], mat[2][4];
    WltXfLight light[WLT_XF_MAX_LIGHTS];
    uint8_t lights;      // the lights loaded (bit n: light n)
    uint8_t lights_indexed; // of them, those loaded from main memory (GX_LoadLightObjIdx)
    uint8_t num_texgens;
    WltXfTexGen texgen[8];
    WltXfAttr attr[WL_GX_VA_ATTRIBUTES];
    uint8_t readout;
} WltXf;

// the transform unit's outputs for one vertex
typedef struct WltXfOut {
    bool drawn;          // a vertex GX draws: finite, in the clip volume, not disabled by a reserved index
    float x, y;          // its screen position (EFB pixels)
    uint32_t z;          // its window depth (24 bits)
    uint8_t color[2][4]; // COLOR0A0 and COLOR1A1
    float s[8], t[8];    // the texture coordinates (s and t divided by q for a 3x4 generator)
    float eye[3];        // the position after the position matrix (diagnostics)
} WltXfOut;

// The bytes of one vertex as the descriptor sends it (0: an attribute whose format is not known).
uint32_t wlt_xf_vertex_bytes(const WltXf *xf);
// The model: the vertex `bytes` (vertex_bytes of them) through the transform unit as `variant` (WLT_XF_V_*) has it.
void wlt_xf_model(const WltXf *xf, const uint8_t *bytes, unsigned variant, WltXfOut *out);
// A float as the lighting hardware keeps it (WLT_XF_V_LIGHT20).
float wlt_xf_light20(float v);

// A case's state with nothing loaded: the orthographic projection that maps an eye-space (x, y, z) to EFB pixel
// (x, y) and window depth (z + 1) * (2^24 - 1) over the 640 x 480 viewport, depth 0..1, no channel lit, every
// generator the identity from its own coordinate, the descriptor empty, readout WLT_RO_CHAN0.
void wlt_xf_defaults(WltXf *xf);

// The backends: draw `n` points, `vertex_bytes` each, with the state `xf` (gxxf_wii.c sends them to GX,
// gxxf_host.c draws the model's outputs as `variant` has it through the direct layer). The state is GX's after:
// wl/platform's and the direct layer's shadows are marked unknown.
void wlt_xf_draw(const WltXf *xf, const uint8_t *bytes, uint32_t n, unsigned variant);
// GX's point size in sixths of a pixel for the direct layer's points (GX_SetPointSize; the host's points are a
// pixel whatever it is).
void wlt_xf_point_size(unsigned sixths);

// (gxxf_cases.c) The readout's textures, made once (false: no memory).
bool wlt_xf_textures(void);
// The state both backends set first: the direct layer's (begun again; the viewport, no blending, the depth
// written always, no culling), the readout's maps and TEV program.
void wlt_xf_common_state(const WltXf *xf);
// The cases' own mistakes so far (a vertex whose bytes the descriptor does not describe, too many loads).
unsigned wlt_xf_errors(void);
