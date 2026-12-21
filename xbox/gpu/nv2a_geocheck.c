// SPDX-License-Identifier: MIT
// The geometry's checks (nv2a_geocheck.h): counted by kind, the first cases logged, a summary every 10 s.
#include "xbox/gpu/nv2a_geocheck.h"
#include "xbox/gpu/nv2a_flight.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/base.h"
#include "wl/base/endian.h"
#include "wl/platform/platform.h"
#include "xbox/gpu/nv2a_pipeline.h"
#include "xbox/gpu/nv2a_regs.h"
#include "xbox/gpu/nv2a_texture.h"
#include "xbox/gpu/vsh.h"

#define TAG "nv2a"

bool wl_nv2a_geo_on = true;
unsigned wl_nv2a_geo_every = WL_NV2A_GEO_EVERY;
void (*wl_nv2a_geocheck_made_hook)(uint32_t *words, unsigned count);

static struct {
    WlNv2aGeoCounts counts;
    uint32_t logged[WL_NV2A_GEO_KINDS];
    bool env_read;
    // the sampled sequences: draws whose vertices are run, draws whose indices are scanned, constant changes
    uint32_t draw_sample, index_sample, constant_sample;
    // the constants last checked: the program (and the pipeline's compile count) and generation, the registers
    // the program reads directly (-1: more than the list), and whether it reads by a0 (relative)
    const WlXboxVshProgram *program;
    uint32_t compiled, generation;
    bool constants_checked;
    int registers, relative;
    unsigned char read[WL_XBOX_VSH_CONSTANT_COUNT];
} g_geo;

static const char *const k_kind_names[WL_NV2A_GEO_KINDS] = {
    [WL_NV2A_GEO_PRIM_UNKNOWN] = "prim_unknown", [WL_NV2A_GEO_PRIM_NESTED] = "prim_nested",
    [WL_NV2A_GEO_PRIM_OUTSIDE] = "prim_outside", [WL_NV2A_GEO_PRIM_MIXED] = "prim_mixed",
    [WL_NV2A_GEO_PRIM_SHORT] = "prim_short",     [WL_NV2A_GEO_PRIM_PARTIAL] = "prim_partial",
    [WL_NV2A_GEO_INDEX_BOUNDS] = "index_bounds", [WL_NV2A_GEO_ARRAY_LIMIT] = "array_limit",
    [WL_NV2A_GEO_ARRAY_MISSING] = "array_missing", [WL_NV2A_GEO_CONSTANT] = "constant",
    [WL_NV2A_GEO_INPUT] = "input",               [WL_NV2A_GEO_OUTPUT] = "output",
    [WL_NV2A_GEO_FAR] = "far",                   [WL_NV2A_GEO_MADE] = "made",
    [WL_NV2A_GEO_MADE_POSITION] = "made_position", [WL_NV2A_GEO_VCACHE] = "vcache",
    [WL_NV2A_GEO_MADE_XF] = "made_xf",
};

const char *wl_nv2a_geocheck_kind_name(WlNv2aGeoKind kind) {
    return (unsigned)kind < WL_NV2A_GEO_KINDS ? k_kind_names[kind] : "?";
}

static void env_read(void) {
#if !defined(__wii__)
    if (!g_geo.env_read) {
        const char *every = getenv("WL_XB_GEOCHECK");

        g_geo.env_read = true;
        if (getenv("WL_XB_NOGEOCHECK") != NULL) {
            wl_nv2a_geo_on = false;
        }
        if (every != NULL && atoi(every) > 0) {
            wl_nv2a_geo_every = (unsigned)atoi(every);
        }
    }
#endif
}

void wl_nv2a_geocheck_reset(bool on, unsigned every) {
    memset(&g_geo, 0, sizeof g_geo);
    g_geo.env_read = true;
    wl_nv2a_geo_on = on;
    wl_nv2a_geo_every = every != 0 ? every : WL_NV2A_GEO_EVERY;
}

