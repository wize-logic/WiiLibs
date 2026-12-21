// SPDX-License-Identifier: MIT
// The play harness: a scripted player for a recompiled title, so that runs without a person go
// through the menus, into levels and through them, and can be checked from their logs. Modelled
// on OpenCE-Wii's port/linux/src/test_input.c (CC0), whose script language it keeps.
//
// It is started by the boot code with a setting (WlXbTitleConfig.play; on the host the
// WL_XB_PLAY environment variable wins; on the Wii the first line of <title folder>/play.cfg):
//     script:<file>     the steps of a file (relative to the title folder, or absolute)
//     bot:<seed>        controller 1 plays as the bot (walks, turns, looks, fires, jumps, grenades)
//     look:<seed>       controller 1 only turns and looks up and down
//     free              nothing driven: the player plays on the console's controllers, and the harness
//                       only runs its frame (the button's sets, shotkey.h; the title's frame hook)
// It drives the four controller ports (input.h) once a frame: on a runtime thread of its own
// (wl_xb_thread_create_host, above the title's priorities), woken at each vertical blank, or, when
// the title has a better place, at the title's own frame point (wl_xb_play_frame_point). Either way
// the work runs holding the guest lock, so it reads and writes guest memory and calls guest code
// as a title thread would.
//
// Every line it logs starts with "test_input:" (tag "play"): each step as it begins, with the
// script's clock; what the title says it shows as it changes; the end ("script finished", or
// "script stopped at line N (...): why").
//
// The steps, one to a line ('#' starts a comment; a duration is seconds, or <n>f frames, or <n>t
// the title's ticks; a wait gives up after its timeout, 120 s unless given, which stops the script):
//     wait <duration>                    nothing pressed for that long
//     frames <n> / vblanks <n>           nothing pressed for n frames / vertical blanks
//     press <buttons> [<count>]          pressed and let go, count times (each phase at least
//                                        100 ms, 4 reports to the title and 2 of its frames)
//     hold <buttons> <duration>          held for that long
//     down <buttons> / up <buttons>      held from now on / let go (a latch, for several steps)
//     release                            every latched button let go, the sticks centred
//     stick <lx> <ly> <rx> <ry> <duration>   the sticks, each -1..1
//     trigger <lt> <rt> <duration>       the triggers, each 0..1
//     screen <text> [<timeout>]          until the title's "screen" holds the text (any case)
//     focus <text> [<timeout>]           until its "focus" holds it
//     select <text> [up|down|left|right] [<count>]   the D-pad until "focus" holds the text
//     play [<timeout>]                   until a game runs (the title's "play" predicate, or its
//                                        "tick" >= 0 with no "screen")
//     ticks <n> [<timeout>]              until the title's "tick" has moved on n
//     checkpoint [<timeout>]             until its "checkpoints" goes up
//     until <predicate> [<arg>] [<timeout>]  until a predicate the title registered holds
//     do <action> [<arg>]                an action the title registered ("load levels\a10\a10")
//     load <arg>                         the same as do load <arg>
//     memory <address>[:1|2|4] [&<mask>] <op> <value> [<timeout>]
//                                        until guest memory compares so (op: == != < <= > >=)
//     peek <address>[:1|2|4]             its value, logged
//     bot <duration> [checkpoint]        the bot's play for that long (or until a checkpoint)
//     look <duration>                    the look-only bot for that long
//     <step> [<args>] [<timeout>]        a long step the title registered (OpenCE's
//                                        "objective <seconds>"): until it says done or failed
//                                        (one that helps the player logs its aids at each start: xbox/README.md)
//     log <text>                         a line in the log, with the title's values
//     screenshot [<name>]                the picture (the host: a PNG through wl/gxsoft; the
//                                        Wii: a one-frame GPU capture), in the output folder
//     shot [<name>]                      the picture the console itself drew (the Wii: the next
//                                        frame's EFB, a 640x480 BMP in shots/ of the title
//                                        folder; the host: as screenshot, but one frame long
//                                        under a cadence)
//     stream on [<name>] / stream off    every frame presented from `on` to `off` into one file, shots/<name>.wlss
//                                        (shotstream.h; the Wii: the EFB box-filtered by GX's copy to 320x240
//                                        RGB565, in the shot reserve's 8 slots, appended by the log's writer; the
//                                        host: wl/gxsoft's frames, in the output folder). A frame that finds every
//                                        slot on its way to the card is dropped, never waited for; `off` logs the
//                                        frames taken and dropped. A shot or a press set meanwhile takes no picture
//                                        of its own (its frame is in the stream; the set keeps its capture). A
//                                        quit or the script's end stops it. xbox/tools/shotstream.py: PNGs, sheets
//     capture <frames> [<name>]          the GPU's work for that many frames (xbox_nv2a_replay)
//     dump <name>                        guest RAM (physical page 0 up) to <name>.bin there
//     player <n> / <n>: <step>           the steps after it / the one step drive controller n
//     connect <n> [real] / disconnect <n>    controller n there (real: as the host has it) / gone
//     bot <n> <seed>|off                 controller n plays as the bot alongside the steps
//     repeat <count> ... end             the steps between, count times
//     quit                               the title's process ends (exit code 0)
//     cadence wii|<n>|off [even|odd]     each frame at the title's frame point at least n vertical
//                                        blanks from now on (wii: the title's frame on the console,
//                                        wl_xb_play_set_wii_frame, 4 by default); even/odd: where
//                                        the game's time begins (now, a load, a revert) one frame of 2
//                                        vblanks puts the frames on even or odd ticks, as the console
//                                        run compared with (its log's ticks). A script compared with
//                                        the console's run begins with it. On the host it also makes
//                                        `shot` last the Wii's one frame. WL_XB_WII_CADENCE (the host:
//                                        1 the Wii's, 2..15, 0 off) or a file `cadence` in the title
//                                        folder (its text n, empty the Wii's) sets it from the start;
//                                        the variable's 0 or a file `nocadence` keeps it off whatever
//                                        the script says
// Buttons: a b x y black white lt rt up down left right start back lthumb rthumb, and the sticks
// at full throw lup ldown lleft lright rup rdown rleft rright, joined with '+'.
//
// A title teaches the harness about itself with the registration calls below (a title project's
// plugin source, from wl_xb_title_setup: boot.h); they may be made before the boot.
#pragma once

