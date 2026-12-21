// SPDX-License-Identifier: MIT
// The guest calls (xbox/d3d8/guest) on the runtime's guest memory, against a recording device and hand-made
// version tables for XDK 3911, 4627 and 5849:
//   - every function of each version, called with zero arguments by its convention, pops what its decorated
//     name says (stdcall N, fastcall N - 8, cdecl none), and one without a native function returns 0;
//   - the arguments are read where each convention puts them (stack, ecx/edx, the rest of a fastcall's);
//   - SetRenderState_Simple's methods map to the version's states (the pixel shader's too, the filler none);
//   - the inline arrays: what a title writes into D3D__RenderState / D3D__TextureState reaches the device at
//     the next draw, only what changed, and the native setters write the arrays;
//   - resources: the headers' words as the Xbox lays them out, Register, Lock, a level's surface, Release;
//   - the device's guest object, D3D__IndexData, the vertex shader handles and constants, the callbacks;
//   - glue3: a state call of the value held already returns at once (each convention, a shared name), the arrays
//     trusted after the learning's presents (3911), and d3d8glue3old the same device calls and arrays;
//   - state blocks: the flagged states kept, applied, captured again; a vertex buffer's reference.
#include <string.h>

#include "greatest.h"
#include "test_guest.h"
#include "xbox/d3d8/guest/guest_internal.h"
#include "xbox/runtime/mmio.h"
#include "xbox/runtime/thunk.h"

static int g_up;
static uint32_t g_arena, g_arena_next, g_stack_top;
#define ARENA_BYTES 0x100000u
#define RET_ADDR 0x0BADC0DEu

static void up(void) {
    if (g_up) {
        return;
    }
    WlXbMemConfig cfg;
    wl_xb_mem_config_default(&cfg);
    uint32_t phys;
    if (wl_xb_mem_init(&cfg) == WL_OK && wl_xb_fault_install() == WL_OK &&
        wl_xb_phys_alloc(ARENA_BYTES, 0, 0xFFFFFFFFu, 0, &phys) == WL_OK) {
        g_arena = phys | WL_XB_WINDOW;
        g_up = 1;
    }
}
static uint32_t scratch(uint32_t bytes) {
    uint32_t va = g_arena_next;
    g_arena_next += (bytes + 15u) & ~15u;
    wl_xb_fill(va, 0, bytes);
    return va;
}

typedef struct {
    uint32_t rs, tss, device, index_data;
} Globals;
static Globals g_glob;

static const WlD3d8Xdk *enable(const WlD3d8Xdk *x) {
    g_arena_next = g_arena + 0x10000u; // below: the stack
    g_stack_top = g_arena + 0x10000u - 64u;
    g_glob.rs = scratch(4u * 256u);
    g_glob.tss = scratch(4u * 4u * 64u);
    g_glob.device = scratch(4u);
    g_glob.index_data = scratch(4u);
    // (table_build 0: the build's table)
    WlD3d8Binding b = {x->build, g_glob.rs, g_glob.tss, 0, g_glob.device, g_glob.index_data, 0u, 0u, 0u};
    wl_d3g_disable();
    stub_reset();
    wl_d3g_enable_xdk(&b, x, NULL);
    return x;
}

static const WlD3d8XdkFunc *func_of(const WlD3d8Xdk *x, WlD3d8Fn fn) {
    for (uint32_t i = 0; i < x->func_count; i++) {
        if (x->funcs[i].fn == fn) {
            return &x->funcs[i];
        }
    }
    return NULL;
}
static uint32_t expected_pop(const WlD3d8XdkFunc *f) {
    return f->conv == WL_D3D8_STDCALL ? f->arg_bytes : f->conv == WL_D3D8_FASTCALL && f->arg_bytes > 8u ? f->arg_bytes - 8u : 0;
}

static int g_gen_ran;
static void gen(void) {
    g_gen_ran++;
}

// Calls fn as the title would: the arguments where the version's convention puts them, a return address at
// esp. *popped: the bytes esp moved past the return address.
static uint32_t call(const WlD3d8Xdk *x, WlD3d8Fn fn, unsigned n, const uint32_t *a, uint32_t *popped) {
    const WlD3d8XdkFunc *f = func_of(x, fn);
    int fast = f != NULL && f->conv == WL_D3D8_FASTCALL;
    uint32_t sp = g_stack_top - 4u * 16u;
    wl_xb_wr32(sp, RET_ADDR);
    g_ecx = 0xEC0EC0u;
    g_edx = 0xED0ED0u;
    unsigned k = 0;
    for (unsigned i = 0; i < n; i++) {
        if (fast && i == 0) {
            g_ecx = a[i];
        } else if (fast && i == 1) {
            g_edx = a[i];
        } else {
            wl_xb_wr32(sp + 4u + 4u * k++, a[i]);
        }
    }
    g_esp = sp;
    g_eax = 0x5A5A5A5Au;
    wl_d3d8_guest_call(fn, gen);
    if (popped != NULL) {
        *popped = g_esp - sp - 4u;
    }
    return g_eax;
}
static uint32_t call0(const WlD3d8Xdk *x, WlD3d8Fn fn, unsigned n, const uint32_t *a) {
    return call(x, fn, n, a, NULL);
}

static const WlD3d8Xdk *const k_versions[3] = {&test_xdk_3911, &test_xdk_4627, &test_xdk_5849};

// ---- The bridge ---------------------------------------------------------------------------------------------------

TEST off_runs_the_titles_code(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    wl_d3g_disable();
    g_gen_ran = 0;
    uint32_t a[2] = {0, 0}, popped;
    g_stack_top = g_arena + 0x10000u - 64u;
    call(&test_xdk_3911, WL_D3D8_FN_D3DDevice_SetTexture, 2, a, &popped);
    ASSERT_EQ(1, g_gen_ran);
    ASSERT_EQ(0xFFFFFFFCu, popped); // esp untouched: the generated body (here: nothing) does its own ret
    ASSERT_EQ(0, wl_d3d8_guest_on());
    PASS();
}

// Every function of each version with zero arguments: the pops, and nothing crashes on a NULL pointer.
TEST every_function_pops_its_bytes(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    for (unsigned v = 0; v < 3u; v++) {
        const WlD3d8Xdk *x = enable(k_versions[v]);
        uint32_t zero[16] = {0};
        call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
        for (uint32_t i = 0; i < x->func_count; i++) {
            const WlD3d8XdkFunc *f = &x->funcs[i];
            uint32_t popped;
            if (f->fn == WL_D3D8_FN_D3DDevice_GetDeviceCaps || f->fn == WL_D3D8_FN_Direct3D_GetDeviceCaps ||
                f->fn == WL_D3D8_FN_Direct3D_CheckDeviceFormat || f->fn == WL_D3D8_FN_Direct3D_CheckDepthStencilMatch) {
                continue; // (the title's own code runs for it: guest.c k_own_code)
            }
            call(x, (WlD3d8Fn)f->fn, 16, zero, &popped);
            if (popped != expected_pop(f)) {
                FAILm("a function popped other than its table says");
            }
        }
        ASSERT_EQ(1, g_stub.created);
    }
    wl_d3g_disable();
    PASS();
}

TEST unknown_function_returns_zero_and_pops(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    for (unsigned v = 0; v < 3u; v++) {
        const WlD3d8Xdk *x = enable(k_versions[v]);
        uint32_t a[5] = {1, 2, 3, 4, 5}, popped;
        uint32_t before = g_d3g.unsupported;
        ASSERT_EQ(0u, call(x, WL_D3D8_FN_D3DResource_SetPrivateData, 5, a, &popped)); // no native one
        ASSERT_EQ(20u, popped);
        ASSERT_EQ(before + 1u, g_d3g.unsupported);
        ASSERT_EQ(1, g_d3g.logged[WL_D3D8_FN_D3DResource_SetPrivateData]);
        call(x, WL_D3D8_FN_D3DResource_SetPrivateData, 5, a, &popped); // logged once, counted again
        ASSERT_EQ(1, g_d3g.logged[WL_D3D8_FN_D3DResource_SetPrivateData]);
        ASSERT_EQ(before + 2u, g_d3g.unsupported);
    }
    wl_d3g_disable();
    PASS();
}

// A cdecl function: the caller pops, so esp only passes the return address.
TEST cdecl_pops_nothing(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    static const WlD3d8XdkFunc funcs[] = {{WL_D3D8_FN_D3DDevice_SetStreamSource, WL_D3D8_CDECL, 0}};
    static const uint16_t rs[1] = {WL_D3D8_RS_ZFUNC};
    static const uint16_t tss[1] = {WL_D3D8_TSS_COLOROP};
    static const WlD3d8Xdk x = {9999, 1, funcs, 1, rs, 0, 1, 1, 1, tss, 1, NULL};
    enable(&x);
    uint32_t zero[6] = {0};
    g_d3g.dev = NULL;
    call0(&x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero); // (absent from the table: the title's code runs)
    uint32_t vb = scratch(12), popped;
    wl_xb_wr32(vb + 4u, 0x00123400u);
    g_d3g.dev = (WlD3d8Device *)&g_stub; // (any non-NULL device: the stub ignores it)
    uint32_t a[3] = {3, vb, 24};
    call(&x, WL_D3D8_FN_D3DDevice_SetStreamSource, 3, a, &popped);
    ASSERT_EQ(0u, popped);
    ASSERT_EQ(0x80123400u, g_stub.stream_va[3]);
    ASSERT_EQ(24u, g_stub.stream_stride[3]);
    g_d3g.dev = NULL;
    wl_d3g_disable();
    PASS();
}

// The arguments where each convention puts them, in every version.
TEST conventions_read_arguments(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    for (unsigned v = 0; v < 3u; v++) {
        const WlD3d8Xdk *x = enable(k_versions[v]);
        uint32_t zero[6] = {0}, popped;
        call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
        // stdcall: SetStreamSource(StreamNumber, pStreamData, Stride)
        uint32_t vb = scratch(12);
        wl_xb_wr32(vb + 4u, 0x00200000u);
        uint32_t s[3] = {2, vb, 32};
        call(x, WL_D3D8_FN_D3DDevice_SetStreamSource, 3, s, &popped);
        ASSERT_EQ(12u, popped);
        ASSERT_EQ(0x80200000u, g_stub.stream_va[2]);
        ASSERT_EQ(32u, g_stub.stream_stride[2]);
        // fastcall, two in registers: SetRenderState_Simple(Method = ZFUNC's, Value)
        uint32_t m[2] = {x->simple_encode[x->rs_ps_max], 0x203u};
        call(x, WL_D3D8_FN_D3DDevice_SetRenderState_Simple, 2, m, &popped);
        ASSERT_EQ(0u, popped);
        ASSERT_EQ(0x203u, g_stub.rs[WL_D3D8_RS_ZFUNC]);
        // fastcall, the third on the stack: SwitchTexture(Method = stage 2's offset, Data, Format)
        uint32_t sw[3] = {0x00081B80u, 0x00345000u, 0x00071229u};
        call(x, WL_D3D8_FN_D3DDevice_SwitchTexture, 3, sw, &popped);
        ASSERT_EQ(4u, popped);
        ASSERT_EQ(0x80345000u, g_stub.tex[2].data_va);
        ASSERT_EQ(0x00071229u, g_stub.tex[2].format);
        if (x->build == 3911) {
            // fastcall SetTextureState_Deferred(Stage, Type, Value): ADDRESSU is 10 in 3911
            uint32_t t[3] = {1, 10, 3};
            call(x, WL_D3D8_FN_D3DDevice_SetTextureState_Deferred, 3, t, &popped);
            ASSERT_EQ(4u, popped);
            ASSERT_EQ(3u, g_stub.tss[1][WL_D3D8_TSS_ADDRESSU]);
            ASSERT_EQ(3u, wl_xb_rd32(g_glob.tss + 4u * (1u * 32u + 10u))); // the array, [stage][state]
            // stdcall SetVertexShaderConstant(Register, pConstantData, ConstantCount in vectors)
            uint32_t p = scratch(32);
            wl_xb_wrf(p, 1.5f);
            wl_xb_wrf(p + 16u, -2.0f);
            uint32_t c[3] = {(uint32_t)-10, p, 2};
            call(x, WL_D3D8_FN_D3DDevice_SetVertexShaderConstant, 3, c, &popped);
            ASSERT_EQ(12u, popped);
            ASSERT_EQ(-10, g_stub.last_vsc_reg);
            ASSERT_EQ(2u, g_stub.last_vsc_count);
            ASSERT_EQ(-2.0f, g_stub.vsc[86 + 1][0]);
        } else {
            // fastcall SetVertexShaderConstant1(Register + 96, pConstantData), NotInline(Register + 96, p, DWORDs)
            uint32_t p = scratch(32);
            wl_xb_wrf(p, 7.0f);
            wl_xb_wrf(p + 16u, 9.0f);
            uint32_t c1[2] = {96u + 5u, p};
            call(x, WL_D3D8_FN_D3DDevice_SetVertexShaderConstant1, 2, c1, &popped);
            ASSERT_EQ(0u, popped);
            ASSERT_EQ(5, g_stub.last_vsc_reg);
            ASSERT_EQ(1u, g_stub.last_vsc_count);
            ASSERT_EQ(7.0f, g_stub.vsc[96 + 5][0]);
            uint32_t cn[3] = {96u - 10u, p, 8u};
            call(x, WL_D3D8_FN_D3DDevice_SetVertexShaderConstantNotInline, 3, cn, &popped);
            ASSERT_EQ(4u, popped);
            ASSERT_EQ(-10, g_stub.last_vsc_reg);
            ASSERT_EQ(2u, g_stub.last_vsc_count);
            ASSERT_EQ(9.0f, g_stub.vsc[96 - 10 + 1][0]);
        }
        // a float on the stack: Clear(Count, pRects, Flags, Color, Z, Stencil)
        float z = 0.25f;
        uint32_t zb;
        memcpy(&zb, &z, 4);
        uint32_t cl[6] = {0, 0, 0xF3u, 0xFF102030u, zb, 0};
        call(x, WL_D3D8_FN_D3DDevice_Clear, 6, cl, &popped);
        ASSERT_EQ(24u, popped);
        ASSERT_EQ(0xF3u, g_stub.last_clear_flags);
        ASSERT_EQ(0xFF102030u, g_stub.last_clear_color);
        ASSERT_EQ(0.25f, g_stub.last_clear_z);
    }
    wl_d3g_disable();
    PASS();
}

