// SPDX-License-Identifier: MIT
// GX's vertex cache against the made ring's slots (gxconf_vcache.c): a recorded gxfifo_10 slab as gxconf cases,
// in gxconf.c's table (vcache_stale, vcache_stale_inv, vcache_lap_slot0, vcache_lap_reserved).
#pragma once

void wlt_gxconf_vcache_stale(void);
void wlt_gxconf_vcache_stale_inv(void);
void wlt_gxconf_vcache_lap_slot0(void);
void wlt_gxconf_vcache_lap_reserved(void);
