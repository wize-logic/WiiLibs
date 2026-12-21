// SPDX-License-Identifier: MIT
// The audio hardware behind the title (devices.h): xbox/apu's APU and AC'97 models as devices,
// their interrupt lines, the service tick that runs the APU's frames and the AC'97's bus masters,
// and where the sound goes: the platform's audio output at 48 kHz (the Wii's AESND voice takes
// 48 kHz as it is), a WAV file on the host, an MMIO trace on the host, checksums of the mixbins and
// the output on the host.
//
// Pacing. The APU makes 1500 frames of 32 samples a second. With the platform output running on
// its own thread (the Wii), the tick keeps `latency_frames` frames queued ahead of it, so the
// guest's audio clock follows the output's; a tick that comes later than the queue lasts (the
// service thread waits for the guest lock: loads, restores, long frames) leaves the output dry,
// so the queue goes deeper after one, to 80 ms, and back after 10 s without (WlXboxApuQueue;
// the file "audioqueueold": a fixed 32 ms). Without one (the host's stub), frames follow the
// wall clock. Either way a tick does at most 64 frames: the guest falling far behind skips time
// rather than catching up in a burst. A run ends early after a frame that trapped or notified a
// stream's list (the ISR answers first, as on the Xbox, where it runs within the frame); the
// frames it left are due still, and the next tick makes them.
//
// The pump. The Xbox's APU makes its frames whatever the processor does (XDK-DS: envelopes and
// LFOs count 32-sample frames at 48 kHz, in hardware), but the tick runs only when the service
// thread has the guest lock, and a holder can keep it for hundreds of milliseconds without a safe
// point (card I/O, loads, captures: a console run had 218 s of silence with the queue at 80 ms). So beside
// the output's own thread a pump thread (above the guest's threads) looks every 2 ms, and when
// fewer than 16 ms of frames are queued (the tick is that late) makes them itself, without the
// guest lock: under the APU's own mutex (which every APU and AC'97 access, the tick's runs and the
// level polls' answers take or read), as a guarded run (apu.h): the memory it touches must have
// its frames now (the Wii's demand paging: a page without one would need the swap file, which needs
// the guest lock), the voice records, notifiers and segment entries checked before the run, sample
// pages as they come (one not there plays silence, counted). The Wii has one processor and the pump
// does not block in a run, so nothing takes a frame away meanwhile; a host with paging on and
// several cores has no pump. A run that ended for the ISR (a trap, a list notified) waits 2 ms for
// it unless the queue is nearly dry. The AC'97's bus masters move on at the next tick (the samples
// owed). Off: "audiopumpold" (WL_XB_AUDIOPUMPOLD); never in the deterministic mode (its clock is
// virtual) nor without a threaded output (the host's stub).
//
// The guest's handler. The Xbox's handler answers within the frame; here the guest lock can hold it
// off for hundreds of milliseconds. An idle-voice trap stops the front end's methods, not the
// voice processor (XDK-DS's frames are the hardware's): the frames go on with the active voices,
// the idle one (silent anyway) passed by, the trap and its line kept until the guest answers
// (WlXboxApuConfig.run_trapped). Pass 6 made none while trapped, so a hold that trapped played
// dry (one console run: 122 dry blocks, another 10; 7077 frames of silence for every voice from the
// ticks). Off: "audiotrapold" (WL_XB_AUDIOTRAPOLD); never in the deterministic mode. While the
// line is up with a stream out of data (its silence goes on), the pump waits for the handler as
// long as 8 ms or more are queued, then goes on (console runs without the wait: 55-82k starved
// stream frames). Off: "audioisrold" (WL_XB_AUDIOISROLD). (DirectSound's DPC maps the packets
// waiting; with none, the next comes from the title's Process at its own frame: the console's refills
// came 100-300 ms after a list ended, at 4-8 fps. The wait covers the handler's lateness only.)
//
// The pages ahead (only with the pump and paging): every 100 ms the tick (the guest lock held,
// `am` not) walks the sample pages the voices read in the next 2 s, brings the absent ones in and
// uses the others (their R bits: the paging clock passes them by), as the Xbox's sample memory is
// always there; and a method that starts a voice or gives it data (VOICE_ON, unpause, a stream's
// list, a buffer's base or position) brings that voice's first pages in at once, with the guest's
// own access, so a hold right after it finds them (a console run: 884 reads missed, 486 and 398 in two
// windows, each one voice through a 226-246 ms stretch; pass 6 looked every 20 ms, 160 ms ahead,
// at the voices of the last look). Off: "audiolookold" (WL_XB_AUDIOLOOKOLD: pass 6's look), and
// "audioaheadold" (WL_XB_AUDIOAHEADOLD: none).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/platform.h"
#include "wl/platform/ring.h"
#include "wl/base/endian.h"
#include "xbox/apu/ac97.h"
#include "xbox/apu/apu.h"
#include "xbox/apu/apu_regs.h"
#include "xbox/runtime/audio.h"
#include "xbox/runtime/mem_internal.h"
#include "xbox/runtime/page_census.h"
#include "xbox/runtime/crash.h"
#include "xbox/runtime/devices.h"
#include "xbox/runtime/lean.h"
#include "xbox/runtime/irq.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mmio.h"
#include "xbox/runtime/thread.h"

#define TAG "xbaudio"
#define FRAME_SAMPLES (WL_XBOX_APU_FRAME * 2u) // stereo int16 a frame
#define RING_FRAMES 128u                       // 85 ms
#define TICK_MAX_FRAMES 64u

