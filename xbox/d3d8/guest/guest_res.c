// SPDX-License-Identifier: MIT
// xbox/d3d8/guest: resources in guest memory, laid out as the Xbox's Direct3D lays them out (XDK D3D8.h:
// D3DResource is Common, Data, Lock; a pixel container adds Format and Size; a surface adds Parent). A title
// reads and writes these headers itself (Halo builds its texture headers and hands them to Register), so they
// are the only record of a resource: nothing is kept on the host but the device's own copies.
//
// Memory. Headers and small objects come from pools of cells (32, 64, 256 and 1024 bytes) carved from 64 KB
// contiguous allocations; data comes straight from the contiguous allocator (wl_xb_phys_alloc, what the
// kernel's MmAllocateContiguousMemory gives a title), as the Xbox's D3D allocates it. Data holds the physical
// address (index buffers: a virtual one, as on the Xbox: their indices are read by the CPU).
#include "xbox/d3d8/guest/guest_internal.h"
#include "xbox/runtime/page_census.h"

#include <string.h>

// ---- Pools ---------------------------------------------------------------------------------------------------

static const uint32_t k_cell[4] = {32u, 64u, 256u, 1024u};
#define POOL_CHUNK 0x10000u
#define POOL_CHUNKS 64u
static uint32_t s_chunk_va[POOL_CHUNKS];
static uint32_t s_chunk_count;

static int pool_class(uint32_t bytes) {
    for (int c = 0; c < 4; c++) {
        if (bytes <= k_cell[c]) {
            return c;
        }
    }
    return -1;
}

uint32_t wl_d3g_alloc(uint32_t bytes) {
    int c = pool_class(bytes);
    if (c < 0) {
        uint32_t phys = wl_d3g_alloc_data(bytes);
        return phys == 0xFFFFFFFFu ? 0 : (phys | WL_XB_WINDOW);
    }
    uint32_t va = g_d3g.pool_free[c];
    if (va != 0) {
        g_d3g.pool_free[c] = wl_xb_rd32(va);
        wl_xb_fill(va, 0, k_cell[c]);
        return va;
    }
    if (g_d3g.pool_next[c] + k_cell[c] > g_d3g.pool_end[c]) {
        uint32_t phys;
        if (s_chunk_count >= POOL_CHUNKS || wl_xb_phys_alloc(POOL_CHUNK, 0, 0xFFFFFFFFu, 0, &phys) != WL_OK) {
            WL_LOG_E(D3G_TAG, "out of guest memory for a %u-byte object", (unsigned)bytes);
            return 0;
        }
        s_chunk_va[s_chunk_count++] = phys | WL_XB_WINDOW;
        g_d3g.pool_next[c] = phys | WL_XB_WINDOW;
        g_d3g.pool_end[c] = g_d3g.pool_next[c] + POOL_CHUNK;
    }
    va = g_d3g.pool_next[c];
    g_d3g.pool_next[c] += k_cell[c];
    return va; // (the allocator's memory is zero)
}

void wl_d3g_free(uint32_t va, uint32_t bytes) {
    int c = pool_class(bytes);
    if (va == 0) {
        return;
    }
    if (c < 0) {
        wl_xb_phys_free(va - WL_XB_WINDOW);
        return;
    }
    wl_xb_wr32(va, g_d3g.pool_free[c]);
    g_d3g.pool_free[c] = va;
}

static int pool_owns(uint32_t va) {
    for (uint32_t i = 0; i < s_chunk_count; i++) {
        if (va - s_chunk_va[i] < POOL_CHUNK) {
            return 1;
        }
    }
    return 0;
}

uint32_t wl_d3g_alloc_data(uint32_t bytes) {
    uint32_t phys;
    if (bytes == 0) {
        bytes = 1;
    }
    if (wl_xb_phys_alloc((bytes + WL_XB_PAGE - 1u) & ~(WL_XB_PAGE - 1u), 0, 0xFFFFFFFFu, 0, &phys) != WL_OK) {
        WL_LOG_E(D3G_TAG, "out of contiguous guest memory for %u bytes of data", (unsigned)bytes);
        return 0xFFFFFFFFu;
    }
    // (the page census, a diagnostic: the replacement's data as contiguous memory, its caller 0xD3D8 so it is told
    // from the title's own MmAllocateContiguousMemory)
    wl_xb_census_alloc(WL_XB_CA_CONTIG, phys | WL_XB_WINDOW, (bytes + WL_XB_PAGE - 1u) & ~(WL_XB_PAGE - 1u), 0xD3D8u);
    return phys;
}

static void free_data(uint32_t data) {
    if (data != 0) {
        wl_xb_phys_free(data >= WL_XB_WINDOW ? data - WL_XB_WINDOW : data); // (WL_ERR_ARG when not an allocation's)
    }
}

void wl_d3g_res_reset(void) {
    // A run never turns the replacement off and on again, but the tests do, dozens of times on one guest memory:
    // the device's own memory (its back and depth buffers' pixels, the push scratch, a device object of its own)
    // and the object pools go back to it, or 64 MB runs out after about 25 devices. (What the title made and never
    // released stays: its pixels are its own.)
    if (g_d3g.back_va != 0 && pool_owns(g_d3g.back_va)) {
        free_data(wl_xb_rd32(g_d3g.back_va + D3G_RES_DATA));
    }
    if (g_d3g.depth_va != 0 && pool_owns(g_d3g.depth_va)) {
        free_data(wl_xb_rd32(g_d3g.depth_va + D3G_RES_DATA));
    }
    free_data(g_d3g.push_scratch_va);
    if (g_d3g.device_va != 0 && !pool_owns(g_d3g.device_va)) {
        free_data(g_d3g.device_va);
    }
    for (uint32_t i = 0; i < s_chunk_count; i++) {
        free_data(s_chunk_va[i]);
    }
    s_chunk_count = 0;
}

// ---- Formats (the NV2A's texture formats as D3DFORMAT numbers them: XDK D3D8Types.h D3DFMT_*) -------------------

