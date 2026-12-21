// SPDX-License-Identifier: MIT
// The original Xbox's audio processing unit (the MCPX APU at 0xFE800000) as a device model: the
// registers, the front end's methods, the voice processor that plays the voices DirectSound sets
// up in guest memory into 32 mixbins at 48 kHz, its interrupts, and a stereo mix of the mixbins
// in place of the GP and EP DSPs' programs. Backend independent: guest memory through a callback,
// no platform calls, the same output on little- and big-endian hosts. See xbox/apu/README.md.
//
// A clean implementation: register offsets, method numbers and field layouts are hardware facts
// from public descriptions (xboxdevwiki's APU page, XboxDev's xboxpy register list) and from the
// traffic of a title's own DirectSound, cited in apu_regs.h.
#pragma once

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WL_XBOX_APU_SIZE 0x80000u // the register window
#define WL_XBOX_APU_RATE 48000u   // samples a second
#define WL_XBOX_APU_FRAME 32u     // samples a frame (1500 frames a second)
#define WL_XBOX_APU_VOICES 256u
#define WL_XBOX_APU_BINS 32u

typedef struct WlXboxApu WlXboxApu;

typedef struct {
    // The host address of `bytes` bytes of guest-physical memory at `phys` (little-endian bytes,
    // contiguous), or NULL outside guest RAM. Called with whatever lock the caller holds around
    // wl_xbox_apu_write / wl_xbox_apu_run.
    uint8_t *(*phys_ptr)(void *user, uint32_t phys, uint32_t bytes);
    void *user;
    // The GP DSP's command word that DirectSound's effects program clears when it has taken a
    // command: a byte offset into the GP's scratch memory (GPSADDR's pages). The model clears it
    // once a frame while the GP runs, as the program would. 0x810 for the XDK's DirectSound (the
    // command block at scratch 0x800); 0 turns it off.
    uint32_t gp_command_word;
    // The stereo mix of the mixbins: Q15 weights per bin (32768 = 1.0, the most) for the left and
    // the right output; bins with 0 in both are not read. wl_xbox_apu_config_default fills
    // DirectSound's speaker bins: front L/R 1.0, centre 0.707 to both, LFE 0.5 to both, rear L/R
    // 0.707, the four crosstalk-cancelled 3D bins (6..9) to their side. The effect sends (10..31)
    // are left out.
    uint16_t mix_left[WL_XBOX_APU_BINS];
    uint16_t mix_right[WL_XBOX_APU_BINS];
    // Called after each frame wl_xbox_apu_run makes, with its 32 mixbins (bin * 32 + sample) and
    // its stereo output (32 interleaved pairs; NULL when the run drops them): checksums, captures.
    // NULL: none.
    void (*on_frame)(void *user, const int32_t *bins, const int16_t *out);
    void *on_frame_user;
    // The voice processor's and the output mix's first, plainer code paths (the same output bit
    // for bit; slower): for an A/B of the faster ones. false by default.
    bool plain;
    // The voice processor goes on while the front end is trapped on an idle voice (the frames are
    // the active voices'; the idle one, silent anyway, is passed by; the trap and its interrupt stay
    // until the guest answers). On the Xbox the guest's handler answers within the frame, so the
    // frames a trapped front end leaves are its lateness alone, which the Xbox never plays: for a
    // caller whose handler can be held off (xbox/runtime: the guest lock). false (the frames are
    // silence until it answers) by default.
    bool run_trapped;
    // The mixbins a caller reads besides the stereo output (bit b: bin b), through on_frame or
    // wl_xbox_apu_mixbins: all of them by default (wl_xbox_apu_config_default). A bin neither read
    // nor in the output (an effect send while the GP's program does not run) has its additions
    // dropped at the frame's end and reads 0; a multipass voice's source bin is still made whole.
    uint32_t bins_read;
    // The first cuts off (xbox/runtime: a file "apuold" in the title folder,
    // WL_XB_APU_OLD=1 on the host): the unread bins made, each voice's frame by the general path,
    // the output mixed through its sums. The same output bit for bit; false by default.
    bool old;
    // The apu2 cuts off (xbox/runtime: a file "apu2old" in the title folder,
    // WL_XB_APU2_OLD=1 on the host): a voice's frame across two ADPCM blocks and a stereo ADPCM
    // voice's frame by the general path, the voices' checks and the decoder as they were. The same
    // output bit for bit; false by default.
    bool old2;
    // The apu3 cut off (xbox/runtime: a file "apu3old" in the title folder,
    // WL_XB_APU3_OLD=1 on the host): every frame made alone. By default a run makes up to 8 frames
    // at once, voice by voice, where no voice can do anything in them but play on (stats
    // window_frames). The same output, bins and voice records bit for bit; false by default.
    bool old3;
    // The exact mix (xbox/runtime: a file "apuexact" in the title folder, WL_XB_APU_EXACT=1 on the
    // host). Without it, in the frames made at once, an ADPCM stream voice at
    // 24 kHz or below (pitch <= -4096: Halo's 22 kHz voices) is resampled and mixed at half the rate
    // (its frames' even samples, which are the exact ones), and the bins those voices reach have
    // their odd samples made between the even ones (a 4-point cubic): the same positions,
    // notifications, run lengths and voice records, the output close to the exact one (its bins'
    // even samples the same; the odd ones lose a little above about 10 kHz). false by default.
    bool exact;
    // The approx2 cuts off (xbox/runtime: a file "apuapprox2old" in the title folder,
    // WL_XB_APU_APPROX2_OLD=1 on the host): a stream voice's segment looked at again by its next
    // fetch alone after the guest wrote a segment table (no frames at once until then). By default
    // the frames at once look again at once (the same values: the guest writes nothing in a run).
    bool approx2_old;
    // The approx3 cuts off (xbox/runtime: a file "apuapprox3old" in the title folder,
    // WL_XB_APU_APPROX3_OLD=1 on the host). By default the frames at once take a 16-bit buffer voice
    // whose samples there are all 0 without making its frames (its position moved on as they would
    // move it), copy an ADPCM voice's last block back from s0 on, look at a stream's next segments
    // only as far as the frames read, and interpolate without looking for silence (a row of 0s
    // mixed): the same output, bins and voice records bit for bit; and, without exact, a moved voice
    // at 24 kHz or below is mixed at half the rate too (its first frame's ramp at the even samples).
    bool approx3_old;
    // The apu4 cuts off (xbox/runtime: a file "apu4old" in the title folder,
    // WL_XB_APU4OLD=1 on the host). By default the frames at once make their output in one pass
    // (the same samples); and, without exact, mix a quiet voice (its loudest target below -20 dB)
    // one rate lower (48 kHz to 24, 24 kHz to 12) and a voice at 12 kHz or below at 12 kHz (its
    // rows a quarter as long, made whole into the half-rate bins, then into the bins, by the half
    // rate's cubic midpoints).
    bool apu4_old;
} WlXboxApuConfig;

