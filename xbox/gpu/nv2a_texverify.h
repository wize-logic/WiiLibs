// SPDX-License-Identifier: MIT
// The textures GX is given, proven in the log (nv2a_texverify.c): what the console samples checked
// against what the guest's bytes make, so that a texture fault is found from the log's counts and
// not by eye. Five checks, on the GPU's thread:
// - re-conversion: a texture the cache gave a stage converted again from the guest's bytes into a
//   buffer of its own (filled with WL_NV2A_TEXVERIFY_FILL first, so that a byte no conversion
//   writes shows) and compared byte for byte with the image GX samples. A mismatch is logged with
//   the texture's format, size, levels, address, the part and level of the first differing byte,
//   the draw and frame, and whether the guest's bytes changed since the cache last looked at them
//   (its hash, its write watch): a change is a stale hit (the cache answered with an image the
//   guest has since rewritten), none a corrupt image (written by something else, or a conversion
//   that is not repeatable).
// - TLUTs: a colour-indexed texture's TLUT, at its first bind in a frame, against the guest's
//   palette converted now (wl_xbox_palette_to_tlut), its entries (a multiple of 16, at most 256:
//   the SDK's GX.pdf 8.3.2 p63, 8.5 p73), format and 32-byte offset; at a draw, two colour-indexed
//   stages whose slots share texture memory (gx_shadow.h's wl_gx_shadow_tlut_sharing) or one slot
//   given two palettes.
// - mip chains: each image the cache makes, its levels' sizes and offsets against GX's (each level
//   tile padded, the levels contiguous finest first, the parts 32-byte aligned: GPG D.2-D.3,
//   p I-210..211, from a tile table of its own), powers of two and at most 1024 for a chain, at
//   most 11 levels and no more than its size has (GX.pdf 8.3.4-8.3.5), each GX level the guest
//   level of its size.
// - TMEM order: an image written for GX (the backend's flush of it) and sampled by a draw with no
//   invalidate of GX's texture cache between (wl_gx_stats' tex_invalidates: every path's) is a
//   stale-TMEM fault (GX.pdf 8.7 p83: its lines are tagged by address, an image rewritten in place
//   is read half old until they are invalidated).
// - a summary each 10 s (wl_nv2a_texverify_frame): binds by GX format, the cache's conversions and
//   hits, the invalidates, the checks' counts and faults, and the checks' own time.
// The cost by default: the layout checks at each conversion (a few dozen operations), the TLUT
// check at a colour-indexed texture's first bind in a frame (its palette read and converted), the
// TMEM check at a draw only while an image written since the last invalidate is pending (else
// nothing), and one re-conversion each WL_NV2A_TEXVERIFY_EVERY frames of a texture whose image and
// scratch fit WL_NV2A_TEXVERIFY_SAMPLE_BYTES (a malloc, one conversion and a compare; the summary
// gives the time measured). The switch "texverify" (WL_XB_TEXVERIFY) arms it: every texture
// re-converted at its first bind in each frame, up to WL_NV2A_TEXVERIFY_ARMED_FRAME bytes a frame;
// "notexverify" (WL_XB_NOTEXVERIFY) turns it all off.
#ifndef WL_XBOX_NV2A_TEXVERIFY_H
#define WL_XBOX_NV2A_TEXVERIFY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xbox/gpu/nv2a.h"
#include "xbox/gpu/nv2a_texcache.h"
#include "xbox/gpu/nv2a_texture.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    // frames between two sampled re-conversions, and a sampled one's image and scratch at most (by
    // default); armed, a texture's at most and the image bytes re-converted a frame at most
    WL_NV2A_TEXVERIFY_EVERY = 8,
    WL_NV2A_TEXVERIFY_SAMPLE_BYTES = 128 * 1024,
    WL_NV2A_TEXVERIFY_ARMED_BYTES = 2 * 1024 * 1024,
    WL_NV2A_TEXVERIFY_ARMED_FRAME = 1024 * 1024,
    // images written and not yet invalidated, kept (twice this)
    WL_NV2A_TEXVERIFY_PENDING = 32,
    // faults of a kind logged in full (then each 64th)
    WL_NV2A_TEXVERIFY_LOGGED = 8,
    WL_NV2A_TEXVERIFY_FILL = 0xA5,
    WL_NV2A_TEXVERIFY_SUMMARY_US = 10 * 1000 * 1000
};

typedef enum {
    WL_NV2A_TEXVERIFY_OFF = 0,
    WL_NV2A_TEXVERIFY_SAMPLED, // the default
    WL_NV2A_TEXVERIFY_ARMED
} WlNv2aTexVerifyMode;