#include "wl/base/base.h"
#include "xbox/runtime/pad.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WL_XB_PLAY_PORTS 4u

// Starts the harness with a setting (above; NULL or "" does nothing). `base_dir` is where a
// relative script path is looked for (the title folder), `out_dir` where screenshots go (NULL:
// beside the script). Called by the boot code once the service runs (lock held).
WlResult wl_xb_play_start(const char *setting, const char *base_dir, const char *out_dir);
bool wl_xb_play_active(void);

// ---- What a title tells the harness -----------------------------------------------------------

// A text value ("screen": the menu shown; "focus": its focused item): false when none.
typedef bool (*WlXbPlayTextFn)(void *user, char *out, size_t cap);
// A number ("tick": the game's ticks, -1 outside a game; "checkpoints": how many saved since the
// start; "frame": the title's frames, for presses; "menu": nonzero while menus are up;
// "menu_busy": nonzero while the menus take no input): false when it cannot say now.
typedef bool (*WlXbPlayNumberFn)(void *user, int64_t *out);
// A predicate for "until <name> <arg>" (and "play" when a title has its own): `first` is true on
// its first call of a step, `scratch` is the step's to keep between calls.
typedef bool (*WlXbPlayPredicateFn)(void *user, const char *arg, bool first, int64_t *scratch);
// An action for "do <name> <arg>": runs once, holding the guest lock (wl_xb_call_guest is fine).
typedef WlResult (*WlXbPlayActionFn)(void *user, const char *arg);

WlResult wl_xb_play_register_text(const char *name, WlXbPlayTextFn fn, void *user);
WlResult wl_xb_play_register_number(const char *name, WlXbPlayNumberFn fn, void *user);
WlResult wl_xb_play_register_predicate(const char *name, WlXbPlayPredicateFn fn, void *user);
WlResult wl_xb_play_register_action(const char *name, WlXbPlayActionFn fn, void *user);

