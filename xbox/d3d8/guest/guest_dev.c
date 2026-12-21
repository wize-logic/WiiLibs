// SPDX-License-Identifier: MIT
// xbox/d3d8/guest: the device as a title sees it. Direct3D_CreateDevice makes the replacement's device
// (d3d8.h) and a guest object for D3D__pDevice, the back buffer's and depth buffer's surface headers; the
// rest turn their arguments (guest pointers to D3DMATRIX, D3DVIEWPORT8, resource headers, shader tokens)
// into the device's calls. Every draw, clear and present first brings the inline state arrays in.
//
// The GPU's asynchrony is gone: the device has done a call's work when it returns, so fences are never
// pending, resources never busy, and a callback InsertCallback asks for runs at once. In a run the vertical-blank
// callback runs at the runtime's vertical blanks and the swap callback at the first after a present (tests: both
// at each present). The push-buffer API (recorded command buffers, BeginPush's direct
// writes) is not supported: logged once each, BeginPush's writes go to a scratch area and are dropped.
#include "xbox/d3d8/guest/guest_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(__wii__)
#include <time.h>
#endif

#include "xbox/d3d8/device/device.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/gx_fallback.h"
#include "xbox/runtime/devices.h"
#include "xbox/runtime/irq.h"
#include "xbox/runtime/page_census.h"
#include "xbox/runtime/thread.h"

#define VS_MAGIC 0x38485356u // "VSH8": a vertex shader's guest object
#define PS_MAGIC 0x38485350u // "PSH8": a pixel shader's guest object
#define PS_DEF_WORDS 60u     // D3DPIXELSHADERDEF (XDK D3D8Types.h): 60 DWORDs
#define DEVICE_OBJECT_BYTES 0x1000u
// An LTCG title's device structure at least (5849's CDevice is 0x24A0 bytes: its CreateDevice zeroes 0x928 words)
#define D3G_LTCG_DEVICE_BYTES 0x2800u
#define PUSH_SCRATCH_BYTES 0x40000u

// The off switch of the device's retire (device.h wl_d3d8_set_retire): the boot's ("d3d8retireold" in the title
// folder, WL_XB_D3D8RETIREOLD=1 on the host), before the title makes its device
static bool g_retire_old;
// ... and a texture's copy made again may take an address one of its earlier copies had (the title folder's
// "d3d8sameaddr", WL_XB_D3D8SAMEADDR=1 on the host: the way before)
static bool g_same_address;
// ... and vertex programs the way before ("d3d8vshold", WL_XB_D3D8VSHOLD=1: device.h wl_d3d8_set_vsh_old)
static bool g_vsh_old;
// ... and a program's GX vertices the way before ("d3d8vsh2old", WL_XB_D3D8VSH2OLD=1: device.h wl_d3d8_set_vsh2_old)
static bool g_vsh2_old;
// ... and the vertex buffers' arrays' budget in KB ("d3d8vbcacheold": 0, none; "d3d8vbcachekb": device.h
// wl_d3d8_set_vbcache; 0xFFFFFFFF: the device's default)
static uint32_t g_vbcache_kb = 0xFFFFFFFFu;
// ... and the vertex buffers' converted inputs' budget in KB ("d3d8fetchcacheold": 0, none; "d3d8fetchcachekb":
// device.h wl_d3d8_set_fetchcache; 0xFFFFFFFF: the device's default)
static uint32_t g_fetchcache_kb = 0xFFFFFFFFu;
// ... and the runtime's vertex arena, which its model does not take when the replacement is on (the device's
// WlD3d8Config.vertex_arena: wl_d3d8_guest_vertex_arena)
static void *g_vertex_arena;
static uint32_t g_vertex_arena_bytes;
// ... and a skinned program's position the processor's ("d3d8skinold", WL_XB_D3D8SKINOLD=1: device.h wl_d3d8_set_skin_old)
static bool g_skin_old;
// ... and the per-vertex outputs the way before vsh3 ("d3d8vsh3old", WL_XB_D3D8VSH3OLD=1: device.h wl_d3d8_set_vsh3_old)
static bool g_vsh3_old;
// ... and a program's colour 0 the processor's, as before GX's lighting made it (skinlight: "d3d8lightold",
// WL_XB_D3D8LIGHTOLD=1: device.h wl_d3d8_set_light_old)
static bool g_light_old;
// ... and a program's position plan made at each draw, as before plans were kept (plan: "d3d8planold",
// WL_XB_D3D8PLANOLD=1: device.h wl_d3d8_set_plan_old)
static bool g_plan_old;

// ... and the vertical blank's callbacks run on the interrupted thread's stack at g_esp (the title folder's
// "d3d8vblankold", WL_XB_D3D8VBLANKOLD=1 on the host: the way before, which overwrote a translated function's live
// stack: live_vblank)
static bool g_vblank_old;

void wl_d3d8_guest_retire_old(void) {
    g_retire_old = true;
}
void wl_d3d8_guest_vblank_old(void) {
    g_vblank_old = true;
}
void wl_d3d8_guest_same_address(void) {
    g_same_address = true;
}
void wl_d3d8_guest_fetch_old(void) {
    wl_d3d8_set_fetch_old(true); // (every device's: device.h)
}
void wl_d3d8_guest_vsh_old(void) {
    g_vsh_old = true;
}
void wl_d3d8_guest_batch_old(void) {
    wl_d3d8_set_batch_old(true); // (every device's: device.h)
}
void wl_d3d8_guest_draw_old(void) {
    wl_d3d8_set_draw_old(true); // (every device's: device.h)
}
void wl_d3d8_guest_vsh2_old(void) {
    g_vsh2_old = true;
}
void wl_d3d8_guest_vbcache(uint32_t kb) {
    g_vbcache_kb = kb;
}
void wl_d3d8_guest_vertex_arena(void *arena, uint32_t bytes) {
    g_vertex_arena = arena;
    g_vertex_arena_bytes = arena != NULL ? bytes : 0u;
}
void wl_d3d8_guest_skin_old(void) {
    g_skin_old = true;
}
void wl_d3d8_guest_overlap_old(void) {
    wl_d3d8_set_overlap_old(true); // (every device's: device.h, "d3d8overlapold")
}
void wl_d3d8_guest_vsh3_old(void) {
    g_vsh3_old = true;
}

static void *mem_ptr(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx;
    if (bytes == 0) {
        return wl_xb_ptr(va);
    }
    return wl_xb_range_ok(va, bytes) ? wl_xb_ptr(va) : NULL;
}

// The guest-physical address of [va, va + bytes) when it is one physical range (a window VA always; a user VA
// when its pages are consecutive), for the write watch, which is kept by physical page
static bool phys_range(uint32_t va, uint32_t bytes, uint32_t *phys) {
    uint32_t p, last;
    if (bytes == 0 || va + (bytes - 1u) < va || !wl_xb_va_to_phys(va, &p) || !wl_xb_va_to_phys(va + (bytes - 1u), &last) ||
        last - p != bytes - 1u) {
        return false;
    }
    if (va < WL_XB_USER_LIMIT) {
        // (a user VA: each page of it where the first says)
        for (uint32_t page = (va | (WL_XB_PAGE - 1u)) + 1u; page - va < bytes; page += WL_XB_PAGE) {
            uint32_t q;
            if (!wl_xb_va_to_phys(page, &q) || q != p + (page - va)) {
                return false;
            }
        }
    }
    *phys = p;
    return true;
}

// The runtime's write watch (xbox/runtime/mem.h) over a texture's bytes: 0 (none) where the guest is not paged
static uint32_t mem_watch(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx;
    uint32_t phys;
    return phys_range(va, bytes, &phys) ? wl_xb_phys_watch(phys, bytes) : 0u;
}

// A texture's bytes converted (the paging's converted pages, xbox/runtime/mem.h; the page census's "tex" class)
static void mem_converted(void *ctx, uint32_t va, uint32_t bytes) {
    (void)ctx;
    uint32_t phys;
    if (phys_range(va, bytes, &phys)) {
        wl_xb_census_phys(phys, bytes, WL_XB_CU_TEX);
        wl_xb_phys_converted(phys, bytes);
    }
}

static bool g_psh3_old; // wl_d3d8_guest_psh3_old: a window VA's look by phys_range and wl_xb_phys_written, as before

static bool mem_written(void *ctx, uint32_t va, uint32_t bytes, uint32_t stamp) {
    (void)ctx;
    uint32_t phys;
    if (va >= WL_XB_USER_LIMIT && !g_psh3_old) {
        return wl_xb_window_written(va, bytes, stamp); // (the same answer in one call: a texture's every draw)
    }
    return !phys_range(va, bytes, &phys) || wl_xb_phys_written(phys, bytes, stamp);
}

// watchask: the same answer, kept while the watch's generation stays (*kept: mem.h wl_xb_window_written_kept)
static bool g_watchask_old; // wl_d3d8_guest_watchask_old: every use asks the watch again, as before
static bool mem_written_kept(void *ctx, uint32_t va, uint32_t bytes, uint32_t stamp, uint32_t *kept, uint32_t *bits) {
    (void)ctx;
    uint32_t phys;
    *kept = *bits = 0;
    if (va >= WL_XB_USER_LIMIT && !g_psh3_old) {
        return wl_xb_window_written_kept(va, bytes, stamp, kept, bits);
    }
    return !phys_range(va, bytes, &phys) || wl_xb_phys_written_kept(phys, bytes, stamp, kept, bits);
}

static float rdf(uint32_t va) {
    return wl_xb_rdf(va);
}
static void read_floats(uint32_t va, float *out, uint32_t n) {
    wl_d3g_rd_floats(va, out, n);
}

// ---- The device ---------------------------------------------------------------------------------------------

// A render target's format: the linear form of a swizzled colour or depth format (the Xbox's back buffers
// and depth buffers are linear).
static uint32_t linear_target(uint32_t fmt) {
    switch (fmt) {
    case 0x02: return 0x10; // A1R5G5B5
    case 0x03: return 0x1C; // X1R5G5B5
    case 0x05: return 0x11; // R5G6B5
    case 0x06: return 0x12; // A8R8G8B8
    case 0x07: return 0x1E; // X8R8G8B8
    case 0x2A: return 0x2E; // D24S8
    case 0x2B: return 0x2F; // F24S8
    case 0x2C: return 0x30; // D16
    case 0x2D: return 0x31; // F16
    default: return fmt;
    }
}

// Direct3D_CreateDevice(Adapter, DeviceType, hFocusWindow, BehaviorFlags, pPresentationParameters,
// ppReturnedDeviceInterface). D3DPRESENT_PARAMETERS: BackBufferWidth 0, BackBufferHeight 4, BackBufferFormat 8,
// BackBufferCount 12, MultiSampleType 16, SwapEffect 20, hDeviceWindow 24, Windowed 28,
// EnableAutoDepthStencil 32, AutoDepthStencilFormat 36, Flags 40 (D3DPRESENTFLAG_WIDESCREEN 0x10).
static uint32_t f_create_device(WlD3d8Fn fn) {
    (void)fn;
    uint32_t pp = wl_d3g_arg(4), out = wl_d3g_arg(5);
    if (g_d3g.dev != NULL) { // a second CreateDevice gets the same device, as on the Xbox
        if (out != 0) {
            wl_xb_wr32(out, g_d3g.device_va);
        }
        return D3G_S_OK;
    }
    WlD3d8Config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.mem.ptr = mem_ptr;
    // (a texture's bytes checked through the write watch at every use; WL_XB_D3D8NOWATCH=1 on the host: hashed at its
    // first use in each frame and at every use for a while after they changed, as without a frame limit)
#if !defined(__wii__)
    const char *nowatch = getenv("WL_XB_D3D8NOWATCH");
    if (nowatch == NULL || nowatch[0] == '\0' || nowatch[0] == '0')
#endif
    {
        cfg.mem.watch = mem_watch;
        cfg.mem.written = mem_written;
        cfg.mem.gen = g_watchask_old ? NULL : wl_xb_watch_gen(); // (NULL: nothing kept, every use asks)
        cfg.mem.written_kept = cfg.mem.gen != NULL ? mem_written_kept : NULL;
        cfg.mem.converted = mem_converted;
    }
    cfg.arena = g_d3g.arena; // (the runtime's textures' arena: wl_d3d8_guest_prepare)
    cfg.arena_bytes = g_d3g.arena_bytes;
    cfg.vertex_arena = g_vertex_arena; // (the runtime's vertex arena: wl_d3d8_guest_vertex_arena)
    cfg.vertex_arena_bytes = g_vertex_arena_bytes;
    uint32_t autodepth = 0, depth_fmt = 0;
    if (pp != 0) {
        cfg.width = wl_xb_rd32(pp + 0u);
        cfg.height = wl_xb_rd32(pp + 4u);
        cfg.back_format = wl_xb_rd32(pp + 8u);
        autodepth = wl_xb_rd32(pp + 32u);
        depth_fmt = wl_xb_rd32(pp + 36u);
        cfg.widescreen = (wl_xb_rd32(pp + 40u) & 0x10u) != 0;
    }
    if (cfg.width == 0 || cfg.height == 0) {
        cfg.width = 640;
        cfg.height = 480;
    }
    if (cfg.back_format == 0) {
        cfg.back_format = 0x07; // X8R8G8B8
    }
    if (autodepth == 0) {
        cfg.depth_format = 0xFFFFFFFFu;
    } else {
        cfg.depth_format = depth_fmt != 0 ? depth_fmt : 0x2A; // D24S8
    }
    WlResult r = wl_d3d8_create(&cfg, &g_d3g.dev);
    if (r != WL_OK || g_d3g.dev == NULL) {
        WL_LOG_E(D3G_TAG, "the device cannot be made (%d)", (int)r);
        g_d3g.dev = NULL;
        return 0x80004005u; // E_FAIL
    }
    if (g_retire_old) {
        // (memory GX may still read retired until GX is past it, the device's memory.c; the way before, GX waited for
        // before it is given back: wl_d3d8_guest_retire_old)
        wl_d3d8_set_retire(g_d3g.dev, false);
        WL_LOG_I(D3G_TAG, "memory GX may read given back after a wait for GX (d3d8retireold)");
    }
    if (g_same_address) {
        // (a texture's copy made again kept from its earlier copies' addresses for a while, the device's memory.c;
        // the way before: any free piece, the last copy's among them: wl_d3d8_guest_same_address)
        wl_d3d8_set_new_address(g_d3g.dev, false);
        WL_LOG_I(D3G_TAG, "a texture made again may take an earlier copy's address (d3d8sameaddr)");
    }
    if (g_vsh_old) {
        wl_d3d8_set_vsh_old(g_d3g.dev, true); // (wl_d3d8_guest_vsh_old)
        WL_LOG_I(D3G_TAG, "vertex programs interpreted, every output, the position the processor's (d3d8vshold)");
    }
    if (g_vsh2_old) {
        wl_d3d8_set_vsh2_old(g_d3g.dev, true); // (wl_d3d8_guest_vsh2_old)
        WL_LOG_I(D3G_TAG, "a program's GX vertices through the processor's vertices, every coordinate its (d3d8vsh2old)");
    }
    if (g_vbcache_kb != 0xFFFFFFFFu) {
        wl_d3d8_set_vbcache(g_d3g.dev, g_vbcache_kb); // (wl_d3d8_guest_vbcache: logged by the device)
}
    if (g_skin_old) {
        wl_d3d8_set_skin_old(g_d3g.dev, true); // (wl_d3d8_guest_skin_old)
        WL_LOG_I(D3G_TAG, "a skinned program's position the processor's (d3d8skinold)");
    }
    if (g_vsh3_old) {
        wl_d3d8_set_vsh3_old(g_d3g.dev, true); // (wl_d3d8_guest_vsh3_old)
        WL_LOG_I(D3G_TAG, "a program's per-vertex outputs made the way before (d3d8vsh3old)");
    }
    if (g_light_old) {
        wl_d3d8_set_light_old(g_d3g.dev, true); // (wl_d3d8_guest_light_old)
        WL_LOG_I(D3G_TAG, "a program's colour 0 the processor's, not GX's lighting (d3d8lightold)");
    }
    if (g_fetchcache_kb != 0xFFFFFFFFu) {
        wl_d3d8_set_fetchcache(g_d3g.dev, g_fetchcache_kb); // (wl_d3d8_guest_fetchcache: logged by the device)
    }
    if (g_plan_old) {
        wl_d3d8_set_plan_old(g_d3g.dev, true); // (wl_d3d8_guest_plan_old)
        WL_LOG_I(D3G_TAG, "a program's position plan made at each draw, none kept (d3d8planold)");
    }
    g_d3g.back_w = cfg.width;
    g_d3g.back_h = cfg.height;
    // (an LTCG title's inlined code reads the device structure itself: its binding's size, zeroed; at least
    // D3G_LTCG_DEVICE_BYTES, for a binding made when the match's size was 5849's CDevice too small: Burnout 3's
    // inlined code reads its +0x240C and +0x2478, from what lay past the object)
    uint32_t dev_bytes = g_d3g.bind.device_bytes > DEVICE_OBJECT_BYTES ? g_d3g.bind.device_bytes : DEVICE_OBJECT_BYTES;
    if ((g_d3g.bind.flags & WL_D3D8_BIND_LTCG) != 0 && dev_bytes < D3G_LTCG_DEVICE_BYTES) {
        dev_bytes = D3G_LTCG_DEVICE_BYTES;
    }
    g_d3g.device_va =wl_d3g_alloc(dev_bytes);
    if (dev_bytes != DEVICE_OBJECT_BYTES && g_d3g.device_va != 0) {
        wl_xb_fill(g_d3g.device_va, 0, dev_bytes);
    }
    g_d3g.back_va = wl_d3g_make_surface(cfg.width, cfg.height, linear_target(cfg.back_format), NULL);
    g_d3g.depth_va = autodepth != 0 ? wl_d3g_make_surface(cfg.width, cfg.height, linear_target(cfg.depth_format), NULL) : 0;
    g_d3g.render_target_va = g_d3g.back_va;
    g_d3g.z_va = g_d3g.depth_va;
    {
        // (a texture over the back buffer's memory reads the picture drawn so far: the device's target.c)
        WlD3d8Image back;
        wl_d3g_image(g_d3g.back_va, 0, &back);
        wl_d3d8_set_back_buffer(g_d3g.dev, &back);
    }
    uint32_t scratch = wl_d3g_alloc_data(PUSH_SCRATCH_BYTES);
    g_d3g.push_scratch_va = scratch != 0xFFFFFFFFu ? (scratch | WL_XB_WINDOW) : 0;
    g_d3g.push_scratch_bytes = scratch != 0xFFFFFFFFu ? PUSH_SCRATCH_BYTES : 0;
    g_d3g.cb_data_va = wl_d3g_alloc(32u);
    for (uint32_t i = 0; i < D3G_VS_SLOTS; i++) {
        g_d3g.slot_rec[i] = 0xFFFFu;
    }
    if (g_d3g.bind.device_va != 0) {
        wl_xb_wr32(g_d3g.bind.device_va, g_d3g.device_va);
    }
    if (g_d3g.bind.index_data_va != 0) {
        wl_xb_wr32(g_d3g.bind.index_data_va, 0);
    }
    if ((g_d3g.bind.flags & WL_D3D8_BIND_LTCG) != 0) {
        wl_d3g_ltcg_device_made();
    }
    wl_d3g_states_from_device();
#if !defined(__wii__)
    {
        // (a diagnostic, the host's: WL_XB_D3D8_TRACE=<frame>:<draws> logs that many draws from that frame on)
        const char *t = getenv("WL_XB_D3D8_TRACE");
        // (:<first>-<last> after them: those draws of the frame not drawn)
        unsigned frame = 0, draws = 0, first = 0, last = 0;
        int got = t != NULL ? sscanf(t, "%u:%u:%u-%u", &frame, &draws, &first, &last) : 0;
        if (got >= 2) {
            wl_d3d8_trace(g_d3g.dev, frame, draws);
        }
        if (got == 4) {
            wl_d3d8_trace_skip(g_d3g.dev, first, last);
        }
        // (WL_XB_D3D8_SKIP=<first>-<last>: those draws of every frame not drawn, to see which draws make what)
        t = getenv("WL_XB_D3D8_SKIP");
        if (t != NULL && sscanf(t, "%u-%u", &first, &last) == 2 && first != 0 && last >= first) {
            wl_d3d8_trace_skip(g_d3g.dev, first | 0x80000000u, last);
        }
    }
#endif
    if (out != 0) {
        wl_xb_wr32(out, g_d3g.device_va);
    }
    WL_LOG_I(D3G_TAG, "device %ux%u, back buffer format 0x%02x, depth %s%s (guest object 0x%08x)", cfg.width,
             cfg.height, (unsigned)cfg.back_format, autodepth ? "on" : "off", cfg.widescreen ? ", 16:9" : "",
             (unsigned)g_d3g.device_va);
    wl_d3g_ways_follow(); // (glue4: the bridge's lean ways from now on)
    return D3G_S_OK;
}

