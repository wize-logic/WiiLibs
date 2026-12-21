// SPDX-License-Identifier: MIT
// Where a frame's time goes, per component of the machine (patch 0140's ps2/parts.hpp: the EE's code,
// VU0, VU1 interpreted and compiled, DMA and the VIFs, the GIF, the GS's drawing and read-out, the IPU,
// the IOP's interpreter and libraries, SPU2, the EE kernel, and the runner's own work in a vblank).
// The switch file `profile` in the title's folder turns it on; then every 300 vblanks the log has a
// `parts` line: the window's vblanks a second and milliseconds a vblank, and each component's share
// and entries a vblank. The clock is the time base on the console (60.75 MHz, read with mftb: a few
// cycles a mark), the monotonic clock elsewhere. Off, a mark in the runtime is a load and a branch.
#ifndef WL_PS2_HOST_WII_PROFILE_PARTS_HPP
#define WL_PS2_HOST_WII_PROFILE_PARTS_HPP

#include <cstddef>
#include <cstdint>

#include "ps2/parts.hpp"

// Vblanks between two lines.
constexpr std::uint32_t kWlPs2ProfileEvery = 300;

// Starts the accounting when the file `switch_path` exists; true when it started. Called after the
// runner set ps2::g_options.on_vblank, which it wraps: the runner's vblank work counts as `host`.
bool wl_ps2_profile_start(const char *switch_path);
// Each vblank (from the wrapper start installs): every kWlPs2ProfileEvery vblanks a line into the log.
void wl_ps2_profile_vblank(std::uint32_t vblank);

// The line for one window: `vblanks` vblanks that took the times in `time` (clock ticks, `hz` a second)
// with `entries` marks entered. Components that took no time are left out. Writes at most `cap` bytes
// with the terminating zero; returns the length it wanted (as snprintf).
std::size_t wl_ps2_profile_format(char *out, std::size_t cap, std::uint32_t vblank, std::uint32_t vblanks,
                                  const std::uint64_t (&time)[ps2::parts::kParts],
                                  const std::uint64_t (&entries)[ps2::parts::kParts], std::uint64_t hz);

#endif
