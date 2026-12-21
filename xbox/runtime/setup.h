// SPDX-License-Identifier: MIT
// The console's set-up, as text that travels with its evidence: every GPU capture carries it (nv2a_capture.h's
// 'C' record), each set and stream has it beside it (<name>_setup.txt), and the log has it once at the start
// ("setup: ..." lines). A replay applies it by itself (xbox/tools/xbox_nv2a_replay.c) and card_compare refuses
// to compare a picture with a replay made in another set-up (xbox/tools/card_compare.py): a check that runs in
// a set-up other than the console's (4:3 when the console drew 16:9, a switch the console had and the replay
// not) hides what it should show.
//
// The text: one "key value" a line ('#' a comment); the capture puts "build <id>" before it.
//   setup 1                    the format
//   platform wii|host          lean 0|1 (the lean build, lean.h)
//   title <folder>
//   video <text>               the video's choice as the log's [VIDEO] line says it (wl_platform_video_describe)
//   display W H XH MHZ P PAL   the framebuffer's width, the EFB's and XFB's lines, the refresh (mHz), progressive, 50 Hz
//   aspect 16:9|4:3            the console's setting
//   widescreen pillarbox|stretch|none
//   picture X W FBW            the 4:3 picture's columns on the screen (and in a shot): X..X+W of FBW
//   narrow X W | narrow none   the EFB's columns the picture is drawn into (16:9 drawn narrow: gx_target.h)
//   tv_filter A,B,C,D,E,F,G AA the display copy's vertical filter (64ths) and antialiasing
//   switch NAME ORIGIN [TEXT]  each file of the title folder a build may read as a switch (ORIGIN: file, or
//                              virtual for switch= and file=, runopts.h), with its text when it has any (64 bytes
//                              at most, line ends as ';'); a virtual file shadows a real one of its name
//   runswitch NAME on|off      each run-time switch (wl/base/runswitch.h) as it is when the text is made
//   env NAME=VALUE             the host's WL_XB_* environment (its switches)
//   <key> <text>               what other parts note (wl_xb_setup_note): "gx ..." the GX backend's
//                              configuration (nv2a_adapter.c), "memory ..." the memory's limits
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "wl/base/base.h"

// The set-up read once (the title folder listed, the video's and the GX backend's choices), the GPU's captures
// given it (nv2a_capture.h's source) and the log its lines. Call it once the GPU is attached and the switches
// are read, before the title runs.
void wl_xb_setup_init(const char *title_dir);
// A line "key text" for the set-up (before wl_xb_setup_init or after it; a key noted again replaces its line).
// printf's format.
void wl_xb_setup_note(const char *key, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
// The whole text now (the run-time switches as they are): its length (at most cap - 1, always terminated when
// cap > 0). Reads memory only (a capture asks for it inside a flip).
uint32_t wl_xb_setup_text(char *out, uint32_t cap);
// The text written beside `path`: its name without the extension, "_setup.txt" (a set's or a stream's file:
// play/auto_01_flight.txt -> play/auto_01_flight_setup.txt; shots/a10_a.wlss -> shots/a10_a_setup.txt), through the
// log's writer (off the caller's thread on the console). False when it cannot be made.
bool wl_xb_setup_write_beside(const char *path);
// The same as <dir>/<name>_setup.txt.
bool wl_xb_setup_write(const char *dir, const char *name);
