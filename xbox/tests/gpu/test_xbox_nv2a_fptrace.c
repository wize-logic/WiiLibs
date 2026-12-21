// SPDX-License-Identifier: MIT
// xbox/gpu/nv2a_fptrace: the GPU path's calls recorded and made again. A synthetic program's compiled batch and its
// fused form (vsh_fused_forms.txt's sphere-map transform, emulated as Broadway runs it by vsh_ps_emulate.py), colour
// words and position words go into a trace; the check reads it back and runs each call again with the same
// table: every component the same bits. A colour word recorded wrong is the one component that differs, and a
// part cut short is refused.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "xbox/gpu/nv2a_color.h"
#include "xbox/gpu/nv2a_fptrace.h"
#include "xbox/gpu/vsh_native.h"

extern const WlXboxVshNative test_vsh_fused_natives[];
extern const unsigned long test_vsh_fused_natives_count;

// the synthetic programs (vsh_programs.py's), each a header word (its count in the high half) and its words
static const uint32_t k_programs[] = {
#include "vsh_programs.inc"
};

enum { VERTICES = 8, WORDS = 5 };

static uint32_t g_seed = 0x9e3779b9u;

static float random_unit(void) {
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return (float)(int32_t)g_seed / 2147483648.0f;
}

static void put_le_float(unsigned char *p, float x) {
    uint32_t bits;

    memcpy(&bits, &x, 4);
    p[0] = (unsigned char)bits;
    p[1] = (unsigned char)(bits >> 8);
    p[2] = (unsigned char)(bits >> 16);
    p[3] = (unsigned char)(bits >> 24);
}

static char g_part[8][64];
static unsigned g_parts;

// the trace's parts in this folder, read into one buffer each and checked in order
static const WlNv2aFpcheckRoutine *find(const WlNv2aFpcheck *c, const char *prefix) {
    unsigned count;
    const WlNv2aFpcheckRoutine *r = wl_nv2a_fpcheck_routines(c, &count);

    for (unsigned i = 0; i < count; i++) {
        if (strncmp(r[i].name, prefix, strlen(prefix)) == 0) {
            return &r[i];
        }
    }
    return NULL;
}

static unsigned char *read_all(const char *path, size_t *bytes) {
    FILE *f = fopen(path, "rb");
    unsigned char *data;
    long size;

    if (f == NULL) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    data = malloc((size_t)size + 1u);
    if (data != NULL && fread(data, 1, (size_t)size, f) != (size_t)size) {
        free(data);
        data = NULL;
    }
    fclose(f);
    *bytes = (size_t)size;
    return data;
}

static void parts_clear(void) {
    char path[64];

    for (unsigned n = 0; n < 4u; n++) {
        for (unsigned p = 0; p < 8u; p++) {
            snprintf(path, sizeof path, "./fptrace-%02u-%03u.bin", n, p);
            remove(path);
        }
    }
}

static void parts_find(void) {
    g_parts = 0;
    for (unsigned p = 0; p < 8u; p++) {
        FILE *f;

        snprintf(g_part[g_parts], sizeof g_part[0], "./fptrace-00-%03u.bin", p);
        f = fopen(g_part[g_parts], "rb");
        if (f != NULL) {
            fclose(f);
            g_parts++;
        }
    }
}

static void lines(void *user, const char *line) {
    (void)user;
    printf("  %s\n", line);
}

