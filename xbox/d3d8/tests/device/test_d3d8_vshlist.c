// SPDX-License-Identifier: MIT
// The device tells the runtime's list of vertex programs (wl_xb_vsh_program_seen, found weakly by program.c) of each
// program it compiles: the words of the program the title made, its count, and whether the title had it compiled ahead
// of time. Here the callback is this test's own.
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "wl/base/endian.h"
#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/host/gx_direct_host.h"
#include "xbox/d3d8/d3d8.h"
#include "xbox/d3d8/device/device.h"
#include "xbox/runtime/devices.h"

static unsigned g_calls, g_count, g_native;
static uint32_t g_first[4];

void wl_xb_vsh_program_seen(const uint32_t *words, unsigned long count, bool native) {
    g_calls++;
    g_count = (unsigned)count;
    g_native = native ? 1u : 0u;
    memcpy(g_first, words, sizeof g_first);
}

static const uint32_t g_function[] = {
    0x00022078u,
    0x00000000u, 0x0020001Bu, 0x0836186Cu, 0x0000C800u, // (a program the compiler takes)
    0x00000000u, 0x00EC001Bu, 0x0836186Cu, 0x08C00000u,
};

static void *arena_ptr(void *user, uint32_t addr, uint32_t bytes) {
    (void)user;
    (void)addr;
    (void)bytes;
    return NULL;
}

TEST a_compiled_program_is_told_once(void) {
    static const uint32_t decl[] = {0x20000000u, 0x40320000u, 0xFFFFFFFFu};
    WlGxSoftConfig soft;
    WlD3d8Config cfg;
    WlD3d8Device *dev = NULL;
    WlD3d8VertexShader *vs = NULL;

    memset(&soft, 0, sizeof soft);
    wl_gx_init();
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&soft);
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = arena_ptr;
    ASSERT_EQ(WL_OK, wl_d3d8_create(&cfg, &dev));
    ASSERT_EQ(WL_OK, wl_d3d8_create_vertex_shader(dev, decl, 3, g_function, 9, &vs));
    ASSERT_EQ(1u, g_calls);
    ASSERT_EQ(2u, g_count);
    ASSERT_EQ(0u, g_native);
    ASSERT_EQ(g_function[1], g_first[0]);
    ASSERT_EQ(g_function[2], g_first[1]);
    wl_d3d8_delete_vertex_shader(dev, vs);
    wl_d3d8_destroy(dev);
    wl_gxsoft_detach();
    wl_gx_shutdown();
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_TEST(a_compiled_program_is_told_once);
    GREATEST_MAIN_END();
}
