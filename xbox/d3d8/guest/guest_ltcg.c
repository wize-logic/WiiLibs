// SPDX-License-Identifier: MIT
// xbox/d3d8/guest: titles that link D3D8LTCG (guest.h, "LTCG titles").
//
// Direct3D built with link-time code generation is compiled with the title: the compiler inlined part of it
// into the title's code and gave some functions conventions of its own. What the title still calls is bound
// by xdk_d3d8.py match's LTCG mode with three entries: wl_d3d8_guest_call_ltcg (the library's convention),
// wl_d3d8_guest_call_args (one of the compiler's: the arguments laid out as the library's, then the call) and
// wl_d3d8_guest_internal (D3D's internals the inlined code calls).
//
// The inlined code writes push-buffer methods itself: at the device structure's put (its first word), after
// asking MakeRequestedSpace for room when put reaches the threshold (its second word). The glue keeps the
// threshold 0, so every inlined write asks first, and hands out the push scratch each time: what was written
// there since the last ask (or the last bound call) is read back first. The inlined functions those writes
// were (D3DDevice_Begin, the SetVertexData family, End: immediate mode) become the device's calls; every
// other method is logged once and dropped.
#include "xbox/d3d8/guest/guest_internal.h"

#include <string.h>
#if !defined(__wii__)
#include <stdio.h>
#include <stdlib.h>
#endif

#define D3G_LT_TAG "d3d8"

static struct {
    uint32_t fence;              // SetFence's numbers
    float vtx[16][4];            // the vertex data registers being written (a method's words may come in parts)
    uint8_t logged[0x2000 / 32]; // the methods logged once (a bit each, by method / 4)
    unsigned decoded;            // the inlined words read back (logged with the first)
} s_lt;

static uint32_t reg_of(unsigned r) {
    switch (r) {
    case 0: return g_eax;
    case 1: return g_ecx;
    case 2: return g_edx;
    case 3: return g_ebx;
    case 4: return g_esp;
    case 5: return g_ebp;
    case 6: return g_esi;
    default: return g_edi;
    }
}

static float word_f(uint32_t w) {
    float f;
    memcpy(&f, &w, sizeof f);
    return f;
}

static void log_method(uint32_t method, uint32_t word) {
    uint32_t k = (method >> 2) & 0x7FFu;
    if ((s_lt.logged[k >> 3] & (1u << (k & 7u))) == 0) {
        s_lt.logged[k >> 3] |= (uint8_t)(1u << (k & 7u));
        WL_LOG_W(D3G_LT_TAG, "an inlined push-buffer write of method 0x%04X (0x%08X): not replaced, dropped",
                 (unsigned)method, (unsigned)word);
    }
}

static void vertex(uint32_t reg, const float v[4]) {
    if (reg < 16u) {
        wl_d3d8_set_vertex_data(g_d3g.dev, reg, v);
    }
}

