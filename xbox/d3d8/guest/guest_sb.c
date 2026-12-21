// SPDX-License-Identifier: MIT
// xbox/d3d8/guest: state blocks, as the XDK's d3d8.lib keeps them.
//
// BeginStateBlock clears D3D__StateBlockDirty, an array of flags the title's own inlines set as it changes state
// (D3D8.h, D3DCOMPILE_BEGINSTATEBLOCK: D3DDIRTY_RENDERSTATE and the others, in the inline Set* wrappers); the
// changes are made as they come, recording or not. EndStateBlock(pToken) makes a block of the flagged entries and
// their values now, CaptureStateBlock(Token) takes their values again, ApplyStateBlock(Token) sets them all (in the
// order of the array: textures, pixel shader, vertex shader, indices, streams, constants, render states,
// texture-stage states, transforms, viewport, materials), DeleteStateBlock(Token) drops it. CreateStateBlock(Type,
// pToken) keeps every entry. A block holds a reference to the textures, index buffer and vertex buffers it keeps
// (the XDK's AddRef and Release). Not kept: the pixel shader constants (their registers are the pixel shader's
// render states here). The lights, not entries of the array, are kept beside them (below). D3DX's
// sprite and font save the title's state
// this way and put it back after they draw (DOA3).
//
// The array's layout is the same from XDK 3729 on (D3D8.h D3DSTATEBLOCKDIRTYINDEX): 4 textures, the pixel and
// vertex shaders, the indices, 16 streams, 16 pixel shader constants, 192 vertex shader constants (register
// -96 .. 95), the version's D3DRS_MAX render states, 4 x D3DTSS_MAX texture-stage states (state x 4 + stage),
// 10 transforms, the viewport, the material, the back material. Without the array's address (a title's
// d3d8_bind.c from before: wl_d3d8_state_block_dirty_va absent or 0), EndStateBlock keeps every entry.
//
// The switch d3d8sbold (WL_XB_D3D8SBOLD=1): the five functions not replaced, as before.
#include "xbox/d3d8/guest/guest_internal.h"

#include <stdlib.h>
#include <string.h>

#define SB_TEX 0u
#define SB_PS 4u
#define SB_VS 5u
#define SB_IND 6u
#define SB_STREAM 7u
#define SB_PSC 23u
#define SB_VSC 39u
#define SB_RS 231u
#define SB_VSC_BIAS 96
#define SB_TS_COUNT 10u
#define SB_MAX_BLOCKS 4096u

typedef struct D3gSb {
    uint32_t n, words;
    uint16_t *idx;  // [n]: each entry's index of the array, ascending
    uint32_t *val;  // [words]: their values, in that order
    uint8_t lights, lights_on; // the lights kept (a bit each, 0..7) and their LightEnable
    WlD3d8Light light[8];      // (those of lights)
} D3gSb;

// D3D__StateBlockDirty's address: the match's d3d8_bind.c defines it (a global of its own beside wl_d3d8_binding)
extern uint32_t wl_d3d8_state_block_dirty_va __attribute__((weak));
static uint32_t sb_dirty_va(void) {
    return &wl_d3d8_state_block_dirty_va != NULL ? wl_d3d8_state_block_dirty_va : 0u;
}

static int s_sb_old;
static int s_sb_psprog_old; // (d3d8sblightsold: a program kept as the handle 0, as before)
static D3gSb **s_sb;
static uint32_t s_sb_cap;

void wl_d3d8_guest_sb_old(void) {
    s_sb_old = 1;
}

// The version's layout (the starts past the render states)
static uint32_t sb_tss(void) {
    return SB_RS + g_d3g.xdk->rs_count;
}
static uint32_t sb_ts(void) {
    return sb_tss() + 4u * g_d3g.xdk->tss_count;
}
static uint32_t sb_vp(void) {
    return sb_ts() + SB_TS_COUNT;
}
static uint32_t sb_max(void) {
    return sb_vp() + 3u;
}

// The words entry i keeps (0: not kept)
static uint32_t sb_words(uint32_t i) {
    if (i < SB_IND) {
        return 1u;
    }
    if (i < SB_PSC) {
        return 2u; // (indices: the buffer and BaseVertexIndex; a stream: the buffer and its stride)
    }
    if (i < SB_VSC) {
        return 0u;
    }
    if (i < SB_RS) {
        return 4u;
    }
    if (i < sb_ts()) {
        return 1u;
    }
    if (i < sb_vp()) {
        return 16u;
    }
    return i == sb_vp() ? 6u : 17u;
}

