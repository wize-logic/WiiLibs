// SPDX-License-Identifier: MIT
// The play harness (play.h). The script language, its steps' timing (a press of four reads and
// 100 ms, the bot's formulas, waits that give up and say where the script was) and the logging come
// from OpenCE-Wii's port/linux/src/test_input.c (CC0); the observation of the game is the title's,
// through the registrations, and the controller is the ports of input.h.
#include <math.h>
#if defined(__wii__)
#include <malloc.h>
#endif
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif

#include "wl/platform/fs.h"
#include "wl/platform/log_writer.h"
#include "wl/platform/mem_census.h"
#include "wl/platform/platform.h"
#include "wl/platform/tex_trace.h"
#include "wl/platform/xfb.h"
#if defined(WL_XBRT_HAVE_NV2A)
#include "xbox/gpu/nv2a_flight.h"
#endif
#include "xbox/runtime/devices.h"
#include "xbox/runtime/fps.h"
#include "xbox/runtime/frame_lend.h"
#include "xbox/runtime/lean.h"
#include "xbox/runtime/input.h"
#include "xbox/runtime/lockstep.h"
#include "xbox/runtime/irq.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mem_internal.h"
#include "xbox/runtime/play.h"
#include "xbox/runtime/play_switch.h"
#include "xbox/runtime/setup.h"
#include "xbox/runtime/shotkey.h"
#include "xbox/runtime/shotstream.h"
#include "xbox/runtime/thread.h"

#if defined(WL_XBRT_HAVE_GXSOFT)
#include "wl/gxsoft/gxsoft.h"
#include "wl/gxtex/gxtex.h"
#include "wl/platform/host/gx_host.h"
#endif

#define TAG "play"
#define MAX_STEPS 1024
#define MAX_NESTING 8
#define TEXT_SIZE 160
#define OBSERVED_SIZE 160
#define DEFAULT_TIMEOUT 120.0
#define PRESS_REPORTS 4u
#define PRESS_MS 100u
#define PRESS_FRAMES 2
#define SELECT_MAX 16
#define SHOT_ROWS 16u  // a shot's band: 40 KB of RGBA8 tiles at 640 wide, for a heap with no one block of 1.2 MB
#define SHOT_BANDS 40u // 640 rows at most
#define STREAM_WAIT_S 30.0 // `stream on` waits at most this for the reserve (the last shot's or stream's file)
#define VBLANK_HZ 59.94
#define MAX_REG 96 // a title's texts, numbers, predicates, actions and steps (the first title's plugin, Halo's, has 32)
#define PLAY_PRIORITY 31
#define TICK_JUMP 60 // a tick moving on more than this in a frame was a checkpoint loaded, not play
#define PROGRESS_SECONDS 60 // a line says the time played every game minute (host_run.py's progress)
#define STILL_FACTOR 4.0 // a bot step whose game time stands still ends after this many times its length
// The Wii's cadence (play.h, "cadence"): a frame of the title at least this many vertical blanks, the
// title's own (wl_xb_play_set_wii_frame), else 4: 15 frames a second. (Halo sets 4: the console's a10
// fight runs under 15 frames a second, and its frame timer takes at most 4 vblanks for a frame's dt,
// so there every frame is 4 vblanks, 2 of its ticks; a console log: "vblanks a frame 4:all")
#define CADENCE_WII_DEFAULT 4u
#define CADENCE_MAX 15u
static uint32_t g_cadence_wii = CADENCE_WII_DEFAULT;

enum {
    K_WAIT,
    K_FRAMES,
    K_VBLANKS,
    K_PRESS,
    K_HOLD,
    K_DOWN,
    K_UP,
    K_RELEASE,
    K_STICK,
    K_TRIGGER,
    K_SCREEN,
    K_FOCUS,
    K_SELECT,
    K_PLAY,
    K_TICKS,
    K_CHECKPOINT,
    K_UNTIL,
    K_DO,
    K_MEMORY,
    K_PEEK,
    K_BOT,
    K_LOOK,
    K_TITLE_STEP,
    K_LOG,
    K_SCREENSHOT,
    K_SHOT,
    K_CAPTURE,
    K_DUMP,
    K_CONNECT,
    K_BOT_PLAYER,
    K_QUIT,
    K_CADENCE,
    K_STREAM,
    K_REPEAT, // only while parsing
    K_END,
};

typedef enum { DUR_SECONDS, DUR_FRAMES, DUR_TICKS } DurUnit;

typedef struct {
    int kind;
    int line;
    uint8_t player;
    char text[TEXT_SIZE];     // the line as written
    char arg[TEXT_SIZE];      // the text waited for, the predicate's argument, the log's text
    char name[32];            // a predicate's, action's or title step's name
    double number;            // seconds, a count, a timeout
    DurUnit unit;
    double sticks[4];
    uint16_t digital;
    uint8_t analog;
    uint8_t stick_dirs;       // lup ldown lleft lright rup rdown rleft rright
    // memory
    uint32_t address, mask, value;
    uint8_t size, op;
} Step;

typedef enum { REG_TEXT, REG_NUMBER, REG_PREDICATE, REG_ACTION, REG_STEP } RegKind;
typedef struct {
    RegKind kind;
    char name[24];
    void *fn;
    WlXbPlayStepType step;
    void *user;
} Reg;

static Reg g_reg[MAX_REG];
static int g_reg_count;
static WlXbPlayFrameFn g_frame_hook;
static void *g_frame_user;

enum { MODE_NONE, MODE_BOT, MODE_LOOK, MODE_SCRIPT, MODE_FREE };

static struct {
    int mode, seed;
    bool active;
    char base_dir[WL_FS_PATH_MAX], out_dir[WL_FS_PATH_MAX], script_path[WL_FS_PATH_MAX];
    WlXbThread *thread;
    volatile bool frame_point; // the title drives the frames
    uint32_t frames;
    uint32_t last_vblank;
    // the script
    Step *steps;
    int count, current;
    bool started, finished;
    double clock;              // the script's seconds (frames / the vertical blank's rate)
    double started_clock;
    uint32_t started_frame, started_vblank;
    int64_t started_tick, started_checkpoints, scratch;
    // the game's time played: the title's tick, but never back (a revert to a checkpoint puts the
    // tick back; this goes on), so a step's time and the bot's clock move on through deaths
    int64_t played, started_played, last_game_tick;
    int64_t progress_next;     // the time played at which the next progress line is logged
    uint32_t reverts;
    char map[64];
    bool pressed;
    uint32_t phase_reports;
    uint64_t phase_us;
    int64_t phase_frame;
    int presses;
    bool look;                 // select: look at the focus before the next press
    bool first;                // a predicate's first call of its step
    // latched buttons per port
    WlXboxPad latched[WL_XB_PLAY_PORTS];
    // the observed title
    char screen[OBSERVED_SIZE], focus[OBSERVED_SIZE];
    int64_t tick, checkpoints;
    bool observed;
    // controllers 2..4
    int bots[WL_XB_PLAY_PORTS];  // seed + 1, 0 none
    // the cadence: each frame at the title's frame point at least `cadence` vertical blanks (0: as the
    // title runs); `cadence_off`: the off switch (WL_XB_WII_CADENCE=0, the file `nocadence`) wins over
    // the script's step
    uint32_t cadence, cadence_vb, cadence_frames, cadence_waits;
    bool cadence_off;
    // its phase: where the game's time begins (a game's first frame, a load, a revert to a
    // checkpoint) the game's tick at the frame point made even (0) or odd (1), -1 either: a frame of 2
    // vblanks (1 tick) moves the frames by a tick, looked at again two frames on (the dt that frame
    // makes is the frame after's). Only there: the game's own frames of 1 or 3 ticks later (a door's
    // story, a title's scripts) are the console's too
    int cadence_phase;
    bool cadence_align;
    int64_t cadence_tick;
    uint32_t cadence_hold, cadence_tries, cadence_moves;
    // the output this frame
    WlXboxPad out[WL_XB_PLAY_PORTS];
    // a title step
    WlXbPlayStep tstep;
    const Reg *treg;
    // a screenshot in progress (the host)
    char shot_path[WL_FS_PATH_MAX];
    int shot_frames;
    bool shot_one_frame; // the host's `shot` under a cadence: the step one frame, the picture after
    // a shot of the console's picture in progress (the Wii): its EFB copy in bands of SHOT_ROWS rows
    // (shot_bands of them, 0: none), and the file it goes to
    void *shot_band[SHOT_BANDS];
    uint32_t shot_bands;
    bool shot_reserved; // the bands are the reserve's (g_shot_block)
    char shot_bmp[WL_FS_PATH_MAX];
    uint32_t shots;
    // the host's picture of a set: the software GX's frame of index shot_target kept (shot_aim), once the
    // capture has begun and set it (shot_target_set); shot_taken the index kept
    bool shot_aim, shot_target_set;
    uint32_t shot_target, shot_taken;
    // the button's set under way (shotkey.h): the steps that take a picture or a capture wait for it
    bool set;
    double set_clock;
    char set_name[48];
    // the set's stamps, from the capture's hook (set_capture_frame): the flip and GX's frames ended at its
    // beginning (0) and at the flips that end its frames (1, 2); set_seen the hooks seen (bit n: frame n)
    volatile uint32_t set_seen;
    uint32_t set_flip[3], set_gx[3];
    bool set_shot; // the Wii: its picture copied out
    // the set's picture of what the TV showed (the XFB its frame went to: wl/platform/xfb.h): 0 none, 1 asked
    // for (the Wii: the grab armed; the host: the software GX's model of the display copy), 2 taken
    int set_tv;
    bool shot_tv_due; // the host: the frame shot_frame kept is the TV picture's too (shot_tv)
    char shot_tv_path[WL_FS_PATH_MAX];
    int *shot_tv_state; // the host: the TV state (set_tv, lite_tv) the kept frame's model is for; NULL: none
    // a press's set without its capture (wl_xb_play_lite_begin, shotkey.h): under way, whether the picture under way
    // (shot_band, shot_frames) is its own, its EFB picture taken, its clock and name, its TV picture (as set_tv)
    bool lite, shot_lite, lite_shot;
    double lite_clock;
    char lite_name[48];
    int lite_tv;
} P;

// The TV's picture in every set ("notvshot" in the title folder, WL_XB_NOTVSHOT on the host: none)
static bool g_tv_on = true;

static const struct {
    const char *name;
    uint16_t digital;
    int analog;
    uint8_t stick;
} k_buttons[] = {
    {"a", 0, WL_XBOX_PAD_A, 0},          {"b", 0, WL_XBOX_PAD_B, 0},
    {"x", 0, WL_XBOX_PAD_X, 0},          {"y", 0, WL_XBOX_PAD_Y, 0},
    {"black", 0, WL_XBOX_PAD_BLACK, 0},  {"white", 0, WL_XBOX_PAD_WHITE, 0},
    {"lt", 0, WL_XBOX_PAD_LT, 0},        {"rt", 0, WL_XBOX_PAD_RT, 0},
    {"up", WL_XBOX_PAD_UP, -1, 0},       {"down", WL_XBOX_PAD_DOWN, -1, 0},
    {"left", WL_XBOX_PAD_LEFT, -1, 0},   {"right", WL_XBOX_PAD_RIGHT, -1, 0},
    {"start", WL_XBOX_PAD_START, -1, 0}, {"back", WL_XBOX_PAD_BACK, -1, 0},
    {"lthumb", WL_XBOX_PAD_LTHUMB, -1, 0}, {"rthumb", WL_XBOX_PAD_RTHUMB, -1, 0},
    {"lup", 0, -1, 0x01},  {"ldown", 0, -1, 0x02}, {"lleft", 0, -1, 0x04}, {"lright", 0, -1, 0x08},
    {"rup", 0, -1, 0x10},  {"rdown", 0, -1, 0x20}, {"rleft", 0, -1, 0x40}, {"rright", 0, -1, 0x80},
};

// ---- logging -----------------------------------------------------------------------------------

void wl_xb_play_log(const char *fmt, ...) {
    char line[384];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    WL_LOG_I(TAG, "test_input: %s", line);
}

uint32_t wl_xb_play_frames(void) {
    return P.frames;
}

bool wl_xb_play_active(void) {
    return P.active;
}

// ---- registrations -----------------------------------------------------------------------------

static const Reg *reg_find(RegKind kind, const char *name) {
    for (int i = 0; i < g_reg_count; i++) {
        if (g_reg[i].kind == kind && strcmp(g_reg[i].name, name) == 0) {
            return &g_reg[i];
        }
    }
    return NULL;
}

static WlResult reg_add(RegKind kind, const char *name, void *fn, void *user, const WlXbPlayStepType *step) {
    if (name == NULL || (fn == NULL && step == NULL) || strlen(name) >= sizeof g_reg[0].name) {
        return WL_ERR_ARG;
    }
    Reg *r = (Reg *)reg_find(kind, name);
    if (r == NULL) {
        if (g_reg_count == MAX_REG) {
            // said aloud: a title's step or action that is quietly missing reads later as "not an action"
            wl_xb_play_log("cannot register \"%s\": all %d places are taken (MAX_REG)", name, MAX_REG);
            return WL_ERR_LIMIT;
        }
        r = &g_reg[g_reg_count++];
    }
    memset(r, 0, sizeof *r);
    r->kind = kind;
    snprintf(r->name, sizeof r->name, "%s", name);
    r->fn = fn;
    r->user = user;
    if (step != NULL) {
        r->step = *step;
    }
    return WL_OK;
}

WlResult wl_xb_play_register_text(const char *name, WlXbPlayTextFn fn, void *user) {
    return reg_add(REG_TEXT, name, (void *)fn, user, NULL);
}

WlResult wl_xb_play_register_number(const char *name, WlXbPlayNumberFn fn, void *user) {
    return reg_add(REG_NUMBER, name, (void *)fn, user, NULL);
}

WlResult wl_xb_play_register_predicate(const char *name, WlXbPlayPredicateFn fn, void *user) {
    return reg_add(REG_PREDICATE, name, (void *)fn, user, NULL);
}

WlResult wl_xb_play_register_action(const char *name, WlXbPlayActionFn fn, void *user) {
    return reg_add(REG_ACTION, name, (void *)fn, user, NULL);
}

WlResult wl_xb_play_register_step(const char *name, const WlXbPlayStepType *type, void *user) {
    if (type == NULL || type->frame == NULL) {
        return WL_ERR_ARG;
    }
    return reg_add(REG_STEP, name, NULL, user, type);
}

void wl_xb_play_set_frame_hook(WlXbPlayFrameFn fn, void *user) {
    g_frame_user = user;
    g_frame_hook = fn;
}

bool wl_xb_play_number(const char *name, int64_t *out) {
    const Reg *r = reg_find(REG_NUMBER, name);
    return r != NULL && ((WlXbPlayNumberFn)r->fn)(r->user, out);
}

