// SPDX-License-Identifier: MIT
// gxfifo_play: a console's GX recording (wl/platform/gx_record.h; a title's `do gxfifo <name>`, shots/<name>.gxf)
// played on the host through wl/gxsoft (gxfifo_player.h), and compared with the console's own picture of that frame;
// and the console's play of the same recording (wl_gxplay.dol, gx_replay.h) compared with both.
//
//   gxfifo_play <file.gxf> [--out DIR] [--stop N] [--leave LIST | --only LIST] [--draws] [--pixel X,Y]
//               [--state LIST] [--tluts OTHER.gxf]
//               [--stream-check [--stream-out FILE]] [--against PLAY.gxo] [--fake-console PLAY.gxo]
//
// Prints the recording's set-up ('I'), what was played (records, commands, primitives, copies, TLUT loads), each
// approximation by name with its count, and the compare: "compare: N of W x H pixels differ (max M, mean X), box
// x0,y0-x1,y1" or "identical". --out writes player.png (the frame as GX's commands draw it here), console.png (the
// console's picture of the same frame) and diff.png (the differing pixels, their difference times 4 over the console's
// picture at a quarter). --stop N plays the first N primitives and writes the EFB as they left it (player.png): a
// frame's draws bisected. --leave LIST ("12,40-45") leaves those draws out, --only LIST all but those (numbered
// still, as the console's player numbers them). --draws lists each primitive (its number, opcode, vertices, pixels
// written, box; the pixels the depth test and the alpha compare failed). --pixel X,Y prints an EFB pixel after each
// draw that changed it. --state LIST prints the state those draws are made with (the TEV's stages, konsts and
// registers, the pixel engine's registers, the maps, the transform unit's channels and generators, the first vertex as
// it made it).
// --tluts OTHER.gxf puts another recording's TLUTs ('T' records) in TMEM over this one's: a recording made before
// 2026-10-30 holds a TLUT loaded before its frame only as the load's memory at the frame's start, which may hold
// something else by then (the console's fight frames: Halo's bump palette, loaded once at the level's start, its memory
// CMPR blocks since: the corridors drawn dark; "approximated: tlut_memory N" says a draw read one); a recording of
// the same run made while that memory still held it (an a10_opening.gxf) gives it back ("tlut_other N").
//
// --vcache count|model[,SETS,WAYS] models GX's vertex cache (gxfifo_vcache.h: 32 sets x 8 ways of 32-byte lines by
// default, at most 64 ways): "count" counts the indexed reads it would serve stale (a line read before, its memory
// rewritten since, no 0x48 between) and draws memory, "model" draws what the cache would serve; each stale read is
// printed ("vstale"), with --vcache-changed each read of a line changed since its first read after the last 0x48 too
// ("vchanged": a bound no replacement can exceed), and the summary line counts both. --vcache-tags BITS: the tags hold
// only the address's low BITS bits (a hypothesis of aliasing).
//
// --stream-check makes what the console's player sends GX for this play (gx_replay.h: the state as commands, the
// memory moved into one pool, the addresses moved, the options applied), plays that here too and compares the two
// pictures: "stream: identical" proves the console's commands draw what the recording draws, as far as the host's
// GX goes (--stream-out writes them as a recording of their own). --against reads the console's play of the same
// recording with the same options (sd:/gxplay/out/<name>.gxo) and compares its picture: a whole play's picture
// (the console picture's copies played again) with the recording's own ("against recording") and with the host's
// ("against host"), a play stopped part way its EFB with the host's EFB; --out adds play.png, play_diff.png (against
// the host) and play_depth.png. --fake-console writes the file the console's player would write if its GX drew as
// the host's does (the compare's own check: --against it reads "identical").
// A "console picture:" line before the compare says whether the console's picture is the frame as GX copied it (the
// recorder's flags and the player's look at its bands, wl/platform/gx_record.h: SUSPECT with why), or was widened in
// place by a shot and read so. Exit: 0 identical (or nothing to compare), 1 different or the console's picture
// suspect, 2 not played.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/endian.h"
#include "wl/gxtex/gxtex.h"
#include "wl/platform/gx_record.h"
#include "wl/platform/gx_replay.h"
#include "xbox/tools/gxfifo_player.h"
#include "xbox/tools/gxfifo_stream.h"

static WlGxReplayOptions g_ro;

static bool g_draws;                   // --draws
static int g_pixel_x = -1, g_pixel_y;  // --pixel X,Y (EFB coordinates)
static uint8_t g_pixel_was[4];

// --mask FILE: EFB pixels ("x y" lines); each draw that changed any of them, how many
static uint32_t *g_mask; // (y << 16 | x each)
static uint32_t g_mask_n;
static uint8_t *g_mask_was;

static bool mask_read(const char *path) {
    FILE *f = fopen(path, "r");
    unsigned x, y;
    uint32_t cap = 0;

    if (f == NULL) {
        return false;
    }
    while (fscanf(f, "%u %u", &x, &y) == 2) {
        if (x >= WL_GXSOFT_EFB_WIDTH || y >= WL_GXSOFT_EFB_HEIGHT) {
            continue;
        }
        if (g_mask_n == cap) {
            uint32_t *grown;
            cap = cap ? cap * 2u : 1024u;
            grown = realloc(g_mask, cap * sizeof *grown);
            if (grown == NULL) {
                fclose(f);
                return false;
            }
            g_mask = grown;
        }
        g_mask[g_mask_n++] = (uint32_t)y << 16 | x;
    }
    fclose(f);
    g_mask_was = calloc(g_mask_n ? g_mask_n : 1u, 4);
    return g_mask_was != NULL;
}

