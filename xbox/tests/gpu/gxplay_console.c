// SPDX-License-Identifier: MIT
// The console as a player of GX recordings (wl/platform/gx_record.h; a title's `do gxfifo <name>`, shots/<name>.gxf),
// as wl_gxplay.dol: a Homebrew Channel app that plays each line of its play list through the real GX
// (wl/platform/gx_replay.h: the frame's register file sent as commands, its memory moved into one pool, its
// commands with their addresses moved), reads the EFB back (an RGBA8 and a Z24X8 copy of all 640 x 528) and the
// picture's bands the frame's own copies wrote again, writes sd:/gxplay/out/<name>.gxo and its log
// (sd:/gxplay/logs/log-NN.log: a line a play, "GXPLAY DONE" at the end), then returns to the channel by itself.
//
// The play list (sd:/gxplay/plays.txt, or the argument list=<path>; first=<i> count=<n> play some of its lines): a
// play a line, "<name> <recording> [stop=N] [leave=LIST | only=LIST] [sync] [inval] [nohold]" (gx_replay.h), the
// recording's path under sd:/gxplay/ unless it names a device; '#' starts a comment (nohold: a command cut between
// records sent in pieces, as an earlier player did; its hang is gx_replay.h's). xbox/tools/gxplay.py writes the list and
// compares each .gxo with the host's play of the same recording (xbox/tools/gxfifo_play --against).
//
// GX is libogc's alone here (GX_Init over a FIFO of its own; no wl_gx_init: its rules, recorder and hang watcher
// would read our commands as a title's). A drain is a draw-sync token polled for at most DRAIN_MS: a hang ends that
// play (GX_AbortFrame, the hang's draws in the log and the file) and the next play begins on a reset GPU.
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gccore.h>
#include <ogc/lwp_watchdog.h>

#include "wl/base/endian.h"
#include "wl/platform/gx_replay.h"
#include "wl/platform/mem.h"
#include "wl/platform/platform.h"

#define TAG "gxplay"
#define FIFO_BYTES (1u << 20)
#define CHUNK 65536u
#define DRAIN_MS 3000u
#define EFB_W WL_GX_REPLAY_EFB_WIDTH
#define EFB_H WL_GX_REPLAY_EFB_HEIGHT

typedef struct {
    uint32_t index, opcode, vertices, us, wait_us;
} DrawTime;

static struct {
    u16 token;
    uint64_t last_done; // (ticks) the last drain's return
    uint32_t last_us, last_wait_us;
    uint8_t *buf;
    uint8_t *pool;
    uint32_t pool_cap;
    uint8_t *efb, *zb;
    DrawTime *times;
    uint32_t times_n, times_cap;
    uint32_t hangs;
} g;

static WlGxReplay g_rp;

// ---- the sink: GX's FIFO, drains, memory ------------------------------------------------------------------------

static void s_fifo(void *user, const uint8_t *b, uint32_t n) {
    (void)user;
    // (bytes through the write-gather pipe: a command is a stream of bytes, whatever their alignment)
    for (uint32_t i = 0; i < n; i++) {
        wgPipe->U8 = b[i];
    }
}

static bool s_drain(void *user) {
    uint64_t t0, now;
    u16 t;

    (void)user;
    g.token = (u16)(g.token == 0xFFFFu ? 1u : g.token + 1u);
    t = g.token;
    GX_SetDrawSync(t);
    GX_Flush();
    t0 = gettime();
    while (GX_GetDrawSync() != t) {
        if (ticks_to_millisecs(diff_ticks(t0, gettime())) > DRAIN_MS) {
            return false;
        }
    }
    now = gettime();
    g.last_wait_us = (uint32_t)ticks_to_microsecs(diff_ticks(t0, now));
    g.last_us = g.last_done != 0u ? (uint32_t)ticks_to_microsecs(diff_ticks(g.last_done, now)) : g.last_wait_us;
    g.last_done = now;
    return true;
}

static void s_memory(void *user, void *cpu, uint32_t bytes) {
    (void)user;
    DCFlushRange(cpu, bytes);
}