static uint32_t f_one(WlD3d8Fn fn) { // D3DDevice_AddRef / Release: the device lives as long as the run
    (void)fn;
    return 1;
}
static uint32_t f_nop(WlD3d8Fn fn) { // nothing to do: the device is never behind, no display filters
    (void)fn;
    return 0;
}

// GetDisplayMode(pMode), Direct3D_GetAdapterDisplayMode(Adapter, pMode): D3DDISPLAYMODE Width, Height,
// RefreshRate, Flags, Format
static uint32_t f_display_mode(WlD3d8Fn fn) {
    uint32_t p = wl_d3g_arg(fn == WL_D3D8_FN_Direct3D_GetAdapterDisplayMode ? 1u : 0u);
    if (p != 0) {
        wl_xb_wr32(p + 0u, g_d3g.back_w != 0 ? g_d3g.back_w : 640u);
        wl_xb_wr32(p + 4u, g_d3g.back_h != 0 ? g_d3g.back_h : 480u);
        wl_xb_wr32(p + 8u, 60u);
        wl_xb_wr32(p + 12u, 0x20u); // D3DPRESENTFLAG_INTERLACED
        wl_xb_wr32(p + 16u, 0x1Eu); // LIN_X8R8G8B8
    }
    return 0;
}

// the adapter's modes. Direct3D_GetAdapterModeCount(Adapter) -> the number of modes (0 for an adapter
// other than D3DADAPTER_DEFAULT); Direct3D_EnumAdapterModes(Adapter ignored, Mode, pMode) -> D3D_OK with the mode,
// or D3DERR_INVALIDCALL with pMode zeroed for a Mode out of range (the XDK's IDirect3D8 pages). The modes are what
// the kernel's dashboard settings allow (hal.c: an NTSC-M SDTV pack, XC_VIDEO_FLAGS 0: no widescreen, no 480p):
// 640x480 and 720x480, interlaced, 60 Hz, in each of the four display formats (LIN_A8R8G8B8, LIN_X8R8G8B8,
// LIN_R5G6B5, LIN_X1R5G5B5).
static const uint16_t k_mode_size[][2] = {{640u, 480u}, {720u, 480u}};
static const uint8_t k_mode_format[] = {0x12u, 0x1Eu, 0x11u, 0x1Cu};
enum { D3G_MODE_COUNT = (int)(sizeof k_mode_size / sizeof k_mode_size[0] * sizeof k_mode_format) };
// the modes as the XDK's D3D (5849's EnumAdapterModes) lists them for that AV pack (an NTSC-M
// standard pack, 60 Hz, no user flags): its six SDTV modes, each in four formats in its order (mode = size * 4 +
// format). Flags: INTERLACED 0x20, FIELD 0x80 (with INTERLACED), 10X11PIXELASPECTRATIO 0x100. RenderWare's driver
// (Burnout 3's) opens only when a listed mode has the flags it asks for exactly (640x480 0x120). As before: jsrf's
// eight (the title folder's "d3d8modesold", WL_XB_D3D8MODESOLD=1: an off switch).
static const uint16_t k_mode_xdk[][3] = {{640u, 480u, 0x20u}, {720u, 480u, 0x20u},  {640u, 240u, 0xA0u},
                                         {720u, 240u, 0xA0u}, {640u, 480u, 0x120u}, {640u, 240u, 0x1A0u}};
static const uint8_t k_mode_xdk_format[] = {0x1Eu, 0x11u, 0x1Cu, 0x12u}; // LIN_X8R8G8B8, R5G6B5, X1R5G5B5, A8R8G8B8
enum { D3G_MODE_XDK_COUNT = (int)(sizeof k_mode_xdk / sizeof k_mode_xdk[0] * sizeof k_mode_xdk_format) };
static bool g_modes_old;
void wl_d3d8_guest_modes_old(void) {
    g_modes_old = true;
}

static uint32_t f_adapter_mode_count(WlD3d8Fn fn) { // (Adapter)
    (void)fn;
    return wl_d3g_arg(0) != 0 ? 0u : g_modes_old ? (uint32_t)D3G_MODE_COUNT : (uint32_t)D3G_MODE_XDK_COUNT;
}
static uint32_t f_enum_adapter_modes(WlD3d8Fn fn) { // (Adapter, Mode, pMode)
    (void)fn;
    uint32_t mode = wl_d3g_arg(1), p = wl_d3g_arg(2);
    if (p == 0) {
        return D3G_E_INVALIDCALL;
    }
    if (mode >= (uint32_t)(g_modes_old ? D3G_MODE_COUNT : D3G_MODE_XDK_COUNT)) {
        for (uint32_t i = 0; i < 20u; i += 4u) {
            wl_xb_wr32(p + i, 0);
        }
        return D3G_E_INVALIDCALL;
    }
    if (!g_modes_old) {
        const uint16_t *m = k_mode_xdk[mode / (uint32_t)sizeof k_mode_xdk_format];
        wl_xb_wr32(p + 0u, m[0]);
        wl_xb_wr32(p + 4u, m[1]);
        wl_xb_wr32(p + 8u, 60u);
        wl_xb_wr32(p + 12u, m[2]);
        wl_xb_wr32(p + 16u, k_mode_xdk_format[mode % (uint32_t)sizeof k_mode_xdk_format]);
        return 0;
    }
    uint32_t size = mode / (uint32_t)sizeof k_mode_format, format = mode % (uint32_t)sizeof k_mode_format;
    wl_xb_wr32(p + 0u, k_mode_size[size][0]);
    wl_xb_wr32(p + 4u, k_mode_size[size][1]);
    wl_xb_wr32(p + 8u, 60u);
    wl_xb_wr32(p + 12u, 0x20u); // D3DPRESENTFLAG_INTERLACED
    wl_xb_wr32(p + 16u, k_mode_format[format]);
    return 0;
}

// the tiles. SetTile(Index, pTile) / GetTile(Index, pTile): D3DTILE Flags, pMemory, Size, Pitch, ZStartTag,
// ZOffset; D3DTILE_MAXTILES 8; a NULL pTile or pMemory disables the tile, GetTile's pMemory is then NULL (the XDK's
// IDirect3DDevice8 pages). The processor sees tiled memory linearly through the tile, so the replacement's surfaces
// (never tiled) are the same either way: the tiles are kept only to be read back.
enum { D3G_TILES = 8, D3G_TILE_WORDS = 6 };
static uint32_t s_tiles[D3G_TILES][D3G_TILE_WORDS];

static uint32_t f_set_tile(WlD3d8Fn fn) { // (Index, pTile)
    (void)fn;
    uint32_t i = wl_d3g_arg(0), p = wl_d3g_arg(1);
    if (i >= (uint32_t)D3G_TILES) {
        return D3G_E_INVALIDCALL;
    }
    for (uint32_t w = 0; w < (uint32_t)D3G_TILE_WORDS; w++) {
        s_tiles[i][w] = p != 0 ? wl_xb_rd32(p + 4u * w) : 0u;
    }
    if (s_tiles[i][1] == 0) {
        memset(s_tiles[i], 0, sizeof s_tiles[i]);
    }
    return 0;
}
static uint32_t f_get_tile(WlD3d8Fn fn) { // (Index, pTile)
    (void)fn;
    uint32_t i = wl_d3g_arg(0), p = wl_d3g_arg(1);
    if (i >= (uint32_t)D3G_TILES || p == 0) {
        return D3G_E_INVALIDCALL;
    }
    for (uint32_t w = 0; w < (uint32_t)D3G_TILE_WORDS; w++) {
        wl_xb_wr32(p + 4u * w, s_tiles[i][w]);
    }
    return 0;
}

// SetPixelShaderConstant(Register,
// pConstantData, ConstantCount): each float4 as a D3DCOLOR (clamped, A from w) into the stages' constants the set
// program maps the register to (its PSC0Mapping, PSC1Mapping: a nibble per stage) and the final combiner's
// (PSFinalCombinerConstants' low two nibbles), as the XDK's does (D3D8Types.h D3DPIXELSHADERDEF: "These mappings are
// only used in SetPixelShaderConstant()")
static uint32_t ps_color(const float v[4]) {
    uint32_t c = 0;
    static const unsigned shift[4] = {16u, 8u, 0u, 24u};
    for (unsigned i = 0; i < 4u; i++) {
        float f = v[i] < 0.0f ? 0.0f : v[i] > 1.0f ? 1.0f : v[i];
        c |= (uint32_t)(f * 255.0f + 0.5f) << shift[i];
    }
    return c;
}
// the D3DPIXELSHADERDEF a pixel shader handle stands for: the glue's own object's copy (CreatePixelShader
// bound), else the handle Direct3D's own CreatePixelShader made, when the title's code made it (an LTCG title:
// Burnout 3's CreatePixelShader is its own): XDK 5849's SetPixelShader reads the definition through the handle's
// third word (Handle->pPSDef: [Handle + 8]) and copies its first 57 words to the pixel shader's render states.
// 0 for none or for one that does not read as either. Switch d3d8pshandleold: the glue's objects alone, as before.
static int s_ps_handle_old; // (d3d8pshandleold, at the file's end)
static uint32_t ps_def_of(uint32_t h) {
    if (h == 0 || !wl_xb_range_ok(h, 12u)) {
        return 0;
    }
    if (wl_xb_rd32(h) == PS_MAGIC) {
        return wl_xb_range_ok(h, 16u + 4u * PS_DEF_WORDS) ? h + 16u : 0;
    }
    uint32_t def = s_ps_handle_old ? 0 : wl_xb_rd32(h + 8u);
    return def != 0 && wl_xb_range_ok(def, 4u * PS_DEF_WORDS) ? def : 0;
}
static uint32_t f_set_ps_constant(WlD3d8Fn fn) {
    (void)fn;
    uint32_t reg = wl_d3g_arg(0), p = wl_d3g_arg(1), n = wl_d3g_arg(2), def = ps_def_of(g_d3g.ps_handle);
    if (p == 0 || n == 0 || n > 16u || reg >= 16u || def == 0 || !wl_xb_range_ok(p, 16u * n)) {
        return 0;
    }
    uint32_t m0 = wl_xb_rd32(def + 4u * 57u), m1 = wl_xb_rd32(def + 4u * 58u);
    uint32_t fc = wl_xb_rd32(def + 4u * 59u);
    for (uint32_t i = 0; i < n && reg + i < 16u; i++) {
        float v[4];
        wl_d3g_rd_floats(p + 16u * i, v, 4u);
        uint32_t r = reg + i, c = ps_color(v);
        for (uint32_t s = 0; s < 8u; s++) {
            if (((m0 >> (4u * s)) & 15u) == r) {
                wl_d3g_set_rs((WlD3d8Rs)(WL_D3D8_RS_PSCONSTANT0_0 + s), c);
            }
            if (((m1 >> (4u * s)) & 15u) == r) {
                wl_d3g_set_rs((WlD3d8Rs)(WL_D3D8_RS_PSCONSTANT1_0 + s), c);
            }
        }
        if ((fc & 15u) == r) {
            wl_d3g_set_rs(WL_D3D8_RS_PSFINALCOMBINERCONSTANT0, c);
        }
        if (((fc >> 4) & 15u) == r) {
            wl_d3g_set_rs(WL_D3D8_RS_PSFINALCOMBINERCONSTANT1, c);
        }
    }
    return 0;
}

// ---- Transforms, viewport, lights ---------------------------------------------------------------------------

static uint32_t f_set_transform(WlD3d8Fn fn) { // (State, pMatrix)
    (void)fn;
    uint32_t ts = wl_d3g_arg(0), p = wl_d3g_arg(1);
    if (p == 0) {
        return D3G_E_INVALIDCALL;
    }
    float m[16];
    read_floats(p, m, 16);
    wl_d3d8_set_transform(g_d3g.dev, ts, m);
    wl_d3g_ltcg_transform_set(ts, m); // (an LTCG title's device structure keeps it too)
    return 0;
}
static uint32_t f_get_transform(WlD3d8Fn fn) { // (State, pMatrix)
    (void)fn;
    uint32_t p = wl_d3g_arg(1);
    float m[16];
    wl_d3d8_get_transform(g_d3g.dev, wl_d3g_arg(0), m);
    for (uint32_t i = 0; p != 0 && i < 16u; i++) {
        wl_xb_wrf(p + 4u * i, m[i]);
    }
    return 0;
}
static uint32_t f_multiply_transform(WlD3d8Fn fn) { // (State, pMatrix): the transform = pMatrix x it
    (void)fn;
    uint32_t ts = wl_d3g_arg(0), p = wl_d3g_arg(1);
    if (p == 0) {
        return D3G_E_INVALIDCALL;
    }
    float a[16], b[16], m[16];
    read_floats(p, a, 16);
    wl_d3d8_get_transform(g_d3g.dev, ts, b);
    for (uint32_t r = 0; r < 4u; r++) {
        for (uint32_t c = 0; c < 4u; c++) {
            m[4u * r + c] = a[4u * r] * b[c] + a[4u * r + 1u] * b[4u + c] + a[4u * r + 2u] * b[8u + c] +
                            a[4u * r + 3u] * b[12u + c];
        }
    }
    wl_d3d8_set_transform(g_d3g.dev, ts, m);
    wl_d3g_ltcg_transform_set(ts, m);
    return 0;
}
// D3D's SetRenderTarget sets the viewport to the whole new target (3911's and 4361's call SetViewport with
// {0, 0, its width, its height, 0, 1}, 4627's on CommonSetMultiSampleModeAndScale with g_DefaultViewport, which
// SetViewport clamps to the target), and every SetViewport ends with SetScissors(0, FALSE, NULL): Ninja Gaiden, which
// draws a 128 x 128 texture with a viewport and scissors of its size first in each frame and never sets them back, was
// drawn in that corner. Off ("d3d8rtviewold", WL_XB_D3D8RTVIEWOLD): the viewport and scissors kept, as before.
static bool s_rtview_old;
void wl_d3d8_guest_rtview_old(void) {
    s_rtview_old = true;
}

// D3DVIEWPORT8: X, Y, Width, Height, MinZ, MaxZ
static uint32_t f_set_viewport(WlD3d8Fn fn) {
    (void)fn;
    uint32_t p = wl_d3g_arg(0);
    if (p == 0) {
        return D3G_E_INVALIDCALL;
    }
    WlD3d8Viewport vp = {wl_xb_rd32(p), wl_xb_rd32(p + 4u), wl_xb_rd32(p + 8u), wl_xb_rd32(p + 12u), rdf(p + 16u),
                         rdf(p + 20u)};
    wl_d3d8_set_viewport(g_d3g.dev, &vp);
    if (!s_rtview_old) {
        wl_d3d8_set_scissors(g_d3g.dev, 0, 0, NULL); // (D3D's SetViewport ends with SetScissors(0, FALSE, NULL))
    }
    wl_d3g_ltcg_viewport_sync(); // (an LTCG title's inlined GetViewport reads the device structure)
    return 0;
}
static uint32_t f_get_viewport(WlD3d8Fn fn) {
    (void)fn;
    uint32_t p = wl_d3g_arg(0);
    WlD3d8Viewport vp;
    wl_d3d8_get_viewport(g_d3g.dev, &vp);
    if (p != 0) {
        wl_xb_wr32(p, vp.x);
        wl_xb_wr32(p + 4u, vp.y);
        wl_xb_wr32(p + 8u, vp.width);
        wl_xb_wr32(p + 12u, vp.height);
        wl_xb_wrf(p + 16u, vp.min_z);
        wl_xb_wrf(p + 20u, vp.max_z);
    }
    return 0;
}
#define MAX_RECTS 64u
static uint32_t read_rects(uint32_t count, uint32_t p, int32_t (*rects)[4]) {
    if (p == 0) {
        return 0;
    }
    if (count > MAX_RECTS) {
        count = MAX_RECTS;
    }
    for (uint32_t i = 0; i < count; i++) {
        for (uint32_t k = 0; k < 4u; k++) {
            rects[i][k] = (int32_t)wl_xb_rd32(p + 16u * i + 4u * k);
        }
    }
    return count;
}
static uint32_t f_set_scissors(WlD3d8Fn fn) { // (Count, Exclusive, pRects)
    (void)fn;
    int32_t rects[MAX_RECTS][4];
    uint32_t n = read_rects(wl_d3g_arg(0), wl_d3g_arg(2), rects);
    wl_d3d8_set_scissors(g_d3g.dev, n, wl_d3g_arg(1) != 0, rects);
    return 0;
}
// D3DMATERIAL8: Diffuse, Ambient, Specular, Emissive (r, g, b, a each), Power
static uint32_t f_set_material(WlD3d8Fn fn) {
    uint32_t p = wl_d3g_arg(0);
    if (p == 0) {
        return D3G_E_INVALIDCALL;
    }
    float v[17];
    read_floats(p, v, 17);
    WlD3d8Material m;
    memcpy(m.diffuse, v, 16);
    memcpy(m.ambient, v + 4, 16);
    memcpy(m.specular, v + 8, 16);
    memcpy(m.emissive, v + 12, 16);
    m.power = v[16];
    if (fn == WL_D3D8_FN_D3DDevice_SetBackMaterial) {
        wl_d3d8_set_back_material(g_d3g.dev, &m);
    } else {
        wl_d3d8_set_material(g_d3g.dev, &m);
    }
    wl_d3g_ltcg_material_set(fn == WL_D3D8_FN_D3DDevice_SetBackMaterial, v); // (the device structure's too)
    return 0;
}
// SetLight(Index, pLight): D3DLIGHT8 Type, Diffuse, Specular, Ambient, Position, Direction, Range, Falloff,
// Attenuation0..2, Theta, Phi
static uint32_t f_set_light(WlD3d8Fn fn) {
    (void)fn;
    uint32_t p = wl_d3g_arg(1);
    if (p == 0) {
        return D3G_E_INVALIDCALL;
    }
    float v[25];
    read_floats(p + 4u, v, 25);
    WlD3d8Light l;
    l.type = wl_xb_rd32(p);
    memcpy(l.diffuse, v, 16);
    memcpy(l.specular, v + 4, 16);
    memcpy(l.ambient, v + 8, 16);
    memcpy(l.position, v + 12, 12);
    memcpy(l.direction, v + 15, 12);
    l.range = v[18];
    l.falloff = v[19];
    l.attenuation0 = v[20];
    l.attenuation1 = v[21];
    l.attenuation2 = v[22];
    l.theta = v[23];
    l.phi = v[24];
    wl_d3d8_set_light(g_d3g.dev, wl_d3g_arg(0), &l);
    return 0;
}
static uint32_t f_light_enable(WlD3d8Fn fn) { // (Index, Enable)
    (void)fn;
    wl_d3d8_light_enable(g_d3g.dev, wl_d3g_arg(0), wl_d3g_arg(1) != 0);
    return 0;
}

// ---- Textures, streams, indices -----------------------------------------------------------------------------

