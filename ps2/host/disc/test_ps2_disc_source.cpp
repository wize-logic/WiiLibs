// SPDX-License-Identifier: MIT
// The runtime's disc (ps2::disc, patch 0100) over wl_ps2_disc (wl_ps2_disc_use) on a synthetic ISO 9660
// image: a file found by its name and read from pieces and from a subset pack, a sector the pack does
// not hold refused, and PS2_DISC_TRACE's lines. Host and ppc-be.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "ps2/disc.hpp"
#include "ps2/host/disc/wl_ps2_disc.h"
#include "ps2/host/disc/wl_ps2_disc_source.hpp"

extern "C" {
#include "wl/platform/host/fs_host.h"
}

namespace {

constexpr std::uint32_t kSectors = 24;
constexpr std::uint32_t kFileSector = 20;
constexpr std::uint32_t kFileSize = 5000;
int g_failures = 0;

void check(bool ok, const char *what) {
    if (!ok) {
        std::printf("FAIL %s\n", what);
        ++g_failures;
    }
}

void le32(std::uint8_t *p, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i));
}

void be32(std::uint8_t *p, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) p[3 - i] = static_cast<std::uint8_t>(v >> (8 * i));
}

void le64(std::uint8_t *p, std::uint64_t v) {
    le32(p, static_cast<std::uint32_t>(v));
    le32(p + 4, static_cast<std::uint32_t>(v >> 32));
}

// A directory record: its length.
std::size_t record(std::uint8_t *p, std::uint32_t sector, std::uint32_t size, bool dir, const char *name,
                   std::size_t name_len) {
    const std::size_t len = (33 + name_len + 1) & ~std::size_t{1};
    p[0] = static_cast<std::uint8_t>(len);
    le32(p + 2, sector);
    be32(p + 6, sector);
    le32(p + 10, size);
    be32(p + 14, size);
    p[25] = dir ? 2 : 0;
    p[32] = static_cast<std::uint8_t>(name_len);
    std::memcpy(p + 33, name, name_len);
    return len;
}

std::vector<std::uint8_t> make_iso() {
    std::vector<std::uint8_t> iso(kSectors * ps2::disc::kSector);
    for (std::size_t i = 0; i < iso.size(); ++i) iso[i] = static_cast<std::uint8_t>(i * 31u + (i >> 11));
    std::memset(&iso[0], 0, 16 * ps2::disc::kSector);
    std::uint8_t *pvd = &iso[16 * ps2::disc::kSector];
    std::memset(pvd, 0, ps2::disc::kSector);
    std::memcpy(pvd, "\x01" "CD001\x01", 7);
    le32(pvd + 80, kSectors);
    be32(pvd + 84, kSectors);
    record(pvd + 156, 18, ps2::disc::kSector, true, "\0", 1);
    std::uint8_t *root = &iso[18 * ps2::disc::kSector];
    std::memset(root, 0, ps2::disc::kSector);
    std::size_t at = record(root, 18, ps2::disc::kSector, true, "\0", 1);
    at += record(root + at, 18, ps2::disc::kSector, true, "\1", 1);
    record(root + at, kFileSector, kFileSize, false, "FILE.BIN;1", 10);
    return iso;
}

std::string g_dir;

void write_file(const std::string &name, const std::uint8_t *data, std::size_t size) {
    const std::string path = g_dir + "/" + name;
    std::FILE *f = std::fopen(path.c_str(), "wb");
    if (!f || std::fwrite(data, 1, size, f) != size) {
        std::perror(path.c_str());
        std::exit(2);
    }
    std::fclose(f);
}

