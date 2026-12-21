// SPDX-License-Identifier: MIT
// xbox/d3d8/device: cube maps and volume textures, which GX has not (xbox/gpu/nv2a_texture.c's handling the model:
// read, not called).
//  - A cube map (the Format word's bit 2; six faces one after the other, each all its levels, 128-byte aligned:
//    XDK 3911 D3D8Types.h, xdk-research textures.md) is kept as its sphere map: an RGBA8 picture whose texel
//    (s, t) holds the cube's colour in the direction d = (2 mz mx, 2 mz my, 2 mz^2 - 1), m = (2s - 1, 1 - 2t, mz)
//    of unit length; a draw's direction (the coordinate a vertex program or the texture-coordinate generation
//    gives) becomes (s, t) per vertex: normalize(normalize(d) + (0, 0, 1)).xy halved and moved by 1/2, t down
//    (d3d8_sphere_st). Exact at the vertices, interpolated across a primitive as a 2D coordinate is; the
//    directions toward -z share the sphere's rim. Each face's top level is read, nearest texel (Direct3D's face
//    selection: the major axis, then -z/-y, z/-y, x/z, x/-z, x/-y, -x/-y for +x..-z).
//  - A volume (the dimension field 3; texels in a 3D Morton order, x, y, z interleaved while each has bits) is
//    kept as its top level's slices, each a 2D texture, one after the other; a draw samples the slice at the mean
//    of its vertices' r (no filtering between slices).
// Both are logged once (d3d8_differs) when first drawn.
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "wl/codec/gx_tex.h"
#include "wl/gfx/gfx_sqrt.h"
#include "xbox/d3d8/device/d3d8_internal.h"

static bool is_dxt(WlXboxFormat f) {
    return f == WL_XBOX_DXT1 || f == WL_XBOX_DXT3 || f == WL_XBOX_DXT5;
}

// ---- the sphere map ----------------------------------------------------------------------------------

void d3d8_sphere_st(const float d[3], float st[2]) {
    float l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), m[3], k;

    if (!(l > 1e-20f)) {
        st[0] = 0.5f;
        st[1] = 0.5f;
        return;
    }
    m[0] = d[0] / l;
    m[1] = d[1] / l;
    m[2] = d[2] / l + 1.0f;
    k = sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
    if (!(k > 1e-6f)) {
        // (straight down -z: a point of the rim)
        st[0] = 0.5f;
        st[1] = 0.0f;
        return;
    }
    st[0] = 0.5f + 0.5f * m[0] / k;
    st[1] = 0.5f - 0.5f * m[1] / k;
}

// With l = |d|, normalize(d / l + (0, 0, 1)) = (d + (0, 0, l)) / sqrt(2 l (l + d.z)): its x and y d's over that root
// (d3d8_sphere_st's k is the root over l, its rim where the root is at most 1e-6 l). The roots sqrtf's to the
// bit, inline (gfx_sqrt.h: no call of the Wii's wrapped sqrtf, nor of a software sqrtf elsewhere)
void d3d8_sphere_st_lean(const float d[3], float st[2]) {
    float dd = d[0] * d[0] + d[1] * d[1] + d[2] * d[2], l = wl_sqrtf_exact(dd), q, k;

    if (!(l > 1e-20f)) {
        st[0] = 0.5f;
        st[1] = 0.5f;
        return;
    }
    q = 2.0f * (dd + l * d[2]);
    if (!(q > 1e-12f * dd)) {
        // (straight down -z: a point of the rim)
        st[0] = 0.5f;
        st[1] = 0.0f;
        return;
    }
    k = 0.5f / wl_sqrtf_exact(q);
    st[0] = 0.5f + d[0] * k;
    st[1] = 0.5f - d[1] * k;
}

// a direction's cube face (Direct3D's 0..5: +x, -x, +y, -y, +z, -z) and its coordinates there, 0..1
static unsigned cube_face(const float d[3], float *s, float *t) {
    float ax = fabsf(d[0]), ay = fabsf(d[1]), az = fabsf(d[2]), sc, tc, ma;
    unsigned face;

    if (ax >= ay && ax >= az) {
        ma = ax;
        face = d[0] >= 0.0f ? 0u : 1u;
        sc = d[0] >= 0.0f ? -d[2] : d[2];
        tc = -d[1];
    } else if (ay >= az) {
        ma = ay;
        face = d[1] >= 0.0f ? 2u : 3u;
        sc = d[0];
        tc = d[1] >= 0.0f ? d[2] : -d[2];
    } else {
        ma = az;
        face = d[2] >= 0.0f ? 4u : 5u;
        sc = d[2] >= 0.0f ? d[0] : -d[0];
        tc = -d[1];
    }
    ma = ma > 0.0f ? ma : 1.0f;
    *s = 0.5f * (sc / ma + 1.0f);
    *t = 0.5f * (tc / ma + 1.0f);
    return face;
}

