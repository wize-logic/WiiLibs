// SPDX-License-Identifier: MIT
// The MCPX APU and AC'97 models (xbox/apu) driven as DirectSound drives them: voices set up
// through the front end's methods in a synthetic guest memory, played, and their mixbins, stereo
// output, positions, notifiers and interrupts checked against values worked out here; voices whose
// words hold (their additions kept from frame to frame) against the plain paths, bit for bit;
// guarded runs (the audio pump's, without the guest lock) against plain runs, bit for bit, and with
// memory refused.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "wl/audio/adpcm.h"
#include "wl/base/endian.h"
#include "xbox/apu/ac97.h"
#include "xbox/apu/apu.h"
#include "xbox/apu/apu_internal.h"

// ---- A guest memory and the setup DirectSound makes -------------------------------------------

#define MEM_BYTES (2u << 20)
#define VPV 0x010000u  // voice records
#define SGE 0x020000u  // buffer page table
#define SSL 0x021000u  // segment table
#define NOTE 0x022000u // notifiers
#define GPS 0x027000u  // the GP's scratch page table
#define DATA 0x040000u // sample pages (the page table maps them in reverse order)
#define DATA_PAGES 64u
#define STREAM 0x100000u // stream segments (guest-physical, contiguous)

static uint8_t *g_mem;
static uint32_t g_refuse_lo, g_refuse_hi; // guest-physical bytes phys_ptr refuses (a page not there)

// (a test's paging: whether the bytes have their frames now; NULL: always)
static bool (*g_there)(uint32_t phys, uint32_t bytes);

static uint8_t *phys_ptr(void *user, uint32_t phys, uint32_t bytes) {
    (void)user;
    if (phys < g_refuse_hi && phys + bytes > g_refuse_lo) {
        return NULL;
    }
    if (g_there != NULL && !g_there(phys, bytes)) {
        return NULL;
    }
    return phys < MEM_BYTES && bytes <= MEM_BYTES - phys ? g_mem + phys : NULL;
}

static void w32(WlXboxApu *apu, uint32_t off, uint32_t v) {
    wl_xbox_apu_write(apu, off, v, 4);
}

static void m(WlXboxApu *apu, uint32_t method, uint32_t arg) {
    w32(apu, 0x20000u + method, arg);
}

// Linear offset `lin` of the buffer page space: page i of it is DATA page (DATA_PAGES - 1 - i).
static uint8_t *lin_ptr(uint32_t lin) {
    const uint32_t page = DATA + (DATA_PAGES - 1u - (lin >> 12)) * 0x1000u;
    return g_mem + page + (lin & 0xFFFu);
}

// (given: NULL for the defaults, else a config whose phys_ptr is set here)
static WlXboxApu *setup_with(const WlXboxApuConfig *given) {
    if (g_mem == NULL) {
        g_mem = malloc(MEM_BYTES);
    }
    memset(g_mem, 0, MEM_BYTES);
    WlXboxApuConfig cfg;
    if (given != NULL) {
        cfg = *given;
    } else {
        wl_xbox_apu_config_default(&cfg);
    }
    cfg.phys_ptr = phys_ptr;
    WlXboxApu *apu = wl_xbox_apu_create(&cfg);
    w32(apu, 0x202C, VPV);
    w32(apu, 0x2030, SGE);
    w32(apu, 0x2034, SSL);
    w32(apu, 0x115C, NOTE);
    w32(apu, 0x1004, 0xFFu);  // every interrupt
    w32(apu, 0x1504, 0x8000); // idle voices trap
    for (uint32_t i = 0; i < DATA_PAGES; i++) {
        m(apu, 0x804, i);
        m(apu, 0x808, DATA + (DATA_PAGES - 1u - i) * 0x1000u);
    }
    w32(apu, 0x1100, 0x0);  // the front end runs
    w32(apu, 0x2000, 0x0F); // the counter (and the processor) runs
    return apu;
}

static WlXboxApu *setup(void) {
    return setup_with(NULL);
}

// A buffer voice as DirectSound sets one up. fmt: the format word's high bits (stereo, sizes);
// vbin/vola: targets and volumes.
static void voice(WlXboxApu *apu, uint32_t v, uint32_t fmt, uint32_t base, uint32_t lbo,
                  uint32_t ebo, int16_t pitch, uint32_t vola, uint32_t volb) {
    m(apu, 0x2F8, v);
    m(apu, 0x300, 0x14830820u);        // targets 0..5 -> bins 0..5
    m(apu, 0x304, fmt | 6u | 7u << 5); // targets 6, 7 -> bins 6, 7
    m(apu, 0x360, vola);
    m(apu, 0x364, volb);
    m(apu, 0x368, 0xFFFFFFFFu);
    m(apu, 0x37C, (uint32_t)(uint16_t)pitch << 16);
    m(apu, 0x3A0, base);
    m(apu, 0x3A4, lbo);
    m(apu, 0x3DC, ebo);
}

static void play(WlXboxApu *apu, uint32_t v, uint32_t env) {
    m(apu, 0x120, 0x1FFFFu); // at the head of the 2D list
    m(apu, 0x124, v | env);
}

#define VOL(a, b)                                                                                  \
    ((uint32_t)(a) << 4 | (uint32_t)(b) << 20 | 0x000F000Fu) // targets 0, 1 (6 and 7 silent)
#define FMT_S16 (1u << 28 | 1u << 30)
#define FMT_U8 0u
#define FMT_S32 (3u << 28 | 3u << 30)
#define FMT_S24 (2u << 28 | 3u << 30)
#define FMT_ADPCM (2u << 30)
#define FMT_STEREO (1u << 27)
#define FMT_LOOP (1u << 25)
#define FMT_STREAM (1u << 24)
#define FMT_PERSIST (1u << 23)

static int16_t ramp(uint32_t i) {
    return (int16_t)((int32_t)(i * 37u % 2000u) - 1000);
}

static uint8_t notifier(uint32_t v, uint32_t which) {
    return g_mem[NOTE + (2u + v * 4u + which) * 16u + 15u];
}

static uint32_t rec32(uint32_t v, uint32_t off) {
    return wl_rd_le32(g_mem + VPV + v * 0x80u + off);
}

// ---- Buffers -----------------------------------------------------------------------------------

TEST pcm16_at_unity_pitch_reaches_its_bins_exactly(void) {
    WlXboxApu *apu = setup();
    for (uint32_t i = 0; i < 6000; i++) { // three pages: the page table is followed
        wl_wr_le16(lin_ptr(i * 2u), (uint16_t)ramp(i));
    }
    voice(apu, 100, FMT_S16, 0, 0, 5999, 0, VOL(0, 0xFFF), 0xFFFFFFFFu);
    play(apu, 100, 0);
    int16_t out[64 * 2 * 32];
    ASSERT_EQ(64u, wl_xbox_apu_run(apu, 64, out));
    // the volume ramps up over the first frame; then sample i is output i
    for (uint32_t i = 32; i < 64u * 32u; i++) {
        ASSERT_EQ_FMT((int)ramp(i), (int)out[2u * i], "%d");
        ASSERT_EQ(0, out[2u * i + 1u]);
    }
    const int32_t *bins = wl_xbox_apu_mixbins(apu);
    ASSERT_EQ((int32_t)ramp(63u * 32u + 5u), bins[0 * 32 + 5]);
    ASSERT_EQ(0, bins[1 * 32 + 5]);
    ASSERT_EQ(63u * 32u + 32u, rec32(100, 0x58) & 0xFFFFFFu); // CBO: where s0 is
    wl_xbox_apu_destroy(apu);
    PASS();
}

TEST volume_is_sixtyfourths_of_a_decibel(void) {
    WlXboxApu *apu = setup();
    for (uint32_t i = 0; i < 4096; i++) {
        wl_wr_le16(lin_ptr(i * 2u), 16000);
    }
    voice(apu, 70, FMT_S16, 0, 0, 4095, 0, VOL(0x180, 0x300), 0xFFFFFFFFu); // -6 dB, -12 dB
    play(apu, 70, 0);
    int16_t out[4 * 64];
    wl_xbox_apu_run(apu, 4, out);
    // 16000 x 10^(-6/20) = 8019, x 10^(-12/20) = 4019 (fixed-point: within 1%)
    ASSERT_IN_RANGE(8019, out[2 * 100], 80);
    ASSERT_IN_RANGE(4019 + 8019 * 0, out[2 * 100 + 1], 40);
    wl_xbox_apu_destroy(apu);
    PASS();
}

TEST formats_8_24_32_bit_and_stereo(void) {
    WlXboxApu *apu = setup();
    // voice 1: unsigned 8-bit mono; voice 2: 24-bit in 32-bit words, stereo; voice 3: 32-bit
    for (uint32_t i = 0; i < 64; i++) {
        lin_ptr(i)[0] = (uint8_t)(128 + i); // 8-bit at offset 0
        wl_wr_le32(lin_ptr(0x1000u + i * 8u),
                   (uint32_t)(i * 256) << 8 & 0xFFFFFFu); // L: i*256 in 24 bits
        wl_wr_le32(lin_ptr(0x1000u + i * 8u + 4u), (uint32_t)(-(int32_t)i * 256 * 256) & 0xFFFFFFu);
        wl_wr_le32(lin_ptr(0x2000u + i * 4u), (uint32_t)((int32_t)i * 100) << 16);
    }
    voice(apu, 1, FMT_U8, 0, 0, 63, 0, VOL(0, 0xFFF), 0xFFFFFFFFu);
    play(apu, 1, 0);
    voice(apu, 2, FMT_S24 | FMT_STEREO, 0x1000, 0, 63, 0, VOL(0xFFF, 0), 0xFFFFFFFFu); // R only
    play(apu, 2, 0);
    voice(apu, 3, FMT_S32, 0x2000, 0, 63, 0, 0xFFFFFFFFu, VOL(0, 0xFFF)); // bin 2 (centre)
    play(apu, 3, 0);
    int16_t out[2 * 64];
    wl_xbox_apu_run(apu, 2, out);
    const int32_t *bins = wl_xbox_apu_mixbins(apu);
    for (uint32_t i = 0; i < 32; i++) {
        const uint32_t s = 32 + i;                        // the second frame: no ramp
        ASSERT_EQ((int32_t)(s * 256), bins[0 * 32 + i]);  // U8: (b - 128) << 8
        ASSERT_EQ(-(int32_t)(s * 256), bins[1 * 32 + i]); // the right channel of voice 2
        ASSERT_EQ((int32_t)(s * 100), bins[2 * 32 + i]);  // S32: the high half
    }
    wl_xbox_apu_destroy(apu);
    PASS();
}

TEST pitch_halves_and_doubles_the_rate(void) {
    WlXboxApu *apu = setup();
    for (uint32_t i = 0; i < 4096; i++) {
        wl_wr_le16(lin_ptr(i * 2u), (uint16_t)(int16_t)(i * 8));
    }
    voice(apu, 10, FMT_S16, 0, 0, 4095, -4096, VOL(0, 0xFFF), 0xFFFFFFFFu); // 24 kHz into bin 0
    play(apu, 10, 0);
    voice(apu, 11, FMT_S16, 0, 0, 4095, 4096, VOL(0xFFF, 0), 0xFFFFFFFFu); // 96 kHz into bin 1
    play(apu, 11, 0);
    int16_t out[4 * 64];
    wl_xbox_apu_run(apu, 4, out);
    for (uint32_t i = 32; i < 128; i++) {
        ASSERT_EQ((int)(i * 4), out[2 * i]);      // half: source i/2, interpolated
        ASSERT_EQ((int)(i * 16), out[2 * i + 1]); // double: every other sample
    }
    // 44.1 kHz: pitch 4096 log2(44100/48000) = -501.4, so -501: 0.9188 source samples a sample
    wl_xbox_apu_destroy(apu);
    PASS();
}

TEST a_loop_wraps_to_its_start_and_a_one_shot_ends(void) {
    WlXboxApu *apu = setup();
    for (uint32_t i = 0; i < 40; i++) {
        wl_wr_le16(lin_ptr(i * 2u), (uint16_t)(int16_t)(i + 1));
    }
    voice(apu, 20, FMT_S16 | FMT_LOOP, 0, 8, 39, 0, VOL(0, 0xFFF), 0xFFFFFFFFu);
    play(apu, 20, 0);
    voice(apu, 21, FMT_S16, 0, 0, 39, 0, VOL(0xFFF, 0), 0xFFFFFFFFu);
    play(apu, 21, 0);
    w32(apu, 0x1504, 0); // no idle-voice traps here
    int16_t out[4 * 64];
    ASSERT_EQ(4u, wl_xbox_apu_run(apu, 4, out));
    // left: 1..40, then 9..40 again
    for (uint32_t i = 32; i < 128; i++) {
        const uint32_t s = i < 40 ? i : 8 + (i - 40) % 32;
        ASSERT_EQ((int)(s + 1), out[2 * i]);
    }
    // right: 1..40 then silence; the voice ended, its notifier says so, an interrupt is up
    ASSERT_EQ(33, out[2 * 32 + 1]);
    ASSERT_EQ(40, out[2 * 39 + 1]);
    ASSERT_EQ(0, out[2 * 40 + 1]);
    ASSERT_EQ(0u, rec32(21, 0x54) & 0x00200000u);
    ASSERT_EQ(39u, rec32(21, 0x58) & 0xFFFFFFu);
    ASSERT_EQ(1, notifier(21, 0));
    ASSERT(wl_xbox_apu_irq(apu));
    ASSERT_EQ(0x61u, wl_xbox_apu_read(apu, 0x1000, 4) & 0x61u); // global, notify, voice
    WlXboxApuStats st;
    wl_xbox_apu_stats(apu, &st);
    ASSERT_EQ(1u, st.voices_ended);
    wl_xbox_apu_destroy(apu);
    PASS();
}

