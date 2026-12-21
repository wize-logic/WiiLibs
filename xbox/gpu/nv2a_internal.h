// SPDX-License-Identifier: MIT
// What the NV2A model's files share (nv2a.c, nv2a_kelvin.c, nv2a_capture.c). Not for applications.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "xbox/gpu/nv2a.h"
#include "xbox/gpu/nv2a_capture.h"
#include "xbox/gpu/nv2a_kelvin.h"

#define WL_NV2A_TAG "nv2a"

enum {
    // the misc registers kept (read back as written): an open-addressed table
    WL_NV2A_REGISTER_SLOTS = 1024,
    WL_NV2A_SUBCHANNELS = 8,
    // a begin/end's batch, kept until it is handed over (in parts when longer)
    WL_NV2A_BATCH_INDICES = 8192,
    WL_NV2A_BATCH_INLINE_BYTES = 65536,
    WL_NV2A_BATCH_IMMEDIATE = 512,
    // push buffer words a kick may read before it is taken for a loop
    WL_NV2A_KICK_WORD_LIMIT = 4u * 1024u * 1024u,
    // instance memory's pages
    WL_NV2A_RAMIN_PAGE = 65536
};

enum { WL_NV2A_SUSPEND_TRAP = 1u, WL_NV2A_SUSPEND_NOTIFY = 2u, WL_NV2A_SUSPEND_ACQUIRE = 4u };

typedef struct WlNv2aChannel {
    uint32_t put, get, ref;
    uint32_t subroutine_return;
    uint8_t subroutine_active;
    // the method header in progress: its method, subchannel, words left, non-increasing
    uint32_t method, count;
    uint8_t subchannel, non_increasing;
    // stopped (WL_NV2A_SUSPEND_* bits): after a trapped method or a NOTIFY that wakes the title, until
    // its ISR acknowledges the interrupt (and PGRAPH's FIFO access is on); at a semaphore acquire not
    // met, tried again at the next doorbell and vertical blank
    uint8_t suspended;
    uint32_t subchannel_class[WL_NV2A_SUBCHANNELS];
    uint32_t subchannel_instance[WL_NV2A_SUBCHANNELS];
    // the puller's semaphore (its DMA object's base and limit, the offset)
    uint32_t semaphore_base, semaphore_limit, semaphore_offset;
} WlNv2aChannel;

// whether a run of `count` words to this method may go to the 3D object at once: the 3D class's own
// methods (not the puller's, an object handle the puller looks up, or the trap's NO_OPERATION), a run
// that stays among them
static inline bool wl_nv2a_bulk_method(uint32_t class_id, uint32_t method, bool non_increasing, uint32_t count) {
    return class_id == WL_NV2A_CLASS_KELVIN && method >= 0x100u && method != WL_NV2A_K_NO_OPERATION &&
           !(method >= WL_NV2A_PULLER_HANDLE_FIRST && method <= WL_NV2A_PULLER_HANDLE_LAST) &&
           (non_increasing || method + 4u * count <= WL_NV2A_PULLER_HANDLE_FIRST || method > WL_NV2A_PULLER_HANDLE_LAST);
}

typedef struct WlNv2aCapture WlNv2aCapture;

struct WlNv2a {
    WlNv2aConfig cfg;
    WlNv2aBackend backend;
    bool has_backend;
    uint32_t ram_bytes, ram_mask;
    WlNv2aStats stats;

    // registers with behaviour
    uint32_t pmc_intr_en, pmc_soft;
    uint32_t pfifo_intr, pfifo_intr_en, pfifo_ramht, pfifo_cache1_push1, pfifo_dma_instance;
    uint32_t pgraph_intr, pgraph_intr_en, pgraph_nsource, pgraph_trapped_addr, pgraph_trapped_data,
        pgraph_trapped_class, pgraph_fifo;
    uint32_t pcrtc_intr, pcrtc_intr_en, pcrtc_start;
    uint32_t ptimer_intr, ptimer_intr_en, ptimer_numerator, ptimer_denominator, ptimer_alarm;
    uint64_t time_ns;
    uint32_t pfb_wbc;
    uint8_t crtc_index, crtc[256];
    uint32_t raster_reads, status_reads;
    // every other register written, read back as written
    uint32_t reg_keys[WL_NV2A_REGISTER_SLOTS];
    uint32_t reg_values[WL_NV2A_REGISTER_SLOTS];
    uint32_t reg_used;

    // instance memory (PRAMIN), the device's own: pages made at their first write
    uint8_t *ramin[WL_NV2A_PRAMIN_SIZE / WL_NV2A_RAMIN_PAGE];

