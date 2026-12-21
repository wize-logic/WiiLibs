// SPDX-License-Identifier: MIT
// The GPU path's arithmetic sampled for the host to make again (nv2a_fptrace.h).
#include "xbox/gpu/nv2a_fptrace.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/endian.h"
#include "wl/platform/log_writer.h"
#include "wl/platform/platform.h"
#include "xbox/gpu/nv2a_color.h"
#include "xbox/gpu/nv2a_kelvin.h"

#define TAG "fptrace"

bool wl_nv2a_fptrace_on;

enum {
    HEADER_BYTES = 24,
    RECORD_HEAD = 8,
    OUTPUT_WORDS = 43, // (WlXboxVshOutput: position, clip, clip_captured, d0, d1, b0, b1, t[4], fog, point_size)
    KEY_BYTES = 28,
    PROGRAMS_SEEN = 1024,
    SCRATCH = 8192,
    BUILD_PS = 1,
    BUILD_WII = 2,
};

#if defined(__wii__) && !defined(WL_XBOX_VSH_NO_PS)
#define BUILD_FLAGS (BUILD_PS | BUILD_WII)
#elif defined(__wii__)
#define BUILD_FLAGS BUILD_WII
#else
#define BUILD_FLAGS 0
#endif

// a kind's calls seen, and its records in this frame
typedef struct {
    unsigned long seen;
    unsigned frame;
} Kind;

static struct {
    bool tracing, full;
    unsigned every;
    unsigned long budget;
    char dir[WL_FS_PATH_MAX - 32];
    int number; // (the run's NN; -1: not chosen yet)
    unsigned part;
    WlLogStream *stream;
    FILE *plain; // (the host, a folder of its own file system: no "sd:/" device)
    unsigned long part_bytes;
    // the calls of each kind seen (V by its entry), for one in `every`
    Kind seen_vsh[WL_NV2A_FPTRACE_VSH_ENTRIES], seen_fused, seen_color[2], seen_position;
    unsigned per_frame; // (the records a kind may make in a frame)
    WlNv2aFptraceCounts counts;
    // the constants as the last K record left them (valid: one written in this part)
    bool constants_valid;
    float constants[WL_XBOX_VSH_CONSTANT_COUNT][4];
    // the programs written (their hash and count, 0: free)
    uint32_t programs[PROGRAMS_SEEN];
    // a fused call's state before it (fused_begin)
    bool fused_kept;
    float fused_inputs[2][16][4];
    // the frame hook
    void (*frame_fn)(void *user);
    void *frame_user;
    unsigned frame_every, frame_count;
    uint8_t scratch[SCRATCH];
} g = {.number = -1};

static void hooks_update(void) {
    wl_nv2a_fptrace_on = g.tracing || g.frame_fn != NULL;
}

// ---- writing ------------------------------------------------------------------------------------------------------

typedef struct {
    uint8_t *p, *end;
    bool over;
} Put;

static void put32(Put *b, uint32_t v) {
    if (b->p + 4 > b->end) {
        b->over = true;
        return;
    }
    wl_wr_le32(b->p, v);
    b->p += 4;
}

static uint32_t float_bits(float f) {
    uint32_t u;

    memcpy(&u, &f, sizeof u);
    return u;
}

static float bits_float(uint32_t u) {
    float f;

    memcpy(&f, &u, sizeof f);
    return f;
}

static void put_float(Put *b, float f) {
    put32(b, float_bits(f));
}

static void put_floats(Put *b, const float *f, unsigned n) {
    for (unsigned i = 0; i < n; i++) {
        put_float(b, f[i]);
    }
}

static void put_bytes(Put *b, const void *data, unsigned n) {
    unsigned padded = (n + 3u) & ~3u;

    if (b->p + padded > b->end) {
        b->over = true;
        return;
    }
    memcpy(b->p, data, n);
    memset(b->p + n, 0, padded - n);
    b->p += padded;
}

static Put record_begin(void) {
    Put b = {g.scratch + RECORD_HEAD, g.scratch + SCRATCH, false};
    return b;
}

static bool part_is_open(void) {
    return g.stream != NULL || g.plain != NULL;
}

static void part_close(void) {
    if (g.stream != NULL) {
        wl_platform_log_stream_close(g.stream);
        g.stream = NULL;
        g.part++;
    }
    if (g.plain != NULL) {
        fclose(g.plain);
        g.plain = NULL;
        g.part++;
    }
}

// a folder the platform's file system names ("sd:/", "usb:/"), else the host's own
static bool device_dir(void) {
    return strncmp(g.dir, "sd:/", 4) == 0 || strncmp(g.dir, "usb:/", 5) == 0;
}

static bool path_exists(const char *path) {
    FILE *f;

    if (device_dir()) {
        return wl_platform_fs_exists(path);
    }
    f = fopen(path, "rb");
    if (f != NULL) {
        fclose(f);
    }
    return f != NULL;
}

static WlResult part_write(const void *data, uint32_t bytes) {
    if (g.plain != NULL) {
        return fwrite(data, 1, bytes, g.plain) == bytes ? WL_OK : WL_ERR_IO;
    }
    return wl_platform_log_stream_write(g.stream, data, bytes);
}

static bool part_open(void) {
    char path[WL_FS_PATH_MAX + 32];
    uint8_t head[HEADER_BYTES];

    if (part_is_open()) {
        return true;
    }
    if (g.number < 0) {
        g.number = 99;
        for (int n = 0; n < 100; n++) {
            snprintf(path, sizeof path, "%s/fptrace-%02d-000.bin", g.dir, n);
            if (!path_exists(path)) {
                g.number = n;
                break;
            }
        }
    }
    snprintf(path, sizeof path, "%s/fptrace-%02d-%03u.bin", g.dir, g.number, g.part);
    if (device_dir()) {
        g.stream = wl_platform_log_stream_open(path);
    } else {
        g.plain = fopen(path, "wb");
    }
    if (!part_is_open()) {
        WL_LOG_E(TAG, "cannot write %s: the trace stops", path);
        g.full = true;
        return false;
    }
    memcpy(head, "WLFPTR01", 8);
    wl_wr_le32(head + 8, g.part);
    wl_wr_le32(head + 12, g.every);
    wl_wr_le32(head + 16, BUILD_FLAGS);
    wl_wr_le32(head + 20, 0);
    (void)part_write(head, sizeof head);
    g.part_bytes = sizeof head;
    g.counts.bytes += sizeof head;
    g.counts.parts++;
    // (each part's first constants whole; the programs are written once a run, the parts read as one stream)
    g.constants_valid = false;
    if (g.part == 0) {
        WL_LOG_I(TAG, "writing %s (one call in %u of each kind, at most %u of each a frame, %lu MB in all)", path,
                 g.every, g.per_frame, g.budget >> 20);
    }
    return true;
}