TEST record_and_check(void) {
    static WlXboxVshProgram program;
    static WlXboxVshFused fused;
    static float constants[WL_XBOX_VSH_CONSTANT_COUNT][4];
    static float inputs[VERTICES][WL_XBOX_VSH_INPUT_COUNT][4];
    static WlXboxVshOutput outputs[VERTICES];
    static unsigned char positions[12 * VERTICES], directions[12 * VERTICES];
    static uint32_t words[VERTICES][WORDS], *words_made[VERTICES], elements[VERTICES];
    static const double sphere[WL_XBOX_VSH_FUSED_SPHERE] = {1.0e-24, 1.0e76, 1.5, 0.5, 2.5e-13, 2.0};
    const unsigned count = k_programs[0] >> 16;
    const uint32_t *code = &k_programs[1];
    const WlXboxVshFusedForm *form;
    float colors[VERTICES][4];
    uint32_t color_words[VERTICES][1], *color_at[VERTICES], pos_words[VERTICES][3], *pos_at[VERTICES];
    WlNv2aPositionPack k = {320.0f, -240.0f, 320.0f, 240.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.5f};
    const WlNv2aFpcheckRoutine *r;
    WlNv2aFpcheck *c;
    unsigned v, i;

    wl_xbox_vsh_compile(code, count, test_vsh_fused_natives, test_vsh_fused_natives_count, &program);
    ASSERT(program.native != NULL);
    ASSERT_EQ(1u, program.native_fused_count);
    form = &program.native_fused[0];
    for (i = 0; i < WL_XBOX_VSH_CONSTANT_COUNT; i++) {
        for (unsigned j = 0; j < 4u; j++) {
            constants[i][j] = random_unit() * 2.0f;
        }
    }
    parts_clear();
    wl_nv2a_fptrace_start(".", 1, 4, 8);
    ASSERT(wl_nv2a_fptrace_on);
    wl_nv2a_fptrace_program(code, count, program.hash);
    // a compiled batch
    for (v = 0; v < VERTICES; v++) {
        for (i = 0; i < WL_XBOX_VSH_INPUT_COUNT; i++) {
            inputs[v][i][0] = random_unit();
            inputs[v][i][1] = random_unit();
            inputs[v][i][2] = random_unit();
            inputs[v][i][3] = 1.0f;
        }
    }
    {
        static WlXboxVshWork work;

        wl_xbox_vsh_run_batch(&program, (const float (*)[4])constants, (const float (*)[16][4])inputs, VERTICES, 1.0f,
                              outputs, WL_XBOX_VSH_LIVE_ALL, &work);
    }
    // the fused form (test_xbox_vsh_fused.c's set-up)
    memcpy(fused.sphere, sphere, sizeof sphere);
    fused.pack[WL_XBOX_VSH_FUSED_SCALE] = fused.pack[WL_XBOX_VSH_FUSED_SCALE + 1] = 1.0f;
    fused.pack[WL_XBOX_VSH_FUSED_TO_SAMPLES] = fused.pack[WL_XBOX_VSH_FUSED_TO_SAMPLES + 1] = 1.0f;
    fused.pack[WL_XBOX_VSH_FUSED_HALF] = fused.pack[WL_XBOX_VSH_FUSED_HALF + 1] = 0.5f;
    fused.pack[WL_XBOX_VSH_FUSED_PIXEL] = fused.pack[WL_XBOX_VSH_FUSED_PIXEL + 1] = 0.5f;
    fused.pack[WL_XBOX_VSH_FUSED_DEPTH] = fused.pack[WL_XBOX_VSH_FUSED_DEPTH + 1] = 1.0f;
    fused.pack[WL_XBOX_VSH_FUSED_EDGE] = 0.5f;
    fused.pack[WL_XBOX_VSH_FUSED_EDGE + 1] = 1.0f;
    fused.pack[WL_XBOX_VSH_FUSED_ONES] = fused.pack[WL_XBOX_VSH_FUSED_ONES + 1] = 1.0f;
    for (i = 0; i < 2u; i++) {
        for (v = 0; v < 16u; v++) {
            fused.inputs[i][v][3] = 1.0f;
        }
    }
    fused.data[0] = positions;
    fused.stride[0] = 12;
    fused.data[9] = directions;
    fused.stride[9] = 12;
    fused.elements = elements;
    fused.words = words_made;
    for (v = 0; v < VERTICES; v++) {
        for (i = 0; i < 3u; i++) {
            put_le_float(&positions[12 * v + 4 * i], random_unit());
            put_le_float(&directions[12 * v + 4 * i], random_unit());
        }
        elements[v] = v;
        words_made[v] = words[v];
    }
    ASSERT(wl_nv2a_fptrace_fused_begin(&fused));
    form->run((const float (*)[4])constants, &fused, VERTICES, form->key.live);
    wl_nv2a_fptrace_fused_end(&program, form, (const float (*)[4])constants, &fused, VERTICES, form->key.live, WORDS);
    // colour words: the first call's right, the second's last word one off
    for (v = 0; v < VERTICES; v++) {
        for (i = 0; i < 4u; i++) {
            colors[v][i] = random_unit() * 1.5f;
        }
        color_words[v][0] = wl_nv2a_color_word(colors[v]);
        color_at[v] = color_words[v];
    }
    wl_nv2a_fptrace_colors(WL_NV2A_FPTRACE_COLOR_PLAIN, colors, sizeof colors[0], color_at, 0, VERTICES);
    color_words[VERTICES - 1][0] ^= 1u;
    wl_nv2a_fptrace_colors(WL_NV2A_FPTRACE_COLOR_PLAIN, colors, sizeof colors[0], color_at, 0, VERTICES);
    // position words, perspective's
    for (v = 0; v < VERTICES; v++) {
        float p[3];

        outputs[v].clip_captured = 1;
        outputs[v].clip[3] = 1.0f + random_unit() * 0.5f;
        wl_nv2a_position_words(&k, &outputs[v], true, true, true, p);
        memcpy(pos_words[v], p, sizeof p);
        pos_at[v] = pos_words[v];
    }
    wl_nv2a_fptrace_positions(&k, outputs, true, true, true, pos_at, VERTICES);
    wl_nv2a_fptrace_status();
    wl_nv2a_fptrace_start(NULL, 0, 0, 0);

    parts_find();
    ASSERT_EQ(1u, g_parts);
    c = wl_nv2a_fpcheck_create(test_vsh_fused_natives, test_vsh_fused_natives_count, lines, NULL, 8);
    ASSERT(c != NULL);
    {
        size_t bytes = 0;
        unsigned char *data = read_all(g_part[0], &bytes);

        ASSERT(data != NULL);
        ASSERT_EQ(WL_OK, wl_nv2a_fpcheck_part(c, data, bytes));
        // (a part cut short: refused, the records before the cut checked)
        {
            WlNv2aFpcheck *cut = wl_nv2a_fpcheck_create(test_vsh_fused_natives, test_vsh_fused_natives_count, NULL,
                                                        NULL, 0);

            ASSERT_EQ(WL_ERR_FORMAT, wl_nv2a_fpcheck_part(cut, data, bytes - 3u));
            wl_nv2a_fpcheck_destroy(cut);
        }
        free(data);
    }
    r = find(c, "vsh.");
    ASSERT(r != NULL);
    ASSERT(r->components > 0u);
    ASSERT_EQ(r->components, r->classes[WL_NV2A_FPCHECK_SAME]);
    ASSERT_EQ(0u, r->missing);
    r = find(c, "fused ");
    ASSERT(r != NULL);
    ASSERT_EQ(3u * WORDS, r->components);
    ASSERT_EQ(r->components, r->classes[WL_NV2A_FPCHECK_SAME]);
    r = find(c, "color.plain");
    ASSERT(r != NULL);
    ASSERT_EQ(6u, r->components);
    ASSERT_EQ(5u, r->classes[WL_NV2A_FPCHECK_SAME]);
    ASSERT_EQ(1u, r->classes[WL_NV2A_FPCHECK_ULP1]);
    r = find(c, "position.perspective");
    ASSERT(r != NULL);
    ASSERT_EQ(9u, r->components);
    ASSERT_EQ(9u, r->classes[WL_NV2A_FPCHECK_SAME]);
    wl_nv2a_fpcheck_destroy(c);
    parts_clear();
    PASS();
}

