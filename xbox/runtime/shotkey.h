// SPDX-License-Identifier: MIT
// The button: one press on the console takes a whole set of evidence about the frame on screen, at
// the next frame of the play harness (play.h), while a script plays:
//   - a GPU capture of the next two frames (press_NN.cap in the output folder: xbox_nv2a_replay
//     press_NN.cap --png-gx DIR; its frame_0001 is a frame whole, frame_0000 the end of the frame
//     before, drawn after the title's flip);
//   - the console's picture of that same frame_0001 (the Wii: the EFB as drawn, as the step `shot` takes
//     it, shots/press_NN.bmp in the title folder; the host: the software GX's picture, press_NN.png in the
//     output folder): asked for when the capture begins, of the second GX frame from there (play.c), so
//     that the replay compared with it tells whether the console drew the capture's commands;
//   - the picture the TV showed of that same frame (the Wii: the XFB the frame went to, after the display
//     copy's placement, filter, Y scale, gamma and YCbCr conversion, decoded, shots/press_NN_tv.bmp; the
//     host: the software GX's model of the display copy, press_NN_tv.png), with the log line "tv press_NN:
//     XFB X of N, the frame presented P ..." (when and how long it was on the screen, the copy's settings):
//     the replay's xbox_nv2a_replay press_NN.cap --wide --png-tv DIR models the same picture of its
//     frame_0001 ("notvshot" in the title folder, WL_XB_NOTVSHOT: none; play.h);
//   - the texture trace dumped whole, when it runs (textrace-N.txt, labelled press_NN: tex_trace.h);
//   - the title's action `where` (the player's place) in the log;
// and the log lines "button: press NN at T s since boot, frame F, flip P" (T from the runtime's first
// vertical blank, F the harness's frames, P the title's flips so far), "capture: begun at flip S",
// "shot ... GX frame G" and "set press_NN: capture from flip S ..., its frames ended at flips F-1 and F
// ...; the picture GX frame G: the replay's frame_0001, the same frame" (or what differed).
//
// The button is an input the title never sees: HOME on a Wii Remote or a Classic Controller (pad.h
// maps neither), or Z and Start held together on a GameCube controller (Z is the Xbox's Black, Start
// its Start; while a script plays, the ports are the script's alone (input.c), so the title sees
// neither). A tap (let go within 1 s) takes one set, at the vertical blank it is let go; held 2 s, it
// takes none and the title leaves for the loader (the Homebrew Channel) as the script step `quit`
// does, at the harness's next frame (or at once when no harness runs); held 1-2 s it does nothing.
// Without a harness the hold is seen in the vertical blank's interrupt work, on the service thread
// with the guest lock held: there the exit is asked for (wl_xb_process_exit_request) and the work
// finishes and lets go of the lock, so the boot thread's wind-down stops the service thread and takes
// the lock as after `quit` (the RVL Reset and Shutdown guide 5.6: no reset or shutdown from within a
// callback; 5.1: no callback or handler left to call GX after it). "homeexitold" in the title folder
// (WL_XB_HOMEEXITOLD on the host): wl_xb_process_exit from there, as before 2026-10-28 (on the console: the
// service thread parked mid-work, a guest thread left running with the lock, and the console hung
// on the way back to the loader).
// Whole sets are at least 2 s apart; a tap while one of the script's own pictures or captures is under way waits
// for it (10 s at most). Every press counts (below, "Presses while a set is written"). The play setting
// `free` (play.h) runs the harness with the player's controllers, so a tap takes a set in free play
// too. Nothing pressed costs a few loads a vertical blank and one test a frame.
//
// Automatic sets: when a checker finds a fault (fault_note.h: the geometry's, the textures', GX's rules,
// targetverify's), the runtime takes a set itself, named auto_NN (<run>_auto_NN with run=: wl_xb_shotkey_run_name;
// auto_NN.cap, shots/auto_NN.bmp,
// auto_NN_flight.txt, shots/auto_NN_tv.bmp), with the log line "auto: set auto_NN ... for a <source> fault: <kind> ..." saying why:
// at most one in WL_XB_AUTOSET_GAP_US, WL_XB_AUTOSET_MAX in a run, one kind of fault again only after
// WL_XB_AUTOSET_KIND_US and WL_XB_AUTOSET_KIND_MAX times in a run (so that ten sets are ten faults, not one
// fault ten times), never while a press's set waits or is written. On by default on the console
// ("noautoset" in the title folder: none), on the host with WL_XB_AUTOSET=1 (WL_XB_NOAUTOSET wins). Nothing
// found costs 8 loads a frame (the held faults' words).
//
// Every set (a press's or an automatic one) also dumps the GPU's flight recorder (xbox/gpu/nv2a_flight.h): the
// last few seconds of draws and frames before it, <set>_flight.txt beside its capture. Every press (whatever its
// route) and every checker's fault also ask for the flight video (flightvideo.h): the last frames the TV showed,
// whole, shots/<set>_fv.wlss (a fault's <run>_fv_NN.wlss).
//
// Presses while a set is written (one console run refused 6 of its 22 presses, "a set is being written", while a
// set waited up to 30 s for its 50 MB capture and its TV picture, and the player could not tell which presses had
// counted): a press while a whole set is written or waits, or within 2 s of the last whole one, takes a set without a
// capture, named press_NN as the others: the console's picture and the TV's (from the shot reserve's bands and XFB
// block, as a whole set's: play.h), its flight record and `where`; the log reads "button: press NN at T s since boot,
// frame F, flip P: its pictures and flight record, no capture (press_MM's set is being written)" and, once done,
// "set press_NN: no capture; the picture <taken or not>, the TV's <taken or not>". One whose pictures cannot begin
// yet (the reserve's bands still with the log's writer, another picture under way, the flight recorder still
// dumping; the TV's block busy only costs it its TV picture) waits for them, one press at a time ("... waits for the pictures' reserve"), 30 s at most; a press
// while one waits gets the flight record and `where` alone ("... the flight record alone (press_MM waits for the
// pictures)"), so it is still a set of its own, only without pictures (its record dumped once the recorder has
// written the last one, "... flight record waits for the recorder", 8 at most waiting). Each press is confirmed on the screen for
// about a second (WL_XB_SHOTKEY_MARK_US): a badge at the top right with its number (wl/platform/overlay.h; "P03-07"
// when several presses came before it could show; "button: P07 on the screen from GX frame G" in the log), green
// for a whole set, amber for one without a capture, red for the flight record alone, drawn only on frames no
// picture is asked for or under way (so it is in no picture: it waits for the press's own) and hooked into the frame
// only while it shows. "pressold" in the title folder (WL_XB_PRESSOLD on the host): as before, a press while a set is
// written or within 2 s of the last is refused, and no badge.
//
// The host has no button: WL_XB_SHOTKEY=1 takes a set 3 s after each level's first frame (the
// title's "tick" from below 0 to 0 or more), so the path is tested with xbox/tools/host_run.py;
// WL_XB_SHOTKEY_BURST=N[:MS[:HOLD]] then presses N times more while that set is written, MS apart on the harness's
// clock (400 by default; 0: all at one frame), the set held as being written HOLD ms more once it is (0 by default:
// the host's disk writes a capture in a frame or two, a card in up to 30 s).
#pragma once