void wl_xbox_apu_config_default(WlXboxApuConfig *cfg);

// NULL when out of memory (about 160 KB: the voices' decoder state, the frame's mix; and about 90 KB
// more for the frames made at once, none with old3, old2, old or plain).
WlXboxApu *wl_xbox_apu_create(const WlXboxApuConfig *cfg);
void wl_xbox_apu_destroy(WlXboxApu *apu);

// The register window, offsets from 0xFE800000; sizes 1, 2 or 4. A write to the front end's
// method area (0x20000..0x2FFFF) runs the method at once.
uint32_t wl_xbox_apu_read(WlXboxApu *apu, uint32_t offset, unsigned size);
void wl_xbox_apu_write(WlXboxApu *apu, uint32_t offset, uint32_t value, unsigned size);

// The interrupt line (the guest's vector 5): an enabled status bit is set.
bool wl_xbox_apu_irq(const WlXboxApu *apu);
// The voice processor runs: the sample counter is on (SECTL) and the front end runs freely
// (FECTL neither halted nor trapped; with run_trapped, trapped too).
bool wl_xbox_apu_running(const WlXboxApu *apu);

// Runs up to `frames` frames and writes 32 stereo samples a frame to `out` (interleaved, host
// order; NULL drops them). While the voice processor does not run, a frame is silence. Returns
// the frames done: fewer when the front end traps in the middle, or when a stream played out a
// segment list (its notifier and FE_VOICE are up: the guest's interrupt handler answers, and
// gives the stream its next list, before the next frame), so the caller runs the rest after the
// interrupt.
uint32_t wl_xbox_apu_run(WlXboxApu *apu, uint32_t frames, int16_t *out);