void wl_nv2a_geocheck_switches(const char *title_dir) {
    char path[WL_FS_PATH_MAX];

    env_read();
    snprintf(path, sizeof path, "%s/nogeocheck", title_dir);
    if (wl_platform_fs_exists(path)) {
        wl_nv2a_geo_on = false;
    }
    WL_LOG_I(TAG, "geometry: checks %s (one in %u draws, batches and lookups; the switch nogeocheck)",
             wl_nv2a_geo_on ? "on" : "off", wl_nv2a_geo_every);
}

bool wl_nv2a_geocheck_on(void) {
    env_read();
    return wl_nv2a_geo_on;
}

void wl_nv2a_geocheck_counts(WlNv2aGeoCounts *out) {
    *out = g_geo.counts;
}

void wl_nv2a_geocheck_fault(WlNv2aGeoKind kind, uint32_t draw, uint32_t vertex, const char *format, ...) {
    char text[200];
    va_list args;

    if ((unsigned)kind >= WL_NV2A_GEO_KINDS) {
        return;
    }
    g_geo.counts.faults[kind]++;
    g_geo.counts.window[kind]++;
    wl_fault_note(WL_FAULT_GEOMETRY, (unsigned)kind, draw, k_kind_names[kind]); // (the flight recorder's: nv2a_flight.h)
    if (g_geo.logged[kind] >= WL_NV2A_GEO_FIRST) {
        return;
    }
    g_geo.logged[kind]++;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    WL_LOG_W(TAG, "geometry: %s (case %u): draw %u vertex %u: %s", k_kind_names[kind], (unsigned)g_geo.logged[kind],
             (unsigned)draw, (unsigned)vertex, text);
}

int wl_nv2a_geocheck_text(char *text, unsigned long size, bool window) {
    const WlNv2aGeoCounts *c = &g_geo.counts;
    const uint32_t *f = window ? c->window : c->faults;
    int at, n;
    unsigned kind, any = 0;

    at = snprintf(text, size, "%u draws (%u sampled, %u vertices run, %u made compared (%u for GX's transform unit), "
                              "%u not comparable, %u made "
                              "positions, %u arrays compared, %u constant sets (by a0: %u in a bounded range, %u unbounded), "
                              "%u index scans; %u beyond the guard "
                              "band, %u behind the eye, %u draws across w 0); faults%s:",
                  (unsigned)c->draws, (unsigned)c->sampled_draws, (unsigned)c->vertices_run,
                  (unsigned)c->made_compared, (unsigned)c->made_xf_compared, (unsigned)c->made_skipped, (unsigned)c->made_positions,
                  (unsigned)c->vcache_compared, (unsigned)c->constant_checks, (unsigned)c->a0_bounded,
                  (unsigned)c->a0_unbounded, (unsigned)c->index_checks,
                  (unsigned)c->beyond_guard, (unsigned)c->behind, (unsigned)c->straddling,
                  window ? " (10 s)" : "");
    for (kind = 0; kind < WL_NV2A_GEO_KINDS; kind++) {
        if (f[kind] == 0) {
            continue;
        }
        any++;
        n = snprintf(text + (at > 0 && (unsigned long)at < size ? at : 0),
                     (at > 0 && (unsigned long)at < size) ? size - (unsigned long)at : 0, " %s %u", k_kind_names[kind],
                     (unsigned)f[kind]);
        at += n > 0 ? n : 0;
    }
    if (any == 0) {
        n = snprintf(text + (at > 0 && (unsigned long)at < size ? at : 0),
                     (at > 0 && (unsigned long)at < size) ? size - (unsigned long)at : 0, " none");
        at += n > 0 ? n : 0;
    }
    return at;
}

void wl_nv2a_geocheck_status(void) {
    char text[640];
    uint32_t total = 0;
    unsigned kind;

    if (!wl_nv2a_geo_on) {
        return;
    }
    for (kind = 0; kind < WL_NV2A_GEO_KINDS; kind++) {
        total += g_geo.counts.faults[kind];
    }
    wl_nv2a_geocheck_text(text, sizeof text, true);
    WL_LOG_I(TAG, "geometry: %s; %u since the start", text, (unsigned)total);
    memset(g_geo.counts.window, 0, sizeof g_geo.counts.window);
}