TEST an_idle_voice_traps_the_front_end_until_the_guest_answers(void) {
    WlXboxApu *apu = setup();
    for (uint32_t i = 0; i < 16; i++) {
        wl_wr_le16(lin_ptr(i * 2u), 1000);
    }
    voice(apu, 30, FMT_S16, 0, 0, 15, 0, VOL(0, 0xFFF), 0xFFFFFFFFu);
    play(apu, 30, 0);
    int16_t out[8 * 64];
    // it ends in frame 0 (16 samples); frame 1 finds it idle in its list: a requested trap
    // naming it, and the run stops there for the guest's handler
    ASSERT_EQ(2u, wl_xbox_apu_run(apu, 8, out));
    ASSERT_EQ(0xFE0u, wl_xbox_apu_read(apu, 0x1100, 4) & 0xFE0u);
    ASSERT_EQ(0x8000u, wl_xbox_apu_read(apu, 0x1300, 4));
    ASSERT_EQ(30u, wl_xbox_apu_read(apu, 0x1304, 4));
    ASSERT_EQ(0x10u, wl_xbox_apu_read(apu, 0x1000, 4) & 0x10u);
    ASSERT_FALSE(wl_xbox_apu_running(apu));
    // trapped: frames are silence and no new trap comes
    ASSERT_EQ(8u, wl_xbox_apu_run(apu, 8, out));
    WlXboxApuStats st;
    wl_xbox_apu_stats(apu, &st);
    ASSERT_EQ(30u, st.trap_voice);
    ASSERT_EQ(1u, st.trap_repeats);
    // a handler that lets the front end run with the voice still in its list: the next frame
    // traps on it again (counted: the runtime logs a voice the guest keeps leaving there)
    w32(apu, 0x1100, 0x00);
    w32(apu, 0x1000, 0xFFFFFFFFu);
    ASSERT_EQ(1u, wl_xbox_apu_run(apu, 8, out));
    wl_xbox_apu_stats(apu, &st);
    ASSERT_EQ(30u, st.trap_voice);
    ASSERT_EQ(2u, st.trap_repeats);
    ASSERT_EQ(2u, st.traps);
    // DirectSound takes it out of the list (here: empties the 2D list) and lets the front end run
    w32(apu, 0x2054, 0xFFFF);
    w32(apu, 0x1100, 0x80);
    w32(apu, 0x1100, 0x00);
    w32(apu, 0x1000, 0xFFFFFFFFu);
    ASSERT(wl_xbox_apu_running(apu));
    ASSERT_EQ(8u, wl_xbox_apu_run(apu, 8, out));
    wl_xbox_apu_stats(apu, &st);
    ASSERT_EQ(2u, st.traps);
    wl_xbox_apu_destroy(apu);
    PASS();
}

// ---- Xbox ADPCM --------------------------------------------------------------------------------

static const int k_steps[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,   21,    23,
    25,    28,    31,    34,    37,    41,    45,    50,    55,    60,    66,   73,    80,
    88,    97,    107,   118,   130,   143,   157,   173,   190,   209,   230,  253,   279,
    307,   337,   371,   408,   449,   494,   544,   598,   658,   724,   796,  876,   963,
    1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,  2272,  2499,  2749, 3024,  3327,
    3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,  9493, 10442, 11487,
    12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};

