// SPDX-License-Identifier: MIT
// What a draw's state costs the device (combine.c's program, the textures' binds, the raster states), counted under
// qemu (tools/qemu_icount.py --per): bench_d3d8_state <draws> [old|new|old2|old3|old4|gxshadowold|combine3old|tev2old] [run] [values] [fold]. Each material's state is set as Halo
// sets it (the pixel shader's words, the textures, the texture stages), then `run` (default 1) pre-transformed quads
// drawn with it; four materials in turn: a one-combiner shader, the four-combiner blur of four textures (made unsigned
// first: psh_bias.h), the fixed function's two stages, and a two-combiner shader whose constant takes `values` (default
// 4) values in turn. With "fold", the fourth a three-combiner shader of six grey constants (more than GX's four konst
// colours: the translation folds them, each the nearest konst channel, as Halo's fading model shader), one of them
// taking `values` greys in turn (at most 160). No wl/gxsoft: GX's calls are recorded, nothing is drawn. "old": the
// device's state made at every draw (the switch d3d8stateold); "old2": a folded shader's other constants translated
// every way (the switch d3d8state2old); "old3": every bind and apply sent (the switch d3d8combine2old); "old4": the
// textures and targets looked up as before (the switch d3d8psh3old); "gxshadowold": GX's shadows compared by memcmp
// (the switch gxshadowold); "combine3old": every stage's texture looked up (the switch d3d8combine3old); "glue4old":
// GX's setters' shadows compared by a call (the switch d3d8glue4old's half in wl/platform); "texbindold": colour-indexed
// textures' binds as before (the switch d3d8texbindold); "tev2old": the TEV programs' key made whole and their
// unread selections as made (the switch d3d8tev2old). BENCH_CONSTANTS=1 in the environment: Halo's way of d20 instead
// (tev2): one two-combiner shader set once, each material's draw its constant set by SetRenderState (PSCONSTANT0_0),
// `values` values in turn: the key's one word moves between lookups. BENCH_P8=1 in the environment: the four textures colour-indexed
// (P8) with one palette of 256 colours, as Halo's bump maps (d20 binds a fifth of its textures so); BENCH_P8=own: each
// its own palette.
// GX's setters' shadows compared by a call (the switch d3d8glue4old's half in wl/platform); "gxmatold": GX's matrices
// and projection compared and kept as before (the switch d3d8gxmatold).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/endian.h"
#include "wl/platform/gx_shadow.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/platform.h"
#include "xbox/d3d8/d3d8.h"
#include "xbox/d3d8/device/d3d8_internal.h"
#include "xbox/d3d8/device/device.h"

enum { BASE = 0x10000u, ARENA = 0x40000u, VB = BASE + 0x1000u, TEX = BASE + 0x2000u };
enum { DEF_TEXTURE_MODES = 54 }; // D3DPIXELSHADERDEF.PSTextureModes (XDK 3911 D3D8Types.h)

static uint8_t *g_arena;

static void *arena_ptr(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx;
    if (va < BASE || va - BASE > ARENA || bytes > ARENA - (va - BASE)) {
        return NULL;
    }
    return g_arena + (va - BASE);
}

static void put32(uint32_t va, uint32_t v) {
    wl_wr_le32(g_arena + (va - BASE), v);
}

static void putf(uint32_t va, float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    put32(va, u);
}

// a swizzled A8R8G8B8 texture of 2 x 2 texels, all `argb`
static void flat_texture(uint32_t va, uint32_t argb, WlD3d8Image *im) {
    unsigned i;

    for (i = 0; i < 4; i++) {
        put32(va + 4u * i, argb);
    }
    memset(im, 0, sizeof *im);
    im->key = va + 0x8000u;
    im->data_va = va;
    im->format = 0x2u << 4 | 0x06u << 8 | 1u << 16 | 1u << 20 | 1u << 24;
}