// ---- the second conversion ------------------------------------------------------------------------------
// (the NV2A's vertex formats as the XDK 3911 states them, D3D8Types.h D3DVSDT_* and "D3DVSD_REG": a D3DCOLOR's
// bytes B, G, R, A; normalized shorts by 1 / 32767, never below -1; packed bytes by 1 / 255; shorts as they are;
// floats, FLOAT2H (x, y, 0, w); 11:11:10 normals signed and normalized; what a format leaves out 0, w 1. Written
// apart from wl_nv2a_attrib_decode and the fetch's tables, the same operations so the same bits)

static float bits_float(uint32_t word) {
    float f;

    memcpy(&f, &word, sizeof f);
    return f;
}

static float signed_unit(int value, float most) {
    float f = (float)value * (1.0f / most);

    return f < -1.0f ? -1.0f : f;
}

static int field_signed(uint32_t word, unsigned shift, unsigned bits) {
    uint32_t value = (word >> shift) & ((1u << bits) - 1u), sign = 1u << (bits - 1u);

    return (int)((value ^ sign) - sign);
}

void wl_nv2a_geocheck_decode(uint8_t type, uint8_t size, const uint8_t *data, float out[4]) {
    unsigned i, n = size < 4 ? size : 4;

    out[0] = 0.0f;
    out[1] = 0.0f;
    out[2] = 0.0f;
    out[3] = 1.0f;
    if (type == WL_NV2A_VTX_UB_D3D && size == 4) {
        out[0] = (float)data[2] * (1.0f / 255.0f);
        out[1] = (float)data[1] * (1.0f / 255.0f);
        out[2] = (float)data[0] * (1.0f / 255.0f);
        out[3] = (float)data[3] * (1.0f / 255.0f);
    } else if (type == WL_NV2A_VTX_UB_D3D || type == WL_NV2A_VTX_UB_OGL) {
        for (i = 0; i < n; i++) {
            out[i] = (float)data[i] * (1.0f / 255.0f);
        }
    } else if (type == WL_NV2A_VTX_S1) {
        for (i = 0; i < n; i++) {
            out[i] = signed_unit((int16_t)wl_rd_le16(data + 2 * i), 32767.0f);
        }
    } else if (type == WL_NV2A_VTX_S32K) {
        for (i = 0; i < n; i++) {
            out[i] = (float)(int16_t)wl_rd_le16(data + 2 * i);
        }
    } else if (type == WL_NV2A_VTX_F && size == 7) {
        out[0] = bits_float(wl_rd_le32(data));
        out[1] = bits_float(wl_rd_le32(data + 4));
        out[3] = bits_float(wl_rd_le32(data + 8));
    } else if (type == WL_NV2A_VTX_F) {
        for (i = 0; i < n; i++) {
            out[i] = bits_float(wl_rd_le32(data + 4 * i));
        }
    } else if (type == WL_NV2A_VTX_CMP) {
        uint32_t word = wl_rd_le32(data);

        out[0] = signed_unit(field_signed(word, 0, 11), 1023.0f);
        out[1] = signed_unit(field_signed(word, 11, 11), 1023.0f);
        out[2] = signed_unit(field_signed(word, 22, 10), 511.0f);
    }
}

void wl_nv2a_geocheck_fetch(const WlNv2aDraw *draw, const WlNv2aKelvin *k, uint32_t vertex,
                            float inputs[WL_NV2A_ATTRIBS][4]) {
    unsigned a;

    if (draw->source == WL_NV2A_SOURCE_IMMEDIATE) {
        memcpy(inputs, draw->immediate[vertex], sizeof(float) * WL_NV2A_ATTRIBS * 4);
        return;
    }
    for (a = 0; a < WL_NV2A_ATTRIBS; a++) {
        const WlNv2aAttrib *attrib = &draw->attribs[a];
        const uint8_t *data;

        if (!(draw->streamed & (1u << a))) {
            memcpy(inputs[a], k->current[a], sizeof inputs[a]);
            continue;
        }
        if (draw->source == WL_NV2A_SOURCE_ARRAYS) {
            uint32_t index = draw->indices != NULL ? draw->indices[vertex] : draw->index_base + vertex;

            data = attrib->data + (size_t)(index - draw->index_base) * attrib->stride;
        } else {
            data = draw->inline_data + (size_t)vertex * draw->inline_stride + attrib->inline_offset;
        }
        wl_nv2a_geocheck_decode(attrib->type, attrib->size, data, inputs[a]);
    }
}

