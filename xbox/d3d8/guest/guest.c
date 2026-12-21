// SPDX-License-Identifier: MIT
// xbox/d3d8/guest: the call bridge (guest.h), the render and texture-stage states, and the inline arrays.
//
// The bridge. A replaced function is entered as the title's call left it: the return address at esp, the
// arguments after it or in ecx and edx. Its version's table says how it is called (xdk.h: cdecl, stdcall,
// fastcall and the bytes of the decorated name); wl_d3g_arg reads the arguments by it, the native function's
// result goes to eax, and esp moves past the return address and the bytes the function pops (stdcall: N,
// fastcall: N - 8, cdecl: none). A function the replacement has no native one for is logged once
// ("d3d8: <name> not replaced") and returns 0, popped the same way, so a title goes on.
//
// The states. Titles write D3D__RenderState and D3D__TextureState themselves (the XDK's inline SetRenderState
// writes a deferred state into the array and only marks it dirty; a simple one goes to SetRenderState_Simple
// with its push-buffer method, not its number). So before every draw, clear and present the arrays are
// compared with shadows of what the device was last told, and the states that differ go to the device; the
// native setters write the arrays and the shadows too, so a title that reads a state back sees its value.
#include "xbox/d3d8/guest/guest_internal.h"

#include <stdlib.h>
#include <string.h>

D3gGuest g_d3g __attribute__((aligned(32))); // (its first fields, every call's, in one cache line)

// ---- Names and logs ----------------------------------------------------------------------------------------

const char *wl_d3g_name(WlD3d8Fn fn) {
    const char *n = g_d3g.names != NULL && (unsigned)fn < WL_D3D8_FN_COUNT ? g_d3g.names[fn] : NULL;
    return n != NULL ? n : "(unnamed)";
}

void wl_d3g_log_once(WlD3d8Fn fn, const char *what) {
    g_d3g.unsupported++;
    if ((unsigned)fn >= WL_D3D8_FN_COUNT || g_d3g.logged[fn]) {
        return;
    }
    g_d3g.logged[fn] = 1;
    if (g_d3g.names != NULL && g_d3g.names[fn] != NULL) {
        WL_LOG_W(D3G_TAG, "%s %s", g_d3g.names[fn], what);
    } else {
        WL_LOG_W(D3G_TAG, "function %u %s", (unsigned)fn, what);
    }
}

// ---- States -------------------------------------------------------------------------------------------------

// The version's number of a state -> the replacement's name (WL_D3D8_*_COUNT: none), from the tables made at enable
static inline WlD3d8Rs rs_name(uint32_t vrs) {
    return vrs < 256u ? (WlD3d8Rs)(g_d3g.rs_of[vrs] & ~D3G_SHARED) : WL_D3D8_RS_COUNT;
}
static inline WlD3d8Tss tss_name(uint32_t vtss) {
    return vtss < 64u ? (WlD3d8Tss)(g_d3g.tss_of[vtss] & ~D3G_SHARED) : WL_D3D8_TSS_COUNT;
}

// A state's new value, to the device, the shadow and the guest's array. The same value as the shadow holds, and the
// array too (the title may have written another inline since: that one is the sync's), is nothing to do, but where
// another number of the version has the same name (D3G_SHARED: the device's value is not this number's).
static inline void rs_apply(uint32_t vrs, uint32_t nm, uint32_t value) {
    uint32_t raw = WL_XB_LE32(value);
    volatile uint32_t *arr = g_d3g.rs_arr;
    if (g_d3g.rs_shadow[vrs] == raw && (nm & D3G_SHARED) == 0 && (arr == NULL || arr[vrs] == raw)) {
        return;
    }
    wl_d3d8_set_render_state(g_d3g.dev, (WlD3d8Rs)(nm & ~D3G_SHARED), value);
    g_d3g.rs_shadow[vrs] = raw;
    if (arr != NULL) {
        arr[vrs] = raw;
    }
}
static inline void tss_apply(uint32_t stage, uint32_t vtss, uint32_t nm, uint32_t value) {
    uint32_t raw = WL_XB_LE32(value);
    volatile uint32_t *arr = g_d3g.tss_arr;
    uint32_t at = stage * g_d3g.tss_n + vtss;
    if (g_d3g.tss_shadow[stage][vtss] == raw && (nm & D3G_SHARED) == 0 && (arr == NULL || arr[at] == raw)) {
        return;
    }
    wl_d3d8_set_texture_stage_state(g_d3g.dev, stage, (WlD3d8Tss)(nm & ~D3G_SHARED), value);
    g_d3g.tss_shadow[stage][vtss] = raw;
    if (arr != NULL) {
        arr[at] = raw;
    }
}

void wl_d3g_set_rs_ver(uint32_t vrs, uint32_t value) {
    if (vrs < 256u) {
        uint32_t nm = g_d3g.rs_of[vrs];
        if ((nm & ~D3G_SHARED) != WL_D3D8_RS_COUNT) {
            rs_apply(vrs, nm, value);
        }
    }
}

void wl_d3g_set_tss_ver(uint32_t stage, uint32_t vtss, uint32_t value) {
    if (stage < 4u && vtss < 64u) {
        uint32_t nm = g_d3g.tss_of[vtss];
        if ((nm & ~D3G_SHARED) != WL_D3D8_TSS_COUNT) {
            tss_apply(stage, vtss, nm, value);
        }
    }
}

void wl_d3g_set_rs(WlD3d8Rs rs, uint32_t value) {
    int v = (unsigned)rs < WL_D3D8_RS_COUNT ? g_d3g.rs_ver[rs] : -1;
    if (v >= 0) {
        wl_d3g_set_rs_ver((uint32_t)v, value);
    } else if ((unsigned)rs < WL_D3D8_RS_COUNT) {
        wl_d3d8_set_render_state(g_d3g.dev, rs, value);
    }
}

// n states by the replacement's names, each as wl_d3g_set_rs does (a pixel shader's definition)
void wl_d3g_set_rs_names(const WlD3d8Rs *names, const uint32_t *values, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        WlD3d8Rs rs = names[i];
        int v = (unsigned)rs < WL_D3D8_RS_COUNT ? g_d3g.rs_ver[rs] : -1;
        if (v >= 0) {
            uint32_t nm = g_d3g.rs_of[v];
            if ((nm & ~D3G_SHARED) != WL_D3D8_RS_COUNT) {
                rs_apply((uint32_t)v, nm, values[i]);
            }
        } else if ((unsigned)rs < WL_D3D8_RS_COUNT) {
            wl_d3d8_set_render_state(g_d3g.dev, rs, values[i]);
        }
    }
}

static void set_tss(uint32_t stage, WlD3d8Tss tss, uint32_t value) {
    int v = (unsigned)tss < WL_D3D8_TSS_COUNT ? g_d3g.tss_ver[tss] : -1;
    if (v >= 0) {
        wl_d3g_set_tss_ver(stage, (uint32_t)v, value);
    } else if (stage < 4u && (unsigned)tss < WL_D3D8_TSS_COUNT) {
        wl_d3d8_set_texture_stage_state(g_d3g.dev, stage, tss, value);
    }
}

// Whether any of n words of the title's array (guest memory) is not its shadow's: no branch inside, four words a turn
// (the ranges are whole fours but for a table without the deferred limits: the last words are then looked at apart)
static __attribute__((noinline)) uint32_t words_differ_tail(const volatile uint32_t *a, const uint32_t *b, uint32_t n) {
    uint32_t acc = 0;
    for (uint32_t i = 0; i < n; i++) {
        acc |= a[i] ^ b[i];
    }
    return acc;
}
static inline uint32_t quads_differ(const volatile uint32_t *a, const uint32_t *b, uint32_t q) {
    uint32_t acc = 0;
    const volatile uint32_t *end = a + 4u * q;
    while (a != end) {
        acc |= (a[0] ^ b[0]) | (a[1] ^ b[1]) | (a[2] ^ b[2]) | (a[3] ^ b[3]);
        a += 4;
        b += 4;
    }
    return acc;
}
static inline uint32_t words_differ(const volatile uint32_t *a, const uint32_t *b, uint32_t n) {
    uint32_t acc = quads_differ(a, b, n >> 2);
    if ((n & 3u) != 0) {
        acc |= words_differ_tail(a + (n & ~3u), b + (n & ~3u), n & 3u);
    }
    return acc;
}

