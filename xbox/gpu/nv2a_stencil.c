// SPDX-License-Identifier: MIT
// The NV2A's stencil: a software plane for the host's reference pictures, and the depth layers that
// give a title's use of it to mark a layer on GX (nv2a_stencil.h).
#include "xbox/gpu/nv2a_stencil.h"

#include <stdlib.h>
#include <string.h>

#include "xbox/gpu/nv2a_regs.h"

// the stencil operations: OpenGL's numbers [envy-3d nv_3ddefs: gl_stencil_op]
enum {
    OP_ZERO = 0x0000,
    OP_KEEP = 0x1E00,
    OP_REPLACE = 0x1E01,
    OP_INCR = 0x1E02,
    OP_DECR = 0x1E03,
    OP_INVERT = 0x150A,
    OP_INCR_WRAP = 0x8507,
    OP_DECR_WRAP = 0x8508
};

WlResult wl_nv2a_stencil_sw_init(WlNv2aStencilSw *s, uint32_t width, uint32_t height) {
    memset(s, 0, sizeof *s);
    s->plane = calloc((size_t)width * height, 1);
    if (s->plane == NULL) {
        return WL_ERR_NOMEM;
    }
    s->width = width;
    s->height = height;
    return WL_OK;
}

void wl_nv2a_stencil_sw_free(WlNv2aStencilSw *s) {
    free(s->plane);
    memset(s, 0, sizeof *s);
}

void wl_nv2a_stencil_sw_clear(WlNv2aStencilSw *s, const WlNv2aKelvin *k) {
    uint32_t h = wl_nv2a_k(k, WL_NV2A_K_SET_CLEAR_RECT_HORIZONTAL), v = wl_nv2a_k(k, WL_NV2A_K_SET_CLEAR_RECT_VERTICAL);
    uint32_t x0 = h & 0xFFFFu, x1 = h >> 16, y0 = v & 0xFFFFu, y1 = v >> 16, y;
    uint8_t value = (uint8_t)wl_nv2a_k(k, WL_NV2A_K_SET_ZSTENCIL_CLEAR_VALUE);

    if (s->plane == NULL || x0 >= s->width || y0 >= s->height || x1 < x0 || y1 < y0) {
        return;
    }
    x1 = x1 < s->width ? x1 : s->width - 1u;
    y1 = y1 < s->height ? y1 : s->height - 1u;
    for (y = y0; y <= y1; y++) {
        memset(s->plane + (size_t)y * s->width + x0, value, x1 - x0 + 1u);
    }
}

void wl_nv2a_stencil_sw_draw(WlNv2aStencilSw *s, const WlNv2aKelvin *k) {
    s->on = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_TEST_ENABLE) != 0;
    s->func = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_FUNC);
    s->ref = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_FUNC_REF) & 0xFFu;
    s->read_mask = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_FUNC_MASK) & 0xFFu;
    s->write_mask = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_MASK) & 0xFFu;
    s->op_fail = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_FAIL);
    s->op_zfail = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_ZFAIL);
    s->op_zpass = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_ZPASS);
}

static void apply(WlNv2aStencilSw *s, uint8_t *p, uint32_t op) {
    uint32_t v = *p, out;

    switch (op) {
    case OP_KEEP:
        return;
    case OP_ZERO:
        out = 0;
        break;
    case OP_REPLACE:
        out = s->ref;
        break;
    case OP_INCR:
        out = v < 255u ? v + 1u : 255u;
        break;
    case OP_DECR:
        out = v > 0u ? v - 1u : 0u;
        break;
    case OP_INVERT:
        out = ~v & 0xFFu;
        break;
    case OP_INCR_WRAP:
        out = (v + 1u) & 0xFFu;
        break;
    case OP_DECR_WRAP:
        out = (v - 1u) & 0xFFu;
        break;
    default:
        return;
    }
    out = (v & ~s->write_mask) | (out & s->write_mask);
    s->written += out != v;
    *p = (uint8_t)out;
}

static bool compare(uint32_t func, uint32_t a, uint32_t b) {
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
    default:
        return true;
    }
}

bool wl_nv2a_stencil_sw_test(WlNv2aStencilSw *s, uint32_t x, uint32_t y) {
    uint8_t *p;

    if (!s->on || s->plane == NULL || x >= s->width || y >= s->height) {
        return true;
    }
    p = s->plane + (size_t)y * s->width + x;
    s->tested++;
    // (OpenGL's test: the reference against the stored value, both under the read mask)
    if (compare(s->func, s->ref & s->read_mask, *p & s->read_mask)) {
        return true;
    }
    s->rejected++;
    apply(s, p, s->op_fail);
    return false;
}

