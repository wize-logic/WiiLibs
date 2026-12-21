// SPDX-License-Identifier: MIT
// The transform unit's cases on the console (gxxf.h): the state through libogc (matrices loaded immediate or by
// index, the channels, the lights as GX_InitLight* stores them, the generators, the descriptor and formats, a
// point size of 4 pixels) and the vertices as the bytes GX's command processor reads, written one by one into
// the FIFO after a strip of eight vertices of zeros in their format (the transform unit's flush:
// gx_direct.h). After the points GX is drained (wl_gx_sync: a token and a timeout; GX_DrawDone once waited
// for ever on case 43's hang, which the hang watcher never saw: no token was outstanding) and its state put back
// as GXInit leaves it for what the cases touch; wl/platform's and the direct layer's shadows are marked unknown.
#include "xbox/tests/gpu/gxxf.h"

#include <ogc/cache.h>
#include <ogc/gx.h>
#include <string.h>

#include "wl/platform/gx_direct.h"
#include "wl/platform/platform.h"

#define XF_FORMAT GX_VTXFMT5

// the arrays the indexed loads read (written back before the loads, kept until GX has drawn)
static float g_matrices[WLT_XF_MAX_LOADS][12] __attribute__((aligned(32)));
static GXLightObj g_lights[WLT_XF_MAX_LIGHTS] __attribute__((aligned(32)));

void wlt_xf_point_size(unsigned sixths) {
    GX_SetPointSize((u8)sixths, GX_TO_ZERO);
}

static void light_init(GXLightObj *o, const WltXfLight *l) {
    GXColor c = {l->color[0], l->color[1], l->color[2], l->color[3]};

    GX_InitLightColor(o, c);
    GX_InitLightAttn(o, l->a[0], l->a[1], l->a[2], l->k[0], l->k[1], l->k[2]);
    GX_InitLightPos(o, l->pos[0], l->pos[1], l->pos[2]);
    // (libogc's GX_InitLightDir stores the direction negated: the register then holds dir)
    GX_InitLightDir(o, -l->dir[0], -l->dir[1], -l->dir[2]);
}

static void matrices(const WltXf *xf) {
    Mtx identity = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    bool indexed = false;
    unsigned i, j;

    GX_LoadTexMtxImm(identity, GX_IDENTITY, GX_MTX3x4);
    GX_LoadTexMtxImm(identity, GX_DTTIDENTITY, GX_MTX3x4);
    for (i = 0; i < xf->loads; i++) {
        if (xf->load[i].indexed && xf->load[i].kind == WLT_LOAD_NRM) {
            // (a normal matrix's element is its nine numbers, row by row: GXLoadNrmMtxIndx3x3)
            for (j = 0; j < 9u; j++) {
                g_matrices[i][j] = xf->load[i].m[j / 3u][j % 3u];
            }
            indexed = true;
        } else if (xf->load[i].indexed) {
            memcpy(g_matrices[i], xf->load[i].m, sizeof g_matrices[i]);
            indexed = true;
        }
    }
    for (j = 0; j < WLT_XF_MAX_LIGHTS; j++) {
        if (xf->lights_indexed & (1u << j)) {
            light_init(&g_lights[j], &xf->light[j]);
            indexed = true;
        }
    }
    if (indexed) {
        DCFlushRange(g_matrices, sizeof g_matrices);
        DCFlushRange(g_lights, sizeof g_lights);
        GX_SetArray(GX_POSMTXARRAY, g_matrices, sizeof g_matrices[0]);
        GX_SetArray(GX_NRMMTXARRAY, g_matrices, sizeof g_matrices[0]);
        GX_SetArray(GX_TEXMTXARRAY, g_matrices, sizeof g_matrices[0]);
        GX_SetArray(GX_LIGHTARRAY, g_lights, sizeof g_lights[0]);
        GX_InvVtxCache();
    }
    for (i = 0; i < xf->loads; i++) {
        const WltXfLoad *l = &xf->load[i];
        Mtx m;

        memcpy(m, l->m, sizeof m);
        switch (l->kind) {
        case WLT_LOAD_POS:
            if (l->indexed) {
                GX_LoadPosMtxIdx((u16)i, l->row);
            } else {
                GX_LoadPosMtxImm(m, l->row);
            }
            break;
        case WLT_LOAD_NRM:
            if (l->indexed) {
                GX_LoadNrmMtxIdx3x3((u16)i, l->row);
            } else {
                GX_LoadNrmMtxImm(m, l->row);
            }
            break;
        default:
            if (l->indexed) {
                GX_LoadTexMtxIdx((u16)i, l->row, l->kind == WLT_LOAD_TEX2 ? GX_MTX2x4 : GX_MTX3x4);
            } else {
                GX_LoadTexMtxImm(m, l->row, l->kind == WLT_LOAD_TEX2 ? GX_MTX2x4 : GX_MTX3x4);
            }
            break;
        }
    }
    for (j = 0; j < WLT_XF_MAX_LIGHTS; j++) {
        if (!(xf->lights & (1u << j))) {
            continue;
        }
        if (xf->lights_indexed & (1u << j)) {
            GX_LoadLightObjIdx(j, (u8)(GX_LIGHT0 << j));
        } else {
            GXLightObj o;

            light_init(&o, &xf->light[j]);
            GX_LoadLightObj(&o, (u8)(GX_LIGHT0 << j));
        }
    }
}