// A native function of the table called with these arguments (stdcall's: on the stack)
static uint32_t call_native(D3gFn f, WlD3d8Fn fn, uint32_t a0, uint32_t a1, uint32_t a2) {
    uint32_t args[3] = {WL_XB_LE32(a0), WL_XB_LE32(a1), WL_XB_LE32(a2)};
    const uint32_t *argv = g_d3g.argv;
    uint8_t conv = g_d3g.cur_conv;
    g_d3g.argv = args;
    g_d3g.cur_conv = WL_D3D8_STDCALL;
    uint32_t r = f != NULL ? f(fn) : 0;
    g_d3g.argv = argv;
    g_d3g.cur_conv = conv;
    return r;
}
static void res_addref(uint32_t va) {
    if (va != 0) {
        call_native(wl_d3g_res_fns[WL_D3D8_FN_D3DResource_AddRef], WL_D3D8_FN_D3DResource_AddRef, va, 0, 0);
    }
}
static void res_release(uint32_t va) {
    if (va != 0) {
        call_native(wl_d3g_res_fns[WL_D3D8_FN_D3DResource_Release], WL_D3D8_FN_D3DResource_Release, va, 0, 0);
    }
}
static void put_float(uint32_t *w, float f) {
    memcpy(w, &f, 4);
}
static void put_floats(uint32_t *w, const float *f, uint32_t n) {
    memcpy(w, f, 4u * n);
}

// Entry i's values now, into w (a resource's reference moved from the old value to the new)
static void sb_take(uint32_t i, uint32_t *w, int had) {
    uint32_t old = had ? w[0] : 0;
    if (i < SB_PS) {
        w[0] = g_d3g.tex_va[i - SB_TEX];
    } else if (i == SB_PS) {
        // (no handle but a program SetPixelShaderProgram set: its address, tagged with bit 0, set again by
        // SetPixelShaderProgram. Kept as the handle 0, Apply set the fixed-function stages: MC3's intros white)
        w[0] = g_d3g.ps_handle != 0 || wl_d3g_ps_program_va == 0 || s_sb_psprog_old ? g_d3g.ps_handle
                                                                                     : wl_d3g_ps_program_va | 1u;
    } else if (i == SB_VS) {
        w[0] = g_d3g.vs_handle;
    } else if (i == SB_IND) {
        w[0] = g_d3g.ib_va;
        w[1] = g_d3g.base_vertex;
    } else if (i < SB_PSC) {
        w[0] = g_d3g.stream_va[i - SB_STREAM];
        w[1] = g_d3g.stream_stride[i - SB_STREAM];
    } else if (i < SB_RS) {
        float v[4];
        wl_d3d8_get_vertex_shader_constant(g_d3g.dev, (int)(i - SB_VSC) - SB_VSC_BIAS, v, 1);
        put_floats(w, v, 4);
    } else if (i < sb_tss()) {
        uint32_t vrs = i - SB_RS;
        if (g_d3g.rs_arr != NULL && vrs < g_d3g.rs_n) {
            w[0] = WL_XB_LE32(g_d3g.rs_arr[vrs]); // (the title's array: what the XDK reads)
        } else {
            WlD3d8Rs rs = vrs < 256u ? (WlD3d8Rs)(g_d3g.rs_of[vrs] & ~D3G_SHARED) : WL_D3D8_RS_COUNT;
            w[0] = rs != WL_D3D8_RS_COUNT ? wl_d3d8_get_render_state(g_d3g.dev, rs) : 0;
        }
    } else if (i < sb_ts()) {
        uint32_t k = i - sb_tss(), stage = k & 3u, vtss = k >> 2;
        if (g_d3g.tss_arr != NULL && vtss < g_d3g.tss_n) {
            w[0] = WL_XB_LE32(g_d3g.tss_arr[stage * g_d3g.tss_n + vtss]);
        } else {
            WlD3d8Tss t = vtss < 64u ? (WlD3d8Tss)(g_d3g.tss_of[vtss] & ~D3G_SHARED) : WL_D3D8_TSS_COUNT;
            w[0] = t != WL_D3D8_TSS_COUNT ? wl_d3d8_get_texture_stage_state(g_d3g.dev, stage, t) : 0;
        }
    } else if (i < sb_vp()) {
        float m[16];
        wl_d3d8_get_transform(g_d3g.dev, i - sb_ts(), m);
        put_floats(w, m, 16);
    } else if (i == sb_vp()) {
        WlD3d8Viewport vp;
        wl_d3d8_get_viewport(g_d3g.dev, &vp);
        w[0] = vp.x;
        w[1] = vp.y;
        w[2] = vp.width;
        w[3] = vp.height;
        put_float(&w[4], vp.min_z);
        put_float(&w[5], vp.max_z);
    } else {
        WlD3d8Material m;
        wl_d3d8_get_material(g_d3g.dev, i != sb_vp() + 1u, &m);
        put_floats(w, m.diffuse, 4);
        put_floats(w + 4, m.ambient, 4);
        put_floats(w + 8, m.specular, 4);
        put_floats(w + 12, m.emissive, 4);
        put_float(&w[16], m.power);
    }
    if (i < SB_PS || i == SB_IND || (i >= SB_STREAM && i < SB_PSC)) {
        res_addref(w[0]);
        res_release(old);
    }
}