enum { K_SWZ = 0, K_LIN = 1, K_DXT = 2 };
typedef struct {
    uint8_t bits; // per texel (DXT: per texel of a 4 x 4 block: 4 or 8)
    uint8_t kind;
} FmtInfo;
static FmtInfo fmt_info(uint32_t code) {
    switch (code) {
    case 0x00: case 0x01: case 0x0B: case 0x19: return (FmtInfo){8, K_SWZ};                     // L8 AL8 P8 A8
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x1A: case 0x27: case 0x28: case 0x29:      // 16-bit swizzled
    case 0x2C: case 0x2D: case 0x32: case 0x38: case 0x39: return (FmtInfo){16, K_SWZ};
    case 0x06: case 0x07: case 0x2A: case 0x2B: case 0x33: case 0x3A: case 0x3B: case 0x3C:      // 32-bit swizzled
        return (FmtInfo){32, K_SWZ};
    case 0x0C: return (FmtInfo){4, K_DXT};                                                        // DXT1
    case 0x0E: case 0x0F: return (FmtInfo){8, K_DXT};                                             // DXT2/3, DXT4/5
    case 0x13: case 0x1B: case 0x1F: return (FmtInfo){8, K_LIN};                                  // LIN_L8 AL8 A8
    case 0x10: case 0x11: case 0x16: case 0x17: case 0x1C: case 0x1D: case 0x20: case 0x24: case 0x25:
    case 0x30: case 0x31: case 0x35: case 0x37: case 0x3D: case 0x3E: return (FmtInfo){16, K_LIN};
    case 0x12: case 0x1E: case 0x2E: case 0x2F: case 0x36: case 0x3F: case 0x40: case 0x41: return (FmtInfo){32, K_LIN};
    default: return (FmtInfo){32, K_LIN};
    }
}

static uint32_t log2_up(uint32_t v) {
    uint32_t l = 0;
    while ((1u << l) < v && l < 15u) {
        l++;
    }
    return l;
}
static uint32_t max1(uint32_t v) {
    return v != 0 ? v : 1u;
}

// A pixel container's shape, from its header's Format and Size words.
typedef struct {
    uint32_t code, w, h, d, levels, pitch, cube;
    FmtInfo fi;
} Shape;

static Shape shape_of(uint32_t format, uint32_t size) {
    Shape s;
    s.code = (format >> D3G_FMT_FORMAT_SHIFT) & 0xFFu;
    s.fi = fmt_info(s.code);
    s.cube = (format & D3G_FMT_CUBEMAP) != 0;
    s.levels = max1((format >> D3G_FMT_MIPMAP_SHIFT) & 0xFu);
    if (size != 0) {
        s.w = (size & 0xFFFu) + 1u;
        s.h = ((size >> 12) & 0xFFFu) + 1u;
        s.pitch = ((size >> 24) + 1u) * 64u;
        s.d = 1;
        s.levels = 1;
    } else {
        s.w = 1u << ((format >> D3G_FMT_USIZE_SHIFT) & 0xFu);
        s.h = 1u << ((format >> D3G_FMT_VSIZE_SHIFT) & 0xFu);
        s.d = ((format >> D3G_FMT_DIM_SHIFT) & 0xFu) == 3u ? 1u << ((format >> D3G_FMT_PSIZE_SHIFT) & 0xFu) : 1u;
        s.pitch = 0;
    }
    return s;
}

static uint32_t level_dim(uint32_t v, uint32_t level) {
    return max1(v >> level);
}
static uint32_t level_pitch(const Shape *s, uint32_t level) {
    if (s->pitch != 0) {
        return s->pitch;
    }
    uint32_t w = level_dim(s->w, level);
    return s->fi.kind == K_DXT ? ((w + 3u) / 4u) * (s->fi.bits * 2u) : w * s->fi.bits / 8u;
}
static uint32_t level_bytes(const Shape *s, uint32_t level) {
    uint32_t h = level_dim(s->h, level), d = level_dim(s->d, level);
    if (s->fi.kind == K_DXT) {
        h = (h + 3u) / 4u;
    }
    return level_pitch(s, level) * h * d;
}
// The byte offset of a level (and a cube face: each face's chain aligned to 128 bytes).
static uint32_t level_offset(const Shape *s, uint32_t face, uint32_t level) {
    uint32_t off = 0, chain = 0;
    for (uint32_t l = 0; l < s->levels; l++) {
        if (l == level) {
            off = chain;
        }
        chain += level_bytes(s, l);
    }
    return face * ((chain + 127u) & ~127u) + off;
}
static uint32_t total_bytes(const Shape *s) {
    return level_offset(s, s->cube ? 6u : 1u, 0);
}

// The Format and Size words of a new pixel container.
static void make_format(uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint32_t usage, uint32_t d3dfmt,
                        int cube, int volume, uint32_t *format, uint32_t *size) {
    uint32_t code = d3dfmt & 0xFFu;
    FmtInfo fi = fmt_info(code);
    uint32_t lw = log2_up(max1(w)), lh = log2_up(max1(h)), ld = log2_up(max1(d));
    if (fi.kind == K_LIN) {
        levels = 1;
    } else if (levels == 0) {
        uint32_t m = lw > lh ? lw : lh;
        levels = (ld > m ? ld : m) + 1u;
    }
    if (levels > 15u) {
        levels = 15u;
    }
    uint32_t f = D3G_FMT_DMA_A | ((usage & 0x00010000u) != 0 ? 0u : D3G_FMT_BORDER_COLOR) | (cube ? D3G_FMT_CUBEMAP : 0u) |
                 ((volume ? 3u : 2u) << D3G_FMT_DIM_SHIFT) | (code << D3G_FMT_FORMAT_SHIFT) | (levels << D3G_FMT_MIPMAP_SHIFT);
    uint32_t sz = 0;
    if (fi.kind == K_LIN) {
        uint32_t pitch = (max1(w) * fi.bits / 8u + 63u) & ~63u;
        sz = ((max1(w) - 1u) & 0xFFFu) | (((max1(h) - 1u) & 0xFFFu) << 12) | (((pitch / 64u) - 1u) << 24);
    } else {
        f |= (lw << D3G_FMT_USIZE_SHIFT) | (lh << D3G_FMT_VSIZE_SHIFT) | ((volume ? ld : 0u) << D3G_FMT_PSIZE_SHIFT);
    }
    *format = f;
    *size = sz;
}

void wl_d3g_image(uint32_t header_va, uint32_t palette_va, WlD3d8Image *out) {
    out->key = header_va; // (every field written: no clearing call first)
    out->data_va = 0;
    out->format = 0;
    out->size = 0;
    out->palette_va = 0;
    out->palette_size = 0;
    if (header_va == 0) {
        return;
    }
    out->data_va = wl_d3g_data_va(wl_xb_rd32(header_va + D3G_RES_DATA));
    out->format = wl_xb_rd32(header_va + D3G_RES_FORMAT);
    out->size = wl_xb_rd32(header_va + D3G_RES_SIZE);
    if (((out->format >> D3G_FMT_FORMAT_SHIFT) & 0xFFu) == 0x0Bu && palette_va != 0) { // P8
        out->palette_va = wl_d3g_data_va(wl_xb_rd32(palette_va + D3G_RES_DATA));
        out->palette_size = 256u >> (wl_xb_rd32(palette_va + D3G_RES_COMMON) >> D3G_PALETTE_SIZE_SHIFT);
    }
}