// the record in scratch (b from record_begin) written: false when the budget is spent or the card refuses
static bool record_end(Put *b, int kind, unsigned entry, int count) {
    uint32_t bytes = (uint32_t)(b->p - g.scratch);

    if (b->over || g.full || !part_open()) {
        g.counts.dropped++;
        return false;
    }
    if (g.counts.bytes + bytes > g.budget) {
        g.full = true;
        part_close();
        WL_LOG_I(TAG, "the trace's %lu MB written: it stops (%lu records)", g.budget >> 20,
                 g.counts.records[WL_NV2A_FPTRACE_COUNT_VSH] + g.counts.records[WL_NV2A_FPTRACE_COUNT_FUSED] +
                     g.counts.records[WL_NV2A_FPTRACE_COUNT_COLOR] + g.counts.records[WL_NV2A_FPTRACE_COUNT_POSITION]);
        return false;
    }
    g.scratch[0] = (uint8_t)kind;
    g.scratch[1] = (uint8_t)entry;
    g.scratch[2] = g.scratch[3] = 0;
    wl_wr_le32(g.scratch + 4, bytes - RECORD_HEAD);
    if (part_write(g.scratch, bytes) != WL_OK) {
        WL_LOG_E(TAG, "a part's write failed: the trace stops");
        g.full = true;
        part_close();
        return false;
    }
    g.counts.bytes += bytes;
    g.counts.records[count]++;
    g.part_bytes += bytes;
    if (g.part_bytes >= WL_NV2A_FPTRACE_PART) {
        part_close();
    }
    return true;
}

// one call in every: this one (counted)
static bool sampled(Kind *kind, int count) {
    g.counts.calls[count]++;
    if (!g.tracing || g.full || kind->seen++ % g.every != 0 || kind->frame >= g.per_frame) {
        return false;
    }
    kind->frame++;
    return true;
}

static void kinds_frame(void) {
    for (unsigned i = 0; i < WL_NV2A_FPTRACE_VSH_ENTRIES; i++) {
        g.seen_vsh[i].frame = 0;
    }
    g.seen_fused.frame = g.seen_position.frame = g.seen_color[0].frame = g.seen_color[1].frame = 0;
}

// a K record with the rows that changed since the last one (all of them at a part's start)
static void constants_note(const float (*constants)[4]) {
    uint32_t mask[WL_XBOX_VSH_CONSTANT_COUNT / 32] = {0};
    unsigned changed = 0, r;
    Put b;

    // (the part opened first: a new part's first constants are whole)
    if (!part_open()) {
        return;
    }
    for (r = 0; r < WL_XBOX_VSH_CONSTANT_COUNT; r++) {
        if (!g.constants_valid || memcmp(g.constants[r], constants[r], sizeof g.constants[r]) != 0) {
            mask[r / 32] |= 1u << (r % 32);
            changed++;
        }
    }
    if (changed == 0) {
        return;
    }
    b = record_begin();
    for (r = 0; r < WL_XBOX_VSH_CONSTANT_COUNT / 32; r++) {
        put32(&b, mask[r]);
    }
    for (r = 0; r < WL_XBOX_VSH_CONSTANT_COUNT; r++) {
        if (mask[r / 32] & (1u << (r % 32))) {
            put_floats(&b, constants[r], 4);
        }
    }
    if (record_end(&b, WL_NV2A_FPTRACE_CONSTANTS, 0, WL_NV2A_FPTRACE_COUNT_CONSTANTS)) {
        memcpy(g.constants, constants, sizeof g.constants);
        g.constants_valid = part_is_open();
    }
}

static void put_output(Put *b, const WlXboxVshOutput *o) {
    put_floats(b, o->position, 4);
    put_floats(b, o->clip, 4);
    put32(b, (uint32_t)o->clip_captured);
    put_floats(b, o->d0, 4);
    put_floats(b, o->d1, 4);
    put_floats(b, o->b0, 4);
    put_floats(b, o->b1, 4);
    put_floats(b, &o->t[0][0], 16);
    put_float(b, o->fog);
    put_float(b, o->point_size);
}

static void put_inputs(Put *b, const float (*inputs)[4], unsigned long reads) {
    for (unsigned r = 0; r < WL_XBOX_VSH_INPUT_COUNT; r++) {
        if (reads & (1ul << r)) {
            put_floats(b, inputs[r], 4);
        }
    }
}

// the vertices of count kept: the first, a middle and the last
static unsigned kept_vertices(unsigned count, unsigned *at) {
    unsigned n = 0;

    if (count == 0) {
        return 0;
    }
    at[n++] = 0;
    if (count > 2u) {
        at[n++] = count / 2u;
    }
    if (count > 1u) {
        at[n++] = count - 1u;
    }
    return n;
}

void wl_nv2a_fptrace_program(const uint32_t *words, unsigned long count, unsigned long hash) {
    uint32_t key = (uint32_t)(hash ^ (count << 24)) | 1u;
    unsigned slot = (unsigned)(key % PROGRAMS_SEEN), tries;
    Put b;

    if (!g.tracing || g.full) {
        return;
    }
    for (tries = 0; tries < PROGRAMS_SEEN; tries++, slot = (slot + 1u) % PROGRAMS_SEEN) {
        if (g.programs[slot] == key) {
            return;
        }
        if (g.programs[slot] == 0) {
            break;
        }
    }
    b = record_begin();
    put32(&b, (uint32_t)hash);
    put32(&b, (uint32_t)count);
    for (unsigned long i = 0; i < count * 4u; i++) {
        put32(&b, words[i]);
    }
    if (record_end(&b, WL_NV2A_FPTRACE_PROGRAM, 0, WL_NV2A_FPTRACE_COUNT_PROGRAM) && tries < PROGRAMS_SEEN) {
        g.programs[slot] = key;
    }
}

