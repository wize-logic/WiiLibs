// SPDX-License-Identifier: MIT
// The Wii's main for a recompiled PS2 title (ps2/host/wii/README.md): upstream host/main.cpp's job
// on the console. The title's folder is sd:/ps2/<WL_PS2_TITLE_NAME>: its options in config.txt
// (ps2run's options, one or more a line) and then the loader's arguments, the disc as disc.iso or
// disc.000, disc.001, ..., the log in logs/log-NN.log. The program is the one SYSTEM.CNF's BOOT2
// names, read from the disc. The guest's memories are in MEM2 (guest_mem_wii.c), the emulation runs
// on one thread with a stack of its own, each vblank hands the displayed frame to the video and
// reads the controllers as a DualShock 2, and the system watch's thread logs a stall (no vblank for
// 20 s) or a freeze (no frame for 30 s).
// On the host (a check of the runner, not a player) the first argument is the folder that stands
// for the SD card's root, the guest's memories are the runtime's own arrays, and stdout and stderr
// stay the terminal's.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <new>
#include <string>
#include <vector>

#include "ps2/cpu.hpp"
#include "ps2/disc.hpp"
#include "ps2/system.hpp"

#include "ps2/host/wii/memcard_source.hpp"
#include "ps2/host/audio/wl_ps2_audio.h"
#include "ps2/host/wii/profile_parts.hpp"

extern "C" {
#include "ps2/host/disc/wl_ps2_disc.h"
#include "ps2/host/video/wl_ps2_video.h"
#include "ps2/host/wii/pad_map.h"
#include "ps2/host/wii/runner_text.h"
#include "ps2/host/wii/runner_wii.h"
#include "wl/platform/mem.h"
#include "wl/platform/mem_census.h"
#include "wl/platform/platform.h"
#include "wl/platform/stop.h"
#if !defined(__wii__)
#include "wl/platform/host/fs_host.h"
#endif
}

void register_generated_code();
void register_generated_vu();

#ifndef WL_PS2_TITLE_NAME
#define WL_PS2_TITLE_NAME "title"
#endif

// the software GS's fast paths (patch 0130; runtime/src/gs/raster.hpp is the runtime's own header)
namespace ps2::gs::raster {
void set_fast(bool on);
}

