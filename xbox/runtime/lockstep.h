// SPDX-License-Identifier: MIT
// The lockstep compare: a deterministic run (thread.h's deterministic mode) on the Wii and the same
// script's deterministic run on the host log the same digests of the guest's state, so that
// xbox/tools/lockstep_compare.py lines the two logs up and names the first frame, the first memory
// region and the first GPU frame where the console's game is no longer the host's, and then narrows
// it down run by run: the pages, the bytes, and the functions that wrote them.
//
// It runs when the title folder holds a file `lockstep` (the host: that file, or WL_XB_LOCKSTEP with
// the same text, which wins), read when the play harness starts; its text is the settings below
// (empty: the defaults). It costs nothing without it: one test in the harness's frame and one at the
// deterministic mode's safe point.
//
// A point: every `every` frames of the play harness (play.h: its frame counter, the same on both
// sides of a deterministic pair), and at every frame of the window [from, to]. At a point each page of
// guest RAM written since the last point (the write watch, mem.h; every page where the guest is not
// paged) is hashed (its little-endian 32-bit words, so the Wii's and the host's hashes agree), each
// 64 KB region's digest made from its pages', and the log gets (tag "lockstep"):
//     p=<point> f=<frame> vb=<vblank> t=<virtual ns> all=<digest> gpu=<flips>,<words>,<digest> n=<regions>
//     p=<point> r <region>=<digest> ...          the regions whose digest changed since the last point
//     p=<point> g <flip>:<words>:<digest> ...    the GPU: at each flip since the last point, the words
//                                                the pusher had taken and a running digest of them all
//     p=<point> pg <page>=<digest> ...           in the window: the pages that changed (of `pages`)
//     map <va>:<phys>:<pages> ...                user space's mapping (virtual to physical runs), when
//                                                it changed since the last point
// (region and page numbers hex: region R is physical [R << 16, (R + 1) << 16), page P [P << 12, ...)).
// The digest of the words the pusher takes covers what the GPU is told: every method, the vertex
// program's constants, the inline vertices; the arrays and textures it reads are guest RAM.
//
// Settings (whitespace between them; numbers decimal, addresses hex):
//     every=<n>               a point every n frames (30)
//     from=<f> to=<f>         the window: a point at each of its frames, with page lines
//     pages=<a>-<b>[,...]     physical ranges [a, b) for the window's page lines and the dumps (all: none given)
//     dump=<f>[,<f>...]       at those frames, the bytes of `pages` (4 MB at most) into
//                             lockstep_f<f>.bin in the harness's output folder, said in a line
//                             "dump f=<f> <file> <a>-<b>,..."; dump=all: at each frame of the window
//     watch=<va>:<bytes>      in the window, the guest bytes at va (a user address, or the window's
//                             0x8xxxxxxx; 64 bytes at most) looked at in every safe point of the
//                             deterministic mode (each backward jump, kernel call and device access):
//                             each change logged with the virtual clock, the thread and the return
//                             addresses up the host's stack (the recompiled function that ran it):
//                             "w <n> f=<frame> t=<ns> th=<thread> <bytes hex> from <addresses>", and
//                             "base <address>" once, this function's own address, to symbolize them
//     max=<n>                 the watch's changes logged at most (4000), then counted
//     nogpu                   no GPU digest
//     nanexact                the default NaN's sign counts in the pages' digests. By default a word 0x7FC00000
//                             (a float's default NaN with PowerPC's sign) hashes as 0xFFC00000 (x86's), and a
//                             double's high word 0x7FF80000 as 0xFFF80000 (wl_xb_lockstep_nan_fold): an invalid
//                             operation the recompiled code does not give x86's NaN (0 * inf, inf - inf: only the
//                             divisions do, xboxrecomp patch 0044) leaves the Wii's NaN in memory, and console
//                             runs parted from the host over such words only (Halo's 0 * (k / 0) on a stack at
//                             frame 300; nothing else differed to the run's end). What the NaN then does (a
//                             branch on its sign bit) still shows. The header line says nan=fold or nan=exact
//     verify                  the pages the write watch says were not written hashed too (those with a frame):
//                             a change it missed is logged ("verify: page ...") and counted (missed= in the line)
//     ref=<file>             the host's points (lockstep_compare.py --ref of the host's log; relative to the title
//                             folder) compared as the run goes: at the first point that differs from the host's at
//                             the same frame, "ref: FIRST DIFFERENCE ..." and the regions that differ are logged,
//                             the first four dumped (<run>_lockstep_f<frame>.bin) and the next run's window written to
//                             <title folder>/lockstep.next: "every=.. from=<the last frame that agreed + 1>
//                             to=<frame> pages=<those regions> dump=all"
//     next                    the settings of <title folder>/lockstep.next (an earlier run's ref= wrote them), so
//                             an SD card's second app narrows down where its first found the console's game left the
//                             host's, in the same trip; with no lockstep.next (the first agreed), this run's own
//                             words (a check of its own ref=)
// Outside the deterministic mode it runs and says the digests do not compare.
#pragma once

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WL_XB_LOCKSTEP_RANGES 8u
#define WL_XB_LOCKSTEP_DUMPS 8u
#define WL_XB_LOCKSTEP_WATCH_MAX 64u
#define WL_XB_LOCKSTEP_DUMP_MAX (4u << 20)
#define WL_XB_LOCKSTEP_REGION_SHIFT 16u // 64 KB regions