void wl_nv2a_fptrace_vsh(WlNv2aFptraceVshEntry entry, const WlXboxVshProgram *program, const float (*constants)[4],
                         const float (*inputs)[WL_XBOX_VSH_INPUT_COUNT][4], unsigned count, float point_size,
                         const WlXboxVshOutput *outputs, unsigned live) {
    unsigned at[WL_NV2A_FPTRACE_VERTICES], n, i;
    unsigned long reads;
    Put b;

    if ((unsigned)entry >= WL_NV2A_FPTRACE_VSH_ENTRIES || count == 0 ||
        !sampled(&g.seen_vsh[entry], WL_NV2A_FPTRACE_COUNT_VSH)) {
        return;
    }
    constants_note(constants);
    reads = wl_xbox_vsh_inputs_read(program, live);
    n = kept_vertices(count, at);
    b = record_begin();
    put32(&b, (uint32_t)program->hash);
    put32(&b, (uint32_t)program->count);
    put32(&b, live);
    put_float(&b, point_size);
    put32(&b, n);
    put32(&b, (uint32_t)reads);
    for (i = 0; i < n; i++) {
        put32(&b, at[i]);
        put_inputs(&b, inputs[at[i]], reads);
        put_output(&b, &outputs[at[i]]);
    }
    (void)record_end(&b, WL_NV2A_FPTRACE_VSH, entry, WL_NV2A_FPTRACE_COUNT_VSH);
}

void wl_nv2a_fptrace_vsh_positions(const WlXboxVshProgram *program, const float (*constants)[4],
                                   const float (*inputs)[4], const float (*points)[4], const float (*clips)[4],
                                   const float (*positions)[4]) {
    unsigned long reads = wl_xbox_vsh_inputs_read(program, WL_XBOX_VSH_LIVE_POSITION) | 1ul;
    float each[WL_XBOX_VSH_INPUT_COUNT][4];
    WlXboxVshOutput made;
    Put b;

    if (!sampled(&g.seen_vsh[WL_NV2A_FPTRACE_VSH_POSITIONS], WL_NV2A_FPTRACE_COUNT_VSH)) {
        return;
    }
    constants_note(constants);
    b = record_begin();
    put32(&b, (uint32_t)program->hash);
    put32(&b, (uint32_t)program->count);
    put32(&b, WL_XBOX_VSH_LIVE_POSITION);
    put_float(&b, 1.0f);
    put32(&b, 4);
    put32(&b, (uint32_t)reads);
    memcpy(each, inputs, sizeof each);
    for (unsigned n = 0; n < 4u; n++) {
        memset(&made, 0, sizeof made);
        memcpy(each[0], points[n], sizeof each[0]);
        memcpy(made.position, positions[n], sizeof made.position);
        memcpy(made.clip, clips[n], sizeof made.clip);
        made.clip_captured = program->captures_clip;
        put32(&b, n);
        put_inputs(&b, (const float (*)[4])each, reads);
        put_output(&b, &made);
    }
    (void)record_end(&b, WL_NV2A_FPTRACE_VSH, WL_NV2A_FPTRACE_VSH_POSITIONS, WL_NV2A_FPTRACE_COUNT_VSH);
}

// the bytes the fetch reads of an element in a fused form's format (0: none)
static unsigned format_bytes(unsigned format) {
    if (format >= WL_XBOX_VSH_FUSED_F1 && format <= WL_XBOX_VSH_FUSED_F4) {
        return 4u * (format - WL_XBOX_VSH_FUSED_F1 + 1u);
    }
    if (format == WL_XBOX_VSH_FUSED_D3DCOLOR || format == WL_XBOX_VSH_FUSED_CMP) {
        return 4u;
    }
    if (format >= WL_XBOX_VSH_FUSED_S1 && format < WL_XBOX_VSH_FUSED_UB) {
        return 2u * (format - WL_XBOX_VSH_FUSED_S1 + 1u);
    }
    if (format >= WL_XBOX_VSH_FUSED_UB && format < WL_XBOX_VSH_FUSED_S32K) {
        return format - WL_XBOX_VSH_FUSED_UB + 1u;
    }
    if (format >= WL_XBOX_VSH_FUSED_S32K && format < WL_XBOX_VSH_FUSED_FORMATS) {
        return 2u * (format - WL_XBOX_VSH_FUSED_S32K + 1u);
    }
    return 0;
}

static void put_key(Put *b, const WlXboxVshFusedKey *k) {
    uint8_t bytes[KEY_BYTES] = {0};

    wl_wr_le16(bytes, k->live);
    memcpy(bytes + 2, k->format, 16);
    bytes[18] = k->perspective;
    bytes[19] = k->colors;
    bytes[20] = k->channels;
    bytes[21] = k->stage_count;
    memcpy(bytes + 22, k->stages, 4);
    bytes[26] = k->lit;
    bytes[27] = k->interleaved;
    put_bytes(b, bytes, KEY_BYTES);
}

bool wl_nv2a_fptrace_fused_begin(const WlXboxVshFused *fused) {
    g.fused_kept = false;
    if (!sampled(&g.seen_fused, WL_NV2A_FPTRACE_COUNT_FUSED)) {
        return false;
    }
    memcpy(g.fused_inputs, fused->inputs, sizeof g.fused_inputs);
    g.fused_kept = true;
    return true;
}

void wl_nv2a_fptrace_fused_end(const WlXboxVshProgram *program, const WlXboxVshFusedForm *form,
                               const float (*constants)[4], const WlXboxVshFused *fused, unsigned count,
                               unsigned live, unsigned words_per_vertex) {
    unsigned at[WL_NV2A_FPTRACE_VERTICES], n, i, r;
    uint32_t gqr6 = 0, gqr7 = 0;
    Put b;

    if (!g.fused_kept || program == NULL || form == NULL) {
        return;
    }
    g.fused_kept = false;
#if defined(__wii__)
    __asm__ volatile("mfspr %0, 918\n\tmfspr %1, 919" : "=r"(gqr6), "=r"(gqr7));
#endif
    words_per_vertex = words_per_vertex < WL_NV2A_FPTRACE_WORDS ? words_per_vertex : WL_NV2A_FPTRACE_WORDS;
    constants_note(constants);
    n = kept_vertices(count, at);
    b = record_begin();
    put32(&b, (uint32_t)program->hash);
    put32(&b, (uint32_t)program->count);
    put_key(&b, &form->key);
    put32(&b, live);
    put32(&b, words_per_vertex);
    put32(&b, fused->world_slot);
    put32(&b, gqr6);
    put32(&b, gqr7);
    put_floats(&b, fused->pack, WL_XBOX_VSH_FUSED_PACK);
    for (r = 0; r < WL_XBOX_VSH_FUSED_SPHERE; r++) {
        uint64_t bits;

        memcpy(&bits, &fused->sphere[r], sizeof bits);
        put32(&b, (uint32_t)bits);
        put32(&b, (uint32_t)(bits >> 32));
    }
    put_floats(&b, &g.fused_inputs[0][0][0], 2u * 16u * 4u);
    put32(&b, n);
    for (i = 0; i < n; i++) {
        uint32_t element = fused->elements[at[i]];

        put32(&b, element);
        for (r = 0; r < 16u; r++) {
            unsigned size = format_bytes(form->key.format[r]);

            if (size != 0) {
                if (fused->data[r] != NULL) {
                    put_bytes(&b, fused->data[r] + (size_t)element * fused->stride[r], size);
                } else {
                    uint8_t zero[16] = {0};

                    put_bytes(&b, zero, size);
                }
            }
        }
        for (r = 0; r < words_per_vertex; r++) {
            put32(&b, fused->words[at[i]][r]);
        }
    }
    (void)record_end(&b, WL_NV2A_FPTRACE_FUSED, 0, WL_NV2A_FPTRACE_COUNT_FUSED);
}