static WlXboxApu *g_apu;
static WlXboxAc97 *g_ac97;
static WlXbAudioConfig g_cfg;
static WlSpscRing g_ring;
static int16_t g_ring_store[RING_FRAMES * FRAME_SAMPLES];
static int16_t g_tick_buf[TICK_MAX_FRAMES * FRAME_SAMPLES];
static bool g_output;          // the platform output runs (on its own thread)
static uint64_t g_start_us;    // wall-clock pacing: when frame 0 was due
static uint64_t g_frames_made; // frames the tick made (wall-clock pacing)
static const int16_t *g_cur;   // the audio thread: the frame being played out ...
static uint32_t g_cur_off;     // ... and how much of it
static volatile uint32_t g_underruns;
static volatile uint32_t g_silent_out; // the audio thread: frames of silence it played (dry)
static WlXboxApuQueue g_queue;         // the tick: how deep the output's queue is kept
static bool g_queue_fixed;             // "audioqueueold": the queue stays at latency_frames
static struct {
    uint32_t seen;          // g_underruns at the last tick
    uint64_t last_us;       // the last tick (0: none yet)
    uint32_t gap_us_max;    // the longest gap between ticks in the status window
    uint32_t gaps_over;     // ticks that came after the queue had run out
} g_pace;
#define QUEUE_MAX_FRAMES 120u // 80 ms (the ring holds 128)
#define WL_AUDIO_OLD_XB_QUEUE (1u << 31) // (xbox/runtime's own: not passed to the platform)
#define WL_AUDIO_OLD_XB_PUMP (1u << 30)  // (the same)
#define WL_AUDIO_OLD_XB_ISR (1u << 29)   // (the same)
#define WL_AUDIO_OLD_XB_AHEAD (1u << 28) // (the same)
#define WL_AUDIO_OLD_XB_TRAP (1u << 27)  // (the same)
#define WL_AUDIO_OLD_XB_LOOK (1u << 26)  // (the same)
#define WL_AUDIO_OLD_XB                                                                            \
    (WL_AUDIO_OLD_XB_QUEUE | WL_AUDIO_OLD_XB_PUMP | WL_AUDIO_OLD_XB_ISR | WL_AUDIO_OLD_XB_AHEAD |    \
     WL_AUDIO_OLD_XB_TRAP | WL_AUDIO_OLD_XB_LOOK)
#define PUMP_PERIOD_US 2000u
#define PUMP_LOW 24u       // 16 ms: fewer queued, the pump makes frames ...
#define PUMP_FILL 36u      // ... up to 24 ms
#define PUMP_DRY 12u       // 8 ms: a run that ended for the ISR goes on below this
#define PUMP_STACK (32u << 10)
#define AHEAD_FRAMES 3000u   // 2 s: the sample pages the voices read next, kept in by the tick ...
#define AHEAD_FRAMES_OLD 240u // ... (audiolookold: 160 ms, brought in only)
#define AHEAD_PAGES 1024u
#define AHEAD_PERIOD_US 100000u   // (every page used once a round of the paging clock is plenty;
#define AHEAD_PERIOD_OLD_US 20000u // a voice started meanwhile is looked at when it starts)
#define MARK_PAGES 128u
static struct {
    bool locking;            // the pump was started: the APU's state is under `am` (never cleared)
    volatile bool stop;      // the service stops (wl_xb_service_add_stop_hook)
    bool joined;
    WlPlatformMutex am;      // the APU's and the AC'97's state
    WlPlatformThread thread;
    void *stack;
    bool guard;              // phys_ptr answers only for pages that have their frames (`am` held)
    uint32_t ac97_owed;      // samples the pump made that the AC'97 has not moved on by
    volatile uint32_t apu_line, ac97_line; // the interrupt lines as the last access or run left them
    volatile uint32_t runs, frames, declined, misses;
    bool isr_old;            // "audioisrold": the pump does not wait for the guest's interrupt handler
    uint32_t isr_waits;      // looks that waited for it (the line up, a trap or a stream out of data)
    uint32_t isr_went_on;    // ... and runs that went on without it (the output nearly dry)
    bool ahead;              // the tick brings in the sample pages the voices read next (not "audioaheadold")
    bool look_old;           // "audiolookold": 160 ms ahead, absent pages alone, no look at a voice's start
    uint64_t ahead_next_us;
    uint32_t ahead_looks, ahead_brought; // the tick's looks ahead, the pages they brought in
    uint32_t ahead_kept;                 // ... and the pages there they used (kept from the clock)
    uint32_t mark_looks, mark_brought;   // looks at a voice's start (the guest's access), pages brought in
    uint32_t ahead_pages[AHEAD_PAGES];
    uint32_t mark_pages[MARK_PAGES];
    uint64_t stretch_first_us, stretch_last_us; // the pump's runs since the last tick
    uint32_t stretch_ms_max;                    // the longest such stretch in the status window
    int16_t buf[PUMP_FILL * FRAME_SAMPLES];
} g_pump;
static bool g_test_threaded; // wl_xb_audio_test_output_threaded
#if !defined(__wii__)
static FILE *g_wav, *g_trace, *g_hash;
static uint64_t g_wav_frames;
static struct {
    uint64_t frames;
    uint32_t bins, out; // FNV-1a over every frame's 32 x 32 bin words and 64 output samples
} g_sum;
#endif
static struct {
    uint64_t run_us, run_frames;
    uint32_t runs; // the ticks' runs (frames a run: how many frames a window can take)
    uint32_t tick_us_max;
    uint64_t next_status_us;
} g_cost;

// The pump's guarded runs: every page of the bytes has its frame and is not in swap I/O (the
// tables as the MMU lock keeps them whole; the frames do not move while the pump runs: one
// processor, and the pump does not block in a run).
static bool frames_there(uint32_t phys, uint32_t bytes) {
    if (g_xb_pg_frames == 0) {
        return true; // without paging the OS backs every page
    }
    const uint32_t first = phys >> WL_XB_PAGE_SHIFT, last = (phys + bytes - 1u) >> WL_XB_PAGE_SHIFT;
    bool ok = true;
    const uint32_t level = wl_xb_mmu_lock();
    for (uint32_t p = first; p <= last && ok; p++) {
        ok = g_xb_pg_frame[p] != 0 && (g_xb_pg_flags[p] & WL_XB_PG_IO) == 0;
    }
    wl_xb_mmu_unlock(level);
    return ok;
}

static uint8_t *phys_ptr(void *user, uint32_t phys, uint32_t bytes) {
    (void)user;
    const uint32_t ram = wl_xb_ram_bytes();
    if (phys >= ram || bytes > ram - phys) {
        return NULL;
    }
    if (g_pump.guard) {
        if (bytes != 0 && !frames_there(phys, bytes)) {
            return NULL;
        }
    } else {
        wl_xb_census_phys(phys, bytes, WL_XB_CU_APU);
    }
    return wl_xb_phys_ptr(phys);
}

static inline void am_lock(void) {
    if (g_pump.locking) {
        wl_platform_mutex_lock(g_pump.am);
    }
}

static inline void am_unlock(void) {
    if (g_pump.locking) {
        wl_platform_mutex_unlock(g_pump.am);
    }
}

// (`am` held) the lines as the state now says, for the level polls (which do not take `am`)
static void lines_note(void) {
    if (g_pump.locking) {
        __atomic_store_n(&g_pump.apu_line, wl_xbox_apu_irq(g_apu) ? 1u : 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_pump.ac97_line, wl_xbox_ac97_irq(g_ac97) ? 1u : 0u, __ATOMIC_RELEASE);
    }
}

