// SPDX-License-Identifier: MIT
// What the guest library takes from the xdk library (xdk.h, xdk_names.h), for a build without it: no table
// for any build, and no names (the logs then give function numbers).
#include <stddef.h>

#include "xbox/d3d8/xdk.h"

const char *const wl_d3d8_fn_names[WL_D3D8_FN_COUNT];

const WlD3d8Xdk *wl_d3d8_xdk_for_build(unsigned build) {
    (void)build;
    return NULL;
}
