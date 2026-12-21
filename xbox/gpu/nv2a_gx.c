// SPDX-License-Identifier: MIT
// The NV2A on GX (nv2a_gx.h). Derived from OpenCE-Wii's Direct3D 8 device (port/wii/src/d3d8_gx.c,
// CC0): its state mapping (states_apply, gx_compare, gx_blend_factor), the cull measure, the
// texture binding, the pixel stage (tev_setup's generic half), the vertices in screen space or
// through a fitted perspective projection (projection_fit, projection_load, vertex_store,
// clip_position, the depth scale that keeps the far plane from clipping), the vertex memo of indexed
// draws, the EFB's owner and the clears; read from the NV2A's state rather than Direct3D's, with the
// GX calls through wl/platform's direct layer.

#include "xbox/gpu/nv2a_gx.h"
#include "xbox/gpu/nv2a_clip.h"
#include "xbox/gpu/nv2a_drawwatch.h"
#include "xbox/gpu/nv2a_capture.h"
#include "xbox/gpu/nv2a_fallback.h"
#include "xbox/gpu/nv2a_flight.h"
#include "xbox/gpu/nv2a_geocheck.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/endian.h"
#include "wl/base/hash.h"
#include "wl/base/runswitch.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/gx_ledger.h"
#include "wl/platform/gx_reach.h"
#include "wl/platform/gx_shadow.h"
#include "wl/platform/gx_target.h"
#include "wl/platform/platform.h"
#include "wl/platform/tev.h"
#include "xbox/gpu/nv2a_color.h"
#include "xbox/gpu/nv2a_pipeline.h"
#include "xbox/gpu/nv2a_query.h"
#include "xbox/gpu/nv2a_stencil.h"
#include "xbox/gpu/nv2a_texture.h"
#include "xbox/gpu/psh_bias.h"
#include "xbox/gpu/psh_cache.h"
#include "xbox/gpu/nv2a_textrace.h"
#include "xbox/gpu/nv2a_texverify.h"
#include "xbox/gpu/nv2a_bufguard.h"
#include "xbox/gpu/nv2a_arenaguard.h"
#include "xbox/gpu/nv2a_texguard.h"
#include "xbox/gpu/nv2a_fptrace.h"

#define TAG "nv2a"

enum {
    TARGETS = 8,
    // a render target neither drawn into nor read for this many frames gives its image back (the
    // host's heap: a 640x480 one is 1.2 MB, and one a cutscene made would be kept for good)
    TARGET_IDLE_FRAMES = 1800,
    // indexed draws' vertices kept by index (a direct-mapped table: a strip's or list's neighbours
    // come back soon)
    MEMO = 1024,
    // vertices in front of the eye looked at for the projection's fit, at most
    FIT_PROBES = 24,
    // ...among the draw's first ones (a strip may start behind the eye)
    FIT_SCAN = 128,
    // ...of which these, spread in depth, are enough
    FIT_ENOUGH = 6,
    // ...run through the program this many at a time
    FIT_BATCH = 8,
    // the fits kept by the transform they were made for (its signature): sets by the signature's
    // hash, ways in a set
    FIT_SETS = 128,
    FIT_WAYS = 2,
    FIT_WRITERS = 256, // (this frame's depth-writing draws' fits: fit_writer_pass; looked for at FIT_WRITER_PROBES)
    FIT_WRITER_PROBES = 8,
    // this frame's passes over a surface's vertices by the way their positions were made (pass_route_note), and
    // the vertices whose passes were made both ways in a recent frame (pass_route_cpu)
    PASS_ROUTES = 512,
    PASS_SPLITS = 128,
    PASS_SPLIT_FRAMES = 240,
    // the inputs a draw's program is also run with for its transform's signature
    CANONICAL_POINTS = 4,
    // ...and for its transform unit's matrices (xf_prepare)
    XF_PROBES = 8,
    // (texgen_xf_plan's probes; the programs whose constants for them are listed, at most TG_CONSTANTS;
    // the outputs kept for those constants' values: 25 KB)
    TG_PROBES = 4,
    TG_CONSTANTS = 8,
    TG_LISTS = 16,
    TG_SETS = 16,
    TG_WAYS = 4,
    // programs whose analyses are kept
    XF_ANALYSES = 8,
    // a stand-in texture's image: 4 x 4 RGBA8, one GX tile
    STANDIN_BYTES = 64,
    // the stand-ins' images (standin_bind): a ring, each written again only once the GPU is past the frames
    // that drew it
    STANDIN_RING = 32,
    // the made vertices GX reads by index (made_begin): the ring's bytes and its chunks, each written
    // again only once GX is past the fence sent behind its last draw; a draw's vertices are at most
    // half the ring (a larger one sends its words)
    MADE_RING_BYTES = 512u << 10,
    MADE_CHUNKS = 16,
    MADE_CHUNK_BYTES = MADE_RING_BYTES / MADE_CHUNKS,
    // the slots' numbers, GX's 16-bit indices: below 0xFFFF, the index GX's vertex loader skips a vertex at
    MADE_INDEX_END = 0xFFFFu,
    // the ring's bytes after a draw's slots that made_check holds to be left alone by the draw
    MADE_GUARD = 128u,
    // GX's vertex cache cannot hold a line of a chunk entered again once this many bytes of the ring were placed
    // (and read by GX) since the chunk was left: 8 times GX's 8 KB vertex cache (made_place)
    MADE_REUSE_SAFE = 64u << 10,
    // the ring's first bytes, never a slot's: kept zero for the transform unit's flush strip (gx_direct_wii.c: eight
    // vertices whose indexed attributes are all index 0), which reads slot 0 before many primitives and so keeps
    // its lines the most recently used in GX's vertex cache whatever else GX reads. A slot there, written again a
    // lap later, was read stale from the cache: a gxfifo_10 slab on the console (its first draw after a lap drew vertex 0
    // as the last lap left it). At least a slot's longest bytes (the strip's index 0 reaches stride bytes in),
    // in whole 32-byte lines, so the first slot of a lap starts on a line the strip never reads (made_place)
    MADE_RESERVE = 128u,
    // a fused draw's batch of vertices made into the ring, at most (draw_batch: any other's is
    // WL_XBOX_VSH_BATCH)
    DRAW_BATCH = 128
};

// how far (in the depth's 0..1) a fit made with the canonical points may be from a draw's own
// depths: a few of the depth buffer's 24-bit steps, the rounding of a program's depth
#define FIT_TOLERANCE (8.0f / 16777216.0f)
// how far the camera's slope with a draw's own offset may be from its vertices' depths for a draw
// whose vertices alone make its fit (projection_fit): beyond it, the draw has a projection of its own
#define NARROW_TOLERANCE (512.0f / 16777216.0f)
// how far a fit kept for a transform may be from a draw of the same signature: only a sanity check.
// The draws of one transform must share its fit exactly whatever its rounding (a fit is exact only
// near the vertices it was made from, and a second pass may reach nearer the eye, where the depth
// runs steep: hundreds of steps there), and a + b / w belongs to the camera's projection, not to
// the object, so even two transforms the signature cannot tell apart (a position that also
// depends on what the canonical inputs set) share it rightly; a fit this far off is another
// projection
#define SIGNATURE_TOLERANCE (1.0f / 256.0f)

// the depth GX's perspective draws are scaled by: below 1 for every w while a < 1 / DEPTH_SCALE,
// so nothing is clipped at the far plane (OpenCE-Wii's b30 horizon), the same for every draw
// (depthwindowold: DEPTH_SCALE; else DEPTH_SCALE_WINDOW, g_depth_scale)
#define DEPTH_SCALE (1.0f / (1.0f + 1.0f / 8192.0f))
// The depth window (ZMIN_MAX_CONTROL's CULL_NEAR_FAR, CLIP_MIN .. CLIP_MAX: wl_nv2a_depth_window; XDK 3911 sets it
// for every draw, 0 .. 2^24 - 1): the NV2A culls what lies beyond the far plane. GX clips at its far plane, the
// depth 1 (man GXSetViewport: the depth range 0 to 1), so a draw the window culls is scaled to put depth 1 just
// past the window's top: 32 of the depth buffer's steps (4 times FIT_TOLERANCE, a projection's fit's rounding)
// past it. Every draw takes this scale, so their depths compare as before
#define DEPTH_SCALE_WINDOW (1.0f / (1.0f + 1.0f / 262144.0f))
static float g_depth_scale = DEPTH_SCALE_WINDOW;
// What is added to a position's x and y in pixels (halfpixelold: 0.5). Direct3D's viewport offset (at 640 x 480
// VIEWPORT_OFFSET 320.53125, 240.53125) already holds 0.5 + 1/32: "the difference between the OpenGL pixel center
// rasterization rules and the Direct3D rasterization rules" and a rounding to 1/16 (XDK 3911 whitepaper
// "Understanding the Xbox Vertex Shader Processor", the screen-space table; the help's xsasm reference: c-37). A
// position is then in the hardware's pixels, pixel n from n to n + 1 with its centre inside, as GX's viewport has
// them (man GXSetViewport: xOrig the screen's left edge, in pixels): nothing more is added
static float g_pixel_half;

typedef struct RenderTarget {
    uint32_t phys, width, height;
    uint8_t format; // WlGxTexFormat
    void *memory;
    size_t bytes;
    bool resolved;
    uint32_t used_frame;
    // the guest memory the surface takes, and the write watch's stamp over it since the image was
    // resolved (0: none): a store there (the memory used again for a texture the processor fills)
    // makes the guest's texels the texture's again
    uint32_t guest_bytes, stamp;
    // the kept frame (frame_keep): the last finished back buffer, at that buffer's address
    bool kept;
    // the image's width (GX's texture): `width` but for a kept frame of a picture drawn narrow, which
    // holds the picture's columns alone (a texture reads it as `width` wide: its coordinates are fractions)
    uint32_t image_w;
    WlGxTarget target;
} RenderTarget;

typedef struct Projection {
    bool perspective;
    float a, b;
} Projection;

// a vertex as GX takes it from the FIFO in the draw's layout (wl_gx_direct_vertex_words: the
// position's three floats, the colours as 0xRRGGBBAA, the texture coordinates' floats; at most
// 3 + 2 + 4 * 2 + 1 words, the fog's coordinate last, or 3 + 9 + 2 + 3 * 2 for a lit form's normal
// beside a sphere map's direction: sphere_xf_plan), and where it lands in EFB pixels. (The words
// first: a pointer to them is one to the vertex.)
enum { PACKED_WORDS = 20 };
typedef struct PackedVertex {
    uint32_t w[PACKED_WORDS];
    float x, y;
} PackedVertex;
_Static_assert(sizeof(PackedVertex) <= MADE_RESERVE && (MADE_RESERVE & 31u) == 0,
               "the ring's reserve holds a slot's longest bytes in whole lines");

// the elements of a transform unit's draw by index whose corners clip_indexed_clear codes at once, at most
#define CLIP_CODES 8192u
// (xfmemo: the draws a frame kept, and their indices' room)
#define XF_MEMO 64u
#define XF_MEMO_POOL 16384u

struct WlNv2aGx {
    WlNv2aGxConfig cfg;
    WlXboxPshRecipe recipe;
    WlNv2a *dev;
    WlNv2aPipeline pipeline;
    WlNv2aTexCache textures;
    WlNv2aVCache vertices;
    WlXboxPshCache psh;
    WlNv2aGxStats stats;
    // the GPU's frame fence beside gx->frame (gpu_reads): wl_gx_frame_index() - frame, and the GPU's frames
    // below retired_below known retired; the memory kept for it (stats.fence_kept) by where, for its status
    // line (fence_report), and the total as last logged
    uint32_t gpu_offset, retired_below;
    struct {
        uint32_t ring_skipped, standin_hidden, target_refused, target_held, logged;
        uint64_t logged_us;
    } fence;
    // the last draw's pixel program, and whether it was used
    const WlXboxPshProgram *last_program;
    bool last_used;

    // the frame
    bool frame_open, back_drawn;
    uint32_t back_phys;
    // the depth buffer the back buffer was last drawn with: a colour surface there is a target
    // (a blur of the picture draws into it, the picture read back as a texture: Halo's)
    uint32_t back_zeta;
    uint32_t displays[4];
    unsigned display_next;
    uint32_t frame;
    uint64_t presented_us; // the clock at the last present (0: none yet)
    // the GX mode that culls triangles of positive area in the screen's coordinates (y down)
    WlGxCull cull_positive;
    bool cull_measured;
    // the EFB's owner (NULL: the back buffer) and the targets
    RenderTarget targets[TARGETS];
    RenderTarget *owner;
    // the title samples a picture it showed (a display surface as a texture): each finished back
    // buffer is copied into a target at its address
    bool keep_frames;
    bool park_whole; // wl_gx_target_set_park_whole: the picture being drawn read from a target
    // the targets that read it (their size and format, as a title's blur makes the same ones in every
    // level: Halo's): the back buffer is parked whole for those alone (a whole park is 1.2 MB out of the EFB,
    // and Halo's d40 parks 30 times a frame for its shadows' 128x128 targets, which draw over a corner of it)
    struct {
        uint32_t w, h;
        uint8_t format;
    } readers[8];
    unsigned reader_count;
    // the EFB's owner (a target) has had clears alone since it took the EFB, these (target_retake)
    bool owner_clears_only;
    unsigned owner_clear_count;
    struct {
        bool colour, depth;
        uint32_t rgba, x0, y0, x1, y1;
        float z;
    } owner_clears[2];
    uint32_t view_w, view_h;
    // the draw's viewport and scissor as view_set last gave them (view_again: put back after a quad of the
    // backend's own between surface_prepare and the draw, the stencil's lift)
    float view_set_w, view_set_h;
    uint32_t view_set_box[4];
    // a 4:3 picture on a 16:9 screen drawn narrow (wl_gx_draw_narrow, in the EFB's last columns, the targets
    // drawn beside it): the back buffer's x (0 to
    // cfg.width) is the EFB's column narrow_x + x * narrow_w / cfg.width, its draws' viewport and
    // scissor, its clears, its reads (the parked picture and kept frames, narrow_w wide; the
    // occlusion queries' depth) alike; the render targets as ever
    bool narrow;
    uint32_t narrow_x, narrow_w;
    // the draw's
    const WlNv2aTexEntry *entries[WL_NV2A_TEXTURES];
    WlNv2aTexEntry target_entries[WL_NV2A_TEXTURES];
    // what each stage was bound with, as it was then (textures_bind): a later stage's lookup in the same
    // draw may evict an entry and make another texture in its slot, which a stage's pointer into the
    // cache would then read (a 2D map read as the next stage's cube map: its program's term dropped)
    WlNv2aTexEntry bound_entries[WL_NV2A_TEXTURES];
    // what is bound for a texture that could not be made (standin_bind): a 4 x 4 image of its
    // average colour a stage, in `standin_memory` 32-byte aligned for GX; a draw with one that
    // standin_hides is not drawn (`standin_hidden`, set by textures_bind)
    WlNv2aTexEntry standin_entries[WL_NV2A_TEXTURES];
    struct {
        uint32_t phys, format_word, rgba;
        bool made;
    } standins[WL_NV2A_TEXTURES];
    uint8_t standin_memory[WL_NV2A_TEXTURES * STANDIN_BYTES + 32];
    // (the ring's: a stage's image the slot standin_slot[stage] - 1 (0: none yet), each slot's last frame drawn)
    uint8_t standin_ring[STANDIN_RING * STANDIN_BYTES + 32];
    uint32_t standin_ring_frame[STANDIN_RING]; // (+ 1: 0 never drawn)
    uint8_t standin_slot[WL_NV2A_TEXTURES];
    unsigned standin_next;
    bool standin_hidden;
    // the textures seen (WlNv2aGxSeen: seen_count, seen_report): the causes of the textures bound, kept with
    // them until the next bind (`bound`), of the pixel program (`program`, tev_setup), and of this bind alone
    // (`event`: made now); what the first stage with a cause holds, to name it; the counts of this second (or
    // frame) and the draws named in it
    struct {
        uint32_t draws, by[WL_NV2A_GX_SEEN_CAUSES];
    } seen_frame_mark; // the stats' seen at the last present
    struct {
        uint32_t bound, program, event;
        struct {
            uint32_t phys, causes;
            uint16_t width, height;
            uint8_t stage, color, gx_format, levels, map;
        } what;
        uint32_t program_key, program_wanted, program_used;
        const char *program_why;
        uint32_t draws, by[WL_NV2A_GX_SEEN_CAUSES], frames;
        char first[3][150];
        unsigned named;
        uint64_t since_us;
    } seen;
    WlGxTexObj stage_objects[WL_NV2A_TEXTURES], alpha_objects[WL_NV2A_TEXTURES];
    // what each object was made from (bit n of objects_known: stage n's, bit n + 4: its alpha's)
    WlGxTexDesc stage_descs[WL_NV2A_TEXTURES], alpha_descs[WL_NV2A_TEXTURES];
    uint8_t objects_known;
    WlGxTlut tluts[WL_NV2A_TEXTURES];
    bool texture_memory_changed;
    unsigned texcoords, channels;
    // the draw's dependent lookups made per vertex (dependent_lookups: DEPENDENT_*), 0 for none
    unsigned dependent;
    Projection projection;
    bool projection_loaded;
    // GX's clip space for the made draws' words (projection_load's matrix as loaded) and the triangles GX
    // cannot colour right cut on the processor (clip_plan: nv2a_clip.h); the last vertex a draw sent (its
    // slot, or its words), to close a primitive the cut ends early
    float clip_projection[4][4];
    WlNv2aClip clip;
    // the vertices of this frame's draws that wrote the depth, by key (clip_depth_note): a later draw of the same
    // vertices is a pass over their depth, left whole
    uint32_t clip_keys[64];
    uint32_t clip_keys_n, clip_keys_frame;
    uint32_t clip_last_index;
    uint32_t clip_last_words[PACKED_WORDS];
    // a transform unit's draw by index: its elements' corner codes (clip_indexed_clear, wl_nv2a_clip_code), and
    // which of them the draw has coded (a bit an element)
    uint8_t clip_codes[CLIP_CODES];
    uint8_t clip_coded[CLIP_CODES / 8u];
    uint16_t clip_named[CLIP_CODES]; // (codefast: the elements the indices name, each once)
    // (xfmemo: the frame's transform unit draws looked at past their array's box, their verdicts and counts, and
    // their indices less index_base in the pool)
    struct XfMemo {
        const void *positions, *array;
        uint64_t hash;
        uint32_t first, elements, count, index_base, index_last, at;
        float m[4][4];
        uint8_t prim, clear, boxed, cornered, sent;
    } xf_memo[XF_MEMO];
    uint16_t xf_memo_pool[XF_MEMO_POOL];
    uint32_t xf_memo_n, xf_memo_used, xf_memo_frame;
    // the depth window culls beyond the far plane for this draw (depth_window_culls), and as projection_load loaded it
    bool window_cull, loaded_window;
    Projection loaded;
    float loaded_bias;
    uint8_t stencil_layer, loaded_layer; // the draw's depth layer for the stencil (nv2a_stencil.h; 0xFF: none)
    uint8_t query_layer;                  // ...an occlusion query's
    WlNv2aStencilRule stencil_rule;       // the layer's bit as the draws showed it (nv2a_stencil.h)
    WlNv2aStencilPlan stencil_plan;       // the draw's (stencil_plan_draw)
    bool stencil_saved;                   // the back buffer's depth kept for the second bit (wl_gx_target_depth_save)
    uint8_t stencil_lifted;               // the world's depth lifted (WlNv2aStencilLift), the back buffer's kept
    uint32_t loaded_w, loaded_h;
    float fit_a, fit_b;
    // the camera's slope (wl_nv2a_gx_slope_keep), for a draw whose vertices alone span too little
    WlNv2aGxSlope slope;
    // the fits kept by their transform's signature: the clip-space positions the program gives the
    // canonical inputs, bit for bit
    struct FitSignature {
        uint32_t clip[CANONICAL_POINTS][4];
        float a, b;
        uint32_t used;
        bool narrow; // (made with the camera's slope: shared within NARROW_TOLERANCE only)
        uint32_t made; // (the fit's stamp: signature_made when it was written)
        // (the draw of this frame that last shared or made it: its depth range, target and viewport;
        // fit_slot_holds)
        uint32_t held_frame, held_target;
        float held_depth_max, held_viewport[2][4];
        bool held;
    } signatures[FIT_SETS][FIT_WAYS];
    uint32_t signature_use, signature_made;
    // the signature of the last draw's transform (projection_fit_full's, or its memo's slot), NULL for none
    const uint32_t (*fit_sig)[4];
    uint32_t fit_clip[CANONICAL_POINTS][4];
    // the fits of this frame's draws that wrote the depth, by their vertices (clip_key) and transform
    // (fit_writer_pass): a pass over the same vertices takes the same fit
    struct FitWriter {
        uint32_t frame; // (gx->frame + 1 when written, 0 never: another frame's is free)
        uint32_t key, target;
        uint32_t clip[CANONICAL_POINTS][4];
        float depth_max, viewport[2][4], a, b;
    } fit_writers[FIT_WRITERS];
    // (pass-route) this frame's depth-testing passes by their vertices (clip_key): the way the draw that wrote the
    // depth made its positions (else the first pass's), PassWay; and the vertices whose passes were made both ways
    // (the transform unit's and the processor's) in one of the last PASS_SPLIT_FRAMES frames, all the
    // processor's since (pass_route_cpu)
    struct PassRoute {
        uint32_t frame; // (gx->frame + 1 when written, 0 never)
        uint32_t key;
        uint8_t way;
        bool written;
    } pass_routes[PASS_ROUTES];
    struct PassSplit {
        uint32_t frame; // (gx->frame + 1 when last seen, 0 never)
        uint32_t key;
    } pass_splits[PASS_SPLITS];
    uint32_t pass_split_count; // (entries ever made: 0, none to look for)
    // the last draw's fit, kept for the next draws of the same program, constants, depth range and
    // target in this frame (fit_memo): its transform is theirs, so is its fit
    struct FitMemo {
        const WlNv2aKelvin *k;
        const WlXboxVshProgram *program;
        uint32_t serial, constants, target, frame, made;
        float depth_max, point_size, a, b;
        struct FitSignature *slot;
        bool valid;
    } fit_memo;
    // the program's outputs for fixed inputs (xf_prepare's probes, projection_fit's canonical points),
    // kept with what they are a function of: the program (its serial: another compiled in its place is
    // another), the constants (the tracker's generation, which moves at every change), the outputs asked
    // for and the point size. Most draws keep the draw before's program and constants (a10's 72%, d40's
    // 57%), whose probes are then not run again. device_state forgets them (draw_cuts false: never kept)
    struct ProbeKey {
        const WlNv2aKelvin *k;
        const WlXboxVshProgram *program;
        uint32_t serial, constants;
        unsigned live;
        float point_size;
        bool valid;
    } xf_probe_key, fit_probe_key, tg_probe_key;
    WlXboxVshOutput xf_probe_out[XF_PROBES], fit_probe_out[CANONICAL_POINTS], tg_probe_out[XF_PROBES];
    // (texgen_xf_plan's probe vertices; the constants each of the last TG_LISTS programs reads for the
    // outputs it probed (wl_xbox_vsh_live_constants); and its outputs for those constants' values,
    // TG_WAYS of each TG_SETS (by a hash of the values): kept while those are the same, as a skinned
    // draw's bones change from draw to draw and they do not, and the few tens of materials of a frame's
    // skinned models take turns. tg_t: the outputs texgen_xf_plan reads)
    float tg_probe_in[XF_PROBES][WL_NV2A_ATTRIBS][4];
    struct TgList {
        // (a compiled program by its function and words' hash, as the pipeline may compile it again in
        // another slot from frame to frame; an interpreted one by its address and serial)
        const WlXboxVshProgram *program;
        uint32_t serial, stamp;
        WlXboxVshLiveProc native;
        unsigned long hash, instructions;
        unsigned live;
        int count;
        unsigned char registers[TG_CONSTANTS];
    } tg_lists[TG_LISTS];
    struct TgKept {
        // (its list's slot and stamp: 0 for none)
        const struct TgList *list;
        uint32_t stamp;
        float values[TG_CONSTANTS][4];
        float t[TG_PROBES][4][4];
    } tg_kept[TG_SETS][TG_WAYS];
    unsigned tg_next;
    uint32_t tg_stamp;
    float tg_t[TG_PROBES][4][4];
    bool last_shared;
    // (the last draw's fit made with the camera's slope, made or kept; its depth_check)
    bool last_narrow;
    WlNv2aGxDepthCheck depth_check;
    // the EFB as GX has drawn it is readable (wl_gx_sync since the last draw, clear or frame): an
    // occlusion query's depth test (query_count) reads it
    bool query_synced;
    // (stamp: the draw; memo_batch: the batch that last used the slot, which no other index may then
    // take until it is sent; memo_vertices: the slot's vertex. Apart, the tags a lookup reads are four
    // to a 32-byte cache line, a strip's neighbouring indices in one, and each vertex starts a line:
    // on the Wii a vertex beside its tags missed the cache on most lookups, 1.8% of a30's time)
    struct WlNv2aGxMemo {
        uint32_t index, stamp;
    } memo[MEMO];
    uint32_t memo_batch[MEMO];
    PackedVertex *memo_vertices; // (memo_space's first 32-byte boundary)
    PackedVertex memo_space[MEMO + 1];
    uint32_t memo_stamp, batch_stamp;
    // a batch of a draw's vertices (WL_XBOX_VSH_BATCH): each one's vertex (in the memo, or made
    // here), the program run for those not kept (their elements as the fetch takes them, where their
    // vertex goes, and its words, a fused batch's way), the runs' inputs and outputs
    // (a fused draw's batch in the ring up to DRAW_BATCH vertices, draw_batch; made, the inputs and
    // the outputs only the general way's, WL_XBOX_VSH_BATCH)
    struct {
        const uint32_t *words[DRAW_BATCH]; // (their words: batch_vertex's vertex)
        uint32_t elements[DRAW_BATCH + 1]; // (+ 1: a fused batch reads the one after its last: fused_touch_plan)
        PackedVertex *run_vertices[DRAW_BATCH];
        uint32_t *words_made[DRAW_BATCH];
        PackedVertex made[WL_XBOX_VSH_BATCH];
        float inputs[WL_XBOX_VSH_BATCH][WL_NV2A_ATTRIBS][4];
        WlXboxVshOutput outputs[WL_XBOX_VSH_BATCH];
        WlXboxVshWork work;
    } batch;
    // The processor's vertices GX reads by index (made_begin): a draw's made vertices in a ring GX
    // reads, a vertex in a slot of its own (its PackedVertex: each attribute's array is the slots'
    // words at the attribute's place, the stride a slot), the draw's vertices from `base` on, so that
    // each is written once and a vertex sent again costs an index an attribute.
    struct {
        PackedVertex *ring; // (MADE_RING_BYTES, 32-byte aligned; NULL: none made yet, or none to be had)
        bool tried;
        uint32_t pos;     // where the next draw's slots begin (bytes, a 32-byte boundary)
        uint32_t fence[MADE_CHUNKS]; // the fence behind each chunk's last draw (0: none to wait for)
        uint32_t entered; // chunks entered since the ring began again (their fences met, GX's cache emptied)
        uint32_t pending; // chunks written since the last fence
        // the ring's bytes placed so far (wrapping), and as they were when each chunk was last left (its fence:
        // made_fence); the chunks ever written (made_place's reuse distance)
        uint32_t placed, left[MADE_CHUNKS], used;
        // the draw's: its vertices made into the ring, sent by index; its slots' bytes (0: not yet
        // placed, made_place), its slots and the next one
        bool ring_on, indexed;
        // the draw's slots could not be placed (a chunk's fence not met, its wait timed out: made_place), and a
        // wait for a chunk's fence timed out in this frame (no other tried until it ends)
        bool blocked, timed_out;
        PackedVertex *base;
        uint32_t stride, next, limit, batch_first, made;
        // (the draw's first slot, and its bytes from the ring's start written back so far: made_check's)
        uint32_t first, flushed;
        uint16_t memo[MEMO];                // (ring_on: a memo slot's vertex, the draw's slot)
        uint32_t index[DRAW_BATCH];         // the batch's vertices' slots
        // (drawfixed: every batch's words wanted, gx->batch.words, as the clip guard reads them: clip_plan's draws)
        bool words_wanted;
        // (flushlate: backend_draw_body's batches written back after the clip guard has read them, made_flush)
        bool flush_late;
    } made;
    // (drawfixed: the draw's key, clip_key's, made once for the draw's passes and fits, draw_key; key_draw NULL: none)
    const WlNv2aDraw *key_draw;
    uint32_t key;
    // (drawfixed: the signature set of the canonical points' outputs, kept while fit_probe_out is, projection_fit_full)
    uint32_t fit_set;
    bool fit_set_known;
    // a fused batch's state (the draw's)
    WlXboxVshFused fused;
    // the draw's fetch
    WlNv2aFetchPlan fetch;
    // the draw asked for whole by draw_prefetch (its stats.draws), and the plan it was asked for by
    struct {
        uint32_t draw;
        const WlNv2aFetchPlan *plan;
    } prefetched;
    // the transform unit's state this backend left (the position matrix set; the coordinates with a
    // generator of their own), and the last program's verdict (by its compile count and outputs)
    bool xf_position;
    uint8_t xf_texgens;
    // (the matrices texgen_xf_load gave GX's texgen for the draw's "M" stages: made_geocheck_texgen's)
    float tg_loaded[4][2][4];
    const WlXboxVshProgram *xf_program;
    uint32_t xf_compiled;
    unsigned xf_live;
    bool xf_eligible, xf_full;
    // why the last program's vertices are not all on the transform unit (xf_full false), and the
    // last draw's way (WL_NV2A_GX_XF_WHYS: none, a draw left before its transform was chosen)
    uint8_t xf_partial, xf_why;
    // the draw's passes are the processor's (pass_route_cpu, asked once a draw before its way is chosen)
    bool pass_cpu_now;
    WlXboxVshDependencies xf_dependencies;
    // the last programs' analyses (wl_xbox_vsh_analyze), by program and its serial (another compiled
    // in its place is another): a frame's draws take turns among a few programs, and an analysis
    // costs thousands of instructions
    struct XfAnalysis {
        const WlXboxVshProgram *program;
        uint32_t serial;
        uint32_t used;
        WlXboxVshDependencies dependencies;
    } xf_analyses[XF_ANALYSES];
    uint32_t xf_analysis_use;
    // the state the last applied draw left in GX (state_valid; device_state ends it), what has
    // changed since (the tracker's WL_NV2A_DIRTY_* of every draw since, applied or not), whether
    // its raster state and pixel program were exact, and whether its textures must be bound again
    // anyway (one found changed within a frame, checked at every use, or one not bound)
    bool state_valid;
    uint32_t dirty;
    bool states_exact, tev_exact, textures_volatile;
    // ...why they were not (WL_NV2A_GX_APPROX_*: states_apply's blending, tev_setup's combiners, alpha_kill_apply's)
    uint8_t states_why, tev_why;
    // a draw blended by MAX in two GX passes (blend_max_draw, wl_nv2a_gx_blend_max_pass): the pass of this call (0:
    // none, 1: GX's subtraction, 2: its addition), and whether the call is not the draw's first (its state applied
    // already: the raster state alone again, its counts made once)
    uint8_t max_pass;
    bool max_again;
    // the texture stages whose alpha kill GX holds (the TEV program with its stages, the alpha compare: alpha_kill_apply)
    unsigned kill_stages;
    // what of the bound textures the last pixel program was made from (texture_pixel_inputs), so
    // that a draw whose combiners, fog and these are as they were keeps it without a lookup
    uint32_t pixel_textures[WL_NV2A_TEXTURES];
    // the last draw's layout and its vertex's FIFO bytes (draw_bytes)
    WlGxDirectLayout bytes_layout;
    uint32_t layout_bytes;
};

// the draw path's cuts (wl_nv2a_gx_set_draw_cuts)
static bool g_draw_cuts = true;

void wl_nv2a_gx_set_draw_cuts(bool on) {
    g_draw_cuts = on;
}

// ---- creation -----------------------------------------------------------------------------------

static bool sync_batch_on(void);

// Memory the draw path made for GX (a texture's image or a stand-in, a vertex array, a made-ring run) written
// back from the processor's cache. Without its sync (syncbatch, SWITCH3_SYNC_BATCH_OLD turns it off): the SDK's
// rule for several ranges (RVL OS man DCFlushRange and DCFlushRangeNoSync, OS programmer's guide 5.3 p.38) is
// each flushed without the sync and one PPCSync before the data is relied on; the GP relies on it only from
// the commands that read memory, a primitive (its arrays, the ring's slots, the textures it samples) and a
// TLUT load, and the direct layer pays the sync owed before each (gx_flush_wii.c, gx_direct_wii.c). So a
// draw's images, arrays and slots share one sync instead of one each. With fifoverify the full sync stays:
// its check reads the range back through the uncached mirror at once.
static void commit(void *user, void *memory, size_t bytes) {
    (void)user;
    if (sync_batch_on()) {
        wl_gpu_buffer_commit_nosync(memory, bytes);
    } else {
        wl_gpu_buffer_commit(memory, bytes);
    }
}

// The images' coherency check (the switch "fifoverify"; WL_XB_FIFOVERIFY on the host, where one memory never
// differs): each image the processor made (textures, stand-ins, vertex arrays), read back after its flush
// through the uncached mirror and compared with the processor's cached view (wl_gpu_buffer_unflushed: a line
// not written back, the GPU sampling the old bytes: on GX a 32-bit texel's green-blue or alpha-red half from
// another image, white, red, cyan or purple), and one bound texture in TEX_CHECK_EVERY checked again (its first
// TEX_CHECK_BYTES: a store into a kept image after its flush). The first differences logged in full, the
// texture named (textures_bind), the counts at 64, 128, 256... images made.
#define TEX_CHECK_EVERY 61u
#define TEX_CHECK_BYTES (64u << 10)
#define TEX_CHECK_LOGGED 8u
static struct {
    bool on;
    bool flagged; // the last image made differed: named by textures_bind
    uint32_t made, made_kb, unflushed, vertices, vertices_unflushed, binds, bound, bound_changed;
    uint32_t logged, next_summary;
} g_tex_check;

static void tex_check_summary(void) {
    WL_LOG_I(TAG,
             "texture coherency (fifoverify): %u images made checked (%u KB), %u not in memory after their flush; "
             "%u bound checked again, %u changed since; %u vertex arrays checked, %u not in memory",
             (unsigned)g_tex_check.made, (unsigned)g_tex_check.made_kb, (unsigned)g_tex_check.unflushed,
             (unsigned)g_tex_check.bound, (unsigned)g_tex_check.bound_changed, (unsigned)g_tex_check.vertices,
             (unsigned)g_tex_check.vertices_unflushed);
}

// whether the image's bytes are in memory as the processor has them; the first differences logged
static bool tex_check(const void *image, size_t bytes, const char *what) {
    size_t at = wl_gpu_buffer_unflushed(image, bytes);
    const uint32_t *line;

    if (at >= bytes) {
        return true;
    }
    wl_fault_note(WL_FAULT_TEXTURE, 0u, 0u, "an image not in memory after its flush"); // (nv2a_flight.h)
    if (g_tex_check.logged++ < TEX_CHECK_LOGGED) {
        line = (const uint32_t *)(const void *)((const uint8_t *)image + (at & ~(size_t)31u));
        WL_LOG_E(TAG,
                 "texture coherency: %s image %08x (%u bytes): +%u differs in memory from the processor's view "
                 "(a line not written back: the GPU reads the old bytes); its line as the processor has it "
                 "%08x %08x %08x %08x %08x %08x %08x %08x",
                 what, (unsigned)(uintptr_t)image, (unsigned)bytes, (unsigned)at, (unsigned)line[0],
                 (unsigned)line[1], (unsigned)line[2], (unsigned)line[3], (unsigned)line[4], (unsigned)line[5],
                 (unsigned)line[6], (unsigned)line[7]);
    }
    return false;
}

static void tex_check_counted(void) {
    if (g_tex_check.made + g_tex_check.vertices >= g_tex_check.next_summary) {
        tex_check_summary();
        g_tex_check.next_summary *= 2u;
    }
}

// An image GX may sample flushed since GX's texture cache was last invalidated by the draw path (texture_commit:
// every image the cache makes, remakes or puts back, and every stand-in): the next draw invalidates first
// (textures_sync). GX's texture cache holds lines of the textures sampled, tagged by address, and forgets them
// only at an invalidate (the SDK's rule, GXInvalidateTexAll): new bytes where it holds old lines are otherwise
// read half old, half new (a 32-bit texel's alpha-red and green-blue halves apart: white, red, cyan, purple)
// for as long as the lines stay in the cache.
static bool g_texture_written;

// "texinvalall" (a title-folder file, WL_XB_TEXINVALALL on the host, or the play step "switch texinvalall on|off":
// wl/base/runswitch.h), a diagnostic off by default: before every draw that samples a texture GX's texture cache
// emptied and the texture pipeline drained (wl_gx_direct_texture_invalidate_sync: GXInvalidateTexAll, then
// GXTexModeSync before the primitive; man GXInvalidateTexRegion: "call this function if textures in main memory
// will be manipulated in the CPU, or if loading new textures to a main memory region that may have been cached";
// man GXTexModeSync: the texture pipeline finished with texture memory before it is used again), and every TLUT
// loaded again at its texture's bind (wl_gx_tlut_invalidate: each slot forgotten), its texture's object after it
// (man GXLoadTlut, restriction 2). A one-frame texture fault the console still shows with it on is not GX's
// texture cache or TMEM. Counted, a line every 10 s while on (texinval_report)
static volatile bool g_texinvalall;
static struct {
    bool was_on;
    uint64_t window_us;
    uint32_t frames, draws, invalidates, standins, total;
    uint32_t tlut_sent, tlut_reloads; // (the direct layer's counters at the window's start)
} g_texinval;
#define TEXINVAL_REPORT_US 10000000u
static void texinval_report(bool last);
static void tlut_report(void);

// a texture's image (or a stand-in's) made: flushed, and checked with fifoverify
static void texture_commit(void *user, void *memory, size_t bytes) {
    commit(user, memory, bytes);
    g_texture_written = true;
    wl_nv2a_texverify_written(memory, bytes); // (nv2a_texverify.h: the TMEM order)
    if (g_tex_check.on) {
        g_tex_check.made++;
        g_tex_check.made_kb += (uint32_t)((bytes + 1023u) >> 10);
        if (!tex_check(memory, bytes, "made")) {
            g_tex_check.unflushed++;
            g_tex_check.flagged = true;
        }
        tex_check_counted();
    }
}

// a vertex array copied: flushed, and checked with fifoverify
static void vertex_commit(void *user, void *memory, size_t bytes) {
    commit(user, memory, bytes);
    if (g_tex_check.on) {
        g_tex_check.vertices++;
        if (!tex_check(memory, bytes, "vertex array")) {
            g_tex_check.vertices_unflushed++;
        }
        tex_check_counted();
    }
}

// The texture of `stage` bound (fifoverify): named when its image, made now, differed; else one bound in
// TEX_CHECK_EVERY checked again (not a render target's: the GPU writes those)
static void tex_check_bound(unsigned stage, const WlNv2aTexture *t, const WlNv2aTexEntry *e, bool made) {
    const char *what = NULL;

    if (g_tex_check.flagged) {
        g_tex_check.flagged = false;
        what = "made";
    } else if (!made && (e->serial & 0x80000000u) == 0 && e->image != NULL &&
               ++g_tex_check.binds % TEX_CHECK_EVERY == 0) {
        size_t bytes = e->layout.total_bytes < TEX_CHECK_BYTES ? e->layout.total_bytes : TEX_CHECK_BYTES;

        g_tex_check.bound++;
        if (!tex_check(e->image, bytes, "bound")) {
            g_tex_check.bound_changed++;
            what = "bound (changed since its flush)";
        }
    }
    if (what != NULL && g_tex_check.logged <= TEX_CHECK_LOGGED) {
        WL_LOG_E(TAG,
                 "texture coherency: the texture of stage %u, %08x (NV2A format %02x, %ux%u, %u levels) %s: "
                 "GX format %u at %08x, %u bytes",
                 stage, (unsigned)t->phys, (unsigned)t->color, (unsigned)t->width, (unsigned)t->height,
                 (unsigned)t->levels, what, (unsigned)e->layout.format, (unsigned)(uintptr_t)e->image,
                 (unsigned)e->layout.total_bytes);
    }
}

static void gpu_wait(void) {
    (void)wl_gx_sync();
}

static bool switched_on3(unsigned bit);

// ---- the GPU's progress before memory it reads is used again (fence) ------------------------------
// GX.pdf 13.6 p145 (and 13.7.2 p148 with frames overlapped): data the GP reads by address stays as it is
// until the GP is done with it; 13.6.1 p145: a wait for the GP may fail, and the SDK gives no "timed out, so
// done". So a wait that timed out (wl_gx_sync false: gx_wii.c's 250 ms) leaves the memory to the GPU, and
// what was to reuse it gives up (a draw skipped, a target not made), counted; fenceold reuses it all the same.

static bool fence_old(void);

// memory kept for the GPU (or with fenceold reused regardless), counted where (stats.fence_kept sums them at
// the frame's end: fence_report)
static void fence_count(uint32_t *where) {
    (*where)++;
}

// whether the GPU has retired its frame `index`, each asked until it says so (the GPU draws its frames in
// order: one register read a frame, not one a target)
static bool gpu_frame_retired(WlNv2aGx *gx, uint32_t index) {
    if ((int32_t)(index - gx->retired_below) < 0) {
        return true;
    }
    if (!wl_gx_frame_retired(index)) {
        return false;
    }
    gx->retired_below = index + 1u;
    return true;
}

// Whether the GPU may still read memory a draw of frame `used` read or wrote: this frame, one of the gpu_lag
// frames before it, or (not fenceold) a frame the GPU's fence says it has not retired (a wait that timed out)
static bool gpu_reads(WlNv2aGx *gx, uint32_t used) {
    if (used + gx->textures.cfg.gpu_lag >= gx->frame) {
        return true;
    }
    return !fence_old() && !gpu_frame_retired(gx, used + gx->gpu_offset);
}

// The GPU waited for before memory it may read is reused: true when it is done with everything sent (or, with
// fenceold, whatever the wait found: counted when it timed out)
static bool gpu_done(uint32_t *where) {
    if (wl_gx_sync()) {
        return true;
    }
    fence_count(where);
    return fence_old();
}

// The draw path's switches of its second round (wl_nv2a_gx_set_switches): each turns one cut off.
enum {
    SWITCH_NO_VCACHE_WAIT = 1u << 0, // "novcwait": the vertex arrays' pending copies wait for the frame's end
    SWITCH_NO_PAIRED_COLOR = 1u << 1, // "nopscolor": the Wii's colours a component at a time (wl_nv2a_color_word)
    SWITCH_NO_FIT_MEMO = 1u << 2, // "nofitmemo": every draw's projection fitted from its vertices (fit_memo)
    SWITCH_NO_COLOR_REGISTER = 1u << 3, // "nocolorreg": an indexed draw's constant colour sent with each vertex
    SWITCH_NO_POSITION_INDEX = 1u << 4, // "noposindex": a position-alone draw's positions sent with each vertex
    SWITCH_NO_SPHERE_XF = 1u << 5, // "nospherexf": a sphere map's coordinates the processor's (sphere_xf_plan)
    SWITCH_PARK_ALL = 1u << 6, // "parkall": once a target read the picture, every park whole (not only for the readers)
    SWITCH_NO_LINE_PREFETCH = 1u << 7, // "vtxprefetch": the vertices' lines asked for vertex by vertex (draw_prefetch)
    SWITCH_NO_PSH_RECENT = 1u << 8, // "nopshrecent": each pixel program looked up by its structure (tev_setup)
    // "parklate": a target of a size that reads the picture known as one only after its first read (not already at
    // its first draw that reads it: the picture parked in part then, the first blur of each size wrong for a frame)
    SWITCH_PARK_LATE = 1u << 9,
    SWITCH_NO_WORLD_XF = 1u << 10, // "noworldxf": a skinned position the processor's (world_xf_plan)
    SWITCH_NO_MADE_INDEX = 1u << 11, // "nomadeindex": the processor's vertices sent whole, each time (made_begin)
    SWITCH_NO_PAGE_HASH = 1u << 12, // "nopagehash": a vertex array's source hashed whole at a check (nv2a_vcache.h)
    SWITCH_NO_INDEX_BOUNDS = 1u << 13, // "noindexbounds": a draw's least and greatest index by a pass at the draw
    SWITCH_NO_XF_TEXGEN = 1u << 14, // "noxftexgen": a fused form's coordinates the processor's (texgen_xf_plan)
    SWITCH_NO_RING_FIT = 1u << 15, // "noringfit": the ring's slots 88 bytes, whatever the draw's words (made_stride)
    // "noparkretake": a target that took the EFB with a clear and then reads the picture is not given the EFB again
    // (the picture parked in part then, the first blur of each size without it for a frame: target_retake)
    SWITCH_NO_PARK_RETAKE = 1u << 16,
    SWITCH_NO_TG_KEEP = 1u << 17, // "notgkeep": texgen_xf_plan's probes run at each change of the constants
    SWITCH_NO_X_TEXGEN = 1u << 18, // "noxtexgen": an "x" form's coordinates the processor's (xf_position_layout)
    SWITCH_OLD_PUSH2 = 1u << 20, // "oldpush2": the pusher's loop before the cuts (wl_nv2a_set_push_cuts)
    SWITCH_TEX_PLAIN = 1u << 19, // "texplain": textures converted and checked as before the cheaper ones (nv2a_texcache.h: plain)
    SWITCH_OLD_PUSH3 = 1u << 21, // "oldpush3": the arrays' layout made each draw, index and viewport words as before
    SWITCH_TEX_PLAIN2 = 1u << 22, // "texplain2": textures made and made again as before texcache2 (nv2a_texcache.h: plain2)
    // "texbudget1": a frame's textures made at their lookups up to the configuration's frame_budget as given (1 MB);
    // else twice it, the time it took before the cheaper conversions (1299 KB in 29 ms at the worst)
    SWITCH_TEX_BUDGET1 = 1u << 23,
    SWITCH_OLD_PUSH4 = 1u << 27, // "oldpush4": batch_draw's draw zeroed whole, the fetch's plan as before (push_cuts4)
    // "fenceflush": the ring's fence asks for the transform unit's flush before the next draw itself (made_fence),
    // as before gx-ring2; else the fence's token asks for it where it is sent (gx_wii.c's send_token)
    SWITCH_FENCE_FLUSH = 1u << 28,
    SWITCH_OLD_SLOTS = 1u << 29, // "oldslots": every made vertex's words noted, its tables through gx (made_slots)
    SWITCH_OLD_SLOTS2 = 1u << 30, // "oldslots2": a new slot's vertex noted twice, for the general way too (made_slots)
    SWITCH_OLD_FETCH = 1u << 31, // "oldfetch": a vertex's attributes fetched one at a time for all, formats compared (fetch_cuts)
};

// the compiled vertex programs proved against the interpreter (wl_xbox_vsh_native_check, vsh.h): the first cases
// and the counts into the log
static void native_check_report(const char *text) {
    WL_LOG_W(TAG, "native check: %s", text);
}

// (the first two cases' 192 constants into the log as words, eight rows a line, "c<n>:" the first row's index from
// 0: with the case's inputs, the vertex run again elsewhere)
static void native_check_constants(unsigned long hash, const float (*constants)[4], const float (*inputs)[4],
                                   unsigned live) {
    static unsigned logged;
    char text[8 * 4 * 9 + 16];
    uint32_t w;
    unsigned row, r, c;
    size_t at;

    (void)inputs;
    if (logged++ >= 2u) {
        return;
    }
    WL_LOG_W(TAG, "native check: program %08lx (live %03x) case %u's constants:", hash, live, logged);
    for (row = 0; row < WL_XBOX_VSH_CONSTANT_COUNT; row += 8u) {
        at = (size_t)snprintf(text, sizeof text, "c%u:", row);
        for (r = row; r < row + 8u && r < WL_XBOX_VSH_CONSTANT_COUNT; r++) {
            for (c = 0; c < 4u; c++) {
                memcpy(&w, &constants[r][c], sizeof w);
                at += (size_t)snprintf(text + at, sizeof text - at, " %08x", (unsigned)w);
            }
        }
        WL_LOG_W(TAG, "native check:  %s", text);
    }
}

static void native_check_on(int every) {
    wl_xbox_vsh_native_check = every;
    wl_xbox_vsh_native_checked.report = native_check_report;
    wl_xbox_vsh_native_checked.dump = native_check_constants;
    WL_LOG_I(TAG, "native check: the compiled vertex programs run again on the interpreter, one call in %d", every);
}

#if !defined(__wii__)
// (WL_XB_NATIVECHECK_DUMP=<folder>: each logged case as <hash>_<n>.bin, the 192 constants, the 16 inputs (floats,
// the host's order) and live (a uint32))
static void native_check_dump(unsigned long hash, const float (*constants)[4], const float (*inputs)[4],
                              unsigned live) {
    static unsigned dumped;
    char name[512];
    FILE *f;

    snprintf(name, sizeof name, "%s/%08lx_%u.bin", getenv("WL_XB_NATIVECHECK_DUMP"), hash, dumped++);
    f = fopen(name, "wb");
    if (f != NULL) {
        (void)fwrite(constants, sizeof(float[4]), WL_XBOX_VSH_CONSTANT_COUNT, f);
        (void)fwrite(inputs, sizeof(float[4]), WL_XBOX_VSH_INPUT_COUNT, f);
        (void)fwrite(&live, sizeof live, 1, f);
        fclose(f);
    }
}
#endif

static const struct {
    const char *file, *env;
    unsigned bit;
} k_switches[] = {
    {"novcwait", "WL_XB_NOVCWAIT", SWITCH_NO_VCACHE_WAIT},
    {"nopscolor", "WL_XB_NOPSCOLOR", SWITCH_NO_PAIRED_COLOR},
    {"nofitmemo", "WL_XB_NOFITMEMO", SWITCH_NO_FIT_MEMO},
    {"nocolorreg", "WL_XB_NOCOLORREG", SWITCH_NO_COLOR_REGISTER},
    {"noposindex", "WL_XB_NOPOSINDEX", SWITCH_NO_POSITION_INDEX},
    {"nospherexf", "WL_XB_NOSPHEREXF", SWITCH_NO_SPHERE_XF},
    {"parkall", "WL_XB_PARKALL", SWITCH_PARK_ALL},
    {"vtxprefetch", "WL_XB_VTXPREFETCH", SWITCH_NO_LINE_PREFETCH},
    {"nopshrecent", "WL_XB_NOPSHRECENT", SWITCH_NO_PSH_RECENT},
    {"parklate", "WL_XB_PARKLATE", SWITCH_PARK_LATE},
    {"noworldxf", "WL_XB_NOWORLDXF", SWITCH_NO_WORLD_XF},
    {"nomadeindex", "WL_XB_NOMADEINDEX", SWITCH_NO_MADE_INDEX},
    {"nopagehash", "WL_XB_NOPAGEHASH", SWITCH_NO_PAGE_HASH},
    {"noindexbounds", "WL_XB_NOINDEXBOUNDS", SWITCH_NO_INDEX_BOUNDS},
    {"noxftexgen", "WL_XB_NOXFTEXGEN", SWITCH_NO_XF_TEXGEN},
    {"noringfit", "WL_XB_NORINGFIT", SWITCH_NO_RING_FIT},
    {"noparkretake", "WL_XB_NOPARKRETAKE", SWITCH_NO_PARK_RETAKE},
    {"notgkeep", "WL_XB_NOTGKEEP", SWITCH_NO_TG_KEEP},
    {"noxtexgen", "WL_XB_NOXTEXGEN", SWITCH_NO_X_TEXGEN},
    {"oldpush2", "WL_XB_OLDPUSH2", SWITCH_OLD_PUSH2},
    {"texplain", "WL_XB_TEXPLAIN", SWITCH_TEX_PLAIN},
    {"oldpush3", "WL_XB_OLDPUSH3", SWITCH_OLD_PUSH3},
    {"texplain2", "WL_XB_TEXPLAIN2", SWITCH_TEX_PLAIN2},
    {"texbudget1", "WL_XB_TEXBUDGET1", SWITCH_TEX_BUDGET1},
    {"oldpush4", "WL_XB_OLDPUSH4", SWITCH_OLD_PUSH4},
    {"fenceflush", "WL_XB_FENCEFLUSH", SWITCH_FENCE_FLUSH},
    {"oldslots", "WL_XB_OLDSLOTS", SWITCH_OLD_SLOTS},
    {"oldslots2", "WL_XB_OLDSLOTS2", SWITCH_OLD_SLOTS2},
    {"oldfetch", "WL_XB_OLDFETCH", SWITCH_OLD_FETCH},
};

// The second word of switches (the first's 32 bits are used up): the same files and variables, read into
// g_switches2_off and asked through switched_on2()
enum {
    SWITCH2_NO_PSH_MEMO = 1u << 8, // "nopshmemo": the recent pixel programs by all their words, a patched one looked up again
    SWITCH2_SMALL_BATCH = 1u << 4, // "smallbatch": a fused draw's vertices made 16 indices a batch, as before (draw_batch)
    SWITCH2_MID_BATCH = 1u << 5,   // "midbatch": a fused draw's batches 64 indices, not 128 (draw_batch)
    // "fifoverify": a check put ON (not a cut off): one indexed primitive in FIFO_VERIFY_EVERY read back from the
    // console's FIFO and compared with what was written (gx_direct.h, wl_gx_direct_fifo_verify; the host ignores it)
    SWITCH2_FIFO_VERIFY = 1u << 23,
    // "madeindex": a switch put ON. A processor-made draw's vertices made once into the ring GX reads by index
    // (made_begin), off by default (the a10 fights' GPU hang of every run went away with the ring off,
    // and only then) until a console run shows the console's GPU does not hang with it; "nomadeindex" still keeps it off
    SWITCH2_MADE_INDEX = 1u << 25,
    // "texseenframes": a check put ON: the textures seen (seen_report) logged each frame, not each second
    SWITCH2_TEX_SEEN_FRAMES = 1u << 24,
    // "notexseen": the textures seen not logged once a second (counted still: the stats' seen)
    SWITCH2_NO_TEX_SEEN = 1u << 26,
    // "texfenceold": a texture image given back while the GPU may read it freed gpu_lag frames later whether or
    // not the GPU retired that frame (a timed-out wait then let a new texture be made into memory GX still
    // sampled), as before
    SWITCH2_TEX_FENCE_OLD = 1u << 30,
    // "pshblack": the pixel programs as before psh-black: a stage's texture read through its pointer into the
    // cache (textures_bind's bound_entries), the first approximated translation taken (psh.h,
    // wl_xbox_psh_set_keep_maps)
    SWITCH2_PSH_BLACK = 1u << 29,
    // "texcacheold": the GPU's reads of the textures ordered as before tex-coherency: a stage's stand-in image
    // rewritten in place while the draws already given sample it (standin_bind), and the cache's images converted
    // in place by the frames counted, not the GPU's fence, nor waiting for the GPU when one it reads finds no room
    // (nv2a_texcache.h, coherency_old)
    SWITCH2_TEX_CACHE_OLD = 1u << 27,
    // "ringnoinv": GX's vertex cache never invalidated for the made ring, not even a chunk entered again before
    // MADE_REUSE_SAFE bytes were placed (made_place; such entries are counted, made_near)
    SWITCH2_RING_NO_INV = 1u << 28,
    // "ringinvold": GX's vertex cache invalidated as each chunk of the made ring is entered (~16 a lap, right
    // after an indexed primitive), as before: the A/B of the a10 fights' GPU hang (made_place)
    SWITCH2_RING_INV_OLD = 1u << 31,
    // "pshkonstold": a pixel program's constant beyond the four konst colours, read as one number (an alpha, a
    // blue, a grey), stood in by the konst colour nearest in all four channels, as before black-body (psh.h,
    // wl_xbox_psh_set_konst_old): a final alpha of 0.98 read from a konst whose alpha is 0 drew d40's bodies black
    SWITCH2_PSH_KONST_OLD = 1u << 17,
    // "tlut512": the TLUT slots packed 512 bytes apart as before, not 8K apart and 8K aligned (gx_direct.h,
    // wl_gx_direct_tlut512: GX copies each entry 16 times, so a load overwrote the next 15 slots on the console)
    SWITCH2_TLUT512 = 1u << 22,
    // "guardclipold": the geometry GX's clipper gets wrong (a corner NaN or infinite, beyond 2^20 w, across its
    // near plane) sent to GX as it is, and the colour cut's sewing as before (its lost triangles): nv2a_clip.h,
    // WL_NV2A_CLIP_GEOMETRY. Without it such triangles are dropped or cut on the processor in every draw, a
    // transform unit's draw by index with one sent through the processor (clip_indexed_clear)
    SWITCH2_GUARD_CLIP_OLD = 1u << 14,
};
#define FIFO_VERIFY_EVERY 97u // (a prime: no frame's fixed order of draws always sampled at the same draw)

static const struct {
    const char *file, *env;
    unsigned bit;
} k_switches2[] = {
    {"nopshmemo", "WL_XB_NOPSHMEMO", SWITCH2_NO_PSH_MEMO},
    {"smallbatch", "WL_XB_SMALLBATCH", SWITCH2_SMALL_BATCH},
    {"midbatch", "WL_XB_MIDBATCH", SWITCH2_MID_BATCH},
    {"fifoverify", "WL_XB_FIFOVERIFY", SWITCH2_FIFO_VERIFY},
    {"madeindex", "WL_XB_MADEINDEX", SWITCH2_MADE_INDEX},
    {"texseenframes", "WL_XB_TEXSEENFRAMES", SWITCH2_TEX_SEEN_FRAMES},
    {"notexseen", "WL_XB_NOTEXSEEN", SWITCH2_NO_TEX_SEEN},
    {"texfenceold", "WL_XB_TEXFENCEOLD", SWITCH2_TEX_FENCE_OLD},
    {"pshblack", "WL_XB_PSH_BLACK", SWITCH2_PSH_BLACK},
    {"texcacheold", "WL_XB_TEXCACHEOLD", SWITCH2_TEX_CACHE_OLD},
    {"ringnoinv", "WL_XB_RINGNOINV", SWITCH2_RING_NO_INV},
    {"ringinvold", "WL_XB_RINGINVOLD", SWITCH2_RING_INV_OLD},
    {"pshkonstold", "WL_XB_PSHKONSTOLD", SWITCH2_PSH_KONST_OLD},
    {"guardclipold", "WL_XB_GUARDCLIPOLD", SWITCH2_GUARD_CLIP_OLD},
};

// The third word of switches (the second's are used up or promised): the same files and variables, read into
// g_switches3_off and asked through switched_on3()
enum {
    // "tmeminvold": GX's texture cache invalidated only where textures_bind finds an image made (and after each
    // EFB copy, restore and squeeze, which wl/platform does whatever the switch), as before tmem-inval: not once a
    // frame, not at the first draw after an image or stand-in was flushed while the textures stayed bound
    SWITCH3_TMEM_INV_OLD = 1u << 0,
    // "gxthreadold": the GX thread (the one the Wii pauses at the FIFO's high-water mark) taken only at a frame's
    // start, as before, not claimed by each thread that enters the GPU model (wl_gx_claim_thread)
    SWITCH3_GX_THREAD_OLD = 1u << 1,
    // "colorslotold": an indexed draw's constant colour 0 in GX's channel register even when its colour 1 is
    // sent with each vertex, as before color-slot (the console's transform unit takes a vertex's colours by
    // count: colour 1 alone is filed as colour 0, and channel 1 reads a colour no vertex sends)
    SWITCH3_COLOR_SLOT_OLD = 1u << 2,
    // "xfnormold": GX's lighting given the lit colours' largest scale s in the normal matrix and each light's colour
    // times 1 / s, as before gx-vertex-xf. The console's transform unit makes the transformed normal of unit length
    // before it lights (RVL SDK GX.pdf 5.1 p34 and 6.3 p44), so the scale is lost there: lit colours 1 / s times too
    // bright or too dark. Now the normal matrix is the identity and each light's colour is its scale itself
    SWITCH3_XF_NORM_OLD = 1u << 3,
    // "idxffffold": an indexed draw whose indices span 65536 elements read by GX through the arrays, as before
    // gx-vertex-xf: its last element's index is 0xFFFF, which GX takes for a vertex to skip (GX.pdf 4.2 p14; the
    // Advanced GX guide: a primitive must skip all its vertices or none). Now such a draw sends its vertices
    SWITCH3_INDEX_FFFF_OLD = 1u << 4,
    // "stencilold": a draw that tests the stencil drawn as if its test passed, as before stencil. Now a draw
    // that marks a stencil bit (Halo's first-person model, bit 0) and the draws that test that bit set are drawn
    // in a depth layer in front of the rest, which the draws that test it clear cannot pass (nv2a_stencil.h)
    SWITCH3_STENCIL_OLD = 1u << 8,
    // "stencilqold": an occlusion query with the stencil test on skipped (its count 0), as before stencil: every
    // one of Halo's (its lens flares and glows test the stencil's bit 0), so none was ever seen. Now counted
    SWITCH3_STENCIL_QUERY_OLD = 1u << 9,
    // "gqrsaveold": the fused forms and the paired colour words set GQR6 (u8) and GQR7 (s16) at each use and restore
    // the values they found (GQR6 and GQR7 put back to libogc's 0 first), as before gqr-once. libogc switches no GQR
    // with the thread, so a thread preempted between its set and its loads could resume with another's restored 0
    // and read its bytes and shorts as floats. Now the two are the program's constants, set once at boot
    // (platform.h, WL_GQR6_U8), and the forms set nothing
    SWITCH3_GQR_SAVE_OLD = 1u << 5,
    // "sumclampold": the final combiner's V1R0_SUM clamped to [0, 1] whatever its CLAMP_SUM setting, as before
    // nv2a-wiring (wl_xbox_psh_set_sum_clamp_old; XDK 3911 help PSFinalCombinerInputsEFG: up to 2 without it)
    SWITCH3_SUM_CLAMP_OLD = 1u << 6,
    // "alphakillold": a texture stage's alpha kill (TEXTURE_CONTROL0 bit 2, D3DTSS_ALPHAKILL) ignored, as before
    // nv2a-wiring: its fragments of texel alpha 0 drawn (alpha_kill_apply)
    SWITCH3_ALPHA_KILL_OLD = 1u << 7,
    // "depthwindowold": the depth window (ZMIN_MAX_CONTROL's cull outside CLIP_MIN .. CLIP_MAX) ignored, as
    // before nv2a-wiring: a perspective draw's geometry beyond the far plane drawn (projection_load)
    SWITCH3_DEPTH_WINDOW_OLD = 1u << 11, // (8 and 9 are stencil's)
    // "lodbiasold": a texture's LOD bias (TEXTURE_FILTER 12:0, D3DTSS_MIPMAPLODBIAS) ignored, as before
    // nv2a-wiring (textures_bind)
    SWITCH3_LOD_BIAS_OLD = 1u << 12,
    // "halfpixelold": half a pixel added to every position, as before nv2a-wiring. Direct3D's viewport offset
    // already holds the 0.5 between its pixel centres and the hardware's (XDK 3911 whitepaper "Understanding the
    // Xbox Vertex Shader Processor": 0.53125 = 0.5 + 1/32), so the second half moved every draw down and right
    SWITCH3_HALF_PIXEL_OLD = 1u << 10,
    // "stencilbitold": the stencil's layer is bit 0 whatever the draws mark, as before. Now the bit is learnt from
    // the draws (WlNv2aStencilRule: the last marking draw's lowest bit), no bit number wired in
    SWITCH3_STENCIL_BIT_OLD = 1u << 13,
    // "fenceold": memory the GPU reads in the draw path reused after a wait for the GPU that timed out, as before
    // fence: the vertex arrays pending freed after any wait and by the frames counted (no fence), the made ring's
    // chunk, a stand-in's ring slot, a render target's slot and a park's blocks written or given back anyway, and
    // an array's source not checked again after a wait inside its lookup. Now each is kept until the GPU is past
    // it (RVL SDK GX.pdf 13.6 p145, 13.7.2 p148; 13.6.1 p145: no "timed out, so done"), the draw that needed it
    // skipped (counted: stats.fence_kept, the "GX fence" status line)
    SWITCH3_FENCE_OLD = 1u << 14,
    // "stencil2old": a second stencil bit (Halo's decals' bit 1, which the multiplying pass after them tests clear)
    // drawn as if its tests passed, as before. Now its marks write GX's depth a step nearer, the back buffer's depth
    // kept before the first and written back after the last of its draws, so the pass's EQUAL depth test fails on
    // them (nv2a_stencil.h)
    SWITCH3_STENCIL_SECOND_OLD = 1u << 15,
    // "targetverify": a check put ON: 1 copy in TARGET_VERIFY_EVERY into memory not invalidated again (a resident
    // target, a kept frame) compared cached and uncached after it (gx_target.h, wl_gx_target_verify); the host's
    // WL_XB_TARGETVERIFY: the FIFO checker's rule on processor writes over a copy's range
    SWITCH3_TARGET_VERIFY = 1u << 20,
    // "dotbiasold": a dot product of two signed values (expand, half bias) with every term biased by TEV's -1/2
    // (-128/255, half a step low a term, up to 3 steps under the scale), as before approx. Now the terms' -1/2
    // alternate with subtracted terms' +1/2, which cancel (psh.h, wl_xbox_psh_set_dot_bias_old)
    SWITCH3_DOT_BIAS_OLD = 1u << 16,
    // "sdotold": a dot product whose result a later stage reads signed (dot / 2 + 1/2) failing the signed attempt,
    // clamped to 0..1 and approximated ("a signed value clamped to 0"), as before approx. Now its sum is left whole
    // in TEV's signed register and read through d (psh.h, wl_xbox_psh_set_sdot_old)
    SWITCH3_SDOT_OLD = 1u << 17, // (19 left to approx)
    // "regdotold": a dot product of a register's colour as its product or 1, approximated, as before register-dot
    // (psh.h, wl_xbox_psh_set_regdot_old). Now made again from the register's inputs in the alpha half
    SWITCH3_REGDOT_OLD = 1u << 18,
    // "deptexold": the NV2A's dependent lookups (texture modes 0B DOT_RFLCT_DIFF and 0C DOT_RFLCT_SPEC, a
    // bumped reflection: Halo's environment specular) unavailable, as before dependent-tex: the cube map read
    // as 0 and a dot product with the normal's lookup as 1 ("a dot product with a texture GX cannot sample").
    // Now made per vertex at the bump's flat normal (dependent_lookups): the reflection's sphere-map
    // coordinate and the normal's lookup in colour 1 (bit 22 left to dependent-tex)
    SWITCH3_DEP_TEX_OLD = 1u << 21,
    // "syncbatchold": each image, vertex array and made-ring run the draw path makes flushed with its own full
    // sync (DCFlushRange), as before. Now each is flushed without one and the draw's primitive (or TLUT load)
    // pays a single PPCSync first (RVL OS man DCFlushRange/DCFlushRangeNoSync, OS 5.3 p.38: NoSync for several
    // ranges, one PPCSync before the data is relied on; commit, platform.h)
    SWITCH3_SYNC_BATCH_OLD = 1u << 25, // (21-24 left to the other pass-3 rows; 22 is tlut512's)
    // "negmapold": a pixel program's combiner writes made wherever a later stage names them, read or not, as
    // before negated-mapping (psh.h, wl_xbox_psh_set_negmap_old): Halo's model program then ran past 16 TEV
    // stages, and the approximation that fit gave its N.L dot product 1, its light's cube map dropped (the
    // "program dropped a map ... (a negated mapping)" on the console)
    SWITCH3_NEG_MAP_OLD = 1u << 30,
    // "signedold": a pixel program's signed values clamped to [0, 1] where TEV computes them, unflagged, and
    // MUX_LSB taken as MUX_MSB, as before signed-combiners (psh.h, wl_xbox_psh_set_signed_old)
    SWITCH3_SIGNED_OLD = 1u << 29,
    // "flashold": a draw that tests the stencil's layer bit set with the depth test (Halo's muzzle flash and
    // ammunition counter, NOTEQUAL 0) drawn in the NEAR layer as before, over all of the world as well as on the
    // weapon. Now the world's depth is lifted out of its reach first (a depth copy read by a quad that writes a depth
    // the draw fails where the copy's is the world's) and put back after the last of them (nv2a_stencil.h)
    SWITCH3_FLASH_OLD = 1u << 26,
    // "liftviewold": the draw that lifts the world (stencil_lift, above) drawn through the lift's quad's viewport and
    // scissor, the whole EFB, as before lift-view. On a picture drawn narrow (a 16:9 screen: the back buffer in the
    // EFB's last columns) that put the draw a quarter of its distance from the EFB's left edge further left (40-odd
    // pixels by the rifle's counter): the counter's first element (the compass) drawn off its display every frame,
    // and any element after which the world was lifted again for one frame. Now the draw's own are put back (view_again)
    SWITCH3_LIFT_VIEW_OLD = 1u << 28,
    // "fitreuseold": a pass over the vertices of a draw that wrote the depth this frame fitted as any draw (its
    // transform's fit, made again when a draw between them missed it), as before fit-reuse. Now it takes that
    // draw's fit (fit_writer_pass): a press_14 on the console, the cutscene's ship white (its z-equal passes failed z)
    SWITCH3_FIT_REUSE_OLD = 1u << 27,
    // "clipold": a made draw's triangles GX cannot colour right (across w = 0 with colours that differ, HW2
    // errata 1.2; GX's screen-space colours far from the NV2A's perspective ones: the console's wedges, "polygon
    // shards") sent as they are, counted alone, as before clip-guard. Without it they are cut on the processor
    // (clip_plan, nv2a_clip.h)
    SWITCH3_CLIP_OLD = 1u << 31,
    // "minmaxold": a draw blended by MAX (XDK D3DBLENDOP_MAX: max(s, d), the factors not read) approximated in one
    // pass by s (1 - d) + d, as before minmax-blend (up to 64 steps of 255 over max: s = d = 128 gives 192). Now
    // drawn in two GX passes a piece, GX's subtraction then its addition: clamp0(d - s) + s = max(s, d), exact
    // (wl_nv2a_gx_blend_max_pass; blend_max_draw)
    SWITCH3_MIN_MAX_OLD = 1u << 23,
    // "maxwhole": a MAX draw's two passes made over the whole draw, not a primitive at a time: fewer calls, and
    // brighter than max where its primitives overlap (d - s1 - s2, clamped, + s1 + s2)
    SWITCH3_MAX_WHOLE = 1u << 24,
};
#define TARGET_VERIFY_EVERY 31u // (a prime, as fifoverify's: each sample waits for the GPU and reads 1 MB uncached)

static const struct {
    const char *file, *env;
    unsigned bit;
} k_switches3[] = {
    {"tmeminvold", "WL_XB_TMEMINVOLD", SWITCH3_TMEM_INV_OLD},
    {"targetverify", "WL_XB_TARGETVERIFY", SWITCH3_TARGET_VERIFY},
    {"tlut512", "WL_XB_TLUT512", SWITCH2_TLUT512},
    {"gxthreadold", "WL_XB_GXTHREADOLD", SWITCH3_GX_THREAD_OLD},
    {"colorslotold", "WL_XB_COLORSLOTOLD", SWITCH3_COLOR_SLOT_OLD},
    {"xfnormold", "WL_XB_XFNORMOLD", SWITCH3_XF_NORM_OLD},
    {"idxffffold", "WL_XB_IDXFFFFOLD", SWITCH3_INDEX_FFFF_OLD},
    {"stencilold", "WL_XB_STENCILOLD", SWITCH3_STENCIL_OLD},
    {"stencilqold", "WL_XB_STENCILQOLD", SWITCH3_STENCIL_QUERY_OLD},
    {"stencilbitold", "WL_XB_STENCILBITOLD", SWITCH3_STENCIL_BIT_OLD},
    {"stencil2old", "WL_XB_STENCIL2OLD", SWITCH3_STENCIL_SECOND_OLD},
    {"fenceold", "WL_XB_FENCEOLD", SWITCH3_FENCE_OLD},
    {"gqrsaveold", "WL_XB_GQRSAVEOLD", SWITCH3_GQR_SAVE_OLD},
    {"sumclampold", "WL_XB_SUMCLAMPOLD", SWITCH3_SUM_CLAMP_OLD},
    {"alphakillold", "WL_XB_ALPHAKILLOLD", SWITCH3_ALPHA_KILL_OLD},
    {"depthwindowold", "WL_XB_DEPTHWINDOWOLD", SWITCH3_DEPTH_WINDOW_OLD},
    {"lodbiasold", "WL_XB_LODBIASOLD", SWITCH3_LOD_BIAS_OLD},
    {"halfpixelold", "WL_XB_HALFPIXELOLD", SWITCH3_HALF_PIXEL_OLD},
    {"negmapold", "WL_XB_NEGMAPOLD", SWITCH3_NEG_MAP_OLD},
    {"signedold", "WL_XB_SIGNEDOLD", SWITCH3_SIGNED_OLD},
    {"dotbiasold", "WL_XB_DOTBIASOLD", SWITCH3_DOT_BIAS_OLD},
    {"sdotold", "WL_XB_SDOTOLD", SWITCH3_SDOT_OLD},
    {"regdotold", "WL_XB_REGDOTOLD", SWITCH3_REGDOT_OLD},
    {"deptexold", "WL_XB_DEPTEXOLD", SWITCH3_DEP_TEX_OLD},
    {"syncbatchold", "WL_XB_SYNCBATCHOLD", SWITCH3_SYNC_BATCH_OLD},
    {"flashold", "WL_XB_FLASHOLD", SWITCH3_FLASH_OLD},
    {"fitreuseold", "WL_XB_FITREUSEOLD", SWITCH3_FIT_REUSE_OLD},
    {"clipold", "WL_XB_CLIPOLD", SWITCH3_CLIP_OLD},
    {"minmaxold", "WL_XB_MINMAXOLD", SWITCH3_MIN_MAX_OLD},
    {"maxwhole", "WL_XB_MAXWHOLE", SWITCH3_MAX_WHOLE},
    {"liftviewold", "WL_XB_LIFTVIEWOLD", SWITCH3_LIFT_VIEW_OLD},
};

// The fourth word of switches (the third's are used up): the same files and variables, read into g_switches4_off
// and asked through switched_on4()
enum {
    // "clipscanold": the clip guard's look at a transform unit's draw by index as before clipscan: the box of the
    // positions it names gathered at each draw, and when that box is not clear every element of the array's span
    // coded, those the indices skip too. Without it the box of the whole array, made once when the vertex cache
    // converted it (wl_nv2a_vcache_box), is asked first (it holds every element the draw names: clear, the draw's
    // is), and only the elements the indices name are coded, each once (clip_indexed_clear): the same verdicts
    SWITCH4_CLIP_SCAN_OLD = 1u << 0,
    // "cornersfastold": the clip guard's corners_clear as before cornersfast (nv2a_clip.c: each vertex through
    // clip_of and corner_case, those carried from a clear batch again)
    SWITCH4_CORNERS_FAST_OLD = 1u << 1,
    // "casefastold": the clip guard's triangles each by wl_nv2a_clip_case, as before casefast (nv2a_clip.c: a
    // batch's corners made once a vertex, an edge's square root only where it can pass the tolerance)
    SWITCH4_CASE_FAST_OLD = 1u << 2,
    // "codefastold": clip_indexed_clear's corner codes each by wl_nv2a_clip_code, as before codefast
    // (wl_nv2a_clip_codes: one call a draw)
    SWITCH4_CODE_FAST_OLD = 1u << 3,
    // "xfmemoold": clip_indexed_clear looks at every transform unit draw past its array's box, as before xfmemo
    // (a draw drawn again in the frame, in another pass, of the same positions, indices and clip space: its verdict
    // kept, xf_memo_find)
    SWITCH4_XF_MEMO_OLD = 1u << 4,
    // "madeflushold": a batch's new slots written back (dcbf) at the end of vertices_make, before the clip guard
    // reads them back, as before flushlate. A dcbf leaves the line invalid in L1 (Broadway manual 3.4.2.4 p.139)
    // and its push invalidates the L2 sector (9.1.1.1 p.316), so each of the guard's loads came from memory. Now
    // backend_draw_body writes each batch back once the guard has read it, still before GX is sent its indices
    // or the primitive begins (made_flush; the sync owed paid there by the direct layer: Broadway 2.3.4.7 p.116)
    SWITCH4_MADE_FLUSH_OLD = 1u << 5,
    // "clipfloatold": the clip guard's loops over vertices (nv2a_clip.c's vertices_clear, corners_make and
    // wl_nv2a_clip_codes) load a position's words as integers and move them to floats, as before clipfloat:
    // devkitPPC's GCC 16 makes that a word load, a store to the stack and a float load (WlNv2aClipForm.float_old)
    SWITCH4_CLIP_FLOAT_OLD = 1u << 6,
    // "boxfloatold": clip_indexed_rest's box over the draw's positions reads each element's words and moves each to
    // a float, as before boxfloat (now three float loads an element into six scalar bounds, the element's choice
    // made once for the loop: the same box, the same nonfinite)
    SWITCH4_BOX_FLOAT_OLD = 1u << 7,
    // "pushpairold": no dcbt ahead of the push buffer, as before (pushpair: the pusher's header loop and
    // the 16-bit index lines ask for the pair of lines two on once a pair, at the pair's second line: one miss to
    // memory at a time in L1, Broadway manual 8.2.3 p.277; the L2's 64-byte fetch, p.278; nv2a_kelvin.h).
    // (bits 16 on: gxmem's; vshhot takes from bit 8)
    SWITCH4_PUSH_PAIR_OLD = 1u << 16,
    // "vshtouchold": a fused form asks for no line of the next vertex, as before vshtouch (WlXboxVshFused's
    // touch_step 0: its dcbt asks again for the line of the vertex whose inputs it has just read). Now, once a
    // vertex's inputs are read, the line of the next vertex's last byte in the form's first input's array is asked
    // for (dcbt: BroadwayUserManual 3.4.2.1 p.138), so its miss (Broadway's one data load buffer, 8.2.3 p.276) runs
    // behind the vertex's program instead of in front of the next vertex's first load
    SWITCH4_VSH_TOUCH_OLD = 1u << 8,
};

static const struct {
    const char *file, *env;
    unsigned bit;
} k_switches4[] = {
    {"clipscanold", "WL_XB_CLIPSCANOLD", SWITCH4_CLIP_SCAN_OLD},
    {"cornersfastold", "WL_XB_CORNERSFASTOLD", SWITCH4_CORNERS_FAST_OLD},
    {"casefastold", "WL_XB_CASEFASTOLD", SWITCH4_CASE_FAST_OLD},
    {"codefastold", "WL_XB_CODEFASTOLD", SWITCH4_CODE_FAST_OLD},
    {"xfmemoold", "WL_XB_XFMEMOOLD", SWITCH4_XF_MEMO_OLD},
    {"madeflushold", "WL_XB_MADEFLUSHOLD", SWITCH4_MADE_FLUSH_OLD},
    {"clipfloatold", "WL_XB_CLIPFLOATOLD", SWITCH4_CLIP_FLOAT_OLD},
    {"boxfloatold", "WL_XB_BOXFLOATOLD", SWITCH4_BOX_FLOAT_OLD},
    {"pushpairold", "WL_XB_PUSHPAIROLD", SWITCH4_PUSH_PAIR_OLD},
    {"vshtouchold", "WL_XB_VSHTOUCHOLD", SWITCH4_VSH_TOUCH_OLD},
};

// (volatile: noxftexgen's and noxtexgen's bits also set while the title runs, the play step "switch <name> on|off":
// wl/base/runswitch.h, registered at create)
static volatile unsigned g_switches_off;
static unsigned g_switches2_off;
static unsigned g_switches3_off;
static unsigned g_switches4_off;
static bool switched_on2(unsigned bit);
static bool switched_on3(unsigned bit);
static bool switched_on4(unsigned bit);
// (WL_XB_FITVERIFY on the host: projection_fit's kept fits checked against the vertices' at each use)
static bool g_fit_verify;
static bool made_index_on(void);
// the GX state ledger on (gxstate_on; g_gxstate_env: by WL_XB_GXSTATE on the host, kept whatever the title folder has)
static void gxstate_on(bool on);
static bool g_gxstate_env;
// "passrouteold" (WL_XB_PASSROUTEOLD): a surface's passes made each its own way, as before pass-route (one by GX's
// transform unit, another by the processor: pass_route_cpu)
static bool g_pass_route_old, g_pass_route_env;
// "ringzeroold" (WL_XB_RINGZEROOLD): the made ring's slots from its first byte, as before ring-zero: slot 0's lines,
// which the transform unit's flush strip keeps in GX's vertex cache, written again each lap (MADE_RESERVE)
static bool g_ring_zero_old, g_ring_zero_env;
// "drawfixedold" (WL_XB_DRAWFIXEDOLD): a draw's fixed work as before drawfixed: the clip guard's batch words
// gathered into an array of their own (made_read), the draw's key made at each of its uses (clip_key), the canonical
// points' signature set hashed at every fit (signature_set). The same words to GX, the same pictures and counts either
// way: bookkeeping alone
static bool g_draw_fixed_old, g_draw_fixed_env;

static inline bool draw_fixed_on(void) {
    return !g_draw_fixed_old;
}

// where the made ring's slots begin each lap: past its reserve, which stays zero for the flush strip (MADE_RESERVE)
static inline uint32_t made_start(void) {
    return g_ring_zero_old ? 0u : MADE_RESERVE;
}
static struct {
    uint32_t logged_leaks, logged_varying, logged_unknown, frames;
} g_gxstate;
// the made ring's rules checked (made_check: WL_XB_MADECHECK or WL_XB_FIFOCHECK, the console's fifoverify)
static struct {
    bool on;
    uint32_t draws, indices, broken, next_summary;
    unsigned logged;
    uint32_t guard_at, guard_len; // (the bytes after the draw's slots as made_place found them)
    uint8_t guard[MADE_GUARD];
} g_made_check;

// texinvalall, tlutreloadold, tlutkeep and tlutsrcold: from the title folder (`title_dir`), or the host's environment
// (NULL); texinvalall registered as a run-time switch either way. tlutkeep: the TLUT slots kept from frame to frame,
// each palette loaded once while its slot is believed to hold it (gx_shadow.h's wl_gx_shadow_tlut_frame); tlutsrcold:
// a TLUT load reading the converted texture's palette in the arena, not the direct layer's copy (gx_direct.h)
static void texinval_switches(const char *title_dir) {
    char path[WL_FS_PATH_MAX];
    bool on, old, keep, src_old;

    (void)wl_runswitch_register("texinvalall", &g_texinvalall);
    if (title_dir != NULL) {
        snprintf(path, sizeof path, "%s/texinvalall", title_dir);
        on = wl_platform_fs_exists(path);
        snprintf(path, sizeof path, "%s/tlutreloadold", title_dir);
        old = wl_platform_fs_exists(path);
        snprintf(path, sizeof path, "%s/tlutkeep", title_dir);
        keep = wl_platform_fs_exists(path);
        snprintf(path, sizeof path, "%s/tlutsrcold", title_dir);
        src_old = wl_platform_fs_exists(path);
    } else {
        on = getenv("WL_XB_TEXINVALALL") != NULL;
        old = getenv("WL_XB_TLUTRELOADOLD") != NULL;
        keep = getenv("WL_XB_TLUTKEEP") != NULL;
        src_old = getenv("WL_XB_TLUTSRCOLD") != NULL;
    }
    if (keep) {
        WL_LOG_I(TAG, "draw path: tlutkeep (a cut off: the TLUTs kept from frame to frame)");
    }
    if (src_old) {
        WL_LOG_I(TAG, "draw path: tlutsrcold (a cut off: a TLUT loaded from the arena's palette)");
    }
    if (keep || title_dir != NULL) {
        wl_gx_shadow_tlut_keep(keep);
    }
    if (src_old || title_dir != NULL) {
        wl_gx_direct_tlut_source_old(src_old);
    }
    if (on) {
        g_texinvalall = true;
        WL_LOG_I(TAG, "texinvalall: GX's texture cache invalidated, the TLUTs loaded again and GXTexModeSync before "
                      "every textured draw (a diagnostic)");
    }
    if (old) {
        WL_LOG_I(TAG, "draw path: tlutreloadold (a cut off)");
    }
    if (old || title_dir != NULL) {
        wl_gx_direct_tlut_reload_old(old);
    }
}

void wl_nv2a_gx_set_switches(const char *title_dir) {
    char path[WL_FS_PATH_MAX];

    g_switches_off = 0;
    for (size_t i = 0; i < sizeof k_switches / sizeof k_switches[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", title_dir, k_switches[i].file);
        if (wl_platform_fs_exists(path)) {
            g_switches_off |= k_switches[i].bit;
            WL_LOG_I(TAG, "draw path: %s (a cut off)", k_switches[i].file);
        }
    }
    g_switches2_off = 0;
    for (size_t i = 0; i < sizeof k_switches2 / sizeof k_switches2[0]; i++) {
        if (k_switches2[i].file == NULL) {
            continue;
        }
        snprintf(path, sizeof path, "%s/%s", title_dir, k_switches2[i].file);
        if (wl_platform_fs_exists(path)) {
            g_switches2_off |= k_switches2[i].bit;
            WL_LOG_I(TAG, "draw path: %s (a cut off)", k_switches2[i].file);
        }
    }
    g_switches3_off = 0;
    for (size_t i = 0; i < sizeof k_switches3 / sizeof k_switches3[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", title_dir, k_switches3[i].file);
        if (wl_platform_fs_exists(path)) {
            g_switches3_off |= k_switches3[i].bit;
            WL_LOG_I(TAG, "draw path: %s (a cut off)", k_switches3[i].file);
        }
    }
    g_switches4_off = 0;
    for (size_t i = 0; i < sizeof k_switches4 / sizeof k_switches4[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", title_dir, k_switches4[i].file);
        if (wl_platform_fs_exists(path)) {
            g_switches4_off |= k_switches4[i].bit;
            WL_LOG_I(TAG, "draw path: %s (a cut off)", k_switches4[i].file);
        }
    }
    wl_gx_set_thread_old(!switched_on3(SWITCH3_GX_THREAD_OLD));
#if WL_NV2A_COLOR_PAIRED
    // (gqrsaveold: GQR6 and GQR7 as libogc leaves them, 0, for the old set-and-restore around each use)
    if (!switched_on3(SWITCH3_GQR_SAVE_OLD)) {
        wl_nv2a_gqr_set(0u, 0u);
    }
#endif
    texinval_switches(title_dir);
    wl_nv2a_texverify_set_switches(title_dir); // (nv2a_texverify.h: "texverify", "notexverify")
    wl_nv2a_texguard_set_switches(title_dir);  // (nv2a_texguard.h: "notexguard")
    wl_nv2a_arenaguard_set_switches(title_dir); // (nv2a_arenaguard.h: "noarenaguard", "arenahealold")
    wl_nv2a_bufguard_set_switches(title_dir);  // (nv2a_bufguard.h: "nobufguard")
    wl_nv2a_fptrace_set_switches(title_dir);   // (nv2a_fptrace.h: "fptrace", WL_XB_FPTRACE)
    wl_nv2a_fb_set_switches(title_dir);        // (nv2a_fallback.h: "drawkinds", "nokinds", the fixes' old forms)
    wl_gx_direct_fifo_verify(switched_on2(SWITCH2_FIFO_VERIFY) ? 0u : FIFO_VERIFY_EVERY);
    wl_gx_target_verify(switched_on3(SWITCH3_TARGET_VERIFY) ? 0u : TARGET_VERIFY_EVERY);
    wl_gx_direct_tlut512(!switched_on2(SWITCH2_TLUT512));
    // (the ring's rules checked with fifoverify: made_check)
    g_made_check.on = !switched_on2(SWITCH2_FIFO_VERIFY);
    g_made_check.next_summary = 1;
    g_tex_check.on = !switched_on2(SWITCH2_FIFO_VERIFY);
    g_tex_check.next_summary = 64;
    wl_nv2a_geocheck_switches(title_dir);
    wl_xbox_psh_set_switches(title_dir); // (psh.h: "rdrangeold", WL_XB_RDRANGEOLD)
    // (gxdrawsync, a diagnostic put ON, off by default: GX waited for after every primitive, the live run as serial as
    // a replay; gx_direct.h, wl_gx_direct_draw_sync. WL_XB_GXDRAWSYNC on the host; its waits: the status line)
    snprintf(path, sizeof path, "%s/gxdrawsync", title_dir);
    {
        bool draw_sync = wl_platform_fs_exists(path);

#if !defined(__wii__)
        draw_sync = draw_sync || getenv("WL_XB_GXDRAWSYNC") != NULL;
#endif
        wl_gx_direct_draw_sync(draw_sync);
        if (draw_sync) {
            WL_LOG_W(TAG, "draw path: gxdrawsync on (a diagnostic: GX waited for after every primitive, a token each; "
                          "slow; the waits in the status line)");
        }
    }
    // (zeroinfold: vertex programs' products IEEE's, 0 * infinity a NaN, as before vsh-zeroinf; vsh_native.h)
    snprintf(path, sizeof path, "%s/zeroinfold", title_dir);
    if (wl_platform_fs_exists(path)) {
        wl_xbox_vsh_set_zero_rule(0);
        WL_LOG_I(TAG, "draw path: zeroinfold (a cut off)");
    }
    // (vshclamp: a vertex program's relative read out of the 192 the nearest row, as before vsh-nan; vsh.h)
    snprintf(path, sizeof path, "%s/vshclamp", title_dir);
    if (wl_platform_fs_exists(path)) {
        wl_xbox_vsh_set_range_rule(0);
        WL_LOG_I(TAG, "draw path: vshclamp (a cut off)");
    }
    // (rsqold: the paired singles' RSQ in two single steps, two ulps off and RSQ(1) below 1, as before; vsh.h)
    snprintf(path, sizeof path, "%s/rsqold", title_dir);
    if (wl_platform_fs_exists(path)) {
        wl_xbox_vsh_set_rsq_rule(0);
        WL_LOG_I(TAG, "draw path: rsqold (a cut off)");
    }
    // (ringzeroold: the made ring's slots from its first byte, slot 0's lines read stale from GX's vertex cache)
    snprintf(path, sizeof path, "%s/ringzeroold", title_dir);
    g_ring_zero_old = g_ring_zero_env || wl_platform_fs_exists(path);
    if (g_ring_zero_old) {
        WL_LOG_I(TAG, "draw path: ringzeroold (a cut off)");
    }
    // (passrouteold: a surface's passes each made its own way, the transform unit's or the processor's: pass_route_cpu)
    snprintf(path, sizeof path, "%s/passrouteold", title_dir);
    g_pass_route_old = g_pass_route_env || wl_platform_fs_exists(path);
    if (g_pass_route_old) {
        WL_LOG_I(TAG, "draw path: passrouteold (a cut off)");
    }
    // (drawfixedold: a draw's fixed work as before drawfixed; the same words to GX either way)
    snprintf(path, sizeof path, "%s/drawfixedold", title_dir);
    g_draw_fixed_old = g_draw_fixed_env || wl_platform_fs_exists(path);
    if (g_draw_fixed_old) {
        WL_LOG_I(TAG, "draw path: drawfixedold (a cut off)");
    }
    snprintf(path, sizeof path, "%s/nativecheck", title_dir); // (vsh.h: one call in 64)
    if (wl_platform_fs_exists(path)) {
        native_check_on(64);
    }
    snprintf(path, sizeof path, "%s/gxstate", title_dir); // (the GX state ledger: gx_ledger.h)
    gxstate_on(wl_platform_fs_exists(path) || g_gxstate_env);
    WL_LOG_I(TAG, "made vertices: %s", made_index_on() ? "the ring GX reads by index on (madeindex)"
                                                       : "sent whole (the ring is on only with the switch madeindex)");
}

static bool switched_on(unsigned bit) {
    return (g_switches_off & bit) == 0;
}

static bool switched_on2(unsigned bit) {
    return (g_switches2_off & bit) == 0;
}

static bool switched_on3(unsigned bit) {
    return (g_switches3_off & bit) == 0;
}

static bool switched_on4(unsigned bit) {
    return (g_switches4_off & bit) == 0;
}

// (commit's: NoSync flushes and one sync a primitive, unless syncbatchold or fifoverify)
static bool sync_batch_on(void) {
    return switched_on3(SWITCH3_SYNC_BATCH_OLD) && switched_on2(SWITCH2_FIFO_VERIFY);
}

static bool fence_old(void) {
    return !switched_on3(SWITCH3_FENCE_OLD);
}

// A render target's image: a free piece of the textures' arena when it has one (no texture evicted
// for it: the heap, short during a level, keeps what it would have lent), else the heap's
// (targets_on_heap: always the heap's).
static void *target_alloc(WlNv2aGx *gx, size_t bytes) {
    void *p = wl_nv2a_gx_spare_alloc(gx, bytes);
    return p != NULL ? p : gx->textures.cfg.alloc(gx->textures.cfg.user, bytes);
}

static void target_release(WlNv2aGx *gx, void *memory) {
    if (!wl_nv2a_texcache_spare_free(&gx->textures, memory)) {
        gx->textures.cfg.release(gx->textures.cfg.user, memory);
    }
}

WlNv2aGx *wl_nv2a_gx_create(const WlNv2aGxConfig *cfg) {
    WlNv2aGx *gx = calloc(1, sizeof *gx);
    WlNv2aTexCacheConfig textures;
    WlNv2aVCacheConfig vertices;

#if !defined(__wii__)
    (void)wl_nv2a_geocheck_on(); // (WL_XB_NOGEOCHECK, WL_XB_GEOCHECK)
    g_fit_verify = getenv("WL_XB_FITVERIFY") != NULL;
    if (getenv("WL_XB_ZEROINFOLD") != NULL) {
        wl_xbox_vsh_set_zero_rule(0); // (zeroinfold: vsh_native.h)
    }
    if (getenv("WL_XB_VSHCLAMP") != NULL) {
        wl_xbox_vsh_set_range_rule(0); // (vshclamp: vsh.h)
    }
    if (getenv("WL_XB_RSQOLD") != NULL) {
        wl_xbox_vsh_set_rsq_rule(0); // (rsqold: vsh.h)
    }
    if (getenv("WL_XB_NATIVECHECK") != NULL) {
        native_check_on(atoi(getenv("WL_XB_NATIVECHECK")) > 0 ? atoi(getenv("WL_XB_NATIVECHECK")) : 64); // (vsh.h)
        if (getenv("WL_XB_NATIVECHECK_DUMP") != NULL) {
            wl_xbox_vsh_native_checked.dump = native_check_dump;
        }
    }
    wl_nv2a_texverify_env(); // (WL_XB_TEXVERIFY, WL_XB_NOTEXVERIFY)
    wl_nv2a_fptrace_set_switches(NULL); // (WL_XB_FPTRACE, WL_XB_FPTRACE_OUT: nv2a_fptrace.h)
    texinval_switches(NULL); // (WL_XB_TEXINVALALL, WL_XB_TLUTRELOADOLD, WL_XB_TLUTKEEP, WL_XB_TLUTSRCOLD)
    if (getenv("WL_XB_NODRAWCUTS") != NULL) {
        g_draw_cuts = false;
    }
    g_pass_route_old = g_pass_route_env = getenv("WL_XB_PASSROUTEOLD") != NULL;
    // (kept when the title folder's file set it before the create)
    g_ring_zero_env = getenv("WL_XB_RINGZEROOLD") != NULL;
    g_ring_zero_old = g_ring_zero_old || g_ring_zero_env;
    g_draw_fixed_env = getenv("WL_XB_DRAWFIXEDOLD") != NULL;
    g_draw_fixed_old = g_draw_fixed_old || g_draw_fixed_env;
    if (getenv("WL_XB_GXSTATE") != NULL) {
        g_gxstate_env = true;
        gxstate_on(true); // (the GX state ledger: gx_ledger.h)
    }
    for (size_t i = 0; i < sizeof k_switches / sizeof k_switches[0]; i++) {
        if (getenv(k_switches[i].env) != NULL) {
            g_switches_off |= k_switches[i].bit;
        }
    }
    for (size_t i = 0; i < sizeof k_switches2 / sizeof k_switches2[0]; i++) {
        if (k_switches2[i].env != NULL && getenv(k_switches2[i].env) != NULL) {
            g_switches2_off |= k_switches2[i].bit;
        }
    }
    for (size_t i = 0; i < sizeof k_switches3 / sizeof k_switches3[0]; i++) {
        if (getenv(k_switches3[i].env) != NULL) {
            g_switches3_off |= k_switches3[i].bit;
        }
    }
    for (size_t i = 0; i < sizeof k_switches4 / sizeof k_switches4[0]; i++) {
        if (getenv(k_switches4[i].env) != NULL) {
            g_switches4_off |= k_switches4[i].bit;
        }
    }
    wl_gx_set_thread_old(!switched_on3(SWITCH3_GX_THREAD_OLD));
#if WL_NV2A_COLOR_PAIRED
    // (gqrsaveold: GQR6 and GQR7 as libogc leaves them, 0, for the old set-and-restore around each use)
    if (!switched_on3(SWITCH3_GQR_SAVE_OLD)) {
        wl_nv2a_gqr_set(0u, 0u);
    }
#endif
    if (!switched_on2(SWITCH2_FIFO_VERIFY)) {
        wl_gx_direct_fifo_verify(FIFO_VERIFY_EVERY);
    }
    if (!switched_on3(SWITCH3_TARGET_VERIFY)) {
        wl_gx_target_verify(TARGET_VERIFY_EVERY);
    }
    if (!switched_on2(SWITCH2_TLUT512)) {
        wl_gx_direct_tlut512(true);
    }
    // (the ring's rules: made_check)
    g_made_check.on = getenv("WL_XB_MADECHECK") != NULL || getenv("WL_XB_FIFOCHECK") != NULL;
    g_made_check.next_summary = 1;
    g_tex_check.on = !switched_on2(SWITCH2_FIFO_VERIFY);
    g_tex_check.next_summary = 64;
#endif

    if (gx == NULL) {
        return NULL;
    }
    gx->layout_bytes = wl_gx_shadow_layout_vertex_bytes(&gx->bytes_layout);
    if (cfg != NULL) {
        gx->cfg = *cfg;
    }
    if (gx->cfg.width == 0 || gx->cfg.height == 0) {
        gx->cfg.width = 640;
        gx->cfg.height = 480;
    }
    if (gx->cfg.recipe != NULL) {
        gx->recipe = *gx->cfg.recipe;
    }
    gx->memo_vertices = (PackedVertex *)(void *)(((uintptr_t)gx->memo_space + 31u) & ~(uintptr_t)31u);
    textures = gx->cfg.textures;
    // (a light's falloff cube as its lit face, wl_nv2a_spot_coordinates, not a sphere map)
    textures.spots = true;
    textures.gpu_lag = gx->cfg.overlap ? 1u : 0u;
    textures.plain = textures.plain || !switched_on(SWITCH_TEX_PLAIN);
    textures.plain2 = textures.plain2 || !switched_on(SWITCH_TEX_PLAIN2);
    textures.frame_budget *= switched_on(SWITCH_TEX_BUDGET1) ? 2u : 1u;
    if (textures.flush == NULL) {
        textures.flush = texture_commit;
    }
    textures.coherency_old = textures.coherency_old || !switched_on2(SWITCH2_TEX_CACHE_OLD);
    if (textures.gpu_wait == NULL) {
        textures.gpu_wait = gpu_wait;
    }
    if (textures.gpu_retired == NULL && switched_on2(SWITCH2_TEX_FENCE_OLD)) {
        textures.gpu_frame = wl_gx_frame_index;
        textures.gpu_retired = wl_gx_frame_retired;
    }
    wl_nv2a_texcache_init(&gx->textures, &textures);
    vertices = gx->cfg.vertices;
    // (what the GPU reaches inside each arena checked against its end with fifoverify: gx_reach.h)
    wl_gx_reach_memory(textures.arena, textures.arena_bytes, "the textures' arena");
    wl_gx_reach_memory(vertices.arena, vertices.arena_bytes, "the vertex arrays' arena");
    vertices.gpu_lag = textures.gpu_lag;
    if (vertices.flush == NULL) {
        vertices.flush = vertex_commit;
    }
    if (vertices.gpu_wait == NULL && switched_on(SWITCH_NO_VCACHE_WAIT)) {
        vertices.gpu_wait = wl_gx_sync;
    }
    vertices.fence_old = vertices.fence_old || fence_old();
    if (vertices.gpu_retired == NULL) {
        vertices.gpu_frame = wl_gx_frame_index;
        vertices.gpu_retired = wl_gx_frame_retired;
    }
    wl_gx_target_set_fence_old(fence_old());
    gx->gpu_offset = wl_gx_frame_index() - gx->frame;
    vertices.whole_hash = vertices.whole_hash || !switched_on(SWITCH_NO_PAGE_HASH);
    wl_nv2a_set_index_bounds(switched_on(SWITCH_NO_INDEX_BOUNDS));
    wl_nv2a_set_push_cuts(switched_on(SWITCH_OLD_PUSH2));
    wl_nv2a_set_push_cuts3(switched_on(SWITCH_OLD_PUSH3));
    wl_nv2a_set_push_cuts4(switched_on(SWITCH_OLD_PUSH4));
    wl_nv2a_set_push_pairs(switched_on4(SWITCH4_PUSH_PAIR_OLD));
    wl_xbox_psh_set_keep_maps(switched_on2(SWITCH2_PSH_BLACK));
    wl_xbox_psh_set_konst_old(!switched_on2(SWITCH2_PSH_KONST_OLD));
    wl_xbox_psh_set_sum_clamp_old(!switched_on3(SWITCH3_SUM_CLAMP_OLD));
    wl_xbox_psh_set_negmap_old(!switched_on3(SWITCH3_NEG_MAP_OLD));
    wl_xbox_psh_set_signed_old(!switched_on3(SWITCH3_SIGNED_OLD));
    wl_xbox_psh_set_dot_bias_old(!switched_on3(SWITCH3_DOT_BIAS_OLD));
    wl_xbox_psh_set_sdot_old(!switched_on3(SWITCH3_SDOT_OLD));
    wl_xbox_psh_set_regdot_old(!switched_on3(SWITCH3_REGDOT_OLD));
    g_depth_scale = switched_on3(SWITCH3_DEPTH_WINDOW_OLD) ? DEPTH_SCALE_WINDOW : DEPTH_SCALE;
    g_pixel_half = switched_on3(SWITCH3_HALF_PIXEL_OLD) ? 0.0f : 0.5f;
    wl_nv2a_set_fetch_cuts(switched_on(SWITCH_OLD_FETCH));
    wl_nv2a_vcache_init(&gx->vertices, &vertices);
    wl_nv2a_pipeline_init(&gx->pipeline, gx->cfg.natives, gx->cfg.native_count);
    gx->pipeline.decoded = gx->cfg.program_decoded;
    gx->pipeline.decoded_user = gx->cfg.program_user;
    wl_xbox_psh_cache_init(&gx->psh, gx->cfg.recipe != NULL ? &gx->recipe : NULL);
    wl_gx_set_efb_alpha(!gx->cfg.no_efb_alpha);
    wl_gx_target_set_back_buffer_size(gx->cfg.width, gx->cfg.height);
    // (the back buffer's depth parked only for a target drawn with depth writes: states_apply says
    // so; shadows and their blur without a depth buffer (Halo's), and cost one EFB copy fewer each)
    wl_gx_target_set_lazy_depth(true);
    wl_gx_target_set_park_whole(false);
    // (a 16:9 screen's pillarbox drawn narrow, not narrowed by a copy of each finished frame; the
    // switch "pillarbox", WlGxBisect.pillarbox, the copy)
    if (wl_gx_draw_narrow(true) && wl_gx_target_picture(&gx->narrow_x, &gx->narrow_w)) {
        gx->narrow = true;
        WL_LOG_I(TAG, "16:9: the picture drawn into columns %u..%u", (unsigned)gx->narrow_x,
                 (unsigned)(gx->narrow_x + gx->narrow_w));
    }
    wl_gx_set_frame_overlap(gx->cfg.overlap);
    // (the switches a play script may set while the title runs: each read at every draw, by plans made per draw)
    (void)wl_runswitch_register_bit("noxftexgen", &g_switches_off, SWITCH_NO_XF_TEXGEN);
    (void)wl_runswitch_register_bit("noxtexgen", &g_switches_off, SWITCH_NO_X_TEXGEN);
    (void)wl_runswitch_register("nofusedxf", (volatile bool *)&gx->cfg.no_fused_xf);
    gx->cull_positive = WL_GX_CULL_BACK;
    gx->fit_b = 0.0f;
    return gx;
}

void wl_nv2a_gx_destroy(WlNv2aGx *gx) {
    unsigned i;

    if (gx == NULL) {
        return;
    }
    WL_NV2A_FPTRACE(wl_nv2a_fptrace_status()); // (the trace's part open closed: nv2a_fptrace.h)
    if (gx->frame_open) {
        wl_nv2a_gx_present(gx);
    }
    texinval_report(true); // (texinvalall's last window)
    if (wl_gx_ledger_active) {
        char line[640];

        (void)wl_gx_ledger_summary(line, sizeof line);
        WL_LOG_I(TAG, "gxstate: %u frames in all: %s", (unsigned)g_gxstate.frames, line);
    }
    wl_nv2a_kinds_detach(&gx->stats);
    (void)wl_runswitch_forget(&gx->cfg.no_fused_xf);
    // (GX done with what it reads before it is given back)
    (void)wl_gx_sync();
    wl_gx_set_frame_overlap(false);
    if (gx->narrow) {
        (void)wl_gx_draw_narrow(false);
    }
    wl_nv2a_texcache_clear(&gx->textures);
    wl_nv2a_vcache_clear(&gx->vertices);
    if (gx->made.ring != NULL) {
        gx->textures.cfg.release(gx->textures.cfg.user, gx->made.ring);
    }
    for (i = 0; i < TARGETS; i++) {
        if (gx->targets[i].memory != NULL) {
            target_release(gx, gx->targets[i].memory);
        }
    }
    free(gx);
}

void wl_nv2a_gx_host_bytes(const WlNv2aGx *gx, size_t *record, size_t *targets, unsigned *target_count) {
    unsigned i;

    *record = sizeof *gx + (gx->made.ring != NULL ? MADE_RING_BYTES : 0u);
    *targets = 0;
    *target_count = 0;
    for (i = 0; i < TARGETS; i++) {
        if (gx->targets[i].memory != NULL) {
            if (!wl_nv2a_texcache_spare_owns(&gx->textures, gx->targets[i].memory)) {
                *targets += gx->targets[i].bytes;
            }
            ++*target_count;
        }
    }
}

void *wl_nv2a_gx_spare_alloc(WlNv2aGx *gx, size_t bytes) {
    return gx->cfg.targets_on_heap ? NULL : wl_nv2a_texcache_spare_alloc(&gx->textures, bytes);
}

bool wl_nv2a_gx_spare_free(WlNv2aGx *gx, void *memory) {
    return wl_nv2a_texcache_spare_free(&gx->textures, memory);
}

void wl_nv2a_gx_attach(WlNv2aGx *gx, WlNv2a *dev) {
    gx->dev = dev;
    wl_nv2a_kinds_attach(dev, &gx->stats); // (its draws by kind: nv2a_fallback.h)
}

void wl_nv2a_gx_stats(const WlNv2aGx *gx, WlNv2aGxStats *out) {
    *out = gx->stats;
}

const char *wl_nv2a_gx_approx_name(unsigned why) {
    static const char *const names[WL_NV2A_GX_APPROX_WHYS - WL_NV2A_GX_APPROX_BEYOND] = {
        "combiners beyond GX", "blending by min or max", "a subtraction GX's is not", "a constant blend factor",
        "a blend factor GX has not", "alpha kill without a floor", "alpha kill without a stage"};

    if (why < WL_XBOX_PSH_APPROX_COUNT) {
        return wl_xbox_psh_approx_name(why);
    }
    return why < WL_NV2A_GX_APPROX_WHYS ? names[why - WL_NV2A_GX_APPROX_BEYOND] : "?";
}

unsigned wl_nv2a_gx_approx_top(const WlNv2aGxStats *stats, unsigned count, char *out, unsigned size) {
    uint32_t taken[(WL_NV2A_GX_APPROX_WHYS + 31) / 32] = {0};
    unsigned length = 0, n, why;
    int written;

    if (size == 0) {
        return 0;
    }
    out[0] = '\0';
    for (n = 0; n < count; n++) {
        unsigned best = WL_NV2A_GX_APPROX_WHYS;

        for (why = 0; why < WL_NV2A_GX_APPROX_WHYS; why++) {
            if (!(taken[why / 32] & (1u << (why % 32))) && stats->approx_why[why] != 0 &&
                (best == WL_NV2A_GX_APPROX_WHYS || stats->approx_why[why] > stats->approx_why[best])) {
                best = why;
            }
        }
        if (best == WL_NV2A_GX_APPROX_WHYS) {
            break;
        }
        taken[best / 32] |= 1u << (best % 32);
        written = snprintf(out + length, size - length, "%s%u %s", n ? ", " : "", (unsigned)stats->approx_why[best],
                           wl_nv2a_gx_approx_name(best));
        if (written < 0 || (unsigned)written >= size - length) {
            length = size - 1;
            break;
        }
        length += (unsigned)written;
    }
    if (length == 0) {
        written = snprintf(out, size, "none");
        length = written < 0 ? 0 : (unsigned)written >= size ? size - 1 : (unsigned)written;
    }
    return length;
}

void wl_nv2a_gx_psh_counts(const WlNv2aGx *gx, WlXboxPshCacheCounts *out) {
    wl_xbox_psh_cache_counts(&gx->psh, out);
}

const WlNv2aTexCache *wl_nv2a_gx_textures(const WlNv2aGx *gx) {
    return &gx->textures;
}

const WlNv2aVCache *wl_nv2a_gx_vertex_cache(const WlNv2aGx *gx) {
    return &gx->vertices;
}

unsigned wl_nv2a_gx_last_xf(const WlNv2aGx *gx) {
    return gx->xf_why;
}

bool wl_nv2a_gx_last_depth_check(const WlNv2aGx *gx, WlNv2aGxDepthCheck *out) {
    if (out != NULL) {
        *out = gx->depth_check;
    }
    return gx->depth_check.checked != 0;
}

const WlNv2aClipCounts *wl_nv2a_gx_clip_counts(const WlNv2aGx *gx) {
    return wl_nv2a_clip_counts(&gx->clip);
}

bool wl_nv2a_gx_last_projection(const WlNv2aGx *gx, float *a, float *b, bool *shared) {
    if (a != NULL) {
        *a = gx->projection.a;
    }
    if (b != NULL) {
        *b = gx->projection.b;
    }
    if (shared != NULL) {
        *shared = gx->last_shared;
    }
    return gx->projection.perspective;
}

const WlXboxPshProgram *wl_nv2a_gx_last_program(const WlNv2aGx *gx, bool *used) {
    if (used != NULL) {
        *used = gx->last_used;
    }
    return gx->last_program;
}

// ---- the GX state ledger (wl/platform/gx_ledger.h) ------------------------------------------------------
// The switch "gxstate" (WL_XB_GXSTATE on the host): every helper of the backend's (a clear's quad, the depth kept
// and written back, the lift, a target's park, resolve and put-back, the frame's start and end, the cull test)
// bracketed, and each of the backend's primitives checked for state a helper left changed (a leak); the first
// cases logged at once, the counts every GXSTATE_EVERY frames while they move.
enum { GXSTATE_EVERY = 300 };

#define LEDGER(who)                                                                                                \
    do {                                                                                                           \
        if (wl_gx_ledger_active) {                                                                                 \
            wl_gx_ledger_helper_begin(who);                                                                        \
        }                                                                                                          \
    } while (0)
#define LEDGER_END()                                                                                               \
    do {                                                                                                           \
        if (wl_gx_ledger_active) {                                                                                 \
            wl_gx_ledger_helper_end();                                                                             \
        }                                                                                                          \
    } while (0)

static void gxstate_on(bool on) {
    if (on && wl_gx_ledger_active) {
        return;
    }
    if (on && wl_gx_ledger_enable(true)) {
        memset(&g_gxstate, 0, sizeof g_gxstate);
        WL_LOG_I(TAG, "gxstate: every helper's GX state checked against the next draw's (a diagnostic)");
    } else if (!on) {
        (void)wl_gx_ledger_enable(false);
    }
}

// a frame ended: the ledger told, and its counts logged every GXSTATE_EVERY frames while they move
static void ledger_frame(const WlNv2aGx *gx) {
    WlGxLedgerStats st;
    char line[640];

    if (!wl_gx_ledger_active) {
        return;
    }
    wl_gx_ledger_frame(gx->frame);
    if (++g_gxstate.frames % GXSTATE_EVERY != 0) {
        return;
    }
    wl_gx_ledger_stats(&st);
    if (st.leaks == g_gxstate.logged_leaks && st.inherited_varying == g_gxstate.logged_varying &&
        st.unknown_before == g_gxstate.logged_unknown && g_gxstate.frames != GXSTATE_EVERY) {
        return;
    }
    g_gxstate.logged_leaks = st.leaks;
    g_gxstate.logged_varying = st.inherited_varying;
    g_gxstate.logged_unknown = st.unknown_before;
    (void)wl_gx_ledger_summary(line, sizeof line);
    WL_LOG_I(TAG, "gxstate: %u frames: %s", (unsigned)g_gxstate.frames, line);
}

// ---- the frame ----------------------------------------------------------------------------------

// what wl/platform's quads and the frame's start leave: everything set again before the next draw
static void device_state(WlNv2aGx *gx) {
    wl_gx_direct_begin();
    gx->state_valid = false;
    gx->projection_loaded = false;
    gx->xf_position = false;
    gx->xf_texgens = 0;
    gx->xf_probe_key.valid = gx->fit_probe_key.valid = gx->tg_probe_key.valid = false;
    gx->fit_memo.valid = false;
}

// whether the program's outputs kept under `key` are those it gives now for `live` (and, false, the key
// set for the outputs about to be made)
static bool probes_kept(WlNv2aGx *gx, struct ProbeKey *key, const WlNv2aKelvin *k, unsigned live) {
    const WlXboxVshProgram *program = gx->pipeline.program;

    if (key->valid && key->k == k && key->program == program && key->serial == program->serial &&
        key->constants == k->constants_generation && key->live == live &&
        key->point_size == gx->pipeline.point_size) {
        gx->stats.probes_kept++;
        return true;
    }
    key->k = k;
    key->program = program;
    key->serial = program->serial;
    key->constants = k->constants_generation;
    key->live = live;
    key->point_size = gx->pipeline.point_size;
    key->valid = g_draw_cuts;
    return false;
}

static void cull_measure(WlNv2aGx *gx, uint32_t clear_rgba);

static void texture_cache_invalidate(WlNv2aGx *gx);

static void frame_begin(WlNv2aGx *gx, uint32_t clear_rgba) {
    if (gx->frame_open) {
        return;
    }
    LEDGER(WL_GX_LEDGER_FRAME_BEGIN);
    wl_gx_begin_frame(clear_rgba);
    LEDGER_END();
    gx->frame_open = true;
    if (switched_on3(SWITCH3_TMEM_INV_OLD)) {
        // (once a frame whatever was written: a stale line of GX's texture cache lives a frame at most)
        texture_cache_invalidate(gx);
        gx->stats.tex_invalidates_frame++;
    }
    gx->back_drawn = false;
    gx->owner = NULL;
    device_state(gx);
    if (!gx->cull_measured) {
        gx->cull_measured = true;
        cull_measure(gx, clear_rgba);
    }
}

// a target's image made (resolved): the write watch armed over its guest memory
static void target_image_made(WlNv2aGx *gx, RenderTarget *r) {
    const WlNv2aTexCacheConfig *c = &gx->textures.cfg;

    r->resolved = true;
    // (its memory has been copied into: the processor's cache holds none of it, the copies leave it alone)
    r->target.resident = true;
    r->stamp = c->watch != NULL && r->guest_bytes != 0 ? c->watch(c->user, r->phys, r->guest_bytes)
                                                        : 0u;
}

static void target_resolved(WlNv2aGx *gx, const WlGxTarget *resolved) {
    unsigned i;

    if (resolved == NULL) {
        return;
    }
    for (i = 0; i < TARGETS; i++) {
        if (&gx->targets[i] == (const RenderTarget *)resolved->id) {
            target_image_made(gx, &gx->targets[i]);
        }
    }
    gx->texture_memory_changed = true;
}

// GX's depth changed since the occlusion queries' last sync (a draw that writes depth, a put-back, a lift): the next
// query syncs again before it reads the EFB (query_count). With querysureold only a clear, a frame's end or a flip did,
// and a query after a depth write read the EFB while GX drew
static void query_unsync(WlNv2aGx *gx) {
    if (wl_nv2a_fix_on(WL_NV2A_FIX_QUERY_SURE)) {
        gx->query_synced = false;
    }
}

static void use_back_buffer(WlNv2aGx *gx) {
    if (gx->owner != NULL) {
        query_unsync(gx); // (the back buffer's colour and depth put back by a quad)
        LEDGER(WL_GX_LEDGER_TARGET);
        target_resolved(gx, wl_gx_target_use(NULL));
        LEDGER_END();
        gx->owner = NULL;
        device_state(gx);
    }
}

static void frame_keep(WlNv2aGx *gx);

// the render targets not used for TARGET_IDLE_FRAMES give their images back (the GPU has finished
// with them: they were last drawn or read frames ago)
static void targets_idle(WlNv2aGx *gx) {
    unsigned i;

    for (i = 0; i < TARGETS; i++) {
        RenderTarget *r = &gx->targets[i];

        if (r->memory != NULL && r != gx->owner && gx->frame - r->used_frame > TARGET_IDLE_FRAMES) {
            if (gpu_reads(gx, r->used_frame)) {
                // (the GPU's fence: it has not retired the frame that last drew or read it)
                fence_count(&gx->fence.target_held);
                continue;
            }
            target_release(gx, r->memory);
            memset(r, 0, sizeof *r);
        }
    }
}

// While the processor waits for the GPU at the frame's end: a texture the frame budget put off made
// (wl_nv2a_texcache_work), so that the next frame finds it.
static bool textures_work(void *user) {
    WlNv2aGx *gx = user;
    bool made, more = wl_nv2a_texcache_work(&gx->textures, gx->dev, &made);

    if (made) {
        gx->texture_memory_changed = true;
    }
    return more;
}

// the frame's time, from the last present to this one
static void seen_report(WlNv2aGx *gx);

static void frame_time(WlNv2aGx *gx) {
    static const uint32_t bounds[5] = {34000u, 67000u, 100000u, 150000u, 250000u};
    uint64_t now = wl_platform_time_us();
    uint32_t us;
    unsigned i;

    if (gx->presented_us != 0) {
        us = (uint32_t)(now - gx->presented_us);
        for (i = 0; i < 5 && us >= bounds[i]; i++) {
        }
        gx->stats.frames_by_time[i]++;
        if (us > gx->stats.frame_us_worst) {
            gx->stats.frame_us_worst = us;
        }
    }
    gx->presented_us = now;
}

// The memory kept for the GPU (stats.fence_kept) by where, a status line at most once a second while it grows:
// nothing logged in a run whose waits all passed (a frame's compares alone)
static void fence_report(WlNv2aGx *gx) {
    const WlNv2aVCacheStats *v = &gx->vertices.stats;
    uint64_t now;

    // (the vertex arrays' from the cache's own counts: its waits that timed out, its pending arrays held)
    gx->stats.fence_kept = v->wait_timeouts + v->fence_held + gx->fence.ring_skipped + gx->fence.standin_hidden + gx->fence.target_refused +
                           gx->fence.target_held + wl_gx_target_fence_kept();
    if (gx->stats.fence_kept == gx->fence.logged) {
        return;
    }
    now = wl_platform_time_us();
    if (gx->fence.logged_us != 0 && now - gx->fence.logged_us < 1000000u) {
        return;
    }
    gx->fence.logged = gx->stats.fence_kept;
    gx->fence.logged_us = now;
    WL_LOG_W(TAG,
             "status: GX fence: %u %s for the GPU after a timed-out wait (%s): vertex arrays %u waits timed out, %u "
             "pending held, %u looks found a frame unretired; made ring %u draws skipped; stand-ins %u draws hidden; targets %u not "
             "made, %u held; parks %u",
             (unsigned)gx->stats.fence_kept, fence_old() ? "reused regardless" : "kept",
             fence_old() ? "fenceold" : "fence", (unsigned)v->wait_timeouts, (unsigned)v->fence_held,
             (unsigned)v->fence_reads, (unsigned)gx->fence.ring_skipped, (unsigned)gx->fence.standin_hidden,
             (unsigned)gx->fence.target_refused, (unsigned)gx->fence.target_held,
             (unsigned)wl_gx_target_fence_kept());
}

void wl_nv2a_gx_present(WlNv2aGx *gx) {
    if (!gx->frame_open) {
        return;
    }
    LEDGER(WL_GX_LEDGER_PRESENT);
    use_back_buffer(gx);
    frame_keep(gx);
    wl_gx_invalidate_shadow();
    if (gx->textures.deferred_count != 0) {
        wl_gx_set_wait_work(textures_work, gx);
    }
    wl_gx_end_frame();
    wl_gx_set_wait_work(NULL, NULL);
    LEDGER_END();
    ledger_frame(gx);
    frame_time(gx);
    seen_report(gx);
    texinval_report(false);
    tlut_report();
    gx->frame_open = false;
    gx->back_drawn = false;
    gx->made.timed_out = false;
    gx->frame++;
    gx->stats.frames++;
    {
        // (a frame ended elsewhere puts gx's frames later on the fence's count: asked about later frames)
        uint32_t offset = wl_gx_frame_index() - gx->frame;

        gx->gpu_offset = (int32_t)(offset - gx->gpu_offset) > 0 ? offset : gx->gpu_offset;
    }
    WL_TEX_TRACE(wl_tex_trace_frame_end()); // (tex_trace.h: a dump asked for, or one every 10 s)
    WL_NV2A_FPTRACE(wl_nv2a_fptrace_frame_end()); // (nv2a_fptrace.h: the FP self-test's frame hook)
    if (wl_nv2a_drawwatch_on) {
        wl_nv2a_drawwatch_frame(); // (the frame before compared with those either side: nv2a_drawwatch.h)
    }
    wl_nv2a_kinds_frame(gx->frame - 1u, wl_gx_frame_index() - 1u, gx->dev != NULL && wl_nv2a_capture_active(gx->dev));
    if (wl_nv2a_flight_on) {
        // (the flight recorder's frame, and a dump asked for begun: nv2a_flight.h)
        const WlNv2aTexCacheStats *ts = &gx->textures.stats;
        WlNv2aFlightFrameIn fl = {gx->frame - 1u, wl_gx_frame_index(), gx->stats.draws, gx->stats.approximations,
                                  gx->stats.standin_hidden, ts->converted + ts->reconverted, ts->evicted, ts->failed,
                                  ts->deferred};

        wl_nv2a_flight_frame(&fl);
    }
    targets_idle(gx);
    // (the GPU has drawn the frame: the textures evicted during it can go)
    wl_nv2a_texcache_frame_done(&gx->textures);
    wl_nv2a_vcache_frame_done(&gx->vertices);
    fence_report(gx);
    wl_gx_direct_flush_after();
}

static bool is_display(const WlNv2aGx *gx, uint32_t phys) {
    unsigned i;

    for (i = 0; i < 4; i++) {
        if (gx->displays[i] == phys && phys != 0) {
            return true;
        }
    }
    return false;
}

// a surface the back buffer holds: one the display was flipped to, or one the size of the screen
// (not a multisampled one: a title resolves that into the surface it shows, reading it as a
// texture, so it is a render target; nor one at the back buffer's depth buffer, whose memory a
// title borrows for a picture of the screen's size between two passes of its own)
static bool surface_is_screen(const WlNv2aGx *gx, const WlNv2aSurface *s) {
    uint32_t w = s->clip_width / s->samples_x, h = s->clip_height / s->samples_y;

    if (s->color_format == 0 || is_display(gx, s->color_phys)) {
        return true;
    }
    if (s->color_phys != 0 && s->color_phys == gx->back_zeta) {
        return false;
    }
    return !s->swizzled && s->samples_x == 1 && s->samples_y == 1 && w * 4u >= gx->cfg.width * 3u &&
           h * 4u >= gx->cfg.height * 3u;
}

// the target of a surface at `phys` of `w` x `h` in `format` (a WlGxTexFormat): the one there, or
// the least recently used slot made it (NULL without memory, or when that slot owns the EFB); its
// image `image_w` wide (RenderTarget.image_w: `w` but for a kept frame drawn narrow)
static RenderTarget *slot_for_image(WlNv2aGx *gx, uint32_t phys, uint32_t w, uint32_t h, uint32_t image_w,
                                    uint8_t format) {
    RenderTarget *slot = NULL;
    unsigned i;

    for (i = 0; i < TARGETS; i++) {
        RenderTarget *t = &gx->targets[i];

        if (t->memory != NULL && t->phys == phys && t->width == w && t->height == h && t->format == format &&
            t->image_w == image_w) {
            t->used_frame = gx->frame;
            return t;
        }
        if (slot == NULL || t->memory == NULL || (slot->memory != NULL && t->used_frame < slot->used_frame)) {
            slot = t;
        }
    }
    if (slot == gx->owner) {
        return NULL;
    }
    if (slot->memory != NULL) {
        if (gpu_reads(gx, slot->used_frame) && !gpu_done(&gx->fence.target_refused)) {
            // (GX may still copy into it or read it, and the wait for it timed out: the slot kept as it is,
            // no target made, for its memory may be another image's at once: GX.pdf 13.6 p145)
            return NULL;
        }
        target_release(gx, slot->memory);
    }
    memset(slot, 0, sizeof *slot);
    slot->bytes = wl_gx_tex_bytes((WlGxTexFormat)format, image_w, h);
    slot->memory = target_alloc(gx, slot->bytes);
    if (slot->memory == NULL) {
        return NULL;
    }
    slot->phys = phys;
    slot->width = w;
    slot->height = h;
    slot->image_w = image_w;
    slot->format = format;
    slot->used_frame = gx->frame;
    slot->target.id = slot;
    slot->target.memory = slot->memory;
    slot->target.width = (uint16_t)image_w;
    slot->target.height = (uint16_t)h;
    slot->target.format = format;
    slot->target.user = phys;
    return slot;
}

static RenderTarget *slot_for(WlNv2aGx *gx, uint32_t phys, uint32_t w, uint32_t h, uint8_t format) {
    return slot_for_image(gx, phys, w, h, w, format);
}

static RenderTarget *target_for(WlNv2aGx *gx, const WlNv2aSurface *s) {
    uint32_t w = s->clip_width / s->samples_x, h = s->clip_height / s->samples_y;
    uint8_t format = s->color_bytes == 2 ? (uint8_t)WL_GX_TEX_RGB565 : (uint8_t)WL_GX_TEX_RGBA8;
    RenderTarget *t;

    if (s->swizzled) {
        w = 1u << s->log2_width;
        h = 1u << s->log2_height;
    }
    w = (w + 3u) & ~3u;
    h = (h + 3u) & ~3u;
    if (w == 0 || h == 0 || w > 1024u || h > 1024u) {
        return NULL;
    }
    t = slot_for(gx, s->color_phys, w, h, format);
    if (t != NULL) {
        // (its rows in guest memory: a swizzled surface's texels, a linear one's pitch)
        t->guest_bytes = s->swizzled ? (1u << s->log2_width) * (1u << s->log2_height) * s->color_bytes
                                     : s->color_pitch * s->clip_height;
    }
    return t;
}

// The finished back buffer copied into a target at its address, for a title that samples a picture
// it showed (a sun glare that reads the last frame's alpha, where it drew the sun's visibility: Halo's):
// on the NV2A that surface's pixels are in memory, on GX only in the EFB until the display copy.
static void frame_keep(WlNv2aGx *gx) {
    uint32_t w = gx->cfg.width & ~3u, h = gx->cfg.height & ~3u;
    // (the picture's columns alone when it is drawn narrow: a quarter fewer bytes, the texture's
    // coordinates fractions of its width as ever)
    uint32_t x = gx->narrow ? gx->narrow_x : 0u, image_w = gx->narrow ? gx->narrow_w : w;
    RenderTarget *t;
    unsigned i;

    if (!gx->keep_frames || !gx->back_drawn || gx->back_phys == 0 || gx->owner != NULL) {
        return;
    }
    // (one kept frame, the last shown, at the address of the buffer that held it: a title reads the
    // picture before the one it draws, and with two buffers that is the other one's; one per buffer
    // would be a second megabyte that only a read of an older picture uses)
    for (t = NULL, i = 0; i < TARGETS && t == NULL; i++) {
        if (gx->targets[i].kept && gx->targets[i].memory != NULL && gx->targets[i].width == w &&
            gx->targets[i].height == h && gx->targets[i].image_w == image_w && &gx->targets[i] != gx->owner) {
            t = &gx->targets[i];
        }
    }
    if (t != NULL) {
        t->phys = gx->back_phys;
        t->target.user = gx->back_phys;
        t->used_frame = gx->frame;
    } else {
        t = slot_for_image(gx, gx->back_phys, w, h, image_w, (uint8_t)WL_GX_TEX_RGBA8);
        if (t == NULL) {
            wl_nv2a_fb(WL_NV2A_FB_GX_KEEP_NO_SLOT);
            return;
        }
        t->kept = true;
    }
    if (t->target.resident) {
        wl_gx_copy_efb_texture_again((int)x, 0, (int)image_w, (int)h, t->memory, WL_GX_TEX_RGBA8, false);
    } else {
        wl_gx_copy_efb_texture((int)x, 0, (int)image_w, (int)h, t->memory, WL_GX_TEX_RGBA8, false);
    }
    t->guest_bytes = w * h * 4u;
    WL_TEX_TRACE(wl_tex_trace_copy(WL_TEX_TRACE_COPY_KEPT, t->memory, x, image_w, h, WL_GX_TEX_RGBA8, image_w * h * 4u));
    target_image_made(gx, t);
    gx->stats.frames_kept++;
    gx->texture_memory_changed = true;
}

static bool is_display(const WlNv2aGx *gx, uint32_t phys);

// whether a target is one of those that read the picture being drawn (gx->readers: its size and format)
static bool target_reads_picture(const WlNv2aGx *gx, const RenderTarget *t) {
    unsigned i;

    for (i = 0; i < gx->reader_count; i++) {
        if (gx->readers[i].w == t->width && gx->readers[i].h == t->height && gx->readers[i].format == t->format) {
            return true;
        }
    }
    return false;
}

// the EFB's column of the back buffer's column `x` (0 to cfg.width) of a picture drawn narrow
static uint32_t back_column(const WlNv2aGx *gx, uint32_t x) {
    return gx->narrow_x + (uint32_t)(((uint64_t)x * gx->narrow_w + gx->cfg.width / 2u) / gx->cfg.width);
}

// The viewport over `vw` by `vh` pixels of the EFB's owner and the scissor [x0, x1) by [y0, y1) of
// them: on the back buffer of a picture drawn narrow, within its columns
static void view_set(WlNv2aGx *gx, float vw, float vh, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    gx->view_set_w = vw;
    gx->view_set_h = vh;
    gx->view_set_box[0] = x0;
    gx->view_set_box[1] = y0;
    gx->view_set_box[2] = x1;
    gx->view_set_box[3] = y1;
    if (gx->narrow && gx->owner == NULL) {
        wl_gx_direct_viewport((float)gx->narrow_x, 0.0f, vw * (float)gx->narrow_w / (float)gx->cfg.width, vh);
        x0 = back_column(gx, x0);
        x1 = back_column(gx, x1);
    } else {
        wl_gx_direct_viewport(0.0f, 0.0f, vw, vh);
    }
    wl_gx_direct_scissor(x0, y0, x1 - x0, y1 - y0);
}

// The draw's viewport and scissor (view_set's, from surface_prepare) given again, after a quad of the backend's own
// drawn between surface_prepare and the draw through other ones (stencil_lift: the whole EFB)
static void view_again(WlNv2aGx *gx) {
    view_set(gx, gx->view_set_w, gx->view_set_h, gx->view_set_box[0], gx->view_set_box[1], gx->view_set_box[2],
             gx->view_set_box[3]);
}

// A clear quad of the EFB's owner (wl_gx_target_clear), the rectangle [x0, x1) by [y0, y1) of it:
// within the picture's columns on the back buffer of one drawn narrow
static void clear_rect(const WlNv2aGx *gx, bool colour, bool depth, uint32_t rgba, float z, uint32_t x0, uint32_t y0,
                       uint32_t x1, uint32_t y1) {
    if (gx->narrow && gx->owner == NULL) {
        x0 = back_column(gx, x0);
        x1 = back_column(gx, x1);
    }
    LEDGER(WL_GX_LEDGER_CLEAR);
    wl_gx_target_clear(colour, depth, rgba, z, (int)x0, (int)y0, (int)(x1 - x0), (int)(y1 - y0));
    LEDGER_END();
}

// The EFB for the surface the next draw or clear is into: the frame begun, the back buffer or a
// render target its owner, the viewport and scissor. false when the surface cannot be drawn.
// whether a draw's stages sample the picture being drawn (a texture at the back buffer's address: a blur
// of the picture into a target, as Halo's)
static bool draw_reads_picture(const WlNv2aGx *gx, const WlNv2aKelvin *k) {
    unsigned stage;

    if (k == NULL || !gx->frame_open || !gx->back_drawn || gx->back_phys == 0) {
        return false;
    }
    for (stage = 0; stage < WL_NV2A_TEXTURES; stage++) {
        WlNv2aTexture t;

        if (wl_nv2a_stage_program(k, stage) != WL_NV2A_STAGE_NONE && wl_nv2a_texture(k, stage, &t) &&
            t.phys == gx->back_phys) {
            return true;
        }
    }
    return false;
}

// a target of `t`'s size and format known to read the picture being drawn (gx->readers): the back buffer parked
// whole for it from now on
static void reader_add(WlNv2aGx *gx, const RenderTarget *t, uint32_t parked_w, uint32_t parked_h) {
    if (target_reads_picture(gx, t) || gx->reader_count >= sizeof gx->readers / sizeof gx->readers[0]) {
        wl_nv2a_fb_n(WL_NV2A_FB_GX_READERS_FULL, !target_reads_picture(gx, t));
        return;
    }
    gx->readers[gx->reader_count].w = t->width;
    gx->readers[gx->reader_count].h = t->height;
    gx->readers[gx->reader_count].format = t->format;
    gx->reader_count++;
    gx->park_whole = true;
    wl_gx_target_set_park_whole(true);
    WL_LOG_I(TAG, "the picture being drawn (%08x) is read while a target of %ux%u has the EFB (%ux%u of it parked): "
                  "the back buffer parked whole for targets of that size from now on",
             (unsigned)gx->back_phys, (unsigned)t->width, (unsigned)t->height, (unsigned)parked_w, (unsigned)parked_h);
}

// A target that took the EFB with clears (no draw: not known then to read the picture) whose first draw
// reads it: one of the readers from now on, and the EFB taken again at once, so that the picture is
// parked whole for this draw (target_texture) and not only from the next park on: the target resolved,
// the back buffer put back, then parked whole as the target takes the EFB again, and its clears made
// again. The switch "noparkretake" leaves the picture unread by that draw.
static void target_retake(WlNv2aGx *gx, RenderTarget *t) {
    unsigned n;

    reader_add(gx, t, 0, 0);
    use_back_buffer(gx);
    LEDGER(WL_GX_LEDGER_TARGET);
    target_resolved(gx, wl_gx_target_use(&t->target));
    LEDGER_END();
    gx->owner = t;
    gx->view_w = t->width < gx->cfg.width ? t->width : gx->cfg.width;
    gx->view_h = t->height < gx->cfg.height ? t->height : gx->cfg.height;
    for (n = 0; n < gx->owner_clear_count; n++) {
        clear_rect(gx, gx->owner_clears[n].colour, gx->owner_clears[n].depth, gx->owner_clears[n].rgba,
                   gx->owner_clears[n].z, gx->owner_clears[n].x0, gx->owner_clears[n].y0, gx->owner_clears[n].x1,
                   gx->owner_clears[n].y1);
    }
    device_state(gx);
    gx->stats.picture_retakes++;
}

// `k`: the draw's state (NULL for a clear)
static bool surface_prepare(WlNv2aGx *gx, const WlNv2aSurface *s, const WlNv2aKelvin *k) {
    uint32_t sx = s->samples_x, sy = s->samples_y, x0, y0, x1, y1;

    if (surface_is_screen(gx, s)) {
        if (gx->frame_open && gx->back_drawn && gx->back_phys != s->color_phys && s->color_format != 0 &&
            gx->back_phys != 0) {
            // (another screen-sized surface: the one before is finished)
            wl_nv2a_gx_present(gx);
        }
        frame_begin(gx, 0x000000FFu);
        use_back_buffer(gx);
        if (s->color_format != 0) {
            gx->back_phys = s->color_phys;
        }
        if (s->zeta_format != 0 && s->zeta_phys != 0 && s->zeta_phys != s->color_phys) {
            gx->back_zeta = s->zeta_phys;
        }
        gx->back_drawn = true;
        wl_gx_target_drawn();
        gx->view_w = gx->cfg.width;
        gx->view_h = gx->cfg.height;
    } else {
        RenderTarget *t;

        frame_begin(gx, 0x000000FFu);
        t = target_for(gx, s);
        if (t == NULL) {
            gx->stats.target_skipped++;
            return false;
        }
        if (gx->owner != t) {
            // (a target whose first draw reads the picture: one of its readers from now on, and the picture
            // parked whole for it at once; with the switch parklate, from its read on: target_texture)
            if (switched_on(SWITCH_PARK_LATE) && !target_reads_picture(gx, t) && draw_reads_picture(gx, k)) {
                reader_add(gx, t, 0, 0);
            }
            if (gx->park_whole && switched_on(SWITCH_PARK_ALL)) {
                // (the back buffer parked whole for a target that reads it: target_texture)
                wl_gx_target_set_park_whole(target_reads_picture(gx, t));
            }
            LEDGER(WL_GX_LEDGER_TARGET);
            target_resolved(gx, wl_gx_target_use(&t->target));
            LEDGER_END();
            gx->owner = t;
            device_state(gx);
            gx->owner_clears_only = true;
            gx->owner_clear_count = 0;
        } else if (k != NULL && gx->owner_clears_only && switched_on(SWITCH_PARK_LATE) &&
                   switched_on(SWITCH_NO_PARK_RETAKE) && !target_reads_picture(gx, t) && draw_reads_picture(gx, k)) {
            target_retake(gx, t);
        }
        if (k != NULL) {
            gx->owner_clears_only = false;
        }
        t->resolved = false;
        gx->stats.target_draws++;
        gx->view_w = t->width < gx->cfg.width ? t->width : gx->cfg.width;
        gx->view_h = t->height < gx->cfg.height ? t->height : gx->cfg.height;
        wl_nv2a_fb_n(WL_NV2A_FB_GX_TARGET_CROPPED, t->width > gx->cfg.width || t->height > gx->cfg.height);
    }
    x0 = s->clip_x / sx;
    y0 = s->clip_y / sy;
    x1 = (s->clip_x + s->clip_width) / sx;
    y1 = (s->clip_y + s->clip_height) / sy;
    x1 = x1 > gx->view_w || x1 == 0 ? gx->view_w : x1;
    y1 = y1 > gx->view_h || y1 == 0 ? gx->view_h : y1;
    if (x0 >= x1 || y0 >= y1) {
        wl_nv2a_fb(WL_NV2A_FB_GX_CLIP_EMPTY); // (the NV2A draws nothing there)
        x0 = y0 = 0;
        x1 = gx->view_w;
        y1 = gx->view_h;
    }
    view_set(gx, (float)gx->view_w, (float)gx->view_h, x0, y0, x1, y1);
    return true;
}

// ---- the raster state -----------------------------------------------------------------------------

static void alpha_compare_apply(const WlNv2aKelvin *k, bool kill);
static bool alpha_passes(WlGxCompare func, unsigned alpha, unsigned ref);

// why blending that is not exact (nv2a_raster.c's blend_of) is not: its equation, else a constant factor, else a
// factor GX has not
static uint8_t blend_why(const WlNv2aKelvin *k) {
    uint32_t equation = wl_nv2a_k(k, WL_NV2A_K_SET_BLEND_EQUATION);
    uint32_t factors[2] = {wl_nv2a_k(k, WL_NV2A_K_SET_BLEND_FUNC_SFACTOR), wl_nv2a_k(k, WL_NV2A_K_SET_BLEND_FUNC_DFACTOR)};
    unsigned side;

    if (equation == WL_NV2A_BLEND_EQ_MIN || equation == WL_NV2A_BLEND_EQ_MAX) {
        return WL_NV2A_GX_APPROX_BLEND_MINMAX;
    }
    if (equation != WL_NV2A_BLEND_EQ_ADD) {
        return WL_NV2A_GX_APPROX_BLEND_SUBTRACT;
    }
    for (side = 0; side < 2; side++) {
        if (factors[side] >= WL_NV2A_BLEND_CONSTANT_COLOR && factors[side] <= WL_NV2A_BLEND_ONE_MINUS_CONSTANT_ALPHA) {
            return WL_NV2A_GX_APPROX_BLEND_CONSTANT;
        }
    }
    return WL_NV2A_GX_APPROX_BLEND_COLOR;
}

// whether this draw's raster state was mapped exactly (blending's approximations counted)
static bool states_apply(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aSurface *s) {
    uint32_t mask = wl_nv2a_k(k, WL_NV2A_K_SET_COLOR_MASK);
    bool depth = s->zeta_format != 0, exact;
    bool depth_test = depth && wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_TEST_ENABLE) != 0;
    // (MAX's first pass writes no depth: its second meets the depths the first did, blend_max_draw)
    bool depth_writes = gx->max_pass != 1u;
    WlGxBlendMode mode;
    WlGxBlendFactor source, destination;
    WlGxCompare mode_z;

    exact = wl_nv2a_gx_blend(k, &mode, &source, &destination);
    if (gx->max_pass != 0) {
        // (MAX's pass: blend_max_draw)
        wl_nv2a_gx_blend_max_pass(gx->max_pass - 1u, &mode, &source, &destination);
        exact = true;
    }
    wl_gx_direct_blend(mode, source, destination);
    wl_gx_direct_color_update((mask & 0x00010101u) != 0, (mask & 0x01000000u) != 0);
    wl_nv2a_fb_n(WL_NV2A_FB_GX_COLOR_MASK_PART, (mask & 0x00010101u) != 0 && (mask & 0x00010101u) != 0x00010101u);
    // (no depth buffer: no depth test and no writes; no writes without the test, as the NV2A)
    if (depth_test && wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_MASK) != 0 && gx->owner != NULL) {
        LEDGER(WL_GX_LEDGER_TARGET);
        wl_gx_target_depth_write();
        LEDGER_END();
    }
    wl_gx_direct_zmode(depth_test, wl_nv2a_gx_compare(wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_FUNC)),
                       depth_test && wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_MASK) != 0 && depth_writes);
    // (the stencil's marked bit as a depth layer: projection_load's depth range, a draw without the depth test at one
    // depth; a mark of the second bit writes its depth, a step nearer: the draw's plan, stencil_plan_draw)
    gx->stencil_layer = depth && switched_on3(SWITCH3_STENCIL_OLD) ? (uint8_t)gx->stencil_plan.layer : 0xFFu;
    if (gx->stencil_layer != 0xFFu && wl_nv2a_stencil_zmode((WlNv2aStencilLayer)gx->stencil_layer, &mode_z)) {
        wl_gx_direct_zmode(true, mode_z, false);
    } else if (gx->stencil_layer != 0xFFu && gx->stencil_plan.second_mark) {
        wl_gx_direct_zmode(true, wl_nv2a_gx_compare(wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_FUNC)), depth_writes);
    }
    alpha_compare_apply(k, false);
    wl_gx_direct_cull(wl_nv2a_gx_cull(wl_nv2a_cull(k), gx->cull_positive));
    gx->states_why = exact ? (uint8_t)WL_XBOX_PSH_APPROX_NONE : blend_why(k);
    return exact;
}

// The alpha test (GX's alpha compare of the TEV's last alpha: RVL SDK GX.pdf 9.11 p103, man GXSetAlphaCompare),
// with an alpha kill's or without (kill: alpha_kill_apply's stages make a killed fragment's alpha 0, and a kept
// one's above 0 where the test passes 0)
static void alpha_compare_apply(const WlNv2aKelvin *k, bool kill) {
    bool alpha_test = wl_nv2a_k(k, WL_NV2A_K_SET_ALPHA_TEST_ENABLE) != 0;
    WlGxCompare func = wl_nv2a_gx_compare(wl_nv2a_k(k, WL_NV2A_K_SET_ALPHA_FUNC));
    uint8_t ref = (uint8_t)wl_nv2a_k(k, WL_NV2A_K_SET_ALPHA_REF);

    if (kill && (!alpha_test || alpha_passes(func, 0, ref))) {
        wl_nv2a_fb_n(WL_NV2A_FB_GX_KILL_TEST, alpha_test && func != WL_GX_ALWAYS); // (nv2a_fallback.h)
        // (GX's one compare (wl_gx_direct_alpha_compare) holds the kill alone: a test that passes 0 is
        // alpha_kill_apply's approximation)
        wl_gx_direct_alpha_compare(WL_GX_GREATER, 0);
    } else if (alpha_test) {
        wl_gx_direct_alpha_compare(func, ref);
    } else {
        wl_gx_direct_alpha_compare(WL_GX_ALWAYS, 0);
    }
    // (the depth test after texturing when the alpha test may discard, so a discarded texel writes
    // no depth: GX.pdf 9.11 p103, man GXSetZCompLoc)
    wl_gx_direct_zcompare_early(!alpha_test && !kill);
}

static bool alpha_passes(WlGxCompare func, unsigned alpha, unsigned ref) {
    switch (func) {
    case WL_GX_NEVER:
        return false;
    case WL_GX_LESS:
        return alpha < ref;
    case WL_GX_EQUAL:
        return alpha == ref;
    case WL_GX_LEQUAL:
        return alpha <= ref;
    case WL_GX_GREATER:
        return alpha > ref;
    case WL_GX_NEQUAL:
        return alpha != ref;
    case WL_GX_GEQUAL:
        return alpha >= ref;
    default:
        return true;
    }
}

// A texture stage's alpha kill (XDK 3911 help "Alphakill", D3DTSS_ALPHAKILL; TEXTURE_CONTROL0 bit 2,
// wl_nv2a_alpha_kill_stages): a fragment whose fetched (filtered) texel alpha in that stage is 0 is not drawn,
// whatever the alpha test. GX discards only by its alpha compare of the last TEV stage's alpha (GX.pdf 9.11
// p103), the alpha the blender reads too, so TEV stages are added after the program's (on a copy of it):
//   (where the alpha test passes 0, or there is none) alpha = APREV + (APREV == 0 ? 1/255 : 0): a kept
//   fragment's alpha above 0, one step (1/255) off where it was 0;
//   alpha = 0 + (TEXA > 0 ? APREV : 0), the stage's texel read again through a swap table whose alpha is
//   alpha (GX.pdf 9.5.1 p95: the A8 compare);
// and the alpha compare (alpha_compare_apply) GREATER 0, or the title's own where it fails 0 (exact: a killed
// fragment's 0 fails it). The colour passes through. The depth is compared after texturing. Called after
// tev_setup at every draw whose state changed (changed): GX holds the rest.
static void alpha_kill_apply(WlNv2aGx *gx, const WlNv2aKelvin *k, bool changed) {
    const WlXboxPshProgram *program = gx->last_used ? gx->last_program : NULL;
    unsigned stages = 0, stage;
    bool approximated = false;

    if (!changed) {
        if (gx->kill_stages != 0) {
            gx->stats.alpha_kill_draws++;
        }
        return;
    }
    if (program != NULL && switched_on3(SWITCH3_ALPHA_KILL_OLD)) {
        stages = wl_nv2a_alpha_kill_stages(k);
    }
    if (stages == 0) {
        if (gx->kill_stages != 0) {
            // (the program and the alpha test as they are without one)
            if (program != NULL) {
                wl_xbox_psh_apply(program);
            }
            alpha_compare_apply(k, false);
            gx->kill_stages = 0;
        }
        return;
    }
    {
        static WlTevProgram tev; // (the program's copy with the kill's stages: GX's thread alone draws)
        WlXboxPshTextures textures;
        bool alpha_test = wl_nv2a_k(k, WL_NV2A_K_SET_ALPHA_TEST_ENABLE) != 0;
        uint8_t why = WL_XBOX_PSH_APPROX_NONE;
        bool floor = !alpha_test || alpha_passes(wl_nv2a_gx_compare(wl_nv2a_k(k, WL_NV2A_K_SET_ALPHA_FUNC)), 0,
                                                 (uint8_t)wl_nv2a_k(k, WL_NV2A_K_SET_ALPHA_REF));
        unsigned killing = 0;

        tev = program->tev;
        wl_nv2a_psh_textures(k, gx->entries, &textures);
        if (floor && tev.stage_count < WL_TEV_MAX_STAGES) {
            // (a konst colour whose alpha is 1/255, or a free slot made one)
            int slot = -1, i;
            WlTevStage *add;

            for (i = 0; i < (int)WL_TEV_KONST_SLOTS && slot < 0; i++) {
                if (((tev.konst_mask | tev.konst_external) & (1u << i)) && (tev.konst[i] & 0xFFu) == 1u) {
                    slot = i;
                }
            }
            for (i = 0; i < (int)WL_TEV_KONST_SLOTS && slot < 0; i++) {
                if (!((tev.konst_mask | tev.konst_external) & (1u << i))) {
                    tev.konst[i] = 0x00000001u;
                    tev.konst_mask |= (uint8_t)(1u << i);
                    slot = i;
                }
            }
            if (slot >= 0) {
                add = wl_tev_add_stage(&tev);
                add->kasel = wl_tev_kasel((uint32_t)slot, WL_TEV_K_A);
                wl_tev_stage_alpha(add, WL_TEV_CA_APREV, WL_TEV_CA_ZERO, WL_TEV_CA_KONST, WL_TEV_CA_APREV,
                                   WL_TEV_COMP_A8_EQ, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
            } else {
                approximated = true;
                why = WL_NV2A_GX_APPROX_KILL_FLOOR;
            }
        } else if (floor) {
            approximated = true;
            why = WL_NV2A_GX_APPROX_KILL_FLOOR;
        }
        for (stage = 0; stage < WL_NV2A_TEXTURES; stage++) {
            unsigned map = stage, i, table;
            uint8_t texcoord = WL_TEV_NONE;
            WlTevStage *add;

            if (!(stages & (1u << stage))) {
                continue;
            }
            // (a texture read without its alpha (luminance: 1) is never 0; one not sampled is psh's 0, not a texel)
            if (!(textures.present & (1u << stage)) || textures.contents[stage] == WL_XBOX_PSH_TEXTURE_COLOR ||
                (textures.vertex_color & (1u << stage))) {
                continue;
            }
            map = (textures.separate_alpha & (1u << stage)) ? stage + 4u : stage;
            for (i = 0; i < program->tev.stage_count && texcoord == WL_TEV_NONE; i++) {
                if (program->tev.stages[i].texmap == map) {
                    texcoord = program->tev.stages[i].texcoord;
                }
            }
            for (table = 0; table < WL_TEV_SWAP_TABLES && tev.swap[table][3] != WL_TEV_SWAP_A; table++) {
            }
            if (texcoord == WL_TEV_NONE || table == WL_TEV_SWAP_TABLES || tev.stage_count >= WL_TEV_MAX_STAGES) {
                approximated = true;
                why = why != WL_XBOX_PSH_APPROX_NONE ? why : (uint8_t)WL_NV2A_GX_APPROX_KILL_STAGE;
                continue;
            }
            add = wl_tev_add_stage(&tev);
            wl_tev_stage_order(add, texcoord, (uint8_t)map, WL_TEV_NONE);
            add->tex_swap = (uint8_t)table;
            wl_tev_stage_alpha(add, WL_TEV_CA_TEXA, WL_TEV_CA_ZERO, WL_TEV_CA_APREV, WL_TEV_CA_ZERO,
                               WL_TEV_COMP_A8_GT, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
            killing |= 1u << stage;
        }
        if (killing == 0) {
            if (gx->kill_stages != 0) {
                wl_xbox_psh_apply(program);
                alpha_compare_apply(k, false);
                gx->kill_stages = 0;
            }
            gx->stats.alpha_kill_draws++;
            gx->stats.alpha_kill_approximated++;
            gx->tev_why = gx->tev_exact ? (uint8_t)(why != WL_XBOX_PSH_APPROX_NONE ? why : WL_NV2A_GX_APPROX_KILL_STAGE)
                                        : gx->tev_why;
            gx->tev_exact = false;
            return;
        }
        wl_tev_apply_unchecked_ex(&tev, WL_TEV_APPLY_CHANGES);
        alpha_compare_apply(k, true);
        gx->kill_stages = killing;
        gx->stats.alpha_kill_draws++;
        if (approximated) {
            gx->stats.alpha_kill_approximated++;
            gx->tev_why = gx->tev_exact ? why : gx->tev_why;
            gx->tev_exact = false;
        }
    }
}

// The GX mode that culls a triangle of positive area in the screen's coordinates (x right, y down,
// as the vertices are sent): a small one drawn with GX_CULL_FRONT and read back (OpenCE-Wii's
// cull_measure: GX's names for its windings are not the screen's).
static void cull_measure(WlNv2aGx *gx, uint32_t clear_rgba) {
    static const float corners[3][2] = {{0.0f, 0.0f}, {16.0f, 0.0f}, {0.0f, 16.0f}};
    WlGxDirectLayout layout = {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    WlTevProgram tev;
    float m[4][4];
    unsigned pass, v;
    uint32_t read;

    LEDGER(WL_GX_LEDGER_MEASURE);
    memset(m, 0, sizeof m);
    m[0][0] = 2.0f / (float)gx->cfg.width;
    m[0][3] = -1.0f;
    m[1][1] = -2.0f / (float)gx->cfg.height;
    m[1][3] = 1.0f;
    m[2][2] = 1.0f;
    m[3][3] = 1.0f;
    wl_gx_direct_projection((const float (*)[4])m, true);
    wl_gx_direct_viewport(0.0f, 0.0f, (float)gx->cfg.width, (float)gx->cfg.height);
    wl_gx_direct_scissor(0, 0, gx->cfg.width, gx->cfg.height);
    wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    wl_gx_direct_alpha_compare(WL_GX_ALWAYS, 0);
    wl_gx_direct_zmode(false, WL_GX_ALWAYS, false);
    wl_gx_direct_color_update(true, true);
    wl_tev_recipe(&tev, WL_GX_RECIPE_VERTEX_COLOR);
    wl_tev_apply_unchecked(&tev);
    wl_gx_direct_layout(&layout);
    // black, unculled; then white, with GX_CULL_FRONT
    for (pass = 0; pass < 2; pass++) {
        WlGxDirectVertex vertices[3];

        memset(vertices, 0, sizeof vertices);
        for (v = 0; v < 3; v++) {
            uint8_t value = pass ? 255 : 0;

            vertices[v].position[0] = corners[v][0];
            vertices[v].position[1] = corners[v][1];
            vertices[v].position[2] = -0.5f;
            vertices[v].color[0][0] = vertices[v].color[0][1] = vertices[v].color[0][2] = value;
            vertices[v].color[0][3] = 255;
        }
        wl_gx_direct_cull(pass ? WL_GX_CULL_FRONT : WL_GX_CULL_NONE);
        wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, vertices, 3);
    }
    wl_gx_direct_cull(WL_GX_CULL_NONE);
    read = wl_gx_peek_rgba(2, 2);
    // (the corner as the frame's clear left it)
    wl_gx_target_clear(true, true, clear_rgba, 1.0f, 0, 0, 16, 16);
    LEDGER_END();
    device_state(gx);
    // drawn: GX_CULL_FRONT keeps it, so GX_CULL_BACK culls it
    gx->cull_positive = (read >> 24) > 128u ? WL_GX_CULL_BACK : WL_GX_CULL_FRONT;
    WL_LOG_I(TAG, "GX_CULL_FRONT %s a triangle of positive area (read %08x): culled by %s",
             (read >> 24) > 128u ? "keeps" : "discards", (unsigned)read,
             gx->cull_positive == WL_GX_CULL_BACK ? "GX_CULL_BACK" : "GX_CULL_FRONT");
    gx->projection_loaded = false;
}

// A clear of some of the colour's channels (WL_NV2A_CLEAR_R..A in `flags`), the rectangle [x0, x1) by
// [y0, y1) of the EFB's owner: a quad of the clear's colour with GX's colour and alpha updates as the
// channels have them (wl_gx_target_clear writes all four). A title may clear the alpha alone before a
// fog pass writes the fog's amount there (Halo does); a clear of the colour as well left the picture black and
// the fog's colour over all of it. GX updates red, green and blue together: any of them, all three.
static void clear_channels(WlNv2aGx *gx, uint32_t flags, uint32_t rgba, uint32_t x0, uint32_t y0, uint32_t x1,
                           uint32_t y1) {
    const float corners[4][2] = {{(float)x0, (float)y0}, {(float)x1, (float)y0}, {(float)x0, (float)y1},
                                 {(float)x1, (float)y1}};
    static const uint8_t order[6] = {0, 1, 2, 2, 1, 3};
    WlGxDirectLayout layout = {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    WlGxDirectVertex vertices[6];
    WlTevProgram tev;
    float m[4][4];
    unsigned v;

    device_state(gx);
    LEDGER(WL_GX_LEDGER_CLEAR_CHANNELS);
    memset(m, 0, sizeof m);
    m[0][0] = 2.0f / (float)gx->cfg.width;
    m[0][3] = -1.0f;
    m[1][1] = -2.0f / (float)gx->cfg.height;
    m[1][3] = 1.0f;
    m[2][2] = 1.0f;
    m[3][3] = 1.0f;
    wl_gx_direct_projection((const float (*)[4])m, true);
    view_set(gx, (float)gx->cfg.width, (float)gx->cfg.height, 0, 0, gx->view_w, gx->view_h);
    wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    wl_gx_direct_alpha_compare(WL_GX_ALWAYS, 0);
    wl_gx_direct_zmode(false, WL_GX_ALWAYS, false);
    wl_gx_direct_cull(WL_GX_CULL_NONE);
    wl_gx_direct_color_update((flags & (WL_NV2A_CLEAR_R | WL_NV2A_CLEAR_G | WL_NV2A_CLEAR_B)) != 0,
                              (flags & WL_NV2A_CLEAR_A) != 0);
    wl_nv2a_fb_n(WL_NV2A_FB_GX_CLEAR_PART, (flags & (WL_NV2A_CLEAR_R | WL_NV2A_CLEAR_G | WL_NV2A_CLEAR_B)) != 0 &&
                                         (flags & (WL_NV2A_CLEAR_R | WL_NV2A_CLEAR_G | WL_NV2A_CLEAR_B)) !=
                                             (WL_NV2A_CLEAR_R | WL_NV2A_CLEAR_G | WL_NV2A_CLEAR_B));
    wl_tev_recipe(&tev, WL_GX_RECIPE_VERTEX_COLOR);
    wl_tev_apply_unchecked(&tev);
    wl_gx_direct_layout(&layout);
    memset(vertices, 0, sizeof vertices);
    for (v = 0; v < 6; v++) {
        vertices[v].position[0] = corners[order[v]][0];
        vertices[v].position[1] = corners[order[v]][1];
        vertices[v].position[2] = -0.5f;
        vertices[v].color[0][0] = (uint8_t)(rgba >> 24);
        vertices[v].color[0][1] = (uint8_t)(rgba >> 16);
        vertices[v].color[0][2] = (uint8_t)(rgba >> 8);
        vertices[v].color[0][3] = (uint8_t)rgba;
    }
    wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, vertices, 6);
    LEDGER_END();
    gx->stats.quad_clears++;
    device_state(gx);
}

// ---- textures -------------------------------------------------------------------------------------

static uint8_t gx_wrap(uint8_t wrap) {
    switch (wrap) {
    case WL_NV2A_WRAP_REPEAT:
        return WL_GX_WRAP_REPEAT;
    case WL_NV2A_WRAP_MIRROR:
        return WL_GX_WRAP_MIRROR;
    // (border too: GX has no border colour, and textures addressed so have edges at or near
    // theirs already in the titles seen, object shadows' targets cleared to it among them)
    default:
        return WL_GX_WRAP_CLAMP;
    }
}

static uint8_t gx_min_filter(uint8_t filter, bool mipmapped) {
    switch (filter) {
    case WL_NV2A_FILTER_NEAREST:
        return WL_GX_FILTER_NEAREST;
    case WL_NV2A_FILTER_NEAREST_MIP_NEAREST:
        return mipmapped ? (uint8_t)WL_GX_FILTER_NEAREST_MIP_NEAREST : (uint8_t)WL_GX_FILTER_NEAREST;
    case WL_NV2A_FILTER_LINEAR_MIP_NEAREST:
        return mipmapped ? (uint8_t)WL_GX_FILTER_LINEAR_MIP_NEAREST : (uint8_t)WL_GX_FILTER_LINEAR;
    case WL_NV2A_FILTER_NEAREST_MIP_LINEAR:
        return mipmapped ? (uint8_t)WL_GX_FILTER_NEAREST_MIP_LINEAR : (uint8_t)WL_GX_FILTER_NEAREST;
    case WL_NV2A_FILTER_LINEAR_MIP_LINEAR:
        return mipmapped ? (uint8_t)WL_GX_FILTER_LINEAR_MIP_LINEAR : (uint8_t)WL_GX_FILTER_LINEAR;
    default:
        wl_nv2a_fb(WL_NV2A_FB_GX_MIN_FILTER); // (a convolution's, or unknown)
        return WL_GX_FILTER_LINEAR;
    }
}

static bool power_of_two(uint32_t v) {
    return v != 0 && (v & (v - 1u)) == 0;
}

// What a texture read from a render target's image (in `format`, a WlGxTexFormat) holds: its alpha
// where the texture's format has one and the image kept it (the EFB's), else its colour alone (an
// X8R8G8B8 read gives 1 as its alpha on the NV2A, not what the EFB holds)
static uint8_t target_contents(const WlNv2aTexture *t, uint8_t format) {
    switch (t->color) {
    case WL_NV2A_TEX_SZ_A8R8G8B8:
    case WL_NV2A_TEX_LU_A8R8G8B8:
    case WL_NV2A_TEX_SZ_A8B8G8R8:
    case WL_NV2A_TEX_LU_A8B8G8R8:
    case WL_NV2A_TEX_SZ_B8G8R8A8:
    case WL_NV2A_TEX_LU_B8G8R8A8:
    case WL_NV2A_TEX_SZ_R8G8B8A8:
    case WL_NV2A_TEX_LU_R8G8B8A8:
    case WL_NV2A_TEX_SZ_A1R5G5B5:
    case WL_NV2A_TEX_LU_A1R5G5B5:
    case WL_NV2A_TEX_SZ_A4R4G4B4:
    case WL_NV2A_TEX_LU_A4R4G4B4:
        return format == WL_GX_TEX_RGBA8 ? (uint8_t)WL_XBOX_PSH_TEXTURE_ALL
                                         : (uint8_t)WL_XBOX_PSH_TEXTURE_COLOR;
    default:
        return WL_XBOX_PSH_TEXTURE_COLOR;
    }
}

// whether a texture reads a target's image as it is: texels of the image's size (4 bytes for its
// RGBA8, 2 for its RGB565), within its width and height
static bool target_fits(const RenderTarget *r, const WlNv2aTexture *t) {
    uint32_t bytes = r->format == WL_GX_TEX_RGB565 ? 2u : 4u;

    return t->texel_bytes == bytes && t->width <= r->width && t->height <= r->height;
}

// whether the guest stored to a target's memory since its image was made (the write watch's; with
// no watch, never): its image is then not the texture's (the memory holds a texture the processor
// filled), until the target is drawn again
static bool target_written(WlNv2aGx *gx, RenderTarget *r) {
    const WlNv2aTexCacheConfig *c = &gx->textures.cfg;

    if (r->stamp == 0 || c->written == NULL ||
        !c->written(c->user, r->phys, r->guest_bytes, r->stamp)) {
        return false;
    }
    r->resolved = false;
    r->stamp = 0;
    gx->stats.targets_written++;
    return true;
}

// whether a texture at `phys` is the picture being drawn, read while a target has the EFB: its
// colour comes from the back buffer's park (target_texture), never from a frame kept before
static bool reads_picture_drawn(const WlNv2aGx *gx, uint32_t phys) {
    return gx->owner != NULL && gx->frame_open && gx->back_drawn && phys == gx->back_phys && phys != 0;
}

// a picture the title showed, read as a texture (not the one being drawn, which parks serve):
// each finished back buffer kept as one from the next frame on
static void display_read(WlNv2aGx *gx, uint32_t phys) {
    if (!gx->keep_frames && is_display(gx, phys) && !reads_picture_drawn(gx, phys)) {
        gx->keep_frames = true;
        WL_LOG_I(TAG, "a displayed surface (%08x) is read as a texture: each frame is kept as one", (unsigned)phys);
    }
}

// a resolved render target at a texture's address, as an entry the stages read like any texture;
// or the back buffer of the frame being drawn, while a target has the EFB: its colour as it was
// parked, the picture so far (a blur reads it into a target of its size, and the next pass
// back), where a kept frame would be one shown before
static const WlNv2aTexEntry *target_texture(WlNv2aGx *gx, unsigned stage, const WlNv2aTexture *t) {
    unsigned i;

    if (reads_picture_drawn(gx, t->phys)) {
        uint32_t w = 0, h = 0;
        const void *parked = wl_gx_target_parked_colour(&w, &h);
        // (a picture drawn narrow is parked narrow, its columns alone: read as the whole picture, the
        // texture's coordinates being fractions of its width)
        uint32_t whole_w = gx->narrow ? gx->narrow_w : gx->cfg.width & ~3u;

        if (parked != NULL && w >= whole_w && h >= (gx->cfg.height & ~3u)) {
            WlNv2aTexEntry *e = &gx->target_entries[stage];

            memset(e, 0, sizeof *e);
            e->phys = t->phys;
            e->image = (void *)(uintptr_t)parked;
            e->layout.format = (WlGxcFormat)WL_GX_TEX_RGBA8;
            e->layout.width = w;
            e->layout.height = h;
            e->layout.levels = 1;
            e->layout.image_bytes = wl_gx_tex_bytes(WL_GX_TEX_RGBA8, w, h);
            e->layout.total_bytes = e->layout.image_bytes;
            e->contents = target_contents(t, WL_GX_TEX_RGBA8);
            e->linear = t->linear;
            e->width = (uint16_t)t->width;
            e->height = (uint16_t)t->height;
            e->serial = 0x80000000u | TARGETS;
            // (parked anew at each change of the EFB's owner: GX's texture cache may hold the
            // last park)
            gx->texture_memory_changed = true;
            return e;
        }
        if (gx->owner != NULL) {
            // (only the part a smaller target draws over was parked, the target not known to read it when it
            // took the EFB: from the next park for a target of its size on, all of it, else the texture is the
            // guest's memory, which holds no picture, and a megabyte; with the switch parkall, for every target)
            reader_add(gx, gx->owner, w, h);
        }
    }
    for (i = 0; i < TARGETS; i++) {
        RenderTarget *r = &gx->targets[i];

        if (r->memory != NULL && r->resolved && r->phys == t->phys && r != gx->owner &&
            target_fits(r, t) && !target_written(gx, r)) {
            WlNv2aTexEntry *e = &gx->target_entries[stage];

            r->used_frame = gx->frame; // (read: in use, targets_idle)
            gx->stats.kept_frame_reads += r->kept ? 1u : 0u;
            memset(e, 0, sizeof *e);
            e->phys = r->phys;
            e->image = r->memory;
            e->layout.format = (WlGxcFormat)r->format;
            e->layout.width = r->image_w; // (a kept frame drawn narrow: the picture's columns)
            e->layout.height = r->height;
            e->layout.levels = 1;
            e->layout.image_bytes = r->bytes;
            e->layout.total_bytes = r->bytes;
            e->contents = target_contents(t, r->format);
            e->linear = t->linear;
            e->width = (uint16_t)t->width;
            e->height = (uint16_t)t->height;
            e->serial = 0x80000000u | i;
            return e;
        }
        wl_nv2a_fb_n(WL_NV2A_FB_GX_TARGET_UNSERVED, r->memory != NULL && r->phys == t->phys);
    }
    return NULL;
}

// The texture object a description makes, in `obj`: the one made from the same description before
// kept (bit `known` of objects_known), else made again. false: it cannot be made.
static bool texture_object(WlNv2aGx *gx, WlGxTexObj *obj, WlGxTexDesc *made_from, unsigned known,
                           const WlGxTexDesc *desc) {
    if ((gx->objects_known & (1u << known)) != 0 && memcmp(made_from, desc, sizeof *desc) == 0) {
        gx->stats.texture_objects_kept++;
        return true;
    }
    gx->objects_known &= (uint8_t)~(1u << known);
    if (wl_gx_tex_init_ex(obj, desc) != WL_OK) {
        return false;
    }
    memcpy(made_from, desc, sizeof *desc); // (with its padding, which the compare reads)
    gx->objects_known |= (uint8_t)(1u << known);
    return true;
}

// The texture stages the pixel program reads: a stage whose register (t0..t3) a combiner stage in
// use or the final combiner takes as an input, and every stage before one whose texture shader
// program reads the stages before it (a dependent lookup, a dot product: modes 6 and up). Stage 0
// counts as read (the stand-in for combiners beyond GX is texture 0 times the colour).
// (an input word's four registers, a byte each with the register in its low nibble: the texture
// registers t0..t3 (8..11) among them, as bits 0..3)
static inline unsigned texture_registers(uint32_t word) {
    unsigned read = 0, shift;

    for (shift = 0; shift < 32; shift += 8) {
        unsigned r = (word >> shift) & 0xFu;

        read |= (r & 0xCu) == 8u ? 1u << (r & 3u) : 0u;
    }
    return read;
}

static unsigned stages_read(const WlNv2aKelvin *k) {
    unsigned read = 1u, count, stage;

    // (the combiners' input words alone, read where they are kept: wl_nv2a_psh_words' others unread)
    count = wl_nv2a_k(k, WL_NV2A_K_SET_COMBINER_CONTROL) & 0xFFu;
    if (count == 0 || count > 8) {
        count = 8;
    }
    for (stage = 0; stage < count; stage++) {
        read |= texture_registers(wl_nv2a_k(k, WL_NV2A_K_SET_COMBINER_COLOR_ICW + 4 * stage)) |
                texture_registers(wl_nv2a_k(k, WL_NV2A_K_SET_COMBINER_ALPHA_ICW + 4 * stage));
    }
    // (the final combiner's: E, F, G, and its A, B, C, D; EFG's low byte is no register)
    read |= texture_registers(wl_nv2a_k(k, WL_NV2A_K_SET_COMBINER_SPECULAR_FOG_CW0)) |
            texture_registers(wl_nv2a_k(k, WL_NV2A_K_SET_COMBINER_SPECULAR_FOG_CW1) & ~0xFFu);
    for (stage = 1; stage < WL_NV2A_TEXTURES; stage++) {
        if (wl_nv2a_stage_program(k, stage) >= WL_NV2A_STAGE_BUMPENVMAP) {
            read |= (1u << stage) - 1u;
        }
    }
    return read;
}

// whether a stage's texture is looked up: its program samples it (not pass-through, clip plane,
// DOT_ZW or dot product, which read none of their own), D3D bound one (CONTROL0's enable: D3D's
// SetTexture(stage, NULL) leaves the format and offset of the texture before) and the pixel
// program reads it (`read`, stages_read)
static bool stage_sampled(WlNv2aGx *gx, const WlNv2aKelvin *k, unsigned stage, const WlNv2aTexture *t,
                          unsigned read) {
    switch (wl_nv2a_stage_program(k, stage)) {
    case WL_NV2A_STAGE_PASS_THROUGH:
    case WL_NV2A_STAGE_CLIP_PLANE:
    case WL_NV2A_STAGE_DOT_ZW:
    case WL_NV2A_STAGE_DOT_PRODUCT:
        gx->stats.textures_unsampled++;
        return false;
    default:
        break;
    }
    if (!t->enabled) {
        gx->stats.textures_disabled++;
        return false;
    }
    if (!(read & (1u << stage))) {
        gx->stats.textures_unread++;
        return false;
    }
    return true;
}

// Whether a draw whose texture could not be made is left undrawn: one that blends onto what is
// drawn (the destination's factor one, one minus the source's colour or alpha, or the source's
// alpha: an effect, a decal, the HUD), where any one colour shows as a square (the HUD's meters,
// whose colour is their constants' and whose texture gives only the alpha, drew a solid bar), as
// a title that never draws without its texture would not have drawn it (Halo)
static bool standin_hides(const WlNv2aKelvin *k) {
    uint32_t destination = wl_nv2a_k(k, WL_NV2A_K_SET_BLEND_FUNC_DFACTOR);

    return wl_nv2a_k(k, WL_NV2A_K_SET_BLEND_ENABLE) != 0 &&
           (destination == WL_NV2A_BLEND_ONE || destination == WL_NV2A_BLEND_ONE_MINUS_SRC_COLOR ||
            destination == WL_NV2A_BLEND_SRC_ALPHA || destination == WL_NV2A_BLEND_ONE_MINUS_SRC_ALPHA);
}

// A stand-in's colour made neutral for whatever its texture holds (standin_bind): the average of
// a picture tints a whole model or wall when the texture is not one (a mask, a ramp, a lookup
// table, a normalization cube: a combiner reads its channels as weights or vectors; a red and
// yellow ramp stood in as yellow, Halo's environments yellow and its creatures in one
// colour), so its light alone is kept, as grey; a normal map's average (blue, its red and green
// about the middle) stands for its flat normal (0.5, 0.5, 1), and a signed map's (V16U16, the
// bump offsets) for its zero
static void standin_neutral(const WlNv2aTexture *t, uint8_t rgba[4]) {
    uint32_t light;

    if (t->signs != 0) {
        rgba[0] = rgba[1] = 0;
        rgba[2] = rgba[3] = 255;
        return;
    }
    if (rgba[0] >= 104u && rgba[0] <= 152u && rgba[1] >= 104u && rgba[1] <= 152u && rgba[2] >= 208u) {
        rgba[0] = rgba[1] = 128;
        rgba[2] = 255;
        return;
    }
    light = (77u * rgba[0] + 150u * rgba[1] + 29u * rgba[2] + 128u) >> 8;
    rgba[0] = rgba[1] = rgba[2] = (uint8_t)light;
}

// What a stage binds for a texture the cache could not make (no memory for it, a format GX cannot
// take, texels outside memory) in a draw drawn (standin_hides) so that it is not drawn untextured:
// a 4 x 4 image of its average colour made neutral (standin_neutral; grey when its texels cannot be
// read), made again when the stage's texture changes (a multiplying pass, a detail map's, takes
// the average as well). The entry is dynamic: the texture is looked up again at the next draw.
static uint8_t *standin_ring_image(WlNv2aGx *gx, unsigned slot) {
    return (uint8_t *)(((uintptr_t)gx->standin_ring + 31u) & ~(uintptr_t)31u) + slot * STANDIN_BYTES;
}

// A stand-in's image to write a new colour into: the ring's next slot no stage holds now, once the GPU is
// past the frames that drew it (waited for when it may not be: the ring goes round in a frame or two only
// when stand-ins change colour dozens of times a frame). The draws already given keep sampling theirs.
// NULL when that wait timed out: the slot is the GPU's still (GX.pdf 13.6 p145), the stage's as it was.
static uint8_t *standin_take(WlNv2aGx *gx, unsigned stage) {
    unsigned slot = 0, tries, s;

    for (tries = 0; tries < STANDIN_RING; tries++) {
        bool held = false;

        slot = gx->standin_next++ % STANDIN_RING;
        for (s = 0; s < WL_NV2A_TEXTURES; s++) {
            held = held || gx->standin_slot[s] == slot + 1u;
        }
        if (!held) {
            break;
        }
    }
    if (gx->standin_ring_frame[slot] != 0 && gpu_reads(gx, gx->standin_ring_frame[slot] - 1u) &&
        !gpu_done(&gx->fence.standin_hidden)) {
        return NULL; // (the GPU may still read it)
    }
    gx->standin_slot[stage] = (uint8_t)(slot + 1u);
    return standin_ring_image(gx, slot);
}

static const WlNv2aTexEntry *standin_bind(WlNv2aGx *gx, unsigned stage, const WlNv2aTexture *t) {
    WlNv2aTexEntry *e = &gx->standin_entries[stage];
    // (texcacheold: one image a stage, written over in place)
    bool ring = switched_on2(SWITCH2_TEX_CACHE_OLD);
    uint8_t *image = ring ? (gx->standin_slot[stage] != 0 ? standin_ring_image(gx, gx->standin_slot[stage] - 1u) : NULL)
                          : (uint8_t *)(((uintptr_t)gx->standin_memory + 31u) & ~(uintptr_t)31u) + stage * STANDIN_BYTES;

    gx->stats.textures_stood_in++;
    if ((!gx->standins[stage].made || image == NULL || gx->standins[stage].phys != t->phys ||
                   gx->standins[stage].format_word != t->format_word)) {
        uint8_t rgba[4] = {128, 128, 128, 255}, texels[16 * 4];
        const uint8_t *src = t->known ? wl_nv2a_phys(gx->dev, t->phys, t->total_bytes) : NULL;
        const uint8_t *palette = src != NULL && t->palette_entries != 0
                                     ? wl_nv2a_phys(gx->dev, t->palette_phys, 4u * t->palette_entries)
                                     : NULL;
        uint32_t value;
        unsigned i;

        if (src != NULL && !wl_nv2a_texture_average(t, src, palette, rgba)) {
            rgba[0] = rgba[1] = rgba[2] = 128, rgba[3] = 255;
        }
        standin_neutral(t, rgba);
        value = (uint32_t)rgba[0] << 24 | (uint32_t)rgba[1] << 16 | (uint32_t)rgba[2] << 8 | rgba[3];
        if (!gx->standins[stage].made || image == NULL || value != gx->standins[stage].rgba) {
            for (i = 0; i < 16; i++) {
                memcpy(texels + 4u * i, rgba, 4);
            }
            if (ring) {
                image = standin_take(gx, stage);
                if (image == NULL) {
                    return NULL; // (no slot the GPU is done with: the draw hidden, textures_bind)
                }
            }
            wl_gxc_encode(WL_GXC_RGBA8, texels, 4, 4, image, STANDIN_BYTES);
            texture_commit(NULL, image, STANDIN_BYTES);
            WL_TEX_TRACE(wl_nv2a_textrace_standin(stage, t, image, STANDIN_BYTES, value));
            wl_nv2a_flight_standin(stage, t->phys, t->format_word, value); // (nv2a_flight.h)
            gx->texture_memory_changed = true;
        }
        gx->standins[stage].phys = t->phys;
        gx->standins[stage].format_word = t->format_word;
        gx->standins[stage].rgba = value;
        gx->standins[stage].made = true;
        WL_LOG_D(TAG, "stage %u: texture %08x (format %02x) stood in by %08x", stage, (unsigned)t->phys,
                 (unsigned)t->color, (unsigned)value);
    }
    if (ring) {
        gx->standin_ring_frame[gx->standin_slot[stage] - 1u] = gx->frame + 1u; // (drawn, + 1: standin_take)
    }
    memset(e, 0, sizeof *e);
    e->phys = t->phys;
    e->format_word = t->format_word;
    e->image = image;
    e->layout.format = WL_GXC_RGBA8;
    e->layout.width = e->layout.height = 4;
    e->layout.levels = 1;
    e->layout.image_bytes = e->layout.total_bytes = STANDIN_BYTES;
    e->layout.sphere = t->cube != 0;
    e->sphere = t->cube;
    e->contents = t->contents;
    e->linear = t->linear;
    e->width = (uint16_t)t->width;
    e->height = (uint16_t)t->height;
    e->dynamic = 1;
    return e;
}

// ---- the textures seen ----------------------------------------------------------------------------
// What the player sees as a texture gone, popping, flickering or another texture, counted by draw
// (WlNv2aGxSeen): each drawn or hidden draw once for each cause its textures or pixel program have, once a
// second the counts and the first draws named (the stage, the texture's size, NV2A format, GX format and
// levels, its address, the map it is in; the program's key), so that a log line matches a moment on screen.

static const char *const k_seen_names[WL_NV2A_GX_SEEN_CAUSES] = {
    "stood in", "hidden", "put off", "made", "made again", "after eviction", "in use", "smaller", "tmem",
    "C8 nearest", "program dropped", "picture unread", "white stand-in",
};

const char *wl_nv2a_gx_seen_name(unsigned cause) {
    return cause < WL_NV2A_GX_SEEN_CAUSES ? k_seen_names[cause] : "?";
}

#define SEEN(c) (1u << WL_NV2A_GX_SEEN_##c)

// a stage's causes, and what it holds when it is the first stage of the bind with any
static void seen_stage(WlNv2aGx *gx, unsigned stage, const WlNv2aTexture *t, uint32_t causes, uint8_t gx_format,
                       uint8_t levels, uint32_t map) {
    if (causes == 0) {
        return;
    }
    if (((gx->seen.bound | gx->seen.event) & ~SEEN(PUT_OFF)) == 0) {
        gx->seen.what.phys = t->phys;
        gx->seen.what.causes = causes;
        gx->seen.what.width = (uint16_t)t->width;
        gx->seen.what.height = (uint16_t)t->height;
        gx->seen.what.stage = (uint8_t)stage;
        gx->seen.what.color = (uint8_t)t->color;
        gx->seen.what.gx_format = gx_format;
        gx->seen.what.levels = levels;
        gx->seen.what.map = (uint8_t)map;
    }
    // (made and made again are this bind's alone; the rest stay with the textures while they are bound)
    gx->seen.event |= causes & (SEEN(MADE) | SEEN(REMADE) | SEEN(EVICTED) | SEEN(IN_USE));
    gx->seen.bound |= causes & ~(SEEN(MADE) | SEEN(REMADE) | SEEN(EVICTED) | SEEN(IN_USE));
}

// the causes a texture in GX's `format`, `w` x `h`, `levels`, in logical map `stage` has in texture memory
// (gx_shadow.h: wl_gx_shadow_tmem_unlike, the kinds libogc never lays out), and the map it is in
static uint32_t seen_tmem(unsigned stage, uint8_t format, uint32_t w, uint32_t h, uint8_t levels, uint32_t *map) {
    const WlGxBisect *b = wl_gx_bisect();
    uint32_t tmem[4], set;

    *map = wl_gx_shadow_map_of(stage);
    if (b->regions_libogc) {
        return 0;
    }
    set = wl_gx_shadow_texture_region(format, levels, false);
    wl_gx_shadow_tmem(*map, set, wl_gx_shadow_tmem_layout(b->tmem_shared, b->tmem_b, b->tmem_apart), tmem);
    return (wl_gx_shadow_tmem_unlike(format, w, h, levels, tmem) & WL_GX_TMEM_UNLIKE_LIBOGC) != 0 ? SEEN(TMEM) : 0u;
}

// a draw drawn (or hidden for a texture): counted once for each cause, the first three of the second named
static void seen_count(WlNv2aGx *gx) {
    uint32_t causes = gx->seen.bound | gx->seen.program | gx->seen.event;
    unsigned c;

    gx->seen.event = 0;
    gx->seen.draws++;
    gx->stats.seen_draws++;
    if (causes == 0) {
        return;
    }
    for (c = 0; c < WL_NV2A_GX_SEEN_CAUSES; c++) {
        if (causes & (1u << c)) {
            gx->seen.by[c]++;
            gx->stats.seen[c]++;
        }
    }
    if (gx->seen.named < 3u && (causes & ~(SEEN(MADE) | SEEN(TMEM) | SEEN(MIP))) != 0) {
        char *out = gx->seen.first[gx->seen.named++];
        size_t n = sizeof gx->seen.first[0];
        int used = 0;

        used = snprintf(out, n, "draw %u ", (unsigned)gx->stats.draws);
        for (c = 0; c < WL_NV2A_GX_SEEN_CAUSES && used >= 0 && (size_t)used < n; c++) {
            if (causes & (1u << c)) {
                used += snprintf(out + used, n - (size_t)used, "%s%s", out[used - 1] != ' ' ? "+" : "", k_seen_names[c]);
            }
        }
        if (used >= 0 && (size_t)used < n && (gx->seen.bound | gx->seen.event) != 0) {
            used += snprintf(out + used, n - (size_t)used, ": stage %u %ux%u format %02x (GX %u, %u levels) at %08x, map %u",
                             (unsigned)gx->seen.what.stage, (unsigned)gx->seen.what.width,
                             (unsigned)gx->seen.what.height, (unsigned)gx->seen.what.color,
                             (unsigned)gx->seen.what.gx_format, (unsigned)gx->seen.what.levels,
                             (unsigned)gx->seen.what.phys, (unsigned)gx->seen.what.map);
        }
        if (used >= 0 && (size_t)used < n && gx->seen.program != 0) {
            (void)snprintf(out + used, n - (size_t)used, "; program %08x maps %x of %x (%s)",
                           (unsigned)gx->seen.program_key, (unsigned)gx->seen.program_used,
                           (unsigned)gx->seen.program_wanted,
                           gx->seen.program_why != NULL ? gx->seen.program_why : "?");
        }
    }
}

// texinvalall's window begun (its first draw): the direct layer's counters as they stand
static void texinval_begin(void) {
    WlGxDirectStats st;

    wl_gx_direct_stats(&st);
    g_texinval.window_us = wl_platform_time_us();
    g_texinval.frames = g_texinval.draws = g_texinval.standins = 0;
    g_texinval.tlut_sent = st.tlut_sent;
    g_texinval.tlut_reloads = st.tlut_reloads;
    g_texinval.was_on = true;
    WL_LOG_I(TAG, "texinvalall: on");
}

// texinvalall's line at a present every 10 s while on, and one when it goes off (`last`: now): the draws whose
// texture cache was invalidated and the frames, the TLUTs loaded and the texture objects loaded again after them,
// the stand-ins bound (a texture not made yet drawn as its average colour, one flat colour: textures_bind)
static void texinval_report(bool last) {
    uint64_t now;
    bool on = g_texinvalall;
    WlGxDirectStats st;

    if (!g_texinval.was_on) {
        return;
    }
    now = wl_platform_time_us();
    g_texinval.frames += last ? 0u : 1u;
    if ((on && !last && now - g_texinval.window_us < TEXINVAL_REPORT_US) ||
        (last && g_texinval.frames == 0 && g_texinval.draws == 0)) {
        return; // (the window not over, or nothing since the last line)
    }
    wl_gx_direct_stats(&st);
    WL_LOG_I(TAG,
             "texinvalall: %s, %u textured draws invalidated in %u frames (%u a frame), %u TLUTs loaded, %u objects "
             "loaded again after one, %u stand-ins bound; %u invalidated in all",
             on ? "on" : "off", (unsigned)g_texinval.draws, (unsigned)g_texinval.frames,
             (unsigned)(g_texinval.frames != 0 ? g_texinval.draws / g_texinval.frames : 0u),
             (unsigned)(st.tlut_sent - g_texinval.tlut_sent), (unsigned)(st.tlut_reloads - g_texinval.tlut_reloads),
             (unsigned)g_texinval.standins, (unsigned)g_texinval.total);
    g_texinval.window_us = now;
    g_texinval.frames = g_texinval.draws = g_texinval.standins = 0;
    g_texinval.tlut_sent = st.tlut_sent;
    g_texinval.tlut_reloads = st.tlut_reloads;
    g_texinval.was_on = on;
}

// the TLUTs' line, once a minute at a present while the loads move: the colour-indexed binds' TLUTs asked for and of
// those loaded (each slot again in every frame that reads it unless tlutkeep: gx_shadow.h), the texture objects
// loaded again after them, the copies the loads read made, and the loads that read the caller's palette instead
// (tlutsrcold, or every copy held by a frame the GPU has not retired: gx_direct.h)
#define TLUT_REPORT_US 60000000u
static void tlut_report(void) {
    static uint64_t last_us;
    static uint32_t last_sent;
    uint64_t now = wl_platform_time_us();
    WlGxDirectStats st;

    if (now - last_us < TLUT_REPORT_US) {
        return;
    }
    last_us = now;
    wl_gx_direct_stats(&st);
    if (st.tlut_sent == last_sent) {
        return;
    }
    last_sent = st.tlut_sent;
    WL_LOG_I(TAG,
             "TLUTs: %u asked for, %u loaded (%s), %u objects loaded again after one, %u copies made, %u loads from "
             "the caller's palette",
             (unsigned)st.tlut_calls, (unsigned)st.tlut_sent,
             wl_gx_shadow_tlut_kept() ? "kept from frame to frame: tlutkeep" : "again in each frame",
             (unsigned)st.tlut_reloads, (unsigned)st.tlut_copies, (unsigned)st.tlut_from_caller);
}

// at a present: the frame's counts into the stats, and once a second (each frame with the switch
// texseenframes) the counts and the draws named logged, when a draw had a cause
static void seen_report(WlNv2aGx *gx) {
    uint64_t now = wl_platform_time_us();
    bool frames = !switched_on2(SWITCH2_TEX_SEEN_FRAMES);
    uint32_t any = 0;
    unsigned c;

    gx->stats.seen_frame_draws = gx->stats.seen_draws - gx->seen_frame_mark.draws;
    for (c = 0; c < WL_NV2A_GX_SEEN_CAUSES; c++) {
        gx->stats.seen_frame[c] = gx->stats.seen[c] - gx->seen_frame_mark.by[c];
        gx->seen_frame_mark.by[c] = gx->stats.seen[c];
    }
    gx->seen_frame_mark.draws = gx->stats.seen_draws;
    gx->seen.frames++;
    if (gx->seen.since_us == 0) {
        gx->seen.since_us = now;
    }
    if (!frames && now - gx->seen.since_us < 1000000u) {
        return;
    }
    for (c = 0; c < WL_NV2A_GX_SEEN_CAUSES; c++) {
        any |= gx->seen.by[c];
    }
    if (any != 0 && switched_on2(SWITCH2_NO_TEX_SEEN)) {
        WL_LOG_I(TAG,
                 "textures seen: %u ms, %u frames, %u draws: %u stood in, %u hidden (%u put off), %u made "
                 "(%u after eviction), %u made again (%u in use), %u smaller, %u tmem, %u C8 nearest, %u program "
                 "dropped a map, %u read the picture drawn (unbound), %u stood in near white",
                 (unsigned)((now - gx->seen.since_us) / 1000u), (unsigned)gx->seen.frames, (unsigned)gx->seen.draws,
                 (unsigned)gx->seen.by[WL_NV2A_GX_SEEN_STOOD_IN], (unsigned)gx->seen.by[WL_NV2A_GX_SEEN_HIDDEN],
                 (unsigned)gx->seen.by[WL_NV2A_GX_SEEN_PUT_OFF], (unsigned)gx->seen.by[WL_NV2A_GX_SEEN_MADE],
                 (unsigned)gx->seen.by[WL_NV2A_GX_SEEN_EVICTED], (unsigned)gx->seen.by[WL_NV2A_GX_SEEN_REMADE],
                 (unsigned)gx->seen.by[WL_NV2A_GX_SEEN_IN_USE], (unsigned)gx->seen.by[WL_NV2A_GX_SEEN_REDUCED],
                 (unsigned)gx->seen.by[WL_NV2A_GX_SEEN_TMEM], (unsigned)gx->seen.by[WL_NV2A_GX_SEEN_MIP],
                 (unsigned)gx->seen.by[WL_NV2A_GX_SEEN_DROPPED], (unsigned)gx->seen.by[WL_NV2A_GX_SEEN_SCREEN],
                 (unsigned)gx->seen.by[WL_NV2A_GX_SEEN_WHITE]);
        for (c = 0; c < gx->seen.named; c++) {
            WL_LOG_I(TAG, "textures seen, %u: %s", c + 1u, gx->seen.first[c]);
        }
    }
    gx->seen.since_us = now;
    gx->seen.frames = 0;
    gx->seen.draws = 0;
    gx->seen.named = 0;
    memset(gx->seen.by, 0, sizeof gx->seen.by);
}

// GX's texture cache invalidated by the draw path (wl_gx_direct_texture_invalidate), counted
static void texture_cache_invalidate(WlNv2aGx *gx) {
    wl_gx_direct_texture_invalidate();
    gx->texture_memory_changed = false;
    g_texture_written = false;
    gx->stats.tex_invalidates++;
}

// texinvalall's, after a draw's binds: GX's texture cache invalidated and GXTexModeSync owed before its primitive
// when it samples a texture
static void texinval_draw(WlNv2aGx *gx) {
    unsigned stage;

    for (stage = 0; stage < WL_NV2A_TEXTURES && gx->entries[stage] == NULL; stage++) {
    }
    if (stage == WL_NV2A_TEXTURES) {
        return;
    }
    wl_gx_direct_texture_invalidate_sync();
    gx->texture_memory_changed = false;
    g_texture_written = false;
    g_texinval.draws++;
    g_texinval.total++;
}

// Before a draw whose textures stayed bound (textures_bind not run): GX's texture cache invalidated when an image
// was made, remade or stood in since its last invalidate (an image textures_work made at the frame's end, a park,
// a stand-in), so that no draw samples memory written since (tmeminvold: only where textures_bind runs)
static void textures_sync(WlNv2aGx *gx) {
    if ((gx->texture_memory_changed || g_texture_written) && switched_on3(SWITCH3_TMEM_INV_OLD)) {
        texture_cache_invalidate(gx);
    }
}

// A stage's LOD bias (D3DTSS_MIPMAPLODBIAS: SET_TEXTURE_FILTER 12:0, signed, in 1/256ths of a level: a
// -0.6 (Halo's) is -153; XDK 3911 help D3DTEXTURESTAGESTATETYPE, the Kelvin table [xdk-kelvin]), as GX's texture object
// takes it: -4.0 to 3.99 (man GXInitTexObjLODBias, GXInitTexObjLOD)
static float lod_bias(const WlNv2aKelvin *k, unsigned stage) {
    uint32_t field = wl_nv2a_k(k, WL_NV2A_K_SET_TEXTURE_FILTER + WL_NV2A_K_TEXTURE_STRIDE * stage) &
                     WL_NV2A_TEXFILTER_LOD_BIAS_MASK;
    float bias = (float)((int32_t)(field << 19) >> 19) * (1.0f / 256.0f);

    wl_nv2a_fb_n(WL_NV2A_FB_GX_LOD_BIAS, bias < -4.0f || bias > 3.99f);
    return bias < -4.0f ? -4.0f : bias > 3.99f ? 3.99f : bias;
}

static void textures_bind(WlNv2aGx *gx, const WlNv2aKelvin *k) {
    unsigned stage, wanted = 0, read = stages_read(k);

    gx->standin_hidden = false;
    gx->seen.bound = 0;
    for (stage = 0; stage < WL_NV2A_TEXTURES; stage++) {
        WlNv2aTexture t;
        const WlNv2aTexEntry *e;
        WlGxTexDesc desc;
        bool made = false, mipmapped;
        uint32_t seen = 0, map = stage;

        gx->entries[stage] = NULL;
        if (wl_nv2a_stage_program(k, stage) == WL_NV2A_STAGE_NONE || !wl_nv2a_texture(k, stage, &t) ||
            !stage_sampled(gx, k, stage, &t, read)) {
            continue;
        }
        wanted |= 1u << stage;
        g_tex_check.flagged = false; // (an image made outside this bind, textures_work's, not named here)
        if (t.wrap_u == WL_NV2A_WRAP_BORDER || t.wrap_v == WL_NV2A_WRAP_BORDER) {
            gx->stats.border_clamped++;
        }
        e = target_texture(gx, stage, &t);
        if (e == NULL) {
            bool mipmaps = t.levels > 1 && t.min_filter >= WL_NV2A_FILTER_NEAREST_MIP_NEAREST &&
                           t.min_filter <= WL_NV2A_FILTER_LINEAR_MIP_LINEAR;

            display_read(gx, t.phys);
            if (gx->stats.frames_kept != 0 && is_display(gx, t.phys) && !reads_picture_drawn(gx, t.phys) &&
                gx->stats.kept_frame_misses++ == 0) {
                // (a picture older than the kept frame, the last shown: its guest memory holds none)
                WL_LOG_W(TAG, "a displayed surface (%08x) is read that the kept frame (the last shown) is not",
                         (unsigned)t.phys);
            }
            if (reads_picture_drawn(gx, t.phys)) {
                // (the picture being drawn is in the EFB, its guest memory holds none: not
                // converted into the arena, a megabyte the frame's textures need, before the park
                // is whole and serves it)
                gx->stats.screen_reads_unserved++;
                seen_stage(gx, stage, &t, SEEN(SCREEN), 0, (uint8_t)t.levels, stage);
                WL_TEX_TRACE(wl_nv2a_textrace_bind(stage, &t, NULL, SEEN(SCREEN), NULL));
                continue;
            }
            {
                // (what the lookup did, by the cache's counts: textures seen)
                const WlNv2aTexCacheStats *ts = &gx->textures.stats;
                uint32_t converted = ts->converted, reconverted = ts->reconverted, deferred = ts->deferred,
                         after_evict = ts->made_after_evict, in_use = ts->remade_in_use;

                e = wl_nv2a_texcache_get(&gx->textures, gx->dev, &t, mipmaps, &made);
                seen = (ts->converted != converted ? SEEN(MADE) : 0u) |
                       (ts->reconverted != reconverted ? SEEN(REMADE) : 0u) |
                       (ts->deferred != deferred ? SEEN(PUT_OFF) : 0u) |
                       (ts->made_after_evict != after_evict ? SEEN(EVICTED) : 0u) |
                       (ts->remade_in_use != in_use ? SEEN(IN_USE) : 0u) |
                       (e != NULL && e->reduced != 0 ? SEEN(REDUCED) : 0u);
            }
            if (e == NULL) {
                if (standin_hides(k)) {
                    gx->standin_hidden = true;
                    seen_stage(gx, stage, &t, seen | SEEN(HIDDEN), 0, (uint8_t)t.levels, stage);
                    WL_TEX_TRACE(wl_nv2a_textrace_bind(stage, &t, NULL, seen | SEEN(HIDDEN), NULL));
                    continue;
                }
                e = standin_bind(gx, stage, &t);
                if (e == NULL) {
                    // (no stand-in image the GPU is done with, a wait for it timed out: hidden)
                    gx->standin_hidden = true;
                    seen_stage(gx, stage, &t, seen | SEEN(HIDDEN), 0, (uint8_t)t.levels, stage);
                    WL_TEX_TRACE(wl_nv2a_textrace_bind(stage, &t, NULL, seen | SEEN(HIDDEN), NULL));
                    continue;
                }
                seen |= SEEN(STOOD_IN) | ((gx->standins[stage].rgba & 0xE0E0E000u) == 0xE0E0E000u ? SEEN(WHITE) : 0u);
                g_texinval.standins++; // (texinval_report's: a flat colour where the texture will be)
            }
        }
        if (made) {
            gx->texture_memory_changed = true;
        }
        if (g_tex_check.on) {
            tex_check_bound(stage, &t, e, made);
        }
        mipmapped = e->layout.levels > 1;
        memset(&desc, 0, sizeof desc);
        desc.image = e->image;
        desc.width = (uint16_t)e->layout.width;
        desc.height = (uint16_t)e->layout.height;
        desc.format = (uint8_t)e->layout.format;
        desc.mips = (uint8_t)e->layout.levels;
        desc.tlut = (uint8_t)stage;
        if (power_of_two(desc.width) && power_of_two(desc.height) && !e->sphere) {
            desc.sampler.wrap_s = gx_wrap(t.wrap_u);
            desc.sampler.wrap_t = gx_wrap(t.wrap_v);
        }
        wl_nv2a_fb_n(WL_NV2A_FB_GX_WRAP_CLAMPED, desc.sampler.wrap_s != gx_wrap(t.wrap_u) || desc.sampler.wrap_t != gx_wrap(t.wrap_v));
        desc.sampler.min_filter = gx_min_filter(t.min_filter, mipmapped);
        desc.sampler.mag_filter = t.mag_filter == WL_NV2A_FILTER_NEAREST ? (uint8_t)WL_GX_FILTER_NEAREST
                                                                         : (uint8_t)WL_GX_FILTER_LINEAR;
        wl_nv2a_fb_n(WL_NV2A_FB_GX_MAG_FILTER, t.mag_filter != WL_NV2A_FILTER_NEAREST && t.mag_filter != WL_NV2A_FILTER_LINEAR);
        desc.sampler.pinned = true;
        if (mipmapped && switched_on3(SWITCH3_LOD_BIAS_OLD)) {
            desc.sampler.lod_bias = lod_bias(k, stage);
            gx->stats.lod_bias_textures += desc.sampler.lod_bias != 0.0f ? 1u : 0u;
        }
        gx->stats.texture_stages++;
        if (!texture_object(gx, &gx->stage_objects[stage], &gx->stage_descs[stage], stage, &desc)) {
            wl_nv2a_fb(WL_NV2A_FB_GX_TEXTURE_UNBOUND);
            continue;
        }
        if (desc.format == WL_GX_TEX_C8 && desc.mips > 1u &&
            wl_gx_min_filter_legal(desc.sampler.min_filter, desc.format, desc.mips) != desc.sampler.min_filter) {
            seen |= SEEN(MIP);
        }
        if (e->layout.format == WL_GXC_C8) {
            if (wl_gx_tlut_init(&gx->tluts[stage], (const uint8_t *)e->image + e->layout.tlut_offset, WL_GX_TLUT_RGB5A3,
                                (uint16_t)e->layout.tlut_entries) != WL_OK) {
                wl_nv2a_fb(WL_NV2A_FB_GX_TEXTURE_UNBOUND);
                continue;
            }
            wl_gx_direct_texture(stage, &gx->stage_objects[stage], NULL, &gx->tluts[stage]);
        } else {
            wl_gx_direct_texture(stage, &gx->stage_objects[stage], NULL, NULL);
        }
        // (the map the texture went to known once it is bound)
        seen |= seen_tmem(stage, desc.format, desc.width, desc.height, desc.mips, &map);
        seen_stage(gx, stage, &t, seen, desc.format, desc.mips, map);
        WL_TEX_TRACE(wl_nv2a_textrace_bind(stage, &t, e, seen, &desc));
        wl_nv2a_texverify_bind(&gx->textures, gx->dev, stage, &t, e, desc.tlut); // (nv2a_texverify.h)
        if (e->layout.separate_alpha) {
            desc.image = (const uint8_t *)e->image + ((e->layout.image_bytes + 31u) & ~(size_t)31u);
            desc.format = WL_GX_TEX_I4;
            if (texture_object(gx, &gx->alpha_objects[stage], &gx->alpha_descs[stage], stage + 4u, &desc)) {
                wl_gx_direct_texture(stage + 4u, &gx->alpha_objects[stage], NULL, NULL);
            }
        }
        if (switched_on2(SWITCH2_PSH_BLACK)) {
            gx->bound_entries[stage] = *e;
            e = &gx->bound_entries[stage];
        }
        gx->entries[stage] = e;
    }
    gx->textures_volatile = false;
    for (stage = 0; stage < WL_NV2A_TEXTURES; stage++) {
        if ((wanted & (1u << stage)) && (gx->entries[stage] == NULL || gx->entries[stage]->dynamic)) {
            gx->textures_volatile = true;
        }
    }
    if (gx->texture_memory_changed || (g_texture_written && switched_on3(SWITCH3_TMEM_INV_OLD))) {
        texture_cache_invalidate(gx);
    }
}

// ---- the pixel stage ------------------------------------------------------------------------------

// what of a bound texture the pixel program reads (wl_nv2a_psh_textures: there or not, a sphere's,
// its contents, its alpha apart; tev_setup's fallback: there or not), as one word
static uint32_t texture_pixel_inputs(const WlNv2aTexEntry *e) {
    if (e == NULL) {
        return 0;
    }
    return 1u | (uint32_t)e->contents << 1 | (e->sphere ? 1u << 9 : 0u) |
           (e->layout.separate_alpha ? 1u << 10 : 0u);
}

// whether the bound textures read as the last pixel program's did; they are then its
static bool pixel_textures_same(WlNv2aGx *gx) {
    bool same = true;
    unsigned stage;

    for (stage = 0; stage < WL_NV2A_TEXTURES; stage++) {
        uint32_t inputs = texture_pixel_inputs(gx->entries[stage]);

        same = same && inputs == gx->pixel_textures[stage];
        gx->pixel_textures[stage] = inputs;
    }
    return same;
}

// the textures seen of a pixel program (`program`; NULL: not usable, texture 0 alone drawn): the bound
// textures (stages 0-3, a separate alpha's map counted for its stage) its TEV stages do not sample, when the
// program is not exact (an approximation, or beyond GX: an exact program leaves out only a texture a
// constant 0 multiplies, which adds nothing). A bumped lookup (GX's indirect unit, which reads its map apart)
// counts as sampling them all.
static void seen_program(WlNv2aGx *gx, const WlXboxPshProgram *program, const uint32_t *words) {
    uint32_t wanted = 0, used, h = 2166136261u;
    unsigned stage, i;

    for (stage = 0; stage < WL_NV2A_TEXTURES; stage++) {
        wanted |= gx->entries[stage] != NULL ? 1u << stage : 0u;
    }
    if (program == NULL) {
        used = wanted & 1u;
    } else {
        used = wl_tev_texmaps_used(&program->tev);
        used = (used | used >> 4) & 0xFu;
        for (i = 0; i < WL_XBOX_PSH_MAX_STAGES; i++) {
            used |= program->indirect[i] != WL_XBOX_PSH_INDIRECT_NONE ? 0xFu : 0u;
        }
    }
    gx->seen.program = (wanted & ~used) != 0 && (program == NULL || program->approximate) ? SEEN(DROPPED) : 0u;
    if (gx->seen.program != 0) {
        gx->seen.program_why = program == NULL ? "beyond GX" : program->approximation;
        for (i = 0; i < WL_XBOX_PSH_WORDS; i++) {
            h = (h ^ words[i]) * 16777619u;
        }
        gx->seen.program_key = h;
        gx->seen.program_wanted = wanted;
        gx->seen.program_used = used & wanted;
    }
}

// The NV2A's dependent lookups made per vertex (deptexold off): a bumped reflection, texture modes 01 11 0B 0C or
// 01 11 11 0C (XDK 3911 texm3x3pad, texm3x3pad or texm3x3tex, texm3x3vspec; NV_texture_shader's DOT_PRODUCT,
// DOT_PRODUCT_DIFFUSE_CUBE_MAP, DOT_PRODUCT_REFLECT_CUBE_MAP), Halo's environment specular. Stages 1 to 3 take the
// dot products of stage 0's texel (the bump's normal, expanded) with their coordinates' x, y and z (the tangent
// frame's rows), N; stage 2 (0B) looks its cube map up at N, stage 3 at the reflection of the eye (the rows' w),
// R = 2 N (N.E) / (N.N) - E. GX's indirect unit offsets a coordinate by a texel times a matrix and adds stages'
// offsets (GX.pdf 10, Indirect Texture; GXSetTevIndBumpST), linear in the texel: N's normalization and R's
// products are not, so both are made here at the bump's flat normal, n = (0, 0, 1), N = the rows' z, at each
// vertex (DEPENDENT_*: the plan's dependent): stage 3's cube map (made a sphere map) at R's sphere-map coordinate
// (WlXboxPshTextures.reflected), and stage 2's lookup (Halo's: the normalization cube map, whose texel is
// (N / |N| + 1) / 2) in colour 1 (vertex_color) where the combiners leave v1 unread. psh flags them ("a bumped
// lookup made at the flat normal").
enum {
    DEPENDENT_REFLECT = 1u << 3, // stage 3's coordinate R's sphere map's (stage 3 the reflection)
    DEPENDENT_NORMAL = 1u << 8   // colour 1 N's normalization cube map's texel
};

// whether the combiners read v1 (register 5; V1R0_SUM, 0xE, in the final combiner)
static bool combiners_read_v1(const uint32_t *words) {
    unsigned count = words[WL_XBOX_PSH_COMBINER_COUNT] & 0xFFu, stage, shift;

    count = count == 0 || count > 8 ? 8 : count;
    for (stage = 0; stage < count; stage++) {
        for (shift = 0; shift < 32; shift += 8) {
            if (((words[WL_XBOX_PSH_RGB_INPUTS0 + stage] >> shift) & 0xFu) == 5u ||
                ((words[WL_XBOX_PSH_ALPHA_INPUTS0 + stage] >> shift) & 0xFu) == 5u) {
                return true;
            }
        }
    }
    for (shift = 0; shift < 32; shift += 8) {
        unsigned a = (words[WL_XBOX_PSH_FINAL_INPUTS_ABCD] >> shift) & 0xFu,
                 e = (words[WL_XBOX_PSH_FINAL_INPUTS_EFG] >> shift) & 0xFu;

        if (a == 5u || a == 0xEu || (shift > 0 && (e == 5u || e == 0xEu))) {
            return true;
        }
    }
    return false;
}

// the dependent lookups psh is told of (textures, from wl_nv2a_psh_textures), as DEPENDENT_*
static unsigned dependent_lookups(const WlNv2aKelvin *k, const WlNv2aTexEntry *const entries[WL_NV2A_TEXTURES],
                                  const uint32_t *words, WlXboxPshTextures *textures) {
    unsigned mode0 = wl_nv2a_stage_program(k, 0), mode2 = wl_nv2a_stage_program(k, 2), made = 0;
    const WlNv2aTexEntry *reflect = entries[3], *normal = entries[2];

    if (!switched_on3(SWITCH3_DEP_TEX_OLD) || wl_nv2a_stage_program(k, 3) != WL_NV2A_STAGE_DOT_REFLECT_SPECULAR ||
        wl_nv2a_stage_program(k, 1) != WL_NV2A_STAGE_DOT_PRODUCT ||
        (mode2 != WL_NV2A_STAGE_DOT_PRODUCT && mode2 != WL_NV2A_STAGE_DOT_REFLECT_DIFFUSE) ||
        (mode0 != WL_NV2A_STAGE_2D_PROJECTIVE && mode0 != WL_NV2A_STAGE_3D_PROJECTIVE)) {
        return 0;
    }
    if (reflect != NULL && reflect->sphere && reflect->layout.spot == 0) {
        textures->unavailable &= ~8u;
        textures->present |= 8u;
        textures->cube |= 8u;
        textures->reflected |= 8u;
        textures->contents[3] = reflect->contents;
        made |= DEPENDENT_REFLECT;
    }
    if (mode2 == WL_NV2A_STAGE_DOT_REFLECT_DIFFUSE && normal != NULL && normal->sphere && !combiners_read_v1(words)) {
        textures->unavailable &= ~4u;
        textures->present &= ~4u;
        textures->vertex_color |= 4u;
        made |= DEPENDENT_NORMAL;
    }
    return made;
}

static bool tev_setup(WlNv2aGx *gx, const WlNv2aKelvin *k) {
    WlXboxPshTextures textures;
    uint32_t words[WL_XBOX_PSH_WORDS], unbiased[WL_XBOX_PSH_WORDS];
    const uint32_t extra = wl_nv2a_k(k, WL_NV2A_K_SET_SHADER_STAGE_PROGRAM);
    const WlXboxPshProgram *program = NULL;
    const bool recent = switched_on(SWITCH_NO_PSH_RECENT);
    bool usable, translated = false;

    wl_nv2a_psh_textures(k, gx->entries, &textures);
    if (textures.fog) {
        wl_gx_ramp_bind(WL_XBOX_PSH_FOG_TEXMAP);
    }
    wl_nv2a_psh_words(k, words);
    gx->dependent = dependent_lookups(k, gx->entries, words, &textures);
    WL_TEX_TRACE(wl_tex_trace_program(words, WL_XBOX_PSH_WORDS, extra)); // (the draws' program id in the trace)
    wl_nv2a_flight_program(words, WL_XBOX_PSH_WORDS, extra); // (the flight recorder's: nv2a_flight.h)
    // (a program of the recent draws' by the combiners' own words, not unbiased nor looked up by its
    // structure again: wl_xbox_psh_cache_recent)
    if (recent) {
        wl_xbox_psh_cache_set_memo(&gx->psh, switched_on2(SWITCH2_NO_PSH_MEMO)); // (psh_cache.h: by structure)
        program = wl_xbox_psh_cache_recent(&gx->psh, words, extra, &textures, &usable);
    }
    if (program == NULL) {
        // (signed sums that come back to [0, 1] made without registers below 0, which GX's lose)
        bool unbias = wl_xbox_psh_unbias(words, unbiased);

        if (unbias) {
            gx->stats.programs_unbiased++;
        }
        program = wl_xbox_psh_cache_program(&gx->psh, unbias ? unbiased : words, extra, &textures, &usable,
                                            &translated);
        if (recent) {
            wl_xbox_psh_cache_remember(&gx->psh, words, extra, &textures);
        }
    }
    gx->last_program = program;
    gx->last_used = usable;
    seen_program(gx, usable ? program : NULL, words);
    if (usable) {
        wl_xbox_psh_apply(program);
        gx->texcoords = program->texcoords;
        gx->channels = program->channels;
        if (program->vertices != WL_XBOX_PSH_VERTICES_BUMPED_REFLECTION) {
            gx->dependent = 0;
        }
        gx->dependent &= (program->texcoords & 8u ? (unsigned)DEPENDENT_REFLECT : 0u) |
                         (program->channels & 2u ? (unsigned)DEPENDENT_NORMAL : 0u);
        gx->tev_why = program->approximate ? program->why : (uint8_t)WL_XBOX_PSH_APPROX_NONE;
        return !program->approximate;
    }
    if (translated) {
        WL_LOG_W(TAG, "combiners beyond GX (%s): texture 0 times the diffuse colour",
                 program->reason != NULL ? program->reason : "?");
    }
    gx->stats.programs_unusable++;
    {
        WlTevProgram tev;

        wl_tev_recipe(&tev, gx->entries[0] != NULL ? WL_GX_RECIPE_TEX_MODULATE : WL_GX_RECIPE_VERTEX_COLOR);
        wl_tev_apply_unchecked(&tev);
    }
    gx->texcoords = gx->entries[0] != NULL ? 1u : 0u;
    gx->channels = 1u;
    gx->dependent = 0;
    gx->tev_why = WL_NV2A_GX_APPROX_BEYOND;
    return false;
}

// ---- vertices ------------------------------------------------------------------------------------

// the inputs a draw's program is run with for its transform's signature (every input register
// one of these), and whose w and depth widen its fit: points spread far through model space
static const float canonical_points[CANONICAL_POINTS][4] = {
    {0.0f, 0.0f, 0.0f, 1.0f}, {1024.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1024.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1024.0f, 1.0f}};

// the depth a + b / w that goes through the points with the least and the greatest 1 / w
static bool fit_two(const float *inverse_w, const float *depth, unsigned n, float *a, float *b) {
    unsigned i, near = 0, far = 0;

    for (i = 1; i < n; i++) {
        near = inverse_w[i] < inverse_w[near] ? i : near;
        far = inverse_w[i] > inverse_w[far] ? i : far;
    }
    if (n < 2 || !(inverse_w[far] - inverse_w[near] > 1.0e-6f * inverse_w[far])) {
        return false;
    }
    *b = (depth[far] - depth[near]) / (inverse_w[far] - inverse_w[near]);
    *a = depth[near] - *b * inverse_w[near];
    return true;
}

static float fit_error(float a, float b, const float *inverse_w, const float *depth, unsigned n) {
    float worst = 0.0f;
    unsigned i;

    for (i = 0; i < n; i++) {
        float error = fabsf(a + b * inverse_w[i] - depth[i]);

        worst = error > worst || error != error ? error : worst;
    }
    return worst;
}

// the depth a + b / w with the slope b given, its a halfway between the vertices' least and greatest
// depth - b / w; returns the fit's worst error over them
static float offset_fit(float b, const float *inverse_w, const float *depth, unsigned n, float *a) {
    float low = 0.0f, high = 0.0f, r;
    unsigned i;

    for (i = 0; i < n; i++) {
        r = depth[i] - b * inverse_w[i];
        low = i == 0 || r < low ? r : low;
        high = i == 0 || r > high ? r : high;
    }
    *a = 0.5f * (low + high);
    return 0.5f * (high - low);
}

bool wl_nv2a_gx_slope_keep(WlNv2aGxSlope *s, float a, float b, const float *inverse_w, const float *depth, unsigned n,
                           float depth_max, uint32_t frame, uint32_t target) {
    float near_w = 0.0f, far_w = 0.0f;
    unsigned i;

    for (i = 0; i < n; i++) {
        near_w = i == 0 || inverse_w[i] < near_w ? inverse_w[i] : near_w;
        far_w = i == 0 || inverse_w[i] > far_w ? inverse_w[i] : far_w;
    }
    // (a few vertices spread in depth, as projection_fit's enough, and the fit holding for them: a fit
    // through the canonical points alone, or over vertices at one depth, is no camera's)
    if (n < FIT_ENOUGH || !(far_w - near_w > 1.0e-3f * far_w) ||
        !(fit_error(a, b, inverse_w, depth, n) <= FIT_TOLERANCE)) {
        return false;
    }
    s->b = b;
    s->depth_max = depth_max;
    s->frame = frame;
    s->target = target;
    s->known = true;
    return true;
}

bool wl_nv2a_gx_slope_offset(const WlNv2aGxSlope *s, const float *inverse_w, const float *depth, unsigned n,
                             float depth_max, uint32_t frame, uint32_t target, float *a, float *b) {
    float offset;

    // (kept in this frame or the last: a frame's first draws, its characters among them, come before
    // any fit of the camera's in it)
    if (!s->known || n == 0 || frame - s->frame > 1u || s->target != target || s->depth_max != depth_max ||
        !(offset_fit(s->b, inverse_w, depth, n, &offset) <= NARROW_TOLERANCE)) {
        return false;
    }
    *a = offset;
    *b = s->b;
    return true;
}

// the bytes of the prefetch areas over elements lo .. hi
static uint32_t prefetch_span_bytes(const WlNv2aFetchPlan *fetch, uint32_t lo, uint32_t hi) {
    uint32_t bytes = 0;
    unsigned a;

    for (a = 0; a < fetch->prefetch_count; a++) {
        bytes += (hi - lo) * fetch->prefetch[a].stride + fetch->prefetch[a].last + 1u;
    }
    return bytes;
}

// the lines of the prefetch areas' bytes of elements lo .. hi asked for, each once
static void prefetch_lines(const WlNv2aFetchPlan *fetch, uint32_t lo, uint32_t hi) {
    unsigned a;

    for (a = 0; a < fetch->prefetch_count; a++) {
        uintptr_t line = (uintptr_t)(fetch->prefetch[a].data + (size_t)lo * fetch->prefetch[a].stride) &
                         ~(uintptr_t)(WL_NV2A_CACHE_LINE - 1);
        const uintptr_t last =
            (uintptr_t)(fetch->prefetch[a].data + (size_t)hi * fetch->prefetch[a].stride + fetch->prefetch[a].last);

        for (; line <= last; line += WL_NV2A_CACHE_LINE) {
            WL_NV2A_PREFETCH(line);
        }
    }
}

// The guest's bytes of the draw's vertices first .. first + count - 1 (those in the draw) asked for
// ahead of their fetch (wl_nv2a_fetch_prefetch): a batch ahead, a miss each line otherwise. Line by
// line over the elements' span, each line once, where the span's lines are few for its vertices
// (PREFETCH_LINES a vertex at most: a line costs a third of what a vertex's own asking does):
// - the whole draw at its first call, when its bytes are few too (PREFETCH_WHOLE: L1 keeps them);
//   its later calls then ask nothing (for the same areas: projection_fit's own plan, of the
//   positions alone, does not stand for the draw's);
// - else this call's elements (indices: their least to their greatest), or vertex by vertex when
//   they are spread wider.
// ("vtxprefetch": every vertex's two lines for each area, as before, a line asked for again by
// each vertex that shares it)
// (a plan is the draw's for one draw: projection_fit's of its own, backend_draw's gx->fetch)
enum { PREFETCH_WHOLE = 16384, PREFETCH_LINES = 4 };
static void draw_prefetch_some(WlNv2aGx *gx, const WlNv2aFetchPlan *fetch, const WlNv2aDraw *draw, uint32_t first,
                               uint32_t count) {
    uint32_t v, end, lo, hi, bytes;
    bool indexed;

    if (fetch->prefetch_count == 0 || first >= draw->count) {
        return;
    }
    end = draw->count - first < count ? draw->count : first + count;
    if (!switched_on(SWITCH_NO_LINE_PREFETCH)) {
        for (v = first; v < end; v++) {
            wl_nv2a_fetch_prefetch(fetch, wl_nv2a_fetch_element(fetch, v));
        }
        return;
    }
    indexed = fetch->source == WL_NV2A_SOURCE_ARRAYS && fetch->indices != NULL;
    hi = indexed ? draw->index_last - draw->index_base : draw->count - 1u;
    if (hi < PREFETCH_WHOLE) {
        bytes = prefetch_span_bytes(fetch, 0, hi);
        if (bytes <= PREFETCH_WHOLE && bytes / WL_NV2A_CACHE_LINE <= PREFETCH_LINES * draw->count) {
            prefetch_lines(fetch, 0, hi);
            gx->prefetched.draw = gx->stats.draws;
            gx->prefetched.plan = fetch;
            return;
        }
    }
    if (indexed) {
        const uint32_t *indices = fetch->indices;

        lo = hi = indices[first];
        for (v = first + 1u; v < end; v++) {
            uint32_t index = indices[v];

            lo = index < lo ? index : lo;
            hi = index > hi ? index : hi;
        }
        lo -= fetch->index_base;
        hi -= fetch->index_base;
        if (hi - lo >= PREFETCH_WHOLE ||
            prefetch_span_bytes(fetch, lo, hi) / WL_NV2A_CACHE_LINE > PREFETCH_LINES * (end - first)) {
            for (v = first; v < end; v++) {
                wl_nv2a_fetch_prefetch(fetch, indices[v] - fetch->index_base);
            }
            return;
        }
    } else {
        lo = first;
        hi = end - 1u;
    }
    prefetch_lines(fetch, lo, hi);
}

static inline void draw_prefetch(WlNv2aGx *gx, const WlNv2aFetchPlan *fetch, const WlNv2aDraw *draw, uint32_t first,
                                 uint32_t count) {
    if (wl_nv2a_prefetching() && (gx->prefetched.draw != gx->stats.draws || gx->prefetched.plan != fetch)) {
        draw_prefetch_some(gx, fetch, draw, first, count);
    }
}

// the target a draw's fit is kept for (wl_nv2a_gx_slope_keep): 0 for the screen, whichever back
// buffer it is drawn into (two take turns, frame by frame), else the render target's colour surface
static uint32_t fit_target(const WlNv2aGx *gx, const WlNv2aSurface *s) {
    return surface_is_screen(gx, s) ? 0u : s->color_phys;
}

// the set of a signature: wl_fnv1a64's of its bytes modulo FIT_SETS, which only its low bits make, the
// same in 32 bits (the 64-bit prime's low word 0x1B3; the 2^40 term never reaches them)
static uint32_t signature_set(const uint32_t clip[CANONICAL_POINTS][4]) {
    const uint8_t *p = (const uint8_t *)clip;
    uint32_t hash = (uint32_t)WL_FNV1A64_INIT;
    unsigned i;

    _Static_assert((FIT_SETS & (FIT_SETS - 1)) == 0, "FIT_SETS a power of two");
    for (i = 0; i < CANONICAL_POINTS * 4u * 4u; i++) {
        hash = (hash ^ p[i]) * 0x1B3u;
    }
    return hash % FIT_SETS;
}

// (the fits kept, fit_memo_keep, and their use, fit_memo_holds and fit_slot_holds: g_fit_unkept while
// projection_fit checks one)
static bool g_fit_unkept;
static bool fit_memo_on(void) {
    return g_draw_cuts && switched_on(SWITCH_NO_FIT_MEMO);
}

// A pass over the vertices of a draw that wrote the depth this frame with the same transform takes that draw's
// fit (fit-reuse, "fitreuseold" off; fit_writer_pass). A press_14 on the console (the a10 cutscene's ship): the hull's
// base pass (draw 1599926, z LEQUAL with a depth write) shared a fit made with the camera's slope at draw
// 1599921, draw 1599935 of the same transform missed it by more than NARROW_TOLERANCE, the fit was made again
// 2e-5 deeper, and the passes that shade the hull (z EQUAL, no depth write) got the new one: 30356 of their
// 30359 pixels failed z and the hull stayed as its base pass drew it, white. Also live on the host (a
// deterministic a10 cutscene run, set 14 s in), and the same run's press_02 and auto_01 (lightmaps and details over
// the walls, left bright)
static bool fit_reuse_on(void) {
    return switched_on3(SWITCH3_FIT_REUSE_OLD);
}

static uint32_t clip_key(const WlNv2aDraw *draw);
static bool pass_route_cpu(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw);
static void pass_route_note(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, unsigned way);

// the draw's key (clip_key's), made once while backend_draw_one draws it (key_draw: drawfixed; drawfixedold made it at
// each use)
static uint32_t draw_key(WlNv2aGx *gx, const WlNv2aDraw *draw) {
    if (gx->key_draw != draw) {
        gx->key = clip_key(draw);
        gx->key_draw = draw_fixed_on() ? draw : NULL;
    }
    return gx->key;
}

// The fit of a draw that wrote the depth this frame from the same vertices (clip_key) with the same transform
// (its signature), depth range, target and viewport, its slot in fit_writers (found true), else the slot a
// writer's fit would go to (NULL: the probes full of this frame's)
static struct FitWriter *fit_writer_find(WlNv2aGx *gx, const WlNv2aKelvin *k, uint32_t key, float depth_max,
                                         uint32_t target, bool *found) {
    struct FitWriter *free_slot = NULL;
    unsigned i;

    *found = false;
    for (i = 0; i < FIT_WRITER_PROBES; i++) {
        struct FitWriter *w = &gx->fit_writers[(key + i) % FIT_WRITERS];

        if (w->frame != gx->frame + 1u) {
            free_slot = free_slot != NULL ? free_slot : w;
            continue;
        }
        if (w->key == key && w->target == target && w->depth_max == depth_max &&
            memcmp(w->clip, gx->fit_sig, sizeof w->clip) == 0 &&
            memcmp(w->viewport, k->constants[WL_NV2A_CONSTANT_VIEWPORT_SCALE], sizeof w->viewport) == 0) {
            *found = true;
            return w;
        }
    }
    return free_slot;
}

// A draw's fit p after its transform's (projection_fit): a pass over the vertices of a draw that wrote the depth
// this frame with the same transform takes that draw's fit, the same numbers, so its z EQUAL or LEQUAL test
// meets the depth written (fit-reuse); a draw that writes the depth from vertices not seen notes its own.
// Counted (fits_writer, fits_writer_differ) with the switch on or off
static Projection fit_writer_pass(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, float depth_max,
                                  uint32_t target, Projection p) {
    struct FitWriter *w;
    bool test, writes, found;
    uint32_t key;

    if (!p.perspective || gx->fit_sig == NULL || draw->source != WL_NV2A_SOURCE_ARRAYS || draw->count == 0) {
        return p;
    }
    test = wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_TEST_ENABLE) != 0;
    writes = test && wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_MASK) != 0;
    key = draw_key(gx, draw);
    w = fit_writer_find(gx, k, key, depth_max, target, &found);
    // (a z EQUAL pass over a depth no draw of this frame wrote from its vertices: drawn with its transform's fit)
    if (!found && !writes && test && wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_FUNC) == WL_NV2A_FUNC_EQUAL) {
        gx->stats.fits_pass_alone++;
    }
    if (found) {
        gx->stats.fits_writer++;
        if (p.a != w->a || p.b != w->b) {
            gx->stats.fits_writer_differ += test && !writes ? 1u : 0u;
            if (fit_reuse_on()) {
                p.a = gx->fit_a = w->a;
                p.b = gx->fit_b = w->b;
            }
        }
        return p;
    }
    if (writes && w != NULL) {
        w->frame = gx->frame + 1u;
        w->key = key;
        w->target = target;
        w->depth_max = depth_max;
        memcpy(w->clip, gx->fit_sig, sizeof w->clip);
        memcpy(w->viewport, k->constants[WL_NV2A_CONSTANT_VIEWPORT_SCALE], sizeof w->viewport);
        w->a = p.a;
        w->b = p.b;
    }
    return p;
}

// The fit kept from the last draw (projection_fit) for this one: the same program and constants, so the
// same transform and signature (the canonical points' outputs are a function of them alone), its
// fit still the one in the signature's slot, the same depth range and target, in the same frame, and
// the camera's slope already what this draw would keep (the slope of that fit, this frame, this
// target and range: wl_nv2a_gx_slope_keep would write it as it is). A fit made with the camera's
// slope is never kept (it holds only as near as its own vertices), nor one that saw no vertex in
// front of the eye. The draw's vertices are then not run: they would find its fit shared (their
// depths a + b / w of the same transform).
static bool fit_memo_holds(WlNv2aGx *gx, const WlNv2aKelvin *k, float depth_max, uint32_t target) {
    const struct FitMemo *m = &gx->fit_memo;
    const WlXboxVshProgram *program = gx->pipeline.program;
    const WlNv2aGxSlope *s = &gx->slope;

    return m->valid && !g_fit_unkept && m->k == k && m->program == program && m->serial == program->serial &&
           m->constants == k->constants_generation && m->point_size == gx->pipeline.point_size &&
           m->depth_max == depth_max && m->target == target && m->frame == gx->frame && m->slot->made == m->made &&
           s->known && s->frame == gx->frame && s->target == target && s->depth_max == depth_max && s->b == m->b;
}

// The same for a draw of another program or constants whose transform has the signature of a fit
// shared or made by a draw of this frame (the signature is what tells a transform, the draws that
// share it share its fit): that draw's depth range, target and viewport (the program's mapping to
// the screen, which the signature's clip-space positions leave out), and the camera's slope already
// what this draw would keep.
static bool fit_slot_holds(const WlNv2aGx *gx, const WlNv2aKelvin *k, const struct FitSignature *slot,
                           float depth_max, uint32_t target) {
    const WlNv2aGxSlope *s = &gx->slope;

    return slot->held && !g_fit_unkept && slot->held_frame == gx->frame && slot->held_target == target &&
           slot->held_depth_max == depth_max && !slot->narrow &&
           memcmp(slot->held_viewport, k->constants[WL_NV2A_CONSTANT_VIEWPORT_SCALE], sizeof slot->held_viewport) == 0 &&
           s->known && s->frame == gx->frame && s->target == target && s->depth_max == depth_max && s->b == slot->b;
}

// the fit p of this draw, from its signature's slot, kept for the next draws (fit_memo_holds,
// fit_slot_holds)
static void fit_memo_keep(WlNv2aGx *gx, const WlNv2aKelvin *k, float depth_max, uint32_t target,
                          struct FitSignature *slot) {
    struct FitMemo *m = &gx->fit_memo;

    _Static_assert(WL_NV2A_CONSTANT_VIEWPORT_OFFSET == WL_NV2A_CONSTANT_VIEWPORT_SCALE + 1, "viewport constants");
    slot->held_frame = gx->frame;
    slot->held_target = target;
    slot->held_depth_max = depth_max;
    memcpy(slot->held_viewport, k->constants[WL_NV2A_CONSTANT_VIEWPORT_SCALE], sizeof slot->held_viewport);
    slot->held = true;

    m->k = k;
    m->program = gx->pipeline.program;
    m->serial = gx->pipeline.program->serial;
    m->constants = k->constants_generation;
    m->point_size = gx->pipeline.point_size;
    m->depth_max = depth_max;
    m->target = target;
    m->frame = gx->frame;
    m->slot = slot;
    m->made = slot->made;
    m->a = slot->a;
    m->b = slot->b;
    m->valid = fit_memo_on();
}

// The projection of a draw: a few of its vertices, for their w and depth (OpenCE-Wii's
// projection_fit). A program that captures its clip-space position (divides by w) is drawn through
// the perspective projection, its depth a + b / w; vertices all at w 1 are screen space.
//
// a and b come from vertices, and two draws of one camera give the same ones but for the rounding
// of their depths: enough for a pass drawn again over the same geometry with a depth test of
// LEQUAL or EQUAL and no depth write (a shadow or a light over a base pass) to fail on GX where it
// passes on the NV2A, in some frames and not others. So the fit is kept by the transform it was
// made for, and every draw of that transform uses it, the same numbers: the transform's signature
// is the clip-space positions the program gives four canonical inputs (every input register set
// to one point), compared bit for bit, which two draws share whatever their vertices when their
// programs compute the position alike from the same constants (two programs, a model and its
// shadow pass, among them: Halo's ring). A fit is made, for a transform not seen, from its
// draw's vertices and the canonical points (the two farthest apart in 1 / w, for the steadiest
// fit), or from the vertices alone where the points stray from them (a program whose depth is not
// a + b / w everywhere). The points that count are those within the depth range (between the near
// and far planes: what GX draws), the draw's first 24 of them among its first 128 vertices; a draw
// with none uses its transform's fit as it is.
//
// The fit a draw of this frame shared or made (not with the camera's slope) is kept for the next
// draws of its transform, whose vertices are then not run (fit_memo_holds: the last draw's program and
// constants; fit_slot_holds: its signature, from the canonical points): a10's draws 2.2 thousand
// instructions each (ppc-be), d40's skinned ones more. A cut ("nofitmemo"); WL_XB_FITVERIFY checks it.
static Projection projection_fit_full(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, float depth_max,
                                      uint32_t target);

static Projection projection_fit_memo(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw,
                                      float depth_max, uint32_t target);

// WL_XB_FITVERIFY: the draw's projection with the fits kept, then again from the backend's state before
// it without them (the one used), any difference told
static Projection projection_fit_verify(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw,
                                        float depth_max, uint32_t target) {
    static struct FitSignature signatures[FIT_SETS][FIT_WAYS];
    const WlNv2aGxSlope slope = gx->slope;
    const struct FitMemo memo = gx->fit_memo;
    const struct ProbeKey key = gx->fit_probe_key;
    const WlNv2aGxStats stats = gx->stats;
    const uint32_t use = gx->signature_use, made = gx->signature_made;
    const float fit_a = gx->fit_a, fit_b = gx->fit_b;
    WlNv2aGxSlope kept_slope;
    Projection kept, p;
    uint32_t used;
    bool shared, narrow;

    memcpy(signatures, gx->signatures, sizeof signatures);
    kept = projection_fit_memo(gx, k, draw, depth_max, target);
    shared = gx->last_shared;
    narrow = gx->last_narrow;
    kept_slope = gx->slope;
    used = gx->stats.fits_memo - stats.fits_memo;
    memcpy(gx->signatures, signatures, sizeof signatures);
    gx->slope = slope;
    gx->fit_memo = memo;
    gx->fit_probe_key = key;
    gx->stats = stats;
    gx->signature_use = use;
    gx->signature_made = made;
    gx->fit_a = fit_a;
    gx->fit_b = fit_b;
    g_fit_unkept = true;
    p = projection_fit_memo(gx, k, draw, depth_max, target);
    g_fit_unkept = false;
    gx->stats.fits_memo += used;
    if (kept.perspective != p.perspective || (p.perspective && (kept.a != p.a || kept.b != p.b)) ||
        shared != gx->last_shared || narrow != gx->last_narrow || memcmp(&kept_slope, &gx->slope, sizeof slope) != 0) {
        // (to stderr: the log has no sink under qemu-ppc)
        fprintf(stderr, "fit check: draw %u (%s) gave %d %.9g %.9g shared %d narrow %d, its vertices %d %.9g %.9g "
                        "shared %d narrow %d\n",
                (unsigned)gx->stats.draws, used ? "kept" : "made", kept.perspective, (double)kept.a,
                (double)kept.b, shared, narrow, p.perspective, (double)p.a, (double)p.b, gx->last_shared,
                gx->last_narrow);
    }
    return p;
}

static Projection projection_fit(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, float depth_max,
                                 uint32_t target) {
    Projection p;

    p = g_fit_verify ? projection_fit_verify(gx, k, draw, depth_max, target)
                     : projection_fit_memo(gx, k, draw, depth_max, target);
    return fit_writer_pass(gx, k, draw, depth_max, target, p);
}

static Projection projection_fit_memo(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw,
                                      float depth_max, uint32_t target) {
    Projection p = {false, gx->fit_a, gx->fit_b};

    gx->last_shared = false;
    gx->last_narrow = false;
    gx->fit_sig = NULL;
    // (a program that never converts its position to the screen leaves no clip-space position)
    if (gx->pipeline.program == NULL || !gx->pipeline.program->captures_clip) {
        gx->fit_memo.valid = false;
        return p;
    }
    // (the last draw's fit, when it is this one's)
    if (draw->count != 0 && fit_memo_holds(gx, k, depth_max, target)) {
        gx->signature_use++;
        gx->fit_memo.slot->used = gx->signature_use;
        p.perspective = true;
        p.a = gx->fit_a = gx->fit_memo.a;
        p.b = gx->fit_b = gx->fit_memo.b;
        gx->last_shared = true;
        gx->fit_sig = (const uint32_t (*)[4])gx->fit_memo.slot->clip;
        gx->stats.probes_kept++;
        gx->stats.fits_shared++;
        gx->stats.fits_memo++;
        return p;
    }
    gx->fit_memo.valid = false;
    return projection_fit_full(gx, k, draw, depth_max, target);
}

static Projection projection_fit_full(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, float depth_max,
                                      uint32_t target) {
    Projection p = {false, gx->fit_a, gx->fit_b};
    float inverse_w[FIT_PROBES + CANONICAL_POINTS], depth[FIT_PROBES + CANONICAL_POINTS];
    uint32_t clip[CANONICAL_POINTS][4];
    uint32_t probes = draw->count < FIT_SCAN ? draw->count : FIT_SCAN, v, n = 0, c, i, slot = 0, attributes, run;
    struct FitSignature *set;
    float near_w = 0.0f, far_w = 0.0f, a, b, d;
    bool all_w1 = true, in_front = false, enough = false, narrow = false;
    WlXboxVshOutput *outputs = gx->batch.outputs;
    WlNv2aFetchPlan fetch;
    uint32_t numbers[FIT_BATCH];

    attributes = wl_nv2a_pipeline_inputs(&gx->pipeline, WL_XBOX_VSH_LIVE_POSITION);
    // the transform's signature first (each canonical point in the input registers the position
    // reads, as the draw's fetch fills only those; kept from the last draw of the same program and
    // constants: probes_kept)
    if (!probes_kept(gx, &gx->fit_probe_key, k, WL_XBOX_VSH_LIVE_POSITION)) {
        for (i = 0; i < CANONICAL_POINTS; i++) {
            for (v = 0; v < WL_NV2A_ATTRIBS; v++) {
                if (attributes & (1u << v)) {
                    memcpy(gx->batch.inputs[i][v], canonical_points[i], sizeof gx->batch.inputs[i][v]);
                }
            }
        }
        wl_nv2a_pipeline_vertices(&gx->pipeline, k, (const float (*)[WL_NV2A_ATTRIBS][4])gx->batch.inputs,
                                  CANONICAL_POINTS, WL_XBOX_VSH_LIVE_POSITION, gx->fit_probe_out, &gx->batch.work);
        gx->fit_set_known = false;
    }
    for (i = 0; i < CANONICAL_POINTS; i++) {
        memcpy(clip[i], gx->fit_probe_out[i].clip, sizeof clip[i]);
    }
    memcpy(gx->fit_clip, clip, sizeof clip);
    gx->fit_sig = (const uint32_t (*)[4])gx->fit_clip;
    // (the set a function of the outputs alone: kept while they are, drawfixed)
    if (!gx->fit_set_known || !draw_fixed_on()) {
        gx->fit_set = signature_set(clip);
        gx->fit_set_known = true;
    }
    set = gx->signatures[gx->fit_set];
    // (a transform whose fit a draw of this frame shared or made: its vertices are not run, as for the
    // last draw's fit, fit_memo_holds)
    for (i = 0; i < FIT_WAYS && draw->count != 0 && fit_memo_on() && !g_fit_unkept; i++) {
        if (set[i].used != 0 && memcmp(set[i].clip, clip, sizeof clip) == 0) {
            if (fit_slot_holds(gx, k, &set[i], depth_max, target)) {
                gx->signature_use++;
                set[i].used = gx->signature_use;
                p.perspective = true;
                p.a = gx->fit_a = set[i].a;
                p.b = gx->fit_b = set[i].b;
                gx->last_shared = true;
                gx->stats.fits_shared++;
                gx->stats.fits_memo++;
                fit_memo_keep(gx, k, depth_max, target, &set[i]);
                return p;
            }
            break;
        }
    }
    // the vertices' positions, FIT_BATCH at a time (the program run for them together; the first run
    // FIT_ENOUGH, which are enough when they spread in depth)
    // (the fetch decided once for the draw, as the draw's own: wl_nv2a_draw_fetch_some's values)
    wl_nv2a_fetch_plan(draw, attributes, &fetch);
    wl_nv2a_fetch_constants(&fetch, k, gx->batch.inputs, FIT_BATCH);
    draw_prefetch(gx, &fetch, draw, 0, probes < FIT_ENOUGH ? probes : FIT_ENOUGH);
    for (v = 0; v < probes && n < FIT_PROBES && !enough; v += run) {
        run = v == 0 ? FIT_ENOUGH : FIT_BATCH;
        run = probes - v < run ? probes - v : run;
        for (i = 0; i < run; i++) {
            numbers[i] = v + i;
        }
        // (the next run's positions asked for while this one's are fetched and run)
        draw_prefetch(gx, &fetch, draw, v + run, probes - v - run < FIT_BATCH ? probes - v - run : FIT_BATCH);
        wl_nv2a_fetch_vertices(&fetch, draw, numbers, run, gx->batch.inputs);
        wl_nv2a_pipeline_vertices(&gx->pipeline, k, (const float (*)[WL_NV2A_ATTRIBS][4])gx->batch.inputs, run,
                                  WL_XBOX_VSH_LIVE_POSITION, outputs, &gx->batch.work);
        for (i = 0; i < run && n < FIT_PROBES; i++) {
            const WlXboxVshOutput *out = &outputs[i];

            if (!out->clip_captured) {
                wl_nv2a_fb(WL_NV2A_FB_GX_FIT_UNCLIPPED);
                return p;
            }
            p.perspective = true;
            if (!(out->clip[3] > 1.0e-4f)) {
                continue;
            }
            in_front = true;
            all_w1 = all_w1 && fabsf(out->clip[3] - 1.0f) < 1.0e-4f;
            d = out->position[2] / depth_max;
            // (a vertex beyond the near or the far plane: GX clips there, its depth is never drawn, and
            // near the eye the depth runs steep, so it is no measure of a fit)
            if (!(d >= 0.0f && d <= 1.0f)) {
                continue;
            }
            inverse_w[n] = 1.0f / out->clip[3];
            depth[n] = d;
            near_w = n == 0 || inverse_w[n] < near_w ? inverse_w[n] : near_w;
            far_w = n == 0 || inverse_w[n] > far_w ? inverse_w[n] : far_w;
            n++;
            // (enough to tell a projection and fit one: a few vertices spread in depth)
            if (n >= FIT_ENOUGH && far_w - near_w > 1.0e-3f * far_w) {
                enough = true;
                break;
            }
        }
    }
    if (!p.perspective) {
        return p;
    }
    if (in_front && all_w1 && !(far_w - near_w > 1.0e-6f * far_w)) {
        // (screen space: every vertex at w 1)
        p.perspective = false;
        return p;
    }
    // the canonical points' w and depth
    c = n;
    for (i = 0; i < CANONICAL_POINTS; i++) {
        const WlXboxVshOutput *out = &gx->fit_probe_out[i];

        d = out->position[2] / depth_max;
        if (out->clip[3] > 1.0e-4f && d >= 0.0f && d <= 1.0f) {
            inverse_w[c] = 1.0f / out->clip[3];
            depth[c] = d;
            c++;
        }
    }
    gx->signature_use++;
    for (i = 0; i < FIT_WAYS; i++) {
        if (set[i].used != 0 && memcmp(set[i].clip, clip, sizeof clip) == 0) {
            // (no vertex in front of the eye among those looked at: the transform's fit as it is)
            // (a fit made with the camera's slope, from vertices spanning little depth, only as near as it
            // was made: the loose tolerance would let it stand for a draw it does not fit)
            if (n == 0 || fit_error(set[i].a, set[i].b, inverse_w, depth, n) <=
                              (set[i].narrow ? NARROW_TOLERANCE : SIGNATURE_TOLERANCE)) {
                set[i].used = gx->signature_use;
                // (the camera's slope kept for this frame and target by a shared fit too, as most of a
                // frame's draws share theirs: when it holds for this draw's vertices spread in depth)
                if (enough && !set[i].narrow) {
                    wl_nv2a_gx_slope_keep(&gx->slope, set[i].a, set[i].b, inverse_w, depth, n, depth_max, gx->frame,
                                          target);
                }
                p.a = gx->fit_a = set[i].a;
                p.b = gx->fit_b = set[i].b;
                gx->last_shared = true;
                gx->last_narrow = set[i].narrow;
                gx->stats.fits_shared++;
                if (n != 0 && !set[i].narrow) {
                    fit_memo_keep(gx, k, depth_max, target, &set[i]);
                }
                return p;
            }
            // (the same signature, another projection: made again)
            slot = i;
            break;
        }
        if (set[i].used < set[slot].used) {
            slot = i;
        }
    }
    // a fit for a transform not seen: through the vertices and the canonical points, unless they
    // stray from the vertices; else through the vertices alone (with none in front of the eye, the
    // canonical points alone; with neither, the last fit). Through the vertices alone, the slope of
    // the camera's slope first, for vertices spanning too little depth, when it holds for them with an
    // offset of their own: a small or distant model (skinned characters, whose canonical
    // points stray) spans too little depth to set a slope (Halo's a10 captain: 1 / w over
    // 0.0916..0.0916), and one of its own, kept for its transform, put him in front of the bridge's
    // console in one frame and behind it in the next (its error over his body 4e-5, 700 of the
    // depth's steps). The camera's slope is that of the last fit here that held for vertices spread
    // in depth (never the canonical points' alone), in this frame or the last, target and depth range
    if (fit_two(inverse_w, depth, c, &a, &b) && fit_error(a, b, inverse_w, depth, n) <= FIT_TOLERANCE) {
        wl_nv2a_gx_slope_keep(&gx->slope, a, b, inverse_w, depth, n, depth_max, gx->frame, target);
    } else if (wl_nv2a_gx_slope_offset(&gx->slope, inverse_w, depth, n, depth_max, gx->frame, target, &a, &b)) {
        narrow = true;
    } else if (!fit_two(inverse_w, depth, n, &a, &b)) {
        wl_nv2a_fb(WL_NV2A_FB_GX_FIT_FAILED); // (the last fit's a, b)
        return p;
    }
    gx->stats.fits_made++;
    memcpy(set[slot].clip, clip, sizeof clip);
    set[slot].a = a;
    set[slot].b = b;
    set[slot].used = gx->signature_use;
    set[slot].narrow = narrow;
    set[slot].made = ++gx->signature_made;
    set[slot].held = false;
    gx->last_narrow = narrow;
    if (n != 0 && !narrow) {
        fit_memo_keep(gx, k, depth_max, target, &set[slot]);
    }
    p.a = gx->fit_a = a;
    p.b = gx->fit_b = b;
    return p;
}

// the polygon offset as OpenCE-Wii's projection_bias reads Direct3D's z bias: a negative bias in
// depth units pulls the draw toward the eye
static float projection_bias(const WlNv2aKelvin *k) {
    float offset;

    if (!wl_nv2a_k(k, WL_NV2A_K_SET_POLY_OFFSET_FILL_ENABLE)) {
        return 0.0f;
    }
    offset = wl_nv2a_kf(k, WL_NV2A_K_SET_POLYGON_OFFSET_BIAS);
    wl_nv2a_fb_n(WL_NV2A_FB_GX_OFFSET_POSITIVE, offset > 0.0f);
    wl_nv2a_fb_n(WL_NV2A_FB_GX_OFFSET_SCALE, wl_nv2a_kf(k, WL_NV2A_K_SET_POLYGON_OFFSET_SCALE_FACTOR) != 0.0f);
    return offset < 0.0f ? -offset : 0.0f;
}

// WlNv2aGxConfig.depth_check: the draw's fit p against its program's depth at each of its vertices
// in front of the eye and within the depth range (the program run again for them, FIT_BATCH at a
// time, as projection_fit runs it)
static void projection_check(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, const Projection *p,
                             float depth_max) {
    WlNv2aGxDepthCheck *c = &gx->depth_check;
    WlXboxVshOutput *outputs = gx->batch.outputs;
    WlNv2aFetchPlan fetch;
    uint32_t numbers[FIT_BATCH], v, i, run;

    memset(c, 0, sizeof *c);
    if (gx->pipeline.program == NULL || (p->perspective && !gx->pipeline.program->captures_clip)) {
        return;
    }
    c->perspective = p->perspective;
    c->made = !gx->last_shared;
    c->narrow = gx->last_narrow;
    wl_nv2a_fetch_plan(draw, wl_nv2a_pipeline_inputs(&gx->pipeline, WL_XBOX_VSH_LIVE_POSITION), &fetch);
    wl_nv2a_fetch_constants(&fetch, k, gx->batch.inputs, FIT_BATCH);
    for (v = 0; v < draw->count; v += run) {
        run = draw->count - v < FIT_BATCH ? draw->count - v : FIT_BATCH;
        for (i = 0; i < run; i++) {
            numbers[i] = v + i;
        }
        wl_nv2a_fetch_vertices(&fetch, draw, numbers, run, gx->batch.inputs);
        wl_nv2a_pipeline_vertices(&gx->pipeline, k, (const float (*)[WL_NV2A_ATTRIBS][4])gx->batch.inputs, run,
                                  WL_XBOX_VSH_LIVE_POSITION, outputs, &gx->batch.work);
        for (i = 0; i < run; i++) {
            const WlXboxVshOutput *out = &outputs[i];
            float d = out->position[2] / depth_max, error, moved;

            if (!p->perspective || !out->clip_captured) {
                // (a screen-space vertex: its depth as_depth's, clamped to the range)
                c->clamped += !(d >= 0.0f && d <= 1.0f);
                c->checked++;
                continue;
            }
            if (!(out->clip[3] > 1.0e-4f) || !(d >= 0.0f && d <= 1.0f)) {
                continue;
            }
            error = p->a + p->b / out->clip[3] - d;
            // (in w: the depth's error over its slope there, d depth / d w = -b / w^2)
            moved = p->b != 0.0f ? error * out->clip[3] * out->clip[3] / -p->b : 0.0f;
            if (fabsf(moved) > (c->nearer_w > c->farther_w ? c->nearer_w : c->farther_w)) {
                c->worst_w = out->clip[3];
            }
            c->nearer = -error > c->nearer ? -error : c->nearer;
            c->farther = error > c->farther ? error : c->farther;
            c->nearer_w = -moved > c->nearer_w ? -moved : c->nearer_w;
            c->farther_w = moved > c->farther_w ? moved : c->farther_w;
            c->checked++;
        }
    }
}

// a perspective draw's depth scale (projection_load): g_depth_scale where the depth window culls beyond the far
// plane (GX then clips there), else below 1 / a, so that GX clips nothing at the far plane
static float perspective_scale(bool window_cull, float a) {
    if (window_cull) {
        return g_depth_scale;
    }
    wl_nv2a_fb_n(WL_NV2A_FB_GX_DEPTH_SQUEEZED, a * g_depth_scale > 1.0f);
    return a * g_depth_scale > 1.0f ? 1.0f / a : g_depth_scale;
}

// whether the draw's depth window culls beyond its surface's far plane (depth_max: the depth buffer's largest
// value): cull on, clamp off (ZMIN_MAX_CONTROL, [xdk-kelvin]), CLIP_MAX the depth buffer's largest value. A top
// beyond it (a 16-bit depth buffer under 3911's 2^24 - 1) culls nothing GX could draw; one nearer is not held
// (GX clips at its depth 1 alone); the near side, CLIP_MIN 0, is GX's own near plane
static bool depth_window_culls(const WlNv2aKelvin *k, float depth_max) {
    float minimum, maximum;
    bool clamp;

    if (!switched_on3(SWITCH3_DEPTH_WINDOW_OLD) || !wl_nv2a_depth_window(k, &minimum, &maximum, &clamp) || clamp) {
        return false;
    }
    wl_nv2a_fb_n(WL_NV2A_FB_GX_DEPTH_WINDOW, minimum > 0.0f || (depth_max > 0.0f && maximum < depth_max * (1.0f - 1.0f / 262144.0f)));
    return depth_max > 0.0f && maximum <= depth_max * (1.0f + 1.0f / 262144.0f) &&
           maximum >= depth_max * (1.0f - 1.0f / 262144.0f);
}

void wl_nv2a_gx_projection_matrix(bool perspective, bool window_cull, float fit_a, float fit_b, float bias, float w,
                                  float h, float m[4][4]) {
    memset(m, 0, 16u * sizeof(float));
    if (perspective) {
        // x' = 2/W X + Z, y' = -2/H Y - Z, z' = (1 - a) Z + b, w' = -Z: (X, Y) = pixels times w, Z = -w,
        // with a and b scaled so the far plane clips nothing
        float scale = perspective_scale(window_cull, fit_a), a = fit_a * scale, b = fit_b * scale;

        m[0][0] = 2.0f / w;
        m[0][2] = 1.0f;
        m[1][1] = -2.0f / h;
        m[1][2] = -1.0f;
        m[2][2] = 1.0f - a;
        m[2][3] = b - fabsf(b) * bias * (1.0f / 16384.0f);
        m[3][2] = -1.0f;
    } else {
        m[0][0] = 2.0f / w;
        m[0][3] = -1.0f;
        m[1][1] = -2.0f / h;
        m[1][3] = 1.0f;
        // (the depth, z + 1, scaled as the perspective draws' are)
        m[2][2] = g_depth_scale;
        m[2][3] = g_depth_scale - 1.0f - bias * (1.0f / 16777216.0f);
        m[3][3] = 1.0f;
    }
}

static void projection_load(WlNv2aGx *gx, const WlNv2aKelvin *k, const Projection *p) {
    float bias = projection_bias(k), m[4][4], w = (float)gx->view_w, h = (float)gx->view_h;

    if (gx->projection_loaded && gx->loaded.perspective == p->perspective && gx->loaded_bias == bias &&
        gx->loaded_w == gx->view_w && gx->loaded_h == gx->view_h && gx->loaded_layer == gx->stencil_layer &&
        gx->loaded_window == gx->window_cull &&
        gx->loaded_w == gx->view_w && gx->loaded_h == gx->view_h &&
        (!p->perspective || (gx->loaded.a == p->a && gx->loaded.b == p->b))) {
        return;
    }
    wl_nv2a_gx_projection_matrix(p->perspective, gx->window_cull, p->a, p->b, bias, w, h, m);
    if (gx->stencil_layer != 0xFFu) {
        wl_nv2a_stencil_project((WlNv2aStencilLayer)gx->stencil_layer, m);
    }
    wl_gx_direct_projection((const float (*)[4])m, !p->perspective);
    memcpy(gx->clip_projection, m, sizeof m);
    gx->loaded_layer = gx->stencil_layer;
    gx->loaded = *p;
    gx->loaded_bias = bias;
    gx->loaded_window = gx->window_cull;
    gx->loaded_w = gx->view_w;
    gx->loaded_h = gx->view_h;
    gx->projection_loaded = true;
}

// a stage's texture coordinate as wl_nv2a_texcoord makes it, its texture's facts read once a draw
typedef struct StagePlan {
    const WlNv2aTexEntry *entry;
    bool sphere, projective, linear;
    // a sphere map's made by GX from the direction sent (sphere_xf_plan)
    bool sphere_xf;
    // a cube map made a light's spot (entry->layout.spot: its face), not a sphere map
    uint8_t spot;
    // a bumped reflection's lookup at the flat normal (DEPENDENT_REFLECT: R from coordinates 1 to 3)
    bool reflect;
    float to_s, to_t; // (a linear texture's texels to a fraction: 1 / its width, height)
} StagePlan;

typedef struct DrawPlan {
    unsigned live;
    // (to_sx, to_sy: 1 / sx and 1 / sy when sx and sy are powers of two, where a product is the
    // quotient to the bit; 0: divided)
    float sx, sy, to_sx, to_sy, depth_max;
    // where the vertices land is wanted (the pixel count's areas)
    bool landing;
    const float *scale, *offset;
    // the layout's colours (0..2), the colours the program gives (gx->channels), the texture
    // coordinates sent (bit n: stage n; the fog's), and a vertex's words
    unsigned colors, channels, texcoords, words;
    StagePlan stages[WL_NV2A_TEXTURES];
    // the stages whose coordinates are sent, in order; of them, the projective ones whose q varies
    // from vertex to vertex, sent as (s, t, q) for GX to divide at each pixel (after the position:
    // three words for one, nine for two or three), the others divided here
    unsigned stage_count, stage_list[WL_NV2A_TEXTURES];
    unsigned projected_count, projected_list[WL_GX_DIRECT_PROJECTED];
    // the stages (bit n: stage n) whose sphere map GX makes from the direction sent (sphere_xf_plan),
    // never beside projected ones
    unsigned sphere_xf;
    // the stages (bit n: stage n) GX's texgen makes from an input register the fused form sends once
    // (texgen_xf_plan; WL_XBOX_VSH_FUSED_STAGE_INPUT), and each one's register
    unsigned texgen_xf;
    unsigned char texgen_from[WL_NV2A_TEXTURES];
    // the transform unit's draw (NULL: the processor's)
    const struct XfPlan *xf;
    // the program's fused form for the draw (fused_known: decided; NULL: none)
    bool fused_known;
    const WlXboxVshFusedForm *fused;
    // d0's r, g and b lit by GX's transform unit from the normal the program's lit form sends
    // (skin_lit), and whether the draw could be (lit_wanted: the form the forms list asks for)
    bool lit, lit_wanted;
    // the dependent lookups made per vertex (gx->dependent, DEPENDENT_*): the processor's alone
    unsigned dependent;
} DrawPlan;

// ---- the transform unit's draws ----------------------------------------------------------------------
// A program whose outputs the draw reads are, for the draw's constants, affine functions of their
// inputs leaves its work to GX's transform unit: the position through a matrix (with the viewport and
// the samples folded in, so the eye vector is what vertices_pack makes, for the same projection), each
// texture coordinate through a generator from its one input (the vertex's coordinate sent as fetched,
// or its position), the colours a vertex input passed as it is, or a constant. The matrices come from
// the program run for five probe vertices (every input register (0, 0, 0, 0), (0, 0, 0, 1), (1, 0, 0,
// 1), (0, 1, 0, 1), (0, 0, 1, 1)): an output affine in its register r is then known everywhere r's w
// is 1. Not to the bit: the transform unit's arithmetic is its own.

enum { XF_MIN_VERTICES = 1 };

typedef struct XfPlan {
    // every live output the transform unit's (the program not run), or the position alone (the
    // program run for the others, which are sent as the processor makes them); world: the position
    // made from the world position the program's "w" form sends (world_xf_plan), not from v0
    bool full, world;
    float position[3][4];
    unsigned attributes; // the input registers fetched (bit n: v[n])
    // each colour: the input register passed as it is (-1: a constant, word)
    int color_source[2];
    uint32_t color_word[2];
    // each stage: its source register (WL_XBOX_VSH_INPUT_COUNT: the position, generated) and matrix
    unsigned stage_source[WL_NV2A_TEXTURES];
    float stage_matrix[WL_NV2A_TEXTURES][2][4];
    unsigned words;
    // the channels lit by GX from a normal (WlGxDirectLayout.lit: a colour affine in one input but
    // not passed as it is), the input register the normal is, and the light
    unsigned lit;
    unsigned normal_source;
    WlGxDirectLighting lighting;
} XfPlan;

static void stage_plan(StagePlan *s, const WlNv2aTexEntry *entry, unsigned stage_program) {
    memset(s, 0, sizeof *s);
    s->entry = entry;
    s->sphere = entry != NULL && entry->sphere;
    s->spot = s->sphere ? entry->layout.spot : 0;
    s->projective = stage_program == WL_NV2A_STAGE_2D_PROJECTIVE || stage_program == WL_NV2A_STAGE_3D_PROJECTIVE;
    s->linear = entry != NULL && entry->linear && entry->width != 0 && entry->height != 0;
    if (s->linear) {
        s->to_s = 1.0f / (float)entry->width;
        s->to_t = 1.0f / (float)entry->height;
    }
}

// a projective stage's coordinate for GX to divide at each pixel: (s, t, q) undivided, a linear
// texture's s and t to a fraction (the scale and the division commute)
static inline void stage_texcoord_projected(const StagePlan *s, const float t[4], float stq[3]) {
    if (s->spot) {
        // a spot's face as wl_nv2a_spot_coordinates reads it, (sc / ma + 1) / 2, undivided: ((sc + ma) /
        // 2, (tc + ma) / 2, ma). Off the face's side of the light, -1 (its dark edge) at a small q, so
        // a primitive that reaches behind darkens toward it
        float x = t[0], y = t[1], z = t[2], ma, sc, tc;

        switch (s->spot) {
        case 1: ma = x, sc = -z, tc = -y; break;
        case 2: ma = -x, sc = z, tc = -y; break;
        case 3: ma = y, sc = x, tc = z; break;
        case 4: ma = -y, sc = x, tc = -z; break;
        case 5: ma = z, sc = x, tc = -y; break;
        default: ma = -z, sc = -x, tc = -y; break;
        }
        if (!(ma > 1.0e-6f)) {
            float q = 1.0e-3f * (fabsf(x) + fabsf(y) + fabsf(z)) + 1.0e-12f;

            wl_nv2a_fb(WL_NV2A_FB_GX_SPOT_BEHIND);

            stq[0] = stq[1] = -q;
            stq[2] = q;
            return;
        }
        stq[0] = (sc + ma) * 0.5f;
        stq[1] = (tc + ma) * 0.5f;
        stq[2] = ma;
        return;
    }
    stq[0] = s->linear ? t[0] * s->to_s : t[0];
    stq[1] = s->linear ? t[1] * s->to_t : t[1];
    stq[2] = t[3];
}

static inline void stage_texcoord(const StagePlan *s, const float t[4], float st[2]) {
    if (s->sphere) {
        // (through a copy: `st` itself never goes to a call, so the caller keeps it in registers)
        float made[2];

        if (s->spot) {
            wl_nv2a_spot_coordinates(t, s->spot, made);
        } else if (g_draw_cuts) {
            wl_nv2a_sphere_coordinates_inline(t, made);
        } else {
            wl_nv2a_sphere_coordinates_double(t, made);
        }
        st[0] = made[0];
        st[1] = made[1];
        return;
    }
    st[0] = t[0];
    st[1] = t[1];
    if (s->projective && t[3] != 1.0f && fabsf(t[3]) > 1.0e-12f) {
        st[0] /= t[3];
        st[1] /= t[3];
    }
    if (s->linear) {
        st[0] *= s->to_s;
        st[1] *= s->to_t;
    }
}

// a float into a word's place, its bits: a float store (may_alias: the word is read as an integer
// after), not a trip through an integer register, which GCC makes of a memcpy (a store, a load and a
// store on PowerPC)
typedef float WordFloat __attribute__((may_alias));

static inline void put_float(uint32_t *word, float f) {
    *(WordFloat *)word = f;
}

// a texture coordinate's word sent as the program left it (stage_texcoord's st for a stage that
// is not a sphere map, projective or linear), its bits copied
static inline void put_bits(uint32_t *word, const float *f) {
    uint32_t bits;

    memcpy(&bits, f, sizeof bits);
    *word = bits;
}

// a bumped reflection at the flat normal (dependent_lookups): N, the rows' z (coordinates 1 to 3), and R, the
// eye (their w) reflected about it, 2 N (N.E) / (N.N) - E (NV_texture_shader, DOT_PRODUCT_REFLECT_CUBE_MAP);
// R is E's opposite where N is 0
static inline void dependent_vectors(const WlXboxVshOutput *v, float n[3], float r[3]) {
    float e[3], nn, ne;
    unsigned c;

    for (c = 0; c < 3; c++) {
        n[c] = v->t[1 + c][2];
        e[c] = v->t[1 + c][3];
    }
    nn = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
    ne = n[0] * e[0] + n[1] * e[1] + n[2] * e[2];
    ne = nn > 1.0e-20f ? 2.0f * ne / nn : 0.0f;
    for (c = 0; c < 3; c++) {
        r[c] = n[c] * ne - e[c];
    }
}

// the normalization cube map's texel at N, (N / |N| + 1) / 2, its alpha 1 (X8R8G8B8): colour 1's word
static uint32_t dependent_normal_word(const WlXboxVshOutput *v, const WlNv2aColorConstants *color_k) {
    float n[3], r[3], rgba[4], len;
    unsigned c;

    dependent_vectors(v, n, r);
    len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    len = len > 1.0e-10f ? 0.5f / len : 0.0f;
    for (c = 0; c < 3; c++) {
        rgba[c] = n[c] * len + 0.5f;
    }
    rgba[3] = 1.0f;
    return wl_nv2a_color_word_with(rgba, color_k);
}

// vertices_pack's positions: (x w, y w, -w) in pixels for a perspective vertex, else (x, y, depth);
// made inline for constant choices (mul_x, mul_y: the samples' sizes powers of two, to_sx and to_sy
// multiplied by; landing: where the vertices land kept)
static inline __attribute__((always_inline)) void positions_pack(const WlNv2aGx *gx, const DrawPlan *plan,
                                                                 unsigned runs, bool mul_x, bool mul_y,
                                                                 bool landing) {
    uint32_t *const *made = gx->batch.words_made; // (each vertex's words: its PackedVertex)
    const WlXboxVshOutput *o = gx->batch.outputs;
    const bool perspective = gx->projection.perspective;
    // (the arithmetic itself nv2a_fptrace.h's, which the trace's check makes again on the host)
    const WlNv2aPositionPack k = {plan->scale[0], plan->scale[1], plan->offset[0], plan->offset[1], plan->sx,
                                  plan->sy,       plan->to_sx,    plan->to_sy,     plan->depth_max, g_pixel_half};
    unsigned r;

    for (r = 0; r < runs; r++) {
        PackedVertex *out = (PackedVertex *)(void *)made[r];
        const WlXboxVshOutput *v = &o[r];
        float p[3];

        wl_nv2a_position_words(&k, v, perspective, mul_x, mul_y, p);
        if (!(perspective && v->clip_captured) && plan->depth_max > 0.0f) {
            // (a screen-space vertex's depth clamped to [0, 1] by wl_nv2a_depth_fraction, or a NaN made 0)
            float depth = v->position[2] / plan->depth_max;

            wl_nv2a_fb_n(WL_NV2A_FB_GX_SCREEN_DEPTH_BELOW, !(depth >= 0.0f));
            wl_nv2a_fb_n(WL_NV2A_FB_GX_SCREEN_DEPTH_ABOVE, depth > 1.0f);
        }
        put_float(&out->w[0], p[0]);
        put_float(&out->w[1], p[1]);
        put_float(&out->w[2], p[2]);
        if (landing) {
            // (only where they are read: a slot of the ring is the words alone, made_stride)
            if (perspective && v->clip_captured) {
                float cw = v->clip[3];

                out->x = cw != 0.0f ? p[0] / cw : 0.0f;
                out->y = cw != 0.0f ? p[1] / cw : 0.0f;
            } else {
                out->x = p[0];
                out->y = p[1];
            }
        }
    }
    WL_NV2A_FPTRACE(wl_nv2a_fptrace_positions(&k, o, perspective, mul_x, mul_y, made, runs)); // (nv2a_fptrace.h)
}

// the batch's vertices the program made (gx->batch.outputs[r] into the vertex at gx->batch.words_made[r]) as GX
// takes them (OpenCE-Wii's vertex_store), in the draw's layout, and where they land in EFB pixels.
// A word at a time for all of them (as the fetch takes an attribute): a word's place and the
// draw's choices for it are the same for every vertex, so each loop is made for its choices and
// keeps them in registers (a float store may alias the plan, which would otherwise be read again
// after each).
// a sphere map's direction for GX (sphere_xf_plan): d / |d| as the fused forms make it (one root of two
// steps, single precision), 0 for a direction too short or too long (GX's disc centre, as
// wl_nv2a_sphere_coordinates')
static inline void sphere_direction(const float t[4], float d[3]) {
    float across = t[0] * t[0] + t[1] * t[1], length2 = wl_nv2a_madd(t[2], t[2], across), root;

    if (!(length2 > 1.0e-24f && length2 <= 3.4028235e38f)) {
        d[0] = d[1] = d[2] = 0.0f;
        return;
    }
    root = wl_nv2a_sphere_root(length2, length2 * 0.5f);
    d[0] = t[0] * root;
    d[1] = t[1] * root;
    d[2] = t[2] * root;
}

static void vertices_pack(const WlNv2aGx *gx, const WlNv2aKelvin *k, const DrawPlan *plan, unsigned runs) {
    uint32_t *const *made = gx->batch.words_made; // (each vertex's words: its PackedVertex)
    const WlXboxVshOutput *o = gx->batch.outputs;
    const unsigned colors = plan->colors, channels = plan->channels, stage_count = plan->stage_count,
                   projected_count = plan->projected_count;
    unsigned i = 3, stage, r;

    if (plan->xf != NULL) {
        // (the transform unit's: the position as the vertex has it)
        for (r = 0; r < runs; r++) {
            uint32_t *w = made[r];
            const float *in = gx->batch.inputs[r][0];

            put_bits(&w[0], &in[0]);
            put_bits(&w[1], &in[1]);
            put_bits(&w[2], &in[2]);
        }
    } else {
        // (a loop made for the samples' usual power of two, each way of landing, so the choices are
        // not tested again at each vertex)
        if (plan->to_sx != 0.0f && plan->to_sy != 0.0f) {
            if (plan->landing) {
                positions_pack(gx, plan, runs, true, true, true);
            } else {
                positions_pack(gx, plan, runs, true, true, false);
            }
        } else {
            positions_pack(gx, plan, runs, plan->to_sx != 0.0f, plan->to_sy != 0.0f, plan->landing);
        }
    }
    if (projected_count != 0) {
        // (the projected coordinates first, as GX's normal, binormal and tangent)
        for (stage = 0; stage < projected_count; stage++, i += 3) {
            unsigned n = plan->projected_list[stage];
            const StagePlan *sp = &plan->stages[n];

            for (r = 0; r < runs; r++) {
                float stq[3];

                stage_texcoord_projected(sp, o[r].t[n], stq);
                put_float(&made[r][i], stq[0]);
                put_float(&made[r][i + 1], stq[1]);
                put_float(&made[r][i + 2], stq[2]);
            }
        }
        for (; projected_count > 1u && stage < WL_GX_DIRECT_PROJECTED; stage++, i += 3) {
            for (r = 0; r < runs; r++) {
                made[r][i] = made[r][i + 1] = made[r][i + 2] = 0;
            }
        }
    } else if (plan->sphere_xf != 0) {
        // (the sphere maps GX makes: each one's direction of unit length, in the same places)
        unsigned sent = 0;

        for (stage = 0; stage < stage_count; stage++) {
            unsigned n = plan->stage_list[stage];

            if (!(plan->sphere_xf & (1u << n))) {
                continue;
            }
            for (r = 0; r < runs; r++) {
                float d[3];

                sphere_direction(o[r].t[n], d);
                put_float(&made[r][i], d[0]);
                put_float(&made[r][i + 1], d[1]);
                put_float(&made[r][i + 2], d[2]);
            }
            i += 3;
            sent++;
        }
        for (; sent > 1u && sent < WL_GX_DIRECT_PROJECTED; sent++, i += 3) {
            for (r = 0; r < runs; r++) {
                made[r][i] = made[r][i + 1] = made[r][i + 2] = 0;
            }
        }
    }
    if (colors != 0) {
        const WlNv2aColorConstants color_k = wl_nv2a_color_constants();
        unsigned c;

        for (c = 0; c < colors; c++, i++) {
            if (c == 1u && (plan->dependent & DEPENDENT_NORMAL)) {
                for (r = 0; r < runs; r++) {
                    made[r][i] = dependent_normal_word(&o[r], &color_k);
                }
                continue;
            }
            if (channels & (1u << c)) {
                size_t from = c == 0 ? offsetof(WlXboxVshOutput, d0) : offsetof(WlXboxVshOutput, d1);

#if WL_NV2A_COLOR_PAIRED
                if (switched_on(SWITCH_NO_PAIRED_COLOR)) {
                    const bool gqr_old = !switched_on3(SWITCH3_GQR_SAVE_OLD);
                    WlNv2aGqrSaved gqr = {0u, 0u};

                    if (gqr_old) {
                        gqr = wl_nv2a_gqr_save_set();
                    }
                    wl_nv2a_color_words_paired((const char *)o + from, (uint32_t)sizeof o[0], (void *const *)made,
                                               (uint32_t)(offsetof(PackedVertex, w) + i * sizeof(uint32_t)), runs);
                    if (gqr_old) {
                        wl_nv2a_gqr_set(gqr.gqr6, gqr.gqr7);
                    }
                    WL_NV2A_FPTRACE(wl_nv2a_fptrace_colors(WL_NV2A_FPTRACE_COLOR_PAIRED, (const char *)o + from, sizeof o[0], made, i, runs));
                    continue;
                }
#endif
                for (r = 0; r < runs; r++) {
                    made[r][i] = wl_nv2a_color_word_with((const float *)((const char *)&o[r] + from), &color_k);
                }
                WL_NV2A_FPTRACE(wl_nv2a_fptrace_colors(WL_NV2A_FPTRACE_COLOR_PLAIN, (const char *)o + from, sizeof o[0], made, i, runs));
            } else {
                for (r = 0; r < runs; r++) {
                    made[r][i] = 0u;
                }
            }
        }
    }
    for (stage = 0; stage < stage_count; stage++, i += 2) {
        unsigned n = plan->stage_list[stage];
        const StagePlan *sp = &plan->stages[n];

        if (sp->sphere_xf) {
            i -= 2;
        } else if (sp->reflect) {
            // (R's sphere-map coordinate, as a cube map made a sphere map is read: dependent_lookups)
            for (r = 0; r < runs; r++) {
                float nv[3], rv[3], st[2];

                dependent_vectors(&o[r], nv, rv);
                if (g_draw_cuts) {
                    wl_nv2a_sphere_coordinates_inline(rv, st);
                } else {
                    wl_nv2a_sphere_coordinates_double(rv, st);
                }
                put_float(&made[r][i], st[0]);
                put_float(&made[r][i + 1], st[1]);
            }
        } else if (sp->sphere && !sp->spot && g_draw_cuts) {
            // (stage_texcoord's, inline: its constants kept in registers from vertex to vertex)
            for (r = 0; r < runs; r++) {
                float st[2];

                wl_nv2a_sphere_coordinates_inline(o[r].t[n], st);
                put_float(&made[r][i], st[0]);
                put_float(&made[r][i + 1], st[1]);
            }
        } else if (sp->sphere) {
            for (r = 0; r < runs; r++) {
                float st[2];

                stage_texcoord(sp, o[r].t[n], st);
                put_float(&made[r][i], st[0]);
                put_float(&made[r][i + 1], st[1]);
            }
        } else if (sp->projective) {
            // (stage_texcoord's, its choices read once)
            const bool linear = sp->linear;
            const float to_s = sp->to_s, to_t = sp->to_t;

            for (r = 0; r < runs; r++) {
                const float *t = o[r].t[n];
                float s0 = t[0], s1 = t[1], q = t[3];

                if (q != 1.0f && fabsf(q) > 1.0e-12f) {
                    s0 /= q;
                    s1 /= q;
                }
                if (linear) {
                    s0 *= to_s;
                    s1 *= to_t;
                }
                put_float(&made[r][i], s0);
                put_float(&made[r][i + 1], s1);
            }
        } else if (sp->linear) {
            const float to_s = sp->to_s, to_t = sp->to_t;

            for (r = 0; r < runs; r++) {
                put_float(&made[r][i], o[r].t[n][0] * to_s);
                put_float(&made[r][i + 1], o[r].t[n][1] * to_t);
            }
        } else {
            // (as the program left them)
            for (r = 0; r < runs; r++) {
                put_bits(&made[r][i], &o[r].t[n][0]);
                put_bits(&made[r][i + 1], &o[r].t[n][1]);
            }
        }
    }
    if (plan->texcoords & (1u << WL_XBOX_PSH_FOG_TEXCOORD)) {
        for (r = 0; r < runs; r++) {
            put_float(&made[r][i], wl_gx_ramp_coordinate(wl_nv2a_fog_factor(k, o[r].fog)));
        }
    }
}

// a vertex for the transform unit: its position and the stages' sources as fetched, the colours
static void vertex_pack_xf(const DrawPlan *plan, const float (*inputs)[4], PackedVertex *out) {
    const XfPlan *xf = plan->xf;
    unsigned stage, i = 3, c;

    put_float(&out->w[0], inputs[0][0]);
    put_float(&out->w[1], inputs[0][1]);
    put_float(&out->w[2], inputs[0][2]);
    if (xf->lit != 0) {
        put_float(&out->w[i++], inputs[xf->normal_source][0]);
        put_float(&out->w[i++], inputs[xf->normal_source][1]);
        put_float(&out->w[i++], inputs[xf->normal_source][2]);
    }
    for (c = 0; c < plan->colors; c++) {
        out->w[i++] = xf->color_source[c] < 0 ? xf->color_word[c] : wl_nv2a_color_word(inputs[xf->color_source[c]]);
    }
    for (stage = 0; stage < plan->stage_count; stage++) {
        unsigned source = xf->stage_source[plan->stage_list[stage]];

        if (source < WL_XBOX_VSH_INPUT_COUNT) {
            put_float(&out->w[i++], inputs[source][0]);
            put_float(&out->w[i++], inputs[source][1]);
        }
    }
    if (plan->landing) {
        out->x = out->y = 0.0f;
    }
}

// the batch's vertex n (its words' first member)
static inline const PackedVertex *batch_vertex(const WlNv2aGx *gx, unsigned n) {
    return (const PackedVertex *)(const void *)gx->batch.words[n];
}

// vertices first .. first + count - 1 of a draw (count at most WL_XBOX_VSH_BATCH) as GX takes them:
// gx->batch.words[n] (batch_vertex). An indexed draw's vertex kept by its index (the memo) is not made again; the
// others are fetched (the inputs the program reads alone) and run through the program together, and
// their vertices made into the memo (or, where another index of the batch holds the slot, here).
// A vertex is a function of its index, so each is the same whatever the memo held. The draw's first
// batch (`layout` not NULL) first decides its projected coordinates (projected_plan): true when the
// plan and the layout changed, which is then to be set again.
static bool projected_plan(WlNv2aGx *gx, DrawPlan *plan, WlGxDirectLayout *layout, unsigned runs);
static bool projected_possible(WlNv2aGx *gx, const DrawPlan *plan);

// ---- fused batches -------------------------------------------------------------------------------
// A program compiled ahead of time for the Wii may have fused forms (WlXboxVshFusedProc): its batch
// reads the vertex arrays, runs the program and writes the vertices' words in one loop, for one form
// of the arrays and of the layout (WlXboxVshFusedKey), which vertices_pack's words to the same bits
// (the colours to a byte as the Gekko's quantized store makes it: below 0 or a NaN 0, else the value
// cut down, which is what wl_nv2a_color_byte does). The draw's form is found once, at its first batch
// that may run fused (not the first when a coordinate may be projected: projected_plan reads the
// program's outputs).

// the draw's form as the key the forms are found by; false when it has none (a way vertices_pack takes
// that no fused batch writes)
static bool fused_key(const WlNv2aGx *gx, const DrawPlan *plan, WlXboxVshFusedKey *key) {
    const WlNv2aFetchPlan *fetch = &gx->fetch;
    unsigned n;

    memset(key, 0, sizeof *key);
    // (the transform unit's position, the program run for the rest: WL_XBOX_VSH_FUSED_XF, v0 sent as fetched)
    if ((plan->xf != NULL && (plan->xf->full || gx->cfg.no_fused_xf)) ||
        (plan->xf == NULL && (plan->landing || plan->to_sx == 0.0f || plan->to_sy == 0.0f)) ||
        (plan->texcoords & (1u << WL_XBOX_PSH_FOG_TEXCOORD)) || fetch->source == WL_NV2A_SOURCE_IMMEDIATE ||
        plan->stage_count + plan->projected_count > 4u || plan->colors > 2u || plan->dependent != 0) {
        return false;
    }
    key->live = (unsigned short)(plan->xf != NULL ? plan->live & ~(unsigned)WL_XBOX_VSH_LIVE_POSITION : plan->live);
    // (the coordinates GX makes from an input: not the program's)
    key->live &= (unsigned short)~((plan->texgen_xf & 0xFu) * (unsigned)WL_XBOX_VSH_LIVE_T0);
    key->lit = (plan->xf == NULL || plan->xf->world) && plan->lit ? 1u : 0u;
    key->perspective = plan->xf == NULL   ? gx->projection.perspective
                       : plan->xf->world ? WL_XBOX_VSH_FUSED_WORLD
                                         : WL_XBOX_VSH_FUSED_XF;
    key->colors = (unsigned char)plan->colors;
    key->channels = (unsigned char)(plan->channels & ((1u << plan->colors) - 1u));
    // (the projected coordinates first, as vertices_pack writes them: WL_XBOX_VSH_FUSED_STAGE_PROJECTED)
    for (n = 0; n < plan->projected_count; n++) {
        const StagePlan *sp = &plan->stages[plan->projected_list[n]];

        if (sp->spot || plan->projected_list[n] > 3u) {
            return false;
        }
        key->stages[key->stage_count++] =
            (unsigned char)(plan->projected_list[n] | (sp->linear ? (unsigned)WL_XBOX_VSH_FUSED_STAGE_PROJECTED_LINEAR
                                                                  : (unsigned)WL_XBOX_VSH_FUSED_STAGE_PROJECTED)
                                                          << 2);
    }
    for (n = 0; n < plan->stage_count; n++) {
        const StagePlan *sp = &plan->stages[plan->stage_list[n]];
        unsigned kind = (plan->texgen_xf & (1u << plan->stage_list[n])) ? WL_XBOX_VSH_FUSED_STAGE_INPUT
                        : sp->sphere_xf  ? WL_XBOX_VSH_FUSED_STAGE_SPHERE_XF
                        : sp->sphere     ? WL_XBOX_VSH_FUSED_STAGE_SPHERE
                        : sp->projective ? (sp->linear ? WL_XBOX_VSH_FUSED_STAGE_PROJECTIVE_LINEAR
                                                       : WL_XBOX_VSH_FUSED_STAGE_PROJECTIVE)
                        : sp->linear     ? WL_XBOX_VSH_FUSED_STAGE_LINEAR
                                         : WL_XBOX_VSH_FUSED_STAGE_PLAIN;

        if (sp->spot || plan->stage_list[n] > 3u) {
            return false;
        }
        key->stages[key->stage_count++] = (unsigned char)(plan->stage_list[n] | kind << 2);
    }
    for (n = 0; n < fetch->count; n++) {
        unsigned format = wl_nv2a_fetch_fused_format(fetch, n);

        if (format == WL_XBOX_VSH_FUSED_FORMATS || fetch->streamed[n].attribute >= 16u) {
            return false;
        }
        key->format[fetch->streamed[n].attribute] = (unsigned char)format;
    }
    // (one stride for every array: fused_find takes a form without it too)
    key->interleaved = fetch->count > 1u ? 1u : 0u;
    for (n = 1; n < fetch->count; n++) {
        if (fetch->streamed[n].stride != fetch->streamed[0].stride) {
            key->interleaved = 0;
        }
    }
    return true;
}

// the program's fused form for the key (NULL: none); an interleaved draw's, else one that is not
static const WlXboxVshFusedForm *fused_find(const WlXboxVshProgram *program, WlXboxVshFusedKey *key) {
    unsigned n;

    for (;;) {
        for (n = 0; n < program->native_fused_count; n++) {
            if (memcmp(&program->native_fused[n].key, key, sizeof *key) == 0) {
                return &program->native_fused[n];
            }
        }
        if (!key->interleaved) {
            return NULL;
        }
        key->interleaved = 0;
    }
}

// the draw's fused form (NULL: none), and the fused batches' state for it
// (vshtouch) the line a fused form asks for at each vertex (WlXboxVshFused's touch_step and touch_last): the next
// vertex's last byte in the array of the form's first input, from the fetch's prefetch area holding that input
// (those of one stride whose bytes lie within one: a vertex's, wl_nv2a_fetch_plan), else the input's own first
// byte; vshtouchold: the step 0, the vertex's own line again. The element after a batch's last is its last
// (vertices_make), so the last vertex asks for a line it has read
static void fused_touch_plan(WlNv2aGx *gx, const WlXboxVshFusedKey *key) {
    WlXboxVshFused *f = &gx->fused;
    const WlNv2aFetchPlan *fetch = &gx->fetch;
    unsigned n, a;

    f->touch_step = 0;
    f->touch_last = 0;
    if (!switched_on4(SWITCH4_VSH_TOUCH_OLD)) {
        return;
    }
    for (n = 0; n < 16 && key->format[n] == WL_XBOX_VSH_FUSED_NONE; n++) {
    }
    if (n == 16 || f->data[n] == NULL) {
        return;
    }
    f->touch_step = 4;
    for (a = 0; a < fetch->prefetch_count; a++) {
        const uint8_t *lo = fetch->prefetch[a].data;

        if (fetch->prefetch[a].stride == f->stride[n] && f->data[n] >= lo &&
            f->data[n] <= lo + fetch->prefetch[a].last) {
            f->touch_last = (int32_t)(lo + fetch->prefetch[a].last - f->data[n]);
            return;
        }
    }
}

static const WlXboxVshFusedForm *fused_form(WlNv2aGx *gx, const DrawPlan *plan) {
    const WlXboxVshProgram *program = gx->pipeline.program;
    const WlNv2aFetchPlan *fetch = &gx->fetch;
    WlXboxVshFused *f = &gx->fused;
    WlXboxVshFusedKey key;
    const WlXboxVshFusedForm *form = NULL;
    unsigned n, c;

    if (gx->cfg.no_fused || program == NULL || (program->native_fused_count == 0 && gx->cfg.fused_seen == NULL) ||
        !fused_key(gx, plan, &key)) {
        return NULL;
    }
    form = fused_find(program, &key);
    if (form == NULL) {
        return NULL;
    }
    {
        static const float pack[WL_XBOX_VSH_FUSED_PACK] = {
            [WL_XBOX_VSH_FUSED_HALF] = 0.5f,          [WL_XBOX_VSH_FUSED_HALF + 1] = 0.5f,
            [WL_XBOX_VSH_FUSED_255] = 255.0f,         [WL_XBOX_VSH_FUSED_255 + 1] = 255.0f,
            [WL_XBOX_VSH_FUSED_DEPTH + 1] = 1.0f,     [WL_XBOX_VSH_FUSED_TINY] = 1.0e-12f,
            [WL_XBOX_VSH_FUSED_SHORT] = 1.0f / 32767.0f, [WL_XBOX_VSH_FUSED_SHORT + 1] = 1.0f / 32767.0f,
            [WL_XBOX_VSH_FUSED_NEGATIVE] = -1.0f,     [WL_XBOX_VSH_FUSED_NEGATIVE + 1] = -1.0f,
            [WL_XBOX_VSH_FUSED_BYTE] = 1.0f / 255.0f, [WL_XBOX_VSH_FUSED_BYTE + 1] = 1.0f / 255.0f,
            [WL_XBOX_VSH_FUSED_EDGE] = 0.5f,          [WL_XBOX_VSH_FUSED_EDGE + 1] = 1.0f,
            [WL_XBOX_VSH_FUSED_ONES] = 1.0f,          [WL_XBOX_VSH_FUSED_ONES + 1] = 1.0f};
        static const double sphere[WL_XBOX_VSH_FUSED_SPHERE] = {1.0e-24, 1.0e76, 1.5, 0.5, 2.5e-13, 2.0};

        memcpy(f->pack, pack, sizeof pack);
        memcpy(f->sphere, sphere, sizeof sphere);
    }
    // (the viewport's scale and offset in samples: to_sx and to_sy are powers of two, the products exact)
    f->pack[WL_XBOX_VSH_FUSED_SCALE] = plan->scale[0] * plan->to_sx;
    f->pack[WL_XBOX_VSH_FUSED_SCALE + 1] = plan->scale[1] * plan->to_sy;
    f->pack[WL_XBOX_VSH_FUSED_OFFSET] = plan->offset[0] * plan->to_sx;
    f->pack[WL_XBOX_VSH_FUSED_OFFSET + 1] = plan->offset[1] * plan->to_sy;
    f->pack[WL_XBOX_VSH_FUSED_PIXEL] = f->pack[WL_XBOX_VSH_FUSED_PIXEL + 1] = g_pixel_half;
    f->pack[WL_XBOX_VSH_FUSED_TO_SAMPLES] = plan->to_sx;
    f->pack[WL_XBOX_VSH_FUSED_TO_SAMPLES + 1] = plan->to_sy;
    // (as_depth's z / depth_max, or z itself: z / 1)
    f->pack[WL_XBOX_VSH_FUSED_DEPTH] = plan->depth_max > 0.0f ? plan->depth_max : 1.0f;
    for (n = 0; n < 4; n++) {
        const StagePlan *sp = &plan->stages[n];

        f->pack[WL_XBOX_VSH_FUSED_TO_TEXELS + 2 * n] = sp->linear ? sp->to_s : 1.0f;
        f->pack[WL_XBOX_VSH_FUSED_TO_TEXELS + 2 * n + 1] = sp->linear ? sp->to_t : 1.0f;
    }
    // (the inputs' start values: the current values the fetch wrote into every run's, and (0, 0, 0, 1)
    // under an array's components)
    for (n = 0; n < 16; n++) {
        for (c = 0; c < 4; c++) {
            f->inputs[0][n][c] = f->inputs[1][n][c] = key.format[n] != WL_XBOX_VSH_FUSED_NONE ? (c == 3 ? 1.0f : 0.0f)
                                                                                              : gx->batch.inputs[0][n][c];
        }
        f->data[n] = NULL;
        f->stride[n] = 0;
    }
    for (n = 0; n < fetch->count; n++) {
        f->data[fetch->streamed[n].attribute] = fetch->streamed[n].data;
        f->stride[fetch->streamed[n].attribute] = fetch->streamed[n].stride;
    }
    wl_nv2a_fetch_tables(&f->byte_float, &f->cmp11, &f->cmp10);
    fused_touch_plan(gx, &key);
    return form;
}

// the draw's fused form, found at its first batch that may run fused (NULL: the general way)
static const WlXboxVshFusedForm *fused_for(WlNv2aGx *gx, DrawPlan *plan, const WlGxDirectLayout *layout,
                                           unsigned runs) {
    if (!plan->fused_known) {
        if (layout != NULL && projected_possible(gx, plan)) {
            return NULL;
        }
        plan->fused_known = true;
        plan->fused = fused_form(gx, plan);
    }
    if (gx->cfg.fused_seen != NULL && gx->pipeline.program != NULL) {
        WlXboxVshFusedKey key;

        if (plan->fused != NULL) {
            gx->cfg.fused_seen(gx->cfg.fused_user, gx->pipeline.program->hash, &plan->fused->key, runs, true);
        } else if (!gx->cfg.no_fused && fused_key(gx, plan, &key)) {
            key.lit = plan->lit_wanted ? 1u : 0u;
            gx->cfg.fused_seen(gx->cfg.fused_user, gx->pipeline.program->hash, &key, runs, false);
        }
    }
    return plan->fused;
}

#ifdef WL_XBOX_FUSED_CHECK
// (a build with WL_XBOX_FUSED_CHECK: each fused batch run the general way too, and the first word
// that differs in a draw logged with the vertex's inputs, FUSED_CHECK_LINES lines a run at most; the
// fused words are kept, so the picture is the fused build's)
enum { FUSED_CHECK_LINES = 48 };

// an array's element size as the fused form reads it (0: none)
static unsigned fused_check_bytes(unsigned format) {
    return format >= WL_XBOX_VSH_FUSED_F1 && format <= WL_XBOX_VSH_FUSED_F4 ? 4u * (format - WL_XBOX_VSH_FUSED_F1 + 1u)
           : format == WL_XBOX_VSH_FUSED_D3DCOLOR || format == WL_XBOX_VSH_FUSED_CMP ? 4u
           : format >= WL_XBOX_VSH_FUSED_S1 && format < WL_XBOX_VSH_FUSED_UB       ? 2u * (format - WL_XBOX_VSH_FUSED_S1 + 1u)
           : format >= WL_XBOX_VSH_FUSED_UB && format < WL_XBOX_VSH_FUSED_S32K    ? format - WL_XBOX_VSH_FUSED_UB + 1u
           : format >= WL_XBOX_VSH_FUSED_S32K && format < WL_XBOX_VSH_FUSED_FORMATS ? 2u * (format - WL_XBOX_VSH_FUSED_S32K + 1u)
                                                                                   : 0u;
}

static void fused_check(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, DrawPlan *plan, unsigned runs,
                        const WlXboxVshFusedForm *form) {
    static PackedVertex fused[WL_XBOX_VSH_BATCH];
    static unsigned lines, checked, differing;
    static uint32_t logged_stamp;
    const WlXboxVshProgram *program = gx->pipeline.program;
    const WlNv2aFetchPlan *fetch = &gx->fetch;
    const unsigned words = 3u + plan->colors + 2u * plan->stage_count;
    unsigned r, n, w;

    // (a lit form's words are not the general path's: its normal, d0's alpha alone; nor a "w" form's)
    if (plan->lit || (plan->xf != NULL && plan->xf->world) || plan->texgen_xf != 0) {
        return;
    }
    // (the draw's words alone: a slot of the ring holds no more, made_stride)
    for (r = 0; r < runs; r++) {
        if (gx->made.ring_on) {
            gx->batch.run_vertices[r] = (PackedVertex *)(void *)gx->batch.words_made[r];
        }
        memcpy(fused[r].w, gx->batch.run_vertices[r]->w, 4u * plan->words);
    }
    wl_nv2a_fetch_elements(&gx->fetch, draw, gx->batch.elements, runs, gx->batch.inputs);
    wl_nv2a_pipeline_vertices(&gx->pipeline, k, (const float (*)[WL_NV2A_ATTRIBS][4])gx->batch.inputs, runs,
                              plan->live, gx->batch.outputs, &gx->batch.work);
    vertices_pack(gx, k, plan, runs);
    checked += runs;
    for (r = 0; r < runs; r++) {
        uint32_t *general = gx->batch.run_vertices[r]->w;
        unsigned first = words, count = 0;

        for (w = 0; w < words; w++) {
            if (fused[r].w[w] != general[w]) {
                first = first < w ? first : w;
                count++;
            }
        }
        if (count != 0) {
            differing++;
        }
        if (count != 0 && logged_stamp != gx->memo_stamp && lines + 3u <= FUSED_CHECK_LINES) {
            char text[400];
            size_t at = 0;

            logged_stamp = gx->memo_stamp;
            lines += 3u;
            for (w = first; w < words; w++) {
                if (fused[r].w[w] != general[w]) {
                    at += (size_t)snprintf(text + at, sizeof text - at, " w%u %08x/%08x", w, fused[r].w[w], general[w]);
                }
            }
            WL_LOG_W(TAG,
                     "fused check: program %08lx form %u live %03x element %u (%u of %u vertices differ so "
                     "far); words fused/general:%s",
                     program->hash, (unsigned)(form - program->native_fused), plan->live,
                     (unsigned)gx->batch.elements[r], differing, checked, text);
            at = 0;
            for (n = 0; n < fetch->count && at < sizeof text - 48u; n++) {
                unsigned bytes = fused_check_bytes(wl_nv2a_fetch_fused_format(fetch, n)), b;
                const uint8_t *p = fetch->streamed[n].data + (size_t)fetch->streamed[n].stride * gx->batch.elements[r];

                at += (size_t)snprintf(text + at, sizeof text - at, " v%u", (unsigned)fetch->streamed[n].attribute);
                for (b = 0; b < bytes && at < sizeof text - 4u; b++) {
                    at += (size_t)snprintf(text + at, sizeof text - at, "%s%02x", b % 4u ? "" : " ", p[b]);
                }
            }
            WL_LOG_W(TAG, "fused check:  arrays%s", text);
            at = 0;
            for (n = 0; n < fetch->count && at < sizeof text - 64u; n++) {
                const float *v = gx->batch.inputs[r][fetch->streamed[n].attribute];

                at += (size_t)snprintf(text + at, sizeof text - at, " v%u %g %g %g %g",
                                       (unsigned)fetch->streamed[n].attribute, (double)v[0], (double)v[1],
                                       (double)v[2], (double)v[3]);
            }
            WL_LOG_W(TAG, "fused check:  inputs%s", text);
        }
        memcpy(gx->batch.run_vertices[r]->w, fused[r].w, 4u * plan->words);
    }
}
#endif

// GX's vertex cache emptied (GX_InvVtxCache on the Wii), counted: the vertex arrays' (a new array where an old one
// was) and the made ring's (made_place)
static void vc_invalidate(WlNv2aGx *gx) {
    gx->stats.vc_invalidates++;
    wl_gx_direct_arrays_changed();
}

// ---- made vertices read by index ---------------------------------------------------------------
// An indexed draw sends each vertex once for each time its index comes: a strip's or a list's
// vertices about 1.7 times each, 16 to 20 words each time. Its vertices made into the ring
// (gx->made) are read by GX at an index of their own instead (wl_gx_direct_array_words: each
// attribute's array the slots' words at its place), written once, each repeat two bytes an
// attribute. A draw takes slots from `pos` on for at most its vertices and, a batch, those up to the
// next 32-byte line (one, or two or three for slots under 32 bytes: made_spare; a batch's first
// vertex starts a line: GX may have read the line before it, written back with its batch, into its
// vertex cache); its slots stay its own until GX is past it. The ring's chunks are
// written again only once GX is past the fence (wl_gx_fence) sent when the writing left them. GX's
// vertex cache is not emptied for them (made_place: a chunk is entered again only after the rest of
// the ring was read, which leaves the 8 KB cache none of its lines). The switch "nomadeindex" (WL_XB_NOMADEINDEX) sends
// every vertex's words. A slot is as long as the draw's words (made_stride: 44 to 64 bytes for most,
// not a PackedVertex's 88), placed at the draw's first batch, when its words are known; the switch
// "noringfit" (WL_XB_NORINGFIT) keeps every slot a PackedVertex.

// whether the ring is on: on by default again since 2026-10-26 (with no per-chunk invalidate of GX's
// vertex cache the console's a10 fight ran through, and with the old invalidates it hung: the hang was
// theirs, not the ring's), kept off by nomadeindex; madeindex (the old switch) is accepted and changes nothing
static bool made_index_on(void) {
    (void)switched_on2(SWITCH2_MADE_INDEX);
    return switched_on(SWITCH_NO_MADE_INDEX);
}

// whether a draw of `count` vertices may have its vertices made into the ring
static bool made_possible(const WlNv2aGx *gx, uint32_t count) {
    uint32_t slots = count + (count + WL_XBOX_VSH_BATCH - 1u) / WL_XBOX_VSH_BATCH + 1u;

    return made_index_on() && count != 0 && (gx->made.ring != NULL || !gx->made.tried) &&
           (uint64_t)slots * sizeof(PackedVertex) + 32u <= MADE_RING_BYTES / 2u;
}

// a fence behind what was sent, for the chunks given. Its token is a raster state change, which the next
// draw must follow flushed: the token asks for the flush where it is sent, at once or put off to a later
// batch (gx_wii.c's send_token, as the host's model has it), so a flush asked for here was spent on the
// next primitive before the token (the switch "fenceflush" still asks)
static void made_fence(WlNv2aGx *gx, uint32_t chunks) {
    uint32_t t;
    unsigned c;

    if (chunks == 0) {
        return;
    }
    t = wl_gx_fence();
    if (!switched_on(SWITCH_FENCE_FLUSH)) {
        wl_gx_direct_flush_after();
    }
    for (c = 0; c < MADE_CHUNKS; c++) {
        if (chunks & (1u << c)) {
            gx->made.fence[c] = t;
            gx->made.left[c] = gx->made.placed;
        }
    }
    gx->made.pending &= ~chunks;
    gx->stats.made_fences++;
}

// the draw's slots taken (false: its vertices made the usual way, into the memo); they are placed
// in the ring at its first batch (made_place)
static bool made_begin(WlNv2aGx *gx, uint32_t count) {
    gx->made.ring_on = gx->made.indexed = false;
    if (!made_possible(gx, count)) {
        gx->stats.made_refused += made_index_on() && count != 0 ? 1u : 0u;
        return false;
    }
    if (gx->made.ring == NULL) {
        gx->made.tried = true;
        gx->made.ring = gx->textures.cfg.alloc(gx->textures.cfg.user, MADE_RING_BYTES);
        if (gx->made.ring == NULL) {
            WL_LOG_W(TAG, "made vertices: no %u KB for their ring (their words sent)", MADE_RING_BYTES >> 10);
            return false;
        }
        WL_LOG_I(TAG, "made vertices: a ring of %u KB for GX to read by index", MADE_RING_BYTES >> 10);
        // (its reserve zero, written back: the flush strip's index 0 reads a vertex of zeros there, MADE_RESERVE)
        memset(gx->made.ring, 0, MADE_RESERVE);
        commit(NULL, gx->made.ring, MADE_RESERVE);
        // (GX's vertex cache may hold lines of the memory's last use: emptied once, before any draw reads the
        // ring; ringinvold empties it as each chunk is entered, ringnoinv never)
        if (switched_on2(SWITCH2_RING_NO_INV) && switched_on2(SWITCH2_RING_INV_OLD)) {
            gx->stats.made_invalidates++;
            vc_invalidate(gx);
        }
    }
    gx->made.base = gx->made.ring;
    gx->made.made = 0;
    gx->made.stride = 0;
    gx->made.limit = count; // (the draw's vertices, until made_place)
    gx->made.ring_on = true;
    return true;
}

// The bytes of a slot of the draw: its words (`first`: at its first batch, before projected_plan,
// which may add up to five: the most its choice can), or a PackedVertex for a draw whose landings
// are kept (vertices_pack's x, y after the words) and with the switch noringfit
static uint32_t made_stride(const WlNv2aGx *gx, const DrawPlan *plan, bool first) {
    unsigned words = plan->words, most = words, may = 0, n, c;

    if (!switched_on(SWITCH_NO_RING_FIT) || plan->landing) {
        return (uint32_t)sizeof(PackedVertex);
    }
    if (first && gx->pipeline.program != NULL && (plan->xf == NULL || !plan->xf->full)) {
        // (projected_plan's choice: at most WL_GX_DIRECT_PROJECTED of the stages a spot or projective
        // without a sphere, each taken while the words stay within PACKED_WORDS)
        for (n = 0; n < plan->stage_count; n++) {
            const StagePlan *sp = &plan->stages[plan->stage_list[n]];

            may += sp->spot || (sp->projective && !sp->sphere) ? 1u : 0u;
        }
        for (c = 1; c <= may && c <= WL_GX_DIRECT_PROJECTED; c++) {
            unsigned w = words - 2u * c + (c == 1u ? 3u : 3u * WL_GX_DIRECT_PROJECTED);

            if (w > PACKED_WORDS) {
                break;
            }
            most = w > most ? w : most;
        }
    }
    // (an index of two bytes: 65536 slots at most, 8 bytes each)
    most = most < 2u ? 2u : most;
    return 4u * (most < PACKED_WORDS ? most : PACKED_WORDS);
}

// The slots made_flush may pass over at a batch's end, `stride` bytes each: those that start before
// the next 32-byte line. A slot starts a multiple of the stride from the ring's start (32-byte
// aligned), so the line is at most 32 - g bytes on, g the greatest power of two dividing the stride
// (at most 32): one for 16, 24 and 28 bytes and from 32 on (as for every slot before ring-fit), two
// for 20 (five words), three for 8 and 12 (two and three words)
static inline uint32_t made_spare(uint32_t stride) {
    uint32_t g = stride & (0u - stride), spare;

    g = g < 32u ? g : 32u;
    spare = (32u - g + stride - 1u) / stride;
    return spare > 1u ? spare : 1u;
}

// ---- the ring's rules checked (made_check) --------------------------------------------------------------------
// WL_XB_MADECHECK or WL_XB_FIFOCHECK on the host, the switch fifoverify on the console: every index a draw sends
// into the ring held to what the console's GPU needs and the host's GX does not ask: one of the draw's own slots,
// made so far; below 0xFFFF; its words (the element GX reads at index * stride from each attribute's base,
// the ring's start + its place) inside the ring, written back (made_flush) before its index is sent, in chunks
// entered in this lap (their fences met, GX's vertex cache emptied); a slot as long as the words. Each draw's
// ring 32-byte aligned and, on the console, in MEM1 or MEM2 below IOS's part (0x933E0000: a GPU read there is a
// bus hang), and the ring's bytes after its slots left alone by it (MADE_GUARD of them). The first breaches
// logged in full, a summary at 1, 10, 100, ... draws checked.
#define MADE_CHECK_LOGGED 4u

static void made_check_fail(const WlNv2aGx *gx, const char *rule, uint32_t at, uint32_t detail) {
    g_made_check.broken++;
    if (g_made_check.logged++ < MADE_CHECK_LOGGED) {
        WL_LOG_E(TAG, "made check: draw %u slot %u (stride %u, the draw's slots %u..%u of %u, %u bytes written back, "
                      "chunks entered %04x): %s (%u)",
                 (unsigned)gx->stats.draws, (unsigned)at, (unsigned)gx->made.stride, (unsigned)gx->made.first,
                 (unsigned)gx->made.next, (unsigned)gx->made.limit, (unsigned)gx->made.flushed,
                 (unsigned)gx->made.entered, rule, (unsigned)detail);
    }
}

// (made_place's: the ring's place in memory, the guard's bytes noted)
static void made_check_place(WlNv2aGx *gx) {
    uintptr_t ring = (uintptr_t)gx->made.ring;
    uint32_t end = gx->made.limit * gx->made.stride;

    if (!g_made_check.on) {
        return;
    }
    if ((ring & 31u) != 0) {
        made_check_fail(gx, "the ring's start is not 32-byte aligned", gx->made.first, (uint32_t)(ring & 31u));
    }
#if defined(__wii__)
    {
        // (the cached mirrors: MEM1 0x80000000..0x81800000, MEM2 0x90000000..0x933E0000, IOS's above)
        uintptr_t last = ring + end - 1u;
        bool mem1 = ring >= 0x80000000u && last < 0x81800000u, mem2 = ring >= 0x90000000u && last < 0x933E0000u;

        if (!mem1 && !mem2) {
            made_check_fail(gx, "the draw's slots are not inside MEM1 or MEM2 below IOS's part", gx->made.limit,
                            (uint32_t)last);
        }
    }
#endif
    g_made_check.guard_at = end;
    g_made_check.guard_len = end < MADE_RING_BYTES ? MADE_RING_BYTES - end : 0u;
    g_made_check.guard_len = g_made_check.guard_len < MADE_GUARD ? g_made_check.guard_len : MADE_GUARD;
    memcpy(g_made_check.guard, (const char *)gx->made.ring + end, g_made_check.guard_len);
}

// (before a batch's indices are sent: each against the rules; `words` the words GX reads from a slot)
static void made_check_send(WlNv2aGx *gx, uint32_t run, unsigned words) {
    const uint32_t stride = gx->made.stride;
    uint32_t n;

    if (4u * words > stride) {
        made_check_fail(gx, "the slot is shorter than its words", gx->made.first, 4u * words);
    }
    for (n = 0; n < run; n++) {
        uint32_t at = gx->made.index[n], from = at * stride, to = from + 4u * words, c;

        g_made_check.indices++;
        if (at < gx->made.first || at >= gx->made.next) {
            made_check_fail(gx, "not one of the draw's slots made so far", at, n);
        } else if (from < made_start()) {
            made_check_fail(gx, "in the ring's reserve, the lines the flush strip keeps in GX's vertex cache", at, from);
        } else if (at >= MADE_INDEX_END) {
            made_check_fail(gx, "an index of 0xFFFF or more", at, n);
        } else if (to > MADE_RING_BYTES) {
            made_check_fail(gx, "its words reach past the ring's end", at, to);
        } else if (to > gx->made.flushed) {
            made_check_fail(gx, "its words are not yet written back", at, to);
        } else {
            for (c = from / MADE_CHUNK_BYTES; c <= (to - 1u) / MADE_CHUNK_BYTES; c++) {
                if (!(gx->made.entered & (1u << c))) {
                    made_check_fail(gx, "in a chunk not entered in this lap", at, c);
                    break;
                }
            }
        }
    }
}

// (made_end's: the guard's bytes, and a summary now and then)
static void made_check_end(WlNv2aGx *gx) {
    if (!g_made_check.on || gx->made.stride == 0) {
        return;
    }
    if (memcmp(g_made_check.guard, (const char *)gx->made.ring + g_made_check.guard_at, g_made_check.guard_len) !=
        0) {
        made_check_fail(gx, "the ring's bytes after the draw's slots were written", gx->made.limit,
                        g_made_check.guard_at);
    }
    if (++g_made_check.draws == g_made_check.next_summary) {
        g_made_check.next_summary *= 10u;
        // (a warning's level: a check asked for says what it found where a run logs warnings alone)
        WL_LOG_W(TAG, "made check: %u draws, %u indices checked; %u broke the ring's rules", (unsigned)g_made_check.draws,
                 (unsigned)g_made_check.indices, (unsigned)g_made_check.broken);
    }
}

// the draw's slots placed in the ring, `stride` bytes each: from the first that starts at pos or
// after, the ring begun again (behind a fence) where they do not fit, the chunks they enter met; its
// vertices, a batch the slots made_flush may pass over (made_spare), and one more
static void made_place(WlNv2aGx *gx, uint32_t stride) {
    uint32_t count = gx->made.limit, bytes, c, last, first;
    uint32_t slots = count + (count + WL_XBOX_VSH_BATCH - 1u) / WL_XBOX_VSH_BATCH * made_spare(stride) + 1u;
    bool emptied = false, near = false;

    // (the slots are numbered from the ring's start, which every array has as its base, so that a
    // layout's arrays stay as GX holds them while the stride does; the first starts past the reserve)
    gx->made.pos = gx->made.pos < made_start() ? made_start() : gx->made.pos;
    first = (gx->made.pos + stride - 1u) / stride;
    // (and every index below 0xFFFF, which GX's vertex loader takes for a vertex to skip: slots of 8 bytes
    // would otherwise reach it in the ring's last bytes)
    if ((first + slots) * stride > MADE_RING_BYTES || first + slots > MADE_INDEX_END) {
        // (from the start again: what was written since the last fence goes behind one)
        made_fence(gx, gx->made.pending);
        gx->made.pos = made_start();
        gx->made.entered = 0;
        gx->stats.made_laps++;
        first = (gx->made.pos + stride - 1u) / stride;
    }
    bytes = (first + slots) * stride - gx->made.pos;
    last = (gx->made.pos + bytes - 1u) / MADE_CHUNK_BYTES;
    // (every chunk's fence met before any is entered: a wait that timed out leaves the chunk to the GPU, GX.pdf
    // 13.6 p145, and the draw is skipped, made.blocked, the ring as it was; the frame's later draws that reach a
    // chunk not met are skipped without waiting again)
    for (c = gx->made.pos / MADE_CHUNK_BYTES; c <= last; c++) {
        if (!(gx->made.entered & (1u << c)) && gx->made.fence[c] != 0 && !wl_gx_fence_passed(gx->made.fence[c])) {
            bool wait = !gx->made.timed_out || fence_old();
            bool passed = wait && wl_gx_fence_wait(gx->made.fence[c]);

            gx->stats.made_waits += wait ? 1u : 0u;
            if (!passed) {
                gx->made.timed_out = true;
                fence_count(&gx->fence.ring_skipped);
                if (!fence_old()) {
                    gx->made.blocked = true;
                    return;
                }
            }
        }
    }
    for (c = gx->made.pos / MADE_CHUNK_BYTES; c <= last; c++) {
        if (!(gx->made.entered & (1u << c))) {
            wl_nv2a_bufguard_reuse((char *)gx->made.ring + c * MADE_CHUNK_BYTES, MADE_CHUNK_BYTES, NULL); // (bufguard.h)
            gx->made.fence[c] = 0;
            gx->made.entered |= 1u << c;
            emptied = true;
            // (written before and left fewer than MADE_REUSE_SAFE bytes ago: GX's cache may still hold its lines)
            if ((gx->made.used & (1u << c)) && gx->made.placed - gx->made.left[c] < MADE_REUSE_SAFE) {
                near = true;
            }
            gx->made.used |= 1u << c;
        }
    }
    // GX's vertex cache may hold a chunk entered again as its last lap had it, but GX read all the ring's other
    // chunks since (a lap: at least half the ring, MADE_RING_BYTES - a draw's largest) in 32-byte lines spread over
    // the cache's 32 sets, each set's least recently used of 8 ways replaced (Nintendo's vertex cache, US patent
    // 6,717,577: 8 KB, 8 ways), so none of its lines is left: no invalidate. (None but a line read again since: the
    // flush strip's slot 0 was, every few primitives, until the ring kept its first bytes out of the slots,
    // MADE_RESERVE; ringzeroold.) An invalidate sent
    // here followed an indexed primitive whose last vertices may still wait in the cache's queue for lines
    // being fetched; the a10 fights' GPU hang (the GP stopped at the end of an indexed primitive, an
    // invalidate next) came only with the ring, which sent one each chunk entered (~140 a second). One is sent
    // for a chunk entered again too soon (never, by the sizes above: counted, made_near); one each chunk entered
    // with ringinvold (as before), none with ringnoinv.
    if (near) {
        gx->stats.made_near++;
    }
    if (first * stride < MADE_RESERVE) {
        gx->stats.made_in_reserve++;
    }
    if (switched_on2(SWITCH2_RING_INV_OLD) ? near && switched_on2(SWITCH2_RING_NO_INV) : emptied) {
        gx->stats.made_invalidates++;
        vc_invalidate(gx);
    }
    gx->made.stride = stride;
    gx->made.next = first;
    gx->made.limit = first + slots;
    gx->made.first = first;
    gx->made.flushed = 0;
    made_check_place(gx);
    if (stride <= 20u) {
        gx->stats.made_small_draws++;
        gx->stats.made_small_vertices += count;
    }
}

// the draw's slot `at`
static inline PackedVertex *made_slot(const WlNv2aGx *gx, uint32_t at) {
    return (PackedVertex *)(void *)((char *)gx->made.base + (size_t)at * gx->made.stride);
}

// The batch's slots: an indexed draw's vertex kept by its index (the memo) is the slot made for it
// before, the others each a new slot (a function of its index: the same whatever the memo held).
// The vertices to make (their elements, their slots) as vertices_make's memo has them; their count.
// A vertex's words (gx->batch.words: batch_vertex's) are wanted only where they are read: the first
// batch (made_arrays has not yet said whether GX reads the slots), a draw whose slots GX does not read
// (their words sent) and one whose landings are kept; else a kept vertex is its slot's number alone
// (the switch "oldslots" writes them all, the batch's tables through gx at each vertex, as before)
static inline __attribute__((always_inline)) unsigned made_slots_indexed(WlNv2aGx *gx, const WlNv2aDraw *draw,
                                                                         uint32_t first, uint32_t count,
                                                                         const bool want_words, const bool runs_too) {
    char *const base = (char *)gx->made.base;
    const size_t stride = gx->made.stride;
    uint32_t next = gx->made.next, *const slot_of = gx->made.index;
    const uint32_t **const words = gx->batch.words;
    const uint32_t *indices = draw->indices + first;
    const uint32_t stamp = gx->memo_stamp, index_base = draw->index_base;
    struct WlNv2aGxMemo *const memo = gx->memo;
    uint16_t *const made_memo = gx->made.memo;
    uint32_t *elements = gx->batch.elements;
    uint32_t **words_made = gx->batch.words_made;
    PackedVertex **run_vertices = gx->batch.run_vertices;
    char *fresh = base + next * stride; // (the next new slot's bytes)
    unsigned n;

    for (n = 0; n < count; n++) {
        uint32_t index = indices[n], slot = index & (MEMO - 1u), at;
        struct WlNv2aGxMemo *m = &memo[slot];

        if (m->stamp == stamp && m->index == index) {
            at = made_memo[slot];
            if (want_words) {
                words[n] = (const uint32_t *)(const void *)(base + at * stride);
            }
        } else {
            // (a slot's vertex stays where it is when another index takes the memo's place)
            char *vertex = fresh;

            fresh += stride;
            m->stamp = stamp;
            m->index = index;
            at = next++;
            made_memo[slot] = (uint16_t)at;
            *elements++ = index - index_base;
            *words_made++ = (uint32_t *)(void *)vertex;
            if (runs_too) {
                *run_vertices++ = (PackedVertex *)(void *)vertex;
            }
            if (want_words) {
                words[n] = (const uint32_t *)(const void *)vertex;
            }
        }
        slot_of[n] = at;
    }
    gx->made.next = next;
    return (unsigned)(elements - gx->batch.elements);
}

static unsigned made_slots(WlNv2aGx *gx, const WlNv2aDraw *draw, uint32_t first, uint32_t count, bool indexed,
                           bool want_words) {
    char *const base = (char *)gx->made.base;
    const size_t stride = gx->made.stride;
    uint32_t next = gx->made.next, *const slot_of = gx->made.index;
    const uint32_t **const words = gx->batch.words;
    unsigned runs = 0, n;

    gx->made.batch_first = next;
    if (indexed && switched_on(SWITCH_OLD_SLOTS)) {
        // (a new slot's vertex noted once, in words_made, which the general way reads too (a pointer to a
        // vertex's words is one to the vertex); "oldslots2" notes run_vertices too, as before)
        if (!switched_on(SWITCH_OLD_SLOTS2)) {
            runs = want_words ? made_slots_indexed(gx, draw, first, count, true, true)
                              : made_slots_indexed(gx, draw, first, count, false, true);
        } else {
            runs = want_words ? made_slots_indexed(gx, draw, first, count, true, false)
                              : made_slots_indexed(gx, draw, first, count, false, false);
        }
        next = gx->made.next;
    } else if (indexed) {
        const uint32_t *indices = draw->indices + first;
        const uint32_t stamp = gx->memo_stamp, index_base = draw->index_base;
        struct WlNv2aGxMemo *const memo = gx->memo;
        uint16_t *const made_memo = gx->made.memo;

        for (n = 0; n < count; n++) {
            uint32_t index = indices[n], slot = index & (MEMO - 1u), at;
            struct WlNv2aGxMemo *m = &memo[slot];
            char *vertex;

            if (m->stamp == stamp && m->index == index) {
                at = made_memo[slot];
                vertex = base + at * stride;
            } else {
                // (a slot's vertex stays where it is when another index takes the memo's place)
                m->stamp = stamp;
                m->index = index;
                at = next++;
                vertex = base + at * stride;
                made_memo[slot] = (uint16_t)at;
                gx->batch.elements[runs] = index - index_base;
                gx->batch.words_made[runs] = (uint32_t *)(void *)vertex;
                gx->batch.run_vertices[runs] = (PackedVertex *)(void *)vertex;
                runs++;
            }
            slot_of[n] = at;
            words[n] = (const uint32_t *)(const void *)vertex;
        }
    } else {
        char *at_bytes = base + next * stride;

        for (n = 0; n < count; n++, at_bytes += stride) {
            slot_of[n] = next + n;
            words[n] = (const uint32_t *)(const void *)at_bytes;
            gx->batch.elements[n] = first + n;
            gx->batch.words_made[n] = (uint32_t *)(void *)at_bytes;
            gx->batch.run_vertices[n] = (PackedVertex *)(void *)at_bytes;
        }
        next += count;
        runs = count;
    }
    gx->made.made += next - gx->made.batch_first;
    gx->made.next = next;
    if (next != gx->made.batch_first) {
        // (the new slots' lines, which no one has read since their chunk was entered, zeroed before
        // the vertices are written: on the Wii the wrapped memset's dcbz, a line had without its
        // fill from memory; made_flush writes the same lines back)
        uintptr_t from = (uintptr_t)(base + gx->made.batch_first * stride) & ~(uintptr_t)31u;
        uintptr_t to = ((uintptr_t)(base + next * stride) + 31u) & ~(uintptr_t)31u;

        memset((void *)from, 0, to - from);
    }
    return runs;
}

// The batch's new slots written back for GX, the next batch's from the next line on. The GP reads the slots from
// memory, not from the processor's caches: each line is pushed with a dcbf (a modified block written to memory,
// Broadway manual 3.4.2.4 p.139) before any command that reads it is sent, and the sync owed (commit) completes
// the pushes first (sync: "all load/store cache/bus activities initiated by prior instructions are completed",
// Broadway 2.3.4.7 p.116), paid by the direct layer at the primitive's begin and before each batch's indices.
static inline void made_flush(WlNv2aGx *gx) {
    uintptr_t base = (uintptr_t)gx->made.base, from, to;

    if (gx->made.next == gx->made.batch_first) {
        return;
    }
    from = (uintptr_t)made_slot(gx, gx->made.batch_first) & ~(uintptr_t)31u;
    to = ((uintptr_t)made_slot(gx, gx->made.next) + 31u) & ~(uintptr_t)31u;
    commit(NULL, (void *)from, to - from);
    gx->stats.made_bytes += to - from;
    // (the draw's lines written back are one run: each batch's from the line after the last's)
    gx->made.flushed = (uint32_t)(to - base);
    gx->made.next = (uint32_t)((to - base + gx->made.stride - 1u) / gx->made.stride);
    // (within the slots made_place took: past them lie chunks whose fence was not met, or the ring's end)
    WL_ASSERT(gx->made.next <= gx->made.limit);
}

// the bits set in a byte's mask (a stage's or a coordinate's): two nibbles looked up, where the Wii's
// processor has no instruction for it and __builtin_popcount is libgcc's call
static inline unsigned mask_bits8(uint32_t mask) {
    static const uint8_t nibble[16] = {0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4};

    return (unsigned)nibble[mask & 15u] + nibble[(mask >> 4) & 15u];
}

// The attributes a layout sends, each read from the slots (WlGxDirectLayout.indexed), and the word
// each starts at (place, NULL: not wanted); the words a vertex has
static unsigned made_places(const WlGxDirectLayout *layout, uint16_t *indexed_out, uint8_t *place) {
    uint8_t unused[WL_GX_DIRECT_ARRAY_NORMAL + 1];
    unsigned at = 3, n, groups = mask_bits8(layout->texcoords_projected) + (layout->lit ? 1u : 0u);
    uint16_t indexed = 1u << WL_GX_DIRECT_ARRAY_POSITION;

    if (place == NULL) {
        place = unused;
    }
    // (the words as the Wii's layout has GX read them: the position, the normal or the normal,
    // binormal and tangent, the colours not the register's, the coordinates sent)
    place[WL_GX_DIRECT_ARRAY_POSITION] = 0;
    if (groups != 0) {
        place[WL_GX_DIRECT_ARRAY_NORMAL] = (uint8_t)at;
        indexed |= 1u << WL_GX_DIRECT_ARRAY_NORMAL;
        at += groups == 1u ? 3u : 9u;
    }
    for (n = 0; n < layout->colors && n < 2u; n++) {
        if (!(layout->colors_register & (1u << n))) {
            place[WL_GX_DIRECT_ARRAY_COLOR0 + n] = (uint8_t)at++;
            indexed |= (uint16_t)(1u << (WL_GX_DIRECT_ARRAY_COLOR0 + n));
        }
    }
    for (n = 0; n < 8u; n++) {
        if (layout->texcoords & (1u << n)) {
            place[WL_GX_DIRECT_ARRAY_TEXCOORD0 + n] = (uint8_t)at;
            at += (layout->texcoord_s & (1u << n)) ? 1u : 2u;
            indexed |= (uint16_t)(1u << (WL_GX_DIRECT_ARRAY_TEXCOORD0 + n));
        }
    }
    *indexed_out = indexed;
    return at;
}

// a layout as a draw whose vertices are made into slots sets it before its first batch: every
// attribute indexed (made_arrays finds the same unless the first batch changed the layout)
static void made_layout(const WlNv2aGx *gx, WlGxDirectLayout *layout) {
    if (gx->made.ring_on) {
        (void)made_places(layout, &layout->indexed, NULL);
    }
}

// The draw's layout with every attribute it sends read from its slots (true), set with the arrays;
// false when the layout's words are not the plan's (then sent as they are)
static bool made_arrays(WlNv2aGx *gx, const DrawPlan *plan, WlGxDirectLayout *layout) {
    uint8_t place[WL_GX_DIRECT_ARRAY_NORMAL + 1];
    uint16_t indexed;
    unsigned n, at = made_places(layout, &indexed, place);
    const uint8_t *words = (const uint8_t *)gx->made.ring->w;

    if (at != plan->words || at > PACKED_WORDS || 4u * at > gx->made.stride) {
        gx->stats.made_unmatched++;
        if (layout->indexed != 0) {
            layout->indexed = 0;
            wl_gx_direct_layout(layout);
        }
        return false;
    }
    layout->indexed = indexed;
    wl_gx_direct_layout(layout);
    for (n = 0; n <= WL_GX_DIRECT_ARRAY_NORMAL; n++) {
        if (indexed & (1u << n)) {
            wl_gx_direct_array_words(n, words + 4u * place[n], gx->made.stride);
        }
    }
    return true;
}

// the draw sent: its slots kept until GX is past it, the chunks the writing left fenced
static void made_end(WlNv2aGx *gx, uint32_t count) {
    uint32_t end, c, last, next_chunk;

    if (!gx->made.ring_on) {
        return;
    }
    made_check_end(gx);
    if (gx->made.indexed && gx->made.stride != 0 && wl_nv2a_bufguard_on()) {
        // (the slots GX reads watched until the GPU is past them: nv2a_bufguard.h)
        wl_nv2a_bufguard_submit(WL_NV2A_BUFGUARD_RING, made_slot(gx, gx->made.first),
                                (size_t)(gx->made.next - gx->made.first) * gx->made.stride, wl_gx_frame_index(),
                                gx->stats.draws);
    }
    if (gx->made.indexed) {
        gx->stats.made_draws++;
        gx->stats.made_sent += count;
    }
    gx->stats.made_vertices += gx->made.made;
    end = ((gx->made.next * gx->made.stride) + 31u) & ~31u;
    if (gx->made.stride != 0 && end > gx->made.pos) {
        last = (end - 1u) / MADE_CHUNK_BYTES;
        for (c = gx->made.pos / MADE_CHUNK_BYTES; c <= last; c++) {
            gx->made.pending |= 1u << c;
        }
        gx->made.placed += end - gx->made.pos;
        gx->made.pos = end;
    }
    next_chunk = gx->made.pos / MADE_CHUNK_BYTES;
    made_fence(gx, gx->made.pending & ~(next_chunk < MADE_CHUNKS ? 1u << next_chunk : 0u));
    gx->made.ring_on = gx->made.indexed = false;
}

// The batch's vertices made the general way (no fused form: on the Wii a few draws' batches, every batch
// elsewhere): fetched, the program run, packed; whether the layout changed (projected_plan). Apart from
// vertices_make, which the Wii runs for every batch: its registers saved for this way alone.
static __attribute__((noinline)) bool vertices_general(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw,
                                                       DrawPlan *plan, WlGxDirectLayout *layout, unsigned runs) {
    unsigned r;

    wl_nv2a_fetch_elements(&gx->fetch, draw, gx->batch.elements, runs, gx->batch.inputs);
    if (plan->xf != NULL && plan->xf->full) {
        for (r = 0; r < runs; r++) {
            vertex_pack_xf(plan, (const float (*)[4])gx->batch.inputs[r],
                           (PackedVertex *)(void *)gx->batch.words_made[r]);
        }
        return false;
    }
    // (the transform unit's position: the program run for the other outputs alone)
    wl_nv2a_pipeline_vertices(&gx->pipeline, k, (const float (*)[WL_NV2A_ATTRIBS][4])gx->batch.inputs, runs,
                              plan->xf != NULL ? plan->live & ~(unsigned)WL_XBOX_VSH_LIVE_POSITION : plan->live,
                              gx->batch.outputs, &gx->batch.work);
    {
        bool changed = layout != NULL && projected_plan(gx, plan, layout, runs);

        vertices_pack(gx, k, plan, runs);
        return changed;
    }
}

// ---- the geometry check's made vertices (nv2a_geocheck.h) ---------------------------------------------
// A sampled batch, after it is made and before it is sent: each vertex's position words as GX reads them
// checked (NaN, infinite, placed beyond WL_NV2A_GEO_FAR_PIXELS), and one vertex made again from the second
// conversion of the guest's bytes (wl_nv2a_geocheck_fetch) through the program the general way
// (wl_nv2a_pipeline_vertices, vertices_pack: fused_check's) into a vertex of its own and compared with the words
// GX reads for it: its slot by the ring's index, or its words. That proves the fetch, a fused form, the memo and
// the slots together. A plan whose words are not the general way's (lit, GX's world position or coordinates:
// fused_check's) has its positions checked alone; the batch's arrays, inputs and outputs are left as they were.
// A draw all of it GX's transform unit's (xf_prepare's full plan) sends its inputs as they are (vertex_pack_xf:
// the position, a normal, the colours passed, each stage's s, t), which the program's words are not: its vertex
// is compared with the second conversion packed the same way (WL_NV2A_GEO_MADE), and what the transform unit
// makes of the words it reads with each stage's matrix (made_geocheck_xf) with the program's coordinates and
// colours the general way (WL_NV2A_GEO_MADE_XF).
static uint32_t g_geo_batches;

static inline const uint32_t *made_read(const WlNv2aGx *gx, uint32_t n) {
    return gx->made.indexed ? (const uint32_t *)(const void *)made_slot(gx, gx->made.index[n]) : gx->batch.words[n];
}

static inline float word_float(uint32_t word) {
    float f;

    memcpy(&f, &word, sizeof f);
    return f;
}

// GX's transform unit on a full plan's vertex `sent` (its words as GX reads them): each stage's coordinate the
// stage's matrix (stage_matrix, 2x4) times its source, a texture coordinate in the form AB11, (s, t, 1, 1),
// or the position in the form ABC1, (x, y, z, 1) (XF 0x1040's input form;
// RVL SDK GX.pdf 7.1 p53: MTX2x4 gives s, t), and each colour passed as it is or constant, against the program's
// vertex packed the general way (`general`: position, colours, then two words a stage). The number of words
// that differ, the first in *at (its general place), the transform unit's in *made; 0 where the general way
// places words elsewhere (projected or sphere-map coordinates).
static unsigned made_geocheck_xf(const DrawPlan *plan, const XfPlan *xf, const uint32_t *sent, const uint32_t *general,
                                 unsigned *at, uint32_t *made) {
    unsigned stage, c, i = 3u + (xf->lit != 0 ? 3u : 0u), g = 3u, differ = 0;

    if (plan->projected_count != 0 || plan->sphere_xf != 0 || 3u + plan->colors + 2u * plan->stage_count > PACKED_WORDS) {
        return 0;
    }
    for (c = 0; c < plan->colors; c++, i++, g++) {
        // (a channel GX lights from the normal: its colour not the word sent)
        if (xf->lit == 0 && !wl_nv2a_geocheck_words_near(sent[i], general[g])) {
            *at = differ == 0 ? g : *at;
            *made = differ == 0 ? sent[i] : *made;
            differ++;
        }
    }
    for (stage = 0; stage < plan->stage_count; stage++, g += 2u) {
        unsigned n = plan->stage_list[stage], row;
        float in[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        uint32_t st[2];

        if (xf->stage_source[n] < WL_XBOX_VSH_INPUT_COUNT) {
            in[0] = word_float(sent[i]);
            in[1] = word_float(sent[i + 1u]);
            i += 2u;
        } else {
            in[0] = word_float(sent[0]);
            in[1] = word_float(sent[1]);
            in[2] = word_float(sent[2]);
        }
        for (row = 0; row < 2u; row++) {
            const float *m = xf->stage_matrix[n][row];

            put_float(&st[row], m[0] * in[0] + m[1] * in[1] + m[2] * in[2] + m[3] * in[3]);
            if (!wl_nv2a_geocheck_words_near(st[row], general[g + row])) {
                *at = differ == 0 ? g + row : *at;
                *made = differ == 0 ? st[row] : *made;
                differ++;
            }
        }
    }
    return differ;
}

static unsigned texgen_xf_first(const DrawPlan *plan, unsigned stage);

// A fused form's stages GX's texgen makes from an input ("M": texgen_xf_load's matrices, gx->tg_loaded): what the
// transform unit makes of the input the form sent, the stage's 2x4 matrix times (s, t, 1, 1) (AB11: GX.pdf 7.1
// p53, MTX2x4 gives s and t), the stages after the first of a register from the first's input, against the
// program's coordinate packed the general way (`general`: the position, sphere-map directions, colours, two words
// a stage). The sent vertex has a lit form's normal after the position, and no words for a stage made from an
// earlier one's input. The number of coordinates that differ, the first in *at (its general place), GX's in *made.
static unsigned made_geocheck_texgen(const WlNv2aGx *gx, const DrawPlan *plan, const uint32_t *sent,
                                     const uint32_t *general, unsigned *at, uint32_t *made) {
    unsigned spheres = mask_bits8(plan->sphere_xf), sent_three = spheres + (plan->lit ? 1u : 0u), i, g, n, row,
             differ = 0;
    unsigned sent_at[4] = {0, 0, 0, 0};

    // (the vertex's normal and sphere-map directions as GX's normal, binormal and tangent: three words for one,
    // nine for two or three, wl_gx_direct_layout; the general way's directions alike, without the normal)
    i = 3u + (sent_three == 0 ? 0u : sent_three == 1u ? 3u : 3u * WL_GX_DIRECT_PROJECTED) + plan->colors;
    g = 3u + (spheres == 0 ? 0u : spheres == 1u ? 3u : 3u * WL_GX_DIRECT_PROJECTED) + plan->colors;
    for (n = 0; n < plan->stage_count; n++) {
        unsigned stage = plan->stage_list[n], from;
        float in[2];

        if (plan->stages[stage].sphere_xf) {
            continue;
        }
        if (stage > 3u || !(plan->texgen_xf & (1u << stage))) {
            i += 2u;
            g += 2u;
            continue;
        }
        from = texgen_xf_first(plan, stage);
        if (from == stage) {
            sent_at[stage] = i;
            i += 2u;
        }
        in[0] = word_float(sent[sent_at[from]]);
        in[1] = word_float(sent[sent_at[from] + 1u]);
        for (row = 0; row < 2u; row++) {
            const float *m = gx->tg_loaded[stage][row];
            uint32_t st;

            put_float(&st, m[0] * in[0] + m[1] * in[1] + m[2] + m[3]);
            if (!wl_nv2a_geocheck_words_near(st, general[g + row])) {
                *at = differ == 0 ? g + row : *at;
                *made = differ == 0 ? st : *made;
                differ++;
            }
        }
        g += 2u;
    }
    return differ;
}

static void made_geocheck(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, const DrawPlan *plan,
                          uint32_t first, uint32_t run, bool positions_from_arrays) {
    static PackedVertex reference, sent;
    static float saved_inputs[WL_NV2A_ATTRIBS][4];
    static WlXboxVshOutput saved_output;
    const bool model_space = plan->xf != NULL || gx->xf_position;
    const XfPlan *xf = plan->xf != NULL && plan->xf->full ? plan->xf : NULL;
    const uint32_t n = (uint32_t)(((uint64_t)draw->serial * 40503u + first) % run);
    const uint32_t *against;
    uint32_t *saved_made, *got, i, w, differ = 0, at = 0, made_xf = 0;
    unsigned xf_differ = 0, xf_at = 0;
    PackedVertex *saved_run;

    if (!positions_from_arrays) {
        for (i = 0; i < run; i++) {
            if (!wl_nv2a_geocheck_made_position(draw->serial, first + i, made_read(gx, i), gx->projection.perspective,
                                                model_space)) {
                break;
            }
        }
    }
    if (plan->texgen_xf != 0 && plan->projected_count == 0 && plan->fused != NULL && plan->words <= PACKED_WORDS &&
        plan->stage_count <= 4u && (plan->xf == NULL || !plan->xf->full)) {
        // (the coordinates GX's texgen makes from the input sent, against the program's: made_geocheck_texgen)
        got = (uint32_t *)(uintptr_t)made_read(gx, n);
        saved_made = gx->batch.words_made[0];
        saved_run = gx->batch.run_vertices[0];
        memcpy(saved_inputs, gx->batch.inputs[0], sizeof saved_inputs);
        saved_output = gx->batch.outputs[0];
        memset(&reference, 0, sizeof reference);
        wl_nv2a_geocheck_fetch(draw, k, first + n, gx->batch.inputs[0]);
        wl_nv2a_pipeline_vertices(&gx->pipeline, k, (const float (*)[WL_NV2A_ATTRIBS][4])gx->batch.inputs, 1,
                                  plan->live, gx->batch.outputs, &gx->batch.work);
        gx->batch.words_made[0] = reference.w;
        gx->batch.run_vertices[0] = &reference;
        vertices_pack(gx, k, plan, 1);
        gx->batch.words_made[0] = saved_made;
        gx->batch.run_vertices[0] = saved_run;
        memcpy(gx->batch.inputs[0], saved_inputs, sizeof saved_inputs);
        gx->batch.outputs[0] = saved_output;
        xf_differ = made_geocheck_texgen(gx, plan, got, reference.w, &xf_at, &made_xf);
        wl_nv2a_geocheck_compared(0, 0, 0);
        wl_nv2a_geocheck_compared_xf(1u);
        if (xf_differ != 0) {
            const uint32_t index = draw->source == WL_NV2A_SOURCE_ARRAYS && draw->indices != NULL ? draw->indices[first + n]
                                                                                                  : first + n;

            wl_nv2a_geocheck_fault(WL_NV2A_GEO_MADE_XF, draw->serial, first + n,
                                   "program %08lx index %u: %u of the coordinates GX's texgen makes from the input sent "
                                   "(texgen %x) not the program's, the first w%u %08x, the program's %08x",
                                   gx->pipeline.program != NULL ? gx->pipeline.program->hash : 0ul, (unsigned)index,
                                   xf_differ, plan->texgen_xf, xf_at, (unsigned)made_xf, (unsigned)reference.w[xf_at]);
        }
        return;
    }
    if (plan->lit || (plan->xf != NULL && plan->xf->world) || plan->texgen_xf != 0 || plan->words > PACKED_WORDS) {
        wl_nv2a_geocheck_compared(0, 1, 0);
        return;
    }
    got = (uint32_t *)(uintptr_t)made_read(gx, n);
    if (wl_nv2a_geocheck_made_hook != NULL) {
        wl_nv2a_geocheck_made_hook(got, plan->words);
    }
    saved_made = gx->batch.words_made[0];
    saved_run = gx->batch.run_vertices[0];
    memcpy(saved_inputs, gx->batch.inputs[0], sizeof saved_inputs);
    saved_output = gx->batch.outputs[0];
    memset(&reference, 0, sizeof reference);
    wl_nv2a_geocheck_fetch(draw, k, first + n, gx->batch.inputs[0]);
    if (xf != NULL) {
        // (the inputs as the transform unit's draw sends them, from the second conversion)
        memset(&sent, 0, sizeof sent);
        vertex_pack_xf(plan, (const float (*)[4])gx->batch.inputs[0], &sent);
    }
    wl_nv2a_pipeline_vertices(&gx->pipeline, k, (const float (*)[WL_NV2A_ATTRIBS][4])gx->batch.inputs, 1, plan->live,
                              gx->batch.outputs, &gx->batch.work);
    gx->batch.words_made[0] = reference.w;
    gx->batch.run_vertices[0] = &reference;
    vertices_pack(gx, k, plan, 1);
    gx->batch.words_made[0] = saved_made;
    gx->batch.run_vertices[0] = saved_run;
    memcpy(gx->batch.inputs[0], saved_inputs, sizeof saved_inputs);
    gx->batch.outputs[0] = saved_output;
    against = xf != NULL ? sent.w : reference.w;
    for (w = positions_from_arrays ? 3u : 0u; w < plan->words; w++) {
        if (!wl_nv2a_geocheck_words_near(got[w], against[w])) {
            at = differ == 0 ? w : at;
            differ++;
        }
    }
    if (xf != NULL) {
        xf_differ = made_geocheck_xf(plan, xf, got, reference.w, &xf_at, &made_xf);
    }
    wl_nv2a_geocheck_compared(1, 0, 0);
    wl_nv2a_geocheck_compared_xf(xf != NULL ? 1u : 0u);
    if (differ != 0 || xf_differ != 0) {
        const uint32_t index = draw->source == WL_NV2A_SOURCE_ARRAYS && draw->indices != NULL ? draw->indices[first + n]
                                                                                              : first + n;
        const unsigned long hash = gx->pipeline.program != NULL ? gx->pipeline.program->hash : 0ul;
        const char *way = xf != NULL ? "the transform unit's" : plan->fused != NULL ? "fused" : "general";

        if (differ != 0) {
            wl_nv2a_geocheck_fault(WL_NV2A_GEO_MADE, draw->serial, first + n,
                                   "program %08lx (%s, %s) index %u: %u of %u words differ, the first w%u %08x, made "
                                   "again %08x; position %08x %08x %08x / %08x %08x %08x",
                                   hash, way, gx->made.indexed ? "slot" : "words", (unsigned)index, (unsigned)differ,
                                   (unsigned)plan->words, (unsigned)at, (unsigned)got[at], (unsigned)against[at],
                                   (unsigned)got[0], (unsigned)got[1], (unsigned)got[2], (unsigned)against[0],
                                   (unsigned)against[1], (unsigned)against[2]);
        }
        if (xf_differ != 0) {
            wl_nv2a_geocheck_fault(WL_NV2A_GEO_MADE_XF, draw->serial, first + n,
                                   "program %08lx index %u: %u of the program's words not what the transform unit "
                                   "makes from the words sent, the first w%u %08x, the program's %08x",
                                   hash, (unsigned)index, xf_differ, xf_at, (unsigned)made_xf,
                                   (unsigned)reference.w[xf_at]);
        }
    }
}

static bool vertices_make(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, uint32_t first,
                          uint32_t count, DrawPlan *plan, WlGxDirectLayout *layout) {
    bool indexed = draw->source == WL_NV2A_SOURCE_ARRAYS && draw->indices != NULL;
    uint32_t batch = ++gx->batch_stamp;
    unsigned runs = 0, n;
    bool changed = false;

    // (each vertex made: its element as the fetch takes it, wl_nv2a_fetch_element's, and where its
    // words go; the draw's and the tables' addresses in locals, which the stores would otherwise
    // have the compiler load again for each vertex; or into the draw's slots)
    if (gx->made.ring_on) {
        if (gx->made.stride == 0) {
            made_place(gx, made_stride(gx, plan, layout != NULL));
            if (gx->made.blocked) {
                return false; // (nothing written: the draw skipped, backend_draw)
            }
        }
        // (the words wanted: made_slots)
        runs = made_slots(gx, draw, first, count, indexed,
                          layout != NULL || !gx->made.indexed || plan->landing || !switched_on(SWITCH_OLD_SLOTS) ||
                              gx->made.words_wanted);
    } else if (indexed) {
        const uint32_t *indices = draw->indices + first;
        const uint32_t stamp = gx->memo_stamp, index_base = draw->index_base;
        struct WlNv2aGxMemo *const memo = gx->memo;
        uint32_t *const memo_batch = gx->memo_batch;
        PackedVertex *const memo_vertices = gx->memo_vertices, *const batch_made = gx->batch.made;
        const uint32_t **const words = gx->batch.words;

        for (n = 0; n < count; n++) {
            uint32_t index = indices[n], slot = index & (MEMO - 1u);
            struct WlNv2aGxMemo *m = &memo[slot];
            PackedVertex *made;

            if (m->stamp == stamp && m->index == index) {
                memo_batch[slot] = batch;
                words[n] = memo_vertices[slot].w;
                continue;
            }
            if (m->stamp != stamp || memo_batch[slot] != batch) {
                m->stamp = stamp;
                m->index = index;
                memo_batch[slot] = batch;
                made = &memo_vertices[slot];
            } else {
                made = &batch_made[runs];
            }
            words[n] = made->w;
            gx->batch.elements[runs] = index - index_base;
            gx->batch.words_made[runs] = made->w;
            gx->batch.run_vertices[runs] = made;
            runs++;
        }
    } else {
        for (n = 0; n < count; n++) {
            PackedVertex *made = &gx->batch.made[n];

            gx->batch.words[n] = made->w;
            gx->batch.elements[n] = first + n;
            gx->batch.words_made[n] = made->w;
            gx->batch.run_vertices[n] = made;
        }
        runs = count;
    }
    gx->stats.vertices_reused += count - runs;
    if ((plan->xf == NULL || !plan->xf->full) && runs != 0) {
        const WlXboxVshFusedForm *form = fused_for(gx, plan, layout, runs);

        if (form != NULL) {
            // (the element after the last its own: the line the form asks for there is one it has read)
            gx->batch.elements[runs] = gx->batch.elements[runs - 1u];
            gx->fused.elements = gx->batch.elements;
            gx->fused.words = gx->batch.words_made;
#if WL_NV2A_COLOR_PAIRED
            // (gqrsaveold: the forms' old set-and-restore of GQR6 and GQR7, around the call)
            if (!switched_on3(SWITCH3_GQR_SAVE_OLD)) {
                const WlNv2aGqrSaved gqr = wl_nv2a_gqr_save_set();
                const bool traced = wl_nv2a_fptrace_on && wl_nv2a_fptrace_fused_begin(&gx->fused);

                form->run((const float (*)[4])k->constants, &gx->fused, runs, plan->live);
                if (traced) { // (nv2a_fptrace.h)
                    wl_nv2a_fptrace_fused_end(gx->pipeline.program, form, (const float (*)[4])k->constants, &gx->fused, runs, plan->live, plan->words);
                }
                wl_nv2a_gqr_set(gqr.gqr6, gqr.gqr7);
            } else
#endif
            {
                const bool traced = wl_nv2a_fptrace_on && wl_nv2a_fptrace_fused_begin(&gx->fused);

                form->run((const float (*)[4])k->constants, &gx->fused, runs, plan->live);
                if (traced) { // (nv2a_fptrace.h)
                    wl_nv2a_fptrace_fused_end(gx->pipeline.program, form, (const float (*)[4])k->constants, &gx->fused, runs, plan->live, plan->words);
                }
            }
            gx->stats.vertices_fused += runs;
#ifdef WL_XBOX_FUSED_CHECK
            fused_check(gx, k, draw, plan, runs, form);
#endif
            goto made;
        }
    }
    changed = vertices_general(gx, k, draw, plan, layout, runs);
made:
    // (the slots' new vertices written back for GX; flushlate: by backend_draw_body once the clip guard has read them)
    if (gx->made.ring_on && !gx->made.flush_late) {
        made_flush(gx);
    }
    return changed;
}

// the one input register (bit) an output's components read, 0 for none, ~0u for more or not affine
static unsigned xf_source(const unsigned long *components, unsigned count) {
    unsigned long all = 0;
    unsigned c;

    for (c = 0; c < count; c++) {
        all |= components[c];
    }
    if (all & WL_XBOX_VSH_NOT_AFFINE) {
        return ~0u;
    }
    all &= 0xFFFFu;
    return (all & (all - 1u)) != 0 ? ~0u : (unsigned)all;
}

static unsigned bit_index(unsigned bit) {
    unsigned n = 0;

    while (bit > 1u) {
        bit >>= 1;
        n++;
    }
    return n;
}

// the program's verdict for the outputs a draw reads: whether its position may go to the transform
// unit (an affine function of v0), and whether all of them may (*full)
// the program's analysis into gx->xf_dependencies: kept, or made and kept in place of the least used
static void xf_analysis(WlNv2aGx *gx, const WlXboxVshProgram *program) {
    struct XfAnalysis *slot = &gx->xf_analyses[0];
    unsigned i;

    gx->xf_analysis_use++;
    for (i = 0; i < XF_ANALYSES; i++) {
        struct XfAnalysis *a = &gx->xf_analyses[i];

        if (a->used != 0 && a->program == program && a->serial == program->serial) {
            a->used = gx->xf_analysis_use;
            gx->xf_dependencies = a->dependencies;
            return;
        }
        if (a->used < slot->used) {
            slot = a;
        }
    }
    wl_xbox_vsh_analyze(program, &gx->xf_dependencies);
    slot->program = program;
    slot->serial = program->serial;
    slot->used = gx->xf_analysis_use;
    slot->dependencies = gx->xf_dependencies;
}

static bool xf_structure(WlNv2aGx *gx, unsigned live, bool *full) {
    const WlXboxVshProgram *program = gx->pipeline.program;
    const WlXboxVshDependencies *d = &gx->xf_dependencies;
    unsigned stage;

    if (program == gx->xf_program && gx->pipeline.compiled == gx->xf_compiled && live == gx->xf_live) {
        *full = gx->xf_full;
        return gx->xf_eligible;
    }
    if (program != gx->xf_program || gx->pipeline.compiled != gx->xf_compiled) {
        xf_analysis(gx, program);
    }
    gx->xf_program = program;
    gx->xf_compiled = gx->pipeline.compiled;
    gx->xf_live = live;
    gx->xf_eligible = gx->xf_full = *full = false;
    // (the clip-space position, or a screen-space one, from v0 alone)
    if (xf_source(d->clip_captured ? d->clip : d->position, 4) != 1u) {
        return false;
    }
    gx->xf_eligible = true;
    gx->xf_partial = WL_NV2A_GX_XF_INDEXED;
    if (live & (WL_XBOX_VSH_LIVE_FOG | WL_XBOX_VSH_LIVE_POINT_SIZE | WL_XBOX_VSH_LIVE_BACK)) {
        gx->xf_partial = WL_NV2A_GX_XF_POS_OUTPUTS;
    } else if (((live & WL_XBOX_VSH_LIVE_D0) && xf_source(d->d0, 4) == ~0u) ||
               ((live & WL_XBOX_VSH_LIVE_D1) && xf_source(d->d1, 4) == ~0u)) {
        gx->xf_partial = WL_NV2A_GX_XF_POS_COLOR;
    }
    for (stage = 0; gx->xf_partial == WL_NV2A_GX_XF_INDEXED && stage < WL_NV2A_TEXTURES; stage++) {
        if ((live & ((unsigned)WL_XBOX_VSH_LIVE_T0 << stage)) && xf_source(d->t[stage], 4) == ~0u) {
            gx->xf_partial = WL_NV2A_GX_XF_POS_TEXCOORD;
        }
    }
    gx->xf_full = gx->xf_partial == WL_NV2A_GX_XF_INDEXED;
    *full = gx->xf_full;
    return true;
}

static bool same4(const float *a, float x, float y, float z, float w) {
    return a[0] == x && a[1] == y && a[2] == z && a[3] == w;
}

// A colour affine in one input register, value = k + M v (from the probes: k at the zero vector, M's
// columns at the basis), as GX's lighting makes it (wl_gx_direct_lighting): each of its parts (r, g, b
// and a) either the same at every vertex or the ambient plus the signed dot product of the input as a
// normal and one direction, times a colour, the r, g, b scales of one sign. Into xf's lit channels
// (c's two: 2c the colour, 2c + 1 the alpha), their directions and colours (the scale of each kept in
// lit_scale for lit_finish), and k into the constant word; false when it is not of that form, or its
// input not a normal GX can take (more than three numbers: the w of four, or of a two floats and w).
static bool lit_plan(XfPlan *xf, const WlNv2aDraw *draw, unsigned c, unsigned source, const float *zero,
                     const float *const basis[4], float lit_scale[4][4]) {
    unsigned r = bit_index(source), part, i, j;
    const WlNv2aAttrib *attrib = &draw->attribs[r];
    bool w_one = !(attrib->size >= 4u || (attrib->type == WL_NV2A_VTX_F && attrib->size == 7u));
    float k[4], rows[4][3], color[4];

    if (!(draw->streamed & source) || (xf->lit != 0 && xf->normal_source != r)) {
        return false;
    }
    for (i = 0; i < 4; i++) {
        float w = basis[3][i] - zero[i];

        // (a w of 1 at every vertex adds its column to k; one read from the vertex is beyond a normal)
        if (w != 0.0f && !w_one) {
            return false;
        }
        k[i] = zero[i] + (w_one ? w : 0.0f);
        for (j = 0; j < 3; j++) {
            rows[i][j] = basis[j][i] - zero[i];
        }
    }
    for (part = 0; part < 2; part++) {
        unsigned first = part == 0 ? 0u : 3u, last = part == 0 ? 3u : 4u, best = first;
        float best_length = 0.0f, length;

        for (i = first; i < last; i++) {
            length = rows[i][0] * rows[i][0] + rows[i][1] * rows[i][1] + rows[i][2] * rows[i][2];
            if (length > best_length) {
                best_length = length;
                best = i;
            }
        }
        if (best_length == 0.0f) {
            // (the same at every vertex: the constant word's)
            continue;
        }
        length = sqrtf(best_length);
        for (i = first; i < last; i++) {
            // (row i a multiple t of the longest, t >= 0)
            float t = (rows[i][0] * rows[best][0] + rows[i][1] * rows[best][1] + rows[i][2] * rows[best][2]) /
                      best_length;

            if (t < 0.0f) {
                return false;
            }
            for (j = 0; j < 3; j++) {
                if (fabsf(rows[i][j] - t * rows[best][j]) > 1.0e-5f * length) {
                    return false;
                }
            }
            color[i] = t * length;
        }
        for (i = first; i < last; i++) {
            // (the ambient a byte: none below 0)
            if (k[i] < -1.0e-6f) {
                return false;
            }
        }
        xf->lit |= 1u << (2u * c + part);
        for (j = 0; j < 3; j++) {
            xf->lighting.direction[2u * c + part][j] = rows[best][j] / length;
        }
        for (i = first; i < last; i++) {
            lit_scale[2u * c + part][i] = color[i];
        }
    }
    xf->normal_source = r;
    xf->color_word[c] = wl_nv2a_color_word(k);
    for (i = 0; i < 4; i++) {
        xf->lighting.ambient[c][i] = (uint8_t)(wl_nv2a_color_word((const float[4]){k[i], 0.0f, 0.0f, 0.0f}) >> 24);
    }
    return true;
}

// The lit channels' normal matrix and lights' colours. GX's transform unit makes the transformed normal of unit
// length before it lights (RVL SDK GX.pdf 5.1 p34, 6.3 p44), so the matrix is the identity and each light's
// colour its scale (true: a scale over 1, clamped at 255, a colour no light of GX's can give whole). With
// xfnormold, as before: the normal matrix the largest scale and the colours each scale over it (exact only where
// the normal is not made of unit length, the host's GX before gx-vertex-xf)
static bool lit_finish(XfPlan *xf, const float lit_scale[4][4]) {
    float most = 0.0f;
    unsigned n, i;
    bool over = false;

    if (switched_on3(SWITCH3_XF_NORM_OLD)) {
        memset(xf->lighting.normal_matrix, 0, sizeof xf->lighting.normal_matrix);
        for (i = 0; i < 3; i++) {
            xf->lighting.normal_matrix[i][i] = 1.0f;
        }
        for (n = 0; n < 4; n++) {
            for (i = 0; i < 4; i++) {
                float v = (xf->lit & (1u << n)) ? lit_scale[n][i] * 255.0f + 0.5f : 0.0f;

                over |= v >= 256.0f;
                xf->lighting.color[n][i] = (uint8_t)(v > 255.0f ? 255.0f : v);
            }
        }
        return over;
    }

    for (n = 0; n < 4; n++) {
        for (i = 0; i < 4; i++) {
            if ((xf->lit & (1u << n)) && lit_scale[n][i] > most) {
                most = lit_scale[n][i];
            }
        }
    }
    memset(xf->lighting.normal_matrix, 0, sizeof xf->lighting.normal_matrix);
    for (i = 0; i < 3; i++) {
        xf->lighting.normal_matrix[i][i] = most;
    }
    for (n = 0; n < 4; n++) {
        for (i = 0; i < 4; i++) {
            float v = (xf->lit & (1u << n)) && most > 0.0f ? lit_scale[n][i] / most * 255.0f + 0.5f : 0.0f;

            xf->lighting.color[n][i] = (uint8_t)(v > 255.0f ? 255.0f : v);
        }
    }
    return false;
}

// Whether the draw's input `source` (one bit), taken by GX's lighting as a normal, is of unit length at each
// vertex: GX's transform unit makes the transformed normal of unit length before it lights (RVL SDK GX.pdf 5.1
// p34, 6.3 p44), where the Xbox's program takes the dot product with the input as it is, so GX lights only such
// inputs alike. From the vertex array cache's copy where it keeps one (its conversion notes the lengths), else
// each vertex fetched; not asked with xfnormold (counted: xf_lit_nonunit)
static bool xf_normals_unit(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, unsigned source) {
    unsigned r = bit_index(source);
    bool unit = true;
    uint32_t v;

    if (!switched_on3(SWITCH3_XF_NORM_OLD) || !(draw->streamed & source)) {
        return true;
    }
    if (draw->source == WL_NV2A_SOURCE_ARRAYS && wl_nv2a_vcache_on(&gx->vertices) &&
        draw->index_last - draw->index_base < WL_NV2A_VCACHE_SPAN &&
        wl_nv2a_vcache_get(&gx->vertices, gx->dev, &draw->attribs[r], draw->index_base, draw->index_last,
                           WL_NV2A_VCACHE_NORMAL) != NULL) {
        unit = wl_nv2a_vcache_last_unit(&gx->vertices);
    } else {
        for (v = 0; v < draw->count && unit; v++) {
            float inputs[WL_NV2A_ATTRIBS][4];
            const float *n = inputs[r];

            wl_nv2a_draw_fetch_some(draw, k, v, source, inputs);
            unit = fabsf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2] - 1.0f) <= WL_NV2A_VCACHE_UNIT;
        }
    }
    gx->stats.xf_lit_nonunit += unit ? 0u : 1u;
    return unit;
}

// The draw's transform unit plan, or false for the processor's: the structure, then the probes (the
// position's w 1 where the draw is in screen space; each colour passed as it is or constant; no
// sphere map; a projected stage's q 1; a stage's input the position or a coordinate of two
// components). The fetch's registers are written by the probes: called before the draw's fetch.
static bool xf_prepare(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, const DrawPlan *plan,
                       bool count_pixels, XfPlan *xf) {
    // (the probes: every input register the same; Z the zero vector, X Y Z W the basis, then the
    // basis's x, y and z with w 1. A linear form of v0 gives each column exactly at X, Y, Z, W, so two
    // programs that compute the same transform give the same matrix: their passes over the same
    // geometry keep the same depths)
    enum { P_ZERO, P_X, P_Y, P_Z, P_W, P_X1, P_Y1, P_Z1 };
    static const float probe[XF_PROBES][4] = {
        {0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f, 1.0f}};
    const WlXboxVshDependencies *d = &gx->xf_dependencies;
    const WlXboxVshOutput *o = gx->xf_probe_out;
    unsigned n, a, stage, c, row;
    uint32_t reads;
    float rows[4][4], lit_scale[4][4] = {{0.0f}};
    bool full;

    if (gx->cfg.no_xf || gx->pipeline.program == NULL || count_pixels || draw->count < XF_MIN_VERTICES ||
        draw->source == WL_NV2A_SOURCE_IMMEDIATE) {
        gx->xf_why = gx->cfg.no_xf                         ? WL_NV2A_GX_XF_OFF
                     : gx->pipeline.program == NULL        ? WL_NV2A_GX_XF_FIXED
                     : count_pixels                        ? WL_NV2A_GX_XF_COUNTING
                     : draw->count < XF_MIN_VERTICES       ? WL_NV2A_GX_XF_EMPTY
                                                           : WL_NV2A_GX_XF_IMMEDIATE;
        return false;
    }
    if (!xf_structure(gx, plan->live, &full)) {
        gx->xf_why = WL_NV2A_GX_XF_STRUCTURE;
        return false;
    }
    gx->xf_why = gx->xf_partial;
    // (the position an F3 array: w 1 for every vertex)
    if (!(draw->streamed & 1u) || draw->attribs[0].type != WL_NV2A_VTX_F || draw->attribs[0].size != 3) {
        gx->xf_why = WL_NV2A_GX_XF_POSITION;
        return false;
    }
    // (another pass over its vertices the processor's: this one too, pass-route)
    if (gx->pass_cpu_now) {
        gx->xf_why = WL_NV2A_GX_XF_PASSES;
        gx->stats.pass_routed_draws++;
        gx->stats.pass_routed_vertices += draw->count;
        return false;
    }
    // (each probe in the input registers the draw's outputs read, as the draw's fetch fills only those)
    // (kept from the last draw of the same program and constants: probes_kept)
    if (!probes_kept(gx, &gx->xf_probe_key, k, plan->live)) {
        reads = wl_nv2a_pipeline_inputs(&gx->pipeline, plan->live);
        for (n = 0; n < XF_PROBES; n++) {
            for (a = 0; a < WL_NV2A_ATTRIBS; a++) {
                if (reads & (1u << a)) {
                    memcpy(gx->batch.inputs[n][a], probe[n], sizeof probe[n]);
                }
            }
        }
        wl_nv2a_pipeline_vertices(&gx->pipeline, k, (const float (*)[WL_NV2A_ATTRIBS][4])gx->batch.inputs,
                                  XF_PROBES, plan->live, gx->xf_probe_out, &gx->batch.work);
    }
    memset(xf, 0, sizeof *xf);
    xf->attributes = 1u;
    if (gx->projection.perspective) {
        // (x w, y w, -w) in pixels, as vertices_pack makes them from the clip-space position
        float to_x = plan->to_sx != 0.0f ? plan->scale[0] * plan->to_sx : plan->scale[0] / plan->sx;
        float to_y = plan->to_sy != 0.0f ? plan->scale[1] * plan->to_sy : plan->scale[1] / plan->sy;
        float w_x = (plan->to_sx != 0.0f ? plan->offset[0] * plan->to_sx : plan->offset[0] / plan->sx) + g_pixel_half;
        float w_y = (plan->to_sy != 0.0f ? plan->offset[1] * plan->to_sy : plan->offset[1] / plan->sy) + g_pixel_half;

        if (!o[P_W].clip_captured) {
            gx->xf_why = WL_NV2A_GX_XF_CLIP_W;
            return false;
        }
        for (row = 0; row < 4; row++) {
            for (c = 0; c < 3; c++) {
                rows[row][c] = o[P_X + c].clip[row] - o[P_ZERO].clip[row];
            }
            rows[row][3] = o[P_W].clip[row];
        }
        for (c = 0; c < 4; c++) {
            xf->position[0][c] = rows[0][c] * to_x + rows[3][c] * w_x;
            xf->position[1][c] = rows[1][c] * to_y + rows[3][c] * w_y;
            xf->position[2][c] = -rows[3][c];
        }
    } else {
        // (screen space: w 1 for the vertices, each a point with w 1)
        for (row = 0; row < 4; row++) {
            for (c = 0; c < 3; c++) {
                rows[row][c] = o[P_X1 + c].position[row] - o[P_W].position[row];
            }
            rows[row][3] = o[P_W].position[row];
        }
        if (d->clip_captured) {
            for (n = P_W; n < XF_PROBES; n++) {
                if (o[n].clip[3] != 1.0f) {
                    gx->xf_why = WL_NV2A_GX_XF_SCREEN;
                    return false;
                }
            }
        }
        for (c = 0; c < 4; c++) {
            xf->position[0][c] = rows[0][c] / plan->sx;
            xf->position[1][c] = rows[1][c] / plan->sy;
            xf->position[2][c] = rows[2][c] / plan->depth_max;
        }
        xf->position[0][3] += g_pixel_half;
        xf->position[1][3] += g_pixel_half;
        xf->position[2][3] -= 1.0f;
        // (the depth as the processor's draw clamps it to [0, 1] (as_depth), where GX clips: one the
        // same at every vertex clamped here, and one that varies with the position, which might leave
        // the range at a vertex the transform unit cannot clamp, left to the processor)
        if (xf->position[2][0] != 0.0f || xf->position[2][1] != 0.0f || xf->position[2][2] != 0.0f) {
            gx->xf_why = WL_NV2A_GX_XF_SCREEN;
            return false;
        }
        if (!(xf->position[2][3] >= -1.0f)) {
            xf->position[2][3] = -1.0f;
        } else if (xf->position[2][3] > 0.0f) {
            xf->position[2][3] = 0.0f;
        }
    }
    xf->full = full;
    xf->words = plan->words;
    if (!full) {
        return true;
    }
    if (plan->dependent != 0) {
        // (a dependent lookup's coordinate or colour made per vertex: dependent_lookups)
        xf->full = false;
        gx->xf_why = WL_NV2A_GX_XF_POS_SPHERE;
        return true;
    }
    // the colours: an input passed as it is, or the same at every probe
    for (c = 0; c < plan->colors; c++) {
        const unsigned long *dc = c == 0 ? d->d0 : d->d1;
        unsigned source = xf_source(dc, 4);

        if (c == 0 ? !(plan->channels & 1u) : !(plan->channels & 2u)) {
            xf->color_source[c] = -1;
            xf->color_word[c] = 0;
            continue;
        }
        if (source == 0) {
            xf->color_source[c] = -1;
            xf->color_word[c] = wl_nv2a_color_word(c == 0 ? o[0].d0 : o[0].d1);
            continue;
        }
        for (n = 0; n < XF_PROBES; n++) {
            const float *value = c == 0 ? o[n].d0 : o[n].d1;

            if (!same4(value, probe[n][0], probe[n][1], probe[n][2], probe[n][3])) {
                break;
            }
        }
        if (n < XF_PROBES) {
            // (not passed as it is: lit by GX from the input as a normal, or the processor's)
            const float *basis[4] = {c == 0 ? o[P_X].d0 : o[P_X].d1, c == 0 ? o[P_Y].d0 : o[P_Y].d1,
                                     c == 0 ? o[P_Z].d0 : o[P_Z].d1, c == 0 ? o[P_W].d0 : o[P_W].d1};

            if (gx->cfg.no_xf_light || !xf_normals_unit(gx, k, draw, source) || !lit_plan(xf, draw, c, source, c == 0 ? o[P_ZERO].d0 : o[P_ZERO].d1, basis,
                                                 lit_scale)) {
                xf->full = false;
                gx->xf_why = WL_NV2A_GX_XF_POS_COLOR_MIX;
                return true;
            }
            xf->color_source[c] = -1;
            xf->attributes |= source;
            continue;
        }
        if (!(draw->streamed & source) && g_draw_cuts) {
            // (passed as it is from an input the draw does not stream: the attribute's current
            // value at every vertex, wl_nv2a_fetch_constants', a constant word. As an array, the
            // vertex cache has none to keep for it, and the whole draw was sent: d40's 141 draws a
            // frame)
            xf->color_source[c] = -1;
            xf->color_word[c] = wl_nv2a_color_word(k->current[bit_index(source)]);
            continue;
        }
        xf->color_source[c] = (int)bit_index(source);
        xf->attributes |= source;
    }
    if (xf->lit != 0) {
        if (lit_finish(xf, (const float (*)[4])lit_scale)) {
            gx->stats.xf_lit_over++;
        }
    }
    // the stages
    xf->words = 3u + (xf->lit != 0 ? 3u : 0u) + plan->colors;
    for (stage = 0; stage < WL_NV2A_TEXTURES; stage++) {
        const StagePlan *sp = &plan->stages[stage];
        unsigned source, r;

        if (!(plan->texcoords & (1u << stage))) {
            continue;
        }
        source = xf_source(d->t[stage], 4);
        if (sp->sphere || source == ~0u) {
            xf->full = false;
            gx->xf_why = sp->sphere ? WL_NV2A_GX_XF_POS_SPHERE : WL_NV2A_GX_XF_POS_TEXCOORD;
            break;
        }
        if (sp->projective) {
            for (n = P_W; n < XF_PROBES && o[n].t[stage][3] == 1.0f; n++) {
            }
            if (n < XF_PROBES) {
                xf->full = false;
                gx->xf_why = WL_NV2A_GX_XF_POS_PROJECTIVE;
                break;
            }
        }
        if (source == 1u || source == 0u) {
            // (from the position, or a constant: a generator from the position)
            xf->stage_source[stage] = WL_XBOX_VSH_INPUT_COUNT;
        } else {
            r = bit_index(source);
            // (a coordinate of more than two components is beyond the vertex's s, t)
            if (!(draw->streamed & source) || draw->attribs[r].size > 2u) {
                xf->full = false;
                gx->xf_why = WL_NV2A_GX_XF_POS_COORD;
                break;
            }
            xf->stage_source[stage] = r;
            xf->attributes |= source;
            xf->words += 2u;
        }
        for (row = 0; row < 2; row++) {
            float scale = !sp->linear ? 1.0f : row == 0 ? sp->to_s : sp->to_t;
            float base = o[P_ZERO].t[stage][row];

            xf->stage_matrix[stage][row][0] = (o[P_X].t[stage][row] - base) * scale;
            xf->stage_matrix[stage][row][1] = (o[P_Y].t[stage][row] - base) * scale;
            xf->stage_matrix[stage][row][2] =
                xf->stage_source[stage] == WL_XBOX_VSH_INPUT_COUNT ? (o[P_Z].t[stage][row] - base) * scale : 0.0f;
            xf->stage_matrix[stage][row][3] = o[P_W].t[stage][row] * scale;
        }
    }
    if (xf->full && xf->words > PACKED_WORDS) {
        // (a lit draw's normal beyond a sent vertex's words)
        xf->full = false;
        gx->xf_why = WL_NV2A_GX_XF_POS_COLOR_MIX;
    }
    if (!xf->full) {
        xf->words = plan->words;
        xf->attributes = 1u;
        xf->lit = 0;
    }
    return true;
}

// The arrays of a draw through the transform unit alone, from the vertex cache: its position, each
// colour passed from the vertices and each stage's coordinate read by GX at the draw's indices less
// its least (their arrays from that element on), into arrays[WL_GX_DIRECT_ARRAY_*], the layout's
// indexed attributes set (a constant colour is still sent). false (the vertices sent as before) when
// the cache is off, the draw is not from arrays or its indices are beyond 16 bits of its least, or an
// array cannot be kept.
// The elements GX may read by a 16-bit index from one array's base: an index of 0xFFFF is a vertex to skip
// (RVL SDK GX.pdf 4.2 p14; a primitive skips all its vertices or none, the Advanced GX guide's chapter 15), so
// a draw's indices span 0xFFFF elements at most; idxffffold: WL_NV2A_VCACHE_SPAN's 65536, as before (counted)
static uint32_t index_span(WlNv2aGx *gx, const WlNv2aDraw *draw) {
    if (draw->index_last - draw->index_base == 0xFFFFu) {
        gx->stats.index_ffff_draws++;
    }
    return switched_on3(SWITCH3_INDEX_FFFF_OLD) ? 0xFFFFu : WL_NV2A_VCACHE_SPAN;
}

static bool xf_arrays(WlNv2aGx *gx, const WlNv2aDraw *draw, const DrawPlan *plan, const XfPlan *xf,
                      WlGxDirectLayout *layout, const void *arrays[WL_GX_DIRECT_ARRAY_NORMAL + 1]) {
    unsigned c, stage;
    uint16_t indexed = 1u << WL_GX_DIRECT_ARRAY_POSITION;

    if (!wl_nv2a_vcache_on(&gx->vertices) || draw->source != WL_NV2A_SOURCE_ARRAYS ||
        draw->index_last - draw->index_base >= index_span(gx, draw)) {
        gx->xf_why = draw->source == WL_NV2A_SOURCE_ARRAYS && wl_nv2a_vcache_on(&gx->vertices) ? WL_NV2A_GX_XF_SENT_SPAN
                                                                                               : WL_NV2A_GX_XF_SENT_SOURCE;
        return false;
    }
    gx->xf_why = WL_NV2A_GX_XF_SENT_ARRAY;
    for (c = 0; c < plan->colors && c < 2u; c++) {
        if (xf->color_source[c] < 0) {
            continue;
        }
        arrays[WL_GX_DIRECT_ARRAY_COLOR0 + c] =
            wl_nv2a_vcache_get(&gx->vertices, gx->dev, &draw->attribs[xf->color_source[c]], draw->index_base,
                               draw->index_last, WL_NV2A_VCACHE_COLOR);
        if (arrays[WL_GX_DIRECT_ARRAY_COLOR0 + c] == NULL) {
            return false;
        }
        indexed |= (uint16_t)(1u << (WL_GX_DIRECT_ARRAY_COLOR0 + c));
    }
    if (xf->lit != 0) {
        arrays[WL_GX_DIRECT_ARRAY_NORMAL] = wl_nv2a_vcache_get(&gx->vertices, gx->dev, &draw->attribs[xf->normal_source],
                                                               draw->index_base, draw->index_last, WL_NV2A_VCACHE_NORMAL);
        if (arrays[WL_GX_DIRECT_ARRAY_NORMAL] == NULL) {
            return false;
        }
        indexed |= (uint16_t)(1u << WL_GX_DIRECT_ARRAY_NORMAL);
    }
    arrays[WL_GX_DIRECT_ARRAY_POSITION] = wl_nv2a_vcache_get(&gx->vertices, gx->dev, &draw->attribs[0],
                                                             draw->index_base, draw->index_last, WL_NV2A_VCACHE_POSITION);
    if (arrays[WL_GX_DIRECT_ARRAY_POSITION] == NULL) {
        return false;
    }
    for (stage = 0; stage < WL_NV2A_TEXTURES; stage++) {
        if (!(layout->texcoords & (1u << stage))) {
            continue;
        }
        arrays[WL_GX_DIRECT_ARRAY_TEXCOORD0 + stage] =
            wl_nv2a_vcache_get(&gx->vertices, gx->dev, &draw->attribs[xf->stage_source[stage]], draw->index_base,
                               draw->index_last, WL_NV2A_VCACHE_TEXCOORD);
        if (arrays[WL_GX_DIRECT_ARRAY_TEXCOORD0 + stage] == NULL) {
            return false;
        }
        indexed |= (uint16_t)(1u << (WL_GX_DIRECT_ARRAY_TEXCOORD0 + stage));
    }
    layout->indexed = indexed;
    return true;
}

static WlGxDirectPrim gx_primitive(uint32_t primitive) {
    switch (primitive) {
    case WL_NV2A_PRIM_POINTS:
        return WL_GX_DIRECT_POINTS;
    case WL_NV2A_PRIM_LINES:
        return WL_GX_DIRECT_LINES;
    case WL_NV2A_PRIM_LINE_LOOP:
    case WL_NV2A_PRIM_LINE_STRIP:
        return WL_GX_DIRECT_LINE_STRIP;
    case WL_NV2A_PRIM_TRIANGLE_STRIP:
    case WL_NV2A_PRIM_QUAD_STRIP:
        return WL_GX_DIRECT_TRIANGLE_STRIP;
    case WL_NV2A_PRIM_TRIANGLE_FAN:
    case WL_NV2A_PRIM_POLYGON:
        return WL_GX_DIRECT_TRIANGLE_FAN;
    case WL_NV2A_PRIM_QUADS:
        return WL_GX_DIRECT_QUADS;
    default:
        return WL_GX_DIRECT_TRIANGLES;
    }
}

static float area2(const float a[2], const float b[2], const float c[2]) {
    return (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]);
}

// a vertex's landing (vertices_pack's x, y) into the draw's triangles' areas: what a pixel count without
// a depth test would say
static void landing_area(uint32_t primitive, const PackedVertex *vertex, uint32_t *seen_count, float corners[3][2],
                         float *area) {
    float here[2] = {vertex->x, vertex->y};
    uint32_t seen = *seen_count;

    switch (primitive) {
    case WL_NV2A_PRIM_TRIANGLES:
        memcpy(corners[seen % 3u], here, sizeof here);
        if (seen % 3u == 2u) {
            *area += fabsf(area2(corners[0], corners[1], corners[2]));
        }
        break;
    case WL_NV2A_PRIM_TRIANGLE_STRIP:
    case WL_NV2A_PRIM_QUAD_STRIP:
        memcpy(corners[seen % 3u], here, sizeof here);
        if (seen >= 2u) {
            *area += fabsf(area2(corners[0], corners[1], corners[2]));
        }
        break;
    case WL_NV2A_PRIM_TRIANGLE_FAN:
    case WL_NV2A_PRIM_POLYGON:
    case WL_NV2A_PRIM_QUADS:
        if (primitive == WL_NV2A_PRIM_QUADS && seen % 4u == 0u) {
            memcpy(corners[0], here, sizeof here);
        } else if (seen == 0u) {
            memcpy(corners[0], here, sizeof here);
        } else {
            if ((primitive == WL_NV2A_PRIM_QUADS ? seen % 4u : seen) >= 2u) {
                *area += fabsf(area2(corners[0], corners[1], here));
            }
            memcpy(corners[1], here, sizeof here);
        }
        break;
    default:
        break;
    }
    *seen_count = seen + 1u;
}

// a vertex as vertices_pack made it (landing x, y; its position words) as the EFB's x, y and GX's
// depth 0..1, the projection_load's mapping (the far plane's scale; the polygon offset left out)
static void query_vertex(const WlNv2aGx *gx, const PackedVertex *vertex, float out[3]) {
    float z, d;

    memcpy(&z, &vertex->w[2], sizeof z);
    out[0] = vertex->x;
    out[1] = vertex->y;
    if (gx->projection.perspective) {
        // (z is -w)
        float scale = perspective_scale(gx->window_cull, gx->projection.a);

        d = z < 0.0f ? (gx->projection.a + gx->projection.b / -z) * scale : 0.0f;
    } else {
        // (z is the depth less 1)
        d = (z + 1.0f) * g_depth_scale;
    }
    out[2] = d;
}

// an occlusion query's vertices tested against the EFB's depth (query_count), at most
#define QUERY_VERTICES 16u
// and at most this many of its pixels read (a grid over a larger query, each read standing for its cell)
#define QUERY_READS 64u
// A query the grid found hidden is read again on a finer one, at most this many reads (querysureold: not): a light
// seen through a gap narrower than a cell, that the NV2A counts some pixels of, was answered 0, and Halo takes a 0 for
// gone (its flare's brightness 0 at once, faded back in over four frames: a one-frame pop)
#define QUERY_READS_FINE 1024u
// how far, in steps of the depth buffer's 2^24, a query's depth may lie behind the EFB's and still pass (querysureold:
// none): GX's depth is the NV2A's through a fitted projection (FIT_TOLERANCE, 8 steps at the vertices it was fitted
// from, more between), so a query within that of a surface may fail where the NV2A's passes. Erring towards seen
#define QUERY_SLACK 64u

// whether depth `z` (0..0xFFFFFF) passes the draw's depth test against `stored`, `z` moved up to `slack` steps
// towards passing
static bool query_passes(uint32_t func, uint32_t z, uint32_t stored, uint32_t slack) {
    uint32_t nearer = z > slack ? z - slack : 0u, farther = z + slack;

    switch (func) {
    case WL_NV2A_FUNC_NEVER:
        return false;
    case WL_NV2A_FUNC_LESS:
        return nearer < stored;
    case WL_NV2A_FUNC_EQUAL:
        return nearer <= stored && stored <= farther;
    case WL_NV2A_FUNC_LEQUAL:
        return nearer <= stored;
    case WL_NV2A_FUNC_GREATER:
        return farther > stored;
    case WL_NV2A_FUNC_NOTEQUAL:
        return slack != 0u || z != stored;
    case WL_NV2A_FUNC_GEQUAL:
        return farther >= stored;
    default:
        return true;
    }
}

// what query_triangle's cells are tested with
typedef struct QueryCells {
    const WlNv2aGx *gx;
    uint32_t func, slack;
    bool narrow;
} QueryCells;

// a cell inside a query's triangle (wl_nv2a_query_walk's): its depth against the EFB's
static int query_cell(void *user, float x, float y, float depth) {
    const QueryCells *q = user;
    const WlNv2aGx *gx = q->gx;
    uint32_t z, stored;
    float ex;

    depth = gx->query_layer != 0xFFu ? wl_nv2a_stencil_depth((WlNv2aStencilLayer)gx->query_layer, depth) : depth;
    z = (uint32_t)(depth * 16777215.0f + 0.5f);
    // (the back buffer of a picture drawn narrow: its depth read at the EFB's column of the cell)
    ex = q->narrow ? (float)gx->narrow_x + x * (float)gx->narrow_w / (float)gx->cfg.width : x;
    stored = wl_gx_peek_z((int)ex, (int)y);
    if (stored > 0xFFFFFFu) {
        return -1;
    }
    return query_passes(q->func, z, stored, q->slack) ? 1 : 0;
}

// The pixels of an occlusion query's triangle (a, b, c: EFB x, y and GX's depth 0..1) that pass the
// draw's depth test against the EFB's depth, read at pixel centres (a grid of cells over a large
// one, `reads` reads at most, each counting for its cell; *coarse set when a cell is more than a pixel), the test
// moved `slack` steps towards passing (nv2a_query.h: the walk, bounded in whole cells). -1 when the EFB cannot be
// read or the walk looked past any grid's cells; 0 for a corner not a number, infinite or absurdly far.
static float query_triangle(const WlNv2aGx *gx, const float a[3], const float b[3], const float c[3],
                            uint32_t func, uint32_t reads, uint32_t slack, bool *coarse) {
    WlNv2aQueryWalk walk = {gx->view_w, gx->view_h, reads, wl_nv2a_fix_on(WL_NV2A_FIX_QUERY_SURE),
                            wl_nv2a_fix_on(WL_NV2A_FIX_QUERY_EDGE)};
    QueryCells q = {gx, func, slack, gx->narrow && gx->owner == NULL};
    WlNv2aQueryEnd end;
    float passed = wl_nv2a_query_walk(&walk, a, b, c, query_cell, &q, coarse, &end);

    switch (end) {
    case WL_NV2A_QUERY_UNREADABLE:
        wl_nv2a_fb(WL_NV2A_FB_GX_QUERY_UNREADABLE);
        return -1.0f;
    case WL_NV2A_QUERY_OVER:
        wl_nv2a_fb(WL_NV2A_FB_GX_QUERY_OVER);
        return -1.0f;
    case WL_NV2A_QUERY_ABSURD:
        wl_nv2a_fb(WL_NV2A_FB_GX_QUERY_ABSURD);
        return 0.0f;
    default:
        return passed;
    }
}

// An occlusion query's pixel count with the depth test, as the NV2A counts it: its triangles' pixels
// tested against the EFB's depth (GX synced once for a run of queries, the draws before them drawn).
// A title may ask one for each lens flare and glow and scale the flare by it (Halo does); counted by area alone, a
// flare behind a wall or a person showed through them (Halo's a10 opening: rings over the captain, the
// engines' glare). -1 when the query has too many vertices or the EFB cannot be read (the host with
// no renderer): the caller counts its area instead.
// query_count's triangles read with `reads` reads each at most
static float query_triangles(const WlNv2aGx *gx, uint32_t primitive, const float (*v)[3], uint32_t n, uint32_t func,
                             uint32_t reads, uint32_t slack, bool *coarse) {
    float total = 0.0f, part;
    uint32_t i;

    for (i = 2; i < n; i++) {
        const float *a, *b, *c = v[i];

        switch (primitive) {
        case WL_NV2A_PRIM_TRIANGLES:
            if (i % 3u != 2u) {
                continue;
            }
            a = v[i - 2];
            b = v[i - 1];
            break;
        case WL_NV2A_PRIM_TRIANGLE_STRIP:
        case WL_NV2A_PRIM_QUAD_STRIP:
            a = v[i - 2];
            b = v[i - 1];
            break;
        case WL_NV2A_PRIM_TRIANGLE_FAN:
        case WL_NV2A_PRIM_POLYGON:
            a = v[0];
            b = v[i - 1];
            break;
        case WL_NV2A_PRIM_QUADS:
            if (i % 4u < 2u) {
                continue;
            }
            a = v[i - i % 4u];
            b = v[i - 1];
            break;
        default:
            return -1.0f;
        }
        part = query_triangle(gx, a, b, c, func, reads, slack, coarse);
        if (part < 0.0f) {
            return -1.0f;
        }
        total += part;
    }
    return total;
}

static float query_count(WlNv2aGx *gx, const WlNv2aKelvin *k, uint32_t primitive, const float (*v)[3], uint32_t n) {
    uint32_t func = wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_FUNC);
    bool sure = wl_nv2a_fix_on(WL_NV2A_FIX_QUERY_SURE), coarse = false;
    float total;

    if (!wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_TEST_ENABLE)) {
        return -1.0f;
    }
    gx->stencil_rule.fixed = !switched_on3(SWITCH3_STENCIL_BIT_OLD);
    gx->query_layer =
        switched_on3(SWITCH3_STENCIL_OLD) ? (uint8_t)wl_nv2a_stencil_layer(&gx->stencil_rule, k, true) : 0xFFu;
    if (!gx->query_synced) {
        // (GX.pdf 15.2: the processor's reads of the EFB wait for the drawing before them; query_unsync)
        (void)wl_gx_sync();
        gx->query_synced = true;
        gx->stats.query_syncs++;
    }
    total = query_triangles(gx, primitive, v, n, func, QUERY_READS, sure ? QUERY_SLACK : 0u, &coarse);
    if (sure && coarse && total == 0.0f) {
        // (found hidden on the grid: every pixel read, up to QUERY_READS_FINE, before it is answered 0)
        bool finer = false;

        gx->stats.queries_refined++;
        total = query_triangles(gx, primitive, v, n, func, QUERY_READS_FINE, QUERY_SLACK, &finer);
        gx->stats.queries_refound += total > 0.0f ? 1u : 0u;
    }
    return total;
}

// what textures_bind notes of a draw's textures for later frames, for a draw that binds none: a
// picture the title showed, read as a texture (each frame then kept as one)
static void display_textures_note(WlNv2aGx *gx, const WlNv2aKelvin *k) {
    unsigned stage;

    for (stage = 0; stage < WL_NV2A_TEXTURES && !gx->keep_frames; stage++) {
        WlNv2aTexture t;

        if (wl_nv2a_stage_program(k, stage) == WL_NV2A_STAGE_NONE || !wl_nv2a_texture(k, stage, &t)) {
            continue;
        }
        if (target_texture(gx, stage, &t) == NULL) {
            display_read(gx, t.phys);
        }
    }
}

// A draw that writes nothing GX keeps (no colour channel, no depth write: an occlusion query's
// quad), counting pixels: only the count is made, the program run for the positions and their
// landings as backend_draw makes them; no state, texture, program or primitive goes to GX (GX keeps
// the last drawn draw's, and what changed is kept for the next). The projection is fitted as for a
// drawn draw (its fits are kept for later draws). The pixels counted, the same as when it was drawn.
static uint32_t unwritten_count(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw,
                                const WlNv2aSurface *surface) {
    DrawPlan plan;
    float corners[3][2], area = 0.0f, query[QUERY_VERTICES][3], counted;
    uint32_t v, seen = 0, first = 0;

    memset(&plan, 0, sizeof plan);
    plan.live = WL_XBOX_VSH_LIVE_POSITION;
    plan.sx = (float)surface->samples_x;
    plan.sy = (float)surface->samples_y;
    plan.to_sx = power_of_two(surface->samples_x) ? 1.0f / plan.sx : 0.0f;
    plan.to_sy = power_of_two(surface->samples_y) ? 1.0f / plan.sy : 0.0f;
    plan.landing = true;
    plan.depth_max = surface->depth_max > 0.0f ? surface->depth_max : 16777215.0f;
    plan.scale = k->constants[WL_NV2A_CONSTANT_VIEWPORT_SCALE];
    plan.offset = k->constants[WL_NV2A_CONSTANT_VIEWPORT_OFFSET];
    gx->projection = projection_fit(gx, k, draw, plan.depth_max, fit_target(gx, surface));
    gx->memo_stamp++;
    wl_nv2a_fetch_plan(draw, wl_nv2a_pipeline_inputs(&gx->pipeline, plan.live), &gx->fetch);
    wl_nv2a_fetch_constants(&gx->fetch, k, gx->batch.inputs, WL_XBOX_VSH_BATCH);
    for (v = 0; v < draw->count; v++) {
        unsigned n = (v - first) % WL_XBOX_VSH_BATCH;

        if (n == 0) {
            first = v;
            // (this batch's vertices when it is the first, and the next batch's, asked for ahead)
            draw_prefetch(gx, &gx->fetch, draw, v == 0 ? 0 : v + WL_XBOX_VSH_BATCH,
                          v == 0 ? 2u * WL_XBOX_VSH_BATCH : WL_XBOX_VSH_BATCH);
            vertices_make(gx, k, draw, v, draw->count - v < WL_XBOX_VSH_BATCH ? draw->count - v : WL_XBOX_VSH_BATCH,
                          &plan, NULL);
        }
        landing_area(draw->primitive, batch_vertex(gx, n), &seen, corners, &area);
        if (v < QUERY_VERTICES) {
            query_vertex(gx, batch_vertex(gx, n), query[v]);
        }
    }
    gx->stats.unwritten_counted++;
    counted = !gx->cfg.query_by_area && draw->count <= QUERY_VERTICES ? query_count(gx, k, draw->primitive, (const float (*)[3])query, draw->count)
                                            : -1.0f;
    if (counted >= 0.0f) {
        gx->stats.queries_tested++;
        if (wl_nv2a_drawwatch_on && draw->count != 0u) { // (the answers lined up with the draw gaps: nv2a_drawwatch.h)
            float x0 = query[0][0], x1 = x0, y0 = query[0][1], y1 = y0;

            for (v = 1; v < draw->count; v++) {
                x0 = fminf(x0, query[v][0]);
                x1 = fmaxf(x1, query[v][0]);
                y0 = fminf(y0, query[v][1]);
                y1 = fmaxf(y1, query[v][1]);
            }
            wl_nv2a_drawwatch_query(0.5f * (x0 + x1), 0.5f * (y0 + y1), area * 0.5f, (uint32_t)(counted + 0.5f));
        }
        return (uint32_t)(counted + 0.5f);
    }
    wl_nv2a_fb_n(WL_NV2A_FB_GX_QUERY_LONG, !gx->cfg.query_by_area && draw->count > QUERY_VERTICES);
    {
        float most = (float)gx->view_w * (float)gx->view_h, pixels = area * 0.5f;

        return (uint32_t)(pixels > most ? most : pixels);
    }
}

// The draw's projective stages whose q varies from vertex to vertex, up to WL_GX_DIRECT_PROJECTED of
// them, found in the draw's first batch (its `runs` vertices just made: the program's t[n].w reads an
// input, as its analysis finds, and differs among them): sent as (s, t, q) for GX to divide at each
// pixel, as the NV2A does, out of the stages divided per vertex. A constant q is divided here: per
// vertex or per pixel, the same (so is a q that varies only after the first batch: divided here, as
// before). True when the plan changed (the layout to be set again).
// whether projected_plan may find a coordinate to project (the outputs it reads not looked at)
static bool projected_possible(WlNv2aGx *gx, const DrawPlan *plan) {
    unsigned n;
    bool full;

    if (gx->pipeline.program == NULL || (plan->xf != NULL && plan->xf->full)) {
        return false;
    }
    xf_structure(gx, plan->live, &full);
    for (n = 0; n < plan->stage_count; n++) {
        unsigned stage = plan->stage_list[n];
        const StagePlan *sp = &plan->stages[stage];

        if (sp->spot ||
            (sp->projective && !sp->sphere && (gx->xf_dependencies.t[stage][3] & 0xFFFFu) != 0)) {
            return true;
        }
    }
    return false;
}

static bool projected_plan(WlNv2aGx *gx, DrawPlan *plan, WlGxDirectLayout *layout, unsigned runs) {
    const WlXboxVshOutput *o = gx->batch.outputs;
    unsigned n, r, kept = 0, count = 0, words, chosen = 0;
    bool full;

    if (gx->pipeline.program == NULL || (plan->xf != NULL && plan->xf->full) || runs < 2u) {
        return false;
    }
    xf_structure(gx, plan->live, &full);
    for (n = 0; n < plan->stage_count && count < WL_GX_DIRECT_PROJECTED; n++) {
        unsigned stage = plan->stage_list[n];
        const StagePlan *sp = &plan->stages[stage];

        if (sp->spot) {
            // (a spot: its face's projection, divided by GX where the direction varies)
            for (r = 1; r < runs && same4(o[r].t[stage], o[0].t[stage][0], o[0].t[stage][1], o[0].t[stage][2],
                                          o[r].t[stage][3]);
                 r++) {
            }
        } else if (!sp->projective || sp->sphere || (gx->xf_dependencies.t[stage][3] & 0xFFFFu) == 0) {
            continue;
        } else {
            for (r = 1; r < runs && o[r].t[stage][3] == o[0].t[stage][3]; r++) {
            }
        }
        if (r < runs) {
            // (the vertex's words within PACKED_WORDS: two projected cost nine words for four)
            words = plan->words - 2u * (count + 1u) + (count == 0 ? 3u : 3u * WL_GX_DIRECT_PROJECTED);
            if (words > PACKED_WORDS) {
                wl_nv2a_fb(WL_NV2A_FB_GX_PROJECTED_AFFINE); // (divided at the vertices)
                break;
            }
            chosen |= 1u << stage;
            count++;
        }
    }
    if (count == 0) {
        return false;
    }
    for (n = 0; n < plan->stage_count; n++) {
        unsigned stage = plan->stage_list[n];

        if (chosen & (1u << stage)) {
            plan->projected_list[plan->projected_count++] = stage;
            continue;
        }
        plan->stage_list[kept++] = stage;
    }
    plan->stage_count = kept;
    layout->texcoords &= (uint8_t)~chosen;
    layout->texcoords_projected = (uint8_t)chosen;
    plan->words += (count == 1u ? 3u : 3u * WL_GX_DIRECT_PROJECTED) - 2u * count;
    gx->stats.projected_draws++;
    return true;
}

// ---- skinned models lit by the transform unit -----------------------------------------------------
// A program whose position stays on the processor (a skinned model's, its normal blended by bones)
// whose d0 has the light shape (WlXboxVshLightShape: an ambient plus directional lights' clamped dot
// products with a temporary as the normal, one with a back term) leaves d0's r, g and b to GX's
// lighting where the program has the draw's lit form (WlXboxVshFusedKey.lit): the form sends the
// normal after the position, and COLOR0 is lit by up to five lights (light 0 and the extra ones),
// the dot products clamped at 0. A back term max(d, q d, 0), q <= 0, is a light of its own the other
// way, of colour -q times the light's; 0 <= q <= 1 is none. The directions made of unit length (their
// length into the colour), the colours times 1 / s and the normal matrix s (s the largest colour
// component, as lit_finish: the colours' bytes their most precise). Not to the bit: the colours and
// the ambient are bytes; no_xf_skin (and no_xf) leave d0 to the processor.

// the number of components an array of the fused format gives (0: none)
static unsigned fused_components(unsigned format) {
    if (format >= WL_XBOX_VSH_FUSED_F1 && format <= WL_XBOX_VSH_FUSED_F4) {
        return format - WL_XBOX_VSH_FUSED_F1 + 1u;
    }
    if (format == WL_XBOX_VSH_FUSED_D3DCOLOR) {
        return 4u;
    }
    if (format == WL_XBOX_VSH_FUSED_CMP) {
        return 3u;
    }
    if (format >= WL_XBOX_VSH_FUSED_S1 && format < WL_XBOX_VSH_FUSED_FORMATS) {
        return (format - WL_XBOX_VSH_FUSED_S1) % 4u + 1u;
    }
    return 0u;
}

// the draw's lighting and its lit form (plan->lit, plan->fused), or false (plan->lit_wanted when only
// the form is missing)
static bool skin_lit(WlNv2aGx *gx, const WlNv2aKelvin *k, DrawPlan *plan, WlGxDirectLighting *lighting) {
    const WlXboxVshProgram *program = gx->pipeline.program;
    const WlXboxVshLightShape *shape = program != NULL ? &program->light : NULL;
    const float(*c)[4] = (const float(*)[4])k->constants;
    WlXboxVshFusedKey key;
    float directions[5][3], colors[5][3], most = 0.0f;
    unsigned count = 0, n, i;
    const WlXboxVshFusedForm *form = NULL;

    if (shape == NULL || shape->count == 0 || gx->cfg.no_xf_skin || gx->cfg.no_xf || gx->cfg.no_fused ||
        plan->colors < 1u || !(plan->channels & 1u) || projected_possible(gx, plan) || !fused_key(gx, plan, &key)) {
        return false;
    }
    // (the maximum's 0: the zero input's component no array gives, or a current value of 0)
    if (key.format[shape->zero] != WL_XBOX_VSH_FUSED_NONE
            ? fused_components(key.format[shape->zero]) > shape->zero_component
            : gx->batch.inputs[0][shape->zero][shape->zero_component] != 0.0f) {
        return false;
    }
    for (n = 0; n < shape->count; n++) {
        const WlXboxVshLight *light = &shape->lights[n];
        float sign = light->direction_negate ? -1.0f : 1.0f, length = 0.0f, q = 0.0f;

        for (i = 0; i < 3; i++) {
            length += c[light->direction][i] * c[light->direction][i];
        }
        length = sqrtf(length);
        if (light->has_back) {
            q = c[light->back][light->back_component] * (light->back_negate ? -1.0f : 1.0f);
            if (!(q <= 1.0f)) {
                return false;
            }
        }
        if (!(length > 0.0f)) {
            // (a dot product of 0: no term)
            continue;
        }
        for (i = 0; i < 3; i++) {
            directions[count][i] = sign * c[light->direction][i] / length;
            colors[count][i] = c[light->color][i] * length;
            if (!(colors[count][i] >= 0.0f) || colors[count][i] > 1.0e6f) {
                return false;
            }
        }
        count++;
        if (q < 0.0f) {
            if (count >= 5u) {
                return false;
            }
            for (i = 0; i < 3; i++) {
                directions[count][i] = -directions[count - 1u][i];
                colors[count][i] = -q * colors[count - 1u][i];
            }
            count++;
        }
        if (count > 5u) {
            return false;
        }
    }
    for (i = 0; i < 3; i++) {
        if (!(c[shape->ambient][i] >= 0.0f)) {
            return false;
        }
    }
    plan->lit_wanted = true;
    key.lit = 1u;
    form = fused_find(program, &key);
    if (form == NULL) {
        return false;
    }
    plan->lit = true;
    plan->fused_known = true;
    plan->fused = fused_form(gx, plan);
    if (plan->fused != form) {
        plan->lit = false;
        plan->fused_known = false;
        plan->fused = NULL;
        return false;
    }
    memset(lighting, 0, sizeof *lighting);
    for (n = 0; n < count; n++) {
        for (i = 0; i < 3; i++) {
            if (colors[n][i] > most) {
                most = colors[n][i];
            }
        }
    }
    if (!(most > 0.0f)) {
        most = 1.0f;
    }
    if (switched_on3(SWITCH3_XF_NORM_OLD)) {
        // (GX makes the transformed normal of unit length before it lights: the colours their own scales, the
        // normal matrix the identity, lit_finish's)
        gx->stats.xf_lit_over += most > 1.0f ? 1u : 0u;
        most = 1.0f;
    }
    for (i = 0; i < 3; i++) {
        lighting->normal_matrix[i][i] = most;
        lighting->ambient[0][i] =
            (uint8_t)(wl_nv2a_color_word((const float[4]){c[shape->ambient][i], 0.0f, 0.0f, 0.0f}) >> 24);
    }
    for (n = 0; n < count; n++) {
        float *direction = n == 0 ? lighting->direction[0] : lighting->extra_direction[n - 1u];
        uint8_t *color = n == 0 ? lighting->color[0] : lighting->extra_color[n - 1u];

        for (i = 0; i < 3; i++) {
            float v = colors[n][i] / most * 255.0f + 0.5f;

            direction[i] = directions[n][i];
            color[i] = (uint8_t)(v > 255.0f ? 255.0f : v);
        }
        if (n != 0) {
            lighting->extra[0] |= (uint8_t)(1u << (n - 1u));
        }
    }
    lighting->clamped = 1u;
    return true;
}

// a draw's vertex bytes as the console's FIFO takes them (gx_shadow.h's model), counted by its way
static void draw_bytes(WlNv2aGx *gx, const WlGxDirectLayout *layout, uint32_t count) {
    if (memcmp(&gx->bytes_layout, layout, sizeof *layout) != 0) {
        gx->bytes_layout = *layout;
        gx->layout_bytes = wl_gx_shadow_layout_vertex_bytes(layout);
    }
    gx->stats.xf_why_bytes[gx->xf_why] += (uint64_t)count * gx->layout_bytes;
}

// ---- sphere maps made by the transform unit ------------------------------------------------------
// A sphere map's coordinates (wl_nv2a_sphere_coordinates: two roots, a division's worth of work a
// vertex) are GX's: the processor sends the direction of unit length (one root) as a projected
// coordinate's three numbers, after a lit form's normal, and GX's generator makes (x, y, z + 1),
// normalizes it and halves it about 1/2 (WlGxDirectLayout.texcoords_sphere). Not beside projected
// coordinates, two at most (a lit form's normal the third), and only for a program with no fused forms
// or with one of them (a "U" stage): an older forms list keeps its "S" forms. The switch "nospherexf"
// (WL_XB_NOSPHEREXF) leaves them to the processor.

// a lit form's normal's words beside `count` such directions (the normal, binormal and tangent's)
static unsigned sphere_lit_words(unsigned count) {
    return count == 0u ? 3u : count == 1u ? 6u : 0u;
}

static void sphere_xf_plan(WlNv2aGx *gx, DrawPlan *plan, WlGxDirectLayout *layout) {
    const WlXboxVshProgram *program = gx->pipeline.program;
    unsigned n, count = 0, words;
    bool forms = program != NULL && program->native_fused_count == 0;

    plan->sphere_xf = 0;
    if (!switched_on(SWITCH_NO_SPHERE_XF) || program == NULL || plan->stage_count == 0) {
        return;
    }
    for (n = 0; !forms && n < program->native_fused_count; n++) {
        const WlXboxVshFusedKey *key = &program->native_fused[n].key;
        unsigned i;

        for (i = 0; i < key->stage_count; i++) {
            forms = forms || (key->stages[i] >> 2) == WL_XBOX_VSH_FUSED_STAGE_SPHERE_XF;
        }
    }
    for (n = 0; forms && n < plan->stage_count; n++) {
        count += plan->stages[plan->stage_list[n]].sphere && !plan->stages[plan->stage_list[n]].spot ? 1u : 0u;
    }
    if (count == 0 || count > 2u || projected_possible(gx, plan)) {
        return;
    }
    // (a vertex's words within PACKED_WORDS, a lit form's normal counted)
    words = plan->words - 2u * count + (count == 1u ? 3u : 9u) + sphere_lit_words(count);
    if (words > PACKED_WORDS) {
        return;
    }
    for (n = 0; n < plan->stage_count; n++) {
        unsigned stage = plan->stage_list[n];
        StagePlan *sp = &plan->stages[stage];

        if (sp->sphere && !sp->spot) {
            sp->sphere_xf = true;
            plan->sphere_xf |= 1u << stage;
        }
    }
    layout->texcoords &= (uint8_t)~plan->sphere_xf;
    layout->texcoords_projected = (uint8_t)plan->sphere_xf;
    layout->texcoords_sphere = (uint8_t)plan->sphere_xf;
    plan->words += (count == 1u ? 3u : 9u) - 2u * count;
}

// ---- the world position to the transform unit ------------------------------------------------------
// A program whose clip-space position is four dph's of one temporary and four constants
// (WlXboxVshWorldPosition: a skinned program's blended position) leaves its x and y to GX: its fused
// "w" form sends the temporary's x, y and z with the clip-space w the program makes in place of one of
// them, k (the one c[w] weighs most: world_slot), and GX's position matrix recovers component k from w
// and makes (x w, y w, -w) in pixels with the viewport and the samples folded in (xf_prepare's
// perspective rows), loaded for each draw. The depth is the processor's w to the bit, as for the
// other passes over the same geometry (another program's, or the general way's: their depths meet
// for the depth test's equal); x and y are not (the transform unit's arithmetic is its own: an edge's
// pixel may move). Every vertex, one bone or two, no run split. Perspective draws only, every batch
// fused. The switch "noworldxf" (WL_XB_NOWORLDXF) leaves the position to the processor.
// ---- texture coordinates by GX's texgen from one input ----------------------------------------------
// A fused draw's stage ("w", "p" or "o" forms) whose coordinate the program makes affinely from one
// input register of one or two components (a skinned model's T0 = c13, c14 . v4, T1 = T0 * c12, T2 =
// T0: wl_xbox_vsh_texgen_source) is GX's: its form ("M", WL_XBOX_VSH_FUSED_STAGE_INPUT) sends the register's x and y once, in the first
// such stage's coordinate, and GX's texgen makes each stage's coordinate from them through a 2x4 matrix
// (the program run for four probe vertices, as xf_prepare's, a linear texture's scale folded in), the
// stages after the first from the first one's input (WL_GX_DIRECT_TG_INPUT0): two words a stage fewer,
// and the program's instructions for them not run. Not to the bit (GX's arithmetic is its own). A
// projective stage's q must be 1. The switch "noxftexgen" (WL_XB_NOXFTEXGEN) leaves them to the processor.
// the list of constants texgen_xf_plan's probe outputs for `live` are a function of, for the program now
// (wl_xbox_vsh_live_constants: count -1 for none); found again, or made in the oldest of TG_LISTS
static const struct TgList *texgen_list(WlNv2aGx *gx, unsigned live) {
    const WlXboxVshProgram *program = gx->pipeline.program;
    struct TgList *l;
    unsigned i;

    for (i = 0; i < TG_LISTS; i++) {
        l = &gx->tg_lists[i];
        if (l->stamp != 0 && l->live == live &&
            (l->native != NULL ? l->native == program->native && l->hash == program->hash &&
                                     l->instructions == program->count
                               : l->program == program && l->serial == program->serial)) {
            return l;
        }
    }
    l = &gx->tg_lists[gx->tg_next];
    gx->tg_next = (gx->tg_next + 1u) % TG_LISTS;
    l->program = program;
    l->serial = program->serial;
    l->native = program->native;
    l->hash = program->hash;
    l->instructions = program->count;
    l->live = live;
    l->count = wl_xbox_vsh_live_constants(program, live, l->registers, TG_CONSTANTS);
    // (the outputs kept for the list this slot held are not found again: another stamp)
    l->stamp = ++gx->tg_stamp != 0 ? gx->tg_stamp : ++gx->tg_stamp;
    return l;
}

// texgen_xf_plan's probe outputs for `live` into tg_t: those kept for the same program and the same
// values of the constants its instructions for those outputs read (none by a0: texgen_list), else the
// probes run (kept by the constants' generation, probes_kept, where there is no list) and kept. The
// switch "notgkeep" (WL_XB_NOTGKEEP) keeps them by the generation alone (run again at each change of the
// constants: a skinned draw's every draw)
static void texgen_probes(WlNv2aGx *gx, const WlNv2aKelvin *k, unsigned live) {
    static const float probe[TG_PROBES][4] = {
        {0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    const float(*c)[4] = (const float(*)[4])k->constants;
    const struct TgList *l = NULL;
    struct TgKept *set = NULL;
    unsigned n, a, w;

    if (g_draw_cuts && switched_on(SWITCH_NO_TG_KEEP)) {
        l = texgen_list(gx, live);
        if (l->count >= 0) {
            uint32_t h = l->stamp * 0x9E3779B1u;

            for (n = 0; n < (unsigned)l->count; n++) {
                uint32_t bits[4];

                memcpy(bits, c[l->registers[n]], sizeof bits);
                h = (h ^ bits[0] ^ (bits[1] << 7) ^ (bits[2] << 14) ^ (bits[3] << 21)) * 0x01000193u;
            }
            // (mixed: a material's values are a few round numbers, their low bits zero)
            h ^= h >> 16;
            h *= 0x85EBCA6Bu;
            h ^= h >> 13;
            h *= 0xC2B2AE35u;
            set = gx->tg_kept[(h ^ (h >> 16)) % TG_SETS];
            for (w = 0; w < TG_WAYS; w++) {
                if (set[w].list == l && set[w].stamp == l->stamp) {
                    for (n = 0; n < (unsigned)l->count &&
                                memcmp(set[w].values[n], c[l->registers[n]], sizeof set[w].values[n]) == 0;
                         n++) {
                    }
                    if (n == (unsigned)l->count) {
                        memcpy(gx->tg_t, set[w].t, sizeof gx->tg_t);
                        gx->stats.probes_kept++;
                        return;
                    }
                }
            }
        }
    }
    if (!probes_kept(gx, &gx->tg_probe_key, k, live)) {
        uint32_t reads = wl_nv2a_pipeline_inputs(&gx->pipeline, live);

        for (n = 0; n < TG_PROBES; n++) {
            for (a = 0; a < WL_NV2A_ATTRIBS; a++) {
                if (reads & (1u << a)) {
                    memcpy(gx->tg_probe_in[n][a], probe[n], sizeof probe[n]);
                }
            }
        }
        wl_nv2a_pipeline_vertices(&gx->pipeline, k, (const float (*)[WL_NV2A_ATTRIBS][4])gx->tg_probe_in, TG_PROBES,
                                  live, gx->tg_probe_out, &gx->batch.work);
    }
    for (n = 0; n < TG_PROBES; n++) {
        memcpy(gx->tg_t[n], gx->tg_probe_out[n].t, sizeof gx->tg_t[n]);
    }
    if (set == NULL) {
        return;
    }
    // (into the set's first way, the others moved down: the least recently made leaves)
    memmove(&set[1], &set[0], (TG_WAYS - 1u) * sizeof set[0]);
    set[0].list = l;
    set[0].stamp = l->stamp;
    for (n = 0; n < (unsigned)l->count; n++) {
        memcpy(set[0].values[n], c[l->registers[n]], sizeof set[0].values[n]);
    }
    memcpy(set[0].t, gx->tg_t, sizeof set[0].t);
}

static void texgen_xf_plan(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, DrawPlan *plan,
                           XfPlan *xf) {
    // (the probes' outputs: texgen_probes)
    enum { T_ZERO, T_X, T_Y, T_W, T_PROBES };
    const WlXboxVshDependencies *d = &gx->xf_dependencies;
    const float(*o)[4][4] = (const float(*)[4][4])gx->tg_t;
    unsigned n, stage, live = 0, candidates = 0, row, a;
    bool full;

    plan->texgen_xf = 0;
    if (!switched_on(SWITCH_NO_XF_TEXGEN) || gx->pipeline.program == NULL) {
        return;
    }
    // (a program with a form of such stages: the probes not run for the others)
    for (n = 0; n < gx->pipeline.program->native_fused_count; n++) {
        const WlXboxVshFusedKey *key = &gx->pipeline.program->native_fused[n].key;

        for (a = 0; a < key->stage_count && (key->stages[a] >> 2) != WL_XBOX_VSH_FUSED_STAGE_INPUT; a++) {
        }
        if (a < key->stage_count) {
            break;
        }
    }
    if (n == gx->pipeline.program->native_fused_count) {
        return;
    }
    // (the program's analysis, xf_structure's: its verdict for the position is not this one's)
    (void)xf_structure(gx, plan->live, &full);
    for (n = 0; n < plan->stage_count; n++) {
        const StagePlan *sp;
        unsigned source;

        stage = plan->stage_list[n];
        sp = &plan->stages[stage];
        if (stage > 3u || sp->sphere || sp->sphere_xf || sp->spot) {
            continue;
        }
        source = xf_source(d->t[stage], 2);
        // (a q that reads no input, 1 at the probes; the register streamed, of two components at most)
        if (source == 0u || source == 1u || source == ~0u || (sp->projective && xf_source(&d->t[stage][3], 1) != 0u) ||
            !(draw->streamed & source) || draw->attribs[bit_index(source)].size > 2u) {
            continue;
        }
        plan->texgen_from[stage] = (unsigned char)bit_index(source);
        candidates |= 1u << stage;
        live |= (unsigned)WL_XBOX_VSH_LIVE_T0 << stage;
    }
    if (candidates == 0) {
        return;
    }
    texgen_probes(gx, k, live);
    for (stage = 0; stage < 4u; stage++) {
        const StagePlan *sp = &plan->stages[stage];

        if (!(candidates & (1u << stage))) {
            continue;
        }
        if (sp->projective) {
            for (n = 0; n < T_PROBES && o[n][stage][3] == 1.0f; n++) {
            }
            if (n < T_PROBES) {
                continue;
            }
        }
        for (row = 0; row < 2; row++) {
            float scale = !sp->linear ? 1.0f : row == 0 ? sp->to_s : sp->to_t;
            float base = o[T_ZERO][stage][row];

            xf->stage_matrix[stage][row][0] = (o[T_X][stage][row] - base) * scale;
            xf->stage_matrix[stage][row][1] = (o[T_Y][stage][row] - base) * scale;
            xf->stage_matrix[stage][row][2] = 0.0f;
            xf->stage_matrix[stage][row][3] = o[T_W][stage][row] * scale;
        }
        xf->stage_source[stage] = plan->texgen_from[stage];
        plan->texgen_xf |= 1u << stage;
    }
}

// the stage before `stage` (in the draw's order) whose input GX's texgen reads for it, or stage itself
// when it is the first made from its register (its coordinate the one sent)
static unsigned texgen_xf_first(const DrawPlan *plan, unsigned stage) {
    unsigned n;

    for (n = 0; n < plan->stage_count && plan->stage_list[n] < stage; n++) {
        if ((plan->texgen_xf & (1u << plan->stage_list[n])) &&
            plan->texgen_from[plan->stage_list[n]] == plan->texgen_from[stage]) {
            return plan->stage_list[n];
        }
    }
    return stage;
}

// the layout and the words for the stages GX's texgen makes (the first of each register sent)
static void texgen_xf_layout(DrawPlan *plan, WlGxDirectLayout *layout) {
    unsigned stage;

    for (stage = 0; stage < 4u; stage++) {
        if ((plan->texgen_xf & (1u << stage)) && texgen_xf_first(plan, stage) != stage) {
            layout->texcoords &= (uint8_t)~(1u << stage);
            layout->texcoords_generated |= (uint8_t)(1u << stage);
            plan->words -= 2u;
        }
    }
}

// ... and its generators, after the layout
static void texgen_xf_load(WlNv2aGx *gx, const DrawPlan *plan, const XfPlan *xf) {
    unsigned stage;

    for (stage = 0; plan->texgen_xf != 0 && stage < 4u; stage++) {
        if (plan->texgen_xf & (1u << stage)) {
            unsigned first = texgen_xf_first(plan, stage);

            wl_gx_direct_texgen(stage,
                                first == stage ? WL_GX_DIRECT_TG_TEXCOORD
                                               : (WlGxDirectTexSource)(WL_GX_DIRECT_TG_INPUT0 + first),
                                (const float (*)[4])xf->stage_matrix[stage]);
            memcpy(gx->tg_loaded[stage], xf->stage_matrix[stage], sizeof gx->tg_loaded[stage]);
            gx->xf_texgens |= (uint8_t)(1u << stage);
        }
    }
}

// A draw the processor transforms ("p" and "o" forms, no world position), or whose position alone the
// transform unit makes ("x" forms: xf_position_layout), whose fused form has stages GX's texgen makes: the
// form decided before the layout (fused_for's lazy choice made here), the matrices into xf (its position
// unused, or the transform unit's kept). false: none, the draw's form found at its first batch as before
static bool texgen_fused_plan(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, DrawPlan *plan,
                              XfPlan *xf) {
    const WlXboxVshProgram *program = gx->pipeline.program;
    WlXboxVshFusedKey key;
    unsigned n;

    if (!switched_on(SWITCH_NO_XF_TEXGEN) || gx->cfg.no_xf || gx->cfg.no_fused || program == NULL ||
        program->native_fused_count == 0 ||
        (plan->xf != NULL && (plan->xf->full || plan->xf->world || !switched_on(SWITCH_NO_X_TEXGEN))) ||
        plan->fused_known || plan->stage_count == 0 || draw->source == WL_NV2A_SOURCE_IMMEDIATE ||
        projected_possible(gx, plan)) {
        return false;
    }
    // (an "x" form's plan keeps the transform unit's position)
    if (plan->xf == NULL) {
        memset(xf, 0, sizeof *xf);
    }
    texgen_xf_plan(gx, k, draw, plan, xf);
    if (plan->texgen_xf == 0 || !fused_key(gx, plan, &key)) {
        plan->texgen_xf = 0;
        return false;
    }
    for (n = 0; n < 4u; n++) {
        if ((plan->texgen_xf & (1u << n)) &&
            wl_xbox_vsh_texgen_source(&gx->xf_dependencies, &key, n) != (int)plan->texgen_from[n]) {
            plan->texgen_xf = 0;
            return false;
        }
    }
    if (fused_find(program, &key) == NULL) {
        plan->texgen_xf = 0;
        return false;
    }
    plan->fused_known = true;
    plan->fused = fused_form(gx, plan);
    if (plan->fused == NULL) {
        plan->fused_known = false;
        plan->texgen_xf = 0;
        return false;
    }
    return true;
}

static bool world_xf_plan(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, DrawPlan *plan, XfPlan *xf) {
    const WlXboxVshProgram *program = gx->pipeline.program;
    const float(*c)[4] = (const float(*)[4])k->constants;
    const float *cw = c[program != NULL ? program->world.constant[3] : 0];
    WlXboxVshFusedKey key;
    float to_x, to_y, w_x, w_y;
    double rows[2][4];
    unsigned n, j, most = 0;

    if (!switched_on(SWITCH_NO_WORLD_XF) || gx->cfg.no_xf || gx->cfg.no_fused || gx->cfg.no_fused_xf ||
        program == NULL || !program->world.found || program->native_fused_count == 0 ||
        !gx->projection.perspective || plan->landing || plan->xf != NULL || draw->source == WL_NV2A_SOURCE_IMMEDIATE ||
        (!plan->fused_known && projected_possible(gx, plan)) || gx->pass_cpu_now) {
        return false;
    }
    // (component k: the one w weighs most, recovered as (w - the rest of c[w] . (x, y, z, 1)) / c[w][k])
    for (n = 1; n < 3; n++) {
        if (fabsf(cw[n]) > fabsf(cw[most])) {
            most = n;
        }
    }
    if (!(fabsf(cw[most]) > 1.0e-6f * (fabsf(cw[0]) + fabsf(cw[1]) + fabsf(cw[2]) + fabsf(cw[3])))) {
        return false;
    }
    memset(xf, 0, sizeof *xf);
    xf->world = true;
    xf->words = plan->words;
    xf->attributes = 1u;
    // ((x w, y w, -w) in pixels from the clip-space position c[n] . (x, y, z, 1), as the "p" forms make
    // it, for the vertex (x, y, z) with w at k)
    to_x = plan->to_sx != 0.0f ? plan->scale[0] * plan->to_sx : plan->scale[0] / plan->sx;
    to_y = plan->to_sy != 0.0f ? plan->scale[1] * plan->to_sy : plan->scale[1] / plan->sy;
    w_x = (plan->to_sx != 0.0f ? plan->offset[0] * plan->to_sx : plan->offset[0] / plan->sx) + g_pixel_half;
    w_y = (plan->to_sy != 0.0f ? plan->offset[1] * plan->to_sy : plan->offset[1] / plan->sy) + g_pixel_half;
    for (j = 0; j < 2; j++) {
        const float *r = c[program->world.constant[j]];
        double by = (double)r[most] / (double)cw[most];

        for (n = 0; n < 4; n++) {
            rows[j][n] = n == most ? by : (double)r[n] - by * (double)cw[n];
        }
    }
    for (n = 0; n < 4; n++) {
        double on_w = n == most ? 1.0 : 0.0;

        xf->position[0][n] = (float)(rows[0][n] * (double)to_x + on_w * (double)w_x);
        xf->position[1][n] = (float)(rows[1][n] * (double)to_y + on_w * (double)w_y);
        xf->position[2][n] = n == most ? -1.0f : 0.0f;
    }
    // (the draw's form with the world position: the lit one where skin_lit lights the draw; with the
    // coordinates GX makes from an input where it has one, else without)
    plan->xf = xf;
    texgen_xf_plan(gx, k, draw, plan, xf);
    if (plan->texgen_xf != 0 && fused_key(gx, plan, &key)) {
        for (n = 0; n < 4u; n++) {
            if ((plan->texgen_xf & (1u << n)) &&
                wl_xbox_vsh_texgen_source(&gx->xf_dependencies, &key, n) != (int)plan->texgen_from[n]) {
                break;
            }
        }
        if (n < 4u || fused_find(program, &key) == NULL) {
            plan->texgen_xf = 0;
        }
    } else {
        plan->texgen_xf = 0;
    }
    if (!fused_key(gx, plan, &key) || fused_find(program, &key) == NULL) {
        plan->xf = NULL;
        plan->texgen_xf = 0;
        return false;
    }
    plan->fused_known = true;
    plan->fused = fused_form(gx, plan);
    if (plan->fused == NULL) {
        plan->xf = NULL;
        plan->fused_known = false;
        plan->texgen_xf = 0;
        return false;
    }
    gx->fused.world_slot = 4u * most;
    return true;
}

// a draw whose position the transform unit makes and the processor the rest (xf_prepare's partial
// plan): its layout, once the fetch is planned (the coordinates GX's texgen makes from an input, the
// "x" forms' "M" stages, decided with the draw's fused form: texgen_fused_plan). The position GX reads
// from the vertex cache's array of it, the same floats, where it has one: an index of two bytes a
// vertex for its twelve; the other passes of the same geometry have it already
static bool clip_indexed_clear(WlNv2aGx *gx, const WlNv2aDraw *draw, const void *positions, const float (*position)[4]);

static void xf_position_layout(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, DrawPlan *plan,
                               XfPlan *xf, WlGxDirectLayout *layout) {
    const void *positions = NULL;
    unsigned stage;

    if (texgen_fused_plan(gx, k, draw, plan, xf)) {
        texgen_xf_layout(plan, layout);
    }
    // (not for a draw whose vertices GX reads from their slots: made_begin)
    if (switched_on(SWITCH_NO_POSITION_INDEX) && plan->sphere_xf == 0 && plan->words > 3u &&
        draw->source == WL_NV2A_SOURCE_ARRAYS && (draw->streamed & 1u) && wl_nv2a_vcache_on(&gx->vertices) &&
        !made_possible(gx, draw->count) && draw->index_last - draw->index_base < index_span(gx, draw)) {
        positions = wl_nv2a_vcache_get(&gx->vertices, gx->dev, &draw->attribs[0], draw->index_base,
                                       draw->index_last, WL_NV2A_VCACHE_POSITION);
        // (a triangle GX's clipper gets wrong: the positions sent, cut where they must be, clip_plan)
        positions = positions != NULL && !clip_indexed_clear(gx, draw, positions, (const float (*)[4])xf->position) ? NULL : positions;
        layout->indexed = positions != NULL ? (uint16_t)(1u << WL_GX_DIRECT_ARRAY_POSITION) : 0u;
        gx->stats.position_refused_draws += positions == NULL ? 1u : 0u;
    }
    // (the vertices made into slots GX reads them from, where they fit: made_begin)
    (void)made_begin(gx, draw->count);
    made_layout(gx, layout);
    wl_gx_direct_layout(layout);
    if (positions != NULL) {
        wl_gx_direct_array(WL_GX_DIRECT_ARRAY_POSITION, positions,
                           wl_nv2a_vcache_element_bytes(WL_NV2A_VCACHE_POSITION));
        if (wl_nv2a_vcache_made(&gx->vertices)) {
            vc_invalidate(gx);
        }
        gx->stats.position_indexed_draws++;
        gx->stats.position_indexed_vertices += draw->count;
    }
    wl_gx_direct_position_matrix((const float (*)[4])xf->position);
    gx->xf_position = true;
    // (the generators of the stages texgen_xf_load does not set again: the coordinates sent)
    for (stage = 0; (gx->xf_texgens & ~plan->texgen_xf) != 0 && stage < 8; stage++) {
        if ((gx->xf_texgens & ~plan->texgen_xf) & (1u << stage)) {
            wl_gx_direct_texgen(stage, WL_GX_DIRECT_TG_TEXCOORD, NULL);
        }
    }
    gx->xf_texgens = 0;
    if (plan->texgen_xf != 0) {
        texgen_xf_load(gx, plan, xf);
        gx->stats.xf_texgen_draws++;
        gx->stats.xf_texgen_vertices += draw->count;
    }
    gx->stats.xf_position_draws++;
}

// The vertices a draw's batches take: a draw whose form is fused (known before its first batch, or
// found by it) and whose vertices are made into the ring DRAW_BATCH, its form called once for them
// (the call's prologue, its constants' loads and its GQRs set once for all; the slots' zeroing and
// write-back, the prefetch and the FIFO's call a batch); the general way, the memo's (its vertices
// made beside it) and a draw whose landings are kept WL_XBOX_VSH_BATCH. A batch of 128 made
// vertices writes about 7 KB of slots and asks for the next one's inputs: well within the Wii's
// 32 KB data cache. The switch "smallbatch" (WL_XB_SMALLBATCH) keeps every batch WL_XBOX_VSH_BATCH, as
// before; "midbatch" (WL_XB_MIDBATCH) makes a fused draw's DRAW_BATCH / 2.
static uint32_t draw_batch(const WlNv2aGx *gx, const DrawPlan *plan) {
#ifdef WL_XBOX_FUSED_CHECK
    // (each fused batch run the general way too: WL_XBOX_VSH_BATCH's inputs)
    (void)gx;
    (void)plan;
    return WL_XBOX_VSH_BATCH;
#else
    return gx->made.ring_on && plan->fused_known && plan->fused != NULL && !plan->landing &&
                   (plan->xf == NULL || !plan->xf->full) && switched_on2(SWITCH2_SMALL_BATCH)
               ? (switched_on2(SWITCH2_MID_BATCH) ? DRAW_BATCH : DRAW_BATCH / 2u)
               : WL_XBOX_VSH_BATCH;
#endif
}

// ---- the stencil (nv2a_stencil.h) -------------------------------------------------------------------

// The second bit's depth, or the world's lifted, written back (the second bit's marks' pixels gone from GX's depth:
// its tests ignored until the next clear)
static void stencil_restore(WlNv2aGx *gx) {
    if (!gx->stencil_saved && gx->stencil_lifted == WL_NV2A_STENCIL_LIFT_NONE) {
        return;
    }
    if (gx->stencil_saved) {
        wl_nv2a_stencil_second_lost(&gx->stencil_rule);
    }
    gx->stencil_saved = false;
    gx->stencil_lifted = WL_NV2A_STENCIL_LIFT_NONE;
    query_unsync(gx); // (the world's depth written back)
    if (wl_gx_target_depth_saved()) {
        LEDGER(WL_GX_LEDGER_DEPTH_RESTORE);
        wl_gx_target_depth_restore();
        LEDGER_END();
        gx->stats.stencil_depth_restores++;
        device_state(gx);
    }
}

// The draw's stencil plan (wl_nv2a_stencil_plan), before its surface is prepared: the second bit's depth written back
// at the first draw that neither marks nor tests it. false: the draw is drawn nowhere (its test fails everywhere).
static bool stencil_plan_draw(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aSurface *s) {
    WlNv2aStencilPlan plan = {WL_NV2A_STENCIL_WORLD, WL_NV2A_STENCIL_OFF, false, false, WL_NV2A_STENCIL_LIFT_NONE};
    bool depth = s->zeta_format != 0, on = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_TEST_ENABLE) != 0;

    if (gx->stencil_lifted != WL_NV2A_STENCIL_LIFT_NONE && !wl_gx_target_depth_saved()) {
        gx->stencil_lifted = WL_NV2A_STENCIL_LIFT_NONE; // (put back by the targets' layer: lifted again if need be)
    }
    if (on && depth && switched_on3(SWITCH3_STENCIL_OLD)) {
        gx->stencil_rule.fixed = !switched_on3(SWITCH3_STENCIL_BIT_OLD);
        gx->stencil_rule.second_off = !switched_on3(SWITCH3_STENCIL_SECOND_OLD);
        gx->stencil_rule.lift_off = !switched_on3(SWITCH3_FLASH_OLD);
        if (gx->stencil_saved && !wl_gx_target_depth_saved()) {
            // (put back by the targets' layer: a target took the EFB)
            gx->stencil_saved = false;
            wl_nv2a_stencil_second_lost(&gx->stencil_rule);
        }
        plan = wl_nv2a_stencil_plan(&gx->stencil_rule, k, wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_TEST_ENABLE) != 0,
                                    wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_FUNC));
    } else if (on) {
        plan.kind = WL_NV2A_STENCIL_IGNORED; // (stencilold, or no depth buffer to give it by)
    }
    if ((gx->stencil_saved && !plan.second_mark && !plan.second_test) ||
        (gx->stencil_lifted != WL_NV2A_STENCIL_LIFT_NONE &&
         !wl_nv2a_stencil_under_lift(&plan, (WlNv2aStencilLift)gx->stencil_lifted))) {
        stencil_restore(gx);
    }
    if (plan.layer != gx->stencil_plan.layer || plan.second_mark != gx->stencil_plan.second_mark) {
        gx->dirty |= WL_NV2A_DIRTY_RASTER; // (states_apply's layer and depth writes)
    }
    gx->stencil_plan = plan;
    return plan.kind != WL_NV2A_STENCIL_NEVER;
}

// The world lifted out of reach of the draws that test the layer's bit set with the depth test (nv2a_stencil.h): the
// back buffer's depth kept, then a quad over it that reads the copy as RGBA8, its alpha the depth's high byte (swap
// table 1: the texel's red in its alpha; the copy's bytes from the highest in R, G, B, gx_target.h), and writes the
// lift's depth alone where the alpha compare passes (the world's pixels: the compare before the depth's, GXSetZCompLoc;
// GX's depth from the quad's z, 1 + z on the orthographic projection). false: no copy (a target owns the EFB, no memory)
static bool stencil_lift(WlNv2aGx *gx, WlNv2aStencilLift lift) {
    static const uint8_t order[6] = {0, 1, 2, 2, 1, 3};
    WlGxDirectLayout layout = {0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    WlGxDirectVertex vertices[6];
    WlGxSampler sampler;
    WlGxTexObj tex;
    WlTevProgram tev;
    WlTevStage *st;
    const void *copy;
    float m[4][4], corners[4][2], x0, x1;
    uint32_t x, w, h;
    unsigned v;
    bool saved;

    if (gx->owner != NULL) {
        return false;
    }
    LEDGER(WL_GX_LEDGER_DEPTH_SAVE);
    saved = wl_gx_target_depth_save();
    LEDGER_END();
    if (!saved) {
        return false;
    }
    query_unsync(gx); // (the world's depth lifted)
    copy = wl_gx_target_depth_copy(&x, &w, &h);
    memset(&sampler, 0, sizeof sampler);
    sampler.wrap_s = sampler.wrap_t = WL_GX_WRAP_CLAMP;
    sampler.min_filter = sampler.mag_filter = WL_GX_FILTER_NEAREST;
    sampler.pinned = true;
    if (copy == NULL || wl_gx_tex_init(&tex, copy, w, h, WL_GX_TEX_RGBA8, false, false) != WL_OK) {
        LEDGER(WL_GX_LEDGER_DEPTH_RESTORE);
        wl_gx_target_depth_restore(); // (nothing changed in it: given back)
        LEDGER_END();
        if (switched_on3(SWITCH3_LIFT_VIEW_OLD)) {
            // (the put-back's quad drew through its own state: the draw's set again, and its viewport and scissor;
            // with liftviewold, as before)
            device_state(gx);
            view_again(gx);
        }
        return false;
    }
    gx->stats.stencil_depth_saves++;
    device_state(gx);
    LEDGER(WL_GX_LEDGER_LIFT);
    memset(m, 0, sizeof m);
    m[0][0] = 2.0f / (float)gx->cfg.width;
    m[0][3] = -1.0f;
    m[1][1] = -2.0f / (float)gx->cfg.height;
    m[1][3] = 1.0f;
    m[2][2] = 1.0f;
    m[3][3] = 1.0f;
    wl_gx_direct_projection((const float (*)[4])m, true);
    wl_gx_direct_viewport(0.0f, 0.0f, (float)gx->cfg.width, (float)gx->cfg.height);
    wl_gx_direct_scissor(0, 0, gx->cfg.width, gx->cfg.height);
    wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    wl_gx_direct_alpha_compare(WL_GX_GREATER, (uint8_t)WL_NV2A_STENCIL_LIFT_HIGH);
    wl_gx_direct_zcompare_early(false);
    wl_gx_direct_zmode(true, WL_GX_ALWAYS, true);
    wl_gx_direct_cull(WL_GX_CULL_NONE);
    wl_gx_direct_color_update(false, false);
    wl_tev_program_init(&tev);
    wl_tev_set_swap(&tev, 1, WL_TEV_SWAP_R, WL_TEV_SWAP_G, WL_TEV_SWAP_B, WL_TEV_SWAP_R);
    st = wl_tev_add_stage(&tev);
    wl_tev_stage_order(st, 0, 0, WL_TEV_NONE);
    st->tex_swap = 1;
    wl_tev_stage_color(st, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_ADD,
                       WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
    wl_tev_stage_alpha(st, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_TEXA, WL_TEV_ADD,
                       WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
    wl_tev_apply_unchecked(&tev);
    wl_gx_direct_layout(&layout);
    wl_gx_direct_texture(0, &tex, &sampler, NULL);
    // (the copy's columns of the back buffer, its texels one a pixel: nearest, at the pixels' centres)
    x0 = (float)x;
    x1 = (float)(x + w);
    corners[0][0] = corners[2][0] = x0;
    corners[1][0] = corners[3][0] = x1;
    corners[0][1] = corners[1][1] = 0.0f;
    corners[2][1] = corners[3][1] = (float)h;
    memset(vertices, 0, sizeof vertices);
    for (v = 0; v < 6; v++) {
        vertices[v].position[0] = corners[order[v]][0];
        vertices[v].position[1] = corners[order[v]][1];
        vertices[v].position[2] = wl_nv2a_stencil_lift_depth(lift) - 1.0f;
        vertices[v].texcoord[0][0] = order[v] & 1u ? 1.0f : 0.0f;
        vertices[v].texcoord[0][1] = order[v] & 2u ? 1.0f : 0.0f;
    }
    if (wl_nv2a_stencil_lift_note != NULL) {
        wl_nv2a_stencil_lift_note(wl_nv2a_stencil_lift_note_user, true);
    }
    wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, vertices, 6);
    if (wl_nv2a_stencil_lift_note != NULL) {
        wl_nv2a_stencil_lift_note(wl_nv2a_stencil_lift_note_user, false);
    }
    wl_gx_direct_zcompare_early(true);
    LEDGER_END();
    device_state(gx);
    if (switched_on3(SWITCH3_LIFT_VIEW_OLD)) {
        view_again(gx); // (the draw's own viewport and scissor: on a picture drawn narrow, not the whole EFB's)
    }
    gx->stats.stencil_lifts++;
    return true;
}

// Once the surface is prepared: the back buffer's depth kept before the second bit's first mark (a mark into a
// target, or with no memory, is drawn as if unmarked: its tests then ignored), the world lifted before the first
// draw that tests the layer's bit set with the depth test (one that cannot lift is drawn over the world, ignored),
// and the draw counted
static void stencil_mark(WlNv2aGx *gx) {
    WlNv2aStencilPlan *plan = &gx->stencil_plan;

    if (plan->lift != WL_NV2A_STENCIL_LIFT_NONE && gx->stencil_lifted != (uint8_t)plan->lift) {
        if (stencil_lift(gx, plan->lift)) {
            gx->stencil_lifted = (uint8_t)plan->lift;
        } else {
            gx->stats.stencil_lift_failed++;
            plan->lift = WL_NV2A_STENCIL_LIFT_NONE;
            plan->kind = WL_NV2A_STENCIL_IGNORED;
        }
    }

    if (plan->second_mark) {
        if (!gx->stencil_saved && gx->owner == NULL) {
            bool saved;

            LEDGER(WL_GX_LEDGER_DEPTH_SAVE);
            saved = wl_gx_target_depth_save();
            LEDGER_END();
            if (saved) {
                gx->stencil_saved = true;
                gx->stats.stencil_depth_saves++;
                device_state(gx);
            } else {
                gx->stats.stencil_save_failed++;
            }
        }
        wl_nv2a_stencil_second_marked(&gx->stencil_rule, gx->stencil_saved);
        if (!gx->stencil_saved) {
            plan->second_mark = false;
            plan->layer = WL_NV2A_STENCIL_WORLD;
            plan->kind = WL_NV2A_STENCIL_IGNORED;
            gx->dirty |= WL_NV2A_DIRTY_RASTER;
        }
    }
    switch (gx->max_again ? WL_NV2A_STENCIL_OFF : plan->kind) { // (a MAX draw's counted once: blend_max_draw)
    case WL_NV2A_STENCIL_IGNORED:
        gx->stats.stencil_ignored++;
        break;
    case WL_NV2A_STENCIL_EXACT:
        gx->stats.stencil_exact++;
        gx->stats.stencil_second_marks += plan->second_mark ? 1u : 0u;
        gx->stats.stencil_second_tests += plan->second_test ? 1u : 0u;
        break;
    case WL_NV2A_STENCIL_NOOP:
        gx->stats.stencil_noop++;
        break;
    default:
        break;
    }
}

// ---- the triangles GX cannot colour right (nv2a_clip.h) ----------------------------------------------
// GX runs a vertex's colours linearly across the screen and extrapolates them where it clips across w = 0
// (HW2 errata 1.2), where the NV2A iterates them for the perspective: a made perspective draw's triangles are
// looked at batch by batch as they are sent, and from the first GX cannot draw right the rest of the draw is
// cut on the processor and sent as triangle lists (the primitive begun closed with copies of its last vertex:
// zero-area triangles). Its words carry the position: the processor's clip space, or the world position GX's
// transform unit takes through the position matrix (x_position, world_xf_plan: a beam's or a decal's, auto_05's
// draw 1300731, left out before), not a lit layout's, whose colours GX makes; triangles, strips, fans and quads;
// not a draw whose pixels are counted. A draw that writes the depth is counted, not cut: its triangles' depth,
// iterated by GX from other corners, differs by a step here and there from the same surface drawn whole by
// another pass (multi-pass world surfaces, tested LEQUAL against it), which then draws a moire of lines
// (auto_05's floor, with every draw cut); nor a pass over a depth this frame wrote from the same vertices
// (clip_depth_note). The wedges are effects, blended without a depth write, over vertices of their own. The switch
// "clipold" counts alone, as before. Colour sent perspective-correct another way was weighed: as a texture
// coordinate (GX.pdf 7, GX_TG_SRTG's red and green, or the colour as a projective (s, t, q) coordinate,
// iterated for the perspective: GX.pdf 8, "the texture hardware performs perspective correction") read through
// a ramp texture; it would take a TEV stage and a coordinate per colour, and the program's stages read the
// rasterized colour where a texture is also read (one texture a stage, GX.pdf 9): not without rewriting the
// program, and a few hundred triangles a frame are cheaper to cut.

// a triangle list cut on the processor, its words as the draw's
static void clip_emit(void *user, const uint32_t *const *vertices, unsigned n) {
    WlNv2aGx *gx = user;

    wl_gx_direct_primitive_begin(WL_GX_DIRECT_TRIANGLES, n);
    wl_gx_direct_vertices_words(vertices, n, gx->clip.form.words);
    wl_gx_direct_primitive_end();
}

// a batch of the cut draw's rest with nothing to cut, a primitive of the draw's kind (wl_nv2a_clip_runs)
static void clip_emit_run(void *user, const uint32_t *const *vertices, unsigned n) {
    WlNv2aGx *gx = user;

    wl_gx_direct_primitive_begin((WlGxDirectPrim)gx->clip.form.prim, n);
    wl_gx_direct_vertices_words(vertices, n, gx->clip.form.words);
    wl_gx_direct_primitive_end();
}

// a draw's vertices' key: where its positions are read from, its primitive, its count and first indices
static uint32_t clip_key(const WlNv2aDraw *draw) {
    uint32_t h = 2166136261u, words[8], i, n = 0;

    words[n++] = draw->source | (uint32_t)draw->primitive << 8;
    words[n++] = draw->count;
    words[n++] = draw->index_base;
    words[n++] = draw->index_last;
    words[n++] = draw->attribs[0].phys;
    words[n++] = draw->attribs[0].stride | (uint32_t)draw->attribs[0].type << 16 | (uint32_t)draw->attribs[0].size << 24;
    words[n++] = draw->indices != NULL && draw->count > 0 ? draw->indices[0] : 0u;
    words[n++] = draw->indices != NULL && draw->count > 2 ? draw->indices[draw->count / 2u] ^ draw->indices[draw->count - 1u] : 0u;
    for (i = 0; i < n; i++) {
        h = (h ^ words[i]) * 16777619u;
    }
    return h;
}

// A draw that writes the depth noted (each draw, before its plan): the vertices a later pass may draw again over
// that depth, tested LEQUAL (Halo's world's passes, a lightmap's or a detail's, blended over the first). A cut
// pass's depth, iterated by GX from the cut's corners, differs by a step from the depth the whole triangles
// wrote, and the pass fails or passes in a moire of lines: such a pass is left whole too (clip_plan).
static void clip_depth_note(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    if (wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_TEST_ENABLE) == 0 || wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_MASK) == 0 ||
        draw->source != WL_NV2A_SOURCE_ARRAYS) {
        return;
    }
    if (gx->clip_keys_frame != gx->frame) {
        gx->clip_keys_frame = gx->frame;
        gx->clip_keys_n = 0;
    }
    gx->clip_keys[gx->clip_keys_n++ % 64u] = clip_key(draw);
}

// whether a draw that writes the depth this frame had the same vertices (clip_depth_note)
static bool clip_depth_seen(const WlNv2aGx *gx, const WlNv2aDraw *draw) {
    uint32_t key, i, n = gx->clip_keys_n < 64u ? gx->clip_keys_n : 64u;

    if (gx->clip_keys_frame != gx->frame || draw->source != WL_NV2A_SOURCE_ARRAYS) {
        return false;
    }
    key = clip_key(draw);
    for (i = 0; i < n; i++) {
        if (gx->clip_keys[i] == key) {
            return true;
        }
    }
    return false;
}

// ---- one way for a surface's passes (pass-route) ----------------------------------------------------
// The gxconf cases: two passes over one floor, the second z LEQUAL without writing, one whose positions GX's
// transform unit made from its position matrix and one with the processor's product of the same matrix, disagree
// in depth over most of the floor on the console (cpu_over_xf: 33,335 of 45,390 samples fail; xf_over_cpu: 312):
// the unit's product is not the processor's to the bit, and a step in a position moves the depth GX iterates
// (by up to 120 of 2^24 here, where GX clipped the floor's triangles at its near plane). The host's gxsoft does
// the unit's sums as the processor does and sees none. nv2a_gx makes a pass's positions by the transform unit
// where the pass's program and draw allow it (xf_prepare, world_xf_plan: the world positions the processor's, the
// rest the unit's) and by the processor otherwise, pass by pass: a surface whose passes are of both kinds
// z-fights on the console. Each depth-testing draw is noted by its vertices (clip_key) and way; once a frame's
// passes over the same vertices went both ways, every pass over them is the processor's (the processor's products
// of one program's text are the same bits from pass to pass, as on the Xbox) until PASS_SPLIT_FRAMES frames after
// the last. The first frame of such a surface still z-fights. "passrouteold" leaves each pass its own way.
enum { PASS_XF = 0, PASS_WORLD = 1, PASS_CPU = 2 };

// whether the draw's positions are the processor's because its vertices' passes went both ways recently
static bool pass_route_cpu(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    struct PassSplit *e;
    uint32_t key;

    if (g_pass_route_old || gx->pass_split_count == 0u || draw->source != WL_NV2A_SOURCE_ARRAYS || draw->count == 0u ||
        wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_TEST_ENABLE) == 0) {
        return false;
    }
    key = draw_key(gx, draw);
    e = &gx->pass_splits[key % PASS_SPLITS];
    if (e->frame == 0u || e->key != key || gx->frame + 1u - e->frame > PASS_SPLIT_FRAMES) {
        return false;
    }
    e->frame = gx->frame + 1u;
    return true;
}

// A depth-testing draw's way (PASS_*) noted against this frame's passes over its vertices (counted when it is
// not theirs: pass_split_draws) and the vertices kept for pass_route_cpu
static void pass_route_note(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, unsigned way) {
    struct PassRoute *r;
    bool writes;
    uint32_t key;

    if (draw->source != WL_NV2A_SOURCE_ARRAYS || draw->count == 0u || wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_TEST_ENABLE) == 0) {
        return;
    }
    writes = wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_MASK) != 0;
    key = draw_key(gx, draw);
    r = &gx->pass_routes[key % PASS_ROUTES];
    if (r->frame == gx->frame + 1u && r->key == key) {
        if (r->way != way) {
            struct PassSplit *e = &gx->pass_splits[key % PASS_SPLITS];

            gx->stats.pass_split_draws++;
            gx->stats.pass_split_vertices += draw->count;
            gx->stats.pass_split_ways[r->way][way]++;
            e->frame = gx->frame + 1u;
            e->key = key;
            gx->pass_split_count++;
        }
        // (the way of the pass that wrote the depth the later ones test)
        if (writes && !r->written) {
            r->way = (uint8_t)way;
            r->written = true;
        }
        return;
    }
    r->frame = gx->frame + 1u;
    r->key = key;
    r->way = (uint8_t)way;
    r->written = writes;
}

// ---- the geometry GX's clipper gets wrong (nv2a_clip.h, WL_NV2A_CLIP_GEOMETRY) ------------------------------
// The GX conformance cases on the console: a corner NaN or infinite drew a streak, a corner at 1e20 w a
// band at the wrong slope, and a triangle across w = 0 the clip point's colour extrapolated (HW2 errata 1.2). Every
// draw's triangles with such a corner are dropped or cut on the processor (made draws, the transform unit's for
// their position or whole, whatever they write: the cut takes the corners alone, so the passes of one surface
// are cut alike), and a transform unit's draw by index, whose positions GX reads from an array, is looked at
// before it is sent (clip_indexed_clear): one with such a triangle is sent through the processor instead, its
// vertices' words made as when no array is kept. Lines and points are never clipped by GX: left as they are.
// The switch "guardclipold" (WL_XB_GUARDCLIPOLD) sends them as before.
static bool clip_geometry_on(void) {
    return switched_on2(SWITCH2_GUARD_CLIP_OLD);
}

// (clipscanold: clip_indexed_clear's look as before clipscan, SWITCH4_CLIP_SCAN_OLD)
static bool clip_scan_on(void) {
    return switched_on4(SWITCH4_CLIP_SCAN_OLD);
}

// GX's clip space of a draw's positions as sent: the projection loaded, times the position matrix where the
// transform unit has one (NULL: none)
static void clip_space_of(const WlNv2aGx *gx, const float (*position)[4], float m[4][4]) {
    unsigned r, col;

    for (r = 0; r < 4; r++) {
        for (col = 0; col < 4; col++) {
            if (position != NULL) {
                m[r][col] = gx->clip_projection[r][0] * position[0][col] + gx->clip_projection[r][1] * position[1][col] +
                            gx->clip_projection[r][2] * position[2][col] + (col == 3 ? gx->clip_projection[r][3] : 0.0f);
            } else {
                m[r][col] = gx->clip_projection[r][col];
            }
        }
    }
}

// a position of the vertex cache's array (three big-endian floats an element) as words
static void clip_array_words(const uint8_t *positions, uint32_t element, uint32_t words[3]) {
    const uint8_t *p = positions + (size_t)element * 12u;

    words[0] = wl_rd_be32(p);
    words[1] = wl_rd_be32(p + 4);
    words[2] = wl_rd_be32(p + 8);
}

// (boxfloat) a float of the vertex cache's array (big-endian), loaded as a float where the processor's order is the
// array's (devkitPPC's GCC 16: a float lvalue is one float load, a memcpy of a word is a word load, a store to the
// stack and a float load)
typedef float BoxFloat __attribute__((may_alias));

static inline float box_float(const uint8_t *q) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return *(const BoxFloat *)(const void *)q;
#else
    float f;
    uint32_t word = wl_rd_be32(q);

    memcpy(&f, &word, sizeof f);
    return f;
#endif
}

// Whether a draw by index whose positions GX reads from `positions` (the vertex cache's array, element 0 the
// draw's least index) through the transform unit's `position` matrix has no triangle the geometry's cut takes:
// the box of its positions through GX's clip space first (wl_nv2a_clip_box: a draw before the eye, the most), then
// each element's corner code once (wl_nv2a_clip_code: the cut's cases are its corners', so a draw with no corner to
// cut has no triangle to cut), then each triangle in GX's order by its corners' codes (a large ground's box crosses
// the near plane, and its corners behind it are in triangles outside one plane whole: three bytes a triangle, not
// three corners through the matrix). The box asked first is the whole array's, made once when the vertex cache
// converted it (wl_nv2a_vcache_box): it holds the draw's, and the cases' clear region is convex (planes linear in
// the position, nv2a_clip.h), so a clear array's box clears the draw's: the verdict and counts the draw's box gives.
// Then the draw's own box: the array's elements one by one where they are no more than the draw's indices (each
// element once, no index read: those the indices skip looked at too, which can only make it say no sooner), else
// those the indices name. The codes are made for the elements the indices name alone, each once (clip_coded),
// where the indices are fewer than the span: the same verdict (a triangle's corners are named elements), and a
// draw whose named corners have no case counted clear by its corners even when an element it skips has one.
// The switch "clipscanold" (WL_XB_CLIPSCANOLD) looks as before: no array's box, and every element of the span coded.
static bool clip_indexed_rest(WlNv2aGx *gx, const WlNv2aDraw *draw, const uint8_t *p, WlGxDirectPrim prim,
                              const WlNv2aClipForm *form);

// (xfmemo) The frame's look at a draw of the same positions (the vertex cache's entry as converted: its array and
// source hash), the same indices (compared whole), range, primitive and clip space (its matrix's bits): its index in
// gx->xf_memo, or -1. Positions the vertex cache does not hold as one entry, or indices beyond 16 bits of the base,
// are not kept.
static int xf_memo_find(WlNv2aGx *gx, const WlNv2aDraw *draw, const uint8_t *p, WlGxDirectPrim prim,
                        const WlNv2aClipForm *form, const WlNv2aVCacheEntry *e) {
    uint32_t n, i;

    if (gx->xf_memo_frame != gx->frame) {
        gx->xf_memo_frame = gx->frame;
        gx->xf_memo_n = gx->xf_memo_used = 0;
    }
    for (n = 0; n < gx->xf_memo_n; n++) {
        const struct XfMemo *m = &gx->xf_memo[n];
        const uint16_t *kept = gx->xf_memo_pool + m->at;

        if (m->positions != p || m->array != e->array || m->hash != e->hash || m->first != e->first ||
            m->elements != e->count || m->count != draw->count || m->index_base != draw->index_base ||
            m->index_last != draw->index_last || m->prim != (uint8_t)prim ||
            memcmp(m->m, form->m, sizeof m->m) != 0) {
            continue;
        }
        if (draw->indices != NULL) {
            for (i = 0; i < draw->count && kept[i] == (uint32_t)(draw->indices[i] - draw->index_base); i++) {
            }
            if (i != draw->count) {
                continue;
            }
        }
        return (int)n;
    }
    return -1;
}

// (xfmemo) the look's verdict and counts kept, where there is room
static void xf_memo_keep(WlNv2aGx *gx, const WlNv2aDraw *draw, const uint8_t *p, WlGxDirectPrim prim,
                         const WlNv2aClipForm *form, const WlNv2aVCacheEntry *e, bool clear, const WlNv2aClipCounts *was) {
    const WlNv2aClipCounts *now = &gx->clip.counts;
    uint32_t need = draw->indices != NULL ? draw->count : 0u, i;
    struct XfMemo *m;

    if (gx->xf_memo_n >= XF_MEMO || gx->xf_memo_used + need > XF_MEMO_POOL) {
        return;
    }
    m = &gx->xf_memo[gx->xf_memo_n++];
    m->positions = p, m->array = e->array, m->hash = e->hash, m->first = e->first, m->elements = e->count;
    m->count = draw->count, m->index_base = draw->index_base, m->index_last = draw->index_last;
    m->prim = (uint8_t)prim;
    memcpy(m->m, form->m, sizeof m->m);
    m->at = gx->xf_memo_used;
    for (i = 0; i < need; i++) {
        gx->xf_memo_pool[m->at + i] = (uint16_t)(draw->indices[i] - draw->index_base);
    }
    gx->xf_memo_used += need;
    m->clear = clear;
    m->boxed = (uint8_t)(now->xf_boxed - was->xf_boxed);
    m->cornered = (uint8_t)(now->xf_cornered - was->xf_cornered);
    m->sent = (uint8_t)(now->xf_sent - was->xf_sent);
}

static bool clip_indexed_clear(WlNv2aGx *gx, const WlNv2aDraw *draw, const void *positions, const float (*position)[4]) {
    const uint8_t *p = positions;
    WlGxDirectPrim prim = gx_primitive(draw->primitive);
    WlNv2aClipForm form;
    WlNv2aClipCounts *counts = &gx->clip.counts;
    float lo[3] = {INFINITY, INFINITY, INFINITY}, hi[3] = {-INFINITY, -INFINITY, -INFINITY};
    uint32_t span;

    if (!clip_geometry_on() || p == NULL || !gx->projection.perspective || draw->count < 3u ||
        (prim != WL_GX_DIRECT_TRIANGLES && prim != WL_GX_DIRECT_TRIANGLE_STRIP && prim != WL_GX_DIRECT_TRIANGLE_FAN &&
         prim != WL_GX_DIRECT_QUADS)) {
        return true;
    }
    memset(&form, 0, sizeof form);
    form.float_old = !switched_on4(SWITCH4_CLIP_FLOAT_OLD);
    clip_space_of(gx, position, form.m);
    form.prim = (uint8_t)prim;
    form.words = 3;
    counts->xf_draws++;
    if (clip_scan_on() && wl_nv2a_vcache_box(&gx->vertices, p, lo, hi) && wl_nv2a_clip_box(&form, lo, hi)) {
        counts->xf_boxed++;
        return true;
    }
    if (switched_on4(SWITCH4_XF_MEMO_OLD) && (span = draw->index_last - draw->index_base + 1u) <= 65536u) {
        // (xfmemo: the draw looked at before in the frame, its verdict and counts again)
        const WlNv2aVCacheEntry *e = gx->vertices.last_position;

        if (e != NULL && e->kind == WL_NV2A_VCACHE_POSITION && e->array != NULL && p >= (const uint8_t *)e->array &&
            p < (const uint8_t *)e->array + (size_t)e->count * 12u) {
            int at = xf_memo_find(gx, draw, p, prim, &form, e);
            WlNv2aClipCounts was;
            bool clear;

            if (at >= 0) {
                const struct XfMemo *m = &gx->xf_memo[at];

                counts->xf_boxed += m->boxed;
                counts->xf_cornered += m->cornered;
                counts->xf_sent += m->sent;
                counts->xf_sent_vertices += m->sent != 0 ? draw->count : 0u;
                return m->clear;
            }
            was = *counts;
            clear = clip_indexed_rest(gx, draw, p, prim, &form);
            xf_memo_keep(gx, draw, p, prim, &form, e, clear, &was);
            return clear;
        }
    }
    return clip_indexed_rest(gx, draw, p, prim, &form);
}

// clip_indexed_clear past the array's box
static bool clip_indexed_rest(WlNv2aGx *gx, const WlNv2aDraw *draw, const uint8_t *p, WlGxDirectPrim prim,
                              const WlNv2aClipForm *form_in) {
    WlNv2aClipForm form = *form_in;
    WlNv2aClipCounts *counts = &gx->clip.counts;
    float lo[3] = {INFINITY, INFINITY, INFINITY}, hi[3] = {-INFINITY, -INFINITY, -INFINITY};
    uint32_t v, a[3], b[3], c[3], d[3], span, looked;
    unsigned k;
    bool nonfinite = false, whole;

    lo[0] = lo[1] = lo[2] = INFINITY;
    hi[0] = hi[1] = hi[2] = -INFINITY;
#define ELEMENT(i) ((draw->indices != NULL ? draw->indices[i] : draw->index_base + (i)) - draw->index_base)
    // (the elements looked at: the array's span where it is no more than the draw's count, else the indices')
    span = draw->index_last - draw->index_base + 1u;
    whole = draw->indices == NULL || span <= draw->count;
    looked = draw->indices == NULL ? draw->count : whole ? span : draw->count;
    if (!switched_on4(SWITCH4_BOX_FLOAT_OLD)) {
        // (boxfloatold: each position's words read, then each moved to a float, as before)
        for (v = 0; v < looked; v++) {
            clip_array_words(p, whole ? v : ELEMENT(v), a);
            for (k = 0; k < 3u; k++) {
                float f;

                memcpy(&f, &a[k], sizeof f);
                nonfinite = nonfinite || !(fabsf(f) <= 3.4028235e38f);
                lo[k] = f < lo[k] ? f : lo[k];
                hi[k] = f > hi[k] ? f : hi[k];
            }
        }
    } else {
        // (boxfloat: each position loaded as floats where the processor's byte order is the array's, big-endian,
        // the element's choice made once for the loop: the same box and the same nonfinite as clip_array_words')
        const uint32_t *const indices = draw->indices;
        const uint32_t index_base = draw->index_base;
        float lx = INFINITY, ly = INFINITY, lz = INFINITY, hx = -INFINITY, hy = -INFINITY, hz = -INFINITY;

        for (v = 0; v < looked; v++) {
            uint32_t e = whole ? v : (indices != NULL ? indices[v] : index_base + v) - index_base;
            const uint8_t *q = p + (size_t)e * 12u;
            float x = box_float(q), y = box_float(q + 4), z = box_float(q + 8);

            if (!(fabsf(x) <= 3.4028235e38f) || !(fabsf(y) <= 3.4028235e38f) || !(fabsf(z) <= 3.4028235e38f)) {
                nonfinite = true;
            }
            lx = x < lx ? x : lx;
            hx = x > hx ? x : hx;
            ly = y < ly ? y : ly;
            hy = y > hy ? y : hy;
            lz = z < lz ? z : lz;
            hz = z > hz ? z : hz;
        }
        lo[0] = lx, lo[1] = ly, lo[2] = lz;
        hi[0] = hx, hi[1] = hy, hi[2] = hz;
    }
    if (!nonfinite && wl_nv2a_clip_box(&form, lo, hi)) {
        counts->xf_boxed++;
        return true;
    }
    if (span <= CLIP_CODES) {
        // (each element's code once, then each triangle by its corners' codes: wl_nv2a_clip_codes_cut, the same
        // verdict as wl_nv2a_clip_case's; an index beyond the array, none in a well-made draw, a corner to cut)
        uint8_t *code = gx->clip_codes, *coded = gx->clip_coded;
        unsigned any = 0;

        if (!whole && clip_scan_on() && switched_on4(SWITCH4_CODE_FAST_OLD)) {
            // (codefast: the elements the indices name, each once, listed, then coded in one call)
            uint16_t *named = gx->clip_named;
            uint32_t m = 0;

            memset(coded, 0, (span + 7u) / 8u);
            for (v = 0; v < draw->count; v++) {
                uint32_t e = ELEMENT(v);

                if (e < span && (coded[e >> 3] & (1u << (e & 7u))) == 0) {
                    coded[e >> 3] |= (uint8_t)(1u << (e & 7u));
                    named[m++] = (uint16_t)e;
                }
            }
            any = wl_nv2a_clip_codes(&form, p, named, m, code);
        } else if (switched_on4(SWITCH4_CODE_FAST_OLD) && (whole || !clip_scan_on())) {
            any = wl_nv2a_clip_codes(&form, p, NULL, span, code);
        } else if (!whole && clip_scan_on()) {
            // (the elements the indices name, each once; those beyond the span, none in a well-made draw, CODE's)
            memset(coded, 0, (span + 7u) / 8u);
            for (v = 0; v < draw->count; v++) {
                uint32_t e = ELEMENT(v);

                if (e < span && (coded[e >> 3] & (1u << (e & 7u))) == 0) {
                    coded[e >> 3] |= (uint8_t)(1u << (e & 7u));
                    clip_array_words(p, e, a);
                    code[e] = wl_nv2a_clip_code(&form, a);
                    any |= code[e];
                }
            }
        } else {
            for (v = 0; v < span; v++) {
                clip_array_words(p, v, a);
                code[v] = wl_nv2a_clip_code(&form, a);
                any |= code[v];
            }
        }
        if (!(any & (WL_NV2A_CLIP_CODE_CASE | WL_NV2A_CLIP_CODE_NONFINITE))) {
            counts->xf_cornered++;
            return true;
        }
#define CODE(i) (ELEMENT(i) < span ? code[ELEMENT(i)] : (uint8_t)WL_NV2A_CLIP_CODE_NONFINITE)
        for (v = 2; v < draw->count; v++) {
            uint8_t ca, cb, cc;

            if ((prim == WL_GX_DIRECT_TRIANGLES && v % 3u != 2u) || (prim == WL_GX_DIRECT_QUADS && v % 4u != 3u)) {
                continue;
            }
            ca = CODE(prim == WL_GX_DIRECT_TRIANGLE_FAN ? 0u : prim == WL_GX_DIRECT_QUADS ? v - 3u : v - 2u);
            cb = CODE(prim == WL_GX_DIRECT_QUADS ? v - 2u : v - 1u);
            cc = CODE(prim == WL_GX_DIRECT_QUADS ? v - 1u : v);
            if (wl_nv2a_clip_codes_cut(ca, cb, cc) || (prim == WL_GX_DIRECT_QUADS && wl_nv2a_clip_codes_cut(ca, cc, CODE(v)))) {
                counts->xf_sent++;
                counts->xf_sent_vertices += draw->count;
                return false;
            }
        }
#undef CODE
        return true;
    }
    // (a span beyond the codes' room: the corners one by one, then each triangle as wl_nv2a_clip_case takes it)
    for (v = 0, k = 0; v < looked && k == 0; v++) {
        float f[3];

        clip_array_words(p, whole ? v : ELEMENT(v), a);
        memcpy(f, a, sizeof f);
        k = wl_nv2a_clip_position(&form, f);
    }
    if (k == 0) {
        counts->xf_cornered++;
        return true;
    }
    for (v = 2; v < draw->count; v++) {
        unsigned kind = 0;

        if ((prim == WL_GX_DIRECT_TRIANGLES && v % 3u != 2u) || (prim == WL_GX_DIRECT_QUADS && v % 4u != 3u)) {
            continue;
        }
        clip_array_words(p, ELEMENT(prim == WL_GX_DIRECT_TRIANGLE_FAN ? 0u : prim == WL_GX_DIRECT_QUADS ? v - 3u : v - 2u), a);
        clip_array_words(p, ELEMENT(prim == WL_GX_DIRECT_QUADS ? v - 2u : v - 1u), b);
        clip_array_words(p, ELEMENT(prim == WL_GX_DIRECT_QUADS ? v - 1u : v), c);
        kind = wl_nv2a_clip_case(&form, a, b, c);
        if (prim == WL_GX_DIRECT_QUADS) {
            clip_array_words(p, ELEMENT(v), d);
            kind |= wl_nv2a_clip_case(&form, a, c, d);
        }
        if (kind & WL_NV2A_CLIP_CASES_GEOMETRY) {
            counts->xf_sent++;
            counts->xf_sent_vertices += draw->count;
            return false;
        }
    }
#undef ELEMENT
    return true;
}

// whether the draw's triangles are looked at, its form set (wl_nv2a_clip_begin)
static bool clip_plan(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw, const DrawPlan *plan,
                      const WlGxDirectLayout *layout, const XfPlan *xf, bool x_position, bool count_pixels) {
    WlNv2aClipForm form;
    WlGxDirectPrim prim = gx_primitive(draw->primitive);
    unsigned projected = 0, n, r, cut = 0;
    bool geometry = clip_geometry_on(), whole_xf = plan->xf != NULL && !x_position;

    // (the geometry's cut takes a lit draw and the transform unit's whole draw sent too, as words: the position, a
    // lit layout's normal, the colours, each stage's s and t, vertex_pack_xf; not one whose positions GX reads from
    // an array, looked at before it is sent: clip_indexed_clear)
    if (!gx->projection.perspective || (whole_xf && !geometry) || count_pixels || (layout->lit != 0 && !geometry) ||
        (layout->lit != 0 && layout->texcoords_projected != 0) || (layout->indexed != 0 && !gx->made.indexed) ||
        plan->words > WL_NV2A_CLIP_WORDS || draw->count < 3u ||
        (prim != WL_GX_DIRECT_TRIANGLES && prim != WL_GX_DIRECT_TRIANGLE_STRIP && prim != WL_GX_DIRECT_TRIANGLE_FAN &&
         prim != WL_GX_DIRECT_QUADS)) {
        return false;
    }
    memset(&form, 0, sizeof form);
    form.float_old = !switched_on4(SWITCH4_CLIP_FLOAT_OLD);
    // (GX's clip space: the projection loaded, times the world form's position matrix where one is)
    clip_space_of(gx, gx->xf_position ? (const float (*)[4])xf->position : NULL, form.m);
    // (the words: the position, a lit layout's normal, the projected coordinates' three or nine, the colours, the
    // rest floats: wl_gx_direct_vertex_words)
    for (n = 0; n < 8; n++) {
        projected += (layout->texcoords_projected >> n) & 1u;
    }
    for (n = 0, r = 0; n < 8; n++) {
        if (layout->texcoords_projected & (1u << n)) {
            form.spheres = (uint8_t)(form.spheres | ((layout->texcoords_sphere & (1u << n)) ? 1u << r : 0u));
            r++;
        }
    }
    form.prim = (uint8_t)prim;
    form.words = (uint8_t)plan->words;
    form.color_at = (uint8_t)(3u + (layout->lit != 0 ? 3u : 0u) + (projected == 0 ? 0u : projected == 1u ? 3u : 9u));
    for (n = 0; n < layout->colors; n++) {
        form.colors = (uint8_t)(form.colors + ((layout->colors_register & (1u << n)) ? 0u : 1u));
    }
    if ((unsigned)form.color_at + form.colors > form.words) {
        return false;
    }
    // (the colours cut unless the draw writes the depth or passes over a depth written from its vertices: the
    // section's note; nor a lit one's, whose colours GX makes, nor the transform unit's whole draw's)
    if (switched_on3(SWITCH3_CLIP_OLD) && layout->lit == 0 && !whole_xf &&
        !(wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_TEST_ENABLE) != 0 &&
          (wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_MASK) != 0 || clip_depth_seen(gx, draw)))) {
        cut |= WL_NV2A_CLIP_COLOURS;
    }
    cut |= geometry ? WL_NV2A_CLIP_GEOMETRY : 0u;
    wl_nv2a_clip_begin(&gx->clip, &form, cut, clip_emit, gx);
    gx->clip.corners_old = !switched_on4(SWITCH4_CORNERS_FAST_OLD);
    gx->clip.case_old = !switched_on4(SWITCH4_CASE_FAST_OLD);
    wl_nv2a_clip_runs(&gx->clip, clip_emit_run);
    gx->clip.tail = false;
    return true;
}

// the rest of the draw to the processor: the primitive begun closed with `pad` copies of the last vertex it
// sent (every triangle they complete of zero area), the layout's words sent rather than read from the slots
static void clip_tail_begin(WlNv2aGx *gx, const DrawPlan *plan, const WlGxDirectLayout *layout, const XfPlan *xf,
                            uint32_t pad) {
    enum { PAD_RUN = 64 };

    gx->clip.counts.padded_vertices += pad;
    if (pad != 0) {
        uint32_t indices[PAD_RUN];
        const uint32_t *words[PAD_RUN];
        unsigned i;

        for (i = 0; i < PAD_RUN; i++) {
            indices[i] = gx->clip_last_index;
            words[i] = gx->clip_last_words;
        }
        while (pad != 0) {
            uint32_t n = pad < PAD_RUN ? pad : PAD_RUN;

            if (gx->made.indexed) {
                wl_gx_direct_vertices_index(indices, 0, n, NULL, 0);
            } else {
                wl_gx_direct_vertices_words(words, n, plan->words);
            }
            pad -= n;
        }
        wl_gx_direct_primitive_end();
    }
    if (layout->indexed != 0) {
        WlGxDirectLayout direct = *layout;

        // (a new layout puts the generators back: the transform unit's coordinates set again)
        direct.indexed = 0;
        wl_gx_direct_layout(&direct);
        if (plan->texgen_xf != 0) {
            texgen_xf_load(gx, plan, xf);
        }
    }
}

// the counts in the log every 600 frames
static void clip_status(const WlNv2aGx *gx) {
    const WlNv2aClipCounts *c = wl_nv2a_clip_counts(&gx->clip);

    if (gx->frame == 0 || gx->frame % 600u != 0) {
        return;
    }
    WL_LOG_I(TAG,
             "clip: %u made draws looked at (%u triangles): %u across w 0 with colours that differ (HW2 errata 1.2), "
             "%u with GX's colours off by more than %g, %u truly clipped by GX; %u draws cut on the processor%s (%u "
             "triangles cut, %u sent for them, halved %u deep at most, %u vertices closing a primitive), %u left "
             "whole (writing the depth or over it)",
             (unsigned)c->draws, (unsigned)c->triangles, (unsigned)c->straddling, (unsigned)c->affine,
             (double)WL_NV2A_CLIP_TOLERANCE, (unsigned)c->guard, (unsigned)c->cut_draws,
             switched_on3(SWITCH3_CLIP_OLD) ? "" : " (counted only: clipold)", (unsigned)c->cut_triangles,
             (unsigned)c->sent_triangles, (unsigned)c->deepest, (unsigned)c->padded_vertices,
             (unsigned)c->uncut_draws);
    WL_LOG_I(TAG,
             "clip geometry%s: %u triangles with a corner NaN or infinite (%u dropped), %u across GX's near plane, %u "
             "beyond its clipper's range; %u draws' rest through the processor for it, %u triangles cut; the transform "
             "unit's draws by index: %u looked at, %u clear by their box, %u by their corners, %u sent through the processor",
             clip_geometry_on() ? "" : " (counted only: guardclipold)", (unsigned)c->nonfinite, (unsigned)c->dropped,
             (unsigned)c->near, (unsigned)c->huge, (unsigned)c->geometry_draws, (unsigned)c->geometry_cut,
             (unsigned)c->xf_draws, (unsigned)c->xf_boxed, (unsigned)c->xf_cornered, (unsigned)c->xf_sent);
}

static uint32_t backend_draw_one(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw);

// the vertices of each primitive of a list (0: a strip, a fan, a loop or a polygon, whose primitives share them)
static uint32_t list_vertices(uint8_t primitive) {
    switch (primitive) {
    case WL_NV2A_PRIM_POINTS:
        return 1;
    case WL_NV2A_PRIM_LINES:
        return 2;
    case WL_NV2A_PRIM_TRIANGLES:
        return 3;
    case WL_NV2A_PRIM_QUADS:
        return 4;
    default:
        return 0;
    }
}

// vertices first .. first + count - 1 of a draw as a draw of their own
static void draw_piece(const WlNv2aDraw *draw, uint32_t first, uint32_t count, WlNv2aDraw *piece) {
    *piece = *draw;
    piece->count = count;
    if (draw->source == WL_NV2A_SOURCE_ARRAYS && draw->indices != NULL) {
        piece->indices = draw->indices + first; // (index_base and index_last still bound them)
    } else if (draw->source == WL_NV2A_SOURCE_ARRAYS) {
        piece->index_base = draw->index_base + first;
        piece->index_last = piece->index_base + count - 1u;
    } else if (draw->source == WL_NV2A_SOURCE_INLINE) {
        piece->inline_data = draw->inline_data + (size_t)first * draw->inline_stride;
    } else {
        piece->immediate = draw->immediate + first;
    }
}

// whether a draw's stencil test may change the stencil (a write mask, an operation other than KEEP)
static bool stencil_writes(const WlNv2aKelvin *k) {
    return wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_TEST_ENABLE) != 0 && (wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_MASK) & 0xFFu) != 0 &&
           (wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_FAIL) != 0x1E00u || wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_ZFAIL) != 0x1E00u ||
            wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_ZPASS) != 0x1E00u);
}

// the most primitives a MAX draw is passed one at a time (beyond, its passes are the whole draw's)
#define MAX_PIECES 64u

// A draw blended by MAX (XDK 3911 D3DBLENDOP_MAX: "Result = MAX(Source, Destination)"), which GX has not (RVL SDK
// GX.pdf 11.3, man GXSetBlendMode: blending by factors, a logic op, a subtraction), in two passes each fragment meets
// with the same destination: GX's subtraction, d - s clamped at 0, writing no depth, then its addition with factors
// of one, clamp0(d - s) + s = max(s, d), in each channel the colour mask writes (wl_nv2a_gx_blend_max_pass; the
// reference: xbox/tests/gpu/test_xbox_nv2a_blend.c). A list's primitives are passed one at a time, as the NV2A
// blends them in order (two that overlap passed together would leave d - s1 - s2 + s1 + s2); a strip's or a fan's
// over the whole draw. Halo's MAX draws (ONE/ONE, colour without alpha into the A8R8G8B8 back buffer,
// a texture times the diffuse, the stencil's layer bit tested EQUAL 0) are quads of a few each. A stencil test that
// writes nothing is the same plan at each pass (stencil_plan_draw: a depth layer, no mark). One pass approximated
// (s (1 - d) + d, minmaxold's) for a draw counting its pixels or writing the stencil, whose effects are a draw's
static uint32_t blend_max_draw(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    uint32_t per = list_vertices(draw->primitive), first, step;
    WlNv2aDraw piece;

    if (wl_nv2a_k(k, WL_NV2A_K_SET_ZPASS_PIXEL_COUNT_ENABLE) != 0 || stencil_writes(k) ||
        (wl_nv2a_k(k, WL_NV2A_K_SET_COLOR_MASK) & 0x01010101u) == 0 || draw->count == 0) {
        gx->stats.blend_max_one++;
        return backend_draw_one(gx, k, draw);
    }
    if (per == 0 || draw->count / per > MAX_PIECES || draw->count % per != 0 || !switched_on3(SWITCH3_MAX_WHOLE)) {
        step = draw->count;
        gx->stats.blend_max_whole++;
    } else {
        step = per;
        gx->stats.blend_max_split++;
        gx->stats.blend_max_pieces += draw->count / per;
    }
    for (first = 0; first < draw->count; first += step) {
        draw_piece(draw, first, step, &piece);
        gx->max_pass = 1;
        gx->dirty |= WL_NV2A_DIRTY_RASTER; // (each pass's blending applied, whatever the draw before left)
        (void)backend_draw_one(gx, k, &piece);
        gx->max_again = true;
        gx->max_pass = 2;
        {
            // (a triangle clip_plan cuts is cut alike at both passes, its tail drawn by each; counted once)
            WlNv2aClipCounts counted = gx->clip.counts;

            (void)backend_draw_one(gx, k, &piece);
            gx->clip.counts = counted;
        }
    }
    gx->max_pass = 0;
    gx->max_again = false;
    // (GX's state as the draw's next applies it: the blending as the tracker's)
    gx->dirty |= WL_NV2A_DIRTY_RASTER;
    return 0;
}

static uint32_t backend_draw(void *user, const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    WlNv2aGx *gx = user;

    if (wl_nv2a_k(k, WL_NV2A_K_SET_BLEND_ENABLE) != 0) {
        uint32_t equation = wl_nv2a_k(k, WL_NV2A_K_SET_BLEND_EQUATION);

        if (equation == WL_NV2A_BLEND_EQ_MAX && switched_on3(SWITCH3_MIN_MAX_OLD)) {
            return blend_max_draw(gx, k, draw);
        }
        gx->stats.blend_max_one += equation == WL_NV2A_BLEND_EQ_MAX ? 1u : 0u;
        gx->stats.blend_min += equation == WL_NV2A_BLEND_EQ_MIN ? 1u : 0u;
    }
    return backend_draw_one(gx, k, draw);
}

static uint32_t backend_draw_body(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw);

// a draw: its key (draw_key) and its batches' words wanted (made.words_wanted) are its own, forgotten after it
static uint32_t backend_draw_one(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    uint32_t drawn;

    gx->key_draw = NULL;
    gx->made.words_wanted = false;
    drawn = backend_draw_body(gx, k, draw);
    gx->key_draw = NULL;
    gx->made.words_wanted = false;
    return drawn;
}

static uint32_t backend_draw_body(WlNv2aGx *gx, const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    WlNv2aSurface surface;
    WlGxDirectLayout layout;
    DrawPlan plan;
    XfPlan xf;
    bool exact, xf_ok, indexed = false, count_pixels = wl_nv2a_k(k, WL_NV2A_K_SET_ZPASS_PIXEL_COUNT_ENABLE) != 0;
    const void *arrays[WL_GX_DIRECT_ARRAY_NORMAL + 1] = {NULL};
    float corners[3][2], area = 0.0f;
    uint32_t v, seen = 0, first = 0, run, attributes, batch, asked;
    unsigned stage;
    bool rebind, pixel, raster, texinval, x_position = false, clip, begun = false;

    // (what changed since the last draw, kept until a draw applies it; a MAX draw's later passes its raster state
    // alone, blend_max_draw)
    gx->dirty |= gx->max_again ? (uint32_t)WL_NV2A_DIRTY_RASTER : k->dirty;
    clip_depth_note(gx, k, draw);
    gx->xf_why = WL_NV2A_GX_XF_WHYS;
    if (wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_TEST_ENABLE)) {
        // GX has no stencil. A pass that writes only the stencil (no colour, no depth) draws
        // nothing GX can keep, and is skipped; any other is drawn as if its test passed, as
        // OpenCE-Wii's Direct3D device on GX does for the same game: skipping them lost about half
        // of a level whose geometry is drawn with the stencil test on (Halo's a10)
        // (an occlusion query with the test on is counted: the stencil's layer is in its depth, query_count)
        // (one that writes the stencil then has those bits unknown to the layers: a test of them ignored)
        if (wl_nv2a_k(k, WL_NV2A_K_SET_COLOR_MASK) == 0 && wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_MASK) == 0 &&
            !(count_pixels && switched_on3(SWITCH3_STENCIL_QUERY_OLD))) {
            uint32_t writes = wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_MASK) & 0xFFu & ~gx->stencil_rule.bit;

            if (writes != 0 && (wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_FAIL) != 0x1E00u ||
                                wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_ZFAIL) != 0x1E00u ||
                                wl_nv2a_k(k, WL_NV2A_K_SET_STENCIL_OP_ZPASS) != 0x1E00u)) {
                gx->stencil_rule.unknown |= writes;
                gx->stats.stencil_ignored++;
            }
            gx->stats.stencil_skipped++;
            return 0;
        }
    }
    if (gx->dev == NULL || !wl_nv2a_pipeline_begin(&gx->pipeline, k)) {
        return 0;
    }
    wl_nv2a_geocheck_draw(&gx->pipeline, k, draw);
    wl_nv2a_surface(k, &surface);
    if (!stencil_plan_draw(gx, k, &surface)) {
        gx->stats.stencil_never++;
        return 0;
    }
    if (!surface_prepare(gx, &surface, k)) {
        return 0;
    }
    stencil_mark(gx);
    gx->window_cull = depth_window_culls(k, surface.depth_max > 0.0f ? surface.depth_max : 16777215.0f);
    gx->stats.depth_window_draws += gx->window_cull ? 1u : 0u;
    gx->stats.draws += gx->max_again ? 0u : 1u;
    gx->stats.vertices += gx->max_pass <= 1u ? draw->count : 0u; // (a MAX draw's first passes: its pieces once)
    wl_gx_hang_where(0, "nv2a draws", gx->stats.draws);
    if ((wl_nv2a_k(k, WL_NV2A_K_SET_COLOR_MASK) & 0x01010101u) == 0 && wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_MASK) == 0) {
        // (nothing written: its pixel count alone, or nothing)
        display_textures_note(gx, k);
        if (count_pixels && gx->pipeline.program != NULL) {
            return unwritten_count(gx, k, draw, &surface);
        }
        if (!count_pixels) {
            gx->stats.unwritten_skipped++;
            return 0;
        }
    }
    if (wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_MASK) != 0 && wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_TEST_ENABLE) != 0) {
        query_unsync(gx); // (a draw that writes depth: a later query's reads wait for it, query_count)
    }
    // the state GX keeps from the last draw that applied it, applied again where it changed: the
    // raster state (its methods, the surface's depth buffer), the textures (theirs, the combiners'
    // stage programs; one changing within frames always), the pixel program (the combiners, the
    // textures bound, the fog)
    raster = !gx->state_valid || (gx->dirty & (WL_NV2A_DIRTY_RASTER | WL_NV2A_DIRTY_SURFACE));
    if (raster) {
        gx->states_exact = states_apply(gx, k, &surface);
    } else {
        gx->stats.raster_kept++;
    }
    rebind = !gx->state_valid || gx->textures_volatile || (gx->dirty & (WL_NV2A_DIRTY_TEXTURES | WL_NV2A_DIRTY_COMBINERS));
    texinval = g_texinvalall;
    if (texinval) {
        // (texinvalall: every TLUT loaded again at its bind, the textures bound again for it)
        if (!g_texinval.was_on) {
            texinval_begin();
        }
        wl_gx_tlut_invalidate();
        wl_gx_shadow_tlut_forget(WL_GX_SHADOW_TLUT_SLOTS); // (the host's wl_gx_tlut_invalidate forgets none)
        rebind = true;
    }
    if (rebind) {
        textures_bind(gx, k);
    } else {
        gx->stats.textures_kept++;
        textures_sync(gx);
    }
    if (texinval) {
        texinval_draw(gx);
    }
    // (the program is a function of the combiners, the fog and the textures as pixel_textures_same
    // reads them, which change only where they are bound: kept, with the TEV as it left it, unless
    // one of them changed)
    pixel = !gx->state_valid || (gx->dirty & WL_NV2A_DIRTY_PIXEL) != 0;
    if (rebind && !pixel_textures_same(gx)) {
        pixel = true;
    }
    if (pixel) {
        gx->tev_exact = tev_setup(gx, k);
    } else {
        gx->stats.combiners_kept++;
        if (!gx->last_used) {
            gx->stats.programs_unusable++;
        }
    }
    alpha_kill_apply(gx, k, raster || rebind || pixel);
    gx->state_valid = true;
    gx->dirty = 0;
    seen_count(gx);
    WL_TEX_TRACE(wl_nv2a_textrace_draw((uint8_t)((gx->standin_hidden ? 1u : 0u) | (gx->states_exact && gx->tev_exact ? 0u : 2u)),
                                       gx->texcoords | (uint32_t)gx->channels << 12, gx->entries, WL_NV2A_TEXTURES));
    if (wl_nv2a_flight_on && !gx->max_again) {
        // (the flight recorder's draw: nv2a_flight.h)
        wl_nv2a_flight_draw(draw->serial, draw->primitive, draw->count,
                            gx->pipeline.program != NULL ? (uint32_t)gx->pipeline.program->hash : 0u,
                            (uint8_t)((gx->states_exact && gx->tev_exact ? 0u : WL_NV2A_FLIGHT_APPROX) |
                                      (gx->standin_hidden ? WL_NV2A_FLIGHT_HIDDEN : 0u)),
                            !gx->tev_exact ? gx->tev_why : gx->states_why, gx->entries, 0);
    }
    if (wl_nv2a_drawwatch_on && !gx->max_again) { // (every draw's positions and box: nv2a_drawwatch.h)
        wl_nv2a_drawwatch_draw(draw->serial, draw->primitive, draw->count, gx->pipeline.program != NULL ? (uint32_t)gx->pipeline.program->hash : 0u, gx->entries, gx->view_w, gx->view_h);
    }
    if (gx->standin_hidden) {
        gx->stats.standin_hidden++;
        return 0;
    }
    wl_nv2a_texverify_draw(gx->entries, WL_NV2A_TEXTURES); // (nv2a_texverify.h: the TMEM order, TLUT slots)
    exact = gx->states_exact && gx->tev_exact;
    if (!exact && !gx->max_again) {
        gx->stats.approximations++;
        gx->stats.approx_why[!gx->tev_exact ? gx->tev_why : gx->states_why]++;
    }

    memset(&layout, 0, sizeof layout);
    layout.colors = (gx->channels & 2u) ? 2u : (gx->channels & 1u) ? 1u : 0u;
    layout.texcoords = (uint8_t)(gx->texcoords & 0x1Fu);
    layout.texcoord_s = (uint8_t)(1u << WL_XBOX_PSH_FOG_TEXCOORD);

    plan.live = WL_XBOX_VSH_LIVE_POSITION;
    plan.xf = NULL;
    plan.stage_count = 0;
    plan.projected_count = 0;
    plan.texgen_xf = 0;
    plan.colors = layout.colors;
    plan.channels = gx->channels;
    plan.texcoords = layout.texcoords;
    plan.words = 3u + layout.colors;
    if (layout.colors >= 1) {
        plan.live |= WL_XBOX_VSH_LIVE_D0;
    }
    if (layout.colors >= 2) {
        plan.live |= WL_XBOX_VSH_LIVE_D1;
    }
    for (stage = 0; stage < WL_NV2A_TEXTURES; stage++) {
        if (gx->texcoords & (1u << stage)) {
            stage_plan(&plan.stages[stage], gx->entries[stage], wl_nv2a_stage_program(k, stage));
            plan.stage_list[plan.stage_count++] = stage;
            plan.live |= (unsigned)WL_XBOX_VSH_LIVE_T0 << stage;
            plan.words += 2u;
        }
    }
    if (gx->texcoords & (1u << WL_XBOX_PSH_FOG_TEXCOORD)) {
        plan.live |= WL_XBOX_VSH_LIVE_FOG;
        plan.words += 1u;
    }
    plan.dependent = gx->dependent;
    if (plan.dependent != 0) {
        // (the tangent frame's rows and the eye: coordinates 1 to 3 the program makes, sent as R's or N's)
        plan.live |= (unsigned)WL_XBOX_VSH_LIVE_T0 << 1 | (unsigned)WL_XBOX_VSH_LIVE_T0 << 2 |
                     (unsigned)WL_XBOX_VSH_LIVE_T0 << 3;
        if (plan.dependent & DEPENDENT_REFLECT) {
            plan.stages[3].reflect = true;
            plan.stages[3].sphere = false;
            plan.stages[3].spot = 0;
            plan.stages[3].projective = false;
            plan.stages[3].linear = false;
        }
    }
    plan.sx = (float)surface.samples_x;
    plan.sy = (float)surface.samples_y;
    plan.to_sx = power_of_two(surface.samples_x) ? 1.0f / plan.sx : 0.0f;
    plan.to_sy = power_of_two(surface.samples_y) ? 1.0f / plan.sy : 0.0f;
    plan.landing = count_pixels;
    plan.fused_known = false;
    plan.fused = NULL;
    plan.depth_max = surface.depth_max > 0.0f ? surface.depth_max : 16777215.0f;
    plan.scale = k->constants[WL_NV2A_CONSTANT_VIEWPORT_SCALE];
    plan.offset = k->constants[WL_NV2A_CONSTANT_VIEWPORT_OFFSET];

    sphere_xf_plan(gx, &plan, &layout);
    gx->projection = projection_fit(gx, k, draw, plan.depth_max, fit_target(gx, &surface));
    if (gx->cfg.depth_check) {
        projection_check(gx, k, draw, &gx->projection, plan.depth_max);
    }
    if (gx->projection.perspective && !gx->max_again) {
        gx->stats.perspective_draws++;
    }
    projection_load(gx, k, &gx->projection);

    // the transform unit's draw, or the processor's (the transform unit's matrices then the identity; the
    // processor's when another pass over the vertices was: pass-route)
    gx->pass_cpu_now = pass_route_cpu(gx, k, draw);
    xf_ok = xf_prepare(gx, k, draw, &plan, count_pixels, &xf);
    if (xf_ok && !xf.full) {
        // (the position alone: the layout and the coordinates as the processor makes them, once the
        // fetch is planned: xf_position_layout)
        plan.xf = &xf;
        x_position = true;
    } else if (xf_ok) {
        plan.xf = &xf;
        plan.words = xf.words;
        layout.texcoords = 0;
        for (stage = 0; stage < WL_NV2A_TEXTURES; stage++) {
            if (plan.texcoords & (1u << stage)) {
                if (xf.stage_source[stage] < WL_XBOX_VSH_INPUT_COUNT) {
                    layout.texcoords |= (uint8_t)(1u << stage);
                } else {
                    layout.texcoords_generated |= (uint8_t)(1u << stage);
                }
            }
        }
        layout.lit = (uint8_t)xf.lit;
        indexed = xf_arrays(gx, draw, &plan, &xf, &layout, arrays);
        if (indexed && !clip_indexed_clear(gx, draw, arrays[WL_GX_DIRECT_ARRAY_POSITION], (const float (*)[4])xf.position)) {
            // (a triangle GX's clipper gets wrong: the words sent, cut where they must be, clip_plan)
            indexed = false;
            layout.indexed = 0;
        }
        if (indexed) {
            gx->xf_why = WL_NV2A_GX_XF_INDEXED;
            if (switched_on(SWITCH_NO_COLOR_REGISTER)) {
                // (a constant colour, which every vertex would send as the same word, GX's channel
                // register instead: four bytes a vertex fewer)
                unsigned c;

                for (c = 0; c < plan.colors && c < 2u; c++) {
                    if (xf.color_source[c] < 0) {
                        layout.colors_register |= (uint8_t)(1u << c);
                    }
                }
                // (GX's transform unit is told how many colours a vertex sends, not which (XF 0x1008, as
                // for the texture coordinates): colour 1 sent alone is the vertex's colour 0, and channel
                // 1 reads a colour no vertex sends (black on the console, where Dolphin files it by name).
                // The SDK's GXSetChanCtrl and GXSetVtxDesc pages, the verifier's warning 070. Colour 0 is
                // sent with each vertex then, unless channel 1 is lit whole and reads no vertex colour)
                if ((layout.colors_register & 3u) == 1u && plan.colors >= 2u && ((xf.lit >> 2) & 3u) != 3u &&
                    switched_on3(SWITCH3_COLOR_SLOT_OLD)) {
                    layout.colors_register = 0;
                    gx->stats.color_slot_draws++;
                }
            }
        }
        wl_gx_direct_layout(&layout);
        if (xf.lit != 0) {
            wl_gx_direct_lighting(&xf.lighting);
            gx->stats.xf_lit_draws++;
            if (indexed) {
                wl_gx_direct_array(WL_GX_DIRECT_ARRAY_NORMAL, arrays[WL_GX_DIRECT_ARRAY_NORMAL],
                                   wl_nv2a_vcache_element_bytes(WL_NV2A_VCACHE_NORMAL));
            }
        }
        if (layout.colors_register != 0) {
            // (the register is also a lit channel's material, white: a lit colour channel keeps its
            // red, green and blue at 255, a lit alpha channel its alpha, and the unlit one of the
            // pair reads the vertex's constant colour)
            unsigned c;

            for (c = 0; c < 2u; c++) {
                if (layout.colors_register & (1u << c)) {
                    uint32_t lit = (xf.lit >> (2u * c)) & 3u;

                    wl_gx_direct_material(c, xf.color_word[c] | ((lit & 1u) ? 0xFFFFFF00u : 0u) | ((lit & 2u) ? 0xFFu : 0u));
                }
            }
        }
        for (stage = 0; indexed && stage < WL_GX_DIRECT_ARRAY_TEXCOORD0 + WL_NV2A_TEXTURES; stage++) {
            if (layout.indexed & (1u << stage)) {
                wl_gx_direct_array(stage, arrays[stage],
                                   wl_nv2a_vcache_element_bytes(stage == WL_GX_DIRECT_ARRAY_POSITION ? WL_NV2A_VCACHE_POSITION
                                                                : stage < WL_GX_DIRECT_ARRAY_TEXCOORD0 ? WL_NV2A_VCACHE_COLOR
                                                                                                       : WL_NV2A_VCACHE_TEXCOORD));
            }
        }
        if (indexed && wl_nv2a_vcache_made(&gx->vertices)) {
            vc_invalidate(gx);
        }
        wl_gx_direct_position_matrix((const float (*)[4])xf.position);
        gx->xf_position = true;
        for (stage = 0; stage < WL_NV2A_TEXTURES; stage++) {
            if (plan.texcoords & (1u << stage)) {
                wl_gx_direct_texgen(stage,
                                    xf.stage_source[stage] < WL_XBOX_VSH_INPUT_COUNT ? WL_GX_DIRECT_TG_TEXCOORD
                                                                                      : WL_GX_DIRECT_TG_POSITION,
                                    (const float (*)[4])xf.stage_matrix[stage]);
                gx->xf_texgens |= (uint8_t)(1u << stage);
            }
        }
        gx->stats.xf_draws++;
        gx->stats.xf_vertices += draw->count;
    } else {
        // (the layout set once the fetch is planned: skin_lit may light d0)
        memset(&xf, 0, sizeof xf);
        if (gx->xf_position) {
            wl_gx_direct_position_matrix(NULL);
            gx->xf_position = false;
        }
        for (stage = 0; gx->xf_texgens != 0 && stage < 8; stage++) {
            if (gx->xf_texgens & (1u << stage)) {
                wl_gx_direct_texgen(stage, WL_GX_DIRECT_TG_TEXCOORD, NULL);
            }
        }
        gx->xf_texgens = 0;
    }
    gx->stats.xf_why_draws[gx->xf_why]++;
    gx->stats.xf_why_vertices[gx->xf_why] += draw->count;

    if (indexed) {
        // (the vertices' indices alone, and the colours' words the transform unit's draw sends)
        uint32_t words[2];
        unsigned colors = 0, c;

        for (c = 0; c < plan.colors && c < 2u; c++) {
            if (!(layout.indexed & (1u << (WL_GX_DIRECT_ARRAY_COLOR0 + c))) && !(layout.colors_register & (1u << c))) {
                words[colors++] = xf.color_word[c];
            }
        }
        draw_bytes(gx, &layout, draw->count);
        if (wl_nv2a_drawwatch_on) { // (sampled positions through the unit's matrix: nv2a_drawwatch.h)
            wl_nv2a_drawwatch_indexed((layout.indexed & (1u << WL_GX_DIRECT_ARRAY_POSITION)) != 0u ? arrays[WL_GX_DIRECT_ARRAY_POSITION] : NULL, draw->indices, draw->index_base, draw->count, (const float (*)[4])xf.position, gx->projection.perspective);
        }
        wl_gx_direct_primitive_begin(gx_primitive(draw->primitive), draw->count);
        wl_gx_direct_vertices_index(draw->indices, draw->index_base, draw->count, words, colors);
        wl_gx_direct_primitive_end();
        pass_route_note(gx, k, draw, PASS_XF);
        gx->stats.indexed_draws++;
        gx->stats.indexed_vertices += draw->count;
        return 0;
    }
    gx->memo_stamp++;
    // (the fetch decided once for the draw: the attributes the program reads, the current values'
    // written once into every run's inputs)
    attributes = plan.xf == NULL ? wl_nv2a_pipeline_inputs(&gx->pipeline, plan.live)
                 : xf.full         ? xf.attributes
                                   : wl_nv2a_pipeline_inputs(&gx->pipeline, plan.live) | 1u;
    wl_nv2a_fetch_plan(draw, attributes, &gx->fetch);
    wl_nv2a_fetch_constants(&gx->fetch, k, gx->batch.inputs, WL_XBOX_VSH_BATCH);
    plan.lit = plan.lit_wanted = false;
    if (x_position) {
        xf_position_layout(gx, k, draw, &plan, &xf, &layout);
    } else if (plan.xf == NULL) {
        WlGxDirectLighting lighting;
        bool lit, world;

        (void)made_begin(gx, draw->count);
        lit = skin_lit(gx, k, &plan, &lighting);
        if (lit) {
            layout.lit = 1u;
            plan.words += sphere_lit_words(mask_bits8(plan.sphere_xf));
        }
        // (the world position's form decided before the layout: GX's texgen may make coordinates)
        world = world_xf_plan(gx, k, draw, &plan, &xf);
        if (world || texgen_fused_plan(gx, k, draw, &plan, &xf)) {
            texgen_xf_layout(&plan, &layout);
        }
        made_layout(gx, &layout);
        wl_gx_direct_layout(&layout);
        if (lit) {
            wl_gx_direct_lighting(&lighting);
            gx->stats.skin_lit_draws++;
            gx->stats.skin_lit_vertices += draw->count;
        }
        if (world) {
            wl_gx_direct_position_matrix((const float (*)[4])xf.position);
            gx->xf_position = true;
            gx->stats.xf_position_draws++;
        }
        if (plan.texgen_xf != 0) {
            texgen_xf_load(gx, &plan, &xf);
            gx->stats.xf_texgen_draws++;
            gx->stats.xf_texgen_vertices += draw->count;
        }
    }
    // (a draw made into the ring with no projective coordinates to find: its form, unless a plan above
    // found it, decided now, as its first batch would (fused_for), which then may take DRAW_BATCH too:
    // draw_batch)
    if (gx->made.ring_on && !plan.fused_known && !plan.landing && (plan.xf == NULL || !plan.xf->full) &&
        draw->count != 0 && switched_on2(SWITCH2_SMALL_BATCH) && !projected_possible(gx, &plan)) {
        plan.fused_known = true;
        plan.fused = fused_form(gx, &plan);
    }
    batch = draw_batch(gx, &plan);
    run = draw->count < batch ? draw->count : batch;
    // (the first two batches' vertices asked for, then each batch the next one's: wl_nv2a_fetch_prefetch)
    asked = run + batch;
    draw_prefetch(gx, &gx->fetch, draw, 0, asked);
    // (flushlate: each batch's slots written back after the clip guard's look, before GX is sent their indices)
    gx->made.flush_late = switched_on4(SWITCH4_MADE_FLUSH_OLD);
    // (the first batch, which finds the projective coordinates GX is to divide at each pixel)
    if (draw->count != 0 && vertices_make(gx, k, draw, 0, run, &plan, &layout)) {
        // (projected coordinates: the position sent, as the other attributes are; or all read from
        // the slots)
        if (gx->made.ring_on) {
            made_layout(gx, &layout);
        } else {
            layout.indexed = layout.texcoords_projected != 0 ? 0u : layout.indexed;
        }
        wl_gx_direct_layout(&layout);
    }
    if (gx->made.blocked) {
        // (its slots not placed, the ring's chunk the GPU's still: the draw skipped, no primitive sent, made_place)
        gx->made.blocked = false;
        gx->made.ring_on = gx->made.indexed = false;
        gx->made.flush_late = false;
        wl_nv2a_fb_skip(WL_NV2A_FB_DRAW_RING_FENCE);
        return 0;
    }
    if (gx->made.ring_on) {
        gx->made.indexed = made_arrays(gx, &plan, &layout);
    }
    pass_route_note(gx, k, draw, plan.xf == NULL ? PASS_CPU : plan.xf->world ? PASS_WORLD : PASS_XF);
    draw_bytes(gx, &layout, draw->count);
    clip = clip_plan(gx, k, draw, &plan, &layout, &xf, x_position, count_pixels);
    // (drawfixed: the later batches' words written where the clip guard reads them, gx->batch.words, as the first
    // batch's are: a slot's words are made_read's, each vertex's slot by its index; drawfixedold gathers them)
    gx->made.words_wanted = clip && draw_fixed_on();
    batch = draw_batch(gx, &plan);
    for (first = 0; first < draw->count; first += run) {
        run = first == 0 ? run : batch;
        run = draw->count - first < run ? draw->count - first : run;
        if (first != 0) {
            // (the next batch's vertices asked for, from the end of those asked before)
            uint32_t ahead = first + run + batch;

            draw_prefetch(gx, &gx->fetch, draw, asked, ahead - asked);
            asked = ahead;
            vertices_make(gx, k, draw, first, run, &plan, NULL);
        }
        if (wl_nv2a_geocheck_sample(&g_geo_batches)) {
            made_geocheck(gx, k, draw, &plan, first, run, !gx->made.indexed && layout.indexed != 0);
        }
        WL_NV2A_DRAWWATCH_BATCH(gx->made.indexed || layout.indexed == 0 ? run : 0u, made_read(gx, v_), gx->projection.perspective, plan.xf != NULL || gx->xf_position ? (const float (*)[4])xf.position : NULL); // (nv2a_drawwatch.h)
        if (clip) {
            // (the triangles the batch completes looked at: from the first GX cannot draw right, the rest of the
            // draw through the processor, clip_plan)
            const uint32_t *gathered[DRAW_BATCH];
            const uint32_t *const *made = gx->batch.words;

            if (!gx->made.words_wanted) {
                for (v = 0; v < run; v++) {
                    gathered[v] = made_read(gx, v);
                }
                made = gathered;
            }
            if (!gx->clip.tail && wl_nv2a_clip_scan(&gx->clip, made, run)) {
                clip_tail_begin(gx, &plan, &layout, &xf, begun ? draw->count - first : 0);
                begun = false;
            }
            if (gx->clip.tail) {
                wl_nv2a_clip_tail(&gx->clip, made, run);
                if (gx->made.flush_late && gx->made.ring_on) {
                    made_flush(gx);
                }
                continue;
            }
        }
        if (gx->made.flush_late && gx->made.ring_on) {
            made_flush(gx);
        }
        if (!begun) {
            wl_gx_direct_primitive_begin(gx_primitive(draw->primitive), draw->count);
            begun = true;
        }
        // (the batch's vertices into the FIFO in one call: their slots' indices, or their words)
        if (gx->made.indexed) {
            if (__builtin_expect(g_made_check.on, 0)) {
                made_check_send(gx, run, plan.words);
            }
            wl_gx_direct_vertices_index(gx->made.index, 0, run, NULL, 0);
        } else if (layout.indexed != 0) {
            wl_gx_direct_vertices_position_index(draw->indices, draw->index_base, first, run, gx->batch.words, 3u,
                                                 plan.words - 3u);
        } else {
            wl_gx_direct_vertices_words(gx->batch.words, run, plan.words);
        }
        if (clip) {
            // (the last vertex sent, for a cut in a later batch to close the primitive with)
            if (gx->made.indexed) {
                gx->clip_last_index = gx->made.index[run - 1u];
            } else {
                memcpy(gx->clip_last_words, gx->batch.words[run - 1u], sizeof(uint32_t) * plan.words);
            }
        }
        for (v = 0; count_pixels && v < run; v++) {
            landing_area(draw->primitive, batch_vertex(gx, v), &seen, corners, &area);
        }
    }
    if (begun) {
        wl_gx_direct_primitive_end();
    }
    gx->made.flush_late = false;
    if (clip) {
        wl_nv2a_clip_end(&gx->clip);
    }
    made_end(gx, draw->count);
    wl_nv2a_fb_n(WL_NV2A_FB_GX_QUERY_DRAWN, count_pixels); // (a drawn draw's count: its area, no depth test)
    {
        float most = (float)gx->view_w * (float)gx->view_h, pixels = area * 0.5f;

        return (uint32_t)(pixels > most ? most : pixels);
    }
}

// ---- clears ---------------------------------------------------------------------------------------

static void backend_clear(void *user, const WlNv2aKelvin *k, uint32_t flags) {
    ((WlNv2aGx *)user)->query_synced = false;
    WlNv2aGx *gx = user;
    WlNv2aSurface s;
    uint32_t h = wl_nv2a_k(k, WL_NV2A_K_SET_CLEAR_RECT_HORIZONTAL);
    uint32_t v = wl_nv2a_k(k, WL_NV2A_K_SET_CLEAR_RECT_VERTICAL);
    bool colour = (flags & WL_NV2A_CLEAR_COLOR) != 0, depth = (flags & WL_NV2A_CLEAR_Z) != 0;
    // (only some of the colour's channels: red, green and blue together, or alpha alone, on GX)
    bool rgb = (flags & (WL_NV2A_CLEAR_R | WL_NV2A_CLEAR_G | WL_NV2A_CLEAR_B)) != 0;
    bool part = colour && rgb != ((flags & WL_NV2A_CLEAR_A) != 0);
    uint32_t x0, x1, y0, y1, rgba;
    float z;

    wl_nv2a_surface(k, &s);
    // (the second stencil bit's depth written back first; a stencil clear makes every bit its value again)
    stencil_restore(gx);
    if ((flags & WL_NV2A_CLEAR_STENCIL) && s.zeta_format != 0) {
        wl_nv2a_stencil_cleared(&gx->stencil_rule, k);
    }
    depth = depth && s.zeta_format != 0;
    if (!colour && !depth) {
        return;
    }
    gx->stats.clears++;
    // the rectangle: inclusive edges, in samples
    x0 = (h & 0xFFFFu) / s.samples_x;
    x1 = ((h >> 16) + 1u) / s.samples_x;
    y0 = (v & 0xFFFFu) / s.samples_y;
    y1 = ((v >> 16) + 1u) / s.samples_y;
    rgba = wl_nv2a_clear_rgba(k, &s);
    z = wl_nv2a_clear_depth(k, &s);
    z = switched_on3(SWITCH3_STENCIL_OLD) && z < 1.0f ? wl_nv2a_stencil_depth(WL_NV2A_STENCIL_WORLD, z) : z; // (the draws' layer)
    if (surface_is_screen(gx, &s) && !gx->frame_open && colour && !part && depth && z >= 1.0f && x0 == 0 && y0 == 0 &&
        x1 >= gx->cfg.width && y1 >= gx->cfg.height) {
        // the frame's first clear, of all of it: GX's own (the copy that ends a frame clears the EFB)
        frame_begin(gx, rgba);
        gx->back_phys = s.color_phys;
        gx->back_drawn = true;
        wl_gx_target_drawn();
        return;
    }
    if (!surface_prepare(gx, &s, NULL)) {
        return;
    }
    if (x1 > gx->view_w) {
        x1 = gx->view_w;
    }
    if (y1 > gx->view_h) {
        y1 = gx->view_h;
    }
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    if (part) {
        if (depth) {
            clear_rect(gx, false, true, rgba, z, x0, y0, x1, y1);
        }
        clear_channels(gx, flags, rgba, x0, y0, x1, y1);
        gx->owner_clears_only = false; // (not made again: target_retake)
        return;
    } else {
        clear_rect(gx, colour, depth, rgba, z, x0, y0, x1, y1);
        if (gx->owner != NULL && gx->owner_clears_only) {
            // (the target's clears, made again should it take the EFB again: target_retake)
            if (gx->owner_clear_count < sizeof gx->owner_clears / sizeof gx->owner_clears[0]) {
                unsigned n = gx->owner_clear_count++;

                gx->owner_clears[n].colour = colour;
                gx->owner_clears[n].depth = depth;
                gx->owner_clears[n].rgba = rgba;
                gx->owner_clears[n].z = z;
                gx->owner_clears[n].x0 = x0;
                gx->owner_clears[n].y0 = y0;
                gx->owner_clears[n].x1 = x1;
                gx->owner_clears[n].y1 = y1;
            } else {
                gx->owner_clears_only = false;
            }
        }
    }
    gx->stats.quad_clears++;
    device_state(gx);
}

// ---- frames and flips -------------------------------------------------------------------------------

static void backend_frame_done(void *user, const WlNv2aKelvin *k) {
    ((WlNv2aGx *)user)->query_synced = false;
    WlNv2aGx *gx = user;

    (void)k;
    stencil_restore(gx);
    clip_status(gx);
    gx->state_valid = false;
    if (gx->frame_open && gx->back_drawn) {
        wl_nv2a_gx_present(gx);
    }
}

static void backend_flip(void *user, const WlNv2aKelvin *k, uint32_t phys) {
    ((WlNv2aGx *)user)->query_synced = false;
    WlNv2aGx *gx = user;

    (void)k;
    stencil_restore(gx);
    // (a surface shown: textures at its address are looked at again)
    gx->state_valid = false;
    if (!is_display(gx, phys)) {
        gx->displays[gx->display_next] = phys;
        gx->display_next = (gx->display_next + 1u) % 4u;
    }
    if (gx->frame_open && gx->back_drawn && gx->back_phys == phys) {
        wl_nv2a_gx_present(gx);
    }
}

// ---- what a capture carries of the backend (nv2a.h's state_save, state_load) ---------------------------

// What the backend learnt from the frames before a capture began that changes how it draws the capture's
// frames: the projection fits kept for the transforms (projection_fit), the camera's slope, the last fit,
// and the stencil's rule (the bits the draws marked). A replay made its fits afresh: a console press_14 (a
// cutscene's ship) had its first pass fitted with the camera's slope from 114 vertices, its later passes
// (z equal) with a fit made again 2e-5 deeper, and their pixels failed z: the ship stayed white where the
// console, its fit kept from frames before, drew it dark and textured. The frames are kept as ages from
// the backend's frame, so a replay's frame count need not be the console's. Little-endian words.
enum { STATE_MAGIC = 0x54534758u, STATE_VERSION = 1u };

typedef struct StateWalk {
    uint8_t *data; // writing: NULL counts the bytes alone
    uint32_t size, at;
    bool reading, failed;
} StateWalk;

static void state_word(StateWalk *w, uint32_t *value) {
    if (w->failed) {
        return;
    }
    if (w->data != NULL && w->at + 4u > w->size) {
        w->failed = true;
        return;
    }
    if (w->reading) {
        *value = wl_rd_le32(w->data + w->at);
    } else if (w->data != NULL) {
        wl_wr_le32(w->data + w->at, *value);
    }
    w->at += 4u;
}

static void state_float(StateWalk *w, float *value) {
    uint32_t bits;

    memcpy(&bits, value, 4);
    state_word(w, &bits);
    memcpy(value, &bits, 4);
}

static void state_bool(StateWalk *w, bool *value) {
    uint32_t word = *value ? 1u : 0u;

    state_word(w, &word);
    *value = word != 0;
}

// a frame as its age from the backend's frame (written) or back from it (read)
static void state_frame(StateWalk *w, const WlNv2aGx *gx, uint32_t *frame) {
    uint32_t age = gx->frame - *frame;

    state_word(w, &age);
    *frame = gx->frame - age;
}

// the walk, one order for both directions; false when the words are not this build's
static bool state_walk(WlNv2aGx *gx, StateWalk *w) {
    uint32_t head[5] = {STATE_MAGIC, STATE_VERSION, FIT_SETS, FIT_WAYS, CANONICAL_POINTS};
    const uint32_t want[5] = {STATE_MAGIC, STATE_VERSION, FIT_SETS, FIT_WAYS, CANONICAL_POINTS};
    unsigned i, j, c;

    for (i = 0; i < 5u; i++) {
        state_word(w, &head[i]);
        if (head[i] != want[i]) {
            return false;
        }
    }
    state_float(w, &gx->fit_a);
    state_float(w, &gx->fit_b);
    state_word(w, &gx->signature_use);
    state_word(w, &gx->signature_made);
    state_float(w, &gx->slope.b);
    state_float(w, &gx->slope.depth_max);
    state_frame(w, gx, &gx->slope.frame);
    state_word(w, &gx->slope.target);
    state_bool(w, &gx->slope.known);
    for (i = 0; i < FIT_SETS; i++) {
        for (j = 0; j < FIT_WAYS; j++) {
            struct FitSignature *f = &gx->signatures[i][j];

            for (c = 0; c < CANONICAL_POINTS * 4u; c++) {
                state_word(w, &f->clip[c / 4u][c % 4u]);
            }
            state_float(w, &f->a);
            state_float(w, &f->b);
            state_word(w, &f->used);
            state_bool(w, &f->narrow);
            state_word(w, &f->made);
            state_frame(w, gx, &f->held_frame);
            state_word(w, &f->held_target);
            state_float(w, &f->held_depth_max);
            for (c = 0; c < 8u; c++) {
                state_float(w, &f->held_viewport[c / 4u][c % 4u]);
            }
            state_bool(w, &f->held);
        }
    }
    // (the rule's switches, fixed, second_off and lift_off, are set again at each draw)
    state_word(w, &gx->stencil_rule.bit);
    state_word(w, &gx->stencil_rule.second);
    state_bool(w, &gx->stencil_rule.second_marked);
    state_word(w, &gx->stencil_rule.clear);
    state_word(w, &gx->stencil_rule.unknown);
    return !w->failed;
}

static uint32_t backend_state_save(void *user, void *out, uint32_t bytes) {
    WlNv2aGx *gx = user;
    StateWalk w = {out, bytes, 0, false, false};

    return state_walk(gx, &w) ? w.at : 0u;
}

static bool backend_state_load(void *user, const void *data, uint32_t bytes) {
    WlNv2aGx *gx = user;
    StateWalk w = {(uint8_t *)(uintptr_t)data, bytes, 0, true, false};

    // (the bytes this build's walk takes, or nothing changed: the header is read before any field)
    if (data == NULL || bytes != backend_state_save(gx, NULL, 0)) {
        return false;
    }
    gx->fit_memo.valid = false;
    return state_walk(gx, &w);
}

void wl_nv2a_gx_backend(WlNv2aGx *gx, WlNv2aBackend *out) {
    memset(out, 0, sizeof *out);
    out->user = gx;
    out->clear = backend_clear;
    out->draw = backend_draw;
    out->frame_done = backend_frame_done;
    out->flip = backend_flip;
    out->state_save = backend_state_save;
    out->state_load = backend_state_load;
}