#include "wl/base/base.h"
#include "wl/platform/platform.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WL_XB_SHOTKEY_GAP_US 2000000u  // sets at least this far apart
#define WL_XB_SHOTKEY_HOST_US 3000000u // the host's set, this long after a level's first frame

// Whether `raw` holds the button: HOME on any Wii Remote or Classic Controller, or Z + Start on any
// GameCube controller.
bool wl_xb_shotkey_held(const WlRawInput *raw);

// The debounce: whether a press at `now_us` starts a set (`busy`: a set is being written). One that
// does is remembered as the last.
typedef struct {
    uint64_t last_us;
    bool any;
} WlXbShotkeyGate;
bool wl_xb_shotkey_gate(WlXbShotkeyGate *g, uint64_t now_us, bool busy);

#define WL_XB_SHOTKEY_TAP_US 1000000u   // let go within this: a set
#define WL_XB_SHOTKEY_LEAVE_US 2000000u // held this long: back to the loader
typedef enum { WL_XB_SHOTKEY_NONE, WL_XB_SHOTKEY_TAP, WL_XB_SHOTKEY_LEAVE } WlXbShotkeyAct;
// Where a press goes (the presses while a set is written, above). `busy`: a whole set is written or waits;
// `pictures`: a set's pictures can begin now. Kept in the router: the whole sets' gate, the one press waiting.
typedef enum {
    WL_XB_PRESS_REFUSED,  // not taken ("pressold": busy, or within 2 s of the last)
    WL_XB_PRESS_WHOLE,    // a whole set: capture, pictures, flight record
    WL_XB_PRESS_PICTURES, // no capture: the pictures and the flight record, now
    WL_XB_PRESS_QUEUED,   // no capture: the pictures and the flight record once they can begin (one press at most)
    WL_XB_PRESS_FLIGHT,   // the flight record alone (a press already waits for the pictures)
} WlXbPressRoute;
typedef struct {
    WlXbShotkeyGate gate;
    bool queued; // a press waits for the pictures (wl_xb_shotkey_route_begun lets it go)
    bool old;    // "pressold"
} WlXbShotkeyRouter;
WlXbPressRoute wl_xb_shotkey_route(WlXbShotkeyRouter *r, uint64_t now_us, bool busy, bool pictures);
// the press waiting has begun its pictures (or given them up)
void wl_xb_shotkey_route_begun(WlXbShotkeyRouter *r);
// the route's name for the log ("whole", "pictures", ...)
const char *wl_xb_shotkey_route_name(WlXbPressRoute route);