// One level (w x h, `in` bytes at src) of an Xbox format as RGBA (w * h * 4 bytes), as GX would show its texels.
// pal: a P8's colours (D3DCOLOR's bytes B, G, R, A), else NULL.
static bool level_rgba(WlD3d8Device *dev, WlXboxFormat fmt, bool swizzled, bool x1, const uint8_t *src, size_t in, uint32_t w, uint32_t h,
                       const uint8_t *pal, uint32_t pal_count, uint8_t *rgba) {
    WlGxcFormat gxf = wl_xbox_gx_format(fmt);
    size_t out = wl_gxc_tex_bytes(gxf, w, h), i, n = (size_t)w * h;
    uint8_t *scratch = d3d8_mem_get(dev, out, true), *copy = NULL;
    bool ok = false;

    if (scratch == NULL) {
        return false;
    }
    if (x1) {
        // X1R5G5B5: the unused bit read as opaque
        copy = d3d8_mem_get(dev, in, true);
        if (copy == NULL) {
            d3d8_mem_put(dev, scratch);
            return false;
        }
        for (i = 0; i + 1u < in; i += 2u) {
            copy[i] = src[i];
            copy[i + 1u] = (uint8_t)(src[i + 1u] | 0x80u);
        }
        src = copy;
    }
    if (is_dxt(fmt)) {
        ok = wl_xbox_dxt_to_cmpr(fmt, src, in, w, h, scratch, out) != 0 && wl_gxc_decode(WL_GXC_CMPR, scratch, out, w, h, rgba) != 0;
        if (ok && fmt != WL_XBOX_DXT1) {
            size_t aout = wl_gxc_tex_bytes(WL_GXC_I4, w, h);
            uint8_t *a = d3d8_mem_get(dev, aout, true), *argba = d3d8_mem_get(dev, n * 4u, true);

            ok = a != NULL && argba != NULL && wl_xbox_dxt_alpha_i4(fmt, src, in, w, h, a, aout) != 0 &&
                 wl_gxc_decode(WL_GXC_I4, a, aout, w, h, argba) != 0;
            for (i = 0; ok && i < n; i++) {
                rgba[4u * i + 3u] = argba[4u * i];
            }
            d3d8_mem_put(dev, a);
            d3d8_mem_put(dev, argba);
        }
    } else if (fmt == WL_XBOX_P8) {
        uint8_t *idx = d3d8_mem_get(dev, n, true);

        ok = idx != NULL && pal != NULL && wl_xbox_to_gx(fmt, swizzled, 0, src, in, w, h, scratch, out) != 0 &&
             wl_gxc_decode_ci(WL_GXC_C8, scratch, out, w, h, idx) != 0;
        for (i = 0; ok && i < n; i++) {
            const uint8_t *c = pal + 4u * (idx[i] < pal_count ? idx[i] : 0u);

            rgba[4u * i] = c[2];
            rgba[4u * i + 1u] = c[1];
            rgba[4u * i + 2u] = c[0];
            rgba[4u * i + 3u] = c[3];
        }
        d3d8_mem_put(dev, idx);
    } else {
        ok = wl_xbox_to_gx(fmt, swizzled, 0, src, in, w, h, scratch, out) != 0 && wl_gxc_decode(gxf, scratch, out, w, h, rgba) != 0;
        for (i = 0; ok && i < n; i++) {
            // (I8's one byte: L8 a colour, opaque; A8 an alpha over white)
            if (fmt == WL_XBOX_L8) {
                rgba[4u * i + 3u] = 0xFFu;
            } else if (fmt == WL_XBOX_A8) {
                rgba[4u * i] = rgba[4u * i + 1u] = rgba[4u * i + 2u] = 0xFFu;
            }
        }
    }
    d3d8_mem_put(dev, scratch);
    d3d8_mem_put(dev, copy);
    return ok;
}