    WlNv2aChannel channels[WL_NV2A_CHANNELS];
    // the channel whose push buffer is running (for the puller's methods); -1 none
    int current_channel;
    // a kick is running (a resumed one does not start another inside it)
    bool executing;
    // the puller met an acquire whose value is not there (the pusher stops before it); acquires
    // tried again (not counted again)
    bool acquire_stall, acquire_retry;

    WlNv2aKelvin kelvin;
    // the begin/end batch (nv2a_kelvin.c)
    uint32_t *batch_indices;
    uint32_t batch_index_count;
    uint8_t *batch_inline;
    uint32_t batch_inline_bytes;
    float (*batch_immediate)[WL_NV2A_ATTRIBS][4];
    uint32_t batch_immediate_count;
    uint8_t batch_source;   // WL_NV2A_SOURCE_* of the batch (the first kind of vertex it got)
    uint8_t batch_mixed;    // vertices of another kind came too (logged, dropped)
    uint8_t batch_parts;    // parts already handed over
    uint32_t batch_loop_first[1]; // a line loop's first vertex (its slot), when it was handed in parts
    // the least and greatest of batch_indices[0 .. batch_bounds_at) (0: none known), found as they came
    uint32_t batch_bounds_at, batch_least, batch_last;
    // (the draw batch_draw hands over, kept between draws (wl_nv2a_set_push_cuts4): its attributes' entries
    // zero but those in batch_draw_attribs, which the next draw writes again or zeroes)
    WlNv2aDraw batch_draw;
    uint32_t batch_draw_attribs;
    // the Kelvin methods logged once as not interpreted (bit by method / 4)
    uint8_t unhandled_logged[WL_NV2A_K_METHODS / 32];
    uint8_t classes_logged[256];

    WlNv2aCapture *capture;
    // a PCRTC_START write just ran (the capture notes it after the write)
    bool capture_flip;
};

// guest memory for the model's own writes (semaphores, notifiers, reports): not captured
void *wl_nv2a_phys_write(WlNv2a *dev, uint32_t phys, uint32_t bytes);
// instance memory: a word (0 where nothing was written), a page (made if it was not)
uint32_t wl_nv2a_ramin_read32(const WlNv2a *dev, uint32_t offset);
uint8_t *wl_nv2a_ramin_page(WlNv2a *dev, uint32_t offset);
// a DMA object at an instance address, from instance memory
void wl_nv2a_dma_load(WlNv2a *dev, uint32_t instance, WlNv2aDma *out);
// the time PTIMER shows now
uint64_t wl_nv2a_time(WlNv2a *dev);

// the state tracker (nv2a_kelvin.c)
void wl_nv2a_kelvin_init(WlNv2a *dev);
// `count` words of one method header's run (increasing: method, method + 4, ...; else every word to
// `method`), little-endian at `words`: what as many wl_nv2a_kelvin_method calls make of them
// (the words taken: fewer than `count` when a method stopped the channel, the rest left for later)
uint32_t wl_nv2a_kelvin_methods(WlNv2a *dev, uint32_t method, bool increasing, const uint8_t *words, uint32_t count);
void wl_nv2a_kelvin_method(WlNv2a *dev, uint32_t method, uint32_t param);
// method headers and their runs to the 3D object, from `words` (at most `avail` of them, little-endian)
// on, in one loop: what the pusher and the puller make of them a word at a time. It stops before a
// word that is not a method header or a header wl_nv2a_bulk_method refuses, and after a method that
// stops the channel; a run cut short (by `avail` or a stop) is left in the channel's header state, as
// the pusher leaves it. The words taken (0: the first is not such a header); `ch` is the channel
// running, with no header in progress
uint32_t wl_nv2a_kelvin_push(WlNv2a *dev, WlNv2aChannel *ch, const uint8_t *words, uint32_t avail);
// a trap the title's ISR must see (NO_OPERATION with a parameter; `method` with its subchannel in
// bits 18:16, as TRAPPED_ADDR has it): true when the pusher stops
bool wl_nv2a_trap(WlNv2a *dev, uint32_t method, uint32_t param);
// the channel running stops after this method (WL_NV2A_SUSPEND_* `why`); nothing outside a kick
void wl_nv2a_suspend_current(WlNv2a *dev, unsigned why);
// the PGRAPH interrupt bits raised by a method
void wl_nv2a_raise_pgraph(WlNv2a *dev, uint32_t bits);

// the capture (nv2a_capture.c)
void wl_nv2a_capture_note_mmio(WlNv2a *dev, uint32_t offset, uint32_t value, unsigned size);
void wl_nv2a_capture_note_vblank(WlNv2a *dev);
void wl_nv2a_capture_note_memory(WlNv2a *dev, uint32_t phys, const void *data, uint32_t bytes);
void wl_nv2a_capture_note_flip(WlNv2a *dev);
