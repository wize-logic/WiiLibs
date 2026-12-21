// SPDX-License-Identifier: MIT
// The console's audio as a game makes it (audio.c, the pump): a title at 4-8 frames a second whose frames
// hold the guest lock, some of them for 80-300 ms without a safe point; each frame starts short
// one-shot sounds (they end, and the voice processor traps on each idle voice for the guest's
// handler to take it out of its list) and feeds a stream its next list, as DirectSoundDoWork does;
// the guest's handler (the service's) answers the traps and the notifies. An output plays at its
// own pace on a thread of its own, as the console's audio thread does.
//
// The Xbox's handler answers a trap within the frame, so the frames a trapped front end leaves are
// its lateness alone (the guest lock here). Pass 6 made no frames while trapped (122 dry
// blocks on the console, 10 on a run before): with "audiotrapold" (WL_XBRT_AUDIO_TRAPOLD here) the holds that trap play
// dry; without, the voice processor goes on and none does.
#define _POSIX_C_SOURCE 200809L // setenv
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "greatest.h"
#include "wl/base/endian.h"
#include "wl/platform/host/audio_host.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/audio.h"
#include "xbox/runtime/devices.h"
#include "xbox/runtime/irq.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mmio.h"
#include "xbox/runtime/thread.h"

#define BLOCK 256u // the output's block (5.33 ms)
#define APU 0xFE800000u
#define VPV 0x200000u  // voice records
#define SGE 0x208000u  // buffer page table
#define SSL 0x210000u  // segment table
#define NOTE 0x220000u // notifiers
#define DATA 0x300000u // the one-shot sounds' samples (the page table maps them in order)
#define DATA_PAGES 64u
#define SDATA 0x400000u // the stream's samples
#define STREAM_V 0u
#define SHOT_FIRST 1u
#define SHOT_VOICES 24u
#define LIST_SAMPLES 9600u // 200 ms a list (the console's: 336 ms on average; shorter ones starve at 4-8 fps)
#define RUN_MS 8000u

static WlXbThread *g_boot;
static volatile bool g_play_stop;
static bool g_in_list[SHOT_FIRST + SHOT_VOICES];
static uint32_t g_traps_answered;

static void apu_w(uint32_t off, uint32_t v) {
    (void)wl_xb_mmio_write(APU + off, v, 4);
}

static uint32_t apu_r(uint32_t off) {
    uint64_t v = 0;
    (void)wl_xb_mmio_read(APU + off, 4, &v);
    return (uint32_t)v;
}

static void apu_m(uint32_t method, uint32_t v) {
    apu_w(0x20000u + method, v);
}

static uint8_t *rec(uint32_t v) {
    return (uint8_t *)wl_xb_phys_ptr(VPV + v * 0x80u);
}

// the 2D list as the test's set says (the handler takes an idle voice out, as DirectSound does)
static void relink(void) {
    uint32_t head = 0xFFFFu;
    for (uint32_t v = 0; v < SHOT_FIRST + SHOT_VOICES; v++) {
        if (g_in_list[v]) {
            uint8_t *r = rec(v);
            wl_wr_le32(r + 0x7C, (wl_rd_le32(r + 0x7C) & 0xFFFF0000u) | head);
            head = v;
        }
    }
    apu_w(0x2054u, head);
}

// The guest's interrupt handler (lock held): a trap takes its idle voice out of the list and lets
// the front end run; the notifies are DoWork's (the game's frame) to act on.
static void handler(void *user, uint32_t reasons) {
    (void)user;
    (void)reasons;
    const uint32_t ists = apu_r(0x1000u);
    if ((ists & 0x10u) != 0 && (apu_r(0x1100u) & 0xE0u) == 0xE0u) {
        const uint32_t v = apu_r(0x1304u);
        if (v >= SHOT_FIRST && v < SHOT_FIRST + SHOT_VOICES) {
            g_in_list[v] = false;
            relink();
        }
        apu_w(0x1100u, 0x80u);
        apu_w(0x1100u, 0x00u);
        g_traps_answered++;
    }
    if (ists != 0) {
        apu_w(0x1000u, ists);
    }
}

static void *player(void *arg) {
    (void)arg;
    static int16_t buf[BLOCK * 2];
    const uint64_t start = wl_platform_time_us();
    for (uint64_t n = 1; !g_play_stop; n++) {
        (void)wl_host_audio_render(buf, BLOCK);
        const uint64_t due = start + n * BLOCK * 1000000u / 48000u, now = wl_platform_time_us();
        if (due > now) {
            wl_platform_thread_sleep_us((uint32_t)(due - now));
        }
    }
    return NULL;
}

static uint32_t g_rng = 33u;
static uint32_t rnd(uint32_t lo, uint32_t hi) {
    g_rng = g_rng * 1103515245u + 12345u;
    return lo + (g_rng >> 8) % (hi - lo + 1u);
}

