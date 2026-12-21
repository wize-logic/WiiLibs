// SPDX-License-Identifier: MIT
// The SPU2's sink to wl_ps2_audio's ring (wl_ps2_audio.h).
#include "ps2/host/audio/wl_ps2_audio.h"

#include "ps2/system.hpp"

extern "C" {
#include "wl/platform/platform.h"
}

bool wl_ps2_audio_attach(const char *title_dir) {
    if (!wl_ps2_audio_wanted(title_dir)) {
        WL_LOG_I("ps2audio", "switch noaudio: no sound out (the SPU2 still mixes, on the IOP's clock)");
        return false;
    }
    if (!wl_ps2_audio_start()) {
        WL_LOG_W("ps2audio", "no audio output on this platform: the sound is mixed and dropped");
        return false;
    }
    ps2::set_audio_sink([](const std::int16_t *samples, std::size_t frames) {
        wl_ps2_audio_push(samples, static_cast<std::uint32_t>(frames));
    });
    WL_LOG_I("ps2audio", "sound out: 48 kHz stereo, the emulation held at %u ms of sound queued",
             static_cast<unsigned>(WL_PS2_AUDIO_PACE_FRAMES * 1000u / WL_PS2_AUDIO_RATE));
    return true;
}