static void bind_texture(uint32_t stage) {
    if (g_d3g.tex_va[stage] == 0) {
        wl_d3d8_set_texture(g_d3g.dev, stage, NULL);
        return;
    }
    WlD3d8Image im;
    wl_d3g_image(g_d3g.tex_va[stage], g_d3g.pal_va[stage], &im);
    wl_d3d8_set_texture(g_d3g.dev, stage, &im);
}
static uint32_t f_set_texture(WlD3d8Fn fn) { // (Stage, pTexture)
    (void)fn;
    uint32_t stage = wl_d3g_arg(0);
    if (stage >= 4u) {
        return D3G_E_INVALIDCALL;
    }
    g_d3g.tex_va[stage] = wl_d3g_arg(1);
    bind_texture(stage);
    return 0;
}
static uint32_t f_set_palette(WlD3d8Fn fn) { // (Stage, pPalette)
    (void)fn;
    uint32_t stage = wl_d3g_arg(0);
    if (stage >= 4u) {
        return D3G_E_INVALIDCALL;
    }
    g_d3g.pal_va[stage] = wl_d3g_arg(1);
    if (g_d3g.tex_va[stage] != 0) {
        bind_texture(stage);
    }
    return 0;
}
static uint32_t addref(uint32_t va) {
    if (va != 0) {
        uint32_t c = wl_xb_rd32(va + D3G_RES_COMMON);
        wl_xb_wr32(va + D3G_RES_COMMON, (c & ~D3G_COMMON_REFCOUNT_MASK) | ((c + 1u) & D3G_COMMON_REFCOUNT_MASK));
    }
    return va;
}
// GetTexture(Stage, ppTexture), GetTexture2(Stage), GetPalette(Stage, ppPalette), GetPalette2(Stage)
static uint32_t f_get_stage_res(WlD3d8Fn fn) {
    uint32_t stage = wl_d3g_arg(0) & 3u;
    int tex = fn == WL_D3D8_FN_D3DDevice_GetTexture || fn == WL_D3D8_FN_D3DDevice_GetTexture2;
    uint32_t va = addref(tex ? g_d3g.tex_va[stage] : g_d3g.pal_va[stage]);
    if (fn == WL_D3D8_FN_D3DDevice_GetTexture2 || fn == WL_D3D8_FN_D3DDevice_GetPalette2) {
        return va;
    }
    uint32_t pp = wl_d3g_arg(1);
    if (pp != 0) {
        wl_xb_wr32(pp, va);
    }
    return 0;
}
// SwitchTexture(Method, Data, Format): a texture's data and format straight into a stage's registers
// (NV097_SET_TEXTURE_OFFSET(stage) = 0x1B00 + 0x40 * stage, D3DTEXTUREDIRECTENCODE)
static uint32_t f_switch_texture(WlD3d8Fn fn) {
    (void)fn;
    uint32_t m = wl_d3g_arg(0) & 0x1FFFu;
    if (m < 0x1B00u || ((m - 0x1B00u) & 0x3Fu) != 0 || (m - 0x1B00u) / 0x40u >= 4u) {
        return 0;
    }
    uint32_t stage = (m - 0x1B00u) / 0x40u;
    WlD3d8Image im;
    memset(&im, 0, sizeof im);
    im.data_va = wl_d3g_data_va(wl_d3g_arg(1));
    im.key = im.data_va | 1u; // no header: the data's address stands for it (odd: never a header's)
    im.format = wl_d3g_arg(2);
    if (g_d3g.tex_va[stage] != 0) {
        im.size = wl_xb_rd32(g_d3g.tex_va[stage] + D3G_RES_SIZE);
    }
    wl_d3d8_set_texture(g_d3g.dev, stage, &im);
    return 0;
}
static uint32_t f_set_stream_source(WlD3d8Fn fn) { // (StreamNumber, pStreamData, Stride)
    (void)fn;
    uint32_t n = wl_d3g_arg(0), vb = wl_d3g_arg(1), stride = wl_d3g_arg(2);
    if (n >= 16u) {
        return D3G_E_INVALIDCALL;
    }
    g_d3g.stream_va[n] = vb;
    g_d3g.stream_stride[n] = stride;
    wl_d3d8_set_stream_source(g_d3g.dev, n, vb != 0 ? wl_d3g_data_va(wl_xb_rd32(vb + D3G_RES_DATA)) : 0, stride);
    return 0;
}
// GetStreamSource(StreamNumber, ppStreamData, pStride), GetStreamSource2(StreamNumber, pStride)
static uint32_t f_get_stream_source(WlD3d8Fn fn) {
    uint32_t n = wl_d3g_arg(0) & 15u;
    int two = fn == WL_D3D8_FN_D3DDevice_GetStreamSource2;
    uint32_t ps = wl_d3g_arg(two ? 1u : 2u);
    if (ps != 0) {
        wl_xb_wr32(ps, g_d3g.stream_stride[n]);
    }
    uint32_t va = addref(g_d3g.stream_va[n]);
    if (two) {
        return va;
    }
    if (wl_d3g_arg(1) != 0) {
        wl_xb_wr32(wl_d3g_arg(1), va);
    }
    return 0;
}
// SetIndices(pIndexData, BaseVertexIndex): D3D__IndexData = its Data (inline DrawIndexedPrimitive reads it)
static uint32_t f_set_indices(WlD3d8Fn fn) {
    (void)fn;
    uint32_t ib = wl_d3g_arg(0);
    g_d3g.ib_va = ib;
    g_d3g.base_vertex = wl_d3g_arg(1);
    if (g_d3g.bind.index_data_va != 0) {
        wl_xb_wr32(g_d3g.bind.index_data_va, ib != 0 ? wl_xb_rd32(ib + D3G_RES_DATA) : 0);
    }
    wl_d3d8_set_base_vertex(g_d3g.dev, g_d3g.base_vertex);
    return 0;
}
// GetIndices(ppIndexData, pBaseVertexIndex), GetIndices2(pBaseVertexIndex)
static uint32_t f_get_indices(WlD3d8Fn fn) {
    int two = fn == WL_D3D8_FN_D3DDevice_GetIndices2;
    uint32_t pb = wl_d3g_arg(two ? 0u : 1u);
    if (pb != 0) {
        wl_xb_wr32(pb, g_d3g.base_vertex);
    }
    uint32_t va = addref(g_d3g.ib_va);
    if (two) {
        return va;
    }
    if (wl_d3g_arg(0) != 0) {
        wl_xb_wr32(wl_d3g_arg(0), va);
    }
    return 0;
}

// ---- Vertex shaders -------------------------------------------------------------------------------------------
// A handle is the guest object's address | 1 (an FVF code is even); the object holds the record's index.

// The record whose declaration (the streams' input format) the device's shader has (0xFFFFFFFF: none, an FVF):
// SelectVertexShader(NULL, Address) keeps it with the program at Address ("If the newly selected vertex shader
// program uses the same input data stream format as the previously selected vertex shader program, Handle can be
// passed as NULL", XDK 3911 IDirect3DDevice8::SelectVertexShader). Halo's shader setter does (c40, d20: ~75 draws a
// frame, objects' passes, had been drawn with no shader and no declaration: every vertex the same, nothing
// drawn, 13-18% of the frame spent on them). The switch d3d8ffold: a NULL handle no shader, as before.
static uint32_t g_vs_decl = 0xFFFFFFFFu;
static uint32_t g_vs_kept; // selects that kept the declaration (logged with each pair they make)
static bool g_ffpath_old;  // wl_d3d8_guest_ffpath_old

static D3gVs *vs_of_handle(uint32_t h) {
    if ((h & 1u) == 0) {
        return NULL;
    }
    uint32_t obj = h & ~1u;
    if (!wl_xb_range_ok(obj, 8u) || wl_xb_rd32(obj) != VS_MAGIC) {
        return NULL;
    }
    uint32_t i = wl_xb_rd32(obj + 4u);
    return i < g_d3g.vs_count && g_d3g.vs[i].used && g_d3g.vs[i].va == obj ? &g_d3g.vs[i] : NULL;
}
static uint32_t vs_new(void) {
    for (uint32_t i = 0; i < g_d3g.vs_count; i++) {
        if (!g_d3g.vs[i].used) {
            return i;
        }
    }
    return g_d3g.vs_count < D3G_MAX_VS ? g_d3g.vs_count++ : 0xFFFFFFFFu;
}
static uint32_t *copy_decl(uint32_t p, uint32_t *words) {
    uint32_t n = 0;
    while (n < 1024u && wl_xb_rd32(p + 4u * n) != 0xFFFFFFFFu) { // D3DVSD_END
        n++;
    }
    n++;
    uint32_t *d = malloc(4u * n);
    for (uint32_t i = 0; d != NULL && i < n; i++) {
        d[i] = wl_xb_rd32(p + 4u * i);
    }
    d[n - 1u] = 0xFFFFFFFFu;
    // XDK 3223's D3DVSDT_* are the PC's numbers (FLOAT1 0 .. FLOAT2H 0x13, XDK 3223 D3D8Types.h); 3521's on
    // the NV2A's the device reads (size << 4 | kind): a register token's type taken across
    static const uint8_t k_vsdt_3223[0x14] = {0x12, 0x22, 0x32, 0x42, 0x40, 0x02, 0x25, 0x45, 0x11, 0x21,
                                              0x31, 0x41, 0x16, 0x15, 0x35, 0x14, 0x24, 0x34, 0x44, 0x72};
    for (uint32_t i = 0; d != NULL && g_d3g.xdk != NULL && g_d3g.xdk->build < 3521u && i + 1u < n; i++) {
        uint32_t t = (d[i] >> 16) & 0xFFu;
        if ((d[i] >> 29) == 2u && (d[i] & 0x10000000u) == 0 && t < sizeof k_vsdt_3223) { // D3DVSD_REG
            d[i] = (d[i] & ~0x00FF0000u) | (uint32_t)k_vsdt_3223[t] << 16;
        }
    }
    *words = n;
    return d;
}
// The program: a header word (its type in the low half, the instruction count in the high one) and four
// words per instruction.
static uint32_t *copy_func(uint32_t p, uint32_t *words) {
    uint32_t count = wl_xb_rd32(p) >> 16;
    if (count > D3G_VS_SLOTS) {
        count = D3G_VS_SLOTS;
    }
    uint32_t n = 1u + 4u * count;
    uint32_t *f = malloc(4u * n);
    for (uint32_t i = 0; f != NULL && i < n; i++) {
        f[i] = wl_xb_rd32(p + 4u * i);
    }
    *words = n;
    return f;
}
static void vs_drop(uint32_t i) {
    D3gVs *r = &g_d3g.vs[i];
    if (!r->used) {
        return;
    }
    if (r->dev_vs != NULL && g_d3g.dev != NULL) {
        wl_d3d8_delete_vertex_shader(g_d3g.dev, r->dev_vs);
    }
    if (r->decl_of == i) {
        free(r->decl);
    }
    if (r->func_of == i) {
        free(r->func);
    }
    if (g_vs_decl == i) {
        g_vs_decl = 0xFFFFFFFFu;
    }
    memset(r, 0, sizeof *r);
    // the pairs that borrowed its declaration or program go with it
    for (uint32_t k = 0; k < g_d3g.vs_count; k++) {
        if (g_d3g.vs[k].used && k != i && (g_d3g.vs[k].decl_of == i || g_d3g.vs[k].func_of == i)) {
            vs_drop(k);
        }
    }
    for (uint32_t a = 0; a < D3G_VS_SLOTS; a++) {
        if (g_d3g.slot_rec[a] == i) {
            g_d3g.slot_rec[a] = 0xFFFFu;
        }
    }
}

// CreateVertexShader(pDeclaration, pFunction, pHandle, Usage)
static uint32_t f_create_vs(WlD3d8Fn fn) {
    (void)fn;
    uint32_t pd = wl_d3g_arg(0), pf = wl_d3g_arg(1), ph = wl_d3g_arg(2);
    uint32_t i = vs_new();
    uint32_t obj = i != 0xFFFFFFFFu ? wl_d3g_alloc(16u) : 0;
    if (obj == 0) {
        return D3G_E_OUTOFMEMORY;
    }
    D3gVs *r = &g_d3g.vs[i];
    memset(r, 0, sizeof *r);
    r->used = 1;
    r->va = obj;
    r->decl_of = r->func_of = (uint16_t)i;
    if (pd != 0) {
        r->decl = copy_decl(pd, &r->decl_words);
    }
    if (pf != 0) {
        r->func = copy_func(pf, &r->func_words);
    }
    wl_xb_wr32(obj, VS_MAGIC);
    wl_xb_wr32(obj + 4u, i);
    wl_xb_wr32(obj + 8u, wl_d3g_arg(3));
    if (r->decl != NULL &&
        wl_d3d8_create_vertex_shader(g_d3g.dev, r->decl, r->decl_words, r->func, r->func_words, &r->dev_vs) != WL_OK) {
        r->dev_vs = NULL;
        WL_LOG_W(D3G_TAG, "the device refused vertex shader %u", (unsigned)i);
    }
    if (ph != 0) {
        wl_xb_wr32(ph, obj | 1u);
    }
    return 0;
}
static uint32_t f_delete_vs(WlD3d8Fn fn) { // (Handle)
    (void)fn;
    uint32_t h = wl_d3g_arg(0);
    D3gVs *r = vs_of_handle(h);
    if (r == NULL) {
        return 0;
    }
    if (g_d3g.vs_handle == h) {
        wl_d3d8_set_vertex_shader(g_d3g.dev, NULL);
        g_d3g.vs_handle = 0;
    }
    uint32_t obj = r->va;
    vs_drop((uint32_t)(r - g_d3g.vs));
    wl_xb_wr32(obj, 0);
    wl_d3g_free(obj, 16u);
    return 0;
}
static uint32_t f_set_vs(WlD3d8Fn fn) { // (Handle): a program's handle, or an FVF code
    (void)fn;
    uint32_t h = wl_d3g_arg(0);
    g_d3g.vs_handle = h;
    if ((h & 1u) != 0) {
        D3gVs *r = vs_of_handle(h);
        g_vs_decl = r != NULL ? r->decl_of : 0xFFFFFFFFu;
        wl_d3d8_set_vertex_shader(g_d3g.dev, r != NULL ? r->dev_vs : NULL);
    } else {
        g_vs_decl = 0xFFFFFFFFu;
        wl_d3d8_set_vertex_shader(g_d3g.dev, NULL);
        wl_d3d8_set_fvf(g_d3g.dev, h);
    }
    return 0;
}
static uint32_t f_get_vs(WlD3d8Fn fn) { // (pHandle)
    (void)fn;
    if (wl_d3g_arg(0) != 0) {
        wl_xb_wr32(wl_d3g_arg(0), g_d3g.vs_handle);
    }
    return 0;
}
// GetVertexShaderSize(Handle, pSize): the program's instruction count (XDK 3911 d3d8.lib reads it from the
// shader object; a pair Select made counts its program's)
static uint32_t f_get_vs_size(WlD3d8Fn fn) {
    (void)fn;
    D3gVs *r = vs_of_handle(wl_d3g_arg(0));
    uint32_t p = wl_d3g_arg(1), n = 0;
    if (r != NULL && r->func_of < g_d3g.vs_count) {
        uint32_t words = g_d3g.vs[r->func_of].func_words;
        n = words > 0 ? (words - 1u) / 4u : 0u;
    }
    if (p != 0) {
        wl_xb_wr32(p, n);
    }
    return 0;
}
// LoadVertexShader(Handle, Address): the handle's program into program memory at Address
static uint32_t f_load_vs(WlD3d8Fn fn) {
    (void)fn;
    D3gVs *r = vs_of_handle(wl_d3g_arg(0));
    uint32_t a = wl_d3g_arg(1);
    if (r != NULL && a < D3G_VS_SLOTS) {
        g_d3g.slot_rec[a] = (uint16_t)(r - g_d3g.vs);
    }
    return 0;
}
// LoadVertexShaderProgram(pFunction, Address): a program alone (a record with no declaration)
static uint32_t f_load_vs_program(WlD3d8Fn fn) {
    (void)fn;
    uint32_t pf = wl_d3g_arg(0), a = wl_d3g_arg(1);
    if (pf == 0 || a >= D3G_VS_SLOTS) {
        return 0;
    }
    uint32_t i = vs_new();
    if (i == 0xFFFFFFFFu) {
        return D3G_E_OUTOFMEMORY;
    }
    if (g_d3g.slot_rec[a] != 0xFFFFu && g_d3g.vs[g_d3g.slot_rec[a]].va == 0 && g_d3g.vs[g_d3g.slot_rec[a]].decl == NULL) {
        vs_drop(g_d3g.slot_rec[a]); // the program loaded there before, alone
        if (i >= g_d3g.vs_count || g_d3g.vs[i].used) {
            i = vs_new();
        }
    }
    D3gVs *r = &g_d3g.vs[i];
    memset(r, 0, sizeof *r);
    r->used = 1;
    r->decl_of = r->func_of = (uint16_t)i;
    r->func = copy_func(pf, &r->func_words);
    g_d3g.slot_rec[a] = (uint16_t)i;
    return 0;
}
// SelectVertexShader(Handle, Address): the handle's declaration (NULL: the one the shader before had, g_vs_decl)
// with the program loaded at Address
static uint32_t f_select_vs(WlD3d8Fn fn) {
    (void)fn;
    uint32_t h = wl_d3g_arg(0), a = wl_d3g_arg(1);
    D3gVs *d = vs_of_handle(h);
    bool kept = h == 0 && !g_ffpath_old && g_vs_decl < g_d3g.vs_count && g_d3g.vs[g_vs_decl].used;
    if (kept) {
        d = &g_d3g.vs[g_vs_decl]; // (the handle set before stays the current one)
        g_vs_kept++;
    } else {
        g_d3g.vs_handle = h;
    }
    g_vs_decl = d != NULL ? (uint32_t)(d - g_d3g.vs) : 0xFFFFFFFFu;
    if (d == NULL || a >= D3G_VS_SLOTS) {
        wl_d3d8_set_vertex_shader(g_d3g.dev, d != NULL ? d->dev_vs : NULL);
        return 0;
    }
    uint32_t di = (uint32_t)(d - g_d3g.vs), pi = g_d3g.slot_rec[a];
    if (pi == 0xFFFFu || pi == di) {
        wl_d3d8_set_vertex_shader(g_d3g.dev, d->dev_vs);
        return 0;
    }
    for (uint32_t k = 0; k < g_d3g.vs_count; k++) {
        D3gVs *r = &g_d3g.vs[k];
        if (r->used && r->va == 0 && r->decl_of == di && r->func_of == pi) {
            wl_d3d8_set_vertex_shader(g_d3g.dev, r->dev_vs);
            return 0;
        }
    }
    uint32_t i = vs_new();
    if (i == 0xFFFFFFFFu) {
        wl_d3d8_set_vertex_shader(g_d3g.dev, d->dev_vs);
        return 0;
    }
    D3gVs *r = &g_d3g.vs[i];
    const D3gVs *p = &g_d3g.vs[pi];
    memset(r, 0, sizeof *r);
    r->used = 1;
    r->decl_of = (uint16_t)di;
    r->func_of = (uint16_t)pi;
    r->decl = d->decl;
    r->decl_words = d->decl_words;
    r->func = p->func;
    r->func_words = p->func_words;
    if (r->decl == NULL ||
        wl_d3d8_create_vertex_shader(g_d3g.dev, r->decl, r->decl_words, r->func, r->func_words, &r->dev_vs) != WL_OK) {
        r->dev_vs = NULL;
    }
    if (kept) {
        WL_LOG_I(D3G_TAG, "SelectVertexShader(NULL, %u): shader %u's declaration kept with the program there (%s; %u such "
                 "selects so far)", (unsigned)a, (unsigned)di, r->dev_vs != NULL ? "made" : "NOT made", (unsigned)g_vs_kept);
    }
    wl_d3d8_set_vertex_shader(g_d3g.dev, r->dev_vs);
    return 0;
}

// The constants: SetVertexShaderConstant(Register -96..95, pConstantData, ConstantCount in vectors) (3911..4361);
// from 4627 SetVertexShaderConstant1/1Fast/4(Register + 96, pConstantData) and
// SetVertexShaderConstantNotInline/NotInlineFast(Register + 96, pConstantData, DWORD count) (XDK D3D8.h).
static void set_constants(int reg, uint32_t p, uint32_t count) {
    float v[4u * 192u];
    if (p == 0) {
        return;
    }
    if (count > 192u) {
        count = 192u;
    }
    read_floats(p, v, 4u * count);
    wl_d3d8_set_vertex_shader_constant(g_d3g.dev, reg, v, count);
}
static uint32_t f_vs_constant(WlD3d8Fn fn) {
    int reg = (int)wl_d3g_arg(0);
    uint32_t p = wl_d3g_arg(1);
    switch (fn) {
    case WL_D3D8_FN_D3DDevice_SetVertexShaderConstant: set_constants(reg, p, wl_d3g_arg(2)); break;
    case WL_D3D8_FN_D3DDevice_SetVertexShaderConstant1:
    case WL_D3D8_FN_D3DDevice_SetVertexShaderConstant1Fast: set_constants(reg - 96, p, 1); break;
    case WL_D3D8_FN_D3DDevice_SetVertexShaderConstant4: set_constants(reg - 96, p, 4); break;
    default: set_constants(reg - 96, p, wl_d3g_arg(2) / 4u); break; // NotInline, NotInlineFast
    }
    return 0;
}
static uint32_t f_get_vs_constant(WlD3d8Fn fn) { // (Register, pConstantData, ConstantCount)
    (void)fn;
    uint32_t p = wl_d3g_arg(1), count = wl_d3g_arg(2);
    float v[4u * 192u];
    if (count > 192u) {
        count = 192u;
    }
    wl_d3d8_get_vertex_shader_constant(g_d3g.dev, (int)wl_d3g_arg(0), v, count);
    for (uint32_t i = 0; p != 0 && i < 4u * count; i++) {
        wl_xb_wrf(p + 4u * i, v[i]);
    }
    return 0;
}

// ---- Pixel shaders ----------------------------------------------------------------------------------------------
// A handle is a guest object: a magic word, then (from byte 16) the D3DPIXELSHADERDEF's 60 words.