// The words the title writes itself are those below the complex states: render states [0, rs_deferred_max) (the
// deferred ones, and the simple ones D3D8.h's inline SetRenderState writes into the array after the push-buffer
// method: the conformance scene inline_states, the pixel shader's constants) and texture-stage states
// [0, tss_deferred_max) of each stage. The complex states have functions of their own, which write the array and
// the shadow, as does every function here. A table without the limits, and the switch d3d8syncold
// (wl_d3d8_guest_sync_old), compare every word. The range is widened to whole fours (the loop's turns), the words
// beside it being states of the same array.
static int s_sync_old; // (outside g_d3g: set at boot, before the table is enabled)
static uint32_t round_up4(uint32_t v, uint32_t limit) { // (not past the array's end)
    uint32_t r = (v + 3u) & ~3u;
    return r < limit ? r : v;
}
static void sync_ranges(void) {
    const WlD3d8Xdk *x = g_d3g.xdk;
    uint32_t lo = 0, hi = g_d3g.rs_n, thi = g_d3g.tss_n;
    if (!s_sync_old && !wl_d3g_ltcg_sync_all()) { // (an LTCG title's complex setters are its own code)
        if (x->rs_deferred_max > 0 && x->rs_deferred_max < g_d3g.rs_n) {
            hi = round_up4(x->rs_deferred_max, g_d3g.rs_n);
        }
        if (x->tss_deferred_max > 0 && x->tss_deferred_max < g_d3g.tss_n) {
            thi = round_up4(x->tss_deferred_max, g_d3g.tss_n);
        }
    }
    g_d3g.sync_rs_lo = (uint16_t)lo;
    g_d3g.sync_rs_hi = (uint16_t)hi;
    g_d3g.sync_tss_hi = (uint16_t)thi;
}

// The words that differ: the shadow takes them and the device is told (not inline: the common sync has none)
static void rs_word(uint32_t i) {
    uint32_t raw = g_d3g.rs_arr[i];
    if (raw != g_d3g.rs_shadow[i]) {
        g_d3g.rs_shadow[i] = raw;
        WlD3d8Rs rs = rs_name(i);
        if (rs != WL_D3D8_RS_COUNT) {
            wl_d3d8_set_render_state(g_d3g.dev, rs, WL_XB_LE32(raw));
        }
    }
}
static void tss_word(uint32_t s, uint32_t i) {
    uint32_t raw = g_d3g.tss_arr[s * g_d3g.tss_n + i];
    if (raw != g_d3g.tss_shadow[s][i]) {
        g_d3g.tss_shadow[s][i] = raw;
        WlD3d8Tss tss = tss_name(i);
        if (tss != WL_D3D8_TSS_COUNT) {
            wl_d3d8_set_texture_stage_state(g_d3g.dev, s, tss, WL_XB_LE32(raw));
        }
    }
}
static __attribute__((noinline)) void sync_rs_slow(uint32_t lo, uint32_t hi) {
    uint32_t i = lo;
    g_d3g.sync_hit = 1; // (a word the title wrote itself: glue3's trust)
    for (; i + 4u <= hi; i += 4u) { // (a four of equal words passed over at once)
        if (quads_differ(g_d3g.rs_arr + i, g_d3g.rs_shadow + i, 1) != 0) {
            rs_word(i);
            rs_word(i + 1u);
            rs_word(i + 2u);
            rs_word(i + 3u);
        }
    }
    for (; i < hi; i++) {
        rs_word(i);
    }
}
static __attribute__((noinline)) void sync_tss_slow(uint32_t s, uint32_t hi) {
    uint32_t i = 0;
    g_d3g.sync_hit = 1;
    for (; i + 4u <= hi; i += 4u) {
        if (quads_differ(g_d3g.tss_arr + s * g_d3g.tss_n + i, g_d3g.tss_shadow[s] + i, 1) != 0) {
            tss_word(s, i);
            tss_word(s, i + 1u);
            tss_word(s, i + 2u);
            tss_word(s, i + 3u);
        }
    }
    for (; i < hi; i++) {
        tss_word(s, i);
    }
}

// The words compared and those that differ brought in (the slow paths set g_d3g.sync_hit: words the title wrote itself)
static inline __attribute__((always_inline)) void sync_compare(void) {
    if (g_d3g.rs_arr != NULL) {
        uint32_t lo = g_d3g.sync_rs_lo, hi = g_d3g.sync_rs_hi;
        if (words_differ(g_d3g.rs_arr + lo, g_d3g.rs_shadow + lo, hi - lo) != 0) {
            sync_rs_slow(lo, hi);
        }
    }
    if (g_d3g.tss_arr != NULL) {
        uint32_t hi = g_d3g.sync_tss_hi, stride = g_d3g.tss_n;
        const volatile uint32_t *a = g_d3g.tss_arr;
        if ((hi & 3u) == 0) { // (the common: whole fours)
            for (uint32_t s = 0; s < 4u; s++, a += stride) {
                if (quads_differ(a, g_d3g.tss_shadow[s], hi >> 2) != 0) {
                    sync_tss_slow(s, hi);
                }
            }
        } else {
            for (uint32_t s = 0; s < 4u; s++, a += stride) {
                if (words_differ(a, g_d3g.tss_shadow[s], hi) != 0) {
                    sync_tss_slow(s, hi);
                }
            }
        }
    }
}

// The arrays trusted (glue3). Where the version's D3D8.h calls a function for every state it sets (its
// table has SetRenderState_Deferred and SetTextureState_Deferred or SetTextureStageState: 3223 .. 3911), the title
// writes the arrays only after the function, and the value the function put there (SetRenderState_Simple's inline
// write): a word the sync finds changed is one the title's own code wrote. Halo (3911) wrote none in a30, d20 and c40
// (0.8 to 1.3 million draws each, its menus and loads too), and the compare was ~1.2% of a frame (Dolphin). So once
// D3G_SYNC_LEARN presents went by with no such word, the arrays are compared before clears and presents only; a word
// found changed there, or before a draw while still learning, is logged and the arrays are compared before every draw
// from then on. (A title that does write one after the learning: the draws up to the next clear or present are drawn
// with the states before it.) Later versions write their deferred states into the arrays: compared before every draw.
// The switch d3d8glue3old (wl_d3d8_guest_glue3_old): before every draw, as before.
static int s_glue3_old; // (outside g_d3g: set at boot, before the table is enabled)

static void ways_build(void);

static __attribute__((noinline)) void sync_found(void) {
    int trusted = !g_d3g.sync_draws;
    g_d3g.sync_hit = 0;
    if (g_d3g.sync_learn != 0 || !g_d3g.sync_draws) {
        WL_LOG_I(D3G_TAG, "a word of the inline arrays the title wrote itself: they are compared before every draw");
    }
    g_d3g.sync_learn = 0;
    g_d3g.sync_draws = 1;
    if (trusted) {
        ways_build(); // (tev2: the quick tests that compare the arrays from now on)
    }
}

void wl_d3g_sync_arrays(void) {
    if ((g_d3g.bind.flags & WL_D3D8_BIND_LTCG) != 0) {
        wl_d3g_ltcg_transforms_sync(); // (the inlined SetTransform's)
        wl_d3g_ltcg_materials_sync();  // (the inlined SetMaterial's)
    }
    sync_compare();
    if (g_d3g.sync_hit) {
        sync_found();
    }
}

void wl_d3g_sync_frame(int present) {
    sync_compare();
    if (g_d3g.sync_hit) {
        sync_found();
    } else if (present && g_d3g.sync_learn != 0 && --g_d3g.sync_learn == 0) {
        g_d3g.sync_draws = 0;
        ways_build(); // (tev2: the quick tests of trusted arrays)
        WL_LOG_I(D3G_TAG, "the inline arrays held no word the title wrote itself over %u presents: compared before clears "
                 "and presents only", D3G_SYNC_LEARN);
    }
}

void wl_d3d8_guest_sync_old(void) {
    s_sync_old = 1;
    if (g_d3g.on) {
        sync_ranges();
    }
}