static void s_draw(void *user, uint32_t index, uint8_t opcode, uint32_t vertices, bool sent) {
    WlGxReplay *rp = user;

    if (!sent || !rp->opt.sync || rp->stats.hung) {
        return;
    }
    if (g.times_n == g.times_cap) {
        uint32_t cap = g.times_cap ? g.times_cap * 2u : 1024u;
        DrawTime *grown = realloc(g.times, cap * sizeof *grown);
        if (grown == NULL) {
            return;
        }
        g.times = grown;
        g.times_cap = cap;
    }
    g.times[g.times_n].index = index;
    g.times[g.times_n].opcode = opcode;
    g.times[g.times_n].vertices = vertices;
    g.times[g.times_n].us = g.last_us;
    g.times[g.times_n].wait_us = g.last_wait_us;
    g.times_n++;
}

// ---- reading a recording ------------------------------------------------------------------------------------------

static bool skip(FILE *f, uint32_t n) {
    return fseek(f, (long)n, SEEK_CUR) == 0;
}

// one pass over the records (the plan, or the play)
static bool pass(FILE *f, WlGxReplay *rp) {
    uint8_t head[5];

    if (fseek(f, 12, SEEK_SET) != 0) {
        return false;
    }
    while (fread(head, 1, 5, f) == 5u) {
        char tag = (char)head[0];
        uint32_t n = wl_rd_le32(head + 1);

        switch (tag) {
        case 'M': {
            uint8_t a[4], *cpu;

            if (n < 4u || fread(a, 1, 4, f) != 4u) {
                return false;
            }
            cpu = wl_gx_replay_memory_begin(rp, wl_rd_le32(a), n - 4u);
            if (cpu != NULL) {
                // (the lines dropped first: a line the processor holds from before may be older than what a copy of
                // the GPU's wrote around the record since; every line the processor wrote is flushed already)
                uintptr_t lo = (uintptr_t)cpu & ~(uintptr_t)31u, hi = ((uintptr_t)cpu + n - 4u + 31u) & ~(uintptr_t)31u;

                DCInvalidateRange((void *)lo, (u32)(hi - lo));
                if (fread(cpu, 1, n - 4u, f) != n - 4u) {
                    return false;
                }
                wl_gx_replay_memory_end(rp, cpu, n - 4u);
            } else if (!skip(f, n - 4u)) {
                return false;
            }
            break;
        }
        case 'C':
            while (n != 0u) {
                uint32_t k = n < CHUNK ? n : CHUNK;

                if (fread(g.buf, 1, k, f) != k) {
                    return false;
                }
                wl_gx_replay_commands(rp, g.buf, k);
                n -= k;
            }
            break;
        case 'I':
        case 'S':
        case 'T':
        case 'B':
            if (n > CHUNK) {
                if (!skip(f, n)) {
                    return false;
                }
                break;
            }
            if (fread(g.buf, 1, n, f) != n) {
                return false;
            }
            wl_gx_replay_record(rp, tag, g.buf, n);
            break;
        default:
            if (!skip(f, n)) {
                return false;
            }
            break;
        }
    }
    return true;
}

// ---- the play's file ------------------------------------------------------------------------------------------------

static bool put_record(FILE *o, char tag, const void *a, uint32_t an, const void *b, uint32_t bn) {
    uint8_t h[5];

    h[0] = (uint8_t)tag;
    wl_wr_le32(h + 1, an + bn);
    return fwrite(h, 1, 5, o) == 5u && (an == 0u || fwrite(a, 1, an, o) == an) &&
           (bn == 0u || fwrite(b, 1, bn, o) == bn);
}

// the EFB read back: an RGBA8 copy and a Z24X8 copy of all of it, unfiltered (GX_SetCopyFilter off: the vertical
// filter is the copy's, texture copies included)
static bool readback(void) {
    uint32_t bytes = wl_gx_tex_level_bytes(6, EFB_W, EFB_H);

    DCInvalidateRange(g.efb, bytes);
    DCInvalidateRange(g.zb, bytes);
    GX_SetCopyFilter(GX_FALSE, NULL, GX_FALSE, NULL);
    GX_SetTexCopySrc(0, 0, EFB_W, EFB_H);
    GX_SetTexCopyDst(EFB_W, EFB_H, GX_TF_RGBA8, GX_FALSE);
    GX_CopyTex(g.efb, GX_FALSE);
    GX_SetTexCopyDst(EFB_W, EFB_H, GX_TF_Z24X8, GX_FALSE);
    GX_CopyTex(g.zb, GX_FALSE);
    GX_PixModeSync();
    if (!s_drain(NULL)) {
        return false;
    }
    GX_DrawDone(); // (the token came back, so this does too: every copy's bytes in memory, the frame's own included)
    // (what the GPU wrote, read by the processor: its lines dropped again first, OS 5.3 p.36)
    DCInvalidateRange(g.efb, bytes);
    DCInvalidateRange(g.zb, bytes);
    return true;
}

