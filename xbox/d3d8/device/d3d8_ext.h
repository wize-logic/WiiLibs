// SPDX-License-Identifier: MIT
// xbox/d3d8/device: the parts of the device beyond the first version's (render targets, cube and volume
// textures, the stencil, fixed-function lighting, texture-coordinate generation and vertex blending): their
// state and the calls the draw, the textures and the combiners make into them. Included by d3d8_internal.h
// before its types (it names theirs by their tags).
//
// Where GX differs, what is drawn instead is logged once (d3d8_differs, an information line: not counted as
// "not drawn"); what is not drawn at all is d3d8_unsupported's as before.
#ifndef WL_XBOX_D3D8_DEVICE_EXT_H
#define WL_XBOX_D3D8_DEVICE_EXT_H

#include <stdbool.h>
#include <stdint.h>

#include "wl/gfx/gfx_sqrt.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/gx_target.h"
#include "wl/platform/platform.h"
#include "xbox/d3d8/d3d8.h"
#include "xbox/gpu/xbox_tex.h"

typedef struct D3d8Texture D3d8Texture;
typedef struct D3d8Combine D3d8Combine;
typedef struct D3d8Decl D3d8Decl;

enum { D3D8_TARGETS = 16 }; // render targets kept (textures drawn into; 8 with the switch targets16old: target.c)

// ---- textures (D3d8Texture.x) ----
typedef enum { D3D8_KIND_2D = 0, D3D8_KIND_CUBE, D3D8_KIND_VOLUME } D3d8TexKind;
typedef struct D3d8TexExt {
    uint8_t kind;          // D3d8TexKind: a cube map is kept as its sphere map; a volume as its slices
    uint16_t depth;        // a volume's slices (each a 2D texture of the volume's width and height)
    uint32_t slice_bytes;  // ...each one's GX bytes, one after the other in the image
    bool target;           // a render target's picture (target.c's, not the cache's)
} D3d8TexExt;

// ---- the combiners (D3d8Combine.x) ----
typedef struct D3d8CombineExt {
    uint8_t sphere; // bit n: stage n's coordinate is a direction into its cube map: drawn as the sphere map's (s, t)
    uint8_t volume; // bit n: stage n's texture is a volume: drawn as the slice at the draw's mean r
} D3d8CombineExt;

// ---- a render target ----
typedef struct D3d8Target {
    uint32_t key, data_va, format, size; // the colour surface (WlD3d8Image's words)
    uint32_t data_bytes;                 // its guest bytes
    uint16_t width, height;
    bool linear;           // a linear format (texel coordinates), else swizzled
    bool rgb565;           // R5G6B5 (copied as GX's RGB565), else RGBA8
    WlGxTarget gx;
    void *memory;          // the copy out of the EFB (GX's texture format)
    bool resolved;         // memory holds the picture last drawn into it
    bool guest_stale;      // the guest's memory does not hold it (written back only when read: wl_d3d8_read_back)
    uint32_t used_frame;
    D3d8Texture *tex;      // the picture as a texture
    bool reads_back;       // it reads the back buffer while it has the EFB: the back buffer parked whole
    // targetreload: its picture left in the EFB by its last resolve, in frame efb_frame, and the part
    // of it from the EFB's origin that owners since have drawn over (over_w by over_h: drawn back when it takes the
    // EFB again in that frame)
    bool efb_kept;
    uint32_t efb_frame;
    uint16_t over_w, over_h;
} D3d8Target;

// ---- the device's own (WlD3d8Device.x) ----
typedef struct D3d8Ext {
    // render targets
    D3d8Target targets[D3D8_TARGETS];
    int current;           // the surface drawn into: 0 the back buffer, else targets[current - 1]
    int owner;             // the one that has GX's EFB (wl_gx_target_use), the same numbering
    bool saved;            // the back buffer's own below are kept (cfg.width/height and narrow are the surface's)
    uint32_t back_w, back_h;
    bool back_narrow, back_has_depth;
    // the back buffer's guest surface (wl_d3d8_set_back_buffer), sampled as its parked picture
    uint32_t back_data_va, back_bytes, back_tex_w, back_tex_h;
    bool back_linear;
    D3d8Texture *back_tex; // (made at its first sampling)
    uint32_t back_parks;   // wl_gx_target_stats' parks when back_tex was last made
    // the stencil, as a depth layer (stencil.c)
    uint8_t layer_bit;     // the bit a marking draw sets (learnt; 0 none yet)
    uint8_t counted_bits;  // the bits INVERT, INCR or DECR wrote (a count: its tests are not drawn)
    bool vp_changed;
    WlD3d8Viewport vp_saved, vp_set;
    // the fixed function's camera space for the draw (light.c)
    float wv[16];          // world x view
    float nwv[9];          // normals into camera space (row vectors: n * nwv, 3x3)
    bool wv_ok;            // made for this draw (texture-coordinate generation reads it)
    // a volume's slice by the draw's mean r (texture_cube.c)
    float r_sum[4];
    uint32_t r_count[4];
    uint32_t differs_logged;
    bool park_whole;       // wl_gx_target_set_park_whole's, for the target that last took the EFB
    bool layer_off;        // a draw cleared the layer's bit: no depth layer (stencil.c)
} D3d8Ext;