// ---- States -----------------------------------------------------------------------------------------------------

static int method_unique(const WlD3d8Xdk *x, uint32_t method) {
    int n = 0;
    for (uint32_t i = 0; i < x->rs_simple_max; i++) {
        n += x->simple_encode[i] == method;
    }
    return n == 1;
}

TEST simple_maps_methods_to_states(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    for (unsigned v = 0; v < 3u; v++) {
        const WlD3d8Xdk *x = enable(k_versions[v]);
        uint32_t zero[6] = {0};
        call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
        unsigned checked = 0;
        for (uint32_t vrs = 0; vrs < x->rs_simple_max; vrs++) {
            uint32_t method = x->simple_encode[vrs];
            uint32_t sets = g_stub.rs_sets;
            uint32_t a[2] = {method, 0x1000u + vrs};
            call0(x, WL_D3D8_FN_D3DDevice_SetRenderState_Simple, 2, a);
            if (!method_unique(x, method) || x->rs[vrs] >= WL_D3D8_RS_COUNT) {
                ASSERT_EQ(sets, g_stub.rs_sets); // a filler: the array brings it in
                continue;
            }
            ASSERT_EQ((int)x->rs[vrs], g_stub.last_rs);
            ASSERT_EQ(0x1000u + vrs, g_stub.rs[x->rs[vrs]]);
            ASSERT_EQ(0x1000u + vrs, wl_xb_rd32(g_glob.rs + 4u * vrs));
            checked++;
        }
        ASSERT(checked >= 24u + 56u);
        // the pixel shader's: the NV2A's combiner methods
        uint32_t a[2] = {0x00040260u, 0x11u};
        call0(x, WL_D3D8_FN_D3DDevice_SetRenderState_Simple, 2, a);
        ASSERT_EQ(0x11u, g_stub.rs[WL_D3D8_RS_PSALPHAINPUTS0]);
        uint32_t b[2] = {0x00041E78u, 0x22u};
        call0(x, WL_D3D8_FN_D3DDevice_SetRenderState_Simple, 2, b);
        ASSERT_EQ(0x22u, g_stub.rs[WL_D3D8_RS_PSINPUTTEXTURE]);
        ASSERT_EQ(0x22u, wl_xb_rd32(g_glob.rs + 4u * 56u));
    }
    wl_d3g_disable();
    PASS();
}

TEST inline_arrays_reach_the_device(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    for (unsigned v = 0; v < 3u; v++) {
        const WlD3d8Xdk *x = enable(k_versions[v]);
        // the device's defaults land in the arrays at CreateDevice
        g_stub.rs[WL_D3D8_RS_ZFUNC] = 0x203u;
        g_stub.tss[0][WL_D3D8_TSS_COLOROP] = 4u;
        uint32_t zero[6] = {0};
        call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
        ASSERT_EQ(0x203u, wl_xb_rd32(g_glob.rs + 4u * (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_ZFUNC]));
        int vt_colorop = g_d3g.tss_ver[WL_D3D8_TSS_COLOROP];
        ASSERT_EQ(4u, wl_xb_rd32(g_glob.tss + 4u * (uint32_t)vt_colorop));
        ASSERT(wl_xb_rd32(g_glob.device) != 0); // D3D__pDevice
        // a deferred state and a texture-stage state written inline, as the XDK's inline setters do
        int fog = g_d3g.rs_ver[WL_D3D8_RS_FOGENABLE];
        int addru = g_d3g.tss_ver[WL_D3D8_TSS_ADDRESSU];
        ASSERT(fog >= (int)x->rs_simple_max && fog < (int)x->rs_deferred_max);
        wl_xb_wr32(g_glob.rs + 4u * (uint32_t)fog, 1u);
        wl_xb_wr32(g_glob.tss + 4u * (2u * x->tss_count + (uint32_t)addru), 3u);
        uint32_t rs_sets = g_stub.rs_sets, tss_sets = g_stub.tss_sets;
        uint32_t d[3] = {5, 0, 3};
        call0(x, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
        ASSERT_EQ(1u, g_stub.draws);
        ASSERT_EQ(1u, g_stub.rs[WL_D3D8_RS_FOGENABLE]);
        ASSERT_EQ(3u, g_stub.tss[2][WL_D3D8_TSS_ADDRESSU]);
        ASSERT_EQ(rs_sets + 1u, g_stub.rs_sets); // only what changed
        ASSERT_EQ(tss_sets + 1u, g_stub.tss_sets);
        call0(x, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
        ASSERT_EQ(rs_sets + 1u, g_stub.rs_sets);
        // a native setter writes the array (and its shadow: the next draw sends nothing)
        uint32_t cull[1] = {0x901u};
        call0(x, WL_D3D8_FN_D3DDevice_SetRenderState_CullMode, 1, cull);
        ASSERT_EQ(0x901u, g_stub.rs[WL_D3D8_RS_CULLMODE]);
        ASSERT_EQ(0x901u, wl_xb_rd32(g_glob.rs + 4u * (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_CULLMODE]));
        rs_sets = g_stub.rs_sets;
        uint32_t c[6] = {0, 0, 1, 0, 0, 0};
        call0(x, WL_D3D8_FN_D3DDevice_Clear, 6, c);
        ASSERT_EQ(rs_sets, g_stub.rs_sets);
        // GetRenderState reads the device
        uint32_t pv = scratch(4);
        uint32_t g[2] = {(uint32_t)fog, pv};
        call0(x, WL_D3D8_FN_D3DDevice_GetRenderState, 2, g);
        ASSERT_EQ(1u, wl_xb_rd32(pv));
        // SetRenderStateNotInline by the version's number
        uint32_t ni[2] = {(uint32_t)g_d3g.rs_ver[WL_D3D8_RS_ALPHAREF], 0x80u};
        call0(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, ni);
        ASSERT_EQ(0x80u, g_stub.rs[WL_D3D8_RS_ALPHAREF]);
        // present syncs too
        wl_xb_wr32(g_glob.rs + 4u * (uint32_t)fog, 0u);
        uint32_t pr[4] = {0};
        call0(x, x->build == 3911 ? WL_D3D8_FN_D3DDevice_Present : WL_D3D8_FN_D3DDevice_Swap, x->build == 3911 ? 4 : 1, pr);
        ASSERT_EQ(0u, g_stub.rs[WL_D3D8_RS_FOGENABLE]);
        ASSERT_EQ(1u, g_stub.presents);
    }
    wl_d3g_disable();
    PASS();
}

// What the glue's fast paths keep exact: a native setter's value over a title's inline write of the same state, a
// misaligned stack, the sync's range
TEST native_set_of_the_shadows_value_still_overwrites_the_array(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    for (unsigned v = 0; v < 3u; v++) {
        const WlD3d8Xdk *x = enable(k_versions[v]);
        uint32_t zero[6] = {0};
        call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
        uint32_t fog = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_FOGENABLE];
        uint32_t addru = (uint32_t)g_d3g.tss_ver[WL_D3D8_TSS_ADDRESSU];
        // the device and the shadow hold 0; the title writes 1 inline, and a native setter sets 0 before any draw: the
        // array is 0 again and the device never sees the 1
        wl_xb_wr32(g_glob.rs + 4u * fog, 1u);
        uint32_t a[2] = {fog, 0u};
        call0(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, a);
        ASSERT_EQ(0u, wl_xb_rd32(g_glob.rs + 4u * fog));
        wl_xb_wr32(g_glob.tss + 4u * (1u * x->tss_count + addru), 2u);
        uint32_t t[3] = {1u, addru, 0u};
        call0(x, WL_D3D8_FN_D3DDevice_SetTextureStageStateNotInline, 3, t);
        ASSERT_EQ(0u, wl_xb_rd32(g_glob.tss + 4u * (1u * x->tss_count + addru)));
        uint32_t d[3] = {5, 0, 3};
        call0(x, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
        ASSERT_EQ(0u, g_stub.rs[WL_D3D8_RS_FOGENABLE]);
        ASSERT_EQ(0u, g_stub.tss[1][WL_D3D8_TSS_ADDRESSU]);
        // a value the device and array hold: nothing is sent again
        uint32_t sets = g_stub.rs_sets, tsets = g_stub.tss_sets;
        call0(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, a);
        call0(x, WL_D3D8_FN_D3DDevice_SetTextureStageStateNotInline, 3, t);
        ASSERT_EQ(sets, g_stub.rs_sets);
        ASSERT_EQ(tsets, g_stub.tss_sets);
        // another value goes to all three
        a[1] = 1u;
        call0(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, a);
        ASSERT_EQ(sets + 1u, g_stub.rs_sets);
        ASSERT_EQ(1u, g_stub.rs[WL_D3D8_RS_FOGENABLE]);
        ASSERT_EQ(1u, wl_xb_rd32(g_glob.rs + 4u * fog));
        // and a simple state's method (the hash) the same
        uint32_t zw = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_ZWRITEENABLE];
        ASSERT(zw < x->rs_simple_max);
        uint32_t sm[2] = {x->simple_encode[zw], 1u};
        sets = g_stub.rs_sets;
        call0(x, WL_D3D8_FN_D3DDevice_SetRenderState_Simple, 2, sm);
        call0(x, WL_D3D8_FN_D3DDevice_SetRenderState_Simple, 2, sm);
        ASSERT_EQ(sets + 1u, g_stub.rs_sets);
        ASSERT_EQ(1u, wl_xb_rd32(g_glob.rs + 4u * zw));
        // a method the table lacks sets nothing
        sm[0] = 0x00123456u;
        call0(x, WL_D3D8_FN_D3DDevice_SetRenderState_Simple, 2, sm);
        ASSERT_EQ(sets + 1u, g_stub.rs_sets);
        ASSERT_EQ(-1, wl_d3g_simple_state(0x00123456u));
        ASSERT_EQ((int)zw, wl_d3g_simple_state(x->simple_encode[zw]));
    }
    wl_d3g_disable();
    PASS();
}

TEST a_misaligned_stack_reads_its_arguments(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    const WlD3d8Xdk *x = enable(&test_xdk_3911);
    uint32_t zero[6] = {0};
    call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    uint32_t fog = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_FOGENABLE];
    uint32_t sp = g_stack_top - 4u * 16u + 2u; // (esp not on a word)
    wl_xb_wr32(sp, RET_ADDR);
    wl_xb_wr32(sp + 4u, fog);
    wl_xb_wr32(sp + 8u, 7u);
    g_esp = sp;
    wl_d3d8_guest_call(WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, gen);
    ASSERT_EQ(sp + 4u + 8u, g_esp);
    ASSERT_EQ(7u, g_stub.rs[WL_D3D8_RS_FOGENABLE]);
    wl_d3g_disable();
    PASS();
}

