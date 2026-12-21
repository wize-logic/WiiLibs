// SPDX-License-Identifier: MIT
// xbox/d3d8: the recompiled title's calls into the replacement.
//
// A title's D3D8 functions are found in its XBE by their code (xdk_d3d8.py match) and made manual
// functions of the recompile; the match writes glue for each into the title's build:
//
//     const WlD3d8Binding wl_d3d8_binding = {3911, 0x00120000u, ...};
//     extern void sub_00101230_gen(void);
//     void sub_00101230(void) { wl_d3d8_guest_call(WL_D3D8_FN_D3DDevice_SetTexture, sub_00101230_gen); }
//
// wl_d3d8_guest_call runs the native function for fn when the replacement is on (it reads the arguments
// from g_esp, g_ecx and g_edx by the version's convention, returns in g_eax and pops what the version's
// function pops), and the title's own code (gen, the translation path) when it is off. Which one is chosen
// once, at boot, and never changes in a run.
#ifndef WL_XBOX_D3D8_GUEST_H
#define WL_XBOX_D3D8_GUEST_H

#include "xbox/d3d8/xdk.h"

#ifdef __cplusplus
extern "C" {
#endif

// The title's binding, defined by the match's glue (absent: the replacement is never on).
extern const WlD3d8Binding wl_d3d8_binding;

// Before wl_d3d8_guest_enable, at boot: the memory the device is to have (WlD3d8Config.arena: the runtime's
// textures' arena, which xbox/gpu's model then does not take). Returns 0 when the binding's build has a table (the
// replacement can be on: the arena is the device's), else a negative WlResult (nothing taken).
int wl_d3d8_guest_prepare(const WlD3d8Binding *binding, void *arena, uint32_t arena_bytes);
// At boot, before the title makes its device: the device's memory that GX may still read given back after a wait for
// GX, the way before its retire (the title folder's "d3d8retireold", WL_XB_D3D8RETIREOLD=1: an off switch).
void wl_d3d8_guest_retire_old(void);
// At boot, before the title makes its device: a texture's copy made again may take an address one of its earlier
// copies had, the way before (the title folder's "d3d8sameaddr", WL_XB_D3D8SAMEADDR=1: an off switch).
void wl_d3d8_guest_same_address(void);
// At boot: the vertical blank's callbacks run on the interrupted thread's stack at its g_esp, the way before (the
// title folder's "d3d8vblankold", WL_XB_D3D8VBLANKOLD=1: an off switch); by default on the interrupt work's stack.
void wl_d3d8_guest_vblank_old(void);
// At boot: the draws' vertices fetched element by element and GX's vertices sent from cleared structures, the way
// before (the title folder's "d3d8fetchold", WL_XB_D3D8FETCHOLD=1: an off switch; device.h wl_d3d8_set_fetch_old). The
// structures' emit predates the one-pass program vertices: a program's texture coordinates are the processor's too,
// as with "d3d8vsh2old".
void wl_d3d8_guest_fetch_old(void);
// At boot, before the title makes its device: vertex programs the way before, interpreted for every output with the
// position the processor's (the title folder's "d3d8vshold", WL_XB_D3D8VSHOLD=1: an off switch; device.h
// wl_d3d8_set_vsh_old).
void wl_d3d8_guest_vsh_old(void);
// At boot: each immediate-mode draw drawn at its End with every register kept a vertex, the way before (the title
// folder's "d3d8batchold", WL_XB_D3D8BATCHOLD=1: an off switch; device.h wl_d3d8_set_batch_old).
void wl_d3d8_guest_batch_old(void);
// At boot: the draws' 16-bit indices read into 32-bit ones and scanned, and their vertices' elements converted, the
// way before (the title folder's "d3d8drawold", WL_XB_D3D8DRAWOLD=1: an off switch; device.h wl_d3d8_set_draw_old).
void wl_d3d8_guest_draw_old(void);
// At boot, before the title makes its device: a program's GX vertices made through the processor's vertices, every
// texture coordinate the processor's, the way before (the title folder's "d3d8vsh2old", WL_XB_D3D8VSH2OLD=1: an off
// switch; device.h wl_d3d8_set_vsh2_old).
void wl_d3d8_guest_vsh2_old(void);
// At boot, before the title makes its device: the vertex buffers kept as GX's arrays at most `kb` KB (device.h
// wl_d3d8_set_vbcache), 0 none: the way before (the title folder's "d3d8vbcacheold", WL_XB_D3D8VBCACHEOLD=1: an off
// switch; "d3d8vbcachekb" holding a number, WL_XB_D3D8VBCACHEKB=N: the budget)
void wl_d3d8_guest_vbcache(uint32_t kb);
// At boot, before the title makes its device: the runtime's vertex arena (32-byte aligned, GX-readable), which
// xbox/gpu's model does not draw from when the replacement is on, for the vertex buffers the device keeps as GX's
// arrays (WlD3d8Config.vertex_arena); without one they take a piece of the textures' arena when one is free.
void wl_d3d8_guest_vertex_arena(void *arena, uint32_t bytes);
// At boot, before the title makes its device: a skinned program's position the processor's, the way before (the title
// folder's "d3d8skinold", WL_XB_D3D8SKINOLD=1: an off switch; device.h wl_d3d8_set_skin_old).
void wl_d3d8_guest_skin_old(void);
// At boot, before the title makes its device: each frame's end waits for GX to finish it, the way before (the title
// folder's "d3d8overlapold", WL_XB_D3D8OVERLAPOLD=1: an off switch; device.h wl_d3d8_set_overlap_old). The default
// overlaps the frames: the next frame's processor work runs while GX draws this one.
void wl_d3d8_guest_overlap_old(void);
// At boot, before the title makes its device: a program's per-vertex outputs made the way before (the title folder's
// "d3d8vsh3old", WL_XB_D3D8VSH3OLD=1: an off switch; device.h wl_d3d8_set_vsh3_old).
void wl_d3d8_guest_vsh3_old(void);
// At boot, before the replacement is enabled: the inline arrays compared word by word, all of them, before every draw,
// the way before (the title folder's "d3d8syncold", WL_XB_D3D8SYNCOLD=1: an off switch). The default leaves the complex
// states' words (and a stage's words past the deferred ones) out: their own functions write them.
void wl_d3d8_guest_sync_old(void);

// Turns the replacement on for this run (the runtime's boot, when the title folder's "d3d8" file or
// WL_XB_D3D8=1 asks for it and the binding's version has a table). Returns 0, or a negative WlResult when
// it cannot be on (no table for the build, no device): the run then stays on the translation path.
int wl_d3d8_guest_enable(const WlD3d8Binding *binding);
// 1 when the replacement is on.
int wl_d3d8_guest_on(void);

// The glue's entry: fn's native function (on) or gen (off).
void wl_d3d8_guest_call(WlD3d8Fn fn, void (*gen)(void));

// At boot, before the title makes its device: each draw's TEV program made and sent whole, the way before the
// device kept them by their state (the title folder's "d3d8stateold", WL_XB_D3D8STATEOLD=1: an off switch).
void wl_d3d8_guest_state_old(void);
// ... and a pixel shader that folds its constants, made for other constants, translated every way, as before the
// device took the way of its first constants' translation alone (the title folder's "d3d8state2old",
// WL_XB_D3D8STATE2OLD=1: an off switch).
void wl_d3d8_guest_state2_old(void);
// ... and every texture bound and every kept TEV program applied at each draw, as before the device skipped those GX
// held already (the title folder's "d3d8combine2old", WL_XB_D3D8COMBINE2OLD=1: an off switch).
void wl_d3d8_guest_combine2_old(void);
// At boot: the processor's orthographic draws made lists and looked at for vertices behind the eye, the way before (the title folder's "d3d8drawselfold",
// WL_XB_D3D8DRAWSELFOLD=1: an off switch; device.h wl_d3d8_set_drawself_old).
void wl_d3d8_guest_drawself_old(void);
// At boot: a skinned draw's sphere maps the processor's (s, t) on GX's matrix palette and a skinned draw of more than
// ten matrices the processor's, the way before (the title folder's "d3d8skintexold", WL_XB_D3D8SKINTEXOLD=1: an off
// switch; device.h wl_d3d8_set_skintex_old).
void wl_d3d8_guest_skintex_old(void);
// At boot: a stage's texture and a render target looked up, a generic pixel shader's audit translated every way and a
// texture's write watch looked at through two calls, as before (the title folder's "d3d8psh3old",
// WL_XB_D3D8PSH3OLD=1: an off switch; device.h wl_d3d8_psh3_old).
void wl_d3d8_guest_psh3_old(void);
// At boot, before the title makes its device: a program's colour 0 the processor's at each vertex, the way before GX's
// lighting made it where the program's colour math is GX's (the title folder's "d3d8lightold", WL_XB_D3D8LIGHTOLD=1:
// an off switch; device.h wl_d3d8_set_light_old).
void wl_d3d8_guest_light_old(void);
// At boot, before the replacement is enabled: every call through the bridge's full path, which keeps the previous
// call's arguments and puts them back, as before (the title folder's "d3d8glue2old", WL_XB_D3D8GLUE2OLD=1: an off
// switch). The default runs a call no other call is running around by a lean path (guest.c call_lean).
void wl_d3d8_guest_glue2_old(void);
// At boot, before the title makes its device: the vertex buffers' converted inputs kept across draws at most `kb` KB
// (device.h wl_d3d8_set_fetchcache), 0 none: the way before (the title folder's "d3d8fetchcacheold",
// WL_XB_D3D8FETCHCACHEOLD=1: an off switch; "d3d8fetchcachekb" holding a number, WL_XB_D3D8FETCHCACHEKB=N: the budget)
void wl_d3d8_guest_fetchcache(uint32_t kb);
// At boot: SelectVertexShader(NULL, Address) leaves no vertex shader (its draws the fixed function's with no
// declaration), as before; else the declaration the shader before had is kept (the title folder's "d3d8ffold",
// WL_XB_D3D8FFOLD=1: an off switch).
void wl_d3d8_guest_ffpath_old(void);
// At boot, before the title makes its device: a vertex program's position plan made at each draw, the way before plans
// were kept while what they read is the same (the title folder's "d3d8planold", WL_XB_D3D8PLANOLD=1: an off switch;
// device.h wl_d3d8_set_plan_old).
void wl_d3d8_guest_plan_old(void);
// At boot: each texture header's GX copy its own, as before; else two headers of the same bytes, format and size
// share one (device.h wl_d3d8_set_texmem_old; the title folder's "d3d8texmemold", WL_XB_D3D8TEXMEMOLD=1: an off switch).
void wl_d3d8_guest_texmem_old(void);
// At boot: a program draw from the vertex buffer's arrays neither lit by GX nor with words made from its vertices into
// them, as before (device.h wl_d3d8_set_approxenv_old; the title folder's "d3d8approxenvold",
// WL_XB_D3D8APPROXENVOLD=1: an off switch).
void wl_d3d8_guest_approxenv_old(void);
// At boot: a skinned draw's colour 1 (the eye's highlight) and cube-map reflection coordinate the processor's exactly,
// as before; else GX's lighting and texgen make them approximately (the title folder's "d3d8approxskinold",
// WL_XB_D3D8APPROXSKINOLD=1: an off switch; device.h wl_d3d8_set_approxskin_old).
void wl_d3d8_guest_approxskin_old(void);
// At boot: the eye's reflection about a normal (a bumped reflection's, Halo's environment specular) the processor's
// exactly at each vertex, as before; else GX's texgen reads the cube map's sphere map made in the camera's frame at the
// normal (the title folder's "d3d8spheremapold", WL_XB_D3D8SPHEREMAPOLD=1: an off switch; device.h
// wl_d3d8_set_spheremap_old).
void wl_d3d8_guest_spheremap_old(void);
// particles: a program keyed by one register (a billboard's: its corner, frame and type) made from each key's
// affine forms and its position by GX, as before the program run for every vertex (the title folder's
// "d3d8particlesold", WL_XB_D3D8PARTICLESOLD=1: an off switch; device.h wl_d3d8_set_particles_old).
void wl_d3d8_guest_particles_old(void);
// skinkeys: a skinned draw of more keys than the matrix palette's table blended by the processor from each
// node pair's rows (its position, a lit one's normal), as before the processor's (the title folder's
// "d3d8skinkeysold", WL_XB_D3D8SKINKEYSOLD=1: an off switch; device.h wl_d3d8_set_skinkeys_old).
void wl_d3d8_guest_skinkeys_old(void);
// skinrest: a skinned draw's colour 0 of point lights lit by GX in its eye space (an approximation of the
// attenuation), its alpha made from the world position, its depth the camera's where its rows' check fails, as before
// the processor's (the title folder's "d3d8skinrestold", WL_XB_D3D8SKINRESTOLD=1: an off switch; device.h
// wl_d3d8_set_skinrest_old).
void wl_d3d8_guest_skinrest_old(void);
// litplan: a blended draw's normals, positions and words made in fewer passes over its vertices, the same
// numbers, as before in the passes they were made in (the title folder's "d3d8litplanold", WL_XB_D3D8LITPLANOLD=1: an
// off switch; device.h wl_d3d8_set_litplan_old).
void wl_d3d8_guest_litplan_old(void);
// drawoh2: a draw's words sent by reference and its per-vertex loops' choices made once, the same words, as
// before (the title folder's "d3d8drawoh2old", WL_XB_D3D8DRAWOH2OLD=1: an off switch; device.h
// wl_d3d8_set_drawoh2_old).
void wl_d3d8_guest_drawoh2_old(void);
// vbmem: the vertex arrays and the kept inputs lent the arena's free memory while the textures leave it
// (given back before any texture), their least recently drawn found without a scan, a frame's own entries never given
// up for a new one; as before their budgets alone and the scans (the title folder's "d3d8vbmemold",
// WL_XB_D3D8VBMEMOLD=1: an off switch; device.h wl_d3d8_set_vbmem_old).
void wl_d3d8_guest_vbmem_old(void);
// rigidskin: a skinned draw's every vertex made its larger weight's node's alone, the whole draw GX's
// matrix palette (an approximation: creases at the joints), as before blended by its weights (the title folder's
// "d3d8rigidskinold", WL_XB_D3D8RIGIDSKINOLD=1: an off switch; device.h wl_d3d8_set_rigidskin_old).
void wl_d3d8_guest_rigidskin_old(void);
// skinarrays: a skinned draw of a buffer drawn before read by GX from arrays made once, beside each
// vertex's matrix byte; as before every skinned vertex fetched, made and sent (the title folder's "d3d8skinarraysold",
// WL_XB_D3D8SKINARRAYSOLD=1: an off switch; device.h wl_d3d8_set_skinarrays_old).
void wl_d3d8_guest_skinarrays_old(void);
// combine3: a draw's textures looked up for the stages its program reads alone, the programs' caches made
// with the device; as before every stage's texture looked up at each draw and the caches made at the first draws (the
// title folder's "d3d8combine3old", WL_XB_D3D8COMBINE3OLD=1: an off switch; device.h wl_d3d8_set_combine3_old).
void wl_d3d8_guest_combine3_old(void);
// fetch3: a draw's vertex fetch and its kept conversions found with less work, the same inputs; as before
// (the title folder's "d3d8fetch3old", WL_XB_D3D8FETCH3OLD=1: an off switch; device.h wl_d3d8_set_fetch3_old).
void wl_d3d8_guest_fetch3_old(void);
// planmemo: the draws' plans made with less work, GX sent the same to the bit; as before (the title
// folder's "d3d8planmemoold", WL_XB_D3D8PLANMEMOOLD=1: an off switch; device.h wl_d3d8_set_planmemo_old).
void wl_d3d8_guest_planmemo_old(void);
// glue3: every state call run and the inline arrays compared before every draw, as before; else a state
// call that sets the value held already returns at its quick test, and where the version's inlines call a function
// for every state the arrays are compared before clears and presents only once 600 presents showed no word the title
// wrote itself (the title folder's "d3d8glue3old", WL_XB_D3D8GLUE3OLD=1: an off switch).
void wl_d3d8_guest_glue3_old(void);
// dlist: a draw from the vertex buffers' arrays recorded once as a GX display list and called after
// while its indices, layout and words are unchanged; as before every draw's indices read and its primitives sent
// (the title folder's "d3d8dlistold", WL_XB_D3D8DLISTOLD=1: an off switch; device.h wl_d3d8_set_dlist_old).
void wl_d3d8_guest_dlist_old(void);
// psqfetch: on the console the integer vertex types converted by quantized paired-single loads, the same
// floats; as before by C (the title folder's "d3d8psqold", WL_XB_D3D8PSQOLD=1: an off switch; device.h
// wl_d3d8_set_psq_old).
void wl_d3d8_guest_psq_old(void);
// vtx2: the per-vertex words of a program's draw made with fewer passes, GX sent the same to the bit; as
// before (the title folder's "d3d8vtx2old", WL_XB_D3D8VTX2OLD=1: an off switch; device.h wl_d3d8_set_vtx2_old).
void wl_d3d8_guest_vtx2_old(void);
// fetchexp: the floats and NORMPACKED3 of vertices in sequence fetched, and a kept draw's conversions
// copied, two vertices a turn, the same inputs to the bit; as before (the title folder's "d3d8fetchexpold",
// WL_XB_D3D8FETCHEXPOLD=1: an off switch; device.h wl_d3d8_set_fetchexp_old).
void wl_d3d8_guest_fetchexp_old(void);
// slice: the alpha slice run with no copies and its constants once a draw, the same to the bit; as
// before (the title folder's "d3d8sliceold", WL_XB_D3D8SLICEOLD=1: an off switch; device.h wl_d3d8_set_slice_old).
void wl_d3d8_guest_slice_old(void);
// drawoh3: the work of a draw that an earlier one already did not done again, GX sent the same; as
// before (the title folder's "d3d8drawoh3old", WL_XB_D3D8DRAWOH3OLD=1: an off switch; device.h
// wl_d3d8_set_drawoh3_old).
void wl_d3d8_guest_drawoh3_old(void);
// watchask: a texture's, a vertex buffer's, an index list's and a plan's "not written" kept while the
// write watch's generation stays (xbox/runtime/mem.h wl_xb_watch_gen); every use asks the watch again, as before
// (the title folder's "d3d8watchaskold", WL_XB_D3D8WATCHASKOLD=1: an off switch). Before the device is made.
void wl_d3d8_guest_watchask_old(void);
// ffcolor: a fixed-function shader set without a diffuse (specular, back ones) in its
// declaration sets that register white (black), as the XDK's SetVertexShader does; the persistent values SetVertexData
// left, as before (the title folder's "d3d8ffcolorold", WL_XB_D3D8FFCOLOROLD=1: an off switch; device.h
// wl_d3d8_set_ffcolor_old).
void wl_d3d8_guest_ffcolor_old(void);
// evictroom: textures given back for an ask with no room are those around one place that make
// the piece at the least cost; the least recently used first, as before (the title folder's "d3d8evictroomold",
// WL_XB_D3D8EVICTROOMOLD=1: an off switch; device.h wl_d3d8_set_evictroom_old).
void wl_d3d8_guest_evictroom_old(void);
// pv3: the processor's vertex programs' words made with less work a vertex, the same to the bit; as
// before (the title folder's "d3d8pv3old", WL_XB_D3D8PV3OLD=1: an off switch; device.h wl_d3d8_set_pv3_old).
void wl_d3d8_guest_pv3_old(void);

// push: EndPush reads back the push-buffer API's writes and draws their inline arrays (a
// SET_BEGIN_END pair around INLINE_ARRAY words, the XDK's DrawVerticesUP); as before, every push dropped (the title
// folder's "d3d8pushold", WL_XB_D3D8PUSHOLD=1: an off switch).
void wl_d3d8_guest_push_old(void);

// ---- LTCG titles --------------------------------------------------------------------------------------
// A title that links D3D8LTCG has Direct3D compiled into its own code (xdk_d3d8.py match, LTCG): the functions it
// still calls are found by their fingerprints and bound with these, its binding's flags WL_D3D8_BIND_LTCG.
// - wl_d3d8_guest_call_ltcg: wl_d3d8_guest_call, after the title's inlined push-buffer writes since the last call
//   are read back (below).
// - wl_d3d8_guest_call_args: a function the compiler gave a convention of its own: map gives each of the library's
//   arguments its source, and the bytes the title's function pops. The arguments are laid out as the version's
//   convention has them below the stack, the call made, and esp left as the title's function leaves it. With the
//   replacement off, gen runs as it is.
// - wl_d3d8_guest_internal: a D3D internal the title's inlined code calls (WlD3d8Internal); reg is the register
//   (x86's numbering) holding its argument, pop the bytes it pops.
// The inlined code writes the push buffer at the guest device's put (its first word), and asks for room when put
// reaches the threshold (its second word, kept 0): MakeRequestedSpace hands it the push scratch, after reading back
// what it wrote there since: Begin/End and the vertex data (immediate mode) become the device's calls, any other
// method is logged once. That is the API the inlined functions were (D3DDevice_Begin, SetVertexData*, End), not the
// NV2A: no state of the push buffer is kept.
typedef struct WlD3d8ArgMap {
    uint8_t pop;        // the bytes the title's function pops
    uint8_t n;          // the library's arguments
    uint8_t src[12];    // each one's: 0..7 a register (eax ecx edx ebx esp ebp esi edi), 8 + k the k-th stack word
                        // after the return address, 0xFF the constant in value[]
    uint32_t value[12];
} WlD3d8ArgMap;
typedef enum WlD3d8Internal {
    WL_D3D8_INT_NOP,        // nothing (eax 0): LazySetState, the waits, the tiles
    WL_D3D8_INT_KEEP_EAX,   // eax as it came: a push pointer the function would have advanced (CommonSetViewport)
    WL_D3D8_INT_FENCE,      // SetFence: a fence number
    WL_D3D8_INT_MAKE_SPACE, // MakeRequestedSpace: the push scratch, the writes before it read back
    WL_D3D8_INT_DESTROY,    // DestroyResource: the inlined Release dropped the last reference
} WlD3d8Internal;
void wl_d3d8_guest_call_ltcg(WlD3d8Fn fn, void (*gen)(void));
void wl_d3d8_guest_call_args(WlD3d8Fn fn, void (*gen)(void), const WlD3d8ArgMap *map);
void wl_d3d8_guest_internal(unsigned what, unsigned pop, unsigned reg, void (*gen)(void));
// At boot: the adapter's modes jsrf's eight (640x480 and 720x480 interlaced), as before; else the XDK D3D's list for
// the kernel's AV pack (the title folder's "d3d8modesold", WL_XB_D3D8MODESOLD=1: an off switch).
void wl_d3d8_guest_modes_old(void);
// state blocks: Begin/End/Create/Capture/Apply/DeleteStateBlock replaced as the XDK keeps them
// (guest_sb.c); not replaced, as before (the title folder's "d3d8sbold", WL_XB_D3D8SBOLD=1: an off switch).
void wl_d3d8_guest_sb_old(void);
// stencil2: a stencil mark of several bits is no depth layer; any value marks, as before (the title
// folder's "d3d8stencil2old", WL_XB_D3D8STENCIL2OLD=1: an off switch; device.h wl_d3d8_set_stencil2_old).
void wl_d3d8_guest_stencil2_old(void);
// state blocks' lights: a block keeps the lights too (CreateStateBlock all eight, a recorded block those
// changed while it recorded); none kept, as before (the title folder's "d3d8sblightsold", WL_XB_D3D8SBLIGHTSOLD=1).
void wl_d3d8_guest_sb_lights_old(void);
// vbroom: the vertex buffers' arrays' register words kept as columns shared by the entries that made the
// same words; as before, each entry's its own (the title folder's "d3d8vbroomold", WL_XB_D3D8VBROOMOLD=1: an off
// switch; device.h wl_d3d8_set_vbroom_old).
void wl_d3d8_guest_vbroom_old(void);
// stencilcount: a stencil count's tests (shadow volumes) are not drawn; drawn as if they passed, as
// before (the title folder's "d3d8stencilcountold", WL_XB_D3D8STENCILCOUNTOLD=1: an off switch; device.h
// wl_d3d8_set_stencilcount_old).
void wl_d3d8_guest_stencilcount_old(void);
// the kernel's KeSetEvent for the glue (the boot code gives it xboxkrnl.h's wl_xk_event_set): an LTCG
// title's inlined code waits on the device's vertical-blank event (5849's CDevice + 0x1DBC) itself, which the glue
// sets at each vertical blank as D3D's interrupt does.
void wl_d3d8_guest_event_hook(int32_t (*set_event)(uint32_t ev));
// wl_d3d8_guest_call_args after the title's own code ran (the overrides' "both": a function whose device
// state the title's inlined code reads, NGB's SetLight and LightEnable); esp and eax as the title's code leaves them.
void wl_d3d8_guest_call_both(WlD3d8Fn fn, void (*gen)(void), const WlD3d8ArgMap *map);
// nulltex: a fixed-function stage half that reads D3DTA_TEXTURE where the stage has no texture passes CURRENT on, as the XDK's combiners do; read as 1, as before (the title folder's "d3d8nulltexold", WL_XB_D3D8NULLTEXOLD=1: an off switch; device.h
// wl_d3d8_set_nulltex_old).
void wl_d3d8_guest_nulltex_old(void);
// parkwhole: a target that samples the back buffer while it has the EFB has the back buffer parked whole for it; parked in part, as before (the title folder's "d3d8parkwholeold", WL_XB_D3D8PARKWHOLEOLD=1: an off switch; device.h
// wl_d3d8_set_parkwhole_old).
void wl_d3d8_guest_parkwhole_old(void);
// efbtarget: a target larger than the back buffer is drawn and copied out within the EFB's 640 by 528; not copied out, as before (the title folder's "d3d8efbtargetold", WL_XB_D3D8EFBTARGETOLD=1: an off switch; device.h
// wl_d3d8_set_efbtarget_old).
void wl_d3d8_guest_efbtarget_old(void);
// destroy: a resource ends by D3D's rules (guest_res.c): a texture level's surface never frees its data, a
// header D3D's code in the title made goes back by the title's own DestroyResource, the texture's reference dropped by
// Release only; as before (the title folder's "d3d8destroyold", WL_XB_D3D8DESTROYOLD=1: an off switch).
void wl_d3d8_guest_destroy_old(void);
// rtview: SetRenderTarget sets the viewport to the whole target and SetViewport turns the scissors off,
// as D3D's do; as before, both kept (the title folder's "d3d8rtviewold", WL_XB_D3D8RTVIEWOLD=1: an off switch).
void wl_d3d8_guest_rtview_old(void);
// glue4: a call's way through the bridge found by the flags tested one by one, as before; else by a bit of
// its own, straight to it (the title folder's "d3d8glue4old", WL_XB_D3D8GLUE4OLD=1: an off switch; boot.c also turns
// off GX's setters' test in place, gx_shadow.h wl_gx_shadow_set_inline).
void wl_d3d8_guest_glue4_old(void);
// pb: RunPushBuffer draws the push buffer's methods (its indexed draws, vertex runs and inline arrays) with
// the device's state; ignored, as before (the title folder's "d3d8pbold", WL_XB_D3D8PBOLD=1: an off switch).
void wl_d3d8_guest_pb_old(void);
// ltcgsync: an LTCG title's inline arrays are compared whole before a draw (its unbound complex setters
// write them) and the transforms its inlined SetTransform wrote into the device structure taken; below the complex
// states and no transforms, as before (the title folder's "d3d8ltcgsyncold", WL_XB_D3D8LTCGSYNCOLD=1: an
// off switch, set at boot).
void wl_d3d8_guest_ltcgsync_old(void);
// stencilcount2: a test of a stencil count's bits and the layer's bit together reads the count as 0 (NGB's
// shadow hulls not drawn); the layer's test, as before (the title folder's "d3d8stencilcount2old",
// WL_XB_D3D8STENCILCOUNT2OLD=1: an off switch; device.h wl_d3d8_set_stencilcount2_old).
void wl_d3d8_guest_stencilcount2_old(void);
// sphere2: a draw whose coordinates read constants (a point light's) drawn from the vertex buffers' arrays,
// those coordinates made once for the constants; as before, the processor's at each vertex (the title folder's
// "d3d8sphere2old", WL_XB_D3D8SPHERE2OLD=1: an off switch, on too without the title's approximations; device.h
// wl_d3d8_set_sphere2_old).
void wl_d3d8_guest_sphere2_old(void);
// skin3: a skinned draw of 48 keys at most on GX's matrix palette, the processor's whole program beyond,
// and its colour 1 and reflections without paired singles, as before (the title folder's "d3d8skin3old",
// WL_XB_D3D8SKIN3OLD=1: an off switch; device.h wl_d3d8_set_skin3_old).
void wl_d3d8_guest_skin3_old(void);
// draw4: a draw's own work as before: its primitives behind the eye looked for a vertex at a time, its
// counts and the kept inputs' plans and lists as before (the title folder's "d3d8draw4old", WL_XB_D3D8DRAW4OLD=1: an
// off switch; device.h wl_d3d8_set_draw4_old).
void wl_d3d8_guest_draw4_old(void);
// copyrects: D3DDevice_CopyRects copies between surfaces in memory (the front buffer to the back one is the
// same surface here: nothing to do); not replaced, as before (the title folder's "d3d8copyrectsold",
// WL_XB_D3D8COPYRECTSOLD=1: an off switch).
void wl_d3d8_guest_copyrects_old(void);
// the off switch of pixel shader handles made by the title's own CreatePixelShader (an LTCG title's:
// the definition read through the handle's pPSDef): only the glue's own objects set a pixel shader, as before
// ("d3d8pshandleold", WL_XB_D3D8PSHANDLEOLD).
void wl_d3d8_guest_pshandle_old(void);
// the off switch of the viewport in an LTCG title's device structure (5849's CDevice + 0xEE0, read by
// its inlined GetViewport): not written, as before ("d3d8ltcgviewold", WL_XB_D3D8LTCGVIEWOLD).
void wl_d3d8_guest_ltcgview_old(void);
// the off switch of targets16: eight render targets kept, as before ("d3d8targets16old",
// WL_XB_D3D8TARGETS16OLD; device.h wl_d3d8_set_targets16_old).
void wl_d3d8_guest_targets16_old(void);
// ltcgmat: the materials an LTCG title's inlined SetMaterial and SetBackMaterial wrote into the device
// structure (5849: +0xF00, +0xF44) are taken before a draw; not read, as before (the title folder's "d3d8ltcgmatold",
// WL_XB_D3D8LTCGMATOLD=1: an off switch, set at boot).
void wl_d3d8_guest_ltcgmat_old(void);
// stencilclear: a draw that writes the stencil's depth-layer bit clear (ALWAYS, REPLACE) ends the layer
// (NGB's world marks the bit and its characters clear it); the layer kept, as before (the title folder's
// "d3d8stencilclearold", WL_XB_D3D8STENCILCLEAROLD=1: an off switch; device.h wl_d3d8_set_stencilclear_old).
void wl_d3d8_guest_stencilclear_old(void);
// plan3: a skinned draw's keys' rows found and probed as before (the title folder's "d3d8plan3old",
// WL_XB_D3D8PLAN3OLD=1: an off switch; device.h wl_d3d8_set_plan3_old).
void wl_d3d8_guest_plan3_old(void);
// texbind: a colour-indexed texture's bind sent whole and its palette's bytes compared at every bind, as
// before (the title folder's "d3d8texbindold", WL_XB_D3D8TEXBINDOLD=1: an off switch; device.h wl_d3d8_set_texbind_old).
void wl_d3d8_guest_texbind_old(void);
// the off switch of targetreload: a target taking the EFB again has nothing of its picture drawn back,
// as before ("d3d8targetreloadold", WL_XB_D3D8TARGETRELOADOLD; device.h wl_d3d8_set_targetreload_old).
void wl_d3d8_guest_targetreload_old(void);
// gxmat: GX's matrices, projection and display lists made as before (the title folder's "d3d8gxmatold",
// WL_XB_D3D8GXMATOLD=1: an off switch; device.h wl_d3d8_set_gxmat_old).
void wl_d3d8_guest_gxmat_old(void);
// skin4: a skinned draw's colour 1 and reflections made by the processor at every draw, none copied
// from an earlier frame's draw of the same numbers, as before (the title folder's "d3d8skin4old",
// WL_XB_D3D8SKIN4OLD=1: an off switch; device.h wl_d3d8_set_skin4_old).
void wl_d3d8_guest_skin4_old(void);
// tev2: the state calls' quick tests, the combiner's lookup and GX's TEV apply as before (the title folder's
// "d3d8tev2old", WL_XB_D3D8TEV2OLD=1: an off switch; device.h wl_d3d8_set_tev2_old).
void wl_d3d8_guest_tev2_old(void);
// words2: the vertices' words of a bumped reflection and of the inputs as fetched made as before (the title
// folder's "d3d8words2old", WL_XB_D3D8WORDS2OLD=1: an off switch; device.h wl_d3d8_set_words2_old).
void wl_d3d8_guest_words2_old(void);

#ifdef __cplusplus
}
#endif

#endif
