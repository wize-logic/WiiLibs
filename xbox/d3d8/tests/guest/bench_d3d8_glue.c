// SPDX-License-Identifier: MIT
// What the guest glue costs a call (xbox/d3d8/guest: wl_d3d8_guest_call, the state functions, the inline arrays'
// sync), over the real device on wl/gxsoft, counted under qemu (tools/qemu_icount.py --per):
//
//   bench_d3d8_glue <iterations> <mode> [same]
//
// mode: simple (SetRenderState_Simple), rs (SetRenderState_Deferred by number), tss (SetTextureStageState by
// number), complex (SetRenderState_CullMode), tex (SetTexture), sync (the arrays brought in before a draw, one
// deferred state and one texture-stage state changed by the title's inline write), mix (a draw's worth of those),
// ps (SetPixelShaderProgram: 60 words, 8 of them different between the two), vsc (SetVertexShaderConstant1),
// vdata (SetVertexDataColor and SetVertexData4f), call (D3DDevice_AddRef: the bridge alone, the native function returns 1).
// Each iteration calls with one of two argument sets in turn (the value changes at every call); `same` makes
// both sets the same (an unchanged value). The two sets are on the guest stack already: only the call is counted.
// BENCH_GLUE2OLD=1 in the environment: the switch d3d8glue2old (every call by the bridge's full path); BENCH_GLUE3OLD=1:
// d3d8glue3old (no state call's quick test, the arrays compared before every draw); BENCH_TRUST=1: the arrays trusted
// first (the presents of glue3's learning, before the calls counted: a draw's sync then compares nothing); BENCH_GLUE4OLD=1:
// d3d8glue4old (the bridge's flags tested one by one, as before glue4); BENCH_TEV2OLD=1: d3d8tev2old (the quick tests
// compare the arrays while they are trusted too, as before tev2).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/platform.h"
#include "xbox/d3d8/guest/guest_internal.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mmio.h"
#include "xbox/runtime/thunk.h"

recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { // (no guest code)
    (void)xbox_va;
    return NULL;
}

#define ARENA_BYTES 0x200000u
#define STACK_BYTES 0x10000u

static uint32_t g_arena, g_next;
static const WlD3d8Xdk *g_xdk;

static void gen(void) {
    fprintf(stderr, "the title's own code ran\n");
    exit(1);
}

static uint32_t gmem(uint32_t bytes) {
    uint32_t va = g_next;
    g_next += (bytes + 15u) & ~15u;
    wl_xb_fill(va, 0, bytes);
    return va;
}

// A call whose arguments are on the guest stack (and ecx, edx for a fastcall) already
typedef struct {
    WlD3d8Fn fn;
    uint32_t sp, ecx, edx;
} Call;

static Call prep(WlD3d8Fn fn, unsigned n, const uint32_t *a) {
    const WlD3d8XdkFunc *f = wl_d3d8_xdk_func(g_xdk, fn);
    if (f == NULL) {
        fprintf(stderr, "function %d is not in XDK %u\n", (int)fn, g_xdk->build);
        exit(1);
    }
    int fast = f->conv == WL_D3D8_FASTCALL;
    unsigned in_regs = fast ? (n < 2u ? n : 2u) : 0u;
    Call c = {fn, gmem(4u * (n + 2u)), 0, 0};
    wl_xb_wr32(c.sp, 0x0BADC0DEu);
    for (unsigned i = 0, k = 0; i < n; i++) {
        if (i < in_regs) {
            *(i == 0 ? &c.ecx : &c.edx) = a[i];
        } else {
            wl_xb_wr32(c.sp + 4u + 4u * k++, a[i]);
        }
    }
    return c;
}
static void run(const Call *c) {
    g_ecx = c->ecx;
    g_edx = c->edx;
    g_esp = c->sp;
    wl_d3d8_guest_call(c->fn, gen);
}