void wl_d3g_states_from_device(void) {
    for (uint32_t i = 0; i < g_d3g.rs_n; i++) {
        WlD3d8Rs rs = rs_name(i);
        uint32_t v = rs != WL_D3D8_RS_COUNT ? wl_d3d8_get_render_state(g_d3g.dev, rs) : 0;
        g_d3g.rs_shadow[i] = WL_XB_LE32(v);
        if (g_d3g.rs_arr != NULL) {
            g_d3g.rs_arr[i] = WL_XB_LE32(v);
        }
    }
    for (uint32_t s = 0; s < 4u; s++) {
        for (uint32_t i = 0; i < g_d3g.tss_n; i++) {
            WlD3d8Tss tss = tss_name(i);
            uint32_t v = tss != WL_D3D8_TSS_COUNT ? wl_d3d8_get_texture_stage_state(g_d3g.dev, s, tss) : 0;
            g_d3g.tss_shadow[s][i] = WL_XB_LE32(v);
            if (g_d3g.tss_arr != NULL) {
                g_d3g.tss_arr[s * g_d3g.tss_n + i] = WL_XB_LE32(v);
            }
        }
    }
}

// The pixel shader's states are push-buffer methods of the NV2A's register combiners, the same in every
// version (D3DSIMPLERENDERSTATEENCODE's first entries): what a table without simple_encode still maps.
static void ps_methods(void (*add)(WlD3d8Rs rs, uint32_t method)) {
    static const WlD3d8Rs alpha_in[8] = {WL_D3D8_RS_PSALPHAINPUTS0, WL_D3D8_RS_PSALPHAINPUTS1, WL_D3D8_RS_PSALPHAINPUTS2,
                                         WL_D3D8_RS_PSALPHAINPUTS3, WL_D3D8_RS_PSALPHAINPUTS4, WL_D3D8_RS_PSALPHAINPUTS5,
                                         WL_D3D8_RS_PSALPHAINPUTS6, WL_D3D8_RS_PSALPHAINPUTS7};
    for (uint32_t i = 0; i < 8u; i++) {
        add(alpha_in[i], 0x040260u + 4u * i);
        add((WlD3d8Rs)(WL_D3D8_RS_PSCONSTANT0_0 + i), 0x040A60u + 4u * i);
        add((WlD3d8Rs)(WL_D3D8_RS_PSCONSTANT1_0 + i), 0x040A80u + 4u * i);
        add((WlD3d8Rs)(WL_D3D8_RS_PSALPHAOUTPUTS0 + i), 0x040AA0u + 4u * i);
        add((WlD3d8Rs)(WL_D3D8_RS_PSRGBINPUTS0 + i), 0x040AC0u + 4u * i);
        add((WlD3d8Rs)(WL_D3D8_RS_PSRGBOUTPUTS0 + i), 0x041E40u + 4u * i);
    }
    add(WL_D3D8_RS_PSFINALCOMBINERINPUTSABCD, 0x040288u);
    add(WL_D3D8_RS_PSFINALCOMBINERINPUTSEFG, 0x04028Cu);
    add(WL_D3D8_RS_PSCOMPAREMODE, 0x0417F8u);
    add(WL_D3D8_RS_PSFINALCOMBINERCONSTANT0, 0x041E20u);
    add(WL_D3D8_RS_PSFINALCOMBINERCONSTANT1, 0x041E24u);
    add(WL_D3D8_RS_PSCOMBINERCOUNT, 0x041E60u);
    add(WL_D3D8_RS_PSDOTMAPPING, 0x041E74u);
    add(WL_D3D8_RS_PSINPUTTEXTURE, 0x041E78u);
}

// The simple states' methods in a hash (open addressing, 256 slots, at most 128 entries): a call's method found in a
// probe or two
static inline uint32_t simple_slot(uint32_t method) {
    return (method * 0x9E3779B1u) >> 24;
}
static void simple_add_vrs(uint32_t vrs, uint32_t method) {
    // a method two states share (the encode table's filler) maps to neither: the array brings those in
    uint32_t h = simple_slot(method);
    while (g_d3g.simple_hash[h].method != 0xFFFFFFFFu) {
        if (g_d3g.simple_hash[h].method == method) {
            g_d3g.simple_hash[h].vrs = D3G_SIMPLE_FILLER;
            g_d3g.simple_hash[h].rs = WL_D3D8_RS_COUNT;
            return;
        }
        h = (h + 1u) & 255u;
    }
    if (g_d3g.simple_count < 128u) {
        g_d3g.simple_hash[h].method = method;
        g_d3g.simple_hash[h].vrs = (uint16_t)vrs;
        g_d3g.simple_hash[h].rs = g_d3g.rs_of[vrs]; // (D3G_SHARED kept: the state's)
        g_d3g.simple_count++;
    }
}
static void simple_add_ps(WlD3d8Rs rs, uint32_t method) {
    int v = g_d3g.rs_ver[rs];
    if (v >= 0) {
        simple_add_vrs((uint32_t)v, method);
    }
}

static void build_simple(void) {
    const WlD3d8Xdk *x = g_d3g.xdk;
    g_d3g.simple_count = 0;
    for (uint32_t i = 0; i < 256u; i++) {
        g_d3g.simple_hash[i].method = 0xFFFFFFFFu;
        g_d3g.simple_hash[i].vrs = D3G_SIMPLE_EMPTY;
        g_d3g.simple_hash[i].rs = WL_D3D8_RS_COUNT;
    }
    if (x->simple_encode != NULL) { // [rs_simple_max], by the version's number, as D3D8.h indexes it
        for (uint32_t vrs = 0; vrs < x->rs_simple_max && vrs < g_d3g.rs_n; vrs++) {
            simple_add_vrs(vrs, x->simple_encode[vrs]);
        }
    } else {
        ps_methods(simple_add_ps); // (at least the pixel shader's, which no version moves)
    }
}

int wl_d3g_simple_state(uint32_t method) {
    uint32_t h = simple_slot(method);
    while (g_d3g.simple_hash[h].method != 0xFFFFFFFFu) {
        if (g_d3g.simple_hash[h].method == method) {
            return g_d3g.simple_hash[h].vrs < D3G_SIMPLE_EMPTY ? (int)g_d3g.simple_hash[h].vrs : -1;
        }
        h = (h + 1u) & 255u;
    }
    return -1;
}

// ---- The state functions -------------------------------------------------------------------------------------

static uint32_t f_simple(WlD3d8Fn fn) { // (Method, Value)
    (void)fn;
    uint32_t method = wl_d3g_arg(0), value = wl_d3g_arg(1);
    uint32_t h = simple_slot(method);
    const D3gSimple *e;
    while ((e = &g_d3g.simple_hash[h])->method != method) {
        if (e->method == 0xFFFFFFFFu) {
            return 0; // a method the table lacks: the array brings the state in at the next draw
        }
        h = (h + 1u) & 255u;
    }
    if (e->vrs < D3G_SIMPLE_EMPTY && (e->rs & ~D3G_SHARED) != WL_D3D8_RS_COUNT) { // (not a filler's, nor a nameless)
        rs_apply(e->vrs, e->rs, value);
    }
    return 0;
}
static uint32_t f_rs_by_number(WlD3d8Fn fn) { // (State, Value): NotInline, Deferred
    (void)fn;
    uint32_t vrs = wl_d3g_arg(0), value = wl_d3g_arg(1);
    wl_d3g_set_rs_ver(vrs, value);
    return 0;
}
static uint32_t f_get_rs(WlD3d8Fn fn) { // (State, *pValue)
    (void)fn;
    uint32_t vrs = wl_d3g_arg(0), p = wl_d3g_arg(1);
    WlD3d8Rs rs = rs_name(vrs);
    if (p != 0) {
        wl_xb_wr32(p, rs != WL_D3D8_RS_COUNT ? wl_d3d8_get_render_state(g_d3g.dev, rs) : 0);
    }
    return 0;
}

