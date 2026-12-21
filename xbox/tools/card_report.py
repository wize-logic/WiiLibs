#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""One page for a card run: what a recompiled title's log and its profiles say, read together.

    card_report.py title.elf log-01.log profile1.txt profile2.txt profile3.txt
    card_report.py title.elf log-01.log                # profiles dumped into the log (profile.txt `log 1`)
    card_report.py title.elf log-01.log --title-tag halo   # the title plugin's log tag (pacing lines)

The page has the run's summary and then one section for each profile window:
- the run: the play script, the loads (the `load` step to "in a game"), the GPU's token timeouts in
  bursts and its hangs, the guard lines (held-off interrupts, freezes, stalls, crashes), and the
  frame rate of each script step from the title plugin's pacing lines ("[<tag>] pacing (sleep): ...": the
  tag is --title-tag, else the log's "[xbboot] title: <name>" line, else any; Halo's plugin logs them);
- each window (a `do profile <note>` step or profile.txt's `after`; the log's "[I][profile]
  sampling ...: <note>" line to its "N samples in M ms"): the samples by category, self (the
  interrupted function's) and inclusive (anywhere on the stack), the hottest guest functions
  (self, self plus the runtime they called, inclusive), and beside them the "[I][hw]" counter lines,
  the pacing lines and the texture status lines that the log wrote during the window.

A category comes from the function's name (CATEGORY_BY_NAME) or else from the source file of its
compilation unit (CATEGORY_BY_FILE; the ELF's .debug_aranges and each unit's name). The log has no
time stamps: a line's time is placed between the status lines that carry the uptime every 10 s
("KeTickCount N ms, host clock N ms"), spread by the frame times of the "[I][hw] block" lines (or
of the pacing lines) between them, so a time is good to about a second where frames were counted.
"""

from __future__ import annotations

import argparse
import bisect
import os
import re
import statistics
import struct
import sys
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))  
import wl_profile  # noqa: E402

# ---- categories --------------------------------------------------------------------------------

GUEST = "guest code"
IDLE = "idle (KThreadIdleMain)"
OTHER = "runtime, other"
UNKNOWN_CAT = "unknown address"

# (first match wins; checked before the file)
CATEGORY_BY_NAME: list[tuple[str, str]] = [
    (r"^KThreadIdleMain$", IDLE),
    (r"^sub_[0-9A-Fa-f]{8}$", GUEST),
    (r"^thunk_dispatch$", "kernel and threads"),  # (the kernel imports' dispatch, thunk.c)
    (r"^(wl_platform_time_|wl_xb_time_|__SYS_GetSystemTime|gettime|gettick)", "clock reads"),
    (r"^(wl_xb_ea_|wl_xb_dsi)", "paging and page faults"),  # (guest addresses made and the DSI handler)
    (r"^(lookup_miss|recomp_|wl_xb_lookup|wl_xb_call_guest|wl_xb_icall|yield_if_due|wl_xb_yield)",
     "recomp calls (dispatch, push, lookup, yield)"),
    (r"^program_[0-9a-fA-F]+|_fused_\d+$", "draw: vertex programs (vsh forms)"),
    (r"^(wl_memfast_|memcpy|memmove|memset|__memcpy|__memset|bzero)", "memory copies"),
    (r"^(GX_|__GX|GXDraw|__gx)", "libogc GX (waits, setup)"),
    (r"^(__ipc|IOS_|__ios|EXI_|__exi|SDCARD|__sd|sdgecko|__io_|fat|_FAT|__fat|ISFS)", "card and IOS I/O"),
    (r"^(LWP_|__lwp|_cpu_|__sys|SYS_|__syscall|_thread|__thread|__libc_lock|__MaskIrq|__UnmaskIrq|IRQ_|__irq|"
     r"_irq|__exception|__lwp_|__timesystem|__SYS|PPC|DC[A-Z]|IC[A-Z]|L2[A-Z]|__decrementer|_V_|__VI|VIDEO_|"
     r"__dsp|DSP_|AUDIO_|__AI|AI_|ARQ|AR_)", "libogc (threads, irqs, caches, video)"),
    (r"^(wl_profile|profile_|wl_hwcount|hwcount_|sample_tick)", "diagnostics (profiler, counters)"),
]

# (path pattern, searched in the unit's source path with '/' separators; first match wins)
CATEGORY_BY_FILE: list[tuple[str, str]] = [
    (r"/recomp_tu_[^/]*\.c$|/[A-Za-z0-9_]+_recomp/tu/|/recomp/.*_tu", GUEST),
    (r"/vsh/vsh_natives\.c$|/vsh_natives", "draw: vertex programs (vsh forms)"),
    (r"/wl/platform/wii/memfast_wii\.c$", "memory copies"),
    (r"/xbox/gpu/nv2a_texcache\.c$|/xbox/gpu/nv2a_texture\.c$|/wl/gfx/tex|/wl/gxtex/|/xbox/gpu/xbox_tex\.c$", "textures (cache, conversion)"),
    (r"/xbox/gpu/nv2a\.c$|/xbox/gpu/nv2a_kelvin\.c$|/xbox/gpu/nv2a_record\.c$|/xbox/gpu/nv2a_capture\.c$|"
     r"/xbox/runtime/nv2a_adapter\.c$|/xbox/runtime/gpu_stub\.c$", "draw: pusher and kelvin methods"),
    (r"/xbox/gpu/(psh|psh_bias|psh_cache)\.c$", "draw: pixel programs"),
    (r"/xbox/gpu/vsh\.c$", "draw: vertex programs (vsh forms)"),
    (r"/xbox/gpu/|/wl/platform/gx_|/wl/platform/tev|/wl/platform/wii/(gx_|tev_)|/wl/platform/present",
     "draw: GX backend (nv2a_gx, gx_*)"),
    (r"/xbox/runtime/(paging|mem|mem_wii|mem_posix|dsi_wii|fault_posix|page_census|page_pack|frame_loan)\.c$|"
     r"/wl/platform/wii/mem_wii\.c$", "paging and page faults"),
    (r"/xbox/runtime/(mmio|devices|usb_ohci|usb_xid|pad|input)\.c$", "devices (mmio, usb, pads)"),
    (r"/xbox/apu/|/wl/audio/|/xbox/runtime/audio\.c$|/wl/platform/wii/audio_wii\.c$|/wl/platform/audio_",
     "audio"),
    (r"/xbox/kernel/(nt_file|io|read_ahead)\.c$|/wl/platform/(fs|fs_speed|dircache|fat_map|file_replace|io)\.c$|"
     r"/wl/platform/wii/fs_wii\.c$|/fatfs/|/libfat/|/libdvm", "file I/O"),
    (r"/xbox/kernel/|/xbox/runtime/(thread|irq|thunk|regs|crash)\.c$|/wl/platform/wii/(thread_wii|atomic_wii|tls_wii)\.c$",
     "kernel and threads"),
    (r"/xbox/runtime/recomp|/xboxrecomp/|/xbox/runtime/(x86_decode|ppc_decode)\.c$", "recomp calls (dispatch, push, lookup, yield)"),
    (r"/wl/platform/(profile|profile_arm|hwcount|hwcount_app|mem_census|heap_sites|backtrace)\.c$|"
     r"/wl/platform/wii/(profile_wii|hwcount_wii|backtrace_wii|trace_wii)\.c$", "diagnostics (profiler, counters)"),
    (r"/xbox/runtime/play\.c$|/xbox-titles/", "play harness and title plugin"),  # (and <tag>_*.c: set_title_tag)
    (r"/libogc|/libgcc|/newlib|/libc/|/libm/|/wl/platform/stack\.c$", "libogc (threads, irqs, caches, video)"),
]

CATEGORY_ORDER = [
    GUEST, "recomp calls (dispatch, push, lookup, yield)", "draw: pusher and kelvin methods",
    "draw: GX backend (nv2a_gx, gx_*)", "draw: vertex programs (vsh forms)", "draw: pixel programs",
    "textures (cache, conversion)", "paging and page faults", "devices (mmio, usb, pads)", "kernel and threads",
    "audio", "file I/O", "card and IOS I/O", "memory copies", "clock reads", "libogc GX (waits, setup)",
    "libogc (threads, irqs, caches, video)", "diagnostics (profiler, counters)", "play harness and title plugin",
    IDLE, OTHER, UNKNOWN_CAT,
]

_NAME_RULES = [(re.compile(pattern), category) for pattern, category in CATEGORY_BY_NAME]
_FILE_RULES = [(re.compile(pattern), category) for pattern, category in CATEGORY_BY_FILE]
TITLE_PLUGIN = "play harness and title plugin"


# The Xbox modules' folders under wl/ before the xbox/ split (xbox, xboxrt, xboxkrnl, xboxapu, and codec's
# xbox_tex.c), for an older card's ELF.
_OLD_TO_NEW = {"xbox": "/xbox/gpu/", "xboxrt": "/xbox/runtime/", "xboxkrnl": "/xbox/kernel/", "xboxapu": "/xbox/apu/",
               "codec": "/xbox/gpu/"}
_OLD_LAYOUT = re.compile(r"/wl/(xbox|xboxrt|xboxkrnl|xboxapu|codec(?=/xbox_tex\.c$))/")


def category_of(name: str, path: str | None) -> str:
    """The category of a function by its name, else by its unit's source path."""
    if name == wl_profile.UNKNOWN:
        return UNKNOWN_CAT
    for pattern, category in _NAME_RULES:
        if pattern.search(name):
            return category
    if path:
        slashed = "/" + path.replace("\\", "/").lstrip("/")
        slashed = _OLD_LAYOUT.sub(lambda m: _OLD_TO_NEW[m.group(1)], slashed)  # an ELF built before xbox/
        for pattern, category in _FILE_RULES:
            if pattern.search(slashed):
                return category
    return OTHER


class UnitMap:
    """Address -> the source path of its compilation unit, from .debug_aranges (no ranges: None)."""

    def __init__(self, ranges: list[tuple[int, int, str]]):
        ranges = sorted(ranges)
        self.starts = [start for start, _, _ in ranges]
        self.ranges = ranges

    def lookup(self, address: int) -> str | None:
        index = bisect.bisect_right(self.starts, address) - 1
        if index < 0:
            return None
        start, length, path = self.ranges[index]
        return path if address < start + length else None

    @classmethod
    def from_elf(cls, path: str) -> "UnitMap":
        from elftools.elf.elffile import ELFFile

        with open(path, "rb") as stream:
            elf = ELFFile(stream)
            section = elf.get_section_by_name(".debug_aranges")
            if section is None or not elf.has_dwarf_info():
                return cls([])
            data = section.data()
            big = not elf.little_endian
            entries = _parse_aranges(data, big)
            dwarf = elf.get_dwarf_info()
            names: dict[int, str] = {}
            ranges = []
            for start, length, offset in entries:
                if offset not in names:
                    try:
                        top = dwarf.get_CU_at(offset).get_top_DIE()
                        attr = top.attributes.get("DW_AT_name")
                        names[offset] = attr.value.decode("utf-8", "replace") if attr else ""
                    except Exception:  # (a unit pyelftools cannot read is left without a file)
                        names[offset] = ""
                ranges.append((start, length, names[offset]))
        return cls(ranges)


def _parse_aranges(data: bytes, big: bool) -> list[tuple[int, int, int]]:
    """(start, length, unit offset) of each address range in a .debug_aranges section (32-bit DWARF)."""
    order = ">" if big else "<"
    out = []
    at = 0
    while at + 12 <= len(data):
        (unit_length,) = struct.unpack_from(order + "I", data, at)
        if unit_length == 0xFFFFFFFF or unit_length == 0:
            break  # (64-bit DWARF is not used on the Wii)
        end = at + 4 + unit_length
        _version, info_offset, address_size, _segment = struct.unpack_from(order + "HIBB", data, at + 4)
        if address_size not in (4, 8):
            break
        pair = 2 * address_size
        cursor = at + 12
        cursor += (-cursor + at) % pair  # (the tuples start at a multiple of their size from the header)
        code = "I" if address_size == 4 else "Q"
        while cursor + pair <= end:
            start, length = struct.unpack_from(order + code + code, data, cursor)
            cursor += pair
            if start == 0 and length == 0:
                break
            out.append((start, length, info_offset))
        at = end
    return out


# ---- the log -----------------------------------------------------------------------------------

ANCHOR_RE = re.compile(r"\bKeTickCount (\d+) ms, host clock (\d+) ms")
BLOCK_RE = re.compile(r"\[hw\] block (\d+): (\d+) frames, frame ([\d.]+) ms")
# the title plugin's pacing lines, under its log tag (set_title_tag; any tag until it is known)
PACING_RE = re.compile(r"\[[A-Za-z0-9_]+\] pacing \(sleep\): (\d+) frames, ([\d.]+) fps")
PACING_MORE_RE = re.compile(r"\[[A-Za-z0-9_]+\] pacing: (of a frame|display waits)")
TITLE_RE = re.compile(r"\[xbboot\] title: (\S+)")


def title_tag_of(lines: list[str]) -> str | None:
    """The title's name as the boot logged it ("[I][xbboot] title: halo"), its plugin's log tag."""
    for line in lines[:400]:
        match = TITLE_RE.search(line)
        if match:
            return match.group(1)
    return None


def set_title_tag(tag: str | None) -> None:
    """The pacing lines read under `tag` alone (None: any tag), and the title project's sources named
    <tag>_*.c counted as the title plugin."""
    global PACING_RE, PACING_MORE_RE, _FILE_RULES
    t = re.escape(tag) if tag else r"[A-Za-z0-9_]+"
    PACING_RE = re.compile(rf"\[{t}\] pacing \(sleep\): (\d+) frames, ([\d.]+) fps")
    PACING_MORE_RE = re.compile(rf"\[{t}\] pacing: (of a frame|display waits)")
    _FILE_RULES = [(re.compile(pattern), category) for pattern, category in CATEGORY_BY_FILE]
    if tag:
        _FILE_RULES.append((re.compile(rf"/{re.escape(tag)}_(?!recomp/)[^/]*\.c$"), TITLE_PLUGIN))
STEP_RE = re.compile(r"\[play\] test_input: line (\d+) \(([\d.]+) s\): (.*)$")
SCRIPT_RE = re.compile(r"\[play\] test_input: script (\S+), (\d+) steps")
IN_GAME_RE = re.compile(r"\[play\] test_input: in a game")
TIMEOUT_RE = re.compile(r"\[E\]\[GX\] GPU did not reach token (\d+) within (\d+) us")
HANG_RE = re.compile(r"\[E\]\[GXHANG\] (?! )(.*)$")
SAMPLING_RE = re.compile(r"\[profile\] sampling (\d+) Hz for (\d+) s, (\d+) callers, \d+ KB: ?(.*)$")
SAMPLED_RE = re.compile(r"\[profile\] (\d+) samples in (\d+) ms \((\d+) dropped\)")
DUMPED_RE = re.compile(r"\[profile\] (\S+): (WL_\w+)$")
HW_RE = re.compile(r"\[I\]\[hw\] (block|cpu|gp|fifo|verdict)\b(?! config):? ?(.*)$")  # ("cpu config:" lines are the registers)
GPU_STATUS_RE = re.compile(r"\[xbgpu\] status: (\d+) frames, (\d+) draws")
TEX_RE = re.compile(r"\[xbgpu\] status: textures (put off|failed)")
GUARDS = [
    ("interrupts held off", re.compile(r"interrupts held off for")),
    ("freeze", re.compile(r"freeze: no new frame")),
    ("stall", re.compile(r"stall: no scheduling")),
    ("guest crash", re.compile(r"GUEST CRASH|\*\*\* CRASH")),
    ("script stopped", re.compile(r"script stopped at line")),
    ("no memory", re.compile(r"\bno memory for\b|out of memory", re.I)),
]
END_RE = re.compile(r"\[system\] leaving \((\w+)\)|\[E\]\[GXHANG\] leaving to")


def place_times(lines: list[str]) -> list[float | None]:
    """Each line's uptime in seconds (all None when the log has no uptime lines).

    The status lines give the uptime every 10 s. Between two of them a line is placed by a frame clock:
    the frames the "[I][hw] block" lines (else the title's pacing lines) say were drawn up to that line, run
    on line by line between them; an interval whose frames do not add up to about its length (a load,
    when no frames are drawn) is spread by the line count instead."""
    anchors: list[tuple[int, float]] = []  # (line index, ms)
    for index, line in enumerate(lines):
        match = ANCHOR_RE.search(line)
        if match:
            anchors.append((index, float(match.group(2))))
    if not anchors:
        return [None] * len(lines)
    if anchors[0][0] > 0:
        anchors.insert(0, (0, 0.0))
    durations: list[tuple[int, float]] = []  # (line index, ms of frames ending there)
    for index, line in enumerate(lines):
        match = BLOCK_RE.search(line)
        if match:
            durations.append((index, int(match.group(2)) * float(match.group(3))))
    if not durations:
        for index, line in enumerate(lines):
            match = PACING_RE.search(line)
            if match and float(match.group(2)) > 0:
                durations.append((index, 1000.0 * int(match.group(1)) / float(match.group(2))))
    # the frame clock at each line: the sums at the duration lines, a straight line between them
    clock = [0.0] * len(lines)
    previous_index, previous_sum = 0, 0.0
    running = 0.0
    for index, ms in durations:
        running += ms
        span = index - previous_index
        for i in range(previous_index, index + 1):
            clock[i] = previous_sum + (running - previous_sum) * ((i - previous_index) / span if span else 1.0)
        previous_index, previous_sum = index, running
    for i in range(previous_index, len(lines)):
        clock[i] = running
    times: list[float | None] = [None] * len(lines)
    for (a, ta), (b, tb) in zip(anchors, anchors[1:]):
        frames = clock[b] - clock[a]
        ratio = (tb - ta) / frames if frames > 0 else 0.0
        for i in range(a, b + 1):
            if 0.6 <= ratio <= 1.6:
                times[i] = (ta + (clock[i] - clock[a]) * ratio) / 1000.0
            else:
                times[i] = (ta + (tb - ta) * (i - a) / (b - a)) / 1000.0
    # after the last status line: the frame clock where it runs on, else the last interval's lines' rate
    last, tl = anchors[-1]
    if len(anchors) >= 2:
        a, ta = anchors[-2]
        rate = (tl - ta) / (last - a) if last > a else 0.0
    else:
        rate = 0.0
    final = max((i for i, _ in durations), default=last)
    for i in range(last, len(lines)):
        if i <= final:
            times[i] = (tl + clock[i] - clock[last]) / 1000.0
        else:
            times[i] = (tl + clock[final] - clock[last] + rate * (i - max(final, last))) / 1000.0
    return times


@dataclass
class Window:
    start: int  # log line of "sampling"
    end: int  # log line of "N samples in M ms" (or the log's end)
    hz: int
    seconds: int
    note: str
    samples: int = 0
    ms: int = 0
    dump: str = ""  # the file the run wrote
    profile: wl_profile.Profile | None = None
    source: str = ""


@dataclass
class Run:
    lines: list[str]
    times: list[float | None]
    windows: list[Window] = field(default_factory=list)
    watch_profiles: list[tuple[int, wl_profile.Profile]] = field(default_factory=list)
    sure_until: int = -1  # the last line a status or frame line places; later times are guessed ("~")

    def at(self, index: int) -> str:
        t = self.times[index] if 0 <= index < len(self.times) else None
        if t is None:
            return "    ? s"
        return f"{'~' if index > self.sure_until else ' '}{t:4.0f} s" if t >= 100 else \
            f"{'~' if index > self.sure_until else ''}{t:5.1f} s"


def find_windows(lines: list[str]) -> list[Window]:
    windows: list[Window] = []
    for index, line in enumerate(lines):
        match = SAMPLING_RE.search(line)
        if match:
            windows.append(Window(index, len(lines) - 1, int(match.group(1)), int(match.group(2)), match.group(4).strip()))
            continue
        match = SAMPLED_RE.search(line)
        if match and windows and windows[-1].end == len(lines) - 1:
            windows[-1].end = index
            windows[-1].samples = int(match.group(1))
            windows[-1].ms = int(match.group(2))
            continue
        match = DUMPED_RE.search(line)
        if match and windows and not windows[-1].dump and windows[-1].end < len(lines) - 1 and match.group(2) == "WL_OK":
            windows[-1].dump = match.group(1)
    return windows


def profiles_in_log(lines: list[str]) -> list[tuple[int, wl_profile.Profile]]:
    """(header line, profile) for each WLPROF header in the log."""
    starts = [i for i, line in enumerate(lines) if wl_profile.HEADER_RE.search(line)]
    out = []
    for k, start in enumerate(starts):
        stop = starts[k + 1] if k + 1 < len(starts) else len(lines)
        parsed = wl_profile.parse_dump(lines[start:stop])
        if parsed:
            out.append((start, parsed[0]))
    return out


def attach_profiles(run: Run, files: list[tuple[str, list[wl_profile.Profile]]]) -> None:
    """Each window's profile: a file named as the run named it, else one with the window's note, else the
    dump in the log after the window. Log dumps no window takes are the guards' (the freeze watch's)."""
    used_files: set[int] = set()
    flat = [(name, profile) for name, profiles in files for profile in profiles]
    for window in run.windows:
        base = os.path.basename(window.dump) if window.dump else None
        for k, (name, profile) in enumerate(flat):
            if k not in used_files and base and os.path.basename(name) == base and profile.note == window.note:
                window.profile, window.source = profile, os.path.basename(name)
                used_files.add(k)
                break
        if window.profile is None:
            for k, (name, profile) in enumerate(flat):
                if k not in used_files and profile.note == window.note:
                    window.profile, window.source = profile, os.path.basename(name)
                    used_files.add(k)
                    break
    taken: set[int] = set()
    in_log = profiles_in_log(run.lines)
    for window in run.windows:
        for start, profile in in_log:
            if start in taken or start < window.end or profile.note != window.note:
                continue
            taken.add(start)
            if window.profile is None:
                window.profile, window.source = profile, f"the log, line {start + 1}"
            break
    run.watch_profiles = [(start, profile) for start, profile in in_log if start not in taken]
    # profiles no window took (a file with no log line for it) become windows of their own
    for k, (name, profile) in enumerate(flat):
        if k not in used_files:
            window = Window(-1, -1, profile.hz, 0, profile.note, len(profile.samples), 0, name, profile,
                            os.path.basename(name))
            run.windows.append(window)


# ---- the run's summary -------------------------------------------------------------------------

def run_summary(run: Run) -> list[str]:
    lines, out = run.lines, []
    script = next((m for m in map(SCRIPT_RE.search, lines) if m), None)
    first = next((t for t in run.times if t is not None), None)
    last = next((t for t in reversed(run.times) if t is not None), None)
    end = next(((i, m) for i, m in reversed([(i, END_RE.search(line)) for i, line in enumerate(lines)]) if m), None)
    span = f"{first:.0f}-{last:.0f} s of uptime" if first is not None and last is not None else "no uptime lines"
    out.append(f"{len(lines)} lines, {span}"
               + (f"; script {script.group(1)} ({script.group(2)} steps)" if script else "; no play script")
               + (f"; ends at {run.at(end[0]).strip()}: {lines[end[0]].split('] ', 2)[-1][:60]}" if end else
                  "; no leaving line (the log is cut short)"))
    # loads
    loads = []
    pending = None
    for i, line in enumerate(lines):
        step = STEP_RE.search(line)
        if step and step.group(3).startswith("load "):
            pending = (i, step.group(3)[5:])
        elif IN_GAME_RE.search(line) and pending:
            t0, t1 = run.times[pending[0]], run.times[i]
            took = f"{t1 - t0:5.1f} s" if t0 is not None and t1 is not None else "  ? s"
            loads.append(f"  {pending[1]:<28} step at {run.at(pending[0])}, in a game at {run.at(i)}: {took}")
            pending = None
    if pending:
        loads.append(f"  {pending[1]:<28} step at {run.at(pending[0])}: never in a game")
    out.append("loads (the load step to \"in a game\")" if loads else "loads: none")
    out.extend(loads)
    # the GPU
    timeouts = [(i, int(m.group(1))) for i, m in ((i, TIMEOUT_RE.search(line)) for i, line in enumerate(lines)) if m]
    bursts: list[list[tuple[int, int]]] = []
    for item in timeouts:
        t = run.times[item[0]]
        if bursts:
            prev = run.times[bursts[-1][-1][0]]
            if t is not None and prev is not None and t - prev <= 3.0:
                bursts[-1].append(item)
                continue
            if t is None and item[0] - bursts[-1][-1][0] <= 3:
                bursts[-1].append(item)
                continue
        bursts.append([item])
    if timeouts:
        text = "; ".join(f"{run.at(b[0][0]).strip()}-{run.at(b[-1][0]).strip()} x{len(b)} (tokens {b[0][1]}-{b[-1][1]})"
                         for b in bursts[:8])
        more = f"; {len(bursts) - 8} more bursts" if len(bursts) > 8 else ""
        out.append(f"GPU token timeouts: {len(timeouts)} in {len(bursts)} bursts: {text}{more}")
    else:
        out.append("GPU token timeouts: none")
    hangs = []
    for i, line in enumerate(lines):
        match = HANG_RE.search(line)
        if not match:
            continue
        text = match.group(1)
        if text.startswith(("before the read", "at the read", "CP ", "PI ", "its map")):
            continue
        if "a GPU hang" in text or "no command" in text:
            hangs.append([i, text])
        elif hangs and i - hangs[-1][0] < 40 and (text.startswith(("frames ended", "where:"))):
            hangs[-1][1] += "; " + text
    out.append(f"GPU hangs: {len(hangs)}" + ("" if hangs else ""))
    for i, text in hangs[:4]:
        out.append(f"  {run.at(i)}: {text[:150]}")
    # guards
    found = []
    for label, pattern in GUARDS:
        hits = [i for i, line in enumerate(lines) if pattern.search(line)]
        if hits:
            found.append(f"{label} {len(hits)} (first at {run.at(hits[0]).strip()})")
    out.append("guards: " + (", ".join(found) if found else "none fired"))
    # the frame rate by script step
    steps: list[tuple[int, str]] = []
    pacing: dict[int, list[tuple[int, float]]] = defaultdict(list)
    current = -1
    for i, line in enumerate(lines):
        step = STEP_RE.search(line)
        if step:
            steps.append((i, step.group(3)))
            current = len(steps) - 1
            continue
        match = PACING_RE.search(line)
        if match:
            pacing[current].append((int(match.group(1)), float(match.group(2))))
    if pacing:
        out.append("frame rate by script step (the title's pacing lines logged during the step)")
        out.append("  at        frames  seconds    fps  (lines' range)  step")
        for k in sorted(pacing):
            items = pacing[k]
            frames = sum(n for n, _ in items)
            seconds = sum(n / fps for n, fps in items if fps > 0)
            rate = frames / seconds if seconds > 0 else 0.0
            lo, hi = min(f for _, f in items), max(f for _, f in items)
            where = run.at(steps[k][0]) if k >= 0 else run.at(0)
            name = steps[k][1] if k >= 0 else "(before the script)"
            out.append(f"  {where} {frames:7d} {seconds:8.1f} {rate:6.1f}  ({lo:4.1f}-{hi:4.1f})     {name[:48]}")
    return out


# ---- a window ----------------------------------------------------------------------------------

class Categorizer:
    def __init__(self, symbols: wl_profile.Symbols, units: UnitMap | Callable[[int], str | None]):
        self.symbols = symbols
        self.unit_of = units.lookup if isinstance(units, UnitMap) else units
        self.cache: dict[int, tuple[str, str]] = {}

    def frame(self, address: int) -> tuple[str, str]:
        """(function, category) of a code address."""
        index = bisect.bisect_right(self.symbols.starts, address) - 1
        name = self.symbols.lookup(address)
        key = self.symbols.starts[index] if index >= 0 and name != wl_profile.UNKNOWN else -1
        if key in self.cache:
            return self.cache[key]
        path = self.unit_of(key) if key >= 0 else None
        result = (name, category_of(name, path))
        self.cache[key] = result
        return result


def categorize(profile: wl_profile.Profile, cats: Categorizer):
    """The profile's samples: self and inclusive counts by category; guest functions by self, by
    self plus the runtime under them (the innermost guest frame), and inclusive; the threads."""
    self_cat: Counter = Counter()
    incl_cat: Counter = Counter()
    guest_self: Counter = Counter()
    guest_own: Counter = Counter()
    guest_incl: Counter = Counter()
    other_files: Counter = Counter()
    threads: Counter = Counter()
    thread_top: dict[int, Counter] = defaultdict(Counter)
    for sample in profile.samples:
        stack = wl_profile.stack_of(sample, cats.symbols)
        # (stack_of names callers by the address before the return address; categorize the same way)
        frames = [cats.frame(sample.pc)] + [cats.frame(address - 1) for address, _ in stack[1:]]
        leaf_name, leaf_cat = frames[0]
        self_cat[leaf_cat] += 1
        for category in {c for _, c in frames}:
            incl_cat[category] += 1
        if leaf_cat == OTHER:
            index = bisect.bisect_right(cats.symbols.starts, sample.pc) - 1
            path = cats.unit_of(cats.symbols.starts[index]) if index >= 0 else None
            other_files[os.path.basename(path) if path else leaf_name] += 1
        guests = [name for name, c in frames if c == GUEST]
        if leaf_cat == GUEST:
            guest_self[leaf_name] += 1
        if guests:
            guest_own[guests[0]] += 1
            for name in set(guests):
                guest_incl[name] += 1
        threads[sample.thread] += 1
        thread_top[sample.thread][leaf_cat] += 1
    return self_cat, incl_cat, guest_self, guest_own, guest_incl, other_files, threads, thread_top


NUMBER_RE = re.compile(r"((?<![\w.])\d+(?:\.\d+)?|(?<=\s)-(?=[\s|]|$))(%?)")


def number_template(text: str) -> tuple[str, list[tuple[float | None, str]]]:
    """The text with each figure as '#', and the figures with their unit ('%' or ''); '-', a figure the
    counters could not give, is None."""
    numbers = [(None if n == "-" else float(n), unit) for n, unit in NUMBER_RE.findall(text)]
    return NUMBER_RE.sub("#", text), numbers


def fill(template: str, values: list[str]) -> str:
    parts = template.split("#")
    out = parts[0]
    for value, part in zip(values, parts[1:]):
        out += value + part
    return out


def fmt(value: float) -> str:
    if abs(value) >= 1000:
        return f"{value:.0f}"
    if abs(value - round(value)) < 1e-9 and abs(value) >= 10:
        return f"{value:.0f}"
    return f"{value:.2f}".rstrip("0").rstrip(".") if abs(value) < 10 else f"{value:.1f}"


def hw_lines(lines: list[str], first: int, last: int) -> list[str]:
    """The window's "[I][hw]" lines: each kind's means (min-max for the cpu's ipc and the frame), and the
    verdicts counted."""
    groups: dict[tuple[str, str], list[list[float]]] = defaultdict(list)
    order: list[tuple[str, str]] = []
    verdicts: Counter = Counter()
    blocks: list[int] = []
    for line in lines[first:last + 1]:
        match = HW_RE.search(line)
        if not match:
            continue
        kind, rest = match.group(1), match.group(2)
        if kind == "verdict":
            verdicts[re.sub(r"\s*\(.*?\)", "", re.sub(r"-?\d+(?:\.\d+)?%?", "#", rest)).strip()] += 1
            continue
        if kind == "block":
            number = re.match(r"(\d+):\s*(.*)$", rest)
            if not number:
                continue
            blocks.append(int(number.group(1)))
            rest = number.group(2)
        template, numbers = number_template(rest)
        key = (kind, template)
        if key not in groups:
            order.append(key)
        groups[key].append(numbers)
    if not order and not verdicts:
        return ["  hw: no \"[I][hw]\" lines in the window (hwcount.txt not armed?)"]
    out = [f"  hw: {len(blocks)} blocks" + (f" ({blocks[0]}-{blocks[-1]})" if blocks else "")
           + ", each line the mean of the window's lines [min-max of the frame time or the first figure]"]
    kinds = ["block", "cpu", "gp", "fifo"]
    order.sort(key=lambda key: (kinds.index(key[0]), -len(groups[key])))
    for kind, template in order:
        rows = groups[(kind, template)]
        width = min(len(r) for r in rows)
        columns = [[r[k][0] for r in rows if r[k][0] is not None] for k in range(width)]
        units = ["%" if any(r[k][1] for r in rows) else "" for k in range(width)]
        values = [fmt(statistics.fmean(c)) if c else "-" for c in columns]
        key = 1 if kind == "block" and width > 1 else 0  # (a block's frame time; else the first figure)
        if width > key and len(columns[key]) > 1:
            lo, hi = min(columns[key]), max(columns[key])
            if lo != hi:
                values[key] = f"{values[key]}{units[key]} [{fmt(lo)}-{fmt(hi)}]"
                units[key] = ""
        values = [v + (u if v != "-" else "") for v, u in zip(values, units)]
        label = kind if kind == "block" else kind + ":"
        out.append(f"    {label} {fill(template, values)}" + (f"  (x{len(rows)})" if len(rows) > 1 else ""))
    for text, count in verdicts.most_common(4):
        out.append(f"    verdict x{count}: {text[:120]}")
    return out


def window_lines(run: Run, window: Window, cats: Categorizer, top: int) -> list[str]:
    out = []
    profile = window.profile
    when = (f"{run.at(window.start).strip()}-{run.at(window.end).strip()}" if window.start >= 0 else "not in the log")
    out.append(f"-- window \"{window.note}\" ({when}; {window.hz} Hz for {window.seconds} s"
               + (f", {window.samples} samples in {window.ms} ms" if window.ms else "")
               + f"; profile: {window.source or 'none found'})")
    if profile is not None and profile.samples:
        (self_cat, incl_cat, guest_self, guest_own, guest_incl, other_files, threads,
         thread_top) = categorize(profile, cats)
        total = len(profile.samples)
        busy = total - self_cat.get(IDLE, 0)
        thread_text = ", ".join(
            f"{tid:08x} {100.0 * n / total:.0f}% ({thread_top[tid].most_common(1)[0][0].split(' (')[0]})"
            for tid, n in threads.most_common(4))
        out.append(f"  {total} samples, {busy} not idle ({100.0 * busy / total:.1f}%); threads: {thread_text}")
        out.append("  category                                        self   incl   self of the busy")
        for category in CATEGORY_ORDER:
            if not self_cat.get(category) and not incl_cat.get(category):
                continue
            s, n = self_cat.get(category, 0), incl_cat.get(category, 0)
            busy_share = (f"{100.0 * s / busy:5.1f}%" if busy and category != IDLE else "     -")
            out.append(f"  {category:<46} {100.0 * s / total:5.1f}% {100.0 * n / total:5.1f}%  {busy_share}")
            if category == OTHER and other_files:
                out.append("      (" + ", ".join(f"{name} {c}" for name, c in other_files.most_common(6)) + ")")
        if guest_own:
            out.append(f"  guest functions (top {top} by self + the runtime they called; % of all samples)")
            out.append("    function           self  +runtime   incl")
            for name, own in guest_own.most_common(top):
                out.append(f"    {name:<16} {100.0 * guest_self[name] / total:5.1f}%  {100.0 * own / total:6.1f}%"
                           f"  {100.0 * guest_incl[name] / total:5.1f}%")
            shown = sum(n for _, n in guest_own.most_common(top))
            rest = sum(guest_own.values()) - shown
            out.append(f"    ({len(guest_own) - min(top, len(guest_own))} more: {100.0 * rest / total:.1f}%)")
    else:
        if window.dump or window.hz:
            out.append("  (no samples for this window: pass its profile<N>.txt, or `log 1` in profile.txt)")
    if window.start < 0:
        return out
    out.extend(hw_lines(run.lines, window.start, window.end))
    for i in range(window.start, window.end + 1):
        line = run.lines[i]
        if PACING_RE.search(line) or PACING_MORE_RE.search(line):
            out.append(f"  {run.at(i)} {line.split('] ', 2)[-1][:150]}")
    statuses = [i for i in range(window.start, window.end + 1) if GPU_STATUS_RE.search(run.lines[i])]
    before = [i for i in range(0, window.start) if GPU_STATUS_RE.search(run.lines[i])]
    if statuses:
        a = GPU_STATUS_RE.search(run.lines[before[-1]]) if before else None
        b = GPU_STATUS_RE.search(run.lines[statuses[-1]])
        frames, draws = int(b.group(1)), int(b.group(2))
        if a and int(a.group(1)) <= frames:
            frames, draws = frames - int(a.group(1)), draws - int(a.group(2))
        if frames > 0:
            out.append(f"  gpu: {frames} frames, {draws} draws ({draws / frames:.0f} a frame) by the status lines")
    # (the texture status counts run on through the level: the window's last of each kind)
    last_tex: dict[str, int] = {}
    for i in range(window.start, window.end + 1):
        match = TEX_RE.search(run.lines[i])
        if match:
            last_tex[match.group(1)] = i
    for i in sorted(last_tex.values()):
        out.append(f"  {run.at(i)} {run.lines[i].split('status: ', 1)[-1][:170]}")
    timeouts = sum(1 for i in range(window.start, window.end + 1) if TIMEOUT_RE.search(run.lines[i]))
    if timeouts:
        out.append(f"  GPU token timeouts in the window: {timeouts}")
    return out


def report(run: Run, cats: Categorizer, title: str, top: int = 15) -> list[str]:
    out = [f"== card run: {title}"]
    out.extend(run_summary(run))
    for window in run.windows:
        out.append("")
        out.extend(window_lines(run, window, cats, top))
    if run.watch_profiles:
        out.append("")
        notes = Counter(profile.note for _, profile in run.watch_profiles)
        out.append("the guards' profiles in the log (not windows): "
                   + "; ".join(f"{n} x \"{note[:70]}\"" for note, n in notes.items()))
        merged = wl_profile.Profile(note="guards")
        for _, profile in run.watch_profiles:
            merged.samples.extend(profile.samples)
        self_cat, _, guest_self, guest_own, *_ = categorize(merged, cats)
        total = len(merged.samples)
        if total:
            out.append("  self by category: " + ", ".join(f"{c} {100.0 * n / total:.0f}%" for c, n in self_cat.most_common(4)))
            if guest_own:
                out.append("  guest (innermost): " + ", ".join(f"{name} {100.0 * n / total:.0f}%" for name, n in guest_own.most_common(5)))
    return out


def add_span(run: Run, first: float, last: float) -> None:
    """A window of the lines from `first` to `last` seconds of uptime (no samples)."""
    inside = [i for i, t in enumerate(run.times) if t is not None and first <= t <= last]
    if inside:
        run.windows.append(Window(inside[0], inside[-1], 0, round(last - first), f"span {first:g}-{last:g} s",
                                  source="none: a --span"))


def build_run(log_lines: list[str], files: list[tuple[str, list[wl_profile.Profile]]]) -> Run:
    run = Run(log_lines, place_times(log_lines))
    run.sure_until = max((i for i, line in enumerate(log_lines)
                          if ANCHOR_RE.search(line) or BLOCK_RE.search(line) or PACING_RE.search(line)), default=-1)
    run.windows = find_windows(log_lines)
    attach_profiles(run, files)
    return run


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0],
                                     formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    parser.add_argument("elf", help="the run's ELF (symbols, and .debug_aranges for the files)")
    parser.add_argument("log", help="the run's log (sd:/xbox/<title>/logs/log-NN.log)")
    parser.add_argument("profiles", nargs="*", help="the run's profile<N>.txt dumps")
    parser.add_argument("--title-tag", metavar="TAG",
                        help="the title plugin's log tag (default: the log's \"[xbboot] title:\" line, else any)")
    parser.add_argument("--top", type=int, default=15, help="guest functions in each window (15)")
    parser.add_argument("--span", action="append", metavar="FROM-TO",
                        help="also a window of the log's lines from FROM to TO seconds of uptime, without samples "
                             "(the hw, pacing and texture lines of a stretch no profile covered; repeatable)")
    parser.add_argument("--functions", metavar="CATEGORY",
                        help="also list the functions of each window whose category contains CATEGORY")
    args = parser.parse_args(argv)

    with open(args.log, encoding="utf-8", errors="replace") as stream:
        log_lines = stream.read().splitlines()
    set_title_tag(args.title_tag or title_tag_of(log_lines))
    files = []
    for path in args.profiles:
        with open(path, encoding="utf-8", errors="replace") as stream:
            files.append((path, wl_profile.parse_dump(stream.read().splitlines())))
    run = build_run(log_lines, files)
    for span in args.span or []:
        match = re.fullmatch(r"\s*([\d.]+)\s*-\s*([\d.]+)\s*", span)
        if not match:
            parser.error(f"--span {span}: FROM-TO in seconds")
        add_span(run, float(match.group(1)), float(match.group(2)))
    cats = Categorizer(wl_profile.Symbols.from_elf(args.elf), UnitMap.from_elf(args.elf))
    for line in report(run, cats, os.path.basename(args.log), args.top):
        print(line)
    if args.functions:
        for window in run.windows:
            if window.profile is None:
                continue
            counts: Counter = Counter()
            for sample in window.profile.samples:
                name, category = cats.frame(sample.pc)
                if args.functions.lower() in category.lower():
                    counts[(name, category)] += 1
            total = len(window.profile.samples)
            print(f"\nfunctions (self) in \"{args.functions}\", window \"{window.note}\"")
            for (name, category), n in counts.most_common(40):
                print(f"  {n:6d} {100.0 * n / total:5.1f}%  {name:<32} {category}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