static void stats_text(const WlGxReplay *rp, const char *name, const char *path, uint32_t plan_ms, uint32_t play_ms,
                       bool efb, char *out, size_t cap) {
    const WlGxReplayStats *s = &rp->stats;
    char opts[256];

    wl_gx_replay_options_text(&rp->opt, opts, sizeof opts);
    snprintf(out, cap,
             "name %s\nrecording %s\noptions %s\nframe_draws %u\ndraws %u\nsent %u\nleft_out %u\nmemory_records %u\n"
             "memory_kb %u\ntluts %u\ndrains %u\nfifo_kb %u\nrelocated %u\nunmapped %u\nlists %u\nlists_unplanned %u\n"
             "lists_nested %u\nranges %u\nextents %u\npool_kb %u\nheld_records %u\nheld_max %u\nunheld %u\nstopped %u\n"
             "lost %u\nhung %u\nhung_draws %u-%u\n"
             "efb %u\nplan_ms %u\nplay_ms %u\nbands %u\nband_rows %u\nfb_width %u\nefb_height %u\n"
             "player_build " __DATE__ " " __TIME__ "\n",
             name, path, opts[0] ? opts : "-", (unsigned)s->frame_draws, (unsigned)s->draws, (unsigned)s->sent,
             (unsigned)s->left_out, (unsigned)s->memory_records, (unsigned)(s->memory_bytes >> 10),
             (unsigned)s->tluts, (unsigned)s->drains, (unsigned)(s->fifo_bytes >> 10), (unsigned)s->relocated,
             (unsigned)s->unmapped, (unsigned)s->lists, (unsigned)s->lists_unplanned, (unsigned)s->lists_nested,
             (unsigned)s->ranges, (unsigned)s->extents, (unsigned)(s->pool_bytes >> 10), (unsigned)s->held_records,
             (unsigned)s->held_max, (unsigned)s->unheld, s->stopped ? 1u : 0u,
             s->lost ? 1u : 0u, s->hung ? 1u : 0u, (unsigned)s->hung_from, (unsigned)s->hung_to, efb ? 1u : 0u,
             (unsigned)plan_ms, (unsigned)play_ms, (unsigned)rp->band_count, (unsigned)rp->band_rows,
             (unsigned)rp->fb_width, (unsigned)rp->efb_height);
}

