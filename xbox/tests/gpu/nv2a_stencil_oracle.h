// SPDX-License-Identifier: MIT
// The stencil oracle: a capture's draws replayed three times through the GX backend drawn by the
// host's software GX (wl/gxsoft), and the pixels each draw wrote compared.
//  - the GX path as it is: whatever it makes of the NV2A's stencil (nv2a_stencil.c's depth layers, a
//    draw it skips or draws as if its test passed);
//  - the stencil ignored: the GX path told of no stencil (what a state's test changes in the picture);
//  - the reference: the GX path told of no stencil (each draw's STENCIL_TEST_ENABLE hidden
//    from it, and a pass that writes the stencil alone drawn with its alpha channel written so that
//    GX draws it), and the reference model (nv2a_stencil_model.h) asked for each pixel where the
//    NV2A tests the stencil: after the alpha compare, before the depth test (wl_gxsoft's test_late),
//    its operations done by the depth test's outcome. A pass that writes the stencil alone writes no
//    pixel of the picture.
// Each draw's pixels: written by both, by the GX path alone (split by why the reference did not write
// them: its stencil test failed, its depth test failed, or the pixel never reached the stencil test:
// not covered, or the alpha compare dropped it) and by the reference alone. A difference after the
// first one may be the depth buffer of the earlier difference (a draw without the stencil test can
// differ too). The draws are counted by stencil state (the census).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nv2a_stencil_model.h"
#include "wl/base/base.h"

// a stencil state as the census counts it
typedef struct WlNv2aStencilKey {
    WlNv2aStencilState s; // (with enable false, the rest zero: the test off)
} WlNv2aStencilKey;

// one state's draws over the captures
typedef struct WlNv2aStencilRow {
    WlNv2aStencilKey key;
    uint32_t draws;
    uint32_t captures;        // captures it is in (counted by the caller's capture number)
    uint32_t last_capture;
    uint64_t tested, failed, changed; // the model's: pixels tested, failed by the test, entries changed
    uint64_t ref_written, gx_written, both;
    uint64_t gx_stencil;      // written by the GX path, failed by the reference's stencil test
    uint64_t gx_depth;        // written by the GX path, failed by the reference's depth test
    uint64_t gx_unreached;    // written by the GX path, never at the reference's stencil test
    uint64_t ref_only;        // written by the reference alone
    uint32_t differing_draws; // draws with any pixel of either kind
    // the stencil ignored (the GX path told of none, nothing else) against the reference: what the
    // state's test changes in the picture
    uint64_t ignored_alone, ignored_missing; // pixels written with it ignored alone, by the reference alone
    uint32_t ignored_draws;                  // draws with either
    uint32_t first_draw;      // the first draw of it (the capture's draw number)
} WlNv2aStencilRow;

// one draw
typedef struct WlNv2aStencilDraw {
    uint32_t index; // the capture's draw number (0 the first)
    uint16_t row;   // its state's row
    uint32_t gx_written, ref_written, both, gx_stencil, gx_depth, gx_unreached, ref_only;
    uint32_t ignored_written, ignored_alone, ignored_missing;
    uint32_t tested, failed, changed;
} WlNv2aStencilDraw;

#define WL_NV2A_STENCIL_ROWS 256

typedef struct WlNv2aStencilOracle {
    WlNv2aStencilRow rows[WL_NV2A_STENCIL_ROWS];
    unsigned row_count;
    uint32_t rows_full;  // draws whose state found no row (more than WL_NV2A_STENCIL_ROWS states)
    uint32_t captures;   // captures run
    // the last capture's draws
    WlNv2aStencilDraw *draws;
    uint32_t draw_count;
    // the last capture's GX path (its pass as it is): its counts of stencil draws ignored and skipped
    uint32_t gx_stencil_ignored, gx_stencil_skipped, gx_stencil_lifts; // (lifts: the world lifted, nv2a_stencil.h)
    // pixels the reference's stencil test passed with no depth outcome told after (an early depth
    // test, then the alpha compare dropped them: the NV2A would not have tested them): its order kept?
    uint64_t early_unresolved;
} WlNv2aStencilOracle;

void wl_nv2a_stencil_oracle_init(WlNv2aStencilOracle *o);
void wl_nv2a_stencil_oracle_free(WlNv2aStencilOracle *o);
// Runs a capture's two passes (the file's bytes), adding its draws to the rows. Needs the host's GX
// (wl_gx_init is called once) and the software GX not attached (each pass attaches and detaches it).
// WL_ERR_NOMEM, or the replay's error.
WlResult wl_nv2a_stencil_oracle_run(WlNv2aStencilOracle *o, const uint8_t *capture, size_t bytes);
// A state's name: "off", or "func ref/mask/write fail/zfail/pass" with D3D's names, and the depth's.
void wl_nv2a_stencil_key_name(const WlNv2aStencilKey *key, char *out, size_t size);