// ---- Creating ------------------------------------------------------------------------------------------------

static uint32_t new_header(uint32_t bytes, uint32_t type, uint32_t data) {
    uint32_t va = wl_d3g_alloc(bytes);
    if (va != 0) {
        wl_xb_wr32(va + D3G_RES_COMMON, D3G_COMMON_D3DCREATED | type | 1u);
        wl_xb_wr32(va + D3G_RES_DATA, data);
        wl_xb_wr32(va + D3G_RES_LOCK, 0);
    }
    return va;
}

static uint32_t new_pixels(uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint32_t usage, uint32_t d3dfmt,
                           int cube, int volume, uint32_t type, uint32_t header_bytes) {
    uint32_t format, size;
    make_format(w, h, d, levels, usage, d3dfmt, cube, volume, &format, &size);
    Shape s = shape_of(format, size);
    uint32_t phys = wl_d3g_alloc_data(total_bytes(&s));
    if (phys == 0xFFFFFFFFu) {
        return 0;
    }
    uint32_t va = new_header(header_bytes, type, phys);
    if (va == 0) {
        wl_xb_phys_free(phys);
        return 0;
    }
    wl_xb_wr32(va + D3G_RES_FORMAT, format);
    wl_xb_wr32(va + D3G_RES_SIZE, size);
    return va;
}

uint32_t wl_d3g_make_surface(uint32_t w, uint32_t h, uint32_t d3dfmt, uint32_t *data_bytes) {
    uint32_t va = new_pixels(w, h, 1, 1, 0, d3dfmt, 0, 0, D3G_COMMON_TYPE_SURFACE, 24u);
    if (va != 0 && data_bytes != NULL) {
        Shape s = shape_of(wl_xb_rd32(va + D3G_RES_FORMAT), wl_xb_rd32(va + D3G_RES_SIZE));
        *data_bytes = total_bytes(&s);
    }
    return va;
}

static uint32_t out_ptr(uint32_t pp, uint32_t va) {
    if (pp != 0) {
        wl_xb_wr32(pp, va);
    }
    return va != 0 ? D3G_S_OK : D3G_E_OUTOFMEMORY;
}

// D3DDevice_CreateTexture(Width, Height, Levels, Usage, Format, Pool, ppTexture)
static uint32_t f_create_texture(WlD3d8Fn fn) {
    (void)fn;
    uint32_t va = new_pixels(wl_d3g_arg(0), wl_d3g_arg(1), 1, wl_d3g_arg(2), wl_d3g_arg(3), wl_d3g_arg(4), 0, 0,
                             D3G_COMMON_TYPE_TEXTURE, 20u);
    return out_ptr(wl_d3g_arg(6), va);
}
// D3DDevice_CreateVolumeTexture(Width, Height, Depth, Levels, Usage, Format, Pool, ppVolumeTexture)
static uint32_t f_create_volume(WlD3d8Fn fn) {
    (void)fn;
    uint32_t va = new_pixels(wl_d3g_arg(0), wl_d3g_arg(1), wl_d3g_arg(2), wl_d3g_arg(3), wl_d3g_arg(4), wl_d3g_arg(5),
                             0, 1, D3G_COMMON_TYPE_TEXTURE, 20u);
    return out_ptr(wl_d3g_arg(7), va);
}
// D3DDevice_CreateCubeTexture(EdgeLength, Levels, Usage, Format, Pool, ppCubeTexture)
static uint32_t f_create_cube(WlD3d8Fn fn) {
    (void)fn;
    uint32_t e = wl_d3g_arg(0);
    uint32_t va = new_pixels(e, e, 1, wl_d3g_arg(1), wl_d3g_arg(2), wl_d3g_arg(3), 1, 0, D3G_COMMON_TYPE_TEXTURE, 20u);
    return out_ptr(wl_d3g_arg(5), va);
}
// D3DDevice_CreateTexture2(Width, Height, Depth, Levels, Usage, Format, D3DType): the texture, or NULL
static uint32_t f_create_texture2(WlD3d8Fn fn) {
    (void)fn;
    uint32_t type = wl_d3g_arg(6);
    return new_pixels(wl_d3g_arg(0), wl_d3g_arg(1), type == D3G_RTYPE_VOLUMETEXTURE ? wl_d3g_arg(2) : 1u, wl_d3g_arg(3),
                      wl_d3g_arg(4), wl_d3g_arg(5), type == D3G_RTYPE_CUBETEXTURE, type == D3G_RTYPE_VOLUMETEXTURE,
                      D3G_COMMON_TYPE_TEXTURE, 20u);
}
// CreateImageSurface(W, H, Format, pp), CreateRenderTarget(W, H, Format, MultiSample, Lockable, pp),
// CreateDepthStencilSurface(W, H, Format, MultiSample, pp), CreateSurface2(W, H, Usage, Format): the surface
static uint32_t f_create_surface(WlD3d8Fn fn) {
    if (fn == WL_D3D8_FN_D3DDevice_CreateSurface2) {
        return wl_d3g_make_surface(wl_d3g_arg(0), wl_d3g_arg(1), wl_d3g_arg(3), NULL);
    }
    uint32_t pp = wl_d3g_arg(fn == WL_D3D8_FN_D3DDevice_CreateImageSurface   ? 3u
                             : fn == WL_D3D8_FN_D3DDevice_CreateRenderTarget ? 5u
                                                                             : 4u);
    return out_ptr(pp, wl_d3g_make_surface(wl_d3g_arg(0), wl_d3g_arg(1), wl_d3g_arg(2), NULL));
}