static bool make_cube(WlD3d8Device *dev, const WlD3d8Image *im, D3d8Texture *t, WlXboxFormat fmt, bool swizzled,
                      bool x1) {
    uint32_t format = im->format, w = 1u << ((format >> 20) & 0xFu), h = 1u << ((format >> 24) & 0xFu);
    uint32_t levels = (format >> 16) & 0xFu, face_bytes = 0, lw = w, lh = h, i, f, size, x, y;
    uint32_t pal_count = 0;
    const uint8_t *src, *pal = NULL;
    uint8_t *faces, *sphere, *img;
    size_t level0 = wl_xbox_level_bytes(fmt, w, h, 0), img_bytes;
    WlGxTexDesc desc;
    bool ok = true;

    levels = levels == 0 ? 1u : levels;
    for (i = 0; i < levels; i++) {
        face_bytes += (uint32_t)wl_xbox_level_bytes(fmt, lw, lh, 0);
        lw = lw > 1u ? lw / 2u : 1u;
        lh = lh > 1u ? lh / 2u : 1u;
    }
    face_bytes = (face_bytes + 127u) & ~127u;
    t->data_bytes = face_bytes * 6u;
    src = d3d8_guest(dev, im->data_va, t->data_bytes);
    if (fmt == WL_XBOX_P8) {
        pal_count = im->palette_size == 0 || im->palette_size > 256u ? 256u : im->palette_size;
        pal = d3d8_guest(dev, im->palette_va, pal_count * 4u);
        t->palette_size = pal_count;
    }
    if (src == NULL || level0 == 0 || (fmt == WL_XBOX_P8 && pal == NULL)) {
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, im->data_va);
        return false;
    }
    // the sphere map: twice the face's size, 32 to 256 texels a side
    size = w * 2u < 32u ? 32u : w * 2u > 256u ? 256u : w * 2u;
    faces = d3d8_mem_get(dev, (size_t)w * h * 4u * 6u, true);
    sphere = d3d8_mem_get(dev, (size_t)size * size * 4u, true);
    img_bytes = wl_gx_tex_bytes(WL_GX_TEX_RGBA8, size, size);
    img = d3d8_mem_get(dev, img_bytes, false);
    if (faces == NULL || sphere == NULL || img == NULL) {
        d3d8_mem_put(dev, faces);
        d3d8_mem_put(dev, sphere);
        d3d8_mem_put(dev, img);
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, (uint32_t)img_bytes);
        return false;
    }
    for (f = 0; f < 6u && ok; f++) {
        ok = level_rgba(dev, fmt, swizzled, x1, src + (size_t)f * face_bytes, level0, w, h, pal, pal_count,
                        faces + (size_t)f * w * h * 4u);
    }
    for (y = 0; y < size && ok; y++) {
        for (x = 0; x < size; x++) {
            float mx = 2.0f * ((float)x + 0.5f) / (float)size - 1.0f, my = 1.0f - 2.0f * ((float)y + 0.5f) / (float)size;
            float r2 = mx * mx + my * my, mz, d[3], s, tt;
            uint32_t fx, fy;

            if (r2 > 1.0f) {
                float k = 1.0f / sqrtf(r2);

                mx *= k;
                my *= k;
                r2 = 1.0f;
            }
            mz = sqrtf(1.0f - r2);
            d[0] = 2.0f * mz * mx;
            d[1] = 2.0f * mz * my;
            d[2] = 2.0f * mz * mz - 1.0f;
            f = cube_face(d, &s, &tt);
            fx = (uint32_t)(s * (float)w);
            fy = (uint32_t)(tt * (float)h);
            fx = fx >= w ? w - 1u : fx;
            fy = fy >= h ? h - 1u : fy;
            memcpy(sphere + ((size_t)y * size + x) * 4u, faces + (((size_t)f * h + fy) * w + fx) * 4u, 4u);
        }
    }
    ok = ok && wl_gxc_encode(WL_GXC_RGBA8, sphere, size, size, img, img_bytes) != 0;
    d3d8_mem_put(dev, faces);
    d3d8_mem_put(dev, sphere);
    if (!ok) {
        d3d8_mem_put(dev, img);
        d3d8_unsupported(dev, D3D8_UNS_TEXTURE_KIND, format);
        return false;
    }
    wl_gpu_buffer_commit(img, img_bytes);
    t->image = img;
    t->width = (uint16_t)size;
    t->height = (uint16_t)size;
    t->levels = 1;
    t->gx_format = WL_GX_TEX_RGBA8;
    t->linear = false;
    t->pow2 = true;
    t->contents = WL_XBOX_PSH_TEXTURE_ALL;
    t->x.kind = D3D8_KIND_CUBE;
    memset(&desc, 0, sizeof desc);
    desc.image = img;
    desc.width = (uint16_t)size;
    desc.height = (uint16_t)size;
    desc.format = WL_GX_TEX_RGBA8;
    desc.mips = 1;
    if (wl_gx_tex_init_ex(&t->obj, &desc) != WL_OK) {
        d3d8_unsupported(dev, D3D8_UNS_TEXTURE_KIND, format);
        return false;
    }
    return true;
}

