// SPDX-License-Identifier: MIT
// A recording stand-in for the device (d3d8.h): every call keeps its arguments in g_stub, nothing is drawn.
// It defines the whole interface, so the real device library, when it is linked too, is never pulled in.
#include <stdlib.h>
#include <string.h>

#include "test_guest.h"
#include "xbox/d3d8/device/device.h"

StubDevice g_stub;
static int s_dev; // the device's address

void stub_reset(void) {
    memset(&g_stub, 0, sizeof g_stub);
    g_stub.last_rs = g_stub.last_tss = -1;
}

WlResult wl_d3d8_create(const WlD3d8Config *cfg, WlD3d8Device **out) {
    g_stub.created++;
    g_stub.cfg = *cfg;
    *out = (WlD3d8Device *)&s_dev;
    return WL_OK;
}
void wl_d3d8_destroy(WlD3d8Device *dev) {
    (void)dev;
    g_stub.created--;
}
void wl_d3d8_set_render_state(WlD3d8Device *dev, WlD3d8Rs rs, uint32_t value) {
    (void)dev;
    g_stub.rs[rs] = value;
    g_stub.rs_sets++;
    g_stub.last_rs = (int)rs;
}
uint32_t wl_d3d8_get_render_state(const WlD3d8Device *dev, WlD3d8Rs rs) {
    (void)dev;
    return g_stub.rs[rs];
}
void wl_d3d8_set_texture_stage_state(WlD3d8Device *dev, uint32_t stage, WlD3d8Tss tss, uint32_t value) {
    (void)dev;
    g_stub.tss[stage & 3u][tss] = value;
    g_stub.tss_sets++;
    g_stub.last_tss = (int)tss;
}
uint32_t wl_d3d8_get_texture_stage_state(const WlD3d8Device *dev, uint32_t stage, WlD3d8Tss tss) {
    (void)dev;
    return g_stub.tss[stage & 3u][tss];
}
void wl_d3d8_set_transform(WlD3d8Device *dev, uint32_t ts, const float m[16]) {
    (void)dev;
    memcpy(g_stub.transform[ts % 10u], m, sizeof g_stub.transform[0]);
}
void wl_d3d8_get_transform(const WlD3d8Device *dev, uint32_t ts, float m[16]) {
    (void)dev;
    memcpy(m, g_stub.transform[ts % 10u], sizeof g_stub.transform[0]);
}
void wl_d3d8_set_viewport(WlD3d8Device *dev, const WlD3d8Viewport *vp) {
    (void)dev;
    g_stub.viewport = *vp;
}
void wl_d3d8_get_viewport(const WlD3d8Device *dev, WlD3d8Viewport *vp) {
    (void)dev;
    *vp = g_stub.viewport;
}
void wl_d3d8_set_scissors(WlD3d8Device *dev, uint32_t count, int exclusive, const int32_t (*rects)[4]) {
    (void)dev, (void)count, (void)exclusive, (void)rects;
}
static WlD3d8Material g_stub_material[2]; // (what was set, for wl_d3d8_get_material)
void wl_d3d8_set_material(WlD3d8Device *dev, const WlD3d8Material *m) {
    (void)dev;
    g_stub_material[0] = *m;
}
void wl_d3d8_set_back_material(WlD3d8Device *dev, const WlD3d8Material *m) {
    (void)dev;
    g_stub_material[1] = *m;
}
void wl_d3d8_set_light(WlD3d8Device *dev, uint32_t index, const WlD3d8Light *light) {
    (void)dev;
    if (index < 8u) {
        g_stub.light[index] = *light;
    }
}
void wl_d3d8_light_enable(WlD3d8Device *dev, uint32_t index, int on) {
    (void)dev;
    if (index < 8u) {
        g_stub.lights_on = on ? g_stub.lights_on | (1u << index) : g_stub.lights_on & ~(1u << index);
    }
}
void wl_d3d8_set_texture(WlD3d8Device *dev, uint32_t stage, const WlD3d8Image *tex) {
    (void)dev;
    g_stub.tex_set[stage & 3u]++;
    if (tex != NULL) {
        g_stub.tex[stage & 3u] = *tex;
    } else {
        memset(&g_stub.tex[stage & 3u], 0, sizeof g_stub.tex[0]);
    }
}
void wl_d3d8_invalidate(WlD3d8Device *dev, uint32_t va, uint32_t bytes) {
    (void)dev;
    g_stub.invalidated_va = va;
    g_stub.invalidated_bytes = bytes;
}
void wl_d3d8_forget(WlD3d8Device *dev, uint32_t key) {
    (void)dev, (void)key;
    g_stub.forgotten++;
}
void wl_d3d8_set_render_target(WlD3d8Device *dev, const WlD3d8Image *color, const WlD3d8Image *depth) {
    (void)dev, (void)color, (void)depth;
}
void wl_d3d8_set_back_buffer(WlD3d8Device *dev, const WlD3d8Image *back) {
    (void)dev, (void)back;
}
void wl_d3d8_set_retire(WlD3d8Device *dev, bool on) {
    (void)dev, (void)on;
}
void wl_d3d8_set_new_address(WlD3d8Device *dev, bool on) {
    (void)dev, (void)on;
}
void wl_d3d8_set_fetch_old(bool on) {
    (void)on;
}
void wl_d3d8_state_old(void) {
}
void wl_d3d8_state2_old(void) {
}
void wl_d3d8_set_vsh_old(WlD3d8Device *dev, bool old) {
    (void)dev, (void)old;
}
void wl_d3d8_set_batch_old(bool on) {
    (void)on;
}
void wl_d3d8_set_draw_old(bool on) {
    (void)on;
}
void wl_d3d8_batch_flush(WlD3d8Device *dev) {
    (void)dev;
}
void wl_d3d8_set_vsh2_old(WlD3d8Device *dev, bool old) {
    (void)dev, (void)old;
}
void wl_d3d8_set_vbcache(WlD3d8Device *dev, uint32_t kb) {
    (void)dev, (void)kb;
}
void wl_d3d8_set_skin_old(WlD3d8Device *dev, bool old) {
    (void)dev, (void)old;
}
void wl_d3d8_set_overlap_old(bool old) {
    (void)old;
}
void wl_d3d8_wait_note(WlD3d8Device *dev, WlD3d8WaitSite site, uint64_t t0_us) {
    (void)dev, (void)site, (void)t0_us;
}
void wl_d3d8_set_drawself_old(bool on) {
    (void)on;
}
void wl_d3d8_set_vsh3_old(WlD3d8Device *dev, bool old) {
    (void)dev, (void)old;
}
void wl_d3d8_set_light_old(WlD3d8Device *dev, bool old) {
    (void)dev, (void)old;
}
void wl_d3d8_set_plan_old(WlD3d8Device *dev, bool old) {
    (void)dev, (void)old;
}
void wl_d3d8_memory_stats(const WlD3d8Device *dev, WlD3d8MemoryStats *out) {
    (void)dev;
    memset(out, 0, sizeof *out);
}
void wl_d3d8_set_stream_source(WlD3d8Device *dev, uint32_t stream, uint32_t data_va, uint32_t stride) {
    (void)dev;
    g_stub.stream_va[stream & 15u] = data_va;
    g_stub.stream_stride[stream & 15u] = stride;
}
void wl_d3d8_set_base_vertex(WlD3d8Device *dev, uint32_t base_vertex_index) {
    (void)dev;
    g_stub.base_vertex = base_vertex_index;
}
void wl_d3d8_set_fvf(WlD3d8Device *dev, uint32_t fvf) {
    (void)dev;
    g_stub.fvf = fvf;
}
struct WlD3d8VertexShader {
    uint32_t decl_words, func_words;
};
WlResult wl_d3d8_create_vertex_shader(WlD3d8Device *dev, const uint32_t *declaration, uint32_t declaration_words,
                                      const uint32_t *function, uint32_t function_words, WlD3d8VertexShader **out) {
    (void)dev, (void)declaration, (void)function;
    WlD3d8VertexShader *vs = malloc(sizeof *vs);
    vs->decl_words = declaration_words;
    vs->func_words = function_words;
    *out = vs;
    g_stub.vs_made++;
    return WL_OK;
}
void wl_d3d8_delete_vertex_shader(WlD3d8Device *dev, WlD3d8VertexShader *vs) {
    (void)dev;
    if (g_stub.vs == vs) {
        g_stub.vs = NULL;
    }
    free(vs);
    g_stub.vs_made--;
}
void wl_d3d8_set_vertex_shader(WlD3d8Device *dev, WlD3d8VertexShader *vs) {
    (void)dev;
    g_stub.vs = vs;
}
void wl_d3d8_set_vertex_shader_constant(WlD3d8Device *dev, int reg, const float *v, uint32_t count) {
    (void)dev;
    g_stub.last_vsc_reg = reg;
    g_stub.last_vsc_count = count;
    for (uint32_t i = 0; i < count && reg + 96 + (int)i < 192; i++) {
        memcpy(g_stub.vsc[reg + 96 + (int)i], v + 4u * i, 16);
    }
}
void wl_d3d8_get_vertex_shader_constant(const WlD3d8Device *dev, int reg, float *v, uint32_t count) {
    (void)dev;
    for (uint32_t i = 0; i < count && reg + 96 + (int)i < 192; i++) {
        memcpy(v + 4u * i, g_stub.vsc[reg + 96 + (int)i], 16);
    }
}
void wl_d3d8_set_pixel_shader(WlD3d8Device *dev, const uint32_t *def, uint32_t def_words) {
    (void)dev;
    g_stub.ps_sets++;
    g_stub.ps_words = def != NULL ? def_words : 0;
    if (def != NULL) {
        memcpy(g_stub.ps_def, def, 4u * (def_words < 64u ? def_words : 64u));
    }
}
static void draw(uint32_t prim, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    g_stub.draws++;
    g_stub.last_prim = prim;
    g_stub.last_a = a;
    g_stub.last_b = b;
    g_stub.last_c = c;
    g_stub.last_d = d;
}
void wl_d3d8_draw_vertices(WlD3d8Device *dev, uint32_t prim, uint32_t start, uint32_t count) {
    (void)dev;
    draw(prim, start, count, 0, 0);
}
void wl_d3d8_draw_indexed_vertices(WlD3d8Device *dev, uint32_t prim, uint32_t count, uint32_t indices_va) {
    (void)dev;
    draw(prim, count, indices_va, 0, 0);
}
void wl_d3d8_draw_vertices_up(WlD3d8Device *dev, uint32_t prim, uint32_t count, uint32_t data_va, uint32_t stride) {
    (void)dev;
    draw(prim, count, data_va, stride, 0);
}
void wl_d3d8_draw_indexed_vertices_up(WlD3d8Device *dev, uint32_t prim, uint32_t count, uint32_t indices_va,
                                      uint32_t data_va, uint32_t stride) {
    (void)dev;
    draw(prim, count, indices_va, data_va, stride);
}
void wl_d3d8_begin(WlD3d8Device *dev, uint32_t prim) {
    (void)dev;
    g_stub.last_prim = prim;
}
void wl_d3d8_set_vertex_data(WlD3d8Device *dev, uint32_t reg, const float v[4]) {
    (void)dev;
    g_stub.vdata_reg = reg;
    memcpy(g_stub.vdata, v, 16);
}
void wl_d3d8_end(WlD3d8Device *dev) {
    (void)dev;
    g_stub.draws++;
}
void wl_d3d8_clear(WlD3d8Device *dev, uint32_t rect_count, const int32_t (*rects)[4], uint32_t flags, uint32_t color,
                   float z, uint32_t stencil) {
    (void)dev, (void)rects, (void)stencil;
    g_stub.clears++;
    g_stub.last_clear_rects = rect_count;
    g_stub.last_clear_flags = flags;
    g_stub.last_clear_color = color;
    g_stub.last_clear_z = z;
}
void wl_d3d8_present(WlD3d8Device *dev) {
    (void)dev;
    g_stub.presents++;
}
WlResult wl_d3d8_read_frame(WlD3d8Device *dev, uint8_t *rgba, uint32_t w, uint32_t h) {
    (void)dev, (void)rgba, (void)w, (void)h;
    return WL_ERR_UNSUPPORTED;
}
void wl_d3d8_stats(const WlD3d8Device *dev, WlD3d8Stats *out) {
    (void)dev;
    memset(out, 0, sizeof *out);
    out->frames = g_stub.presents;
    out->draws = g_stub.draws;
}
void wl_d3d8_draw_stats(const WlD3d8Device *dev, WlD3d8DrawStats *out) {
    (void)dev;
    memset(out, 0, sizeof *out);
}
void wl_d3d8_trace(WlD3d8Device *dev, uint32_t frame, uint32_t draws) {
    (void)dev, (void)frame, (void)draws;
}
void wl_d3d8_trace_skip(WlD3d8Device *dev, uint32_t first, uint32_t last) {
    (void)dev, (void)first, (void)last;
}
void wl_d3d8_combine2_old(void) {
}
void wl_d3d8_set_skintex_old(bool on) {
    (void)on;
}
void wl_d3d8_psh3_old(void) {
}
void wl_d3d8_set_fetchcache(WlD3d8Device *dev, uint32_t kb) {
    (void)dev, (void)kb;
}
void wl_d3d8_set_texmem_old(bool on) {
    (void)on;
}
void wl_d3d8_set_approxenv_old(bool on) {
    (void)on;
}
void wl_d3d8_set_approxskin_old(bool on) {
    (void)on;
}
void wl_d3d8_set_spheremap_old(bool on) {
    (void)on;
}
void wl_d3d8_set_particles_old(bool on) {
    (void)on;
}
void wl_d3d8_set_skinkeys_old(bool on) {
    (void)on;
}
void wl_d3d8_set_skinrest_old(bool on) {
    (void)on;
}
void wl_d3d8_set_litplan_old(bool on) {
    (void)on;
}
void wl_d3d8_set_drawoh2_old(bool on) {
    (void)on;
}
void wl_d3d8_set_vbmem_old(bool on) {
    (void)on;
}
void wl_d3d8_set_rigidskin_old(bool on) {
    (void)on;
}
void wl_d3d8_set_skinarrays_old(bool on) {
    (void)on;
}
void wl_d3d8_set_combine3_old(bool on) {
    (void)on;
}