static void voice_common(uint32_t v, uint32_t fmt) {
    apu_m(0x2F8u, v);
    apu_m(0x300u, 0x14830820u);
    apu_m(0x304u, fmt | 6u | 7u << 5);
    apu_m(0x360u, 0x0FFF000Fu);
    apu_m(0x364u, 0xFFFFFFFFu);
    apu_m(0x368u, 0xFFFFFFFFu);
    apu_m(0x37Cu, 0);
}

// a one-shot sound of `samples` 16-bit samples from the start of DATA's page space
static void shot(uint32_t v, uint32_t samples) {
    voice_common(v, 1u << 28 | 1u << 30);
    apu_m(0x3A0u, 0);
    apu_m(0x3A4u, 0);
    apu_m(0x3DCu, samples - 1u);
    apu_m(0x120u, 0x1FFFFu);
    apu_m(0x124u, v);
    g_in_list[v] = true;
}

static uint32_t g_seg; // the stream's segments given so far

// list `which` (0 A, 1 B) of the stream: its next segment
static void give_list(uint32_t which) {
    const uint32_t idx = 0x10u + which;
    uint8_t *e = (uint8_t *)wl_xb_phys_ptr(SSL + idx * 8u);
    const uint32_t at = SDATA + (g_seg % 4u) * LIST_SAMPLES * 2u;
    wl_wr_le32(e, at);
    wl_wr_le32(e + 4, LIST_SAMPLES | 1u << 16); // 16-bit
    g_seg++;
    apu_m(0x2F8u, STREAM_V);
    apu_m(which == 0 ? 0x320u : 0x35Cu, idx << 8 | 1u);
}

static uint8_t notifier(uint32_t v, uint32_t which) {
    return ((uint8_t *)wl_xb_phys_ptr(NOTE))[(2u + v * 4u + which) * 16u + 15u];
}

static void notifier_clear(uint32_t v, uint32_t which) {
    ((uint8_t *)wl_xb_phys_ptr(NOTE))[(2u + v * 4u + which) * 16u + 15u] = 0;
}

// DirectSoundDoWork at the game's frame: a played list gets the stream's next segment
static void do_work(void) {
    for (uint32_t which = 0; which < 2u; which++) {
        if (notifier(STREAM_V, which) != 0) {
            notifier_clear(STREAM_V, which);
            give_list(which);
        }
    }
}

// the lock held for `ms` with a safe point every 10 ms (the service ticks and the handler run)
static void work(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 10u) {
        wl_platform_thread_sleep_ms(ms - t < 10u ? ms - t : 10u);
        wl_xb_unlock(g_boot);
        wl_platform_thread_sleep_us(500);
        (void)wl_xb_lock_within(g_boot, 5000);
    }
}