// Entry i set from w
static void sb_put(uint32_t i, const uint32_t *w) {
    if (i < SB_PS) {
        call_native(wl_d3g_dev_fns[WL_D3D8_FN_D3DDevice_SetTexture], WL_D3D8_FN_D3DDevice_SetTexture, i - SB_TEX,
                    w[0], 0);
    } else if (i == SB_PS && (w[0] & 1u) != 0) { // (a program)
        WlD3d8Fn fn = WL_D3D8_FN_D3DDevice_SetPixelShaderProgram;
        call_native(wl_d3g_dev_fns[fn], fn, w[0] & ~1u, 0, 0);
    } else if (i == SB_PS) {
        call_native(wl_d3g_dev_fns[WL_D3D8_FN_D3DDevice_SetPixelShader], WL_D3D8_FN_D3DDevice_SetPixelShader, w[0], 0,
                    0);
    } else if (i == SB_VS) {
        call_native(wl_d3g_dev_fns[WL_D3D8_FN_D3DDevice_SetVertexShader], WL_D3D8_FN_D3DDevice_SetVertexShader, w[0],
                    0, 0);
    } else if (i == SB_IND) {
        call_native(wl_d3g_dev_fns[WL_D3D8_FN_D3DDevice_SetIndices], WL_D3D8_FN_D3DDevice_SetIndices, w[0], w[1], 0);
    } else if (i < SB_PSC) {
        call_native(wl_d3g_dev_fns[WL_D3D8_FN_D3DDevice_SetStreamSource], WL_D3D8_FN_D3DDevice_SetStreamSource,
                    i - SB_STREAM, w[0], w[1]);
    } else if (i < SB_RS) {
        float v[4];
        memcpy(v, w, sizeof v);
        wl_d3d8_set_vertex_shader_constant(g_d3g.dev, (int)(i - SB_VSC) - SB_VSC_BIAS, v, 1);
    } else if (i < sb_tss()) {
        wl_d3g_set_rs_ver(i - SB_RS, w[0]);
    } else if (i < sb_ts()) {
        uint32_t k = i - sb_tss();
        wl_d3g_set_tss_ver(k & 3u, k >> 2, w[0]);
    } else if (i < sb_vp()) {
        float m[16];
        memcpy(m, w, sizeof m);
        wl_d3d8_set_transform(g_d3g.dev, i - sb_ts(), m);
        wl_d3g_ltcg_transform_set(i - sb_ts(), m);
    } else if (i == sb_vp()) {
        WlD3d8Viewport vp = {w[0], w[1], w[2], w[3], 0.0f, 0.0f};
        memcpy(&vp.min_z, &w[4], 4);
        memcpy(&vp.max_z, &w[5], 4);
        wl_d3d8_set_viewport(g_d3g.dev, &vp);
        wl_d3g_ltcg_viewport_sync();
    } else {
        WlD3d8Material m;
        memcpy(m.diffuse, w, 16);
        memcpy(m.ambient, w + 4, 16);
        memcpy(m.specular, w + 8, 16);
        memcpy(m.emissive, w + 12, 16);
        memcpy(&m.power, w + 16, 4);
        if (i == sb_vp() + 1u) {
            wl_d3d8_set_material(g_d3g.dev, &m);
        } else {
            wl_d3d8_set_back_material(g_d3g.dev, &m);
        }
        float v[17];
        memcpy(v, w, sizeof v);
        wl_d3g_ltcg_material_set(i != sb_vp() + 1u, v);
    }
}

static D3gSb *sb_of(uint32_t token) {
    return token != 0 && token <= s_sb_cap ? s_sb[token - 1u] : NULL;
}

