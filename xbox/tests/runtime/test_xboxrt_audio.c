// SPDX-License-Identifier: MIT
// The audio pump (audio.c): the guest lock held for 200 ms stretches without a safe point (card
// I/O, a load) while an output plays at its own pace on a thread of its own, as the console's
// audio thread does. The pump makes the APU's frames meanwhile, as the Xbox's APU makes them
// whatever the processor does: no block plays dry, and the APU's sample counter goes on. With
// "audiopumpold" (WL_XBRT_AUDIO_PUMPOLD here) the frames wait for the lock and every stretch
// longer than the queue plays dry.
#define _POSIX_C_SOURCE 200809L // setenv
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "greatest.h"
#include "wl/platform/host/audio_host.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/audio.h"
#include "xbox/runtime/devices.h"
#include "xbox/runtime/irq.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mmio.h"
#include "xbox/runtime/thread.h"

#define BLOCK 256u    // the output's block (audio.c starts it with 256 frames: 5.33 ms)
#define HOLDS 5u
#define HOLD_MS 200u
#define APU 0xFE800000u

static WlXbThread *g_boot;
static volatile bool g_play_stop;
static volatile uint32_t g_blocks;

static void handler(void *user, uint32_t reasons) {
    (void)user;
    (void)reasons;
}

// the output's thread: a block every 5.33 ms of the wall clock
static void *player(void *arg) {
    (void)arg;
    static int16_t buf[BLOCK * 2];
    const uint64_t start = wl_platform_time_us();
    for (uint64_t n = 1; !g_play_stop; n++) {
        (void)wl_host_audio_render(buf, BLOCK);
        __atomic_add_fetch(&g_blocks, 1u, __ATOMIC_SEQ_CST);
        const uint64_t due = start + n * BLOCK * 1000000u / 48000u, now = wl_platform_time_us();
        if (due > now) {
            wl_platform_thread_sleep_us((uint32_t)(due - now));
        }
    }
    return NULL;
}

TEST the_output_plays_through_the_guest_lock_held(void) {
    static uint8_t stack[64u << 10] __attribute__((aligned(64)));
    WlPlatformThread t;
    // the APU runs (the front end free, the sample counter on): its frames count samples
    ASSERT(wl_xb_mmio_write(APU + 0x1100u, 0, 4));
    ASSERT(wl_xb_mmio_write(APU + 0x2000u, 0x0Fu, 4));
    ASSERT_EQ(WL_OK, wl_platform_thread_create(&t, player, NULL, stack, sizeof stack, WL_THREAD_PRIO_AUDIO));
    wl_xb_unlock(g_boot);
    wl_platform_thread_sleep_ms(300); // the ticks fill the queue
    WlXbAudioStats s0, s1, a, b;
    wl_xb_audio_stats(&s0);
    uint32_t blocks0 = g_blocks, counted = 0, held_samples_min = UINT32_MAX;
    for (uint32_t i = 0; i < HOLDS; i++) {
        ASSERT(wl_xb_lock_within(g_boot, 5000));
        wl_xb_audio_stats(&a);
        const uint64_t t0 = wl_platform_time_us();
        wl_platform_thread_sleep_ms(HOLD_MS); // the lock kept, no safe point
        wl_xb_audio_stats(&b);
        const uint32_t held_ms = (uint32_t)((wl_platform_time_us() - t0) / 1000u);
        wl_xb_unlock(g_boot);
        counted += held_ms;
        const uint32_t samples = b.xgscnt - a.xgscnt;
        held_samples_min = samples < held_samples_min ? samples : held_samples_min;
        printf("hold %u: %u ms, %u dry blocks, the APU's counter +%u samples, pump frames +%u\n", (unsigned)i,
               (unsigned)held_ms, (unsigned)(b.underruns - a.underruns), (unsigned)samples,
               (unsigned)(b.pump_frames - a.pump_frames));
        wl_platform_thread_sleep_ms(100); // the ticks again
    }
    wl_xb_audio_stats(&s1);
    g_play_stop = true;
    wl_platform_thread_join(t, NULL);
    const uint32_t dry = s1.underruns - s0.underruns, blocks = g_blocks - blocks0;
    printf("%u ms held in %u stretches: %u of %u blocks dry; pump %u frames in %u runs, %u declined, %u missed\n",
           (unsigned)counted, (unsigned)HOLDS, (unsigned)dry, (unsigned)blocks, (unsigned)(s1.pump_frames - s0.pump_frames),
           (unsigned)(s1.pump_runs - s0.pump_runs), (unsigned)s1.pump_declined, (unsigned)s1.pump_misses);
    ASSERT(blocks >= HOLDS * HOLD_MS * 48u / BLOCK);
#if defined(WL_XBRT_AUDIO_PUMPOLD)
    ASSERT_FALSE(s1.pump);
    ASSERT_EQ(0u, s1.pump_frames);
    // each stretch outlasts the queue (32..80 ms): its rest plays dry, and the APU's time stops
    ASSERT(dry >= HOLDS * (HOLD_MS - 85u) * 48u / BLOCK / 2u);
    ASSERT(held_samples_min < HOLD_MS * 48u / 2u);
#else
    ASSERT(s1.pump);
    // a scheduler hiccup of the host aside: none dry
    ASSERT(dry <= 2u);
    ASSERT(s1.pump_frames - s0.pump_frames >= HOLDS * (HOLD_MS - 85u) * 3u / 2u);
    ASSERT_EQ(0u, s1.pump_declined);
    ASSERT_EQ(0u, s1.pump_misses);
    // the APU's time goes on through each stretch, as the output's does
    ASSERT(held_samples_min >= HOLD_MS * 48u * 8u / 10u);
#endif
    ASSERT(wl_xb_lock_within(g_boot, 5000));
    PASS();
}