TEST sync_looks_below_the_complex_states_unless_switched_back(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    for (unsigned old = 0; old < 2u; old++) {
        if (old) {
            wl_d3d8_guest_sync_old();
        }
        const WlD3d8Xdk *x = enable(&test_xdk_3911);
        uint32_t zero[6] = {0};
        call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
        // the simple and deferred states, the first and the last, are looked at either way
        uint32_t lo = 0, hi = x->rs_deferred_max - 1u;
        uint32_t names[2] = {lo, hi};
        for (unsigned k = 0; k < 2u; k++) {
            if (x->rs[names[k]] >= WL_D3D8_RS_COUNT) {
                continue;
            }
            wl_xb_wr32(g_glob.rs + 4u * names[k], 0x77u + k);
            uint32_t d[3] = {5, 0, 3};
            call0(x, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
            ASSERT_EQ(0x77u + k, g_stub.rs[x->rs[names[k]]]);
        }
        // a simple state written inline (D3D8.h's inline SetRenderState does, after the method): looked at either way
        uint32_t zf = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_ZFUNC];
        ASSERT(zf < x->rs_simple_max);
        wl_xb_wr32(g_glob.rs + 4u * zf, 0x205u);
        uint32_t d[3] = {5, 0, 3};
        call0(x, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
        ASSERT_EQ(0x205u, g_stub.rs[WL_D3D8_RS_ZFUNC]);
        // a complex state (it has a function of its own): looked at only with the switch
        wl_xb_wr32(g_glob.rs + 4u * (x->rs_count - 1u), 0x1u);
        call0(x, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
        int lastrs = x->rs[x->rs_count - 1u] < WL_D3D8_RS_COUNT ? (int)x->rs[x->rs_count - 1u] : -1;
        if (lastrs >= 0) {
            ASSERT_EQ(old ? 0x1u : 0u, g_stub.rs[lastrs]);
        }
        // the last texture-stage word of a stage
        uint32_t last = (uint32_t)g_d3g.tss_ver[WL_D3D8_TSS_ALPHAKILL];
        ASSERT(last < x->tss_deferred_max);
        wl_xb_wr32(g_glob.tss + 4u * (3u * x->tss_count + last), 5u);
        call0(x, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
        ASSERT_EQ(5u, g_stub.tss[3][WL_D3D8_TSS_ALPHAKILL]);
    }
    wl_d3g_disable();
    PASS();
}

// ---- Resources ----------------------------------------------------------------------------------------------------

TEST resource_headers_as_the_xbox_lays_them_out(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    for (unsigned v = 0; v < 3u; v++) {
        const WlD3d8Xdk *x = enable(k_versions[v]);
        uint32_t zero[6] = {0};
        call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
        uint32_t pp = scratch(4);
        // a swizzled DXT1 256 x 128, all levels
        uint32_t ct[7] = {256, 128, 0, 0, 0x0C, 0, pp};
        ASSERT_EQ(0u, call0(x, WL_D3D8_FN_D3DDevice_CreateTexture, 7, ct));
        uint32_t t = wl_xb_rd32(pp);
        ASSERT(t != 0);
        ASSERT_EQ(0x01040001u, wl_xb_rd32(t)); // D3DCREATED | TEXTURE | one reference
        uint32_t data = wl_xb_rd32(t + 4u);
        ASSERT(data < 0x04000000u && (data & 0xFFFu) == 0); // physical, page aligned
        ASSERT_EQ(0u, wl_xb_rd32(t + 8u));
        ASSERT_EQ(0x01u | 0x08u | (2u << 4) | (0x0Cu << 8) | (9u << 16) | (8u << 20) | (7u << 24), wl_xb_rd32(t + 12u));
        ASSERT_EQ(0u, wl_xb_rd32(t + 16u));
        // a linear 100 x 50 LIN_A8R8G8B8: Size holds the shape, the pitch rounded to 64
        uint32_t cl[7] = {100, 50, 1, 0, 0x12, 0, pp};
        call0(x, WL_D3D8_FN_D3DDevice_CreateTexture, 7, cl);
        uint32_t lt = wl_xb_rd32(pp);
        ASSERT_EQ(0x01u | 0x08u | (2u << 4) | (0x12u << 8) | (1u << 16), wl_xb_rd32(lt + 12u));
        ASSERT_EQ(99u | (49u << 12) | ((448u / 64u - 1u) << 24), wl_xb_rd32(lt + 16u));
        // LockRect of level 1 of the DXT1: past level 0's 256 x 128 / 2 bytes, pitch 64 blocks x 8
        uint32_t lr = scratch(8);
        uint32_t lk[5] = {t, 1, lr, 0, 0};
        call0(x, WL_D3D8_FN_D3DTexture_LockRect, 5, lk);
        ASSERT_EQ(256u, wl_xb_rd32(lr));
        ASSERT_EQ((data | WL_XB_WINDOW) + 16384u, wl_xb_rd32(lr + 4u));
        ASSERT_EQ((data | WL_XB_WINDOW) + 16384u, g_stub.invalidated_va);
        // GetLevelDesc(level 2): D3DSURFACE_DESC
        uint32_t desc = scratch(28);
        uint32_t gd[3] = {t, 2, desc};
        call0(x, WL_D3D8_FN_D3DTexture_GetLevelDesc, 3, gd);
        ASSERT_EQ(0x0Cu, wl_xb_rd32(desc));
        ASSERT_EQ(1u, wl_xb_rd32(desc + 4u));
        ASSERT_EQ(64u * 32u / 2u, wl_xb_rd32(desc + 12u));
        ASSERT_EQ(64u, wl_xb_rd32(desc + 20u));
        ASSERT_EQ(32u, wl_xb_rd32(desc + 24u));
        // a level's surface: its own header, Data into the texture's, Parent, a reference on the texture
        uint32_t s;
        if (x->build == 3911) {
            uint32_t gs[3] = {t, 1, pp};
            call0(x, WL_D3D8_FN_D3DTexture_GetSurfaceLevel, 3, gs);
            s = wl_xb_rd32(pp);
        } else {
            uint32_t gs[2] = {t, 1};
            s = call0(x, WL_D3D8_FN_D3DTexture_GetSurfaceLevel2, 2, gs);
        }
        ASSERT_EQ(0x00050001u, wl_xb_rd32(s));
        ASSERT_EQ(data + 16384u, wl_xb_rd32(s + 4u));
        ASSERT_EQ(0x01u | 0x08u | (2u << 4) | (0x0Cu << 8) | (1u << 16) | (7u << 20) | (6u << 24), wl_xb_rd32(s + 12u));
        ASSERT_EQ(t, wl_xb_rd32(s + 20u));
        ASSERT_EQ(2u, wl_xb_rd32(t) & 0xFFFFu);
        // SetRenderTarget sets the viewport to the whole target (level 1: 128 x 64), as D3D's does
        g_stub.viewport = (WlD3d8Viewport){10, 10, 50, 50, 0.0f, 0.5f};
        uint32_t rt0 = g_d3g.render_target_va, z0 = g_d3g.z_va;
        uint32_t srt[2] = {s, 0};
        call0(x, WL_D3D8_FN_D3DDevice_SetRenderTarget, 2, srt);
        ASSERT_EQ(0u, g_stub.viewport.x);
        ASSERT_EQ(128u, g_stub.viewport.width);
        ASSERT_EQ(64u, g_stub.viewport.height);
        ASSERT(g_stub.viewport.max_z == 1.0f);
        g_d3g.render_target_va = rt0; // (as it was: the surface goes below)
        g_d3g.z_va = z0;
        uint32_t rel[1] = {s};
        ASSERT_EQ(0u, call0(x, WL_D3D8_FN_D3DResource_Release, 1, rel));
        ASSERT_EQ(1u, wl_xb_rd32(t) & 0xFFFFu);
        // level 0's surface D3D's code in the title made (CreateSurfaceOfTexture: its own header,
        // D3DCREATED, no OWNSMEMORY, Data the texture's own): its last Release drops the texture's reference once and
        // frees neither the texture's data nor the header (the title's XMemAlloc's)
        uint32_t ts = scratch(24);
        wl_xb_wr32(ts, 0x01050001u);
        wl_xb_wr32(ts + 4u, data);
        wl_xb_wr32(ts + 12u, wl_xb_rd32(s + 12u));
        wl_xb_wr32(ts + 20u, t);
        wl_xb_wr32(t, wl_xb_rd32(t) + 1u);
        uint32_t trel[1] = {ts};
        ASSERT_EQ(0u, call0(x, WL_D3D8_FN_D3DResource_Release, 1, trel));
        ASSERT_EQ(1u, wl_xb_rd32(t) & 0xFFFFu);
        ASSERT(wl_xb_phys_size(data) != 0u);
        ASSERT_EQ(0u, wl_xb_rd32(ts) & 0xFFFFu);
        // a volume's GetDesc through D3DSurface_GetDesc (one address serves both in Halo): D3DVOLUME_DESC
        uint32_t cvt[8] = {8, 8, 4, 1, 0, 0x06, 0, pp};
        call0(x, WL_D3D8_FN_D3DDevice_CreateVolumeTexture, 8, cvt);
        uint32_t vdesc = scratch(28), gdv[2] = {wl_xb_rd32(pp), vdesc};
        call0(x, WL_D3D8_FN_D3DSurface_GetDesc, 2, gdv);
        ASSERT_EQ(2u, wl_xb_rd32(vdesc + 4u)); // D3DRTYPE_VOLUME
        ASSERT_EQ(8u * 8u * 4u * 4u, wl_xb_rd32(vdesc + 12u));
        ASSERT_EQ(4u, wl_xb_rd32(vdesc + 24u));
        uint32_t ty[1] = {t};
        ASSERT_EQ(3u, call0(x, WL_D3D8_FN_D3DResource_GetType, 1, ty)); // D3DRTYPE_TEXTURE
        ASSERT_EQ(9u, call0(x, WL_D3D8_FN_D3DBaseTexture_GetLevelCount, 1, ty));
        // a vertex buffer, an index buffer (its Data virtual), a palette of 128
        uint32_t vb, ib, pal;
        if (x->build == 3911) {
            uint32_t cv[5] = {256, 0, 0, 0, pp};
            call0(x, WL_D3D8_FN_D3DDevice_CreateVertexBuffer, 5, cv);
            vb = wl_xb_rd32(pp);
            uint32_t ci[5] = {64, 0, 0, 0, pp};
            call0(x, WL_D3D8_FN_D3DDevice_CreateIndexBuffer, 5, ci);
            ib = wl_xb_rd32(pp);
            uint32_t cp[2] = {1, pp};
            call0(x, WL_D3D8_FN_D3DDevice_CreatePalette, 2, cp);
            pal = wl_xb_rd32(pp);
        } else {
            uint32_t cv[1] = {256}, ci[1] = {64}, cp[1] = {1};
            vb = call0(x, WL_D3D8_FN_D3DDevice_CreateVertexBuffer2, 1, cv);
            ib = call0(x, WL_D3D8_FN_D3DDevice_CreateIndexBuffer2, 1, ci);
            pal = call0(x, WL_D3D8_FN_D3DDevice_CreatePalette2, 1, cp);
        }
        ASSERT_EQ(0x01000001u, wl_xb_rd32(vb));
        ASSERT(wl_xb_rd32(vb + 4u) < 0x04000000u);
        ASSERT_EQ(0x01010001u, wl_xb_rd32(ib));
        ASSERT(wl_xb_rd32(ib + 4u) >= WL_XB_WINDOW);
        ASSERT_EQ(0x41030001u, wl_xb_rd32(pal));
        // VertexBuffer_Lock: the data's virtual address plus the offset
        uint32_t lk2[5] = {vb, 16, 0, pp, 0};
        call0(x, WL_D3D8_FN_D3DVertexBuffer_Lock, 5, lk2);
        ASSERT_EQ((wl_xb_rd32(vb + 4u) | WL_XB_WINDOW) + 16u, wl_xb_rd32(pp));
        // SetIndices writes D3D__IndexData (inline DrawIndexedPrimitive reads it)
        uint32_t si[2] = {ib, 7};
        call0(x, WL_D3D8_FN_D3DDevice_SetIndices, 2, si);
        ASSERT_EQ(wl_xb_rd32(ib + 4u), wl_xb_rd32(g_glob.index_data));
        ASSERT_EQ(7u, g_stub.base_vertex);
        // Register: Data from the base, masked to physical memory
        uint32_t h = scratch(20);
        wl_xb_wr32(h, 0x00040001u);
        wl_xb_wr32(h + 4u, 0x100u);
        wl_xb_wr32(h + 12u, 0x00010000u | (0x06u << 8) | (2u << 4) | (3u << 20) | (3u << 24));
        uint32_t rg[2] = {h, 0x80123000u};
        call0(x, WL_D3D8_FN_D3DResource_Register, 2, rg);
        ASSERT_EQ(0x00123100u, wl_xb_rd32(h + 4u));
        // SetTexture with a P8 texture and a palette: the device's image
        wl_xb_wr32(h + 12u, (wl_xb_rd32(h + 12u) & ~0xFF00u) | (0x0Bu << 8));
        uint32_t sp[2] = {1, pal}, st[2] = {1, h};
        call0(x, WL_D3D8_FN_D3DDevice_SetPalette, 2, sp);
        call0(x, WL_D3D8_FN_D3DDevice_SetTexture, 2, st);
        ASSERT_EQ(h, g_stub.tex[1].key);
        ASSERT_EQ(0x80123100u, g_stub.tex[1].data_va);
        ASSERT_EQ(128u, g_stub.tex[1].palette_size);
        ASSERT_EQ(wl_xb_rd32(pal + 4u) | WL_XB_WINDOW, g_stub.tex[1].palette_va);
        // the last Release of a texture D3D made frees it and unbinds it
        uint32_t st0[2] = {0, t};
        call0(x, WL_D3D8_FN_D3DDevice_SetTexture, 2, st0);
        uint32_t forgotten = g_stub.forgotten;
        ASSERT_EQ(0u, call0(x, WL_D3D8_FN_D3DResource_Release, 1, ty));
        ASSERT_EQ(0u, g_stub.tex[0].key);
        ASSERT_EQ(forgotten + 1u, g_stub.forgotten);
        ASSERT_EQ(0u, wl_xb_phys_size(data));
    }
    wl_d3g_disable();
    PASS();
}

// CopyRects copies a rectangle of one linear surface into another at its point, and the whole of a
// swizzled one; a copy of a surface onto itself (the front buffer into the back one here) changes nothing.
TEST copy_rects_copies_between_surfaces_in_memory(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    for (unsigned v = 0; v < 3u; v++) {
        const WlD3d8Xdk *x = enable(k_versions[v]);
        uint32_t zero[6] = {0};
        call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
        uint32_t pp = scratch(4);
        uint32_t cl[7] = {16, 8, 1, 0, 0x12, 0, pp}; // LIN_A8R8G8B8 16 x 8: pitch 64
        call0(x, WL_D3D8_FN_D3DDevice_CreateTexture, 7, cl);
        uint32_t a = wl_xb_rd32(pp);
        call0(x, WL_D3D8_FN_D3DDevice_CreateTexture, 7, cl);
        uint32_t b = wl_xb_rd32(pp);
        uint32_t ad = wl_xb_rd32(a + 4u) | WL_XB_WINDOW, bd = wl_xb_rd32(b + 4u) | WL_XB_WINDOW;
        for (uint32_t i = 0; i < 16u * 8u; i++) {
            wl_xb_wr32(ad + 4u * i, 0x1000u + i);
            wl_xb_wr32(bd + 4u * i, 0);
        }
        uint32_t rect = scratch(16), point = scratch(8);
        wl_xb_wr32(rect, 2);       // left
        wl_xb_wr32(rect + 4u, 1);  // top
        wl_xb_wr32(rect + 8u, 5);  // right
        wl_xb_wr32(rect + 12u, 3); // bottom
        wl_xb_wr32(point, 10);
        wl_xb_wr32(point + 4u, 6);
        uint32_t cr[5] = {a, rect, 1, b, point};
        ASSERT_EQ(0u, call0(x, WL_D3D8_FN_D3DDevice_CopyRects, 5, cr));
        ASSERT_EQ(0x1000u + 1u * 16u + 2u, wl_xb_rd32(bd + 4u * (6u * 16u + 10u)));
        ASSERT_EQ(0x1000u + 2u * 16u + 4u, wl_xb_rd32(bd + 4u * (7u * 16u + 12u)));
        ASSERT_EQ(0u, wl_xb_rd32(bd + 4u * (6u * 16u + 13u))); // (right of the rectangle)
        ASSERT_EQ(0u, wl_xb_rd32(bd + 4u * (5u * 16u + 10u))); // (above it)
        wl_xb_wr32(point, 14); // (past the destination's right edge: refused)
        ASSERT_EQ(0x8876086Cu, call0(x, WL_D3D8_FN_D3DDevice_CopyRects, 5, cr));
        uint32_t whole[5] = {a, 0, 0, b, 0};
        ASSERT_EQ(0u, call0(x, WL_D3D8_FN_D3DDevice_CopyRects, 5, whole));
        ASSERT_EQ(0x1000u + 16u * 8u - 1u, wl_xb_rd32(bd + 4u * (16u * 8u - 1u)));
        uint32_t self[5] = {a, 0, 0, a, 0};
        ASSERT_EQ(0u, call0(x, WL_D3D8_FN_D3DDevice_CopyRects, 5, self));
        ASSERT_EQ(0x1000u, wl_xb_rd32(ad));
    }
    wl_d3g_disable();
    PASS();
}

// ---- Shaders, the device object, callbacks ----------------------------------------------------------------------

TEST vertex_and_pixel_shaders(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    for (unsigned v = 0; v < 3u; v++) {
        const WlD3d8Xdk *x = enable(k_versions[v]);
        uint32_t zero[6] = {0};
        call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
        uint32_t decl = scratch(16), func = scratch(4u + 32u), ph = scratch(4);
        wl_xb_wr32(decl, 0x20000000u);     // D3DVSD_STREAM(0)
        wl_xb_wr32(decl + 4u, 0x40020000u); // a register
        wl_xb_wr32(decl + 8u, 0xFFFFFFFFu); // D3DVSD_END
        wl_xb_wr32(func, (2u << 16) | 0x2078u); // two instructions
        uint32_t cv[4] = {decl, func, ph, 0};
        call0(x, WL_D3D8_FN_D3DDevice_CreateVertexShader, 4, cv);
        uint32_t h = wl_xb_rd32(ph);
        ASSERT_EQ(1u, h & 1u);
        ASSERT_EQ(1u, g_stub.vs_made);
        uint32_t sv[1] = {h};
        call0(x, WL_D3D8_FN_D3DDevice_SetVertexShader, 1, sv);
        ASSERT(g_stub.vs != NULL);
        ASSERT_EQ(3u, ((const uint32_t *)g_stub.vs)[0]); // the stub's: declaration words
        ASSERT_EQ(9u, ((const uint32_t *)g_stub.vs)[1]); // header + 4 x 2
        uint32_t fvf[1] = {0x142u};
        call0(x, WL_D3D8_FN_D3DDevice_SetVertexShader, 1, fvf);
        ASSERT_EQ(NULL, g_stub.vs);
        ASSERT_EQ(0x142u, g_stub.fvf);
        // a program loaded alone, selected with the shader's declaration: a pair the device makes once
        uint32_t lp[2] = {func, 40};
        call0(x, WL_D3D8_FN_D3DDevice_LoadVertexShaderProgram, 2, lp);
        uint32_t sel[2] = {h, 40};
        call0(x, WL_D3D8_FN_D3DDevice_SelectVertexShader, 2, sel);
        ASSERT_EQ(2u, g_stub.vs_made);
        call0(x, WL_D3D8_FN_D3DDevice_SelectVertexShader, 2, sel);
        ASSERT_EQ(2u, g_stub.vs_made);
        // a NULL handle keeps the declaration the shader before had, with the program at its address ("Handle can
        // be passed as NULL", XDK 3911 SelectVertexShader; the switch d3d8ffold: no shader, as before)
        uint32_t func3 = scratch(4u + 48u);
        wl_xb_wr32(func3, (3u << 16) | 0x2078u); // three instructions
        uint32_t lp3[2] = {func3, 80};
        call0(x, WL_D3D8_FN_D3DDevice_LoadVertexShaderProgram, 2, lp3);
        uint32_t sel0[2] = {0, 80};
        call0(x, WL_D3D8_FN_D3DDevice_SelectVertexShader, 2, sel0);
        ASSERT_EQ(3u, g_stub.vs_made);
        ASSERT(g_stub.vs != NULL);
        ASSERT_EQ(3u, ((const uint32_t *)g_stub.vs)[0]);  // the shader's declaration
        ASSERT_EQ(13u, ((const uint32_t *)g_stub.vs)[1]); // the program at 80: header + 4 x 3
        uint32_t sel040[2] = {0, 40};
        call0(x, WL_D3D8_FN_D3DDevice_SelectVertexShader, 2, sel040);
        ASSERT_EQ(3u, g_stub.vs_made); // (the pair made before)
        ASSERT_EQ(9u, ((const uint32_t *)g_stub.vs)[1]);
        uint32_t gv[1] = {scratch(4)};
        call0(x, WL_D3D8_FN_D3DDevice_GetVertexShader, 1, gv);
        ASSERT_EQ(h, wl_xb_rd32(gv[0])); // (the handle set before stays the current one)
        call0(x, WL_D3D8_FN_D3DDevice_SetVertexShader, 1, fvf);
        call0(x, WL_D3D8_FN_D3DDevice_SelectVertexShader, 2, sel0);
        ASSERT_EQ(NULL, g_stub.vs); // (after an FVF no declaration to keep)
        call0(x, WL_D3D8_FN_D3DDevice_DeleteVertexShader, 1, sv);
        ASSERT_EQ(0u, g_stub.vs_made); // the pair goes with it
        // pixel shaders: a handle's definition, and SetPixelShaderProgram's
        uint32_t def = scratch(240);
        for (uint32_t i = 0; i < 60u; i++) {
            wl_xb_wr32(def + 4u * i, 0x100u + i);
        }
        uint32_t cp[2] = {def, ph};
        call0(x, WL_D3D8_FN_D3DDevice_CreatePixelShader, 2, cp);
        uint32_t sp[1] = {wl_xb_rd32(ph)};
        call0(x, WL_D3D8_FN_D3DDevice_SetPixelShader, 1, sp);
        ASSERT_EQ(60u, g_stub.ps_words);
        ASSERT_EQ(0x100u + 59u, g_stub.ps_def[59]);
        wl_xb_wr32(def, 0x777u);
        uint32_t spp[1] = {def};
        call0(x, WL_D3D8_FN_D3DDevice_SetPixelShaderProgram, 1, spp);
        ASSERT_EQ(0x777u, g_stub.ps_def[0]);
        uint32_t none[1] = {0};
        call0(x, WL_D3D8_FN_D3DDevice_SetPixelShader, 1, none);
        ASSERT_EQ(0u, g_stub.ps_words);
    }
    wl_d3g_disable();
    PASS();
}

static uint32_t g_cb_calls, g_cb_arg, g_cb_esp;
// a call the callback makes itself (nest_fn != 0): SetRenderStateNotInline(nest_rs, nest_value) on its own stack
static struct {
    WlD3d8Fn fn;
    uint32_t rs, value, busy, esp_ok, kept;
} g_nest;
static void vblank_cb(void) { // a guest function: cdecl (pData) at esp + 4
    g_cb_calls++;
    g_cb_esp = g_esp;
    g_cb_arg = wl_xb_rd32(g_esp + 4u);
    if (g_nest.fn != 0) {
        const uint32_t *argv = g_d3g.argv;
        uint8_t conv = g_d3g.cur_conv;
        uint32_t esp = g_esp, sp = g_esp - 64u;
        g_nest.busy = g_d3g.busy;
        wl_xb_wr32(sp, RET_ADDR);
        wl_xb_wr32(sp + 4u, g_nest.rs);
        wl_xb_wr32(sp + 8u, g_nest.value);
        g_esp = sp;
        wl_d3d8_guest_call(g_nest.fn, gen);
        g_nest.esp_ok = g_esp == sp + 4u + 8u;
        g_nest.kept = g_d3g.argv == argv && g_d3g.cur_conv == conv && g_d3g.busy == g_nest.busy;
        g_esp = esp;
    }
    g_esp += 4u; // its ret
}
#define CB_VA 0x00C0FFE0u
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) {
    return xbox_va == CB_VA ? vblank_cb : NULL;
}

TEST present_runs_the_vblank_callback(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    const WlD3d8Xdk *x = enable(&test_xdk_5849);
    uint32_t pp = scratch(64), out = scratch(4);
    wl_xb_wr32(pp, 720);
    wl_xb_wr32(pp + 4u, 480);
    wl_xb_wr32(pp + 32u, 1);  // EnableAutoDepthStencil
    wl_xb_wr32(pp + 40u, 0x10u); // widescreen
    uint32_t cd[6] = {0, 1, 0, 0, pp, out};
    ASSERT_EQ(0u, call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, cd));
    ASSERT_EQ(720u, g_stub.cfg.width);
    ASSERT_EQ(1, g_stub.cfg.widescreen);
    ASSERT_EQ(0x2Au, g_stub.cfg.depth_format);
    ASSERT_EQ(wl_xb_rd32(out), wl_xb_rd32(g_glob.device));
    uint32_t bb[1] = {0};
    uint32_t back = call0(x, WL_D3D8_FN_D3DDevice_GetBackBuffer2, 1, bb);
    ASSERT(back != 0);
    ASSERT_EQ((0x1Eu << 8), wl_xb_rd32(back + 12u) & 0xFF00u); // linear X8R8G8B8
    ASSERT_EQ(719u, wl_xb_rd32(back + 16u) & 0xFFFu);
    uint32_t cb[1] = {CB_VA};
    call0(x, WL_D3D8_FN_D3DDevice_SetVerticalBlankCallback, 1, cb);
    g_cb_calls = 0;
    uint32_t sw[1] = {0};
    uint32_t esp_before = g_stack_top - 64u;
    call0(x, WL_D3D8_FN_D3DDevice_Swap, 1, sw);
    ASSERT_EQ(esp_before + 8u, g_esp); // the callback ran on the guest stack and left it as it was
    ASSERT_EQ(1u, g_cb_calls);
    ASSERT_EQ(1u, wl_xb_rd32(g_cb_arg + 4u)); // D3DVBLANKDATA.Swap
    ASSERT_EQ(1u, wl_xb_rd32(g_cb_arg + 8u)); // D3DVBLANK_SWAPDONE
    wl_d3g_disable();
    PASS();
}

// The runtime's vertical blank comes at a safe point, which may be in the middle of a translated function that keeps
// esp in a local: the words below the thread's g_esp are that function's pushes and locals. The callbacks run on the
// interrupt work's stack and leave them alone (they ran at g_esp before: Halo's USB done queue and locals clobbered).
TEST live_vblank_leaves_the_interrupted_stack_alone(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    const WlD3d8Xdk *x = enable(&test_xdk_5849);
    uint32_t pp = scratch(64), out = scratch(4);
    wl_xb_wr32(pp, 640);
    wl_xb_wr32(pp + 4u, 480);
    uint32_t cd[6] = {0, 1, 0, 0, pp, out};
    ASSERT_EQ(0u, call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, cd));
    uint32_t cb[1] = {CB_VA};
    call0(x, WL_D3D8_FN_D3DDevice_SetVerticalBlankCallback, 1, cb);
    uint32_t work = scratch(0x1000u) + 0x1000u; // the interrupt work's stack
    g_d3g.vblank_live = 1;
    g_d3g.vblank_esp = work;
    // the interrupted function's frame: 64 words below a g_esp it has not stored back since its pushes
    uint32_t esp = g_stack_top - 256u;
    for (uint32_t i = 1; i <= 64u; i++) {
        wl_xb_wr32(esp - 4u * i, 0xA5A50000u + i);
    }
    g_esp = esp;
    g_eax = 0x1234u;
    g_cb_calls = 0;
    wl_d3g_dev_vblank_run();
    ASSERT_EQ(1u, g_cb_calls);
    ASSERT(g_cb_esp < work && g_cb_esp >= work - 64u); // on the work's stack
    for (uint32_t i = 1; i <= 64u; i++) {
        ASSERT_EQ(0xA5A50000u + i, wl_xb_rd32(esp - 4u * i));
    }
    ASSERT_EQ(esp, g_esp); // every register as it was
    ASSERT_EQ(0x1234u, g_eax);
    ASSERT_EQ(0u, wl_xb_rd32(g_cb_arg + 8u)); // D3DVBLANKDATA.Flags: no swap
    wl_d3g_disable();
    PASS();
}

