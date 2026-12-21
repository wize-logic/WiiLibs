// SPDX-License-Identifier: MIT
// The SPU2's frames to wl/platform's audio output (wl_ps2_audio.h).
#include "ps2/host/audio/wl_ps2_audio.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/platform.h"
#include "wl/platform/ring.h"

#define TAG "ps2audio"
#define ITEM_FRAMES 32u  // one SPU2 tick
#define RING_ITEMS 512u  // 16384 frames, 341 ms
#define WAIT_MAX_US 100000u

static WlSpscRing g_ring;
static int16_t g_store[RING_ITEMS * ITEM_FRAMES * 2u];
static int16_t g_stage[ITEM_FRAMES * 2u]; // producer: a partial item
static uint32_t g_stage_frames;
static const int16_t *g_cur; // consumer: the item being played
static uint32_t g_cur_off;
static uint32_t g_prime_items; // consumer: after running dry, play again once this much is queued
static bool g_primed;
static bool g_pace, g_started;
static uint64_t g_pushed, g_dropped, g_waited_us;
static atomic_uint g_played, g_silent;

static void ring_reset(bool pace, uint32_t prime_items) {
    wl_ring_init(&g_ring, g_store, ITEM_FRAMES * 4u, RING_ITEMS);
    g_stage_frames = 0;
    g_cur = NULL;
    g_cur_off = 0;
    g_pace = pace;
    g_prime_items = prime_items;
    g_primed = false;
    g_pushed = g_dropped = g_waited_us = 0;
    atomic_store(&g_played, 0u);
    atomic_store(&g_silent, 0u);
}

// The audio thread: whole items out of the ring, silence where there is none yet. Once it ran dry
// it waits for WL_PS2_AUDIO_PRIME_FRAMES before playing again, so an emulation slower than real time
// is heard in pieces of sound with gaps between them, not in grains of a tick each.
static void fill(void *user, int16_t *stereo, uint32_t frames) {
    (void)user;
    if (!g_primed && wl_ring_count(&g_ring) >= g_prime_items) g_primed = true;
    while (frames > 0) {
        if (g_cur == NULL) {
            g_cur = g_primed ? wl_ring_peek(&g_ring) : NULL;
            g_cur_off = 0;
            if (g_cur == NULL) {
                g_primed = false;
                memset(stereo, 0, frames * 4u);
                atomic_fetch_add_explicit(&g_silent, frames, memory_order_relaxed);
                return;
            }
        }
        uint32_t take = ITEM_FRAMES - g_cur_off;
        take = take < frames ? take : frames;
        memcpy(stereo, g_cur + g_cur_off * 2u, take * 4u);
        stereo += take * 2u;
        frames -= take;
        g_cur_off += take;
        atomic_fetch_add_explicit(&g_played, take, memory_order_relaxed);
        if (g_cur_off == ITEM_FRAMES) {
            wl_ring_discard(&g_ring);
            g_cur = NULL;
        }
    }
}

static void push_item(const int16_t *item) {
    if (g_pace && wl_ring_count(&g_ring) * ITEM_FRAMES > WL_PS2_AUDIO_PACE_FRAMES) {
        // the emulation is ahead of the sound: wait for the audio thread, as upstream's SDL host does
        const uint64_t start = wl_platform_time_us();
        uint64_t now = start;
        while (wl_ring_count(&g_ring) * ITEM_FRAMES > WL_PS2_AUDIO_PACE_FRAMES && now - start < WAIT_MAX_US) {
            wl_platform_thread_sleep_ms(1);
            now = wl_platform_time_us();
        }
        g_waited_us += now - start;
    }
    if (!wl_ring_push(&g_ring, item)) g_dropped += ITEM_FRAMES;
}

// every 30 s of the SPU2's sound, a line: how much of it was played, late (silence) or dropped
static void log_progress(void) {
    WlPs2AudioStats s;
    wl_ps2_audio_stats(&s);
    WL_LOG_I(TAG, "sound: %u s mixed, %u s played, %u s of silence (the emulation late), %u ms dropped, %u ms waited, %u ms queued",
             (unsigned)(s.pushed / WL_PS2_AUDIO_RATE), (unsigned)(s.played / WL_PS2_AUDIO_RATE),
             (unsigned)(s.silent / WL_PS2_AUDIO_RATE), (unsigned)(s.dropped * 1000u / WL_PS2_AUDIO_RATE),
             (unsigned)(s.waited_us / 1000u), (unsigned)(s.queued * 1000u / WL_PS2_AUDIO_RATE));
}

void wl_ps2_audio_push(const int16_t *stereo, uint32_t frames) {
    const uint64_t before = g_pushed;
    g_pushed += frames;
    if (g_started && before / (WL_PS2_AUDIO_RATE * 30u) != g_pushed / (WL_PS2_AUDIO_RATE * 30u)) log_progress();
    if (g_stage_frames == 0) {
        for (; frames >= ITEM_FRAMES; frames -= ITEM_FRAMES, stereo += ITEM_FRAMES * 2u) push_item(stereo);
    }
    while (frames > 0) {
        uint32_t take = ITEM_FRAMES - g_stage_frames;
        take = take < frames ? take : frames;
        memcpy(g_stage + g_stage_frames * 2u, stereo, take * 4u);
        g_stage_frames += take;
        stereo += take * 2u;
        frames -= take;
        if (g_stage_frames == ITEM_FRAMES) {
            push_item(g_stage);
            g_stage_frames = 0;
        }
    }
}

bool wl_ps2_audio_wanted(const char *title_dir) {
    char path[512];
    snprintf(path, sizeof path, "%s/noaudio", title_dir != NULL ? title_dir : ".");
    if (wl_platform_fs_exists(path)) return false;
#if !defined(__wii__)
    const char *env = getenv("PS2_NO_AUDIO");
    if (env != NULL && strcmp(env, "1") == 0) return false;
#endif
    return true;
}

bool wl_ps2_audio_start(void) {
    ring_reset(true, WL_PS2_AUDIO_PRIME_FRAMES / ITEM_FRAMES);
    // 288 frames is the console's AESND block (two calls of 144)
    if (wl_platform_audio_start(WL_PS2_AUDIO_RATE, 288, fill, NULL) != WL_OK) return false;
    if (!wl_platform_audio_threaded()) {
        wl_platform_audio_stop(); // nothing would drain the ring
        return false;
    }
    g_started = true;
    return true;
}

void wl_ps2_audio_stop(void) {
    if (!g_started) return;
    wl_platform_audio_stop();
    g_started = false;
}

void wl_ps2_audio_stats(WlPs2AudioStats *out) {
    out->pushed = g_pushed;
    out->dropped = g_dropped;
    out->played = atomic_load_explicit(&g_played, memory_order_relaxed);
    out->silent = atomic_load_explicit(&g_silent, memory_order_relaxed);
    out->waited_us = g_waited_us;
    out->queued = wl_ring_count(&g_ring) * ITEM_FRAMES + g_stage_frames;
}

void wl_ps2_audio_test_reset(bool pace, uint32_t prime_frames) { ring_reset(pace, prime_frames / ITEM_FRAMES); }

void wl_ps2_audio_test_fill(int16_t *stereo, uint32_t frames) { fill(NULL, stereo, frames); }
