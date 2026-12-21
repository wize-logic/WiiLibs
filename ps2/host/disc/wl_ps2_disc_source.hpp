// SPDX-License-Identifier: MIT
// wl_ps2_disc as the PS2 runtime's disc: ps2::set_disc_opener (patch 0100) with a source over
// wl_ps2_disc_open(path), so `--disc <path or prefix>` takes one ISO, pieces or a subset pack through
// wl/platform's files (sd:/... on the Wii; the host's device folders, wl_host_fs_set_root, elsewhere).
// Reads are serialized by a lock (the runtime reads from more than one thread); a read the disc refuses
// (a sector a pack does not hold: logged by wl_ps2_disc) returns no bytes, which the runtime reads as zeros
// and reports as a failed read.
#pragma once

// Installs the opener. Idempotent.
void wl_ps2_disc_use();
