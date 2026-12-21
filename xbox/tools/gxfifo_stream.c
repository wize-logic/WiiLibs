// SPDX-License-Identifier: MIT
// What the console's player sends GX, as a recording (gxfifo_stream.h).
#include "xbox/tools/gxfifo_stream.h"

#include <stdlib.h>
#include <string.h>

#include "wl/base/endian.h"

typedef struct {
    uint8_t *b, *pend;
    size_t n, cap, pn, pcap;
    bool failed;
    WlGxReplay *rp;
} Stream;

static void put(Stream *s, const void *data, size_t n) {
    if (s->failed || n == 0u) {
        return;
    }
    if (s->n + n > s->cap) {
        size_t cap = s->cap ? s->cap : 1u << 20;
        uint8_t *grown;

        while (cap < s->n + n) {
            cap *= 2u;
        }
        grown = realloc(s->b, cap);
        if (grown == NULL) {
            s->failed = true;
            return;
        }
        s->b = grown;
        s->cap = cap;
    }
    memcpy(s->b + s->n, data, n);
    s->n += n;
}

static void put_record(Stream *s, char tag, const void *a, uint32_t an, const void *b, uint32_t bn) {
    uint8_t h[5];

    h[0] = (uint8_t)tag;
    wl_wr_le32(h + 1, an + bn);
    put(s, h, 5);
    put(s, a, an);
    put(s, b, bn);
}

static void flush(Stream *s) {
    if (s->pn != 0u) {
        put_record(s, 'C', s->pend, (uint32_t)s->pn, NULL, 0);
        s->pn = 0;
    }
}

static void on_fifo(void *user, const uint8_t *b, uint32_t n) {
    Stream *s = user;

    if (s->pn + n > s->pcap) {
        size_t cap = s->pcap ? s->pcap : 65536u;
        uint8_t *grown;

        while (cap < s->pn + n) {
            cap *= 2u;
        }
        grown = realloc(s->pend, cap);
        if (grown == NULL) {
            s->failed = true;
            return;
        }
        s->pend = grown;
        s->pcap = cap;
    }
    memcpy(s->pend + s->pn, b, n);
    s->pn += n;
}

static bool on_drain(void *user) {
    flush(user);
    return true;
}

static void on_memory(void *user, void *cpu, uint32_t bytes) {
    Stream *s = user;
    uint8_t a[4];

    flush(s);
    wl_wr_le32(a, s->rp->pool_phys + (uint32_t)((uint8_t *)cpu - s->rp->pool));
    put_record(s, 'M', a, 4, cpu, bytes);
}

// each record of a recording through the replay (or, with `copy`, those tags copied to the stream)
static void records(WlGxReplay *rp, Stream *s, const char *copy, const uint8_t *file, size_t bytes) {
    size_t at = 12;

    while (at + 5u <= bytes) {
        char tag = (char)file[at];
        uint32_t n = wl_rd_le32(file + at + 1);

        if (n > bytes - at - 5u) {
            break;
        }
        if (copy == NULL) {
            wl_gx_replay_record(rp, tag, file + at + 5, n);
        } else if (strchr(copy, tag) != NULL) {
            put_record(s, tag, file + at + 5, n, NULL, 0);
        }
        at += 5u + n;
    }
}

WlResult wl_gxf_console_stream(const uint8_t *file, size_t bytes, const WlGxReplayOptions *opt, uint8_t **out,
                               size_t *out_bytes, WlGxReplayStats *stats) {
    static WlGxReplay rp;
    Stream s;
    WlGxReplaySink sink;
    uint32_t pool_bytes = 0, zero[3] = {0, 0, 0};
    uint8_t head[12], *pool;
    WlResult res = WL_OK;

    *out = NULL;
    *out_bytes = 0;
    if (bytes < 12u || memcmp(file, "WLGXFIFO", 8) != 0 || wl_rd_le32(file + 8) != WL_GX_RECORD_VERSION) {
        return WL_ERR_FORMAT;
    }
    memset(&s, 0, sizeof s);
    s.rp = &rp;
    sink.user = &s;
    sink.fifo = on_fifo;
    sink.drain = on_drain;
    sink.memory = on_memory;
    sink.draw = NULL;
    wl_gx_replay_init(&rp, opt, &sink);
    records(&rp, NULL, NULL, file, bytes);
    if (wl_gx_replay_plan_end(&rp, &pool_bytes) != WL_OK || (pool = calloc(1, pool_bytes)) == NULL) {
        if (stats != NULL) {
            *stats = rp.stats;
        }
        wl_gx_replay_free(&rp);
        return WL_ERR_NOMEM;
    }
    memcpy(head, "WLGXFIFO", 8);
    wl_wr_le32(head + 8, WL_GX_RECORD_VERSION);
    put(&s, head, 12);
    records(&rp, &s, "I", file, bytes);
    put_record(&s, 'S', zero, sizeof zero, NULL, 0);
    wl_gx_replay_play_begin(&rp, pool, WL_GXF_STREAM_PHYS);
    if (rp.band_count != 0u) {
        uint8_t b[8 + 4 * WL_GX_REPLAY_BANDS];

        wl_wr_le32(b, rp.band_count);
        wl_wr_le32(b + 4, rp.band_rows);
        for (uint32_t i = 0; i < rp.band_count; i++) {
            wl_wr_le32(b + 8u + 4u * i, wl_gx_replay_address(&rp, rp.band[i]));
        }
        put_record(&s, 'B', b, 8u + 4u * rp.band_count, NULL, 0);
    }
    records(&rp, NULL, NULL, file, bytes);
    (void)wl_gx_replay_play_end(&rp);
    flush(&s);
    records(&rp, &s, "EPQ", file, bytes);
    if (stats != NULL) {
        *stats = rp.stats;
    }
    free(pool);
    free(s.pend);
    wl_gx_replay_free(&rp);
    if (s.failed) {
        free(s.b);
        return WL_ERR_NOMEM;
    }
    *out = s.b;
    *out_bytes = s.n;
    return res;
}