bool wl_nv2a_geocheck_words_near(uint32_t a, uint32_t b) {
    float fa, fb, d, m;
    unsigned i;
    bool bytes = true;

    if (a == b) {
        return true;
    }
    for (i = 0; i < 32; i += 8) {
        int da = (int)((a >> i) & 0xFFu) - (int)((b >> i) & 0xFFu);

        bytes = bytes && da >= -2 && da <= 2;
    }
    if (bytes) {
        return true;
    }
    fa = bits_float(a);
    fb = bits_float(b);
    if (!isfinite(fa) || !isfinite(fb)) {
        return false;
    }
    d = fabsf(fa - fb);
    m = fabsf(fa) > fabsf(fb) ? fabsf(fa) : fabsf(fb);
    return d <= 1.0e-3f * (m > 1.0f ? m : 1.0f);
}

bool wl_nv2a_geocheck_made_position(uint32_t draw, uint32_t vertex, const uint32_t words[3], bool perspective,
                                    bool model_space) {
    float x = bits_float(words[0]), y = bits_float(words[1]), z = bits_float(words[2]);

    g_geo.counts.made_positions++;
    if (!isfinite(x) || !isfinite(y) || !isfinite(z)) {
        wl_nv2a_geocheck_fault(WL_NV2A_GEO_MADE_POSITION, draw, vertex, "words %08x %08x %08x (%g %g %g) not finite",
                               (unsigned)words[0], (unsigned)words[1], (unsigned)words[2], (double)x, (double)y,
                               (double)z);
        return false;
    }
    if (model_space) {
        // (GX's transform unit's: the vertex's own position, beyond 2^64 alone called a fault)
        if (fabsf(x) > WL_NV2A_GEO_HUGE || fabsf(y) > WL_NV2A_GEO_HUGE || fabsf(z) > WL_NV2A_GEO_HUGE) {
            wl_nv2a_geocheck_fault(WL_NV2A_GEO_MADE_POSITION, draw, vertex, "model position %g %g %g huge", (double)x,
                                   (double)y, (double)z);
            return false;
        }
        return true;
    }
    if (perspective) {
        // (x w, y w, -w: GX clips it in its homogeneous space, behind the eye or near its plane, as the NV2A
        // does; a value beyond 2^64 alone is a fault)
        if (fabsf(x) > WL_NV2A_GEO_HUGE || fabsf(y) > WL_NV2A_GEO_HUGE || fabsf(z) > WL_NV2A_GEO_HUGE) {
            wl_nv2a_geocheck_fault(WL_NV2A_GEO_MADE_POSITION, draw, vertex, "perspective words %g %g %g huge",
                                   (double)x, (double)y, (double)z);
            return false;
        }
        return true;
    }
    if (fabsf(x) > WL_NV2A_GEO_FAR_PIXELS || fabsf(y) > WL_NV2A_GEO_FAR_PIXELS) {
        wl_nv2a_geocheck_fault(WL_NV2A_GEO_MADE_POSITION, draw, vertex, "screen position at pixel %g, %g (words %08x %08x %08x)", (double)x, (double)y, (unsigned)words[0],
                               (unsigned)words[1], (unsigned)words[2]);
        return false;
    }
    return true;
}

// ---- a draw's checks ----------------------------------------------------------------------------------------

static bool finite4(const float v[4]) {
    return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]) && isfinite(v[3]);
}

// (a word's exponent all ones: NaN or infinity; at or beyond 2^64: huge)
static const char *constant_fault(uint32_t word) {
    uint32_t exponent = (word >> 23) & 0xFFu;

    return exponent == 0xFFu ? ((word & 0x7FFFFFu) != 0 ? "NaN" : "infinite") : exponent >= 127u + 64u ? "huge" : NULL;
}

