// SPDX-License-Identifier: MIT
// The texture images watched while the GPU may read them (the switch "notexguard" turns it off): a console
// self-check of the rule that memory the GP reads by address stays as it is until the GP is done with it (GPG
// E.3.2 p I-216: "the CPU typically animates data one frame ahead of the GP"; GX.pdf 13.6 p145). The texture
// cache's own bookkeeping (nv2a_texcache.h: images freed and made again in place only once the GPU's fence
// says it retired the frame that drew them) is what keeps it; this watches the bytes themselves.
//
// Each image a frame binds (wl_nv2a_texcache_get's answer, once a frame) is sampled when it is bound: a sum
// over a few of its 32-byte lines spread from its first to its last. At each frame's end the images whose GPU
// frame the fence (cfg.gpu_retired) has retired are sampled again, from memory (the lines flushed from the
// processor's cache first, so a store that bypassed the cache's flush, or a DMA, shows): a sum that differs is
// memory changed under the GPU by something other than the cache's own conversions ("changed"). The cache's own
// writes into an image (nv2a_texcache.c's flush_image: made, made again, put back) end its watch, and one into
// an image the GPU's fence has not retired is counted ("rewritten in use": half-made texels for the GPU).
// A wait for the GPU (cfg.gpu_wait) ends every watch. One line each 10 s when anything was watched
// ("nv2a: texture guard: ..."); the first cases of each finding named (address, bytes, the GPU frame).
// Free of libogc.
#ifndef XBOX_GPU_NV2A_TEXGUARD_H
#define XBOX_GPU_NV2A_TEXGUARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WL_NV2A_TEXGUARD_IMAGES 512u // images watched at once (more in a frame: not watched, counted)
#define WL_NV2A_TEXGUARD_LINES 8u    // 32-byte lines summed an image (and its last)

typedef struct {
    uint32_t watched;     // images bound and sampled
    uint32_t checked;     // of those, sampled again once the GPU retired their frame
    uint32_t changed;     // ...whose bytes had changed (not by the cache's own writes)
    uint32_t rewritten;   // images the cache wrote while their watch was on
    uint32_t in_use;      // ...of those, while the GPU's fence had not retired the frame that bound them
    uint32_t lost;        // images not watched: the table full
    uint32_t waits;       // waits for the GPU that ended every watch
} WlNv2aTexGuardStats;

// Reads the switch file "notexguard" in `title_dir` (and WL_XB_NOTEXGUARD on the host); on unless it is there.
void wl_nv2a_texguard_set_switches(const char *title_dir);
void wl_nv2a_texguard_set_on(bool on);
bool wl_nv2a_texguard_on(void);
// Every watch forgotten, the counts zeroed (a cache made: wl_nv2a_texcache_init).
void wl_nv2a_texguard_reset(void);
// `image` (`bytes`) bound in the GPU's frame `gpu_frame`
void wl_nv2a_texguard_bind(const void *image, size_t bytes, uint32_t gpu_frame);
// The cache wrote [image, image + bytes); `retired` tells whether the GPU retired a frame (NULL: no fence, none
// counted in use)
void wl_nv2a_texguard_written(const void *image, size_t bytes, bool (*retired)(uint32_t gpu_frame));
// `image` given back to the heap (its watch ends: the memory may hold anything next)
void wl_nv2a_texguard_freed(const void *image);
// The GPU waited for (cfg.gpu_wait): every watch ends
void wl_nv2a_texguard_waited(void);
// A frame's end: the images the GPU retired sampled again; the summary each 10 s (`now_us`)
void wl_nv2a_texguard_frame(bool (*retired)(uint32_t gpu_frame), uint64_t now_us);
void wl_nv2a_texguard_stats(WlNv2aTexGuardStats *out);

#endif