void wl_nv2a_stencil_sw_result(WlNv2aStencilSw *s, uint32_t x, uint32_t y, bool z_passed) {
    if (!s->on || s->plane == NULL || x >= s->width || y >= s->height) {
        return;
    }
    apply(s, s->plane + (size_t)y * s->width + x, z_passed ? s->op_zpass : s->op_zfail);
}

WlNv2aStencilLayer wl_nv2a_stencil_layer(WlNv2aStencilRule *rule, const WlNv2aKelvin *k, bool depth_test) {
    uint32_t func, ref, read_mask, write_mask, marks, bit;
    bool set;

    if (!wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_TEST_ENABLE)) {
        return WL_NV2A_STENCIL_WORLD;
    }
    func = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_FUNC);
    ref = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_FUNC_REF);
    read_mask = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_FUNC_MASK);
    write_mask = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_MASK);
    // (a draw that marks its pixels: its bits set where it passes the depth test, whatever was there;
    // the layer's bit the lowest of them)
    marks = write_mask & ref & (rule->fixed ? 1u : 0xFFu);
    if (func == WL_NV2A_FUNC_ALWAYS && marks != 0 && wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_ZPASS) == OP_REPLACE) {
        rule->bit = rule->fixed ? 1u : marks & (0u - marks);
        return WL_NV2A_STENCIL_NEAR;
    }
    // (the bit a test is of: the marked one, else, none marked yet, the lowest the test reads)
    bit = rule->fixed ? 1u : rule->bit != 0 ? rule->bit : read_mask & (0u - read_mask) & 0xFFu;
    if (bit == 0 || !(read_mask & bit) || (func != WL_NV2A_FUNC_EQUAL && func != WL_NV2A_FUNC_NOTEQUAL)) {
        return WL_NV2A_STENCIL_WORLD;
    }
    // (the test passes where the bit is set: EQUAL to a reference with it, NOTEQUAL to one without)
    set = (func == WL_NV2A_FUNC_EQUAL) == ((ref & bit) != 0);
    if (depth_test) {
        return set ? WL_NV2A_STENCIL_NEAR : WL_NV2A_STENCIL_WORLD;
    }
    return set ? WL_NV2A_STENCIL_ON_NEAR : WL_NV2A_STENCIL_OFF_NEAR;
}

static uint32_t lowest(uint32_t v) {
    return v & (0u - v);
}