// One method's word (NV097's numbers: the methods D3D's immediate mode writes).
static void method_word(uint32_t m, uint32_t w) {
    if (m == 0x17FCu) { // SET_BEGIN_END: D3DDevice_Begin(PrimitiveType) / End
        if (w != 0) {
            wl_d3g_sync();
            wl_d3d8_begin(g_d3g.dev, w);
        } else {
            wl_d3d8_end(g_d3g.dev);
        }
    } else if (m >= 0x1880u && m < 0x1900u) { // SET_VERTEX_DATA2F_M: SetVertexData2f
        uint32_t reg = (m - 0x1880u) >> 3, c = (m >> 2) & 1u;
        s_lt.vtx[reg][c] = word_f(w);
        if (c == 1u) {
            float v[4] = {s_lt.vtx[reg][0], s_lt.vtx[reg][1], 0.0f, 1.0f};
            vertex(reg, v);
        }
    } else if (m >= 0x1900u && m < 0x1940u) { // SET_VERTEX_DATA2S: SetVertexData2s
        float v[4] = {(float)(int16_t)(w & 0xFFFFu), (float)(int16_t)(w >> 16), 0.0f, 1.0f};
        vertex((m - 0x1900u) >> 2, v);
    } else if (m >= 0x1940u && m < 0x1980u) { // SET_VERTEX_DATA4UB: SetVertexData4ub, SetVertexDataColor
        float v[4];
        for (unsigned i = 0; i < 4u; i++) {
            v[i] = (float)((w >> (8u * i)) & 0xFFu) / 255.0f;
        }
        vertex((m - 0x1940u) >> 2, v);
    } else if (m >= 0x1980u && m < 0x1A00u) { // SET_VERTEX_DATA4S_M: SetVertexData4s
        uint32_t reg = (m - 0x1980u) >> 3, c = (m >> 2) & 1u;
        s_lt.vtx[reg][2u * c] = (float)(int16_t)(w & 0xFFFFu);
        s_lt.vtx[reg][2u * c + 1u] = (float)(int16_t)(w >> 16);
        if (c == 1u) {
            vertex(reg, s_lt.vtx[reg]);
        }
    } else if (m >= 0x1A00u && m < 0x1B00u) { // SET_VERTEX_DATA4F_M: SetVertexData4f
        uint32_t reg = (m - 0x1A00u) >> 4, c = (m >> 2) & 3u;
        s_lt.vtx[reg][c] = word_f(w);
        if (c == 3u) {
            vertex(reg, s_lt.vtx[reg]);
        }
    } else if (m == 0x1710u || m == 0x0100u) { // BREAK_VERTEX_BUFFER_CACHE, NO_OPERATION: nothing to do
    } else {
        log_method(m, w);
    }
}

// The words the inlined code wrote at the scratch since it was handed out: [scratch, put).
void wl_d3g_ltcg_flush(void) {
    if (!g_d3g.on || g_d3g.dev == NULL || g_d3g.device_va == 0 || g_d3g.push_scratch_va == 0) {
        return;
    }
    uint32_t base = g_d3g.push_scratch_va, put = wl_xb_rd32(g_d3g.device_va);
    if (put == base) {
        return;
    }
    wl_xb_wr32(g_d3g.device_va, base);
    if (put < base || put > base + g_d3g.push_scratch_bytes || ((put - base) & 3u) != 0) {
        WL_LOG_E(D3G_LT_TAG, "the device's put 0x%08X is not in the push scratch: its writes dropped", (unsigned)put);
        return;
    }
    if (s_lt.decoded == 0) {
        WL_LOG_I(D3G_LT_TAG, "the title's inlined push-buffer writes read back (immediate mode) from here on");
    }
    uint32_t a = base;
    while (a + 4u <= put) {
        uint32_t h = wl_xb_rd32(a);
        a += 4u;
        uint32_t count = (h >> 18) & 0x7FFu, method = h & 0x1FFCu;
        int same = (h & 0x40000000u) != 0; // a non-increasing method: every word to the one method
        if ((h & 0xA0000003u) != 0 || (h & 0xE000u) != 0 || count == 0 || a + 4u * count > put) {
            if (h != 0) { // (a jump, a call, another subchannel, or a count past what was written: stop)
                log_method(0x1FFCu, h);
            }
            break;
        }
        for (uint32_t i = 0; i < count; i++) {
            method_word(same ? method : method + 4u * i, wl_xb_rd32(a + 4u * i));
        }
        a += 4u * count;
        s_lt.decoded += count + 1u;
    }
}

