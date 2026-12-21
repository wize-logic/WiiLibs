// SPDX-License-Identifier: MIT
// xbox/d3d8/device: the render states GX's pixel engine takes (depth, blending, the alpha test, culling, the
// colour mask, fog, the depth bias), the viewport and the scissor.
#include <math.h>
#include <string.h>

#include "xbox/d3d8/device/d3d8_internal.h"

static WlGxCompare compare(uint32_t d3dcmp) {
    // D3DCMP_NEVER 0x200 .. ALWAYS 0x207: GX's order (GX_NEVER .. GX_ALWAYS)
    return d3dcmp >= 0x200u && d3dcmp <= 0x207u ? (WlGxCompare)(d3dcmp - 0x200u) : WL_GX_ALWAYS;
}

// A D3DBLEND factor as GX's, false when GX has none like it. GX's colour factors are the other side's: a
// source's factor reads the destination's colour, a destination's the source's (man GXSetBlendMode).
static bool blend_factor(uint32_t f, bool source, WlGxBlendFactor *out) {
    switch (f) {
    case D3D8_BLEND_ZERO: *out = WL_GX_BL_ZERO; return true;
    case D3D8_BLEND_ONE: *out = WL_GX_BL_ONE; return true;
    case D3D8_BLEND_SRCALPHA: *out = WL_GX_BL_SRCALPHA; return true;
    case D3D8_BLEND_INVSRCALPHA: *out = WL_GX_BL_INVSRCALPHA; return true;
    case D3D8_BLEND_DESTALPHA: *out = WL_GX_BL_DSTALPHA; return true;
    case D3D8_BLEND_INVDESTALPHA: *out = WL_GX_BL_INVDSTALPHA; return true;
    case D3D8_BLEND_SRCCOLOR: *out = WL_GX_BL_OTHERCLR; return !source;
    case D3D8_BLEND_INVSRCCOLOR: *out = WL_GX_BL_INVOTHERCLR; return !source;
    case D3D8_BLEND_DESTCOLOR: *out = WL_GX_BL_OTHERCLR; return source;
    case D3D8_BLEND_INVDESTCOLOR: *out = WL_GX_BL_INVOTHERCLR; return source;
    case D3D8_BLEND_SRCALPHASAT: *out = WL_GX_BL_SRCALPHA; return false; // (min(As, 1 - Ad): as As)
    default: *out = source ? WL_GX_BL_ONE : WL_GX_BL_ZERO; return false;
    }
}

// A pixel shader with a final combiner of its own does its fog itself: D3DRS_FOGENABLE then does nothing (XDK 3911:
// the fog is the final combiner's, which D3D makes only for a shader without one; xdk-research
// fixed-function-perf.md). Halo's model shaders are such (their fog was drawn as a black fog over everything).
static bool fog_on(const WlD3d8Device *dev) {
    return dev->rs[WL_D3D8_RS_FOGENABLE] != 0 &&
           !(dev->ps_on && (dev->rs[WL_D3D8_RS_PSFINALCOMBINERINPUTSABCD] != 0 ||
                            dev->rs[WL_D3D8_RS_PSFINALCOMBINERINPUTSEFG] != 0));
}

bool d3d8_fog_table(const WlD3d8Device *dev) {
    return fog_on(dev) && dev->rs[WL_D3D8_RS_FOGTABLEMODE] != D3D8_FOG_NONE;
}

// fog from the vertex's own factor (a pre-transformed vertex's specular alpha, a program's oFog): the table off
bool d3d8_fog_vertex(const WlD3d8Device *dev) {
    return fog_on(dev) && dev->rs[WL_D3D8_RS_FOGTABLEMODE] == D3D8_FOG_NONE;
}

// The depth's pull toward the eye in 0..1 of the depth buffer: D3DRS_ZBIAS v (0..16) is the polygon offset -v
// depth steps (XDK 3911 SetRenderState_ZBias: ZOFFSET -v, ZSLOPESCALE -v/4, the solid offset on: xdk-research
// depth-render-states.md finding 2); or the polygon offset states themselves. The slope term is not drawn.
float d3d8_depth_bias(WlD3d8Device *dev) {
    float steps = 0.0f;

    if (dev->rs[WL_D3D8_RS_ZBIAS] != 0) {
        steps = (float)(dev->rs[WL_D3D8_RS_ZBIAS] & 0xFFu);
        d3d8_unsupported(dev, D3D8_UNS_ZBIAS_SLOPE, dev->rs[WL_D3D8_RS_ZBIAS]);
    } else if (dev->rs[WL_D3D8_RS_SOLIDOFFSETENABLE] != 0) {
        float slope = d3d8_f(dev->rs[WL_D3D8_RS_POLYGONOFFSETZSLOPESCALE]);

        steps = -d3d8_f(dev->rs[WL_D3D8_RS_POLYGONOFFSETZOFFSET]);
        if (slope != 0.0f) {
            d3d8_unsupported(dev, D3D8_UNS_ZBIAS_SLOPE, dev->rs[WL_D3D8_RS_POLYGONOFFSETZSLOPESCALE]);
        }
    }
    if (!(steps == steps) || dev->zscale <= 0.0f) {
        return 0.0f;
    }
    return steps / dev->zscale;
}

