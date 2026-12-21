// SPDX-License-Identifier: MIT
// Patch 0140's accounting per component on a clock the test moves by hand, and the runner's line.
#include "ps2/host/wii/profile_parts.hpp"

#include <cstdio>
#include <cstring>

namespace {

std::uint64_t g_now = 0;
std::uint64_t fake_clock() { return g_now; }

int g_failed = 0;

void check(bool ok, const char *what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failed;
    }
}

}

int main() {
    using namespace ps2::parts;
    // off: a scope changes nothing
    {
        const Scope s(kGs);
        check(current() == kOther, "off: no component is entered");
    }
    start(fake_clock);
    g_now = 10;                       // other: 10
    {
        const Scope ee(kEe);
        g_now = 110;                  // ee: 100
        {
            const Scope vu(kVu1);
            g_now = 160;              // vu1: 50
            {
                const Scope gif(kGif);
                check(current() == kGif, "nested: the innermost runs");
                g_now = 180;          // gif: 20
            }
            g_now = 200;              // vu1: 20 more
        }
        g_now = 230;                  // ee: 30 more
    }
    g_now = 235;                      // other: 5 more
    std::uint64_t time[kParts], entries[kParts];
    totals(time, entries);
    check(time[kOther] == 15, "other's own time");
    check(time[kEe] == 130, "the EE's time without what it called");
    check(time[kVu1] == 70, "VU1's time without its XGKICK");
    check(time[kGif] == 20, "the GIF's time");
    check(entries[kEe] == 1 && entries[kVu1] == 1 && entries[kGif] == 1 && entries[kGs] == 0, "entries");
    std::uint64_t sum = 0;
    for (std::uint64_t t : time) sum += t;
    check(sum == 235, "the shares add up to the clock");

    // the line: 2 vblanks in 1000 ticks at 1000 Hz (2.0 a second, 500.0 ms each)
    const std::uint64_t window[kParts] = {0, 600, 0, 300, 0, 0, 100};
    const std::uint64_t in[kParts] = {0, 2, 0, 9, 0, 0, 3};
    char line[256];
    wl_ps2_profile_format(line, sizeof line, 300, 2, window, in, 1000);
    check(std::strcmp(line, "parts vblank 300: 2.0 vblanks a second, 500.0 ms a vblank: ee 60.0% (1.0 in) vu1 30.0% (4.5 in) gif 10.0% (1.5 in)") == 0,
          line);
    char tiny[8];
    const std::size_t wanted = wl_ps2_profile_format(tiny, sizeof tiny, 300, 2, window, in, 1000);
    check(wanted == std::strlen(line) && std::strlen(tiny) == sizeof tiny - 1, "a short buffer: cut, ended, the length wanted");
    start(nullptr);
    check(!running(), "stopped");
    if (g_failed == 0) std::printf("profile_parts: ok\n");
    return g_failed ? 1 : 0;
}