void wl_nv2a_fptrace_colors(int entry, const void *src, size_t stride, uint32_t *const *words, unsigned at,
                            unsigned count) {
    unsigned kept[WL_NV2A_FPTRACE_VERTICES], n, i;
    Put b;

    entry = entry == WL_NV2A_FPTRACE_COLOR_PAIRED ? WL_NV2A_FPTRACE_COLOR_PAIRED : WL_NV2A_FPTRACE_COLOR_PLAIN;
    if (count == 0 || !sampled(&g.seen_color[entry], WL_NV2A_FPTRACE_COUNT_COLOR)) {
        return;
    }
    n = kept_vertices(count, kept);
    b = record_begin();
    put32(&b, n);
    for (i = 0; i < n; i++) {
        put_floats(&b, (const float *)(const void *)((const char *)src + kept[i] * stride), 4);
        put32(&b, words[kept[i]][at]);
    }
    (void)record_end(&b, WL_NV2A_FPTRACE_COLOR, (unsigned)entry, WL_NV2A_FPTRACE_COUNT_COLOR);
}

void wl_nv2a_fptrace_positions(const WlNv2aPositionPack *k, const WlXboxVshOutput *outputs, bool perspective,
                               bool mul_x, bool mul_y, uint32_t *const *words, unsigned count) {
    unsigned kept[WL_NV2A_FPTRACE_VERTICES], n, i;
    Put b;

    if (count == 0 || !sampled(&g.seen_position, WL_NV2A_FPTRACE_COUNT_POSITION)) {
        return;
    }
    n = kept_vertices(count, kept);
    b = record_begin();
    put_floats(&b, &k->scale_x, 10);
    put32(&b, (perspective ? 1u : 0u) | (mul_x ? 2u : 0u) | (mul_y ? 4u : 0u));
    put32(&b, n);
    for (i = 0; i < n; i++) {
        const WlXboxVshOutput *v = &outputs[kept[i]];

        put_floats(&b, v->clip, 4);
        put_floats(&b, v->position, 4);
        put32(&b, (uint32_t)v->clip_captured);
        put32(&b, words[kept[i]][0]);
        put32(&b, words[kept[i]][1]);
        put32(&b, words[kept[i]][2]);
    }
    (void)record_end(&b, WL_NV2A_FPTRACE_POSITION, 0, WL_NV2A_FPTRACE_COUNT_POSITION);
}

// ---- the switch, the status, the frame hook ---------------------------------------------------------------------

void wl_nv2a_fptrace_start(const char *dir, unsigned every, unsigned budget_mb, unsigned per_frame) {
    part_close();
    if (every == 0) {
        (void)per_frame;
        g.tracing = false;
        hooks_update();
        return;
    }
    snprintf(g.dir, sizeof g.dir, "%s", dir != NULL ? dir : ".");
    g.every = every;
    g.budget = (unsigned long)(budget_mb != 0 ? budget_mb : WL_NV2A_FPTRACE_BUDGET_MB) << 20;
    g.full = false;
    g.number = -1;
    g.part = 0;
    g.constants_valid = false;
    memset(g.programs, 0, sizeof g.programs);
    memset(&g.counts, 0, sizeof g.counts);
    memset(g.seen_vsh, 0, sizeof g.seen_vsh);
    memset(&g.seen_fused, 0, sizeof g.seen_fused);
    memset(&g.seen_position, 0, sizeof g.seen_position);
    memset(g.seen_color, 0, sizeof g.seen_color);
    g.per_frame = per_frame != 0 ? per_frame : WL_NV2A_FPTRACE_PER_FRAME;
    g.tracing = true;
    hooks_update();
}

// "every[,MB[,per frame]]"
static void numbers(const char *text, unsigned *every, unsigned *mb, unsigned *per_frame) {
    unsigned *out[3] = {every, mb, per_frame};
    const char *at = text;

    for (unsigned i = 0; i < 3u; i++) {
        char *end;
        unsigned long v = strtoul(at, &end, 10);

        if (end == at) {
            break;
        }
        if (v > 0) {
            *out[i] = (unsigned)v;
        }
        at = end;
        while (*at == ',' || *at == ' ' || *at == '\t') {
            at++;
        }
    }
}

void wl_nv2a_fptrace_set_switches(const char *title_dir) {
    char path[WL_FS_PATH_MAX], dir[WL_FS_PATH_MAX], text[32];
    unsigned every = WL_NV2A_FPTRACE_EVERY, mb = 0, per_frame = 0;
    bool on = false;

    if (title_dir != NULL) {
        WlPlatformFile *f;

        snprintf(path, sizeof path, "%s/fptrace", title_dir);
        if (wl_platform_fs_exists(path)) {
            on = true;
            if (wl_platform_fs_open(path, WL_FILE_READ, &f) == WL_OK) {
                uint32_t got = 0;

                wl_platform_fs_read_some_at(f, 0, text, sizeof text - 1u, &got);
                wl_platform_fs_close(f);
                text[got] = '\0';
                numbers(text, &every, &mb, &per_frame);
            }
        }
        snprintf(dir, sizeof dir, "%s/logs", title_dir);
    } else {
        snprintf(dir, sizeof dir, ".");
    }
#if !defined(__wii__)
    if (getenv("WL_XB_FPTRACE") != NULL) {
        on = true;
        numbers(getenv("WL_XB_FPTRACE"), &every, &mb, &per_frame);
    }
    if (getenv("WL_XB_FPTRACE_OUT") != NULL) {
        snprintf(dir, sizeof dir, "%s", getenv("WL_XB_FPTRACE_OUT"));
    }
#endif
    if (on) {
        wl_nv2a_fptrace_start(dir, every, mb, per_frame);
    }
}