// A run while the guest may run on (xbox/runtime's audio pump: the frames the output needs while
// the guest lock is held elsewhere, as the Xbox's APU makes them whatever the processor does,
// XDK-DS's 32-sample frames). The caller's phys_ptr may then refuse memory it cannot touch now (a
// page without a frame under the Wii's demand paging: NULL). wl_xbox_apu_guard_ready says whether
// everything a frame writes or keeps its books by can be touched now: the voice records, the
// notifiers, the GP's command word, the segment table entries the stream voices play; a guarded run
// is made only then, so what phys_ptr refuses in it is sample data alone (that voice plays silence
// there and moves on, its position and notifiers as they would be; counted as guard_misses).
// wl_xbox_apu_run_guarded forgets the host addresses the voices kept from earlier runs (each page
// is asked for again), then runs as wl_xbox_apu_run: the same output when nothing is refused.
bool wl_xbox_apu_guard_ready(WlXboxApu *apu);
uint32_t wl_xbox_apu_run_guarded(WlXboxApu *apu, uint32_t frames, int16_t *out);
// The 32 mixbins of the last frame (bin * 32 + sample, 16-bit scale), for tests.
const int32_t *wl_xbox_apu_mixbins(const WlXboxApu *apu);

typedef struct {
    uint64_t frames;        // frames run
    uint64_t frames_silent; // of which the voice processor did not run
    uint64_t voice_frames;  // voices processed, summed over frames
    uint32_t voices_max;    // most voices in one frame
    uint32_t methods;       // front end methods
    uint32_t voice_ons, voice_offs, voices_ended;
    uint32_t notifies;       // notifier writes
    uint32_t traps;          // idle-voice traps
    uint32_t gp_commands;    // GP command words cleared
    uint32_t stream_starved; // stream frames with no data (a stream voice waiting for a list)
    // What the starved frames were, and how the guest fed its streams (counts only: nothing the
    // voices play depends on them). A list played out notifies; the guest's handler (DirectSound's
    // interrupt DPC, or its DoWork for a stream's next packets) gives the voice a new list.
    uint32_t stream_unprimed;    // of the starved frames: a stream that never had data yet
    uint32_t stream_lists;       // lists played out
    uint32_t stream_list_spans;  // ... after another of the same voice: the time between the two
    uint64_t stream_list_frames; //     (one list's length), summed
    uint32_t stream_refills;     // lists given to a voice whose list had played out ...
    uint64_t stream_refill_frames; // ... how long after (summed) ...
    uint32_t stream_refill_max;  // ... and the longest (frames; wl_xbox_apu_stats_window zeroes it)
    uint32_t stream_gaps;        // stalls (a stream played up to where its data ran out) that ended
                                 // with data again: silence in the middle of a sound
    uint64_t stream_gap_frames;  // ... their frames, summed
    uint32_t stream_gap_max;     // ... the longest (frames; wl_xbox_apu_stats_window zeroes it)
    uint32_t stream_tails;       // stalls that ended with the voice off: the sound had ended
    uint64_t stream_tail_frames; // ... their frames (the guest's handler stopping the voice)
    // Of the gaps, those shorter than WL_XBOX_APU_GAP_SHORT frames (1 s): a sound's data late (the
    // guest's refill behind its play); the longer ones are mostly a stream the title left idle
    // and gave data again (a dialogue or music stream between its sounds).
    uint32_t stream_gaps_short;
    uint64_t stream_gap_short_frames;
    uint64_t frames_trapped; // frames made with the front end trapped (run_trapped)
    uint32_t bad_memory;     // guest-physical reads outside RAM (each skipped)
    uint32_t guarded_frames; // frames made by wl_xbox_apu_run_guarded
    uint32_t guard_misses;   // ... the sample reads in them phys_ptr refused (each silence)
    uint32_t clipped;        // output samples clipped
    uint32_t list_loops;     // voice lists cut after 256 voices
    // the voice the last idle-voice trap named, and the traps in a row that named it (the guest's
    // handler answered without taking it out of its list)
    uint32_t trap_voice, trap_repeats;
    uint64_t window_frames; // frames made several at once (WlXboxApuConfig.old3 off)
    uint64_t half_voice_frames; // voice frames mixed at half the rate (WlXboxApuConfig.exact off)
    uint64_t quarter_voice_frames; // ... of them at a quarter of the rate (apu4_old off)
    uint32_t windows;              // the times frames were made several at once
} WlXboxApuStats;
void wl_xbox_apu_stats(const WlXboxApu *apu, WlXboxApuStats *out);
// A status window ends: the stats' maxima (stream_refill_max, stream_gap_max) start again.
void wl_xbox_apu_stats_window(WlXboxApu *apu);

