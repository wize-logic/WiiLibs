// SPDX-License-Identifier: MIT
// The NV2A's stencil test as the Xbox SDK's Direct3D defines it (nv2a_stencil_model.h): the
// reference model of the stencil oracle.
#include "nv2a_stencil_model.h"

#include <stdlib.h>
#include <string.h>

#include "xbox/gpu/nv2a_regs.h"

WlResult wl_nv2a_stencil_model_init(WlNv2aStencilModel *m, uint32_t width, uint32_t height) {
    unsigned i;

    memset(m, 0, sizeof *m);
    m->width = width;
    m->height = height;
    for (i = 0; i < WL_NV2A_STENCIL_MODEL_PLANES; i++) {
        m->planes[i].plane = calloc((size_t)width * height, 1);
        if (m->planes[i].plane == NULL) {
            wl_nv2a_stencil_model_free(m);
            return WL_ERR_NOMEM;
        }
    }
    return WL_OK;
}

void wl_nv2a_stencil_model_free(WlNv2aStencilModel *m) {
    unsigned i;

    for (i = 0; i < WL_NV2A_STENCIL_MODEL_PLANES; i++) {
        free(m->planes[i].plane);
    }
    memset(m, 0, sizeof *m);
}

void wl_nv2a_stencil_state(const WlNv2aKelvin *k, WlNv2aStencilState *out) {
    WlNv2aSurface surface;

    wl_nv2a_surface(k, &surface);
    memset(out, 0, sizeof *out);
    out->enable = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_TEST_ENABLE) != 0 &&
                  surface.zeta_format == WL_NV2A_SURFACE_ZETA_Z24S8 && surface.zeta_phys != 0;
    out->func = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_FUNC);
    out->ref = (uint8_t)wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_FUNC_REF);
    out->mask = (uint8_t)wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_FUNC_MASK);
    out->write = (uint8_t)wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_MASK);
    out->fail = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_FAIL);
    out->zfail = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_ZFAIL);
    out->pass = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_ZPASS);
    out->depth_test = wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_TEST_ENABLE) != 0;
    // (no depth buffering, no depth writes: D3DRS_ZWRITEENABLE "assuming that depth buffering is taking place")
    out->depth_write = out->depth_test && wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_MASK) != 0;
    // (COLOR_MASK: a byte a channel, the channel written where its low bit is set)
    out->writes_nothing = (wl_nv2a_k(k, WL_NV2A_K_SET_COLOR_MASK) & 0x01010101u) == 0 && !out->depth_write;
}

// the plane of a depth surface: its own, a free one, else the one used longest ago (cleared)
static uint8_t *plane_of(WlNv2aStencilModel *m, uint32_t zeta) {
    unsigned i, pick = 0;

    m->clock++;
    for (i = 0; i < WL_NV2A_STENCIL_MODEL_PLANES; i++) {
        if (m->planes[i].zeta == zeta) {
            m->planes[i].used = m->clock;
            return m->planes[i].plane;
        }
        if (m->planes[i].used < m->planes[pick].used) {
            pick = i;
        }
    }
    m->planes[pick].zeta = zeta;
    m->planes[pick].used = m->clock;
    memset(m->planes[pick].plane, 0, (size_t)m->width * m->height);
    return m->planes[pick].plane;
}

void wl_nv2a_stencil_model_draw(WlNv2aStencilModel *m, const WlNv2aKelvin *k) {
    WlNv2aSurface surface;

    wl_nv2a_stencil_state(k, &m->state);
    wl_nv2a_surface(k, &surface);
    m->plane = m->state.enable ? plane_of(m, surface.zeta_phys) : NULL;
}