// SetRenderState_<Name>(Value): the complex states, one function each.
static const struct {
    uint16_t fn, rs;
} k_complex[] = {
    {WL_D3D8_FN_D3DDevice_SetRenderState_Ambient, WL_D3D8_RS_AMBIENT},
    {WL_D3D8_FN_D3DDevice_SetRenderState_BackFillMode, WL_D3D8_RS_BACKFILLMODE},
    {WL_D3D8_FN_D3DDevice_SetRenderState_CullMode, WL_D3D8_RS_CULLMODE},
    {WL_D3D8_FN_D3DDevice_SetRenderState_DoNotCullUncompressed, WL_D3D8_RS_DONOTCULLUNCOMPRESSED},
    {WL_D3D8_FN_D3DDevice_SetRenderState_Dxt1NoiseEnable, WL_D3D8_RS_DXT1NOISEENABLE},
    {WL_D3D8_FN_D3DDevice_SetRenderState_EdgeAntiAlias, WL_D3D8_RS_EDGEANTIALIAS},
    {WL_D3D8_FN_D3DDevice_SetRenderState_FillMode, WL_D3D8_RS_FILLMODE},
    {WL_D3D8_FN_D3DDevice_SetRenderState_FogColor, WL_D3D8_RS_FOGCOLOR},
    {WL_D3D8_FN_D3DDevice_SetRenderState_FrontFace, WL_D3D8_RS_FRONTFACE},
    {WL_D3D8_FN_D3DDevice_SetRenderState_LineWidth, WL_D3D8_RS_LINEWIDTH},
    {WL_D3D8_FN_D3DDevice_SetRenderState_LogicOp, WL_D3D8_RS_LOGICOP},
    {WL_D3D8_FN_D3DDevice_SetRenderState_MultiSampleAntiAlias, WL_D3D8_RS_MULTISAMPLEANTIALIAS},
    {WL_D3D8_FN_D3DDevice_SetRenderState_MultiSampleMask, WL_D3D8_RS_MULTISAMPLEMASK},
    {WL_D3D8_FN_D3DDevice_SetRenderState_MultiSampleMode, WL_D3D8_RS_MULTISAMPLEMODE},
    {WL_D3D8_FN_D3DDevice_SetRenderState_MultiSampleRenderTargetMode, WL_D3D8_RS_MULTISAMPLERENDERTARGETMODE},
    {WL_D3D8_FN_D3DDevice_SetRenderState_MultiSampleType, WL_D3D8_RS_MULTISAMPLETYPE},
    {WL_D3D8_FN_D3DDevice_SetRenderState_NormalizeNormals, WL_D3D8_RS_NORMALIZENORMALS},
    {WL_D3D8_FN_D3DDevice_SetRenderState_OcclusionCullEnable, WL_D3D8_RS_OCCLUSIONCULLENABLE},
    {WL_D3D8_FN_D3DDevice_SetRenderState_PSTextureModes, WL_D3D8_RS_PSTEXTUREMODES},
    {WL_D3D8_FN_D3DDevice_SetRenderState_RopZCmpAlwaysRead, WL_D3D8_RS_ROPZCMPALWAYSREAD},
    {WL_D3D8_FN_D3DDevice_SetRenderState_RopZRead, WL_D3D8_RS_ROPZREAD},
    {WL_D3D8_FN_D3DDevice_SetRenderState_SampleAlpha, WL_D3D8_RS_SAMPLEALPHA},
    {WL_D3D8_FN_D3DDevice_SetRenderState_ShadowFunc, WL_D3D8_RS_SHADOWFUNC},
    {WL_D3D8_FN_D3DDevice_SetRenderState_StencilCullEnable, WL_D3D8_RS_STENCILCULLENABLE},
    {WL_D3D8_FN_D3DDevice_SetRenderState_StencilEnable, WL_D3D8_RS_STENCILENABLE},
    {WL_D3D8_FN_D3DDevice_SetRenderState_StencilFail, WL_D3D8_RS_STENCILFAIL},
    {WL_D3D8_FN_D3DDevice_SetRenderState_TextureFactor, WL_D3D8_RS_TEXTUREFACTOR},
    {WL_D3D8_FN_D3DDevice_SetRenderState_TwoSidedLighting, WL_D3D8_RS_TWOSIDEDLIGHTING},
    {WL_D3D8_FN_D3DDevice_SetRenderState_VertexBlend, WL_D3D8_RS_VERTEXBLEND},
    {WL_D3D8_FN_D3DDevice_SetRenderState_YuvEnable, WL_D3D8_RS_YUVENABLE},
    {WL_D3D8_FN_D3DDevice_SetRenderState_ZBias, WL_D3D8_RS_ZBIAS},
    {WL_D3D8_FN_D3DDevice_SetRenderState_ZEnable, WL_D3D8_RS_ZENABLE},
};
static uint16_t s_complex_rs[WL_D3D8_FN_COUNT];

static uint32_t f_rs_complex(WlD3d8Fn fn) { // (Value)
    wl_d3g_set_rs((WlD3d8Rs)s_complex_rs[fn], wl_d3g_arg(0));
    return 0;
}

static uint32_t f_tss_by_number(WlD3d8Fn fn) { // (Stage, Type, Value): NotInline, Deferred, BumpEnv
    (void)fn;
    uint32_t stage = wl_d3g_arg(0), vtss = wl_d3g_arg(1), value = wl_d3g_arg(2);
    wl_d3g_set_tss_ver(stage, vtss, value);
    return 0;
}
static uint32_t f_tss_named(WlD3d8Fn fn) { // (Stage, Value)
    WlD3d8Tss tss = fn == WL_D3D8_FN_D3DDevice_SetTextureState_TexCoordIndex ? WL_D3D8_TSS_TEXCOORDINDEX
                    : fn == WL_D3D8_FN_D3DDevice_SetTextureState_BorderColor ? WL_D3D8_TSS_BORDERCOLOR
                                                                             : WL_D3D8_TSS_COLORKEYCOLOR;
    set_tss(wl_d3g_arg(0), tss, wl_d3g_arg(1));
    return 0;
}
static uint32_t f_get_tss(WlD3d8Fn fn) { // (Stage, Type, *pValue)
    (void)fn;
    uint32_t stage = wl_d3g_arg(0), p = wl_d3g_arg(2);
    WlD3d8Tss tss = tss_name(wl_d3g_arg(1));
    if (p != 0) {
        wl_xb_wr32(p, stage < 4u && tss != WL_D3D8_TSS_COUNT ? wl_d3d8_get_texture_stage_state(g_d3g.dev, stage, tss) : 0);
    }
    return 0;
}
static uint32_t f_ok(WlD3d8Fn fn) { // the debug builds' parameter checks: always fine
    (void)fn;
    return D3G_S_OK;
}

static const D3gFn k_state_fns[WL_D3D8_FN_COUNT] = {
    [WL_D3D8_FN_D3DDevice_SetRenderState_Simple] = f_simple,
    [WL_D3D8_FN_D3DDevice_SetRenderState_Deferred] = f_rs_by_number,
    [WL_D3D8_FN_D3DDevice_SetRenderStateNotInline] = f_rs_by_number,
    [WL_D3D8_FN_D3DDevice_GetRenderState] = f_get_rs,
    [WL_D3D8_FN_D3DDevice_SetTextureStageState] = f_tss_by_number,
    [WL_D3D8_FN_D3DDevice_SetTextureStageStateNotInline] = f_tss_by_number,
    [WL_D3D8_FN_D3DDevice_SetTextureState_Deferred] = f_tss_by_number,
    [WL_D3D8_FN_D3DDevice_SetTextureState_BumpEnv] = f_tss_by_number,
    [WL_D3D8_FN_D3DDevice_SetTextureState_TexCoordIndex] = f_tss_named,
    [WL_D3D8_FN_D3DDevice_SetTextureState_BorderColor] = f_tss_named,
    [WL_D3D8_FN_D3DDevice_SetTextureState_ColorKeyColor] = f_tss_named,
    [WL_D3D8_FN_D3DDevice_GetTextureStageState] = f_get_tss,
    [WL_D3D8_FN_D3DDevice_SetTextureStageStateParameterCheck] = f_ok,
    [WL_D3D8_FN_D3DDevice_SetTextureState_ParameterCheck] = f_ok,
};

