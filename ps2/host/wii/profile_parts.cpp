// SPDX-License-Identifier: MIT
// The runner's side of patch 0140's accounting per component (profile_parts.hpp).
#include "ps2/host/wii/profile_parts.hpp"

#include <cstdio>
#include <utility>

#include "ps2/system.hpp"
extern "C" {
#include "wl/base/base.h"
#include "wl/platform/platform.h"
}
#if defined(__wii__)
extern "C" {
#include "wl/platform/timebase.h"
}
#endif

namespace {

constexpr const char *kTag = "ps2wii";

#if defined(__wii__)
constexpr std::uint64_t kHz = WL_TIMEBASE_HZ;
std::uint64_t clock_ticks() { return wl_timebase_read(); }
#else
constexpr std::uint64_t kHz = 1000000u;
std::uint64_t clock_ticks() { return wl_platform_time_us(); }
#endif

// "12.3": `value` tenths, without floating point in the formatting
struct Tenths {
    unsigned whole, tenth;
};

Tenths tenths(std::uint64_t num, std::uint64_t den) {
    const std::uint64_t t = den ? (num * 10u + den / 2u) / den : 0u;
    return {static_cast<unsigned>(t / 10u), static_cast<unsigned>(t % 10u)};
}

std::uint64_t g_last_time[ps2::parts::kParts], g_last_entries[ps2::parts::kParts];
std::uint32_t g_last_vblank;

}

std::size_t wl_ps2_profile_format(char *out, std::size_t cap, std::uint32_t vblank, std::uint32_t vblanks,
                                  const std::uint64_t (&time)[ps2::parts::kParts],
                                  const std::uint64_t (&entries)[ps2::parts::kParts], std::uint64_t hz) {
    std::uint64_t sum = 0;
    for (std::uint64_t t : time) sum += t;
    std::size_t at = 0;
    const auto put = [&](int n) {
        if (n > 0) at += static_cast<std::size_t>(n);
    };
    const auto room = [&]() { return at < cap ? cap - at : 0; };
    const auto end = [&]() { return at < cap ? out + at : nullptr; };
    // ticks a vblank in milliseconds: sum * 1000 / (hz * vblanks); vblanks a second: vblanks * hz / sum
    const Tenths rate = tenths(static_cast<std::uint64_t>(vblanks) * hz, sum);
    const Tenths ms = tenths(sum * 1000u / (vblanks ? vblanks : 1u), hz);
    put(std::snprintf(end(), room(), "parts vblank %u: %u.%u vblanks a second, %u.%u ms a vblank:", static_cast<unsigned>(vblank),
                      rate.whole, rate.tenth, ms.whole, ms.tenth));
    for (int i = 0; i < ps2::parts::kParts; ++i) {
        if (!time[i]) continue;
        const Tenths share = tenths(time[i] * 100u, sum);
        const Tenths in = tenths(entries[i], vblanks);
        put(std::snprintf(end(), room(), " %s %u.%u%% (%u.%u in)", ps2::parts::name(static_cast<ps2::parts::Part>(i)),
                          share.whole, share.tenth, in.whole, in.tenth));
    }
    if (cap) out[at < cap ? at : cap - 1] = '\0';
    return at;
}

bool wl_ps2_profile_start(const char *switch_path) {
    if (!wl_platform_fs_exists(switch_path)) return false;
    ps2::parts::start(clock_ticks);
    g_last_vblank = static_cast<std::uint32_t>(ps2::frame_count());
    // the runner's vblank work (presenting, the controllers) as its own component, and the line
    ps2::g_options.on_vblank = [inner = std::move(ps2::g_options.on_vblank)] {
        {
            const ps2::parts::Scope part(ps2::parts::kHost);
            if (inner) inner();
        }
        wl_ps2_profile_vblank(static_cast<std::uint32_t>(ps2::frame_count()));
    };
    WL_LOG_I(kTag, "switch profile: the time per component, a line every %u vblanks", static_cast<unsigned>(kWlPs2ProfileEvery));
    return true;
}

void wl_ps2_profile_vblank(std::uint32_t vblank) {
    if (!ps2::parts::running() || vblank % kWlPs2ProfileEvery != 0 || vblank == g_last_vblank) return;
    std::uint64_t time[ps2::parts::kParts], entries[ps2::parts::kParts], dt[ps2::parts::kParts], de[ps2::parts::kParts];
    ps2::parts::totals(time, entries);
    for (int i = 0; i < ps2::parts::kParts; ++i) {
        dt[i] = time[i] - g_last_time[i];
        de[i] = entries[i] - g_last_entries[i];
        g_last_time[i] = time[i];
        g_last_entries[i] = entries[i];
    }
    const std::uint32_t vblanks = vblank - g_last_vblank;
    g_last_vblank = vblank;
    char line[640];
    wl_ps2_profile_format(line, sizeof line, vblank, vblanks, dt, de, kHz);
    WL_LOG_I(kTag, "%s", line);
}
