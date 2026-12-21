// SPDX-License-Identifier: MIT
// xbox/d3d8/device: the fixed function's vertex work beyond the transform: vertex blending, lighting, and the
// texture coordinates (generated or the vertex's, the texture transform). Direct3D 8's rules (the D3D8 SDK's
// "Mathematics of Lighting", "Vertex Blending", "Texture Coordinate Processing"; the values XDK 3911
// D3D8Types.h's: D3DLIGHT_*, D3DMCS_*, D3DVBF_*, D3DTSS_TCI_*, D3DTTFF_*), in camera space (world x view).
//  - Vertex blending (D3DRS_VERTEXBLEND: 1, 3, 5 weights for 2, 3, 4 matrices, the last 1 minus the others; the
//    Xbox's 2, 4, 6 as many weights as matrices): positions and normals blended by WORLD..WORLD3 on the processor,
//    then written back in WORLD's object space, so the draw goes on as an unblended one (GX's transform unit or
//    the processor's).
//  - Lighting: GX's lights when they give the same (the transform unit's draw, directional lights only, at most
//    five, no specular, the material's colours rather than the vertex's, each light's colour times the
//    material's within 0..1): channel COLOR0 lit, its ambient Me + Ma (Ga + sum La), each light Md Ld, the
//    material register white with the material's alpha. Else the processor lights each vertex (points with
//    their range and attenuation, spots with their cone, specular by the half vector, LOCALVIEWER, the
//    material sources) into its diffuse and specular colours (logged once).
//  - Texture coordinates: D3DTSS_TCI_CAMERASPACENORMAL, CAMERASPACEPOSITION, CAMERASPACEREFLECTIONVECTOR (R = 2
//    (E.N) N - E, E toward the eye), OBJECT (the position as sent) and SPHERE (OpenGL's sphere map of the
//    reflection vector, z toward the eye, logged once) made per vertex, then the texture transform
//    (D3DTTFF_COUNTn: the vector by D3DTS_TEXTUREn; PROJECTED's divide not made, counted).
#include <math.h>
#include <string.h>

#include "xbox/d3d8/device/d3d8_internal.h"

enum { D3D8_LIGHT_POINT = 1, D3D8_LIGHT_SPOT = 2, D3D8_LIGHT_DIRECTIONAL = 3 };
enum { D3D8_MCS_MATERIAL = 0, D3D8_MCS_COLOR1 = 1, D3D8_MCS_COLOR2 = 2 };
enum {
    D3D8_TCI_CAMERASPACENORMAL = 0x10000, D3D8_TCI_CAMERASPACEPOSITION = 0x20000,
    D3D8_TCI_CAMERASPACEREFLECTIONVECTOR = 0x30000, D3D8_TCI_OBJECT = 0x40000, D3D8_TCI_SPHERE = 0x50000
};

// ---- matrices (row-major, row vectors: v' = v M) -----------------------------------------------------------

static void mul4(const float *a, const float *b, float *out) {
    float t[16];
    unsigned r, c;

    for (r = 0; r < 4; r++) {
        for (c = 0; c < 4; c++) {
            t[4 * r + c] = a[4 * r] * b[c] + a[4 * r + 1] * b[4 + c] + a[4 * r + 2] * b[8 + c] + a[4 * r + 3] * b[12 + c];
        }
    }
    memcpy(out, t, sizeof t);
}

static void upper3(const float *m, float *out) {
    unsigned r, c;

    for (r = 0; r < 3; r++) {
        for (c = 0; c < 3; c++) {
            out[3 * r + c] = m[4 * r + c];
        }
    }
}

static bool inverse3(const float *m, float *out) {
    float c0 = m[4] * m[8] - m[5] * m[7], c1 = m[5] * m[6] - m[3] * m[8], c2 = m[3] * m[7] - m[4] * m[6];
    float det = m[0] * c0 + m[1] * c1 + m[2] * c2, k;

    if (!(fabsf(det) > 1e-30f)) {
        return false;
    }
    k = 1.0f / det;
    out[0] = c0 * k;
    out[1] = (m[2] * m[7] - m[1] * m[8]) * k;
    out[2] = (m[1] * m[5] - m[2] * m[4]) * k;
    out[3] = c1 * k;
    out[4] = (m[0] * m[8] - m[2] * m[6]) * k;
    out[5] = (m[2] * m[3] - m[0] * m[5]) * k;
    out[6] = c2 * k;
    out[7] = (m[1] * m[6] - m[0] * m[7]) * k;
    out[8] = (m[0] * m[4] - m[1] * m[3]) * k;
    return true;
}

