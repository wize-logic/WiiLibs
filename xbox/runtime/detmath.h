// SPDX-License-Identifier: MIT
// The x87's transcendentals for the recompiled code (fsin, fcos, fptan, fpatan, fyl2x: xboxrecomp emits sin, cos,
// tan, atan2 and log2 of a double), the same bits on every host. The C libraries differ: of 4096 arguments the
// Wii's newlib and the host's glibc gave other bits for sin 136, cos 120, tan 106, atan2 766 and log2 1384 times
// so a deterministic Wii run and the host's parted as soon as the game used them (a console run's
// lockstep: RAM equal at frame 30 once the listing order was the same, the push buffer's words not from the main
// menu's frame 33 on). These are fdlibm's algorithms (Sun's, as newlib has them) in plain double arithmetic, built
// without contraction into fused multiply-adds (detmath.c's flags), so the Wii's results are newlib's and the
// host's are the Wii's. The recompiled code reaches them through recomp_types.h (its macros sin, cos, ...).
//
// Off ("libmold"; WL_XB_LIBMOLD on the host: wl_xb_detmath_set_old): the C library's own, as before 2026-10-30.
#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
double wl_xb_dm_sin(double x);
double wl_xb_dm_cos(double x);
double wl_xb_dm_tan(double x);
double wl_xb_dm_atan2(double y, double x);
double wl_xb_dm_log2(double x);
// The C library's functions instead (true), or these (false, the default).
void wl_xb_detmath_set_old(bool old);
bool wl_xb_detmath_old(void);
// The recompiled code's divisions (recomp_types.h's RECOMP_FDIV, xboxrecomp patch 0044): an invalid one (0 / 0,
// inf / inf) gives x86's NaN, its sign set, as on the Xbox (false, the default), or the host's (true: "fdivnanold";
// PowerPC's sign is clear, so the Wii's guest memory held 0x7FC00000 where the Xbox's holds 0xFFC00000; an x86
// host's NaN is the Xbox's either way). It sets recomp_types.h's g_recomp_fdiv_host_nan, defined here.
void wl_xb_detmath_set_fdiv_host_nan(bool host);
bool wl_xb_detmath_fdiv_host_nan(void);
#ifdef __cplusplus
}
#endif