// ---- The trace (host) --------------------------------------------------------------------------

static void trace(const char *dev, char rw, uint32_t off, unsigned size, uint32_t v) {
#if !defined(__wii__)
    if (g_trace == NULL) {
        return;
    }
    WlXbSymbol sym;
    const uintptr_t pc = wl_xb_mmio_fault_pc();
    uint32_t fn = 0, at = 0;
    if (pc != 0 && wl_xb_symbolize(pc, &sym)) {
        fn = sym.guest_va;
        at = (uint32_t)(pc - sym.host);
    }
    fprintf(g_trace, "%llu %s %c %05x %u %08x sub_%08X+%x\n", // host only
            (unsigned long long)wl_platform_time_us(), dev, rw, (unsigned)off, size, (unsigned)v,
            (unsigned)fn, (unsigned)at);
#else
    (void)dev;
    (void)rw;
    (void)off;
    (void)size;
    (void)v;
#endif
}

// ---- The checksums (host) ----------------------------------------------------------------------

#if !defined(__wii__)
static uint32_t fnv_words(uint32_t h, const uint32_t *w, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t b = 0; b < 32u; b += 8u) {
            h = (h ^ ((w[i] >> b) & 0xFFu)) * 16777619u;
        }
    }
    return h;
}

static void hash_frame(void *user, const int32_t *bins, const int16_t *out) {
    (void)user;
    uint32_t w[WL_XBOX_APU_BINS * WL_XBOX_APU_FRAME];
    const uint32_t nb = WL_XBOX_APU_BINS * WL_XBOX_APU_FRAME;
    for (uint32_t i = 0; i < nb; i++) {
        w[i] = (uint32_t)bins[i];
    }
    g_sum.bins = fnv_words(g_sum.bins, w, nb);
    if (out != NULL) {
        for (uint32_t i = 0; i < FRAME_SAMPLES; i++) {
            w[i] = (uint16_t)out[i];
        }
        g_sum.out = fnv_words(g_sum.out, w, FRAME_SAMPLES);
    }
    if (++g_sum.frames % (WL_XBOX_APU_RATE / WL_XBOX_APU_FRAME) == 0) {
        fprintf(g_hash, "frame %llu bins %08x out %08x\n", (unsigned long long)g_sum.frames,
                (unsigned)g_sum.bins, (unsigned)g_sum.out); // host only
        fflush(g_hash);
    }
}
#endif

// ---- The devices -------------------------------------------------------------------------------

static uint32_t pages_in(const uint32_t *pages, uint32_t n, bool use);

static uint32_t apu_read(void *user, uint32_t off, unsigned size) {
    (void)user;
    am_lock();
    const uint32_t v = wl_xbox_apu_read(g_apu, off, size);
    lines_note();
    am_unlock();
    trace("apu", 'R', off, size, v);
    return v;
}

static void apu_write(void *user, uint32_t off, uint32_t value, unsigned size) {
    (void)user;
    trace("apu", 'W', off, size, value);
    am_lock();
    wl_xbox_apu_write(g_apu, off, value, size);
    lines_note();
    // a voice started or given data: its first pages now, with the guest's own access (the guest
    // lock held), not at the next tick, which a hold may keep off past the voice's first frames
    const bool look = g_pump.ahead && !g_pump.look_old && wl_xbox_apu_has_marked(g_apu);
    const uint32_t n = look ? wl_xbox_apu_marked_pages(g_apu, AHEAD_FRAMES, g_pump.mark_pages, MARK_PAGES) : 0;
    am_unlock();
    if (look) {
        g_pump.mark_looks++;
        g_pump.mark_brought += pages_in(g_pump.mark_pages, n, true);
    }
}

static uint32_t ac97_read(void *user, uint32_t off, unsigned size) {
    (void)user;
    am_lock();
    const uint32_t v = wl_xbox_ac97_read(g_ac97, off, size);
    lines_note();
    am_unlock();
    trace("ac97", 'R', off, size, v);
    return v;
}

static void ac97_write(void *user, uint32_t off, uint32_t value, unsigned size) {
    (void)user;
    trace("ac97", 'W', off, size, value);
    am_lock();
    wl_xbox_ac97_write(g_ac97, off, value, size);
    lines_note();
    am_unlock();
}

static bool apu_irq(void *user) {
    (void)user;
    if (g_pump.locking) {
        return __atomic_load_n(&g_pump.apu_line, __ATOMIC_ACQUIRE) != 0;
    }
    return wl_xbox_apu_irq(g_apu);
}

static bool ac97_irq(void *user) {
    (void)user;
    if (g_pump.locking) {
        return __atomic_load_n(&g_pump.ac97_line, __ATOMIC_ACQUIRE) != 0;
    }
    return wl_xbox_ac97_irq(g_ac97);
}

// ---- The output --------------------------------------------------------------------------------

// The audio thread: plays the queued frames out, silence when there are none.
static void fill(void *user, int16_t *stereo, uint32_t frames) {
    (void)user;
    while (frames > 0) {
        if (g_cur == NULL) {
            g_cur = wl_ring_peek(&g_ring);
            g_cur_off = 0;
            if (g_cur == NULL) {
                memset(stereo, 0, frames * 4u);
                g_underruns++;
                g_silent_out += frames;
                return;
            }
        }
        uint32_t take = WL_XBOX_APU_FRAME - g_cur_off;
        take = take < frames ? take : frames;
        memcpy(stereo, g_cur + g_cur_off * 2u, take * 4u);
        stereo += take * 2u;
        frames -= take;
        g_cur_off += take;
        if (g_cur_off == WL_XBOX_APU_FRAME) {
            wl_ring_discard(&g_ring);
            g_cur = NULL;
        }
    }
}

#if !defined(__wii__)
static void wav_header(void) {
    uint8_t h[44];
    const uint32_t data = (uint32_t)(g_wav_frames * 4u);
    memcpy(h, "RIFF", 4);
    wl_wr_le32(h + 4, 36u + data);
    memcpy(h + 8, "WAVEfmt ", 8);
    wl_wr_le32(h + 16, 16);
    wl_wr_le16(h + 20, 1); // PCM
    wl_wr_le16(h + 22, 2); // stereo
    wl_wr_le32(h + 24, WL_XBOX_APU_RATE);
    wl_wr_le32(h + 28, WL_XBOX_APU_RATE * 4u);
    wl_wr_le16(h + 32, 4);
    wl_wr_le16(h + 34, 16);
    memcpy(h + 36, "data", 4);
    wl_wr_le32(h + 40, data);
    fseek(g_wav, 0, SEEK_SET);
    fwrite(h, 1, sizeof h, g_wav);
    fseek(g_wav, 0, SEEK_END);
}