// ---- the lights a block keeps ----
// D3D__StateBlockDirty has no entry for a light: CreateStateBlock keeps all eight; a recorded block the ones whose
// D3DLIGHT8 or LightEnable changed between Begin and End (a SetLight of the value held is not seen: applying it would
// change nothing then). Capture takes the kept ones again, Apply sets them after the array's entries (SetLight, then
// LightEnable). Off switch "d3d8sblightsold" (WL_XB_D3D8SBLIGHTSOLD=1): no light kept, as before.
static int s_sb_lights_old;
static WlD3d8Light s_rec_light[8];
static uint8_t s_rec_on;

void wl_d3d8_guest_sb_lights_old(void) {
    s_sb_lights_old = 1;
    s_sb_psprog_old = 1;
}

static void sb_lights_begin(void) {
    s_rec_on = 0;
    for (uint32_t l = 0; l < 8u; l++) {
        s_rec_on |= (uint8_t)(wl_d3d8_get_light(g_d3g.dev, l, &s_rec_light[l]) > 0 ? 1u << l : 0u);
    }
}

static uint8_t sb_lights_changed(void) {
    uint8_t changed = 0;
    for (uint32_t l = 0; l < 8u; l++) {
        WlD3d8Light now;
        int on = wl_d3d8_get_light(g_d3g.dev, l, &now) > 0;
        if (on != (int)((s_rec_on >> l) & 1u) || memcmp(&now, &s_rec_light[l], sizeof now) != 0) {
            changed |= (uint8_t)(1u << l);
        }
    }
    return changed;
}

static void sb_lights_take(D3gSb *b, uint8_t which) {
    b->lights = s_sb_lights_old ? 0u : which;
    b->lights_on = 0;
    for (uint32_t l = 0; l < 8u; l++) {
        if ((b->lights >> l) & 1u) {
            b->lights_on |= (uint8_t)(wl_d3d8_get_light(g_d3g.dev, l, &b->light[l]) > 0 ? 1u << l : 0u);
        }
    }
}

// A block of the entries flagged (flags NULL: every one), their values taken now; its token, 0 when out of memory
static uint32_t sb_make(const uint8_t *flags) {
    uint32_t max = sb_max(), n = 0, words = 0, slot;
    for (uint32_t i = 0; i < max; i++) {
        if ((flags == NULL || flags[i] != 0) && sb_words(i) != 0) {
            n++;
            words += sb_words(i);
        } else if (flags != NULL && flags[i] != 0 && i >= SB_PSC && i < SB_VSC) {
            wl_d3g_log_once(WL_D3D8_FN_D3DDevice_EndStateBlock, "keeps no pixel shader constants");
        }
    }
    for (slot = 0; slot < s_sb_cap && s_sb[slot] != NULL; slot++) {
    }
    if (slot == s_sb_cap) {
        uint32_t cap = s_sb_cap != 0 ? 2u * s_sb_cap : 16u;
        D3gSb **grown = cap <= SB_MAX_BLOCKS ? (D3gSb **)realloc(s_sb, cap * sizeof *grown) : NULL;
        if (grown == NULL) {
            return 0;
        }
        memset(grown + s_sb_cap, 0, (cap - s_sb_cap) * sizeof *grown);
        s_sb = grown;
        s_sb_cap = cap;
    }
    D3gSb *b = (D3gSb *)malloc(sizeof *b + n * sizeof(uint16_t) + words * sizeof(uint32_t) + 4u);
    if (b == NULL) {
        return 0;
    }
    b->n = n;
    b->words = words;
    b->lights = 0;
    b->lights_on = 0;
    b->val = (uint32_t *)(void *)(b + 1);
    b->idx = (uint16_t *)(void *)(b->val + words);
    uint32_t k = 0, at = 0;
    for (uint32_t i = 0; i < max; i++) {
        if ((flags == NULL || flags[i] != 0) && sb_words(i) != 0) {
            b->idx[k++] = (uint16_t)i;
            sb_take(i, &b->val[at], 0);
            at += sb_words(i);
        }
    }
    s_sb[slot] = b;
    return slot + 1u;
}

static int sb_on(WlD3d8Fn fn) {
    if (s_sb_old || g_d3g.xdk == NULL) {
        wl_d3g_log_once(fn, "not replaced");
        return 0;
    }
    return 1;
}

