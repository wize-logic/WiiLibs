// SPDX-License-Identifier: MIT
// The save state's file format (patch 0190) is the same bytes on every host: scalars little-endian, arrays
// element by element, structs field by field with no padding, a Reg128 as its 16 guest bytes. A synthetic
// struct and the containers are written and checked against a fixed byte image (the same image on x86 and
// ppc-be, so a state written on one loads on the other), then read back. A whole machine (booted, no
// program run) is saved, loaded and saved again, byte for byte the same; a file of another version is
// refused. Host and ppc-be.
#include "ps2/cpu.hpp"
#include "ps2/state.hpp"
#include "ps2/system.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool ok, const char *what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

enum Kind : std::uint16_t { kKindA = 0x0102, kKindB = 0x0A0B };

struct Inner {
    std::uint16_t h;
    std::int8_t b;
};

struct Sample {
    std::uint8_t a;
    std::uint64_t d; // after a byte: 7 bytes of padding in memory, none in the file
    std::uint32_t w[2];
    float f;
    double g;
    bool flag;
    Kind kind;
    Inner inner[2];
    ps2::Reg128 r;
};

void state_fields(ps2::state::Stream &s, Inner &v) { s.fields(v.h, v.b); }
void state_fields(ps2::state::Stream &s, Sample &v) { s.fields(v.a, v.d, v.w, v.f, v.g, v.flag, v.kind, v.inner, v.r); }

Sample sample() {
    Sample v{};
    v.a = 0x11;
    v.d = 0x0102030405060708ull;
    v.w[0] = 0xA1A2A3A4u;
    v.w[1] = 0xB1B2B3B4u;
    v.f = 1.0f;   // 0x3F800000
    v.g = -2.0;   // 0xC000000000000000
    v.flag = true;
    v.kind = kKindB;
    v.inner[0] = {0x1234, -2};
    v.inner[1] = {0x5678, 3};
    for (int i = 0; i < 4; ++i) v.r.w[i] = 0xC0C1C2C3u + static_cast<std::uint32_t>(i) * 0x10101010u; // lane i
    return v;
}

const std::uint8_t kSample[] = {
    0x11,                                           // a
    0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01, // d
    0xA4, 0xA3, 0xA2, 0xA1, 0xB4, 0xB3, 0xB2, 0xB1, // w
    0x00, 0x00, 0x80, 0x3F,                         // f
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0, // g
    0x01,                                           // flag
    0x0B, 0x0A,                                     // kind
    0x34, 0x12, 0xFE, 0x78, 0x56, 0x03,             // inner
    0xC3, 0xC2, 0xC1, 0xC0, 0xD3, 0xD2, 0xD1, 0xD0, // r: lane 0 first, each little-endian
    0xE3, 0xE2, 0xE1, 0xE0, 0xF3, 0xF2, 0xF1, 0xF0,
};

