// SPDX-License-Identifier: MIT
// The APU's voice processor (apu.h): once a frame (32 samples at 48 kHz) it walks the 2D, 3D and
// multipass voice lists in guest memory, steps each active voice's two envelopes, fetches its
// samples (8-, 16-, 24- and 32-bit PCM through the buffer page table or a stream's segments, Xbox
// ADPCM through wl/audio's IMA step), resamples them by the voice's pitch (linear interpolation)
// and adds them to its eight target mixbins at their volumes. Integer only, so the output is the
// same on every host. A clean implementation from the facts listed in apu_regs.h; the envelope
// curves follow xboxdevwiki's description (linear attack, the decay law given there, an
// exponential release to -60 dB).
//
// Made to cost little on the Wii's Broadway: ADPCM decodes a block at a time through one table;
// the voice's gains are worked out again only when its volumes or envelope change; the frame's
// samples of a voice wait (in the APU) to be added to its bins, and each bin's additions are made
// together, up to eight voices per pass over the bin, before a multipass voice reads a bin and at
// the frame's end; a bin starts the frame at 0 by its first write setting it. Every sum is an
// integer one, so the order of the additions changes nothing: the bins and the output are the
// same as a voice-by-voice mix's, bit for bit (xbox/tests/apu/bench_xboxapu.c checks a scene's).
// One approximation, off with WlXboxApuConfig.exact: in the frames made at once, the voices at
// 24 kHz or below are mixed at half the rate (HALF_STEP, win_half_out).
#include <stdlib.h>
#include <string.h>

#include "xbox/apu/apu_internal.h"

// ---- Fixed-point helpers -----------------------------------------------------------------------

// 65536 * 2^(-i/64), i = 0..64
static const uint16_t k_exp2_neg[65] = {
    65535, 64830, 64132, 63441, 62757, 62081, 61413, 60751, 60097, 59449, 58809, 58176, 57549,
    56929, 56316, 55709, 55109, 54515, 53928, 53347, 52773, 52204, 51642, 51085, 50535, 49991,
    49452, 48920, 48393, 47871, 47356, 46846, 46341, 45842, 45348, 44859, 44376, 43898, 43425,
    42958, 42495, 42037, 41584, 41136, 40693, 40255, 39821, 39392, 38968, 38548, 38133, 37722,
    37316, 36914, 36516, 36123, 35734, 35349, 34968, 34591, 34219, 33850, 33486, 33125, 32768};

// 2^(-x / 65536) in Q16 (x >= 0); 65536 for x = 0.
static uint32_t exp2_neg_q16(uint32_t x) {
    if (x == 0) {
        return 65536u;
    }
    const uint32_t ip = x >> 16;
    if (ip >= 17u) {
        return 0;
    }
    const uint32_t f = x & 0xFFFFu, i = f >> 10, rem = f & 0x3FFu;
    const uint32_t a = i == 0 ? 65536u : k_exp2_neg[i], b = k_exp2_neg[i + 1u];
    return (a - (((a - b) * rem) >> 10)) >> ip;
}

// The resampling step for a pitch p (4096 per octave, 0 = 48 kHz): 2^(p / 4096) in Q16, kept
// between 1/256 and 16.
static uint32_t pitch_step(int32_t p) {
    if (p > 4 * 4096) {
        p = 4 * 4096;
    }
    if (p < -8 * 4096) {
        p = -8 * 4096;
    }
    // 2^(p/4096) = 2^(ceil) * 2^(-(ceil*4096 - p)/4096)
    const int32_t up = (p + 4095) >> 12;                 // ceil(p / 4096)
    const uint32_t neg = (uint32_t)(up * 4096 - p) << 4; // Q16 octaves below 2^up
    const uint32_t m = exp2_neg_q16(neg);                // Q16, 32768..65536
    return up >= 0 ? m << up : m >> -up;
}

// A volume (12 bits, 1/64 dB of attenuation; 0xFFF silent) as a Q16 gain.
static uint32_t volume_gain(uint32_t vol) {
    vol &= 0xFFFu;
    return vol == 0xFFFu ? 0u : exp2_neg_q16((vol * 174165u) >> 10); // log2(10) / 1280 per step
}

// ---- Envelopes ---------------------------------------------------------------------------------

// Steps one of a voice's envelopes by a frame and returns its value, Q16 (0..65536). amp: the
// amplitude envelope (EA), else the pitch/filter one (EF). Stage, count and level live in the
// voice's record, as the hardware keeps them.
static uint32_t envelope_step(WlXboxApu *apu, uint8_t *rec, uint32_t v, bool amp, bool *off) {
    uint32_t state = wl_rd_le32(rec + WL_APU_V_STATE);
    uint32_t ecnt = wl_rd_le32(rec + WL_APU_V_ECNT);
    const uint32_t lvl_off = amp ? WL_APU_V_CBO : WL_APU_V_EBO;
    uint32_t lvl_word = wl_rd_le32(rec + lvl_off);
    uint32_t stage = amp ? state >> 28 : (state >> 24) & 0xFu;
    uint32_t count = amp ? ecnt & 0xFFFFu : ecnt >> 16;
    uint32_t level = lvl_word >> 24;
    // the stage's rates and levels, read where a stage needs them
    const uint8_t *cfg0 = rec + (amp ? WL_APU_V_ENV0 : WL_APU_V_ENV1);
    const uint8_t *cfga = rec + (amp ? WL_APU_V_ENVA : WL_APU_V_ENVF);
#define ENV_ATTACK ((wl_rd_le32(cfg0) & 0xFFFu) * 16u)
#define ENV_HOLD (((wl_rd_le32(cfga) >> 12) & 0xFFFu) * 16u)
#define ENV_DECAY ((wl_rd_le32(cfga) & 0xFFFu) * 16u)
#define ENV_SUSTAIN (wl_rd_le32(cfga) >> 24)
#define ENV_RELEASE ((wl_rd_le32(rec + (amp ? WL_APU_V_LFO_ENV : WL_APU_V_MISC)) & 0xFFFu) * 16u)
    uint32_t value = 0; // Q16
    switch (stage) {
    case WL_APU_ENV_OFF:
        level = 255;
        value = 65536u;
        count = 0;
        break;
    case WL_APU_ENV_DELAY:
        level = 0;
        if (count == 0) {
            stage = WL_APU_ENV_ATTACK;
        } else {
            count--;
        }
        break;
    case WL_APU_ENV_ATTACK: { // linear from 0 to full over 16 x the rate in frames
        const uint32_t attack = ENV_ATTACK;
        if (attack == 0 || count >= attack) {
            value = 65536u;
            level = 255;
            stage = WL_APU_ENV_HOLD;
            count = ENV_HOLD;
        } else {
            value = ((count << 15) / attack) << 1; // 32-bit: count < 2^16
            level = (count * 255u) / attack;
            count++;
        }
        break;
    }
    case WL_APU_ENV_HOLD:
        level = 255;
        value = 65536u;
        if (count == 0) {
            stage = WL_APU_ENV_DECAY;
            count = ENV_DECAY;
        } else {
            count--;
        }
        break;
    case WL_APU_ENV_DECAY: {
        // 255 * 0.99988799 ^ ((16 rate - count) * 4096 / rate): log2(0.99988799) * 4096 = -0.66193
        const uint32_t decay = ENV_DECAY, sustain = ENV_SUSTAIN;
        const uint32_t sus = (sustain << 16) / 255u;
        if (decay == 0 || count == 0) {
            value = sus;
            level = sustain;
            stage = WL_APU_ENV_SUSTAIN;
            count = 0;
            break;
        }
        const uint32_t n = decay - count;
        value = exp2_neg_q16((n * 43380u) / (decay / 16u)); // n < 2^16: no overflow
        if (value <= sus) {
            value = sus;
            level = sustain;
            stage = WL_APU_ENV_SUSTAIN;
            count = 0;
        } else {
            level = (value * 255u) >> 16;
            count--;
        }
        break;
    }
    case WL_APU_ENV_SUSTAIN:
        level = ENV_SUSTAIN;
        value = (level << 16) / 255u;
        count = 0;
        break;
    case WL_APU_ENV_RELEASE: {
        // from the level the release started at, e^(-6.91 x) over 16 x the rate (to -60 dB):
        // 6.91 / ln 2 = 9.969 octaves
        const uint32_t release = ENV_RELEASE;
        if (release == 0 || count == 0) {
            stage = WL_APU_ENV_FORCE_RELEASE;
            count = 0;
        } else {
            const uint32_t x = ((release - count) * 40833u) / (release / 16u); // 653330 / 16
            value = (exp2_neg_q16(x) * level) / 255u;
            count--;
        }
        break;
    }
    default: // forced release: the amplitude envelope ends the voice
        if (amp) {
            *off = true;
        }
        break;
    }
#undef ENV_ATTACK
#undef ENV_HOLD
#undef ENV_DECAY
#undef ENV_SUSTAIN
#undef ENV_RELEASE
    if (amp) {
        state = (state & 0x0FFFFFFFu) | stage << 28;
        ecnt = (ecnt & 0xFFFF0000u) | (count & 0xFFFFu);
    } else {
        state = (state & 0xF0FFFFFFu) | (stage & 0xFu) << 24;
        ecnt = (ecnt & 0x0000FFFFu) | count << 16;
    }
    wl_wr_le32(rec + WL_APU_V_STATE, state);
    wl_wr_le32(rec + WL_APU_V_ECNT, ecnt);
    wl_wr_le32(rec + lvl_off, (lvl_word & 0x00FFFFFFu) | (level & 0xFFu) << 24);
    (void)apu;
    (void)v;
    return value;
}

// The same, the stage that is off (most voices' envelopes) at once: full level, count 0.
static inline uint32_t envelope(WlXboxApu *apu, uint8_t *rec, uint32_t v, bool amp, bool *off) {
    const uint32_t state = wl_rd_le32(rec + WL_APU_V_STATE);
    if ((amp ? state >> 28 : (state >> 24) & 0xFu) != WL_APU_ENV_OFF) {
        return envelope_step(apu, rec, v, amp, off);
    }
    // (the words are written where this changes them: mostly it does not)
    const uint32_t ecnt = wl_rd_le32(rec + WL_APU_V_ECNT), count = amp ? 0x0000FFFFu : 0xFFFF0000u;
    if (ecnt & count) {
        wl_wr_le32(rec + WL_APU_V_ECNT, ecnt & ~count);
    }
    uint8_t *level = rec + (amp ? WL_APU_V_CBO : WL_APU_V_EBO) + 3u; // the word's top byte
    if (*level != 0xFFu) {
        *level = 0xFFu;
    }
    return 65536u;
}

// ---- Sample fetch ------------------------------------------------------------------------------

enum { FETCH_OK = 0, FETCH_END, FETCH_STARVE };

// Copies n bytes at `linear` in the buffer page table's space (VPSGEADDR: 4 KB pages, an 8-byte
// entry each, word 0 the page's guest-physical address).
static bool sge_read(WlXboxApu *apu, uint32_t linear, uint8_t *dst, uint32_t n) {
    const uint32_t table = wl_apu_reg(apu, WL_APU_VPSGEADDR);
    while (n > 0) {
        const uint32_t in_page = 4096u - (linear & 0xFFFu);
        const uint32_t take = n < in_page ? n : in_page;
        const uint32_t page = wl_apu_rd32(apu, table + (linear >> 12) * 8u) & 0xFFFFF000u;
        const uint8_t *src = page != 0 ? wl_apu_mem(apu, page + (linear & 0xFFFu), take) : NULL;
        if (src == NULL) {
            return false;
        }
        memcpy(dst, src, take);
        dst += take;
        linear += take;
        n -= take;
    }
    return true;
}

// One PCM sample of a container (1, 2 or 4 bytes) as a 16-bit value.
static int32_t pcm16(const uint8_t *p, uint32_t container, uint32_t sample) {
    switch (container) {
    case 0:
        return sample == 0 ? ((int32_t)p[0] - 128) << 8 : (int32_t)(int8_t)p[0] * 256;
    case 1:
        return (int16_t)wl_rd_le16(p);
    default: {
        const uint32_t w = wl_rd_le32(p);
        if (sample == 2) {
            return (int32_t)(w << 8) >> 16; // 24 bits in the low three bytes
        }
        if (sample == 3) {
            return (int32_t)w >> 16;
        }
        return (int16_t)w;
    }
    }
}

// IMA's step as one table lookup: for each step index and nibble, the signed difference it adds
// (as wl_ima_step makes it: step / 8 + step for bit 2 + step / 2 for bit 1 + step / 4 for bit 0,
// each term truncated, negated for bit 3; but in 16 bits, as this model has always kept it) and
// the row of the next step index (clamped to 0..88).
typedef struct ImaEntry {
    int32_t diff;
    const struct ImaEntry *row; // the next step index's row (16 entries)
} ImaEntry;
static ImaEntry k_ima[89][16];

void wl_apu_vp_init(void) {
    for (uint32_t i = 0; i < 89u; i++) {
        const int32_t step = wl_ima_step_table[i];
        for (uint32_t n = 0; n < 16u; n++) {
            // in 16 bits: at the top step indices a difference above 32767 wraps (where
            // wl_ima_step's does not)
            const int32_t diff = (int16_t)((step >> 3) + ((n & 4u) ? step : 0) +
                                           ((n & 2u) ? step >> 1 : 0) + ((n & 1u) ? step >> 2 : 0));
            int32_t next = (int32_t)i + wl_ima_index_table[n & 7u];
            next = next < 0 ? 0 : next > 88 ? 88 : next;
            k_ima[i][n].row = k_ima[next];
            k_ima[i][n].diff = (n & 8u) ? -diff : diff;
        }
    }
}

// One nibble (bits sh..sh+3 of word): the row gives its entry, the entry the difference and the
// next row; the prediction clamps to 16 bits. A prediction that still fits 16 bits (nearly all) is
// told by one sign extension.
#define IMA_NIBBLE(word, sh, out)                                                                  \
    do {                                                                                           \
        const ImaEntry *e_ = row + (((word) >> (sh)) & 15u);                                       \
        const int32_t p_ = pred + e_->diff;                                                        \
        const int16_t s_ = (int16_t)p_;                                                            \
        row = e_->row;                                                                             \
        if (__builtin_expect(s_ != p_, 0)) {                                                       \
            pred = p_ > 0 ? 32767 : -32768;                                                        \
            (out) = (int16_t)pred;                                                                 \
        } else {                                                                                   \
            pred = p_;                                                                             \
            (out) = s_;                                                                            \
        }                                                                                          \
    } while (0)
// The same in fewer instructions (not with apu2old): the row moved to the entry (its difference
// read with the move: one update-form load), the prediction stored after the clamp in either case.
#define IMA_NIBBLE2(word, sh, out)                                                                 \
    do {                                                                                           \
        row = (const ImaEntry *)(const void *)((const uint8_t *)row +                              \
                                               (((word) >> (sh)) & 15u) * sizeof(ImaEntry));       \
        int32_t p_ = pred + row->diff;                                                             \
        row = row->row;                                                                            \
        if (__builtin_expect((int16_t)p_ != p_, 0)) {                                              \
            p_ = p_ > 0 ? 32767 : -32768;                                                          \
        }                                                                                          \
        pred = p_;                                                                                 \
        (out) = (int16_t)p_;                                                                       \
    } while (0)
// The same as it was first written (the switch `plain`): the clamp's two compares.
#define IMA_NIBBLE_PLAIN(word, sh, out)                                                            \
    do {                                                                                           \
        const ImaEntry *e_ = row + (((word) >> (sh)) & 15u);                                       \
        pred += e_->diff;                                                                          \
        pred = pred > 32767 ? 32767 : pred < -32768 ? -32768 : pred;                               \
        row = e_->row;                                                                             \
        (out) = (int16_t)pred;                                                                     \
    } while (0)

#define ADPCM_BLOCK(name, NIB)                                                                     \
    static void name(const uint8_t *blk, uint32_t channels, int16_t *pcm) {                        \
        for (uint32_t ch = 0; ch < channels; ch++) {                                               \
            WlImaState st;                                                                         \
            int32_t pred = wl_xbox_adpcm_header(blk, ch, &st);                                     \
            const ImaEntry *row = k_ima[st.index];                                                 \
            pcm[ch] = (int16_t)pred;                                                               \
            int16_t *o = pcm + channels + ch; /* sample 1 on */                                    \
            const uint32_t c = channels;      /* 1 or 2: o[k * c] */                               \
            const uint8_t *q = blk + 4u * channels + 4u * ch;                                      \
            for (uint32_t g = 0; g < 7u; g++) { /* groups of 8 nibbles: 4 bytes of a channel */   \
                const uint32_t word = wl_rd_le32(q); /* nibble k at bits 4k */                    \
                NIB(word, 0, o[0]);                                                                \
                NIB(word, 4, o[c]);                                                                \
                NIB(word, 8, o[2u * c]);                                                           \
                NIB(word, 12, o[3u * c]);                                                          \
                NIB(word, 16, o[4u * c]);                                                          \
                NIB(word, 20, o[5u * c]);                                                          \
                NIB(word, 24, o[6u * c]);                                                          \
                NIB(word, 28, o[7u * c]);                                                          \
                o += 8u * c;                                                                       \
                q += 4u * channels;                                                                \
            }                                                                                      \
            const uint32_t word = wl_rd_le32(q); /* the last group: 7 (the 64th is not played) */ \
            NIB(word, 0, o[0]);                                                                    \
            NIB(word, 4, o[c]);                                                                    \
            NIB(word, 8, o[2u * c]);                                                               \
            NIB(word, 12, o[3u * c]);                                                              \
            NIB(word, 16, o[4u * c]);                                                              \
            NIB(word, 20, o[5u * c]);                                                              \
            NIB(word, 24, o[6u * c]);                                                              \
        }                                                                                          \
    }
ADPCM_BLOCK(adpcm_block, IMA_NIBBLE)
ADPCM_BLOCK(adpcm_block_plain, IMA_NIBBLE_PLAIN)
#if defined(__PPC__) && !defined(__PPC64__) && !defined(__powerpc64__) && defined(__GNUC__)
// The Wii's (and ppc-be's): a group of a channel's nibbles in the processor's own instructions, 8
// a nibble where the compiler takes 10 (the entry's difference read by the load that moves to the
// entry, lwzux; the clamp off the common path), the same samples bit for bit (the ppc-be tests).
_Static_assert(sizeof(ImaEntry) == 8u, "IMA entries of 8 bytes (the rotate's shift)");
#define IMA_ASM_NIB(rot, off)                                                                      \
    "rlwinm %[t],%[w]," #rot ",25,28\n\t"                                                          \
    "lwzux %[d],%[row],%[t]\n\t"                                                                  \
    "lwz %[row],4(%[row])\n\t"                                                                    \
    "add %[p],%[p],%[d]\n\t"                                                                      \
    "extsh %[t],%[p]\n\t"                                                                         \
    "cmpw %[t],%[p]\n\t"                                                                          \
    "beq+ 1f\n\t"                                                                                 \
    "srawi %[t],%[p],31\n\t"                                                                      \
    "xori %[p],%[t],0x7FFF\n"                                                                     \
    "1:\n\t"                                                                                      \
    "sth %[p]," #off "(%[o])\n\t"
