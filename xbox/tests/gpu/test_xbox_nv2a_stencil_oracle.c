// SPDX-License-Identifier: MIT
// The stencil oracle (nv2a_stencil_oracle.h) and its reference model (nv2a_stencil_model.h): the
// model's comparisons, operations and write mask as XDK 3911's D3DRS_STENCIL* define them; then a
// synthetic frame captured and replayed through the GX path, the stencil ignored and the reference,
// and each draw's pixels compared. The reference's pixels are exact; of the GX path's, the states it
// gives by depth layers today (a model marking bit 0, the world testing it EQUAL 0) must match the
// reference, and the rest is printed (how far it is). With WL_NV2A_STENCIL_CAPTURE set, a capture of
// a title's (never in the repository) is run too and its draws that differ printed.
#include <stdio.h>
#include <stdlib.h>

#include "greatest.h"
#include "nv2a_test_util.h"
#include "nv2a_frames.h"
#include "nv2a_stencil_model.h"
#include "nv2a_stencil_oracle.h"
#include "xbox/gpu/nv2a_capture.h"
#include "xbox/gpu/nv2a_regs.h"

enum { KEEP = WL_D3DSTENCILOP_KEEP, REPLACE = WL_D3DSTENCILOP_REPLACE };

TEST compare_reference_on_the_left(void) {
    // ("Accept the new pixel if its value is less than the value of the current pixel": the reference
    // is the new pixel's)
    ASSERT(wl_nv2a_stencil_compare(WL_NV2A_FUNC_LESS, 1, 2));
    ASSERT_FALSE(wl_nv2a_stencil_compare(WL_NV2A_FUNC_LESS, 2, 2));
    ASSERT(wl_nv2a_stencil_compare(WL_NV2A_FUNC_LEQUAL, 2, 2));
    ASSERT(wl_nv2a_stencil_compare(WL_NV2A_FUNC_GREATER, 3, 2));
    ASSERT(wl_nv2a_stencil_compare(WL_NV2A_FUNC_GEQUAL, 2, 2));
    ASSERT(wl_nv2a_stencil_compare(WL_NV2A_FUNC_NOTEQUAL, 1, 2));
    ASSERT_FALSE(wl_nv2a_stencil_compare(WL_NV2A_FUNC_NEVER, 0, 0));
    ASSERT(wl_nv2a_stencil_compare(WL_NV2A_FUNC_ALWAYS, 9, 0));
    PASS();
}

TEST operations_and_write_mask(void) {
    ASSERT_EQ(0x12, wl_nv2a_stencil_op(KEEP, 0x12, 0x80, 0xFF));
    ASSERT_EQ(0x00, wl_nv2a_stencil_op(WL_D3DSTENCILOP_ZERO, 0x12, 0x80, 0xFF));
    ASSERT_EQ(0x80, wl_nv2a_stencil_op(REPLACE, 0x12, 0x80, 0xFF));
    ASSERT_EQ(255, wl_nv2a_stencil_op(WL_D3DSTENCILOP_INCRSAT, 255, 0, 0xFF)); // (clamped)
    ASSERT_EQ(0, wl_nv2a_stencil_op(WL_D3DSTENCILOP_DECRSAT, 0, 0, 0xFF));
    ASSERT_EQ(0, wl_nv2a_stencil_op(WL_D3DSTENCILOP_INCR, 255, 0, 0xFF)); // (wrapped)
    ASSERT_EQ(255, wl_nv2a_stencil_op(WL_D3DSTENCILOP_DECR, 0, 0, 0xFF));
    ASSERT_EQ(0xED, wl_nv2a_stencil_op(WL_D3DSTENCILOP_INVERT, 0x12, 0, 0xFF));
    // (the bits outside the write mask keep theirs)
    ASSERT_EQ(0x13, wl_nv2a_stencil_op(REPLACE, 0x12, 0xFF, 0x01));
    ASSERT_EQ(0x10, wl_nv2a_stencil_op(WL_D3DSTENCILOP_ZERO, 0x12, 0, 0x0F));
    ASSERT_EQ(0x12, wl_nv2a_stencil_op(WL_D3DSTENCILOP_INCRSAT, 0x12, 0, 0x00));
    PASS();
}

