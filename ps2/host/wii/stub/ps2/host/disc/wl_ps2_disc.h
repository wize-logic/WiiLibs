// SPDX-License-Identifier: MIT
// STUB of ps2/host/disc/wl_ps2_disc.h, with the same signatures. ps2/host/wii/CMakeLists.txt uses it
// only while ps2/host/disc/ has no header of its own; delete ps2/host/wii/stub/ once ps2/host/disc and
// ps2/host/video have landed.
#ifndef WL_PS2_DISC_H
#define WL_PS2_DISC_H

#include <stddef.h>
#include <stdint.h>

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WlPs2Disc WlPs2Disc;

// One ISO image at `path_or_prefix`, or its pieces `<prefix>.000`, `.001`, ... read as one.
WlResult wl_ps2_disc_open(WlPs2Disc **out, const char *path_or_prefix);
WlResult wl_ps2_disc_read(WlPs2Disc *d, uint64_t offset, void *dst, size_t size);
uint64_t wl_ps2_disc_size(const WlPs2Disc *d);
void wl_ps2_disc_close(WlPs2Disc *d);

#ifdef __cplusplus
}
#endif

#endif