// an input's range over a draw's vertices (wl_xbox_vsh_a0_range's): a streamed array's by its format (a
// normalized one's 0 .. 1 or -1 .. 1, signed shorts' as they are, floats' none), a component the format has not
// its fixed 0 or 1, an attribute not streamed its current value
static void input_ranges(const WlNv2aKelvin *k, const WlNv2aDraw *draw, float low[WL_NV2A_ATTRIBS][4],
                         float high[WL_NV2A_ATTRIBS][4]) {
    unsigned a, c;

    for (a = 0; a < WL_NV2A_ATTRIBS; a++) {
        const WlNv2aAttrib *attrib = &draw->attribs[a];
        float lo = -INFINITY, hi = INFINITY;
        unsigned n = 4;

        if (!(draw->streamed & (1u << a))) {
            memcpy(low[a], k->current[a], sizeof low[a]);
            memcpy(high[a], k->current[a], sizeof high[a]);
            continue;
        }
        if (draw->source != WL_NV2A_SOURCE_IMMEDIATE) {
            n = attrib->size < 4 ? attrib->size : 4;
            if (attrib->type == WL_NV2A_VTX_UB_D3D || attrib->type == WL_NV2A_VTX_UB_OGL) {
                lo = 0.0f;
                hi = 1.0f;
            } else if (attrib->type == WL_NV2A_VTX_S1 || attrib->type == WL_NV2A_VTX_CMP) {
                lo = -1.0f;
                hi = 1.0f;
                n = attrib->type == WL_NV2A_VTX_CMP ? 3 : n;
            } else if (attrib->type == WL_NV2A_VTX_S32K) {
                lo = -32768.0f;
                hi = 32767.0f;
            } else if (attrib->type == WL_NV2A_VTX_F && attrib->size == 7) {
                n = 4; // (x, y and w floats, z 0: no bound on any but z, kept so)
            }
        }
        for (c = 0; c < 4; c++) {
            if (c < n) {
                low[a][c] = lo;
                high[a][c] = hi;
            } else {
                low[a][c] = high[a][c] = c == 3 ? 1.0f : 0.0f;
            }
        }
    }
}

static bool constant_word_check(const WlNv2aKelvin *k, const WlNv2aDraw *draw, const WlXboxVshProgram *program,
                                unsigned r, bool huge, const char *why) {
    unsigned c;

    for (c = 0; c < 4; c++) {
        uint32_t word;
        const char *what;

        memcpy(&word, &k->constants[r][c], sizeof word);
        what = constant_fault(word);
        if (what != NULL && (huge || what[0] != 'h')) {
            wl_nv2a_geocheck_fault(WL_NV2A_GEO_CONSTANT, draw->serial, 0, "program %08lx c[%d].%c %08x %s (%s)",
                                   program->hash, (int)r - 96, "xyzw"[c], (unsigned)word, what, why);
            return true;
        }
    }
    return false;
}

