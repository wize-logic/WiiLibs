// SPDX-License-Identifier: MIT
// The stream of pictures (shotstream.h): slots taken at each frame, handed to the log's writer in their order, and
// appended to one file.
#include "xbox/runtime/shotstream.h"

#include <stdio.h>
#include <string.h>

#include "wl/base/endian.h"
#include "wl/platform/fs.h"

#define TAG "stream"

static uint32_t ld(const uint32_t *p) {
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static void st(uint32_t *p, uint32_t v) {
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}

static uint8_t *slot_mem(const WlShotStream *s, uint32_t i) {
    return s->mem + (size_t)i * s->slot_bytes;
}

// ---- The file's records ----------------------------------------------------------------------------------------

void wl_shot_stream_file_head(uint8_t out[WL_SS_FILE_HEAD], uint32_t format, uint32_t slots, uint64_t t0_us,
                              const char *name) {
    size_t n = name != NULL ? strlen(name) : 0u;
    memset(out, 0, WL_SS_FILE_HEAD);
    memcpy(out, "WLSS", 4);
    wl_wr_le32(out + 4, WL_SS_VERSION);
    wl_wr_le32(out + 8, WL_SS_FILE_HEAD);
    wl_wr_le32(out + 12, WL_SS_FRAME_HEAD);
    wl_wr_le32(out + 16, format);
    wl_wr_le32(out + 20, slots);
    wl_wr_le64(out + 24, t0_us);
    memcpy(out + 32, name, n < 31u ? n : 31u); // (31 at most: shotstream.h)
}

void wl_shot_stream_frame_head(uint8_t out[WL_SS_FRAME_HEAD], const WlShotStreamFrameHead *h) {
    memset(out, 0, WL_SS_FRAME_HEAD);
    memcpy(out, "WLSF", 4);
    wl_wr_le16(out + 4, (uint16_t)h->width);
    wl_wr_le16(out + 6, (uint16_t)h->height);
    wl_wr_le32(out + 8, h->bytes);
    wl_wr_le32(out + 12, h->seq);
    wl_wr_le32(out + 16, h->frame);
    wl_wr_le32(out + 20, h->gx_frame);
    wl_wr_le32(out + 24, h->flip);
    wl_wr_le32(out + 28, h->dropped);
    wl_wr_le64(out + 32, h->t_us);
    wl_wr_le32(out + 40, h->format);
    wl_wr_le32(out + 44, h->queued);
    wl_wr_le32(out + 48, h->shown);
    wl_wr_le32(out + 52, h->retraces);
    wl_wr_le32(out + 56, h->present);
}

void wl_shot_stream_end_head(uint8_t out[WL_SS_FRAME_HEAD], uint32_t presented, uint32_t taken, uint32_t dropped,
                             uint32_t written, uint32_t failed) {
    memset(out, 0, WL_SS_FRAME_HEAD);
    memcpy(out, "WLSE", 4);
    wl_wr_le32(out + 4, presented);
    wl_wr_le32(out + 8, taken);
    wl_wr_le32(out + 12, dropped);
    wl_wr_le32(out + 16, written);
    wl_wr_le32(out + 20, failed);
}

// ---- The writer's jobs ----------------------------------------------------------------------------------------

static void open_job(void *user) {
    WlShotStream *s = user;
    char dir[WL_FS_PATH_MAX];
    uint8_t head[WL_SS_FILE_HEAD];

    memcpy(dir, s->path, sizeof dir);
    char *slash = strrchr(dir, '/');
    if (slash != NULL) {
        *slash = '\0';
        (void)wl_platform_fs_mkdir(dir);
    }
    s->file = NULL;
    if (wl_platform_fs_open(s->path, WL_FILE_WRITE_NEW, &s->file) != WL_OK) {
        WL_LOG_W(TAG, "stream %s: cannot make %s", s->name, s->path);
        s->file = NULL;
        return;
    }
    (void)wl_platform_fs_expect(s->file, WL_FS_EXPECT_STREAM); // (grown ahead in large steps: fs.h)
    wl_shot_stream_file_head(head, WL_SS_FORMAT_RGB565, s->slots, s->t0, s->name);
    if (wl_platform_fs_write(s->file, head, sizeof head) != WL_OK) {
        WL_LOG_W(TAG, "stream %s: cannot write %s", s->name, s->path);
        wl_platform_fs_close(s->file);
        s->file = NULL;
        return;
    }
    s->st.bytes += sizeof head;
}

static void frame_job(void *user) {
    WlShotStreamJob *j = user;
    WlShotStream *s = j->s;
    uint32_t i = j->slot;

    if (s->file != NULL) {
        uint64_t t0 = wl_platform_time_us();
        if (wl_platform_fs_write(s->file, s->head[i], WL_SS_FRAME_HEAD) == WL_OK &&
            wl_platform_fs_write(s->file, slot_mem(s, i), s->bytes[i]) == WL_OK) {
            uint32_t ms = (uint32_t)((wl_platform_time_us() - t0) / 1000u);
            s->st.written++;
            s->st.bytes += WL_SS_FRAME_HEAD + s->bytes[i];
            s->st.write_ms += ms;
            s->st.write_ms_max = ms > s->st.write_ms_max ? ms : s->st.write_ms_max;
        } else {
            WL_LOG_W(TAG, "stream %s: a write to %s failed (%u frames written): the rest not written", s->name,
                     s->path, (unsigned)s->st.written);
            wl_platform_fs_close(s->file);
            s->file = NULL;
            s->st.failed++;
        }
    } else {
        s->st.failed++;
    }
    st(&s->state[i], WL_SS_FREE);
}

static void close_job(void *user) {
    WlShotStream *s = user;
    uint8_t end[WL_SS_FRAME_HEAD];

    if (s->file != NULL) {
        wl_shot_stream_end_head(end, s->st.presented, s->st.taken, s->st.dropped, s->st.written, s->st.failed);
        if (wl_platform_fs_write(s->file, end, sizeof end) == WL_OK) {
            s->st.bytes += sizeof end;
        }
        wl_platform_fs_close(s->file);
        s->file = NULL;
    }
    if (s->ops.closed != NULL) {
        s->ops.closed(s->ops.user, &s->st, s->path);
    }
}

// ---- The takers' side -----------------------------------------------------------------------------------------

WlResult wl_shot_stream_start(WlShotStream *s, const WlShotStreamOps *ops, uint8_t *mem, uint32_t mem_bytes,
                              uint32_t width, uint32_t height, const char *path, const char *name, uint64_t now_us) {
    if (s == NULL || ops == NULL || ops->retired == NULL || ops->queue == NULL || mem == NULL ||
        (uintptr_t)mem % 32u != 0u || width == 0u || height == 0u || path == NULL || name == NULL ||
        strlen(path) >= sizeof s->path) {
        return WL_ERR_ARG;
    }
    memset(s, 0, sizeof *s);
    s->ops = *ops;
    s->mem = mem;
    s->slot_bytes = ((uint32_t)wl_gx_tex_bytes(WL_GX_TEX_RGB565, width, height) + 31u) & ~31u;
    s->slots = mem_bytes / s->slot_bytes;
    s->slots = s->slots < WL_SS_SLOTS_MAX ? s->slots : WL_SS_SLOTS_MAX;
    if (s->slots == 0u) {
        return WL_ERR_NOMEM;
    }
    for (uint32_t i = 0; i < WL_SS_SLOTS_MAX; i++) {
        s->job[i].s = s;
        s->job[i].slot = i;
    }
    s->t0 = now_us;
    snprintf(s->name, sizeof s->name, "%s", name);
    snprintf(s->path, sizeof s->path, "%s", path);
    if (!s->ops.queue(s->ops.user, open_job, s)) {
        return WL_ERR_AGAIN;
    }
    __atomic_store_n(&s->on, true, __ATOMIC_RELEASE);
    return WL_OK;
}

uint32_t wl_shot_stream_busy(const WlShotStream *s) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < s->slots; i++) {
        n += ld(&s->state[i]) != WL_SS_FREE ? 1u : 0u;
    }
    return n;
}