static void transpose3(const float *m, float *out) {
    float t[9];
    unsigned r, c;

    for (r = 0; r < 3; r++) {
        for (c = 0; c < 3; c++) {
            t[3 * r + c] = m[3 * c + r];
        }
    }
    memcpy(out, t, sizeof t);
}

// the normals' matrix of m (row vectors: n' = n (m3^-1)^T), m3 itself when it has no inverse
static void normal_matrix(const float *m, float *out) {
    float m3[9], inv[9];

    upper3(m, m3);
    if (inverse3(m3, inv)) {
        transpose3(inv, out);
    } else {
        memcpy(out, m3, sizeof m3);
    }
}

// an affine matrix's inverse (its 3x3 inverted, the translation moved back); false: none
static bool inverse_affine(const float *m, float *out) {
    float m3[9], inv[9];
    unsigned r, c;

    upper3(m, m3);
    if (!inverse3(m3, inv)) {
        return false;
    }
    memset(out, 0, 16u * sizeof(float));
    for (r = 0; r < 3; r++) {
        for (c = 0; c < 3; c++) {
            out[4 * r + c] = inv[3 * r + c];
        }
    }
    for (c = 0; c < 3; c++) {
        out[12 + c] = -(m[12] * inv[c] + m[13] * inv[3 + c] + m[14] * inv[6 + c]);
    }
    out[15] = 1.0f;
    return true;
}

static void point(const float *p, const float *m, float *out) {
    unsigned c;

    for (c = 0; c < 3; c++) {
        out[c] = p[0] * m[c] + p[1] * m[4 + c] + p[2] * m[8 + c] + m[12 + c];
    }
}

static void vec3(const float *v, const float *m9, float *out) {
    float t[3];
    unsigned c;

    for (c = 0; c < 3; c++) {
        t[c] = v[0] * m9[c] + v[1] * m9[3 + c] + v[2] * m9[6 + c];
    }
    memcpy(out, t, sizeof t);
}