static void wav_write(const int16_t *pcm, uint32_t frames) {
    uint8_t buf[TICK_MAX_FRAMES * FRAME_SAMPLES * 2u];
    const uint32_t n = frames * FRAME_SAMPLES;
    for (uint32_t i = 0; i < n; i++) {
        wl_wr_le16(buf + 2u * i, (uint16_t)pcm[i]);
    }
    fwrite(buf, 2, n, g_wav);
    const uint64_t before = g_wav_frames / WL_XBOX_APU_RATE;
    g_wav_frames += (uint64_t)frames * WL_XBOX_APU_FRAME;
    if (g_wav_frames / WL_XBOX_APU_RATE != before) {
        wav_header(); // a valid file each second, whenever the run ends
        fflush(g_wav);
    }
}
#endif

// ---- The pages ahead ---------------------------------------------------------------------------

// The guest lock held, `am` not (a touch may wait for the swap file, as the run's own reads may):
// the pages the voices read next. Each absent one is brought in; with `use`, each one there is
// used too (its R bit: the paging clock passes it by on its next round), as the Xbox's sample
// memory is always there. Returns the pages brought in.
static uint32_t pages_in(const uint32_t *pages, uint32_t n, bool use) {
    uint32_t brought = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t p = pages[i];
        if (p >= wl_xb_ram_bytes()) {
            continue;
        }
        const bool there = frames_there(p, 4096u);
        if (!there || use) {
            (void)*(volatile const uint8_t *)wl_xb_phys_ptr(p); // (faults it in, or marks it used)
            brought += !there;
            g_pump.ahead_kept += there;
        }
    }
    return brought;
}

// ---- The tick ----------------------------------------------------------------------------------

static void tick(void *user) {
    (void)user;
    uint32_t want;
    const uint64_t now = wl_xb_time_us();
    am_lock();
    if (g_pump.stretch_first_us != 0) {
        // the pump kept the output going since the last tick: for how long
        const uint32_t ms = (uint32_t)((g_pump.stretch_last_us - g_pump.stretch_first_us) / 1000u);
        g_pump.stretch_ms_max = ms > g_pump.stretch_ms_max ? ms : g_pump.stretch_ms_max;
        g_pump.stretch_first_us = 0;
    }
    if (g_output && !wl_xb_deterministic()) { // the deterministic mode: by the (virtual) clock
        const uint32_t queued = wl_ring_count(&g_ring);
        // the gap since the last tick, against what the queue held (1.5 frames a millisecond)
        if (g_pace.last_us != 0 && now > g_pace.last_us) {
            const uint64_t gap = now - g_pace.last_us;
            const uint32_t gap_us = gap > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)gap;
            g_pace.gap_us_max = gap_us > g_pace.gap_us_max ? gap_us : g_pace.gap_us_max;
            g_pace.gaps_over += gap * 3u / 2000u > g_queue.target;
        }
        g_pace.last_us = now;
        const uint32_t runs = g_underruns;
        const bool dry = runs != g_pace.seen;
        g_pace.seen = runs;
        want = wl_xbox_apu_queue_want(&g_queue, queued, dry && !g_queue_fixed);
    } else {
        const uint64_t due = (now - g_start_us) * (WL_XBOX_APU_RATE / WL_XBOX_APU_FRAME) / 1000000u;
        if (due > g_frames_made + 4u * TICK_MAX_FRAMES) {
            g_frames_made = due - TICK_MAX_FRAMES; // far behind: skip ahead
        }
        want = due > g_frames_made ? (uint32_t)(due - g_frames_made) : 0;
    }
    want = want < TICK_MAX_FRAMES ? want : TICK_MAX_FRAMES;
    if (want == 0) {
        am_unlock();
        return;
    }
    const uint64_t t0 = wl_platform_time_us();
    const uint32_t done = wl_xbox_apu_run(g_apu, want, g_tick_buf);
    const uint32_t spent = (uint32_t)(wl_platform_time_us() - t0);
    g_cost.run_us += spent;
    g_cost.run_frames += done;
    g_cost.runs++;
    g_cost.tick_us_max = spent > g_cost.tick_us_max ? spent : g_cost.tick_us_max;
    g_frames_made += done;
    wl_xbox_apu_queue_made(&g_queue, done);
    wl_xbox_ac97_advance(g_ac97, done * WL_XBOX_APU_FRAME + g_pump.ac97_owed);
    g_pump.ac97_owed = 0;
    if (g_output) {
        for (uint32_t i = 0; i < done; i++) {
            if (!wl_ring_push(&g_ring, g_tick_buf + i * FRAME_SAMPLES)) {
                break; // full: the output stopped consuming
            }
        }
    }
#if !defined(__wii__)
    if (g_wav != NULL) {
        wav_write(g_tick_buf, done);
    }
#endif
    lines_note();
    const uint32_t ahead =
        g_pump.ahead && now >= g_pump.ahead_next_us
            ? wl_xbox_apu_ahead_pages(g_apu, g_pump.look_old ? AHEAD_FRAMES_OLD : AHEAD_FRAMES, g_pump.ahead_pages,
                                      g_pump.look_old ? 128u : AHEAD_PAGES)
            : 0;
    am_unlock();
    if (g_pump.ahead && now >= g_pump.ahead_next_us) {
        // the pump's runs then find these pages there
        g_pump.ahead_next_us = now + (g_pump.look_old ? AHEAD_PERIOD_OLD_US : AHEAD_PERIOD_US);
        g_pump.ahead_looks++;
        g_pump.ahead_brought += pages_in(g_pump.ahead_pages, ahead, !g_pump.look_old);
    }
    if (!WL_XB_LEAN && now >= g_cost.next_status_us) { // (the lean build: no status lines, lean.h)
        g_cost.next_status_us = now + 10000000u;
        wl_xb_audio_log_status();
    }
}

// ---- The pump ----------------------------------------------------------------------------------