// A layout's faults (wl_nv2a_texverify_layout_faults), as bits: ALIGN the image not 32-byte
// aligned or its bytes not a multiple of 32; SIZE a side 0 or above 1024; POW2 a mip chain with a
// side not a power of two; LEVELS more than 11 levels, or more than its size has; GUEST a GX level
// not the guest level of its size (or past the guest's); BYTES the levels' bytes not GX's (tile
// padded), or the alpha's not its I4 chain's; OFFSETS the alpha or TLUT not 32-byte aligned after
// the image, or past its end; TLUT a TLUT's entries not 16..256 in 16s, or not a TLUT format;
// FORMAT a separate alpha beside a format other than CMPR.
enum {
    WL_NV2A_TEXVERIFY_L_ALIGN = 1u << 0,
    WL_NV2A_TEXVERIFY_L_SIZE = 1u << 1,
    WL_NV2A_TEXVERIFY_L_POW2 = 1u << 2,
    WL_NV2A_TEXVERIFY_L_LEVELS = 1u << 3,
    WL_NV2A_TEXVERIFY_L_GUEST = 1u << 4,
    WL_NV2A_TEXVERIFY_L_BYTES = 1u << 5,
    WL_NV2A_TEXVERIFY_L_OFFSETS = 1u << 6,
    WL_NV2A_TEXVERIFY_L_TLUT = 1u << 7,
    WL_NV2A_TEXVERIFY_L_FORMAT = 1u << 8
};

typedef struct WlNv2aTexVerifyStats {
    // the cache's images bound to a stage, by GX format; binds of other images (stand-ins, targets)
    uint32_t binds_by_format[WL_GXC_FORMAT_COUNT];
    uint32_t standins;
    // re-conversions done and their image bytes; due but not done (no buffer, unreadable)
    uint32_t samples, sample_kb, skipped;
    // re-conversions that differed; of those the guest's bytes changed (stale hits), and the ones
    // whether it changed is not known (not hashed, no watch)
    uint32_t mismatches, stale_hits, unknown_change;
    // images checked at their conversion, and found breaking a rule
    uint32_t layouts, layout_faults;
    // TLUTs checked against the guest's palette, differing, breaking a rule (entries, format,
    // offset), of fewer than 256 entries (GX loads 256: past the image); draws whose colour-indexed
    // stages' slots share memory or one slot
    uint32_t tlut_checks, tlut_mismatches, tlut_faults, tlut_short, tlut_clashes;
    // images written for GX, written but forgotten (the list full), draws sampling an image written
    // since the last invalidate
    uint32_t written, pending_lost, tmem_stale;
    uint32_t draws, frames;
    uint64_t sample_us; // the re-conversions' time (the processor's clock)
} WlNv2aTexVerifyStats;

// The switches (title folder files, and WL_XB_TEXVERIFY/WL_XB_NOTEXVERIFY on the host):
// "notexverify" off, "texverify" armed, else sampled. Every count is set to 0.
void wl_nv2a_texverify_set_switches(const char *title_dir);
// The host's variables alone (wl_nv2a_gx_create's: the replay reads no title folder):
// WL_XB_NOTEXVERIFY off, WL_XB_TEXVERIFY armed; without them the mode is left as it is.
void wl_nv2a_texverify_env(void);
// The mode set directly (tests), every count and record set to 0.
void wl_nv2a_texverify_set_mode(WlNv2aTexVerifyMode mode);
WlNv2aTexVerifyMode wl_nv2a_texverify_mode(void);

// What of GX's rules the layout of `t` breaks (0: none), its image at `image` (NULL: not checked).
uint32_t wl_nv2a_texverify_layout_faults(const WlNv2aTexture *t, const WlNv2aGxLayout *layout,
                                         const void *image);
// The cache made (or made again) the entry's image from `t`: its layout checked (counted, logged).
void wl_nv2a_texverify_made(const WlNv2aTexture *t, const WlNv2aTexEntry *e);

// Memory written for GX to sample (the backend's flush of an image or a stand-in): until GX's
// texture cache is next invalidated, a draw that samples it is a stale-TMEM fault.
void wl_nv2a_texverify_written(const void *memory, size_t bytes);
// Stage `stage`'s texture `t` bound as `e` (the cache's, or another image: a stand-in), a
// colour-indexed one's TLUT in slot `tlut_slot`: counted, its TLUT checked, and re-converted when a
// sample is due. `cache` and `dev` are the cache's and the guest's.
void wl_nv2a_texverify_bind(WlNv2aTexCache *cache, WlNv2a *dev, unsigned stage,
                            const WlNv2aTexture *t, const WlNv2aTexEntry *e, uint32_t tlut_slot);
// A draw about to sample `entries` (WL_NV2A_TEXTURES of them, NULL: none): the TMEM order and the
// TLUT slots checked.
void wl_nv2a_texverify_draw(const WlNv2aTexEntry *const *entries, unsigned stages);
// A frame's end (the cache's wl_nv2a_texcache_frame_done): the summary logged each 10 s.
void wl_nv2a_texverify_frame(const WlNv2aTexCache *cache);
// The summary logged now when frames passed since the last (the cache cleared: a level's end, the
// exit).
void wl_nv2a_texverify_window_end(const WlNv2aTexCache *cache);
// The summary logged now (the counts since the last one).
void wl_nv2a_texverify_summary(const WlNv2aTexCache *cache);
// The counts since the switches or the mode were set.
void wl_nv2a_texverify_stats(WlNv2aTexVerifyStats *out);

#ifdef __cplusplus
}
#endif
#endif