#define IMA_ASM_OPS                                                                                \
    : [p] "+r"(pred), [row] "+b"(row), [t] "=&b"(t), [d] "=&r"(d)                                 \
    : [w] "r"(word), [o] "b"(o)                                                                    \
    : "cr0", "memory"
static void adpcm_block2(const uint8_t *blk, uint32_t channels, int16_t *pcm) {
    for (uint32_t ch = 0; ch < channels; ch++) {
        WlImaState st;
        int32_t pred = wl_xbox_adpcm_header(blk, ch, &st);
        const ImaEntry *row = k_ima[st.index];
        pcm[ch] = (int16_t)pred;
        int16_t *o = pcm + channels + ch; // sample 1 on
        const uint8_t *q = blk + 4u * channels + 4u * ch;
        uint32_t t, d;
        if (channels == 1u) {
            for (uint32_t g = 0; g < 7u; g++, o += 8, q += 4) {
                const uint32_t word = wl_rd_le32(q);
                __asm__ volatile(IMA_ASM_NIB(3, 0) IMA_ASM_NIB(31, 2) IMA_ASM_NIB(27, 4) IMA_ASM_NIB(23, 6)
                            IMA_ASM_NIB(19, 8) IMA_ASM_NIB(15, 10) IMA_ASM_NIB(11, 12)
                                IMA_ASM_NIB(7, 14) IMA_ASM_OPS);
            }
            const uint32_t word = wl_rd_le32(q);
            __asm__ volatile(IMA_ASM_NIB(3, 0) IMA_ASM_NIB(31, 2) IMA_ASM_NIB(27, 4) IMA_ASM_NIB(23, 6)
                        IMA_ASM_NIB(19, 8) IMA_ASM_NIB(15, 10) IMA_ASM_NIB(11, 12) IMA_ASM_OPS);
        } else {
            for (uint32_t g = 0; g < 7u; g++, o += 16, q += 8) {
                const uint32_t word = wl_rd_le32(q);
                __asm__ volatile(IMA_ASM_NIB(3, 0) IMA_ASM_NIB(31, 4) IMA_ASM_NIB(27, 8) IMA_ASM_NIB(23, 12)
                            IMA_ASM_NIB(19, 16) IMA_ASM_NIB(15, 20) IMA_ASM_NIB(11, 24)
                                IMA_ASM_NIB(7, 28) IMA_ASM_OPS);
            }
            const uint32_t word = wl_rd_le32(q);
            __asm__ volatile(IMA_ASM_NIB(3, 0) IMA_ASM_NIB(31, 4) IMA_ASM_NIB(27, 8) IMA_ASM_NIB(23, 12)
                        IMA_ASM_NIB(19, 16) IMA_ASM_NIB(15, 20) IMA_ASM_NIB(11, 24) IMA_ASM_OPS);
        }
    }
}
#undef IMA_ASM_NIB
#undef IMA_ASM_OPS
#else
ADPCM_BLOCK(adpcm_block2, IMA_NIBBLE2)
#endif
#undef ADPCM_BLOCK

// Sample `idx` of an Xbox ADPCM block sequence starting at `start` (in the buffer's page space, or
// guest-physical for a stream segment), 64 samples a block. The voice keeps the block it decoded
// last.
static bool adpcm_sample(WlXboxApu *apu, WlApuVoice *vs, bool phys, uint32_t start, uint32_t idx,
                         uint32_t channels, int32_t out[2]) {
    const uint32_t bytes = WL_XBOX_ADPCM_BLOCK * channels;
    const uint32_t blk = start + (idx / WL_XBOX_ADPCM_BLOCK_SAMPLES) * bytes;
    const uint32_t j = idx % WL_XBOX_ADPCM_BLOCK_SAMPLES;
    if (vs->blk_next == 0xFFu || vs->blk_addr != blk || j < vs->blk_from) {
        uint8_t tmp[2u * WL_XBOX_ADPCM_BLOCK];
        const uint8_t *src = NULL;
        if (phys) {
            src = wl_apu_mem(apu, blk, bytes);
        } else if (sge_read(apu, blk, tmp, bytes)) {
            src = tmp;
        }
        if (src == NULL) {
            vs->blk_next = 0xFFu;
            out[0] = out[1] = 0;
            return false;
        }
        if (apu->cfg.plain) {
            adpcm_block_plain(src, channels, vs->blk_pcm);
        } else if (apu->cfg.old2) {
            adpcm_block(src, channels, vs->blk_pcm);
        } else {
            adpcm_block2(src, channels, vs->blk_pcm);
        }
        vs->blk_addr = blk;
        vs->blk_next = 0;
        vs->blk_from = 0;
    }
    out[0] = vs->blk_pcm[j * channels];
    out[1] = vs->blk_pcm[j * channels + channels - 1u];
    return true;
}

// A frame's worth of format facts about a voice.
typedef struct {
    uint32_t fmt;
    uint32_t channels;
    bool loop, stream, persist;
    uint32_t base, lbo, ebo; // buffer: byte offset, loop start, last sample
} VoiceFormat;

static int fetch_buffer(WlXboxApu *apu, WlApuVoice *vs, const VoiceFormat *f, int32_t out[2],
                        uint32_t *at) {
    if (vs->rd > f->ebo) {
        if (!f->loop) {
            return FETCH_END;
        }
        vs->rd = f->lbo <= f->ebo ? f->lbo : 0;
    }
    const uint32_t idx = vs->rd++;
    *at = idx;
    const uint32_t container = WL_APU_FMT_CONTAINER(f->fmt);
    if (container == WL_APU_CONTAINER_ADPCM) {
        if (adpcm_sample(apu, vs, false, f->base, idx, f->channels, out)) {
            // the rest of the block, up to the buffer's end
            const uint32_t j = idx % WL_XBOX_ADPCM_BLOCK_SAMPLES,
                           block_left = WL_XBOX_ADPCM_BLOCK_SAMPLES - 1u - j;
            vs->run = (const uint8_t *)&vs->blk_pcm[(j + 1u) * f->channels];
            vs->run_left = block_left < f->ebo - idx ? block_left : f->ebo - idx;
            vs->run_host = true;
        }
        return FETCH_OK;
    }
    const uint32_t size = container == 0 ? 1u : container == 1 ? 2u : 4u;
    const uint32_t bytes = size * f->channels;
    const uint32_t lin = f->base + idx * bytes;
    const uint8_t *p;
    uint8_t b[8];
    if (vs->page != NULL && vs->page_key == lin >> 12 && vs->page_gen == apu->sge_gen &&
        (lin & 0xFFFu) + bytes <= 4096u) {
        p = vs->page + (lin & 0xFFFu); // the page the last samples came from
    } else if ((lin & 0xFFFu) + bytes <= 4096u) {
        const uint32_t table = wl_apu_reg(apu, WL_APU_VPSGEADDR);
        const uint32_t page = wl_apu_rd32(apu, table + (lin >> 12) * 8u) & 0xFFFFF000u;
        vs->page = page != 0 ? wl_apu_mem(apu, page, 4096u) : NULL;
        vs->page_key = lin >> 12;
        vs->page_gen = apu->sge_gen;
        if (vs->page == NULL) {
            out[0] = out[1] = 0;
            return FETCH_OK;
        }
        p = vs->page + (lin & 0xFFFu);
    } else { // a sample frame across two pages
        if (!sge_read(apu, lin, b, bytes)) {
            out[0] = out[1] = 0;
            return FETCH_OK;
        }
        p = b;
    }
    const uint32_t sample = WL_APU_FMT_SAMPLE(f->fmt);
    out[0] = pcm16(p, container, sample);
    out[1] = f->channels == 2 ? pcm16(p + size, container, sample) : out[0];
    if (container == 1 && p != b) { // 16-bit: the rest of the page, up to the buffer's end
        const uint32_t page_left = (4096u - (lin & 0xFFFu)) / bytes - 1u;
        vs->run = p + bytes;
        vs->run_left = page_left < f->ebo - idx ? page_left : f->ebo - idx;
        vs->run_host = false;
    }
    return FETCH_OK;
}

// A stream voice plays its segment lists A and B in turn: each list is `count` entries of the
// segment table (VPSSLADDR) from its base; each entry a guest-physical address and a length in
// samples. A list played to its end is notified (notifier 0 for A, 1 for B) and the other list
// follows; the guest gives the finished one new segments meanwhile.
// The stream voice's segment (table entry index) read again, as fetch_stream reads it.
static void seg_load(WlXboxApu *apu, WlApuVoice *vs, uint32_t table, uint32_t index) {
    const uint32_t entry = table + index * 8u, word = wl_apu_rd32(apu, entry + 4u);
    vs->seg_entry = index;
    vs->seg_gen = apu->sge_gen;
    vs->seg_addr = wl_apu_rd32(apu, entry);
    vs->seg_len = WL_APU_SEG_SAMPLES(word);
    vs->seg_container = WL_APU_SEG_CONTAINER(word);
    vs->seg_data = NULL;
}

static int fetch_stream(WlXboxApu *apu, uint32_t v, WlApuVoice *vs, const VoiceFormat *f,
                        int32_t out[2], uint32_t *at) {
    const uint32_t table = wl_apu_reg(apu, WL_APU_VPSSLADDR);
    for (uint32_t guard = 0; guard < 64u; guard++) {
        const uint32_t count = vs->ssl_count[vs->ssl];
        if (count == 0 || table == 0) {
            return FETCH_STARVE;
        }
        const uint32_t index = vs->ssl_base[vs->ssl] + vs->seg;
        if (vs->seg_entry != index || vs->seg_gen != apu->sge_gen) {
            seg_load(apu, vs, table, index);
        }
        if (vs->seg_addr != 0 && vs->rd < vs->seg_len) {
            const uint32_t idx = vs->rd++;
            *at = idx;
            const uint32_t container = vs->seg_container;
            const uint32_t seg_left = vs->seg_len - 1u - idx;
            if (container == WL_APU_CONTAINER_ADPCM) {
                if (adpcm_sample(apu, vs, true, vs->seg_addr, idx, f->channels, out)) {
                    const uint32_t j = idx % WL_XBOX_ADPCM_BLOCK_SAMPLES,
                                   block_left = WL_XBOX_ADPCM_BLOCK_SAMPLES - 1u - j;
                    vs->run = (const uint8_t *)&vs->blk_pcm[(j + 1u) * f->channels];
                    vs->run_left = block_left < seg_left ? block_left : seg_left;
                    vs->run_host = true;
                }
                return FETCH_OK;
            }
            const uint32_t size = container == 0 ? 1u : container == 1 ? 2u : 4u;
            if (vs->seg_data == NULL) {
                vs->seg_data = wl_apu_mem(apu, vs->seg_addr, vs->seg_len * size * f->channels);
                if (vs->seg_data == NULL) {
                    out[0] = out[1] = 0;
                    return FETCH_OK;
                }
            }
            const uint8_t *p = vs->seg_data + idx * size * f->channels;
            const uint32_t sample = WL_APU_FMT_SAMPLE(f->fmt);
            out[0] = pcm16(p, container, sample);
            out[1] = f->channels == 2 ? pcm16(p + size, container, sample) : out[0];
            if (container == 1) { // 16-bit: the rest of the segment
                vs->run = p + size * f->channels;
                vs->run_left = seg_left;
                vs->run_host = false;
            }
            return FETCH_OK;
        }
        // the segment is played: the next one, or the other list
        vs->rd = 0;
        vs->seg++;
        if (vs->seg >= count) {
            const uint32_t done = vs->ssl;
            vs->ssl_count[done] = 0; // played: it needs new segments before it plays again
            vs->ssl ^= 1u;
            vs->seg = 0;
            apu->stats.stream_lists++;
            if (vs->list_at != 0) {
                apu->stats.stream_list_spans++;
                apu->stats.stream_list_frames += apu->stats.frames + 1u - vs->list_at;
            }
            vs->list_at = apu->stats.frames + 1u;
            vs->refill_owed = true;
            wl_apu_notify_voice(apu, v, done);
            apu->list_notified = true; // the guest's ISR refills it before the next frame
        }
    }
    return FETCH_STARVE;
}

static int fetch(WlXboxApu *apu, uint32_t v, WlApuVoice *vs, const VoiceFormat *f, int32_t out[2],
                 uint32_t *at) {
    return f->stream ? fetch_stream(apu, v, vs, f, out, at) : fetch_buffer(apu, vs, f, out, at);
}

// Takes the next `take` samples of the voice's run (take <= run_left) into l (and r for a stereo
// voice), moving its position on; returns the OR of the samples.
static inline __attribute__((always_inline)) int32_t run_take(WlApuVoice *vs, uint32_t ch,
                                                              int32_t *restrict l,
                                                              int32_t *restrict r, uint32_t take) {
    const uint8_t *p = vs->run;
    int32_t o = 0;
    if (vs->run_host) {
        const int16_t *h = (const int16_t *)(const void *)p;
        if (ch == 2) {
            for (uint32_t j = 0; j < take; j++) {
                const int32_t a = h[2u * j], b = h[2u * j + 1u];
                l[j] = a;
                r[j] = b;
                o |= a | b;
            }
        } else {
            for (uint32_t j = 0; j < take; j++) {
                const int32_t a = h[j];
                l[j] = a;
                o |= a;
            }
        }
    } else if (ch == 2) {
        for (uint32_t j = 0; j < take; j++) {
            const int32_t a = (int16_t)wl_rd_le16(p + 4u * j);
            const int32_t b = (int16_t)wl_rd_le16(p + 4u * j + 2u);
            l[j] = a;
            r[j] = b;
            o |= a | b;
        }
    } else {
        for (uint32_t j = 0; j < take; j++) {
            const int32_t a = (int16_t)wl_rd_le16(p + 2u * j);
            l[j] = a;
            o |= a;
        }
    }
    vs->pos_prev = take >= 2u ? vs->rd + take - 2u : vs->pos1;
    vs->run = p + 2u * ch * take;
    vs->run_left -= take;
    vs->rd += take;
    vs->pos1 = vs->rd - 1u;
    return o;
}

// Fills up to n samples after s1 into l (and r for a stereo voice): runs are copied in tight loops,
// anything else goes through fetch. Stops early at a buffer's end or where a stream has no data
// (vs->ending / vs->starving). Keeps pos1 (the last sample's position) and pos_prev (the one
// before it). *any gets the OR of the samples written.
static uint32_t fill(WlXboxApu *apu, uint32_t v, WlApuVoice *vs, const VoiceFormat *f, int32_t *l,
                     int32_t *r, uint32_t n, int32_t *any) {
    const uint32_t ch = f->channels;
    uint32_t k = 0;
    int32_t o = 0;
    while (k < n) {
        if (vs->run_left != 0) { // within a page, a segment or a decoded block: no lookups
            const uint32_t take = n - k < vs->run_left ? n - k : vs->run_left;
            o |= run_take(vs, ch, l + k, r + k, take);
            k += take;
            continue;
        }
        int32_t s[2];
        uint32_t at = vs->pos1;
        const int st = fetch(apu, v, vs, f, s, &at);
        if (st != FETCH_OK) {
            vs->ending = st == FETCH_END;
            vs->starving = st == FETCH_STARVE;
            break;
        }
        l[k] = s[0];
        r[k] = s[1];
        o |= s[0] | s[1];
        vs->pos_prev = vs->pos1;
        vs->pos1 = at;
        k++;
    }
    *any |= o;
    return k;
}

#define SRC_MAX WL_APU_SRC_MAX

// A frame's 32 samples zeroed (inline: the C library's call costs more than this).
static inline void frame_zero(int32_t *d) {
    for (uint32_t i = 0; i < WL_XBOX_APU_FRAME; i += 4u) {
        d[i] = d[i + 1u] = d[i + 2u] = d[i + 3u] = 0;
    }
}

// A voice's frame waiting to be mixed holds its samples x 4 (FRAME_ONE): a sample s at a gain g
// (Q15, 0..32768) adds (s x g) >> 15 to a bin, which is the high word of the 64-bit product
// (4 s) x (g << 15) (the same floor of s g / 2^15: s g 2^17 / 2^32). One multiply-high on the
// Wii's processor where the product and the shift took two instructions.
#define FRAME_ONE 4
#define GAIN_HIGH(g) ((int32_t)(g) << 15)
static inline int32_t mul_high(int32_t a, int32_t b) {
    return (int32_t)(((int64_t)a * b) >> 32);
}

static inline void frame_copy4(int32_t *restrict d, const int32_t *restrict s) {
    for (uint32_t i = 0; i < WL_XBOX_APU_FRAME; i += 4u) {
        d[i] = s[i] * FRAME_ONE;
        d[i + 1u] = s[i + 1u] * FRAME_ONE;
        d[i + 2u] = s[i + 2u] * FRAME_ONE;
        d[i + 3u] = s[i + 3u] * FRAME_ONE;
    }
}

// A voice's source samples for a frame (voice_samples) and how they become its 32 samples
// (interpolate).
typedef struct {
    int32_t *bl, *br; // the source samples (b[0] is s0, b[1] s1); br is bl for a mono voice
    bool sound;       // there are samples (else the frame is silence)
    uint32_t frac;    // Q16 position of the first sample between b[0] and b[1]
    uint32_t step;    // Q16 source samples a sample
    uint32_t valid;   // b[valid] is the first sample that is not there
    uint32_t adv;     // samples s0 moves on by
    int32_t any;      // nonzero when a source sample the frame reads may be nonzero (sound)
} VoiceSource;