static const WlD3d8Fn k_tss_fns[] = {WL_D3D8_FN_D3DDevice_SetTextureStageState, WL_D3D8_FN_D3DDevice_SetTextureStageStateNotInline,
                                     WL_D3D8_FN_D3DDevice_SetTextureState_Deferred};
static const WlD3d8Fn k_rs_fns[] = {WL_D3D8_FN_D3DDevice_SetRenderState_Deferred, WL_D3D8_FN_D3DDevice_SetRenderStateNotInline};

static WlD3d8Fn first_present(const WlD3d8Fn *fns, unsigned n) {
    for (unsigned i = 0; i < n; i++) {
        if (wl_d3d8_xdk_func(g_xdk, fns[i]) != NULL) {
            return fns[i];
        }
    }
    fprintf(stderr, "no function of the list in XDK %u\n", g_xdk->build);
    exit(1);
}

static uint32_t method_of(WlD3d8Rs rs) {
    int v = g_d3g.rs_ver[rs];
    if (v < 0 || g_xdk->simple_encode == NULL || (unsigned)v >= g_xdk->rs_simple_max) {
        fprintf(stderr, "state %d is not a simple one\n", (int)rs);
        exit(1);
    }
    return g_xdk->simple_encode[v];
}

typedef struct {
    Call a[16], b[16];
    unsigned n;
} Seq;
static void add(Seq *s, WlD3d8Fn fn, unsigned n, const uint32_t *x, const uint32_t *y) {
    s->a[s->n] = prep(fn, n, x);
    s->b[s->n] = prep(fn, n, y);
    s->n++;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <iterations> <simple|rs|tss|complex|tex|sync|mix|ps|vsc|vdata|call> [same]\n", argv[0]);
        return 2;
    }
    unsigned iters = (unsigned)strtoul(argv[1], NULL, 10);
    const char *mode = argv[2];
    int same = argc > 3 && strcmp(argv[3], "same") == 0;
    WlXbMemConfig mc;
    wl_xb_mem_config_default(&mc);
    uint32_t phys;
    if (wl_xb_mem_init(&mc) != WL_OK || wl_xb_fault_install() != WL_OK ||
        wl_xb_phys_alloc(ARENA_BYTES, 0, 0xFFFFFFFFu, 0, &phys) != WL_OK) {
        fprintf(stderr, "no guest memory\n");
        return 1;
    }
    g_arena = phys | WL_XB_WINDOW;
    g_xdk = wl_d3d8_xdk_for_build(3911);
    if (g_xdk == NULL) {
        fprintf(stderr, "no table for build 3911\n");
        return 1;
    }
    WlGxSoftConfig soft;
    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    g_next = g_arena + STACK_BYTES;
    WlD3d8Binding b;
    memset(&b, 0, sizeof b);
    b.build = g_xdk->build;
    b.render_state_va = gmem(4u * g_xdk->rs_count);
    b.texture_state_va = gmem(4u * 4u * g_xdk->tss_count);
    b.device_va = gmem(4);
    b.index_data_va = gmem(4);
    if (getenv("BENCH_GLUE2OLD") != NULL) {
        wl_d3d8_guest_glue2_old(); // (d3d8glue2old: every call by the bridge's full path)
    }
    if (getenv("BENCH_GLUE3OLD") != NULL) {
        wl_d3d8_guest_glue3_old(); // (d3d8glue3old: no quick tests, the arrays compared before every draw)
    }
    if (getenv("BENCH_GLUE4OLD") != NULL) {
        wl_d3d8_guest_glue4_old(); // (d3d8glue4old: the bridge's flags tested one by one)
    }
    if (getenv("BENCH_TEV2OLD") != NULL) {
        wl_d3d8_guest_tev2_old(); // (d3d8tev2old: the arrays compared by the quick tests while trusted too)
    }
    if (wl_d3d8_guest_enable(&b) != 0 || !wl_d3d8_guest_on()) {
        fprintf(stderr, "the replacement did not come on\n");
        return 1;
    }
    // Direct3D_CreateDevice(0, 1, 0, 0x40, pp, out): 640 x 480 X8R8G8B8, D24S8
    uint32_t pp = gmem(64), out = gmem(4);
    wl_xb_wr32(pp + 0u, 640u);
    wl_xb_wr32(pp + 4u, 480u);
    wl_xb_wr32(pp + 8u, 0x1Eu);
    wl_xb_wr32(pp + 12u, 1u);
    wl_xb_wr32(pp + 20u, 1u);
    wl_xb_wr32(pp + 32u, 1u);
    wl_xb_wr32(pp + 36u, 0x2Au);
    uint32_t cd[] = {0, 1, 0, 0x40u, pp, out};
    Call c0 = prep(WL_D3D8_FN_Direct3D_CreateDevice, 6, cd);
    run(&c0);
    if (g_eax != 0 || g_d3g.dev == NULL) {
        fprintf(stderr, "Direct3D_CreateDevice failed: 0x%08x\n", (unsigned)g_eax);
        return 1;
    }
    if (getenv("BENCH_TRUST") != NULL) {
        for (unsigned i = 0; i < 1000u; i++) {
            wl_d3g_sync_frame(1); // (a present's sync: glue3's learning)
        }
    }

    // two texture headers (a 64 x 64 A8R8G8B8 linear texture each, data from the arena)
    uint32_t hdr[2];
    for (unsigned i = 0; i < 2; i++) {
        hdr[i] = gmem(32);
        wl_xb_wr32(hdr[i] + D3G_RES_COMMON, D3G_COMMON_TYPE_TEXTURE | 1u);
        wl_xb_wr32(hdr[i] + D3G_RES_DATA, (gmem(64u * 64u * 4u) & 0x0FFFFFFFu));
        wl_xb_wr32(hdr[i] + D3G_RES_FORMAT, (0x12u << D3G_FMT_FORMAT_SHIFT) | (2u << 4));
        wl_xb_wr32(hdr[i] + D3G_RES_SIZE, 63u | (63u << 12) | (15u << 24));
    }

    Seq s;
    memset(&s, 0, sizeof s);
    int do_simple = !strcmp(mode, "simple") || !strcmp(mode, "mix");
    int do_rs = !strcmp(mode, "rs") || !strcmp(mode, "mix");
    int do_tss = !strcmp(mode, "tss") || !strcmp(mode, "mix");
    int do_complex = !strcmp(mode, "complex") || !strcmp(mode, "mix");
    int do_tex = !strcmp(mode, "tex") || !strcmp(mode, "mix");
    int do_sync = !strcmp(mode, "sync") || !strcmp(mode, "mix");
    int do_ps = !strcmp(mode, "ps"), do_vsc = !strcmp(mode, "vsc"), do_vdata = !strcmp(mode, "vdata");
    int do_call = !strcmp(mode, "call");
    if (!(do_simple | do_rs | do_tss | do_complex | do_tex | do_sync | do_ps | do_vsc | do_vdata | do_call)) {
        fprintf(stderr, "unknown mode %s\n", mode);
        return 2;
    }
    if (do_simple) {
        static const WlD3d8Rs k_simple[4] = {WL_D3D8_RS_ZWRITEENABLE, WL_D3D8_RS_ALPHABLENDENABLE, WL_D3D8_RS_ZFUNC,
                                             WL_D3D8_RS_COLORWRITEENABLE};
        static const uint32_t k_val[4][2] = {{0, 1}, {1, 0}, {0x203u, 0x202u}, {0x01010101u, 0x01000101u}};
        for (unsigned i = 0; i < (do_simple && strcmp(mode, "mix") == 0 ? 4u : 1u); i++) {
            uint32_t m = method_of(k_simple[i]);
            uint32_t x[2] = {m, k_val[i][0]}, y[2] = {m, same ? k_val[i][0] : k_val[i][1]};
            add(&s, WL_D3D8_FN_D3DDevice_SetRenderState_Simple, 2, x, y);
        }
    }
    if (do_rs) {
        WlD3d8Fn fn = first_present(k_rs_fns, 2);
        uint32_t vrs = (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_FOGENABLE];
        uint32_t x[2] = {vrs, 0}, y[2] = {vrs, same ? 0u : 1u};
        add(&s, fn, 2, x, y);
    }
    if (do_tss) {
        WlD3d8Fn fn = first_present(k_tss_fns, 3);
        uint32_t vtss = (uint32_t)g_d3g.tss_ver[WL_D3D8_TSS_COLOROP];
        uint32_t x[3] = {0, vtss, 2}, y[3] = {0, vtss, same ? 2u : 4u};
        add(&s, fn, 3, x, y);
        if (strcmp(mode, "mix") == 0) {
            uint32_t v1 = (uint32_t)g_d3g.tss_ver[WL_D3D8_TSS_COLORARG1];
            uint32_t x1[3] = {0, v1, 2}, y1[3] = {0, v1, 2};
            add(&s, fn, 3, x1, y1);
        }
    }
    if (do_complex) {
        uint32_t x[1] = {0x901u}, y[1] = {same ? 0x901u : 0x902u};
        add(&s, WL_D3D8_FN_D3DDevice_SetRenderState_CullMode, 1, x, y);
    }
    if (do_tex) {
        uint32_t x[2] = {0, hdr[0]}, y[2] = {0, same ? hdr[0] : hdr[1]};
        add(&s, WL_D3D8_FN_D3DDevice_SetTexture, 2, x, y);
    }
    if (do_ps) {
        uint32_t da = gmem(4u * 60u), db = gmem(4u * 60u);
        for (uint32_t i = 0; i < 60u; i++) {
            wl_xb_wr32(da + 4u * i, 0x01010101u * (i & 7u));
            wl_xb_wr32(db + 4u * i, 0x01010101u * (i & 7u) + (!same && i % 7u == 3u ? 1u : 0u));
        }
        uint32_t x[1] = {da}, y[1] = {db};
        add(&s, WL_D3D8_FN_D3DDevice_SetPixelShaderProgram, 1, x, y);
    }
    if (do_vsc) {
        uint32_t ca = gmem(16), cb = gmem(16);
        for (uint32_t i = 0; i < 4u; i++) {
            wl_xb_wrf(ca + 4u * i, 1.0f + (float)i);
            wl_xb_wrf(cb + 4u * i, same ? 1.0f + (float)i : 5.0f + (float)i);
        }
        uint32_t x[3] = {4u, ca, 1u}, y[3] = {4u, cb, 1u};
        add(&s, WL_D3D8_FN_D3DDevice_SetVertexShaderConstant, 3, x, y);
    }
    if (do_vdata) {
        uint32_t x[2] = {3u, 0xFF8040C0u}, y[2] = {3u, 0x80FF4020u};
        add(&s, WL_D3D8_FN_D3DDevice_SetVertexDataColor, 2, x, y);
    }
    if (do_call) {
        add(&s, WL_D3D8_FN_D3DDevice_AddRef, 0, NULL, NULL);
    }
    uint32_t rs_fog = b.render_state_va + 4u * (uint32_t)g_d3g.rs_ver[WL_D3D8_RS_FOGENABLE];
    uint32_t tss_op = b.texture_state_va + 4u * (uint32_t)g_d3g.tss_ver[WL_D3D8_TSS_COLOROP];
    for (unsigned i = 0; i < iters; i++) {
        const Call *set = (i & 1u) ? s.b : s.a;
        for (unsigned k = 0; k < s.n; k++) {
            run(&set[k]);
        }
        if (do_sync) {
            if (!same) {
                wl_xb_wr32(rs_fog, i & 1u);
                wl_xb_wr32(tss_op, 2u + 2u * (i & 1u));
            }
            wl_d3g_sync();
        }
    }
    printf("glue %s: %u iterations, %u unsupported\n", mode, iters, g_d3g.unsupported);
    wl_d3g_disable();
    wl_gxsoft_detach();
    wl_gx_shutdown();
    return 0;
}