static void mask_watch(uint32_t index) {
    const uint8_t *efb = wl_gxsoft_efb();
    uint32_t changed = 0;

    if (g_mask_n == 0u || efb == NULL) {
        return;
    }
    for (uint32_t i = 0; i < g_mask_n; i++) {
        const uint8_t *px = efb + ((size_t)(g_mask[i] >> 16) * WL_GXSOFT_EFB_WIDTH + (g_mask[i] & 0xFFFFu)) * 4u;
        if (memcmp(px, g_mask_was + 4u * i, 4) != 0) {
            memcpy(g_mask_was + 4u * i, px, 4);
            changed++;
        }
    }
    if (changed != 0u) {
        printf("mask: draw %u changed %u of %u pixels\n", (unsigned)index, (unsigned)changed, (unsigned)g_mask_n);
    }
}

// --pixel: the EFB's pixel after each draw that changed it
static void pixel_watch(uint32_t index) {
    const uint8_t *efb = wl_gxsoft_efb();
    const uint8_t *px;

    if (g_pixel_x < 0 || efb == NULL) {
        return;
    }
    px = efb + ((size_t)g_pixel_y * WL_GXSOFT_EFB_WIDTH + (size_t)g_pixel_x) * 4u;
    if (memcmp(px, g_pixel_was, 4) != 0) {
        printf("pixel %d,%d after draw %u: %u,%u,%u,%u (was %u,%u,%u,%u)\n", g_pixel_x, g_pixel_y, (unsigned)index,
               px[0], px[1], px[2], px[3], g_pixel_was[0], g_pixel_was[1], g_pixel_was[2], g_pixel_was[3]);
        memcpy(g_pixel_was, px, 4);
    }
}

static void on_draw(void *user, uint32_t index, uint8_t opcode, const WlGxSoftDraw *d) {
    (void)user;
    pixel_watch(index);
    mask_watch(index);
    if (!g_draws) {
        return;
    }
    printf("draw %u: op 0x%02x, %u vertices, %u triangles (%u culled, %u clipped), %u pixels (%u failed the depth "
           "test, %u the alpha compare), %u written",
           index, (unsigned)opcode, (unsigned)d->vertices, (unsigned)d->triangles, (unsigned)d->culled,
           (unsigned)d->clipped, (unsigned)d->pixels, (unsigned)d->z_failed, (unsigned)d->alpha_failed,
           (unsigned)d->written);
    if (d->pixels != 0u) {
        printf(", box %.0f,%.0f-%.0f,%.0f", d->x0, d->y0, d->x1, d->y1);
    }
    if (d->issues != 0u) {
        printf(", issues");
        for (unsigned k = 0; k < WL_GXSOFT_ISSUES; k++) {
            if ((d->issues >> k) & 1u) {
                printf(" %s", wl_gxsoft_issue_name(k));
            }
        }
    }
    printf("\n");
}

static WlGxReplayOptions g_state; // --state's draws (its ranges, read as an --only list)

static void on_state(void *user, uint32_t index, const char *text) {
    (void)user;
    if (!wl_gx_replay_left_out(&g_state, index)) {
        printf("state %u:\n%s", (unsigned)index, text);
    }
}

// --tmem: each texture invalidation
static void on_invalidate(void *user, uint32_t index, uint32_t tmem, uint32_t bytes) {
    (void)user;
    printf("inv: before draw %u: TMEM %05x +%uK\n", (unsigned)index, (unsigned)tmem, (unsigned)(bytes >> 10));
}

// --tmem: each map a draw read with stale lines
static void on_stale(void *user, uint32_t index, unsigned map, uint32_t address, uint32_t stale, uint32_t rewritten,
                     uint32_t lines) {
    (void)user;
    printf("%s: draw %u map %u at %08x: %u stale, %u written since read, of %u lines\n",
           stale != 0u ? "stale" : "rewritten", (unsigned)index, map, (unsigned)address, (unsigned)stale,
           (unsigned)rewritten, (unsigned)lines);
}

// --vcache: each indexed read that met a stale line ("vstale"), and with --vcache-changed one that met a line changed
// since its first read after the last invalidation alone ("vchanged": the bound's)
static bool g_vcache_changed;

static void on_vcache_stale(void *user, uint32_t index, unsigned array, uint32_t element, uint32_t address,
                            uint32_t bytes, uint32_t stale, uint32_t bound) {
    (void)user;
    if (stale == 0u && !g_vcache_changed) {
        return;
    }
    printf("%s: draw %u array %u index %u at %08x+%u: %u stale, %u changed since read\n",
           stale != 0u ? "vstale" : "vchanged", (unsigned)index, array, (unsigned)element, (unsigned)address,
           (unsigned)bytes, (unsigned)stale, (unsigned)bound);
}

// --vcache: each 0x48
static void on_vcache_invalidate(void *user, uint32_t index) {
    (void)user;
    printf("vinv: before draw %u\n", (unsigned)index);
}

static bool on_leave(void *user, uint32_t index) {
    (void)user;
    return wl_gx_replay_left_out(&g_ro, index);
}