// `am` held, `queued` frames waiting: whether the frames wait for the guest's interrupt handler
// (wl_xbox_apu_waits_for_isr). A trapped front end makes only silence until it answers, which is
// no better than the queue playing out; a stream out of data stays silent while the others play,
// so those frames are made once fewer than 8 ms are queued (counted).
static bool pump_waits(uint32_t queued) {
    if (g_pump.isr_old || !wl_xbox_apu_waits_for_isr(g_apu)) {
        return false;
    }
    if (!wl_xbox_apu_running(g_apu) || queued >= PUMP_DRY) {
        return true;
    }
    g_pump.isr_went_on++;
    return false;
}

// `am` held: one look. Returns whether the APU's line is up after it.
static bool pump_look(void) {
    uint32_t queued = wl_ring_count(&g_ring);
    if (queued >= PUMP_LOW) {
        return false; // the tick keeps up
    }
    if (!wl_xbox_apu_guard_ready(g_apu)) {
        g_pump.declined++;
        return false;
    }
    // The guest's interrupt handler owes an answer that holds the sound back (a trap: every frame
    // silence; a stream out of data: its silence goes on): on the Xbox it answers within the frame,
    // so the frames wait for it while more than 8 ms are queued. Then a trapped front end makes no
    // frames at all (the queue plays out), a stream's silence goes on with the other voices.
    if (pump_waits(queued)) {
        g_pump.isr_waits++;
        return true; // (the line is up: raised again)
    }
    WlXboxApuStats before;
    wl_xbox_apu_stats(g_apu, &before);
    uint32_t made = 0;
    g_pump.guard = true;
    while (queued + made < PUMP_FILL) {
        const uint32_t want = PUMP_FILL - queued - made;
        const uint32_t done = wl_xbox_apu_run_guarded(g_apu, want, g_pump.buf + made * FRAME_SAMPLES);
        made += done;
        if (done == want || queued + made >= PUMP_DRY) {
            break; // all made, or it ended for the ISR with the output not yet nearly dry
        }
        if (pump_waits(queued + made)) {
            break;
        }
    }
    g_pump.guard = false;
    uint32_t pushed = 0;
    while (pushed < made && wl_ring_push(&g_ring, g_pump.buf + pushed * FRAME_SAMPLES)) {
        pushed++;
    }
    g_frames_made += made;
    wl_xbox_apu_queue_made(&g_queue, made);
    g_pump.ac97_owed += made * WL_XBOX_APU_FRAME;
#if !defined(__wii__)
    if (g_wav != NULL) {
        wav_write(g_pump.buf, made); // (the host's pump runs only without paging: the file may wait)
    }
#endif
    WlXboxApuStats after;
    wl_xbox_apu_stats(g_apu, &after);
    g_pump.runs++;
    g_pump.frames += made;
    g_pump.misses += after.guard_misses - before.guard_misses;
    const uint64_t now = wl_platform_time_us();
    if (g_pump.stretch_first_us == 0) {
        g_pump.stretch_first_us = now;
    }
    g_pump.stretch_last_us = now;
    lines_note();
    return g_pump.apu_line != 0 || g_pump.ac97_line != 0;
}

static void *pump_main(void *arg) {
    (void)arg;
    while (!g_pump.stop) {
        wl_platform_thread_sleep_us(PUMP_PERIOD_US);
        if (wl_ring_count(&g_ring) >= PUMP_LOW) {
            continue; // (no lock: the count only falls meanwhile, and the next look sees it)
        }
        wl_platform_mutex_lock(g_pump.am);
        const bool line = !g_pump.stop && pump_look();
        wl_platform_mutex_unlock(g_pump.am);
        if (line) {
            wl_xb_service_raise(WL_XB_SVC_IRQ); // (the holder's next safe point, or the service thread)
        }
    }
    return NULL;
}

static void pump_stop(void *user) {
    (void)user;
    if (g_pump.stack == NULL || g_pump.joined) {
        return;
    }
    g_pump.stop = true;
    wl_platform_thread_join(g_pump.thread, NULL);
    g_pump.joined = true;
}

static void pump_start(void) {
    if ((g_cfg.platform_old & WL_AUDIO_OLD_XB_PUMP) != 0) {
        WL_LOG_I(TAG, "pump: off (audiopumpold): the frames wait for the guest lock");
        return;
    }
#if !defined(__wii__)
    if (g_xb_pg_frames != 0) {
        // its reads need the console's one processor: here a guest thread may take a frame away
        // while it reads
        WL_LOG_I(TAG, "pump: off (paging on a host)");
        return;
    }
#endif
    if (wl_platform_mutex_create(&g_pump.am) != WL_OK) {
        return;
    }
    g_pump.stack = aligned_alloc(64, PUMP_STACK);
    if (g_pump.stack == NULL) {
        wl_platform_mutex_destroy(g_pump.am);
        return;
    }
    wl_platform_stack_fill(g_pump.stack, PUMP_STACK);
    g_pump.isr_old = (g_cfg.platform_old & WL_AUDIO_OLD_XB_ISR) != 0;
    // (the pages ahead matter only where the frames' pages may be taken: the Wii's demand paging)
    g_pump.ahead = (g_cfg.platform_old & WL_AUDIO_OLD_XB_AHEAD) == 0 && g_xb_pg_frames != 0;
    g_pump.look_old = (g_cfg.platform_old & WL_AUDIO_OLD_XB_LOOK) != 0;
    g_pump.locking = true; // (before the thread: every access takes `am` from now)
    lines_note();
    // above the guest's threads (WL_THREAD_PRIO_MAIN), with the service thread (equals are not
    // time-sliced on the console: a run is never cut by a thread that pages)
    if (wl_platform_thread_create(&g_pump.thread, pump_main, NULL, g_pump.stack, PUMP_STACK, WL_THREAD_PRIO_NET) !=
        WL_OK) {
        free(g_pump.stack);
        g_pump.stack = NULL;
        return; // (`am` stays: the accesses keep taking it)
    }
    (void)wl_xb_service_add_stop_hook(pump_stop, NULL);
}

void wl_xb_audio_test_output_threaded(bool on) {
    g_test_threaded = on;
}