// A call made inside another (a callback the native function ran calls back in) takes the full path: it keeps the
// outer call's arguments and puts them back, and the outer one's pops and result are as ever; the same with the
// switch d3d8glue2old (every call by the full path).
TEST a_call_inside_a_call_keeps_the_outer_ones_arguments(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    for (unsigned old = 0; old < 2u; old++) {
        if (old) {
            wl_d3d8_guest_glue2_old();
        }
        const WlD3d8Xdk *x = enable(&test_xdk_3911);
        WlD3d8Fn outer = func_of(x, WL_D3D8_FN_D3DDevice_Swap) != NULL ? WL_D3D8_FN_D3DDevice_Swap : WL_D3D8_FN_D3DDevice_Present;
        ASSERT(func_of(x, outer) != NULL && func_of(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline) != NULL);
        uint32_t zero[6] = {0};
        call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
        ASSERT_EQ(0u, g_d3g.busy);
        uint32_t cb[1] = {CB_VA};
        call0(x, WL_D3D8_FN_D3DDevice_SetVerticalBlankCallback, 1, cb);
        g_nest.fn = WL_D3D8_FN_D3DDevice_SetRenderStateNotInline;
        g_nest.rs = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_FOGENABLE];
        g_nest.value = 5u + old;
        g_nest.busy = g_nest.esp_ok = g_nest.kept = 0;
        g_cb_calls = 0;
        uint32_t popped, sw[4] = {0};
        call(x, outer, outer == WL_D3D8_FN_D3DDevice_Swap ? 1u : 4u, sw, &popped);
        g_nest.fn = 0;
        ASSERT_EQ(1u, g_cb_calls);
        ASSERT_EQ(1u, g_nest.busy); // (the outer call running)
        ASSERT(g_nest.esp_ok);
        ASSERT(g_nest.kept);
        ASSERT_EQ(5u + old, g_stub.rs[WL_D3D8_RS_FOGENABLE]);
        ASSERT_EQ(expected_pop(func_of(x, outer)), popped);
        ASSERT_EQ(0u, g_d3g.busy);
        wl_d3g_disable();
    }
    PASS();
}

// ---- glue3: the state functions' quick paths, the arrays trusted --------------------------------------

// A copy of a version's table whose functions and render-state names the test changes (a convention, a shared name)
static WlD3d8XdkFunc g_mod_funcs[512];
static uint16_t g_mod_rs[256];
static WlD3d8Xdk g_mod;
static const WlD3d8Xdk *modified(const WlD3d8Xdk *x) {
    g_mod = *x;
    memcpy(g_mod_funcs, x->funcs, sizeof g_mod_funcs[0] * x->func_count);
    memcpy(g_mod_rs, x->rs, sizeof g_mod_rs[0] * x->rs_count);
    g_mod.funcs = g_mod_funcs;
    g_mod.rs = g_mod_rs;
    return &g_mod;
}
static void set_conv(WlD3d8Fn fn, uint8_t conv) {
    for (uint32_t i = 0; i < g_mod.func_count; i++) {
        if (g_mod_funcs[i].fn == fn) {
            g_mod_funcs[i].conv = conv;
        }
    }
}