TEST test_under_the_read_mask_and_the_three_operations(void) {
    WlNv2aStencilModel m;

    ASSERT_EQ(WL_OK, wl_nv2a_stencil_model_init(&m, 4, 2));
    m.plane = m.planes[0].plane;
    m.plane[0] = 0x01; // (bit 0 marked; a value in bits the mask hides at pixel 1)
    m.plane[1] = 0xF0;
    memset(&m.state, 0, sizeof m.state);
    m.state.enable = true;
    m.state.func = WL_NV2A_FUNC_EQUAL;
    m.state.ref = 0x00;
    m.state.mask = 0x01;
    m.state.write = 0x02;
    m.state.fail = WL_D3DSTENCILOP_INCR;
    m.state.zfail = WL_D3DSTENCILOP_INVERT;
    m.state.pass = REPLACE;
    // pixel 0 fails (bit 0 set): STENCILFAIL under the write mask (bit 1 of 1 + 1 = 2)
    ASSERT_FALSE(wl_nv2a_stencil_model_test(&m, 0, 0));
    ASSERT_EQ(0x03, wl_nv2a_stencil_model_at(&m, 0, 0));
    // pixel 1 passes (0xF0 & 1 = 0): the depth test fails, STENCILZFAIL (invert bit 1)
    ASSERT(wl_nv2a_stencil_model_test(&m, 1, 0));
    wl_nv2a_stencil_model_depth(&m, 1, 0, false);
    ASSERT_EQ(0xF2, wl_nv2a_stencil_model_at(&m, 1, 0));
    // pixel 2 passes and its depth test too: STENCILPASS, the reference's bit 1 (0) written
    m.plane[2] = 0x06;
    ASSERT(wl_nv2a_stencil_model_test(&m, 2, 0));
    wl_nv2a_stencil_model_depth(&m, 2, 0, true);
    ASSERT_EQ(0x04, wl_nv2a_stencil_model_at(&m, 2, 0));
    ASSERT_EQ(3u, (unsigned)m.tested);
    ASSERT_EQ(1u, (unsigned)m.failed);
    ASSERT_EQ(3u, (unsigned)m.changed);
    // the test off: every pixel passes, nothing changes
    m.plane = NULL;
    ASSERT(wl_nv2a_stencil_model_test(&m, 0, 0));
    wl_nv2a_stencil_model_free(&m);
    PASS();
}

// ---- a synthetic frame through the oracle --------------------------------------------------------

typedef struct Sink {
    uint8_t *data;
    size_t size, capacity;
} Sink;

static WlResult sink_write(void *user, const void *data, uint32_t bytes) {
    Sink *s = user;

    if (s->size + bytes > s->capacity) {
        size_t capacity = (s->size + bytes) * 2;
        uint8_t *grown = realloc(s->data, capacity);

        if (grown == NULL) {
            return WL_ERR_NOMEM;
        }
        s->data = grown;
        s->capacity = capacity;
    }
    memcpy(s->data + s->size, data, bytes);
    s->size += bytes;
    return WL_OK;
}

static void stencil(TGuest *g, uint32_t func, uint32_t ref, uint32_t mask, uint32_t write, uint32_t pass) {
    t_m1(g, WL_NV2A_K_SET_STENCIL_TEST_ENABLE, 1);
    t_m1(g, WL_NV2A_K_SET_STENCIL_FUNC, func);
    t_m1(g, WL_NV2A_K_SET_STENCIL_FUNC_REF, ref);
    t_m1(g, WL_NV2A_K_SET_STENCIL_FUNC_MASK, mask);
    t_m1(g, WL_NV2A_K_SET_STENCIL_MASK, write);
    t_m1(g, WL_NV2A_K_SET_STENCIL_OP_FAIL, KEEP);
    t_m1(g, WL_NV2A_K_SET_STENCIL_OP_ZFAIL, KEEP);
    t_m1(g, WL_NV2A_K_SET_STENCIL_OP_ZPASS, pass);
}

enum {
    D_MARK,          // a model marking bit 0 (Halo's first-person model)
    D_WORLD,         // the world, nearer, testing bit 0 EQUAL 0 (never over the model)
    D_ON_MODEL,      // NOTEQUAL 0 with the depth test, behind the world: on the model alone
    D_OFF_MODEL,     // ...the same quad EQUAL 0 without the depth test: off the model alone (Halo's flash's pair)
    D_BEHIND_MODEL,  // NOTEQUAL 0 with the depth test behind the model too: nowhere
    D_DECAL_MARK,    // a decal marking bit 1 where bit 0 is clear
    D_DECAL_TEST,    // a pass testing bits 0 and 1 EQUAL 0
    D_STENCIL_ONLY,  // a pass writing the stencil alone (bit 2)
    D_STENCIL_TEST,  // a pass testing bit 2 EQUAL 0
    D_COUNT
};

