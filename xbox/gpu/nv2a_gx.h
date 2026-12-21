// SPDX-License-Identifier: MIT
// The NV2A's draws on GX (nv2a_gx.c): the backend (nv2a.h) that draws what a title's push buffers
// ask for. Target wl_xbox_gx; it calls only wl/platform (the direct GX layer, render targets, TEV
// programs), so it builds and runs everywhere, over libogc on the Wii and over the host's recorder
// elsewhere (host/gx_direct_host.h), where tests see what it would have drawn.
//
// What it does, OpenCE-Wii's Direct3D device on GX (d3d8_gx.c) reorganized around the NV2A's state:
//  - vertices on the processor: each draw's vertices fetched, run through the title's vertex
//    program (xbox/gpu/vsh), and sent to GX in screen space through an orthographic projection with
//    the depth range, or, for a program that divides by its clip-space w, as (x w, y w, -w) through
//    a perspective projection whose depth a + b / w is fitted from the draw's vertices (so GX clips
//    at the eye and interpolates for the perspective); the far plane moved so nothing is clipped
//    there;
//  - the pixel stage: the combiners translated to TEV (xbox/gpu/psh through its cache, with a title's
//    recipe hook), the fog a ramp texture the translation reads; a program beyond GX falls back to
//    texture 0 modulated by the diffuse colour;
//  - textures converted into GX's formats and kept (nv2a_texcache.h);
//  - the raster state: blending (GX's factors; constant colours, MIN, MAX and src - dst
//    approximated), depth, alpha test, culling by the NV2A's own rule on the screen winding (GX's
//    sense measured once), colour masks; the stencil, which GX has not, as depth layers (nv2a_stencil.h);
//  - surfaces: the EFB is the back buffer for the frame (A8R8G8B8 640x480 with a depth); a draw into
//    another surface takes the EFB through wl/platform's render targets, and its pixels are copied
//    into an image a texture of the same address then samples;
//  - clears: the frame's first full clear is GX's own copy clear; the rest are quads;
//  - presenting: a frame is copied to the display when the title says it finished its back buffer
//    (FLIP_INCREMENT_WRITE), when it starts drawing another screen-sized surface, or when the
//    display is flipped to the surface still in the EFB.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "xbox/gpu/nv2a.h"
#include "xbox/gpu/nv2a_texcache.h"
#include "xbox/gpu/nv2a_vcache.h"
#include "xbox/gpu/psh.h"
#include "xbox/gpu/psh_cache.h"
#include "xbox/gpu/vsh.h"

typedef struct WlNv2aGx WlNv2aGx;