// D3DPIXELSHADERDEF's first 57 words as the pixel-shader render states (XDK 3911 D3D8Types.h; PSTextureModes,
// word 54, is the deferred D3DRS_PSTEXTUREMODES)
static const WlD3d8Rs g_ps_def_rs[57] = {
    WL_D3D8_RS_PSALPHAINPUTS0, WL_D3D8_RS_PSALPHAINPUTS1, WL_D3D8_RS_PSALPHAINPUTS2, WL_D3D8_RS_PSALPHAINPUTS3,
    WL_D3D8_RS_PSALPHAINPUTS4, WL_D3D8_RS_PSALPHAINPUTS5, WL_D3D8_RS_PSALPHAINPUTS6, WL_D3D8_RS_PSALPHAINPUTS7,
    WL_D3D8_RS_PSFINALCOMBINERINPUTSABCD, WL_D3D8_RS_PSFINALCOMBINERINPUTSEFG,
    WL_D3D8_RS_PSCONSTANT0_0, WL_D3D8_RS_PSCONSTANT0_1, WL_D3D8_RS_PSCONSTANT0_2, WL_D3D8_RS_PSCONSTANT0_3,
    WL_D3D8_RS_PSCONSTANT0_4, WL_D3D8_RS_PSCONSTANT0_5, WL_D3D8_RS_PSCONSTANT0_6, WL_D3D8_RS_PSCONSTANT0_7,
    WL_D3D8_RS_PSCONSTANT1_0, WL_D3D8_RS_PSCONSTANT1_1, WL_D3D8_RS_PSCONSTANT1_2, WL_D3D8_RS_PSCONSTANT1_3,
    WL_D3D8_RS_PSCONSTANT1_4, WL_D3D8_RS_PSCONSTANT1_5, WL_D3D8_RS_PSCONSTANT1_6, WL_D3D8_RS_PSCONSTANT1_7,
    WL_D3D8_RS_PSALPHAOUTPUTS0, WL_D3D8_RS_PSALPHAOUTPUTS1, WL_D3D8_RS_PSALPHAOUTPUTS2, WL_D3D8_RS_PSALPHAOUTPUTS3,
    WL_D3D8_RS_PSALPHAOUTPUTS4, WL_D3D8_RS_PSALPHAOUTPUTS5, WL_D3D8_RS_PSALPHAOUTPUTS6, WL_D3D8_RS_PSALPHAOUTPUTS7,
    WL_D3D8_RS_PSRGBINPUTS0, WL_D3D8_RS_PSRGBINPUTS1, WL_D3D8_RS_PSRGBINPUTS2, WL_D3D8_RS_PSRGBINPUTS3,
    WL_D3D8_RS_PSRGBINPUTS4, WL_D3D8_RS_PSRGBINPUTS5, WL_D3D8_RS_PSRGBINPUTS6, WL_D3D8_RS_PSRGBINPUTS7,
    WL_D3D8_RS_PSCOMPAREMODE, WL_D3D8_RS_PSFINALCOMBINERCONSTANT0, WL_D3D8_RS_PSFINALCOMBINERCONSTANT1,
    WL_D3D8_RS_PSRGBOUTPUTS0, WL_D3D8_RS_PSRGBOUTPUTS1, WL_D3D8_RS_PSRGBOUTPUTS2, WL_D3D8_RS_PSRGBOUTPUTS3,
    WL_D3D8_RS_PSRGBOUTPUTS4, WL_D3D8_RS_PSRGBOUTPUTS5, WL_D3D8_RS_PSRGBOUTPUTS6, WL_D3D8_RS_PSRGBOUTPUTS7,
    WL_D3D8_RS_PSCOMBINERCOUNT, WL_D3D8_RS_PSTEXTUREMODES, WL_D3D8_RS_PSDOTMAPPING, WL_D3D8_RS_PSINPUTTEXTURE,
};

// The program set, and its words copied into the title's D3D__RenderState as the XDK's SetPixelShader copies them
// (XDK 3911: the 57 words, PSTextureModes into D3DRS_PSTEXTUREMODES), the shadow with them: a constant the title
// then writes inline is seen as a change against the program's word, not against what the array held before (a
// write of the value the array already had was lost, the program's own constant drawn instead)
static void set_def(uint32_t def_va) {
    uint32_t def[PS_DEF_WORDS];
    if (def_va == 0) {
        wl_d3d8_set_pixel_shader(g_d3g.dev, NULL, 0);
        return;
    }
    wl_d3g_rd_words(def_va, def, PS_DEF_WORDS);
    wl_d3d8_set_pixel_shader(g_d3g.dev, def, PS_DEF_WORDS);
    wl_d3g_set_rs_names(g_ps_def_rs, def, 57u);
}
static uint32_t f_create_ps(WlD3d8Fn fn) { // (pPSDef, pHandle)
    (void)fn;
    uint32_t pd = wl_d3g_arg(0), ph = wl_d3g_arg(1);
    uint32_t obj = pd != 0 ? wl_d3g_alloc(16u + 4u * PS_DEF_WORDS) : 0;
    if (obj == 0) {
        return pd != 0 ? D3G_E_OUTOFMEMORY : D3G_E_INVALIDCALL;
    }
    wl_xb_wr32(obj, PS_MAGIC);
    for (uint32_t i = 0; i < PS_DEF_WORDS; i++) {
        wl_xb_wr32(obj + 16u + 4u * i, wl_xb_rd32(pd + 4u * i));
    }
    if (ph != 0) {
        wl_xb_wr32(ph, obj);
    }
    return 0;
}
static uint32_t f_delete_ps(WlD3d8Fn fn) { // (Handle)
    (void)fn;
    uint32_t h = wl_d3g_arg(0);
    if (h != 0 && wl_xb_range_ok(h, 4u) && wl_xb_rd32(h) == PS_MAGIC) {
        if (g_d3g.ps_handle == h) {
            set_def(0);
            g_d3g.ps_handle = 0;
        }
        wl_xb_wr32(h, 0);
        wl_d3g_free(h, 16u + 4u * PS_DEF_WORDS);
    }
    return 0;
}
static uint32_t f_set_ps(WlD3d8Fn fn) { // (Handle): 0 the fixed-function stages
    (void)fn;
    uint32_t h = wl_d3g_arg(0);
    g_d3g.ps_handle = h;
    wl_d3g_ps_program_va = 0;
    set_def(ps_def_of(h));
    return 0;
}
static uint32_t f_get_ps(WlD3d8Fn fn) { // (pHandle)
    (void)fn;
    if (wl_d3g_arg(0) != 0) {
        wl_xb_wr32(wl_d3g_arg(0), g_d3g.ps_handle);
    }
    return 0;
}
uint32_t wl_d3g_ps_program_va; // (guest_internal.h)
static uint32_t f_set_ps_program(WlD3d8Fn fn) { // (pPSDef)
    (void)fn;
    g_d3g.ps_handle = 0;
    wl_d3g_ps_program_va = wl_d3g_arg(0);
    set_def(wl_d3g_arg(0));
    return 0;
}
static uint32_t f_get_ps_function(WlD3d8Fn fn) { // (Handle, pData)
    (void)fn;
    uint32_t h = wl_d3g_arg(0), p = wl_d3g_arg(1);
    if (h == 0 || p == 0 || !wl_xb_range_ok(h, 4u) || wl_xb_rd32(h) != PS_MAGIC) {
        return D3G_E_INVALIDCALL;
    }
    for (uint32_t i = 0; i < PS_DEF_WORDS; i++) {
        wl_xb_wr32(p + 4u * i, wl_xb_rd32(h + 16u + 4u * i));
    }
    return 0;
}

// ---- Drawing ------------------------------------------------------------------------------------------------------

static uint32_t f_draw(WlD3d8Fn fn) {
    wl_d3g_sync();
    switch (fn) {
    case WL_D3D8_FN_D3DDevice_DrawVertices: // (PrimitiveType, StartVertex, VertexCount)
        wl_d3d8_draw_vertices(g_d3g.dev, wl_d3g_arg(0), wl_d3g_arg(1), wl_d3g_arg(2));
        break;
    case WL_D3D8_FN_D3DDevice_DrawIndexedVertices: // (PrimitiveType, VertexCount, pIndexData)
        if (g_d3g.xdk->build < 3521u) { // XDK 3223: (PrimitiveType, StartIndex, VertexCount), SetIndices' indices
            uint32_t data = g_d3g.ib_va != 0 ? wl_d3g_data_va(wl_xb_rd32(g_d3g.ib_va + D3G_RES_DATA)) : 0;
            wl_d3d8_draw_indexed_vertices(g_d3g.dev, wl_d3g_arg(0), wl_d3g_arg(2), data + 2u * wl_d3g_arg(1));
            break;
        }
        wl_d3d8_draw_indexed_vertices(g_d3g.dev, wl_d3g_arg(0), wl_d3g_arg(1), wl_d3g_arg(2));
        break;
    case WL_D3D8_FN_D3DDevice_DrawVerticesUP: // (PrimitiveType, VertexCount, pVertexStreamZeroData, Stride)
        wl_d3d8_draw_vertices_up(g_d3g.dev, wl_d3g_arg(0), wl_d3g_arg(1), wl_d3g_arg(2), wl_d3g_arg(3));
        break;
    default: // DrawIndexedVerticesUP(PrimitiveType, VertexCount, pIndexData, pVertexStreamZeroData, Stride)
        wl_d3d8_draw_indexed_vertices_up(g_d3g.dev, wl_d3g_arg(0), wl_d3g_arg(1), wl_d3g_arg(2), wl_d3g_arg(3),
                                         wl_d3g_arg(4));
        break;
    }
    return 0;
}
static uint32_t f_begin(WlD3d8Fn fn) { // (PrimitiveType)
    (void)fn;
    wl_d3g_sync();
    wl_d3d8_begin(g_d3g.dev, wl_d3g_arg(0));
    return 0;
}
static uint32_t f_end(WlD3d8Fn fn) {
    (void)fn;
    wl_d3d8_end(g_d3g.dev);
    return 0;
}
static float s16f(uint32_t v) {
    return (float)(int16_t)(v & 0xFFFFu);
}
static float s_byte_f[256]; // byte / 255.0f, as the division makes it (made at the first use)
static inline float byte_f(uint32_t b) {
    if (s_byte_f[255] == 0.0f) {
        for (uint32_t i = 0; i < 256u; i++) {
            s_byte_f[i] = (float)i / 255.0f;
        }
    }
    return s_byte_f[b & 0xFFu];
}
// SetVertexData2f(Register, a, b), 4f(Register, a, b, c, d), 2s, 4s (SHORTs, as they are), 4ub (bytes, 0..1),
// Color(Register, D3DCOLOR)
static uint32_t f_vertex_data(WlD3d8Fn fn) {
    uint32_t reg = wl_d3g_arg(0);
    float v[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    switch (fn) {
    case WL_D3D8_FN_D3DDevice_SetVertexData2f: v[0] = wl_d3g_argf(1); v[1] = wl_d3g_argf(2); break;
    case WL_D3D8_FN_D3DDevice_SetVertexData4f:
        for (unsigned i = 0; i < 4u; i++) {
            v[i] = wl_d3g_argf(1u + i);
        }
        break;
    case WL_D3D8_FN_D3DDevice_SetVertexData2s: v[0] = s16f(wl_d3g_arg(1)); v[1] = s16f(wl_d3g_arg(2)); break;
    case WL_D3D8_FN_D3DDevice_SetVertexData4s:
        for (unsigned i = 0; i < 4u; i++) {
            v[i] = s16f(wl_d3g_arg(1u + i));
        }
        break;
    case WL_D3D8_FN_D3DDevice_SetVertexData4ub:
        for (unsigned i = 0; i < 4u; i++) {
            v[i] = byte_f(wl_d3g_arg(1u + i));
        }
        break;
    default: { // Color: ARGB to r, g, b, a
        uint32_t c = wl_d3g_arg(1);
        v[0] = byte_f(c >> 16);
        v[1] = byte_f(c >> 8);
        v[2] = byte_f(c);
        v[3] = byte_f(c >> 24);
        break;
    }
    }
    wl_d3d8_set_vertex_data(g_d3g.dev, reg, v);
    return 0;
}
// The functions that leave immediate mode's pending draws pending (device.h wl_d3d8_batch_flush): Begin and End, the
// vertex data, the states and resources a draw takes (the device's setters draw the pending ones first when a value
// changes), the getters, the visibility tests (no samples counted) and Halo's other calls between two of its fans.
// Any other function draws them first (the bridge, guest.c): a Lock, a fence, IsBusy and BlockUntilNotBusy (the
// title may write what they read next), a Register, a Release, a draw, a clear, a present.
const uint8_t wl_d3g_batch_keeps[WL_D3D8_FN_COUNT] = {
    [WL_D3D8_FN_D3DDevice_Begin] = 1,
    [WL_D3D8_FN_D3DDevice_End] = 1,
    [WL_D3D8_FN_D3DDevice_SetVertexData2f] = 1,
    [WL_D3D8_FN_D3DDevice_SetVertexData4f] = 1,
    [WL_D3D8_FN_D3DDevice_SetVertexData2s] = 1,
    [WL_D3D8_FN_D3DDevice_SetVertexData4s] = 1,
    [WL_D3D8_FN_D3DDevice_SetVertexData4ub] = 1,
    [WL_D3D8_FN_D3DDevice_SetVertexDataColor] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_Simple] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_Deferred] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderStateNotInline] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_Ambient] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_BackFillMode] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_CullMode] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_EdgeAntiAlias] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_FillMode] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_FogColor] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_FrontFace] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_LineWidth] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_LogicOp] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_NormalizeNormals] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_PSTextureModes] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_StencilEnable] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_StencilFail] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_TextureFactor] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_TwoSidedLighting] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_VertexBlend] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_ZBias] = 1,
    [WL_D3D8_FN_D3DDevice_SetRenderState_ZEnable] = 1,
    [WL_D3D8_FN_D3DDevice_GetRenderState] = 1,
    [WL_D3D8_FN_D3DDevice_SetTextureStageState] = 1,
    [WL_D3D8_FN_D3DDevice_SetTextureStageStateNotInline] = 1,
    [WL_D3D8_FN_D3DDevice_SetTextureState_Deferred] = 1,
    [WL_D3D8_FN_D3DDevice_SetTextureState_BumpEnv] = 1,
    [WL_D3D8_FN_D3DDevice_SetTextureState_TexCoordIndex] = 1,
    [WL_D3D8_FN_D3DDevice_SetTextureState_BorderColor] = 1,
    [WL_D3D8_FN_D3DDevice_SetTextureState_ColorKeyColor] = 1,
    [WL_D3D8_FN_D3DDevice_GetTextureStageState] = 1,
    [WL_D3D8_FN_D3DDevice_SetTextureStageStateParameterCheck] = 1,
    [WL_D3D8_FN_D3DDevice_SetTextureState_ParameterCheck] = 1,
    [WL_D3D8_FN_D3DDevice_SetTexture] = 1,
    [WL_D3D8_FN_D3DDevice_GetTexture] = 1,
    [WL_D3D8_FN_D3DDevice_GetTexture2] = 1,
    [WL_D3D8_FN_D3DDevice_SetPalette] = 1,
    [WL_D3D8_FN_D3DDevice_SetStreamSource] = 1,
    [WL_D3D8_FN_D3DDevice_GetStreamSource] = 1,
    [WL_D3D8_FN_D3DDevice_GetStreamSource2] = 1,
    [WL_D3D8_FN_D3DDevice_SetIndices] = 1,
    [WL_D3D8_FN_D3DDevice_GetIndices] = 1,
    [WL_D3D8_FN_D3DDevice_GetIndices2] = 1,
    [WL_D3D8_FN_D3DDevice_SetVertexShader] = 1,
    [WL_D3D8_FN_D3DDevice_GetVertexShader] = 1,
    [WL_D3D8_FN_D3DDevice_SetVertexShaderConstant] = 1,
    [WL_D3D8_FN_D3DDevice_SetVertexShaderConstant1] = 1,
    [WL_D3D8_FN_D3DDevice_SetVertexShaderConstant1Fast] = 1,
    [WL_D3D8_FN_D3DDevice_SetVertexShaderConstant4] = 1,
    [WL_D3D8_FN_D3DDevice_SetVertexShaderConstantNotInline] = 1,
    [WL_D3D8_FN_D3DDevice_SetVertexShaderConstantNotInlineFast] = 1,
    [WL_D3D8_FN_D3DDevice_GetVertexShaderConstant] = 1,
    [WL_D3D8_FN_D3DDevice_SetShaderConstantMode] = 1,
    [WL_D3D8_FN_D3DDevice_SetPixelShader] = 1,
    [WL_D3D8_FN_D3DDevice_GetPixelShader] = 1,
    [WL_D3D8_FN_D3DDevice_SetTransform] = 1,
    [WL_D3D8_FN_D3DDevice_GetTransform] = 1,
    [WL_D3D8_FN_D3DDevice_MultiplyTransform] = 1,
    [WL_D3D8_FN_D3DDevice_SetViewport] = 1,
    [WL_D3D8_FN_D3DDevice_GetViewport] = 1,
    [WL_D3D8_FN_D3DDevice_SetMaterial] = 1,
    [WL_D3D8_FN_D3DDevice_SetBackMaterial] = 1,
    [WL_D3D8_FN_D3DDevice_GetMaterial] = 1,
    [WL_D3D8_FN_D3DDevice_GetBackMaterial] = 1,
    [WL_D3D8_FN_D3DDevice_SetLight] = 1,
    [WL_D3D8_FN_D3DDevice_GetLight] = 1,
    [WL_D3D8_FN_D3DDevice_LightEnable] = 1,
    [WL_D3D8_FN_D3DDevice_GetLightEnable] = 1,
    [WL_D3D8_FN_D3DDevice_SetScissors] = 1,
    [WL_D3D8_FN_D3DDevice_GetScissors] = 1,
    [WL_D3D8_FN_D3DDevice_BeginVisibilityTest] = 1,
    [WL_D3D8_FN_D3DDevice_EndVisibilityTest] = 1,
    [WL_D3D8_FN_D3DDevice_GetVisibilityTestResult] = 1,
    [WL_D3D8_FN_D3DDevice_BeginScene] = 1,
    [WL_D3D8_FN_D3DDevice_EndScene] = 1,
    [WL_D3D8_FN_D3DDevice_GetDisplayMode] = 1,
    [WL_D3D8_FN_D3DDevice_GetDeviceCaps] = 1,
    [WL_D3D8_FN_D3DDevice_AddRef] = 1,
    [WL_D3D8_FN_D3DResource_AddRef] = 1,
    [WL_D3D8_FN_D3DResource_GetType] = 1,
    [WL_D3D8_FN_D3DSurface_GetDesc] = 1,
    [WL_D3D8_FN_D3DTexture_GetLevelDesc] = 1,
};

// Clear(Count, pRects, Flags, Color, Z, Stencil)
static uint32_t f_clear(WlD3d8Fn fn) {
    (void)fn;
    int32_t rects[MAX_RECTS][4];
    uint32_t n = read_rects(wl_d3g_arg(0), wl_d3g_arg(1), rects);
#if !defined(__wii__)
    {
        // (a diagnostic, the host's: WL_XB_D3D8_CLEARLOG=<presents> logs the clears and the target
        // they clear in every frame that many presents apart)
        static int every = -1;
        if (every < 0) {
            const char *e = getenv("WL_XB_D3D8_CLEARLOG");
            every = e != NULL ? atoi(e) : 0;
        }
        if (every > 0 && g_d3g.swap_count % (uint32_t)every == 0) {
            WlD3d8Viewport vp; // (the viewport the clear is clipped to)
            wl_d3d8_get_viewport(g_d3g.dev, &vp);
            WL_LOG_I(D3G_TAG, "clear %u: rects %u flags %x colour %08x z %08x stencil %x target %08x z %08x viewport %u %u"
                     " %u %u", (unsigned)g_d3g.swap_count, (unsigned)n, (unsigned)wl_d3g_arg(2), (unsigned)wl_d3g_arg(3),
                     (unsigned)wl_d3g_arg(4), (unsigned)wl_d3g_arg(5), (unsigned)g_d3g.render_target_va,
                     (unsigned)g_d3g.z_va, (unsigned)vp.x, (unsigned)vp.y, (unsigned)vp.width, (unsigned)vp.height);
        }
    }
#endif
    wl_d3g_sync_frame(0); // (the arrays compared whether trusted or not: glue3)
    wl_d3d8_clear(g_d3g.dev, n, n != 0 ? rects : NULL, wl_d3g_arg(2), wl_d3g_arg(3), wl_d3g_argf(4), wl_d3g_arg(5));
    return 0;
}

