// SPDX-License-Identifier: MIT
// The GX recording of a title's frames (wl/platform/gx_record.h): an empty file "gxfifo" in the title folder arms
// it at the boot (the shadow from GX_Init on; a lean build refuses it), and the play step `do gxfifo [<name>]`
// records the next frame begun into shots/<run>_<name>.gxf of the title folder (play.h: the run's name), the
// console's picture of that frame with it (`until gxfifo` waits until it is written). xbox/tools/gxfifo_play draws it on the host through wl/gxsoft and
// compares with that picture. The host has no FIFO: the step logs so and goes on. The picture is the recorder's own
// copy of the frame's EFB; an empty file "gxfifoshared" takes it through the shot's request as before, where a
// set's shot of the same frame widened it in place (menu.gxf's garbled bands).
#pragma once

// Reads the switch (before the GPU starts: boot.c's gpu_options) and registers the play step and its predicate.
void wl_xb_gxfifo_options(const char *title_dir);
