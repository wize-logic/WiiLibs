// SPDX-License-Identifier: MIT
// Replays a capture of the NV2A model (xbox/gpu/nv2a_capture.h: a title's push buffers and the guest
// memory they read, a frame or a few) through the model on the host, and says what it drew: each
// clear, draw (primitive, vertices, program, combiners, textures, raster state), frame and flip, the
// model's counts (methods not handled, stencil and fixed-function draws, memory it could not read),
// and, with --png-gx, each frame the GX backend (xbox/gpu/nv2a_gx.h) would show on the Wii, drawn by
// the host's software GX (wl/gxsoft) as a PNG.
//
// usage: xbox_nv2a_replay CAPTURE [-v | -vv] [--png-gx DIR] [--efb-after N DIR] [--gx-dump N]
//                          [--gx-textures DIR] [--psh-dump N] [--programs FILE] [--stream]
//   -v          a line for each clear, draw, frame and flip (with --png-gx, what each GX primitive
//               covered and wrote); -vv also each draw's raster state
//   --png-gx    DIR/frame_NNNN.png for each frame GX shows (the display copy of the EFB)
//   --png-tv    DIR/frame_NNNN.png for each frame the TV shows: the display copy into the XFB modelled
//               (wl_gxsoft_display_copy: the copy's vertical filter, Y scale and gamma, 4:2:2 with its
//               chroma down-sampling, a narrow copy's bars black) and decoded as the console's set
//               decodes its XFB (shots/<set>_tv.bmp, wl/platform/xfb.h); --tv-filter A,B,C,D,E,F,G
//               (the copy's seven weights, the console's log line "tv ..."; default 0,0,21,22,21,0,0),
//               --tv-lines N (the XFB's lines: a Y scale), --tv-gamma 1.0|1.7|2.2
//   --wide      the console's 16:9 setting (as WL_XB_WIDE): the 4:3 picture drawn narrow, in the
//               EFB's last columns, and copied into the XFB's middle with black bars
//   (the set-up) a capture's own set-up (nv2a_capture.h's 'C', xbox/runtime/setup.h: the console's 16:9 and
//               columns, switches, run-time switches, GX configuration and arenas, TV filter, a host's WL_XB_*)
//               applied before the backend is made, the command line's options winning; printed as "setup:"
//               lines, "setup layout: ..." (what this replay drew into) and "setup mismatch: ..." (where it
//               cannot draw as the console did: card_compare.py refuses those); --setup FILE gives one (a
//               capture made before captures carried theirs: card_compare.py makes it from the log),
//               --no-setup applies none (the replay's defaults)
//   --efb-after the EFB after the GX backend's draw N (counted from 0 in the replay) as
//               DIR/efb_after_N.png, to see what one draw did (may be given several times)
//   --gx-dump   what GX is handed for its primitive N (counted as -v's "gx N" lines): the
//               projection, viewport, scissor, raster state, TEV program and vertices (may be given
//               several times)
//   --gx-dump-all  with --gx-dump, every vertex of the primitive (not the first 12): its floats'
//               bits, the position matrix and texgens, and each vertex's clip and window coordinates
//   --gx-scan   every GX primitive's vertices checked for floats GX may not take (not finite,
//               denormal, over 1e7) and for w at or near 0: a line for each primitive that has any;
//               the primitives whose texture coordinates leave a gap counted
//   --fresh-backend  the capture's backend state ('B': the projection fits and stencil bit the title's run
//               had learnt when the capture began, nv2a_capture.h) left out: the GX backend starts empty, as
//               replays did before captures carried it (their first frames' passes may then disagree in depth)
//   --fifo-check  every GX primitive's vertices read back from the bytes the Wii's FIFO writer stores,
//               strictly as GX's command processor reads them (the descriptor, the arrays by slot:
//               host/gx_fifo_check_host.h); the replay fails (exit 3) on a desync or a vertex GX reads
//               otherwise than the host draws it, two maps of a draw sharing texture memory, a texture
//               or an EFB copy GX refuses, an indexed array read past its block's end (the backend's
//               blocks told to the checker), a command inside a primitive, a colour-indexed
//               texture read through a TLUT slot another load overwrote or at an address its index leaves;
//               it tells (without failing) the texture coordinates outside the texel coordinate space
//               (GX.pdf 8.3.4: a triangle over 128K texels across, or over +/-64K on an axis without GX's
//               range bias: a wrong texture on that triangle alone, which the title's own data has)
//   --gx-textures DIR  with --gx-dump, each texture map of the primitive dumped as
//               DIR/gx_N_map_M.png (its first level, decoded from GX's format)
//   --psh-dump  the combiner words (psh.h's 57, in hex) of the replay's draw N, and what psh made of
//               them (may be given several times)
//   --programs  each vertex program drawn with, once, as xbox/tools/xbox_vsh_codegen.c's input (C text:
//               a header word with the instruction count in its high half, four words an
//               instruction), for compiling a title's programs ahead of time
//   --textures-mb N  the GX backend's converted textures in an arena of N MiB, as the runtime
//               keeps them (without it: the backend's default budget, from the heap)
//   --vertex-cache-kb N  the GX backend's vertex arrays kept for GX to read by index
//               (nv2a_vcache.h) in an arena of N KiB (without it: none kept)
//   --watch     the converted textures and vertex arrays checked through a write watch, as the
//               runtime's MMU gives it on the Wii: a page counts as stored to when one of the
//               capture's memory blocks lands in it (the blocks are what the title wrote, as the
//               capture read it); with --bench too
//   --tex-time  the textures' work timed (the processor's clock: not the same twice): converting,
//               hashing, finding room
//   --overlap   the GX backend's frames overlapped (WlNv2aGxConfig.overlap, as the runtime has them):
//               the processor does not wait for GX at a frame's end; with --bench, the waits a frame
//               counted either way
//   --gxsoft-float  the software GX's default clip model (every attribute for the perspective, a guard band of
//               8), not the console's (WL_GXSOFT_CLIP_HARDWARE: colours affine on the screen, HW2 errata 1.2's
//               clip points, the guard band +-2 w), which the replay draws with (gxconf on the console: the
//               console's colours within 2 of the console model's, 4x fewer off than the default's); an explicit
//               WL_GXSOFT_CLIP in the environment wins
//   --no-xf-light  a colour affine in one input (a light's dot product) made by the processor, not
//               lit by GX's transform unit (WlNv2aGxConfig.no_xf_light)
//   --xf-safe   the transform unit's flush strip before every primitive that follows raster state, not only
//               after a token, a copy or a draw-done (the runtime's switch "gxxfsafe", gx_direct.h)
//   --ci-mip-linear  a mipmapped colour-indexed texture's levels blended when its filter asks (the runtime's
//               switch "gxcimiplin", platform.h's wl_gx_min_filter_legal; the SDK refuses it)
//   --no-xf-skin  a skinned model's d0 made by the processor, not lit by GX from the normal its lit
//               fused form sends (WlNv2aGxConfig.no_xf_skin)
//   --no-prefetch  no dcbt ahead of the guest's vertex data and push buffer (wl_nv2a_set_prefetch; a
//               PowerPC build's only)
//   --psh-drops  a line for each draw whose pixel program drops a bound texture (the textures seen's
//               "program dropped"): its frame, the stages' texture modes, the combiners' hash, why
//   --depth-check  each perspective draw's fitted depth against its program's: a line for each draw
//               beyond 8 of the depth's steps (each draw with -v), and a summary
//   --no-fused  the processor's vertices made the general way, never by a program's fused batch
//               (WlNv2aGxConfig.no_fused)
//   --no-fused-xf  a draw whose position is GX's transform unit's made the general way, not by the
//               program's fused form for it ("x" in a form; WlNv2aGxConfig.no_fused_xf)
//   --fused-forms  the forms of the draws whose batches could run fused, each with the program's hash
//               and the vertices made, the most first, as xbox/tools/xbox_vsh_codegen.c's --fused file
//               takes them (a line a form; "fused" after those that ran fused)
//   --cpu-transform  every vertex through the program on the processor (GX's transform unit not
//               used for the draws whose outputs are affine), to the bit as before it
//   --bench N   the capture replayed N times through the GX backend alone (no software GX, no
//               recorder): the processor's part of the frames, timed (the best run and the mean,
//               a frame), and the best run's parts: the model's (pusher, puller, 3D state), the
//               backend's draws, its clears and frames, the memory records put in. The guest memory
//               is kept from one run to the next (through wl_nv2a_replay_stream), as a title's is
//               from one frame to the next: a later run's records change (and --watch sees stored
//               to) only what differs, not every block the capture holds
//   --model-only  with --bench: the backend's calls do nothing (the model's work alone, as
//               tools/qemu_icount.py counts the pusher's instructions without the draws')
//   --xf-programs  with --bench: the draws and vertices of each way (wl_nv2a_gx_last_xf) by
//               vertex program (its hash), the most vertices first (each draw's program hashed:
//               not for timing)
//   --stream    the replay through wl_nv2a_replay_stream, as the runtime's capture bench makes it
//   --png-alpha the frames and EFB pictures written with the EFB's destination alpha (else opaque,
//               as a screen shows them; --gx-textures keeps the maps' alpha either way)
//   --stencil-sw  the NV2A's stencil kept in software over the EFB (xbox/gpu/nv2a_stencil.h) and
//               asked by the software GX for each pixel of a draw: the reference picture of what
//               the stencil does, which GX has not (a summary line of the pixels tested, rejected
//               and changed)
//   --survey    which of the NV2A's features the capture's draws use that GX takes approximately
//               (the combiners' blues to alpha and muxes, the texture stages' modes, alpha kill,
//               signed channels and LOD bias, blend equations and constant factors, psh's
//               approximations and refusals): how many draws, and the first of each
//               (xbox/runtime/bench.h): the capture read a piece at a time (of an odd size, so records
//               straddle the pieces), into a guest memory given as the caller's, written a 4 KB
//               piece at a time where it differs; the output is the same as without
#define _POSIX_C_SOURCE 200809L // setenv (the set-up's environment)
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "wl/base/endian.h"
#include "wl/base/runswitch.h"
#include "wl/codec/gx_tex.h"
#include "wl/gxsoft/gxsoft.h"
#include "xbox/gpu/nv2a_clip.h"
#include "wl/gxtex/gxtex.h"
#include "wl/platform/gx_target.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/host/gx_fifo_check_host.h"
#include "wl/platform/host/gx_host.h"
#include "wl/platform/host/gx_renderer_host.h"
#include "wl/platform/host/tev_host.h"
#include "wl/platform/platform.h"
#include "wl/platform/xfb.h"
#include "xbox/gpu/nv2a_flight.h"
#include "xbox/gpu/nv2a_geocheck.h"
#include "xbox/gpu/nv2a_capture.h"
#include "xbox/gpu/nv2a_fallback.h"
#include "xbox/gpu/nv2a_gx.h"
#include "xbox/gpu/nv2a_pipeline.h"
#include "xbox/gpu/nv2a_record.h"
#include "xbox/gpu/nv2a_stencil.h"

enum { BACKENDS = 2, EFB_AFTER_MAX = 64 };

typedef struct Tee {
    WlNv2aBackend b[BACKENDS];
    unsigned count;
} Tee;

static FILE *g_programs;
static bool g_xf_programs;
static unsigned g_bench;
static bool g_model_only;
static bool g_stream;
static bool g_tex_time; // --tex-time

// a title's vertex programs compiled ahead of time, when a build of this tool links them (the C
// wl_add_xbox_title generates, vsh_natives.c; weak: WiiLibs' own build has none): the GX backend
// runs them, the recorder's digest stays the interpreter's
extern const WlXboxVshNative *wl_xb_title_vsh_natives(unsigned long *count) __attribute__((weak));

// the GX backend's settings: main's (--textures-mb, --watch) and the compiled programs
static WlNv2aGxConfig g_gcfg;

static const WlNv2aGxConfig *gx_config(void) {
    if (wl_xb_title_vsh_natives != NULL) {
        g_gcfg.natives = wl_xb_title_vsh_natives(&g_gcfg.native_count);
        fprintf(stderr, "%lu vertex programs compiled ahead of time\n", g_gcfg.native_count);
    }
    return &g_gcfg;
}
static unsigned long g_program_hashes[1024];
static unsigned g_program_count;
static unsigned g_verbosity;
// --survey: each feature's name, its draws and the first of them
enum { SURVEY_MAX = 96 };
static bool g_survey;
static struct {
    char name[96];
    uint32_t draws, first;
} g_features[SURVEY_MAX];
static unsigned g_feature_count;
// --fused-forms: each form seen, its vertices
enum { FUSED_FORMS_MAX = 256 };
static bool g_fused_forms;
static struct {
    unsigned long hash;
    WlXboxVshFusedKey key;
    unsigned long vertices;
    bool fused;
} g_forms[FUSED_FORMS_MAX];
static unsigned g_form_count;
static const char *g_png_dir;
static unsigned g_png_count;
static WlNv2aRecorder g_recorder;
static WlNv2aGx *g_gx;
static uint32_t g_backend_draws;
// --depth-check: each perspective draw's fitted depth against its program's (WlNv2aGxDepthCheck), a
// line for each draw beyond DEPTH_CHECK_STEPS of the depth's 24-bit steps (each with -v), a summary
#define DEPTH_CHECK_STEPS 8.0f
static bool g_depth_check;
static bool g_psh_drops;
static uint32_t g_psh_dropped;
static uint32_t g_depth_checked, g_depth_beyond, g_depth_nearer_draws, g_depth_clamped_draws;
static float g_depth_worst_nearer;
// the write watch over the replay's guest memory (--watch): each page's epoch of its last block
static uint32_t *g_page_epoch;
static uint32_t g_epoch = 1, g_page_count;
static struct {
    uint32_t draw;
    const char *dir;
} g_efb_after[EFB_AFTER_MAX];
static unsigned g_efb_after_count;
static uint32_t g_gx_dump[EFB_AFTER_MAX];
static unsigned g_gx_dump_count;
static bool g_gx_dump_all;
static bool g_gx_scan;
static unsigned long g_gx_scan_issues, g_gx_scan_vertices, g_gx_scan_gaps, g_gx_scan_gap_vertices;
static const char *g_gx_textures_dir;
static uint32_t g_gx_primitives;
static uint32_t g_psh_dump[EFB_AFTER_MAX];
static unsigned g_psh_dump_count;

// a vertex program not met before, written out
static void program_seen(const WlNv2aKelvin *k) {
    const uint32_t *words;
    unsigned long count, hash, i;

    if (g_programs == NULL || !wl_nv2a_program_mode(k)) {
        return;
    }
    wl_nv2a_program(k, &words, &count);
    if (count == 0) {
        return;
    }
    hash = wl_xbox_vsh_hash(words, count);
    for (i = 0; i < g_program_count; i++) {
        if (g_program_hashes[i] == hash) {
            return;
        }
    }
    if (g_program_count < sizeof g_program_hashes / sizeof g_program_hashes[0]) {
        g_program_hashes[g_program_count++] = hash;
    }
    fprintf(g_programs, "/* program %u: %lu instructions, hash %08lx */\n\t0x%08lX,\n", g_program_count - 1, count,
            hash, (count << 16) | 0x2078ul);
    for (i = 0; i < count; i++) {
        fprintf(g_programs, "\t0x%08X, 0x%08X, 0x%08X, 0x%08X,\n", (unsigned)words[4 * i], (unsigned)words[4 * i + 1],
                (unsigned)words[4 * i + 2], (unsigned)words[4 * i + 3]);
    }
}

// a picture of the screen or the EFB: opaque, as a screen shows it (the EFB's destination alpha,
// which blending reads, is not the picture), unless --png-alpha keeps it
static bool g_png_alpha;

static bool png_write_as(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h, bool opaque) {
    uint8_t *png = NULL, *copy = NULL;
    size_t len = 0, bytes = (size_t)w * h * 4u, i;
    FILE *f;
    bool ok;
    WlResult encoded;

    if (opaque && !g_png_alpha) {
        copy = malloc(bytes);
        if (copy == NULL) {
            fprintf(stderr, "png: no memory for %s\n", path);
            return false;
        }
        memcpy(copy, rgba, bytes);
        for (i = 3; i < bytes; i += 4) {
            copy[i] = 0xFF;
        }
        rgba = copy;
    }
    encoded = wl_png_encode(rgba, w, h, &png, &len);
    free(copy);
    if (encoded != WL_OK) {
        fprintf(stderr, "png: cannot encode %s\n", path);
        return false;
    }
    f = fopen(path, "wb");
    ok = f != NULL && fwrite(png, 1, len, f) == len;
    if (!ok) {
        fprintf(stderr, "png: cannot write %s\n", path);
    }
    if (f != NULL) {
        fclose(f);
    }
    free(png);
    return ok;
}

static bool png_write(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    return png_write_as(path, rgba, w, h, true);
}

// --stencil-sw: the NV2A's stencil kept in software over the EFB and asked by the software GX for
// each pixel (xbox/gpu/nv2a_stencil.h): the reference picture of what the stencil does
static bool g_stencil_sw;
static bool g_fresh_backend; // --fresh-backend
static WlNv2aStencilSw g_stencil;

static bool stencil_test(void *user, uint32_t x, uint32_t y) {
    return wl_nv2a_stencil_sw_test(user, x, y);
}

static void stencil_result(void *user, uint32_t x, uint32_t y, bool z_passed) {
    wl_nv2a_stencil_sw_result(user, x, y, z_passed);
}