WlNv2aStencilPlan wl_nv2a_stencil_plan(WlNv2aStencilRule *rule, const WlNv2aKelvin *k, bool depth_test,
                                       uint32_t depth_func) {
    WlNv2aStencilPlan p = {WL_NV2A_STENCIL_WORLD, WL_NV2A_STENCIL_OFF, false, false, WL_NV2A_STENCIL_LIFT_NONE};
    uint32_t func, ref, rm, wm, fail, zfail, zpass, writes, marks = 0, layer_bit, second, vars, consts, unknown;
    int want_layer = -1, want_second = -1; // (what the test asks of each bit: -1 nothing, 0 clear, 1 set)
    bool ignored = false, never = false;

    if (!wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_TEST_ENABLE)) {
        return p; // (the NV2A writes the stencil only with its test on)
    }
    func = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_FUNC);
    ref = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_FUNC_REF) & 0xFFu;
    rm = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_FUNC_MASK) & 0xFFu;
    wm = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_MASK) & 0xFFu;
    fail = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_FAIL);
    zfail = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_ZFAIL);
    zpass = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_ZPASS);
    writes = fail != OP_KEEP || zfail != OP_KEEP || zpass != OP_KEEP ? wm : 0u;
    // (a mark of the layer's bit, wl_nv2a_stencil_layer's: exact where GX's depth is written, the layer's bit alone
    // set where the depth test passes)
    if (func == WL_NV2A_FUNC_ALWAYS && zpass == OP_REPLACE && (wm & ref & (rule->fixed ? 1u : 0xFFu)) != 0) {
        p.layer = wl_nv2a_stencil_layer(rule, k, depth_test);
        if (fail == OP_KEEP && zfail == OP_KEEP && writes == rule->bit && (ref & rule->bit) != 0 && depth_test &&
            wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_MASK) != 0) {
            p.kind = WL_NV2A_STENCIL_EXACT;
        } else {
            rule->unknown |= writes & ~rule->bit;
            p.kind = WL_NV2A_STENCIL_IGNORED;
        }
        return p;
    }
    layer_bit = rule->fixed ? 1u : rule->bit != 0 ? rule->bit : lowest(rm);
    second = rule->second_off ? 0u : rule->second;
    // the writes: a mark of the second bit (one bit, not the layer's, set by REPLACE where both tests pass), or
    // writes GX does not follow (the bits then unknown until the next clear)
    if (writes != 0) {
        if (zpass == OP_REPLACE && fail == OP_KEEP && zfail == OP_KEEP && (writes & ~ref) == 0 &&
            writes == lowest(writes) && writes != layer_bit && !rule->second_off && (rule->unknown & writes) == 0 &&
            (!rule->second_marked || writes == rule->second)) {
            marks = writes;
        } else {
            rule->unknown |= writes & ~layer_bit;
            ignored = true;
        }
    }
    // the test: the bits GX follows (the layer's; the second, once marked) asked of each, the bits no draw wrote
    // since the clear read as its value
    unknown = rule->unknown & ~layer_bit & rm;
    vars = rm & (layer_bit | (rule->second_marked ? second : 0u));
    consts = rm & ~vars & ~unknown;
    switch (func) {
    case WL_NV2A_FUNC_ALWAYS:
        break;
    case WL_NV2A_FUNC_NEVER:
        never = true;
        break;
    case WL_NV2A_FUNC_EQUAL:
        if ((ref & consts) != (rule->clear & consts)) {
            never = true;
        } else if (unknown != 0) {
            ignored = true;
        } else {
            want_layer = (vars & layer_bit) != 0 ? (ref & layer_bit) != 0 : -1;
            want_second = (vars & second) != 0 ? (ref & second) != 0 : -1;
        }
        break;
    case WL_NV2A_FUNC_NOTEQUAL:
        if ((ref & consts) != (rule->clear & consts)) {
            break; // (a bit no draw wrote differs: passes everywhere)
        } else if (unknown != 0) {
            ignored = true;
        } else if (vars == 0) {
            never = true;
        } else if (vars == layer_bit) {
            want_layer = (ref & layer_bit) == 0;
        } else if (vars == second) {
            want_second = (ref & second) == 0;
        } else {
            ignored = true; // (either bit differing: no one depth test)
        }
        break;
    default:
        if ((vars | unknown) != 0) {
            ignored = true;
        } else {
            never = !compare(func, ref & rm, rule->clear & rm);
        }
        break;
    }
    if (ignored) {
        // (drawn as before: as if the test of what GX cannot follow passed)
        p.layer = wl_nv2a_stencil_layer(rule, k, depth_test);
        p.kind = WL_NV2A_STENCIL_IGNORED;
        return p;
    }
    if (never) {
        p.kind = WL_NV2A_STENCIL_NEVER;
        return p;
    }
    p.kind = want_layer < 0 && want_second < 0 && marks == 0 ? WL_NV2A_STENCIL_NOOP : WL_NV2A_STENCIL_EXACT;
    if (want_layer == 0) {
        p.layer = depth_test ? WL_NV2A_STENCIL_WORLD : WL_NV2A_STENCIL_OFF_NEAR;
    } else if (want_layer == 1) {
        p.layer = depth_test ? WL_NV2A_STENCIL_NEAR : WL_NV2A_STENCIL_ON_NEAR;
        // (the layer's bit set with the depth test: the world's depth lifted out of its reach first, for a test that
        // one depth fails and a draw that writes no depth; else drawn in front of the world as well as on the
        // marked pixels)
        if (depth_test) {
            p.lift = rule->lift_off || wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_MASK) != 0 ? WL_NV2A_STENCIL_LIFT_NONE
                     : depth_func == WL_NV2A_FUNC_LESS || depth_func == WL_NV2A_FUNC_LEQUAL ||
                             depth_func == WL_NV2A_FUNC_EQUAL
                         ? WL_NV2A_STENCIL_LIFT_NEAR
                     : depth_func == WL_NV2A_FUNC_GREATER || depth_func == WL_NV2A_FUNC_GEQUAL
                         ? WL_NV2A_STENCIL_LIFT_FAR
                         : WL_NV2A_STENCIL_LIFT_NONE;
            p.kind = p.lift != WL_NV2A_STENCIL_LIFT_NONE ? p.kind : WL_NV2A_STENCIL_IGNORED;
        }
    }
    if (want_second == 1) {
        p.kind = WL_NV2A_STENCIL_IGNORED; // (only on the second bit's pixels: no GX form)
        p.lift = WL_NV2A_STENCIL_LIFT_NONE;
    } else if (want_second == 0) {
        // (kept off the marked pixels by a depth test EQUAL, the marks' depths nearer)
        p.second_test = true;
        p.kind = depth_test && depth_func == WL_NV2A_FUNC_EQUAL ? p.kind : WL_NV2A_STENCIL_IGNORED;
        p.lift = WL_NV2A_STENCIL_LIFT_NONE; // (the second bit's marks are in the depth the lift would read over)
        p.kind = want_layer == 1 && depth_test ? WL_NV2A_STENCIL_IGNORED : p.kind;
    }
    if (marks != 0) {
        // (its pixels marked in GX's depth: where it passes its depth test and the layer's, a step nearer)
        rule->second = marks;
        if (depth_test && p.layer == WL_NV2A_STENCIL_WORLD && want_second < 0) {
            p.second_mark = true;
            p.layer = WL_NV2A_STENCIL_WORLD_MARK;
        } else {
            rule->unknown |= marks;
            p.kind = WL_NV2A_STENCIL_IGNORED;
            p.lift = WL_NV2A_STENCIL_LIFT_NONE;
        }
    }
    return p;
}