typedef struct WlNv2aGxConfig {
    // vertex programs compiled ahead of time (xbox/tools/xbox_vsh_codegen.c), or NULL
    const WlXboxVshNative *natives;
    unsigned long native_count;
    // called for each vertex program decoded (its instructions, four words each, and whether it was
    // among the natives), to list a title's programs for compiling ahead of time (NULL: none)
    void (*program_decoded)(void *user, const uint32_t *words, unsigned long count, bool native);
    void *program_user;
    // a title's pixel programs made by hand (NULL: none), copied
    const WlXboxPshRecipe *recipe;
    // the converted textures' budget and memory (zero: 4 MiB from aligned_alloc; flush NULL: the
    // images committed for the GPU, wl_gpu_buffer_commit)
    WlNv2aTexCacheConfig textures;
    // the vertex arrays kept for GX to read by index (nv2a_vcache.h: budget 0, none; flush NULL: the
    // arrays committed for the GPU): a draw through the transform unit whose attributes are all
    // kept sends its indices alone
    WlNv2aVCacheConfig vertices;
    // the back buffer's size in EFB pixels (0: 640 x 480)
    uint32_t width, height;
    // keep the EFB without a destination alpha (RGB8_Z24; default: RGBA6_Z24, 6 bits a channel, as
    // a title that blends by the destination's alpha needs)
    bool no_efb_alpha;
    // every vertex through the program on the processor, never GX's transform unit (the draws whose
    // live outputs are affine in their inputs otherwise go to the transform unit: not to the bit)
    bool no_xf;
    // a colour affine in one input but not passed as it is (a directional light's dot product) left
    // to the processor, not lit by GX from the input as a normal
    bool no_xf_light;
    // a skinned model's d0 (a program of the light shape whose position stays on the processor: its
    // lit fused form, WlXboxVshFusedKey.lit) made by the processor, not lit by GX from the normal the
    // form sends
    bool no_xf_skin;
    // the processor does not wait for GX at the end of a frame (wl_gx_set_frame_overlap): it goes on
    // with the next one while GX draws this one; the caches keep what GX may still read one frame
    // longer
    bool overlap;
    // the render targets always of the heap (textures.alloc), never a free piece of the textures'
    // arena (wl_nv2a_texcache_spare_alloc), which they otherwise take first when it has one
    bool targets_on_heap;
    // the processor's vertices made the general way (fetched, run and packed one after another), not
    // fused where the program has the draw's form (the arrays read, the program run and GX's words
    // written in one loop: WlXboxVshFusedProc, the Wii's)
    bool no_fused;
    // a draw whose position is the transform unit's (the program run for the rest) made the general way,
    // not by its program's fused form for it (WL_XBOX_VSH_FUSED_XF: v0 sent as fetched)
    bool no_fused_xf;
    // called for each batch of a draw that could run fused (the program's hash, the form, the vertices
    // made, whether its program had the form), to list the forms a title draws (NULL: none)
    void (*fused_seen)(void *user, unsigned long hash, const WlXboxVshFusedKey *key, unsigned vertices, bool fused);
    void *fused_user;
    // each perspective draw's depth a + b / w checked against the program's own depth at every vertex
    // (wl_nv2a_gx_last_depth_check): a diagnostic, the program run twice for a draw's positions
    bool depth_check;
    // an occlusion query counted by its area alone (no GX sync, no EFB reads): as before the depth test
    bool query_by_area;
} WlNv2aGxConfig;

// Where a draw's vertices were transformed, and why not further on (WlNv2aGxStats.xf_why_*)
typedef enum WlNv2aGxXfWhy {
    WL_NV2A_GX_XF_INDEXED,        // GX's transform unit, the arrays read by GX (the indices sent)
    WL_NV2A_GX_XF_SENT_SOURCE,    // ...the inputs sent: not from the arrays, or the vertex cache off
    WL_NV2A_GX_XF_SENT_SPAN,      // ...the inputs sent: indices beyond the cache's span
    WL_NV2A_GX_XF_SENT_ARRAY,     // ...the inputs sent: an array the cache could not keep
    WL_NV2A_GX_XF_POS_OUTPUTS,    // the position alone on it: fog, point size or a back colour live
    WL_NV2A_GX_XF_POS_COLOR,      // ...a colour not affine in one input (lit, or of several inputs)
    WL_NV2A_GX_XF_POS_COLOR_MIX,  // ...a colour affine in one input, but neither it as it is nor constant
    WL_NV2A_GX_XF_POS_TEXCOORD,   // ...a coordinate not affine in one input
    WL_NV2A_GX_XF_POS_SPHERE,     // ...a sphere map
    WL_NV2A_GX_XF_POS_PROJECTIVE, // ...a projective coordinate whose q varies
    WL_NV2A_GX_XF_POS_COORD,      // ...a coordinate's input not streamed, or of more than two components
    WL_NV2A_GX_XF_OFF,            // the processor's program: the transform unit off (no_xf)
    WL_NV2A_GX_XF_FIXED,          // ...the fixed-function mode (no program)
    WL_NV2A_GX_XF_COUNTING,       // ...the draw counts pixels
    WL_NV2A_GX_XF_EMPTY,          // ...too few vertices
    WL_NV2A_GX_XF_IMMEDIATE,      // ...the attributes' current values (immediate vertices)
    WL_NV2A_GX_XF_STRUCTURE,      // ...a position not affine in v0 alone
    WL_NV2A_GX_XF_POSITION,       // ...a position not an array of three floats
    WL_NV2A_GX_XF_CLIP_W,         // ...a perspective draw whose clip-space w is not captured
    WL_NV2A_GX_XF_SCREEN,         // ...a screen-space draw whose w is not 1 or whose depth varies
    WL_NV2A_GX_XF_PASSES,         // ...a pass over vertices another pass made by the processor (pass-route)
    WL_NV2A_GX_XF_WHYS
} WlNv2aGxXfWhy;