// The frame's source samples of a voice: they are fetched (b[0] is s0, b[1] s1) and the voice's
// state moves on by the frame (s0, s1, frac, the position). Returns false when the voice ended in
// this frame (its samples after the end are silence): a buffer without a loop played to its end,
// or a stream that is not persistent out of data. A persistent stream out of data plays silence
// and goes on once the guest gives it segments. interpolate makes the frame's samples of them,
// at its pitch; it reads b[0..adv + 1] (past `valid`: silence).
static inline __attribute__((always_inline)) bool voice_samples(WlXboxApu *apu, uint32_t v, WlApuVoice *vs, const VoiceFormat *f,
                          VoiceSource *src) {
    const bool keep_waiting = !f->stream || f->persist;
    int32_t *bl = src->bl;
    int32_t *br = f->channels == 2 ? src->br : bl; // a mono voice's right is its left
    src->br = br;
    src->sound = false;
    int32_t unused = 0, any = 0;
    if (!vs->primed) {
        vs->ending = vs->starving = vs->stalled = false;
        vs->run_left = 0;
        uint32_t at = vs->rd;
        const int r = fetch(apu, v, vs, f, vs->s0, &at);
        if (r != FETCH_OK) {
            apu->stats.stream_starved += r == FETCH_STARVE;
            apu->stats.stream_unprimed += r == FETCH_STARVE;
            return r == FETCH_STARVE && keep_waiting;
        }
        vs->pos = vs->pos1 = at;
        vs->frac = 0;
        vs->primed = true;
        if (fill(apu, v, vs, f, bl, br, 1, &unused) == 1) {
            vs->s1[0] = bl[0];
            vs->s1[1] = br[0];
        } else {
            vs->s1[0] = vs->s1[1] = 0;
        }
    } else if (vs->stalled || vs->starving) {
        // waiting where a stream's data ran out: a segment list may have come
        vs->starving = false;
        if (fill(apu, v, vs, f, bl, br, 1, &unused) != 1) {
            if (vs->stalled) {
                apu->stats.stream_starved++;
                return keep_waiting;
            }
        } else {
            if (vs->stalled) { // from the silence it played to the new data
                vs->s0[0] = vs->s0[1] = 0;
                vs->frac = 0;
                vs->stalled = false;
                wl_apu_stall_end(apu, vs, true);
            }
            vs->s1[0] = bl[0];
            vs->s1[1] = br[0];
        }
    }
    const uint32_t step = vs->step;
    const uint32_t end = vs->frac + step * WL_XBOX_APU_FRAME; // Q16 from s0
    const uint32_t adv = end >> 16;                           // samples s0 moves on by
    bl[0] = vs->s0[0];
    br[0] = vs->s0[1];
    bl[1] = vs->s1[0];
    br[1] = vs->s1[1];
    uint32_t valid = 2; // b[valid] is the first sample that is not there (a buffer's end, no data)
    if (vs->ending || vs->starving) {
        valid = 1;
    } else if (adv > 0) {
        if (vs->run_left >= adv && !apu->cfg.plain) {
            // the frame's samples are all in the run (the most): taken here, without fill's loop
            any = run_take(vs, f->channels, bl + 2, br + 2, adv);
            valid = 2u + adv;
        } else {
            valid = 2u + fill(apu, v, vs, f, bl + 2, br + 2, adv, &any);
        }
    }
    for (uint32_t i = valid; i < adv + 2u && i < SRC_MAX; i++) {
        bl[i] = br[i] = 0; // silence after the end, as the last sample's partner
    }
    // whether any source sample the frame reads (b[0..adv + 1]) is nonzero: when none is, the
    // frame's samples are all 0 and nothing is mixed
    src->any = any | bl[0] | bl[1] | br[0] | br[1];
    src->sound = true;
    src->frac = vs->frac;
    src->step = step;
    src->valid = valid;
    src->adv = adv;
    // the frame's last sample reads b[k], k = (frac + 31 step) >> 16: past the last sample there
    // is, the samples stop there
    const bool stopped = (vs->frac + step * (WL_XBOX_APU_FRAME - 1u)) >> 16 >= valid;
    if (stopped || adv >= valid) {
        // s0 has gone past the last sample there is
        if (vs->ending || !vs->starving) {
            return false;
        }
        vs->stalled = true;
        if (vs->stall_at == 0) {
            vs->stall_at = apu->stats.frames + 1u;
        }
        vs->s0[0] = vs->s0[1] = 0;
        vs->frac = 0;
        return keep_waiting;
    }
    vs->s0[0] = bl[adv];
    vs->s0[1] = br[adv];
    vs->s1[0] = bl[adv + 1u];
    vs->s1[1] = br[adv + 1u];
    vs->frac = end & 0xFFFFu;
    if (adv > 0) {
        vs->pos = adv + 1u < valid ? vs->pos_prev : vs->pos1;
    }
    return true;
}

// The samples of one channel for a frame whose source samples are all there (b[k] and
// b[k + 1] for every k the frame reads): out[i] the sample at p + i step (Q16 from b[0]), x FRAME_ONE.
static __attribute__((noinline)) void interp_whole(int32_t *restrict out, const int32_t *restrict b, uint32_t p,
                         uint32_t step) {
    const int32_t *const b1 = b + 1;
#define INTERP1(o, q)                                                                              \
    do {                                                                                           \
        const uint32_t k_ = (q) >> 16;                                                             \
        const int32_t a_ = b[k_];                                                                  \
        (o) = (a_ + (((b1[k_] - a_) * (int32_t)(((q) & 0xFFFFu) >> 1)) >> 15)) * FRAME_ONE;     \
    } while (0)
    for (uint32_t i = 0; i < WL_XBOX_APU_FRAME; i += 4u) {
        const uint32_t p1 = p + step, p2 = p1 + step, p3 = p2 + step;
        INTERP1(out[i], p);
        INTERP1(out[i + 1u], p1);
        INTERP1(out[i + 2u], p2);
        INTERP1(out[i + 3u], p3);
        p = p3 + step;
    }
#undef INTERP1
}

// The same from 16-bit source samples (a decoded ADPCM block's, read where they are); returns the
// OR of the samples made (0: the frame is silence).
static __attribute__((noinline)) int32_t interp_whole16(int32_t *restrict out,
                                                        const int16_t *restrict b, uint32_t p,
                                                        uint32_t step) {
    const int16_t *const b1 = b + 1;
    int32_t any = 0;
#define INTERP1(o, q)                                                                              \
    do {                                                                                           \
        const uint32_t k_ = (q) >> 16;                                                             \
        const int32_t a_ = b[k_];                                                                  \
        const int32_t v_ = (a_ + (((b1[k_] - a_) * (int32_t)(((q) & 0xFFFFu) >> 1)) >> 15));       \
        any |= v_;                                                                                 \
        (o) = v_ * FRAME_ONE;                                                                      \
    } while (0)
    for (uint32_t i = 0; i < WL_XBOX_APU_FRAME; i += 4u) {
        const uint32_t p1 = p + step, p2 = p1 + step, p3 = p2 + step;
        INTERP1(out[i], p);
        INTERP1(out[i + 1u], p1);
        INTERP1(out[i + 2u], p2);
        INTERP1(out[i + 3u], p3);
        p = p3 + step;
    }
#undef INTERP1
    return any;
}

// The same from a stereo voice's 16-bit source samples, interleaved (b[2k] left, b[2k + 1] right):
// both channels at once; returns the OR of the samples made.
static __attribute__((noinline)) int32_t interp_whole16s(int32_t *restrict out0,
                                                         int32_t *restrict out1,
                                                         const int16_t *restrict b, uint32_t p,
                                                         uint32_t step) {
    const int16_t *const b2 = b + 2;
    int32_t any = 0;
    for (uint32_t i = 0; i < WL_XBOX_APU_FRAME; i += 2u) {
        const uint32_t q = p + step;
        const uint32_t k0 = (p >> 16) * 2u, k1 = (q >> 16) * 2u;
        const int32_t t0 = (int32_t)((p & 0xFFFFu) >> 1), t1 = (int32_t)((q & 0xFFFFu) >> 1);
        const int32_t a0 = b[k0], c0 = b[k0 + 1u], a1 = b[k1], c1 = b[k1 + 1u];
        const int32_t l0 = a0 + (((b2[k0] - a0) * t0) >> 15);
        const int32_t r0 = c0 + (((b2[k0 + 1u] - c0) * t0) >> 15);
        const int32_t l1 = a1 + (((b2[k1] - a1) * t1) >> 15);
        const int32_t r1 = c1 + (((b2[k1 + 1u] - c1) * t1) >> 15);
        any |= l0 | r0 | l1 | r1;
        out0[i] = l0 * FRAME_ONE;
        out1[i] = r0 * FRAME_ONE;
        out0[i + 1u] = l1 * FRAME_ONE;
        out1[i + 1u] = r1 * FRAME_ONE;
        p = q + step;
    }
    return any;
}

// The same for both channels of a stereo voice at once (l and r: its source samples).
static __attribute__((noinline)) void interp_whole2(int32_t *restrict out0, int32_t *restrict out1,
                                                    const int32_t *restrict l,
                                                    const int32_t *restrict r, uint32_t p,
                                                    uint32_t step) {
    const int32_t *const l1 = l + 1, *const r1 = r + 1;
    for (uint32_t i = 0; i < WL_XBOX_APU_FRAME; i += 2u) {
        const uint32_t q = p + step;
        const uint32_t k0 = p >> 16, k1 = q >> 16;
        const int32_t t0 = (int32_t)((p & 0xFFFFu) >> 1), t1 = (int32_t)((q & 0xFFFFu) >> 1);
        const int32_t a0 = l[k0], c0 = r[k0], a1 = l[k1], c1 = r[k1];
        out0[i] = (a0 + (((l1[k0] - a0) * t0) >> 15)) * FRAME_ONE;
        out1[i] = (c0 + (((r1[k0] - c0) * t0) >> 15)) * FRAME_ONE;
        out0[i + 1u] = (a1 + (((l1[k1] - a1) * t1) >> 15)) * FRAME_ONE;
        out1[i + 1u] = (c1 + (((r1[k1] - c1) * t1) >> 15)) * FRAME_ONE;
        p = q + step;
    }
}

// The frame's 32 samples of each channel (out0, and out1 for a stereo voice; x FRAME_ONE):
// linear interpolation at the pitch (16-bit scale), 0 from where the source stopped (b[k] with
// k >= valid).
// whole: a frame the source does not stop in goes through interp_whole (not with apuold).
static inline __attribute__((always_inline)) void interpolate(const VoiceSource *src, uint32_t channels, int32_t *restrict out0,
                        int32_t *restrict out1, bool whole) {
    const uint32_t step = src->step;
    uint32_t p = src->frac;
    const int32_t *l = src->bl, *r = src->br;
    if (step == 65536u && p == 0) {
        // at 48 kHz on a sample boundary sample i is b[i] (past valid, b holds 0 up to b[33])
        frame_copy4(out0, l);
        if (channels == 2) {
            frame_copy4(out1, r);
        }
        return;
    }
    uint32_t n = WL_XBOX_APU_FRAME;
    if ((p + step * (WL_XBOX_APU_FRAME - 1u)) >> 16 < src->valid && whole) {
        // (b[valid..adv + 1] hold 0: the last sample's partner)
        if (channels == 2) {
            interp_whole2(out0, out1, l, r, p, step);
        } else {
            interp_whole(out0, l, p, step);
        }
        return;
    }
    if ((p + step * (WL_XBOX_APU_FRAME - 1u)) >> 16 >= src->valid) {
        n = 0; // the source stops in this frame: the samples before that, then silence
        for (uint32_t q = p; n < WL_XBOX_APU_FRAME && q >> 16 < src->valid; q += step) {
            n++;
        }
        for (uint32_t i = n; i < WL_XBOX_APU_FRAME; i++) {
            out0[i] = 0;
            if (channels == 2) {
                out1[i] = 0;
            }
        }
    }
    // b[k] and b[k + 1] as two arrays indexed by k (k = p >> 16; t = the fraction, Q15)
    const int32_t *l1 = l + 1, *r1 = r + 1;
#define INTERP(b, b1, k, t) (((b)[k] + ((((b1)[k] - (b)[k]) * (t)) >> 15)) * FRAME_ONE)
    uint32_t i = 0;
    if (channels == 2) {
        for (; i < n; i++, p += step) {
            const uint32_t k = p >> 16;
            const int32_t t = (int32_t)((p & 0xFFFFu) >> 1);
            out0[i] = INTERP(l, l1, k, t);
            out1[i] = INTERP(r, r1, k, t);
        }
        return;
    }
    for (; i + 4u <= n; i += 4u) {
        const uint32_t p1 = p + step, p2 = p1 + step, p3 = p2 + step;
        out0[i] = INTERP(l, l1, p >> 16, (int32_t)((p & 0xFFFFu) >> 1));
        out0[i + 1u] = INTERP(l, l1, p1 >> 16, (int32_t)((p1 & 0xFFFFu) >> 1));
        out0[i + 2u] = INTERP(l, l1, p2 >> 16, (int32_t)((p2 & 0xFFFFu) >> 1));
        out0[i + 3u] = INTERP(l, l1, p3 >> 16, (int32_t)((p3 & 0xFFFFu) >> 1));
        p = p3 + step;
    }
    for (; i < n; i++, p += step) {
        out0[i] = INTERP(l, l1, p >> 16, (int32_t)((p & 0xFFFFu) >> 1));
    }
#undef INTERP
}

// ---- Mixing ------------------------------------------------------------------------------------

// A gain that moves from g0 to g1 over the frame: bin[i] += (s[i] x g) >> 15 with g stepping
// (g1 - g0) / 32 (Q20 underneath; f: the frame, s x FRAME_ONE).
static void mix_ramp(int32_t *restrict bin, const int32_t *restrict f, int32_t g0, int32_t g1) {
    int32_t acc = g0 << 5;
    const int32_t d = g1 - g0;
    for (uint32_t i = 0; i < WL_XBOX_APU_FRAME; i++) {
        bin[i] += mul_high(f[i], GAIN_HIGH(acc >> 5));
        acc += d;
    }
}

// bin[i] (OP: = or +=) the sum over the additions e[k] of (s x g) >> 15 (e[k].frame: s x
// FRAME_ONE, e[k].gain: g << 15), for gains that hold over the frame: one, two, four or eight at a
// time, each bin sample written once.
typedef struct WlApuPend Pend;
#define TERM(k) mul_high(s##k[i], g##k)
#define TAKE(k) const int32_t *restrict s##k = e[k].frame, g##k = e[k].gain
#define FRAMES_1(name, OP)                                                                         \
    static inline void name(int32_t *restrict bin, const Pend *e) {                                \
        TAKE(0);                                                                                   \
        for (uint32_t i = 0; i < WL_XBOX_APU_FRAME; i += 2u) {                                     \
            bin[i] OP TERM(0);                                                                     \
            bin[i + 1u] OP mul_high(s0[i + 1u], g0);                                               \
        }                                                                                          \
    }
#define FRAMES_2(name, OP)                                                                         \
    static inline void name(int32_t *restrict bin, const Pend *e) {                                \
        TAKE(0);                                                                                   \
        TAKE(1);                                                                                   \
        for (uint32_t i = 0; i < WL_XBOX_APU_FRAME; i++) {                                         \
            bin[i] OP TERM(0) + TERM(1);                                                           \
        }                                                                                          \
    }
#define FRAMES_4(name, OP)                                                                         \
    static inline void name(int32_t *restrict bin, const Pend *e) {                                \
        TAKE(0);                                                                                   \
        TAKE(1);                                                                                   \
        TAKE(2);                                                                                   \
        TAKE(3);                                                                                   \
        for (uint32_t i = 0; i < WL_XBOX_APU_FRAME; i++) {                                         \
            bin[i] OP TERM(0) + TERM(1) + TERM(2) + TERM(3);                                       \
        }                                                                                          \
    }
#define FRAMES_8(name, OP)                                                                         \
    static inline void name(int32_t *restrict bin, const Pend *e) {                                \
        TAKE(0);                                                                                   \
        TAKE(1);                                                                                   \
        TAKE(2);                                                                                   \
        TAKE(3);                                                                                   \
        TAKE(4);                                                                                   \
        TAKE(5);                                                                                   \
        TAKE(6);                                                                                   \
        TAKE(7);                                                                                   \
        for (uint32_t i = 0; i < WL_XBOX_APU_FRAME; i++) {                                         \
            bin[i] OP TERM(0) + TERM(1) + TERM(2) + TERM(3) + TERM(4) + TERM(5) + TERM(6) +        \
                TERM(7);                                                                           \
        }                                                                                          \
    }
FRAMES_1(set_frames1, =)
FRAMES_1(add_frames1, +=)
FRAMES_2(set_frames2, =)
FRAMES_2(add_frames2, +=)
FRAMES_4(set_frames4, =)
FRAMES_4(add_frames4, +=)
FRAMES_8(set_frames8, =)
FRAMES_8(add_frames8, +=)
#undef TERM
#undef TAKE
#undef FRAMES_1
#undef FRAMES_2
#undef FRAMES_4
#undef FRAMES_8

// Bin b holds this frame's sum from now on (its memory may hold an older frame's: zeroed first).
static void bin_live(WlXboxApu *apu, uint32_t b) {
    if ((apu->mix_live & (1u << b)) == 0) {
        frame_zero(apu->mix[b]);
        apu->mix_live |= 1u << b;
        apu->mix_used |= 1u << b;
    }
}

// Makes bin b's waiting additions; the first into a bin not yet written this frame sets it.
static inline __attribute__((always_inline)) void flush_bin(WlXboxApu *apu, uint32_t b) {
    int32_t *bin = apu->mix[b];
    const Pend *e = apu->pend[b], *end = e + apu->pend_n[b];
    apu->pend_n[b] = 0;
    if ((apu->mix_live & (1u << b)) == 0) {
        apu->mix_live |= 1u << b;
        apu->mix_used |= 1u << b;
        const uint32_t n = (uint32_t)(end - e);
        if (n >= 8u) {
            set_frames8(bin, e);
            e += 8;
        } else if (n >= 4u) {
            set_frames4(bin, e);
            e += 4;
        } else if (n >= 2u) {
            set_frames2(bin, e);
            e += 2;
        } else if (n == 1u) {
            set_frames1(bin, e);
            e += 1;
        }
    }
    for (; end - e >= 8; e += 8) {
        add_frames8(bin, e);
    }
    if (end - e >= 4) {
        add_frames4(bin, e);
        e += 4;
    }
    if (end - e >= 2) {
        add_frames2(bin, e);
        e += 2;
    }
    if (e != end) {
        add_frames1(bin, e);
    }
}

// The same, out of line (a bin that is full).
static __attribute__((noinline)) void pend_flush_bin(WlXboxApu *apu, uint32_t b) {
    flush_bin(apu, b);
}

// Makes every waiting addition: before a multipass voice reads a bin, and at the frame's end
// (the bins in one call: the registers its loops take saved once).
static void pend_flush(WlXboxApu *apu) {
    if (apu->cfg.plain) {
        for (uint32_t bins = apu->pend_bins; bins != 0; bins &= bins - 1u) {
            pend_flush_bin(apu, (uint32_t)__builtin_ctz(bins));
        }
    } else {
        for (uint32_t bins = apu->pend_bins; bins != 0; bins &= bins - 1u) {
            flush_bin(apu, (uint32_t)__builtin_ctz(bins));
        }
    }
    apu->pend_bins = 0;
    apu->pend_frames = 0;
}