typedef struct WlXbLockstepConfig {
    uint32_t every;                           // a point every n frames
    uint32_t from, to;                        // the window (to < from: none)
    uint32_t range_n;
    uint32_t range_lo[WL_XB_LOCKSTEP_RANGES]; // physical [lo, hi)
    uint32_t range_hi[WL_XB_LOCKSTEP_RANGES];
    uint32_t dump_n;
    uint32_t dump_frame[WL_XB_LOCKSTEP_DUMPS];
    bool dump_window;                         // dump=all: each frame of the window
    uint32_t watch_va, watch_bytes;           // 0 bytes: none
    uint32_t watch_max;
    bool no_gpu;
    bool verify;                              // verify: the pages the watch skips hashed too (resident ones)
    bool nan_exact;                           // nanexact: the default NaN's sign counts in the digests
    bool use_next;                           // next: the settings of <title folder>/lockstep.next
    char ref[96];                             // ref=<file>: the host's points to compare with as it goes ("": none)
} WlXbLockstepConfig;

// The defaults (every 30 frames, no window).
void wl_xb_lockstep_config_default(WlXbLockstepConfig *cfg);
// The settings' text over `cfg` (the defaults first): WL_ERR_ARG for a word it does not know or a value
// out of range (said in `why`, may be NULL).
WlResult wl_xb_lockstep_parse(const char *text, WlXbLockstepConfig *cfg, char *why, size_t why_cap);

// The harness's start (play.c): the file `lockstep` in `title_dir` (the host: WL_XB_LOCKSTEP first)
// read and the compare begun; the dumps go into `out_dir`. Nothing without either. Lock held.
void wl_xb_lockstep_start(const char *title_dir, const char *out_dir);
// The same with settings already made (tests).
WlResult wl_xb_lockstep_begin(const WlXbLockstepConfig *cfg, const char *title_dir, const char *out_dir);
bool wl_xb_lockstep_active(void);
// The compare ended (a watch disarmed, the GPU's hook taken off, the digests freed): a test's next
// begin starts afresh. Lock held.
void wl_xb_lockstep_stop(void);

// The harness's frame `frame` (play.c, each frame, lock held): a point when one is due.
void wl_xb_lockstep_frame(uint32_t frame);

// The watch, at the deterministic mode's safe point (thread.c): nonzero while one is armed.
extern volatile uint32_t g_wl_xb_lockstep_watching;
void wl_xb_lockstep_safe_point(void);
#define WL_XB_LOCKSTEP_SAFE_POINT()                                                                     \
    do {                                                                                                \
        if (__builtin_expect(g_wl_xb_lockstep_watching != 0, 0)) {                                      \
            wl_xb_lockstep_safe_point();                                                                \
        }                                                                                               \
    } while (0)

// A page's digest: its 1024 little-endian words, four lanes (the same on any host). The default NaN's two
// signs hash alike (wl_xb_lockstep_nan_fold) unless the run's settings say nanexact.
uint32_t wl_xb_lockstep_page_hash(const uint8_t *page);
// A word as the digests take it: 0x7FC00000 (a float's default NaN, PowerPC's sign) as 0xFFC00000 (x86's),
// and 0x7FF80000 (a double's default NaN's high word) as 0xFFF80000; every other word as it is.
static inline uint32_t wl_xb_lockstep_nan_fold(uint32_t w) {
    return w | ((uint32_t)((w == 0x7FC00000u) | (w == 0x7FF80000u)) << 31);
}
// The GPU's running digest of the pusher's words: `bytes` (a multiple of 4) at `words` taken in, the
// device's flips so far `flips` (xbox/gpu's pusher calls it through wl_nv2a_words_hook).
void wl_xb_lockstep_gpu_words(void *user, const uint8_t *words, uint32_t bytes, uint32_t flips);

#ifdef __cplusplus
}
#endif
