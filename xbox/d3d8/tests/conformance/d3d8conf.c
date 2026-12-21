// SPDX-License-Identifier: MIT
// xbox/d3d8's conformance scenes (d3d8conf.h): the title's side of each call, per XDK version, and the scenes.
//
// The title's side is what D3D8.h's inline functions compile to in a title built with the version (each
// version's D3D8.h, cited per call below): which library function a call becomes, its arguments, and the
// state numbers. Nothing here is an XDK's code: names, numbers and conventions only.
#include "xbox/d3d8/tests/conformance/d3d8conf.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "wl/base/endian.h"
#include "xbox/d3d8/device/device.h"
#include "xbox/d3d8/guest/guest_internal.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/regs.h"

// ---- Guest memory of the scenes' own ---------------------------------------------------------------------------
// [0, 64 KB) the stack; then the binding's globals; then each scene's arguments (reset per scene).
#define ARENA_BYTES 0x80000u
#define STACK_BYTES 0x10000u
#define RET_ADDR 0x0BADC0DEu

static struct {
    uint32_t arena;              // guest VA (the contiguous window)
    uint32_t next, scene_base;   // the scene's arguments
    uint32_t rs_va, tss_va, device_va, index_data_va;
    const WlD3d8Xdk *xdk;
    WlD3d8Binding bind;
    int16_t rs_ver[WL_D3D8_RS_COUNT]; // the version's number of each name (-1: none), as its D3D8Types.h has it
    int16_t tss_ver[WL_D3D8_TSS_COUNT];
    int on, gen_ran;
    unsigned errors;
    uint32_t unsupported0;
    char err[256];
} s;

static void fail(const char *fmt, ...) {
    if (s.errors++ == 0) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(s.err, sizeof s.err, fmt, ap);
        va_end(ap);
    }
}

const char *wl_d3c_error(void) {
    return s.err;
}

static const char *fn_name(WlD3d8Fn fn) {
    return (unsigned)fn < WL_D3D8_FN_COUNT ? wl_d3d8_fn_names[fn] : "?";
}

