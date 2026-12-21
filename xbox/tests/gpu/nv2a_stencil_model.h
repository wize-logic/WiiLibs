// SPDX-License-Identifier: MIT
// A reference model of the NV2A's stencil test, written from the Xbox SDK's (XDK 3911) Direct3D
// render states and apart from the GX path's (xbox/gpu/nv2a_stencil.c), for the stencil oracle
// (nv2a_stencil_oracle.h). What it follows:
//  - D3DRS_STENCILENABLE turns the test on; a depth buffer without stencil bits (Z16) has none to
//    test, and the test passes [XDK 3911 D3DRENDERSTATETYPE; D3DFORMAT: D16 has no stencil, D24S8
//    8 bits];
//  - D3DRS_STENCILFUNC compares the reference value with the stencil buffer's entry, both under
//    D3DRS_STENCILMASK ("This comparison applies only to the bits in the reference value and stencil
//    buffer entry that are set in the stencil mask ... If TRUE, the stencil test passes"); the
//    D3DCMPFUNC values are the NV2A's methods' (XDK: "The constants for this enumeration have been
//    redefined", 0x200 NEVER .. 0x207 ALWAYS), the reference on the left ("Accept the new pixel if
//    its value is less than the value of the current pixel");
//  - D3DRS_STENCILFAIL where the test fails, D3DRS_STENCILZFAIL where it passes and the depth test
//    fails, D3DRS_STENCILPASS where both pass; D3DSTENCILOP's values (KEEP 0x1E00, ZERO 0, REPLACE
//    0x1E01 the reference, INCRSAT 0x1E02 clamped at 255, DECRSAT 0x1E03 clamped at 0, INVERT
//    0x150A, INCR 0x8507 and DECR 0x8508 wrapping) [XDK 3911 D3DSTENCILOP];
//  - what an operation writes passes D3DRS_STENCILWRITEMASK: the bits outside it keep their value;
//  - the depth test off (D3DRS_ZENABLE FALSE) counts as passed: STENCILPASS applies [the OpenGL 1.3
//    fragment operations the NV2A's methods are (glStencilOp: "the depth test passes, or ... depth
//    buffering is not enabled")];
//  - the order of the fragment's tests: the alpha test, then the stencil test, then the depth test
//    (OpenGL 1.3 4.1: scissor, alpha, stencil, depth): a pixel the alpha test drops changes no
//    stencil value; the oracle asks the model at that place (wl_gxsoft's test_late);
//  - Clear with D3DCLEAR_STENCIL (CLEAR_SURFACE bit 1) sets the entries within the clear rectangle
//    to the low byte of the Z24S8 clear value [XDK 3911 IDirect3DDevice8::Clear; the depth buffer
//    compression white paper: "each DWORD containing an 8-bit stencil value and a 24-bit depth"].
// The stencil lives in the depth surface: a plane is kept per depth surface address (a render
// target's own depth buffer has its own stencil).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "wl/base/base.h"
#include "xbox/gpu/nv2a_kelvin.h"

#define WL_NV2A_STENCIL_MODEL_PLANES 4

// the D3DSTENCILOP values (the NV2A's)
enum {
    WL_D3DSTENCILOP_ZERO = 0,
    WL_D3DSTENCILOP_KEEP = 0x1E00,
    WL_D3DSTENCILOP_REPLACE = 0x1E01,
    WL_D3DSTENCILOP_INCRSAT = 0x1E02,
    WL_D3DSTENCILOP_DECRSAT = 0x1E03,
    WL_D3DSTENCILOP_INVERT = 0x150A,
    WL_D3DSTENCILOP_INCR = 0x8507,
    WL_D3DSTENCILOP_DECR = 0x8508
};

// one draw's stencil state, as the render states set it
typedef struct WlNv2aStencilState {
    bool enable;     // D3DRS_STENCILENABLE, and the depth surface has stencil bits
    uint32_t func;   // D3DRS_STENCILFUNC (D3DCMPFUNC, 0x200..0x207)
    uint8_t ref;     // D3DRS_STENCILREF
    uint8_t mask;    // D3DRS_STENCILMASK
    uint8_t write;   // D3DRS_STENCILWRITEMASK
    uint32_t fail, zfail, pass; // D3DRS_STENCILFAIL, _ZFAIL, _PASS
    bool depth_test; // D3DRS_ZENABLE
    bool depth_write;    // D3DRS_ZWRITEENABLE
    bool writes_nothing; // no colour channel and no depth written: a pass that writes the stencil alone
} WlNv2aStencilState;

typedef struct WlNv2aStencilModel {
    uint32_t width, height;
    struct {
        uint32_t zeta; // the depth surface's address (0: the plane is free)
        uint32_t used; // when last used (the oldest is taken for a new surface)
        uint8_t *plane;
    } planes[WL_NV2A_STENCIL_MODEL_PLANES];
    uint8_t *plane; // the current depth surface's (NULL: no stencil)
    uint32_t clock;
    WlNv2aStencilState state;
    // the pixels the test asked about, failed, and whose entry an operation changed
    uint64_t tested, failed, changed;
} WlNv2aStencilModel;

// The model over width by height pixels (the software GX's EFB). WL_ERR_NOMEM without memory.
WlResult wl_nv2a_stencil_model_init(WlNv2aStencilModel *m, uint32_t width, uint32_t height);
void wl_nv2a_stencil_model_free(WlNv2aStencilModel *m);
// A draw's state from the NV2A's methods (the render states as Direct3D wrote them).
void wl_nv2a_stencil_state(const WlNv2aKelvin *k, WlNv2aStencilState *out);
// The draw about to be drawn: its state, and the plane of its depth surface.
void wl_nv2a_stencil_model_draw(WlNv2aStencilModel *m, const WlNv2aKelvin *k);
// CLEAR_SURFACE with the stencil bit: the clear value's low byte within the clear rectangle (clamped
// to the model's pixels).
void wl_nv2a_stencil_model_clear(WlNv2aStencilModel *m, const WlNv2aKelvin *k);
// The comparison D3DCMPFUNC func makes of a and b (a on the left: "a less than b"); an unknown
// function passes.
bool wl_nv2a_stencil_compare(uint32_t func, uint32_t a, uint32_t b);
// What operation op writes over the entry v with reference ref, write mask applied.
uint8_t wl_nv2a_stencil_op(uint32_t op, uint8_t v, uint8_t ref, uint8_t write);
// A pixel's stencil test (it passed the alpha test): false where it fails (STENCILFAIL done).
bool wl_nv2a_stencil_model_test(WlNv2aStencilModel *m, uint32_t x, uint32_t y);
// A pixel that passed the stencil test, and the depth test's outcome (true: passed, or no depth test):
// STENCILZFAIL or STENCILPASS done.
void wl_nv2a_stencil_model_depth(WlNv2aStencilModel *m, uint32_t x, uint32_t y, bool z_passed);
// The entry of a pixel in the current plane (0 without one).
uint8_t wl_nv2a_stencil_model_at(const WlNv2aStencilModel *m, uint32_t x, uint32_t y);
