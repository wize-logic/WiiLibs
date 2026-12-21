// SPDX-License-Identifier: MIT
// xbox/d3d8/device: what the device on GX offers beyond d3d8.h (its tests, the conformance programs, logs).
//
// How it draws:
//  - fixed-function XYZ vertices on GX's transform unit (the world, view and projection as its position
//    matrix and projection, the viewport and depth range folded in); a projection GX cannot hold (a depth
//    that is not a function of w alone) through the processor instead;
//  - pre-transformed (XYZRHW) vertices and vertex programs (xbox/gpu/vsh.h, constants c[-96..95]) through the
//    processor: pixels, a depth and w, drawn by GX with the perspective that gives the same depth (a + b / w
//    fitted over the draw) so that colours and texture coordinates are interpolated for the perspective; a draw
//    no such fit holds orthographic, its depth exact at the vertices;
//  - the texture stages as a TEV program (combine.c), a pixel shader's combiners through xbox/gpu/psh.h;
//  - textures converted by xbox/gpu/xbox_tex.h and kept, keyed by their header's address and checked against
//    their bytes once a frame.
#ifndef WL_XBOX_D3D8_DEVICE_DEVICE_H
#define WL_XBOX_D3D8_DEVICE_DEVICE_H

#include <stdbool.h>
#include <stdint.h>

#include "xbox/d3d8/d3d8.h"