void wl_nv2a_fptrace_status(void) {
    const WlNv2aFptraceCounts *c = &g.counts;

    if (!g.tracing) {
        return;
    }
    part_close();
    WL_LOG_I(TAG,
             "status: %lu parts, %lu bytes%s; records (of calls): %lu vertex programs (%lu), %lu fused (%lu), %lu colours "
             "(%lu), %lu positions (%lu), %lu programs, %lu constants; %lu dropped",
             c->parts, c->bytes, g.full ? " (stopped: the budget spent)" : "", c->records[WL_NV2A_FPTRACE_COUNT_VSH],
             c->calls[WL_NV2A_FPTRACE_COUNT_VSH], c->records[WL_NV2A_FPTRACE_COUNT_FUSED],
             c->calls[WL_NV2A_FPTRACE_COUNT_FUSED], c->records[WL_NV2A_FPTRACE_COUNT_COLOR],
             c->calls[WL_NV2A_FPTRACE_COUNT_COLOR], c->records[WL_NV2A_FPTRACE_COUNT_POSITION],
             c->calls[WL_NV2A_FPTRACE_COUNT_POSITION], c->records[WL_NV2A_FPTRACE_COUNT_PROGRAM],
             c->records[WL_NV2A_FPTRACE_COUNT_CONSTANTS], c->dropped);
}

void wl_nv2a_fptrace_counts(WlNv2aFptraceCounts *out) {
    *out = g.counts;
}

void wl_nv2a_fptrace_on_frame(void (*fn)(void *user), void *user, unsigned frames) {
    g.frame_fn = fn;
    g.frame_user = user;
    g.frame_every = frames != 0 ? frames : 1u;
    g.frame_count = 0;
    hooks_update();
}

void wl_nv2a_fptrace_frame_end(void) {
    kinds_frame();
    if (g.frame_fn != NULL && g.frame_count++ % g.frame_every == 0) {
        g.frame_fn(g.frame_user);
    }
}

// ---- the host's check -------------------------------------------------------------------------------------------

typedef struct {
    uint32_t hash, count;
    uint32_t *words;
    WlXboxVshProgram *native, *interpreter; // (compiled when first needed)
} CheckProgram;

struct WlNv2aFpcheck {
    const WlXboxVshNative *natives;
    unsigned long native_count;
    void (*report)(void *user, const char *line);
    void *user;
    unsigned lines, reported;
    CheckProgram *programs;
    unsigned program_count, program_cap;
    float constants[WL_XBOX_VSH_CONSTANT_COUNT][4];
    WlNv2aFpcheckRoutine routines[WL_NV2A_FPCHECK_ROUTINES];
    unsigned routine_count;
    unsigned long records;
    WlXboxVshWork work;
};

typedef struct {
    const uint8_t *p, *end;
    bool short_read;
} Get;

static uint32_t get32(Get *g_) {
    uint32_t v;

    if (g_->p + 4 > g_->end) {
        g_->short_read = true;
        g_->p = g_->end;
        return 0;
    }
    v = wl_rd_le32(g_->p);
    g_->p += 4;
    return v;
}

static float get_float(Get *g_) {
    return bits_float(get32(g_));
}

static void get_floats(Get *g_, float *f, unsigned n) {
    for (unsigned i = 0; i < n; i++) {
        f[i] = get_float(g_);
    }
}

static const uint8_t *get_bytes(Get *g_, unsigned n) {
    unsigned padded = (n + 3u) & ~3u;
    const uint8_t *at = g_->p;

    if (g_->p + padded > g_->end) {
        g_->short_read = true;
        g_->p = g_->end;
        return NULL;
    }
    g_->p += padded;
    return at;
}

static void get_output(Get *g_, WlXboxVshOutput *o) {
    get_floats(g_, o->position, 4);
    get_floats(g_, o->clip, 4);
    o->clip_captured = (int)get32(g_);
    get_floats(g_, o->d0, 4);
    get_floats(g_, o->d1, 4);
    get_floats(g_, o->b0, 4);
    get_floats(g_, o->b1, 4);
    get_floats(g_, &o->t[0][0], 16);
    o->fog = get_float(g_);
    o->point_size = get_float(g_);
}

WlNv2aFpcheck *wl_nv2a_fpcheck_create(const WlXboxVshNative *natives, unsigned long native_count,
                                      void (*report)(void *user, const char *line), void *user, unsigned lines) {
    WlNv2aFpcheck *c = calloc(1, sizeof *c);

    if (c == NULL) {
        return NULL;
    }
    c->natives = natives;
    c->native_count = natives != NULL ? native_count : 0;
    c->report = report;
    c->user = user;
    c->lines = lines;
    return c;
}

void wl_nv2a_fpcheck_destroy(WlNv2aFpcheck *c) {
    if (c == NULL) {
        return;
    }
    for (unsigned i = 0; i < c->program_count; i++) {
        free(c->programs[i].words);
        free(c->programs[i].native);
        free(c->programs[i].interpreter);
    }
    free(c->programs);
    free(c);
}

static CheckProgram *program_find(WlNv2aFpcheck *c, uint32_t hash, uint32_t count) {
    for (unsigned i = 0; i < c->program_count; i++) {
        if (c->programs[i].hash == hash && c->programs[i].count == count) {
            return &c->programs[i];
        }
    }
    return NULL;
}

// the program compiled with the host's table (native) or without (the interpreter); NULL: never written
static const WlXboxVshProgram *program_get(WlNv2aFpcheck *c, uint32_t hash, uint32_t count, bool native) {
    CheckProgram *p = program_find(c, hash, count);
    WlXboxVshProgram **slot;

    if (p == NULL) {
        return NULL;
    }
    slot = native ? &p->native : &p->interpreter;
    if (*slot == NULL) {
        *slot = calloc(1, sizeof **slot);
        if (*slot == NULL) {
            return NULL;
        }
        wl_xbox_vsh_compile(p->words, p->count, native ? c->natives : NULL, native ? c->native_count : 0, *slot);
    }
    return *slot;
}

static WlNv2aFpcheckRoutine *routine(WlNv2aFpcheck *c, const char *name) {
    unsigned i;

    for (i = 0; i < c->routine_count; i++) {
        if (strcmp(c->routines[i].name, name) == 0) {
            return &c->routines[i];
        }
    }
    if (c->routine_count == WL_NV2A_FPCHECK_ROUTINES) {
        name = "(others)";
        for (i = 0; i < c->routine_count; i++) {
            if (strcmp(c->routines[i].name, name) == 0) {
                return &c->routines[i];
            }
        }
        i = c->routine_count - 1u;
        memset(&c->routines[i], 0, sizeof c->routines[i]);
    } else {
        i = c->routine_count++;
    }
    snprintf(c->routines[i].name, sizeof c->routines[i].name, "%s", name);
    return &c->routines[i];
}

static int32_t ordered(uint32_t bits) {
    return (bits & 0x80000000u) ? -(int32_t)(bits & 0x7fffffffu) : (int32_t)bits;
}