// The device structure's fields the inlined code reads, kept as the device's (5849's CDevice, read from the
// library's GetRenderTarget2/GetDepthStencilSurface2/GetBackBuffer2/GetDisplayMode, PixelJar's surface
// description, CreateDevice's defaults and GetGammaRamp as Burnout 3 inlines them): the render target, the depth
// buffer, the back and front buffers, the frame buffer's multisample type, the screen space offset and the two gamma
// ramps (D3DGAMMARAMP: 256 bytes of red, green and blue each) with the one in use. Another build's: none kept.
#define D3G_LT5849_RENDER_TARGET 0x1A04u
#define D3G_LT5849_DEPTH 0x1A08u
#define D3G_LT5849_BACK 0x1A14u
#define D3G_LT5849_FRONT 0x1A18u
#define D3G_LT5849_MULTISAMPLE 0x196Cu
#define D3G_LT5849_SCREEN_OFFSET 0x0EF8u
#define D3G_LT5849_GAMMA 0x1E04u
#define D3G_LT5849_GAMMA_INDEX 0x240Cu

void wl_d3g_ltcg_device_sync(void) {
    if ((g_d3g.bind.flags & WL_D3D8_BIND_LTCG) == 0 || g_d3g.device_va == 0 || g_d3g.bind.build != 5849u) {
        return;
    }
    uint32_t d = g_d3g.device_va;
    wl_xb_wr32(d + D3G_LT5849_RENDER_TARGET, g_d3g.render_target_va);
    wl_xb_wr32(d + D3G_LT5849_DEPTH, g_d3g.z_va);
    wl_xb_wr32(d + D3G_LT5849_BACK, g_d3g.back_va);
    wl_xb_wr32(d + D3G_LT5849_FRONT, g_d3g.back_va); // (one surface is both: the device presents the back buffer)
}

static void ltcg_vblank_init(void); // (below)

void wl_d3g_ltcg_device_made(void) {
    memset(&s_lt, 0, sizeof s_lt);
    if (g_d3g.device_va != 0) {
        wl_xb_wr32(g_d3g.device_va, g_d3g.push_scratch_va); // put: the scratch
        wl_xb_wr32(g_d3g.device_va + 4u, 0);                // threshold: 0, so every inlined write asks first
    }
    if (g_d3g.device_va != 0 && g_d3g.bind.build == 5849u) {
        uint32_t d = g_d3g.device_va;
        wl_xb_wr32(d + D3G_LT5849_MULTISAMPLE, 0x11u);              // D3DMULTISAMPLE_NONE
        wl_xb_wr32(d + D3G_LT5849_SCREEN_OFFSET, 0x3F080000u);      // 0.53125, CreateDevice's default
        wl_xb_wr32(d + D3G_LT5849_SCREEN_OFFSET + 4u, 0x3F080000u);
        for (uint32_t ramp = 0; ramp < 2u; ramp++) { // (the identity ramp)
            for (uint32_t i = 0; i < 0x300u; i++) {
                wl_xb_wr8(d + D3G_LT5849_GAMMA + ramp * 0x300u + i, (uint8_t)(i & 0xFFu));
            }
        }
        wl_xb_wr32(d + D3G_LT5849_GAMMA_INDEX, 0);
        wl_d3g_ltcg_device_sync();
    }
    ltcg_vblank_init();
    WL_LOG_I(D3G_LT_TAG, "an LTCG title: the inlined code's push-buffer writes go to the scratch (0x%08X) and are "
             "read back", (unsigned)g_d3g.push_scratch_va);
}