// A long step the title runs frame by frame ("objective 3600"): it gets the controller and returns
// RUNNING until it is done or has failed; the harness stops it at its timeout (the last word of
// the line when it is a number, else `default_timeout_s`; counted in the title's ticks while a game
// runs, as the bot's time is).
typedef enum { WL_XB_STEP_RUNNING = 0, WL_XB_STEP_DONE = 1, WL_XB_STEP_FAILED = 2 } WlXbStepStatus;
typedef enum { WL_XB_STEP_END_DONE = 0, WL_XB_STEP_END_FAILED, WL_XB_STEP_END_TIMEOUT, WL_XB_STEP_END_STOPPED } WlXbStepEnd;
typedef struct {
    const char *arg;       // the line's words after the step's name (the timeout taken off)
    double timeout_s;
    uint32_t port;         // the controller it drives (0..3)
    uint32_t frames;       // frames since it began
    int64_t ticks;         // the game's time played since it began, in ticks (a revert to a
                           // checkpoint does not put it back; -1: not in a game)
    double seconds;        // the step's time (ticks / tick rate in a game, else frames)
    WlXboxPad *pad;        // this frame's controller (zeroed before each call): the step fills it
    void *state;           // the step's own
    char why[128];         // why it failed (logged)
} WlXbPlayStep;
typedef struct {
    WlResult (*begin)(void *user, WlXbPlayStep *step); // an error stops the script
    WlXbStepStatus (*frame)(void *user, WlXbPlayStep *step);
    void (*end)(void *user, WlXbPlayStep *step, WlXbStepEnd how); // NULL: nothing to undo
    double default_timeout_s;
} WlXbPlayStepType;
WlResult wl_xb_play_register_step(const char *name, const WlXbPlayStepType *type, void *user);

// Called at the start of every frame of the harness, before the steps (lock held): a title reads
// its state here, may set the menu flag (input.h) and may lay its own presses over the ports'.
typedef struct {
    uint32_t frame;        // the harness's frames
    uint32_t vblank;       // the guest's vertical blanks
    WlXboxPad *pads;       // the four ports' script states this frame (after the steps, see below)
} WlXbPlayFrame;
typedef void (*WlXbPlayFrameFn)(void *user, WlXbPlayFrame *frame);
void wl_xb_play_set_frame_hook(WlXbPlayFrameFn fn, void *user);

// The title's own frame point: a title that calls this from its game loop (once per frame, from
// guest code's thread, lock held: Halo, for one, does it from a function its main loop calls, through the
// generated code's trace hook) gets its frames run there instead of at each vertical blank, from
// the first call on.
void wl_xb_play_frame_point(void);

// The title's frame on the Wii in vertical blanks (2..15): what the cadence's "wii" imitates (the step
// `cadence wii`, WL_XB_WII_CADENCE=1, an empty file `cadence`). 4 (15 frames a second) unless the title
// sets its own, from wl_xb_title_setup (Halo: 4, its fights' frame on the console).
#define WL_XB_PLAY_WII_FRAME 1 // (it is here: a title project built against older trees tests this)
void wl_xb_play_set_wii_frame(uint32_t vblanks);

// A line in the log with the harness's prefix ("test_input: ...").
void wl_xb_play_log(const char *fmt, ...) WL_PRINTF_FMT(1, 2);

// The harness's clock and state, for a title's steps.
uint32_t wl_xb_play_frames(void);
bool wl_xb_play_number(const char *name, int64_t *out);
bool wl_xb_play_text(const char *name, char *out, size_t cap);

// The bot's controller at time `t_ms` (seeded, deterministic): walking, strafing, turning, firing
// every three seconds, jumping every five, a grenade every seven; `look`: only turning and looking.
void wl_xb_play_bot(WlXboxPad *pad, uint64_t t_ms, int seed, bool look);