static void call_guest(uint32_t fn_va, uint32_t arg) {
    if (fn_va != 0) {
        wl_xb_call_guest_preserving(fn_va, 1, &arg);
    }
}
static void vblank_callbacks(int swapped) {
    g_d3g.vblank_count++;
    wl_d3g_ltcg_vblank(); // (an LTCG title's inlined wait on the device's event; others: nothing)
    if (g_d3g.cb_data_va == 0) {
        return;
    }
    if (swapped && g_d3g.swap_cb != 0) { // D3DSWAPDATA: Swap, SwapVBlank, MissedVBlanks, TimeUntilSwapVBlank,
        uint32_t d = g_d3g.cb_data_va;   // TimeBetweenSwapVBlanks
        wl_xb_wr32(d, g_d3g.swap_count);
        wl_xb_wr32(d + 4u, g_d3g.vblank_count);
        wl_xb_wr32(d + 8u, swapped > 1 ? (uint32_t)swapped - 1u : 0u);
        wl_xb_wr32(d + 12u, 0);
        wl_xb_wr32(d + 16u, 1);
        call_guest(g_d3g.swap_cb, d);
    }
    if (g_d3g.vblank_cb != 0) { // D3DVBLANKDATA: VBlank, Swap, Flags (D3DVBLANK_SWAPDONE 1)
        uint32_t d = g_d3g.cb_data_va;
        wl_xb_wr32(d, g_d3g.vblank_count);
        wl_xb_wr32(d + 4u, g_d3g.swap_count);
        wl_xb_wr32(d + 8u, swapped ? 1u : 0u);
        call_guest(g_d3g.vblank_cb, d);
    }
}
// The runtime's vertical blank (its service thread, the guest lock held, as the kernel runs an ISR): the XDK's
// interrupt runs the vblank callback at every vertical blank and the swap callback at the one a present's flip
// happened on. A title's frame loop that waits on a counter its vblank callback moves (Halo's) needs this
// clock: callbacks run only from presents would never move it while the loop waits before presenting.
// The hook runs at a safe point of whichever thread holds the lock (or on the service thread), and the callbacks run
// on the stack the runtime's interrupt work runs on (irq.h wl_xb_service_work_esp), as the Xbox runs a DPC on its
// own stack: a safe point can come in the middle of a translated function (a device access, a loop's back edge)
// whose esp the generated code keeps in a local and has not stored back, so the interrupted thread's stack below
// its g_esp holds that function's pushes and locals (run there, the callbacks overwrote them: Halo's USB code then
// followed a broken done queue, 0x0deb54f8 in sub_001D5886, and other code crashed on its own clobbered locals).
// Every register comes back as it was ("d3d8vblankold": on the interrupted stack, as before). The XDK runs the
// callbacks in its interrupt's DPC, so not while the thread holds the IRQL at DISPATCH_LEVEL or above (the KPCR's
// Irql, xbox/kernel): those vertical blanks are owed and counted at the next one that can run them (Halo raises it
// around work its callback shares).
#define D3G_KPCR_IRQL 0x24u
#define D3G_DISPATCH_LEVEL 2u
static void live_vblank(void *user) {
    (void)user;
    if (!g_d3g.on || !g_d3g.vblank_live || g_d3g.dev == NULL) {
        return;
    }
    const WlXbThread *t = wl_xb_current();
    if (g_d3g.in_vblank || (t != NULL && t->kpcr != 0 && wl_xb_rd8(t->kpcr + D3G_KPCR_IRQL) >= D3G_DISPATCH_LEVEL)) {
        g_d3g.vblanks_owed++;
        return;
    }
    g_d3g.vblank_count += g_d3g.vblanks_owed; // (the ones a raised IRQL held back: the counter moves on by them)
    g_d3g.vblanks_owed = 0;
    uint32_t swapped = g_d3g.swap_pending;
    g_d3g.swap_pending = 0;
    WlXbCpu saved;
    wl_xb_cpu_save(&saved);
    uint32_t stack = g_d3g.vblank_esp != 0 ? g_d3g.vblank_esp : wl_xb_service_work_esp();
    if (t != NULL && !t->is_service && t->kernel_depth == 0 && g_d3g.vblanks_in_code++ == 0) {
        // (the first that came inside translated code, whose stack below g_esp may be live)
        WL_LOG_I(D3G_TAG, "vertical blank callbacks: the first at a safe point in translated code (thread %u, esp "
                          "%08x): run on %s",
                 (unsigned)t->id, (unsigned)g_esp,
                 !g_vblank_old && stack != 0 ? "the interrupt work's stack" : "its stack (d3d8vblankold)");
    }
    if (!g_vblank_old && stack != 0) {
        g_esp = stack;
    }
    g_d3g.in_vblank = 1;
    // (at DISPATCH_LEVEL, as a DPC: a callback that sets an event readies its waiter without switching to it in
    // the middle of the interrupted thread's work; Halo's sets one every other vertical blank)
    uint32_t kpcr = t != NULL ? t->kpcr : 0u;
    uint8_t irql = kpcr != 0 ? wl_xb_rd8(kpcr + D3G_KPCR_IRQL) : 0u;
    if (kpcr != 0) {
        wl_xb_wr8(kpcr + D3G_KPCR_IRQL, D3G_DISPATCH_LEVEL);
    }
    vblank_callbacks(swapped > 3u ? 3 : (int)swapped);
    if (kpcr != 0) {
        wl_xb_wr8(kpcr + D3G_KPCR_IRQL, irql);
    }
    g_d3g.in_vblank = 0;
    wl_xb_cpu_load(&saved);
}
void wl_d3g_dev_vblank_run(void) {
    live_vblank(NULL);
}
int wl_d3g_dev_vblank_start(void) {
    static int hooked;
    if (!hooked) {
        WlResult r = wl_xb_service_add_vblank_hook(live_vblank, NULL);
        if (r != WL_OK) {
            WL_LOG_W(D3G_TAG, "no vertical-blank hook (%s): the callbacks run at each present", wl_result_name(r));
            return r;
        }
        hooked = 1;
    }
    g_d3g.vblank_live = 1;
    return 0;
}
// Present(pSourceRect, pDestRect, pUnused, pUnused2) (3911), Swap(Flags) (4361 on)
static uint32_t f_present(WlD3d8Fn fn) {
    wl_d3g_sync_frame(1); // (the arrays compared whether trusted or not; a present towards the trust: glue3)
    wl_d3d8_present(g_d3g.dev);
    wl_xb_gpu_count_present(); // (the runtime's frame-rate report and freeze watch: xbox/gpu's model shows none)
    g_d3g.swap_count++;
#if !defined(__wii__)
    wl_d3g_ltcg_calls_report((uint32_t)g_d3g.swap_count);
    {
        // (a diagnostic, the host's: WL_XB_D3D8_TRACE_AT=<file>:<draws>: once the file exists, the next <draws>
        // draws are traced and the file is removed, so a run's trace starts where a person
        // or a script watching its log wants it)
        static char path[512];
        static unsigned draws = 0, look = 0;
        static int init = 0;
        if (!init) {
            const char *e = getenv("WL_XB_D3D8_TRACE_AT");
            const char *colon = e != NULL ? strrchr(e, ':') : NULL;
            init = 1;
            if (colon != NULL && (size_t)(colon - e) < sizeof path) {
                memcpy(path, e, (size_t)(colon - e));
                path[colon - e] = '\0';
                draws = (unsigned)strtoul(colon + 1, NULL, 10);
            }
        }
        if (draws != 0 && ++look % 30u == 0u) {
            FILE *f = fopen(path, "rb");
            if (f != NULL) {
                fclose(f);
                remove(path);
                wl_d3d8_trace(g_d3g.dev, 0, draws); // (from the next draw on)
                WL_LOG_I(D3G_TAG, "trace: %u draws from present %u on", draws, (unsigned)g_d3g.swap_count);
            }
}

        // (a diagnostic, the host's: WL_XB_D3D8_TRACE_EVERY=<presents>:<draws> logs that many draws after
        // every that many presents: a frame of a scene a run reaches at no frame known before)
        static unsigned every_p = 1, every_d = 0;
        if (every_p == 1u) {
            const char *e = getenv("WL_XB_D3D8_TRACE_EVERY");
            every_p = 0;
            if (e == NULL || sscanf(e, "%u:%u", &every_p, &every_d) != 2) {
                every_p = 0;
            }
        }
        if (every_p != 0 && g_d3g.swap_count % every_p == 0) {
            wl_d3d8_trace(g_d3g.dev, 0, every_d);
}

        // (a diagnostic, the host's: WL_XB_D3D8_TRACE_AT=<seconds>:<draws> logs that many draws from the first
        // present that many seconds of the host's clock after the first; for scenes whose frame number varies)
        static double at = -1.0, start = 0.0;
        static unsigned at_draws;
        struct timespec ts;
        timespec_get(&ts, TIME_UTC);
        double now = (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
        if (at < 0.0) {
            const char *t = getenv("WL_XB_D3D8_TRACE_AT");
            at = 0.0;
            start = now;
            if (t == NULL || sscanf(t, "%lf:%u", &at, &at_draws) != 2 || at <= 0.0) {
                at = 0.0;
            }
        }
        if (at > 0.0 && now - start >= at) {
            at = 0.0;
            wl_d3d8_trace(g_d3g.dev, 0, at_draws);
        }
    }
    {
        // (a diagnostic, the host's: WL_XB_D3D8_TEXSTATS=<presents> logs the textures' checks every that many)
        static int every = -1;
        if (every < 0) {
            const char *e = getenv("WL_XB_D3D8_TEXSTATS");
            every = e != NULL ? atoi(e) : 0;
        }
        if (every > 0 && g_d3g.swap_count % (uint32_t)every == 0) {
            WlD3d8DrawStats st;
            WlD3d8MemoryStats ms;
            wl_d3d8_draw_stats(g_d3g.dev, &st);
            wl_d3d8_memory_stats(g_d3g.dev, &ms);
            WL_LOG_I(D3G_TAG, "textures at present %u: made %u checked %u (%u KB) watched %u remade %u (in a frame %u);"
                     " retired %u (at most %u, %u KB), waits for room %u, failed %u; moved off an old copy's address"
                     " %u, kept there %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.textures_made, (unsigned)st.textures_checked,
                     (unsigned)st.textures_checked_kb,
                     (unsigned)st.textures_watched, (unsigned)st.textures_remade, (unsigned)st.textures_remade_in_frame,
                     (unsigned)ms.retired, (unsigned)ms.retired_peak, (unsigned)(ms.retired_peak_bytes >> 10),
                     (unsigned)ms.retire_waits, (unsigned)ms.failed, (unsigned)ms.readdressed,
                     (unsigned)ms.readdress_kept);
            // (and what reached GX's direct layer, its primitives against the program draws, and the
            // direct draws it refused: Burnout 3's race drew ~1300 programs a frame and GX got ~31 primitives)
            WlGxDirectStats gs;
            wl_gx_direct_stats(&gs);
            WL_LOG_I(D3G_TAG, "vertex programs at present %u: %u compiled (%u ahead of time); draws %u (%u compiled, %u"
                     " transform unit, probed %u; the processor's by shape %u, draw %u, probe %u; colours once %u), vertices %u;"
                     " GX primitives %u, direct draws refused %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.vsh_programs, (unsigned)st.vsh_native,
                     (unsigned)st.vsh_draws, (unsigned)st.vsh_native_draws, (unsigned)st.vsh_xf_draws,
                     (unsigned)st.vsh_probes, (unsigned)st.vsh_cpu_shape, (unsigned)st.vsh_cpu_draw,
                     (unsigned)st.vsh_cpu_probe, (unsigned)st.vsh_once_draws, (unsigned)st.vsh_vertices,
                     (unsigned)gs.draws, (unsigned)wl_gx_fb_counts[WL_GX_FB_DIRECT_DRAW_REFUSED]);
            WL_LOG_I(D3G_TAG, "vertex programs' words at present %u: draws %u, texgen %u (coordinates %u, sent %u), probes %u;"
                     " coordinates made (thousands) by the processor %u (sphere maps %u, draws finished by GX %u),"
                     " by GX %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.vsh2_words, (unsigned)st.vsh2_tg_draws,
                     (unsigned)st.vsh2_tg_stages, (unsigned)st.vsh2_tg_sent, (unsigned)st.vsh2_tg_probes,
                     (unsigned)st.vsh2_cpu_kcoords, (unsigned)st.vsh2_sphere_kcoords, (unsigned)st.vsh2_sphere_xf,
                     (unsigned)st.vsh2_tg_kcoords);
            WL_LOG_I(D3G_TAG, "vertex buffers' arrays at present %u: asked %u, drawn %u (vertices %u, references %u);"
                     " seen %u, made %u (%u KB), changed %u, given up %u (for room %u), no room %u, region given back %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.vbc_asked, (unsigned)st.vbc_draws,
                     (unsigned)st.vbc_vertices, (unsigned)st.vbc_refs, (unsigned)st.vbc_seen, (unsigned)st.vbc_made,
                     (unsigned)st.vbc_made_kb, (unsigned)st.vbc_changed, (unsigned)st.vbc_dropped,
                     (unsigned)st.vbc_evicted, (unsigned)st.vbc_nomem, (unsigned)st.vbc_region_given);
            WL_LOG_I(D3G_TAG, "skinned programs at present %u: draws on GX's matrix palette %u (vertices %u, keys %u,"
                     " matrices %u, orthographic %u); the processor's by keys %u, matrices %u, probes %u, draw %u (vertices %u)",
                     (unsigned)g_d3g.swap_count, (unsigned)st.skin_draws, (unsigned)st.skin_vertices,
                     (unsigned)st.skin_keys, (unsigned)st.skin_slots, (unsigned)st.skin_ortho, (unsigned)st.skin_cpu_keys,
                     (unsigned)st.skin_cpu_slots, (unsigned)st.skin_cpu_probe, (unsigned)st.skin_cpu_draw,
                     (unsigned)st.skin_cpu_vertices);
            WL_LOG_I(D3G_TAG, "skintex at present %u: palette draws split %u (vertices %u, pieces %u), GX's sphere maps %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.skin_split_draws, (unsigned)st.skin_split_vertices,
                     (unsigned)st.skin_split_pieces, (unsigned)st.skin_sphere_xf);
            WL_LOG_I(D3G_TAG, "draws' own work at present %u: the processor's perspective %u, orthographic %u (as they"
                     " are %u, every w the same %u), culled %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.perspective, (unsigned)st.orthographic, (unsigned)st.self_ortho_kept,
                     (unsigned)st.self_ortho_flat, (unsigned)st.culled);
            WL_LOG_I(D3G_TAG, "colour 0 by GX's lighting at present %u: draws %u (on the matrix palette %u), vertices %u;"
                     " the processor's by a normal %u, a matrix %u, a colour %u, other %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.lit_draws, (unsigned)st.lit_palette,
                     (unsigned)st.lit_vertices, (unsigned)st.lit_cpu_normal, (unsigned)st.lit_cpu_matrix,
                     (unsigned)st.lit_cpu_color, (unsigned)st.lit_cpu_other);
            WL_LOG_I(D3G_TAG, "vertex buffers' inputs kept at present %u: asked %u (vertices %u), drawn %u (vertices %u);"
                     " seen %u, made %u (%u KB), changed %u, given up for room %u, no room %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.fc_asked, (unsigned)st.fc_asked_vertices, (unsigned)st.fc_draws,
                     (unsigned)st.fc_vertices, (unsigned)st.fc_seen, (unsigned)st.fc_made, (unsigned)st.fc_made_kb,
                     (unsigned)st.fc_changed, (unsigned)st.fc_evicted, (unsigned)st.fc_nomem);
            WL_LOG_I(D3G_TAG, "plans at present %u: probes made %u, kept %u (compared %u); skinned keys made %u, kept %u,"
                     " draws of every key kept %u", (unsigned)g_d3g.swap_count, (unsigned)st.vsh_probes,
                     (unsigned)(st.plan_probes_same + st.plan_probes_compared), (unsigned)st.plan_probes_compared,
                     (unsigned)st.plan_keys_made, (unsigned)st.plan_keys_kept, (unsigned)st.plan_skin_kept);
            WL_LOG_I(D3G_TAG, "approxenv at present %u: draws from the arrays with words made from the vertices %u"
                     " (vertices %u, lit %u), arrays not kept for a normal %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.env_draws, (unsigned)st.env_vertices, (unsigned)st.env_lit,
                     (unsigned)st.env_refused);
            WL_LOG_I(D3G_TAG, "approxskin at present %u: colour 1 by GX %u draws, reflections by GX %u, vertices %u, not run %u;"
                     " the processor's by the eye near %u, a colour %u, matrices %u, other %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.approx_d1_draws, (unsigned)st.approx_tex_draws,
                     (unsigned)st.approx_vertices, (unsigned)st.approx_norun_draws, (unsigned)st.approx_cpu_near,
                     (unsigned)st.approx_cpu_color, (unsigned)st.approx_cpu_slots, (unsigned)st.approx_cpu_other);
            WL_LOG_I(D3G_TAG, "spheremap at present %u: reflections by GX %u draws, vertices %u; camera maps made %u, spent %u,"
                     " busy %u, no room %u; the processor's for no map %u, the check %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.sm_draws, (unsigned)st.sm_vertices, (unsigned)st.sm_made,
                     (unsigned)st.sm_spent, (unsigned)st.sm_busy, (unsigned)st.sm_no_room, (unsigned)st.sm_cpu_map,
                     (unsigned)st.sm_cpu_check);
            WL_LOG_I(D3G_TAG, "particles at present %u: keyed draws %u (vertices %u, keys %u, probe vertices %u); the"
                     " processor's for few vertices %u, many keys %u, a check %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.keyed_draws, (unsigned)st.keyed_vertices,
                     (unsigned)st.keyed_keys, (unsigned)st.keyed_probes, (unsigned)st.keyed_cpu_few,
                     (unsigned)st.keyed_cpu_many, (unsigned)st.keyed_cpu_check);
            {
                // (skinkeys: a skinned program's draws by where their vertices' work went, draws/vertices each)
                static const char *const why[WL_D3D8_SKW_COUNT] = {
                    "GX", "keys", "probe", "slots", "small", "off", "lit-none", "lit-normal", "lit-matrix", "lit-colour",
                    "lit-other", "fog", "near", "colour1", "split", "rest"};
                char line[640];
                int at = 0, k;

                for (k = 0; k < WL_D3D8_SKW_COUNT && at < (int)sizeof line - 48; k++) {
                    at += snprintf(line + at, sizeof line - (size_t)at, " %s %u/%u", why[k], (unsigned)st.skw_draws[k],
                                   (unsigned)st.skw_vertices[k]);
                }
                WL_LOG_I(D3G_TAG, "skinkeys at present %u:%s; blended draws %u (pairs %u, probe vertices %u), the"
                         " processor's for pairs %u, a check %u; lit normals refused %u; colour 1 and reflections"
                         " made from the position and normal %u (vertices %u)",
                         (unsigned)g_d3g.swap_count, line, (unsigned)st.skw_wide_draws, (unsigned)st.skw_wide_pairs,
                         (unsigned)st.skw_wide_probes, (unsigned)st.skw_wide_cpu_pairs, (unsigned)st.skw_wide_cpu_check,
                         (unsigned)st.skw_lit_refused, (unsigned)st.skw_eval_draws, (unsigned)st.skw_eval_vertices);
                WL_LOG_I(D3G_TAG, "skin4 at present %u: of those copied from an earlier frame's %u (vertices %u), kept %u,"
                         " moved %u", (unsigned)g_d3g.swap_count, (unsigned)st.skin4_hit_draws,
                         (unsigned)st.skin4_hit_vertices, (unsigned)st.skin4_kept_draws,
                         (unsigned)st.skin4_moved_draws); // (skin4: skin_memo.c)
                WL_LOG_I(D3G_TAG, "skinrest at present %u: point-lit draws %u (lights %u), alphas of the world position"
                         " %u, depths the camera's %u; the processor's for the eye space %u, a cone %u, many lights %u",
                         (unsigned)g_d3g.swap_count, (unsigned)st.skr_point_draws, (unsigned)st.skr_point_lights,
                         (unsigned)st.skr_slice_draws, (unsigned)st.skr_zconst_draws, (unsigned)st.skr_cpu_eye,
                         (unsigned)st.skr_cpu_spot, (unsigned)st.skr_cpu_many);
                WL_LOG_I(D3G_TAG, "litplan at present %u: blended draws in one pass %u (vertices %u), alpha slices"
                         " compiled %u", (unsigned)g_d3g.swap_count, (unsigned)st.lp_one_draws,
                         (unsigned)st.lp_one_vertices, (unsigned)st.lp_slice_draws);
            }
            WL_LOG_I(D3G_TAG, "vbmem at present %u: the arena %u KB used (at most %u), largest free %u KB; arrays %u KB"
                     " (at most %u), lent %u KB (%u times, given back %u), skipped %u, no slot %u; inputs %u KB (at most %u),"
                     " lent %u KB (%u times, given back %u), skipped %u, no slot %u",
                     (unsigned)g_d3g.swap_count, (unsigned)(ms.used >> 10), (unsigned)(ms.peak >> 10),
                     (unsigned)(ms.largest_free >> 10), (unsigned)st.vbc_used_kb, (unsigned)st.vbc_peak_kb,
                     (unsigned)st.vbc_lent_kb, (unsigned)st.vbc_lends, (unsigned)st.vbc_lent_back,
                     (unsigned)st.vbc_full_skips, (unsigned)st.vbc_slots_full, (unsigned)st.fc_used_kb,
                     (unsigned)st.fc_peak_kb, (unsigned)st.fc_lent_kb, (unsigned)st.fc_lends, (unsigned)st.fc_lent_back,
                     (unsigned)st.fc_full_skips, (unsigned)st.fc_slots_full);
            WL_LOG_I(D3G_TAG, "rigidskin at present %u: skinned draws made rigid %u (vertices %u, between nodes %u),"
                     " left exact %u", (unsigned)g_d3g.swap_count, (unsigned)st.rs_draws, (unsigned)st.rs_vertices,
                     (unsigned)st.rs_moved, (unsigned)st.rs_refused);
            WL_LOG_I(D3G_TAG, "skinarrays at present %u: asked %u, seen %u, made %u (%u KB), drawn %u (vertices %u,"
                     " references %u, stand-ins %u), refused %u, missed %u, bytes again %u, no room %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.ska_asked, (unsigned)st.ska_seen, (unsigned)st.ska_made,
                     (unsigned)st.ska_made_kb, (unsigned)st.ska_draws, (unsigned)st.ska_vertices, (unsigned)st.ska_refs,
                     (unsigned)st.ska_standins, (unsigned)st.ska_refused, (unsigned)st.ska_missed,
                     (unsigned)st.ska_rebuilt, (unsigned)st.ska_nomem);
            WL_LOG_I(D3G_TAG, "planmemo at present %u: draws planned from kept work %u (vertices %u), kept %u,"
                     " changed %u", (unsigned)g_d3g.swap_count, (unsigned)st.pm_kept_draws,
                     (unsigned)st.pm_kept_vertices, (unsigned)st.pm_made, (unsigned)st.pm_changed);
            WL_LOG_I(D3G_TAG, "dlist at present %u: indices kept %u (entries %u, written %u); lists made %u (%u KB),"
                     " called %u (vertices %u, %u KB read by GX), made again %u, refused %u, no room %u, failed %u; stored into, the"
                     " same bytes %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.dl_known, (unsigned)st.dl_entries,
                     (unsigned)st.dl_written, (unsigned)st.dl_made, (unsigned)st.dl_made_kb, (unsigned)st.dl_calls,
                     (unsigned)st.dl_call_vertices, (unsigned)st.dl_call_kb, (unsigned)st.dl_remade,
                     (unsigned)st.dl_refused, (unsigned)st.dl_nomem, (unsigned)st.dl_failed, (unsigned)st.dl_same);
            WL_LOG_I(D3G_TAG, "vbroom at present %u: the arrays' columns taken from another entry %u, made %u, found with"
                     " other words %u; columns %u KB; arrays given up for more value %u", (unsigned)g_d3g.swap_count,
                     (unsigned)st.vbr_col_shared, (unsigned)st.vbr_col_made, (unsigned)st.vbr_col_newer,
                     (unsigned)st.vbr_col_kb, (unsigned)st.vbr_value_drops);
            WL_LOG_I(D3G_TAG, "sphere2 at present %u: draws whose coordinates read constants asked for from the arrays %u,"
                     " their key not yet seen %u; drawn from the arrays %u (vertices %u)", (unsigned)g_d3g.swap_count,
                     (unsigned)st.s2_asked, (unsigned)st.s2_unseen, (unsigned)st.s2_draws, (unsigned)st.s2_vertices);
            WL_LOG_I(D3G_TAG, "texbind at present %u: colour-indexed binds %u, held %u; binds held in all %u",
                     (unsigned)g_d3g.swap_count, (unsigned)st.tb_c8_binds, (unsigned)st.tb_c8_held,
                     (unsigned)st.binds_held);
        }
    }
#endif
    if (g_d3g.vblank_live) {
        g_d3g.swap_pending++; // (the next vertical blank flips it)
    } else {
        vblank_callbacks(1);
    }
    return fn == WL_D3D8_FN_D3DDevice_Swap ? g_d3g.swap_count : D3G_S_OK;
}
static uint32_t f_block_vblank(WlD3d8Fn fn) {
    uint64_t t0 = wl_platform_time_us();

    (void)fn;
    if (!g_d3g.vblank_live || !wl_xb_vblank_wait(100u)) {
        vblank_callbacks(0); // (no clock, or none could be waited for: one now)
    }
    wl_d3d8_wait_note(g_d3g.dev, WL_D3D8_WAIT_VBLANK, t0); // (the device's 300-frame line of waits)
    return 0;
}
static uint32_t f_set_callback(WlD3d8Fn fn) { // SetVerticalBlankCallback / SetSwapCallback(pCallback)
    if (fn == WL_D3D8_FN_D3DDevice_SetSwapCallback) {
        g_d3g.swap_cb = wl_d3g_arg(0);
    } else {
        g_d3g.vblank_cb = wl_d3g_arg(0);
    }
    return 0;
}
static uint32_t f_insert_callback(WlD3d8Fn fn) { // (Type, pCallback, Context): at once
    (void)fn;
    call_guest(wl_d3g_arg(1), wl_d3g_arg(2));
    return 0;
}
static uint32_t f_insert_fence(WlD3d8Fn fn) {
    (void)fn;
    return ++g_d3g.fence;
}

// ---- Surfaces and targets ---------------------------------------------------------------------------------------

// GetBackBuffer(BackBuffer, Type, ppBackBuffer), GetBackBuffer2(BackBuffer), GetRenderTarget(pp),
// GetRenderTarget2(), GetDepthStencilSurface(pp), GetDepthStencilSurface2(): referenced as the Xbox's are
static uint32_t f_get_surface(WlD3d8Fn fn) {
    uint32_t va, pp = 0;
    int two = 0;
    switch (fn) {
    case WL_D3D8_FN_D3DDevice_GetBackBuffer: va = g_d3g.back_va; pp = wl_d3g_arg(2); break;
    case WL_D3D8_FN_D3DDevice_GetBackBuffer2: va = g_d3g.back_va; two = 1; break;
    case WL_D3D8_FN_D3DDevice_GetRenderTarget: va = g_d3g.render_target_va; pp = wl_d3g_arg(0); break;
    case WL_D3D8_FN_D3DDevice_GetRenderTarget2: va = g_d3g.render_target_va; two = 1; break;
    case WL_D3D8_FN_D3DDevice_GetDepthStencilSurface: va = g_d3g.z_va; pp = wl_d3g_arg(0); break;
    default: va = g_d3g.z_va; two = 1; break;
    }
    addref(va);
    if (two) {
        return va;
    }
    if (pp != 0) {
        wl_xb_wr32(pp, va);
    }
    return va != 0 ? D3G_S_OK : D3G_E_NOTFOUND;
}
// SetRenderTarget(pRenderTarget, pNewZStencil), SetRenderTargetFast(pRenderTarget, pNewZStencil, Flags)
static uint32_t f_set_render_target(WlD3d8Fn fn) {
    (void)fn;
    uint32_t rt = wl_d3g_arg(0), z = wl_d3g_arg(1);
    if (rt != 0) {
        g_d3g.render_target_va = rt;
    }
    g_d3g.z_va = z;
    WlD3d8Image color, depth;
    wl_d3g_image(g_d3g.render_target_va, 0, &color);
    wl_d3g_image(z, 0, &depth);
#if !defined(__wii__)
    {
        static int every = -1; // (the host's diagnostic WL_XB_D3D8_CLEARLOG, f_clear: the targets set too)
        if (every < 0) {
            const char *e = getenv("WL_XB_D3D8_CLEARLOG");
            every = e != NULL ? atoi(e) : 0;
        }
        if (every > 0 && g_d3g.swap_count % (uint32_t)every == 0) {
            WL_LOG_I(D3G_TAG, "target %u: %08x data %08x format %08x size %08x z %08x data %08x format %08x size %08x",
                     (unsigned)g_d3g.swap_count, (unsigned)g_d3g.render_target_va, (unsigned)color.data_va,
                     (unsigned)color.format, (unsigned)color.size, (unsigned)z, (unsigned)depth.data_va,
                     (unsigned)depth.format, (unsigned)depth.size);
        }
    }
#endif
    wl_d3d8_set_render_target(g_d3g.dev, g_d3g.render_target_va == g_d3g.back_va ? NULL : &color, z != 0 ? &depth : NULL);
    if (!s_rtview_old) { // (the viewport the whole target, the scissors off, as D3D's SetRenderTarget)
        uint32_t w = g_d3g.back_w, h = g_d3g.back_h;
        if (g_d3g.render_target_va != g_d3g.back_va) {
            wl_d3g_res_dims(g_d3g.render_target_va, &w, &h);
        }
        if (w != 0 && h != 0) {
            WlD3d8Viewport vp = {0, 0, w, h, 0.0f, 1.0f};
            wl_d3d8_set_viewport(g_d3g.dev, &vp);
            wl_d3d8_set_scissors(g_d3g.dev, 0, 0, NULL);
        }
    }
    wl_d3g_ltcg_device_sync(); // (an LTCG title's inlined GetRenderTarget reads the device structure)
    wl_d3g_ltcg_viewport_sync(); // (... and its inlined GetViewport)
    return 0;
}

// ---- Visibility tests --------------------------------------------------------------------------------------------
// The device counts no samples: every test reads as the whole back buffer visible.

static uint32_t f_end_visibility(WlD3d8Fn fn) { // EndVisibilityTest(Index)
    (void)fn;
    g_d3g.visibility_index = wl_d3g_arg(0);
    return 0;
}
static uint32_t f_visibility_result(WlD3d8Fn fn) { // GetVisibilityTestResult(Index, pResult, pTimeStamp)
    (void)fn;
    uint32_t pr = wl_d3g_arg(1), pt = wl_d3g_arg(2);
    if (pr != 0) {
        wl_xb_wr32(pr, g_d3g.back_w * g_d3g.back_h);
    }
    if (pt != 0) {
        wl_xb_wr32(pt, 0);
        wl_xb_wr32(pt + 4u, 0);
    }
    return 0;
}

// ---- The push-buffer API (not supported) --------------------------------------------------------------------------

static bool s_push_old;                // the switch d3d8pushold (at the file's end)
static uint32_t push_end(uint32_t end); // EndPush's inline arrays drawn (at the file's end)
static bool s_pb_old;                  // the switch d3d8pbold (at the file's end)
static uint32_t pb_run(uint32_t pb, uint32_t fixup); // RunPushBuffer (at the file's end)

static uint32_t f_push(WlD3d8Fn fn) {
    if (!s_push_old && (fn == WL_D3D8_FN_D3DDevice_BeginPush || fn == WL_D3D8_FN_D3DDevice_EndPush)) {
        if (fn == WL_D3D8_FN_D3DDevice_EndPush) {
            return push_end(wl_d3g_arg(0));
        }
        if (4u * (uint64_t)wl_d3g_arg(0) > g_d3g.push_scratch_bytes) {
            WL_LOG_E(D3G_TAG, "a push of %u words is more than the scratch holds", (unsigned)wl_d3g_arg(0));
        }
        return g_d3g.push_scratch_va;
    }
    if (!s_pb_old && fn == WL_D3D8_FN_D3DDevice_RunPushBuffer) { // (at the file's end)
        return pb_run(wl_d3g_arg(0), wl_d3g_arg(1));
    }
    wl_d3g_log_once(fn, "not supported (push buffers): ignored");
    switch (fn) {
    case WL_D3D8_FN_D3DDevice_BeginPush:      // (Count): where to write Count words
    case WL_D3D8_FN_D3DDevice_BeginStateBig:  // (Count)
    case WL_D3D8_FN_D3DDevice_MakeSpace: {    // ()
        uint32_t words = fn == WL_D3D8_FN_D3DDevice_MakeSpace ? 0 : wl_d3g_arg(0);
        if (4u * (uint64_t)words > g_d3g.push_scratch_bytes) {
            WL_LOG_E(D3G_TAG, "a push of %u words is more than the scratch holds", (unsigned)words);
        }
        return g_d3g.push_scratch_va;
    }
    default: return 0;
    }
}

// ---- pixel shader constants, the field's status, the viewport's offset and scale ----------------------

// SetPixelShaderConstant: f_set_ps_constant above
// GetDisplayFieldStatus(pFieldStatus): D3DFIELD_STATUS {Field, VBlankCount}: progressive, the vertical blanks so far
static uint32_t f_field_status(WlD3d8Fn fn) {
    (void)fn;
    uint32_t p = wl_d3g_arg(0);
    if (p != 0 && wl_xb_range_ok(p, 8u)) {
        wl_xb_wr32(p, 3u); // D3DFIELD_PROGRESSIVE
        wl_xb_wr32(p + 4u, g_d3g.vblank_count);
    }
    return 0;
}
// GetViewportOffsetAndScale(pOffset, pScale): the two D3DVECTOR4s the viewport's constants c[-37], c[-38] hold
static uint32_t f_viewport_offset_scale(WlD3d8Fn fn) {
    (void)fn;
    uint32_t po = wl_d3g_arg(0), ps = wl_d3g_arg(1);
    float c[8];
    wl_d3d8_get_vertex_shader_constant(g_d3g.dev, -38, c, 2u);
    for (unsigned i = 0; i < 4u; i++) {
        uint32_t w[2];
        memcpy(&w[0], &c[4u + i], 4);
        memcpy(&w[1], &c[i], 4);
        if (po != 0) {
            wl_xb_wr32(po + 4u * i, w[0]);
        }
        if (ps != 0) {
            wl_xb_wr32(ps + 4u * i, w[1]);
        }
    }
    return 0;
}

// ---- CopyRects ---------------------------------------------------------------------------------------------------
// CopyRects(pSourceSurface, pSourceRectsArray, cRects, pDestinationSurface, pDestPointsArray) (the XDK's reference):
// rectangles of one surface into another of the same format, each at its point (NULL points: where it was); NULL
// rectangles and points: the whole surface. Surfaces in memory are copied here, a row at a time (a swizzled or
// compressed one only whole, as the XDK allows). The front and back buffers are one surface here (GetBackBuffer2(-1)
// gives the back buffer), so MC3's copy of the front buffer into the back one at a load has nothing to do. A copy
// from or to the target set (the device draws it in the EFB) is not done: logged once. The switch d3d8copyrectsold
// (WL_XB_D3D8COPYRECTSOLD=1): not replaced, as before.
static bool s_copyrects_old;
static uint32_t s_copyrects_calls;

static bool copy_box(uint32_t s_va, uint32_t s_pitch, uint32_t d_va, uint32_t d_pitch, uint32_t row_bytes,
                     uint32_t rows) {
    if (rows == 0 || row_bytes == 0) {
        return true;
    }
    uint32_t s_end = s_pitch * (rows - 1u) + row_bytes, d_end = d_pitch * (rows - 1u) + row_bytes;
    if (!wl_xb_range_ok(s_va, s_end) || !wl_xb_range_ok(d_va, d_end)) {
        return false;
    }
    for (uint32_t y = 0; y < rows; y++) {
        memmove(wl_xb_ptr(d_va + d_pitch * y), wl_xb_ptr(s_va + s_pitch * y), row_bytes);
    }
    if (g_d3g.dev != NULL) {
        wl_d3d8_invalidate(g_d3g.dev, d_va, d_end); // (a texture over the copy is read again)
    }
    return true;
}

static uint32_t f_copy_rects(WlD3d8Fn fn) {
    if (s_copyrects_old) {
        wl_d3g_log_once(fn, "not replaced");
        return 0;
    }
    uint32_t src = wl_d3g_arg(0), rp = wl_d3g_arg(1), count = wl_d3g_arg(2), dst = wl_d3g_arg(3), pp = wl_d3g_arg(4);
    if (src == 0 || dst == 0) {
        return D3G_E_INVALIDCALL;
    }
    WlD3d8Image si, di;
    wl_d3g_image(src, 0, &si);
    wl_d3g_image(dst, 0, &di);
    uint32_t sw, sh, sp, sbits, dw, dh, dp, dbits;
    int slin, dlin;
    uint32_t sbytes = wl_d3g_res_level0(src, &sw, &sh, &sp, &sbits, &slin);
    uint32_t dbytes = wl_d3g_res_level0(dst, &dw, &dh, &dp, &dbits, &dlin);
    uint32_t back = 0, target = 0;
    if (g_d3g.back_va != 0) {
        back = wl_d3g_data_va(wl_xb_rd32(g_d3g.back_va + D3G_RES_DATA));
    }
    if (g_d3g.render_target_va != 0) {
        target = wl_d3g_data_va(wl_xb_rd32(g_d3g.render_target_va + D3G_RES_DATA));
    }
    s_copyrects_calls++;
    if (s_copyrects_calls <= 8u) {
        WL_LOG_I(D3G_TAG, "CopyRects %u: %ux%u fmt 0x%02X at 0x%08X -> %ux%u fmt 0x%02X at 0x%08X, %u rects%s%s",
                 (unsigned)s_copyrects_calls, (unsigned)sw, (unsigned)sh,
                 (unsigned)((si.format >> D3G_FMT_FORMAT_SHIFT) & 0xFFu), (unsigned)si.data_va, (unsigned)dw,
                 (unsigned)dh, (unsigned)((di.format >> D3G_FMT_FORMAT_SHIFT) & 0xFFu), (unsigned)di.data_va,
                 (unsigned)count, si.data_va == back ? " (from the back buffer)" : "",
                 di.data_va == back ? " (to the back buffer)" : "");
    }
    if (si.data_va == di.data_va) {
        return 0; // (the front buffer into the back one: one surface here)
    }
    if (si.data_va == back || di.data_va == back || si.data_va == target || di.data_va == target) {
        wl_d3g_log_once(fn, "from or to a render target: not done");
        return 0;
    }
    if ((((si.format ^ di.format) >> D3G_FMT_FORMAT_SHIFT) & 0xFFu) != 0) {
        return D3G_E_INVALIDCALL; // (the formats must match)
    }
    if (rp == 0 || pp == 0 || !slin || !dlin) {
        if (sbytes != dbytes || (slin && sp != dp)) {
            return D3G_E_INVALIDCALL; // (the whole surface: the same dimensions)
        }
        return copy_box(si.data_va, sbytes, di.data_va, dbytes, sbytes, 1u) ? 0 : D3G_E_INVALIDCALL;
    }
    uint32_t bpp = sbits / 8u;
    if (count > 4096u || bpp == 0) {
        return D3G_E_INVALIDCALL;
    }
    for (uint32_t i = 0; i < count; i++) {
        int32_t l = (int32_t)wl_xb_rd32(rp + 16u * i), t = (int32_t)wl_xb_rd32(rp + 16u * i + 4u);
        int32_t r = (int32_t)wl_xb_rd32(rp + 16u * i + 8u), b = (int32_t)wl_xb_rd32(rp + 16u * i + 12u);
        int32_t x = (int32_t)wl_xb_rd32(pp + 8u * i), y = (int32_t)wl_xb_rd32(pp + 8u * i + 4u);
        if (l < 0 || t < 0 || r <= l || b <= t || (uint32_t)r > sw || (uint32_t)b > sh || x < 0 || y < 0 ||
            (uint32_t)(x + (r - l)) > dw || (uint32_t)(y + (b - t)) > dh) {
            return D3G_E_INVALIDCALL; // (every rectangle inside both surfaces)
        }
        if (!copy_box(si.data_va + (uint32_t)t * sp + (uint32_t)l * bpp, sp,
                      di.data_va + (uint32_t)y * dp + (uint32_t)x * bpp, dp, (uint32_t)(r - l) * bpp,
                      (uint32_t)(b - t))) {
            return D3G_E_INVALIDCALL;
        }
    }
    return 0;
}

const D3gFn wl_d3g_dev_fns[WL_D3D8_FN_COUNT] = {
    [WL_D3D8_FN_Direct3D_CreateDevice] = f_create_device,
    [WL_D3D8_FN_Direct3D_GetAdapterDisplayMode] = f_display_mode,
    [WL_D3D8_FN_Direct3D_SetPushBufferSize] = f_nop,
    [WL_D3D8_FN_D3DDevice_AddRef] = f_one,
    [WL_D3D8_FN_D3DDevice_Release] = f_one,
    [WL_D3D8_FN_D3DDevice_GetDisplayMode] = f_display_mode,
    [WL_D3D8_FN_D3DDevice_SetTransform] = f_set_transform,
    [WL_D3D8_FN_D3DDevice_GetTransform] = f_get_transform,
    [WL_D3D8_FN_D3DDevice_MultiplyTransform] = f_multiply_transform,
    [WL_D3D8_FN_D3DDevice_SetViewport] = f_set_viewport,
    [WL_D3D8_FN_D3DDevice_GetViewport] = f_get_viewport,
    [WL_D3D8_FN_D3DDevice_SetScissors] = f_set_scissors,
    [WL_D3D8_FN_D3DDevice_SetMaterial] = f_set_material,
    [WL_D3D8_FN_D3DDevice_SetBackMaterial] = f_set_material,
    [WL_D3D8_FN_D3DDevice_SetLight] = f_set_light,
    [WL_D3D8_FN_D3DDevice_LightEnable] = f_light_enable,
    [WL_D3D8_FN_D3DDevice_SetTexture] = f_set_texture,
    [WL_D3D8_FN_D3DDevice_GetTexture] = f_get_stage_res,
    [WL_D3D8_FN_D3DDevice_GetTexture2] = f_get_stage_res,
    [WL_D3D8_FN_D3DDevice_SetPalette] = f_set_palette,
    [WL_D3D8_FN_D3DDevice_GetPalette] = f_get_stage_res,
    [WL_D3D8_FN_D3DDevice_GetPalette2] = f_get_stage_res,
    [WL_D3D8_FN_D3DDevice_SwitchTexture] = f_switch_texture,
    [WL_D3D8_FN_D3DDevice_SetStreamSource] = f_set_stream_source,
    [WL_D3D8_FN_D3DDevice_GetStreamSource] = f_get_stream_source,
    [WL_D3D8_FN_D3DDevice_GetStreamSource2] = f_get_stream_source,
    [WL_D3D8_FN_D3DDevice_SetIndices] = f_set_indices,
    [WL_D3D8_FN_D3DDevice_GetIndices] = f_get_indices,
    [WL_D3D8_FN_D3DDevice_GetIndices2] = f_get_indices,
    [WL_D3D8_FN_D3DDevice_CreateVertexShader] = f_create_vs,
    [WL_D3D8_FN_D3DDevice_DeleteVertexShader] = f_delete_vs,
    [WL_D3D8_FN_D3DDevice_SetVertexShader] = f_set_vs,
    [WL_D3D8_FN_D3DDevice_GetVertexShader] = f_get_vs,
    [WL_D3D8_FN_D3DDevice_GetVertexShaderSize] = f_get_vs_size,
    [WL_D3D8_FN_D3DDevice_LoadVertexShader] = f_load_vs,
    [WL_D3D8_FN_D3DDevice_LoadVertexShaderProgram] = f_load_vs_program,
    [WL_D3D8_FN_D3DDevice_SelectVertexShader] = f_select_vs,
    [WL_D3D8_FN_D3DDevice_SetVertexShaderConstant] = f_vs_constant,
    [WL_D3D8_FN_D3DDevice_SetVertexShaderConstant1] = f_vs_constant,
    [WL_D3D8_FN_D3DDevice_SetVertexShaderConstant1Fast] = f_vs_constant,
    [WL_D3D8_FN_D3DDevice_SetVertexShaderConstant4] = f_vs_constant,
    [WL_D3D8_FN_D3DDevice_SetVertexShaderConstantNotInline] = f_vs_constant,
    [WL_D3D8_FN_D3DDevice_SetVertexShaderConstantNotInlineFast] = f_vs_constant,
    [WL_D3D8_FN_D3DDevice_GetVertexShaderConstant] = f_get_vs_constant,
    [WL_D3D8_FN_D3DDevice_SetShaderConstantMode] = f_nop, // (the device has the 192 constants either way)
    [WL_D3D8_FN_D3DDevice_CreatePixelShader] = f_create_ps,
    [WL_D3D8_FN_D3DDevice_DeletePixelShader] = f_delete_ps,
    [WL_D3D8_FN_D3DDevice_SetPixelShader] = f_set_ps,
    [WL_D3D8_FN_D3DDevice_GetPixelShader] = f_get_ps,
    [WL_D3D8_FN_D3DDevice_SetPixelShaderProgram] = f_set_ps_program,
    [WL_D3D8_FN_D3DDevice_GetPixelShaderFunction] = f_get_ps_function,
    [WL_D3D8_FN_D3DDevice_DrawVertices] = f_draw,
    [WL_D3D8_FN_D3DDevice_DrawIndexedVertices] = f_draw,
    [WL_D3D8_FN_D3DDevice_DrawVerticesUP] = f_draw,
    [WL_D3D8_FN_D3DDevice_DrawIndexedVerticesUP] = f_draw,
    [WL_D3D8_FN_D3DDevice_Begin] = f_begin,
    [WL_D3D8_FN_D3DDevice_End] = f_end,
    [WL_D3D8_FN_D3DDevice_SetVertexData2f] = f_vertex_data,
    [WL_D3D8_FN_D3DDevice_SetVertexData4f] = f_vertex_data,
    [WL_D3D8_FN_D3DDevice_SetVertexData2s] = f_vertex_data,
    [WL_D3D8_FN_D3DDevice_SetVertexData4s] = f_vertex_data,
    [WL_D3D8_FN_D3DDevice_SetVertexData4ub] = f_vertex_data,
    [WL_D3D8_FN_D3DDevice_SetVertexDataColor] = f_vertex_data,
    [WL_D3D8_FN_D3DDevice_Clear] = f_clear,
    [WL_D3D8_FN_D3DDevice_Present] = f_present,
    [WL_D3D8_FN_D3DDevice_Swap] = f_present,
    [WL_D3D8_FN_D3DDevice_BlockUntilVerticalBlank] = f_block_vblank,
    [WL_D3D8_FN_D3DDevice_SetVerticalBlankCallback] = f_set_callback,
    [WL_D3D8_FN_D3DDevice_SetSwapCallback] = f_set_callback,
    [WL_D3D8_FN_D3DDevice_InsertCallback] = f_insert_callback,
    [WL_D3D8_FN_D3DDevice_InsertFence] = f_insert_fence,
    [WL_D3D8_FN_D3DDevice_IsFencePending] = f_nop,
    [WL_D3D8_FN_D3DDevice_BlockOnFence] = f_nop,
    [WL_D3D8_FN_D3DDevice_IsBusy] = f_nop,
    [WL_D3D8_FN_D3DDevice_BlockUntilIdle] = f_nop,
    [WL_D3D8_FN_D3DDevice_KickPushBuffer] = f_nop,
    [WL_D3D8_FN_D3DDevice_FlushVertexCache] = f_nop,
    [WL_D3D8_FN_D3DDevice_PrimeVertexCache] = f_nop,
    [WL_D3D8_FN_D3DDevice_Nop] = f_nop,
    [WL_D3D8_FN_D3DDevice_BeginScene] = f_nop,
    [WL_D3D8_FN_D3DDevice_EndScene] = f_nop,
    [WL_D3D8_FN_D3DDevice_SetFlickerFilter] = f_nop,
    [WL_D3D8_FN_D3DDevice_SetSoftDisplayFilter] = f_nop,
    [WL_D3D8_FN_D3DDevice_SetGammaRamp] = f_nop,
    [WL_D3D8_FN_D3DDevice_GetBackBuffer] = f_get_surface,
    [WL_D3D8_FN_D3DDevice_GetBackBuffer2] = f_get_surface,
    [WL_D3D8_FN_D3DDevice_GetRenderTarget] = f_get_surface,
    [WL_D3D8_FN_D3DDevice_GetRenderTarget2] = f_get_surface,
    [WL_D3D8_FN_D3DDevice_GetDepthStencilSurface] = f_get_surface,
    [WL_D3D8_FN_D3DDevice_GetDepthStencilSurface2] = f_get_surface,
    [WL_D3D8_FN_D3DDevice_SetRenderTarget] = f_set_render_target,
    [WL_D3D8_FN_D3DDevice_SetRenderTargetFast] = f_set_render_target,
    [WL_D3D8_FN_D3DDevice_BeginVisibilityTest] = f_nop,
    [WL_D3D8_FN_D3DDevice_EndVisibilityTest] = f_end_visibility,
    [WL_D3D8_FN_D3DDevice_GetVisibilityTestResult] = f_visibility_result,
    [WL_D3D8_FN_D3DDevice_BeginPush] = f_push,
    [WL_D3D8_FN_D3DDevice_EndPush] = f_push,
    [WL_D3D8_FN_D3DDevice_BeginPushBuffer] = f_push,
    [WL_D3D8_FN_D3DDevice_EndPushBuffer] = f_push,
    [WL_D3D8_FN_D3DDevice_RunPushBuffer] = f_push,
    [WL_D3D8_FN_D3DDevice_CreatePushBuffer] = f_push,
    [WL_D3D8_FN_D3DDevice_CreatePushBuffer2] = f_push,
    [WL_D3D8_FN_D3DDevice_BeginStateBig] = f_push,
    [WL_D3D8_FN_D3DDevice_MakeSpace] = f_push,
    [WL_D3D8_FN_D3DDevice_GetPushBufferOffset] = f_push,
    [WL_D3D8_FN_D3DDevice_GetPushDistance] = f_push,
    [WL_D3D8_FN_D3DDevice_CreateFixup] = f_push,
    [WL_D3D8_FN_D3DDevice_CreateFixup2] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_BeginFixup] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_CopyRects] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_EndFixup] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_EndVisibilityTest] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_Jump] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_RunPushBuffer] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_SetModelView] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_SetPalette] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_SetRenderState] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_SetRenderTarget] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_SetTexture] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_SetVertexBlendModelView] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_SetVertexShaderConstant] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_SetVertexShaderInput] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_SetVertexShaderInputDirect] = f_push,
    [WL_D3D8_FN_D3DPushBuffer_Verify] = f_push,
    [WL_D3D8_FN_D3DFixup_GetSize] = f_push,
    [WL_D3D8_FN_D3DFixup_GetSpace] = f_push,
    [WL_D3D8_FN_D3DFixup_Reset] = f_push,
    // pixel shader constants, the field's status, the viewport's offset and scale
    [WL_D3D8_FN_D3DDevice_SetPixelShaderConstant] = f_set_ps_constant,
    [WL_D3D8_FN_D3DDevice_GetDisplayFieldStatus] = f_field_status,
    [WL_D3D8_FN_D3DDevice_GetViewportOffsetAndScale] = f_viewport_offset_scale,
    // the adapter's modes
    [WL_D3D8_FN_Direct3D_GetAdapterModeCount] = f_adapter_mode_count,
    [WL_D3D8_FN_Direct3D_EnumAdapterModes] = f_enum_adapter_modes,
    // the tiles
    [WL_D3D8_FN_D3DDevice_SetTile] = f_set_tile,
    [WL_D3D8_FN_D3DDevice_GetTile] = f_get_tile,
    // CopyRects
    [WL_D3D8_FN_D3DDevice_CopyRects] = f_copy_rects,
};