int wl_nv2a_fpcheck_classify(uint32_t console, uint32_t host) {
    bool a_nan = (console & 0x7fffffffu) > 0x7f800000u, b_nan = (host & 0x7fffffffu) > 0x7f800000u;
    bool a_inf = (console & 0x7fffffffu) == 0x7f800000u, b_inf = (host & 0x7fffffffu) == 0x7f800000u;
    int64_t distance;

    if (console == host || (a_nan && b_nan)) {
        return WL_NV2A_FPCHECK_SAME;
    }
    if (a_nan || b_nan) {
        return WL_NV2A_FPCHECK_NAN;
    }
    if (a_inf || b_inf) {
        return WL_NV2A_FPCHECK_INF;
    }
    distance = (int64_t)ordered(console) - (int64_t)ordered(host);
    distance = distance < 0 ? -distance : distance;
    // (+0 and -0: 0 apart in order, a bit apart in fact)
    if (distance <= 1) {
        return WL_NV2A_FPCHECK_ULP1;
    }
    if (((console ^ host) & 0x80000000u) != 0) {
        return WL_NV2A_FPCHECK_FAR;
    }
    return distance < 16 ? WL_NV2A_FPCHECK_ULP15 : distance < 1024 ? WL_NV2A_FPCHECK_ULP1K : WL_NV2A_FPCHECK_FAR;
}

static const char *const k_classes[WL_NV2A_FPCHECK_CLASSES] = {"same", "1 ulp", "2-15 ulps", "16-1023 ulps",
                                                                 "far", "a NaN", "an infinity"};

static void compare(WlNv2aFpcheck *c, WlNv2aFpcheckRoutine *r, const char *what, unsigned long record,
                    unsigned vertex, uint32_t console, uint32_t host) {
    int k = wl_nv2a_fpcheck_classify(console, host);
    char line[256];

    r->components++;
    r->classes[k]++;
    if (k == WL_NV2A_FPCHECK_SAME || c->report == NULL || c->reported >= c->lines) {
        return;
    }
    c->reported++;
    snprintf(line, sizeof line, "%s record %lu vertex %u %s: console %08x (%.9g), host %08x (%.9g): %s", r->name,
             record, vertex, what, (unsigned)console, (double)bits_float(console), (unsigned)host,
             (double)bits_float(host), k_classes[k]);
    c->report(c->user, line);
}

static void compare_floats(WlNv2aFpcheck *c, WlNv2aFpcheckRoutine *r, const char *what, unsigned long record,
                           unsigned vertex, const float *console, const float *host, unsigned n) {
    char name[24];

    for (unsigned i = 0; i < n; i++) {
        snprintf(name, sizeof name, n > 1 ? "%s.%c" : "%s", what, "xyzw"[i & 3u]);
        compare(c, r, name, record, vertex, float_bits(console[i]), float_bits(host[i]));
    }
}

// the outputs live holds, compared
static void compare_output(WlNv2aFpcheck *c, WlNv2aFpcheckRoutine *r, unsigned long record, unsigned vertex,
                           const WlXboxVshOutput *console, const WlXboxVshOutput *host, unsigned live) {
    static const char *const t_names[4] = {"t0", "t1", "t2", "t3"};

    if (live & WL_XBOX_VSH_LIVE_POSITION) {
        compare_floats(c, r, "pos", record, vertex, console->position, host->position, 4);
        if (console->clip_captured != host->clip_captured) {
            compare(c, r, "clip_captured", record, vertex, (uint32_t)console->clip_captured,
                    (uint32_t)host->clip_captured);
        } else if (console->clip_captured) {
            compare_floats(c, r, "clip", record, vertex, console->clip, host->clip, 4);
        }
    }
    if (live & WL_XBOX_VSH_LIVE_D0) {
        compare_floats(c, r, "d0", record, vertex, console->d0, host->d0, 4);
    }
    if (live & WL_XBOX_VSH_LIVE_D1) {
        compare_floats(c, r, "d1", record, vertex, console->d1, host->d1, 4);
    }
    if (live & WL_XBOX_VSH_LIVE_BACK) {
        compare_floats(c, r, "b0", record, vertex, console->b0, host->b0, 4);
        compare_floats(c, r, "b1", record, vertex, console->b1, host->b1, 4);
    }
    for (unsigned t = 0; t < 4u; t++) {
        if (live & (WL_XBOX_VSH_LIVE_T0 << t)) {
            compare_floats(c, r, t_names[t], record, vertex, console->t[t], host->t[t], 4);
        }
    }
    if (live & WL_XBOX_VSH_LIVE_FOG) {
        compare_floats(c, r, "fog", record, vertex, &console->fog, &host->fog, 1);
    }
}

static const char *const k_entries[WL_NV2A_FPTRACE_VSH_ENTRIES] = {
    "one", "live", "batch", "colors", "positions", "interp.one", "interp.live", "interp.batch"};