static void tee_clear(void *user, const WlNv2aKelvin *k, uint32_t flags) {
    Tee *t = user;
    unsigned i;

    if (g_stencil_sw && (flags & WL_NV2A_CLEAR_STENCIL)) {
        wl_nv2a_stencil_sw_clear(&g_stencil, k);
    }

    for (i = 0; i < t->count; i++) {
        t->b[i].clear(t->b[i].user, k, flags);
    }
}

static void survey_count(const char *name) {
    unsigned i;

    for (i = 0; i < g_feature_count; i++) {
        if (strcmp(g_features[i].name, name) == 0) {
            g_features[i].draws++;
            return;
        }
    }
    if (g_feature_count < SURVEY_MAX) {
        snprintf(g_features[g_feature_count].name, sizeof g_features[0].name, "%s", name);
        g_features[g_feature_count].draws = 1;
        g_features[g_feature_count++].first = g_backend_draws;
    }
}

// what of a draw's state GX takes approximately, counted by name
static void survey_draw(const WlNv2aKelvin *k) {
    static const char *const equations[] = {"add", "min", "max", "?", "subtract", "reverse subtract"};
    uint32_t words[WL_XBOX_PSH_WORDS];
    char name[96];
    unsigned stage, count;

    wl_nv2a_psh_words(k, words);
    count = words[WL_XBOX_PSH_COMBINER_COUNT] & 0xffu;
    for (stage = 0; stage < count && stage < 8; stage++) {
        uint32_t rgb = words[WL_XBOX_PSH_RGB_OUTPUTS0 + stage],
                 alpha = words[WL_XBOX_PSH_ALPHA_OUTPUTS0 + stage];

        if (rgb & 0xc0000u) {
            survey_count("combiners: a blue to alpha");
        }
        if ((rgb | alpha) & 0x4000u) {
            survey_count(words[WL_XBOX_PSH_COMBINER_COUNT] & 0x100u ? "combiners: a mux by the top bit"
                                                                   : "combiners: a mux by the low bit");
        }
    }
    for (stage = 0; stage < 4; stage++) {
        uint32_t mode = wl_nv2a_stage_program(k, stage), base = WL_NV2A_K_TEXTURE_STRIDE * stage;
        uint32_t filter = wl_nv2a_k(k, WL_NV2A_K_SET_TEXTURE_FILTER + base),
                 control0 = wl_nv2a_k(k, WL_NV2A_K_SET_TEXTURE_CONTROL0 + base);

        if (mode == WL_NV2A_STAGE_NONE) {
            continue;
        }
        if (mode > WL_NV2A_STAGE_CUBE_MAP) {
            snprintf(name, sizeof name, "texture stage mode %02x", (unsigned)mode);
            survey_count(name);
        }
        if (control0 & 4u) {
            survey_count("texture: alpha kill");
        }
        if (filter >> 28) {
            snprintf(name, sizeof name, "texture: signed channels %x", (unsigned)(filter >> 28));
            survey_count(name);
        }
        if (filter & 0x1fffu) {
            survey_count("texture: a LOD bias");
        }
    }
    if (wl_nv2a_k(k, WL_NV2A_K_SET_BLEND_ENABLE)) {
        uint32_t equation = wl_nv2a_k(k, WL_NV2A_K_SET_BLEND_EQUATION);
        uint32_t factors[2] = {wl_nv2a_k(k, WL_NV2A_K_SET_BLEND_FUNC_SFACTOR),
                               wl_nv2a_k(k, WL_NV2A_K_SET_BLEND_FUNC_DFACTOR)};
        unsigned side;

        if (equation != WL_NV2A_BLEND_EQ_ADD) {
            if (equation >= WL_NV2A_BLEND_EQ_ADD && equation <= WL_NV2A_BLEND_EQ_REVERSE_SUBTRACT) {
                snprintf(name, sizeof name, "blend: %s", equations[equation - WL_NV2A_BLEND_EQ_ADD]);
            } else {
                snprintf(name, sizeof name, "blend: equation %04x", (unsigned)equation);
            }
            survey_count(name);
        }
        for (side = 0; side < 2; side++) {
            if (factors[side] >= WL_NV2A_BLEND_CONSTANT_COLOR &&
                factors[side] <= WL_NV2A_BLEND_ONE_MINUS_CONSTANT_ALPHA) {
                snprintf(name, sizeof name, "blend: a constant factor %04x/%04x, colour %08x",
                         (unsigned)factors[0], (unsigned)factors[1],
                         (unsigned)wl_nv2a_k(k, WL_NV2A_K_SET_BLEND_COLOR));
                survey_count(name);
                break;
            }
        }
    }
    if (g_gx != NULL) {
        bool used;
        const WlXboxPshProgram *program = wl_nv2a_gx_last_program(g_gx, &used);

        if (program != NULL && !used) {
            snprintf(name, sizeof name, "psh: beyond GX (%s)", program->reason ? program->reason : "?");
            survey_count(name);
        } else if (program != NULL && program->approximate) {
            snprintf(name, sizeof name, "psh: approximated (%s)",
                     program->approximation ? program->approximation : "?");
            survey_count(name);
        }
    }
}

// --depth-check's line for the last draw (its program's hash, its fit, how far the fit strayed in
// steps, and the blending and depth writes that tell an effect)
static void depth_check_note(const WlNv2aKelvin *k) {
    WlNv2aGxDepthCheck c;
    float a, b, nearer, farther;
    unsigned long hash = 0;
    const uint32_t *words;
    unsigned long count;

    if (!wl_nv2a_gx_last_depth_check(g_gx, &c)) {
        return;
    }
    if (wl_nv2a_program_mode(k)) {
        wl_nv2a_program(k, &words, &count);
        hash = count != 0 ? wl_xbox_vsh_hash(words, count) : 0;
    }
    if (!wl_nv2a_gx_last_projection(g_gx, &a, &b, NULL)) {
        g_depth_clamped_draws += c.clamped != 0;
        if (c.clamped != 0 || g_verbosity != 0) {
            printf("  depth check: draw %u vsh %08lx, screen space, %u vertices, %u clamped to the depth range; "
                   "blend %u zwrite %u ztest %u\n",
                   (unsigned)g_backend_draws, hash, (unsigned)c.checked, (unsigned)c.clamped,
                   (unsigned)wl_nv2a_k(k, WL_NV2A_K_SET_BLEND_ENABLE), (unsigned)wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_MASK),
                   (unsigned)wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_TEST_ENABLE));
        }
        return;
    }
    nearer = c.nearer * 16777216.0f;
    farther = c.farther * 16777216.0f;
    g_depth_checked++;
    g_depth_worst_nearer = nearer > g_depth_worst_nearer ? nearer : g_depth_worst_nearer;
    if (nearer > DEPTH_CHECK_STEPS) {
        g_depth_nearer_draws++;
    }
    if (nearer <= DEPTH_CHECK_STEPS && farther <= DEPTH_CHECK_STEPS && g_verbosity == 0) {
        return;
    }
    g_depth_beyond += nearer > DEPTH_CHECK_STEPS || farther > DEPTH_CHECK_STEPS;
    printf("  depth check: draw %u vsh %08lx, %u vertices, fit %s%s %.9g + %.9g / w: nearer %.0f steps, farther %.0f "
           "steps; in w nearer %.3g, farther %.3g (worst at w %.4g); blend %u zwrite %u ztest %u\n",
           (unsigned)g_backend_draws, hash, (unsigned)c.checked, c.made ? "made" : "kept", c.narrow ? " (narrow)" : "",
           (double)a, (double)b, (double)nearer, (double)farther, (double)c.nearer_w, (double)c.farther_w,
           (double)c.worst_w, (unsigned)wl_nv2a_k(k, WL_NV2A_K_SET_BLEND_ENABLE),
           (unsigned)wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_MASK), (unsigned)wl_nv2a_k(k, WL_NV2A_K_SET_DEPTH_TEST_ENABLE));
}

static uint32_t tee_draw(void *user, const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    Tee *t = user;
    uint32_t pixels = 0;
    unsigned i;

    program_seen(k);
    if (g_stencil_sw) {
        wl_nv2a_stencil_sw_draw(&g_stencil, k);
    }
    for (i = 0; i < t->count; i++) {
        pixels = t->b[i].draw(t->b[i].user, k, draw);
    }
    // (the backend's own quads, clears and copies are not the draw's: no test for them)
    if (g_stencil_sw && g_stencil.on && g_verbosity != 0) {
        static uint64_t rejected, written;

        if (g_stencil.rejected != rejected || g_stencil.written != written) {
            printf("    stencil: %llu pixels rejected, %llu changed\n", (unsigned long long)(g_stencil.rejected - rejected),
                   (unsigned long long)(g_stencil.written - written));
        }
        rejected = g_stencil.rejected;
        written = g_stencil.written;
    }
    g_stencil.on = false;
    if (g_survey) {
        survey_draw(k);
    }
    for (i = 0; i < g_psh_dump_count; i++) {
        if (g_psh_dump[i] == g_backend_draws) {
            uint32_t words[WL_XBOX_PSH_WORDS];
            unsigned w;

            wl_nv2a_psh_words(k, words);
            printf("    psh dump (draw %u, stage programs %08x):", (unsigned)g_backend_draws,
                   (unsigned)wl_nv2a_k(k, WL_NV2A_K_SET_SHADER_STAGE_PROGRAM));
            for (w = 0; w < WL_XBOX_PSH_WORDS; w++) {
                printf("%s%08x", w % 8u == 0 ? "\n      " : " ", (unsigned)words[w]);
            }
            printf("\n");
            if (g_gx != NULL) {
                bool used;
                const WlXboxPshProgram *program = wl_nv2a_gx_last_program(g_gx, &used);

                if (program != NULL) {
                    unsigned n;

                    printf("      used %u, %u stages, reason %s, approximation %s\n", (unsigned)used,
                           (unsigned)program->tev.stage_count, program->reason ? program->reason : "-",
                           program->approximation ? program->approximation : "-");
                    for (n = 0; n < program->tev.stage_count; n++) {
                        const WlTevStage *st = &program->tev.stages[n];

                        printf("        %u: tc %d map %d ch %d swap %u/%u k %02x/%02x | c %d %d %d %d op %u b %u s %u -> %u | "
                               "a %d %d %d %d op %u b %u s %u -> %u\n",
                               n, st->texcoord == 0xFF ? -1 : st->texcoord, st->texmap == 0xFF ? -1 : st->texmap,
                               st->channel == 0xFF ? -1 : st->channel, (unsigned)st->ras_swap, (unsigned)st->tex_swap,
                               (unsigned)st->kcsel, (unsigned)st->kasel, st->color.in[0], st->color.in[1],
                               st->color.in[2], st->color.in[3], (unsigned)st->color.op, (unsigned)st->color.bias,
                               (unsigned)st->color.scale, (unsigned)st->color.dest, st->alpha.in[0], st->alpha.in[1],
                               st->alpha.in[2], st->alpha.in[3], (unsigned)st->alpha.op, (unsigned)st->alpha.bias,
                               (unsigned)st->alpha.scale, (unsigned)st->alpha.dest);
                    }
                }
            }
        }
    }
    if (g_gx != NULL && g_verbosity != 0) {
        bool used, shared;
        const WlXboxPshProgram *program = wl_nv2a_gx_last_program(g_gx, &used);
        float a, b;

        if (wl_nv2a_gx_last_projection(g_gx, &a, &b, &shared)) {
            printf("    projection: depth %.9g + %.9g / w%s\n", (double)a, (double)b,
                   shared ? " (the fit kept for its transform)" : "");
        }

        if (program != NULL && !used) {
            printf("    psh: beyond GX (%s): texture 0 times the colour\n",
                   program->reason != NULL ? program->reason : "?");
        } else if (program != NULL && program->approximate) {
            printf("    psh: %u stages, approximated (%s)\n", (unsigned)program->tev.stage_count,
                   program->approximation != NULL ? program->approximation : "?");
        }
    }
    if (g_gx != NULL) {
        for (i = 0; i < g_efb_after_count; i++) {
            if (g_efb_after[i].draw == g_backend_draws) {
                char path[1024];
                const uint8_t *efb = wl_gxsoft_efb();

                snprintf(path, sizeof path, "%s/efb_after_%u.png", g_efb_after[i].dir, (unsigned)g_backend_draws);
                if (efb != NULL && png_write(path, efb, WL_GXSOFT_EFB_WIDTH, WL_GXSOFT_EFB_HEIGHT)) {
                    printf("  efb after draw %u -> %s\n", (unsigned)g_backend_draws, path);
                }
            }
        }
    }
    if (g_gx != NULL && g_depth_check) {
        depth_check_note(k);
    }
    if (g_gx != NULL && g_psh_drops) {
        // (a draw the textures seen count as a program that dropped a bound texture: its frame, the
        // stages' modes, the combiners' hash and the approximation)
        WlNv2aGxStats gs;

        wl_nv2a_gx_stats(g_gx, &gs);
        if (gs.seen[WL_NV2A_GX_SEEN_DROPPED] != g_psh_dropped) {
            uint32_t words[WL_XBOX_PSH_WORDS], h = 2166136261u;
            bool used;
            const WlXboxPshProgram *program = wl_nv2a_gx_last_program(g_gx, &used);
            unsigned w;

            g_psh_dropped = gs.seen[WL_NV2A_GX_SEEN_DROPPED];
            wl_nv2a_psh_words(k, words);
            for (w = 0; w < WL_XBOX_PSH_WORDS; w++) {
                h = (h ^ words[w]) * 16777619u;
            }
            printf("    psh drop: draw %u frame %u modes %08x program %08x stages %u maps %x (%s)\n", (unsigned)g_backend_draws,
                   g_png_count, (unsigned)wl_nv2a_k(k, WL_NV2A_K_SET_SHADER_STAGE_PROGRAM), (unsigned)h,
                   program != NULL ? (unsigned)program->tev.stage_count : 0u,
                   program != NULL && used ? (unsigned)(wl_tev_texmaps_used(&program->tev) & 0xFu) : 1u,
                   program == NULL ? "none" : !used ? "beyond GX" : program->approximation ? program->approximation : "-");
        }
    }
    g_backend_draws++;
    return pixels;
}

static void tee_frame(void *user, const WlNv2aKelvin *k) {
    Tee *t = user;
    unsigned i;

    for (i = 0; i < t->count; i++) {
        t->b[i].frame_done(t->b[i].user, k);
    }
}

static void tee_flip(void *user, const WlNv2aKelvin *k, uint32_t phys) {
    Tee *t = user;
    unsigned i;

    for (i = 0; i < t->count; i++) {
        t->b[i].flip(t->b[i].user, k, phys);
    }
}

// the capture's backend state to each backend that keeps one (the GX backend's; --fresh-backend: none)
static bool tee_state_load(void *user, const void *data, uint32_t bytes) {
    Tee *t = user;
    bool taken = false;
    unsigned i;

    for (i = 0; i < t->count && !g_fresh_backend; i++) {
        if (t->b[i].state_load != NULL && t->b[i].state_load(t->b[i].user, data, bytes)) {
            taken = true;
        }
    }
    return taken;
}

static void print_line(void *user, const char *line) {
    (void)user;
    printf("  %s\n", line);
}

// a frame GX showed (the software GX's display copy)
static void on_gx_frame(void *user, const uint8_t *rgba, uint32_t w, uint32_t h) {
    char path[1024];

    (void)user;
    if (g_png_dir == NULL) {
        return;
    }
    snprintf(path, sizeof path, "%s/frame_%04u.png", g_png_dir, g_png_count++);
    if (png_write(path, rgba, w, h)) {
        printf("  frame %u (GX, %ux%u) -> %s\n", g_png_count - 1, (unsigned)w, (unsigned)h, path);
    }
}

// --png-tv: the frames the TV shows (the modelled XFB, decoded)
static const char *g_tv_dir;
static unsigned g_tv_count;
static WlGxSoftDisplayCopy g_tv_copy;
static bool g_wide;
static bool g_gxsoft_float; // --gxsoft-float

static void on_gx_tv(void *user, const uint8_t *yuyv, uint32_t w, uint32_t lines) {
    char path[1024];
    uint8_t *rgba = malloc((size_t)w * lines * 4u);
    uint32_t y;

    (void)user;
    if (rgba == NULL) {
        return;
    }
    for (y = 0; y < lines; y++) {
        wl_xfb_decode_line(yuyv + (size_t)y * w * 2u, w, rgba + (size_t)y * w * 4u, 4u, false);
    }
    snprintf(path, sizeof path, "%s/frame_%04u.png", g_tv_dir, g_tv_count++);
    if (png_write(path, rgba, w, lines)) {
        printf("  frame %u (TV: the XFB, %ux%u) -> %s\n", g_tv_count - 1, (unsigned)w, (unsigned)lines, path);
    }
    free(rgba);
}

// --tv-filter A,B,C,D,E,F,G
static bool tv_filter(const char *text) {
    unsigned v[7], i;
    if (sscanf(text, "%u,%u,%u,%u,%u,%u,%u", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]) != 7) {
        return false;
    }
    for (i = 0; i < 7u; i++) {
        if (v[i] > 63u) {
            return false;
        }
        g_tv_copy.vfilter[i] = (uint8_t)v[i];
    }
    return true;
}

