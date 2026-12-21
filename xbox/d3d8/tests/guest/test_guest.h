// SPDX-License-Identifier: MIT
// The guest tests' shared parts: the hand-made version tables (test_xdk_tables.c) and the recording device
// (test_device_stub.c), which keeps what each d3d8.h call was last given.
#ifndef WL_XBOX_D3D8_TEST_GUEST_H
#define WL_XBOX_D3D8_TEST_GUEST_H

#include <stdint.h>

#include "xbox/d3d8/d3d8.h"
#include "xbox/d3d8/xdk.h"

extern const WlD3d8Xdk test_xdk_3911, test_xdk_4627, test_xdk_5849;

typedef struct StubDevice {
    uint32_t rs[WL_D3D8_RS_COUNT];
    uint32_t tss[4][WL_D3D8_TSS_COUNT];
    uint32_t rs_sets, tss_sets;      // calls so far
    int last_rs, last_tss;           // the last names set (-1: none)
    float transform[10][16];
    WlD3d8Viewport viewport;
    WlD3d8Image tex[4];
    int tex_set[4];
    uint32_t stream_va[16], stream_stride[16], base_vertex, fvf;
    WlD3d8VertexShader *vs;
    float vsc[192][4];
    int last_vsc_reg;
    uint32_t last_vsc_count;
    uint32_t ps_def[64], ps_words, ps_sets;
    uint32_t draws, last_prim, last_a, last_b, last_c, last_d;
    uint32_t clears, last_clear_flags, last_clear_color, last_clear_rects;
    float last_clear_z;
    uint32_t presents;
    float vdata[4];
    uint32_t vdata_reg;
    uint32_t invalidated_va, invalidated_bytes, forgotten;
    uint32_t vs_made;
    int created;
    WlD3d8Config cfg;
    uint32_t vertex_stride; // what wl_d3d8_vertex_stride answers
    WlD3d8Light light[8];   // SetLight's and LightEnable's (wl_d3d8_get_light answers them)
    uint32_t lights_on;
    uint32_t list[64], list_n; // wl_d3d8_draw_index_list's indices (the first 64) and count
} StubDevice;

extern StubDevice g_stub;
void stub_reset(void);

#endif
