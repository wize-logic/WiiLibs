// SPDX-License-Identifier: MIT
// The GPU's flight recorder (nv2a_flight.c): a ring in memory of the last few seconds of the NV2A's
// draws as GX drew them, so that a fault on the console that is gone before the button's press
// lands (a texture loaded wrong for a few frames, a polygon shard) is in the press's set all the
// same. Kept:
//  - each draw (56 bytes): its serial and frame, its primitive and vertex count, the vertex
//  program's hash and
//    the pixel program's (the combiners' words), each stage's texture (guest address, NV2A format,
//    the low 16 bits of its texels' hash, stood in or a render target), approximated (and why) or
//    hidden, the geometry check's faults in it, the texture checks' faults in it, and its screen
//    box (pixels of the vertices the geometry check ran: its sampled draws alone, one in 64 by
//    default, every draw with WL_XB_GEOCHECK=1);
//  - each frame (90 bytes): its draws (kept and all), approximated and hidden, the textures made,
//  evicted,
//    refused and put off, the draws with a stand-in, every checker's faults by source
//    (fault_note.h), its time, its draws by kind (nv2a_fallback.h: the dump's K line);
//  - the texture cache's events (16 bytes): textures made (address, format, size, hash) and
//  evicted, stand-ins.
// Dumped as text (`<set>_flight.txt` beside the set's capture: play.c) at each set of the button's
// or an automatic one (shotkey.h): the request is taken at the GPU's next frame's end, the ring
// frozen there and written by the log's writer thread, recording again once written (the draws
// meanwhile counted as missed). The listener of the checkers' faults (wl/platform/fault_note.h) is
// here too: each fault counted with its frame and draw, and held for shotkey.c's automatic sets
// (wl_nv2a_flight_faults_take). Cost: a draw's record about 60 stores and a 4-stage loop (ppc-be:
// xbox/README.md's row "noflight"), a frame's one record; the memory, taken once at the start
// (before the guest's frames: boot.c), WL_NV2A_FLIGHT_DRAWS * 56 + 128 * 90 + 2048 * 16 bytes (491
// KB). Off: the switch "noflight" (WL_XB_NOFLIGHT on the host): nothing taken, each hook one load
// and a branch.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wl/platform/fault_note.h"
#include "xbox/gpu/nv2a_fallback.h"
#include "xbox/gpu/nv2a_texcache.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    WL_NV2A_FLIGHT_DRAWS =
        8192, // draws kept (a console run: 221 a frame at the median, 1183 at most, 2668 a second)
    WL_NV2A_FLIGHT_FRAMES = 128,    // frames kept (the menus' few draws a frame)
    WL_NV2A_FLIGHT_TEXTURES = 2048, // texture events kept
    WL_NV2A_FLIGHT_KINDS = 64,      // a source's kinds told apart (the GX rules' 58)
    WL_NV2A_FLIGHT_KEYS = WL_FAULT_SOURCES * WL_NV2A_FLIGHT_KINDS
};

// a draw's flags
enum {
    WL_NV2A_FLIGHT_APPROX = 1u, // its combiners or blending approximated (`why` the reason)
    WL_NV2A_FLIGHT_HIDDEN = 2u, // not drawn: a stand-in it would blend onto the picture
    WL_NV2A_FLIGHT_BOX = 4u     // `box` holds the vertices the geometry check ran
};

typedef struct WlNv2aFlightDraw {
    uint32_t serial, vsh, psh; // the draw's serial, the vertex program's hash (0: fixed function),
                               // the pixel program's
    uint32_t tex[4];           // a stage's guest address | its NV2A format << 26 (0: none)
    uint16_t hash[4];          // the low 16 bits of its texels' hash
    uint16_t frame, count;     // GX's frame (low 16 bits), the vertices (65535: as many or more)
    uint8_t prim, flags;       // WL_NV2A_PRIM_*, WL_NV2A_FLIGHT_*
    uint8_t standins;          // bit n: stage n stood in; bit n + 4: stage n a render target
    uint8_t why;  // the approximation's reason (WL_XBOX_PSH_APPROX_* or the raster state's)
    uint16_t geo; // bit n: a geometry fault of kind n (WlNv2aGeoKind) in it
    uint8_t textures, boxed; // the texture checks' faults in it; the vertices in its box
    int16_t box[4];          // x0, y0, x1, y1 (the surface's pixels, clamped to +-32767)
} WlNv2aFlightDraw;

// what nv2a_gx.c gives at a present: its counts since the start
typedef struct WlNv2aFlightFrameIn {
    uint32_t frame, gx_frame, draws, approximations, hidden, made, evicted, refused, deferred;
} WlNv2aFlightFrameIn;

