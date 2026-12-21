// SPDX-License-Identifier: MIT
// The GPU path's arithmetic as the console made it (the switch "fptrace", WL_XB_FPTRACE on the host): a sample
// of real calls, each with everything it read and what it made, written to the card, so that the host runs
// the same calls again with its own build of the same code and names every bit that differs
// (xbox/tools/xbox_fptrace_check.c, xbox/tools/fptrace_check.py). A check on the console compares two of its
// own paths on the same floating-point unit (vsh.h's native check: the compiled programs against the
// interpreter); this one compares the console with the host, so a mode of the FPU, a deviation of the
// Gekko's arithmetic from what the host's emulation of it assumes (vsh_ps_emulate.py), or a store through
// a wrong GQR shows wherever it reaches the draws.
//
// What is sampled (one call in `every` of each kind, the file's first number, 256 by default; at most `per frame`
// records of each kind in a frame, its third, 2: Halo's frames make some 25000 calls, most of them probes):
//   V  a vertex program's call: its compiled function (one vertex, the outputs a draw reads, a batch, the
//      colours, the four positions of a projection's probes) or the interpreter's, with the constants, the
//      inputs of its first, middle and last vertex and their outputs;
//   F  a fused batch (the Wii's paired singles, xbox/tools/xbox_vsh_pairs.c): its form, its state before the
//      call (the inputs' start values, the pack and sphere constants, the world slot, GQR6 and GQR7), the
//      array bytes the fetch read for its first, middle and last vertex and the words each was given;
//   C  a vertex's colour words (wl_nv2a_color_words_paired's psq_st through GQR6, or wl_nv2a_color_word_with)
//      with the four floats each was made from;
//   X  a vertex's position words (wl_nv2a_position_words) with the clip-space or screen-space position and
//      the viewport's scale, offset and samples they were made with.
// The programs' words (P) are written once each when compiled, the constants (K) as the rows that changed
// since the last ones written.
//
// The file, <dir>/fptrace-NN-PPP.bin (NN the first number free, PPP the part: a part is closed at each
// status line, wl_nv2a_fptrace_status, so that a run that hangs loses at most its last seconds, and at
// WL_NV2A_FPTRACE_PART bytes); all numbers little-endian, the parts of a run read as one stream:
//   "WLFPTR01", u32 part, u32 every, u32 build flags (bit 0: the paired singles' code, WL_XBOX_VSH_PS;
//   bit 1: the Wii), then records: u8 kind, u8 entry, u16 0, u32 payload bytes, the payload (each kind's
//   in nv2a_fptrace.c's writers, which the check's readers mirror).
// The trace writes through the log's writer thread (wl_platform_log_stream_*: at most 256 KB of the heap
// while a part is open) and stops at its byte budget (16 MB by default, the switch file's second number in
// MB). Off, each hook is a load and a branch (WL_NV2A_FPTRACE).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wl/base/base.h"
#include "xbox/gpu/vsh.h"

