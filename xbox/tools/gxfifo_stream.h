// SPDX-License-Identifier: MIT
// What the console's player (wl_gxplay.dol) sends GX for a play of a recording (wl/platform/gx_replay.h), written as a
// recording of its own (gx_record.h's file): the recording's 'I', an empty register file, the picture's bands at
// their moved addresses, then the commands as the console sends them (the state as commands, the memory moved into
// the pool at `phys`, the addresses moved, the options applied: 'C' and 'M' records in the order the console writes
// them), then the recording's own 'E', 'P' and 'Q'. Played by gxfifo_player.h with no options it must draw what the
// recording draws with the play's options: the host's proof of the console's commands (gxfifo_play --stream-check).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "wl/base/base.h"
#include "wl/platform/gx_replay.h"

#define WL_GXF_STREAM_PHYS 0x10800000u // (the pool in the host player's memory: in MEM2, as the console's)

// The stream into *out (malloc'd, *out_bytes long; free it), the play's account into *stats (may be NULL).
// WL_ERR_FORMAT for a file that is not a recording, WL_ERR_NOMEM when the plan does not fit.
WlResult wl_gxf_console_stream(const uint8_t *file, size_t bytes, const WlGxReplayOptions *opt, uint8_t **out,
                               size_t *out_bytes, WlGxReplayStats *stats);