// the frame: a clear, then the draws above (screen-space quads)
static WlResult make_capture(Sink *s) {
    TGuest g;
    WlNv2aCaptureSink sink;
    WlResult res;

    if (t_create(&g, NULL) == NULL) {
        return WL_ERR_NOMEM;
    }
    t_setup_3d(&g);
    f_frame_setup(&g);
    f_program(&g, 0, f_screen_program, 3);
    t_kick(&g);
    sink.user = s;
    sink.write = sink_write;
    res = wl_nv2a_capture_begin(g.dev, &sink);
    if (res != WL_OK) {
        t_destroy(&g);
        return res;
    }
    f_clear(&g, 0xFF102030u);
    stencil(&g, WL_NV2A_FUNC_ALWAYS, 1, 1, 1, REPLACE);
    f_quad(&g, 100, 100, 300, 300, 0.3f, 0xFF0000FFu);
    stencil(&g, WL_NV2A_FUNC_EQUAL, 0, 1, 0, KEEP);
    f_quad(&g, 0, 0, 640, 480, 0.2f, 0xFF00FF00u);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_MASK, 0);
    stencil(&g, WL_NV2A_FUNC_NOTEQUAL, 0, 1, 0, KEEP);
    f_quad(&g, 50, 50, 350, 350, 0.25f, 0xFFFF0000u);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_TEST_ENABLE, 0);
    stencil(&g, WL_NV2A_FUNC_EQUAL, 0, 1, 0, KEEP);
    f_quad(&g, 50, 50, 350, 350, 0.25f, 0xFF800000u);
    t_m1(&g, WL_NV2A_K_SET_DEPTH_TEST_ENABLE, 1);
    stencil(&g, WL_NV2A_FUNC_NOTEQUAL, 0, 1, 0, KEEP);
    f_quad(&g, 50, 50, 350, 350, 0.35f, 0xFFFF8000u);
    stencil(&g, WL_NV2A_FUNC_EQUAL, 2, 1, 2, REPLACE);
    f_quad(&g, 400, 50, 500, 150, 0.1f, 0xFFFFFF00u);
    stencil(&g, WL_NV2A_FUNC_EQUAL, 0, 3, 0, KEEP);
    f_quad(&g, 380, 30, 520, 170, 0.05f, 0xFF00FFFFu);
    t_m1(&g, WL_NV2A_K_SET_COLOR_MASK, 0);
    stencil(&g, WL_NV2A_FUNC_ALWAYS, 4, 0xFF, 4, REPLACE);
    f_quad(&g, 0, 400, 100, 480, 0.15f, 0xFFFFFFFFu);
    t_m1(&g, WL_NV2A_K_SET_COLOR_MASK, 0x01010101u);
    stencil(&g, WL_NV2A_FUNC_EQUAL, 0, 4, 0, KEEP);
    f_quad(&g, 0, 380, 200, 480, 0.01f, 0xFF808080u);
    t_m1(&g, WL_NV2A_K_FLIP_INCREMENT_WRITE, 0);
    t_kick(&g);
    t_mmio(&g, WL_NV2A_PCRTC_START, F_COLOR);
    wl_nv2a_capture_end(g.dev);
    t_destroy(&g);
    return WL_OK;
}

static void print_draws(const WlNv2aStencilOracle *o, bool all) {
    uint32_t d;

    for (d = 0; d < o->draw_count; d++) {
        const WlNv2aStencilDraw *dr = &o->draws[d];
        char name[160] = "?";

        if (!all && dr->gx_written == dr->both && dr->ref_only == 0) {
            continue;
        }
        if (dr->row != 0xFFFFu) {
            wl_nv2a_stencil_key_name(&o->rows[dr->row].key, name, sizeof name);
        }
        printf("  draw %u [%s]: GX %u, reference %u, both %u; GX alone: stencil %u, depth %u, not reached %u; "
               "reference alone %u; ignored: %u extra, %u missing\n",
               (unsigned)dr->index, name, (unsigned)dr->gx_written, (unsigned)dr->ref_written, (unsigned)dr->both,
               (unsigned)dr->gx_stencil, (unsigned)dr->gx_depth, (unsigned)dr->gx_unreached, (unsigned)dr->ref_only,
               (unsigned)dr->ignored_alone, (unsigned)dr->ignored_missing);
    }
}