void test_stream() {
    Sample v = sample();
    ps2::state::Writer w;
    w.pod(v);
    check(w.out.size() == sizeof kSample, "a struct is written field by field, no padding");
    check(w.out.size() == sizeof kSample && std::memcmp(w.out.data(), kSample, sizeof kSample) == 0,
          "a struct's bytes are little-endian on every host");

    Sample back{};
    ps2::state::Reader r(w.out.data(), w.out.size());
    r.pod(back);
    check(back.a == v.a && back.d == v.d && back.w[0] == v.w[0] && back.w[1] == v.w[1] && back.f == v.f && back.g == v.g &&
              back.flag && back.kind == kKindB && back.inner[0].h == 0x1234 && back.inner[0].b == -2 && back.inner[1].h == 0x5678 &&
              back.inner[1].b == 3,
          "a struct reads back");
    bool lanes = true;
    for (int i = 0; i < 4; ++i) lanes = lanes && back.r.w[i] == v.r.w[i];
    check(lanes, "a Reg128 reads back lane for lane");

    // containers: a count (32-bit), then the items; size_t as 64-bit
    std::vector<std::uint16_t> halves{0x0102, 0x0304};
    std::set<std::uint32_t> words{0x0A0B0C0Du};
    std::map<std::uint32_t, Inner> inners{{7u, Inner{0x2211, 5}}};
    std::size_t size = 0x01020304u;
    ps2::state::Writer c;
    c.vec(halves);
    c.set(words);
    c.map(inners);
    c.size(size);
    const std::uint8_t kContainers[] = {
        0x02, 0x00, 0x00, 0x00, 0x02, 0x01, 0x04, 0x03,                        // vector<uint16_t>
        0x01, 0x00, 0x00, 0x00, 0x0D, 0x0C, 0x0B, 0x0A,                        // set<uint32_t>
        0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x11, 0x22, 0x05,      // map<uint32_t, Inner>
        0x04, 0x03, 0x02, 0x01, 0x00, 0x00, 0x00, 0x00,                        // size_t
    };
    check(c.out.size() == sizeof kContainers && std::memcmp(c.out.data(), kContainers, sizeof kContainers) == 0,
          "containers are little-endian on every host");
    std::vector<std::uint16_t> halves2;
    std::set<std::uint32_t> words2;
    std::map<std::uint32_t, Inner> inners2;
    std::size_t size2 = 0;
    ps2::state::Reader cr(c.out.data(), c.out.size());
    cr.vec(halves2);
    cr.set(words2);
    cr.map(inners2);
    cr.size(size2);
    check(halves2 == halves && words2 == words && inners2.size() == 1 && inners2[7].h == 0x2211 && inners2[7].b == 5 && size2 == size,
          "containers read back");

    bool threw = false;
    try {
        ps2::state::Reader shortr(kSample, sizeof kSample - 1);
        Sample s2{};
        shortr.pod(s2);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "a truncated state is refused");
}

std::vector<std::uint8_t> read_file(const std::string &path) {
    std::vector<std::uint8_t> out;
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return out;
    std::uint8_t buf[65536];
    std::size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
    std::fclose(f);
    return out;
}

void test_machine(const std::string &dir) {
    const std::string a = dir + "/test_ps2_state_a.state", b = dir + "/test_ps2_state_b.state", old = dir + "/test_ps2_state_v6.state";
    ps2::boot(0x00100000u, {"cdrom0:\\TEST.ELF;1"});
    check(ps2::save_state(a), "a booted machine saves");
    const std::vector<std::uint8_t> first = read_file(a);
    check(first.size() > 32u << 20, "the state holds the EE's RAM");
    const std::uint8_t kHead[] = {'P', 'S', '2', 'S', 'T', 'A', 'T', 'E', 7, 0, 0, 0};
    check(first.size() >= sizeof kHead && std::memcmp(first.data(), kHead, sizeof kHead) == 0, "the header is PS2STATE, version 7 little-endian");
    check(ps2::load_state(a), "the state loads");
    check(ps2::save_state(b), "the loaded machine saves");
    check(read_file(b) == first, "save, load and save again give the same bytes");

    std::vector<std::uint8_t> v6 = first;
    v6[8] = 6;
    std::FILE *f = std::fopen(old.c_str(), "wb");
    if (f) {
        std::fwrite(v6.data(), 1, v6.size(), f);
        std::fclose(f);
    }
    check(!ps2::load_state(old), "a version 6 state is refused");
    check(!ps2::load_state(first.data(), first.size() / 2), "a truncated state file is refused");
    std::remove(a.c_str());
    std::remove(b.c_str());
    std::remove(old.c_str());
}

}

int main(int argc, char **argv) {
    test_stream();
    test_machine(argc > 1 ? argv[1] : ".");
    if (g_failures) {
        std::fprintf(stderr, "test_ps2_state: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_ps2_state: ok\n");
    return 0;
}
