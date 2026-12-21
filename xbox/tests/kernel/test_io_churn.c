// SPDX-License-Identifier: MIT
// Why the guest file I/O buffers and the shot's bands are had once (nt_file.c's pool, play.c's reserve): a model
// of the console's heap. A first-fit heap with a LIFO free list (wl/platform/mem_heap.h, newlib's habit of giving
// the block freed last first) serves a stream of small long-lived blocks (strings, list nodes, a texture's
// pieces: 64 B-12 KB, freed later in another order) between large short-lived ones: a guest read's 256 KB buffer
// asked for and given back each time, and every 40th event a shot's 30 bands of 40 KB held for 8 events. Asked
// of the heap each time, the large blocks' holes are cut up by the small ones, and the large requests fail
// with the bytes free (on the console: 77% fragmented, largest 517 KB of 2276 KB free; 15 I/O buffers and 13 shots
// refused). Had once at the start, the same stream leaves large pieces free and no request fails (the
// small blocks' own churn still leaves holes between them: the census's figure stays above 0).
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "wl/platform/mem_heap.h"

#define HEAP_BYTES (6u << 20)
#define SMALL_LIVE 640u // small blocks live at once (about 2.5 MB)
#define EVENTS 6000u
#define IO_BYTES (256u * 1024u + 64u)
#define BAND_BYTES 40960u
#define BANDS 30u

typedef struct {
    uint32_t io_failed, shot_failed, small_failed;
    size_t free_bytes, largest;
} ChurnResult;

static uint32_t rng(uint32_t *s) {
    *s = *s * 1664525u + 1013904223u;
    return *s >> 8;
}

static void churn(bool once, ChurnResult *r) {
    static _Alignas(32) uint8_t memory[HEAP_BYTES];
    WlHeap h;
    wl_heap_init(&h, memory, sizeof memory, "churn");
    memset(r, 0, sizeof *r);
    void *io_pool = NULL, *band_block = NULL, *small[SMALL_LIVE] = {0}, *band[BANDS] = {0};
    if (once) { // at the start, before anything else
        io_pool = wl_heap_alloc(&h, 2u * IO_BYTES, 32, "pool", 0, 0);
        band_block = wl_heap_alloc(&h, BANDS * BAND_BYTES, 32, "bands", 0, 0);
    }
    uint32_t seed = 31u, shot_until = 0;
    bool shot = false;
    for (uint32_t e = 0; e < EVENTS; e++) {
        // a guest read: its buffer, then the title's small blocks made meanwhile (one replacing another)
        void *io = once ? io_pool : wl_heap_alloc(&h, IO_BYTES, 32, "io", 0, 0);
        r->io_failed += io == NULL ? 1u : 0u;
        for (int k = 0; k < 3; k++) {
            uint32_t i = rng(&seed) % SMALL_LIVE;
            if (small[i] != NULL) {
                wl_heap_free(&h, small[i]);
            }
            uint32_t bytes = rng(&seed) % 8u == 0u ? 2048u + rng(&seed) % 10240u : 64u + rng(&seed) % 4032u;
            small[i] = wl_heap_alloc(&h, bytes, 32, "small", 0, 0);
            r->small_failed += small[i] == NULL ? 1u : 0u;
        }
        if (!once && io != NULL) {
            wl_heap_free(&h, io);
        }
        // a shot every 40 events, its bands held while the writer writes them
        if (!shot && e % 40u == 0u) {
            shot = true;
            shot_until = e + 8u;
            for (uint32_t b = 0; b < BANDS && !once; b++) {
                band[b] = wl_heap_alloc(&h, BAND_BYTES, 32, "band", 0, 0);
                if (band[b] == NULL) {
                    r->shot_failed++;
                    break;
                }
            }
        } else if (shot && e == shot_until) {
            shot = false;
            for (uint32_t b = 0; b < BANDS; b++) {
                if (band[b] != NULL) {
                    wl_heap_free(&h, band[b]);
                    band[b] = NULL;
                }
            }
        }
    }
    r->free_bytes = h.size - h.used;
    r->largest = wl_heap_largest_free(&h);
    (void)band_block;
}

TEST large_blocks_had_once_keep_the_heap_whole(void) {
    ChurnResult each, once;
    churn(false, &each);
    churn(true, &once);
    uint32_t frag_each = (uint32_t)((each.free_bytes - each.largest) * 100u / each.free_bytes);
    uint32_t frag_once = (uint32_t)((once.free_bytes - once.largest) * 100u / once.free_bytes);
    fprintf(stderr,
            "asked each time: %u%% fragmented (largest %u KB of %u KB free), %u I/O buffers and %u shots refused\n"
            "had once:        %u%% fragmented (largest %u KB of %u KB free), %u I/O buffers and %u shots refused\n",
            (unsigned)frag_each, (unsigned)(each.largest >> 10), (unsigned)(each.free_bytes >> 10),
            (unsigned)each.io_failed, (unsigned)each.shot_failed, (unsigned)frag_once, (unsigned)(once.largest >> 10),
            (unsigned)(once.free_bytes >> 10), (unsigned)once.io_failed, (unsigned)once.shot_failed);
    ASSERT_EQ_FMT(0u, once.small_failed, "%u");
    ASSERT_EQ_FMT(0u, once.io_failed + once.shot_failed, "%u");
    ASSERT(once.largest >= 4u * IO_BYTES);       // (the small blocks' own churn leaves its holes, never in a large one)
    ASSERT(each.io_failed > 0u);                 // the same stream, the buffers asked for each time: refusals
    ASSERT(frag_each > frag_once + 20u);
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_TEST(large_blocks_had_once_keep_the_heap_whole);
    GREATEST_MAIN_END();
}
