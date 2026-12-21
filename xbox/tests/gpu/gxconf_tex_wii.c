// SPDX-License-Identifier: MIT
// The raw path of the GX texture conformance cases (gxconf_tex.h): what wl/platform's GX layer cannot express, drawn
// and copied straight through libogc on the console. Each call sets every piece of GX state its draw reads (vertex
// format 6, which wl/platform does not use, one texture generator a coordinate, one TEV stage, the indirect stage),
// and forgets wl/platform's shadow of GX's state after, so the layer's next draw sets its own again.
#include "xbox/tests/gpu/gxconf_tex.h"

#include <gccore.h>
#include <string.h>

#include "wl/platform/platform.h"
#include "wl/platform/wii/gx_wii_internal.h"
#include "wl/platform/wii/sdk_wii.h"

#define RAW_FORMAT GX_VTXFMT6
// the TLUT the raw path loads its palettes into (wl/platform's slots 0..15 are 256 entries each)
#define RAW_TLUT GX_TLUT15

static void tex_object(const WltGxTexRaw *t, GXTexObj *obj) {
    static const u8 wrap[3] = {GX_CLAMP, GX_REPEAT, GX_MIRROR};
    bool ci = t->format == WLT_TF_C4 || t->format == WLT_TF_C8 || t->format == WLT_TF_C14X2;

    if (ci) {
        GXTlutObj tlut;

        GX_InitTlutObj(&tlut, (void *)t->tlut, t->tlut_format, t->tlut_count);
        GX_LoadTlut(&tlut, RAW_TLUT);
        wl_gx_wii_tlut_forget(RAW_TLUT);
        GX_InitTexObjCI(obj, (void *)t->image, t->width, t->height, t->format, wrap[t->wrap_s % 3u], wrap[t->wrap_t % 3u],
                        t->mips > 1u ? GX_TRUE : GX_FALSE, RAW_TLUT);
    } else {
        GX_InitTexObj(obj, (void *)t->image, t->width, t->height, t->format, wrap[t->wrap_s % 3u], wrap[t->wrap_t % 3u],
                      t->mips > 1u ? GX_TRUE : GX_FALSE);
    }
    GX_InitTexObjLOD(obj, t->min_filter, t->mag_filter, t->min_lod, t->max_lod, t->lod_bias,
                     t->bias_clamp ? GX_TRUE : GX_FALSE, t->edge_lod ? GX_TRUE : GX_FALSE, t->max_aniso);
}