static bool write_play(const WlGxReplay *rp, const char *name, const char *text, bool efb) {
    char path[256];
    uint8_t head[12];
    uint32_t bytes = wl_gx_tex_level_bytes(6, EFB_W, EFB_H), band_bytes = wl_gx_tex_level_bytes(6, rp->fb_width,
                                                                                                  rp->band_rows);
    FILE *o;
    bool ok;

    snprintf(path, sizeof path, "sd:/gxplay/out/%s.gxo", name);
    o = fopen(path, "wb");
    if (o == NULL) {
        WL_LOG_E(TAG, "GXPLAY %s: cannot write %s", name, path);
        return false;
    }
    memcpy(head, "WLGXPLAY", 8);
    wl_wr_le32(head + 8, WL_GX_PLAY_VERSION);
    ok = fwrite(head, 1, 12, o) == 12u && put_record(o, 'I', text, (uint32_t)strlen(text), NULL, 0);
    if (ok && rp->band_count != 0u && !rp->stats.hung) {
        uint8_t b[8 + 4 * WL_GX_REPLAY_BANDS];

        wl_wr_le32(b, rp->band_count);
        wl_wr_le32(b + 4, rp->band_rows);
        for (uint32_t i = 0; i < rp->band_count; i++) {
            wl_wr_le32(b + 8u + 4u * i, rp->band[i]);
        }
        ok = put_record(o, 'B', b, 8u + 4u * rp->band_count, NULL, 0);
        for (uint32_t i = 0; ok && i < rp->band_count; i++) {
            uint8_t *cpu = wl_gx_replay_cpu(rp, rp->band[i], band_bytes);

            if (cpu == NULL) {
                break;
            }
            DCInvalidateRange(cpu, band_bytes);
            ok = put_record(o, 'Q', cpu, band_bytes, NULL, 0);
        }
    }
    if (ok && efb) {
        uint8_t wh[8];

        wl_wr_le32(wh, EFB_W);
        wl_wr_le32(wh + 4, EFB_H);
        ok = put_record(o, 'F', wh, 8, g.efb, bytes) && put_record(o, 'Z', wh, 8, g.zb, bytes);
    }
    if (ok && g.times_n != 0u) {
        uint8_t *d = malloc((size_t)g.times_n * 20u);

        if (d != NULL) {
            for (uint32_t i = 0; i < g.times_n; i++) {
                wl_wr_le32(d + 20u * i, g.times[i].index);
                wl_wr_le32(d + 20u * i + 4u, g.times[i].opcode);
                wl_wr_le32(d + 20u * i + 8u, g.times[i].vertices);
                wl_wr_le32(d + 20u * i + 12u, g.times[i].us);
                wl_wr_le32(d + 20u * i + 16u, g.times[i].wait_us);
            }
            ok = put_record(o, 'D', d, g.times_n * 20u, NULL, 0);
            free(d);
        }
    }
    ok = ok && put_record(o, 'E', NULL, 0, NULL, 0);
    ok = fclose(o) == 0 && ok;
    if (!ok) {
        WL_LOG_E(TAG, "GXPLAY %s: %s not written whole", name, path);
    }
    return ok;
}

// ---- a play -------------------------------------------------------------------------------------------------------

