// SPDX-License-Identifier: MIT
// The play step "switch <name> on|off": a run-time switch (wl/base/runswitch.h: the draw path's
// "texinvalall", ...) set when the step runs, the switch's state and the names known logged. A long step
// (play.h) done in its first frame; a name no one registered, or a word other than on or off, stops the script.
#ifndef WL_XB_PLAY_SWITCH_H
#define WL_XB_PLAY_SWITCH_H

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

// The step registered with the play harness (wl_xb_play_start's).
WlResult wl_xb_play_switch_register(void);

#ifdef __cplusplus
}
#endif

#endif