static uint32_t new_buffer(uint32_t type, uint32_t length) {
    uint32_t phys = wl_d3g_alloc_data(length);
    if (phys == 0xFFFFFFFFu) {
        return 0;
    }
    uint32_t data = type == D3G_COMMON_TYPE_INDEXBUFFER ? (phys | WL_XB_WINDOW) : phys;
    uint32_t va = new_header(12u, type, data);
    if (va == 0) {
        wl_xb_phys_free(phys);
    }
    return va;
}
// CreateVertexBuffer(Length, Usage, FVF, Pool, pp), CreateVertexBuffer2(Length)
static uint32_t f_create_vb(WlD3d8Fn fn) {
    uint32_t va = new_buffer(D3G_COMMON_TYPE_VERTEXBUFFER, wl_d3g_arg(0));
    return fn == WL_D3D8_FN_D3DDevice_CreateVertexBuffer2 ? va : out_ptr(wl_d3g_arg(4), va);
}
// CreateIndexBuffer(Length, Usage, Format, Pool, pp), CreateIndexBuffer2(Length)
static uint32_t f_create_ib(WlD3d8Fn fn) {
    uint32_t va = new_buffer(D3G_COMMON_TYPE_INDEXBUFFER, wl_d3g_arg(0));
    return fn == WL_D3D8_FN_D3DDevice_CreateIndexBuffer2 ? va : out_ptr(wl_d3g_arg(4), va);
}
// CreatePalette(Size, pp), CreatePalette2(Size): D3DPALETTESIZE 0..3 = 256, 128, 64, 32 colours
static uint32_t f_create_palette(WlD3d8Fn fn) {
    uint32_t size = wl_d3g_arg(0) & 3u;
    uint32_t phys = wl_d3g_alloc_data(4u * (256u >> size));
    uint32_t va = 0;
    if (phys != 0xFFFFFFFFu) {
        va = new_header(12u, D3G_COMMON_TYPE_PALETTE, phys);
        if (va != 0) {
            wl_xb_wr32(va + D3G_RES_COMMON, wl_xb_rd32(va + D3G_RES_COMMON) | (size << D3G_PALETTE_SIZE_SHIFT));
        } else {
            wl_xb_phys_free(phys);
        }
    }
    return fn == WL_D3D8_FN_D3DDevice_CreatePalette2 ? va : out_ptr(wl_d3g_arg(1), va);
}

// ---- Resource functions ---------------------------------------------------------------------------------------

static uint32_t header_bytes(uint32_t common) {
    uint32_t t = common & D3G_COMMON_TYPE_MASK;
    return t == D3G_COMMON_TYPE_SURFACE ? 24u : t == D3G_COMMON_TYPE_TEXTURE ? 20u : 12u;
}

static uint32_t f_addref(WlD3d8Fn fn) { // D3DResource_AddRef(pThis)
    (void)fn;
    uint32_t va = wl_d3g_arg(0);
    if (va == 0) {
        return 0;
    }
    uint32_t c = wl_xb_rd32(va + D3G_RES_COMMON);
    uint32_t rc = ((c & D3G_COMMON_REFCOUNT_MASK) + 1u) & D3G_COMMON_REFCOUNT_MASK;
    wl_xb_wr32(va + D3G_RES_COMMON, (c & ~D3G_COMMON_REFCOUNT_MASK) | rc);
    return rc;
}

static void d3g_invalidate(uint32_t va, uint32_t bytes) {
    if (g_d3g.dev != NULL) {
        wl_d3d8_invalidate(g_d3g.dev, va, bytes);
    }
}

// a resource's end by D3D's own rules (5849's D3DResource_Release and DestroyResource, XDK d3d8.lib): the
// header goes back to whoever made it; a surface of a texture's level never frees its data (it lies in the texture's;
// D3D frees a surface's data only with D3DSURFACE_OWNSMEMORY, which CreateSurfaceOfTexture never sets); the texture's
// reference is dropped by Release, never by DestroyResource. Ninja Gaiden's own code (CreateSurfaceOfTexture, from an
// inlined GetSurfaceLevel) makes level surfaces from XMemAlloc with D3DCOMMON_D3DCREATED: freed as the glue's own, a
// level 0's data (the texture's whole allocation) went back to the page allocator while the texture lived and the XAPI
// heap's block into the glue's pools (a corrupt heap in XMemAlloc; a new thread's KPCR in the freed pages, KeBugCheck
// 0xA), and its inlined Release, which drops the texture's reference itself, had it dropped twice. Off
// ("d3d8destroyold", WL_XB_D3D8DESTROYOLD): as before.
static bool s_destroy_old;
static uint32_t s_title_headers; // headers D3D's code in the title made that the glue's own Release met
void wl_d3d8_guest_destroy_old(void) {
    s_destroy_old = true;
}

bool wl_d3g_res_title_made(uint32_t va) {
    return !s_destroy_old && va != 0 && (wl_xb_rd32(va + D3G_RES_COMMON) & D3G_COMMON_D3DCREATED) != 0 && !pool_owns(va);
}

static uint32_t release(uint32_t va);
// The glue's half of DestroyResource: what the device holds of the resource, then its memory if the glue made it.
// true: D3D's code in the title made the header (the title's own DestroyResource is the one to free it)
static bool destroy(uint32_t va, uint32_t common) {
    for (uint32_t s = 0; s < 4u; s++) {
        if (g_d3g.tex_va[s] == va) {
            g_d3g.tex_va[s] = 0;
            if (g_d3g.dev != NULL) {
                wl_d3d8_set_texture(g_d3g.dev, s, NULL);
            }
        }
        if (g_d3g.pal_va[s] == va) {
            g_d3g.pal_va[s] = 0;
        }
    }
    for (uint32_t s = 0; s < 16u; s++) {
        if (g_d3g.stream_va[s] == va) {
            g_d3g.stream_va[s] = 0;
            if (g_d3g.dev != NULL) {
                wl_d3d8_set_stream_source(g_d3g.dev, s, 0, 0);
            }
        }
    }
    if (g_d3g.ib_va == va) {
        g_d3g.ib_va = 0;
    }
    if (g_d3g.dev != NULL) {
        wl_d3d8_forget(g_d3g.dev, va);
    }
    uint32_t t = common & D3G_COMMON_TYPE_MASK;
    uint32_t parent = t == D3G_COMMON_TYPE_SURFACE ? wl_xb_rd32(va + D3G_SURF_PARENT) : 0;
    if (s_destroy_old) {
        if ((common & D3G_COMMON_D3DCREATED) != 0) {
            uint32_t data = wl_xb_rd32(va + D3G_RES_DATA);
            wl_xb_phys_free(data >= WL_XB_WINDOW ? data - WL_XB_WINDOW : data);
            wl_d3g_free(va, header_bytes(common));
        } else if (parent != 0 && pool_owns(va)) { // a level's surface GetSurfaceLevel made
            wl_d3g_free(va, 24u);
            release(parent);
        }
        return false;
    }
    bool ours = pool_owns(va) != 0;
    if (parent != 0) { // a level's surface (GetSurfaceLevel's, or the title's own CreateSurfaceOfTexture's): no data
        if (ours) {
            wl_d3g_free(va, 24u);
        }
        return !ours && (common & D3G_COMMON_D3DCREATED) != 0;
    }
    if ((common & D3G_COMMON_D3DCREATED) == 0) {
        return false; // a header the title built itself (Register): nothing of it is D3D's
    }
    if (!ours) {
        return true; // made by D3D's code in the title (its XMemAlloc): its own DestroyResource frees it
    }
    uint32_t data = wl_xb_rd32(va + D3G_RES_DATA);
    wl_xb_phys_free(data >= WL_XB_WINDOW ? data - WL_XB_WINDOW : data);
    wl_d3g_free(va, header_bytes(common));
    return false;
}