// What is drawn otherwise than asked (logged once each, as information)
typedef enum D3d8Differs {
    D3D8_DIF_CUBE_SPHERE,      // a cube map sampled as its sphere map
    D3D8_DIF_VOLUME_SLICE,     // a volume drawn as one slice
    D3D8_DIF_STENCIL_LAYER,    // the stencil given by depth layers
    D3D8_DIF_STENCIL_PASSED,   // a stencil test drawn as if it passed
    D3D8_DIF_TARGET_ALPHA,     // a target with alpha drawn in an EFB without it
    D3D8_DIF_TARGET_SIZE,      // a target larger than the back buffer: drawn, not copied out
    D3D8_DIF_TARGET_PRESENT,   // a present while a target is set: back to the back buffer
    D3D8_DIF_TARGET_FEEDBACK,  // a target sampled while drawn into: its last picture
    D3D8_DIF_LIGHT_PROCESSOR,  // lighting GX's lights cannot give (points, spots, specular): the processor's
    D3D8_DIF_TWO_SIDED,        // two-sided lighting: the front's alone
    D3D8_DIF_SPHERE_TEXGEN,    // D3DTSS_TCI_SPHERE: OpenGL's sphere map in Direct3D's camera space
    D3D8_DIF_BACK_UNPARKED,    // the back buffer sampled with no picture parked: its guest memory
    D3D8_DIF_STENCIL_COUNT,    // a stencil count's test (a shadow volume's) not drawn (stencil.c)
    D3D8_DIF_COUNT
} D3d8Differs;
void d3d8_differs(WlD3d8Device *dev, D3d8Differs what, uint32_t value);

// ---- target.c ----
void d3d8_target_set(WlD3d8Device *dev, const WlD3d8Image *color, const WlD3d8Image *depth);
// before a draw or a clear (the frame open): the surface drawn into takes GX's EFB; true when the owner changed
// (everything in GX set again)
bool d3d8_target_draw(WlD3d8Device *dev);
// d3d8_target_draw before a clear; whole_colour: it clears all of the surface's colour (a target
// taking the EFB again then needs none of its picture drawn back)
bool d3d8_target_draw_clear(WlD3d8Device *dev, bool whole_colour);
void d3d8_target_present(WlD3d8Device *dev); // before a present: the back buffer
// a target's picture, or the back buffer's picture so far; NULL: none
D3d8Texture *d3d8_target_texture(WlD3d8Device *dev, const WlD3d8Image *im);
void d3d8_target_back_buffer(WlD3d8Device *dev, const WlD3d8Image *back);
void d3d8_targets_invalidate(WlD3d8Device *dev, uint32_t va, uint32_t bytes);
void d3d8_targets_forget(WlD3d8Device *dev, uint32_t key);
void d3d8_ext_destroy(WlD3d8Device *dev);

// ---- texture_cube.c ----
// A cube map (its sphere map) or a volume (its slices) made into t, as texture.c's make does a 2D texture (t's
// data_bytes and palette_size set; texture.c hashes them). false: not drawn (counted).
bool d3d8_texture_make_3d(WlD3d8Device *dev, const WlD3d8Image *im, D3d8Texture *t, WlXboxFormat fmt, bool swizzled,
                          bool x1);