namespace {

constexpr const char *kTag = "ps2wii";
constexpr const char *kTitleDir = "sd:/ps2/" WL_PS2_TITLE_NAME;
constexpr std::size_t kConfigMax = 16u << 10;
constexpr std::size_t kCnfMax = 64u << 10;
constexpr std::uint32_t kElfMax = 24u << 20; // (the guest's RAM is 32 MB; the ELF is read whole first)
constexpr std::uint32_t kStallMs = 20000, kFreezeMs = 30000;

struct Runner {
    std::string disc_path; // empty: disc.iso, else the pieces disc.NNN
    std::string elf_name;  // empty: SYSTEM.CNF's BOOT2
    std::vector<std::string> guest_args;
    std::uint32_t present_every = 1;
    std::uint32_t stack_kb = 512;
    std::uint64_t run_frames = 0;
    std::uint32_t memcard_cache_kb = 0; // 0: memcard_file.h's default (99 KB)
    bool memcard_image = false;         // --memcard-image: the runtime's whole image in the heap
    std::string state_path;             // --load-state: a save state, loaded once the disc and program are set up
};

Runner g_run;
WlPs2Disc *g_disc;
std::vector<std::uint32_t> g_frame;
std::uint64_t g_scripted_until; // the last frame a --press or --axis holds the pad
std::atomic<std::uint32_t> g_vblanks{0}, g_presented{0};

std::string title_path(const std::string &s) {
    if (s.find(':') != std::string::npos) return s;
    return std::string(kTitleDir) + "/" + s;
}

[[noreturn]] void fail(const char *what) {
    WL_LOG_E(kTag, "%s", what);
    wl_platform_log_flush();
    wl_platform_stop_screen("PS2 runner: %s\n(the log is in %s/logs)", what, kTitleDir);
}

// ---- options: upstream host/main.cpp's, and the runner's own -----------------------------------

bool parse_options(int argc, char **argv) {
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--arg" && more) g_run.guest_args.push_back(argv[++i]);
        else if (a == "--frames" && more) ps2::g_options.max_frames = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--run" && more) g_run.run_frames = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--load-state" && more) g_run.state_path = title_path(argv[++i]);
        else if (a == "--ntsc" || a == "--pal") {
            ps2::g_options.pal = a == "--pal";
            ps2::g_options.rate_forced = true;
        } else if (a == "--misses" && more) ps2::g_options.misses_path = title_path(argv[++i]);
        else if (a == "--trace-syscalls") ps2::g_options.trace_syscalls = true;
        else if (a == "--widescreen") ps2::g_options.widescreen = true;
        else if (a == "--patches" && more) {
            const std::string path = title_path(argv[++i]);
            if (!ps2::load_patches(path)) {
                WL_LOG_E(kTag, "--patches %s: cannot read it", path.c_str());
                return false;
            }
        } else if (a == "--trace-io") ps2::g_options.trace_io = true;
        else if (a == "--trace-threads") ps2::g_options.trace_threads = true;
        else if (a == "--disc" && more) g_run.disc_path = title_path(argv[++i]);
        else if (a == "--elf" && more) g_run.elf_name = argv[++i];
        else if (a == "--memcard" && more) ps2::g_options.memcard_path = title_path(argv[++i]);
        else if (a == "--memcard-cache-kb" && more) g_run.memcard_cache_kb = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (a == "--memcard-image") g_run.memcard_image = true;
        else if (a == "--trace-iop") ps2::g_options.trace_iop_modules = true;
        else if (a == "--trace-iop-hle") ps2::g_options.trace_iop_hle = true;
        else if (a == "--frames-dir" && more) ps2::g_options.frames_dir = title_path(argv[++i]);
        else if (a == "--frame-every" && more) ps2::g_options.frame_every = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (a == "--present-every" && more) {
            g_run.present_every = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
            if (g_run.present_every == 0) g_run.present_every = 1;
        } else if (a == "--stack-kb" && more) g_run.stack_kb = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (a == "--press" && more) {
            ps2::Press press;
            if (!ps2::parse_press(argv[++i], press)) {
                WL_LOG_E(kTag, "--press %s: not frame:button[+button][:frames]", argv[i]);
                return false;
            }
            ps2::g_options.presses.push_back(press);
        } else if (a == "--axis" && more) {
            ps2::AxisPress press;
            if (!ps2::parse_axis(argv[++i], press)) {
                WL_LOG_E(kTag, "--axis %s: not understood", argv[i]);
                return false;
            }
            ps2::g_options.axis_presses.push_back(press);
        } else {
            WL_LOG_E(kTag, "option %s: unknown, or its value is missing", a.c_str());
            return false;
        }
    }
    return true;
}

// config.txt in the title's folder, then the loader's arguments (meta.xml's <arguments>)
bool load_options(int argc, char **argv) {
    static char text[kConfigMax], words[kConfigMax + 1024];
    static char *args[512];
    std::uint32_t count = 0;
    const std::string path = std::string(kTitleDir) + "/config.txt";
    WlPlatformFile *f = nullptr;
    if (wl_platform_fs_open(path.c_str(), WL_FILE_READ, &f) == WL_OK) {
        const std::uint64_t size = wl_platform_fs_size(f);
        WlResult r = size > kConfigMax ? WL_ERR_LIMIT : wl_platform_fs_read_at(f, 0, text, static_cast<std::uint32_t>(size));
        wl_platform_fs_close(f);
        if (r == WL_OK) r = wl_ps2_split_args(text, static_cast<std::size_t>(size), words, sizeof words, args, 512, &count);
        if (r != WL_OK) {
            WL_LOG_E(kTag, "%s: %s", path.c_str(), wl_result_name(r));
            return false;
        }
        WL_LOG_I(kTag, "%s: %u arguments", path.c_str(), static_cast<unsigned>(count));
    }
    if (!parse_options(static_cast<int>(count), args)) return false;
    return parse_options(argc > 1 ? argc - 1 : 0, argv + 1);
}

// ---- the disc and the program --------------------------------------------------------------

bool open_disc() {
    std::string path = g_run.disc_path;
    if (path.empty()) {
        path = std::string(kTitleDir) + "/disc.iso";
        if (!wl_platform_fs_exists(path.c_str())) path = std::string(kTitleDir) + "/disc";
    }
    const WlResult r = wl_ps2_disc_open(&g_disc, path.c_str());
    if (r != WL_OK) {
        WL_LOG_E(kTag, "disc %s (or its pieces .000, ...): %s", path.c_str(), wl_result_name(r));
        return false;
    }
    const std::uint64_t size = wl_ps2_disc_size(g_disc);
    WL_LOG_I(kTag, "disc %s: %llu bytes", path.c_str(), static_cast<unsigned long long>(size));
    return ps2::disc::open(path, size, [](std::uint64_t offset, void *out, std::size_t bytes) -> std::size_t {
        const std::uint64_t end = wl_ps2_disc_size(g_disc);
        if (offset >= end) return 0;
        if (bytes > end - offset) bytes = static_cast<std::size_t>(end - offset);
        return wl_ps2_disc_read(g_disc, offset, out, bytes) == WL_OK ? bytes : 0;
    });
}