// The button's set (shotkey.h), named `name` (from the frame point, lock held): the picture the step `shot`
// takes (the Wii: the next frame's EFB, shots/<name>.bmp; the host: the software GX's <name>.png) and a GPU
// capture of the next two flips (<name>.cap: the replay's frame_0001 is the picture whole), begun now; false, nothing begun, while one of the steps'
// pictures or captures is under way. The steps that take either wait for the set. wl_xb_play_set_poll carries it
// on (the Wii's EFB copy written once done) and is true until both are written (15 s at most).
bool wl_xb_play_set_begin(const char *name);
// The Wii: the console's picture's bands (the step `shot`, the button's set: 1.2 MB at 640x480) had once, now
// (boot.c: before the guest's frames take the heap's rest), for every shot; `on` false ("shotold"): each shot
// asks the heap for its own, as before 2026-10-27. Elsewhere nothing.
void wl_xb_play_shot_reserve(bool on);
// The reserve lent to the guest's frames while it is idle (play.c, frame_lend.h; the Wii): `on` (the default) set
// before wl_xb_play_shot_reserve, which then has it in whole pages; false ("shotlendold") holds it idle, as before
// 2026-10-30. wl_xb_play_shot_pool gives the block for a frame pool (boot.c, before wl_xb_mem_init; false: none),
// and wl_xb_play_shot_pool_start, once the paging is up, the run of frames it became (taken out at once, lent from
// the first idle stretch). Elsewhere nothing.
void wl_xb_play_shot_lend_set(bool on);
bool wl_xb_play_shot_pool(void **base, uint32_t *bytes);
void wl_xb_play_shot_pool_start(uint32_t first, uint32_t frames);
// The reserve's bands lent to the GX recording's picture (wl/platform/gx_record.h's WlGxRecordLendFn; xbox/runtime/
// gxfifo.c): WL_OK, WL_ERR_AGAIN while a shot, a set or the stream has them, WL_ERR_UNSUPPORTED without a reserve
// ("shotold", the host) or for a picture larger than it; given back with `take` false.
WlResult wl_xb_play_shot_lend(void *user, bool take, void **band, uint32_t count, uint32_t band_bytes);
// Whether every set (shotkey.h) takes the TV's picture too, the XFB its frame went to (shots/<set>_tv.bmp; the host:
// <set>_tv.png, the software GX's model of the display copy), before wl_xb_play_shot_reserve (boot.c: "notvshot",
// WL_XB_NOTVSHOT: none; the reserve then the bands' alone)
void wl_xb_play_tv_shot(bool on);
bool wl_xb_play_set_poll(void);
// A press's set without its capture (shotkey.h: a press while a set is written), named `name`: the console's picture
// of the next frame and the TV's (the Wii: from the shot reserve, as a whole set's; the host: the software GX's), and
// the GPU's flight record, begun now. wl_xb_play_lite_ready: whether they can begin now (the reserve's bands free of
// the log's writer, no other picture asked for or under way, the flight recorder not dumping; the TV's block still
// busy with a set's picture: this one has none, logged);
// wl_xb_play_lite_begin is false, nothing begun, when not. wl_xb_play_lite_poll carries it on and is true until both
// pictures are handed to the writer (15 s at most). The steps that take a picture or a capture wait for it.
bool wl_xb_play_lite_ready(void);
bool wl_xb_play_lite_begin(const char *name);
bool wl_xb_play_lite_poll(void);
// The GPU's flight record alone, labelled `name` (a press whose pictures could not be had; an automatic set while a
// stream runs), `why` said in its line: false when the recorder is off or still dumping (logged).
bool wl_xb_play_flight_only(const char *name, const char *why);
// Whether a stream of pictures is live (`stream on` to `stream off`; its name into `name`, `cap` bytes, when not NULL)
bool wl_xb_play_stream_live(char *name, size_t cap);
// Whether a picture (a step's, a set's, the TV's) is asked for or under way: what a badge over the frame must not be
// drawn into (shotkey.h). Cheap: a few loads.
bool wl_xb_play_pictures_pending(void);
// "do <name> <arg>" outside the script (lock held): WL_ERR_NOT_FOUND when the title registered no such action.
WlResult wl_xb_play_do(const char *name, const char *arg);

// The run's name (runopts.h's run=, boot.c: before the harness starts) before every output's name a run writes,
// "<run>_": the steps' pictures, streams, captures and dumps (shots/<run>_<name>.bmp, shots/<run>_<name>.wlss,
// play/<run>_<name>.cap, ...), and through wl_xb_play_run_prefix the profiles (<run>_profile<N>.txt), the freeze's
// (<run>_freeze<N>.txt), the GX recordings and the texture traces. Without it every app on an SD card wrote the same
// profile1.txt and shots/s40new_a.wlss, and the later apps' overwrote the earlier. A file name's characters alone
// (another made '_'), WL_XB_PLAY_RUN_PREFIX_MAX of them at most; NULL or "": no prefix, the names as before.
#define WL_XB_PLAY_RUN_PREFIX_MAX 24u
void wl_xb_play_run_name(const char *run);
// "<run>_", or "" without a run name
const char *wl_xb_play_run_prefix(void);
// `name` with the run's prefix before it into `out` (cut to `cap`): as it is when it begins with the prefix already
// (a button's set: shotkey.h names it so), when it is empty, or without a run name.
void wl_xb_play_out_name(char *out, size_t cap, const char *name);

// Parses a script into steps without running it (tests): the count, or -1 with the line number in
// `*bad_line`.
int wl_xb_play_parse(const char *text, int *bad_line);

#ifdef __cplusplus
}
#endif