void wl_xb_audio_stats(WlXbAudioStats *out) {
    memset(out, 0, sizeof *out);
    out->underruns = g_underruns;
    out->silent_frames = g_silent_out / WL_XBOX_APU_FRAME;
    out->pump = g_pump.stack != NULL && !g_pump.joined;
    out->pump_runs = g_pump.runs;
    out->pump_frames = g_pump.frames;
    out->pump_declined = g_pump.declined;
    out->pump_misses = g_pump.misses;
    if (g_apu != NULL) {
        am_lock();
        out->pump_isr_waits = g_pump.isr_waits;
        out->pump_isr_went_on = g_pump.isr_went_on;
        WlXboxApuStats s;
        wl_xbox_apu_stats(g_apu, &s);
        out->apu_frames = s.frames;
        out->stream_starved = s.stream_starved;
        out->stream_gaps = s.stream_gaps;
        out->stream_tails = s.stream_tails;
        out->stream_gaps_short = s.stream_gaps_short;
        out->stream_gap_short_frames = s.stream_gap_short_frames;
        out->apu_silent = s.frames_silent;
        out->apu_trapped = s.frames_trapped;
        out->xgscnt = wl_xbox_apu_read(g_apu, WL_APU_XGSCNT, 4);
        am_unlock();
    }
}

void wl_xb_audio_log_status(void) {
    if (g_apu == NULL) {
        return;
    }
    WlXboxApuStats s;
    WlXboxAc97Stats a;
    am_lock();
    wl_xbox_apu_stats(g_apu, &s);
    wl_xbox_apu_stats_window(g_apu);
    wl_xbox_ac97_stats(g_ac97, &a);
    am_unlock();
    const uint64_t frames = g_cost.run_frames ? g_cost.run_frames : 1u;
    const uint64_t live = s.frames > s.frames_silent ? s.frames - s.frames_silent : 1u;
    // 32-bit numbers only (the counts last 800 hours): the Wii's printf need not know long long
    WL_LOG_I(TAG,
             "status: %u frames (%u silent, %u trapped), voices %u.%01u a frame (max %u), %u ns a frame, tick "
             "max %u us; %u notifies, %u traps, %u GP commands, %u starved, %u clipped, %u bad "
             "addresses; output %u underruns; AC'97 %u+%u buffers",
             (unsigned)s.frames, (unsigned)s.frames_silent, (unsigned)s.frames_trapped,
             (unsigned)(s.voice_frames / live),
             (unsigned)(s.voice_frames * 10u / live % 10u), (unsigned)s.voices_max,
             (unsigned)(g_cost.run_us * 1000u / frames), (unsigned)g_cost.tick_us_max,
             (unsigned)s.notifies, (unsigned)s.traps, (unsigned)s.gp_commands,
             (unsigned)s.stream_starved, (unsigned)s.clipped, (unsigned)s.bad_memory,
             (unsigned)g_underruns, (unsigned)a.buffers_done[0], (unsigned)a.buffers_done[1]);
    // the frames made at once (windows of up to 8): the share of the frames, frames a window and a
    // tick's run, and the voice frames in them at a lower rate (apuapprox's, apu4's)
    const uint64_t win = s.window_frames ? s.window_frames : 1u;
    const uint32_t runs = g_cost.runs ? g_cost.runs : 1u, windows = s.windows ? s.windows : 1u;
    WL_LOG_I(TAG,
             "windows: %u%% of the frames, %u.%01u frames a window, %u.%01u a tick's run; voice frames %u at "
             "half the rate, %u of them at a quarter",
             (unsigned)(s.window_frames * 100u / (s.frames ? s.frames : 1u)), (unsigned)(win / windows),
             (unsigned)(win * 10u / windows % 10u), (unsigned)(g_cost.run_frames / runs),
             (unsigned)(g_cost.run_frames * 10u / runs % 10u), (unsigned)s.half_voice_frames,
             (unsigned)s.quarter_voice_frames);
    // the streams (frames: 1.5 a millisecond): how long a list played, how long the guest took to
    // give the next one, and the starved frames as gaps in a sound (audible) or tails after its end
    // (a voice the guest stops; silent anyway)
    const uint32_t spans = s.stream_list_spans ? s.stream_list_spans : 1u;
    const uint32_t refills = s.stream_refills ? s.stream_refills : 1u;
    WL_LOG_I(TAG,
             "streams: %u lists played (%u ms a list), %u refills (%u ms after, longest %u ms, 10 s); "
             "starved: %u gaps (%u ms, longest %u ms, 10 s; %u under 1 s: %u ms), %u tails (%u ms), %u frames "
             "before any data",
             (unsigned)s.stream_lists, (unsigned)(s.stream_list_frames * 2u / 3u / spans),
             (unsigned)s.stream_refills, (unsigned)(s.stream_refill_frames * 2u / 3u / refills),
             (unsigned)(s.stream_refill_max * 2u / 3u), (unsigned)s.stream_gaps,
             (unsigned)(s.stream_gap_frames * 2u / 3u), (unsigned)(s.stream_gap_max * 2u / 3u),
             (unsigned)s.stream_gaps_short, (unsigned)(s.stream_gap_short_frames * 2u / 3u),
             (unsigned)s.stream_tails, (unsigned)(s.stream_tail_frames * 2u / 3u),
             (unsigned)s.stream_unprimed);
    if (g_output) {
        // the platform's output: its blocks, and AESND's AI DMA interrupts (a gap past 4 ms played a
        // 2 ms buffer twice: something held interrupts off that long; wl/platform/README.md)
        WlPlatformAudioStats p;
        wl_platform_audio_stats(&p);
        WL_LOG_I(TAG,
                 "output: %u blocks played, %u silent (late), fill max %u us%s; AI DMA %u interrupts, "
                 "%u late (3 ms+), longest gap %u us",
                 (unsigned)p.blocks_played, (unsigned)p.underruns, (unsigned)p.fill_us_max,
                 p.mono != 0 ? ", mono" : "", (unsigned)p.ai_dma_irqs, (unsigned)p.ai_dma_late,
                 (unsigned)p.ai_dma_gap_us_max);
        // the queue ahead of it: how deep, the silence played when it ran dry, and the ticks that
        // came after it had run out (the longest gap of the last 10 s)
        WL_LOG_I(TAG,
                 "queue: %u ms now (deepest %u ms, %u times deeper%s), %u ms of silence played dry; "
                 "ticks: %u later than the queue lasted, longest gap %u ms (10 s)",
                 (unsigned)(g_queue.target * 2u / 3u), (unsigned)(g_queue.deepest * 2u / 3u),
                 (unsigned)g_queue.deeper, g_queue_fixed ? ", fixed: audioqueueold" : "",
                 (unsigned)(g_silent_out / 48u), (unsigned)g_pace.gaps_over,
                 (unsigned)(g_pace.gap_us_max / 1000u));
        g_pace.gap_us_max = 0;
        if (g_pump.stack != NULL) {
            // the pump: the frames it made while the tick waited for the guest lock (each a frame
            // the output would have played dry), and what kept it from more
            WL_LOG_I(TAG,
                     "pump: %u frames made without the guest lock in %u runs (longest stretch %u ms, 10 s); "
                     "%u looks found the voice records or notifiers not there; %u sample reads missed; "
                     "%u looks waited for the guest's handler%s, %u runs went on without it; "
                     "%u looks ahead brought %u sample pages in (%u kept), %u looks at a voice's start brought %u in%s",
                     (unsigned)g_pump.frames, (unsigned)g_pump.runs, (unsigned)g_pump.stretch_ms_max,
                     (unsigned)g_pump.declined, (unsigned)g_pump.misses, (unsigned)g_pump.isr_waits,
                     g_pump.isr_old ? " (audioisrold: never)" : "", (unsigned)g_pump.isr_went_on,
                     (unsigned)g_pump.ahead_looks, (unsigned)g_pump.ahead_brought, (unsigned)g_pump.ahead_kept,
                     (unsigned)g_pump.mark_looks, (unsigned)g_pump.mark_brought,
                     !g_pump.ahead ? " (off: audioaheadold, or no paging)"
                                   : g_pump.look_old ? " (audiolookold: 160 ms, none at a start)" : "");
            g_pump.stretch_ms_max = 0;
        }
    }
    if (s.trap_repeats >= 16u) {
        // an idle voice the guest's handler leaves in its list: what its record says
        am_lock();
        const uint32_t vpv = wl_xbox_apu_read(g_apu, 0x202Cu, 4);
        const uint32_t lists[3] = {wl_xbox_apu_read(g_apu, 0x2054u, 4), wl_xbox_apu_read(g_apu, 0x2060u, 4),
                                   wl_xbox_apu_read(g_apu, 0x206Cu, 4)};
        am_unlock();
        const uint8_t *rec = vpv != 0 ? phys_ptr(NULL, vpv + s.trap_voice * 0x80u, 0x80u) : NULL;
        if (rec != NULL) {
            WL_LOG_W(TAG,
                     "idle voice %u trapped %u times in a row: fmt %08x state %08x link %08x cbo "
                     "%08x ebo %08x; lists %04x %04x %04x",
                     (unsigned)s.trap_voice, (unsigned)s.trap_repeats, (unsigned)wl_rd_le32(rec + 4),
                     (unsigned)wl_rd_le32(rec + 0x54), (unsigned)wl_rd_le32(rec + 0x7C),
                     (unsigned)wl_rd_le32(rec + 0x58), (unsigned)wl_rd_le32(rec + 0x5C),
                     (unsigned)lists[0], (unsigned)lists[1], (unsigned)lists[2]);
        }
    }
}