// Why a draw was approximated (WlNv2aGxStats.approx_why: each approximated draw counted once, by its
// combiners' first reason, else its raster state's): psh.h's WL_XBOX_PSH_APPROX_* for the combiners
// (WL_XBOX_PSH_APPROX_NONE: one no reason was given for), then the draw path's
enum {
    WL_NV2A_GX_APPROX_BEYOND = WL_XBOX_PSH_APPROX_COUNT, // combiners beyond GX: texture 0 times the colour
    WL_NV2A_GX_APPROX_BLEND_MINMAX,   // blending by min or max (GX blends by factors or subtracts)
    WL_NV2A_GX_APPROX_BLEND_SUBTRACT, // a subtraction GX's (d - s, factors one) is not
    WL_NV2A_GX_APPROX_BLEND_CONSTANT, // a constant factor not 0 or 1 in the channels it gives
    WL_NV2A_GX_APPROX_BLEND_COLOR,    // a colour factor GX has not (a side's own colour, saturate, unknown)
    WL_NV2A_GX_APPROX_KILL_FLOOR,     // alpha kill: no konst colour or stage for a passing alpha's floor
    WL_NV2A_GX_APPROX_KILL_STAGE,     // alpha kill: no stage, coordinate or swap table for a stage's kill
    WL_NV2A_GX_APPROX_WHYS
};

// What a drawn draw's textures were, beside what the title asked for (the "textures seen" account:
// the causes a person sees as a surface without its texture, popping, flicker or another texture),
// a draw counted once for each cause it has:
typedef enum {
    WL_NV2A_GX_SEEN_STOOD_IN, // a texture that could not be made drawn as a stand-in of its average colour
    WL_NV2A_GX_SEEN_HIDDEN,   // a draw left out for a texture that could not be made (an effect, a decal)
    WL_NV2A_GX_SEEN_PUT_OFF,  // ...of those two, the frame budget's: a new texture put off to a later frame
    WL_NV2A_GX_SEEN_MADE,     // a texture made at this draw, new to the cache (it appears now: popping in)
    WL_NV2A_GX_SEEN_REMADE,   // a texture made again at this draw: the write watch saw its guest pages stored to
    WL_NV2A_GX_SEEN_EVICTED,  // ...of the made ones, one the cache evicted not long before (the arena thrashing)
    WL_NV2A_GX_SEEN_IN_USE,   // ...of the made again, in place while the GPU may still read the old image
    WL_NV2A_GX_SEEN_REDUCED,  // a texture kept smaller for want of memory (its largest levels left out)
    WL_NV2A_GX_SEEN_TMEM,     // a map in texture memory of a kind libogc never lays out (gx_shadow.h:
                              // wl_gx_shadow_tmem_unlike: a 32-bit texture's halves of two sizes or in one
                              // bank, a colour-indexed one in the TLUTs' bank), on the console only a risk
    WL_NV2A_GX_SEEN_MIP,      // a mipmapped colour-indexed texture drawn with its nearest level (no blend)
    WL_NV2A_GX_SEEN_DROPPED,  // a bound texture the pixel program does not sample (beyond GX, or left out)
    WL_NV2A_GX_SEEN_SCREEN,   // a texture that is the picture being drawn (in the EFB): left unbound, read as 0
    WL_NV2A_GX_SEEN_WHITE,    // ...of the stood in, one whose stand-in is near white (each channel >= 224)
    WL_NV2A_GX_SEEN_CAUSES
} WlNv2aGxSeen;
// the cause's short name in the log ("stood in", ...)
const char *wl_nv2a_gx_seen_name(unsigned cause);