// what a GX primitive covered and wrote
static void on_gx_draw(void *user, const WlGxSoftDraw *d) {
    unsigned bit;

    (void)user;
    if (g_verbosity == 0) {
        return;
    }
    printf("    gx %u: %u triangles (%u culled, %u clipped), %u pixels, %u written", (unsigned)d->index,
           (unsigned)d->triangles, (unsigned)d->culled, (unsigned)d->clipped, (unsigned)d->pixels,
           (unsigned)d->written);
    if (d->z_failed != 0 || d->alpha_failed != 0) {
        printf(" (%u failed z, %u failed alpha)", (unsigned)d->z_failed, (unsigned)d->alpha_failed);
    }
    if (d->written != 0) {
        printf(" in (%.0f, %.0f)-(%.0f, %.0f)", (double)d->x0, (double)d->y0, (double)d->x1, (double)d->y1);
    }
    if (d->straddling != 0) {
        printf("; %u across w 0 with colours that differ (HW2 errata 1.2)", (unsigned)d->straddling);
    }
    for (bit = 0; bit < WL_GXSOFT_ISSUES; bit++) {
        if (d->issues & (1u << bit)) {
            printf("; %s", wl_gxsoft_issue_name(bit));
        }
    }
    printf("\n");
}

// a vertex's position through the position matrix and the projection, as GX's transform unit
// takes it: clip coordinates and the window's (the viewport after the divide by w)
static void gx_vertex_clip(const WlHostGxDirect *st, const WlGxDirectVertex *v, float clip[4], float window[3]) {
    float p[3];
    unsigned r;

    for (r = 0; r < 3; r++) {
        p[r] = st->position_matrix_set ? st->position_matrix[r][0] * v->position[0] +
                                             st->position_matrix[r][1] * v->position[1] +
                                             st->position_matrix[r][2] * v->position[2] + st->position_matrix[r][3]
                                       : v->position[r];
    }
    for (r = 0; r < 4; r++) {
        clip[r] = st->projection[r][0] * p[0] + st->projection[r][1] * p[1] + st->projection[r][2] * p[2] +
                  st->projection[r][3];
    }
    if (st->orthographic) {
        clip[3] = 1.0f;
    }
    window[0] = st->viewport[0] + st->viewport[2] * 0.5f * (1.0f + clip[0] / clip[3]);
    window[1] = st->viewport[1] + st->viewport[3] * 0.5f * (1.0f - clip[1] / clip[3]);
    window[2] = clip[2] / clip[3];
}

// a float GX may not take as it is: not finite, denormal, or huge
static const char *gx_float_issue(float f) {
    uint32_t bits;

    memcpy(&bits, &f, 4);
    if ((bits & 0x7F800000u) == 0x7F800000u) {
        return (bits & 0x007FFFFFu) ? "nan" : "inf";
    }
    if ((bits & 0x7F800000u) == 0 && (bits & 0x007FFFFFu) != 0) {
        return "denormal";
    }
    if (fabsf(f) > 1.0e7f) {
        return "huge";
    }
    return NULL;
}

// the first of a vertex's floats GX is sent that it may not take: the position, the normal when
// lit, the coordinates
static const char *gx_vertex_issue(const WlHostGxDirect *st, const WlGxDirectVertex *v) {
    const char *issue = NULL;
    unsigned n;

    for (n = 0; n < 3 && issue == NULL; n++) {
        issue = gx_float_issue(v->position[n]);
        if (issue == NULL && st->layout.lit) {
            issue = gx_float_issue(v->normal[n]);
        }
    }
    for (n = 0; n < 8 && issue == NULL; n++) {
        if ((st->layout.texcoords | st->layout.texcoords_projected) & (1u << n)) {
            issue = gx_float_issue(v->texcoord[n][0]);
            if (issue == NULL) {
                issue = gx_float_issue(v->texcoord[n][1]);
            }
            if (issue == NULL && (st->layout.texcoords_projected & (1u << n))) {
                issue = gx_float_issue(v->texcoord_q[n]);
            }
        }
    }
    return issue;
}

// every vertex of a primitive: what GX is sent, its position's bits, and where it lands
static void gx_vertices_dump(const WlHostGxDirect *st, const WlGxDirectVertex *v, uint32_t count) {
    uint32_t i, r;
    unsigned n;

    if (st->position_matrix_set) {
        printf("      position matrix:");
        for (r = 0; r < 3; r++) {
            printf(" [%g %g %g %g]", (double)st->position_matrix[r][0], (double)st->position_matrix[r][1],
                   (double)st->position_matrix[r][2], (double)st->position_matrix[r][3]);
        }
        printf("\n");
    }
    for (n = 0; n < 8; n++) {
        if (st->texgen[n].set) {
            printf("      texgen %u: source %u [%g %g %g %g] [%g %g %g %g]\n", n, (unsigned)st->texgen[n].source,
                   (double)st->texgen[n].m[0][0], (double)st->texgen[n].m[0][1], (double)st->texgen[n].m[0][2],
                   (double)st->texgen[n].m[0][3], (double)st->texgen[n].m[1][0], (double)st->texgen[n].m[1][1],
                   (double)st->texgen[n].m[1][2], (double)st->texgen[n].m[1][3]);
        }
    }
    for (i = 0; i < count; i++) {
        float clip[4], window[3];
        uint32_t bits[3];
        const char *issue = gx_vertex_issue(st, &v[i]);

        gx_vertex_clip(st, &v[i], clip, window);
        memcpy(bits, v[i].position, sizeof bits);
        printf("      v%u: (%.9g, %.9g, %.9g) [%08x %08x %08x] c0 %02x%02x%02x%02x", (unsigned)i,
               (double)v[i].position[0], (double)v[i].position[1], (double)v[i].position[2], (unsigned)bits[0],
               (unsigned)bits[1], (unsigned)bits[2], v[i].color[0][0], v[i].color[0][1], v[i].color[0][2],
               v[i].color[0][3]);
        for (n = 0; n < 8; n++) {
            if (st->layout.texcoords & (1u << n)) {
                printf(" t%u (%.6g, %.6g)", n, (double)v[i].texcoord[n][0], (double)v[i].texcoord[n][1]);
            }
        }
        printf(" | clip (%.6g %.6g %.6g %.6g) window (%.6g, %.6g, %.6g)%s%s\n", (double)clip[0], (double)clip[1],
               (double)clip[2], (double)clip[3], (double)window[0], (double)window[1], (double)window[2],
               issue != NULL ? " ISSUE " : "", issue != NULL ? issue : "");
    }
}

// a primitive's vertices checked for floats GX may not take and for positions at or near the
// eye's plane (w at or below 0, or under 1e-4): a line for each primitive that has any
static void gx_vertices_scan(const WlHostGxDirect *st, const WlGxDirectVertex *v, uint32_t count, uint32_t index) {
    uint32_t i, issues = 0, behind = 0, near = 0, first = UINT32_MAX;
    float most = 0.0f;
    const char *what = NULL;

    for (i = 0; i < count; i++) {
        float clip[4], window[3];
        const char *issue = gx_vertex_issue(st, &v[i]);

        gx_vertex_clip(st, &v[i], clip, window);
        if (issue != NULL) {
            issues++;
            what = what != NULL ? what : issue;
            first = first < i ? first : i;
        }
        if (clip[3] <= 0.0f) {
            behind++;
        } else if (clip[3] < 1.0e-4f) {
            near++;
        }
        if (clip[3] > 0.0f && fabsf(window[0]) > most) {
            most = fabsf(window[0]);
        }
        if (clip[3] > 0.0f && fabsf(window[1]) > most) {
            most = fabsf(window[1]);
        }
    }
    if (issues != 0 || near != 0 || most > 1.0e5f) {
        printf("    gx %u scan: %u vertices, %u with a float GX may not take (%s, first v%u), %u behind the eye, %u "
               "within 1e-4 of it, window coordinates up to %g\n",
               (unsigned)index, (unsigned)count, (unsigned)issues, what != NULL ? what : "-",
               (unsigned)(first == UINT32_MAX ? 0 : first), (unsigned)behind, (unsigned)near, (double)most);
    }
    g_gx_scan_issues += issues;
    g_gx_scan_vertices += count;
    // (a layout whose coordinates leave a gap: TEX0, TEX2 and TEX3, which the console's direct
    // layer sends in the descriptor's first slots)
    if ((st->layout.texcoords & (st->layout.texcoords + 1u)) != 0) {
        g_gx_scan_gaps++;
        g_gx_scan_gap_vertices += count;
    }
}

// GX's primitive as it is handed over (the host's direct layer hook, before it is drawn)
static void on_gx_primitive(void *user, WlGxDirectPrim prim, const WlGxDirectVertex *v, uint32_t count) {
    const WlHostGxDirect *st = wl_host_gx_direct();
    const WlTevProgram *tev = wl_host_tev_last();
    uint32_t index = g_gx_primitives++, i;
    unsigned d, n;
    bool dump = false;

    (void)user;
    if (g_gx_scan) {
        gx_vertices_scan(st, v, count, index);
    }
    for (d = 0; d < g_gx_dump_count; d++) {
        dump = dump || g_gx_dump[d] == index;
    }
    if (!dump) {
        return;
    }
    printf("    gx %u dump: primitive %u, %u vertices; layout colours %u texcoords %02x (s-only %02x)\n", (unsigned)index,
           (unsigned)prim, (unsigned)count, (unsigned)st->layout.colors, (unsigned)st->layout.texcoords,
           (unsigned)st->layout.texcoord_s);
    printf("      projection %s:", st->orthographic ? "orthographic" : "perspective");
    for (i = 0; i < 4; i++) {
        printf(" [%g %g %g %g]", (double)st->projection[i][0], (double)st->projection[i][1],
               (double)st->projection[i][2], (double)st->projection[i][3]);
    }
    printf("\n      viewport %g %g %g %g, scissor %u %u %u %u, cull %u, blend %u %u %u, z %u/%u/%u early %u, alpha %u %u, "
           "update %u %u\n",
           (double)st->viewport[0], (double)st->viewport[1], (double)st->viewport[2], (double)st->viewport[3],
           (unsigned)st->scissor[0], (unsigned)st->scissor[1], (unsigned)st->scissor[2], (unsigned)st->scissor[3],
           (unsigned)st->cull, (unsigned)st->blend_mode, (unsigned)st->blend_source, (unsigned)st->blend_destination,
           (unsigned)st->z_test, (unsigned)st->z_func, (unsigned)st->z_write, (unsigned)st->z_early,
           (unsigned)st->alpha_func, (unsigned)st->alpha_ref, (unsigned)st->color_update, (unsigned)st->alpha_update);
    for (n = 0; n < 8; n++) {
        if (st->map_kind[n] == WL_HOST_GX_MAP_TEXTURE) {
            const WlGxTexObj *t = &st->map_objects[n];

            if (g_gx_textures_dir != NULL && t->format != WL_GX_TEX_C4 && t->format != WL_GX_TEX_C8) {
                const void *image = wl_host_gx_tex_image(t);
                uint8_t *rgba = malloc((size_t)t->width * t->height * 4u);
                size_t bytes = wl_gxc_tex_bytes((WlGxcFormat)t->format, t->width, t->height);
                char path[1024];

                if (image != NULL && rgba != NULL &&
                    wl_gxc_decode((WlGxcFormat)t->format, image, bytes, t->width, t->height, rgba) != 0) {
                    snprintf(path, sizeof path, "%s/gx_%u_map_%u.png", g_gx_textures_dir, (unsigned)index, n);
                    if (png_write_as(path, rgba, t->width, t->height, false)) {
                        printf("      map %u -> %s\n", n, path);
                    }
                }
                free(rgba);
            }
            printf("      map %u: %ux%u format %u mips %u wrap %u %u filter %u %u\n", n, (unsigned)t->width,
                   (unsigned)t->height, (unsigned)t->format, (unsigned)t->mips, (unsigned)t->sampler.wrap_s,
                   (unsigned)t->sampler.wrap_t, (unsigned)t->sampler.min_filter, (unsigned)t->sampler.mag_filter);
        } else if (st->map_kind[n] == WL_HOST_GX_MAP_RAMP) {
            printf("      map %u: the ramp\n", n);
        }
    }
    if (tev != NULL) {
        printf("      TEV: %u stages, konst %08x %08x %08x %08x (mask %x), preload %08x %08x %08x (mask %x)\n",
               (unsigned)tev->stage_count, (unsigned)tev->konst[0], (unsigned)tev->konst[1], (unsigned)tev->konst[2],
               (unsigned)tev->konst[3], (unsigned)tev->konst_mask, (unsigned)tev->preload[1], (unsigned)tev->preload[2],
               (unsigned)tev->preload[3], (unsigned)tev->preload_mask);
        for (n = 0; n < tev->stage_count; n++) {
            const WlTevStage *s = &tev->stages[n];

            printf("        %u: tc %d map %d ch %d swap %u/%u k %02x/%02x | c %d %d %d %d op %u b %u s %u cl %u -> %u | a %d "
                   "%d %d %d op %u b %u s %u cl %u -> %u\n",
                   n, s->texcoord == 0xFF ? -1 : s->texcoord, s->texmap == 0xFF ? -1 : s->texmap,
                   s->channel == 0xFF ? -1 : s->channel, (unsigned)s->ras_swap, (unsigned)s->tex_swap,
                   (unsigned)s->kcsel, (unsigned)s->kasel, s->color.in[0], s->color.in[1], s->color.in[2],
                   s->color.in[3], (unsigned)s->color.op, (unsigned)s->color.bias, (unsigned)s->color.scale,
                   (unsigned)s->color.clamp, (unsigned)s->color.dest, s->alpha.in[0], s->alpha.in[1], s->alpha.in[2],
                   s->alpha.in[3], (unsigned)s->alpha.op, (unsigned)s->alpha.bias, (unsigned)s->alpha.scale,
                   (unsigned)s->alpha.clamp, (unsigned)s->alpha.dest);
        }
    }
    if (g_gx_dump_all) {
        gx_vertices_dump(st, v, count);
        return;
    }
    for (i = 0; i < count && i < 12u; i++) {
        printf("      v%u: (%g, %g, %g) c0 %02x%02x%02x%02x c1 %02x%02x%02x%02x t0 (%g, %g) t1 (%g, %g) t2 (%g, %g) t4 %g\n",
               (unsigned)i, (double)v[i].position[0], (double)v[i].position[1], (double)v[i].position[2],
               v[i].color[0][0], v[i].color[0][1], v[i].color[0][2], v[i].color[0][3], v[i].color[1][0],
               v[i].color[1][1], v[i].color[1][2], v[i].color[1][3], (double)v[i].texcoord[0][0],
               (double)v[i].texcoord[0][1], (double)v[i].texcoord[1][0], (double)v[i].texcoord[1][1],
               (double)v[i].texcoord[2][0], (double)v[i].texcoord[2][1], (double)v[i].texcoord[4][0]);
    }
}

static void on_flip(void *user, WlNv2a *dev, uint32_t index) {
    WlNv2aStats s;

    (void)user;
    wl_nv2a_stats(dev, &s);
    printf("flip %u: %u draws, %u vertices, %u clears so far; digest %016llx\n", (unsigned)index, (unsigned)s.draws,
           (unsigned)s.vertices, (unsigned)s.clears, (unsigned long long)g_recorder.digest);
}

// (the GX backend reads guest memory through the model the replay makes)
static void on_memory(void *user, uint32_t phys, uint32_t bytes) {
    uint32_t p;

    (void)user;
    if (g_page_epoch == NULL || bytes == 0) {
        return;
    }
    g_epoch++;
    for (p = phys >> 12; p <= (phys + bytes - 1u) >> 12 && p < g_page_count; p++) {
        g_page_epoch[p] = g_epoch;
    }
}

// --fifo-check: the GX backend's memory as the defaults allocate it (32-byte aligned), each block told to the
// checker by the name `user` is, so that it finds an array or an image read past its block's end
static void *checked_alloc(void *user, size_t bytes) {
    void *memory = aligned_alloc(32, (bytes + 31u) & ~(size_t)31u);

    wl_gx_fifo_check_memory(memory, bytes, (const char *)user);
    return memory;
}

static void checked_release(void *user, void *memory) {
    (void)user;
    wl_gx_fifo_check_memory_gone(memory);
    free(memory);
}

static uint32_t watch_arm(void *user, uint32_t phys, uint32_t bytes) {
    (void)user;
    (void)bytes;
    return (phys >> 12) < g_page_count ? g_epoch : 0u;
}

static bool watch_written(void *user, uint32_t phys, uint32_t bytes, uint32_t stamp) {
    uint32_t p;

    (void)user;
    if (stamp == 0 || bytes == 0) {
        return true;
    }
    for (p = phys >> 12; p <= (phys + bytes - 1u) >> 12; p++) {
        if (p >= g_page_count || g_page_epoch[p] > stamp) {
            return true;
        }
    }
    return false;
}

static void on_created(void *user, WlNv2a *dev) {
    (void)user;
    if (g_gx != NULL) {
        wl_nv2a_gx_attach(g_gx, dev);
        wl_nv2a_kinds_setup(true, getenv("WL_XB_NOKINDS") != NULL); // (every frame's draws by kind: nv2a_fallback.h)
    }
}

// --stream: the capture's bytes a piece at a time, and a guest memory of the tool's own given as
// the caller's
static struct {
    const uint8_t *data;
    size_t size, at;
    uint8_t *ram;
    uint32_t ram_bytes;
} g_src;

static WlResult stream_read(void *user, void *dst, uint32_t bytes, uint32_t *got) {
    size_t n = g_src.size - g_src.at;

    (void)user;
    n = n < bytes ? n : bytes;
    n = n < 65521u ? n : 65521u;
    memcpy(dst, g_src.data + g_src.at, n);
    g_src.at += n;
    *got = (uint32_t)n;
    return WL_OK;
}

static void *stream_phys(void *user, uint32_t phys, uint32_t bytes) {
    (void)user;
    if (phys >= g_src.ram_bytes || bytes > g_src.ram_bytes - phys) {
        return NULL;
    }
    return g_src.ram + phys;
}