// ---- Setup -------------------------------------------------------------------------------------

void wl_xb_audio_config_default(WlXbAudioConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->tick_us = 4000;
    cfg->latency_frames = 48;
    cfg->output = true;
#if !defined(__wii__)
    cfg->wav_path = getenv("WL_XB_AUDIO_WAV");
    cfg->trace_path = getenv("WL_XB_AUDIO_TRACE");
    cfg->hash_path = getenv("WL_XB_AUDIO_HASH");
    const char *off = getenv("WL_XB_AUDIO");
    cfg->off = off != NULL && strcmp(off, "0") == 0;
    const char *plain = getenv("WL_XB_APU_PLAIN");
    cfg->apu_plain = plain != NULL && strcmp(plain, "1") == 0;
    const char *apu_old = getenv("WL_XB_APU_OLD");
    cfg->apu_old = apu_old != NULL && strcmp(apu_old, "1") == 0;
    const char *apu2_old = getenv("WL_XB_APU2_OLD");
    cfg->apu2_old = apu2_old != NULL && strcmp(apu2_old, "1") == 0;
    const char *apu3_old = getenv("WL_XB_APU3_OLD");
    cfg->apu3_old = apu3_old != NULL && strcmp(apu3_old, "1") == 0;
    const char *apu_exact = getenv("WL_XB_APU_EXACT");
    cfg->apu_exact = apu_exact != NULL && strcmp(apu_exact, "1") == 0;
    const char *apu_approx2_old = getenv("WL_XB_APU_APPROX2_OLD");
    cfg->apu_approx2_old = apu_approx2_old != NULL && strcmp(apu_approx2_old, "1") == 0;
    const char *apu_approx3_old = getenv("WL_XB_APU_APPROX3_OLD");
    cfg->apu_approx3_old = apu_approx3_old != NULL && strcmp(apu_approx3_old, "1") == 0;
    const char *apu4_old = getenv("WL_XB_APU4OLD");
    cfg->apu4_old = apu4_old != NULL && strcmp(apu4_old, "1") == 0;
#endif
}

static const struct {
    const char *file;
    const char *env;
    uint32_t bit;
} k_platform_old[] = {
    {"audiostopold", "WL_XB_AUDIOSTOPOLD", WL_AUDIO_OLD_STOP},
    {"audiomonoold", "WL_XB_AUDIOMONOOLD", WL_AUDIO_OLD_MONO},
    {"aidmawatchold", "WL_XB_AIDMAWATCHOLD", WL_AUDIO_OLD_DMA_WATCH},
    {"audioqueueold", "WL_XB_AUDIOQUEUEOLD", WL_AUDIO_OLD_XB_QUEUE},
    {"audiopumpold", "WL_XB_AUDIOPUMPOLD", WL_AUDIO_OLD_XB_PUMP},
    {"audioisrold", "WL_XB_AUDIOISROLD", WL_AUDIO_OLD_XB_ISR},
    {"audioaheadold", "WL_XB_AUDIOAHEADOLD", WL_AUDIO_OLD_XB_AHEAD},
    {"audiotrapold", "WL_XB_AUDIOTRAPOLD", WL_AUDIO_OLD_XB_TRAP},
    {"audiolookold", "WL_XB_AUDIOLOOKOLD", WL_AUDIO_OLD_XB_LOOK},
};

uint32_t wl_xb_audio_old_switches(const char *title_dir) {
    uint32_t bits = 0;
    for (size_t i = 0; i < sizeof k_platform_old / sizeof k_platform_old[0]; i++) {
        char path[512];
        snprintf(path, sizeof path, "%s/%s", title_dir != NULL ? title_dir : ".", k_platform_old[i].file);
        bool on = wl_platform_fs_exists(path);
#if !defined(__wii__)
        const char *env = getenv(k_platform_old[i].env);
        on = on || (env != NULL && strcmp(env, "1") == 0);
#endif
        if (on) {
            bits |= k_platform_old[i].bit;
            WL_LOG_I(TAG, "output: %s (the earlier behaviour)", k_platform_old[i].file);
        }
    }
    return bits;
}