// Sets fn's state to v twice (args: the call's, v last): the first call reaches the device once, the second not at all;
// eax 0 and the bytes popped each time. *sets: the device's count to look at.
static int set_twice(const WlD3d8Xdk *x, WlD3d8Fn fn, unsigned n, uint32_t *args, const uint32_t *sets) {
    uint32_t popped, before = *sets;
    if (call(x, fn, n, args, &popped) != 0 || popped != expected_pop(func_of(x, fn)) || *sets != before + 1u) {
        return 0;
    }
    if (call(x, fn, n, args, &popped) != 0 || popped != expected_pop(func_of(x, fn)) || *sets != before + 1u) {
        return 0;
    }
    return 1;
}

// A state call that sets the value the device, the shadow and the array hold returns before the device is called; one
// that sets another value, or the shadow's over another the title wrote into the array, runs as before (the array its
// value again); where two numbers of the version share a name every call reaches the device. Each convention: the
// tables' (Simple, Deferred and SetTextureState_Deferred fastcall; NotInline, the complex ones stdcall) and the other
// (Simple stdcall, CullMode fastcall).
TEST state_calls_that_change_nothing_return_at_once(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    for (unsigned v = 0; v < 4u; v++) {
        const WlD3d8Xdk *x = k_versions[v < 3u ? v : 0];
        if (v == 3u) { // (the other conventions)
            x = modified(&test_xdk_3911);
            set_conv(WL_D3D8_FN_D3DDevice_SetRenderState_Simple, WL_D3D8_STDCALL);
            set_conv(WL_D3D8_FN_D3DDevice_SetRenderState_CullMode, WL_D3D8_FASTCALL);
        }
        enable(x);
        uint32_t zero[6] = {0};
        call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
        // SetRenderState_Simple
        uint32_t zw = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_ZWRITEENABLE];
        uint32_t sm[2] = {x->simple_encode[zw], 0x55u};
        ASSERT(set_twice(x, WL_D3D8_FN_D3DDevice_SetRenderState_Simple, 2, sm, &g_stub.rs_sets));
        ASSERT_EQ(0x55u, g_stub.rs[WL_D3D8_RS_ZWRITEENABLE]);
        ASSERT_EQ(0x55u, wl_xb_rd32(g_glob.rs + 4u * zw));
        // NotInline, and the title's own write of the array under the shadow's value: the call runs, the array its value
        uint32_t fog = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_FOGENABLE];
        uint32_t ni[2] = {fog, 0x66u};
        ASSERT(set_twice(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, ni, &g_stub.rs_sets));
        wl_xb_wr32(g_glob.rs + 4u * fog, 0x67u);
        uint32_t sets = g_stub.rs_sets;
        call0(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, ni);
        ASSERT_EQ(sets + 1u, g_stub.rs_sets);
        ASSERT_EQ(0x66u, wl_xb_rd32(g_glob.rs + 4u * fog));
        ASSERT_EQ(0x66u, g_stub.rs[WL_D3D8_RS_FOGENABLE]);
        // another value
        ni[1] = 0x68u;
        ASSERT(set_twice(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, ni, &g_stub.rs_sets));
        ASSERT_EQ(0x68u, g_stub.rs[WL_D3D8_RS_FOGENABLE]);
        if (func_of(x, WL_D3D8_FN_D3DDevice_SetRenderState_Deferred) != NULL) {
            uint32_t df[2] = {fog, 0x69u};
            ASSERT(set_twice(x, WL_D3D8_FN_D3DDevice_SetRenderState_Deferred, 2, df, &g_stub.rs_sets));
            ASSERT_EQ(0x69u, wl_xb_rd32(g_glob.rs + 4u * fog));
        }
        // a texture-stage state by number: NotInline (stdcall), and SetTextureState_Deferred (3911's fastcall)
        uint32_t op = (uint32_t)g_d3g.tss_ver[WL_D3D8_TSS_COLOROP];
        uint32_t t[3] = {2u, op, 5u};
        ASSERT(set_twice(x, WL_D3D8_FN_D3DDevice_SetTextureStageStateNotInline, 3, t, &g_stub.tss_sets));
        ASSERT_EQ(5u, g_stub.tss[2][WL_D3D8_TSS_COLOROP]);
        ASSERT_EQ(5u, wl_xb_rd32(g_glob.tss + 4u * (2u * x->tss_count + op)));
        if (func_of(x, WL_D3D8_FN_D3DDevice_SetTextureState_Deferred) != NULL) {
            uint32_t td[3] = {3u, op, 6u};
            ASSERT(set_twice(x, WL_D3D8_FN_D3DDevice_SetTextureState_Deferred, 3, td, &g_stub.tss_sets));
            ASSERT_EQ(6u, g_stub.tss[3][WL_D3D8_TSS_COLOROP]);
            wl_xb_wr32(g_glob.tss + 4u * (3u * x->tss_count + op), 7u);
            uint32_t ts = g_stub.tss_sets;
            call0(x, WL_D3D8_FN_D3DDevice_SetTextureState_Deferred, 3, td);
            ASSERT_EQ(ts + 1u, g_stub.tss_sets);
            ASSERT_EQ(6u, wl_xb_rd32(g_glob.tss + 4u * (3u * x->tss_count + op)));
        }
        uint32_t bad[3] = {4u, op, 6u}; // (a stage out of range: nothing, as before)
        uint32_t ts = g_stub.tss_sets;
        call0(x, WL_D3D8_FN_D3DDevice_SetTextureStageStateNotInline, 3, bad);
        ASSERT_EQ(ts, g_stub.tss_sets);
        // a complex state's own function
        uint32_t cull[1] = {0x902u};
        ASSERT(set_twice(x, WL_D3D8_FN_D3DDevice_SetRenderState_CullMode, 1, cull, &g_stub.rs_sets));
        ASSERT_EQ(0x902u, g_stub.rs[WL_D3D8_RS_CULLMODE]);
        // nothing differs at the next draw
        sets = g_stub.rs_sets;
        ts = g_stub.tss_sets;
        uint32_t d[3] = {5, 0, 3};
        call0(x, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
        ASSERT_EQ(sets, g_stub.rs_sets);
        ASSERT_EQ(ts, g_stub.tss_sets);
    }
    // two numbers of one name: the device's value may be the other number's, so every call reaches it
    const WlD3d8Xdk *x = modified(&test_xdk_3911);
    enable(x);
    uint32_t fog = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_FOGENABLE];
    uint32_t other = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_FOGTABLEMODE];
    g_mod_rs[other] = WL_D3D8_RS_FOGENABLE;
    enable(x);
    ASSERT(g_d3g.rs_of[fog] & D3G_SHARED);
    uint32_t zero[6] = {0};
    call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    uint32_t ni[2] = {fog, 1u}, sets = g_stub.rs_sets;
    call0(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, ni);
    call0(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, ni);
    ASSERT_EQ(sets + 2u, g_stub.rs_sets);
    wl_d3g_disable();
    PASS();
}

static void present(const WlD3d8Xdk *x, unsigned n) {
    uint32_t pr[4] = {0};
    WlD3d8Fn fn = func_of(x, WL_D3D8_FN_D3DDevice_Swap) != NULL ? WL_D3D8_FN_D3DDevice_Swap : WL_D3D8_FN_D3DDevice_Present;
    for (unsigned i = 0; i < n; i++) {
        call0(x, fn, fn == WL_D3D8_FN_D3DDevice_Swap ? 1 : 4, pr);
    }
}

// 3911's inlines call a function for every state: after D3G_SYNC_LEARN presents with no word the title wrote into the
// arrays itself, they are compared before clears and presents only; one found there brings the compare before every
// draw back. A word found while learning: before every draw for good. 4627 and 5849 write their deferred states into
// the arrays: before every draw always.
TEST arrays_trusted_after_presents_with_no_inline_write(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    const WlD3d8Xdk *x = enable(&test_xdk_3911);
    uint32_t zero[6] = {0};
    call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    uint32_t fog = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_FOGENABLE];
    uint32_t d[3] = {5, 0, 3};
    present(x, D3G_SYNC_LEARN - 1u);
    ASSERT_EQ(1u, g_d3g.sync_draws);
    // the state calls write the arrays and the shadows alike: nothing the title wrote itself
    uint32_t ni[2] = {fog, 1u};
    call0(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, ni);
    call0(x, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
    present(x, 1u);
    ASSERT_EQ(0u, g_d3g.sync_draws);
    // trusted: the title's own write is not seen at a draw, but at the next clear (or present), and from then on at draws
    wl_xb_wr32(g_glob.rs + 4u * fog, 0u);
    call0(x, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
    ASSERT_EQ(1u, g_stub.rs[WL_D3D8_RS_FOGENABLE]);
    uint32_t c[6] = {0, 0, 1, 0, 0, 0};
    call0(x, WL_D3D8_FN_D3DDevice_Clear, 6, c);
    ASSERT_EQ(0u, g_stub.rs[WL_D3D8_RS_FOGENABLE]);
    ASSERT_EQ(1u, g_d3g.sync_draws);
    wl_xb_wr32(g_glob.rs + 4u * fog, 1u);
    call0(x, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
    ASSERT_EQ(1u, g_stub.rs[WL_D3D8_RS_FOGENABLE]);
    present(x, D3G_SYNC_LEARN + 1u);
    ASSERT_EQ(1u, g_d3g.sync_draws);
    // a word the title writes while learning: never trusted
    x = enable(&test_xdk_3911);
    call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    present(x, 10u);
    uint32_t addru = (uint32_t)g_d3g.tss_ver[WL_D3D8_TSS_ADDRESSU];
    wl_xb_wr32(g_glob.tss + 4u * (1u * x->tss_count + addru), 3u);
    call0(x, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
    ASSERT_EQ(3u, g_stub.tss[1][WL_D3D8_TSS_ADDRESSU]);
    present(x, D3G_SYNC_LEARN + 1u);
    ASSERT_EQ(1u, g_d3g.sync_draws);
    // the versions that write their deferred states into the arrays: never trusted
    for (unsigned v = 1; v < 3u; v++) {
        x = enable(k_versions[v]);
        call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
        present(x, D3G_SYNC_LEARN + 1u);
        ASSERT_EQ(1u, g_d3g.sync_draws);
        wl_xb_wr32(g_glob.rs + 4u * (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_FOGENABLE], 1u);
        call0(x, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
        ASSERT_EQ(1u, g_stub.rs[WL_D3D8_RS_FOGENABLE]);
    }
    wl_d3g_disable();
    PASS();
}

// tev2: while the arrays are trusted the quick tests read the shadow alone. Every kind of state call (each
// convention) that sets the value held returns before the device is called, one that sets another reaches it once,
// a stage out of range and a shared name as before; a word the title writes itself under the shadow's value is not
// seen by the call that sets the shadow's value (the device is not called) but by the next clear, which takes it,
// and from then on the calls compare the arrays again. d3d8tev2old: the call that sets the shadow's value over the
// title's word runs, as before. (The switch stays on: the tests after it run as before tev2.)
static int tev2_trusted_calls(const WlD3d8Xdk *x) {
    uint32_t zero[6] = {0};
    enable(x);
    call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    present(x, D3G_SYNC_LEARN + 1u);
    if (g_d3g.sync_draws != 0) {
        return 0;
    }
    uint32_t zw = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_ZWRITEENABLE];
    uint32_t sm[2] = {x->simple_encode[zw], 0x55u};
    uint32_t fog = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_FOGENABLE];
    uint32_t ni[2] = {fog, 0x66u};
    uint32_t op = (uint32_t)g_d3g.tss_ver[WL_D3D8_TSS_COLOROP];
    uint32_t t[3] = {2u, op, 5u}, td[3] = {3u, op, 6u}, bad[3] = {4u, op, 6u};
    uint32_t cull[1] = {0x902u};
    if (!set_twice(x, WL_D3D8_FN_D3DDevice_SetRenderState_Simple, 2, sm, &g_stub.rs_sets) ||
        !set_twice(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, ni, &g_stub.rs_sets) ||
        !set_twice(x, WL_D3D8_FN_D3DDevice_SetTextureStageStateNotInline, 3, t, &g_stub.tss_sets) ||
        !set_twice(x, WL_D3D8_FN_D3DDevice_SetRenderState_CullMode, 1, cull, &g_stub.rs_sets)) {
        return 0;
    }
    if (func_of(x, WL_D3D8_FN_D3DDevice_SetRenderState_Deferred) != NULL) {
        uint32_t df[2] = {fog, 0x69u};
        if (!set_twice(x, WL_D3D8_FN_D3DDevice_SetRenderState_Deferred, 2, df, &g_stub.rs_sets)) {
            return 0;
        }
        ni[1] = 0x69u;
    }
    if (func_of(x, WL_D3D8_FN_D3DDevice_SetTextureState_Deferred) != NULL &&
        !set_twice(x, WL_D3D8_FN_D3DDevice_SetTextureState_Deferred, 3, td, &g_stub.tss_sets)) {
        return 0;
    }
    uint32_t ts = g_stub.tss_sets;
    call0(x, WL_D3D8_FN_D3DDevice_SetTextureStageStateNotInline, 3, bad);
    if (ts != g_stub.tss_sets || g_stub.rs[WL_D3D8_RS_ZWRITEENABLE] != 0x55u || g_stub.tss[2][WL_D3D8_TSS_COLOROP] != 5u ||
        g_stub.rs[WL_D3D8_RS_CULLMODE] != 0x902u || wl_xb_rd32(g_glob.tss + 4u * (2u * x->tss_count + op)) != 5u) {
        return 0;
    }
    return g_d3g.sync_draws == 0;
}

TEST tev2_trusted_quick_tests_read_the_shadow(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    const WlD3d8Xdk *conv = modified(&test_xdk_3911); // (the other conventions: Simple stdcall, CullMode fastcall)
    set_conv(WL_D3D8_FN_D3DDevice_SetRenderState_Simple, WL_D3D8_STDCALL);
    set_conv(WL_D3D8_FN_D3DDevice_SetRenderState_CullMode, WL_D3D8_FASTCALL);
    ASSERT(tev2_trusted_calls(conv));
    for (unsigned old = 0; old < 2u; old++) {
        const WlD3d8Xdk *x = &test_xdk_3911;
        if (old) {
            wl_d3d8_guest_tev2_old();
        }
        ASSERT(tev2_trusted_calls(x));
        // the title's own word under the shadow's value, then a call of the shadow's value
        uint32_t fog = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_FOGENABLE];
        uint32_t ni[2] = {fog, 0x69u};
        wl_xb_wr32(g_glob.rs + 4u * fog, 0x67u);
        uint32_t sets = g_stub.rs_sets;
        call0(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, ni);
        ASSERT_EQ(sets + (old ? 1u : 0u), g_stub.rs_sets);
        ASSERT_EQ(old ? 0x69u : 0x67u, wl_xb_rd32(g_glob.rs + 4u * fog));
        uint32_t c[6] = {0, 0, 1, 0, 0, 0};
        call0(x, WL_D3D8_FN_D3DDevice_Clear, 6, c);
        ASSERT_EQ(old ? 0x69u : 0x67u, g_stub.rs[WL_D3D8_RS_FOGENABLE]); // (the clear's sync took the title's word)
        ASSERT_EQ(old ? 0u : 1u, g_d3g.sync_draws);
        if (!old) {
            // from then on the arrays compared again: the title's word under the call's value is seen by the call
            wl_xb_wr32(g_glob.rs + 4u * fog, 0x6Au);
            sets = g_stub.rs_sets;
            call0(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, ni);
            ASSERT_EQ(sets + 1u, g_stub.rs_sets);
            ASSERT_EQ(0x69u, wl_xb_rd32(g_glob.rs + 4u * fog));
        }
    }
    // two numbers of one name, trusted: every call reaches the device
    const WlD3d8Xdk *x = modified(&test_xdk_3911);
    uint32_t fog = 0, other = 0;
    enable(x);
    fog = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_FOGENABLE];
    other = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_FOGTABLEMODE];
    g_mod_rs[other] = WL_D3D8_RS_FOGENABLE;
    enable(x);
    uint32_t zero[6] = {0};
    call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    present(x, D3G_SYNC_LEARN + 1u);
    ASSERT_EQ(0u, g_d3g.sync_draws);
    uint32_t ni[2] = {fog, 1u}, sets = g_stub.rs_sets;
    call0(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, ni);
    call0(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, ni);
    ASSERT_EQ(sets + 2u, g_stub.rs_sets);
    wl_d3g_disable();
    PASS();
}