#if !defined(__wii__)
// (a diagnostic, the host's: WL_XB_D3D8_CALLS=<presents> logs, every that many presents, how many
// times each bound function and internal was called since the last report: which of D3D's calls a scene makes)
static int s_calls_on = -1;
static uint32_t s_calls[WL_D3D8_FN_COUNT], s_calls_int[8];
static unsigned s_calls_every;
static void calls_count(unsigned fn, int internal) {
    if (s_calls_on < 0) {
        const char *e = getenv("WL_XB_D3D8_CALLS");
        s_calls_every = e != NULL ? (unsigned)strtoul(e, NULL, 10) : 0;
        s_calls_on = s_calls_every != 0;
    }
    if (s_calls_on) {
        if (internal) {
            s_calls_int[fn & 7u]++;
        } else if (fn < WL_D3D8_FN_COUNT) {
            s_calls[fn]++;
        }
    }
}
void wl_d3g_ltcg_calls_report(uint32_t presents) {
    if (s_calls_on <= 0 || presents % s_calls_every != 0) {
        return;
    }
    char line[2048];
    size_t n = (size_t)snprintf(line, sizeof line, "calls (%u presents):", s_calls_every);
    for (unsigned i = 0; i < WL_D3D8_FN_COUNT && n < sizeof line - 64u; i++) {
        if (s_calls[i] != 0) {
            const char *nm = g_d3g.names != NULL && g_d3g.names[i] != NULL ? g_d3g.names[i] : "?";
            if (strncmp(nm, "D3DDevice_", 10) == 0) {
                nm += 10;
            }
            n += (size_t)snprintf(line + n, sizeof line - n, " %s %u", nm, (unsigned)s_calls[i]);
            if (n > 400u) { // (the log's lines are short: the report in parts)
                WL_LOG_I(D3G_LT_TAG, "%s", line);
                n = (size_t)snprintf(line, sizeof line, "calls (more):");
            }
        }
    }
    for (unsigned i = 0; i < 8u && n < sizeof line - 32u; i++) {
        if (s_calls_int[i] != 0) {
            n += (size_t)snprintf(line + n, sizeof line - n, " int%u %u", i, (unsigned)s_calls_int[i]);
        }
    }
    WL_LOG_I(D3G_LT_TAG, "%s", line);
    memset(s_calls, 0, sizeof s_calls);
    memset(s_calls_int, 0, sizeof s_calls_int);
}
#define CALLS_COUNT(fn, internal) calls_count((unsigned)(fn), (internal))
#else
#define CALLS_COUNT(fn, internal) ((void)0)
#endif

void wl_d3d8_guest_call_ltcg(WlD3d8Fn fn, void (*gen)(void)) {
    CALLS_COUNT(fn, 0);
    if (g_d3g.on) {
        wl_d3g_ltcg_flush();
        if (fn == WL_D3D8_FN_D3DResource_Release && wl_d3g_res_title_made(wl_xb_rd32(g_esp + 4u))) {
            // a header D3D's code in the title made (CreateSurfaceOfTexture's, from its XMemAlloc): the
            // title's own Release, whose DestroyResource (the DESTROY internal) gives it back with its XMemFree
            gen();
            return;
        }
    }
    wl_d3d8_guest_call(fn, gen);
}

void wl_d3d8_guest_call_args(WlD3d8Fn fn, void (*gen)(void), const WlD3d8ArgMap *map) {
    CALLS_COUNT(fn, 0);
    if (!g_d3g.on || (unsigned)fn >= WL_D3D8_FN_COUNT || !g_d3g.present[fn] || map->n > 12u) {
        gen(); // (the title's own code, its own convention)
        return;
    }
    wl_d3g_ltcg_flush();
    uint32_t sp0 = g_esp, ret = wl_xb_rd32(sp0), v[12];
    for (unsigned i = 0; i < map->n; i++) {
        uint8_t s = map->src[i];
        v[i] = s < 8u ? reg_of(s) : s == 0xFFu ? map->value[i] : wl_xb_rd32(sp0 + 4u + 4u * (s - 8u));
    }
    unsigned first = 0;
    if (g_d3g.conv[fn] == WL_D3D8_FASTCALL) {
        g_ecx = map->n > 0 ? v[0] : 0;
        g_edx = map->n > 1 ? v[1] : 0;
        first = 2;
    }
    unsigned words = map->n > first ? map->n - first : 0;
    uint32_t sp1 = sp0 - 4u * (words + 1u); // (below the stack: the callee's)
    wl_xb_wr32(sp1, ret);
    for (unsigned i = 0; i < words; i++) {
        wl_xb_wr32(sp1 + 4u + 4u * i, v[first + i]);
    }
    g_esp = sp1;
    wl_d3d8_guest_call(fn, gen);
    g_esp = sp0 + 4u + map->pop;
}