// The frame's last flush: the bins kept (bins_kept) made, the others' additions dropped (no one
// reads them: they stay 0). A multipass voice's flush before it reads its bin is pend_flush, whole.
static void pend_flush_end(WlXboxApu *apu) {
    for (uint32_t bins = apu->pend_bins & ~apu->bins_kept; bins != 0; bins &= bins - 1u) {
        apu->pend_n[__builtin_ctz(bins)] = 0;
    }
    apu->pend_bins &= apu->bins_kept;
    pend_flush(apu);
}

// Queues an addition of frame at gain (Q15, holding over the frame) to bin b.
static inline void pend_add(WlXboxApu *apu, uint32_t b, const int32_t *frame, uint32_t gain) {
    if (apu->pend_n[b] == WL_APU_PEND_ADDS) {
        pend_flush_bin(apu, b);
    }
    Pend *e = &apu->pend[b][apu->pend_n[b]++];
    e->frame = frame;
    e->gain = GAIN_HIGH(gain);
}

// Adds a voice's frame to its target bins: fr[t % channels] at gains[t] (Q15) into bins[t] for
// the targets in act (bit t). A gain that holds waits to be added with the bin's others; one that
// changed (from from[t]; NULL: none did) moves over the frame and is added now.
static void mix_targets(WlXboxApu *apu, int32_t *const fr[2], uint32_t channels,
                        const uint32_t bins[8], const uint16_t *from, const uint16_t gains[8],
                        uint32_t act) {
    uint32_t used = 0;
    if (from == NULL && !apu->cfg.plain) {
        // every gain holds (the most): each target's addition queued, with no ramp to look at
        const int32_t *const f0 = fr[0], *const f1 = fr[channels - 1u];
        for (; act != 0; act &= act - 1u) {
            const uint32_t t = (uint32_t)__builtin_ctz(act), bin = bins[t];
            uint32_t n = apu->pend_n[bin];
            if (__builtin_expect(n == WL_APU_PEND_ADDS, 0)) {
                pend_flush_bin(apu, bin);
                n = 0;
            }
            Pend *e = &apu->pend[bin][n];
            apu->pend_n[bin] = (uint8_t)(n + 1u);
            e->frame = (t & 1u) ? f1 : f0;
            e->gain = GAIN_HIGH(gains[t]);
            used |= 1u << bin;
        }
        apu->pend_bins |= used;
        return;
    }
    for (; act != 0; act &= act - 1u) { // the targets in act, lowest first
        const uint32_t t = (uint32_t)__builtin_ctz(act);
        const uint32_t g1 = gains[t], bin = bins[t];
        const int32_t *frame = fr[t & (channels - 1u)]; // t % channels (1 or 2)
        used |= 1u << bin;
        if (from != NULL && from[t] != g1) {
            bin_live(apu, bin);
            mix_ramp(apu->mix[bin], frame, from[t], (int32_t)g1);
        } else {
            pend_add(apu, bin, frame, g1);
        }
    }
    apu->pend_bins |= used;
}

// The voice's gains this frame, Q15, from its volume words (VOLA, VOLB, VOLC) and the amplitude
// envelope's value ea (Q16);
// worked out again only when they change.
static const uint16_t *voice_gains(WlApuVoice *vs, uint32_t va, uint32_t vb, uint32_t vc,
                                   uint32_t ea) {
    if (vs->vol_valid && vs->vol_key[0] == va && vs->vol_key[1] == vb && vs->vol_key[2] == vc &&
        vs->vol_key[3] == ea) {
        return vs->vol_gain;
    }
    const uint32_t vols[8] = {(va >> 4) & 0xFFFu,
                              va >> 20,
                              (vb >> 4) & 0xFFFu,
                              vb >> 20,
                              (vc >> 4) & 0xFFFu,
                              vc >> 20,
                              (va & 0xFu) | (vb & 0xFu) << 4 | (vc & 0xFu) << 8,
                              ((va >> 16) & 0xFu) | ((vb >> 16) & 0xFu) << 4 |
                                  ((vc >> 16) & 0xFu) << 8};
    vs->vol_act = 0;
    for (uint32_t t = 0; t < 8u; t++) {
        vs->vol_gain[t] = (uint16_t)(((volume_gain(vols[t]) >> 1) * (ea >> 1)) >> 15);
        vs->vol_act |= (uint8_t)((vs->vol_gain[t] != 0) << t);
    }
    vs->vol_key[0] = va;
    vs->vol_key[1] = vb;
    vs->vol_key[2] = vc;
    vs->vol_key[3] = ea;
    vs->vol_valid = true;
    return vs->vol_gain;
}

// The voice's additions while its gains hold (they held in this frame: vs->gain is gains), as
// mix_targets queues them, kept for the frames after this one with the words they came from.
static void plan_make(WlApuVoice *vs, const uint32_t key[7], uint32_t channels,
                      const uint32_t bins[8], const uint16_t gains[8], uint32_t act) {
    uint32_t n = 0, used = 0, loud = 0;
    for (; act != 0; act &= act - 1u) {
        const uint32_t t = (uint32_t)__builtin_ctz(act);
        vs->plan_bin[n] = (uint8_t)bins[t];
        vs->plan_ch[n] = (uint8_t)(t & (channels - 1u));
        vs->plan_gain[n] = GAIN_HIGH(gains[t]);
        loud = gains[t] > loud ? gains[t] : loud;
        used |= 1u << bins[t];
        n++;
    }
    vs->plan_n = (uint8_t)n;
    vs->plan_loud = (uint16_t)loud; // (gains: 0..32768)
    vs->plan_used = used;
    memcpy(vs->plan_key, key, sizeof vs->plan_key);
    vs->plan_valid = true;
}

// Queues the voice's additions as its plan holds them (f0, f1: its channels' frames).
static inline __attribute__((always_inline)) void plan_mix(WlXboxApu *apu, const WlApuVoice *vs, const int32_t *f0,
                            const int32_t *f1) {
    uint8_t *const pend_n = apu->pend_n;
    Pend(*const pend)[WL_APU_PEND_ADDS] = apu->pend;
    const uint8_t *const bins = vs->plan_bin, *const chs = vs->plan_ch;
    const int32_t *const gains = vs->plan_gain;
    for (uint32_t i = 0, n = vs->plan_n; i < n; i++) {
        const uint32_t bin = bins[i];
        uint32_t k = pend_n[bin];
        if (__builtin_expect(k == WL_APU_PEND_ADDS, 0)) {
            pend_flush_bin(apu, bin);
            k = 0;
        }
        pend_n[bin] = (uint8_t)(k + 1u);
        Pend *e = &pend[bin][k];
        e->frame = chs[i] ? f1 : f0;
        e->gain = gains[i];
    }
    apu->pend_bins |= vs->plan_used;
}

// ---- A voice's frame ---------------------------------------------------------------------------

// The steady frame of an ADPCM voice (mono or stereo, not with apu2old) whose s0 and s1 are the
// decoded block's samples just before its run (the most of Halo's): the frame's source samples read
// where they are, or, where the frame goes on into the stream segment's next block, s0, s1 and the
// block's rest with the next block's first samples (decoded here as fetch_stream would) in
// apu->cross. voice_samples' and fill's books kept as they keep them; with additions (plan_n) the
// frame's samples go to f0 (and f1), *any their OR (else 0). Returns false (and changes nothing) for
// any other frame: steady_frame's other paths take it.
static inline __attribute__((always_inline)) bool adpcm_steady(WlXboxApu *apu, WlApuVoice *vs,
                                                               bool stream, uint32_t c,
                                                               uint32_t frac, uint32_t step,
                                                               uint32_t adv, int32_t *f0,
                                                               int32_t *f1, int32_t *any) {
    const int16_t *const blk = vs->blk_pcm;
    const int16_t *const h = (const int16_t *)(const void *)vs->run;
    const uint32_t at = (uint32_t)(h - blk); // (run_host: the run is in blk_pcm)
    if (at < 2u * c || h[-2 * (int32_t)c] != vs->s0[0] || h[-(int32_t)c - 1] != vs->s0[1] ||
        h[-(int32_t)c] != vs->s1[0] || h[-1] != vs->s1[1]) {
        return false;
    }
    const uint32_t r = vs->run_left, rd = vs->rd;
    const int16_t *b = h - 2u * c;
    uint32_t run_left;
    const int16_t *run;
    if (r >= adv) {
        run = h + adv * c;
        run_left = r - adv;
    } else {
        // the frame goes on into the next block (one: adv - r <= 64), the run ending at the block's
        // end, within the stream's segment as fetch_stream finds it
        const uint32_t idx0 = rd + r; // the next block's first sample
        if (!stream || adv - r > WL_XBOX_ADPCM_BLOCK_SAMPLES ||
            at + r * c != WL_XBOX_ADPCM_BLOCK_SAMPLES * c ||
            (idx0 & (WL_XBOX_ADPCM_BLOCK_SAMPLES - 1u)) != 0 || vs->ssl_count[vs->ssl] == 0 ||
            vs->seg_entry != vs->ssl_base[vs->ssl] + vs->seg || vs->seg_gen != apu->sge_gen ||
            vs->seg_addr == 0 || vs->seg_container != WL_APU_CONTAINER_ADPCM ||
            rd + adv > vs->seg_len || wl_apu_reg(apu, WL_APU_VPSSLADDR) == 0 ||
            apu->cfg.phys_ptr == NULL) {
            return false;
        }
        const uint32_t bytes = WL_XBOX_ADPCM_BLOCK * c;
        const uint32_t next = vs->seg_addr + (idx0 / WL_XBOX_ADPCM_BLOCK_SAMPLES) * bytes;
        if (vs->blk_next == 0xFFu || next != vs->blk_addr + bytes) {
            return false;
        }
        const uint8_t *const src = apu->cfg.phys_ptr(apu->cfg.user, next, bytes);
        if (src == NULL) {
            return false; // (the general path asks again, and counts the miss)
        }
        int16_t *const x = apu->cross;
        const uint32_t head = (r + 2u) * c, tail = (adv - r) * c;
        for (uint32_t i = 0; i < head; i++) {
            x[i] = b[i];
        }
        adpcm_block2(src, c, vs->blk_pcm);
        for (uint32_t i = 0; i < tail; i++) {
            x[head + i] = blk[i];
        }
        vs->blk_addr = next;
        vs->blk_next = 0;
        vs->blk_from = 0;
        b = x;
        // fetch_stream's run after the block's first sample, less the samples the frame takes of it
        const uint32_t seg_left = vs->seg_len - 1u - idx0;
        const uint32_t first = seg_left < WL_XBOX_ADPCM_BLOCK_SAMPLES - 1u
                                   ? seg_left
                                   : WL_XBOX_ADPCM_BLOCK_SAMPLES - 1u;
        run = blk + tail;
        run_left = first - (adv - r - 1u);
    }
    vs->pos_prev = rd + adv - 2u; // (run_take's and fill's books)
    vs->run = (const uint8_t *)run;
    vs->run_left = run_left;
    vs->rd = rd + adv;
    vs->pos1 = rd + adv - 1u;
    vs->s0[0] = b[adv * c];
    vs->s0[1] = b[adv * c + c - 1u];
    vs->s1[0] = b[(adv + 1u) * c];
    vs->s1[1] = b[(adv + 1u) * c + c - 1u];
    vs->frac = (frac + step * WL_XBOX_APU_FRAME) & 0xFFFFu;
    vs->pos = vs->pos_prev;
    // (a frame that is all 0 adds nothing: dropped, as voice_frame drops a frame whose source
    // samples are all 0)
    *any = vs->plan_n == 0 ? 0
           : c == 2u       ? interp_whole16s(f0, f1, b, frac, step)
                           : interp_whole16(f0, b, frac, step);
    return true;
}

// A voice's frame in its steady state (nearly every voice frame of a title's level: Halo's) is
// the same as voice_frame's for it with nothing looked at twice: playing, not new, no envelope, not
// multipass, where the last frame left it (CBO), at the pitch it had and with the words of its plan
// (its gains held). steady_check says whether the voice is (f: its format); steady_frame makes the
// frame.
static inline __attribute__((always_inline)) bool steady_check_keyed(WlXboxApu *apu, uint32_t v,
                                                                     const uint8_t *rec,
                                                                     uint32_t list, VoiceFormat *fo,
                                                                     bool keyed) {
    const uint32_t state = wl_rd_le32(rec + WL_APU_V_STATE);
    const uint32_t fmt = wl_rd_le32(rec + WL_APU_V_FMT);
    const WlApuVoice *vs = &apu->voice[v];
    // envelopes off with their counts and levels as voice_frame leaves them (nothing to write),
    // neither paused nor new, not multipass, not moved by the guest
    if ((state & (0xFF000000u | WL_APU_STATE_PAUSED | WL_APU_STATE_NEW)) != 0 ||
        (fmt & WL_APU_FMT_MULTIPASS) != 0 || (keyed && !vs->plan_valid) ||
        wl_rd_le32(rec + WL_APU_V_CBO) != (0xFF000000u | vs->cbo_written) ||
        rec[WL_APU_V_EBO + 3u] != 0xFFu || wl_rd_le32(rec + WL_APU_V_ECNT) != 0) {
        return false;
    }
    const int32_t pitch = (int16_t)(wl_rd_le32(rec + WL_APU_V_PITCH_LINK) >> 16);
    const int32_t scale = (int8_t)(wl_rd_le32(rec + WL_APU_V_ENV0) >> 24);
    if (pitch + scale * 32 != vs->pitch_seen) { // (the pitch envelope's value: 1.0)
        return false;
    }
    uint32_t sub = 0xFFFFFFFFu;
    if (list == 1 && v < 64u) {
        memcpy(&sub, apu->hrtf_submix, sizeof sub);
    }
    const uint32_t *const pk = vs->plan_key;
    if (keyed &&
        ((pk[0] ^ wl_rd_le32(rec + WL_APU_V_VOLA)) | (pk[1] ^ wl_rd_le32(rec + WL_APU_V_VOLB)) |
         (pk[2] ^ wl_rd_le32(rec + WL_APU_V_VOLC)) | (pk[3] ^ 65536u) |
         (pk[4] ^ wl_rd_le32(rec + WL_APU_V_VBIN)) | (pk[5] ^ fmt) | (pk[6] ^ sub)) != 0) {
        return false;
    }
    VoiceFormat f;
    f.fmt = fmt;
    f.channels = (fmt & WL_APU_FMT_STEREO) ? 2u : 1u;
    f.loop = (fmt & WL_APU_FMT_LOOP) != 0;
    f.stream = (fmt & WL_APU_FMT_STREAM) != 0;
    f.persist = (fmt & WL_APU_FMT_PERSIST) != 0;
    if (!f.stream) {
        f.base = wl_rd_le32(rec + WL_APU_V_BASE) & 0x00FFFFFFu;
        f.lbo = wl_rd_le32(rec + WL_APU_V_LBO) & 0x00FFFFFFu;
        f.ebo = wl_rd_le32(rec + WL_APU_V_EBO) & 0x00FFFFFFu;
    } else {
        f.base = f.lbo = f.ebo = 0;
    }
    *fo = f;
    return true;
}

static inline __attribute__((always_inline)) bool steady_check(WlXboxApu *apu, uint32_t v,
                                                               const uint8_t *rec, uint32_t list,
                                                               VoiceFormat *fo) {
    return steady_check_keyed(apu, v, rec, list, fo, true);
}

// A steady voice's frame (steady_check): its state moved on by the frame and, when it has
// additions (plan_n), its channels' 32 samples (x FRAME_ONE) in f0 and f1 (f0 again for a mono
// voice). Returns nonzero when they were written (0: no additions, or a frame whose samples are
// all 0, which adds nothing); *ended: the voice ended in it.
static inline __attribute__((always_inline)) int32_t steady_frame(WlXboxApu *apu, uint32_t v,
                                                                  WlApuVoice *vs,
                                                                  const VoiceFormat *f,
                                                                  int32_t *f0, int32_t *f1,
                                                                  bool *ended) {
    const uint32_t ch = f->channels, step = vs->step, frac = vs->frac;
    const uint32_t end = frac + step * WL_XBOX_APU_FRAME, adv = end >> 16;
    const int16_t *const h = (const int16_t *)(const void *)vs->run; // (run_host: in blk_pcm)
    int32_t any = 0;
    if (!apu->cfg.old2 && vs->run_host && vs->primed && !(vs->stalled | vs->starving | vs->ending) &&
        adv >= 2u && adpcm_steady(apu, vs, f->stream, ch, frac, step, adv, f0, f1, &any)) {
        return any;
    }
    if (ch == 1u && vs->run_host && vs->primed && !(vs->stalled | vs->starving | vs->ending) &&
        adv >= 2u && vs->run_left >= adv && h - 2 >= vs->blk_pcm && h[-2] == vs->s0[0] &&
        h[-1] == vs->s1[0] && vs->s0[1] == vs->s0[0] && vs->s1[1] == vs->s1[0]) {
        // a mono ADPCM voice whose s0 and s1 are the decoded block's two samples before its run
        // (the most of Halo's): the frame's source samples read where they are, not copied
        const int16_t *const b = h - 2;
        vs->pos_prev = vs->rd + adv - 2u; // (run_take's books)
        vs->run = (const uint8_t *)(h + adv);
        vs->run_left -= adv;
        vs->rd += adv;
        vs->pos1 = vs->rd - 1u;
        vs->s0[0] = vs->s0[1] = b[adv];
        vs->s1[0] = vs->s1[1] = b[adv + 1u];
        vs->frac = end & 0xFFFFu;
        vs->pos = vs->pos_prev;
        // (a frame that is all 0, the source's samples all 0 or not, adds nothing: dropped, as
        // voice_frame drops a frame whose source samples are all 0)
        return vs->plan_n != 0 ? interp_whole16(f0, b, frac, step) : 0;
    }
    if (vs->primed && !(vs->stalled | vs->starving | vs->ending) && adv >= 2u &&
        vs->run_left >= adv) {
        // the frame's source samples all in the run (the most): voice_samples' and interpolate's
        // work for them, with no end or gap to look for
        int32_t *const bl = apu->src[0];
        int32_t *const br = ch == 2u ? apu->src[1] : bl;
        bl[0] = vs->s0[0];
        br[0] = vs->s0[1];
        bl[1] = vs->s1[0];
        br[1] = vs->s1[1];
        any = run_take(vs, ch, bl + 2, br + 2, adv) | bl[0] | bl[1] | br[0] | br[1];
        vs->s0[0] = bl[adv];
        vs->s0[1] = br[adv];
        vs->s1[0] = bl[adv + 1u];
        vs->s1[1] = br[adv + 1u];
        vs->frac = end & 0xFFFFu;
        vs->pos = vs->pos_prev;
        if (any == 0 || vs->plan_n == 0) {
            return 0;
        }
        if (step == 65536u && frac == 0) {
            frame_copy4(f0, bl);
            if (ch == 2u) {
                frame_copy4(f1, br);
            }
        } else if (ch == 2u) {
            interp_whole2(f0, f1, bl, br, frac, step);
        } else {
            interp_whole(f0, bl, frac, step);
        }
        return any;
    }
    VoiceSource src = {apu->src[0], apu->src[1], false, 0, 0, 0, 0, 0};
    *ended = !voice_samples(apu, v, vs, f, &src);
    apu->starving_now += f->stream && !*ended && (vs->starving || vs->stalled);
    if (src.sound && src.any != 0 && vs->plan_n != 0) {
        interpolate(&src, ch, f0, f1, true);
        return 1;
    }
    return 0;
}