// Whether the frames should wait for the guest's interrupt handler: the interrupt line is up and
// what the handler answers holds the sound back now: the front end trapped (every frame silence
// until the handler takes the voice out of its list), or a stream voice ran out of data in the
// last frame (a list played out with the other one empty: the handler gives it the next, or stops
// the voice). On the Xbox the handler runs within the frame; a caller that makes frames while the
// guest cannot run (xbox/runtime's pump) waits while it can afford to.
bool wl_xbox_apu_waits_for_isr(const WlXboxApu *apu);

// The guest-physical pages (4 KB, page aligned, each once) the active voices will read samples
// from in the next `frames` frames at their pitch: a buffer from its position on (to its end, or
// round its loop), a stream through the rest of its list and the other one. Up to `max` go to
// `pages`; returns how many. It reads the buffer page table and the segment table (as a frame
// does), never the samples. For a caller that brings them in (demand paging) before frames that
// cannot wait for them are made (xbox/runtime's pump, which plays a page that is not there as
// silence).
uint32_t wl_xbox_apu_ahead_pages(WlXboxApu *apu, uint32_t frames, uint32_t *pages, uint32_t max);
// The same for the voices the guest started, unpaused or gave data (VOICE_ON, VOICE_PAUSE off,
// the stream lists, the buffer's base or position) since the last call, which forgets them: the
// pages a voice reads first, for a caller that brings them in at once (the guest's own access,
// before a frame may need them without the guest). Returns how many went to `pages`.
uint32_t wl_xbox_apu_marked_pages(WlXboxApu *apu, uint32_t frames, uint32_t *pages, uint32_t max);
// Whether a voice was marked since the last wl_xbox_apu_marked_pages.
bool wl_xbox_apu_has_marked(const WlXboxApu *apu);

// How deep the caller keeps the APU's frames queued ahead of an output that plays them on a thread
// of its own (xbox/runtime's service tick makes them, the Wii's audio thread plays them). The
// APU makes 1500 frames a second whatever the processor does (the XDK's envelope and LFO pages
// count in frames of 32 samples at 48 kHz), so a tick that comes later than the queue lasts leaves
// the output dry: silence the Xbox never plays. The depth starts at `base`; a tick that finds the
// output ran dry since the last one goes `WL_XBOX_APU_QUEUE_DEEPER` frames deeper (to `max`), and
// after `WL_XBOX_APU_QUEUE_CALM` frames made without that it comes back `WL_XBOX_APU_QUEUE_BACK`
// frames (to `base`): the output drains the extra, nothing is dropped. base == max: a fixed depth.
#define WL_XBOX_APU_GAP_SHORT 1500u // (frames: 1 s)
#define WL_XBOX_APU_QUEUE_DEEPER 24u  // 16 ms
#define WL_XBOX_APU_QUEUE_BACK 8u     // 5.3 ms
#define WL_XBOX_APU_QUEUE_CALM 15000u // 10 s
typedef struct {
    uint32_t base, max;
    uint32_t target;    // the frames kept queued now
    uint32_t deepest;   // the most it was
    uint32_t calm_made; // frames made since the output last ran dry
    uint32_t deeper;    // ticks that went deeper
} WlXboxApuQueue;
void wl_xbox_apu_queue_init(WlXboxApuQueue *q, uint32_t base, uint32_t max);
// A tick with `queued` frames still waiting; `dry`: the output ran out since the last tick.
// Returns the frames to make now (the caller caps them).
uint32_t wl_xbox_apu_queue_want(WlXboxApuQueue *q, uint32_t queued, bool dry);
// The tick made `frames`: they count toward the step back.
void wl_xbox_apu_queue_made(WlXboxApuQueue *q, uint32_t frames);

#ifdef __cplusplus
}
#endif