static int write_png(const char *dir, const char *name, const uint8_t *rgba, uint32_t w, uint32_t h) {
    char path[1024];
    uint8_t *png = NULL;
    size_t len = 0;
    FILE *f;

    snprintf(path, sizeof path, "%s/%s", dir, name);
    if (wl_png_encode(rgba, w, h, &png, &len) != WL_OK || (f = fopen(path, "wb")) == NULL) {
        free(png);
        fprintf(stderr, "cannot write %s\n", path);
        return -1;
    }
    fwrite(png, 1, len, f);
    fclose(f);
    free(png);
    printf("wrote %s\n", path);
    return 0;
}

// a's and b's colours (RGB), both w x h: the differing pixels, the largest channel difference, the mean, the box;
// into `d` (may be NULL) the difference picture as diff.png draws it
typedef struct {
    uint32_t differ, max, box[4];
    double mean;
} Diff;

static Diff diff_rgb(const uint8_t *a, const uint8_t *b, uint32_t w, uint32_t h, uint8_t *d) {
    Diff r;
    uint64_t sum = 0;
    size_t n = (size_t)w * h;

    memset(&r, 0, sizeof r);
    r.box[0] = r.box[1] = 0xFFFFFFFFu;
    for (size_t k = 0; k < n; k++) {
        const uint8_t *x = a + k * 4u, *y = b + k * 4u;
        uint32_t m = 0;

        for (unsigned c = 0; c < 3u; c++) {
            uint32_t e = x[c] > y[c] ? (uint32_t)(x[c] - y[c]) : (uint32_t)(y[c] - x[c]);
            sum += e;
            m = e > m ? e : m;
        }
        if (d != NULL) {
            for (unsigned c = 0; c < 3u; c++) {
                int e = x[c] > y[c] ? x[c] - y[c] : y[c] - x[c];
                d[k * 4u + c] = (uint8_t)(m == 0u ? y[c] / 4 : (e * 4 > 255 ? 255 : e * 4));
            }
            if (m != 0u && d[k * 4u] + d[k * 4u + 1u] + d[k * 4u + 2u] < 64) {
                d[k * 4u] = 255; // (a difference too small to see: marked red)
            }
            d[k * 4u + 3u] = 255;
        }
        if (m != 0u) {
            uint32_t px = (uint32_t)(k % w), py = (uint32_t)(k / w);

            r.differ++;
            r.max = m > r.max ? m : r.max;
            r.box[0] = px < r.box[0] ? px : r.box[0];
            r.box[1] = py < r.box[1] ? py : r.box[1];
            r.box[2] = px > r.box[2] ? px : r.box[2];
            r.box[3] = py > r.box[3] ? py : r.box[3];
        }
    }
    r.mean = n != 0u ? (double)sum / (double)(n * 3u) : 0.0;
    return r;
}

static void print_diff(const char *what, const Diff *d, uint32_t w, uint32_t h) {
    if (d->differ == 0u) {
        printf("%s: identical (%u x %u)\n", what, (unsigned)w, (unsigned)h);
    } else {
        printf("%s: %u of %u x %u pixels differ (max %u, mean %.3f), box %u,%u-%u,%u\n", what, (unsigned)d->differ,
               (unsigned)w, (unsigned)h, (unsigned)d->max, d->mean, (unsigned)d->box[0], (unsigned)d->box[1],
               (unsigned)d->box[2], (unsigned)d->box[3]);
    }
}

// GX's RGBA8 tiles (4x4: 32 bytes of AR pairs, 32 of GB) of w x h into rows at `out` (stride w)
static void rgba8_untile(const uint8_t *tiles, uint32_t w, uint32_t h, uint8_t *out) {
    uint32_t tiles_w = (w + 3u) / 4u;

    for (uint32_t ty = 0; ty < (h + 3u) / 4u; ty++) {
        for (uint32_t tx = 0; tx < tiles_w; tx++) {
            const uint8_t *t = tiles + (ty * tiles_w + tx) * 64u;

            for (uint32_t i = 0; i < 16u; i++) {
                uint32_t px = tx * 4u + (i & 3u), py = ty * 4u + (i >> 2);
                uint8_t *o;

                if (px >= w || py >= h) {
                    continue;
                }
                o = out + ((size_t)py * w + px) * 4u;
                o[3] = t[2u * i];
                o[0] = t[2u * i + 1u];
                o[1] = t[32u + 2u * i];
                o[2] = t[32u + 2u * i + 1u];
            }
        }
    }
}

static uint8_t *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    long n;
    uint8_t *b;

    if (f == NULL || fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        if (f != NULL) {
            fclose(f);
        }
        return NULL;
    }
    b = malloc((size_t)n + 1u);
    if (b == NULL || fread(b, 1, (size_t)n, f) != (size_t)n) {
        free(b);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return b;
}

// ---- the console's stream (--stream-check) -------------------------------------------------------------------------

static void print_stats(const char *what, const WlGxReplayStats *st) {
    printf("%s: plan %u ranges into %u extents (%u refused), pool %u KB (TLUTs %u bytes); %u of %u draws sent, %u left "
           "out; %u memory records (%u KB), %u TLUTs, %u drains, %u KB of commands, %u addresses moved, %u to the "
           "corner; display lists %u (%u not planned, %u not sent)%s%s%s\n",
           what, (unsigned)st->ranges, (unsigned)st->extents, (unsigned)st->too_large, (unsigned)(st->pool_bytes >> 10),
           (unsigned)st->tlut_bytes, (unsigned)st->sent, (unsigned)st->frame_draws, (unsigned)st->left_out,
           (unsigned)st->memory_records, (unsigned)(st->memory_bytes >> 10), (unsigned)st->tluts, (unsigned)st->drains,
           (unsigned)(st->fifo_bytes >> 10), (unsigned)st->relocated, (unsigned)st->unmapped, (unsigned)st->lists,
           (unsigned)st->lists_unplanned, (unsigned)st->lists_nested, st->stopped ? ", stopped" : "",
           st->lost ? ", LOST (out of step)" : "", st->hung ? ", HUNG" : "");
}