static bool play_one(const char *name, const char *path, const WlGxReplayOptions *opt) {
    WlGxReplaySink sink;
    WlGxReplay *rp = &g_rp;
    uint8_t head[12];
    uint32_t pool_bytes = 0, plan_ms, play_ms;
    uint64_t t0;
    char text[1536];
    bool played, efb = false;
    FILE *f = fopen(path, "rb");

    if (f == NULL) {
        WL_LOG_E(TAG, "GXPLAY %s: cannot read %s", name, path);
        return false;
    }
    if (fread(head, 1, 12, f) != 12u || memcmp(head, "WLGXFIFO", 8) != 0 ||
        wl_rd_le32(head + 8) != WL_GX_RECORD_VERSION) {
        WL_LOG_E(TAG, "GXPLAY %s: %s is not a GX recording (version %u)", name, path, WL_GX_RECORD_VERSION);
        fclose(f);
        return false;
    }
    sink.user = rp;
    sink.fifo = s_fifo;
    sink.drain = s_drain;
    sink.memory = s_memory;
    sink.draw = s_draw;
    g.times_n = 0;
    t0 = gettime();
    wl_gx_replay_init(rp, opt, &sink);
    if (!pass(f, rp) || wl_gx_replay_plan_end(rp, &pool_bytes) != WL_OK) {
        WL_LOG_E(TAG, "GXPLAY %s: no plan (%u ranges, %u extents, %u refused; the pool at most %u KB)%s", name,
                 (unsigned)rp->stats.ranges, (unsigned)rp->stats.extents, (unsigned)rp->stats.too_large,
                 (unsigned)(WL_GX_REPLAY_POOL_MAX >> 10), rp->stats.lost ? ": the commands out of step" : "");
        wl_gx_replay_free(rp);
        fclose(f);
        return false;
    }
    plan_ms = (uint32_t)ticks_to_millisecs(diff_ticks(t0, gettime()));
    if (pool_bytes > g.pool_cap) {
        free(g.pool);
        g.pool = memalign(32, pool_bytes);
        g.pool_cap = g.pool != NULL ? pool_bytes : 0u;
        if (g.pool == NULL) {
            WL_LOG_E(TAG, "GXPLAY %s: no memory for the pool (%u KB)", name, (unsigned)(pool_bytes >> 10));
            wl_gx_replay_free(rp);
            fclose(f);
            return false;
        }
    }
    memset(g.pool, 0, pool_bytes);
    DCFlushRange(g.pool, pool_bytes);
    WL_LOG_I(TAG, "GXPLAY %s: %s planned in %u ms: %u draws, %u ranges into %u extents, pool %u KB at 0x%08x", name,
             path, (unsigned)plan_ms, (unsigned)rp->stats.frame_draws, (unsigned)rp->stats.ranges,
             (unsigned)rp->stats.extents, (unsigned)(pool_bytes >> 10),
             (unsigned)((uint32_t)(uintptr_t)g.pool & 0x3FFFFFFFu));
    wl_platform_log_flush();
    // (the GPU idle before the play: everything before it done)
    if (!s_drain(NULL)) {
        WL_LOG_E(TAG, "GXPLAY %s: the GPU was not idle before the play: reset", name);
        GX_AbortFrame();
    }
    g.last_done = gettime();
    t0 = gettime();
    wl_gx_replay_play_begin(rp, g.pool, (uint32_t)(uintptr_t)g.pool & 0x3FFFFFFFu);
    played = pass(f, rp);
    played = wl_gx_replay_play_end(rp) && played;
    play_ms = (uint32_t)ticks_to_millisecs(diff_ticks(t0, gettime()));
    fclose(f);
    if (rp->stats.hung) {
        g.hangs++;
        WL_LOG_E(TAG, "GXPLAY %s: GPU HUNG in draws %u..%u (a drain not back in %u ms): the GPU reset", name,
                 (unsigned)rp->stats.hung_from, (unsigned)rp->stats.hung_to, DRAIN_MS);
        GX_AbortFrame();
    } else {
        efb = readback();
        if (!efb) {
            g.hangs++;
            WL_LOG_E(TAG, "GXPLAY %s: the EFB's read back never finished: the GPU reset", name);
            GX_AbortFrame();
        }
    }
    stats_text(rp, name, path, plan_ms, play_ms, efb, text, sizeof text);
    (void)write_play(rp, name, text, efb);
    WL_LOG_I(TAG, "GXPLAY %s: %s in %u ms: %u of %u draws sent (%u left out), %u memory records (%u KB), %u drains, "
                  "%u KB of commands, %u addresses moved, %u to the corner, %u records inside a command held "
                  "(the largest %u bytes, %u too large)%s%s%s",
             name, played ? "played" : "NOT played whole", (unsigned)play_ms, (unsigned)rp->stats.sent,
             (unsigned)rp->stats.frame_draws, (unsigned)rp->stats.left_out, (unsigned)rp->stats.memory_records,
             (unsigned)(rp->stats.memory_bytes >> 10), (unsigned)rp->stats.drains,
             (unsigned)(rp->stats.fifo_bytes >> 10), (unsigned)rp->stats.relocated, (unsigned)rp->stats.unmapped,
             (unsigned)rp->stats.held_records, (unsigned)rp->stats.held_max, (unsigned)rp->stats.unheld,
             rp->stats.stopped ? ", stopped" : "", rp->stats.lost ? ", LOST (commands out of step)" : "",
             rp->stats.hung ? ", HUNG" : "");
    wl_platform_log_flush();
    wl_gx_replay_free(rp);
    return played;
}

// the next word of *at (spaces, tabs and line ends between words; NULL: none left), cut off in place
static char *word(char **at) {
    char *s = *at, *w;

    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
        s++;
    }
    if (*s == '\0') {
        *at = s;
        return NULL;
    }
    w = s;
    while (*s != '\0' && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') {
        s++;
    }
    if (*s != '\0') {
        *s++ = '\0';
    }
    *at = s;
    return w;
}

// "<name> <recording> [options]" (false: not a play; a comment or an empty line is none, quietly)
static bool parse_line(char *line, char **name, char **file, WlGxReplayOptions *o, bool *bad) {
    char *at = line, *w;

    *bad = false;
    memset(o, 0, sizeof *o);
    if (strchr(line, '#') != NULL) {
        *strchr(line, '#') = '\0';
    }
    *name = word(&at);
    if (*name == NULL) {
        return false;
    }
    *file = word(&at);
    if (*file == NULL) {
        *bad = true;
        return false;
    }
    while ((w = word(&at)) != NULL) {
        if (!wl_gx_replay_parse_option(o, w)) {
            WL_LOG_E(TAG, "GXPLAY %s: \"%s\" is not an option (stop=N leave=LIST only=LIST sync inval nohold)", *name,
                     w);
            *bad = true;
            return false;
        }
    }
    return true;
}