static uint32_t release(uint32_t va) {
    if (va == 0) {
        return 0;
    }
    uint32_t c = wl_xb_rd32(va + D3G_RES_COMMON);
    uint32_t rc = c & D3G_COMMON_REFCOUNT_MASK;
    if (rc == 0) {
        return 0;
    }
    rc--;
    wl_xb_wr32(va + D3G_RES_COMMON, (c & ~D3G_COMMON_REFCOUNT_MASK) | rc);
    if (rc == 0 && (c & D3G_COMMON_INTREFCOUNT_MASK) == 0) {
        uint32_t parent = (c & D3G_COMMON_TYPE_MASK) == D3G_COMMON_TYPE_SURFACE ? wl_xb_rd32(va + D3G_SURF_PARENT) : 0;
        bool d3d = pool_owns(va) || (c & D3G_COMMON_D3DCREATED) != 0; // (a header the title built: its parent its own)
        if (destroy(va, c)) {
            s_title_headers++; // (the title's XMemAlloc'd header: left; an LTCG title's own Release frees its own)
        }
        if (!s_destroy_old && parent != 0 && d3d) {
            release(parent); // (D3D's Release drops the texture's reference, DestroyResource never)
        }
    }
    return rc;
}
static uint32_t f_release(WlD3d8Fn fn) { // D3DResource_Release(pThis)
    (void)fn;
    return release(wl_d3g_arg(0));
}

// D3DResource_Register(pThis, pBase): Data becomes an address from pBase, physical unless a push buffer
// (as the XDK's: Data += pBase, then masked to the 64 MB of physical memory).
static uint32_t f_register(WlD3d8Fn fn) {
    (void)fn;
    uint32_t va = wl_d3g_arg(0), base = wl_d3g_arg(1);
    if (va == 0) {
        return 0;
    }
    uint32_t data = wl_xb_rd32(va + D3G_RES_DATA) + base;
    if ((wl_xb_rd32(va + D3G_RES_COMMON) & D3G_COMMON_TYPE_MASK) != D3G_COMMON_TYPE_PUSHBUFFER) {
        data &= 0x03FFFFFFu;
    }
    wl_xb_wr32(va + D3G_RES_DATA, data);
    if (g_d3g.dev != NULL) {
        wl_d3d8_forget(g_d3g.dev, va);
    } // the header may be one the title used before for other data
    return 0;
}
static uint32_t f_zero(WlD3d8Fn fn) { // IsBusy (never: the device is done with a resource when a call returns),
    (void)fn;                       // BlockUntilNotBusy, Unlock*
    return 0;
}
static uint32_t f_get_device(WlD3d8Fn fn) { // D3DResource_GetDevice(pThis, ppDevice)
    (void)fn;
    return out_ptr(wl_d3g_arg(1), g_d3g.device_va);
}
static uint32_t type_of(uint32_t va) {
    uint32_t c = wl_xb_rd32(va + D3G_RES_COMMON);
    switch (c & D3G_COMMON_TYPE_MASK) {
    case D3G_COMMON_TYPE_VERTEXBUFFER: return D3G_RTYPE_VERTEXBUFFER;
    case D3G_COMMON_TYPE_INDEXBUFFER: return D3G_RTYPE_INDEXBUFFER;
    case D3G_COMMON_TYPE_PUSHBUFFER: return D3G_RTYPE_PUSHBUFFER;
    case D3G_COMMON_TYPE_PALETTE: return D3G_RTYPE_PALETTE;
    case D3G_COMMON_TYPE_FIXUP: return D3G_RTYPE_FIXUP;
    default: break;
    }
    uint32_t f = wl_xb_rd32(va + D3G_RES_FORMAT);
    int volume = ((f >> D3G_FMT_DIM_SHIFT) & 0xFu) == 3u;
    if ((c & D3G_COMMON_TYPE_MASK) == D3G_COMMON_TYPE_SURFACE) {
        return volume ? D3G_RTYPE_VOLUME : D3G_RTYPE_SURFACE;
    }
    return (f & D3G_FMT_CUBEMAP) != 0 ? D3G_RTYPE_CUBETEXTURE : volume ? D3G_RTYPE_VOLUMETEXTURE : D3G_RTYPE_TEXTURE;
}
static uint32_t f_get_type(WlD3d8Fn fn) { // D3DResource_GetType(pThis)
    (void)fn;
    uint32_t va = wl_d3g_arg(0);
    return va != 0 ? type_of(va) : 0;
}

// ---- Pixel containers ---------------------------------------------------------------------------------------------

static Shape shape_at(uint32_t va) {
    return shape_of(wl_xb_rd32(va + D3G_RES_FORMAT), wl_xb_rd32(va + D3G_RES_SIZE));
}

// D3DSURFACE_DESC: Format, Type, Usage, Size, MultiSampleType, Width, Height
static void write_surface_desc(uint32_t p, const Shape *s, uint32_t level, uint32_t type) {
    if (p == 0) {
        return;
    }
    wl_xb_wr32(p + 0u, s->code);
    wl_xb_wr32(p + 4u, type);
    wl_xb_wr32(p + 8u, 0);
    wl_xb_wr32(p + 12u, level_bytes(s, level));
    wl_xb_wr32(p + 16u, 0);
    wl_xb_wr32(p + 20u, level_dim(s->w, level));
    wl_xb_wr32(p + 24u, level_dim(s->h, level));
}