// what the console sends for this play (gxfifo_stream.h), played here and compared with the recording's own play
static int stream_check(const uint8_t *file, size_t bytes, const WlGxfResult *ref, const char *out_path) {
    WlGxReplayStats st;
    WlGxfOptions o2;
    WlGxfResult r2;
    uint8_t *stream = NULL;
    size_t n = 0;
    int code = 0;

    memset(&st, 0, sizeof st);
    if (wl_gxf_console_stream(file, bytes, &g_ro, &stream, &n, &st) != WL_OK) {
        printf("stream: not made (the plan does not fit: %u ranges, %u extents)\n", (unsigned)st.ranges,
               (unsigned)st.extents);
        return 2;
    }
    print_stats("stream", &st);
    if (out_path != NULL) {
        FILE *f = fopen(out_path, "wb");
        if (f != NULL) {
            fwrite(stream, 1, n, f);
            fclose(f);
            printf("wrote %s (%u KB)\n", out_path, (unsigned)(n >> 10));
        }
    }
    memset(&o2, 0, sizeof o2);
    if (wl_gxf_play(stream, n, &o2, &r2) != WL_OK) {
        printf("stream: not played\n");
        free(stream);
        return 2;
    }
    if (r2.player == NULL || ref->player == NULL || r2.width != ref->width || r2.height != ref->height) {
        printf("stream: its picture is not the recording's (%u x %u against %u x %u)\n", (unsigned)r2.width,
               (unsigned)r2.height, (unsigned)ref->width, (unsigned)ref->height);
        code = 1;
    } else {
        Diff d = diff_rgb(r2.player, ref->player, ref->width, ref->height, NULL);
        size_t k, alpha = 0;

        for (k = 0; k < (size_t)ref->width * ref->height; k++) {
            alpha += r2.player[k * 4u + 3u] != ref->player[k * 4u + 3u];
        }
        print_diff("stream against the recording's play", &d, ref->width, ref->height);
        if (alpha != 0u) {
            printf("stream: %u pixels' alpha differs\n", (unsigned)alpha);
        }
        code = d.differ != 0u || alpha != 0u ? 1 : 0;
        if (r2.primitives != ref->primitives) {
            printf("stream: %u primitives in it, the recording's %u (the options' draws not sent)\n",
                   (unsigned)r2.primitives, (unsigned)ref->primitives);
        }
        printf("stream: approximated");
        for (unsigned a = 0; a < WL_GXF_APPROXS; a++) {
            if (r2.approx[a] != ref->approx[a]) {
                printf(" %s %u (the recording's play %u)", wl_gxf_approx_name(a), (unsigned)r2.approx[a],
                       (unsigned)ref->approx[a]);
            }
        }
        printf(" as the recording's play otherwise\n");
    }
    wl_gxf_result_free(&r2);
    free(stream);
    return code;
}

// ---- the console's play (--against) --------------------------------------------------------------------------------

typedef struct {
    uint32_t index, opcode, vertices, us;
} DrawTime;

static int by_time(const void *a, const void *b) {
    const DrawTime *x = a, *y = b;
    return x->us > y->us ? -1 : x->us < y->us;
}

