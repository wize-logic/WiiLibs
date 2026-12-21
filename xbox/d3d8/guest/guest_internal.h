// SPDX-License-Identifier: MIT
// xbox/d3d8/guest: what the guest calls' three files share (guest.c: the bridge, the states and their inline
// arrays; guest_res.c: the resources in guest memory; guest_dev.c: the device, shaders, drawing, presenting).
//
// Every native function reads its arguments with wl_d3g_arg(i), the i-th argument as the C prototype lists
// it, wherever the version's convention put it (ecx, edx, the stack), and returns eax's value. Guest
// memory is touched only through xbox/runtime/mem.h's accessors (little-endian on every host).
#ifndef WL_XBOX_D3D8_GUEST_INTERNAL_H
#define WL_XBOX_D3D8_GUEST_INTERNAL_H

#include <stdint.h>

#include "xbox/d3d8/d3d8.h"
#include "xbox/d3d8/device/device.h"
#include "xbox/d3d8/guest.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/regs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define D3G_TAG "d3d8"

// ---- The Xbox's resource layout (XDK D3D8.h: D3DResource, D3DPixelContainer, D3DSurface, D3DPalette) ----
#define D3G_RES_COMMON 0u   // reference count, type, internal count, flags
#define D3G_RES_DATA 4u     // the data's physical address (index buffers and push buffers: a virtual one)
#define D3G_RES_LOCK 8u
#define D3G_RES_FORMAT 12u  // pixel containers
#define D3G_RES_SIZE 16u
#define D3G_SURF_PARENT 20u // surfaces: the texture they are a level of
#define D3G_COMMON_REFCOUNT_MASK 0x0000FFFFu
#define D3G_COMMON_TYPE_MASK 0x00070000u
#define D3G_COMMON_TYPE_VERTEXBUFFER 0x00000000u
#define D3G_COMMON_TYPE_INDEXBUFFER 0x00010000u
#define D3G_COMMON_TYPE_PUSHBUFFER 0x00020000u
#define D3G_COMMON_TYPE_PALETTE 0x00030000u
#define D3G_COMMON_TYPE_TEXTURE 0x00040000u
#define D3G_COMMON_TYPE_SURFACE 0x00050000u
#define D3G_COMMON_TYPE_FIXUP 0x00060000u
#define D3G_COMMON_INTREFCOUNT_MASK 0x00780000u
#define D3G_COMMON_D3DCREATED 0x01000000u
#define D3G_PALETTE_SIZE_SHIFT 30u // D3DPALETTE_COMMON_PALETTESIZE: 0 256, 1 128, 2 64, 3 32 entries
// Format word (D3DFORMAT_*)
#define D3G_FMT_DMA_A 0x00000001u
#define D3G_FMT_CUBEMAP 0x00000004u
#define D3G_FMT_BORDER_COLOR 0x00000008u
#define D3G_FMT_DIM_SHIFT 4u
#define D3G_FMT_FORMAT_SHIFT 8u
#define D3G_FMT_MIPMAP_SHIFT 16u
#define D3G_FMT_USIZE_SHIFT 20u
#define D3G_FMT_VSIZE_SHIFT 24u
#define D3G_FMT_PSIZE_SHIFT 28u
// D3DRESOURCETYPE
enum { D3G_RTYPE_SURFACE = 1, D3G_RTYPE_VOLUME, D3G_RTYPE_TEXTURE, D3G_RTYPE_VOLUMETEXTURE, D3G_RTYPE_CUBETEXTURE,
       D3G_RTYPE_VERTEXBUFFER, D3G_RTYPE_INDEXBUFFER, D3G_RTYPE_PUSHBUFFER, D3G_RTYPE_PALETTE, D3G_RTYPE_FIXUP };

#define D3G_S_OK 0u
#define D3G_E_OUTOFMEMORY 0x8007000Eu
#define D3G_E_INVALIDCALL 0x8876086Cu
#define D3G_E_NOTFOUND 0x88760866u

#define D3G_MAX_VS 512u  // vertex shader records (created + programs loaded alone + declaration/program pairs)
#define D3G_VS_SLOTS 136u // the Xbox's program memory, in instructions

