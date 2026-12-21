// SPDX-License-Identifier: MIT
// The APU model's state, shared by apu.c (registers, front end, output) and apu_vp.c (the voice
// processor).
#pragma once

#include "wl/audio/adpcm.h"
#include "wl/base/endian.h"
#include "xbox/apu/apu.h"
#include "xbox/apu/apu_regs.h"

#define WL_APU_GLOBAL_LO 0x1000u // the global registers kept: 0x1000..0x4FFF
#define WL_APU_GLOBAL_HI 0x5000u
#define WL_APU_DSP_SLOTS 1024u // GP/EP memory words kept (a title touches few through the window)
#define WL_APU_SRC_MAX (WL_XBOX_APU_FRAME * 16u + 2u) // source samples a frame takes (step <= 16)
#define WL_APU_PEND_FRAMES 32u // voice channels' frames held before they are added to their bins
#define WL_APU_PEND_ADDS 32u   // additions a bin holds before they are made
// Frames made at once, voice by voice (apu_vp.c, wl_apu_vp_window; not with apu3old): at most
// WL_APU_WIN_FRAMES; the voices' channels' frames held before they are added to the window's bins,
// and the additions a bin holds.
#define WL_APU_WIN_FRAMES 8u
#define WL_APU_WIN_LEN (WL_APU_WIN_FRAMES * WL_XBOX_APU_FRAME)
#define WL_APU_WIN_BUFS 24u
#define WL_APU_WIN_ADDS 24u

// What the hardware keeps of a voice outside its record: the decoder's and resampler's state.
typedef struct {
    // the read cursor: the next sample to fetch (buffer: sample index; stream: index in the
    // segment)
    uint32_t rd;
    uint32_t seg;       // stream: segment within the list in use
    uint8_t ssl;        // stream: the list in use (0 = A, 1 = B)
    bool primed;        // s0 and s1 hold the samples at pos and pos1
    bool ending;        // s1 lies past a buffer's end: the voice ends when s0 gets there
    bool starving;      // a stream had no data for s1
    bool stalled;       // ... and has played up to there: silence until a segment list comes
    bool locked;        // VOICE_LOCK (kept; the processor runs under the caller's lock anyway)
    uint32_t pos, pos1; // the samples s0 and s1 are (pos is what CBO says)
    uint32_t pos_prev;  // the sample fetched before the last one (fill)
    uint32_t frac;      // Q16 position between s0 and s1
    int32_t s0[2], s1[2];
    uint32_t cbo_written; // CBO as last written: anything else is the guest moving the voice
    // ADPCM: the block decoded last, its 64 samples (interleaved by channel)
    uint32_t blk_addr; // buffer: byte offset of the block; stream: its guest-physical address
    uint32_t blk_next; // 0xFF: no block decoded
    int16_t blk_pcm[2u * WL_XBOX_ADPCM_BLOCK_SAMPLES];
    // the block's first sample that blk_pcm holds (apu_vp.c's adpcm_window keeps it from s0 on, not
    // with approx3_old): a sample before it is decoded again
    uint32_t blk_from;
    // the buffer page the last samples came from
    const uint8_t *page; // host address of its first byte, NULL: none
    uint32_t page_key;   // its index in the buffer's space
    uint32_t page_gen;   // apu->sge_gen when it was looked up (a page table write invalidates it)
    // a run of samples after the last one fetched that the next fetches read straight: 16-bit
    // little-endian PCM in a page or a segment, or the decoded ADPCM block (host order)
    const uint8_t *run;
    uint32_t run_left; // samples in it
    bool run_host;     // host-order int16 (the ADPCM block) rather than little-endian bytes
    // the stream segment being played: its table entry as last read
    uint32_t seg_entry; // table index (UINT32_MAX: none)
    uint32_t seg_gen;
    uint32_t seg_addr, seg_len, seg_container;
    const uint8_t *seg_data; // PCM: the whole segment's host address (NULL: look again)
    // segment lists as the methods gave them
    uint32_t ssl_base[2];
    uint8_t ssl_count[2];
    // pitch: the step for the last pitch seen
    int32_t pitch_seen;
    uint32_t step;    // source samples an output sample, Q16
    uint16_t gain[8]; // last frame's gains per target, Q15 (volume ramps start here)
    // the gains (Q15) worked out last from the volume words and the amplitude envelope's value
    // (vol_key: VOLA, VOLB, VOLC, the envelope; reused while they stay the same)
    bool vol_valid;
    uint8_t vol_act; // the targets whose gain is not 0 (bit t)
    uint32_t vol_key[4];
    uint16_t vol_gain[8];
    // the voice's additions to its bins while its gains hold (apu_vp.c, not with cfg.plain): kept
    // from the frame it was made in while plan_key (VOLA, VOLB, VOLC, the envelope, VBIN, FMT,
    // the HRTF submixes of a 3D voice) stays the same
    bool plan_valid;
    uint8_t plan_n;          // additions
    uint8_t plan_bin[8];     // each one's bin
    uint8_t plan_ch[8];      // its channel's frame (0, 1)
    int32_t plan_gain[8];    // its gain << 15
    uint16_t plan_loud;      // the largest of the gains (Q15; apu4's quiet voices)
    uint32_t plan_used;      // the bins (bit b)
    uint32_t plan_key[7];
    // diagnostics (the stats' stream counts; nothing the voice plays depends on them)
    uint64_t stall_at; // stats.frames + 1 where the stream stalled (0: not stalled)
    uint64_t list_at;  // stats.frames + 1 where its last list played out (0: none yet)
    bool refill_owed;  // a list played out and no list has come since
} WlApuVoice;