// The functions here that run without the device (before Direct3D_CreateDevice).
int wl_d3g_dev_free_fn(WlD3d8Fn fn) {
    return fn == WL_D3D8_FN_Direct3D_CreateDevice || fn == WL_D3D8_FN_Direct3D_GetAdapterDisplayMode ||
           fn == WL_D3D8_FN_Direct3D_SetPushBufferSize || fn == WL_D3D8_FN_D3DDevice_GetDisplayMode ||
           fn == WL_D3D8_FN_D3DDevice_SetVerticalBlankCallback || fn == WL_D3D8_FN_D3DDevice_SetSwapCallback ||
           fn == WL_D3D8_FN_D3DDevice_InsertFence || fn == WL_D3D8_FN_D3DDevice_AddRef ||
           fn == WL_D3D8_FN_D3DDevice_Release || wl_d3g_dev_fns[fn] == f_nop || wl_d3g_dev_fns[fn] == f_push ||
           wl_d3g_dev_fns[fn] == f_adapter_mode_count || wl_d3g_dev_fns[fn] == f_enum_adapter_modes ||
           wl_d3g_dev_fns[fn] == f_set_tile || wl_d3g_dev_fns[fn] == f_get_tile;
}

void wl_d3g_dev_reset(void) {
    for (uint32_t i = 0; i < g_d3g.vs_count; i++) {
        vs_drop(i);
    }
    g_vs_decl = 0xFFFFFFFFu;
    if (g_d3g.dev != NULL) {
        wl_d3d8_destroy(g_d3g.dev);
        g_d3g.dev = NULL;
    }
}

