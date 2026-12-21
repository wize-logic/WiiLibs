// SPDX-License-Identifier: MIT
// STUB of ps2/host/disc's reader: one image or its pieces through the platform's
// files, no cache, no read-ahead. Built only while ps2/host/disc/ has no header of its own.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ps2/host/disc/wl_ps2_disc.h"
#include "wl/platform/platform.h"

#define PIECES_MAX 16u

struct WlPs2Disc {
    WlPlatformFile *file[PIECES_MAX];
    uint64_t start[PIECES_MAX + 1]; // start[i]: the image's offset of piece i; start[count]: the size
    uint32_t count;
};

void wl_ps2_disc_close(WlPs2Disc *d) {
    if (d == NULL) {
        return;
    }
    for (uint32_t i = 0; i < d->count; i++) {
        wl_platform_fs_close(d->file[i]);
    }
    free(d);
}

WlResult wl_ps2_disc_open(WlPs2Disc **out, const char *path_or_prefix) {
    if (out == NULL || path_or_prefix == NULL) {
        return WL_ERR_ARG;
    }
    *out = NULL;
    WlPs2Disc *d = calloc(1, sizeof *d);
    if (d == NULL) {
        return WL_ERR_NOMEM;
    }
    WlPlatformFile *f = NULL;
    if (wl_platform_fs_open(path_or_prefix, WL_FILE_READ, &f) == WL_OK) {
        d->file[0] = f;
        d->start[1] = wl_platform_fs_size(f);
        d->count = 1;
    } else {
        char name[256];
        for (uint32_t i = 0; i < PIECES_MAX; i++) {
            if (snprintf(name, sizeof name, "%s.%03u", path_or_prefix, (unsigned)i) >= (int)sizeof name) {
                wl_ps2_disc_close(d);
                return WL_ERR_ARG;
            }
            if (wl_platform_fs_open(name, WL_FILE_READ, &f) != WL_OK) {
                break;
            }
            d->file[i] = f;
            d->start[i + 1] = d->start[i] + wl_platform_fs_size(f);
            d->count = i + 1;
        }
    }
    if (d->count == 0u) {
        free(d);
        return WL_ERR_NOT_FOUND;
    }
    *out = d;
    return WL_OK;
}

uint64_t wl_ps2_disc_size(const WlPs2Disc *d) {
    return d != NULL ? d->start[d->count] : 0u;
}

WlResult wl_ps2_disc_read(WlPs2Disc *d, uint64_t offset, void *dst, size_t size) {
    if (d == NULL || (dst == NULL && size != 0u)) {
        return WL_ERR_ARG;
    }
    if (offset > d->start[d->count] || size > d->start[d->count] - offset) {
        return WL_ERR_RANGE;
    }
    uint8_t *to = dst;
    uint32_t piece = 0;
    while (size > 0u) {
        while (piece + 1u < d->count && offset >= d->start[piece + 1]) {
            piece++;
        }
        uint64_t in_piece = d->start[piece + 1] - offset;
        uint32_t n = (uint32_t)(size < in_piece ? size : in_piece);
        if (n > (1u << 20)) {
            n = 1u << 20;
        }
        WlResult r = wl_platform_fs_read_at(d->file[piece], offset - d->start[piece], to, n);
        if (r != WL_OK) {
            return r;
        }
        to += n;
        offset += n;
        size -= n;
    }
    return WL_OK;
}