// The textbook IMA encoder, one channel of one block: header = pcm[0], nibbles for pcm[1..64].
static void encode_block(const int16_t *pcm, uint32_t stride, uint8_t *blk, uint32_t channels,
                         uint32_t ch, int *index) {
    int pred = pcm[0];
    blk[4 * ch] = (uint8_t)pcm[0];
    blk[4 * ch + 1] = (uint8_t)((uint16_t)pcm[0] >> 8);
    blk[4 * ch + 2] = (uint8_t)*index;
    blk[4 * ch + 3] = 0;
    for (int k = 0; k < 64; k++) {
        const int step = k_steps[*index];
        int diff = pcm[(uint32_t)(k + 1) * stride] - pred, code = 0;
        if (diff < 0) {
            code = 8;
            diff = -diff;
        }
        int vp = step >> 3;
        if (diff >= step) {
            code |= 4;
            diff -= step;
            vp += step;
        }
        if (diff >= step >> 1) {
            code |= 2;
            diff -= step >> 1;
            vp += step >> 1;
        }
        if (diff >= step >> 2) {
            code |= 1;
            vp += step >> 2;
        }
        pred += (code & 8) ? -vp : vp;
        pred = pred > 32767 ? 32767 : pred < -32768 ? -32768 : pred;
        static const int adj[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
        *index += adj[code & 7];
        *index = *index < 0 ? 0 : *index > 88 ? 88 : *index;
        uint8_t *b =
            blk + 4u * channels * (1u + (uint32_t)k / 8u) + 4u * ch + ((uint32_t)k % 8u) / 2u;
        *b = (k & 1) ? (uint8_t)(*b | code << 4) : (uint8_t)code;
    }
}

TEST adpcm_voices_play_64_samples_a_block(void) {
    WlXboxApu *apu = setup();
    enum { BLOCKS = 40 };
    static int16_t pcm[(BLOCKS * 64 + 1) * 2];
    for (uint32_t i = 0; i < BLOCKS * 64 + 1; i++) {
        const int32_t tri = (int32_t)(i % 200u);
        pcm[2 * i] =
            (int16_t)(tri < 100 ? 240 * tri - 12000 : 12000 - 240 * (tri - 100)); // a triangle
        pcm[2 * i + 1] = (int16_t)(-pcm[2 * i] / 2);
    }
    int index[2] = {0, 0};
    for (uint32_t b = 0; b < BLOCKS; b++) {
        uint8_t blk[72];
        memset(blk, 0, sizeof blk);
        encode_block(pcm + b * 128u, 2, blk, 2, 0, &index[0]);
        encode_block(pcm + b * 128u + 1u, 2, blk, 2, 1, &index[1]);
        for (uint32_t i = 0; i < 72; i++) {
            *lin_ptr(b * 72u + i) = blk[i]; // blocks cross pages
        }
    }
    voice(apu, 40, FMT_ADPCM | FMT_STEREO | 1u << 16, 0, 0, BLOCKS * 64 - 1, 0, VOL(0, 0),
          0xFFFFFFFFu);
    play(apu, 40, 0);
    static int16_t out[BLOCKS * 2 * 64];
    ASSERT_EQ((uint32_t)(BLOCKS * 2), wl_xbox_apu_run(apu, BLOCKS * 2, out));
    // the reference: each block decoded by wl/audio, its first 64 samples
    for (uint32_t b = 1; b < BLOCKS; b++) {
        uint8_t blk[72];
        for (uint32_t i = 0; i < 72; i++) {
            blk[i] = *lin_ptr(b * 72u + i);
        }
        int16_t dec[130];
        wl_xbox_adpcm_decode_block(blk, 2, dec);
        for (uint32_t j = 0; j < 64; j++) {
            const uint32_t s = b * 64 + j;
            ASSERT_EQ_FMT((int)dec[2 * j], (int)out[2 * s], "%d");
            ASSERT_EQ_FMT((int)dec[2 * j + 1], (int)out[2 * s + 1], "%d");
            ASSERT_IN_RANGE(pcm[2 * s], dec[2 * j], 1500); // and it is the signal
        }
    }
    wl_xbox_apu_destroy(apu);
    PASS();
}

// ---- Streams -----------------------------------------------------------------------------------

static void segment(uint32_t index, uint32_t addr, uint32_t samples, uint32_t container) {
    wl_wr_le32(g_mem + SSL + index * 8u, addr);
    wl_wr_le32(g_mem + SSL + index * 8u + 4u, samples | container << 16);
}

TEST a_stream_plays_its_lists_in_turn_and_waits_for_more(void) {
    WlXboxApu *apu = setup();
    for (uint32_t i = 0; i < 300; i++) {
        wl_wr_le16(g_mem + STREAM + i * 2u, (uint16_t)(int16_t)(i + 1));
    }
    // list A: two segments of 40 and 24 samples; list B: one of 64 (segment table entries via
    // methods)
    m(apu, 0x190, 0x10); // segment table entry 0x10 + (method - 0x600) / 8
    m(apu, 0x600, STREAM);
    m(apu, 0x604, 40 | 1u << 16);
    m(apu, 0x608, STREAM + 80);
    m(apu, 0x60C, 24 | 1u << 16);
    segment(0x20, STREAM + 128, 64, 1);
    m(apu, 0x2F8, 50);
    m(apu, 0x300, 0x14830820u);
    m(apu, 0x304, FMT_S16 | FMT_STREAM | FMT_PERSIST | 6u | 7u << 5);
    m(apu, 0x360, VOL(0, 0xFFF));
    m(apu, 0x364, 0xFFFFFFFFu);
    m(apu, 0x368, 0xFFFFFFFFu);
    m(apu, 0x37C, 0);
    m(apu, 0x320, 0x10u << 8 | 2u); // A: entries 0x10, 0x11
    play(apu, 50, 0);
    m(apu, 0x2F8, 50);
    m(apu, 0x35C, 0x20u << 8 | 1u); // B: entry 0x20
    int16_t out[8 * 64];
    // a run ends after the frame that played a list out (its notifier is up for the ISR), and the
    // caller runs the rest: list A's notifier is up when the first run ends, list B's is not yet
    uint32_t done = wl_xbox_apu_run(apu, 8, out);
    ASSERT(done >= 2u && done < 8u);
    ASSERT_EQ(1, notifier(50, 0));
    ASSERT_EQ(0, notifier(50, 1));
    uint32_t n = wl_xbox_apu_run(apu, 8u - done, out + done * 64u);
    ASSERT(n >= 1u && done + n < 8u);
    ASSERT_EQ(1, notifier(50, 1)); // the second run ended with list B
    done += n;
    ASSERT_EQ(8u - done, wl_xbox_apu_run(apu, 8u - done, out + done * 64u)); // out of data: whole
    for (uint32_t i = 32; i < 128; i++) {
        ASSERT_EQ((int)(i + 1), out[2 * i]); // A then B back to back: 1..128
    }
    for (uint32_t i = 128; i < 256; i++) {
        ASSERT_EQ(0, out[2 * i]); // out of data: silence, the voice still on
    }
    ASSERT_EQ(1, notifier(50, 0));
    ASSERT_EQ(1, notifier(50, 1));
    ASSERT(rec32(50, 0x54) & 0x00200000u);
    // DirectSound gives list A new segments: play goes on
    segment(0x30, STREAM + 256, 32, 1);
    m(apu, 0x2F8, 50);
    m(apu, 0x320, 0x30u << 8 | 1u);
    done = wl_xbox_apu_run(apu, 2, out); // the voice fetches ahead: its 32-sample list notifies in frame 0
    ASSERT_EQ(1u, done);
    ASSERT_EQ(1u, wl_xbox_apu_run(apu, 1, out + 64));
    ASSERT_EQ(0, out[0]);   // from the silence ...
    ASSERT_EQ(129, out[2]); // ... into the new data (byte 256: sample 128)
    ASSERT_EQ(129 + 31, out[2 * 32]);
    wl_xbox_apu_destroy(apu);
    PASS();
}

// ---- Envelopes ---------------------------------------------------------------------------------

TEST the_amplitude_envelope_attacks_holds_decays_and_releases(void) {
    WlXboxApu *apu = setup();
    for (uint32_t i = 0; i < 64; i++) {
        wl_wr_le16(lin_ptr(i * 2u), 16384);
    }
    voice(apu, 60, FMT_S16 | FMT_LOOP, 0, 0, 63, 0, VOL(0, 0xFFF), 0xFFFFFFFFu);
    m(apu, 0x308, 1u);                         // EA attack 1: 16 frames
    m(apu, 0x30C, 2u | 1u << 12 | 128u << 24); // decay 2, hold 1 (16 frames), sustain 128
    m(apu, 0x36C, 1u);                         // EA release 1: 16 frames
    play(apu, 60, 2u << 28);                   // EA starts in its attack
    int16_t out[64];
    int32_t level[80];
    for (int f = 0; f < 80; f++) {
        wl_xbox_apu_run(apu, 1, out);
        level[f] = out[62]; // the frame's last sample
    }
    // attack: linear, count k of 16 at frame k
    ASSERT_IN_RANGE(16384 * 8 / 16, level[8], 200);
    ASSERT(level[4] < level[8] && level[8] < level[12]);
    // hold at full, then decay to the sustain level (128/255)
    ASSERT_IN_RANGE(16384, level[20], 100);
    ASSERT_IN_RANGE(16384 * 128 / 255, level[79], 100);
    ASSERT_EQ(5u, rec32(60, 0x54) >> 28); // sustain
    // release: down 60 dB over 16 frames, then the voice ends
    m(apu, 0x12C, 60);
    for (int f = 0; f < 20; f++) {
        wl_xbox_apu_run(apu, 1, out);
        level[f] = out[62];
    }
    ASSERT(level[8] < 16384 * 128 / 255 / 4);
    ASSERT_EQ(0, level[19]);
    ASSERT_EQ(0u, rec32(60, 0x54) & 0x00200000u);
    ASSERT_EQ(1, notifier(60, 0));
    wl_xbox_apu_destroy(apu);
    PASS();
}

// ---- Multipass, the GP's command word, the fence ------------------------------------------------

TEST a_multipass_voice_replays_a_bin(void) {
    WlXboxApu *apu = setup();
    for (uint32_t i = 0; i < 64; i++) {
        wl_wr_le16(lin_ptr(i * 2u), 1000);
    }
    // voice 80 plays into bin 20 only (target 0 -> 20)
    voice(apu, 80, FMT_S16 | FMT_LOOP, 0, 0, 63, 0, VOL(0, 0xFFF), 0xFFFFFFFFu);
    m(apu, 0x2F8, 80);
    m(apu, 0x300, 20u | 1u << 5 | 2u << 10 | 3u << 16 | 4u << 21 | 5u << 26);
    play(apu, 80, 0);
    // voice 81: multipass from bin 20 (cleared), to bin 1 at -6 dB, in the multipass list
    voice(apu, 81, (1u << 21) | (20u << 16) | (1u << 26), 0, 0, 0, 0, VOL(0xFFF, 0x180),
          0xFFFFFFFFu);
    m(apu, 0x120, 0x3FFFFu);
    m(apu, 0x124, 81);
    int16_t out[2 * 64];
    wl_xbox_apu_run(apu, 2, out);
    const int32_t *bins = wl_xbox_apu_mixbins(apu);
    ASSERT_EQ(0, bins[20 * 32 + 10]);
    ASSERT_IN_RANGE(501, bins[1 * 32 + 10], 6);
    ASSERT_IN_RANGE(501, out[2 * 42 + 1], 6);
    wl_xbox_apu_destroy(apu);
    PASS();
}

// bins_read 0: a bin no one reads (an effect send) is not made and reads 0; before a multipass voice
// replays a bin every bin is made (mp: with one); the output is the same as with every bin made.
static void unread_bins(bool all, bool mp, int16_t *out, int32_t *bins) {
    WlXboxApuConfig cfg;
    wl_xbox_apu_config_default(&cfg);
    cfg.bins_read = all ? 0xFFFFFFFFu : 0u;
    WlXboxApu *apu = setup_with(&cfg);
    for (uint32_t i = 0; i < 64; i++) {
        wl_wr_le16(lin_ptr(i * 2u), 1000);
    }
    // voice 80: target 0 -> bin 20 (replayed by voice 81), target 1 -> bin 1
    voice(apu, 80, FMT_S16 | FMT_LOOP, 0, 0, 63, 0, VOL(0, 0), 0xFFFFFFFFu);
    m(apu, 0x2F8, 80);
    m(apu, 0x300, 20u | 1u << 5 | 2u << 10 | 3u << 16 | 4u << 21 | 5u << 26);
    play(apu, 80, 0);
    // voice 82: target 0 -> bin 21 (no one reads it), target 1 -> bin 1
    voice(apu, 82, FMT_S16 | FMT_LOOP, 0, 0, 63, 0, VOL(0, 0x180), 0xFFFFFFFFu);
    m(apu, 0x2F8, 82);
    m(apu, 0x300, 21u | 1u << 5 | 2u << 10 | 3u << 16 | 4u << 21 | 5u << 26);
    play(apu, 82, 0);
    if (mp) { // voice 81: multipass from bin 20 (kept), to bin 0
        voice(apu, 81, (1u << 21) | (20u << 16), 0, 0, 0, 0, VOL(0, 0xFFF), 0xFFFFFFFFu);
        m(apu, 0x120, 0x3FFFFu);
        m(apu, 0x124, 81);
    }
    wl_xbox_apu_run(apu, 4, out);
    memcpy(bins, wl_xbox_apu_mixbins(apu), WL_XBOX_APU_BINS * WL_XBOX_APU_FRAME * sizeof *bins);
    wl_xbox_apu_destroy(apu);
}

TEST unread_bins_are_not_made_and_the_output_is_the_same(void) {
    static int16_t out_all[2 * 32 * 4], out_heard[2 * 32 * 4];
    static int32_t bins_all[WL_XBOX_APU_BINS * WL_XBOX_APU_FRAME], bins_heard[WL_XBOX_APU_BINS * WL_XBOX_APU_FRAME];
    for (int mp = 0; mp < 2; mp++) {
        unread_bins(true, mp, out_all, bins_all);
        unread_bins(false, mp, out_heard, bins_heard);
        ASSERT_MEM_EQm("output", out_all, out_heard, sizeof out_all);
        ASSERT_MEM_EQm("bins 0..9", bins_all, bins_heard, 10u * 32u * sizeof bins_all[0]);
        ASSERT_EQ(1000, bins_all[20 * 32 + 10]); // asked for: made
        ASSERT_EQ(1000, bins_all[21 * 32 + 10]);
        ASSERT(bins_heard[1 * 32 + 10] > 1000);  // voices 80 and 82
        if (mp) {
            ASSERT_EQ(1000, bins_heard[0 * 32 + 10]); // voice 81's replay of bin 20, made first
            ASSERT_EQ(1000, bins_heard[20 * 32 + 10]);
        } else {
            ASSERT_EQ(0, bins_heard[20 * 32 + 10]); // read by no one: not made
            ASSERT_EQ(0, bins_heard[21 * 32 + 10]);
        }
    }
    PASS();
}

TEST the_gp_command_word_is_taken_and_the_fence_lands(void) {
    WlXboxApu *apu = setup();
    w32(apu, 0x2040, GPS);
    wl_wr_le32(g_mem + GPS, 0x30000); // scratch page 0
    wl_wr_le32(g_mem + 0x30810, 3);   // a command
    int16_t out[64];
    wl_xbox_apu_run(apu, 1, out);
    ASSERT_EQ(3u, wl_rd_le32(g_mem + 0x30810)); // the GP is in reset
    w32(apu, 0x3FFFC, 1);
    w32(apu, 0x3FFFC, 3);
    ASSERT_EQ(3u, wl_xbox_apu_read(apu, 0x3FFFC, 4));
    wl_xbox_apu_run(apu, 1, out);
    ASSERT_EQ(0u, wl_rd_le32(g_mem + 0x30810));
    // FEMEMADDR / FEMEMDATA: the value is stored at the address
    w32(apu, 0x1324, 0x31000);
    w32(apu, 0x1334, 0xCAFE1234u);
    ASSERT_EQ(0xCAFE1234u, wl_rd_le32(g_mem + 0x31000));
    // the method FIFO is always free; the notify method writes notifier 0
    ASSERT_EQ(0x80u, wl_xbox_apu_read(apu, 0x20010, 4));
    m(apu, 0x104, 2);
    ASSERT_EQ(1, g_mem[NOTE + 15]);
    // the sample counter moves 32 a frame while the processor runs
    w32(apu, 0x200C, 0);
    wl_xbox_apu_run(apu, 3, NULL);
    ASSERT_EQ(96u, wl_xbox_apu_read(apu, 0x200C, 4));
    wl_xbox_apu_destroy(apu);
    PASS();
}

TEST a_3d_voice_reaches_the_hrtf_submixes(void) {
    WlXboxApu *apu = setup();
    for (uint32_t i = 0; i < 64; i++) {
        wl_wr_le16(lin_ptr(i * 2u), 2000);
    }
    m(apu, 0x2C0, 0x09070806u); // the 3D targets 0..3 -> bins 6, 8, 7, 9
    voice(apu, 5, FMT_S16 | FMT_LOOP, 0, 0, 63, 0, VOL(0, 0xFFF), 0xFFFFFFFFu);
    m(apu, 0x120, 0x2FFFFu); // the 3D list
    m(apu, 0x124, 5);
    int16_t out[2 * 64];
    wl_xbox_apu_run(apu, 2, out);
    const int32_t *bins = wl_xbox_apu_mixbins(apu);
    ASSERT_EQ(2000, bins[6 * 32 + 3]);
    ASSERT_EQ(0, bins[0 * 32 + 3]);
    ASSERT_EQ(2000, out[2 * 40]); // the 3D front left is mixed to the left
    wl_xbox_apu_destroy(apu);
    PASS();
}

// ---- AC'97 -------------------------------------------------------------------------------------

TEST the_ac97_bus_master_runs_its_descriptors(void) {
    if (g_mem == NULL) {
        g_mem = malloc(MEM_BYTES);
    }
    memset(g_mem, 0, MEM_BYTES);
    WlXboxAc97Config cfg = {phys_ptr, NULL, true};
    WlXboxAc97 *ac = wl_xbox_ac97_create(&cfg);
    ASSERT_EQ(0x100u, wl_xbox_ac97_read(ac, 0x130, 4) & 0x100u); // codec ready
    ASSERT_EQ(0u, wl_xbox_ac97_read(ac, 0x134, 1));              // semaphore free
    wl_xbox_ac97_write(ac, 0x26, 0, 2);
    ASSERT_EQ(0xFu, wl_xbox_ac97_read(ac, 0x26, 2) & 0xFu);
    for (uint32_t i = 0; i < 4; i++) { // four buffers of 128 words (64 frames), interrupt on each
        wl_wr_le32(g_mem + 0x5000 + i * 8u, 0x6000 + i * 0x100u);
        wl_wr_le32(g_mem + 0x5000 + i * 8u + 4u, 128u | 0x80000000u);
    }
    wl_xbox_ac97_write(ac, 0x11B, 0x02, 1); // reset registers
    ASSERT_EQ(0u, wl_xbox_ac97_read(ac, 0x11B, 1));
    wl_xbox_ac97_write(ac, 0x110, 0x5000, 4);
    wl_xbox_ac97_write(ac, 0x115, 1, 1);    // last valid: 1
    wl_xbox_ac97_write(ac, 0x11B, 0x1D, 1); // run, interrupts on completion and last buffer
    wl_xbox_ac97_advance(ac, 32);
    ASSERT_EQ(64u, wl_xbox_ac97_read(ac, 0x118, 2)); // half the first buffer left
    ASSERT_FALSE(wl_xbox_ac97_irq(ac));
    wl_xbox_ac97_advance(ac, 32);
    ASSERT(wl_xbox_ac97_irq(ac));
    ASSERT_EQ(1u, wl_xbox_ac97_read(ac, 0x114, 1));            // CIV moved on
    ASSERT_EQ(0x40u, wl_xbox_ac97_read(ac, 0x130, 4) & 0x40u); // PCM out interrupt
    wl_xbox_ac97_write(ac, 0x116, 0x08, 2);                    // acknowledge
    ASSERT_FALSE(wl_xbox_ac97_irq(ac));
    wl_xbox_ac97_advance(ac, 64);                              // the last valid buffer: halt
    ASSERT_EQ(0x0Fu, wl_xbox_ac97_read(ac, 0x116, 2) & 0x0Fu); // halted, last, last done, done
    wl_xbox_ac97_write(ac, 0x116, 0x1C, 2);
    wl_xbox_ac97_write(ac, 0x115, 1, 1); // the same last buffer again: it stays halted on it
    ASSERT_EQ(1u, wl_xbox_ac97_read(ac, 0x114, 1));
    ASSERT_EQ(0x01u, wl_xbox_ac97_read(ac, 0x116, 2) & 0x01u);
    wl_xbox_ac97_advance(ac, 64);
    ASSERT_EQ(1u, wl_xbox_ac97_read(ac, 0x114, 1)); // nothing played
    wl_xbox_ac97_write(ac, 0x115, 3, 1); // more buffers: it goes on with 2
    ASSERT_EQ(2u, wl_xbox_ac97_read(ac, 0x114, 1));
    ASSERT_EQ(0u, wl_xbox_ac97_read(ac, 0x116, 2) & 0x01u);
    wl_xbox_ac97_destroy(ac);
    PASS();
}

// ---- A voice's additions kept while its words hold ----------------------------------------------

// The same voices played by the plain paths (WlXboxApuConfig.plain: each frame's targets and gains
// worked out again) and by the default ones (a voice whose volume, envelope, target and format words
// are the last frame's, its gains held then, adds what it added then: apu_vp.c's plan): each frame's
// mixbins and output the same, bit for bit, through the frames the words hold, a volume changed, the
// targets changed, a loud and a quiet voice into one bin, an envelope's attack, hold and sustain.
enum { KEPT_FRAMES = 96 };

static struct {
    int32_t bins[KEPT_FRAMES][32 * 32];
    int16_t out[KEPT_FRAMES][64];
    unsigned frames;
} g_kept_mix[2];

static void kept_frame(void *user, const int32_t *bins, const int16_t *out) {
    unsigned which = (unsigned)(uintptr_t)user;
    unsigned f = g_kept_mix[which].frames++;

    if (f < KEPT_FRAMES) {
        memcpy(g_kept_mix[which].bins[f], bins, sizeof g_kept_mix[which].bins[f]);
        if (out != NULL) {
            memcpy(g_kept_mix[which].out[f], out, sizeof g_kept_mix[which].out[f]);
        }
    }
}

// the voices' frames into g_kept_mix[plain]; *planned: the frames whose end found voice 21's
// additions kept (its plan valid)
static void kept_voices(bool plain, unsigned *planned) {
    WlXboxApuConfig cfg;
    static int16_t out[64 * KEPT_FRAMES];

    wl_xbox_apu_config_default(&cfg);
    cfg.plain = plain;
    cfg.on_frame = kept_frame;
    cfg.on_frame_user = (void *)(uintptr_t)(plain ? 1u : 0u);
    memset(&g_kept_mix[plain ? 1 : 0], 0, sizeof g_kept_mix[0]);
    WlXboxApu *apu = setup_with(&cfg);
    for (uint32_t i = 0; i < 4096; i++) {
        wl_wr_le16(lin_ptr(i * 2u), (uint16_t)(ramp(i) * 16)); // 16-bit mono, looped, loud
    }
    for (uint32_t i = 0; i < 512; i++) {
        *lin_ptr(0x2000u + i) = (uint8_t)(i * 7u); // 8-bit stereo, looped
    }
    voice(apu, 21, FMT_S16 | FMT_LOOP, 0, 0, 4095, 0, VOL(0, 0x200), 0xFFFFFFFFu);
    voice(apu, 22, FMT_U8 | FMT_STEREO | FMT_LOOP, 0x2000, 0, 255, -0x800, VOL(0x900, 0x10), 0xFFFFFFFFu);
    voice(apu, 23, FMT_S16 | FMT_LOOP, 0, 0, 4095, 0x400, VOL(0x80, 0x80), 0xFFFFFFFFu);
    m(apu, 0x308, 1u);                         // voice 23: attack 1 (16 frames)
    m(apu, 0x30C, 2u | 1u << 12 | 160u << 24); // decay 2, hold 1, sustain 160
    play(apu, 21, 0);
    play(apu, 22, 0);
    play(apu, 23, 2u << 28);
    *planned = 0;
    for (unsigned f = 0; f < KEPT_FRAMES; f++) {
        if (f == 40) { // voice 21 louder in bin 0, quieter in bin 1
            m(apu, 0x2F8, 21);
            m(apu, 0x360, VOL(0x10, 0x400));
        }
        if (f == 60) { // voice 22's targets 0..5 to bins 2, 3, 0, 1, 4, 5
            m(apu, 0x2F8, 22);
            m(apu, 0x300, 0x14810062u);
        }
        wl_xbox_apu_run(apu, 1, out + 64u * f);
        *planned += apu->voice[21].plan_valid ? 1u : 0u;
    }
    wl_xbox_apu_destroy(apu);
}

TEST a_voice_whose_words_hold_adds_what_it_added_last_frame(void) {
    unsigned planned, planned_plain;

    kept_voices(false, &planned);
    kept_voices(true, &planned_plain);
    ASSERT_EQ((unsigned)KEPT_FRAMES, g_kept_mix[0].frames);
    ASSERT_EQ((unsigned)KEPT_FRAMES, g_kept_mix[1].frames);
    // (the kept additions used: most frames, but not by the plain paths)
    ASSERT(planned > KEPT_FRAMES / 2u);
    ASSERT_EQ(0u, planned_plain);
    for (unsigned f = 0; f < KEPT_FRAMES; f++) {
        ASSERT_MEM_EQm("mixbins", g_kept_mix[1].bins[f], g_kept_mix[0].bins[f], sizeof g_kept_mix[0].bins[f]);
        ASSERT_MEM_EQm("output", g_kept_mix[1].out[f], g_kept_mix[0].out[f], sizeof g_kept_mix[0].out[f]);
    }
    // (and something played in every bin the voices reach)
    for (unsigned b = 0; b < 4; b++) {
        int32_t any = 0;
        for (unsigned s = 0; s < 32; s++) {
            any |= g_kept_mix[0].bins[KEPT_FRAMES - 1][b * 32 + s];
        }
        ASSERT(any != 0);
    }
    PASS();
}

// ---- The output queue (WlXboxApuQueue) --------------------------------------------------------

TEST the_output_queue_goes_deeper_when_dry_and_back_when_calm(void) {
    WlXboxApuQueue q;
    wl_xbox_apu_queue_init(&q, 48, 120);
    ASSERT_EQ(48u, wl_xbox_apu_queue_want(&q, 0, false));
    ASSERT_EQ(8u, wl_xbox_apu_queue_want(&q, 40, false));
    ASSERT_EQ(0u, wl_xbox_apu_queue_want(&q, 60, false)); // more than the depth: none
    ASSERT_EQ(72u, wl_xbox_apu_queue_want(&q, 0, true));  // dry: 24 deeper
    for (int i = 0; i < 10; i++) {
        (void)wl_xbox_apu_queue_want(&q, 0, true);
    }
    ASSERT_EQ(120u, q.target); // never past max
    ASSERT_EQ(120u, q.deepest);
    ASSERT_EQ(3u, q.deeper); // 72, 96, 120
    wl_xbox_apu_queue_made(&q, WL_XBOX_APU_QUEUE_CALM - 1u);
    ASSERT_EQ(120u, q.target);
    wl_xbox_apu_queue_made(&q, 1u); // 10 s calm: 8 back
    ASSERT_EQ(112u, q.target);
    (void)wl_xbox_apu_queue_want(&q, 0, true); // dry again: the calm starts over
    ASSERT_EQ(120u, q.target);
    wl_xbox_apu_queue_made(&q, WL_XBOX_APU_QUEUE_CALM - 1u);
    ASSERT_EQ(120u, q.target);
    for (int i = 0; i < 20; i++) {
        wl_xbox_apu_queue_made(&q, WL_XBOX_APU_QUEUE_CALM);
    }
    ASSERT_EQ(48u, q.target); // never under base
    // base == max: a fixed depth
    wl_xbox_apu_queue_init(&q, 48, 48);
    ASSERT_EQ(48u, wl_xbox_apu_queue_want(&q, 0, true));
    ASSERT_EQ(48u, q.target);
    ASSERT_EQ(0u, q.deeper);
    PASS();
}

// The service tick (every 4 ms, 64 frames at most) against the console's output (a 288-sample
// block every 6 ms), the tick held off 60 ms every 500 ms for 20 s (a lock holder's long stretch),
// then 100 s of calm: the fixed 32 ms queue runs dry at every stall; the deepening one at the
// first few only, and comes back to 32 ms.
static uint32_t simulate_stalls(WlXboxApuQueue *q, uint32_t *dry_stalls) {
    uint32_t queued = 0, dry_blocks = 0, stall_dry = 0;
    bool dry_since = false, dry_this_stall = false;
    const uint32_t stall_ms = 60, period_ms = 500, run_ms = 20000, calm_ms = 100000;
    for (uint32_t t = 0; t < run_ms + calm_ms; t++) {
        const bool stalled = t < run_ms && t % period_ms >= period_ms - stall_ms;
        if (t % period_ms == 0) {
            dry_this_stall = false;
        }
        if (t % 6u == 0) { // a block: 9 frames
            if (queued < 9u) {
                queued = 0;
                dry_blocks++;
                dry_since = true;
                if (stalled && !dry_this_stall) {
                    dry_this_stall = true;
                    stall_dry++;
                }
            } else {
                queued -= 9u;
            }
        }
        if (!stalled && t % 4u == 0) {
            uint32_t want = wl_xbox_apu_queue_want(q, queued, dry_since);
            dry_since = false;
            want = want < 64u ? want : 64u;
            queued += want;
            wl_xbox_apu_queue_made(q, want);
        }
    }
    *dry_stalls = stall_dry;
    return dry_blocks;
}

TEST a_deeper_queue_rides_out_the_ticks_held_off(void) {
    WlXboxApuQueue fixed, deep;
    wl_xbox_apu_queue_init(&fixed, 48, 48);
    wl_xbox_apu_queue_init(&deep, 48, 120);
    uint32_t fixed_stalls = 0, deep_stalls = 0;
    const uint32_t fixed_dry = simulate_stalls(&fixed, &fixed_stalls);
    const uint32_t deep_dry = simulate_stalls(&deep, &deep_stalls);
    ASSERT_EQ(40u, fixed_stalls); // every stall
    ASSERT(fixed_dry >= 80u);
    ASSERT(deep_stalls <= 3u); // the first few, while it deepens
    ASSERT(deep_dry * 10u < fixed_dry);
    ASSERT(deep.deepest <= 120u && deep.deepest > 48u);
    ASSERT_EQ(48u, deep.target); // 100 s of calm: back to 32 ms
    PASS();
}

// ---- Guarded runs (the audio pump's) ------------------------------------------------------------

#define GUARD_FRAMES 160u
static struct {
    int16_t out[GUARD_FRAMES * 64];
    uint8_t recs[256 * 0x80];
    uint8_t notes[0x5000];
    WlXboxApuStats stats;
    unsigned bad; // runs that did not make their frame, guard checks that failed
} g_guard[2];

static void segment(uint32_t index, uint32_t addr, uint32_t samples, uint32_t container);
static void encode_block(const int16_t *pcm, uint32_t stride, uint8_t *blk, uint32_t channels,
                         uint32_t ch, int *index);

// Buffer voices (16-bit looped, 8-bit stereo at a lower pitch, ADPCM across pages) and a stream
// voice whose lists notify, a frame a run: guarded (every run, or every third) or not, into
// g_guard[which].
static void guard_scenario(unsigned which, unsigned guarded_every) {
    WlXboxApu *apu = setup();
    g_guard[which].bad = 0;
    for (uint32_t i = 0; i < 4096; i++) {
        wl_wr_le16(lin_ptr(i * 2u), (uint16_t)(ramp(i) * 16));
    }
    for (uint32_t i = 0; i < 512; i++) {
        *lin_ptr(0x2000u + i) = (uint8_t)(i * 7u);
    }
    static int16_t pcm[(20 * 64 + 1) * 2];
    for (uint32_t i = 0; i < 20 * 64 + 1; i++) {
        pcm[2 * i] = (int16_t)(ramp(i * 3u) * 9);
        pcm[2 * i + 1] = (int16_t)(-pcm[2 * i] / 2);
    }
    int index[2] = {0, 0};
    for (uint32_t b = 0; b < 20; b++) {
        uint8_t blk[72];
        memset(blk, 0, sizeof blk);
        encode_block(pcm + b * 128u, 2, blk, 2, 0, &index[0]);
        encode_block(pcm + b * 128u + 1u, 2, blk, 2, 1, &index[1]);
        for (uint32_t i = 0; i < 72; i++) {
            *lin_ptr(0x3000u + b * 72u + i) = blk[i]; // (blocks cross pages)
        }
    }
    for (uint32_t i = 0; i < 600; i++) {
        wl_wr_le16(g_mem + STREAM + i * 2u, (uint16_t)(int16_t)(i * 11u + 1u));
    }
    voice(apu, 21, FMT_S16 | FMT_LOOP, 0, 0, 4095, 0, VOL(0, 0x200), 0xFFFFFFFFu);
    voice(apu, 22, FMT_U8 | FMT_STEREO | FMT_LOOP, 0x2000, 0, 255, -0x800, VOL(0x900, 0x10), 0xFFFFFFFFu);
    voice(apu, 40, FMT_ADPCM | FMT_STEREO | FMT_LOOP | 1u << 16, 0x3000u, 0, 20 * 64 - 1, 0x300,
          VOL(0, 0), 0xFFFFFFFFu);
    play(apu, 21, 0);
    play(apu, 22, 0);
    play(apu, 40, 0);
    segment(0x10, STREAM, 200, 1);
    segment(0x20, STREAM + 400, 200, 1);
    m(apu, 0x2F8, 50);
    m(apu, 0x300, 0x14830820u);
    m(apu, 0x304, FMT_S16 | FMT_STREAM | FMT_PERSIST | 6u | 7u << 5);
    m(apu, 0x360, VOL(0, 0xFFF));
    m(apu, 0x364, 0xFFFFFFFFu);
    m(apu, 0x368, 0xFFFFFFFFu);
    m(apu, 0x37C, 0);
    m(apu, 0x320, 0x10u << 8 | 1u); // A
    play(apu, 50, 0);
    m(apu, 0x2F8, 50);
    m(apu, 0x35C, 0x20u << 8 | 1u); // B
    for (uint32_t f = 0; f < GUARD_FRAMES; f++) {
        if (f == 30) { // the guest refills A (played out by now)
            m(apu, 0x2F8, 50);
            m(apu, 0x320, 0x10u << 8 | 1u);
        }
        int16_t *out = g_guard[which].out + f * 64u;
        if (guarded_every != 0 && f % guarded_every == 0) {
            g_guard[which].bad += wl_xbox_apu_guard_ready(apu) ? 0u : 1u;
            g_guard[which].bad += wl_xbox_apu_run_guarded(apu, 1, out) == 1u ? 0u : 1u;
        } else {
            g_guard[which].bad += wl_xbox_apu_run(apu, 1, out) == 1u ? 0u : 1u;
        }
    }
    memcpy(g_guard[which].recs, g_mem + VPV, sizeof g_guard[which].recs);
    memcpy(g_guard[which].notes, g_mem + NOTE, sizeof g_guard[which].notes);
    wl_xbox_apu_stats(apu, &g_guard[which].stats);
    wl_xbox_apu_destroy(apu);
}

TEST a_guarded_run_makes_the_frames_a_plain_run_makes(void) {
    for (unsigned every = 1; every <= 3; every += 2) {
        guard_scenario(0, 0);
        guard_scenario(1, every);
        ASSERT_EQ(0u, g_guard[0].bad);
        ASSERT_EQ(0u, g_guard[1].bad);
        ASSERT_MEM_EQ(g_guard[0].out, g_guard[1].out, sizeof g_guard[0].out);
        ASSERT_MEM_EQ(g_guard[0].recs, g_guard[1].recs, sizeof g_guard[0].recs);
        ASSERT_MEM_EQ(g_guard[0].notes, g_guard[1].notes, sizeof g_guard[0].notes);
        ASSERT_EQ(g_guard[0].stats.notifies, g_guard[1].stats.notifies);
        ASSERT(g_guard[0].stats.notifies >= 2u); // (both lists played out)
        ASSERT_EQ((GUARD_FRAMES + every - 1u) / every, g_guard[1].stats.guarded_frames);
        ASSERT_EQ(0u, g_guard[1].stats.guard_misses);
        ASSERT_EQ(0u, g_guard[1].stats.bad_memory);
    }
    PASS();
}

static WlXboxApu *one_voice(void) {
    WlXboxApu *apu = setup();
    for (uint32_t i = 0; i < 4096; i++) {
        wl_wr_le16(lin_ptr(i * 2u), (uint16_t)(ramp(i) * 16));
    }
    voice(apu, 21, FMT_S16 | FMT_LOOP, 0, 0, 4095, 0, VOL(0, 0x200), 0xFFFFFFFFu);
    play(apu, 21, 0);
    return apu;
}

TEST a_guarded_run_waits_for_its_records_and_plays_silence_for_missing_samples(void) {
    int16_t out[8 * 64];
    WlXboxApu *apu = one_voice();
    ASSERT_EQ(8u, wl_xbox_apu_run(apu, 8, out)); // the reference
    const uint32_t cbo = rec32(21, 0x58);
    wl_xbox_apu_destroy(apu);
    apu = one_voice();
    ASSERT(wl_xbox_apu_guard_ready(apu));
    // the voice records', the notifiers' or a stream's segment entries' page not there: no run
    g_refuse_lo = VPV + 3u * 0x1000u, g_refuse_hi = g_refuse_lo + 1u;
    ASSERT_FALSE(wl_xbox_apu_guard_ready(apu));
    g_refuse_lo = NOTE + 0x2000u, g_refuse_hi = g_refuse_lo + 16u;
    ASSERT_FALSE(wl_xbox_apu_guard_ready(apu));
    segment(0x40, STREAM, 64, 1);
    m(apu, 0x2F8, 60);
    m(apu, 0x320, 0x40u << 8 | 1u);
    g_refuse_lo = SSL + 0x40u * 8u, g_refuse_hi = g_refuse_lo + 8u;
    ASSERT_FALSE(wl_xbox_apu_guard_ready(apu));
    // a sample page not there: that voice's samples are silence, its position moves on as ever
    g_refuse_lo = DATA + (DATA_PAGES - 1u) * 0x1000u, g_refuse_hi = g_refuse_lo + 0x1000u; // (its first page)
    ASSERT(wl_xbox_apu_guard_ready(apu));
    ASSERT_EQ(8u, wl_xbox_apu_run_guarded(apu, 8, out));
    WlXboxApuStats st;
    wl_xbox_apu_stats(apu, &st);
    ASSERT(st.guard_misses > 0u);
    ASSERT_EQ(0u, st.bad_memory);
    for (uint32_t i = 0; i < 8u * 64u; i++) {
        ASSERT_EQ(0, out[i]);
    }
    ASSERT_EQ(cbo, rec32(21, 0x58)); // the position as without the refusal
    g_refuse_lo = g_refuse_hi = 0;
    ASSERT_EQ(8u, wl_xbox_apu_run_guarded(apu, 8, out)); // there again: heard
    int32_t any = 0;
    for (uint32_t i = 0; i < 8u * 64u; i++) {
        any |= out[i];
    }
    ASSERT(any != 0);
    wl_xbox_apu_destroy(apu);
    PASS();
}

// A persistent 16-bit stream voice 52 with list A at segment entry `entry` (one segment of
// `samples` at `addr`), list B empty.
static void stream_voice(WlXboxApu *apu, uint32_t entry, uint32_t addr, uint32_t samples) {
    segment(entry, addr, samples, 1);
    m(apu, 0x2F8, 52);
    m(apu, 0x300, 0x14830820u);
    m(apu, 0x304, FMT_S16 | FMT_STREAM | FMT_PERSIST | 6u | 7u << 5);
    m(apu, 0x360, VOL(0, 0xFFF));
    m(apu, 0x364, 0xFFFFFFFFu);
    m(apu, 0x368, 0xFFFFFFFFu);
    m(apu, 0x37C, 0);
    m(apu, 0x320, entry << 8 | 1u);
    play(apu, 52, 0);
}

TEST a_starved_stream_is_a_gap_when_data_comes_and_a_tail_when_it_stops(void) {
    WlXboxApu *apu = setup();
    for (uint32_t i = 0; i < 512; i++) {
        wl_wr_le16(g_mem + STREAM + i * 2u, (uint16_t)(int16_t)(i + 1));
    }
    stream_voice(apu, 0x10, STREAM, 64);
    int16_t out[16 * 64];
    WlXboxApuStats st;
    // list A plays out (notified: the line is up) with B empty: the voice is out of data, and the
    // frames should wait for the guest's handler
    uint32_t done = 0;
    while (done < 4u) {
        done += wl_xbox_apu_run(apu, 4u - done, out);
    }
    ASSERT(wl_xbox_apu_irq(apu));
    ASSERT(wl_xbox_apu_waits_for_isr(apu));
    w32(apu, 0x1000, 0xFFFFFFFFu); // the handler answers (acknowledges) ...
    ASSERT_FALSE(wl_xbox_apu_waits_for_isr(apu));
    // ... without data yet (DirectSound's DoWork brings the next packet): 10 frames of silence
    ASSERT_EQ(10u, wl_xbox_apu_run(apu, 10, out));
    ASSERT_FALSE(wl_xbox_apu_irq(apu)); // (silent frames notify nothing)
    wl_xbox_apu_stats(apu, &st);
    ASSERT_EQ(1u, st.stream_lists);
    ASSERT(st.stream_starved >= 10u);
    ASSERT_EQ(0u, st.stream_gaps);
    ASSERT_EQ(0u, st.stream_unprimed);
    // the next list (B, which the voice plays after A): the stall ends as a gap in the sound, the
    // refill timed from the list's end
    segment(0x11, STREAM + 256, 128, 1);
    m(apu, 0x2F8, 52);
    m(apu, 0x35C, 0x11u << 8 | 1u);
    ASSERT_EQ(1u, wl_xbox_apu_run(apu, 1, out));
    wl_xbox_apu_stats(apu, &st);
    ASSERT_EQ(1u, st.stream_refills);
    ASSERT(st.stream_refill_max >= 11u && st.stream_refill_max <= 14u);
    ASSERT_EQ(1u, st.stream_gaps);
    ASSERT(st.stream_gap_max >= 10u && st.stream_gap_max <= 13u);
    ASSERT_EQ(st.stream_gap_max, (uint32_t)st.stream_gap_frames);
    wl_xbox_apu_stats_window(apu);
    wl_xbox_apu_stats(apu, &st);
    ASSERT_EQ(0u, st.stream_gap_max);
    ASSERT_EQ(0u, st.stream_refill_max);
    ASSERT_EQ(1u, st.stream_gaps); // (the counts go on)
    // it plays out again; the guest stops the voice (the end of its sound): a tail, not a gap
    done = 0;
    while (done < 8u) {
        done += wl_xbox_apu_run(apu, 8u - done, out);
    }
    m(apu, 0x128, 52);
    wl_xbox_apu_stats(apu, &st);
    ASSERT_EQ(2u, st.stream_lists);
    ASSERT_EQ(1u, st.stream_list_spans);
    ASSERT_EQ(1u, st.stream_gaps);
    ASSERT_EQ(1u, st.stream_tails);
    ASSERT(st.stream_tail_frames >= 2u);
    wl_xbox_apu_destroy(apu);
    PASS();
}

TEST a_trapped_front_end_waits_for_the_isr_and_a_fed_stream_does_not(void) {
    WlXboxApu *apu = setup();
    for (uint32_t i = 0; i < 16; i++) {
        wl_wr_le16(lin_ptr(i * 2u), 1000);
    }
    voice(apu, 30, FMT_S16, 0, 0, 15, 0, VOL(0, 0xFFF), 0xFFFFFFFFu);
    play(apu, 30, 0);
    int16_t out[8 * 64];
    ASSERT_EQ(2u, wl_xbox_apu_run(apu, 8, out)); // it ends, the next frame traps on it
    ASSERT(wl_xbox_apu_waits_for_isr(apu));
    w32(apu, 0x2054, 0xFFFF);
    w32(apu, 0x1100, 0x00);
    w32(apu, 0x1000, 0xFFFFFFFFu);
    ASSERT_FALSE(wl_xbox_apu_waits_for_isr(apu));
    wl_xbox_apu_destroy(apu);
    // a stream whose list B is there when A plays out: notified (the line up), nothing waits
    apu = setup();
    stream_voice(apu, 0x10, STREAM, 40);
    segment(0x20, STREAM + 80, 400, 1);
    m(apu, 0x2F8, 52);
    m(apu, 0x35C, 0x20u << 8 | 1u);
    const uint32_t done = wl_xbox_apu_run(apu, 4, out);
    ASSERT(done < 4u);
    ASSERT(wl_xbox_apu_irq(apu));
    ASSERT_FALSE(wl_xbox_apu_waits_for_isr(apu));
    wl_xbox_apu_destroy(apu);
    PASS();
}

static bool has_page(const uint32_t *pages, uint32_t n, uint32_t page) {
    for (uint32_t i = 0; i < n; i++) {
        if (pages[i] == page) {
            return true;
        }
    }
    return false;
}

TEST the_pages_ahead_are_those_the_next_frames_read(void) {
    WlXboxApu *apu = setup();
    // a looping 16-bit mono buffer of 3 pages (6144 samples) at its position 0, and a stream whose
    // list A ends in the page at STREAM + 0x1000 and whose list B is at STREAM + 0x8000
    voice(apu, 21, FMT_S16 | FMT_LOOP, 0, 0, 6143, 0, VOL(0, 0x200), 0xFFFFFFFFu);
    play(apu, 21, 0);
    stream_voice(apu, 0x10, STREAM + 0x0F00, 512); // 1 KB: bytes 0x0F00..0x12FF
    segment(0x20, STREAM + 0x8000, 4096, 1);
    m(apu, 0x2F8, 52);
    m(apu, 0x35C, 0x20u << 8 | 1u);
    uint32_t pages[16];
    // 32 frames (1024 samples at 48 kHz): the buffer's first page; the stream's two of list A and
    // the first of B
    uint32_t n = wl_xbox_apu_ahead_pages(apu, 32, pages, 16);
    ASSERT_EQ(4u, n);
    ASSERT(has_page(pages, n, DATA + (DATA_PAGES - 1u) * 0x1000u)); // linear page 0
    ASSERT(has_page(pages, n, STREAM));
    ASSERT(has_page(pages, n, STREAM + 0x1000u));
    ASSERT(has_page(pages, n, STREAM + 0x8000u));
    // 200 frames (6400 samples): all three buffer pages (round the loop), and B's first two pages
    n = wl_xbox_apu_ahead_pages(apu, 200, pages, 16);
    ASSERT_EQ(7u, n);
    ASSERT(has_page(pages, n, DATA + (DATA_PAGES - 3u) * 0x1000u)); // linear page 2
    ASSERT(has_page(pages, n, STREAM + 0x9000u));
    // a paused voice reads nothing; the cap holds
    m(apu, 0x140, 52 | 1u << 18);
    n = wl_xbox_apu_ahead_pages(apu, 200, pages, 16);
    ASSERT_EQ(3u, n);
    ASSERT_EQ(2u, wl_xbox_apu_ahead_pages(apu, 200, pages, 2));
    wl_xbox_apu_stats_window(apu);
    WlXboxApuStats st;
    wl_xbox_apu_stats(apu, &st);
    ASSERT_EQ(0u, st.bad_memory);
    wl_xbox_apu_destroy(apu);
    PASS();
}

// ---- The front end trapped (run_trapped) -------------------------------------------------------

// The Xbox's handler answers an idle-voice trap within the frame; a caller whose handler can be held
// off (xbox/runtime) lets the voice processor go on meanwhile: the other voices play, the idle one is
// passed by, the trap and its line stay until the guest answers.
TEST a_trapped_front_end_runs_on_with_run_trapped(void) {
    WlXboxApuConfig cfg;
    wl_xbox_apu_config_default(&cfg);
    cfg.run_trapped = true;
    WlXboxApu *apu = setup_with(&cfg);
    for (uint32_t i = 0; i < 4096; i++) {
        wl_wr_le16(lin_ptr(i * 2u), 1000);
    }
    voice(apu, 30, FMT_S16, 0, 0, 15, 0, VOL(0, 0xFFF), 0xFFFFFFFFu); // ends in frame 0
    play(apu, 30, 0);
    voice(apu, 31, FMT_S16 | FMT_LOOP, 0, 0, 4095, 0, VOL(0, 0xFFF), 0xFFFFFFFFu);
    play(apu, 31, 0);
    int16_t out[8 * 64];
    ASSERT_EQ(2u, wl_xbox_apu_run(apu, 8, out)); // frame 1 traps on voice 30: the run stops
    ASSERT_EQ(0xE0u, wl_xbox_apu_read(apu, 0x1100, 4) & 0xE0u);
    ASSERT(wl_xbox_apu_running(apu));
    ASSERT_FALSE(wl_xbox_apu_waits_for_isr(apu)); // (nothing held back: no stream out of data)
    // the guest does not answer: the frames go on, voice 31's samples in every one
    ASSERT_EQ(8u, wl_xbox_apu_run(apu, 8, out));
    for (uint32_t f = 0; f < 8; f++) {
        ASSERT(out[f * 64u] != 0);
    }
    WlXboxApuStats st;
    wl_xbox_apu_stats(apu, &st);
    ASSERT_EQ(1u, st.traps);
    ASSERT_EQ(0u, st.frames_silent);
    ASSERT_EQ(8u, st.frames_trapped);
    ASSERT(wl_xbox_apu_irq(apu));
    ASSERT_EQ(30u, wl_xbox_apu_read(apu, 0x1304, 4));
    // it answers: voice 30 out of the list (31 alone), the front end runs, no trap again
    wl_wr_le32(g_mem + VPV + 31u * 0x80u + 0x7C, (rec32(31, 0x7C) & 0xFFFF0000u) | 0xFFFFu);
    w32(apu, 0x2054, 31);
    w32(apu, 0x1100, 0x80);
    w32(apu, 0x1100, 0x00);
    w32(apu, 0x1000, 0xFFFFFFFFu);
    ASSERT_EQ(8u, wl_xbox_apu_run(apu, 8, out));
    wl_xbox_apu_stats(apu, &st);
    ASSERT_EQ(1u, st.traps);
    ASSERT_EQ(8u, st.frames_trapped);
    wl_xbox_apu_destroy(apu);
    PASS();
}

// ---- The pages a voice starts on ----------------------------------------------------------------

TEST a_started_voice_is_marked_for_its_first_pages(void) {
    WlXboxApu *apu = setup();
    uint32_t pages[16];
    ASSERT_EQ(0u, wl_xbox_apu_marked_pages(apu, 32, pages, 16));
    // VOICE_ON: the buffer's first page (32 frames of a 16-bit mono buffer: 2 KB)
    voice(apu, 21, FMT_S16 | FMT_LOOP, 0, 0, 6143, 0, VOL(0, 0x200), 0xFFFFFFFFu);
    play(apu, 21, 0);
    ASSERT(wl_xbox_apu_has_marked(apu));
    uint32_t n = wl_xbox_apu_marked_pages(apu, 32, pages, 16);
    ASSERT_EQ(1u, n);
    ASSERT_EQ(DATA + (DATA_PAGES - 1u) * 0x1000u, pages[0]);
    ASSERT_FALSE(wl_xbox_apu_has_marked(apu)); // (forgotten once given)
    ASSERT_EQ(0u, wl_xbox_apu_marked_pages(apu, 32, pages, 16));
    // the guest moves the play position (SetCurrentPosition): the pages from there, before a frame
    int16_t out[4 * 64];
    ASSERT_EQ(4u, wl_xbox_apu_run(apu, 4, out));
    m(apu, 0x2F8, 21);
    m(apu, 0x3D8, 4096); // 8 KB in: linear page 2
    n = wl_xbox_apu_marked_pages(apu, 32, pages, 16);
    ASSERT_EQ(1u, n);
    ASSERT_EQ(DATA + (DATA_PAGES - 3u) * 0x1000u, pages[0]);
    // a voice unpaused, a stream given a list
    m(apu, 0x140, 21 | 1u << 18);
    ASSERT_FALSE(wl_xbox_apu_has_marked(apu));
    m(apu, 0x140, 21);
    ASSERT(wl_xbox_apu_has_marked(apu));
    ASSERT_EQ(1u, wl_xbox_apu_marked_pages(apu, 32, pages, 16));
    stream_voice(apu, 0x10, STREAM + 0x0F00, 512);
    n = wl_xbox_apu_marked_pages(apu, 32, pages, 16);
    ASSERT_EQ(2u, n);
    ASSERT(has_page(pages, n, STREAM));
    ASSERT(has_page(pages, n, STREAM + 0x1000u));
    wl_xbox_apu_destroy(apu);
    PASS();
}

// ---- The console's sample reads missed, as a model ----------------------------------------------

// The Wii's demand paging (xbox/runtime): a clock takes each sample page that was not used since it
// last passed (the R bit), here one every 31 ms over DATA's 64 pages (a round in 2 s); a touch with
// the guest lock (the tick's runs, its looks, the guest's own method writes) brings a page in; the
// pump's guarded runs (the lock held elsewhere) find only the pages there and play silence for the
// others (guard_misses). The game: 8 sounds of 8 pages each, four looping voices; a frame every
// 150 ms gives one voice a sound picked at random (its base and position: a sound not heard for a
// while has lost its pages), and every third frame holds the lock 100-1500 ms right after (the console:
// the pump's longest stretches 50-1834 ms). Pass 6's look (every 20 ms, 160 ms ahead, absent pages
// brought in) against this pass's (every 100 ms, 2 s ahead, every page used, and a voice's first
// pages looked at when the guest starts it: what makes the difference here, as a hold that came
// right after a sound's start did on the console, 486 and 398 reads in two windows).
static bool g_res[DATA_PAGES], g_ref[DATA_PAGES];
static bool g_model_guard;
static uint32_t g_model_faults;

static bool model_there(uint32_t phys, uint32_t bytes) {
    if (phys + bytes <= DATA || phys >= DATA + DATA_PAGES * 0x1000u) {
        return true; // records, tables, notifiers: kept
    }
    const uint32_t lo = phys < DATA ? 0u : (phys - DATA) >> 12;
    uint32_t hi = (phys + bytes - 1u - DATA) >> 12;
    hi = hi < DATA_PAGES ? hi : DATA_PAGES - 1u;
    for (uint32_t p = lo; p <= hi; p++) {
        if (!g_res[p]) {
            if (g_model_guard) {
                return false;
            }
            g_res[p] = true; // (a fault: the guest lock held)
            g_model_faults++;
        }
        g_ref[p] = true;
    }
    return true;
}

static void model_touch(const uint32_t *pages, uint32_t n, bool use) {
    for (uint32_t i = 0; i < n; i++) {
        if (pages[i] >= DATA && pages[i] < DATA + DATA_PAGES * 0x1000u) {
            const uint32_t p = (pages[i] - DATA) >> 12;
            if (!g_res[p] || use) {
                (void)model_there(pages[i], 1);
            }
        }
    }
}

static uint32_t model_misses(bool new_look) {
    WlXboxApu *apu = setup();
    w32(apu, 0x1504, 0); // (no idle voices: the four loop)
    memset(g_res, 0, sizeof g_res);
    memset(g_ref, 0, sizeof g_ref);
    g_model_guard = false;
    g_model_faults = 0;
    for (uint32_t i = 0; i < DATA_PAGES * 2048u; i++) {
        wl_wr_le16(lin_ptr(i * 2u), (uint16_t)(500 + i % 100u));
    }
    g_there = model_there;
    for (uint32_t v = 0; v < 4u; v++) {
        voice(apu, 40 + v, FMT_S16 | FMT_LOOP, v * 8u * 4096u, 0, 16383, 0, VOL(0, 0x200), 0xFFFFFFFFu);
        play(apu, 40 + v, 0);
    }
    static uint32_t pages[1024];
    static int16_t out[8 * 64];
    uint32_t rng = 7u, hand = 0, hold_until = 0, frame = 0;
    (void)wl_xbox_apu_marked_pages(apu, 1, pages, 1);
    for (uint32_t ms = 0; ms < 20000u; ms++) {
        if (ms % 31u == 0) { // the clock
            if (g_ref[hand]) {
                g_ref[hand] = false;
            } else {
                g_res[hand] = false;
            }
            hand = (hand + 1u) % DATA_PAGES;
        }
        const bool held = ms < hold_until;
        if (!held && ms % 150u == 0) { // a game frame: a voice gets a new sound
            rng = rng * 1103515245u + 12345u;
            const uint32_t v = 40u + frame % 4u, sound = (rng >> 8) % 8u;
            m(apu, 0x2F8, v);
            m(apu, 0x3A0, sound * 8u * 4096u);
            m(apu, 0x3D8, 0);
            if (new_look) { // apu_write: the guest's own access brings the first pages in
                model_touch(pages, wl_xbox_apu_marked_pages(apu, 3000, pages, 1024), true);
            }
            if (frame % 3u == 1u) {
                hold_until = ms + 100u + (rng >> 4) % 1401u;
            }
            frame++;
        }
        if (ms < hold_until) {
            if (ms % 2u == 0) { // the pump: 3 frames every 2 ms, guarded
                g_model_guard = true;
                (void)wl_xbox_apu_run_guarded(apu, 3, out);
                g_model_guard = false;
            }
        } else if (ms % 4u == 0) { // the tick: 6 frames, then the pages they read are used (R bits)
            (void)wl_xbox_apu_run(apu, 6, out);
            model_touch(pages, wl_xbox_apu_ahead_pages(apu, 6, pages, 1024), true);
            if (ms % (new_look ? 100u : 20u) == 0) { // the look ahead
                const uint32_t n = wl_xbox_apu_ahead_pages(apu, new_look ? 3000u : 240u, pages, new_look ? 1024u : 128u);
                model_touch(pages, n, new_look);
            }
        }
    }
    WlXboxApuStats st;
    wl_xbox_apu_stats(apu, &st);
    printf("model, %s look: %u guarded frames, %u sample reads missed, %u pages faulted in\n",
           new_look ? "this pass's" : "pass 6's", (unsigned)st.guarded_frames, (unsigned)st.guard_misses,
           (unsigned)g_model_faults);
    g_there = NULL;
    wl_xbox_apu_destroy(apu);
    return st.guard_misses;
}

TEST the_pages_kept_ahead_leave_no_guarded_read_missed(void) {
    ASSERT(model_misses(false) > 0u);
    ASSERT_EQ(0u, model_misses(true));
    PASS();
}

// ---- The d3d8/fps-apu2 paths against apu2old ----------------------------------------------------

// Mono and stereo ADPCM streams of random bytes (every step index, the predictor clamping often: the
// decoder's every path) at pitches below, at and above 1, their segments ending inside blocks and
// at block ends, played out to starving: the mixbins, the output and the voices' positions hashed
// frame by frame, with WlXboxApuConfig.old2 (the paths before d3d8/fps-apu2) and without.
static uint32_t g_ab_hash[2];

static void ab_mix(uint32_t *h, uint32_t v) {
    *h = (*h ^ v) * 16777619u;
}

static void ab_frame(void *user, const int32_t *bins, const int16_t *out) {
    uint32_t *h = &g_ab_hash[(uintptr_t)user];
    for (uint32_t i = 0; i < 32u * 32u; i++) {
        ab_mix(h, (uint32_t)bins[i]);
    }
    for (uint32_t i = 0; out != NULL && i < 64u; i++) {
        ab_mix(h, (uint16_t)out[i]);
    }
}

// d3d8/fps-apu4: the stream voices whose bits (v - 30) are set here play 25 dB down
static uint32_t g_ab_quiet;

static void ab_stream(WlXboxApu *apu, uint32_t v, bool stereo, int16_t pitch, uint32_t entry,
                      uint32_t addr, const uint32_t len[3]) {
    const uint32_t bytes = stereo ? 72u : 36u;
    const uint32_t down = (g_ab_quiet >> (v - 30u)) & 1u ? 1600u : 0u;
    segment(entry, addr, len[0], 2);
    segment(entry + 1u, addr + (len[0] + 63u) / 64u * bytes, len[1], 2);
    segment(entry + 2u, addr + ((len[0] + 63u) / 64u + (len[1] + 63u) / 64u) * bytes, len[2], 2);
    m(apu, 0x2F8, v);
    m(apu, 0x300, 0x14830820u);
    m(apu, 0x304, FMT_ADPCM | (stereo ? FMT_STEREO : 0u) | FMT_STREAM | FMT_PERSIST | 6u | 7u << 5);
    m(apu, 0x360, VOL(0x40 + v + down, 0x100 + v + down));
    m(apu, 0x364, 0xFFFFFFFFu);
    m(apu, 0x368, 0xFFFFFFFFu);
    m(apu, 0x37C, (uint32_t)(uint16_t)pitch << 16);
    m(apu, 0x320, entry << 8 | 2u); // A: two segments
    play(apu, v, 0);
    m(apu, 0x2F8, v);
    m(apu, 0x35C, (entry + 2u) << 8 | 1u); // B: one
}

static uint32_t ab_streams(bool old2) {
    WlXboxApuConfig cfg;
    wl_xbox_apu_config_default(&cfg);
    cfg.old2 = old2;
    cfg.exact = true; // (the exact mix against the paths before: the same to the bit)
    cfg.on_frame = ab_frame;
    cfg.on_frame_user = (void *)(uintptr_t)(old2 ? 1u : 0u);
    g_ab_hash[old2 ? 1 : 0] = 2166136261u;
    WlXboxApu *apu = setup_with(&cfg);
    uint32_t r = 7u;
    for (uint32_t i = 0; i < 0x80000u; i++) {
        r = r * 1103515245u + 12345u;
        g_mem[STREAM + i] = (uint8_t)(r >> 16);
    }
    static const uint32_t mono_a[3] = {1000, 6400, 3000}, mono_b[3] = {640, 9001, 777},
                          stereo_a[3] = {1500, 5120, 4000}, mono_c[3] = {3000, 129, 5000};
    ab_stream(apu, 30, false, -2000, 0x40, STREAM, mono_a);
    ab_stream(apu, 31, true, 1500, 0x50, STREAM + 0x10000u, stereo_a);
    ab_stream(apu, 32, false, -4096, 0x60, STREAM + 0x30000u, mono_b);
    ab_stream(apu, 33, false, 0, 0x70, STREAM + 0x40000u, mono_c);
    ab_stream(apu, 34, false, 3000, 0x80, STREAM + 0x50000u, mono_a);
    uint32_t *h = &g_ab_hash[old2 ? 1 : 0];
    int16_t out[64];
    for (uint32_t f = 0; f < 600; f++) {
        if (wl_xbox_apu_run(apu, 1, out) != 1u) {
            w32(apu, 0x1000, 0xFFFFFFFFu); // (an interrupt: the run stopped after the frame)
        }
        for (uint32_t v = 30; v <= 34; v++) {
            ab_mix(h, rec32(v, 0x58));
        }
    }
    wl_xbox_apu_destroy(apu);
    return *h;
}

TEST adpcm_streams_play_the_same_with_and_without_apu2old(void) {
    ASSERT_EQ_FMT(ab_streams(true), ab_streams(false), "%08x");
    PASS();
}

// ---- The d3d8/fps-apu3 frames at once against apu3old ------------------------------------------

// Random voices (ADPCM streams mono and stereo fed list after list, 16-bit, 8-bit and ADPCM buffers
// looping and played out to their end, which then trap the front end) at random pitches, their
// volumes and pitches moved between runs of random lengths: the mixbins, the output, the runs'
// lengths, the voices' positions and the counts hashed, with WlXboxApuConfig.old3 (every frame alone)
// and without. `frame_hook`: through on_frame with every bin read; else the output and the last
// frame's bins after each run, with the output's bins alone read (as xbox/runtime runs it).
static uint32_t g_w3_hash;
// d3d8/fps-apuapprox: the mix exact (WlXboxApuConfig.exact) or not; with g_w3_heard, only what the
// guest sees is hashed (the runs' lengths, the voices' records, the counts) and the output is kept
// in g_w3_out (W3_FRAMES frames, 64 samples each) instead
static bool g_w3_exact = true, g_w3_heard;
// d3d8/fps-apuapprox2: WlXboxApuConfig.approx2_old; with g_w3_segw a segment table word written
// through the methods before every other run (a spare entry: the streams read their segment again)
static bool g_w3_approx2_old, g_w3_segw;
// d3d8/fps-apuapprox3: WlXboxApuConfig.approx3_old
static bool g_w3_approx3_old;
// d3d8/fps-apu4: WlXboxApuConfig.apu4_old; with g_w3_quiet streams 30, 32 and 34 25 dB down and 33
// at 12 kHz; the voice frames at a quarter of the rate in the last run
static bool g_w3_apu4_old, g_w3_quiet;
static uint64_t g_w3_quarter;
#define W3_FRAMES 1200u
static int16_t g_w3_out[2][W3_FRAMES * 64u];

static void w3_frame(void *user, const int32_t *bins, const int16_t *out) {
    (void)user;
    if (g_w3_heard) {
        return;
    }
    for (uint32_t i = 0; i < 32u * 32u; i++) {
        ab_mix(&g_w3_hash, (uint32_t)bins[i]);
    }
    for (uint32_t i = 0; out != NULL && i < 64u; i++) {
        ab_mix(&g_w3_hash, (uint16_t)out[i]);
    }
}

static uint32_t w3_voices(bool old3, bool frame_hook, uint64_t *windowed) {
    WlXboxApuConfig cfg;
    wl_xbox_apu_config_default(&cfg);
    cfg.old3 = old3;
    cfg.exact = g_w3_exact;
    cfg.approx2_old = g_w3_approx2_old;
    cfg.approx3_old = g_w3_approx3_old;
    cfg.apu4_old = g_w3_apu4_old;
    g_ab_quiet = g_w3_quiet ? 1u << 0 | 1u << 2 | 1u << 4 : 0u;
    if (frame_hook) {
        cfg.on_frame = w3_frame;
    } else {
        cfg.bins_read = 0;
    }
    g_w3_hash = 2166136261u;
    WlXboxApu *apu = setup_with(&cfg);
    uint32_t r = 11u;
    for (uint32_t i = 0; i < 0x80000u; i++) { // the streams' and the buffers' bytes
        r = r * 1103515245u + 12345u;
        g_mem[STREAM + i] = (uint8_t)(r >> 16);
    }
    for (uint32_t i = 0; i < DATA_PAGES * 0x1000u; i++) {
        r = r * 1103515245u + 12345u;
        g_mem[DATA + i] = (uint8_t)(r >> 15);
    }
    static const uint32_t mono_a[3] = {3000, 6400, 2500}, mono_b[3] = {700, 9001, 1777},
                          stereo_a[3] = {1500, 5120, 4000};
    ab_stream(apu, 30, false, -2100, 0x40, STREAM, mono_a);
    ab_stream(apu, 31, true, 1500, 0x50, STREAM + 0x10000u, stereo_a);
    ab_stream(apu, 32, false, -4096, 0x60, STREAM + 0x30000u, mono_b);
    ab_stream(apu, 33, false, g_w3_quiet ? -8500 : 300, 0x70, STREAM + 0x40000u, mono_a);
    ab_stream(apu, 34, true, -5000, 0x80, STREAM + 0x48000u, stereo_a); // (11 kHz: half the rate)
    g_ab_quiet = 0;
    // (the buffers in the 256 KB the page table maps)
    voice(apu, 40, FMT_S16 | FMT_LOOP, 0, 1000, 20000, -700, VOL(0x80, 0x200), 0xFFFFFFFFu);
    voice(apu, 41, FMT_S16 | FMT_STEREO | FMT_LOOP, 0xA000u, 0, 9000, 0, VOL(0x100, 0x100),
          0xFFFFFFFFu);
    voice(apu, 42, FMT_S16, 0x13000u, 0, 9000, -1000, VOL(0x300, 0x40), 0xFFFFFFFFu);
    voice(apu, 43, FMT_U8 | FMT_LOOP, 0x18000u, 300, 15000, 900, VOL(0x180, 0x180), 0xFFFFFFFFu);
    voice(apu, 44, FMT_ADPCM | FMT_LOOP, 0x1C000u, 64, 64u * 300u - 1u, -3000, VOL(0x40, 0x400),
          0xFFFFFFFFu);
    voice(apu, 45, FMT_ADPCM | FMT_STEREO, 0x1F000u, 0, 64u * 120u - 1u, 2000, VOL(0x200, 0x90),
          0xFFFFFFFFu);
    // 16-bit loops of silence (as Halo leaves two playing), one silent for half its loop
    for (uint32_t lin = 0x30000u; lin < 0x38000u; lin++) {
        *lin_ptr(lin) = 0;
    }
    voice(apu, 46, FMT_S16 | FMT_LOOP, 0x30000u, 0, 0x2FFFu, -4096, VOL(0x100, 0x100), 0xFFFFFFFFu);
    voice(apu, 47, FMT_S16 | FMT_LOOP, 0x2E000u, 0x100u, 0x1FFFu, -1500, VOL(0x80, 0x180),
          0xFFFFFFFFu);
    voice(apu, 48, FMT_S16 | FMT_STEREO | FMT_LOOP, 0x34000u, 0, 0xFFFu, 0, VOL(0x100, 0x100),
          0xFFFFFFFFu);
    for (uint32_t v = 40; v <= 48; v++) {
        play(apu, v, 0);
    }
    static const uint32_t streams[5][2] = {{30, 0x40}, {31, 0x50}, {32, 0x60}, {33, 0x70}, {34, 0x80}};
    static int16_t out[24u * 64u];
    for (uint32_t made = 0, run = 0; made < W3_FRAMES; run++) {
        // the guest between runs: a moved voice now and then, the streams' played lists again
        r = r * 1103515245u + 12345u;
        if ((r >> 16) % 3u == 0) {
            const uint32_t v = (r >> 20) % 2u ? 30u + (r >> 22) % 4u : 40u + (r >> 22) % 9u;
            m(apu, 0x2F8, v);
            m(apu, 0x360, VOL(0x40u + (r >> 8) % 0x300u, 0x60u + (r >> 4) % 0x200u));
            if ((r >> 24) & 1u) {
                m(apu, 0x37C, (uint32_t)(uint16_t)(int16_t)((int32_t)((r >> 3) % 6000u) - 3500) << 16);
            }
        }
        for (uint32_t s = 0; s < 5u; s++) {
            for (uint32_t which = 0; which < 2u; which++) {
                if (notifier(streams[s][0], which) != 0) {
                    g_mem[NOTE + (2u + streams[s][0] * 4u + which) * 16u + 15u] = 0;
                    m(apu, 0x2F8, streams[s][0]);
                    m(apu, which ? 0x35C : 0x320,
                      which ? (streams[s][1] + 2u) << 8 | 1u : streams[s][1] << 8 | 2u);
                }
            }
        }
        if (g_w3_segw && (run & 1u) == 0) {
            m(apu, 0x190, 0x1F0);
            m(apu, 0x600, 0);
        }
        r = r * 1103515245u + 12345u;
        uint32_t want = 1u + (r >> 16) % 24u;
        want = want < W3_FRAMES - made ? want : W3_FRAMES - made;
        const uint32_t n = wl_xbox_apu_run(apu, want, out);
        ab_mix(&g_w3_hash, n);
        if (g_w3_heard) {
            memcpy(&g_w3_out[g_w3_exact ? 0 : 1][made * 64u], out, n * 64u * sizeof out[0]);
        } else if (!frame_hook) {
            for (uint32_t i = 0; i < n * 64u; i++) {
                ab_mix(&g_w3_hash, (uint16_t)out[i]);
            }
            const int32_t *bins = wl_xbox_apu_mixbins(apu);
            for (uint32_t i = 0; i < 32u * 32u; i++) {
                ab_mix(&g_w3_hash, (uint32_t)bins[i]);
            }
        }
        for (uint32_t v = 30; v <= 48; v++) {
            ab_mix(&g_w3_hash, rec32(v, 0x58));
            ab_mix(&g_w3_hash, rec32(v, 0x54));
        }
        if (n < want) {
            // an interrupt: the guest's handler takes the voices that ended out of the 2D list (as
            // DirectSound does for the one a trap names) and lets the front end run again
            uint32_t *link = NULL, v = wl_xbox_apu_read(apu, 0x2054, 4) & 0xFFFFu;
            while (v != 0xFFFFu) {
                uint8_t *rec = g_mem + VPV + v * 0x80u;
                const uint32_t word = wl_rd_le32(rec + 0x7C), next = word & 0xFFFFu;
                if ((wl_rd_le32(rec + 0x54) & 0x00200000u) == 0) {
                    if (link == NULL) {
                        w32(apu, 0x2054, next);
                    } else {
                        uint8_t *prev = (uint8_t *)link;
                        wl_wr_le32(prev, (wl_rd_le32(prev) & 0xFFFF0000u) | next);
                    }
                } else {
                    link = (uint32_t *)(void *)(rec + 0x7C);
                }
                v = next;
            }
            w32(apu, 0x1100, 0x00);
            w32(apu, 0x1000, 0xFFFFFFFFu);
        }
        made += n;
    }
    WlXboxApuStats st;
    wl_xbox_apu_stats(apu, &st);
    ab_mix(&g_w3_hash, (uint32_t)st.frames);
    ab_mix(&g_w3_hash, (uint32_t)st.voice_frames);
    ab_mix(&g_w3_hash, st.voices_max);
    ab_mix(&g_w3_hash, st.notifies);
    ab_mix(&g_w3_hash, st.voices_ended);
    ab_mix(&g_w3_hash, st.traps);
    ab_mix(&g_w3_hash, st.stream_lists);
    if (!g_w3_heard) {
        ab_mix(&g_w3_hash, st.clipped);
    }
    ab_mix(&g_w3_hash, wl_xbox_apu_read(apu, 0x200C, 4)); // the sample counter
    *windowed = g_w3_heard ? st.half_voice_frames : st.window_frames;
    g_w3_quarter = st.quarter_voice_frames;
    wl_xbox_apu_destroy(apu);
    return g_w3_hash;
}

TEST random_voices_play_the_same_with_and_without_apu3old(void) {
    for (int hook = 0; hook < 2; hook++) {
        uint64_t old_w = 0, new_w = 0;
        const uint32_t old_h = w3_voices(true, hook != 0, &old_w);
        const uint32_t new_h = w3_voices(false, hook != 0, &new_w);
        ASSERT_EQ_FMT(old_h, new_h, "%08x");
        ASSERT_EQ(0u, (unsigned)old_w);
        ASSERT(new_w > 300u); // (the frames at once were made: most of the 1200)
    }
    PASS();
}

// ---- d3d8/fps-apuapprox: the half-rate mix against the exact one -------------------------------

// The same random voices, the mix exact and not: what the guest sees (the runs' lengths, every
// voice's position and state words, the notifications, traps and ends, the sample counter) the same
// to the bit; the output's even samples the same (the exact path's sums), the odd ones close.
TEST the_half_rate_mix_keeps_what_the_guest_sees_and_the_even_samples(void) {
    g_w3_heard = true;
    for (int hook = 0; hook < 2; hook++) {
        uint64_t half_x = 0, half_a = 0;
        g_w3_exact = true;
        const uint32_t exact_h = w3_voices(false, hook != 0, &half_x);
        g_w3_exact = false;
        const uint32_t approx_h = w3_voices(false, hook != 0, &half_a);
        g_w3_exact = true;
        ASSERT_EQ_FMT(exact_h, approx_h, "%08x");
        ASSERT_EQ(0u, (unsigned)half_x);
        ASSERT(half_a > 300u); // (the half-rate voices were made so)
        double sig = 0, err = 0;
        uint32_t odd_diff = 0;
        for (uint32_t i = 0; i < W3_FRAMES * 64u; i++) {
            const int32_t x = g_w3_out[0][i], d = g_w3_out[1][i] - x;
            if ((i / 2u) % 2u == 0) {
                ASSERT_EQ(0, d); // an even sample of either side
            } else {
                odd_diff += d != 0;
            }
            sig += (double)x * x;
            err += (double)d * d;
        }
        ASSERT(odd_diff > 0u);        // (the approximation ran)
        ASSERT(err * 800.0 < sig);    // within -29 dB on these random (white) sources
    }
    g_w3_heard = false;
    PASS();
}

// ---- d3d8/fps-apuapprox2: the frames at once with moved voices against apuapprox2old -------------

// The same random voices (their gains and pitches moved between runs) with segment table writes
// between runs, the mix exact: the bins, the output, the runs' lengths, the voices' records and the
// counts the same with WlXboxApuConfig.approx2_old and without, the frames at once more without.
TEST moved_voices_play_the_same_with_and_without_apuapprox2old(void) {
    g_w3_segw = true;
    for (int hook = 0; hook < 2; hook++) {
        uint64_t old_w = 0, new_w = 0;
        g_w3_approx2_old = true;
        const uint32_t old_h = w3_voices(false, hook != 0, &old_w);
        g_w3_approx2_old = false;
        const uint32_t new_h = w3_voices(false, hook != 0, &new_w);
        ASSERT_EQ_FMT(old_h, new_h, "%08x");
        ASSERT(new_w > old_w + old_w / 8u); // (moved voices and segment writes stop them no more)
    }
    g_w3_segw = false;
    PASS();
}

// ---- d3d8/fps-apuapprox3: its cuts against apuapprox3old ----------------------------------------

// The same random voices (silent 16-bit loops among them, gains and pitches moved between runs,
// segment table writes): the mix exact, the bins, the output, the runs' lengths, the voices' records
// and the counts the same with WlXboxApuConfig.approx3_old and without; the mix not exact (the
// moved voices at half the rate too), what the guest sees the same and the output close.
TEST voices_play_the_same_with_and_without_apuapprox3old(void) {
    g_w3_segw = true;
    for (int hook = 0; hook < 2; hook++) {
        uint64_t old_w = 0, new_w = 0;
        g_w3_approx3_old = true;
        const uint32_t old_h = w3_voices(false, hook != 0, &old_w);
        g_w3_approx3_old = false;
        const uint32_t new_h = w3_voices(false, hook != 0, &new_w);
        ASSERT_EQ_FMT(old_h, new_h, "%08x");
        ASSERT_EQ((unsigned)old_w, (unsigned)new_w);
    }
    g_w3_heard = true;
    g_w3_exact = false;
    for (int hook = 0; hook < 2; hook++) {
        uint64_t half_old = 0, half_new = 0;
        g_w3_approx3_old = true;
        const uint32_t old_h = w3_voices(false, hook != 0, &half_old);
        memcpy(g_w3_out[0], g_w3_out[1], sizeof g_w3_out[0]);
        g_w3_approx3_old = false;
        const uint32_t new_h = w3_voices(false, hook != 0, &half_new);
        ASSERT_EQ_FMT(old_h, new_h, "%08x");
        ASSERT(half_new > half_old); // (the moved voices at half the rate too)
        double sig = 0, err = 0;
        for (uint32_t i = 0; i < W3_FRAMES * 64u; i++) {
            const int32_t x = g_w3_out[0][i], d = g_w3_out[1][i] - x;
            sig += (double)x * x;
            err += (double)d * d;
        }
        ASSERT(err > 0);              // (the approximation ran)
        ASSERT(err * 1000.0 < sig);   // within -30 dB on these random (white) sources
    }
    g_w3_exact = true;
    g_w3_heard = false;
    g_w3_approx3_old = false;
    g_w3_segw = false;
    PASS();
}

// ---- d3d8/fps-apu4: its cuts against apu4old ----------------------------------------------------

// The same random voices, three streams 25 dB down and one at 12 kHz: the mix exact, the bins, the
// output, the runs' lengths, the voices' records and the counts the same with
// WlXboxApuConfig.apu4_old and without (a window's output mixed in one pass); the mix not exact,
// what the guest sees the same, voice frames at a quarter of the rate (none with apu4_old) and the
// output close.
TEST voices_play_the_same_with_and_without_apu4old(void) {
    g_w3_quiet = true;
    g_w3_segw = true;
    for (int hook = 0; hook < 2; hook++) {
        uint64_t old_w = 0, new_w = 0;
        g_w3_apu4_old = true;
        const uint32_t old_h = w3_voices(false, hook != 0, &old_w);
        g_w3_apu4_old = false;
        const uint32_t new_h = w3_voices(false, hook != 0, &new_w);
        ASSERT_EQ_FMT(old_h, new_h, "%08x");
        ASSERT_EQ((unsigned)old_w, (unsigned)new_w);
        ASSERT(new_w > 300u);
    }
    g_w3_heard = true;
    g_w3_exact = false;
    for (int hook = 0; hook < 2; hook++) {
        uint64_t half_old = 0, half_new = 0;
        g_w3_apu4_old = true;
        const uint32_t old_h = w3_voices(false, hook != 0, &half_old);
        const uint64_t quarter_old = g_w3_quarter;
        memcpy(g_w3_out[0], g_w3_out[1], sizeof g_w3_out[0]);
        g_w3_apu4_old = false;
        const uint32_t new_h = w3_voices(false, hook != 0, &half_new);
        ASSERT_EQ_FMT(old_h, new_h, "%08x");
        ASSERT_EQ(0u, (unsigned)quarter_old);
        ASSERT(g_w3_quarter > 300u); // (the quiet and the 12 kHz voices at a quarter of the rate)
        ASSERT(half_new > half_old); // (the quiet one at the whole rate at half of it)
        double sig = 0, err = 0;
        for (uint32_t i = 0; i < W3_FRAMES * 64u; i++) {
            const int32_t x = g_w3_out[0][i], d = g_w3_out[1][i] - x;
            sig += (double)x * x;
            err += (double)d * d;
        }
        ASSERT(err > 0);           // (the approximation ran)
        ASSERT(err * 400.0 < sig); // within -26 dB on these random (white) sources (-31 here)
    }
    g_w3_exact = true;
    g_w3_heard = false;
    g_w3_apu4_old = false;
    g_w3_quiet = false;
    g_w3_segw = false;
    PASS();
}

SUITE(xboxapu_suite) {
    RUN_TEST(pcm16_at_unity_pitch_reaches_its_bins_exactly);
    RUN_TEST(volume_is_sixtyfourths_of_a_decibel);
    RUN_TEST(formats_8_24_32_bit_and_stereo);
    RUN_TEST(pitch_halves_and_doubles_the_rate);
    RUN_TEST(a_loop_wraps_to_its_start_and_a_one_shot_ends);
    RUN_TEST(an_idle_voice_traps_the_front_end_until_the_guest_answers);
    RUN_TEST(adpcm_voices_play_64_samples_a_block);
    RUN_TEST(a_stream_plays_its_lists_in_turn_and_waits_for_more);
    RUN_TEST(the_amplitude_envelope_attacks_holds_decays_and_releases);
    RUN_TEST(a_multipass_voice_replays_a_bin);
    RUN_TEST(unread_bins_are_not_made_and_the_output_is_the_same);
    RUN_TEST(the_gp_command_word_is_taken_and_the_fence_lands);
    RUN_TEST(a_3d_voice_reaches_the_hrtf_submixes);
    RUN_TEST(the_ac97_bus_master_runs_its_descriptors);
    RUN_TEST(a_voice_whose_words_hold_adds_what_it_added_last_frame);
    RUN_TEST(the_output_queue_goes_deeper_when_dry_and_back_when_calm);
    RUN_TEST(a_deeper_queue_rides_out_the_ticks_held_off);
    RUN_TEST(a_guarded_run_makes_the_frames_a_plain_run_makes);
    RUN_TEST(a_guarded_run_waits_for_its_records_and_plays_silence_for_missing_samples);
    RUN_TEST(a_starved_stream_is_a_gap_when_data_comes_and_a_tail_when_it_stops);
    RUN_TEST(a_trapped_front_end_waits_for_the_isr_and_a_fed_stream_does_not);
    RUN_TEST(the_pages_ahead_are_those_the_next_frames_read);
    RUN_TEST(a_trapped_front_end_runs_on_with_run_trapped);
    RUN_TEST(a_started_voice_is_marked_for_its_first_pages);
    RUN_TEST(the_pages_kept_ahead_leave_no_guarded_read_missed);
    RUN_TEST(adpcm_streams_play_the_same_with_and_without_apu2old);
    RUN_TEST(random_voices_play_the_same_with_and_without_apu3old);
    RUN_TEST(moved_voices_play_the_same_with_and_without_apuapprox2old);
    RUN_TEST(the_half_rate_mix_keeps_what_the_guest_sees_and_the_even_samples);
    RUN_TEST(voices_play_the_same_with_and_without_apuapprox3old);
    RUN_TEST(voices_play_the_same_with_and_without_apu4old);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(xboxapu_suite);
    GREATEST_MAIN_END();
}