TEST a_game_at_4_to_8_fps_with_holds(void) {
    // the sounds' samples: a ramp, never 0
    for (uint32_t i = 0; i < DATA_PAGES * 2048u; i++) {
        wl_wr_le16((uint8_t *)wl_xb_phys_ptr(DATA + i * 2u), (uint16_t)(1000 + (int)(i % 64u) * 10));
    }
    for (uint32_t i = 0; i < 4u * LIST_SAMPLES; i++) {
        wl_wr_le16((uint8_t *)wl_xb_phys_ptr(SDATA + i * 2u), (uint16_t)(2000 + (int)(i % 32u) * 10));
    }
    apu_w(0x202Cu, VPV);
    apu_w(0x2030u, SGE);
    apu_w(0x2034u, SSL);
    apu_w(0x115Cu, NOTE);
    apu_w(0x1004u, 0xFFu);
    apu_w(0x1504u, 0x8000u); // idle voices trap
    for (uint32_t i = 0; i < DATA_PAGES; i++) {
        apu_m(0x804u, i);
        apu_m(0x808u, DATA + i * 0x1000u);
    }
    apu_w(0x1100u, 0);
    apu_w(0x2000u, 0x0Fu);
    // the stream: persistent, both lists given
    voice_common(STREAM_V, (1u << 28 | 1u << 30) | (1u << 24) | (1u << 23));
    give_list(0);
    give_list(1);
    apu_m(0x120u, 0x1FFFFu);
    apu_m(0x124u, STREAM_V);
    g_in_list[STREAM_V] = true;

    WlPlatformThread t;
    static uint8_t stack[64u << 10] __attribute__((aligned(64)));
    ASSERT_EQ(WL_OK, wl_platform_thread_create(&t, player, NULL, stack, sizeof stack, WL_THREAD_PRIO_AUDIO));
    wl_xb_unlock(g_boot);
    wl_platform_thread_sleep_ms(200);
    ASSERT(wl_xb_lock_within(g_boot, 5000));
    WlXbAudioStats a, b;
    wl_xb_audio_stats(&a);
    const uint64_t t0 = wl_platform_time_us();
    uint32_t frames = 0, holds = 0, held_ms = 0, next_shot = 0;
    while (wl_platform_time_us() - t0 < RUN_MS * 1000u) {
        // a game frame: DoWork, two new sounds, then the frame's work
        do_work();
        for (uint32_t k = 0; k < 2u; k++) {
            for (uint32_t tries = 0; tries < SHOT_VOICES; tries++) {
                const uint32_t v = SHOT_FIRST + next_shot++ % SHOT_VOICES;
                if (!g_in_list[v]) {
                    shot(v, rnd(2880u, 7200u)); // 60-150 ms
                    break;
                }
            }
        }
        const uint32_t frame_ms = rnd(125u, 250u);
        uint32_t hold = 0;
        if (frames % 3u == 1u) {
            hold = rnd(80u, 300u); // no safe point: card I/O, a load, paging I/O under the lock
            wl_platform_thread_sleep_ms(hold);
            holds++;
            held_ms += hold;
        }
        if (frame_ms > hold) {
            work(frame_ms - hold);
        }
        frames++;
    }
    wl_xb_audio_stats(&b);
    wl_xb_unlock(g_boot);
    g_play_stop = true;
    wl_platform_thread_join(t, NULL);
    const uint32_t secs = RUN_MS / 1000u;
    printf("%u game frames (%u fps), %u holds of %u ms in all; traps answered %u\n", (unsigned)frames,
           (unsigned)(frames / secs), (unsigned)holds, (unsigned)held_ms, (unsigned)g_traps_answered);
    printf("output: %u dry blocks (%u frames of silence played dry); APU: %u frames silent, %u trapped\n",
           (unsigned)(b.underruns - a.underruns), (unsigned)(b.silent_frames - a.silent_frames),
           (unsigned)(b.apu_silent - a.apu_silent), (unsigned)(b.apu_trapped - a.apu_trapped));
    printf("stream: %u frames starved, %u gaps (%u under 1 s, %u ms); pump: %u frames in %u runs, %u waits, %u went on\n",
           (unsigned)(b.stream_starved - a.stream_starved), (unsigned)(b.stream_gaps - a.stream_gaps),
           (unsigned)(b.stream_gaps_short - a.stream_gaps_short),
           (unsigned)((b.stream_gap_short_frames - a.stream_gap_short_frames) * 2u / 3u),
           (unsigned)(b.pump_frames - a.pump_frames), (unsigned)(b.pump_runs - a.pump_runs),
           (unsigned)(b.pump_isr_waits - a.pump_isr_waits), (unsigned)(b.pump_isr_went_on - a.pump_isr_went_on));
    ASSERT(b.pump);
    ASSERT(g_traps_answered > frames); // (two sounds a frame, each traps once)
    ASSERT(frames >= secs * 4u && frames <= secs * 8u);
#if defined(WL_XBRT_AUDIO_TRAPOLD)
    // a trap in a hold: no frames until the hold ends; the holds that outlast the queue play dry
    ASSERT_EQ(0u, b.apu_trapped - a.apu_trapped);
    ASSERT(b.underruns - a.underruns >= 10u);
#else
    // the frames go on through a trap the handler is held off from answering: none dry (a host
    // scheduler hiccup aside), and no frame of silence for every voice
    ASSERT(b.apu_trapped - a.apu_trapped > 0u);
    ASSERT(b.underruns - a.underruns <= 3u);
    ASSERT(b.apu_silent - a.apu_silent <= 64u);
#endif
    ASSERT(wl_xb_lock_within(g_boot, 5000));
    PASS();
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    WlXbMemConfig cfg;
    WlXbThreadConfig tcfg;
    WlXbServiceConfig sc;
    WlXbAudioConfig ac;

    GREATEST_MAIN_BEGIN();
#if defined(WL_XBRT_AUDIO_TRAPOLD)
    setenv("WL_XB_AUDIOTRAPOLD", "1", 1);
#endif
    wl_xb_mem_config_default(&cfg);
    wl_xb_thread_config_default(&tcfg);
    wl_xb_service_config_default(&sc);
    sc.vblank = false;
    wl_xb_service_set_handler(handler, NULL);
    if (wl_xb_mem_init(&cfg) != WL_OK || wl_xb_threads_init(&tcfg, &g_boot) != WL_OK ||
        wl_xb_service_start(&sc) != WL_OK) {
        return 2;
    }
    wl_xb_audio_config_default(&ac);
    ac.platform_old = wl_xb_audio_old_switches(NULL);
    wl_xb_audio_test_output_threaded(true);
    if (wl_xb_audio_attach(&ac) != WL_OK) {
        return 3;
    }
    RUN_TEST(a_game_at_4_to_8_fps_with_holds);
    if (!wl_xb_service_stop_within(3000)) {
        return 4;
    }
    GREATEST_MAIN_END();
}