static int against(const char *path, const WlGxfOptions *opt, const WlGxfResult *r, const char *out) {
    size_t bytes = 0, at = 12;
    uint8_t *f = read_file(path, &bytes);
    const uint8_t *q[WL_GX_REPLAY_BANDS], *efb = NULL, *z = NULL;
    uint32_t qn = 0, bands = 0, rows = 0, ew = 0, eh = 0, zw = 0, zh = 0, draws = 0;
    DrawTime *dt = NULL;
    bool ended = false;
    int code = 0;

    if (f == NULL || bytes < 12u || memcmp(f, "WLGXPLAY", 8) != 0) {
        printf("against: %s is not a console play\n", path);
        free(f);
        return 2;
    }
    while (at + 5u <= bytes) {
        char tag = (char)f[at];
        uint32_t n = wl_rd_le32(f + at + 1);
        const uint8_t *b = f + at + 5;

        if (n > bytes - at - 5u) {
            break;
        }
        switch (tag) {
        case 'I': printf("%.*s%s", (int)n, (const char *)b, n != 0u && b[n - 1u] != '\n' ? "\n" : ""); break;
        case 'B':
            if (n >= 8u) {
                bands = wl_rd_le32(b);
                rows = wl_rd_le32(b + 4);
            }
            break;
        case 'Q':
            if (qn < WL_GX_REPLAY_BANDS) {
                q[qn++] = b;
            }
            break;
        case 'F':
            if (n >= 8u) {
                ew = wl_rd_le32(b);
                eh = wl_rd_le32(b + 4);
                efb = n - 8u >= wl_gx_tex_level_bytes(6, ew, eh) ? b + 8 : NULL;
            }
            break;
        case 'Z':
            if (n >= 8u) {
                zw = wl_rd_le32(b);
                zh = wl_rd_le32(b + 4);
                z = n - 8u >= wl_gx_tex_level_bytes(6, zw, zh) ? b + 8 : NULL;
            }
            break;
        case 'D':
            draws = n / 16u;
            dt = calloc(draws ? draws : 1u, sizeof *dt);
            for (uint32_t i = 0; dt != NULL && i < draws; i++) {
                dt[i].index = wl_rd_le32(b + 16u * i);
                dt[i].opcode = wl_rd_le32(b + 16u * i + 4u);
                dt[i].vertices = wl_rd_le32(b + 16u * i + 8u);
                dt[i].us = wl_rd_le32(b + 16u * i + 12u);
            }
            break;
        case 'E': ended = true; break;
        default: break;
        }
        at += 5u + n;
    }
    if (!ended) {
        printf("against: the console's play has no end record (cut short)\n");
    }
    if (dt != NULL && draws != 0u) {
        uint64_t total = 0;

        for (uint32_t i = 0; i < draws; i++) {
            total += dt[i].us;
        }
        qsort(dt, draws, sizeof *dt, by_time);
        printf("gpu: %u draws timed, %.3f ms in all; slowest:", (unsigned)draws, (double)total / 1000.0);
        for (uint32_t i = 0; i < draws && i < 10u; i++) {
            printf(" %u (op 0x%02x, %u vertices) %u us;", (unsigned)dt[i].index, (unsigned)dt[i].opcode,
                   (unsigned)dt[i].vertices, (unsigned)dt[i].us);
        }
        printf("\n");
    }
    if (opt->stop_after == 0u && qn != 0u && qn == bands && r->player != NULL && bands * rows == r->height) {
        // the picture's copies played again: as the host's picture's bands (their width the host's copy's)
        uint8_t *play = calloc((size_t)r->width * r->height, 4), *d = calloc((size_t)r->width * r->height, 4);
        uint32_t tb = wl_gx_tex_level_bytes(6, r->width, rows);

        (void)tb;
        for (uint32_t k = 0; play != NULL && k < qn; k++) {
            rgba8_untile(q[k], r->width, rows, play + (size_t)k * rows * r->width * 4u);
        }
        if (play != NULL && d != NULL) {
            Diff dh = diff_rgb(play, r->player, r->width, r->height, d);

            if (r->picture != NULL) {
                Diff dr = diff_rgb(play, r->picture, r->width, r->height, NULL);
                print_diff("against recording", &dr, r->width, r->height);
                code = dr.differ != 0u ? 1 : 0;
            }
            print_diff("against host", &dh, r->width, r->height);
            code = r->picture == NULL && dh.differ != 0u ? 1 : code;
            if (out != NULL) {
                write_png(out, "play.png", play, r->width, r->height);
                write_png(out, "play_diff.png", d, r->width, r->height);
            }
        }
        free(play);
        free(d);
    } else if (efb != NULL && r->player != NULL) {
        // stopped part way (or no picture's copies): the EFB against the host's, over the rows both have
        uint32_t w = ew < r->width ? ew : r->width, h = eh < r->height ? eh : r->height;
        uint8_t *play = calloc((size_t)ew * eh, 4), *a = calloc((size_t)w * h, 4), *b = calloc((size_t)w * h, 4),
                *d = calloc((size_t)w * h, 4);

        if (play != NULL && a != NULL && b != NULL && d != NULL) {
            Diff dh;

            rgba8_untile(efb, ew, eh, play);
            for (uint32_t y = 0; y < h; y++) {
                memcpy(a + (size_t)y * w * 4u, play + (size_t)y * ew * 4u, (size_t)w * 4u);
                memcpy(b + (size_t)y * w * 4u, r->player + (size_t)y * r->width * 4u, (size_t)w * 4u);
            }
            dh = diff_rgb(a, b, w, h, d);
            print_diff("against host (the EFB)", &dh, w, h);
            code = dh.differ != 0u ? 1 : 0;
            if (out != NULL) {
                write_png(out, "play.png", a, w, h);
                write_png(out, "play_diff.png", d, w, h);
            }
        }
        free(play);
        free(a);
        free(b);
        free(d);
    } else {
        printf("against: nothing to compare (%u bands of %u, %s)\n", (unsigned)qn, (unsigned)bands,
               efb != NULL ? "an EFB" : "no EFB");
        code = 2;
    }
    if (z != NULL && out != NULL) {
        uint8_t *zp = calloc((size_t)zw * zh, 4);

        if (zp != NULL) {
            rgba8_untile(z, zw, zh, zp);
            for (size_t k = 0; k < (size_t)zw * zh; k++) {
                zp[k * 4u + 1u] = zp[k * 4u + 2u] = zp[k * 4u]; // (Z's high byte as grey)
                zp[k * 4u + 3u] = 255;
            }
            write_png(out, "play_depth.png", zp, zw, zh);
        }
        free(zp);
    }
    free(dt);
    free(f);
    return code;
}

// ---- a console's play as the host's GX would make it (--fake-console: the compare's own check) ---------------------

// rows (stride w) into GX's RGBA8 tiles
static void rgba8_tile(const uint8_t *rows, uint32_t w, uint32_t h, uint8_t *tiles) {
    uint32_t tiles_w = (w + 3u) / 4u;

    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t *s = rows + ((size_t)y * w + x) * 4u;
            uint8_t *t = tiles + ((size_t)(y / 4u) * tiles_w + x / 4u) * 64u;
            uint32_t i = (y % 4u) * 4u + x % 4u;

            t[2u * i] = s[3];
            t[2u * i + 1u] = s[0];
            t[32u + 2u * i] = s[1];
            t[32u + 2u * i + 1u] = s[2];
        }
    }
}