// ---- The state calls' quick tests (glue3; the bridge's, below) -------------------------------------
static inline int rs_holds(uint32_t vrs, uint32_t raw) { // raw: the guest's byte order
    return g_d3g.rs_shadow[vrs] == raw && g_d3g.rs_cmp[vrs] == raw;
}
static inline int rs_holds_host(uint32_t vrs, uint32_t v) { // v: host order (a register's)
    return WL_XB_LE32(g_d3g.rs_shadow[vrs]) == v && WL_XB_LE32(g_d3g.rs_cmp[vrs]) == v;
}
static inline int rs_quick_number(uint32_t vrs) { // a number of the version's array, its name its own
    return vrs < g_d3g.rs_n && (g_d3g.rs_of[vrs] & D3G_SHARED) == 0;
}
static inline int tss_holds(uint32_t stage, uint32_t vtss, uint32_t raw) {
    return stage < 4u && vtss < g_d3g.tss_n && (g_d3g.tss_of[vtss] & D3G_SHARED) == 0 &&
           g_d3g.tss_shadow[stage][vtss] == raw && g_d3g.tss_cmp[stage][vtss] == raw;
}
// SetRenderState_Simple's method -> the version's number (D3G_SIMPLE_NONE: not in the quick map)
static inline uint32_t simple_quick(uint32_t method) {
    uint32_t off = method - g_d3g.simple_base;
    uint32_t k = (off >> 2) | (off << 30); // (a method off the base's words: out of range)
    return k < g_d3g.simple_span ? g_d3g.simple_map[k] : D3G_SIMPLE_NONE;
}
// ---- The bridge ---------------------------------------------------------------------------------------------

// What a call needs, made at enable: the native function (NULL: none of its own, the slow path decides), the
// convention, the bytes it pops and what the bridge does besides.
// LEAN: the lean path may run it (a native function, the replacement on, not d3d8glue2old); FAST: a fastcall (its value,
// 8, is the bytes argv stands below the stack's arguments).
// QUICK: a state call's quick test first (glue3; LEAN and KEEPS too).
enum { D3G_F_NEEDS_DEV = 1, D3G_F_KEEPS = 2, D3G_F_LEAN = 4, D3G_F_FAST = 8, D3G_F_QUICK = 16 };
struct D3gDisp;
typedef void (*D3gQuick)(WlD3d8Fn fn, const struct D3gDisp *d, uint32_t sp); // (glue3: the state calls' quick tests)
// way: what the bridge runs for a LEAN call (glue4, made from the flags and the quick test: ways_build): the quick test
// (QUICK), the lean run (KEEPS) or the lean run after the flush; the flags tested as before with d3d8glue4old
// (way_old); NULL: not LEAN, call_full's.
typedef struct D3gDisp {
    D3gFn fn;
    D3gQuick way;
    uint8_t conv, pop, flags;
    uint8_t ret_pop;  // 4 + pop, the return address's word too (the lean path's; a pop over 251 is never LEAN)
    uint16_t quick_vrs; // a complex state's function: the version's number of its state (its quick test's)
} __attribute__((aligned(16))) D3gDisp; // (16 bytes on the Wii: an entry's address one shift)
static D3gDisp s_disp[WL_D3D8_FN_COUNT];
static D3gQuick s_quick[WL_D3D8_FN_COUNT]; // each state function's quick test (D3G_F_QUICK; glue3)
static D3gQuick s_quick_t[WL_D3D8_FN_COUNT]; // ... while the arrays are trusted (tev2; NULL: s_quick's)
// Functions whose library code touches nothing of the device, only the title's own static data: the title's code
// runs for them with the replacement on too. D3DDevice_GetDeviceCaps copies the library's D3DCAPS8 table
// (XDK 3911 d3d8.lib: 0x35 words by rep movsd from a constant table, no device).
static const uint8_t k_own_code[WL_D3D8_FN_COUNT] = {
    [WL_D3D8_FN_D3DDevice_GetDeviceCaps] = 1,
    // the library's answers from its own constant tables (the adapter and device type checked, the caps
    // copied, the format table's bits tested), no device read: the XDK's code is the XDK's behaviour
    [WL_D3D8_FN_Direct3D_GetDeviceCaps] = 1,
    [WL_D3D8_FN_Direct3D_CheckDeviceFormat] = 1,
    [WL_D3D8_FN_Direct3D_CheckDepthStencilMatch] = 1,
};

// The call's arguments: the guest stack's words after the return address, as host memory (a fastcall's two in ecx
// and edx are wl_d3g_arg's: argv is two words short of the stack's, so that argv[i] is the i-th). A stack that is
// not word aligned (never the compiler's) is copied.
static inline const uint32_t *stack_args(uint32_t sp, uint8_t conv) {
    const uint32_t *p;
    if ((sp & 3u) == 0) {
        p = (const uint32_t *)wl_xb_ptr(sp + 4u);
    } else {
        for (uint32_t i = 0; i < sizeof g_d3g.argbuf / sizeof g_d3g.argbuf[0]; i++) {
            g_d3g.argbuf[i] = WL_XB_LE32(wl_xb_rd32(sp + 4u + 4u * i));
        }
        p = g_d3g.argbuf;
    }
    return conv == WL_D3D8_FASTCALL ? p - 2 : p;
}

// The calls that are not the common one: a function the title's own code runs (not in the version's table, or one
// that needs no device), one with no native function, one called before the device is made.
static __attribute__((noinline)) void call_slow(WlD3d8Fn fn, void (*gen)(void)) {
    if (!g_d3g.on || (unsigned)fn >= WL_D3D8_FN_COUNT || !g_d3g.present[fn] || k_own_code[fn]) {
        if (g_d3g.on && (unsigned)fn < WL_D3D8_FN_COUNT && !k_own_code[fn]) {
            wl_d3g_log_once(fn, "is not in this version's table: the title's own code runs");
        }
        if (gen != NULL) {
            gen();
        }
        return;
    }
    uint8_t conv = g_d3g.cur_conv;
    const uint32_t *argv = g_d3g.argv;
    uint32_t sp = g_esp;
    g_d3g.cur_conv = g_d3g.conv[fn];
    g_d3g.argv = stack_args(sp, g_d3g.cur_conv);
    const D3gDisp *d = &s_disp[fn];
    uint32_t r = 0;
    if (d->fn != NULL && g_d3g.dev == NULL && (d->flags & D3G_F_NEEDS_DEV)) {
        wl_d3g_log_once(fn, "called before Direct3D_CreateDevice: ignored");
    } else if (d->fn != NULL) {
        wl_d3g_batch_put(fn);
        g_d3g.busy++;
        r = d->fn(fn);
        g_d3g.busy--;
    } else {
        wl_d3g_log_once(fn, "not replaced");
    }
    g_eax = r;
    g_esp = sp + 4u + g_d3g.pop[fn];
    g_d3g.cur_conv = conv; // (a callback a native function ran may have called back in)
    g_d3g.argv = argv;
}

// The common call (glue2): a call made while no other runs (busy 0: the title's own code called it, not a
// callback a native function ran, nor another thread while one waits in a native function), the device made, a
// native function, the stack word aligned. Nothing called before it is running, so the previous call's argv and
// cur_conv are not kept nor put back; a call made inside it finds busy 1 and takes call_full, which keeps and puts
// back this one's. Its guest state after the call is call_full's: eax the result, esp past the return address and
// the popped bytes, nothing else written. The switch d3d8glue2old (wl_d3d8_guest_glue2_old): every call by call_full.
static int s_glue2_old; // (outside g_d3g: set at boot, before the table is enabled)

static __attribute__((noinline)) void call_full(WlD3d8Fn fn, void (*gen)(void)) {
    const D3gDisp *d;
    if (__builtin_expect((unsigned)fn >= WL_D3D8_FN_COUNT || !g_d3g.on, 0) || (d = &s_disp[fn])->fn == NULL ||
        (g_d3g.dev == NULL && (d->flags & D3G_F_NEEDS_DEV))) {
        call_slow(fn, gen);
        return;
    }
    uint8_t conv = g_d3g.cur_conv;
    const uint32_t *argv = g_d3g.argv;
    uint32_t sp = g_esp;
    g_d3g.busy++;
    g_d3g.cur_conv = d->conv;
    g_d3g.argv = stack_args(sp, d->conv);
    if ((d->flags & D3G_F_KEEPS) == 0 && g_d3g.dev != NULL) {
        wl_d3d8_batch_flush(g_d3g.dev); // (immediate mode's pending draws drawn before what may write what they read)
    }
    g_eax = d->fn(fn);
    g_esp = sp + 4u + d->pop;
    g_d3g.cur_conv = conv; // (a callback a native function ran may have called back in)
    g_d3g.argv = argv;
    g_d3g.busy--;
}

