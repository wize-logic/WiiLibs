// SPDX-License-Identifier: MIT
// Captures of what the NV2A model was given (nv2a_capture.c): a frame or a few, as a file that
// replays through the same model and any backend on the host (xbox/tools/xbox_nv2a_replay.c).
//
// A capture starts with a snapshot of the model's state (its registers, channels and the 3D
// state), then records, in order, every MMIO write and vertical blank the model receives and every
// block of guest memory it or its backend reads through wl_nv2a_phys (push buffers, vertex and
// index data, textures, instance memory), as it was when it was read; a block read again unchanged
// is not written again. Replayed, the writes run the model over a guest memory the blocks fill in
// as they come: the same push buffers, the same draws.
//
// The snapshot is followed by what the backend learnt from the frames before it (WlNv2aBackend's
// state_save: the GX backend's projection fits and stencil bit), which the replay's backend takes back
// (state_load) before the first draw, so a replay draws the capture's first frames as the title's run did.
//
// A capture also carries the set-up it was made in ('C', below): the build, the video mode, 16:9 and the
// EFB's columns, the TV's filter, every switch's state, the memory limits, as the program's set-up source
// writes them (wl_nv2a_capture_setup_source; the console's: xbox/runtime/setup.h), so that a replay draws
// in the console's set-up by itself, not in the replay's defaults.
//
// The file (all numbers little-endian): "WLNV2ACP", a u32 version (3; a replay reads 1, without 'B', and
// 2, without 'C'), a u32 RAM size, then records of a byte and its fields:
//   'C' u32 bytes, the set-up (text; first, before 'S')
//   'S' u32 bytes, the snapshot          'B' u32 bytes, the backend's state (its own format)
//   'W' u32 offset, u32 value, u8 size: an MMIO write
//   'V' a vertical blank                  'M' u32 phys, u32 bytes, the bytes: guest memory
//   'F' a flip (after its PCRTC_START write)                  'E' the end
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xbox/gpu/nv2a.h"

// where a capture goes: write() is called with each piece of the file in order (a WL_OK result
// or an error, which ends the capture)
typedef struct WlNv2aCaptureSink {
    void *user;
    WlResult (*write)(void *user, const void *data, uint32_t bytes);
} WlNv2aCaptureSink;

// A capture from the next flip (PCRTC_START write) to `frames` flips after it (the sink is
// copied). WL_ERR_STATE when one is already armed or running, WL_ERR_NOMEM.
WlResult wl_nv2a_capture_frames(WlNv2a *dev, const WlNv2aCaptureSink *sink, uint32_t frames);
// A capture from now until wl_nv2a_capture_end.
WlResult wl_nv2a_capture_begin(WlNv2a *dev, const WlNv2aCaptureSink *sink);
// Ends the capture (its 'E' record); nothing when none runs.
void wl_nv2a_capture_end(WlNv2a *dev);
// armed (waiting for its first flip) or running
bool wl_nv2a_capture_active(const WlNv2a *dev);
// running (past its first flip: recording)
bool wl_nv2a_capture_running(const WlNv2a *dev);
// A hook on the capture armed or running (WL_ERR_STATE when none): fn(user, 0, flips) once it begins (its
// snapshot, at the flip `flips`, the model's PCRTC_START writes so far), then fn(user, n, flips) at the flip
// that ends its n-th frame (a flip after a push buffer ran; the replay's frame_<n-1> is drawn by then), the
// capture's end after the last. Called from inside the flip's MMIO write, on the writer's thread.
typedef void (*WlNv2aCaptureFrameFn)(void *user, uint32_t frame, uint32_t flips);
WlResult wl_nv2a_capture_on_frame(WlNv2a *dev, WlNv2aCaptureFrameFn fn, void *user);