// A vertex shader as the guest made it: host copies of its declaration and function (NULL: none).
typedef struct D3gVs {
    uint32_t va;         // its guest object (the handle is va | 1), 0 for a pair Select made
    uint32_t *decl, decl_words;
    uint32_t *func, func_words;
    uint16_t decl_of, func_of;  // the records whose declaration and program it pairs (its own index: its own)
    uint8_t used;
    WlD3d8VertexShader *dev_vs; // the device's
} D3gVs;

// A simple state's method and what it sets: the version's state number (D3G_SIMPLE_FILLER: two states share the
// method, none is set; D3G_SIMPLE_EMPTY: the slot is free) and the replacement's name.
#define D3G_SIMPLE_FILLER 0xFFFFu
#define D3G_SIMPLE_EMPTY 0xFFFEu
#define D3G_SHARED 0x8000u
typedef struct D3gSimple {
    uint32_t method;
    uint16_t vrs, rs;
} D3gSimple;
#define D3G_SIMPLE_SPAN 2048u // the simple methods' quick map: every version's are within 2048 words (3223: 1887)
#define D3G_SIMPLE_NONE 0xFFu
#define D3G_SYNC_LEARN 600u // presents with no word of the inline arrays the title wrote itself before they are trusted (glue3)

typedef struct D3gGuest {
    // what every call reads and writes (wl_d3d8_guest_call), together at the start (one cache line; glue2)
    int on;
    WlD3d8Device *dev;
    uint32_t busy;              // calls running (the bridge's: a call made while another runs keeps the outer one's
                                // argv and cur_conv, and puts them back)
    const uint32_t *argv;       // the call's stack arguments' host address (a fastcall's two words less: wl_d3g_arg)
    uint8_t cur_conv;           // the call being run
    const WlD3d8Xdk *xdk;
    WlD3d8Binding bind;
    const char *const *names;   // wl_d3d8_fn_names when the xdk library is linked, else NULL
    void *arena;                // the device's memory (wl_d3d8_guest_prepare), NULL: the heap
    uint32_t arena_bytes;
    // calling: each function's convention and the bytes it pops past the return address (0xFF: absent)
    uint8_t conv[WL_D3D8_FN_COUNT];
    uint8_t pop[WL_D3D8_FN_COUNT];
    uint8_t present[WL_D3D8_FN_COUNT];
    uint8_t logged[WL_D3D8_FN_COUNT];
    uint8_t needs_dev[WL_D3D8_FN_COUNT]; // the native function needs the device (Direct3D_CreateDevice made it)
    // states: the version's number of each of the replacement's names (-1: none), the simple states'
    // methods (sorted, for Simple), and the inline arrays' shadows
    int16_t rs_ver[WL_D3D8_RS_COUNT];
    int16_t tss_ver[WL_D3D8_TSS_COUNT];
    uint32_t simple_count;
    uint32_t rs_shadow[256];
    uint32_t tss_shadow[4][64];
    uint32_t rs_n, tss_n;       // the arrays' lengths (bounded by the shadows)
    // the device as the guest sees it
    uint32_t device_va;         // the guest device object
    uint32_t back_va, depth_va; // the back buffer's and depth buffer's surface headers
    uint32_t render_target_va, z_va; // the targets set
    uint32_t back_w, back_h;
    uint32_t tex_va[4], pal_va[4];
    uint32_t stream_va[16], stream_stride[16];
    uint32_t ib_va, base_vertex;
    uint32_t vs_handle, ps_handle;
    uint32_t fence;
    uint32_t vblank_cb, swap_cb;
    uint32_t vblank_count, swap_count;
    uint32_t cb_data_va;        // D3DVBLANKDATA / D3DSWAPDATA for the callbacks
    int vblank_live;            // the runtime's vertical blanks run the callbacks (wl_d3g_dev_vblank_start)
    uint32_t swap_pending;      // presents since the last vertical blank (live: the swap callback's flip)
    int in_vblank;
    uint32_t vblanks_in_code;   // live callbacks run at a safe point inside translated code (logged at the first)
    uint32_t vblank_esp;        // the live callbacks' stack top (0: the interrupt work's; the tests set one)
    uint32_t vblanks_owed;      // vertical blanks a raised IRQL (or a callback running) held back
    uint32_t push_scratch_va, push_scratch_bytes; // where BeginPush's writes go (and are dropped)
    uint32_t visibility_index;
    // vertex shaders
    D3gVs vs[D3G_MAX_VS];
    uint32_t vs_count;
    uint16_t slot_rec[D3G_VS_SLOTS]; // the record whose program was loaded at each address (0xFFFF: none)
    // pools of guest memory for headers and shader objects (guest_res.c)
    uint32_t pool_free[4];      // a free list per size class (guest VA of the first free cell, 0: none)
    uint32_t pool_next[4], pool_end[4];
    // counters
    uint32_t unsupported;
    // the glue's tables (guest.c; "glue"): everything a state call looks up, made once at enable
    uint16_t rs_of[256];        // the version's state number -> the replacement's name (WL_D3D8_RS_COUNT: none), or'ed
                                // with D3G_SHARED where another number has the same name (never skipped as unchanged)
    uint16_t tss_of[64];
    D3gSimple simple_hash[256]; // SetRenderState_Simple's methods (open addressing, at most half full)
    volatile uint32_t *rs_arr;  // D3D__RenderState and D3D__TextureState as host memory (NULL: no array)
    volatile uint32_t *tss_arr;
    uint16_t sync_rs_lo, sync_rs_hi;   // the inline arrays' words the title writes (compared before a draw)
    uint16_t sync_tss_hi;       // a stage's words 0 .. sync_tss_hi
    uint32_t argbuf[18];        // a misaligned esp's arguments, copied
    // glue3: the state calls' quick test and the arrays trusted (guest.c)
    uint8_t sync_draws;         // 1: the arrays compared before every draw; 0: before clears and presents only
    uint8_t sync_hit;           // a compare found a word the title wrote itself (read and cleared after it)
    uint32_t sync_learn;        // presents to go before they are trusted (0: never: d3d8glue3old, or the title wrote them)
    const uint32_t *rs_cmp;     // what a quick test finds a render state's value in: rs_arr (the shadow: none)
    const uint32_t *tss_cmp[4]; // each stage's words in tss_arr (the shadow's: none)
    uint32_t simple_base, simple_span;   // SetRenderState_Simple's quick map: method (base + 4 k), k < span
    uint8_t simple_map[D3G_SIMPLE_SPAN]; // the version's number of the state method k sets (D3G_SIMPLE_NONE: no quick test)
} D3gGuest;