// ---- volumes ------------------------------------------------------------------------------------------

// the bits of a 3D Morton index that x, y and z take (x, y, z in turn while each has bits left)
static void masks3(uint32_t w, uint32_t h, uint32_t d, uint32_t *mx, uint32_t *my, uint32_t *mz) {
    uint32_t bit = 1u, sx = 1u, sy = 1u, sz = 1u;

    *mx = *my = *mz = 0;
    while (sx < w || sy < h || sz < d) {
        if (sx < w) {
            *mx |= bit;
            bit <<= 1;
            sx <<= 1;
        }
        if (sy < h) {
            *my |= bit;
            bit <<= 1;
            sy <<= 1;
        }
        if (sz < d) {
            *mz |= bit;
            bit <<= 1;
            sz <<= 1;
        }
    }
}

// v's bits spread over mask's (lowest first)
static uint32_t spread(uint32_t v, uint32_t mask) {
    uint32_t r = 0;

    while (mask != 0) {
        uint32_t low = mask & (~mask + 1u);

        if (v & 1u) {
            r |= low;
        }
        v >>= 1;
        mask &= ~low;
    }
    return r;
}

static bool make_volume(WlD3d8Device *dev, const WlD3d8Image *im, D3d8Texture *t, WlXboxFormat fmt, bool x1) {
    uint32_t format = im->format, w = 1u << ((format >> 20) & 0xFu), h = 1u << ((format >> 24) & 0xFu);
    uint32_t d = 1u << ((format >> 28) & 0xFu), bpp = (uint32_t)wl_xbox_texel_bytes(fmt), mx, my, mz, z, x, y;
    WlGxcFormat gxf = wl_xbox_gx_format(fmt);
    size_t slice = wl_gx_tex_bytes((WlGxTexFormat)gxf, w, h), all;
    const uint8_t *src;
    uint8_t *img, *lin;
    WlGxTexDesc desc;
    bool ok = true;

    if (bpp == 0 || is_dxt(fmt) || (uint64_t)w * h * d * bpp > 16u * 1024u * 1024u) {
        d3d8_unsupported(dev, D3D8_UNS_TEXTURE_KIND, format);
        return false;
    }
    t->data_bytes = w * h * d * bpp;
    src = d3d8_guest(dev, im->data_va, t->data_bytes);
    if (src == NULL) {
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, im->data_va);
        return false;
    }
    all = slice * d;
    img = d3d8_mem_get(dev, all, false);
    lin = d3d8_mem_get(dev, (size_t)w * h * bpp, true);
    if (img == NULL || lin == NULL) {
        d3d8_mem_put(dev, img);
        d3d8_mem_put(dev, lin);
        d3d8_unsupported(dev, D3D8_UNS_MEMORY, (uint32_t)all);
        return false;
    }
    masks3(w, h, d, &mx, &my, &mz);
    for (z = 0; z < d && ok; z++) {
        uint32_t zb = spread(z, mz);

        for (y = 0; y < h; y++) {
            uint32_t yb = spread(y, my) | zb;

            for (x = 0; x < w; x++) {
                uint8_t *o = lin + ((size_t)y * w + x) * bpp;

                memcpy(o, src + (size_t)(spread(x, mx) | yb) * bpp, bpp);
                if (x1) {
                    o[1] |= 0x80u; // (X1R5G5B5: opaque)
                }
            }
        }
        ok = wl_xbox_to_gx(fmt, 0, w * bpp, lin, (size_t)w * h * bpp, w, h, img + z * slice, slice) != 0;
    }
    d3d8_mem_put(dev, lin);
    if (ok && fmt == WL_XBOX_P8) {
        uint32_t count = im->palette_size == 0 || im->palette_size > 256u ? 256u : im->palette_size;
        const uint8_t *pal = d3d8_guest(dev, im->palette_va, count * 4u);

        t->tlut_entries = d3d8_mem_get(dev, count * 2u, false);
        ok = pal != NULL && t->tlut_entries != NULL;
        if (ok) {
            wl_xbox_palette_to_tlut(WL_GXC_TLUT_RGB5A3, pal, count, t->tlut_entries);
            wl_gpu_buffer_commit(t->tlut_entries, count * 2u);
            (void)wl_gx_tlut_init(&t->tlut, t->tlut_entries, WL_GX_TLUT_RGB5A3, (uint16_t)count);
            t->tlut.key = d3d8_palette_key(dev, t); // (texbind: these entries are never written again)
            t->palette_size = count;
        }
    }
    if (!ok) {
        d3d8_mem_put(dev, img);
        d3d8_unsupported(dev, D3D8_UNS_TEXTURE_KIND, format);
        return false;
    }
    wl_gpu_buffer_commit(img, all);
    t->image = img;
    t->width = (uint16_t)w;
    t->height = (uint16_t)h;
    t->levels = 1;
    t->gx_format = (uint8_t)gxf;
    t->linear = false;
    t->pow2 = true;
    t->contents = fmt == WL_XBOX_L8 ? WL_XBOX_PSH_TEXTURE_COLOR
                  : fmt == WL_XBOX_A8 ? WL_XBOX_PSH_TEXTURE_ALPHA
                                      : WL_XBOX_PSH_TEXTURE_ALL;
    t->x.kind = D3D8_KIND_VOLUME;
    t->x.depth = (uint16_t)d;
    t->x.slice_bytes = (uint32_t)slice;
    memset(&desc, 0, sizeof desc);
    desc.image = img;
    desc.width = (uint16_t)w;
    desc.height = (uint16_t)h;
    desc.format = (uint8_t)gxf;
    desc.mips = 1;
    if (wl_gx_tex_init_ex(&t->obj, &desc) != WL_OK) {
        d3d8_unsupported(dev, D3D8_UNS_TEXTURE_KIND, format);
        return false;
    }
    return true;
}