void wl_d3d8_guest_internal(unsigned what, unsigned pop, unsigned reg, void (*gen)(void)) {
    CALLS_COUNT(what, 1);
    if (!g_d3g.on || g_d3g.dev == NULL) {
        gen();
        return;
    }
    uint32_t sp = g_esp;
    switch (what) {
    case WL_D3D8_INT_MAKE_SPACE:
        wl_d3g_ltcg_flush();
        wl_xb_wr32(g_d3g.device_va + 4u, 0);
        g_eax = g_d3g.push_scratch_va;
        break;
    case WL_D3D8_INT_FENCE: g_eax = ++s_lt.fence; break;
    case WL_D3D8_INT_DESTROY:
        wl_d3g_ltcg_flush(); // (a pending draw may read it)
        wl_d3d8_batch_flush(g_d3g.dev);
        if (wl_d3g_res_destroy(reg_of(reg))) {
            gen(); // D3D's code in the title made it (its XMemAlloc): the title's DestroyResource frees it
            return;
        }
        g_eax = 0;
        break;
    case WL_D3D8_INT_KEEP_EAX: break;
    default: g_eax = 0; break;
    }
    g_esp = sp + 4u + pop;
}

// the device's vertical-blank event (a KEVENT in 5849's CDevice): the inlined code clears its signal state
// and waits on it (BlockUntilVerticalBlank inlined); D3D's interrupt sets it at every vertical blank, and so does the
// glue (wl_d3g_ltcg_vblank, from the vertical blank's callbacks), through the kernel's KeSetEvent
// (wl_d3d8_guest_event_hook).
#define D3G_LT5849_VBLANK_EVENT 0x1DBCu
static int32_t (*s_set_event)(uint32_t ev);
void wl_d3d8_guest_event_hook(int32_t (*set_event)(uint32_t ev)) {
    s_set_event = set_event;
}
static uint32_t vblank_event(void) {
    if ((g_d3g.bind.flags & WL_D3D8_BIND_LTCG) == 0 || g_d3g.device_va == 0 || g_d3g.bind.build != 5849u) {
        return 0;
    }
    return g_d3g.device_va + D3G_LT5849_VBLANK_EVENT;
}
static void ltcg_vblank_init(void) {
    uint32_t ev = vblank_event();
    if (ev != 0) { // KeInitializeEvent(ev, NotificationEvent, FALSE): type 0, size 4 dwords, its wait list empty
        wl_xb_wr32(ev, 4u << 16);
        wl_xb_wr32(ev + 4u, 0);
        wl_xb_wr32(ev + 8u, ev + 8u);
        wl_xb_wr32(ev + 12u, ev + 8u);
    }
}
void wl_d3g_ltcg_vblank(void) {
    uint32_t ev = vblank_event();
    if (ev != 0 && s_set_event != NULL) {
        s_set_event(ev);
    }
}

// a function whose device state the title's inlined code reads (NGB reads the lights' array, 5849's CDevice
// + 0x7A4, as an inlined GetLight would): the title's own code runs first, so the device structure is kept as D3D keeps
// it, then the glue's (the arguments read before: the compiler reuses argument slots as locals). esp and eax as the
// title's code leaves them; the other registers as they came.
void wl_d3d8_guest_call_both(WlD3d8Fn fn, void (*gen)(void), const WlD3d8ArgMap *map) {
    CALLS_COUNT(fn, 0);
    if (!g_d3g.on || (unsigned)fn >= WL_D3D8_FN_COUNT || !g_d3g.present[fn] || map->n > 12u) {
        gen();
        return;
    }
    wl_d3g_ltcg_flush();
    uint32_t sp0 = g_esp, ret = wl_xb_rd32(sp0), v[12];
    for (unsigned i = 0; i < map->n; i++) {
        uint8_t s = map->src[i];
        v[i] = s < 8u ? reg_of(s) : s == 0xFFu ? map->value[i] : wl_xb_rd32(sp0 + 4u + 4u * (s - 8u));
    }
    uint32_t r[7] = {g_eax, g_ecx, g_edx, g_ebx, g_ebp, g_esi, g_edi};
    gen();
    wl_d3g_ltcg_flush(); // (its own push-buffer writes: dropped)
    uint32_t sp_after = g_esp, eax_after = g_eax;
    g_eax = r[0], g_ecx = r[1], g_edx = r[2], g_ebx = r[3], g_ebp = r[4], g_esi = r[5], g_edi = r[6];
    unsigned first = 0;
    if (g_d3g.conv[fn] == WL_D3D8_FASTCALL) {
        g_ecx = map->n > 0 ? v[0] : 0;
        g_edx = map->n > 1 ? v[1] : 0;
        first = 2;
    }
    unsigned words = map->n > first ? map->n - first : 0;
    uint32_t sp1 = sp0 - 4u * (words + 1u);
    wl_xb_wr32(sp1, ret);
    for (unsigned i = 0; i < words; i++) {
        wl_xb_wr32(sp1 + 4u + 4u * i, v[first + i]);
    }
    g_esp = sp1;
    wl_d3d8_guest_call(fn, gen);
    g_esp = sp_after;
    g_eax = eax_after;
}