extern D3gGuest g_d3g;

// The i-th argument of the call being run (0-based, in the prototype's order).
static inline uint32_t wl_d3g_arg(unsigned i) {
    if (i < 2u && g_d3g.cur_conv == WL_D3D8_FASTCALL) {
        return i == 0 ? g_ecx : g_edx;
    }
    return WL_XB_LE32(g_d3g.argv[i]); // (argv: the stack's arguments, translated once per call by the bridge)
}
static inline float wl_d3g_argf(unsigned i) {
    uint32_t b = wl_d3g_arg(i);
    float f;
    __builtin_memcpy(&f, &b, 4);
    return f;
}
static inline float wl_d3g_rdf(uint32_t va) {
    return wl_xb_rdf(va);
}
// n words / floats at va into out: one translation of the address, then a load of each (a word aligned range; the
// guest's, as the title wrote it: not an access to a device)
static inline void wl_d3g_rd_words(uint32_t va, uint32_t *out, uint32_t n) {
    if ((va & 3u) == 0) {
        const uint32_t *p = (const uint32_t *)wl_xb_ptr(va);
        for (uint32_t i = 0; i < n; i++) {
            out[i] = WL_XB_LE32(p[i]);
        }
    } else {
        for (uint32_t i = 0; i < n; i++) {
            out[i] = wl_xb_rd32(va + 4u * i);
        }
    }
}
static inline void wl_d3g_rd_floats(uint32_t va, float *out, uint32_t n) {
    if ((va & 3u) == 0) {
        const uint32_t *p = (const uint32_t *)wl_xb_ptr(va);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t w = WL_XB_LE32(p[i]);
            __builtin_memcpy(&out[i], &w, 4);
        }
    } else {
        for (uint32_t i = 0; i < n; i++) {
            out[i] = wl_xb_rdf(va + 4u * i);
        }
    }
}