bool d3d8_texture_make_3d(WlD3d8Device *dev, const WlD3d8Image *im, D3d8Texture *t, WlXboxFormat fmt, bool swizzled,
                          bool x1) {
    bool ok;

    if (!swizzled && !is_dxt(fmt)) {
        // (a linear cube or volume: none in Direct3D 8)
        d3d8_unsupported(dev, D3D8_UNS_TEXTURE_KIND, im->format);
        return false;
    }
    ok = (im->format & 4u) != 0 ? make_cube(dev, im, t, fmt, swizzled, x1) : make_volume(dev, im, t, fmt, x1);
    if (ok) {
        dev->dstats.textures_made++;
    }
    return ok;
}

// ---- the draws ----------------------------------------------------------------------------------------

void d3d8_combine_kinds(WlD3d8Device *dev, D3d8Texture *const tex[4], D3d8Combine *out) {
    uint32_t s;

    out->x.sphere = 0;
    out->x.volume = 0;
    dev->x.wv_ok = false; // (the camera space is the draw's: light.c makes it again)
    for (s = 0; s < D3D8_STAGES; s++) {
        dev->x.r_sum[s] = 0.0f;
        dev->x.r_count[s] = 0;
        if (tex[s] == NULL) {
            continue;
        }
        if (tex[s]->x.kind == D3D8_KIND_CUBE) {
            out->x.sphere |= (uint8_t)(1u << s);
            d3d8_differs(dev, D3D8_DIF_CUBE_SPHERE, tex[s]->format);
        } else if (tex[s]->x.kind == D3D8_KIND_VOLUME) {
            out->x.volume |= (uint8_t)(1u << s);
            d3d8_differs(dev, D3D8_DIF_VOLUME_SLICE, tex[s]->format);
        }
    }
}

bool d3d8_ps_cube(const D3d8Texture *t, uint32_t mode) {
    // PS_TEXTUREMODES_CUBEMAP 3 of a cube map: its sphere map, sampled as a 2D texture
    return mode == 3u && t != NULL && t->x.kind == D3D8_KIND_CUBE;
}

void d3d8_tex_coord(WlD3d8Device *dev, uint32_t stage, const float v[4], const D3d8Combine *c, float out[2]) {
    uint32_t bit = 1u << stage;

    if (c->x.sphere & bit) {
        if (dev->vsh2_old) {
            d3d8_sphere_st(v, out);
        } else if (dev->vsh3_old) {
            d3d8_sphere_st_lean(v, out);
        } else {
            d3d8_sphere_st_fast(v, out);
        }
        return;
    }
    out[0] = v[0] * c->scale[stage][0];
    out[1] = v[1] * c->scale[stage][1];
    if (c->x.volume & bit) {
        dev->x.r_sum[stage] += v[2];
        dev->x.r_count[stage]++;
    }
}