void wlt_gxtex_raw_draw(const WltGxTexRaw *tex, const WltGxIndRaw *ind, bool alpha, const float projection[4][4],
                        const float (*v)[6], unsigned n) {
    Mtx44 p;
    Mtx identity;
    GXTexObj obj, ind_obj;
    unsigned i, r, c;

    for (r = 0; r < 4; r++) {
        for (c = 0; c < 4; c++) {
            p[r][c] = projection[r][c];
        }
    }
    GX_LoadProjectionMtx(p, GX_ORTHOGRAPHIC);
    guMtxIdentity(identity);
    GX_LoadPosMtxImm(identity, GX_PNMTX0);
    GX_SetCurrentMtx(GX_PNMTX0);
    GX_LoadTexMtxImm(identity, GX_IDENTITY, GX_MTX2x4);
    GX_SetViewport(0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 1.0f);
    GX_SetScissor(0, 0, 640, 480);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetZMode(GX_TRUE, GX_ALWAYS, GX_TRUE);
    GX_SetZCompLoc(GX_TRUE);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetAlphaUpdate(GX_TRUE);

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX1, GX_DIRECT);
    GX_SetVtxAttrFmt(RAW_FORMAT, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(RAW_FORMAT, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GX_SetVtxAttrFmt(RAW_FORMAT, GX_VA_TEX1, GX_TEX_ST, GX_F32, 0);
    GX_SetNumChans(0);
    GX_SetNumTexGens(2);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GX_SetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX1, GX_IDENTITY);

    tex_object(tex, &obj);
    GX_LoadTexObj(&obj, GX_TEXMAP0);
    GX_SetNumTevStages(1);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, alpha ? GX_CC_TEXA : GX_CC_TEXC);
    GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
    GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevSwapModeTable(GX_TEV_SWAP0, GX_CH_RED, GX_CH_GREEN, GX_CH_BLUE, GX_CH_ALPHA);
    if (ind != NULL) {
        f32 m[2][3];

        for (r = 0; r < 2; r++) {
            for (c = 0; c < 3; c++) {
                m[r][c] = ind->m[r][c];
            }
        }
        tex_object(&ind->map, &ind_obj);
        GX_LoadTexObj(&ind_obj, GX_TEXMAP1);
        GX_SetNumIndStages(1);
        GX_SetIndTexOrder(GX_INDTEXSTAGE0, GX_TEXCOORD1, GX_TEXMAP1);
        GX_SetIndTexCoordScale(GX_INDTEXSTAGE0, GX_ITS_1, GX_ITS_1);
        GX_SetIndTexMatrix(ind->matrix, m, ind->scale_exp);
        GX_SetTevIndirect(GX_TEVSTAGE0, GX_INDTEXSTAGE0, ind->format, ind->bias, ind->matrix, ind->wrap_s, ind->wrap_t,
                          GX_FALSE, GX_FALSE, GX_ITBA_OFF);
    } else {
        GX_SetNumIndStages(0);
        GX_SetTevDirect(GX_TEVSTAGE0);
    }
    GX_InvalidateTexAll();
    GX_Begin(GX_TRIANGLES, RAW_FORMAT, (u16)n);
    for (i = 0; i < n; i++) {
        GX_Position3f32(v[i][0], v[i][1], -0.5f);
        GX_TexCoord2f32(v[i][2], v[i][3]);
        GX_TexCoord2f32(v[i][4], v[i][5]);
    }
    GX_End();
    GX_SetNumIndStages(0);
    GX_SetTevDirect(GX_TEVSTAGE0);
    wl_gx_wii_note_commands();
    wl_gx_invalidate_shadow();
}

void wlt_gxtex_raw_copy(int x, int y, int w, int h, uint8_t format, bool box, void *dst, uint32_t bytes) {
    wl_gpu_buffer_invalidate(dst, bytes);
    wl_gx_wii_copy_filter(false);
    GX_SetTexCopySrc((u16)x, (u16)y, (u16)w, (u16)h);
    GX_SetTexCopyDst((u16)(box ? w / 2 : w), (u16)(box ? h / 2 : h), format, box ? GX_TRUE : GX_FALSE);
    GX_CopyTex(dst, GX_FALSE);
    GX_PixModeSync();
    wl_gx_wii_copy_filter(true);
    GX_InvalidateTexAll();
    wl_gx_wii_note_commands();
    wl_gx_invalidate_shadow();
}

void wlt_gxtex_raw_display_copy(int x, int y, int w, int h, uint8_t gamma, void *dst, uint32_t bytes) {
    WlVideoInfo info;

    wl_platform_video_info(&info);
    wl_gpu_buffer_invalidate(dst, bytes);
    wl_gx_wii_copy_filter(false);
    GX_SetDispCopySrc((u16)x, (u16)y, (u16)w, (u16)h);
    GX_SetDispCopyDst((u16)w, (u16)h);
    GX_SetDispCopyYScale(1.0f);
    GX_SetDispCopyGamma(gamma);
    GX_CopyDisp(dst, GX_FALSE);
    GX_PixModeSync();
    // (the display copy as wl/platform sets it up: gx_wii.c's setup_copy)
    GX_SetDispCopySrc(0, 0, (u16)info.fb_width, (u16)info.efb_height);
    u32 xfb_h = wl_sdk_gx_disp_copy_y_scale((u16)info.efb_height, (u16)info.xfb_height);
    GX_SetDispCopyDst((u16)info.fb_width, (u16)xfb_h);
    GX_SetDispCopyGamma(GX_GM_1_0);
    wl_gx_wii_copy_filter(true);
    wl_gx_wii_note_commands();
    wl_gx_invalidate_shadow();
}

void wlt_gxtex_raw_dither(bool on) {
    GX_SetDither(on ? GX_ENABLE : GX_DISABLE);
    wl_gx_wii_note_commands();
}