// ---- the set-up a capture carries ---------------------------------------------------------------
// The text is lines "key value" ('#' a comment). The capture writes the first, "build <id>"
// (wl_nv2a_build_id), and the source the rest (xbox/runtime/setup.h lists the console's keys). One source,
// the program's: fn writes at most `cap` bytes of text into `out` and returns how many (0: none). It runs at
// each capture's start, on the writer's thread inside a flip's MMIO write, so it reads memory only (no
// file, no lock the writer may hold). NULL: none (the capture says its build alone).
#define WL_NV2A_SETUP_MAX (16u * 1024u) // (the set-up's text at most; the record's bytes too)
typedef uint32_t (*WlNv2aSetupFn)(void *user, char *out, uint32_t cap);
void wl_nv2a_capture_setup_source(WlNv2aSetupFn fn, void *user);
// The set-up a capture carries, from its first `bytes` bytes (its header and 'C' record: 21 +
// WL_NV2A_SETUP_MAX bytes hold them): WL_OK with *text (inside `data`, not terminated) and *len, 0 for a
// capture without one (versions 1 and 2); WL_ERR_FORMAT for bytes that are not a capture or a record cut
// short, WL_ERR_VERSION for a version not known.
WlResult wl_nv2a_capture_setup(const uint8_t *data, size_t bytes, const char **text, uint32_t *len);
// This build's identity: WiiLibs' commit when it was built (its short hash, with "-dirty" when tracked files
// differed from it; "unknown" outside a checkout), the same in the console's program and the host's tools.
const char *wl_nv2a_build_id(void);

// ---- replay -----------------------------------------------------------------------------------
typedef struct WlNv2aReplayHooks {
    void *user;
    // the model made, before the first record (a backend that reads guest memory attaches to it
    // here); may be NULL
    void (*created)(void *user, WlNv2a *dev);
    // after each flip record: the model with its state then
    void (*flip)(void *user, WlNv2a *dev, uint32_t flip_index);
    // each MMIO write record before it runs (may be NULL)
    void (*mmio)(void *user, uint32_t offset, uint32_t value, unsigned size);
    // a memory record that changed guest memory, once its bytes are in (may be NULL): the span
    // from its first byte that differs to its last (what the title wrote since the capture last
    // read it, as far as the capture saw)
    void (*memory)(void *user, uint32_t phys, uint32_t bytes);
    // a clock (any unit; may be NULL): the replay then counts in `memory_time` how long putting
    // the memory records' bytes in took (reading them from a source not counted)
    uint64_t (*clock)(void *user);
} WlNv2aReplayHooks;

typedef struct WlNv2aReplayInfo {
    uint32_t ram_bytes;
    uint32_t writes, vblanks, blocks, flips;
    uint64_t block_bytes;
    uint64_t changed_bytes; // a memory of the caller's (below): the bytes of the 4 KB pieces written
    uint64_t memory_time;   // hooks->clock's time in the memory records
    uint32_t backend_bytes; // the capture's backend state ('B'; 0: none)
    uint32_t setup_bytes;   // the capture's set-up ('C'; 0: none; wl_nv2a_capture_setup reads it)
    bool backend_loaded;    // ...taken by the backend (its state_load said yes)
    WlNv2aStats stats; // the model's, at the end
} WlNv2aReplayInfo;

// Replays a capture (the file's bytes) through a new model with `backend` (NULL: none), over a
// guest memory of its own (calloc of the RAM size). WL_ERR_FORMAT for a file that is not a capture
// or ends inside a record, WL_ERR_VERSION, WL_ERR_NOMEM.
WlResult wl_nv2a_replay(const uint8_t *data, size_t bytes, const WlNv2aBackend *backend,
                        const WlNv2aReplayHooks *hooks, WlNv2aReplayInfo *info);

// A capture read as it is replayed, a piece at a time (a file too large to hold beside the guest).
typedef struct WlNv2aReplaySource {
    void *user;
    // the capture's next bytes, up to `bytes` of them, into `dst`, and how many in `*got` (fewer
    // only at its end); an error ends the replay with it
    WlResult (*read)(void *user, void *dst, uint32_t bytes, uint32_t *got);
} WlNv2aReplaySource;

// A guest memory of the caller's (a runtime's, paged): the host pointer of guest-physical bytes,
// for the model and its backend as WlNv2aConfig's phys_ptr, and where the memory records go (NULL
// outside it). The records' bytes are compared with it a 4 KB piece of guest memory at a time and
// only the pieces that differ are written, so that a write watch over it (the MMU's changed bits)
// sees what the title changed and nothing else.
typedef struct WlNv2aReplayMemory {
    void *user;
    WlNv2aPhysPtr phys_ptr;
    uint32_t ram_bytes; // the capture's RAM size may not be larger
} WlNv2aReplayMemory;

// wl_nv2a_replay with the capture from `source` and the guest memory `memory` (NULL: one of its
// own, as wl_nv2a_replay's). WL_ERR_RANGE for a capture whose RAM is larger than `memory`'s.
WlResult wl_nv2a_replay_stream(const WlNv2aReplaySource *source, const WlNv2aReplayMemory *memory,
                               const WlNv2aBackend *backend, const WlNv2aReplayHooks *hooks,
                               WlNv2aReplayInfo *info);