void d3d8_volume_bind(WlD3d8Device *dev, const D3d8Combine *c, bool cpu, uint32_t m, const D3d8Decl *decl) {
    uint32_t s, i;

    if (c->x.volume == 0) {
        return;
    }
    for (s = 0; s < D3D8_STAGES; s++) {
        D3d8Texture *t, tmp;
        WlGxTexDesc desc;
        uint32_t slice = 0;

        if (!(c->x.volume & (1u << s)) || !(c->texcoords & (1u << s))) {
            continue;
        }
        if (!cpu) {
            // (the transform unit's coordinates are made as the vertices are sent: r counted from them first)
            for (i = 0; i < m; i++) {
                float st[2];

                d3d8_ff_texcoord(dev, s, decl, (const float (*)[4])dev->inputs[i], c, st);
            }
        }
        t = d3d8_texture(dev, s);
        if (t == NULL || t->x.kind != D3D8_KIND_VOLUME || t->x.depth == 0) {
            continue;
        }
        if (dev->x.r_count[s] != 0) {
            float r = dev->x.r_sum[s] / (float)dev->x.r_count[s] * (float)t->x.depth;
            int k = r == r ? (int)floorf(r) : 0;

            slice = k < 0 ? 0u : k >= (int)t->x.depth ? t->x.depth - 1u : (uint32_t)k;
        }
        if (slice == 0) {
            continue; // (slice 0 is the object bound)
        }
        tmp = *t;
        tmp.image = (uint8_t *)t->image + (size_t)slice * t->x.slice_bytes;
        memset(&desc, 0, sizeof desc);
        desc.image = tmp.image;
        desc.width = t->width;
        desc.height = t->height;
        desc.format = t->gx_format;
        desc.mips = 1;
        if (wl_gx_tex_init_ex(&tmp.obj, &desc) == WL_OK) {
            d3d8_texture_bind(dev, s, s, &tmp);
        }
    }
}

// ---- spheremap: a cube map's sphere map in the camera's frame ------------------------------------------------
// A reflection R of the eye about a normal N, looked up in the cube map's sphere map (above: its pole the cube's +z),
// needs R at each vertex: the processor's. Made again in a frame whose z points at the eye (the camera's), the sphere
// map's texel at m = N holds the cube's colour at R = 2 (N.z) N - z, the eye's reflection where the eye's direction is
// that z (the infinite viewer's approximation), so GX's texgen reads it from the normal through the frame's rows
// (normalized, halved and moved by 1/2: gx_direct.h wl_gx_direct_sphere_frame) and the processor does nothing at a
// vertex. Not exact: across the view the eye's direction leaves z by up to half the field of view, and a flat wall
// reads one texel. The camera's map is made from the cube's sphere map (its nearest texel), at most D3D8_SM_REMAKES a
// frame and only when no map of the cube is within D3D8_SM_COS of the frame asked; two pictures each, the one GX may
// still read (frame overlap) never written. The switch d3d8spheremapold: the processor's R, as before (program.c).
enum { D3D8_SM_MAPS = 6, D3D8_SM_SIZE = 64, D3D8_SM_REMAKES = 2 };
#define D3D8_SM_COS 0.9976f // (cos 4 degrees)

typedef struct D3d8SphereMap {
    const D3d8Texture *cube;      // (NULL: none)
    uint32_t key, data_va;        // ... its words and picture when made, to know it again
    const void *cube_image;
    float q[3][3];                // the frame the picture made last was made in
    uint32_t used_frame;
    uint8_t cur;                  // the picture made last
    bool made[2];
    uint32_t gx_frame[2];         // (wl_gx_frame_index at each picture's last use)
    void *image[2];
    D3d8Texture view[2];
} D3d8SphereMap;
typedef struct D3d8SphereMaps D3d8SphereMaps;
struct D3d8SphereMaps {
    D3d8SphereMap map[D3D8_SM_MAPS];
    uint32_t frame, remakes; // (the remakes in the device's frame `frame`)
};

static inline float sm_rsqrt(float x) {
    // (1 / sqrt(x) for x > 0 to some 10 bits, frsqrte's 5 and one of Newton's steps (the host's estimate exact): a
    // texel's choice in a picture of 256 a side within a fifth of a texel)
    const float r = (float)wl_rsqrt_estimate((double)x);

    return r * (1.5f - 0.5f * x * r * r);
}

typedef uint16_t __attribute__((may_alias)) D3d8TexelPair;