#define WL_XB_SHOTKEY_MARK_US 1000000u     // a press's badge on the screen this long
#define WL_XB_SHOTKEY_QUEUE_US 30000000u   // a press waits this long at most for the pictures
#define WL_XB_SHOTKEY_BURST_US 400000u     // the host's burst, its presses this far apart (WL_XB_SHOTKEY_BURST)
// the badge's colour (0xRRGGBBAA) for a route
uint32_t wl_xb_shotkey_mark_rgba(WlXbPressRoute route);
// the hold's exit asked for from the interrupt work (the default) or "homeexitold" (boot.c)
void wl_xb_shotkey_home_exit_old(bool old);
// every press counts (the default) or "pressold" (boot.c)
void wl_xb_shotkey_every_press(bool on);
// presses taken so far by route (WL_XB_PRESS_*), and the badges drawn
uint32_t wl_xb_shotkey_routed(WlXbPressRoute route);
uint32_t wl_xb_shotkey_marks(void);

// The button's hold, read each vertical blank: TAP when let go within WL_XB_SHOTKEY_TAP_US, LEAVE
// once (while still held) at WL_XB_SHOTKEY_LEAVE_US.
typedef struct {
    uint64_t since_us;
    bool down, left;
} WlXbShotkeyHold;
WlXbShotkeyAct wl_xb_shotkey_hold(WlXbShotkeyHold *h, bool held, uint64_t now_us);

// input.c's hook (each vertical blank, lock held, the host's controllers just polled): a press noted.
void wl_xb_shotkey_input(const WlRawInput *raw);
// play.c's hook (each frame of the harness, lock held): a noted press taken as a set, a set carried on.
void wl_xb_shotkey_frame(void);
// presses numbered so far (each a set: whole, without a capture, or the flight record alone)
uint32_t wl_xb_shotkey_presses(void);

#define WL_XB_AUTOSET_GAP_US 30000000u   // automatic sets at least this far apart
#define WL_XB_AUTOSET_MAX 10u            // automatic sets in a run at most
#define WL_XB_AUTOSET_KIND_US 300000000u // one kind of fault sets again only this long after its last set
#define WL_XB_AUTOSET_KIND_MAX 2u        // and this many times in a run at most
#define WL_XB_AUTOSET_KEYS 320u          // the kinds told apart (xbox/gpu/nv2a_flight.h's WL_NV2A_FLIGHT_KEYS)
// The automatic sets' limits: whether a fault of kind `key` at `now_us` takes a set. One that does is
// remembered.
typedef struct {
    uint64_t last_us;
    uint32_t taken;
    bool any;
    uint64_t key_us[WL_XB_AUTOSET_KEYS];
    uint8_t key_any[WL_XB_AUTOSET_KEYS]; // (the sets each kind took)
} WlXbAutosetGate;
bool wl_xb_autoset_gate(WlXbAutosetGate *g, uint64_t now_us, unsigned key);
// the automatic sets on or off (boot.c)
void wl_xb_shotkey_auto(bool on);
// automatic sets taken so far, and the faults that took none; of those taken, the ones taken as their flight record
// alone while a stream ran (below)
uint32_t wl_xb_shotkey_autos(void);
uint32_t wl_xb_shotkey_autos_refused(void);
uint32_t wl_xb_shotkey_autos_alone(void);

// Every set's name begins with the run's (runopts.h's run=, boot.c): <run>_press_NN, <run>_auto_NN (on the console two
// apps' sets of the same names, auto_01..04, wrote over each other in play/ and shots/); a character not of a file
// name made '_', WL_XB_SHOTKEY_PREFIX_MAX of them at most. NULL or "": none, press_NN and auto_NN as before.
#define WL_XB_SHOTKEY_PREFIX_MAX 24u
void wl_xb_shotkey_run_name(const char *run);
// A set's name into `out`: the run's, then `kind` ("press", "auto") and `num` (two digits at least)
void wl_xb_shotkey_set_name(char *out, size_t cap, const char *kind, uint32_t num);
// While a stream of pictures runs (play.h's `stream on`), an automatic set is its flight record (and the texture
// trace and `where`) alone, named as the others and logged "auto: set <name> at ...; the flight record alone (the
// stream <s> has the frames)": its capture's two frames held the game 1.3 to 5 s on the SD card's writer, and
// the stream holds its frames. `capture` true ("streamsetold" in the title folder, WL_XB_STREAMSETOLD on the host):
// the whole set, as before. A press's set is whole either way.
void wl_xb_shotkey_stream_sets(bool capture);

#ifdef __cplusplus
}
#endif