static void projection(const WltXf *xf) {
    Mtx44 p;

    memset(p, 0, sizeof p);
    p[0][0] = xf->proj[0];
    p[1][1] = xf->proj[2];
    p[2][2] = xf->proj[4];
    p[2][3] = xf->proj[5];
    if (xf->ortho) {
        p[0][3] = xf->proj[1];
        p[1][3] = xf->proj[3];
        p[3][3] = 1.0f;
    } else {
        p[0][2] = xf->proj[1];
        p[1][2] = xf->proj[3];
        p[3][2] = -1.0f;
    }
    GX_LoadProjectionMtx(p, xf->ortho ? GX_ORTHOGRAPHIC : GX_PERSPECTIVE);
    GX_SetViewport(xf->viewport[0], xf->viewport[1], xf->viewport[2], xf->viewport[3], xf->viewport[4],
                   xf->viewport[5]);
}

static void channels(const WltXf *xf) {
    unsigned ch;

    GX_SetNumChans(xf->num_chans);
    for (ch = 0; ch < 4u; ch++) {
        const WltXfChan *c = &xf->chan[ch];

        GX_SetChanCtrl((s32)ch, c->enable ? GX_ENABLE : GX_DISABLE, c->amb_src, c->mat_src, c->lights, c->diffuse,
                       c->attn);
    }
    for (ch = 0; ch < 2u; ch++) {
        GXColor amb = {xf->amb[ch][0], xf->amb[ch][1], xf->amb[ch][2], xf->amb[ch][3]};
        GXColor mat = {xf->mat[ch][0], xf->mat[ch][1], xf->mat[ch][2], xf->mat[ch][3]};

        GX_SetChanAmbColor(ch == 0 ? GX_COLOR0A0 : GX_COLOR1A1, amb);
        GX_SetChanMatColor(ch == 0 ? GX_COLOR0A0 : GX_COLOR1A1, mat);
    }
}

static void texgens(const WltXf *xf) {
    unsigned n;

    GX_SetNumTexGens(xf->num_texgens);
    for (n = 0; n < 8u; n++) {
        const WltXfTexGen *g = &xf->texgen[n];

        GX_SetTexCoordGen2((u16)n, g->type, g->src, g->mtx, g->normalize ? GX_TRUE : GX_FALSE, g->post);
    }
}

static void descriptor(const WltXf *xf) {
    unsigned a;

    GX_ClearVtxDesc();
    for (a = 0; a <= WL_GX_VA_TEX7; a++) {
        const WltXfAttr *at = &xf->attr[a];
        unsigned attr = a;

        if (at->input == WL_GX_IN_NONE) {
            continue;
        }
        if (a == WL_GX_VA_NRM && at->count != WLT_NRM_XYZ) {
            attr = GX_VA_NBT;
        }
        GX_SetVtxDesc((u8)attr, at->input);
        if (a >= WL_GX_VA_POS) {
            wl_gx_direct_vertex_format(XF_FORMAT, attr, at->count, at->type, at->frac);
        }
        if (at->input != WL_GX_IN_DIRECT && at->array != NULL) {
            GX_SetArray(a, (void *)at->array, (u8)at->stride);
        }
    }
    GX_InvVtxCache();
}

// GXInit's state for what the cases touch
static void restore(void) {
    static const GXColor black = {0, 0, 0, 0}, white = {255, 255, 255, 255};
    Mtx identity = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    unsigned n;

    GX_SetCurrentMtx(GX_PNMTX0);
    GX_LoadPosMtxImm(identity, GX_PNMTX0);
    GX_LoadNrmMtxImm(identity, GX_PNMTX0);
    GX_LoadTexMtxImm(identity, GX_IDENTITY, GX_MTX3x4);
    GX_LoadTexMtxImm(identity, GX_DTTIDENTITY, GX_MTX3x4);
    GX_ClearVtxDesc();
    GX_SetNumChans(1);
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    GX_SetChanCtrl(GX_COLOR1A1, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    GX_SetChanAmbColor(GX_COLOR0A0, black);
    GX_SetChanAmbColor(GX_COLOR1A1, black);
    GX_SetChanMatColor(GX_COLOR0A0, white);
    GX_SetChanMatColor(GX_COLOR1A1, white);
    GX_SetNumTexGens(1);
    for (n = 0; n < 8u; n++) {
        GX_SetTexCoordGen2((u16)n, GX_TG_MTX2x4, GX_TG_TEX0 + n, GX_IDENTITY, GX_FALSE, GX_DTTIDENTITY);
    }
    GX_SetPointSize(6, GX_TO_ONE);
    GX_InvVtxCache();
    wl_gx_invalidate_shadow();
    wl_gx_direct_begin();
}

void wlt_xf_draw(const WltXf *xf, const uint8_t *bytes, uint32_t n, unsigned variant) {
    uint32_t vb = wlt_xf_vertex_bytes(xf), i;

    (void)variant;
    if (vb == 0u || n == 0u || n > 0xFFFFu) {
        return;
    }
    wlt_xf_common_state(xf);
    // (the direct layer's flush owed by that state taken now, under the descriptor before the case's: the case
    // sends its own below, in its own format, whatever GX_GetVtxDescv says of an NBT normal)
    (void)wl_gx_direct_flush_pending(XF_FORMAT);
    projection(xf);
    matrices(xf);
    GX_SetCurrentMtx(xf->current);
    channels(xf);
    texgens(xf);
    descriptor(xf);
    GX_SetPointSize(24, GX_TO_ZERO);
    // (the transform unit's flush: eight vertices of zeros, one point that draws nothing)
    GX_Begin(GX_TRIANGLESTRIP, XF_FORMAT, 8);
    for (i = 0; i < 8u * vb; i++) {
        wgPipe->U8 = 0;
    }
    GX_End();
    wl_gx_direct_begin_format(GX_POINTS, XF_FORMAT, (u16)n);
    for (i = 0; i < n * vb; i++) {
        wgPipe->U8 = bytes[i];
    }
    GX_End();
    (void)wl_gx_sync(); // (a hang: the run's own wl_gx_sync after the case times out too, and the GPU is reset)
    restore();
}