void wl_d3d8_set_fetch3_old(bool on) {
    (void)on;
}

void wl_d3d8_set_planmemo_old(bool on) {
    (void)on;
}

void wl_d3d8_set_dlist_old(bool on) {
    (void)on;
}

void wl_d3d8_set_psq_old(bool on) {
    (void)on;
}

void wl_d3d8_set_vtx2_old(bool on) {
    (void)on;
}

void wl_d3d8_set_fetchexp_old(bool on) {
    (void)on;
}

void wl_d3d8_set_slice_old(bool on) {
    (void)on;
}

void wl_d3d8_set_drawoh3_old(bool on) {
    (void)on;
}

void wl_d3d8_set_ffcolor_old(bool on) {
    (void)on;
}

void wl_d3d8_set_evictroom_old(bool on) {
    (void)on;
}

void wl_d3d8_set_pv3_old(bool on) {
    (void)on;
}

uint32_t wl_d3d8_vertex_stride(WlD3d8Device *dev) { // (the inline arrays' test sets it)
    (void)dev;
    return g_stub.vertex_stride;
}
// the materials a state block keeps (g_stub_material: above), and stencil2's switch
void wl_d3d8_get_material(const WlD3d8Device *dev, int back, WlD3d8Material *m) {
    (void)dev;
    *m = g_stub_material[back ? 1 : 0];
}
void wl_d3d8_set_stencil2_old(bool on) {
    (void)on;
}
int wl_d3d8_get_light(const WlD3d8Device *dev, uint32_t index, WlD3d8Light *light) { // (state blocks)
    (void)dev;
    if (index >= 8u) {
        return -1;
    }
    *light = g_stub.light[index];
    return (g_stub.lights_on >> index) & 1u;
}
void wl_d3d8_set_vbroom_old(bool on) {
    (void)on;
}