int main(int argc, char **argv) {
    WlD3d8Config cfg;
    WlD3d8Device *dev;
    WlD3d8Image tex[4];
    WlD3d8DrawStats st;
    uint32_t a[60], b[60], c[60], f[60], draws = argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 10) : 100u, i, s, m;
    uint32_t run = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 10) : 1u;
    uint32_t values = argc > 4 ? (uint32_t)strtoul(argv[4], NULL, 10) : 4u;
    bool fold = argc > 5 && strcmp(argv[5], "fold") == 0, consts;
    static const float xy[4][2] = {{100, 100}, {200, 100}, {100, 200}, {200, 200}};

    if (argc > 2 && strcmp(argv[2], "old2") == 0) {
        wl_d3d8_state2_old();
    }
    if (argc > 2 && strcmp(argv[2], "old3") == 0) {
        wl_d3d8_combine2_old();
    }
    if (argc > 2 && strcmp(argv[2], "old4") == 0) {
        wl_d3d8_psh3_old();
    }
    wl_gx_shadow_set_old(argc > 2 && strcmp(argv[2], "gxshadowold") == 0); // (the switch gxshadowold)
    wl_d3d8_set_drawoh2_old(argc > 2 && strcmp(argv[2], "drawoh2old") == 0); // (the switch d3d8drawoh2old)
    wl_d3d8_set_combine3_old(argc > 2 && strcmp(argv[2], "combine3old") == 0); // (the switch d3d8combine3old)
    wl_d3d8_set_drawoh3_old(argc > 2 && strcmp(argv[2], "drawoh3old") == 0); // (the switch d3d8drawoh3old)
    wl_gx_shadow_set_inline(!(argc > 2 && strcmp(argv[2], "glue4old") == 0)); // (the switch d3d8glue4old's GX half)
    wl_d3d8_set_texbind_old(argc > 2 && strcmp(argv[2], "texbindold") == 0); // (the switch d3d8texbindold)
    wl_d3d8_set_gxmat_old(argc > 2 && strcmp(argv[2], "gxmatold") == 0); // (the switch d3d8gxmatold)
    wl_d3d8_set_tev2_old(argc > 2 && strcmp(argv[2], "tev2old") == 0); // (the switch d3d8tev2old)
    g_arena = calloc(1, ARENA);
    wl_gx_init();
    wl_host_gx_direct_reset();
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    if (g_arena == NULL || wl_d3d8_create(&cfg, &dev) != WL_OK) {
        return 1;
    }
    if (argc > 2 && strcmp(argv[2], "old") == 0) {
        wl_d3d8_set_state_cache(dev, false);
    }
    wl_d3d8_keep_frames(dev, false); // (no picture peeked at a present)
    wl_d3d8_set_render_state(dev, WL_D3D8_RS_CULLMODE, 0);
    for (s = 0; s < 4; s++) {
        flat_texture(TEX + 0x100u * s, 0xFF203040u + 0x10101010u * s, &tex[s]);
    }
    if (getenv("BENCH_P8") != NULL) {
        // (texbind: each texture P8, its four indices and its own palette)
        for (s = 0; s < 4; s++) {
            uint32_t pal = TEX + 0x1000u + 0x400u * s, k, own = strcmp(getenv("BENCH_P8"), "own") == 0 ? s : 0u;

            for (k = 0; k < 256u; k++) {
                put32(pal + 4u * k, 0xFF000000u | ((k * 0x00010101u) ^ (own * 0x00203040u)));
            }
            put32(TEX + 0x100u * s, 0x03020100u + 0x04040404u * s);
            tex[s].format = (tex[s].format & ~0xFF00u) | 0x0Bu << 8;
            tex[s].palette_va = pal;
            tex[s].palette_size = 256u;
        }
    }
    for (i = 0; i < 4; i++) {
        uint32_t va = VB + 28u * i;

        putf(va, xy[i][0]);
        putf(va + 4, xy[i][1]);
        putf(va + 8, 0.5f * 16777215.0f);
        putf(va + 12, 1.0f);
        put32(va + 16, 0xFFFFFFFFu);
        putf(va + 20, (float)(i & 1u));
        putf(va + 24, (float)(i >> 1));
    }
    // a: r0 = t0 v0
    memset(a, 0, sizeof a);
    a[WL_XBOX_PSH_COMBINER_COUNT] = 1u;
    a[WL_XBOX_PSH_RGB_INPUTS0] = 0x08040000u;
    a[WL_XBOX_PSH_ALPHA_INPUTS0] = 0x18140000u;
    a[WL_XBOX_PSH_RGB_OUTPUTS0] = a[WL_XBOX_PSH_ALPHA_OUTPUTS0] = 0x000000C0u;
    a[DEF_TEXTURE_MODES] = 1u;
    // b: Halo's blur of the screen (test_d3d8_wash.c's)
    memset(b, 0, sizeof b);
    b[WL_XBOX_PSH_COMBINER_COUNT] = 0x00011004u;
    b[WL_XBOX_PSH_RGB_INPUTS0 + 0] = 0x88208920u;
    b[WL_XBOX_PSH_RGB_INPUTS0 + 1] = 0x8a208b20u;
    b[WL_XBOX_PSH_RGB_INPUTS0 + 2] = 0xcc20cd20u;
    b[WL_XBOX_PSH_RGB_INPUTS0 + 3] = 0xcc20a020u;
    b[WL_XBOX_PSH_RGB_OUTPUTS0 + 0] = 0x00030c00u;
    b[WL_XBOX_PSH_RGB_OUTPUTS0 + 1] = 0x00030d00u;
    b[WL_XBOX_PSH_RGB_OUTPUTS0 + 2] = 0x00030c00u;
    b[WL_XBOX_PSH_RGB_OUTPUTS0 + 3] = 0x00000c00u;
    b[WL_XBOX_PSH_FINAL_INPUTS_ABCD] = 0x0000000cu;
    b[DEF_TEXTURE_MODES] = 0x01u | 0x01u << 5 | 0x01u << 10 | 0x01u << 15;
    // c: r0 = t0 c0, r0 = r0 v0 (c0 set per draw)
    memset(c, 0, sizeof c);
    c[WL_XBOX_PSH_COMBINER_COUNT] = 2u;
    c[WL_XBOX_PSH_RGB_INPUTS0] = 0x08010000u;
    c[WL_XBOX_PSH_RGB_INPUTS0 + 1] = 0x0C040000u;
    c[WL_XBOX_PSH_ALPHA_INPUTS0] = 0x18110000u;
    c[WL_XBOX_PSH_ALPHA_INPUTS0 + 1] = 0x1C140000u;
    c[WL_XBOX_PSH_RGB_OUTPUTS0] = c[WL_XBOX_PSH_RGB_OUTPUTS0 + 1] = 0x000000C0u;
    c[WL_XBOX_PSH_ALPHA_OUTPUTS0] = c[WL_XBOX_PSH_ALPHA_OUTPUTS0 + 1] = 0x000000C0u;
    c[DEF_TEXTURE_MODES] = 1u;
    // f: r0 = c0 t0 + c1 v0, then twice r0 = c0 r0 + c1 v0, each stage's own c0 and c1; the final combiner's D r0
    memset(f, 0, sizeof f);
    f[WL_XBOX_PSH_COMBINER_COUNT] = 0x00011005u;
    for (s = 0; s < 5; s++) {
        f[WL_XBOX_PSH_RGB_INPUTS0 + s] = s == 0 ? 0x01080204u : 0x010C0204u;
        f[WL_XBOX_PSH_RGB_OUTPUTS0 + s] = 0x00000C00u;
        f[WL_XBOX_PSH_CONSTANT0_0 + s] = 0xFF000000u | 0x00080808u * (s + 1u);
        f[WL_XBOX_PSH_CONSTANT1_0 + s] = 0xFF000000u | (0x00D8D8D8u + 0x00080808u * s);
    }
    f[WL_XBOX_PSH_FINAL_INPUTS_ABCD] = 0x0000000Cu;
    f[DEF_TEXTURE_MODES] = 1u;
    wl_d3d8_set_fvf(dev, 0x004 | 0x040 | 0x100);
    run = run != 0 ? run : 1u;
    consts = getenv("BENCH_CONSTANTS") != NULL;
    if (consts) {
        wl_d3d8_set_pixel_shader(dev, c, 60);
        wl_d3d8_set_texture(dev, 0, &tex[3]);
    }
    for (i = 0; i < draws; i++) {
        m = i / run;
        if (consts) {
            if (i % run == 0) {
                wl_d3d8_set_render_state(dev, WL_D3D8_RS_PSCONSTANT0_0,
                                         0xFF404040u + 0x00010101u * (m % (values != 0 ? values : 1u)));
            }
            wl_d3d8_draw_vertices_up(dev, 6, 4, VB, 28);
            continue;
        }
        switch (i % run != 0 ? 4u : m & 3u) {
        case 4:
            break; // (the material's next draw: no state set)
        case 0:
            wl_d3d8_set_pixel_shader(dev, a, 60);
            wl_d3d8_set_texture(dev, 0, &tex[0]);
            break;
        case 1:
            wl_d3d8_set_pixel_shader(dev, b, 60);
            for (s = 0; s < 4; s++) {
                wl_d3d8_set_texture(dev, s, &tex[s]);
            }
            break;
        case 2:
            wl_d3d8_set_pixel_shader(dev, NULL, 0);
            wl_d3d8_set_texture(dev, 0, &tex[1]);
            wl_d3d8_set_texture(dev, 1, &tex[2]);
            wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_COLOROP, D3D8_TOP_MODULATE);
            wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_COLORARG1, D3D8_TA_TEXTURE);
            wl_d3d8_set_texture_stage_state(dev, 0, WL_D3D8_TSS_COLORARG2, D3D8_TA_DIFFUSE);
            wl_d3d8_set_texture_stage_state(dev, 1, WL_D3D8_TSS_COLOROP, D3D8_TOP_MODULATE2X);
            wl_d3d8_set_texture_stage_state(dev, 1, WL_D3D8_TSS_COLORARG1, D3D8_TA_TEXTURE);
            wl_d3d8_set_texture_stage_state(dev, 1, WL_D3D8_TSS_COLORARG2, D3D8_TA_CURRENT);
            wl_d3d8_set_texture_stage_state(dev, 1, WL_D3D8_TSS_ALPHAOP, D3D8_TOP_SELECTARG1);
            wl_d3d8_set_texture_stage_state(dev, 1, WL_D3D8_TSS_ALPHAARG1, D3D8_TA_CURRENT);
            break;
        default:
            if (fold) {
                f[WL_XBOX_PSH_CONSTANT0_0] = 0xFF303030u + 0x00010101u * ((m >> 2) % (values != 0 ? values : 1u) % 160u);
                wl_d3d8_set_pixel_shader(dev, f, 60);
            } else {
                c[WL_XBOX_PSH_CONSTANT0_0] = 0xFF404040u + 0x00010101u * ((m >> 2) % (values != 0 ? values : 1u));
                wl_d3d8_set_pixel_shader(dev, c, 60);
            }
            wl_d3d8_set_texture(dev, 0, &tex[3]);
            break;
        }
        wl_d3d8_draw_vertices_up(dev, 6, 4, VB, 28);
        if ((i & 63u) == 63u) {
            wl_d3d8_present(dev);
        }
    }
    wl_d3d8_draw_stats(dev, &st);
    fprintf(stderr, "draws %u: ps %u, unbiased %u, cpu %u, approximated %u, ways tried %u\n", (unsigned)draws,
            (unsigned)st.ps_draws, (unsigned)st.ps_unbiased, (unsigned)st.cpu_draws, (unsigned)st.ps_approximate,
            (unsigned)st.state_ps_tries);
    if (getenv("BENCH_P8") != NULL) {
        fprintf(stderr, "colour-indexed binds %u, held %u; binds held %u\n", (unsigned)st.tb_c8_binds,
                (unsigned)st.tb_c8_held, (unsigned)st.binds_held);
    }
    wl_d3d8_destroy(dev);
    wl_gx_shutdown();
    free(g_arena);
    return st.cpu_draws == draws ? 0 : 1;
}