TEST synthetic_frame_against_the_reference(void) {
    static WlNv2aStencilOracle o;
    Sink s;
    const WlNv2aStencilDraw *d;

    memset(&s, 0, sizeof s);
    ASSERT_EQ(WL_OK, make_capture(&s));
    wl_nv2a_stencil_oracle_init(&o);
    ASSERT_EQ(WL_OK, wl_nv2a_stencil_oracle_run(&o, s.data, s.size));
    free(s.data);
    printf("synthetic frame (the GX path against the reference):\n");
    print_draws(&o, true);
    ASSERT_EQ((uint32_t)D_COUNT, o.draw_count);
    d = o.draws;
    // the reference: exact
    ASSERT_EQ(200u * 200u, d[D_MARK].ref_written);
    ASSERT_EQ(640u * 480u - 200u * 200u, d[D_WORLD].ref_written);
    ASSERT_EQ(200u * 200u, d[D_WORLD].failed);
    ASSERT_EQ(200u * 200u, d[D_ON_MODEL].ref_written); // (outside the model the world is nearer)
    ASSERT_EQ(300u * 300u - 200u * 200u, d[D_OFF_MODEL].ref_written);
    ASSERT_EQ(0u, d[D_BEHIND_MODEL].ref_written);
    ASSERT_EQ(100u * 100u, d[D_DECAL_MARK].ref_written);
    ASSERT_EQ(100u * 100u, d[D_DECAL_MARK].changed);
    ASSERT_EQ(140u * 140u - 100u * 100u, d[D_DECAL_TEST].ref_written);
    ASSERT_EQ(0u, d[D_STENCIL_ONLY].ref_written);
    ASSERT_EQ(100u * 80u, d[D_STENCIL_ONLY].changed);
    ASSERT_EQ(200u * 100u - 100u * 80u, d[D_STENCIL_TEST].ref_written);
    // the stencil ignored: the world over the model, the decal test over the decal
    ASSERT_EQ(200u * 200u, d[D_WORLD].ignored_alone);
    ASSERT_EQ(100u * 100u, d[D_DECAL_TEST].ignored_alone);
    // the GX path's depth layers: the marking model and the world testing it, exact
    ASSERT_EQ(d[D_MARK].ref_written, d[D_MARK].both);
    ASSERT_EQ(d[D_MARK].gx_written, d[D_MARK].both);
    ASSERT_EQ(d[D_WORLD].ref_written, d[D_WORLD].both);
    ASSERT_EQ(d[D_WORLD].gx_written, d[D_WORLD].both);
    // ...and the draws that test the bit set with the depth test, the world lifted once out of their reach (flashold:
    // drawn over the world), with their pair off the model drawn under the lift
    ASSERT_EQ(1u, o.gx_stencil_lifts);
    ASSERT_EQ(d[D_ON_MODEL].ref_written, d[D_ON_MODEL].both);
    ASSERT_EQ(d[D_ON_MODEL].gx_written, d[D_ON_MODEL].both);
    ASSERT_EQ(d[D_OFF_MODEL].ref_written, d[D_OFF_MODEL].both);
    ASSERT_EQ(d[D_OFF_MODEL].gx_written, d[D_OFF_MODEL].both);
    ASSERT_EQ(0u, d[D_BEHIND_MODEL].gx_written);
    // (the depth put back: the decal's mark after them exact)
    ASSERT_EQ(d[D_DECAL_MARK].ref_written, d[D_DECAL_MARK].both);
    ASSERT_EQ(d[D_DECAL_MARK].gx_written, d[D_DECAL_MARK].both);
    wl_nv2a_stencil_oracle_free(&o);
    PASS();
}

// a title's capture named by WL_NV2A_STENCIL_CAPTURE (skipped without)
TEST title_capture_when_given(void) {
    static WlNv2aStencilOracle o;
    const char *path = getenv("WL_NV2A_STENCIL_CAPTURE");
    FILE *f;
    uint8_t *data;
    long n;
    WlResult res;

    if (path == NULL) {
        SKIPm("WL_NV2A_STENCIL_CAPTURE not set");
    }
    f = fopen(path, "rb");
    ASSERT(f != NULL);
    ASSERT_EQ(0, fseek(f, 0, SEEK_END));
    n = ftell(f);
    ASSERT(n > 0);
    ASSERT_EQ(0, fseek(f, 0, SEEK_SET));
    data = malloc((size_t)n);
    ASSERT(data != NULL);
    ASSERT_EQ((size_t)n, fread(data, 1, (size_t)n, f));
    fclose(f);
    wl_nv2a_stencil_oracle_init(&o);
    res = wl_nv2a_stencil_oracle_run(&o, data, (size_t)n);
    free(data);
    ASSERT_EQ(WL_OK, res);
    printf("%s: %u draws; those the GX path and the reference differ in:\n", path, (unsigned)o.draw_count);
    print_draws(&o, false);
    wl_nv2a_stencil_oracle_free(&o);
    PASS();
}

SUITE(stencil_oracle_suite) {
    RUN_TEST(compare_reference_on_the_left);
    RUN_TEST(operations_and_write_mask);
    RUN_TEST(test_under_the_read_mask_and_the_three_operations);
    RUN_TEST(synthetic_frame_against_the_reference);
    RUN_TEST(title_capture_when_given);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(stencil_oracle_suite);
    GREATEST_MAIN_END();
}
