// SPDX-License-Identifier: MIT
// ps2/host/audio: the SPU2's sound out of the console (README.md). The runtime's SPU2 mixes 32
// stereo frames at 48 kHz each tick of the IOP's clock (ps2::set_audio_sink); they go into a ring
// that the audio thread of wl/platform (AESND, 48 kHz: no resampling) drains. The emulation is held
// while more than 80 ms of sound is queued, as upstream's SDL host does, so a title never runs ahead
// of its sound; slower than real time, the output plays silence where the sound is late, and after
// running dry starts again once 40 ms are queued.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "wl/base/base.h" // (a C header without its own extern "C")

#define WL_PS2_AUDIO_RATE 48000u
// frames queued before the emulation waits for the audio thread (80 ms)
#define WL_PS2_AUDIO_PACE_FRAMES 3840u
// frames queued before the output plays again after running dry (40 ms)
#define WL_PS2_AUDIO_PRIME_FRAMES 1920u

// Whether the output is wanted: false when `title_dir` holds the switch file `noaudio` or (host)
// PS2_NO_AUDIO=1.
bool wl_ps2_audio_wanted(const char *title_dir);
// Starts the output (wl_platform_audio_start at 48 kHz). False when the platform has no audio
// thread (the host stub: nothing would drain the ring) or the start failed.
bool wl_ps2_audio_start(void);
// The SPU2's frames, from the emulation's thread: into the ring, waiting while the ring holds more
// than WL_PS2_AUDIO_PACE_FRAMES (at most 100 ms, should the audio thread stop); a full ring drops them.
void wl_ps2_audio_push(const int16_t *stereo, uint32_t frames);
void wl_ps2_audio_stop(void);

typedef struct {
    uint64_t pushed;    // frames the SPU2 gave
    uint64_t dropped;   // frames a full ring refused
    uint64_t played;    // frames the audio thread took from the ring
    uint64_t silent;    // frames the audio thread found no sound for (the emulation is behind)
    uint64_t waited_us; // time the emulation waited for the audio thread
    uint32_t queued;    // frames in the ring now (with the rest of the item being played)
} WlPs2AudioStats;
void wl_ps2_audio_stats(WlPs2AudioStats *out);

// For the tests: the same ring without the platform's output (fill as the audio thread would).
void wl_ps2_audio_test_reset(bool pace, uint32_t prime_frames);
void wl_ps2_audio_test_fill(int16_t *stereo, uint32_t frames);

#ifdef __cplusplus
}

// Starts the output and hands it the SPU2's frames (ps2::set_audio_sink), unless `title_dir` turns
// it off (wl_ps2_audio_wanted). Logs what it did; true when the sound goes out.
bool wl_ps2_audio_attach(const char *title_dir);
#endif