static void constants_check(WlNv2aPipeline *p, const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    const WlXboxVshProgram *program = p != NULL ? p->program : NULL;
    unsigned i;

    if (g_geo.constants_checked && program == g_geo.program && (p == NULL || p->compiled == g_geo.compiled) &&
        k->constants_generation == g_geo.generation) {
        return;
    }
    if (!wl_nv2a_geocheck_sample(&g_geo.constant_sample)) {
        return;
    }
    if (!g_geo.constants_checked || program != g_geo.program || (p != NULL && p->compiled != g_geo.compiled)) {
        g_geo.relative = 0;
        g_geo.registers = program != NULL
                              ? wl_xbox_vsh_live_constants_direct(program, WL_XBOX_VSH_LIVE_ALL, g_geo.read,
                                                                  WL_XBOX_VSH_CONSTANT_COUNT, &g_geo.relative)
                              : 0;
    }
    g_geo.constants_checked = true;
    g_geo.program = program;
    g_geo.compiled = p != NULL ? p->compiled : 0;
    g_geo.generation = k->constants_generation;
    g_geo.counts.constant_checks++;
    if (program == NULL) {
        // (the fixed function: the composite matrix, which holds the viewport)
        for (i = 0; i < 16; i++) {
            uint32_t word = wl_nv2a_k(k, WL_NV2A_K_SET_COMPOSITE_MATRIX + 4 * i);
            const char *what = constant_fault(word);

            if (what != NULL) {
                wl_nv2a_geocheck_fault(WL_NV2A_GEO_CONSTANT, draw->serial, 0, "composite matrix [%u] %08x %s", i,
                                       (unsigned)word, what);
                return;
            }
        }
        return;
    }
    // (the constants the live outputs read directly: NaN, infinity or huge)
    for (i = 0; i < (g_geo.registers >= 0 ? (unsigned)g_geo.registers : 0u); i++) {
        if (constant_word_check(k, draw, program, g_geo.read[i], true, "read")) {
            return;
        }
    }
    if (!g_geo.relative && g_geo.registers >= 0) {
        return;
    }
    // (read by a0: the rows its range reaches, from the draw's input formats and the constants
    // (wl_xbox_vsh_a0_range; out of the 192 a read is 0, vsh.h's range rule), NaN and infinity alone since a
    // skinned program's unused bones hold anything; every row when the range has no bound)
    {
        float low[WL_NV2A_ATTRIBS][4], high[WL_NV2A_ATTRIBS][4];
        unsigned char reach[WL_XBOX_VSH_CONSTANT_COUNT];
        unsigned long n;
        int least = 0, most = 0, bounded;
        char why[64];

        input_ranges(k, draw, low, high);
        bounded = wl_xbox_vsh_a0_range(program, (const float (*)[4])k->constants, (const float (*)[4])low,
                                       (const float (*)[4])high, &least, &most) != 0 &&
                  g_geo.registers >= 0;
        memset(reach, bounded ? 0 : 1, sizeof reach);
        if (bounded) {
            g_geo.counts.a0_bounded++;
            for (n = 0; n < program->count; n++) {
                const WlXboxVshInstruction *in = &program->instructions[n];
                long r, first, last;

                if (!in->relative) {
                    continue;
                }
                first = (long)in->constant + least;
                last = (long)in->constant + most;
                first = first < 0 ? 0 : first;
                last = last >= WL_XBOX_VSH_CONSTANT_COUNT ? WL_XBOX_VSH_CONSTANT_COUNT - 1 : last;
                for (r = first; r <= last; r++) {
                    reach[r] = 1;
                }
            }
            snprintf(why, sizeof why, "reachable by a0 %d .. %d", least, most);
        } else {
            g_geo.counts.a0_unbounded++;
            snprintf(why, sizeof why, "a program reading by a0, its range unknown");
        }
        for (i = 0; i < WL_XBOX_VSH_CONSTANT_COUNT; i++) {
            if (reach[i] && constant_word_check(k, draw, program, i, false, why)) {
                return;
            }
        }
    }
}

// each streamed array's elements least .. greatest within its vertex DMA's limit; an enabled array the layout
// found outside guest RAM
static void arrays_check(const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    unsigned a;

    for (a = 0; a < WL_NV2A_ATTRIBS; a++) {
        uint32_t format = wl_nv2a_k(k, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_FORMAT + 4 * a);
        uint32_t offset = wl_nv2a_k(k, WL_NV2A_K_SET_VERTEX_DATA_ARRAY_OFFSET + 4 * a);
        uint8_t type = (uint8_t)(format & 0xFu), size = (uint8_t)((format >> 4) & 0xFu);
        uint32_t bytes = wl_nv2a_attrib_bytes(type, size), stride = format >> 8;
        const WlNv2aDma *dma = (offset & 0x80000000u) ? &k->dma_vertex_b : &k->dma_vertex_a;
        uint64_t end;

        if (bytes == 0) {
            continue;
        }
        if (!(draw->streamed & (1u << a))) {
            wl_nv2a_geocheck_fault(WL_NV2A_GEO_ARRAY_MISSING, draw->serial, 0,
                                   "array %u at %08x + %08x (indices %u .. %u, stride %u) not in guest RAM", a,
                                   (unsigned)dma->base, (unsigned)(offset & 0x0FFFFFFFu), (unsigned)draw->index_base,
                                   (unsigned)draw->index_last, (unsigned)stride);
            continue;
        }
        end = (uint64_t)(offset & 0x0FFFFFFFu) + (uint64_t)draw->index_last * stride + bytes - 1u;
        if (dma->valid && end > dma->limit) {
            wl_nv2a_geocheck_fault(WL_NV2A_GEO_ARRAY_LIMIT, draw->serial, 0,
                                   "array %u's index %u ends at +%08llx, its DMA's limit %08x", a,
                                   (unsigned)draw->index_last, (unsigned long long)end, (unsigned)dma->limit);
        }
    }
}