// The off switch of the device's kept programs (device.h wl_d3d8_state_old): the boot's, before the device is made
void wl_d3d8_guest_state_old(void) {
    wl_d3d8_state_old();
}

// The off switch of a folded pixel shader's constants translated its way alone (device.h wl_d3d8_state2_old)
void wl_d3d8_guest_state2_old(void) {
    wl_d3d8_state2_old();
}

// The off switch of the binds and applies GX holds already not sent (device.h wl_d3d8_combine2_old)
void wl_d3d8_guest_combine2_old(void) {
    wl_d3d8_combine2_old();
}

void wl_d3d8_guest_drawself_old(void) {
    wl_d3d8_set_drawself_old(true); // (every device's: device.h)
}
void wl_d3d8_guest_skintex_old(void) {
    wl_d3d8_set_skintex_old(true); // (every device's: device.h, "d3d8skintexold")
}

// The off switch of psh3's texture and target lookups, audits and write-watch look (device.h wl_d3d8_psh3_old)
void wl_d3d8_guest_psh3_old(void) {
    g_psh3_old = true;
    wl_d3d8_psh3_old();
}

void wl_d3d8_guest_light_old(void) {
    g_light_old = true;
}
// The vertex buffers' converted inputs' budget (device.h wl_d3d8_set_fetchcache; 0: off, "d3d8fetchcacheold")
void wl_d3d8_guest_fetchcache(uint32_t kb) {
    g_fetchcache_kb = kb;
}
// The off switch of ffpath: SelectVertexShader(NULL, Address) leaves no shader, as before (g_vs_decl)
void wl_d3d8_guest_ffpath_old(void) {
    g_ffpath_old = true;
    WL_LOG_I(D3G_TAG, "SelectVertexShader(NULL, ...) leaves no vertex shader, as before (d3d8ffold)");
}

void wl_d3d8_guest_plan_old(void) {
    g_plan_old = true;
}
// The off switch of texmem: each texture header's GX copy its own, as before (device.h wl_d3d8_set_texmem_old)
void wl_d3d8_guest_texmem_old(void) {
    wl_d3d8_set_texmem_old(true);
    WL_LOG_I(D3G_TAG, "each texture header's copy its own, as before (d3d8texmemold)");
}
// The off switch of approxenv: draws from the vertex buffers' arrays as before (device.h wl_d3d8_set_approxenv_old)
void wl_d3d8_guest_approxenv_old(void) {
    wl_d3d8_set_approxenv_old(true); // (every device's: "d3d8approxenvold")
}
// The off switch of approxskin: a skinned draw's colour 1 and reflection by the processor, as before
void wl_d3d8_guest_approxskin_old(void) {
    wl_d3d8_set_approxskin_old(true); // (every device's: device.h, "d3d8approxskinold")
}
// The off switch of spheremap: the eye's reflection about a normal the processor's at each vertex, as before
void wl_d3d8_guest_spheremap_old(void) {
    wl_d3d8_set_spheremap_old(true); // (every device's: device.h, "d3d8spheremapold")
}
// The off switch of particles: a keyed program run for every vertex, as before (device.h wl_d3d8_set_particles_old)
void wl_d3d8_guest_particles_old(void) {
    wl_d3d8_set_particles_old(true); // (every device's: "d3d8particlesold")
}
// The off switch of skinkeys: a skinned draw of more keys than the palette's table the processor's, as before
void wl_d3d8_guest_skinkeys_old(void) {
    wl_d3d8_set_skinkeys_old(true); // (every device's: device.h, "d3d8skinkeysold")
}
// The off switch of skinrest: point lights, an alpha of the world position and the camera's depth the processor's
void wl_d3d8_guest_skinrest_old(void) {
    wl_d3d8_set_skinrest_old(true); // (every device's: device.h, "d3d8skinrestold")
}
// The off switch of litplan: a blended draw's normals, positions and words in the passes before
void wl_d3d8_guest_litplan_old(void) {
    wl_d3d8_set_litplan_old(true); // (every device's: device.h, "d3d8litplanold")
}
// The off switch of drawoh2: a draw's references, words and per-vertex loops as before
void wl_d3d8_guest_drawoh2_old(void) {
    wl_d3d8_set_drawoh2_old(true); // (every device's: device.h, "d3d8drawoh2old")
}
// The off switch of vbmem: the vertex caches' budgets alone and their scans
void wl_d3d8_guest_vbmem_old(void) {
    wl_d3d8_set_vbmem_old(true); // (every device's: device.h, "d3d8vbmemold")
}
// The off switch of rigidskin: a skinned draw's vertices blended by their weights, as before
void wl_d3d8_guest_rigidskin_old(void) {
    wl_d3d8_set_rigidskin_old(true); // (every device's: device.h, "d3d8rigidskinold")
}
// The off switch of skinarrays: every skinned vertex fetched, made and sent
void wl_d3d8_guest_skinarrays_old(void) {
    wl_d3d8_set_skinarrays_old(true); // (every device's: device.h, "d3d8skinarraysold")
}
// The off switch of combine3: every stage's texture looked up at each draw, the programs' caches made at the first draws
void wl_d3d8_guest_combine3_old(void) {
    wl_d3d8_set_combine3_old(true); // (devices made after: device.h, "d3d8combine3old")
}

// The off switch of fetch3: the fetch and the kept conversions as before
void wl_d3d8_guest_fetch3_old(void) {
    wl_d3d8_set_fetch3_old(true); // (every device's: device.h, "d3d8fetch3old")
}

// The off switch of planmemo: the draws' plans made as before
void wl_d3d8_guest_planmemo_old(void) {
    wl_d3d8_set_planmemo_old(true); // (every device's: device.h, "d3d8planmemoold")
}

// The off switch of dlist: every draw's indices read and its primitives sent through the FIFO
void wl_d3d8_guest_dlist_old(void) {
    wl_d3d8_set_dlist_old(true); // (every device's: device.h, "d3d8dlistold")
}

// The off switch of psqfetch: the vertices' integer types converted by C on the console, as before
void wl_d3d8_guest_psq_old(void) {
    wl_d3d8_set_psq_old(true); // (every device's: device.h, "d3d8psqold")
}

// The off switch of vtx2: the vertices' words made as before
void wl_d3d8_guest_vtx2_old(void) {
    wl_d3d8_set_vtx2_old(true); // (every device's: device.h, "d3d8vtx2old")
}

// The off switch of fetchexp: the floats' fetch and the kept conversions' copies as before
void wl_d3d8_guest_fetchexp_old(void) {
    wl_d3d8_set_fetchexp_old(true); // (every device's: device.h, "d3d8fetchexpold")
}

// The off switch of slice: the alpha slice run as before
void wl_d3d8_guest_slice_old(void) {
    wl_d3d8_set_slice_old(true); // (every device's: device.h, "d3d8sliceold")
}

// The off switch of drawoh3: a draw's per-draw work as before
void wl_d3d8_guest_drawoh3_old(void) {
    wl_d3d8_set_drawoh3_old(true); // (every device's: device.h, "d3d8drawoh3old")
}

// the off switch of a stencil mark of one bit only (device.h wl_d3d8_set_stencil2_old)
void wl_d3d8_guest_stencil2_old(void) {
    wl_d3d8_set_stencil2_old(true); // (every device's: "d3d8stencil2old")
}

// The off switch of watchask: every use of a texture, a vertex buffer, an index list or a plan asks the write
// watch again, as before (the title folder's "d3d8watchaskold")
void wl_d3d8_guest_watchask_old(void) {
    g_watchask_old = true;
}

// The off switch of ffcolor: a fixed-function draw's missing colours the persistent ones, as before
void wl_d3d8_guest_ffcolor_old(void) {
    wl_d3d8_set_ffcolor_old(true); // (every device's: device.h, "d3d8ffcolorold")
}

// The off switch of evictroom: textures given back for room the least recently used first, as before
void wl_d3d8_guest_evictroom_old(void) {
    wl_d3d8_set_evictroom_old(true); // (every device's: device.h, "d3d8evictroomold")
}