static bool check_vsh(WlNv2aFpcheck *c, unsigned entry, Get *in) {
    uint32_t hash = get32(in), count = get32(in), live = get32(in);
    float point_size = get_float(in);
    uint32_t n = get32(in), reads = get32(in);
    bool interpreted_entry = entry >= WL_NV2A_FPTRACE_VSH_INTERP_ONE;
    const WlXboxVshProgram *program;
    WlNv2aFpcheckRoutine *r;
    float inputs[4][WL_XBOX_VSH_INPUT_COUNT][4];
    WlXboxVshOutput console[4], host;
    uint32_t at[4];
    char name[96];

    if (entry >= WL_NV2A_FPTRACE_VSH_ENTRIES || n > 4u) {
        return false;
    }
    memset(inputs, 0, sizeof inputs);
    for (unsigned i = 0; i < n; i++) {
        at[i] = get32(in);
        for (unsigned reg = 0; reg < WL_XBOX_VSH_INPUT_COUNT; reg++) {
            if (reads & (1u << reg)) {
                get_floats(in, inputs[i][reg], 4);
            }
        }
        get_output(in, &console[i]);
    }
    if (in->short_read) {
        return false;
    }
    snprintf(name, sizeof name, "vsh.%s %08x", k_entries[entry], (unsigned)hash);
    r = routine(c, name);
    r->calls++;
    program = program_get(c, hash, count, !interpreted_entry);
    if (program == NULL) {
        r->missing++;
        return true;
    }
    if (!interpreted_entry && program->native == NULL) {
        // (no compiled function of that hash in the host's table: the interpreter's results)
        r->missing++;
    }
    if (program->native != NULL) {
        r->native++;
    } else {
        r->interpreted++;
    }
    if (entry == WL_NV2A_FPTRACE_VSH_POSITIONS) {
        float points[4][4], clips[4][4], positions[4][4];

        for (unsigned i = 0; i < 4u; i++) {
            memcpy(points[i], inputs[i][0], sizeof points[i]);
        }
        if (n != 4u || !wl_xbox_vsh_run_positions(program, (const float (*)[4])c->constants,
                                                  (const float (*)[4])inputs[0], (const float (*)[4])points, clips,
                                                  positions)) {
            // (no positions function: each point on the interpreter, as wl_xbox_vsh_run_live gives it)
            for (unsigned i = 0; i < n; i++) {
                host = console[i];
                wl_xbox_vsh_run_live(program, (const float (*)[4])c->constants, (const float (*)[4])inputs[i], 1.0f,
                                     &host, WL_XBOX_VSH_LIVE_POSITION);
                compare_output(c, r, c->records, at[i], &console[i], &host, WL_XBOX_VSH_LIVE_POSITION);
            }
            return true;
        }
        for (unsigned i = 0; i < 4u; i++) {
            host = console[i];
            memcpy(host.position, positions[i], sizeof host.position);
            memcpy(host.clip, clips[i], sizeof host.clip);
            compare_output(c, r, c->records, at[i], &console[i], &host, WL_XBOX_VSH_LIVE_POSITION);
        }
        return true;
    }
    for (unsigned i = 0; i < n; i++) {
        host = console[i];
        switch (entry) {
        case WL_NV2A_FPTRACE_VSH_ONE:
        case WL_NV2A_FPTRACE_VSH_INTERP_ONE:
            wl_xbox_vsh_run(program, (const float (*)[4])c->constants, (const float (*)[4])inputs[i], point_size,
                            &host);
            break;
        case WL_NV2A_FPTRACE_VSH_COLORS:
            wl_xbox_vsh_run_colors(program, (const float (*)[4])c->constants, (const float (*)[4])inputs[i], &host);
            break;
        case WL_NV2A_FPTRACE_VSH_BATCH:
        case WL_NV2A_FPTRACE_VSH_INTERP_BATCH:
            wl_xbox_vsh_run_batch(program, (const float (*)[4])c->constants,
                                  (const float (*)[WL_XBOX_VSH_INPUT_COUNT][4])inputs[i], 1, point_size, &host, live,
                                  &c->work);
            break;
        default:
            wl_xbox_vsh_run_live(program, (const float (*)[4])c->constants, (const float (*)[4])inputs[i],
                                 point_size, &host, live);
            break;
        }
        compare_output(c, r, c->records, at[i], &console[i], &host, live);
    }
    return true;
}

static bool get_key(Get *in, WlXboxVshFusedKey *k) {
    const uint8_t *b = get_bytes(in, KEY_BYTES);

    memset(k, 0, sizeof *k);
    if (b == NULL) {
        return false;
    }
    k->live = wl_rd_le16(b);
    memcpy(k->format, b + 2, 16);
    k->perspective = b[18];
    k->colors = b[19];
    k->channels = b[20];
    k->stage_count = b[21];
    memcpy(k->stages, b + 22, 4);
    k->lit = b[26];
    k->interleaved = b[27];
    return true;
}

static bool key_same(const WlXboxVshFusedKey *a, const WlXboxVshFusedKey *b) {
    return a->live == b->live && memcmp(a->format, b->format, 16) == 0 && a->perspective == b->perspective &&
           a->colors == b->colors && a->channels == b->channels && a->stage_count == b->stage_count &&
           memcmp(a->stages, b->stages, 4) == 0 && a->lit == b->lit && a->interleaved == b->interleaved;
}

static bool check_fused(WlNv2aFpcheck *c, Get *in) {
    uint32_t hash = get32(in), count = get32(in), live, wpv, world_slot, gqr6, gqr7, n;
    WlXboxVshFusedKey key;
    WlXboxVshFused *f;
    float pack[WL_XBOX_VSH_FUSED_PACK], inputs[2][16][4];
    double sphere[WL_XBOX_VSH_FUSED_SPHERE];
    const WlXboxVshFusedForm *form = NULL;
    const WlXboxVshProgram *program;
    WlNv2aFpcheckRoutine *r;
    char name[96], text[64];

    if (!get_key(in, &key)) {
        return false;
    }
    live = get32(in);
    wpv = get32(in);
    world_slot = get32(in);
    gqr6 = get32(in);
    gqr7 = get32(in);
    get_floats(in, pack, WL_XBOX_VSH_FUSED_PACK);
    for (unsigned i = 0; i < WL_XBOX_VSH_FUSED_SPHERE; i++) {
        uint64_t bits = get32(in);

        bits |= (uint64_t)get32(in) << 32;
        memcpy(&sphere[i], &bits, sizeof sphere[i]);
    }
    get_floats(in, &inputs[0][0][0], 2u * 16u * 4u);
    n = get32(in);
    if (in->short_read || wpv > WL_NV2A_FPTRACE_WORDS || n > WL_NV2A_FPTRACE_VERTICES) {
        return false;
    }
    if (wl_xbox_vsh_fused_text(&key, text, sizeof text) <= 0) {
        snprintf(text, sizeof text, "?");
    }
    snprintf(name, sizeof name, "fused %08x %s", (unsigned)hash, text);
    r = routine(c, name);
    r->calls++;
    if ((gqr6 | gqr7) != 0 && (gqr6 != 0x00040004u || gqr7 != 0x00070007u)) {
        // (the forms read GQR6 as u8 and GQR7 as s16, platform.h: the console's were not those at the call)
        WlNv2aFpcheckRoutine *q = routine(c, "fused.gqr");

        q->calls++;
        compare(c, q, "gqr6", c->records, 0, gqr6, 0x00040004u);
        compare(c, q, "gqr7", c->records, 0, gqr7, 0x00070007u);
    }
    program = program_get(c, hash, count, true);
    if (program != NULL) {
        for (unsigned i = 0; i < program->native_fused_count; i++) {
            if (key_same(&program->native_fused[i].key, &key)) {
                form = &program->native_fused[i];
                break;
            }
        }
    }
    f = calloc(1, sizeof *f);
    if (f == NULL) {
        return false;
    }
    for (unsigned v = 0; v < n; v++) {
        uint32_t element = get32(in), console[WL_NV2A_FPTRACE_WORDS], host[WL_NV2A_FPTRACE_WORDS];
        uint32_t *words[1] = {host};
        const uint32_t elements[1] = {0};
        uint8_t bytes[16][16];

        memset(bytes, 0, sizeof bytes);
        memset(f, 0, sizeof *f);
        for (unsigned reg = 0; reg < 16u; reg++) {
            unsigned size = format_bytes(key.format[reg]);
            const uint8_t *b;

            if (size == 0) {
                continue;
            }
            b = get_bytes(in, size);
            if (b != NULL) {
                memcpy(bytes[reg], b, size);
            }
            f->data[reg] = bytes[reg];
            f->stride[reg] = size;
        }
        for (unsigned w = 0; w < wpv; w++) {
            console[w] = get32(in);
        }
        if (in->short_read) {
            free(f);
            return false;
        }
        (void)element;
        if (form == NULL) {
            r->missing++;
            continue;
        }
        r->native++;
        memcpy(f->pack, pack, sizeof pack);
        memcpy(f->sphere, sphere, sizeof sphere);
        memcpy(f->inputs, inputs, sizeof inputs);
        f->world_slot = world_slot;
        wl_nv2a_fetch_tables(&f->byte_float, &f->cmp11, &f->cmp10);
        f->elements = elements;
        f->words = words;
        memset(host, 0, sizeof host);
        form->run((const float (*)[4])c->constants, f, 1, live);
        for (unsigned w = 0; w < wpv; w++) {
            char what[16];

            snprintf(what, sizeof what, "word %u", w);
            compare(c, r, what, c->records, v, console[w], host[w]);
        }
    }
    free(f);
    return true;
}