// 1: the function leaves immediate mode's pending draws pending (guest_dev.c); the bridge draws them before the others
extern const uint8_t wl_d3g_batch_keeps[WL_D3D8_FN_COUNT];
static inline void wl_d3g_batch_put(WlD3d8Fn fn) {
    if (g_d3g.dev != NULL && !wl_d3g_batch_keeps[fn]) {
        wl_d3d8_batch_flush(g_d3g.dev);
    }
}

// A native function: returns eax.
typedef uint32_t (*D3gFn)(WlD3d8Fn fn);

// Logs `what` once per function ("d3d8: <name> <what>"), counting it as unsupported.
void wl_d3g_log_once(WlD3d8Fn fn, const char *what);
const char *wl_d3g_name(WlD3d8Fn fn);

// The inline arrays brought into the device: before a draw (nothing once they are trusted: guest.c, glue3) ...
void wl_d3g_sync_arrays(void);
static inline void wl_d3g_sync(void) {
    if (g_d3g.sync_draws) {
        wl_d3g_sync_arrays();
    }
}
// ... and before a clear (present 0) or a present (1): always; the presents count towards the trust.
void wl_d3g_sync_frame(int present);
// The bridge's ways made again (glue4): Direct3D_CreateDevice's, once the device is made (none before it).
void wl_d3g_ways_follow(void);
// A render state / texture-stage state by the version's number: the device, the guest array and its shadow.
void wl_d3g_set_rs_ver(uint32_t vrs, uint32_t value);
void wl_d3g_set_tss_ver(uint32_t stage, uint32_t vtss, uint32_t value);
// By the replacement's name (nothing when the version lacks the state, but the device is still told).
void wl_d3g_set_rs(WlD3d8Rs rs, uint32_t value);
// n of them (names[i] to values[i]): what a pixel shader's definition sets
void wl_d3g_set_rs_names(const WlD3d8Rs *names, const uint32_t *values, uint32_t n);
// After the device is made: the arrays and the shadows take the device's values.
void wl_d3g_states_from_device(void);

// The simple state a push-buffer method sets (the version's number), -1 when none or when two share it.
int wl_d3g_simple_state(uint32_t method);
// The replacement on with a given table (wl_d3d8_guest_enable picks it by the binding's build; the tests pass
// their own), and off again (the device destroyed, the records dropped).
int wl_d3g_enable_xdk(const WlD3d8Binding *binding, const WlD3d8Xdk *xdk, const char *const *names);
void wl_d3g_disable(void);

// ---- guest_res.c ----
// Guest memory for headers and small objects (zeroed, 16-byte aligned, in the contiguous window); 0 when out.
uint32_t wl_d3g_alloc(uint32_t bytes);
void wl_d3g_free(uint32_t va, uint32_t bytes);
// Contiguous data (zeroed, page aligned); the physical address, or 0xFFFFFFFF when out.
uint32_t wl_d3g_alloc_data(uint32_t bytes);
// The virtual address of a resource's Data (physical, or already virtual).
static inline uint32_t wl_d3g_data_va(uint32_t data) {
    return data >= WL_XB_WINDOW ? data : (data | WL_XB_WINDOW);
}
// A texture or surface header as the device's image (palette from the stage's palette when P8).
void wl_d3g_image(uint32_t header_va, uint32_t palette_va, WlD3d8Image *out);
// A surface header for w x h of a D3DFORMAT, its data allocated (0 when out of memory).
uint32_t wl_d3g_make_surface(uint32_t w, uint32_t h, uint32_t d3dfmt, uint32_t *data_bytes);
void wl_d3g_res_reset(void);
extern const D3gFn wl_d3g_res_fns[WL_D3D8_FN_COUNT];