// The switch d3d8glue3old: the same device calls, arrays and results as the quick paths give, for a sequence of state
// calls (values that repeat), the title's own writes of the arrays, draws and presents (fewer than the learning's:
// the arrays compared before every draw either way); and d3d8glue4old too, before it. (Last: the switches stay on.)
#define G3_STEPS 3000u
typedef struct {
    uint32_t rs_sets, tss_sets, eax, popped, rs_word, tss_word, dev_rs, dev_tss;
} G3Step;
static G3Step g_g3[3][G3_STEPS];
static uint32_t g3_rand(uint32_t *s) {
    *s = *s * 1664525u + 1013904223u;
    return *s >> 8;
}
static void g3_run(unsigned v, int check, int *bad) {
    const WlD3d8Xdk *x = k_versions[v];
    static const WlD3d8Rs k_rs[4] = {WL_D3D8_RS_ZWRITEENABLE, WL_D3D8_RS_FOGENABLE, WL_D3D8_RS_ALPHAREF,
                                     WL_D3D8_RS_CULLMODE};
    static const WlD3d8Tss k_tss[2] = {WL_D3D8_TSS_COLOROP, WL_D3D8_TSS_ADDRESSU};
    uint32_t seed = 12345u;
    enable(x);
    uint32_t zero[6] = {0};
    call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    for (uint32_t i = 0; i < G3_STEPS; i++) {
        uint32_t r = g3_rand(&seed), val = g3_rand(&seed) % 3u, popped = 0, eax = 0;
        WlD3d8Rs rs = k_rs[r % 4u];
        WlD3d8Tss tss = k_tss[(r >> 4) % 2u];
        uint32_t stage = (r >> 8) % 4u;
        uint32_t vrs = (uint32_t)g_d3g.rs_ver[rs], vtss = (uint32_t)g_d3g.tss_ver[tss];
        switch ((r >> 12) % 8u) {
        case 0: { // SetRenderState_Simple (a simple state's method; another's a deferred number's method: none)
            uint32_t a[2] = {vrs < x->rs_simple_max ? x->simple_encode[vrs] : 0x00123456u, val};
            eax = call(x, WL_D3D8_FN_D3DDevice_SetRenderState_Simple, 2, a, &popped);
            break;
        }
        case 1: {
            uint32_t a[2] = {vrs, val};
            eax = call(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, a, &popped);
            break;
        }
        case 2: {
            uint32_t a[3] = {stage, vtss, val};
            eax = call(x, func_of(x, WL_D3D8_FN_D3DDevice_SetTextureState_Deferred) != NULL
                              ? WL_D3D8_FN_D3DDevice_SetTextureState_Deferred
                              : WL_D3D8_FN_D3DDevice_SetTextureStageStateNotInline,
                       3, a, &popped);
            break;
        }
        case 3: {
            uint32_t a[1] = {0x900u + val};
            eax = call(x, WL_D3D8_FN_D3DDevice_SetRenderState_CullMode, 1, a, &popped);
            break;
        }
        case 4: // the title's own write of the arrays
            wl_xb_wr32(g_glob.rs + 4u * vrs, val);
            break;
        case 5:
            wl_xb_wr32(g_glob.tss + 4u * (stage * x->tss_count + vtss), val);
            break;
        case 6: {
            uint32_t d[3] = {5, 0, 3};
            eax = call(x, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d, &popped);
            break;
        }
        default:
            if (i % 64u == 0) {
                present(x, 1u);
            }
            break;
        }
        G3Step st = {g_stub.rs_sets, g_stub.tss_sets, eax, popped, wl_xb_rd32(g_glob.rs + 4u * vrs),
                     wl_xb_rd32(g_glob.tss + 4u * (stage * x->tss_count + vtss)), g_stub.rs[rs], g_stub.tss[stage][tss]};
        if (!check) {
            g_g3[v][i] = st;
        } else if (memcmp(&st, &g_g3[v][i], sizeof st) != 0 && *bad < 0) {
            *bad = (int)i;
        }
    }
}
TEST glue3old_gives_what_the_quick_paths_give(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    for (unsigned v = 0; v < 3u; v++) {
        g3_run(v, 0, NULL);
        ASSERT(g_d3g.sync_draws); // (still learning, or never trusted)
    }
    // (glue4: the switch d3d8glue4old, the flags tested in the bridge as before, gives the same too; it stays on)
    wl_d3d8_guest_glue4_old();
    for (unsigned v = 0; v < 3u; v++) {
        int bad = -1;
        g3_run(v, 1, &bad);
        ASSERT_EQ(-1, bad);
    }
    wl_d3d8_guest_glue3_old();
    for (unsigned v = 0; v < 3u; v++) {
        int bad = -1;
        g3_run(v, 1, &bad);
        ASSERT_EQ(-1, bad);
        ASSERT_EQ(0u, g_d3g.sync_learn); // (never trusted)
    }
    wl_d3g_disable();
    PASS();
}

// ---- LTCG titles (guest_ltcg.c) -----------------------------------------------------------------------------------

static uint32_t f2w(float f) {
    uint32_t w;
    memcpy(&w, &f, 4);
    return w;
}