// The off switch of pv3: the processor's vertex programs' words made as before
void wl_d3d8_guest_pv3_old(void) {
    wl_d3d8_set_pv3_old(true); // (every device's: device.h, "d3d8pv3old")
}

// ---- the push-buffer API's inline arrays -------------------------------------------------------------
// BeginPush(Count) hands out the push scratch; EndPush(pPush) reads back what the title wrote there, [scratch, pPush):
// NV097 methods (D3D8.h's push-buffer API: the title writes the methods itself). A SET_BEGIN_END pair around
// INLINE_ARRAY words (Midnight Club 3's menus and text: a strip of four vertices at a time) is the XDK's
// DrawVerticesUP: the vertices in the vertex format in use (wl_d3d8_vertex_stride), gathered at the scratch's start
// and drawn from there. Other methods are logged once and dropped, as before. Off switch: "d3d8pushold"
// (WL_XB_D3D8PUSHOLD=1): every push dropped, as before.
#define PUSH_SET_BEGIN_END 0x17FCu
#define PUSH_INLINE_ARRAY 0x1818u
#define PUSH_NO_OPERATION 0x0100u

static uint8_t s_push_logged[0x2000u / 32u]; // the methods logged once (a bit each, by method / 4)

static void push_log(uint32_t method, uint32_t word) {
    uint32_t k = (method >> 2) & 0x7FFu;
    if ((s_push_logged[k >> 3] & (1u << (k & 7u))) == 0) {
        s_push_logged[k >> 3] |= (uint8_t)(1u << (k & 7u));
        WL_LOG_W(D3G_TAG, "EndPush: method 0x%04X (0x%08X) not replaced, dropped", (unsigned)method, (unsigned)word);
    }
}

static uint32_t push_end(uint32_t end) {
    uint32_t base = g_d3g.push_scratch_va;
    if (!g_d3g.on || g_d3g.dev == NULL || base == 0) {
        return 0;
    }
    if (end < base || end > base + g_d3g.push_scratch_bytes || ((end - base) & 3u) != 0) {
        WL_LOG_E(D3G_TAG, "EndPush(0x%08X): not in the push scratch (0x%08X): dropped", (unsigned)end, (unsigned)base);
        return 0;
    }
    uint32_t a = base, out = base, prim = 0;
    while (a + 4u <= end) {
        uint32_t h = wl_xb_rd32(a);
        a += 4u;
        uint32_t count = (h >> 18) & 0x7FFu, method = h & 0x1FFCu;
        bool same = (h & 0x40000000u) != 0; // a non-increasing method: every word to the one method
        if ((h & 0xA0000003u) != 0 || (h & 0xE000u) != 0 || count == 0 || a + 4u * count > end) {
            if (h != 0) { // (a jump, a call, another subchannel, or a count past what was written: stop)
                push_log(0x1FFCu, h);
            }
            break;
        }
        for (uint32_t i = 0; i < count; i++) {
            uint32_t m = same ? method : method + 4u * i, w = wl_xb_rd32(a + 4u * i);
            if (m == PUSH_INLINE_ARRAY && prim != 0) {
                wl_xb_wr32(out, w); // (out stays behind a: the headers read are gone from the run)
                out += 4u;
            } else if (m == PUSH_SET_BEGIN_END) {
                if (w == 0 && prim != 0 && out > base) {
                    wl_d3g_sync();
                    uint32_t stride = wl_d3d8_vertex_stride(g_d3g.dev);
                    if (stride != 0 && (out - base) % stride == 0) {
                        wl_d3d8_draw_vertices_up(g_d3g.dev, prim, (out - base) / stride, base, stride);
                    } else {
                        push_log(PUSH_INLINE_ARRAY, out - base);
                    }
                }
                prim = w;
                out = base;
            } else if (m != PUSH_NO_OPERATION) {
                push_log(m, w);
            }
        }
        a += 4u * count;
    }
    return 0;
}

void wl_d3d8_guest_push_old(void) {
    s_push_old = true;
    WL_LOG_I(D3G_TAG, "the push-buffer API's writes dropped, as before (d3d8pushold)");
}

// The off switch of vbroom: each vertex buffer's arrays' entry its own words, as before
void wl_d3d8_guest_vbroom_old(void) {
    wl_d3d8_set_vbroom_old(true); // (every device's: device.h, "d3d8vbroomold")
}

// the off switch of a stencil count's tests not drawn (device.h wl_d3d8_set_stencilcount_old)
void wl_d3d8_guest_stencilcount_old(void) {
    wl_d3d8_set_stencilcount_old(true); // (every device's: "d3d8stencilcountold")
}

// ---- the off switches of nulltex, parkwhole and efbtarget (device.h) ----
void wl_d3d8_guest_nulltex_old(void) {
    wl_d3d8_set_nulltex_old(true); // (every device's: "d3d8nulltexold")
    WL_LOG_I(D3G_TAG, "d3d8nulltexold: as before");
}
void wl_d3d8_guest_parkwhole_old(void) {
    wl_d3d8_set_parkwhole_old(true); // (every device's: "d3d8parkwholeold")
    WL_LOG_I(D3G_TAG, "d3d8parkwholeold: as before");
}
void wl_d3d8_guest_efbtarget_old(void) {
    wl_d3d8_set_efbtarget_old(true); // (every device's: "d3d8efbtargetold")
    WL_LOG_I(D3G_TAG, "d3d8efbtargetold: as before");
}

// ---- RunPushBuffer, a push buffer's NV097 methods as the device's draws ------------------------------
// D3DDevice_RunPushBuffer(pPushBuffer, pFixup) (5849's: the fix-ups copied in first, then the GPU jumps to the buffer's
// Data, Size - 4 bytes of methods: its last word is room for the jump back; D3DPUSHBUFFER_RUN_USING_CPU_COPY copies
// the same words into the device's push buffer) runs methods the title recorded or compiled, with the device's state
// as it is. XGraphics' XGCompileDrawIndexedVertices (a draw's indices made into a push buffer once: Ninja Gaiden Black
// draws its models so) writes SET_BEGIN_END, the indices as ARRAY_ELEMENT16 (two a word) with an odd last one as
// ARRAY_ELEMENT32, and SET_BEGIN_END 0. Read here: SET_BEGIN_END, ARRAY_ELEMENT16/32 (one indexed draw a Begin/End:
// from the buffer itself when its indices are one ARRAY_ELEMENT16 packet, as DrawIndexedVertices from an index list,
// else gathered: wl_d3d8_draw_index_list), DRAW_ARRAYS (DrawVertices of each run of vertices), INLINE_ARRAY (as
// EndPush's: DrawVerticesUP, from the push scratch's second half), a jump within the buffer, NO_OPERATION and
// BREAK_VERTEX_BUFFER_CACHE. Other methods (the states a recorded buffer sets) are logged once and dropped. A fix-up
// (D3DFixup: Data + Run, records {Size, Offset, Size bytes} up to a Size of 0xFFFFFFFF) is copied into the buffer
// first, as FixupPushBuffer does. Off switch: "d3d8pbold" (WL_XB_D3D8PBOLD=1): RunPushBuffer ignored, as before.
#define PB_ARRAY_ELEMENT16 0x1800u
#define PB_ARRAY_ELEMENT32 0x1808u
#define PB_DRAW_ARRAYS 0x1810u
#define PB_BREAK_VB_CACHE 0x1710u
#define PB_MAX_BYTES (16u << 20)  // a push buffer larger is not read
#define PB_MAX_INDICES (1u << 20) // a Begin/End's indices gathered at most

static struct {
    uint32_t *idx;                   // a Begin/End's indices gathered (host memory, grown)
    uint32_t n, cap;
    uint32_t prim;                   // the Begin/End's primitive (0: none open)
    uint32_t run_va;                 // its indices' one ARRAY_ELEMENT16 packet in the buffer (0: none, or not one)
    uint32_t arrays_start, arrays_n; // DRAW_ARRAYS' vertices not yet drawn (one run)
    uint32_t inl;                    // INLINE_ARRAY bytes gathered at the scratch's second half
    uint32_t runs, draws;            // counted (logged at the first)
    uint32_t mixed;                  // Begin/Ends with indices and DRAW_ARRAYS both (logged once)
} s_pb;

static bool pb_add(uint32_t v) {
    if (s_pb.n == s_pb.cap) {
        uint32_t cap = s_pb.cap != 0 ? 2u * s_pb.cap : 1024u;
        if (cap > PB_MAX_INDICES) {
            return false;
        }
        uint32_t *p = realloc(s_pb.idx, (size_t)cap * sizeof *p);
        if (p == NULL) {
            return false;
        }
        s_pb.idx = p;
        s_pb.cap = cap;
    }
    s_pb.idx[s_pb.n++] = v;
    return true;
}

static void pb_arrays_draw(void) {
    if (s_pb.arrays_n != 0 && s_pb.prim != 0) {
        wl_d3d8_draw_vertices(g_d3g.dev, s_pb.prim, s_pb.arrays_start, s_pb.arrays_n);
        s_pb.draws++;
    }
    s_pb.arrays_n = 0;
}

static void pb_end(void) {
    pb_arrays_draw();
    if (s_pb.prim != 0 && s_pb.n != 0) {
        if (s_pb.run_va != 0) { // (the buffer's own words: an index list where it is, as DrawIndexedVertices')
            wl_d3d8_draw_indexed_vertices(g_d3g.dev, s_pb.prim, s_pb.n, s_pb.run_va);
        } else {
            wl_d3d8_draw_index_list(g_d3g.dev, s_pb.prim, s_pb.n, s_pb.idx);
        }
        s_pb.draws++;
    }
    if (s_pb.prim != 0 && s_pb.inl != 0) {
        uint32_t base = g_d3g.push_scratch_va + g_d3g.push_scratch_bytes / 2u;
        uint32_t stride = wl_d3d8_vertex_stride(g_d3g.dev);
        if (stride != 0 && s_pb.inl % stride == 0) {
            wl_d3d8_draw_vertices_up(g_d3g.dev, s_pb.prim, s_pb.inl / stride, base, stride);
            s_pb.draws++;
        } else {
            push_log(PUSH_INLINE_ARRAY, s_pb.inl);
        }
    }
    s_pb.n = 0;
    s_pb.run_va = 0;
    s_pb.inl = 0;
}

// One method's word: va the packet's first word, i the word's place in it
static void pb_word(uint32_t m, uint32_t w, uint32_t va, uint32_t i) {
    if (m == PUSH_SET_BEGIN_END) {
        pb_end();
        s_pb.prim = w;
        return;
    }
    if (s_pb.prim == 0) {
        if (m != PUSH_NO_OPERATION && m != PB_BREAK_VB_CACHE) {
            push_log(m, w);
        }
        return;
    }
    if (m == PB_ARRAY_ELEMENT16) { // (two 16-bit indices: the low half first)
        if (i == 0) {
            s_pb.run_va = s_pb.n == 0 && s_pb.arrays_n == 0 && s_pb.inl == 0 ? va : 0;
        }
        if (!pb_add(w & 0xFFFFu) || !pb_add(w >> 16)) {
            push_log(m, w);
        }
    } else if (m == PB_ARRAY_ELEMENT32) {
        s_pb.run_va = 0;
        if (!pb_add(w)) {
            push_log(m, w);
        }
    } else if (m == PB_DRAW_ARRAYS) { // ((count - 1) << 24 | start): a run of vertices
        uint32_t start = w & 0xFFFFFFu, n = (w >> 24) + 1u;
        if (s_pb.n != 0 && s_pb.mixed++ == 0) {
            WL_LOG_W(D3G_TAG, "RunPushBuffer: indices and DRAW_ARRAYS in one Begin/End: drawn apart");
        }
        if (s_pb.arrays_n != 0 && s_pb.arrays_start + s_pb.arrays_n != start) {
            pb_arrays_draw();
        }
        if (s_pb.arrays_n == 0) {
            s_pb.arrays_start = start;
        }
        s_pb.arrays_n += n;
    } else if (m == PUSH_INLINE_ARRAY) {
        uint32_t half = g_d3g.push_scratch_bytes / 2u;
        if (half != 0 && s_pb.inl + 4u <= half) {
            wl_xb_wr32(g_d3g.push_scratch_va + half + s_pb.inl, w);
            s_pb.inl += 4u;
        } else {
            push_log(m, w);
        }
    } else if (m != PUSH_NO_OPERATION && m != PB_BREAK_VB_CACHE) {
        push_log(m, w);
    }
}

// FixupPushBuffer: the fix-up's records from its Data + Run copied into the push buffer (data, size bytes)
static void pb_fixup(uint32_t fixup, uint32_t data, uint32_t size) {
    if (!wl_xb_range_ok(fixup, 16u)) {
        return;
    }
    uint32_t f = wl_xb_rd32(fixup + 4u) + wl_xb_rd32(fixup + 12u);
    for (unsigned k = 0; k < 65536u && wl_xb_range_ok(f, 4u); k++) {
        uint32_t n = wl_xb_rd32(f);
        if (n == 0xFFFFFFFFu || !wl_xb_range_ok(f, 8u)) {
            return;
        }
        uint32_t off = wl_xb_rd32(f + 4u);
        if (off > size || n > size - off || !wl_xb_range_ok(f + 8u, n)) {
            WL_LOG_E(D3G_TAG, "RunPushBuffer: a fix-up of %u bytes at %u is outside the push buffer (%u): stopped",
                     (unsigned)n, (unsigned)off, (unsigned)size);
            return;
        }
        for (uint32_t b = 0; b < n; b++) {
            wl_xb_wr8(data + off + b, wl_xb_rd8(f + 8u + b));
        }
        f += 8u + n;
    }
}

static uint32_t pb_run(uint32_t pb, uint32_t fixup) {
    if (!g_d3g.on || g_d3g.dev == NULL || pb == 0 || !wl_xb_range_ok(pb, 16u)) {
        return 0;
    }
    uint32_t common = wl_xb_rd32(pb), data = wl_xb_rd32(pb + 4u), size = wl_xb_rd32(pb + 12u);
    if (size < 4u || size > PB_MAX_BYTES || (data & 3u) != 0 || !wl_xb_range_ok(data, size)) {
        WL_LOG_E(D3G_TAG, "RunPushBuffer(0x%08X): Data 0x%08X, Size %u: not a push buffer, dropped", (unsigned)pb,
                 (unsigned)data, (unsigned)size);
        return 0;
    }
    if (fixup != 0 && (common & 0x80000000u) == 0) { // (D3DPUSHBUFFER_RUN_USING_CPU_COPY: no fix-ups, as 5849's)
        pb_fixup(fixup, data, size);
    }
    wl_d3g_sync();
    uint32_t end = data + size - 4u, a = data, phys = data & 0x0FFFFFFFu, steps = 0, draws = s_pb.draws;
    s_pb.prim = 0;
    s_pb.n = 0;
    s_pb.run_va = 0;
    s_pb.arrays_n = 0;
    s_pb.inl = 0;
    while (a + 4u <= end && steps++ < (size >> 2)) {
        uint32_t h = wl_xb_rd32(a);
        a += 4u;
        if ((h & 3u) == 1u || (h & 0xE0000003u) == 0x20000000u) { // a jump (NV2A's new or old): within the buffer
            uint32_t t = ((h & 3u) == 1u ? h & 0xFFFFFFFCu : h & 0x1FFFFFFCu) - phys;
            if (t < size - 4u) {
                a = data + t;
                continue;
            }
            push_log(0x1FFCu, h);
            break;
        }
        uint32_t count = (h >> 18) & 0x7FFu, method = h & 0x1FFCu;
        bool same = (h & 0x40000000u) != 0;
        if ((h & 0xA0000003u) != 0 || (h & 0xE000u) != 0 || a + 4u * count > end) {
            push_log(0x1FFCu, h); // (a call, another subchannel, or a count past the buffer's end: stop)
            break;
        }
        for (uint32_t i = 0; i < count; i++) {
            pb_word(same ? method : method + 4u * i, wl_xb_rd32(a + 4u * i), a, i);
        }
        a += 4u * count;
    }
    pb_end();
    s_pb.prim = 0;
    if (s_pb.runs++ == 0) {
        WL_LOG_I(D3G_TAG, "RunPushBuffer: the push buffers' methods drawn (the first: %u bytes, %u draws)",
                 (unsigned)size, (unsigned)(s_pb.draws - draws));
    }
    return 0;
}

// the off switch of stencilcount2 (device.h wl_d3d8_set_stencilcount2_old)
void wl_d3d8_guest_stencilcount2_old(void) {
    wl_d3d8_set_stencilcount2_old(true); // (every device's: "d3d8stencilcount2old")
    WL_LOG_I(D3G_TAG, "d3d8stencilcount2old: as before");
}

// the off switch of stencilclear (device.h wl_d3d8_set_stencilclear_old)
void wl_d3d8_guest_stencilclear_old(void) {
    wl_d3d8_set_stencilclear_old(true); // (every device's: "d3d8stencilclearold")
    WL_LOG_I(D3G_TAG, "d3d8stencilclearold: the stencil's depth layer kept when a draw clears its bit, as before");
}

void wl_d3d8_guest_pb_old(void) {
    s_pb_old = true;
    WL_LOG_I(D3G_TAG, "RunPushBuffer ignored, as before (d3d8pbold)");
}

// The off switch of sphere2: coordinates that read constants the processor's at each vertex, as before
void wl_d3d8_guest_sphere2_old(void) {
    wl_d3d8_set_sphere2_old(true); // (every device's: device.h, "d3d8sphere2old")
}

void wl_d3d8_guest_skin3_old(void) {
    wl_d3d8_set_skin3_old(true); // (every device's: "d3d8skin3old")
    WL_LOG_I(D3G_TAG, "d3d8skin3old: as before");
}

// draw4: the off switch of a draw's own work less (device.h wl_d3d8_set_draw4_old)
void wl_d3d8_guest_draw4_old(void) {
    wl_d3d8_set_draw4_old(true); // (every device's: "d3d8draw4old")
}

// ---- the off switch of copyrects ----
void wl_d3d8_guest_copyrects_old(void) {
    s_copyrects_old = true;
    WL_LOG_I(D3G_TAG, "d3d8copyrectsold: CopyRects not replaced, as before");
}

// the off switch of pixel shader handles Direct3D's own CreatePixelShader made (ps_def_of): only the glue's
// objects set a pixel shader, as before ("d3d8pshandleold")
void wl_d3d8_guest_pshandle_old(void) {
    s_ps_handle_old = 1;
    WL_LOG_I(D3G_TAG, "pixel shader handles of the title's own CreatePixelShader drawn with the fixed-function stages, as "
             "before (d3d8pshandleold)");
}

// the off switch of targets16 (device.h wl_d3d8_set_targets16_old): eight render targets kept, as before
void wl_d3d8_guest_targets16_old(void) {
    wl_d3d8_set_targets16_old(true); // (every device's: "d3d8targets16old")
    WL_LOG_I(D3G_TAG, "d3d8targets16old: eight render targets kept, as before");
}

// plan3: the off switch of a skinned draw's keys' rows with less work (device.h wl_d3d8_set_plan3_old)
void wl_d3d8_guest_plan3_old(void) {
    wl_d3d8_set_plan3_old(true); // (every device's: "d3d8plan3old")
}

// texbind: the off switch of colour-indexed textures' binds held (device.h wl_d3d8_set_texbind_old)
void wl_d3d8_guest_texbind_old(void) {
    wl_d3d8_set_texbind_old(true); // (every device's: "d3d8texbindold")
}

// the off switch of targetreload (device.h wl_d3d8_set_targetreload_old)
void wl_d3d8_guest_targetreload_old(void) {
    wl_d3d8_set_targetreload_old(true); // (every device's: "d3d8targetreloadold")
    WL_LOG_I(D3G_TAG, "d3d8targetreloadold: a render target taking the EFB again has nothing of its picture drawn back, "
             "as before");
}

// gxmat: the off switch of GX's matrices, projection and lists kept in place (device.h wl_d3d8_set_gxmat_old)
void wl_d3d8_guest_gxmat_old(void) {
    wl_d3d8_set_gxmat_old(true); // ("d3d8gxmatold")
}

// skin4: the off switch of the skinned draws' kept colour 1 and reflections (device.h wl_d3d8_set_skin4_old)
void wl_d3d8_guest_skin4_old(void) {
    wl_d3d8_set_skin4_old(true); // (every device's: "d3d8skin4old")
}

// words2: the off switch of the vertices' words with less work a vertex (device.h wl_d3d8_set_words2_old)
void wl_d3d8_guest_words2_old(void) {
    wl_d3d8_set_words2_old(true); // (every device's: "d3d8words2old")
}