// A steady voice's frame (steady_check said so) into this frame's additions, its position into
// its record. Returns false (and changes nothing) for any other voice, which voice_frame takes.
static bool voice_steady(WlXboxApu *apu, uint32_t v, uint8_t *rec, uint32_t list) {
    VoiceFormat f;
    if (!steady_check(apu, v, rec, list, &f)) {
        return false;
    }
    WlApuVoice *vs = &apu->voice[v];
    const uint32_t ch = f.channels;
    int32_t *f0 = NULL, *f1 = NULL;
    if (vs->plan_n != 0) {
        if (apu->pend_frames + ch > WL_APU_PEND_FRAMES) {
            pend_flush(apu);
        }
        f0 = apu->pend_frame[apu->pend_frames];
        f1 = ch == 2u ? apu->pend_frame[apu->pend_frames + 1u] : f0;
    }
    bool ended = false;
    if (steady_frame(apu, v, vs, &f, f0, f1, &ended) != 0) {
        apu->pend_frames += ch;
        plan_mix(apu, vs, f0, f1);
    }
    // the position the guest reads (DirectSound's GetCurrentPosition)
    const uint32_t pos = (ended && !f.stream ? f.ebo : vs->pos) & 0x00FFFFFFu;
    wl_wr_le32(rec + WL_APU_V_CBO, 0xFF000000u | pos);
    vs->cbo_written = pos;
    if (ended) {
        apu->stats.voices_ended++;
        wl_apu_voice_off(apu, v);
    }
    return true;
}

static void voice_frame(WlXboxApu *apu, uint32_t v, uint8_t *rec, uint32_t list) {
    uint32_t state = wl_rd_le32(rec + WL_APU_V_STATE);
    if (state & WL_APU_STATE_PAUSED) {
        return;
    }
    WlApuVoice *vs = &apu->voice[v];
    VoiceFormat f;
    f.fmt = wl_rd_le32(rec + WL_APU_V_FMT);
    f.channels = (f.fmt & WL_APU_FMT_STEREO) ? 2u : 1u;
    f.loop = (f.fmt & WL_APU_FMT_LOOP) != 0;
    f.stream = (f.fmt & WL_APU_FMT_STREAM) != 0;
    f.persist = (f.fmt & WL_APU_FMT_PERSIST) != 0;
    if (!f.stream || apu->cfg.plain) { // (a stream's samples come from its segments)
        f.base = wl_rd_le32(rec + WL_APU_V_BASE) & 0x00FFFFFFu;
        f.lbo = wl_rd_le32(rec + WL_APU_V_LBO) & 0x00FFFFFFu;
        f.ebo = wl_rd_le32(rec + WL_APU_V_EBO) & 0x00FFFFFFu;
    } else {
        f.base = f.lbo = f.ebo = 0;
    }

    // the guest moved the play position (VOICE_ON, SET_VOICE_BUF_CBO): start fetching there
    const uint32_t cbo = wl_rd_le32(rec + WL_APU_V_CBO) & 0x00FFFFFFu;
    if (cbo != vs->cbo_written) {
        vs->rd = cbo;
        vs->primed = false;
        vs->run_left = 0;
        vs->blk_next = 0xFFu;
    }

    uint32_t ef = 65536u, ea = 65536u;
    if ((state >> 24) == (WL_APU_ENV_OFF << 4 | WL_APU_ENV_OFF) && !apu->cfg.plain) {
        // both envelopes off (a title that sets none, as Halo): what envelope() does for each, at once
        if (wl_rd_le32(rec + WL_APU_V_ECNT) != 0) {
            wl_wr_le32(rec + WL_APU_V_ECNT, 0);
        }
        if (rec[WL_APU_V_EBO + 3u] != 0xFFu) {
            rec[WL_APU_V_EBO + 3u] = 0xFFu;
        }
        if (rec[WL_APU_V_CBO + 3u] != 0xFFu) {
            rec[WL_APU_V_CBO + 3u] = 0xFFu;
        }
    } else {
        bool off = false;
        ef = envelope(apu, rec, v, false, &off);
        ea = envelope(apu, rec, v, true, &off);
        if (off) {
            apu->stats.voices_ended++;
            wl_apu_voice_off(apu, v);
            return;
        }
        state = wl_rd_le32(rec + WL_APU_V_STATE);
    }
    if (state & WL_APU_STATE_NEW) {
        wl_wr_le32(rec + WL_APU_V_STATE, state & ~WL_APU_STATE_NEW);
    }

    // pitch, with the pitch envelope's share (scale x 32 x its value)
    const int32_t pitch = (int16_t)(wl_rd_le32(rec + WL_APU_V_PITCH_LINK) >> 16);
    const int32_t scale = (int8_t)(wl_rd_le32(rec + WL_APU_V_ENV0) >> 24);
    const int32_t p = pitch + ((scale * 32 * (int32_t)ef) >> 16); // within 2^28
    if (p != vs->pitch_seen) {
        vs->pitch_seen = p;
        vs->step = pitch_step(p);
    }

    // the source: a multipass voice plays a mixbin of this frame (the 2D and 3D lists have run),
    // the others their samples
    int32_t mp[WL_XBOX_APU_FRAME];
    VoiceSource src = {apu->src[0], apu->src[1], false, 0, 0, 0, 0, 0};
    bool ended = false;
    if (f.fmt & WL_APU_FMT_MULTIPASS) {
        pend_flush(apu); // the bin as the voices before made it (0 when none wrote it)
        const uint32_t from = WL_APU_FMT_SPB(f.fmt);
        int32_t any = 0;
        if (apu->mix_live & (1u << from)) {
            for (uint32_t i = 0; i < WL_XBOX_APU_FRAME; i++) { // a 16-bit source, as voices are
                const int32_t s = apu->mix[from][i];
                mp[i] = s > 32767 ? 32767 : s < -32768 ? -32768 : s;
                any |= mp[i];
            }
        }
        src.any = any;
        f.channels = 1;
        if (f.fmt & WL_APU_FMT_CLEAR_MIX) {
            apu->mix_live &= ~(1u << from); // 0 again (zeroed at the latest at the frame's end)
        }
    } else {
        ended = !voice_samples(apu, v, vs, &f, &src);
        src.any = src.sound ? src.any : 0;
        apu->starving_now += f.stream && !ended && (vs->starving || vs->stalled);
    }

    // targets: six bins in VBIN, two in FMT; a 3D voice's first four go to the HRTF submixes
    const uint32_t vbin = wl_rd_le32(rec + WL_APU_V_VBIN);
    const uint32_t va = wl_rd_le32(rec + WL_APU_V_VOLA), vb = wl_rd_le32(rec + WL_APU_V_VOLB),
                   vc = wl_rd_le32(rec + WL_APU_V_VOLC);
    const bool hrtf = list == 1 && v < 64u;
    uint32_t sub = 0xFFFFFFFFu; // (submixes are below 32)
    if (hrtf) {
        memcpy(&sub, apu->hrtf_submix, sizeof sub);
    }
    // the same words as the last frame's, whose gains held: the same additions (the most)
    const uint32_t *const pk = vs->plan_key;
    const bool planned = !apu->cfg.plain && vs->plan_valid &&
                         ((pk[0] ^ va) | (pk[1] ^ vb) | (pk[2] ^ vc) | (pk[3] ^ ea) |
                          (pk[4] ^ vbin) | (pk[5] ^ f.fmt) | (pk[6] ^ sub)) == 0;
    uint32_t bins[8];
    const uint16_t *gains = NULL;
    uint16_t from[8];
    bool steady = true;
    uint32_t act = vs->plan_n; // planned: not 0 when there is an addition
    if (!planned) {
        bins[0] = vbin & 31u;
        bins[1] = (vbin >> 5) & 31u;
        bins[2] = (vbin >> 10) & 31u;
        bins[3] = (vbin >> 16) & 31u;
        bins[4] = (vbin >> 21) & 31u;
        bins[5] = (vbin >> 26) & 31u;
        bins[6] = f.fmt & 31u;
        bins[7] = (f.fmt >> 5) & 31u;
        if (hrtf) {
            for (uint32_t i = 0; i < 4u; i++) {
                bins[i] = apu->hrtf_submix[i];
            }
        }
        // the targets mixed: those with a gain, now or in the last frame (it ramps down to 0); a
        // silent frame (DirectSound keeps silent looping voices running) adds nothing to any bin
        gains = voice_gains(vs, va, vb, vc, ea);
        uint32_t last[4], now[4];
        memcpy(last, vs->gain, sizeof last);
        memcpy(now, gains, sizeof now);
        steady = ((last[0] ^ now[0]) | (last[1] ^ now[1]) | (last[2] ^ now[2]) |
                  (last[3] ^ now[3])) == 0;
        act = vs->vol_act;
        if (!steady) {
            memcpy(from, vs->gain, sizeof from);
            memcpy(vs->gain, gains, sizeof vs->gain);
            for (uint32_t t = 0; t < 8u; t++) {
                act |= (uint32_t)(from[t] != 0) << t;
            }
        }
    }
    if (src.any != 0 && act != 0) {
        // the frame's samples of each channel, waiting to be added to the bins
        if (apu->pend_frames + f.channels > WL_APU_PEND_FRAMES) {
            pend_flush(apu);
        }
        int32_t *fr[2];
        fr[0] = apu->pend_frame[apu->pend_frames++];
        fr[1] = f.channels == 2 ? apu->pend_frame[apu->pend_frames++] : fr[0];
        if (f.fmt & WL_APU_FMT_MULTIPASS) {
            frame_copy4(fr[0], mp);
        } else {
            interpolate(&src, f.channels, fr[0], fr[1], !apu->cfg.old && !apu->cfg.plain);
        }
        if (planned) {
            plan_mix(apu, vs, fr[0], fr[1]);
        } else {
            mix_targets(apu, fr, f.channels, bins, steady ? NULL : from, gains, act);
        }
    }
    if (!planned) {
        vs->plan_valid = false;
        if (steady && !apu->cfg.plain) { // the next frames' additions, while the words hold
            const uint32_t key[7] = {va, vb, vc, ea, vbin, f.fmt, sub};
            plan_make(vs, key, f.channels, bins, gains, act);
        }
    }

    // the position the guest reads (DirectSound's GetCurrentPosition)
    const uint32_t pos = ended && !f.stream ? f.ebo : vs->pos;
    uint32_t cbo_word = wl_rd_le32(rec + WL_APU_V_CBO);
    wl_wr_le32(rec + WL_APU_V_CBO, (cbo_word & 0xFF000000u) | (pos & 0x00FFFFFFu));
    vs->cbo_written = pos & 0x00FFFFFFu;
    if (ended) {
        apu->stats.voices_ended++;
        wl_apu_voice_off(apu, v);
    }
}

// ---- The frame ---------------------------------------------------------------------------------

void wl_apu_vp_frame(WlXboxApu *apu) {
    // the bins start at 0: each is zeroed or set where this frame first writes it, and those the
    // last frame wrote that this one does not are zeroed at its end (mix_used: written since)
    apu->mix_live = 0;
    apu->starving_now = 0;
    uint32_t voices = 0;
    // the voice records' host address, all at once where they are all in guest RAM (else each
    // as it comes, wl_apu_voice_rec)
    const uint32_t vpv = wl_apu_reg(apu, WL_APU_VPVADDR);
    uint8_t *recs =
        vpv != 0 && apu->cfg.phys_ptr != NULL
            ? apu->cfg.phys_ptr(apu->cfg.user, vpv, WL_XBOX_APU_VOICES * WL_APU_VOICE_SIZE)
            : NULL;
    for (uint32_t list = 0; list < 3u; list++) {
        const uint32_t regs = WL_APU_TVL2D + list * WL_APU_LIST_STRIDE;
        uint32_t v = wl_apu_reg(apu, regs) & 0xFFFFu;
        // the current voice and the one after it (CVL, NVL), which the guest reads between frames:
        // written once at the list's end (the plain code: at each voice)
        const bool each = apu->cfg.plain;
        const bool steady = !each && !apu->cfg.old; // (the general path alone: apuold)
        uint32_t nvl = WL_APU_NO_VOICE;
        bool walked = false;
        for (uint32_t n = 0; v != WL_APU_NO_VOICE; n++) {
            uint8_t *rec = recs == NULL             ? wl_apu_voice_rec(apu, v)
                           : v < WL_XBOX_APU_VOICES ? recs + v * WL_APU_VOICE_SIZE
                                                    : NULL;
            if (rec == NULL || n >= WL_XBOX_APU_VOICES) {
                if (rec != NULL) {
                    apu->stats.list_loops++;
                }
                break;
            }
            const uint32_t next = wl_rd_le32(rec + WL_APU_V_PITCH_LINK) & 0xFFFFu;
            if (each) {
                wl_apu_set_reg(apu, regs + 4u, v);
                wl_apu_set_reg(apu, regs + 8u, next);
            } else {
                nvl = next;
                walked = true;
            }
            const uint32_t state = wl_rd_le32(rec + WL_APU_V_STATE);
            if ((state & WL_APU_STATE_ACTIVE) == 0) {
                wl_apu_idle_voice(apu, v);
            } else if ((state & WL_APU_STATE_PAUSED) && !each) {
                voices++; // a paused voice (a title's lists may hold about as many as play: Halo's do): nothing to do
            } else {
                if (!steady || !voice_steady(apu, v, rec, list)) {
                    voice_frame(apu, v, rec, list);
                }
                voices++;
            }
            v = next;
        }
        if (walked) {
            wl_apu_set_reg(apu, regs + 8u, nvl);
        }
        wl_apu_set_reg(apu, regs + 4u, WL_APU_NO_VOICE);
    }
    pend_flush_end(apu);
    for (uint32_t stale = apu->mix_used & ~apu->mix_live; stale != 0; stale &= stale - 1u) {
        frame_zero(apu->mix[__builtin_ctz(stale)]);
    }
    apu->mix_used = apu->mix_live;
    apu->stats.voice_frames += voices;
    if (voices > apu->stats.voices_max) {
        apu->stats.voices_max = voices;
    }
}

// ---- Frames at once ----------------------------------------------------------------------------

// Where no voice can do anything in the next frames but play on, nothing one of its frames does is
// seen by another voice, or by the guest before the last of them: each voice then makes its frames
// one after the other (its checks once, its channels' frames as one long run, one addition to
// each of its bins for all of them; the bins' integer sums do not care in which order). No voice
// may: be idle in a list (a trap), be multipass (it reads a bin), be anything but steady
// (steady_check: its gains and pitch hold, no envelope), or come to the end of its samples or of
// its stream segment (an end, a notifier, a segment list played out). The frames' output, their
// bins as each frame's alone, the voices' positions and their books are the same as the frames
// made one at a time. Since the approx2 cuts (not with approx2_old) a voice whose pitch or
// gains the guest moved before the run plays in the window too (window_check: its first frame
// ramps as voice_frame's would, its plan made as the frame after makes it), and a stream voice
// reads its segment again at once after the guest wrote a segment table (window_fits) instead of
// at its next fetch: the same output again, in fewer frames made alone (Halo's a30: 16% of its
// frames to 5%).
#define WIN_SRC_MOST 1024u // samples an ADPCM voice's window takes at once at most (adpcm_window)
#define WIN_SRC (WIN_SRC_MOST + WL_XBOX_ADPCM_BLOCK_SAMPLES + 2u)
#define WIN_BLOCKS (WIN_SRC_MOST / WL_XBOX_ADPCM_BLOCK_SAMPLES + 1u)
struct WlApuWindow {
    int32_t bin[WL_XBOX_APU_BINS][WL_APU_WIN_LEN]; // the frames' bins: frame k at k x 32
    int32_t buf[WL_APU_WIN_BUFS][WL_APU_WIN_LEN];  // voices' channels' frames waiting for their bins
    uint32_t bufs;                                 // of buf in use
    uint32_t len;                                  // samples a row holds in this window (32 a frame)
    uint32_t live;                                 // bins set in this window (the others are 0)
    uint32_t pend_bins;                            // bins with additions waiting
    uint8_t pend_n[WL_XBOX_APU_BINS];
    Pend pend[WL_XBOX_APU_BINS][WL_APU_WIN_ADDS];
    uint16_t voice[WL_XBOX_APU_VOICES]; // the voices to play, in list order, and their formats
    VoiceFormat fmt[WL_XBOX_APU_VOICES];
    uint8_t moved[WL_XBOX_APU_VOICES]; // window_check: 1 its gains (plan) moved, | 2 in the 3D list
    int32_t head[2][WL_XBOX_APU_FRAME]; // a moved voice's first frame (win_moved_mix)
    // an ADPCM stream voice's source samples for the window (adpcm_window): s0, s1, its block's
    // rest and the blocks after it, one after the other (interleaved by channel)
    int16_t src[2u * WIN_SRC];
    const uint8_t *blocks[WIN_BLOCKS]; // those blocks' bytes
    // the bins of the voices mixed at half the rate (WlXboxApuConfig.exact off: HALF_STEP): the
    // frames' even samples, frame k's at k x 16, then the sample after the window's last (twice);
    // made whole into bin at the end (win_half_out)
    int32_t hbin[WL_XBOX_APU_BINS][WL_APU_WIN_LEN / 2u + 2u];
    uint32_t hlive, hpend_bins;
    uint8_t hpend_n[WL_XBOX_APU_BINS];
    Pend hpend[WL_XBOX_APU_BINS][WL_APU_WIN_ADDS];
    // the same at a quarter of the rate (apu4_old off: QUARTER_STEP, quiet voices): frame k's at
    // k x 8, then the sample after the window's last (twice); made whole into hbin at the end
    // (win_quarter_out)
    int32_t qbin[WL_XBOX_APU_BINS][WL_APU_WIN_LEN / 4u + 2u];
    uint32_t qlive, qpend_bins;
    uint8_t qpend_n[WL_XBOX_APU_BINS];
    Pend qpend[WL_XBOX_APU_BINS][WL_APU_WIN_ADDS];
};