#ifdef __cplusplus
extern "C" {
#endif

// whether a hook does anything (the trace runs, or a frame hook is set)
extern bool wl_nv2a_fptrace_on;
// (WL_NV2A_FPTRACE_NONE: a program that compiles vsh.c into itself without the trace, xbox_vsh_codegen.c)
#if defined(WL_NV2A_FPTRACE_NONE)
#define WL_NV2A_FPTRACE(call)                                                                                          \
    do {                                                                                                               \
    } while (0)
#else
#define WL_NV2A_FPTRACE(call)                                                                                          \
    do {                                                                                                               \
        if (wl_nv2a_fptrace_on) {                                                                                      \
            call;                                                                                                      \
        }                                                                                                              \
    } while (0)
#endif

enum {
    WL_NV2A_FPTRACE_EVERY = 256,
    WL_NV2A_FPTRACE_BUDGET_MB = 16,
    WL_NV2A_FPTRACE_PER_FRAME = 2,
    WL_NV2A_FPTRACE_PART = 1u << 20,
    // the vertices of a call kept: the first, a middle and the last
    WL_NV2A_FPTRACE_VERTICES = 3,
    // a vertex's words kept (a fused or packed vertex; PackedVertex's are fewer)
    WL_NV2A_FPTRACE_WORDS = 48,
};

// the record kinds
enum {
    WL_NV2A_FPTRACE_PROGRAM = 'P',
    WL_NV2A_FPTRACE_CONSTANTS = 'K',
    WL_NV2A_FPTRACE_VSH = 'V',
    WL_NV2A_FPTRACE_FUSED = 'F',
    WL_NV2A_FPTRACE_COLOR = 'C',
    WL_NV2A_FPTRACE_POSITION = 'X',
};

// a V record's entry: the function the console ran
typedef enum {
    WL_NV2A_FPTRACE_VSH_ONE,       // wl_xbox_vsh_run's compiled function
    WL_NV2A_FPTRACE_VSH_LIVE,      // wl_xbox_vsh_run_live's
    WL_NV2A_FPTRACE_VSH_BATCH,     // wl_xbox_vsh_run_batch's compiled batch
    WL_NV2A_FPTRACE_VSH_COLORS,    // wl_xbox_vsh_run_colors's colours function
    WL_NV2A_FPTRACE_VSH_POSITIONS, // wl_xbox_vsh_run_positions's
    WL_NV2A_FPTRACE_VSH_INTERP_ONE,
    WL_NV2A_FPTRACE_VSH_INTERP_LIVE,
    WL_NV2A_FPTRACE_VSH_INTERP_BATCH,
    WL_NV2A_FPTRACE_VSH_ENTRIES
} WlNv2aFptraceVshEntry;

// a C record's entry
enum { WL_NV2A_FPTRACE_COLOR_PLAIN, WL_NV2A_FPTRACE_COLOR_PAIRED };

// ---- the console's side: the switch and the hooks ---------------------------------------------------------------

// The trace on (every > 0: one call in `every` of each kind; budget_mb: the bytes it may write; per_frame: the records
// of a kind a frame; 0 for the defaults),
// its files in `dir`; or off (every 0: the part open closed). Every hook is off until a trace or a frame hook is on.
void wl_nv2a_fptrace_start(const char *dir, unsigned every, unsigned budget_mb, unsigned per_frame);
// "fptrace" in the title folder (its numbers: every, MB, per frame), the files in <title_dir>/logs; on the host
// WL_XB_FPTRACE=<every>[,<MB>[,<per frame>]] and WL_XB_FPTRACE_OUT=<dir> (the title folder's logs without it)
void wl_nv2a_fptrace_set_switches(const char *title_dir);
// the part open closed (the next record opens the next part), and the counts as a log line
void wl_nv2a_fptrace_status(void);
// A function run at a frame's end on the GPU's thread (the floating-point state the draws are made under:
// xbox/runtime/fpselftest.h), at the first frame and every `frames` after; NULL: none.
void wl_nv2a_fptrace_on_frame(void (*fn)(void *user), void *user, unsigned frames);
// (hooks: a frame's end; a program compiled; a vertex program's call made)
void wl_nv2a_fptrace_frame_end(void);
void wl_nv2a_fptrace_program(const uint32_t *words, unsigned long count, unsigned long hash);
void wl_nv2a_fptrace_vsh(WlNv2aFptraceVshEntry entry, const WlXboxVshProgram *program, const float (*constants)[4],
                         const float (*inputs)[WL_XBOX_VSH_INPUT_COUNT][4], unsigned count, float point_size,
                         const WlXboxVshOutput *outputs, unsigned live);
void wl_nv2a_fptrace_vsh_positions(const WlXboxVshProgram *program, const float (*constants)[4],
                                   const float (*inputs)[4], const float (*points)[4], const float (*clips)[4],
                                   const float (*positions)[4]);
// A fused batch: _begin before form->run (true when this call is sampled: its state kept), _end after it with
// the vertices' words (words_per_vertex of them each, at fused->words[n]).
bool wl_nv2a_fptrace_fused_begin(const WlXboxVshFused *fused);
void wl_nv2a_fptrace_fused_end(const WlXboxVshProgram *program, const WlXboxVshFusedForm *form,
                               const float (*constants)[4], const WlXboxVshFused *fused, unsigned count,
                               unsigned live, unsigned words_per_vertex);
// A colour's words made for count vertices: vertex n's four floats at src + n * stride, its word at words[n][at]
void wl_nv2a_fptrace_colors(int entry, const void *src, size_t stride, uint32_t *const *words, unsigned at,
                            unsigned count);

// The position words of a vertex (vertices_pack's, nv2a_gx.c; the fused forms make the same from the pack
// constants): (x w, y w, -w) in pixels from the clip-space position when it is perspective's and captured,
// else (x, y, depth - 1) from the screen-space position. mul_x, mul_y: to_sx and to_sy multiply (powers of
// two), else sx and sy divide.
typedef struct WlNv2aPositionPack {
    float scale_x, scale_y, offset_x, offset_y, sx, sy, to_sx, to_sy, depth_max, pixel_half;
} WlNv2aPositionPack;

// z / depth_max (z itself for none) in [0, 1], 0 for a NaN (nv2a_gx.c's as_depth)
static inline float wl_nv2a_depth_fraction(float z, float depth_max) {
    float depth = depth_max > 0.0f ? z / depth_max : z;

    if (!(depth >= 0.0f)) {
        return 0.0f;
    }
    return depth > 1.0f ? 1.0f : depth;
}

static inline __attribute__((always_inline)) void wl_nv2a_position_words(const WlNv2aPositionPack *k,
                                                                          const WlXboxVshOutput *v, bool perspective,
                                                                          bool mul_x, bool mul_y, float out[3]) {
    if (perspective && v->clip_captured) {
        // (x w, y w, -w) in pixels (pixel_half: the viewport offset holds Direct3D's half already)
        float cw = v->clip[3];
        float x = v->clip[0] * k->scale_x + k->offset_x * cw, y = v->clip[1] * k->scale_y + k->offset_y * cw;

        out[0] = (mul_x ? x * k->to_sx : x / k->sx) + k->pixel_half * cw;
        out[1] = (mul_y ? y * k->to_sy : y / k->sy) + k->pixel_half * cw;
        out[2] = -cw;
    } else {
        out[0] = (mul_x ? v->position[0] * k->to_sx : v->position[0] / k->sx) + k->pixel_half;
        out[1] = (mul_y ? v->position[1] * k->to_sy : v->position[1] / k->sy) + k->pixel_half;
        out[2] = wl_nv2a_depth_fraction(v->position[2], k->depth_max) - 1.0f;
    }
}

// count vertices' position words made (the packed vertex n's first three words at words[n])
void wl_nv2a_fptrace_positions(const WlNv2aPositionPack *k, const WlXboxVshOutput *outputs, bool perspective,
                               bool mul_x, bool mul_y, uint32_t *const *words, unsigned count);

typedef struct WlNv2aFptraceCounts {
    unsigned long calls[8], records[8]; // (V, F, C, X, P, K by WL_NV2A_FPTRACE_COUNT_*)
    unsigned long bytes, parts, dropped;
} WlNv2aFptraceCounts;
enum {
    WL_NV2A_FPTRACE_COUNT_VSH,
    WL_NV2A_FPTRACE_COUNT_FUSED,
    WL_NV2A_FPTRACE_COUNT_COLOR,
    WL_NV2A_FPTRACE_COUNT_POSITION,
    WL_NV2A_FPTRACE_COUNT_PROGRAM,
    WL_NV2A_FPTRACE_COUNT_CONSTANTS,
};
void wl_nv2a_fptrace_counts(WlNv2aFptraceCounts *out);

// ---- the host's side: the trace read and its calls made again ------------------------------------------------------

// What the check found, by routine (a routine: the kind and its entry, or a program's hash for V and F).
// A component is a float (an output of a vertex program) or a word (a fused or packed vertex's); bit-identical
// or not, and how far apart (ulps: the distance between the two floats' places in the ordered floats, a word
// that is not a float by its bits).
enum {
    WL_NV2A_FPCHECK_SAME,     // the same bits (or both NaNs)
    WL_NV2A_FPCHECK_ULP1,     // 1 ulp apart
    WL_NV2A_FPCHECK_ULP15,    // 2 to 15
    WL_NV2A_FPCHECK_ULP1K,    // 16 to 1023
    WL_NV2A_FPCHECK_FAR,      // 1024 or more, or of another sign
    WL_NV2A_FPCHECK_NAN,      // a NaN against a number
    WL_NV2A_FPCHECK_INF,      // an infinity against a finite number
    WL_NV2A_FPCHECK_CLASSES
};
typedef struct WlNv2aFpcheckRoutine {
    char name[96];
    unsigned long calls, components, classes[WL_NV2A_FPCHECK_CLASSES];
    // (the host ran its compiled function for it, or the interpreter: no function of that hash in its table, or
    // its form not found)
    unsigned long native, interpreted, missing;
} WlNv2aFpcheckRoutine;
enum { WL_NV2A_FPCHECK_ROUTINES = 256 };
typedef struct WlNv2aFpcheck WlNv2aFpcheck;

// A check: the host's table of compiled programs (NULL, 0: the interpreter alone), each difference given to
// report as a line (NULL: none) up to `lines` of them.
WlNv2aFpcheck *wl_nv2a_fpcheck_create(const WlXboxVshNative *natives, unsigned long native_count,
                                      void (*report)(void *user, const char *line), void *user, unsigned lines);
void wl_nv2a_fpcheck_destroy(WlNv2aFpcheck *c);
// One part's bytes, after the parts before it (their programs and constants kept): WL_ERR_FORMAT for a file that
// is not a trace or a record cut short (the records before it checked).
WlResult wl_nv2a_fpcheck_part(WlNv2aFpcheck *c, const uint8_t *data, size_t bytes);
// the routines seen (at most WL_NV2A_FPCHECK_ROUTINES), and the records read
const WlNv2aFpcheckRoutine *wl_nv2a_fpcheck_routines(const WlNv2aFpcheck *c, unsigned *count);
unsigned long wl_nv2a_fpcheck_records(const WlNv2aFpcheck *c);
// a component's class: the console's bits against the host's
int wl_nv2a_fpcheck_classify(uint32_t console, uint32_t host);

#ifdef __cplusplus
}
#endif