// D3DLOCKED_RECT: Pitch, pBits (a rect's corner added for a linear format; a swizzled level is locked whole)
static void write_locked_rect(uint32_t p, uint32_t header, const Shape *s, uint32_t face, uint32_t level, uint32_t rect) {
    uint32_t bits = wl_d3g_data_va(wl_xb_rd32(header + D3G_RES_DATA)) + level_offset(s, face, level);
    uint32_t pitch = level_pitch(s, level);
    d3g_invalidate(bits, level_bytes(s, level));
    if (rect != 0 && s->fi.kind == K_LIN) {
        bits += wl_xb_rd32(rect + 4u) * pitch + wl_xb_rd32(rect) * (s->fi.bits / 8u);
    }
    if (p != 0) {
        wl_xb_wr32(p, pitch);
        wl_xb_wr32(p + 4u, bits);
    }
}

// A surface header for a level (and face) of a texture: its own Format and Size, Data into the texture's,
// Parent the texture (which it holds a reference to).
static uint32_t level_surface(uint32_t tex, uint32_t face, uint32_t level) {
    if (tex == 0) {
        return 0;
    }
    Shape s = shape_at(tex);
    if (level >= s.levels) {
        return 0;
    }
    uint32_t va = wl_d3g_alloc(24u);
    if (va == 0) {
        return 0;
    }
    uint32_t f = wl_xb_rd32(tex + D3G_RES_FORMAT), size = wl_xb_rd32(tex + D3G_RES_SIZE);
    f &= ~(D3G_FMT_CUBEMAP | (0xFu << D3G_FMT_MIPMAP_SHIFT) | 0xFFF00000u);
    f |= 1u << D3G_FMT_MIPMAP_SHIFT;
    if (size == 0) {
        f |= log2_up(level_dim(s.w, level)) << D3G_FMT_USIZE_SHIFT | log2_up(level_dim(s.h, level)) << D3G_FMT_VSIZE_SHIFT;
    }
    wl_xb_wr32(va + D3G_RES_COMMON, D3G_COMMON_TYPE_SURFACE | 1u);
    wl_xb_wr32(va + D3G_RES_DATA, wl_xb_rd32(tex + D3G_RES_DATA) + level_offset(&s, face, level));
    wl_xb_wr32(va + D3G_RES_FORMAT, f);
    wl_xb_wr32(va + D3G_RES_SIZE, size);
    wl_xb_wr32(va + D3G_SURF_PARENT, tex);
    uint32_t c = wl_xb_rd32(tex + D3G_RES_COMMON);
    wl_xb_wr32(tex + D3G_RES_COMMON, (c & ~D3G_COMMON_REFCOUNT_MASK) | ((c + 1u) & D3G_COMMON_REFCOUNT_MASK));
    return va;
}

static uint32_t f_get_level_count(WlD3d8Fn fn) { // D3DBaseTexture_GetLevelCount(pThis)
    (void)fn;
    uint32_t va = wl_d3g_arg(0);
    return va != 0 ? shape_at(va).levels : 0;
}
static uint32_t f_tex_level_desc(WlD3d8Fn fn) { // D3DTexture/CubeTexture_GetLevelDesc(pThis, Level, pDesc)
    (void)fn;
    uint32_t va = wl_d3g_arg(0);
    if (va == 0) {
        return D3G_E_INVALIDCALL;
    }
    Shape s = shape_at(va);
    write_surface_desc(wl_d3g_arg(2), &s, wl_d3g_arg(1), D3G_RTYPE_SURFACE);
    return 0;
}
static uint32_t f_volume_level_desc(WlD3d8Fn fn) { // D3DVolumeTexture_GetLevelDesc(pThis, Level, pDesc)
    (void)fn;           // D3DVOLUME_DESC: Format, Type, Usage, Size, Width, Height, Depth
    uint32_t va = wl_d3g_arg(0), level = wl_d3g_arg(1), p = wl_d3g_arg(2);
    if (va == 0 || p == 0) {
        return D3G_E_INVALIDCALL;
    }
    Shape s = shape_at(va);
    uint32_t v[7] = {s.code, D3G_RTYPE_VOLUME, 0, level_bytes(&s, level), level_dim(s.w, level), level_dim(s.h, level),
                     level_dim(s.d, level)};
    for (uint32_t i = 0; i < 7u; i++) {
        wl_xb_wr32(p + 4u * i, v[i]);
    }
    return 0;
}
// D3DSurface_GetDesc(pThis, pDesc), D3DVolume_GetDesc(pThis, pDesc): one function serves both (a title's two may
// be one address: Halo's are), by the header's dimension: a volume's D3DVOLUME_DESC, else D3DSURFACE_DESC
static uint32_t f_surface_desc(WlD3d8Fn fn) {
    (void)fn;
    uint32_t va = wl_d3g_arg(0), p = wl_d3g_arg(1);
    if (va == 0) {
        return D3G_E_INVALIDCALL;
    }
    Shape s = shape_at(va);
    if (((wl_xb_rd32(va + D3G_RES_FORMAT) >> D3G_FMT_DIM_SHIFT) & 0xFu) == 3u) {
        uint32_t v[7] = {s.code, D3G_RTYPE_VOLUME, 0, level_bytes(&s, 0), s.w, s.h, s.d};
        for (uint32_t i = 0; p != 0 && i < 7u; i++) {
            wl_xb_wr32(p + 4u * i, v[i]);
        }
        return 0;
    }
    write_surface_desc(p, &s, 0, D3G_RTYPE_SURFACE);
    return 0;
}
// GetSurfaceLevel(pThis, Level, ppSurface), GetSurfaceLevel2(pThis, Level)
static uint32_t f_surface_level(WlD3d8Fn fn) {
    uint32_t va = level_surface(wl_d3g_arg(0), 0, wl_d3g_arg(1));
    return fn == WL_D3D8_FN_D3DTexture_GetSurfaceLevel2 ? va : out_ptr(wl_d3g_arg(2), va);
}
// GetCubeMapSurface(pThis, FaceType, Level, ppSurface), GetCubeMapSurface2(pThis, FaceType, Level)
static uint32_t f_cube_surface(WlD3d8Fn fn) {
    uint32_t va = level_surface(wl_d3g_arg(0), wl_d3g_arg(1) % 6u, wl_d3g_arg(2));
    return fn == WL_D3D8_FN_D3DCubeTexture_GetCubeMapSurface2 ? va : out_ptr(wl_d3g_arg(3), va);
}
// D3DTexture_LockRect(pThis, Level, pLockedRect, pRect, Flags)
static uint32_t f_tex_lock(WlD3d8Fn fn) {
    (void)fn;
    uint32_t va = wl_d3g_arg(0);
    if (va == 0) {
        return D3G_E_INVALIDCALL;
    }
    Shape s = shape_at(va);
    write_locked_rect(wl_d3g_arg(2), va, &s, 0, wl_d3g_arg(1), wl_d3g_arg(3));
    return 0;
}
// D3DCubeTexture_LockRect(pThis, FaceType, Level, pLockedRect, pRect, Flags)
static uint32_t f_cube_lock(WlD3d8Fn fn) {
    (void)fn;
    uint32_t va = wl_d3g_arg(0);
    if (va == 0) {
        return D3G_E_INVALIDCALL;
    }
    Shape s = shape_at(va);
    write_locked_rect(wl_d3g_arg(3), va, &s, wl_d3g_arg(1) % 6u, wl_d3g_arg(2), wl_d3g_arg(4));
    return 0;
}
// D3DSurface_LockRect(pThis, pLockedRect, pRect, Flags)
static uint32_t f_surface_lock(WlD3d8Fn fn) {
    (void)fn;
    uint32_t va = wl_d3g_arg(0);
    if (va == 0) {
        return D3G_E_INVALIDCALL;
    }
    Shape s = shape_at(va);
    write_locked_rect(wl_d3g_arg(1), va, &s, 0, 0, wl_d3g_arg(2));
    return 0;
}
// D3DVolumeTexture_LockBox(pThis, Level, pLockedBox, pBox, Flags): D3DLOCKED_BOX RowPitch, SlicePitch, pBits
static uint32_t f_volume_lock(WlD3d8Fn fn) {
    (void)fn;
    uint32_t va = wl_d3g_arg(0), level = wl_d3g_arg(1), p = wl_d3g_arg(2);
    if (va == 0) {
        return D3G_E_INVALIDCALL;
    }
    Shape s = shape_at(va);
    uint32_t bits = wl_d3g_data_va(wl_xb_rd32(va + D3G_RES_DATA)) + level_offset(&s, 0, level);
    uint32_t row = level_pitch(&s, level);
    uint32_t slice = row * (s.fi.kind == K_DXT ? (level_dim(s.h, level) + 3u) / 4u : level_dim(s.h, level));
    d3g_invalidate(bits, level_bytes(&s, level));
    if (p != 0) {
        wl_xb_wr32(p, row);
        wl_xb_wr32(p + 4u, slice);
        wl_xb_wr32(p + 8u, bits);
    }
    return 0;
}
// GetContainer(pThis, ppBaseTexture), GetContainer2(pThis): the texture a level surface is of
static uint32_t f_container(WlD3d8Fn fn) {
    uint32_t va = wl_d3g_arg(0);
    uint32_t parent = va != 0 ? wl_xb_rd32(va + D3G_SURF_PARENT) : 0;
    if (parent != 0) {
        uint32_t c = wl_xb_rd32(parent + D3G_RES_COMMON);
        wl_xb_wr32(parent + D3G_RES_COMMON, (c & ~D3G_COMMON_REFCOUNT_MASK) | ((c + 1u) & D3G_COMMON_REFCOUNT_MASK));
    }
    if (fn == WL_D3D8_FN_D3DSurface_GetContainer2) {
        return parent;
    }
    out_ptr(wl_d3g_arg(1), parent);
    return parent != 0 ? D3G_S_OK : D3G_E_NOTFOUND;
}