struct WlXboxApu {
    WlXboxApuConfig cfg;
    uint32_t regs[(WL_APU_GLOBAL_HI - WL_APU_GLOBAL_LO) / 4u];
    uint32_t dsp_key[WL_APU_DSP_SLOTS]; // GP/EP window words: offset | 1, 0 = free
    uint32_t dsp_val[WL_APU_DSP_SLOTS];
    uint32_t ssl_page; // SET_SSL: the segment table entry 0x600.. writes land on
    uint32_t inbuf_sge, outbuf_sge;
    uint8_t hrtf_submix[4];
    bool trap_pending; // a trap raised in this run: stop after the frame
    bool list_notified; // a stream's segment list played out in this frame: stop after it
    bool guarded;       // in wl_xbox_apu_run_guarded: a NULL from phys_ptr is a guard miss
    uint32_t sge_gen;  // counts page table and segment table writes (voices' page caches)
    uint32_t starving_now; // stream voices out of data in the last frame (wl_xbox_apu_waits_for_isr)
    uint32_t marked[WL_XBOX_APU_VOICES / 32u]; // voices started or given data (wl_xbox_apu_marked_pages)
    bool marked_any;
    WlApuVoice voice[WL_XBOX_APU_VOICES];
    int32_t mix[WL_XBOX_APU_BINS][WL_XBOX_APU_FRAME];
    uint32_t mix_used; // bins written in the last frame (the others are 0)
    uint32_t mix_live; // apu_vp.c, in a frame: bins holding this frame's sum (the others: 0)
    uint32_t out_left, out_right;   // bins with a weight in the stereo mix's left, right side
    uint32_t bins_kept; // bins made at a frame's end: the output's and cfg.bins_read (the others dropped)
    int32_t src[2][WL_APU_SRC_MAX]; // a voice's source samples for the frame (apu_vp.c)
    // an ADPCM voice's frame across two blocks (apu_vp.c, adpcm_steady): s0, s1, the first block's
    // rest and the second's samples the frame reads, one after the other (interleaved by channel)
    int16_t cross[2u * (2u * WL_XBOX_ADPCM_BLOCK_SAMPLES + 2u)];
    // Voices' frames waiting to be added to their bins (apu_vp.c): a bin's additions go in at
    // once, every frame added to it per sample (integer sums: the order does not matter). The
    // frames (a voice channel's 32 samples each, x 4) and each bin's additions (frame, gain << 15).
    int32_t pend_frame[WL_APU_PEND_FRAMES][WL_XBOX_APU_FRAME];
    uint32_t pend_frames;
    uint32_t pend_bins; // bins with additions waiting
    uint8_t pend_n[WL_XBOX_APU_BINS];
    struct WlApuPend {
        const int32_t *frame;
        int32_t gain;
    } pend[WL_XBOX_APU_BINS][WL_APU_PEND_ADDS];
    WlXboxApuStats stats;
    struct WlApuWindow *win; // (apu_vp.c) the frames made at once; NULL: one at a time (apu3old)
};