typedef struct WlNv2aGxStats {
    uint32_t draws, vertices, clears, quad_clears, frames;
    uint32_t stencil_skipped;     // draws with the stencil test that write only the stencil (skipped)
    // the other draws with the stencil test by what GX makes of it (wl_nv2a_stencil_plan): drawn as if it passed where
    // GX has no form of it (and a stencil-only draw whose writes are lost); given exactly (the layer, the second
    // bit); a test that passes wherever it is asked and writes nothing (no effect); one that fails everywhere
    // (not drawn)
    uint32_t stencil_ignored, stencil_exact, stencil_noop, stencil_never;
    uint32_t stencil_second_marks, stencil_second_tests; // the second bit's marks and tests, of the exact ones
    uint32_t stencil_depth_saves, stencil_depth_restores, stencil_save_failed; // ...its depth kept, put back, no memory
    // draws that test the layer's bit set with the depth test (the flash, the ammunition counter): the world's depth
    // lifted out of their reach (a depth copy and a quad, put back as the second bit's), and lifts with no copy (the
    // draw then ignored, over the world)
    uint32_t stencil_lifts, stencil_lift_failed;
    uint32_t target_draws;        // draws into a surface other than the back buffer
    uint32_t target_skipped;      // ... that had no render target (no memory, a size or format GX has not)
    uint32_t targets_written;     // targets the guest stored to after their image was made
    uint32_t border_clamped;      // textures bound with border addressing, clamped to their edge
    uint32_t frames_kept;         // finished back buffers kept as a texture (a title that reads one it showed)
    uint32_t kept_frame_reads;    // texture binds the kept frame served
    uint32_t kept_frame_misses;   // reads of a displayed surface other than the kept frame's (an older picture)
    uint32_t screen_reads_unserved; // reads of a picture GX drew that no park or kept frame served (no texture)
    // targets that took the EFB with clears alone and then read the picture: the EFB taken again, the
    // picture parked whole ("noparkretake")
    uint32_t picture_retakes;
    uint32_t textures_unread;     // stage textures not looked up: no combiner reads them (stages 1-3)
    uint32_t textures_disabled;   // ...the stage disabled (D3D's texture NULL: CONTROL0's enable 0)
    uint32_t textures_unsampled;  // ...a stage program that samples none (pass-through, clip plane, DOT_ZW, dot product)
    uint32_t textures_stood_in;   // stage textures that could not be made, bound as a stand-in of their average colour
    uint32_t standin_hidden;      // draws not drawn: a texture could not be made and they blend onto the picture
    // the time from one present to the next (the processor's clock): the longest, and the frames by
    // their time, under 34, 67, 100, 150 and 250 ms and longer
    uint32_t frame_us_worst;
    uint32_t frames_by_time[6];
    uint32_t programs_unusable;   // draws whose combiners GX cannot hold (texture 0 times colour)
    uint32_t approximations;      // draws whose combiners or blending were approximated
    uint32_t approx_why[WL_NV2A_GX_APPROX_WHYS]; // ...by reason (wl_nv2a_gx_approx_name)
    uint32_t vertices_reused;     // vertices of indexed draws taken from the ones already run
    uint32_t vertices_fused;      // vertices made by a fused batch (no_fused)
    uint32_t perspective_draws;   // draws through the perspective projection
    uint32_t fits_made;           // ...whose depth a + b / w was fitted for a transform not seen
    uint32_t fits_shared;         // ...that used the fit kept for their transform
    uint32_t fits_memo;           // ...of them, kept for their transform in the frame: their vertices not run
    // passes over the vertices of a draw that wrote the depth this frame with the same transform, which took its
    // fit (fit-reuse); of those testing that depth without writing it (z EQUAL, LEQUAL), the ones whose
    // transform's fit had moved since: each fails z over most of its pixels when drawn with the moved fit
    // ("fitreuseold": a cutscene's ship left white). Counted with the switch on or off
    uint32_t fits_writer, fits_writer_differ;
    // z EQUAL passes (no depth write) over vertices no depth-writing draw of the frame had: drawn with their
    // transform's fit, the class's remainder if they fail (a pass from other vertices than its base pass's)
    uint32_t fits_pass_alone;
    // passes over one surface's vertices whose positions were made another way than a pass of this frame before
    // them over the same vertices (GX's transform unit from the arrays, it from the processor's world positions,
    // or the processor alone): on the console the unit's product is not the processor's, and a z LEQUAL or EQUAL
    // pass over the other's depth fails over much of the surface (gxconf's cpu_over_xf: 33,335 of 45,390
    // samples). Counted with the switch "passrouteold" on or off; pass_split_ways[first][later] by way (0 the
    // unit from the arrays, 1 from world positions, 2 the processor). pass_routed: draws the transform unit could
    // have made that the processor made because another pass over their vertices was the processor's (pass-route)
    uint32_t pass_split_draws, pass_split_vertices, pass_split_ways[3][3];
    uint32_t pass_routed_draws, pass_routed_vertices;
    uint32_t xf_draws;            // draws whose vertices GX's transform unit transformed
    uint32_t xf_vertices;         // ...and their vertices
    uint32_t xf_position_draws;   // draws whose positions alone it transformed (the rest the program's)
    uint32_t xf_texgen_draws, xf_texgen_vertices; // draws whose coordinates GX made from an input (texgen_xf_plan)
    uint32_t xf_lit_draws;        // of the xf draws, those whose colours GX lit from a normal
    uint32_t index_ffff_draws;    // indexed draws whose indices span 65536 elements (index 0xFFFF: GX skips it)
    uint32_t xf_lit_over;
    uint32_t xf_lit_nonunit;      // colours not lit by GX: their input, its normal, not of unit length at a vertex         // lit draws (xf and skinned) with a light's colour over 1, clamped at 255 (gx-vertex-xf)
    // of the processor's draws, those whose d0 GX lit from the normal a lit fused form sent, and
    // their vertices (no_xf_skin)
    uint32_t skin_lit_draws, skin_lit_vertices;
    uint32_t projected_draws;     // draws with a projective coordinate whose q varies: divided by GX per pixel
    uint32_t unwritten_counted;   // draws that write nothing (no colour, no depth) counting pixels: counted, not drawn
    uint32_t unwritten_skipped;   // ...and not counting: skipped
    uint32_t queries_tested;      // counted draws whose pixels were depth-tested against the EFB (else their area)
    uint32_t query_syncs;         // ...GX synced before their reads (once a run of them, again after a depth write)
    uint32_t queries_refined;     // ...found hidden on the grid and read again on a finer one (querysureold: not)
    uint32_t queries_refound;     // ...of them found seen there
    uint32_t indexed_draws;       // draws through the transform unit that sent their indices alone
    uint32_t color_slot_draws;    // ...whose colour 0 was sent with each vertex as their colour 1 is (colorslotold)
    uint32_t indexed_vertices;    // ...and their vertices
    uint32_t raster_kept;         // draws that left GX's raster state as the draw before (unchanged)
    uint32_t textures_kept;       // ...its textures
    uint32_t texture_stages;      // textures bound to a stage (the draws that did not keep them)
    uint32_t texture_objects_kept; // ...and alphas apart, whose GX object was the one made before
    uint32_t combiners_kept;      // ...its pixel program
    uint32_t programs_unbiased;   // programs whose signed sums were made unsigned (psh_bias.h)
    uint32_t xf_why_draws[WL_NV2A_GX_XF_WHYS];    // draws by where their vertices were transformed
    uint32_t xf_why_vertices[WL_NV2A_GX_XF_WHYS]; // ...and their vertices
    uint64_t xf_why_bytes[WL_NV2A_GX_XF_WHYS];    // ...and their vertices' bytes in the FIFO (the console's)
    // position-alone draws whose positions GX read from the vertex cache's arrays, and their vertices
    uint32_t position_indexed_draws, position_indexed_vertices;
    // ...those the cache refused their positions (the arrays' lookup NULL: full, a fence kept, an array refused)
    uint32_t position_refused_draws;
    uint32_t probes_kept;         // the program's outputs for fixed inputs kept from a draw before (draw cuts)
    // the processor's draws whose vertices GX read from their slots by index ("nomadeindex"), their
    // vertices sent, the slots their vertices were made into; the draws refused slots (too large, or
    // no ring) and those whose layout the slots did not match (sent whole); the ring's fences, the
    // waits for GX to pass one, its laps; the bytes of slots written (whole 32-byte lines); the draws
    // whose slots are five words or fewer (more than one slot a batch kept for made_flush's line), and
    // their vertices
    uint32_t made_draws, made_sent, made_vertices, made_refused, made_unmatched, made_fences, made_waits, made_laps;
    uint64_t made_bytes;
    uint32_t made_small_draws, made_small_vertices;
    // GX's vertex cache invalidated (GX_InvVtxCache): in all, for the made ring (ringinvold: each chunk entered),
    // and the ring's chunks entered again before MADE_REUSE_SAFE bytes of it were placed since they were left; the
    // draws whose slots began in the ring's reserve, the lines the transform unit's flush strip keeps in GX's
    // vertex cache (only with ringzeroold: each lap's first, read stale)
    uint32_t vc_invalidates, made_invalidates, made_near, made_in_reserve;
    // GX's texture cache invalidated by the draw path (an image made, remade or stood in since the last; once a
    // frame), and of those the frames' (wl/platform's after each EFB copy are WlGxStats.tex_invalidates')
    uint32_t tex_invalidates, tex_invalidates_frame;
    // the textures seen (WlNv2aGxSeen): the draws drawn or hidden for a texture, and of them those with
    // each cause; seen_frame_* the same for the last frame finished
    uint32_t seen_draws, seen[WL_NV2A_GX_SEEN_CAUSES];
    uint32_t seen_frame_draws, seen_frame[WL_NV2A_GX_SEEN_CAUSES];
    // draws with a texture stage's alpha kill (alphakillold), and of them those it was approximated for: an alpha
    // test that passes 0 kept alone, no TEV stage or konst colour left for the kill
    uint32_t alpha_kill_draws, alpha_kill_approximated;
    // draws whose depth window culls beyond the far plane, its CLIP_MAX: GX clips there (depthwindowold)
    uint32_t depth_window_draws;
    // draws blended by MAX given exactly in two GX passes (minmaxold): a primitive at a time (blend_max_split, of
    // blend_max_pieces primitives) or over the whole draw (a strip or fan, or maxwhole: exact where it does not
    // overlap itself); approximated in one pass (blend_max_one: counting pixels, the stencil test, minmaxold); draws
    // blended by MIN, approximated (s d: GX's blender cannot invert the source)
    uint32_t blend_max_split, blend_max_pieces, blend_max_whole, blend_max_one, blend_min;
    // textures bound with a LOD bias (lodbiasold)
    uint32_t lod_bias_textures;
    // memory the GPU may still read kept from the processor because a wait for the GPU timed out or its fence
    // said it had not retired the frame that read it (RVL SDK GX.pdf 13.6 p145, 13.6.1 p145): vertex arrays held
    // pending or not evicted, draws skipped for the made ring or a stand-in, render targets and parks not given
    // back. With fenceold, the times such memory was reused all the same. 0 in a run whose GX waits all passed
    uint32_t fence_kept;
} WlNv2aGxStats;