// A voice's window resampled and mixed at half the rate (WlXboxApuConfig.exact off): a step of 1/2
// or less (pitch -4096 or below: a source at 24 kHz or less, nothing above 12 kHz in it), so its
// frames' even samples, at 24 kHz, hold what it has.
#define HALF_STEP 32768u
// ... and at a quarter of the rate (apu4_old off): a step of 1/4 or less (a source at 12 kHz or
// less), or a step of 1/2 or less for a quiet voice (QUIET_GAIN), whose loss above 6 kHz is
// 20 dB or more down; a quiet voice above 24 kHz at half the rate.
#define QUARTER_STEP 16384u
#define QUIET_GAIN 3277u // (-20 dB, Q15: the loudest of its targets' gains below it, plan_loud)

struct WlApuWindow *wl_apu_vp_window_new(void) {
    return calloc(1, sizeof(struct WlApuWindow));
}

// interp_whole16 and interp_whole16s over n samples (a multiple of 4) from b: a window's samples
// of a voice at once, the same as frame after frame (the position p + i step runs on from frame to
// frame, Q16 from b[0]). Return the OR of the samples (any; else 1, not looked at: a row of 0s
// mixed adds nothing, the output the same; not with approx3_old).
static inline __attribute__((always_inline)) int32_t interp16_body(int32_t *restrict out,
                                                                   const int16_t *restrict b,
                                                                   uint32_t p, uint32_t step,
                                                                   uint32_t n, bool track) {
    const int16_t *b1 = b + 1;
    __asm__("" : "+r"(b1)); // (b1 its own base register: one indexed load a sample)
    int32_t any = track ? 0 : 1;
#define INTERP1(o, q)                                                                              \
    do {                                                                                           \
        const uint32_t k_ = (q) >> 16;                                                             \
        const int32_t a_ = b[k_];                                                                  \
        const int32_t v_ = (a_ + (((b1[k_] - a_) * (int32_t)(((q) & 0xFFFFu) >> 1)) >> 15));       \
        if (track) {                                                                               \
            any |= v_;                                                                             \
        }                                                                                          \
        (o) = v_ * FRAME_ONE;                                                                      \
    } while (0)
    for (uint32_t i = 0; i < n; i += 4u) {
        const uint32_t p1 = p + step, p2 = p1 + step, p3 = p2 + step;
        INTERP1(out[i], p);
        INTERP1(out[i + 1u], p1);
        INTERP1(out[i + 2u], p2);
        INTERP1(out[i + 3u], p3);
        p = p3 + step;
    }
#undef INTERP1
    return any;
}

static inline __attribute__((always_inline)) int32_t interp16s_body(int32_t *restrict out0,
                                                                    int32_t *restrict out1,
                                                                    const int16_t *restrict b,
                                                                    uint32_t p, uint32_t step,
                                                                    uint32_t n, bool track) {
    const int16_t *b2 = b + 2;
    __asm__("" : "+r"(b2)); // (the same)
    int32_t any = track ? 0 : 1;
    for (uint32_t i = 0; i < n; i += 2u) {
        const uint32_t q = p + step;
        const uint32_t k0 = (p >> 16) * 2u, k1 = (q >> 16) * 2u;
        const int32_t t0 = (int32_t)((p & 0xFFFFu) >> 1), t1 = (int32_t)((q & 0xFFFFu) >> 1);
        const int32_t a0 = b[k0], c0 = b[k0 + 1u], a1 = b[k1], c1 = b[k1 + 1u];
        const int32_t l0 = a0 + (((b2[k0] - a0) * t0) >> 15);
        const int32_t r0 = c0 + (((b2[k0 + 1u] - c0) * t0) >> 15);
        const int32_t l1 = a1 + (((b2[k1] - a1) * t1) >> 15);
        const int32_t r1 = c1 + (((b2[k1 + 1u] - c1) * t1) >> 15);
        if (track) {
            any |= l0 | r0 | l1 | r1;
        }
        out0[i] = l0 * FRAME_ONE;
        out1[i] = r0 * FRAME_ONE;
        out0[i + 1u] = l1 * FRAME_ONE;
        out1[i + 1u] = r1 * FRAME_ONE;
        p = q + step;
    }
    return any;
}

static __attribute__((noinline)) int32_t interp16_run(int32_t *restrict out,
                                                      const int16_t *restrict b, uint32_t p,
                                                      uint32_t step, uint32_t n, bool any) {
    return any ? interp16_body(out, b, p, step, n, true) : interp16_body(out, b, p, step, n, false);
}

static __attribute__((noinline)) int32_t interp16s_run(int32_t *restrict out0,
                                                       int32_t *restrict out1,
                                                       const int16_t *restrict b, uint32_t p,
                                                       uint32_t step, uint32_t n, bool any) {
    return any ? interp16s_body(out0, out1, b, p, step, n, true)
               : interp16s_body(out0, out1, b, p, step, n, false);
}

// n pairs of samples copied a word at a time (d and s: even samples of arrays aligned to 4 bytes;
// the empty asm keeps the compiler from making the loop a call to memcpy, which costs more for these
// few words).
static inline __attribute__((always_inline)) void copy_pairs(int16_t *restrict d,
                                                             const int16_t *restrict s, uint32_t n) {
    uint32_t i = 0;
    for (; i + 4u <= n; i += 4u) {
        uint32_t x0, x1, x2, x3;
        memcpy(&x0, s + 2u * i, sizeof x0);
        memcpy(&x1, s + 2u * i + 2u, sizeof x1);
        memcpy(&x2, s + 2u * i + 4u, sizeof x2);
        memcpy(&x3, s + 2u * i + 6u, sizeof x3);
        __asm__("" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3));
        memcpy(d + 2u * i, &x0, sizeof x0);
        memcpy(d + 2u * i + 2u, &x1, sizeof x1);
        memcpy(d + 2u * i + 4u, &x2, sizeof x2);
        memcpy(d + 2u * i + 6u, &x3, sizeof x3);
    }
    for (; i < n; i++) {
        uint32_t x;
        memcpy(&x, s + 2u * i, sizeof x);
        __asm__("" : "+r"(x));
        memcpy(d + 2u * i, &x, sizeof x);
    }
}

// An ADPCM stream voice's frames of a window at once (Halo's voices nearly all are): where its s0
// and s1 are the decoded block's samples before its run (adpcm_steady's case) and every sample the
// frames fetch is in its segment, in blocks that are there. Its source is then s0, s1 and the
// block's rest followed by the blocks after it, decoded once each (as the frames would decode them,
// in turn); the frames' samples are one interpolation over it (frame k's start is where frame
// k - 1 left: the same samples), and the voice's books are as the last frame leaves them: the last
// block decoded in blk_pcm, the run after its last sample. Returns -1 (and changes nothing) for any
// other voice, which goes frame by frame; else 1 when its rows (r0, r1; NULL with no additions)
// were written with samples not all 0, 0 when not.
//
// shift 1: the rows at half the rate (HALF_STEP): the frames' even samples (the same ones), then
// the one after the window's last (where the next frame starts: between s0 and s1), then that one
// again (rows of an even length); shift 2: at a quarter of the rate, every fourth sample, then the
// same two.
static int32_t adpcm_window(WlXboxApu *apu, struct WlApuWindow *w, WlApuVoice *vs,
                            const VoiceFormat *f, uint32_t frames, int32_t *r0, int32_t *r1,
                            uint32_t shift) {
    const uint32_t c = f->channels;
    if (!f->stream || !vs->run_host || vs->seg_container != WL_APU_CONTAINER_ADPCM) {
        return -1;
    }
    const int16_t *const blk = vs->blk_pcm;
    const int16_t *const h = (const int16_t *)(const void *)vs->run;
    const uint32_t at = (uint32_t)(h - blk); // (run_host: the run is in blk_pcm)
    if (at < 2u * c || at > WL_XBOX_ADPCM_BLOCK_SAMPLES * c || h[-2 * (int32_t)c] != vs->s0[0] ||
        h[-(int32_t)c - 1] != vs->s0[1] || h[-(int32_t)c] != vs->s1[0] || h[-1] != vs->s1[1]) {
        return -1;
    }
    const uint32_t r = vs->run_left, rd = vs->rd, step = vs->step, frac = vs->frac;
    const uint32_t end = frac + step * WL_XBOX_APU_FRAME * frames, need = end >> 16;
    if (need < 2u || need > WIN_SRC_MOST || rd + need > vs->seg_len) {
        return -1;
    }
    // the blocks after the run's (the run ends at its block's end, the next block where the voice
    // decoded it last: fetch_stream's)
    const uint32_t bytes = WL_XBOX_ADPCM_BLOCK * c, idx0 = rd + r;
    uint32_t nb = 0;
    if (need > r) {
        if (at + r * c != WL_XBOX_ADPCM_BLOCK_SAMPLES * c ||
            (idx0 & (WL_XBOX_ADPCM_BLOCK_SAMPLES - 1u)) != 0 || vs->blk_next == 0xFFu ||
            apu->cfg.phys_ptr == NULL ||
            vs->blk_addr + bytes != vs->seg_addr + (idx0 / WL_XBOX_ADPCM_BLOCK_SAMPLES) * bytes) {
            return -1;
        }
        nb = (need - r + WL_XBOX_ADPCM_BLOCK_SAMPLES - 1u) / WL_XBOX_ADPCM_BLOCK_SAMPLES;
        for (uint32_t i = 0; i < nb; i++) { // (one not there: the frames' own paths count the miss)
            w->blocks[i] = apu->cfg.phys_ptr(apu->cfg.user, vs->blk_addr + (i + 1u) * bytes, bytes);
            if (w->blocks[i] == NULL) {
                return -1;
            }
        }
    }
    const int16_t *b = h - 2u * c;
    if (nb != 0) {
        // the block's rest from s0 on (copied from an even sample, a word at a time), the next
        // blocks decoded after it, the last of them kept as the voice's block
        int16_t *const s = w->src;
        const uint32_t len = WL_XBOX_ADPCM_BLOCK_SAMPLES * c, st = at - 2u * c, from = st & ~1u;
        const uint32_t head = len - from;
        copy_pairs(s, blk + from, head / 2u);
        for (uint32_t i = 0; i < nb; i++) {
            adpcm_block2(w->blocks[i], c, s + head + i * len);
        }
        // (from s0 on, sample j - 1 of the last block: the samples before it are never read but
        // through adpcm_sample, which decodes them again; all of it with approx3_old)
        const uint32_t j = need - r - 1u - (nb - 1u) * WL_XBOX_ADPCM_BLOCK_SAMPLES;
        const uint32_t keep = apu->cfg.approx3_old || j == 0 ? 0u : ((j - 1u) * c) & ~1u;
        copy_pairs(vs->blk_pcm + keep, s + head + (nb - 1u) * len + keep, (len - keep) / 2u);
        vs->blk_from = keep / c;
        vs->blk_addr += nb * bytes;
        vs->blk_next = 0;
        b = s + (st - from);
    }
    int32_t any = 0;
    const bool track = apu->cfg.approx3_old;
    if (vs->plan_n != 0 && shift != 0) {
        const uint32_t n = frames * (WL_XBOX_APU_FRAME >> shift);
        any = c == 2u ? interp16s_run(r0, r1, b, frac, step << shift, n, track)
                      : interp16_run(r0, b, frac, step << shift, n, track);
        // the sample at the window's end: between b[need] and b[need + 1] (s0 and s1 from now on)
        const int32_t t = (int32_t)((end & 0xFFFFu) >> 1);
        for (uint32_t ch = 0; ch < c; ch++) {
            const int32_t a = b[need * c + ch], d = b[(need + 1u) * c + ch];
            const int32_t v = a + (((d - a) * t) >> 15);
            any |= v;
            int32_t *const row = ch != 0 ? r1 : r0;
            row[n] = row[n + 1u] = v * FRAME_ONE;
        }
    } else if (vs->plan_n != 0) {
        const uint32_t n = frames * WL_XBOX_APU_FRAME;
        any = c == 2u ? interp16s_run(r0, r1, b, frac, step, n, track)
                      : interp16_run(r0, b, frac, step, n, track);
    }
    // the books as the last frame leaves them (adpcm_steady's, fetch_stream's)
    const uint32_t rd2 = rd + need;
    vs->s0[0] = b[need * c];
    vs->s0[1] = b[need * c + c - 1u];
    vs->s1[0] = b[(need + 1u) * c];
    vs->s1[1] = b[(need + 1u) * c + c - 1u];
    vs->rd = rd2;
    vs->pos_prev = vs->pos = rd2 - 2u;
    vs->pos1 = rd2 - 1u;
    vs->frac = end & 0xFFFFu;
    if (nb == 0) {
        vs->run = (const uint8_t *)(h + need * c);
        vs->run_left = r - need;
    } else {
        // the last sample fetched is sample j of the last block
        const uint32_t j = need - r - 1u - (nb - 1u) * WL_XBOX_ADPCM_BLOCK_SAMPLES;
        const uint32_t block_left = WL_XBOX_ADPCM_BLOCK_SAMPLES - 1u - j,
                       seg_left = vs->seg_len - rd2; // (seg_len - 1 - the last's index)
        vs->run = (const uint8_t *)&vs->blk_pcm[(j + 1u) * c];
        vs->run_left = block_left < seg_left ? block_left : seg_left;
    }
    return any != 0; // (an OR of samples may be negative: -1 is "not taken")
}

// Whether the n bytes at p (an even address, n even) are all 0: words at a time.
static bool bytes_zero(const uint8_t *p, uint32_t n) {
    uint32_t o = 0;
    if (((uintptr_t)p & 2u) != 0) {
        o = (uint32_t)p[0] | p[1];
        p += 2;
        n -= 2u;
    }
    const uint8_t *const q = __builtin_assume_aligned(p, 4);
    uint32_t i = 0;
    for (; i + 16u <= n; i += 16u) {
        uint32_t x0, x1, x2, x3;
        memcpy(&x0, q + i, 4);
        memcpy(&x1, q + i + 4u, 4);
        memcpy(&x2, q + i + 8u, 4);
        memcpy(&x3, q + i + 12u, 4);
        o |= x0 | x1 | x2 | x3;
        if (o != 0) {
            return false;
        }
    }
    for (; i + 4u <= n; i += 4u) {
        uint32_t x;
        memcpy(&x, q + i, 4);
        o |= x;
    }
    if (i < n) {
        o |= (uint32_t)q[i] | q[i + 1u];
    }
    return o == 0;
}

// A 16-bit buffer voice's frames of a window at once where they are all silence (not with
// approx3_old): s0 and s1 are 0 and every sample the frames fetch is 0, in the run of its page (the
// little-endian samples after the last one fetched), each frame moving on by 2 samples or more.
// Its frames then add nothing (steady_frame's run case, frame after frame), and its books are as
// the last of them leaves them (run_take's). Returns false (and changes nothing) for any other
// voice, which goes frame by frame.
static bool pcm_silent_window(WlApuVoice *vs, const VoiceFormat *f, uint32_t frames) {
    const uint32_t c = f->channels;
    if (f->stream || vs->run_host || WL_APU_FMT_CONTAINER(f->fmt) != 1u ||
        vs->step < (2u << 16) / WL_XBOX_APU_FRAME) {
        return false;
    }
    const uint32_t end = vs->frac + vs->step * WL_XBOX_APU_FRAME * frames, need = end >> 16;
    if (need > vs->run_left || (vs->s0[0] | vs->s0[1] | vs->s1[0] | vs->s1[1]) != 0 ||
        !bytes_zero(vs->run, need * c * 2u)) {
        return false;
    }
    // (need >= 2 frames x 2: the last frame's run_take took 2 or more)
    vs->run += need * c * 2u;
    vs->run_left -= need;
    vs->rd += need;
    vs->pos1 = vs->rd - 1u;
    vs->pos = vs->pos_prev = vs->rd - 2u;
    vs->frac = end & 0xFFFFu;
    return true;
}

// bin[i] (OP: = or +=) the sum over the additions e[k] of (s x g) >> 15 for i < n (a multiple of
// 32): as set_frames1..8 over the window's rows.
#define TERM(k) mul_high(s##k[i], g##k)
#define TAKE(k) const int32_t *restrict s##k = e[k].frame, g##k = e[k].gain
#define ROWS_1(name, OP)                                                                           \
    static void name(int32_t *restrict bin, const Pend *e, uint32_t n) {                           \
        TAKE(0);                                                                                   \
        for (uint32_t i = 0; i < n; i += 2u) {                                                     \
            bin[i] OP TERM(0);                                                                     \
            bin[i + 1u] OP mul_high(s0[i + 1u], g0);                                               \
        }                                                                                          \
    }
#define ROWS_2(name, OP)                                                                           \
    static void name(int32_t *restrict bin, const Pend *e, uint32_t n) {                           \
        TAKE(0);                                                                                   \
        TAKE(1);                                                                                   \
        for (uint32_t i = 0; i < n; i++) {                                                         \
            bin[i] OP TERM(0) + TERM(1);                                                           \
        }                                                                                          \
    }
#define ROWS_4(name, OP)                                                                           \
    static void name(int32_t *restrict bin, const Pend *e, uint32_t n) {                           \
        TAKE(0);                                                                                   \
        TAKE(1);                                                                                   \
        TAKE(2);                                                                                   \
        TAKE(3);                                                                                   \
        for (uint32_t i = 0; i < n; i++) {                                                         \
            bin[i] OP TERM(0) + TERM(1) + TERM(2) + TERM(3);                                       \
        }                                                                                          \
    }
#define ROWS_8(name, OP)                                                                           \
    static void name(int32_t *restrict bin, const Pend *e, uint32_t n) {                           \
        TAKE(0);                                                                                   \
        TAKE(1);                                                                                   \
        TAKE(2);                                                                                   \
        TAKE(3);                                                                                   \
        TAKE(4);                                                                                   \
        TAKE(5);                                                                                   \
        TAKE(6);                                                                                   \
        TAKE(7);                                                                                   \
        for (uint32_t i = 0; i < n; i++) {                                                         \
            bin[i] OP TERM(0) + TERM(1) + TERM(2) + TERM(3) + TERM(4) + TERM(5) + TERM(6) +        \
                TERM(7);                                                                           \
        }                                                                                          \
    }
ROWS_1(set_rows1, =)
ROWS_1(add_rows1, +=)
ROWS_2(set_rows2, =)
ROWS_2(add_rows2, +=)
ROWS_4(set_rows4, =)
ROWS_4(add_rows4, +=)
ROWS_8(set_rows8, =)
ROWS_8(add_rows8, +=)
#undef TERM
#undef TAKE
#undef ROWS_1
#undef ROWS_2
#undef ROWS_4
#undef ROWS_8

