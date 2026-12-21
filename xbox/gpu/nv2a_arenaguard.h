// SPDX-License-Identifier: MIT
// The converted-texture arena watched whole (nv2a_arenaguard.c; the switch "noarenaguard" turns it off): a console
// self-check that an image GX samples holds, byte for byte, what the texture cache wrote into it, from its making
// to its free. The texture guard (nv2a_texguard.h) samples 9 lines of an image around one frame's draws; this one
// sums every byte, and over the image's whole life: the bytes the GPU reads by address stay as the processor wrote
// and flushed them until the GPU is done with them (GPG E.3.2 p I-216; GX.pdf 13.6 p145), and an image whose memory
// changed behind the cache is sampled wrong by every draw until it is made again (GX.pdf 8.7 p83: GX's texture
// cache reloads a line only after an invalidate, so the console may show the change late, or for a frame).
//
// - made (wl_nv2a_arenaguard_made: every write of the cache into an image, through nv2a_texcache.c's flush_image:
//   made, made again in place, put back): its bytes summed whole as written (the processor's view, flushed for
//   GX right after), and the image checked against every other live image and spare block of the arena: two that
//   share a byte are a heap fault ("overlap").
// - bound (wl_nv2a_arenaguard_bound, once a frame an image is given a stage): the GPU frame noted.
// - checked: at each frame's end (wl_nv2a_arenaguard_frame) a scrub goes on through the images, round the table,
//   summing up to WL_NV2A_ARENAGUARD_FRAME_BYTES of them (at least one image) from memory (each line flushed from
//   the processor's cache first, so that a store that never reached memory, a DMA or a GX copy into the image
//   shows); an image bound in a frame the GPU's fence has not retired waits for a later lap. A sum that differs
//   from the made one is memory changed behind the cache ("changed"; "while bound" when a draw sampled it since its
//   last check). The cache is told (the `damaged` callback): it makes the image again at its next use, unless
//   "arenahealold" (WL_XB_ARENAHEALOLD), so a damaged image lasts until the scrub reaches it, not until it is evicted.
// - freed (wl_nv2a_arenaguard_freed, every image the cache gives back): an image bound since its last check is
//   checked then (up to WL_NV2A_ARENAGUARD_FRAME_BYTES of them a frame: a burst of evictions), and one whose last
//   bind the fence has not retired is counted ("freed in use": its memory may be another image's while GX still
//   samples it).
// Each finding is told to the flight recorder (wl_fault_note, WL_FAULT_COHERENCY kinds 6, 7, 8) and its first
// cases are logged in full; one summary line each 10 s ("nv2a: arena guard: ..."). Free of libogc.
#ifndef XBOX_GPU_NV2A_ARENAGUARD_H
#define XBOX_GPU_NV2A_ARENAGUARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WL_NV2A_ARENAGUARD_IMAGES 1024u              // live images tracked (the cache's entries and its pending)
#define WL_NV2A_ARENAGUARD_SPARES 16u                // spare blocks tracked (render targets, the park, scratch)
#define WL_NV2A_ARENAGUARD_FRAME_BYTES (256u * 1024u) // bytes the scrub sums a frame (the image it is in finished)

// the flight recorder's kinds (wl_fault_note's WL_FAULT_COHERENCY, fault_note.h)
enum {
    WL_NV2A_ARENAGUARD_FAULT_CHANGED = 6, // an image's bytes changed behind the cache
    WL_NV2A_ARENAGUARD_FAULT_IN_USE = 7,  // an image given back before the GPU retired its last bind
    WL_NV2A_ARENAGUARD_FAULT_OVERLAP = 8  // an image or spare block over another live one's bytes
};

typedef struct {
    uint32_t made;          // writes of the cache into an image, summed whole
    uint32_t made_kb;
    uint32_t checked;       // images summed again from memory (the scrub's and at a free)
    uint32_t checked_kb;
    uint32_t bound_checked; // ...of those, bound since their last check
    uint32_t changed;       // ...whose sum differed from the made one: memory changed behind the cache
    uint32_t changed_bound; // ...of those, bound since their last check (GX may have sampled the change)
    uint32_t healed;        // changed images the cache was told to make again (arenahealold: none)
    uint32_t freed;         // images given back
    uint32_t freed_in_use;  // ...before the GPU's fence retired their last bind
    uint32_t freed_unchecked; // ...bound since their last check, not checked: the frame's budget spent
    uint32_t overlaps;      // images made, or spare blocks had, over a live image's or spare block's bytes
    uint32_t untracked;     // images not tracked: the table full
    uint32_t laps;          // the scrub's rounds of the table
    uint32_t waits;         // scrub steps that waited for an image's frame to retire
} WlNv2aArenaGuardStats;

// Reads the switch files "noarenaguard" and "arenahealold" in `title_dir` (and WL_XB_NOARENAGUARD,
// WL_XB_ARENAHEALOLD on the host); on, and healing, unless they are there.
void wl_nv2a_arenaguard_set_switches(const char *title_dir);
void wl_nv2a_arenaguard_set_on(bool on);
// "arenahealold" (WL_XB_ARENAHEALOLD): an image found changed is counted and logged, not made again
void wl_nv2a_arenaguard_set_heal_old(bool old);
bool wl_nv2a_arenaguard_on(void);
// The scrub's bytes a frame (0: WL_NV2A_ARENAGUARD_FRAME_BYTES); tests use it
void wl_nv2a_arenaguard_set_frame_bytes(uint32_t bytes);
// Every image forgotten, the counts zeroed (a cache made: wl_nv2a_texcache_init)
void wl_nv2a_arenaguard_reset(void);
// The cache wrote [image, image + bytes) (made, made again, put back): summed as written
void wl_nv2a_arenaguard_made(const void *image, size_t bytes);
// `image` given a stage in the GPU's frame `gpu_frame`
void wl_nv2a_arenaguard_bound(const void *image, uint32_t gpu_frame);
// `image` (or a spare block) given back; `retired` tells whether the GPU retired a frame (NULL: no fence, none
// counted in use)
void wl_nv2a_arenaguard_freed(const void *image, bool (*retired)(uint32_t gpu_frame));
// A block of the arena given to something other than an image (a render target, the park, a conversion's
// scratch): checked for overlap with the images, and they with it until it is given back (wl_nv2a_arenaguard_freed)
void wl_nv2a_arenaguard_spare(const void *block, size_t bytes);
// A frame's end: the scrub's step (`retired` NULL: every frame retired), `damaged` told of each image found
// changed (NULL: none told); the summary each 10 s (`now_us`)
void wl_nv2a_arenaguard_frame(bool (*retired)(uint32_t gpu_frame), void (*damaged)(void *user, const void *image),
                              void *user, uint64_t now_us);
void wl_nv2a_arenaguard_stats(WlNv2aArenaGuardStats *out);

#endif