// the reason's words (psh.h's for the combiners')
const char *wl_nv2a_gx_approx_name(unsigned why);
// the `count` reasons that approximated the most draws, as "N name, N name" (most first; "none" when no draw
// was), into `out` (always terminated); returns its length
unsigned wl_nv2a_gx_approx_top(const WlNv2aGxStats *stats, unsigned count, char *out, unsigned size);

// The draw path's cuts of 2026-10-18 (on by default): the program's outputs for fixed inputs kept
// from draw to draw while the program and its constants are the same. Off, every draw makes them
// as before: the boot code turns them off for a file "nodrawcuts" in the title's folder (and
// WL_XB_NODRAWCUTS on the host, read when a backend is made). For every backend; call it before
// wl_nv2a_gx_create.
void wl_nv2a_gx_set_draw_cuts(bool on);
// The draw path's second round of cuts (on by default), each turned off by an empty file in the
// title's folder (and WL_XB_<NAME> on the host, read when a backend is made): "novcwait" (the vertex
// arrays' copies given back wait for the frame's end, not for the GPU when there is no room),
// "nopscolor" (the Wii's colours a component at a time), "nofitmemo" (every perspective draw's
// projection fitted from its own vertices, no fit kept for its transform within the frame),
// "nocolorreg" (an indexed draw's constant colour sent with each vertex, not GX's channel register),
// "noposindex" (a draw with its position alone on GX's transform unit sends the position's floats,
// not an index into the vertex cache's array of them), "nomadeindex" (the processor's vertices sent
// whole each time their index comes, not made once into a ring GX reads them from by index),
// "nopagehash" (a vertex array's source hashed whole when the write watch fires, not the pages it
// found written alone), "noindexbounds" (a draw's least and greatest index found by a pass over its
// indices, not as they come). Call it before wl_nv2a_gx_create.
void wl_nv2a_gx_set_switches(const char *title_dir);

