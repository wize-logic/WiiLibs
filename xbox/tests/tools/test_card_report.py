#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for xbox/tools/card_report.py on a synthetic card run: the categories, the .debug_aranges reader,
the log's times, the run's summary (loads, GPU timeouts and hangs, the frame rate by step) and a
profile window's page (categories, guest functions, the hw lines of the window), the profile taken
from a file or from the log, and the command line over a small ELF built here."""

import io
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))  
import card_report  # noqa: E402
import wl_profile  # noqa: E402

TB = 60_750_000

# guest code 1000.., the runtime's draw path 2000.., texture conversion 3000.., the idle loop 4000..,
# a recomp call helper 5000.., the kernel 6000..
SYMBOLS = [(0x1000, 0x100, "sub_00011000"), (0x1100, 0x100, "sub_00022000"), (0x2000, 0x100, "backend_draw"),
           (0x3000, 0x100, "convert_texture"), (0x4000, 0x100, "KThreadIdleMain"),
           (0x5000, 0x100, "recomp_icall_to"), (0x6000, 0x100, "ke_wait")]
UNITS = {0x1000: "/t/halo_recomp/tu/recomp_tu_03.c", 0x1100: "/t/halo_recomp/tu/recomp_tu_04.c",
         0x2000: "/w/xbox/gpu/nv2a_gx.c", 0x3000: "/w/xbox/gpu/nv2a_texcache.c", 0x4000: "/w/xbox/kernel/ke.c",
         0x5000: "/w/xbox/runtime/thunk.c", 0x6000: "/w/xbox/kernel/ke_wait.c"}


def cats():
    return card_report.Categorizer(wl_profile.Symbols(SYMBOLS), UNITS.get)


def sample(tick, thread, pc, lr, *callers):
    return "WLPS " + " ".join(f"{word:x}" for word in (tick, thread, pc, lr, *callers))


def profile_lines(note, prefix=""):
    """10 samples: 4 idle, 3 in the draw path under sub_00011000, 2 texture conversion under the draw path
    under sub_00022000, 1 in sub_00011000 itself."""
    out = [prefix + f"WLPROF 1 hz=250 tbhz={TB} depth=10 samples=10 total=10 dropped=0 thread=0 note={note}"]
    t = 0
    for _ in range(4):
        out.append(prefix + sample(t, 0x80aa, 0x4010, 0x4020)); t += TB // 250
    for _ in range(3):
        out.append(prefix + sample(t, 0x80bb, 0x2010, 0x1050, 0x1060)); t += TB // 250
    for _ in range(2):
        out.append(prefix + sample(t, 0x80bb, 0x3010, 0x2050, 0x2060, 0x1150)); t += TB // 250
    out.append(prefix + sample(t, 0x80bb, 0x1010, 0x1020))
    return out


def log_lines(with_dump_in_log=False):
    lines = [
        "[I][play] test_input: script sd:/xbox/halo/play/bundle.txt, 6 steps",
        "[I][play] test_input: line 1 (0.0 s): load levels\\a10\\a10 normal",
        "[I][xbirq] status: KeTickCount 10000 ms, host clock 10000 ms",
        "[I][play] test_input: in a game (tick 0)",
        "[I][play] test_input: line 2 (1.0 s): do profile a10 airlock",
        "[I][profile] sampling 250 Hz for 12 s, 10 callers, 600 KB: uptime 12 s a10 airlock",
        "[I][hw] block 1: 10 frames, frame 100.00 ms (worst 120.00 ms), cpu waits: gpu 5.00 ms display 0.00 ms"
        " | gpu done at 40.00 ms",
        "[I][hw] cpu: ipc 0.40 | L1D miss/ki 7 stall 0.0% load 15.0% | L2 miss/kc 2 hit/kc 3 castout/kc 0",
        "[I][hw] gp: xf wait-in 10.0% wait-out - | ras busy 3.0%",
        "[I][hw] verdict: CPU-bound (gp starved: xf wait-in 10.0%); cpu: pipeline stalls (ipc 0.40)",
        "[E][GX] GPU did not reach token 7 within 250000 us",
        "[E][GX] GPU did not reach token 8 within 250000 us",
        "[I][hw] block 2: 10 frames, frame 60.00 ms (worst 70.00 ms), cpu waits: gpu 1.00 ms display 0.00 ms"
        " | gpu done at 30.00 ms",
        "[I][hw] cpu: ipc 0.60 | L1D miss/ki 9 stall 0.0% load 17.0% | L2 miss/kc - hit/kc - castout/kc -",
        "[I][hw] gp: xf wait-in 20.0% wait-out 4.0% | ras busy 5.0%",
        "[I][hw] verdict: CPU-bound (gp starved: xf wait-in 20.0%); cpu: pipeline stalls (ipc 0.60)",
        "[I][halo] pacing (sleep): 20 frames, 10.0 fps; per frame 100 ms working",
        "[I][xbirq] status: KeTickCount 20000 ms, host clock 20000 ms",
        "[I][xbgpu] status: textures put off 3 times in 2 frames (1 in a row at most; 0 made while GX drew)",
        "[I][profile] 3000 samples in 12000 ms (0 dropped)",
        "[I][profile] sd:/xbox/halo/profile1.txt: WL_OK",
    ]
    if with_dump_in_log:
        lines += profile_lines("uptime 12 s a10 airlock", "[I][profile] ")
    lines += [
        "[E][GXHANG] the GPU has read no command for 10 s with work in its FIFO: a GPU hang",
        "[E][GXHANG] frames ended 9, in a frame yes; token sent 9, the GPU's token 8",
        "[E][GXHANG]   T 1 2 @3  texture (address, size)",
        "[W][xbthread] interrupts held off for 12000 ms: thread 4 (guest4) keeps the guest lock",
    ]
    lines += profile_lines("the holder of the guest lock while interrupts are held off", "[W][xbthread] ")
    lines += [
        "[I][xbirq] status: KeTickCount 30000 ms, host clock 30000 ms",
        "[I][system] leaving (loader)",
    ]
    return lines


class CategoryTests(unittest.TestCase):
    def test_names_come_before_files(self):
        self.assertEqual(card_report.category_of("sub_000BD420", None), card_report.GUEST)
        self.assertEqual(card_report.category_of("KThreadIdleMain", "/w/xbox/kernel/ke.c"), card_report.IDLE)
        self.assertEqual(card_report.category_of("thunk_dispatch", "/w/xbox/runtime/thunk.c"), "kernel and threads")
        self.assertEqual(card_report.category_of("wl_platform_time_us", "/w/wl/platform/wii/fs_wii.c"),
                         "clock reads")
        self.assertEqual(card_report.category_of("program_cfc6f3a4_fused_15", None),
                         "draw: vertex programs (vsh forms)")

    def test_files(self):
        self.assertEqual(card_report.category_of("vertices_make", "/a/xbox/gpu/nv2a_gx.c"),
                         "draw: GX backend (nv2a_gx, gx_*)")
        self.assertEqual(card_report.category_of("tex_get", "/a/xbox/gpu/nv2a_texcache.c"),
                         "textures (cache, conversion)")
        self.assertEqual(card_report.category_of("page_in", "/a/xbox/runtime/paging.c"), "paging and page faults")
        self.assertEqual(card_report.category_of("voice_frame", "/a/xbox/apu/apu_vp.c"), "audio")
        self.assertEqual(card_report.category_of("x", "C:\\a\\wl\\xboxkrnl\\ke.c"), "kernel and threads")
        self.assertEqual(card_report.category_of("mystery", None), card_report.OTHER)
        self.assertEqual(card_report.category_of(wl_profile.UNKNOWN, None), card_report.UNKNOWN_CAT)

    def test_aranges(self):
        # two units, big-endian: one range in the first, two in the second
        def unit(offset, ranges):
            body = struct.pack(">HIBB", 2, offset, 4, 0) + b"\0" * 4
            for start, length in ranges + [(0, 0)]:
                body += struct.pack(">II", start, length)
            return struct.pack(">I", len(body)) + body
        data = unit(0, [(0x1000, 0x10)]) + unit(0x40, [(0x2000, 0x20), (0x3000, 0x8)])
        self.assertEqual(card_report._parse_aranges(data, True),
                         [(0x1000, 0x10, 0), (0x2000, 0x20, 0x40), (0x3000, 0x8, 0x40)])
        units = card_report.UnitMap([(0x2000, 0x20, "b.c"), (0x1000, 0x10, "a.c")])
        self.assertEqual(units.lookup(0x100f), "a.c")
        self.assertIsNone(units.lookup(0x1010))
        self.assertEqual(units.lookup(0x2000), "b.c")
        self.assertIsNone(units.lookup(0x10))


class TimeTests(unittest.TestCase):
    def test_the_frame_clock_spreads_lines_between_the_status_lines(self):
        lines = ["[I][xbirq] status: KeTickCount 10000 ms, host clock 10000 ms",
                 "[I][hw] block 1: 10 frames, frame 200.00 ms (worst 1 ms)",
                 "x",
                 "[I][hw] block 2: 40 frames, frame 200.00 ms (worst 1 ms)",
                 "[I][xbirq] status: KeTickCount 20000 ms, host clock 20000 ms",
                 "after"]
        times = card_report.place_times(lines)
        self.assertAlmostEqual(times[0], 10.0)
        self.assertAlmostEqual(times[1], 12.0)  # (10 frames of 200 ms after the status line)
        self.assertAlmostEqual(times[3], 20.0)
        self.assertAlmostEqual(times[4], 20.0)
        self.assertGreater(times[5], 20.0)

    def test_without_frames_the_lines_are_spread_evenly(self):
        lines = ["a", "[I][xbirq] status: KeTickCount 10000 ms, host clock 10000 ms", "b", "c",
                 "[I][xbirq] status: KeTickCount 13000 ms, host clock 13000 ms"]
        times = card_report.place_times(lines)
        self.assertAlmostEqual(times[0], 0.0)
        self.assertAlmostEqual(times[2], 11.0)
        self.assertAlmostEqual(times[3], 12.0)

    def test_no_status_lines_no_times(self):
        self.assertEqual(card_report.place_times(["a", "b"]), [None, None])


class ReportTests(unittest.TestCase):
    def page(self, with_dump_in_log=False, files=None):
        run = card_report.build_run(log_lines(with_dump_in_log), files or [])
        return run, "\n".join(card_report.report(run, cats(), "log-01.log"))

    def test_the_run_summary(self):
        _, text = self.page(files=[("profile1.txt", wl_profile.parse_dump(profile_lines("uptime 12 s a10 airlock")))])
        self.assertIn("script sd:/xbox/halo/play/bundle.txt (6 steps)", text)
        self.assertRegex(text, r"levels\\a10\\a10 normal\s+step at\s+[\d.]+ s, in a game at\s+[\d.]+ s:")
        self.assertIn("GPU token timeouts: 2 in 1 bursts", text)
        self.assertIn("(tokens 7-8)", text)
        self.assertIn("GPU hangs: 1", text)
        self.assertIn("frames ended 9", text)
        self.assertNotIn("texture (address", text)
        self.assertIn("interrupts held off 1", text)
        self.assertRegex(text, r"20\s+2\.0\s+10\.0 .*do profile a10 airlock")
        self.assertIn("leaving (loader)", text)

    def test_the_title_tag(self):
        # the pacing lines under the title's tag: any tag by default, the log's "title:" line's, or --title-tag's
        lines = log_lines(False)
        self.assertEqual(card_report.title_tag_of(lines), None)
        self.assertEqual(card_report.title_tag_of(["[I][xbboot] title: halo"] + lines), "halo")
        try:
            card_report.set_title_tag("other")
            text = "\n".join(card_report.report(card_report.build_run(lines, []), cats(), "log-01.log"))
            self.assertNotIn("frame rate by script step", text)
            card_report.set_title_tag("halo")
            text = "\n".join(card_report.report(card_report.build_run(lines, []), cats(), "log-01.log"))
            self.assertIn("frame rate by script step", text)
        finally:
            card_report.set_title_tag(None)

    def test_a_window_from_its_file(self):
        run, text = self.page(files=[("x/profile1.txt", wl_profile.parse_dump(profile_lines("uptime 12 s a10 airlock")))])
        window = run.windows[0]
        self.assertEqual(window.note, "uptime 12 s a10 airlock")
        self.assertEqual(window.source, "profile1.txt")
        self.assertIn("10 samples, 6 not idle (60.0%)", text)
        # self: idle 4, draw 3, textures 2, guest 1; inclusive: guest 6, draw 5
        self.assertRegex(text, r"guest code\s+10\.0%\s+60\.0%\s+16\.7%")
        self.assertRegex(text, r"draw: GX backend \(nv2a_gx, gx_\*\)\s+30\.0%\s+50\.0%\s+50\.0%")
        self.assertRegex(text, r"textures \(cache, conversion\)\s+20\.0%\s+20\.0%")
        self.assertRegex(text, r"idle \(KThreadIdleMain\)\s+40\.0%\s+40\.0%\s+-")
        # guest functions: sub_00011000 4 (1 self + 3 under it), sub_00022000 2 (none self)
        self.assertRegex(text, r"sub_00011000\s+10\.0%\s+40\.0%\s+40\.0%")
        self.assertRegex(text, r"sub_00022000\s+0\.0%\s+20\.0%\s+20\.0%")
        # the hw lines: means, the ipc's range, a figure missing in one line, the verdicts counted
        self.assertIn("hw: 2 blocks (1-2)", text)
        self.assertIn("frame 80 [60-100] ms", text)
        self.assertIn("cpu: ipc 0.5 [0.4-0.6] | L1D miss/ki 8 stall 0% load 16% | L2 miss/kc 2 hit/kc 3", text)
        self.assertIn("gp: xf wait-in 15% [10-20] wait-out 4% | ras busy 4%", text)
        self.assertIn("verdict x2: CPU-bound; cpu: pipeline stalls", text)
        self.assertIn("pacing (sleep): 20 frames", text)
        self.assertIn("textures put off 3 times", text)
        self.assertIn("GPU token timeouts in the window: 2", text)
        # the freeze watch's profile is the guards', not a window
        self.assertEqual(len(run.windows), 1)
        self.assertIn("1 x \"the holder of the guest lock", text)

    def test_a_window_from_the_log(self):
        run, text = self.page(with_dump_in_log=True)
        self.assertEqual(len(run.windows), 1)
        self.assertTrue(run.windows[0].source.startswith("the log, line"))
        self.assertIn("10 samples, 6 not idle", text)
        self.assertEqual(len(run.watch_profiles), 1)

    def test_a_window_without_samples_and_a_span(self):
        run, text = self.page()
        self.assertIn("no samples for this window", text)
        card_report.add_span(run, 10.0, 30.0)
        self.assertEqual(run.windows[-1].note, "span 10-30 s")
        text = "\n".join(card_report.report(run, cats(), "log-01.log"))
        self.assertEqual(text.count("hw: 2 blocks (1-2)"), 2)

    def test_a_file_with_no_window_is_reported_alone(self):
        stray = wl_profile.parse_dump(profile_lines("uptime 99 s"))
        run, text = self.page(files=[("profile7.txt", stray)])
        self.assertEqual(len(run.windows), 2)
        self.assertIn("-- window \"uptime 99 s\" (not in the log", text)


C_SOURCE = """
int sub_00011000(int x) { return x * 3 + 1; }
int caller_work(int x) { return sub_00011000(x) + 2; }
"""


@unittest.skipUnless(shutil.which("cc"), "no C compiler")
class ElfTests(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        folder = Path(self.dir.name) / "xbox" / "gpu"
        folder.mkdir(parents=True)
        source = folder / "nv2a_gx.c"
        source.write_text(C_SOURCE)
        self.elf = Path(self.dir.name) / "fixture.elf"
        subprocess.run(["cc", "-O1", "-g", "-gdwarf-4", "-fno-inline", "-nostdlib", "-static",
                        "-Wl,-e,caller_work", "-o", str(self.elf), str(source)], check=True)
        try:
            import elftools  # noqa: F401
        except ImportError:
            self.skipTest("no pyelftools")

    def test_the_command_line_end_to_end(self):
        symbols = wl_profile.Symbols.from_elf(str(self.elf))
        guest = symbols.starts[symbols.names.index("sub_00011000")]
        caller = symbols.starts[symbols.names.index("caller_work")]
        units = card_report.UnitMap.from_elf(str(self.elf))
        log = Path(self.dir.name) / "log-01.log"
        log.write_text("\n".join([
            "[I][xbirq] status: KeTickCount 10000 ms, host clock 10000 ms",
            "[I][profile] sampling 250 Hz for 1 s, 4 callers, 1 KB: uptime 10 s fixture",
            "[I][profile] 2 samples in 1000 ms (0 dropped)",
            "[I][profile] sd:/xbox/halo/profile1.txt: WL_OK",
            "[I][xbirq] status: KeTickCount 20000 ms, host clock 20000 ms",
        ]) + "\n")
        dump = Path(self.dir.name) / "profile1.txt"
        dump.write_text("\n".join([
            "WLPROF 1 hz=250 tbhz=60750000 depth=4 samples=2 total=2 dropped=0 thread=0 note=uptime 10 s fixture",
            sample(0, 7, guest + 1, caller + 4), sample(TB // 250, 7, caller + 1, 0),
        ]) + "\n")
        out = io.StringIO()
        saved = sys.stdout
        sys.stdout = out
        try:
            code = card_report.main([str(self.elf), str(log), str(dump), "--functions", "draw"])
        finally:
            sys.stdout = saved
        text = out.getvalue()
        self.assertEqual(code, 0)
        self.assertIn("-- window \"uptime 10 s fixture\"", text)
        self.assertRegex(text, r"guest code\s+50\.0%\s+50\.0%")
        if units.lookup(caller) is None:
            self.skipTest("the compiler wrote no .debug_aranges")
        self.assertTrue(units.lookup(caller).endswith("nv2a_gx.c"))
        self.assertRegex(text, r"draw: GX backend \(nv2a_gx, gx_\*\)\s+50\.0%\s+100\.0%")
        self.assertRegex(text, r"caller_work\s+draw: GX backend")


if __name__ == "__main__":
    unittest.main()