// The lean call's run: only the new esp is kept over the native function.
static inline __attribute__((always_inline)) void call_lean(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) {
    uint32_t flags = d->flags;
    const uint8_t *p = (const uint8_t *)wl_xb_ptr(sp + 4u);
    uint32_t esp = sp + d->ret_pop;
    g_d3g.cur_conv = d->conv;
    g_d3g.argv = (const uint32_t *)(p - (flags & D3G_F_FAST));
    g_d3g.busy = 1;
    uint32_t r = d->fn(fn);
    g_esp = esp;
    g_eax = r;
    g_d3g.busy = 0;
}
static __attribute__((noinline)) void call_lean_flush(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) {
    wl_d3d8_batch_flush(g_d3g.dev); // (immediate mode's pending draws drawn before what may write what they read)
    call_lean(fn, d, sp);
}
// (its own function: the bridge has no frame, each of its ways a tail call: glue3)
static __attribute__((noinline, noipa)) void call_lean_keeps(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) {
    call_lean(fn, d, sp);
}

// The state calls' quick tests (glue3). Nine state calls in ten set the value the device holds already
// (Halo, deterministic fps_a30/d20/c40: 21 to 33 state calls a draw, the texture-stage ones 94-98% unchanged, the
// render states ~95%). The lean path hands a state function's call to its quick test (a tail call: no frame), which
// reads the arguments where the version's convention puts them (a fastcall's first two in ecx and edx: host order,
// compared with the shadow and the array byte-swapped; the stack's words as the guest wrote them, compared as they
// are) and finds the value in the shadow and in the array as rs_apply and tss_apply would (not where another number
// of the version shares the name: D3G_SHARED). Then the call is done as the native function would leave it: eax 0, esp
// past the return address and the popped bytes, nothing else written. Else the call runs by the lean path, as before.
// The switch d3d8glue3old: no quick tests.
static inline __attribute__((always_inline)) void quick_miss(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) {
    call_lean_keeps(fn, d, sp); // (a KEEPS function's lean run, as without the test)
}
static inline __attribute__((always_inline)) void quick_done(const D3gDisp *d, uint32_t sp) {
    g_esp = sp + d->ret_pop;
    g_eax = 0;
}
static inline const uint32_t *quick_args(uint32_t sp) { // the stack's words after the return address
    return (const uint32_t *)wl_xb_ptr(sp + 4u);
}
static void q_simple_fast(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) { // (Method: ecx, Value: edx)
    uint32_t vrs = simple_quick(g_ecx);
    if (vrs != D3G_SIMPLE_NONE && rs_holds_host(vrs, g_edx)) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}
static void q_simple(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) { // (Method, Value)
    const uint32_t *a = quick_args(sp);
    uint32_t vrs = simple_quick(WL_XB_LE32(a[0]));
    if (vrs != D3G_SIMPLE_NONE && rs_holds(vrs, a[1])) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}
static void q_rs_fast(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) { // (State: ecx, Value: edx)
    uint32_t vrs = g_ecx;
    if (rs_quick_number(vrs) && rs_holds_host(vrs, g_edx)) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}
static void q_rs(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) { // (State, Value)
    const uint32_t *a = quick_args(sp);
    uint32_t vrs = WL_XB_LE32(a[0]);
    if (rs_quick_number(vrs) && rs_holds(vrs, a[1])) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}
static void q_tss_fast(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) { // (Stage: ecx, Type: edx, Value)
    if (tss_holds(g_ecx, g_edx, quick_args(sp)[0])) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}
static void q_tss(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) { // (Stage, Type, Value)
    const uint32_t *a = quick_args(sp);
    if (tss_holds(WL_XB_LE32(a[0]), WL_XB_LE32(a[1]), a[2])) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}
static void q_complex_fast(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) { // (Value: ecx)
    if (rs_holds_host(d->quick_vrs, g_ecx)) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}
static void q_complex(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) { // (Value)
    if (rs_holds(d->quick_vrs, quick_args(sp)[0])) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}

// tev2: the quick tests while the arrays are trusted (g_d3g.sync_draws 0: glue3's learning saw no word the
// title wrote itself, and the sync compares the arrays before clears and presents only). Every value set goes to the
// shadow and the array together, so while the title writes none itself the array's word is the shadow's: the test
// reads the shadow alone (no word of guest memory but the argument), and finds whether a number is one of the version's
// own in one table (s_rs_q, s_tss_q: rs_quick_number's and tss_holds' tests, made at enable). A title that writes a
// word itself after the learning (none seen in Halo) has it taken at the next clear or present, as the sync takes it,
// and the ways go back to the tests above from then on (sync_found). The switch d3d8tev2old: the tests above always.
static int s_tev2_old;    // (outside g_d3g: set at boot, before the table is enabled)
static uint8_t s_rs_q[256]; // 1: a number of the version's array, its name its own (rs_quick_number)
static uint8_t s_tss_q[64]; // 1: the same for a texture-stage state (tss_holds' tests but the stage's)
static inline int rs_holds_t(uint32_t vrs, uint32_t raw) {
    return g_d3g.rs_shadow[vrs] == raw;
}
static inline int rs_holds_host_t(uint32_t vrs, uint32_t v) {
    return WL_XB_LE32(g_d3g.rs_shadow[vrs]) == v;
}
static inline int rs_quick_t(uint32_t vrs) {
    return vrs < 256u && s_rs_q[vrs] != 0;
}
static inline int tss_holds_t(uint32_t stage, uint32_t vtss, uint32_t raw) {
    return stage < 4u && vtss < 64u && s_tss_q[vtss] != 0 && g_d3g.tss_shadow[stage][vtss] == raw;
}
static void q_simple_fast_t(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) {
    uint32_t vrs = simple_quick(g_ecx);
    if (vrs != D3G_SIMPLE_NONE && rs_holds_host_t(vrs, g_edx)) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}
static void q_simple_t(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) {
    const uint32_t *a = quick_args(sp);
    uint32_t vrs = simple_quick(WL_XB_LE32(a[0]));
    if (vrs != D3G_SIMPLE_NONE && rs_holds_t(vrs, a[1])) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}
static void q_rs_fast_t(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) {
    uint32_t vrs = g_ecx;
    if (rs_quick_t(vrs) && rs_holds_host_t(vrs, g_edx)) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}
static void q_rs_t(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) {
    const uint32_t *a = quick_args(sp);
    uint32_t vrs = WL_XB_LE32(a[0]);
    if (rs_quick_t(vrs) && rs_holds_t(vrs, a[1])) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}
static void q_tss_fast_t(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) {
    if (tss_holds_t(g_ecx, g_edx, quick_args(sp)[0])) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}
static void q_tss_t(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) {
    const uint32_t *a = quick_args(sp);
    if (tss_holds_t(WL_XB_LE32(a[0]), WL_XB_LE32(a[1]), a[2])) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}
static void q_complex_fast_t(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) {
    if (rs_holds_host_t(d->quick_vrs, g_ecx)) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}
static void q_complex_t(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) {
    if (rs_holds_t(d->quick_vrs, quick_args(sp)[0])) {
        quick_done(d, sp);
        return;
    }
    quick_miss(fn, d, sp);
}

// A state function's quick test by the version's convention (NULL: none); `trust`: tev2's, for trusted arrays
static D3gQuick quick_of(WlD3d8Fn fn, D3gFn native, uint8_t conv, uint16_t *quick_vrs, int trust) {
    int fast = conv == WL_D3D8_FASTCALL;
    if (native == f_simple) {
        return g_d3g.simple_span == 0 ? NULL
               : trust               ? (fast ? q_simple_fast_t : q_simple_t)
                                     : (fast ? q_simple_fast : q_simple);
    }
    if (native == f_rs_by_number) {
        return trust ? (fast ? q_rs_fast_t : q_rs_t) : (fast ? q_rs_fast : q_rs);
    }
    if (native == f_tss_by_number) {
        return trust ? (fast ? q_tss_fast_t : q_tss_t) : (fast ? q_tss_fast : q_tss);
    }
    if (native == f_rs_complex && s_complex_rs[fn] != 0) { // (its name's number, its own)
        int v = g_d3g.rs_ver[s_complex_rs[fn]];
        if (v >= 0 && (uint32_t)v < g_d3g.rs_n && (g_d3g.rs_of[v] & D3G_SHARED) == 0) {
            *quick_vrs = (uint16_t)v;
            return trust ? (fast ? q_complex_fast_t : q_complex_t) : (fast ? q_complex_fast : q_complex);
        }
    }
    return NULL;
}