// ---- an LTCG title's complex states ----
// The library's complex render- and texture-stage-state setters (SetRenderState_VertexBlend, _ZEnable, ...) that the
// matcher could not place run as the title's code: they write their push-buffer method (dropped here: NGB's
// SET_SKIN_MODE) and the D3D__RenderState / D3D__TextureState word, which the glue compares only below the complex
// states for a title that calls them bound (guest.c sync_ranges). For an LTCG title the arrays are compared whole, so the
// device gets those words (NGB's skinned models drew with no vertex blending). Off switch: "d3d8ltcgsyncold"
// (WL_XB_D3D8LTCGSYNCOLD=1, set at boot): compared below the complex states, as before.
static bool s_ltcg_sync_old;
bool wl_d3g_ltcg_sync_all(void) {
    return !s_ltcg_sync_old && (g_d3g.bind.flags & WL_D3D8_BIND_LTCG) != 0;
}
void wl_d3d8_guest_ltcgsync_old(void) {
    s_ltcg_sync_old = true;
    WL_LOG_I(D3G_LT_TAG, "an LTCG title's inline arrays compared below the complex states, as before (d3d8ltcgsyncold)");
}

// The transforms: an LTCG title's inlined SetTransform copies the matrix into the device structure's
// m_Transform[State] (5849: +0xC60, 64 bytes each, D3DTS_VIEW 0 .. D3DTS_WORLD3 9) and marks it dirty, for D3D's lazy
// write; the glue never saw it (NGB sets its view so: its world drawn from a stale view). The structure is kept as the
// title's library keeps it: a bound SetTransform or MultiplyTransform, or a state block, writes it too
// (wl_d3g_ltcg_transform_set); before a draw (wl_d3g_sync_arrays) a matrix that differs from what was last read or
// written is the device's. Off with the arrays' (d3d8ltcgsyncold).
#define D3G_LT5849_TRANSFORMS 0x0C60u
#define D3G_LT_TRANSFORMS 10u
static uint32_t s_lt_xf[D3G_LT_TRANSFORMS][16]; // the structure's words as last read or written
static uint32_t s_lt_xf_reads;                  // matrices taken from the structure (logged at the first)

static bool ltcg_xf_on(void) {
    return wl_d3g_ltcg_sync_all() && g_d3g.device_va != 0 && g_d3g.bind.build == 5849u &&
           g_d3g.bind.device_bytes >= D3G_LT5849_TRANSFORMS + 64u * D3G_LT_TRANSFORMS;
}

void wl_d3g_ltcg_transform_set(uint32_t ts, const float m[16]) {
    if (ts >= D3G_LT_TRANSFORMS || !ltcg_xf_on()) {
        return;
    }
    uint32_t va = g_d3g.device_va + D3G_LT5849_TRANSFORMS + 64u * ts;
    memcpy(s_lt_xf[ts], m, 64);
    for (uint32_t i = 0; i < 16u; i++) {
        wl_xb_wr32(va + 4u * i, s_lt_xf[ts][i]);
    }
}