static uint32_t f_begin_sb(WlD3d8Fn fn) { // ()
    if (!sb_on(fn)) {
        return 0;
    }
    uint32_t va = sb_dirty_va(), max = sb_max();
    if (va != 0 && wl_xb_range_ok(va, max)) {
        memset(wl_xb_ptr(va), 0, max);
    }
    sb_lights_begin();
    return 0;
}
static uint32_t f_end_sb(WlD3d8Fn fn) { // (pToken)
    if (!sb_on(fn)) {
        return 0;
    }
    uint32_t va = sb_dirty_va(), max = sb_max(), p = wl_d3g_arg(0);
    uint32_t token;
    if (va != 0 && wl_xb_range_ok(va, max)) {
        token = sb_make((const uint8_t *)wl_xb_ptr(va));
    } else {
        wl_d3g_log_once(fn, "has no D3D__StateBlockDirty in the binding: every state kept");
        token = sb_make(NULL);
    }
    if (token != 0) {
        sb_lights_take(s_sb[token - 1u], sb_lights_changed());
    }
    if (p != 0) {
        wl_xb_wr32(p, token);
    }
    return token != 0 ? D3G_S_OK : D3G_E_OUTOFMEMORY;
}
static uint32_t f_create_sb(WlD3d8Fn fn) { // (Type, pToken): every entry, whatever the type
    if (!sb_on(fn)) {
        return 0;
    }
    if (wl_d3g_arg(0) != 1u) { // D3DSBT_ALL
        wl_d3g_log_once(fn, "of a pixel or vertex type keeps every state");
    }
    uint32_t token = sb_make(NULL), p = wl_d3g_arg(1);
    if (token != 0) {
        sb_lights_take(s_sb[token - 1u], 0xFFu);
    }
    if (p != 0) {
        wl_xb_wr32(p, token);
    }
    return token != 0 ? D3G_S_OK : D3G_E_OUTOFMEMORY;
}
static uint32_t f_capture_sb(WlD3d8Fn fn) { // (Token)
    if (!sb_on(fn)) {
        return 0;
    }
    D3gSb *b = sb_of(wl_d3g_arg(0));
    for (uint32_t k = 0, at = 0; b != NULL && k < b->n; k++) {
        sb_take(b->idx[k], &b->val[at], 1);
        at += sb_words(b->idx[k]);
    }
    if (b != NULL) {
        sb_lights_take(b, b->lights);
    }
    return 0;
}
static uint32_t f_apply_sb(WlD3d8Fn fn) { // (Token)
    if (!sb_on(fn)) {
        return 0;
    }
    D3gSb *b = sb_of(wl_d3g_arg(0));
    for (uint32_t k = 0, at = 0; b != NULL && k < b->n; k++) {
        sb_put(b->idx[k], &b->val[at]);
        at += sb_words(b->idx[k]);
    }
    for (uint32_t l = 0; b != NULL && l < 8u; l++) { // (the XDK's order: the lights last, SetLight then LightEnable)
        if ((b->lights >> l) & 1u) {
            wl_d3d8_set_light(g_d3g.dev, l, &b->light[l]);
            wl_d3d8_light_enable(g_d3g.dev, l, (b->lights_on >> l) & 1u);
        }
    }
    return 0;
}
static uint32_t f_delete_sb(WlD3d8Fn fn) { // (Token)
    if (!sb_on(fn)) {
        return 0;
    }
    uint32_t token = wl_d3g_arg(0);
    D3gSb *b = sb_of(token);
    for (uint32_t k = 0, at = 0; b != NULL && k < b->n; k++) {
        uint32_t i = b->idx[k];
        if (i < SB_PS || i == SB_IND || (i >= SB_STREAM && i < SB_PSC)) {
            res_release(b->val[at]);
        }
        at += sb_words(i);
    }
    if (b != NULL) {
        free(b);
        s_sb[token - 1u] = NULL;
    }
    return 0;
}

const D3gFn wl_d3g_sb_fns[WL_D3D8_FN_COUNT] = {
    [WL_D3D8_FN_D3DDevice_BeginStateBlock] = f_begin_sb,
    [WL_D3D8_FN_D3DDevice_EndStateBlock] = f_end_sb,
    [WL_D3D8_FN_D3DDevice_CreateStateBlock] = f_create_sb,
    [WL_D3D8_FN_D3DDevice_CaptureStateBlock] = f_capture_sb,
    [WL_D3D8_FN_D3DDevice_ApplyStateBlock] = f_apply_sb,
    [WL_D3D8_FN_D3DDevice_DeleteStateBlock] = f_delete_sb,
};

// The blocks dropped (the device's end: their references go with the resources)
void wl_d3g_sb_reset(void) {
    for (uint32_t i = 0; i < s_sb_cap; i++) {
        free(s_sb[i]);
    }
    free(s_sb);
    s_sb = NULL;
    s_sb_cap = 0;
}
