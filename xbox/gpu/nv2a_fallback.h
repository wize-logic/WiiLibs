// SPDX-License-Identifier: MIT
// What the GPU path did other than the title asked, counted (nv2a_fallback.c): nothing skipped, clamped,
// substituted or approximated without a count.
//
// The fallbacks: a named counter for each place xbox/gpu and wl/platform's GX layer leave something out, limit a
// value, put something else in its place or knowingly give a result that is not exact, where no other statistic
// counted it (WlNv2aGxStats, WlNv2aTexCacheStats, WlNv2aStats and the rest keep theirs). A counter is a word
// incremented on that path (one add); its name ("texture.mag-filter-linear") is its place in the README's table
// (xbox/gpu/README.md, "Fallbacks"). The ones that leave a whole draw out are "skips": the draw's kind below names
// the reason.
//
// The draws by kind: each draw the title asked for (WlNv2aStats.draws: a begin/end, or a part of a long one) is
// classified once, at its end (nv2a_kelvin.c wraps the backend's draw), by what the GX backend did with it (its
// counters' moves during the draw, nv2a_gx.h's WlNv2aGxStats):
//   drawn       drawn on GX: of them `exact`, `approx` (combiners or blending approximated) and `standin` (a
//               texture drawn as its average colour; also exact or approximated)
//   hidden      left out: a texture could not be made and the draw blends onto the picture
//   counted     writes nothing: its pixels counted for an occlusion query alone
//   skipped     left out, by reason: stencil-only (writes the stencil alone), stencil-never (the stencil test
//               fails everywhere), unwritten (writes nothing, counts nothing), no-target (no render target), and
//               each skip fallback's name
//   lost        left out with no counter that says why (0, or a fallback still to name: its serial logged)
// asked = drawn + hidden + counted + skipped + lost, frame by frame.
//
// Logged ("kinds" lines, the GPU's tag):
//  - a line for each frame: always while a capture is armed or running and the two frames after it (the set's
//    frames line up with the replay's), and for every frame with the switch "drawkinds" (WL_XB_DRAWKINDS); the
//    replay (xbox_nv2a_replay) prints every frame's;
//      kinds F gx G: asked A drawn D exact E approx P standin S hidden H counted C skipped K lost L
//      kinds F gx G why: <name> N ...   (the frame's skips by reason and every fallback that moved in it)
//    F is the GX backend's frame (from 0), G GX's frame index (wl_gx_frame_index of the frame ended: the set's
//    "picture GX frame", the stream's frame);
//  - each fallback's first time, with its frame and the draw it was in;
//  - totals in the status lines (every 10 s, the GPU's): the kinds since the start and the nonzero fallbacks.
// Each frame's kinds also go into the flight recorder's frame (nv2a_flight.h: its dump's F lines).
// The switch "nokinds" (WL_XB_NOKINDS) turns the draws' classification and its lines off (the counters stay:
// each a single add).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// X(ID, name, kind): kind S a draw left out (skip), C a clamp, U a substitute, A an approximation, I an ignored
// value. The README's "Fallbacks" table says where each one is and what is lost.
#define WL_NV2A_FB_LIST(X) \
    /* draws left out in the GX backend (a draw's kind: skipped, by this name) */ \
    X(DRAW_NO_PROGRAM, "draw.no-program", S) \
    X(DRAW_RING_FENCE, "draw.ring-fence", S) \
    /* the 3D class's methods and the device (nv2a_kelvin.c, nv2a.c) */ \
    X(KELVIN_SHORT, "kelvin.short-begin", S) \
    X(KELVIN_OUTSIDE, "kelvin.outside-begin", S) \
    X(KELVIN_PRIMITIVE, "kelvin.unknown-primitive", I) \
    X(KELVIN_NESTED, "kelvin.nested-begin", U) \
    X(KELVIN_SPLIT, "kelvin.split-sources", U) \
    X(KELVIN_ATTRIB_TYPE, "kelvin.attrib-type", I) \
    X(KELVIN_PROGRAM_BEYOND, "kelvin.program-beyond", S) \
    X(KELVIN_REPORT, "kelvin.report-beyond", S) \
    X(KELVIN_SEMAPHORE, "kelvin.semaphore-beyond", S) \
    X(KELVIN_NOTIFY, "kelvin.notify-unwritten", S) \
    X(KELVIN_SURFACE_FORMAT, "kelvin.surface-format", U) \
    X(KELVIN_TEXCOORD3, "kelvin.texcoord3-old", U) \
    X(DEVICE_DMA_MISSING, "device.dma-missing", U) \
    X(DEVICE_OBJECT_UNBOUND, "device.object-unbound", U) \
    X(DEVICE_REGISTERS_FULL, "device.registers-full", S) \
    /* states a draw asks for that nothing reads (counted at each draw that has them) */ \
    X(STATE_Z_FLOAT, "state.z-float", I) \
    X(STATE_W_BUFFER, "state.w-buffer", I) \
    X(STATE_POLYGON_MODE, "state.polygon-mode", I) \
    X(STATE_FLAT_SHADE, "state.flat-shade", I) \
    X(STATE_LOGIC_OP, "state.logic-op", I) \
    X(STATE_POINT_PARAMS, "state.point-params", I) \
    X(STATE_POINT_SIZE, "state.point-size", U) \
    X(STATE_LINE_WIDTH, "state.line-width", U) \
    X(STATE_LOD_CLAMP, "state.texture-lod-clamp", I) \
    X(STATE_ANISOTROPY, "state.texture-anisotropy", I) \
    X(STATE_COLOR_KEY, "state.texture-color-key", I) \
    X(STATE_SIGNED, "state.texture-signed", I) \
    /* vertex programs (vsh.c's builds and interpreter, nv2a_pipeline.c) and raster state (nv2a_raster.c) */ \
    X(VSH_LONG, "vsh.too-long", C) \
    X(VSH_CONSTANT_WRITE, "vsh.constant-write", I) \
    X(VSH_CONSTANT_INDEX, "vsh.constant-index", C) \
    X(VSH_TEMPORARY_HIGH, "vsh.temporary-high", U) \
    X(VSH_MAC_UNDEFINED, "vsh.mac-undefined", I) \
    X(PIPE_Q_ZERO, "pipe.q-zero", S) \
    X(PIPE_PROJECTIVE_3D, "pipe.projective-3d", U) \
    X(PIPE_FOG_OFF, "pipe.fog-off", S) \
    X(PIPE_CLEAR_FORMAT, "pipe.clear-format", A) \
    X(RASTER_COMPARE, "raster.compare-unknown", U) \
    /* the GX backend (nv2a_gx.c) */ \
    X(GX_COLOR_MASK_PART, "gx.color-mask-part", U) \
    X(GX_KILL_TEST, "gx.kill-test-dropped", U) \
    X(GX_OFFSET_POSITIVE, "gx.offset-positive", I) \
    X(GX_OFFSET_SCALE, "gx.offset-scale", I) \
    X(GX_TARGET_CROPPED, "gx.target-cropped", C) \
    X(GX_CLIP_EMPTY, "gx.clip-empty", U) \
    X(GX_FIT_FAILED, "gx.fit-failed", U) \
    X(GX_FIT_UNCLIPPED, "gx.fit-unclipped", U) \
    X(GX_DEPTH_SQUEEZED, "gx.depth-squeezed", A) \
    X(GX_DEPTH_WINDOW, "gx.depth-window-unheld", I) \
    X(GX_TARGET_UNSERVED, "gx.target-unserved", U) \
    X(GX_WRAP_CLAMPED, "gx.wrap-clamped", U) \
    X(GX_MIN_FILTER, "gx.min-filter", U) \
    X(GX_MAG_FILTER, "gx.mag-filter", U) \
    X(GX_LOD_BIAS, "gx.lod-bias-clamped", C) \
    X(GX_TEXTURE_UNBOUND, "gx.texture-unbound", S) \
    X(GX_KEEP_NO_SLOT, "gx.keep-no-slot", S) \
    X(GX_READERS_FULL, "gx.readers-full", S) \
    X(GX_SCREEN_DEPTH_BELOW, "gx.screen-depth-below", C) \
    X(GX_SCREEN_DEPTH_ABOVE, "gx.screen-depth-above", C) \
    X(GX_SPOT_BEHIND, "gx.spot-behind", U) \
    X(GX_QUERY_UNREADABLE, "gx.query-unreadable", U) \
    X(GX_QUERY_ABSURD, "gx.query-absurd", U) \
    X(GX_QUERY_OVER, "gx.query-over", U) \
    X(GX_QUERY_LONG, "gx.query-long", A) \
    X(GX_QUERY_DRAWN, "gx.query-drawn-area", A) \
    X(GX_PROJECTED_AFFINE, "gx.projected-affine", A) \
    X(GX_CLEAR_PART, "gx.clear-part", U) \
    /* textures (nv2a_texture.c, nv2a_texcache.c, xbox_tex.c: counted at each image made, or each state read) */ \
    X(TEX_VOLUME, "texture.volume-as-2d", U) \
    X(TEX_CUBE_SPHERE, "texture.cube-as-sphere", A) \
    X(TEX_CUBE_FACE, "texture.cube-as-face", U) \
    X(TEX_PALETTE_UNREADABLE, "texture.palette-unreadable", U) \
    X(TEX_PALETTE_RGB5A3, "texture.palette-rgb5a3", A) \
    X(TEX_DXT_ALPHA_I4, "texture.dxt-alpha-i4", A) \
    X(TEX_V16_NEGATIVE, "texture.v16-negative", C) \
    X(TEX_DEPTH_TOP, "texture.depth-top-byte", A) \
    X(TEX_R6G5B5, "texture.r6g5b5", A) \
    X(TEX_LEVELS_OVER, "texture.levels-over-1024", S) \
    X(TEX_PITCH_RAISED, "texture.pitch-raised", C) \
    X(TEX_P8_GREY, "texture.p8-grey", U) \
    X(TEX_HASH_SAMPLED, "texture.hash-sampled", A) \
    X(TEX_WRAP_IGNORED, "texture.wrap-ignored", I) \
    X(TEX_DEFER_FULL, "texture.defer-full", S) \
    /* pixel programs (psh.c, psh_bias.c: counted at each translation) */ \
    X(PSH_DOT_FOLDED, "psh.dot-folded", C) \
    X(PSH_TEXTURE_ABSENT, "psh.texture-absent", U) \
    X(PSH_FOG_ALPHA, "psh.fog-alpha-one", U) \
    X(PSH_REGISTER_ZERO, "psh.register-zero", I) \
    X(PSH_COMBINERS_OVER, "psh.combiners-over-8", C) \
    X(PSH_UNBIAS_SUM_OLD, "psh.unbias-sum-old", A)