// Makes a bin's waiting additions e..end (not none) over len samples (as flush_bin a frame's); set:
// the bin not yet written in this window.
static void win_rows_flush(int32_t *restrict bin, const Pend *e, const Pend *end, bool set,
                           uint32_t len) {
    if (set) {
        const uint32_t n = (uint32_t)(end - e);
        if (n >= 8u) {
            set_rows8(bin, e, len);
            e += 8;
        } else if (n >= 4u) {
            set_rows4(bin, e, len);
            e += 4;
        } else if (n >= 2u) {
            set_rows2(bin, e, len);
            e += 2;
        } else {
            set_rows1(bin, e, len);
            e += 1;
        }
    }
    for (; end - e >= 8; e += 8) {
        add_rows8(bin, e, len);
    }
    if (end - e >= 4) {
        add_rows4(bin, e, len);
        e += 4;
    }
    if (end - e >= 2) {
        add_rows2(bin, e, len);
        e += 2;
    }
    if (e != end) {
        add_rows1(bin, e, len);
    }
}

// Makes the window's bin b's waiting additions.
static void win_flush_bin(struct WlApuWindow *w, uint32_t b) {
    const Pend *e = w->pend[b], *end = e + w->pend_n[b];
    w->pend_n[b] = 0;
    if (e != end) {
        win_rows_flush(w->bin[b], e, end, (w->live & (1u << b)) == 0, w->len);
        w->live |= 1u << b;
    }
}

// The same for the half-rate bin b (its rows: the window's even samples and two more).
static void win_flush_hbin(struct WlApuWindow *w, uint32_t b) {
    const Pend *e = w->hpend[b], *end = e + w->hpend_n[b];
    w->hpend_n[b] = 0;
    if (e != end) {
        win_rows_flush(w->hbin[b], e, end, (w->hlive & (1u << b)) == 0, w->len / 2u + 2u);
        w->hlive |= 1u << b;
    }
}

// The same for the quarter-rate bin b (its rows: every fourth sample of the window and two more).
static void win_flush_qbin(struct WlApuWindow *w, uint32_t b) {
    const Pend *e = w->qpend[b], *end = e + w->qpend_n[b];
    w->qpend_n[b] = 0;
    if (e != end) {
        win_rows_flush(w->qbin[b], e, end, (w->qlive & (1u << b)) == 0, w->len / 4u + 2u);
        w->qlive |= 1u << b;
    }
}

// Makes every waiting addition (the voices' frames free again).
static void win_flush(struct WlApuWindow *w) {
    for (uint32_t bins = w->pend_bins; bins != 0; bins &= bins - 1u) {
        win_flush_bin(w, (uint32_t)__builtin_ctz(bins));
    }
    for (uint32_t bins = w->hpend_bins; bins != 0; bins &= bins - 1u) {
        win_flush_hbin(w, (uint32_t)__builtin_ctz(bins));
    }
    for (uint32_t bins = w->qpend_bins; bins != 0; bins &= bins - 1u) {
        win_flush_qbin(w, (uint32_t)__builtin_ctz(bins));
    }
    w->pend_bins = 0;
    w->hpend_bins = 0;
    w->qpend_bins = 0;
    w->bufs = 0;
}

// A half-rate bin's window (h: m + 1 samples) made whole into bin (OP: = or +=), n = 2 m samples:
// the even ones are h's (the exact path's sums: the same), an odd one the 4-point cubic at the
// midpoint, (9 (h[j] + h[j + 1]) - h[j - 1] - h[j + 2]) / 16; at the window's two ends, where a
// neighbour is not there, the mean of the two.
#define HALF_OUT(name, OP)                                                                         \
    static inline __attribute__((always_inline)) void name(int32_t *restrict bin, const int32_t *restrict h, uint32_t n) {               \
        const uint32_t m = n / 2u;                                                                 \
        int32_t a = h[0], b = h[1], c = h[2];                                                      \
        bin[0] OP a;                                                                               \
        bin[1] OP(a + b) >> 1;                                                                     \
        uint32_t j = 1;                                                                            \
        for (; j + 2u < m; j += 2u) { /* (two at a time: no moves for a, b, c) */                  \
            const int32_t d = h[j + 2u], e = h[j + 3u];                                            \
            bin[2u * j] OP b;                                                                      \
            bin[2u * j + 1u] OP(9 * (b + c) - a - d) >> 4;                                         \
            bin[2u * j + 2u] OP c;                                                                 \
            bin[2u * j + 3u] OP(9 * (c + d) - b - e) >> 4;                                         \
            a = c;                                                                                 \
            b = d;                                                                                 \
            c = e;                                                                                 \
        }                                                                                          \
        for (; j + 1u < m; j++) {                                                                  \
            const int32_t d = h[j + 2u];                                                           \
            bin[2u * j] OP b;                                                                      \
            bin[2u * j + 1u] OP(9 * (b + c) - a - d) >> 4;                                         \
            a = b;                                                                                 \
            b = c;                                                                                 \
            c = d;                                                                                 \
        }                                                                                          \
        bin[n - 2u] OP b;                                                                          \
        bin[n - 1u] OP(b + c) >> 1;                                                                \
    }
HALF_OUT(half_out_set, =)
HALF_OUT(half_out_add, +=)
#undef HALF_OUT

// The quarter-rate bins into the half-rate bins (after the last win_flush, before win_half_out): the
// same midpoints, a half-rate bin's last two samples the quarter-rate one's last (the window's end).
static void win_quarter_out(struct WlApuWindow *w) {
    const uint32_t m = w->len / 2u, e = m / 2u;
    for (uint32_t bins = w->qlive; bins != 0; bins &= bins - 1u) {
        const uint32_t b = (uint32_t)__builtin_ctz(bins);
        int32_t *const h = w->hbin[b];
        const int32_t *const q = w->qbin[b];
        if (w->hlive & (1u << b)) {
            half_out_add(h, q, m);
            h[m] += q[e];
            h[m + 1u] += q[e];
        } else {
            half_out_set(h, q, m);
            h[m] = h[m + 1u] = q[e];
        }
    }
    w->hlive |= w->qlive;
}

// The half-rate bins into the window's bins (after the last win_flush).
static void win_half_out(struct WlApuWindow *w) {
    for (uint32_t bins = w->hlive; bins != 0; bins &= bins - 1u) {
        const uint32_t b = (uint32_t)__builtin_ctz(bins);
        if (w->live & (1u << b)) {
            half_out_add(w->bin[b], w->hbin[b], w->len);
        } else {
            half_out_set(w->bin[b], w->hbin[b], w->len);
        }
    }
    w->live |= w->hlive;
}

// Queues a voice's additions for the window as its plan holds them (f0, f1: its channels' rows);
// those to bins no one reads are dropped here (pend_flush_end drops them at a frame's end).
static void win_plan_mix(const WlXboxApu *apu, struct WlApuWindow *w, const WlApuVoice *vs,
                         const int32_t *f0, const int32_t *f1) {
    const uint32_t kept = apu->bins_kept;
    for (uint32_t i = 0, n = vs->plan_n; i < n; i++) {
        const uint32_t bin = vs->plan_bin[i];
        if ((kept & (1u << bin)) == 0) {
            continue;
        }
        uint32_t k = w->pend_n[bin];
        if (k == WL_APU_WIN_ADDS) {
            win_flush_bin(w, bin);
            k = 0;
        }
        w->pend_n[bin] = (uint8_t)(k + 1u);
        Pend *e = &w->pend[bin][k];
        e->frame = vs->plan_ch[i] ? f1 : f0;
        e->gain = vs->plan_gain[i];
        w->pend_bins |= 1u << bin;
    }
}

// The same for a voice mixed at half the rate (HALF_STEP: its rows half as long).
static inline __attribute__((always_inline)) void win_plan_mix_half(const WlXboxApu *apu,
                                                                   struct WlApuWindow *w,
                                                                   const WlApuVoice *vs,
                                                                   const int32_t *f0,
                                                                   const int32_t *f1) {
    const uint32_t kept = apu->bins_kept;
    for (uint32_t i = 0, n = vs->plan_n; i < n; i++) {
        const uint32_t bin = vs->plan_bin[i];
        if ((kept & (1u << bin)) == 0) {
            continue;
        }
        uint32_t k = w->hpend_n[bin];
        if (k == WL_APU_WIN_ADDS) {
            win_flush_hbin(w, bin);
            k = 0;
        }
        w->hpend_n[bin] = (uint8_t)(k + 1u);
        Pend *e = &w->hpend[bin][k];
        e->frame = vs->plan_ch[i] ? f1 : f0;
        e->gain = vs->plan_gain[i];
        w->hpend_bins |= 1u << bin;
    }
}

// The same for a voice mixed at a quarter of the rate (its rows a quarter as long).
static void win_plan_mix_quarter(const WlXboxApu *apu, struct WlApuWindow *w, const WlApuVoice *vs,
                                 const int32_t *f0, const int32_t *f1) {
    const uint32_t kept = apu->bins_kept;
    for (uint32_t i = 0, n = vs->plan_n; i < n; i++) {
        const uint32_t bin = vs->plan_bin[i];
        if ((kept & (1u << bin)) == 0) {
            continue;
        }
        uint32_t k = w->qpend_n[bin];
        if (k == WL_APU_WIN_ADDS) {
            win_flush_qbin(w, bin);
            k = 0;
        }
        w->qpend_n[bin] = (uint8_t)(k + 1u);
        Pend *e = &w->qpend[bin][k];
        e->frame = vs->plan_ch[i] ? f1 : f0;
        e->gain = vs->plan_gain[i];
        w->qpend_bins |= 1u << bin;
    }
}

// The rate a steady voice's window is mixed at without exact (apu4_old off): its shift (1 half the
// rate, 2 a quarter) from the half rate's (half: 1).
static inline __attribute__((always_inline)) uint32_t win_shift(const WlApuVoice *vs, bool half) {
    if (vs->step <= QUARTER_STEP) {
        return 2u;
    }
    return (half ? 1u : 0u) + (vs->plan_loud < QUIET_GAIN ? 1u : 0u);
}

// Whether a voice can play the window: 1 steady (steady_check; a pitch the guest moved taken now,
// as its next frame would take it), 2 steady but for its gains or targets (its plan: the words
// moved; win_moved_plan), 0 not (approx2_old: 2 never, nor a pitch taken).
static inline __attribute__((always_inline)) uint32_t window_check(WlXboxApu *apu, uint32_t v,
                                                                   const uint8_t *rec,
                                                                   uint32_t list, VoiceFormat *f) {
    if (steady_check(apu, v, rec, list, f)) {
        return 1;
    }
    if (apu->cfg.approx2_old ||
        (wl_rd_le32(rec + WL_APU_V_STATE) & (0xFF000000u | WL_APU_STATE_NEW)) != 0) {
        return 0;
    }
    // no envelope (the state's top byte 0): voice_frame's pitch, pitch + scale x 32
    WlApuVoice *const vs = &apu->voice[v];
    const int32_t pitch = (int16_t)(wl_rd_le32(rec + WL_APU_V_PITCH_LINK) >> 16);
    const int32_t scale = (int8_t)(wl_rd_le32(rec + WL_APU_V_ENV0) >> 24);
    const int32_t p = pitch + scale * 32;
    if (p != vs->pitch_seen) {
        vs->pitch_seen = p;
        vs->step = pitch_step(p);
        if (steady_check(apu, v, rec, list, f)) {
            return 1;
        }
    }
    return steady_check_keyed(apu, v, rec, list, f, false) ? 2u : 0u;
}

// A voice whose gains or targets moved (window_check 2), as voice_frame takes it: its first frame
// from the gains it had to the new ones (each that changed ramps over the frame, mix_ramp), the
// next with the new ones held, whose plan the frames after it keep.
typedef struct {
    uint32_t bins[8];
    uint16_t from[8], to[8];
    uint32_t act0; // the first frame's targets (bit t)
    bool ramp;     // gains changed: those with from[t] != to[t] ramp
    uint8_t plan_n;
} WinMoved;

static void win_moved_plan(WlXboxApu *apu, WlApuVoice *vs, const uint8_t *rec,
                           const VoiceFormat *f, bool hrtf, WinMoved *m) {
    const uint32_t vbin = wl_rd_le32(rec + WL_APU_V_VBIN);
    const uint32_t va = wl_rd_le32(rec + WL_APU_V_VOLA), vb = wl_rd_le32(rec + WL_APU_V_VOLB),
                   vc = wl_rd_le32(rec + WL_APU_V_VOLC);
    uint32_t sub = 0xFFFFFFFFu;
    m->bins[0] = vbin & 31u;
    m->bins[1] = (vbin >> 5) & 31u;
    m->bins[2] = (vbin >> 10) & 31u;
    m->bins[3] = (vbin >> 16) & 31u;
    m->bins[4] = (vbin >> 21) & 31u;
    m->bins[5] = (vbin >> 26) & 31u;
    m->bins[6] = f->fmt & 31u;
    m->bins[7] = (f->fmt >> 5) & 31u;
    if (hrtf) {
        memcpy(&sub, apu->hrtf_submix, sizeof sub);
        for (uint32_t i = 0; i < 4u; i++) {
            m->bins[i] = apu->hrtf_submix[i];
        }
    }
    const uint16_t *const gains = voice_gains(vs, va, vb, vc, 65536u);
    memcpy(m->from, vs->gain, sizeof m->from);
    memcpy(m->to, gains, sizeof m->to);
    m->ramp = memcmp(m->from, m->to, sizeof m->from) != 0;
    m->act0 = vs->vol_act;
    if (m->ramp) {
        memcpy(vs->gain, gains, sizeof vs->gain);
        for (uint32_t t = 0; t < 8u; t++) {
            m->act0 |= (uint32_t)(m->from[t] != 0) << t;
        }
    }
    const uint32_t key[7] = {va, vb, vc, 65536u, vbin, f->fmt, sub};
    plan_make(vs, key, f->channels, m->bins, gains, vs->vol_act);
    m->plan_n = vs->plan_n;
}

// bin b of the window written from here on (0 where nothing was added yet).
static void win_bin_live(struct WlApuWindow *w, uint32_t b) {
    if ((w->live & (1u << b)) == 0) {
        memset(w->bin[b], 0, w->len * sizeof w->bin[b][0]);
        w->live |= 1u << b;
    }
}

static void win_add_rows(int32_t *restrict bin, const int32_t *restrict f, int32_t g, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        bin[i] += mul_high(f[i], g);
    }
}

// The moved voice's additions (f0, f1: its channels' rows): the first frame as mix_targets makes
// it (a ramp to any bin, the held gains to the bins read), made here from a copy of its samples;
// the rest by its plan, queued as any voice's with the rows' first frame 0 (the integer sums do not
// care in which order).
static void win_moved_mix(const WlXboxApu *apu, struct WlApuWindow *w, const WlApuVoice *vs,
                          const WinMoved *m, uint32_t ch, int32_t *f0, int32_t *f1) {
    int32_t *const row[2] = {f0, f1};
    for (uint32_t c = 0; c < ch; c++) {
        memcpy(w->head[c], row[c], sizeof w->head[c]);
        frame_zero(row[c]);
    }
    w->bufs += ch;
    win_plan_mix(apu, w, vs, f0, f1);
    const uint32_t kept = apu->bins_kept;
    for (uint32_t act = m->act0; act != 0; act &= act - 1u) {
        const uint32_t t = (uint32_t)__builtin_ctz(act), bin = m->bins[t];
        const int32_t *const fr = w->head[t & (ch - 1u)];
        if (m->ramp && m->from[t] != m->to[t]) {
            win_bin_live(w, bin);
            mix_ramp(w->bin[bin], fr, m->from[t], m->to[t]);
        } else if (kept & (1u << bin)) {
            win_bin_live(w, bin);
            win_add_rows(w->bin[bin], fr, GAIN_HIGH(m->to[t]), WL_XBOX_APU_FRAME);
        }
    }
}

// The hbin b of the window written from here on (0 where nothing was added yet).
static void win_hbin_live(struct WlApuWindow *w, uint32_t b) {
    if ((w->hlive & (1u << b)) == 0) {
        memset(w->hbin[b], 0, (w->len / 2u + 2u) * sizeof w->hbin[b][0]);
        w->hlive |= 1u << b;
    }
}

// win_moved_mix for a moved voice mixed at half the rate (not with approx3_old; f0, f1: its
// channels' rows at half the rate): its first frame's even samples (the rows' first 16) with the
// gains the exact frame has at them (a ramp's at samples 0, 2, .., 30), the rest by its plan.
static void win_moved_mix_half(const WlXboxApu *apu, struct WlApuWindow *w, const WlApuVoice *vs,
                               const WinMoved *m, uint32_t ch, int32_t *f0, int32_t *f1) {
    const uint32_t hn = WL_XBOX_APU_FRAME / 2u;
    int32_t *const row[2] = {f0, f1};
    for (uint32_t c = 0; c < ch; c++) {
        memcpy(w->head[c], row[c], hn * sizeof row[c][0]);
        memset(row[c], 0, hn * sizeof row[c][0]);
    }
    w->bufs += ch;
    win_plan_mix_half(apu, w, vs, f0, f1);
    const uint32_t kept = apu->bins_kept;
    for (uint32_t act = m->act0; act != 0; act &= act - 1u) {
        const uint32_t t = (uint32_t)__builtin_ctz(act), bin = m->bins[t];
        const int32_t *const fr = w->head[t & (ch - 1u)];
        if (m->ramp && m->from[t] != m->to[t]) {
            win_hbin_live(w, bin);
            int32_t *const h = w->hbin[bin];
            int32_t acc = (int32_t)m->from[t] << 5;
            const int32_t d2 = 2 * ((int32_t)m->to[t] - (int32_t)m->from[t]);
            for (uint32_t j = 0; j < hn; j++) { // (mix_ramp's gain at sample 2 j)
                h[j] += mul_high(fr[j], GAIN_HIGH(acc >> 5));
                acc += d2;
            }
        } else if (kept & (1u << bin)) {
            win_hbin_live(w, bin);
            win_add_rows(w->hbin[bin], fr, GAIN_HIGH(m->to[t]), hn);
        }
    }
}