static void finish(void) {
    wl_platform_log_flush();
    wl_platform_exit(WL_EXIT_LOADER);
}

static void *gx_fifo;

int main(int argc, char **argv) {
    static WlMemTagDef tags[WL_TAG_BUILTIN_COUNT];
    const char *list = "sd:/gxplay/plays.txt";
    unsigned first = 0, count = 0xFFFFu, line_no = 0, plays = 0, failed = 0;
    WlMemConfig mcfg;
    char line[512];
    FILE *lf;
    int i;

    wl_platform_system_init();
    (void)wl_platform_fs_mount(WL_DEVICE_SD);
    (void)wl_platform_fs_mkdir("sd:/gxplay");
    (void)wl_platform_fs_mkdir("sd:/gxplay/out");
    wl_platform_log_init("sd:/gxplay/logs");
    wl_platform_crash_report_install();
    for (i = 1; i < argc; i++) {
        if (strncmp(argv[i], "list=", 5) == 0) {
            list = argv[i] + 5;
        } else if (strncmp(argv[i], "first=", 6) == 0) {
            first = (unsigned)strtoul(argv[i] + 6, NULL, 10);
        } else if (strncmp(argv[i], "count=", 6) == 0) {
            count = (unsigned)strtoul(argv[i] + 6, NULL, 10);
        }
    }
    WL_LOG_I(TAG, "GXPLAY START list %s, first %u count %u (built " __DATE__ " " __TIME__ ")", list, first, count);
    // (memory: the pool and the file's pieces are malloc's, MEM1 then MEM2; wl_mem keeps its MEM1 budgets alone)
    memcpy(tags, wl_mem_builtin_tags(), sizeof tags);
    tags[WL_TAG_ASSET].budget = 0;
    tags[WL_TAG_AUDIO_BANK].budget = 0;
    wl_mem_config_default(&mcfg);
    mcfg.tags = tags;
    mcfg.frame_arena_size = 0;
    mcfg.scene_stack_size = 0;
    mcfg.claim[WL_MEM1] = WL_MEM_CLAIM_NEEDED;
    mcfg.claim[WL_MEM2] = WL_MEM_CLAIM_NEEDED;
    if (wl_mem_init(&mcfg) != WL_OK || wl_platform_video_init() != WL_OK) {
        WL_LOG_E(TAG, "GXPLAY FAIL: memory or video did not start");
        finish();
        return 1;
    }
    g.buf = malloc(CHUNK);
    g.efb = memalign(32, wl_gx_tex_level_bytes(6, EFB_W, EFB_H));
    g.zb = memalign(32, wl_gx_tex_level_bytes(6, EFB_W, EFB_H));
    gx_fifo = memalign(32, FIFO_BYTES);
    if (g.buf == NULL || g.efb == NULL || g.zb == NULL || gx_fifo == NULL) {
        WL_LOG_E(TAG, "GXPLAY FAIL: no memory for the FIFO and the read back");
        finish();
        return 1;
    }
    memset(gx_fifo, 0, FIFO_BYTES);
    DCFlushRange(gx_fifo, FIFO_BYTES);
    GX_Init(gx_fifo, FIFO_BYTES);
    lf = fopen(list, "r");
    if (lf == NULL) {
        WL_LOG_E(TAG, "GXPLAY FAIL: no play list %s", list);
        finish();
        return 1;
    }
    while (fgets(line, sizeof line, lf) != NULL) {
        char *name, *file, path[300];
        WlGxReplayOptions o;
        bool bad;

        if (!parse_line(line, &name, &file, &o, &bad)) {
            failed += bad ? 1u : 0u;
            continue;
        }
        if (line_no++ < first || plays >= count) {
            continue;
        }
        if (strchr(file, ':') != NULL) {
            snprintf(path, sizeof path, "%s", file);
        } else {
            snprintf(path, sizeof path, "sd:/gxplay/%s", file);
        }
        plays++;
        if (!play_one(name, path, &o)) {
            failed++;
        }
        if ((wl_platform_system_events() & WL_SYS_POWER) != 0u) {
            break;
        }
    }
    fclose(lf);
    WL_LOG_I(TAG, "GXPLAY DONE %u plays, %u not played whole, %u GPU hangs", plays, failed, (unsigned)g.hangs);
    finish();
    return 0;
}