void wl_nv2a_stencil_model_clear(WlNv2aStencilModel *m, const WlNv2aKelvin *k) {
    WlNv2aSurface surface;
    uint32_t h = wl_nv2a_k(k, WL_NV2A_K_SET_CLEAR_RECT_HORIZONTAL), v = wl_nv2a_k(k, WL_NV2A_K_SET_CLEAR_RECT_VERTICAL);
    uint32_t x0 = h & 0xFFFFu, x1 = h >> 16, y0 = v & 0xFFFFu, y1 = v >> 16, y;
    uint8_t value = (uint8_t)wl_nv2a_k(k, WL_NV2A_K_SET_ZSTENCIL_CLEAR_VALUE), *plane;

    wl_nv2a_surface(k, &surface);
    if (surface.zeta_format != WL_NV2A_SURFACE_ZETA_Z24S8 || surface.zeta_phys == 0) {
        return;
    }
    plane = plane_of(m, surface.zeta_phys);
    // (the rectangle clamped to the model's pixels: a whole surface's clear covers them all)
    if (x0 >= m->width || y0 >= m->height || x1 < x0 || y1 < y0) {
        return;
    }
    x1 = x1 < m->width ? x1 : m->width - 1u;
    y1 = y1 < m->height ? y1 : m->height - 1u;
    for (y = y0; y <= y1; y++) {
        memset(plane + (size_t)y * m->width + x0, value, x1 - x0 + 1u);
    }
}

bool wl_nv2a_stencil_compare(uint32_t func, uint32_t a, uint32_t b) {
    switch (func) {
    case WL_NV2A_FUNC_NEVER:
        return false;
    case WL_NV2A_FUNC_LESS:
        return a < b;
    case WL_NV2A_FUNC_EQUAL:
        return a == b;
    case WL_NV2A_FUNC_LEQUAL:
        return a <= b;
    case WL_NV2A_FUNC_GREATER:
        return a > b;
    case WL_NV2A_FUNC_NOTEQUAL:
        return a != b;
    case WL_NV2A_FUNC_GEQUAL:
        return a >= b;
    default: // D3DCMP_ALWAYS
        return true;
    }
}

uint8_t wl_nv2a_stencil_op(uint32_t op, uint8_t v, uint8_t ref, uint8_t write) {
    unsigned out;

    switch (op) {
    case WL_D3DSTENCILOP_ZERO:
        out = 0;
        break;
    case WL_D3DSTENCILOP_REPLACE:
        out = ref;
        break;
    case WL_D3DSTENCILOP_INCRSAT:
        out = v == 255u ? 255u : v + 1u;
        break;
    case WL_D3DSTENCILOP_DECRSAT:
        out = v == 0u ? 0u : v - 1u;
        break;
    case WL_D3DSTENCILOP_INVERT:
        out = ~(unsigned)v & 0xFFu;
        break;
    case WL_D3DSTENCILOP_INCR:
        out = (v + 1u) & 0xFFu;
        break;
    case WL_D3DSTENCILOP_DECR:
        out = (v + 255u) & 0xFFu;
        break;
    default: // D3DSTENCILOP_KEEP
        return v;
    }
    return (uint8_t)((v & ~write) | (out & write));
}

static void apply(WlNv2aStencilModel *m, uint8_t *p, uint32_t op) {
    uint8_t out = wl_nv2a_stencil_op(op, *p, m->state.ref, m->state.write);

    m->changed += out != *p;
    *p = out;
}

bool wl_nv2a_stencil_model_test(WlNv2aStencilModel *m, uint32_t x, uint32_t y) {
    uint8_t *p;

    if (m->plane == NULL || x >= m->width || y >= m->height) {
        return true;
    }
    p = m->plane + (size_t)y * m->width + x;
    m->tested++;
    if (wl_nv2a_stencil_compare(m->state.func, m->state.ref & m->state.mask, *p & m->state.mask)) {
        return true;
    }
    m->failed++;
    apply(m, p, m->state.fail);
    return false;
}

void wl_nv2a_stencil_model_depth(WlNv2aStencilModel *m, uint32_t x, uint32_t y, bool z_passed) {
    if (m->plane == NULL || x >= m->width || y >= m->height) {
        return;
    }
    apply(m, m->plane + (size_t)y * m->width + x, z_passed ? m->state.pass : m->state.zfail);
}

uint8_t wl_nv2a_stencil_model_at(const WlNv2aStencilModel *m, uint32_t x, uint32_t y) {
    return m->plane != NULL && x < m->width && y < m->height ? m->plane[(size_t)y * m->width + x] : 0;
}
