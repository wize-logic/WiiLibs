// SPDX-License-Identifier: MIT
// wl_ps2_disc as the PS2 runtime's disc (wl_ps2_disc_source.hpp).
#include "ps2/host/disc/wl_ps2_disc_source.hpp"

#include <cstdio>
#include <memory>
#include <mutex>

#include "ps2/disc.hpp"

#include "ps2/host/disc/wl_ps2_disc.h"

namespace {

struct Open {
    WlPs2Disc *disc = nullptr;
    std::mutex lock;
    ~Open() { wl_ps2_disc_close(disc); }
};

bool open_disc(const std::string &path, ps2::DiscSource &out) {
    auto open = std::make_shared<Open>();
    const WlResult r = wl_ps2_disc_open(&open->disc, path.c_str());
    if (r != WL_OK) {
        std::fprintf(stderr, "[disc] %s: cannot open (WlResult %d)\n", path.c_str(), static_cast<int>(r));
        return false;
    }
    out.size = wl_ps2_disc_size(open->disc);
    out.read = [open](std::uint64_t offset, void *dst, std::size_t size) -> std::size_t {
        std::lock_guard<std::mutex> guard(open->lock);
        const std::uint64_t end = wl_ps2_disc_size(open->disc);
        if (offset >= end) return 0;
        if (size > end - offset) size = static_cast<std::size_t>(end - offset);
        return wl_ps2_disc_read(open->disc, offset, dst, size) == WL_OK ? size : 0;
    };
    out.probe = {};
    return true;
}

}

void wl_ps2_disc_use() { ps2::set_disc_opener(open_disc); }