static void fput_record(FILE *o, char tag, const void *a, uint32_t an, const void *b, uint32_t bn) {
    uint8_t h[5];

    h[0] = (uint8_t)tag;
    wl_wr_le32(h + 1, an + bn);
    fwrite(h, 1, 5, o);
    if (an != 0u) {
        fwrite(a, 1, an, o);
    }
    if (bn != 0u) {
        fwrite(b, 1, bn, o);
    }
}

// what wl_gxplay.dol writes for this play if the console's GX drew as the host's: the bands of the host's picture
// (a whole play) or its EFB (a play stopped part way), the same records
static int fake_console(const char *path, const uint8_t *file, size_t bytes, const WlGxfOptions *opt,
                        const WlGxfResult *r) {
    static WlGxReplay rp;
    FILE *o = fopen(path, "wb");
    char text[512], opts[256];
    uint8_t head[12];

    if (o == NULL || r->player == NULL) {
        if (o != NULL) {
            fclose(o);
        }
        printf("fake console: not written\n");
        return 2;
    }
    wl_gx_replay_init(&rp, &g_ro, NULL);
    for (size_t at = 12; at + 5u <= bytes;) {
        uint32_t n = wl_rd_le32(file + at + 1);
        if (n > bytes - at - 5u) {
            break;
        }
        if (file[at] == 'I' || file[at] == 'B') {
            wl_gx_replay_record(&rp, (char)file[at], file + at + 5, n);
        }
        at += 5u + n;
    }
    wl_gx_replay_options_text(&g_ro, opts, sizeof opts);
    snprintf(text, sizeof text, "name fake\noptions %s\nfake_console 1\n", opts[0] ? opts : "-");
    memcpy(head, "WLGXPLAY", 8);
    wl_wr_le32(head + 8, WL_GX_PLAY_VERSION);
    fwrite(head, 1, 12, o);
    fput_record(o, 'I', text, (uint32_t)strlen(text), NULL, 0);
    if (opt->stop_after == 0u && rp.band_count != 0u && rp.band_count * rp.band_rows == r->height) {
        uint8_t b[8 + 4 * WL_GX_REPLAY_BANDS];
        uint32_t band_bytes = wl_gx_tex_level_bytes(6, rp.fb_width, rp.band_rows);
        uint8_t *t = calloc(1, band_bytes);

        wl_wr_le32(b, rp.band_count);
        wl_wr_le32(b + 4, rp.band_rows);
        for (uint32_t i = 0; i < rp.band_count; i++) {
            wl_wr_le32(b + 8u + 4u * i, rp.band[i]);
        }
        fput_record(o, 'B', b, 8u + 4u * rp.band_count, NULL, 0);
        for (uint32_t i = 0; t != NULL && i < rp.band_count; i++) {
            memset(t, 0, band_bytes);
            rgba8_tile(r->player + (size_t)i * rp.band_rows * r->width * 4u, r->width, rp.band_rows, t);
            fput_record(o, 'Q', t, band_bytes, NULL, 0);
        }
        free(t);
    } else {
        uint8_t wh[8], *t = calloc(1, wl_gx_tex_level_bytes(6, r->width, r->height));

        wl_wr_le32(wh, r->width);
        wl_wr_le32(wh + 4, r->height);
        if (t != NULL) {
            rgba8_tile(r->player, r->width, r->height, t);
            fput_record(o, 'F', wh, 8, t, wl_gx_tex_level_bytes(6, r->width, r->height));
        }
        free(t);
    }
    fput_record(o, 'E', NULL, 0, NULL, 0);
    fclose(o);
    wl_gx_replay_free(&rp);
    printf("wrote %s (a console play as the host's GX draws it)\n", path);
    return 0;
}