TEST classes(void) {
    ASSERT_EQ(WL_NV2A_FPCHECK_SAME, wl_nv2a_fpcheck_classify(0x3f800000u, 0x3f800000u));
    ASSERT_EQ(WL_NV2A_FPCHECK_SAME, wl_nv2a_fpcheck_classify(0x7fc00000u, 0xffc00001u));
    ASSERT_EQ(WL_NV2A_FPCHECK_ULP1, wl_nv2a_fpcheck_classify(0x3f800000u, 0x3f800001u));
    ASSERT_EQ(WL_NV2A_FPCHECK_ULP1, wl_nv2a_fpcheck_classify(0x00000000u, 0x80000000u));
    ASSERT_EQ(WL_NV2A_FPCHECK_ULP15, wl_nv2a_fpcheck_classify(0x3f800000u, 0x3f80000fu));
    ASSERT_EQ(WL_NV2A_FPCHECK_ULP1K, wl_nv2a_fpcheck_classify(0x3f800000u, 0x3f800010u));
    ASSERT_EQ(WL_NV2A_FPCHECK_FAR, wl_nv2a_fpcheck_classify(0x3f800000u, 0xbf800000u));
    ASSERT_EQ(WL_NV2A_FPCHECK_NAN, wl_nv2a_fpcheck_classify(0x7fc00000u, 0x3f800000u));
    ASSERT_EQ(WL_NV2A_FPCHECK_INF, wl_nv2a_fpcheck_classify(0x7f800000u, 0x7f7fffffu));
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_TEST(classes);
    RUN_TEST(record_and_check);
    GREATEST_MAIN_END();
}