// ---- Buffers and palettes -----------------------------------------------------------------------------------

static uint32_t buffer_bytes(uint32_t va) {
    uint32_t data = wl_xb_rd32(va + D3G_RES_DATA);
    uint32_t phys = data >= WL_XB_WINDOW ? data - WL_XB_WINDOW : data;
    uint32_t n = wl_xb_phys_size(phys);
    return n != 0 ? n : WL_XB_PAGE;
}
// D3DVertexBuffer_Lock(pThis, OffsetToLock, SizeToLock, ppbData, Flags), Lock2(pThis, Flags)
static uint32_t f_vb_lock(WlD3d8Fn fn) {
    uint32_t va = wl_d3g_arg(0);
    if (va == 0) {
        return 0;
    }
    int two = fn == WL_D3D8_FN_D3DVertexBuffer_Lock2;
    uint32_t off = two ? 0 : wl_d3g_arg(1), size = two ? 0 : wl_d3g_arg(2);
    uint32_t p = wl_d3g_data_va(wl_xb_rd32(va + D3G_RES_DATA)) + off;
    d3g_invalidate(p, size != 0 ? size : buffer_bytes(va));
    if (two) {
        return p;
    }
    out_ptr(wl_d3g_arg(3), p);
    return 0;
}
// D3DIndexBuffer_Lock(pThis, OffsetToLock, SizeToLock, ppbData, Flags): Data is the indices' address
static uint32_t f_ib_lock(WlD3d8Fn fn) {
    (void)fn;
    uint32_t va = wl_d3g_arg(0);
    if (va == 0) {
        return 0;
    }
    out_ptr(wl_d3g_arg(3), wl_xb_rd32(va + D3G_RES_DATA) + wl_d3g_arg(1));
    return 0;
}
// D3DVertexBuffer_GetDesc / D3DIndexBuffer_GetDesc(pThis, pDesc): Format (VERTEXDATA 100, INDEX16 101), Type
static uint32_t f_buffer_desc(WlD3d8Fn fn) {
    uint32_t p = wl_d3g_arg(1);
    int vb = fn == WL_D3D8_FN_D3DVertexBuffer_GetDesc;
    if (p != 0) {
        wl_xb_wr32(p, vb ? 100u : 101u);
        wl_xb_wr32(p + 4u, vb ? D3G_RTYPE_VERTEXBUFFER : D3G_RTYPE_INDEXBUFFER);
    }
    return 0;
}
// D3DPalette_Lock(pThis, ppColors, Flags), Lock2(pThis, Flags)
static uint32_t f_palette_lock(WlD3d8Fn fn) {
    uint32_t va = wl_d3g_arg(0);
    if (va == 0) {
        return 0;
    }
    uint32_t p = wl_d3g_data_va(wl_xb_rd32(va + D3G_RES_DATA));
    d3g_invalidate(p, 4u * (256u >> (wl_xb_rd32(va + D3G_RES_COMMON) >> D3G_PALETTE_SIZE_SHIFT)));
    if (fn == WL_D3D8_FN_D3DPalette_Lock2) {
        return p;
    }
    out_ptr(wl_d3g_arg(1), p);
    return 0;
}
static uint32_t f_palette_size(WlD3d8Fn fn) { // D3DPalette_GetSize(pThis)
    (void)fn;
    uint32_t va = wl_d3g_arg(0);
    return va != 0 ? wl_xb_rd32(va + D3G_RES_COMMON) >> D3G_PALETTE_SIZE_SHIFT : 0;
}