// stencilcount's switch
void wl_d3d8_set_stencilcount_old(bool on) {
    (void)on;
}

void wl_d3d8_set_nulltex_old(bool on) {
    (void)on;
}
void wl_d3d8_set_parkwhole_old(bool on) {
    (void)on;
}
void wl_d3d8_set_efbtarget_old(bool on) {
    (void)on;
}

// glue4: the vertex buffers keys' compare switch
void wl_d3d8_set_glue4_old(bool on) {
    (void)on;
}
void wl_d3d8_draw_index_list(WlD3d8Device *dev, uint32_t prim, uint32_t count, const uint32_t *indices) {
    (void)dev;
    draw(prim, count, 0, 0, 0xFFFFFFFFu);
    g_stub.list_n = count;
    memcpy(g_stub.list, indices, 4u * (count < 64u ? count : 64u));
}
void wl_d3d8_set_stencilclear_old(bool on) {
    (void)on;
}
void wl_d3d8_set_stencilcount2_old(bool on) {
    (void)on;
}


// sphere2: the constants' coordinates switch
void wl_d3d8_set_sphere2_old(bool on) {
    (void)on;
}


// skin3: the skinned draws' keys switch
void wl_d3d8_set_skin3_old(bool on) {
    (void)on;
}

// draw4: a draw's own work switch
void wl_d3d8_set_draw4_old(bool on) {
    (void)on;
}

void wl_d3d8_set_targets16_old(bool on) {
    (void)on;
}

// plan3: a skinned draw's keys' rows switch
void wl_d3d8_set_plan3_old(bool on) {
    (void)on;
}

// texbind: colour-indexed textures' binds switch
void wl_d3d8_set_texbind_old(bool on) {
    (void)on;
}

void wl_d3d8_set_targetreload_old(bool on) {
    (void)on;
}

// gxmat: GX's matrices and lists in place switch
void wl_d3d8_set_gxmat_old(bool on) {
    (void)on;
}

// skin4: the skinned draws' kept words switch
void wl_d3d8_set_skin4_old(bool on) {
    (void)on;
}

// tev2: the combiner's lookup and the TEV apply switch
void wl_d3d8_set_tev2_old(bool on) {
    (void)on;
}

// words2: the vertices' words with less work a vertex switch
void wl_d3d8_set_words2_old(bool on) {
    (void)on;
}