static bool check_colors(WlNv2aFpcheck *c, unsigned entry, Get *in) {
    uint32_t n = get32(in);
    WlNv2aFpcheckRoutine *r = routine(c, entry == WL_NV2A_FPTRACE_COLOR_PAIRED ? "color.paired" : "color.plain");

    if (n > WL_NV2A_FPTRACE_VERTICES) {
        return false;
    }
    r->calls++;
    for (unsigned i = 0; i < n; i++) {
        float rgba[4];
        uint32_t word;

        get_floats(in, rgba, 4);
        word = get32(in);
        if (in->short_read) {
            return false;
        }
        compare(c, r, "word", c->records, i, word, wl_nv2a_color_word(rgba));
    }
    return true;
}

static bool check_positions(WlNv2aFpcheck *c, Get *in) {
    WlNv2aPositionPack k;
    uint32_t flags, n;
    WlNv2aFpcheckRoutine *r;

    get_floats(in, &k.scale_x, 10);
    flags = get32(in);
    n = get32(in);
    if (n > WL_NV2A_FPTRACE_VERTICES) {
        return false;
    }
    r = routine(c, (flags & 1u) ? "position.perspective" : "position.screen");
    r->calls++;
    for (unsigned i = 0; i < n; i++) {
        WlXboxVshOutput v;
        float host[3], console[3];

        memset(&v, 0, sizeof v);
        get_floats(in, v.clip, 4);
        get_floats(in, v.position, 4);
        v.clip_captured = (int)get32(in);
        get_floats(in, console, 3);
        if (in->short_read) {
            return false;
        }
        wl_nv2a_position_words(&k, &v, (flags & 1u) != 0, (flags & 2u) != 0, (flags & 4u) != 0, host);
        compare_floats(c, r, "word", c->records, i, console, host, 3);
    }
    return true;
}

static bool read_program(WlNv2aFpcheck *c, Get *in) {
    uint32_t hash = get32(in), count = get32(in);
    CheckProgram *p;

    if (count == 0 || count > WL_XBOX_VSH_MAX_INSTRUCTIONS || in->end - in->p < (ptrdiff_t)(count * 16u)) {
        return false;
    }
    if (program_find(c, hash, count) != NULL) {
        in->p += count * 16u;
        return true;
    }
    if (c->program_count == c->program_cap) {
        unsigned cap = c->program_cap != 0 ? c->program_cap * 2u : 64u;
        CheckProgram *grown = realloc(c->programs, cap * sizeof *grown);

        if (grown == NULL) {
            return false;
        }
        c->programs = grown;
        c->program_cap = cap;
    }
    p = &c->programs[c->program_count];
    memset(p, 0, sizeof *p);
    p->hash = hash;
    p->count = count;
    p->words = malloc(count * 16u);
    if (p->words == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < count * 4u; i++) {
        p->words[i] = get32(in);
    }
    c->program_count++;
    return true;
}

static bool read_constants(WlNv2aFpcheck *c, Get *in) {
    uint32_t mask[WL_XBOX_VSH_CONSTANT_COUNT / 32];

    for (unsigned i = 0; i < WL_XBOX_VSH_CONSTANT_COUNT / 32; i++) {
        mask[i] = get32(in);
    }
    for (unsigned r = 0; r < WL_XBOX_VSH_CONSTANT_COUNT; r++) {
        if (mask[r / 32] & (1u << (r % 32))) {
            get_floats(in, c->constants[r], 4);
        }
    }
    return !in->short_read;
}

WlResult wl_nv2a_fpcheck_part(WlNv2aFpcheck *c, const uint8_t *data, size_t bytes) {
    const uint8_t *p = data + HEADER_BYTES, *end = data + bytes;

    if (bytes < HEADER_BYTES || memcmp(data, "WLFPTR01", 8) != 0) {
        return WL_ERR_FORMAT;
    }
    while (p + RECORD_HEAD <= end) {
        uint32_t payload = wl_rd_le32(p + 4);
        unsigned kind = p[0], entry = p[1];
        Get in;
        bool ok;

        if ((size_t)(end - p - RECORD_HEAD) < payload) {
            return WL_ERR_FORMAT;
        }
        in.p = p + RECORD_HEAD;
        in.end = in.p + payload;
        in.short_read = false;
        c->records++;
        switch (kind) {
        case WL_NV2A_FPTRACE_PROGRAM:
            ok = read_program(c, &in);
            break;
        case WL_NV2A_FPTRACE_CONSTANTS:
            ok = read_constants(c, &in);
            break;
        case WL_NV2A_FPTRACE_VSH:
            ok = check_vsh(c, entry, &in);
            break;
        case WL_NV2A_FPTRACE_FUSED:
            ok = check_fused(c, &in);
            break;
        case WL_NV2A_FPTRACE_COLOR:
            ok = check_colors(c, entry, &in);
            break;
        case WL_NV2A_FPTRACE_POSITION:
            ok = check_positions(c, &in);
            break;
        default:
            ok = true; // (a kind this build does not know: skipped)
            break;
        }
        if (!ok) {
            return WL_ERR_FORMAT;
        }
        p += RECORD_HEAD + payload;
    }
    return p == end ? WL_OK : WL_ERR_FORMAT;
}

const WlNv2aFpcheckRoutine *wl_nv2a_fpcheck_routines(const WlNv2aFpcheck *c, unsigned *count) {
    *count = c->routine_count;
    return c->routines;
}

unsigned long wl_nv2a_fpcheck_records(const WlNv2aFpcheck *c) {
    return c->records;
}