const D3gFn wl_d3g_res_fns[WL_D3D8_FN_COUNT] = {
    [WL_D3D8_FN_D3DDevice_CreateTexture] = f_create_texture,
    [WL_D3D8_FN_D3DDevice_CreateVolumeTexture] = f_create_volume,
    [WL_D3D8_FN_D3DDevice_CreateCubeTexture] = f_create_cube,
    [WL_D3D8_FN_D3DDevice_CreateTexture2] = f_create_texture2,
    [WL_D3D8_FN_D3DDevice_CreateImageSurface] = f_create_surface,
    [WL_D3D8_FN_D3DDevice_CreateRenderTarget] = f_create_surface,
    [WL_D3D8_FN_D3DDevice_CreateDepthStencilSurface] = f_create_surface,
    [WL_D3D8_FN_D3DDevice_CreateSurface2] = f_create_surface,
    [WL_D3D8_FN_D3DDevice_CreateVertexBuffer] = f_create_vb,
    [WL_D3D8_FN_D3DDevice_CreateVertexBuffer2] = f_create_vb,
    [WL_D3D8_FN_D3DDevice_CreateIndexBuffer] = f_create_ib,
    [WL_D3D8_FN_D3DDevice_CreateIndexBuffer2] = f_create_ib,
    [WL_D3D8_FN_D3DDevice_CreatePalette] = f_create_palette,
    [WL_D3D8_FN_D3DDevice_CreatePalette2] = f_create_palette,
    [WL_D3D8_FN_D3DResource_AddRef] = f_addref,
    [WL_D3D8_FN_D3DResource_Release] = f_release,
    [WL_D3D8_FN_D3DResource_Register] = f_register,
    [WL_D3D8_FN_D3DResource_IsBusy] = f_zero,
    [WL_D3D8_FN_D3DResource_BlockUntilNotBusy] = f_zero,
    [WL_D3D8_FN_D3DResource_GetDevice] = f_get_device,
    [WL_D3D8_FN_D3DResource_GetType] = f_get_type,
    [WL_D3D8_FN_D3DBaseTexture_GetLevelCount] = f_get_level_count,
    [WL_D3D8_FN_D3DTexture_GetLevelDesc] = f_tex_level_desc,
    [WL_D3D8_FN_D3DCubeTexture_GetLevelDesc] = f_tex_level_desc,
    [WL_D3D8_FN_D3DVolumeTexture_GetLevelDesc] = f_volume_level_desc,
    [WL_D3D8_FN_D3DSurface_GetDesc] = f_surface_desc,
    [WL_D3D8_FN_D3DVolume_GetDesc] = f_surface_desc,
    [WL_D3D8_FN_D3DTexture_GetSurfaceLevel] = f_surface_level,
    [WL_D3D8_FN_D3DTexture_GetSurfaceLevel2] = f_surface_level,
    [WL_D3D8_FN_D3DCubeTexture_GetCubeMapSurface] = f_cube_surface,
    [WL_D3D8_FN_D3DCubeTexture_GetCubeMapSurface2] = f_cube_surface,
    [WL_D3D8_FN_D3DTexture_LockRect] = f_tex_lock,
    [WL_D3D8_FN_D3DCubeTexture_LockRect] = f_cube_lock,
    [WL_D3D8_FN_D3DSurface_LockRect] = f_surface_lock,
    [WL_D3D8_FN_D3DVolumeTexture_LockBox] = f_volume_lock,
    [WL_D3D8_FN_D3DTexture_UnlockRect] = f_zero,
    [WL_D3D8_FN_D3DCubeTexture_UnlockRect] = f_zero,
    [WL_D3D8_FN_D3DSurface_UnlockRect] = f_zero,
    [WL_D3D8_FN_D3DVolumeTexture_UnlockBox] = f_zero,
    [WL_D3D8_FN_D3DSurface_GetContainer] = f_container,
    [WL_D3D8_FN_D3DSurface_GetContainer2] = f_container,
    [WL_D3D8_FN_D3DVertexBuffer_Lock] = f_vb_lock,
    [WL_D3D8_FN_D3DVertexBuffer_Lock2] = f_vb_lock,
    [WL_D3D8_FN_D3DVertexBuffer_Unlock] = f_zero,
    [WL_D3D8_FN_D3DIndexBuffer_Lock] = f_ib_lock,
    [WL_D3D8_FN_D3DIndexBuffer_Unlock] = f_zero,
    [WL_D3D8_FN_D3DVertexBuffer_GetDesc] = f_buffer_desc,
    [WL_D3D8_FN_D3DIndexBuffer_GetDesc] = f_buffer_desc,
    [WL_D3D8_FN_D3DPalette_Lock] = f_palette_lock,
    [WL_D3D8_FN_D3DPalette_Lock2] = f_palette_lock,
    [WL_D3D8_FN_D3DPalette_Unlock] = f_zero,
    [WL_D3D8_FN_D3DPalette_GetSize] = f_palette_size,
};

// An LTCG title's DestroyResource: its own Release, inlined, dropped the last reference (guest_internal.h).
bool wl_d3g_res_destroy(uint32_t va) {
    if (va != 0) {
        uint32_t c = wl_xb_rd32(va + D3G_RES_COMMON);
        // (D3D's own Release calls DestroyResource with its last reference still counted, 1; an inlined
        // one may have dropped it first, 0)
        uint32_t most = s_destroy_old ? 0u : 1u;
        if ((c & D3G_COMMON_INTREFCOUNT_MASK) == 0 && (c & D3G_COMMON_REFCOUNT_MASK) <= most) {
            return destroy(va, c);
        }
    }
    return false;
}

uint32_t wl_d3g_res_title_headers(void) {
    return s_title_headers;
}

void wl_d3g_res_dims(uint32_t va, uint32_t *w, uint32_t *h) {
    Shape s = va != 0 ? shape_at(va) : (Shape){0};
    *w = s.w;
    *h = s.h;
}

// a pixel container's first level as CopyRects needs it (guest_internal.h)
uint32_t wl_d3g_res_level0(uint32_t va, uint32_t *w, uint32_t *h, uint32_t *pitch, uint32_t *bits, int *linear) {
    Shape s = shape_at(va);
    *w = s.w;
    *h = s.h;
    *pitch = level_pitch(&s, 0);
    *bits = s.fi.bits;
    *linear = s.fi.kind == K_LIN;
    return level_bytes(&s, 0);
}