static float dot3(const float *a, const float *b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void normalize3(float *v) {
    float l = sqrtf(dot3(v, v));

    if (l > 1e-30f) {
        v[0] /= l;
        v[1] /= l;
        v[2] /= l;
    }
}

static bool has_reg(const D3d8Decl *decl, uint32_t reg) {
    return (decl->regs & (1u << reg)) != 0;
}

// ---- vertex blending ----------------------------------------------------------------------------------

static void blend(WlD3d8Device *dev, uint32_t m) {
    uint32_t vb = dev->rs[WL_D3D8_RS_VERTEXBLEND], mats, i, k;
    bool implicit = (vb & 1u) != 0;
    float inv0[16], w0n[9], nm[4][9];

    if (vb == 0 || vb > 6u) {
        if (vb != 0) {
            d3d8_unsupported(dev, D3D8_UNS_VERTEX_BLEND, vb);
        }
        return;
    }
    mats = implicit ? (vb + 3u) / 2u : vb / 2u + 1u;
    if (!inverse_affine(dev->transform[6], inv0)) {
        d3d8_unsupported(dev, D3D8_UNS_VERTEX_BLEND, 0x100u | vb);
        return;
    }
    for (k = 0; k < mats; k++) {
        normal_matrix(dev->transform[6 + k], nm[k]);
    }
    upper3(dev->transform[6], w0n);
    transpose3(w0n, w0n); // (back into WORLD's object space: n_w (W0_3)^T, as WORLD's normals' matrix undoes)
    for (i = 0; i < m; i++) {
        float (*in)[4] = dev->inputs[i];
        float pw[4] = {0, 0, 0, 0}, nw[3] = {0, 0, 0}, rest = 1.0f;

        for (k = 0; k < mats; k++) {
            const float *w = dev->transform[6 + k];
            float wt = implicit && k + 1u == mats ? rest : in[D3D8_VSDE_BLENDWEIGHT][k], p[3], n[3];

            rest -= wt;
            point(in[D3D8_VSDE_POSITION], w, p);
            vec3(in[D3D8_VSDE_NORMAL], nm[k], n);
            pw[0] += wt * p[0];
            pw[1] += wt * p[1];
            pw[2] += wt * p[2];
            pw[3] += wt * (w[3] * in[D3D8_VSDE_POSITION][0] + w[7] * in[D3D8_VSDE_POSITION][1] +
                           w[11] * in[D3D8_VSDE_POSITION][2] + w[15]);
            nw[0] += wt * n[0];
            nw[1] += wt * n[1];
            nw[2] += wt * n[2];
        }
        if (fabsf(pw[3]) > 1e-20f) {
            // (the blend's w divided out: the same point once projected)
            pw[0] /= pw[3];
            pw[1] /= pw[3];
            pw[2] /= pw[3];
        }
        point(pw, inv0, in[D3D8_VSDE_POSITION]);
        in[D3D8_VSDE_POSITION][3] = 1.0f;
        vec3(nw, w0n, in[D3D8_VSDE_NORMAL]);
    }
}

// ---- lighting -----------------------------------------------------------------------------------------

static void argb_floats(uint32_t argb, float *out) {
    out[0] = (float)((argb >> 16) & 0xFFu) / 255.0f;
    out[1] = (float)((argb >> 8) & 0xFFu) / 255.0f;
    out[2] = (float)(argb & 0xFFu) / 255.0f;
    out[3] = (float)(argb >> 24) / 255.0f;
}

// a material colour by its source (D3DMCS_*): the material's, or the vertex's colour when it has it
static const float *source(const WlD3d8Device *dev, const D3d8Decl *decl, const float (*in)[4], WlD3d8Rs rs,
                           const float *material) {
    uint32_t s = dev->rs[WL_D3D8_RS_COLORVERTEX] != 0 ? dev->rs[rs] : D3D8_MCS_MATERIAL;

    if (s == D3D8_MCS_COLOR1 && has_reg(decl, D3D8_VSDE_DIFFUSE)) {
        return in[D3D8_VSDE_DIFFUSE];
    }
    if (s == D3D8_MCS_COLOR2 && has_reg(decl, D3D8_VSDE_SPECULAR)) {
        return in[D3D8_VSDE_SPECULAR];
    }
    return material;
}

// the camera-space light of each enabled light (direction toward the light for a directional one)
typedef struct Lamp {
    const WlD3d8Light *l;
    float pos[3], dir[3]; // camera space: a point's position; the direction it shines (unit)
    float cos_theta, cos_phi;
} Lamp;

static uint32_t lamps_of(const WlD3d8Device *dev, Lamp *lamps) {
    const float *view = dev->transform[0];
    float v3[9];
    uint32_t i, n = 0;

    upper3(view, v3);
    for (i = 0; i < 8u; i++) {
        const WlD3d8Light *l = &dev->lights[i];
        Lamp *a = &lamps[n];

        if (!(dev->lights_on & (1u << i)) || l->type < D3D8_LIGHT_POINT || l->type > D3D8_LIGHT_DIRECTIONAL) {
            continue;
        }
        a->l = l;
        point(l->position, view, a->pos);
        vec3(l->direction, v3, a->dir);
        normalize3(a->dir);
        a->cos_theta = cosf(l->theta * 0.5f);
        a->cos_phi = cosf(l->phi * 0.5f);
        n++;
    }
    return n;
}

static void light_vertex(const WlD3d8Device *dev, const D3d8Decl *decl, float (*in)[4], const Lamp *lamps, uint32_t n) {
    const WlD3d8Material *mat = &dev->material;
    const float *md = source(dev, decl, (const float (*)[4])in, WL_D3D8_RS_DIFFUSEMATERIALSOURCE, mat->diffuse);
    const float *ma = source(dev, decl, (const float (*)[4])in, WL_D3D8_RS_AMBIENTMATERIALSOURCE, mat->ambient);
    const float *ms = source(dev, decl, (const float (*)[4])in, WL_D3D8_RS_SPECULARMATERIALSOURCE, mat->specular);
    const float *me = source(dev, decl, (const float (*)[4])in, WL_D3D8_RS_EMISSIVEMATERIALSOURCE, mat->emissive);
    bool specular = dev->rs[WL_D3D8_RS_SPECULARENABLE] != 0, local = dev->rs[WL_D3D8_RS_LOCALVIEWER] != 0;
    float p[3], nrm[3] = {0, 0, 0}, amb[3] = {0, 0, 0}, dif[3] = {0, 0, 0}, spe[3] = {0, 0, 0}, ga[4], eye[3];
    float out_d[4], out_s[4];
    uint32_t i, c;

    point(in[D3D8_VSDE_POSITION], dev->x.wv, p);
    if (has_reg(decl, D3D8_VSDE_NORMAL)) {
        vec3(in[D3D8_VSDE_NORMAL], dev->x.nwv, nrm);
        if (dev->rs[WL_D3D8_RS_NORMALIZENORMALS] != 0) {
            normalize3(nrm);
        }
    }
    if (local) {
        eye[0] = -p[0];
        eye[1] = -p[1];
        eye[2] = -p[2];
        normalize3(eye);
    } else {
        eye[0] = 0.0f;
        eye[1] = 0.0f;
        eye[2] = -1.0f;
    }
    for (i = 0; i < n; i++) {
        const WlD3d8Light *l = lamps[i].l;
        float ld[3], att = 1.0f, spot = 1.0f, ndl, k;

        if (l->type == D3D8_LIGHT_DIRECTIONAL) {
            ld[0] = -lamps[i].dir[0];
            ld[1] = -lamps[i].dir[1];
            ld[2] = -lamps[i].dir[2];
        } else {
            float dist, den;

            ld[0] = lamps[i].pos[0] - p[0];
            ld[1] = lamps[i].pos[1] - p[1];
            ld[2] = lamps[i].pos[2] - p[2];
            dist = sqrtf(dot3(ld, ld));
            if (dist > l->range) {
                continue;
            }
            normalize3(ld);
            den = l->attenuation0 + l->attenuation1 * dist + l->attenuation2 * dist * dist;
            att = den > 1e-20f ? 1.0f / den : 1.0f;
            if (l->type == D3D8_LIGHT_SPOT) {
                float rho = -dot3(ld, lamps[i].dir);

                if (rho <= lamps[i].cos_phi) {
                    spot = 0.0f;
                } else if (rho <= lamps[i].cos_theta) {
                    float span = lamps[i].cos_theta - lamps[i].cos_phi;

                    spot = span > 1e-20f ? (rho - lamps[i].cos_phi) / span : 1.0f;
                    spot = l->falloff == 1.0f ? spot : powf(spot, l->falloff);
                }
            }
        }
        k = att * spot;
        for (c = 0; c < 3; c++) {
            amb[c] += l->ambient[c] * k;
        }
        ndl = dot3(nrm, ld);
        if (!(ndl > 0.0f)) {
            continue;
        }
        for (c = 0; c < 3; c++) {
            dif[c] += l->diffuse[c] * ndl * k;
        }
        if (specular) {
            float h[3] = {ld[0] + eye[0], ld[1] + eye[1], ld[2] + eye[2]}, ndh;

            normalize3(h);
            ndh = dot3(nrm, h);
            if (ndh > 0.0f) {
                float sp = powf(ndh, mat->power) * k;

                for (c = 0; c < 3; c++) {
                    spe[c] += l->specular[c] * sp;
                }
            }
        }
    }
    argb_floats(dev->rs[WL_D3D8_RS_AMBIENT], ga);
    for (c = 0; c < 3; c++) {
        out_d[c] = me[c] + ma[c] * (ga[c] + amb[c]) + md[c] * dif[c];
        out_s[c] = ms[c] * spe[c];
    }
    out_d[3] = md[3];
    out_s[3] = in[D3D8_VSDE_SPECULAR][3];
    memcpy(in[D3D8_VSDE_DIFFUSE], out_d, sizeof out_d);
    memcpy(in[D3D8_VSDE_SPECULAR], out_s, sizeof out_s);
}

static uint8_t byte01(float v) {
    return !(v > 0.0f) ? 0 : v >= 1.0f ? 255 : (uint8_t)(v * 255.0f + 0.5f);
}

// GX's lights for the draw, if they give what Direct3D does (see the top)
static bool gx_lights(WlD3d8Device *dev, const D3d8Decl *decl, const Lamp *lamps, uint32_t n, D3d8FfDraw *ff) {
    const WlD3d8Material *mat = &dev->material;
    WlGxDirectLighting *g = &ff->lighting;
    float ga[4], amb[3] = {0, 0, 0};
    uint32_t i, c, srcs[3] = {WL_D3D8_RS_DIFFUSEMATERIALSOURCE, WL_D3D8_RS_AMBIENTMATERIALSOURCE,
                              WL_D3D8_RS_EMISSIVEMATERIALSOURCE};

    if (n > 5u || dev->rs[WL_D3D8_RS_SPECULARENABLE] != 0 || dev->rs[WL_D3D8_RS_VERTEXBLEND] != 0) {
        return false;
    }
    for (i = 0; i < 3u && dev->rs[WL_D3D8_RS_COLORVERTEX] != 0; i++) {
        uint32_t s = dev->rs[srcs[i]];

        if ((s == D3D8_MCS_COLOR1 && has_reg(decl, D3D8_VSDE_DIFFUSE)) ||
            (s == D3D8_MCS_COLOR2 && has_reg(decl, D3D8_VSDE_SPECULAR))) {
            return false;
        }
    }
    memset(g, 0, sizeof *g);
    for (i = 0; i < n; i++) {
        const WlD3d8Light *l = lamps[i].l;
        float *dir = i == 0 ? g->direction[0] : g->extra_direction[i - 1u];
        uint8_t *col = i == 0 ? g->color[0] : g->extra_color[i - 1u];

        if (l->type != D3D8_LIGHT_DIRECTIONAL) {
            return false;
        }
        for (c = 0; c < 3; c++) {
            float v = l->diffuse[c] * mat->diffuse[c];

            if (v < 0.0f || v > 1.0f) {
                return false;
            }
            col[c] = byte01(v);
            dir[c] = -lamps[i].dir[c];
            amb[c] += l->ambient[c];
        }
        col[3] = 0xFFu;
        if (i != 0) {
            g->extra[0] |= (uint8_t)(1u << (i - 1u));
        }
    }
    argb_floats(dev->rs[WL_D3D8_RS_AMBIENT], ga);
    for (c = 0; c < 3; c++) {
        g->ambient[0][c] = byte01(mat->emissive[c] + mat->ambient[c] * (ga[c] + amb[c]));
    }
    g->ambient[0][3] = 0xFFu;
    g->clamped = 1u; // (Direct3D's max(0, N.L))
    // (row vectors n nwv: as GX's column-vector matrix, its transpose)
    for (i = 0; i < 3; i++) {
        for (c = 0; c < 3; c++) {
            g->normal_matrix[i][c] = dev->x.nwv[3 * c + i];
        }
    }
    ff->material = 0xFFFFFF00u | byte01(mat->diffuse[3]);
    return true;
}

void d3d8_ff_begin(WlD3d8Device *dev, uint32_t m, const D3d8Decl *decl, bool xf, D3d8FfDraw *ff) {
    Lamp lamps[8];
    uint32_t n = 0, i;

    memset(ff, 0, sizeof *ff);
    blend(dev, m);
    mul4(dev->transform[6], dev->transform[0], dev->x.wv);
    normal_matrix(dev->x.wv, dev->x.nwv);
    dev->x.wv_ok = true;
    if (dev->rs[WL_D3D8_RS_LIGHTING] == 0) {
        return;
    }
    if (dev->rs[WL_D3D8_RS_TWOSIDEDLIGHTING] != 0) {
        d3d8_differs(dev, D3D8_DIF_TWO_SIDED, 1);
    }
    n = lamps_of(dev, lamps);
    if (xf && gx_lights(dev, decl, lamps, n, ff)) {
        ff->gx_lit = true;
        return;
    }
    if (n != 0) {
        d3d8_differs(dev, D3D8_DIF_LIGHT_PROCESSOR, n);
    }
    for (i = 0; i < m; i++) {
        light_vertex(dev, decl, dev->inputs[i], lamps, n);
    }
}

void d3d8_ff_layout(const D3d8FfDraw *ff, WlGxDirectLayout *layout) {
    if (ff->gx_lit) {
        layout->lit = 1u;             // COLOR0 lit (its alpha the register's)
        layout->colors_register |= 1u; // colour 0 not sent: the material register
    }
}

void d3d8_ff_lighting(const D3d8FfDraw *ff) {
    if (ff->gx_lit) {
        wl_gx_direct_lighting(&ff->lighting);
        wl_gx_direct_material(0, ff->material);
    }
}

// ---- texture coordinates ------------------------------------------------------------------------------

// the source vector of a fixed-function stage's coordinate set (v[9 + set]): the components its type has, then
// 1, then 0s (a FLOAT2's (u, v, 1, 0), Direct3D's convention for the texture transform)
static void set_source(const D3d8Decl *decl, const float (*v)[4], uint32_t set, float *src) {
    uint32_t reg = D3D8_VSDE_TEXCOORD0 + (set & 3u), i, n = 2;

    for (i = 0; i < decl->count; i++) {
        if (decl->el[i].reg == reg) {
            n = (decl->el[i].type >> 4) & 0xFu;
        }
    }
    memcpy(src, v[reg], 4u * sizeof(float));
    if (n < 4u) {
        src[n] = 1.0f;
        for (i = n + 1u; i < 4u; i++) {
            src[i] = 0.0f;
        }
    }
}

// a generated coordinate (D3DTSS_TCI_*) of vertex v, false for a mode the device does not know
static bool generate(WlD3d8Device *dev, uint32_t mode, const D3d8Decl *decl, const float (*v)[4], float *src) {
    float p[3], n[3] = {0, 0, 0}, e[3], r[3], k;

    if (mode == D3D8_TCI_OBJECT) {
        memcpy(src, v[D3D8_VSDE_POSITION], 3u * sizeof(float));
        src[3] = 1.0f;
        return true;
    }
    if (!dev->x.wv_ok) {
        mul4(dev->transform[6], dev->transform[0], dev->x.wv);
        normal_matrix(dev->x.wv, dev->x.nwv);
        dev->x.wv_ok = true;
    }
    point(v[D3D8_VSDE_POSITION], dev->x.wv, p);
    if (has_reg(decl, D3D8_VSDE_NORMAL)) {
        vec3(v[D3D8_VSDE_NORMAL], dev->x.nwv, n);
        normalize3(n);
    }
    src[3] = 1.0f;
    switch (mode) {
    case D3D8_TCI_CAMERASPACENORMAL:
        memcpy(src, n, sizeof n);
        return true;
    case D3D8_TCI_CAMERASPACEPOSITION:
        memcpy(src, p, sizeof p);
        return true;
    case D3D8_TCI_CAMERASPACEREFLECTIONVECTOR:
    case D3D8_TCI_SPHERE:
        // E toward the eye (LOCALVIEWER) or along -z; R = 2 (E.N) N - E
        if (dev->rs[WL_D3D8_RS_LOCALVIEWER] != 0) {
            e[0] = -p[0];
            e[1] = -p[1];
            e[2] = -p[2];
            normalize3(e);
        } else {
            e[0] = 0.0f;
            e[1] = 0.0f;
            e[2] = -1.0f;
        }
        k = 2.0f * dot3(e, n);
        r[0] = k * n[0] - e[0];
        r[1] = k * n[1] - e[1];
        r[2] = k * n[2] - e[2];
        if (mode == D3D8_TCI_SPHERE) {
            // (OpenGL's: m = 2 |R + (0, 0, 1)| with its z toward the eye (Direct3D's -z), t down)
            float mm = 2.0f * sqrtf(r[0] * r[0] + r[1] * r[1] + (1.0f - r[2]) * (1.0f - r[2]));

            d3d8_differs(dev, D3D8_DIF_SPHERE_TEXGEN, mode);
            mm = mm > 1e-20f ? mm : 1.0f;
            src[0] = r[0] / mm + 0.5f;
            src[1] = 0.5f - r[1] / mm;
            src[2] = 1.0f;
            src[3] = 0.0f;
            return true;
        }
        memcpy(src, r, sizeof r);
        return true;
    default:
        return false;
    }
}

void d3d8_ff_texcoord(WlD3d8Device *dev, uint32_t stage, const D3d8Decl *decl, const float (*v)[4],
                      const D3d8Combine *c, float out[2]) {
    uint32_t tci = dev->tss[stage][WL_D3D8_TSS_TEXCOORDINDEX], flags = dev->tss[stage][WL_D3D8_TSS_TEXTURETRANSFORMFLAGS];
    float src[4], t[4];

    if ((tci & 0xFFFF0000u) == 0 || !generate(dev, tci & 0xFFFF0000u, decl, v, src)) {
        if ((tci & 0xFFFF0000u) != 0) {
            d3d8_unsupported(dev, D3D8_UNS_TEXGEN, tci);
        }
        set_source(decl, v, tci, src);
    }
    if ((flags & 0xFFu) != 0) {
        const float *m = dev->transform[2 + stage];
        unsigned k;

        for (k = 0; k < 4; k++) {
            t[k] = src[0] * m[k] + src[1] * m[4 + k] + src[2] * m[8 + k] + src[3] * m[12 + k];
        }
        if (flags & 0x100u) {
            d3d8_unsupported(dev, D3D8_UNS_PROJECTED_TEXCOORD, flags);
        }
        d3d8_tex_coord(dev, stage, t, c, out);
        return;
    }
    d3d8_tex_coord(dev, stage, src, c, out);
}