#ifdef __cplusplus
extern "C" {
#endif

// Each present keeps its picture for wl_d3d8_read_frame (on by default on the host, where it is peeked out of
// wl/gxsoft's EFB; off on the Wii, where it costs an EFB copy a frame: the first wl_d3d8_read_frame turns it on
// and returns WL_ERR_STATE until a present has kept one).
void wl_d3d8_keep_frames(WlD3d8Device *dev, bool on);

// skinkeys: where a skinned program's draw went (WlD3d8DrawStats.skw_*). GX: nothing of the program run at any vertex.
// The position the processor's (skin_plan refused): KEYS more keys than the key table, PROBE a key's probes not the
// standard form, SLOTS more than ten matrices (d3d8skintexold), SMALL too few vertices / immediate / no v0, OFF a
// switch or no memory. The position GX's, the program run for the rest: LIT_* colour 0 not GX's lighting (the shape's
// none; a normal not of unit length; a matrix not a rotation, its nodes' blend far apart; a colour; the rest), FOG
// colour 1 and the reflection not tried (fog, a bumped reflection, no such shape), NEAR the eye too near, ACOLOR a
// colour 1 GX's bytes do not hold, ASPLIT the reflection of a draw in pieces, REST anything else run.
enum {
    WL_D3D8_SKW_GX, WL_D3D8_SKW_KEYS, WL_D3D8_SKW_PROBE, WL_D3D8_SKW_SLOTS, WL_D3D8_SKW_SMALL, WL_D3D8_SKW_OFF,
    WL_D3D8_SKW_LIT_NONE, WL_D3D8_SKW_LIT_NORMAL, WL_D3D8_SKW_LIT_MATRIX, WL_D3D8_SKW_LIT_COLOR, WL_D3D8_SKW_LIT_OTHER,
    WL_D3D8_SKW_FOG, WL_D3D8_SKW_NEAR, WL_D3D8_SKW_ACOLOR, WL_D3D8_SKW_ASPLIT, WL_D3D8_SKW_REST, WL_D3D8_SKW_COUNT
};

// How the draws since the device was made went (for logs and tests).
typedef struct WlD3d8DrawStats {
    uint32_t xf_draws;         // fixed function on GX's transform unit
    uint32_t cpu_draws;        // vertices made by the processor (pre-transformed, programs, a projection GX cannot hold)
    uint32_t perspective;      // ... drawn with a fitted perspective
    uint32_t orthographic;     // ... drawn orthographic (screen space, or no fit held)
    uint32_t culled;           // primitives dropped (behind the eye with no perspective)
    uint32_t textures_made;    // textures converted for GX
    uint32_t textures_checked; // textures checked against their bytes
    uint32_t textures_checked_kb; // ... the KB they hashed
    uint32_t textures_evicted; // textures given back for room (the heap full)
    uint32_t textures_remade;  // textures made again (their bytes changed), each into new memory
    uint32_t textures_watched; // uses answered by the write watch (WlD3d8Memory.written) without reading the bytes
    uint32_t textures_remade_in_frame; // ... of the remade, found changed after their frame's first use
    uint32_t ps_draws;         // draws with a pixel shader
    uint32_t ps_approximate;   // ... whose program psh.h approximated
    uint32_t ps_unbiased;      // ... whose signed sums were made unsigned first (xbox/gpu/psh_bias.h)
    uint32_t ps_dependent;     // ... whose bumped reflection's lookups were made per vertex (combine.c)
    // the vertices' fetch and GX's vertices (vertex.c d3d8_fetch_draw, draw.c emit_words)
    uint32_t fetch_ranged;     // draws whose vertices were fetched at once (each element a range, a loop of its type)
    uint32_t fetch_each;       // draws fetched vertex by vertex (immediate mode, a range not memory, the switch
                               // d3d8fetchold)
    uint32_t emit_words;       // draws whose GX vertices were made once each as words and sent by reference
    uint32_t emit_structs;     // draws sent as WlGxDirectVertex structures (a lit layout, the switch)
    uint32_t emit_vertices;    // GX vertices made as words (each once a draw)
    // the draws' TEV programs (combine.c): found kept from an earlier draw of the same state, made and kept, made
    // and not kept (the switch d3d8stateold, a pixel shader psh.h could not make, or more to replay than an entry holds)
    uint32_t state_found, state_made, state_unkept;
    uint32_t state_repeated; // ... of those found, the draw before's (no state set to another value since)
    // ... the pixel shaders' translations for the programs made: the ways tried (xbox/gpu/psh.h
    // wl_xbox_psh_translate_tries: one pass over the combiners each)
    uint32_t state_ps_tries;
    // vertex programs (program.c)
    uint32_t vsh_programs;     // programs compiled
    uint32_t vsh_native;       // ... found compiled ahead of time (the title's wl_xb_title_vsh_natives)
    uint32_t vsh_draws;        // draws with a program
    uint32_t vsh_native_draws; // ... run by its compiled-ahead functions (else interpreted)
    uint32_t vsh_xf_draws;     // ... whose position GX's transform unit made (from v0 and the probes' matrix)
    uint32_t vsh_probes;       // ... whose probes were run (the program or the constants its position reads changed)
    uint32_t vsh_vertices;     // vertices run
    uint32_t vsh_once_draws;   // draws whose colours or fog (the same at every vertex) were made once
    // ... draws whose position stayed the processor's: the program's shape (not affine in v0, skinned), the draw
    // (few vertices, immediate, v0 of four components, the stencil's depths), the probes (no standard screen-space
    // conversion, a depth that is not a function of w, w not positive)
    uint32_t vsh_cpu_shape, vsh_cpu_draw, vsh_cpu_probe;
    // immediate mode's draws gathered (batch.c)
    uint32_t batch_merged;     // the title's draws drawn as part of a merged draw (two or more as one GX draw)
    uint32_t batch_draws;      // merged draws
    uint32_t batch_split;      // ... drawn one at a time after all (a draw's own perspective or a volume's slice)
    // a draw's 16-bit indices (draw.c): read once from the guest's buffer into the references GX's primitives take
    uint32_t index_draws;      // draws whose 16-bit indices were read straight into their references
    uint32_t index_based;      // ... of those, whose smallest index was not 0 (the references made from the vertices'
                               // first in a second pass)
    // program.c's GX vertices: draws whose vertices' words it made from the program's outputs in one pass; of them
    // those with coordinates GX's texgen made from an input register, their coordinates so made and those of them
    // sent (one a register: the others read its input); the texgen probes run (the program or its constants changed)
    uint32_t vsh2_words, vsh2_tg_draws, vsh2_tg_stages, vsh2_tg_sent, vsh2_tg_probes;
    // ... the coordinates made at each vertex (thousands of vertices times coordinates): by the processor, of them a
    // sphere map's (a cube map's direction, a bumped reflection's), and by GX's texgen
    uint32_t vsh2_cpu_kcoords, vsh2_sphere_kcoords, vsh2_tg_kcoords;
    uint32_t vsh2_sphere_xf; // draws whose sphere maps GX made from the direction (of unit length) the processor sent
    // vertex buffers as GX's arrays (vbcache.c): draws that asked (nothing of their vertices the processor's), of them
    // drawn from arrays by index and their vertices; entries first seen, arrays made (and their KB), found changed
    // (the write watch or a Lock), arrays given up (changed or for room), of them for room, not made for want of room
    uint32_t vbc_asked, vbc_draws, vbc_vertices, vbc_seen, vbc_made, vbc_made_kb, vbc_changed, vbc_dropped;
    uint32_t vbc_evicted, vbc_nomem;
    uint32_t vbc_region_given; // ... their whole region given back to the arena for a texture (taken again later)
    uint32_t vbc_refs; // ... the references of the draws drawn from arrays (each a 16-bit index in the FIFO)
    // program.c's matrix palette: skinned programs' draws whose position GX's transform unit made (each vertex through
    // one of up to ten position matrices, made from the probes of each distinct value of the registers its position
    // reads besides v0), their vertices, the keys probed and the matrices loaded; the skinned draws left to the
    // processor by more keys than kept, more matrices than GX has, probes not of the standard form or the draw (few
    // vertices, immediate, v0 of four components, the stencil's depths), and their vertices
    // (skin_ortho: of the draws, those of an orthographic projection: a shadow's into its texture)
    uint32_t skin_draws, skin_vertices, skin_keys, skin_slots, skin_ortho;
    uint32_t skin_cpu_keys, skin_cpu_slots, skin_cpu_probe, skin_cpu_draw, skin_cpu_vertices;
    // combine2 (combine.c, texture.c): the textures' binds not sent (the GX map held the object as bound), and the
    // kept programs not applied again (GX's TEV held it as the last apply left it)
    uint32_t binds_held, applies_held;
    // drawself (draw.c): the processor's orthographic draws sent with their primitives as they are (no vertex behind
    // the eye: no list made, nothing looked at to cull), and those whose every w was the same (seen with no division)
    uint32_t self_ortho_kept, self_ortho_flat;
    // vsh3: draws with a coordinate GX's texgen makes from the position as sent (program.c tg_position)
    uint32_t vsh3_tg_position_draws;
    // skintex: skinned draws of more matrices than GX's ten on its palette all the same, sent in pieces of ten matrices
    // at most (draw.c emit_split): the draws, their vertices and the pieces; and the matrix palette's draws whose sphere
    // maps GX made (the processor's direction sent)
    uint32_t skin_split_draws, skin_split_vertices, skin_split_pieces, skin_sphere_xf;
    // psh3 (texture.c): the texture lookups that looked through the whole cache (the key in neither hint)
    uint32_t tex_scans;
    // skinlight (program_light.c): draws whose colour 0 GX's lighting made (of them on the matrix palette), their
    // vertices; the draws of a lit shape left to the processor by a normal not of unit length (a vertex's, or a
    // palette matrix's), a colour or factor GX's bytes do not hold, or the rest (the maximum's 0 not 0, too many
    // lights, an alpha not one value or input)
    uint32_t lit_draws, lit_palette, lit_vertices;
    uint32_t lit_cpu_normal, lit_cpu_matrix, lit_cpu_color, lit_cpu_other;
    // fetchcache (fetchcache.c): draws with conversions to keep and their vertices, of them those whose kept conversions
    // were copied from the cache; entries first seen, made (and their KB), found changed (the write watch or a Lock),
    // given up for room, not made for want of room
    uint32_t fc_asked, fc_asked_vertices, fc_draws, fc_vertices, fc_seen, fc_made, fc_made_kb, fc_changed, fc_evicted;
    uint32_t fc_nomem;
    // plan (program.c): a rigid program's probes kept by the constants' generation (no constant moved since) or by
    // the constants its position reads compared (made: vsh_probes); a skinned program's keys whose rows were kept or
    // probed, and its draws whose every key was kept
    uint32_t plan_probes_same, plan_probes_compared, plan_keys_kept, plan_keys_made, plan_skin_kept;
    // texmem (texture.c): texture lookups that found another header's copy of the same bytes, format and size
    uint32_t textures_shared;
    // approxenv (program.c, vbcache.c): draws from the arrays with words made once from their vertices (D3d8Derived),
    // their vertices, of them lit by GX from the arrays' normal; arrays not kept for a normal not of unit length
    uint32_t env_draws, env_vertices, env_lit, env_refused;
    // approxskin (program_light.c): lit palette draws whose colour 1 GX lit, whose reflection coordinate GX made from
    // the normal, their vertices, those of them the program was not run for; the draws of the shape left to the
    // processor by the eye too near (the nodes too far apart in its view), a colour GX's bytes do not hold, a split
    // draw or too many matrices for the texture matrices, or the rest
    uint32_t approx_d1_draws, approx_tex_draws, approx_vertices, approx_norun_draws;
    uint32_t approx_cpu_near, approx_cpu_color, approx_cpu_slots, approx_cpu_other;
    // spheremap (program.c, texture_cube.c): draws whose reflection GX's texgen made from the normal in the camera's
    // sphere map, their vertices; camera maps made; a map asked for with the frame's remakes spent, its other picture
    // still GX's, no room for it; draws of the shape left to the processor (no map, the probes' check failed)
    uint32_t sm_draws, sm_vertices, sm_made, sm_spent, sm_busy, sm_no_room, sm_cpu_map, sm_cpu_check;
    // particles (keyed.c): draws of a program keyed by one register made from each key's affine forms, their
    // vertices, keys and probe vertices; those left to the processor for too few vertices, too many keys (or no
    // memory), or a check (not the standard screen-space conversion, not a perspective's depth)
    uint32_t keyed_draws, keyed_vertices, keyed_keys, keyed_probes;
    uint32_t keyed_cpu_few, keyed_cpu_many, keyed_cpu_check;
    // skinkeys (program.c): every draw of a skinned program by where its vertices' work went (WL_D3D8_SKW_*: on GX
    // whole, or the program run at each vertex and why), draws and vertices; the draws of more keys than the key
    // table holds blended by the processor from each node pair's rows (skin_blend_plan), their pairs and probe
    // vertices; those left to the processor for more pairs than the table, or a check (not affine in the weights, not
    // the standard tail, an orthographic projection); of the blended lit ones, those whose normals GX made of unit
    // length (lit by GX as an approximation: approx_n), and those refused for it
    uint32_t skw_draws[WL_D3D8_SKW_COUNT], skw_vertices[WL_D3D8_SKW_COUNT];
    uint32_t skw_wide_draws, skw_wide_pairs, skw_wide_probes, skw_wide_cpu_pairs, skw_wide_cpu_check;
    uint32_t skw_lit_approx, skw_lit_refused;
    // ... the lit palette draws whose colour 1 or reflection approxskin left the processor made from each vertex's
    // world position and normal (program_light.c d3d8_skin_eval), the program not run for them, and their vertices
    uint32_t skw_eval_draws, skw_eval_vertices;
    // skinrest (program_light.c, program.c): lit palette draws with point lights (GX's eye space) and their lights,
    // those whose colour 0's alpha the processor made from the world position (the slice), those refused for a point
    // light (not in GX's eye space: a split draw, an orthographic projection, a skewed camera; a cone; more lights than
    // GX's five), and the skinned draws whose depth was taken from the camera's constants
    uint32_t skr_point_draws, skr_point_lights, skr_slice_draws, skr_cpu_eye, skr_cpu_spot, skr_cpu_many;
    uint32_t skr_zconst_draws;
    // litplan: blended draws whose words were made in one pass (blend_words_one; vertices)
    uint32_t lp_one_draws, lp_one_vertices;
    uint32_t lp_slice_draws; // (skinrest's alpha slices run compiled: program_light.c slice_compile)
    // vbmem: the arena's free memory lent to the vertex arrays (vbcache.c) and the kept inputs
    // (fetchcache.c) while the textures leave it: KB lent now, pieces lent and given back (a texture's ask); asks not
    // looked at in a frame that had found no room for as much (each a no room too); each one's KB in use now and at most;
    // buffers first seen with every entry drawn this frame or the one before (not kept: no entry given up for them)
    uint32_t vbc_lent_kb, vbc_lends, vbc_lent_back, vbc_full_skips, vbc_used_kb, vbc_peak_kb, vbc_slots_full;
    uint32_t fc_lent_kb, fc_lends, fc_lent_back, fc_full_skips, fc_used_kb, fc_peak_kb, fc_slots_full;
    // rigidskin (program.c rigid_snap): skinned draws whose vertices were each made their larger weight's
    // node's, their vertices, of those the vertices whose weights were between (moved), and the draws left exact (a
    // weight out of [0, 1])
    uint32_t rs_draws, rs_vertices, rs_moved, rs_refused;
    // skinarrays (vbcache.c): skinned draws that asked for their buffer's arrays, first seen, arrays made
    // (and their KB), draws drawn from them (their vertices, the references sent, the stand-in vertices fetched for
    // their plans), refused when made (a word made at each vertex, a split palette), drawn as before after all (the
    // stand-ins' words not the arrays'), matrix bytes made again (the keys' index words moved), no room
    uint32_t ska_asked, ska_seen, ska_made, ska_made_kb, ska_draws, ska_vertices, ska_refs, ska_standins;
    uint32_t ska_refused, ska_missed, ska_rebuilt, ska_nomem;
    // planmemo2 (program.c): draws whose plan took its per-vertex work kept by its source (and their
    // vertices), entries whose work was kept, and those found changed (the write watch)
    uint32_t pm_kept_draws, pm_kept_vertices, pm_made, pm_changed;
    // dlist (dlist.c): array draws whose indices were found unchanged (not read), entries made for draws'
    // indices, of those found written since (their lists given up), display lists made (and their KB), calls (their
    // vertices, and the list bytes GX read, in KB), lists made again in another's place (another pass, other words),
    // makes refused (made again too often, no room) and recordings that failed (the draw sent as before)
    uint32_t dl_known, dl_entries, dl_written, dl_made, dl_made_kb, dl_calls, dl_call_vertices, dl_call_kb;
    uint32_t dl_remade, dl_refused, dl_nomem, dl_failed;
    // (dlist) indices the write watch saw stored into (their pages) or a Lock named whose bytes were the same: kept
    uint32_t dl_same;
    // (slice) alpha slices run over their values (program_light.c sl2_chunk), and the operations of those draws' chunks
    uint32_t sl2_draws, sl2_ops;
    // (evictroom) of textures_evicted, those given back for the piece an ask found no room for (texture.c)
    uint32_t textures_evicted_room;
    // vbroom (vbcache.c): register columns taken from another entry's (the same words), made, found with
    // other words than the draw's fetch (made anew), and the columns' KB now; arrays given up for arrays of more value
    uint32_t vbr_col_shared, vbr_col_made, vbr_col_newer, vbr_col_kb, vbr_value_drops;
    // sphere2 (program.c): draws whose coordinates read constants asked for from the arrays (their key seen
    // at an earlier frame), refused for a key not yet seen so, and those drawn from the arrays and their vertices
    uint32_t s2_asked, s2_unseen, s2_draws, s2_vertices;
    // texbind (texture.c): colour-indexed textures' binds, and of those the ones held (map and TLUT slot
    // holding them already: nothing sent)
    uint32_t tb_c8_binds, tb_c8_held;
    // skin4 (skin_memo.c): skinned draws whose colour 1 and reflections were copied from an earlier frame's
    // (the same keys, constants and vertices), their vertices, draws kept for that, and those found moved to the ring's head
    uint32_t skin4_hit_draws, skin4_hit_vertices, skin4_kept_draws, skin4_moved_draws;
} WlD3d8DrawStats;
void wl_d3d8_draw_stats(const WlD3d8Device *dev, WlD3d8DrawStats *out);
// Whether each draw's TEV program is kept by the state it was made from, found again for a draw of the same state,
// and sent to GX as the changes from what GX holds (on, the default), or made and sent whole at every draw (off: the
// way before; the title switch "d3d8stateold", WL_XB_D3D8STATEOLD=1 on the host: wl_d3d8_state_old)
void wl_d3d8_set_state_cache(WlD3d8Device *dev, bool on);
// At boot, before the title makes its device: the devices made after it start with the state cache off (the guest's
// wl_d3d8_guest_state_old)
void wl_d3d8_state_old(void);
// At boot, before the title makes its device: a pixel shader that folds its constants (psh_cache.h
// wl_xbox_psh_cache_set_fold_way), made for other constants, translated every way again, as before (the title switch
// "d3d8state2old", WL_XB_D3D8STATE2OLD=1 on the host: the guest's wl_d3d8_guest_state2_old)
void wl_d3d8_state2_old(void);
// At boot, before the title makes its device: every texture's bind and every kept program's apply sent at each draw,
// as before, where the default sends neither when GX holds it already from the same device's last (gx_shadow.h's
// generations; the title switch "d3d8combine2old", WL_XB_D3D8COMBINE2OLD=1 on the host: the guest's
// wl_d3d8_guest_combine2_old)
void wl_d3d8_combine2_old(void);
// At boot, before the title makes its device: a stage's texture found by one hint or the whole cache, a render target's
// by each target's record, and a generic pixel shader's audit translated every way, as before (the title switch
// "d3d8psh3old", WL_XB_D3D8PSH3OLD=1 on the host: the guest's wl_d3d8_guest_psh3_old)
void wl_d3d8_psh3_old(void);

// The device's memory (memory.c): the arena WlD3d8Config.arena gave it (all 0 without one: the heap's).
typedef struct WlD3d8MemoryStats {
    uint32_t arena_bytes;      // the arena's usable bytes
    uint32_t used, peak;       // bytes given out now, and at most
    uint32_t largest_free;     // the largest piece free
    uint32_t pieces;           // pieces given out (textures' copies, targets, the park, scratch)
    uint32_t evicted;          // textures given back for room (WlD3d8DrawStats.textures_evicted)
    uint32_t evicted_live;     // ... of those, ones the frame had drawn (the arena too small for a frame's)
    uint32_t failed;           // asks that found no room with every texture it could give back gone
    // Pieces GX may still read (a texture's copy made again or given back, a target's picture) are kept until GX is
    // past the draws sent before them (a draw-sync token: wl_gx_fence), then given back (GX.pdf 13.6 p145)
    uint32_t retired_now, retired_bytes; // kept now, and their bytes
    uint32_t retired, retired_peak, retired_peak_bytes; // kept in all, at most at once (pieces, bytes)
    uint32_t retire_waits;     // waits for GX an ask for room made (none was free, some were kept)
    uint32_t retire_kept;      // pieces kept for good: GX's wait for them failed (a hang) with no room to keep them
    // A texture's copy made again is not given an address one of the copies made again had in the last frames
    // (d3d8_mem_old_copy): pieces passed over for another, and asks that found no other free (the old address taken)
    uint32_t readdressed, readdress_kept;
} WlD3d8MemoryStats;
void wl_d3d8_memory_stats(const WlD3d8Device *dev, WlD3d8MemoryStats *out);
// Whether the memory GX may still read is retired until GX is past it (on, the default) or GX is waited for before
// it is given back (off: the way before; the title switch "d3d8retireold", WL_XB_D3D8RETIREOLD=1 on the host)
void wl_d3d8_set_retire(WlD3d8Device *dev, bool on);
// Whether a texture's copy made again (its bytes changed: Halo's font cache) is kept from the addresses its earlier
// copies had for a while (on, the default) or may be given one at once (off: the way before; the title switch
// "d3d8sameaddr", WL_XB_D3D8SAMEADDR=1 on the host). An emulator's texture cache that knows a texture by its address
// and a sample of its texels (Dolphin's by default: 128 eight-byte words) took a copy back at an earlier copy's address
// for that copy when the glyphs written between them missed the samples ("Re ei e" for "Reveille")
void wl_d3d8_set_new_address(WlD3d8Device *dev, bool on);
// Whether every device's draws fetch each vertex element by element and send each GX vertex from a cleared structure
// (on: the way before; the title switch "d3d8fetchold", WL_XB_D3D8FETCHOLD=1 on the host) or (off, the default) fetch
// a draw's vertices at once, each element's bytes checked as one range and converted by a loop of its type (spread
// indices each distinct one once), and send GX's vertices as words made once a vertex (WlD3d8DrawStats.fetch_ranged, emit_words). The pictures are the same.
void wl_d3d8_set_fetch_old(bool on);
// Vertex programs the way before (old true): every one interpreted, every output made, the position the processor's.
// The default (false): a program the title compiled ahead of time runs its compiled code (wl_xb_title_vsh_natives),
// only the outputs the draw reads are made, and a position affine in v0 is made by GX's transform unit. Before the
// title makes its shaders (the title switch "d3d8vshold", WL_XB_D3D8VSHOLD=1 on the host).
void wl_d3d8_set_vsh_old(WlD3d8Device *dev, bool old);
// Whether every device's immediate-mode draws (Begin, SetVertexData*, End) are each drawn at their End, every
// register's current value kept with each vertex (on: the way before; the title switch "d3d8batchold",
// WL_XB_D3D8BATCHOLD=1 on the host) or (off, the default) gathered with only the registers their state reads,
// consecutive ones drawn through the processor with no change of state between them drawn as one GX draw
// (WlD3d8DrawStats.batch_*). The pictures are the same.
void wl_d3d8_set_batch_old(bool on);
// Whether every device's draws take their 16-bit indices and their vertices' elements the way before (on: the title
// switch "d3d8drawold", WL_XB_D3D8DRAWOLD=1 on the host: the indices read into 32-bit ones, scanned, made references
// and copied into the primitives; integers made floats through a double) or (off, the default) the indices read once
// straight into the primitives' references with their range, the integers made floats through their bits
// (WlD3d8DrawStats.index_*). The pictures are the same.
void wl_d3d8_set_draw_old(bool on);
// The immediate-mode draws gathered so far drawn: the guest's bridge calls it before a function that may write memory
// they read or read what they draw into (a Lock, a fence, IsBusy, a Register); the device's own functions call it
// before anything that changes what they draw with.
void wl_d3d8_batch_flush(WlD3d8Device *dev);
// The default (false): a program's draw has its GX vertices' words made from the program's outputs in one pass
// (program.c), and the texture coordinates the program makes affinely from one input register of one or two
// components made by GX's texgen from that register (sent once for all the stages it makes). true (the title switch
// "d3d8vsh2old", WL_XB_D3D8VSH2OLD=1 on the host): the way before, every coordinate the processor's through
// dev->verts. The texgen's pictures are within a rounding of the processor's.
void wl_d3d8_set_vsh2_old(WlD3d8Device *dev, bool old);
// Vertex buffers converted once into GX's arrays and drawn by index (vbcache.c), at most `kb` KB of the device's
// memory (1024 KB by default, at most the vertex arena); 0: off, the way before (the title switch "d3d8vbcacheold",
// WL_XB_D3D8VBCACHEOLD=1 on the host; the budget "d3d8vbcachekb" holding a number, WL_XB_D3D8VBCACHEKB=N)
void wl_d3d8_set_vbcache(WlD3d8Device *dev, uint32_t kb);
// The default (false): a skinned program's position (a node's rows by an index register, times a weight) made by GX's
// transform unit through its matrix palette, a position matrix for each distinct node and weight of the draw's vertices
// (at most ten; program.c), each vertex sent with its matrix's index. true (the title switch "d3d8skinold",
// WL_XB_D3D8SKINOLD=1 on the host): the way before, the position the processor's. Within GX's rounding of the
// processor's pictures.
void wl_d3d8_set_skin_old(WlD3d8Device *dev, bool old);
// At boot, before the title makes its device: whether the devices made after it end each frame with a wait for GX to
// finish it (true: the way before; the title switch "d3d8overlapold", WL_XB_D3D8OVERLAPOLD=1 on the host) or (false,
// the default) go on with the next frame while GX draws this one, waiting only for the frame before it
// (wl_gx_set_frame_overlap, as xbox/gpu's translation does: GX.pdf 13.7.2 p148). Memory GX reads by address is never
// given back before GX is past the draws that read it, whichever frame they were in: a texture's copies and a target's
// picture are retired behind a draw-sync token (memory.c), the vertex buffers' arrays until GX has finished the frame
// that last drew from them (vbcache.c); read-backs and screenshots wait for all of GX. The host's GX is done at each
// command: its pictures and its game are the same either way. Set at each present.
void wl_d3d8_set_overlap_old(bool old);

// Where the device waits, a diagnostic: each site's waits and their time (wl_platform_time_us around the wait alone:
// a fence already passed is not timed nor counted). The device logs them every 300 presents (a warning: each site's
// waits since the line before, their time in ms and the longest yet).
typedef enum {
    WL_D3D8_WAIT_END_FRAME, // wl_gx_end_frame at a present: GX's frame (no overlap) or the one before it, a free XFB
    WL_D3D8_WAIT_RETIRE,    // memory.c: the retired pieces' ring full, its oldest waited for
    WL_D3D8_WAIT_ROOM,      // memory.c: an ask with no room: GX waited for, everything retired given back
    WL_D3D8_WAIT_TEXTURE,   // texture.c: a copy given back or made again the way before the retire; textures cleared
    WL_D3D8_WAIT_TARGET,    // target.c: a target made again or forgotten the way before the retire
    WL_D3D8_WAIT_READ_BACK, // target.c: a target's picture read back into the guest's memory
    WL_D3D8_WAIT_VBCACHE,   // vbcache.c: the ring of arrays given up full; the vertex arena written again
    WL_D3D8_WAIT_SHOT,      // device.c: a screenshot read (wl_d3d8_read_frame); the device destroyed
    WL_D3D8_WAIT_VBLANK,    // the guest's BlockUntilVerticalBlank (wl_d3d8_wait_note)
    WL_D3D8_WAIT_SITES
} WlD3d8WaitSite;
typedef struct WlD3d8WaitStats {
    uint32_t count[WL_D3D8_WAIT_SITES];
    uint64_t us[WL_D3D8_WAIT_SITES];
    uint32_t max_us[WL_D3D8_WAIT_SITES]; // the longest one
} WlD3d8WaitStats;
void wl_d3d8_wait_stats(const WlD3d8Device *dev, WlD3d8WaitStats *out);
// A wait at `site` that began at `t0_us` (wl_platform_time_us) and ends now, counted (the guest's own waits)
void wl_d3d8_wait_note(WlD3d8Device *dev, WlD3d8WaitSite site, uint64_t t0_us);
// The site's name in the log (a short word)
const char *wl_d3d8_wait_name(WlD3d8WaitSite site);
// The default (false): the processor's orthographic draws with no vertex behind the eye send their strips and fans as
// they are (not made lists, nothing looked at to cull), every w the same is seen without a division at each vertex
// (WlD3d8DrawStats.self_*), and a depth bias of 0 is not taken from each vertex. true (every device's; the title
// switch "d3d8drawselfold", WL_XB_D3D8DRAWSELFOLD=1 on the host): the way before. The pictures are the same.
void wl_d3d8_set_drawself_old(bool on);
// The default (false): a bumped reflection's lookups (R's sphere-map direction, N's normalization colour) made in one
// pass at each vertex with reciprocal roots, no division (program.c), and the processor's sphere maps the same way.
// true (the title switch "d3d8vsh3old", WL_XB_D3D8VSH3OLD=1 on the host): the way before. Within a float's rounding.
void wl_d3d8_set_vsh3_old(WlD3d8Device *dev, bool old);
// The default (false): a skinned draw on GX's matrix palette has its sphere maps made by GX from the processor's
// direction (as a draw without the palette has), and a skinned draw of more matrices than GX's ten goes on the palette
// in pieces of ten at most (program.c, draw.c). true (every device's; the title switch "d3d8skintexold",
// WL_XB_D3D8SKINTEXOLD=1 on the host): the way before, the sphere maps' (s, t) and such draws the processor's. Within
// GX's rounding of the processor's pictures.
void wl_d3d8_set_skintex_old(bool on);
// The default (false): a vertex program's colour 0 made by GX's lighting channel where the program's colour math is
// GX's (an ambient and directional lights' clamped dot products with a normal made linearly from one input: the
// skinned programs' through the matrix palette's normal matrices; program_light.c), the normal sent in its place.
// true (the title switch "d3d8lightold", WL_XB_D3D8LIGHTOLD=1 on the host): the processor's, as before. Within GX's
// rounding (its lights' bytes and sums in 256ths).
void wl_d3d8_set_light_old(WlD3d8Device *dev, bool old);
// A vertex buffer's converted inputs (its packed normals', normalized shorts', bytes' and colours' floats) kept across
// draws (fetchcache.c), at most `kb` KB of the heap (512 KB by default) had at the first entry made: a draw of the
// same vertices, unchanged (the write watch, a Lock), copies them instead of converting again. 0: off, the way before
// (the title switch "d3d8fetchcacheold", WL_XB_D3D8FETCHCACHEOLD=1 on the host; the budget "d3d8fetchcachekb" holding
// a number, WL_XB_D3D8FETCHCACHEKB=N). The inputs are the same to the bit.
void wl_d3d8_set_fetchcache(WlD3d8Device *dev, uint32_t kb);
// The default (false): a vertex program's position plan kept while what it reads is the same (program.c): a rigid
// program's probes for four programs at once, found again without comparing the constants while none moved; a skinned
// program's keys' rows for three programs at once, the keys a draw shares with the draws since the constants last
// moved not probed again. true (the title switch "d3d8planold", WL_XB_D3D8PLANOLD=1 on the host): the way before, one
// program's probes compared at each draw and every key probed. GX is sent the same either way.
void wl_d3d8_set_plan_old(WlD3d8Device *dev, bool old);
// The default (false): two texture headers of the same bytes, format, size and palette share one GX copy (texture.c;
// the copy the same either way). true (every device's; the title switch "d3d8texmemold", WL_XB_D3D8TEXMEMOLD=1 on the
// host): each header's a copy of its own, as before.
void wl_d3d8_set_texmem_old(bool on);
// The default (false): a program draw from the vertex buffer's arrays (vbcache.c) may also be one whose colour 0 GX
// lights (the normal in the arrays) and whose coordinates and colours no constant reaches are made once into the arrays
// (a cube map's sphere-map coordinate of a direction the vertex alone gives); true (every device's; the title switch
// "d3d8approxenvold", WL_XB_D3D8APPROXENVOLD=1 on the host): such draws made at each draw, as before.
void wl_d3d8_set_approxenv_old(bool on);
// The default (false): a skinned draw on GX's matrix palette whose colour 0 GX lights has its colour 1 (the eye's
// highlight, (unit(eye - P) . N) k + a) lit by GX too, by a light along the eye's direction from the draw's middle,
// and its cube map's reflection coordinate made by GX's texgen from the normal sent, through a texture matrix a
// palette matrix (the reflection's sphere-map coordinate approximated from each node's eye direction:
// skin_approx.c), so that nothing of such a vertex is the processor's. Approximate (judged on the console's
// pictures). true (every device's; the title switch "d3d8approxskinold", WL_XB_D3D8APPROXSKINOLD=1 on
// the host): the processor's exact colour 1 and coordinate, as before.
void wl_d3d8_set_approxskin_old(bool on);
// The default (false): a reflection of the eye about a normal whose cube map stage 3 (a bumped reflection's, Halo's
// environment specular) or another stage reads (a program's c.w (E . N) N - E) is made by GX's texgen from the normal
// in the vertex buffer's arrays, through the camera's frame, into the cube map's sphere map made again in that frame
// (texture_cube.c: when the camera turns more than a few degrees, two a frame at most), the eye's direction taken as the
// camera's (the infinite viewer's): nothing of such a vertex the processor's. Approximate (judged on the console's
// pictures). true (every device's; the title switch "d3d8spheremapold", WL_XB_D3D8SPHEREMAPOLD=1 on the
// host): the processor's exact reflection at each vertex, as before.
void wl_d3d8_set_spheremap_old(bool on);
// The default (false): a draw of a program keyed by one streamed register (a particle's or a detail object's billboard:
// a table of constants read by a0 from the vertex's corner, frame and type, the vertex's place and colour otherwise
// affine) made from each key's affine forms, found by probes of the program once a key a draw, and its position by
// GX's transform unit from the clip-space x, y and w (keyed.c); within a rounding of the program's. true (every
// device's; the title switch "d3d8particlesold", WL_XB_D3D8PARTICLESOLD=1 on the host): the program run for every
// vertex, as before.
void wl_d3d8_set_particles_old(bool on);

// skinkeys: a skinned draw of more keys (a node pair and its weights) than the matrix palette's key table
// holds, its position affine in the weights, is blended by the processor from each node pair's rows (probes at the
// weights 0 and 1), GX's palette one matrix; a lit one's normal blended so too (program.c skin_blend_plan,
// program_light.c). Within a rounding of the program's. true (every device's; the title switch "d3d8skinkeysold",
// WL_XB_D3D8SKINKEYSOLD=1 on the host): such a draw the processor's, as before.
void wl_d3d8_set_skinkeys_old(bool on);
// skinrest: a skinned program's colour 0 of point lights (Halo's 9d2757d2, 8f831b43: max(1 - k d^2, 0)
// times the clamped diffuse term) lit by GX's point lights in GX's eye space, the distance attenuation 1 / (k0 + k1 d +
// k2 d^2) the nearest to Halo's (an approximation: within 0.17 of the light's colour), a light of colour 0 left out;
// colour 0's alpha made by the processor from each vertex's world position where the program makes it so (8f831b43's
// planes); and a skinned draw's depth z = alpha w + beta taken from the camera's constants where its rows are that
// within a looser rounding (as a rigid draw's probes take it). true (every device's; the title switch
// "d3d8skinrestold", WL_XB_D3D8SKINRESTOLD=1 on the host): such draws the processor's, as before.
void wl_d3d8_set_skinrest_old(bool on);
// litplan: a blended (skinkeys) draw's normals, positions and words made in fewer, shorter passes over the
// vertices, and skinrest's alpha of the world position by its slice compiled (a chunk of vertices an operation at a
// time), the same numbers (the switch "d3d8litplanold", WL_XB_D3D8LITPLANOLD=1 on the host: the passes and the
// slice's interpreter as before; GX is sent the same either way).
void wl_d3d8_set_litplan_old(bool on);
// drawoh2: a draw's words sent by reference (no list of their addresses made first), its references made
// relative only where the vertices' numbers are needed, and program.c's per-vertex loops with their choices made once
// a draw (the switch "d3d8drawoh2old", WL_XB_D3D8DRAWOH2OLD=1 on the host: as before; GX is sent the same either way).
void wl_d3d8_set_drawoh2_old(bool on);
// vbmem: the vertex arrays (vbcache.c) and the kept inputs (fetchcache.c) given room beyond their budgets
// out of the arena's free memory while the textures leave it (a piece each, lent at a frame short of room, given back
// before any texture is: memory.c), and their least recently drawn found without a scan. true (every device's; the
// title switch "d3d8vbmemold", WL_XB_D3D8VBMEMOLD=1 on the host): their budgets alone and the scans, as before.
void wl_d3d8_set_vbmem_old(bool on);
// rigidskin: an approximation judged acceptable on the console, on by default: a skinned draw's every vertex
// made its larger weight's node's alone (a joint's two-node vertices snapped to the stronger: creases at elbows, knees
// and shoulders), so the whole draw is GX's matrix palette, one matrix a vertex. true (every device's; the title switch
// "d3d8rigidskinold", WL_XB_D3D8RIGIDSKINOLD=1 on the host): each vertex blended by its weights, as before.
void wl_d3d8_set_rigidskin_old(bool on);
// skinarrays: a skinned draw of a buffer drawn before drawn from arrays made once (vbcache.c): GX reads
// each vertex's position, normal and coordinates at its index, the processor sends that index and the vertex's matrix
// byte, and fetches and plans the draw from a few stand-in vertices (vertex 0, each key's first, approxskin's
// samples), not all of them. GX is sent the same vertices. true (every device's; the title switch
// "d3d8skinarraysold", WL_XB_D3D8SKINARRAYSOLD=1 on the host): every skinned vertex fetched, made and sent, as before.
void wl_d3d8_set_skinarrays_old(bool on);
// combine3: a draw's textures looked up for the stages its TEV program reads alone (half of Halo's bound
// stages are not read), its state's key made in one pass, the programs' caches made with the device instead of at the
// first draws of a level (970 KB of the heap), a bind's memo turned away at the first word that differs, and GX's maps
// looked through by their image's address first (gx_shadow.h). The same programs, binds and pictures. true (devices
// made after; the title switch "d3d8combine3old", WL_XB_D3D8COMBINE3OLD=1 on the host): every stage looked up, as before.
void wl_d3d8_set_combine3_old(bool on);
// fetch3: a draw's vertex fetch cheaper, the inputs the same to the bit: every type converted by a loop of its
// own (PBYTE3, SHORT1 and the rarer ones no longer through a switch at each vertex), the kept conversions found and
// copied with less work a draw, and their block made with the device. true (every device's; the title switch
// "d3d8fetch3old", WL_XB_D3D8FETCH3OLD=1 on the host): the fetch and the kept conversions as before.
void wl_d3d8_set_fetch3_old(bool on);
// planmemo: the draws' plans made with less work, to the bit (GX is sent the same): a keyed draw's probes
// kept across draws and its table's columns the same for every key written once, an alpha slice compiled once a
// program (its constants' rows taken again at each draw) and its world positions a key's rows at a time, a skinned
// draw's weights snapped in its keys' pass, and the work at each vertex that reads the vertices alone kept by the
// draw's source under the write watch (program.c). true (every device's; the title switch "d3d8planmemoold",
// WL_XB_D3D8PLANMEMOOLD=1 on the host): as before.
void wl_d3d8_set_planmemo_old(bool on);
// dlist: a draw from the vertex buffers' arrays (rigid or skinned) recorded once as a GX display list and
// called after while its indices, layout and words are unchanged (dlist.c): GX reads its primitives by DMA, the
// processor neither reads its indices nor writes its vertices' bytes. GX draws the same primitives. true (every
// device's; the title switch "d3d8dlistold", WL_XB_D3D8DLISTOLD=1 on the host): every draw's indices read and its
// primitives sent through the FIFO, as before.
void wl_d3d8_set_dlist_old(bool on);
// psqfetch: on the console the integer vertex types (D3DCOLOR, PBYTE, SHORT, NORMSHORT) converted by the
// paired singles' quantized loads through GQR6 (u8), with no integer stored and loaded back as a float; the same floats
// to the bit. true (every device's; the title switch "d3d8psqold", WL_XB_D3D8PSQOLD=1 on the host, where C is the only
// way and nothing changes): by C, as before.
void wl_d3d8_set_psq_old(bool on);
// vtx2: the per-vertex work of a program's draw run by the processor with fewer passes over the vertices,
// a skinned draw's colour 1 and reflection and a keyed draw's outputs written straight into the words GX reads, to
// the bit (program.c, program_light.c, keyed.c). true (every device's; the title switch "d3d8vtx2old",
// WL_XB_D3D8VTX2OLD=1 on the host): as before.
void wl_d3d8_set_vtx2_old(bool on);
// fetchexp: the floats and NORMPACKED3 of vertices in sequence converted two vertices a turn (vertex.c)
// and a kept draw's conversions copied likewise (fetchcache.c), the same inputs to the bit. true (every device's; the
// title switch "d3d8fetchexpold", WL_XB_D3D8FETCHEXPOLD=1 on the host): as before.
void wl_d3d8_set_fetchexp_old(bool on);
// slice: the alpha slice (program_light.c) run over its values with no copy, the constants and their
// signs taken once a draw, each operation one loop of its operands' kinds (on the console by paired singles), to
// the bit. true (every device's; the title switch "d3d8sliceold", WL_XB_D3D8SLICEOLD=1 on the host): as before.
void wl_d3d8_set_slice_old(bool on);
// drawoh3: the work of a draw that an earlier one already did not done again: no scratch cleared that
// the draw does not read, a vertex buffer's key made with one pass over the declaration, the indices read two at a
// time (draw.c, vbcache.c); GX is sent the same. true (every device's; the title switch "d3d8drawoh3old",
// WL_XB_D3D8DRAWOH3OLD=1 on the host): as before.
void wl_d3d8_set_drawoh3_old(bool on);
// A fixed-function shader set (wl_d3d8_set_fvf, or a vertex shader without a program) sets the diffuse and specular
// (and back ones) its declaration does not give to white and black, as the XDK's SetVertexShader does (device.c); on:
// the persistent values SetVertexData left are kept, as before (the title folder's "d3d8ffcolorold"). Every device's.
void wl_d3d8_set_ffcolor_old(bool on);
// Textures given back for room the least recently used first, as before (on), or those that make the piece asked
// for at the least cost (the default: texture.c d3d8_textures_evict_room; the title folder's "d3d8evictroomold").
void wl_d3d8_set_evictroom_old(bool on);
// pv3: the processor's vertex programs' words with less work a vertex (program.c, program_light.c,
// keyed.c: each kind's loop chosen once a draw, on the console paired singles two vertices at a time), GX sent the
// same words to the bit. true (every device's; the title switch "d3d8pv3old", WL_XB_D3D8PV3OLD=1 on the host): as
// before.
void wl_d3d8_set_pv3_old(bool on);
// stencil2: a stencil mark (ALWAYS, REPLACE) of a value of several bits is no depth layer, drawn as if its
// test passed (stencil.c). true (every device's; the title switch "d3d8stencil2old", WL_XB_D3D8STENCIL2OLD=1 on the
// host): any value marks, as before.
void wl_d3d8_set_stencil2_old(bool on);
// vbroom: a rigid draw's register words in the vertex buffers' arrays (vbcache.c) kept as columns, each
// shared by every entry whose fetch made the same words (a buffer's passes by other programs), the derived words each
// entry's own. true (every device's; the title switch "d3d8vbroomold", WL_XB_D3D8VBROOMOLD=1 on the host): every
// entry's words its own block, as before.
void wl_d3d8_set_vbroom_old(bool on);
// stencilcount: a test of stencil bits only INVERT, INCR or DECR wrote (a count: a shadow volume's), and
// a counting draw that writes neither colour nor depth, are not drawn (stencil.c). true (every device's; the title
// switch "d3d8stencilcountold", WL_XB_D3D8STENCILCOUNTOLD=1 on the host): drawn as if their tests passed, as before.
void wl_d3d8_set_stencilcount_old(bool on);
// nulltex: a fixed-function stage half that reads D3DTA_TEXTURE where the stage has no texture passes
// CURRENT on (stage 0: the diffuse colour), as the XDK's combiners do (combine.c). true (every device's; the title
// switch "d3d8nulltexold", WL_XB_D3D8NULLTEXOLD=1 on the host): the texture read as 1, as before.
void wl_d3d8_set_nulltex_old(bool on);
// parkwhole: a render target that samples the back buffer while it has GX's EFB is marked, and the back
// buffer is parked whole when it takes the EFB, not only the part it can draw over (target.c). true (every device's;
// the title switch "d3d8parkwholeold", WL_XB_D3D8PARKWHOLEOLD=1 on the host): parked in part, as before.
void wl_d3d8_set_parkwhole_old(bool on);
// efbtarget: a render target larger than the back buffer that fits the EFB (640 by 528) is drawn and
// copied out within the EFB's room (target.c, gx_target.h wl_gx_target_set_efb_targets). true (every device's; the
// title switch "d3d8efbtargetold", WL_XB_D3D8EFBTARGETOLD=1 on the host): drawn and not copied out, as before.
void wl_d3d8_set_efbtarget_old(bool on);

// A diagnostic: from presented frame `frame` on, the next `draws` draws each logged on one line (the primitive, the
// vertex path, the pixel shader's words, each stage's texture, the first vertex as drawn). 0 draws: off (the
// default; nothing is looked at). A title's run sets it from WL_XB_D3D8_TRACE=<frame>:<draws> (guest/).
void wl_d3d8_trace(WlD3d8Device *dev, uint32_t frame, uint32_t draws);
// ... and the draws numbered first to last of the trace's frame (the trace's numbering) not drawn, to see what they
// add (WL_XB_D3D8_TRACE=<frame>:<draws>:<first>-<last>); last 0: none; first's top bit set: of every frame
// (WL_XB_D3D8_SKIP=<first>-<last>)
void wl_d3d8_trace_skip(WlD3d8Device *dev, uint32_t first, uint32_t last);

// glue4: a vertex buffer's key compared in place (vbcache.c), the same answer as before. true (every
// device's; the title switch "d3d8glue4old", WL_XB_D3D8GLUE4OLD=1 on the host): by memcmp, as before.
void wl_d3d8_set_glue4_old(bool on);
// stencilcount2: a test of counted stencil bits and the layer's bit together reads the count as 0 (EQUAL to
// another count not drawn: NGB's shadow hulls); true (every device's; the title switch "d3d8stencilcount2old",
// WL_XB_D3D8STENCILCOUNT2OLD=1 on the host): the layer's test, as before (stencil.c).
void wl_d3d8_set_stencilcount2_old(bool on);
// targets16: sixteen render targets kept, not eight (Burnout 3's race draws into twelve a frame: a
// cube map's six faces, its 640x480 scene and a blur chain; with eight each was made again every frame, its picture
// gone before it was sampled). true (every device's; the title switch "d3d8targets16old", WL_XB_D3D8TARGETS16OLD=1 on
// the host): eight, as before (target.c).
void wl_d3d8_set_targets16_old(bool on);
// stencilclear: a draw that writes the depth layer's stencil bit clear (ALWAYS, REPLACE) ends the layer:
// marks and tests of the bit drawn as if they passed (NGB's world marks bit 1 and its characters clear it: the marks in
// the near range hid them); true (every device's; the title switch "d3d8stencilclearold", WL_XB_D3D8STENCILCLEAROLD=1
// on the host): the layer kept, as before (stencil.c).
void wl_d3d8_set_stencilclear_old(bool on);
// targetreload: a render target that takes GX's EFB again in a frame, after other surfaces drew over
// part of it, has that part of its picture drawn back from its memory (Burnout 3's lens flare drawn into its scene
// target after the blur chain: a black quarter where the sky was). true (every device's; the title switch
// "d3d8targetreloadold", WL_XB_D3D8TARGETRELOADOLD=1 on the host): nothing drawn back, as before (target.c).
void wl_d3d8_set_targetreload_old(bool on);

// sphere2: a draw whose coordinates read constants too (a point light's: its vector into the gel's cube map,
// the tangent frame's light, its volume) drawn from the vertex buffers' arrays with those coordinates made once for the
// constants (kept by their hash, asked for from the frame after a key is first seen; a volume's slice from v0's array:
// program.c). true (every device's; the title switch "d3d8sphere2old", WL_XB_D3D8SPHERE2OLD=1 on the host): those
// coordinates the processor's at each vertex, as before.
void wl_d3d8_set_sphere2_old(bool on);

// skin3: a skinned draw of up to 96 keys (a node and its weight; Halo's first-person arms 78) on GX's
// matrix palette (program.c), the processor's colour 1 and reflections by paired singles on the Wii (program_light.c).
// true (every device's; the title switch "d3d8skin3old", WL_XB_D3D8SKIN3OLD=1 on the host): 48 keys at most, the
// processor's whole program beyond, as before.
void wl_d3d8_set_skin3_old(bool on);
// draw4: a draw's own work less: a list's primitives behind the eye culled whole, the per-draw counts
// carried only when they reach a thousand, the kept inputs' plan of the last draw looked at first (draw.c, program.c,
// fetchcache.c); GX is sent the same. true (every device's; the title switch "d3d8draw4old", WL_XB_D3D8DRAW4OLD=1 on
// the host): as before.
void wl_d3d8_set_draw4_old(bool on);
// plan3: a skinned draw's keys' rows found and probed with less work around the probes (the key registers
// found once a draw, no lookup in a table the constants' move emptied, the batch's outputs read in place) and its
// matrices told apart by their translations first (program.c); GX is sent the same. true (every device's; the title switch
// "d3d8plan3old", WL_XB_D3D8PLAN3OLD=1 on the host): as before.
void wl_d3d8_set_plan3_old(bool on);
// texbind: a colour-indexed texture's bind held while its map and its TLUT slot hold it (its palette known
// by a key, not its bytes: gx_shadow.h wl_gx_shadow_tlut_differs_key), and its sampler from the stage's memo
// (texture.c); GX is sent the same or the same in effect. true (every device's; the title switch "d3d8texbindold",
// WL_XB_D3D8TEXBINDOLD=1 on the host; also wl/platform's wl_gx_direct_texbind_old): as before.
void wl_d3d8_set_texbind_old(bool on);
// gxmat: GX's matrices and projection compared and kept a word at a time where they are given, the display
// lists recorded a store a store, two 64-bit divisions of a hot path avoided (gx_shadow.h's gxmat block, vbcache.c,
// program.c d3d8_skin_sample); GX is sent the same words. true (the title switch "d3d8gxmatold",
// WL_XB_D3D8GXMATOLD=1 on the host): as before.
void wl_d3d8_set_gxmat_old(bool on);
// skin4: a skinned draw's colour 1 and reflections made by the processor (program_light.c
// d3d8_skin_eval_words) copied from an earlier frame's when its keys, constants and vertices are the same numbers
// (skin_memo.c); GX is sent the same. true (every device's; the title switch "d3d8skin4old", WL_XB_D3D8SKIN4OLD=1 on
// the host): made at every draw, as before.
void wl_d3d8_set_skin4_old(bool on);
// tev2: the combiner's program found by a key kept from lookup to lookup (the pixel shader's words a setter
// changed brought in) and the selections a TEV stage does not read made one value in every program (combine.c), so that
// GX is sent less for the same effect. true (every device's; the title switch "d3d8tev2old", WL_XB_D3D8TEV2OLD=1 on the
// host): as before.
void wl_d3d8_set_tev2_old(bool on);
// words2: the vertices' words with less work a vertex: a bumped reflection's colour and direction two
// vertices at a time by paired singles on the console, two floats as fetched one 8-byte move (program.c); GX is sent the
// same words. true (every device's; the title switch "d3d8words2old", WL_XB_D3D8WORDS2OLD=1 on the host): as before.
void wl_d3d8_set_words2_old(bool on);
#ifdef __cplusplus
}
#endif

#endif