// The camera's map from the cube's sphere map, texel by texel in GX's RGBA8 tiles (4 x 4 texels of 64 bytes: A and R
// of the 16, then G and B), both pictures square, their sides powers of two. The texel at m = (mx, my, mz) of the
// frame's disc reflects the eye into d = 2 mz m - (0, 0, 1) in the frame, w = q^T d = 2 mz (mx q0 + my q1) + (2 mz^2 - 1)
// q2 in the cube's directions, which the cube's sphere map holds at (w + (0, 0, 1)) / sqrt(2 (1 + w.z)) (its rim
// straight behind); outside the disc, the rim's.
void d3d8_spheremap_make(const uint8_t *cube_image, uint32_t size, const float q[3][3], uint8_t *out, uint32_t out_size) {
    const float step = 2.0f / (float)out_size, half = 0.5f * (float)size, top = (float)size - 0.5f;
    // (the frame in locals: the stores below may alias anything)
    const float q00 = q[0][0], q01 = q[0][1], q02 = q[0][2], q10 = q[1][0], q11 = q[1][1], q12 = q[1][2];
    const float q20 = q[2][0], q21 = q[2][1], q22 = q[2][2];
    const D3d8TexelPair *from_image = (const D3d8TexelPair *)cube_image;
    float column[256];
    uint32_t lg = 0, tx, ty, x, y;
    D3d8TexelPair *to = (D3d8TexelPair *)out;

    while ((1u << lg) < size) {
        lg++;
    }
    out_size = out_size > 256u ? 256u : out_size;
    for (x = 0; x < out_size; x++) {
        column[x] = ((float)x + 0.5f) * step - 1.0f;
    }
    for (ty = 0; ty < out_size; ty += 4u) {
        for (tx = 0; tx < out_size; tx += 4u, to += 32) {
            for (y = ty; y < ty + 4u; y++) {
                const float my = 1.0f - ((float)y + 0.5f) * step;

                for (x = tx; x < tx + 4u; x++) {
                    float mx = column[x], yy = my, r2 = mx * mx + my * my, mz, a0, a1, a2, b, w0, w1, w2, k, s, t;
                    uint32_t sx, sy, from;

                    if (r2 >= 1.0f) {
                        k = sm_rsqrt(r2);
                        mx *= k;
                        yy *= k;
                        mz = 0.0f;
                    } else {
                        mz = (1.0f - r2) * sm_rsqrt(1.0f - r2);
                    }
                    a0 = mx * q00 + yy * q10;
                    a1 = mx * q01 + yy * q11;
                    a2 = mx * q02 + yy * q12;
                    b = 2.0f * mz * mz - 1.0f;
                    w0 = 2.0f * mz * a0 + b * q20;
                    w1 = 2.0f * mz * a1 + b * q21;
                    w2 = 2.0f * mz * a2 + b * q22;
                    k = 2.0f + 2.0f * w2;
                    if (k > 1e-6f) {
                        k = half * sm_rsqrt(k);
                        s = half + w0 * k;
                        t = half - w1 * k;
                    } else {
                        s = half;
                        t = 0.0f;
                    }
                    s = s > 0.0f ? (s < top ? s : top) : 0.0f;
                    t = t > 0.0f ? (t < top ? t : top) : 0.0f;
                    sx = (uint32_t)s;
                    sy = (uint32_t)t;
                    from = (((sy >> 2) << (lg - 2u)) + (sx >> 2)) * 32u + ((sy & 3u) << 2 | (sx & 3u));
                    to[((y & 3u) << 2) | (x & 3u)] = from_image[from];
                    to[16u + (((y & 3u) << 2) | (x & 3u))] = from_image[from + 16u];
                }
            }
        }
    }
}

static void sm_drop(WlD3d8Device *dev, D3d8SphereMap *e) {
    unsigned b;

    for (b = 0; b < 2u; b++) {
        d3d8_mem_retire(dev, e->image[b], e->gx_frame[b]);
    }
    memset(e, 0, sizeof *e);
}

void d3d8_spheremap_free(WlD3d8Device *dev) {
    unsigned i;

    if (dev->sm == NULL) {
        return;
    }
    for (i = 0; i < D3D8_SM_MAPS; i++) {
        sm_drop(dev, &dev->sm->map[i]);
    }
    free(dev->sm);
    dev->sm = NULL;
}

// (two frames' z rows' and x rows' cosines, the smaller)
static float sm_closeness(const float a[3][3], const float b[3][3]) {
    const float cz = a[2][0] * b[2][0] + a[2][1] * b[2][1] + a[2][2] * b[2][2];
    const float cx = a[0][0] * b[0][0] + a[0][1] * b[0][1] + a[0][2] * b[0][2];

    return cz < cx ? cz : cx;
}

static inline bool sm_of(const D3d8SphereMap *e, const D3d8Texture *cube) {
    return e->cube == cube && e->key == cube->key && e->data_va == cube->data_va && e->cube_image == cube->image;
}