static WlResult replay(const uint8_t *data, size_t size, const WlNv2aBackend *backend, const WlNv2aReplayHooks *hooks,
                       WlNv2aReplayInfo *info) {
    WlNv2aReplaySource source = {NULL, stream_read};
    WlNv2aReplayMemory memory = {NULL, stream_phys, 0};
    WlResult result;

    if (!g_stream && g_bench == 0) {
        return wl_nv2a_replay(data, size, backend, hooks, info);
    }
    g_src.data = data;
    g_src.size = size;
    g_src.at = 0;
    g_src.ram_bytes = size >= 16 ? wl_rd_le32(data + 12) : 0u; // (the header's RAM size)
    if (g_src.ram == NULL) {
        g_src.ram = calloc(1, g_src.ram_bytes != 0 ? g_src.ram_bytes : 1u);
    }
    if (g_src.ram == NULL) {
        return WL_ERR_NOMEM;
    }
    memory.ram_bytes = g_src.ram_bytes;
    result = wl_nv2a_replay_stream(&source, &memory, backend, hooks, info);
    if (g_bench == 0) {
        free(g_src.ram);
        g_src.ram = NULL;
    }
    return result;
}

// --bench: the replay through the GX backend alone, `runs` times (its textures kept from one run to
// the next, as a title's are from one frame to the next)
static double seconds_now(void) {
    struct timespec t;

    timespec_get(&t, TIME_UTC);
    return (double)t.tv_sec + (double)t.tv_nsec * 1.0e-9;
}

// (the bench's clock in microseconds, and the backend's calls timed: what is left is the model's)
static uint64_t micros_now(void *user) {
    (void)user;
    return (uint64_t)(seconds_now() * 1.0e6);
}

static struct {
    WlNv2aBackend inner;
    double draws, others;
} g_timed;

// the ways' names (WlNv2aGxXfWhy), and the draws of each way by program (--xf-programs)
static const char *const g_xf_whys[WL_NV2A_GX_XF_WHYS + 1] = {
    "xf, indexed",           "xf, sent: not arrays",     "xf, sent: span",
    "xf, sent: array",       "pos: fog/point/back",      "pos: colour not affine", "pos: colour affine, mixed",
    "pos: coordinate",       "pos: sphere map",          "pos: projective",
    "pos: coordinate input", "cpu: xf off",              "cpu: fixed function",
    "cpu: counting pixels",  "cpu: too few vertices",    "cpu: immediate",
    "cpu: position not affine in v0", "cpu: position not F3", "cpu: clip w not captured",
    "cpu: screen w/depth",   "cpu: a pass's way (pass-route)", "not drawn"};

enum { XF_PROGRAM_ROWS = 512 };

typedef struct XfRow {
    unsigned long hash;
    unsigned why;
    uint64_t draws, vertices;
} XfRow;

static XfRow g_xf_rows[XF_PROGRAM_ROWS];
static unsigned g_xf_row_count;

static void xf_program_note(const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    const uint32_t *words;
    unsigned long count = 0, hash = 0;
    unsigned why = wl_nv2a_gx_last_xf(g_gx), i;

    if (why >= WL_NV2A_GX_XF_WHYS) {
        return;
    }
    if (wl_nv2a_program_mode(k)) {
        wl_nv2a_program(k, &words, &count);
        hash = count != 0 ? wl_xbox_vsh_hash(words, count) : 0;
    }
    for (i = 0; i < g_xf_row_count; i++) {
        if (g_xf_rows[i].hash == hash && g_xf_rows[i].why == why) {
            break;
        }
    }
    if (i == g_xf_row_count) {
        if (i == XF_PROGRAM_ROWS) {
            return;
        }
        g_xf_rows[g_xf_row_count++].hash = hash;
        g_xf_rows[i].why = why;
    }
    g_xf_rows[i].draws++;
    g_xf_rows[i].vertices += draw->count;
}

static int xf_row_order(const void *a, const void *b) {
    uint64_t va = ((const XfRow *)a)->vertices, vb = ((const XfRow *)b)->vertices;

    return va < vb ? 1 : va > vb ? -1 : 0;
}

static uint32_t timed_draw(void *user, const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    double t0 = seconds_now();
    uint32_t pixels = g_timed.inner.draw(g_timed.inner.user, k, draw);

    (void)user;
    g_timed.draws += seconds_now() - t0;
    if (g_xf_programs) {
        xf_program_note(k, draw);
    }
    return pixels;
}

static void timed_clear(void *user, const WlNv2aKelvin *k, uint32_t flags) {
    double t0 = seconds_now();

    (void)user;
    g_timed.inner.clear(g_timed.inner.user, k, flags);
    g_timed.others += seconds_now() - t0;
}

static void timed_frame(void *user, const WlNv2aKelvin *k) {
    double t0 = seconds_now();

    (void)user;
    g_timed.inner.frame_done(g_timed.inner.user, k);
    g_timed.others += seconds_now() - t0;
}

static void timed_flip(void *user, const WlNv2aKelvin *k, uint32_t phys) {
    double t0 = seconds_now();

    (void)user;
    g_timed.inner.flip(g_timed.inner.user, k, phys);
    g_timed.others += seconds_now() - t0;
}

// (the capture's backend state, untimed; --fresh-backend: left out)
static bool timed_state_load(void *user, const void *data, uint32_t bytes) {
    (void)user;
    return !g_fresh_backend && g_timed.inner.state_load != NULL &&
           g_timed.inner.state_load(g_timed.inner.user, data, bytes);
}

// (--model-only: a backend that does nothing)
static uint32_t null_draw(void *user, const WlNv2aKelvin *k, const WlNv2aDraw *draw) {
    (void)user, (void)k, (void)draw;
    return 0;
}

static void null_clear(void *user, const WlNv2aKelvin *k, uint32_t flags) {
    (void)user, (void)k, (void)flags;
}

static void null_frame(void *user, const WlNv2aKelvin *k) {
    (void)user, (void)k;
}

static void null_flip(void *user, const WlNv2aKelvin *k, uint32_t phys) {
    (void)user, (void)k, (void)phys;
}

// the vertex cache's work and memory, when it is on
static void vertex_cache_line(const char *prefix) {
    WlNv2aVCacheStats vs;
    WlNv2aGxStats gs;

    if (!wl_nv2a_vcache_on(wl_nv2a_gx_vertex_cache(g_gx))) {
        return;
    }
    wl_nv2a_vcache_stats(wl_nv2a_gx_vertex_cache(g_gx), &vs);
    wl_nv2a_gx_stats(g_gx, &gs);
    printf("%svertex arrays: %u draws (%u vertices) sent as indices; %u lookups, %u checks (%u by the write watch, %u by the pages it found written), "
           "%u hashes (%llu bytes), %u converted (%llu elements), %u made again, %u refused, %u evicted, %u failed, "
           "%u waits for GX; "
           "%u KB kept (%u KB at most), %u KB drawn in a frame at most\n",
           prefix, (unsigned)gs.indexed_draws, (unsigned)gs.indexed_vertices, (unsigned)vs.lookups, (unsigned)vs.checks,
           (unsigned)vs.watched, (unsigned)vs.page_checks, (unsigned)vs.hashed, (unsigned long long)vs.hashed_bytes, (unsigned)vs.converted,
           (unsigned long long)vs.converted_elements, (unsigned)vs.reconverted, (unsigned)vs.refused,
           (unsigned)vs.evicted, (unsigned)vs.failed, (unsigned)vs.gpu_waits, (unsigned)(vs.bytes >> 10), (unsigned)(vs.peak_bytes >> 10),
           (unsigned)(vs.peak_frame_bytes >> 10));
}

// the cache flushes' syncs (platform.h's commits: the full syncs the console makes, counted on the host too)
static void commit_sync_line(const char *prefix) {
    WlGpuCommitStats cs;

    WlNv2aGxStats gs;

    wl_gpu_buffer_commit_stats(&cs);
    wl_nv2a_gx_stats(g_gx, &gs);
    printf("%scommits: %u synced, %u without a sync (syncbatch); %u full syncs, %.2f a frame (%u frames), %u paid by "
           "primitives and TLUT loads\n",
           prefix, (unsigned)cs.commits, (unsigned)cs.nosync, (unsigned)(cs.commits + cs.paid),
           gs.frames != 0 ? (double)(cs.commits + cs.paid) / gs.frames : 0.0, (unsigned)gs.frames, (unsigned)cs.paid);
}

// the texture cache's work and memory
// the pixel programs' cache (psh_cache.h): translations, and why
static void psh_cache_line(const char *prefix) {
    WlXboxPshCacheCounts pc;

    wl_nv2a_gx_psh_counts(g_gx, &pc);
    printf("%spixel programs: %lu translated (%lu beyond GX), %lu found, %lu patched; %lu trials (%lu differed, "
           "%lu generic, %lu folded), %lu audits (%lu differed), %lu evicted, %lu translated again after eviction; "
           "%lu for constants of structures not generic (%lu of them evicted)\n",
           prefix, pc.translated, pc.unusable, pc.found, pc.patched, pc.tests, pc.tests_differ, pc.generic,
           pc.folded, pc.audited, pc.audits_differ, pc.evicted, pc.again, pc.constant_sets,
           pc.constant_sets_evicted);
}

static void texture_cache_line(const char *prefix) {
    WlNv2aTexCacheStats ts;

    wl_nv2a_texcache_stats(wl_nv2a_gx_textures(g_gx), &ts);
    printf("%stextures: %u lookups, %u checks (%u by the write watch), %u hashes (%llu bytes), %u converted, "
           "%u made again, %u evicted, %u failed (%u for memory), %u kept smaller (%u made whole again); %u KB kept, "
           "%u KB drawn in a frame at most\n",
           prefix, (unsigned)ts.lookups, (unsigned)ts.checks, (unsigned)ts.watched, (unsigned)ts.hashed,
           (unsigned long long)ts.hashed_bytes, (unsigned)ts.converted, (unsigned)ts.reconverted,
           (unsigned)ts.evicted, (unsigned)ts.failed, (unsigned)ts.no_memory, (unsigned)ts.reduced,
           (unsigned)ts.restored, (unsigned)(ts.bytes >> 10), (unsigned)(ts.peak_frame_bytes >> 10));
    if (g_tex_time) {
        printf("%s          work: %llu us at the lookups (%llu KB made; worst frame %u us, %u KB): converting %llu us, "
           "hashing %llu us, room %llu us, GPU waits %llu us, write watch %llu us, guest reads %llu us, flushes %llu us; "
           "%llu us more in %u frames a capture ran in\n",
           prefix, (unsigned long long)ts.work_us, (unsigned long long)(ts.work_made >> 10), (unsigned)ts.worst_frame_us,
           (unsigned)(ts.worst_frame_made >> 10), (unsigned long long)ts.parts.convert_us,
           (unsigned long long)ts.parts.hash_us, (unsigned long long)ts.parts.room_us,
           (unsigned long long)ts.parts.wait_us, (unsigned long long)ts.parts.watch_us,
           (unsigned long long)ts.parts.read_us, (unsigned long long)ts.parts.flush_us,
           (unsigned long long)ts.capture_us, (unsigned)ts.capture_frames);
    }
    {
        WlNv2aGxStats gs;

        wl_nv2a_gx_stats(g_gx, &gs);
        printf("%s          failed: %u refused again, %u formats or sizes GX cannot take, %u unreadable, %u bad texels; "
               "%u stood in, %u draws hidden; not looked up: %u unread, %u disabled, %u unsampled; %u without mip-maps answered by "
               "the texture with them (%u given back)\n",
               prefix, (unsigned)ts.refused_again, (unsigned)ts.unknown, (unsigned)ts.unreadable,
               (unsigned)ts.bad_texels, (unsigned)gs.textures_stood_in, (unsigned)gs.standin_hidden,
               (unsigned)gs.textures_unread, (unsigned)gs.textures_disabled, (unsigned)gs.textures_unsampled, (unsigned)ts.mip_shared,
               (unsigned)ts.mip_replaced);
        {
            // (the textures seen: nv2a_gx.h's WlNv2aGxSeen, the draws by cause)
            char line[512];
            int used = snprintf(line, sizeof line, "%s          seen: %u draws", prefix, (unsigned)gs.seen_draws);
            unsigned c;

            for (c = 0; c < WL_NV2A_GX_SEEN_CAUSES && used > 0 && (size_t)used < sizeof line; c++) {
                used += snprintf(line + used, sizeof line - (size_t)used, ", %u %s", (unsigned)gs.seen[c],
                                 wl_nv2a_gx_seen_name(c));
            }
            printf("%s\n", line);
        }
    }
}

// --fused-forms: the forms seen, the most vertices first
static void fused_forms_print(void) {
    unsigned n, m;

    if (!g_fused_forms) {
        return;
    }
    printf("fused forms: %u\n", g_form_count);
    for (n = 0; n < g_form_count; n++) {
        unsigned best = n;
        char text[256];

        for (m = n + 1; m < g_form_count; m++) {
            if (g_forms[m].vertices > g_forms[best].vertices) {
                best = m;
            }
        }
        if (best != n) {
            __typeof__(g_forms[0]) t = g_forms[n];

            g_forms[n] = g_forms[best];
            g_forms[best] = t;
        }
        wl_xbox_vsh_fused_text(&g_forms[n].key, text, sizeof text);
        printf("%08lx %s %lu%s\n", g_forms[n].hash, text, g_forms[n].vertices, g_forms[n].fused ? " fused" : "");
    }
}

// ---- the console's set-up (nv2a_capture.h's 'C' record, xbox/runtime/setup.h's keys) --------------------------
// Applied before the backend is made, so the replay draws as the console drew: 16:9 drawn narrow, the switches
// through the same code that reads them on the console (each a virtual file of a folder of its own, read by
// wl_nv2a_gx_set_switches and the GX layer's bisection table below), the run-time switches as they were, the GX
// backend's configuration and memory, the TV's filter, the host's WL_XB_* environment. What the command line says
// wins, and is said ("override"); what the replay cannot draw as the console did is said ("setup mismatch: ...",
// which card_compare refuses).

#define SETUP_DIR "sd:/wl_capture_setup"
enum { SETUP_SWITCHES = 72, SETUP_RUNSWITCHES = 32, SETUP_ENV = 64 };

typedef struct SetupSwitch {
    char name[48];
    char text[72];
    bool virt, read;
} SetupSwitch;

static struct {
    bool have, none; // a set-up given; --no-setup
    char from[600];
    char build[64], platform[16], video[200], widescreen[16];
    int wide; // -1 not said, 0 4:3, 1 16:9
    bool have_display, have_picture, have_narrow, narrow, have_tv, have_gx;
    uint32_t fb_w, efb_h, pic_x, pic_w, pic_fb, nx, nw;
    uint8_t vfilter[7];
    uint32_t textures_kb, vcache_kb, texture_frame_kb, natives;
    int no_xf, no_xf_light, no_xf_skin, no_fused_xf, overlap;
    SetupSwitch sw[SETUP_SWITCHES];
    unsigned sw_count, sw_lost;
    struct {
        char name[32];
        bool on;
    } rs[SETUP_RUNSWITCHES];
    unsigned rs_count;
    char env[SETUP_ENV][200];
    unsigned env_count;
    unsigned mismatches;
} S;

// what the command line set itself (it wins over the set-up)
static bool g_cli_wide, g_cli_tv_filter, g_cli_textures, g_cli_vcache, g_cli_no_xf, g_cli_no_xf_light,
    g_cli_no_xf_skin, g_cli_no_fused_xf, g_cli_overlap;
static const char *g_setup_file; // --setup FILE

static void setup_mismatch(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void setup_mismatch(const char *fmt, ...) {
    va_list ap;
    printf("setup mismatch: ");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    S.mismatches++;
}

static void setup_line(const char *key, const char *value) {
    if (strcmp(key, "build") == 0) {
        snprintf(S.build, sizeof S.build, "%s", value);
    } else if (strcmp(key, "platform") == 0) {
        snprintf(S.platform, sizeof S.platform, "%s", value);
    } else if (strcmp(key, "video") == 0) {
        snprintf(S.video, sizeof S.video, "%s", value);
    } else if (strcmp(key, "display") == 0) {
        unsigned w = 0, h = 0;
        S.have_display = sscanf(value, "%u %u", &w, &h) == 2;
        S.fb_w = w;
        S.efb_h = h;
    } else if (strcmp(key, "aspect") == 0) {
        S.wide = strcmp(value, "16:9") == 0 ? 1 : strcmp(value, "4:3") == 0 ? 0 : -1;
    } else if (strcmp(key, "widescreen") == 0) {
        snprintf(S.widescreen, sizeof S.widescreen, "%s", value);
    } else if (strcmp(key, "picture") == 0) {
        unsigned x = 0, w = 0, fb = 0;
        S.have_picture = sscanf(value, "%u %u %u", &x, &w, &fb) == 3;
        S.pic_x = x;
        S.pic_w = w;
        S.pic_fb = fb;
    } else if (strcmp(key, "narrow") == 0) {
        unsigned x = 0, w = 0;
        S.have_narrow = true;
        S.narrow = sscanf(value, "%u %u", &x, &w) == 2;
        S.nx = S.narrow ? x : 0u;
        S.nw = S.narrow ? w : 0u;
    } else if (strcmp(key, "tv_filter") == 0) {
        unsigned v[7];
        S.have_tv = sscanf(value, "%u,%u,%u,%u,%u,%u,%u", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]) == 7;
        for (unsigned i = 0; S.have_tv && i < 7u; i++) {
            S.vfilter[i] = (uint8_t)(v[i] > 63u ? 63u : v[i]);
        }
    } else if (strcmp(key, "switch") == 0) {
        char name[48], origin[16];
        int used = 0;
        if (sscanf(value, "%47s %15s %n", name, origin, &used) < 2) {
            return;
        }
        if (S.sw_count == SETUP_SWITCHES || strlen(name) >= sizeof S.sw[0].name) {
            S.sw_lost++;
            return;
        }
        SetupSwitch *s = &S.sw[S.sw_count++];
        snprintf(s->name, sizeof s->name, "%s", name);
        snprintf(s->text, sizeof s->text, "%s", used > 0 ? value + used : "");
        s->virt = strcmp(origin, "virtual") == 0;
    } else if (strcmp(key, "runswitch") == 0) {
        char name[32], state[8];
        if (S.rs_count < SETUP_RUNSWITCHES && sscanf(value, "%31s %7s", name, state) == 2) {
            snprintf(S.rs[S.rs_count].name, sizeof S.rs[0].name, "%s", name);
            S.rs[S.rs_count++].on = strcmp(state, "on") == 0;
        }
    } else if (strcmp(key, "env") == 0) {
        if (S.env_count < SETUP_ENV) {
            snprintf(S.env[S.env_count++], sizeof S.env[0], "%s", value);
        }
    } else if (strcmp(key, "gx") == 0) {
        const char *p;
        S.have_gx = true;
#define GX_NUM(field, name)                                                                                        \
    if ((p = strstr(value, name "=")) != NULL) {                                                                   \
        S.field = (__typeof__(S.field))strtoul(p + strlen(name "="), NULL, 10);                                    \
    }
        GX_NUM(textures_kb, "textures_kb")
        GX_NUM(vcache_kb, "vcache_kb")
        GX_NUM(texture_frame_kb, "texture_frame_kb")
        GX_NUM(natives, "natives")
        GX_NUM(no_xf, "no_xf")
        GX_NUM(no_xf_light, "no_xf_light")
        GX_NUM(no_xf_skin, "no_xf_skin")
        GX_NUM(no_fused_xf, "no_fused_xf")
        GX_NUM(overlap, "overlap")
#undef GX_NUM
    }
}

