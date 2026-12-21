// SPDX-License-Identifier: MIT
// The lean build (the CMake option WL_XB_LEAN, a compile definition of wl_xboxrt and all that links it): a DOL
// that measures the frame rate and nothing else, so the title runs as well as it can. What it leaves out
// (xbox/README.md, "The lean build"):
//   - the diagnostics that are on by default, as if their off switches were files in the title folder
//     (WL_XB_LEAN_OFF): the GPU's flight recorder and the automatic sets, the TV's picture in a set, the
//     texture guard, the buffer guard, the texture checks, the geometry check, the "textures seen" line, the pager's
//     integrity check;
//   - the opt-in ones (WL_XB_LEAN_REFUSED), refused when the command line or netrun.txt asks for them (a
//     file of the title folder that turns one on is named in a warning at the boot);
//   - the button's sets (a tap does nothing; held 2 s it still returns to the loader) and the pictures'
//     reserve (1.2 MB) and the TV picture's block;
//   - every status line: the service thread's 10 s report keeps only the thread reaper, the stall and
//     freeze watches and the frame-rate report (fps.h); the GPU's and the audio's status lines are not
//     made; once the title's entry point runs, the log takes warnings and errors only (a crash, a stall,
//     a freeze, a stopped script still name themselves).
// The frame-rate report's lines are the run's ("[W][fps] ...").
#pragma once

#include "wl/base/base.h"

#ifndef WL_XB_LEAN
#define WL_XB_LEAN 0
#endif

#define WL_XB_LEAN_OFF "noflight,noautoset,notvshot,notexguard,noarenaguard,nobufguard,notexverify,nogeocheck,notexseen,pagecheckoff,nodrawwatch,noflightvideo"
#define WL_XB_LEAN_REFUSED                                                                                         \
    "textrace,texverify,texseenframes,fifoverify,targetverify,fpcatch,fpcatchze,profile.txt,hwcount.txt,"         \
    "profileburst,heapfill,gxhangtry,protcrash,deterministic,nativecheck,fptrace,fpselftest,gxstate,gxfifo"

// True when `name` (`len` bytes, a file of the title folder) is one of WL_XB_LEAN_REFUSED (in every build: the
// lean one refuses it).
bool wl_xb_lean_refuses(const char *name, size_t len);