static void indices_check(const WlNv2aDraw *draw) {
    uint32_t i;

    g_geo.counts.index_checks++;
    for (i = 0; i < draw->count; i++) {
        uint32_t index = draw->indices[i];

        if (index < draw->index_base || index > draw->index_last) {
            wl_nv2a_geocheck_fault(WL_NV2A_GEO_INDEX_BOUNDS, draw->serial, i, "index %u outside the draw's %u .. %u",
                                   (unsigned)index, (unsigned)draw->index_base, (unsigned)draw->index_last);
            return;
        }
    }
}

// the outputs a draw rasterizes: the position, the colours, the coordinates of the stages whose texture
// program reads them (not PROGRAM_NONE), the fog when on
static const char *output_fault(const WlNv2aKelvin *k, const WlXboxVshOutput *o, const float **value) {
    static const float none[4];
    unsigned stage;

    *value = none;
    if (!finite4(o->position) || (o->clip_captured && !finite4(o->clip))) {
        *value = finite4(o->position) ? o->clip : o->position;
        return finite4(o->position) ? "clip position" : "position";
    }
    if (!finite4(o->d0) || !finite4(o->d1)) {
        *value = finite4(o->d0) ? o->d1 : o->d0;
        return finite4(o->d0) ? "d1" : "d0";
    }
    for (stage = 0; stage < WL_NV2A_TEXTURES; stage++) {
        if (wl_nv2a_stage_program(k, stage) != 0 && !finite4(o->t[stage])) {
            *value = o->t[stage];
            return stage == 0 ? "t0" : stage == 1 ? "t1" : stage == 2 ? "t2" : "t3";
        }
    }
    if (wl_nv2a_k(k, WL_NV2A_K_SET_FOG_ENABLE) != 0 && !isfinite(o->fog)) {
        *value = &o->fog;
        return "fog";
    }
    return NULL;
}