// A backend over GX, which must be up (wl_gx_init). NULL when there is no memory. The device it
// reads guest memory through is attached afterwards (the device is made with the backend).
WlNv2aGx *wl_nv2a_gx_create(const WlNv2aGxConfig *cfg);
void wl_nv2a_gx_destroy(WlNv2aGx *gx);
void wl_nv2a_gx_attach(WlNv2aGx *gx, WlNv2a *dev);
void wl_nv2a_gx_backend(WlNv2aGx *gx, WlNv2aBackend *out);
// A frame begun and not yet shown is shown now (the runtime's own end of a frame, if the title
// never says one finished).
void wl_nv2a_gx_present(WlNv2aGx *gx);
void wl_nv2a_gx_stats(const WlNv2aGx *gx, WlNv2aGxStats *out);
// The pixel programs' cache's counts (psh_cache.h: translations, and why).
void wl_nv2a_gx_psh_counts(const WlNv2aGx *gx, WlXboxPshCacheCounts *out);
const WlNv2aTexCache *wl_nv2a_gx_textures(const WlNv2aGx *gx);
const WlNv2aVCache *wl_nv2a_gx_vertex_cache(const WlNv2aGx *gx);
// The host memory the backend holds besides its textures' (wl_nv2a_texcache_memory): its record
// (the caches of pixel programs, fits and vertices are in it) and its render targets' images
// (`targets`: those of the heap; `target_count`: all).
void wl_nv2a_gx_host_bytes(const WlNv2aGx *gx, size_t *record, size_t *targets, unsigned *target_count);
// A free piece of the textures' arena for a picture of the GPU's own (the back buffer's park:
// wl_gx_target_set_allocator), NULL when it has none (or targets_on_heap); given back with
// wl_nv2a_gx_spare_free, which says false for memory not the arena's (the caller frees it).
void *wl_nv2a_gx_spare_alloc(WlNv2aGx *gx, size_t bytes);
bool wl_nv2a_gx_spare_free(WlNv2aGx *gx, void *memory);
// The pixel program the last draw was made with (psh's: its reason when it is beyond GX, what it
// approximated), and whether it was used (false: texture 0 times the colour instead); NULL before
// the first draw. Valid until the next draw. For logs and tools.
const WlXboxPshProgram *wl_nv2a_gx_last_program(const WlNv2aGx *gx, bool *used);
// Whether the last draw went through the perspective projection, its depth a + b / w (0..1 of the
// depth range, before the far plane's scale), and whether that was the fit kept for its transform
// (shared with the draws of the same transform). For logs and tools.
bool wl_nv2a_gx_last_projection(const WlNv2aGx *gx, float *a, float *b, bool *shared);
// The made draws' triangles GX cannot colour right, counted and cut on the processor (nv2a_clip.h)
typedef struct WlNv2aClipCounts WlNv2aClipCounts;
const WlNv2aClipCounts *wl_nv2a_gx_clip_counts(const WlNv2aGx *gx);
// With WlNv2aGxConfig.depth_check, how far the last draw's depth a + b / w strayed from its
// program's depth (0..1 of the depth range) over its vertices in front of the eye and within the
// depth range: nearer, the most the fit put a vertex nearer the eye (>= 0); farther, the most it put
// one farther; checked, the vertices compared. False when the draw was not checked (no program, or
// no depth_check). made: the fit was made for this draw (not the one kept for its transform);
// narrow: made or kept with the camera's slope. For logs and tools.
typedef struct WlNv2aGxDepthCheck {
    float nearer, farther;
    // the same in the eye's distance (w): the most a vertex was moved toward the eye and away from it
    // (the depth's error over its slope there), and the w of the vertex moved the most
    float nearer_w, farther_w, worst_w;
    uint32_t checked;
    // (a screen-space draw: nearer and farther 0, its vertices whose depth is clamped to the range)
    uint32_t clamped;
    bool made, narrow, perspective;
} WlNv2aGxDepthCheck;
bool wl_nv2a_gx_last_depth_check(const WlNv2aGx *gx, WlNv2aGxDepthCheck *out);
// The camera's depth slope, which a draw whose vertices span too little depth to set a slope of their
// own borrows (projection_fit), with the frame, the target (its colour surface) and the depth range
// it was kept in. Shown for the tests.
typedef struct WlNv2aGxSlope {
    float b, depth_max;
    uint32_t frame, target;
    bool known;
} WlNv2aGxSlope;
// Keeps the slope b of the fit a + b / w when that fit holds, within a few of the depth's steps, for
// n vertices spread through the depth; false (s as it was) otherwise.
bool wl_nv2a_gx_slope_keep(WlNv2aGxSlope *s, float a, float b, const float *inverse_w, const float *depth, unsigned n,
                           float depth_max, uint32_t frame, uint32_t target);