// The fixes this work made, each with its old form as a switch (a file in the title folder, WL_XB_<NAME> on the host:
// nv2a_fallback.c's k_fixes, xbox/README.md's rows). wl_nv2a_fix_on(id): the fix is on (its switch absent)
typedef enum WlNv2aFix {
    WL_NV2A_FIX_UNBIAS_SUM, // unbiassumold: psh_bias.c's V1R0_SUM at register 14
    WL_NV2A_FIX_QUERY_EDGE, // queryedgeold: an occlusion query's cells within the view
    WL_NV2A_FIX_TEXCOORD3,  // texcoord3old: TEXCOORD3_4F/4S at 0x1620, 0x1630
    WL_NV2A_FIX_QUERY_SURE, // querysureold: an occlusion query never answered hidden by our own error (query_count)
    WL_NV2A_FIXES
} WlNv2aFix;
// the fixes switched off (bit n: fix n's old form), read with the other switches (wl_nv2a_fb_set_switches)
extern uint32_t wl_nv2a_fixes_off;
static inline bool wl_nv2a_fix_on(WlNv2aFix id) {
    return (wl_nv2a_fixes_off & (1u << id)) == 0;
}

typedef enum WlNv2aFb {
#define WL_NV2A_FB_ENUM(id, name, kind) WL_NV2A_FB_##id,
    WL_NV2A_FB_LIST(WL_NV2A_FB_ENUM)
#undef WL_NV2A_FB_ENUM
    WL_NV2A_FB_COUNT
} WlNv2aFb;