// (d3d8glue4old: a LEAN call's flags tested as before glue4)
static __attribute__((noinline)) void way_old(WlD3d8Fn fn, const D3gDisp *d, uint32_t sp) {
    uint32_t flags = d->flags;
    if ((flags & D3G_F_QUICK) != 0) {
        s_quick[fn](fn, d, sp); // (glue3: a state call's quick test, its lean run when that fails)
    } else if (__builtin_expect((flags & D3G_F_KEEPS) != 0, 1)) {
        call_lean_keeps(fn, d, sp);
    } else {
        call_lean_flush(fn, d, sp);
    }
}

// The bridge: a LEAN call (glue2) made while no other runs, the device made, the stack word aligned, goes its way (glue4:
// d->way, made once, not the flags tested at every call, and none while there is no device: ways_build); every other
// call by call_full.
void wl_d3d8_guest_call(WlD3d8Fn fn, void (*gen)(void)) {
    if (__builtin_expect((unsigned)fn < WL_D3D8_FN_COUNT, 1)) {
        const D3gDisp *d = &s_disp[fn];
        uint32_t sp = g_esp;
        D3gQuick way = d->way;
        if (__builtin_expect((sp & 3u) == 0, 1) && __builtin_expect(g_d3g.busy == 0, 1) &&
            __builtin_expect(way != NULL, 1)) {
            way(fn, d, sp);
            return;
        }
    }
    call_full(fn, gen);
}

// d->way from the flags and the quick test (after every change of either, and once the device is made: none before,
// so that the bridge need not ask for the device; Direct3D_CreateDevice calls wl_d3g_ways_follow, and the device goes
// only with the replacement, wl_d3g_disable)
static int s_glue4_old; // (outside g_d3g: set at boot, before the table is enabled)
static void ways_build(void) {
    for (uint32_t i = 0; i < WL_D3D8_FN_COUNT; i++) {
        D3gDisp *d = &s_disp[i];
        uint32_t flags = d->flags;
        d->way = (flags & D3G_F_LEAN) == 0 || g_d3g.dev == NULL ? NULL
                 : s_glue4_old            ? way_old
                 : (flags & D3G_F_QUICK) != 0 ? (g_d3g.sync_draws == 0 && s_quick_t[i] != NULL ? s_quick_t[i] : s_quick[i])
                 : (flags & D3G_F_KEEPS) != 0 ? call_lean_keeps
                                              : call_lean_flush;
    }
}

void wl_d3g_ways_follow(void) {
    ways_build();
}

static void lean_off(void) { // (the replacement off, or d3d8glue2old: LEAN means on)
    for (uint32_t i = 0; i < WL_D3D8_FN_COUNT; i++) {
        s_disp[i].flags &= (uint8_t)~(D3G_F_LEAN | D3G_F_QUICK);
    }
    ways_build();
}
void wl_d3d8_guest_glue2_old(void) {
    s_glue2_old = 1;
    lean_off();
}
void wl_d3d8_guest_glue3_old(void) {
    s_glue3_old = 1;
    for (uint32_t i = 0; i < WL_D3D8_FN_COUNT; i++) {
        s_disp[i].flags &= (uint8_t)~D3G_F_QUICK;
    }
    ways_build();
    if (g_d3g.on) { // (after enable: the arrays compared before every draw from now on)
        g_d3g.sync_learn = 0;
        g_d3g.sync_draws = 1;
    }
}

// The switch d3d8glue4old: a LEAN call's flags tested in the bridge as before glue4 (way_old); boot.c also has GX's
// setters' shadows compared by a call (gx_shadow.h wl_gx_shadow_set_inline).
void wl_d3d8_guest_glue4_old(void) {
    s_glue4_old = 1;
    ways_build();
    wl_d3d8_set_glue4_old(true); // (every device's: vbcache.c's keys by memcmp)
}

// The switch d3d8tev2old: the quick tests compare the arrays while they are trusted too (tev2's above), and the device's
// combiner lookup and GX's TEV apply as before (device.h wl_d3d8_set_tev2_old)
void wl_d3d8_guest_tev2_old(void) {
    s_tev2_old = 1;
    memset(s_quick_t, 0, sizeof s_quick_t);
    ways_build();
    wl_d3d8_set_tev2_old(true); // (every device's: "d3d8tev2old")
}

// SetRenderState_Simple's quick map from the hash: a method that sets one state (not a filler's), its name its own
static void build_simple_quick(void) {
    uint32_t lo = 0xFFFFFFFFu, hi = 0;
    memset(g_d3g.simple_map, D3G_SIMPLE_NONE, sizeof g_d3g.simple_map);
    g_d3g.simple_base = 0;
    g_d3g.simple_span = 0;
    for (uint32_t h = 0; h < 256u; h++) {
        const D3gSimple *e = &g_d3g.simple_hash[h];
        if (e->method != 0xFFFFFFFFu && e->vrs < D3G_SIMPLE_NONE && (e->rs & D3G_SHARED) == 0) {
            lo = e->method < lo ? e->method : lo;
            hi = e->method > hi ? e->method : hi;
        }
    }
    if (lo > hi || (hi - lo) / 4u >= D3G_SIMPLE_SPAN) {
        return; // (none, or spread over more than the map: every call runs)
    }
    for (uint32_t h = 0; h < 256u; h++) {
        const D3gSimple *e = &g_d3g.simple_hash[h];
        if (e->method != 0xFFFFFFFFu && e->vrs < D3G_SIMPLE_NONE && (e->rs & D3G_SHARED) == 0 &&
            ((e->method - lo) & 3u) == 0) {
            g_d3g.simple_map[(e->method - lo) >> 2] = (uint8_t)e->vrs;
        }
    }
    g_d3g.simple_base = lo;
    g_d3g.simple_span = (hi - lo) / 4u + 1u;
}

int wl_d3d8_guest_on(void) {
    return g_d3g.on;
}

void wl_d3g_disable(void) {
    if (g_d3g.dev != NULL) {
        wl_d3g_dev_reset();
    }
    wl_d3g_res_reset();
    wl_d3g_sb_reset();
    memset(&g_d3g, 0, sizeof g_d3g);
    lean_off();
}