// the kinds of the draw's textures into out->x (after the textures are found)
void d3d8_combine_kinds(WlD3d8Device *dev, D3d8Texture *const tex[4], D3d8Combine *out);
// a pixel shader stage's texture mode the device samples as a 2D texture besides PROJECT2D/3D (a cube map's)
bool d3d8_ps_cube(const D3d8Texture *t, uint32_t mode);
// stage n's coordinate (four numbers) as GX samples it: a direction's sphere-map (s, t), a volume's r counted, a
// linear texture's texel scale
void d3d8_tex_coord(WlD3d8Device *dev, uint32_t stage, const float v[4], const D3d8Combine *c, float out[2]);
// a volume's slice bound for the draw (before its vertices are sent); `cpu`: the coordinates are made already
void d3d8_volume_bind(WlD3d8Device *dev, const D3d8Combine *c, bool cpu, uint32_t m, const D3d8Decl *decl);
// (s, t) of a direction in the sphere map d3d8_texture_make_3d makes of a cube map
void d3d8_sphere_st(const float d[3], float st[2]);
// ... by fewer operations (two roots and one division, not two and five): within a rounding of d3d8_sphere_st's, not to
// the bit (the switch d3d8vsh2old keeps d3d8_sphere_st)
void d3d8_sphere_st_lean(const float d[3], float st[2]);
// 1 / sqrt(x) for x > 0, finite, within 2^-18 (vsh3): on PowerPC frsqrte's estimate (1/32 at worst, gfx_sqrt.h) and
// two of Newton's steps y (3/2 - x y^2 / 2) (2^-9.4, then 2^-18.2), no division and no call; elsewhere the root's own
static inline float d3d8_rsqrt(float x) {
    float y = (float)wl_rsqrt_estimate((double)x), h = 0.5f * x;

    y = y * (1.5f - h * y * y);
    return y * (1.5f - h * y * y);
}
// ... d3d8_sphere_st_lean's (s, t) by two reciprocal roots (vsh3: within 2^-18, no division; the switch d3d8vsh3old
// keeps d3d8_sphere_st_lean): l = |d| = d.d / sqrt(d.d), k = 1 / (2 sqrt(2 (d.d + l d.z)))
static inline void d3d8_sphere_st_fast(const float d[3], float st[2]) {
    const float dd = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
    float l, q, k;

    if (!(dd > 1.0e-37f && dd <= 3.4028235e38f)) {
        // (d3d8_sphere_st_lean's centre for |d| <= 1e-20; one too long, or not a number, the same)
        st[0] = 0.5f;
        st[1] = 0.5f;
        return;
    }
    l = dd * d3d8_rsqrt(dd);
    q = 2.0f * (dd + l * d[2]);
    if (!(q > 1e-12f * dd)) {
        // (straight down -z: a point of the rim)
        st[0] = 0.5f;
        st[1] = 0.0f;
        return;
    }
    k = 0.5f * d3d8_rsqrt(q);
    st[0] = 0.5f + d[0] * k;
    st[1] = 0.5f - d[1] * k;
}

// ---- stencil.c ----
typedef struct D3d8StencilDraw {
    bool remap;            // the draw's depths into [lo, hi]
    float lo, hi;
    bool zset;             // GX's depth test set by the stencil's plan (after the render states)
    bool ztest, zwrite;
    uint8_t zfunc;         // WlGxCompare
} D3d8StencilDraw;
// the draw's plan; false: nothing is drawn (a test that fails everywhere)
bool d3d8_stencil_begin(WlD3d8Device *dev, D3d8StencilDraw *s);
void d3d8_stencil_depths(WlD3d8Device *dev, const D3d8StencilDraw *s, uint32_t m); // the processor's vertices
void d3d8_stencil_raster(WlD3d8Device *dev, const D3d8StencilDraw *s);             // after the render states

// ---- light.c ----
typedef struct D3d8FfDraw {
    bool gx_lit;           // lit by GX's lights (the transform unit's draw, directional lights alone)
    WlGxDirectLighting lighting;
    uint32_t material;     // the register colour: white, the material's alpha
} D3d8FfDraw;
// fixed-function XYZ vertices (dev->inputs[0..m)) blended, lit (GX's lights for `xf` when they can, else the
// processor's into the colours), the camera space made for the texture-coordinate generation
void d3d8_ff_begin(WlD3d8Device *dev, uint32_t m, const D3d8Decl *decl, bool xf, D3d8FfDraw *ff);
void d3d8_ff_layout(const D3d8FfDraw *ff, WlGxDirectLayout *layout); // the lit channel (before wl_gx_direct_layout)
void d3d8_ff_lighting(const D3d8FfDraw *ff);                          // GX's lights (after it)
// stage n's coordinate of fixed-function vertex v: generated (D3DTSS_TCI_*) or the set's, the texture transform,
// then d3d8_tex_coord
void d3d8_ff_texcoord(WlD3d8Device *dev, uint32_t stage, const D3d8Decl *decl, const float (*v)[4],
                      const D3d8Combine *c, float out[2]);

#endif