// The fit a + b / w of n vertices with the kept slope and an offset of their own: false when no
// slope was kept in this frame or the last, in this target and depth range, or when it misses a
// vertex by more than 512 of the depth's steps.
bool wl_nv2a_gx_slope_offset(const WlNv2aGxSlope *s, const float *inverse_w, const float *depth, unsigned n,
                             float depth_max, uint32_t frame, uint32_t target, float *a, float *b);
// The projection GX is loaded with for a draw (projection_load), a 4x4 row-major matrix: perspective, the fit
// depth = a + b / w scaled so that the far plane clips nothing (window_cull: by the depth window's scale) over a
// w by h viewport, for vertices sent as (x w, y w, -w) in pixels; or orthographic, for (x, y, depth - 1). bias: the
// polygon offset's pull toward the eye. The console's GX conformance test (xbox/tests/gpu/gxconf.c) loads it.
void wl_nv2a_gx_projection_matrix(bool perspective, bool window_cull, float a, float b, float bias, float w, float h,
                                  float m[4][4]);
// Where the last draw's vertices were transformed (WlNv2aGxXfWhy), or WL_NV2A_GX_XF_WHYS when it
// was left before that was chosen (skipped, nothing written). For logs and tools.
unsigned wl_nv2a_gx_last_xf(const WlNv2aGx *gx);