bool wl_xb_play_text(const char *name, char *out, size_t cap) {
    const Reg *r = reg_find(REG_TEXT, name);
    if (r == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    return ((WlXbPlayTextFn)r->fn)(r->user, out, cap);
}

// ---- the bot -----------------------------------------------------------------------------------

void wl_xb_play_bot(WlXboxPad *pad, uint64_t t_ms, int seed, bool look) {
    double t = (double)t_ms / 1000.0 + seed * 1.7;
    if (look) {
        pad->thumb[WL_XBOX_PAD_RX] = (int16_t)(sin(t * 0.5) * 14000.0);
        pad->thumb[WL_XBOX_PAD_RY] = (int16_t)(sin(t * 0.3) * 32000.0);
        return;
    }
    pad->thumb[WL_XBOX_PAD_LY] = (int16_t)(sin(t * 0.9) * 32000.0);
    pad->thumb[WL_XBOX_PAD_LX] = (int16_t)(cos(t * 0.6 + seed) * 20000.0);
    pad->thumb[WL_XBOX_PAD_RX] = (int16_t)(sin(t * 0.4) * 14000.0);
    if (fmod(t, 3.0) < 0.3) {
        pad->analog[WL_XBOX_PAD_RT] = 255;
    }
    if (fmod(t, 5.0) < 0.1) {
        pad->analog[WL_XBOX_PAD_A] = 255;
    }
    if (fmod(t, 7.0) < 0.2) {
        pad->analog[WL_XBOX_PAD_LT] = 255;
    }
}

// ---- parsing -----------------------------------------------------------------------------------

static char lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

// whether `text` holds `part`, in any case
static bool contains(const char *text, const char *part) {
    size_t n = strlen(part), len = strlen(text);
    for (size_t at = 0; at + n <= len; at++) {
        size_t i = 0;
        while (i < n && lower(text[at + i]) == lower(part[i])) {
            i++;
        }
        if (i == n) {
            return true;
        }
    }
    return false;
}

static bool parse_buttons(const char *text, Step *s) {
    while (*text) {
        const char *end = strchr(text, '+');
        size_t len = end ? (size_t)(end - text) : strlen(text);
        size_t i;
        for (i = 0; i < WL_ARRAY_COUNT(k_buttons); i++) {
            if (strlen(k_buttons[i].name) == len && strncmp(k_buttons[i].name, text, len) == 0) {
                break;
            }
        }
        if (i == WL_ARRAY_COUNT(k_buttons)) {
            return false;
        }
        s->digital |= k_buttons[i].digital;
        if (k_buttons[i].analog >= 0) {
            s->analog |= (uint8_t)(1u << k_buttons[i].analog);
        }
        s->stick_dirs |= k_buttons[i].stick;
        text += len;
        if (*text == '+') {
            text++;
        }
    }
    return true;
}

static bool parse_number(const char *w, double *out) {
    char *end;
    double v = strtod(w, &end);
    if (end == w || *end != '\0') {
        return false;
    }
    *out = v;
    return true;
}

static bool parse_duration(const char *w, Step *s) {
    char buf[32];
    size_t n = strlen(w);
    if (n == 0 || n >= sizeof buf) {
        return false;
    }
    memcpy(buf, w, n + 1);
    s->unit = DUR_SECONDS;
    if (buf[n - 1] == 'f') {
        s->unit = DUR_FRAMES;
        buf[n - 1] = '\0';
    } else if (buf[n - 1] == 't') {
        s->unit = DUR_TICKS;
        buf[n - 1] = '\0';
    } else if (buf[n - 1] == 's') {
        buf[n - 1] = '\0';
    }
    return parse_number(buf, &s->number);
}

static bool parse_u32(const char *w, uint32_t *out) {
    char *end;
    unsigned long v = strtoul(w, &end, 0);
    if (end == w || *end != '\0') {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static int controller_number(const char *w, int lowest) {
    if (w[0] < '0' + lowest || w[0] > '0' + (int)WL_XB_PLAY_PORTS || w[1] != '\0') {
        return 0;
    }
    return w[0] - '0';
}

static int g_parse_player;

// one line into a step: 0 for a blank line or a comment, -1 for a fault
static int parse_line(char *line, int number, Step *s) {
    char *words[10] = {NULL};
    int count = 0;
    int player = g_parse_player;
    char *c = strchr(line, '#');
    if (c != NULL) {
        *c = '\0';
    }
    for (c = line + strlen(line); c > line && (unsigned char)c[-1] <= ' '; c--) {
        c[-1] = '\0';
    }
    for (c = line; *c && (unsigned char)*c <= ' '; c++) {
    }
    if (*c == '\0') {
        return 0;
    }
    memset(s, 0, sizeof *s);
    s->line = number;
    if (c[0] >= '1' && c[0] <= '0' + (int)WL_XB_PLAY_PORTS && c[1] == ':') {
        player = c[0] - '1';
        for (c += 2; *c && (unsigned char)*c <= ' '; c++) {
        }
        if (*c == '\0') {
            return -1;
        }
    }
    s->player = (uint8_t)player;
    snprintf(s->text, sizeof s->text, "%s", c);
    if (strncmp(c, "log", 3) == 0 && (unsigned char)c[3] <= ' ') {
        s->kind = K_LOG;
        for (c += 3; *c && (unsigned char)*c <= ' '; c++) {
        }
        snprintf(s->arg, sizeof s->arg, "%s", c);
        return 1;
    }
    while (*c && count < (int)WL_ARRAY_COUNT(words)) {
        words[count++] = c;
        while (*c && (unsigned char)*c > ' ') {
            c++;
        }
        while (*c && (unsigned char)*c <= ' ') {
            *c++ = '\0';
        }
    }
    const char *w0 = words[0];
    s->number = DEFAULT_TIMEOUT;
    if (strcmp(w0, "wait") == 0 && count == 2) {
        s->kind = K_WAIT;
        return parse_duration(words[1], s) ? 1 : -1;
    }
    if ((strcmp(w0, "frames") == 0 || strcmp(w0, "vblanks") == 0) && count == 2) {
        s->kind = w0[0] == 'f' ? K_FRAMES : K_VBLANKS;
        return parse_number(words[1], &s->number) ? 1 : -1;
    }
    if ((strcmp(w0, "screen") == 0 || strcmp(w0, "focus") == 0) && (count == 2 || count == 3)) {
        s->kind = w0[0] == 's' ? K_SCREEN : K_FOCUS;
        snprintf(s->arg, sizeof s->arg, "%s", words[1]);
        return count == 3 && !parse_number(words[2], &s->number) ? -1 : 1;
    }
    if ((strcmp(w0, "play") == 0 || strcmp(w0, "checkpoint") == 0) && count <= 2) {
        s->kind = w0[0] == 'p' ? K_PLAY : K_CHECKPOINT;
        return count == 2 && !parse_number(words[1], &s->number) ? -1 : 1;
    }
    if (strcmp(w0, "ticks") == 0 && (count == 2 || count == 3)) {
        s->kind = K_TICKS;
        double n;
        if (!parse_number(words[1], &n)) {
            return -1;
        }
        s->sticks[0] = n;
        return count == 3 && !parse_number(words[2], &s->number) ? -1 : 1;
    }
    if (strcmp(w0, "press") == 0 && (count == 2 || count == 3) && parse_buttons(words[1], s)) {
        s->kind = K_PRESS;
        s->number = 1.0;
        return count == 3 && !parse_number(words[2], &s->number) ? -1 : 1;
    }
    if (strcmp(w0, "select") == 0 && count >= 2 && count <= 4) {
        s->kind = K_SELECT;
        snprintf(s->arg, sizeof s->arg, "%s", words[1]);
        s->number = SELECT_MAX;
        if (!parse_buttons(count >= 3 ? words[2] : "down", s) || s->analog != 0) {
            return -1;
        }
        return count == 4 && !parse_number(words[3], &s->number) ? -1 : 1;
    }
    if (strcmp(w0, "hold") == 0 && count == 3 && parse_buttons(words[1], s)) {
        s->kind = K_HOLD;
        return parse_duration(words[2], s) ? 1 : -1;
    }
    if ((strcmp(w0, "down") == 0 || strcmp(w0, "up") == 0) && count == 2 && parse_buttons(words[1], s)) {
        s->kind = w0[0] == 'd' ? K_DOWN : K_UP;
        return 1;
    }
    if (strcmp(w0, "release") == 0 && count == 1) {
        s->kind = K_RELEASE;
        return 1;
    }
    if (strcmp(w0, "stick") == 0 && count == 6) {
        s->kind = K_STICK;
        for (int i = 0; i < 4; i++) {
            if (!parse_number(words[1 + i], &s->sticks[i])) {
                return -1;
            }
        }
        return parse_duration(words[5], s) ? 1 : -1;
    }
    if (strcmp(w0, "trigger") == 0 && count == 4) {
        s->kind = K_TRIGGER;
        if (!parse_number(words[1], &s->sticks[0]) || !parse_number(words[2], &s->sticks[1])) {
            return -1;
        }
        return parse_duration(words[3], s) ? 1 : -1;
    }
    if (strcmp(w0, "until") == 0 && count >= 2) {
        s->kind = K_UNTIL;
        snprintf(s->name, sizeof s->name, "%s", words[1]);
        int last = count;
        if (count >= 3 && parse_number(words[count - 1], &s->number)) {
            last = count - 1;
        }
        for (int i = 2; i < last; i++) {
            size_t used = strlen(s->arg);
            snprintf(s->arg + used, sizeof s->arg - used, "%s%s", i > 2 ? " " : "", words[i]);
        }
        return 1;
    }
    if ((strcmp(w0, "do") == 0 && count >= 2) || (strcmp(w0, "load") == 0 && count >= 2)) {
        s->kind = K_DO;
        int first = 1;
        if (w0[0] == 'd') {
            snprintf(s->name, sizeof s->name, "%s", words[1]);
            first = 2;
        } else {
            snprintf(s->name, sizeof s->name, "load");
        }
        for (int i = first; i < count; i++) {
            size_t used = strlen(s->arg);
            snprintf(s->arg + used, sizeof s->arg - used, "%s%s", i > first ? " " : "", words[i]);
        }
        return 1;
    }
    if ((strcmp(w0, "memory") == 0 && count >= 4) || (strcmp(w0, "peek") == 0 && count == 2)) {
        s->kind = w0[0] == 'm' ? K_MEMORY : K_PEEK;
        char addr[32];
        snprintf(addr, sizeof addr, "%s", words[1]);
        s->size = 4;
        char *colon = strchr(addr, ':');
        if (colon != NULL) {
            *colon = '\0';
            s->size = (uint8_t)atoi(colon + 1);
            if (s->size != 1 && s->size != 2 && s->size != 4) {
                return -1;
            }
        }
        if (!parse_u32(addr, &s->address)) {
            return -1;
        }
        if (s->kind == K_PEEK) {
            return 1;
        }
        int i = 2;
        s->mask = 0xFFFFFFFFu;
        if (words[i][0] == '&') {
            if (!parse_u32(words[i] + 1, &s->mask)) {
                return -1;
            }
            i++;
        }
        static const char *ops[] = {"==", "!=", "<", "<=", ">", ">="};
        if (i + 1 >= count) {
            return -1;
        }
        s->op = 0xFF;
        for (uint8_t k = 0; k < 6; k++) {
            if (strcmp(words[i], ops[k]) == 0) {
                s->op = k;
            }
        }
        if (s->op == 0xFF || !parse_u32(words[i + 1], &s->value)) {
            return -1;
        }
        if (i + 2 < count && !parse_number(words[i + 2], &s->number)) {
            return -1;
        }
        return i + 3 >= count ? 1 : -1;
    }
    if (strcmp(w0, "player") == 0 && count == 2 && controller_number(words[1], 1)) {
        g_parse_player = controller_number(words[1], 1) - 1;
        return 0;
    }
    if ((strcmp(w0, "connect") == 0 && (count == 2 || (count == 3 && strcmp(words[2], "real") == 0))) ||
        (strcmp(w0, "disconnect") == 0 && count == 2)) {
        int n = controller_number(words[1], 1);
        if (n == 0) {
            return -1;
        }
        s->kind = K_CONNECT;
        s->sticks[0] = n - 1;
        s->sticks[1] = w0[0] == 'd' ? WL_XB_PORT_OFF : count == 3 ? WL_XB_PORT_AUTO : WL_XB_PORT_ON;
        return 1;
    }
    if (strcmp(w0, "bot") == 0 && count == 3 && strcmp(words[2], "checkpoint") != 0) {
        int n = controller_number(words[1], 1);
        char *end;
        long seed = strtol(words[2], &end, 10);
        if (n == 0 || (strcmp(words[2], "off") != 0 && (*end != '\0' || seed < 0 || seed > 1000000))) {
            return -1;
        }
        s->kind = K_BOT_PLAYER;
        s->sticks[0] = n - 1;
        s->sticks[1] = strcmp(words[2], "off") == 0 ? 0 : (double)seed + 1;
        return 1;
    }
    if ((strcmp(w0, "bot") == 0 && (count == 2 || (count == 3 && strcmp(words[2], "checkpoint") == 0))) ||
        (strcmp(w0, "look") == 0 && count == 2)) {
        s->kind = w0[0] == 'b' ? K_BOT : K_LOOK;
        if (count == 3) {
            snprintf(s->arg, sizeof s->arg, "checkpoint");
        }
        return parse_duration(words[1], s) ? 1 : -1;
    }
    if (strcmp(w0, "screenshot") == 0 && count <= 2) {
        s->kind = K_SCREENSHOT;
        if (count == 2) {
            snprintf(s->arg, sizeof s->arg, "%s", words[1]);
        }
        return 1;
    }
    if (strcmp(w0, "shot") == 0 && count <= 2) {
        // (the host's picture is the software GX's, a screenshot's, but the step lasts the Wii's)
        s->kind = K_SHOT;
        if (count == 2) {
            snprintf(s->arg, sizeof s->arg, "%s", words[1]);
        }
        return 1;
    }
    if (strcmp(w0, "stream") == 0 && ((count == 2 && strcmp(words[1], "off") == 0) ||
                                      ((count == 2 || count == 3) && strcmp(words[1], "on") == 0))) {
        s->kind = K_STREAM;
        s->number = strcmp(words[1], "on") == 0 ? 1 : 0;
        if (count == 3) {
            if (strlen(words[2]) >= 32u) {
                return -1; // (the file header's name: shotstream.h)
            }
            snprintf(s->arg, sizeof s->arg, "%s", words[2]);
        }
        return 1;
    }
    if (strcmp(w0, "dump") == 0 && count == 2) {
        s->kind = K_DUMP;
        snprintf(s->arg, sizeof s->arg, "%s", words[1]);
        return 1;
    }
    if (strcmp(w0, "capture") == 0 && (count == 2 || count == 3)) {
        s->kind = K_CAPTURE;
        if (!parse_number(words[1], &s->number)) {
            return -1;
        }
        if (count == 3) {
            snprintf(s->arg, sizeof s->arg, "%s", words[2]);
        }
        return 1;
    }
    if (strcmp(w0, "repeat") == 0 && count == 2 && atoi(words[1]) >= 1) {
        s->kind = K_REPEAT;
        s->number = atoi(words[1]);
        return 1;
    }
    if (strcmp(w0, "end") == 0 && count == 1) {
        s->kind = K_END;
        return 1;
    }
    if (strcmp(w0, "quit") == 0 && count == 1) {
        s->kind = K_QUIT;
        return 1;
    }
    if (strcmp(w0, "cadence") == 0 && (count == 2 || count == 3)) {
        s->kind = K_CADENCE;
        s->sticks[0] = -1.0; // the phase: either
        if (count == 3) {
            if (strcmp(words[2], "even") != 0 && strcmp(words[2], "odd") != 0) {
                return -1;
            }
            s->sticks[0] = words[2][0] == 'e' ? 0.0 : 1.0;
        }
        if (strcmp(words[1], "wii") == 0) {
            s->number = g_cadence_wii;
            return 1;
        }
        if (strcmp(words[1], "off") == 0) {
            s->number = 0;
            return count == 2 ? 1 : -1;
        }
        return parse_number(words[1], &s->number) && s->number >= 1.0 && s->number <= CADENCE_MAX &&
                       s->number == floor(s->number)
                   ? 1
                   : -1;
    }
    // a title's long step: <name> [<args>] [<timeout>] (its registration is checked when it runs,
    // so a script parses before the title has registered); a built-in verb whose arguments are
    // wrong is a fault, not a title's step
    static const char *const verbs[] = {"wait", "frames", "vblanks", "screen", "focus", "play", "checkpoint", "ticks",
                                        "press", "select", "hold", "down", "up", "release", "stick", "trigger",
                                        "until", "do", "load", "memory", "peek", "player", "connect", "disconnect",
                                        "bot", "look", "screenshot", "shot", "capture", "dump", "repeat", "end", "quit", "log",
                                        "cadence", "stream"};
    for (size_t i = 0; i < WL_ARRAY_COUNT(verbs); i++) {
        if (strcmp(w0, verbs[i]) == 0) {
            return -1;
        }
    }
    if (strlen(w0) < sizeof s->name) {
        s->kind = K_TITLE_STEP;
        snprintf(s->name, sizeof s->name, "%s", w0);
        s->number = -1.0; // the step type's default
        int last = count;
        if (count >= 2 && parse_number(words[count - 1], &s->number)) {
            last = count - 1;
        }
        for (int i = 1; i < last; i++) {
            size_t used = strlen(s->arg);
            snprintf(s->arg + used, sizeof s->arg - used, "%s%s", i > 1 ? " " : "", words[i]);
        }
        return 1;
    }
    return -1;
}

// Parses `text` into `steps` (MAX_STEPS of them): the count, or -1 with `*bad_line`.
static int parse_script(char *text, Step *steps, int *bad_line) {
    int count = 0, depth = 0, number = 0;
    int repeat_start[MAX_NESTING], repeat_count[MAX_NESTING];
    g_parse_player = 0;
    char *line = text;
    while (line != NULL && *line != '\0') {
        char *next = strchr(line, '\n');
        if (next != NULL) {
            *next++ = '\0';
        }
        number++;
        Step st;
        int r = parse_line(line, number, &st);
        line = next;
        if (r == 0) {
            continue;
        }
        if (r < 0 || (st.kind == K_REPEAT && depth == MAX_NESTING) || (st.kind == K_END && depth == 0) ||
            count == MAX_STEPS) {
            *bad_line = number;
            return -1;
        }
        if (st.kind == K_REPEAT) {
            repeat_start[depth] = count;
            repeat_count[depth] = (int)st.number;
            depth++;
        } else if (st.kind == K_END) {
            depth--;
            int start = repeat_start[depth], len = count - start;
            if (count + (repeat_count[depth] - 1) * len > MAX_STEPS) {
                *bad_line = number;
                return -1;
            }
            for (int k = 1; k < repeat_count[depth]; k++) {
                memcpy(&steps[count], &steps[start], (size_t)len * sizeof *steps);
                count += len;
            }
        } else {
            steps[count++] = st;
        }
    }
    if (depth != 0) {
        *bad_line = number;
        return -1;
    }
    return count;
}

int wl_xb_play_parse(const char *text, int *bad_line) {
    size_t n = strlen(text);
    char *copy = malloc(n + 1);
    Step *steps = malloc(MAX_STEPS * sizeof *steps);
    int r = -1;
    *bad_line = 0;
    if (copy != NULL && steps != NULL) {
        memcpy(copy, text, n + 1);
        r = parse_script(copy, steps, bad_line);
    }
    free(copy);
    free(steps);
    return r;
}

// ---- running -----------------------------------------------------------------------------------

static bool number_of(const char *name, int64_t *out) {
    return wl_xb_play_number(name, out);
}

static int64_t tick_now(void) {
    int64_t t = -1;
    return number_of("tick", &t) ? t : -1;
}

static double tick_rate(void) {
    int64_t r = 0;
    return number_of("tick_rate", &r) && r > 0 ? (double)r : 30.0;
}

static void observe(void) {
    char screen[OBSERVED_SIZE], focus[OBSERVED_SIZE];
    if (!wl_xb_play_text("screen", screen, sizeof screen)) {
        screen[0] = '\0';
    }
    if (!wl_xb_play_text("focus", focus, sizeof focus)) {
        focus[0] = '\0';
    }
    int64_t tick = tick_now();
    int64_t checkpoints = 0;
    if (!number_of("checkpoints", &checkpoints)) {
        checkpoints = 0;
    }
    if (!P.observed || strcmp(screen, P.screen) != 0 || strcmp(focus, P.focus) != 0) {
        wl_xb_play_log("screen \"%s\", focus \"%s\" (tick %lld)", screen, focus, (long long)tick);
        snprintf(P.screen, sizeof P.screen, "%s", screen);
        snprintf(P.focus, sizeof P.focus, "%s", focus);
    }
    if (P.observed && (P.tick < 0) != (tick < 0)) {
        wl_xb_play_log("%s (tick %lld)", tick < 0 ? "out of a game" : "in a game", (long long)tick);
    }
    if (P.observed && checkpoints > P.checkpoints) {
        wl_xb_play_log("checkpoint %lld saved (tick %lld)", (long long)checkpoints, (long long)tick);
    }
    // the time played (P.played): the game's tick when a game or a map begins, or a checkpoint
    // ahead is loaded; it goes on, not back, when the game reverts to a checkpoint behind (a death)
    char map[sizeof P.map];
    if (!wl_xb_play_text("map", map, sizeof map)) {
        map[0] = '\0';
    }
    if (tick >= 0) {
        int64_t every = (int64_t)(PROGRESS_SECONDS * tick_rate());
        if (P.last_game_tick < 0 || strcmp(map, P.map) != 0 || tick - P.last_game_tick > TICK_JUMP) {
            if (P.last_game_tick >= 0) {
                // a checkpoint ahead or a new map in a game: the running step's time goes on from here,
                // the jump not counted (until 2026-10-17 a step running across a checkpoint loaded 34000
                // ticks ahead timed out at once)
                P.started_played += tick - P.played;
            }
            P.played = tick;
            P.progress_next = (tick / every + 1) * every;
        } else if (tick > P.last_game_tick) {
            P.played += tick - P.last_game_tick;
        } else if (tick < P.last_game_tick) {
            P.reverts++;
            wl_xb_play_log("the game went back from tick %lld to %lld (a revert, %u so far): the time played goes on "
                           "from %lld", (long long)P.last_game_tick, (long long)tick, (unsigned)P.reverts,
                           (long long)P.played);
        }
        // a cutscene or a long walk logs nothing else for minutes: a line a game minute shows the
        // game moving on (a run's watcher counts these ticks), and a game that stands still shows none
        if (P.played >= P.progress_next) {
            wl_xb_play_log("played to tick %lld (the game's tick %lld)", (long long)P.played, (long long)tick);
            P.progress_next = (P.played / every + 1) * every;
        }
    }
    P.last_game_tick = tick;
    snprintf(P.map, sizeof P.map, "%s", map);
    P.tick = tick;
    P.checkpoints = checkpoints;
    P.observed = true;
}

// The cadence (play.h): `n` vertical blanks a frame at least (0 or 1: none)
static void cadence_set(uint32_t n, const char *by) {
    if (n <= 1u) {
        n = 0;
    }
    if (P.cadence_off && n != 0) {
        wl_xb_play_log("cadence %u (%s): off (WL_XB_WII_CADENCE=0 or the file nocadence)", (unsigned)n, by);
        return;
    }
    if (n == P.cadence) {
        return;
    }
    P.cadence = n;
    P.cadence_vb = 0;
    if (n == 0) {
        P.cadence_phase = -1;
        wl_xb_play_log("cadence: off (%s): frames as the title runs them", by);
    } else {
        wl_xb_play_log("cadence: every frame at least %u vertical blanks (%s)%s", (unsigned)n, by,
                       n == g_cadence_wii ? ": the Wii's (the title's frame there)" : "");
    }
}

void wl_xb_play_set_wii_frame(uint32_t vblanks) {
    g_cadence_wii = vblanks < 2u ? 2u : vblanks > CADENCE_MAX ? CADENCE_MAX : vblanks;
}

// At the title's frame point: the frame waits (asleep, the others run) until `cadence` vertical
// blanks have passed since the last frame's, as a console too slow for the title's rate would make
// it. The deterministic mode's vblanks are its clock's: two runs still match.
static void cadence_wait(void) {
    uint32_t n = P.cadence;
    if (n == 0) {
        return;
    }
    int64_t tick = -1;
    if (P.cadence_phase >= 0 && number_of("tick", &tick) && tick >= 0) {
        if (P.cadence_tick < 0 || tick < P.cadence_tick || tick - P.cadence_tick > TICK_JUMP) {
            P.cadence_align = true; // the game's time begins here (a game, a load, a revert)
            P.cadence_hold = 0;
            P.cadence_tries = 0;
        }
        P.cadence_tick = tick;
        if (P.cadence_hold != 0) {
            P.cadence_hold--;
        } else if (P.cadence_align && n > 2u) {
            if ((int)(tick & 1) == P.cadence_phase || P.cadence_tries >= 3u) {
                P.cadence_align = false;
            } else {
                n = 2u; // this frame 1 tick: the frames after on the other parity
                P.cadence_hold = 2;
                P.cadence_tries++;
                P.cadence_moves++;
                wl_xb_play_log("cadence: tick %lld at the frame point, a frame of 2 vertical blanks to move to %s "
                               "ticks", (long long)tick, P.cadence_phase ? "odd" : "even");
            }
        }
    } else if (P.cadence_phase >= 0) {
        P.cadence_tick = -1;
    }
    if (P.cadence_vb != 0) {
        bool waited = false;
        // (bounded: a wait that cannot sleep, a service thread's, returns at once)
        for (uint32_t i = 0; i < 2u * n + 2u && wl_xb_vblank_count() - P.cadence_vb < n; i++) {
            (void)wl_xb_vblank_wait(100);
            waited = true;
        }
        P.cadence_waits += waited ? 1u : 0u;
    }
    P.cadence_frames++;
    P.cadence_vb = wl_xb_vblank_count();
}

// the cadence's frames at the script's end (the frames before it was set not counted)
static void cadence_report(void) {
    if (P.cadence_frames != 0) {
        wl_xb_play_log("cadence: %u frames, %u of them waited for their %u vertical blanks; %u moved a tick",
                       (unsigned)P.cadence_frames, (unsigned)P.cadence_waits, (unsigned)P.cadence,
                       (unsigned)P.cadence_moves);
    }
}

static void stop(const char *why) {
    const Step *s = &P.steps[P.current];
    // (a warning in the lean build, whose log takes no info lines: lean.h)
    WL_LOG(WL_XB_LEAN ? WL_LOG_LEVEL_WARN : WL_LOG_LEVEL_INFO, TAG,
           "test_input: script stopped at line %d (%s): %s; screen \"%s\", focus \"%s\", tick %lld", s->line, s->text,
           why, P.screen, P.focus, (long long)P.tick);
    P.finished = true;
}

static void next_step(void) {
    P.current++;
    P.started = false;
    if (P.current >= P.count) {
        cadence_report();
        wl_xb_play_log("script finished");
        P.finished = true;
    }
}

static void buttons_held(WlXboxPad *pad, const Step *s) {
    pad->buttons |= s->digital;
    for (unsigned i = 0; i < WL_XBOX_PAD_ANALOG_COUNT; i++) {
        if (s->analog & (1u << i)) {
            pad->analog[i] = 255;
        }
    }
    if (s->stick_dirs & 0x01) {
        pad->thumb[WL_XBOX_PAD_LY] = 32767;
    }
    if (s->stick_dirs & 0x02) {
        pad->thumb[WL_XBOX_PAD_LY] = -32767;
    }
    if (s->stick_dirs & 0x04) {
        pad->thumb[WL_XBOX_PAD_LX] = -32767;
    }
    if (s->stick_dirs & 0x08) {
        pad->thumb[WL_XBOX_PAD_LX] = 32767;
    }
    if (s->stick_dirs & 0x10) {
        pad->thumb[WL_XBOX_PAD_RY] = 32767;
    }
    if (s->stick_dirs & 0x20) {
        pad->thumb[WL_XBOX_PAD_RY] = -32767;
    }
    if (s->stick_dirs & 0x40) {
        pad->thumb[WL_XBOX_PAD_RX] = -32767;
    }
    if (s->stick_dirs & 0x80) {
        pad->thumb[WL_XBOX_PAD_RX] = 32767;
    }
}

static void buttons_released(WlXboxPad *pad, const Step *s) {
    pad->buttons &= (uint16_t)~s->digital;
    for (unsigned i = 0; i < WL_XBOX_PAD_ANALOG_COUNT; i++) {
        if (s->analog & (1u << i)) {
            pad->analog[i] = 0;
        }
    }
    if (s->stick_dirs & 0x0F) {
        pad->thumb[WL_XBOX_PAD_LX] = pad->thumb[WL_XBOX_PAD_LY] = 0;
    }
    if (s->stick_dirs & 0xF0) {
        pad->thumb[WL_XBOX_PAD_RX] = pad->thumb[WL_XBOX_PAD_RY] = 0;
    }
}

// a press and the release after it, each phase long enough for a slow title to see; true once a
// release has lasted long enough (a press is done)
static bool press_phase(WlXboxPad *pad, const Step *s) {
    uint32_t reports = wl_xb_input_reports(s->player);
    uint64_t now = wl_xb_time_us();
    int64_t frame = -1;
    bool has_frame = number_of("frame", &frame);
    bool long_enough = reports - P.phase_reports >= PRESS_REPORTS && now - P.phase_us >= PRESS_MS * 1000u &&
                       (!has_frame || frame - P.phase_frame >= PRESS_FRAMES);
    bool done = false;
    if (long_enough) {
        // the press ends, or the release after it: the next press begins at the next frame, so a
        // step that looks before each press (select) sees the title after the release
        done = !P.pressed;
        P.pressed = !P.pressed;
        P.phase_reports = reports;
        P.phase_us = now;
        P.phase_frame = frame;
    }
    if (P.pressed && !done) {
        buttons_held(pad, s);
    }
    return done;
}

static int16_t stick_value(double v) {
    if (v > 1.0) {
        v = 1.0;
    }
    if (v < -1.0) {
        v = -1.0;
    }
    return (int16_t)(v * 32767.0);
}

// the step's elapsed time in its unit: seconds (the script's clock; in a game the game's time
// played when the step began in one), frames, ticks (played)
static double elapsed(const Step *s) {
    bool in_game = P.started_tick >= 0 && P.tick >= 0 && P.played >= P.started_played;
    switch (s->unit) {
    case DUR_FRAMES:
        return (double)(P.frames - P.started_frame);
    case DUR_TICKS:
        return in_game ? (double)(P.played - P.started_played) : 0.0;
    default:
        if (in_game) {
            return (double)(P.played - P.started_played) / tick_rate();
        }
        return P.clock - P.started_clock;
    }
}

// the bot's clock in milliseconds: the game's time played (the same input at the same tick, and
// after a revert other input than the play that ended in it), else the script's clock
static uint64_t bot_ms(void) {
    return P.tick >= 0 ? (uint64_t)((double)P.played * 1000.0 / tick_rate()) + 1u : (uint64_t)(P.clock * 1000.0);
}

static bool memory_holds(const Step *s, uint32_t *value) {
    if (!wl_xb_range_ok(s->address, s->size)) {
        return false;
    }
    uint32_t v = s->size == 1 ? wl_xb_rd8(s->address) : s->size == 2 ? wl_xb_rd16(s->address) : wl_xb_rd32(s->address);
    v &= s->mask;
    *value = v;
    switch (s->op) {
    case 0:
        return v == s->value;
    case 1:
        return v != s->value;
    case 2:
        return v < s->value;
    case 3:
        return v <= s->value;
    case 4:
        return v > s->value;
    default:
        return v >= s->value;
    }
}

// The run's name before every output's (wl_xb_play_run_name): kept outside P, which the harness's start clears
static char g_run_prefix[WL_XB_PLAY_RUN_PREFIX_MAX + 2];

void wl_xb_play_run_name(const char *run) {
    size_t n = 0;

    g_run_prefix[0] = '\0';
    // (shotkey.c's rule for its sets: the same prefix)
    for (const char *c = run != NULL ? run : ""; *c != '\0' && n < WL_XB_PLAY_RUN_PREFIX_MAX; c++) {
        bool ok = (*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || *c == '_' ||
                  *c == '-' || *c == '.';
        g_run_prefix[n++] = ok ? *c : '_';
    }
    if (n != 0u) {
        g_run_prefix[n++] = '_';
        g_run_prefix[n] = '\0';
        WL_LOG_I(TAG, "outputs: named %s<name> (the run's name, run=): pictures, streams, captures, dumps, "
                 "profiles", g_run_prefix);
    }
}

const char *wl_xb_play_run_prefix(void) {
    return g_run_prefix;
}

void wl_xb_play_out_name(char *out, size_t cap, const char *name) {
    size_t p = strlen(g_run_prefix);
    if (cap == 0) {
        return;
    }
    // the prefix (unless the name has it) and the name, cut at cap (copied, not snprintf: inlined at -O3 into a
    // small buffer, GCC warns of the cut it is meant to make)
    const char *s = name != NULL ? name : "";
    size_t at = 0;
    if (s[0] != '\0' && p != 0 && strncmp(s, g_run_prefix, p) != 0) {
        at = p < cap - 1u ? p : cap - 1u;
        memcpy(out, g_run_prefix, at);
    }
    size_t n = strlen(s);
    if (n > cap - 1u - at) {
        n = cap - 1u - at;
    }
    memcpy(out + at, s, n);
    out[at + n] = '\0';
}

static void shot_path(char *out, size_t cap, const char *name, const char *ext) {
    char n[96];
    if (name[0] != '\0') {
        wl_xb_play_out_name(n, sizeof n, name);
    } else {
        snprintf(n, sizeof n, "%sshot_%04u", g_run_prefix, (unsigned)P.shots);
    }
    P.shots++;
    if (snprintf(out, cap, "%s/%s.%s", P.out_dir, n, ext) >= (int)cap) {
        snprintf(out, cap, "%s.%s", n, ext); // (a folder too long for the name: the current one)
    }
}

#if defined(WL_XBRT_HAVE_GXSOFT)
// The host's picture files, written by a thread of their own: the PNG is made on the thread that drew the
// frame (inside the present, the guest lock's holder), its file opened and written here. The file's open waited 30 s
// and more on the host's disk under load (DOA3's runs with a screenshot a minute: the guest lock held in the present
// all that time, then the freeze watch's "no new frame for 30 s", once at 466 s and once at 866 s). A quit waits for
// the files queued. The queue full, its thread not made, or WL_XB_SHOTWRITEOLD=1: written on the drawing thread, as
// before. The PNG's memory is the host's (out of the heap's count and cap, as the software GX's).
enum { SHOT_FILES = 8, SHOT_WRITER_STACK = 64 * 1024 };
typedef struct ShotFile {
    char path[WL_FS_PATH_MAX];
    uint8_t *png;
    size_t len;
    char note[96]; // the log line's end: "(640x480, frame N, GX frame M)"
} ShotFile;
static struct {
    WlPlatformMutex m;
    WlPlatformCond c;
    WlPlatformThread th;
    int state;           // 0 not tried, 1 running, -1 not made (or the switch)
    uint32_t head, count; // the queue
    uint32_t busy;        // queued or being written
    ShotFile q[SHOT_FILES];
} g_sw;
static uint8_t g_sw_stack[SHOT_WRITER_STACK] __attribute__((aligned(32)));
// (counted while a frame is being kept, from before its shot_frames is cleared to after its file is with the writer or
// written: a quit that sees the screenshot done also sees its file, whichever thread presents; shot_files_busy)
static uint32_t g_shot_making;

static void shot_file_write(const ShotFile *f) {
    WlPlatformFile *file = NULL;
    uint64_t t0 = wl_platform_time_us();
    if (wl_platform_fs_open(f->path, WL_FILE_WRITE_NEW, &file) == WL_OK) {
        wl_platform_fs_write(file, f->png, (uint32_t)f->len);
        wl_platform_fs_close(file);
        wl_xb_play_log("screenshot %s %s", f->path, f->note);
        uint64_t us = wl_platform_time_us() - t0;
        if (us >= 1000000u) {
            wl_xb_play_log("screenshot: its file took %u ms to open and write", (unsigned)(us / 1000u));
        }
    } else {
        wl_xb_play_log("screenshot: cannot write %s", f->path);
    }
}

static void *shot_writer_main(void *arg) {
    (void)arg;
#if defined(__linux__)
    (void)prctl(PR_SET_NAME, "shotwriter", 0, 0, 0);
#endif
    for (;;) {
        ShotFile f;
        wl_platform_mutex_lock(g_sw.m);
        while (g_sw.count == 0) {
            wl_platform_cond_wait(g_sw.c, g_sw.m);
        }
        f = g_sw.q[g_sw.head];
        g_sw.head = (g_sw.head + 1u) % SHOT_FILES;
        g_sw.count--;
        wl_platform_mutex_unlock(g_sw.m);
        shot_file_write(&f);
        free(f.png);
        wl_platform_mutex_lock(g_sw.m);
        g_sw.busy--;
        wl_platform_mutex_unlock(g_sw.m);
    }
    return NULL;
}

// The file to the writer (it frees png), or false: write it here
static bool shot_file_hand(const ShotFile *f) {
    if (g_sw.state == 0) {
        const char *old = getenv("WL_XB_SHOTWRITEOLD");
        g_sw.state = -1;
        if (old != NULL && old[0] != '\0' && strcmp(old, "0") != 0) {
            WL_LOG_I(TAG, "WL_XB_SHOTWRITEOLD: the screenshots' files written by the thread that drew them, as before");
        } else if (wl_platform_mutex_create(&g_sw.m) == WL_OK) {
            if (wl_platform_cond_create(&g_sw.c) == WL_OK) {
                if (wl_platform_thread_create(&g_sw.th, shot_writer_main, NULL, g_sw_stack, sizeof g_sw_stack,
                                              WL_THREAD_PRIO_MAIN) == WL_OK) {
                    (void)wl_platform_thread_detach(g_sw.th);
                    g_sw.state = 1;
                    WL_LOG_I(TAG, "screenshots: their files written by a thread of their own, off the guest lock");
                } else {
                    WL_LOG_W(TAG, "screenshots: no thread for their files: written by the thread that drew them");
                    wl_platform_cond_destroy(g_sw.c);
                    wl_platform_mutex_destroy(g_sw.m);
                }
            } else {
                wl_platform_mutex_destroy(g_sw.m);
            }
        }
    }
    if (g_sw.state != 1) {
        return false;
    }
    bool queued = false;
    wl_platform_mutex_lock(g_sw.m);
    if (g_sw.count < SHOT_FILES) {
        g_sw.q[(g_sw.head + g_sw.count) % SHOT_FILES] = *f;
        g_sw.count++;
        g_sw.busy++;
        queued = true;
        wl_platform_cond_signal(g_sw.c);
    }
    wl_platform_mutex_unlock(g_sw.m);
    return queued;
}

// Picture files queued or being written (a quit waits for them)
static uint32_t shot_files_busy(void) {
    uint32_t n = __atomic_load_n(&g_shot_making, __ATOMIC_SEQ_CST);
    if (g_sw.state == 1) {
        wl_platform_mutex_lock(g_sw.m);
        n += g_sw.busy;
        wl_platform_mutex_unlock(g_sw.m);
    }
    return n;
}

// the host: the software GX draws two frames (the first may begin mid-frame), the second is kept
static void shot_frame_take(void *user, const uint8_t *rgba, uint32_t w, uint32_t h) {
    (void)user;
    if (P.shot_aim) {
        // (a set's: the frame of the index the capture's beginning chose, its frame_0001; the end_frame's own
        // index, as the console's shot takes it)
        uint32_t index = wl_gx_frame_index();
        if (P.shot_frames <= 0 || !P.shot_target_set || (int32_t)(index - P.shot_target) < 0) {
            return;
        }
        P.shot_frames = 0;
        P.shot_taken = index;
    } else if (P.shot_frames <= 0 || --P.shot_frames > 0) {
        return;
    }
    // a screen shows no alpha: the EFB's destination alpha (which blending reads) is not the picture
    size_t bytes = (size_t)w * h * 4u;
    wl_platform_heap_exempt(true); // (the host's own memory, as the software GX's)
    uint8_t *opaque = malloc(bytes);
    if (opaque == NULL) {
        wl_platform_heap_exempt(false);
        wl_xb_play_log("screenshot: no memory for %ux%u", (unsigned)w, (unsigned)h);
        return;
    }
    memcpy(opaque, rgba, bytes);
    for (size_t i = 3; i < bytes; i += 4) {
        opaque[i] = 0xFF;
    }
    uint8_t *png = NULL;
    size_t len = 0;
    WlResult encoded = wl_png_encode(opaque, w, h, &png, &len);
    wl_platform_heap_exempt(false);
    free(opaque);
    if (encoded == WL_OK) {
        // (the file by the writer thread above, off the guest lock)
        ShotFile f;
        snprintf(f.path, sizeof f.path, "%s", P.shot_path);
        snprintf(f.note, sizeof f.note, "(%ux%u, frame %u, GX frame %u)", (unsigned)w, (unsigned)h,
                 (unsigned)P.frames, (unsigned)wl_gx_frame_index());
        f.png = png;
        f.len = len;
        if (!shot_file_hand(&f)) {
            shot_file_write(&f);
            free(png);
        }
    }
    P.shot_tv_due = P.shot_tv_state != NULL && *P.shot_tv_state == 1;
}

static void shot_draw_log(void *user, const WlGxSoftDraw *d) { // (WL_XB_SHOT_DRAWS: screenshot below)
    (void)user;
    wl_xb_play_log("shot draw %u: prim %u verts %u tris %u culled %u clipped %u pixels %u z_failed %u alpha_failed %u "
                   "written %u issues %x box %.0f %.0f %.0f %.0f", (unsigned)d->index, (unsigned)d->prim,
                   (unsigned)d->vertices, (unsigned)d->triangles, (unsigned)d->culled, (unsigned)d->clipped,
                   (unsigned)d->pixels, (unsigned)d->z_failed, (unsigned)d->alpha_failed, (unsigned)d->written,
                   (unsigned)d->issues, (double)d->x0, (double)d->y0, (double)d->x1, (double)d->y1);
}

static void shot_frame(void *user, const uint8_t *rgba, uint32_t w, uint32_t h) {
    __atomic_add_fetch(&g_shot_making, 1u, __ATOMIC_SEQ_CST);
    shot_frame_take(user, rgba, w, h);
    __atomic_sub_fetch(&g_shot_making, 1u, __ATOMIC_SEQ_CST);
}

// the host: the software GX's model of the display copy of the frame shot_frame kept (gxsoft.h), the picture
// the TV would show, decoded as the console's set decodes its XFB (<set>_tv.png beside its picture)
static void shot_tv(void *user, const uint8_t *yuyv, uint32_t w, uint32_t lines) {
    (void)user;
    if (!P.shot_tv_due) {
        return;
    }
    P.shot_tv_due = false;
    uint8_t *rgba = malloc((size_t)w * lines * 4u);
    uint8_t *png = NULL;
    size_t len = 0;
    if (rgba == NULL) {
        wl_xb_play_log("tv: no memory for %ux%u", (unsigned)w, (unsigned)lines);
        return;
    }
    for (uint32_t y = 0; y < lines; y++) {
        wl_xfb_decode_line(yuyv + (size_t)y * w * 2u, w, rgba + (size_t)y * w * 4u, 4u, false);
    }
    WlResult encoded = wl_png_encode(rgba, w, lines, &png, &len);
    free(rgba);
    WlPlatformFile *f = NULL;
    if (encoded == WL_OK && wl_platform_fs_open(P.shot_tv_path, WL_FILE_WRITE_NEW, &f) == WL_OK) {
        wl_platform_fs_write(f, png, (uint32_t)len);
        wl_platform_fs_close(f);
        if (P.shot_tv_state != NULL) {
            *P.shot_tv_state = 2;
        }
        wl_xb_play_log("tv %s (%ux%u, GX frame %u: the software GX's display copy into an XFB, decoded)", P.shot_tv_path,
                       (unsigned)w, (unsigned)lines, (unsigned)wl_gx_frame_index());
    } else {
        wl_xb_play_log("tv: cannot write %s", P.shot_tv_path);
    }
    free(png);
}
#endif

void wl_xb_play_tv_shot(bool on) {
    g_tv_on = on;
    if (!on) {
        WL_LOG_I("play", "notvshot: the sets take no picture of what the TV showed");
    }
}

// Guest RAM, physical page 0 up, into <name>.bin in the output folder (a host run and a Wii run
// compared byte for byte). Each page is copied out on this thread (the guest lock's holder, so the
// pages are of one moment), so a page that faults in does so here and not inside the card's
// driver; a page with no frame and nothing in the swap file (never touched, or all zero) is written
// as zeros without being brought in. The file is the log's writer's (log_writer.h): this thread
// waits for it only past the stream's 2 MB.
static void dump_ram(const char *name) {
    char path[WL_FS_PATH_MAX];
    shot_path(path, sizeof path, name, "bin");
    WlLogStream *f = wl_platform_log_stream_open(path);
    if (f == NULL) {
        wl_xb_play_log("dump: cannot write %s", path);
        return;
    }
    static uint8_t zero[WL_XB_PAGE];
    uint32_t held = 0;
    for (uint32_t p = 0; p < g_xb_ram_pages; p++) {
        if (g_xb_pg_frames != 0 && g_xb_pg_frame[p] == 0 && g_xb_pg_slot[p] == 0) {
            (void)wl_platform_log_stream_write(f, zero, sizeof zero);
        } else {
            (void)wl_platform_log_stream_write(f, wl_xb_phys_ptr(p * WL_XB_PAGE), WL_XB_PAGE);
            held++;
        }
    }
    wl_platform_log_stream_close(f);
    wl_xb_play_log("dump %s: %u pages, %u held data", path, (unsigned)g_xb_ram_pages, (unsigned)held);
}

// `aim`: a set's picture, the frame the capture's beginning chooses (P.shot_target) and not the second; `tv`: a
// set's TV state (set_tv, lite_tv), the model of the display copy too (NULL: none)
static void screenshot(const char *name, bool aim, int *tv) {
#if defined(WL_XBRT_HAVE_GXSOFT)
    if (wl_gxsoft_attached()) {
        wl_xb_play_log("screenshot: one is being taken");
        return;
    }
    shot_path(P.shot_path, sizeof P.shot_path, name, "png");
    static WlGxSoftConfig cfg;
    cfg.frame = shot_frame;
    // (a diagnostic: WL_XB_SHOT_DRAWS=1 logs what the software GX made of each primitive drawn
    // while a screenshot is taken)
    cfg.draw = getenv("WL_XB_SHOT_DRAWS") != NULL ? shot_draw_log : NULL;
    // (a set's: what the TV would show too, beside it; the display copy as the console's, wl_gxsoft_display_copy_default)
    cfg.tv = tv != NULL && g_tv_on ? shot_tv : NULL;
    P.shot_tv_state = cfg.tv != NULL ? tv : NULL;
    P.shot_tv_due = false;
    if (cfg.tv != NULL) {
        char own[96];
        wl_xb_play_out_name(own, sizeof own, name);
        int n = snprintf(P.shot_tv_path, sizeof P.shot_tv_path, "%s/%s_tv.png", P.out_dir, own);
        if (n <= 0 || (size_t)n >= sizeof P.shot_tv_path) {
            snprintf(P.shot_tv_path, sizeof P.shot_tv_path, "%s_tv.png", own);
        }
    }
    P.shot_frames = 2;
    P.shot_aim = aim;
    P.shot_target_set = false;
    // (the software GX is the host's alone: kept out of the host heap's count, mem_census.h)
    wl_platform_heap_exempt(true);
    WlResult attached = wl_gxsoft_attach(&cfg);
    wl_platform_heap_exempt(false);
    if (attached != WL_OK) {
        wl_xb_play_log("screenshot: the software GX did not start");
        P.shot_frames = 0;
    }
#else
    (void)aim;
    (void)tv;
    char path[WL_FS_PATH_MAX];
    shot_path(path, sizeof path, name, "cap");
    wl_xb_gpu_capture(path, 1, 0);
    wl_xb_play_log("screenshot %s (a one-frame capture: xbox_nv2a_replay %s --png-gx DIR)", path, path);
#endif
}

// The stream of pictures (the steps `stream on` / `stream off`, shotstream.h): live from `stream on` to `stream off`
// (frames taken), open until the writer has closed its file (g_ss_open: atomic, cleared by the writer)
static WlShotStream g_ss;
static bool g_ss_live, g_ss_open, g_ss_stopping;
static double g_ss_stop_clock;
static uint32_t g_ss_streams;

#if defined(__wii__)
// The console's own picture (the step shot): the next finished frame copied out of the EFB
// (wl_gx_shot_request), then written as a 24-bit BMP to shots/<name>.bmp in the title folder. Its
// 1.2 MB are asked for at the step and given back when the file is written. The copy out of the
// EFB is the game thread's; the BMP's rows and the file (the shots folder made too) are the log's
// writer's (log_writer.h: a game thread held the guest lock a second in the SD card's driver).
//
// The bands' memory is had once, before the guest's frames take the heap's rest (wl_xb_play_shot_reserve):
// a console run's heap ended 77% fragmented, and 13 of its 21 shots found no 40 KB band (it had 1 MB and more free).
// One shot at a time has it (g_shot_busy: taken by the game thread, given back when the writer has written
// the file); one asked for meanwhile waits for it (below; "shotheap": it asks the heap), and with "shotold"
// every shot asks the heap, as all did before 2026-10-27.
static uint8_t *g_shot_block;
static uint32_t g_shot_block_bytes;
static bool g_shot_busy; // (atomic: given back by the log's writer)
// The TV's picture (a set's: the XFB its frame went to, xfb.h) in the reserve too, after the bands: the XFB is
// handed back to be drawn again two frames later (two XFBs), while the bands may still wait for the writer, so
// the two are had together, once (the reserve's 1.2 MB and the XFB's 600 KB: out of the frames, as the bands).
// g_tv_busy: the grab's or the writer's until the BMP is written.
static uint8_t *g_tv_block;
static uint32_t g_tv_block_bytes;
static bool g_tv_busy; // (atomic: given back by the log's writer)
static uint32_t g_tv_taken, g_tv_missed;
static uint32_t g_shot_reserve_used, g_shot_heap_used;
// The heap's budget (2026-10-27): two shots asked the heap for their 1.2 MB while the first one's
// bands waited 100 s on the log's writer, the heap's lent frames went to them for good, and the heap fell to
// 210 KB free (largest 33 KB): 8 shots and the SD card's buffer failed. A shot that finds the reserve busy now
// waits for it (SHOT_WAIT_S at most, then it is skipped); the title folder's "shotheap" asks the heap as before.
#define SHOT_WAIT_S 30.0
static bool g_shot_heap_ok;  // "shotheap"
static bool g_shot_stale_old; // "shotstaleold": a set's picture as done as soon as the last shot's was (shot_begin)
static bool g_shot_waiting;  // the step `shot` waits for the reserve
static uint32_t g_shot_waits, g_shot_skipped;
// a withdrawn shot's reserve, kept for a GPU that had not passed its copy: free again once the GX frame
// that was being built then is retired (the copy, if it was queued, is behind it)
static bool g_shot_withdrawn;
static uint32_t g_shot_withdrawn_frame;

// The reserve lent to the guest's frames while it is idle (frame_lend.h, since 2026-10-30): its block is one of the
// paging's frame pools (boot.c: wl_xb_play_shot_pool), taken back whole by the first picture that needs it (the
// play thread, the guest lock held; or the next vertical blank's hook, the guest lock held, for a taker without it,
// which waits meanwhile as for a busy reserve), and lent again once it has been idle SHOT_LEND_IDLE vertical blanks.
// A take that fails (a page pinned or in I/O in it) is tried again at each vertical blank. A census: 1
// picture in a 5-minute stream run, 31 in its 26-minute testing run; the reserve 1800 KB of frames the rest of the
// time. Taking the reserve and lending it both hold g_shot_busy and g_tv_busy, so neither a picture nor the TV's
// grab writes it while it is lent. Off ("shotlendold"): held idle out of the frames, as before.
#define SHOT_LEND_IDLE 1800u // (30 s at 60 Hz: a testing script's shots 10 s apart take it back once)
static bool g_shot_lend_on;   // asked for (wl_xb_play_shot_lend_set)
static WlXbLend g_shot_lend;  // started (wl_xb_play_shot_pool_start)
static bool g_shot_lend_want; // a taker found it lent without the guest lock: the hook takes it back
static uint32_t g_shot_idle;  // vertical blanks idle and not lent

static void shot_census(void *user, WlMemCensusReport *out) {
    (void)user;
    // (lent or not, the pool's bytes are the census's frames once it is one of them)
    out->bytes = g_shot_lend.up ? 0u : (size_t)g_shot_block_bytes + g_tv_block_bytes;
    // (the TV's pictures: taken of asked for)
    snprintf(out->note, sizeof out->note, "%u shots, %u heap, %u waited, %u skipped, tv %u/%u", (unsigned)g_shot_reserve_used,
             (unsigned)g_shot_heap_used, (unsigned)g_shot_waits, (unsigned)g_shot_skipped, (unsigned)g_tv_taken,
             (unsigned)(g_tv_taken + g_tv_missed));
}

// (its own row, its bytes the frames': lent now or not, the times lent and taken back, takes refused, the longest)
static void shot_lend_census(void *user, WlMemCensusReport *out) {
    (void)user;
    snprintf(out->note, sizeof out->note, "%s; lent %u, back %u, %u refused, %u ms", g_shot_lend.lent ? "lent" : "held",
             (unsigned)g_shot_lend.gives, (unsigned)g_shot_lend.takes, (unsigned)g_shot_lend.refusals,
             (unsigned)((g_shot_lend.take_us_max + 999u) / 1000u));
}

// The reserve's for a picture: g_shot_busy taken, and the block back from the guest's frames when it was lent
// (the guest lock held; without it the next vertical blank takes it back, and this is false meanwhile)
static bool shot_claim(void) {
    if (__atomic_exchange_n(&g_shot_busy, true, __ATOMIC_ACQUIRE)) {
        return false;
    }
    g_shot_idle = 0;
    if (!g_shot_lend.lent) {
        return true;
    }
    if (!wl_xb_lock_held() || __atomic_exchange_n(&g_tv_busy, true, __ATOMIC_ACQUIRE)) {
        g_shot_lend_want = true;
        __atomic_store_n(&g_shot_busy, false, __ATOMIC_RELEASE);
        return false;
    }
    bool back = wl_xb_lend_take(&g_shot_lend);
    __atomic_store_n(&g_tv_busy, false, __ATOMIC_RELEASE);
    if (!back) {
        g_shot_lend_want = true; // (again at the next vertical blank)
        __atomic_store_n(&g_shot_busy, false, __ATOMIC_RELEASE);
        return false;
    }
    g_shot_lend_want = false;
    wl_xb_play_log("shot: the reserve's %u KB back from the guest's frames (take %u, the longest %u ms; %u changed "
                   "pages moved in all)",
                   (unsigned)(g_shot_lend.frames * (WL_XB_PAGE >> 10)), (unsigned)g_shot_lend.takes,
                   (unsigned)((g_shot_lend.take_us_max + 999u) / 1000u), (unsigned)g_shot_lend.moved);
    return true;
}

// (the vertical blank's hook, the guest lock held) the reserve taken back for a taker that asked without the guest
// lock, or lent once idle long enough
static void shot_lend_vblank(void *user) {
    (void)user;
    if (!g_shot_lend.up) {
        return;
    }
    if (g_shot_lend.lent) {
        if (g_shot_lend_want && shot_claim()) {
            __atomic_store_n(&g_shot_busy, false, __ATOMIC_RELEASE); // (the taker's next look has it)
        }
        return;
    }
    if (g_ss_live || g_shot_withdrawn || __atomic_load_n(&g_shot_busy, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_tv_busy, __ATOMIC_ACQUIRE)) {
        g_shot_idle = 0;
        return;
    }
    if (++g_shot_idle < SHOT_LEND_IDLE) {
        return;
    }
    if (__atomic_exchange_n(&g_shot_busy, true, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (!__atomic_exchange_n(&g_tv_busy, true, __ATOMIC_ACQUIRE)) {
        wl_xb_lend_give(&g_shot_lend);
        __atomic_store_n(&g_tv_busy, false, __ATOMIC_RELEASE);
    }
    g_shot_idle = 0;
    __atomic_store_n(&g_shot_busy, false, __ATOMIC_RELEASE);
}

void wl_xb_play_shot_lend_set(bool on) {
    g_shot_lend_on = on;
    if (!on) {
        WL_LOG_I("play", "shotlendold: the shot reserve held idle, out of the guest's frames");
    }
}

bool wl_xb_play_shot_pool(void **base, uint32_t *bytes) {
    if (!g_shot_lend_on || g_shot_block == NULL || ((uintptr_t)g_shot_block & (WL_XB_PAGE - 1u)) != 0u) {
        return false;
    }
    *base = g_shot_block;
    *bytes = (g_shot_block_bytes + g_tv_block_bytes + WL_XB_PAGE - 1u) & ~(WL_XB_PAGE - 1u);
    return true;
}

void wl_xb_play_shot_pool_start(uint32_t first, uint32_t frames) {
    WlResult r = wl_xb_lend_start(&g_shot_lend, first, frames);
    if (r != WL_OK) {
        WL_LOG_W("play", "shot: the reserve's frames not lent (%s): held idle", wl_result_name(r));
        return;
    }
    if (wl_xb_service_add_vblank_hook(shot_lend_vblank, NULL) != WL_OK) {
        WL_LOG_W("play", "shot: no vertical blank's hook left: the reserve held idle");
        return; // (started, never lent: the reserve's alone)
    }
    (void)wl_mem_census_add("shot lend", shot_lend_census, NULL);
    WL_LOG_I("play", "shot: the reserve's %u KB (frames %u-%u) lent to the guest's frames once idle %u vertical "
                     "blanks, taken back by a picture (shotlendold: held idle)",
             (unsigned)(frames * (WL_XB_PAGE >> 10)), (unsigned)first, (unsigned)(first + frames - 1u),
             (unsigned)SHOT_LEND_IDLE);
}

void wl_xb_play_shot_reserve(bool on) {
    WlVideoInfo vi;

    if (!on || g_shot_block != NULL) {
        if (!on) {
            WL_LOG_I("play", "shotold: each shot asks the heap for its bands");
        }
        return;
    }
    wl_platform_video_info(&vi);
    uint32_t h = vi.efb_height != 0u ? vi.efb_height : 480u, w = 640u;
    uint32_t count = (h + SHOT_ROWS - 1u) / SHOT_ROWS;
    count = count < SHOT_BANDS ? count : SHOT_BANDS;
    uint32_t bytes = count * wl_gx_tex_bytes(WL_GX_TEX_RGBA8, w, SHOT_ROWS);
    uint32_t tv = g_tv_on ? (wl_platform_video_xfb_bytes() + 31u) & ~31u : 0u;
    // (whole pages when it is to be lent to the guest's frames: a frame pool, boot.c)
    size_t whole = ((size_t)bytes + tv + WL_XB_PAGE - 1u) & ~(size_t)(WL_XB_PAGE - 1u);
    g_shot_block = g_shot_lend_on ? memalign(WL_XB_PAGE, whole) : memalign(32, (size_t)bytes + tv);
    g_shot_block_bytes = g_shot_block != NULL ? bytes : 0u;
    if (g_shot_block == NULL) {
        WL_LOG_W("play", "shot: no memory for the bands' %u KB (each shot asks the heap)", (unsigned)((bytes + tv) >> 10));
        return;
    }
    g_tv_block = tv != 0u ? g_shot_block + bytes : NULL;
    g_tv_block_bytes = tv;
    (void)wl_mem_census_add("shot", shot_census, NULL);
}

// Whether a shot can begin now without the heap: the reserve free (a withdrawn shot's given back once the GPU
// passed it), or no reserve to wait for, or "shotheap"
static bool shot_reserve_ready(void) {
    if (g_ss_live) {
        return true; // (the stream has the reserve: a picture asked for now is its frame, shot_begin)
    }
    if (g_shot_block == NULL || g_shot_heap_ok) {
        return true;
    }
    if (g_shot_withdrawn && wl_gx_frame_retired(g_shot_withdrawn_frame)) {
        g_shot_withdrawn = false;
        __atomic_store_n(&g_shot_busy, false, __ATOMIC_RELEASE);
        wl_xb_play_log("shot: the bands' reserve free again (the GPU passed the withdrawn shot's frame)");
    }
    if (__atomic_load_n(&g_shot_busy, __ATOMIC_ACQUIRE)) {
        return false;
    }
    if (g_shot_lend.lent) {
        // (lent to the guest's frames: back now, or by the next vertical blank)
        if (!shot_claim()) {
            return false;
        }
        __atomic_store_n(&g_shot_busy, false, __ATOMIC_RELEASE);
    }
    return true;
}

// the reserve's bands (`count` of a picture `w` wide), when it is free and large enough
static bool shot_take_reserve(uint32_t w, uint32_t count) {
    uint32_t band = wl_gx_tex_bytes(WL_GX_TEX_RGBA8, w, SHOT_ROWS);
    if (g_shot_block == NULL || (uint64_t)band * count > g_shot_block_bytes || !shot_claim()) {
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        P.shot_band[i] = g_shot_block + (size_t)i * band;
    }
    P.shot_bands = count;
    P.shot_reserved = true;
    g_shot_reserve_used++;
    return true;
}

// bands given back: the reserve's freed for the next shot, the heap's freed
static void shot_bands_free(void *const *band, uint32_t bands, bool reserved) {
    if (reserved) {
        __atomic_store_n(&g_shot_busy, false, __ATOMIC_RELEASE);
        return;
    }
    for (uint32_t i = 0; i < bands; i++) {
        free(band[i]);
    }
}

WlResult wl_xb_play_shot_lend(void *user, bool take, void **band, uint32_t count, uint32_t band_bytes) {
    (void)user;
    if (!take) {
        __atomic_store_n(&g_shot_busy, false, __ATOMIC_RELEASE); // (the recorder's picture written)
        return WL_OK;
    }
    if (g_shot_block == NULL || (uint64_t)band_bytes * count > g_shot_block_bytes || (band_bytes & 31u) != 0u) {
        return WL_ERR_UNSUPPORTED; // (no reserve, "shotold", or a picture larger than it)
    }
    if (g_ss_live || !shot_reserve_ready() || !shot_claim()) {
        return WL_ERR_AGAIN; // (a shot's, a set's or the stream's: free again once its picture is written)
    }
    for (uint32_t i = 0; i < count; i++) {
        band[i] = g_shot_block + (size_t)i * band_bytes;
    }
    return WL_OK;
}

static void shot_free(void) {
    shot_bands_free(P.shot_band, P.shot_bands, P.shot_reserved);
    P.shot_bands = 0;
    P.shot_reserved = false;
}

// The shot's bands asked for (once, after a fifth press, no block of 1.2 MB was left in a heap with 3.6 MB
// free, and every shot after it failed): `frame` the GX frame that takes them (WL_GX_SHOT_NEXT: the next;
// SHOT_LATER: none yet, a set's capture asks for its frame when it begins). False when there is no memory.
#define SHOT_LATER 0xFFFFFFFEu
static bool shot_begin(const char *name, uint32_t frame) {
    WlVideoInfo vi;
    char dir[WL_FS_PATH_MAX];

    if (g_ss_live) {
        // (the stream's slots are the reserve: this frame is in its file, half size; never the heap's 1.2 MB)
        wl_xb_play_log("shot %s: not taken, the stream %s has the reserve (its frames are in it: GX frame %u now)",
                       name[0] != '\0' ? name : "(unnamed)", g_ss.name, (unsigned)wl_gx_frame_index());
        return false;
    }
    wl_platform_video_info(&vi);
    uint32_t w = vi.fb_width, h = vi.efb_height, count = (h + SHOT_ROWS - 1u) / SHOT_ROWS;
    if (count > SHOT_BANDS || w > 640u) {
        wl_xb_play_log("shot: %ux%u is larger than a shot", (unsigned)w, (unsigned)h);
        return false;
    }
    bool reserved = shot_take_reserve(w, count);
    g_shot_heap_used += reserved ? 0u : 1u;
    for (P.shot_bands = reserved ? count : 0u; P.shot_bands < count; P.shot_bands++) {
        uint32_t rows = h - P.shot_bands * SHOT_ROWS < SHOT_ROWS ? h - P.shot_bands * SHOT_ROWS : SHOT_ROWS;
        P.shot_band[P.shot_bands] = memalign(32, wl_gx_tex_bytes(WL_GX_TEX_RGBA8, w, rows));
        if (P.shot_band[P.shot_bands] == NULL) {
            wl_xb_play_log("shot: no memory for %ux%u (band %u of %u, %u bytes)", (unsigned)w, (unsigned)h,
                           (unsigned)P.shot_bands + 1u, (unsigned)count,
                           (unsigned)wl_gx_tex_bytes(WL_GX_TEX_RGBA8, w, rows));
            shot_free();
            return false;
        }
    }
    char own[96];
    wl_xb_play_out_name(own, sizeof own, name); // (the run's name before it: wl_xb_play_run_name)
    int n = snprintf(dir, sizeof dir, "%s/shots", P.base_dir);
    if (n > 0 && (size_t)n < sizeof dir) {
        n = name[0] != '\0' ? snprintf(P.shot_bmp, sizeof P.shot_bmp, "%s/%s.bmp", dir, own)
                            : snprintf(P.shot_bmp, sizeof P.shot_bmp, "%s/%sshot_%04u.bmp", dir, g_run_prefix,
                                       (unsigned)P.shots);
    }
    P.shots++;
    if (n <= 0 || (size_t)n >= sizeof P.shot_bmp) {
        wl_xb_play_log("shot: the path is too long");
        shot_free();
        return false;
    }
    if (frame != SHOT_LATER) {
        wl_gx_shot_request_bands(P.shot_band, P.shot_bands, SHOT_ROWS, frame);
    } else if (!g_shot_stale_old) {
        // (none asked yet: the last shot's request withdrawn, else wl_gx_shot_done still told of that shot's copy and
        // a set polled before its capture's first flip wrote the reserve's old bands: one run's auto_01 was tex_00's
        // picture, GX frame 126 for a set at 193. "shotstaleold": as before)
        wl_gx_shot_request_bands(NULL, 0, 0, 0);
    }
    return true;
}

// a shot withdrawn (not done in time): its bands kept, for a GPU that never passed the copy may still write them
// (the reserve's too: later shots ask the heap)
static void shot_withdraw(void) {
    wl_gx_shot_request_bands(NULL, 0, 0, 0);
    if (P.shot_reserved) {
        g_shot_withdrawn = true;
        g_shot_withdrawn_frame = wl_gx_frame_index();
        wl_xb_play_log("shot: the bands' reserve is kept for the GPU until it passes GX frame %u",
                       (unsigned)g_shot_withdrawn_frame);
    }
    P.shot_bands = 0;
    P.shot_reserved = false;
}

static void shot_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

// a picture on its way to the card: the EFB's copy (owned) and where it goes
typedef struct {
    void *band[SHOT_BANDS]; // SHOT_ROWS rows each
    uint32_t bands, w, h, frame, gx_frame;
    bool reserved; // the bands are the reserve's
    char path[WL_FS_PATH_MAX];
} ShotJob;

static void shot_job_free(ShotJob *j) {
    shot_bands_free(j->band, j->bands, j->reserved);
    free(j);
}

// (the log's writer) GX's RGBA8 tiles (4x4 pixels: 32 bytes of A,R pairs, then 32 of G,B), a band of
// SHOT_ROWS rows at a time, into the BMP's rows, bottom up
static void shot_job(void *user) {
    enum { ROWS = 8 };
    static uint8_t rows[ROWS * 640u * 3u]; // (the writer's: one job at a time)
    ShotJob *j = user;
    uint8_t head[54];
    WlPlatformFile *f = NULL;
    uint32_t w = j->w, h = j->h, pitch = w * 3u;
    char dir[WL_FS_PATH_MAX];

    memcpy(dir, j->path, sizeof dir);
    char *slash = strrchr(dir, '/');
    if (slash != NULL) {
        *slash = '\0';
        (void)wl_platform_fs_mkdir(dir);
    }
    if (w > 640u || wl_platform_fs_open(j->path, WL_FILE_WRITE_NEW, &f) != WL_OK) {
        wl_xb_play_log("shot: cannot write %s", j->path);
        shot_job_free(j);
        return;
    }
    uint64_t t0 = wl_platform_time_us();
    (void)wl_platform_fs_expect(f, 54u + (uint64_t)pitch * h); // (its length: grown ahead in one step, fs.h)
    memset(head, 0, sizeof head);
    head[0] = 'B';
    head[1] = 'M';
    shot_le32(head + 2, 54u + pitch * h);
    shot_le32(head + 10, 54u);
    shot_le32(head + 14, 40u);
    shot_le32(head + 18, w);
    shot_le32(head + 22, h);
    head[26] = 1;
    head[28] = 24;
    shot_le32(head + 34, pitch * h);
    wl_platform_fs_write(f, head, sizeof head);
    for (uint32_t y0 = 0; y0 < h; y0 += ROWS) {
        uint32_t n = h - y0 < ROWS ? h - y0 : ROWS;
        for (uint32_t r = 0; r < n; r++) {
            uint32_t y = h - 1u - (y0 + r), by = y % SHOT_ROWS;
            const uint8_t *tiles = j->band[y / SHOT_ROWS];
            uint8_t *out = rows + r * pitch;
            for (uint32_t x = 0; x < w; x++) {
                const uint8_t *t = tiles + ((size_t)(by / 4u) * (w / 4u) + x / 4u) * 64u;
                uint32_t i = (y % 4u) * 4u + x % 4u;
                out[x * 3u] = t[32u + 2u * i + 1u];
                out[x * 3u + 1u] = t[32u + 2u * i];
                out[x * 3u + 2u] = t[2u * i + 1u];
            }
        }
        wl_platform_fs_write(f, rows, n * pitch);
        if ((y0 / ROWS) % 8u == 7u) {
            wl_platform_log_yield(); // (the log's lines out every 64 rows: log_writer.h)
        }
    }
    wl_platform_fs_close(f);
    wl_xb_play_log("shot %s (%ux%u, frame %u, GX frame %u; written %sin %u ms)", j->path, (unsigned)w, (unsigned)h,
                   (unsigned)j->frame, (unsigned)j->gx_frame, wl_platform_log_writer_active() ? "by the writer thread " : "",
                   (unsigned)((wl_platform_time_us() - t0) / 1000u));
    shot_job_free(j);
}

// the picture copied out (the game thread: its cache lines dropped here), handed to the writer
static void shot_write(void) {
    WlVideoInfo vi;

    wl_platform_video_info(&vi);
    uint32_t w = vi.fb_width, h = vi.efb_height;
    ShotJob *j = malloc(sizeof *j);
    if (j == NULL) {
        wl_xb_play_log("shot: no memory to write %s", P.shot_bmp);
        shot_free();
        return;
    }
    for (uint32_t i = 0; i < P.shot_bands; i++) {
        uint32_t rows = h - i * SHOT_ROWS < SHOT_ROWS ? h - i * SHOT_ROWS : SHOT_ROWS;
        wl_gpu_buffer_invalidate(P.shot_band[i], wl_gx_tex_bytes(WL_GX_TEX_RGBA8, w, rows));
        j->band[i] = P.shot_band[i];
    }
    j->bands = P.shot_bands;
    j->reserved = P.shot_reserved;
    j->w = w;
    j->h = h;
    j->frame = P.frames;
    j->gx_frame = wl_gx_shot_frame();
    memcpy(j->path, P.shot_bmp, sizeof j->path);
    P.shot_bands = 0;
    P.shot_reserved = false;
    wl_platform_log_job(shot_job, j);
}

// ---- The TV's picture (a set's): the XFB its frame went to ----------------------------------------
// The video backend copies out the XFB the set's picture's frame went to (xfb.h: marked by gx_wii.c's end_frame at
// the frame the EFB's picture is copied from, copied when the display queue hands it back to be drawn, its time on
// the screen counted at the retraces) into the reserve's TV block; the log's writer decodes it into
// shots/<set>_tv.bmp in the title folder, beside the EFB's shots/<set>.bmp. The two compared tell what the
// display copy (the narrow layout's placement, the copy's filter, Y scale and gamma, the YCbCr conversion) did
// to the picture, and xbox_nv2a_replay --png-tv models it for the replay's frame_0001.
static char g_tv_path[WL_FS_PATH_MAX];
static WlXfbGrabInfo g_tv_info;

static void tv_begin(const char *name, int *state) {
    if (!g_tv_on) {
        return;
    }
    if (g_tv_block == NULL || g_tv_block_bytes < wl_platform_video_xfb_bytes()) {
        wl_xb_play_log("tv %s: no picture of the TV (the reserve has no room for an XFB%s)", name,
                       g_shot_block == NULL ? ": shotold, or no memory at the start" : "");
        g_tv_missed++;
        return;
    }
    char own[96];
    wl_xb_play_out_name(own, sizeof own, name);
    int n = snprintf(g_tv_path, sizeof g_tv_path, "%s/shots/%s_tv.bmp", P.base_dir, own);
    if (n <= 0 || (size_t)n >= sizeof g_tv_path || __atomic_exchange_n(&g_tv_busy, true, __ATOMIC_ACQUIRE)) {
        wl_xb_play_log("tv %s: not taken (%s)", name, n <= 0 || (size_t)n >= sizeof g_tv_path ? "the path is too long"
                                                                                              : "the last still written");
        g_tv_missed++;
        return;
    }
    if (g_shot_lend.lent) {
        // (the bands came from the heap while the reserve, the TV's block with it, was lent to the guest's frames)
        __atomic_store_n(&g_tv_busy, false, __ATOMIC_RELEASE);
        wl_xb_play_log("tv %s: not taken (the reserve is lent to the guest's frames)", name);
        g_tv_missed++;
        return;
    }
    if (!wl_platform_video_grab_arm(g_tv_block, g_tv_block_bytes)) {
        __atomic_store_n(&g_tv_busy, false, __ATOMIC_RELEASE);
        wl_xb_play_log("tv %s: not taken (the video's grab is busy)", name);
        g_tv_missed++;
        return;
    }
    *state = 1;
}

// (the log's writer) the XFB's 4:2:2 decoded (xfb.h) into a 24-bit BMP's rows, bottom up
static void tv_job(void *user) {
    enum { ROWS = 8 };
    static uint8_t rows[ROWS * 720u * 3u]; // (the writer's: one job at a time)
    const WlXfbGrabInfo *info = user;
    uint32_t w = info->width, h = info->lines, pitch = w * 3u;
    uint8_t head[54];
    WlPlatformFile *f = NULL;
    char dir[WL_FS_PATH_MAX];

    memcpy(dir, g_tv_path, sizeof dir);
    char *slash = strrchr(dir, '/');
    if (slash != NULL) {
        *slash = '\0';
        (void)wl_platform_fs_mkdir(dir); // (the EFB picture's job made it, unless that picture was withdrawn)
    }
    if (w == 0u || w > 720u || w % 2u != 0u || (uint64_t)w * 2u * h > info->bytes ||
        wl_platform_fs_open(g_tv_path, WL_FILE_WRITE_NEW, &f) != WL_OK) {
        wl_xb_play_log("tv: cannot write %s", g_tv_path);
        __atomic_store_n(&g_tv_busy, false, __ATOMIC_RELEASE);
        return;
    }
    uint64_t t0 = wl_platform_time_us();
    (void)wl_platform_fs_expect(f, 54u + (uint64_t)pitch * h);
    memset(head, 0, sizeof head);
    head[0] = 'B';
    head[1] = 'M';
    shot_le32(head + 2, 54u + pitch * h);
    shot_le32(head + 10, 54u);
    shot_le32(head + 14, 40u);
    shot_le32(head + 18, w);
    shot_le32(head + 22, h);
    head[26] = 1;
    head[28] = 24;
    shot_le32(head + 34, pitch * h);
    wl_platform_fs_write(f, head, sizeof head);
    for (uint32_t y0 = 0; y0 < h; y0 += ROWS) {
        uint32_t n = h - y0 < ROWS ? h - y0 : ROWS;
        for (uint32_t r = 0; r < n; r++) {
            wl_xfb_decode_line(g_tv_block + (size_t)(h - 1u - (y0 + r)) * w * 2u, w, rows + r * pitch, 3u, true);
        }
        wl_platform_fs_write(f, rows, n * pitch);
        if ((y0 / ROWS) % 8u == 7u) {
            wl_platform_log_yield();
        }
    }
    wl_platform_fs_close(f);
    wl_xb_play_log("tv %s (%ux%u; written %sin %u ms)", g_tv_path, (unsigned)w, (unsigned)h,
                   wl_platform_log_writer_active() ? "by the writer thread " : "",
                   (unsigned)((wl_platform_time_us() - t0) / 1000u));
    __atomic_store_n(&g_tv_busy, false, __ATOMIC_RELEASE);
}

// The grab done (`state`: set_tv or lite_tv, the set `name`'s): its line, and the picture to the writer. True once it
// is (or when none is asked for).
static bool tv_poll(int *state, const char *name) {
    if (*state != 1) {
        return true;
    }
    if (!wl_platform_video_grab_done(&g_tv_info)) {
        return false;
    }
    *state = 2;
    g_tv_taken++;
    const WlXfbGrabInfo *t = &g_tv_info;
    char mode[96];
    if (t->progressive) {
        snprintf(mode, sizeof mode, "progressive");
    } else {
        snprintf(mode, sizeof mode, "interlaced, %s", t->field_rendering ? "a field an XFB"
                                                  : t->retraces >= 2u ? "both fields (its even and odd lines) shown"
                                                                      : "one field shown");
    }
    const uint8_t *v = t->vfilter;
    wl_xb_play_log("tv %s: XFB %u of %u, the frame presented %u (marked at retrace %u, at the EFB picture's GX frame "
                   "%u; flip %u now): %s retrace %u for %u retraces, copied out at retrace %u; %ux%u 4:2:2 from %u EFB "
                   "lines, %s, copy filter %u,%u,%u,%u,%u,%u,%u%s, gamma 1.0, line %u wide, %u lines scanned",
                   name, (unsigned)t->xfb, (unsigned)t->buffers, (unsigned)t->present, (unsigned)t->marked_retrace,
                   (unsigned)wl_gx_shot_frame(), (unsigned)wl_xb_gpu_flips(),
                   t->retraces != 0u ? "on the screen from" : "NEVER on the screen (dropped), marked at", 
                   (unsigned)(t->retraces != 0u ? t->first_retrace : t->marked_retrace), (unsigned)t->retraces,
                   (unsigned)t->taken_retrace, (unsigned)t->width, (unsigned)t->lines, (unsigned)t->efb_height, mode,
                   v[0], v[1], v[2], v[3], v[4], v[5], v[6], t->aa ? " (antialiased)" : "", (unsigned)t->vi_width,
                   (unsigned)t->vi_height);
    if (t->bytes == 0u) {
        wl_xb_play_log("tv %s: not written (the XFB is larger than the reserve's block)", name);
        __atomic_store_n(&g_tv_busy, false, __ATOMIC_RELEASE);
        return true;
    }
    wl_platform_log_job(tv_job, &g_tv_info);
    return true;
}

// The set ended without its TV picture: the grab let go (a copy under way waited out), the block free
static void tv_cancel(int *state, const char *name, const char *why) {
    if (*state != 1) {
        return;
    }
    wl_platform_video_grab_cancel();
    *state = 0;
    g_tv_missed++;
    __atomic_store_n(&g_tv_busy, false, __ATOMIC_RELEASE);
    wl_xb_play_log("tv %s: not taken (%s)", name, why);
}
#else
void wl_xb_play_shot_reserve(bool on) {
    (void)on;
}

void wl_xb_play_shot_lend_set(bool on) {
    (void)on;
}

bool wl_xb_play_shot_pool(void **base, uint32_t *bytes) {
    (void)base;
    (void)bytes;
    return false;
}

void wl_xb_play_shot_pool_start(uint32_t first, uint32_t frames) {
    (void)first;
    (void)frames;
}
#endif

// ---- The stream of pictures (shotstream.h) ---------------------------------------------------------------------
// The Wii: the slots are the shot reserve's bands (1.2 MB: 8 frames of 320x240 RGB565), held from `stream on` until the
// writer has closed the file (g_shot_busy), the TV's block left to the sets; GX's end_frame copies each frame into a
// slot (wl_gx_stream_set). A press set while it is live keeps its capture and its flight record, and its picture is the
// stream's frame of its GX frame (shot_begin; set_report's GX frames find it). The host: the same frames from wl/gxsoft,
// its slots from the heap (exempt from its count, as the software GX).
#if defined(WL_XBRT_HAVE_GXSOFT)
static uint8_t *g_ss_host_mem;
#endif

static bool ss_retired(void *user, uint32_t gx_frame) {
    (void)user;
#if defined(__wii__)
    return wl_gx_frame_retired(gx_frame);
#else
    (void)gx_frame;
    return true; // (the host's pictures are filled by the processor)
#endif
}

static bool ss_queue(void *user, WlLogJobFn fn, void *arg) {
    (void)user;
    return wl_platform_log_job_try(fn, arg);
}

static void ss_invalidate(void *user, void *p, uint32_t bytes) {
    (void)user;
    wl_gpu_buffer_invalidate(p, bytes); // (what the GPU wrote, read by the writer: its lines dropped first)
}

// (the writer's) the file closed: its line, and the slots given back
static void ss_closed(void *user, const WlShotStreamStats *t, const char *path) {
    (void)user;
    uint32_t mb10 = t->write_ms != 0u ? (uint32_t)(t->bytes * 10u / 1048576u * 1000u / t->write_ms) : 0u;
    wl_xb_play_log("stream %s: %s: %u of %u frames presented written (%u taken, %u dropped with every slot on its way, "
                   "%u failed), %u KB in %u ms of the writer's (%u.%u MB/s), a frame's write %u ms at most, %u slots of "
                   "%u busy at most, %u hand-offs refused by the writer's full queue%s",
                   g_ss.name, path, (unsigned)t->written, (unsigned)t->presented, (unsigned)t->taken,
                   (unsigned)t->dropped, (unsigned)t->failed, (unsigned)(t->bytes >> 10), (unsigned)t->write_ms,
                   (unsigned)(mb10 / 10u), (unsigned)(mb10 % 10u), (unsigned)t->write_ms_max, (unsigned)t->most_busy,
                   (unsigned)g_ss.slots, (unsigned)t->refused,
                   t->abandoned != 0u ? "; slots the GPU had not passed left to it" : "");
#if defined(__wii__)
    if (t->abandoned == 0u) {
        __atomic_store_n(&g_shot_busy, false, __ATOMIC_RELEASE);
    }
#elif defined(WL_XBRT_HAVE_GXSOFT)
    free(g_ss_host_mem);
    g_ss_host_mem = NULL;
#endif
    __atomic_store_n(&g_ss_open, false, __ATOMIC_RELEASE);
}

#if defined(__wii__)
// (GX's end_frame) the frame's slot
static void *ss_take(void *user, uint32_t index, uint32_t w, uint32_t h, uint32_t bytes) {
    (void)user;
    return wl_shot_stream_take(&g_ss, index, P.frames, wl_xb_gpu_flips(), wl_platform_time_us(), w, h, bytes);
}
#elif defined(WL_XBRT_HAVE_GXSOFT)
// (the software GX's display copy) the frame averaged into its slot
static void ss_host_frame(void *user, const uint8_t *rgba, uint32_t w, uint32_t h) {
    (void)user;
    wl_shot_stream_feed_rgba(&g_ss, rgba, w, h, wl_gx_frame_index(), P.frames, wl_xb_gpu_flips(),
                             wl_platform_time_us());
}
#endif

#if !defined(__wii__) && defined(WL_XBRT_HAVE_GXSOFT)
// (the software GX's display copy) the host's flight video ring fed (flightvideo.h; nothing without a ring)
static void ss_host_tv(void *user, const uint8_t *yuyv, uint32_t width, uint32_t lines) {
    (void)user;
    wl_host_video_ring_feed(yuyv, width, lines);
}
#endif

// `stream on [<name>]`: true once begun or given up (said why)
static bool stream_on(const char *arg) {
    char name[32], path[WL_FS_PATH_MAX];
    WlVideoInfo vi;

    if (g_ss_live || __atomic_load_n(&g_ss_open, __ATOMIC_ACQUIRE)) {
        if (!g_ss_live && P.clock - P.started_clock < STREAM_WAIT_S) {
            return false; // (the last stream's file still being closed)
        }
        wl_xb_play_log("stream %s: not begun (the stream %s %s)", arg, g_ss.name, g_ss_live ? "is on" : "not closed");
        return true;
    }
    if (P.set || P.lite || P.shot_bands != 0 || P.shot_frames > 0) {
        return false; // (the button's set or a picture first)
    }
    // the file's name with the run's before it (wl_xb_play_run_name); the header's, the same cut to 31 characters
    char file[96];
    if (arg[0] == '\0') {
        snprintf(file, sizeof file, "%sstream_%02u", g_run_prefix, (unsigned)g_ss_streams);
    } else {
        wl_xb_play_out_name(file, sizeof file, arg); // (the step's own: 31 at most, the parser's check)
    }
    size_t len = strlen(file);
    len = len < sizeof name - 1u ? len : sizeof name - 1u;
    memcpy(name, file, len);
    name[len] = '\0';
    wl_platform_video_info(&vi);
    uint32_t w = (vi.fb_width & ~7u) / 2u, h = (vi.efb_height & ~7u) / 2u;
    uint8_t *mem = NULL;
    uint32_t bytes = 0;
#if defined(__wii__)
    int n = snprintf(path, sizeof path, "%s/shots/%s.wlss", P.base_dir, file);
    if (g_shot_block == NULL) {
        wl_xb_play_log("stream %s: not begun (no shot reserve: shotold, or no memory at the start)", name);
        return true;
    }
    if (!shot_reserve_ready() || !shot_claim()) {
        if (P.clock - P.started_clock < SHOT_WAIT_S) {
            return false; // (the last shot's bands still on the log's writer)
        }
        wl_xb_play_log("stream %s: not begun (the shot reserve still busy after %.0f s)", name, SHOT_WAIT_S);
        return true;
    }
    mem = g_shot_block;
    bytes = g_shot_block_bytes;
#elif defined(WL_XBRT_HAVE_GXSOFT)
    int n = snprintf(path, sizeof path, "%s/%s.wlss", P.out_dir, file);
    if (wl_gxsoft_attached()) {
        if (P.clock - P.started_clock < 10.0) {
            return false; // (a screenshot's frames first)
        }
        wl_xb_play_log("stream %s: not begun (the software GX still taking a screenshot)", name);
        return true;
    }
    w = w != 0u ? w : 320u;
    h = h != 0u ? h : 240u;
    bytes = 8u * (((uint32_t)wl_gx_tex_bytes(WL_GX_TEX_RGB565, w, h) + 31u) & ~31u);
    wl_platform_heap_exempt(true);
    mem = g_ss_host_mem = aligned_alloc(32, bytes);
    wl_platform_heap_exempt(false);
#else
    int n = snprintf(path, sizeof path, "%s/%s.wlss", P.out_dir, file);
#endif
    if (mem == NULL || n <= 0 || (size_t)n >= sizeof path) {
        wl_xb_play_log("stream %s: not begun (%s)", name, mem == NULL ? "no picture to take here" : "the path is too long");
#if defined(__wii__)
        __atomic_store_n(&g_shot_busy, false, __ATOMIC_RELEASE);
#endif
        return true;
    }
    WlShotStreamOps ops = {NULL, ss_retired, ss_queue, ss_invalidate, ss_closed};
    __atomic_store_n(&g_ss_open, true, __ATOMIC_RELEASE);
    WlResult r = wl_shot_stream_start(&g_ss, &ops, mem, bytes, w, h, path, name, wl_platform_time_us());
    if (r != WL_OK) {
        __atomic_store_n(&g_ss_open, false, __ATOMIC_RELEASE);
        wl_xb_play_log("stream %s: not begun (%s)", name, wl_result_name(r));
#if defined(__wii__)
        __atomic_store_n(&g_shot_busy, false, __ATOMIC_RELEASE);
#elif defined(WL_XBRT_HAVE_GXSOFT)
        free(g_ss_host_mem);
        g_ss_host_mem = NULL;
#endif
        return true;
    }
    (void)wl_xb_setup_write_beside(path); // (the stream's set-up beside it, <name>_setup.txt: setup.h)
#if defined(__wii__)
    wl_gx_stream_set(ss_take, NULL);
#elif defined(WL_XBRT_HAVE_GXSOFT)
    static WlGxSoftConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.frame = ss_host_frame;
    cfg.tv = ss_host_tv; // (the flight video's ring on the host: the TV's picture of each frame, flightvideo.h)
    wl_platform_heap_exempt(true);
    WlResult attached = wl_gxsoft_attach(&cfg);
    wl_platform_heap_exempt(false);
    if (attached != WL_OK) {
        wl_xb_play_log("stream %s: the software GX did not start (no frames)", name);
    }
#endif
    g_ss_live = true;
    g_ss_stopping = false;
    g_ss_streams++;
    wl_xb_play_log("stream %s on: each frame presented at %ux%u (GX's box filter), RGB565, into %s; %u slots of %u KB "
                   "(the shot reserve's), a frame dropped when all are on their way to the card",
                   name, (unsigned)w, (unsigned)h, path, (unsigned)g_ss.slots, (unsigned)(g_ss.slot_bytes >> 10));
    return true;
}

// The stream stopped (`stream off`, a quit, the script's end): no frame taken from here; then each call hands on the
// frames the GPU has done and, once none is left (or after 10 s: the rest left to the GPU), the file's close. True
// once the close is the writer's (or there is no stream).
static bool stream_off(void) {
    if (!g_ss_live && !g_ss_stopping) {
        return true;
    }
    if (g_ss_live) {
#if defined(__wii__)
        wl_gx_stream_set(NULL, NULL);
#elif defined(WL_XBRT_HAVE_GXSOFT)
        if (wl_gxsoft_attached()) {
            wl_platform_heap_exempt(true);
            wl_gxsoft_detach();
            wl_platform_heap_exempt(false);
        }
#endif
        wl_shot_stream_stop(&g_ss);
        g_ss_live = false;
        g_ss_stopping = true;
        g_ss_stop_clock = P.clock;
        const WlShotStreamStats *t = &g_ss.st;
        wl_xb_play_log("stream %s off: %u frames presented, %u taken (%u%%), %u dropped (every slot on its way to the "
                       "card), %u slots of %u busy at most; GX frame %u now",
                       g_ss.name, (unsigned)t->presented, (unsigned)t->taken,
                       (unsigned)(t->presented != 0u ? t->taken * 100u / t->presented : 0u), (unsigned)t->dropped,
                       (unsigned)t->most_busy, (unsigned)g_ss.slots, (unsigned)wl_gx_frame_index());
    }
    bool abandon = P.clock - g_ss_stop_clock >= 10.0;
    if (!wl_shot_stream_close(&g_ss, abandon)) {
        return false;
    }
#if defined(__wii__)
    if (g_ss.st.abandoned != 0u) {
        // (the GPU never passed some copies: the reserve kept for it until it passes the frame being built now)
        g_shot_withdrawn = true;
        g_shot_withdrawn_frame = wl_gx_frame_index();
        wl_xb_play_log("stream %s: %u frames the GPU had not passed in 10 s; the reserve kept for it until GX frame %u",
                       g_ss.name, (unsigned)g_ss.st.abandoned, (unsigned)g_shot_withdrawn_frame);
    }
#endif
    g_ss_stopping = false;
    return true;
}

// the host's software GX detached once its frames are kept
static void screenshot_poll(void) {
#if defined(WL_XBRT_HAVE_GXSOFT)
    if (P.shot_frames <= 0 && !g_ss_live && wl_gxsoft_attached()) {
        wl_platform_heap_exempt(true);
        wl_gxsoft_detach();
        wl_platform_heap_exempt(false);
    }
#endif
}

// ---- The button's set (shotkey.h) ---------------------------------------------------------------

// The capture's hook (wl_xb_gpu_capture_on_frame: inside the GPU's flip): at its beginning the picture is
// asked of the second GX frame from here, the one the capture's second frame draws (the replay's frame_0001:
// the replay's frames are the presents its records make, in order, as the console's); then each frame's flip
// and the GX frames ended by it noted, for the set's line (set_report)
static void set_capture_frame(void *user, uint32_t frame, uint32_t flip) {
    (void)user;
    if (frame > 2u) {
        return;
    }
    P.set_flip[frame] = flip;
    P.set_gx[frame] = wl_gx_frame_index();
    if (frame == 0u) {
        // (the next end_frame's index is frame_0000's present, the one after frame_0001's)
        uint32_t target = wl_gx_frame_index() + 1u;
#if defined(__wii__)
        if (P.shot_bands != 0) {
            wl_gx_shot_request_bands(P.shot_band, P.shot_bands, SHOT_ROWS, target);
        }
#else
        P.shot_target = target;
        P.shot_target_set = true;
#endif
    }
    __atomic_or_fetch(&P.set_seen, 1u << frame, __ATOMIC_RELEASE);
}

// The set's stamps in one line: the capture's flips and GX frames, the picture's GX frame, and whether the
// picture is the replay's frame_0001
static void set_report(void) {
    uint32_t seen = __atomic_load_n(&P.set_seen, __ATOMIC_ACQUIRE);
    if ((seen & 1u) == 0u) {
        wl_xb_play_log("set %s: the capture never began (no picture of its frames)", P.set_name);
        return;
    }
    uint32_t want = P.set_gx[0] + 1u;
#if defined(__wii__)
    uint32_t got = wl_gx_shot_frame();
    bool taken = P.set_shot;
#else
    uint32_t got = P.shot_taken;
    bool taken = P.shot_lite || P.shot_frames <= 0; // (a press's set without a capture has the slot after it)
#endif
    bool drawn = (seen & 4u) != 0u && (int32_t)(P.set_gx[2] - (want + 1u)) >= 0; // (frame_0001's present in it)
    wl_xb_play_log("set %s: capture from flip %u (GX frame %u next), its frames ended at flips %u and %u (GX frames "
                   "ended %u, %u); the picture GX frame %u: %s",
                   P.set_name, (unsigned)P.set_flip[0], (unsigned)P.set_gx[0], (unsigned)P.set_flip[1],
                   (unsigned)P.set_flip[2], (unsigned)P.set_gx[1], (unsigned)P.set_gx[2], (unsigned)got,
                   !taken ? "not taken"
                   : got != want ? "NOT the replay's frame_0001"
                   : !drawn ? "NOT in the capture (its frame ended after it)"
                            : "the replay's frame_0001, the same frame");
    if (g_tv_on) {
        // (the TV's: the XFB of the same GX frame, marked at its display copy; the host's, the software GX's model)
        wl_xb_play_log("set %s: the TV's picture %s", P.set_name,
                       P.set_tv == 2 ? "taken, of the same frame (<set>_tv beside the picture: xbox_nv2a_replay --png-tv)"
                                     : "not taken");
    }
}

// The GPU's flight recorder: the seconds before (xbox/gpu/nv2a_flight.h), frozen at the GPU's next frame's end
static bool set_flight(const char *name) {
    char own[96];
    wl_xb_play_out_name(own, sizeof own, name); // (the run's name before it: wl_xb_play_run_name)
    (void)wl_xb_setup_write(P.out_dir, own);    // (the set's set-up beside it, <set>_setup.txt: setup.h)
#if defined(WL_XBRT_HAVE_NV2A)
    if (wl_nv2a_flight_on) {
        char flight[112], path[WL_FS_PATH_MAX];

        snprintf(flight, sizeof flight, "%s_flight", own); // (shot_path keeps the prefix it has)
        shot_path(path, sizeof path, flight, "txt");
        if (wl_nv2a_flight_dump(path, name)) {
            wl_xb_play_log("flight recorder to %s (the frames before this one)", path);
            return true;
        }
        wl_xb_play_log("flight recorder: not dumped (the last dump still being written)");
    }
#else
    (void)name;
#endif
    return false;
}

bool wl_xb_play_set_begin(const char *name) {
    if (!P.active || P.set || P.lite || P.shot_bands != 0 || P.shot_frames > 0 || wl_xb_gpu_capture_busy()) {
        return false;
    }
#if defined(__wii__)
    if (!shot_reserve_ready() || __atomic_load_n(&g_tv_busy, __ATOMIC_ACQUIRE)) {
        return false; // (the last picture's bands still being written: the button waits, as for a picture of its own)
    }
#endif
#if defined(WL_XBRT_HAVE_GXSOFT)
    if (wl_gxsoft_attached()) {
        return false;
    }
#endif
    P.set = true;
    P.set_clock = P.clock;
    snprintf(P.set_name, sizeof P.set_name, "%s", name);
    P.set_seen = 0;
    memset(P.set_flip, 0, sizeof P.set_flip);
    memset(P.set_gx, 0, sizeof P.set_gx);
    // the picture: its memory now, its frame chosen when the capture begins (set_capture_frame)
    P.set_tv = 0;
#if defined(__wii__)
    (void)shot_begin(name, SHOT_LATER); // the console's picture, as the step `shot`
    if (P.shot_bands != 0) {
        tv_begin(name, &P.set_tv); // and the TV's: the XFB that frame goes to (none without the EFB's, which marks it)
    }
#elif defined(WL_XBRT_HAVE_GXSOFT)
    P.set_tv = g_tv_on ? 1 : 0;
    screenshot(name, true, &P.set_tv); // the host's picture: the software GX's PNG (and the TV's, its model of the display copy)
#endif
    // the capture: from the next flip over two, its second frame (the replay's frame_0001) the picture's
    char path[WL_FS_PATH_MAX];
    shot_path(path, sizeof path, name, "cap");
    wl_xb_gpu_capture(path, 2, 0);
    wl_xb_gpu_capture_on_frame(set_capture_frame, NULL);
    wl_xb_play_log("capture of 2 frames to %s (the picture: the replay's frame_0001)", path);
    (void)set_flight(name);
    return true;
}

bool wl_xb_play_set_poll(void) {
    if (!P.set) {
        return false;
    }
    bool tv_done = true;
#if defined(__wii__)
    if (P.shot_bands != 0 && !P.shot_lite) { // (a press's set without a capture has the slot once this one's is done)
        bool begun = (__atomic_load_n(&P.set_seen, __ATOMIC_ACQUIRE) & 1u) != 0u;
        if (!begun && !wl_xb_gpu_capture_busy()) {
            shot_free(); // (the capture never began: the picture never asked for)
            tv_cancel(&P.set_tv, P.set_name, "the capture never began");
        } else if ((begun || g_shot_stale_old) && wl_gx_shot_done()) { // (its picture asked for at the capture's beginning)
            P.set_shot = true;
            shot_write();
        } else if (P.clock - P.set_clock >= 10.0) {
            shot_withdraw();
            wl_xb_play_log("shot: not done after 10 s");
        }
    }
    tv_done = tv_poll(&P.set_tv, P.set_name);
#endif
    if (((!P.shot_lite && (P.shot_bands != 0 || P.shot_frames > 0)) || wl_xb_gpu_capture_busy() || !tv_done) &&
        P.clock - P.set_clock < 15.0) {
        return true;
    }
#if defined(__wii__)
    tv_cancel(&P.set_tv, P.set_name, "its frame's XFB not handed back in 15 s");
#endif
    set_report();
#if !defined(__wii__)
    if (P.set_tv == 1) {
        P.set_tv = 0; // (the host's model never made: no picture waits for it)
    }
    if (P.shot_tv_state == &P.set_tv) {
        P.shot_tv_state = NULL;
    }
#endif
    P.set = false;
    P.set_shot = false;
    if (!P.shot_lite) {
        if (P.shot_aim && P.shot_frames > 0) {
            P.shot_frames = 0; // (the host's picture not taken in time: the software GX let go, screenshot_poll)
        }
        P.shot_aim = false;
    }
    return false;
}

// ---- A press's set without its capture (shotkey.h: a press while a set is written) ----------------

bool wl_xb_play_lite_ready(void) {
    if (!P.active || P.lite || P.shot_bands != 0 || P.shot_frames > 0) {
        return false;
    }
#if defined(__wii__)
    // (the last picture's bands still being written; the TV's block may be busy: then this set has no TV picture,
    // tv_begin says so. A whole set's grab waiting 15 s for its XFB (a press_07 on the console) holds none of this back: it
    // was marked at its frame's copy, and a later copy does not mark it again, xfb.h)
    if (!shot_reserve_ready()) {
        return false;
    }
#else
    if (P.set_tv == 1) {
        return false; // (the host's model of the TV of the set's frame still to come)
    }
#endif
#if defined(WL_XBRT_HAVE_GXSOFT)
    if (wl_gxsoft_attached()) {
        return false;
    }
#endif
#if defined(WL_XBRT_HAVE_NV2A)
    if (wl_nv2a_flight_on && wl_nv2a_flight_busy()) {
        return false; // (the last set's record still dumped: this one's of its own moment)
    }
#endif
    return true;
}

bool wl_xb_play_lite_begin(const char *name) {
    if (!wl_xb_play_lite_ready()) {
        return false;
    }
    P.lite = true;
    P.lite_shot = false;
    P.lite_clock = P.clock;
    P.lite_tv = 0;
    snprintf(P.lite_name, sizeof P.lite_name, "%s", name);
#if defined(__wii__)
    // the console's picture of the next frame, as the step `shot` (the reserve's bands), and the TV's of it
    if (shot_begin(name, WL_GX_SHOT_NEXT)) {
        P.shot_lite = true;
        tv_begin(name, &P.lite_tv);
    }
#elif defined(WL_XBRT_HAVE_GXSOFT)
    P.lite_tv = g_tv_on ? 1 : 0;
    screenshot(name, false, &P.lite_tv); // the software GX's second frame from here, and its model of the TV's
    P.shot_lite = P.shot_frames > 0;
    if (!P.shot_lite) {
        P.lite_tv = 0;
    }
#endif
    (void)set_flight(name);
    return true;
}

bool wl_xb_play_lite_poll(void) {
    if (!P.lite) {
        return false;
    }
    double waited = P.clock - P.lite_clock;
#if defined(__wii__)
    bool tv_done;
    if (P.shot_lite) {
        if (wl_gx_shot_done()) {
            P.lite_shot = true;
            shot_write();
            P.shot_lite = false;
        } else if (waited >= 10.0) {
            shot_withdraw();
            P.shot_lite = false;
            wl_xb_play_log("shot: not done after 10 s");
        }
    }
    tv_done = tv_poll(&P.lite_tv, P.lite_name);
    if ((P.shot_lite || !tv_done) && waited < 15.0) {
        return true;
    }
    tv_cancel(&P.lite_tv, P.lite_name, "its frame's XFB not handed back in 15 s");
#else
    if (P.shot_lite && P.shot_frames > 0 && waited < 10.0) {
        return true;
    }
    if (P.shot_lite) {
        P.lite_shot = P.shot_frames <= 0;
        P.shot_frames = 0; // (not taken in time: the software GX let go, screenshot_poll)
        P.shot_lite = false;
    }
#endif
    wl_xb_play_log("set %s: no capture (a press while a set was written); the picture %s%s", P.lite_name,
                   P.lite_shot ? "taken" : "NOT taken",
                   !g_tv_on ? "" : P.lite_tv == 2 ? ", the TV's taken (<set>_tv beside it)" : ", the TV's NOT taken");
    P.lite = false;
    P.lite_tv = 0;
    if (P.shot_tv_state == &P.lite_tv) {
        P.shot_tv_state = NULL;
    }
    return false;
}

bool wl_xb_play_flight_only(const char *name, const char *why) {
    bool dumped = set_flight(name);
    wl_xb_play_log("set %s: the flight record alone (no capture, no pictures: %s)%s", name,
                   why != NULL ? why : "the pictures' reserve waited for by another press",
                   dumped ? "" : "; NOT dumped either");
    return dumped;
}

bool wl_xb_play_stream_live(char *name, size_t cap) {
    if (name != NULL && cap > 0u) {
        snprintf(name, cap, "%s", g_ss_live ? g_ss.name : "");
    }
    return g_ss_live;
}

bool wl_xb_play_pictures_pending(void) {
#if defined(__wii__)
    // (the EFB's copy asked for and not yet handed to the writer; the TV's XFB is marked at that copy, the frame drawn
    // before any overlay after it, and copied out before that XFB is drawn into again: xfb.h)
    return P.shot_bands != 0;
#else
    return P.shot_frames > 0 || P.set_tv == 1 || P.lite_tv == 1;
#endif
}

WlResult wl_xb_play_do(const char *name, const char *arg) {
    const Reg *r = reg_find(REG_ACTION, name);
    if (r == NULL) {
        return WL_ERR_NOT_FOUND;
    }
    return ((WlXbPlayActionFn)r->fn)(r->user, arg != NULL ? arg : "");
}

static void title_step_end(WlXbStepEnd how) {
    if (P.treg != NULL && P.treg->step.end != NULL) {
        P.treg->step.end(P.treg->user, &P.tstep, how);
    }
    P.treg = NULL;
}

// One frame of the script: writes the step's presses into P.out.
static void script_frame(void) {
    while (!P.finished) {
        const Step *s = &P.steps[P.current];
        WlXboxPad *pad = &P.out[s->player];
        if (!P.started) {
            P.started = true;
            P.started_clock = P.clock;
            P.started_frame = P.frames;
            P.started_vblank = wl_xb_vblank_count();
            P.started_tick = P.tick;
            P.started_played = P.played;
            P.started_checkpoints = P.checkpoints;
            P.scratch = 0;
            P.pressed = true;
            P.phase_reports = wl_xb_input_reports(s->player);
            P.phase_us = wl_xb_time_us();
            P.phase_frame = -1;
            number_of("frame", &P.phase_frame);
            P.presses = 0;
            P.look = true;
            P.first = true;
            if (s->player != 0) {
                wl_xb_play_log("line %d (%.1f s): controller %d: %s", s->line, P.clock, s->player + 1, s->text);
            } else {
                wl_xb_play_log("line %d (%.1f s): %s", s->line, P.clock, s->text);
            }
            wl_xb_mem_counters_log(); // (WL_XB_PAGING_LOG: the paging counters at each step)
            if (s->kind == K_TITLE_STEP) {
                const Reg *r = reg_find(REG_STEP, s->name);
                if (r == NULL) {
                    stop("not a step");
                    return;
                }
                memset(&P.tstep, 0, sizeof P.tstep);
                P.tstep.arg = s->arg;
                P.tstep.timeout_s = s->number >= 0 ? s->number
                                    : r->step.default_timeout_s > 0 ? r->step.default_timeout_s
                                                                    : 3600.0;
                P.tstep.port = s->player;
                P.tstep.ticks = -1;
                P.treg = r;
                if (r->step.begin != NULL && r->step.begin(r->user, &P.tstep) != WL_OK) {
                    P.treg = NULL;
                    stop(P.tstep.why[0] ? P.tstep.why : "it did not begin");
                    return;
                }
            }
        }
        double t = elapsed(s);
        switch (s->kind) {
        case K_WAIT:
            if (t < s->number) {
                return;
            }
            break;
        case K_FRAMES:
            if ((double)(P.frames - P.started_frame) < s->number) {
                return;
            }
            break;
        case K_VBLANKS:
            if ((double)(wl_xb_vblank_count() - P.started_vblank) < s->number) {
                return;
            }
            break;
        case K_SCREEN:
        case K_FOCUS:
        case K_PLAY:
        case K_CHECKPOINT:
        case K_UNTIL:
        case K_MEMORY: {
            bool reached = false;
            bool first = P.first;
            P.first = false;
            if (s->kind == K_SCREEN) {
                reached = P.screen[0] != '\0' && contains(P.screen, s->arg);
            } else if (s->kind == K_FOCUS) {
                reached = P.focus[0] != '\0' && contains(P.focus, s->arg);
            } else if (s->kind == K_PLAY) {
                const Reg *r = reg_find(REG_PREDICATE, "play");
                reached = r != NULL ? ((WlXbPlayPredicateFn)r->fn)(r->user, "", first, &P.scratch)
                                    : P.tick >= 0 && P.screen[0] == '\0';
            } else if (s->kind == K_CHECKPOINT) {
                reached = P.checkpoints > P.started_checkpoints;
            } else if (s->kind == K_UNTIL) {
                const Reg *r = reg_find(REG_PREDICATE, s->name);
                if (r == NULL) {
                    stop("not a predicate");
                    return;
                }
                reached = ((WlXbPlayPredicateFn)r->fn)(r->user, s->arg, first, &P.scratch);
            } else {
                uint32_t v = 0;
                reached = memory_holds(s, &v);
                if (reached) {
                    wl_xb_play_log("memory 0x%08x = 0x%x", (unsigned)s->address, (unsigned)v);
                }
            }
            if (!reached) {
                if (P.clock - P.started_clock >= s->number) {
                    stop("timed out");
                }
                return;
            }
            break;
        }
        case K_TICKS:
            // the ticks the game moved on, frame by frame (P.scratch): a revert to a checkpoint behind, a
            // checkpoint ahead or a new map (the tick back, or a jump) counts none, and the count goes on
            // from there (until 2026-10-17 the tick less the first one: after a revert behind it, never
            // reached)
            if (P.tick >= 0) {
                if (P.started_tick >= 0 && P.tick > P.started_tick && P.tick - P.started_tick <= TICK_JUMP) {
                    P.scratch += P.tick - P.started_tick;
                }
                P.started_tick = P.tick; // (from the first tick seen, when it began outside a game)
            }
            if (P.tick < 0 || (double)P.scratch < s->sticks[0]) {
                if (P.clock - P.started_clock >= s->number && s->number != DEFAULT_TIMEOUT) {
                    stop("timed out");
                }
                return;
            }
            break;
        case K_PRESS:
            if (press_phase(pad, s)) {
                P.presses++;
            }
            if (P.presses < (int)s->number) {
                return;
            }
            break;
        case K_SELECT:
            // the focus is looked at before each press (the last one released)
            if (P.look) {
                P.look = false;
                if (P.focus[0] != '\0' && contains(P.focus, s->arg)) {
                    break;
                }
                if (P.presses >= (int)s->number) {
                    stop("not found");
                    return;
                }
            }
            if (press_phase(pad, s)) {
                P.presses++;
                P.look = true;
            }
            return;
        case K_HOLD:
        case K_STICK:
        case K_TRIGGER:
        case K_BOT:
        case K_LOOK:
            if (s->kind == K_BOT && s->arg[0] != '\0' && P.checkpoints > P.started_checkpoints) {
                break;
            }
            if (t >= s->number) {
                if (s->kind == K_BOT && s->arg[0] != '\0') {
                    stop("timed out");
                    return;
                }
                break;
            }
            if ((s->kind == K_LOOK || (s->kind == K_BOT && s->arg[0] == '\0')) && s->unit == DUR_SECONDS &&
                P.clock - P.started_clock >= s->number * STILL_FACTOR + 60.0) {
                // the game's time stood still (a pause, a cutscene that waits): the script's clock ends it
                wl_xb_play_log("%s: %.0f s of the game's time in %.0f s: ended by the script's clock", s->text, t,
                               P.clock - P.started_clock);
                break;
            }
            if (s->kind == K_HOLD) {
                buttons_held(pad, s);
            } else if (s->kind == K_STICK) {
                for (int i = 0; i < 4; i++) {
                    pad->thumb[i] = stick_value(s->sticks[i]);
                }
            } else if (s->kind == K_TRIGGER) {
                pad->analog[WL_XBOX_PAD_LT] = (uint8_t)(fmin(fmax(s->sticks[0], 0.0), 1.0) * 255.0);
                pad->analog[WL_XBOX_PAD_RT] = (uint8_t)(fmin(fmax(s->sticks[1], 0.0), 1.0) * 255.0);
            } else {
                wl_xb_play_bot(pad, bot_ms(), 1, s->kind == K_LOOK);
            }
            return;
        case K_DOWN:
            buttons_held(&P.latched[s->player], s);
            break;
        case K_UP:
            buttons_released(&P.latched[s->player], s);
            break;
        case K_RELEASE:
            memset(&P.latched[s->player], 0, sizeof P.latched[0]);
            break;
        case K_DO: {
            const Reg *r = reg_find(REG_ACTION, s->name);
            if (r == NULL) {
                stop("not an action");
                return;
            }
            WlResult res = ((WlXbPlayActionFn)r->fn)(r->user, s->arg);
            if (res != WL_OK) {
                char why[64];
                snprintf(why, sizeof why, "the action failed (%s)", wl_result_name(res));
                stop(why);
                return;
            }
            break;
        }
        case K_PEEK: {
            uint32_t v = 0;
            Step any = *s;
            any.mask = 0xFFFFFFFFu;
            any.op = 5;
            any.value = 0;
            if (memory_holds(&any, &v)) {
                wl_xb_play_log("peek 0x%08x = 0x%x (%u)", (unsigned)s->address, (unsigned)v, (unsigned)v);
            } else {
                wl_xb_play_log("peek 0x%08x: not mapped", (unsigned)s->address);
            }
            break;
        }
        case K_TITLE_STEP: {
            if (P.treg == NULL) {
                stop("the step is gone");
                return;
            }
            P.tstep.frames = P.frames - P.started_frame;
            P.tstep.ticks = P.started_tick >= 0 && P.tick >= 0 ? P.played - P.started_played : -1;
            P.tstep.seconds = t;
            WlXboxPad tp;
            memset(&tp, 0, sizeof tp);
            P.tstep.pad = &tp;
            if (t >= P.tstep.timeout_s) {
                title_step_end(WL_XB_STEP_END_TIMEOUT);
                stop("timed out");
                return;
            }
            WlXbStepStatus st = P.treg->step.frame(P.treg->user, &P.tstep);
            wl_xbox_pad_merge(pad, &tp);
            if (st == WL_XB_STEP_RUNNING) {
                return;
            }
            if (st == WL_XB_STEP_FAILED) {
                title_step_end(WL_XB_STEP_END_FAILED);
                stop(P.tstep.why[0] ? P.tstep.why : "the step failed");
                return;
            }
            title_step_end(WL_XB_STEP_END_DONE);
            wl_xb_play_log("%s done (tick %lld)", s->name, (long long)P.tick);
            break;
        }
        case K_LOG: {
            char values[96] = "";
            int64_t x = 0, y = 0, z = 0;
            if (number_of("player_x_mm", &x) && number_of("player_y_mm", &y) && number_of("player_z_mm", &z)) {
                snprintf(values, sizeof values, " (at %.2f %.2f %.2f, tick %lld)", (double)x / 1000.0, (double)y / 1000.0,
                         (double)z / 1000.0, (long long)P.tick);
            } else if (P.tick >= 0) {
                snprintf(values, sizeof values, " (tick %lld)", (long long)P.tick);
            }
            wl_xb_play_log("%s%s", s->arg, values);
            // (a part of the frame rate: fps.h)
            wl_xb_fps_mark(s->arg, wl_xb_gpu_frames(), wl_xb_gpu_flips(), wl_platform_time_us());
            break;
        }
        case K_SCREENSHOT:
            // the picture is of the frames after the step began: the script waits for it (on the
            // Wii a one-frame capture, written whole before the next step)
            if (P.first && (P.set || P.lite)) {
                return; // (the button's set first)
            }
            if (P.first) {
                P.first = false;
                screenshot(s->arg, false, NULL);
                WL_TEX_TRACE(wl_tex_trace_request(s->arg)); // (the trace dumped with the picture's frames)
            }
            if (P.shot_frames > 0 || wl_xb_gpu_capture_busy()) {
                if (P.clock - P.started_clock < 10.0) {
                    return;
                }
                wl_xb_play_log("screenshot: not done after 10 s; the script goes on");
            }
            break;
        case K_SHOT:
#if defined(__wii__)
            // the next finished frame, written before the next step (10 s at most: a GPU that never
            // passes the copy keeps the block, which it may still write)
            if (P.first && (P.set || P.lite)) {
                return; // (the button's set first)
            }
            if (P.first && !shot_reserve_ready()) {
                // (the last shot's bands still on the log's writer: never the heap's 1.2 MB mid-run)
                if (!g_shot_waiting) {
                    g_shot_waiting = true;
                    g_shot_waits++;
                    wl_xb_play_log("shot %s waits for the last one's bands (still being written)", s->arg);
                }
                if (P.clock - P.started_clock < SHOT_WAIT_S) {
                    return;
                }
                g_shot_waiting = false;
                g_shot_skipped++;
                wl_xb_play_log("shot %s skipped: the last one's bands not written after %.0f s", s->arg, SHOT_WAIT_S);
                P.first = false;
                break;
            }
            if (P.first && g_shot_waiting) {
                g_shot_waiting = false;
                wl_xb_play_log("shot %s: the bands free after %.1f s", s->arg, P.clock - P.started_clock);
                P.started_clock = P.clock; // (the copy's 10 s from here)
            }
            if (P.first) {
                P.first = false;
                (void)shot_begin(s->arg, WL_GX_SHOT_NEXT);
                WL_TEX_TRACE(wl_tex_trace_request(s->arg)); // (the trace dumped with the picture's frames)
            }
            if (P.shot_bands != 0) {
                if (!wl_gx_shot_done()) {
                    if (P.clock - P.started_clock < 10.0) {
                        return;
                    }
                    shot_withdraw();
                    wl_xb_play_log("shot: not done after 10 s; the script goes on");
                } else {
                    shot_write();
                }
            }
#else
            // the host: under a cadence (a comparison) the step lasts the Wii's one frame (done at the
            // next frame point, as the console's shot once its copy is done), so the game is as far on
            // as the console's when the next step begins (a screenshot's two frames put a host run 2
            // ticks behind from its first shot, and a title's scripts that look every 30 ticks (Halo's) then 30
            // behind); the picture is a screenshot's (the frame after the console's), written while the
            // next steps run, and a quit waits for it. Without a cadence, a screenshot
            if (P.first && (P.set || P.lite)) {
                return; // (the button's set first)
            }
            if (P.first) {
                P.first = false;
                screenshot(s->arg, false, NULL);
                WL_TEX_TRACE(wl_tex_trace_request(s->arg)); // (the trace dumped with the picture's frames)
                P.shot_one_frame = P.cadence != 0;
                return;
            }
            if (!P.shot_one_frame && (P.shot_frames > 0 || wl_xb_gpu_capture_busy())) {
                if (P.clock - P.started_clock < 10.0) {
                    return;
                }
                wl_xb_play_log("screenshot: not done after 10 s; the script goes on");
            }
#endif
            break;
        case K_CAPTURE: {
            // the capture's frames are written whole before the next step (a quit right after
            // would cut it short): a wait of 5 s and 1 s a frame at most
            if (P.first && (P.set || P.lite)) {
                return; // (the button's set first)
            }
            if (P.first) {
                P.first = false;
                char path[WL_FS_PATH_MAX];
                shot_path(path, sizeof path, s->arg, "cap");
                wl_xb_gpu_capture(path, (uint32_t)s->number, 0);
                wl_xb_play_log("capture of %u frames to %s", (unsigned)s->number, path);
            }
            if (wl_xb_gpu_capture_busy()) {
                double limit = 5.0 + (double)s->number;
                if (P.clock - P.started_clock < limit) {
                    return;
                }
                wl_xb_play_log("capture: not done after %.0f s; the script goes on", limit);
            }
            break;
        }
        case K_DUMP:
            dump_ram(s->arg);
            break;
        case K_CONNECT:
            wl_xb_input_set_mode((uint32_t)s->sticks[0], (WlXbPortMode)(int)s->sticks[1]);
            break;
        case K_BOT_PLAYER:
            P.bots[(int)s->sticks[0]] = (int)s->sticks[1];
            break;
        case K_CADENCE:
            cadence_set((uint32_t)s->number, "the script");
            if (P.cadence != 0 && (int)s->sticks[0] != P.cadence_phase) {
                P.cadence_phase = (int)s->sticks[0];
                P.cadence_hold = 0;
                P.cadence_tries = 0;
                P.cadence_align = P.cadence_phase >= 0;
                if (P.cadence_phase >= 0) {
                    wl_xb_play_log("cadence: the frames put on %s ticks where the game's time begins (now, a load, a "
                                   "revert)", P.cadence_phase ? "odd" : "even");
                }
            }
            break;
        case K_STREAM:
            if (s->number != 0.0) {
                if (P.first && (P.set || P.lite)) {
                    return; // (the button's set first)
                }
                P.first = false;
                if (!stream_on(s->arg)) {
                    return;
                }
            } else if (!stream_off() && P.clock - P.started_clock < 20.0) {
                return; // (its frames to the writer and the file's close; the close at most 10 s on)
            }
            break;
        case K_QUIT:
            // a screenshot just before is written first (the card goes once the title has left), and a stream closed
            if (!stream_off() && P.clock - P.started_clock < 20.0) {
                return;
            }
            if ((wl_xb_gpu_capture_busy() || P.shot_frames > 0) && P.clock - P.started_clock < 10.0) {
                return;
            }
#if defined(WL_XBRT_HAVE_GXSOFT)
            if (shot_files_busy() != 0 && P.clock - P.started_clock < 10.0) {
                return; // (the host's picture files still with their writer)
            }
#endif
            cadence_report();
            wl_xb_play_log("script finished: quit");
            P.finished = true;
            wl_platform_log_flush();
            wl_xb_process_exit(0);
            return;
        default:
            break;
        }
        next_step();
    }
}

static WlResult load_script(void) {
    WlPlatformFile *f = NULL;
    WlResult r = wl_platform_fs_open(P.script_path, WL_FILE_READ, &f);
    if (r != WL_OK) {
        wl_xb_play_log("no script at %s (%s)", P.script_path, wl_result_name(r));
        return r;
    }
    uint64_t size = wl_platform_fs_size(f);
    char *text = size < (1u << 20) ? malloc((size_t)size + 1u) : NULL;
    P.steps = malloc(MAX_STEPS * sizeof *P.steps);
    if (text == NULL || P.steps == NULL || wl_platform_fs_read_at(f, 0, text, (uint32_t)size) != WL_OK) {
        wl_platform_fs_close(f);
        free(text);
        return WL_ERR_NOMEM;
    }
    wl_platform_fs_close(f);
    text[size] = '\0';
    int bad = 0;
    P.count = parse_script(text, P.steps, &bad);
    free(text);
    if (P.count < 0) {
        wl_xb_play_log("%s:%d: not a step", P.script_path, bad);
        return WL_ERR_FORMAT;
    }
    // (parsed into room for the most a script may have, 1024 steps of about 430 bytes: kept at its
    // own count, for the Wii's heap)
    Step *fit = realloc(P.steps, (size_t)(P.count > 0 ? P.count : 1) * sizeof *P.steps);
    if (fit != NULL) {
        P.steps = fit;
    }
    wl_xb_play_log("script %s, %d steps", P.script_path, P.count);
    if (P.count == 0) {
        P.finished = true;
    }
    return WL_OK;
}

// One frame of the harness (lock held).
static void play_frame(void) {
    P.frames++;
    wl_xb_lockstep_frame(P.frames); // (lockstep.h: a point when one is due)
    uint32_t vb = wl_xb_vblank_count();
    if (P.last_vblank != 0 && vb > P.last_vblank) {
        uint32_t d = vb - P.last_vblank;
        P.clock += (double)(d < 15u ? d : 15u) / VBLANK_HZ; // a long stall (loading) counts a quarter second
    }
    P.last_vblank = vb;
    if (g_ss_stopping || (g_ss_live && P.finished)) {
        (void)stream_off(); // (a stream the script left on, or one stopped whose close is still to come)
    }
    screenshot_poll();
    wl_xb_shotkey_frame(); // the button (shotkey.h)
    observe();
    int64_t menu = 0;
    if (P.mode != MODE_FREE && number_of("menu", &menu)) { // (free play: the controllers as without a harness)
        wl_xb_input_set_menu(menu != 0);
    }
    memset(P.out, 0, sizeof P.out);
    if (P.mode == MODE_SCRIPT) {
        int64_t busy = 0;
        bool inhibited = number_of("menu_busy", &busy) && busy != 0 && P.screen[0] != '\0';
        // a menu that takes no input yet gets no presses (a person would press again)
        if (!P.finished && inhibited && P.started) {
            int k = P.steps[P.current].kind;
            if (k == K_PRESS || k == K_SELECT || k == K_HOLD || k == K_STICK) {
                if (P.clock - P.started_clock >= 60.0) {
                    stop("the menus took no input for a minute");
                }
            } else {
                script_frame();
            }
        } else {
            script_frame();
        }
        for (uint32_t p = 0; p < WL_XB_PLAY_PORTS; p++) {
            wl_xbox_pad_merge(&P.out[p], &P.latched[p]);
            if (P.bots[p] != 0) {
                wl_xb_play_bot(&P.out[p], bot_ms(), P.bots[p] - 1, false);
            }
        }
    } else if (P.mode == MODE_BOT || P.mode == MODE_LOOK) {
        wl_xb_play_bot(&P.out[0], bot_ms(), P.seed, P.mode == MODE_LOOK);
    }
    if (g_frame_hook != NULL) {
        WlXbPlayFrame fr = {P.frames, vb, P.out};
        g_frame_hook(g_frame_user, &fr);
    }
    for (uint32_t p = 0; p < WL_XB_PLAY_PORTS && P.mode != MODE_FREE; p++) {
        wl_xb_input_set_script(p, &P.out[p]);
    }
}

void wl_xb_play_frame_point(void) {
    if (!P.active) {
        return;
    }
    if (!P.frame_point) {
        P.frame_point = true;
        wl_xb_play_log("frames from the title's frame point from now on");
    }
    cadence_wait();
    play_frame();
}

static void play_vblank(void *user) {
    (void)user;
    if (P.thread != NULL && !P.frame_point) {
        wl_xb_wake(P.thread);
    }
}

static void play_thread(WlXbThread *self, void *user) {
    (void)user;
    for (;;) {
        wl_xb_wait(self, WL_WAIT_FOREVER);
        if (!P.frame_point) {
            play_frame();
        }
    }
}

// The cadence's settings, before the script's step: WL_XB_WII_CADENCE (the host; "0" or "off" the off
// switch, "1" the Wii's, 2..15 vblanks) wins over the title folder's files `nocadence` and `cadence`
// (its text the vblanks, empty the Wii's)
static void cadence_start(void) {
    const char *env = getenv("WL_XB_WII_CADENCE");
    if (env != NULL && env[0] != '\0') {
        long n = strcmp(env, "off") == 0 ? 0 : strtol(env, NULL, 10);
        P.cadence_off = n <= 0;
        if (n > 0) {
            cadence_set(n == 1 ? g_cadence_wii : n > (long)CADENCE_MAX ? CADENCE_MAX : (uint32_t)n,
                        "WL_XB_WII_CADENCE");
        }
        return;
    }
    char path[WL_FS_PATH_MAX + 16];
    snprintf(path, sizeof path, "%s/nocadence", P.base_dir);
    if (wl_platform_fs_exists(path)) {
        P.cadence_off = true;
        return;
    }
    snprintf(path, sizeof path, "%s/cadence", P.base_dir);
    WlPlatformFile *f = NULL;
    if (wl_platform_fs_exists(path) && wl_platform_fs_open(path, WL_FILE_READ, &f) == WL_OK) {
        char text[8] = "";
        uint64_t size = wl_platform_fs_size(f);
        if (size > 0 && wl_platform_fs_read_at(f, 0, text, (uint32_t)(size < 7u ? size : 7u)) != WL_OK) {
            text[0] = '\0';
        }
        wl_platform_fs_close(f);
        long n = strtol(text, NULL, 10);
        cadence_set(n <= 1 ? g_cadence_wii : n > (long)CADENCE_MAX ? CADENCE_MAX : (uint32_t)n, "the file cadence");
    }
}

WlResult wl_xb_play_start(const char *setting, const char *base_dir, const char *out_dir) {
    if (setting == NULL || setting[0] == '\0') {
        return WL_OK;
    }
    if (P.active) {
        return WL_ERR_STATE;
    }
    snprintf(P.base_dir, sizeof P.base_dir, "%s", base_dir != NULL ? base_dir : "");
    (void)wl_xb_play_switch_register(); // ("switch <name> on|off": play_switch.h)
#if defined(__wii__)
    {
        // "shotheap": a shot that finds the bands' reserve busy asks the heap (as before), not waits for it
        char flag[WL_FS_PATH_MAX + 16];
        snprintf(flag, sizeof flag, "%s/shotheap", P.base_dir);
        g_shot_heap_ok = wl_platform_fs_exists(flag);
        if (g_shot_heap_ok) {
            wl_xb_play_log("shotheap: a shot that finds the bands' reserve busy asks the heap");
        }
        snprintf(flag, sizeof flag, "%s/shotstaleold", P.base_dir);
        g_shot_stale_old = wl_platform_fs_exists(flag);
        if (g_shot_stale_old) {
            wl_xb_play_log("shotstaleold: a set's picture taken once the last shot's copy is done (as before)");
        }
    }
#endif
    if (strncmp(setting, "bot", 3) == 0) {
        P.mode = MODE_BOT;
        P.seed = setting[3] == ':' ? atoi(setting + 4) : 0;
    } else if (strncmp(setting, "look", 4) == 0) {
        P.mode = MODE_LOOK;
        P.seed = setting[4] == ':' ? atoi(setting + 5) : 0;
    } else if (strcmp(setting, "free") == 0) {
        P.mode = MODE_FREE; // (the ports stay the console's controllers: nothing set below)
    } else if (strncmp(setting, "script:", 7) == 0 && setting[7] != '\0') {
        P.mode = MODE_SCRIPT;
        const char *path = setting + 7;
        if (strchr(path, ':') != NULL || path[0] == '/') {
            snprintf(P.script_path, sizeof P.script_path, "%s", path);
        } else {
            if (snprintf(P.script_path, sizeof P.script_path, "%s/%s", P.base_dir, path) >= (int)sizeof P.script_path) {
                wl_xb_play_log("the script's path is too long: %s/%s", P.base_dir, path);
                return WL_ERR_RANGE;
            }
        }
    } else {
        wl_xb_play_log("\"%s\" is not bot:, look:, script: or free", setting);
        return WL_ERR_ARG;
    }
    if (out_dir != NULL && out_dir[0] != '\0') {
        snprintf(P.out_dir, sizeof P.out_dir, "%s", out_dir);
    } else if (P.mode == MODE_SCRIPT) {
        snprintf(P.out_dir, sizeof P.out_dir, "%s", P.script_path);
        char *slash = strrchr(P.out_dir, '/');
        if (slash != NULL) {
            *slash = '\0';
        }
    } else {
        snprintf(P.out_dir, sizeof P.out_dir, "%s", P.base_dir);
    }
    P.tick = -1;
    P.last_game_tick = -1;
    P.cadence_phase = -1;
    P.cadence_tick = -1;
    cadence_start();
    if (P.mode == MODE_SCRIPT) {
        WlResult r = load_script();
        if (r != WL_OK) {
            return r;
        }
    }
    WlResult r = wl_xb_thread_create_host("play", play_thread, NULL, 64u << 10, PLAY_PRIORITY, &P.thread);
    if (r != WL_OK) {
        return r;
    }
    r = wl_xb_service_add_vblank_hook(play_vblank, NULL);
    if (r != WL_OK) {
        return r;
    }
    P.active = true;
    wl_xb_play_log("%s (output %s)", setting, P.out_dir);
    wl_xb_lockstep_start(P.base_dir, P.out_dir); // (lockstep.h: the file lockstep, WL_XB_LOCKSTEP)
    return WL_OK;
}