// ---- guest_dev.c ----
extern const D3gFn wl_d3g_dev_fns[WL_D3D8_FN_COUNT];
// 1 for the functions here that run before Direct3D_CreateDevice made the device.
int wl_d3g_dev_free_fn(WlD3d8Fn fn);
void wl_d3g_dev_reset(void);
// The runtime's vertical blank runs the title's vblank and swap callbacks from now on (a run's boot; the tests
// leave it off: then a present and BlockUntilVerticalBlank run them themselves). 0, or a negative WlResult.
int wl_d3g_dev_vblank_start(void);
// What the runtime's vertical-blank hook does (the tests: a vertical blank at a safe point).
void wl_d3g_dev_vblank_run(void);
// A resource whose last reference the title's own (inlined) Release dropped: freed as the glue's Release frees it
// (guest_res.c; LTCG titles' DestroyResource, guest_ltcg.c). true: D3D's code in the title made its header (its own
// XMemAlloc): the title's own DestroyResource is the one to free it.
bool wl_d3g_res_destroy(uint32_t va);
// LTCG titles (guest_ltcg.c): the inlined push-buffer writes read back; the device made (the scratch, put/threshold)
void wl_d3g_ltcg_flush(void);
void wl_d3g_ltcg_device_made(void);
void wl_d3g_ltcg_device_sync(void); // (the device structure's render target and buffers, as the device's)
#if !defined(__wii__)
void wl_d3g_ltcg_calls_report(uint32_t presents); // (WL_XB_D3D8_CALLS, the host's diagnostic)
#endif

// ---- guest_sb.c ----
// The state blocks' functions (Begin/End/Create/Capture/Apply/DeleteStateBlock), and all blocks dropped.
extern const D3gFn wl_d3g_sb_fns[WL_D3D8_FN_COUNT];
void wl_d3g_sb_reset(void);

// ---- guest_sb.c ----
// The state blocks' functions (Begin/End/Create/Capture/Apply/DeleteStateBlock), and all blocks dropped.
extern const D3gFn wl_d3g_sb_fns[WL_D3D8_FN_COUNT];
void wl_d3g_sb_reset(void);

// the pixel shader program SetPixelShaderProgram set last (its D3DPIXELSHADERDEF's address; 0 after
// SetPixelShader): a state block keeps it as its pixel shader entry (guest_sb.c)
extern uint32_t wl_d3g_ps_program_va;
void wl_d3g_ltcg_vblank(void); // the device's vertical-blank event set (each vertical blank)
// headers D3D's code in the title made (XMemAlloc) that the glue's Release left, as it has no XMemFree
uint32_t wl_d3g_res_title_headers(void);
// a pixel container's width and height from its header (0 x 0: none)
void wl_d3g_res_dims(uint32_t va, uint32_t *w, uint32_t *h);
// `va` is a header D3D's code in the title made (D3DCREATED, not from the glue's pools): an LTCG title's
// Release of it runs the title's own Release (guest_ltcg.c), whose DestroyResource gives it back
bool wl_d3g_res_title_made(uint32_t va);
// true for an LTCG title (unless "d3d8ltcgsyncold"): the inline arrays compared whole before a draw, the
// complex states too, as its own code (the setters the matcher left unbound) writes them (guest_ltcg.c)
bool wl_d3g_ltcg_sync_all(void);
// an LTCG title's transforms in its device structure (guest_ltcg.c): a transform the glue sets written there
// too, and before a draw the ones its inlined SetTransform wrote taken
void wl_d3g_ltcg_transform_set(uint32_t ts, const float m[16]);
void wl_d3g_ltcg_transforms_sync(void);
// a pixel container's first level (its header at va): width, height, pitch, bits per texel, linear or
// not (swizzled, compressed); returns its bytes (guest_res.c)
uint32_t wl_d3g_res_level0(uint32_t va, uint32_t *w, uint32_t *h, uint32_t *pitch, uint32_t *bits, int *linear);
// the device's viewport written into an LTCG title's device structure (+0xEE0, 5849), where its inlined
// GetViewport reads it (guest_ltcg.c; off with "d3d8ltcgviewold")
void wl_d3g_ltcg_viewport_sync(void);
// an LTCG title's materials in its device structure (guest_ltcg.c): a material the glue sets written there
// too (back: the back material), and before a draw the ones its inlined SetMaterial wrote taken
void wl_d3g_ltcg_material_set(bool back, const float v[17]);
void wl_d3g_ltcg_materials_sync(void);

#ifdef __cplusplus
}
#endif

#endif