static void vertices_check(WlNv2aPipeline *p, const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    float inputs[WL_NV2A_ATTRIBS][4];
    WlXboxVshOutput out;
    const float *scale = k->constants[WL_NV2A_CONSTANT_VIEWPORT_SCALE];
    const float *offset = k->constants[WL_NV2A_CONSTANT_VIEWPORT_OFFSET];
    uint32_t picks[WL_NV2A_GEO_VERTICES];
    unsigned n, a, front = 0, behind = 0;

    picks[0] = 0;
    picks[1] = draw->count - 1u;
    picks[2] = (uint32_t)(((uint64_t)draw->serial * 2654435761u) % draw->count);
    for (n = 0; n < WL_NV2A_GEO_VERTICES; n++) {
        uint32_t v = picks[n];
        const char *what;
        const float *value;
        float x, y, w = 1.0f;

        if (n != 0 && picks[n] == picks[n - 1u]) {
            continue;
        }
        wl_nv2a_geocheck_fetch(draw, k, v, inputs);
        for (a = 0; a < WL_NV2A_ATTRIBS; a++) {
            if ((draw->streamed & (1u << a)) && !finite4(inputs[a])) {
                wl_nv2a_geocheck_fault(WL_NV2A_GEO_INPUT, draw->serial, v, "v%u %g %g %g %g", a, (double)inputs[a][0],
                                       (double)inputs[a][1], (double)inputs[a][2], (double)inputs[a][3]);
                break;
            }
        }
        memset(&out, 0, sizeof out);
        wl_nv2a_pipeline_vertex(p, k, (const float (*)[4])inputs, WL_XBOX_VSH_LIVE_ALL, &out);
        g_geo.counts.vertices_run++;
        what = output_fault(k, &out, &value);
        if (what != NULL) {
            wl_nv2a_geocheck_fault(WL_NV2A_GEO_OUTPUT, draw->serial, v,
                                   "program %08lx's %s not finite: %g %g %g %g (stage programs %05x; position %g %g %g "
                                   "%g)",
                                   p->program != NULL ? p->program->hash : 0ul, what, (double)value[0],
                                   (double)value[1], (double)value[2], (double)value[3],
                                   (unsigned)wl_nv2a_k(k, WL_NV2A_K_SET_SHADER_STAGE_PROGRAM), (double)out.position[0],
                                   (double)out.position[1], (double)out.position[2], (double)out.position[3]);
            continue;
        }
        // (the position as half viewports from the middle: clip space divided by w, or the screen's back
        // through the viewport. A clip-space position is sent to GX homogeneous, which clips it as the NV2A
        // does: far from the middle it is noted alone; a screen-space one far away is drawn there, a shard)
        if (out.clip_captured) {
            w = out.clip[3];
            if (!(w > 0.0f)) {
                behind++;
                g_geo.counts.behind++;
                continue;
            }
            front++;
            x = out.clip[0] / w;
            y = out.clip[1] / w;
            wl_nv2a_flight_vertex(draw->serial, offset[0] + x * scale[0], offset[1] + y * scale[1]); // (its box)
            if (fabsf(x) > 2.0f || fabsf(y) > 2.0f) {
                g_geo.counts.beyond_guard++;
            }
            continue;
        } else if (scale[0] != 0.0f && scale[1] != 0.0f) {
            x = (out.position[0] - offset[0]) / scale[0];
            y = (out.position[1] - offset[1]) / scale[1];
            wl_nv2a_flight_vertex(draw->serial, out.position[0], out.position[1]); // (its box: nv2a_flight.h)
        } else {
            continue;
        }
        front++;
        if (fabsf(x) > WL_NV2A_GEO_FAR_NDC || fabsf(y) > WL_NV2A_GEO_FAR_NDC) {
            wl_nv2a_geocheck_fault(WL_NV2A_GEO_FAR, draw->serial, v,
                                   "program %08lx: at %g, %g half viewports (w %g, screen %g %g), primitive %u of %u "
                                   "vertices",
                                   p->program != NULL ? p->program->hash : 0ul, (double)x, (double)y, (double)w,
                                   (double)out.position[0], (double)out.position[1], (unsigned)draw->primitive,
                                   (unsigned)draw->count);
        } else if (fabsf(x) > 2.0f || fabsf(y) > 2.0f) {
            g_geo.counts.beyond_guard++;
        }
    }
    if (front != 0 && behind != 0) {
        g_geo.counts.straddling++;
    }
}

void wl_nv2a_geocheck_draw(WlNv2aPipeline *p, const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    env_read();
    if (!wl_nv2a_geo_on) {
        return;
    }
    g_geo.counts.draws++;
    if (draw->source == WL_NV2A_SOURCE_ARRAYS) {
        arrays_check(k, draw);
        if (draw->indices != NULL && wl_nv2a_geocheck_sample(&g_geo.index_sample)) {
            indices_check(draw);
        }
    }
    constants_check(p, k, draw);
    if (p != NULL && draw->count != 0 && wl_nv2a_geocheck_sample(&g_geo.draw_sample)) {
        g_geo.counts.sampled_draws++;
        vertices_check(p, k, draw);
    }
}

void wl_nv2a_geocheck_compared(unsigned made, unsigned skipped, unsigned arrays) {
    g_geo.counts.made_compared += made;
    g_geo.counts.made_skipped += skipped;
    g_geo.counts.vcache_compared += arrays;
}

void wl_nv2a_geocheck_compared_xf(unsigned made) {
    g_geo.counts.made_xf_compared += made;
}