bool read_disc_file(const std::string &name, std::uint32_t max, std::vector<std::uint8_t> &out) {
    const auto entry = ps2::disc::find(name);
    if (!entry || entry->directory) {
        WL_LOG_E(kTag, "the disc has no file %s", name.c_str());
        return false;
    }
    if (entry->size > max) {
        WL_LOG_E(kTag, "%s: %u bytes, more than the %u the runner reads", name.c_str(), static_cast<unsigned>(entry->size),
                 static_cast<unsigned>(max));
        return false;
    }
    const std::uint32_t sectors = (entry->size + ps2::disc::kSector - 1) / ps2::disc::kSector;
    out.resize(static_cast<std::size_t>(sectors) * ps2::disc::kSector);
    if (!ps2::disc::read(entry->sector, sectors, out.data())) {
        WL_LOG_E(kTag, "%s: the disc's read failed", name.c_str());
        return false;
    }
    out.resize(entry->size);
    return true;
}

// The program SYSTEM.CNF names (or --elf), loaded into the guest's RAM; `boot` gets its argv[0].
bool load_program(std::uint32_t &entry, std::string &boot) {
    std::string name = g_run.elf_name;
    boot = g_run.elf_name;
    if (name.empty()) {
        std::vector<std::uint8_t> cnf;
        if (!read_disc_file("SYSTEM.CNF", kCnfMax, cnf)) return false;
        char program[128], line[160];
        const WlResult r = wl_ps2_cnf_boot2(reinterpret_cast<const char *>(cnf.data()), cnf.size(), program, sizeof program,
                                            line, sizeof line);
        if (r != WL_OK) {
            WL_LOG_E(kTag, "SYSTEM.CNF: no usable BOOT2 line (%s)", wl_result_name(r));
            return false;
        }
        name = program;
        boot = line;
    }
    std::vector<std::uint8_t> elf;
    if (!read_disc_file(name, kElfMax, elf)) return false;
    if (!ps2::load_elf(elf.data(), elf.size(), entry)) {
        WL_LOG_E(kTag, "%s: not an executable the runtime can load", name.c_str());
        return false;
    }
    WL_LOG_I(kTag, "program %s (%u bytes), entry %08x, argv[0] %s", name.c_str(), static_cast<unsigned>(elf.size()),
             static_cast<unsigned>(entry), boot.c_str());
    return true;
}

// ---- each vblank: the frame out, the controllers in ------------------------------------------

void on_vblank() {
    const std::uint32_t n = g_vblanks.load(std::memory_order_relaxed) + 1;
    g_vblanks.store(n, std::memory_order_relaxed);
    // every 300 vblanks (5 s of the PS2's time) a line: how far and how fast (the guest's frames per
    // wall-clock second), and proof of life for a log watcher
    static std::uint64_t mark_ms = 0;
    static std::uint32_t mark_vblank = 0;
    if (n % 300 == 0) {
        const std::uint64_t now = wl_platform_time_ms();
        const std::uint64_t ms = mark_ms != 0 ? now - mark_ms : 0;
        WL_LOG_I(kTag, "vblank %u: %u frames shown, %u.%u vblanks a second, EE pc %08x", static_cast<unsigned>(n),
                 static_cast<unsigned>(g_presented.load(std::memory_order_relaxed)),
                 ms ? static_cast<unsigned>((n - mark_vblank) * 1000ull / ms) : 0u,
                 ms ? static_cast<unsigned>((n - mark_vblank) * 10000ull / ms % 10) : 0u,
                 static_cast<unsigned>(ps2::g_cpu.pc));
        mark_ms = now;
        mark_vblank = n;
    }
    if (n % g_run.present_every == 0) {
        std::uint32_t w = 0, h = 0;
        if (ps2::display_frame(g_frame, w, h) && w > 0 && h > 0 && g_frame.size() >= static_cast<std::size_t>(w) * h) {
            wl_ps2_video_present(g_frame.data(), static_cast<int>(w), static_cast<int>(h), static_cast<int>(w));
            g_presented.fetch_add(1, std::memory_order_relaxed);
        }
    }
    static WlRawInput raw;
    wl_platform_input_poll(&raw);
    const bool scripted = ps2::frame_count() <= g_scripted_until;
    for (std::uint32_t port = 0; port < 2; ++port) {
        WlPs2Pad pad;
        wl_ps2_pad_map(&raw, port, &pad);
        if (pad.home) {
            WL_LOG_I(kTag, "HOME: leaving at vblank %u", static_cast<unsigned>(n));
            wl_platform_exit(WL_EXIT_LOADER);
        }
        if (port == 1) {
            static bool connected = false;
            if (pad.connected != connected) ps2::set_pad_connected(1, pad.connected);
            connected = pad.connected;
            if (!connected) continue;
        } else if (scripted) {
            continue; // (the play script's presses hold port 0)
        }
        ps2::set_pad_buttons(pad.buttons, static_cast<int>(port));
        for (int a = 0; a < 4; ++a) ps2::set_pad_axis(a, pad.axes[a], static_cast<int>(port));
    }
}