// the set-up's text, line by line
static void setup_parse(const char *text, size_t len) {
    size_t at = 0;
    S.wide = -1;
    S.overlap = -1;
    S.no_xf = S.no_xf_light = S.no_xf_skin = S.no_fused_xf = -1;
    while (at < len) {
        const char *line = text + at, *eol = memchr(line, '\n', len - at);
        size_t n = eol != NULL ? (size_t)(eol - line) : len - at;
        char buf[512], *sp;
        at += n + 1u;
        if (n == 0 || line[0] == '#' || n >= sizeof buf) {
            continue;
        }
        memcpy(buf, line, n);
        buf[n] = '\0';
        if (buf[n - 1u] == '\r') {
            buf[n - 1u] = '\0';
        }
        sp = strchr(buf, ' ');
        setup_line(buf, sp != NULL ? (*sp = '\0', sp + 1) : "");
    }
    S.have = true;
}

// The set-up to apply: --setup FILE's, else the capture's; read from the capture's first bytes
static void setup_load(const uint8_t *data, size_t size) {
    const char *text = NULL;
    uint32_t len = 0;
    WlResult r = wl_nv2a_capture_setup(data, size, &text, &len);

    if (S.none) {
        return;
    }
    if (g_setup_file != NULL) {
        FILE *f = fopen(g_setup_file, "rb");
        static char buf[WL_NV2A_SETUP_MAX + 1u];
        size_t got = f != NULL ? fread(buf, 1, WL_NV2A_SETUP_MAX, f) : 0u;
        if (f != NULL) {
            fclose(f);
        }
        if (f == NULL) {
            fprintf(stderr, "cannot read the set-up %s\n", g_setup_file);
            exit(2);
        }
        snprintf(S.from, sizeof S.from, "%s (--setup)%s", g_setup_file,
                 r == WL_OK && len != 0 ? ", over the capture's own" : "");
        setup_parse(buf, got);
        return;
    }
    if (r == WL_OK && len != 0) {
        snprintf(S.from, sizeof S.from, "the capture's (%u bytes)", (unsigned)len);
        setup_parse(text, len);
    }
}

// the names of the GX layer's bisection and old ways (boot.c's gx_bisect_options: the runtime reads them there,
// not in the backend), each a field of WlGxBisect
static bool setup_bisect_name(WlGxBisect *b, const SetupSwitch *s) {
    static const struct {
        const char *name;
        size_t offset;
    } k[] = {
#define F(n, f) {n, offsetof(WlGxBisect, f)}
        F("gxnotex", no_textures), F("gxnotlut", no_tlut), F("gxtlutmem1", tlut_mem1), F("gxnoquad", no_quads),
        F("gxnozrestore", no_z_restore), F("gxnocopy", no_copies), F("gxtexgap", texcoord_gaps),
        F("gxlatez", late_z), F("gxvtxinv", vtx_inval), F("gxpipe32", pipe32), F("gxcopyfilter", copy_filter),
        F("gxrestorewhole", restore_whole), F("gxtlutall", tlut_always), F("gxregions", regions_libogc),
        F("gxtmemshare", tmem_shared), F("gxtmemb", tmem_b), F("gxtmemapart", tmem_apart),
        F("gxtexload", tex_whole), F("gxarrayall", arrays_always), F("pillarbox", pillarbox),
        F("narrowmid", narrow_mid), F("gxfenceeager", fence_eager), F("gxmapsfixed", maps_fixed),
        F("gxhangtry", hang_try), F("gxinitold", init_libogc), F("gxframeinvold", frame_inv_old),
        F("quadditherold", quad_dither_old), F("copyclearold", copy_clear_old), F("efbfmtold", efb_format_old),
        F("copyiaold", copy_ia_old), F("texflushold", tex_flush_old), F("texflushimask", tex_flush_imask),
        F("copytexsync", copy_tex_sync),
#undef F
    };
    if (strcmp(s->name, "gxmaxdraws") == 0) {
        b->max_draws = (uint32_t)strtoul(s->text, NULL, 10);
        return true;
    }
    if (strcmp(s->name, "gxxfsafe") == 0) {
        wl_gx_direct_set_xf_flush_safe(true);
        return true;
    }
    if (strcmp(s->name, "gxcimiplin") == 0) {
        wl_gx_set_ci_mip_linear(true);
        return true;
    }
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        if (strcmp(s->name, k[i].name) == 0) {
            *(bool *)((char *)b + k[i].offset) = true;
            return true;
        }
    }
    return false;
}

// before the backend: the layout, the environment, the backend's configuration, the TV's filter
static void setup_apply_early(void) {
    if (!S.have) {
        printf("setup: %s\n", S.none ? "not applied (--no-setup): the replay's defaults"
                                     : "none in the capture (made before captures carried it): the replay's defaults; "
                                       "give the console's with --setup FILE");
        return;
    }
    printf("setup: %s: build %s (this replay: %s), %s\n", S.from, S.build[0] != '\0' ? S.build : "not said",
           wl_nv2a_build_id(), S.platform[0] != '\0' ? S.platform : "platform not said");
    if (S.video[0] != '\0') {
        printf("setup: video %s\n", S.video);
    }
    // (16:9: the console's setting; drawn narrow unless its switches say pillarbox)
    if (S.wide == 1 && !g_wide) {
        if (strcmp(S.widescreen, "stretch") == 0) {
            (void)wl_platform_video_set_widescreen(WL_WIDESCREEN_STRETCH);
        }
        g_wide = true;
    } else if (S.wide == 0 && g_wide && g_cli_wide) {
        printf("setup override: --wide over the console's 4:3\n");
    }
    // (the host's switches are its environment: a host capture's taken, the replay's own kept)
    for (unsigned i = 0; i < S.env_count; i++) {
        char *eq = strchr(S.env[i], '='), name[200];
        if (eq == NULL || strchr(eq, '/') != NULL || strstr(S.env[i], "WL_XB_PLAY") == S.env[i] ||
            strstr(S.env[i], "WL_XB_CAPTURE") == S.env[i] || strstr(S.env[i], "WL_XB_FLIGHT") == S.env[i]) {
            continue;
        }
        snprintf(name, sizeof name, "%.*s", (int)(eq - S.env[i]), S.env[i]);
        if (getenv(name) != NULL) {
            printf("setup override: %s is the replay's own (%s), not the capture's (%s)\n", name, getenv(name), eq + 1);
        } else {
            setenv(name, eq + 1, 0);
        }
    }
    if (S.env_count != 0) {
        printf("setup: the capture's environment: %u WL_XB_ variables\n", S.env_count);
    }
    if (S.have_gx) {
        char applied[256] = "", kept[256] = "";
#define GX_FLAG(field, cfg, cli, name)                                                                             \
    if (S.field >= 0) {                                                                                            \
        if (cli) {                                                                                                 \
            if ((S.field != 0) != g_gcfg.cfg) {                                                                    \
                strncat(kept, " " name, sizeof kept - strlen(kept) - 1u);                                          \
            }                                                                                                      \
        } else {                                                                                                   \
            g_gcfg.cfg = S.field != 0;                                                                             \
            if (S.field != 0) {                                                                                    \
                strncat(applied, " " name, sizeof applied - strlen(applied) - 1u);                                 \
            }                                                                                                      \
        }                                                                                                          \
    }
        GX_FLAG(no_xf, no_xf, g_cli_no_xf, "no_xf")
        GX_FLAG(no_xf_light, no_xf_light, g_cli_no_xf_light, "no_xf_light")
        GX_FLAG(no_xf_skin, no_xf_skin, g_cli_no_xf_skin, "no_xf_skin")
        GX_FLAG(no_fused_xf, no_fused_xf, g_cli_no_fused_xf, "no_fused_xf")
        GX_FLAG(overlap, overlap, g_cli_overlap, "overlap")
#undef GX_FLAG
        if (S.textures_kb != 0 && !g_cli_textures) {
            g_gcfg.textures.arena_bytes = (size_t)S.textures_kb << 10;
            g_gcfg.textures.arena = malloc(g_gcfg.textures.arena_bytes);
        } else if (S.textures_kb != 0) {
            strncat(kept, " textures", sizeof kept - strlen(kept) - 1u);
        }
        if (S.vcache_kb != 0 && !g_cli_vcache) {
            g_gcfg.vertices.arena_bytes = (size_t)S.vcache_kb << 10;
            g_gcfg.vertices.arena = malloc(g_gcfg.vertices.arena_bytes);
        } else if (S.vcache_kb != 0) {
            strncat(kept, " vertex-arrays", sizeof kept - strlen(kept) - 1u);
        }
        unsigned long natives = 0;
        if (wl_xb_title_vsh_natives != NULL) {
            (void)wl_xb_title_vsh_natives(&natives);
        }
        printf("setup: gx: textures %u KB, vertex arrays %u KB, %u vertex programs compiled ahead (this replay: %lu,"
               " the same bits either way); on:%s%s%s; a frame's new textures by its time (%u KB a frame at least) not"
               " replayed: all made at their draw\n",
               (unsigned)S.textures_kb, (unsigned)S.vcache_kb, (unsigned)S.natives, natives,
               applied[0] != '\0' ? applied : " none", kept[0] != '\0' ? "; the command line's kept for" : "", kept,
               (unsigned)S.texture_frame_kb);
    }
    if (S.have_tv && !g_cli_tv_filter) {
        memcpy(g_tv_copy.vfilter, S.vfilter, sizeof S.vfilter);
    } else if (S.have_tv && memcmp(g_tv_copy.vfilter, S.vfilter, 7) != 0) {
        printf("setup override: --tv-filter over the console's %u,%u,%u,%u,%u,%u,%u\n", S.vfilter[0], S.vfilter[1],
               S.vfilter[2], S.vfilter[3], S.vfilter[4], S.vfilter[5], S.vfilter[6]);
    }
}

// the set-up's switches as files of a folder of the replay's own (virtual), and the bisection's names
static void setup_switch_files(void) {
    for (unsigned i = 0; S.have && i < S.sw_count; i++) {
        char path[WL_FS_PATH_MAX];
        snprintf(path, sizeof path, SETUP_DIR "/%s", S.sw[i].name);
        if (wl_platform_fs_virtual_set(path, S.sw[i].text, (uint32_t)strlen(S.sw[i].text)) != WL_OK) {
            setup_mismatch("the switch %s could not be given (more than the virtual files' %u)", S.sw[i].name,
                           (unsigned)WL_FS_VIRTUAL_MAX);
        }
    }
}

static void setup_bisect(WlGxBisect *b) {
    for (unsigned i = 0; S.have && i < S.sw_count; i++) {
        if (setup_bisect_name(b, &S.sw[i])) {
            S.sw[i].read = true;
        }
    }
}

// the backend's switches read from the set-up's folder (nv2a_gx.h; before the backend is made)
static void setup_backend_switches(void) {
    if (S.have) {
        wl_nv2a_gx_set_switches(SETUP_DIR);
    }
}

// after the backend is made: the run-time switches, which switches the replay's drawing read, and the layout
// drawn against the console's
static void setup_apply_late(void) {
    WlVideoInfo vi;
    uint32_t nx = 0, nw = 0;
    bool narrow;
    char line[1024];
    size_t used;

    if (!S.have) {
        return;
    }
    if (S.sw_lost != 0) {
        setup_mismatch("%u switches not kept (more than %u, or a name too long)", S.sw_lost, (unsigned)SETUP_SWITCHES);
    }
    used = 0;
    line[0] = '\0';
    for (unsigned i = 0; i < S.sw_count; i++) {
        char path[WL_FS_PATH_MAX];
        snprintf(path, sizeof path, SETUP_DIR "/%s", S.sw[i].name);
        S.sw[i].read = S.sw[i].read || wl_platform_fs_virtual_asked(path) != 0;
    }
    for (int pass = 0; pass < 2; pass++) {
        used = (size_t)snprintf(line, sizeof line, "setup: switches %s:", pass == 0 ? "the replay's drawing read"
                                                                                  : "not read by the replay's drawing (the "
                                                                                    "runtime's, or not this build's)");
        unsigned n = 0;
        for (unsigned i = 0; i < S.sw_count; i++) {
            if (S.sw[i].read != (pass == 0)) {
                continue;
            }
            int w = snprintf(line + used, sizeof line - used, " %s%s%s", S.sw[i].name, S.sw[i].text[0] ? "=" : "",
                             S.sw[i].text);
            if (w < 0 || (size_t)w >= sizeof line - used) {
                printf("%s\n", line);
                used = (size_t)snprintf(line, sizeof line, "setup:   ...");
                w = snprintf(line + used, sizeof line - used, " %s", S.sw[i].name);
            }
            used += w > 0 && (size_t)w < sizeof line - used ? (size_t)w : 0u;
            n++;
        }
        printf("%s%s\n", line, n == 0 ? " none" : "");
    }
    for (unsigned i = 0; i < S.rs_count; i++) {
        WlResult r = wl_runswitch_set(S.rs[i].name, S.rs[i].on);
        if (r != WL_OK) {
            printf("setup: the run-time switch %s (%s on the console) is not this replay's\n", S.rs[i].name,
                   S.rs[i].on ? "on" : "off");
        }
    }
    if (S.rs_count != 0) {
        printf("setup: %u run-time switches set as the console had them\n", S.rs_count);
    }
    // (the layout: what this replay draws into, against the console's)
    wl_platform_video_info(&vi);
    narrow = wl_gx_target_picture(&nx, &nw);
    printf("setup layout: aspect %s picture %u %u %u narrow %u %u efb %u %u\n", vi.widescreen ? "16:9" : "4:3",
           (unsigned)vi.picture_x, (unsigned)(vi.picture_width != 0 ? vi.picture_width : vi.fb_width),
           (unsigned)vi.fb_width, narrow ? (unsigned)nx : 0u, narrow ? (unsigned)nw : 0u, (unsigned)vi.fb_width,
           (unsigned)vi.efb_height);
    if (S.wide >= 0 && (S.wide == 1) != vi.widescreen) {
        setup_mismatch("the console drew %s, this replay %s", S.wide ? "16:9" : "4:3", vi.widescreen ? "16:9" : "4:3");
    }
    if (S.have_display && (S.fb_w != vi.fb_width || S.efb_h != vi.efb_height)) {
        setup_mismatch("the console's EFB %ux%u, this replay's %ux%u", (unsigned)S.fb_w, (unsigned)S.efb_h,
                       (unsigned)vi.fb_width, (unsigned)vi.efb_height);
    }
    if (S.have_picture && (S.pic_x != vi.picture_x || S.pic_w != (vi.picture_width != 0 ? vi.picture_width : vi.fb_width))) {
        setup_mismatch("the console's picture at columns %u..%u, this replay's at %u..%u", (unsigned)S.pic_x,
                       (unsigned)(S.pic_x + S.pic_w), (unsigned)vi.picture_x,
                       (unsigned)(vi.picture_x + (vi.picture_width != 0 ? vi.picture_width : vi.fb_width)));
    }
    if (S.have_narrow && (S.narrow != narrow || (narrow && (S.nx != nx || S.nw != nw)))) {
        setup_mismatch("the console drew the picture into the EFB's columns %u..%u, this replay into %u..%u",
                       S.narrow ? (unsigned)S.nx : 0u, S.narrow ? (unsigned)(S.nx + S.nw) : (unsigned)S.fb_w,
                       narrow ? (unsigned)nx : 0u, narrow ? (unsigned)(nx + nw) : (unsigned)vi.fb_width);
    }
    printf("setup: %s\n", S.mismatches == 0 ? "the console's, as far as the replay draws"
                                            : "NOT the console's (the mismatches above)");
}