int main(int argc, char **argv) {
    const char *path = NULL, *out = NULL, *against_path = NULL, *stream_out = NULL, *fake_path = NULL;
    const char *tluts_path = NULL;
    uint8_t *tluts = NULL;
    bool stream = false;
    WlGxfOptions opt;
    WlGxfResult r;
    uint8_t *file;
    size_t size = 0;
    WlResult res;
    int i, code;

    memset(&opt, 0, sizeof opt);
    memset(&g_ro, 0, sizeof g_ro);
    memset(&g_state, 0, sizeof g_state);
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out = argv[++i];
        } else if (strcmp(argv[i], "--stop") == 0 && i + 1 < argc) {
            opt.stop_after = (uint32_t)strtoul(argv[++i], NULL, 0);
            g_ro.stop_after = opt.stop_after;
        } else if ((strcmp(argv[i], "--leave") == 0 || strcmp(argv[i], "--only") == 0) && i + 1 < argc) {
            g_ro.only = strcmp(argv[i], "--only") == 0;
            if (!wl_gx_replay_parse_draws(&g_ro, argv[++i])) {
                fprintf(stderr, "%s: not a list of draws (12,40-45)\n", argv[i]);
                return 2;
            }
            opt.leave = on_leave;
        } else if (strcmp(argv[i], "--draws") == 0) {
            opt.draw = on_draw;
            g_draws = true;
        } else if (strcmp(argv[i], "--mask") == 0 && i + 1 < argc) {
            if (!mask_read(argv[++i])) {
                fprintf(stderr, "%s: not read (x y lines)\n", argv[i]);
                return 2;
            }
            opt.draw = on_draw;
        } else if (strcmp(argv[i], "--pixel") == 0 && i + 1 < argc) {
            if (sscanf(argv[++i], "%d,%d", &g_pixel_x, &g_pixel_y) != 2 || g_pixel_x < 0 || g_pixel_y < 0 ||
                g_pixel_x >= (int)WL_GXSOFT_EFB_WIDTH || g_pixel_y >= (int)WL_GXSOFT_EFB_HEIGHT) {
                fprintf(stderr, "%s: not an EFB pixel (X,Y)\n", argv[i]);
                return 2;
            }
            opt.draw = on_draw;
        } else if (strcmp(argv[i], "--tluts") == 0 && i + 1 < argc) {
            tluts_path = argv[++i];
        } else if (strcmp(argv[i], "--tmem") == 0 && i + 1 < argc) {
            i++;
            opt.tmem = strcmp(argv[i], "model") == 0      ? WL_GXF_TMEM_MODEL
                       : strcmp(argv[i], "capacity") == 0 ? WL_GXF_TMEM_CAPACITY
                                                          : 0xFFu;
            if (opt.tmem == 0xFFu) {
                fprintf(stderr, "%s: not a texture cache model (model, capacity)\n", argv[i]);
                return 2;
            }
            opt.stale = on_stale;
            opt.invalidate = on_invalidate;
        } else if (strcmp(argv[i], "--vcache") == 0 && i + 1 < argc) {
            unsigned sets = 0, ways = 0;
            char how[16] = "";

            ++i;
            if (sscanf(argv[i], "%15[a-z],%u,%u", how, &sets, &ways) < 1 ||
                (strcmp(how, "count") != 0 && strcmp(how, "model") != 0) || sets > 4096u || ways > 64u) {
                fprintf(stderr, "%s: not a vertex cache model (count|model[,SETS,WAYS])\n", argv[i]);
                return 2;
            }
            opt.vcache = strcmp(how, "model") == 0 ? WL_GXF_VCACHE_MODEL : WL_GXF_VCACHE_COUNT;
            opt.vcache_sets = (uint16_t)sets;
            opt.vcache_ways = (uint16_t)ways;
            opt.vcache_stale = on_vcache_stale;
            opt.vcache_invalidate = on_vcache_invalidate;
        } else if (strcmp(argv[i], "--vcache-changed") == 0) {
            g_vcache_changed = true;
        } else if (strcmp(argv[i], "--vcache-tags") == 0 && i + 1 < argc) {
            opt.vcache_tag_bits = (uint8_t)strtoul(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--tmem-tags") == 0 && i + 1 < argc) {
            opt.tmem_tag_bits = (uint8_t)strtoul(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--state") == 0 && i + 1 < argc) {
            g_state.only = true;
            if (!wl_gx_replay_parse_draws(&g_state, argv[++i])) {
                fprintf(stderr, "%s: not a list of draws (12,40-45)\n", argv[i]);
                return 2;
            }
            opt.state = on_state;
        } else if (strcmp(argv[i], "--stream-check") == 0) {
            stream = true;
        } else if (strcmp(argv[i], "--stream-out") == 0 && i + 1 < argc) {
            stream = true;
            stream_out = argv[++i];
        } else if (strcmp(argv[i], "--against") == 0 && i + 1 < argc) {
            against_path = argv[++i];
        } else if (strcmp(argv[i], "--fake-console") == 0 && i + 1 < argc) {
            fake_path = argv[++i];
        } else if (argv[i][0] != '-' && path == NULL) {
            path = argv[i];
        } else {
            path = NULL;
            break;
        }
    }
    if (path == NULL) {
        fprintf(stderr, "usage: gxfifo_play <file.gxf> [--out DIR] [--stop N] [--leave LIST | --only LIST] [--draws] "
                        "[--pixel X,Y] [--state LIST] [--tluts OTHER.gxf] [--tmem model|capacity] "
                        "[--vcache count|model[,SETS,WAYS] [--vcache-changed] [--vcache-tags BITS]] "
                        "[--stream-check [--stream-out FILE]] "
                        "[--against PLAY.gxo] [--fake-console PLAY.gxo]\n");
        return 2;
    }
    file = read_file(path, &size);
    if (file == NULL) {
        fprintf(stderr, "cannot read %s\n", path);
        return 2;
    }
    if (tluts_path != NULL) {
        size_t tluts_size = 0;

        tluts = read_file(tluts_path, &tluts_size);
        if (tluts == NULL) {
            fprintf(stderr, "cannot read %s\n", tluts_path);
            free(file);
            return 2;
        }
        opt.tluts = tluts;
        opt.tluts_bytes = tluts_size;
    }
    res = wl_gxf_play(file, size, &opt, &r);
    if (res != WL_OK) {
        fprintf(stderr, "%s: not played (%s)\n", path, wl_result_name(res));
        free(file);
        free(tluts);
        return 2;
    }
    printf("%s", r.info);
    if (r.info[0] != '\0' && r.info[strlen(r.info) - 1u] != '\n') {
        printf("\n");
    }
    printf("played: %u records, %u KB of commands, %u memory records, %u primitives (%u vertices), %u copies, %u "
           "clears, %u TLUT loads, %u texture invalidations, %u display lists%s\n",
           (unsigned)r.records, (unsigned)(r.command_bytes >> 10), (unsigned)r.memory_records, (unsigned)r.primitives,
           (unsigned)r.vertices, (unsigned)r.copies, (unsigned)r.clears, (unsigned)r.tlut_loads,
           (unsigned)r.invalidates, (unsigned)r.lists, r.ended ? "" : " (the recording has no end record: cut short)");
    if (r.parse_bad != 0u || r.unknown_size != 0u) {
        printf("out of step: %u commands GX does not know, %u primitives of a size not known (what follows not "
               "played)\n",
               (unsigned)r.parse_bad, (unsigned)r.unknown_size);
    }
    if (opt.tmem != WL_GXF_TMEM_OFF) {
        printf("texture cache: %u draws read stale lines (%u maps), %llu of %llu lines read resident, %llu stale; "
               "%u invalidations (%llu lines), %llu evicted; %u TLUT loads into cached TMEM, %u draws with maps' "
               "regions overlapping\n",
               (unsigned)r.tmem_draws_stale, (unsigned)r.tmem_maps_stale, (unsigned long long)r.tmem_lines_hit,
               (unsigned long long)r.tmem_lines_read, (unsigned long long)r.tmem_lines_stale,
               (unsigned)r.tmem_invalidates, (unsigned long long)r.tmem_lines_invalidated,
               (unsigned long long)r.tmem_lines_evicted, (unsigned)r.tmem_tlut_into_cache,
               (unsigned)r.tmem_region_overlaps);
        printf("texture cache regions: %s\n", r.tmem_regions);
        printf("textures written within the frame: %u maps read %llu lines changed since a draw read them\n",
               (unsigned)r.tmem_maps_rewritten, (unsigned long long)r.tmem_lines_rewritten);
        if (opt.tmem_tag_bits != 0u) {
            printf("texture cache tags of %u bits: %llu hits on another address's line\n", (unsigned)opt.tmem_tag_bits,
                   (unsigned long long)r.tmem_lines_alias);
        }
    }
    if (opt.vcache != WL_GXF_VCACHE_OFF) {
        const WlGxfVcacheStats *v = &r.vcache;

        printf("vertex cache: %u invalidations, %u indexed XF loads; %llu line reads, %llu misses; %llu stale (%u "
               "draws), %llu changed since read with no invalidation (%u draws), %llu not judged\n",
               (unsigned)r.vc_invalidates, (unsigned)r.xf_indexed_loads, (unsigned long long)v->reads,
               (unsigned long long)v->misses, (unsigned long long)v->stale, (unsigned)v->draws_stale,
               (unsigned long long)v->bound, (unsigned)v->draws_bound, (unsigned long long)v->unknown);
        printf("vertex cache in MEM1: %llu stale, %llu changed since read; %llu hits on another address's line\n",
               (unsigned long long)v->stale_mem1, (unsigned long long)v->bound_mem1, (unsigned long long)v->alias);
    }
    printf("approximated:");
    {
        unsigned shown = 0;
        for (unsigned k = 0; k < WL_GXF_APPROXS; k++) {
            if (r.approx[k] != 0u) {
                printf(" %s %u", wl_gxf_approx_name(k), (unsigned)r.approx[k]);
                shown++;
            }
        }
        printf("%s\n", shown == 0u ? " nothing" : "");
    }
    if (r.console) {
        // (the console picture's state: the recorder's flags and the player's look at its bands, gx_record.h)
        char why[256];
        wl_gx_picture_flags_text(r.console_flags, why, sizeof why);
        if ((r.console_flags & WL_GX_PICTURE_SUSPECT) != 0u) {
            printf("console picture: SUSPECT (%s): the compare below is not GX's against the player's\n", why);
        } else if (r.console_widened != 0u) {
            printf("console picture: %u bands widened in place by a shot (read at the framebuffer's width, the copy's "
                   "columns taken)\n",
                   (unsigned)r.console_widened);
        } else {
            printf("console picture: as GX copied it\n");
        }
    }
    if (r.picture != NULL) {
        if (r.differ == 0u) {
            printf("compare: identical (%u x %u)\n", (unsigned)r.width, (unsigned)r.height);
        } else {
            printf("compare: %u of %u x %u pixels differ (max %u, mean %.3f), box %u,%u-%u,%u\n", (unsigned)r.differ,
                   (unsigned)r.width, (unsigned)r.height, (unsigned)r.max_diff, r.mean_diff, (unsigned)r.box[0],
                   (unsigned)r.box[1], (unsigned)r.box[2], (unsigned)r.box[3]);
        }
    } else {
        printf("compare: none (%s)\n", !r.console ? "the recording has no console picture"
                                       : opt.stop_after != 0u ? "--stop: the EFB part way"
                                                              : "the picture's copies were not played");
    }
    if (out != NULL && r.player != NULL) {
        write_png(out, "player.png", r.player, r.width, r.height);
        if (r.picture != NULL) {
            uint8_t *d = malloc((size_t)r.width * r.height * 4u);

            write_png(out, "console.png", r.picture, r.width, r.height);
            if (d != NULL) {
                (void)diff_rgb(r.player, r.picture, r.width, r.height, d);
                write_png(out, "diff.png", d, r.width, r.height);
            }
            free(d);
        }
    }
    code = r.picture != NULL && (r.differ != 0u || (r.console_flags & WL_GX_PICTURE_SUSPECT) != 0u) ? 1 : 0;
    if (stream) {
        int s = stream_check(file, size, &r, stream_out);
        code = s > code ? s : code;
    }
    if (fake_path != NULL) {
        int f = fake_console(fake_path, file, size, &opt, &r);
        code = f > code ? f : code;
    }
    if (against_path != NULL) {
        code = against(against_path, &opt, &r, out);
    }
    wl_gxf_result_free(&r);
    free(file);
    free(tluts);
    return code;
}
