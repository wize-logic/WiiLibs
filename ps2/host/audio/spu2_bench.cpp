// SPDX-License-Identifier: MIT
// ps2_spu2_bench <trace> [frames]: runs the SPU2 alone on a window PS2_SPU2_TRACE recorded (patch
// 0180: its state, then the game's calls into it), `frames` frames of it (all by default; 0: the
// state only, the base for tools/qemu_icount.py --base), and prints the output's FNV-1a beside the
// one the run recorded. Under qemu_icount.py on ppc-be it counts the mixer's instructions a frame.
// A trace holds a game's sound: it stays in a scratch folder, never in the repository.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "iop/spu2.hpp"

int main(int argc, char **argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <trace> [frames]\n", argv[0]);
        return 2;
    }
    const std::uint64_t frames = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : ~0ull;
    std::FILE *f = std::fopen(argv[1], "rb");
    if (!f) {
        std::fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }
    std::vector<std::uint8_t> data;
    std::uint8_t chunk[1 << 16];
    for (std::size_t n; (n = std::fread(chunk, 1, sizeof chunk, f)) > 0;) {
        if (data.size() + n > (512u << 20)) {
            std::fprintf(stderr, "%s: over 512 MB, not a trace window\n", argv[1]);
            std::fclose(f);
            return 1;
        }
        data.insert(data.end(), chunk, chunk + n);
    }
    std::fclose(f);
    ps2::iop::spu2::ReplayResult r;
    const bool ok = ps2::iop::spu2::replay(data.data(), data.size(), frames, r);
    std::printf("trace %s: from frame %llu, %llu frames, %llu ticks, hash %08x", argv[1],
                static_cast<unsigned long long>(r.first_frame), static_cast<unsigned long long>(r.frames),
                static_cast<unsigned long long>(r.ticks), r.hash);
    if (r.complete)
        std::printf(", recorded %08x over %llu ticks: %s", r.recorded_hash, static_cast<unsigned long long>(r.recorded_ticks),
                    r.recorded_hash == r.hash && r.recorded_ticks == r.ticks ? "same" : "DIFFERENT");
    std::printf(", %u register reads differ%s%s\n", r.read_mismatches, ok ? "" : ": ", r.error.c_str());
    return ok && (!r.complete || (r.recorded_hash == r.hash && r.read_mismatches == 0)) ? 0 : 1;
}