// How many of the next `frames` frames a steady voice plays with no end in them: none unless it is
// primed and not out of data; then as many as fetch their samples ((frac + k x 32 x step) >> 16 from
// rd on) within what it has: a stream its segment as it was last read (the table entry it plays,
// unchanged) and the list's next segments that have samples (moving on to one tells nothing; the
// list's end notifies), a buffer without a loop up to its end (a loop starts again with nothing to
// tell).
static inline __attribute__((always_inline)) uint32_t window_fits(WlXboxApu *apu,
                                                                  WlApuVoice *vs,
                                                                  const VoiceFormat *f,
                                                                  uint32_t frames) {
    if (!vs->primed || vs->stalled || vs->starving || vs->ending) {
        return 0;
    }
    const uint32_t most = WL_APU_WIN_LEN * 16u; // (more than the frames can fetch: step < 16)
    uint32_t have;
    if (f->stream) {
        const uint32_t l = vs->ssl, table = wl_apu_reg(apu, WL_APU_VPSSLADDR);
        if (vs->seg_gen != apu->sge_gen && !apu->cfg.approx2_old && vs->ssl_count[l] != 0 &&
            table != 0 && vs->seg_entry == vs->ssl_base[l] + vs->seg) {
            // the guest wrote a segment table since the voice read its segment: read again now
            // (fetch_stream would at its next fetch; nothing writes the table before then)
            seg_load(apu, vs, table, vs->seg_entry);
        }
        if (vs->ssl_count[l] == 0 || table == 0 || vs->seg_entry != vs->ssl_base[l] + vs->seg ||
            vs->seg_gen != apu->sge_gen || vs->seg_addr == 0 || vs->rd > vs->seg_len) {
            return 0;
        }
        have = vs->seg_len - vs->rd;
        // (the next segments counted as far as the frames read, the most they can; approx3_old: as
        // far as any frames could)
        const uint32_t want =
            apu->cfg.approx3_old ? most : (vs->frac + vs->step * WL_XBOX_APU_FRAME * frames) >> 16;
        for (uint32_t s = vs->seg + 1u; have < want && s < vs->ssl_count[l]; s++) {
            const uint8_t *e =
                apu->cfg.phys_ptr != NULL
                    ? apu->cfg.phys_ptr(apu->cfg.user, table + (vs->ssl_base[l] + s) * 8u, 8u)
                    : NULL;
            const uint32_t len = e != NULL ? WL_APU_SEG_SAMPLES(wl_rd_le32(e + 4)) : 0;
            if (e == NULL || wl_rd_le32(e) == 0 || len == 0) {
                break; // (counted no further: a frame's own look tells)
            }
            have += len;
        }
    } else if (f->loop) {
        return frames;
    } else {
        if (vs->rd > f->ebo) {
            return 0;
        }
        have = f->ebo - vs->rd + 1u;
    }
    have = have < most ? have : most;
    uint32_t k = frames;
    while (k != 0 && (vs->frac + vs->step * WL_XBOX_APU_FRAME * k) >> 16 > have) {
        k--;
    }
    return k;
}

uint32_t wl_apu_vp_window(WlXboxApu *apu, uint32_t frames) {
    struct WlApuWindow *const w = apu->win;
    if (w == NULL || frames < 2u) {
        return 0;
    }
    uint32_t n_frames = frames < WL_APU_WIN_FRAMES ? frames : WL_APU_WIN_FRAMES;
    const uint32_t vpv = wl_apu_reg(apu, WL_APU_VPVADDR);
    uint8_t *recs =
        vpv != 0 && apu->cfg.phys_ptr != NULL
            ? apu->cfg.phys_ptr(apu->cfg.user, vpv, WL_XBOX_APU_VOICES * WL_APU_VOICE_SIZE)
            : NULL;
    // the lists walked as a frame walks them: every voice in them paused or able to play the frames
    uint32_t n_voices = 0, paused = 0;
    uint32_t seen[WL_XBOX_APU_VOICES / 32u] = {0};
    uint32_t nvl[3];
    bool walked[3];
    for (uint32_t list = 0; list < 3u; list++) {
        uint32_t v = wl_apu_reg(apu, WL_APU_TVL2D + list * WL_APU_LIST_STRIDE) & 0xFFFFu;
        nvl[list] = WL_APU_NO_VOICE;
        walked[list] = false;
        for (uint32_t n = 0; v != WL_APU_NO_VOICE; n++) {
            const uint8_t *rec = recs == NULL             ? wl_apu_voice_rec(apu, v)
                                 : v < WL_XBOX_APU_VOICES ? recs + v * WL_APU_VOICE_SIZE
                                                          : NULL;
            if (rec == NULL || n >= WL_XBOX_APU_VOICES || (seen[v >> 5] & (1u << (v & 31u))) != 0) {
                return 0; // (a voice twice in the lists, or a list in a loop: one at a time)
            }
            seen[v >> 5] |= 1u << (v & 31u);
            const uint32_t next = wl_rd_le32(rec + WL_APU_V_PITCH_LINK) & 0xFFFFu;
            nvl[list] = next;
            walked[list] = true;
            const uint32_t state = wl_rd_le32(rec + WL_APU_V_STATE);
            if ((state & WL_APU_STATE_ACTIVE) == 0) {
                return 0;
            }
            if (state & WL_APU_STATE_PAUSED) {
                paused++;
            } else {
                VoiceFormat *const f = &w->fmt[n_voices];
                const uint32_t how = window_check(apu, v, rec, list, f);
                if (how == 0) {
                    return 0;
                }
                w->moved[n_voices] = (uint8_t)((how == 2u) | (list == 1 && v < 64u) << 1);
                n_frames = window_fits(apu, &apu->voice[v], f, n_frames);
                if (n_frames < 2u) {
                    return 0;
                }
                w->voice[n_voices++] = (uint16_t)v;
            }
            v = next;
        }
    }
    for (uint32_t list = 0; list < 3u; list++) {
        const uint32_t regs = WL_APU_TVL2D + list * WL_APU_LIST_STRIDE;
        if (walked[list]) {
            wl_apu_set_reg(apu, regs + 8u, nvl[list]);
        }
        wl_apu_set_reg(apu, regs + 4u, WL_APU_NO_VOICE);
    }
    // each voice's frames, one after the other
    apu->starving_now = 0;
    w->len = n_frames * WL_XBOX_APU_FRAME;
    w->live = 0;
    w->bufs = 0;
    w->pend_bins = 0;
    w->hlive = 0;
    w->hpend_bins = 0;
    w->qlive = 0;
    w->qpend_bins = 0;
    const bool approx = !apu->cfg.exact, old3x = apu->cfg.approx3_old;
    const bool low = approx && !apu->cfg.apu4_old; // (apu4's rates)
    for (uint32_t i = 0; i < n_voices; i++) {
        const uint32_t v = w->voice[i];
        WlApuVoice *const vs = &apu->voice[v];
        const VoiceFormat *const f = &w->fmt[i];
        const uint32_t ch = f->channels;
        uint8_t *const rec = recs != NULL ? recs + v * WL_APU_VOICE_SIZE : wl_apu_voice_rec(apu, v);
        WinMoved mv;
        bool moved = (w->moved[i] & 1u) != 0;
        if (moved) {
            win_moved_plan(apu, vs, rec, f, (w->moved[i] & 2u) != 0, &mv);
            // (rows made when the first frame adds anything: plan_n stands for that while they are)
            vs->plan_n = mv.act0 != 0 && vs->plan_n == 0 ? 1u : vs->plan_n;
        }
        int32_t *r0 = NULL, *r1 = NULL;
        if (vs->plan_n != 0) {
            if (w->bufs + ch > WL_APU_WIN_BUFS) {
                win_flush(w);
            }
            r0 = w->buf[w->bufs];
            r1 = ch == 2u ? w->buf[w->bufs + 1u] : r0;
        }
        uint32_t wrote = 0;
        bool ended = false;
        // (approx3_old: a moved voice never at half the rate, a silent 16-bit voice frame by frame)
        const bool half = approx && vs->step <= HALF_STEP && (!moved || !old3x);
        // (apu4_old: quiet voices at their own rates; a moved voice at its own always)
        const uint32_t shift = low && !moved ? win_shift(vs, half) : half ? 1u : 0u;
        int32_t whole = adpcm_window(apu, w, vs, f, n_frames, r0, r1, shift);
        if (whole >= 0 && shift != 0) { // (its rows are shorter: nothing to zero)
            apu->stats.half_voice_frames += n_frames;
            if (moved) {
                vs->plan_n = mv.plan_n;
                if (whole != 0) {
                    win_moved_mix_half(apu, w, vs, &mv, ch, r0, r1);
                }
                moved = false; // (done)
            } else if (shift == 2u) {
                apu->stats.quarter_voice_frames += n_frames;
                if (whole != 0) {
                    w->bufs += ch;
                    win_plan_mix_quarter(apu, w, vs, r0, r1);
                }
            } else if (whole != 0) {
                w->bufs += ch;
                win_plan_mix_half(apu, w, vs, r0, r1);
            }
        } else if (whole >= 0) {
            wrote = whole != 0 ? (1u << n_frames) - 1u : 0u;
        } else if (!old3x && !moved && pcm_silent_window(vs, f, n_frames)) {
            whole = 0; // (its frames add nothing)
        }
        for (uint32_t k = 0; whole < 0 && k < n_frames && !ended; k++) {
            const uint32_t at = k * WL_XBOX_APU_FRAME;
            if (steady_frame(apu, v, vs, f, r0 != NULL ? r0 + at : NULL, r1 != NULL ? r1 + at : NULL,
                             &ended) != 0) {
                wrote |= 1u << k;
            }
        }
        if (moved) {
            vs->plan_n = mv.plan_n;
        }
        if (wrote != 0) {
            for (uint32_t k = 0; k < n_frames; k++) { // the frames that add nothing: 0
                if ((wrote & (1u << k)) == 0) {
                    frame_zero(r0 + k * WL_XBOX_APU_FRAME);
                    if (ch == 2u) {
                        frame_zero(r1 + k * WL_XBOX_APU_FRAME);
                    }
                }
            }
            if (moved) {
                win_moved_mix(apu, w, vs, &mv, ch, r0, r1);
            } else {
                w->bufs += ch;
                win_plan_mix(apu, w, vs, r0, r1);
            }
        }
        // the position the guest reads (DirectSound's GetCurrentPosition), as the last frame left it
        const uint32_t pos = (ended && !f->stream ? f->ebo : vs->pos) & 0x00FFFFFFu;
        wl_wr_le32(rec + WL_APU_V_CBO, 0xFF000000u | pos);
        vs->cbo_written = pos;
        if (ended) { // (window_fits: never)
            apu->stats.voices_ended++;
            wl_apu_voice_off(apu, v);
        }
    }
    win_flush(w);
    win_quarter_out(w);
    win_half_out(w);
    const uint32_t voices = n_voices + paused;
    apu->stats.voice_frames += (uint64_t)voices * n_frames;
    if (voices > apu->stats.voices_max) {
        apu->stats.voices_max = voices;
    }
    apu->stats.window_frames += n_frames;
    apu->stats.windows++;
    return n_frames;
}

const int32_t *wl_apu_vp_window_bins(const WlXboxApu *apu, uint32_t k, uint32_t *live) {
    *live = apu->win->live;
    return &apu->win->bin[0][k * WL_XBOX_APU_FRAME];
}

void wl_apu_vp_window_show(WlXboxApu *apu, uint32_t k) {
    const struct WlApuWindow *const w = apu->win;
    for (uint32_t stale = apu->mix_used & ~w->live; stale != 0; stale &= stale - 1u) {
        frame_zero(apu->mix[__builtin_ctz(stale)]);
    }
    for (uint32_t live = w->live; live != 0; live &= live - 1u) {
        const uint32_t b = (uint32_t)__builtin_ctz(live);
        memcpy(apu->mix[b], &w->bin[b][k * WL_XBOX_APU_FRAME], sizeof apu->mix[b]);
    }
    apu->mix_used = w->live;
}
// ---- The pages ahead ---------------------------------------------------------------------------

typedef struct {
    uint32_t *pages;
    uint32_t n, max;
    uint32_t from; // the voice's first page: each once in a voice's span (two voices may share one)
} AheadPages;

static void ahead_add(AheadPages *a, uint32_t page) {
    for (uint32_t i = a->from; i < a->n; i++) {
        if (a->pages[i] == page) {
            return;
        }
    }
    if (a->n < a->max) {
        a->pages[a->n++] = page;
    }
}

// Samples first .. first + count - 1 of a container: their bytes' offset and length.
static void sample_span(uint32_t container, uint32_t channels, uint32_t first, uint32_t count,
                        uint32_t *off, uint32_t *bytes) {
    if (container == WL_APU_CONTAINER_ADPCM) {
        const uint32_t b = WL_XBOX_ADPCM_BLOCK * channels;
        const uint32_t k0 = first / WL_XBOX_ADPCM_BLOCK_SAMPLES,
                       k1 = (first + count - 1u) / WL_XBOX_ADPCM_BLOCK_SAMPLES;
        *off = k0 * b;
        *bytes = (k1 - k0 + 1u) * b;
    } else {
        const uint32_t size = (container == 0 ? 1u : container == 1 ? 2u : 4u) * channels;
        *off = first * size;
        *bytes = count * size;
    }
}

// A buffer's samples first .. first + count - 1: the pages its page table names for them.
static void ahead_buffer_span(WlXboxApu *apu, AheadPages *a, uint32_t table, uint32_t base,
                              uint32_t container, uint32_t channels, uint32_t first, uint32_t count) {
    uint32_t off, bytes;
    sample_span(container, channels, first, count, &off, &bytes);
    const uint32_t lin = base + off;
    for (uint32_t l = lin & ~0xFFFu; l < lin + bytes && a->n < a->max; l += 4096u) {
        const uint32_t page = wl_apu_rd32(apu, table + (l >> 12) * 8u) & 0xFFFFF000u;
        if (page != 0) {
            ahead_add(a, page);
        }
    }
}

static void ahead_voice(WlXboxApu *apu, AheadPages *a, uint32_t v, const uint8_t *rec, uint32_t frames) {
    const WlApuVoice *vs = &apu->voice[v];
    a->from = a->n;
    const uint32_t fmt = wl_rd_le32(rec + WL_APU_V_FMT);
    if (fmt & WL_APU_FMT_MULTIPASS) {
        return; // its source is a mixbin
    }
    const uint32_t channels = (fmt & WL_APU_FMT_STEREO) ? 2u : 1u;
    const uint64_t step = vs->step != 0 ? vs->step : 65536u; // (not run yet: about 1)
    uint32_t left = (uint32_t)(((uint64_t)frames * WL_XBOX_APU_FRAME * step) >> 16) + 2u;
    if (fmt & WL_APU_FMT_STREAM) {
        const uint32_t table = wl_apu_reg(apu, WL_APU_VPSSLADDR);
        if (table == 0) {
            return;
        }
        uint32_t l = vs->ssl, seg = vs->seg, rd = vs->rd;
        for (uint32_t lists = 0; lists < 2u && left > 0; lists++) {
            for (; seg < vs->ssl_count[l] && left > 0 && a->n < a->max; seg++) {
                const uint32_t entry = table + (vs->ssl_base[l] + seg) * 8u;
                const uint32_t addr = wl_apu_rd32(apu, entry), word = wl_apu_rd32(apu, entry + 4u);
                const uint32_t len = WL_APU_SEG_SAMPLES(word);
                if (addr != 0 && rd < len) {
                    const uint32_t take = len - rd < left ? len - rd : left;
                    uint32_t off, bytes;
                    sample_span(WL_APU_SEG_CONTAINER(word), channels, rd, take, &off, &bytes);
                    for (uint32_t p = (addr + off) & ~0xFFFu; p < addr + off + bytes && a->n < a->max; p += 4096u) {
                        ahead_add(a, p);
                    }
                    left -= take;
                }
                rd = 0;
            }
            l ^= 1u;
            seg = 0;
        }
        return;
    }
    const uint32_t table = wl_apu_reg(apu, WL_APU_VPSGEADDR);
    const uint32_t base = wl_rd_le32(rec + WL_APU_V_BASE) & 0x00FFFFFFu;
    const uint32_t lbo = wl_rd_le32(rec + WL_APU_V_LBO) & 0x00FFFFFFu;
    const uint32_t ebo = wl_rd_le32(rec + WL_APU_V_EBO) & 0x00FFFFFFu;
    const uint32_t container = WL_APU_FMT_CONTAINER(fmt);
    if (table == 0) {
        return;
    }
    // (a position the guest moved, as the next frame takes it)
    const uint32_t cbo = wl_rd_le32(rec + WL_APU_V_CBO) & 0x00FFFFFFu;
    uint32_t rd = cbo != vs->cbo_written ? cbo : vs->rd;
    for (uint32_t pass = 0; pass < 3u && left > 0; pass++) { // to the end, round the loop
        if (rd > ebo) {
            if ((fmt & WL_APU_FMT_LOOP) == 0) {
                return;
            }
            rd = lbo <= ebo ? lbo : 0;
        }
        const uint32_t take = ebo - rd + 1u < left ? ebo - rd + 1u : left;
        ahead_buffer_span(apu, a, table, base, container, channels, rd, take);
        left -= take;
        rd += take;
    }
}

uint32_t wl_xbox_apu_ahead_pages(WlXboxApu *apu, uint32_t frames, uint32_t *pages, uint32_t max) {
    AheadPages a = {pages, 0, max, 0};
    for (uint32_t list = 0; list < 3u && a.n < a.max; list++) {
        uint32_t v = wl_apu_reg(apu, WL_APU_TVL2D + list * WL_APU_LIST_STRIDE) & 0xFFFFu;
        for (uint32_t n = 0; v != WL_APU_NO_VOICE && v < WL_XBOX_APU_VOICES && n < WL_XBOX_APU_VOICES; n++) {
            const uint8_t *rec = wl_apu_voice_rec(apu, v);
            if (rec == NULL) {
                break;
            }
            const uint32_t state = wl_rd_le32(rec + WL_APU_V_STATE);
            if ((state & WL_APU_STATE_ACTIVE) != 0 && (state & WL_APU_STATE_PAUSED) == 0) {
                ahead_voice(apu, &a, v, rec, frames);
            }
            v = wl_rd_le32(rec + WL_APU_V_PITCH_LINK) & 0xFFFFu;
        }
    }
    return a.n;
}

uint32_t wl_xbox_apu_marked_pages(WlXboxApu *apu, uint32_t frames, uint32_t *pages, uint32_t max) {
    AheadPages a = {pages, 0, max, 0};
    if (!apu->marked_any) {
        return 0;
    }
    apu->marked_any = false;
    for (uint32_t w = 0; w < WL_XBOX_APU_VOICES / 32u; w++) {
        for (uint32_t bits = apu->marked[w]; bits != 0; bits &= bits - 1u) {
            const uint32_t v = w * 32u + (uint32_t)__builtin_ctz(bits);
            const uint8_t *rec = wl_apu_voice_rec(apu, v);
            if (rec == NULL) {
                continue;
            }
            const uint32_t state = wl_rd_le32(rec + WL_APU_V_STATE);
            if ((state & WL_APU_STATE_ACTIVE) != 0 && (state & WL_APU_STATE_PAUSED) == 0) {
                ahead_voice(apu, &a, v, rec, frames);
            }
        }
        apu->marked[w] = 0;
    }
    return a.n;
}