typedef struct WlNv2aFlightFrame {
    uint32_t frame, gx_frame, ms,
        frame_us; // ms: since the recorder's start; frame_us: since the last frame's end
    uint32_t draws, kept,
        missed; // the backend's draws in it, the records kept, missed (a dump being written)
    uint16_t approx, hidden, standin_draws, made, evicted, refused, deferred, textures;
    uint16_t faults[WL_FAULT_SOURCES];
    uint32_t pad;
    // the frame's draws by kind (nv2a_fallback.h's WlNv2aKind, saturated; all 0 with the kinds off): its dump's K line
    uint16_t kinds[WL_NV2A_KINDS];
} WlNv2aFlightFrame;

typedef enum {
    WL_NV2A_FLIGHT_MADE = 1,
    WL_NV2A_FLIGHT_EVICT,
    WL_NV2A_FLIGHT_STANDIN
} WlNv2aFlightTexKind;
typedef struct WlNv2aFlightTex {
    uint32_t tex;  // guest address | NV2A format << 26
    uint32_t hash; // the texels' hash (low 32 bits; a stand-in: its RGBA)
    uint16_t w, h, frame;
    uint8_t kind, levels; // WlNv2aFlightTexKind; mip levels (a stand-in: its stage)
} WlNv2aFlightTex;

// a fault held for an automatic set
typedef struct WlNv2aFlightFault {
    WlFaultSource source;
    unsigned kind, key; // key: source * WL_NV2A_FLIGHT_KINDS + kind
    uint32_t draw, frame,
        count; // its first draw (0: not known) and GX frame since the last take, how many
    const char *what;
} WlNv2aFlightFault;

// The recorder on with `draws` draws kept (0: off, no memory; WL_NV2A_FLIGHT_DRAWS by default) and
// the checkers' faults listened to (`faults`). Called again, it starts over (a test's).
void wl_nv2a_flight_start(unsigned draws, bool faults);
void wl_nv2a_flight_stop(void);
// whether it records
extern bool wl_nv2a_flight_on;

// ---- the recording (the GPU's thread) ----
// the pixel program set (tev_setup: the combiners' words and the stage programs)
void wl_nv2a_flight_program(const uint32_t *words, unsigned count, uint32_t extra);
// a draw after its binds: `entries` the stages' textures (NULL: none), `standins` bit n: stage n
// stood in
void wl_nv2a_flight_draw(uint32_t serial, uint8_t prim, uint32_t count, uint32_t vsh, uint8_t flags,
                         uint8_t why, const WlNv2aTexEntry *const *entries, uint8_t standins);
// a vertex of draw `serial` the geometry check ran, at x, y in the surface's pixels
void wl_nv2a_flight_vertex(uint32_t serial, float x, float y);
// a texture cache entry made or evicted
void wl_nv2a_flight_texture(WlNv2aFlightTexKind kind, const WlNv2aTexEntry *e);
// a stand-in's image written for stage `stage`
void wl_nv2a_flight_standin(unsigned stage, uint32_t phys, uint32_t format_word, uint32_t rgba);
// a present (wl_nv2a_gx_present): the frame's record, and a dump asked for begun
void wl_nv2a_flight_frame(const WlNv2aFlightFrameIn *in);

// ---- the dump ----
// A dump of the ring into `path` asked for, labelled `label` (the set's name): begun at the next
// frame's end, written by the log's writer (the host: at once). False when the recorder is off or a
// dump is still asked for or being written.
bool wl_nv2a_flight_dump(const char *path, const char *label);
// a dump asked for or being written
bool wl_nv2a_flight_busy(void);
// the dumps written so far
uint32_t wl_nv2a_flight_dumps(void);
// The ring now as text, in pieces of up to 4 KB handed to `sink` (false: a write failed): frames
// oldest first, each with its texture events and its draws (the dump's, and the replay's
// WL_XB_FLIGHT); `bytes` its length.
typedef bool (*WlNv2aFlightSink)(void *user, const char *bytes, size_t n);
WlResult wl_nv2a_flight_text(WlNv2aFlightSink sink, void *user, const char *label, uint32_t *bytes);

// ---- the faults ----
// the checkers' listener (fault_note.h); a test may call it directly
void wl_nv2a_flight_fault(WlFaultSource source, unsigned kind, uint32_t draw, const char *what);
// The faults held since the last take (each key once: its first draw and frame, how many), up to
// `max`, all let go; the count of keys held.
unsigned wl_nv2a_flight_faults_take(WlNv2aFlightFault *out, unsigned max);
// every fault by source since the start
void wl_nv2a_flight_fault_totals(uint32_t out[WL_FAULT_SOURCES]);

// the ring's contents, oldest first (tests): the draws, frames and texture events kept now
unsigned wl_nv2a_flight_draws_kept(void);
const WlNv2aFlightDraw *wl_nv2a_flight_draw_at(unsigned i);
unsigned wl_nv2a_flight_frames_kept(void);
const WlNv2aFlightFrame *wl_nv2a_flight_frame_at(unsigned i);
// bytes taken
size_t wl_nv2a_flight_bytes(void);

#ifdef __cplusplus
}
#endif