// The inlined code's push-buffer writes: Begin, a vertex's 2F texture and 4F position, End, read back as the device's
// immediate mode; an argument map's sources; an internal's pop.
TEST ltcg_reads_back_inline_writes_and_maps_arguments(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    g_arena_next = g_arena + 0x10000u;
    g_stack_top = g_arena + 0x10000u - 64u;
    g_glob.rs = scratch(4u * 256u);
    g_glob.tss = scratch(4u * 4u * 64u);
    g_glob.device = scratch(4u);
    WlD3d8Binding b = {5849, g_glob.rs, g_glob.tss, 0, g_glob.device, 0, 0u, WL_D3D8_BIND_LTCG, 0x2000u};
    wl_d3g_disable();
    stub_reset();
    wl_d3g_enable_xdk(&b, &test_xdk_5849, NULL);
    uint32_t zero[16] = {0};
    call0(&test_xdk_5849, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    uint32_t dev = wl_xb_rd32(g_glob.device);
    ASSERT(dev != 0);
    ASSERT_EQ(0u, wl_xb_rd32(dev + 4u)); // threshold 0: every inlined write asks for room
    uint32_t sp = g_stack_top - 64u;
    // MakeRequestedSpace(size, size): the scratch, 8 bytes popped
    wl_xb_wr32(sp, RET_ADDR);
    g_esp = sp;
    wl_d3d8_guest_internal(WL_D3D8_INT_MAKE_SPACE, 8u, 0u, gen);
    uint32_t p = g_eax;
    ASSERT_EQ(wl_xb_rd32(dev), p);
    ASSERT_EQ(sp + 12u, g_esp);
    const uint32_t words[] = {0x000417FCu, 5u,                                 // Begin(D3DPT_TRIANGLELIST)
                              0x000818C8u, f2w(0.25f), f2w(0.75f),             // SetVertexData2f(9, ...)
                              0x00101A00u, f2w(1.0f), f2w(2.0f), f2w(3.0f), f2w(1.0f), // SetVertexData4f(0, ...)
                              0x000417FCu, 0u};                                // End
    for (unsigned i = 0; i < sizeof words / 4u; i++) {
        wl_xb_wr32(p + 4u * i, words[i]);
    }
    wl_xb_wr32(dev, p + sizeof words); // (the inlined code's put)
    uint32_t draws = g_stub.draws;
    wl_xb_wr32(sp, RET_ADDR);
    g_esp = sp;
    wl_d3d8_guest_internal(WL_D3D8_INT_MAKE_SPACE, 8u, 0u, gen); // (the next ask reads them back)
    ASSERT_EQ(5u, g_stub.last_prim);
    ASSERT_EQ(0u, g_stub.vdata_reg);
    ASSERT_EQ(3.0f, g_stub.vdata[2]);
    ASSERT_EQ(draws + 1u, g_stub.draws);
    ASSERT_EQ(p, wl_xb_rd32(dev));
    // SetVertexData2f(Register, a, b) with the compiler's convention: Register in eax, a on the stack, b a constant
    static const WlD3d8ArgMap m = {4u, 3u, {0u, 8u, 0xFFu}, {0, 0, 0x40000000u}};
    wl_xb_wr32(sp, RET_ADDR);
    wl_xb_wr32(sp + 4u, f2w(0.5f));
    g_esp = sp;
    g_eax = 3u;
    wl_d3d8_guest_call_args(WL_D3D8_FN_D3DDevice_SetVertexData2f, gen, &m);
    ASSERT_EQ(3u, g_stub.vdata_reg);
    ASSERT_EQ(0.5f, g_stub.vdata[0]);
    ASSERT_EQ(2.0f, g_stub.vdata[1]);
    ASSERT_EQ(sp + 8u, g_esp);
    wl_d3g_disable();
    PASS();
}

// an LTCG title's own code sets states D3D's library keeps in the device structure and the arrays: a
// complex render state's word (D3DRS_VERTEXBLEND, 5849's 137: past the deferred ones) and a transform its inlined
// SetTransform copied to m_Transform (+0xC60) reach the device at the next draw; a bound SetTransform writes the
// structure too, so it is not taken back from there
TEST ltcg_takes_the_complex_states_and_transforms_its_code_wrote(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    g_arena_next = g_arena + 0x10000u;
    g_stack_top = g_arena + 0x10000u - 64u;
    g_glob.rs = scratch(4u * 256u);
    g_glob.tss = scratch(4u * 4u * 64u);
    g_glob.device = scratch(4u);
    WlD3d8Binding b = {5849, g_glob.rs, g_glob.tss, 0, g_glob.device, 0, 0u, WL_D3D8_BIND_LTCG, 0x2800u};
    wl_d3g_disable();
    stub_reset();
    wl_d3g_enable_xdk(&b, &test_xdk_5849, NULL);
    uint32_t zero[16] = {0};
    call0(&test_xdk_5849, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    uint32_t dev = wl_xb_rd32(g_glob.device);
    ASSERT(dev != 0);
    wl_xb_wr32(g_glob.rs + 4u * 137u, 1u); // SetRenderState_VertexBlend's word (D3DVBF_1WEIGHTS)
    for (uint32_t i = 0; i < 16u; i++) {   // an inlined SetTransform(D3DTS_VIEW, m): m[i] = i + 1
        wl_xb_wr32(dev + 0xC60u + 4u * i, f2w((float)(i + 1u)));
    }
    uint32_t d[3] = {5u, 0u, 3u};
    call0(&test_xdk_5849, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
    ASSERT_EQ(1u, g_stub.rs[WL_D3D8_RS_VERTEXBLEND]);
    ASSERT_EQ(1.0f, g_stub.transform[0][0]);
    ASSERT_EQ(16.0f, g_stub.transform[0][15]);
    // a bound SetTransform(D3DTS_WORLD, m2): the device's, and the structure's
    uint32_t m2 = scratch(64u);
    for (uint32_t i = 0; i < 16u; i++) {
        wl_xb_wr32(m2 + 4u * i, f2w(i == 0 ? 7.0f : 0.0f));
    }
    uint32_t a[2] = {6u, m2};
    call0(&test_xdk_5849, WL_D3D8_FN_D3DDevice_SetTransform, 2, a);
    ASSERT_EQ(f2w(7.0f), wl_xb_rd32(dev + 0xC60u + 64u * 6u));
    ASSERT_EQ(7.0f, g_stub.transform[6][0]);
    wl_d3g_disable();
    PASS();
}

// an LTCG title's inlined SetMaterial copies the D3DMATERIAL8 to the device structure (5849: +0xF00, the
// back material +0xF44): the device has it at the next draw; a bound SetMaterial writes the structure too
TEST ltcg_takes_the_material_its_code_wrote(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    g_arena_next = g_arena + 0x10000u;
    g_stack_top = g_arena + 0x10000u - 64u;
    g_glob.rs = scratch(4u * 256u);
    g_glob.tss = scratch(4u * 4u * 64u);
    g_glob.device = scratch(4u);
    WlD3d8Binding b = {5849, g_glob.rs, g_glob.tss, 0, g_glob.device, 0, 0u, WL_D3D8_BIND_LTCG, 0x2800u};
    wl_d3g_disable();
    stub_reset();
    wl_d3g_enable_xdk(&b, &test_xdk_5849, NULL);
    uint32_t zero[16] = {0};
    call0(&test_xdk_5849, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    uint32_t dev = wl_xb_rd32(g_glob.device);
    ASSERT(dev != 0);
    for (uint32_t i = 0; i < 17u; i++) { // an inlined SetMaterial: diffuse (1, 2, 3, 4), ..., power 17
        wl_xb_wr32(dev + 0xF00u + 4u * i, f2w((float)(i + 1u)));
        wl_xb_wr32(dev + 0xF44u + 4u * i, f2w((float)(i + 101u)));
    }
    uint32_t d[3] = {5u, 0u, 3u};
    call0(&test_xdk_5849, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
    WlD3d8Material m;
    wl_d3d8_get_material(NULL, 0, &m);
    ASSERT_EQ(1.0f, m.diffuse[0]);
    ASSERT_EQ(5.0f, m.ambient[0]);
    ASSERT_EQ(13.0f, m.emissive[0]);
    ASSERT_EQ(17.0f, m.power);
    wl_d3d8_get_material(NULL, 1, &m);
    ASSERT_EQ(101.0f, m.diffuse[0]);
    // a bound SetMaterial: the device's, and the structure's, not taken back at the next draw
    uint32_t p = scratch(68u);
    for (uint32_t i = 0; i < 17u; i++) {
        wl_xb_wr32(p + 4u * i, f2w(i == 0 ? 0.5f : 0.0f));
    }
    uint32_t a[1] = {p};
    call0(&test_xdk_5849, WL_D3D8_FN_D3DDevice_SetMaterial, 1, a);
    ASSERT_EQ(f2w(0.5f), wl_xb_rd32(dev + 0xF00u));
    call0(&test_xdk_5849, WL_D3D8_FN_D3DDevice_DrawVertices, 3, d);
    wl_d3d8_get_material(NULL, 0, &m);
    ASSERT_EQ(0.5f, m.diffuse[0]);
    ASSERT_EQ(0.0f, m.power);
    wl_d3g_disable();
    PASS();
}

// 5849's SetViewport keeps the viewport in CDevice at +0xEE0 (X, Y, Width, Height, MinZ, MaxZ; the
// right and bottom edges clamped to the render target), where an LTCG title's inlined GetViewport reads it (Burnout 3
// saved a viewport of zeros there and set it back: its race drawn into a 0 by 0 viewport). SetViewport and
// SetRenderTarget (the whole target) write it; with the switch d3d8ltcgviewold nothing is written. (The switch stays
// set: this test runs last.)
TEST ltcg_keeps_the_viewport_in_the_device_structure(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    g_arena_next = g_arena + 0x10000u;
    g_stack_top = g_arena + 0x10000u - 64u;
    g_glob.rs = scratch(4u * 256u);
    g_glob.tss = scratch(4u * 4u * 64u);
    g_glob.device = scratch(4u);
    WlD3d8Binding b = {5849, g_glob.rs, g_glob.tss, 0, g_glob.device, 0, 0u, WL_D3D8_BIND_LTCG, 0x2800u};
    wl_d3g_disable();
    stub_reset();
    wl_d3g_enable_xdk(&b, &test_xdk_5849, NULL);
    uint32_t zero[16] = {0};
    call0(&test_xdk_5849, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    uint32_t dev = wl_xb_rd32(g_glob.device), bw = g_d3g.back_w, bh = g_d3g.back_h;
    ASSERT(dev != 0);
    ASSERT(bw >= 64u && bh >= 64u);
    // SetViewport(16, 8, the back buffer's width, 32, 0.25, 0.75): its right edge clamped to the back buffer
    uint32_t vp = scratch(24u);
    const uint32_t v1[6] = {16u, 8u, bw, 32u, f2w(0.25f), f2w(0.75f)};
    for (unsigned i = 0; i < 6u; i++) {
        wl_xb_wr32(vp + 4u * i, v1[i]);
    }
    uint32_t a[1] = {vp};
    call0(&test_xdk_5849, WL_D3D8_FN_D3DDevice_SetViewport, 1, a);
    const uint32_t want1[6] = {16u, 8u, bw - 16u, 32u, f2w(0.25f), f2w(0.75f)};
    for (unsigned i = 0; i < 6u; i++) {
        ASSERT_EQ(want1[i], wl_xb_rd32(dev + 0xEE0u + 4u * i));
    }
    // SetRenderTarget of a linear A8R8G8B8 surface of 32 by 16 (the title's own header: the suite's earlier tests have
    // used the contiguous memory a CreateTexture would take): the whole target
    uint32_t s = scratch(20u);
    wl_xb_wr32(s, 0x00050001u);                                      // a surface, one reference
    wl_xb_wr32(s + 4u, scratch(32u * 16u * 4u) & ~WL_XB_WINDOW);      // Data
    wl_xb_wr32(s + 12u, 0x01u | 0x08u | (2u << 4) | (0x12u << 8) | (1u << 16)); // Format
    wl_xb_wr32(s + 16u, 31u | (15u << 12) | (128u / 64u - 1u) << 24);   // Size: 32 x 16, pitch 128
    uint32_t srt[2] = {s, 0};
    call0(&test_xdk_5849, WL_D3D8_FN_D3DDevice_SetRenderTarget, 2, srt);
    const uint32_t want2[6] = {0u, 0u, 32u, 16u, f2w(0.0f), f2w(1.0f)};
    for (unsigned i = 0; i < 6u; i++) {
        ASSERT_EQ(want2[i], wl_xb_rd32(dev + 0xEE0u + 4u * i));
    }
    // a viewport past the target's edges: clamped to the target
    const uint32_t v3[6] = {20u, 10u, 100u, 100u, f2w(0.0f), f2w(1.0f)};
    for (unsigned i = 0; i < 6u; i++) {
        wl_xb_wr32(vp + 4u * i, v3[i]);
    }
    call0(&test_xdk_5849, WL_D3D8_FN_D3DDevice_SetViewport, 1, a);
    ASSERT_EQ(12u, wl_xb_rd32(dev + 0xEE8u));
    ASSERT_EQ(6u, wl_xb_rd32(dev + 0xEECu));
    // the switch: the structure left as it is
    wl_d3d8_guest_ltcgview_old();
    wl_xb_wr32(dev + 0xEE8u, 0xDEADu);
    call0(&test_xdk_5849, WL_D3D8_FN_D3DDevice_SetViewport, 1, a);
    ASSERT_EQ(0xDEADu, wl_xb_rd32(dev + 0xEE8u));
    wl_d3g_disable();
    PASS();
}

// ---- The push-buffer API's inline arrays --------------------------------------------------------------------------

// BeginPush, the title's own methods (Begin(TRIANGLESTRIP), INLINE_ARRAY of two 16-byte vertices in two packets, End;
// a method not replaced in between), EndPush: one DrawVerticesUP of two vertices from the scratch, the words in order.
TEST end_push_draws_the_inline_arrays(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    const WlD3d8Xdk *x = enable(&test_xdk_5849);
    uint32_t zero[16] = {0};
    call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    g_stub.vertex_stride = 16u;
    uint32_t n[1] = {16u};
    uint32_t p = call0(x, WL_D3D8_FN_D3DDevice_BeginPush, 1, n);
    ASSERT(p != 0);
    const uint32_t words[] = {0x000417FCu, 6u,                         // SET_BEGIN_END: D3DPT_TRIANGLESTRIP
                              0x40141818u, 11u, 12u, 13u, 14u, 15u,    // INLINE_ARRAY, 5 words
                              0x000C1B00u, 0xF00Du, 0u, 0u,            // a method not replaced (dropped)
                              0x400C1818u, 16u, 17u, 18u,              // INLINE_ARRAY, 3 more
                              0x000417FCu, 0u};                        // SET_BEGIN_END: end
    for (unsigned i = 0; i < sizeof words / 4u; i++) {
        wl_xb_wr32(p + 4u * i, words[i]);
    }
    uint32_t draws = g_stub.draws;
    uint32_t e[1] = {p + sizeof words};
    call0(x, WL_D3D8_FN_D3DDevice_EndPush, 1, e);
    ASSERT_EQ(draws + 1u, g_stub.draws);
    ASSERT_EQ(6u, g_stub.last_prim);
    ASSERT_EQ(2u, g_stub.last_a); // (count, data, stride)
    ASSERT_EQ(p, g_stub.last_b);
    ASSERT_EQ(16u, g_stub.last_c);
    for (uint32_t i = 0; i < 8u; i++) {
        ASSERT_EQ(11u + i, wl_xb_rd32(p + 4u * i));
    }
    // a run that is not whole vertices is dropped, not drawn
    const uint32_t odd[] = {0x000417FCu, 6u, 0x40081818u, 1u, 2u, 0x000417FCu, 0u};
    for (unsigned i = 0; i < sizeof odd / 4u; i++) {
        wl_xb_wr32(p + 4u * i, odd[i]);
    }
    e[0] = p + sizeof odd;
    call0(x, WL_D3D8_FN_D3DDevice_EndPush, 1, e);
    ASSERT_EQ(draws + 1u, g_stub.draws);
    // d3d8pushold: dropped as before
    wl_d3d8_guest_push_old();
    for (unsigned i = 0; i < sizeof words / 4u; i++) {
        wl_xb_wr32(p + 4u * i, words[i]);
    }
    e[0] = p + sizeof words;
    call0(x, WL_D3D8_FN_D3DDevice_EndPush, 1, e);
    ASSERT_EQ(draws + 1u, g_stub.draws);
    wl_d3g_disable();
    PASS();
}

// state blocks as the XDK keeps them (guest_sb.c): Begin clears D3D__StateBlockDirty, the title's inlines
// flag what they set, End keeps the flagged entries' values, Apply sets them again (only them), Capture takes them
// again; a kept vertex buffer holds a reference until Delete.
uint32_t wl_d3d8_state_block_dirty_va; // (a title's d3d8_bind.c defines it: guest_sb.c reads it, weak)
TEST state_blocks_keep_the_flagged_states(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    const WlD3d8Xdk *x = &test_xdk_3911;
    g_arena_next = g_arena + 0x10000u;
    g_stack_top = g_arena + 0x10000u - 64u;
    g_glob.rs = scratch(4u * 256u);
    g_glob.tss = scratch(4u * 4u * 64u);
    g_glob.device = scratch(4u);
    g_glob.index_data = scratch(4u);
    uint32_t dirty = scratch(1024u);
    WlD3d8Binding b = {x->build, g_glob.rs, g_glob.tss, 0, g_glob.device, g_glob.index_data, 0u, 0u, 0u};
    wl_d3d8_state_block_dirty_va = dirty; // (what the match's d3d8_bind.c defines)
    wl_d3g_disable();
    stub_reset();
    wl_d3g_enable_xdk(&b, x, NULL);
    uint32_t zero[6] = {0};
    call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    // the array's layout: render states from 231, texture-stage states after them, then the transforms
    uint32_t sb_rs = 231u, sb_ts = sb_rs + x->rs_count + 4u * x->tss_count;
    uint32_t vcull = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_CULLMODE], vz = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_ZFUNC];
    for (uint32_t i = 0; i < 1024u; i += 4u) {
        wl_xb_wr32(dirty + i, 0x01010101u);
    }
    call0(x, WL_D3D8_FN_D3DDevice_BeginStateBlock, 0, zero);
    ASSERT_EQ(0u, wl_xb_rd32(dirty + sb_rs + vcull - (vcull & 3u)));
    // what the title sets while recording, each with its flag (D3DDIRTY_*)
    uint32_t cull[1] = {0x901u};
    call0(x, WL_D3D8_FN_D3DDevice_SetRenderState_CullMode, 1, cull);
    wl_xb_wr8(dirty + sb_rs + vcull, 1);
    uint32_t m = scratch(64u);
    for (uint32_t i = 0; i < 16u; i++) {
        wl_xb_wrf(m + 4u * i, (float)i);
    }
    uint32_t xf[2] = {6u, m};
    call0(x, WL_D3D8_FN_D3DDevice_SetTransform, 2, xf);
    wl_xb_wr8(dirty + sb_ts + 6u, 1);
    uint32_t vb = scratch(32u);
    wl_xb_wr32(vb, 1u); // (Common: one reference)
    uint32_t ss[3] = {0, vb, 24u};
    call0(x, WL_D3D8_FN_D3DDevice_SetStreamSource, 3, ss);
    wl_xb_wr8(dirty + 7u, 1);
    uint32_t ptok = scratch(4u);
    uint32_t end[1] = {ptok};
    ASSERT_EQ(0u, call0(x, WL_D3D8_FN_D3DDevice_EndStateBlock, 1, end));
    uint32_t tok = wl_xb_rd32(ptok);
    ASSERT(tok != 0);
    ASSERT_EQ(2u, wl_xb_rd32(vb) & 0xFFFFu); // (the block's reference)
    // changed after: Apply puts the flagged back, leaves the others
    uint32_t cull2[1] = {0x900u};
    call0(x, WL_D3D8_FN_D3DDevice_SetRenderState_CullMode, 1, cull2);
    uint32_t zf[2] = {vz, 0x207u};
    call0(x, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline, 2, zf);
    wl_xb_wrf(m, 99.0f);
    call0(x, WL_D3D8_FN_D3DDevice_SetTransform, 2, xf);
    uint32_t ss2[3] = {0, 0, 0};
    call0(x, WL_D3D8_FN_D3DDevice_SetStreamSource, 3, ss2);
    uint32_t tk[1] = {tok};
    call0(x, WL_D3D8_FN_D3DDevice_ApplyStateBlock, 1, tk);
    ASSERT_EQ(0x901u, g_stub.rs[WL_D3D8_RS_CULLMODE]);
    ASSERT_EQ(0x901u, wl_xb_rd32(g_glob.rs + 4u * vcull));
    ASSERT_EQ(0x207u, g_stub.rs[WL_D3D8_RS_ZFUNC]);
    ASSERT_EQ(0.0f, g_stub.transform[6][0]);
    ASSERT_EQ(5.0f, g_stub.transform[6][5]);
    ASSERT_EQ(24u, g_stub.stream_stride[0]);
    // Capture takes the values now
    call0(x, WL_D3D8_FN_D3DDevice_SetRenderState_CullMode, 1, cull2);
    call0(x, WL_D3D8_FN_D3DDevice_CaptureStateBlock, 1, tk);
    call0(x, WL_D3D8_FN_D3DDevice_SetRenderState_CullMode, 1, cull);
    call0(x, WL_D3D8_FN_D3DDevice_ApplyStateBlock, 1, tk);
    ASSERT_EQ(0x900u, g_stub.rs[WL_D3D8_RS_CULLMODE]);
    // Delete gives the reference back; a deleted token applies nothing
    call0(x, WL_D3D8_FN_D3DDevice_DeleteStateBlock, 1, tk);
    ASSERT_EQ(1u, wl_xb_rd32(vb) & 0xFFFFu);
    call0(x, WL_D3D8_FN_D3DDevice_SetRenderState_CullMode, 1, cull);
    call0(x, WL_D3D8_FN_D3DDevice_ApplyStateBlock, 1, tk);
    ASSERT_EQ(0x901u, g_stub.rs[WL_D3D8_RS_CULLMODE]);
    // CreateStateBlock keeps every state
    uint32_t cr[2] = {1u, ptok};
    ASSERT_EQ(0u, call0(x, WL_D3D8_FN_D3DDevice_CreateStateBlock, 2, cr));
    tk[0] = wl_xb_rd32(ptok);
    call0(x, WL_D3D8_FN_D3DDevice_SetRenderState_CullMode, 1, cull2);
    call0(x, WL_D3D8_FN_D3DDevice_ApplyStateBlock, 1, tk);
    ASSERT_EQ(0x901u, g_stub.rs[WL_D3D8_RS_CULLMODE]);
    wl_d3g_disable();
    wl_d3d8_state_block_dirty_va = 0;
    PASS();
}

// a block keeps the lights beside the array's entries: CreateStateBlock all eight, a recorded block the
// one changed between Begin and End; Apply sets them back (D3DLIGHT8 and LightEnable).
static void set_light(const WlD3d8Xdk *x, uint32_t index, float range, uint32_t on) {
    uint32_t l = scratch(104u);
    wl_xb_wr32(l, 3u); // D3DLIGHT_DIRECTIONAL
    for (uint32_t i = 1; i < 26u; i++) {
        wl_xb_wrf(l + 4u * i, i == 19u ? range : 0.0f); // (Range: the 19th float after Type)
    }
    uint32_t a[2] = {index, l};
    call0(x, WL_D3D8_FN_D3DDevice_SetLight, 2, a);
    uint32_t e[2] = {index, on};
    call0(x, WL_D3D8_FN_D3DDevice_LightEnable, 2, e);
}
TEST state_blocks_keep_the_lights(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    const WlD3d8Xdk *x = &test_xdk_3911;
    g_arena_next = g_arena + 0x10000u;
    g_stack_top = g_arena + 0x10000u - 64u;
    g_glob.rs = scratch(4u * 256u);
    g_glob.tss = scratch(4u * 4u * 64u);
    g_glob.device = scratch(4u);
    g_glob.index_data = scratch(4u);
    WlD3d8Binding b = {x->build, g_glob.rs, g_glob.tss, 0, g_glob.device, g_glob.index_data, 0u, 0u, 0u};
    wl_d3d8_state_block_dirty_va = scratch(1024u);
    wl_d3g_disable();
    stub_reset();
    wl_d3g_enable_xdk(&b, x, NULL);
    uint32_t zero[6] = {0};
    call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    set_light(x, 0, 10.0f, 1);
    set_light(x, 2, 20.0f, 0);
    // (and the pixel shader program SetPixelShaderProgram set: kept as the program, not as the handle 0)
    uint32_t def = scratch(4u * 60u);
    for (uint32_t i = 0; i < 60u; i++) {
        wl_xb_wr32(def + 4u * i, 0x100u + i);
    }
    uint32_t pd[1] = {def};
    call0(x, WL_D3D8_FN_D3DDevice_SetPixelShaderProgram, 1, pd);
    uint32_t ptok = scratch(4u);
    uint32_t cr[2] = {1u, ptok};
    ASSERT_EQ(0u, call0(x, WL_D3D8_FN_D3DDevice_CreateStateBlock, 2, cr));
    uint32_t all[1] = {wl_xb_rd32(ptok)};
    uint32_t none[1] = {0};
    call0(x, WL_D3D8_FN_D3DDevice_SetPixelShader, 1, none);
    ASSERT_EQ(0u, g_stub.ps_words);
    call0(x, WL_D3D8_FN_D3DDevice_ApplyStateBlock, 1, all);
    ASSERT_EQ(60u, g_stub.ps_words);
    ASSERT_EQ(0x100u, g_stub.ps_def[0]);
    // recorded: light 2 changes, light 0 does not
    call0(x, WL_D3D8_FN_D3DDevice_BeginStateBlock, 0, zero);
    set_light(x, 2, 30.0f, 1);
    uint32_t end[1] = {ptok};
    ASSERT_EQ(0u, call0(x, WL_D3D8_FN_D3DDevice_EndStateBlock, 1, end));
    uint32_t rec[1] = {wl_xb_rd32(ptok)};
    set_light(x, 0, 40.0f, 0);
    set_light(x, 2, 50.0f, 0);
    call0(x, WL_D3D8_FN_D3DDevice_ApplyStateBlock, 1, rec);
    ASSERT_EQ(40.0f, g_stub.light[0].range); // (not in the recorded block)
    ASSERT_EQ(0u, g_stub.lights_on & 1u);
    ASSERT_EQ(30.0f, g_stub.light[2].range);
    ASSERT_EQ(4u, g_stub.lights_on & 4u);
    call0(x, WL_D3D8_FN_D3DDevice_ApplyStateBlock, 1, all);
    ASSERT_EQ(10.0f, g_stub.light[0].range);
    ASSERT_EQ(20.0f, g_stub.light[2].range);
    ASSERT_EQ(1u, g_stub.lights_on & 5u);
    // the switch: none kept
    wl_d3d8_guest_sb_lights_old();
    call0(x, WL_D3D8_FN_D3DDevice_CaptureStateBlock, 1, all);
    set_light(x, 0, 60.0f, 0);
    call0(x, WL_D3D8_FN_D3DDevice_ApplyStateBlock, 1, all);
    ASSERT_EQ(60.0f, g_stub.light[0].range);
    call0(x, WL_D3D8_FN_D3DDevice_DeleteStateBlock, 1, all);
    call0(x, WL_D3D8_FN_D3DDevice_DeleteStateBlock, 1, rec);
    wl_d3g_disable();
    wl_d3d8_state_block_dirty_va = 0;
    PASS();
}

// ---- RunPushBuffer ------------------------------------------------------------------------------------------------

// A D3DPushBuffer {Common, Data, Lock, Size, AllocationSize, InterruptId} over words (Size: the words and the room for
// the jump back), at a scratch of its own
static uint32_t push_buffer(const uint32_t *words, uint32_t n, uint32_t *data) {
    uint32_t pb = scratch(24u);
    *data = scratch(4u * n + 4u);
    for (uint32_t i = 0; i < n; i++) {
        wl_xb_wr32(*data + 4u * i, words[i]);
    }
    wl_xb_wr32(pb + 4u, *data);
    wl_xb_wr32(pb + 12u, 4u * n + 4u);
    wl_xb_wr32(pb + 16u, 4u * n + 4u);
    return pb;
}

// XGCompileDrawIndexedVertices' buffers: one ARRAY_ELEMENT16 packet drawn from the buffer itself; an odd last index
// (ARRAY_ELEMENT32) gathered; DRAW_ARRAYS' runs one DrawVertices; a fix-up copied in first; d3d8pbold ignores it.
TEST run_push_buffer_draws_its_methods(void) {
    up();
    if (!g_up) {
        SKIPm("no guest memory");
    }
    const WlD3d8Xdk *x = enable(&test_xdk_5849);
    uint32_t zero[16] = {0};
    call0(x, WL_D3D8_FN_Direct3D_CreateDevice, 6, zero);
    const uint32_t strip[] = {0x000417FCu, 6u, 0x40081800u, 1u | 2u << 16, 3u | 4u << 16, 0x000417FCu, 0u};
    uint32_t data, pb = push_buffer(strip, 7u, &data), draws = g_stub.draws;
    uint32_t a[2] = {pb, 0};
    call0(x, WL_D3D8_FN_D3DDevice_RunPushBuffer, 2, a);
    ASSERT_EQ(draws + 1u, g_stub.draws);
    ASSERT_EQ(6u, g_stub.last_prim);
    ASSERT_EQ(4u, g_stub.last_a); // (count, the indices where the buffer has them)
    ASSERT_EQ(data + 12u, g_stub.last_b);
    // an odd count: the last index an ARRAY_ELEMENT32, the indices gathered
    const uint32_t odd[] = {0x000417FCu, 5u, 0x40081800u, 1u | 2u << 16, 3u | 4u << 16, 0x00041808u, 5u,
                            0x000417FCu, 0u};
    a[0] = push_buffer(odd, 9u, &data);
    call0(x, WL_D3D8_FN_D3DDevice_RunPushBuffer, 2, a);
    ASSERT_EQ(draws + 2u, g_stub.draws);
    ASSERT_EQ(5u, g_stub.last_prim);
    ASSERT_EQ(0xFFFFFFFFu, g_stub.last_d);
    ASSERT_EQ(5u, g_stub.list_n);
    for (uint32_t i = 0; i < 5u; i++) {
        ASSERT_EQ(i + 1u, g_stub.list[i]);
    }
    // DRAW_ARRAYS: two runs that follow on, one draw of 6 vertices from 10
    const uint32_t arrays[] = {0x000417FCu, 5u, 0x40081810u, 3u << 24 | 10u, 1u << 24 | 14u, 0x000417FCu, 0u};
    a[0] = push_buffer(arrays, 7u, &data);
    call0(x, WL_D3D8_FN_D3DDevice_RunPushBuffer, 2, a);
    ASSERT_EQ(draws + 3u, g_stub.draws);
    ASSERT_EQ(10u, g_stub.last_a);
    ASSERT_EQ(6u, g_stub.last_b);
    // a fix-up: {Size 4, Offset 12, the word}, then 0xFFFFFFFF: the first index word replaced before the run
    a[0] = push_buffer(strip, 7u, &data);
    uint32_t fix = scratch(24u), rec = scratch(16u);
    wl_xb_wr32(rec, 4u);
    wl_xb_wr32(rec + 4u, 12u);
    wl_xb_wr32(rec + 8u, 7u | 8u << 16);
    wl_xb_wr32(rec + 12u, 0xFFFFFFFFu);
    wl_xb_wr32(fix + 4u, rec); // (Data; Run 0)
    a[1] = fix;
    call0(x, WL_D3D8_FN_D3DDevice_RunPushBuffer, 2, a);
    ASSERT_EQ(draws + 4u, g_stub.draws);
    ASSERT_EQ(7u | 8u << 16, wl_xb_rd32(data + 12u));
    // d3d8pbold: ignored, as before
    wl_d3d8_guest_pb_old();
    a[1] = 0;
    call0(x, WL_D3D8_FN_D3DDevice_RunPushBuffer, 2, a);
    ASSERT_EQ(draws + 4u, g_stub.draws);
    PASS();
}

SUITE(d3d8_guest) {
    RUN_TEST(off_runs_the_titles_code);
    RUN_TEST(every_function_pops_its_bytes);
    RUN_TEST(unknown_function_returns_zero_and_pops);
    RUN_TEST(cdecl_pops_nothing);
    RUN_TEST(conventions_read_arguments);
    RUN_TEST(simple_maps_methods_to_states);
    RUN_TEST(inline_arrays_reach_the_device);
    RUN_TEST(native_set_of_the_shadows_value_still_overwrites_the_array);
    RUN_TEST(a_misaligned_stack_reads_its_arguments);
    RUN_TEST(resource_headers_as_the_xbox_lays_them_out);
    RUN_TEST(vertex_and_pixel_shaders);
    RUN_TEST(present_runs_the_vblank_callback);
    RUN_TEST(live_vblank_leaves_the_interrupted_stack_alone);
    RUN_TEST(state_calls_that_change_nothing_return_at_once);
    RUN_TEST(arrays_trusted_after_presents_with_no_inline_write);
    RUN_TEST(state_blocks_keep_the_flagged_states);
    RUN_TEST(ltcg_reads_back_inline_writes_and_maps_arguments);
    RUN_TEST(ltcg_takes_the_complex_states_and_transforms_its_code_wrote);
    RUN_TEST(ltcg_takes_the_material_its_code_wrote);
    RUN_TEST(end_push_draws_the_inline_arrays); // (d3d8pushold stays on: no test after it pushes)
    RUN_TEST(state_blocks_keep_the_lights); // (d3d8sblightsold stays on: no test after it keeps a light)
    RUN_TEST(copy_rects_copies_between_surfaces_in_memory);
    RUN_TEST(tev2_trusted_quick_tests_read_the_shadow); // (d3d8tev2old stays on: the tests after it as before tev2)
    RUN_TEST(sync_looks_below_the_complex_states_unless_switched_back); // (last: the switch stays on)
    RUN_TEST(a_call_inside_a_call_keeps_the_outer_ones_arguments); // (last too: d3d8glue2old stays on)
    RUN_TEST(glue3old_gives_what_the_quick_paths_give); // (last too: d3d8glue3old stays on)
    RUN_TEST(run_push_buffer_draws_its_methods); // (last too: d3d8pbold stays on)
    RUN_TEST(ltcg_keeps_the_viewport_in_the_device_structure); // (last too: d3d8ltcgviewold stays on)
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(d3d8_guest);
    GREATEST_MAIN_END();
}