static uint32_t gmem(uint32_t bytes) {
    uint32_t va = s.next;
    if (s.next + bytes > s.arena + ARENA_BYTES) {
        fail("the scenes' guest memory is used up");
        return s.scene_base;
    }
    s.next += (bytes + 15u) & ~15u;
    wl_xb_fill(va, 0, bytes);
    return va;
}
static uint32_t f2u(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
static uint32_t gfloats(const float *v, unsigned n) {
    uint32_t va = gmem(4u * n);
    for (unsigned i = 0; i < n; i++) {
        wl_xb_wrf(va + 4u * i, v[i]);
    }
    return va;
}
static uint32_t gwords(const uint32_t *v, unsigned n) {
    uint32_t va = gmem(4u * n);
    for (unsigned i = 0; i < n; i++) {
        wl_xb_wr32(va + 4u * i, v[i]);
    }
    return va;
}

// ---- A call as the title's code makes it -----------------------------------------------------------------------

static void gen(void) {
    s.gen_ran = 1;
}

static int has(WlD3d8Fn fn) {
    return wl_d3d8_xdk_func(s.xdk, fn) != NULL;
}

// fn with n 32-bit arguments (the prototype's order) by the version's convention: the arguments right to left
// on the guest stack and a return address under them, a fastcall's first two in ecx and edx. The callee's
// pop is checked against the version's decorated name, and so is the number of arguments.
static uint32_t call(WlD3d8Fn fn, unsigned n, const uint32_t *a) {
    const WlD3d8XdkFunc *f = wl_d3d8_xdk_func(s.xdk, fn);
    if (f == NULL) {
        fail("%s is not in XDK %u", fn_name(fn), s.xdk->build);
        return 0;
    }
    if (f->conv != WL_D3D8_CDECL && f->arg_bytes != 4u * n) {
        fail("%s called with %u bytes of arguments, XDK %u's takes %u", fn_name(fn), 4u * n, s.xdk->build,
             f->arg_bytes);
        return 0;
    }
    int fast = f->conv == WL_D3D8_FASTCALL;
    unsigned in_regs = fast ? (n < 2u ? n : 2u) : 0u;
    uint32_t sp = s.arena + STACK_BYTES - 64u - 4u * (n - in_regs);
    wl_xb_wr32(sp, RET_ADDR);
    g_ecx = 0xEC0EC0ECu;
    g_edx = 0xED0ED0EDu;
    for (unsigned i = 0, k = 0; i < n; i++) {
        if (i < in_regs) {
            *(i == 0 ? &g_ecx : &g_edx) = a[i];
        } else {
            wl_xb_wr32(sp + 4u + 4u * k++, a[i]);
        }
    }
    g_esp = sp;
    g_eax = 0x5A5A5A5Au;
    s.gen_ran = 0;
    wl_d3d8_guest_call(fn, gen);
    if (s.gen_ran) {
        fail("%s: the title's own code ran, not the replacement", fn_name(fn));
    }
    uint32_t pop = f->conv == WL_D3D8_STDCALL ? f->arg_bytes : fast && f->arg_bytes > 8u ? f->arg_bytes - 8u : 0u;
    if (g_esp != sp + 4u + pop) {
        fail("%s popped %d bytes, XDK %u's pops %u", fn_name(fn), (int)(g_esp - sp - 4u), s.xdk->build, pop);
    }
    g_esp = sp + 4u + pop;
    return g_eax;
}
#define CALL(fn, ...)                                                                                          \
    call(WL_D3D8_FN_##fn, (unsigned)(sizeof((uint32_t[]){__VA_ARGS__}) / sizeof(uint32_t)), (uint32_t[]){__VA_ARGS__})
#define CALL0(fn) call(WL_D3D8_FN_##fn, 0, NULL)

// The out pointer a Create* call wrote (a guest DWORD of the scene's).
static uint32_t out_word(void) {
    return gmem(4);
}

// ---- The title's D3D8 calls, per version ----------------------------------------------------------------------

// D3DVSDT_* (D3D8Types.h): 3223's are the PC's numbers, 3521 on the NV2A's (size << 4 | kind).
enum { VSDT_FLOAT2, VSDT_FLOAT3, VSDT_D3DCOLOR };
static uint32_t vsdt(int t) {
    static const uint8_t pc[3] = {0x01u, 0x02u, 0x04u}, nv2a[3] = {0x22u, 0x32u, 0x40u};
    return s.xdk->build < 3521u ? pc[t] : nv2a[t];
}

// The version's number of a state, failing the scene when it has none.
static int vrs(WlD3d8Rs rs) {
    int v = s.rs_ver[rs];
    if (v < 0) {
        fail("XDK %u has no %s", s.xdk->build, wl_d3d8_rs_names[rs]);
    }
    return v;
}
static int vtss(WlD3d8Tss tss) {
    int v = s.tss_ver[tss];
    if (v < 0) {
        fail("XDK %u has texture-stage state %d", s.xdk->build, (int)tss);
    }
    return v;
}

// The inline arrays as a title's code writes them (mov [D3D__RenderState + 4 * State], Value).
static void rs_array(WlD3d8Rs rs, uint32_t v) {
    int n = vrs(rs);
    if (n >= 0) {
        wl_xb_wr32(s.rs_va + 4u * (uint32_t)n, v);
    }
}
static void tss_array(uint32_t stage, WlD3d8Tss tss, uint32_t v) {
    int n = vtss(tss);
    if (n >= 0) {
        wl_xb_wr32(s.tss_va + 4u * (stage * s.xdk->tss_count + (uint32_t)n), v);
    }
}

// SetRenderState_Simple(D3DSIMPLERENDERSTATEENCODE[State], Value), then the array: what D3D8.h's inline
// SetRenderState makes of a state below D3DRS_SIMPLE_MAX (every version's; 3223's Simple is stdcall, the
// others' fastcall: the call's convention is the version's).
static void rs_simple(WlD3d8Rs rs, uint32_t v) {
    int n = vrs(rs);
    if (n < 0) {
        return;
    }
    if ((uint32_t)n >= s.xdk->rs_simple_max || s.xdk->simple_encode == NULL || s.xdk->simple_encode[n] == 0) {
        fail("%s is not a simple state of XDK %u", wl_d3d8_rs_names[rs], s.xdk->build);
        return;
    }
    CALL(D3DDevice_SetRenderState_Simple, s.xdk->simple_encode[n], v);
    wl_xb_wr32(s.rs_va + 4u * (uint32_t)n, v);
}

// The complex states' own functions (D3D8.h's inline SetRenderState: "else if (State == D3DRS_X)
// D3DDevice_SetRenderState_X(Value)").
static const struct {
    uint16_t rs, fn;
} k_complex[] = {
    {WL_D3D8_RS_CULLMODE, WL_D3D8_FN_D3DDevice_SetRenderState_CullMode},
    {WL_D3D8_RS_ZENABLE, WL_D3D8_FN_D3DDevice_SetRenderState_ZEnable},
    {WL_D3D8_RS_FOGCOLOR, WL_D3D8_FN_D3DDevice_SetRenderState_FogColor},
    {WL_D3D8_RS_TEXTUREFACTOR, WL_D3D8_FN_D3DDevice_SetRenderState_TextureFactor},
    {WL_D3D8_RS_STENCILENABLE, WL_D3D8_FN_D3DDevice_SetRenderState_StencilEnable},
    {WL_D3D8_RS_FILLMODE, WL_D3D8_FN_D3DDevice_SetRenderState_FillMode},
    {WL_D3D8_RS_ZBIAS, WL_D3D8_FN_D3DDevice_SetRenderState_ZBias},
};

// IDirect3DDevice8_SetRenderState as D3D8.h's inline makes it: below SIMPLE_MAX Simple with the method;
// below DEFERRED_MAX SetRenderState_Deferred (3223..3911) or the array (4361 on: D3D__DirtyFlags |= ...,
// D3D__RenderState[State] = Value); above, the state's own function.
static void T_SetRenderState(WlD3d8Rs rs, uint32_t v) {
    int n = vrs(rs);
    if (n < 0) {
        return;
    }
    if ((uint32_t)n < s.xdk->rs_simple_max) {
        rs_simple(rs, v);
    } else if ((uint32_t)n < s.xdk->rs_deferred_max) {
        if (has(WL_D3D8_FN_D3DDevice_SetRenderState_Deferred)) {
            CALL(D3DDevice_SetRenderState_Deferred, (uint32_t)n, v);
        } else {
            wl_xb_wr32(s.rs_va + 4u * (uint32_t)n, v);
        }
    } else {
        for (unsigned i = 0; i < sizeof k_complex / sizeof k_complex[0]; i++) {
            if (k_complex[i].rs == rs && has((WlD3d8Fn)k_complex[i].fn)) {
                call((WlD3d8Fn)k_complex[i].fn, 1, &v);
                return;
            }
        }
        CALL(D3DDevice_SetRenderStateNotInline, (uint32_t)n, v);
    }
}

// IDirect3DDevice8_SetTextureStageState: 3223 calls D3DDevice_SetTextureStageState; 3521..3911 below
// D3DTSS_DEFERRED_MAX SetTextureState_Deferred; 4361 on writes the array there (with D3D__DirtyFlags); above,
// the named functions (TexCoordIndex, BorderColor, ColorKeyColor), else NotInline.
static void T_SetTextureStageState(uint32_t stage, WlD3d8Tss tss, uint32_t v) {
    int n = vtss(tss);
    if (n < 0) {
        return;
    }
    if (has(WL_D3D8_FN_D3DDevice_SetTextureStageState)) {
        CALL(D3DDevice_SetTextureStageState, stage, (uint32_t)n, v);
    } else if ((uint32_t)n < s.xdk->tss_deferred_max) {
        if (has(WL_D3D8_FN_D3DDevice_SetTextureState_Deferred)) {
            CALL(D3DDevice_SetTextureState_Deferred, stage, (uint32_t)n, v);
        } else {
            tss_array(stage, tss, v);
        }
    } else if (tss == WL_D3D8_TSS_TEXCOORDINDEX && has(WL_D3D8_FN_D3DDevice_SetTextureState_TexCoordIndex)) {
        CALL(D3DDevice_SetTextureState_TexCoordIndex, stage, v);
    } else {
        CALL(D3DDevice_SetTextureStageStateNotInline, stage, (uint32_t)n, v);
    }
}

// IDirect3DDevice8_CreateTexture: CreateTexture(W, H, Levels, Usage, Format, Pool, ppTexture); 4627 on
// D3DDevice_CreateTexture2(W, H, 1, Levels, Usage, Format, D3DRTYPE_TEXTURE), the texture returned.
static uint32_t T_CreateTexture(uint32_t w, uint32_t h, uint32_t levels, uint32_t format) {
    if (has(WL_D3D8_FN_D3DDevice_CreateTexture2)) {
        return CALL(D3DDevice_CreateTexture2, w, h, 1, levels, 0, format, 3);
    }
    uint32_t pp = out_word();
    if (CALL(D3DDevice_CreateTexture, w, h, levels, 0, format, 0, pp) != 0) {
        fail("CreateTexture failed");
    }
    return wl_xb_rd32(pp);
}
// IDirect3DTexture8_LockRect(Level, pLockedRect, NULL, 0): D3DTexture_LockRect in every version; the bits.
static uint32_t T_LockRect(uint32_t tex) {
    uint32_t lr = gmem(8); // D3DLOCKED_RECT: Pitch, pBits
    CALL(D3DTexture_LockRect, tex, 0, lr, 0, 0);
    uint32_t bits = wl_xb_rd32(lr + 4u);
    if (bits == 0) {
        fail("LockRect gave no bits");
    }
    return bits;
}
// IDirect3DDevice8_CreateVertexBuffer: CreateVertexBuffer(Length, Usage, FVF, Pool, pp); 4627 on
// D3DDevice_CreateVertexBuffer2(Length).
static uint32_t T_CreateVertexBuffer(uint32_t length) {
    if (has(WL_D3D8_FN_D3DDevice_CreateVertexBuffer2)) {
        return CALL(D3DDevice_CreateVertexBuffer2, length);
    }
    uint32_t pp = out_word();
    CALL(D3DDevice_CreateVertexBuffer, length, 0, 0, 0, pp);
    return wl_xb_rd32(pp);
}
// IDirect3DVertexBuffer8_Lock(0, 0, &p, 0): D3DVertexBuffer_Lock; 4627 on D3DVertexBuffer_Lock2(pThis, Flags).
static uint32_t T_LockVertexBuffer(uint32_t vb) {
    if (has(WL_D3D8_FN_D3DVertexBuffer_Lock2)) {
        return CALL(D3DVertexBuffer_Lock2, vb, 0);
    }
    uint32_t pp = out_word();
    CALL(D3DVertexBuffer_Lock, vb, 0, 0, pp, 0);
    return wl_xb_rd32(pp);
}
// IDirect3DDevice8_CreateIndexBuffer(Length, Usage, D3DFMT_INDEX16, Pool, pp); 4627 on CreateIndexBuffer2.
static uint32_t T_CreateIndexBuffer(uint32_t length) {
    if (has(WL_D3D8_FN_D3DDevice_CreateIndexBuffer2)) {
        return CALL(D3DDevice_CreateIndexBuffer2, length);
    }
    uint32_t pp = out_word();
    CALL(D3DDevice_CreateIndexBuffer, length, 0, 101, 0, pp);
    return wl_xb_rd32(pp);
}
// IDirect3DIndexBuffer8_Lock: inline from 3521 on (*ppbData = pThis->Data + OffsetToLock); 3223's a function.
static uint32_t T_LockIndexBuffer(uint32_t ib) {
    if (has(WL_D3D8_FN_D3DIndexBuffer_Lock)) {
        uint32_t pp = out_word();
        CALL(D3DIndexBuffer_Lock, ib, 0, 0, pp, 0);
        return wl_xb_rd32(pp);
    }
    return wl_xb_rd32(ib + 4u);
}
static void T_Release(uint32_t res) {
    CALL(D3DResource_Release, res);
}

static void T_SetTransform(uint32_t ts, const float m[16]) {
    CALL(D3DDevice_SetTransform, ts, gfloats(m, 16));
}
static void T_SetViewport(uint32_t x, uint32_t y, uint32_t w, uint32_t h, float zmin, float zmax) {
    uint32_t vp[6] = {x, y, w, h, f2u(zmin), f2u(zmax)};
    CALL(D3DDevice_SetViewport, gwords(vp, 6));
}
static void T_Clear(uint32_t count, uint32_t rects, uint32_t flags, uint32_t color, float z, uint32_t stencil) {
    CALL(D3DDevice_Clear, count, rects, flags, color, f2u(z), stencil);
}
static void T_SetTexture(uint32_t stage, uint32_t tex) {
    CALL(D3DDevice_SetTexture, stage, tex);
}
static void T_SetVertexShader(uint32_t handle) {
    CALL(D3DDevice_SetVertexShader, handle);
}
static void T_SetPixelShader(uint32_t handle) {
    CALL(D3DDevice_SetPixelShader, handle);
}
static void T_SetStreamSource(uint32_t stream, uint32_t vb, uint32_t stride) {
    CALL(D3DDevice_SetStreamSource, stream, vb, stride);
}
static void T_SetIndices(uint32_t ib, uint32_t base_vertex) {
    CALL(D3DDevice_SetIndices, ib, base_vertex);
}
// IDirect3DDevice8_CreateVertexShader(pDeclaration, pFunction, pHandle, Usage): the handle.
static uint32_t T_CreateVertexShader(uint32_t decl, uint32_t func) {
    uint32_t ph = out_word();
    if (CALL(D3DDevice_CreateVertexShader, decl, func, ph, 0) != 0) {
        fail("CreateVertexShader failed");
    }
    return wl_xb_rd32(ph);
}
// IDirect3DDevice8_SetVertexShaderConstant: the function (Register -96..95) through 4361; 4627's inline:
// one constant SetVertexShaderConstant1(Register + 96, p), four Constant4, else NotInline(Register + 96, p,
// 4 * Count) (fastcall each).
static void T_SetVertexShaderConstant(int reg, uint32_t p, uint32_t count) {
    if (has(WL_D3D8_FN_D3DDevice_SetVertexShaderConstant)) {
        CALL(D3DDevice_SetVertexShaderConstant, (uint32_t)reg, p, count);
    } else if (count == 1u) {
        CALL(D3DDevice_SetVertexShaderConstant1, (uint32_t)(reg + 96), p);
    } else if (count == 4u) {
        CALL(D3DDevice_SetVertexShaderConstant4, (uint32_t)(reg + 96), p);
    } else {
        CALL(D3DDevice_SetVertexShaderConstantNotInline, (uint32_t)(reg + 96), p, 4u * count);
    }
}
static uint32_t T_CreatePixelShader(uint32_t def) {
    uint32_t ph = out_word();
    if (CALL(D3DDevice_CreatePixelShader, def, ph) != 0) {
        fail("CreatePixelShader failed");
    }
    return wl_xb_rd32(ph);
}

// D3DVERTEXCOUNT(PrimitiveType, PrimitiveCount) (D3D8.h)
static uint32_t vertex_count(uint32_t prim, uint32_t prims) {
    switch (prim) {
    case 1: return prims;          // POINTLIST
    case 2: return 2u * prims;     // LINELIST
    case 3: return prims;          // LINELOOP
    case 4: return prims + 1u;     // LINESTRIP
    case 5: return 3u * prims;     // TRIANGLELIST
    case 6: case 7: return prims + 2u; // TRIANGLESTRIP, FAN
    case 8: return 4u * prims;     // QUADLIST
    case 9: return 2u * prims + 2u; // QUADSTRIP
    default: return prims;         // POLYGON
    }
}
static void T_DrawPrimitive(uint32_t prim, uint32_t start, uint32_t prims) {
    CALL(D3DDevice_DrawVertices, prim, start, vertex_count(prim, prims));
}
// IDirect3DDevice8_DrawIndexedPrimitive(Type, MinIndex, NumIndices, StartIndex, PrimitiveCount): 3223
// D3DDevice_DrawIndexedVertices(Type, StartIndex, VertexCount); 3521 on (Type, VertexCount, D3D__IndexData +
// StartIndex), D3D__IndexData a WORD pointer the title reads.
static void T_DrawIndexedPrimitive(uint32_t prim, uint32_t start_index, uint32_t prims) {
    if (s.xdk->build < 3521u) {
        CALL(D3DDevice_DrawIndexedVertices, prim, start_index, vertex_count(prim, prims));
    } else {
        CALL(D3DDevice_DrawIndexedVertices, prim, vertex_count(prim, prims),
             wl_xb_rd32(s.index_data_va) + 2u * start_index);
    }
}
static void T_DrawPrimitiveUP(uint32_t prim, uint32_t prims, uint32_t data, uint32_t stride) {
    CALL(D3DDevice_DrawVerticesUP, prim, vertex_count(prim, prims), data, stride);
}
static void T_DrawIndexedPrimitiveUP(uint32_t prim, uint32_t prims, uint32_t indices, uint32_t data,
                                     uint32_t stride) {
    CALL(D3DDevice_DrawIndexedVerticesUP, prim, vertex_count(prim, prims), indices, data, stride);
}
// Immediate mode: Begin(PrimitiveType), SetVertexData4f(Register, a, b, c, d), SetVertexDataColor(Register, Color)
// (an inline of 4f in some versions' D3D8.h: then 4f with the colour's components), End. XDK 3223 has none.
static int has_immediate(void) {
    return has(WL_D3D8_FN_D3DDevice_Begin) && has(WL_D3D8_FN_D3DDevice_SetVertexData4f) &&
           has(WL_D3D8_FN_D3DDevice_End);
}
static void T_Begin(uint32_t prim) {
    CALL(D3DDevice_Begin, prim);
}
static void T_SetVertexData4f(uint32_t reg, float a, float b, float c, float d) {
    CALL(D3DDevice_SetVertexData4f, reg, f2u(a), f2u(b), f2u(c), f2u(d));
}
static void T_SetVertexData2f(uint32_t reg, float a, float b) {
    if (has(WL_D3D8_FN_D3DDevice_SetVertexData2f)) {
        CALL(D3DDevice_SetVertexData2f, reg, f2u(a), f2u(b));
    } else {
        T_SetVertexData4f(reg, a, b, 0.0f, 1.0f);
    }
}
static void T_SetVertexDataColor(uint32_t reg, uint32_t argb) {
    if (has(WL_D3D8_FN_D3DDevice_SetVertexDataColor)) {
        CALL(D3DDevice_SetVertexDataColor, reg, argb);
    } else {
        T_SetVertexData4f(reg, (float)((argb >> 16) & 0xFFu) / 255.0f, (float)((argb >> 8) & 0xFFu) / 255.0f,
                          (float)(argb & 0xFFu) / 255.0f, (float)(argb >> 24) / 255.0f);
    }
}
static void T_End(void) {
    CALL0(D3DDevice_End);
}

// IDirect3DDevice8_Present(NULL, NULL, NULL, NULL): D3DDevice_Present through 3911, Swap(0) from 4361.
static void T_Present(void) {
    if (has(WL_D3D8_FN_D3DDevice_Swap)) {
        CALL(D3DDevice_Swap, 0);
    } else {
        CALL(D3DDevice_Present, 0, 0, 0, 0);
    }
}

// ---- Begin / end -----------------------------------------------------------------------------------------------

WlResult wl_d3c_begin(const WlD3d8Xdk *xdk) {
    s.errors = 0;
    s.err[0] = '\0';
    if (s.arena == 0) {
        uint32_t phys;
        if (wl_xb_phys_alloc(ARENA_BYTES, 0, 0xFFFFFFFFu, 0, &phys) != WL_OK) {
            fail("no guest memory for the scenes");
            return WL_ERR_NOMEM;
        }
        s.arena = phys | WL_XB_WINDOW;
    }
    s.xdk = xdk;
    for (unsigned i = 0; i < WL_D3D8_RS_COUNT; i++) {
        s.rs_ver[i] = -1;
    }
    for (unsigned i = 0; i < WL_D3D8_TSS_COUNT; i++) {
        s.tss_ver[i] = -1;
    }
    for (unsigned i = xdk->rs_count; i-- > 0;) { // (two names on one number: the lowest, as D3D8Types.h's first)
        if (xdk->rs[i] < WL_D3D8_RS_COUNT) {
            s.rs_ver[xdk->rs[i]] = (int16_t)i;
        }
    }
    for (unsigned i = xdk->tss_count; i-- > 0;) {
        if (xdk->tss[i] < WL_D3D8_TSS_COUNT) {
            s.tss_ver[xdk->tss[i]] = (int16_t)i;
        }
    }
    wl_xb_fill(s.arena, 0, ARENA_BYTES);
    s.next = s.arena + STACK_BYTES;
    s.rs_va = gmem(4u * xdk->rs_count);
    s.tss_va = gmem(4u * 4u * xdk->tss_count);
    s.device_va = gmem(4);
    s.index_data_va = gmem(4);
    s.scene_base = s.next;
    memset(&s.bind, 0, sizeof s.bind);
    s.bind.build = xdk->build;
    s.bind.render_state_va = s.rs_va;
    s.bind.texture_state_va = s.tss_va;
    s.bind.device_va = s.device_va;
    s.bind.index_data_va = s.index_data_va;
    int r = wl_d3d8_guest_enable(&s.bind);
    if (r != 0 || !wl_d3d8_guest_on() || g_d3g.xdk != xdk) {
        fail("the replacement did not take XDK %u's table", xdk->build);
        return WL_ERR_STATE;
    }
    s.on = 1;
    // Direct3D_CreateDevice(Adapter, DeviceType, hFocusWindow, BehaviorFlags, pPresentationParameters,
    // ppReturnedDeviceInterface); D3DPRESENT_PARAMETERS: 640 x 480, D3DFMT_LIN_X8R8G8B8, one back buffer,
    // the auto depth buffer D24S8
    uint32_t pp = gmem(64), out = out_word();
    wl_xb_wr32(pp + 0u, WL_D3C_W);
    wl_xb_wr32(pp + 4u, WL_D3C_H);
    wl_xb_wr32(pp + 8u, 0x1Eu);
    wl_xb_wr32(pp + 12u, 1u);
    wl_xb_wr32(pp + 20u, 1u);  // D3DSWAPEFFECT_DISCARD
    wl_xb_wr32(pp + 32u, 1u);  // EnableAutoDepthStencil
    wl_xb_wr32(pp + 36u, 0x2Au); // D3DFMT_D24S8
    uint32_t hr = CALL(Direct3D_CreateDevice, 0, 1, 0, 0x40u, pp, out);
    if (hr != 0 || g_d3g.dev == NULL || wl_xb_rd32(out) == 0 || wl_xb_rd32(s.device_va) != wl_xb_rd32(out)) {
        fail("Direct3D_CreateDevice of XDK %u: 0x%08x", xdk->build, (unsigned)hr);
        return WL_ERR_STATE;
    }
    wl_d3d8_keep_frames(g_d3g.dev, true);
    s.scene_base = s.next;
    return s.errors == 0 ? WL_OK : WL_ERR_STATE;
}

void wl_d3c_end(void) {
    if (s.on) {
        wl_d3g_disable();
        s.on = 0;
    }
}

// ---- Shared pieces of the scenes -------------------------------------------------------------------------------

#define FVF_XYZ 0x002u
#define FVF_XYZRHW 0x004u
#define FVF_DIFFUSE 0x040u
#define FVF_TEX1 0x100u
#define ZMAX 16777215.0f // D24S8's depth: XYZRHW's z is in its units

// The state every scene starts from (whatever the scene before left).
static void baseline(uint32_t fvf) {
    T_SetPixelShader(0);
    T_SetVertexShader(fvf);
    T_SetTexture(0, 0);
    T_SetTexture(1, 0);
    T_SetViewport(0, 0, WL_D3C_W, WL_D3C_H, 0.0f, 1.0f);
    T_SetRenderState(WL_D3D8_RS_CULLMODE, 0);     // D3DCULL_NONE
    T_SetRenderState(WL_D3D8_RS_ZENABLE, 1);
    T_SetRenderState(WL_D3D8_RS_ZFUNC, 0x203u);   // D3DCMP_LESSEQUAL
    T_SetRenderState(WL_D3D8_RS_ZWRITEENABLE, 1);
    T_SetRenderState(WL_D3D8_RS_ALPHABLENDENABLE, 0);
    T_SetRenderState(WL_D3D8_RS_ALPHATESTENABLE, 0);
    T_SetRenderState(WL_D3D8_RS_FOGENABLE, 0);
    T_SetRenderState(WL_D3D8_RS_LIGHTING, 0);
    T_SetRenderState(WL_D3D8_RS_COLORWRITEENABLE, 0x01010101u); // D3DCOLORWRITEENABLE_ALL
    T_SetTextureStageState(0, WL_D3D8_TSS_COLOROP, 2);   // D3DTOP_SELECTARG1
    T_SetTextureStageState(0, WL_D3D8_TSS_COLORARG1, 0); // D3DTA_DIFFUSE
    T_SetTextureStageState(0, WL_D3D8_TSS_ALPHAOP, 2);
    T_SetTextureStageState(0, WL_D3D8_TSS_ALPHAARG1, 0);
    T_SetTextureStageState(0, WL_D3D8_TSS_MINFILTER, 1); // D3DTEXF_POINT
    T_SetTextureStageState(0, WL_D3D8_TSS_MAGFILTER, 1);
    T_SetTextureStageState(1, WL_D3D8_TSS_COLOROP, 1);   // D3DTOP_DISABLE
    T_SetTextureStageState(1, WL_D3D8_TSS_ALPHAOP, 1);
}

// an XYZRHW | DIFFUSE vertex (20 bytes)
static uint32_t rhw(uint32_t va, float x, float y, uint32_t argb) {
    wl_xb_wrf(va, x);
    wl_xb_wrf(va + 4u, y);
    wl_xb_wrf(va + 8u, 0.5f * ZMAX);
    wl_xb_wrf(va + 12u, 1.0f);
    wl_xb_wr32(va + 16u, argb);
    return va + 20u;
}
// a rectangle of four XYZRHW | DIFFUSE vertices as a strip (top left, top right, bottom left, bottom right)
static uint32_t rhw_rect(uint32_t va, float x0, float y0, float x1, float y1, uint32_t argb) {
    va = rhw(va, x0, y0, argb);
    va = rhw(va, x1, y0, argb);
    va = rhw(va, x0, y1, argb);
    return rhw(va, x1, y1, argb);
}
// an XYZ | DIFFUSE [| TEX1] vertex (16 or 24 bytes)
static uint32_t xyz(uint32_t va, float x, float y, float z, uint32_t argb) {
    wl_xb_wrf(va, x);
    wl_xb_wrf(va + 4u, y);
    wl_xb_wrf(va + 8u, z);
    wl_xb_wr32(va + 12u, argb);
    return va + 16u;
}
static uint32_t xyz_uv(uint32_t va, float x, float y, float z, uint32_t argb, float u, float v) {
    va = xyz(va, x, y, z, argb);
    wl_xb_wrf(va, u);
    wl_xb_wrf(va + 4u, v);
    return va + 8u;
}
// a quad at depth z over x0..x1, y0..y1 (y up) as a strip
static uint32_t xyz_rect(uint32_t va, float x0, float y0, float x1, float y1, float z, uint32_t argb) {
    va = xyz(va, x0, y1, z, argb);
    va = xyz(va, x1, y1, z, argb);
    va = xyz(va, x0, y0, z, argb);
    return xyz(va, x1, y0, z, argb);
}

// world and view the identity, a 90-degree perspective (4:3, near 1, far 100) as the projection: a point
// (x, y, z) lands at 320 + 240 x / z, 240 - 240 y / z
static void camera(void) {
    static const float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float p[16], zn = 1.0f, zf = 100.0f, q = zf / (zf - zn);
    memset(p, 0, sizeof p);
    p[0] = 0.75f;
    p[5] = 1.0f;
    p[10] = q;
    p[11] = 1.0f;
    p[14] = -q * zn;
    T_SetTransform(6, ident); // D3DTS_WORLD
    T_SetTransform(0, ident); // D3DTS_VIEW
    T_SetTransform(1, p);     // D3DTS_PROJECTION
}

static void clear(uint32_t argb) {
    T_Clear(0, 0, 0xF0u | 1u | 2u, argb, 1.0f, 0); // TARGET | ZBUFFER | STENCIL
}

// ---- The scenes ------------------------------------------------------------------------------------------------

// Clear: the whole back buffer, then two rectangles at once, then one inside the first.
static void scene_clear(void) {
    baseline(FVF_XYZRHW | FVF_DIFFUSE);
    clear(0xFF204060u);
    static const uint32_t rects[8] = {100, 100, 200, 200, 300, 50, 420, 150}; // D3DRECT x1, y1, x2, y2
    T_Clear(2, gwords(rects, 8), 0xF0u, 0xFFFFFF00u, 1.0f, 0);
    static const uint32_t inner[4] = {150, 150, 180, 180};
    T_Clear(1, gwords(inner, 4), 0xF0u, 0xFF0000FFu, 1.0f, 0);
    T_Present();
}
static const WlD3cProbe k_clear[] = {
    {50, 50, 0x204060u, 0, "the clear colour"},
    {102, 102, 0xFFFF00u, 0, "rect 1"},
    {198, 120, 0xFFFF00u, 0, "rect 1's right edge, inside"},
    {201, 120, 0x204060u, 0, "past rect 1 (x2 excluded)"},
    {410, 140, 0xFFFF00u, 0, "rect 2"},
    {165, 165, 0x0000FFu, 0, "the inner rect"},
    {320, 400, 0x204060u, 0, "below"},
};

// Pre-transformed coloured triangles from a vertex buffer: two solid, one shaded.
static void scene_rhw_triangles(void) {
    baseline(FVF_XYZRHW | FVF_DIFFUSE);
    clear(0xFF000000u);
    uint32_t vb = T_CreateVertexBuffer(9u * 20u);
    uint32_t p = T_LockVertexBuffer(vb);
    p = rhw(p, 100, 100, 0xFFFF0000u);
    p = rhw(p, 300, 100, 0xFFFF0000u);
    p = rhw(p, 100, 300, 0xFFFF0000u);
    p = rhw(p, 400, 100, 0xFF00FF00u);
    p = rhw(p, 600, 300, 0xFF00FF00u);
    p = rhw(p, 400, 300, 0xFF00FF00u);
    p = rhw(p, 320, 320, 0xFF0000FFu);
    p = rhw(p, 620, 320, 0xFF0000FFu);
    (void)rhw(p, 320, 470, 0xFFFFFFFFu);
    T_SetStreamSource(0, vb, 20);
    T_DrawPrimitive(5, 0, 3); // D3DPT_TRIANGLELIST
    T_SetStreamSource(0, 0, 0);
    T_Release(vb);
    T_Present();
}
static const WlD3cProbe k_rhw_triangles[] = {
    {150, 150, 0xFF0000u, 0, "the red triangle"},
    {450, 250, 0x00FF00u, 0, "the green triangle"},
    {470, 322, 0x0707FFu, 8, "the shaded triangle's blue edge"},
    {350, 50, 0x000000u, 0, "outside"},
    {250, 250, 0x000000u, 0, "past the red triangle's long edge"},
};

// a 4x4 texel's colour of the swizzled texture
static uint32_t texel(uint32_t x, uint32_t y) {
    return 0xFF000000u | (x * 60u) << 16 | (y * 60u) << 8 | (x + y) * 30u;
}
// the swizzled offset of (x, y) in a 4x4 texture (the Xbox's: x and y bits interleaved, x first)
static uint32_t swizzle4(uint32_t x, uint32_t y) {
    return (x & 1u) | (y & 1u) << 1 | (x & 2u) << 1 | (y & 2u) << 2;
}

// A transformed, textured quad: a swizzled A8R8G8B8 texture and a DXT1 one, stage 0 modulating the texture
// with the vertex colour, both drawn from one vertex buffer through the camera.
static void scene_textured_quad(void) {
    baseline(FVF_XYZ | FVF_DIFFUSE | FVF_TEX1);
    clear(0xFF000000u);
    camera();
    uint32_t t0 = T_CreateTexture(4, 4, 1, 0x06u); // D3DFMT_A8R8G8B8 (swizzled)
    uint32_t bits = T_LockRect(t0);
    for (uint32_t y = 0; y < 4u; y++) {
        for (uint32_t x = 0; x < 4u; x++) {
            wl_xb_wr32(bits + 4u * swizzle4(x, y), texel(x, y));
        }
    }
    uint32_t t1 = T_CreateTexture(4, 4, 1, 0x0Cu); // D3DFMT_DXT1: one block
    bits = T_LockRect(t1);
    wl_xb_wr16(bits, 0xF800u);       // c0 red
    wl_xb_wr16(bits + 2u, 0x001Fu);  // c1 blue
    wl_xb_wr32(bits + 4u, 0xFFAA5500u); // the rows' indices 0, 1, 2, 3
    uint32_t vb = T_CreateVertexBuffer(8u * 24u);
    uint32_t p = T_LockVertexBuffer(vb);
    // (the coordinates stop short of the texture's edges, so no pixel's centre falls on a texel's edge, where
    // point sampling's tie is broken by each GX's rounding: wl/gxsoft and Dolphin's differ there)
    const float lo = 0.01f, hi = 0.99f;
    p = xyz_uv(p, -2.0f, 1.0f, 2.0f, 0xFFFFFFFFu, lo, lo);
    p = xyz_uv(p, -0.5f, 1.0f, 2.0f, 0xFFFFFFFFu, hi, lo);
    p = xyz_uv(p, -2.0f, -1.0f, 2.0f, 0xFFFFFFFFu, lo, hi);
    p = xyz_uv(p, -0.5f, -1.0f, 2.0f, 0xFFFFFFFFu, hi, hi);
    p = xyz_uv(p, 0.5f, 1.0f, 2.0f, 0xFF808080u, lo, lo);
    p = xyz_uv(p, 2.0f, 1.0f, 2.0f, 0xFF808080u, hi, lo);
    p = xyz_uv(p, 0.5f, -1.0f, 2.0f, 0xFF808080u, lo, hi);
    (void)xyz_uv(p, 2.0f, -1.0f, 2.0f, 0xFF808080u, hi, hi);
    T_SetTextureStageState(0, WL_D3D8_TSS_COLOROP, 4);   // D3DTOP_MODULATE
    T_SetTextureStageState(0, WL_D3D8_TSS_COLORARG1, 2); // D3DTA_TEXTURE
    T_SetTextureStageState(0, WL_D3D8_TSS_COLORARG2, 0); // D3DTA_DIFFUSE
    T_SetStreamSource(0, vb, 24);
    T_SetTexture(0, t0);
    T_DrawPrimitive(6, 0, 2); // D3DPT_TRIANGLESTRIP
    T_SetTexture(0, t1);
    T_DrawPrimitive(6, 4, 2);
    T_SetTexture(0, 0);
    T_SetStreamSource(0, 0, 0);
    T_Release(vb);
    T_Release(t0);
    T_Release(t1);
    T_Present();
}
// left quad: screen 80..260 x 120..360, a texel 45 x 60; right quad 380..560
#define TX(i) (uint16_t)(80 + 45 * (i) + 22)
#define TY(j) (uint16_t)(120 + 60 * (j) + 30)
static const WlD3cProbe k_textured_quad[] = {
    {TX(0), TY(0), 0x000000u, 0, "texel 0,0"},
    {TX(1), TY(0), 0x3C001Eu, 0, "texel 1,0"},
    {TX(3), TY(0), 0xB4005Au, 0, "texel 3,0"},
    {TX(0), TY(2), 0x00783Cu, 0, "texel 0,2"},
    {TX(2), TY(1), 0x783C5Au, 0, "texel 2,1"},
    {TX(3), TY(3), 0xB4B4B4u, 0, "texel 3,3"},
    {470, 150, 0x800000u, 2, "DXT1 c0 by half grey"},
    {470, 210, 0x000080u, 2, "DXT1 c1 by half grey"},
    {470, 270, 0x50002Fu, 3, "DXT1 index 2 (GX: 5/8 c0 + 3/8 c1) by half grey"},
    {470, 330, 0x2F0050u, 3, "DXT1 index 3 by half grey"},
    {320, 240, 0x000000u, 0, "between the quads"},
};

// Depth-tested overlapping meshes, one alpha-blended, under linear table fog to black (start 2, end 10).
static void scene_depth_blend_fog(void) {
    baseline(FVF_XYZ | FVF_DIFFUSE);
    clear(0xFF000000u);
    camera();
    T_SetRenderState(WL_D3D8_RS_FOGENABLE, 1);
    T_SetRenderState(WL_D3D8_RS_FOGTABLEMODE, 3); // D3DFOG_LINEAR
    T_SetRenderState(WL_D3D8_RS_FOGSTART, f2u(2.0f));
    T_SetRenderState(WL_D3D8_RS_FOGEND, f2u(10.0f));
    T_SetRenderState(WL_D3D8_RS_FOGCOLOR, 0xFF000000u);
    uint32_t vb = T_CreateVertexBuffer(12u * 16u);
    uint32_t p = T_LockVertexBuffer(vb);
    p = xyz_rect(p, -2.0f, -1.5f, 1.0f, 1.5f, 4.0f, 0xFF0000FFu); // A: blue at 4
    p = xyz_rect(p, -1.0f, -1.0f, 3.0f, 2.0f, 6.0f, 0xFFFF0000u); // B: red at 6, behind A where they meet
    (void)xyz_rect(p, -3.0f, -0.5f, -1.0f, 1.0f, 3.0f, 0x8000FF00u); // C: green, half transparent, at 3
    T_SetStreamSource(0, vb, 16);
    T_DrawPrimitive(6, 0, 2);
    T_DrawPrimitive(6, 4, 2);
    T_SetRenderState(WL_D3D8_RS_ZWRITEENABLE, 0);
    T_SetRenderState(WL_D3D8_RS_ALPHABLENDENABLE, 1);
    T_SetRenderState(WL_D3D8_RS_SRCBLEND, 0x302u);  // D3DBLEND_SRCALPHA
    T_SetRenderState(WL_D3D8_RS_DESTBLEND, 0x303u); // D3DBLEND_INVSRCALPHA
    T_DrawPrimitive(6, 8, 2);
    T_SetStreamSource(0, 0, 0);
    T_Release(vb);
    T_Present();
}
// A 200..380 x 150..330 (fog 3/4), B 280..440 x 160..280 (fog 1/2), C 80..240 x 160..280 (fog 7/8, alpha 1/2)
static const WlD3cProbe k_depth_blend_fog[] = {
    {300, 310, 0x0000BFu, 12, "A alone, fogged 3/4"},
    {330, 220, 0x0000BFu, 12, "A in front of B"},
    {410, 220, 0x800000u, 12, "B alone, fogged 1/2"},
    {120, 220, 0x007000u, 12, "C over the black, fogged 7/8, half"},
    {220, 220, 0x00705Fu, 12, "C over A"},
    {40, 40, 0x000000u, 0, "the clear (no fog)"},
};

// mov oPos, the position by c[0..3], divided by w, to the viewport (c[-38], c[-37]); oT0 v9, oD0 v3 (the
// device test's program and one instruction more, in xbox/tests/gpu/vsh_programs.py's assembly)
static const uint32_t k_clip_program[] = {
    0x00002078u | 10u << 16,
    0x00000000, 0x00EC001B, 0x0836186C, 0x08C00000, // dp4 r12.x, v0, c[0]
    0x00000000, 0x00EC201B, 0x0836186C, 0x04C00000, // dp4 r12.y, v0, c[1]
    0x00000000, 0x00EC401B, 0x0836186C, 0x02C00000, // dp4 r12.z, v0, c[2]
    0x00000000, 0x00EC601B, 0x0836186C, 0x01C00000, // dp4 r12.w, v0, c[3]
    0x00000000, 0x0600001B, 0x003603FF, 0x10180000, // rcc r1.x, r12.w
    0x00000000, 0x0040001B, 0xC400286C, 0x0EC00000, // mul r12.xyz, r12, r1.x
    0x00000000, 0x0027601B, 0x0C36006C, 0x0F200000, // mov r2, c[-37]
    0x00000000, 0x0087401B, 0xC436186C, 0x9000E800, // mad oPos.xyz, r12, c[-38], r2
    0x00000000, 0x0020121B, 0x0836006C, 0x0000F848, // mov oT0, v9
    0x00000000, 0x0020061B, 0x0836006C, 0x0000F819, // mov oD0, v3 (the last)
};

// A vertex program with constants (set as one call of two, two of one and one of four: through 4627's
// inline NotInline, Constant1 and Constant4) and a two-combiner pixel shader: r0 = t0 v0, then r0 = r0 c0.
static void scene_vertex_program_ps(void) {
    baseline(FVF_XYZRHW | FVF_DIFFUSE);
    clear(0xFF000000u);
    uint32_t decl[5] = {0x20000000u,                                 // D3DVSD_STREAM(0)
                        0x40000000u | vsdt(VSDT_FLOAT3) << 16 | 0u,   // D3DVSD_REG(0, FLOAT3)
                        0x40000000u | vsdt(VSDT_D3DCOLOR) << 16 | 3u, // D3DVSD_REG(3, D3DCOLOR)
                        0x40000000u | vsdt(VSDT_FLOAT2) << 16 | 9u,   // D3DVSD_REG(9, FLOAT2)
                        0xFFFFFFFFu};                                // D3DVSD_END
    uint32_t vs = T_CreateVertexShader(gwords(decl, 5), gwords(k_clip_program, 41));
    static const float c[16] = {0.5f, 0, 0, 0, 0, 0.5f, 0, 0, 0, 0, 0.5f, 0, 0, 0, 0, 1};
    uint32_t cva = gfloats(c, 16);
    T_SetVertexShaderConstant(0, cva, 2);
    T_SetVertexShaderConstant(2, cva + 32u, 1);
    T_SetVertexShaderConstant(3, cva + 48u, 1);
    T_SetVertexShaderConstant(4, cva, 4); // (c[4..7]: unused by the program)
    uint32_t def[60];
    memset(def, 0, sizeof def);
    def[0] = 0x18140000u;  // PSAlphaInputs[0]: t0.a, v0.a
    def[1] = 0x1C110000u;  // PSAlphaInputs[1]: r0.a, c0.a
    def[34] = 0x08040000u; // PSRGBInputs[0]: t0, v0
    def[35] = 0x0C010000u; // PSRGBInputs[1]: r0, c0
    def[26] = def[27] = 0x000000C0u; // PSAlphaOutputs[0], [1]: AB to r0
    def[45] = def[46] = 0x000000C0u; // PSRGBOutputs[0], [1]
    def[11] = 0xFF808080u; // PSConstant0[1]: combiner 1's c0
    def[53] = 2u | 0x1000u; // PSCombinerCount: two, each its own c0
    def[54] = 1;           // PSTextureModes: stage 0 PROJECT2D
    uint32_t ps = T_CreatePixelShader(gwords(def, 60));
    uint32_t tex = T_CreateTexture(4, 4, 1, 0x06u);
    uint32_t bits = T_LockRect(tex);
    for (uint32_t i = 0; i < 16u; i++) {
        wl_xb_wr32(bits + 4u * i, 0xFFFF8040u);
    }
    uint32_t vb = T_CreateVertexBuffer(4u * 24u);
    uint32_t p = T_LockVertexBuffer(vb);
    p = xyz_uv(p, -1, 1, 1, 0xFFFFFFFFu, 0, 0);
    p = xyz_uv(p, 1, 1, 1, 0xFFFFFFFFu, 1, 0);
    p = xyz_uv(p, -1, -1, 1, 0xFFFFFFFFu, 0, 1);
    (void)xyz_uv(p, 1, -1, 1, 0xFFFFFFFFu, 1, 1);
    T_SetVertexShader(vs);
    T_SetPixelShader(ps);
    T_SetTexture(0, tex);
    T_SetStreamSource(0, vb, 24);
    T_DrawPrimitive(6, 0, 2);
    T_SetPixelShader(0);
    T_SetVertexShader(FVF_XYZRHW | FVF_DIFFUSE);
    T_SetTexture(0, 0);
    T_SetStreamSource(0, 0, 0);
    CALL(D3DDevice_DeleteVertexShader, vs);
    CALL(D3DDevice_DeletePixelShader, ps);
    T_Release(vb);
    T_Release(tex);
    T_Present();
}
static const WlD3cProbe k_vertex_program_ps[] = {
    {320, 240, 0x804020u, 2, "the middle: t0 v0 c0"},
    {170, 130, 0x804020u, 2, "inside the top left corner"},
    {470, 350, 0x804020u, 2, "inside the bottom right corner"},
    {150, 110, 0x000000u, 0, "outside"},
    {500, 370, 0x000000u, 0, "outside"},
};

// Indexed and UP draws: indexed from a vertex buffer through SetIndices' base vertex and a start index,
// indexed UP, a quad list UP and a fan from the vertex buffer.
static void scene_indexed_up(void) {
    baseline(FVF_XYZRHW | FVF_DIFFUSE);
    clear(0xFF000000u);
    uint32_t vb = T_CreateVertexBuffer(14u * 20u);
    uint32_t p = T_LockVertexBuffer(vb);
    for (int i = 0; i < 4; i++) { // (what a wrong base vertex would draw: magenta over the top left)
        p = rhw(p, (float)(i & 1) * 640.0f, (float)(i >> 1) * 240.0f, 0xFFFF00FFu);
    }
    p = rhw_rect(p, 20, 20, 180, 140, 0xFFFF0000u);
    p = rhw(p, 320, 330, 0xFFFFFF00u); // the fan: a diamond round (320, 330)
    p = rhw(p, 220, 330, 0xFFFFFF00u);
    p = rhw(p, 320, 230, 0xFFFFFF00u);
    p = rhw(p, 420, 330, 0xFFFFFF00u);
    p = rhw(p, 320, 430, 0xFFFFFF00u);
    (void)rhw(p, 220, 330, 0xFFFFFF00u);
    uint32_t ib = T_CreateIndexBuffer(8u * 2u);
    uint32_t ip = T_LockIndexBuffer(ib);
    static const uint16_t idx[8] = {7, 7, 0, 1, 2, 2, 1, 3};
    for (unsigned i = 0; i < 8u; i++) {
        wl_xb_wr16(ip + 2u * i, idx[i]);
    }
    T_SetStreamSource(0, vb, 20);
    T_SetIndices(ib, 4);
    T_DrawIndexedPrimitive(5, 2, 2); // TRIANGLELIST from index 2: the red quad
    T_DrawPrimitive(7, 8, 4);        // TRIANGLEFAN of four from vertex 8: the diamond
    uint32_t up = gmem(4u * 20u), upi = gmem(12);
    (void)rhw_rect(up, 220, 20, 380, 140, 0xFF00FF00u);
    for (unsigned i = 0; i < 6u; i++) {
        wl_xb_wr16(upi + 2u * i, idx[2u + i]);
    }
    T_DrawIndexedPrimitiveUP(5, 2, upi, up, 20); // the green quad
    uint32_t q = gmem(4u * 20u), qp = q;
    qp = rhw(qp, 420, 20, 0xFF0000FFu); // a quad list's vertices go round
    qp = rhw(qp, 600, 20, 0xFF0000FFu);
    qp = rhw(qp, 600, 140, 0xFF0000FFu);
    (void)rhw(qp, 420, 140, 0xFF0000FFu);
    T_DrawPrimitiveUP(8, 1, q, 20); // D3DPT_QUADLIST
    T_SetIndices(0, 0);
    T_SetStreamSource(0, 0, 0);
    T_Release(ib);
    T_Release(vb);
    T_Present();
}
static const WlD3cProbe k_indexed_up[] = {
    {100, 80, 0xFF0000u, 0, "indexed, base vertex 4, start index 2"},
    {300, 80, 0x00FF00u, 0, "indexed UP"},
    {510, 80, 0x0000FFu, 0, "quad list UP"},
    {320, 330, 0xFFFF00u, 0, "the fan's centre"},
    {360, 300, 0xFFFF00u, 0, "the fan"},
    {250, 350, 0xFFFF00u, 0, "the fan's last triangle"},
    {230, 240, 0x000000u, 0, "outside the fan"},
    {10, 10, 0x000000u, 0, "no magenta (the base vertex)"},
    {620, 230, 0x000000u, 0, "no magenta"},
};

// The inline arrays: D3D__RenderState and D3D__TextureState written directly, as a title's inlined
// SetRenderState writes them, then a draw (the replacement reads them at the draw).
static void scene_inline_states(void) {
    baseline(FVF_XYZRHW | FVF_DIFFUSE);
    clear(0xFF000000u);
    T_SetRenderState(WL_D3D8_RS_TEXTUREFACTOR, 0xFF0000FFu);
    uint32_t up = gmem(12u * 20u);
    uint32_t p = rhw_rect(up, 100, 100, 540, 380, 0xFFFFFFFFu);
    p = rhw_rect(p, 200, 150, 440, 330, 0x80000000u);
    (void)rhw_rect(p, 250, 350, 390, 370, 0xFF00FF00u);
    T_DrawPrimitiveUP(6, 2, up, 20);
    rs_array(WL_D3D8_RS_ALPHABLENDENABLE, 1);
    rs_array(WL_D3D8_RS_SRCBLEND, 0x302u);
    rs_array(WL_D3D8_RS_DESTBLEND, 0x303u);
    rs_array(WL_D3D8_RS_ZFUNC, 0x207u); // D3DCMP_ALWAYS
    tss_array(0, WL_D3D8_TSS_COLORARG1, 3); // D3DTA_TFACTOR
    T_DrawPrimitiveUP(6, 2, up + 80u, 20);
    rs_array(WL_D3D8_RS_ALPHABLENDENABLE, 0);
    rs_array(WL_D3D8_RS_ZFUNC, 0x203u);
    tss_array(0, WL_D3D8_TSS_COLORARG1, 0); // D3DTA_DIFFUSE
    T_DrawPrimitiveUP(6, 2, up + 160u, 20);
    T_Present();
}
static const WlD3cProbe k_inline_states[] = {
    {320, 240, 0x7F7FFFu, 3, "TFACTOR blue half over white (the arrays' blend and stage)"},
    {150, 120, 0xFFFFFFu, 0, "the white quad"},
    {320, 360, 0x00FF00u, 0, "the arrays back: diffuse, no blend"},
    {20, 20, 0x000000u, 0, "outside"},
};

// SetRenderState_Simple with the method, as a title's inlined SetRenderState calls it: the alpha test
// (GREATER than 0x80), then the colour mask (alpha only: GX masks the colour whole, not by channel), and
// back.
static void scene_simple(void) {
    baseline(FVF_XYZRHW | FVF_DIFFUSE);
    clear(0xFF303030u);
    rs_simple(WL_D3D8_RS_ALPHATESTENABLE, 1);
    rs_simple(WL_D3D8_RS_ALPHAFUNC, 0x204u); // D3DCMP_GREATER
    rs_simple(WL_D3D8_RS_ALPHAREF, 0x80u);
    uint32_t up = gmem(16u * 20u);
    uint32_t p = rhw_rect(up, 100, 100, 300, 380, 0x40FFFFFFu);
    p = rhw_rect(p, 340, 100, 540, 380, 0xC0FFFFFFu);
    p = rhw_rect(p, 380, 200, 500, 280, 0xFFFF0000u);
    (void)rhw_rect(p, 400, 400, 600, 460, 0x40FF0000u);
    T_DrawPrimitiveUP(6, 2, up, 20);
    T_DrawPrimitiveUP(6, 2, up + 80u, 20);
    rs_simple(WL_D3D8_RS_ZFUNC, 0x207u); // D3DCMP_ALWAYS
    rs_simple(WL_D3D8_RS_COLORWRITEENABLE, 0x01000000u); // D3DCOLORWRITEENABLE_ALPHA
    T_DrawPrimitiveUP(6, 2, up + 160u, 20);
    rs_simple(WL_D3D8_RS_ALPHATESTENABLE, 0);
    rs_simple(WL_D3D8_RS_COLORWRITEENABLE, 0x01010101u);
    rs_simple(WL_D3D8_RS_ZFUNC, 0x203u);
    T_DrawPrimitiveUP(6, 2, up + 240u, 20);
    T_Present();
}
static const WlD3cProbe k_simple[] = {
    {200, 240, 0x303030u, 0, "alpha 0x40: not drawn (alpha test)"},
    {360, 240, 0xFFFFFFu, 0, "alpha 0xC0: drawn"},
    {440, 240, 0xFFFFFFu, 0, "the colour masked: the red quad not drawn"},
    {500, 430, 0xFF0000u, 0, "the test and the mask off again"},
    {20, 20, 0x303030u, 0, "the clear"},
};

// A glyph cache as Halo's font cache is (a10's subtitles, "Re ei e" for "Reveille" in Dolphin): a 128 x 128 swizzled
// A4R4G4B4 texture whose glyphs the title writes with the processor (no Lock between) just before the first draw that
// shows each, so its copy is made again at nearly every draw of a frame; each glyph a quad drawn twice, its shadow
// then itself, as a fan of four vertices in immediate mode (Begin, SetVertexDataColor, SetVertexData2f, a
// pre-transformed position, End; DrawVerticesUP in 3223, which has no immediate mode), normalized coordinates (the
// texture is swizzled), blended by the texture's alpha. The glyphs miss the texels an emulator samples to know a
// texture (Dolphin's 128 words: GX tiles' first rows at x 0..3 of each 32 columns), and the last glyph of a row
// reaches the texture's right edge. Seventeen copies in all: copies that took turns at two addresses were shown as
// the copy of two glyphs before.
enum { GLYPH_W = 10, GLYPH_H = 12, GLYPHS = 17 };
// glyph g's place in the cache: two to each 32 columns (x 6 and 18 of them, the last at 118 so it ends at 127), a
// row 14 texels high
static void glyph_place(unsigned g, uint32_t *x, uint32_t *y) {
    unsigned slot = g % 8u;
    *x = 32u * (slot / 2u) + (slot & 1u ? 18u : 6u) + (slot == 7u ? 4u : 0u);
    *y = 2u + 14u * (g / 8u);
}
// glyph g's colour (opaque; each channel 0 or 15, which every format keeps exactly) and its screen place: three
// pixels a texel, eight to a row
static const uint16_t k_glyph_colors[8] = {0xFF00u, 0xF0F0u, 0xF00Fu, 0xFFF0u, 0xF0FFu, 0xFF0Fu, 0xFFFFu, 0xF000u};
static uint32_t glyph_color(unsigned g) {
    return k_glyph_colors[(g + 3u * (g / 8u)) % 8u];
}
static void glyph_screen(unsigned g, float *sx, float *sy) {
    *sx = 40.0f + 66.0f * (float)(g % 8u);
    *sy = 100.0f + 80.0f * (float)(g / 8u);
}
static void glyph_write(uint32_t bits, unsigned g) {
    uint32_t gx, gy;
    glyph_place(g, &gx, &gy);
    for (uint32_t y = gy; y < gy + GLYPH_H; y++) {
        for (uint32_t x = gx; x < gx + GLYPH_W; x++) {
            uint32_t o = 0;
            for (uint32_t b = 0; b < 7u; b++) { // (the swizzle: x and y bits interleaved, x first)
                o |= ((x >> b) & 1u) << (2u * b) | ((y >> b) & 1u) << (2u * b + 1u);
            }
            // (a hole in its middle rows: a glyph, not a block, so a copy of another shows)
            wl_xb_wr16(bits + 2u * o, (uint16_t)(y >= gy + 5u && y <= gy + 7u && x >= gx + 2u && x <= gx + 7u ? 0u
                                                                                                   : glyph_color(g)));
        }
    }
}
static void glyph_quad(unsigned g, float dx, uint32_t argb) {
    uint32_t gx, gy;
    float sx, sy;
    glyph_place(g, &gx, &gy);
    glyph_screen(g, &sx, &sy);
    sx += dx;
    sy += dx;
    const float x[4] = {sx, sx + 3.0f * GLYPH_W, sx + 3.0f * GLYPH_W, sx};
    const float y[4] = {sy, sy, sy + 3.0f * GLYPH_H, sy + 3.0f * GLYPH_H};
    const float u[4] = {(float)gx / 128.0f, (float)(gx + GLYPH_W) / 128.0f, (float)(gx + GLYPH_W) / 128.0f,
                        (float)gx / 128.0f};
    const float v[4] = {(float)gy / 128.0f, (float)gy / 128.0f, (float)(gy + GLYPH_H) / 128.0f,
                        (float)(gy + GLYPH_H) / 128.0f};
    if (has_immediate()) {
        T_Begin(7); // D3DPT_TRIANGLEFAN
        for (unsigned k = 0; k < 4u; k++) {
            T_SetVertexDataColor(3, argb);    // D3DVSDE_DIFFUSE
            T_SetVertexData2f(9, u[k], v[k]); // D3DVSDE_TEXCOORD0
            T_SetVertexData4f(0, x[k], y[k], 0.5f * ZMAX, 1.0f); // D3DVSDE_POSITION: the vertex
        }
        T_End();
        return;
    }
    uint32_t data = gmem(4u * 28u), p = data;
    for (unsigned k = 0; k < 4u; k++) {
        p = rhw(p, x[k], y[k], argb);
        wl_xb_wrf(p, u[k]);
        wl_xb_wrf(p + 4u, v[k]);
        p += 8u;
    }
    T_DrawPrimitiveUP(7, 2, data, 28);
}
static void scene_glyph_cache(void) {
    baseline(FVF_XYZRHW | FVF_DIFFUSE | FVF_TEX1);
    uint32_t tex = T_CreateTexture(128, 128, 1, 0x04u); // D3DFMT_A4R4G4B4 (swizzled)
    uint32_t bits = T_LockRect(tex);
    wl_xb_fill(bits, 0, 128u * 128u * 2u);
    T_SetTexture(0, tex);
    T_SetTextureStageState(0, WL_D3D8_TSS_COLOROP, 4);   // D3DTOP_MODULATE
    T_SetTextureStageState(0, WL_D3D8_TSS_COLORARG1, 2); // D3DTA_TEXTURE
    T_SetTextureStageState(0, WL_D3D8_TSS_COLORARG2, 0); // D3DTA_DIFFUSE
    T_SetTextureStageState(0, WL_D3D8_TSS_ALPHAOP, 2);   // D3DTOP_SELECTARG1
    T_SetTextureStageState(0, WL_D3D8_TSS_ALPHAARG1, 2);
    T_SetRenderState(WL_D3D8_RS_ZENABLE, 0);
    T_SetRenderState(WL_D3D8_RS_ALPHABLENDENABLE, 1);
    T_SetRenderState(WL_D3D8_RS_SRCBLEND, 0x302u);  // D3DBLEND_SRCALPHA
    T_SetRenderState(WL_D3D8_RS_DESTBLEND, 0x303u); // D3DBLEND_INVSRCALPHA
    // a frame with the first glyph, then one that writes the others, each just before its first draw (the second
    // between the frames: without the runtime's write watch, as on the host, the device hashes a texture at its first
    // use in a frame, and at every draw for a while once it found it changed)
    clear(0xFF404040u);
    glyph_write(bits, 0);
    glyph_quad(0, 2.0f, 0xFF000000u);
    glyph_quad(0, 0.0f, 0xFFFFFFFFu);
    T_Present();
    glyph_write(bits, 1);
    clear(0xFF404040u);
    for (unsigned g = 0; g < GLYPHS; g++) {
        if (g >= 2u) {
            glyph_write(bits, g);
        }
        glyph_quad(g, 2.0f, 0xFF000000u); // (its shadow)
        glyph_quad(g, 0.0f, 0xFFFFFFFFu);
    }
    T_SetRenderState(WL_D3D8_RS_ALPHABLENDENABLE, 0);
    T_SetRenderState(WL_D3D8_RS_ZENABLE, 1);
    T_SetTexture(0, 0);
    T_Release(tex);
    T_Present();
}
// each glyph's colour near its top left; the hole of its middle rows (where the shadow's hole is too) the clear; the
// shadow's corner black. A copy shown in place of a later one leaves its glyphs the clear.
#define GLYPH_PROBE(g, rgb) {(uint16_t)(40 + 66 * ((g) % 8) + 8), (uint16_t)(100 + 80 * ((g) / 8) + 8), rgb, 0, "glyph " #g}
static const WlD3cProbe k_glyph_cache[] = {
    GLYPH_PROBE(0, 0xFF0000u), GLYPH_PROBE(1, 0x00FF00u), GLYPH_PROBE(2, 0x0000FFu), GLYPH_PROBE(3, 0xFFFF00u),
    GLYPH_PROBE(4, 0x00FFFFu), GLYPH_PROBE(5, 0xFF00FFu), GLYPH_PROBE(6, 0xFFFFFFu), GLYPH_PROBE(7, 0x000000u),
    GLYPH_PROBE(8, 0xFFFF00u), GLYPH_PROBE(9, 0x00FFFFu), GLYPH_PROBE(10, 0xFF00FFu), GLYPH_PROBE(11, 0xFFFFFFu),
    GLYPH_PROBE(12, 0x000000u), GLYPH_PROBE(13, 0xFF0000u), GLYPH_PROBE(14, 0x00FF00u), GLYPH_PROBE(15, 0x0000FFu),
    GLYPH_PROBE(16, 0xFFFFFFu),
    {40 + 15, 100 + 20, 0x404040u, 0, "glyph 0's hole: the clear"},
    {40 + 66 * 7 + 15, 100 + 20, 0x404040u, 0, "glyph 7's hole (the texture's right edge)"},
    {40 + 31, 100 + 37, 0x000000u, 0, "glyph 0's shadow"},
    {20, 20, 0x404040u, 0, "the clear"},
};

#define SCENE(n) {#n, scene_##n, k_##n, sizeof k_##n / sizeof k_##n[0]}
const WlD3cScene wl_d3c_scenes[] = {
    SCENE(clear),
    SCENE(rhw_triangles),
    SCENE(textured_quad),
    SCENE(depth_blend_fog),
    SCENE(vertex_program_ps),
    SCENE(indexed_up),
    SCENE(inline_states),
    SCENE(simple),
    SCENE(glyph_cache),
};
const unsigned wl_d3c_scene_count = sizeof wl_d3c_scenes / sizeof wl_d3c_scenes[0];

// ---- Running, probing, files -----------------------------------------------------------------------------------

static uint32_t unsupported_now(void) {
    WlD3d8Stats st;
    memset(&st, 0, sizeof st);
    wl_d3d8_stats(g_d3g.dev, &st);
    return st.unsupported + g_d3g.unsupported;
}

int wl_d3c_run(unsigned i, uint8_t *rgba) {
    s.errors = 0;
    s.err[0] = '\0';
    if (!s.on || i >= wl_d3c_scene_count) {
        fail("not begun");
        return -1;
    }
    s.next = s.scene_base;
    uint32_t u0 = unsupported_now();
    wl_d3c_scenes[i].run();
    uint32_t u1 = unsupported_now();
    if (u1 != u0) {
        fail("%u path(s) not drawn as asked (the log names them)", (unsigned)(u1 - u0));
    }
    WlResult r = rgba != NULL ? wl_d3d8_read_frame(g_d3g.dev, rgba, WL_D3C_W, WL_D3C_H) : WL_OK;
    if (r != WL_OK) {
        fail("no picture read back (%d)", (int)r);
    }
    return s.errors == 0 ? 0 : -1;
}

unsigned wl_d3c_probe(unsigned i, const uint8_t *rgba, char *why, size_t why_bytes) {
    unsigned bad = 0;
    size_t at = 0;
    if (why_bytes != 0) {
        why[0] = '\0';
    }
    if (i >= wl_d3c_scene_count) {
        return 1;
    }
    const WlD3cScene *sc = &wl_d3c_scenes[i];
    for (unsigned k = 0; k < sc->probe_count; k++) {
        const WlD3cProbe *pr = &sc->probes[k];
        const uint8_t *px = rgba + ((size_t)pr->y * WL_D3C_W + pr->x) * 4u;
        uint32_t got = (uint32_t)px[0] << 16 | (uint32_t)px[1] << 8 | px[2];
        int ok = 1;
        for (unsigned c = 0; c < 3u; c++) {
            int a = (int)((got >> (8u * c)) & 0xFFu), b = (int)((pr->rgb >> (8u * c)) & 0xFFu);
            if (a - b > pr->tol || b - a > pr->tol) {
                ok = 0;
            }
        }
        if (!ok) {
            if (bad < 4u && at < why_bytes) {
                int n = snprintf(why + at, why_bytes - at, "%s(%u,%u) %06X want %06X~%u (%s)", bad ? "; " : "",
                                 (unsigned)pr->x, (unsigned)pr->y, (unsigned)got, (unsigned)pr->rgb,
                                 (unsigned)pr->tol, pr->what);
                at = n > 0 ? at + (size_t)n : at;
            }
            bad++;
        }
    }
    return bad;
}

uint32_t wl_d3c_hash(const uint8_t *rgba) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < (size_t)WL_D3C_W * WL_D3C_H; i++) {
        for (unsigned c = 0; c < 3u; c++) {
            h = (h ^ rgba[4u * i + c]) * 16777619u;
        }
    }
    return h;
}