// Empties the bins the last frame wrote (the others are 0 already).
static inline void wl_apu_clear_mix(WlXboxApu *apu) {
    for (uint32_t b = 0; apu->mix_used != 0; b++, apu->mix_used >>= 1) {
        if (apu->mix_used & 1u) {
            for (uint32_t i = 0; i < WL_XBOX_APU_FRAME; i++) {
                apu->mix[b][i] = 0;
            }
        }
    }
}

// A voice the guest started or gave data: its first pages are looked at (wl_xbox_apu_marked_pages)
static inline void wl_apu_mark(WlXboxApu *apu, uint32_t v) {
    if (v < WL_XBOX_APU_VOICES) {
        apu->marked[v >> 5] |= 1u << (v & 31u);
        apu->marked_any = true;
    }
}

// Global registers
static inline uint32_t wl_apu_reg(const WlXboxApu *apu, uint32_t off) {
    return apu->regs[(off - WL_APU_GLOBAL_LO) >> 2];
}
static inline void wl_apu_set_reg(WlXboxApu *apu, uint32_t off, uint32_t v) {
    apu->regs[(off - WL_APU_GLOBAL_LO) >> 2] = v;
}

// Guest-physical memory (NULL outside RAM, counted)
uint8_t *wl_apu_mem(WlXboxApu *apu, uint32_t phys, uint32_t bytes);
uint32_t wl_apu_rd32(WlXboxApu *apu, uint32_t phys);
void wl_apu_wr32(WlXboxApu *apu, uint32_t phys, uint32_t v);
// A voice's record (NULL when VPVADDR is not set up)
uint8_t *wl_apu_voice_rec(WlXboxApu *apu, uint32_t v);

// apu.c: a voice's notifier, the voice ending (VOICE_OFF), the idle-voice report
void wl_apu_notify_voice(WlXboxApu *apu, uint32_t v, uint32_t which);
void wl_apu_voice_off(WlXboxApu *apu, uint32_t v);
void wl_apu_idle_voice(WlXboxApu *apu, uint32_t v);
void wl_apu_voice_reset(WlApuVoice *vs);
// apu.c: a stream's stall ends (diagnostics): with data again (a gap) or with the voice off
void wl_apu_stall_end(WlXboxApu *apu, WlApuVoice *vs, bool data);

// apu_vp.c: one frame of the voice processor into apu->mix
void wl_apu_vp_frame(WlXboxApu *apu);
// apu_vp.c: its tables (once, before the first frame; wl_xbox_apu_create calls it)
void wl_apu_vp_init(void);
// apu_vp.c: up to `frames` frames (2 or more) of the voice processor at once, voice by voice, into
// the window's bins, when no voice can do anything in them but play on (no idle voice, none
// multipass, every one steady with its samples there: nothing a frame does is then seen by another
// voice or by the guest before the last one). Returns the frames made (0: none, the frames go one
// at a time). The window's own memory: wl_apu_vp_window_new (NULL when out of memory) and free().
uint32_t wl_apu_vp_window(WlXboxApu *apu, uint32_t frames);
struct WlApuWindow *wl_apu_vp_window_new(void);
// apu_vp.c: the window's frame k (from 0): its bins (bin b at b x WL_APU_WIN_LEN), *live the bins
// set (the others 0); _show puts it in apu->mix (mix_used: the bins set), as a frame made alone.
const int32_t *wl_apu_vp_window_bins(const WlXboxApu *apu, uint32_t k, uint32_t *live);
void wl_apu_vp_window_show(WlXboxApu *apu, uint32_t k);