// A pack of `iso` holding `ranges` (first, count), as ps2/tools/ps2_disc.py writes it.
std::vector<std::uint8_t> make_pack(const std::vector<std::uint8_t> &iso,
                                    const std::vector<std::pair<std::uint32_t, std::uint32_t>> &ranges) {
    const std::uint64_t index = WL_PS2_DISC_PACK_HEADER;
    const std::uint64_t data = ps2::disc::kSector;
    std::vector<std::uint8_t> pack(data);
    std::memcpy(&pack[0], WL_PS2_DISC_PACK_MAGIC, 8);
    le32(&pack[8], WL_PS2_DISC_PACK_VERSION);
    le32(&pack[12], ps2::disc::kSector);
    le64(&pack[16], iso.size());
    le32(&pack[24], static_cast<std::uint32_t>(ranges.size()));
    le64(&pack[32], index);
    le64(&pack[40], data);
    std::size_t e = index;
    for (const auto &[first, count] : ranges) {
        le32(&pack[e], first);
        le32(&pack[e + 4], count);
        le64(&pack[e + 8], pack.size());
        e += WL_PS2_DISC_PACK_ENTRY;
        const auto *from = &iso[static_cast<std::size_t>(first) * ps2::disc::kSector];
        pack.insert(pack.end(), from, from + static_cast<std::size_t>(count) * ps2::disc::kSector);
    }
    return pack;
}

bool file_reads_back(const std::vector<std::uint8_t> &iso) {
    const auto entry = ps2::disc::find("cdrom0:\\FILE.BIN;1");
    if (!entry || entry->sector != kFileSector || entry->size != kFileSize || entry->directory) return false;
    std::vector<std::uint8_t> got(3 * ps2::disc::kSector);
    return ps2::disc::read(kFileSector, 3, got.data()) &&
           std::memcmp(got.data(), &iso[kFileSector * ps2::disc::kSector], got.size()) == 0;
}

}

int main() {
    const char *tmp = std::getenv("TMPDIR");
    std::string dir = std::string(tmp ? tmp : "/tmp") + "/wl_ps2_disc_src_XXXXXX";
    if (!mkdtemp(dir.data())) {
        std::perror("mkdtemp");
        return 2;
    }
    g_dir = dir;
    wl_host_fs_set_root(WL_DEVICE_SD, g_dir.c_str());
    if (wl_platform_fs_mount(WL_DEVICE_SD) != WL_OK) return 2;
    const std::string trace = g_dir + "/trace.txt";
    setenv("PS2_DISC_TRACE", trace.c_str(), 1);

    const auto iso = make_iso();
    for (std::size_t off = 0, i = 0; off < iso.size(); off += 7000, ++i) {
        char name[32];
        std::snprintf(name, sizeof name, "cut.%03zu", i);
        write_file(name, &iso[off], std::min<std::size_t>(7000, iso.size() - off));
    }
    wl_ps2_disc_use();
    check(ps2::disc::open("sd:/cut"), "the pieces open");
    check(ps2::disc::sector_count() == kSectors, "the pieces' sectors");
    check(file_reads_back(iso), "a file read from the pieces");
    check(!ps2::disc::open("sd:/nothing"), "a missing disc does not open");

    // the trace so far: open reads the volume descriptor, the root, the descriptor again; then the file
    std::vector<std::uint8_t> one(ps2::disc::kSector);
    ps2::disc::read(21, 1, one.data()); // inside the last run: merged
    ps2::disc::read(2, 1, one.data());  // ends the file's run
    std::string lines;
    if (std::FILE *f = std::fopen(trace.c_str(), "r")) {
        char buf[256];
        while (std::fgets(buf, sizeof buf, f)) lines += buf[0] == '#' ? "" : buf;
        std::fclose(f);
    }
    check(lines == "16 1\n18 1\n16 1\n20 3\n", "the trace's lines");

    const auto pack = make_pack(iso, {{16, 1}, {18, 1}, {20, 3}});
    write_file("t.wlpk", pack.data(), pack.size());
    check(ps2::disc::open("sd:/t.wlpk"), "the pack opens");
    check(ps2::disc::sector_count() == kSectors, "the pack answers for the disc's sectors");
    check(file_reads_back(iso), "a file read from the pack");
    check(!ps2::disc::read(17, 1, one.data()), "a sector the pack does not hold is refused");

    ps2::set_disc_opener({});
    check(ps2::disc::open(g_dir + "/cut.000"), "the default opener reads a file with stdio");

    const std::string rm = "rm -rf '" + g_dir + "'"; // our own mkdtemp name
    if (std::system(rm.c_str()) != 0) std::printf("cannot remove %s\n", g_dir.c_str());
    std::printf("%s\n", g_failures ? "FAILED" : "ok");
    return g_failures ? 1 : 0;
}
