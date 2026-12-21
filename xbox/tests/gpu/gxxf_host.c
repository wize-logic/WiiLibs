// SPDX-License-Identifier: MIT
// The transform unit's cases on the host (gxxf.h): each vertex's bytes through the model, and the outputs drawn
// by the direct layer into wl/gxsoft as a flat square of the console's point's size (4 pixels) at the screen
// position the model gives, its window depth, colours and texture coordinates, read back as the console's are.
// A point whose generated coordinate is not finite, or beyond GX's +-64K texels, has no prediction: it is drawn
// magenta.
#include "xbox/tests/gpu/gxxf.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/gx_direct.h"
#include "wl/platform/platform.h"

enum { CHUNK = 65532 }; // (vertices a draw: whole squares)

void wlt_xf_point_size(unsigned sixths) {
    (void)sixths;
}

static void square(WlGxDirectVertex *v, const WltXfOut *o, unsigned texgens, bool magenta) {
    static const float CORNER[6][2] = {{-2, -2}, {2, -2}, {2, 2}, {-2, -2}, {2, 2}, {-2, 2}};
    float z = (float)o->z / 16777215.0f - 1.0f;
    unsigned c, t;

    for (c = 0; c < 6u; c++) {
        memset(&v[c], 0, sizeof v[c]);
        v[c].position[0] = o->x + CORNER[c][0];
        v[c].position[1] = o->y + CORNER[c][1];
        v[c].position[2] = z;
        if (magenta) {
            v[c].color[0][0] = 255;
            v[c].color[0][2] = 255;
            v[c].color[0][3] = 255;
        } else {
            memcpy(v[c].color, o->color, sizeof v[c].color);
            for (t = 0; t < texgens; t++) {
                v[c].texcoord[t][0] = o->s[t];
                v[c].texcoord[t][1] = o->t[t];
            }
        }
    }
}

// one pass of the squares: the predicted ones, or (magenta) those without a prediction
static void pass(const WltXf *xf, const uint8_t *bytes, uint32_t n, unsigned variant, bool magenta,
                 WlGxDirectVertex *v) {
    WltXf state = *xf;
    WlGxDirectLayout layout;
    float pm[4][4];
    uint32_t vb = wlt_xf_vertex_bytes(xf), i, k = 0;
    unsigned texgens = xf->num_texgens > 8u ? 8u : xf->num_texgens, t;

    if (magenta) {
        state.readout = WLT_RO_CHAN0;
    }
    wlt_xf_common_state(&state);
    memset(&layout, 0, sizeof layout);
    layout.colors = 2;
    layout.texcoords = magenta ? 0u : (uint8_t)((1u << texgens) - 1u);
    wl_gx_direct_layout(&layout);
    memset(pm, 0, sizeof pm);
    pm[0][0] = 2.0f / 640.0f;
    pm[0][3] = -1.0f;
    pm[1][1] = -2.0f / 480.0f;
    pm[1][3] = 1.0f;
    pm[2][2] = 1.0f;
    pm[3][3] = 1.0f;
    wl_gx_direct_projection((const float (*)[4])pm, true);
    for (i = 0; i < n; i++) {
        WltXfOut o;
        bool known = true;

        wlt_xf_model(xf, bytes + (size_t)i * vb, variant, &o);
        if (!o.drawn) {
            continue;
        }
        // (beyond GX's +-64K texels, 256 s or 256 t on the readout's maps (GX.pdf 8.3.4), the console's answer is
        // not the SDK's to give, and gxsoft's sampler converts such a coordinate to an integer differently on
        // each host: no prediction either)
        for (t = 0; t < texgens; t++) {
            known = known && isfinite(o.s[t]) && isfinite(o.t[t]) && fabsf(o.s[t]) < 256.0f &&
                    fabsf(o.t[t]) < 256.0f;
        }
        if (xf->readout < WLT_RO_TEX0) {
            known = true;
        }
        if (known == magenta) {
            continue;
        }
        square(&v[k], &o, texgens, magenta);
        k += 6u;
        if (k == CHUNK) {
            wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, v, k);
            k = 0;
        }
    }
    if (k != 0u) {
        wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, v, k);
    }
}

void wlt_xf_draw(const WltXf *xf, const uint8_t *bytes, uint32_t n, unsigned variant) {
    WlGxDirectVertex *v = malloc(CHUNK * sizeof *v);

    if (v == NULL || wlt_xf_vertex_bytes(xf) == 0u) {
        free(v);
        return;
    }
    pass(xf, bytes, n, variant, false, v);
    pass(xf, bytes, n, variant, true, v);
    free(v);
    wl_gx_invalidate_shadow();
}