void wl_nv2a_stencil_second_marked(WlNv2aStencilRule *rule, bool saved) {
    rule->second_marked = saved;
    if (!saved) {
        rule->unknown |= rule->second;
    }
}

void wl_nv2a_stencil_second_lost(WlNv2aStencilRule *rule) {
    if (rule->second_marked) {
        rule->unknown |= rule->second;
        rule->second_marked = false;
    }
}

void wl_nv2a_stencil_cleared(WlNv2aStencilRule *rule, const WlNv2aKelvin *k) {
    rule->clear = wl_nv2a_k(k, WL_NV2A_K_SET_ZSTENCIL_CLEAR_VALUE) & 0xFFu;
    rule->unknown = 0;
    rule->second_marked = false;
}

void (*wl_nv2a_stencil_lift_note)(void *user, bool drawing);
void *wl_nv2a_stencil_lift_note_user;

float wl_nv2a_stencil_lift_depth(WlNv2aStencilLift lift) {
    return lift == WL_NV2A_STENCIL_LIFT_FAR ? 1.0f : 0.0f;
}

bool wl_nv2a_stencil_under_lift(WlNv2aStencilPlan *plan, WlNv2aStencilLift lift) {
    if (plan->lift == lift) {
        return true;
    }
    if (plan->lift != WL_NV2A_STENCIL_LIFT_NONE || plan->second_mark || plan->second_test) {
        return false;
    }
    if (plan->layer == WL_NV2A_STENCIL_OFF_NEAR || plan->layer == WL_NV2A_STENCIL_ON_NEAR) {
        // (the world at 1 is behind WORLD_START as its own depths are: the layers' forms kept)
        if (lift == WL_NV2A_STENCIL_LIFT_NEAR) {
            plan->layer = plan->layer == WL_NV2A_STENCIL_OFF_NEAR ? WL_NV2A_STENCIL_OFF_LIFTED : WL_NV2A_STENCIL_ON_LIFTED;
        }
        return true;
    }
    return false;
}

static void range(WlNv2aStencilLayer layer, float *near, float *far) {
    switch (layer) {
    case WL_NV2A_STENCIL_NEAR:
        *near = WL_NV2A_STENCIL_NEAR_START;
        *far = WL_NV2A_STENCIL_NEAR_END;
        break;
    case WL_NV2A_STENCIL_OFF_LIFTED:
    case WL_NV2A_STENCIL_ON_LIFTED:
        *near = *far = WL_NV2A_STENCIL_LIFT_GAP;
        break;
    case WL_NV2A_STENCIL_OFF_NEAR:
    case WL_NV2A_STENCIL_ON_NEAR:
        *near = *far = WL_NV2A_STENCIL_WORLD_START;
        break;
    case WL_NV2A_STENCIL_WORLD_MARK:
        *near = WL_NV2A_STENCIL_WORLD_START - WL_NV2A_STENCIL_MARK_NUDGE;
        *far = 1.0f - WL_NV2A_STENCIL_MARK_NUDGE;
        break;
    default:
        *near = WL_NV2A_STENCIL_WORLD_START;
        *far = 1.0f;
        break;
    }
}

float wl_nv2a_stencil_depth(WlNv2aStencilLayer layer, float d) {
    float n, f;

    range(layer, &n, &f);
    return n + (f - n) * d;
}

void wl_nv2a_stencil_project(WlNv2aStencilLayer layer, float m[4][4]) {
    float n, f;
    unsigned c;

    range(layer, &n, &f);
    // (GX's depth is 1 + z'/w'; n + (f - n) (1 + z'/w') = 1 + ((f - n) z' - (1 - f) w') / w')
    for (c = 0; c < 4; c++) {
        m[2][c] = (f - n) * m[2][c] - (1.0f - f) * m[3][c];
    }
}

bool wl_nv2a_stencil_zmode(WlNv2aStencilLayer layer, WlGxCompare *func) {
    if (layer == WL_NV2A_STENCIL_OFF_NEAR) {
        *func = WL_GX_LEQUAL;
        return true;
    }
    if (layer == WL_NV2A_STENCIL_ON_NEAR || layer == WL_NV2A_STENCIL_OFF_LIFTED) {
        *func = WL_GX_GREATER;
        return true;
    }
    if (layer == WL_NV2A_STENCIL_ON_LIFTED) {
        *func = WL_GX_LESS;
        return true;
    }
    return false;
}