// ---- the stall and freeze lines (the system watch's thread, once a second) --------------------

void watch_tick(void *) {
    static std::uint32_t seen_vblanks, seen_frames;
    static std::uint64_t vblank_ms, frame_ms;
    static bool stall_said, freeze_said, started;
    const std::uint64_t now = wl_platform_time_ms();
    const std::uint32_t v = g_vblanks.load(std::memory_order_relaxed), f = g_presented.load(std::memory_order_relaxed);
    if (!started) {
        started = true;
        vblank_ms = frame_ms = now;
    }
    if (v != seen_vblanks) {
        seen_vblanks = v;
        vblank_ms = now;
        stall_said = false;
    }
    if (f != seen_frames) {
        seen_frames = f;
        frame_ms = now;
        freeze_said = false;
    }
    // (the EE's pc read from another thread: a diagnostic, a word that may be a moment old)
    const unsigned pc = static_cast<unsigned>(ps2::g_cpu.pc);
    if (!stall_said && now - vblank_ms >= kStallMs) {
        stall_said = true;
        WL_LOG_E(kTag, "stall: no scheduling for %u s (no vblank since %u; %u frames shown; EE pc %08x)",
                 static_cast<unsigned>(kStallMs / 1000), static_cast<unsigned>(v), static_cast<unsigned>(f), pc);
        wl_mem_census_log(kTag, true);
        wl_platform_log_flush();
    }
    if (!freeze_said && now - frame_ms >= kFreezeMs) {
        freeze_said = true;
        WL_LOG_E(kTag, "freeze: no new frame for %u s (%u frames shown; vblank %u; EE pc %08x)",
                 static_cast<unsigned>(kFreezeMs / 1000), static_cast<unsigned>(f), static_cast<unsigned>(v), pc);
        wl_platform_log_flush();
    }
}

// ---- the platform -----------------------------------------------------------------------------

WlResult mem_init() {
    // wl_mem takes only what its heaps need, as xbox/runtime/boot.c's: the GX FIFO (for the video)
    // and the stacks of the platform's threads; the rest stays malloc's (the runtime's vectors,
    // the emulation's stack), and MEM2 above the guest's memories is where malloc spills.
    static WlMemTagDef tags[WL_TAG_BUILTIN_COUNT];
    std::memcpy(tags, wl_mem_builtin_tags(), sizeof tags);
    tags[WL_TAG_STACK].budget = 96u << 10;
    // the video draws one textured quad a frame: a small FIFO
    tags[WL_TAG_GXFIFO].budget = 256u << 10;
    tags[WL_TAG_HOT].budget = 0;
    tags[WL_TAG_AUDIO].budget = 48u << 10;
    tags[WL_TAG_NET].budget = 0;
    // the video's frame texture (640x448 RGB565, 573 KB), in MEM2 above the guest's memories
    tags[WL_TAG_ASSET].budget = 1u << 20;
    tags[WL_TAG_AUDIO_BANK].budget = 0;
    tags[WL_TAG_IO].budget = 0;
    WlMemConfig cfg;
    wl_mem_config_default(&cfg);
    cfg.tags = tags;
    cfg.tag_count = WL_TAG_BUILTIN_COUNT;
    cfg.frame_arena_size = 0;
    cfg.scene_stack_size = 0;
    cfg.claim[WL_MEM1] = WL_MEM_CLAIM_NEEDED;
    cfg.claim[WL_MEM2] = WL_MEM_CLAIM_NEEDED;
    // the title's code and data fill most of MEM1 (Tekken 5: 21 MB of 24), so the platform's 4 MB
    // floor under wl_mem's claim does not fit; the claim takes the top of what is left (its budgets,
    // under 0.5 MB) and the rest stays libogc's (the XFBs, libc; malloc spills into MEM2)
    (void)wl_platform_mem1_leave(1u << 20);
    return wl_mem_init(&cfg);
}