static void fog_apply(WlD3d8Device *dev, bool perspective, float n, float f) {
    WlGxDirectFog fog;
    float start, end, density;
    uint8_t base = perspective ? 0u : 8u;

    if (!d3d8_fog_table(dev)) {
        wl_gx_direct_fog(NULL);
        return;
    }
    start = d3d8_f(dev->rs[WL_D3D8_RS_FOGSTART]);
    end = d3d8_f(dev->rs[WL_D3D8_RS_FOGEND]);
    density = d3d8_f(dev->rs[WL_D3D8_RS_FOGDENSITY]);
    memset(&fog, 0, sizeof fog);
    // D3DFOG_EXP's 1 - e^(-d z) is GX's 1 - 2^(-8 z / end) for end = 8 ln 2 / d, EXP2's 1 - e^(-(d z)^2) GX's
    // 1 - 2^(-8 (z / end)^2) for end = sqrt(8 ln 2) / d (man GXSetFog's equations)
    switch (dev->rs[WL_D3D8_RS_FOGTABLEMODE]) {
    case D3D8_FOG_EXP:
        fog.type = (uint8_t)(base + WL_GX_FOG_PERSP_EXP);
        fog.start = 0.0f;
        fog.end = density > 0.0f ? 5.5451774f / density : 1e30f;
        break;
    case D3D8_FOG_EXP2:
        fog.type = (uint8_t)(base + WL_GX_FOG_PERSP_EXP2);
        fog.start = 0.0f;
        fog.end = density > 0.0f ? 2.3548200f / density : 1e30f;
        break;
    default:
        fog.type = (uint8_t)(base + WL_GX_FOG_PERSP_LIN);
        fog.start = start;
        fog.end = end;
        break;
    }
    fog.near = n;
    fog.far = f;
    fog.rgba = d3d8_gx_rgba(dev->rs[WL_D3D8_RS_FOGCOLOR]);
    wl_gx_direct_fog(&fog);
}