void wl_d3g_ltcg_transforms_sync(void) {
    if (!ltcg_xf_on()) {
        return;
    }
    uint32_t va = g_d3g.device_va + D3G_LT5849_TRANSFORMS;
    for (uint32_t ts = 0; ts < D3G_LT_TRANSFORMS; ts++, va += 64u) {
        uint32_t w[16];
        wl_d3g_rd_words(va, w, 16u);
        if (memcmp(w, s_lt_xf[ts], sizeof w) != 0) {
            float m[16];
            memcpy(s_lt_xf[ts], w, sizeof w);
            memcpy(m, w, sizeof m);
            wl_d3d8_set_transform(g_d3g.dev, ts, m);
            if (s_lt_xf_reads++ == 0) {
                WL_LOG_I(D3G_LT_TAG, "the title's inlined SetTransform read back from the device structure (transform %u)",
                         (unsigned)ts);
            }
        }
    }
}

// ---- the viewport in an LTCG title's device structure -------------------------------------------------------------
// 5849's SetViewport (Burnout 3's 0x34D530) keeps the viewport, clamped to the render target, in CDevice at +0xEE0
// (D3DVIEWPORT8: X, Y, Width, Height, MinZ, MaxZ; the dirty flag 0x100), and the title's inlined GetViewport reads it
// there. The glue's device structure never had it: Burnout 3 saved a viewport of zeros before drawing its race into
// a 640x480 target and set it back after (0x1AE7EC: SetRenderTarget, then SetViewport of the saved copy at 0x4D6770),
// so every later draw into that target had c[-38] 0 (no pixels: the race black). Each viewport the device takes is
// written there as 5849's SetViewport writes it (its right and bottom edges clamped to the target's size). Off
// ("d3d8ltcgviewold", WL_XB_D3D8LTCGVIEWOLD): not written, as before.
#define D3G_LT5849_VIEWPORT 0xEE0u
static int s_lt_view_old;

void wl_d3d8_guest_ltcgview_old(void) {
    s_lt_view_old = 1;
    WL_LOG_I(D3G_LT_TAG, "an LTCG title's device structure keeps no viewport, as before (d3d8ltcgviewold)");
}

void wl_d3g_ltcg_viewport_sync(void) {
    if (s_lt_view_old || (g_d3g.bind.flags & WL_D3D8_BIND_LTCG) == 0 || g_d3g.device_va == 0 ||
        g_d3g.bind.build != 5849u || g_d3g.dev == NULL) {
        return;
    }
    WlD3d8Viewport vp;
    uint32_t tw = g_d3g.back_w, th = g_d3g.back_h, d = g_d3g.device_va + D3G_LT5849_VIEWPORT, z[2];
    wl_d3d8_get_viewport(g_d3g.dev, &vp);
    if (g_d3g.render_target_va != 0 && g_d3g.render_target_va != g_d3g.back_va) {
        wl_d3g_res_dims(g_d3g.render_target_va, &tw, &th);
    }
    uint32_t x1 = vp.x + vp.width, y1 = vp.y + vp.height;
    if (tw != 0 && th != 0) {
        x1 = x1 < tw ? x1 : tw;
        y1 = y1 < th ? y1 : th;
    }
    memcpy(&z[0], &vp.min_z, 4);
    memcpy(&z[1], &vp.max_z, 4);
    wl_xb_wr32(d, vp.x);
    wl_xb_wr32(d + 4u, vp.y);
    wl_xb_wr32(d + 8u, x1 > vp.x ? x1 - vp.x : 0u);
    wl_xb_wr32(d + 12u, y1 > vp.y ? y1 - vp.y : 0u);
    wl_xb_wr32(d + 16u, z[0]);
    wl_xb_wr32(d + 20u, z[1]);
}