// the counts since the start (the GPU's thread writes them; a reader elsewhere may see one a step late)
extern uint32_t wl_nv2a_fb_counts[WL_NV2A_FB_COUNT];
// the last skip taken in the draw under way, the last fallback taken (WlNv2aFb + 1; 0: none): read and cleared at a
// draw's end (a fallback's first time named with its draw)
extern uint32_t wl_nv2a_fb_skip_taken, wl_nv2a_fb_touched;

#if defined(WL_NV2A_FB_NONE)
// (a tool that builds a file of the GPU path alone, without the counters: xbox_vsh_codegen's vsh.c)
static inline void wl_nv2a_fb(WlNv2aFb id) {
    (void)id;
}
static inline void wl_nv2a_fb_n(WlNv2aFb id, uint32_t n) {
    (void)id, (void)n;
}
#else
// a fallback taken (once, or n times: n a condition's 0 or 1 most often)
static inline void wl_nv2a_fb(WlNv2aFb id) {
    wl_nv2a_fb_counts[id]++;
    wl_nv2a_fb_touched = (uint32_t)id + 1u;
}
static inline void wl_nv2a_fb_n(WlNv2aFb id, uint32_t n) {
    wl_nv2a_fb_counts[id] += n;
    wl_nv2a_fb_touched = n != 0 ? (uint32_t)id + 1u : wl_nv2a_fb_touched;
}
#endif
// a draw left out for this reason (a skip fallback): counted, and the draw's kind
static inline void wl_nv2a_fb_skip(WlNv2aFb id) {
    wl_nv2a_fb(id);
    wl_nv2a_fb_skip_taken = (uint32_t)id + 1u;
}
// a fallback's name ("?" beyond the list) and kind letter (S, C, U, A, I)
const char *wl_nv2a_fb_name(unsigned id);
char wl_nv2a_fb_kind(unsigned id);
// every count to 0 (a test's; the kinds too)
void wl_nv2a_fb_reset(void);