void d3d8_raster_apply(WlD3d8Device *dev, bool perspective_fog, float fog_near, float fog_far) {
    const uint32_t *rs = dev->rs;
    bool ztest = rs[WL_D3D8_RS_ZENABLE] != D3D8_ZB_FALSE && dev->has_depth;
    bool atest = rs[WL_D3D8_RS_ALPHATESTENABLE] != 0;
    uint32_t mask = rs[WL_D3D8_RS_COLORWRITEENABLE], rgb = mask & 0x00010101u;

    if (rs[WL_D3D8_RS_ZENABLE] == D3D8_ZB_USEW) {
        d3d8_unsupported(dev, D3D8_UNS_ZBUFFER_W, rs[WL_D3D8_RS_ZENABLE]);
    }
    wl_gx_direct_zmode(ztest, compare(rs[WL_D3D8_RS_ZFUNC]), ztest && rs[WL_D3D8_RS_ZWRITEENABLE] != 0);
    // (an alpha-tested pixel that fails writes no depth: the test before the depth's)
    wl_gx_direct_zcompare_early(!atest);
    if (atest) {
        wl_gx_direct_alpha_compare(compare(rs[WL_D3D8_RS_ALPHAFUNC]), (uint8_t)rs[WL_D3D8_RS_ALPHAREF]);
    } else {
        wl_gx_direct_alpha_compare(WL_GX_ALWAYS, 0);
    }
    if (rs[WL_D3D8_RS_LOGICOP] >= D3D8_LOGICOP_CLEAR && rs[WL_D3D8_RS_LOGICOP] <= D3D8_LOGICOP_CLEAR + 15u) {
        // D3DLOGICOP_* are GL's 0x1500.. in GX's order (GX.pdf Table 11-3)
        wl_gx_direct_blend_ex(WL_GX_BM_LOGIC, WL_GX_BL_ONE, WL_GX_BL_ZERO,
                              (WlGxLogicOp)(rs[WL_D3D8_RS_LOGICOP] - D3D8_LOGICOP_CLEAR));
    } else if (rs[WL_D3D8_RS_ALPHABLENDENABLE] != 0) {
        WlGxBlendFactor src, dst;
        bool ok = blend_factor(rs[WL_D3D8_RS_SRCBLEND], true, &src);

        ok = blend_factor(rs[WL_D3D8_RS_DESTBLEND], false, &dst) && ok;
        if (!ok) {
            d3d8_unsupported(dev, D3D8_UNS_BLEND_FACTOR, rs[WL_D3D8_RS_SRCBLEND] << 16 | (rs[WL_D3D8_RS_DESTBLEND] & 0xFFFFu));
        }
        switch (rs[WL_D3D8_RS_BLENDOP]) {
        case D3D8_BLENDOP_ADD:
            wl_gx_direct_blend(WL_GX_BM_BLEND, src, dst);
            break;
        case D3D8_BLENDOP_REVSUBTRACT:
            // (destination minus source: GX's subtract, which takes no factors)
            if (rs[WL_D3D8_RS_SRCBLEND] != D3D8_BLEND_ONE || rs[WL_D3D8_RS_DESTBLEND] != D3D8_BLEND_ONE) {
                d3d8_unsupported(dev, D3D8_UNS_BLEND_OP, rs[WL_D3D8_RS_BLENDOP]);
            }
            wl_gx_direct_blend(WL_GX_BM_SUBTRACT, WL_GX_BL_ONE, WL_GX_BL_ONE);
            break;
        default:
            d3d8_unsupported(dev, D3D8_UNS_BLEND_OP, rs[WL_D3D8_RS_BLENDOP]);
            wl_gx_direct_blend(WL_GX_BM_BLEND, src, dst);
            break;
        }
    } else {
        wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    }
    if (rgb != 0 && rgb != 0x00010101u) {
        d3d8_unsupported(dev, D3D8_UNS_COLOR_MASK, mask);
    }
    wl_gx_direct_color_update(rgb != 0, (mask & 0x01000000u) != 0);
    switch (rs[WL_D3D8_RS_CULLMODE]) {
    // the winding on the screen (y down): GX's front face clockwise
    case D3D8_CULL_CW: wl_gx_direct_cull(WL_GX_CULL_FRONT); break;
    case D3D8_CULL_CCW: wl_gx_direct_cull(WL_GX_CULL_BACK); break;
    default: wl_gx_direct_cull(WL_GX_CULL_NONE); break;
    }
    // (the stencil: stencil.c's depth layers, set after these states)
    if (rs[WL_D3D8_RS_FILLMODE] != D3D8_FILL_SOLID) {
        d3d8_unsupported(dev, D3D8_UNS_FILL_MODE, rs[WL_D3D8_RS_FILLMODE]);
    }
    if (rs[WL_D3D8_RS_SHADEMODE] != D3D8_SHADE_GOURAUD) {
        d3d8_unsupported(dev, D3D8_UNS_FLAT_SHADE, rs[WL_D3D8_RS_SHADEMODE]);
    }
    wl_gx_direct_dither(rs[WL_D3D8_RS_DITHERENABLE] != 0);
    fog_apply(dev, perspective_fog, fog_near, fog_far);
}

// The viewport: D3D's (the transform unit maps clip space into it: the NV2A's border of 0.53125 pixel in)
// or the whole back buffer (vertices already in its pixels); and the scissor, the viewport within the
// back buffer and SetScissors' rectangle. A picture drawn narrow maps both into its columns.
void d3d8_view_apply(WlD3d8Device *dev, bool whole) {
    float x = 0.0f, y = 0.0f, w = (float)dev->cfg.width, h = (float)dev->cfg.height;
    float k = dev->narrow ? (float)dev->narrow_w / (float)dev->cfg.width : 1.0f;
    float ox = dev->narrow ? (float)dev->narrow_x : 0.0f;
    int x0 = (int)dev->vp.x, y0 = (int)dev->vp.y, x1 = x0 + (int)dev->vp.width, y1 = y0 + (int)dev->vp.height;

    if (!whole) {
        x = (float)dev->vp.x + 0.53125f;
        y = (float)dev->vp.y + 0.53125f;
        w = (float)dev->vp.width;
        h = (float)dev->vp.height;
    }
    wl_gx_direct_viewport(ox + x * k, y, w * k, h);
    if (dev->scissor_count != 0) {
        const int32_t *r = dev->scissor[0];

        x0 = r[0] > x0 ? r[0] : x0;
        y0 = r[1] > y0 ? r[1] : y0;
        x1 = r[2] < x1 ? r[2] : x1;
        y1 = r[3] < y1 ? r[3] : y1;
    }
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > (int)dev->cfg.width ? (int)dev->cfg.width : x1;
    y1 = y1 > (int)dev->cfg.height ? (int)dev->cfg.height : y1;
    if (x1 <= x0 || y1 <= y0) {
        // (nothing: a scissor of one pixel off the back buffer's corner draws nothing seen)
        x0 = 0, y0 = (int)dev->cfg.height, x1 = 1, y1 = y0 + 1;
    }
    x0 = d3d8_efb_x(dev, x0);
    x1 = d3d8_efb_x(dev, x1);
    wl_gx_direct_scissor((uint32_t)x0, (uint32_t)y0, (uint32_t)(x1 - x0), (uint32_t)(y1 - y0));
}
