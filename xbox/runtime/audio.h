// SPDX-License-Identifier: MIT
// The audio hardware's counts and a test's hook (audio.c; the devices themselves: devices.h).
#pragma once

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t underruns;     // the output's fills that found no frame queued (a dry block each)
    uint32_t silent_frames; // ... the samples of silence they played, in 32-sample frames
    uint64_t apu_frames;    // frames the APU made
    uint32_t xgscnt;        // the APU's sample counter (what the guest reads as its time)
    bool pump;              // the pump runs (below)
    uint32_t pump_runs;     // its runs: frames made without the guest lock ...
    uint32_t pump_frames;   // ... how many
    uint32_t pump_declined; // its looks that found the memory a frame writes not there (no run)
    uint32_t pump_misses;   // sample reads in its runs that found their page not there (silence)
    uint32_t pump_isr_waits; // its looks that waited for the guest's interrupt handler (audio.c)
    uint32_t pump_isr_went_on; // ... the runs that went on without it (fewer than 8 ms queued)
    uint32_t stream_starved; // the APU's stream frames with no data (xbox/apu/apu.h)
    uint32_t stream_gaps, stream_tails; // their stalls: ended with data again / with the voice off
    uint32_t stream_gaps_short; // ... the gaps under 1 s (a sound's data late)
    uint64_t stream_gap_short_frames;
    uint64_t apu_silent;     // the APU's frames of silence (the voice processor stopped: a trap)
    uint64_t apu_trapped;    // the APU's frames made with the front end trapped ("audiotrapold": 0)
} WlXbAudioStats;
void wl_xb_audio_stats(WlXbAudioStats *out);

// Tests: before wl_xb_audio_attach, the output is played by a thread of the caller's
// (wl_host_audio_render at the output's rate) and paced as the console's audio thread is: the
// queue ahead of it, and the pump.
void wl_xb_audio_test_output_threaded(bool on);

#ifdef __cplusplus
}
#endif