uint32_t wl_d3c_bin(const uint8_t *rgba, uint8_t *out, uint32_t bytes) {
    if (bytes < WL_D3C_BIN_BYTES) {
        return 0;
    }
    memcpy(out, "D3C1", 4);
    wl_wr_le32(out + 4, WL_D3C_W);
    wl_wr_le32(out + 8, WL_D3C_H);
    wl_wr_le32(out + 12, wl_d3c_hash(rgba));
    for (size_t i = 0; i < (size_t)WL_D3C_W * WL_D3C_H; i++) {
        memcpy(out + 16u + 3u * i, rgba + 4u * i, 3);
    }
    return WL_D3C_BIN_BYTES;
}

uint32_t wl_d3c_bmp(const uint8_t *rgba, uint8_t *out, uint32_t bytes) {
    if (bytes < WL_D3C_BMP_BYTES) {
        return 0;
    }
    memset(out, 0, 54);
    out[0] = 'B';
    out[1] = 'M';
    wl_wr_le32(out + 2, WL_D3C_BMP_BYTES);
    wl_wr_le32(out + 10, 54);
    wl_wr_le32(out + 14, 40);
    wl_wr_le32(out + 18, WL_D3C_W);
    wl_wr_le32(out + 22, WL_D3C_H);
    wl_wr_le16(out + 26, 1);
    wl_wr_le16(out + 28, 24);
    wl_wr_le32(out + 34, 3u * WL_D3C_W * WL_D3C_H);
    for (uint32_t y = 0; y < WL_D3C_H; y++) { // (a row of 640 x 3 bytes needs no padding)
        const uint8_t *src = rgba + (size_t)(WL_D3C_H - 1u - y) * WL_D3C_W * 4u;
        uint8_t *dst = out + 54u + (size_t)y * WL_D3C_W * 3u;
        for (uint32_t x = 0; x < WL_D3C_W; x++) {
            dst[3u * x] = src[4u * x + 2u];
            dst[3u * x + 1u] = src[4u * x + 1u];
            dst[3u * x + 2u] = src[4u * x];
        }
    }
    return WL_D3C_BMP_BYTES;
}