// ---- the draws by kind ----
typedef enum WlNv2aKind {
    WL_NV2A_KIND_ASKED,
    WL_NV2A_KIND_DRAWN,
    WL_NV2A_KIND_EXACT,
    WL_NV2A_KIND_APPROX,
    WL_NV2A_KIND_STANDIN,
    WL_NV2A_KIND_HIDDEN,
    WL_NV2A_KIND_COUNTED,
    WL_NV2A_KIND_SKIPPED,
    WL_NV2A_KIND_LOST,
    // the skips the backend's own counters name (the fallbacks' skips are by their counters)
    WL_NV2A_KIND_SKIP_STENCIL_ONLY,
    WL_NV2A_KIND_SKIP_STENCIL_NEVER,
    WL_NV2A_KIND_SKIP_UNWRITTEN,
    WL_NV2A_KIND_SKIP_NO_TARGET,
    WL_NV2A_KINDS
} WlNv2aKind;
// a kind's name in the lines ("asked", ..., "stencil-only")
const char *wl_nv2a_kind_name(unsigned kind);

struct WlNv2aGxStats;
struct WlNv2a;
// The GX backend's live counters, read at each draw's start and end, for the draws of device `dev` (nv2a_gx.c's
// wl_nv2a_gx_attach; the last attached is the one classified), and let go (wl_nv2a_gx_destroy: nothing when
// another was attached since)
void wl_nv2a_kinds_attach(const struct WlNv2a *dev, const struct WlNv2aGxStats *live);
void wl_nv2a_kinds_detach(const struct WlNv2aGxStats *live);
// the switches: a line for every frame (drawkinds); the classification off (nokinds)
void wl_nv2a_kinds_setup(bool every_frame, bool off);
// the switches read: the files in `title_dir` (NULL: none) and, on the host, WL_XB_DRAWKINDS, WL_XB_NOKINDS and the
// fixes' WL_XB_<NAME> (nv2a_gx.c's wl_nv2a_gx_set_switches); the host's replay reads its environment alone
void wl_nv2a_fb_set_switches(const char *title_dir);
// whether draws are classified (attached and not off)
extern bool wl_nv2a_kinds_on;
// (nv2a_kelvin.c, around the backend's draw) a draw of `dev` begun, ended
void wl_nv2a_kinds_draw_begin(const struct WlNv2a *dev);
void wl_nv2a_kinds_draw_end(const struct WlNv2a *dev, uint32_t serial);
// (nv2a_gx.c's present) a frame ended: `frame` the backend's, `gx_frame` GX's index of it; `log` a line asked for
// (a capture armed or running)
void wl_nv2a_kinds_frame(uint32_t frame, uint32_t gx_frame, bool log);
// the kinds of the last frame ended, since the start
void wl_nv2a_kinds_last(uint32_t out[WL_NV2A_KINDS]);
void wl_nv2a_kinds_totals(uint32_t out[WL_NV2A_KINDS]);
// The status lines (the kinds since the start, the nonzero fallbacks; the GPU's status: xbox/runtime)
void wl_nv2a_fb_status(void);
// The frame's lines as text (`what` 0: the kinds line, 1: the why line) into out (a test's, and the lines'):
// the length written
size_t wl_nv2a_kinds_line(unsigned what, char *out, size_t size);

#ifdef __cplusplus
}
#endif