// An exception nothing catches (a std::bad_alloc from a huge request, a std::length_error) ends the
// program through std::terminate: say which, with the log flushed, before abort does.
[[noreturn]] void on_terminate() {
    const char *what = "no exception";
    try {
        if (const std::exception_ptr e = std::current_exception()) std::rethrow_exception(e);
    } catch (const std::exception &e) {
        what = e.what();
    } catch (...) {
        what = "an exception of another type";
    }
    WL_LOG_E(kTag, "terminate: %s (EE pc %08x)", what, static_cast<unsigned>(ps2::g_cpu.pc));
    wl_platform_log_flush();
    std::abort();
}

void *emulate(void *arg) {
    *static_cast<int *>(arg) = ps2::run();
    return nullptr;
}

} // namespace

int main(int argc, char **argv) {
#if defined(__wii__)
    // the guest's memories first: MEM2's bottom, before wl_mem or malloc can take any of it
    const WlResult placed = wl_ps2_guest_mem_place();
#else
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <folder standing for the SD card> [ps2run's options...]\n", argv[0]);
        return 2;
    }
    wl_host_fs_set_root(WL_DEVICE_SD, argv[1]);
    --argc;
    ++argv; // (the options follow, as the loader's do on the console)
#endif
    const WlResult mem = mem_init();
    wl_platform_fs_mount(WL_DEVICE_SD);
    wl_platform_log_init((std::string(kTitleDir) + "/logs").c_str());
    wl_platform_crash_report_install();
    std::set_terminate(on_terminate);
#if defined(__wii__)
    wl_ps2_stdio_to_log();
#endif
    WL_LOG_I(kTag, "title %s, folder %s", WL_PS2_TITLE_NAME, kTitleDir);
#if defined(__wii__)
    if (placed != WL_OK) {
        fail("MEM2: the guest's memories (38 MB at 0x90100000) could not be reserved");
    }
    WL_LOG_I(kTag, "guest memory: MEM2 %08x-%08x (EE %08x, GS %08x, IOP %08x, scratchpad %08x)",
             static_cast<unsigned>(WL_PS2_MEM2_BASE), static_cast<unsigned>(WL_PS2_MEM2_END),
             static_cast<unsigned>(WL_PS2_EE_RAM_AT), static_cast<unsigned>(WL_PS2_GS_VRAM_AT),
             static_cast<unsigned>(WL_PS2_IOP_RAM_AT), static_cast<unsigned>(WL_PS2_SPR_AT));
#endif
    if (mem != WL_OK) WL_LOG_E(kTag, "wl_mem_init: %s", wl_result_name(mem));
    if (wl_platform_system_watch_start(1000, watch_tick, nullptr) != WL_OK) {
        WL_LOG_W(kTag, "the system watch did not start: no reset and power buttons, no stall or freeze lines");
    }

    ps2::g_options.memcard_path = std::string(kTitleDir) + "/memcard.ps2";
    if (!load_options(argc, argv)) fail("the options are not understood (config.txt or the loader's arguments)");
    // switch file `gsgeneral` in the title's folder: every pixel through the GS's general path (patch 0130's
    // fast paths off; they draw the same bytes, faster)
    if (wl_platform_fs_exists((std::string(kTitleDir) + "/gsgeneral").c_str())) {
        ps2::gs::raster::set_fast(false);
        WL_LOG_I(kTag, "switch gsgeneral: the GS's fast paths off");
    }
    // switch file `vuinterp`: every VU1 program interpreted, none of vurecomp's compiled ones (the runtime's PS2_VU_INTERPRET)
    if (wl_platform_fs_exists((std::string(kTitleDir) + "/vuinterp").c_str()) && setenv("PS2_VU_INTERPRET", "1", 1) == 0) WL_LOG_I(kTag, "switch vuinterp: VU1 interpreted");
    // --memcard none: slot 1 empty. Else the card stays in its file behind a cache (memcard_source.hpp,
    // patch 0084), not as the runtime's 8.6 MB image in the heap; --memcard-image keeps the image.
    if (ps2::g_options.memcard_path == "none" || ps2::g_options.memcard_path == kTitleDir + std::string("/none")) {
        ps2::g_options.memcard_path.clear();
        WL_LOG_I(kTag, "memory card: none (slot 1 empty)");
    } else if (g_run.memcard_image) {
        WL_LOG_I(kTag, "memory card: %s, its whole image in the heap", ps2::g_options.memcard_path.c_str());
    } else {
        wl_ps2_memcard_use(g_run.memcard_cache_kb * 1024u);
    }
    for (const ps2::Press &p : ps2::g_options.presses) g_scripted_until = std::max<std::uint64_t>(g_scripted_until, p.frame + p.frames);
    for (const ps2::AxisPress &p : ps2::g_options.axis_presses) g_scripted_until = std::max<std::uint64_t>(g_scripted_until, p.frame + p.frames);

    if (!open_disc()) fail("no disc image in the title's folder (disc.iso, or disc.000, disc.001, ...)");
    register_generated_code();
    register_generated_vu();
    std::uint32_t entry = 0;
    std::string boot;
    if (!load_program(entry, boot)) fail("the disc's program could not be loaded");

    if (wl_ps2_video_init() != WL_OK) WL_LOG_W(kTag, "the video did not start");
    wl_platform_input_init();
    wl_ps2_audio_attach(kTitleDir); // ps2/host/audio: the SPU2 to the speakers (switch file noaudio)
    ps2::g_options.on_vblank = on_vblank;
    wl_ps2_profile_start((std::string(kTitleDir) + "/profile").c_str()); // switch file `profile`: the time per component
    std::vector<std::string> args{boot};
    args.insert(args.end(), g_run.guest_args.begin(), g_run.guest_args.end());
    ps2::boot(entry, args);
    // ---- the save state (ps2/docs/practice-state.md): the runtime logs its frame and version
    if (!g_run.state_path.empty()) {
        WL_LOG_I(kTag, "loading the state %s", g_run.state_path.c_str());
        if (!ps2::load_state(g_run.state_path)) fail("the save state could not be loaded (its version, or the file: see the log)");
        WL_LOG_I(kTag, "the state is loaded: frame %llu", static_cast<unsigned long long>(ps2::frame_count()));
    }
    if (g_run.run_frames) ps2::g_options.max_frames = ps2::frame_count() + g_run.run_frames;
    wl_mem_census_log(kTag, true);

    // the emulation on a stack of its own (libogc's main thread has 128 KB): the generated code
    // calls itself up to ps2::kMaxDepth deep
    const std::size_t stack_size = (static_cast<std::size_t>(g_run.stack_kb) << 10) & ~static_cast<std::size_t>(31);
    void *stack = std::aligned_alloc(32, stack_size);
    if (stack == nullptr) fail("no memory for the emulation's stack");
    int result = 0;
    const WlResult ran = wl_platform_run_on_stack(emulate, &result, stack, stack_size, nullptr);
    WL_LOG_I(kTag, "the emulation stopped (%s, %d) at frame %llu: %s; its stack: %u of %u KB used",
             wl_result_name(ran), result, static_cast<unsigned long long>(ps2::frame_count()), ps2::halt_reason().c_str(),
             static_cast<unsigned>(wl_platform_stack_used(stack, stack_size) >> 10), static_cast<unsigned>(stack_size >> 10));
    wl_mem_census_log(kTag, true);
#if defined(__wii__)
    wl_platform_exit(WL_EXIT_LOADER);
#else
    wl_platform_log_flush();
    std::free(stack);
    return result;
#endif
}

#if defined(__wii__)
// A request malloc cannot meet is logged with its size and caller (addr2line on the .elf names it)
// before std::bad_alloc: the Wii's 88 MB end requests a host never notices.
void *operator new(std::size_t size) {
    if (void *p = std::malloc(size != 0 ? size : 1)) return p;
    WL_LOG_E("ps2wii", "operator new: %zu bytes refused, called from %p", size, __builtin_return_address(0));
    wl_platform_log_flush();
    throw std::bad_alloc();
}
void *operator new[](std::size_t size) { return operator new(size); }
void operator delete(void *p) noexcept { std::free(p); }
void operator delete[](void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete[](void *p, std::size_t) noexcept { std::free(p); }
#endif