// The title's switches for the old ways of the GX layer, as the runtime reads them on the host
// (gxrestorewhole, gxtlutall, gxregions, gxtmemshare, gxtmemb, gxtexload, gxarrayall, gxfenceeager, gxmapsfixed: WL_XB_RESTORE_WHOLE, WL_XB_TLUT_ALL,
// WL_XB_GX_REGIONS, WL_XB_GX_TMEM_SHARE, WL_XB_GX_TMEM_B, WL_XB_TEX_WHOLE, WL_XB_ARRAYS_ALL, WL_XB_GX_FENCE_EAGER, WL_XB_GX_MAPS_FIXED); what they change is counted alike on the host
static void bisect_from_env(void) {
    WlGxBisect bisect = *wl_gx_bisect();

    bisect.restore_whole = getenv("WL_XB_RESTORE_WHOLE") != NULL;
    bisect.tlut_always = getenv("WL_XB_TLUT_ALL") != NULL;
    bisect.regions_libogc = getenv("WL_XB_GX_REGIONS") != NULL;
    bisect.tmem_shared = getenv("WL_XB_GX_TMEM_SHARE") != NULL;
    bisect.tmem_b = getenv("WL_XB_GX_TMEM_B") != NULL;
    bisect.tmem_apart = getenv("WL_XB_GX_TMEM_APART") != NULL;
    bisect.tex_whole = getenv("WL_XB_TEX_WHOLE") != NULL;
    bisect.arrays_always = getenv("WL_XB_ARRAYS_ALL") != NULL;
    bisect.fence_eager = getenv("WL_XB_GX_FENCE_EAGER") != NULL;
    bisect.maps_fixed = getenv("WL_XB_GX_MAPS_FIXED") != NULL;
    bisect.pillarbox = getenv("WL_XB_PILLARBOX") != NULL;
    bisect.narrow_mid = getenv("WL_XB_NARROW_MID") != NULL;
    setup_bisect(&bisect); // (the console's, from its set-up)
    wl_gx_bisect_set(&bisect);
}

static int bench(const uint8_t *data, size_t size, unsigned runs) {
    WlNv2aBackend backend;
    WlNv2aReplayHooks hooks;
    WlNv2aReplayInfo info;
    double best = 0.0, total = 0.0, best_draws = 0.0, best_others = 0.0, best_memory = 0.0;
    unsigned run, frames = 0;

    if (g_wide) {
        wl_host_gx_set_widescreen(true); // (the console's 16:9, its set-up's or --wide)
    }
    bisect_from_env();
    setup_switch_files();
    if (wl_gx_init() != WL_OK || (setup_backend_switches(), g_gx = wl_nv2a_gx_create(gx_config())) == NULL) {
        fprintf(stderr, "no memory for the GX backend\n");
        return 1;
    }
    setup_apply_late();
    wl_nv2a_gx_backend(g_gx, &g_timed.inner);
    if (g_model_only) {
        g_timed.inner.draw = null_draw;
        g_timed.inner.clear = null_clear;
        g_timed.inner.frame_done = null_frame;
        g_timed.inner.flip = null_flip;
    }
    memset(&backend, 0, sizeof backend);
    backend.draw = timed_draw;
    backend.clear = timed_clear;
    backend.frame_done = timed_frame;
    backend.flip = timed_flip;
    backend.state_load = timed_state_load;
    memset(&hooks, 0, sizeof hooks);
    hooks.created = on_created;
    hooks.clock = micros_now;
    if (g_page_epoch != NULL) {
        hooks.memory = on_memory;
    }
    for (run = 0; run < runs; run++) {
        double start = seconds_now(), took;

        g_timed.draws = g_timed.others = 0.0;
        if (replay(data, size, &backend, &hooks, &info) != WL_OK) {
            fprintf(stderr, "the replay failed\n");
            return 1;
        }
        took = seconds_now() - start;
        if (run == 0 || took < best) {
            best = took;
            best_draws = g_timed.draws;
            best_others = g_timed.others;
            best_memory = (double)info.memory_time * 1.0e-6;
        }
        total += took;
        frames = info.stats.frames != 0 ? info.stats.frames : 1u;
    }
    printf("bench: %u runs of %u frames (%u draws, %u vertices): best %.3f ms a frame, mean %.3f ms a frame\n",
           runs, frames, (unsigned)info.stats.draws, (unsigned)info.stats.vertices, best * 1000.0 / frames,
           total * 1000.0 / runs / frames);
    printf("bench: a run's model: %u kicks, %u words, %u methods\n", (unsigned)info.stats.kicks,
           (unsigned)info.stats.words, (unsigned)info.stats.methods);
    {
        WlGxStats xs;
        WlGxDirectStats ds;

        wl_gx_stats(&xs);
        wl_gx_direct_stats(&ds);
        printf("bench: GX syncs a frame: %.2f processor waits for GX, %.2f copies out of the EFB (GX's own pixel "
               "sync after each), %.2f EFB pixels read\n", (double)xs.gpu_waits / ((double)runs * frames),
               (double)xs.efb_copies / ((double)runs * frames), (double)xs.efb_peeks / ((double)runs * frames));
        printf("bench: GX state calls a draw (setters and TEV): %.2f asked, %.2f sent (the rest GX held)\n",
               (double)ds.state_calls / ((double)runs * (info.stats.draws != 0 ? info.stats.draws : 1u)),
               (double)ds.state_sent / ((double)runs * (info.stats.draws != 0 ? info.stats.draws : 1u)));
        printf("bench: TLUT loads a frame: %.2f asked, %.2f sent (the rest found their slot holding the palette)\n",
               (double)ds.tlut_calls / ((double)runs * frames), (double)ds.tlut_sent / ((double)runs * frames));
        {
            static const char *const kinds[8] = {"state", "tev", "textures", "tluts", "arrays",
                                                 "matrices", "layouts", "vertices"};
            double per = 1.0 / ((double)runs * frames), all = 0.0;
            unsigned k;

            printf("bench: texture binds a frame: %.1f asked, %.1f wrote (%.1f whole loads), %.1f BP writes, %.1f found "
                   "in another map (%.1f TEV orders for them); arrays a frame: %.1f asked, %.1f sent\n",
                   ds.tex_binds * per, ds.tex_changed * per, ds.tex_loads * per, ds.tex_writes * per,
                   ds.tex_map_hits * per, ds.tex_map_orders * per, ds.array_calls * per, ds.array_sent * per);
            printf("bench: FIFO bytes a frame (the console's, a model):");
            for (k = 0; k < 8; k++) {
                printf(" %s %.0f", kinds[k], (double)ds.fifo[k] * per);
                all += (double)ds.fifo[k] * per;
            }
            printf("; state %.0f, all %.0f\n", all - (double)ds.fifo[7] * per, all);
            printf("bench: tokens a frame: %.1f (%.1f after no other command, %.1f started a batch, %.1f alone); "
                   "texture cache invalidations %.1f; the transform unit's flushes %.1f\n", ds.tokens * per,
                   ds.tokens_idle * per, ds.token_breaks * per, ds.token_alone * per, ds.tex_invalidates * per,
                   ds.flushes * per);
            printf("bench: Dolphin's batches a frame (a model: a primitive after a change of state starts one): "
                   "%.1f primitives, %.1f batches; started by", ds.primitives * per, ds.batches * per);
            for (k = 0; k < 7; k++) {
                printf(" %s %.1f (%.1f alone)", kinds[k], ds.batch_breaks[k] * per, ds.batch_alone[k] * per);
            }
            printf("\n");
        }
        {
            // the copies out of the EFB a frame by kind, in bytes (the display copy, 640x480 into the XFB, is
            // one a frame whatever the rest)
            WlGxTargetStats ts;
            double per = 1.0 / ((double)runs * frames);

            wl_gx_target_stats(&ts, false);
            printf("bench: EFB copy bytes a frame: park %.0f, park depth %.0f, resolve %.0f, kept frames %.0f, "
                   "squeeze %.0f, all %.0f (%.2f copies); parks %.2f (%.2f over the bars alone), restores %.2f "
                   "(%.0f pixels), bar clears %.2f, clear quads %.2f (%.0f pixels)\n",
                   (double)ts.park_bytes * per, (double)ts.depth_bytes * per, (double)ts.resolve_bytes * per,
                   (double)xs.efb_copy_bytes * per, (double)ts.squeeze_bytes * per,
                   (double)(ts.park_bytes + ts.depth_bytes + ts.resolve_bytes + xs.efb_copy_bytes + ts.squeeze_bytes) *
                       per,
                   (double)xs.efb_copies * per, ts.parks * per, ts.bars_parks * per, ts.restores * per,
                   (double)ts.restored_pixels * per, ts.bar_clears * per, ts.clears * per,
                   (double)ts.clear_pixels * per);
        }
    }
    {
        WlNv2aGxStats gs;

        wl_nv2a_gx_stats(g_gx, &gs);
        printf("bench: reads of the picture being drawn that no park served in all runs: %u\n",
               (unsigned)gs.screen_reads_unserved);
        printf("bench: %u draws (%u vertices) through GX's transform unit in all runs (%u lit by it), %u more for "
               "their position alone (%u of them, %u vertices, read it from the vertex cache)\n",
               (unsigned)gs.xf_draws, (unsigned)gs.xf_vertices, (unsigned)gs.xf_lit_draws,
               (unsigned)gs.xf_position_draws, (unsigned)gs.position_indexed_draws,
               (unsigned)gs.position_indexed_vertices);
        vertex_cache_line("bench: ");
        commit_sync_line("bench: ");
        texture_cache_line("bench: ");
        psh_cache_line("bench: ");
        printf("bench: texture binds: %u draws kept the draw before's textures; %u textures bound to stages, %u GX "
               "objects (alphas apart included) kept as made before\n",
               (unsigned)gs.textures_kept, (unsigned)gs.texture_stages, (unsigned)gs.texture_objects_kept);
        {
            // (where each draw's vertices were transformed, a frame)
            double per = 1.0 / ((double)runs * frames);
            unsigned w;

            printf("bench: the draws' ways a frame (draws, vertices, vertices a draw, FIFO bytes, bytes a vertex):\n");
            for (w = 0; w < WL_NV2A_GX_XF_WHYS; w++) {
                if (gs.xf_why_draws[w] != 0) {
                    printf("bench:   %-32s %9.1f %10.1f %7.1f %10.0f %6.2f\n", g_xf_whys[w], gs.xf_why_draws[w] * per,
                           gs.xf_why_vertices[w] * per, (double)gs.xf_why_vertices[w] / gs.xf_why_draws[w],
                           (double)gs.xf_why_bytes[w] * per,
                           gs.xf_why_vertices[w] != 0 ? (double)gs.xf_why_bytes[w] / gs.xf_why_vertices[w] : 0.0);
                }
            }
        }
        if (g_xf_programs) {
            double per = 1.0 / ((double)runs * frames);
            unsigned i;

            qsort(g_xf_rows, g_xf_row_count, sizeof g_xf_rows[0], xf_row_order);
            printf("bench: by program a frame (hash, way, draws, vertices):\n");
            for (i = 0; i < g_xf_row_count; i++) {
                printf("bench:   %08lx %-32s %9.1f %10.1f\n", g_xf_rows[i].hash, g_xf_whys[g_xf_rows[i].why],
                       (double)g_xf_rows[i].draws * per, (double)g_xf_rows[i].vertices * per);
            }
        }
    }
    printf("bench: the best run a frame: pusher %.3f ms, draws %.3f, clears and frames %.3f, memory records %.3f\n",
           (best - best_draws - best_others - best_memory) * 1000.0 / frames, best_draws * 1000.0 / frames,
           best_others * 1000.0 / frames, best_memory * 1000.0 / frames);
    {
        WlNv2aGxStats fs;

        wl_nv2a_gx_stats(g_gx, &fs);
        printf("bench: %u vertices made by fused batches in all runs\n", (unsigned)fs.vertices_fused);
        printf("bench: made vertices read by index: %u draws, %u vertices sent, %u slots made; %u draws refused, "
               "%u unmatched; %u fences, %u waits, %u laps; %llu bytes of slots written; %u draws (%u vertices) of "
               "five words or fewer; GX's vertex cache invalidated %u times, %u for the ring (%u chunks entered again "
               "too soon)\n",
               (unsigned)fs.made_draws, (unsigned)fs.made_sent, (unsigned)fs.made_vertices, (unsigned)fs.made_refused,
               (unsigned)fs.made_unmatched, (unsigned)fs.made_fences, (unsigned)fs.made_waits, (unsigned)fs.made_laps,
               (unsigned long long)fs.made_bytes, (unsigned)fs.made_small_draws, (unsigned)fs.made_small_vertices,
               (unsigned)fs.vc_invalidates, (unsigned)fs.made_invalidates, (unsigned)fs.made_near);
    }
    fused_forms_print();
    wl_nv2a_gx_destroy(g_gx);
    return 0;
}

static void fused_seen(void *user, unsigned long hash, const WlXboxVshFusedKey *key, unsigned vertices, bool fused) {
    unsigned n;

    (void)user;
    for (n = 0; n < g_form_count; n++) {
        if (g_forms[n].hash == hash && memcmp(&g_forms[n].key, key, sizeof *key) == 0) {
            g_forms[n].vertices += vertices;
            g_forms[n].fused = g_forms[n].fused || fused;
            return;
        }
    }
    if (g_form_count < FUSED_FORMS_MAX) {
        g_forms[g_form_count].hash = hash;
        g_forms[g_form_count].key = *key;
        g_forms[g_form_count].vertices = vertices;
        g_forms[g_form_count++].fused = fused;
    }
}

static int usage(void) {
    fprintf(stderr, "       (the TV's picture) [--png-tv DIR] [--tv-filter A,B,C,D,E,F,G] [--tv-lines N] [--tv-gamma G] [--wide]\n");
    fprintf(stderr, "       (the console's set-up: the capture's own unless) [--setup FILE] [--no-setup]\n");
    fprintf(stderr, "usage: xbox_nv2a_replay CAPTURE [-v | -vv] [--png-gx DIR] [--efb-after N DIR] [--gx-dump N] [--gx-dump-all] [--gx-scan] "
                    "[--gx-textures DIR] [--psh-dump N] [--programs FILE] [--textures-mb N] [--vertex-cache-kb N] [--watch] [--tex-time] [--bench N] [--model-only] [--xf-programs] "
                    "[--stream] [--cpu-transform] [--depth-check] [--no-fused] [--no-fused-xf] [--no-prefetch] [--fused-forms] [--no-xf-light] [--xf-safe] [--ci-mip-linear] [--overlap] [--png-alpha] [--survey] [--stencil-sw] [--fresh-backend]\n");
    return 2;
}

// the flight recorder's text into a file (WL_XB_FLIGHT)
static bool flight_sink(void *user, const char *bytes, size_t n) {
    return fwrite(bytes, 1, n, user) == n;
}