// the slots copying or refused (still to be handed on)
static uint32_t pending(const WlShotStream *s) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < s->slots; i++) {
        uint32_t k = ld(&s->state[i]);
        n += k == WL_SS_COPYING || k == WL_SS_READY ? 1u : 0u;
    }
    return n;
}

uint32_t wl_shot_stream_collect(WlShotStream *s) {
    uint32_t idle = 0;
    if (!__atomic_compare_exchange_n(&s->collecting, &idle, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        return pending(s); // (another thread collects now)
    }
    for (;;) {
        // the oldest frame not yet handed on (the GPU passes them in order; the file keeps it)
        uint32_t best = UINT32_MAX;
        for (uint32_t i = 0; i < s->slots; i++) {
            uint32_t k = ld(&s->state[i]);
            if ((k == WL_SS_COPYING || k == WL_SS_READY) &&
                (best == UINT32_MAX || (int32_t)(s->seq[i] - s->seq[best]) < 0)) {
                best = i;
            }
        }
        if (best == UINT32_MAX) {
            break;
        }
        if (ld(&s->state[best]) == WL_SS_COPYING) {
            if (!s->ops.retired(s->ops.user, s->gx[best])) {
                break;
            }
            if (s->ops.invalidate != NULL) {
                s->ops.invalidate(s->ops.user, slot_mem(s, best), s->bytes[best]);
            }
            st(&s->state[best], WL_SS_READY);
        }
        st(&s->state[best], WL_SS_QUEUED); // (before the hand-off: a job run at once frees it)
        if (!s->ops.queue(s->ops.user, frame_job, &s->job[best])) {
            st(&s->state[best], WL_SS_READY);
            s->st.refused++;
            break;
        }
    }
    uint32_t n = pending(s);
    __atomic_store_n(&s->collecting, 0u, __ATOMIC_RELEASE);
    return n;
}

void *wl_shot_stream_take(WlShotStream *s, uint32_t gx_frame, uint32_t frame, uint32_t flip, uint64_t now_us,
                          uint32_t w, uint32_t h, uint32_t bytes) {
    if (!__atomic_load_n(&s->on, __ATOMIC_ACQUIRE)) {
        return NULL;
    }
    (void)wl_shot_stream_collect(s);
    uint32_t seq = s->st.presented++;
    if (bytes == 0u || bytes > s->slot_bytes || w == 0u || h == 0u || w > 0xFFFFu || h > 0xFFFFu) {
        s->st.dropped++;
        return NULL;
    }
    uint32_t i = 0;
    for (; i < s->slots; i++) {
        uint32_t free_state = WL_SS_FREE;
        if (__atomic_compare_exchange_n(&s->state[i], &free_state, WL_SS_COPYING, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_RELAXED)) {
            break;
        }
    }
    if (i == s->slots) {
        s->st.dropped++; // (every slot still on its way to the card: never waited for)
        return NULL;
    }
    WlShotStreamFrameHead fh = {w, h, bytes, seq, frame, gx_frame, flip, s->st.dropped, now_us - s->t0,
                                WL_SS_FORMAT_RGB565, 0, 0, 0, 0};
    wl_shot_stream_frame_head(s->head[i], &fh);
    s->seq[i] = seq;
    s->gx[i] = gx_frame;
    s->bytes[i] = bytes;
    s->st.taken++;
    uint32_t busy = wl_shot_stream_busy(s);
    s->st.most_busy = busy > s->st.most_busy ? busy : s->st.most_busy;
    return slot_mem(s, i);
}

void wl_shot_stream_stop(WlShotStream *s) {
    __atomic_store_n(&s->on, false, __ATOMIC_RELEASE);
}

bool wl_shot_stream_close(WlShotStream *s, bool abandon) {
    if (!s->closing) {
        uint32_t n = wl_shot_stream_collect(s);
        if (n != 0u && !abandon) {
            return false;
        }
        for (uint32_t i = 0; i < s->slots && n != 0u; i++) {
            uint32_t k = ld(&s->state[i]);
            if (k == WL_SS_COPYING) {
                s->st.abandoned++; // (the GPU may still write it: the slots stay its, closed() is told)
            } else if (k == WL_SS_READY) {
                s->st.failed++; // (the writer's queue refused it to the end)
                st(&s->state[i], WL_SS_FREE);
            }
        }
        s->closing = true;
    }
    return s->ops.queue(s->ops.user, close_job, s);
}

// ---- The host's pictures (wl/gxsoft's RGBA8 frame) ------------------------------------------------------------

void wl_shot_stream_box_rgb565(uint8_t *out, uint32_t w, uint32_t h, const uint8_t *rgba, uint32_t sw, uint32_t sh) {
    uint32_t tiles_x = (w + 3u) / 4u, tiles_y = (h + 3u) / 4u;
    for (uint32_t ty = 0; ty < tiles_y; ty++) {
        for (uint32_t tx = 0; tx < tiles_x; tx++) {
            uint8_t *t = out + ((size_t)ty * tiles_x + tx) * 32u;
            for (uint32_t p = 0; p < 16u; p++) {
                uint32_t x = tx * 4u + p % 4u, y = ty * 4u + p / 4u, c[3] = {0, 0, 0};
                if (x < w && y < h && 2u * x + 1u < sw && 2u * y + 1u < sh) {
                    for (uint32_t k = 0; k < 3u; k++) {
                        const uint8_t *a = rgba + ((size_t)(2u * y) * sw + 2u * x) * 4u + k;
                        c[k] = ((uint32_t)a[0] + a[4] + a[(size_t)sw * 4u] + a[(size_t)sw * 4u + 4u] + 2u) / 4u;
                    }
                }
                wl_wr_be16(t + p * 2u, (uint16_t)((c[0] >> 3) << 11 | (c[1] >> 2) << 5 | c[2] >> 3));
            }
        }
    }
}

void wl_shot_stream_feed_rgba(WlShotStream *s, const uint8_t *rgba, uint32_t sw, uint32_t sh, uint32_t gx_frame,
                              uint32_t frame, uint32_t flip, uint64_t now_us) {
    uint32_t w = (sw / 2u) & ~3u, h = (sh / 2u) & ~3u;
    uint32_t bytes = (uint32_t)wl_gx_tex_bytes(WL_GX_TEX_RGB565, w, h);
    uint8_t *px = wl_shot_stream_take(s, gx_frame, frame, flip, now_us, w, h, bytes);
    if (px != NULL) {
        wl_shot_stream_box_rgb565(px, w, h, rgba, sw, sh);
        (void)wl_shot_stream_collect(s);
    }
}