#if !defined(WL_XBRT_AUDIO_PUMPOLD)
static void apu_w(uint32_t off, uint32_t v) {
    (void)wl_xb_mmio_write(APU + off, v, 4);
}

static void apu_m(uint32_t method, uint32_t v) {
    apu_w(0x20000u + method, v);
}
#endif

// A stream voice plays its one list out and waits for the guest's handler (this test's never
// answers: the line stays up) while the guest lock is held: the pump's frames wait for it while
// more than 8 ms are queued, then go on (the other voices must not go dry). With "audioisrold"
// (WL_XBRT_AUDIO_ISROLD here) they never wait.
TEST a_stream_out_of_data_waits_for_the_handler_while_the_queue_lasts(void) {
#if defined(WL_XBRT_AUDIO_PUMPOLD)
    SKIP();
#else
    const uint32_t vpv = 0x200000u, ssl = 0x210000u, note = 0x220000u, data = 0x300000u;
    // (the guest lock held, as the test before left it)
    for (uint32_t i = 0; i < 2400u; i++) { // 50 ms
        uint8_t *p = (uint8_t *)wl_xb_phys_ptr(data + i * 2u);
        p[0] = 0x00;
        p[1] = 0x10;
    }
    uint8_t *e = (uint8_t *)wl_xb_phys_ptr(ssl + 0x10u * 8u);
    e[0] = (uint8_t)data, e[1] = (uint8_t)(data >> 8), e[2] = (uint8_t)(data >> 16), e[3] = 0;
    e[4] = (uint8_t)2400u, e[5] = (uint8_t)(2400u >> 8), e[6] = 1, e[7] = 0; // 16-bit
    apu_w(0x202Cu, vpv);
    apu_w(0x2034u, ssl);
    apu_w(0x115Cu, note);
    apu_w(0x1004u, 0xFFu);
    apu_m(0x2F8u, 52);
    apu_m(0x300u, 0x14830820u);
    apu_m(0x304u, (1u << 28 | 1u << 30) | (1u << 24) | (1u << 23) | 6u | 7u << 5);
    apu_m(0x360u, 0x0FFF000Fu);
    apu_m(0x364u, 0xFFFFFFFFu);
    apu_m(0x368u, 0xFFFFFFFFu);
    apu_m(0x37Cu, 0);
    apu_m(0x320u, 0x10u << 8 | 1u);
    apu_m(0x120u, 0x1FFFFu);
    apu_m(0x124u, 52);
    WlPlatformThread t;
    static uint8_t stack[64u << 10] __attribute__((aligned(64)));
    g_play_stop = false;
    ASSERT_EQ(WL_OK, wl_platform_thread_create(&t, player, NULL, stack, sizeof stack, WL_THREAD_PRIO_AUDIO));
    wl_xb_unlock(g_boot);
    wl_platform_thread_sleep_ms(300); // the list plays out: the stream waits, the line is up
    WlXbAudioStats a, b;
    wl_xb_audio_stats(&a);
    for (uint32_t i = 0; i < 2u; i++) {
        ASSERT(wl_xb_lock_within(g_boot, 5000));
        wl_platform_thread_sleep_ms(HOLD_MS);
        wl_xb_unlock(g_boot);
        wl_platform_thread_sleep_ms(100);
    }
    wl_xb_audio_stats(&b);
    g_play_stop = true;
    wl_platform_thread_join(t, NULL);
    printf("stream: %u starved, %u gaps, %u tails; pump: %u waits, %u went on, %u frames; %u dry\n",
           (unsigned)b.stream_starved, (unsigned)b.stream_gaps, (unsigned)b.stream_tails,
           (unsigned)(b.pump_isr_waits - a.pump_isr_waits), (unsigned)(b.pump_isr_went_on - a.pump_isr_went_on),
           (unsigned)(b.pump_frames - a.pump_frames), (unsigned)(b.underruns - a.underruns));
    ASSERT(b.stream_starved > 0u);
    ASSERT_EQ(0u, b.stream_gaps); // (no data came)
    ASSERT(b.pump_frames - a.pump_frames >= 2u * (HOLD_MS - 85u) * 3u / 2u);
    ASSERT(b.underruns - a.underruns <= 2u);
#if defined(WL_XBRT_AUDIO_ISROLD)
    ASSERT_EQ(0u, b.pump_isr_waits);
    ASSERT_EQ(0u, b.pump_isr_went_on);
#else
    ASSERT(b.pump_isr_waits - a.pump_isr_waits > 0u);
    ASSERT(b.pump_isr_went_on - a.pump_isr_went_on > 0u);
#endif
    ASSERT(wl_xb_lock_within(g_boot, 5000));
    PASS();
#endif
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    WlXbMemConfig cfg;
    WlXbThreadConfig tcfg;
    WlXbServiceConfig sc;
    WlXbAudioConfig ac;

    GREATEST_MAIN_BEGIN();
#if defined(WL_XBRT_AUDIO_PUMPOLD)
    setenv("WL_XB_AUDIOPUMPOLD", "1", 1);
#endif
#if defined(WL_XBRT_AUDIO_ISROLD)
    setenv("WL_XB_AUDIOISROLD", "1", 1);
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
    RUN_TEST(the_output_plays_through_the_guest_lock_held);
    RUN_TEST(a_stream_out_of_data_waits_for_the_handler_while_the_queue_lasts);
    if (!wl_xb_service_stop_within(3000)) { // (and the pump's end with it)
        return 4;
    }
    GREATEST_MAIN_END();
}