WlResult wl_xb_audio_attach(const WlXbAudioConfig *cfg) {
    if (cfg != NULL) {
        g_cfg = *cfg;
    } else {
        wl_xb_audio_config_default(&g_cfg);
    }
    if (g_cfg.off) {
        WL_LOG_I(TAG, "audio off: the idle APU and a codec that never gets ready");
        return WL_OK;
    }
    if (g_cfg.latency_frames == 0 || g_cfg.latency_frames > RING_FRAMES - 8u) {
        g_cfg.latency_frames = 48;
    }
    WlXboxApuConfig ac;
    wl_xbox_apu_config_default(&ac);
    ac.phys_ptr = phys_ptr;
    ac.plain = g_cfg.apu_plain;
    ac.old = g_cfg.apu_old;
    ac.old2 = g_cfg.apu2_old;
    ac.old3 = g_cfg.apu3_old;
    ac.exact = g_cfg.apu_exact;
    ac.approx2_old = g_cfg.apu_approx2_old;
    ac.approx3_old = g_cfg.apu_approx3_old;
    ac.apu4_old = g_cfg.apu4_old;
    ac.bins_read = 0; // the output's bins alone (the effect sends are not heard); the hash reads all
    // the frames go on while the guest's answer to an idle-voice trap is held off (the guest lock);
    // not in the deterministic mode (its handler is never held off: the frames stay as they were)
    ac.run_trapped = (g_cfg.platform_old & WL_AUDIO_OLD_XB_TRAP) == 0 && !wl_xb_deterministic();
    if (ac.plain) {
        WL_LOG_I(TAG, "APU: the plain code paths (apuplain)");
    }
    if (ac.old) {
        WL_LOG_I(TAG, "APU: the code paths before the fast paths (apuold)");
    }
#if !defined(__wii__)
    if (g_cfg.hash_path != NULL && g_cfg.hash_path[0] != '\0') {
        g_hash = fopen(g_cfg.hash_path, "w");
        if (g_hash != NULL) {
            g_sum.bins = g_sum.out = 2166136261u;
            ac.on_frame = hash_frame;
            ac.bins_read = 0xFFFFFFFFu;
        } else {
            WL_LOG_W(TAG, "cannot write %s", g_cfg.hash_path);
        }
    }
#endif
    g_apu = wl_xbox_apu_create(&ac);
    WlXboxAc97Config cc = {phys_ptr, NULL, true};
    g_ac97 = wl_xbox_ac97_create(&cc);
    if (g_apu == NULL || g_ac97 == NULL) {
        return WL_ERR_NOMEM;
    }
    WlResult r = wl_ring_init(&g_ring, g_ring_store, FRAME_SAMPLES * sizeof(int16_t), RING_FRAMES);
    // later registrations win: these replace the idle devices of wl_xb_devices_register_mcpx
    WlXbDevice apu = {"apu", WL_XB_APU_BASE, WL_XB_APU_SIZE, apu_read, apu_write, NULL};
    WlXbDevice aci = {"ac97", WL_XB_AC97_BASE, WL_XB_AC97_SIZE, ac97_read, ac97_write, NULL};
    if (r == WL_OK) {
        r = wl_xb_mmio_register(&apu);
    }
    if (r == WL_OK) {
        r = wl_xb_mmio_register(&aci);
    }
    if (r == WL_OK) {
        // the front end's first page read as memory (mmio.h's mirrors): DirectSound reads the free
        // count before its methods, a constant here (the FIFO is always empty); the methods still
        // fault (each runs at once)
        WlResult m = wl_xb_mmio_mirror(WL_XB_APU_BASE + WL_APU_PIO_BASE, NULL, 0u);
        if (m != WL_OK) {
            WL_LOG_W(TAG, "the APU's front end not mirrored: %s", wl_result_name(m));
        }
    }
    if (r == WL_OK) {
        r = wl_xb_service_add_tick(tick, NULL, g_cfg.tick_us);
    }
    if (r != WL_OK) {
        return r;
    }
    wl_xb_irq_set_level(WL_XB_IRQ_APU, apu_irq, NULL);
    wl_xb_irq_set_level(WL_XB_IRQ_AC97, ac97_irq, NULL);
    g_start_us = wl_xb_time_us();
    g_cost.next_status_us = g_start_us + 10000000u;
    g_queue_fixed = (g_cfg.platform_old & WL_AUDIO_OLD_XB_QUEUE) != 0;
    wl_xbox_apu_queue_init(&g_queue, g_cfg.latency_frames,
                           g_queue_fixed ? g_cfg.latency_frames : QUEUE_MAX_FRAMES);
    wl_platform_audio_old(g_cfg.platform_old & ~WL_AUDIO_OLD_XB);
    if (g_cfg.output && wl_platform_audio_start(WL_XBOX_APU_RATE, 256, fill, NULL) == WL_OK &&
        (wl_platform_audio_threaded() || g_test_threaded)) {
        g_output = true;
    }
    if (g_output && !wl_xb_deterministic()) {
        pump_start();
    }
#if !defined(__wii__)
    if (g_cfg.wav_path != NULL && g_cfg.wav_path[0] != '\0') {
        g_wav = fopen(g_cfg.wav_path, "wb");
        if (g_wav != NULL) {
            wav_header();
        } else {
            WL_LOG_W(TAG, "cannot write %s", g_cfg.wav_path);
        }
    }
    if (g_cfg.trace_path != NULL && g_cfg.trace_path[0] != '\0') {
        g_trace = fopen(g_cfg.trace_path, "w");
        if (g_trace != NULL) {
            setvbuf(g_trace, NULL, _IOLBF, 1u << 16); // whole lines even if the run is killed
        }
    }
    const char *wav = g_wav != NULL ? g_cfg.wav_path : NULL;
#else
    const char *wav = NULL;
#endif
    WL_LOG_I(TAG, "APU and AC'97 models attached: output %s, %u ms ahead%s%s",
             g_output ? "48 kHz" : "by the clock",
             (unsigned)(g_cfg.latency_frames * WL_XBOX_APU_FRAME * 1000u / WL_XBOX_APU_RATE),
             wav != NULL ? ", WAV " : "", wav != NULL ? wav : "");
    return WL_OK;
}