// ---- an LTCG title's inlined SetMaterial ----
// 5849's SetMaterial and SetBackMaterial copy the D3DMATERIAL8 (17 words: diffuse, ambient, specular, emissive, power)
// into the device structure (+0xF00 and +0xF44) and mark the lighting dirty (0x9000); LTCG inlines them into the title
// (NGB at 0x30D6AC: its characters, lit with no vertex colour, take their colour from the material, which the glue
// never saw: drawn black). Kept as the transforms are: a material the glue sets is written there too
// (wl_d3g_ltcg_material_set); before a draw one that differs from what was last read or written is the device's, and
// the first look takes both. Off switch: "d3d8ltcgmatold" (WL_XB_D3D8LTCGMATOLD=1, set at boot): not read, as before.
#define D3G_LT5849_MATERIAL 0x0F00u
#define D3G_LT5849_BACK_MATERIAL 0x0F44u
static bool s_lt_mat_old;
static uint32_t s_lt_mat_dev;          // the device structure s_lt_mat holds the words of (another: the next look takes them)
static uint32_t s_lt_mat[2][17];       // front, back: the structure's words as last read or written
static uint32_t s_lt_mat_reads;        // materials taken from the structure (logged at the first)

void wl_d3d8_guest_ltcgmat_old(void) {
    s_lt_mat_old = true;
    WL_LOG_I(D3G_LT_TAG, "an LTCG title's device structure's materials not read, as before (d3d8ltcgmatold)");
}

static bool ltcg_mat_on(void) {
    return !s_lt_mat_old && (g_d3g.bind.flags & WL_D3D8_BIND_LTCG) != 0 && g_d3g.device_va != 0 &&
           g_d3g.bind.build == 5849u && g_d3g.bind.device_bytes >= D3G_LT5849_BACK_MATERIAL + 68u;
}

static void ltcg_mat_words_set(bool back, const uint32_t w[17]) {
    float v[17];
    memcpy(v, w, sizeof v);
    WlD3d8Material m;
    memcpy(m.diffuse, v, 16);
    memcpy(m.ambient, v + 4, 16);
    memcpy(m.specular, v + 8, 16);
    memcpy(m.emissive, v + 12, 16);
    m.power = v[16];
    if (back) {
        wl_d3d8_set_back_material(g_d3g.dev, &m);
    } else {
        wl_d3d8_set_material(g_d3g.dev, &m);
    }
}

void wl_d3g_ltcg_material_set(bool back, const float v[17]) {
    if (!ltcg_mat_on()) {
        return;
    }
    uint32_t va = g_d3g.device_va + (back ? D3G_LT5849_BACK_MATERIAL : D3G_LT5849_MATERIAL);
    if (s_lt_mat_dev != g_d3g.device_va) {
        wl_d3g_ltcg_materials_sync(); // (the structure's other material taken first)
    }
    memcpy(s_lt_mat[back ? 1 : 0], v, 68);
    for (uint32_t i = 0; i < 17u; i++) {
        wl_xb_wr32(va + 4u * i, s_lt_mat[back ? 1 : 0][i]);
    }
}

void wl_d3g_ltcg_materials_sync(void) {
    if (!ltcg_mat_on()) {
        return;
    }
    for (unsigned b = 0; b < 2u; b++) {
        uint32_t w[17];
        wl_d3g_rd_words(g_d3g.device_va + (b ? D3G_LT5849_BACK_MATERIAL : D3G_LT5849_MATERIAL), w, 17u);
        if (s_lt_mat_dev != g_d3g.device_va || memcmp(w, s_lt_mat[b], sizeof w) != 0) {
            memcpy(s_lt_mat[b], w, sizeof w);
            ltcg_mat_words_set(b != 0, w);
            if (s_lt_mat_reads++ == 0) {
                WL_LOG_I(D3G_LT_TAG, "the title's inlined SetMaterial read back from the device structure");
            }
        }
    }
    s_lt_mat_dev = g_d3g.device_va;
}