// the map e's other picture made in the frame `want` (false: no room, or GX may still read it)
static bool sm_remake(WlD3d8Device *dev, D3d8SphereMap *e, const D3d8Texture *cube, const float want[3][3]) {
    const uint32_t size = cube->width < D3D8_SM_SIZE ? cube->width : D3D8_SM_SIZE;
    const uint32_t bytes = (uint32_t)wl_gx_tex_bytes(WL_GX_TEX_RGBA8, size, size);
    const uint32_t b = sm_of(e, cube) && e->made[e->cur] ? e->cur ^ 1u : e->cur;
    WlGxTexDesc desc;

    if (e->image[b] != NULL && !wl_gx_frame_retired(e->gx_frame[b])) {
        dev->dstats.sm_busy++;
        return false;
    }
    if (e->image[b] != NULL && e->view[b].width != size) {
        d3d8_mem_put(dev, e->image[b]); // (GX is past it)
        e->image[b] = NULL;
    }
    if (e->image[b] == NULL) {
        e->image[b] = d3d8_mem_get(dev, bytes, false);
        if (e->image[b] == NULL) {
            dev->dstats.sm_no_room++;
            return false;
        }
    }
    if (!sm_of(e, cube)) {
        e->made[0] = e->made[1] = false;
        e->cube = cube;
        e->key = cube->key;
        e->data_va = cube->data_va;
        e->cube_image = cube->image;
    }
    d3d8_spheremap_make((const uint8_t *)cube->image, cube->width, want, (uint8_t *)e->image[b], size);
    wl_gpu_buffer_commit(e->image[b], bytes);
    wl_gx_direct_texture_invalidate(); // (the picture's address may be in GX's texture cache)
    e->view[b] = *cube;
    e->view[b].image = e->image[b];
    e->view[b].width = (uint16_t)size;
    e->view[b].height = (uint16_t)size;
    memset(&desc, 0, sizeof desc);
    desc.image = e->image[b];
    desc.width = (uint16_t)size;
    desc.height = (uint16_t)size;
    desc.format = WL_GX_TEX_RGBA8;
    desc.mips = 1;
    e->made[b] = wl_gx_tex_init_ex(&e->view[b].obj, &desc) == WL_OK;
    if (!e->made[b]) {
        return false;
    }
    e->cur = (uint8_t)b;
    memcpy(e->q, want, sizeof e->q);
    dev->sm->remakes++;
    dev->dstats.sm_made++;
    return true;
}

const D3d8Texture *d3d8_spheremap_view(WlD3d8Device *dev, const D3d8Texture *cube, const float want[3][3],
                                       float frame[3][3]) {
    D3d8SphereMaps *sm = dev->sm;
    D3d8SphereMap *e, *best = NULL, *spare = NULL;
    float close = -2.0f;
    unsigned i;

    if (cube == NULL || cube->x.kind != D3D8_KIND_CUBE || cube->image == NULL || cube->gx_format != WL_GX_TEX_RGBA8 ||
        cube->width != cube->height || cube->width < 8u || (cube->width & (cube->width - 1u)) != 0) {
        return NULL;
    }
    if (sm == NULL) {
        sm = dev->sm = calloc(1, sizeof *dev->sm);
        if (sm == NULL) {
            return NULL;
        }
    }
    if (sm->frame != dev->frame) {
        sm->frame = dev->frame;
        sm->remakes = 0;
    }
    for (i = 0; i < D3D8_SM_MAPS; i++) {
        e = &sm->map[i];
        if (e->cube != NULL && sm_of(e, cube) && e->made[e->cur]) {
            const float c = sm_closeness(e->q, want);

            if (c > close) {
                close = c;
                best = e;
            }
        }
        // (the map to make into: an unused one, else the least lately drawn not of this frame)
        if (spare != NULL && spare->cube == NULL) {
            continue;
        }
        if (e->cube == NULL || (e->used_frame != dev->frame && (spare == NULL || e->used_frame < spare->used_frame))) {
            spare = e;
        }
    }
    e = best;
    if (e == NULL || close < D3D8_SM_COS) {
        if (sm->remakes >= D3D8_SM_REMAKES) {
            dev->dstats.sm_spent++;
            e = close > 0.0f ? best : NULL; // (a map within 90 degrees read meanwhile, else the processor's)
        } else {
            // (the nearest map's other picture made again; with none of the cube, another map given to it)
            D3d8SphereMap *to = best != NULL ? best : spare;

            if (to != NULL && to != best && to->cube != NULL) {
                sm_drop(dev, to);
            }
            if (to != NULL && sm_remake(dev, to, cube, want)) {
                e = to;
            } else {
                e = close > 0.0f ? best : NULL;
            }
        }
    }
    if (e == NULL) {
        return NULL;
    }
    e->used_frame = dev->frame;
    e->gx_frame[e->cur] = wl_gx_frame_index();
    memcpy(frame, e->q, sizeof e->q);
    return &e->view[e->cur];
}
