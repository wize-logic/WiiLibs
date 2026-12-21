// SPDX-License-Identifier: MIT
// The memory GX reads by address other than texture images, watched while the GPU may read it (the switch
// "nobufguard" turns it off; the texture images are nv2a_texguard.h's): the vertex arrays GX reads by index
// (nv2a_vcache.h) and the made ring's slots (nv2a_gx.c's made vertices). A console self-check of two rules:
// memory GX reads by address is written back from the processor's cache before the commands that read it (RVL SDK
// GXSetArray, GPG E.3.2 p I-216: "flush the CPU data cache"), and it stays as it is until the GP is done with it
// (GX.pdf 13.6 p145, 13.7.2 p148; GPG E.3.2: "the CPU typically animates data one frame ahead of the GP").
//
// Each range handed to GX (wl_nv2a_bufguard_submit: an array at its first draw in a frame, a ring draw's slots once
// its primitive is sent) is sampled: up to WL_NV2A_BUFGUARD_LINES of its 32-byte lines spread from its first to its
// last, each summed as the processor sees it, and each read again through the uncached mirror
// (wl_gpu_buffer_unflushed): a line that differs there is one GX reads old ("not in memory"). The watch ends when
// the GPU is past it: its frame retired at a frame's end (wl_nv2a_bufguard_frame), a wait for the GPU that passed
// (wl_nv2a_bufguard_idle), or the owner's own next write into the memory (wl_nv2a_bufguard_reuse: a vertex array
// converted again or memory given to another, a ring chunk entered again once its fence was met). Then the lines are
// read again from memory (each flushed from the processor's cache first): a sum that differs is memory written
// while the GPU could still read it by something other than its owner ("changed": a stray store, a DMA, a guest
// store through a stale mapping), and an owner's write into a watch whose frame the GPU's fence has not retired is
// counted ("rewritten in use": the owner's fence logic broken). Each finding is told to the flight recorder
// (wl_fault_note, WL_FAULT_COHERENCY kinds 3, 4, 5) and its first cases logged in full; one summary line each 10 s
// while anything is watched ("nv2a: buffer guard: ..."). Free of libogc.
#ifndef XBOX_GPU_NV2A_BUFGUARD_H
#define XBOX_GPU_NV2A_BUFGUARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WL_NV2A_BUFGUARD_WATCHES 768u // ranges watched at once (more: not watched, counted)
#define WL_NV2A_BUFGUARD_LINES 4u     // 32-byte lines sampled a range (its first, its last and two between)

typedef enum {
    WL_NV2A_BUFGUARD_ARRAY = 0, // a vertex array of nv2a_vcache.h
    WL_NV2A_BUFGUARD_RING,      // a draw's slots of the made ring (nv2a_gx.c)
    WL_NV2A_BUFGUARD_KINDS
} WlNv2aBufGuardKind;

// the flight recorder's kinds (wl_fault_note's WL_FAULT_COHERENCY, fault_note.h)
enum {
    WL_NV2A_BUFGUARD_FAULT_CHANGED = 3,   // changed while the GPU could read it, not by its owner
    WL_NV2A_BUFGUARD_FAULT_UNFLUSHED = 4, // not in memory when handed to GX
    WL_NV2A_BUFGUARD_FAULT_IN_USE = 5     // rewritten by its owner before the GPU retired its frame
};

typedef struct {
    uint32_t watched[WL_NV2A_BUFGUARD_KINDS];   // ranges handed to GX and sampled
    uint32_t unflushed[WL_NV2A_BUFGUARD_KINDS]; // ...a sampled line not in memory then
    uint32_t checked[WL_NV2A_BUFGUARD_KINDS];   // ...sampled again once the GPU was past them
    uint32_t changed[WL_NV2A_BUFGUARD_KINDS];   // ...whose lines had changed (not by their owner)
    uint32_t reused[WL_NV2A_BUFGUARD_KINDS];    // watches ended by their owner's next write
    uint32_t in_use[WL_NV2A_BUFGUARD_KINDS];    // ...of those, while the GPU's fence had not retired their frame
    uint32_t lost;                              // ranges not watched: the table full
    uint32_t idles;                             // waits for the GPU that ended every watch
} WlNv2aBufGuardStats;

// Reads the switch file "nobufguard" in `title_dir` (and WL_XB_NOBUFGUARD on the host); on unless it is there.
void wl_nv2a_bufguard_set_switches(const char *title_dir);
void wl_nv2a_bufguard_set_on(bool on);
bool wl_nv2a_bufguard_on(void);
// Every watch forgotten, the counts zeroed.
void wl_nv2a_bufguard_reset(void);
// [memory, memory + bytes) handed to GX by a draw of the GPU's frame `gpu_frame` (wl_gx_frame_index); `draw`: the
// NV2A draw's serial (the flight recorder's, 0: not known)
void wl_nv2a_bufguard_submit(WlNv2aBufGuardKind kind, const void *memory, size_t bytes, uint32_t gpu_frame,
                             uint32_t draw);
// The owner is to write [memory, memory + bytes): each watch over it checked now and ended; `retired` tells whether
// the GPU retired a frame (NULL: the owner's own fence says the GPU is past it, none counted in use)
void wl_nv2a_bufguard_reuse(const void *memory, size_t bytes, bool (*retired)(uint32_t gpu_frame));
// The owner gives `memory` back (a vertex array freed: the memory may hold anything next): the watch over it checked
// now and ended, counted in use as wl_nv2a_bufguard_reuse's
void wl_nv2a_bufguard_freed(const void *memory, bool (*retired)(uint32_t gpu_frame));
// The GPU waited for and found done with everything sent: every watch checked and ended
void wl_nv2a_bufguard_idle(void);
// A frame's end: the watches whose frame the GPU retired checked and ended (`retired` NULL: all of them); the
// summary each 10 s (`now_us`)
void wl_nv2a_bufguard_frame(bool (*retired)(uint32_t gpu_frame), uint64_t now_us);
void wl_nv2a_bufguard_stats(WlNv2aBufGuardStats *out);

#endif