int wl_d3g_enable_xdk(const WlD3d8Binding *binding, const WlD3d8Xdk *xdk, const char *const *names) {
    if (binding == NULL || xdk == NULL) {
        return WL_ERR_ARG;
    }
    void *arena = g_d3g.arena; // (wl_d3d8_guest_prepare's, kept)
    uint32_t arena_bytes = g_d3g.arena_bytes;
    wl_d3g_disable();
    g_d3g.arena = arena;
    g_d3g.arena_bytes = arena_bytes;
    g_d3g.xdk = xdk;
    g_d3g.bind = *binding;
    g_d3g.names = names;
    g_d3g.rs_n = xdk->rs_count <= 256u ? xdk->rs_count : 256u;
    g_d3g.tss_n = xdk->tss_count <= 64u ? xdk->tss_count : 64u;
    if (g_d3g.rs_n != xdk->rs_count || g_d3g.tss_n != xdk->tss_count) {
        WL_LOG_W(D3G_TAG, "XDK %u: %u render states and %u texture states, more than the shadows hold", xdk->build,
                 xdk->rs_count, xdk->tss_count);
    }
    for (uint32_t i = 0; i < 256u; i++) {
        g_d3g.rs_of[i] = WL_D3D8_RS_COUNT;
    }
    for (uint32_t i = 0; i < 64u; i++) {
        g_d3g.tss_of[i] = WL_D3D8_TSS_COUNT;
    }
    {
        uint8_t used[256];
        memset(used, 0, sizeof used);
        for (uint32_t i = 0; i < g_d3g.rs_n; i++) {
            if (xdk->rs[i] < WL_D3D8_RS_COUNT) {
                used[xdk->rs[i]]++;
            }
        }
        for (uint32_t i = 0; i < g_d3g.rs_n; i++) {
            if (xdk->rs[i] < WL_D3D8_RS_COUNT) {
                g_d3g.rs_of[i] = (uint16_t)(xdk->rs[i] | (used[xdk->rs[i]] > 1u ? D3G_SHARED : 0u));
            }
        }
        memset(used, 0, sizeof used);
        for (uint32_t i = 0; i < g_d3g.tss_n; i++) {
            if (xdk->tss[i] < WL_D3D8_TSS_COUNT) {
                used[xdk->tss[i]]++;
            }
        }
        for (uint32_t i = 0; i < g_d3g.tss_n; i++) {
            if (xdk->tss[i] < WL_D3D8_TSS_COUNT) {
                g_d3g.tss_of[i] = (uint16_t)(xdk->tss[i] | (used[xdk->tss[i]] > 1u ? D3G_SHARED : 0u));
            }
        }
    }
    // the inline arrays as host memory (word aligned, as the title's are)
    if (binding->render_state_va != 0 && (binding->render_state_va & 3u) == 0) {
        g_d3g.rs_arr = (volatile uint32_t *)wl_xb_ptr(binding->render_state_va);
    }
    if (binding->texture_state_va != 0 && (binding->texture_state_va & 3u) == 0) {
        g_d3g.tss_arr = (volatile uint32_t *)wl_xb_ptr(binding->texture_state_va);
    }
    sync_ranges();
    // the quick paths' (no array: the shadow; a word read once a call, so not volatile: lwbrx where swapped)
    g_d3g.rs_cmp = g_d3g.rs_arr != NULL ? (const uint32_t *)wl_xb_ptr(binding->render_state_va) : g_d3g.rs_shadow;
    for (uint32_t s = 0; s < 4u; s++) {
        g_d3g.tss_cmp[s] = g_d3g.tss_arr != NULL ? (const uint32_t *)wl_xb_ptr(binding->texture_state_va) + s * g_d3g.tss_n
                                                 : g_d3g.tss_shadow[s];
    }
    for (uint32_t i = 0; i < 256u; i++) { // (tev2's quick tests)
        s_rs_q[i] = i < g_d3g.rs_n && (g_d3g.rs_of[i] & D3G_SHARED) == 0;
    }
    for (uint32_t i = 0; i < 64u; i++) {
        s_tss_q[i] = i < g_d3g.tss_n && (g_d3g.tss_of[i] & D3G_SHARED) == 0;
    }
    for (uint32_t i = 0; i < WL_D3D8_RS_COUNT; i++) {
        g_d3g.rs_ver[i] = -1;
    }
    for (uint32_t i = 0; i < WL_D3D8_TSS_COUNT; i++) {
        g_d3g.tss_ver[i] = -1;
    }
    for (uint32_t i = g_d3g.rs_n; i-- > 0;) { // the lowest number wins where two names share one
        uint16_t n = xdk->rs[i];
        if (n < WL_D3D8_RS_COUNT) {
            g_d3g.rs_ver[n] = (int16_t)i;
        }
    }
    for (uint32_t i = g_d3g.tss_n; i-- > 0;) {
        uint16_t n = xdk->tss[i];
        if (n < WL_D3D8_TSS_COUNT) {
            g_d3g.tss_ver[n] = (int16_t)i;
        }
    }
    for (uint32_t i = 0; i < xdk->func_count; i++) {
        const WlD3d8XdkFunc *f = &xdk->funcs[i];
        if (f->fn >= WL_D3D8_FN_COUNT) {
            continue;
        }
        g_d3g.present[f->fn] = 1;
        g_d3g.conv[f->fn] = f->conv;
        g_d3g.pop[f->fn] = f->conv == WL_D3D8_STDCALL   ? f->arg_bytes
                           : f->conv == WL_D3D8_FASTCALL ? (uint8_t)(f->arg_bytes > 8u ? f->arg_bytes - 8u : 0u)
                                                         : 0u;
    }
    build_simple();
    build_simple_quick();
    for (uint32_t i = 0; i < sizeof k_complex / sizeof k_complex[0]; i++) {
        s_complex_rs[k_complex[i].fn] = k_complex[i].rs;
    }
    for (uint32_t i = 0; i < WL_D3D8_FN_COUNT; i++) {
        D3gFn f = k_state_fns[i];
        if (f == NULL && s_complex_rs[i] != 0) {
            f = f_rs_complex;
        }
        g_d3g.needs_dev[i] = f != NULL;
        if (f == NULL) {
            f = wl_d3g_res_fns[i];
        }
        if (f == NULL && wl_d3g_dev_fns[i] != NULL) {
            f = wl_d3g_dev_fns[i];
            g_d3g.needs_dev[i] = !wl_d3g_dev_free_fn((WlD3d8Fn)i);
        }
        if (f == NULL && wl_d3g_sb_fns[i] != NULL) { // (state blocks, guest_sb.c)
            f = wl_d3g_sb_fns[i];
            g_d3g.needs_dev[i] = 1;
        }
        D3gDisp *d = &s_disp[i];
        d->fn = g_d3g.present[i] && !k_own_code[i] ? f : NULL; // (the others: call_slow's)
        d->conv = g_d3g.conv[i];
        d->pop = g_d3g.pop[i];
        d->ret_pop = (uint8_t)(4u + d->pop);
        d->flags = (uint8_t)((g_d3g.needs_dev[i] ? D3G_F_NEEDS_DEV : 0) | (wl_d3g_batch_keeps[i] ? D3G_F_KEEPS : 0) |
                             (d->conv == WL_D3D8_FASTCALL ? D3G_F_FAST : 0) |
                             (d->fn != NULL && d->pop <= 251u && !s_glue2_old ? D3G_F_LEAN : 0));
        d->quick_vrs = 0;
        s_quick[i] = d->fn != NULL && !s_glue3_old ? quick_of((WlD3d8Fn)i, d->fn, d->conv, &d->quick_vrs, 0) : NULL;
        s_quick_t[i] = s_quick[i] != NULL && !s_tev2_old ? quick_of((WlD3d8Fn)i, d->fn, d->conv, &d->quick_vrs, 1) : NULL;
        if (s_quick[i] != NULL && (d->flags & (D3G_F_LEAN | D3G_F_KEEPS)) == (D3G_F_LEAN | D3G_F_KEEPS)) {
            d->flags |= D3G_F_QUICK; // (glue3)
        }
    }
    // the arrays compared before every draw; trusted after the learning where the version's inlines call a function
    // for every state they set (glue3)
    g_d3g.sync_draws = 1;
    ways_build(); // (glue4)
    g_d3g.sync_learn = !s_glue3_old && g_d3g.present[WL_D3D8_FN_D3DDevice_SetRenderState_Deferred] &&
                               (g_d3g.present[WL_D3D8_FN_D3DDevice_SetTextureState_Deferred] ||
                                g_d3g.present[WL_D3D8_FN_D3DDevice_SetTextureStageState])
                           ? D3G_SYNC_LEARN
                           : 0u;
    g_d3g.on = 1;
    WL_LOG_I(D3G_TAG, "Direct3D 8 replaced (XDK %u's table for build %u): %u functions, %u render states, "
             "%u simple methods", xdk->build, binding->build, xdk->func_count, xdk->rs_count, g_d3g.simple_count);
    return 0;
}

int wl_d3d8_guest_prepare(const WlD3d8Binding *binding, void *arena, uint32_t arena_bytes) {
    if (binding == NULL) {
        return WL_ERR_ARG;
    }
    if (wl_d3d8_xdk_for_binding(binding) == NULL) {
        return WL_ERR_UNSUPPORTED;
    }
    g_d3g.arena = arena;
    g_d3g.arena_bytes = arena != NULL ? arena_bytes : 0u;
    return 0;
}

int wl_d3d8_guest_enable(const WlD3d8Binding *binding) {
    if (binding == NULL) {
        return WL_ERR_ARG;
    }
    const WlD3d8Xdk *xdk = wl_d3d8_xdk_for_binding(binding);
    if (xdk == NULL) {
        WL_LOG_W(D3G_TAG, "no table for D3D8 build %u: the title's own Direct3D runs", binding->build);
        return WL_ERR_UNSUPPORTED;
    }
    int r = wl_d3g_enable_xdk(binding, xdk, wl_d3d8_fn_names);
    if (r == 0) {
        (void)wl_d3g_dev_vblank_start();
    }
    return r;
}