int main(int argc, char **argv) {
    const char *path = NULL;
    bool gx = false, fifo_failed = false;
    uint8_t *data;
    long size;
    FILE *f;
    int i;
    Tee tee;
    WlNv2aBackend backend;
    WlNv2aReplayHooks hooks;
    WlNv2aReplayInfo info;
    WlResult result;
    void *arena = NULL;
    bool watch = false;
    // (WL_XB_FLIGHT=<file>: the flight recorder over the replay's draws, its text there at the end: nv2a_flight.h)
    const char *flight = getenv("WL_XB_FLIGHT");

    // (the summary's lines whole: the log writes to stderr unbuffered, and a piped stdout flushed mid-line would
    // let a log line land inside one)
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (flight != NULL && flight[0] != '\0') {
        wl_nv2a_flight_start(WL_NV2A_FLIGHT_DRAWS, false);
    }
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) {
            g_verbosity = 1;
        } else if (strcmp(argv[i], "-vv") == 0) {
            g_verbosity = 2;
        } else if (strcmp(argv[i], "--png-gx") == 0 && i + 1 < argc) {
            g_png_dir = argv[++i];
            gx = true;
        } else if (strcmp(argv[i], "--png-tv") == 0 && i + 1 < argc) {
            g_tv_dir = argv[++i];
            gx = true;
        } else if (strcmp(argv[i], "--tv-filter") == 0 && i + 1 < argc) {
            g_cli_tv_filter = true;
            if (!tv_filter(argv[++i])) {
                return usage();
            }
        } else if (strcmp(argv[i], "--tv-lines") == 0 && i + 1 < argc) {
            g_tv_copy.lines = (uint32_t)strtoul(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--tv-gamma") == 0 && i + 1 < argc) {
            double gm = atof(argv[++i]);
            g_tv_copy.gamma10 = (uint32_t)(gm * 10.0 + 0.5);
            if (g_tv_copy.gamma10 != 10u && g_tv_copy.gamma10 != 17u && g_tv_copy.gamma10 != 22u) {
                return usage();
            }
        } else if (strcmp(argv[i], "--wide") == 0) {
            g_wide = g_cli_wide = true;
        } else if (strcmp(argv[i], "--setup") == 0 && i + 1 < argc) {
            g_setup_file = argv[++i];
        } else if (strcmp(argv[i], "--no-setup") == 0) {
            S.none = true;
        } else if (strcmp(argv[i], "--efb-after") == 0 && i + 2 < argc && g_efb_after_count < EFB_AFTER_MAX) {
            g_efb_after[g_efb_after_count].draw = (uint32_t)strtoul(argv[++i], NULL, 0);
            g_efb_after[g_efb_after_count++].dir = argv[++i];
            gx = true;
        } else if (strcmp(argv[i], "--gx-dump-all") == 0) {
            g_gx_dump_all = true;
        } else if (strcmp(argv[i], "--gx-scan") == 0) {
            g_gx_scan = true;
        } else if (strcmp(argv[i], "--fifo-check") == 0) {
            gx = true;
            wl_host_gx_fifo_check(true);
        } else if (strcmp(argv[i], "--gx-textures") == 0 && i + 1 < argc) {
            g_gx_textures_dir = argv[++i];
        } else if (strcmp(argv[i], "--gx-dump") == 0 && i + 1 < argc && g_gx_dump_count < EFB_AFTER_MAX) {
            g_gx_dump[g_gx_dump_count++] = (uint32_t)strtoul(argv[++i], NULL, 0);
            gx = true;
        } else if (strcmp(argv[i], "--psh-dump") == 0 && i + 1 < argc && g_psh_dump_count < EFB_AFTER_MAX) {
            g_psh_dump[g_psh_dump_count++] = (uint32_t)strtoul(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--png-alpha") == 0) {
            g_png_alpha = true;
        } else if (strcmp(argv[i], "--fresh-backend") == 0) {
            g_fresh_backend = true;
        } else if (strcmp(argv[i], "--stencil-sw") == 0) {
            g_stencil_sw = true;
        } else if (strcmp(argv[i], "--survey") == 0) {
            g_survey = true;
            gx = true;
        } else if (strcmp(argv[i], "--xf-programs") == 0) {
            g_xf_programs = true;
        } else if (strcmp(argv[i], "--overlap") == 0) {
            g_gcfg.overlap = g_cli_overlap = true;
        } else if (strcmp(argv[i], "--model-only") == 0) {
            g_model_only = true;
        } else if (strcmp(argv[i], "--bench") == 0 && i + 1 < argc) {
            g_bench = (unsigned)strtoul(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--programs") == 0 && i + 1 < argc) {
            g_programs = fopen(argv[++i], "w");
            if (g_programs == NULL) {
                fprintf(stderr, "cannot write %s\n", argv[i]);
                return 1;
            }
            fprintf(g_programs, "/* NV2A vertex programs a capture drew with (xbox_nv2a_replay --programs) */\n");
        } else if (strcmp(argv[i], "--textures-mb") == 0 && i + 1 < argc) {
            g_cli_textures = true;
            g_gcfg.textures.arena_bytes = (size_t)strtoul(argv[++i], NULL, 0) << 20;
            arena = g_gcfg.textures.arena_bytes != 0 ? malloc(g_gcfg.textures.arena_bytes) : NULL;
            g_gcfg.textures.arena = arena;
        } else if (strcmp(argv[i], "--vertex-cache-kb") == 0 && i + 1 < argc) {
            g_cli_vcache = true;
            g_gcfg.vertices.arena_bytes = (size_t)strtoul(argv[++i], NULL, 0) << 10;
            g_gcfg.vertices.arena = g_gcfg.vertices.arena_bytes != 0 ? malloc(g_gcfg.vertices.arena_bytes) : NULL;
        } else if (strcmp(argv[i], "--watch") == 0) {
            watch = true;
        } else if (strcmp(argv[i], "--tex-time") == 0) {
            g_tex_time = true;
        } else if (strcmp(argv[i], "--gxsoft-float") == 0) {
            g_gxsoft_float = true;
        } else if (strcmp(argv[i], "--no-xf-light") == 0) {
            g_gcfg.no_xf_light = g_cli_no_xf_light = true;
        } else if (strcmp(argv[i], "--xf-safe") == 0) {
            wl_gx_direct_set_xf_flush_safe(true);
        } else if (strcmp(argv[i], "--ci-mip-linear") == 0) {
            wl_gx_set_ci_mip_linear(true);
        } else if (strcmp(argv[i], "--no-xf-skin") == 0) {
            g_gcfg.no_xf_skin = g_cli_no_xf_skin = true;
        } else if (strcmp(argv[i], "--psh-drops") == 0) {
            g_psh_drops = true;
        } else if (strcmp(argv[i], "--depth-check") == 0) {
            g_depth_check = true;
            g_gcfg.depth_check = true;
        } else if (strcmp(argv[i], "--no-fused") == 0) {
            g_gcfg.no_fused = true;
        } else if (strcmp(argv[i], "--no-fused-xf") == 0) {
            g_gcfg.no_fused_xf = g_cli_no_fused_xf = true;
        } else if (strcmp(argv[i], "--no-prefetch") == 0) {
            wl_nv2a_set_prefetch(false);
        } else if (strcmp(argv[i], "--fused-forms") == 0) {
            g_fused_forms = true;
            g_gcfg.fused_seen = fused_seen;
        } else if (strcmp(argv[i], "--cpu-transform") == 0) {
            g_gcfg.no_xf = g_cli_no_xf = true;
        } else if (strcmp(argv[i], "--stream") == 0) {
            g_stream = true;
        } else if (argv[i][0] == '-' || path != NULL) {
            return usage();
        } else {
            path = argv[i];
        }
    }
    if (path == NULL) {
        return usage();
    }
    f = fopen(path, "rb");
    if (f == NULL || fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fprintf(stderr, "cannot read %s\n", path);
        return 1;
    }
    data = malloc((size_t)size + 1u);
    if (data == NULL || fread(data, 1, (size_t)size, f) != (size_t)size) {
        fprintf(stderr, "cannot read %s\n", path);
        return 1;
    }
    fclose(f);
    setup_load(data, (size_t)size);
    setup_apply_early();
    if (wl_host_gx_fifo_checking()) {
        // (the arenas, and each block the backend allocates: its textures, render targets and made-vertex
        // ring, its vertex arrays)
        if (g_gcfg.textures.alloc == NULL) {
            g_gcfg.textures.alloc = checked_alloc;
            g_gcfg.textures.release = checked_release;
            g_gcfg.textures.user = (void *)"a texture block";
        }
        if (g_gcfg.vertices.alloc == NULL) {
            g_gcfg.vertices.alloc = checked_alloc;
            g_gcfg.vertices.release = checked_release;
            g_gcfg.vertices.user = (void *)"a vertex array block";
        }
        wl_gx_fifo_check_memory(g_gcfg.textures.arena, g_gcfg.textures.arena_bytes, "the textures' arena");
        wl_gx_fifo_check_memory(g_gcfg.vertices.arena, g_gcfg.vertices.arena_bytes, "the vertex arrays' arena");
    }
    if (watch && size >= 16) {
        g_gcfg.textures.watch = watch_arm;
        g_gcfg.textures.written = watch_written;
        g_gcfg.vertices.watch = watch_arm;
        g_gcfg.vertices.written = watch_written;
        g_page_count = wl_rd_le32(data + 12) >> 12; // (the header's RAM size)
        g_page_epoch = calloc(g_page_count != 0 ? g_page_count : 1u, sizeof *g_page_epoch);
    }
    if (g_bench != 0) {
        return bench(data, (size_t)size, g_bench);
    }

    memset(&tee, 0, sizeof tee);
    wl_nv2a_recorder_init(&g_recorder);
    g_recorder.verbosity = g_verbosity;
    g_recorder.print = print_line;
    wl_nv2a_recorder_backend(&g_recorder, &tee.b[tee.count++]);
    if (gx) {
        WlGxSoftConfig scfg;

        memset(&scfg, 0, sizeof scfg);
        scfg.frame = on_gx_frame;
        scfg.draw = on_gx_draw;
        if (g_tv_dir != NULL) {
            scfg.tv = on_gx_tv;
            scfg.tv_copy = g_tv_copy;
            if (scfg.tv_copy.gamma10 == 0u) {
                scfg.tv_copy.gamma10 = 10u; // (the filter given or the default's, below)
            }
            if (memcmp(scfg.tv_copy.vfilter, (uint8_t[7]){0}, 7) == 0) {
                WlGxSoftDisplayCopy d;
                wl_gxsoft_display_copy_default(&d);
                memcpy(scfg.tv_copy.vfilter, d.vfilter, sizeof d.vfilter);
            }
        }
        if (g_wide) {
            wl_host_gx_set_widescreen(true); // (before the backend asks to draw narrow)
        }
        bisect_from_env();
        setup_switch_files();
        if (wl_gx_init() != WL_OK || wl_gxsoft_attach(&scfg) != WL_OK ||
            (setup_backend_switches(), g_gx = wl_nv2a_gx_create(gx_config())) == NULL) {
            fprintf(stderr, "no memory for the GX backend\n");
            return 1;
        }
        if (getenv("WL_GXSOFT_CLIP") == NULL) {
            // (the console's clip model unless asked: --gxsoft-float)
            wl_gxsoft_clip_model(g_gxsoft_float ? WL_GXSOFT_CLIP_FLOAT : WL_GXSOFT_CLIP_HARDWARE);
        }
        setup_apply_late();
        wl_nv2a_gx_backend(g_gx, &tee.b[tee.count++]);
        if (g_stencil_sw) {
            WlGxSoftPixelTest pt = {stencil_test, stencil_result, &g_stencil, NULL};

            if (wl_nv2a_stencil_sw_init(&g_stencil, WL_GXSOFT_EFB_WIDTH, WL_GXSOFT_EFB_HEIGHT) != WL_OK) {
                fprintf(stderr, "no memory for the stencil\n");
                return 1;
            }
            wl_gxsoft_pixel_test(&pt);
        }
        if (g_gx_dump_count != 0 || g_gx_scan) {
            wl_host_gx_direct_hook(on_gx_primitive, NULL);
        }
    }
    memset(&backend, 0, sizeof backend);
    backend.user = &tee;
    backend.clear = tee_clear;
    backend.draw = tee_draw;
    backend.frame_done = tee_frame;
    backend.flip = tee_flip;
    backend.state_load = tee_state_load;
    memset(&hooks, 0, sizeof hooks);
    hooks.created = on_created;
    hooks.flip = on_flip;
    if (g_page_epoch != NULL) {
        hooks.memory = on_memory;
    }
    result = replay(data, (size_t)size, &backend, &hooks, &info);
    if (result != WL_OK) {
        fprintf(stderr, "%s: %s\n", path, wl_result_name(result));
        return 1;
    }
    printf("\n%s: RAM %u MiB; %u MMIO writes, %u vertical blanks, %u memory blocks (%llu bytes), %u flips\n", path,
           (unsigned)(info.ram_bytes >> 20), (unsigned)info.writes, (unsigned)info.vblanks, (unsigned)info.blocks,
           (unsigned long long)info.block_bytes, (unsigned)info.flips);
    if (info.backend_bytes != 0) {
        printf("backend state: %u bytes, %s\n", (unsigned)info.backend_bytes,
               info.backend_loaded ? "taken (the fits and stencil bit the title's run had)"
                                   : g_fresh_backend ? "left out (--fresh-backend)" : "not taken (another build's)");
    }
    printf("model: %u kicks, %u words, %u methods (%u not handled), %u jumps, %u calls, %u pusher errors\n",
           (unsigned)info.stats.kicks, (unsigned)info.stats.words, (unsigned)info.stats.methods,
           (unsigned)info.stats.unhandled, (unsigned)info.stats.jumps, (unsigned)info.stats.calls,
           (unsigned)info.stats.pusher_errors);
    printf("       %u draws, %u vertices, %u clears, %u frames, %u flips; %u semaphores, %u notifies, %u reports\n",
           (unsigned)info.stats.draws, (unsigned)info.stats.vertices, (unsigned)info.stats.clears,
           (unsigned)info.stats.frames, (unsigned)info.stats.flips, (unsigned)info.stats.semaphores,
           (unsigned)info.stats.notifies, (unsigned)info.stats.reports);
    printf("       %u stencil draws, %u fixed-function draws, %u memory misses, %u unmet acquires\n",
           (unsigned)info.stats.stencil_draws, (unsigned)info.stats.fixed_function_draws,
           (unsigned)info.stats.memory_misses, (unsigned)info.stats.acquires_unmet);
    printf("recorder: digest %016llx\n", (unsigned long long)g_recorder.digest);
    if (g_gx != NULL) {
        WlNv2aGxStats gs;
        WlGxSoftStats ss;
        unsigned bit;

        wl_nv2a_gx_present(g_gx);
        wl_nv2a_gx_stats(g_gx, &gs);
        wl_nv2a_fb_status(); // (the draws by kind and the fallbacks taken, as the console's status: nv2a_fallback.h)
        vertex_cache_line("");
        commit_sync_line("");
        texture_cache_line("");
        psh_cache_line("");
        wl_gxsoft_stats(&ss);
        printf("gx backend: %u draws, %u perspective (%u fits made, %u shared, %u of them kept), %u into targets (%u without one), "
               "%u stencil skipped, %u programs beyond GX, %u approximated, %u clears (%u quads), %u frames\n",
               (unsigned)gs.draws, (unsigned)gs.perspective_draws, (unsigned)gs.fits_made, (unsigned)gs.fits_shared,
               (unsigned)gs.fits_memo, (unsigned)gs.target_draws,
               (unsigned)gs.target_skipped, (unsigned)gs.stencil_skipped, (unsigned)gs.programs_unusable,
               (unsigned)gs.approximations, (unsigned)gs.clears, (unsigned)gs.quad_clears, (unsigned)gs.frames);
        // (fit-reuse: nv2a_gx.h's fits_writer)
        printf("gx fits: %u passes over a depth written from their vertices took its fit, %u of them tested it with "
               "their transform's fit moved since (z fails most pixels with it: fitreuseold); %u z-equal passes over "
               "vertices no depth-writing draw had\n",
               (unsigned)gs.fits_writer, (unsigned)gs.fits_writer_differ, (unsigned)gs.fits_pass_alone);
        // (pass-route: nv2a_gx.h's pass_split_draws)
        printf("gx passes: %u passes (%u vertices) made another way than a pass before them over the same vertices "
               "(unit->world %u, unit->processor %u, world->unit %u, world->processor %u, processor->unit %u, "
               "processor->world %u); %u draws (%u vertices) the unit could make made by the processor for their "
               "surface's other passes (passrouteold: none)\n",
               (unsigned)gs.pass_split_draws, (unsigned)gs.pass_split_vertices, (unsigned)gs.pass_split_ways[0][1],
               (unsigned)gs.pass_split_ways[0][2], (unsigned)gs.pass_split_ways[1][0], (unsigned)gs.pass_split_ways[1][2],
               (unsigned)gs.pass_split_ways[2][0], (unsigned)gs.pass_split_ways[2][1], (unsigned)gs.pass_routed_draws,
               (unsigned)gs.pass_routed_vertices);
        {
            // (the approximated draws by their first reason: nv2a_gx.h's approx_why)
            char top[1024];

            wl_nv2a_gx_approx_top(&gs, WL_NV2A_GX_APPROX_WHYS, top, sizeof top);
            printf("approximated by reason: %s\n", top);
        }
        if (wl_nv2a_geocheck_on()) {
            // (the geometry's checks: xbox/gpu/nv2a_geocheck.h; WL_XB_GEOCHECK=1 checks every draw)
            char geometry[1024];

            wl_nv2a_geocheck_text(geometry, sizeof geometry, false);
            printf("geometry: %s\n", geometry);
        }
        if (flight != NULL && flight[0] != '\0' && wl_nv2a_flight_on) {
            FILE *ff = fopen(flight, "w");
            uint32_t bytes = 0;

            if (ff == NULL || wl_nv2a_flight_text(flight_sink, ff, "replay", &bytes) != WL_OK) {
                printf("flight: %s not written\n", flight);
            } else {
                printf("flight: %s, %u draws, %u KB\n", flight, wl_nv2a_flight_draws_kept(), (unsigned)(bytes >> 10));
            }
            if (ff != NULL) {
                fclose(ff);
            }
        }
        // (the draws blended by MAX or MIN by what GX makes of them: xbox/gpu/nv2a_gx.c blend_max_draw)
        printf("blend: max %u exact by two passes a primitive (%u primitives), %u over the whole draw, %u approximated; "
               "min %u approximated\n", (unsigned)gs.blend_max_split, (unsigned)gs.blend_max_pieces,
               (unsigned)gs.blend_max_whole, (unsigned)gs.blend_max_one, (unsigned)gs.blend_min);
        // (the stencil's draws by what GX makes of them: xbox/gpu/nv2a_stencil.h, wl_nv2a_stencil_plan)
        printf("stencil: %u exact (%u second-bit marks, %u tests), %u no-op, %u never drawn, %u ignored; the second "
               "bit's depth %u saved, %u restored, %u without memory\n",
               (unsigned)gs.stencil_exact, (unsigned)gs.stencil_second_marks, (unsigned)gs.stencil_second_tests,
               (unsigned)gs.stencil_noop, (unsigned)gs.stencil_never, (unsigned)gs.stencil_ignored,
               (unsigned)gs.stencil_depth_saves, (unsigned)gs.stencil_depth_restores, (unsigned)gs.stencil_save_failed);
        if (g_depth_check) {
            printf("depth check: %u perspective draws checked, %u beyond %.0f steps, %u nearer by more, the most "
                   "%.0f steps nearer; %u screen-space draws with depths clamped\n",
                   (unsigned)g_depth_checked, (unsigned)g_depth_beyond, (double)DEPTH_CHECK_STEPS,
                   (unsigned)g_depth_nearer_draws, (double)g_depth_worst_nearer, (unsigned)g_depth_clamped_draws);
        }
        printf("            %u programs' signed sums made unsigned, %u textures with border addressing clamped, "
               "%u targets stored to after their image\n",
               (unsigned)gs.programs_unbiased, (unsigned)gs.border_clamped, (unsigned)gs.targets_written);
        printf("            %u draws (%u vertices) through GX's transform unit, %u more for their position alone; "
               "%u with a projective coordinate GX divides at each pixel; %u vertices of indexed draws reused\n",
               (unsigned)gs.xf_draws, (unsigned)gs.xf_vertices, (unsigned)gs.xf_position_draws,
               (unsigned)gs.projected_draws, (unsigned)gs.vertices_reused);
        printf("            %u vertices made by fused batches; %u draws (%u vertices) of them lit by GX from the "
               "normal sent, %u (%u vertices) with coordinates GX made from an input\n",
               (unsigned)gs.vertices_fused, (unsigned)gs.skin_lit_draws, (unsigned)gs.skin_lit_vertices,
               (unsigned)gs.xf_texgen_draws, (unsigned)gs.xf_texgen_vertices);
        printf("            %u draws lit by GX's transform unit (%u skinned), %u of them with a light's colour over 1 "
               "(clamped at 255: GX makes the normal of unit length), %u colours left to the processor (a normal not of "
               "unit length); %u indexed draws spanning 65536 elements\n",
               (unsigned)gs.xf_lit_draws, (unsigned)gs.skin_lit_draws, (unsigned)gs.xf_lit_over, (unsigned)gs.xf_lit_nonunit,
               (unsigned)gs.index_ffff_draws);
        printf("            %u draws counted without drawing (they write nothing; %u depth-tested after %u syncs, %u hidden on "
               "the grid read again finer, %u of them seen there), %u skipped; %u kept the raster state, %u the textures, "
               "%u the pixel program\n",
               (unsigned)gs.unwritten_counted, (unsigned)gs.queries_tested, (unsigned)gs.query_syncs,
               (unsigned)gs.queries_refined, (unsigned)gs.queries_refound, (unsigned)gs.unwritten_skipped,
               (unsigned)gs.raster_kept, (unsigned)gs.textures_kept, (unsigned)gs.combiners_kept);
        printf("software GX: %u primitives, %u triangles (%u culled, %u clipped), %u pixels, %u written, %u copies, "
               "%u restores (%u pixels), %u clears, %u frames, %u textures decoded\n",
               (unsigned)ss.draws, (unsigned)ss.triangles, (unsigned)ss.culled, (unsigned)ss.clipped,
               (unsigned)ss.pixels, (unsigned)ss.written, (unsigned)ss.copies, (unsigned)ss.restores, (unsigned)ss.restored,
               (unsigned)ss.clears, (unsigned)ss.frames, (unsigned)ss.textures_decoded);
        {
            // (the made draws' triangles GX cannot colour right: xbox/gpu/nv2a_clip.h)
            const WlNv2aClipCounts *cc = wl_nv2a_gx_clip_counts(g_gx);

            printf("             clip: %u made draws (%u triangles): %u across w 0 with colours that differ, %u with GX's "
                   "colours off; %u draws cut (%u triangles into %u, %u closing vertices), %u left whole (writing the depth or over it)\n",
                   (unsigned)cc->draws, (unsigned)cc->triangles, (unsigned)cc->straddling, (unsigned)cc->affine,
                   (unsigned)cc->cut_draws, (unsigned)cc->cut_triangles, (unsigned)cc->sent_triangles,
                   (unsigned)cc->padded_vertices, (unsigned)cc->uncut_draws);
            printf("             clip geometry: %u triangles NaN (%u dropped), %u across the near plane, %u beyond the "
                   "clipper's range; %u draws (%u triangles) cut for it, %u triangles through the processor (%u more in "
                   "batches sent whole); by index "
                   "%u looked at, %u clear by box, %u by corners, %u sent (%u vertices)\n",
                   (unsigned)cc->nonfinite, (unsigned)cc->dropped, (unsigned)cc->near, (unsigned)cc->huge,
                   (unsigned)cc->geometry_draws, (unsigned)cc->geometry_cut, (unsigned)cc->tail_triangles,
                   (unsigned)cc->resumed_triangles,
                   (unsigned)cc->xf_draws, (unsigned)cc->xf_boxed, (unsigned)cc->xf_cornered, (unsigned)cc->xf_sent,
                   (unsigned)cc->xf_sent_vertices);
        }
        // (the console's clipping cases: wl/gxsoft's WlGxSoftDraw, WL_GXSOFT_CLIP=hw draws them as the console)
        printf("             clipping: %u triangles across w 0 with colours that differ (in %u primitives: HW2 errata "
               "1.2), %u truly clipped (beyond the guard band or a depth plane)\n",
               (unsigned)ss.straddling, (unsigned)ss.straddling_draws, (unsigned)ss.true_clipped);
        for (bit = 0; bit < WL_GXSOFT_ISSUES; bit++) {
            if (ss.issue_draws[bit] != 0) {
                printf("             %u primitives: %s\n", (unsigned)ss.issue_draws[bit], wl_gxsoft_issue_name(bit));
            }
        }
        {
            // (what the console's FIFO would carry: vertices of the size the layout makes GX read,
            // primitives of the vertices they said)
            const WlHostGxDirect *st = wl_host_gx_direct();
            const WlGxDirectLayout *l = &st->wire_first_layout;

            printf("GX wire: %u vertices of the wrong size, %u primitives short", (unsigned)st->wire_mismatches,
                   (unsigned)st->short_draws);
            if (st->wire_mismatches != 0) {
                printf("; the first in draw %u: %u bytes sent, %u read (0: no layout GX can describe); layout "
                       "indexed %04x colours %u texcoords %02x s %02x generated %02x projected %02x lit %x",
                       (unsigned)st->wire_first_draw, (unsigned)st->wire_first_sent, (unsigned)st->wire_first_read,
                       l->indexed, l->colors, l->texcoords, l->texcoord_s, l->texcoords_generated,
                       l->texcoords_projected, l->lit);
            }
            printf("\n");
            if (g_gx_scan) {
                printf("GX scan: %lu of %lu vertices with a float GX may not take; %lu primitives (%lu vertices) "
                       "with a gap in their texture coordinates\n",
                       g_gx_scan_issues, g_gx_scan_vertices, g_gx_scan_gaps, g_gx_scan_gap_vertices);
            }
            for (bit = 0; bit < WL_GX_CHECKS; bit++) {
                if (st->check_draws[bit] != 0) {
                    printf("GX check: %u primitives (the first %u of %u): %s\n", (unsigned)st->check_draws[bit],
                           (unsigned)st->check_first_draw[bit], (unsigned)st->stats.draws, wl_gx_check_name(bit));
                }
            }
        }
        if (wl_host_gx_fifo_checking()) {
            const WlGxFifoCheck *fc = wl_host_gx_fifo_check_result();
            const WlGxDirectLayout *l = &fc->first_layout;

            printf("FIFO check: %llu primitives, %llu vertices, %llu bytes read as GX reads them; %u desyncs, %u "
                   "primitives read otherwise, %u unchecked (libogc's vertex calls)\n",
                   (unsigned long long)fc->primitives, (unsigned long long)fc->vertices, (unsigned long long)fc->bytes,
                   (unsigned)fc->desyncs, (unsigned)fc->mismatches, (unsigned)fc->unchecked);
            if (fc->desyncs + fc->mismatches != 0) {
                printf("FIFO check: the first: %s; layout indexed %04x colours %u (register %x) texcoords %02x s %02x "
                       "generated %02x projected %02x sphere %02x lit %x\n",
                       fc->first, l->indexed, l->colors, l->colors_register, l->texcoords, l->texcoord_s,
                       l->texcoords_generated, l->texcoords_projected, l->texcoords_sphere, l->lit);
                fifo_failed = true;
            }
            printf("FIFO check: %u draws' texture maps; %u read two maps sharing texture memory (%u on a half in "
                   "use), %u read a texture GX refuses\n",
                   (unsigned)fc->maps_checked, (unsigned)fc->tmem_overlaps, (unsigned)fc->tmem_overlaps_used,
                   (unsigned)fc->textures_refused);
            if (fc->tmem_overlaps != 0) {
                unsigned pair;

                printf("FIFO check: the first sharing (draw %u): %s; the pairs:", (unsigned)fc->tmem_first_draw,
                       fc->tmem_first);
                for (pair = 0; pair < 64u; pair++) {
                    if ((fc->tmem_pairs >> pair) & 1u) {
                        printf(" %u+%u", pair / 8u, pair % 8u);
                    }
                }
                printf("\n");
                fifo_failed = true;
            }
            if (fc->textures_refused != 0) {
                printf("FIFO check: the first refused (draw %u): %s\n", (unsigned)fc->texture_first_draw,
                       fc->texture_first);
                fifo_failed = true;
            }
            // (Dolphin's reading of the texture memory, and where libogc's regions never put a texture: told,
            // not failed: neither is the hardware's rule known)
            printf("FIFO check: by Dolphin's footprints %u draws read two maps sharing texture memory; %u read a "
                   "texture where libogc's regions never put one (%u 32-bit in one bank, %u 32-bit of two sizes, %u "
                   "colour-indexed in the TLUTs' bank)\n",
                   (unsigned)fc->tmem_footprint_overlaps, (unsigned)fc->tmem_unlike_libogc,
                   (unsigned)fc->tmem_unlike_why[0], (unsigned)fc->tmem_unlike_why[1],
                   (unsigned)fc->tmem_unlike_why[2]);
            if (fc->tmem_footprint_overlaps != 0) {
                printf("FIFO check: the first by footprint (draw %u): %s\n", (unsigned)fc->tmem_footprint_first_draw,
                       fc->tmem_footprint_first);
            }
            if (fc->tmem_unlike_libogc != 0) {
                printf("FIFO check: the first unlike libogc (draw %u): %s\n", (unsigned)fc->tmem_unlike_first_draw,
                       fc->tmem_unlike_first);
            }
            printf("FIFO check: Wii-strict, %u draws read a map whose halves cannot hold its texture (%u an even half "
                   "short of level 0, %u an odd half short of a 32-bit texture's other half or level 1)\n",
                   (unsigned)fc->tmem_strict, (unsigned)fc->tmem_strict_why[0], (unsigned)fc->tmem_strict_why[1]);
            if (fc->tmem_strict != 0) {
                printf("FIFO check: the first Wii-strict (draw %u): %s\n", (unsigned)fc->tmem_strict_first_draw,
                       fc->tmem_strict_first);
            }
            // (the SDK verifier's rule, a likely hang: failed)
            printf("FIFO check: %u draws read a colour-indexed texture blending two mip levels\n",
                   (unsigned)fc->ci_mip_linear);
            if (fc->ci_mip_linear != 0) {
                printf("FIFO check: the first blending a colour-indexed texture's levels (draw %u): %s\n",
                       (unsigned)fc->ci_mip_linear_first_draw, fc->ci_mip_linear_first);
                fifo_failed = true;
            }
            // (the TLUT slots by the console's rules: each entry copied 16 times, gx_shadow.h's wl_gx_shadow_tlut_tmem)
            printf("FIFO check: %u TLUT loads; %u colour-indexed maps read: %u through a slot a later load overwrote "
                   "(%u of slots 1-3), %u never loaded there, %u at an address the index's OR leaves; %u draws with a "
                   "slot sharing a map's memory\n",
                   (unsigned)fc->tlut_loads, (unsigned)fc->tlut_reads, (unsigned)fc->tlut_stomped,
                   (unsigned)fc->tlut_stomped_upper, (unsigned)fc->tlut_unloaded, (unsigned)fc->tlut_misaligned,
                   (unsigned)fc->tlut_tmem_overlaps);
            if (fc->tlut_first[0] != 0 || fc->tlut_misaligned != 0) {
                printf("FIFO check: the first wrong TLUT read (draw %u): %s\n", (unsigned)fc->tlut_first_draw,
                       fc->tlut_first);
                fifo_failed = true; // (wrong colours on the console)
            }
            printf("FIFO check: %llu indexed arrays read; %u outside their memory, %u in memory not told; the "
                   "farthest read %u bytes from its base\n",
                   (unsigned long long)fc->arrays_checked, (unsigned)fc->arrays_outside, (unsigned)fc->arrays_unknown,
                   (unsigned)fc->largest_reach);
            printf("FIFO check: %u commands inside a primitive; %u EFB copies, %u GX refuses\n",
                   (unsigned)fc->commands_inside, (unsigned)fc->copies_checked, (unsigned)fc->copies_refused);
            printf("FIFO check: GX's vertex cache invalidated %u times (%.1f a frame), %u right after an indexed "
                   "primitive (%u for the made ring, %u of its chunks entered again too soon)\n",
                   (unsigned)fc->vc_invalidates, gs.frames != 0 ? (double)fc->vc_invalidates / gs.frames : 0.0,
                   (unsigned)fc->vc_invalidates_after_indexed, (unsigned)gs.made_invalidates, (unsigned)gs.made_near);
            printf("FIFO check: GX's vertex cache (8 KB, 8 ways, by the model): %llu elements read by index, %llu lines "
                   "missed, %u read from a line written since GX cached it%s%s\n",
                   (unsigned long long)fc->vc_reads, (unsigned long long)fc->vc_misses, (unsigned)fc->vc_stale,
                   fc->vc_stale != 0 ? "; the first: " : "", fc->vc_stale != 0 ? fc->vc_stale_first : "");
            printf("FIFO check: GX's texture cache invalidated %u times (%.1f a frame; %u by the draw path, %u at "
                   "frames' starts), %u writes; %u draws sampling memory written since the last invalidate, %u of "
                   "them memory sampled before the write (stale lines); %u ranges not kept\n",
                   (unsigned)fc->tex_invalidates, gs.frames != 0 ? (double)fc->tex_invalidates / gs.frames : 0.0,
                   (unsigned)gs.tex_invalidates, (unsigned)gs.tex_invalidates_frame, (unsigned)fc->tex_writes,
                   (unsigned)fc->tex_unsynced, (unsigned)fc->tex_stale, (unsigned)fc->tex_ranges_lost);
            if (fc->tex_unsynced != 0) {
                printf("FIFO check: the first texture sampled with no invalidate after a write (draw %u): %s\n",
                       (unsigned)fc->tex_unsynced_first_draw, fc->tex_unsynced_first);
                fifo_failed = true;
            }
            printf("FIFO check: %u primitives send colour 1 without colour 0 (channel 1 reads a colour no vertex "
                   "sends on the console)\n",
                   (unsigned)fc->color1_alone);
            if (fc->color1_alone != 0) {
                printf("FIFO check: the first colour 1 alone: %s\n", fc->color1_alone_first);
                fifo_failed = true;
            }
            // (the texel coordinate space, GX.pdf 8.3.4 p64: wrapped or clamped wrongly by the setup unit on the
            // console, the texture smeared or striped across that triangle; the host does not wrap. Told, not failed:
            // a title's own data may have such triangles (Halo's: an off-screen one in a30, a one-colour
            // placeholder's in a10))
            printf("FIFO check: texel coordinates of %llu primitives: %u span over 128K texels, %u outside +/-64K on "
                   "an axis without the range bias (GX_CLAMP, GX_MIRROR) or not a number, %u right only through the "
                   "range bias (GX_REPEAT outside +/-64K), %u projected (s/q at the vertices: %u of them over), %u with "
                   "a q not above 0 (not measured); the largest span %.0f texels, the largest unbiased value %.0f\n",
                   (unsigned long long)fc->texel_prims, (unsigned)fc->texel_span_over,
                   (unsigned)fc->texel_absolute_over, (unsigned)fc->texel_biased, (unsigned)fc->texel_projected,
                   (unsigned)fc->texel_projected_over, (unsigned)fc->texel_unmeasured,
                   (double)fc->texel_span_largest, (double)fc->texel_absolute_largest);
            if (fc->texel_span_over + fc->texel_absolute_over != 0) {
                printf("FIFO check: the first texel coordinate out of range: %s; %u of the primitives out of range "
                       "only on textures of one colour (drawn the same wrapped)%s%s\n",
                       fc->texel_first, (unsigned)fc->texel_over_uniform,
                       fc->texel_visible_first[0] != 0 ? "; the first on a texture of more colours: " : "",
                       fc->texel_visible_first);
            }
            if (fc->arrays_outside != 0) {
                printf("FIFO check: the first array outside (draw %u): %s\n", (unsigned)fc->array_first_draw,
                       fc->array_first);
                fifo_failed = true;
            }
            if (fc->commands_inside != 0) {
                printf("FIFO check: the first command inside: %s\n", fc->command_first);
                fifo_failed = true;
            }
            if (fc->copies_refused != 0) {
                printf("FIFO check: the first copy refused: %s\n", fc->copy_first);
                fifo_failed = true;
            }
        }
        wl_nv2a_gx_destroy(g_gx);
        wl_gxsoft_detach();
    }
    if (g_survey) {
        unsigned n;

        printf("survey: %u features GX takes approximately\n", g_feature_count);
        for (n = 0; n < g_feature_count; n++) {
            printf("  %6u draws (first %u): %s\n", (unsigned)g_features[n].draws, (unsigned)g_features[n].first,
                   g_features[n].name);
        }
    }
    fused_forms_print();
    wl_xbox_vsh_native_check_status(); // (WL_XB_NATIVECHECK: vsh.h)
    if (g_stencil_sw) {
        printf("stencil (software): %llu pixels tested, %llu rejected, %llu changed\n",
               (unsigned long long)g_stencil.tested, (unsigned long long)g_stencil.rejected,
               (unsigned long long)g_stencil.written);
        wl_gxsoft_pixel_test(NULL);
        wl_nv2a_stencil_sw_free(&g_stencil);
    }
    if (g_programs != NULL) {
        printf("programs: %u distinct vertex programs written\n", g_program_count);
        fclose(g_programs);
    }
    free(data);
    free(arena);
    free(g_page_epoch);
    free(g_src.ram);
    return fifo_failed ? 3 : 0;
}
